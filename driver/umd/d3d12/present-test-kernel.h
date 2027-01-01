// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include <windows.h>
#include <d3d12umddi.h>
#include <cassert>

namespace {
const HANDLE kPresentContext=reinterpret_cast<HANDLE>(UINT_PTR{0x30000033});
const HANDLE kQueueContext=reinterpret_cast<HANDLE>(UINT_PTR{0x10000011});
// Fence handles in the order the fake makes them: a context's present fence first, then the copy fences.
constexpr D3DKMT_HANDLE kFirstFence=0x900;
constexpr unsigned kFakeFences=8;
// The kernel callbacks of a device, as far as the present context uses them: each call is recorded in order, as an
// operation letter (C/c create/destroy context, F/f create/destroy fence, S GPU signal, W GPU wait, P CPU wait), the
// context it names, its object and its value. The device handle is this object. The fake has no CPU signal callback:
// rule D never needs one.
struct FakeKernel {
    struct Event {char op;HANDLE context;D3DKMT_HANDLE object;UINT64 value;};
    enum CpuWait {Complete,Wake,Never};         // the CPU wait reaches its value, wakes with wake_value, or never ends
    Event events[48]{};
    unsigned count{},contexts_live{},fences_live{},fences_made{};
    HRESULT create_hr{S_OK},fence_hr{S_OK},signal_hr{S_OK},wait_hr{S_OK};
    CpuWait cpu_wait{Complete};
    UINT64 wake_value{};
    bool forbid_destroy{};                      // R3: a destroy callback entered from here on fails the suite
    UINT64 values[kFakeFences]{};               // what each fence's CPU address reads
    bool live[kFakeFences]{};
    D3DDDI_DEVICECALLBACKS cb{};
    UINT64& value(D3DKMT_HANDLE fence) {
        assert(fence>=kFirstFence && fence<kFirstFence+kFakeFences);
        return values[fence-kFirstFence];
    }
    void push(char op,HANDLE context,D3DKMT_HANDLE object,UINT64 v) {
        assert(count<48);events[count++]={op,context,object,v};
    }
    bool is(unsigned i,char op,HANDLE context,D3DKMT_HANDLE object,UINT64 v) const {
        return i<count && events[i].op==op && events[i].context==context && events[i].object==object &&
            events[i].value==v;
    }
    bool ops(unsigned first,const char* expected) const {
        for(unsigned i=0;expected[i];++i)if(first+i>=count || events[first+i].op!=expected[i])return false;
        return true;
    }
    FakeKernel() {
        cb.pfnCreateContextVirtualCb=[](HANDLE h,D3DDDICB_CREATECONTEXTVIRTUAL* a)->HRESULT {
            auto& k=*static_cast<FakeKernel*>(h);
            assert(!a->hContext && a->NodeOrdinal==0 && a->EngineAffinity==1 && !a->Flags.Value);
            assert(!a->pPrivateDriverData && !a->PrivateDriverDataSize);    // what makes it no UMD context
            k.push('C',nullptr,0,0);
            if(FAILED(k.create_hr))return k.create_hr;
            ++k.contexts_live;a->hContext=kPresentContext;return S_OK;
        };
        cb.pfnDestroyContextCb=[](HANDLE h,const D3DDDICB_DESTROYCONTEXT* a)->HRESULT {
            auto& k=*static_cast<FakeKernel*>(h);
            assert(!k.forbid_destroy && a->hContext==kPresentContext && k.contexts_live);
            k.push('c',a->hContext,0,0);--k.contexts_live;return S_OK;
        };
        cb.pfnCreateSynchronizationObject2Cb=[](HANDLE h,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2* a)->HRESULT {
            auto& k=*static_cast<FakeKernel*>(h);
            assert(a->Info.Type==D3DDDI_MONITORED_FENCE && a->Info.MonitoredFence.EngineAffinity==1 && !a->hSyncObject);
            k.push('F',nullptr,0,0);
            if(FAILED(k.fence_hr))return k.fence_hr;
            assert(k.fences_made<kFakeFences);
            const D3DKMT_HANDLE fence=kFirstFence+k.fences_made++;
            ++k.fences_live;k.live[fence-kFirstFence]=true;a->hSyncObject=fence;
            a->Info.MonitoredFence.FenceValueCPUVirtualAddress=&k.value(fence);return S_OK;
        };
        cb.pfnDestroySynchronizationObjectCb=[](HANDLE h,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT* a)->HRESULT {
            auto& k=*static_cast<FakeKernel*>(h);
            assert(!k.forbid_destroy && k.fences_live);
            assert(a->hSyncObject>=kFirstFence && a->hSyncObject<kFirstFence+kFakeFences);
            assert(k.live[a->hSyncObject-kFirstFence]);
            k.live[a->hSyncObject-kFirstFence]=false;
            k.push('f',nullptr,a->hSyncObject,0);--k.fences_live;return S_OK;
        };
        cb.pfnSignalSynchronizationObjectFromGpu2Cb=[](HANDLE h,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2* a)->HRESULT {
            auto& k=*static_cast<FakeKernel*>(h);
            assert(a->ObjectCount==1 && a->BroadcastContextCount==1 && !a->Flags.Value);
            k.push('S',a->BroadcastContextArray[0],a->ObjectHandleArray[0],a->MonitoredFenceValueArray[0]);
            return k.signal_hr;
        };
        cb.pfnWaitForSynchronizationObjectFromGpuCb=[](HANDLE h,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU* a)->HRESULT {
            auto& k=*static_cast<FakeKernel*>(h);
            assert(a->ObjectCount==1);
            k.push('W',a->hContext,a->ObjectHandleArray[0],a->MonitoredFenceValueArray[0]);
            return k.wait_hr;
        };
        cb.pfnWaitForSynchronizationObjectFromCpuCb=[](HANDLE h,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU* a)->HRESULT {
            auto& k=*static_cast<FakeKernel*>(h);
            assert(a->ObjectCount==1 && a->hAsyncEvent);
            k.push('P',nullptr,a->ObjectHandleArray[0],a->FenceValueArray[0]);
            if(k.cpu_wait==Complete){k.value(a->ObjectHandleArray[0])=a->FenceValueArray[0];SetEvent(a->hAsyncEvent);}
            else if(k.cpu_wait==Wake){k.value(a->ObjectHandleArray[0])=k.wake_value;SetEvent(a->hAsyncEvent);}
            return S_OK;
        };
    }
};
} // namespace
