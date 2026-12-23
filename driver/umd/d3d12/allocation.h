/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <d3d12umddi.h>
#include "ddi-trace.h"
#include "stdio-log.h"
namespace native12 {
// One allocation, invoked synchronously from its owning device's DDI thread.
// The owner must retain this record after failed release and invalidate callbacks
// before runtime lifetime ends. Destruction never retries a runtime callback.
// GPU retirement, residency and Vulkan import remain the caller's responsibility.
// Contract: WDK 10.0.26100 d3d12umddi.h ALLOCATE/DEALLOCATE_0022;
// hKMResource is reserved. This helper does not interpret it as a resource handle.
// Handle names this allocation alone. Owner names the runtime resource the allocation was created
// with and no handle: the caller has proven that the resource's uses have retired and that the
// resource's own DDI is running, which this wrapper cannot know.
enum class ReleaseForm { Handle, Owner };
// Retired: the caller has proven that no GPU work uses the allocation. Only then does the release
// carry ASSUME_NOT_IN_USE and SYNCHRONOUS_DESTROY. Owner is never released otherwise.
// NotInUse (BD-200): the hosted ICD has proven it, and asked for DestroyAllocation2 with AssumeNotInUse
// alone (D3DDDICB_DESTROYALLOCATION2FLAGS, d3dukmdt.h, WDK 10.0.26100). The release carries
// ASSUME_NOT_IN_USE alone, so the runtime destroys the allocation without waiting for the work queued
// later and does not wait for the memory to come back. The handle form only.
enum class Retirement { Unknown, Retired, NotInUse };
class RuntimeAllocation final {
    D3D12DDI_HRTDEVICE runtime_{};
    PFND3D12DDI_ALLOCATE_CB_0022 allocate_{};
    PFND3D12DDI_DEALLOCATE_CB_0022 deallocate_{};
    D3DKMT_HANDLE allocation_{};
    HANDLE resource_{};                         // the runtime owner the allocation was created with
    D3DGPU_VIRTUAL_ADDRESS address_{};
    // BD-075 / d3cc07b7: the allocation came from the runtime already opened (pfnOpenHeapAndResource), so no
    // allocate callback created it. Per DirectX-Specs ResourceHeaps.md ("DestroyHeap"), pfnDestroyHeapAndResource
    // still calls pfnDeallocateCb with the resource's HRTRESOURCE (ReleaseForm::Owner); failed-open rollbacks and
    // device teardown forget it without calling pfnDeallocateCb (ReleaseForm::Handle).
    bool borrowed_{};
    // What the allocate callback left in the two fields that this driver sends as zero: the information flags of
    // the allocation and the reserved hKMResource. Kept as numbers for a diagnostic line (heap-import.cpp,
    // envelope_note) and never interpreted: no document says that the runtime writes either of them.
    unsigned returned_flags_{};
    D3DKMT_HANDLE returned_resource_{};
public:
    RuntimeAllocation(D3D12DDI_HRTDEVICE runtime,
                      const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062& callbacks) noexcept
        : runtime_(runtime),allocate_(callbacks.pfnAllocateCb),deallocate_(callbacks.pfnDeallocateCb) {}
    RuntimeAllocation(const RuntimeAllocation&)=delete;
    RuntimeAllocation& operator=(const RuntimeAllocation&)=delete;
    HRESULT open(const D3D12DDICB_ALLOCATE_0022& request) noexcept {
        if(allocation_) return E_UNEXPECTED;
        if(!allocate_ || !deallocate_ || request.NumAllocations!=1 || !request.pAllocationInfo ||
           request.hKMResource || (request.PrivateDriverDataSize && !request.pPrivateDriverData)) return E_INVALIDARG;
        auto info=*request.pAllocationInfo;
        if(info.hAllocation || (info.PrivateDriverDataSize && !info.pPrivateDriverData)) return E_INVALIDARG;
        // Copy the in/out descriptor. Private-data buffers are borrowed only for
        // this synchronous call and are not retained in the owner record.
        auto args=request;args.pAllocationInfo=&info;
        // The callback's own edges, after the local checks: what it was given and what it returned.
        const bool traced=ddi_trace_enabled();
        if(traced){
            amdgpu_wddm_log::print("{\"event\":\"allocate-callback\",\"edge\":\"begin\",\"experiment\":\"%s\","
                "\"allocations\":%u,\"runtime_resource\":%u,\"kernel_resource\":%u,\"private_size\":%u,"
                "\"info_flags\":%u,\"source\":%u,"
                "\"info_private_size\":%u,\"thread\":%lu}\n",ddi_experiment_name(),args.NumAllocations,
                args.hResource?1u:0u,args.hKMResource?1u:0u,args.PrivateDriverDataSize,static_cast<unsigned>(info.Flags),
                static_cast<unsigned>(info.VidPnSourceId),info.PrivateDriverDataSize,GetCurrentThreadId());
            amdgpu_wddm_log::flush();
        }
        HRESULT hr=allocate_(runtime_,&args);
        if(traced){
            amdgpu_wddm_log::print("{\"event\":\"allocate-callback\",\"edge\":\"end\",\"status\":\"%08lx\","
                "\"allocation\":%u,\"thread\":%lu}\n",static_cast<unsigned long>(hr),info.hAllocation?1u:0u,
                GetCurrentThreadId());
            amdgpu_wddm_log::flush();
        }
        if(FAILED(hr)) return hr;
        if(!info.hAllocation) return E_UNEXPECTED;
        allocation_=info.hAllocation;address_=info.GpuVirtualAddress;resource_=request.hResource;
        returned_flags_=static_cast<unsigned>(info.Flags);returned_resource_=args.hKMResource;
        return S_OK;
    }
    // BD-075 / d3cc07b7: adopts an allocation the runtime opened for this device, keeping its HRTRESOURCE so
    // pfnDestroyHeapAndResource can release the kernel DXGRESOURCE/DXGALLOCATION via pfnDeallocateCb.
    HRESULT adopt(D3DKMT_HANDLE allocation,HANDLE rt_resource=nullptr) noexcept {
        if(allocation_) return E_UNEXPECTED;
        if(!allocation) return E_INVALIDARG;
        allocation_=allocation;address_=0;resource_=rt_resource;borrowed_=true;
        return S_OK;
    }
    HRESULT close(ReleaseForm form=ReleaseForm::Handle,Retirement retirement=Retirement::Unknown) noexcept {
        if(!allocation_) return S_OK;
        // A borrowed allocation is forgotten without pfnDeallocateCb on failed-open rollback and device teardown
        // (ReleaseForm::Handle). Inside pfnDestroyHeapAndResource (ReleaseForm::Owner) it calls pfnDeallocateCb
        // with its HRTRESOURCE (or HandleList fallback if rt_owner was null), with ASSUME_NOT_IN_USE|SYNCHRONOUS_DESTROY
        // when retired or NONE when retirement is unknown.
        if(borrowed_ && form==ReleaseForm::Handle){
            allocation_=0;address_=0;resource_=nullptr;
            return S_OK;
        }
        if(!deallocate_) return E_UNEXPECTED;
        const bool by_resource=form==ReleaseForm::Owner;
        if(borrowed_){
            if(retirement==Retirement::NotInUse) return E_UNEXPECTED;
        } else {
            if(by_resource && (!resource_ || retirement!=Retirement::Retired)) return E_UNEXPECTED;
        }
        static_assert(D3D12DDI_DEALLOCATE_FLAGS_0022_ASSUME_NOT_IN_USE==0x1,
                      "d3d12umddi.h: ASSUME_NOT_IN_USE is the AssumeNotInUse bit of D3DDDICB_DESTROYALLOCATION2FLAGS");
        D3D12DDICB_DEALLOCATE_0022 args{};
        if(by_resource && resource_)args.hResource=resource_;
        else {args.NumAllocations=1;args.HandleList=&allocation_;}  // this allocation only (or defensive fallback)
        // A resident object's allocation (DirectX-Specs, ResourceHeaps.md, "Resident Object
        // Destruction Requirements"): not in use, destroyed before the call returns. Without the
        // caller's proof of retirement the flags stay NONE.
        args.Flags=retirement==Retirement::Retired?static_cast<D3D12DDI_DEALLOCATE_FLAGS_0022>(
            D3D12DDI_DEALLOCATE_FLAGS_0022_ASSUME_NOT_IN_USE|D3D12DDI_DEALLOCATE_FLAGS_0022_SYNCHRONOUS_DESTROY):
            retirement==Retirement::NotInUse?D3D12DDI_DEALLOCATE_FLAGS_0022_ASSUME_NOT_IN_USE:
            D3D12DDI_DEALLOCATE_FLAGS_0022_NONE;
        const bool traced=ddi_trace_enabled();
        if(traced){
            amdgpu_wddm_log::print("{\"event\":\"deallocate-callback\",\"edge\":\"begin\",\"experiment\":\"%s\","
                "\"resource\":%u,\"owner_known\":%u,\"allocations\":%u,\"flags\":%u,\"thread\":%lu}\n",
                ddi_experiment_name(),args.hResource?1u:0u,resource_?1u:0u,args.NumAllocations,
                static_cast<unsigned>(args.Flags),GetCurrentThreadId());
            amdgpu_wddm_log::flush();
        }
        HRESULT hr=deallocate_(runtime_,&args);
        if(traced){
            amdgpu_wddm_log::print("{\"event\":\"deallocate-callback\",\"edge\":\"end\",\"status\":\"%08lx\","
                "\"thread\":%lu}\n",static_cast<unsigned long>(hr),GetCurrentThreadId());
            amdgpu_wddm_log::flush();
        }
        if(SUCCEEDED(hr)){allocation_=0;address_=0;resource_=nullptr;}
        return hr;
    }
    void invalidate_runtime() noexcept {runtime_={};allocate_=nullptr;deallocate_=nullptr;resource_=nullptr;}
    // The runtime resource is gone or going: the allocation stays owned, the owner is never named again.
    void revoke_owner() noexcept {resource_=nullptr;}
    bool owner_known() const noexcept {return resource_!=nullptr;}
    D3DKMT_HANDLE handle() const noexcept {return allocation_;}
    D3DGPU_VIRTUAL_ADDRESS address() const noexcept {return address_;}
    unsigned returned_flags() const noexcept {return returned_flags_;}
    D3DKMT_HANDLE returned_resource() const noexcept {return returned_resource_;}
};
}
