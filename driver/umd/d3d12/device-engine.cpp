// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "device-engine.h"
#include "device-state.h"
#include "ddi-trace.h"
#include "ddi-entry.h"
#include "adapter-caps.h"
#include "hosted-dispatch.h"
#include "hosted-instance.h"
#include "hosted-queue.h"
#include "heap-import.h"
#include "residency.h"
#include "frame-latency.h"
#include "replay-log.h"
#include "engine-ddi/engine-ddi.h"
#include <amd/vulkan/radv_bc250_history.h>
#include "../app-settings/app-settings.h"
#include <d3dkmthk.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <d3d12.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include "stdio-log.h"

namespace native12 {
namespace {
// Bounds of the retire hand-off (L3). A submission still runs the release sequence once this many releases
// are pending, or once no resource DDI has run it for this long, so memory a game destroys and never follows
// with another resource call is still returned. Trial 217 terminated about 0.6 allocations per frame, and its
// resource destroys ran on worker threads that also create; at that rate neither bound should be reached in
// steady state (expected, not measured). A create runs the sequence before it allocates, so an application
// that destroys and then creates at its budget gets the memory back first, as without the hand-off.
constexpr uint32_t kRetireBacklogBound=256;
constexpr uint32_t kRetireAgeBoundMs=250;
// Deferred replay: recording threads with a ring of their own (a game records on a handful), and the bytes of each
// ring. 4 MiB holds a frame of tens of thousands of small calls; a fuller ring makes its thread wait (counted).
constexpr uint32_t kReplayRings=8;
constexpr uint32_t kReplayRingBytes=4u<<20;
// Asynchronous pipeline compilation (BD-158): 0 asks engine-ddi for logical processors - 1 compile threads, which
// is what a cold shader load wants - one core stays for the thread that creates the pipelines.
constexpr uint32_t kPsoWorkers=0;
// The counters of the pool, written every half minute while pipelines are being made and never while the device is
// idle. The line at the device's destruction is not enough: Death Stranding exits without destroying its D3D12
// device at all (lab trials 598-600), so this is the line a game like it leaves behind.
constexpr uint32_t kPsoSummaryPeriodMs=30000;
void stage(const char* name,HRESULT result) noexcept {
    if(FAILED(result))ddi_failure_note(name,result);
    amdgpu_wddm_log::print("d3d12-engine %s result=%08lx\n",name,static_cast<unsigned long>(result));
    amdgpu_wddm_log::flush();
}
// BD-180: every error callback uses the same admitted-code boundary as a create slot (BD-075).
// Keep the engine's reason in the diagnostic; the runtime must not see an unclassified HRESULT and
// turn a refused operation into a critical driver failure.
HRESULT report_stage(const char* name,HRESULT raw) noexcept {
    const HRESULT admitted=ddi_admitted_create_failure(raw);
    if(FAILED(raw))ddi_failure_note(name,raw);
    amdgpu_wddm_log::print("d3d12-engine %s raw=%08lx admitted=%08lx\n",name,
        static_cast<unsigned long>(raw),static_cast<unsigned long>(admitted));
    amdgpu_wddm_log::flush();
    return admitted;
}
HRESULT vk_result(VkResult result) noexcept {
    switch(result){
    case VK_SUCCESS:return S_OK;
    case VK_ERROR_OUT_OF_HOST_MEMORY:case VK_ERROR_OUT_OF_DEVICE_MEMORY:return E_OUTOFMEMORY;
    case VK_ERROR_DEVICE_LOST:return DXGI_ERROR_DEVICE_REMOVED;
    default:return E_FAIL;
    }
}
// BD-223 R1: the kernel driver's current trailer decides which formats may be overlay planes. Do not use the
// copy from OpenAdapter: a failed query or an absent trailer must remove the bit, including after a mode change.
BOOL APIENTRY overlay_format(void* shell,DXGI_FORMAT format) {
    const auto* device=static_cast<const Device*>(shell);
    if(!device || !device->adapter)return FALSE;
    const auto& adapter=*device->adapter;
    const auto caps=query_scanout_caps(adapter.runtime,adapter.callbacks.pfnQueryAdapterInfoCb);
    return bc250_scanout_mpo_format(&caps,amdgpu_wddm_surface_format_by_dxgi(static_cast<unsigned>(format)))?TRUE:FALSE;
}
HRESULT configure_overlay_formats(engine_ddi::DeviceContext* context) noexcept {
    return engine_ddi::set_overlay_format_hook(context,overlay_format);
}
}
class DeviceEngine final {
    friend class DeviceEngineScope;
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
    friend void host_test_report_list_error(Device&,D3D12DDI_HRTCOMMANDLIST,HRESULT) noexcept;
#endif
    Device& device_;
    Adapter& adapter_;
    AdapterEngineAccess access_;
    bc250::umd::RuntimeDomain domain_;
    HostedDispatch dispatch_;
    HostedInstanceBootstrap bootstrap_;
    ID3D12Device* engine_{};
    BC250_VKD3D_SHELL_SERVICES services_{};
    engine_ddi::DeviceContext* context_{};
    std::unique_ptr<RuntimeHeapImports> imports_;
    std::unique_ptr<QueueEngineRegistry> queues_;
    std::unique_ptr<HostedQueue> queue_bridge_;
    // The per-application MaxFrameLatency gate of this device's presents (frame-latency.h).
    FrameLatency frame_latency_;
    // No entry lock: DDI entries of this device run at once on several threads (DeviceEngineScope).
    // active_ turns false once, at close or retain, after the runtime has ended every entry.
    std::atomic<bool> active_{true};
    bool replay_{};                             // the deferred-replay policy is on (open, close)
    bool pso_{};                                // the asynchronous pipeline-compile policy is on (open, close)
    ReplayLog replay_log_;                      // experiment replay-log: the replay lines' own file (replay-log.h)
    std::atomic<bool> binding_failed_{};
    std::atomic<UINT64> callback_sequence_{};
    // Lever L2 (experiment recording-bind): the binding Device::recording points to while it is published,
    // and whether the experiment is on for this device, read once at open.
    RecordingBinding recording_{};
    std::atomic<bool> recording_bind_{};
    // BD-506: Vulkan handles for allocating WDDM2 history-buffer VkDeviceMemory on the engine's VkDevice.
    VkDevice vk_device_{};
    PFN_vkAllocateMemory vk_allocate_memory_{};
    PFN_vkFreeMemory vk_free_memory_{};
    uint32_t history_mem_type_{UINT32_MAX};
    static int32_t dispatch(void* owner,uint32_t operation,void* argument) noexcept {
        auto& self=*static_cast<DeviceEngine*>(owner);
        if(!self.active_.load(std::memory_order_acquire))return static_cast<int32_t>(0xc000000du);
        // Start/end pairs reveal an unfinished callback without stopping the
        // kernel. IDs are local to this device; no handles/private payload.
        // Full trace mode only: a game makes thousands of these callbacks per frame, and the
        // unconditional formatting cost 15 % of this module's main-thread samples (native 164).
        // The sequence is counted in that mode only, so that callbacks on several threads do not
        // share a cache line for a number nobody reads.
        // With recording-bind the device's trace mode, read once, replaces the per-call read (L2).
        const bool traced=self.recording_bind_.load(std::memory_order_relaxed)?self.device_.trace_mode==1:
            ddi_trace_enabled();
        const UINT64 sequence=traced?self.callback_sequence_.fetch_add(1,std::memory_order_relaxed)+1:0;
        LARGE_INTEGER start{},end{};
        if(traced){
            QueryPerformanceCounter(&start);
            amdgpu_wddm_log::print("{\"event\":\"hosted-callback\",\"edge\":\"begin\",\"sequence\":%llu,\"op\":%u,\"qpc\":%lld,\"thread\":%lu}\n",
                sequence,operation,start.QuadPart,GetCurrentThreadId());amdgpu_wddm_log::flush();
        }
        int32_t result;
        bool heap=false;
        if(self.imports_ && argument && (operation==BC250_HOST_Lock2 || operation==BC250_HOST_Unlock2)){
            const auto allocation=operation==BC250_HOST_Lock2?static_cast<D3DKMT_LOCK2*>(argument)->hAllocation:
                static_cast<D3DKMT_UNLOCK2*>(argument)->hAllocation;
            heap=self.imports_->owns_allocation(allocation);
        }
        if(heap){
            const HRESULT hr=self.imports_->dispatch(operation,argument);
            result=self.dispatch_.complete_operation(operation,hr);
        } else result=HostedDispatch::dispatch(&self.dispatch_,operation,argument);
        if(result<0)ddi_chain_failure(heap?"hosted-heap-ntstatus":"hosted-ntstatus",static_cast<HRESULT>(result),operation);
        if(!traced)return result;
        QueryPerformanceCounter(&end);
        amdgpu_wddm_log::print("{\"event\":\"hosted-callback\",\"edge\":\"end\",\"sequence\":%llu,\"op\":%u,\"qpc\":%lld,\"status\":\"%08x\"}\n",
            sequence,operation,end.QuadPart,static_cast<unsigned>(result));
        amdgpu_wddm_log::flush();return result;
    }
    static HRESULT APIENTRY bind(void* owner,void* cookie,VkQueue queue) {
        auto& self=*static_cast<DeviceEngine*>(owner);
        HRESULT result=vk_result(self.bootstrap_.bind(queue,cookie));
        stage("BindQueue",result);return result;
    }
    static void APIENTRY unbind(void* owner,void*,VkQueue queue) {
        auto& self=*static_cast<DeviceEngine*>(owner);
        HRESULT result=vk_result(self.bootstrap_.unbind(queue));
        if(FAILED(result))self.binding_failed_.store(true);
        stage("UnbindQueue",result);
    }
    static bool borrow_backing(void* owner,D3DKMT_HANDLE handle) noexcept {
        auto& self=*static_cast<DeviceEngine*>(owner);
        return self.active_.load(std::memory_order_acquire) && self.imports_ && self.imports_->borrow_backing(handle);
    }
    static void return_backing(void* owner,D3DKMT_HANDLE handle) noexcept {
        auto& self=*static_cast<DeviceEngine*>(owner);
        if(self.imports_)self.imports_->return_backing(handle);
    }
    // BD-052: orders an internal submission of the engine or the ICD after the imports' own paging work
    // (heap-import.h, order_internal_submission). A device whose imports are gone has no paging work of its
    // own to order against, so there is nothing to wait for.
    static HRESULT order_submission(void* owner,HANDLE context,UINT64* synced) noexcept {
        auto& self=*static_cast<DeviceEngine*>(owner);
        if(!self.active_.load(std::memory_order_acquire) || !self.imports_)return S_FALSE;
        return self.imports_->order_internal_submission(context,synced);
    }
    static HRESULT queue_dispatch(void* owner,uint32_t op,void* arg) noexcept {
        auto& self=*static_cast<DeviceEngine*>(owner);
        return self.active_.load(std::memory_order_acquire) && self.queue_bridge_?
            HostedQueue::dispatch(self.queue_bridge_.get(),op,arg):E_NOTIMPL;
    }
    static HRESULT checked_close(engine_ddi::EngineQueue** queue) noexcept {
        if(!queue || !*queue)return E_INVALIDARG;
        auto owned=*queue;*queue=nullptr;
        return engine_ddi::destroy_engine_queue(owned)==engine_ddi::QueueClose::Retired?S_OK:DXGI_ERROR_DEVICE_REMOVED;
    }
    static HRESULT health(void* owner) noexcept {
        auto& self=*static_cast<DeviceEngine*>(owner);
        return self.active_.load(std::memory_order_acquire) && self.engine_?
            self.engine_->GetDeviceRemovedReason():DXGI_ERROR_DEVICE_REMOVED;
    }
    static void APIENTRY report_error(void* shell,HRESULT hr) {
        report_device_error(*static_cast<Device*>(shell),hr);
    }
    static void APIENTRY report_list_error(void* shell,D3D12DDI_HRTCOMMANDLIST list,HRESULT hr) {
        auto& device=*static_cast<Device*>(shell);
        if(device_engine_entered(device) && device.callbacks.pfnSetCommandListErrorCb) {
            const HRESULT admitted=report_stage("list-error",hr);
            device.callbacks.pfnSetCommandListErrorCb(list,admitted);
        }
        else report_device_error(device,hr);
    }
    // Deferred replay (engine-ddi set_replay_policy). A worker runs in this device's runtime domain and in the
    // hosted dispatch's worker scope, which admits only the device-level operations a recording call can make.
    static void APIENTRY replay_worker(void* shell,engine_ddi::ReplayBody body,void* ring) {
        auto& self=*static_cast<DeviceEngine*>(shell);
        bc250::umd::RuntimeDomain::Scope runtime(self.domain_);
        HostedDispatch::WorkerScope worker(self.dispatch_);
        HostedDispatch::AllocationTagScope tag_guard(self.dispatch_,0u);
        body(ring);
    }
    // Asynchronous pipeline compilation (engine-ddi set_pso_policy, BD-158). A compile thread needs the same scope
    // as a replay worker: the engine's pipeline create allocates device memory and uploads shader code through the
    // runtime callbacks of the hosted Vulkan driver, which is device-level work that HostedDispatch::worker_admits
    // allows, and it must make no context or queue operation and no error callback of its own.
    static void APIENTRY pso_worker(void* shell,engine_ddi::PsoBody body,void* job) {
        auto& self=*static_cast<DeviceEngine*>(shell);
        bc250::umd::RuntimeDomain::Scope runtime(self.domain_);
        HostedDispatch::WorkerScope worker(self.dispatch_);
        body(job);
    }
    static void APIENTRY replay_drained(void* shell) {static_cast<DeviceEngine*>(shell)->dispatch_.report_deferred_removal();}
    static void APIENTRY replay_log(void* shell,const char* line) {static_cast<DeviceEngine*>(shell)->replay_log_.write(line);}
    // BD-455: captures real WDDM internal allocations created and mapped on this thread's HostedDispatch during
    // shader-visible descriptor heap and query heap creation for D91 GetDebugAllocationInfo.
    static HRESULT APIENTRY capture_internal_allocations(
        void* shell_ctx,engine_ddi::InternalAllocationCaptureBody body,void* body_ctx,
        engine_ddi::InternalCapturedAllocation* out,uint32_t capacity,uint32_t* out_count) {
        static_assert(HostedDispatch::kMaxCapturedAllocations==engine_ddi::kMaxCapturedAllocations,
            "HostedDispatch and engine-ddi debug allocation capture capacities must match");
        if(out_count)*out_count=0;
        if(!body)return E_INVALIDARG;
        auto* self=static_cast<DeviceEngine*>(shell_ctx);
        if(!self)return body(body_ctx);
        const uint32_t cap=out?std::min<uint32_t>(capacity,HostedDispatch::kMaxCapturedAllocations):0u;
        HostedDispatch::CapturedAllocation raw[HostedDispatch::kMaxCapturedAllocations]{};
        uint32_t raw_count=0;
        HRESULT hr=S_OK;
        {
            HostedDispatch::AllocationCaptureScope scope(self->dispatch_,raw,cap,&raw_count);
            hr=body(body_ctx);
        }
        if(SUCCEEDED(hr) && out && out_count){
            const uint32_t count=std::min(raw_count,cap);
            for(uint32_t i=0;i<count;++i)
                out[i]={raw[i].handle,0u,raw[i].va,raw[i].bytes};
            *out_count=count;
        }
        return hr;
    }
    // BD-455 / Fast-Path 1D: zero-call TLS query for HostedDispatch CreateAllocation2 / RETAG syscalls, plus
    // live query for CommandPool / CommandAllocator D91 GetDebugAllocationInfo.
    static uint32_t current_alloc_tag(void* owner) noexcept {
        return engine_ddi::current_allocation_tag(owner);
    }
    static uint32_t APIENTRY query_tagged_allocations(
        void* shell_ctx,uint32_t tag,engine_ddi::InternalCapturedAllocation* out,uint32_t capacity) {
        auto* self=static_cast<DeviceEngine*>(shell_ctx);
        if(!self || !tag)return 0u;
        const uint32_t cap=out?std::min<uint32_t>(capacity,engine_ddi::kMaxDebugAllocations):0u;
        HostedDispatch::CapturedAllocation raw[engine_ddi::kMaxDebugAllocations]{};
        const uint32_t total=self->dispatch_.query_tagged_allocations(tag,out?raw:nullptr,cap);
        if(out){
            const uint32_t count=std::min(total,cap);
            for(uint32_t i=0;i<count;++i)
                out[i]={raw[i].handle,0u,raw[i].va,raw[i].bytes};
        }
        return total;
    }
    static UINT32 next_sequence(void* owner) noexcept {
        auto* self=static_cast<DeviceEngine*>(owner);
        return self?self->device_.next_render_cb_sequence():0x80000001u;
    }
    static HRESULT APIENTRY allocate_history_memory(void* shell_ctx,uint64_t byte_size,
                                                    engine_ddi::HistoryBufferMemory* out) {
        if(!shell_ctx || !out || !byte_size)return E_INVALIDARG;
        *out={};
        auto* self=static_cast<DeviceEngine*>(shell_ctx);
        if(!self->vk_device_ || !self->vk_allocate_memory_ || self->history_mem_type_==UINT32_MAX)return E_NOTIMPL;
        bc250_history_buffer_memory_info hist{};
        hist.sType=BC250_HISTORY_BUFFER_MEMORY_STYPE;
        hist.version=BC250_HISTORY_BUFFER_MEMORY_VERSION;
        hist.size=sizeof(hist);
        VkMemoryAllocateFlagsInfo flags{};
        flags.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
        flags.pNext=&hist;
        flags.flags=VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo info{};
        info.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        info.pNext=&flags;
        info.allocationSize=byte_size;
        info.memoryTypeIndex=self->history_mem_type_;
        VkDeviceMemory mem=VK_NULL_HANDLE;
        const VkResult vr=self->vk_allocate_memory_(self->vk_device_,&info,nullptr,&mem);
        if(vr!=VK_SUCCESS || !mem)return vk_result(vr);
        out->memory=mem;
        out->memory_type_index=self->history_mem_type_;
        out->reserved=0;
        out->byte_size=byte_size;
        return S_OK;
    }
    static void APIENTRY free_history_memory(void* shell_ctx,VkDeviceMemory memory) {
        auto* self=static_cast<DeviceEngine*>(shell_ctx);
        if(!self || !self->vk_device_ || !self->vk_free_memory_ || !memory)return;
        self->vk_free_memory_(self->vk_device_,memory,nullptr);
    }
    static uint32_t find_history_memory_type(PFN_vkGetInstanceProcAddr entry,VkInstance instance,
                                             VkPhysicalDevice physical) noexcept {
        const auto get_props=reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
            entry(instance,"vkGetPhysicalDeviceMemoryProperties"));
        if(!get_props)return UINT32_MAX;
        VkPhysicalDeviceMemoryProperties props{};
        get_props(physical,&props);
        constexpr VkMemoryPropertyFlags preferred=
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        constexpr VkMemoryPropertyFlags fallback=
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for(uint32_t i=0;i<props.memoryTypeCount;++i)
            if((props.memoryTypes[i].propertyFlags&preferred)==preferred)return i;
        for(uint32_t i=0;i<props.memoryTypeCount;++i)
            if((props.memoryTypes[i].propertyFlags&fallback)==fallback)return i;
        return UINT32_MAX;
    }
    static BOOL APIENTRY is_lost(void* shell) {
        auto& device=*static_cast<Device*>(shell);
        return !device.engine || device.lost.load() || device.engine->dispatch_.lost();
    }
    static HRESULT APIENTRY bind_list(void* shell,D3D12DDI_HRTCOMMANDLIST list,uint32_t index) {
        auto& device=*static_cast<Device*>(shell);
        if(index>1 || !list.handle || !device_engine_entered(device) || !device.callbacks.pfnSetCommandListDDITableCb)
            return E_INVALIDARG;
        AcquireSRWLockShared(&device.adapter->tables_lock);
        auto table=device.adapter->list_tables[index];
        ReleaseSRWLockShared(&device.adapter->tables_lock);
        if(!table.handle)return E_UNEXPECTED;
        device.callbacks.pfnSetCommandListDDITableCb(list,table);return S_OK;
    }
    static HRESULT APIENTRY allocate(void* shell,const engine_ddi::MemoryRequest* request,engine_ddi::ImportedMemory* memory) {
        const auto trace=ddi_trace_begin("shellAllocateMemory");
        auto& device=*static_cast<Device*>(shell);
        const HRESULT hr=device.engine && device.engine->imports_?device.engine->imports_->allocate(request,memory):E_UNEXPECTED;
        if(trace && ddi_trace_enabled() && request && device.engine && device.engine->imports_){
            // What was asked and where the import ended; the stage is where it returned, not a cause.
            const auto& r=device.engine->imports_->last_report();
            amdgpu_wddm_log::print("{\"event\":\"shell-memory-request\",\"flags\":%u,\"bytes\":%llu,\"alignment\":%llu,"
                "\"memory_type_bits\":%u,\"row_pitch\":%u,\"layout_size\":%llu,\"stage\":%u,\"memory_type\":%u,"
                "\"held\":%llu,\"address_alignment\":%llu,\"address\":%llu,\"status\":\"%08lx\"}\n",
                request->flags,static_cast<unsigned long long>(request->byte_size),
                static_cast<unsigned long long>(request->alignment),request->memory_type_bits,request->surface_row_pitch,
                static_cast<unsigned long long>(request->surface_layout_size),static_cast<unsigned>(r.stage),r.memory_type,
                static_cast<unsigned long long>(r.bytes),static_cast<unsigned long long>(r.alignment),
                static_cast<unsigned long long>(r.address),static_cast<unsigned long>(hr));
        }
        ddi_trace_end("shellAllocateMemory",trace,hr);
        return hr;
    }
    // BD-075: the open half. The span is what the lab's trace acceptance looks for, because the proof that an
    // open borrowed its memory is the absence of an allocate callback inside this span.
    static HRESULT APIENTRY adopt(void* shell,const engine_ddi::AdoptRequest* request,engine_ddi::ImportedMemory* memory) {
        const auto trace=ddi_trace_begin("shellAdoptMemory");
        auto& device=*static_cast<Device*>(shell);
        const HRESULT hr=device.engine && device.engine->imports_?device.engine->imports_->adopt(request,memory):E_UNEXPECTED;
        if(trace && ddi_trace_enabled() && request && device.engine && device.engine->imports_){
            const auto& r=device.engine->imports_->last_report();
            amdgpu_wddm_log::print("{\"event\":\"shell-memory-adopt\",\"flags\":%u,\"bytes\":%llu,\"alignment\":%llu,"
                "\"memory_type_bits\":%u,\"stage\":%u,\"memory_type\":%u,\"held\":%llu,\"address_alignment\":%llu,"
                "\"address\":%llu,\"status\":\"%08lx\"}\n",
                request->flags,static_cast<unsigned long long>(request->byte_size),
                static_cast<unsigned long long>(request->alignment),request->memory_type_bits,
                static_cast<unsigned>(r.stage),r.memory_type,static_cast<unsigned long long>(r.bytes),
                static_cast<unsigned long long>(r.alignment),static_cast<unsigned long long>(r.address),
                static_cast<unsigned long>(hr));
        }
        ddi_trace_end("shellAdoptMemory",trace,hr);
        return hr;
    }
    static HRESULT APIENTRY free(void* shell,const engine_ddi::ImportedMemory* memory) {
        const auto trace=ddi_trace_begin("shellFreeMemory");
        auto& device=*static_cast<Device*>(shell);
        const HRESULT hr=device.engine && device.engine->imports_?device.engine->imports_->free(memory):E_UNEXPECTED;
        if(trace && device.engine && device.engine->imports_){
            // Instrumentation item 5 of the trial 245 report: the address and size the release named, with
            // the time and thread, so that the line meets the kernel's paging journal (which records the
            // unmap and the destroy of the same VA) and the engine's release lines. In the full trace every
            // call prints; in the failures-only mode of the lab's game runs the line goes to the debugger
            // at powers of two of the free count, and whenever the quarantine let something go, so a game
            // adds a line per doubling and one per actual release, not one per frame.
            const auto& r=device.engine->imports_->last_free_report();
            static std::atomic<uint64_t> frees{};
            const uint64_t count=frees.fetch_add(1,std::memory_order_relaxed)+1;
            LARGE_INTEGER now{};QueryPerformanceCounter(&now);
            if(ddi_trace_enabled())
                amdgpu_wddm_log::print("{\"event\":\"shell-memory-free\",\"surface\":%u,\"stage\":%u,\"owner_expired\":%u,"
                    "\"gpu_va\":%llu,\"byte_size\":%llu,\"released\":%u,\"held_count\":%u,\"held_bytes\":%llu,"
                    "\"qpc\":%lld,\"thread\":%lu,\"status\":\"%08lx\"}\n",
                    unsigned(r.surface),static_cast<unsigned>(r.stage),unsigned(r.owner_expired),
                    static_cast<unsigned long long>(r.gpu_va),static_cast<unsigned long long>(r.byte_size),
                    r.released,r.held_count,static_cast<unsigned long long>(r.held_bytes),
                    now.QuadPart,GetCurrentThreadId(),static_cast<unsigned long>(hr));
            else if(ddi_trace_mode()==2 && (r.released || !(count&(count-1)))){
                char line[256];
                std::snprintf(line,sizeof(line),"amdgpu_wddm_d3d12 shell-memory-free n=%llu va=%llu bytes=%llu "
                    "stage=%u released=%u held=%u/%llu qpc=%lld thread=%lu status=%08lx\n",
                    static_cast<unsigned long long>(count),static_cast<unsigned long long>(r.gpu_va),
                    static_cast<unsigned long long>(r.byte_size),static_cast<unsigned>(r.stage),r.released,
                    r.held_count,static_cast<unsigned long long>(r.held_bytes),now.QuadPart,GetCurrentThreadId(),
                    static_cast<unsigned long>(hr));
                ddi_mode2_note(line);
            }
        }
        ddi_trace_end("shellFreeMemory",trace,hr);
        return hr;
    }
    static HRESULT APIENTRY evict_slab_allocation(void* shell,D3DKMT_HANDLE allocation,uint32_t count) {
        auto* device=static_cast<Device*>(shell);
        if(!device || !allocation || !count)return E_INVALIDARG;
        if(device->lost.load())return D3DDDIERR_DEVICEREMOVED;
        if(!device_engine_entered(*device))return E_UNEXPECTED;
        RuntimeResidency runtime(device->runtime,device->callbacks);
        D3DDDI_EVICT_FLAGS flags{};
        for(uint32_t i=0;i<count;++i){
            const D3DKMT_HANDLE handles[1]={allocation};
            const HRESULT hr=runtime.evict_after_gpu_retirement(handles,flags);
            if(hr!=S_OK)return FAILED(hr)?hr:E_UNEXPECTED;
            engine_note_runtime_eviction(*device,handles,1);
        }
        return S_OK;
    }
    static bool host_kernel_progress() noexcept {
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        return GetEnvironmentVariableA("BC250_PROGRESS_FENCE",nullptr,0)==0;
#else
        return true;
#endif
    }
public:
    DeviceEngine(Device& device,const AdapterEngineAccess& access) noexcept
      :device_(device),adapter_(*device.adapter),access_(access),
       dispatch_(domain_,device.adapter->contract.luid,device.runtime,device.callbacks,device.kernel_callbacks,
                 {this,nullptr,queue_dispatch,borrow_backing,return_backing,order_submission,next_sequence,
                  current_alloc_tag}),
       bootstrap_(access.driver_entry,device.adapter->contract.luid,this,this,dispatch,
                  device.adapter->instance_policy,host_kernel_progress()) {
        services_={sizeof(services_),this,bind,unbind};
    }
    static void clear_direct_on_remove(void* context) noexcept {
        engine_ddi::set_direct_entry(static_cast<engine_ddi::DeviceContext*>(context),false);
    }
    // L2: publishes this owner's recording binding in Device::recording when `on` and the device is not in
    // the full trace (mode 1, two lines per call), clears it otherwise. The failures-only mode 2 of the lab's
    // debugger runs keeps the binding: it writes nothing on success, and the fast path notes its own refusals
    // (EntryPolicy::fast_denied). Called once the engine is open, and with false before it closes.
    bool bind_recording(bool on) noexcept {
        ID3D12Device* direct_engine=ddi_experiment_off("direct-entry")?nullptr:engine_;
        recording_={this,&domain_,&bootstrap_,&active_,direct_engine};
        recording_bind_.store(on,std::memory_order_relaxed);
        const bool bind=on && device_.trace_mode!=1 && bootstrap_.valid();
        device_.recording=bind?&recording_:nullptr;
        if(bind){
            device_.on_remove_context=context_;
            device_.on_remove=clear_direct_on_remove;
            engine_ddi::set_direct_domain(context_,&domain_);
            engine_ddi::set_direct_entry(context_,!device_.lost.load(std::memory_order_relaxed));
        }else{
            engine_ddi::set_direct_entry(context_,false);
            engine_ddi::set_direct_domain(context_,nullptr);
            device_.on_remove=nullptr;
            device_.on_remove_context=nullptr;
        }
        return bind;
    }
    engine_ddi::DeviceContext* context() const noexcept {return context_;}
    QueueEngineRegistry* queues() const noexcept {return queues_.get();}
    RuntimeHeapImports* imports() const noexcept {return imports_.get();}
    void frame_gate(uint32_t latency) noexcept {frame_latency_.frame(dispatch_.progress_source(),latency);}
    bool entered() const noexcept {
        return active_.load(std::memory_order_acquire) && domain_.entered() && bootstrap_.entry()!=nullptr;
    }
    HRESULT open() noexcept {
        bc250::umd::RuntimeDomain::Scope runtime(domain_);
        HostedInstanceBootstrap::Scope hosted(bootstrap_);
        if(!hosted.entered())return E_UNEXPECTED;
        BC250_VKD3D_DEVICE_CREATE_INFO info{};
        info.Size=sizeof(info);info.AbiVersion=access_.functions.AbiVersion?access_.functions.AbiVersion:((1u<<16)|12u);
        info.GetInstanceProcAddr=hosted.entry();
        std::memcpy(&info.AdapterLuid,&adapter_.contract.luid,sizeof(info.AdapterLuid));
        info.MinimumFeatureLevel=D3D_FEATURE_LEVEL_11_0;
        info.QueueMode=BC250_VKD3D_QUEUE_MODE_INLINE;info.Services=&services_;
        info.InstanceMode=BC250_VKD3D_INSTANCE_MODE_PRIVATE;
        LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
        amdgpu_wddm_log::print("{\"event\":\"clock\",\"frequency\":%lld}\n",frequency.QuadPart);
        stage("CreateDevice-begin",S_OK);
        HRESULT result=access_.functions.CreateDevice(&info,__uuidof(ID3D12Device),reinterpret_cast<void**>(&engine_));
        stage("CreateDevice-end",result);
        if(result!=S_OK)return FAILED(result)?result:E_UNEXPECTED;
        if(!engine_ || !bootstrap_.instance() || dispatch_.lost())return E_UNEXPECTED;
        VkInstance instance{};VkPhysicalDevice physical{};VkDevice device{};UINT32 family{};
        result=access_.functions.GetVulkanHandles(engine_,&instance,&physical,&device,&family);
        if(result==S_OK && (instance!=bootstrap_.instance() || !physical || !device))result=E_UNEXPECTED;
        stage("GetVulkanHandles",result);
        if(result!=S_OK)return FAILED(result)?result:E_UNEXPECTED;
        imports_.reset(new(std::nothrow) RuntimeHeapImports(device_,domain_,physical,device,instance,hosted.entry(),this));
        if(!imports_)return E_OUTOFMEMORY;
        result=imports_->initialize();stage("HeapImports",result);if(result!=S_OK)return result;
        // The release gate's shell half (M15.8, F2 and F3): the device-wide progress of every context comes
        // from the hosted dispatch, which sees every progress publication the ICD makes. Bound before any
        // import exists, so no release can miss it.
        imports_->bind_progress(dispatch_.progress_source());
        {
            const auto& policy=imports_->policy();
            amdgpu_wddm_log::print("d3d12-engine import release policy progress_gate=%u depth=%u count_cap=%u "
                "age_ms=%u byte_cap=%llu\n",unsigned(policy.progress_gate),policy.quarantine_depth,
                policy.quarantine_count_cap,policy.quarantine_age_ms,
                static_cast<unsigned long long>(policy.quarantine_byte_cap));amdgpu_wddm_log::flush();
            char line[192];
            std::snprintf(line,sizeof(line),"amdgpu_wddm_d3d12 import release policy progress_gate=%u depth=%u "
                "count_cap=%u age_ms=%u byte_cap=%llu\n",unsigned(policy.progress_gate),policy.quarantine_depth,
                policy.quarantine_count_cap,policy.quarantine_age_ms,
                static_cast<unsigned long long>(policy.quarantine_byte_cap));
            ddi_mode2_note(line);
        }
        ddi_experiment_report();
        engine_ddi::EngineFuncs117 engine_funcs{};
        *engine_ddi::engine_funcs_ptr(&engine_funcs)=access_.functions;
#if !defined(BC250_VKD3D_ENGINE_FUNCS_SIZE_1_17)
        engine_funcs.GetLinearAlgebraMatrixConversionDestinationInfo=access_.linear_algebra_funcs.get_dest_info;
        engine_funcs.ConvertLinearAlgebraMatrix=access_.linear_algebra_funcs.convert_matrix;
#endif
        engine_ddi::ContextCreateInfo context{};
        context.size=sizeof(context);context.boundary_revision=engine_ddi::kBoundaryRevision;
        context.memory_mode=engine_ddi::MemoryMode::RuntimeBacked;
        context.ddi_interface=D3D12DDI_INTERFACE_VERSION_R8;context.ddi_version=device_.ddi_version;
        context.engine_device=engine_;context.engine_funcs=engine_ddi::engine_funcs_ptr(&engine_funcs);
        context.hooks={sizeof(context.hooks),&device_,report_error,report_list_error,is_lost,bind_list,allocate,free,
                       adopt};
        result=engine_ddi::create_device_context(&context,&context_);stage("DeviceContext",result);
        if(result!=S_OK)return result;
        if(access_.caps){
            result=engine_ddi::set_surface_layouts(context_,access_.caps);stage("SurfaceLayouts",result);
            if(result!=S_OK)return result;
        }
        // BD-373: the device identity of the ENGINE LAYOUT open, from the engine's own physical device. Without it
        // the open of such a shared resource is refused by name and the device is otherwise unchanged, so a query
        // that gives no UUID is a stage line, not a failed device.
        {
            engine_ddi::DeviceIdentity identity{};identity.size=sizeof(identity);
            const auto properties2=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                hosted.entry()(instance,"vkGetPhysicalDeviceProperties2"));
            HRESULT known=E_NOINTERFACE;
            if(properties2){
                VkPhysicalDeviceIDProperties id{};id.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
                VkPhysicalDeviceProperties2 props{};props.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;props.pNext=&id;
                properties2(physical,&props);
                std::memcpy(identity.device_uuid,id.deviceUUID,sizeof(identity.device_uuid));
                std::memcpy(identity.driver_uuid,id.driverUUID,sizeof(identity.driver_uuid));
                known=engine_ddi::set_device_identity(context_,&identity);
                // BD-373 step 5: committed GPU-only buffers carry the ENGINE LAYOUT record, which needs this
                // identity. engine-layout-buffers-off (ddi-trace.h) turns it off.
                if(known==S_OK && imports_ && !ddi_experiment_off("engine-layout-buffers"))
                    imports_->write_engine_layout_buffers(identity.device_uuid,identity.driver_uuid);
            }
            stage("DeviceIdentity",known);
        }
        result=configure_overlay_formats(context_);stage("OverlayFormats",result);
        if(result!=S_OK)return result;
        result=engine_ddi::set_internal_allocation_capture_hook(context_,capture_internal_allocations,this);
        stage("InternalAllocCapture",result);
        if(result!=S_OK)return result;
        result=engine_ddi::set_allocation_tag_tls_hooks(context_,query_tagged_allocations,this);
        stage("AllocTagHooks",result);
        if(result!=S_OK)return result;
        // Wire WDDM2 history-buffer memory hooks (ABI 1.15+) and fused submission-timeline retirement hooks (ABI 1.16+).
        {
            const bool abi115=access_.functions.AbiVersion>=((1u<<16)|15u) &&
                access_.functions.Size>=BC250_VKD3D_ENGINE_FUNCS_SIZE_1_15 &&
                access_.functions.WriteTimestamp && access_.functions.ExecuteBundleWithTimestamps &&
                access_.functions.ExecuteCommandListsWithMarkers;
            const auto get_dev_proc=reinterpret_cast<PFN_vkGetDeviceProcAddr>(
                hosted.entry()(instance,"vkGetDeviceProcAddr"));
            const auto query_hist=get_dev_proc
                ? reinterpret_cast<PFN_bc250_query_history_buffer_support>(
                      get_dev_proc(device,BC250_HISTORY_BUFFER_SUPPORT_QUERY_NAME))
                : reinterpret_cast<PFN_bc250_query_history_buffer_support>(
                      hosted.entry()(instance,BC250_HISTORY_BUFFER_SUPPORT_QUERY_NAME));
            bc250_history_buffer_support support{};
            support.revision=BC250_HISTORY_BUFFER_SUPPORT_REVISION;
            support.size=sizeof(support);
            const bool supported=abi115 && query_hist && query_hist(device,&support)==VK_SUCCESS && support.supported==1u;
            if(supported){
                const auto alloc_fn=get_dev_proc
                    ? reinterpret_cast<PFN_vkAllocateMemory>(get_dev_proc(device,"vkAllocateMemory"))
                    : reinterpret_cast<PFN_vkAllocateMemory>(hosted.entry()(instance,"vkAllocateMemory"));
                const auto free_fn=get_dev_proc
                    ? reinterpret_cast<PFN_vkFreeMemory>(get_dev_proc(device,"vkFreeMemory"))
                    : reinterpret_cast<PFN_vkFreeMemory>(hosted.entry()(instance,"vkFreeMemory"));
                const uint32_t mem_type=find_history_memory_type(hosted.entry(),instance,physical);
                if(alloc_fn && free_fn && mem_type!=UINT32_MAX){
                    vk_device_=device;
                    vk_allocate_memory_=alloc_fn;
                    vk_free_memory_=free_fn;
                    history_mem_type_=mem_type;
                    result=engine_ddi::set_history_buffer_hooks(context_,allocate_history_memory,free_history_memory,this);
                    stage("HistoryBufferHooks",result);
                    if(result!=S_OK)return result;
                }
            }
            const bool abi116=access_.functions.AbiVersion>=((1u<<16)|16u) &&
                access_.functions.Size>=sizeof(BC250_VKD3D_ENGINE_FUNCS) &&
                access_.functions.GetQueueSubmissionTimeline &&
                access_.functions.QueryQueueSubmissionState;
            if(abi116){
                const auto get_val=get_dev_proc
                    ? reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(get_dev_proc(device,"vkGetSemaphoreCounterValue"))
                    : reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(hosted.entry()(instance,"vkGetSemaphoreCounterValue"));
                const auto wait_sem=get_dev_proc
                    ? reinterpret_cast<PFN_vkWaitSemaphores>(get_dev_proc(device,"vkWaitSemaphores"))
                    : reinterpret_cast<PFN_vkWaitSemaphores>(hosted.entry()(instance,"vkWaitSemaphores"));
                if(get_val && wait_sem){
                    result=engine_ddi::set_submission_timeline_hooks(context_,device,get_val,wait_sem);
                    stage("SubmissionTimelineHooks",result);
                    if(result!=S_OK)return result;
                }
            }
        }
        // Raytracing tier 1.2 in the slots, where the engine device has it; the caps half is in adapter-caps.cpp, and
        // the lab switch raytracing-tier12-off turns both off (a release build drops the name).
        result=engine_ddi::set_raytracing_tier12_commands(context_,!ddi_experiment("raytracing-tier12-off"));
        stage("RaytracingTier12",result);
        if(result!=S_OK)return result;
        // The engine-ddi half of the release gate (M15.8, F1): two-phase retirement, on unless the
        // experiment release-two-phase-off says otherwise. Set before any queue exists, like the policy
        // below; engine-ddi's own default is one phase, so the switch alone decides.
        {
            engine_ddi::ReleasePolicy policy{};
            policy.size=sizeof(policy);
            policy.two_phase=ddi_experiment("release-two-phase-off")?0u:1u;
            result=engine_ddi::set_release_policy(context_,&policy);stage("ReleasePolicy",result);
            if(result!=S_OK)return result;
        }
        // Lever L3, on unless the experiment retire-handoff-off says otherwise: submissions leave the release
        // sequence to the resource DDIs, within kRetireBacklogBound and kRetireAgeBoundMs (engine-ddi.h,
        // set_retire_policy). engine-ddi's own default keeps the sequence, so this call alone decides.
        // Set before any queue exists.
        if(!ddi_experiment_off("retire-handoff")){
            engine_ddi::RetirePolicy policy{};
            policy.size=sizeof(policy);policy.handoff=1;
            policy.backlog_bound=kRetireBacklogBound;policy.age_bound_ms=kRetireAgeBoundMs;
            result=engine_ddi::set_retire_policy(context_,&policy);stage("RetireHandoff",result);
            if(result!=S_OK)return result;
        }
        // Deferred replay, on unless the experiment deferred-replay-off says otherwise: recording calls go to
        // a ring of the recording thread, and a worker thread per ring makes the engine calls (engine-ddi.h,
        // set_replay_policy). Off, neither exists. Set before any queue or list exists. With the experiment
        // replay-log, the replay lines also go to a file of their own (replay-log.h), for a game whose stderr
        // nobody reads.
        if(!ddi_experiment_off("deferred-replay")){
            engine_ddi::ReplayPolicy policy{};
            policy.size=sizeof(policy);policy.enabled=1;policy.rings=kReplayRings;policy.ring_bytes=kReplayRingBytes;
            policy.shell=this;policy.worker=replay_worker;policy.drained=replay_drained;
            if(ddi_experiment("replay-log") && replay_log_.open_for_process())policy.log=replay_log;
            result=engine_ddi::set_replay_policy(context_,&policy);stage("DeferredReplay",result);
            if(result!=S_OK)return result;
            replay_=true;
            ddi_mode2_note("amdgpu_wddm_d3d12 deferred-replay on\n");
            if(!ddi_experiment_off("adaptive-replay")){
                uint32_t inline_ops=engine_ddi::kDefaultAdaptiveReplayInlineOps;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
                {
                    char raw[16]{};
                    const DWORD n=GetEnvironmentVariableA("BC250_REPLAY_INLINE_OPS",raw,sizeof(raw));
                    if(n>0 && n<sizeof(raw)){
                        char* end=nullptr;
                        const unsigned long v=std::strtoul(raw,&end,10);
                        if(end && !*end && v<=engine_ddi::kMaxAdaptiveReplayInlineOps)
                            inline_ops=static_cast<uint32_t>(v);
                    }
                }
#endif
                result=engine_ddi::set_replay_inline_threshold(context_,inline_ops);
                stage("AdaptiveReplay",result);
                if(result!=S_OK)return result;
                ddi_mode2_note("amdgpu_wddm_d3d12 adaptive-replay on\n");
            }
        }
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        if(ddi_experiment("null-draw-ceiling")){
            result=engine_ddi::set_null_draw_ceiling(context_,true);stage("NullDrawCeiling",result);
            if(result!=S_OK)return result;
            ddi_mode2_note("amdgpu_wddm_d3d12 null-draw-ceiling on\n");
        }
#endif
        // 64-bit default gated by the UMD-local (vendor, device) table (Phoenix ON by default; other parts OFF until
        // measured). Lab builds also accept shadow-primary to force it on for hardware trials; shadow-primary-off
        // disables it in both flavours.
        {
            bool want_shadow=false;
            if constexpr (sizeof(void*)==8){
                const uint32_t dev_id=device_.adapter ? device_.adapter->contract.caps.device.device_id : 0u;
                want_shadow=engine_ddi::shadow_primary_default_for_device(0x1002u,dev_id);
            }
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
            if(ddi_experiment("shadow-primary"))want_shadow=true;
#endif
            if(ddi_experiment_off("shadow-primary"))want_shadow=false;
            if(want_shadow){
                result=engine_ddi::set_shadow_primary(context_,true);stage("ShadowPrimary",result);
                if(result!=S_OK)return result;
                ddi_mode2_note("amdgpu_wddm_d3d12 shadow-primary on\n");
            }
        }
        // Asynchronous pipeline compilation, on unless the experiment async-pso-off says otherwise (BD-158,
        // engine-ddi.h set_pso_policy): pfnCreatePipelineState validates and copies on the calling thread and
        // returns S_OK, and the engine's create runs on a process-wide pool, so a game that creates its pipelines
        // from one thread compiles them on every core. Set before any pipeline exists. The counters go to this
        // shell's log at the device's destruction, every kPsoSummaryPeriodMs while pipelines are being made, and
        // from DllMain when this DLL is unloaded without a device destruction at all (adapter.cpp).
        if(!ddi_experiment_off("async-pso")){
            engine_ddi::PsoPolicy policy{};
            policy.size=sizeof(policy);policy.enabled=1;policy.workers=kPsoWorkers;
            policy.summary_period_ms=kPsoSummaryPeriodMs;
            policy.shell=this;policy.run=pso_worker;policy.drained=replay_drained;
            result=engine_ddi::set_pso_policy(context_,&policy);stage("AsyncPso",result);
            if(result!=S_OK)return result;
            pso_=true;
            ddi_mode2_note("amdgpu_wddm_d3d12 async-pso on\n");
        }
        // Temporary residency protection for dedicated committed RT/DS initializations: wired unconditionally
        // on both x64 and x86, whether private-slab is enabled or not, and independent of residency_hold.
        result=engine_ddi::set_residency_evict_hook(context_,evict_slab_allocation,&device_);
        stage("ResidencyEvictHook",result);
        if(result!=S_OK)return result;
        // Wave 9B: PrivateCommittedSlabPool suballocates eligible private GPU-only committed textures and RTAS
        // buffers <= 2 MiB inside 16 MiB 2 MiB-aligned slabs on 64-bit processes (32-bit stays dedicated to preserve
        // BD-210 VA headroom). Slab residency (virgin_hold and !ever_evicted) requires import_memory's residency hold,
        // so gate on imports_->policy().residency_hold (true in all release builds; guards lab import-residency-release-on).
        // private-slab-off (ddi-trace.h) disables it for bisect/rollback.
        if constexpr (sizeof(void*)==8){
            if(!ddi_experiment_off("private-slab") && imports_->policy().residency_hold){
                engine_ddi::SlabPoolPolicy policy{};
                policy.size=sizeof(policy);policy.enabled=1;
                policy.slab_bytes=uint64_t{16}<<20;policy.max_item_bytes=uint64_t{2}<<20;
                policy.max_cached_empty=0;
                policy.evict_cookie=&device_;
                policy.evict_slab=evict_slab_allocation;
                result=engine_ddi::set_slab_pool_policy(context_,&policy);stage("SlabPool",result);
                if(result!=S_OK)return result;
                ddi_mode2_note("amdgpu_wddm_d3d12 private-slab on\n");
            }
        }
        auto ops=QueueEngineOps::native();ops.close=checked_close;ops.check_health=health;ops.health_cookie=this;
        queues_.reset(new(std::nothrow) QueueEngineRegistry(device_,context_,ops));
        if(!queues_)return E_OUTOFMEMORY;
        queue_bridge_.reset(new(std::nothrow) HostedQueue(domain_,*queues_,device_,order_submission,this));
        return queue_bridge_?S_OK:E_OUTOFMEMORY;
    }
    bool close() noexcept {
        bc250::umd::RuntimeDomain::Scope runtime(domain_);
        HostedInstanceBootstrap::Scope hosted(bootstrap_);
        if(!hosted.entered())return false;
        // The replay workers drain and stop first: their pending calls use the engine, the context and the dispatch.
        if(replay_ && context_){
            engine_ddi::ReplayPolicy off{};off.size=sizeof(off);
            HRESULT hr=engine_ddi::set_replay_policy(context_,&off);stage("DeferredReplay-off",hr);
            if(hr!=S_OK)return false;
            replay_=false;
        }
        // Then the compile pool: every pipeline of this device is destroyed by now, so this ends nothing but the
        // pool membership, and writes the counters.
        if(pso_ && context_){
            engine_ddi::PsoPolicy off{};off.size=sizeof(off);
            HRESULT hr=engine_ddi::set_pso_policy(context_,&off);stage("AsyncPso-off",hr);
            if(hr!=S_OK)return false;
            pso_=false;
        }
        if(queues_){unsigned unresolved=0;
            HRESULT hr=queues_->discard_retired_metadata(unresolved);stage("QueueMetadata",hr);
            if(hr!=S_OK || unresolved)return false;
        }
        if(context_){
            uint32_t live=0;HRESULT hr=engine_ddi::destroy_device_context(context_,&live);
            amdgpu_wddm_log::print("d3d12-engine DeviceContext-close result=%08lx live=%u\n",static_cast<unsigned long>(hr),live);
            amdgpu_wddm_log::flush();if(hr!=S_OK)return false;context_=nullptr;
        }
        if(imports_){HRESULT hr=imports_->close_after_engine_retirement();stage("HeapImports-close",hr);if(hr!=S_OK)return false;}
        if(engine_){
            auto engine=engine_;engine_=nullptr;
            const ULONG references=engine->Release();
            stage("ReleaseDevice",references?E_UNEXPECTED:S_OK);
            if(references)return false;
        }
        const bool closed=bootstrap_.closed();
        unsigned unresolved=dispatch_.discard_metadata();
        if(queue_bridge_)unresolved+=queue_bridge_->discard_metadata();
        active_.store(false,std::memory_order_release);
        const bool binding_failed=binding_failed_.load();
        amdgpu_wddm_log::print("d3d12-engine teardown instance_closed=%u binding_failed=%u unresolved=%u\n",
            unsigned(closed),unsigned(binding_failed),unresolved);amdgpu_wddm_log::flush();
        // Retain owner/code on uncertain unbind even if the engine discarded its instance.
        return closed && !binding_failed && unresolved==0;
    }
    void retain() noexcept {
        // Callback authority expires with the runtime Device. Keep storage/code
        // alive, but make any late callback fail before invoking that runtime.
        active_.store(false,std::memory_order_release);dispatch_.discard_metadata();
        if(imports_)imports_->discard_metadata();
        if(queue_bridge_)queue_bridge_->discard_metadata();
        ++adapter_.retained_engines;
        HMODULE pinned{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&stage),&pinned);
        stage("Owner-retained",E_UNEXPECTED);
    }
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
    HRESULT host_test_open(VkPhysicalDevice physical,VkDevice device) noexcept {
        bc250::umd::RuntimeDomain::Scope runtime(domain_);
        HostedInstanceBootstrap::Scope hosted(bootstrap_);
        if(!hosted.entered())return E_UNEXPECTED;
        auto create=reinterpret_cast<PFN_vkCreateInstance>(hosted.entry()(VK_NULL_HANDLE,"vkCreateInstance"));
        VkInstanceCreateInfo info{};info.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        VkInstance instance{};
        if(!create || create(&info,nullptr,&instance)!=VK_SUCCESS || !instance || instance!=bootstrap_.instance())
            return E_FAIL;
        imports_.reset(new(std::nothrow) RuntimeHeapImports(device_,domain_,physical,device,instance,hosted.entry(),this));
        if(!imports_)return E_OUTOFMEMORY;
        return imports_->initialize();
    }
    void host_test_adapter_list(const bc250::umd::AdapterPresenceKmt* kmt) noexcept {
        dispatch_.set_adapter_presence_kmt(kmt);dispatch_.adapter_check_due();
    }
    void host_test_destroy_instance() noexcept {
        bc250::umd::RuntimeDomain::Scope runtime(domain_);
        HostedInstanceBootstrap::Scope hosted(bootstrap_);
        const VkInstance instance=bootstrap_.instance();
        if(!hosted.entered() || !instance)return;
        auto destroy=reinterpret_cast<PFN_vkDestroyInstance>(hosted.entry()(instance,"vkDestroyInstance"));
        if(destroy)destroy(instance,nullptr);
    }
#endif
};
HRESULT create_device_engine(Device& device) noexcept {
    if(device.engine)return E_UNEXPECTED;
    AdapterEngineAccess access{};
    HRESULT result=get_adapter_engine(*device.adapter,&access);
    stage("AdapterEngine",result);if(FAILED(result))return result;
    device.trace_mode=ddi_trace_mode();device.recording=nullptr;
    auto owner=new(std::nothrow) DeviceEngine(device,access);if(!owner)return E_OUTOFMEMORY;
    device.engine=owner;
    // Scope engine environment variables strictly around owner->open() AFTER get_adapter_engine() has returned
    // and released adapter.caps_lock, keeping lock order strictly adapter.caps_lock -> env_lock() with no nesting.
    {
        namespace as=amdgpu_wddm::app_settings;
        const as::Settings& settings=device.settings();
        try {
            const as::ScopedEnvPair engine_env(
                "VKD3D_SAMPLER_ANISOTROPY",as::vkd3d_anisotropy(settings),as::ScopedEnv::Mode::Replace,
                "BC250_LINEAR_ALGEBRA_EMU",as::vkd3d_linear_algebra_emu(settings),as::ScopedEnv::Mode::IfUnset);
            result=owner->open();
        } catch(...) {
            result=E_OUTOFMEMORY;
        }
    }
    if(result==S_OK){
        // The device handle reaches the runtime only after this DDI returns, so no entry sees it change.
        // Lever L2 is on unless the experiment recording-bind-off says otherwise. S_FALSE here is the full
        // trace (mode 1) refusing the binding, not a failure: bind_recording explains why.
        if(!ddi_experiment_off("recording-bind")){
            const bool bound=owner->bind_recording(true);
            stage("RecordingBind",bound?S_OK:S_FALSE);
            // The lab's game runs capture the debugger log of trace mode 2, not stderr (the retire hand-off's
            // policy line reaches it through engine-ddi's log_line).
            if(bound)ddi_mode2_note("amdgpu_wddm_d3d12 recording-bind bound\n");
        }
        return S_OK;
    }
    if(owner->close())delete owner;else owner->retain();
    device.engine=nullptr;return result;
}
void destroy_device_engine(Device& device) noexcept {
    auto owner=device.engine;if(!owner)return;
    // DestroyDevice runs after every other entry of the device has returned: no recording entry holds it.
    owner->bind_recording(false);
    if(owner->close())delete owner;else owner->retain();
    device.engine=nullptr;
}
engine_ddi::DeviceContext* engine_context(Device& device) noexcept {return device.engine?device.engine->context():nullptr;}
QueueEngineRegistry* engine_queues(Device& device) noexcept {return device.engine?device.engine->queues():nullptr;}
RuntimeHeapImports* engine_imports(Device& device) noexcept {return device.engine?device.engine->imports():nullptr;}
void engine_note_runtime_residency(Device& device,const D3DKMT_HANDLE* allocations,unsigned count) noexcept {
    if(auto* imports=engine_imports(device))imports->note_runtime_residency(allocations,count);
}
void engine_note_runtime_eviction(Device& device,const D3DKMT_HANDLE* allocations,unsigned count) noexcept {
    if(auto* imports=engine_imports(device))imports->note_runtime_eviction(allocations,count);
}
// latency 0 is the default of every release: one test, and this present leaves the shell exactly as it did in b23.
void engine_frame_gate(Device& device,uint32_t latency) noexcept {
    if(!latency || !device.engine)return;
    device.engine->frame_gate(latency);
}
bool device_engine_entered(Device& device) noexcept {return device.engine && device.engine->entered();}
void report_device_error(Device& device,HRESULT hr) noexcept {
    const HRESULT admitted=report_stage("DDI-error",hr);
    if(hr==DXGI_ERROR_DEVICE_REMOVED || hr==DXGI_ERROR_DEVICE_HUNG || hr==DXGI_ERROR_DEVICE_RESET || hr==D3DDDIERR_DEVICEREMOVED){
        device.lost.store(true);
        engine_ddi::set_direct_entry(engine_context(device),false);
    }
    // Reported on every failing call, also after the loss (see Device::remove).
    if(device_engine_entered(device) && device.callbacks.pfnSetErrorCb)
        device.callbacks.pfnSetErrorCb(device.runtime,admitted);
}
// Every field this reads is either immutable while the device lives (device.engine, the domain and the
// bootstrap) or per thread (the three scopes), so entries of one device on several threads do not wait
// for each other here.
DeviceEngineScope::DeviceEngineScope(Device& device) noexcept {
    auto owner=device.engine;
    if(!owner || !owner->active_.load(std::memory_order_acquire) || (current_ && current_!=owner))return;
    runtime_.emplace(owner->domain_);hosted_.emplace(owner->bootstrap_);
    if(!hosted_->entered()){hosted_.reset();runtime_.reset();return;}
    owner_=owner;previous_=current_;current_=owner;
}
DeviceEngineScope::~DeviceEngineScope() noexcept {
    if(!owner_)return;
    hosted_.reset();runtime_.reset();current_=previous_;
}
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
HRESULT host_test_configure_overlay_formats(engine_ddi::DeviceContext* context) noexcept {
    return configure_overlay_formats(context);
}
void host_test_report_list_error(Device& device,D3D12DDI_HRTCOMMANDLIST list,HRESULT hr) noexcept {
    DeviceEngine::report_list_error(&device,list,hr);
}
HRESULT host_test_open_device_engine(Device& device,PFN_vkGetInstanceProcAddr icd,VkPhysicalDevice physical,
                                     VkDevice vk_device) noexcept {
    if(device.engine || !device.adapter || !icd)return E_UNEXPECTED;
    AdapterEngineAccess access{};access.driver_entry=icd;
    device.trace_mode=ddi_trace_mode();device.recording=nullptr;
    auto owner=new(std::nothrow) DeviceEngine(device,access);if(!owner)return E_OUTOFMEMORY;
    device.engine=owner;
    const HRESULT result=owner->host_test_open(physical,vk_device);
    if(result!=S_OK)(void)host_test_close_device_engine(device);
    return result;
}
void host_test_adapter_list(Device& device,const bc250::umd::AdapterPresenceKmt* kmt) noexcept {
    if(device.engine)device.engine->host_test_adapter_list(kmt);
}
bool host_test_bind_recording(Device& device,bool on) noexcept {
    return device.engine && device.engine->bind_recording(on);
}
bool host_test_close_device_engine(Device& device) noexcept {
    auto owner=device.engine;if(!owner)return false;
    owner->bind_recording(false);
    owner->host_test_destroy_instance();
    const bool closed=owner->close();
    if(closed)delete owner;else owner->retain();
    device.engine=nullptr;return closed;
}
#endif
}
