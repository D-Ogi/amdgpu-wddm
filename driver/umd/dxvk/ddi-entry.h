/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "device-owner.h"
#include "ddi-error-policy.h"
#include <new>
#include <source_location>
#include <utility>
#include "diagnostics.h"
namespace bc250::umd {
struct DdiDeviceHandle { DeviceOwner *owner=nullptr; };
inline HRESULT ddi_map_status(HRESULT hr,bool doNotWait) {
    if (doNotWait && hr==DXGI_ERROR_WAS_STILL_DRAWING) return DXGI_DDI_ERR_WASSTILLDRAWING;
    // ResourceMap permits only DEVICEREMOVED, or WASSTILLDRAWING with DONOTWAIT.
    // Even allocation failure from WRITE_DISCARD must use the terminal DDI path.
    return FAILED(hr) ? D3DDDIERR_DEVICEREMOVED : hr;
}
// `status` is the status this entry reports, not a private reason code: it must be one the entry's
// reference page allows for `policy`. The log keeps the source line, so the condition stays
// identifiable without smuggling an illegal status past the runtime. ddi_class_status is the last
// guard: a status the page does not allow becomes the page's own general failure, and an entry whose
// page allows no status at all reports nothing.
// The "M14 DDI error" lines a process may still write. A namespace variable, so the host test can see that an
// ordinary answer (ddi_report_is_failure) writes no line.
inline std::atomic_uint ddi_error_line_budget{32};
BC250_UMD_NOINLINE inline void report_ddi_error(DeviceOwner &owner,HRESULT status,
    DdiErrorClass policy=DdiErrorClass::removed_only,
    const std::source_location where=std::source_location::current()) {
    const HRESULT reported=ddi_class_status(policy,status);
    unsigned count=0;
    if (ddi_report_is_failure(policy,reported)) {
        count=ddi_error_line_budget.load(std::memory_order_relaxed);
        while(count && !ddi_error_line_budget.compare_exchange_weak(count,count-1,std::memory_order_relaxed)){}
    }
    if(count) {
        char message[768];
        std::snprintf(message,sizeof(message),
            "M14 DDI error HRESULT=%08X class=%u reported=%08X line=%u function=%.600s\n",
            static_cast<unsigned>(status),static_cast<unsigned>(policy),
            static_cast<unsigned>(reported),where.line(),where.function_name());
        OutputDebugStringA(message);
        // BD-253: also on the AMDGPU_WDDM_LOG sink. A device that an entry removed had no line in the game log.
        amdgpu_wddm_log::print("%s",message);
    }
    if (reported==S_OK) return; // This entry may report no status at all.
    auto &r=owner.runtime();
    if (r.UMCallbacks.pfnSetErrorCb) r.UMCallbacks.pfnSetErrorCb(r.hRTCoreLayer,reported);
}
// A lost context and an exception are terminal for the device, so they report device removal where
// the entry allows it. A check-type or tile entry does not allow it, and then the entry reports the
// strongest status its own page allows, through ddi_class_internal_failure.
template<typename F> void enter_context(D3D10DDI_HDEVICE handle,F &&call,
    DdiErrorClass policy=DdiErrorClass::removed_only) noexcept {
    auto *storage=static_cast<DdiDeviceHandle *>(handle.pDrvPrivate);
    if (!storage || !storage->owner) return;
    auto &owner=*storage->owner;
    RuntimeDomain::Scope scope(owner.runtime().domain);
    // The class travels with the thread for the length of the entry: the host bridge reports a lost
    // device from inside the engine, where the entry that is running is not an argument it can take.
    DdiEntryClassScope entryClass(policy);
    if (!owner.context()) { report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED,policy); return; }
    try { call(*owner.context()); }
    catch (const std::bad_alloc &) {
        report_ddi_error(owner,ddi_status_allowed(policy,E_OUTOFMEMORY) ? E_OUTOFMEMORY : D3DDDIERR_DEVICEREMOVED,policy);
    }
    catch (...) { report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED,policy); }
}
// Out-of-line cold fallback for enter_context_direct(). Kept noinline so clang-cl does not
// inline C++ EH tables, DdiEntryClassScope, or RuntimeDomain::Scope into hot DDI wrappers,
// and takes arguments directly instead of a stack-allocated capturing closure so the fast path
// needs no address-taken local or stack security cookie.
template<auto Call,typename... Args> BC250_UMD_NOINLINE void enter_context_fallback(
    D3D10DDI_HDEVICE handle,Args... args) noexcept {
    enter_context(handle,[&](ID3D11DeviceContext4 &context){ Call(context,args...); });
}
// Fast inline entry for baseline (removed_only) hot DDI recording paths whose COM callees do not
// throw across the DLL boundary. Uses RuntimeDomain::DirectGuard (inline domain authority and
// BD-592 MXCSR/x87 mask check) with no try/catch, no C++ EH unwind frame, and no redundant
// DdiEntryClassScope write at baseline; falls back to enter_context_fallback() on foreign-domain
// nesting, unmasked SSE/x87 exceptions, missing context, non-baseline class, or latched loss.
template<auto Call,typename... Args> BC250_UMD_FORCEINLINE void enter_context_direct(
    D3D10DDI_HDEVICE handle,Args... args) {
    auto *storage=static_cast<DdiDeviceHandle *>(handle.pDrvPrivate);
    if (!storage || !storage->owner) return;
    auto &owner=*storage->owner;
    if (auto *context=owner.context(); context && !owner.device_lost_fast() && ddi_entry_at_baseline()) {
        RuntimeDomain::DirectGuard guard;
        if (guard.enter(owner.runtime().domain)) {
            Call(*context,args...);
            guard.leave();
            return;
        }
    }
    enter_context_fallback<Call>(handle,args...);
}

}
