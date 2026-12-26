/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "ddi-resource.h"
namespace bc250::umd {
inline HRESULT resource_buffer(D3D10DDI_HRESOURCE handle,ID3D11Buffer *&out) noexcept {
    auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
    if (!s) { out=nullptr; return S_OK; }
    if (!s->object || (s->dimension!=D3D10DDIRESOURCE_BUFFER && s->dimension!=D3D11DDIRESOURCE_BUFFEREX)) return E_INVALIDARG;
    out=static_cast<ID3D11Buffer *>(s->object); return S_OK;
}
// Populates ByteWidth, Usage, BindFlags, CPUAccessFlags, and MiscFlags from DdiResource when cached
// (sufficient for buffer-binding validation; StructureByteStride stays 0 on the cached path).
inline D3D11_BUFFER_DESC cached_buffer_desc(D3D10DDI_HRESOURCE handle,ID3D11Buffer *buffer) {
    auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
    D3D11_BUFFER_DESC desc{};
    if (s && s->has_buffer_flags) {
        desc.ByteWidth=s->width; desc.Usage=s->usage; desc.BindFlags=s->bind_flags;
        desc.CPUAccessFlags=s->cpu_access; desc.MiscFlags=s->misc_flags;
    } else {
        buffer->GetDesc(&desc);
    }
    return desc;
}
bool valid_stream_output_buffer(const D3D11_BUFFER_DESC &desc,UINT offset);
void install_buffer_binding_ddi(D3D11_1DDI_DEVICEFUNCS &table);
}
