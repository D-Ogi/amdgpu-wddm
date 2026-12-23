/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include "ddi-entry.h"
namespace bc250::umd {
bool defined_dxgi_format(DXGI_FORMAT);
// S_FALSE means a valid, completed fallback caps answer; other errors remain errors.
HRESULT classify_format_result(DXGI_FORMAT,HRESULT,UINT &fallback);
bool format_allows_not_supported(DXGI_FORMAT);
HRESULT classify_format_support2_result(HRESULT,UINT flags);
bool depth_stencil_component_view(DXGI_FORMAT);
UINT constrain_format_support(DXGI_FORMAT,UINT support);
UINT convert_format_support(UINT support,UINT support2);
UINT convert_format_support_wddm2_0(UINT support,UINT support2);
// BD-223: D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY when bc250_scanout_mpo_format admits the format.
UINT overlay_format_support(const bc250_scanout_caps &caps,DXGI_FORMAT format);
void install_format_ddi(D3D11_1DDI_DEVICEFUNCS &table);
void install_format_wddm2_0_ddi(D3DWDDM2_0DDI_DEVICEFUNCS &table);
}
