/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The destination of the export pass in the byte-equality gate, and the oracle of that gate.
//
// The driver gets its NV12 surface from the runtime and makes the two plane views of it. Here the test
// makes both, so that the export pass can be measured with no decoder object and no DDI: the pass sees
// the same kind of views either way. The array slice is a parameter for the same reason - the lab run
// of a real decoder writes the slice the runtime names, and that must be a number and not a code
// change. One slice is all a WARP device accepts (an NV12 texture with ArraySize above one is refused),
// so a run here proves the plane addressing and leaves the slice addressing to hardware.
//
// The oracle is the frame of the CPU reference in the NV12 layout: the luma plane row by row, then one
// plane of Cb and Cr interleaved at half the width and half the height. The conversion is a move of
// bytes and no arithmetic, which is the point - a decoded sample must reach the surface unchanged.
#pragma once
#include "../gpu/export_pass.h"
#include "../gpu/raw_buffer.h" // ReleaseCom
#include "../reference/reconstruct.h"
#include <d3d11_4.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace bc250::h264dec::tests {

// The frame in the NV12 layout, with no padding between the rows: the luma plane and then the
// interleaved chroma plane, each row `frame.width` bytes.
inline void ToNv12(const Frame &frame, std::vector<uint8_t> &out) {
    const unsigned w = frame.width, h = frame.height, cw = w / 2u, ch = h / 2u;
    out.assign(size_t(w) * h + size_t(w) * ch, 0);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) out[size_t(y) * w + x] = frame.y[size_t(y) * w + x];
    uint8_t *chroma = out.data() + size_t(w) * h;
    for (unsigned y = 0; y < ch; ++y)
        for (unsigned x = 0; x < cw; ++x) {
            chroma[size_t(y) * w + 2u * x] = frame.cb[size_t(y) * cw + x];
            chroma[size_t(y) * w + 2u * x + 1u] = frame.cr[size_t(y) * cw + x];
        }
}

class Nv12Target {
public:
    ~Nv12Target() { Release(); }

    void Release() {
        gpu::ReleaseCom(m_staging);
        gpu::ReleaseCom(m_chroma);
        gpu::ReleaseCom(m_luma);
        gpu::ReleaseCom(m_texture);
        m_width = m_height = 0;
    }

    unsigned Width() const { return m_width; }
    unsigned Height() const { return m_height; }

    // One surface of `width` by `height` samples with `slice` as the slice the views address. Both
    // must be even, which a picture in macroblocks always is.
    bool Create(ID3D11Device *device, unsigned width, unsigned height, unsigned slice,
                std::string &error) {
        Release();
        ID3D11Device3 *device3 = nullptr;
        if (FAILED(device->QueryInterface(__uuidof(ID3D11Device3), (void **)&device3))) {
            error = "the plane views of an NV12 surface need ID3D11Device3";
            return false;
        }

        D3D11_TEXTURE2D_DESC td = {};
        td.Width = width;
        td.Height = height;
        td.MipLevels = 1; // NV12 accepts no mip chain
        td.ArraySize = slice + 1u;
        td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        HRESULT hr = device->CreateTexture2D(&td, nullptr, &m_texture);
        if (FAILED(hr)) {
            error = "the NV12 surface of the export could not be created";
            device3->Release();
            return false;
        }
        // The staging copy the comparison reads. It holds the whole array, and the copy names the
        // slice, so that nothing but the exported slice can reach the comparison.
        td.BindFlags = 0;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = device->CreateTexture2D(&td, nullptr, &m_staging);
        if (FAILED(hr)) {
            error = "the staging copy of the NV12 surface could not be created";
            device3->Release();
            return false;
        }

        const bool ok = MakePlane(device3, slice, 0, DXGI_FORMAT_R8_UINT, &m_luma, error) &&
                        MakePlane(device3, slice, 1, DXGI_FORMAT_R8G8_UINT, &m_chroma, error);
        device3->Release();
        if (!ok) return false;
        m_width = width;
        m_height = height;
        m_slice = slice;
        return true;
    }

    gpu::Nv12Planes Planes() const {
        gpu::Nv12Planes p;
        p.luma = m_luma;
        p.chroma = m_chroma;
        return p;
    }

    // The exported slice in the NV12 layout of ToNv12, so that the two can be compared directly.
    bool Read(ID3D11DeviceContext *immediate, std::vector<uint8_t> &out, std::string &error) {
        if (!m_texture) { error = "nothing was exported yet"; return false; }
        immediate->CopySubresourceRegion(m_staging, m_slice, 0, 0, 0, m_texture, m_slice, nullptr);
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (FAILED(immediate->Map(m_staging, m_slice, D3D11_MAP_READ, 0, &m))) {
            error = "the NV12 surface could not be mapped for reading";
            return false;
        }
        const unsigned rows = m_height + m_height / 2u; // the luma plane and the chroma plane below it
        out.assign(size_t(m_width) * rows, 0);
        const uint8_t *src = static_cast<const uint8_t *>(m.pData);
        for (unsigned y = 0; y < rows; ++y)
            memcpy(out.data() + size_t(y) * m_width, src + size_t(y) * m.RowPitch, m_width);
        immediate->Unmap(m_staging, m_slice);
        return true;
    }

    // The first sample that differs, named by plane and position, or an empty string.
    std::string Difference(const std::vector<uint8_t> &expect, const std::vector<uint8_t> &got) const {
        if (expect.size() != got.size()) return "the exported surface has the wrong size";
        char line[192];
        for (size_t i = 0; i < expect.size(); ++i) {
            if (expect[i] == got[i]) continue;
            const size_t luma = size_t(m_width) * m_height;
            if (i < luma)
                snprintf(line, sizeof(line), "exported luma (%u,%u): the reference has %u, the surface %u",
                         unsigned(i % m_width), unsigned(i / m_width), expect[i], got[i]);
            else {
                const size_t c = i - luma;
                const unsigned x = unsigned(c % m_width), y = unsigned(c / m_width);
                snprintf(line, sizeof(line),
                         "exported chroma (%u,%u) %s: the reference has %u, the surface %u", x / 2u, y,
                         (x & 1u) ? "Cr" : "Cb", expect[i], got[i]);
            }
            return line;
        }
        return std::string();
    }

private:
    // One plane of one slice. The format is the UINT view of the plane's samples, so that the shader
    // writes the byte and nothing converts it.
    bool MakePlane(ID3D11Device3 *device3, unsigned slice, unsigned plane, DXGI_FORMAT format,
                   ID3D11UnorderedAccessView **out, std::string &error) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC1 ud = {};
        ud.Format = format;
        ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
        ud.Texture2DArray.FirstArraySlice = slice;
        ud.Texture2DArray.ArraySize = 1;
        ud.Texture2DArray.PlaneSlice = plane;
        ID3D11UnorderedAccessView1 *view = nullptr;
        if (FAILED(device3->CreateUnorderedAccessView1(m_texture, &ud, &view))) {
            error = plane ? "the chroma plane view could not be created"
                          : "the luma plane view could not be created";
            return false;
        }
        *out = view; // ID3D11UnorderedAccessView1 is one
        return true;
    }

    ID3D11Texture2D *m_texture = nullptr;
    ID3D11Texture2D *m_staging = nullptr;
    ID3D11UnorderedAccessView *m_luma = nullptr;
    ID3D11UnorderedAccessView *m_chroma = nullptr;
    unsigned m_width = 0, m_height = 0, m_slice = 0;
};

} // namespace bc250::h264dec::tests
