// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "heap-import.h"
#include "device-state.h"
#include "allocation-request.h"
#include "heap-access.h"
#include "present-copy.h"
#include "ddi-trace.h"
#include "scanout-mode.h"
#include "shared-buffer-record.h"
#include "srw-lock.h"
#include <bc250_host_bootstrap.h>
#include <d3dkmthk.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <new>
namespace native12 {
namespace {
HRESULT from_vk(VkResult r) noexcept {
    if(r==VK_SUCCESS)return S_OK;
    if(r==VK_ERROR_OUT_OF_HOST_MEMORY || r==VK_ERROR_OUT_OF_DEVICE_MEMORY)return E_OUTOFMEMORY;
    if(r==VK_ERROR_DEVICE_LOST)return DXGI_ERROR_DEVICE_REMOVED;
    return E_FAIL;
}
// One line for every change of the scan-out answer: a trial must be able to read which clause decided each
// chain a game made, now that the request is the default and every primary asks the question (M15.14
// increment 3). A game that recreates the same chain at the same mode adds nothing; a resize, a mode change,
// a format change or a different answer adds one line. The budget bounds a game that alternates forever,
// and the last line of the budget says that it ran out, so a quiet log is never mistaken for a quiet game.
// desktop is the word of bc250_desktop_route_text for the compositor's record ("not-read" when the off
// switch stopped the decision before it), and desktop_pid the compositor that wrote it. modes is what the
// kernel driver's mode list said about a chain that is not the committed mode (scanout_mode_list_text).
void scanout_note(const ScanoutDecision& decision,const bc250_scanout_caps& caps,unsigned long force_cpu,
                  const char* desktop,unsigned desktop_pid,ScanoutModeList modes,
                  unsigned dxgi,unsigned width,unsigned height,unsigned pitch) noexcept {
    unsigned long long key=1469598103934665603ull;                    // FNV-1a over the fields the line prints
    const unsigned long long words[]={unsigned(decision.reason),unsigned(decision.switch_state),width,height,
        pitch,dxgi,caps.flags,caps.post_width,caps.post_height,force_cpu,desktop_pid,unsigned(modes)};
    for(const unsigned long long word:words)
        for(unsigned i=0;i<8;++i)key=(key^((word>>(i*8))&0xFFu))*1099511628211ull;
    for(const char* c=desktop;*c;++c)key=(key^static_cast<unsigned char>(*c))*1099511628211ull;
    static std::atomic<unsigned long long> last{0};
    static std::atomic_int budget{64};
    if(last.exchange(key,std::memory_order_relaxed)==key)return;
    const int left=budget.fetch_sub(1,std::memory_order_relaxed);
    if(left<=0)return;
    char text[320];
    std::snprintf(text,sizeof(text),
        "M15.14 scanout %s switch=%s chain=%ux%u pitch=%u format=%u caps=%08lX source=%ux%u forcecpu=%lu "
        "desktop=%s desktop_pid=%u modes=%s%s\n",
        scanout_stand_down_text(decision.reason),scanout_switch_text(decision.switch_state),width,height,
        pitch,dxgi,static_cast<unsigned long>(caps.flags),caps.post_width,caps.post_height,force_cpu,
        desktop,desktop_pid,scanout_mode_list_text(modes),left==1?" budget-spent":"");
    OutputDebugStringA(text);
}
// private-tiled (heap-import.h, EnvelopeCreate::Probe): one line for each texture of the shareable envelope, on
// the debugger channel and the log sink, so that a trial reads which textures stayed tiled and which ones the
// runtime's refusal made shared surfaces. The switch reads a measurement of the runtime, so the result of each
// create must be visible without a trace build. The line also carries the two fields of the allocate callback
// that this driver sends as zero and that no document describes as outputs: the allocation's information flags
// (DDI 0114 names a bit 0x8 SHARED there) and the reserved hKMResource, as 0 or 1. If the runtime writes one of
// them for a shared resource only, that is a signal a later change can read. The budget bounds a game that
// creates textures without end; the last line of the budget says so.
void envelope_note(bool shared,const D3D12DDIARG_CREATERESOURCE_0088& r,uint64_t bytes,unsigned returned_flags,
                   bool returned_resource) noexcept {
#if !defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if(!ddi_trace_mode())return;
#endif
    static std::atomic_int budget{64};
    const int left=budget.fetch_sub(1,std::memory_order_relaxed);
    if(left<=0)return;
    char text[320];
    std::snprintf(text,sizeof(text),
        "private-tiled: %s (format %u, %llux%u, flags 0x%x, %llu bytes; after the allocate callback: "
        "allocation flags 0x%x, kernel resource %u)%s",
        shared?"the runtime refused the ordinary allocation, shared linear surface"
              :"the runtime accepted the ordinary allocation, the texture stays tiled",
        unsigned(r.Format),static_cast<unsigned long long>(r.Width),r.Height,unsigned(r.Flags),
        static_cast<unsigned long long>(bytes),returned_flags,returned_resource?1u:0u,
        left==1?" budget-spent":"");
    amdgpu_wddm_log::print("amdgpu_wddm_d3d12: %s\n",text);
    char line[352];
    std::snprintf(line,sizeof(line),"amdgpu_wddm_d3d12 %s\n",text);
    OutputDebugStringA(line);
}
}
// The creating thread owns allocation, mapping and imported until the record is handed to the engine
// (retired false); after that only the releasing thread touches them. The flags below next are read and
// written under lock_, and so is the handle other threads look the record up by.
struct RuntimeHeapImports::Record {
    RuntimeAllocation allocation;
    GpuMapping mapping;
    engine_ddi::ImportedMemory imported{};
    Record* prev{};
    Record* next{};
    Record* handle_prev{};
    Record* handle_next{};
    Record* cookie_prev{};
    Record* cookie_next{};
    // The quarantine's own fields, written once at the deposit (ImportReleasePolicy): the release's
    // position in the deposit order, the tick it was made at, what it holds, and the device-wide
    // progress it must outlive. Only drain() reads them.
    uint64_t deposit{},tick{},bytes{},gpu_va{};
    ProgressSnapshot progress{};
    D3DKMT_HANDLE handle{};                     // allocation.handle(), published once it exists
    bool in_records{},handle_indexed{},cookie_indexed{};
    bool retired{true},locked{},busy{};
    unsigned borrowed{};                        // residency hand-back in flight (end_residency_hold)
    unsigned backing_borrowed{};                // runtime sparse-map callbacks in flight (borrow_backing)
    bool surface{};                             // the allocation of a linear primary
    // BD-133: a linear surface this driver asked for itself, with no runtime resource of its own (the request
    // carried no rt_owner). Its release names no owner, so it goes by handle like any other allocation of ours;
    // see release_owned.
    bool driver_surface{};
    bool no_cpu_access{};                      // v4 private GPU group, never forwarded to Lock2
    bool adopted{};                             // BD-075 / d3cc07b7: opened by the runtime (pfnOpenHeapAndResource)
    bool placeable{};                           // BD-576: adopted placeable heap (shared/ExistingHeap/cross-adapter)
    DWORD authority{};                          // the thread whose runtime resource DDI runs (0: none)
    bool destroyed{};                           // that DDI destroys the resource
    DWORD releasing{};                          // the thread inside release() (0: none)
    // BD-201 R v2: a release of this record ran without the proof of GPU retirement (release_owned with
    // proved false). The mark is set before that release makes its first change and it is never cleared. If
    // that release fails, the record goes back to records_ and every later release of it must also be a
    // release without proof: release() passes proved = !unproved. Without the mark, the teardown walk after
    // a failed deallocate with flags NONE asked for ASSUME_NOT_IN_USE and SYNCHRONOUS_DESTROY, while the GPU
    // may still read the allocation.
    bool unproved{};
    // BD-313: a runtime MakeResident or Evict has named this allocation, so the runtime holds its residency and the
    // import's hold has ended (or ends at the next notice, after a refused hand-back). residency_turn: a thread is
    // ending the hold now, outside lock_; the record is borrowed for that time, so no release starts under it.
    bool runtime_named{},residency_turn{};
    uint64_t hold_seen{};                       // the end_residency_hold call that took it last
    Record(D3D12DDI_HRTDEVICE d,const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062& cb):allocation(d,cb) {}
};
namespace {
uint32_t hash_handle(D3DKMT_HANDLE handle,uint32_t mask) noexcept {
    uint32_t x=static_cast<uint32_t>(handle);
    x^=x>>16;x*=0x45d9f3bu;x^=x>>16;
    return x&mask;
}
uint32_t hash_cookie(const void* cookie,uint32_t mask) noexcept {
    uintptr_t x=reinterpret_cast<uintptr_t>(cookie)>>4;
    x^=x>>16;
#if INTPTR_MAX > INT32_MAX
    x^=x>>32;
#endif
    return static_cast<uint32_t>(x)&mask;
}
}
// The quarantine's defaults, with their reasons (M15.8):
//   depth 3: trial 245 destroyed four 384 KiB imports inside 2.1 ms and the faulting job started 0.68 ms
//     after the unmap of the one it read, so the delay has to span a frame's worth of releases, not a
//     millisecond. Three further releases are about one frame of that game's release rate and cost one
//     frame of memory.
//   count 64 and 64 MiB: the imports the kernel journal saw in 245 were 64 KiB to 9.5 MiB, most of them
//     384 KiB or less; 64 entries of that size is about 25 MiB, and the byte cap bounds the outliers. Both
//     only shorten the delay (the progress condition still holds), so they are a memory bound, not a gate.
//   age 250 ms: the same bound the retire hand-off uses (device-engine.cpp), so that an application that
//     stops allocating and freeing does not leave the last entries held until its device goes.
constexpr ImportReleasePolicy kQuarantineDefaults{3,64,250,64ull<<20,true};
ImportReleasePolicy ImportReleasePolicy::from_switches() noexcept {
    ImportReleasePolicy policy=kQuarantineDefaults;
    if(ddi_experiment("import-progress-gate-off"))policy.progress_gate=false;
    if(ddi_experiment("import-quarantine-off")){
        policy.quarantine_depth=0;policy.quarantine_count_cap=0;policy.quarantine_age_ms=0;policy.quarantine_byte_cap=0;
    }
    // tester.36: the hold is the default again. The hand-back of BD-052 let VidMm evict an import in the paging
    // batch that created it, and a CP write to it 7 ms later faulted (3DMark 0x116, KMD paging journal records
    // 23798-23811 of boot-20261102T232052Z). The hand-back at creation stays the opt-in arm. BD-313 limits the
    // hold instead: it ends at the first runtime MakeResident or Evict of the allocation (end_residency_hold), so
    // only engine memory, which no runtime object names, keeps it for life. import-residency-hold-on is still
    // accepted (a no-op). The opt-in arm is a lab switch, so a release build drops the name.
    policy.residency_hold=!ddi_experiment("import-residency-release-on");
    return policy;
}
RuntimeHeapImports::RuntimeHeapImports(Device& d,bc250::umd::RuntimeDomain& domain,
    VkPhysicalDevice physical,VkDevice device,VkInstance instance,PFN_vkGetInstanceProcAddr gipa,void* identity,
    const ImportReleasePolicy& policy) noexcept
    :runtime_(d.runtime),callbacks_(d.callbacks),kernel_(d.kernel_callbacks),domain_(domain),
     paging_(d.runtime,d.kernel_callbacks),physical_(physical),device_(device),instance_(instance),gipa_(gipa),identity_(identity),
     policy_(policy) {
    // The desktop route's kill switch, once per device (M15.14 increment 2). The scan-out trailer is read
    // for every primary (scanout_caps_now); a device without an adapter - the host tests - has none.
    adapter_=d.adapter;
    owner_=&d;
    const ScanoutForceCpuRead force_cpu_state=scanout_force_cpu_state();
    force_cpu_=force_cpu_state.value;
    force_cpu_denied_=force_cpu_state.denied;
    desktop_route_reader_=&scanout_desktop_route_read;
    mode_list_reader_=&scanout_mode_list_read;
    (void)scanout_request();
    envelope_=envelope_create(ddi_experiment_name());
}
ScanoutModeList RuntimeHeapImports::mode_list_now(D3DDDI_VIDEO_PRESENT_SOURCE_ID source_id,
                                                  unsigned width,unsigned height) const noexcept {
    return mode_list_reader_(adapter_?adapter_->contract.luid:0,source_id,width,height);
}
bc250_scanout_caps RuntimeHeapImports::scanout_caps_now() const noexcept {
    if(!adapter_)return {};
    return query_scanout_caps(adapter_->runtime,adapter_->callbacks.pfnQueryAdapterInfoCb);
}
RuntimeHeapImports::~RuntimeHeapImports(){discard_metadata();}
uint32_t RuntimeHeapImports::held_count() const noexcept {
    const SrwShared held(lock_);return held_count_;
}
uint64_t RuntimeHeapImports::held_bytes() const noexcept {
    const SrwShared held(lock_);return held_bytes_;
}
HRESULT RuntimeHeapImports::initialize() noexcept {
    if(!active_.load() || !domain_.entered())return E_UNEXPECTED;
    if(initialized_)return S_OK;
    if(!runtime_.handle || !physical_ || !device_ || !instance_ || !gipa_ || !identity_)return E_INVALIDARG;
    auto props=reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa_(instance_,"vkGetPhysicalDeviceMemoryProperties"));
    auto gdpa=reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa_(instance_,"vkGetDeviceProcAddr"));
    if(!props || !gdpa)return E_NOINTERFACE;
    allocate_=reinterpret_cast<PFN_vkAllocateMemory>(gdpa(device_,"vkAllocateMemory"));
    free_=reinterpret_cast<PFN_vkFreeMemory>(gdpa(device_,"vkFreeMemory"));
    create_buffer_=reinterpret_cast<PFN_vkCreateBuffer>(gdpa(device_,"vkCreateBuffer"));
    destroy_buffer_=reinterpret_cast<PFN_vkDestroyBuffer>(gdpa(device_,"vkDestroyBuffer"));
    requirements_=reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(gdpa(device_,"vkGetBufferMemoryRequirements"));
    if(!allocate_ || !free_ || !create_buffer_ || !destroy_buffer_ || !requirements_)return E_NOINTERFACE;
    props(physical_,&properties_);
    if(!properties_.memoryTypeCount || properties_.memoryTypeCount>VK_MAX_MEMORY_TYPES)return E_UNEXPECTED;
    initialized_=true;return S_OK;
}
void RuntimeHeapImports::set_authority(Record* record,DWORD tid) noexcept {
    if(!tid){clear_authority(record);return;}
    if(!record->authority)++authority_active_;
    record->authority=tid;
}
void RuntimeHeapImports::clear_authority(Record* record) noexcept {
    if(record->authority){
        record->authority=0;
        if(authority_active_)--authority_active_;
    }
}
void RuntimeHeapImports::link_record(Record* record) noexcept {
    if(record->in_records)return;
    record->prev=nullptr;
    record->next=records_;
    if(records_)records_->prev=record;
    records_=record;
    record->in_records=true;
    const uint32_t cb=hash_cookie(record,kRecordBuckets-1u);
    record->cookie_prev=nullptr;
    record->cookie_next=cookie_buckets_[cb];
    if(cookie_buckets_[cb])cookie_buckets_[cb]->cookie_prev=record;
    cookie_buckets_[cb]=record;
    record->cookie_indexed=true;
}
void RuntimeHeapImports::index_handle(Record* record) noexcept {
    if(!record->handle || record->handle_indexed || !record->in_records)return;
    const uint32_t hb=hash_handle(record->handle,kRecordBuckets-1u);
    record->handle_prev=nullptr;
    record->handle_next=handle_buckets_[hb];
    if(handle_buckets_[hb])handle_buckets_[hb]->handle_prev=record;
    handle_buckets_[hb]=record;
    record->handle_indexed=true;
}
bool RuntimeHeapImports::unlink_record(Record* record) noexcept {
    if(!record->in_records)return false;
    clear_authority(record);
    if(record->handle_indexed){
        const uint32_t hb=hash_handle(record->handle,kRecordBuckets-1u);
        if(record->handle_prev)record->handle_prev->handle_next=record->handle_next;
        else if(handle_buckets_[hb]==record)handle_buckets_[hb]=record->handle_next;
        if(record->handle_next)record->handle_next->handle_prev=record->handle_prev;
        record->handle_prev=record->handle_next=nullptr;
        record->handle_indexed=false;
    }
    if(record->cookie_indexed){
        const uint32_t cb=hash_cookie(record,kRecordBuckets-1u);
        if(record->cookie_prev)record->cookie_prev->cookie_next=record->cookie_next;
        else if(cookie_buckets_[cb]==record)cookie_buckets_[cb]=record->cookie_next;
        if(record->cookie_next)record->cookie_next->cookie_prev=record->cookie_prev;
        record->cookie_prev=record->cookie_next=nullptr;
        record->cookie_indexed=false;
    }
    if(record->prev)record->prev->next=record->next;
    else if(records_==record)records_=record->next;
    if(record->next)record->next->prev=record->prev;
    record->prev=record->next=nullptr;
    record->in_records=false;
    return true;
}
RuntimeHeapImports::Record* RuntimeHeapImports::find(D3DKMT_HANDLE handle) const noexcept {
    if(!handle)return nullptr;
    for(auto r=handle_buckets_[hash_handle(handle,kRecordBuckets-1u)];r;r=r->handle_next)
        if(r->handle==handle)return r;
    return nullptr;
}
RuntimeHeapImports::Record* RuntimeHeapImports::find_import(const engine_ddi::ImportedMemory* memory) const noexcept {
    if(!memory || !memory->cookie)return nullptr;
    for(auto r=cookie_buckets_[hash_cookie(memory->cookie,kRecordBuckets-1u)];r;r=r->cookie_next)
        if(static_cast<const void*>(r)==memory->cookie)return r;
    return nullptr;
}
// The one question this answers, and its only caller (device-engine.cpp, the BC250_HOST_Lock2/Unlock2 router):
// is this allocation in our store, so that the ICD's lock goes to our record and its kernel callback instead of
// to HostedDispatch? A borrowed allocation (BD-075) is in the store like any other: its mapping is ours and
// dispatch()'s own state checks are the ones that must see the lock. Until the BD-075 review of 2026-10-06 this
// answered false for an adopted record, with a comment about "the ICD's borrowed-allocation map"; that map has no
// call here, and the false sent such a lock to HostedDispatch, which refuses an allocation it does not know. The
// question of whose allocation it is to destroy is a different one and lives in release_owned.
bool RuntimeHeapImports::owns_allocation(D3DKMT_HANDLE handle) const noexcept {
    if(!active_.load() || !domain_.entered())return false;
    const SrwShared held(lock_);
    return find(handle)!=nullptr;
}
bool RuntimeHeapImports::borrow_backing(D3DKMT_HANDLE handle) noexcept {
    if(!active_.load() || !domain_.entered() || !handle)return false;
    SrwExclusive held(lock_);
    // A linear surface's memory, or a non-placeable adopted resource's memory, holds that one resource:
    // nothing is placed or sparse-mapped beside it. An adopted placeable heap (BD-576) admits sparse tile
    // backing. Prefer an already-borrowed eligible record so overlapping borrows on one dual-open handle
    // coalesce on one record; otherwise pick the first live eligible record.
    Record* candidate=nullptr;
    for(auto record=handle_buckets_[hash_handle(handle,kRecordBuckets-1u)];record;record=record->handle_next){
        if(record->handle!=handle || record->retired || record->busy || record->surface ||
           (record->adopted && !record->placeable) || !record->imported.memory)continue;
        if(record->backing_borrowed){++record->backing_borrowed;return true;}
        if(!candidate)candidate=record;
    }
    if(!candidate)return false;
    ++candidate->backing_borrowed;return true;
}
void RuntimeHeapImports::return_backing(D3DKMT_HANDLE handle) noexcept {
    if(!handle)return;
    SrwExclusive held(lock_);
    for(auto record=handle_buckets_[hash_handle(handle,kRecordBuckets-1u)];record;record=record->handle_next){
        if(record->handle==handle && record->backing_borrowed){--record->backing_borrowed;return;}
    }
}
void RuntimeHeapImports::erase(Record* record) noexcept {
    bool found=false;
    {
        SrwExclusive held(lock_);
        found=unlink_record(record);
    }
    if(found)delete record;
}
void RuntimeHeapImports::detach(Record* record) noexcept {
    (void)unlink_record(record);
}
// Into the quarantine, oldest first, under lock_. The record is already out of records_ and its Vulkan
// import is gone; what it still holds is its GPU address and its runtime allocation.
void RuntimeHeapImports::deposit(Record* record) noexcept {
    record->prev=nullptr;record->next=nullptr;
    record->deposit=++deposits_;
    record->tick=GetTickCount64();
    record->bytes=record->imported.byte_size;
    record->gpu_va=record->imported.gpu_va;
    if(held_tail_)held_tail_->next=record;else held_=record;
    held_tail_=record;
    ++held_count_;held_bytes_+=record->bytes;
}
// Releases what the policy admits, oldest first; with `all` everything, whatever the progress says (device
// teardown, where the engine has released every object and destroyed every queue). One thread drains at a
// time: a caller that finds a drain in flight leaves the work to it and marks drain_retry_. So every exit
// of the drain ends under the same lock as its final check: when the progress gate blocks an entry outside
// teardown, the drain re-checks under lock_ whether a deposit or another drain call arrived while unlocked
// before clearing draining_. No lock of this module is held across the progress source or a runtime callback.
void RuntimeHeapImports::drain(bool all) noexcept {
    {
        SrwExclusive held(lock_);
        if(draining_){drain_retry_=true;return;}
        if(!held_)return;
        draining_=true;
        drain_retry_=false;
    }
    unsigned released=0;
    const auto finish=[&]() noexcept {           // under lock_
        draining_=false;
        drain_retry_=false;
        free_report_.released=released;
        free_report_.held_count=held_count_;
        free_report_.held_bytes=held_bytes_;
    };
    for(;;){
        Record* front=nullptr;ProgressSnapshot progress{};bool gated=false,proved=true;
        uint64_t seen_deposits=0;
        {
            SrwExclusive held(lock_);
            front=held_;
            if(!front){finish();return;}
            if(!all){
                const uint64_t now=GetTickCount64();
                const bool delayed=front->deposit+policy_.quarantine_depth<=deposits_;
                const bool aged=policy_.quarantine_age_ms && now>=front->tick &&
                    now-front->tick>=policy_.quarantine_age_ms;
                const bool over=(policy_.quarantine_count_cap && held_count_>policy_.quarantine_count_cap) ||
                    (policy_.quarantine_byte_cap && held_bytes_>policy_.quarantine_byte_cap);
                if(!delayed && !aged && !over){finish();return;}
            }
            gated=policy_.progress_gate && progress_.usable();
            progress=front->progress;
            seen_deposits=deposits_;
            drain_retry_=false;
        }
        if(gated){
            // Taken again when the earlier snapshot could not name every unretired fence.
            if(!progress.complete){
                progress_.snapshot(progress_.owner,&progress);
                SrwExclusive held(lock_);
                if(held_!=front)continue;        // another drain finished it; start again
                front->progress=progress;
            }
            if(!progress_.retired(progress_.owner,&progress)){
                if(!all){
                    SrwExclusive held(lock_);
                    if(deposits_!=seen_deposits || drain_retry_)continue;
                    finish();return;
                }
                // BD-201 R v2: the proof failed and this is the teardown drain, so the release goes through
                // the OS instead of being forced: nothing of it takes effect while the GPU may still read.
                forced_.fetch_add(1,std::memory_order_relaxed);
                proved=false;
            }
        }
        {
            SrwExclusive held(lock_);
            if(held_!=front)continue;
            held_=front->next;if(!held_)held_tail_=nullptr;
            --held_count_;held_bytes_-=front->bytes;
        }
        front->next=nullptr;
        const HRESULT hr=release_owned(*front,proved);
        ++released;
        if(hr!=S_OK){
            // The mapping or the deallocation refused. The record keeps what it holds and is counted by
            // discard_metadata; it never goes back into the quarantine, where a failed release would be
            // retried for ever. A release without proof has set Record::unproved, so the later release of the
            // record by release() keeps the flags NONE.
            SrwExclusive held(lock_);
            link_record(front);
            if(front->handle)index_handle(front);
            front->releasing=0;
        } else delete front;
    }
}
// BD-052. The import gives the paging domain's residency reference back inside the creation DDI that took
// it, before that DDI returns: with the residency DDI entry points installed the driver "must no longer
// create allocations associated with any d3d12 driver handle creation DDIs as resident during creation"
// (DirectX-Specs ResourceHeaps.md @ 5a4139b, Residency DDIs, line 1011), and D3D12DDI_HEAP_FLAGS carries no
// CREATE_NOT_RESIDENT bit (WDK 10.0.26100 d3d12umddi.h lines 307-317), so leaving no reference of our own is
// the only way either half of that is honoured. It is therefore unconditional: the device-wide progress gate
// of the release quarantine is not applied to it, because that gate asks whether unrelated older work has
// retired, which on a device with work in flight is never true and would hand the heap back to the runtime
// resident - the defect itself.
//   Called by the creating thread for its own record, after the Vulkan import and before the record is
// published to the engine, outside lock_ and in the same place map() and make_resident() are called for the
// same mapping. Nothing else can reach the record yet: the engine learns of it from the return value of this
// DDI. So no runtime callback is made under lock_ and the leaf rule of heap-import.h still holds.
//   What covers the window the reference was taken for (trial 153, a GPU job on a mapped but uncommitted
// range) is wait_ready() below on the lab release arm (and GPU-side order_internal_submission() on the
// shipped residency_hold=true path): the map and the residency operation have both completed before Evict
// runs. After the DDI the residency of an application's heap is the runtime's, which is what the residency
// DDIs are for, and a heap the runtime never makes resident is a heap the application asked not to have
// committed.
//   This hand-back is the arm import-residency-release-on (ddi-trace.h), in lab builds only (BD-361). The default
// and the only release behaviour is the hold, which the first runtime MakeResident or Evict of the allocation ends
// (BD-313, end_residency_hold).
HRESULT RuntimeHeapImports::release_import_residency(Record& record) noexcept {
    if(policy_.residency_hold && !record.adopted)return S_OK;
    // Wait for the mapping/residency paging fence before handing back our residency increment on the
    // cold paths that actually evict inside creation/open (adopted opens and the lab residency-release arm).
    UINT64 ignored=0;
    const HRESULT ready_hr=paging_.wait_ready(record.mapping,&ignored);
    if(FAILED(ready_hr))return ready_hr;
    // This runs inside allocate/adopt, before the creation/open DDI returns. Even
    // an adopted handle is live here, so return the increment this import took.
    // Never hold residency on record.adopted: teardown skips pfnEvictCb on borrowed
    // handles (BD-075), so holding a residency ref past adopt_import leaks it past
    // D3DKMTDestroyAllocation2 (e.g. OpenExistingHeapFromAddress VirtualFree).
    const HRESULT hr=paging_.release_residency(record.mapping);
    return hr==S_FALSE?S_OK:hr;
}
// BD-052: what the runtime has just done, counted for the trace and the lab arm. No residency operation of
// this driver's own is made here. The one operation of a pfnMakeResident is the mandated callback, with the
// runtime's flags on the runtime's paging queue (native-residency-ddi.cpp, RuntimeResidency::make_resident;
// "the driver must forward the flags passed in to both MakeResident and Evict to the callback routines",
// ResourceHeaps.md line 978). A second MakeResidentCb of ours would take a second VidMm residency reference
// that the application's Evict cannot drop, which is BD-052 again, and would cost two kernel transitions per
// allocation on the path a budget-managed game walks every frame.
void RuntimeHeapImports::note_runtime_residency(const D3DKMT_HANDLE* allocations,unsigned count) noexcept {
    if(!active_.load() || !allocations || !count)return;
    runtime_residencies_.fetch_add(1,std::memory_order_relaxed);
    end_residency_hold(allocations,count,false);
}
void RuntimeHeapImports::note_runtime_eviction(const D3DKMT_HANDLE* allocations,unsigned count) noexcept {
    if(!active_.load() || !allocations || !count)return;
    runtime_evictions_.fetch_add(1,std::memory_order_relaxed);
    end_residency_hold(allocations,count,true);
}
// BD-313. Under the shipped policy (residency_hold, tester.36: the 3DMark CPG fault of BD-052) the import keeps the
// reference its creation DDI took, so that memory the runtime never makes resident - the engine's own - is never
// paged out under the engine. An application's heap is different: the runtime makes it resident through
// pfnMakeResident and evicts it through pfnEvict, and while the import also holds it, the application's Evict
// leaves it resident (HLK VidMm::MemoryResidency::VerifyStandard, makeresident main.cpp line 260). So the hold ends
// at the first runtime residency operation that names the allocation:
//   after a MakeResident (S_OK or E_PENDING, native-residency-ddi.cpp), the runtime's reference exists, and the
//   import gives its own back. The count never reaches zero on the way, so the creation-batch eviction of the
//   3DMark fault cannot happen. A refused hand-back keeps the hold and is tried again at the next notice;
//   after an Evict with no MakeResident before it, the runtime's Evict callback took the one reference the
//   allocation had, which was the import's: the mapping forgets it, and no Evict of ours follows, now or at the
//   release. After a refused hand-back, an Evict gives the import's reference back as well, so that nothing of
//   ours is left once the application has evicted.
// No callback runs under lock_: the records are borrowed for the time of the hand-back (free() answers E_PENDING
// for a borrowed record) and residency_turn keeps a second thread off the same record.
void RuntimeHeapImports::end_residency_hold(const D3DKMT_HANDLE* allocations,unsigned count,bool evicted) noexcept {
    if(!policy_.residency_hold)return;          // the hand-back was made inside the creation DDI
    Record* take[16];unsigned taken=0;
    // A record is taken once per call, so that a refused hand-back is not retried in a loop inside this call.
    const uint64_t epoch=hold_epoch_.fetch_add(1,std::memory_order_relaxed)+1;
    for(unsigned first=0;first<count;){
        // One batch of at most 16 records at a time, so that no allocation is made on this path.
        taken=0;unsigned next=count;
        {
            SrwExclusive held(lock_);
            for(unsigned i=first;i<count;++i){
                if(taken==16){next=i;break;}
                const D3DKMT_HANDLE handle=allocations[i];
                if(!handle)continue;
                for(Record* r=handle_buckets_[hash_handle(handle,kRecordBuckets-1u)];r;r=r->handle_next){
                    if(r->handle!=handle || r->retired || r->releasing || r->residency_turn || r->hold_seen==epoch)continue;
                    const bool before=r->runtime_named;
                    r->runtime_named=true;
                    if(!paging_.holds_residency(r->mapping))continue;
                    if(taken==16){r->runtime_named=before;next=i;break;}
                    // An Evict of an allocation the runtime never made resident: the import's reference went with it.
                    if(evicted && !before){
                        (void)paging_.forget_residency(r->mapping);
                        hold_forgotten_.fetch_add(1,std::memory_order_relaxed);
                        continue;
                    }
                    r->residency_turn=true;r->hold_seen=epoch;++r->borrowed;take[taken++]=r;
                }
                if(next!=count)break;
            }
        }
        for(unsigned k=0;k<taken;++k){
            Record& r=*take[k];
            // When evicted == false (hand-back right after runtime MakeResident), VidMm's residency refcount
            // stays >= 1 so release_residency stays non-blocking (no CPU stall inside creation/residency).
            // When evicted == true (retry after an earlier hand-back failure), dropping our reference can take
            // the allocation to 0, so wait on any pending paging fence first.
            HRESULT hr=S_OK;
            if(evicted && paging_.mapped(r.mapping)){
                UINT64 ignored=0;
                hr=paging_.wait_ready(r.mapping,&ignored);
            }
            if(SUCCEEDED(hr))hr=paging_.release_residency(r.mapping);
            if(hr==S_OK)hold_handbacks_.fetch_add(1,std::memory_order_relaxed);
            else if(hr!=S_FALSE)hold_failures_.fetch_add(1,std::memory_order_relaxed);
            SrwExclusive held(lock_);r.residency_turn=false;--r.borrowed;
        }
        first=next;
    }
}
// The shared hold of paging_life_lock_ is what makes the read of the queue's fence page safe against the
// close that unmaps it (heap-import.h): clearing paging_open_ rejects new readers, but only the lock waits
// for a submission that already passed that flag before the kernel unmaps the page.
HRESULT RuntimeHeapImports::order_internal_submission(HANDLE context,UINT64* synced) noexcept {
    if(!active_.load())return E_UNEXPECTED;
    if(!paging_open_.load(std::memory_order_acquire))return S_FALSE;   // no mapping of ours exists yet
    if(!context)return E_INVALIDARG;
    if(synced && *synced && *synced>=paging_.queued_fence())return S_FALSE;
    const SrwShared life(paging_life_lock_);
    return paging_open_.load(std::memory_order_relaxed)?paging_.order_context(context,synced):S_FALSE;
}
// The record is retired and not in a callback. The calling thread takes it for the release (free()
// may have done so already, under the same hold that retired it); on failure it gives it back, on
// success the caller erases it.
HRESULT RuntimeHeapImports::release(Record& record,bool handle_live) noexcept {
    const DWORD self=GetCurrentThreadId();
    VkDeviceMemory memory=VK_NULL_HANDLE;
    bool proved=true;
    {
        SrwExclusive held(lock_);
        free_report_.surface=record.surface;free_report_.adopted=record.adopted;
        if(!record.retired || record.busy || (record.releasing && record.releasing!=self))return E_UNEXPECTED;
        record.releasing=self;memory=record.imported.memory;record.imported.memory=VK_NULL_HANDLE;
        // A record that an earlier release without proof left here keeps that form (Record::unproved).
        proved=!record.unproved;
    }
    HRESULT hr=release_import(record,memory);
    if(hr==S_OK)hr=release_owned(record,proved,handle_live);
    if(hr!=S_OK){SrwExclusive held(lock_);record.releasing=0;}
    return hr;
}
// The Vulkan import alone. It runs at every release, quarantined or not: the engine has released its heap
// and expects the import gone, and the memory it names stays mapped and allocated either way.
HRESULT RuntimeHeapImports::release_import(Record& record,VkDeviceMemory memory) noexcept {
    // Engine objects and uses have retired before free() reaches this point; a record of a failed
    // construction was never used. Every release below therefore carries the proof of retirement.
    // RADV may call Unlock2 from vkFreeMemory, on this thread; keep the allocation record live.
    free_report_.stage=FreeStage::VulkanFree;
    if(memory)free_(device_,memory,nullptr);
    return unlock_for_release(record);
}
// BD-045: a CPU lock belongs to whoever releases the allocation. RADV unlocks a mapped import in
// vkFreeMemory; when its Unlock2 failed, the ICD gave its pointer up and the lock is still on the record.
// The releasing thread unlocks it itself, by dispatch()'s protocol. If that fails too, the record keeps
// the lock and stays retired and owned, and the next release point (close_after_engine_retirement) tries
// again through release().
HRESULT RuntimeHeapImports::unlock_for_release(Record& record) noexcept {
    const DWORD self=GetCurrentThreadId();
    {
        SrwExclusive held(lock_);
        if(!record.locked)return S_OK;
        if(record.busy || (record.releasing && record.releasing!=self) || !kernel_.pfnUnlock2Cb)return E_UNEXPECTED;
        record.busy=true;
    }
    free_report_.stage=FreeStage::Unlock;
    D3DDDICB_UNLOCK2 b{};b.hAllocation=record.handle;
    const HRESULT hr=kernel_.pfnUnlock2Cb(runtime_.handle,&b);
    SrwExclusive held(lock_);record.busy=false;
    if(hr!=S_OK)return FAILED(hr)?hr:E_FAIL;
    record.locked=false;free_report_.unlocked=true;
    return S_OK;
}
HRESULT RuntimeHeapImports::release_owned(Record& record,bool proved,bool handle_live) noexcept {
    // BD-312: the allocation goes now, and with it any offer of it; the handle value may come back for another one.
    if(owner_)forget_offered(*owner_,record.handle);
    // d3cc07b7: an adopted opened heap/resource is authorized for pfnDeallocateCb only inside the
    // pfnDestroyHeapAndResource scope naming this exact record (by cookie when provided, else handle).
    // Thread-local scope state supports concurrent destroys of placed resources and heaps on one backing,
    // and keeps failed-open rollbacks (scope_destroyed_ == 0) and DestroyDevice teardown (scope_owner_ == nullptr)
    // strictly unauthorized so they never double-free.
    const auto adopted_authorized=[&]() noexcept -> bool {
        if(scope_owner_!=this || !scope_destroyed_)return false;
        if(scope_destroyed_cookie_)
            return scope_destroyed_cookie_==static_cast<const void*>(&record) && scope_destroyed_==record.handle;
        return scope_destroyed_==record.handle;
    };
    free_report_.stage=FreeStage::Unmap;
    if(!proved){
        // BD-201 R v2, the release through the OS. The caller could not prove that the GPU has stopped
        // reading this import, so nothing here may take effect at once: no Evict, no explicit VA free
        // (paging.h, release_mapping_to_os), and the allocation is destroyed with flags NONE, which VidMm
        // defers behind the work handed to it before the request. The kept reservation is counted.
        // A created linear primary's runtime-resource form is refused without proof (allocation.h), so it
        // returns kOwnerExpired; an adopted opened heap/resource inside its destroy scope releases via
        // ReleaseForm::Owner with flags NONE (deferred by VidMm), and outside that scope forgets cleanly.
        // The mark comes first: if this release fails, the record goes back to records_, and a later release
        // of it must not ask for the retired form (Record::unproved).
        {SrwExclusive held(lock_);record.unproved=true;}
        if(record.surface && !record.adopted && !record.driver_surface){free_report_.owner_expired=true;return kOwnerExpired;}
        free_report_.adopted=record.adopted;free_report_.driver_surface=record.driver_surface;
        UINT64 reservation=0,reservation_bytes=0;
        paging_.release_mapping_to_os(record.mapping,&reservation,&reservation_bytes);
        if(reservation){
            leaked_reservations_.fetch_add(1,std::memory_order_relaxed);
            leaked_reservation_bytes_.fetch_add(reservation_bytes,std::memory_order_relaxed);
        }
        free_report_.stage=FreeStage::Deallocate;
        const ReleaseForm form=(record.adopted && adopted_authorized())?ReleaseForm::Owner:ReleaseForm::Handle;
        const HRESULT deferred=record.allocation.close(form,Retirement::Unknown);
        if(deferred==S_OK)free_report_.stage=FreeStage::Done;
        return deferred;
    }
    // BD-052: a complete import holds no residency reference by now (release_import_residency gave it back
    // inside the creation/open DDI), so the unmap's Evict is made only for an import whose creation failed after
    // the residency operation and, under the hold (the default), for non-adopted engine memory and for a heap
    // that no runtime residency operation named (BD-313). When handle_live is true (still inside the open DDI
    // that failed before release_import_residency), evict the live adopted handle rather than leaking residency.
    // Ensure any asynchronous map/residency paging fence for this record has completed before Evict/FreeVa.
    // When already retired (steady state), wait_ready() is a single volatile read with no kernel call.
    HRESULT hr=S_OK;
    if(paging_.mapped(record.mapping)){
        UINT64 ignored=0;
        hr=paging_.wait_ready(record.mapping,&ignored);
    }
    if(SUCCEEDED(hr))hr=paging_.unmap_after_gpu_retirement(record.mapping,record.adopted && !handle_live);
    if(hr!=S_OK)return hr;
    free_report_.stage=FreeStage::Deallocate;
    if(record.adopted){
        // d3cc07b7 (ResourceHeaps.md, "DestroyHeap"): inside pfnDestroyHeapAndResource, call pfnDeallocateCb
        // with rt_owner and ASSUME_NOT_IN_USE|SYNCHRONOUS_DESTROY so kernel DXGRESOURCE/DXGALLOCATION and
        // VidMm MmSecureVirtualMemory are released before pfnDestroyHeapAndResource returns. Outside that
        // destroy scope (failed-open rollback or DestroyDevice teardown), forget without calling pfnDeallocateCb.
        free_report_.adopted=true;
        const ReleaseForm form=adopted_authorized()?ReleaseForm::Owner:ReleaseForm::Handle;
        hr=record.allocation.close(form,Retirement::Retired);
    } else if(record.surface && record.driver_surface){
        // BD-133: a surface this driver allocated for itself. There is no runtime resource to release it by and
        // no DDI of such a resource to be inside: the runtime made the allocation on our request alone and
        // destroys nothing of it behind us, so the handle form is the only right one, with the caller's proof of
        // retirement as for every other allocation of ours. The owner form below exists because the runtime
        // destroys a linear primary's allocation with its resource; that reason does not apply here, and using
        // the owner form would name a resource that does not exist.
        free_report_.driver_surface=true;
        hr=record.allocation.close(ReleaseForm::Handle,Retirement::Retired);
    } else if(record.surface){
        // By the runtime resource, inside that resource's own DDI and on its thread, or not at all:
        // neither a saved owner in a later DDI nor the other form.
        bool authorized=false;
        {SrwExclusive held(lock_);authorized=record.authority==GetCurrentThreadId() && record.allocation.owner_known();}
        if(!authorized){free_report_.owner_expired=true;return kOwnerExpired;}
        hr=record.allocation.close(ReleaseForm::Owner,Retirement::Retired);
    } else hr=record.allocation.close(ReleaseForm::Handle,Retirement::Retired);
    if(hr==S_OK)free_report_.stage=FreeStage::Done;
    return hr;
}
bool RuntimeHeapImports::begin_owner_scope(D3DKMT_HANDLE destroyed,const void* cookie) noexcept {
    if(!active_.load() || scope_owner_)return false;
    scope_owner_=this;
    scope_destroyed_=destroyed;
    scope_destroyed_cookie_=cookie;
    const DWORD self=GetCurrentThreadId();
    SrwExclusive held(lock_);
    // Another thread's authority over the same record is never taken over.
    Record* record=nullptr;
    if(cookie){
        for(auto r=cookie_buckets_[hash_cookie(cookie,kRecordBuckets-1u)];r;r=r->cookie_next)
            if(static_cast<const void*>(r)==cookie && r->handle==destroyed){record=r;break;}
    } else {
        record=find(destroyed);
    }
    if(record && record->surface && !record->adopted && record->allocation.owner_known() &&
       (!record->authority || record->authority==self)){
        set_authority(record,self);record->destroyed=true;
    }
    return true;
}
void RuntimeHeapImports::end_owner_scope() noexcept {
    if(scope_owner_!=this)return;
    scope_owner_=nullptr;
    scope_destroyed_=0;
    scope_destroyed_cookie_=nullptr;
    const DWORD self=GetCurrentThreadId();
    SrwExclusive held(lock_);
    if(!authority_active_)return;
    for(auto record=records_;record;record=record->next){
        if(record->authority!=self)continue;
        clear_authority(record);
        // A record still here after its resource's destruction, or after a creation that handed
        // nothing to the engine, has no runtime resource any more.
        if(record->destroyed || record->retired)record->allocation.revoke_owner();
        if(!authority_active_)break;
    }
}
// One line per declined request, before anything was allocated. The caller reads the same facts out of
// last_report(); the line exists because the lab reads a log, not a debugger variable, and because
// capture-share copies the debugger channel into its cell log. BD-075 needs exactly this for the shared
// create: which check declined, and the heap flags the runtime had asked for.
HRESULT RuntimeHeapImports::refuse(const char* why,HRESULT hr,const engine_ddi::MemoryRequest& request,
                                   uint32_t unimplemented_heap_flags) noexcept {
    report_.refusal=why;report_.line_written=true;
    report_.unimplemented_heap_flags=unimplemented_heap_flags;
    const auto& heap=*request.heap;
    const auto* r=request.resource;
    ddi_refusal("heap import refused (%s): %08lx; request flags 0x%x, heap flags 0x%x (no use for 0x%x), pool %u, "
                "cpu page %u, nodes %u/%u, %llu bytes, alignment %llu; resource %s (type %u, %llux%u, depth %u, "
                "mips %u, format %u, samples %u, layout %u, flags 0x%x)",
                why,static_cast<unsigned long>(hr),request.flags,unsigned(heap.Flags),unimplemented_heap_flags,
                unsigned(heap.MemoryPool),unsigned(heap.CPUPageProperty),heap.CreationNodeMask,heap.VisibleNodeMask,
                static_cast<unsigned long long>(request.byte_size),
                static_cast<unsigned long long>(request.alignment),r?"given":"none",
                r?unsigned(r->ResourceType):0u,r?static_cast<unsigned long long>(r->Width):0ull,r?r->Height:0u,
                r?unsigned(r->DepthOrArraySize):0u,r?unsigned(r->MipLevels):0u,r?unsigned(r->Format):0u,
                r?r->SampleDesc.Count:0u,r?unsigned(r->Layout):0u,r?unsigned(r->Flags):0u);
    return hr;
}
// BD-101: a refusal decided after the allocation and the mapping exist, where the request's own shape is no
// longer the answer - the address is. The caller releases the record as it did before; this records the reason
// and writes the one line, so that a refusal at this stage is as readable as one taken before the callback. It
// is deliberately a second function and not a widening of refuse(): refuse() names a check of the request and
// may run only before anything was allocated, and the two must not be confused in a log.
HRESULT RuntimeHeapImports::refuse_address(const char* why,HRESULT hr,uint64_t bytes,uint64_t alignment,
                                           uint64_t address) noexcept {
    report_.refusal=why;report_.line_written=true;
    ddi_refusal("heap import refused (%s): %08lx; %llu bytes, alignment %llu, address %llx (off by %llu)",
                why,static_cast<unsigned long>(hr),static_cast<unsigned long long>(bytes),
                static_cast<unsigned long long>(alignment),static_cast<unsigned long long>(address),
                static_cast<unsigned long long>(alignment?address&(alignment-1):0ull));
    return hr;
}
int import_failure_text(char* text,size_t size,const char* call,HRESULT hr,const ImportReport& report,
                        uint32_t request_flags,const D3D12DDIARG_CREATEHEAP_0001* heap,
                        const D3D12DDIARG_CREATERESOURCE_0088* resource) noexcept {
    // The words of refuse() for the same fields, so that one search of a log finds both kinds of line. No heap
    // (an open) reads as heap flags 0, pool 0, cpu page 0 after "heap none".
    const auto* r=resource;
    return std::snprintf(text,size,
        "heap %s failed at %s: %08lx, vulkan %d; check %s; request flags 0x%x, heap %s, heap flags 0x%x, pool %u, "
        "cpu page %u, memory type %d, %llu bytes, alignment %llu, address %llx; resource %s (type %u, %llux%u, "
        "depth %u, mips %u, format %u, samples %u, layout %u, flags 0x%x)",
        call,import_stage_name(report.stage),static_cast<unsigned long>(hr),int(report.vk_result),
        report.refusal?report.refusal:"none",request_flags,heap?"given":"none",heap?unsigned(heap->Flags):0u,
        heap?unsigned(heap->MemoryPool):0u,heap?unsigned(heap->CPUPageProperty):0u,
        report.memory_type==UINT32_MAX?-1:int(report.memory_type),static_cast<unsigned long long>(report.bytes),
        static_cast<unsigned long long>(report.alignment),static_cast<unsigned long long>(report.address),
        r?"given":"none",r?unsigned(r->ResourceType):0u,r?static_cast<unsigned long long>(r->Width):0ull,
        r?r->Height:0u,r?unsigned(r->DepthOrArraySize):0u,r?unsigned(r->MipLevels):0u,r?unsigned(r->Format):0u,
        r?r->SampleDesc.Count:0u,r?unsigned(r->Layout):0u,r?unsigned(r->Flags):0u);
}

// The usage of the buffer probe: what the engine's buffers need from the memory of a buffer import.
static constexpr VkBufferUsageFlags kBufferProbeUsage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

void RuntimeHeapImports::write_engine_layout_buffers(const uint8_t* device_uuid,const uint8_t* driver_uuid) noexcept {
    bool identity=false;
    if(device_uuid)for(unsigned i=0;i<sizeof(device_uuid_);++i)identity=identity || device_uuid[i]!=0;
    std::memset(device_uuid_,0,sizeof(device_uuid_));std::memset(driver_uuid_,0,sizeof(driver_uuid_));
    engine_layout_buffers_=identity;
    if(!identity)return;
    std::memcpy(device_uuid_,device_uuid,sizeof(device_uuid_));
    if(driver_uuid)std::memcpy(driver_uuid_,driver_uuid,sizeof(driver_uuid_));
}

HRESULT RuntimeHeapImports::probe_buffer(uint64_t bytes,VkMemoryRequirements* needs) const noexcept {
    *needs={};
    VkBufferCreateInfo probe_info{};probe_info.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    probe_info.size=bytes;probe_info.usage=kBufferProbeUsage;probe_info.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer probe{};report_.vk_result=create_buffer_(device_,&probe_info,nullptr,&probe);
    const HRESULT hr=from_vk(report_.vk_result);if(FAILED(hr))return hr;
    if(!probe)return E_UNEXPECTED;
    requirements_(device_,probe,needs);destroy_buffer_(device_,probe,nullptr);
    return S_OK;
}

void RuntimeHeapImports::log_failure(const char* call,HRESULT hr,uint32_t request_flags,
                                     const D3D12DDIARG_CREATEHEAP_0001* heap,
                                     const D3D12DDIARG_CREATERESOURCE_0088* resource) noexcept {
    report_.line_written=true;
    char text[560];
    import_failure_text(text,sizeof(text),call,hr,report_,request_flags,heap,resource);
    ddi_refusal("%s",text);
}
// BD-436: no failed create without a reason line. A check of this module that declines writes its own line (refuse,
// refuse_address). Every other failure gets the line of the stage where it ended, here, once: a runtime callback,
// the buffer probe, the ICD's import, the memory type, a malformed request. Before this, such a failure reached
// engine-ddi as a bare code (E_FAIL for most Vulkan answers, from_vk) and the create slot reported E_OUTOFMEMORY,
// so a lab log could not say which stage had failed. kShareRequired asks engine-ddi for the surface form and is no
// failure. The line is a refusal line: written in every flavour, under ddi_refusal_budget. The request's fields are
// read only when its size is this module's, because a malformed request may be anything.
HRESULT RuntimeHeapImports::allocate(const engine_ddi::MemoryRequest* request,engine_ddi::ImportedMemory* out) noexcept {
#ifdef AMDGPU_WDDM_TEST_EXPERIMENT_LOOKUPS
    ImportLookupCheck lookups;
#endif
    const HRESULT hr=allocate_import(request,out);
    if(FAILED(hr) && hr!=engine_ddi::kShareRequired && !report_.line_written){
        const bool whole=request && request->size==sizeof(*request);
        log_failure("import",hr,whole?request->flags:0u,whole?request->heap:nullptr,whole?request->resource:nullptr);
    }
    return hr;
}
HRESULT RuntimeHeapImports::adopt(const engine_ddi::AdoptRequest* request,engine_ddi::ImportedMemory* out) noexcept {
#ifdef AMDGPU_WDDM_TEST_EXPERIMENT_LOOKUPS
    ImportLookupCheck lookups;
#endif
    const HRESULT hr=adopt_import(request,out);
    if(FAILED(hr) && !report_.line_written)
        log_failure("open",hr,request && request->size==sizeof(*request)?request->flags:0u,nullptr,nullptr);
    return hr;
}
HRESULT RuntimeHeapImports::allocate_import(const engine_ddi::MemoryRequest* request,engine_ddi::ImportedMemory* out) noexcept {
    if(out)*out={};
    report_={};report_.stage=ImportStage::Request;
    if(!active_.load() || !domain_.entered() || !initialized_)return E_UNEXPECTED;
    // A retirement point before the memory is asked for, as engine-ddi's resource DDIs are: an application
    // that destroys and then creates at its budget gets the quarantined addresses back first.
    drain(false);
    if(!request || !out || request->size!=sizeof(*request) || !request->heap || request->reserved ||
       request->reserved2 || request->reserved3 ||
       !request->byte_size || !request->alignment || (request->alignment&(request->alignment-1))){
        report_.refusal="malformed request";return E_INVALIDARG;
    }
    const auto& heap=*request->heap;
    // A linear surface is the one request with the linear flag: the primary's three flags on a heap that says
    // PRIMARY, or (BD-075) the shared surface's three on an ordinary GPU-only heap. A primary or a shared
    // resource that engine-ddi could not make linear has no surface here.
    // BD-435: kMemoryDedicated | kMemoryEngineLayout is a linear 2D texture in the ENGINE LAYOUT form (S26R + BC2A).
    constexpr uint32_t primary_flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryPrimary|engine_ddi::kMemoryLinearSurface;
    constexpr uint32_t shared_flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable|engine_ddi::kMemoryLinearSurface;
    constexpr uint32_t engine_layout_flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryEngineLayout;
    constexpr uint32_t cross_adapter_flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryCrossAdapter;
    const bool primary=request->flags==primary_flags;
    const bool shared_surface=request->flags==shared_flags;
    const bool surface=primary||shared_surface;
    const bool engine_layout_texture=request->flags==engine_layout_flags;
    const bool cross_adapter_res=request->flags==cross_adapter_flags;
    const bool cross_adapter_heap=!surface && !engine_layout_texture && !cross_adapter_res &&
        (heap.Flags&D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE)!=0 &&
        heap.MemoryPool==D3D12DDI_MEMORY_POOL_L0;
    // BD-133: a surface request that names no runtime resource is one the driver asked for itself (engine-ddi
    // resources.cpp, make_present_copy). Two things follow: its release names no owner (release_owned), and it
    // is never scanned out, whichever form it took - see the scan-out clause below.
    const bool driver_surface=surface && !request->rt_owner.handle;
    // The engine permits a shared-capable linear surface for this description.
    // The DDI does not tell the shell whether this create is actually shared.
    const bool shareable=(request->flags&engine_ddi::kMemoryShareable)!=0;
    unsigned allowed=D3D12DDI_HEAP_FLAG_BUFFERS|D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES|
        D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE;
    if(primary)allowed|=D3D12DDI_HEAP_FLAG_PRIMARY;
#if defined(D3D12DDI_BUILD_VERSION_0119)
    // From DDI 0115 the runtime sets the IMPLICIT bit on the heap of every committed resource
    // (D3D12TightPlacedResourceAlignment.md, addendum "New Heap flag"). The bit only tells a committed resource
    // from a heap for placed resources; the allocation it asks for is the same, so the shell admits it on every
    // request.
    allowed|=D3D12DDI_HEAP_FLAG_0115_IMPLICIT;
#endif
    // The three admission checks of the heap description are kept apart, because their names are the answer to
    // a question a lab run has to settle once: which heap flags the D3D12 runtime adds for a shared heap. The
    // DDI defines no SHARED bit (d3d12umddi.h, D3D12DDI_HEAP_FLAGS, where 0x1 is the one gap), so the shell
    // cannot name the bit in advance; it names the bits it has no use for and declines (BD-075).
    if(!surface && !engine_layout_texture && !cross_adapter_res && (request->flags&~(engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable)))
        return refuse("request flags",E_NOTIMPL,*request);
    // A shared surface is one resource's memory: the shareable flag without a dedicated resource would be a
    // heap to place shared resources in later, which needs its own contract (BD-075, S2).
    if(shareable && !(request->flags&engine_ddi::kMemoryDedicated))
        return refuse("shareable heap without a resource",E_NOTIMPL,*request);
    if(const unsigned unimplemented=unsigned(heap.Flags)&~allowed)
        return refuse("heap flags",E_NOTIMPL,*request,unimplemented);
    if(heap.CreationNodeMask>1 || heap.VisibleNodeMask>1)return refuse("node mask",E_NOTIMPL,*request);
    if(!surface && !cross_adapter_res && (request->surface_row_pitch || request->surface_layout_size))
        return refuse("surface fields without a surface",E_INVALIDARG,*request);
    if(!engine_layout_texture && (request->engine_layout_record || request->engine_layout_bytes))
        return refuse("engine layout record without flag",E_INVALIDARG,*request);
    BC250_SHARED_RESOURCE engine_texture_record{};
    if(engine_layout_texture){
        const auto* r=request->resource;
        if((heap.Flags&(D3D12DDI_HEAP_FLAG_PRIMARY|D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE)) ||
           heap.CPUPageProperty!=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE ||
           heap.MemoryPool!=D3D12DDI_MEMORY_POOL_L1 || !r || r->ResourceType!=D3D12DDI_RT_TEXTURE2D ||
           !request->memory_type_bits || request->alignment>BC250_SHARED_RESOURCE_MAX_ALIGNMENT ||
           (request->byte_size&4095) || !request->engine_layout_record ||
           request->engine_layout_bytes!=BC250_SHARED_RESOURCE_BYTES)
            return refuse("engine layout texture",E_INVALIDARG,*request);
        if(!Bc250SharedResourceWhyOk(Bc250SharedResourceDecodeWhy(request->engine_layout_record,
                                                                  request->engine_layout_bytes,&engine_texture_record)))
            return refuse("engine layout texture record",E_INVALIDARG,*request);
        if(engine_texture_record.Dimension!=BC250_SHARED_RESOURCE_TEXTURE2D ||
           engine_texture_record.Width!=r->Width || engine_texture_record.Height!=r->Height ||
           engine_texture_record.MipLevels!=r->MipLevels || engine_texture_record.ArraySize!=r->DepthOrArraySize ||
           engine_texture_record.Format!=unsigned(r->Format) ||
           engine_texture_record.MemoryTypeBits!=request->memory_type_bits ||
           request->byte_size<engine_texture_record.MemorySize)
            return refuse("engine layout texture match",E_INVALIDARG,*request);
    }
    D3DDDIFORMAT surface_format=D3DDDIFMT_UNKNOWN;
    // BD-133: the row of the driver's own Present copy surface of a B8G8R8X8 source, when that is the row (below).
    const AMDGPU_WDDM_SURFACE_FORMAT* own=nullptr;
    bool surface_scanout=false;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID surface_scanout_source=D3DDDI_ID_UNINITIALIZED;
    uint32_t surface_scanout_source_count=BC250_SCANOUT_CAPS_MAX_SOURCES;
    uint32_t shared_bind=0;
    if(surface){
        const auto* r=request->resource;
        // The shape both linear surfaces share: one 2D texture of one mip, one slice and one sample, on a
        // GPU-only heap that is not system-wide coherent.
        if((heap.Flags&D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE) ||
           heap.CPUPageProperty!=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE || !r ||
           r->ResourceType!=D3D12DDI_RT_TEXTURE2D || r->DepthOrArraySize!=1 || r->MipLevels!=1 ||
           r->SampleDesc.Count!=1 || r->SampleDesc.Quality || r->Width>UINT32_MAX)
            return refuse(primary?"primary shape":"shared surface shape",E_NOTIMPL,*request);
        if(primary && !(heap.Flags&D3D12DDI_HEAP_FLAG_PRIMARY))
            return refuse("primary shape",E_NOTIMPL,*request);
        // BD-075: a shared surface is nobody's primary, and it lives in the one video memory pool this part
        // has. A primary heap with the shareable flag would be two contracts at once.
        if(shared_surface && ((heap.Flags&D3D12DDI_HEAP_FLAG_PRIMARY) || heap.MemoryPool!=D3D12DDI_MEMORY_POOL_L1))
            return refuse("shared surface shape",E_NOTIMPL,*request);
        // The storage formats the compositor may open, from the one table the kernel driver and the
        // compositor's UMD read as well. M15.14: when the scan-out mode is selected and this format is
        // also a SCANOUT_PRIMARY row - BGRA8, RGBA8 when the kernel driver publishes
        // BC250_SCANOUT_CAPS_PLANE_FORMATS (0.7.216.20), RGB10A2 only when it also publishes
        // BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT (BD-224); never the FP16 composed primary - the
        // buffer is admitted as a scan-out primary instead, so the display pipeline can read it
        // directly. The mode is off by default; the kernel driver still decides whether any flip of the
        // surface is admitted, against the source mode's geometry and the segment the allocation landed in.
        // BD-075 round 2 (2026-10-06): a shared surface is looked up with Bc250SharedSurfaceFormat, which admits
        // a storage format OR the sRGB view that shares that storage and that LB7A row - the same lookup the wire's
        // encoder, the D3D11 shell and engine-ddi's composed_format use. This gate was the last caller of
        // amdgpu_wddm_surface_format_by_dxgi for a shared surface, the storage column alone, and it is where
        // s12to11-srgb died: engine-ddi admitted B8G8R8A8_UNORM_SRGB (91) and retried, the shell found no row and
        // refused with "shared surface format" E_NOTIMPL, which the create slot reported as E_OUTOFMEMORY. A format
        // the wire admits and this gate refuses is uncreatable with nothing saying why.
        // A primary keeps the storage column: a primary's D3DDDIFORMAT cannot express an sRGB view, and the
        // SCANOUT_PRIMARY X8 row has no DXGI format at all (dxgi == 0), so Bc250SharedSurfaceFormat would never
        // return it.
        // BD-408: a shared surface of a runtime resource is looked up by its record row, which also admits the X
        // views of a storage row (88 and 93 over BGRA8; bc250_shared_surface.h, Bc250SharedSurfaceRecordFormat
        // says why that is sound). The driver's own copy surface below keeps the composed lookup, so its form
        // (BD-133) does not change.
        const auto* composed=shared_surface
            ?(driver_surface?Bc250SharedSurfaceFormat(static_cast<unsigned long>(r->Format))
                            :Bc250SharedSurfaceRecordFormat(static_cast<unsigned long>(r->Format)))
            :amdgpu_wddm_surface_admit(amdgpu_wddm_surface_format_by_dxgi(unsigned(r->Format)),
                                       AMDGPU_WDDM_SURFACE_COMPOSED);
        // BD-133, the D3D9 back buffer: the Present copy of a B8G8R8X8 source (88, or its sRGB view 93) takes the
        // A8R8G8B8 row, the A tag of the X8 row's bytes (present-copy.h, present_copy_own_format and
        // present_copy_alpha_tag), which no lookup above returns because 88 and 93 are not that row's DXGI numbers.
        // Only a surface of the driver's own may have it - nobody opens it and it is never scanned out
        // (present-copy.h says why the table itself is not changed) - so a request with a runtime resource is
        // refused exactly as before. The wire has no record for a B8G8R8X8 source, so neither form of it gets the
        // 64-byte E26R v3 record, which would name the source's DXGI format: both are the 12-byte v1 record below
        // (prepare_surface), the shared form without the PRIMARY flag and the primary form with it.
        own=!composed && driver_surface?present_copy_own_format(unsigned(r->Format)):nullptr;
        const auto* row=composed?composed:own;
        // Every reason not to ask for scan-out stands the request down to this composed primary instead
        // of failing the allocation; the clauses and why each one exists are in scanout-mode.h. They
        // include the operator's switches on both sides (scanout-flip-off, the kernel driver's published
        // trailer, the desktop route's DwmForceCpu), the compositor's own route, the source mode's
        // geometry and the pitch, because a request the kernel driver would refuse at flip time, or one
        // the compositor could not read, is worse than no request: the buffer would be in VRAM with no
        // CPU mapping, and the refusal would come after SharedPrimaryTransition.
        // BD-133, review finding 5: a surface of the driver's own is only ever the source of a CP DMA copy, and
        // no video present source ever flips it. The primary form of such a request exists because the runtime
        // may refuse the shared form for an allocation with no runtime resource, not because the buffer is a
        // primary; so it keeps the composed primary's format and stands scan-out down here, before the decision
        // is asked, as the other clauses of scanout-mode.h stand it down. Admitting it would put it in the local
        // segment as a scan-out primary of video present source 0, against the real primary of that source.
        if(primary && !driver_surface){
            // WDK D3D12DDIARG_CREATERESOURCE_0088 and D3D12DDIARG_CREATEHEAP_0001 carry no VidPnSourceId
            // or pPrimaryDesc at create time (only D3D12DDIARG_PRESENT_0001 carries VidPnSourceID later).
            // Source 0 may only be used when the KMD trailer confirms a single-source adapter; on a
            // multi-source adapter we stand down to a composed primary rather than guessing source 0.
            // The trailer and the compositor's record of this moment: the geometry clause compares the
            // chain with the source mode the kernel driver has committed now, which a game may have changed
            // since the device was made, and dwm.exe may have restarted on another route since then. The
            // off switch is asked first, so a start that turned scan-out off reads neither.
            const bool off=scanout_request().state==ScanoutSwitch::Off;
            const bc250_scanout_caps caps=off?bc250_scanout_caps{}:scanout_caps_now();
            const bool single_source=bc250_scanout_single_source(&caps)!=0;
            const D3DDDI_VIDEO_PRESENT_SOURCE_ID active_source=bc250_scanout_single_active_source(&caps);
            const uint32_t source_count=bc250_scanout_source_count(&caps);
            bc250_desktop_route desktop{};
            const unsigned desktop_status=off?BC250_DESKTOP_ROUTE_READ_ABSENT:desktop_route_now(&desktop);
            const bool desktop_gpu=scanout_desktop_gpu(desktop_status,&desktop,caps);
            ScanoutDecision decision=scanout_decide(scanout_request(),caps,force_cpu_,desktop_gpu,
                unsigned(r->Format),unsigned(r->Width),r->Height,request->surface_row_pitch,false,force_cpu_denied_);
            // C71: a chain made before the mode commit is not the trailer's geometry yet. The kernel driver's
            // mode list is asked only on a confirmed single active source (querying that active source id),
            // and only a geometry it offers turns the answer; every later clause still applies.
            ScanoutModeList modes=ScanoutModeList::NotRead;
            if(single_source && decision.reason==ScanoutStandDown::SourceGeometry){
                modes=mode_list_now(active_source,unsigned(r->Width),r->Height);
                if(modes==ScanoutModeList::Offered)
                    decision=scanout_decide(scanout_request(),caps,force_cpu_,desktop_gpu,unsigned(r->Format),
                                            unsigned(r->Width),r->Height,request->surface_row_pitch,true,
                                            force_cpu_denied_);
            }
            if(single_source && decision.admitted){
                const auto* direct=amdgpu_wddm_surface_admit(amdgpu_wddm_surface_format_by_dxgi(unsigned(r->Format)),
                                                             AMDGPU_WDDM_SURFACE_SCANOUT_PRIMARY);
                // The decision has already admitted the row; a null here would be a contract drift between
                // the two lookups, and the composed primary is the safe answer to that as well.
                if(direct){
                    row=direct;surface_scanout=true;
                    surface_scanout_source=active_source;
                    surface_scanout_source_count=source_count;
                }
            }
            scanout_note(decision,caps,force_cpu_,
                         off?"not-read":bc250_desktop_route_text(desktop_status,desktop.route),desktop.pid,modes,
                         unsigned(r->Format),unsigned(r->Width),r->Height,request->surface_row_pitch);
        }
        if(!row)return refuse(primary?"primary format":"shared surface format",E_NOTIMPL,*request);
        surface_format=static_cast<D3DDDIFORMAT>(row->d3dddi);
        // BD-075: what the opener may build over this surface, in the D3D11 numbers the record carries. The
        // DDI's flags are positive, so an opener is told the three views the creator asked for and no more.
        if(shared_surface){
            if(r->Flags&D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE)
                shared_bind|=uint32_t(BC250_SHARED_BIND_SHADER_RESOURCE);
            if(r->Flags&D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)
                shared_bind|=uint32_t(BC250_SHARED_BIND_RENDER_TARGET);
            if(r->Flags&D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)
                shared_bind|=uint32_t(BC250_SHARED_BIND_UNORDERED_ACCESS);
        }
        if(!request->memory_type_bits || !request->surface_row_pitch || !request->surface_layout_size ||
           request->surface_layout_size>request->byte_size)
            return refuse(primary?"primary layout":"shared surface layout",E_INVALIDARG,*request);
    }
    // The allocation is raw memory; the engine places the buffer or image in it. A texture is admitted only as
    // the one resource of a heap (a committed resource): primaries and texture-only heaps for later placement
    // each need their own contract. BD-430: on a CPU-visible heap the engine places the texture in the heap's
    // memory, with the tiling it has on every heap, and describes that tiling to the runtime (engine ABI V16).
    // Such a heap must be in L0 and allow buffers, because the engine accepts a CPU-visible heap only when it
    // allows buffers (V10). The memory type follows the rules of a buffer on the same heap, systemwide coherency
    // included (below); the engine checks the texture's own memory types when it places the texture.
    bool texture=false;
    if(request->resource)switch(request->resource->ResourceType){
    case D3D12DDI_RT_BUFFER:break;
    case D3D12DDI_RT_TEXTURE1D:case D3D12DDI_RT_TEXTURE2D:case D3D12DDI_RT_TEXTURE3D:texture=true;break;
    default:return refuse("resource type",E_NOTIMPL,*request);
    }
    constexpr unsigned textures=D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
    if(cross_adapter_res){
        if(!request->resource || (request->resource->ResourceType!=D3D12DDI_RT_TEXTURE2D &&
                                  request->resource->ResourceType!=D3D12DDI_RT_TEXTURE3D) ||
           !(unsigned(heap.Flags)&(textures|D3D12DDI_HEAP_FLAG_BUFFERS)))
            return refuse("cross-adapter texture shape",E_NOTIMPL,*request);
    } else if(texture){
        const bool cpu_visible=heap.CPUPageProperty!=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
        if(!(request->flags&engine_ddi::kMemoryDedicated) || !(unsigned(heap.Flags)&(textures|D3D12DDI_HEAP_FLAG_BUFFERS)) ||
           (cpu_visible && (heap.MemoryPool!=D3D12DDI_MEMORY_POOL_L0 || !(heap.Flags&D3D12DDI_HEAP_FLAG_BUFFERS))) ||
           (!cpu_visible && (heap.Flags&D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE)))
            return refuse("texture on this heap",E_NOTIMPL,*request);
    } else if(!(heap.Flags&D3D12DDI_HEAP_FLAG_BUFFERS) &&
              !(cross_adapter_heap && !request->resource && (unsigned(heap.Flags)&textures)))
        return refuse("buffer heap",E_NOTIMPL,*request);
    // BD-217: select the supported sharing representation for the narrow shared_surface_shape envelope.
    // On 64-bit processes EnvelopeCreate::Probe is the default (heap-import.h): private textures keep tiled
    // BC2A placement and only a runtime E_INVALIDARG refusal falls back to LB7A linear. On 32-bit processes
    // (or with private-tiled-off) EnvelopeCreate::Linear returns kShareRequired before any allocation.
    const bool envelope=shareable && !surface;
    if(envelope && envelope_==EnvelopeCreate::Linear){
        report_.stage=ImportStage::Surface;
        report_.refusal="shared resource needs a surface record";
        return engine_ddi::kShareRequired;
    }
    // private-tiled (EnvelopeCreate::Probe): the ordinary allocation is asked for first, in the form that the
    // runtime refuses for a resource created shared, and only that refusal gives the answer above. The Vulkan
    // side of the request does not change: the heap is GPU-only and the import is device-local.
    const bool share_probe=envelope && envelope_==EnvelopeCreate::Probe && texture;
    // The memory of the heap from its pool and CPU page property (heap-access.h): the BC2A domain and CPU intent,
    // and the Vulkan memory property flags to require and avoid.
    const HeapAccess selected=heap_access(heap.MemoryPool,heap.CPUPageProperty,
                                          (heap.Flags&D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE)!=0);
    if(selected.refusal)return refuse(selected.refusal,E_NOTIMPL,*request);
    const AllocationAccess access=selected.access;
    const VkMemoryPropertyFlags want=selected.want;
    const VkMemoryPropertyFlags avoid=selected.avoid;
    AllocationRequest allocation;HRESULT hr=S_OK;uint64_t alignment=0;uint32_t bits=0;
    if(surface){
        report_.stage=ImportStage::Surface;
        // The image's own requirements, from engine-ddi: no buffer is ever bound to this memory, and
        // the address has to suit the image alone. The description is refused here, before any callback.
        bits=request->memory_type_bits;alignment=std::max<uint64_t>(4096,request->alignment);
        if(shared_surface && !own)
            hr=allocation.prepare_shared_surface(static_cast<uint32_t>(request->resource->Width),
                request->resource->Height,request->surface_row_pitch,unsigned(request->resource->Format),
                request->byte_size,shared_bind,request->rt_owner.handle);
        else if(shared_surface)
            // BD-133: the shared form of the copy surface of a B8G8R8X8 source has no PRIMARY flag or runtime
            // resource and names video present source 0. No process opens this private copy as a shared resource.
            // The v4 record keeps Shared 1 placement but removes its handle-based CPU view. Only this
            // private GPU-copy destination makes that promise; no opener ever reads its resource record.
            hr=allocation.prepare_surface(static_cast<uint32_t>(request->resource->Width),request->resource->Height,
                 request->surface_row_pitch,surface_format,request->byte_size,nullptr,false,false,false,true,true,
                 D3DDDI_ID_UNINITIALIZED);
        else
            hr=allocation.prepare_surface(static_cast<uint32_t>(request->resource->Width),request->resource->Height,
                request->surface_row_pitch,surface_format,request->byte_size,request->rt_owner.handle,
                scanout_request().present_cached,!scanout_request().present_noprimary,surface_scanout,
                driver_surface,false,surface_scanout?surface_scanout_source:D3DDDI_ID_UNINITIALIZED,
                surface_scanout_source_count);
        if(FAILED(hr))return hr;
    } else if(engine_layout_texture){
        report_.stage=ImportStage::Surface;
        bits=request->memory_type_bits;alignment=std::max<uint64_t>(4096,request->alignment);
        hr=allocation.prepare_engine_layout_texture(engine_texture_record,request->byte_size,alignment,
                                                    request->rt_owner.handle);
        if(FAILED(hr))return hr;
    } else {
    report_.stage=ImportStage::Probe;
    VkMemoryRequirements needs{};hr=probe_buffer(request->byte_size,&needs);if(FAILED(hr))return hr;
    bits=needs.memoryTypeBits;if(request->memory_type_bits)bits&=request->memory_type_bits;
    alignment=std::max<uint64_t>(65536,std::max<uint64_t>(request->alignment,needs.alignment));
    const uint64_t bytes=std::max<uint64_t>(request->byte_size,needs.size);
    if(cross_adapter_res){
        const auto* r=request->resource;
        const uint64_t aligned_bytes=(bytes+4095ull)&~4095ull;
        if(r->ResourceType==D3D12DDI_RT_TEXTURE2D && request->surface_row_pitch &&
           (request->surface_row_pitch&(BC250_CROSS_ADAPTER_PITCH_ALIGN-1))==0){
            hr=allocation.prepare_cross_adapter_surface(static_cast<uint32_t>(r->Width),r->Height,
                request->surface_row_pitch,unsigned(r->Format),aligned_bytes,request->rt_owner.handle);
            if(hr==E_NOTIMPL)
                hr=allocation.prepare_cross_adapter_heap(bytes,alignment,access,request->rt_owner.handle);
        } else {
            hr=allocation.prepare_cross_adapter_heap(bytes,alignment,access,request->rt_owner.handle);
        }
        if(FAILED(hr))return hr;
    } else if(cross_adapter_heap){
        hr=allocation.prepare_cross_adapter_heap(bytes,alignment,access,request->rt_owner.handle);
        if(FAILED(hr))return hr;
    } else {
    // BD-373 step 5 & BD-503 (the default, engine-layout-buffers-off turns it off): committed GPU-only buffers carry
    // BC250_SHARED_RESOURCE_BUFFER so a D3D12 opener can open them as buffers. On DDI 0115+, D3D12Core sets
    // D3D12DDI_HEAP_FLAG_0115_IMPLICIT only on committed resources' implicit heaps; explicit CreateHeap calls omit
    // IMPLICIT (even when D3D12Core synthesizes a buffer res_desc) and carry the app's real heap category mask, so
    // explicit DEFAULT heaps emit BC250_SHARED_RESOURCE_HEAP preserving their category mask for OpenSharedHandle.
    static_assert(BC250_SR_HEAP_NON_RT_DS_TEXTURES==unsigned(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) &&
                  BC250_SR_HEAP_BUFFERS==unsigned(D3D12DDI_HEAP_FLAG_BUFFERS) &&
                  BC250_SR_HEAP_RT_DS_TEXTURES==unsigned(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES),
                  "S26R shared-heap category mask matches D3D12DDI_HEAP_FLAGS");
    BC250_SHARED_RESOURCE engine_record{};
    const bool engine_layout_eligible=engine_layout_buffers_ && access==AllocationAccess::GpuOnly &&
        request->rt_owner.handle &&
        ((request->resource && request->resource->ResourceType==D3D12DDI_RT_BUFFER &&
          (request->flags&engine_ddi::kMemoryDedicated)) ||
         (!request->resource && !(request->flags&engine_ddi::kMemoryDedicated)));
#if defined(D3D12DDI_BUILD_VERSION_0119)
    const bool ddi_has_implicit=owner_ && (owner_->ddi_version>>16)>=D3D12DDI_BUILD_VERSION_0115;
    const bool explicit_shared_heap=engine_layout_eligible && ddi_has_implicit &&
        !(heap.Flags&D3D12DDI_HEAP_FLAG_0115_IMPLICIT);
#else
    const bool explicit_shared_heap=false;
#endif
    const bool committed_shared_buffer=engine_layout_eligible && !explicit_shared_heap &&
        request->resource && request->resource->ResourceType==D3D12DDI_RT_BUFFER &&
        (request->flags&engine_ddi::kMemoryDedicated);
    if(explicit_shared_heap){
        EngineLayoutHeapCreate create{};
        create.byte_size=request->byte_size;
        create.heap_categories=unsigned(heap.Flags)&BC250_SR_HEAP_CATEGORY_MASK;
        create.create_usage=kBufferProbeUsage;create.memory_size=bytes;
        create.memory_alignment=needs.alignment;create.memory_type_bits=bits;
        std::memcpy(create.device_uuid,device_uuid_,sizeof(create.device_uuid));
        std::memcpy(create.driver_uuid,driver_uuid_,sizeof(create.driver_uuid));
        if(alignment>BC250_SHARED_RESOURCE_MAX_ALIGNMENT || !engine_layout_heap_record(create,&engine_record))
            engine_record={};
    } else if(committed_shared_buffer){
        EngineLayoutBufferCreate create{};
        create.width=request->resource->Width;
        create.unordered_access=(request->resource->Flags&D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)!=0;
        create.create_usage=kBufferProbeUsage;create.buffer_size=request->byte_size;create.memory_size=bytes;
        create.memory_alignment=needs.alignment;create.memory_type_bits=bits;
        std::memcpy(create.device_uuid,device_uuid_,sizeof(create.device_uuid));
        std::memcpy(create.driver_uuid,driver_uuid_,sizeof(create.driver_uuid));
        // A buffer that the record cannot describe, or an address alignment above what an opener maps, keeps the
        // ordinary allocation.
        if(alignment>BC250_SHARED_RESOURCE_MAX_ALIGNMENT || !engine_layout_buffer_record(create,&engine_record))
            engine_record={};
    }
    hr=engine_record.Magic
           ?(engine_record.Dimension==BC250_SHARED_RESOURCE_HEAP
                 ?allocation.prepare_engine_layout_heap(engine_record,bytes,alignment,request->rt_owner.handle)
                 :allocation.prepare_engine_layout_buffer(engine_record,bytes,alignment,request->rt_owner.handle))
           :allocation.prepare(bytes,alignment,access,request->rt_owner.handle,share_probe);
    if(FAILED(hr))return hr;
    }
    }
    report_.stage=ImportStage::MemoryType;report_.bytes=allocation.held;report_.alignment=alignment;
    // The first admitted type that has `want` and none of `avoid`; only if there is none, the first that has `want`
    // (heap-access.h). Two passes, so the order the ICD reports its types in does not decide the memory of a heap.
    uint32_t type=UINT32_MAX;
    for(uint32_t pass=0;pass<2 && type==UINT32_MAX;++pass){
        const VkMemoryPropertyFlags reject=pass?0u:avoid;
        for(uint32_t i=0;i<properties_.memoryTypeCount;++i){
            const VkMemoryPropertyFlags flags=properties_.memoryTypes[i].propertyFlags;
            if((bits&(1u<<i)) && (flags&want)==want && !(flags&reject)){type=i;break;}
        }
        if(!avoid)break;
    }
    if(type==UINT32_MAX)return E_INVALIDARG;
    report_.memory_type=type;report_.stage=ImportStage::PagingQueue;
    if(!paging_open_.load(std::memory_order_acquire)){
        // Once, as before: a failed creation is not retried, and the calls after it fail at the map.
        // A thread that finds the creation under way waits for it here.
        HRESULT opened=S_OK;
        {
            const SrwExclusive life(paging_life_lock_);
            if(!paging_open_.load(std::memory_order_relaxed)){opened=paging_.open();paging_open_.store(true,std::memory_order_release);}
        }
        if(opened!=S_OK)return opened;
    }
    auto record=new(std::nothrow) Record(runtime_,callbacks_);if(!record)return E_OUTOFMEMORY;
    record->busy=true;record->surface=surface;
    record->no_cpu_access=Bc250SurfaceResourceNoCpuAccess(allocation.args.pPrivateDriverData,
                                                        allocation.args.PrivateDriverDataSize)!=0;
    // BD-133: the driver's own surface (above) takes no authority from an owner scope it happens to run inside,
    // because its release never asks for one.
    record->driver_surface=driver_surface;
    const DWORD authority=surface && !record->driver_surface && scope_owner_==this?GetCurrentThreadId():0;
    {SrwExclusive held(lock_);link_record(record);if(authority)set_authority(record,authority);}
    report_.stage=ImportStage::AllocateCallback;
    hr=record->allocation.open(allocation.args);
    // The probe's answer (BD-075, lab-20261005T172552Z, ddi.log line 50860): the runtime answers E_INVALIDARG to
    // the allocate callback of a shared resource whose ordinary allocation has a CPU view. It is read only here,
    // for the first request of a create inside the shareable envelope, which has not yet asked the engine for
    // anything. Every other status and every other allocation keeps the runtime's answer unchanged.
    const bool share_required=share_probe && hr==E_INVALIDARG;
    {SrwExclusive held(lock_);record->busy=false;if(hr==S_OK){record->handle=record->allocation.handle();index_handle(record);}}
    // BD-101: the mapping carries the request's alignment, so a heap that asks for more than the address the
    // runtime picks by itself (the 4 MiB MSAA placement alignment, or a 64 KiB heap over a 4 KiB-aligned LB7A
    // cross-adapter surface allocation) is mapped inside a reservation at an aligned offset instead of being
    // refused below.
    const UINT64 placed=(cross_adapter_res && allocation.surface.magic==kLb7aMagic)
        ?PagingDomain::kPage:PagingDomain::kMapGranularity;
    if(hr==S_OK){report_.stage=ImportStage::Map;hr=paging_.map(record->allocation.handle(),allocation.held,record->mapping,alignment,placed);}
    // The runtime makes a new heap resident only after this DDI returns, on its own paging queue,
    // and makes only its queues' contexts wait for that. The engine also submits on contexts the
    // runtime never sees, so trial 153 faulted when GPU work touched a mapped but uncommitted range.
    // BD-052: this reference covers that window. On the shipped residency_hold=true path, GPU submissions
    // order behind the paging fence asynchronously via order_internal_submission() rather than stalling
    // the CPU here, and end_residency_hold() hands the reference back once the runtime names the heap.
    // On the lab release arm (residency_hold=false), release_import_residency() waits on CPU before Evict.
    if(hr==S_OK){report_.stage=ImportStage::Resident;hr=paging_.make_resident(record->mapping);}
    UINT64 address=0;
    // Do not block the CPU on a pending paging fence during heap creation: VirtualAddress is valid
    // immediately, GPU submissions order behind the paging fence via order_internal_submission(), and
    // CPU Lock2 / teardown wait via wait_ready().
    if(hr==S_OK){report_.stage=ImportStage::MapReady;hr=paging_.address(record->mapping,&address);}
    else if(report_.stage==ImportStage::Resident){
        // The mapping itself was accepted: let it complete so that the release below can free it.
        UINT64 ignored=0;(void)paging_.wait_ready(record->mapping,&ignored);
    }
    if(hr==S_OK){
        report_.stage=ImportStage::AddressAlignment;report_.address=address;
        // The backstop of the reservation route above: the address must satisfy the request whichever way it
        // was obtained. BD-101: this check held and returned hr directly, so report_.refusal stayed empty and
        // no line said which stage declined; it now answers through the module's refusal, like every other one.
        if(address&(alignment-1))
            hr=refuse_address("address alignment",E_INVALIDARG,allocation.held,alignment,address);
        else if(!bc250_hosted_va_importable(address,allocation.held))
            hr=refuse_address("address range",E_INVALIDARG,allocation.held,alignment,address);
    }
    if(hr==S_OK){
        report_.stage=ImportStage::Import;
        bc250_host_import host{};host.sType=BC250_HOST_IMPORT_FLAGS_STYPE;host.identity=identity_;
        host.allocation=record->allocation.handle();host.va=address;host.size=allocation.held;
        // The engine maps a CPU-visible heap. dispatch() answers the ICD's Lock2 and Unlock2 for it.
        if(access!=AllocationAccess::GpuOnly)host.flags|=BC250_HOST_IMPORT_CPU_MAP;
        if(surface_scanout)host.flags|=BC250_HOST_IMPORT_PRIMARY;
        VkMemoryAllocateFlagsInfo flags{};flags.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
        flags.flags=VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;flags.pNext=&host;
        VkMemoryAllocateInfo info{};info.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;info.pNext=&flags;
        info.allocationSize=host.size;info.memoryTypeIndex=type;
        VkDeviceMemory imported=VK_NULL_HANDLE;
        report_.vk_result=allocate_(device_,&info,nullptr,&imported);hr=from_vk(report_.vk_result);
        if(hr==S_OK && !imported)hr=E_UNEXPECTED;
        if(hr==S_OK){
            // BD-052: the residency reference this import took goes back here, before the record is
            // published and before this DDI returns. The engine's work inside this DDI is done (the import
            // above is the last of it); the runtime owns the residency of the heap from now on, and a heap
            // the application asked to be created non-resident gets no pfnMakeResident at all (CONTRACT:
            // ResourceHeaps.md line 1011, and D3D12DDI_HEAP_FLAGS has no CREATE_NOT_RESIDENT bit).
            // Unconditional: no gate and no policy may leave it resident here.
            hr=release_import_residency(*record);
            if(hr==S_OK){
                // Read before the record is published: after that the engine's release may run on any thread.
                const unsigned returned_flags=record->allocation.returned_flags();
                const bool returned_resource=record->allocation.returned_resource()!=0;
                {
                    SrwExclusive held(lock_);
                    record->imported={sizeof(engine_ddi::ImportedMemory),type,imported,host.size,host.allocation,0,address,record};
                    record->retired=false;*out=record->imported;
                }
                report_.stage=ImportStage::Done;
                // private-tiled: a texture of the envelope that stayed tiled, or the linear surface that the
                // refused probe of the same create asked for (a request with a runtime resource: never the
                // driver's own Present copy surface).
                if(share_probe){
                    envelope_tiled_.fetch_add(1,std::memory_order_relaxed);
                    envelope_note(false,*request->resource,host.size,returned_flags,returned_resource);
                } else if(envelope_==EnvelopeCreate::Probe && shared_surface && !driver_surface)
                    envelope_note(true,*request->resource,host.size,returned_flags,returned_resource);
                return S_OK;
            }
            // The residency increment did not go back. Publish no heap and keep
            // the original callback failure; cleanup owns the allocation until
            // its destruction succeeds. The Vulkan import was not in the record.
            report_.stage=ImportStage::Resident;report_.refusal="residency hand-back";
            (void)release_import(*record,imported);
        }
    }
    // Failed construction transfers nothing to engine-ddi. Pending mapping and
    // cleanup failures remain owned for an explicit later close, never forgotten.
    if(release(*record)==S_OK)erase(record);
    if(share_required){
        // Nothing of the probe is left: the callback made no allocation, and the record is released above.
        envelope_shared_.fetch_add(1,std::memory_order_relaxed);
        report_.refusal="shared resource needs a surface record";
        return engine_ddi::kShareRequired;
    }
    return hr;
}
// BD-075, the open half. No allocate callback runs here: the allocation exists, the runtime opened it for this
// device and destroys it itself. Everything after the callback is the same work allocate() does, in the same
// order and for the same reasons (trial 153: the VA must not leave before the allocation is resident), and
// with the same hand-back of the residency reference inside this DDI (BD-052).
HRESULT RuntimeHeapImports::adopt_import(const engine_ddi::AdoptRequest* request,engine_ddi::ImportedMemory* out) noexcept {
    if(out)*out={};
    report_={};report_.stage=ImportStage::Request;
    if(!active_.load() || !domain_.entered() || !initialized_)return E_UNEXPECTED;
    drain(false);
    // Three groups / five AdoptRequest::flags masks (engine-ddi.h, AdoptRequest): (1) linear surface / ENGINE LAYOUT
    // texture with image memory types, (2) dedicated buffer / cross-adapter 2D row-major texture (GPU-only or
    // CPU-visible, non-placeable), and (3) placeable shared heap / ExistingHeap / cross-adapter heap (GPU-only or
    // CPU-visible, admits placed resources and sparse tile backing). Groups (2) and (3) probe buffer memory types.
    constexpr uint32_t surface_flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable|
        engine_ddi::kMemoryLinearSurface;
    constexpr uint32_t buffer_flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable;
    constexpr uint32_t cpu_buffer_flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable|
        engine_ddi::kMemoryCpuVisible;
    constexpr uint32_t cpu_heap_flags=engine_ddi::kMemoryShareable|engine_ddi::kMemoryCpuVisible;
    constexpr uint32_t gpu_heap_flags=engine_ddi::kMemoryShareable;
    const bool surface=request && request->flags==surface_flags;
    const bool cpu_buffer=request && request->flags==cpu_buffer_flags;
    const bool cpu_heap=request && request->flags==cpu_heap_flags;
    const bool gpu_heap=request && request->flags==gpu_heap_flags;
    const bool cpu_visible=cpu_heap || cpu_buffer;
    const bool placeable=cpu_heap || gpu_heap;
    const bool buffer=request && (request->flags==buffer_flags || cpu_buffer || placeable);
    if(!request || !out || request->size!=sizeof(*request) || (!surface && !buffer) ||
       !request->allocation || (surface && !request->memory_type_bits) || (buffer && request->memory_type_bits) ||
       !request->byte_size || !request->alignment ||
       (request->alignment&(request->alignment-1)) || (request->byte_size&4095)){
        report_.refusal="malformed adopt request";return E_INVALIDARG;
    }
    uint64_t alignment=std::max<uint64_t>(4096,request->alignment);
    uint32_t bits=request->memory_type_bits;
    if(buffer){
        report_.stage=ImportStage::Probe;
        VkMemoryRequirements needs{};
        const HRESULT probed=probe_buffer(request->byte_size,&needs);
        if(FAILED(probed))return probed;
        bits=needs.memoryTypeBits;alignment=std::max<uint64_t>(alignment,needs.alignment);
        if(placeable)alignment=std::max<uint64_t>(65536,alignment);
        if(needs.size>request->byte_size){report_.refusal="buffer needs more than the allocation";return E_INVALIDARG;}
    }
    report_.stage=ImportStage::MemoryType;report_.bytes=request->byte_size;report_.alignment=alignment;
    uint32_t type=UINT32_MAX;
    if(cpu_visible){
        const VkMemoryPropertyFlags want_cached=
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        const VkMemoryPropertyFlags want_coherent=
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for(uint32_t i=0;i<properties_.memoryTypeCount;++i)if((bits&(1u<<i)) &&
            (properties_.memoryTypes[i].propertyFlags&want_cached)==want_cached){type=i;break;}
        if(type==UINT32_MAX)
            for(uint32_t i=0;i<properties_.memoryTypeCount;++i)if((bits&(1u<<i)) &&
                (properties_.memoryTypes[i].propertyFlags&want_coherent)==want_coherent){type=i;break;}
        if(type==UINT32_MAX){report_.refusal="no host-visible coherent memory type";return E_INVALIDARG;}
    } else {
        for(uint32_t i=0;i<properties_.memoryTypeCount;++i)if((bits&(1u<<i)) &&
            (properties_.memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            {type=i;break;}
        if(type==UINT32_MAX){report_.refusal="no device-local memory type";return E_INVALIDARG;}
    }
    report_.memory_type=type;report_.stage=ImportStage::PagingQueue;
    if(!paging_open_.load(std::memory_order_acquire)){
        HRESULT opened=S_OK;
        {
            const SrwExclusive life(paging_life_lock_);
            if(!paging_open_.load(std::memory_order_relaxed)){opened=paging_.open();paging_open_.store(true,std::memory_order_release);}
        }
        if(opened!=S_OK)return opened;
    }
    auto record=new(std::nothrow) Record(runtime_,callbacks_);if(!record)return E_OUTOFMEMORY;
    record->busy=true;record->surface=surface;record->adopted=true;record->placeable=placeable;
    // Adopted records authorize pfnDeallocateCb via the calling thread's destroy owner scope (not create scope),
    // so failed-open rollbacks inside pfnOpenHeapAndResource never call pfnDeallocateCb.
    record->authority=0;
    // Several records may hold one borrowed handle. An application may call OpenSharedHandle twice on one device
    // for the same NT handle, and nothing we can read promises that dxgkrnl answers with two different allocation
    // handles; engine-ddi asks the shell once per open either way, so the second open must get its own import, not
    // a refusal (BD-075 review, 2026-10-06; before it, that second open failed with E_OUTOFMEMORY while the
    // boundary's own test asserted it succeeds). What the store needed instead was to stop identifying an import
    // by its handle: free() and destroy_in_owner_scope identify the exact record by the cookie the import carries;
    // borrow_backing/return_backing scan records_ and coalesce active borrows per handle so free() protects every
    // record sharing an in-flight borrowed handle, while Lock2/Unlock2 still inspect the head-most record's own
    // state checks. A handle this
    // driver created itself is a different matter and still refused: that would be the store corruption the first
    // form of this check was written for.
    // The check and the insert are one hold, so two threads adopting the same handle cannot both pass it.
    bool ours=false;
    {
        SrwExclusive held(lock_);
        for(auto other=handle_buckets_[hash_handle(request->allocation,kRecordBuckets-1u)];other;other=other->handle_next)
            if(other->handle==request->allocation && !other->adopted){ours=true;break;}
        if(!ours)link_record(record);
    }
    if(ours){
        delete record;
        report_.refusal="the allocation is one this driver created";
        return E_INVALIDARG;
    }
    HRESULT hr=record->allocation.adopt(request->allocation,request->rt_owner.handle);
    {SrwExclusive held(lock_);record->busy=false;if(hr==S_OK){record->handle=record->allocation.handle();index_handle(record);}}
    // The creator chose the placement of the allocation (BD-373, lab 2026-11-13: a 100-byte D3D11 shared buffer, one
    // page, mapped at a 4 KiB address that the 64 KiB check refused). The opener needs the heap alignment, so it
    // asks for it through a reservation whenever that is above one page, whatever the creator's blob said.
    if(hr==S_OK){report_.stage=ImportStage::Map;
        hr=paging_.map(record->allocation.handle(),request->byte_size,record->mapping,alignment,PagingDomain::kPage);}
    if(hr==S_OK){report_.stage=ImportStage::Resident;hr=paging_.make_resident(record->mapping);}
    UINT64 address=0;
    if(hr==S_OK){report_.stage=ImportStage::MapReady;hr=paging_.wait_ready(record->mapping,&address);}
    else if(report_.stage==ImportStage::Resident){
        UINT64 ignored=0;(void)paging_.wait_ready(record->mapping,&ignored);
    }
    if(hr==S_OK){
        report_.stage=ImportStage::AddressAlignment;report_.address=address;
        if(address&(alignment-1))
            hr=refuse_address("address alignment",E_INVALIDARG,request->byte_size,alignment,address);
        else if(!bc250_hosted_va_importable(address,request->byte_size))
            hr=refuse_address("address range",E_INVALIDARG,request->byte_size,alignment,address);
    }
    bool residency_evict_attempted=false;
    if(hr==S_OK){
        report_.stage=ImportStage::Import;
        bc250_host_import host{};host.sType=BC250_HOST_IMPORT_FLAGS_STYPE;host.identity=identity_;
        host.allocation=record->allocation.handle();host.va=address;host.size=request->byte_size;
        if(cpu_visible)host.flags=BC250_HOST_IMPORT_CPU_MAP;
        VkMemoryAllocateFlagsInfo flags{};flags.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
        flags.flags=VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;flags.pNext=&host;
        VkMemoryAllocateInfo info{};info.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;info.pNext=&flags;
        info.allocationSize=host.size;info.memoryTypeIndex=type;
        VkDeviceMemory imported=VK_NULL_HANDLE;
        report_.vk_result=allocate_(device_,&info,nullptr,&imported);hr=from_vk(report_.vk_result);
        if(hr==S_OK && !imported)hr=E_UNEXPECTED;
        if(hr==S_OK){
            // BD-052, as in allocate(): the reference goes back before the record is published and before
            // this DDI returns. The runtime has not yet returned this open handle
            // to the application, so the Evict here names the live allocation.
            residency_evict_attempted=true;
            hr=release_import_residency(*record);
            if(hr==S_OK){
                SrwExclusive held(lock_);
                record->imported={sizeof(engine_ddi::ImportedMemory),type,imported,host.size,host.allocation,0,address,record};
                record->retired=false;*out=record->imported;
                report_.stage=ImportStage::Done;return S_OK;
            }
            // A failed open publishes no imported memory. The runtime owns the
            // opened allocation's destruction; delayed cleanup must not Evict a
            // borrowed handle after that destruction (BD-075).
            report_.stage=ImportStage::Resident;report_.refusal="residency hand-back";
            (void)release_import(*record,imported);
        }
    }
    // If adopt_import failed while our mapping holds residency (e.g. make_resident returned E_UNEXPECTED
    // after marking resident, or AddressAlignment/Import failed before release_import_residency), the opened
    // handle is still live on this thread so release() must evict our residency increment before unmapping.
    // Skip when release_import_residency already attempted Evict (residency_evict_attempted) or when
    // MapReady failed with a still-pending paging fence for later close.
    const bool adopt_handle_live=!residency_evict_attempted && report_.stage!=ImportStage::MapReady;
    if(release(*record,adopt_handle_live)==S_OK)erase(record);
    return hr;
}
HRESULT RuntimeHeapImports::free(const engine_ddi::ImportedMemory* memory,bool proved) noexcept {
#ifdef AMDGPU_WDDM_TEST_EXPERIMENT_LOOKUPS
    ImportLookupCheck lookups;
#endif
    free_report_={};free_report_.stage=FreeStage::Request;
    if(!active_.load() || !domain_.entered())return E_UNEXPECTED;
    if(!memory || memory->size!=sizeof(*memory))return E_INVALIDARG;
    free_report_.stage=FreeStage::Record;
    free_report_.gpu_va=memory->gpu_va;free_report_.byte_size=memory->byte_size;
    Record* record=nullptr;VkDeviceMemory imported=VK_NULL_HANDLE;bool quarantine=false;
    {
        SrwExclusive held(lock_);
        // By the cookie, not by the handle: one borrowed handle may have several records (adopt), and the cookie
        // is the only field that names exactly one of them. It is still validated against records_ before it is
        // dereferenced, and every other field of the import must match that record.
        record=find_import(memory);
        if(!record || record->imported.allocation!=memory->allocation || record->retired ||
           record->imported.memory!=memory->memory ||
           record->imported.byte_size!=memory->byte_size || record->imported.gpu_va!=memory->gpu_va)return E_INVALIDARG;
        // A residency hand-back on this record, its own Lock2/Unlock2 on another thread, or a runtime sparse-map
        // callback naming this record's kernel handle is in flight: retiring now would unmap or destroy an active
        // allocation. Check backing_borrowed across all records sharing record->handle so a dual-open handle stays
        // protected regardless of which record coalesced the borrow (BD-576).
        if(record->borrowed || record->backing_borrowed || record->busy)return E_PENDING;
        if(record->handle){
            for(auto r=handle_buckets_[hash_handle(record->handle,kRecordBuckets-1u)];r;r=r->handle_next)
                if(r->handle==record->handle && r->backing_borrowed)return E_PENDING;
        }
        // Retired and taken for the release in one hold: no other thread's call starts on it in between.
        record->retired=true;record->releasing=GetCurrentThreadId();
        if(!proved)record->unproved=true;
        free_report_.surface=record->surface;free_report_.adopted=record->adopted;
        free_report_.driver_surface=record->driver_surface;
        // A linear primary is never quarantined: only its own runtime resource may release it, inside the
        // destroy that ends it (release_owned), which a later drain is no longer inside. Nor is an adopted
        // opened heap/resource (BD-075 / d3cc07b7): pfnDestroyHeapAndResource must call pfnDeallocateCb before
        // returning so the kernel allocation and VidMm virtual-memory locks are released synchronously.
        quarantine=proved && policy_.holds() && !record->surface && !record->adopted;
        if(quarantine){imported=record->imported.memory;record->imported.memory=VK_NULL_HANDLE;}
    }
    if(!quarantine){
        HRESULT hr=release(*record);if(hr==S_OK)erase(record);return hr;
    }
    HRESULT hr=release_import(*record,imported);
    if(hr!=S_OK){SrwExclusive held(lock_);record->releasing=0;return hr;}
    // The snapshot is taken before the record is held, so that it covers every submission of every context
    // that reached the kernel before this release (device-progress.h). No lock of this module is held.
    ProgressSnapshot progress{};
    if(policy_.progress_gate && progress_.usable())progress_.snapshot(progress_.owner,&progress);
    {
        SrwExclusive held(lock_);
        record->progress=progress;
        detach(record);
        deposit(record);
    }
    drain(false);
    // The stage of this call is where its own import ended: held. What the drain did is in the counters.
    free_report_.stage=FreeStage::Quarantined;
    free_report_.held_count=held_count();free_report_.held_bytes=held_bytes();
    return S_OK;
}
HRESULT RuntimeHeapImports::dispatch(uint32_t op,void* argument) noexcept {
    if(!active_.load() || !domain_.entered())return E_UNEXPECTED;
    if(!argument)return E_INVALIDARG;
    const DWORD self=GetCurrentThreadId();
    if(op==BC250_HOST_Lock2){
        auto& a=*static_cast<D3DKMT_LOCK2*>(argument);
        Record* record=nullptr;
        {
            SrwExclusive held(lock_);
            record=find(a.hAllocation);
            if(!record || record->no_cpu_access || record->busy || record->locked || (record->releasing && record->releasing!=self) ||
               !kernel_.pfnLock2Cb)return E_INVALIDARG;
            record->busy=true;
        }
        HRESULT hr=S_OK;
        if(paging_.mapped(record->mapping)){
            UINT64 ignored=0;
            hr=paging_.wait_ready(record->mapping,&ignored);
        }
        D3DDDICB_LOCK2 b{};
        if(hr==S_OK){
            b.hAllocation=a.hAllocation;b.Flags.Value=a.Flags.Value;
            hr=kernel_.pfnLock2Cb(runtime_.handle,&b);
        }
        {SrwExclusive held(lock_);record->busy=false;if(hr==S_OK)record->locked=true;}
        if(hr==S_OK){a.pData=b.pData;if(!b.pData)return E_UNEXPECTED;}return hr;
    }
    if(op==BC250_HOST_Unlock2){
        auto& a=*static_cast<D3DKMT_UNLOCK2*>(argument);
        Record* record=nullptr;
        {
            SrwExclusive held(lock_);
            record=find(a.hAllocation);
            if(!record || record->busy || !record->locked || (record->releasing && record->releasing!=self) ||
               !kernel_.pfnUnlock2Cb)return E_INVALIDARG;
            record->busy=true;
        }
        D3DDDICB_UNLOCK2 b{};b.hAllocation=a.hAllocation;
        HRESULT hr=kernel_.pfnUnlock2Cb(runtime_.handle,&b);
        SrwExclusive held(lock_);record->busy=false;
        if(hr==S_OK)record->locked=false;return hr;
    }
    return E_NOTIMPL;
}
// Device teardown: the runtime has ended every other entry of this device, so the walk below and the
// paging queue's destruction meet no other thread. If a concurrent drain is still running or the
// quarantine still holds entries, close fails closed with E_PENDING instead of closing the paging queue
// under live work. The record hold is still taken where flags are read.
HRESULT RuntimeHeapImports::close_after_engine_retirement() noexcept {
    if(!active_.load() || !domain_.entered())return E_UNEXPECTED;
    // The engine has released every object and destroyed every queue by now, so the quarantine's delay has
    // nothing left to protect: it is drained in full. forced_releases() counts those whose device progress
    // still read unretired here.
    drain(true);
    HRESULT result=S_OK;
    Record* record=nullptr;
    {
        SrwExclusive held(lock_);
        if(draining_ || held_!=nullptr || held_count_!=0)return E_PENDING;
        record=records_;
    }
    while(record){
        Record* next=nullptr;bool retired=false;
        {SrwExclusive held(lock_);next=record->next;retired=record->retired;}
        if(!retired)result=E_PENDING;
        else {HRESULT hr=release(*record);if(hr==S_OK)erase(record);else result=hr;}
        record=next;
    }
    bool remaining=false;
    {
        SrwExclusive held(lock_);
        remaining=records_!=nullptr || draining_ || held_!=nullptr || held_count_!=0;
    }
    if(remaining)return result==S_OK?E_PENDING:result;
    // BD-052: the destroy unmaps the queue's fence page, which order_internal_submission reads. The flag is
    // cleared first, so no further submission enters, and the exclusive hold waits for the ones already
    // inside; on a failure the queue is still there and the flag goes back.
    paging_open_.store(false,std::memory_order_release);
    HRESULT hr;
    {const SrwExclusive life(paging_life_lock_);hr=paging_.close();}
    if(hr!=S_OK)paging_open_.store(true,std::memory_order_release);
    return hr;
}
unsigned RuntimeHeapImports::discard_metadata() noexcept {
    active_.store(false);unsigned count=paging_open_.exchange(false)?1u:0u;
    paging_.invalidate_runtime();runtime_={};callbacks_={};kernel_={};progress_={};
    Record* records=nullptr;
    {
        // A quarantined record still holds its GPU address and its runtime allocation, which this terminal
        // path never releases: it is counted with the others below.
        SrwExclusive held(lock_);
        std::memset(handle_buckets_,0,sizeof(handle_buckets_));
        std::memset(cookie_buckets_,0,sizeof(cookie_buckets_));
        authority_active_=0;
        if(held_tail_){held_tail_->next=records_;records_=held_;}
        held_=held_tail_=nullptr;held_count_=0;held_bytes_=0;
        records=records_;records_=nullptr;
    }
    while(records){auto record=records;records=record->next;
        if(record->allocation.handle() || record->imported.memory)++count;
        record->allocation.invalidate_runtime();delete record;}
    return count;
}
}
