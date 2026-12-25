// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "runtime-bridge.h"
#include "thread-wait-event.h"
#include <cstdlib>
#include <string>
#include <thread>
namespace {
using namespace bc250::umd;
void check(bool ok) { if (!ok) std::abort(); }
int id, present, render1, render2;
UINT64 cpu_fence=0, progress1=0, progress2=0;
std::string order;
unsigned cpu_waits=0, signals=0;
bool fail_signal=false, fail_cpu_wait=false;
HANDLE last_wait_event=nullptr;
HRESULT APIENTRY create(HANDLE h, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *a) {
    check(h==&id && a->Info.Type==D3DDDI_MONITORED_FENCE);
    a->hSyncObject=80; a->Info.MonitoredFence.FenceValueCPUVirtualAddress=&cpu_fence;
    order+='C'; return S_OK;
}
HRESULT APIENTRY wait(HANDLE h, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *a) {
    check(h==&id && a->hContext==&present && a->ObjectCount==2);
    check(a->ObjectHandleArray[0]==11 && a->ObjectHandleArray[1]==12);
    check(a->MonitoredFenceValueArray[0]==7 && a->MonitoredFenceValueArray[1]==9);
    order+='W'; return S_OK;
}
HRESULT APIENTRY signal(HANDLE h, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *a) {
    check(h==&id && a->ObjectCount==1 && *a->ObjectHandleArray==80);
    check(a->BroadcastContextCount==1 && *a->BroadcastContextArray==&present);
    check(*a->MonitoredFenceValueArray==signals+1);
    ++signals; order+='S'; return fail_signal ? E_FAIL : S_OK;
}
HRESULT APIENTRY idle(HANDLE h, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *a) {
    check(h==&id && a->ObjectCount==1 && *a->ObjectHandleArray==80 && *a->FenceValueArray==1 && a->hAsyncEvent);
    ++cpu_waits; last_wait_event=a->hAsyncEvent;
    if (fail_cpu_wait) return E_OUTOFMEMORY;
    check(SetEvent(a->hAsyncEvent)!=FALSE); return S_OK;
}
}
void test_present_bridge() {
    RuntimeDevice device;
    device.hDevice=&id; device.present_context=&present;
    device.KTCallbacks.pfnCreateSynchronizationObject2Cb=create;
    device.KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb=wait;
    device.KTCallbacks.pfnSignalSynchronizationObjectFromGpu2Cb=signal;
    device.KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb=idle;
    HostBridge b{}; b.device=&device;
    b.contexts[0]=&render1; b.contexts[1]=&render2;
    b.progress[0]={1,11,7,&progress1}; b.progress[1]={2,12,9,&progress2};
    check(queue_present_wait(b)==E_INVALIDARG);
    {
        RuntimeDomain::Scope entry(device.domain);
        check(queue_present_wait(b)==S_OK && order=="CW" && cpu_waits==0);
        check(signal_present(b)==S_OK && b.present_value==1 && order=="CWS" && cpu_waits==0);
        check(queue_present_wait(b)==S_OK && order=="CWSW"); // Fence reused, no second create.
        check(wait_present_idle(b)==S_OK && cpu_waits==1);
        const HANDLE first_event=last_wait_event;
        check(first_event!=nullptr);
        // BD-065: one value. Zero needs no wait; a value never signalled is refused; a value the CPU-visible
        // fence already reached returns without a runtime wait.
        check(wait_present_value(b,0)==S_OK && wait_present_value(b,2)==E_INVALIDARG && cpu_waits==1);
        cpu_fence=1; check(wait_present_value(b,1)==S_OK && cpu_waits==1); cpu_fence=0;
        check(wait_present_value(b,1)==S_OK && cpu_waits==2 && last_wait_event==first_event);
        // Callback failure discards the event instead of returning a possibly dirty handle to the FLS cache,
        // and subsequent waits recreate and reuse a fresh cached handle cleanly.
        fail_cpu_wait=true;
        check(wait_present_value(b,1)==E_OUTOFMEMORY && cpu_waits==3);
        fail_cpu_wait=false;
        check(wait_present_value(b,1)==S_OK && cpu_waits==4);
        const HANDLE fresh_event=last_wait_event;
        check(fresh_event!=nullptr);
        check(wait_present_value(b,1)==S_OK && cpu_waits==5 && last_wait_event==fresh_event);
        // Nested / re-entrant ScopedWaitEvent on the same thread must yield distinct valid handles, and a
        // non-reusable (timed-out / failed) event must be closed rather than returned to FLS.
        {
            ScopedWaitEvent outer;
            check(outer.handle()==fresh_event);
            {
                ScopedWaitEvent inner;
                check(inner.handle()!=nullptr && inner.handle()!=outer.handle());
                check(SetEvent(inner.handle())!=FALSE);
                check(WaitForSingleObject(outer.handle(),0)==WAIT_TIMEOUT);
                check(WaitForSingleObject(inner.handle(),0)==WAIT_OBJECT_0);
                // Leave inner unmarked (simulating timeout discard): closes inner without clobbering FLS.
            }
            outer.mark_reusable();
        }
        // Outer's handle returned to FLS; next wait reuses it.
        check(wait_present_value(b,1)==S_OK && cpu_waits==6 && last_wait_event==fresh_event);
        // Discarding a timed-out event must not leak kernel handles or leave a dirty signaled event in FLS.
        {
            DWORD before_discard=0, after_discard=0;
            check(GetProcessHandleCount(GetCurrentProcess(),&before_discard)!=FALSE);
            for (int i=0;i<16;++i) {
                ScopedWaitEvent timed_out;
                check(timed_out.handle()!=nullptr);
                check(SetEvent(timed_out.handle())!=FALSE);
                // Intentionally not calling mark_reusable(): timed-out/dirty handle must be closed and discarded.
            }
            check(GetProcessHandleCount(GetCurrentProcess(),&after_discard)!=FALSE);
            check(after_discard<=before_discard);
            // Next fresh event must start non-signaled (never reusing a dirty handle).
            ScopedWaitEvent clean;
            check(clean.handle()!=nullptr && WaitForSingleObject(clean.handle(),0)==WAIT_TIMEOUT);
            clean.mark_reusable();
        }
        // Thread-exit FLS cleanup: spawning and joining worker threads that each wait twice must reuse their
        // per-thread cached event and close it on thread exit without leaking kernel handles.
        auto run_worker_wait=[&]() {
            RuntimeDevice wd;
            wd.hDevice=&id; wd.present_context=&present;
            wd.KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb=idle;
            HostBridge wb{}; wb.device=&wd; wb.present_sync=80; wb.present_value=1;
            UINT64 wf=0; wb.present_cpu=&wf;
            RuntimeDomain::Scope ws(wd.domain);
            check(wait_present_value(wb,1)==S_OK);
            const HANDLE h1=last_wait_event;
            check(wait_present_value(wb,1)==S_OK && last_wait_event==h1);
        };
        std::thread(run_worker_wait).join(); // warm one thread first
        DWORD handles_before=0, handles_after=0;
        check(GetProcessHandleCount(GetCurrentProcess(),&handles_before)!=FALSE);
        for (int t=0;t<16;++t) std::thread(run_worker_wait).join();
        check(GetProcessHandleCount(GetCurrentProcess(),&handles_after)!=FALSE);
        check(handles_after<=handles_before+4);
        std::thread worker([&] {
            check(signal_present(b)==E_INVALIDARG);
            check(wait_present_idle(b)==E_INVALIDARG);
            check(wait_present_value(b,1)==E_INVALIDARG);
        }); worker.join();
        b.present_value=UINT64_MAX-1;
        check(FAILED(signal_present(b)) && signals==1); // Never publish loss sentinel.
        b.present_value=1; fail_signal=true;
        check(FAILED(signal_present(b)) && b.present_value==1 && b.submission_failed);
        check(FAILED(queue_present_wait(b)));
    }
    check(signals==2 && cpu_waits==40);
}
