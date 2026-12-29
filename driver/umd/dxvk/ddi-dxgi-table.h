/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "ddi-present.h"
#include "ddi-blt.h"
#include "ddi-dxgi-resources.h"
#include "ddi-status-note.h"
#include "../../contract/amdgpu_wddm_surface_format.h"
#include "../../contract/bc250_scanout_caps.h"
namespace bc250::umd {
inline constexpr bool dxgi_table_layout_supported(UINT interfaceVersion,UINT buildVersion) {
    return IS_DXGI1_2_BASE_FUNCTIONS(interfaceVersion,buildVersion) &&
           IS_DXGI_MULTIPLANE_OVERLAY_FUNCTIONS(interfaceVersion,buildVersion);
}

// BD-198: a query that has no capability to report answers "none" in its output and returns S_OK. d3d11.dll
// removes the device for any other status of these entries (NDXGI::CDevice::GetGammaCaps and
// GetInternalMultiplaneOverlayCaps call DriverInternalError, d3d11.dll 10.0.26100), so DXGI_ERROR_UNSUPPORTED here
// was a device removal, not a refusal.
inline HRESULT APIENTRY unsupported_gamma(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *args) {
    if (!args || !args->hDevice || !args->pGammaCapabilities)
        return ddi_status_note("GetGammaCaps",E_INVALIDARG,DdiInputs("args=%u hDevice=%u capabilities=%u",unsigned(args!=nullptr),
            unsigned(args && args->hDevice),unsigned(args && args->pGammaCapabilities)));
    *args->pGammaCapabilities=DXGI_GAMMA_CONTROL_CAPABILITIES{};
    return S_OK;
}
inline bool overlay_caps_admitted(DXGI_DDI_HDEVICE hDevice,D3DDDI_VIDEO_PRESENT_SOURCE_ID vidpnSource,
                                  bc250_scanout_caps &caps) {
    caps={};
    // KMD currently restricts MPO caps and Check3 to source 0 (BC250_SCANOUT_VIDPN_SOURCE).
    if (!hDevice || vidpnSource!=BC250_SCANOUT_VIDPN_SOURCE) return false;
    auto *storage=reinterpret_cast<DdiDeviceHandle *>(hDevice);
    if (!storage || !storage->owner) return false;
    const ScanoutSource &source=storage->owner->scanout();
    caps=query_scanout_caps(source.adapter,source.query);
    return caps.magic==BC250_SCANOUT_CAPS_MAGIC && caps.version==BC250_SCANOUT_CAPS_VERSION &&
           (caps.flags&BC250_SCANOUT_CAPS_DIRECT_FLIP)!=0u &&
           (caps.flags&BC250_SCANOUT_CAPS_MPO)!=0u &&
           bc250_scanout_mpo_planes(caps.flags)!=0u;
}
inline HRESULT APIENTRY get_multiplane_overlay_caps(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS *args) {
    if (!args) return ddi_status_note("GetMultiplaneOverlayCaps",E_INVALIDARG,DdiInputs("args=0"));
    bc250_scanout_caps caps{};
    if (overlay_caps_admitted(args->hDevice,args->VidPnSourceId,caps)) {
        args->MultiplaneOverlayCaps.MaxPlanes=bc250_scanout_mpo_planes(caps.flags);
        args->MultiplaneOverlayCaps.NumCapabilityGroups=1;
        return S_OK;
    }
    args->MultiplaneOverlayCaps.MaxPlanes=1; args->MultiplaneOverlayCaps.NumCapabilityGroups=0;
    return S_OK;
}
inline HRESULT APIENTRY get_multiplane_overlay_group_caps(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS *args) {
    if (!args) return ddi_status_note("GetMultiplaneOverlayGroupCaps",E_INVALIDARG,DdiInputs("args=0"));
    bc250_scanout_caps caps{};
    if (overlay_caps_admitted(args->hDevice,args->VidPnSourceId,caps)) {
        if (args->GroupIndex!=0) {
            args->MultiplaneOverlayGroupCaps=DXGI_DDI_MULTIPLANE_OVERLAY_GROUP_CAPS{};
            return E_INVALIDARG;
        }
        auto &group=args->MultiplaneOverlayGroupCaps;
        group.NumPlanes=bc250_scanout_mpo_planes(caps.flags);
        group.MaxStretchFactor=float(BC250_MPO_MAX_STRETCH_MILLI)/1000.0f;
        group.MaxShrinkFactor=float(BC250_MPO_MAX_SHRINK_MILLI)/1000.0f;
        group.OverlayCaps=DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_RGB|
                          DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_BILINEAR_FILTER|
                          DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_HIGH_FILTER;
        group.StereoCaps=0;
        return S_OK;
    }
    args->MultiplaneOverlayGroupCaps=DXGI_DDI_MULTIPLANE_OVERLAY_GROUP_CAPS{};
    return S_OK;
}
inline HRESULT APIENTRY check_multiplane_overlay_color_space_support(
    DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT *args) {
    if (!args) return ddi_status_note("CheckMultiplaneOverlayColorSpaceSupport",E_INVALIDARG,DdiInputs("args=0"));
    args->Supported=FALSE;
    bc250_scanout_caps caps{};
    if (overlay_caps_admitted(args->hDevice,args->VidPnSourceId,caps) &&
        args->ColorSpace==D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 &&
        bc250_scanout_mpo_format(&caps,amdgpu_wddm_surface_format_by_dxgi(UINT(args->Format)))) {
        args->Supported=TRUE;
    }
    return S_OK;
}
inline HRESULT APIENTRY unsupported_overlay_caps(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS *args) {
    if (!args) return ddi_status_note("GetMultiplaneOverlayCaps",E_INVALIDARG,DdiInputs("args=0"));
    args->MultiplaneOverlayCaps.MaxPlanes=1; args->MultiplaneOverlayCaps.NumCapabilityGroups=0;
    return S_OK;
}
inline HRESULT APIENTRY unsupported_overlay_check(DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYSUPPORT *args) {
    if (!args) return ddi_status_note("CheckMultiplaneOverlaySupport",E_INVALIDARG,DdiInputs("args=0"));
    args->Supported=FALSE; return S_OK;
}
inline DXGI1_2_DDI_BASE_FUNCTIONS make_dxgi_device_table() {
    DXGI1_2_DDI_BASE_FUNCTIONS table{};
    install_present_ddi(table);
    install_blt_ddi(table);
    install_dxgi_resource_ddi(table);
    table.pfnGetGammaCaps=unsupported_gamma;
    table.pfnGetMultiplaneOverlayCaps=unsupported_overlay_caps;
    table.pfnGetMultiplaneOverlayFilterRange=nullptr; // Reserved by the DXGI DDI.
    table.pfnCheckMultiplaneOverlaySupport=unsupported_overlay_check;
    table.pfnPresentMultiplaneOverlay=present_multiplane_overlay;
    return table;
}
}
