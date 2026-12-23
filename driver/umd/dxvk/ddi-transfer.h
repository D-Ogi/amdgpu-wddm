/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include "ddi-resource.h"
namespace bc250::umd {
HRESULT convert_copy_box(const D3D10_DDI_BOX *input,D3D11_BOX &output,bool &empty);
HRESULT convert_copy_flags(UINT input,UINT &output);
bool cross_adapter_region_covers_full_2d(const RuntimeSurface &dst,UINT x,UINT y,UINT z,UINT srcSub,
    const D3D11_BOX *box,ID3D11Resource *src,const RuntimeSurface *srcSurface);
void install_transfer_ddi(D3D11_1DDI_DEVICEFUNCS &table);
}
