/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// A raw byte address buffer and its view. Both back ends make these, so the few lines live here rather
// than twice.
//
// The shaders address every buffer in bytes, so each one is a raw view: R32_TYPELESS with the raw flag
// and a size that is a multiple of four.
#pragma once
#include <d3d11.h>
#include <cstdint>

namespace bc250::h264dec::gpu {

template <class T> inline void ReleaseCom(T *&p) {
    if (p) { p->Release(); p = nullptr; }
}

inline uint32_t RoundUp4(size_t n) { return uint32_t((n + 3u) & ~size_t(3u)); }

// With `uav`, makes an unordered access view in `view`; otherwise a shader resource view in `srv`.
// `initial` may be null for a buffer the shader fills.
inline HRESULT MakeRawBuffer(ID3D11Device *dev, uint32_t bytes, const void *initial, bool uav,
                             ID3D11Buffer **buffer, ID3D11ShaderResourceView **srv,
                             ID3D11UnorderedAccessView **view) {
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = bytes;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = uav ? D3D11_BIND_UNORDERED_ACCESS : D3D11_BIND_SHADER_RESOURCE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    D3D11_SUBRESOURCE_DATA sd = {};
    sd.pSysMem = initial;
    HRESULT hr = dev->CreateBuffer(&bd, initial ? &sd : nullptr, buffer);
    if (FAILED(hr)) return hr;
    if (uav) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
        ud.Format = DXGI_FORMAT_R32_TYPELESS;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = bytes / 4u;
        ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        return dev->CreateUnorderedAccessView(*buffer, &ud, view);
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC rd = {};
    rd.Format = DXGI_FORMAT_R32_TYPELESS;
    rd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    rd.BufferEx.NumElements = bytes / 4u;
    rd.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    return dev->CreateShaderResourceView(*buffer, &rd, srv);
}

} // namespace bc250::h264dec::gpu
