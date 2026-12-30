/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <windows.h>
#include <d3d12umddi.h>
#include <vulkan/vulkan_core.h>
#include "bc250_vkd3d_engine.h"
#include "engine-ddi/engine-ddi.h"
namespace native12 {
struct Adapter;
struct AdapterCapsOwner;
// Borrowed entry points. Adapter ownership pins both sibling DLLs until every
// device is destroyed and CloseAdapter releases the caps owner. The caller must
// install its own device bootstrap; the query-only GIPA must never create devices.
struct AdapterEngineAccess {
    BC250_VKD3D_ENGINE_FUNCS functions{};
    PFN_vkGetInstanceProcAddr driver_entry{};
    const engine_ddi::AdapterCaps* caps{};
    engine_ddi::LinearAlgebraEngineFuncs linear_algebra_funcs{};
};
HRESULT get_adapter_engine(Adapter& adapter, AdapterEngineAccess* access) noexcept;
HRESULT get_adapter_caps(Adapter& adapter,const D3D12DDIARG_GETCAPS* request) noexcept;
// Whether this adapter advertises the render pass extended feature and fills
// D3D12DDI_TABLE_TYPE_0043_RENDER_PASS: engine_ddi::render_pass_supported of
// this adapter's caps, which is the same answer GetCaps 1006 RenderPassTier
// gives. False, with its HRESULT, when the caps cannot be read.
HRESULT adapter_render_pass_supported(Adapter& adapter,bool* supported) noexcept;
// Whether this adapter advertises Linear Algebra Feature 15 (v5) and fills
// table 29 (0x1d). Fails closed to false when engine ABI < 1.17 or Tier 0.
HRESULT adapter_linear_algebra_supported(Adapter& adapter,bool* supported) noexcept;
void close_adapter_caps(Adapter& adapter) noexcept;
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
using HostTestCapsLoader = HRESULT (*)(Adapter&, AdapterEngineAccess*);
void host_test_set_caps_loader(HostTestCapsLoader loader) noexcept;
#endif
}
