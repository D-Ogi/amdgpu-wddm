/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include "ddi-resource.h"
namespace bc250::umd {
HRESULT convert_map(D3D10_DDI_MAP type,UINT flags,D3D11_MAP &mappedType,UINT &mappedFlags);
// Pure helper shared with tests: translates a DDI Map call onto an ID3D11DeviceContext
// honoring NULL output (D3D11.3 DEFAULT + UNDEFINED map semantics) and planar subresource indexing.
HRESULT dispatch_resource_map(ID3D11DeviceContext &context,DdiResource &resource,UINT subresource,
    D3D10_DDI_MAP type,UINT flags,D3D10DDI_MAPPED_SUBRESOURCE *output);
void dispatch_resource_unmap(ID3D11DeviceContext &context,DdiResource &resource,UINT subresource);
void install_map_ddi(D3D11_1DDI_DEVICEFUNCS &table);
}
