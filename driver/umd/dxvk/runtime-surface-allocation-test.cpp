// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "runtime-surface-allocation.h"
#include "thread-wait-event.h"
#include "../../contract/bc250_hosted_va.h"
#include "runtime-surface-format.h"
#include "../../kmd/surface_resource_private.h"
#include <cstdlib>
#include <iostream>
using namespace bc250::umd;
namespace {
int deviceIdentity,resourceIdentity; unsigned allocates=0,deallocates=0;
bool failAllocate=false,failFree=false,resourceClose=true,extendedPrivate=false;
UINT expectPitch=256; UINT64 expectSize=4096; UINT expectAccess=2; bool expectPrimary=false;
void check(bool b) { if (!b) std::abort(); }
HRESULT APIENTRY allocate(HANDLE h,D3DDDICB_ALLOCATE *a) {
    ++allocates; check(h==&deviceIdentity && a->NumAllocations==1 && a->PrivateDriverDataSize==(extendedPrivate ? 64u : 16u));
    auto *words=static_cast<const UINT *>(a->pPrivateDriverData);
    check(words[0]==0x52363245u && words[1]==(extendedPrivate ? 3u : 2u) && words[2]==1 && words[3]==expectAccess);
    auto *s=static_cast<const BC250_WDDM_ALLOCATION_PRIVATE *>(a->pAllocationInfo2[0].pPrivateDriverData);
    check(s->Pitch==expectPitch && s->Size==expectSize && bool(a->pAllocationInfo2[0].Flags.Primary)==expectPrimary &&
          (!expectPrimary || a->pAllocationInfo2[0].VidPnSourceId==0));
    if (failAllocate) return E_OUTOFMEMORY;
    a->pAllocationInfo2[0].hAllocation=41; a->hKMResource=42; return S_OK;
}
HRESULT APIENTRY deallocate(HANDLE h,const D3DDDICB_DEALLOCATE2 *a) {
    ++deallocates; check(h==&deviceIdentity);
    if (resourceClose) check(a->hResource==&resourceIdentity && !a->NumAllocations && !a->HandleList);
    else check(!a->hResource && a->NumAllocations==1 && *a->HandleList==41);
    return failFree ? E_FAIL : S_OK;
}
}
namespace {
UINT64 pagingCpu=0,mapVaAnswer=BC250_HOSTED_VA_MIN; unsigned unmaps=0; bool rejectResident=false,rejectUnmap=false,immediateResident=false;
HRESULT APIENTRY createQueue(HANDLE,D3DDDICB_CREATEPAGINGQUEUE *q) { q->hPagingQueue=7; q->hSyncObject=8; q->FenceValueCPUVirtualAddress=&pagingCpu; return S_OK; }
HRESULT APIENTRY destroyQueue(HANDLE,const D3DDDI_DESTROYPAGINGQUEUE *q) { check(q->hPagingQueue==7); return S_OK; }
HRESULT APIENTRY mapVa(HANDLE,D3DDDI_MAPGPUVIRTUALADDRESS *m) {
    check(m->hPagingQueue==7 && m->hAllocation==41 && m->SizeInPages==2 && m->Protection.Write);
    check(!m->BaseAddress && m->MinimumAddress==BC250_HOSTED_VA_MIN && m->MaximumAddress==BC250_HOSTED_VA_MAX);
    m->VirtualAddress=mapVaAnswer; m->PagingFenceValue=5; return E_PENDING;
}
HRESULT APIENTRY resident(HANDLE,D3DDDI_MAKERESIDENT *r) {
    check(r->hPagingQueue==7 && r->NumAllocations==1 && *r->AllocationList==41 &&
          r->Flags.CantTrimFurther==1 && !r->Flags.MustSucceed && !r->Flags.Reserved &&
          r->Flags.Value==1 && !r->PriorityList);
    if (rejectResident) return E_OUTOFMEMORY;
    if (immediateResident) { r->PagingFenceValue=UINT64_MAX; return S_OK; }
    r->PagingFenceValue=9; return E_PENDING;
}
HRESULT APIENTRY freeVa(HANDLE,const D3DDDICB_FREEGPUVIRTUALADDRESS *f) {
    ++unmaps; check(f->BaseAddress==BC250_HOSTED_VA_MIN && f->Size==8192); return rejectUnmap ? E_FAIL : S_OK;
}
}
namespace {
unsigned cpuWaits=0; int waitMode=0; HANDLE lastWaitEvent=nullptr;
HRESULT APIENTRY waitPaging(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *w) {
    ++cpuWaits; check(w->ObjectCount==1 && *w->ObjectHandleArray==8 && *w->FenceValueArray==9 && w->hAsyncEvent);
    lastWaitEvent=w->hAsyncEvent;
    if (waitMode==3) return E_OUTOFMEMORY;
    if (waitMode==0 || waitMode==4) pagingCpu=9;
    if (waitMode==5) pagingCpu=UINT64_MAX;
    if (waitMode!=2 && waitMode!=4) SetEvent(w->hAsyncEvent);
    return S_OK;
}
}
int main() {
    static_assert(sizeof(BC250_SURFACE_RESOURCE_PRIVATE)==64);
    BC250_SURFACE_RESOURCE_PRIVATE privateData{};
    privateData.Magic=BC250_SURFACE_RESOURCE_MAGIC;
    int shared=-1,cached=-1;
    for (unsigned version=1;version<=3;++version) {
        privateData.Version=version;
        const unsigned size=version==1 ? 12 : version==2 ? 16 : 64;
        for (unsigned share=0;share<=1;++share) for (unsigned access=0;access<=3;++access) {
            privateData.Shared=share; privateData.Access=access;
            check(Bc250SurfaceResourcePolicy(&privateData,size,&shared,&cached));
            check(shared==int(share) && cached==int(version>1 && share && access==2));
        }
        for (unsigned bytes=4;bytes<=68;++bytes) if (bytes!=size)
            check(!Bc250SurfaceResourcePolicy(&privateData,bytes,&shared,&cached) && !shared && !cached);
    }
    privateData.Version=3; privateData.Shared=2;
    check(!Bc250SurfaceResourcePolicy(&privateData,64,&shared,&cached));
    privateData.Shared=1; privateData.Access=4;
    check(!Bc250SurfaceResourcePolicy(&privateData,64,&shared,&cached));
    privateData.Version=4; privateData.Access=0;
    check(!Bc250SurfaceResourcePolicy(&privateData,64,&shared,&cached));
    privateData.Magic=0;
    check(Bc250SurfaceResourcePolicy(&privateData,64,&shared,&cached) && !shared && !cached);
    check(Bc250SurfaceResourcePolicy(nullptr,0,&shared,&cached));

    RuntimeDevice device; device.hDevice=&deviceIdentity;
    device.KTCallbacks.pfnAllocateCb=allocate; device.KTCallbacks.pfnDeallocate2Cb=deallocate;
    RuntimeSurfaceRequest request{}; request.runtime_resource=&resourceIdentity; request.shared=true; request.cpu_read=true;
    request.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,64,16,256,D3DDDIFMT_A8R8G8B8,4096};
    RuntimeSurfaceAllocation surface{};
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG && !allocates);
    RuntimeDomain::Scope scope(device.domain);
    request.primary=true; check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG && !allocates); request.primary=false;
    failAllocate=true; check(allocate_runtime_surface(device,request,surface)==E_OUTOFMEMORY && !surface.allocation);
    failAllocate=false; check(allocate_runtime_surface(device,request,surface)==S_OK && surface.allocation==41 && surface.kernel_resource==42);
    check(allocate_runtime_surface(device,request,surface)==E_UNEXPECTED && allocates==2);
    failFree=true; check(deallocate_runtime_surface(device,surface)==E_FAIL && surface.allocation==41);
    failFree=false; check(deallocate_runtime_surface(device,surface)==S_OK && !surface.runtime_resource && !surface.allocation);
    check(deallocate_runtime_surface(device,surface)==S_OK && deallocates==2);
    request.runtime_resource=nullptr; resourceClose=false;
    check(allocate_runtime_surface(device,request,surface)==S_OK && deallocate_runtime_surface(device,surface)==S_OK);
    device.KTCallbacks.pfnCreatePagingQueueCb=createQueue; device.KTCallbacks.pfnDestroyPagingQueueCb=destroyQueue;
    device.KTCallbacks.pfnMapGpuVirtualAddressCb=mapVa; device.KTCallbacks.pfnMakeResidentCb=resident;
    device.KTCallbacks.pfnFreeGpuVirtualAddressCb=freeVa;
    SurfacePagingQueue queue{}; SurfaceGpuMapping mapping{};
    check(create_surface_paging_queue(device,queue)==S_OK);
    check(map_runtime_surface(device,queue,41,4097,mapping)==S_FALSE && mapping.fence==9 && mapping.resident);
    pagingCpu=5; check(surface_paging_status(queue,mapping)==S_FALSE && unmap_runtime_surface(device,queue,mapping)==E_PENDING && !unmaps);
    device.KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb=waitPaging;
    waitMode=1; check(wait_surface_paging(device,queue,mapping,0)==D3DDDIERR_DEVICEREMOVED && pagingCpu==5);
    waitMode=2; check(wait_surface_paging(device,queue,mapping,0)==D3DDDIERR_DEVICEREMOVED);
    waitMode=3; check(wait_surface_paging(device,queue,mapping,0)==E_OUTOFMEMORY);
    waitMode=0; check(wait_surface_paging(device,queue,mapping,0)==S_OK && pagingCpu==9 && cpuWaits==4);
    const HANDLE cachedPagingEvent=lastWaitEvent;
    check(cachedPagingEvent!=nullptr);
    pagingCpu=5;
    check(wait_surface_paging(device,queue,mapping,0)==S_OK && pagingCpu==9 && cpuWaits==5 &&
          lastWaitEvent==cachedPagingEvent);
    check(wait_surface_paging(device,queue,mapping,0)==S_OK && cpuWaits==5);
    check(wait_surface_paging(device,queue,mapping,10001)==E_INVALIDARG && cpuWaits==5);
    pagingCpu=5; waitMode=4;
    check(wait_surface_paging(device,queue,mapping,0)==S_OK && pagingCpu==9 && cpuWaits==6);
    pagingCpu=5; waitMode=5;
    check(wait_surface_paging(device,queue,mapping,0)==D3DDDIERR_DEVICEREMOVED && cpuWaits==7);
    // L1/L3: waitMode=1 (WAIT_OBJECT_0 with pagingCpu still S_FALSE) and waitMode=2 (WAIT_TIMEOUT) must discard
    // the event instead of caching it (no handle leak and no reuse of an unconfirmed wait handle).
    {
        DWORD hBefore=0, hAfter=0;
        check(GetProcessHandleCount(GetCurrentProcess(),&hBefore)!=FALSE);
        for (int i=0;i<8;++i) {
            pagingCpu=5; waitMode=1;
            check(wait_surface_paging(device,queue,mapping,0)==D3DDDIERR_DEVICEREMOVED);
            pagingCpu=5; waitMode=2;
            check(wait_surface_paging(device,queue,mapping,0)==D3DDDIERR_DEVICEREMOVED);
        }
        check(GetProcessHandleCount(GetCurrentProcess(),&hAfter)!=FALSE);
        check(hAfter<=hBefore);
        // Nested ScopedWaitEvent on the same thread allocates a distinct second handle without leaking.
        ScopedWaitEvent outer;
        ScopedWaitEvent inner;
        check(outer.handle()!=nullptr && inner.handle()!=nullptr && outer.handle()!=inner.handle());
        outer.mark_reusable();
    }
    pagingCpu=9; rejectUnmap=true;
    check(unmap_runtime_surface(device,queue,mapping)==E_FAIL && mapping.address==BC250_HOSTED_VA_MIN);
    rejectUnmap=false; check(unmap_runtime_surface(device,queue,mapping)==S_OK && !mapping.address);
    rejectResident=true; pagingCpu=0;
    check(map_runtime_surface(device,queue,41,4097,mapping)==E_OUTOFMEMORY && mapping.address==BC250_HOSTED_VA_MIN && !mapping.resident && mapping.fence==5);
    pagingCpu=UINT64_MAX; check(surface_paging_status(queue,mapping)==D3DDDIERR_DEVICEREMOVED);
    pagingCpu=5; check(unmap_runtime_surface(device,queue,mapping)==S_OK);
    rejectResident=false; immediateResident=true;
    check(map_runtime_surface(device,queue,41,4097,mapping)==S_OK && mapping.fence==5 && mapping.resident);
    check(unmap_runtime_surface(device,queue,mapping)==S_OK);
    // BD-436: out-of-window VAs (including bit 46 = 0x40020b600000, above max, or below min) are rejected before residency.
    for (UINT64 badVa:{UINT64_C(0x40020b600000),BC250_HOSTED_VA_MAX-4096,BC250_HOSTED_VA_MIN-65536}) {
        mapVaAnswer=badVa; SurfaceGpuMapping bad{};
        check(map_runtime_surface(device,queue,41,4097,bad)==E_FAIL && !bad.resident);
    }
    mapVaAnswer=BC250_HOSTED_VA_MIN;
    check(destroy_surface_paging_queue(device,queue)==S_OK && !queue.queue && !queue.cpu);
    extendedPrivate=true;
    request.texture={BC250_SURFACE_RESOURCE_MAGIC,3,1,2,64,16,1,1,87,1,0,0,40,0,0,0};
    check(allocate_runtime_surface(device,request,surface)==S_OK && deallocate_runtime_surface(device,surface)==S_OK);
    request.texture.Width=63;
    const unsigned beforeInvalidPrivate=allocates;
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG && allocates==beforeInvalidPrivate);
    // M14.1: composed formats at the row's pixel size. Task Manager's shared A8 atlas (32x32, pitch 256)
    // and an FP16 surface (64x16, pitch 512) are allocated; a pitch below the row, a pitch that is not
    // whole pixels, an E26R texture format that is not the LB7A row's and a format outside the table are
    // refused before the callback. The scan-out row X8R8G8B8 stays admitted as before.
    request.texture={BC250_SURFACE_RESOURCE_MAGIC,3,1,2,32,32,1,1,65,1,0,0,40,0,0,0};
    request.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,32,32,256,D3DDDIFMT_A8,8192};
    expectPitch=256; expectSize=8192;
    check(allocate_runtime_surface(device,request,surface)==S_OK && deallocate_runtime_surface(device,surface)==S_OK);
    const unsigned beforeRefusals=allocates;
    request.surface.Pitch=16; check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG);
    request.surface.Pitch=256; request.texture.Format=87;
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG && allocates==beforeRefusals);
    request.texture={BC250_SURFACE_RESOURCE_MAGIC,3,1,2,64,16,1,1,10,1,0,0,40,0,0,0};
    request.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,64,16,256,D3DDDIFMT_A16B16G16R16F,8192};
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG); // 64 * 8 bytes do not fit 256
    request.surface.Pitch=516; request.surface.Size=12288;
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG); request.surface.Size=8192;
    request.surface.Format=D3DDDIFMT_R16F; check(allocate_runtime_surface(device,request,surface)==E_NOTIMPL);
    check(allocates==beforeRefusals);
    request.surface.Format=D3DDDIFMT_A16B16G16R16F; request.surface.Pitch=512; expectPitch=512;
    check(allocate_runtime_surface(device,request,surface)==S_OK && deallocate_runtime_surface(device,surface)==S_OK);
    extendedPrivate=false; request.texture={};
    request.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,64,16,256,D3DDDIFMT_X8R8G8B8,4096};
    expectPitch=256; expectSize=4096;
    check(allocate_runtime_surface(device,request,surface)==S_OK && deallocate_runtime_surface(device,surface)==S_OK);
    // M15.14 increment 3: a scan-out primary. The v3 record carries PRIMARY|SCANOUT and the allocation is a
    // primary of source 0. A torn intent - the bit in the record and not in the request, or the other way
    // round, a scan-out of a non-primary, a scan-out with a cached CPU reader, a scan-out without the v3
    // record - is refused before the callback.
    extendedPrivate=true; expectAccess=5; expectPrimary=true;
    request.runtime_resource=&resourceIdentity; resourceClose=true;
    request.primary=true; request.cpu_read=false; request.scanout=true; request.vidpn_source=0;
    request.texture={BC250_SURFACE_RESOURCE_MAGIC,3,1,5,64,16,1,1,87,1,0,0,40,0,0,0};
    request.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,64,16,256,D3DDDIFMT_A8R8G8B8,4096};
    check(allocate_runtime_surface(device,request,surface)==S_OK && deallocate_runtime_surface(device,surface)==S_OK);
    const unsigned beforeScanout=allocates;
    request.texture.Access=1; check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG);
    request.texture.Access=5; request.scanout=false; check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG);
    request.scanout=true; request.primary=false; request.texture.Access=4;
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG);
    request.primary=true; request.cpu_read=true; request.texture.Access=7;
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG);
    request.cpu_read=false; request.texture={};
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG && allocates==beforeScanout);
    // BD-223 step R3: a scan-out displayable surface with no primary descriptor. The v3 record carries
    // SCANOUT|DISPLAYABLE (0x14) and no PRIMARY, the allocation is not a primary, and the kernel driver's parser
    // admits the record. The torn intents are refused before the callback: the bit missing from the record,
    // PRIMARY next to it, DISPLAYABLE without SCANOUT, and a cached CPU reader.
    expectAccess=BC250_SURFACE_RESOURCE_SCANOUT|BC250_SURFACE_RESOURCE_DISPLAYABLE; expectPrimary=false;
    request.primary=false; request.displayable=true; request.scanout=true; request.cpu_read=false;
    request.texture={BC250_SURFACE_RESOURCE_MAGIC,3,1,expectAccess,64,16,1,1,87,1,0,0,40,0,0,0};
    check(Bc250SurfaceResourceScanout(&request.texture,sizeof(request.texture)));
    check(allocate_runtime_surface(device,request,surface)==S_OK && deallocate_runtime_surface(device,surface)==S_OK);
    const unsigned beforeDisplayable=allocates;
    request.texture.Access=BC250_SURFACE_RESOURCE_SCANOUT;
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG);
    request.texture.Access=expectAccess|BC250_SURFACE_RESOURCE_PRIMARY;
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG);
    request.texture.Access=BC250_SURFACE_RESOURCE_DISPLAYABLE; request.scanout=false;
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG);
    request.scanout=true; request.cpu_read=true; request.texture.Access=expectAccess|BC250_SURFACE_RESOURCE_CPU_READ;
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG && allocates==beforeDisplayable);
    // A scan-out request that is neither a primary nor displayable is still refused.
    request.cpu_read=false; request.displayable=false; request.texture.Access=expectAccess;
    check(allocate_runtime_surface(device,request,surface)==E_INVALIDARG && allocates==beforeDisplayable);
    // BD-453: cross-adapter surface allocation (128-byte pitch, Access CROSS_ADAPTER, R5G6B5 + BGRA8, refusals).
    {
        RuntimeSurfaceRequest xa{};
        xa.runtime_resource=&resourceIdentity; xa.shared=true; xa.cross_adapter=true;
        xa.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,32,32,128,D3DDDIFMT_A8R8G8B8,4096};
        xa.texture={BC250_SURFACE_RESOURCE_MAGIC,3,1,BC250_SURFACE_RESOURCE_CROSS_ADAPTER,32,32,1,1,
                    DXGI_FORMAT_B8G8R8A8_UNORM,1,0,0,0,0,0,0};
        extendedPrivate=true; expectPrimary=false; expectAccess=BC250_SURFACE_RESOURCE_CROSS_ADAPTER;
        expectPitch=128; expectSize=4096;
        check(allocate_runtime_surface(device,xa,surface)==S_OK && deallocate_runtime_surface(device,surface)==S_OK);
        xa.surface.Format=BC250_FORMAT_R5G6B5; xa.texture.Format=DXGI_FORMAT_B5G6R5_UNORM;
        check(allocate_runtime_surface(device,xa,surface)==S_OK && deallocate_runtime_surface(device,surface)==S_OK);
        xa.surface.Format=BC250_FORMAT_A2B10G10R10_XR_BIAS; xa.texture.Format=DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM;
        check(allocate_runtime_surface(device,xa,surface)==S_OK && deallocate_runtime_surface(device,surface)==S_OK);
        // X8B8G8R8 pairs cleanly with R8G8B8A8_UNORM; A2B10G10R10_XR_BIAS pairs with XR_BIAS; A2R10G10B10 is refused.
        CrossAdapterSurfaceFormat caFmt{};
        check(runtime_cross_adapter_format_by_d3dddi(BC250_FORMAT_A2B10G10R10_XR_BIAS,caFmt) &&
              caFmt.dxgi==DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM &&
              caFmt.d3dddi==BC250_FORMAT_A2B10G10R10_XR_BIAS && caFmt.bytes_per_pixel==4);
        check(runtime_cross_adapter_format(BC250_FORMAT_A2B10G10R10_XR_BIAS,DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM,caFmt) &&
              caFmt.d3dddi==BC250_FORMAT_A2B10G10R10_XR_BIAS && caFmt.bytes_per_pixel==4);
        check(runtime_cross_adapter_format_by_d3dddi(BC250_FORMAT_X8B8G8R8,caFmt) &&
              caFmt.dxgi==DXGI_FORMAT_R8G8B8A8_UNORM && caFmt.d3dddi==BC250_FORMAT_X8B8G8R8 && caFmt.bytes_per_pixel==4);
        check(runtime_cross_adapter_format(BC250_FORMAT_X8B8G8R8,DXGI_FORMAT_R8G8B8A8_UNORM,caFmt) &&
              caFmt.d3dddi==BC250_FORMAT_X8B8G8R8 && caFmt.bytes_per_pixel==4);
        check(!runtime_cross_adapter_format(BC250_FORMAT_X8B8G8R8,DXGI_FORMAT_B8G8R8A8_UNORM,caFmt));
        check(!runtime_cross_adapter_format_by_d3dddi(BC250_FORMAT_A2R10G10B10,caFmt));
        check(!runtime_cross_adapter_format(BC250_FORMAT_A2R10G10B10,DXGI_FORMAT_R10G10B10A2_UNORM,caFmt));
        const unsigned beforeXaBad=allocates;
        xa.surface.Pitch=64; check(allocate_runtime_surface(device,xa,surface)==E_INVALIDARG);
        xa.surface.Pitch=128; xa.shared=false; check(allocate_runtime_surface(device,xa,surface)==E_INVALIDARG);
        xa.shared=true; xa.primary=true; check(allocate_runtime_surface(device,xa,surface)==E_INVALIDARG);
        xa.primary=false; xa.texture.Access=0; check(allocate_runtime_surface(device,xa,surface)==E_INVALIDARG);
        check(allocates==beforeXaBad);
    }
    std::cout << "PASS runtime surface allocation ABI, domain, failure retention, resource-handle close and the scan-out record\n";
}
