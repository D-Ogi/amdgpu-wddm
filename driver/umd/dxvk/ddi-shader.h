/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include "ddi-entry.h"
#include "ddi/bc250_dxvk_engine.h"
#include <vector>
namespace bc250::umd {
enum class ShaderStage { vertex, geometry, pixel, compute, hull, domain };
struct DdiShader { IUnknown *object; ShaderStage stage; };
HRESULT copy_legacy_signature(const D3D11_1DDIARG_SIGNATURE_ENTRY *entries,UINT count,
    std::vector<BC250_DXVK_SIGNATURE_ENTRY> &out);
HRESULT copy_stream_output(const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT &,
    std::vector<BC250_DXVK_SO_ENTRY> &);
void install_shader_ddi(D3D11_1DDI_DEVICEFUNCS &table);
}
