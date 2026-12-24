// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-device-create.h"
#include "ddi-table.h"
#include "ddi-negotiation.h"
#include "ddi-dxgi-table.h"
#include "ddi-wddm2.h"
#include "ddi-wddm22.h"
#include "ddi-wddm26.h"
#include "ddi-experiment.h"
#include "ddi-lifecycle.h"
#include "ddi-status-note.h"
#include "ddi-video.h"
#include <cstring>
namespace bc250::umd {
HRESULT create_render_device(const D3D10DDIARG_CREATEDEVICE &args,UINT64 luid,
    PFN_vkGetInstanceProcAddr get,const BC250_DXVK_ENGINE_FUNCS &funcs,D3D_FEATURE_LEVEL level,
    const BC250_DXVK_SHELL_SERVICES &services,DdiDeviceHandle &failedCleanup,const AdapterCaps &advertised,
    UINT32 policy_flags,const ScanoutSource *scanout,const char *configOverrides) noexcept {
    if (failedCleanup.owner) return E_UNEXPECTED;
    // The interface and build must be one row of kDdiInterfaces exactly (ddi-negotiation.h). BD-099: an older build
    // of the WDDM 2.2 interface has a shorter present callback and no DXGI 1.6.1 table, so it is not that table's
    // contract. The unions alias: p11_1DeviceFuncs/pWDDM2_0DeviceFuncs/pWDDM2_2DeviceFuncs/pWDDM2_6DeviceFuncs, and
    // pDXGIDDIBaseFunctions3/5/6_1.
    // BD-283: each argument refusal writes a line; the failures after initialization have their own below.
    DdiLevel ddi=DdiLevel::d3d11_1;
    if (!level_of(args.Interface,args.Version,ddi) || !args.hDrvDevice.pDrvPrivate ||
        !args.p11_1DeviceFuncs || !args.DXGIBaseDDI.pDXGIDDIBaseFunctions3)
        return ddi_status_note("CreateDevice",E_INVALIDARG,DdiInputs("interface=%08X version=%08X storage=%u funcs=%u dxgi=%u",
            unsigned(args.Interface),unsigned(args.Version),unsigned(args.hDrvDevice.pDrvPrivate!=nullptr),
            unsigned(args.p11_1DeviceFuncs!=nullptr),unsigned(args.DXGIBaseDDI.pDXGIDDIBaseFunctions3!=nullptr)));
    if (ddi>=DdiLevel::wddm2_0 && advertised.maximum<D3D_FEATURE_LEVEL_12_0)
        return ddi_status_note("CreateDevice",E_INVALIDARG,DdiInputs("interface=%08X advertised-maximum=%04X",
            unsigned(args.Interface),unsigned(advertised.maximum)));
    auto *storage=static_cast<DdiDeviceHandle *>(args.hDrvDevice.pDrvPrivate);
    // Runtime private memory need not be initialized. No owner is published
    // until initialization succeeds; failure must leave no dangling handle.
    storage->owner=nullptr;
    D3D_FEATURE_LEVEL requested{};
    HRESULT negotiated=requested_feature_level(args.Flags,requested,args.Interface);
    if (FAILED(negotiated) || requested!=level || !valid_adapter_caps(advertised) || level>advertised.maximum)
        return ddi_status_note("CreateDevice",E_INVALIDARG,DdiInputs("negotiated=%08X requested=%04X level=%04X "
            "caps-valid=%u advertised-maximum=%04X flags=%08X",unsigned(negotiated),unsigned(requested),unsigned(level),
            unsigned(valid_adapter_caps(advertised)),unsigned(advertised.maximum),unsigned(args.Flags)));
    const ULONGLONG now=GetTickCount64();
    const bool keptBound=kept_device_limit_reached();
    if (keptBound || short_lost_device_limit_reached(now)) {
        // BD-253 and BD-258: the second and third bounds (ddi-lifecycle.h). One line for each refusal, in both
        // flavours, bounded. It names the bound, how long the refusal lasts (the kept-device bound lasts for the life
        // of the process) and the last loss that a device of this process latched, which started the count.
        const DeviceLossRecord loss=last_device_loss();
        static std::atomic_uint notes{16};
        device_life_note(notes,"BC250 BD-253: CreateDevice refused: bound=%s refused-for-ms=%llu kept-devices=%u "
            "limit=%u short-lost-devices=%u limit=%u hr=%08X runtime=%p; last loss: reason=%s site=%s op=%u "
            "hr=%08X age-ms=%llu losses=%u\n",keptBound ? "kept-devices" : "short-lost-devices",
            keptBound ? ~0ull : (unsigned long long)short_lost_refusal_left_ms(now),retained_device_count(),
            kKeptDeviceLimit,short_lost_device_count(),kShortLostDeviceLimit,unsigned(kKeptDeviceStatus),
            reinterpret_cast<void *>(args.hRTDevice.handle),loss.losses ? loss.reason : "none",
            loss.losses ? loss.site : "-",loss.op,unsigned(loss.hr),
            loss.losses && now>=loss.at_ms ? (unsigned long long)(now-loss.at_ms) : 0ull,loss.losses);
        return kKeptDeviceStatus;
    }
    DeviceOwner *owner=new(std::nothrow) DeviceOwner;
    if (!owner) return E_OUTOFMEMORY;
    if (scanout) owner->set_scanout(*scanout);
    // BD-253: the hosted ICD's identity of this device is the owner's own address (RuntimeDevice::host_identity);
    // the switch "host-identity-off" gives the runtime's handle as before, for a lab comparison.
    owner->runtime().legacy_host_identity=d3d11_experiment_off("host-identity");
    HRESULT hr=E_FAIL,cleanup=S_OK;
    // The step that failed. close() sets the owner's own step back to "none", so it is kept here.
    const char *failedStep="none";
    {
        RuntimeDomain::Scope scope(owner->runtime().domain);
        try {
            hr=owner->initialize(args,luid,get,funcs,level,services,policy_flags,configOverrides);
            failedStep=owner->step();
            if (SUCCEEDED(hr)) {
                failedStep="caps-interface";
                IBc250DxvkDevice3 *capsEngine=nullptr;
                hr=owner->engine()->QueryInterface(__uuidof(IBc250DxvkDevice3),reinterpret_cast<void **>(&capsEngine));
                if (SUCCEEDED(hr)) {
                    if (!capsEngine) hr=E_NOINTERFACE;
                    else {
                        struct ReleaseCaps { IBc250DxvkDevice3 *p; ~ReleaseCaps(){p->Release();} } release{capsEngine};
                        failedStep="caps-verify";
                        hr=verify_adapter_caps(advertised,[&](D3D_FEATURE_LEVEL maximum,D3D11_FEATURE feature,void *data,UINT size) {
                            return capsEngine->CheckFeatureSupportAtLevel(maximum,feature,data,size);
                        });
                    }
                }
            }
        }
        catch (const std::bad_alloc &) { hr=E_OUTOFMEMORY; }
        catch (...) { hr=E_FAIL; }
        if (FAILED(hr)) {
            if (!std::strcmp(failedStep,"none")) failedStep=owner->step();
            try { cleanup=owner->close(); }
            catch (...) { cleanup=E_FAIL; }
        }
    }
    if (FAILED(hr)) {
        // BD-253: one line for each failed creation, in both flavours: an ordinary error report. It names the step,
        // whether the runtime gave this device the handle of a device that the process keeps (a failed cleanup),
        // and how many devices the process keeps.
        const bool kept=FAILED(cleanup) || owner->has_live_objects();
        auto &runtime=owner->runtime();
        static std::atomic_uint notes{16};
        device_life_note(notes,"BC250 BD-253: CreateDevice failed: step=%s hr=%08X cleanup=%08X kept=%u runtime=%p "
            "identity=%p handle-of-kept-device=%u kept-devices=%u\n",failedStep,unsigned(hr),unsigned(cleanup),
            unsigned(kept),runtime.hDevice,runtime.host_identity(),unsigned(retained_runtime_handle(runtime.hDevice)),
            retained_device_count());
        if (kept) { note_retained_runtime_handle(runtime.hDevice); failedCleanup.owner=owner; }
        else delete owner;
        // HRESULT return is the CreateDevice error channel, not SetErrorCb.
        return ddi_device_status(hr);
    }
    // These tables are a matched pair for the negotiated interface, published only after initialization.
    static_assert(dxgi_table_layout_supported(D3D11_1_DDI_INTERFACE_VERSION,0));
    static_assert(dxgi1_4_table_layout_supported(D3DWDDM2_0_DDI_INTERFACE_VERSION,D3DWDDM2_0_DDI_BUILD_VERSION));
    // The build the adapter advertises is the first that asks for the DXGI 1.6.1 table and gives the whole
    // present callback. The two go together in the runtime, so one check covers both.
    static_assert(dxgi1_6_1_table_layout_supported(D3DWDDM2_2_DDI_INTERFACE_VERSION,D3DWDDM2_2_DDI_BUILD_VERSION));
    static_assert(!dxgi1_6_1_table_layout_supported(D3DWDDM2_2_DDI_INTERFACE_VERSION,D3DWDDM2_2_DDI_BUILD_VERSION-1));
    // BD-371: every interface after WDDM 2.2 takes the DXGI 1.6.1 table at every build, and D3D10DDIARG_CREATEDEVICE
    // names no device table after the WDDM 2.6 one, so the WDDM 2.9 interface gets that layout.
    static_assert(dxgi1_6_1_table_layout_supported(D3DWDDM2_9_DDI_INTERFACE_VERSION,D3DWDDM2_9_DDI_BUILD_VERSION));
    static_assert(D3DWDDM2_9_DDI_INTERFACE_VERSION>D3DWDDM2_6_DDI_INTERFACE_VERSION);
    switch (ddi) {
    case DdiLevel::wddm2_9:
        *args.DXGIBaseDDI.pDXGIDDIBaseFunctions6_1=make_dxgi1_6_1_device_table();
        *args.pWDDM2_6DeviceFuncs=make_wddm2_6_device_table();
        break;
    case DdiLevel::wddm2_2:
        *args.DXGIBaseDDI.pDXGIDDIBaseFunctions6_1=make_dxgi1_6_1_device_table();
        *args.pWDDM2_2DeviceFuncs=make_wddm2_2_device_table();
        break;
    case DdiLevel::wddm2_0:
        *args.DXGIBaseDDI.pDXGIDDIBaseFunctions5=make_dxgi1_4_device_table();
        *args.pWDDM2_0DeviceFuncs=make_wddm2_0_device_table();
        break;
    case DdiLevel::d3d11_1:
        *args.DXGIBaseDDI.pDXGIDDIBaseFunctions3=make_dxgi_device_table();
        *args.p11_1DeviceFuncs=make_render_device_table();
        break;
    }
    // BD-223: the video DDIs. The runtime asks for the video table through this entry when an application asks the
    // device for ID3D11VideoDevice; without it that query fails, and a browser has no video processor and no overlay.
    if (args.ppfnRetrieveSubObject) *args.ppfnRetrieveSubObject=retrieve_subobject;
    owner->set_created_ms(GetTickCount64());
    storage->owner=owner;
    {
        // BD-253: one line for each new device, in both flavours (an ordinary error-report line: fixed text and
        // numbers, no environment variable, at most 16 for each process), with the same fields as the failure.
        // With the DestroyDevice and loss lines, it gives the rate of a create-lose cycle in a tester's log.
        auto &runtime=owner->runtime();
        static std::atomic_uint notes{16};
        device_life_note(notes,"BC250 BD-253: CreateDevice runtime=%p identity=%p handle-of-kept-device=%u "
            "kept-devices=%u short-lost-devices=%u\n",runtime.hDevice,runtime.host_identity(),
            unsigned(retained_runtime_handle(runtime.hDevice)),retained_device_count(),short_lost_device_count());
    }
    return S_OK;
}
}
