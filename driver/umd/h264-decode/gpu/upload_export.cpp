/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "upload_export.h"
#include "raw_buffer.h"
#include "shaders/gen/cs_upload_export.h"
#include <d3d11.h>
#include <immintrin.h>
#include <cstring>

namespace bc250::h264dec::gpu {
namespace {

struct UploadExportConstants {
    uint32_t width;
    uint32_t height;
    uint32_t cbOffset;
    uint32_t crOffset;
};
static_assert(sizeof(UploadExportConstants) == 16, "UploadExportConstants must be 16 bytes");

void CopyPlaneAvx2(uint8_t *dst, const uint8_t *src, int srcStride, uint32_t width, uint32_t height) {
    for (uint32_t row = 0; row < height; ++row) {
        const uint8_t *s = src + ptrdiff_t(row) * srcStride;
        uint8_t *d = dst + size_t(row) * width;
        uint32_t x = 0;
        for (; x + 128u <= width; x += 128u) {
            const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(s + x));
            const __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(s + x + 32u));
            const __m256i v2 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(s + x + 64u));
            const __m256i v3 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(s + x + 96u));
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(d + x), v0);
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(d + x + 32u), v1);
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(d + x + 64u), v2);
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(d + x + 96u), v3);
        }
        for (; x + 32u <= width; x += 32u) {
            const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(s + x));
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(d + x), v);
        }
        for (; x + 16u <= width; x += 16u) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(s + x));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(d + x), v);
        }
        if (x < width) {
            std::memcpy(d + x, s + x, width - x);
        }
    }
}

} // namespace

struct UploadExport::Impl {
    ID3D11Device *device = nullptr;
    ID3D11ComputeShader *shader = nullptr;
    ID3D11Buffer *constants = nullptr;
    ID3D11Buffer *uploadBuf = nullptr;
    ID3D11ShaderResourceView *uploadSrv = nullptr;

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t cbOffset = 0;
    uint32_t crOffset = 0;
    uint32_t totalBytes = 0;

    void Reset() {
        ReleaseCom(uploadSrv);
        ReleaseCom(uploadBuf);
        ReleaseCom(constants);
        ReleaseCom(shader);
        ReleaseCom(device);
        width = height = cbOffset = crOffset = totalBytes = 0;
    }

    ~Impl() { Reset(); }
};

UploadExport::UploadExport() : m_impl(new Impl) {}
UploadExport::~UploadExport() = default;

uint32_t UploadExport::BufferBytes() const { return m_impl->totalBytes; }

bool UploadExport::Initialize(ID3D11Device *device, uint32_t width, uint32_t height, std::string &error) {
    Impl &d = *m_impl;
    d.Reset();
    if (!device) {
        error = "the upload export needs a device";
        return false;
    }
    if (width < 2u || height < 2u || (width & 1u) != 0u || (height & 1u) != 0u) {
        error = "the upload export needs even dimensions >= 2";
        return false;
    }
    const uint64_t lumaBytes64 = uint64_t(width) * uint64_t(height);
    const uint64_t cw = width >> 1u;
    const uint64_t ch = height >> 1u;
    const uint64_t chromaBytes64 = cw * ch;
    const uint64_t cbOff64 = (lumaBytes64 + 3ull) & ~3ull;
    const uint64_t cPlaneAligned64 = (chromaBytes64 + 3ull) & ~3ull;
    const uint64_t crOff64 = cbOff64 + cPlaneAligned64;
    const uint64_t total64 = crOff64 + cPlaneAligned64;
    if (total64 == 0 || total64 > 0x7FFFFFFFull) {
        error = "the upload export buffer size is out of range";
        return false;
    }

    d.device = device;
    d.device->AddRef();

    HRESULT hr = d.device->CreateComputeShader(g_CSUploadExport, sizeof(g_CSUploadExport), nullptr, &d.shader);
    if (FAILED(hr)) {
        d.Reset();
        error = "CreateComputeShader of CSUploadExport failed";
        return false;
    }

    UploadExportConstants initConst{};
    initConst.width = width;
    initConst.height = height;
    initConst.cbOffset = static_cast<uint32_t>(cbOff64);
    initConst.crOffset = static_cast<uint32_t>(crOff64);

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(UploadExportConstants);
    cbd.Usage = D3D11_USAGE_IMMUTABLE;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA csd{};
    csd.pSysMem = &initConst;
    hr = d.device->CreateBuffer(&cbd, &csd, &d.constants);
    if (FAILED(hr)) {
        d.Reset();
        error = "the constant buffer of UploadExport could not be created";
        return false;
    }

    const uint32_t totalBytes = static_cast<uint32_t>(total64);
    D3D11_BUFFER_DESC ubd{};
    ubd.ByteWidth = totalBytes;
    ubd.Usage = D3D11_USAGE_DYNAMIC;
    ubd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ubd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ubd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    hr = d.device->CreateBuffer(&ubd, nullptr, &d.uploadBuf);
    if (FAILED(hr)) {
        d.Reset();
        error = "the dynamic upload buffer of UploadExport could not be created";
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = DXGI_FORMAT_R32_TYPELESS;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    srvd.BufferEx.FirstElement = 0;
    srvd.BufferEx.NumElements = totalBytes / 4u;
    srvd.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    hr = d.device->CreateShaderResourceView(d.uploadBuf, &srvd, &d.uploadSrv);
    if (FAILED(hr)) {
        d.Reset();
        error = "the raw SRV of UploadExport could not be created";
        return false;
    }

    d.width = width;
    d.height = height;
    d.cbOffset = initConst.cbOffset;
    d.crOffset = initConst.crOffset;
    d.totalBytes = totalBytes;
    return true;
}

bool UploadExport::Upload(ID3D11DeviceContext *uploadContext, const cpu::CpuPicture &src, std::string &error) {
    Impl &d = *m_impl;
    if (!src.Valid() || uint32_t(src.WidthY()) != d.width || uint32_t(src.HeightY()) != d.height) {
        error = "the CPU picture size does not match UploadExport";
        return false;
    }
    return UploadRaw(uploadContext, src.Y(), src.StrideY(), src.Cb(), src.Cr(), src.StrideC(), error);
}

bool UploadExport::UploadRaw(ID3D11DeviceContext *uploadContext,
                             const uint8_t *y, int strideY,
                             const uint8_t *cb, const uint8_t *cr, int strideC,
                             std::string &error) {
    Impl &d = *m_impl;
    if (!d.uploadBuf) {
        error = "UploadExport is not initialized";
        return false;
    }
    if (!uploadContext || !y || !cb || !cr) {
        error = "UploadExport needs a context and source planes";
        return false;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(uploadContext->Map(d.uploadBuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        error = "Map(WRITE_DISCARD) of the upload buffer failed";
        return false;
    }

    uint8_t *base = static_cast<uint8_t *>(mapped.pData);
    const uint32_t cw = d.width >> 1u;
    const uint32_t ch = d.height >> 1u;
    CopyPlaneAvx2(base, y, strideY, d.width, d.height);
    CopyPlaneAvx2(base + d.cbOffset, cb, strideC, cw, ch);
    CopyPlaneAvx2(base + d.crOffset, cr, strideC, cw, ch);

    uploadContext->Unmap(d.uploadBuf, 0);
    return true;
}

bool UploadExport::Dispatch(ID3D11DeviceContext *recordContext, const Nv12Planes &planes, std::string &error) {
    Impl &d = *m_impl;
    if (!d.shader || !d.uploadSrv) {
        error = "UploadExport is not initialized";
        return false;
    }
    if (!recordContext || !planes.luma || !planes.chroma) {
        error = "UploadExport needs a context and NV12 output views";
        return false;
    }

    ID3D11ShaderResourceView *srvs[1] = {d.uploadSrv};
    ID3D11UnorderedAccessView *uavs[2] = {planes.luma, planes.chroma};
    recordContext->CSSetShader(d.shader, nullptr, 0);
    recordContext->CSSetConstantBuffers(0, 1, &d.constants);
    recordContext->CSSetShaderResources(0, 1, srvs);
    recordContext->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);

    const uint32_t groupsX = (((d.width + 3u) / 4u) + 7u) / 8u;
    const uint32_t groupsY = (d.height + 7u) / 8u;
    recordContext->Dispatch(groupsX, groupsY, 1u);

    ID3D11ShaderResourceView *nullSrv[1] = {nullptr};
    ID3D11UnorderedAccessView *nullUav[2] = {nullptr, nullptr};
    recordContext->CSSetShaderResources(0, 1, nullSrv);
    recordContext->CSSetUnorderedAccessViews(0, 2, nullUav, nullptr);
    return true;
}

bool UploadExport::Record(ID3D11DeviceContext *context, const cpu::CpuPicture &src, const Nv12Planes &planes,
                          std::string &error) {
    return Upload(context, src, error) && Dispatch(context, planes, error);
}

bool UploadExport::RecordRaw(ID3D11DeviceContext *context,
                             const uint8_t *y, int strideY,
                             const uint8_t *cb, const uint8_t *cr, int strideC,
                             const Nv12Planes &planes, std::string &error) {
    return UploadRaw(context, y, strideY, cb, cr, strideC, error) && Dispatch(context, planes, error);
}

} // namespace bc250::h264dec::gpu
