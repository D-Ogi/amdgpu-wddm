// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DDI entries of one device on several threads at once, without a GPU. DeviceEngineScope binds each
// thread and excludes none of them; the hosted callbacks of those threads run through one bridge at the
// same time, with runtime callbacks in flight on all of them; the heap imports admit owner scopes and
// imports on several threads at once. Each "at once" is a meeting inside a fake callback or a scope that
// only succeeds when every thread is inside together, bounded by a deadline: a lock held across the
// scope or the callback turns it into a failure, not a hang. Built with AMDGPU_WDDM_D3D12_HOST_TEST,
// which gives a device an owner without the engine device (device-engine.h).
#include <type_traits>
#include "device-engine.h"
#include "adapter-caps.h"
#include "device-state.h"
#include "heap-import.h"
#include "ddi-entry.h"
#include "../../contract/bc250_hosted_va.h"
#include "engine-ddi/internal.h"
#include <bc250_host_bootstrap.h>
#include <d3dkmthk.h>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>
using namespace native12;
namespace {
constexpr unsigned kThreads=8,kRounds=200,kImportThreads=4,kImportRounds=50,kReleaseRounds=20000;
constexpr ULONGLONG kDeadlineMs=5000;
// A fake handle: a pointer type gets the address, an integer handle (a non-dispatchable Vulkan handle is
// uint64_t on x86) the value.
template<class T> T handle(uintptr_t n){if constexpr(std::is_pointer_v<T>) return reinterpret_cast<T>(n); else return static_cast<T>(n);}
std::atomic<unsigned> next_allocation{100},next_sync{1},next_context{1},next_memory{1};
std::atomic<unsigned> errors{},allocations{},deallocations{},paging_creates{},paging_destroys{},failures{};
std::atomic<UINT64> next_va{BC250_HOSTED_VA_MIN};
UINT64 paging_fence=0;                          // never UINT64_MAX: nothing is lost
UINT64 fences[4096]{};                          // the CPU values of the monitored fences
char mapped[4096];
bc250_host hosts[2]{};                          // the fake ICD's view of each instance, in creation order
std::atomic<unsigned> instances{},live_instances{};
// Callers wait, bounded, until `expected` of them are inside at the same time. Once met, it stays met;
// once a caller's deadline passes unmet, it stays missed and later callers pass at once, so a lock that
// excludes the callers costs one deadline, not one per call.
struct Meeting {
    std::atomic<unsigned> expected{},inside{};
    std::atomic<bool> met{},missed{};
    void arm(unsigned n) noexcept {inside=0;met=false;missed=false;expected=n;}
    void disarm() noexcept {expected=0;}
    void pass() noexcept {
        const unsigned n=expected.load();if(!n || missed.load())return;
        if(inside.fetch_add(1)+1>=n)met=true;
        const ULONGLONG until=GetTickCount64()+kDeadlineMs;
        while(!met.load() && !missed.load() && GetTickCount64()<until)SwitchToThread();
        if(!met.load())missed=true;
        inside.fetch_sub(1);
    }
};
Meeting scope_meeting,lock_meeting,allocate_meeting,submit_meeting;

// The runtime: thread-safe fakes, unique handles and addresses.
HRESULT APIENTRY allocate_cb(D3D12DDI_HRTDEVICE,D3D12DDICB_ALLOCATE_0022* a){
    allocate_meeting.pass();
    ++allocations;a->pAllocationInfo->hAllocation=next_allocation.fetch_add(1);return S_OK;
}
HRESULT APIENTRY deallocate_cb(D3D12DDI_HRTDEVICE,const D3D12DDICB_DEALLOCATE_0022* a){
    if(a->NumAllocations!=1 || !a->HandleList || !a->HandleList[0])++failures;
    ++deallocations;return S_OK;
}
VOID APIENTRY set_error(D3D12DDI_HRTDEVICE,HRESULT){++errors;}
HRESULT APIENTRY paging_create(HANDLE,D3DDDICB_CREATEPAGINGQUEUE* a){
    ++paging_creates;a->hPagingQueue=9;a->hSyncObject=10;a->FenceValueCPUVirtualAddress=&paging_fence;return S_OK;
}
HRESULT APIENTRY paging_destroy(HANDLE,const D3DDDI_DESTROYPAGINGQUEUE*){++paging_destroys;return S_OK;}
HRESULT APIENTRY map_va(HANDLE,D3DDDI_MAPGPUVIRTUALADDRESS* a){
    a->VirtualAddress=a->BaseAddress?a->BaseAddress:next_va.fetch_add(0x10000);a->PagingFenceValue=0;return S_OK;
}
HRESULT APIENTRY reserve_va(HANDLE,D3DDDI_RESERVEGPUVIRTUALADDRESS* a){
    a->VirtualAddress=next_va.fetch_add(0x10000);a->PagingFenceValue=0;return S_OK;
}
HRESULT APIENTRY free_va(HANDLE,const D3DDDICB_FREEGPUVIRTUALADDRESS*){return S_OK;}
HRESULT APIENTRY make_resident(HANDLE,D3DDDI_MAKERESIDENT* a){a->PagingFenceValue=0;return S_OK;}
HRESULT APIENTRY evict(HANDLE,D3DDDICB_EVICT* a){a->NumBytesToTrim=0;return S_OK;}
HRESULT APIENTRY lock2(HANDLE,D3DDDICB_LOCK2* a){lock_meeting.pass();a->pData=mapped;return S_OK;}
HRESULT APIENTRY unlock2(HANDLE,const D3DDDICB_UNLOCK2*){return S_OK;}
HRESULT APIENTRY create_sync(HANDLE,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2* a){
    const unsigned n=next_sync.fetch_add(1);if(n>=4096){++failures;return E_OUTOFMEMORY;}
    a->hSyncObject=1000+n;a->Info.MonitoredFence.FenceValueCPUVirtualAddress=&fences[n];return S_OK;
}
HRESULT APIENTRY destroy_sync(HANDLE,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT*){return S_OK;}
HRESULT APIENTRY create_context(HANDLE,D3DDDICB_CREATECONTEXTVIRTUAL* a){
    a->hContext=handle<HANDLE>(0x7000+next_context.fetch_add(1));return S_OK;
}
HRESULT APIENTRY destroy_context(HANDLE,const D3DDDICB_DESTROYCONTEXT*){return S_OK;}
HRESULT APIENTRY submit(HANDLE,const D3DDDICB_SUBMITCOMMAND* a){
    if(a->BroadcastContextCount!=1 || !a->BroadcastContext[0])++failures;
    submit_meeting.pass();return S_OK;
}
HRESULT APIENTRY wait_cpu(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU*){return S_OK;}

// The ICD: its instance takes the host descriptor and fills the queue functions, as hosted RADV does.
struct Chain {uint32_t sType;const void* pNext;};
int32_t bind_queue(void*,void*){return 0;}
int32_t unbind_queue(void*){return 0;}
VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo* info,const VkAllocationCallbacks*,VkInstance* out){
    const unsigned index=instances.load();
    if(!info || !out || index>=2)return VK_ERROR_INITIALIZATION_FAILED;
    bool host=false,binding=false;
    for(auto next=info->pNext;next;next=static_cast<const Chain*>(next)->pNext){
        const auto type=static_cast<const Chain*>(next)->sType;
        if(type==BC250_HOST_STYPE){hosts[index]=*static_cast<const bc250_host*>(next);host=true;}
        else if(type==BC250_HOST_QUEUE_BINDING_STYPE){
            auto funcs=static_cast<const bc250_host_queue_binding*>(next)->funcs;
            if(funcs){funcs->bind=bind_queue;funcs->unbind=unbind_queue;binding=true;}
        }
    }
    if(!host || !binding || !hosts[index].dispatch || hosts[index].version!=BC250_HOST_VERSION)
        return VK_ERROR_INITIALIZATION_FAILED;
    ++instances;++live_instances;*out=handle<VkInstance>(0x5000+index);return VK_SUCCESS;
}
void VKAPI_CALL destroy_instance(VkInstance,const VkAllocationCallbacks*){--live_instances;}
void VKAPI_CALL memory_properties(VkPhysicalDevice,VkPhysicalDeviceMemoryProperties* out){
    *out={};out->memoryTypeCount=2;
    out->memoryTypes[0].propertyFlags=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    out->memoryTypes[1].propertyFlags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
VkResult VKAPI_CALL buffer_create(VkDevice,const VkBufferCreateInfo*,const VkAllocationCallbacks*,VkBuffer* out){
    *out=handle<VkBuffer>(7);return VK_SUCCESS;
}
void VKAPI_CALL buffer_destroy(VkDevice,VkBuffer,const VkAllocationCallbacks*){}
void VKAPI_CALL buffer_requirements(VkDevice,VkBuffer,VkMemoryRequirements* out){*out={65536,65536,3};}
VkResult VKAPI_CALL memory_allocate(VkDevice,const VkMemoryAllocateInfo*,const VkAllocationCallbacks*,VkDeviceMemory* out){
    *out=handle<VkDeviceMemory>(0x100000+next_memory.fetch_add(1));return VK_SUCCESS;
}
void VKAPI_CALL memory_free(VkDevice,VkDeviceMemory,const VkAllocationCallbacks*){}
PFN_vkVoidFunction VKAPI_CALL gdpa(VkDevice,const char* name){
#define FN(n,f) if(!std::strcmp(name,n))return reinterpret_cast<PFN_vkVoidFunction>(f)
    FN("vkAllocateMemory",memory_allocate);FN("vkFreeMemory",memory_free);FN("vkCreateBuffer",buffer_create);
    FN("vkDestroyBuffer",buffer_destroy);FN("vkGetBufferMemoryRequirements",buffer_requirements);return nullptr;
}
PFN_vkVoidFunction VKAPI_CALL icd_gipa(VkInstance,const char* name){
    FN("vkCreateInstance",create_instance);FN("vkDestroyInstance",destroy_instance);
    FN("vkGetPhysicalDeviceMemoryProperties",memory_properties);FN("vkGetDeviceProcAddr",gdpa);return nullptr;
#undef FN
}
int32_t call(unsigned device,uint32_t op,void* argument){return hosts[device].dispatch(hosts[device].userdata,op,argument);}

// 1. Scopes: every thread inside its own scope of the device at the same time.
void scopes(Device& device,Device& other){
    scope_meeting.arm(kThreads);
    std::vector<std::thread> threads;
    for(unsigned t=0;t<kThreads;++t)threads.emplace_back([&]{
        if(device_engine_entered(device)){++failures;return;}
        DeviceEngineScope scope(device);
        if(!scope.entered()){++failures;return;}
        // Nested on the same device: admitted. Another device from inside this one: refused.
        {DeviceEngineScope nested(device);if(!nested.entered())++failures;}
        {DeviceEngineScope foreign(other);if(foreign.entered())++failures;}
        if(!device_engine_entered(device) || device_engine_entered(other))++failures;
        scope_meeting.pass();
    });
    for(auto& thread:threads)thread.join();
    scope_meeting.disarm();
    assert(!failures.load() && scope_meeting.met.load());
}
// One round of the callbacks hosted RADV makes during recording and resource work: an allocation
// mapped, resident, locked and released; a reservation with a zero view; a fence and an internal
// context with a publication and a submission; a status check.
bool round_trip(const bc250_host_paging& paging){
    unsigned private_data=1;D3DDDI_ALLOCATIONINFO2 info{};info.pPrivateDriverData=&private_data;
    info.PrivateDriverDataSize=sizeof(private_data);
    D3DKMT_CREATEALLOCATION create{};create.NumAllocations=1;create.pAllocationInfo2=&info;
    if(call(0,BC250_HOST_CreateAllocation2,&create)!=0 || !info.hAllocation)return false;
    D3DKMT_HANDLE allocation=info.hAllocation;
    D3DDDI_MAPGPUVIRTUALADDRESS map{};map.hPagingQueue=paging.queue;map.hAllocation=allocation;map.SizeInPages=1;
    map.Protection.Write=1;
    if(call(0,BC250_HOST_MapGpuVirtualAddress,&map)!=0 || !map.VirtualAddress)return false;
    D3DDDI_MAKERESIDENT resident{};resident.hPagingQueue=paging.queue;resident.NumAllocations=1;
    resident.AllocationList=&allocation;
    if(call(0,BC250_HOST_MakeResident,&resident)!=0)return false;
    D3DKMT_LOCK2 lock{};lock.hAllocation=allocation;
    if(call(0,BC250_HOST_Lock2,&lock)!=0 || lock.pData!=mapped)return false;
    D3DKMT_UNLOCK2 unlock{};unlock.hAllocation=allocation;
    if(call(0,BC250_HOST_Unlock2,&unlock)!=0)return false;
    D3DDDI_RESERVEGPUVIRTUALADDRESS reserve{};reserve.Size=65536;
    if(call(0,BC250_HOST_ReserveGpuVirtualAddress,&reserve)!=0 || !reserve.VirtualAddress)return false;
    D3DDDI_MAPGPUVIRTUALADDRESS view{};view.hPagingQueue=paging.queue;view.BaseAddress=reserve.VirtualAddress;
    view.SizeInPages=16;view.Protection.Zero=1;
    if(call(0,BC250_HOST_MapGpuVirtualAddress,&view)!=0)return false;
    D3DKMT_FREEGPUVIRTUALADDRESS range{};range.BaseAddress=reserve.VirtualAddress;range.Size=65536;
    if(call(0,BC250_HOST_FreeGpuVirtualAddress,&range)!=0)return false;
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 sync{};sync.Info.Type=D3DDDI_MONITORED_FENCE;
    if(call(0,BC250_HOST_CreateSynchronizationObject2,&sync)!=0 || !sync.hSyncObject)return false;
    D3DKMT_CREATECONTEXTVIRTUAL context{};bc250_host_queue_context wrapper{nullptr,&context};
    if(call(0,BC250_HOST_CREATE_QUEUE_CONTEXT,&wrapper)!=0 || !context.hContext)return false;
    bc250_host_progress progress{context.hContext,sync.hSyncObject,1,
        static_cast<const uint64_t*>(sync.Info.MonitoredFence.FenceValueCPUVirtualAddress)};
    if(call(0,BC250_HOST_PUBLISH_PROGRESS,&progress)!=0)return false;
    D3DKMT_SUBMITCOMMAND command{};command.BroadcastContextCount=1;command.BroadcastContext[0]=context.hContext;
    if(call(0,BC250_HOST_SubmitCommand,&command)!=0)return false;
    if(call(0,BC250_HOST_CHECK_STATUS,nullptr)!=0)return false;
    D3DKMT_DESTROYCONTEXT context_release{};context_release.hContext=context.hContext;wrapper.arguments=&context_release;
    if(call(0,BC250_HOST_DESTROY_QUEUE_CONTEXT,&wrapper)!=0)return false;
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT sync_release{};sync_release.hSyncObject=sync.hSyncObject;
    if(call(0,BC250_HOST_DestroySynchronizationObject,&sync_release)!=0)return false;
    D3DKMT_EVICT trim{};trim.NumAllocations=1;trim.AllocationList=&allocation;
    if(call(0,BC250_HOST_Evict,&trim)!=0)return false;
    D3DKMT_FREEGPUVIRTUALADDRESS va{};va.BaseAddress=map.VirtualAddress;va.Size=4096;
    if(call(0,BC250_HOST_FreeGpuVirtualAddress,&va)!=0)return false;
    D3DKMT_DESTROYALLOCATION2 release{};release.AllocationCount=1;release.phAllocationList=&allocation;
    return call(0,BC250_HOST_DestroyAllocation2,&release)==0;
}
// 2. Hosted callbacks: every thread inside the runtime's Lock2 at the same time, then rounds on all.
void callbacks(Device& device){
    bc250_host_paging paging{};
    {DeviceEngineScope scope(device);assert(scope.entered() && call(0,BC250_HOST_CREATE_PAGING,&paging)==0 && paging.queue==9);}
    lock_meeting.arm(kThreads);
    std::vector<std::thread> threads;
    for(unsigned t=0;t<kThreads;++t)threads.emplace_back([&]{
        DeviceEngineScope scope(device);
        if(!scope.entered()){++failures;return;}
        for(unsigned round=0;round<kRounds;++round)if(!round_trip(paging)){++failures;return;}
    });
    for(auto& thread:threads)thread.join();
    lock_meeting.disarm();
    assert(!failures.load() && lock_meeting.met.load());
    {DeviceEngineScope scope(device);assert(scope.entered() && call(0,BC250_HOST_DESTROY_PAGING,&paging)==0);}
}
// 3. Outside any scope of the device, a callback is refused; so is one from inside another device's scope.
void refusals(Device& other){
    std::thread outside([]{if(call(0,BC250_HOST_CHECK_STATUS,nullptr)>=0)++failures;});outside.join();
    std::thread foreign([&]{
        DeviceEngineScope scope(other);
        if(!scope.entered() || call(0,BC250_HOST_CHECK_STATUS,nullptr)>=0 || call(1,BC250_HOST_CHECK_STATUS,nullptr)!=0)++failures;
    });
    foreign.join();
    assert(!failures.load());
}
// 4. Heap imports: owner scopes open on every thread, all inside the runtime's allocate at the same
// time, each with its own reports; a second scope on the same thread is still refused.
void imports(Device& device){
    auto owner=engine_imports(device);assert(owner);
    allocate_meeting.arm(kImportThreads);
    std::vector<std::thread> threads;
    for(unsigned t=0;t<kImportThreads;++t)threads.emplace_back([&]{
        DeviceEngineScope scope(device);
        if(!scope.entered()){++failures;return;}
        D3D12DDIARG_CREATEHEAP_0001 heap{};heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;heap.CreationNodeMask=heap.VisibleNodeMask=1;
        heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
        D3D12DDIARG_CREATERESOURCE_0088 resource{};resource.ResourceType=D3D12DDI_RT_BUFFER;
        engine_ddi::MemoryRequest request{};request.size=sizeof(request);request.rt_owner={handle<void*>(2)};
        request.heap=&heap;request.resource=&resource;request.byte_size=4096;request.alignment=65536;
        request.flags=engine_ddi::kMemoryDedicated;
        for(unsigned round=0;round<kImportRounds;++round){
            OwnerScope span(owner,0);
            if(span.refused()){++failures;return;}
            {OwnerScope nested(owner,0);if(!nested.refused())++failures;}
            engine_ddi::ImportedMemory memory{};
            if(owner->allocate(&request,&memory)!=S_OK || owner->last_report().stage!=ImportStage::Done ||
               !memory.memory || memory.memory_type_index!=0){++failures;return;}
            if(!owner->owns_allocation(memory.allocation) || !owner->borrow_backing(memory.allocation)){++failures;return;}
            // Borrowed backing: the release waits for its return.
            if(owner->free(&memory)!=E_PENDING)++failures;
            owner->return_backing(memory.allocation);
            // The device's own release policy is in force here (ImportReleasePolicy::from_switches(), the
            // driver's defaults): a release either completes or is held by the quarantine, and either way
            // the import is gone from the owner at once. No progress source is bound in this host test, so
            // only the depth delays, and the device's close drains what is left.
            const HRESULT released=owner->free(&memory);
            const FreeStage stage=owner->last_free_report().stage;
            if(released!=S_OK || (stage!=FreeStage::Done && stage!=FreeStage::Quarantined) ||
               owner->owns_allocation(memory.allocation))++failures;
        }
    });
    for(auto& thread:threads)thread.join();
    allocate_meeting.disarm();
    // What the quarantine still holds is bounded by the policy's depth, whichever thread deposited it.
    assert(owner->held_count()<=owner->policy().quarantine_depth);
    assert(!failures.load() && allocate_meeting.met.load());
}
// 4b. Releases on every thread at the same time, many times. A release that reaches the quarantine while another
// thread ends its drain must be seen by one of the two: after each round no more than the depth stays held.
void release_race(Device& device){
    auto owner=engine_imports(device);assert(owner);
    const uint32_t depth=owner->policy().quarantine_depth;
    std::atomic<unsigned> arrived{},late{};
    const auto meet=[&](unsigned meeting){
        arrived.fetch_add(1);
        for(unsigned spins=0;arrived.load()<meeting*kImportThreads;++spins)
            if(spins>4000)SwitchToThread();else YieldProcessor();
    };
    std::vector<std::thread> threads;
    for(unsigned t=0;t<kImportThreads;++t)threads.emplace_back([&,t]{
        DeviceEngineScope scope(device);
        if(!scope.entered())++failures;
        D3D12DDIARG_CREATEHEAP_0001 heap{};heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;heap.CreationNodeMask=heap.VisibleNodeMask=1;
        heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
        D3D12DDIARG_CREATERESOURCE_0088 resource{};resource.ResourceType=D3D12DDI_RT_BUFFER;
        engine_ddi::MemoryRequest request{};request.size=sizeof(request);request.rt_owner={handle<void*>(2)};
        request.heap=&heap;request.resource=&resource;request.byte_size=4096;request.alignment=65536;
        request.flags=engine_ddi::kMemoryDedicated;
        for(unsigned round=0;round<kReleaseRounds;++round){
            OwnerScope span(owner,0);
            engine_ddi::ImportedMemory memory{};
            if(span.refused() || owner->allocate(&request,&memory)!=S_OK)++failures;
            meet(3*round+1);
            if(owner->free(&memory)!=S_OK)++failures;
            meet(3*round+2);
            if(!t && owner->held_count()>depth)++late;
            meet(3*round+3);
        }
    });
    for(auto& thread:threads)thread.join();
    if(late.load())std::fprintf(stderr,"release race: %u of %u rounds kept more than the depth\n",late.load(),kReleaseRounds);
    assert(!failures.load() && !late.load());
}
// 4c. Progress-gated drain races:
//   (a) Thread A checks progress_.retired(R1) -> false; before Thread A re-acquires lock_, GPU retires R1/R2
//       and Thread B frees R3 (deposit + drain sees draining_ == true and returns). Thread A must re-check
//       and drain R1 and R2 instead of stranding them behind the break exit.
//   (b) Same window, but Thread B calls retire_held() with no new deposit after R1 retires.
//   (c) Boundedness: when R1 remains unretired across Thread B's free(R3), Thread A re-checks once and exits
//       without spinning, and teardown still drains cleanly.
struct LocalImportHarness {
    Device device{};
    bc250::umd::RuntimeDomain domain{};
    std::atomic<unsigned> allocs{},deallocs{},paging_creates{},paging_destroys{};
    std::atomic<bool> fail_dealloc{};
    std::atomic<D3DKMT_HANDLE> hook_dealloc_handle{};
    HANDLE dealloc_entered{},dealloc_resume{};
    static HRESULT APIENTRY alloc_cb(D3D12DDI_HRTDEVICE rt,D3D12DDICB_ALLOCATE_0022* a){
        auto& h=*static_cast<LocalImportHarness*>(rt.handle);
        ++h.allocs;a->pAllocationInfo->hAllocation=next_allocation.fetch_add(1);return S_OK;
    }
    static HRESULT APIENTRY dealloc_cb(D3D12DDI_HRTDEVICE rt,const D3D12DDICB_DEALLOCATE_0022* a){
        auto& h=*static_cast<LocalImportHarness*>(rt.handle);
        if(a->NumAllocations!=1 || !a->HandleList || !a->HandleList[0])return E_INVALIDARG;
        if(h.hook_dealloc_handle.load(std::memory_order_acquire)==a->HandleList[0]){
            h.hook_dealloc_handle.store(0,std::memory_order_release);
            SetEvent(h.dealloc_entered);
            if(WaitForSingleObject(h.dealloc_resume,kDeadlineMs)!=WAIT_OBJECT_0)return E_FAIL;
        }
        if(h.fail_dealloc.load(std::memory_order_acquire))return E_FAIL;
        ++h.deallocs;return S_OK;
    }
    static HRESULT APIENTRY p_create(HANDLE rt,D3DDDICB_CREATEPAGINGQUEUE* a){
        auto& h=*static_cast<LocalImportHarness*>(rt);
        ++h.paging_creates;a->hPagingQueue=9;a->hSyncObject=10;a->FenceValueCPUVirtualAddress=&paging_fence;return S_OK;
    }
    static HRESULT APIENTRY p_destroy(HANDLE rt,const D3DDDI_DESTROYPAGINGQUEUE*){
        auto& h=*static_cast<LocalImportHarness*>(rt);
        ++h.paging_destroys;return S_OK;
    }
    LocalImportHarness(){
        device.runtime={this};
        device.callbacks.pfnAllocateCb=alloc_cb;
        device.callbacks.pfnDeallocateCb=dealloc_cb;
        device.callbacks.pfnSetErrorCb=set_error;
        auto& k=device.kernel_callbacks;
        k.pfnCreatePagingQueueCb=p_create;k.pfnDestroyPagingQueueCb=p_destroy;
        k.pfnMapGpuVirtualAddressCb=map_va;k.pfnReserveGpuVirtualAddressCb=reserve_va;
        k.pfnFreeGpuVirtualAddressCb=free_va;k.pfnMakeResidentCb=make_resident;k.pfnEvictCb=evict;
        k.pfnLock2Cb=lock2;k.pfnUnlock2Cb=unlock2;
        k.pfnWaitForSynchronizationObjectFromCpuCb=wait_cpu;
        dealloc_entered=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        dealloc_resume=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        assert(dealloc_entered && dealloc_resume);
    }
    ~LocalImportHarness(){
        if(dealloc_entered)CloseHandle(dealloc_entered);
        if(dealloc_resume)CloseHandle(dealloc_resume);
    }
};
struct TestProgress {
    std::atomic<uint64_t> next_mark{1},retired_value{0};
    std::atomic<unsigned> retired_calls{0};
    std::atomic<bool> arm_hook{false};
    HANDLE entered{},resume{};
    TestProgress(){
        entered=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        resume=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        assert(entered && resume);
    }
    ~TestProgress(){
        if(entered)CloseHandle(entered);
        if(resume)CloseHandle(resume);
    }
    void reset_hook(bool arm){
        ResetEvent(entered);ResetEvent(resume);
        arm_hook.store(arm,std::memory_order_release);
    }
    static void snapshot(void* owner,ProgressSnapshot* out) noexcept {
        auto& p=*static_cast<TestProgress*>(owner);
        *out={};out->count=1;out->complete=true;
        out->marks[0]={1,p.next_mark.fetch_add(1,std::memory_order_relaxed)};
    }
    static bool retired(void* owner,const ProgressSnapshot* snap) noexcept {
        auto& p=*static_cast<TestProgress*>(owner);
        p.retired_calls.fetch_add(1,std::memory_order_relaxed);
        const bool done=!snap || !snap->count ||
            snap->marks[0].value<=p.retired_value.load(std::memory_order_acquire);
        if(!done && p.arm_hook.exchange(false,std::memory_order_acq_rel)){
            SetEvent(p.entered);
            (void)WaitForSingleObject(p.resume,kDeadlineMs);
        }
        return done;
    }
    ProgressSource source() noexcept {return {this,snapshot,retired};}
};
engine_ddi::MemoryRequest make_buffer_request(D3D12DDIARG_CREATEHEAP_0001& heap,
                                              D3D12DDIARG_CREATERESOURCE_0088& resource) noexcept {
    heap={};heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;heap.CreationNodeMask=heap.VisibleNodeMask=1;
    heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    resource={};resource.ResourceType=D3D12DDI_RT_BUFFER;
    engine_ddi::MemoryRequest request{};request.size=sizeof(request);request.rt_owner={handle<void*>(2)};
    request.heap=&heap;request.resource=&resource;request.byte_size=4096;request.alignment=65536;
    request.flags=engine_ddi::kMemoryDedicated;
    return request;
}
void drain_progress_break_race(){
    D3D12DDIARG_CREATEHEAP_0001 heap{};D3D12DDIARG_CREATERESOURCE_0088 resource{};
    const auto request=make_buffer_request(heap,resource);
    ImportReleasePolicy policy{};
    policy.quarantine_depth=1;policy.quarantine_count_cap=64;policy.progress_gate=true;policy.residency_hold=true;
    // (a) Thread B calls free(R3) after GPU retires R1/R2 while Thread A is returning false from progress_.retired.
    {
        LocalImportHarness h;TestProgress prog;
        bc250::umd::RuntimeDomain::Scope domain_scope(h.domain);
        RuntimeHeapImports owner(h.device,h.domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),
                                 handle<VkInstance>(5),icd_gipa,&h,policy);
        assert(owner.initialize()==S_OK);
        owner.bind_progress(prog.source());
        engine_ddi::ImportedMemory r1{},r2{},r3{};
        assert(owner.allocate(&request,&r1)==S_OK && owner.allocate(&request,&r2)==S_OK &&
               owner.allocate(&request,&r3)==S_OK);
        assert(owner.free(&r1)==S_OK && owner.held_count()==1);
        prog.reset_hook(true);
        HRESULT hr_a=E_FAIL,hr_b=E_FAIL;
        std::thread thread_a([&]{
            bc250::umd::RuntimeDomain::Scope s(h.domain);
            hr_a=owner.free(&r2);
        });
        assert(WaitForSingleObject(prog.entered,kDeadlineMs)==WAIT_OBJECT_0);
        prog.retired_value.store(3,std::memory_order_release);
        std::thread thread_b([&]{
            bc250::umd::RuntimeDomain::Scope s(h.domain);
            hr_b=owner.free(&r3);
        });
        thread_b.join();
        SetEvent(prog.resume);
        thread_a.join();
        if(owner.held_count()!=1 || h.deallocs.load()!=2){
            std::fprintf(stderr,"drain_progress_break_race(a): held=%u (want 1), deallocs=%u (want 2)\n",
                         owner.held_count(),h.deallocs.load());
        }
        assert(hr_a==S_OK && hr_b==S_OK && owner.held_count()==1 && h.deallocs.load()==2);
        assert(owner.close_after_engine_retirement()==S_OK && !owner.held_count() &&
               h.deallocs.load()==3 && !owner.forced_releases() && owner.discard_metadata()==0);
    }
    // (b) Thread B calls retire_held() (no new deposit) after R1 retires while Thread A is in progress_.retired.
    {
        LocalImportHarness h;TestProgress prog;
        bc250::umd::RuntimeDomain::Scope domain_scope(h.domain);
        RuntimeHeapImports owner(h.device,h.domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),
                                 handle<VkInstance>(5),icd_gipa,&h,policy);
        assert(owner.initialize()==S_OK);
        owner.bind_progress(prog.source());
        engine_ddi::ImportedMemory r1{},r2{};
        assert(owner.allocate(&request,&r1)==S_OK && owner.allocate(&request,&r2)==S_OK);
        assert(owner.free(&r1)==S_OK && owner.free(&r2)==S_OK && owner.held_count()==2);
        prog.reset_hook(true);
        std::thread thread_a([&]{
            bc250::umd::RuntimeDomain::Scope s(h.domain);
            owner.retire_held();
        });
        assert(WaitForSingleObject(prog.entered,kDeadlineMs)==WAIT_OBJECT_0);
        prog.retired_value.store(1,std::memory_order_release);
        std::thread thread_b([&]{
            bc250::umd::RuntimeDomain::Scope s(h.domain);
            owner.retire_held();
        });
        thread_b.join();
        SetEvent(prog.resume);
        thread_a.join();
        if(owner.held_count()!=1 || h.deallocs.load()!=1){
            std::fprintf(stderr,"drain_progress_break_race(b): held=%u (want 1), deallocs=%u (want 1)\n",
                         owner.held_count(),h.deallocs.load());
        }
        assert(owner.held_count()==1 && h.deallocs.load()==1);
        prog.retired_value.store(2,std::memory_order_release);
        assert(owner.close_after_engine_retirement()==S_OK && !owner.held_count() &&
               h.deallocs.load()==2 && !owner.forced_releases() && owner.discard_metadata()==0);
    }
    // (c) Bounded re-check when GPU still has not retired R1 across Thread B's free(R3): no busy spin.
    {
        LocalImportHarness h;TestProgress prog;
        bc250::umd::RuntimeDomain::Scope domain_scope(h.domain);
        RuntimeHeapImports owner(h.device,h.domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),
                                 handle<VkInstance>(5),icd_gipa,&h,policy);
        assert(owner.initialize()==S_OK);
        owner.bind_progress(prog.source());
        engine_ddi::ImportedMemory r1{},r2{},r3{};
        assert(owner.allocate(&request,&r1)==S_OK && owner.allocate(&request,&r2)==S_OK &&
               owner.allocate(&request,&r3)==S_OK);
        assert(owner.free(&r1)==S_OK && owner.held_count()==1);
        prog.reset_hook(true);
        std::thread thread_a([&]{
            bc250::umd::RuntimeDomain::Scope s(h.domain);
            assert(owner.free(&r2)==S_OK);
        });
        assert(WaitForSingleObject(prog.entered,kDeadlineMs)==WAIT_OBJECT_0);
        std::thread thread_b([&]{
            bc250::umd::RuntimeDomain::Scope s(h.domain);
            assert(owner.free(&r3)==S_OK);
        });
        thread_b.join();
        SetEvent(prog.resume);
        thread_a.join();
        assert(owner.held_count()==3 && h.deallocs.load()==0 && prog.retired_calls.load()==2);
        prog.retired_value.store(3,std::memory_order_release);
        assert(owner.close_after_engine_retirement()==S_OK && !owner.held_count() &&
               h.deallocs.load()==3 && !owner.forced_releases() && owner.discard_metadata()==0);
    }
    std::puts("PASS drain progress break race: concurrent deposit and retire_held re-checked under lock without stranding or spinning");
}
// 4d. close_after_engine_retirement() fails closed (E_PENDING, paging queue kept open) when:
//   (a) another thread is paused inside progress_.retired (draining_ == true, held_ != nullptr);
//   (b) another thread is paused inside release_owned after popping the last entry (draining_ == true, held_ == nullptr);
//   (c) an entry is quarantined during the records_ walk (draining_ == false, held_ != nullptr, records_ == nullptr).
// After the in-flight work completes, a subsequent close_after_engine_retirement() drains cleanly and returns S_OK.
void close_during_drain_fails_closed(){
    D3D12DDIARG_CREATEHEAP_0001 heap{};D3D12DDIARG_CREATERESOURCE_0088 resource{};
    const auto request=make_buffer_request(heap,resource);
    // (a) Thread 1 paused inside progress_.retired: draining_ == true and held_ != nullptr.
    {
        LocalImportHarness h;TestProgress prog;
        ImportReleasePolicy policy{};
        policy.quarantine_depth=1;policy.quarantine_count_cap=64;policy.progress_gate=true;policy.residency_hold=true;
        bc250::umd::RuntimeDomain::Scope domain_scope(h.domain);
        RuntimeHeapImports owner(h.device,h.domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),
                                 handle<VkInstance>(5),icd_gipa,&h,policy);
        assert(owner.initialize()==S_OK);
        owner.bind_progress(prog.source());
        engine_ddi::ImportedMemory r1{},r2{};
        assert(owner.allocate(&request,&r1)==S_OK && owner.allocate(&request,&r2)==S_OK);
        assert(owner.free(&r1)==S_OK && owner.held_count()==1);
        prog.reset_hook(true);
        std::thread drainer([&]{
            bc250::umd::RuntimeDomain::Scope s(h.domain);
            assert(owner.free(&r2)==S_OK);
        });
        assert(WaitForSingleObject(prog.entered,kDeadlineMs)==WAIT_OBJECT_0);
        const unsigned destroys_before=h.paging_destroys.load();
        const HRESULT early_close=owner.close_after_engine_retirement();
        if(early_close!=E_PENDING || h.paging_destroys.load()!=destroys_before){
            std::fprintf(stderr,"close_during_drain(a): hr=0x%08lx (want E_PENDING), paging_destroys=%u (want %u)\n",
                         static_cast<unsigned long>(early_close),h.paging_destroys.load(),destroys_before);
        }
        SetEvent(prog.resume);
        drainer.join();
        assert(early_close==E_PENDING && h.paging_destroys.load()==destroys_before);
        assert(owner.held_count()==2);
        assert(owner.close_after_engine_retirement()==S_OK && !owner.held_count() &&
               h.paging_destroys.load()==destroys_before+1 && h.deallocs.load()==2 &&
               owner.forced_releases()==2 && owner.discard_metadata()==0);
    }
    // (b) Thread 1 paused inside release_owned (deallocate_cb) after popping the only entry: draining_ == true, held_ == nullptr.
    {
        LocalImportHarness h;TestProgress prog;
        prog.retired_value.store(10,std::memory_order_release);
        ImportReleasePolicy policy{};
        policy.quarantine_depth=0;policy.quarantine_count_cap=64;policy.progress_gate=true;policy.residency_hold=true;
        bc250::umd::RuntimeDomain::Scope domain_scope(h.domain);
        RuntimeHeapImports owner(h.device,h.domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),
                                 handle<VkInstance>(5),icd_gipa,&h,policy);
        assert(owner.initialize()==S_OK);
        owner.bind_progress(prog.source());
        engine_ddi::ImportedMemory r1{};
        assert(owner.allocate(&request,&r1)==S_OK);
        h.hook_dealloc_handle.store(r1.allocation,std::memory_order_release);
        std::thread drainer([&]{
            bc250::umd::RuntimeDomain::Scope s(h.domain);
            assert(owner.free(&r1)==S_OK);
        });
        assert(WaitForSingleObject(h.dealloc_entered,kDeadlineMs)==WAIT_OBJECT_0);
        assert(owner.held_count()==0);
        const unsigned destroys_before=h.paging_destroys.load();
        const HRESULT early_close=owner.close_after_engine_retirement();
        if(early_close!=E_PENDING || h.paging_destroys.load()!=destroys_before){
            std::fprintf(stderr,"close_during_drain(b): hr=0x%08lx (want E_PENDING), paging_destroys=%u (want %u)\n",
                         static_cast<unsigned long>(early_close),h.paging_destroys.load(),destroys_before);
        }
        SetEvent(h.dealloc_resume);
        drainer.join();
        assert(early_close==E_PENDING && h.paging_destroys.load()==destroys_before);
        assert(owner.close_after_engine_retirement()==S_OK && !owner.held_count() &&
               h.paging_destroys.load()==destroys_before+1 && h.deallocs.load()==1 &&
               owner.discard_metadata()==0);
    }
    // (c) Entry deposited into held_ during close_after_engine_retirement()'s records_ walk:
    //     when the walk ends, records_ == nullptr and draining_ == false, only held_ != nullptr.
    {
        LocalImportHarness h;
        ImportReleasePolicy policy{};
        policy.quarantine_depth=1;policy.quarantine_count_cap=64;policy.progress_gate=false;policy.residency_hold=true;
        bc250::umd::RuntimeDomain::Scope domain_scope(h.domain);
        RuntimeHeapImports owner(h.device,h.domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),
                                 handle<VkInstance>(5),icd_gipa,&h,policy);
        assert(owner.initialize()==S_OK);
        engine_ddi::ImportedMemory r_ret{},r_new{};
        assert(owner.allocate(&request,&r_ret)==S_OK);
        h.fail_dealloc.store(true,std::memory_order_release);
        assert(owner.free(&r_ret,false)==E_FAIL);
        h.fail_dealloc.store(false,std::memory_order_release);
        assert(owner.held_count()==0 && owner.owns_allocation(r_ret.allocation));
        h.hook_dealloc_handle.store(r_ret.allocation,std::memory_order_release);
        const unsigned destroys_before=h.paging_destroys.load();
        std::thread injector([&]{
            bc250::umd::RuntimeDomain::Scope s(h.domain);
            assert(WaitForSingleObject(h.dealloc_entered,kDeadlineMs)==WAIT_OBJECT_0);
            assert(owner.allocate(&request,&r_new)==S_OK && owner.free(&r_new)==S_OK);
            assert(owner.held_count()==1);
            SetEvent(h.dealloc_resume);
        });
        const HRESULT early_close=owner.close_after_engine_retirement();
        injector.join();
        if(early_close!=E_PENDING || h.paging_destroys.load()!=destroys_before){
            std::fprintf(stderr,"close_during_drain(c): hr=0x%08lx (want E_PENDING), paging_destroys=%u (want %u)\n",
                         static_cast<unsigned long>(early_close),h.paging_destroys.load(),destroys_before);
        }
        assert(early_close==E_PENDING && h.paging_destroys.load()==destroys_before);
        assert(owner.held_count()==1 && !owner.owns_allocation(r_ret.allocation));
        assert(owner.close_after_engine_retirement()==S_OK && !owner.held_count() &&
               h.paging_destroys.load()==destroys_before+1 && h.deallocs.load()==2 &&
               owner.discard_metadata()==0);
    }
    std::puts("PASS close during drain fails closed: E_PENDING while draining or quarantined, paging kept open until drained");
}
// 5. One internal context named by two threads at once, which RADV's queue lock never lets happen
// (lend() in hosted-dispatch.cpp): both submissions are made, not refused, and the context closes after.
void shared_context(Device& device){
    D3DKMT_CREATECONTEXTVIRTUAL context{};bc250_host_queue_context wrapper{nullptr,&context};
    {DeviceEngineScope scope(device);
     assert(scope.entered() && call(0,BC250_HOST_CREATE_QUEUE_CONTEXT,&wrapper)==0 && context.hContext);}
    submit_meeting.arm(2);
    std::vector<std::thread> threads;
    for(unsigned t=0;t<2;++t)threads.emplace_back([&]{
        DeviceEngineScope scope(device);
        D3DKMT_SUBMITCOMMAND command{};command.BroadcastContextCount=1;command.BroadcastContext[0]=context.hContext;
        if(!scope.entered() || call(0,BC250_HOST_SubmitCommand,&command)!=0)++failures;
    });
    for(auto& thread:threads)thread.join();
    submit_meeting.disarm();
    assert(!failures.load() && submit_meeting.met.load());
    D3DKMT_DESTROYCONTEXT release{};release.hContext=context.hContext;wrapper.arguments=&release;
    {DeviceEngineScope scope(device);assert(scope.entered() && call(0,BC250_HOST_DESTROY_QUEUE_CONTEXT,&wrapper)==0);}
}
// 6. The recording binding (lever L2): published only when asked, also in the failures-only trace mode 2, never in
// the full trace mode 1. A RecordingScope
// grants what DeviceEngineScope grants (callbacks accepted, device_engine_entered) on every thread at once, and
// takes it back; inside it, admit() refuses (a nested entry goes the full way), the full scope admits the same
// device and refuses another; inside another device's scope admit() refuses; cleared, the device has no binding.
constexpr unsigned kRecordingRounds=50;
void recording(Device& device,Device& other){
    assert(!device.recording && !other.recording);
    device.trace_mode=1;
    assert(!host_test_bind_recording(device,true) && !device.recording);
    device.trace_mode=2;
    assert(host_test_bind_recording(device,true) && device.recording);
    assert(!host_test_bind_recording(device,false) && !device.recording);
    device.trace_mode=0;
    assert(host_test_bind_recording(device,true) && device.recording && RecordingScope::admit(device.recording));
    bc250_host_paging paging{};
    {RecordingScope scope(*RecordingScope::admit(device.recording));
     assert(scope.entered() && call(0,BC250_HOST_CREATE_PAGING,&paging)==0 && paging.queue==9);}
    assert(!device_engine_entered(device));
    scope_meeting.arm(kThreads);
    std::vector<std::thread> threads;
    for(unsigned t=0;t<kThreads;++t)threads.emplace_back([&]{
        if(device_engine_entered(device)){++failures;return;}
        const RecordingBinding* binding=RecordingScope::admit(device.recording);
        if(!binding){++failures;return;}
        RecordingScope scope(*binding);
        if(!scope.entered() || !device_engine_entered(device) || device_engine_entered(other)){++failures;return;}
        if(RecordingScope::admit(device.recording))++failures;
        {DeviceEngineScope nested(device);if(!nested.entered())++failures;}
        {DeviceEngineScope foreign(other);if(foreign.entered())++failures;}
        if(!device_engine_entered(device))++failures;
        for(unsigned round=0;round<kRecordingRounds;++round)if(!round_trip(paging)){++failures;return;}
        scope_meeting.pass();
    });
    for(auto& thread:threads)thread.join();
    scope_meeting.disarm();
    assert(!failures.load() && scope_meeting.met.load() && !device_engine_entered(device));
    std::thread foreign([&]{
        DeviceEngineScope scope(other);
        if(!scope.entered() || RecordingScope::admit(device.recording))++failures;
    });
    foreign.join();
    std::thread after([]{if(call(0,BC250_HOST_CHECK_STATUS,nullptr)>=0)++failures;});
    after.join();
    {RecordingScope scope(*RecordingScope::admit(device.recording));
     assert(scope.entered() && call(0,BC250_HOST_DESTROY_PAGING,&paging)==0);}
    assert(!failures.load() && !host_test_bind_recording(device,false) && !device.recording);
}

// BD-180: drive both production callback boundaries, not just the mapping helper. Invalid internal errors
// remain failures, device-loss codes keep their meaning, and a callback still requires this device's scope.
struct ErrorCapture {
    Device* device{};
    unsigned device_calls{},list_calls{};
    HRESULT result{S_OK};
    bool lost_at_callback{};
};
void APIENTRY capture_device_error(D3D12DDI_HRTDEVICE rt,HRESULT hr){
    auto& c=*static_cast<ErrorCapture*>(rt.handle);
    ++c.device_calls;c.result=hr;c.lost_at_callback=c.device->lost.load();
}
void APIENTRY capture_list_error(D3D12DDI_HRTCOMMANDLIST rt,HRESULT hr){
    auto& c=*static_cast<ErrorCapture*>(rt.handle);
    ++c.list_calls;c.result=hr;c.lost_at_callback=c.device->lost.load();
}
void reported_errors(Device& device,Device& other){
    const auto saved_runtime=device.runtime;
    const auto saved_device=device.callbacks.pfnSetErrorCb;
    const auto saved_list=device.callbacks.pfnSetCommandListErrorCb;
    ErrorCapture capture{&device};
    device.runtime={&capture};
    device.callbacks.pfnSetErrorCb=capture_device_error;
    device.callbacks.pfnSetCommandListErrorCb=capture_list_error;
    const D3D12DDI_HRTCOMMANDLIST list{&capture};
    struct Case {HRESULT raw,admitted;bool removed;};
    const Case cases[]={
        {E_FAIL,E_OUTOFMEMORY,false},
        {E_INVALIDARG,E_OUTOFMEMORY,false},
        {E_UNEXPECTED,E_OUTOFMEMORY,false},
        {E_NOTIMPL,E_OUTOFMEMORY,false},
        {E_NOINTERFACE,E_OUTOFMEMORY,false},
        {HRESULT_FROM_WIN32(ERROR_TIMEOUT),E_OUTOFMEMORY,false},
        {kOwnerExpired,E_OUTOFMEMORY,false},
        {E_OUTOFMEMORY,E_OUTOFMEMORY,false},
        {DXGI_ERROR_DEVICE_REMOVED,D3DDDIERR_DEVICEREMOVED,true},
        {DXGI_ERROR_DEVICE_RESET,D3DDDIERR_DEVICEREMOVED,true},
        {DXGI_ERROR_DEVICE_HUNG,D3DDDIERR_DEVICEREMOVED,true},
        {D3DDDIERR_DEVICEREMOVED,D3DDDIERR_DEVICEREMOVED,true}
    };
    for(const auto& c:cases){
        device.lost=false;capture={&device};
        {
            DeviceEngineScope scope(device);assert(scope.entered());
            host_test_report_list_error(device,list,c.raw);
            assert(capture.list_calls==1 && !capture.device_calls && capture.result==c.admitted &&
                   FAILED(capture.result));
            report_device_error(device,c.raw);
            assert(capture.device_calls==1 && capture.list_calls==1 && capture.result==c.admitted &&
                   capture.lost_at_callback==c.removed && device.lost.load()==c.removed);
            // A later error is still reported after loss; it cannot clear the sticky loss.
            report_device_error(device,E_FAIL);
            assert(capture.device_calls==2 && capture.result==E_OUTOFMEMORY &&
                   device.lost.load()==c.removed);
        }
    }
    // With no list callback the production hook uses the device channel exactly once.
    device.lost=false;capture={&device};device.callbacks.pfnSetCommandListErrorCb=nullptr;
    {
        DeviceEngineScope scope(device);assert(scope.entered());
        host_test_report_list_error(device,list,E_FAIL);
    }
    assert(capture.device_calls==1 && !capture.list_calls && capture.result==E_OUTOFMEMORY && !device.lost);
    capture={&device};device.callbacks.pfnSetCommandListErrorCb=capture_list_error;
    report_device_error(device,E_FAIL);
    host_test_report_list_error(device,list,E_FAIL);
    {
        DeviceEngineScope scope(other);assert(scope.entered());
        report_device_error(device,E_FAIL);
        host_test_report_list_error(device,list,E_FAIL);
    }
    assert(!capture.device_calls && !capture.list_calls && !device.lost);
    device.callbacks.pfnSetErrorCb=nullptr;
    {
        DeviceEngineScope scope(device);assert(scope.entered());
        report_device_error(device,DXGI_ERROR_DEVICE_HUNG);
    }
    assert(!capture.device_calls && device.lost);
    // Fast-Path 1D: Device::remove() clears engine_ddi::DeviceContext::direct centrally via the callback installed
    // by DeviceEngine::bind_recording(), before reporting D3DDDIERR_DEVICEREMOVED to pfnSetErrorCb.
    {
        device.lost=false;
        assert(host_test_bind_recording(device,true) && device.on_remove);
        engine_ddi::DeviceContext direct_ctx;
        engine_ddi::set_direct_entry(&direct_ctx,true);
        assert(direct_ctx.direct.load(std::memory_order_acquire));
        struct RemoveCapture {
            Device* device{};
            engine_ddi::DeviceContext* ctx{};
            unsigned calls{};
            HRESULT hr{S_OK};
            bool direct_at_cb{true};
            static void APIENTRY cb(D3D12DDI_HRTDEVICE rt,HRESULT hr) noexcept {
                auto& r=*static_cast<RemoveCapture*>(rt.handle);
                ++r.calls;r.hr=hr;r.direct_at_cb=r.ctx->direct.load(std::memory_order_acquire);
            }
        } rc{&device,&direct_ctx};
        device.on_remove_context=&direct_ctx;
        device.runtime={&rc};
        device.callbacks.pfnSetErrorCb=&RemoveCapture::cb;
        device.remove();
        assert(device.lost.load() && !direct_ctx.direct.load(std::memory_order_acquire) &&
               rc.calls==1 && rc.hr==D3DDDIERR_DEVICEREMOVED && !rc.direct_at_cb);
        assert(!host_test_bind_recording(device,false) && !device.on_remove && !device.on_remove_context);
    }
    device.lost=false;device.runtime=saved_runtime;
    device.callbacks.pfnSetErrorCb=saved_device;device.callbacks.pfnSetCommandListErrorCb=saved_list;
    std::puts("PASS error boundaries: production list/device callbacks admit failure codes, preserve device loss, "
              "route a missing list callback once, clear direct entry on Device::remove, and refuse absent/foreign authority");
}
// BD-223 R1: the production shell installs the real engine hook and asks the adapter callback, not the cached
// OpenAdapter trailer. An absent, invalid or failed answer must not leak the previous positive answer.
bc250_scanout_caps overlay_caps{BC250_SCANOUT_CAPS_MAGIC,BC250_SCANOUT_CAPS_VERSION,
    BC250_SCANOUT_CAPS_BYTES,BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_PLANE_FORMATS|BC250_SCANOUT_CAPS_MPO,
    1920,1200};
unsigned overlay_queries{};
bool overlay_missing{},overlay_failed{};
HRESULT APIENTRY overlay_query(HANDLE adapter,const D3DDDICB_QUERYADAPTERINFO* request){
    assert(adapter==handle<HANDLE>(0x1234));
    assert(request && request->PrivateDriverDataSize>=BC250_SCANOUT_CAPS_TOTAL);
    ++overlay_queries;
    if(!overlay_missing)std::memcpy(static_cast<unsigned char*>(request->pPrivateDriverData)+BC250_SCANOUT_CAPS_OFFSET,
                                  &overlay_caps,sizeof(overlay_caps));
    return overlay_failed?E_FAIL:S_OK;
}
void overlay_formats(){
    engine_ddi::DeviceContext context;
    assert(!context.overlay_format && host_test_configure_overlay_formats(nullptr)==E_INVALIDARG);
    assert(host_test_configure_overlay_formats(&context)==S_OK && context.overlay_format);
    Device device{};Adapter adapter{};
    context.hooks.shell=&device;
    const auto ask=[&](DXGI_FORMAT format){return context.overlay_format(context.hooks.shell,format);};
    assert(!context.overlay_format(nullptr,DXGI_FORMAT_B8G8R8A8_UNORM));
    assert(!ask(DXGI_FORMAT_B8G8R8A8_UNORM));
    device.adapter=&adapter;
    // A positive stale copy cannot replace the current runtime query.
    adapter.contract.scanout=overlay_caps;
    assert(!ask(DXGI_FORMAT_B8G8R8A8_UNORM));
    adapter.runtime={handle<HANDLE>(0x1234)};
    assert(!ask(DXGI_FORMAT_B8G8R8A8_UNORM));
    adapter.callbacks.pfnQueryAdapterInfoCb=overlay_query;
    const auto good=overlay_caps;
    assert(ask(DXGI_FORMAT_B8G8R8A8_UNORM) && ask(DXGI_FORMAT_R8G8B8A8_UNORM));
    assert(!ask(DXGI_FORMAT_R10G10B10A2_UNORM) && !ask(DXGI_FORMAT_NV12) && !ask(DXGI_FORMAT_UNKNOWN));
    overlay_missing=true;assert(!ask(DXGI_FORMAT_B8G8R8A8_UNORM));overlay_missing=false;
    overlay_failed=true;assert(!ask(DXGI_FORMAT_B8G8R8A8_UNORM));overlay_failed=false;
    for(unsigned field=0;field<5;++field){
        overlay_caps=good;
        switch(field){
        case 0:overlay_caps.magic=0;break;
        case 1:++overlay_caps.version;break;
        case 2:--overlay_caps.size;break;
        case 3:overlay_caps.post_width=0;break;
        case 4:overlay_caps.post_height=0;break;
        }
        assert(!ask(DXGI_FORMAT_B8G8R8A8_UNORM));
    }
    overlay_caps=good;overlay_caps.flags&=~BC250_SCANOUT_CAPS_MPO; // release KMD
    assert(!ask(DXGI_FORMAT_B8G8R8A8_UNORM));
    overlay_caps=good;overlay_caps.flags&=~BC250_SCANOUT_CAPS_DIRECT_FLIP;
    assert(!ask(DXGI_FORMAT_B8G8R8A8_UNORM));
    overlay_caps=good;assert(ask(DXGI_FORMAT_B8G8R8A8_UNORM));
    assert(overlay_queries==15);
    std::puts("PASS overlay formats: production hook installed, current adapter queried, invalid/absent/failed "
              "trailers and release without MPO refused, BGRA/RGBA only");
}

// Regression for env_lock() / adapter.caps_lock ordering: create_device_engine() on a fresh adapter triggers
// ensure_caps() -> load_caps() (which scopes BC250_LINEAR_ALGEBRA_EMU under adapter.caps_lock -> env_lock())
// and only AFTER adapter.caps_lock is released enters ScopedEnvPair around owner->open(). Holding env_lock()
// across create_device_engine() would self-deadlock on the same thread and invert lock order against GetCaps.
std::atomic<unsigned> env_caps_calls{},env_open_calls{},env_check_failures{};
const char* env_expected_emu="1";
Adapter* env_check_adapter{};
HRESULT APIENTRY env_fake_get_vulkan_handles(void*,VkInstance*,VkPhysicalDevice*,VkDevice*,UINT32*){return E_NOTIMPL;}
HRESULT APIENTRY env_fake_create_device(const BC250_VKD3D_DEVICE_CREATE_INFO*,REFIID,void**){
    ++env_open_calls;
    char aniso[32]{},emu[32]{};
    const DWORD na=GetEnvironmentVariableA("VKD3D_SAMPLER_ANISOTROPY",aniso,sizeof(aniso));
    const DWORD ne=GetEnvironmentVariableA("BC250_LINEAR_ALGEBRA_EMU",emu,sizeof(emu));
    if(!na || std::strcmp(aniso,"16")!=0)++env_check_failures;
    if(!ne || std::strcmp(emu,env_expected_emu)!=0)++env_check_failures;
    if(env_check_adapter){
        if(!TryAcquireSRWLockExclusive(&env_check_adapter->caps_lock))++env_check_failures;
        else ReleaseSRWLockExclusive(&env_check_adapter->caps_lock);
    }
    return E_ABORT;
}
HRESULT env_fake_caps_loader(Adapter&,AdapterEngineAccess* access){
    ++env_caps_calls;
    char emu[32]{};
    const DWORD ne=GetEnvironmentVariableA("BC250_LINEAR_ALGEBRA_EMU",emu,sizeof(emu));
    if(!ne || std::strcmp(emu,env_expected_emu)!=0)++env_check_failures;
    access->driver_entry=icd_gipa;
    access->functions.AbiVersion=(1u<<16)|12u;
    access->functions.CreateDevice=env_fake_create_device;
    access->functions.GetVulkanHandles=env_fake_get_vulkan_handles;
    return S_OK;
}
void create_device_engine_env_lock_order(){
    assert(SetEnvironmentVariableA("AMDGPU_WDDM_ANISOTROPY","16"));
    assert(SetEnvironmentVariableA("AMDGPU_WDDM_LINEAR_ALGEBRA_EMULATION","1"));
    assert(SetEnvironmentVariableA("BC250_LINEAR_ALGEBRA_EMU",nullptr));
    assert(SetEnvironmentVariableA("VKD3D_SAMPLER_ANISOTROPY",nullptr));
    host_test_set_caps_loader(env_fake_caps_loader);

    // 1. Fresh adapter: CreateDevice triggers first ensure_caps() with both Anisotropy=16 and LinearAlgebraEmulation=1.
    {
        Adapter a{};a.contract.luid=UINT64_C(0x0000000100000099);
        Device d{};d.adapter=&a;d.runtime={handle<void*>(1)};
        env_caps_calls=0;env_open_calls=0;env_check_failures=0;
        env_expected_emu="1";env_check_adapter=&a;
        assert(create_device_engine(d)==E_ABORT);
        assert(!d.engine && env_caps_calls.load()==1 && env_open_calls.load()==1 && env_check_failures.load()==0);
        char buf[32]{};
        assert(!GetEnvironmentVariableA("VKD3D_SAMPLER_ANISOTROPY",buf,sizeof(buf)) && GetLastError()==ERROR_ENVVAR_NOT_FOUND);
        assert(!GetEnvironmentVariableA("BC250_LINEAR_ALGEBRA_EMU",buf,sizeof(buf)) && GetLastError()==ERROR_ENVVAR_NOT_FOUND);
        close_adapter_caps(a);
    }
    // 2. Explicit BC250_LINEAR_ALGEBRA_EMU=0 in environment wins over LinearAlgebraEmulation=1 at both hooks.
    {
        assert(SetEnvironmentVariableA("BC250_LINEAR_ALGEBRA_EMU","0"));
        Adapter a{};a.contract.luid=UINT64_C(0x000000010000009A);
        Device d{};d.adapter=&a;d.runtime={handle<void*>(1)};
        env_caps_calls=0;env_open_calls=0;env_check_failures=0;
        env_expected_emu="0";env_check_adapter=&a;
        assert(create_device_engine(d)==E_ABORT);
        assert(!d.engine && env_caps_calls.load()==1 && env_open_calls.load()==1 && env_check_failures.load()==0);
        char buf[32]{};
        assert(GetEnvironmentVariableA("BC250_LINEAR_ALGEBRA_EMU",buf,sizeof(buf)) && std::strcmp(buf,"0")==0);
        assert(!GetEnvironmentVariableA("VKD3D_SAMPLER_ANISOTROPY",buf,sizeof(buf)) && GetLastError()==ERROR_ENVVAR_NOT_FOUND);
        close_adapter_caps(a);
        assert(SetEnvironmentVariableA("BC250_LINEAR_ALGEBRA_EMU",nullptr));
    }
    // 3. Concurrent create_device_engine + get_adapter_engine on fresh & shared adapters: no AB-BA deadlock.
    {
        env_expected_emu="1";env_check_adapter=nullptr;env_check_failures=0;
        for(unsigned r=0;r<16;++r){
            Adapter shared{};shared.contract.luid=UINT64_C(0x0000000200000000)+r;
            std::thread t0([&]{
                Device d{};d.adapter=&shared;d.runtime={handle<void*>(1)};
                const HRESULT hr=create_device_engine(d);
                if(hr!=E_ABORT || d.engine)++env_check_failures;
            });
            std::thread t1([&]{
                AdapterEngineAccess access{};
                if(get_adapter_engine(shared,&access)!=S_OK || !access.functions.CreateDevice)++env_check_failures;
            });
            std::thread t2([&]{
                Adapter local{};local.contract.luid=UINT64_C(0x0000000300000000)+r;
                Device d{};d.adapter=&local;d.runtime={handle<void*>(1)};
                const HRESULT hr=create_device_engine(d);
                if(hr!=E_ABORT || d.engine)++env_check_failures;
                close_adapter_caps(local);
            });
            t0.join();t1.join();t2.join();
            close_adapter_caps(shared);
        }
        assert(env_check_failures.load()==0);
    }

    host_test_set_caps_loader(nullptr);
    assert(SetEnvironmentVariableA("AMDGPU_WDDM_ANISOTROPY",nullptr));
    assert(SetEnvironmentVariableA("AMDGPU_WDDM_LINEAR_ALGEBRA_EMULATION",nullptr));
    std::puts("PASS create_device_engine env/caps lock order: fresh adapter CreateDevice->ensure_caps->open "
              "with Anisotropy=16 + LinearAlgebraEmulation=1, explicit env=0 precedence, and 4x16 concurrent stress");
}
// BD-179: the engine gives its dispatch the LUID of the adapter, so a device whose adapter leaves the system is lost.
UINT64 listed_adapter=0;unsigned adapter_lists=0;
NTSTATUS APIENTRY list_adapters(const D3DKMT_ENUMADAPTERS2* in){
    auto* out=const_cast<D3DKMT_ENUMADAPTERS2*>(in);++adapter_lists;
    out->pAdapters[0]={};std::memcpy(&out->pAdapters[0].AdapterLuid,&listed_adapter,sizeof(listed_adapter));
    out->NumAdapters=1;return 0;
}
NTSTATUS APIENTRY close_listed(const D3DKMT_CLOSEADAPTER*){return 0;}
void adapter_left(Device& device,unsigned index){
    static const bc250::umd::AdapterPresenceKmt kmt{list_adapters,close_listed};
    const unsigned reported=errors.load();
    DeviceEngineScope scope(device);assert(scope.entered());
    listed_adapter=device.adapter->contract.luid;host_test_adapter_list(device,&kmt);
    assert(call(index,BC250_HOST_CHECK_STATUS,nullptr)==0 && adapter_lists==1 && errors.load()==reported);
    ++listed_adapter;host_test_adapter_list(device,&kmt);
    assert(call(index,BC250_HOST_CHECK_STATUS,nullptr)==static_cast<int32_t>(0xc00002b6u) && adapter_lists==2);
    assert(errors.load()==reported+1);
}
}
int main(){
    create_device_engine_env_lock_order();
    overlay_formats();
    Adapter adapter{};adapter.contract.luid=UINT64_C(0x0000000100000042);
    Device device{},other{};
    for(Device* d:{&device,&other}){
        d->adapter=&adapter;d->runtime={handle<void*>(1)};
        d->callbacks.pfnAllocateCb=allocate_cb;d->callbacks.pfnDeallocateCb=deallocate_cb;d->callbacks.pfnSetErrorCb=set_error;
        auto& k=d->kernel_callbacks;
        k.pfnCreatePagingQueueCb=paging_create;k.pfnDestroyPagingQueueCb=paging_destroy;k.pfnMapGpuVirtualAddressCb=map_va;
        k.pfnReserveGpuVirtualAddressCb=reserve_va;k.pfnFreeGpuVirtualAddressCb=free_va;k.pfnMakeResidentCb=make_resident;
        k.pfnEvictCb=evict;k.pfnLock2Cb=lock2;k.pfnUnlock2Cb=unlock2;
        k.pfnCreateSynchronizationObject2Cb=create_sync;k.pfnDestroySynchronizationObjectCb=destroy_sync;
        k.pfnCreateContextVirtualCb=create_context;k.pfnDestroyContextCb=destroy_context;k.pfnSubmitCommandCb=submit;
        k.pfnWaitForSynchronizationObjectFromCpuCb=wait_cpu;
    }
    assert(host_test_open_device_engine(device,icd_gipa,handle<VkPhysicalDevice>(3),handle<VkDevice>(4))==S_OK);
    assert(host_test_open_device_engine(other,icd_gipa,handle<VkPhysicalDevice>(3),handle<VkDevice>(4))==S_OK);
    assert(instances.load()==2 && live_instances.load()==2 && hosts[0].userdata!=hosts[1].userdata);
    scopes(device,other);
    callbacks(device);
    refusals(other);
    imports(device);
    release_race(device);
    drain_progress_break_race();
    close_during_drain_fails_closed();
    shared_context(device);
    recording(device,other);
    assert(!errors.load() && !device.lost.load() && !other.lost.load());
    reported_errors(device,other);
    adapter_left(other,1);
    // Everything created was released: the owners close without an unresolved object.
    assert(host_test_close_device_engine(other) && host_test_close_device_engine(device));
    assert(!live_instances.load() && !device.engine && !other.engine && !device.recording);
    assert(allocations.load()==kThreads*kRounds+kImportThreads*(kImportRounds+kReleaseRounds)+kThreads*kRecordingRounds &&
           deallocations.load()==allocations.load());
    assert(paging_creates.load()==3 && paging_destroys.load()==3);
    std::printf("PASS entry concurrency: %u threads in scopes of one device at once, %u hosted callback rounds "
        "with all threads inside one runtime callback together, outside and foreign scopes refused, %u heap "
        "imports under owner scopes on %u threads at once, one internal context submitted on by two threads at "
        "once and closed, %u callback rounds under recording scopes on %u threads at once (L2 binding: "
        "refused in the full trace, kept in failures-only mode 2, nested and foreign refused, cleared at close)\n",
        kThreads,kThreads*kRounds,
        kImportThreads*kImportRounds,kImportThreads,kThreads*kRecordingRounds,kThreads);
}
