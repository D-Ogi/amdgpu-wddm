// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-draw.h"
#include "ddi-input-layout.h"
#include "ddi-raster.h"
#include "ddi-shader.h"
#include "ddi-sampler.h"
#include "ddi-fixed-state.h"
#include "ddi-blend.h"
#include "ddi-resource.h"
#include "ddi-buffer-binding.h"
#include "ddi-transfer.h"
#include "ddi-map.h"
#include "ddi-rtv.h"
#include "ddi-dsv.h"
#include "ddi-uav.h"
#include "ddi-output.h"
#include "ddi-srv.h"
#include "ddi-flush.h"
#include "ddi-query.h"
#include "ddi-table.h"
#include "ddi-present.h"
#include "ddi-dxgi-resources.h"
#include "ddi-blt.h"
#include "ddi-clear-view.h"
#include "ddi-lifecycle.h"
#include "ddi-device-create.h"
#include "ddi-negotiation.h"
#include "ddi-dxgi-table.h"
#include "adapter-identity.h"
#include "ddi-adapter.h"
#include "../recent-launch/recent-launch.h"
#include "ddi-format.h"
#include "ddi-resource-status.h"
#include "engine-abi.h"
#include "diagnostics.h"
#include <algorithm>
#include <cstring>
#include <d3d9.h>
#include <cstdlib>
#include <cstdio>
#include <iostream>
using namespace bc250::umd;
namespace {
// A failed expectation names its line before it aborts. A redirected stdout is fully buffered, so the
// message is flushed: without it a one-line failure costs a debugger session.
[[noreturn]] void fail(int line) {
    std::printf("FAIL draw line %d\n",line); std::fflush(stdout); std::abort();
}
unsigned errors=0;
unsigned capabilityErrors=0;
HRESULT capabilityStatus=S_OK;
DeviceOwner *expected;
// The status every entry must report in this test. There is no engine behind the owner, so each
// void-return entry fails in the lost-context path of enter_context, which reports the strongest
// status that entry's reference page allows: device removal for all but the check-type entries, which
// may never report it and carry their own (ddi-error-policy.h). Any other status, E_FAIL from a Set
// or Create entry included, is a driver bug that the runtime answers with Dr. Watson and a deliberate
// device removal (handling-errors.md, BD-071), so the test refuses it here.
HRESULT allowedError=D3DDDIERR_DEVICEREMOVED;
void APIENTRY error(D3D10DDI_HRTCORELAYER,HRESULT hr) {
    if (hr!=allowedError || !expected->runtime().domain.entered()) fail(__LINE__);
    ++errors;
}
void APIENTRY capability_error(D3D10DDI_HRTCORELAYER,HRESULT hr) {
    if(!expected->runtime().domain.entered())fail(__LINE__);
    capabilityStatus=hr;++capabilityErrors;
}
}
HRESULT APIENTRY fail_retire(HANDLE,const D3DDDICB_DESTROYCONTEXT *) { return E_FAIL; }
HRESULT APIENTRY pass_retire(HANDLE,const D3DDDICB_DESTROYCONTEXT *) { return S_OK; }
namespace {
int createIdentity,createContext; unsigned createCount=0,destroyCount=0;
unsigned adapterMode=0;
HRESULT APIENTRY adapter_query(HANDLE h,const D3DDDICB_QUERYADAPTERINFO *q) {
    if(h!=&createIdentity || q->PrivateDriverDataSize!=BC250_SCANOUT_CAPS_TOTAL) fail(__LINE__);
    auto *bytes=static_cast<unsigned char *>(q->pPrivateDriverData);
    // Every byte the driver may write must arrive zeroed, including the room for trailers this caller
    // does not read: an older driver leaves them untouched and the reader must see zeros, not stack dirt.
    for(unsigned i=0;i<BC250_SCANOUT_CAPS_TOTAL;++i) if(bytes[i]) fail(__LINE__);
    if(adapterMode==1) return E_OUTOFMEMORY;
    if(adapterMode==2) return S_OK; // Old KMD leaves trailer unwritten.
    bc250_adapter_identity identity{BC250_ADAPTER_IDENTITY_MAGIC,1,24,0x12345678u,0xffffff85u,0};
    if(adapterMode==3) identity.magic=0;
    if(adapterMode==4) identity.version=2;
    if(adapterMode==5) identity.size=20;
    if(adapterMode==6) identity.reserved=1;
    std::memcpy(bytes+BC250_ADAPTER_IDENTITY_OFFSET,&identity,sizeof(identity));
    return S_OK;
}

bool rejectContext=false,rejectCleanup=false;
HRESULT APIENTRY creation_context(HANDLE h,D3DDDICB_CREATECONTEXTVIRTUAL *c) {
    if (h!=&createIdentity) fail(__LINE__); ++createCount;
    if (rejectContext) return E_OUTOFMEMORY;
    c->hContext=&createContext; return S_OK;
}
HRESULT APIENTRY creation_destroy(HANDLE,const D3DDDICB_DESTROYCONTEXT *) { ++destroyCount; return rejectCleanup ? E_FAIL : S_OK; }
HRESULT APIENTRY creation_sync(HANDLE,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *) { fail(__LINE__); }
void APIENTRY unexpected_creation_error(D3D10DDI_HRTCORELAYER,HRESULT) { fail(__LINE__); }
PFN_vkVoidFunction VKAPI_CALL no_instance(VkInstance,const char *) { return nullptr; }
HRESULT APIENTRY no_engine(const BC250_DXVK_DEVICE_CREATE_INFO *,IBc250DxvkDevice **) { fail(__LINE__); }
}
namespace {
unsigned priorityCalls=0,residencyCalls=0; int residencyMode=0;
unsigned offerCalls=0,reclaimCalls=0,submitCalls=0;
HRESULT residencyChangeResult=S_OK;
HRESULT APIENTRY runtime_offer(HANDLE h,const D3DDDICB_OFFERALLOCATIONS *p) {
    if(h!=&createIdentity || !expected->runtime().domain.entered() || !submitCalls || p->pResources ||
       p->NumAllocations!=3 || p->Priority!=D3DDDI_OFFER_PRIORITY_NORMAL) fail(__LINE__);
    for(UINT i=0;i<3;++i) if(p->HandleList[i]!=61+i) fail(__LINE__);
    ++offerCalls; return residencyChangeResult;
}
HRESULT APIENTRY runtime_reclaim(HANDLE h,const D3DDDICB_RECLAIMALLOCATIONS *p) {
    if(h!=&createIdentity || !expected->runtime().domain.entered() || p->pResources ||
       p->NumAllocations!=3 || !p->pDiscarded) fail(__LINE__);
    for(UINT i=0;i<3;++i) { if(p->HandleList[i]!=61+i) fail(__LINE__); p->pDiscarded[i]=(i==1); }
    ++reclaimCalls; return residencyChangeResult;
}
// BD-283: ReclaimAllocations2Cb on the surface paging queue (71, fence object 72) and the CPU wait for its fence.
// The wait fake signals the paging fence to pagingSignal and sets the event; zero leaves the fence where it is.
unsigned reclaim2Calls=0,pagingWaitCalls=0; HRESULT reclaim2Result=S_OK,pagingWaitResult=S_OK;
UINT64 reclaim2Fence=0,pagingSignal=0; volatile UINT64 pagingCompleted=0;
HRESULT APIENTRY runtime_reclaim2(HANDLE h,D3DDDICB_RECLAIMALLOCATIONS2 *p) {
    if(h!=&createIdentity || !expected->runtime().domain.entered() || p->PagingQueue!=71 || p->pResources ||
       p->NumAllocations!=3 || !p->HandleList || !p->pDiscarded) fail(__LINE__);
    for(UINT i=0;i<3;++i) { if(p->HandleList[i]!=61+i) fail(__LINE__); p->pDiscarded[i]=(i==2); }
    p->PagingFenceValue=reclaim2Fence; ++reclaim2Calls; return reclaim2Result;
}
HRESULT APIENTRY runtime_paging_wait(HANDLE h,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *p) {
    if(h!=&createIdentity || !expected->runtime().domain.entered() || p->ObjectCount!=1 || !p->ObjectHandleArray ||
       p->ObjectHandleArray[0]!=72 || !p->FenceValueArray || p->FenceValueArray[0]!=reclaim2Fence || !p->hAsyncEvent)
        fail(__LINE__);
    ++pagingWaitCalls;
    if (SUCCEEDED(pagingWaitResult) && pagingSignal) { pagingCompleted=pagingSignal; SetEvent(p->hAsyncEvent); }
    return pagingWaitResult;
}
unsigned displayModeCalls=0; HRESULT displayModeResult=S_OK;
HRESULT APIENTRY runtime_display_mode(HANDLE h,D3DDDICB_SETDISPLAYMODE *p) {
    if (h!=&createIdentity || !expected->runtime().domain.entered() ||
        p->hPrimaryAllocation!=61 || p->PrivateDriverFormatAttribute) fail(__LINE__);
    ++displayModeCalls; return displayModeResult;
}

HRESULT APIENTRY runtime_priority(HANDLE h,D3DDDICB_SETPRIORITY *p) {
    if (h!=&createIdentity || !expected->runtime().domain.entered() || p->hResource || p->NumAllocations!=1 ||
        *p->HandleList!=61 || *p->pPriorities!=7) fail(__LINE__);
    ++priorityCalls; return S_OK;
}
HRESULT APIENTRY runtime_residency(HANDLE h,const D3DDDICB_QUERYRESIDENCY *p) {
    if (h!=&createIdentity || !expected->runtime().domain.entered() || p->hResource || p->NumAllocations!=3) fail(__LINE__);
    ++residencyCalls;
    for (UINT i=0;i<3;++i) {
        if (p->HandleList[i]!=61+i) fail(__LINE__);
        p->pResidencyStatus[i]=static_cast<D3DDDI_RESIDENCYSTATUS>(i+1);
    }
    if (residencyMode>=3) {
        for (UINT i=0;i<3;++i) p->pResidencyStatus[i]=D3DDDI_RESIDENCYSTATUS_RESIDENTINGPUMEMORY;
        if (residencyMode==4) p->pResidencyStatus[1]=D3DDDI_RESIDENCYSTATUS_RESIDENTINSHAREDMEMORY;
    }
    if (residencyMode==2) p->pResidencyStatus[1]=static_cast<D3DDDI_RESIDENCYSTATUS>(42);
    return residencyMode==1 ? E_FAIL : S_OK;
}
}
namespace {
// BD-309: the engine half (IBc250DxvkDevice5) and the ICD half (bc250GetMemoryAllocation) of an offer of an
// engine-private resource. Memory object i of a prepared resource is VkDeviceMemory 0x100+i, and the query names it
// as allocation 500+i unless a test asks otherwise.
struct OfferEngine final : IBc250DxvkDevice5 {
    ULONG refs=1; HRESULT prepareResult=S_OK; UINT memories=1; HRESULT endResult=S_OK;
    unsigned prepares=0,ends=0; UINT endFlags=~0u; ID3D11Resource *ended=nullptr;
    // A batch of two engine resources: the memory of `second` is VkDeviceMemory 0x110+i (allocation 516+i), and
    // PrepareOffer of `failOn` answers failResult. endLog keeps every EndOffer in its order.
    ID3D11Resource *second=nullptr,*failOn=nullptr; HRESULT failResult=S_OK;
    std::vector<std::pair<ID3D11Resource *,UINT>> endLog;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void **out) override { *out=nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID,void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID,void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *,REFIID,void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *,ID3D11InputLayout **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT,VkFormat *,UINT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *,VkImageCreateInfo *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *,UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *,UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *,UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Blt1(const BC250_DXVK_BLT1 *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage2(const D3D11_TEXTURE2D_DESC1 *,const VkImageCreateInfo *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupportAtLevel(D3D_FEATURE_LEVEL,D3D11_FEATURE,void *,UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TrimMemory() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE TakeDeferredError() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PrepareOffer(ID3D11Resource *resource,UINT capacity,BC250_DXVK_OFFER_MEMORY *memory,UINT *count) override {
        if (!expected->runtime().domain.entered() || !resource || !memory || !count) fail(__LINE__);
        ++prepares; *count=0;
        if (failOn && resource==failOn) return failResult;
        if (prepareResult!=S_OK) return prepareResult;
        if (memories>capacity) return S_FALSE;
        const uintptr_t base=resource==second ? 0x110 : 0x100;
        for (UINT i=0;i<memories;++i) memory[i]={VkDeviceMemory(uint64_t(base+i)),4u<<20};
        *count=memories; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EndOffer(ID3D11Resource *resource,UINT flags) override {
        if (!expected->runtime().domain.entered()) fail(__LINE__);
        ++ends; ended=resource; endFlags=flags; endLog.emplace_back(resource,flags); return endResult;
    }
};
VkDevice const offerDevice=reinterpret_cast<VkDevice>(uintptr_t(0x77));
VkResult offerQueryResult=VK_SUCCESS; uint32_t queryFlags=0; bool querySame=false; unsigned queries=0;
VkResult VKAPI_PTR offer_query(VkDevice device,VkDeviceMemory memory,MemoryAllocationInfo *info) {
    if (device!=offerDevice || !info || info->revision!=kMemoryAllocationRevision || info->size!=sizeof(*info)) fail(__LINE__);
    ++queries;
    if (offerQueryResult!=VK_SUCCESS) return offerQueryResult;
    const uint32_t index=uint32_t(uint64_t(memory)-0x100);
    info->allocation=querySame ? 500u : 500u+index; info->flags=queryFlags; info->bytes=4u<<20;
    return VK_SUCCESS;
}
// The kernel side of these offers and reclaims: the handles each call names, and the discarded flags it answers.
std::vector<D3DKMT_HANDLE> kernelOffered,kernelReclaimed; unsigned kernelOffers=0,kernelReclaims=0;
HRESULT kernelReclaimResult=S_OK; std::vector<BOOL> kernelDiscard;
HRESULT APIENTRY engine_kernel_offer(HANDLE h,const D3DDDICB_OFFERALLOCATIONS *p) {
    if (h!=&createIdentity || !expected->runtime().domain.entered()) fail(__LINE__);
    kernelOffered.assign(p->HandleList,p->HandleList+p->NumAllocations); ++kernelOffers; return S_OK;
}
// The kit-bd309 F-full loss (2026-11-05): on the lab the synchronous callback answers E_FAIL for an offered engine
// allocation. This fake answers so and counts, and the engine block below requires that nothing calls it.
unsigned syncEngineReclaims=0;
HRESULT APIENTRY engine_kernel_reclaim_lab(HANDLE h,const D3DDDICB_RECLAIMALLOCATIONS *p) {
    if (h!=&createIdentity || !expected->runtime().domain.entered() || !p->pDiscarded) fail(__LINE__);
    ++syncEngineReclaims; return E_FAIL;
}
// The paging queue that the first engine offer creates (81, fence object 82) and ReclaimAllocations2Cb on it.
unsigned engineQueueCreates=0; HRESULT engineQueueResult=S_OK;
volatile UINT64 engineQueueCompleted=0; UINT64 engineReclaimFence=0;
HRESULT APIENTRY engine_queue_create(HANDLE h,D3DDDICB_CREATEPAGINGQUEUE *p) {
    if (h!=&createIdentity || !expected->runtime().domain.entered() || !p) fail(__LINE__);
    ++engineQueueCreates;
    if (FAILED(engineQueueResult)) return engineQueueResult;
    p->hPagingQueue=81; p->hSyncObject=82; p->FenceValueCPUVirtualAddress=const_cast<UINT64 *>(&engineQueueCompleted);
    return S_OK;
}
HRESULT APIENTRY engine_queue_destroy(HANDLE h,const D3DDDI_DESTROYPAGINGQUEUE *p) {
    // The test hands the queue back to the owner's saved state; a destroy here would be the owner's close.
    if (h!=&createIdentity || !p || p->hPagingQueue!=81) fail(__LINE__);
    return S_OK;
}
HRESULT APIENTRY engine_kernel_reclaim2(HANDLE h,D3DDDICB_RECLAIMALLOCATIONS2 *p) {
    if (h!=&createIdentity || !expected->runtime().domain.entered() || p->PagingQueue!=81 || p->pResources ||
        !p->HandleList || !p->pDiscarded) fail(__LINE__);
    kernelReclaimed.assign(p->HandleList,p->HandleList+p->NumAllocations); ++kernelReclaims;
    for (UINT i=0;i<p->NumAllocations;++i) p->pDiscarded[i]=i<kernelDiscard.size() ? kernelDiscard[i] : FALSE;
    p->PagingFenceValue=engineReclaimFence;
    return kernelReclaimResult;
}
// BD-372: the offer with flags (OfferAllocations2Cb) and the reclaim with a result per allocation
// (ReclaimAllocations3Cb, on queue 81). kernelResults answers per allocation, OK past its end.
std::vector<D3DKMT_HANDLE> kernelOffered2; unsigned kernelOffers2=0; D3DDDI_OFFER_FLAGS kernelOfferFlags{};
D3DDDI_OFFER_PRIORITY kernelOfferPriority{}; HRESULT kernelOffer2Result=S_OK;
HRESULT APIENTRY engine_kernel_offer2(HANDLE h,const D3DDDICB_OFFERALLOCATIONS2 *p) {
    if (h!=&createIdentity || !expected->runtime().domain.entered() || !p || p->pResources || !p->HandleList)
        fail(__LINE__);
    kernelOffered2.assign(p->HandleList,p->HandleList+p->NumAllocations); ++kernelOffers2;
    kernelOfferFlags=p->Flags; kernelOfferPriority=p->Priority;
    return kernelOffer2Result;
}
std::vector<D3DDDI_RECLAIM_RESULT> kernelResults; unsigned kernelReclaims3=0; HRESULT kernelReclaim3Result=S_OK;
HRESULT APIENTRY engine_kernel_reclaim3(HANDLE h,D3DDDICB_RECLAIMALLOCATIONS3 *p) {
    if (h!=&createIdentity || !expected->runtime().domain.entered() || p->PagingQueue!=81 || p->pResources ||
        !p->HandleList || !p->pResults) fail(__LINE__);
    kernelReclaimed.assign(p->HandleList,p->HandleList+p->NumAllocations); ++kernelReclaims3;
    for (UINT i=0;i<p->NumAllocations;++i)
        p->pResults[i]=i<kernelResults.size() ? kernelResults[i] : D3DDDI_RECLAIM_RESULT_OK;
    p->PagingFenceValue=engineReclaimFence;
    return kernelReclaim3Result;
}
// The CPU wait for the paging fence of that queue: on success it completes the fence and sets the event.
unsigned engineWaits=0; HRESULT engineWaitResult=S_OK;
HRESULT APIENTRY engine_paging_wait(HANDLE h,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *p) {
    if (h!=&createIdentity || !expected->runtime().domain.entered() || p->ObjectCount!=1 || !p->ObjectHandleArray ||
        p->ObjectHandleArray[0]!=82 || !p->FenceValueArray || p->FenceValueArray[0]!=engineReclaimFence || !p->hAsyncEvent)
        fail(__LINE__);
    ++engineWaits;
    if (SUCCEEDED(engineWaitResult)) { engineQueueCompleted=engineReclaimFence; SetEvent(p->hAsyncEvent); }
    return engineWaitResult;
}
}
void test_wddm2_0_ddi();
void test_wddm2_2_ddi();
void test_wddm2_6_ddi();
void test_present_batches();
void test_video_ddi();
void test_record_golden();
void test_video_decode_caps();
void test_video_decode_lifetime();
int main() {
    test_record_golden();
    test_video_ddi();
    test_video_decode_caps();
    test_video_decode_lifetime();
    test_wddm2_0_ddi();
    test_wddm2_2_ddi();
    test_wddm2_6_ddi();
    test_present_batches();
    DeviceOwner owner; expected=&owner; owner.runtime().UMCallbacks.pfnSetErrorCb=error;
    DdiDeviceHandle storage{&owner}; D3D10DDI_HDEVICE h{}; h.pDrvPrivate=&storage;
    if (ddi_map_status(DXGI_ERROR_WAS_STILL_DRAWING,true)!=DXGI_DDI_ERR_WASSTILLDRAWING ||
        ddi_map_status(DXGI_ERROR_WAS_STILL_DRAWING,false)!=D3DDDIERR_DEVICEREMOVED ||
        ddi_map_status(E_OUTOFMEMORY,true)!=D3DDDIERR_DEVICEREMOVED || ddi_map_status(S_OK,false)!=S_OK) fail(__LINE__);
    for (HRESULT failure:{E_OUTOFMEMORY,E_FAIL,E_INVALIDARG}) {
        if (ddi_map_status(failure,false)!=D3DDDIERR_DEVICEREMOVED ||
            ddi_map_status(failure,true)!=D3DDDIERR_DEVICEREMOVED) fail(__LINE__);
    }
    for (HRESULT loss:{DXGI_ERROR_DEVICE_REMOVED,DXGI_ERROR_DEVICE_RESET,DXGI_ERROR_DEVICE_HUNG,DXGI_ERROR_DRIVER_INTERNAL_ERROR}) {
        if (ddi_device_status(loss)!=D3DDDIERR_DEVICEREMOVED || ddi_map_status(loss,false)!=D3DDDIERR_DEVICEREMOVED ||
            query_ddi_status(loss)!=D3DDDIERR_DEVICEREMOVED) fail(__LINE__);
    }
    if (ddi_device_status(E_INVALIDARG)!=E_INVALIDARG || ddi_device_status(E_FAIL)!=E_FAIL) fail(__LINE__);
    // The error-policy table of ddi-error-policy.h. A void-return DDI entry may report only the
    // statuses its reference page names; any other status makes the runtime log a driver bug and
    // remove the device on purpose (handling-errors.md). Every class therefore answers a status its
    // own page allows, whatever the driver hands it, and an entry whose page allows none is silent.
    {
        const DdiErrorClass classes[]={DdiErrorClass::removed_only,DdiErrorClass::out_of_memory,
            DdiErrorClass::open_resource,DdiErrorClass::unsupported,DdiErrorClass::non_exclusive,
            DdiErrorClass::still_drawing,DdiErrorClass::invalid_arg,DdiErrorClass::invalid_arg_oom,
            DdiErrorClass::fail_or_invalid_arg,DdiErrorClass::check_invalid_arg,
            DdiErrorClass::check_fail_or_invalid_arg,DdiErrorClass::check_unsupported,DdiErrorClass::nothing};
        const HRESULT statuses[]={D3DDDIERR_DEVICEREMOVED,E_OUTOFMEMORY,D3DDDIERR_APPLICATIONERROR,E_INVALIDARG,
            E_FAIL,E_NOTIMPL,E_UNEXPECTED,DXGI_DDI_ERR_UNSUPPORTED,DXGI_DDI_ERR_NONEXCLUSIVE,
            DXGI_DDI_ERR_WASSTILLDRAWING,DXGI_ERROR_DEVICE_REMOVED,DXGI_ERROR_DEVICE_HUNG,
            DXGI_ERROR_DRIVER_INTERNAL_ERROR,DXGI_ERROR_WAS_STILL_DRAWING};
        for (auto policy:classes) {
            for (auto status:statuses) {
                const HRESULT reported=ddi_class_status(policy,status);
                if (policy==DdiErrorClass::nothing) { if (reported!=S_OK) fail(__LINE__); continue; }
                if (reported==S_OK || !ddi_status_allowed(policy,reported)) fail(__LINE__);
                const HRESULT mapped=ddi_device_status(status);
                // An allowed status passes through; a forbidden one becomes this page's own failure.
                if (reported!=(ddi_status_allowed(policy,mapped) ? mapped : ddi_class_internal_failure(policy))) fail(__LINE__);
            }
        }
        // Only a capability-check entry refuses device removal ("The driver cannot return
        // D3DDDIERR_DEVICEREMOVED for any check-type function", handling-errors.md). The tile and
        // GenMips classes carry E_INVALIDARG next to removal, so a lost device is reported as lost
        // and a missing argument as a bad argument (BD-071 review).
        if (ddi_class_status(DdiErrorClass::invalid_arg,D3DDDIERR_DEVICEREMOVED)!=D3DDDIERR_DEVICEREMOVED ||
            ddi_class_status(DdiErrorClass::invalid_arg,E_INVALIDARG)!=E_INVALIDARG ||
            ddi_class_status(DdiErrorClass::invalid_arg_oom,DXGI_ERROR_DEVICE_HUNG)!=D3DDDIERR_DEVICEREMOVED ||
            ddi_class_status(DdiErrorClass::fail_or_invalid_arg,DXGI_ERROR_DEVICE_HUNG)!=D3DDDIERR_DEVICEREMOVED ||
            ddi_class_status(DdiErrorClass::fail_or_invalid_arg,E_FAIL)!=E_FAIL ||
            // The two statuses BD-071 was made of. E_INVALIDARG from CreateShaderResourceView and
            // E_NOTIMPL from CreateResource are both outside their pages and both end as removal.
            ddi_class_status(DdiErrorClass::out_of_memory,E_INVALIDARG)!=D3DDDIERR_DEVICEREMOVED ||
            ddi_class_status(DdiErrorClass::unsupported,E_NOTIMPL)!=D3DDDIERR_DEVICEREMOVED ||
            ddi_class_status(DdiErrorClass::unsupported,DXGI_DDI_ERR_UNSUPPORTED)!=DXGI_DDI_ERR_UNSUPPORTED ||
            // A check-type entry reports the strongest status its own page allows instead.
            ddi_class_status(DdiErrorClass::check_invalid_arg,D3DDDIERR_DEVICEREMOVED)!=E_INVALIDARG ||
            ddi_class_status(DdiErrorClass::check_fail_or_invalid_arg,DXGI_ERROR_DEVICE_HUNG)!=E_FAIL ||
            ddi_class_status(DdiErrorClass::check_unsupported,E_FAIL)!=DXGI_DDI_ERR_UNSUPPORTED ||
            ddi_class_status(DdiErrorClass::nothing,D3DDDIERR_DEVICEREMOVED)!=S_OK ||
            // The API status is not the DDI status: ddi_map_status owns that translation.
            ddi_class_status(DdiErrorClass::still_drawing,DXGI_ERROR_WAS_STILL_DRAWING)!=D3DDDIERR_DEVICEREMOVED ||
            ddi_class_status(DdiErrorClass::still_drawing,ddi_map_status(DXGI_ERROR_WAS_STILL_DRAWING,true))!=
                DXGI_DDI_ERR_WASSTILLDRAWING) fail(__LINE__);
        // BD-283: WASSTILLDRAWING of a still-drawing entry (Map with DONOTWAIT, GetData) is an answer, not a failure;
        // the same status in any other class, and every other status of that class, stays a failure.
        if (ddi_report_is_failure(DdiErrorClass::still_drawing,DXGI_DDI_ERR_WASSTILLDRAWING) ||
            !ddi_report_is_failure(DdiErrorClass::still_drawing,D3DDDIERR_DEVICEREMOVED) ||
            !ddi_report_is_failure(DdiErrorClass::removed_only,DXGI_DDI_ERR_WASSTILLDRAWING) ||
            !ddi_report_is_failure(DdiErrorClass::nothing,S_OK) ||
            ddi_report_is_failure(DdiErrorClass::still_drawing,ddi_class_status(DdiErrorClass::still_drawing,
                ddi_map_status(DXGI_ERROR_WAS_STILL_DRAWING,true))) ||
            ddi_report_is_failure(DdiErrorClass::still_drawing,ddi_class_status(DdiErrorClass::still_drawing,
                query_ddi_status(S_FALSE)))) fail(__LINE__);
        // And through report_ddi_error itself: the runtime receives exactly DXGI_DDI_ERR_WASSTILLDRAWING (0x887B0001)
        // once, and no "M14 DDI error" line is written (the line budget does not move). A device removal of the same
        // class still writes its line and reaches the runtime as removal.
        RuntimeDomain::Scope scope(owner.runtime().domain);
        const unsigned errorsBefore=errors,budgetBefore=ddi_error_line_budget.load();
        allowedError=DXGI_DDI_ERR_WASSTILLDRAWING;
        report_ddi_error(owner,ddi_map_status(DXGI_ERROR_WAS_STILL_DRAWING,true),DdiErrorClass::still_drawing);
        report_ddi_error(owner,query_ddi_status(S_FALSE),DdiErrorClass::still_drawing);
        if (static_cast<HRESULT>(0x887B0001)!=DXGI_DDI_ERR_WASSTILLDRAWING || errors!=errorsBefore+2 ||
            ddi_error_line_budget.load()!=budgetBefore) fail(__LINE__);
        allowedError=D3DDDIERR_DEVICEREMOVED;
        report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED,DdiErrorClass::still_drawing);
        if (errors!=errorsBefore+3 || ddi_error_line_budget.load()!=budgetBefore-1) fail(__LINE__);
        errors=errorsBefore;   // the entry tests below count from here
    }
    if (!format_allows_not_supported(DXGI_FORMAT_Y410) || !format_allows_not_supported(DXGI_FORMAT_AYUV) ||
        format_allows_not_supported(DXGI_FORMAT_R1_UNORM) || format_allows_not_supported(DXGI_FORMAT_R8G8B8A8_UNORM) ||
        format_allows_not_supported(DXGI_FORMAT_FORCE_UINT)) fail(__LINE__);
    // Slot 97 of the table: byte 0x308 on x64, 0x184 in the x86 (WoW64) build.
    static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS,pfnCheckCounterInfo)==97*sizeof(void *));
    if(classify_format_support2_result(E_FAIL,0)!=S_OK ||
        classify_format_support2_result(E_FAIL,1)!=E_FAIL ||
        classify_format_support2_result(S_OK,0)!=S_OK ||
        classify_format_support2_result(E_INVALIDARG,0)!=E_INVALIDARG ||
        classify_format_support2_result(E_OUTOFMEMORY,0)!=E_OUTOFMEMORY ||
        classify_format_support2_result(DXGI_ERROR_DEVICE_REMOVED,0)!=DXGI_ERROR_DEVICE_REMOVED ||
        convert_format_support(D3D11_FORMAT_SUPPORT_SHADER_SAMPLE,0)!=D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE)fail(__LINE__);
    for(UINT value=0;value<=115;++value) {
        const auto format=static_cast<DXGI_FORMAT>(value);
        const bool component=value==21 || value==22 || value==46 || value==47;
        const UINT input=D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
            D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD | D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
        const UINT result=constrain_format_support(format,input);
        if(depth_stencil_component_view(format)!=component ||
            result!=(component ? input&~UINT(D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) : input))fail(__LINE__);
    }
    auto table=make_render_device_table();
    static_assert(sizeof(table)==155*sizeof(void *));
    // Copy representation rather than aliasing function pointers as void**.
    uintptr_t ddiSlots[155]{};
    std::memcpy(ddiSlots,&table,sizeof(table));
    for(auto slot:ddiSlots)if(!slot)fail(__LINE__);
    const auto auditedDxgiTable=make_dxgi_device_table();
    static_assert(sizeof(auditedDxgiTable)==15*sizeof(void *));
    uintptr_t dxgiSlots[15]{};std::memcpy(dxgiSlots,&auditedDxgiTable,sizeof(auditedDxgiTable));
    for(size_t i=0;i<15;++i)
        if(i!=offsetof(DXGI1_2_DDI_BASE_FUNCTIONS,pfnGetMultiplaneOverlayFilterRange)/sizeof(void *) && !dxgiSlots[i])fail(__LINE__);
    if(auditedDxgiTable.pfnGetMultiplaneOverlayFilterRange)fail(__LINE__);
    for(auto singleSampleFormat:{DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,DXGI_FORMAT_X32_TYPELESS_G8X24_UINT,
        DXGI_FORMAT_R24_UNORM_X8_TYPELESS,DXGI_FORMAT_X24_TYPELESS_G8_UINT,DXGI_FORMAT_R8G8B8A8_UNORM}) {
        UINT singleQuality=99;
        table.pfnCheckMultisampleQualityLevels(h,singleSampleFormat,1,&singleQuality);
        if(singleQuality!=1 || errors)fail(__LINE__);
        owner.bridge().device_lost=true;singleQuality=99;
        table.pfnCheckMultisampleQualityLevels(h,singleSampleFormat,1,&singleQuality);
        owner.bridge().device_lost=false;
        if(singleQuality!=1 || errors)fail(__LINE__);
    }
    if(table.pfnResourceConvert!=table.pfnResourceCopy || table.pfnResourceConvertRegion!=table.pfnResourceCopyRegion)fail(__LINE__);
    table.pfnResourceReadAfterWriteHazard(h,{});
    table.pfnShaderResourceViewReadAfterWriteHazard(h,{},{});
    BOOL direct=TRUE;table.pfnCheckDirectFlipSupport(h,{},{},0,&direct);
    UINT deferredHandleCount=99;table.pfnCheckDeferredContextHandleSizes(h,&deferredHandleCount,nullptr);
    if(direct || deferredHandleCount || errors)fail(__LINE__);
    owner.runtime().UMCallbacks.pfnSetErrorCb=capability_error;
    table.pfnCommandListExecute(h,{});
    if(capabilityErrors!=1 || capabilityStatus!=D3DDDIERR_DEVICEREMOVED || owner.runtime().domain.entered())fail(__LINE__);
    if(table.pfnRecycleCreateDeferredContext(h,nullptr)!=E_NOTIMPL ||
        table.pfnCalcPrivateDeferredContextSize(h,nullptr)!=0)fail(__LINE__);
    // BD-593: a SetShaderWithIfaces with interfaces that this driver cannot serve reports
    // E_OUTOFMEMORY, the per-call refusal its page allows, and never a device removal, which would
    // make the runtime drop the shader handle without a DestroyShader. There is no engine behind this
    // owner, so every count below reaches that refusal. Reporting removal for any count above zero
    // was the defect: it ended the device in the HLK WGF11 Interfaces test.
    for (const UINT ifaceCount : {1u,2u,64u}) {
        const unsigned before=capabilityErrors;
        table.pfnVsSetShaderWithIfaces(h,{},ifaceCount,nullptr,nullptr);
        table.pfnPsSetShaderWithIfaces(h,{},ifaceCount,nullptr,nullptr);
        table.pfnGsSetShaderWithIfaces(h,{},ifaceCount,nullptr,nullptr);
        table.pfnHsSetShaderWithIfaces(h,{},ifaceCount,nullptr,nullptr);
        table.pfnDsSetShaderWithIfaces(h,{},ifaceCount,nullptr,nullptr);
        table.pfnCsSetShaderWithIfaces(h,{},ifaceCount,nullptr,nullptr);
        if(capabilityErrors!=before+6 || capabilityStatus!=E_OUTOFMEMORY)fail(__LINE__);
    }
    // A count of zero is the plain SetShader of the stage, which fails in the lost-context path.
    table.pfnVsSetShaderWithIfaces(h,{},0,nullptr,nullptr);
    if(capabilityErrors!=20 || capabilityStatus!=D3DDDIERR_DEVICEREMOVED)fail(__LINE__); // absent engine
    D3D10DDI_COUNTER_TYPE ct{};UINT activeCounters=99,nameLength=99,unitLength=99,descriptionLength=99;
    table.pfnCheckCounter(h,static_cast<D3D10DDI_QUERY>(0x40000000),&ct,&activeCounters,
        nullptr,&nameLength,nullptr,&unitLength,nullptr,&descriptionLength);
    if(capabilityErrors!=21 || capabilityStatus!=E_INVALIDARG || activeCounters || nameLength || unitLength || descriptionLength)fail(__LINE__);
    // A runtime-defined (well-known) counter is a different answer: this driver supports none, which
    // is what DXGI_DDI_ERR_UNSUPPORTED says. E_INVALIDARG belongs to a device-dependent identifier
    // outside the advertised range (BD-071 review, handling-errors.md AllowWKCheckCounterErrors).
    activeCounters=99;nameLength=99;unitLength=99;descriptionLength=99;
    table.pfnCheckCounter(h,D3D10DDI_QUERY_EVENT,&ct,&activeCounters,
        nullptr,&nameLength,nullptr,&unitLength,nullptr,&descriptionLength);
    if(capabilityErrors!=22 || capabilityStatus!=DXGI_DDI_ERR_UNSUPPORTED || activeCounters ||
        nameLength || unitLength || descriptionLength)fail(__LINE__);
    owner.runtime().UMCallbacks.pfnSetErrorCb=error;
    if(!table.pfnCheckCounterInfo)fail(__LINE__);
    D3D10DDI_COUNTER_INFO counterInfo{};
    std::memset(&counterInfo,0xa5,sizeof(counterInfo));
    table.pfnCheckCounterInfo(h,&counterInfo);
    if(counterInfo.LastDeviceDependentCounter || counterInfo.NumSimultaneousCounters ||
        counterInfo.NumDetectableParallelUnits || errors)fail(__LINE__);
    owner.bridge().device_lost=true;
    table.pfnCheckCounterInfo(h,&counterInfo);
    if(counterInfo.LastDeviceDependentCounter || counterInfo.NumSimultaneousCounters ||
        counterInfo.NumDetectableParallelUnits || errors)fail(__LINE__);
    owner.bridge().device_lost=false;
    if (!table.pfnDraw || !table.pfnDispatch || !table.pfnCreateResource) fail(__LINE__);
    // An uninitialized engine must report failure in the device domain, never
    // silently claim a successful draw or dereference a null COM context.
    table.pfnDraw(h,3,7);
    table.pfnDrawIndexed(h,6,2,-5);
    table.pfnDrawInstanced(h,3,2,7,11);
    table.pfnDrawIndexedInstanced(h,6,2,4,-3,9);
    table.pfnDrawAuto(h);
    table.pfnDispatch(h,2,3,4);
    if (errors!=6 || owner.runtime().domain.entered()) fail(__LINE__);
    DdiInputLayout layout{};
    D3D10DDI_HELEMENTLAYOUT lh{}; lh.pDrvPrivate=&layout;
    D3D10DDIARG_CREATEELEMENTLAYOUT desc{};
    if (table.pfnCalcPrivateElementLayoutSize(h,&desc)!=sizeof(layout)) fail(__LINE__);
    table.pfnCreateElementLayout(h,&desc,lh,{});
    table.pfnIaSetInputLayout(h,{});
    table.pfnDestroyElementLayout(h,lh);
    if (errors!=9 || layout.object || owner.runtime().domain.entered()) fail(__LINE__);
    Viewports viewports{};
    const D3D10_DDI_VIEWPORT viewport{-3.5f,2.25f,128.0f,64.0f,0.2f,0.8f};
    if (convert_viewports(1,15,&viewport,viewports)!=S_OK || viewports[0].TopLeftX!=-3.5f || viewports[0].MaxDepth!=0.8f) fail(__LINE__);
    if (convert_viewports(1,UINT_MAX,&viewport,viewports)!=E_INVALIDARG || viewports[0].TopLeftX!=-3.5f) fail(__LINE__);
    if (convert_viewports(0,16,nullptr,viewports)!=S_OK || viewports[0].Width!=0) fail(__LINE__);
    if (valid_topology(static_cast<D3D10_DDI_PRIMITIVE_TOPOLOGY>(6)) || !valid_topology(D3D11_DDI_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST)) fail(__LINE__);
    table.pfnSetViewports(h,1,0,&viewport);
    table.pfnSetScissorRects(h,0,0,nullptr);
    table.pfnIaSetTopology(h,D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (errors!=12 || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11_1DDIARG_SIGNATURE_ENTRY signature;
    std::memset(&signature,0xcc,sizeof(signature));
    signature.SystemValue=D3D10_SB_NAME_POSITION; signature.Register=7; signature.Mask=15;
    signature.RegisterComponentType=D3D10_SB_REGISTER_COMPONENT_FLOAT32;
    signature.MinPrecision=D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
    std::vector<BC250_DXVK_SIGNATURE_ENTRY> converted;
    if (copy_legacy_signature(&signature,1,converted)!=S_OK || converted[0].Stream!=0 || converted[0].Register!=7 || converted[0].Mask!=15) fail(__LINE__);
    if (copy_legacy_signature(nullptr,1,converted)!=E_INVALIDARG || converted.size()!=1) fail(__LINE__);
    DdiShader shader{}; D3D10DDI_HSHADER sh{}; sh.pDrvPrivate=&shader;
    D3D11_1DDIARG_STAGE_IO_SIGNATURES signatures{}; const UINT code[]={0,2};
    if (table.pfnCalcPrivateShaderSize(h,code,&signatures)!=sizeof(shader)) fail(__LINE__);
    table.pfnCreateVertexShader(h,code,sh,{},&signatures);
    table.pfnVsSetShader(h,sh); table.pfnPsSetShader(h,{}); table.pfnGsSetShader(h,{});
    table.pfnDestroyShader(h,sh);
    if (errors!=17 || shader.object || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES tess{};
    if (table.pfnCalcPrivateTessellationShaderSize(h,code,&tess)!=sizeof(shader)) fail(__LINE__);
    table.pfnCreateComputeShader(h,code,sh,{});
    if (shader.stage!=ShaderStage::compute) fail(__LINE__);
    table.pfnCsSetShader(h,{});
    table.pfnCreateHullShader(h,code,sh,{},&tess);
    if (shader.stage!=ShaderStage::hull) fail(__LINE__);
    table.pfnHsSetShader(h,{});
    table.pfnCreateDomainShader(h,code,sh,{},&tess);
    if (shader.stage!=ShaderStage::domain) fail(__LINE__);
    table.pfnDsSetShader(h,{});
    if (errors!=23 || owner.runtime().domain.entered()) fail(__LINE__);
    D3D10_DDI_SAMPLER_DESC sampler{};
    sampler.Filter=D3D10_DDI_FILTER_COMPARISON_ANISOTROPIC;
    sampler.AddressU=D3D10_DDI_TEXTURE_ADDRESS_BORDER;
    sampler.MipLODBias=-0.5f; sampler.MaxAnisotropy=16; sampler.MinLOD=2; sampler.MaxLOD=8;
    sampler.BorderColor[3]=0.75f;
    const auto sample=convert_sampler(sampler);
    if (sample.Filter!=D3D11_FILTER_COMPARISON_ANISOTROPIC || sample.AddressU!=D3D11_TEXTURE_ADDRESS_BORDER || sample.MipLODBias!=-0.5f || sample.BorderColor[3]!=0.75f || sample.MaxLOD!=8) fail(__LINE__);
    DdiSampler ss{}; D3D10DDI_HSAMPLER shandle{}; shandle.pDrvPrivate=&ss;
    if (table.pfnCalcPrivateSamplerSize(h,&sampler)!=sizeof(ss)) fail(__LINE__);
    table.pfnCreateSampler(h,&sampler,shandle,{});
    table.pfnVsSetSamplers(h,0,1,&shandle); table.pfnPsSetSamplers(h,0,0,nullptr);
    table.pfnGsSetSamplers(h,0,0,nullptr); table.pfnCsSetSamplers(h,0,0,nullptr);
    table.pfnHsSetSamplers(h,0,0,nullptr); table.pfnDsSetSamplers(h,0,0,nullptr);
    table.pfnDestroySampler(h,shandle);
    if (errors!=31 || ss.object || owner.runtime().domain.entered()) fail(__LINE__);
    D3D10_DDI_DEPTH_STENCIL_DESC depth{};
    depth.DepthEnable=TRUE; depth.DepthWriteMask=D3D10_DDI_DEPTH_WRITE_MASK_ALL;
    depth.DepthFunc=D3D10_DDI_COMPARISON_GREATER;
    depth.StencilEnable=TRUE; depth.BackEnable=TRUE;
    depth.StencilReadMask=0x37; depth.StencilWriteMask=0xa5;
    // Disabled-face fields must not affect fragment acceptance or stencil writes.
    std::memset(&depth.FrontFace,0xcc,sizeof(depth.FrontFace));
    depth.BackFace={D3D10_DDI_STENCIL_OP_INCR_SAT,D3D10_DDI_STENCIL_OP_INVERT,
        D3D10_DDI_STENCIL_OP_REPLACE,D3D10_DDI_COMPARISON_NOT_EQUAL};
    auto ds=convert_depth_stencil(depth);
    if (ds.FrontFace.StencilFunc!=D3D11_COMPARISON_ALWAYS ||
        ds.FrontFace.StencilFailOp!=D3D11_STENCIL_OP_KEEP ||
        ds.FrontFace.StencilDepthFailOp!=D3D11_STENCIL_OP_KEEP ||
        ds.FrontFace.StencilPassOp!=D3D11_STENCIL_OP_KEEP ||
        ds.BackFace.StencilFailOp!=D3D11_STENCIL_OP_INCR_SAT ||
        ds.BackFace.StencilDepthFailOp!=D3D11_STENCIL_OP_INVERT ||
        ds.BackFace.StencilPassOp!=D3D11_STENCIL_OP_REPLACE ||
        ds.BackFace.StencilFunc!=D3D11_COMPARISON_NOT_EQUAL ||
        ds.StencilReadMask!=0x37 || ds.StencilWriteMask!=0xa5 ||
        ds.DepthFunc!=D3D11_COMPARISON_GREATER) fail(__LINE__);
    depth.FrontEnable=TRUE; depth.FrontFace=depth.BackFace; depth.BackEnable=FALSE;
    ds=convert_depth_stencil(depth);
    if (ds.FrontFace.StencilPassOp!=D3D11_STENCIL_OP_REPLACE || ds.BackFace.StencilFunc!=D3D11_COMPARISON_ALWAYS) fail(__LINE__);
    depth.StencilEnable=FALSE; ds=convert_depth_stencil(depth);
    if (ds.StencilEnable || ds.FrontFace.StencilPassOp!=D3D11_STENCIL_OP_KEEP) fail(__LINE__);
    D3D11_1_DDI_RASTERIZER_DESC raster{};
    raster.FillMode=D3D10_DDI_FILL_WIREFRAME; raster.CullMode=D3D10_DDI_CULL_FRONT;
    raster.FrontCounterClockwise=TRUE; raster.DepthBias=-71; raster.DepthBiasClamp=-0.25f;
    raster.SlopeScaledDepthBias=1.75f; raster.ScissorEnable=TRUE; raster.ForcedSampleCount=4;
    auto rs=convert_rasterizer(raster);
    if (rs.FillMode!=D3D11_FILL_WIREFRAME || rs.CullMode!=D3D11_CULL_FRONT ||
        !rs.FrontCounterClockwise || rs.DepthBias!=-71 || rs.DepthBiasClamp!=-0.25f ||
        rs.SlopeScaledDepthBias!=1.75f || !rs.ScissorEnable || rs.ForcedSampleCount!=4) fail(__LINE__);
    DdiDepthStencil dstate{}; D3D10DDI_HDEPTHSTENCILSTATE dh{}; dh.pDrvPrivate=&dstate;
    DdiRasterizer rstate{}; D3D10DDI_HRASTERIZERSTATE rh{}; rh.pDrvPrivate=&rstate;
    if (table.pfnCalcPrivateDepthStencilStateSize(h,&depth)!=sizeof(dstate) ||
        table.pfnCalcPrivateRasterizerStateSize(h,&raster)!=sizeof(rstate)) fail(__LINE__);
    table.pfnCreateDepthStencilState(h,&depth,dh,{});
    table.pfnSetDepthStencilState(h,{},0xa7); table.pfnDestroyDepthStencilState(h,dh);
    table.pfnCreateRasterizerState(h,&raster,rh,{});
    table.pfnSetRasterizerState(h,{}); table.pfnDestroyRasterizerState(h,rh);
    if (errors!=37 || dstate.object || rstate.object || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11_1_DDI_BLEND_DESC blend;
    std::memset(&blend,0xcc,sizeof(blend));
    blend.AlphaToCoverageEnable=TRUE; blend.IndependentBlendEnable=FALSE;
    blend.RenderTarget[0]={TRUE,FALSE,D3D10_DDI_BLEND_SRC_ALPHA,D3D10_DDI_BLEND_INV_SRC_ALPHA,
        D3D10_DDI_BLEND_OP_ADD,D3D10_DDI_BLEND_ONE,D3D10_DDI_BLEND_ZERO,
        D3D10_DDI_BLEND_OP_MAX,D3D11_1_DDI_LOGIC_OP_NOOP,0x5};
    D3D11_BLEND_DESC1 b{};
    if (convert_blend(blend,b)!=S_OK || !b.AlphaToCoverageEnable || b.IndependentBlendEnable) fail(__LINE__);
    // IndependentBlend=FALSE must ignore poisoned RT1..7 and replicate RT0.
    for (auto &rt:b.RenderTarget) if (rt.SrcBlend!=D3D11_BLEND_SRC_ALPHA ||
        rt.DestBlend!=D3D11_BLEND_INV_SRC_ALPHA || rt.BlendOpAlpha!=D3D11_BLEND_OP_MAX || rt.RenderTargetWriteMask!=5) fail(__LINE__);
    blend.IndependentBlendEnable=TRUE;
    for (auto &rt:blend.RenderTarget) rt=blend.RenderTarget[0];
    blend.RenderTarget[7].BlendEnable=FALSE; blend.RenderTarget[7].LogicOpEnable=TRUE;
    blend.RenderTarget[7].LogicOp=D3D11_1_DDI_LOGIC_OP_XOR; blend.RenderTarget[7].RenderTargetWriteMask=0xa;
    blend.RenderTarget[7].SrcBlend=static_cast<D3D10_DDI_BLEND>(0xcccccccc);
    if (convert_blend(blend,b)!=S_OK || b.RenderTarget[7].LogicOp!=D3D11_LOGIC_OP_XOR ||
        b.RenderTarget[7].RenderTargetWriteMask!=0xa || b.RenderTarget[0].RenderTargetWriteMask!=5) fail(__LINE__);
    blend.RenderTarget[7].BlendEnable=TRUE;
    if (convert_blend(blend,b)!=E_INVALIDARG || b.RenderTarget[7].BlendEnable) fail(__LINE__);
    blend.RenderTarget[7]=blend.RenderTarget[0];
    blend.RenderTarget[7].SrcBlend=D3D10_DDI_BLEND_ALPHA_FACTOR;
    if (convert_blend(blend,b)!=E_NOTIMPL) fail(__LINE__);
    DdiBlend bs{}; D3D10DDI_HBLENDSTATE bh{}; bh.pDrvPrivate=&bs;
    if (table.pfnCalcPrivateBlendStateSize(h,&blend)!=sizeof(bs)) fail(__LINE__);
    table.pfnCreateBlendState(h,&blend,bh,{});
    const FLOAT factors[4]={0.2f,0.4f,0.6f,0.8f};
    table.pfnSetBlendState(h,{},factors,0x55555555); table.pfnDestroyBlendState(h,bh);
    if (errors!=40 || bs.object || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11DDIARG_CREATERESOURCE resource{};
    D3D10DDI_MIPINFO mips[3]={{8,4,2,16,8,4},{4,2,1,8,4,2},{2,1,1,4,2,1}};
    resource.pMipInfoList=mips; resource.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D;
    resource.MipLevels=3; resource.ArraySize=1; resource.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    resource.Usage=D3D10_DDI_USAGE_STAGING; resource.MapFlags=D3D10_DDI_CPU_ACCESS_READ;
    resource.TextureLayout=static_cast<D3DWDDM2_0DDI_TEXTURE_LAYOUT>(0xcccccccc);
    ResourceDescription rd;
    if (convert_resource(resource,rd)!=S_OK || rd.texture3d.Width!=8 || rd.texture3d.Height!=4 ||
        rd.texture3d.Depth!=2 || rd.texture3d.CPUAccessFlags!=D3D11_CPU_ACCESS_READ) fail(__LINE__);
    unsigned payload=7;
    D3D10_DDIARG_SUBRESOURCE_UP initial[6]{};
    for (UINT i=0;i<6;++i) initial[i]={&payload,32+i,128+i};
    resource.pInitialDataUP=initial; resource.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    resource.ArraySize=2; resource.SampleDesc={1,0};
    if (convert_resource(resource,rd)!=S_OK || rd.initial.size()!=6 || rd.initial[5].SysMemPitch!=37 ||
        rd.initial[3].SysMemSlicePitch!=131 || rd.texture2d.ArraySize!=2) fail(__LINE__);
    resource.MipLevels=1; resource.ArraySize=6; resource.ResourceDimension=D3D10DDIRESOURCE_TEXTURECUBE;
    mips[0].TexelHeight=8;
    if (convert_resource(resource,rd)!=S_OK || !(rd.texture2d.MiscFlags&D3D11_RESOURCE_MISC_TEXTURECUBE) ||
        rd.texture2d.ArraySize!=6 || rd.initial.size()!=6) fail(__LINE__);
    resource.ArraySize=5;
    if (convert_resource(resource,rd)!=E_INVALIDARG || rd.texture2d.ArraySize!=6) fail(__LINE__);
    resource.ResourceDimension=D3D11DDIRESOURCE_BUFFEREX; resource.ArraySize=1;
    resource.Usage=D3D10_DDI_USAGE_DEFAULT; resource.MapFlags=0;
    resource.BindFlags=D3D11_DDI_BIND_UNORDERED_ACCESS|D3D10_DDI_BIND_SHADER_RESOURCE;
    resource.MiscFlags=D3D11_DDI_RESOURCE_MISC_BUFFER_STRUCTURED; resource.ByteStride=4;
    if (convert_resource(resource,rd)!=S_OK || rd.buffer.BindFlags!=(D3D11_BIND_UNORDERED_ACCESS|D3D11_BIND_SHADER_RESOURCE) ||
        rd.buffer.MiscFlags!=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED || rd.buffer.StructureByteStride!=4 ||
        rd.buffer.ByteWidth!=8 || rd.initial.size()!=1) fail(__LINE__);
    resource.BindFlags|=D3D10_DDI_BIND_PRESENT;
    if (convert_resource(resource,rd)!=E_NOTIMPL) fail(__LINE__);
    // BD-071, second instance: CreateResource may report E_OUTOFMEMORY, D3DDDIERR_DEVICEREMOVED or
    // DXGI_DDI_ERR_UNSUPPORTED, and nothing else. A video bind flag therefore reaches the engine, and
    // a flag outside the DDI is an unsupported request. E_NOTIMPL here used to cost the device.
    {
        D3D11DDIARG_CREATERESOURCE nv12{}; D3D10DDI_MIPINFO plane{1920,1088,1,1920,1088,1};
        nv12.pMipInfoList=&plane; nv12.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
        nv12.MipLevels=1; nv12.ArraySize=1; nv12.Format=DXGI_FORMAT_NV12;
        nv12.Usage=D3D10_DDI_USAGE_DEFAULT; nv12.SampleDesc={1,0};
        nv12.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D11_DDI_BIND_DECODER;
        ResourceDescription nv12out;
        if (convert_resource(nv12,nv12out)!=S_OK || nv12out.texture2d.Format!=DXGI_FORMAT_NV12 ||
            nv12out.texture2d.BindFlags!=(D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_DECODER)) fail(__LINE__);
        auto sharedArray=nv12;
        sharedArray.ArraySize=2;
        sharedArray.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
        EngineResourceDesc engineArray{};
        const char *whyArray=nullptr;
        if (!engine_layout_resource(sharedArray) ||
            convert_engine_resource(sharedArray,engineArray,nv12out,&whyArray)!=S_OK ||
            engineArray.texture.BindFlags!=(D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_DECODER)) fail(__LINE__);
        nv12.BindFlags=D3D11_DDI_BIND_VIDEO_ENCODER|D3D10_DDI_BIND_RENDER_TARGET;
        if (convert_resource(nv12,nv12out)!=S_OK ||
            nv12out.texture2d.BindFlags!=(D3D11_BIND_VIDEO_ENCODER|D3D11_BIND_RENDER_TARGET)) fail(__LINE__);
        // DISCARD_ON_PRESENT has no engine flag and asks for nothing: it is consumed.
        nv12.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
        nv12.MiscFlags=D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT;
        if (convert_resource(nv12,nv12out)!=S_OK || nv12out.texture2d.BindFlags!=D3D11_BIND_SHADER_RESOURCE ||
            nv12out.texture2d.MiscFlags) fail(__LINE__);
        // CAPTURE has no engine flag either, but it does ask for something: an output of the video
        // capture engine. Consuming it would create a resource that cannot serve the request, so the
        // request is refused instead, and the device survives the refusal (BD-071 review).
        nv12.MiscFlags=0; nv12.BindFlags=D3D11_DDI_BIND_CAPTURE|D3D10_DDI_BIND_SHADER_RESOURCE;
        if (convert_resource(nv12,nv12out)!=DXGI_DDI_ERR_UNSUPPORTED) fail(__LINE__);
        // A bind or misc flag this driver does not know is refused without losing the device.
        nv12.MiscFlags=0; nv12.BindFlags=0x40000000;
        if (convert_resource(nv12,nv12out)!=DXGI_DDI_ERR_UNSUPPORTED) fail(__LINE__);
        nv12.BindFlags=0; nv12.MiscFlags=D3DWDDM2_0DDI_RESOURCE_MISC_HW_PROTECTED;
        if (convert_resource(nv12,nv12out)!=DXGI_DDI_ERR_UNSUPPORTED) fail(__LINE__);
    }
    resource.BindFlags=0; resource.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
    if (convert_resource(resource,rd)!=E_NOTIMPL) fail(__LINE__);
    resource.MiscFlags=0; resource.MipLevels=UINT_MAX;
    if (convert_resource(resource,rd)!=E_INVALIDARG) fail(__LINE__);
    DdiResource robj{}; D3D10DDI_HRESOURCE rhandle{}; rhandle.pDrvPrivate=&robj;
    if (table.pfnCalcPrivateResourceSize(h,&resource)!=sizeof(robj)) fail(__LINE__);
    table.pfnCreateResource(h,&resource,rhandle,{}); table.pfnDestroyResource(h,rhandle);
    if (errors!=42 || robj.object || owner.runtime().domain.entered()) fail(__LINE__);
    // BD-223: a decoder buffer is host memory of this shell, with no engine buffer. This owner has no engine, so
    // every table entry here takes the lost-context path of enter_context; the three parts of the rule are pure
    // functions and are checked directly.
    {
        D3D10DDI_MIPINFO decBufMip{}; decBufMip.TexelWidth=4096; decBufMip.TexelHeight=1; decBufMip.TexelDepth=1;
        D3D11DDIARG_CREATERESOURCE decBuf{}; decBuf.pMipInfoList=&decBufMip;
        decBuf.ResourceDimension=D3D10DDIRESOURCE_BUFFER; decBuf.MipLevels=decBuf.ArraySize=1;
        decBuf.SampleDesc.Count=1; decBuf.Usage=D3D10_DDI_USAGE_DYNAMIC;
        decBuf.MapFlags=D3D10_DDI_CPU_ACCESS_WRITE; decBuf.BindFlags=D3D11_DDI_BIND_DECODER;
        auto decTex=decBuf; decTex.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
        auto plainBuf=decBuf; plainBuf.BindFlags=D3D10_DDI_BIND_VERTEX_BUFFER;
        auto bufferEx=decBuf; bufferEx.ResourceDimension=D3D11DDIRESOURCE_BUFFEREX;
#if AMDGPU_WDDM_LAB_FLAVOUR
        if (!host_decoder_buffer(decBuf)) fail(__LINE__);
        // What is not host memory, so that the check above can fail: a decoder texture is an engine image, and a
        // buffer without the decoder flag is an engine buffer. BUFFEREX is a buffer as well.
        if (host_decoder_buffer(decTex) || host_decoder_buffer(plainBuf) || !host_decoder_buffer(bufferEx))
            fail(__LINE__);
#else
        // Release flavour advertises zero decoder profiles and never allocates host memory for BIND_DECODER buffers.
        if (host_decoder_buffer(decBuf) || host_decoder_buffer(decTex) ||
            host_decoder_buffer(plainBuf) || host_decoder_buffer(bufferEx))
            fail(__LINE__);
#endif
        // The description of such a buffer still converts the ordinary way, and convert_resource adds no
        // RENDER_TARGET to a buffer.
        ResourceDescription decBufOut;
        if (convert_resource(decBuf,decBufOut)!=S_OK || decBufOut.buffer.ByteWidth!=4096u ||
            decBufOut.buffer.BindFlags!=UINT(D3D11_BIND_DECODER)) fail(__LINE__);
        // The block: zeroed, of the asked size, and the runtime's initial data copied over it.
        unsigned char *block=nullptr; UINT blockSize=99;
        if (make_host_decoder_bytes(4096,nullptr,&block,&blockSize)!=S_OK || !block || blockSize!=4096u ||
            block[0] || block[4095]) fail(__LINE__);
        DdiResource dbobj{}; dbobj.decoder_bytes=block; dbobj.decoder_bytes_size=blockSize;
        // The map answer is the block itself, with the size as both pitches, and it does not depend on the map
        // type: no GPU work can own host memory.
        const D3D10DDI_MAPPED_SUBRESOURCE dbmapped=host_decoder_map(dbobj);
        if (dbmapped.pData!=block || dbmapped.RowPitch!=4096u || dbmapped.DepthPitch!=4096u) fail(__LINE__);
        static_cast<unsigned char *>(dbmapped.pData)[7]=0xA5;
        if (host_decoder_map(dbobj).pData!=block || block[7]!=0xA5) fail(__LINE__);
        delete[] block;
        // A refusal leaves no partial resource: no block and no size. A buffer of no bytes is E_INVALIDARG, which
        // create_refusal then turns into the status that the CreateResource page permits.
        unsigned char sentinel=0;
        unsigned char *empty=&sentinel; UINT emptySize=99;
        if (make_host_decoder_bytes(0,nullptr,&empty,&emptySize)!=E_INVALIDARG || empty || emptySize) fail(__LINE__);
        // Initial data is copied, which is what makes the zeroed check above able to fail.
        static const unsigned char pattern[8]={1,2,3,4,5,6,7,8};
        D3D11_SUBRESOURCE_DATA initial{}; initial.pSysMem=pattern;
        unsigned char *copied=nullptr; UINT copiedSize=0;
        if (make_host_decoder_bytes(8,&initial,&copied,&copiedSize)!=S_OK || copiedSize!=8u ||
            memcmp(copied,pattern,8)!=0) fail(__LINE__);
        delete[] copied;
    }
    ID3D11Buffer *resolved=nullptr;
    if (resource_buffer({},resolved)!=S_OK || resolved) fail(__LINE__);
    if (resource_buffer(rhandle,resolved)!=E_INVALIDARG) fail(__LINE__);
    const UINT stride=20,offset=12,firstConstant=16,numConstants=32;
    table.pfnIaSetVertexBuffers(h,3,1,&rhandle,&stride,&offset);
    table.pfnIaSetIndexBuffer(h,{},DXGI_FORMAT_R16_UINT,6);
    table.pfnVsSetConstantBuffers(h,2,1,&rhandle,&firstConstant,&numConstants);
    table.pfnPsSetConstantBuffers(h,0,0,nullptr,nullptr,nullptr);
    table.pfnGsSetConstantBuffers(h,0,0,nullptr,nullptr,nullptr);
    table.pfnHsSetConstantBuffers(h,0,0,nullptr,nullptr,nullptr);
    table.pfnDsSetConstantBuffers(h,0,0,nullptr,nullptr,nullptr);
    table.pfnCsSetConstantBuffers(h,0,0,nullptr,nullptr,nullptr);
    if (errors!=50 || owner.runtime().domain.entered()) fail(__LINE__);
    D3D10_DDI_BOX box{4,5,1,24,13,3}; D3D11_BOX cb{}; bool empty=false; UINT cf=99;
    if (convert_copy_box(&box,cb,empty)!=S_OK || empty || cb.left!=4 || cb.back!=3 || cb.right!=24) fail(__LINE__);
    box.left=-1;
    if (convert_copy_box(&box,cb,empty)!=E_INVALIDARG || cb.left!=4) fail(__LINE__);
    box.left=box.right;
    if (convert_copy_box(&box,cb,empty)!=S_OK || !empty) fail(__LINE__);
    if (convert_copy_box(nullptr,cb,empty)!=S_OK || empty) fail(__LINE__);
    if (convert_copy_flags(D3D11_1DDI_COPY_DISCARD|D3D11_1DDI_COPY_TILEABLE,cf)!=S_OK || cf!=D3D11_COPY_DISCARD) fail(__LINE__);
    if (convert_copy_flags(D3D11_1DDI_COPY_NO_OVERWRITE,cf)!=S_OK || cf!=D3D11_COPY_NO_OVERWRITE) fail(__LINE__);
    if (convert_copy_flags(0x80000000,cf)!=E_INVALIDARG || cf!=D3D11_COPY_NO_OVERWRITE) fail(__LINE__);
    if (convert_copy_flags(D3D11_1DDI_COPY_DISCARD|D3D11_1DDI_COPY_NO_OVERWRITE,cf)!=E_INVALIDARG) fail(__LINE__);
    table.pfnResourceCopy(h,rhandle,rhandle);
    table.pfnResourceCopyRegion(h,rhandle,2,4,5,1,rhandle,1,&box,0);
    table.pfnResourceUpdateSubresourceUP(h,rhandle,1,nullptr,&payload,4,4,0);
    table.pfnResourceResolveSubresource(h,rhandle,0,rhandle,1,DXGI_FORMAT_R8G8B8A8_UNORM);
    if (errors!=54 || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11_MAP mt=D3D11_MAP_READ; UINT mf=0;
    const D3D10_DDI_MAP types[]={D3D10_DDI_MAP_READ,D3D10_DDI_MAP_WRITE,D3D10_DDI_MAP_READWRITE,
        D3D10_DDI_MAP_WRITE_DISCARD,D3D10_DDI_MAP_WRITE_NOOVERWRITE};
    const D3D11_MAP expectedTypes[]={D3D11_MAP_READ,D3D11_MAP_WRITE,D3D11_MAP_READ_WRITE,
        D3D11_MAP_WRITE_DISCARD,D3D11_MAP_WRITE_NO_OVERWRITE};
    for (unsigned i=0;i<5;++i) {
        if (convert_map(types[i],0,mt,mf)!=S_OK || mt!=expectedTypes[i] || mf) fail(__LINE__);
    }
    if (convert_map(D3D10_DDI_MAP_READ,D3D10_DDI_MAP_FLAG_DONOTWAIT,mt,mf)!=S_OK || mf!=D3D11_MAP_FLAG_DO_NOT_WAIT) fail(__LINE__);
    if (convert_map(static_cast<D3D10_DDI_MAP>(0),0,mt,mf)!=E_INVALIDARG || mt!=D3D11_MAP_READ || mf!=D3D11_MAP_FLAG_DO_NOT_WAIT) fail(__LINE__);
    if (convert_map(D3D10_DDI_MAP_READ,0x80000000,mt,mf)!=E_INVALIDARG) fail(__LINE__);
    const PFND3D10DDI_RESOURCEMAP mapEntries[]={table.pfnResourceMap,table.pfnStagingResourceMap,
        table.pfnDynamicIABufferMapNoOverwrite,table.pfnDynamicIABufferMapDiscard,
        table.pfnDynamicConstantBufferMapDiscard,table.pfnDynamicResourceMapDiscard};
    for (auto call:mapEntries) {
        D3D10DDI_MAPPED_SUBRESOURCE mapped{&payload,111,222};
        call(h,rhandle,2,D3D10_DDI_MAP_READ,0,&mapped);
        if (mapped.pData || mapped.RowPitch || mapped.DepthPitch) fail(__LINE__);
    }
    table.pfnResourceUnmap(h,rhandle,2); table.pfnStagingResourceUnmap(h,rhandle,2);
    table.pfnDynamicIABufferUnmap(h,rhandle,0); table.pfnDynamicConstantBufferUnmap(h,rhandle,0);
    table.pfnDynamicResourceUnmap(h,rhandle,0);
    table.pfnDefaultConstantBufferUpdateSubresourceUP(h,rhandle,0,nullptr,&payload,4,4,0);
    if (errors!=66 || owner.runtime().domain.entered()) fail(__LINE__);
    D3D10DDIARG_CREATERENDERTARGETVIEW rv{}; D3D11_RENDER_TARGET_VIEW_DESC1 rvout{};
    rv.Format=DXGI_FORMAT_R8G8B8A8_UNORM; rv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    rv.Tex2D={2,3,2};
    if (convert_rtv(rv,8,1,0,rvout)!=S_OK || rvout.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2DARRAY ||
        rvout.Texture2DArray.MipSlice!=2 || rvout.Texture2DArray.FirstArraySlice!=3 || rvout.Texture2DArray.ArraySize!=2) fail(__LINE__);
    if (convert_rtv(rv,8,4,0,rvout)!=E_INVALIDARG) fail(__LINE__);
    rv.Tex2D.MipSlice=0;
    if (convert_rtv(rv,8,4,0,rvout)!=S_OK || rvout.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY ||
        rvout.Texture2DMSArray.FirstArraySlice!=3 || rvout.Texture2DMSArray.ArraySize!=2) fail(__LINE__);
    rv.Tex2D={0,0,1};
    if (convert_rtv(rv,1,4,0,rvout)!=S_OK || rvout.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2DMS) fail(__LINE__);
    rv.ResourceDimension=D3D10DDIRESOURCE_TEXTURECUBE; rv.TexCube={1,6,6};
    if (convert_rtv(rv,12,1,0,rvout)!=S_OK || rvout.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2DARRAY ||
        rvout.Texture2DArray.FirstArraySlice!=6 || rvout.Texture2DArray.ArraySize!=6) fail(__LINE__);
    rv.TexCube.FirstArraySlice=UINT_MAX;
    if (convert_rtv(rv,12,1,0,rvout)!=E_INVALIDARG || rvout.Texture2DArray.FirstArraySlice!=6) fail(__LINE__);
    rv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D; rv.Tex3D={2,3,4};
    if (convert_rtv(rv,1,1,0,rvout)!=S_OK || rvout.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE3D ||
        rvout.Texture3D.FirstWSlice!=3 || rvout.Texture3D.WSize!=4) fail(__LINE__);
    rv.ResourceDimension=D3D10DDIRESOURCE_BUFFER; rv.Buffer.FirstElement=7; rv.Buffer.NumElements=11;
    if (convert_rtv(rv,1,1,0,rvout)!=S_OK || rvout.Buffer.FirstElement!=7 || rvout.Buffer.NumElements!=11) fail(__LINE__);
    rv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE1D; rv.Tex1D={3,0,1};
    if (convert_rtv(rv,1,1,0,rvout)!=S_OK || rvout.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE1D || rvout.Texture1D.MipSlice!=3) fail(__LINE__);
    DdiRenderTargetView rt{}; D3D10DDI_HRENDERTARGETVIEW rth{}; rth.pDrvPrivate=&rt;
    if (table.pfnCalcPrivateRenderTargetViewSize(h,&rv)!=sizeof(rt)) fail(__LINE__);
    table.pfnCreateRenderTargetView(h,&rv,rth,{});
    FLOAT clearColor[4]={0.1f,0.2f,0.3f,0.4f};
    table.pfnClearRenderTargetView(h,rth,clearColor); table.pfnDestroyRenderTargetView(h,rth);
    if (errors!=69 || rt.object || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11DDIARG_CREATEDEPTHSTENCILVIEW dv{}; D3D11_DEPTH_STENCIL_VIEW_DESC dvout{};
    dv.Format=DXGI_FORMAT_D24_UNORM_S8_UINT; dv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    dv.Tex2D={0,2,3}; dv.Flags=D3D11_DDI_CREATE_DSV_READ_ONLY_DEPTH|D3D11_DDI_CREATE_DSV_READ_ONLY_STENCIL;
    if (convert_dsv(dv,8,4,dvout)!=S_OK || dvout.ViewDimension!=D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY ||
        dvout.Flags!=(D3D11_DSV_READ_ONLY_DEPTH|D3D11_DSV_READ_ONLY_STENCIL) ||
        dvout.Texture2DMSArray.FirstArraySlice!=2 || dvout.Texture2DMSArray.ArraySize!=3) fail(__LINE__);
    dv.Flags=D3D11_DDI_CREATE_DSV_READ_ONLY_STENCIL; dv.Tex2D={2,0,1};
    if (convert_dsv(dv,1,1,dvout)!=S_OK || dvout.ViewDimension!=D3D11_DSV_DIMENSION_TEXTURE2D ||
        dvout.Flags!=D3D11_DSV_READ_ONLY_STENCIL || dvout.Texture2D.MipSlice!=2) fail(__LINE__);
    if (convert_dsv(dv,1,4,dvout)!=E_INVALIDARG || dvout.Texture2D.MipSlice!=2) fail(__LINE__);
    dv.Flags=0x80000000;
    if (convert_dsv(dv,1,1,dvout)!=E_INVALIDARG) fail(__LINE__);
    dv.Flags=D3D11_DDI_CREATE_DSV_READ_ONLY_DEPTH; dv.ResourceDimension=D3D10DDIRESOURCE_TEXTURECUBE; dv.TexCube={1,6,6};
    if (convert_dsv(dv,12,1,dvout)!=S_OK || dvout.ViewDimension!=D3D11_DSV_DIMENSION_TEXTURE2DARRAY ||
        dvout.Texture2DArray.FirstArraySlice!=6 || dvout.Flags!=D3D11_DSV_READ_ONLY_DEPTH) fail(__LINE__);
    dv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE1D; dv.Tex1D={1,3,2};
    if (convert_dsv(dv,8,1,dvout)!=S_OK || dvout.ViewDimension!=D3D11_DSV_DIMENSION_TEXTURE1DARRAY ||
        dvout.Texture1DArray.MipSlice!=1 || dvout.Texture1DArray.ArraySize!=2) fail(__LINE__);
    dv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D;
    if (convert_dsv(dv,1,1,dvout)!=E_INVALIDARG) fail(__LINE__);
    DdiDepthStencilView depthView{}; D3D10DDI_HDEPTHSTENCILVIEW dvh{}; dvh.pDrvPrivate=&depthView;
    if (table.pfnCalcPrivateDepthStencilViewSize(h,&dv)!=sizeof(depthView)) fail(__LINE__);
    table.pfnCreateDepthStencilView(h,&dv,dvh,{});
    table.pfnClearDepthStencilView(h,dvh,D3D10_DDI_CLEAR_STENCIL,0.25f,0xa7);
    table.pfnDestroyDepthStencilView(h,dvh);
    if (errors!=72 || depthView.object || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW uv{}; D3D11_UNORDERED_ACCESS_VIEW_DESC1 uvout{};
    uv.ResourceDimension=D3D11DDIRESOURCE_BUFFEREX; uv.Format=DXGI_FORMAT_UNKNOWN;
    uv.Buffer={5,17,D3D11_DDI_BUFFER_UAV_FLAG_COUNTER};
    if (convert_uav(uv,1,1,0,uvout)!=S_OK || uvout.Buffer.FirstElement!=5 || uvout.Buffer.NumElements!=17 || uvout.Buffer.Flags!=D3D11_BUFFER_UAV_FLAG_COUNTER) fail(__LINE__);
    uv.Buffer.Flags=D3D11_DDI_BUFFER_UAV_FLAG_APPEND;
    if (convert_uav(uv,1,1,0,uvout)!=S_OK || uvout.Buffer.Flags!=D3D11_BUFFER_UAV_FLAG_APPEND) fail(__LINE__);
    uv.Buffer.Flags|=D3D11_DDI_BUFFER_UAV_FLAG_RAW;
    if (convert_uav(uv,1,1,0,uvout)!=E_INVALIDARG || uvout.Buffer.Flags!=D3D11_BUFFER_UAV_FLAG_APPEND) fail(__LINE__);
    uv.Buffer.Flags=D3D11_DDI_BUFFER_UAV_FLAG_RAW;
    if (convert_uav(uv,1,1,0,uvout)!=S_OK || uvout.Buffer.Flags!=D3D11_BUFFER_UAV_FLAG_RAW) fail(__LINE__);
    uv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; uv.Format=DXGI_FORMAT_R32_UINT; uv.Tex2D={2,3,2};
    if (convert_uav(uv,8,1,0,uvout)!=S_OK || uvout.ViewDimension!=D3D11_UAV_DIMENSION_TEXTURE2DARRAY ||
        uvout.Texture2DArray.MipSlice!=2 || uvout.Texture2DArray.FirstArraySlice!=3 || uvout.Texture2DArray.ArraySize!=2) fail(__LINE__);
    if (convert_uav(uv,8,4,0,uvout)!=E_INVALIDARG) fail(__LINE__);
    uv.Tex2D.FirstArraySlice=UINT_MAX;
    if (convert_uav(uv,8,1,0,uvout)!=E_INVALIDARG) fail(__LINE__);
    uv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D; uv.Tex3D={1,2,7};
    if (convert_uav(uv,1,1,0,uvout)!=S_OK || uvout.Texture3D.FirstWSlice!=2 || uvout.Texture3D.WSize!=7) fail(__LINE__);
    uv.ResourceDimension=D3D10DDIRESOURCE_TEXTURECUBE;
    if (convert_uav(uv,6,1,0,uvout)!=E_INVALIDARG) fail(__LINE__);
    DdiUnorderedAccessView uview{}; D3D11DDI_HUNORDEREDACCESSVIEW uvh{}; uvh.pDrvPrivate=&uview;
    if (table.pfnCalcPrivateUnorderedAccessViewSize(h,&uv)!=sizeof(uview)) fail(__LINE__);
    table.pfnCreateUnorderedAccessView(h,&uv,uvh,{});
    const UINT uintClear[4]={1,2,3,4},keepCounter=UINT_MAX;
    table.pfnClearUnorderedAccessViewUint(h,uvh,uintClear);
    table.pfnClearUnorderedAccessViewFloat(h,uvh,clearColor);
    table.pfnCsSetUnorderedAccessViews(h,3,1,&uvh,&keepCounter);
    table.pfnCopyStructureCount(h,rhandle,12,uvh);
    table.pfnDestroyUnorderedAccessView(h,uvh);
    if (errors!=78 || uview.object || owner.runtime().domain.entered()) fail(__LINE__);
    OutputBindings ob;
    // Opaque interface identity tokens: preparation must not call COM or take
    // ownership. Only the later engine setter can retain the actual objects.
    int identity[3]{};
    DdiRenderTargetView ort{reinterpret_cast<ID3D11RenderTargetView *>(&identity[0])};
    DdiDepthStencilView ods{reinterpret_cast<ID3D11DepthStencilView *>(&identity[1])};
    DdiUnorderedAccessView ouv{reinterpret_cast<ID3D11UnorderedAccessView *>(&identity[2])};
    D3D10DDI_HRENDERTARGETVIEW orts[2]{}; orts[0].pDrvPrivate=&ort;
    D3D10DDI_HDEPTHSTENCILVIEW od{}; od.pDrvPrivate=&ods;
    D3D11DDI_HUNORDEREDACCESSVIEW ous[2]{}; ous[0].pDrvPrivate=&ouv;
    const UINT counts[2]={17,UINT_MAX};
    if (prepare_output_bindings(orts,2,6,od,ous,counts,5,2,5,1,64,ob)!=S_OK ||
        ob.rtvs[0]!=ort.object || ob.rtvs[1] || ob.dsv!=ods.object || ob.uavFirst!=5 || ob.uavCount!=2 ||
        !ob.hasCounters || ob.uavs[0]!=ouv.object || ob.uavs[1] || ob.counters[0]!=17 || ob.counters[1]!=UINT_MAX) fail(__LINE__);
    // RTV-only call clears prior UAVs via OMSetRenderTargets (uavCount == 0) without zero-filling uavs/counters.
    if (prepare_output_bindings(orts,2,0,{},nullptr,nullptr,0,0,0,0,8,ob)!=S_OK || ob.uavFirst!=2 ||
        ob.uavCount!=0 || ob.hasCounters || ob.dsv || ob.uavs[0]!=ouv.object || ob.counters[0]!=17) fail(__LINE__);
    if (prepare_output_bindings(orts,2,UINT_MAX,{},nullptr,nullptr,0,0,0,0,8,ob)!=E_INVALIDARG || ob.uavCount!=0 || ob.numRtvs!=2) fail(__LINE__);
    if (prepare_output_bindings(orts,2,0,{},ous,counts,1,2,0,0,8,ob)!=E_INVALIDARG) fail(__LINE__);
    if (prepare_output_bindings(nullptr,0,0,{},ous,counts,63,2,0,0,64,ob)!=E_INVALIDARG) fail(__LINE__);
    if (prepare_output_bindings(nullptr,0,0,{},ous,nullptr,63,1,63,1,64,ob)!=S_OK || ob.uavFirst!=63 ||
        ob.uavCount!=1 || ob.hasCounters || ob.uavs[0]!=ouv.object || ob.counters[0]!=UINT_MAX) fail(__LINE__);
    table.pfnSetRenderTargets(h,orts,2,6,od,ous,counts,5,2,5,1);
    if (errors!=79 || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11DDIARG_CREATESHADERRESOURCEVIEW sv{}; D3D11_SHADER_RESOURCE_VIEW_DESC1 svout{};
    sv.ResourceDimension=D3D10DDIRESOURCE_TEXTURECUBE; sv.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    sv.TexCube={2,3,6,2};
    if (convert_srv(sv,24,1,0,svout)!=S_OK || svout.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURECUBEARRAY ||
        svout.TextureCubeArray.First2DArrayFace!=6 || svout.TextureCubeArray.NumCubes!=2 || svout.TextureCubeArray.MipLevels!=3) fail(__LINE__);
    sv.TexCube.NumCubes=UINT_MAX;
    if (convert_srv(sv,24,1,0,svout)!=E_INVALIDARG || svout.TextureCubeArray.NumCubes!=2) fail(__LINE__);
    sv.TexCube={0,1,1,2};
    if (convert_srv(sv,24,1,0,svout)!=S_OK || svout.TextureCubeArray.First2DArrayFace!=1 || svout.TextureCubeArray.NumCubes!=2) fail(__LINE__);
    sv.TexCube={0,1,19,1};
    if (convert_srv(sv,24,1,0,svout)!=E_INVALIDARG) fail(__LINE__);
    sv.TexCube={1,UINT_MAX,0,1};
    if (convert_srv(sv,6,1,0,svout)!=S_OK || svout.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURECUBE || svout.TextureCube.MipLevels!=UINT_MAX) fail(__LINE__);
    sv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; sv.Tex2D={0,2,1,3};
    if (convert_srv(sv,8,4,0,svout)!=S_OK || svout.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY ||
        svout.Texture2DMSArray.FirstArraySlice!=2 || svout.Texture2DMSArray.ArraySize!=3) fail(__LINE__);
    sv.Tex2D={2,1,4,3};
    if (convert_srv(sv,8,1,0,svout)!=S_OK || svout.Texture2DArray.MostDetailedMip!=2 || svout.Texture2DArray.MipLevels!=4) fail(__LINE__);
    if (convert_srv(sv,8,4,0,svout)!=E_INVALIDARG) fail(__LINE__);
    sv.ResourceDimension=D3D11DDIRESOURCE_BUFFEREX; sv.BufferEx.FirstElement=7; sv.BufferEx.NumElements=19; sv.BufferEx.Flags=D3D11_DDI_BUFFEREX_SRV_FLAG_RAW;
    if (convert_srv(sv,1,1,0,svout)!=S_OK || svout.BufferEx.FirstElement!=7 || svout.BufferEx.NumElements!=19 || svout.BufferEx.Flags!=D3D11_BUFFEREX_SRV_FLAG_RAW) fail(__LINE__);
    sv.BufferEx.Flags=0x80000000;
    if (convert_srv(sv,1,1,0,svout)!=E_INVALIDARG) fail(__LINE__);
    DdiShaderResourceView sview{}; D3D10DDI_HSHADERRESOURCEVIEW svh{}; svh.pDrvPrivate=&sview;
    if (table.pfnCalcPrivateShaderResourceViewSize(h,&sv)!=sizeof(sview)) fail(__LINE__);
    table.pfnCreateShaderResourceView(h,&sv,svh,{});
    table.pfnVsSetShaderResources(h,127,1,&svh); table.pfnPsSetShaderResources(h,0,0,nullptr);
    table.pfnGsSetShaderResources(h,0,0,nullptr); table.pfnHsSetShaderResources(h,0,0,nullptr);
    table.pfnDsSetShaderResources(h,0,0,nullptr); table.pfnCsSetShaderResources(h,0,0,nullptr);
    // GenMips allows E_FAIL and E_INVALIDARG next to device removal. It is not a check-type entry, so
    // a lost context reports the device as lost, which is what this owner without an engine is.
    table.pfnGenMips(h,svh);
    table.pfnDestroyShaderResourceView(h,svh);
    if (errors!=88 || sview.object || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11_BUFFER_DESC indirectDesc{}; indirectDesc.ByteWidth=64;
    indirectDesc.MiscFlags=D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    if (!valid_indirect_arguments(indirectDesc,44,sizeof(D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS)) ||
        valid_indirect_arguments(indirectDesc,48,sizeof(D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS)) ||
        valid_indirect_arguments(indirectDesc,3,12) || valid_indirect_arguments(indirectDesc,UINT_MAX,12) ||
        valid_indirect_arguments(indirectDesc,0,0)) fail(__LINE__);
    indirectDesc.MiscFlags=0;
    if (valid_indirect_arguments(indirectDesc,0,12)) fail(__LINE__);
    table.pfnDrawInstancedIndirect(h,rhandle,16);
    table.pfnDrawIndexedInstancedIndirect(h,rhandle,20);
    table.pfnDispatchIndirect(h,rhandle,12);
    if (errors!=91 || owner.runtime().domain.entered()) fail(__LINE__);
    if (table.pfnFlush(h,0) || table.pfnFlush(h,D3D11_1DDI_FLUSH_UNLESS_NO_COMMANDS)) fail(__LINE__);
    if (errors!=93 || owner.runtime().domain.entered()) fail(__LINE__);
    if (table.pfnFlush({},0)) fail(__LINE__);
    D3D10DDI_MAPPED_SUBRESOURCE noOverwrite{&payload,11,22};
    table.pfnDynamicConstantBufferMapNoOverwrite(h,rhandle,0,D3D10_DDI_MAP_WRITE_NOOVERWRITE,0,&noOverwrite);
    if (errors!=94 || noOverwrite.pData || noOverwrite.RowPitch || noOverwrite.DepthPitch || owner.runtime().domain.entered()) fail(__LINE__);
    if (convert_format_support(D3D11_FORMAT_SUPPORT_BLENDABLE,0)) fail(__LINE__);
    const UINT fs=convert_format_support(D3D11_FORMAT_SUPPORT_RENDER_TARGET|D3D11_FORMAT_SUPPORT_BLENDABLE|
        D3D11_FORMAT_SUPPORT_SHADER_SAMPLE|D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER|D3D11_FORMAT_SUPPORT_BUFFER,
        D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE|D3D11_FORMAT_SUPPORT2_OUTPUT_MERGER_LOGIC_OP);
    const UINT expectedSupport=D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET|D3D10_DDI_FORMAT_SUPPORT_BLENDABLE|
        D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE|D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER|
        D3D11_1DDI_FORMAT_SUPPORT_BUFFER|D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES|D3D11_1DDI_FORMAT_SUPPORT_OUTPUT_MERGER_LOGIC_OP;
    if (fs!=expectedSupport || convert_format_support(0,0)) fail(__LINE__);
    // No optional display/video support merely because the engine reports it.
    if (convert_format_support(D3D11_FORMAT_SUPPORT_DISPLAY,0)) fail(__LINE__);
    // BD-450: D3D11.1 CheckFormatSupport must never leak WDDM 2.0 UAV_READS (0x20000);
    // WDDM 2.0+ CheckFormatSupport sets UAV_READS iff DXVK reports UAV_TYPED_LOAD.
    static_assert(D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS==0x00020000u);
    if (convert_format_support(0,D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD)) fail(__LINE__);
    if (convert_format_support(0,D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD|D3D11_FORMAT_SUPPORT2_TILED)) fail(__LINE__);
    if (convert_format_support(D3D11_FORMAT_SUPPORT_RENDER_TARGET|D3D11_FORMAT_SUPPORT_BLENDABLE|
            D3D11_FORMAT_SUPPORT_SHADER_SAMPLE|D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER|D3D11_FORMAT_SUPPORT_BUFFER,
            D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE|D3D11_FORMAT_SUPPORT2_OUTPUT_MERGER_LOGIC_OP|
            D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD|D3D11_FORMAT_SUPPORT2_TILED)!=expectedSupport) fail(__LINE__);
    if (convert_format_support_wddm2_0(0,D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD)!=D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS) fail(__LINE__);
    if (convert_format_support_wddm2_0(D3D11_FORMAT_SUPPORT_RENDER_TARGET|D3D11_FORMAT_SUPPORT_BLENDABLE|
            D3D11_FORMAT_SUPPORT_SHADER_SAMPLE|D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER|D3D11_FORMAT_SUPPORT_BUFFER,
            D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE|D3D11_FORMAT_SUPPORT2_OUTPUT_MERGER_LOGIC_OP|
            D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD)!=(expectedSupport|D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS)) fail(__LINE__);
    if (convert_format_support_wddm2_0(0,0) || convert_format_support_wddm2_0(0,D3D11_FORMAT_SUPPORT2_TILED)) fail(__LINE__);
    if (convert_format_support_wddm2_0(D3D11_FORMAT_SUPPORT_RENDER_TARGET|D3D11_FORMAT_SUPPORT_BLENDABLE|
            D3D11_FORMAT_SUPPORT_SHADER_SAMPLE|D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER|D3D11_FORMAT_SUPPORT_BUFFER,
            D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE|D3D11_FORMAT_SUPPORT2_OUTPUT_MERGER_LOGIC_OP)!=expectedSupport) fail(__LINE__);
    if (constrain_format_support(DXGI_FORMAT_R8G8B8A8_UNORM,D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS)!=
            D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS) fail(__LINE__);
    UINT supportOutput=UINT_MAX;
    // The two check-type answers: CheckFormatSupport allows E_FAIL and E_INVALIDARG,
    // CheckMultisampleQualityLevels allows E_INVALIDARG alone. Neither may report device removal.
    allowedError=E_FAIL;
    table.pfnCheckFormatSupport(h,DXGI_FORMAT_R8G8B8A8_UNORM,&supportOutput);
    if (supportOutput) fail(__LINE__);
    supportOutput=UINT_MAX;
    allowedError=E_INVALIDARG;
    table.pfnCheckMultisampleQualityLevels(h,DXGI_FORMAT_R8G8B8A8_UNORM,4,&supportOutput);
    allowedError=D3DDDIERR_DEVICEREMOVED;
    if (supportOutput || errors!=96 || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11_BUFFER_DESC soDesc{}; soDesc.ByteWidth=128; soDesc.BindFlags=D3D11_BIND_STREAM_OUTPUT;
    if (!valid_stream_output_buffer(soDesc,UINT_MAX) || !valid_stream_output_buffer(soDesc,0) ||
        !valid_stream_output_buffer(soDesc,128) || valid_stream_output_buffer(soDesc,132) ||
        valid_stream_output_buffer(soDesc,3)) fail(__LINE__);
    soDesc.BindFlags=D3D11_BIND_VERTEX_BUFFER;
    if (valid_stream_output_buffer(soDesc,UINT_MAX)) fail(__LINE__);
    const UINT append=UINT_MAX;
    table.pfnSoSetTargets(h,1,3,&rhandle,&append);
    table.pfnSoSetTargets(h,0,4,nullptr,nullptr);
    if (errors!=98 || owner.runtime().domain.entered()) fail(__LINE__);
    UINT queried=0;
    if (query_subresources_idle(6,[&](UINT i) { ++queried; return i==5 ? S_FALSE : S_OK; })!=S_FALSE || queried!=6) fail(__LINE__);
    queried=0;
    if (query_subresources_idle(6,[&](UINT i) { ++queried; return i==2 ? E_FAIL : S_OK; })!=E_FAIL || queried!=3) fail(__LINE__);
    queried=0;
    if (query_subresources_idle(6,[&](UINT) { ++queried; return S_OK; })!=S_OK || queried!=6) fail(__LINE__);
    if (query_subresources_idle(0,[](UINT) { return S_OK; })!=E_INVALIDARG) fail(__LINE__);
    if (!table.pfnResourceIsStagingBusy(h,rhandle) || !table.pfnResourceIsStagingBusy({},{})) fail(__LINE__);
    table.pfnSetResourceMinLOD(h,rhandle,1.5f);
    if (errors!=100 || owner.runtime().domain.entered()) fail(__LINE__);
    DdiDeviceHandle retiring{new DeviceOwner};
    DeviceOwner *retained=retiring.owner; expected=retained;
    retained->runtime().UMCallbacks.pfnSetErrorCb=error;
    retained->runtime().present_context=&payload;
    retained->runtime().KTCallbacks.pfnDestroyContextCb=fail_retire;
    if (retire_device_handle(retiring)!=E_FAIL || retiring.owner!=retained ||
        !retained->has_live_objects() || retained->runtime().domain.entered() || errors!=101) fail(__LINE__);
    retained->runtime().KTCallbacks.pfnDestroyContextCb=pass_retire;
    if (retire_device_handle(retiring)!=S_OK || retiring.owner || retire_device_handle(retiring)!=S_OK) fail(__LINE__);
    DdiDeviceHandle emptyDevice{new DeviceOwner}; D3D10DDI_HDEVICE destroyHandle{}; destroyHandle.pDrvPrivate=&emptyDevice;
    table.pfnDestroyDevice(destroyHandle);
    if (emptyDevice.owner) fail(__LINE__);
    table.pfnDestroyDevice(destroyHandle); table.pfnDestroyDevice({});
    expected=&owner;
    D3D11_QUERY_DESC queryDesc{}; bool predicate=false;
    D3D10DDIARG_CREATEQUERY queryArgs{D3D10DDI_QUERY_EVENT,0};
    if (convert_query(queryArgs,queryDesc,predicate)!=S_OK || queryDesc.Query!=D3D11_QUERY_EVENT || predicate) fail(__LINE__);
    queryArgs.Query=D3D11DDI_QUERY_PIPELINESTATS;
    if (convert_query(queryArgs,queryDesc,predicate)!=S_OK || queryDesc.Query!=D3D11_QUERY_PIPELINE_STATISTICS) fail(__LINE__);
    queryArgs.Query=D3D10DDI_QUERY_PIPELINESTATS;
    if (convert_query(queryArgs,queryDesc,predicate)!=S_OK || queryDesc.Query!=D3D11_QUERY_PIPELINE_STATISTICS) fail(__LINE__);
    queryArgs.Query=D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM3;
    if (convert_query(queryArgs,queryDesc,predicate)!=S_OK || !predicate || queryDesc.Query!=D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM3) fail(__LINE__);
    queryArgs.Query=D3D10DDI_QUERY_OCCLUSIONPREDICATE; queryArgs.MiscFlags=D3D10DDI_QUERY_MISCFLAG_PREDICATEHINT;
    if (convert_query(queryArgs,queryDesc,predicate)!=S_OK || !predicate || queryDesc.MiscFlags!=D3D11_QUERY_MISC_PREDICATEHINT) fail(__LINE__);
    queryArgs.Query=D3D10DDI_QUERY_TIMESTAMP;
    if (convert_query(queryArgs,queryDesc,predicate)!=E_INVALIDARG) fail(__LINE__);
    queryArgs.MiscFlags=2;
    if (convert_query(queryArgs,queryDesc,predicate)!=E_INVALIDARG) fail(__LINE__);
    queryArgs.Query=D3D10DDI_COUNTER_GPU_IDLE; queryArgs.MiscFlags=0;
    if (convert_query(queryArgs,queryDesc,predicate)!=E_NOTIMPL) fail(__LINE__);
    if (query_ddi_status(S_FALSE)!=DXGI_DDI_ERR_WASSTILLDRAWING || query_ddi_status(S_OK)!=S_OK || query_ddi_status(E_FAIL)!=E_FAIL) fail(__LINE__);
    DdiQuery queryStorage{}; D3D10DDI_HQUERY queryHandle{}; queryHandle.pDrvPrivate=&queryStorage;
    if (table.pfnCalcPrivateQuerySize(h,&queryArgs)!=sizeof(DdiQuery)) fail(__LINE__);
    table.pfnCreateQuery(h,&queryArgs,queryHandle,{});
    table.pfnQueryBegin(h,queryHandle); table.pfnQueryEnd(h,queryHandle);
    UINT queryResult=0x12345678;
    auto pendingRead=[](void *p,UINT) { *static_cast<UINT *>(p)=0; return S_FALSE; };
    if (read_query_result(&queryResult,sizeof(queryResult),pendingRead)!=S_FALSE || queryResult!=0x12345678) fail(__LINE__);
    auto readyRead=[](void *p,UINT) { *static_cast<UINT *>(p)=42; return S_OK; };
    if (read_query_result(&queryResult,sizeof(queryResult),readyRead)!=S_OK || queryResult!=42) fail(__LINE__);
    queryResult=0x12345678;
    table.pfnQueryGetData(h,queryHandle,&queryResult,sizeof(queryResult),0);
    table.pfnSetPredication(h,queryHandle,TRUE); table.pfnDestroyQuery(h,queryHandle);
    if (errors!=107 || queryStorage.object || queryStorage.predicate || queryResult!=0x12345678 || owner.runtime().domain.entered()) fail(__LINE__);
    D3D11DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY declarations[2]{};
    std::memset(declarations,0xCD,sizeof(declarations));
    declarations[0].Stream=2; declarations[0].OutputSlot=3; declarations[0].RegisterIndex=7; declarations[0].RegisterMask=6;
    declarations[1].Stream=0; declarations[1].OutputSlot=0; declarations[1].RegisterIndex=UINT_MAX; declarations[1].RegisterMask=15;
    UINT strides[4]{16,32,48,64};
    D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT soArgs{};
    soArgs.pOutputStreamDecl=declarations; soArgs.NumEntries=2;
    soArgs.BufferStridesInBytes=strides; soArgs.NumStrides=4; soArgs.RasterizedStream=D3D11_SO_NO_RASTERIZED_STREAM;
    std::vector<BC250_DXVK_SO_ENTRY> soEntries;
    if (copy_stream_output(soArgs,soEntries)!=S_OK || soEntries.size()!=2 || soEntries[0].Stream!=2 ||
        soEntries[0].OutputSlot!=3 || soEntries[0].RegisterIndex!=7 || soEntries[0].RegisterMask!=6 ||
        soEntries[1].RegisterIndex!=UINT_MAX || soEntries[1].RegisterMask!=15) fail(__LINE__);
    soArgs.pOutputStreamDecl=nullptr;
    if (copy_stream_output(soArgs,soEntries)!=E_INVALIDARG) fail(__LINE__);
    soArgs.pOutputStreamDecl=declarations; soArgs.NumStrides=5;
    if (copy_stream_output(soArgs,soEntries)!=E_INVALIDARG) fail(__LINE__);
    soArgs.NumStrides=4; soArgs.RasterizedStream=4;
    if (copy_stream_output(soArgs,soEntries)!=E_INVALIDARG) fail(__LINE__);
    soArgs.RasterizedStream=0; declarations[0].RegisterMask=16;
    if (copy_stream_output(soArgs,soEntries)!=E_INVALIDARG) fail(__LINE__);
    declarations[0].RegisterMask=6;
    DdiShader soShader{}; D3D10DDI_HSHADER soHandle{}; soHandle.pDrvPrivate=&soShader;
    D3D11_1DDIARG_STAGE_IO_SIGNATURES soSignatures{};
    if (table.pfnCalcPrivateGeometryShaderWithStreamOutput(h,&soArgs,&soSignatures)!=sizeof(DdiShader)) fail(__LINE__);
    table.pfnCreateGeometryShaderWithStreamOutput(h,&soArgs,soHandle,{},&soSignatures);
    if (errors!=108 || soShader.object || soShader.stage!=ShaderStage::geometry || owner.runtime().domain.entered()) fail(__LINE__);
    D3DDDI_DEVICECALLBACKS creationCallbacks{};
    creationCallbacks.pfnCreateContextVirtualCb=creation_context; creationCallbacks.pfnDestroyContextCb=creation_destroy;
    creationCallbacks.pfnDestroySynchronizationObjectCb=creation_sync;
    D3D10DDI_CORELAYER_DEVICECALLBACKS creationUm{}; creationUm.pfnSetErrorCb=unexpected_creation_error;
    DXGI_DDI_BASE_CALLBACKS creationDxgi{};
    D3D11_1DDI_DEVICEFUNCS unchangedTable{};
    std::memset(&unchangedTable,0xA5,sizeof(unchangedTable));
    const auto originalTable=unchangedTable;
    DXGI1_2_DDI_BASE_FUNCTIONS unchangedDxgi{};
    std::memset(&unchangedDxgi,0xA5,sizeof(unchangedDxgi));
    const auto originalDxgi=unchangedDxgi;
    DdiDeviceHandle newHandle{},failedCleanup{};
    D3D10DDIARG_CREATEDEVICE createArgs{}; createArgs.Interface=D3D11_1_DDI_INTERFACE_VERSION;
    createArgs.Version=UINT(D3D11_1_DDI_BUILD_VERSION)<<16;
    createArgs.Flags=UINT(D3D11DDI_3DPIPELINELEVEL_11_0)<<D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT;
    createArgs.hDrvDevice.pDrvPrivate=&newHandle; createArgs.p11_1DeviceFuncs=&unchangedTable;
    createArgs.hRTDevice.handle=reinterpret_cast<decltype(createArgs.hRTDevice.handle)>(&createIdentity);
    createArgs.pKTCallbacks=&creationCallbacks; createArgs.pUMCallbacks=&creationUm;
    createArgs.DXGIBaseDDI.pDXGIBaseCallbacks=&creationDxgi;
    createArgs.DXGIBaseDDI.pDXGIDDIBaseFunctions3=&unchangedDxgi;
    BC250_DXVK_ENGINE_FUNCS createFuncs{}; createFuncs.CreateDevice=no_engine;
    BC250_DXVK_SHELL_SERVICES createServices{};
    AdapterCaps advertised{}; advertised.maximum=D3D_FEATURE_LEVEL_11_0;
    advertised.compute.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x=TRUE;
    auto attemptCreate=[&]() { return create_render_device(createArgs,1,no_instance,createFuncs,D3D_FEATURE_LEVEL_11_0,createServices,failedCleanup,advertised); };
    createArgs.DXGIBaseDDI.pDXGIDDIBaseFunctions3=nullptr;
    if(attemptCreate()!=E_INVALIDARG || createCount || destroyCount) fail(__LINE__);
    createArgs.DXGIBaseDDI.pDXGIDDIBaseFunctions3=&unchangedDxgi;
    advertised.maximum=D3D_FEATURE_LEVEL_10_0;
    if(attemptCreate()!=E_INVALIDARG || createCount || destroyCount) fail(__LINE__);
    advertised.maximum=D3D_FEATURE_LEVEL_11_0;
    advertised.compute.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x=FALSE;
    if(attemptCreate()!=E_INVALIDARG || createCount || destroyCount) fail(__LINE__);
    advertised.compute.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x=TRUE;
    const UINT negotiatedFlags=createArgs.Flags;
    createArgs.Flags=0;
    if (attemptCreate()!=E_INVALIDARG || createCount || destroyCount || newHandle.owner || failedCleanup.owner ||
        std::memcmp(&unchangedTable,&originalTable,sizeof(unchangedTable))) fail(__LINE__);
    createArgs.Flags=negotiatedFlags;
    rejectContext=true;
    if (attemptCreate()!=E_OUTOFMEMORY || createCount!=1 || destroyCount || newHandle.owner || failedCleanup.owner) fail(__LINE__);
    rejectContext=false;
    if (attemptCreate()!=E_NOINTERFACE || createCount!=2 || destroyCount!=1 || newHandle.owner || failedCleanup.owner) fail(__LINE__);
    rejectCleanup=true;
    if (attemptCreate()!=E_NOINTERFACE || !failedCleanup.owner || newHandle.owner || failedCleanup.owner->runtime().domain.entered()) fail(__LINE__);
    if (attemptCreate()!=E_UNEXPECTED || createCount!=3) fail(__LINE__);
    rejectCleanup=false;
    if (retire_device_handle(failedCleanup)!=S_OK || failedCleanup.owner) fail(__LINE__);
    if (std::memcmp(&unchangedTable,&originalTable,sizeof(unchangedTable))) fail(__LINE__);
    if(std::memcmp(&unchangedDxgi,&originalDxgi,sizeof(unchangedDxgi))) fail(__LINE__);
    // BD-258: the third bound. A retired device that was lost less than kShortLostDeviceMs after its creation adds
    // one; any other retired device resets the count. At kShortLostDeviceLimit CreateDevice fails at once with
    // kKeptDeviceStatus, before it creates anything, for kShortLostRefusalMs from the last such retire; an argument
    // error still has its own status. After that period one creation runs again.
    const ULONGLONG testNow=GetTickCount64();
    if (short_lost_device_count() || short_lost_device_limit_reached(testNow)) fail(__LINE__);
    {
        // DestroyDevice reads the loss and the lifetime before the close clears the bridge.
        DdiDeviceHandle lostDevice{new DeviceOwner};
        lostDevice.owner->bridge().device_lost=true; lostDevice.owner->set_created_ms(GetTickCount64());
        if (retire_device_handle(lostDevice)!=S_OK || lostDevice.owner || short_lost_device_count()!=1) fail(__LINE__);
        DdiDeviceHandle oldLostDevice{new DeviceOwner};
        oldLostDevice.owner->bridge().device_lost=true;
        oldLostDevice.owner->set_created_ms(GetTickCount64()-kShortLostDeviceMs-1);
        if (retire_device_handle(oldLostDevice)!=S_OK || short_lost_device_count()) fail(__LINE__);
        DdiDeviceHandle lostAgain{new DeviceOwner};
        lostAgain.owner->bridge().device_lost=true; lostAgain.owner->set_created_ms(GetTickCount64());
        if (retire_device_handle(lostAgain)!=S_OK || short_lost_device_count()!=1) fail(__LINE__);
        DdiDeviceHandle healthyDevice{new DeviceOwner}; healthyDevice.owner->set_created_ms(GetTickCount64());
        if (retire_device_handle(healthyDevice)!=S_OK || short_lost_device_count()) fail(__LINE__);
    }
    for (unsigned i=0;i+1<kShortLostDeviceLimit;++i) note_retired_device(true,kShortLostDeviceMs-1,testNow);
    if (short_lost_device_count()!=kShortLostDeviceLimit-1 || short_lost_device_limit_reached(testNow)) fail(__LINE__);
    const unsigned createsBelowShortLimit=createCount;
    // Below the bound the creation runs: it gets to the engine, which this test does not give.
    if (attemptCreate()!=E_NOINTERFACE || createCount!=createsBelowShortLimit+1 || newHandle.owner ||
        failedCleanup.owner) fail(__LINE__);
    note_retired_device(true,kShortLostDeviceMs,testNow);
    if (short_lost_device_count()) fail(__LINE__);
    for (unsigned i=0;i<kShortLostDeviceLimit;++i) note_retired_device(true,0,GetTickCount64());
    if (!short_lost_device_limit_reached(GetTickCount64())) fail(__LINE__);
    const unsigned createsAtShortLimit=createCount;
    if (attemptCreate()!=kKeptDeviceStatus || createCount!=createsAtShortLimit || newHandle.owner ||
        failedCleanup.owner) fail(__LINE__);
    createArgs.Flags=0;
    if (attemptCreate()!=E_INVALIDARG || createCount!=createsAtShortLimit) fail(__LINE__);
    createArgs.Flags=negotiatedFlags;
    // The refusal period ends kShortLostRefusalMs after the last short lost retire: a period that ended lets one
    // creation run, and the next short lost retire starts a new period.
    const ULONGLONG periodEnded=GetTickCount64()-kShortLostRefusalMs-1;
    note_retired_device(true,0,periodEnded);
    if (short_lost_device_count()!=kShortLostDeviceLimit+1 || short_lost_device_limit_reached(GetTickCount64()) ||
        !short_lost_device_limit_reached(periodEnded)) fail(__LINE__);
    if (attemptCreate()!=E_NOINTERFACE || createCount!=createsAtShortLimit+1) fail(__LINE__);
    note_retired_device(true,0,GetTickCount64());
    if (!short_lost_device_limit_reached(GetTickCount64()) || attemptCreate()!=kKeptDeviceStatus ||
        createCount!=createsAtShortLimit+1) fail(__LINE__);
    note_retired_device(false,0,GetTickCount64());
    if (short_lost_device_count() || short_lost_device_limit_reached(GetTickCount64())) fail(__LINE__);
    // BD-253: the second bound. When the process keeps kKeptDeviceLimit devices, CreateDevice fails at once with
    // kKeptDeviceStatus, before it creates anything; an argument error still has its own status.
    if (retained_device_count()>=kKeptDeviceLimit || kept_device_limit_reached()) fail(__LINE__);
    while (!kept_device_limit_reached()) note_retained_runtime_handle(nullptr);
    if (retained_device_count()!=kKeptDeviceLimit) fail(__LINE__);
    const unsigned createsAtLimit=createCount;
    if (attemptCreate()!=kKeptDeviceStatus || kKeptDeviceStatus!=E_FAIL || createCount!=createsAtLimit ||
        newHandle.owner || failedCleanup.owner) fail(__LINE__);
    createArgs.Flags=0;
    if (attemptCreate()!=E_INVALIDARG || createCount!=createsAtLimit) fail(__LINE__);
    createArgs.Flags=negotiatedFlags;
    const auto dxgiTable=make_dxgi_device_table();
    if(!dxgiTable.pfnPresent || !dxgiTable.pfnBlt || !dxgiTable.pfnBlt1 || !dxgiTable.pfnSetDisplayMode ||
       !dxgiTable.pfnSetResourcePriority || !dxgiTable.pfnQueryResourceResidency ||
       !dxgiTable.pfnRotateResourceIdentities || !dxgiTable.pfnResolveSharedResource ||
       !dxgiTable.pfnOfferResources || !dxgiTable.pfnReclaimResources || !dxgiTable.pfnGetGammaCaps ||
       !dxgiTable.pfnGetMultiplaneOverlayCaps || dxgiTable.pfnGetMultiplaneOverlayFilterRange ||
       !dxgiTable.pfnCheckMultiplaneOverlaySupport || !dxgiTable.pfnPresentMultiplaneOverlay) fail(__LINE__);
    // BD-198: no gamma ramp is "no control point" with S_OK; d3d11 removes the device for any other status.
    DXGI_GAMMA_CONTROL_CAPABILITIES gamma{}; std::memset(&gamma,0xA5,sizeof(gamma));
    const DXGI_GAMMA_CONTROL_CAPABILITIES noGamma{};
    DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS gammaArgs{reinterpret_cast<DXGI_DDI_HDEVICE>(&storage),&gamma};
    if(dxgiTable.pfnGetGammaCaps(&gammaArgs)!=S_OK ||
       std::memcmp(&gamma,&noGamma,sizeof(gamma)) || dxgiTable.pfnGetGammaCaps(nullptr)!=E_INVALIDARG) fail(__LINE__);
    D3D11_1DDI_DEVICEFUNCS relocated{};
    table.pfnRelocateDeviceFuncs(h,&relocated);
    if (relocated.pfnClearView!=table.pfnClearView || relocated.pfnDraw!=table.pfnDraw ||
        relocated.pfnRelocateDeviceFuncs!=table.pfnRelocateDeviceFuncs || owner.runtime().domain.entered()) fail(__LINE__);
    int viewIdentity=0;
    DdiRenderTargetView clearRtv{reinterpret_cast<ID3D11RenderTargetView *>(&viewIdentity)};
    DdiUnorderedAccessView clearUav{reinterpret_cast<ID3D11UnorderedAccessView *>(&viewIdentity)};
    if (clear_view_object(D3D10DDI_HT_RENDERTARGETVIEW,&clearRtv)!=static_cast<ID3D11View *>(clearRtv.object) ||
        clear_view_object(D3D11DDI_HT_UNORDEREDACCESSVIEW,&clearUav)!=static_cast<ID3D11View *>(clearUav.object) ||
        clear_view_object(D3D10DDI_HT_DEPTHSTENCILVIEW,&clearRtv) || clear_view_object(D3D10DDI_HT_RENDERTARGETVIEW,nullptr)) fail(__LINE__);
    FLOAT regionColor[4]{0,0.5f,1,1}; D3D10_DDI_RECT clearRect{2,3,9,11};
    const unsigned beforeClear=errors;
    table.pfnClearView(h,D3D10DDI_HT_RENDERTARGETVIEW,&clearRtv,regionColor,&clearRect,1);
    if (errors!=beforeClear+1 || owner.runtime().domain.entered()) fail(__LINE__);
    DXGI1_2_DDI_BASE_FUNCTIONS dxgiPresentTable{}; install_present_ddi(dxgiPresentTable);
    DXGI_DDI_ARG_PRESENT presentArgs{};
    // BD-170: PresentDXGI fails only with device removal (present-contract.h).
    if (dxgiPresentTable.pfnPresent(nullptr)!=D3DDDIERR_DEVICEREMOVED ||
        dxgiPresentTable.pfnPresent(&presentArgs)!=D3DDDIERR_DEVICEREMOVED) fail(__LINE__);
    presentArgs.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&storage);
    if (dxgiPresentTable.pfnPresent(&presentArgs)!=D3DDDIERR_DEVICEREMOVED || owner.runtime().domain.entered()) fail(__LINE__);
    int rotateIdentity[3]{};
    DdiResource rotating[3]{}; DXGI_DDI_HRESOURCE rotatingHandles[3]{};
    for (UINT i=0;i<3;++i) {
        rotating[i].object=reinterpret_cast<ID3D11Resource *>(&rotateIdentity[i]);
        rotating[i].present_allocation=31+i; rotating[i].present_subresource=10+i;
        rotatingHandles[i]=reinterpret_cast<DXGI_DDI_HRESOURCE>(&rotating[i]);
    }
    unsigned rotations=0;
    auto failedRotate=[&](ID3D11Resource *const *objects,UINT count) {
        ++rotations; if (count!=3 || objects[0]!=rotating[0].object || objects[2]!=rotating[2].object) fail(__LINE__);
        return E_FAIL;
    };
    if (rotate_present_resources(rotatingHandles,3,failedRotate)!=E_FAIL || rotations!=1 || rotating[0].present_allocation!=31 || rotating[2].present_subresource!=12) fail(__LINE__);
    auto successfulRotate=[&](ID3D11Resource *const *,UINT) { ++rotations; return S_OK; };
    if (rotate_present_resources(rotatingHandles,3,successfulRotate)!=S_OK || rotations!=2 ||
        rotating[0].present_allocation!=32 || rotating[1].present_allocation!=33 || rotating[2].present_allocation!=31 ||
        rotating[0].present_subresource!=11 || rotating[2].present_subresource!=10 ||
        rotating[0].object!=reinterpret_cast<ID3D11Resource *>(&rotateIdentity[0])) fail(__LINE__);
    rotatingHandles[1]=rotatingHandles[0];
    if (rotate_present_resources(rotatingHandles,3,successfulRotate)!=E_INVALIDARG || rotations!=2 ||
        rotate_present_resources(nullptr,0,successfulRotate)!=E_INVALIDARG) fail(__LINE__);
    RuntimeSurface backing[3];
    for (UINT i=0;i<3;++i) {
        rotatingHandles[i]=reinterpret_cast<DXGI_DDI_HRESOURCE>(&rotating[i]);
        rotating[i].runtime_surface=&backing[i]; rotating[i].present_allocation=31+i; rotating[i].present_subresource=0;
        backing[i].owner=&owner.runtime(); backing[i].phase=SurfacePhase::ready;
        backing[i].queue.queue=7; backing[i].queue.sync=8;
        backing[i].allocation={&rotateIdentity[i],31+i,51+i};
        backing[i].mapping={65536*(UINT64(i)+1),8192,9,true};
        backing[i].texture.texture=reinterpret_cast<ID3D11Texture2D *>(rotating[i].object);
        backing[i].texture.image={(VkImage)(uintptr_t(21+i)),(VkDeviceMemory)(uintptr_t(41+i))};
        backing[i].pitch=256; backing[i].bytes=8192;
    }
    if (rotate_present_resources(rotatingHandles,3,failedRotate)!=E_FAIL || backing[0].allocation.allocation!=31 ||
        backing[2].texture.image.image!=(VkImage)(uintptr_t(23))) fail(__LINE__);
    // BD-373: the UMD logging table follows the rotation. Each buffer maps its whole allocation at offset 0 before
    // it, and the allocation of the next buffer after it.
    auto *umdLog=etw::process_allocation_log();
    if (!umdLog) fail(__LINE__);
    const size_t liveBeforeRotation=umdLog->live();
    for (UINT i=0;i<3;++i) if (umdLog->map(runtime_surface_mapping(rotating[i]))!=S_OK) fail(__LINE__);
    if (rotate_present_resources(rotatingHandles,3,successfulRotate)!=S_OK) fail(__LINE__);
    log_rotated_mappings(rotatingHandles,3);
    for (UINT i=0;i<3;++i) {
        etw::AllocationMapping logged{};
        if (umdLog->mappings_of(umd_etw_resource(rotating[i]),&logged,1)!=1 ||
            logged!=etw::AllocationMapping{umd_etw_resource(rotating[i]),31+(i+1)%3,0,8192,etw::usage::none,
                                           etw::AllocationSemantic::none}) fail(__LINE__);
        if (umdLog->unmap_resource(umd_etw_resource(rotating[i]))!=1) fail(__LINE__);
    }
    if (umdLog->live()!=liveBeforeRotation) fail(__LINE__);
    for (UINT i=0;i<3;++i) {
        UINT next=(i+1)%3;
        RuntimeSurface *moved=rotating[i].runtime_surface;
        if (moved!=&backing[next] || moved->allocation.runtime_resource!=&rotateIdentity[i] ||
            moved->allocation.allocation!=31+next || moved->allocation.kernel_resource!=51+next ||
            rotating[i].present_allocation!=31+next ||
            moved->mapping.address!=65536*(UINT64(next)+1) ||
            moved->texture.image.image!=(VkImage)(uintptr_t(21+next)) ||
            moved->texture.image.memory!=(VkDeviceMemory)(uintptr_t(41+next)) ||
            moved->texture.texture!=rotating[i].object) fail(__LINE__);
    }
    const unsigned beforeInvalidRotation=rotations;
    RuntimeDevice foreignRuntime;
    if (rotate_present_resources(rotatingHandles,3,successfulRotate,&foreignRuntime)!=E_INVALIDARG ||
        rotations!=beforeInvalidRotation) fail(__LINE__);
    rotating[1].runtime_surface->phase=SurfacePhase::closing;
    if (rotate_present_resources(rotatingHandles,3,successfulRotate)!=E_INVALIDARG || rotations!=beforeInvalidRotation) fail(__LINE__);
    rotating[1].runtime_surface->phase=SurfacePhase::ready;
    // BD-447: Heterogeneous RotateResourceIdentities (WDDM 2.4 eFSE): mixed RuntimeSurface
    // (PRESENT/SHARED/DISPLAYABLE linear or engine_layout) + ordinary non-RuntimeSurface slots.
    {
        int hetRt[3]{};
        int hetObj[3]{};
        DdiResource het[3]{};
        DXGI_DDI_HRESOURCE hetHandles[3]{};
        RuntimeSurface hetLinear;
        RuntimeSurface hetEngine;
        for (UINT i=0;i<3;++i) {
            het[i].object=reinterpret_cast<ID3D11Resource *>(&hetObj[i]);
            het[i].dimension=D3D10DDIRESOURCE_TEXTURE2D;
            het[i].runtime_resource=&hetRt[i];
            hetHandles[i]=reinterpret_cast<DXGI_DDI_HRESOURCE>(&het[i]);
        }
        // Slot 0: linear RuntimeSurface (PRESENT/DISPLAYABLE blt-model buffer).
        hetLinear.owner=&owner.runtime(); hetLinear.phase=SurfacePhase::ready;
        hetLinear.queue.queue=7; hetLinear.queue.sync=8;
        hetLinear.allocation={&hetRt[0],71,91};
        hetLinear.mapping={0x100000,8192,1,true};
        hetLinear.texture.texture=reinterpret_cast<ID3D11Texture2D *>(het[0].object);
        hetLinear.texture.image={(VkImage)(uintptr_t(101)),(VkDeviceMemory)(uintptr_t(201))};
        hetLinear.pitch=256; hetLinear.bytes=8192;
        hetLinear.primary=true; hetLinear.scanout=true;
        het[0].runtime_surface=&hetLinear; het[0].present_allocation=71; het[0].blt_model_buffer=true;
        // Slot 1: ordinary engine-owned texture (no RuntimeSurface, no kernel allocation).
        // Slot 2: engine_layout shared texture RuntimeSurface (present_allocation == 0).
        hetEngine.owner=&owner.runtime(); hetEngine.phase=SurfacePhase::ready;
        hetEngine.form=SurfaceForm::engine_layout;
        hetEngine.queue.queue=7; hetEngine.queue.sync=8;
        hetEngine.allocation={&hetRt[2],73,93};
        hetEngine.mapping={0x200000,16384,2,true};
        hetEngine.engine.object=het[2].object;
        hetEngine.engine.image=(VkImage)(uintptr_t(103));
        hetEngine.engine.memory=(VkDeviceMemory)(uintptr_t(203));
        hetEngine.bytes=16384;
        het[2].runtime_surface=&hetEngine;
        if (umdLog->map(runtime_surface_mapping(het[0]))!=S_OK ||
            umdLog->map(runtime_surface_mapping(het[2]))!=S_OK) fail(__LINE__);
        // Offered or decommitted ordinary slot must be rejected without invoking rotate.
        const unsigned beforeOffered=rotations;
        het[1].engine_offered_count=1; het[1].engine_offered[0]=88;
        if (rotate_present_resources(hetHandles,3,successfulRotate,&owner.runtime())!=E_INVALIDARG ||
            rotations!=beforeOffered) fail(__LINE__);
        het[1].engine_offered_count=0; het[1].engine_decommitted=true;
        if (rotate_present_resources(hetHandles,3,successfulRotate,&owner.runtime())!=E_INVALIDARG ||
            rotations!=beforeOffered) fail(__LINE__);
        het[1].engine_decommitted=false;
        // Buffer engine_layout RuntimeSurface (no VkImage) must be rejected.
        hetEngine.engine.image=VK_NULL_HANDLE; hetEngine.engine.buffer=(VkBuffer)(uintptr_t(303));
        if (rotate_present_resources(hetHandles,3,successfulRotate,&owner.runtime())!=E_INVALIDARG ||
            rotations!=beforeOffered) fail(__LINE__);
        hetEngine.engine.image=(VkImage)(uintptr_t(103)); hetEngine.engine.buffer=VK_NULL_HANDLE;
        // Now rotate [0: linear, 1: ordinary, 2: engine_layout]:
        //   slot 0 <- old slot 1 (ordinary: runtime_surface=nullptr, present_allocation=0, blt_model=false)
        //   slot 1 <- old slot 2 (hetEngine: allocation 73, runtime_resource=&hetRt[1], engine.object=het[1].object)
        //   slot 2 <- old slot 0 (hetLinear: allocation 71, present_allocation=71, blt_model=true, runtime_resource=&hetRt[2], texture.texture=het[2].object)
        if (rotate_present_resources(hetHandles,3,successfulRotate,&owner.runtime())!=S_OK) fail(__LINE__);
        log_rotated_mappings(hetHandles,3);
        if (het[0].runtime_surface!=nullptr || het[0].present_allocation!=0 || het[0].blt_model_buffer ||
            het[0].runtime_resource!=&hetRt[0] || het[0].object!=reinterpret_cast<ID3D11Resource *>(&hetObj[0]))
            fail(__LINE__);
        if (het[1].runtime_surface!=&hetEngine || het[1].present_allocation!=0 || het[1].blt_model_buffer ||
            hetEngine.allocation.runtime_resource!=&hetRt[1] || hetEngine.allocation.allocation!=73 ||
            hetEngine.engine.object!=het[1].object) fail(__LINE__);
        if (het[2].runtime_surface!=&hetLinear || het[2].present_allocation!=71 || !het[2].blt_model_buffer ||
            !hetLinear.primary || !hetLinear.scanout ||
            hetLinear.allocation.runtime_resource!=&hetRt[2] || hetLinear.allocation.allocation!=71 ||
            hetLinear.texture.texture!=het[2].object) fail(__LINE__);
        // Verify ETW allocation log: slot 0 unmapped, slot 1 -> 73, slot 2 -> 71.
        etw::AllocationMapping m{};
        if (umdLog->mappings_of(umd_etw_resource(het[0]),&m,1)!=0) fail(__LINE__);
        if (umdLog->mappings_of(umd_etw_resource(het[1]),&m,1)!=1 || m.dxg_allocation!=73) fail(__LINE__);
        if (umdLog->mappings_of(umd_etw_resource(het[2]),&m,1)!=1 || m.dxg_allocation!=71) fail(__LINE__);
        if (umdLog->unmap_resource(umd_etw_resource(het[1]))!=1 ||
            umdLog->unmap_resource(umd_etw_resource(het[2]))!=1) fail(__LINE__);
        if (umdLog->live()!=liveBeforeRotation) fail(__LINE__);
        // Verify deallocate_runtime_surface on rotated slot uses the slot's own logical hRTResource (&hetRt[2], NOT &hetRt[0]).
        RuntimeDevice rtCheck; rtCheck.hDevice=&hetObj[0];
        static HANDLE lastDeallocHandle=nullptr;
        lastDeallocHandle=nullptr;
        rtCheck.KTCallbacks.pfnDeallocate2Cb=[](HANDLE,const D3DDDICB_DEALLOCATE2 *d) -> HRESULT {
            if (!d || !d->hResource || d->NumAllocations) return E_INVALIDARG;
            lastDeallocHandle=d->hResource; return S_OK;
        };
        {
            RuntimeDomain::Scope checkScope(rtCheck.domain);
            if (deallocate_runtime_surface(rtCheck,hetLinear.allocation)!=S_OK || lastDeallocHandle!=&hetRt[2])
                fail(__LINE__);
            if (deallocate_runtime_surface(rtCheck,hetEngine.allocation)!=S_OK || lastDeallocHandle!=&hetRt[1])
                fail(__LINE__);
        }
    }
    for (auto &r:rotating) r.runtime_surface=nullptr;
    DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES rotateArgs{};
    rotateArgs.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&storage);
    if (dxgiPresentTable.pfnRotateResourceIdentities(nullptr)!=E_INVALIDARG ||
        dxgiPresentTable.pfnRotateResourceIdentities(&rotateArgs)!=E_FAIL || owner.runtime().domain.entered()) fail(__LINE__);
    DXGI_DDI_ARG_BLT bltArgs{};
    bltArgs.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&storage);
    bltArgs.hSrcResource=reinterpret_cast<DXGI_DDI_HRESOURCE>(&rotating[0]);
    bltArgs.hDstResource=reinterpret_cast<DXGI_DDI_HRESOURCE>(&rotating[1]);
    bltArgs.SrcSubresource=2; bltArgs.DstSubresource=3;
    bltArgs.DstLeft=4; bltArgs.DstTop=5; bltArgs.DstRight=24; bltArgs.DstBottom=35;
    bltArgs.Rotate=DXGI_DDI_MODE_ROTATION_ROTATE180; bltArgs.Flags.Value=15;
    BC250_DXVK_BLT engineBlt{};
    if (prepare_blt(bltArgs,engineBlt)!=S_OK || engineBlt.Source!=rotating[0].object || engineBlt.Destination!=rotating[1].object ||
        engineBlt.SourceSubresource!=2 || engineBlt.DestinationSubresource!=3 || engineBlt.Flags!=15 ||
        engineBlt.DestinationRect.left!=4 || engineBlt.DestinationRect.bottom!=35 || engineBlt.Rotation!=3) fail(__LINE__);
    bltArgs.DstRight=UINT_MAX;
    if (prepare_blt(bltArgs,engineBlt)!=E_INVALIDARG || engineBlt.DestinationRect.right!=24) fail(__LINE__);
    bltArgs.DstRight=24; bltArgs.Flags.Value=16;
    if (prepare_blt(bltArgs,engineBlt)!=E_INVALIDARG) fail(__LINE__);
    bltArgs.Flags.Value=0;
    for (UINT rotation=0;rotation<=4;++rotation) {
        bltArgs.Rotate=static_cast<DXGI_DDI_MODE_ROTATION>(rotation);
        if (prepare_blt(bltArgs,engineBlt)!=S_OK || engineBlt.Rotation!=rotation) fail(__LINE__);
    }
    install_blt_ddi(dxgiPresentTable);
    if (dxgiPresentTable.pfnBlt(nullptr)!=E_INVALIDARG || dxgiPresentTable.pfnBlt(&bltArgs)!=E_FAIL || owner.runtime().domain.entered()) fail(__LINE__);
    DXGI_DDI_ARG_BLT1 subBlt{};
    subBlt.hDevice=bltArgs.hDevice; subBlt.hSrcResource=bltArgs.hSrcResource; subBlt.hDstResource=bltArgs.hDstResource;
    subBlt.SrcSubresource=2; subBlt.DstSubresource=3;
    subBlt.SrcLeft=7; subBlt.SrcTop=9; subBlt.SrcRight=17; subBlt.SrcBottom=19;
    subBlt.DstLeft=20; subBlt.DstTop=30; subBlt.DstRight=40; subBlt.DstBottom=60;
    subBlt.Flags.Present=1; subBlt.Rotate=DXGI_DDI_MODE_ROTATION_ROTATE180;
    BC250_DXVK_BLT1 mappedBlt{};
    if (prepare_blt1(subBlt,mappedBlt)!=S_OK || mappedBlt.SourceRect.left!=7 || mappedBlt.SourceRect.bottom!=19 ||
        mappedBlt.DestinationRect.left!=20 || mappedBlt.DestinationRect.bottom!=60 || mappedBlt.SourceSubresource!=2 ||
        mappedBlt.DestinationSubresource!=3 || mappedBlt.Flags!=BC250_DXVK_BLT_PRESENT || mappedBlt.Rotation!=3) fail(__LINE__);
    subBlt.SrcRight=UINT_MAX;
    if (prepare_blt1(subBlt,mappedBlt)!=E_INVALIDARG || mappedBlt.SourceRect.right!=17) fail(__LINE__);
    subBlt.SrcRight=subBlt.SrcLeft;
    if (prepare_blt1(subBlt,mappedBlt)!=E_INVALIDARG) fail(__LINE__);
    if (dxgiPresentTable.pfnBlt1(nullptr)!=E_INVALIDARG || dxgiPresentTable.pfnBlt1(&subBlt)!=E_FAIL || owner.runtime().domain.entered()) fail(__LINE__);
    struct QueryCase { D3D10DDI_QUERY ddi; D3D11_QUERY api; bool predicate; };
    const QueryCase queryCases[]={
        {D3D10DDI_QUERY_EVENT,D3D11_QUERY_EVENT,false},
        {D3D10DDI_QUERY_OCCLUSION,D3D11_QUERY_OCCLUSION,false},
        {D3D10DDI_QUERY_TIMESTAMP,D3D11_QUERY_TIMESTAMP,false},
        {D3D10DDI_QUERY_TIMESTAMPDISJOINT,D3D11_QUERY_TIMESTAMP_DISJOINT,false},
        {D3D10DDI_QUERY_PIPELINESTATS,D3D11_QUERY_PIPELINE_STATISTICS,false},
        {D3D11DDI_QUERY_PIPELINESTATS,D3D11_QUERY_PIPELINE_STATISTICS,false},
        {D3D10DDI_QUERY_OCCLUSIONPREDICATE,D3D11_QUERY_OCCLUSION_PREDICATE,true},
        {D3D10DDI_QUERY_STREAMOUTPUTSTATS,D3D11_QUERY_SO_STATISTICS,false},
        {D3D10DDI_QUERY_STREAMOVERFLOWPREDICATE,D3D11_QUERY_SO_OVERFLOW_PREDICATE,true},
        {D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM0,D3D11_QUERY_SO_STATISTICS_STREAM0,false},
        {D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM1,D3D11_QUERY_SO_STATISTICS_STREAM1,false},
        {D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM2,D3D11_QUERY_SO_STATISTICS_STREAM2,false},
        {D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM3,D3D11_QUERY_SO_STATISTICS_STREAM3,false},
        {D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM0,D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM0,true},
        {D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM1,D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM1,true},
        {D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM2,D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM2,true},
        {D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM3,D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM3,true}
    };
    for (const auto &q:queryCases) {
        D3D10DDIARG_CREATEQUERY arg{q.ddi,0}; D3D11_QUERY_DESC mapped{}; bool isPredicate=!q.predicate;
        if (convert_query(arg,mapped,isPredicate)!=S_OK || mapped.Query!=q.api || isPredicate!=q.predicate) fail(__LINE__);
    }
    const DXGI_FORMAT unsupportedDefined[]={DXGI_FORMAT_R1_UNORM,DXGI_FORMAT_P208,DXGI_FORMAT_V208,DXGI_FORMAT_V408};
    for (auto value:unsupportedDefined) {
        UINT caps=UINT32_MAX;
        if (classify_format_result(value,E_FAIL,caps)!=S_FALSE || caps ||
            classify_format_result(value,E_INVALIDARG,caps)!=S_FALSE || caps) fail(__LINE__);
        if (classify_format_result(value,E_OUTOFMEMORY,caps)!=E_OUTOFMEMORY ||
            classify_format_result(value,DXGI_ERROR_DEVICE_REMOVED,caps)!=DXGI_ERROR_DEVICE_REMOVED) fail(__LINE__);
    }
    unsigned definedFormats=0,explicitUnsupported=0;
    for (UINT value=0;value<192;++value) {
        auto formatValue=static_cast<DXGI_FORMAT>(value); UINT caps=123;
        HRESULT hr=classify_format_result(formatValue,E_FAIL,caps);
        if (defined_dxgi_format(formatValue)) {
            ++definedFormats;
            if (hr!=S_FALSE) fail(__LINE__);
            if (caps==D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED) ++explicitUnsupported;
            else if (caps) fail(__LINE__);
        } else if (hr!=E_FAIL || caps!=123) fail(__LINE__);
    }
    if (definedFormats!=122 || explicitUnsupported!=13 || defined_dxgi_format(DXGI_FORMAT_FORCE_UINT)) fail(__LINE__);
    D3D11DDIARG_CREATERESOURCE runtimeDesc{};
    D3D10DDI_MIPINFO runtimeMip{}; runtimeMip.TexelWidth=65; runtimeMip.TexelHeight=17; runtimeMip.TexelDepth=1;
    runtimeDesc.pMipInfoList=&runtimeMip; runtimeDesc.MipLevels=runtimeDesc.ArraySize=1;
    runtimeDesc.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; runtimeDesc.SampleDesc.Count=1;
    runtimeDesc.Usage=D3D10_DDI_USAGE_DEFAULT; runtimeDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    runtimeDesc.BindFlags=D3D10_DDI_BIND_PRESENT|D3D10_DDI_BIND_RENDER_TARGET;
    runtimeDesc.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT;
    DXGI_DDI_PRIMARY_DESC primary{}; primary.VidPnSourceId=2; runtimeDesc.pPrimaryDesc=&primary;
    RuntimeSurfaceRequest request{}; D3D11_TEXTURE2D_DESC1 importedDesc{};
    if (convert_runtime_resource(runtimeDesc,&rotateIdentity[0],request,importedDesc)!=S_OK ||
        !request.primary || !request.shared || request.vidpn_source!=2 || request.surface.Width!=65 ||
        request.surface.Height!=17 || request.surface.Pitch!=512 || request.surface.Size!=12288 ||
        request.runtime_resource!=&rotateIdentity[0] || importedDesc.Width!=65 || importedDesc.Height!=17 ||
        importedDesc.BindFlags!=D3D11_BIND_RENDER_TARGET || importedDesc.MiscFlags) fail(__LINE__);
    // M746: real window swap-chain descriptor (not a VidPn primary).
    auto windowDesc=runtimeDesc; windowDesc.pPrimaryDesc=nullptr;
    windowDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    windowDesc.BindFlags=D3D10_DDI_BIND_PRESENT|D3D10_DDI_BIND_RENDER_TARGET|D3D10_DDI_BIND_SHADER_RESOURCE;
    windowDesc.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
    RuntimeSurfaceRequest windowRequest{}; D3D11_TEXTURE2D_DESC1 windowTexture{};
    ResourceDescription privateTexture{};
    if (convert_runtime_resource(windowDesc,&rotateIdentity[0],windowRequest,windowTexture)!=S_OK ||
        windowRequest.primary || !windowRequest.displayable || !windowRequest.shared ||
        windowRequest.texture.Access || windowTexture.MiscFlags ||
        windowTexture.BindFlags!=(D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE) ||
        convert_resource(windowDesc,privateTexture)!=E_NOTIMPL) fail(__LINE__);
    // BD-447: RESTRICT_SHARED_RESOURCE_DRIVER limits openers to this driver, which is already the
    // only reader of LB7A/E26R records (same rule as convert_engine_resource in BD-373). Both
    // non-primary and primary runtime surfaces with this flag must be admitted with MiscFlags 0.
    {
        auto restricted=windowDesc;
        restricted.MiscFlags|=D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER;
        RuntimeSurfaceRequest rr{}; D3D11_TEXTURE2D_DESC1 rt{};
        if (convert_runtime_resource(restricted,&rotateIdentity[0],rr,rt)!=S_OK ||
            rr.primary || !rr.displayable || !rr.shared || rt.MiscFlags || rr.texture.MiscFlags ||
            rr.texture.Shared!=1) fail(__LINE__);
        // Non-primary CreateSurfaceInternal with BIND_PRESENT + SHARED|RESTRICT_SHARED_RESOURCE_DRIVER
        // (and without SHARED, and with BIND_PRESENT alone / UAV).
        auto presentRestricted=windowDesc;
        presentRestricted.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER;
        presentRestricted.BindFlags=D3D10_DDI_BIND_PRESENT|D3D11_DDI_BIND_UNORDERED_ACCESS;
        if (convert_runtime_resource(presentRestricted,&rotateIdentity[0],rr,rt)!=S_OK ||
            rr.primary || !rr.shared || rt.MiscFlags || rt.BindFlags!=D3D11_BIND_UNORDERED_ACCESS) fail(__LINE__);
        presentRestricted.MiscFlags=D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER;
        presentRestricted.BindFlags=D3D10_DDI_BIND_PRESENT;
        if (convert_runtime_resource(presentRestricted,&rotateIdentity[0],rr,rt)!=S_OK ||
            rr.primary || rr.shared || rt.MiscFlags || rt.BindFlags!=0) fail(__LINE__);
        // Primary with BIND_PRESENT + SHARED|DISPLAYABLE|RESTRICT_SHARED_RESOURCE_DRIVER.
        DXGI_DDI_PRIMARY_DESC restrictedPrimary{}; restrictedPrimary.VidPnSourceId=0;
        presentRestricted.pPrimaryDesc=&restrictedPrimary;
        presentRestricted.BindFlags=D3D10_DDI_BIND_PRESENT|D3D10_DDI_BIND_RENDER_TARGET|D3D11_DDI_BIND_UNORDERED_ACCESS;
        presentRestricted.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE|
            D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER;
        if (convert_runtime_resource(presentRestricted,&rotateIdentity[0],rr,rt)!=S_OK ||
            !rr.primary || !rr.shared || !rr.displayable || rt.MiscFlags || rr.texture.MiscFlags) fail(__LINE__);
        // Linear shared texture (no PRESENT, no primary) also matches convert_engine_resource.
        auto sharedLinear=windowDesc;
        sharedLinear.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D10_DDI_BIND_RENDER_TARGET;
        sharedLinear.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER;
        if (engine_layout_resource(sharedLinear) ||
            convert_runtime_resource(sharedLinear,&rotateIdentity[0],rr,rt)!=S_OK ||
            !rr.shared || rt.MiscFlags || rr.texture.MiscFlags) fail(__LINE__);
        // Private non-runtime resources still refuse RESTRICT_SHARED_RESOURCE_DRIVER.
        auto privateRestricted=windowDesc;
        privateRestricted.BindFlags=D3D10_DDI_BIND_RENDER_TARGET;
        privateRestricted.MiscFlags=D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER;
        if (convert_resource(privateRestricted,privateTexture)!=DXGI_DDI_ERR_UNSUPPORTED) fail(__LINE__);
    }
    // A misc flag truly outside this driver's set (protected content) stays
    // an unsupported request: CreateResource may say so, and E_NOTIMPL costs the device.
    for (const UINT unsupportedMisc:{
            UINT(D3D11_1DDI_RESOURCE_MISC_RESTRICTED_CONTENT),
            UINT(D3DWDDM2_0DDI_RESOURCE_MISC_HW_PROTECTED)}) {
        auto badDesc=windowDesc;
        badDesc.MiscFlags|=unsupportedMisc;
        if (convert_runtime_resource(badDesc,&rotateIdentity[0],windowRequest,windowTexture)!=DXGI_DDI_ERR_UNSUPPORTED ||
            create_refusal(badDesc,DXGI_DDI_ERR_UNSUPPORTED)!=E_OUTOFMEMORY) fail(__LINE__);
        DXGI_DDI_PRIMARY_DESC badPrimary{};
        badDesc.pPrimaryDesc=&badPrimary;
        if (convert_runtime_resource(badDesc,&rotateIdentity[0],windowRequest,windowTexture)!=DXGI_DDI_ERR_UNSUPPORTED ||
            create_refusal(badDesc,DXGI_DDI_ERR_UNSUPPORTED)!=DXGI_DDI_ERR_UNSUPPORTED) fail(__LINE__);
    }
    // BD-453: WDDM 1.3 cross-adapter Texture2D admission, 128-byte pitch layout, E26R CROSS_ADAPTER record,
    // bare GDI 7/8 open decode, and refusals (unshared, primary, non-displayable format, ExistingHeap Format 0).
    {
        auto xaDesc=windowDesc;
        xaDesc.BindFlags=0;
        xaDesc.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3DWDDM1_3DDI_RESOURCE_MISC_CROSS_ADAPTER;
        D3D10DDI_MIPINFO xaMip{32,32,1,32,32,1};
        xaDesc.pMipInfoList=&xaMip;
        xaDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        RuntimeSurfaceRequest xaReq{}; D3D11_TEXTURE2D_DESC1 xaTex{};
        if (engine_layout_resource(xaDesc)) fail(__LINE__);
        if (convert_runtime_resource(xaDesc,&rotateIdentity[0],xaReq,xaTex)!=S_OK ||
            !xaReq.cross_adapter || !xaReq.shared || xaReq.primary || xaReq.scanout ||
            xaReq.surface.Pitch!=128u || xaReq.surface.Size!=4096ull ||
            xaReq.texture.Access!=BC250_SURFACE_RESOURCE_CROSS_ADAPTER || xaTex.MiscFlags) fail(__LINE__);
        // Round-trip open decode of LB7A + E26R(CROSS_ADAPTER).
        D3DDDI_OPENALLOCATIONINFO2 xaAllocInfo{};
        xaAllocInfo.hAllocation=77;
        xaAllocInfo.pPrivateDriverData=&xaReq.surface;
        xaAllocInfo.PrivateDriverDataSize=sizeof(xaReq.surface);
        D3D10DDIARG_OPENRESOURCE xaOpen{};
        xaOpen.NumAllocations=1; xaOpen.pOpenAllocationInfo2=&xaAllocInfo;
        xaOpen.pPrivateDriverData=&xaReq.texture; xaOpen.PrivateDriverDataSize=sizeof(xaReq.texture);
        BC250_WDDM_ALLOCATION_PRIVATE decMeta{}; D3D11_TEXTURE2D_DESC1 decDesc{}; bool decXa=false;
        if (decode_open_resource(xaOpen,decMeta,decDesc,nullptr,&decXa)!=S_OK || !decXa ||
            decMeta.Pitch!=128u || decDesc.Width!=32u || decDesc.Height!=32u ||
            decDesc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM) fail(__LINE__);
        // B5G6R5_UNORM cross-adapter create + open decode.
        xaDesc.Format=DXGI_FORMAT_B5G6R5_UNORM;
        if (convert_runtime_resource(xaDesc,&rotateIdentity[0],xaReq,xaTex)!=S_OK ||
            xaReq.surface.Format!=BC250_FORMAT_R5G6B5 || xaReq.surface.Pitch!=128u) fail(__LINE__);
        xaAllocInfo.pPrivateDriverData=&xaReq.surface;
        xaOpen.pPrivateDriverData=&xaReq.texture;
        if (decode_open_resource(xaOpen,decMeta,decDesc,nullptr,&decXa)!=S_OK || !decXa ||
            decDesc.Format!=DXGI_FORMAT_B5G6R5_UNORM) fail(__LINE__);
        // R10G10B10_XR_BIAS_A2_UNORM cross-adapter create + open decode + bare GDI Type 7 open.
        xaDesc.Format=DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM;
        if (convert_runtime_resource(xaDesc,&rotateIdentity[0],xaReq,xaTex)!=S_OK ||
            xaReq.surface.Format!=BC250_FORMAT_A2B10G10R10_XR_BIAS || xaReq.surface.Pitch!=128u ||
            xaTex.Format!=DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM) fail(__LINE__);
        xaAllocInfo.pPrivateDriverData=&xaReq.surface;
        xaOpen.pPrivateDriverData=&xaReq.texture;
        decXa=false;
        if (decode_open_resource(xaOpen,decMeta,decDesc,nullptr,&decXa)!=S_OK || !decXa ||
            decMeta.Format!=BC250_FORMAT_A2B10G10R10_XR_BIAS ||
            decDesc.Format!=DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM) fail(__LINE__);
        // Bare 48-byte GDI1 Type 7 and Type 8 cross-adapter textures open cleanly; Format=0 (ExistingHeap) is refused.
        BC250_GDI_PRIVATE gdiXa{};
        gdiXa.Surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,32,32,128,AMDGPU_WDDM_D3DDDI_A8R8G8B8,4096};
        gdiXa.Magic=BC250_GDI_PRIVATE_MAGIC;
        xaAllocInfo.pPrivateDriverData=&gdiXa; xaAllocInfo.PrivateDriverDataSize=sizeof(gdiXa);
        xaOpen.pPrivateDriverData=nullptr; xaOpen.PrivateDriverDataSize=0;
        for (unsigned long t:{BC250_GDISURFACE_TEXTURE_CROSSADAPTER,BC250_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER}) {
            gdiXa.Type=t; decXa=false;
            if (decode_open_resource(xaOpen,decMeta,decDesc,nullptr,&decXa)!=S_OK || !decXa ||
                decMeta.Pitch!=128u || decDesc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM || decDesc.BindFlags) fail(__LINE__);
        }
        gdiXa.Type=BC250_GDISURFACE_TEXTURE_CROSSADAPTER;
        gdiXa.Surface.Format=BC250_FORMAT_A2B10G10R10_XR_BIAS; decXa=false;
        if (decode_open_resource(xaOpen,decMeta,decDesc,nullptr,&decXa)!=S_OK || !decXa ||
            decMeta.Format!=BC250_FORMAT_A2B10G10R10_XR_BIAS ||
            decDesc.Format!=DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM || decDesc.BindFlags) fail(__LINE__);
        gdiXa.Surface.Format=0; gdiXa.Surface.Height=1;
        if (decode_open_resource(xaOpen,decMeta,decDesc,nullptr,&decXa)!=E_INVALIDARG) fail(__LINE__);
        // X8B8G8R8 opens cleanly as R8G8B8A8_UNORM and matches 2-arg runtime_cross_adapter_format; A2R10G10B10 is refused.
        gdiXa.Surface.Height=32; gdiXa.Surface.Format=BC250_FORMAT_X8B8G8R8;
        gdiXa.Type=BC250_GDISURFACE_TEXTURE_CROSSADAPTER; decXa=false;
        CrossAdapterSurfaceFormat caCheck{};
        if (decode_open_resource(xaOpen,decMeta,decDesc,nullptr,&decXa)!=S_OK || !decXa ||
            decMeta.Format!=BC250_FORMAT_X8B8G8R8 || decDesc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM ||
            !runtime_cross_adapter_format(decMeta.Format,decDesc.Format,caCheck) ||
            caCheck.d3dddi!=BC250_FORMAT_X8B8G8R8 || caCheck.bytes_per_pixel!=4) fail(__LINE__);
        gdiXa.Surface.Format=BC250_FORMAT_A2R10G10B10; decXa=false;
        if (decode_open_resource(xaOpen,decMeta,decDesc,nullptr,&decXa)!=E_NOTIMPL || decXa) fail(__LINE__);
        // Partial CopySubresourceRegion pre-sync predicate on cpu_bridge destination.
        {
            RuntimeSurface dstSurf{}, srcSurf{};
            dstSurf.desc.Width=32; dstSurf.desc.Height=32;
            srcSurf.desc.Width=32; srcSurf.desc.Height=32;
            D3D11_BOX fullBox{0,0,0,32,32,1};
            D3D11_BOX partBox{0,0,0,16,32,1};
            if (!cross_adapter_region_covers_full_2d(dstSurf,0,0,0,0,&fullBox,nullptr,&srcSurf)) fail(__LINE__);
            if (cross_adapter_region_covers_full_2d(dstSurf,1,0,0,0,&fullBox,nullptr,&srcSurf)) fail(__LINE__);
            if (cross_adapter_region_covers_full_2d(dstSurf,0,0,0,0,&partBox,nullptr,&srcSurf)) fail(__LINE__);
            if (!cross_adapter_region_covers_full_2d(dstSurf,0,0,0,0,nullptr,nullptr,&srcSurf)) fail(__LINE__);
            srcSurf.desc.Width=16;
            if (cross_adapter_region_covers_full_2d(dstSurf,0,0,0,0,nullptr,nullptr,&srcSurf)) fail(__LINE__);
            if (cross_adapter_region_covers_full_2d(dstSurf,0,0,0,0,nullptr,nullptr,nullptr)) fail(__LINE__);
        }
        // Refusals: unshared cross-adapter, primary cross-adapter, non-displayable format.
        auto badXa=xaDesc; badXa.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        badXa.MiscFlags=D3DWDDM1_3DDI_RESOURCE_MISC_CROSS_ADAPTER;
        if (convert_runtime_resource(badXa,&rotateIdentity[0],xaReq,xaTex)!=DXGI_DDI_ERR_UNSUPPORTED) fail(__LINE__);
        badXa.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3DWDDM1_3DDI_RESOURCE_MISC_CROSS_ADAPTER;
        DXGI_DDI_PRIMARY_DESC badPrimary{}; badXa.pPrimaryDesc=&badPrimary;
        if (convert_runtime_resource(badXa,&rotateIdentity[0],xaReq,xaTex)!=DXGI_DDI_ERR_UNSUPPORTED) fail(__LINE__);
        badXa.pPrimaryDesc=nullptr; badXa.Format=DXGI_FORMAT_R32_FLOAT;
        if (convert_runtime_resource(badXa,&rotateIdentity[0],xaReq,xaTex)!=E_NOTIMPL) fail(__LINE__);
    }
    windowDesc.MiscFlags=D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
    windowDesc.BindFlags=D3D10_DDI_BIND_RENDER_TARGET;
    if (convert_resource(windowDesc,privateTexture)!=E_NOTIMPL ||
        convert_runtime_resource(windowDesc,&rotateIdentity[0],windowRequest,windowTexture)!=S_OK ||
        windowRequest.primary || windowRequest.shared || !windowRequest.displayable) fail(__LINE__);
    // BD-333: the buffer of an NV12 or YUY2 composition swap chain (CreateSwapChainForCompositionSurfaceHandle with
    // DXGI_SWAP_CHAIN_FLAG_YUV_VIDEO), exactly as the lab log of 2026-11-07 01:41Z recorded it: TEXTURE2D 1920x1080,
    // bind RENDER_TARGET|PRESENT (A0), misc SHARED|DISPLAYABLE_SURFACE (20002), no primary. The shell cannot make it
    // and reported 887B0002, which the runtime made device removal (887A0005). It is not a primary, so the refusal
    // must be E_OUTOFMEMORY: the one call fails and the device stays.
    {
        D3D10DDI_MIPINFO chainMip{}; chainMip.TexelWidth=1920; chainMip.TexelHeight=1080; chainMip.TexelDepth=1;
        D3D11DDIARG_CREATERESOURCE chain{}; chain.pMipInfoList=&chainMip; chain.MipLevels=chain.ArraySize=1;
        chain.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; chain.SampleDesc.Count=1; chain.Usage=D3D10_DDI_USAGE_DEFAULT;
        chain.BindFlags=D3D10_DDI_BIND_RENDER_TARGET|D3D10_DDI_BIND_PRESENT;
        chain.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
        if (chain.BindFlags!=0xA0u || chain.MiscFlags!=0x20002u) fail(__LINE__);
        for (const DXGI_FORMAT yuv:{DXGI_FORMAT_NV12,DXGI_FORMAT_YUY2}) {
            chain.Format=yuv;
            RuntimeSurfaceRequest chainRequest{}; D3D11_TEXTURE2D_DESC1 chainTexture{};
            const HRESULT hr=convert_runtime_resource(chain,&rotateIdentity[0],chainRequest,chainTexture);
            if (SUCCEEDED(hr)) continue;   // admitted: the refusal is then a begin_surface failure, the same rule below
            if (create_refusal(chain,hr)!=E_OUTOFMEMORY) fail(__LINE__);
        }
        // Whatever step fails (conversion, begin_surface, wait), the same request reports the same status.
        chain.Format=DXGI_FORMAT_NV12;
        for (const HRESULT step:{E_NOTIMPL,E_INVALIDARG,E_FAIL,DXGI_DDI_ERR_UNSUPPORTED,DXGI_ERROR_UNSUPPORTED})
            if (create_refusal(chain,step)!=E_OUTOFMEMORY) fail(__LINE__);
        if (create_refusal(chain,DXGI_ERROR_DEVICE_REMOVED)!=D3DDDIERR_DEVICEREMOVED ||
            create_refusal(chain,E_OUTOFMEMORY)!=E_OUTOFMEMORY) fail(__LINE__);
        // The same buffer as a primary (pPrimaryDesc set, PRESENT bound) keeps DXGI_DDI_ERR_UNSUPPORTED: the runtime
        // then makes it in another way, which is the Ascent's RGB10A2 case.
        DXGI_DDI_PRIMARY_DESC chainPrimary{}; chain.pPrimaryDesc=&chainPrimary;
        if (create_refusal(chain,E_NOTIMPL)!=DXGI_DDI_ERR_UNSUPPORTED) fail(__LINE__);
        // pPrimaryDesc without PRESENT is no primary in the sense of the BltDXGI remarks.
        chain.BindFlags=D3D10_DDI_BIND_RENDER_TARGET;
        if (create_refusal(chain,E_NOTIMPL)!=E_OUTOFMEMORY) fail(__LINE__);
    }
    // BD-223: the engine image of a decoder texture also needs RENDER_TARGET, for the export pass of the compute
    // decoder. The runtime never asks for both flags, so the flag is added where an engine texture description is
    // finished and never in convert_resource (the check of that is with the other BD-071 conversions above).
    {
#if AMDGPU_WDDM_LAB_FLAVOUR
        constexpr bool labFlavour=true;
#else
        constexpr bool labFlavour=false;
#endif
        // The rule itself. A description without the decoder flag keeps its flags, which is what makes the checks
        // below able to fail.
        if (engine_texture_bind_flags(0)!=0u ||
            engine_texture_bind_flags(D3D11_BIND_SHADER_RESOURCE)!=UINT(D3D11_BIND_SHADER_RESOURCE) ||
            engine_texture_bind_flags(D3D11_BIND_VIDEO_ENCODER)!=UINT(D3D11_BIND_VIDEO_ENCODER) ||
            engine_texture_bind_flags(D3D11_BIND_RENDER_TARGET)!=UINT(D3D11_BIND_RENDER_TARGET) ||
            engine_texture_bind_flags(D3D11_BIND_DECODER)!=(UINT(D3D11_BIND_DECODER)|kEngineDecoderTextureBind) ||
            engine_texture_bind_flags(D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_DECODER)!=
                (UINT(D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_DECODER)|kEngineDecoderTextureBind) ||
            // Idempotent: a description that already has the flags is unchanged.
            engine_texture_bind_flags(UINT(D3D11_BIND_DECODER)|kEngineDecoderTextureBind)!=
                (UINT(D3D11_BIND_DECODER)|kEngineDecoderTextureBind) ||
            // RENDER_TARGET in both flavours; UNORDERED_ACCESS in the lab flavour only, for the compute decoder.
            !(kEngineDecoderTextureBind & D3D11_BIND_RENDER_TARGET) ||
            ((kEngineDecoderTextureBind & D3D11_BIND_UNORDERED_ACCESS)!=0)!=labFlavour) fail(__LINE__);
        // A shared surface that is not a decoder surface keeps exactly the flags the runtime asked for, in the
        // record and in the engine description alike. windowDesc above is the shape this test already admits, so
        // the only thing this adds is the comparison of the record with the engine description.
        RuntimeSurfaceRequest sharedRequest{}; D3D11_TEXTURE2D_DESC1 sharedTexture{};
        auto sharedDesc=windowDesc;
        sharedDesc.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
        sharedDesc.BindFlags=D3D10_DDI_BIND_RENDER_TARGET|D3D10_DDI_BIND_SHADER_RESOURCE;
        const UINT sharedBind=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        if (convert_runtime_resource(sharedDesc,&rotateIdentity[0],sharedRequest,sharedTexture)!=S_OK ||
            sharedRequest.texture.BindFlags!=sharedBind || sharedTexture.BindFlags!=sharedBind) fail(__LINE__);
    }
    // BD-330: a private YUY2 texture that the descriptor conversion admits and the engine then refuses with
    // E_INVALIDARG (VK_FORMAT_G8B8G8R8_422_UNORM mutable image). The shell reported DXGI_DDI_ERR_UNSUPPORTED and the
    // runtime removed the device. Now the refusal is E_OUTOFMEMORY.
    {
        D3D10DDI_MIPINFO yuyMip{}; yuyMip.TexelWidth=640; yuyMip.TexelHeight=480; yuyMip.TexelDepth=1;
        D3D11DDIARG_CREATERESOURCE yuy{}; yuy.pMipInfoList=&yuyMip; yuy.MipLevels=yuy.ArraySize=1;
        yuy.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; yuy.SampleDesc.Count=1; yuy.Usage=D3D10_DDI_USAGE_DEFAULT;
        yuy.Format=DXGI_FORMAT_YUY2; yuy.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
        ResourceDescription yuyOut;
        if (convert_resource(yuy,yuyOut)!=S_OK || yuyOut.texture2d.Format!=DXGI_FORMAT_YUY2) fail(__LINE__);
        if (create_refusal(yuy,E_INVALIDARG)!=E_OUTOFMEMORY) fail(__LINE__);
        // A refusal by the descriptor conversion itself (a capture bind) is the same status.
        yuy.BindFlags=D3D11_DDI_BIND_CAPTURE|D3D10_DDI_BIND_SHADER_RESOURCE;
        const HRESULT refused=convert_resource(yuy,yuyOut);
        if (refused!=DXGI_DDI_ERR_UNSUPPORTED || create_refusal(yuy,refused)!=E_OUTOFMEMORY) fail(__LINE__);
    }
    runtimeDesc.SampleDesc.Count=4;
    if (convert_runtime_resource(runtimeDesc,&rotateIdentity[0],request,importedDesc)!=E_NOTIMPL) fail(__LINE__);
    // BD-407 (HLK DXGI FSPresentMS, tester.39 rc3): CreateSwapChain of a DISCARD chain with 2 or 8 samples failed with
    // E_OUTOFMEMORY in all 16 cases. Its back buffer (PRESENT, no primary descriptor, not shared) took the LINEAR
    // SURFACE path, which holds one sample, and create_refusal reported the refusal as E_OUTOFMEMORY. Such a buffer is
    // an engine texture with the same samples, and a sampled one, because every Present resolves it.
    {
        D3D10DDI_MIPINFO msMip{}; msMip.TexelWidth=1280; msMip.TexelHeight=720; msMip.TexelDepth=1;
        D3D11DDIARG_CREATERESOURCE ms{}; ms.pMipInfoList=&msMip; ms.MipLevels=ms.ArraySize=1;
        ms.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; ms.Usage=D3D10_DDI_USAGE_DEFAULT;
        ms.BindFlags=D3D10_DDI_BIND_PRESENT|D3D10_DDI_BIND_RENDER_TARGET;
        ms.MiscFlags=D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT;
        for (const DXGI_FORMAT f:{DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,DXGI_FORMAT_R10G10B10A2_UNORM,
                                  DXGI_FORMAT_R16G16B16A16_FLOAT})
            for (const UINT samples:{2u,8u}) {
                ms.Format=f; ms.SampleDesc={samples,0};
                ResourceDescription msOut;
                if (!multisampled_present_buffer(ms) || engine_layout_resource(ms) ||
                    convert_multisampled_present_buffer(ms,msOut)!=S_OK || msOut.dimension!=D3D10DDIRESOURCE_TEXTURE2D ||
                    msOut.texture2d.Width!=1280 || msOut.texture2d.Height!=720 || msOut.texture2d.Format!=f ||
                    msOut.texture2d.SampleDesc.Count!=samples || msOut.texture2d.SampleDesc.Quality ||
                    msOut.texture2d.Usage!=D3D11_USAGE_DEFAULT || msOut.texture2d.MiscFlags ||
                    msOut.texture2d.BindFlags!=(D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE)) fail(__LINE__);
                // No primary descriptor: nothing to opt out of.
                if (opt_out_multisampled_scanout(ms)) fail(__LINE__);
            }
        // The full-screen back buffer: an optional primary. It is the same engine texture, and it opts out of scan-out,
        // so DXGI presents it with Blt and never flips it.
        DXGI_DDI_PRIMARY_DESC optional{}; optional.Flags=DXGI_DDI_PRIMARY_OPTIONAL; optional.VidPnSourceId=0;
        ms.pPrimaryDesc=&optional; ms.Format=DXGI_FORMAT_R8G8B8A8_UNORM; ms.SampleDesc={8,0};
        ResourceDescription msOut;
        if (!multisampled_present_buffer(ms) || convert_multisampled_present_buffer(ms,msOut)!=S_OK ||
            msOut.texture2d.SampleDesc.Count!=8 || optional.DriverFlags) fail(__LINE__);
        if (!opt_out_multisampled_scanout(ms) || optional.DriverFlags!=DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT) fail(__LINE__);
        // A front buffer or proxy (a primary that is not optional) stays a refused primary: DXGI_DDI_ERR_UNSUPPORTED with
        // NO_SCANOUT, after which DXGI makes a single-sample proxy.
        DXGI_DDI_PRIMARY_DESC front{}; ms.pPrimaryDesc=&front;
        if (multisampled_present_buffer(ms) ||
            convert_runtime_resource(ms,&rotateIdentity[0],request,importedDesc)!=E_NOTIMPL ||
            create_refusal(ms,E_NOTIMPL)!=DXGI_DDI_ERR_UNSUPPORTED) fail(__LINE__);
        if (!opt_out_multisampled_scanout(ms) || front.DriverFlags!=DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT) fail(__LINE__);
        // A single-sample primary keeps its flags; a single-sample buffer keeps the LINEAR SURFACE path.
        DXGI_DDI_PRIMARY_DESC single{}; ms.pPrimaryDesc=&single; ms.SampleDesc={1,0};
        if (multisampled_present_buffer(ms) || opt_out_multisampled_scanout(ms) || single.DriverFlags) fail(__LINE__);
        ms.pPrimaryDesc=nullptr;
        if (multisampled_present_buffer(ms)) fail(__LINE__);
        // Shared or displayable multisampled buffers (flip-model) are not blt-model buffers; neither is a texture
        // without PRESENT.
        ms.SampleDesc={4,0};
        for (const UINT misc:{UINT(D3D10_DDI_RESOURCE_MISC_SHARED),UINT(D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE)}) {
            ms.MiscFlags=misc;
            if (multisampled_present_buffer(ms)) fail(__LINE__);
        }
        ms.MiscFlags=0; ms.BindFlags=D3D10_DDI_BIND_RENDER_TARGET;
        if (multisampled_present_buffer(ms)) fail(__LINE__);
        // A format that no resolve shadow can hold is refused with the status that keeps the device.
        ms.BindFlags=D3D10_DDI_BIND_PRESENT|D3D10_DDI_BIND_RENDER_TARGET;
        for (const DXGI_FORMAT f:{DXGI_FORMAT_A8_UNORM,DXGI_FORMAT_R32G32B32A32_FLOAT}) {
            ms.Format=f;
            const HRESULT hr=convert_multisampled_present_buffer(ms,msOut);
            if (hr!=E_NOTIMPL || create_refusal(ms,hr)!=E_OUTOFMEMORY) fail(__LINE__);
        }
    }
    runtimeDesc.SampleDesc.Count=1; runtimeDesc.Format=DXGI_FORMAT_R16_FLOAT;
    if (convert_runtime_resource(runtimeDesc,&rotateIdentity[0],request,importedDesc)!=E_NOTIMPL) fail(__LINE__);
    runtimeDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM; runtimeMip.TexelWidth=UINT32_MAX;
    if (convert_runtime_resource(runtimeDesc,&rotateIdentity[0],request,importedDesc)!=E_INVALIDARG) fail(__LINE__);
    runtimeMip.TexelWidth=65;
    const DXGI_FORMAT sharedFormats[]={DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
        DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB};
    D3DDDI_OPENALLOCATIONINFO2 openAllocation{};
    D3D10DDIARG_OPENRESOURCE openArgs{}; openArgs.NumAllocations=1; openArgs.pOpenAllocationInfo2=&openAllocation;
    openAllocation.hAllocation=31; openAllocation.pPrivateDriverData=&request.surface; openAllocation.PrivateDriverDataSize=sizeof(request.surface);
    openArgs.pPrivateDriverData=&request.texture; openArgs.PrivateDriverDataSize=sizeof(request.texture);
    BC250_WDDM_ALLOCATION_PRIVATE decodedSurface{}; D3D11_TEXTURE2D_DESC1 decodedDesc{};
    {
        auto nvDesc=runtimeDesc; auto nvMip=runtimeMip;
        nvMip.TexelWidth=64; nvMip.TexelHeight=16; nvDesc.pMipInfoList=&nvMip;
        nvDesc.pPrimaryDesc=nullptr; nvDesc.Format=DXGI_FORMAT_NV12;
        RuntimeSurfaceRequest nvRequest{}; D3D11_TEXTURE2D_DESC1 nvTexture{};
        if (convert_runtime_resource(nvDesc,&rotateIdentity[0],nvRequest,nvTexture)!=S_OK ||
            nvRequest.surface.Version!=BC250_WDDM_NV12_VERSION || nvRequest.surface.Pitch || nvRequest.surface.Size ||
            nvRequest.scanout || nvTexture.Format!=DXGI_FORMAT_NV12) fail(__LINE__);
        BC250_WDDM_NV12_PRIVATE wire{{BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,2,64,16,256,BC250_NV12_D3DDDI_FORMAT,8192},
            256,BC250_WDDM_NV12_LINEAR,0,6144,256,0},decoded{};
        auto nvAllocation=openAllocation; nvAllocation.pPrivateDriverData=&wire; nvAllocation.PrivateDriverDataSize=sizeof(wire);
        auto nvOpen=openArgs; nvOpen.pOpenAllocationInfo2=&nvAllocation; nvOpen.pPrivateDriverData=&nvRequest.texture;
        if (decode_open_resource(nvOpen,decodedSurface,decodedDesc,&decoded)!=S_OK ||
            decoded.ChromaOffset!=6144 || decoded.ChromaPitch!=256 || decodedDesc.Format!=DXGI_FORMAT_NV12) fail(__LINE__);
        // Both local images require decoder views. The wire record retains the requested flags.
        auto video=nvDesc;
        video.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D11_DDI_BIND_DECODER;
        video.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
        const UINT requested=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_DECODER;
        if (convert_runtime_resource(video,&rotateIdentity[0],nvRequest,nvTexture)!=S_OK ||
            nvRequest.texture.BindFlags!=requested || nvTexture.BindFlags!=requested ||
            decode_open_resource(nvOpen,decodedSurface,decodedDesc,&decoded)!=S_OK ||
            decodedDesc.BindFlags!=requested || engine_texture_desc(nvTexture).BindFlags!=(requested|kEngineDecoderTextureBind) ||
            engine_texture_desc(decodedDesc).BindFlags!=engine_texture_desc(nvTexture).BindFlags) fail(__LINE__);
        nvAllocation.PrivateDriverDataSize=32;
        if (decode_open_resource(nvOpen,decodedSurface,decodedDesc,&decoded)!=E_INVALIDARG) fail(__LINE__);
        nvAllocation.PrivateDriverDataSize=sizeof(wire); wire.ChromaOffset=2048;
        if (decode_open_resource(nvOpen,decodedSurface,decodedDesc,&decoded)!=E_INVALIDARG) fail(__LINE__);
        wire.ChromaOffset=6144; wire.Surface.Version=1;
        if (decode_open_resource(nvOpen,decodedSurface,decodedDesc,&decoded)!=E_INVALIDARG) fail(__LINE__);
        wire.Surface.Version=2; nvRequest.texture.Format=DXGI_FORMAT_R8_UNORM;
        if (decode_open_resource(nvOpen,decodedSurface,decodedDesc,&decoded)!=E_INVALIDARG) fail(__LINE__);
        nvRequest.texture.Format=DXGI_FORMAT_NV12; nvRequest.texture.CpuAccessFlags=D3D11_CPU_ACCESS_READ;
        if (decode_open_resource(nvOpen,decodedSurface,decodedDesc,&decoded)!=E_INVALIDARG) fail(__LINE__);
        nvMip.TexelHeight=17;
        if (convert_runtime_resource(nvDesc,&rotateIdentity[0],nvRequest,nvTexture)!=E_INVALIDARG) fail(__LINE__);
    }
    for (auto format:sharedFormats) {
        runtimeDesc.Format=format;
        if (convert_runtime_resource(runtimeDesc,&rotateIdentity[0],request,importedDesc)!=S_OK ||
            decode_open_resource(openArgs,decodedSurface,decodedDesc)!=S_OK || decodedDesc.Format!=format ||
            decodedDesc.BindFlags!=importedDesc.BindFlags || decodedDesc.Width!=65 || decodedDesc.Height!=17 ||
            decodedSurface.Pitch!=512 || decodedSurface.Size!=12288) fail(__LINE__);
    }
    request.texture.Width=64;
    if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=E_INVALIDARG || decodedDesc.Width!=65) fail(__LINE__);
    request.texture.Width=65; request.texture.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
    request.texture.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    // A short record is refused at every length; no record at all is the BD-253 case below.
    for (UINT length=1;length<sizeof(request.texture);++length) {
        openArgs.PrivateDriverDataSize=length;
        if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
    }
    openArgs.PrivateDriverDataSize=sizeof(request.texture); request.texture.BindFlags=UINT32_MAX;
    if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
    // BD-253: an open with no resource record takes its description from the LB7A blob alone: 32 bytes (the
    // compositor's hosted surfaces) or 48 with the GDI1 trailer of a GDI texture. The other GDI types, a GDI1 blob
    // with flags, a foreign blob, a format with no composed row and a pitch below the row are refused.
    openArgs.PrivateDriverDataSize=0;
    const auto bare=[&](HRESULT want) {
        decodedDesc={};
        const HRESULT hr=decode_open_resource(openArgs,decodedSurface,decodedDesc);
        if (hr!=want) return false;
        if (hr!=S_OK) return true;
        return decodedDesc.Format==DXGI_FORMAT_B8G8R8A8_UNORM && decodedDesc.Width==65 && decodedDesc.Height==17 &&
            decodedDesc.MipLevels==1 && decodedDesc.ArraySize==1 && decodedDesc.SampleDesc.Count==1 &&
            decodedDesc.Usage==D3D11_USAGE_DEFAULT && !decodedDesc.CPUAccessFlags && !decodedDesc.MiscFlags &&
            decodedDesc.BindFlags==(D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET) &&
            !std::memcmp(&decodedSurface,&request.surface,sizeof(decodedSurface));
    };
    if (request.surface.Format!=D3DDDIFMT_A8R8G8B8 || !bare(S_OK)) fail(__LINE__);
    BC250_GDI_PRIVATE gdi{}; gdi.Surface=request.surface; gdi.Magic=BC250_GDI_PRIVATE_MAGIC; gdi.Type=1;
    openAllocation.pPrivateDriverData=&gdi; openAllocation.PrivateDriverDataSize=sizeof(gdi);
    if (!bare(S_OK)) fail(__LINE__);
    for (unsigned long type:{0ul,2ul,3ul,4ul,5ul}) { gdi.Type=type; if (!bare(E_INVALIDARG)) fail(__LINE__); }
    gdi.Type=1; gdi.Flags=1;
    if (!bare(E_INVALIDARG)) fail(__LINE__);
    gdi.Flags=0; gdi.Magic=0;
    if (!bare(E_INVALIDARG)) fail(__LINE__);
    gdi.Magic=BC250_GDI_PRIVATE_MAGIC; gdi.Surface.Magic=0;
    if (!bare(E_INVALIDARG)) fail(__LINE__);
    gdi.Surface=request.surface; gdi.Surface.Format=D3DDDIFMT_X8R8G8B8;
    decodedDesc={};
    if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=S_OK ||
        decodedDesc.Format!=DXGI_FORMAT_B8G8R8X8_UNORM || decodedSurface.Format!=D3DDDIFMT_X8R8G8B8) fail(__LINE__);
    gdi.Surface=request.surface; gdi.Surface.Format=D3DDDIFMT_X8B8G8R8;
    if (!bare(E_NOTIMPL)) fail(__LINE__);
    gdi.Surface=request.surface; gdi.Surface.Pitch=256;
    if (!bare(E_INVALIDARG)) fail(__LINE__);
    gdi.Surface=request.surface; gdi.Surface.Size=gdi.Surface.Pitch*16;
    if (!bare(E_INVALIDARG)) fail(__LINE__);
    gdi.Surface=request.surface; openAllocation.PrivateDriverDataSize=40;
    if (!bare(E_INVALIDARG)) fail(__LINE__);
    openAllocation.PrivateDriverDataSize=sizeof(gdi);
    if (!bare(S_OK)) fail(__LINE__);
    openAllocation.pPrivateDriverData=&request.surface; openAllocation.PrivateDriverDataSize=sizeof(request.surface);
    // BD-058: non-kernel/non-OOM OpenResource refusals map to D3DDDIERR_APPLICATIONERROR instead of E_OUTOFMEMORY,
    // while genuine E_OUTOFMEMORY and device-lost statuses are preserved.
    if (unopenable_resource(E_INVALIDARG)!=D3DDDIERR_APPLICATIONERROR ||
        unopenable_resource(E_NOTIMPL)!=D3DDDIERR_APPLICATIONERROR ||
        unopenable_resource(E_FAIL)!=D3DDDIERR_APPLICATIONERROR ||
        unopenable_resource(E_UNEXPECTED)!=D3DDDIERR_APPLICATIONERROR ||
        unopenable_resource(E_OUTOFMEMORY)!=E_OUTOFMEMORY ||
        unopenable_resource(D3DDDIERR_DEVICEREMOVED)!=D3DDDIERR_DEVICEREMOVED ||
        unopenable_resource(DXGI_ERROR_DEVICE_REMOVED)!=D3DDDIERR_DEVICEREMOVED ||
        unopenable_resource(DXGI_ERROR_DEVICE_HUNG)!=D3DDDIERR_DEVICEREMOVED ||
        unopenable_resource(DXGI_ERROR_DEVICE_RESET)!=D3DDDIERR_DEVICEREMOVED ||
        ddi_open_resource_status(E_INVALIDARG)!=D3DDDIERR_APPLICATIONERROR ||
        ddi_open_resource_status(E_OUTOFMEMORY)!=E_OUTOFMEMORY ||
        ddi_open_resource_status(DXGI_ERROR_DEVICE_REMOVED)!=D3DDDIERR_DEVICEREMOVED) fail(__LINE__);
    // Legacy 12-byte E26R v1 and 16-byte E26R v2 resource records (CPU-UMD / RenderOnCpu=1 apps opened by DWM)
    // decode via decode_bare_allocation() using the valid 32-byte LB7A v1 allocation blob.
    {
        struct E26rV1 { unsigned long Magic,Version,Shared; };
        struct E26rV2 { unsigned long Magic,Version,Shared,Access; };
        static_assert(sizeof(E26rV1)==12 && sizeof(E26rV2)==16);
        auto legacyOpen=openArgs;
        BC250_SURFACE_RESOURCE_PRIVATE outRecord{};
        bool isBare=false;
        // 12-byte E26R v1 with BGRA8 LB7A
        E26rV1 v1{BC250_SURFACE_RESOURCE_MAGIC,1ul,1ul};
        legacyOpen.pPrivateDriverData=&v1; legacyOpen.PrivateDriverDataSize=sizeof(v1);
        decodedDesc={}; outRecord={}; isBare=false;
        if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc,nullptr,nullptr,&outRecord,&isBare)!=S_OK ||
            !isBare || decodedDesc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM ||
            decodedDesc.BindFlags!=(D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET) ||
            decodedDesc.Width!=65 || decodedDesc.Height!=17 ||
            outRecord.Magic!=BC250_SURFACE_RESOURCE_MAGIC || outRecord.Version!=1ul ||
            outRecord.Shared!=1ul || outRecord.Access!=0ul) fail(__LINE__);
        // 16-byte E26R v2 with PRIMARY access and X8R8G8B8 LB7A -> DXGI_FORMAT_B8G8R8X8_UNORM
        BC250_WDDM_ALLOCATION_PRIVATE x8Surface=request.surface;
        x8Surface.Format=D3DDDIFMT_X8R8G8B8;
        auto x8Alloc=openAllocation;
        x8Alloc.pPrivateDriverData=&x8Surface; x8Alloc.PrivateDriverDataSize=sizeof(x8Surface);
        E26rV2 v2{BC250_SURFACE_RESOURCE_MAGIC,2ul,1ul,BC250_SURFACE_RESOURCE_PRIMARY};
        legacyOpen.pOpenAllocationInfo2=&x8Alloc;
        legacyOpen.pPrivateDriverData=&v2; legacyOpen.PrivateDriverDataSize=sizeof(v2);
        decodedDesc={}; outRecord={}; isBare=false;
        if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc,nullptr,nullptr,&outRecord,&isBare)!=S_OK ||
            !isBare || decodedDesc.Format!=DXGI_FORMAT_B8G8R8X8_UNORM ||
            decodedSurface.Format!=D3DDDIFMT_X8R8G8B8 ||
            outRecord.Version!=2ul || outRecord.Shared!=1ul ||
            outRecord.Access!=BC250_SURFACE_RESOURCE_PRIMARY) fail(__LINE__);
        // Negative controls for legacy E26R records:
        // Wrong version for 12-byte or 16-byte size, v4 GPU-only, CROSS_ADAPTER, SCANOUT in v2, unknown access, Shared>1.
        E26rV1 badV1=v1; badV1.Version=2ul;
        legacyOpen.pOpenAllocationInfo2=&openAllocation;
        legacyOpen.pPrivateDriverData=&badV1; legacyOpen.PrivateDriverDataSize=sizeof(badV1);
        if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
        E26rV2 badV2=v2; badV2.Version=1ul;
        legacyOpen.pPrivateDriverData=&badV2; legacyOpen.PrivateDriverDataSize=sizeof(badV2);
        if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
        // 16-byte E26R v4 GPU-only record is never openable as a linear bare allocation.
        BC250_SURFACE_GPU_ONLY_RECORD gpuOnly{};
        if (!Bc250SurfaceGpuOnlyRecordInit(&gpuOnly,1ul)) fail(__LINE__);
        legacyOpen.pPrivateDriverData=&gpuOnly; legacyOpen.PrivateDriverDataSize=sizeof(gpuOnly);
        if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
        legacyOpen.pPrivateDriverData=&badV2; legacyOpen.PrivateDriverDataSize=sizeof(badV2);
        badV2=v2; badV2.Access=BC250_SURFACE_RESOURCE_CROSS_ADAPTER;
        if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
        badV2=v2; badV2.Access=BC250_SURFACE_RESOURCE_DISPLAYABLE|BC250_SURFACE_RESOURCE_SCANOUT; // DISPLAYABLE requires v3
        if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
        badV2=v2; badV2.Access=BC250_SURFACE_RESOURCE_SCANOUT; // SCANOUT without PRIMARY
        if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
        badV2=v2; badV2.Access=0x80ul; // unknown access bit
        if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
        badV2=v2; badV2.Shared=2ul; // Shared > 1
        if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
        // Legacy E26R v1/v2 paired with GDI1 cross-adapter allocation types (7/8) must be refused.
        for (unsigned long xaType:{7ul,8ul}) {
            BC250_GDI_PRIVATE xaBlob{};
            xaBlob.Surface=request.surface;
            xaBlob.Magic=BC250_GDI_PRIVATE_MAGIC;
            xaBlob.Type=xaType;
            auto xaAlloc=openAllocation;
            xaAlloc.pPrivateDriverData=&xaBlob; xaAlloc.PrivateDriverDataSize=sizeof(xaBlob);
            legacyOpen.pOpenAllocationInfo2=&xaAlloc;
            bool decXa=false;
            legacyOpen.pPrivateDriverData=&v1; legacyOpen.PrivateDriverDataSize=sizeof(v1);
            if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc,nullptr,&decXa)!=E_INVALIDARG || decXa)
                fail(__LINE__);
            legacyOpen.pPrivateDriverData=&v2; legacyOpen.PrivateDriverDataSize=sizeof(v2);
            if (decode_open_resource(legacyOpen,decodedSurface,decodedDesc,nullptr,&decXa)!=E_INVALIDARG || decXa)
                fail(__LINE__);
        }
    }
    // BD-408: DXGI_FORMAT_B8G8R8X8_UNORM and _SRGB round-trip through convert_runtime_resource (A8R8G8B8 storage
    // in LB7A, original DXGI format in E26R v3) and decode_open_resource.
    for (auto x8Format:{DXGI_FORMAT_B8G8R8X8_UNORM,DXGI_FORMAT_B8G8R8X8_UNORM_SRGB}) {
        auto x8Desc=runtimeDesc;
        x8Desc.pPrimaryDesc=nullptr;
        x8Desc.Format=x8Format;
        x8Desc.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D10_DDI_BIND_RENDER_TARGET|D3D10_DDI_BIND_PRESENT;
        x8Desc.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
        RuntimeSurfaceRequest x8Req{}; D3D11_TEXTURE2D_DESC1 x8Tex{};
        if (convert_runtime_resource(x8Desc,&rotateIdentity[0],x8Req,x8Tex)!=S_OK ||
            x8Req.surface.Format!=D3DDDIFMT_A8R8G8B8 || x8Req.texture.Format!=UINT(x8Format) ||
            x8Tex.Format!=x8Format) fail(__LINE__);
        auto x8Open=openArgs;
        D3DDDI_OPENALLOCATIONINFO2 x8OpenAlloc=openAllocation;
        x8OpenAlloc.pPrivateDriverData=&x8Req.surface; x8OpenAlloc.PrivateDriverDataSize=sizeof(x8Req.surface);
        x8Open.pOpenAllocationInfo2=&x8OpenAlloc;
        x8Open.pPrivateDriverData=&x8Req.texture; x8Open.PrivateDriverDataSize=sizeof(x8Req.texture);
        BC250_SURFACE_RESOURCE_PRIVATE outRecord{}; bool isBare=true;
        decodedDesc={};
        if (decode_open_resource(x8Open,decodedSurface,decodedDesc,nullptr,nullptr,&outRecord,&isBare)!=S_OK ||
            isBare || decodedDesc.Format!=x8Format || decodedSurface.Format!=D3DDDIFMT_A8R8G8B8 ||
            outRecord.Format!=UINT(x8Format)) fail(__LINE__);
    }
    // MPO format support helper (ddi-format.h): gated by bc250_scanout_mpo_format.
    {
        bc250_scanout_caps caps{BC250_SCANOUT_CAPS_MAGIC,BC250_SCANOUT_CAPS_VERSION,sizeof(bc250_scanout_caps),0,1920,1080};
        if (overlay_format_support(caps,DXGI_FORMAT_B8G8R8A8_UNORM)!=0) fail(__LINE__);
        caps.flags=BC250_SCANOUT_CAPS_MPO; // missing DIRECT_FLIP
        if (overlay_format_support(caps,DXGI_FORMAT_B8G8R8A8_UNORM)!=0) fail(__LINE__);
        caps.flags=BC250_SCANOUT_CAPS_DIRECT_FLIP; // missing MPO
        if (overlay_format_support(caps,DXGI_FORMAT_B8G8R8A8_UNORM)!=0) fail(__LINE__);
        caps.flags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_MPO;
        if (overlay_format_support(caps,DXGI_FORMAT_B8G8R8A8_UNORM)!=D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY ||
            overlay_format_support(caps,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)!=0 ||
            overlay_format_support(caps,DXGI_FORMAT_R8G8B8A8_UNORM)!=0 ||
            overlay_format_support(caps,DXGI_FORMAT_R10G10B10A2_UNORM)!=0 ||
            overlay_format_support(caps,DXGI_FORMAT_B8G8R8X8_UNORM)!=0 ||
            overlay_format_support(caps,DXGI_FORMAT_R16G16B16A16_FLOAT)!=0 ||
            overlay_format_support(caps,DXGI_FORMAT_A8_UNORM)!=0) fail(__LINE__);
        caps.flags|=BC250_SCANOUT_CAPS_PLANE_FORMATS;
        if (overlay_format_support(caps,DXGI_FORMAT_R8G8B8A8_UNORM)!=D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY ||
            overlay_format_support(caps,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)!=0 ||
            overlay_format_support(caps,DXGI_FORMAT_R10G10B10A2_UNORM)!=0) fail(__LINE__);
        caps.flags|=BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
        if (overlay_format_support(caps,DXGI_FORMAT_R10G10B10A2_UNORM)!=D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY ||
            overlay_format_support(caps,DXGI_FORMAT_R16G16B16A16_FLOAT)!=0) fail(__LINE__);
    }
    openArgs.PrivateDriverDataSize=sizeof(request.texture);
    // M14.1: the atlases DirectComposition shares (Task Manager: A8_UNORM 32x32, SRV|RT|PRESENT,
    // SHARED) and the other composed rows, at the row's pixel size: pitch = width * bytes rounded
    // up to 256, rows rounded up to 4, size rounded up to a page. A primary stays 8-bit.
    struct SharedCase { DXGI_FORMAT format; UINT width,height,d3dddi,pitch; UINT64 size; };
    const SharedCase sharedCases[]={
        {DXGI_FORMAT_A8_UNORM,32,32,D3DDDIFMT_A8,256,8192},
        {DXGI_FORMAT_A8_UNORM,300,17,D3DDDIFMT_A8,512,12288},
        {DXGI_FORMAT_R16G16B16A16_FLOAT,65,17,D3DDDIFMT_A16B16G16R16F,768,16384},
        {DXGI_FORMAT_R10G10B10A2_UNORM,65,17,D3DDDIFMT_A2B10G10R10,512,12288},
        {DXGI_FORMAT_B8G8R8A8_UNORM,1024,1024,D3DDDIFMT_A8R8G8B8,4096,4194304}};
    D3D10DDI_MIPINFO atlasMip{}; atlasMip.TexelDepth=1;
    auto atlasDesc=runtimeDesc; atlasDesc.pPrimaryDesc=nullptr; atlasDesc.pMipInfoList=&atlasMip;
    atlasDesc.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D10_DDI_BIND_RENDER_TARGET|D3D10_DDI_BIND_PRESENT;
    atlasDesc.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
    for (const auto &c:sharedCases) {
        atlasDesc.Format=c.format; atlasMip.TexelWidth=c.width; atlasMip.TexelHeight=c.height;
        if (convert_runtime_resource(atlasDesc,&rotateIdentity[0],request,importedDesc)!=S_OK ||
            request.primary || !request.shared || request.displayable || request.surface.Format!=c.d3dddi ||
            request.surface.Width!=c.width || request.surface.Height!=c.height ||
            request.surface.Pitch!=c.pitch || request.surface.Size!=c.size ||
            request.texture.Format!=UINT(c.format) || request.texture.Access || importedDesc.Format!=c.format ||
            importedDesc.BindFlags!=(D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET) || importedDesc.MiscFlags) fail(__LINE__);
        if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=S_OK || decodedDesc.Format!=c.format ||
            std::memcmp(&decodedSurface,&request.surface,sizeof(decodedSurface)) ||
            decodedDesc.BindFlags!=importedDesc.BindFlags || decodedDesc.Width!=c.width) fail(__LINE__);
        // A primary of every swap-chain row keeps the descriptor's VidPn source (dxgkrnl refuses a
        // D3D11 primary allocation without one, 343); A8 is no swap-chain format.
        atlasDesc.pPrimaryDesc=&primary;
        const bool atlasOnly=c.format==DXGI_FORMAT_A8_UNORM;
        const HRESULT hr=convert_runtime_resource(atlasDesc,&rotateIdentity[0],request,importedDesc);
        if (atlasOnly ? hr!=E_NOTIMPL :
            hr!=S_OK || !request.primary || request.surface.Format!=c.d3dddi || request.surface.Pitch!=c.pitch ||
            request.vidpn_source!=2u || request.texture.Access!=1u)
            fail(__LINE__);
        atlasDesc.pPrimaryDesc=nullptr;
    }
    // A reader takes the pixel size from the row, never 4: an FP16 surface described with a
    // 32-bit row, an A8 pitch below the row and a format the LB7A blob does not carry are refused.
    atlasDesc.Format=DXGI_FORMAT_R16G16B16A16_FLOAT; atlasMip.TexelWidth=65; atlasMip.TexelHeight=17;
    if (convert_runtime_resource(atlasDesc,&rotateIdentity[0],request,importedDesc)!=S_OK) fail(__LINE__);
    request.surface.Pitch=512; request.surface.Size=12288;
    if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
    request.surface.Pitch=772; request.surface.Size=16384;
    if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
    atlasDesc.Format=DXGI_FORMAT_A8_UNORM; atlasMip.TexelWidth=32; atlasMip.TexelHeight=32;
    if (convert_runtime_resource(atlasDesc,&rotateIdentity[0],request,importedDesc)!=S_OK) fail(__LINE__);
    request.surface.Pitch=16;
    if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
    request.surface.Pitch=256; request.surface.Format=D3DDDIFMT_A8R8G8B8;
    if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=E_INVALIDARG) fail(__LINE__);
    request.surface.Format=D3DDDIFMT_A8; request.texture.Format=DXGI_FORMAT_R8_UNORM;
    if (decode_open_resource(openArgs,decodedSurface,decodedDesc)!=E_NOTIMPL) fail(__LINE__);
    atlasDesc.Format=DXGI_FORMAT_R8_UNORM;
    if (convert_runtime_resource(atlasDesc,&rotateIdentity[0],request,importedDesc)!=E_NOTIMPL) fail(__LINE__);
    if (!table.pfnOpenResource || table.pfnCalcPrivateOpenedResourceSize(h,&openArgs)!=sizeof(DdiResource)) fail(__LINE__);
    DXGI1_2_DDI_BASE_FUNCTIONS resourceTable{}; install_dxgi_resource_ddi(resourceTable);
    owner.runtime().hDevice=&createIdentity; expected=&owner;
    owner.runtime().KTCallbacks.pfnSetPriorityCb=runtime_priority;
    owner.runtime().KTCallbacks.pfnQueryResidencyCb=runtime_residency;
    RuntimeSurface tracked[3]; DdiResource sharedResources[3]{}; DXGI_DDI_HRESOURCE sharedHandles[3]{};
    DXGI_DDI_RESIDENCY statuses[3]{};
    for (UINT i=0;i<3;++i) {
        tracked[i].owner=&owner.runtime(); tracked[i].phase=SurfacePhase::ready;
        tracked[i].allocation.allocation=61+i;
        tracked[i].texture.texture=reinterpret_cast<ID3D11Texture2D *>(&rotateIdentity[i]);
        sharedResources[i].object=tracked[i].texture.texture;
        sharedResources[i].runtime_surface=&tracked[i]; sharedResources[i].present_allocation=61+i;
        sharedHandles[i]=reinterpret_cast<DXGI_DDI_HRESOURCE>(&sharedResources[i]);
    }
    BOOL discarded[3]={9,9,9};
    DXGI_DDI_ARG_RECLAIMRESOURCES reclaimArgs{reinterpret_cast<DXGI_DDI_HDEVICE>(&storage),sharedHandles,discarded,3};
    DXGI_DDI_ARG_OFFERRESOURCES offerArgs{reclaimArgs.hDevice,sharedHandles,3,D3DDDI_OFFER_PRIORITY_NORMAL};
    if(!resourceTable.pfnOfferResources || !resourceTable.pfnReclaimResources ||
       resourceTable.pfnOfferResources(nullptr)!=E_INVALIDARG ||
       resourceTable.pfnReclaimResources(nullptr)!=E_INVALIDARG ||
       resourceTable.pfnOfferResources(&offerArgs)!=E_NOTIMPL ||
       resourceTable.pfnReclaimResources(&reclaimArgs)!=E_NOTIMPL) fail(__LINE__);
    owner.runtime().KTCallbacks.pfnOfferAllocationsCb=runtime_offer;
    owner.runtime().KTCallbacks.pfnReclaimAllocationsCb=runtime_reclaim;
    {
        RuntimeDomain::Scope scope(owner.runtime().domain);
        const D3DKMT_HANDLE handles[]={61,62,63};
        auto submit=[&]() { ++submitCalls; return S_OK; };
        const D3DDDI_OFFER_FLAGS plain{};
        if(offer_after_submit(owner.runtime(),handles,3,D3DDDI_OFFER_PRIORITY_NORMAL,plain,[](){return E_FAIL;})!=E_FAIL || offerCalls) fail(__LINE__);
        if(offer_after_submit(owner.runtime(),handles,3,D3DDDI_OFFER_PRIORITY_NORMAL,plain,submit)!=S_OK || offerCalls!=1) fail(__LINE__);
        residencyChangeResult=D3DDDIERR_DEVICEREMOVED;
        if(offer_after_submit(owner.runtime(),handles,3,D3DDDI_OFFER_PRIORITY_NORMAL,plain,submit)!=D3DDDIERR_DEVICEREMOVED || offerCalls!=2) fail(__LINE__);
    }
    if(resourceTable.pfnReclaimResources(&reclaimArgs)!=D3DDDIERR_DEVICEREMOVED || reclaimCalls!=1) fail(__LINE__);
    for(auto value:discarded) if(value!=9) fail(__LINE__);
    residencyChangeResult=S_OK;
    if(resourceTable.pfnReclaimResources(&reclaimArgs)!=S_OK || reclaimCalls!=2 || discarded[0] || !discarded[1] || discarded[2]) fail(__LINE__);
    reclaimArgs.pDiscarded=nullptr;
    if(resourceTable.pfnReclaimResources(&reclaimArgs)!=S_OK || reclaimCalls!=3) fail(__LINE__);
    sharedHandles[2]=sharedHandles[0];
    if(resourceTable.pfnReclaimResources(&reclaimArgs)!=E_INVALIDARG || reclaimCalls!=3 ||
       resourceTable.pfnOfferResources(&offerArgs)!=E_INVALIDARG || offerCalls!=2) fail(__LINE__);
    sharedHandles[2]=reinterpret_cast<DXGI_DDI_HRESOURCE>(&sharedResources[2]);
    offerArgs.Priority=static_cast<D3DDDI_OFFER_PRIORITY>(0);
    if(resourceTable.pfnOfferResources(&offerArgs)!=E_INVALIDARG || offerCalls!=2) fail(__LINE__);
    offerArgs.Priority=static_cast<D3DDDI_OFFER_PRIORITY>(D3DDDI_OFFER_PRIORITY_AUTO+1);
    if(resourceTable.pfnOfferResources(&offerArgs)!=E_INVALIDARG || offerCalls!=2) fail(__LINE__);
    offerArgs.Priority=D3DDDI_OFFER_PRIORITY_AUTO;
    if(resourceTable.pfnOfferResources(&offerArgs)!=E_FAIL || offerCalls!=2) fail(__LINE__); // accepted, no engine/context
    offerArgs.Priority=D3DDDI_OFFER_PRIORITY_NORMAL;
    if(resourceTable.pfnOfferResources(&offerArgs)!=E_FAIL || offerCalls!=2) fail(__LINE__); // no engine/context
    reclaimArgs.Resources=0; reclaimArgs.pResources=nullptr;
    if(resourceTable.pfnReclaimResources(&reclaimArgs)!=S_OK || reclaimCalls!=3 || owner.runtime().domain.entered()) fail(__LINE__);
    // Engine-private resources (no runtime surface): Offer, Reclaim and residency are hints and never fail a batch;
    // DXGI removes the device on a failed Offer (Task Manager's XAML looped on that, M14.1, 2026-10-01). Runtime
    // surfaces in the same batch still reach the kernel by allocation handle.
    {
        DdiResource privateResource{}; privateResource.object=reinterpret_cast<ID3D11Texture2D *>(&rotateIdentity[0]);
        DXGI_DDI_HRESOURCE mixed[4]={reinterpret_cast<DXGI_DDI_HRESOURCE>(&privateResource),
                                     sharedHandles[0],sharedHandles[1],sharedHandles[2]};
        BOOL kept[4]={9,9,9,9};
        DXGI_DDI_ARG_OFFERRESOURCES privateOffer{reclaimArgs.hDevice,mixed,1,D3DDDI_OFFER_PRIORITY_LOW};
        DXGI_DDI_ARG_RECLAIMRESOURCES mixedReclaim{reclaimArgs.hDevice,mixed,kept,4};
        DXGI_DDI_RESIDENCY privateStatus=static_cast<DXGI_DDI_RESIDENCY>(99);
        DXGI_DDI_ARG_QUERYRESOURCERESIDENCY privateResidency{reclaimArgs.hDevice,mixed,&privateStatus,1};
        const unsigned offers=offerCalls,reclaims=reclaimCalls,residencies=residencyCalls;
        if (resourceTable.pfnOfferResources(&privateOffer)!=S_OK || offerCalls!=offers ||
            resourceTable.pfnReclaimResources(&mixedReclaim)!=S_OK || reclaimCalls!=reclaims+1 ||
            kept[0] || kept[1] || !kept[2] || kept[3] ||
            resourceTable.pfnQueryResourceResidency(&privateResidency)!=S_OK || residencyCalls!=residencies ||
            privateStatus!=DXGI_DDI_RESIDENCY_FULLY_RESIDENT || owner.runtime().domain.entered()) fail(__LINE__);
        mixedReclaim.Resources=1; kept[0]=9;
        if (resourceTable.pfnReclaimResources(&mixedReclaim)!=S_OK || reclaimCalls!=reclaims+1 || kept[0]) fail(__LINE__);
    }
    // BD-309: an engine-private resource goes to the kernel when the engine and the ICD name its allocations, and its
    // reclaim reports what the kernel reports, to the runtime and to the engine (EndOffer). Every refusal of either
    // half leaves it a hint with nothing prepared. The kernel fakes record what they are given.
    {
        OfferEngine offerEngine; EngineOfferPath &path=owner.offer_path(); const EngineOfferPath savedPath=path;
        const auto savedOffer=owner.runtime().KTCallbacks.pfnOfferAllocationsCb;
        const auto savedReclaim=owner.runtime().KTCallbacks.pfnReclaimAllocationsCb;
        owner.runtime().KTCallbacks.pfnOfferAllocationsCb=engine_kernel_offer;
        owner.runtime().KTCallbacks.pfnReclaimAllocationsCb=engine_kernel_reclaim_lab;
        // The probe's device of the F-full arm: no runtime surface, so no paging queue before the first engine offer.
        SurfacePagingQueue &engineQueue=owner.surface_queue(); const SurfacePagingQueue savedQueue=engineQueue;
        engineQueue={};
        const auto savedCreateQueue=owner.runtime().KTCallbacks.pfnCreatePagingQueueCb;
        const auto savedDestroyQueue=owner.runtime().KTCallbacks.pfnDestroyPagingQueueCb;
        owner.runtime().KTCallbacks.pfnCreatePagingQueueCb=engine_queue_create;
        owner.runtime().KTCallbacks.pfnDestroyPagingQueueCb=engine_queue_destroy;
        owner.runtime().KTCallbacks.pfnReclaimAllocations2Cb=engine_kernel_reclaim2;
        engineQueueCompleted=0; engineReclaimFence=0;
        DdiResource engineResource{}; engineResource.object=reinterpret_cast<ID3D11Texture2D *>(&rotateIdentity[1]);
        DXGI_DDI_HRESOURCE one[1]={reinterpret_cast<DXGI_DDI_HRESOURCE>(&engineResource)};
        DXGI_DDI_ARG_OFFERRESOURCES engineOffer{reclaimArgs.hDevice,one,1,D3DDDI_OFFER_PRIORITY_NORMAL};
        BOOL gone[1]={9};
        DXGI_DDI_ARG_RECLAIMRESOURCES engineReclaim{reclaimArgs.hDevice,one,gone,1};
        auto prepare=[&](bool &taken) {
            RuntimeDomain::Scope scope(owner.runtime().domain);
            std::vector<D3DKMT_HANDLE> handles; taken=true;
            const HRESULT hr=engine_prepare_offer(owner,engineResource,handles,taken);
            if (taken && (handles.size()!=engineResource.engine_offered_count ||
                !std::equal(handles.begin(),handles.end(),engineResource.engine_offered))) fail(__LINE__);
            if (!taken && !handles.empty()) fail(__LINE__);
            return hr;
        };
        bool taken=false;
        // 1. The engine is there, the ICD query is not (an older ICD): no PrepareOffer, the resource is a hint.
        path.engine=&offerEngine; path.query=nullptr; path.device=offerDevice;
        if (prepare(taken)!=S_OK || taken || offerEngine.prepares) fail(__LINE__);
        path.query=offer_query;
        // 1b. Nothing is offered that cannot be reclaimed: without ReclaimAllocations2Cb, and when the paging queue
        //     cannot be created, the resource is a hint and PrepareOffer is not called.
        owner.runtime().KTCallbacks.pfnReclaimAllocations2Cb=nullptr;
        if (prepare(taken)!=S_OK || taken || offerEngine.prepares || engineQueueCreates || engineQueue.queue) fail(__LINE__);
        owner.runtime().KTCallbacks.pfnReclaimAllocations2Cb=engine_kernel_reclaim2;
        engineQueueResult=E_OUTOFMEMORY;
        if (prepare(taken)!=S_OK || taken || offerEngine.prepares || engineQueueCreates!=1 || engineQueue.queue)
            fail(__LINE__);
        engineQueueResult=S_OK;
        // 2. The positive path: one memory object, one allocation, nothing CPU-locked. The first engine offer of a
        //    device without a runtime surface creates its paging queue, once.
        if (prepare(taken)!=S_OK || !taken || offerEngine.prepares!=1 || queries!=1 || offerEngine.ends ||
            engineResource.engine_offered_count!=1 || engineResource.engine_offered[0]!=500) fail(__LINE__);
        if (engineQueueCreates!=2 || engineQueue.queue!=81 || engineQueue.sync!=82) fail(__LINE__);
        // 3. A second offer before the reclaim does not prepare again (the runtime never sends one; a hint if it did).
        if (prepare(taken)!=S_OK || taken || offerEngine.prepares!=1 || engineResource.engine_offered_count!=1 ||
            engineResource.engine_offered[0]!=500) fail(__LINE__);
        // 4. The reclaim: the kernel gets allocation 500, discards it, and the engine hears DISCARDED; the runtime too.
        kernelDiscard={TRUE};
        if (resourceTable.pfnReclaimResources(&engineReclaim)!=S_OK || kernelReclaims!=1 ||
            kernelReclaimed!=std::vector<D3DKMT_HANDLE>{500} || gone[0]!=TRUE || offerEngine.ends!=1 ||
            offerEngine.endFlags!=BC250_DXVK_END_OFFER_DISCARDED || offerEngine.ended!=engineResource.object ||
            engineResource.engine_offered_count) fail(__LINE__);
        // The reclaim went through ReclaimAllocations2Cb on that queue; the synchronous callback, which refuses on the
        // lab, was not called.
        if (syncEngineReclaims || engineQueueCreates!=2) fail(__LINE__);
        // 5. The control of (4): content kept, EndOffer without DISCARDED; and a second reclaim is a hint again.
        if (prepare(taken)!=S_OK || !taken) fail(__LINE__);
        kernelDiscard={FALSE}; gone[0]=9;
        if (resourceTable.pfnReclaimResources(&engineReclaim)!=S_OK || kernelReclaims!=2 || gone[0]!=FALSE ||
            offerEngine.ends!=2 || offerEngine.endFlags!=0u || engineResource.engine_offered_count) fail(__LINE__);
        gone[0]=9;
        if (resourceTable.pfnReclaimResources(&engineReclaim)!=S_OK || kernelReclaims!=2 || gone[0]!=FALSE ||
            offerEngine.ends!=2) fail(__LINE__);
        // 6. ReclaimResources1 reports DISCARDED for the resource whose allocation the kernel discarded.
        {
            DXGI1_6_1_DDI_BASE_FUNCTIONS table161{}; install_dxgi1_6_1_resource_ddi(table161);
            D3DDDI_RECLAIM_RESULT results[1]={static_cast<D3DDDI_RECLAIM_RESULT>(9)};
            DXGI_DDI_ARG_RECLAIMRESOURCES1 reclaim1{reclaimArgs.hDevice,one,results,1};
            if (prepare(taken)!=S_OK || !taken) fail(__LINE__);
            kernelDiscard={TRUE};
            if (table161.pfnReclaimResources1(&reclaim1)!=S_OK || kernelReclaims!=3 ||
                results[0]!=D3DDDI_RECLAIM_RESULT_DISCARDED || offerEngine.ends!=3 ||
                offerEngine.endFlags!=BC250_DXVK_END_OFFER_DISCARDED) fail(__LINE__);
        }
        // 7. A failed kernel reclaim leaves the resource offered: its memory is not usable, so no EndOffer; the next
        //    reclaim that succeeds ends it.
        if (prepare(taken)!=S_OK || !taken) fail(__LINE__);
        kernelReclaimResult=E_FAIL; kernelDiscard={FALSE}; gone[0]=9;
        if (resourceTable.pfnReclaimResources(&engineReclaim)!=E_FAIL || gone[0]!=9 || offerEngine.ends!=3 ||
            engineResource.engine_offered_count!=1) fail(__LINE__);
        kernelReclaimResult=S_OK;
        if (resourceTable.pfnReclaimResources(&engineReclaim)!=S_OK || offerEngine.ends!=4 || gone[0]!=FALSE ||
            engineResource.engine_offered_count) fail(__LINE__);
        // 8. EndOffer could not map the memory again: the device is lost, and the entry says so.
        if (prepare(taken)!=S_OK || !taken) fail(__LINE__);
        const bool lostBefore=owner.bridge().device_lost,reportedBefore=owner.bridge().lost_reported;
        offerEngine.endResult=E_OUTOFMEMORY;
        if (resourceTable.pfnReclaimResources(&engineReclaim)!=D3DDDIERR_DEVICEREMOVED || !owner.bridge().device_lost ||
            engineResource.engine_offered_count) fail(__LINE__);
        owner.bridge().device_lost=lostBefore; owner.bridge().lost_reported=reportedBefore; offerEngine.endResult=S_OK;
        // 9. Refusals, each a hint with nothing left prepared. The engine refuses (S_FALSE): no EndOffer is owed.
        unsigned ends=offerEngine.ends;
        offerEngine.prepareResult=S_FALSE;
        if (prepare(taken)!=S_OK || taken || offerEngine.ends!=ends) fail(__LINE__);
        // The engine reports the device lost: that is the status, nothing prepared.
        offerEngine.prepareResult=DXGI_ERROR_DEVICE_REMOVED;
        if (prepare(taken)!=DXGI_ERROR_DEVICE_REMOVED || taken || offerEngine.ends!=ends) fail(__LINE__);
        offerEngine.prepareResult=S_OK;
        // The ICD still holds a CPU lock of the allocation: not offerable, and PrepareOffer is ended at once.
        queryFlags=kMemoryAllocationCpuMapped;
        if (prepare(taken)!=S_OK || taken || offerEngine.ends!=++ends || offerEngine.endFlags!=0u) fail(__LINE__);
        queryFlags=0;
        // The ICD does not know the memory as one allocation (imported, sparse).
        offerQueryResult=VK_ERROR_FEATURE_NOT_PRESENT;
        if (prepare(taken)!=S_OK || taken || offerEngine.ends!=++ends) fail(__LINE__);
        offerQueryResult=VK_SUCCESS;
        // Two memory objects that name one allocation are not memory of their own.
        offerEngine.memories=2; querySame=true;
        if (prepare(taken)!=S_OK || taken || offerEngine.ends!=++ends) fail(__LINE__);
        querySame=false;
        // Two memory objects with two allocations: both go, in the engine's order.
        if (prepare(taken)!=S_OK || !taken || engineResource.engine_offered_count!=2 ||
            engineResource.engine_offered[0]!=500 || engineResource.engine_offered[1]!=501) fail(__LINE__);
        kernelDiscard={FALSE,TRUE}; gone[0]=9;
        if (resourceTable.pfnReclaimResources(&engineReclaim)!=S_OK ||
            kernelReclaimed!=std::vector<D3DKMT_HANDLE>({500,501}) || gone[0]!=TRUE ||
            offerEngine.endFlags!=BC250_DXVK_END_OFFER_DISCARDED || engineResource.engine_offered_count) fail(__LINE__);
        ends=offerEngine.ends;
        // More memory objects than the shell keeps: the engine refuses with S_FALSE.
        offerEngine.memories=DdiResource::kEngineOfferCapacity+1;
        if (prepare(taken)!=S_OK || taken || offerEngine.ends!=ends) fail(__LINE__);
        offerEngine.memories=1;
        // 10. The OfferResources entry: the allocation reaches the kernel's offer, and an offer that cannot happen
        //     (this owner has no context to flush, E_FAIL) ends PrepareOffer and offers nothing.
        const unsigned offersBefore=kernelOffers,preparesBefore=offerEngine.prepares;
        if (resourceTable.pfnOfferResources(&engineOffer)!=E_FAIL || offerEngine.prepares!=preparesBefore+1 ||
            kernelOffers!=offersBefore || offerEngine.ends!=ends+1 || engineResource.engine_offered_count)
            fail(__LINE__);
        // Without the engine half the same entry is the hint it was before BD-309: S_OK, nothing to the kernel.
        path.engine=nullptr;
        if (resourceTable.pfnOfferResources(&engineOffer)!=S_OK || offerEngine.prepares!=preparesBefore+1 ||
            kernelOffers!=offersBefore) fail(__LINE__);
        // 11. A batch of two engine resources with two memory objects each: A is allocations 500 and 501, B 516 and 517.
        path.engine=&offerEngine;
        DdiResource second{}; second.object=reinterpret_cast<ID3D11Texture2D *>(&rotateIdentity[2]);
        offerEngine.second=second.object; offerEngine.memories=2;
        DXGI_DDI_HRESOURCE two[2]={one[0],reinterpret_cast<DXGI_DDI_HRESOURCE>(&second)};
        DXGI_DDI_ARG_OFFERRESOURCES twoOffer{reclaimArgs.hDevice,two,2,D3DDDI_OFFER_PRIORITY_NORMAL};
        BOOL twoGone[2]={9,9};
        DXGI_DDI_ARG_RECLAIMRESOURCES twoReclaim{reclaimArgs.hDevice,two,twoGone,2};
        auto ended_as=[&](size_t i,const DdiResource &r,UINT flags) {
            return i<offerEngine.endLog.size() && offerEngine.endLog[i].first==r.object && offerEngine.endLog[i].second==flags;
        };
        auto prepare_both=[&]() {
            RuntimeDomain::Scope scope(owner.runtime().domain);
            std::vector<D3DKMT_HANDLE> handles; bool a=false,b=false;
            if (engine_prepare_offer(owner,engineResource,handles,a)!=S_OK || !a ||
                engine_prepare_offer(owner,second,handles,b)!=S_OK || !b ||
                handles!=std::vector<D3DKMT_HANDLE>({500,501,516,517})) fail(__LINE__);
            offerEngine.endLog.clear();
        };
        // 11a. The second PrepareOffer reports the device lost: the entry answers removal, the first resource is ended
        //      once without DISCARDED, the second owes no EndOffer, and nothing reaches the kernel.
        {
            const unsigned offers=kernelOffers; offerEngine.endLog.clear();
            offerEngine.failOn=second.object; offerEngine.failResult=DXGI_ERROR_DEVICE_REMOVED;
            if (resourceTable.pfnOfferResources(&twoOffer)!=D3DDDIERR_DEVICEREMOVED || kernelOffers!=offers ||
                offerEngine.endLog.size()!=1 || !ended_as(0,engineResource,0u) || engineResource.engine_offered_count ||
                second.engine_offered_count) fail(__LINE__);
            offerEngine.failOn=nullptr;
        }
        // 11b. Both prepared, then the offer cannot happen (no context to flush): both are ended, in batch order.
        {
            const unsigned offers=kernelOffers; offerEngine.endLog.clear();
            if (resourceTable.pfnOfferResources(&twoOffer)!=E_FAIL || kernelOffers!=offers || offerEngine.endLog.size()!=2 ||
                !ended_as(0,engineResource,0u) || !ended_as(1,second,0u) || engineResource.engine_offered_count ||
                second.engine_offered_count) fail(__LINE__);
        }
        // 11c. The reclaim of both: one callback for the four allocations, and each resource takes the OR of its own
        //      allocations' flags (B starts at the third flag). One discarded allocation is enough, in either position.
        {
            const std::vector<BOOL> answers[3]={{FALSE,FALSE,FALSE,TRUE},{TRUE,FALSE,FALSE,FALSE},{FALSE,FALSE,FALSE,FALSE}};
            for (const auto &answer:answers) {
                prepare_both(); kernelDiscard=answer; twoGone[0]=twoGone[1]=9;
                const BOOL a=answer[0]||answer[1],b=answer[2]||answer[3];
                if (resourceTable.pfnReclaimResources(&twoReclaim)!=S_OK ||
                    kernelReclaimed!=std::vector<D3DKMT_HANDLE>({500,501,516,517}) || twoGone[0]!=a || twoGone[1]!=b ||
                    offerEngine.endLog.size()!=2 || !ended_as(0,engineResource,a ? BC250_DXVK_END_OFFER_DISCARDED : 0u) ||
                    !ended_as(1,second,b ? BC250_DXVK_END_OFFER_DISCARDED : 0u) || engineResource.engine_offered_count ||
                    second.engine_offered_count) fail(__LINE__);
            }
        }
        offerEngine.second=nullptr; offerEngine.memories=1;
        // 12. The paging fence of an engine reclaim is ahead of the queue: the entry waits for it on the CPU.
        {
            const auto savedWait=owner.runtime().KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb;
            owner.runtime().KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb=engine_paging_wait;
            const unsigned syncBefore=syncEngineReclaims;
            // 12a. The wait fails: that is the entry's status. The memory is not known to be resident, so the resource
            //      stays offered with no EndOffer; the next reclaim whose wait succeeds ends it.
            if (prepare(taken)!=S_OK || !taken) fail(__LINE__);
            offerEngine.endLog.clear(); kernelDiscard={FALSE}; gone[0]=9;
            engineReclaimFence=engineQueueCompleted+3; engineWaitResult=E_OUTOFMEMORY;
            if (resourceTable.pfnReclaimResources(&engineReclaim)!=E_OUTOFMEMORY || engineWaits!=1 || gone[0]!=9 ||
                !offerEngine.endLog.empty() || engineResource.engine_offered_count!=1) fail(__LINE__);
            engineWaitResult=S_OK;
            if (resourceTable.pfnReclaimResources(&engineReclaim)!=S_OK || engineWaits!=2 ||
                engineQueueCompleted!=engineReclaimFence || gone[0]!=FALSE || offerEngine.endLog.size()!=1 ||
                !ended_as(0,engineResource,0u) || engineResource.engine_offered_count) fail(__LINE__);
            // 12b. A lost paging queue reads UINT64_MAX: removal without a wait, and the resource stays offered.
            if (prepare(taken)!=S_OK || !taken) fail(__LINE__);
            offerEngine.endLog.clear(); gone[0]=9;
            const UINT64 completed=engineQueueCompleted; engineQueueCompleted=UINT64_MAX; engineReclaimFence=completed+1;
            if (resourceTable.pfnReclaimResources(&engineReclaim)!=D3DDDIERR_DEVICEREMOVED || engineWaits!=2 ||
                gone[0]!=9 || !offerEngine.endLog.empty() || engineResource.engine_offered_count!=1) fail(__LINE__);
            engineQueueCompleted=engineReclaimFence;              // the fence is complete: no wait
            if (resourceTable.pfnReclaimResources(&engineReclaim)!=S_OK || engineWaits!=2 ||
                offerEngine.endLog.size()!=1 || engineResource.engine_offered_count) fail(__LINE__);
            if (syncEngineReclaims!=syncBefore) fail(__LINE__);
            owner.runtime().KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb=savedWait;
            engineReclaimFence=0;
        }
        path.engine=nullptr;
        // Reclaim2 refused (step 7) is the only way to the synchronous callback, and it was taken once.
        if (syncEngineReclaims!=1 || engineQueueCreates!=2) fail(__LINE__);
        // 13. BD-372: OfferResources1 with AllowDecommit, and NOT_COMMITTED at the reclaim.
        {
            auto &callbacks=owner.runtime().KTCallbacks;
            DXGI1_6_1_DDI_BASE_FUNCTIONS table161{}; install_dxgi1_6_1_resource_ddi(table161);
            D3DDDI_OFFER_FLAGS decommit{}; decommit.AllowDecommit=1;
            // 13a. The flag goes to the kernel only where the reclaim can report a decommit: both new callbacks and
            //      the paging queue. The reserved bits never go. Without the flag nothing changes.
            {
                D3DDDI_OFFER_FLAGS all{}; all.Value=~0u;
                if (kernel_offer_flags(owner.runtime(),81,decommit).Value) fail(__LINE__);      // no new callback
                callbacks.pfnOfferAllocations2Cb=engine_kernel_offer2;
                if (kernel_offer_flags(owner.runtime(),81,decommit).Value) fail(__LINE__);      // no Reclaim3
                callbacks.pfnReclaimAllocations3Cb=engine_kernel_reclaim3;
                if (kernel_offer_flags(owner.runtime(),0,decommit).Value) fail(__LINE__);       // no paging queue
                if (kernel_offer_flags(owner.runtime(),81,D3DDDI_OFFER_FLAGS{}).Value) fail(__LINE__);
                if (kernel_offer_flags(owner.runtime(),81,decommit).Value!=decommit.Value ||
                    kernel_offer_flags(owner.runtime(),81,all).Value!=decommit.Value) fail(__LINE__);
                callbacks.pfnOfferAllocations2Cb=nullptr;
                if (kernel_offer_flags(owner.runtime(),81,decommit).Value) fail(__LINE__);      // no Offer2
                callbacks.pfnOfferAllocations2Cb=engine_kernel_offer2;
            }
            // 13b. The kernel offer: with the flag through OfferAllocations2Cb (flag, priority and handles as given),
            //      without it through OfferAllocationsCb as before. No callback for the flag: E_NOTIMPL before the
            //      submission. A failed submission offers nothing; a removal of OfferAllocations2Cb is the answer.
            {
                RuntimeDomain::Scope scope(owner.runtime().domain);
                const D3DKMT_HANDLE handles[]={500,501};
                unsigned submits=0; auto submit=[&]() { ++submits; return S_OK; };
                const unsigned plainBefore=kernelOffers;
                if (offer_after_submit(owner.runtime(),handles,2,D3DDDI_OFFER_PRIORITY_LOW,decommit,submit)!=S_OK ||
                    submits!=1 || kernelOffers2!=1 || kernelOffers!=plainBefore ||
                    kernelOffered2!=std::vector<D3DKMT_HANDLE>({500,501}) || kernelOfferFlags.Value!=decommit.Value ||
                    kernelOfferPriority!=D3DDDI_OFFER_PRIORITY_LOW) fail(__LINE__);
                if (offer_after_submit(owner.runtime(),handles,2,D3DDDI_OFFER_PRIORITY_NORMAL,D3DDDI_OFFER_FLAGS{},
                        submit)!=S_OK || submits!=2 || kernelOffers2!=1 || kernelOffers!=plainBefore+1 ||
                    kernelOffered!=std::vector<D3DKMT_HANDLE>({500,501})) fail(__LINE__);
                if (offer_after_submit(owner.runtime(),handles,2,D3DDDI_OFFER_PRIORITY_NORMAL,decommit,
                        [](){return E_FAIL;})!=E_FAIL || kernelOffers2!=1) fail(__LINE__);
                kernelOffer2Result=D3DDDIERR_DEVICEREMOVED;
                if (offer_after_submit(owner.runtime(),handles,2,D3DDDI_OFFER_PRIORITY_NORMAL,decommit,submit)!=
                    D3DDDIERR_DEVICEREMOVED || kernelOffers2!=2) fail(__LINE__);
                kernelOffer2Result=S_OK;
                callbacks.pfnOfferAllocations2Cb=nullptr;
                if (offer_after_submit(owner.runtime(),handles,2,D3DDDI_OFFER_PRIORITY_NORMAL,decommit,submit)!=
                    E_NOTIMPL || submits!=3 || kernelOffers2!=2) fail(__LINE__);
                callbacks.pfnOfferAllocations2Cb=engine_kernel_offer2;
            }
            path.engine=&offerEngine; offerEngine.memories=1; offerEngine.second=nullptr;
            const D3DDDI_RECLAIM_RESULT unset=static_cast<D3DDDI_RECLAIM_RESULT>(9);
            D3DDDI_RECLAIM_RESULT results[1]={unset};
            DXGI_DDI_ARG_RECLAIMRESOURCES1 reclaim1{reclaimArgs.hDevice,one,results,1};
            const unsigned reclaims2Before=kernelReclaims,syncBefore=syncEngineReclaims;
            // 13c. With ReclaimAllocations3Cb the reclaim takes it, on the paging queue, and each kernel answer is the
            //      resource's result: OK ends the offer plainly, DISCARDED ends it as discarded.
            for (D3DDDI_RECLAIM_RESULT answer:{D3DDDI_RECLAIM_RESULT_OK,D3DDDI_RECLAIM_RESULT_DISCARDED}) {
                if (prepare(taken)!=S_OK || !taken) fail(__LINE__);
                offerEngine.endLog.clear(); kernelResults={answer}; results[0]=unset;
                const unsigned threes=kernelReclaims3;
                if (table161.pfnReclaimResources1(&reclaim1)!=S_OK || kernelReclaims3!=threes+1 ||
                    kernelReclaimed!=std::vector<D3DKMT_HANDLE>{500} || results[0]!=answer ||
                    offerEngine.endLog.size()!=1 ||
                    !ended_as(0,engineResource,answer==D3DDDI_RECLAIM_RESULT_DISCARDED ? BC250_DXVK_END_OFFER_DISCARDED : 0u) ||
                    engineResource.engine_offered_count || engineResource.engine_decommitted) fail(__LINE__);
            }
            // 13d. Failures leave the resource offered and not decommitted, whatever the kernel wrote: a removal, and
            //      a paging-fence wait that fails. The next reclaim that succeeds gives the answer.
            if (prepare(taken)!=S_OK || !taken) fail(__LINE__);
            offerEngine.endLog.clear(); kernelResults={D3DDDI_RECLAIM_RESULT_NOT_COMMITTED};
            kernelReclaim3Result=D3DDDIERR_DEVICEREMOVED; results[0]=unset;
            if (table161.pfnReclaimResources1(&reclaim1)!=D3DDDIERR_DEVICEREMOVED || results[0]!=unset ||
                !offerEngine.endLog.empty() || engineResource.engine_offered_count!=1 ||
                engineResource.engine_decommitted) fail(__LINE__);
            kernelReclaim3Result=S_OK;
            {
                const auto savedWait=callbacks.pfnWaitForSynchronizationObjectFromCpuCb;
                callbacks.pfnWaitForSynchronizationObjectFromCpuCb=engine_paging_wait;
                engineReclaimFence=engineQueueCompleted+2; engineWaitResult=E_OUTOFMEMORY;
                if (table161.pfnReclaimResources1(&reclaim1)!=E_OUTOFMEMORY || results[0]!=unset ||
                    !offerEngine.endLog.empty() || engineResource.engine_offered_count!=1 ||
                    engineResource.engine_decommitted) fail(__LINE__);
                engineWaitResult=S_OK;
                callbacks.pfnWaitForSynchronizationObjectFromCpuCb=savedWait;
            }
            // 13e. NOT_COMMITTED: the result is reported, the engine gets no EndOffer (its memory has no backing), and
            //      the resource is decommitted for good. The paging fence of (13d) completes now.
            {
                const auto savedWait=callbacks.pfnWaitForSynchronizationObjectFromCpuCb;
                callbacks.pfnWaitForSynchronizationObjectFromCpuCb=engine_paging_wait;
                if (table161.pfnReclaimResources1(&reclaim1)!=S_OK || results[0]!=D3DDDI_RECLAIM_RESULT_NOT_COMMITTED ||
                    !offerEngine.endLog.empty() || engineResource.engine_offered_count ||
                    !engineResource.engine_decommitted) fail(__LINE__);
                callbacks.pfnWaitForSynchronizationObjectFromCpuCb=savedWait;
                engineReclaimFence=0;
            }
            // 13f. Later calls on that resource: a reclaim reports NOT_COMMITTED again without a kernel call (the
            //      DXGI 1.2 entry reports it discarded), an offer is a hint that prepares nothing, and nothing ends it.
            {
                const unsigned threes=kernelReclaims3,prepares=offerEngine.prepares;
                results[0]=unset; gone[0]=9;
                if (table161.pfnReclaimResources1(&reclaim1)!=S_OK || results[0]!=D3DDDI_RECLAIM_RESULT_NOT_COMMITTED ||
                    resourceTable.pfnReclaimResources(&engineReclaim)!=S_OK || gone[0]!=TRUE ||
                    kernelReclaims3!=threes) fail(__LINE__);
                reclaim1.pResults=nullptr;
                if (table161.pfnReclaimResources1(&reclaim1)!=S_OK || kernelReclaims3!=threes) fail(__LINE__);
                reclaim1.pResults=results;
                DXGI_DDI_ARG_OFFERRESOURCES1 offer1{}; offer1.hDevice=reclaimArgs.hDevice; offer1.pResources=one;
                offer1.Resources=1; offer1.Priority=D3DDDI_OFFER_PRIORITY_NORMAL; offer1.Flags=decommit;
                if (prepare(taken)!=S_OK || taken || table161.pfnOfferResources1(&offer1)!=S_OK ||
                    offerEngine.prepares!=prepares || kernelOffers2!=2 || !offerEngine.endLog.empty() ||
                    engineResource.engine_offered_count) fail(__LINE__);
            }
            // 13g. A mixed batch: a runtime surface (61), A (500, 501), B (516, 517) and a hint. One callback for the
            //      five allocations; each engine resource takes its worst answer. A: OK and NOT_COMMITTED, so
            //      NOT_COMMITTED and no EndOffer. B: DISCARDED and OK, so DISCARDED with EndOffer DISCARDED. The
            //      surface takes its own answer, the hint OK. The DXGI 1.2 entry gives the same batch as flags.
            {
                DdiResource a{},b{},hint{};
                a.object=reinterpret_cast<ID3D11Texture2D *>(&rotateIdentity[1]);
                b.object=reinterpret_cast<ID3D11Texture2D *>(&rotateIdentity[2]);
                hint.object=reinterpret_cast<ID3D11Texture2D *>(&rotateIdentity[0]);
                offerEngine.second=b.object; offerEngine.memories=2;
                DXGI_DDI_HRESOURCE batch[4]={sharedHandles[0],reinterpret_cast<DXGI_DDI_HRESOURCE>(&a),
                    reinterpret_cast<DXGI_DDI_HRESOURCE>(&b),reinterpret_cast<DXGI_DDI_HRESOURCE>(&hint)};
                auto prepare_ab=[&]() {
                    RuntimeDomain::Scope scope(owner.runtime().domain);
                    std::vector<D3DKMT_HANDLE> handles; bool ta=false,tb=false;
                    if (engine_prepare_offer(owner,a,handles,ta)!=S_OK || !ta ||
                        engine_prepare_offer(owner,b,handles,tb)!=S_OK || !tb) fail(__LINE__);
                    offerEngine.endLog.clear();
                };
                prepare_ab();
                kernelResults={D3DDDI_RECLAIM_RESULT_DISCARDED,D3DDDI_RECLAIM_RESULT_OK,
                               D3DDDI_RECLAIM_RESULT_NOT_COMMITTED,D3DDDI_RECLAIM_RESULT_DISCARDED,
                               D3DDDI_RECLAIM_RESULT_OK};
                D3DDDI_RECLAIM_RESULT four[4]; for (auto &value:four) value=static_cast<D3DDDI_RECLAIM_RESULT>(9);
                DXGI_DDI_ARG_RECLAIMRESOURCES1 mixed1{reclaimArgs.hDevice,batch,four,4};
                if (table161.pfnReclaimResources1(&mixed1)!=S_OK ||
                    kernelReclaimed!=std::vector<D3DKMT_HANDLE>({61,500,501,516,517}) ||
                    four[0]!=D3DDDI_RECLAIM_RESULT_DISCARDED || four[1]!=D3DDDI_RECLAIM_RESULT_NOT_COMMITTED ||
                    four[2]!=D3DDDI_RECLAIM_RESULT_DISCARDED || four[3]!=D3DDDI_RECLAIM_RESULT_OK ||
                    offerEngine.endLog.size()!=1 || !ended_as(0,b,BC250_DXVK_END_OFFER_DISCARDED) ||
                    !a.engine_decommitted || a.engine_offered_count || b.engine_decommitted || b.engine_offered_count ||
                    hint.engine_decommitted) fail(__LINE__);
                // The DXGI 1.2 entry on the same kind of batch: a value outside the enumeration counts as
                // NOT_COMMITTED (a discarded flag there), and A, decommitted above, is reported without a kernel answer.
                {
                    RuntimeDomain::Scope scope(owner.runtime().domain);
                    std::vector<D3DKMT_HANDLE> handles; bool tb=false;
                    if (engine_prepare_offer(owner,b,handles,tb)!=S_OK || !tb) fail(__LINE__);
                    offerEngine.endLog.clear();
                }
                kernelResults={D3DDDI_RECLAIM_RESULT_OK,static_cast<D3DDDI_RECLAIM_RESULT>(7),D3DDDI_RECLAIM_RESULT_OK};
                BOOL flags[4]={9,9,9,9};
                DXGI_DDI_ARG_RECLAIMRESOURCES mixed{reclaimArgs.hDevice,batch,flags,4};
                if (resourceTable.pfnReclaimResources(&mixed)!=S_OK ||
                    kernelReclaimed!=std::vector<D3DKMT_HANDLE>({61,516,517}) || flags[0]!=FALSE || flags[1]!=TRUE ||
                    flags[2]!=TRUE || flags[3]!=FALSE || !offerEngine.endLog.empty() || !b.engine_decommitted)
                    fail(__LINE__);
                offerEngine.second=nullptr; offerEngine.memories=1;
            }
            // 13h. BD-373: a packed engine resource (suballocated: PrepareOffer answers S_FALSE) offered with
            //      AllowDecommit and reclaimed. It never reaches the kernel, owes no EndOffer, and both reclaim
            //      entries report its content kept (OK, not discarded), without a kernel call.
            {
                DdiResource packed{}; packed.object=reinterpret_cast<ID3D11Texture2D *>(&rotateIdentity[0]);
                DXGI_DDI_HRESOURCE alone[1]={reinterpret_cast<DXGI_DDI_HRESOURCE>(&packed)};
                DXGI_DDI_ARG_OFFERRESOURCES1 offer1{}; offer1.hDevice=reclaimArgs.hDevice; offer1.pResources=alone;
                offer1.Resources=1; offer1.Priority=D3DDDI_OFFER_PRIORITY_LOW; offer1.Flags=decommit;
                const unsigned prepares=offerEngine.prepares,offers2=kernelOffers2,offers=kernelOffers,
                    threes=kernelReclaims3;
                offerEngine.prepareResult=S_FALSE; offerEngine.endLog.clear();
                if (table161.pfnOfferResources1(&offer1)!=S_OK || offerEngine.prepares!=prepares+1 ||
                    kernelOffers2!=offers2 || kernelOffers!=offers || packed.engine_offered_count ||
                    packed.engine_decommitted) fail(__LINE__);
                offerEngine.prepareResult=S_OK;
                D3DDDI_RECLAIM_RESULT kept[1]={unset};
                DXGI_DDI_ARG_RECLAIMRESOURCES1 packedReclaim1{reclaimArgs.hDevice,alone,kept,1};
                BOOL packedGone[1]={9};
                DXGI_DDI_ARG_RECLAIMRESOURCES packedReclaim{reclaimArgs.hDevice,alone,packedGone,1};
                if (table161.pfnReclaimResources1(&packedReclaim1)!=S_OK || kept[0]!=D3DDDI_RECLAIM_RESULT_OK ||
                    resourceTable.pfnReclaimResources(&packedReclaim)!=S_OK || packedGone[0]!=FALSE ||
                    kernelReclaims3!=threes || !offerEngine.endLog.empty() || packed.engine_decommitted) fail(__LINE__);
            }
            // 13i. Neither the Reclaim2 nor the synchronous callback was called while Reclaim3 was there.
            if (kernelReclaims!=reclaims2Before || syncEngineReclaims!=syncBefore) fail(__LINE__);
            path.engine=nullptr;
            callbacks.pfnOfferAllocations2Cb=nullptr; callbacks.pfnReclaimAllocations3Cb=nullptr;
        }
        path=savedPath;
        engineQueue=savedQueue;
        owner.runtime().KTCallbacks.pfnCreatePagingQueueCb=savedCreateQueue;
        owner.runtime().KTCallbacks.pfnDestroyPagingQueueCb=savedDestroyQueue;
        owner.runtime().KTCallbacks.pfnReclaimAllocations2Cb=nullptr;
        owner.runtime().KTCallbacks.pfnOfferAllocationsCb=savedOffer;
        owner.runtime().KTCallbacks.pfnReclaimAllocationsCb=savedReclaim;
        if (owner.runtime().domain.entered()) fail(__LINE__);
    }
    // BD-283 follow-up: the line allowance of a long-lived process. Start-up lines first, then a few in each minute,
    // and the next line let through carries the count of the lines the minute limit skipped.
    {
        LineAllowance a{3,2}; unsigned skipped=9; bool last=true;
        if (!a.take(5,skipped,last) || skipped || last || !a.take(5,skipped,last) || last ||
            !a.take(5,skipped,last) || !last) fail(__LINE__);                    // the third is the last start-up line
        if (!a.take(5,skipped,last) || skipped || last || !a.take(5,skipped,last) || skipped) fail(__LINE__);
        if (a.take(5,skipped,last) || a.take(5,skipped,last) || a.take(5,skipped,last)) fail(__LINE__);
        if (!a.take(6,skipped,last) || skipped!=3 || last) fail(__LINE__);       // a new minute reports the three
        if (!a.take(6,skipped,last) || skipped || a.take(6,skipped,last)) fail(__LINE__);
        if (!a.take(9,skipped,last) || skipped!=1) fail(__LINE__);               // hours later, still lines
        LineAllowance none{0,0};
        if (none.take(1,skipped,last) || none.take(2,skipped,last)) fail(__LINE__);
    }
    // BD-283, trim -> reuse: a hidden ShellExperienceHost offers its surfaces, and the first Reclaim when it is shown
    // again got E_FAIL from the synchronous ReclaimAllocationsCb; d3d11.dll removed the device for it, Reason 6
    // (20261101T230251Z). With the surface paging queue the shell reclaims with ReclaimAllocations2Cb on that queue
    // and waits for its paging fence. The synchronous callback is the second try. Every success is S_OK.
    {
        SurfacePagingQueue &queue=owner.surface_queue(); const SurfacePagingQueue saved=queue;
        queue.queue=71; queue.sync=72; queue.cpu=&pagingCompleted; pagingCompleted=5;
        const D3DKMT_HANDLE handles[]={61,62,63};
        auto trim=[&]() {
            RuntimeDomain::Scope scope(owner.runtime().domain);
            // The offer fake shares its answer with the synchronous reclaim fake; the offer always succeeds here.
            const unsigned offers=offerCalls; const HRESULT later=residencyChangeResult; residencyChangeResult=S_OK;
            if (offer_after_submit(owner.runtime(),handles,3,D3DDDI_OFFER_PRIORITY_NORMAL,D3DDDI_OFFER_FLAGS{},[](){return S_OK;})!=S_OK ||
                offerCalls!=offers+1) fail(__LINE__);
            residencyChangeResult=later;
        };
        BOOL back[3]={9,9,9}; reclaimArgs.pDiscarded=back; reclaimArgs.Resources=3; reclaimArgs.pResources=sharedHandles;
        unsigned syncCalls=reclaimCalls;
        // The lab sequence on the old path: no Reclaim2, the synchronous callback refuses, the entry fails.
        trim(); residencyChangeResult=E_FAIL;
        if (resourceTable.pfnReclaimResources(&reclaimArgs)!=E_FAIL || reclaimCalls!=++syncCalls || reclaim2Calls)
            fail(__LINE__);
        owner.runtime().KTCallbacks.pfnReclaimAllocations2Cb=runtime_reclaim2;
        owner.runtime().KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb=runtime_paging_wait;
        // The same sequence on the paging queue: the fence is already complete, so no wait and no synchronous call.
        trim(); reclaim2Fence=5;
        if (resourceTable.pfnReclaimResources(&reclaimArgs)!=S_OK || reclaim2Calls!=1 || pagingWaitCalls ||
            reclaimCalls!=syncCalls || back[0] || back[1] || !back[2]) fail(__LINE__);
        // A paging fence ahead of the queue: the entry waits for it. E_PENDING is accepted as MakeResidentCb defines it.
        for (HRESULT accepted:{S_OK,E_PENDING}) {
            trim(); reclaim2Result=accepted; reclaim2Fence=pagingCompleted+4; pagingSignal=reclaim2Fence;
            const unsigned waits=pagingWaitCalls;
            if (resourceTable.pfnReclaimResources(&reclaimArgs)!=S_OK || pagingWaitCalls!=waits+1 ||
                pagingCompleted!=reclaim2Fence || reclaimCalls!=syncCalls) fail(__LINE__);
        }
        // A refused wait is the entry's status: the allocations are not known to be resident.
        trim(); reclaim2Result=S_OK; reclaim2Fence=pagingCompleted+1; pagingWaitResult=E_OUTOFMEMORY;
        if (resourceTable.pfnReclaimResources(&reclaimArgs)!=E_OUTOFMEMORY || reclaimCalls!=syncCalls) fail(__LINE__);
        pagingWaitResult=S_OK; pagingSignal=0;
        // Reclaim2 refuses: the synchronous callback takes the batch, and its discarded flags are the answer.
        trim(); reclaim2Result=E_FAIL; residencyChangeResult=S_OK; for (auto &value:back) value=9;
        if (resourceTable.pfnReclaimResources(&reclaimArgs)!=S_OK || reclaimCalls!=++syncCalls ||
            back[0] || !back[1] || back[2]) fail(__LINE__);
        // Both refuse: the status of the synchronous callback.
        residencyChangeResult=E_FAIL;
        if (resourceTable.pfnReclaimResources(&reclaimArgs)!=E_FAIL || reclaimCalls!=++syncCalls) fail(__LINE__);
        // Removal from Reclaim2 is final: no second try.
        reclaim2Result=D3DDDIERR_DEVICEREMOVED; residencyChangeResult=S_OK;
        if (resourceTable.pfnReclaimResources(&reclaimArgs)!=D3DDDIERR_DEVICEREMOVED || reclaimCalls!=syncCalls)
            fail(__LINE__);
        // A lost paging queue reads UINT64_MAX: removal, without a wait.
        reclaim2Result=S_OK; reclaim2Fence=7; pagingCompleted=UINT64_MAX; const unsigned waits=pagingWaitCalls;
        if (resourceTable.pfnReclaimResources(&reclaimArgs)!=D3DDDIERR_DEVICEREMOVED || pagingWaitCalls!=waits)
            fail(__LINE__);
        // ReclaimResources1 takes the same path and reports the discarded allocation per resource.
        pagingCompleted=9; reclaim2Fence=9;
        DXGI1_6_1_DDI_BASE_FUNCTIONS table161{}; install_dxgi1_6_1_resource_ddi(table161);
        D3DDDI_RECLAIM_RESULT results[3]={D3DDDI_RECLAIM_RESULT_NOT_COMMITTED,D3DDDI_RECLAIM_RESULT_NOT_COMMITTED,
                                          D3DDDI_RECLAIM_RESULT_NOT_COMMITTED};
        DXGI_DDI_ARG_RECLAIMRESOURCES1 reclaim1{}; reclaim1.hDevice=reclaimArgs.hDevice;
        reclaim1.pResources=sharedHandles; reclaim1.Resources=3; reclaim1.pResults=results;
        const unsigned seconds=reclaim2Calls;
        trim();
        if (!table161.pfnReclaimResources1 || table161.pfnReclaimResources1(&reclaim1)!=S_OK || reclaim2Calls!=seconds+1 ||
            results[0]!=D3DDDI_RECLAIM_RESULT_OK || results[1]!=D3DDDI_RECLAIM_RESULT_OK ||
            results[2]!=D3DDDI_RECLAIM_RESULT_DISCARDED || owner.runtime().domain.entered()) fail(__LINE__);
        owner.runtime().KTCallbacks.pfnReclaimAllocations2Cb=nullptr;
        owner.runtime().KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb=nullptr;
        queue=saved; residencyChangeResult=S_OK; reclaim2Result=S_OK;
    }
    DXGI_DDI_ARG_SETDISPLAYMODE modeArgs{reinterpret_cast<DXGI_DDI_HDEVICE>(&storage),sharedHandles[0],0};
    if (!resourceTable.pfnSetDisplayMode || resourceTable.pfnSetDisplayMode(nullptr)!=E_INVALIDARG ||
        resourceTable.pfnSetDisplayMode(&modeArgs)!=E_NOTIMPL || displayModeCalls) fail(__LINE__);
    owner.runtime().KTCallbacks.pfnSetDisplayModeCb=runtime_display_mode;
    if (resourceTable.pfnSetDisplayMode(&modeArgs)!=S_OK || displayModeCalls!=1 ||
        owner.runtime().domain.entered()) fail(__LINE__);
    displayModeResult=DXGI_ERROR_DEVICE_REMOVED;
    if (resourceTable.pfnSetDisplayMode(&modeArgs)!=D3DDDIERR_DEVICEREMOVED || displayModeCalls!=2) fail(__LINE__);
    displayModeResult=E_INVALIDARG;
    if (resourceTable.pfnSetDisplayMode(&modeArgs)!=E_INVALIDARG || displayModeCalls!=3) fail(__LINE__);
    modeArgs.SubResourceIndex=1;
    if (resourceTable.pfnSetDisplayMode(&modeArgs)!=E_INVALIDARG || displayModeCalls!=3) fail(__LINE__);
    modeArgs.SubResourceIndex=0; sharedResources[0].present_subresource=1;
    if (resourceTable.pfnSetDisplayMode(&modeArgs)!=E_INVALIDARG || displayModeCalls!=3) fail(__LINE__);
    sharedResources[0].present_subresource=0; tracked[0].owner=&foreignRuntime;
    if (resourceTable.pfnSetDisplayMode(&modeArgs)!=E_INVALIDARG || displayModeCalls!=3) fail(__LINE__);
    tracked[0].owner=&owner.runtime(); tracked[0].phase=SurfacePhase::closing;
    if (resourceTable.pfnSetDisplayMode(&modeArgs)!=E_INVALIDARG || displayModeCalls!=3) fail(__LINE__);
    tracked[0].phase=SurfacePhase::ready;
    DXGI_DDI_ARG_SETRESOURCEPRIORITY priorityArgs{reinterpret_cast<DXGI_DDI_HDEVICE>(&storage),sharedHandles[0],7};
    if (resourceTable.pfnSetResourcePriority(&priorityArgs)!=S_OK || priorityCalls!=1 || owner.runtime().domain.entered()) fail(__LINE__);
    DXGI_DDI_ARG_QUERYRESOURCERESIDENCY residencyArgs{priorityArgs.hDevice,sharedHandles,statuses,3};
    // BD-198: the residency is in the statuses and the entry returns S_OK, whatever the residency; d3d11 removes the
    // device for any nonzero return (S_NOT_RESIDENT and S_RESIDENT_IN_SHARED_MEMORY included).
    if (resourceTable.pfnQueryResourceResidency(&residencyArgs)!=S_OK || residencyCalls!=1 ||
        statuses[0]!=DXGI_DDI_RESIDENCY_FULLY_RESIDENT || statuses[1]!=DXGI_DDI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY ||
        statuses[2]!=DXGI_DDI_RESIDENCY_EVICTED_TO_DISK || owner.runtime().domain.entered()) fail(__LINE__);
    // A failed callback is still a failure, and the statuses stay as they were.
    residencyMode=1;
    for (auto &value:statuses) value=static_cast<DXGI_DDI_RESIDENCY>(99);
    if (resourceTable.pfnQueryResourceResidency(&residencyArgs)!=E_FAIL) fail(__LINE__);
    for (auto value:statuses) if (static_cast<int>(value)!=99) fail(__LINE__);
    // A status the callback does not define claims no GPU-local residency, and the query still succeeds.
    residencyMode=2;
    if (resourceTable.pfnQueryResourceResidency(&residencyArgs)!=S_OK ||
        statuses[0]!=DXGI_DDI_RESIDENCY_FULLY_RESIDENT || statuses[1]!=DXGI_DDI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY ||
        statuses[2]!=DXGI_DDI_RESIDENCY_EVICTED_TO_DISK) fail(__LINE__);
    residencyMode=3;
    if (resourceTable.pfnQueryResourceResidency(&residencyArgs)!=S_OK) fail(__LINE__);
    residencyMode=4;
    if (resourceTable.pfnQueryResourceResidency(&residencyArgs)!=S_OK ||
        statuses[1]!=DXGI_DDI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY) fail(__LINE__);
    tracked[1].owner=&foreignRuntime;
    if (resourceTable.pfnQueryResourceResidency(&residencyArgs)!=E_INVALIDARG || residencyCalls!=5) fail(__LINE__);
    sharedResources[0].runtime_surface=nullptr; // Engine-private: SetResourcePriority is a hint, no callback.
    if (resourceTable.pfnSetResourcePriority(&priorityArgs)!=S_OK || priorityCalls!=1 ||
        resourceTable.pfnResolveSharedResource(nullptr)!=E_INVALIDARG) fail(__LINE__);
    // BD-198: an engine-private resource passes the allocation check of a resolve and goes to the engine wait (it
    // returned E_NOTIMPL before, which the runtime turns into a device removal). This harness has no engine, so the
    // entry stops at E_FAIL; a resource of no object is still refused.
    DXGI_DDI_ARG_RESOLVESHAREDRESOURCE resolveArgs{priorityArgs.hDevice,sharedHandles[0]};
    if (resourceTable.pfnResolveSharedResource(&resolveArgs)!=E_FAIL) fail(__LINE__);
    DdiResource noObject{}; resolveArgs.hResource=reinterpret_cast<DXGI_DDI_HRESOURCE>(&noObject);
    if (resourceTable.pfnResolveSharedResource(&resolveArgs)!=E_INVALIDARG) fail(__LINE__);
    UINT64 adapterLuid=77;
    if(query_adapter_identity(nullptr,adapter_query,adapterLuid)!=E_INVALIDARG ||
        query_adapter_identity(&createIdentity,nullptr,adapterLuid)!=E_INVALIDARG || adapterLuid!=77) fail(__LINE__);
    for(adapterMode=1;adapterMode<=6;++adapterMode) {
        if(query_adapter_identity(&createIdentity,adapter_query,adapterLuid)!=
            (adapterMode==1 ? E_OUTOFMEMORY : DXGI_ERROR_UNSUPPORTED) || adapterLuid!=77) fail(__LINE__);
    }
    adapterMode=0;
    if(query_adapter_identity(&createIdentity,adapter_query,adapterLuid)!=S_OK ||
        adapterLuid!=0xffffff8512345678ull) fail(__LINE__);
    UINT32 versionCount=0; UINT64 versions[2]={123,456};
    // An FL11 adapter offers the D3D11.1 table alone, whatever the WDDM 2.2 switch says.
    for (int wddm22=0;wddm22<2;++wddm22) {
        const DdiLevel newest=newest_ddi_level({D3D_FEATURE_LEVEL_11_1,true,KMT_DRIVERVERSION_WDDM_3_0,wddm22!=0,wddm22!=0});
        if (newest!=DdiLevel::d3d11_1) fail(__LINE__);
        versionCount=0; versions[0]=123; versions[1]=456;
        if (supported_ddi_versions(newest,nullptr,versions)!=E_INVALIDARG ||
            supported_ddi_versions(newest,&versionCount,nullptr)!=S_OK || versionCount!=1) fail(__LINE__);
        versionCount=0;
        if (supported_ddi_versions(newest,&versionCount,versions)!=HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) ||
            versionCount!=0 || versions[0]!=123 || versions[1]!=456) fail(__LINE__);
        versionCount=2;
        if (supported_ddi_versions(newest,&versionCount,versions)!=S_OK || versionCount!=1 ||
            versions[0]!=D3D11_1_DDI_SUPPORTED || versions[1]!=456) fail(__LINE__);
    }
    const D3D_FEATURE_LEVEL featureLevels[]={D3D_FEATURE_LEVEL_10_0,D3D_FEATURE_LEVEL_10_1,D3D_FEATURE_LEVEL_11_0,D3D_FEATURE_LEVEL_11_1};
    for (UINT pipeline=0;pipeline<32;++pipeline) {
        const UINT flags=((pipeline&7)<<D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT)|
            ((pipeline&24)<<D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT2)|
            D3D10DDI_CREATEDEVICE_FLAG_DISABLE_EXTRA_THREAD_CREATION|D3D11DDI_CREATEDEVICE_FLAG_SINGLETHREADED;
        D3D_FEATURE_LEVEL chosen=D3D_FEATURE_LEVEL_9_1;
        HRESULT status=requested_feature_level(flags,chosen);
        if (pipeline<4) { if (status!=S_OK || chosen!=featureLevels[pipeline]) fail(__LINE__); }
        else if (status!=E_INVALIDARG || chosen!=D3D_FEATURE_LEVEL_9_1) fail(__LINE__);
    }
    AdapterConfiguration configuration{L"P:/BC-250/scratch/m14/missing-adapter-engine.dll",
        L"P:/BC-250/scratch/m14/missing-adapter-icd.dll",advertised};
    D3D10_2DDI_ADAPTERFUNCS adapterTable{};std::memset(&adapterTable,0xA5,sizeof(adapterTable));
    const auto untouchedAdapterTable=adapterTable;
    D3DDDI_ADAPTERCALLBACKS adapterCallbacks{};adapterCallbacks.pfnQueryAdapterInfoCb=adapter_query;
    D3D10DDIARG_OPENADAPTER adapterArgs{};adapterArgs.pAdapterFuncs_2=&adapterTable;
    adapterArgs.pAdapterCallbacks=&adapterCallbacks;
    adapterArgs.hRTAdapter.handle=&createIdentity;
    adapterArgs.hAdapter.pDrvPrivate=&createIdentity;
    adapterMode=1;
    if(open_render_adapter(adapterArgs,configuration)!=E_OUTOFMEMORY ||
       adapterArgs.hAdapter.pDrvPrivate!=&createIdentity ||
       std::memcmp(&adapterTable,&untouchedAdapterTable,sizeof(adapterTable))) fail(__LINE__);
    adapterMode=2;
    if(open_render_adapter(adapterArgs,configuration)!=DXGI_ERROR_UNSUPPORTED ||
       adapterArgs.hAdapter.pDrvPrivate!=&createIdentity ||
       std::memcmp(&adapterTable,&untouchedAdapterTable,sizeof(adapterTable))) fail(__LINE__);
    adapterMode=0;
    if(open_render_adapter(adapterArgs,configuration)!=S_OK || adapterArgs.hAdapter.pDrvPrivate==&createIdentity) fail(__LINE__);
    UINT32 adapterVersions=0;
    if(adapterTable.pfnGetSupportedVersions(adapterArgs.hAdapter,&adapterVersions,nullptr)!=S_OK || adapterVersions!=1) fail(__LINE__);
    D3D11DDI_3DPIPELINESUPPORT_CAPS adapterPipelines{};
    D3D10_2DDIARG_GETCAPS adapterCapsArgs{};adapterCapsArgs.Type=D3D11DDICAPS_3DPIPELINESUPPORT;
    adapterCapsArgs.pData=&adapterPipelines;adapterCapsArgs.DataSize=sizeof(adapterPipelines);
    if(adapterTable.pfnGetCaps(adapterArgs.hAdapter,&adapterCapsArgs)!=S_OK || adapterPipelines.Caps!=7) fail(__LINE__);
    D3D10DDIARG_CALCPRIVATEDEVICESIZE sizeArgs{};sizeArgs.Interface=D3D11_1_DDI_INTERFACE_VERSION;sizeArgs.Flags=createArgs.Flags;
    if(adapterTable.pfnCalcPrivateDeviceSize(adapterArgs.hAdapter,&sizeArgs)!=sizeof(DdiDeviceHandle)) fail(__LINE__);
    sizeArgs.Version=1u<<16;
    if(adapterTable.pfnCalcPrivateDeviceSize(adapterArgs.hAdapter,&sizeArgs)) fail(__LINE__);
    // Open and GetCaps work without loading either missing DLL. Only CreateDevice
    // attempts the load, and its failure cannot publish device function tables.
    HRESULT missingModules=adapterTable.pfnCreateDevice(adapterArgs.hAdapter,&createArgs);
    if(SUCCEEDED(missingModules) || newHandle.owner ||
       std::memcmp(&unchangedTable,&originalTable,sizeof(unchangedTable)) ||
       std::memcmp(&unchangedDxgi,&originalDxgi,sizeof(unchangedDxgi))) fail(__LINE__);
    // A failed outer CreateDevice is no launch: the recent-launch note was not taken.
    if(amdgpu_wddm::recent_launch::noted.load()) fail(__LINE__);
    if(adapterTable.pfnCloseAdapter(adapterArgs.hAdapter)!=S_OK) fail(__LINE__);
    // Shell Performance Wave 1: live mock DeviceOwner + ID3D11Device5 + ID3D11DeviceContext4 tests covering:
    // 1. OMSetRenderTargets (uavCount==0 fast path, cached uav_limit, zero per-call GetFeatureLevel).
    // 2. Stack-buffer bind paths (SRV/UAV/VB/SO/CB/Sampler) for count==0 (nullptr), count==1, count==limit.
    // 3. UpdateSubresourceUP / DefaultConstantBufferUpdateSubresourceUP (0 TakeDeferredError on live hot path,
    //    device-lost rejection, and Flush catching deferred errors latched by DXVK).
    // 4. pfnDiscard forwarding to DiscardResource / DiscardView / DiscardView1 and safe no-ops on null/unknown.
    {
        struct PerfMockDevice final : ID3D11Device5 {
            ULONG refs=1;
            D3D_FEATURE_LEVEL fl=D3D_FEATURE_LEVEL_11_1;
            unsigned getFeatureLevelCalls=0;
            unsigned getRemovedReasonCalls=0;
            HRESULT removedReason=S_OK;
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
                if (id==__uuidof(ID3D11Device5) || id==__uuidof(ID3D11Device) || id==__uuidof(IUnknown)) {
                    *out=static_cast<ID3D11Device5 *>(this); AddRef(); return S_OK;
                }
                *out=nullptr; return E_NOINTERFACE;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
            ULONG STDMETHODCALLTYPE Release() override { return --refs; }
            HRESULT STDMETHODCALLTYPE CreateBuffer(const D3D11_BUFFER_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Buffer **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture1D(const D3D11_TEXTURE1D_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture1D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture2D(const D3D11_TEXTURE2D_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture2D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture3D(const D3D11_TEXTURE3D_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture3D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateShaderResourceView(ID3D11Resource *,const D3D11_SHADER_RESOURCE_VIEW_DESC *,ID3D11ShaderResourceView **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D11Resource *,const D3D11_UNORDERED_ACCESS_VIEW_DESC *,ID3D11UnorderedAccessView **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateRenderTargetView(ID3D11Resource *,const D3D11_RENDER_TARGET_VIEW_DESC *,ID3D11RenderTargetView **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDepthStencilView(ID3D11Resource *,const D3D11_DEPTH_STENCIL_VIEW_DESC *,ID3D11DepthStencilView **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateInputLayout(const D3D11_INPUT_ELEMENT_DESC *,UINT,const void *,SIZE_T,ID3D11InputLayout **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateVertexShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11VertexShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateGeometryShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11GeometryShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateGeometryShaderWithStreamOutput(const void *,SIZE_T,const D3D11_SO_DECLARATION_ENTRY *,UINT,const UINT *,UINT,UINT,ID3D11ClassLinkage *,ID3D11GeometryShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreatePixelShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11PixelShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateHullShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11HullShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDomainShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11DomainShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateComputeShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11ComputeShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateClassLinkage(ID3D11ClassLinkage **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateBlendState(const D3D11_BLEND_DESC *,ID3D11BlendState **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC *,ID3D11DepthStencilState **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateRasterizerState(const D3D11_RASTERIZER_DESC *,ID3D11RasterizerState **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateSamplerState(const D3D11_SAMPLER_DESC *,ID3D11SamplerState **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateQuery(const D3D11_QUERY_DESC *,ID3D11Query **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreatePredicate(const D3D11_QUERY_DESC *,ID3D11Predicate **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateCounter(const D3D11_COUNTER_DESC *,ID3D11Counter **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDeferredContext(UINT,ID3D11DeviceContext **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE OpenSharedResource(HANDLE,REFIID,void **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CheckFormatSupport(DXGI_FORMAT,UINT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels(DXGI_FORMAT,UINT,UINT *) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE CheckCounterInfo(D3D11_COUNTER_INFO *) override {}
            HRESULT STDMETHODCALLTYPE CheckCounter(const D3D11_COUNTER_DESC *,D3D11_COUNTER_TYPE *,UINT *,LPSTR,UINT *,LPSTR,UINT *,LPSTR,UINT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D11_FEATURE,void *,UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
            D3D_FEATURE_LEVEL STDMETHODCALLTYPE GetFeatureLevel() override { ++getFeatureLevelCalls; return fl; }
            UINT STDMETHODCALLTYPE GetCreationFlags() override { return 0; }
            HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { ++getRemovedReasonCalls; return removedReason; }
            void STDMETHODCALLTYPE GetImmediateContext(ID3D11DeviceContext **) override {}
            HRESULT STDMETHODCALLTYPE SetExceptionMode(UINT) override { return E_NOTIMPL; }
            UINT STDMETHODCALLTYPE GetExceptionMode() override { return 0; }
            void STDMETHODCALLTYPE GetImmediateContext1(ID3D11DeviceContext1 **) override {}
            HRESULT STDMETHODCALLTYPE CreateDeferredContext1(UINT,ID3D11DeviceContext1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateBlendState1(const D3D11_BLEND_DESC1 *,ID3D11BlendState1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateRasterizerState1(const D3D11_RASTERIZER_DESC1 *,ID3D11RasterizerState1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDeviceContextState(UINT,const D3D_FEATURE_LEVEL *,UINT,UINT,REFIID,D3D_FEATURE_LEVEL *,ID3DDeviceContextState **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE OpenSharedResource1(HANDLE,REFIID,void **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE OpenSharedResourceByName(LPCWSTR,DWORD,REFIID,void **) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE GetImmediateContext2(ID3D11DeviceContext2 **) override {}
            HRESULT STDMETHODCALLTYPE CreateDeferredContext2(UINT,ID3D11DeviceContext2 **) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE GetResourceTiling(ID3D11Resource *,UINT *,D3D11_PACKED_MIP_DESC *,D3D11_TILE_SHAPE *,UINT *,UINT,D3D11_SUBRESOURCE_TILING *) override {}
            HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels1(DXGI_FORMAT,UINT,UINT,UINT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture2D1(const D3D11_TEXTURE2D_DESC1 *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture2D1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture3D1(const D3D11_TEXTURE3D_DESC1 *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture3D1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateRasterizerState2(const D3D11_RASTERIZER_DESC2 *,ID3D11RasterizerState2 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateShaderResourceView1(ID3D11Resource *,const D3D11_SHADER_RESOURCE_VIEW_DESC1 *,ID3D11ShaderResourceView1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView1(ID3D11Resource *,const D3D11_UNORDERED_ACCESS_VIEW_DESC1 *,ID3D11UnorderedAccessView1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateRenderTargetView1(ID3D11Resource *,const D3D11_RENDER_TARGET_VIEW_DESC1 *,ID3D11RenderTargetView1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateQuery1(const D3D11_QUERY_DESC1 *,ID3D11Query1 **) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE GetImmediateContext3(ID3D11DeviceContext3 **) override {}
            HRESULT STDMETHODCALLTYPE CreateDeferredContext3(UINT,ID3D11DeviceContext3 **) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE WriteToSubresource(ID3D11Resource *,UINT,const D3D11_BOX *,const void *,UINT,UINT) override {}
            void STDMETHODCALLTYPE ReadFromSubresource(void *,UINT,UINT,ID3D11Resource *,UINT,const D3D11_BOX *) override {}
            HRESULT STDMETHODCALLTYPE RegisterDeviceRemovedEvent(HANDLE,DWORD *) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE UnregisterDeviceRemoved(DWORD) override {}
            HRESULT STDMETHODCALLTYPE OpenSharedFence(HANDLE,REFIID,void **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateFence(UINT64,D3D11_FENCE_FLAG,REFIID,void **) override { return E_NOTIMPL; }
        };
        struct PerfMockContext final : ID3D11DeviceContext4 {
            ULONG refs=1;
            unsigned omRtvOnlyCalls=0,omRtvUavCalls=0;
            UINT lastNumRtvs=99,lastUavStart=99,lastNumUavs=99;
            bool lastRtvPtrNull=false,lastCounterPtrNull=false;
            std::vector<ID3D11RenderTargetView *> lastRtvs;
            ID3D11DepthStencilView *lastDsv=nullptr;
            std::vector<ID3D11UnorderedAccessView *> lastOmUavs;
            std::vector<UINT> lastOmCounters;

            unsigned psSrvCalls=0,csUavCalls=0,iaVbCalls=0,iaIbCalls=0,soCalls=0,vsCbCalls=0,psSampCalls=0;
            unsigned drawCalls=0,drawIdxCalls=0,drawInstCalls=0,drawIdxInstCalls=0,dispatchCalls=0;
            unsigned mapCalls=0,unmapCalls=0;
            ID3D11Resource *lastMapRes=nullptr,*lastUnmapRes=nullptr;
            UINT lastMapSub=99,lastUnmapSub=99,lastMapFlags=99;
            D3D11_MAP lastMapType=D3D11_MAP_READ;
            HRESULT nextMapHr=S_OK;
            void *nextMapPtr=nullptr;
            UINT nextMapRowPitch=64,nextMapDepthPitch=64;
            bool lastDomainEntered=false;
            uint32_t lastMxcsrInCall=0;
            const RuntimeDomain *watchDomain=nullptr;
            UINT lastBindFirst=99,lastBindCount=99;
            bool lastBindPtrNull=false;
            std::vector<void *> lastBound;
            UINT lastStride=0,lastOffset=0,lastFirstConst=0,lastNumConst=0,lastUavInitCount=0;

            unsigned updateCalls=0,flushCalls=0;
            ID3D11Resource *lastUpdateDst=nullptr;
            unsigned discardResCalls=0,discardViewCalls=0,discardView1Calls=0;
            ID3D11Resource *lastDiscardRes=nullptr;
            ID3D11View *lastDiscardView=nullptr;
            const D3D11_RECT *lastDiscardRects=nullptr;
            UINT lastDiscardRectCount=0;

            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
                if (id==__uuidof(ID3D11DeviceContext4) || id==__uuidof(ID3D11DeviceContext) || id==__uuidof(IUnknown)) {
                    *out=static_cast<ID3D11DeviceContext4 *>(this); AddRef(); return S_OK;
                }
                *out=nullptr; return E_NOINTERFACE;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
            ULONG STDMETHODCALLTYPE Release() override { return --refs; }
            void STDMETHODCALLTYPE GetDevice(ID3D11Device **) override {}
            HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE VSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE PSSetShaderResources(UINT first,UINT count,ID3D11ShaderResourceView *const *views) override {
                ++psSrvCalls; lastBindFirst=first; lastBindCount=count; lastBindPtrNull=(views==nullptr);
                lastBound.clear(); for (UINT i=0;i<count;++i) lastBound.push_back(views[i]);
                if (watchDomain) lastDomainEntered=watchDomain->entered();
#if BC250_UMD_SSE_CONTROL
                lastMxcsrInCall=_mm_getcsr();
#endif
            }
            void STDMETHODCALLTYPE PSSetShader(ID3D11PixelShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE PSSetSamplers(UINT first,UINT count,ID3D11SamplerState *const *samplers) override {
                ++psSampCalls; lastBindFirst=first; lastBindCount=count; lastBindPtrNull=(samplers==nullptr);
                lastBound.clear(); for (UINT i=0;i<count;++i) lastBound.push_back(samplers[i]);
                if (watchDomain) lastDomainEntered=watchDomain->entered();
            }
            void STDMETHODCALLTYPE VSSetShader(ID3D11VertexShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE DrawIndexed(UINT,UINT,INT) override {
                ++drawIdxCalls;
                if (watchDomain) lastDomainEntered=watchDomain->entered();
#if BC250_UMD_SSE_CONTROL
                lastMxcsrInCall=_mm_getcsr();
#endif
            }
            void STDMETHODCALLTYPE Draw(UINT,UINT) override {
                ++drawCalls;
                if (watchDomain) lastDomainEntered=watchDomain->entered();
            }
            HRESULT STDMETHODCALLTYPE Map(ID3D11Resource *res,UINT sub,D3D11_MAP type,UINT flags,D3D11_MAPPED_SUBRESOURCE *out) override {
                ++mapCalls; lastMapRes=res; lastMapSub=sub; lastMapType=type; lastMapFlags=flags;
                if (watchDomain) lastDomainEntered=watchDomain->entered();
#if BC250_UMD_SSE_CONTROL
                lastMxcsrInCall=_mm_getcsr();
#endif
                if (FAILED(nextMapHr)) return nextMapHr;
                if (out) { out->pData=nextMapPtr; out->RowPitch=nextMapRowPitch; out->DepthPitch=nextMapDepthPitch; }
                return nextMapHr;
            }
            void STDMETHODCALLTYPE Unmap(ID3D11Resource *res,UINT sub) override {
                ++unmapCalls; lastUnmapRes=res; lastUnmapSub=sub;
                if (watchDomain) lastDomainEntered=watchDomain->entered();
            }
            void STDMETHODCALLTYPE PSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE IASetInputLayout(ID3D11InputLayout *) override {}
            void STDMETHODCALLTYPE IASetVertexBuffers(UINT first,UINT count,ID3D11Buffer *const *bufs,const UINT *strides,const UINT *offsets) override {
                ++iaVbCalls; lastBindFirst=first; lastBindCount=count; lastBindPtrNull=(bufs==nullptr);
                lastBound.clear(); for (UINT i=0;i<count;++i) lastBound.push_back(bufs[i]);
                lastStride=(count && strides) ? strides[0] : 0; lastOffset=(count && offsets) ? offsets[0] : 0;
                if (watchDomain) lastDomainEntered=watchDomain->entered();
            }
            void STDMETHODCALLTYPE IASetIndexBuffer(ID3D11Buffer *buf,DXGI_FORMAT,UINT) override {
                ++iaIbCalls; lastBound.clear(); lastBound.push_back(buf);
                if (watchDomain) lastDomainEntered=watchDomain->entered();
            }
            void STDMETHODCALLTYPE DrawIndexedInstanced(UINT,UINT,UINT,INT,UINT) override {
                ++drawIdxInstCalls;
                if (watchDomain) lastDomainEntered=watchDomain->entered();
            }
            void STDMETHODCALLTYPE DrawInstanced(UINT,UINT,UINT,UINT) override {
                ++drawInstCalls;
                if (watchDomain) lastDomainEntered=watchDomain->entered();
            }
            void STDMETHODCALLTYPE GSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE GSSetShader(ID3D11GeometryShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY) override {}
            void STDMETHODCALLTYPE VSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE VSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE Begin(ID3D11Asynchronous *) override {}
            void STDMETHODCALLTYPE End(ID3D11Asynchronous *) override {}
            HRESULT STDMETHODCALLTYPE GetData(ID3D11Asynchronous *,void *,UINT,UINT) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE SetPredication(ID3D11Predicate *,BOOL) override {}
            void STDMETHODCALLTYPE GSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE GSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE OMSetRenderTargets(UINT numViews,ID3D11RenderTargetView *const *rtvs,ID3D11DepthStencilView *dsv) override {
                ++omRtvOnlyCalls; lastNumRtvs=numViews; lastRtvPtrNull=(rtvs==nullptr); lastDsv=dsv;
                lastRtvs.assign(rtvs,rtvs ? rtvs+numViews : nullptr);
            }
            void STDMETHODCALLTYPE OMSetRenderTargetsAndUnorderedAccessViews(UINT numRtvs,ID3D11RenderTargetView *const *rtvs,
                ID3D11DepthStencilView *dsv,UINT uavStart,UINT numUavs,ID3D11UnorderedAccessView *const *uavs,const UINT *counters) override {
                ++omRtvUavCalls; lastNumRtvs=numRtvs; lastRtvPtrNull=(rtvs==nullptr); lastDsv=dsv;
                lastRtvs.assign(rtvs,rtvs ? rtvs+numRtvs : nullptr);
                lastUavStart=uavStart; lastNumUavs=numUavs; lastCounterPtrNull=(counters==nullptr);
                lastOmUavs.assign(uavs,uavs ? uavs+numUavs : nullptr);
                lastOmCounters.clear(); if (counters) lastOmCounters.assign(counters,counters+numUavs);
            }
            void STDMETHODCALLTYPE OMSetBlendState(ID3D11BlendState *,const FLOAT[4],UINT) override {}
            void STDMETHODCALLTYPE OMSetDepthStencilState(ID3D11DepthStencilState *,UINT) override {}
            void STDMETHODCALLTYPE SOSetTargets(UINT count,ID3D11Buffer *const *bufs,const UINT *) override {
                ++soCalls; lastBindCount=count; lastBindPtrNull=(bufs==nullptr);
            }
            void STDMETHODCALLTYPE DrawAuto() override {}
            void STDMETHODCALLTYPE DrawIndexedInstancedIndirect(ID3D11Buffer *,UINT) override {}
            void STDMETHODCALLTYPE DrawInstancedIndirect(ID3D11Buffer *,UINT) override {}
            void STDMETHODCALLTYPE Dispatch(UINT,UINT,UINT) override {
                ++dispatchCalls;
                if (watchDomain) lastDomainEntered=watchDomain->entered();
            }
            void STDMETHODCALLTYPE DispatchIndirect(ID3D11Buffer *,UINT) override {}
            void STDMETHODCALLTYPE RSSetState(ID3D11RasterizerState *) override {}
            void STDMETHODCALLTYPE RSSetViewports(UINT,const D3D11_VIEWPORT *) override {}
            void STDMETHODCALLTYPE RSSetScissorRects(UINT,const D3D11_RECT *) override {}
            void STDMETHODCALLTYPE CopySubresourceRegion(ID3D11Resource *,UINT,UINT,UINT,UINT,ID3D11Resource *,UINT,const D3D11_BOX *) override {}
            void STDMETHODCALLTYPE CopyResource(ID3D11Resource *,ID3D11Resource *) override {}
            void STDMETHODCALLTYPE UpdateSubresource(ID3D11Resource *,UINT,const D3D11_BOX *,const void *,UINT,UINT) override {}
            void STDMETHODCALLTYPE CopyStructureCount(ID3D11Buffer *,UINT,ID3D11UnorderedAccessView *) override {}
            void STDMETHODCALLTYPE ClearRenderTargetView(ID3D11RenderTargetView *,const FLOAT[4]) override {}
            void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(ID3D11UnorderedAccessView *,const UINT[4]) override {}
            void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(ID3D11UnorderedAccessView *,const FLOAT[4]) override {}
            void STDMETHODCALLTYPE ClearDepthStencilView(ID3D11DepthStencilView *,UINT,FLOAT,UINT8) override {}
            void STDMETHODCALLTYPE GenerateMips(ID3D11ShaderResourceView *) override {}
            void STDMETHODCALLTYPE SetResourceMinLOD(ID3D11Resource *,FLOAT) override {}
            FLOAT STDMETHODCALLTYPE GetResourceMinLOD(ID3D11Resource *) override { return 0.0f; }
            void STDMETHODCALLTYPE ResolveSubresource(ID3D11Resource *,UINT,ID3D11Resource *,UINT,DXGI_FORMAT) override {}
            void STDMETHODCALLTYPE ExecuteCommandList(ID3D11CommandList *,BOOL) override {}
            void STDMETHODCALLTYPE HSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE HSSetShader(ID3D11HullShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE HSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE HSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE DSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE DSSetShader(ID3D11DomainShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE DSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE DSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE CSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE CSSetUnorderedAccessViews(UINT first,UINT count,ID3D11UnorderedAccessView *const *uavs,const UINT *initialCounts) override {
                ++csUavCalls; lastBindFirst=first; lastBindCount=count; lastBindPtrNull=(uavs==nullptr);
                lastBound.clear(); for (UINT i=0;i<count;++i) lastBound.push_back(uavs[i]);
                lastUavInitCount=(count && initialCounts) ? initialCounts[0] : 0;
            }
            void STDMETHODCALLTYPE CSSetShader(ID3D11ComputeShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE CSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE CSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE VSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE PSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE PSGetShader(ID3D11PixelShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE PSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE VSGetShader(ID3D11VertexShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE PSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE IAGetInputLayout(ID3D11InputLayout **) override {}
            void STDMETHODCALLTYPE IAGetVertexBuffers(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE IAGetIndexBuffer(ID3D11Buffer **,DXGI_FORMAT *,UINT *) override {}
            void STDMETHODCALLTYPE GSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE GSGetShader(ID3D11GeometryShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE IAGetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY *) override {}
            void STDMETHODCALLTYPE VSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE VSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE GetPredication(ID3D11Predicate **,BOOL *) override {}
            void STDMETHODCALLTYPE GSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE GSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE OMGetRenderTargets(UINT,ID3D11RenderTargetView **,ID3D11DepthStencilView **) override {}
            void STDMETHODCALLTYPE OMGetRenderTargetsAndUnorderedAccessViews(UINT,ID3D11RenderTargetView **,ID3D11DepthStencilView **,UINT,UINT,ID3D11UnorderedAccessView **) override {}
            void STDMETHODCALLTYPE OMGetBlendState(ID3D11BlendState **,FLOAT[4],UINT *) override {}
            void STDMETHODCALLTYPE OMGetDepthStencilState(ID3D11DepthStencilState **,UINT *) override {}
            void STDMETHODCALLTYPE SOGetTargets(UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE RSGetState(ID3D11RasterizerState **) override {}
            void STDMETHODCALLTYPE RSGetViewports(UINT *,D3D11_VIEWPORT *) override {}
            void STDMETHODCALLTYPE RSGetScissorRects(UINT *,D3D11_RECT *) override {}
            void STDMETHODCALLTYPE HSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE HSGetShader(ID3D11HullShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE HSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE HSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE DSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE DSGetShader(ID3D11DomainShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE DSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE DSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE CSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE CSGetUnorderedAccessViews(UINT,UINT,ID3D11UnorderedAccessView **) override {}
            void STDMETHODCALLTYPE CSGetShader(ID3D11ComputeShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE CSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE CSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE ClearState() override {}
            void STDMETHODCALLTYPE Flush() override { ++flushCalls; }
            D3D11_DEVICE_CONTEXT_TYPE STDMETHODCALLTYPE GetType() override { return D3D11_DEVICE_CONTEXT_IMMEDIATE; }
            UINT STDMETHODCALLTYPE GetContextFlags() override { return 0; }
            HRESULT STDMETHODCALLTYPE FinishCommandList(BOOL,ID3D11CommandList **) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE CopySubresourceRegion1(ID3D11Resource *,UINT,UINT,UINT,UINT,ID3D11Resource *,UINT,const D3D11_BOX *,UINT) override {}
            void STDMETHODCALLTYPE UpdateSubresource1(ID3D11Resource *dst,UINT,const D3D11_BOX *,const void *,UINT,UINT,UINT) override {
                ++updateCalls; lastUpdateDst=dst;
            }
            void STDMETHODCALLTYPE DiscardResource(ID3D11Resource *res) override { ++discardResCalls; lastDiscardRes=res; }
            void STDMETHODCALLTYPE DiscardView(ID3D11View *view) override { ++discardViewCalls; lastDiscardView=view; }
            void STDMETHODCALLTYPE VSSetConstantBuffers1(UINT first,UINT count,ID3D11Buffer *const *bufs,const UINT *firstC,const UINT *numC) override {
                ++vsCbCalls; lastBindFirst=first; lastBindCount=count; lastBindPtrNull=(bufs==nullptr);
                lastBound.clear(); for (UINT i=0;i<count;++i) lastBound.push_back(bufs[i]);
                lastFirstConst=(count && firstC) ? firstC[0] : 0; lastNumConst=(count && numC) ? numC[0] : 0;
            }
            void STDMETHODCALLTYPE HSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE DSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE GSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE PSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE CSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE VSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE HSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE DSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE GSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE PSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE CSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE SwapDeviceContextState(ID3DDeviceContextState *,ID3DDeviceContextState **) override {}
            void STDMETHODCALLTYPE ClearView(ID3D11View *,const FLOAT[4],const D3D11_RECT *,UINT) override {}
            void STDMETHODCALLTYPE DiscardView1(ID3D11View *view,const D3D11_RECT *rects,UINT count) override {
                ++discardView1Calls; lastDiscardView=view; lastDiscardRects=rects; lastDiscardRectCount=count;
            }
            HRESULT STDMETHODCALLTYPE UpdateTileMappings(ID3D11Resource *,UINT,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,ID3D11Buffer *,UINT,const UINT *,const UINT *,const UINT *,UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CopyTileMappings(ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,UINT) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE CopyTiles(ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,ID3D11Buffer *,UINT64,UINT) override {}
            void STDMETHODCALLTYPE UpdateTiles(ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,const void *,UINT) override {}
            HRESULT STDMETHODCALLTYPE ResizeTilePool(ID3D11Buffer *,UINT64) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE TiledResourceBarrier(ID3D11DeviceChild *,ID3D11DeviceChild *) override {}
            BOOL STDMETHODCALLTYPE IsAnnotationEnabled() override { return FALSE; }
            void STDMETHODCALLTYPE SetMarkerInt(LPCWSTR,INT) override {}
            void STDMETHODCALLTYPE BeginEventInt(LPCWSTR,INT) override {}
            void STDMETHODCALLTYPE EndEvent() override {}
            void STDMETHODCALLTYPE Flush1(D3D11_CONTEXT_TYPE,HANDLE) override {}
            void STDMETHODCALLTYPE SetHardwareProtectionState(BOOL) override {}
            void STDMETHODCALLTYPE GetHardwareProtectionState(BOOL *) override {}
            HRESULT STDMETHODCALLTYPE Signal(ID3D11Fence *,UINT64) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Wait(ID3D11Fence *,UINT64) override { return E_NOTIMPL; }
        };
        struct PerfMockEngine final : IBc250DxvkDevice4 {
            ULONG refs=1;
            PerfMockDevice *dev=nullptr;
            PerfMockContext *ctx=nullptr;
            unsigned takeDeferredCalls=0;
            HRESULT nextDeferred=S_OK;
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
                if (id==__uuidof(IBc250DxvkDevice4) || id==__uuidof(IBc250DxvkDevice) || id==__uuidof(IUnknown)) {
                    *out=static_cast<IBc250DxvkDevice4 *>(this); AddRef(); return S_OK;
                }
                *out=nullptr; return E_NOINTERFACE;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
            ULONG STDMETHODCALLTYPE Release() override { return --refs; }
            HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID id,void **out) override { return dev->QueryInterface(id,out); }
            HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID id,void **out) override { return ctx->QueryInterface(id,out); }
            HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *,REFIID,void **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *,ID3D11InputLayout **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT,VkFormat *,UINT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *,VkImageCreateInfo *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *,UINT) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *,UINT) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *,UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Blt1(const BC250_DXVK_BLT1 *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage2(const D3D11_TEXTURE2D_DESC1 *,const VkImageCreateInfo *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CheckFeatureSupportAtLevel(D3D_FEATURE_LEVEL,D3D11_FEATURE,void *,UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE TrimMemory() override { return S_OK; }
            HRESULT STDMETHODCALLTYPE TakeDeferredError() override {
                ++takeDeferredCalls; const HRESULT hr=nextDeferred; nextDeferred=S_OK; return hr;
            }
        };
        static PerfMockEngine *activeEngine=nullptr;
        static VkPhysicalDeviceFeatures2 perfFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        static int perfId=0,perfPresentCtx=0;
        static unsigned perfErrs=0;
        static HRESULT lastPerfErr=S_OK;
        struct PerfCb {
            static VkResult VKAPI_PTR vkCreateInstance(const VkInstanceCreateInfo *,const VkAllocationCallbacks *,VkInstance *o) { *o=reinterpret_cast<VkInstance>(1); return VK_SUCCESS; }
            static void VKAPI_PTR vkDestroyInstance(VkInstance,const VkAllocationCallbacks *) {}
            static VkResult VKAPI_PTR vkEnumeratePhysicalDevices(VkInstance,uint32_t *c,VkPhysicalDevice *o) { *c=1; if (o) *o=reinterpret_cast<VkPhysicalDevice>(2); return VK_SUCCESS; }
            static void VKAPI_PTR vkGetPhysicalDeviceProperties2(VkPhysicalDevice,VkPhysicalDeviceProperties2 *o) {
                auto *id=static_cast<VkPhysicalDeviceIDProperties *>(o->pNext); UINT64 l=1; std::memcpy(id->deviceLUID,&l,sizeof(l)); id->deviceLUIDValid=VK_TRUE;
            }
            static VkResult VKAPI_PTR vkCreateDevice(VkPhysicalDevice,const VkDeviceCreateInfo *,const VkAllocationCallbacks *,VkDevice *o) { *o=reinterpret_cast<VkDevice>(3); return VK_SUCCESS; }
            static void VKAPI_PTR vkDestroyDevice(VkDevice,const VkAllocationCallbacks *) {}
            static void VKAPI_PTR vkGetDeviceQueue(VkDevice,uint32_t,uint32_t,VkQueue *o) { *o=reinterpret_cast<VkQueue>(4); }
            static PFN_vkVoidFunction VKAPI_PTR vkGet(VkInstance,const char *name) {
                if (!std::strcmp(name,"vkCreateInstance")) return reinterpret_cast<PFN_vkVoidFunction>(vkCreateInstance);
                if (!std::strcmp(name,"vkDestroyInstance")) return reinterpret_cast<PFN_vkVoidFunction>(vkDestroyInstance);
                if (!std::strcmp(name,"vkEnumeratePhysicalDevices")) return reinterpret_cast<PFN_vkVoidFunction>(vkEnumeratePhysicalDevices);
                if (!std::strcmp(name,"vkGetPhysicalDeviceProperties2")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetPhysicalDeviceProperties2);
                if (!std::strcmp(name,"vkCreateDevice")) return reinterpret_cast<PFN_vkVoidFunction>(vkCreateDevice);
                if (!std::strcmp(name,"vkDestroyDevice")) return reinterpret_cast<PFN_vkVoidFunction>(vkDestroyDevice);
                if (!std::strcmp(name,"vkGetDeviceQueue")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceQueue);
                return nullptr;
            }
            static HRESULT APIENTRY createCtx(HANDLE,D3DDDICB_CREATECONTEXTVIRTUAL *o) { o->hContext=&perfPresentCtx; return S_OK; }
            static HRESULT APIENTRY destroyCtx(HANDLE,const D3DDDICB_DESTROYCONTEXT *) { return S_OK; }
            static HRESULT APIENTRY destroySync(HANDLE,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *) { return S_OK; }
            static void APIENTRY setErr(D3D10DDI_HRTCORELAYER,HRESULT hr) { ++perfErrs; lastPerfErr=hr; }
            static HRESULT APIENTRY queryReqs(const BC250_DXVK_VULKAN_INSTANCE *,BC250_DXVK_DEVICE_REQUIREMENTS *o) { o->Features=&perfFeatures; return S_OK; }
            static void APIENTRY freeReqs(BC250_DXVK_DEVICE_REQUIREMENTS *) {}
            static HRESULT APIENTRY adapterInfo(const BC250_DXVK_VULKAN_INSTANCE *,BC250_DXVK_ADAPTER_INFO *o) { o->MaxFeatureLevel=D3D_FEATURE_LEVEL_11_1; return S_OK; }
            static HRESULT APIENTRY createEngine(const BC250_DXVK_DEVICE_CREATE_INFO *,IBc250DxvkDevice **o) { activeEngine->refs=1; *o=activeEngine; return S_OK; }
        };
        D3DDDI_DEVICECALLBACKS kt{};
        kt.pfnCreateContextVirtualCb=PerfCb::createCtx; kt.pfnDestroyContextCb=PerfCb::destroyCtx; kt.pfnDestroySynchronizationObjectCb=PerfCb::destroySync;
        D3D10DDI_CORELAYER_DEVICECALLBACKS um{}; um.pfnSetErrorCb=PerfCb::setErr;
        DXGI_DDI_BASE_CALLBACKS dxgiCb{};
        BC250_DXVK_ENGINE_FUNCS funcs{sizeof(funcs),kRequiredEngineAbi,PerfCb::queryReqs,PerfCb::freeReqs,PerfCb::adapterInfo,PerfCb::createEngine};
        BC250_DXVK_SHELL_SERVICES services{}; services.Size=sizeof(services);
        D3D10DDIARG_CREATEDEVICE args{};
        args.Interface=D3D11_1_DDI_INTERFACE_VERSION; args.Version=UINT(D3D11_1_DDI_BUILD_VERSION)<<16;
        args.hRTDevice.handle=&perfId; args.pKTCallbacks=&kt; args.pUMCallbacks=&um; args.DXGIBaseDDI.pDXGIBaseCallbacks=&dxgiCb;

        PerfMockDevice mockDev; PerfMockContext mockCtx; PerfMockEngine mockEng;
        mockEng.dev=&mockDev; mockEng.ctx=&mockCtx; activeEngine=&mockEng;
        perfErrs=0; lastPerfErr=S_OK;
        DeviceOwner liveOwner; DdiDeviceHandle liveStorage{&liveOwner};
        D3D10DDI_HDEVICE lh{}; lh.pDrvPrivate=&liveStorage;
        { RuntimeDomain::Scope s(liveOwner.runtime().domain); if (liveOwner.initialize(args,1,PerfCb::vkGet,funcs,D3D_FEATURE_LEVEL_11_1,services)!=S_OK) fail(__LINE__); }
        if (mockDev.getFeatureLevelCalls!=1 || liveOwner.uav_limit()!=64) fail(__LINE__);

        // 1. OMSetRenderTargets: 0 UAVs -> OMSetRenderTargets (never 63 NULL UAVs, never calls GetFeatureLevel again).
        int tok[128]{};
        DdiRenderTargetView mrt{reinterpret_cast<ID3D11RenderTargetView *>(&tok[0])};
        DdiDepthStencilView mds{reinterpret_cast<ID3D11DepthStencilView *>(&tok[1])};
        DdiUnorderedAccessView muv{reinterpret_cast<ID3D11UnorderedAccessView *>(&tok[2])};
        D3D10DDI_HRENDERTARGETVIEW mrts[2]{}; mrts[0].pDrvPrivate=&mrt;
        D3D10DDI_HDEPTHSTENCILVIEW mdsh{}; mdsh.pDrvPrivate=&mds;
        D3D11DDI_HUNORDEREDACCESSVIEW muvs[2]{}; muvs[0].pDrvPrivate=&muv;
        const UINT mcounts[2]={17,UINT_MAX};
        table.pfnSetRenderTargets(lh,mrts,2,0,mdsh,nullptr,nullptr,0,0,0,0);
        if (perfErrs || mockDev.getFeatureLevelCalls!=1 || mockCtx.omRtvOnlyCalls!=1 || mockCtx.omRtvUavCalls!=0 ||
            mockCtx.lastNumRtvs!=2 || mockCtx.lastRtvPtrNull || mockCtx.lastRtvs[0]!=mrt.object || mockCtx.lastRtvs[1] ||
            mockCtx.lastDsv!=mds.object) fail(__LINE__);
        table.pfnSetRenderTargets(lh,nullptr,0,0,{},nullptr,nullptr,0,0,0,0);
        if (perfErrs || mockCtx.omRtvOnlyCalls!=2 || mockCtx.omRtvUavCalls!=0 || mockCtx.lastNumRtvs!=0 ||
            !mockCtx.lastRtvPtrNull || mockCtx.lastDsv) fail(__LINE__);
        table.pfnSetRenderTargets(lh,mrts,2,6,mdsh,muvs,mcounts,5,2,5,1);
        if (perfErrs || mockDev.getFeatureLevelCalls!=1 || mockCtx.omRtvUavCalls!=1 || mockCtx.lastUavStart!=5 ||
            mockCtx.lastNumUavs!=2 || mockCtx.lastCounterPtrNull || mockCtx.lastOmUavs[0]!=muv.object ||
            mockCtx.lastOmUavs[1] || mockCtx.lastOmCounters[0]!=17 || mockCtx.lastOmCounters[1]!=UINT_MAX) fail(__LINE__);
        table.pfnSetRenderTargets(lh,nullptr,0,0,{},muvs,nullptr,63,1,63,1);
        if (perfErrs || mockCtx.omRtvUavCalls!=2 || mockCtx.lastUavStart!=63 || mockCtx.lastNumUavs!=1 ||
            !mockCtx.lastCounterPtrNull || !mockCtx.lastRtvPtrNull || mockCtx.lastOmUavs[0]!=muv.object) fail(__LINE__);

        // 2. Resource bind paths: count==0 passes nullptr, count==1 and count==limit forward exact handles.
        DdiShaderResourceView srvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        D3D10DDI_HSHADERRESOURCEVIEW srvHandles[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        for (UINT i=0;i<D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;++i) {
            srvs[i].object=reinterpret_cast<ID3D11ShaderResourceView *>(&tok[i]);
            srvHandles[i].pDrvPrivate=&srvs[i];
        }
        table.pfnPsSetShaderResources(lh,0,0,nullptr);
        if (perfErrs || mockCtx.psSrvCalls!=1 || mockCtx.lastBindCount!=0 || !mockCtx.lastBindPtrNull) fail(__LINE__);
        table.pfnPsSetShaderResources(lh,3,1,&srvHandles[5]);
        if (perfErrs || mockCtx.psSrvCalls!=2 || mockCtx.lastBindFirst!=3 || mockCtx.lastBindCount!=1 ||
            mockCtx.lastBindPtrNull || mockCtx.lastBound[0]!=srvs[5].object) fail(__LINE__);
        table.pfnPsSetShaderResources(lh,0,D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT,srvHandles);
        if (perfErrs || mockCtx.psSrvCalls!=3 || mockCtx.lastBindCount!=D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT ||
            mockCtx.lastBound[0]!=srvs[0].object || mockCtx.lastBound[127]!=srvs[127].object) fail(__LINE__);

        DdiUnorderedAccessView cuavs[D3D11_1_UAV_SLOT_COUNT]{};
        D3D11DDI_HUNORDEREDACCESSVIEW cuavHandles[D3D11_1_UAV_SLOT_COUNT]{};
        UINT cuavCounts[D3D11_1_UAV_SLOT_COUNT]{};
        for (UINT i=0;i<D3D11_1_UAV_SLOT_COUNT;++i) {
            cuavs[i].object=reinterpret_cast<ID3D11UnorderedAccessView *>(&tok[i]);
            cuavHandles[i].pDrvPrivate=&cuavs[i]; cuavCounts[i]=100+i;
        }
        table.pfnCsSetUnorderedAccessViews(lh,0,0,nullptr,nullptr);
        if (perfErrs || mockCtx.csUavCalls!=1 || mockCtx.lastBindCount!=0 || !mockCtx.lastBindPtrNull) fail(__LINE__);
        table.pfnCsSetUnorderedAccessViews(lh,2,1,&cuavHandles[7],&cuavCounts[7]);
        if (perfErrs || mockCtx.csUavCalls!=2 || mockCtx.lastBindFirst!=2 || mockCtx.lastBindCount!=1 ||
            mockCtx.lastBound[0]!=cuavs[7].object || mockCtx.lastUavInitCount!=107) fail(__LINE__);
        table.pfnCsSetUnorderedAccessViews(lh,0,D3D11_1_UAV_SLOT_COUNT,cuavHandles,cuavCounts);
        if (perfErrs || mockCtx.csUavCalls!=3 || mockCtx.lastBindCount!=D3D11_1_UAV_SLOT_COUNT ||
            mockCtx.lastBound[0]!=cuavs[0].object || mockCtx.lastBound[63]!=cuavs[63].object) fail(__LINE__);

        DdiResource bufs[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT]{};
        D3D10DDI_HRESOURCE bufHandles[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT]{};
        UINT strides[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT]{},offsets[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT]{};
        for (UINT i=0;i<D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;++i) {
            bufs[i].object=reinterpret_cast<ID3D11Buffer *>(&tok[i]); bufs[i].dimension=D3D10DDIRESOURCE_BUFFER;
            bufHandles[i].pDrvPrivate=&bufs[i]; strides[i]=16+i; offsets[i]=4*i;
        }
        table.pfnIaSetVertexBuffers(lh,0,0,nullptr,nullptr,nullptr);
        if (perfErrs || mockCtx.iaVbCalls!=1 || mockCtx.lastBindCount!=0 || !mockCtx.lastBindPtrNull) fail(__LINE__);
        table.pfnIaSetVertexBuffers(lh,1,1,&bufHandles[4],&strides[4],&offsets[4]);
        if (perfErrs || mockCtx.iaVbCalls!=2 || mockCtx.lastBindFirst!=1 || mockCtx.lastBindCount!=1 ||
            mockCtx.lastBound[0]!=bufs[4].object || mockCtx.lastStride!=20 || mockCtx.lastOffset!=16) fail(__LINE__);
        table.pfnIaSetVertexBuffers(lh,0,D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT,bufHandles,strides,offsets);
        if (perfErrs || mockCtx.iaVbCalls!=3 || mockCtx.lastBindCount!=D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT ||
            mockCtx.lastBound[0]!=bufs[0].object || mockCtx.lastBound[31]!=bufs[31].object) fail(__LINE__);
        table.pfnSoSetTargets(lh,0,4,nullptr,nullptr);
        if (perfErrs || mockCtx.soCalls!=1 || mockCtx.lastBindCount!=0 || !mockCtx.lastBindPtrNull) fail(__LINE__);

        UINT firstC[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT]{},numC[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT]{};
        for (UINT i=0;i<D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;++i) { firstC[i]=16*i; numC[i]=16; }
        table.pfnVsSetConstantBuffers(lh,0,0,nullptr,nullptr,nullptr);
        if (perfErrs || mockCtx.vsCbCalls!=1 || mockCtx.lastBindCount!=0 || !mockCtx.lastBindPtrNull) fail(__LINE__);
        table.pfnVsSetConstantBuffers(lh,2,1,&bufHandles[3],&firstC[3],&numC[3]);
        if (perfErrs || mockCtx.vsCbCalls!=2 || mockCtx.lastBindFirst!=2 || mockCtx.lastBindCount!=1 ||
            mockCtx.lastBound[0]!=bufs[3].object || mockCtx.lastFirstConst!=48 || mockCtx.lastNumConst!=16) fail(__LINE__);
        table.pfnVsSetConstantBuffers(lh,0,D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT,bufHandles,firstC,numC);
        if (perfErrs || mockCtx.vsCbCalls!=3 || mockCtx.lastBindCount!=D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT ||
            mockCtx.lastBound[0]!=bufs[0].object || mockCtx.lastBound[13]!=bufs[13].object) fail(__LINE__);

        DdiSampler samps[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT]{};
        D3D10DDI_HSAMPLER sampHandles[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT]{};
        for (UINT i=0;i<D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;++i) {
            samps[i].object=reinterpret_cast<ID3D11SamplerState *>(&tok[i]); sampHandles[i].pDrvPrivate=&samps[i];
        }
        table.pfnPsSetSamplers(lh,0,0,nullptr);
        if (perfErrs || mockCtx.psSampCalls!=1 || mockCtx.lastBindCount!=0 || !mockCtx.lastBindPtrNull) fail(__LINE__);
        table.pfnPsSetSamplers(lh,4,1,&sampHandles[6]);
        if (perfErrs || mockCtx.psSampCalls!=2 || mockCtx.lastBindFirst!=4 || mockCtx.lastBindCount!=1 ||
            mockCtx.lastBound[0]!=samps[6].object) fail(__LINE__);
        table.pfnPsSetSamplers(lh,0,D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT,sampHandles);
        if (perfErrs || mockCtx.psSampCalls!=3 || mockCtx.lastBindCount!=D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT ||
            mockCtx.lastBound[0]!=samps[0].object || mockCtx.lastBound[15]!=samps[15].object) fail(__LINE__);

        // 3. pfnDiscard forwarding for Resource / RTV / DSV / UAV + DiscardView1 rects + safe no-ops.
        const D3D10_DDI_RECT drects[2]={{0,0,16,16},{16,16,32,32}};
        table.pfnDiscard(lh,D3D10DDI_HT_RESOURCE,&bufs[0],nullptr,0);
        if (perfErrs || mockCtx.discardResCalls!=1 || mockCtx.lastDiscardRes!=bufs[0].object) fail(__LINE__);
        table.pfnDiscard(lh,D3D10DDI_HT_RESOURCE,&bufs[1],drects,0);
        if (perfErrs || mockCtx.discardResCalls!=2 || mockCtx.lastDiscardRes!=bufs[1].object) fail(__LINE__);
        // Partial rects on a resource: safe no-op (DiscardResource has no sub-rect overload).
        table.pfnDiscard(lh,D3D10DDI_HT_RESOURCE,&bufs[2],drects,1);
        if (perfErrs || mockCtx.discardResCalls!=2) fail(__LINE__);
        table.pfnDiscard(lh,D3D10DDI_HT_RENDERTARGETVIEW,&mrt,nullptr,0);
        if (perfErrs || mockCtx.discardViewCalls!=1 || mockCtx.lastDiscardView!=mrt.object) fail(__LINE__);
        table.pfnDiscard(lh,D3D10DDI_HT_DEPTHSTENCILVIEW,&mds,nullptr,0);
        if (perfErrs || mockCtx.discardViewCalls!=2 || mockCtx.lastDiscardView!=mds.object) fail(__LINE__);
        table.pfnDiscard(lh,D3D11DDI_HT_UNORDEREDACCESSVIEW,&muv,nullptr,0);
        if (perfErrs || mockCtx.discardViewCalls!=3 || mockCtx.lastDiscardView!=muv.object) fail(__LINE__);
        table.pfnDiscard(lh,D3D10DDI_HT_RENDERTARGETVIEW,&mrt,drects,2);
        if (perfErrs || mockCtx.discardView1Calls!=1 || mockCtx.lastDiscardView!=mrt.object ||
            mockCtx.lastDiscardRects!=drects || mockCtx.lastDiscardRectCount!=2) fail(__LINE__);
        // Null handle, null COM object, and unrecognized/unsupported types: clean no-op, zero errors.
        DdiResource nullRes{}; DdiRenderTargetView nullRtv{};
        table.pfnDiscard(lh,D3D10DDI_HT_RESOURCE,nullptr,nullptr,0);
        table.pfnDiscard(lh,D3D10DDI_HT_RESOURCE,&nullRes,nullptr,0);
        table.pfnDiscard(lh,D3D10DDI_HT_RENDERTARGETVIEW,&nullRtv,nullptr,0);
        table.pfnDiscard(lh,D3D10DDI_HT_SHADERRESOURCEVIEW,&srvs[0],nullptr,0);
        table.pfnDiscard(lh,D3D10DDI_HT_SHADER,&tok[0],nullptr,0);
        table.pfnDiscard(lh,static_cast<D3D11DDI_HANDLETYPE>(999),&tok[0],nullptr,0);
        if (perfErrs || mockCtx.discardResCalls!=2 || mockCtx.discardViewCalls!=3 || mockCtx.discardView1Calls!=1) fail(__LINE__);

        // 5. Wave 2 hot-path optimizations:
        //    5a. Fast Flush pre-check: 1 GetDeviceRemovedReason + 1 TakeDeferredError (post-flush only),
        //        0 COM calls when device_lost_fast() is already set, post-flush failure reported cleanly.
        mockCtx.watchDomain=&liveOwner.runtime().domain;
        mockDev.getRemovedReasonCalls=0; mockDev.removedReason=S_OK;
        mockEng.takeDeferredCalls=0; mockEng.nextDeferred=S_OK; mockCtx.flushCalls=0;
        if (!table.pfnFlush(lh,0) || perfErrs || mockCtx.flushCalls!=1 ||
            mockDev.getRemovedReasonCalls!=1 || mockEng.takeDeferredCalls!=1) fail(__LINE__);
        liveOwner.bridge().device_lost=true;
        if (table.pfnFlush(lh,0) || perfErrs!=1 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED ||
            mockCtx.flushCalls!=1 || mockDev.getRemovedReasonCalls!=1 || mockEng.takeDeferredCalls!=1) fail(__LINE__);
        liveOwner.bridge().device_lost=false;
        mockDev.removedReason=DXGI_ERROR_DEVICE_REMOVED;
        if (table.pfnFlush(lh,0) || perfErrs!=2 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED ||
            mockCtx.flushCalls!=2 || mockDev.getRemovedReasonCalls!=2 || mockEng.takeDeferredCalls!=1) fail(__LINE__);
        mockDev.removedReason=S_OK; perfErrs=0; lastPerfErr=S_OK; mockEng.takeDeferredCalls=0;

        //    5b. Fast dynamic buffer MapDiscard (CB & IA): direct Map, DONOTWAIT/WASSTILLDRAWING,
        //        null pData unmap+error, failure latch, invalid fallback, foreign domain, BD-592 MXCSR.
        int mappedStorage=0x55aa;
        mockCtx.nextMapHr=S_OK; mockCtx.nextMapPtr=&mappedStorage;
        mockCtx.nextMapRowPitch=256; mockCtx.nextMapDepthPitch=256;
        D3D10DDI_MAPPED_SUBRESOURCE mapOut{};
        table.pfnDynamicConstantBufferMapDiscard(lh,bufHandles[0],0,D3D10_DDI_MAP_WRITE_DISCARD,0,&mapOut);
        if (perfErrs || mockCtx.mapCalls!=1 || mockCtx.lastMapRes!=bufs[0].object || mockCtx.lastMapSub!=0 ||
            mockCtx.lastMapType!=D3D11_MAP_WRITE_DISCARD || mockCtx.lastMapFlags!=0 || !mockCtx.lastDomainEntered ||
            liveOwner.runtime().domain.entered() || mapOut.pData!=&mappedStorage || mapOut.RowPitch!=256 || mapOut.DepthPitch!=256) fail(__LINE__);
        mapOut={};
        table.pfnDynamicIABufferMapDiscard(lh,bufHandles[1],0,D3D10_DDI_MAP_WRITE_DISCARD,D3D10_DDI_MAP_FLAG_DONOTWAIT,&mapOut);
        if (perfErrs || mockCtx.mapCalls!=2 || mockCtx.lastMapRes!=bufs[1].object ||
            mockCtx.lastMapFlags!=D3D11_MAP_FLAG_DO_NOT_WAIT || mapOut.pData!=&mappedStorage) fail(__LINE__);
        // DONOTWAIT + DXGI_ERROR_WAS_STILL_DRAWING reports DXGI_DDI_ERR_WASSTILLDRAWING without latching device_lost.
        mockCtx.nextMapHr=DXGI_ERROR_WAS_STILL_DRAWING;
        mapOut={&mappedStorage,11,22};
        table.pfnDynamicConstantBufferMapDiscard(lh,bufHandles[0],0,D3D10_DDI_MAP_WRITE_DISCARD,D3D10_DDI_MAP_FLAG_DONOTWAIT,&mapOut);
        if (perfErrs!=1 || lastPerfErr!=DXGI_DDI_ERR_WASSTILLDRAWING || liveOwner.device_lost_fast() ||
            mapOut.pData || mapOut.RowPitch || mapOut.DepthPitch) fail(__LINE__);
        // Foreign domain fallback switches domain authority cleanly and restores foreign domain on exit.
        mockCtx.nextMapHr=S_OK; mockCtx.lastDomainEntered=false;
        {
            RuntimeDomain foreign;
            RuntimeDomain::Scope fs(foreign);
            table.pfnDynamicConstantBufferMapDiscard(lh,bufHandles[0],0,D3D10_DDI_MAP_WRITE_DISCARD,0,&mapOut);
            if (!foreign.entered() || liveOwner.runtime().domain.entered() || !mockCtx.lastDomainEntered ||
                mapOut.pData!=&mappedStorage) fail(__LINE__);
        }
        // Invalid handle falls back to map() and reports DEVICEREMOVED.
        mapOut={&mappedStorage,1,2};
        table.pfnDynamicConstantBufferMapDiscard(lh,{},0,D3D10_DDI_MAP_WRITE_DISCARD,0,&mapOut);
        if (perfErrs!=2 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED || mapOut.pData || mapOut.RowPitch || mapOut.DepthPitch) fail(__LINE__);
        // Non-discard / bad flags fall back cleanly.
        mapOut={&mappedStorage,1,2};
        table.pfnDynamicIABufferMapDiscard(lh,bufHandles[0],0,D3D10_DDI_MAP_WRITE_DISCARD,0x80000000u,&mapOut);
        if (perfErrs!=3 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED || mapOut.pData) fail(__LINE__);
        // BD-592 MXCSR check on direct MapDiscard: caller unmasked exception is masked during COM call and restored on return.
#if BC250_UMD_SSE_CONTROL
        {
            const uint32_t origCsr=_mm_getcsr();
            const uint32_t unmasked=(origCsr | 0x1F80u) & ~0x0080u; // unmask IM
            _mm_setcsr(unmasked);
            mockCtx.lastMxcsrInCall=0;
            table.pfnDynamicConstantBufferMapDiscard(lh,bufHandles[0],0,D3D10_DDI_MAP_WRITE_DISCARD,0,&mapOut);
            const uint32_t afterCsr=_mm_getcsr();
            _mm_setcsr(origCsr);
            if ((mockCtx.lastMxcsrInCall & 0x1F80u)!=0x1F80u || (afterCsr & 0x1F80u)!=(unmasked & 0x1F80u)) fail(__LINE__);
        }
#endif
        // S_OK with null pData calls Unmap, latches device_lost, reports DEVICEREMOVED.
        mockCtx.nextMapPtr=nullptr; mockCtx.unmapCalls=0;
        mapOut={&mappedStorage,1,2};
        table.pfnDynamicConstantBufferMapDiscard(lh,bufHandles[0],0,D3D10_DDI_MAP_WRITE_DISCARD,0,&mapOut);
        if (perfErrs!=4 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED || mockCtx.unmapCalls!=1 || !liveOwner.bridge().device_lost ||
            mapOut.pData) fail(__LINE__);
        liveOwner.bridge().device_lost=false; liveOwner.bridge().lost_reported=false;
        // FAILED(raw) without DONOTWAIT latches device_lost and reports DEVICEREMOVED.
        mockCtx.nextMapHr=E_OUTOFMEMORY; mockCtx.nextMapPtr=&mappedStorage;
        table.pfnDynamicIABufferMapDiscard(lh,bufHandles[1],0,D3D10_DDI_MAP_WRITE_DISCARD,0,&mapOut);
        if (perfErrs!=5 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED || !liveOwner.bridge().device_lost || mapOut.pData) fail(__LINE__);
        liveOwner.bridge().device_lost=false; liveOwner.bridge().lost_reported=false;
        mockCtx.nextMapHr=S_OK; perfErrs=0; lastPerfErr=S_OK;

        //    5c. Fast dynamic buffer Unmap (CB, IA, Resource): 0 COM calls for buffers, full Unmap for textures,
        //        DEVICEREMOVED for invalid handles.
        mockCtx.unmapCalls=0;
        DdiResource bufEx{}; bufEx.object=reinterpret_cast<ID3D11Resource *>(&tok[20]); bufEx.dimension=D3D11DDIRESOURCE_BUFFEREX;
        DdiResource dynTex{}; dynTex.object=reinterpret_cast<ID3D11Resource *>(&tok[21]); dynTex.dimension=D3D10DDIRESOURCE_TEXTURE2D;
        dynTex.format=DXGI_FORMAT_R8G8B8A8_UNORM; dynTex.mip_levels=1; dynTex.array_size=1;
        table.pfnDynamicConstantBufferUnmap(lh,bufHandles[0],0);
        table.pfnDynamicIABufferUnmap(lh,bufHandles[1],0);
        table.pfnDynamicResourceUnmap(lh,bufHandles[0],0);
        table.pfnDynamicResourceUnmap(lh,D3D10DDI_HRESOURCE{&bufEx},0);
        if (perfErrs || mockCtx.unmapCalls!=0 || liveOwner.runtime().domain.entered()) fail(__LINE__);
        // Dynamic texture on pfnDynamicResourceUnmap MUST reach COM Unmap.
        table.pfnDynamicResourceUnmap(lh,D3D10DDI_HRESOURCE{&dynTex},1);
        if (perfErrs || mockCtx.unmapCalls!=1 || mockCtx.lastUnmapRes!=dynTex.object || mockCtx.lastUnmapSub!=1) fail(__LINE__);
        // Invalid handles on all 3 dynamic unmap entries fall back and report DEVICEREMOVED.
        table.pfnDynamicConstantBufferUnmap(lh,{},0);
        table.pfnDynamicIABufferUnmap(lh,D3D10DDI_HRESOURCE{&nullRes},0);
        table.pfnDynamicResourceUnmap(lh,{},0);
        if (perfErrs!=3 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED) fail(__LINE__);
        perfErrs=0; lastPerfErr=S_OK;

        //    5d. enter_context_direct() hot paths (Draw*, Dispatch, SRV, CB, VB, IB, Samplers) +
        //        foreign-domain fallback + non-baseline entry-class fallback + BD-592 MXCSR guard.
        mockCtx.drawCalls=0; mockCtx.drawIdxCalls=0; mockCtx.drawInstCalls=0; mockCtx.drawIdxInstCalls=0;
        mockCtx.dispatchCalls=0; mockCtx.iaIbCalls=0;
        table.pfnDraw(lh,3,0);
        table.pfnDrawIndexed(lh,6,0,0);
        table.pfnDrawInstanced(lh,3,2,0,0);
        table.pfnDrawIndexedInstanced(lh,6,2,0,0,0);
        table.pfnDispatch(lh,1,1,1);
        table.pfnIaSetIndexBuffer(lh,bufHandles[0],DXGI_FORMAT_R16_UINT,0);
        if (perfErrs || mockCtx.drawCalls!=1 || mockCtx.drawIdxCalls!=1 || mockCtx.drawInstCalls!=1 ||
            mockCtx.drawIdxInstCalls!=1 || mockCtx.dispatchCalls!=1 || mockCtx.iaIbCalls!=1 ||
            !mockCtx.lastDomainEntered || liveOwner.runtime().domain.entered()) fail(__LINE__);
        {
            RuntimeDomain foreign;
            RuntimeDomain::Scope fs(foreign);
            mockCtx.lastDomainEntered=false;
            table.pfnDrawIndexed(lh,6,0,0);
            if (!foreign.entered() || liveOwner.runtime().domain.entered() || !mockCtx.lastDomainEntered ||
                mockCtx.drawIdxCalls!=2) fail(__LINE__);
            mockCtx.lastDomainEntered=false;
            table.pfnPsSetShaderResources(lh,0,1,&srvHandles[0]);
            if (!foreign.entered() || !mockCtx.lastDomainEntered) fail(__LINE__);
        }
        // Non-baseline ddi_entry_class falls back cleanly and restores previous class.
        {
            DdiEntryClassScope nonBase(DdiErrorClass::out_of_memory);
            table.pfnDrawIndexed(lh,6,0,0);
            if (ddi_entry_class!=DdiErrorClass::out_of_memory || mockCtx.drawIdxCalls!=3) fail(__LINE__);
        }
        // BD-592 MXCSR guard on enter_context_direct (DrawIndexed and PsSetShaderResources).
#if BC250_UMD_SSE_CONTROL
        {
            const uint32_t origCsr=_mm_getcsr();
            const uint32_t unmasked=(origCsr | 0x1F80u) & ~0x0080u;
            _mm_setcsr(unmasked);
            mockCtx.lastMxcsrInCall=0;
            table.pfnDrawIndexed(lh,6,0,0);
            const uint32_t afterDraw=_mm_getcsr();
            mockCtx.lastMxcsrInCall=0;
            table.pfnPsSetShaderResources(lh,0,1,&srvHandles[0]);
            const uint32_t afterSrv=_mm_getcsr();
            _mm_setcsr(origCsr);
            if ((mockCtx.lastMxcsrInCall & 0x1F80u)!=0x1F80u ||
                (afterDraw & 0x1F80u)!=(unmasked & 0x1F80u) ||
                (afterSrv & 0x1F80u)!=(unmasked & 0x1F80u)) fail(__LINE__);
        }
#endif
        mockCtx.watchDomain=nullptr;

        // 4. UpdateSubresourceUP / DefaultConstantBufferUpdateSubresourceUP: 0 TakeDeferredError calls on hot path,
        //    immediate rejection on latched device_lost, and deferred errors caught at Flush.
        unsigned upData=0x12345678u;
        table.pfnResourceUpdateSubresourceUP(lh,bufHandles[0],0,nullptr,&upData,4,4,0);
        table.pfnDefaultConstantBufferUpdateSubresourceUP(lh,bufHandles[1],0,nullptr,&upData,4,4,0);
        if (perfErrs || mockCtx.updateCalls!=2 || mockCtx.lastUpdateDst!=bufs[1].object || mockEng.takeDeferredCalls!=0) fail(__LINE__);
        // Latched device_lost stops UpdateSubresource without calling UpdateSubresource1 or TakeDeferredError.
        liveOwner.bridge().device_lost=true;
        table.pfnResourceUpdateSubresourceUP(lh,bufHandles[0],0,nullptr,&upData,4,4,0);
        if (perfErrs!=1 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED || mockCtx.updateCalls!=2 || mockEng.takeDeferredCalls!=0) fail(__LINE__);
        liveOwner.bridge().device_lost=false;
        // Deferred OOM recorded inside DXVK is caught on Flush, latching device_lost_fast() for subsequent updates.
        mockEng.nextDeferred=E_OUTOFMEMORY;
        if (table.pfnFlush(lh,0) || perfErrs!=2 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED || !liveOwner.device_lost_fast()) fail(__LINE__);
        table.pfnDefaultConstantBufferUpdateSubresourceUP(lh,bufHandles[1],0,nullptr,&upData,4,4,0);
        if (perfErrs!=3 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED || mockCtx.updateCalls!=2) fail(__LINE__);

        { RuntimeDomain::Scope s(liveOwner.runtime().domain); if (liveOwner.close()!=S_OK) fail(__LINE__); }
        if (liveOwner.uav_limit()!=0) fail(__LINE__);

        // FL11_0 caches uav_limit == 8 and rejects slot 8 on pfnSetRenderTargets without calling GetFeatureLevel.
        mockDev.fl=D3D_FEATURE_LEVEL_11_0; mockDev.getFeatureLevelCalls=0; mockCtx.omRtvUavCalls=0; perfErrs=0;
        { RuntimeDomain::Scope s(liveOwner.runtime().domain); if (liveOwner.initialize(args,1,PerfCb::vkGet,funcs,D3D_FEATURE_LEVEL_11_0,services)!=S_OK) fail(__LINE__); }
        if (mockDev.getFeatureLevelCalls!=1 || liveOwner.uav_limit()!=8) fail(__LINE__);
        table.pfnSetRenderTargets(lh,nullptr,0,0,{},muvs,nullptr,8,1,8,1);
        if (perfErrs!=1 || lastPerfErr!=D3DDDIERR_DEVICEREMOVED || mockDev.getFeatureLevelCalls!=1 || mockCtx.omRtvUavCalls!=0) fail(__LINE__);
        { RuntimeDomain::Scope s(liveOwner.runtime().domain); if (liveOwner.close()!=S_OK) fail(__LINE__); }
    }
    std::cout << "PASS draw DDI signatures and uninitialized-engine error/domain control (no rendering test)\n";
}
