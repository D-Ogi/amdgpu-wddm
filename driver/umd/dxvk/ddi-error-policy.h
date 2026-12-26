/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <d3d10umddi.h>
#include <winerror.h>
namespace bc250::umd {
// A DDI entry with a void return reports a failure through pfnSetErrorCb. Each entry's reference page
// names the statuses the runtime accepts from that entry. A status outside that set is not an error
// report: the runtime treats it as a driver bug, logs it and removes the device on purpose
// (ref/windows-driver-docs/.../display/handling-errors.md). The class below is that allowed set, and
// every report goes through ddi_class_status, so an entry can only report what its page allows.
//
// The per-entry class table lives next to the gate that enforces it: tools/quality/ddi_error_policy.py
// carries the entry name, the class and the reference page that states the set.
// AllowDeviceRemoved is the baseline of handling-errors.md: every entry may report device removal,
// and only a capability-check entry may not ("The driver cannot return D3DDDIERR_DEVICEREMOVED for
// any check-type function"). The classes below therefore split in two: the ordinary classes, which
// carry device removal next to whatever their own page names, and the `check_` classes, which carry
// their page's statuses and never device removal.
enum class DdiErrorClass {
    // AllowDeviceRemoved. Set, clear, copy, destroy, draw, flush and tile data entries.
    removed_only,
    // AllowOutOfMemory. Every Create* entry except CreateResource and CreateQuery.
    out_of_memory,
    // OpenResource: + D3DDDIERR_APPLICATIONERROR for non-OOM open refusals (BD-058: dwmcore.dll fail-fasts
    // with 0xC00001AD on E_OUTOFMEMORY from OpenResource).
    open_resource,
    // CreateResource: + DXGI_DDI_ERR_UNSUPPORTED, which is a per-call failure for a primary only.
    // The request narrows this set: ddi_create_resource_status below gives the one status to report.
    unsupported,
    // CreateQuery: + DXGI_DDI_ERR_NONEXCLUSIVE, because counters are exclusive.
    non_exclusive,
    // AllowMapErrors and AllowGetDataErrors: + DXGI_DDI_ERR_WASSTILLDRAWING.
    still_drawing,
    // UpdateTileMappings, CopyTileMappings and GetMipPacking: + E_INVALIDARG for a missing argument.
    // None of the three is a check-type entry, so a lost device still reports removal.
    invalid_arg,
    // ResizeTilePool: + E_INVALIDARG for the size and E_OUTOFMEMORY for the page tables.
    invalid_arg_oom,
    // GenMips: + E_FAIL for the resource flags and E_INVALIDARG for the MIP type.
    fail_or_invalid_arg,
    // CheckMultisampleQualityLevels: E_INVALIDARG only. A check-type entry answers after the device
    // is gone, so device removal is not among its statuses.
    check_invalid_arg,
    // CheckFormatSupport: E_FAIL and E_INVALIDARG.
    check_fail_or_invalid_arg,
    // CheckCounter: DXGI_DDI_ERR_UNSUPPORTED for a well-known counter, E_INVALIDARG for the
    // arguments of a device-dependent one.
    check_unsupported,
    // CheckCounterInfo, CheckDeferredContextHandleSizes and the other capability answers: no status.
    nothing,
};
// API HRESULT values are not the DDI values, even for the same condition.
constexpr HRESULT ddi_device_status(HRESULT hr) {
    switch (hr) {
    case DXGI_ERROR_DEVICE_REMOVED:
    case DXGI_ERROR_DEVICE_RESET:
    case DXGI_ERROR_DEVICE_HUNG:
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return D3DDDIERR_DEVICEREMOVED;
    default: return hr;
    }
}
constexpr bool ddi_status_allowed(DdiErrorClass policy,HRESULT status) {
    switch (policy) {
    case DdiErrorClass::removed_only: return status==D3DDDIERR_DEVICEREMOVED;
    case DdiErrorClass::out_of_memory: return status==D3DDDIERR_DEVICEREMOVED || status==E_OUTOFMEMORY;
    case DdiErrorClass::open_resource:
        return status==D3DDDIERR_DEVICEREMOVED || status==E_OUTOFMEMORY || status==D3DDDIERR_APPLICATIONERROR;
    case DdiErrorClass::unsupported:
        return status==D3DDDIERR_DEVICEREMOVED || status==E_OUTOFMEMORY || status==DXGI_DDI_ERR_UNSUPPORTED;
    case DdiErrorClass::non_exclusive:
        return status==D3DDDIERR_DEVICEREMOVED || status==E_OUTOFMEMORY || status==DXGI_DDI_ERR_NONEXCLUSIVE;
    case DdiErrorClass::still_drawing:
        return status==D3DDDIERR_DEVICEREMOVED || status==DXGI_DDI_ERR_WASSTILLDRAWING;
    case DdiErrorClass::invalid_arg: return status==D3DDDIERR_DEVICEREMOVED || status==E_INVALIDARG;
    case DdiErrorClass::invalid_arg_oom:
        return status==D3DDDIERR_DEVICEREMOVED || status==E_INVALIDARG || status==E_OUTOFMEMORY;
    case DdiErrorClass::fail_or_invalid_arg:
        return status==D3DDDIERR_DEVICEREMOVED || status==E_FAIL || status==E_INVALIDARG;
    case DdiErrorClass::check_invalid_arg: return status==E_INVALIDARG;
    case DdiErrorClass::check_fail_or_invalid_arg: return status==E_FAIL || status==E_INVALIDARG;
    case DdiErrorClass::check_unsupported: return status==E_INVALIDARG || status==DXGI_DDI_ERR_UNSUPPORTED;
    case DdiErrorClass::nothing: return false;
    }
    return false;
}
// True for the classes that may carry device removal. The other classes belong to check-type and tile
// entries, which the runtime calls even after the device is gone.
constexpr bool ddi_class_reports_removal(DdiErrorClass policy) {
    return ddi_status_allowed(policy,D3DDDIERR_DEVICEREMOVED);
}
// The status for a failure this entry cannot describe: the strongest one its page allows. Device
// removal where the page allows it, and the page's own general failure otherwise. S_OK means the page
// allows no status at all, so the entry reports nothing and answers with its empty result.
constexpr HRESULT ddi_class_internal_failure(DdiErrorClass policy) {
    switch (policy) {
    case DdiErrorClass::removed_only:
    case DdiErrorClass::out_of_memory:
    case DdiErrorClass::open_resource:
    case DdiErrorClass::unsupported:
    case DdiErrorClass::non_exclusive:
    case DdiErrorClass::still_drawing:
    case DdiErrorClass::invalid_arg:
    case DdiErrorClass::invalid_arg_oom:
    case DdiErrorClass::fail_or_invalid_arg: return D3DDDIERR_DEVICEREMOVED;
    case DdiErrorClass::check_invalid_arg: return E_INVALIDARG;
    case DdiErrorClass::check_fail_or_invalid_arg: return E_FAIL;
    case DdiErrorClass::check_unsupported: return DXGI_DDI_ERR_UNSUPPORTED;
    case DdiErrorClass::nothing: return S_OK;
    }
    return S_OK;
}
// The status this entry may carry for `raw`, or S_OK when the entry may report nothing at all.
constexpr HRESULT ddi_class_status(DdiErrorClass policy,HRESULT raw) {
    const HRESULT mapped=ddi_device_status(raw);
    if (ddi_status_allowed(policy,mapped)) return mapped;
    return ddi_class_internal_failure(policy);
}
// The status of a CreateResource that this driver does not complete (BD-330, BD-333). The request decides it, not the
// failed step. PFND3D11DDI_CREATERESOURCE (windows-driver-docs-ddi 7515063, remarks) allows E_OUTOFMEMORY and
// D3DDDIERR_DEVICEREMOVED, and DXGI_DDI_ERR_UNSUPPORTED as the remarks of DXGI_DDI_BASE_FUNCTIONS (BltDXGI) define it:
// for a primary only, a create with pPrimaryDesc set and D3D10_DDI_BIND_PRESENT. The runtime answers that status with
// a non-primary chain and a rotating blt. "The Direct3D runtime determines that any other errors are critical": on any
// other resource DXGI_DDI_ERR_UNSUPPORTED removes the device. The lab saw this twice. A YUY2 texture (BD-330) and the
// buffer of an NV12 or YUY2 composition swap chain (BD-333, primary=0) were each reported as 887B0002 and each ended
// as 887A0005. So a request that this driver cannot serve is E_OUTOFMEMORY on every resource that is not a primary:
// that is the only per-call failure the page gives (OpenResource uses D3DDDIERR_APPLICATIONERROR for non-OOM refusals,
// BD-058, via ddi_open_resource_status / unopenable_resource). A lost device stays device removal.
constexpr HRESULT ddi_create_resource_status(HRESULT raw,bool presentPrimary) {
    const HRESULT status=ddi_device_status(raw);
    if (status==D3DDDIERR_DEVICEREMOVED || status==E_OUTOFMEMORY) return status;
    return presentPrimary ? DXGI_DDI_ERR_UNSUPPORTED : E_OUTOFMEMORY;
}
// BD-058: the status of an OpenResource refusal. Preserve D3DDDIERR_DEVICEREMOVED for a lost device
// and E_OUTOFMEMORY only when the kernel/memory path itself returned E_OUTOFMEMORY. Every other open
// refusal maps to D3DDDIERR_APPLICATIONERROR so dwmcore.dll fails the single open instead of
// fail-fasting with 0xC00001AD on E_OUTOFMEMORY.
constexpr HRESULT ddi_open_resource_status(HRESULT raw) {
    const HRESULT status=ddi_device_status(raw);
    if (status==D3DDDIERR_DEVICEREMOVED || status==E_OUTOFMEMORY) return status;
    return D3DDDIERR_APPLICATIONERROR;
}
// BD-593: the status of a VsSetShaderWithIfaces and its five siblings. PFND3D11DDI_SETSHADER_WITH_IFACES
// (windows-driver-docs-ddi, remarks) allows E_OUTOFMEMORY and D3DDDIERR_DEVICEREMOVED: "The driver can pass
// E_OUTOFMEMORY (if the driver runs out of memory) or D3DDDIERR_DEVICEREMOVED (if the device is removed) in a
// call to the pfnSetErrorCb function. The Direct3D runtime determines that any other errors are critical."
// Removal also makes the runtime drop the shader handle without DestroyShader, so it is not a per-call refusal.
// As with CreateResource (BD-330), a request this driver cannot serve is therefore E_OUTOFMEMORY: an engine
// without the entry, or more interface slots than it keeps, is no lost device. A lost device stays removal.
constexpr HRESULT ddi_set_shader_ifaces_status(HRESULT raw) {
    const HRESULT status=ddi_device_status(raw);
    if (status==D3DDDIERR_DEVICEREMOVED || status==E_OUTOFMEMORY) return status;
    return E_OUTOFMEMORY;
}
// BD-283: whether a reported status is a failure, or an ordinary answer that the entry's page names. A Map with
// D3D10_DDI_MAP_FLAG_DONOTWAIT on a resource the GPU still uses, and a GetData of a query that has not finished,
// answer DXGI_DDI_ERR_WASSTILLDRAWING through pfnSetErrorCb: the runtime gives it to the caller, which tries again,
// and the device stays alive. That answer is no error: it writes no "M14 DDI error" line and uses none of their
// budget (the run of 20261101T213734Z had four such lines from a ShellExperienceHost map, all of them this answer).
// Every other report stays a failure, the S_OK of a class that may report nothing too: its entry failed and says
// nothing to the runtime, so the line is the only record of it.
constexpr bool ddi_report_is_failure(DdiErrorClass policy,HRESULT reported) {
    return !(policy==DdiErrorClass::still_drawing && reported==DXGI_DDI_ERR_WASSTILLDRAWING);
}
// The class of the DDI entry this thread is inside. enter_context sets it and restores it, so the one
// report that happens outside an entry's own code can still obey the entry's page: the host bridge
// detects a lost device deep in the submission path and reports it from there. A thread that is in no
// entry keeps the baseline class, which carries device removal.
inline thread_local DdiErrorClass ddi_entry_class=DdiErrorClass::removed_only;
inline bool ddi_entry_at_baseline() noexcept { return ddi_entry_class==DdiErrorClass::removed_only; }
// Saves and restores the entry class across one DDI entry, so a nested call cannot leak its class.
struct DdiEntryClassScope {
    explicit DdiEntryClassScope(DdiErrorClass policy) noexcept
        : previous(ddi_entry_class), changed(previous!=policy) {
        if (changed) ddi_entry_class=policy;
    }
    ~DdiEntryClassScope() { if (changed) ddi_entry_class=previous; }
    DdiEntryClassScope(const DdiEntryClassScope &)=delete;
    DdiEntryClassScope &operator=(const DdiEntryClassScope &)=delete;
    DdiErrorClass previous;
    bool changed;
};
}
