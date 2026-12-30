/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "material_bank.h"
#include "bench_common.h"
#include "foliage_r3_mesh.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace nagi {

namespace {

static constexpr uint64_t kFnvOffset = 14695981039346656037ull;
static constexpr uint64_t kFnvPrime  = 1099511628211ull;

inline uint64_t FnvMixBytes(uint64_t h, const void* data, size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        h ^= (uint64_t)p[i];
        h *= kFnvPrime;
    }
    return h;
}

inline uint64_t FnvMixU32(uint64_t h, uint32_t v) {
    return FnvMixBytes(h, &v, sizeof(v));
}

inline uint64_t FnvMixU64(uint64_t h, uint64_t v) {
    return FnvMixBytes(h, &v, sizeof(v));
}

inline uint64_t ComputeImageHash(const TextureImage& img) {
    uint64_t h = kFnvOffset;
    h = FnvMixU32(h, img.width);
    h = FnvMixU32(h, img.height);
    h = FnvMixU32(h, img.mipLevels);
    h = FnvMixU32(h, img.arraySize);
    h = FnvMixU32(h, img.dxgiFormat);
    h = FnvMixU32(h, img.isCubemap ? 1u : 0u);
    if (!img.data.empty()) {
        h = FnvMixBytes(h, img.data.data(), img.data.size());
    }
    return h;
}

inline uint16_t FloatToHalf(float f) {
    if (!std::isfinite(f)) return 0u;
    if (f > 65504.0f) f = 65504.0f;
    if (f < -65504.0f) f = -65504.0f;
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    const uint16_t sign = (uint16_t)((bits >> 16) & 0x8000u);
    int exp = (int)((bits >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return sign;
        mant |= 0x00800000u;
        const int shift = 14 - exp;
        uint32_t halfMant = mant >> shift;
        if ((mant >> (shift - 1)) & 1u) halfMant += 1u;
        return (uint16_t)(sign | halfMant);
    }
    if (exp >= 31) return (uint16_t)(sign | 0x7BFFu);
    uint32_t halfMant = (mant + 0x00001000u) >> 13;
    if (halfMant == 0x400u) {
        halfMant = 0;
        ++exp;
        if (exp >= 31) return (uint16_t)(sign | 0x7BFFu);
    }
    return (uint16_t)(sign | ((uint16_t)exp << 10) | (uint16_t)halfMant);
}

inline float HalfToFloat(uint16_t h) {
    const uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    const uint32_t exp  = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            uint32_t m = mant;
            int e = -14;
            while ((m & 0x0400u) == 0) { m <<= 1; --e; }
            m &= 0x03FFu;
            bits = sign | ((uint32_t)(e + 127) << 23) | (m << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

inline float SrgbByteToLinear(uint8_t v) {
    static const std::array<float, 256> kLut = []() {
        std::array<float, 256> t{};
        for (size_t i = 0; i < 256; ++i) {
            const float s = (float)i / 255.0f;
            t[i] = (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    return kLut[v];
}

inline uint8_t LinearToSrgbByte(float x) {
    const float c = std::clamp(x, 0.0f, 1.0f);
    const float s = (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
    return (uint8_t)std::clamp((int)std::lround(s * 255.0f), 0, 255);
}

inline void ComputeMipPitch(uint32_t width, uint32_t height, uint32_t dxgiFormat,
                            uint32_t& outRowPitch, uint32_t& outSlicePitch) {
    const uint32_t unitBytes = FormatBytesPerUnit(dxgiFormat);
    if (IsBlockCompressedFormat(dxgiFormat)) {
        const uint32_t bx = std::max(1u, (width + 3u) / 4u);
        const uint32_t by = std::max(1u, (height + 3u) / 4u);
        outRowPitch = bx * unitBytes;
        outSlicePitch = outRowPitch * by;
    } else {
        outRowPitch = width * unitBytes;
        outSlicePitch = outRowPitch * height;
    }
}

bool FileExists(const std::string& path) {
    DWORD attr = GetFileAttributesA(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& out, std::string& outError) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        outError = "Cannot open file: " + path;
        return false;
    }
    const std::streamoff sz = ifs.tellg();
    if (sz <= 0) {
        outError = "Empty or unreadable file: " + path;
        return false;
    }
    out.resize((size_t)sz);
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(out.data()), sz)) {
        outError = "Read failed: " + path;
        return false;
    }
    return true;
}

// Local GUID constants so Win32 WIC needs no windowscodecs.lib link entry.
static constexpr GUID kClsidWicImagingFactory = {
    0xcacaf262u, 0x9370u, 0x4615u, { 0xa1u, 0x3bu, 0x9fu, 0x55u, 0x39u, 0xdau, 0x4cu, 0x0au }
};
static constexpr GUID kIidWicImagingFactory = {
    0xec5ec8a9u, 0xc395u, 0x4314u, { 0x9cu, 0x77u, 0x54u, 0xd7u, 0xa9u, 0x35u, 0xffu, 0x70u }
};
static constexpr GUID kWicPixelFormat32bppRgba = {
    0xf5c7ad2du, 0x6a8du, 0x43ddu, { 0xa7u, 0xa8u, 0xa2u, 0x99u, 0x35u, 0x26u, 0x1au, 0xe9u }
};

struct Ole32Procs {
    HMODULE dll = nullptr;
    using CoInitExFn = HRESULT(WINAPI*)(LPVOID, DWORD);
    using CoUninitFn = void(WINAPI*)();
    using CoCreateFn = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
    CoInitExFn coInitEx = nullptr;
    CoUninitFn coUninit = nullptr;
    CoCreateFn coCreate = nullptr;

    bool EnsureLoaded() {
        if (coCreate) return true;
        dll = LoadLibraryW(L"ole32.dll");
        if (!dll) return false;
        coInitEx = reinterpret_cast<CoInitExFn>(GetProcAddress(dll, "CoInitializeEx"));
        coUninit = reinterpret_cast<CoUninitFn>(GetProcAddress(dll, "CoUninitialize"));
        coCreate = reinterpret_cast<CoCreateFn>(GetProcAddress(dll, "CoCreateInstance"));
        return coInitEx && coUninit && coCreate;
    }
};

Ole32Procs& GetOle32() {
    static Ole32Procs s_procs;
    return s_procs;
}

template <typename T>
void SafeReleaseCom(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

void BuildRgbaMipChain(uint32_t width, uint32_t height, TextureSemantic semantic,
                       const std::vector<uint8_t>& mip0Rgba, TextureImage& out) {
    const uint32_t mipLevels = CalcFullMipCount(width, height);
    const uint32_t fmt = (semantic == TextureSemantic::BaseColorSrgb)
                             ? DxgiFmt::R8G8B8A8UnormSrgb
                             : DxgiFmt::R8G8B8A8Unorm;

    out = TextureImage{};
    out.width = width;
    out.height = height;
    out.mipLevels = mipLevels;
    out.arraySize = 1;
    out.dxgiFormat = fmt;
    out.isCubemap = false;
    out.subresources.resize(mipLevels);

    size_t totalBytes = 0;
    for (uint32_t m = 0; m < mipLevels; ++m) {
        const uint32_t mw = std::max(1u, width >> m);
        const uint32_t mh = std::max(1u, height >> m);
        uint32_t rowPitch = 0, slicePitch = 0;
        ComputeMipPitch(mw, mh, fmt, rowPitch, slicePitch);
        out.subresources[m] = { mw, mh, rowPitch, slicePitch, totalBytes };
        totalBytes += slicePitch;
    }

    out.data.resize(totalBytes);
    std::memcpy(out.data.data(), mip0Rgba.data(), out.subresources[0].slicePitch);

    for (uint32_t m = 1; m < mipLevels; ++m) {
        const MipSlice& prev = out.subresources[m - 1];
        const MipSlice& cur  = out.subresources[m];
        const uint8_t* src = out.data.data() + prev.dataOffset;
        uint8_t*       dst = out.data.data() + cur.dataOffset;

        for (uint32_t y = 0; y < cur.height; ++y) {
            const uint32_t sy0 = std::min(y * 2u, prev.height - 1u);
            const uint32_t sy1 = std::min(y * 2u + 1u, prev.height - 1u);
            const uint8_t* row0 = src + (size_t)sy0 * prev.rowPitch;
            const uint8_t* row1 = src + (size_t)sy1 * prev.rowPitch;
            uint8_t* outRow = dst + (size_t)y * cur.rowPitch;

            for (uint32_t x = 0; x < cur.width; ++x) {
                const uint32_t sx0 = std::min(x * 2u, prev.width - 1u);
                const uint32_t sx1 = std::min(x * 2u + 1u, prev.width - 1u);
                const uint8_t* p00 = row0 + sx0 * 4u;
                const uint8_t* p10 = row0 + sx1 * 4u;
                const uint8_t* p01 = row1 + sx0 * 4u;
                const uint8_t* p11 = row1 + sx1 * 4u;
                uint8_t* dp = outRow + x * 4u;

                if (semantic == TextureSemantic::BaseColorSrgb) {
                    const float r = 0.25f * (SrgbByteToLinear(p00[0]) + SrgbByteToLinear(p10[0]) +
                                             SrgbByteToLinear(p01[0]) + SrgbByteToLinear(p11[0]));
                    const float g = 0.25f * (SrgbByteToLinear(p00[1]) + SrgbByteToLinear(p10[1]) +
                                             SrgbByteToLinear(p01[1]) + SrgbByteToLinear(p11[1]));
                    const float b = 0.25f * (SrgbByteToLinear(p00[2]) + SrgbByteToLinear(p10[2]) +
                                             SrgbByteToLinear(p01[2]) + SrgbByteToLinear(p11[2]));
                    const uint32_t a = ((uint32_t)p00[3] + p10[3] + p01[3] + p11[3] + 2u) >> 2;
                    dp[0] = LinearToSrgbByte(r);
                    dp[1] = LinearToSrgbByte(g);
                    dp[2] = LinearToSrgbByte(b);
                    dp[3] = (uint8_t)a;
                } else if (semantic == TextureSemantic::Normal) {
                    auto dec = [](uint8_t c) { return ((float)c / 255.0f) * 2.0f - 1.0f; };
                    float nx = dec(p00[0]) + dec(p10[0]) + dec(p01[0]) + dec(p11[0]);
                    float ny = dec(p00[1]) + dec(p10[1]) + dec(p01[1]) + dec(p11[1]);
                    float nz = dec(p00[2]) + dec(p10[2]) + dec(p01[2]) + dec(p11[2]);
                    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                    if (len > 1e-5f) {
                        const float inv = 1.0f / len;
                        nx *= inv; ny *= inv; nz *= inv;
                    } else {
                        nx = 0.0f; ny = 0.0f; nz = 1.0f;
                    }
                    auto enc = [](float v) -> uint8_t {
                        return (uint8_t)std::clamp((int)std::lround((v * 0.5f + 0.5f) * 255.0f), 0, 255);
                    };
                    dp[0] = enc(nx);
                    dp[1] = enc(ny);
                    dp[2] = enc(nz);
                    dp[3] = 255u;
                } else {
                    dp[0] = (uint8_t)(((uint32_t)p00[0] + p10[0] + p01[0] + p11[0] + 2u) >> 2);
                    dp[1] = (uint8_t)(((uint32_t)p00[1] + p10[1] + p01[1] + p11[1] + 2u) >> 2);
                    dp[2] = (uint8_t)(((uint32_t)p00[2] + p10[2] + p01[2] + p11[2] + 2u) >> 2);
                    dp[3] = (uint8_t)(((uint32_t)p00[3] + p10[3] + p01[3] + p11[3] + 2u) >> 2);
                }
            }
        }
    }

    out.contentHash = ComputeImageHash(out);
}

struct DdsPixelFormat {
    uint32_t dwSize;
    uint32_t dwFlags;
    uint32_t dwFourCC;
    uint32_t dwRGBBitCount;
    uint32_t dwRBitMask;
    uint32_t dwGBitMask;
    uint32_t dwBBitMask;
    uint32_t dwABitMask;
};

struct DdsHeader {
    uint32_t       dwSize;
    uint32_t       dwFlags;
    uint32_t       dwHeight;
    uint32_t       dwWidth;
    uint32_t       dwPitchOrLinearSize;
    uint32_t       dwDepth;
    uint32_t       dwMipMapCount;
    uint32_t       dwReserved1[11];
    DdsPixelFormat ddspf;
    uint32_t       dwCaps;
    uint32_t       dwCaps2;
    uint32_t       dwCaps3;
    uint32_t       dwCaps4;
    uint32_t       dwReserved2;
};

struct DdsHeaderDx10 {
    uint32_t dxgiFormat;
    uint32_t resourceDimension;
    uint32_t miscFlag;
    uint32_t arraySize;
    uint32_t miscFlags2;
};

static_assert(sizeof(DdsPixelFormat) == 32u, "DDS_PIXELFORMAT size");
static_assert(sizeof(DdsHeader) == 124u, "DDS_HEADER size");
static_assert(sizeof(DdsHeaderDx10) == 20u, "DDS_HEADER_DXT10 size");

} // namespace

bool IsSupportedMaterialFormat(uint32_t dxgiFormat) {
    switch (dxgiFormat) {
    case DxgiFmt::BC7UnormSrgb:
    case DxgiFmt::BC7Unorm:
    case DxgiFmt::BC5Unorm:
    case DxgiFmt::BC4Unorm:
    case DxgiFmt::R8G8B8A8UnormSrgb:
    case DxgiFmt::R8G8B8A8Unorm:
    case DxgiFmt::R16G16B16A16Float:
    case DxgiFmt::R32Float:
        return true;
    default:
        return false;
    }
}

bool IsBlockCompressedFormat(uint32_t dxgiFormat) {
    switch (dxgiFormat) {
    case DxgiFmt::BC7UnormSrgb:
    case DxgiFmt::BC7Unorm:
    case DxgiFmt::BC5Unorm:
    case DxgiFmt::BC4Unorm:
        return true;
    default:
        return false;
    }
}

bool IsSrgbFormat(uint32_t dxgiFormat) {
    return dxgiFormat == DxgiFmt::BC7UnormSrgb || dxgiFormat == DxgiFmt::R8G8B8A8UnormSrgb;
}

uint32_t FormatBytesPerUnit(uint32_t dxgiFormat) {
    switch (dxgiFormat) {
    case DxgiFmt::BC7UnormSrgb:
    case DxgiFmt::BC7Unorm:
    case DxgiFmt::BC5Unorm:          return 16u;
    case DxgiFmt::BC4Unorm:          return 8u;
    case DxgiFmt::R8G8B8A8UnormSrgb:
    case DxgiFmt::R8G8B8A8Unorm:
    case DxgiFmt::R32Float:          return 4u;
    case DxgiFmt::R16G16B16A16Float: return 8u;
    default:                         return 0u;
    }
}

uint32_t CalcFullMipCount(uint32_t width, uint32_t height) {
    uint32_t dim = std::max(width, height);
    if (dim == 0) return 0;
    uint32_t mips = 1;
    while (dim > 1u) {
        dim >>= 1;
        ++mips;
    }
    return mips;
}

const char* DxgiFormatName(uint32_t dxgiFormat) {
    switch (dxgiFormat) {
    case DxgiFmt::BC7UnormSrgb:      return "BC7_UNORM_SRGB";
    case DxgiFmt::BC7Unorm:          return "BC7_UNORM";
    case DxgiFmt::BC5Unorm:          return "BC5_UNORM";
    case DxgiFmt::BC4Unorm:          return "BC4_UNORM";
    case DxgiFmt::R8G8B8A8UnormSrgb: return "R8G8B8A8_UNORM_SRGB";
    case DxgiFmt::R8G8B8A8Unorm:     return "R8G8B8A8_UNORM";
    case DxgiFmt::R16G16B16A16Float: return "R16G16B16A16_FLOAT";
    case DxgiFmt::R32Float:          return "R32_FLOAT";
    default:                         return "UNKNOWN";
    }
}

bool LoadDdsMemory(const uint8_t* bytes, size_t size, TextureImage& out, std::string& outError) {
    out = TextureImage{};
    static constexpr size_t kHeaderTotal = 4u + sizeof(DdsHeader) + sizeof(DdsHeaderDx10);
    if (!bytes || size < kHeaderTotal) {
        outError = "DDS buffer too small for DX10 header";
        return false;
    }

    uint32_t magic = 0;
    std::memcpy(&magic, bytes, 4u);
    if (magic != 0x20534444u) { // 'DDS '
        outError = "Invalid DDS magic";
        return false;
    }

    DdsHeader hdr{};
    std::memcpy(&hdr, bytes + 4u, sizeof(hdr));
    if (hdr.dwSize != 124u || hdr.ddspf.dwSize != 32u) {
        outError = "Invalid DDS header sizes";
        return false;
    }
    if ((hdr.ddspf.dwFlags & 0x4u) == 0 || hdr.ddspf.dwFourCC != 0x30315844u) { // 'DX10'
        outError = "DDS file must include a DX10 extended header";
        return false;
    }

    DdsHeaderDx10 dx10{};
    std::memcpy(&dx10, bytes + 4u + sizeof(DdsHeader), sizeof(dx10));

    if (dx10.resourceDimension != 3u) { // D3D10_RESOURCE_DIMENSION_TEXTURE2D
        outError = "DDS DX10 resource must be a 2D texture";
        return false;
    }
    if (!IsSupportedMaterialFormat(dx10.dxgiFormat) || dx10.dxgiFormat == DxgiFmt::R32Float) {
        outError = "Unsupported DDS DXGI format: " + std::to_string(dx10.dxgiFormat);
        return false;
    }
    if (hdr.dwWidth == 0 || hdr.dwHeight == 0 || hdr.dwWidth > 16384u || hdr.dwHeight > 16384u) {
        outError = "Invalid DDS dimensions";
        return false;
    }
    if (dx10.arraySize == 0 || dx10.arraySize > 256u) {
        outError = "Invalid DDS arraySize";
        return false;
    }

    const uint32_t maxMips = CalcFullMipCount(hdr.dwWidth, hdr.dwHeight);
    const uint32_t mips = ((hdr.dwFlags & 0x20000u) != 0 && hdr.dwMipMapCount > 0) ? hdr.dwMipMapCount : 1u;
    if (mips == 0 || mips > maxMips) {
        outError = "Invalid DDS mip level count: " + std::to_string(mips);
        return false;
    }

    const bool isCube = (dx10.miscFlag & 0x4u) != 0;
    const uint32_t sliceCount = isCube ? (dx10.arraySize * 6u) : dx10.arraySize;

    out.width = hdr.dwWidth;
    out.height = hdr.dwHeight;
    out.mipLevels = mips;
    out.arraySize = sliceCount;
    out.dxgiFormat = dx10.dxgiFormat;
    out.isCubemap = isCube;
    out.subresources.resize((size_t)mips * sliceCount);

    size_t payloadBytes = 0;
    for (uint32_t s = 0; s < sliceCount; ++s) {
        for (uint32_t m = 0; m < mips; ++m) {
            const uint32_t mw = std::max(1u, hdr.dwWidth >> m);
            const uint32_t mh = std::max(1u, hdr.dwHeight >> m);
            uint32_t rowPitch = 0, slicePitch = 0;
            ComputeMipPitch(mw, mh, dx10.dxgiFormat, rowPitch, slicePitch);
            out.subresources[out.SubresourceIndex(m, s)] = { mw, mh, rowPitch, slicePitch, payloadBytes };
            payloadBytes += slicePitch;
        }
    }

    if (kHeaderTotal + payloadBytes > size) {
        out = TextureImage{};
        outError = "Truncated DDS payload: expected " + std::to_string(payloadBytes) +
                   " bytes, found " + std::to_string(size - kHeaderTotal);
        return false;
    }

    out.data.assign(bytes + kHeaderTotal, bytes + kHeaderTotal + payloadBytes);
    out.contentHash = ComputeImageHash(out);
    return true;
}

bool LoadDdsFile(const std::string& path, TextureImage& out, std::string& outError) {
    std::vector<uint8_t> raw;
    if (!ReadWholeFile(path, raw, outError)) return false;
    return LoadDdsMemory(raw.data(), raw.size(), out, outError);
}

bool LoadPngMemory(const uint8_t* bytes, size_t size, TextureSemantic semantic,
                   TextureImage& out, std::string& outError) {
    out = TextureImage{};
    if (!bytes || size < 8u) {
        outError = "PNG buffer too small";
        return false;
    }
    static constexpr uint8_t kPngSig[8] = { 0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    if (std::memcmp(bytes, kPngSig, 8u) != 0) {
        outError = "Invalid PNG signature";
        return false;
    }

    Ole32Procs& ole = GetOle32();
    if (!ole.EnsureLoaded()) {
        outError = "Failed to load ole32.dll for WIC PNG decoding";
        return false;
    }

    const HRESULT hrCo = ole.coInitEx(nullptr, COINIT_MULTITHREADED);
    const bool didCoInit = (hrCo == S_OK || hrCo == S_FALSE);
    if (FAILED(hrCo) && hrCo != RPC_E_CHANGED_MODE) {
        outError = "CoInitializeEx failed for WIC PNG decoding";
        return false;
    }

    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    bool ok = false;

    do {
        HRESULT hr = ole.coCreate(kClsidWicImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  kIidWicImagingFactory, reinterpret_cast<void**>(&factory));
        if (FAILED(hr) || !factory) {
            outError = "CoCreateInstance(WICImagingFactory) failed";
            break;
        }
        hr = factory->CreateStream(&stream);
        if (FAILED(hr) || !stream) {
            outError = "WIC CreateStream failed";
            break;
        }
        hr = stream->InitializeFromMemory(const_cast<BYTE*>(bytes), (DWORD)size);
        if (FAILED(hr)) {
            outError = "WIC InitializeFromMemory failed";
            break;
        }
        hr = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder);
        if (FAILED(hr) || !decoder) {
            outError = "WIC CreateDecoderFromStream failed";
            break;
        }
        hr = decoder->GetFrame(0, &frame);
        if (FAILED(hr) || !frame) {
            outError = "WIC GetFrame(0) failed";
            break;
        }
        UINT w = 0, h = 0;
        hr = frame->GetSize(&w, &h);
        if (FAILED(hr) || w == 0 || h == 0 || w > 16384u || h > 16384u) {
            outError = "Invalid PNG image dimensions";
            break;
        }
        hr = factory->CreateFormatConverter(&converter);
        if (FAILED(hr) || !converter) {
            outError = "WIC CreateFormatConverter failed";
            break;
        }
        hr = converter->Initialize(frame, kWicPixelFormat32bppRgba,
                                   WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
        if (FAILED(hr)) {
            outError = "WIC FormatConverter Initialize failed";
            break;
        }
        const uint32_t stride = (uint32_t)w * 4u;
        std::vector<uint8_t> rgba((size_t)stride * (size_t)h);
        hr = converter->CopyPixels(nullptr, stride, (UINT)rgba.size(), rgba.data());
        if (FAILED(hr)) {
            outError = "WIC CopyPixels failed";
            break;
        }

        BuildRgbaMipChain((uint32_t)w, (uint32_t)h, semantic, rgba, out);
        ok = true;
    } while (false);

    SafeReleaseCom(converter);
    SafeReleaseCom(frame);
    SafeReleaseCom(decoder);
    SafeReleaseCom(stream);
    SafeReleaseCom(factory);
    if (didCoInit) ole.coUninit();
    return ok;
}

bool LoadPngFile(const std::string& path, TextureSemantic semantic, TextureImage& out, std::string& outError) {
    std::vector<uint8_t> raw;
    if (!ReadWholeFile(path, raw, outError)) return false;
    return LoadPngMemory(raw.data(), raw.size(), semantic, out, outError);
}

TextureImage MakeSolidTexture2D(uint32_t width, uint32_t height, uint32_t mipLevels,
                                uint32_t dxgiFormat, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    TextureImage out{};
    if (width == 0 || height == 0) return out;
    const uint32_t maxMips = CalcFullMipCount(width, height);
    const uint32_t mips = (mipLevels == 0) ? maxMips : std::min(mipLevels, maxMips);
    out.width = width;
    out.height = height;
    out.mipLevels = mips;
    out.arraySize = 1;
    out.dxgiFormat = dxgiFormat;
    out.isCubemap = false;
    out.subresources.resize(mips);

    size_t totalBytes = 0;
    for (uint32_t m = 0; m < mips; ++m) {
        const uint32_t mw = std::max(1u, width >> m);
        const uint32_t mh = std::max(1u, height >> m);
        uint32_t rowPitch = 0, slicePitch = 0;
        ComputeMipPitch(mw, mh, dxgiFormat, rowPitch, slicePitch);
        out.subresources[m] = { mw, mh, rowPitch, slicePitch, totalBytes };
        totalBytes += slicePitch;
    }
    out.data.assign(totalBytes, 0u);
    if (dxgiFormat == DxgiFmt::R8G8B8A8Unorm || dxgiFormat == DxgiFmt::R8G8B8A8UnormSrgb) {
        for (size_t i = 0; i + 3 < out.data.size(); i += 4) {
            out.data[i + 0] = r;
            out.data[i + 1] = g;
            out.data[i + 2] = b;
            out.data[i + 3] = a;
        }
    } else if (dxgiFormat == DxgiFmt::R16G16B16A16Float) {
        const uint16_t hr = FloatToHalf((float)r / 255.0f);
        const uint16_t hg = FloatToHalf((float)g / 255.0f);
        const uint16_t hb = FloatToHalf((float)b / 255.0f);
        const uint16_t ha = FloatToHalf((float)a / 255.0f);
        for (size_t i = 0; i + 7 < out.data.size(); i += 8) {
            std::memcpy(&out.data[i + 0], &hr, 2);
            std::memcpy(&out.data[i + 2], &hg, 2);
            std::memcpy(&out.data[i + 4], &hb, 2);
            std::memcpy(&out.data[i + 6], &ha, 2);
        }
    }
    out.contentHash = ComputeImageHash(out);
    return out;
}

TextureImage MakeSolidTexture2DFloat32(uint32_t width, uint32_t height, float value) {
    TextureImage out{};
    if (width == 0 || height == 0) return out;
    out.width = width;
    out.height = height;
    out.mipLevels = 1;
    out.arraySize = 1;
    out.dxgiFormat = DxgiFmt::R32Float;
    out.isCubemap = false;
    const uint32_t rowPitch = width * 4u;
    const uint32_t slicePitch = rowPitch * height;
    out.subresources = { { width, height, rowPitch, slicePitch, 0u } };
    out.data.resize(slicePitch);
    for (uint32_t i = 0; i < width * height; ++i) {
        std::memcpy(out.data.data() + (size_t)i * 4u, &value, 4u);
    }
    out.contentHash = ComputeImageHash(out);
    return out;
}

TextureImage MakeSolidTexture2DFloat16x4(uint32_t width, uint32_t height,
                                         float r, float g, float b, float a) {
    TextureImage out{};
    if (width == 0 || height == 0) return out;
    out.width = width;
    out.height = height;
    out.mipLevels = 1;
    out.arraySize = 1;
    out.dxgiFormat = DxgiFmt::R16G16B16A16Float;
    out.isCubemap = false;
    const uint32_t rowPitch = width * 8u;
    const uint32_t slicePitch = rowPitch * height;
    out.subresources = { { width, height, rowPitch, slicePitch, 0u } };
    out.data.resize(slicePitch);
    const uint16_t px[4] = { FloatToHalf(r), FloatToHalf(g), FloatToHalf(b), FloatToHalf(a) };
    for (uint32_t i = 0; i < width * height; ++i) {
        std::memcpy(out.data.data() + (size_t)i * 8u, px, 8u);
    }
    out.contentHash = ComputeImageHash(out);
    return out;
}

// ---- TextureArrayBank ----

void TextureArrayBank::Clear() {
    m_spec = MaterialArraySpec{};
    m_layers.clear();
}

bool TextureArrayBank::Configure(const MaterialArraySpec& spec, std::string& outError) {
    if (!m_layers.empty()) {
        outError = "Cannot reconfigure TextureArrayBank after layers were added";
        return false;
    }
    if (spec.width == 0 || spec.height == 0 || spec.mipLevels == 0 || !IsSupportedMaterialFormat(spec.dxgiFormat)) {
        outError = "Invalid MaterialArraySpec";
        return false;
    }
    m_spec = spec;
    return true;
}

bool TextureArrayBank::AddLayer(const TextureImage& image, std::string& outError) {
    if (!image.Valid()) {
        outError = "Cannot add invalid or empty texture layer";
        return false;
    }
    if (image.isCubemap || image.arraySize != 1u) {
        outError = "TextureArrayBank layer must be a single 2D texture (not cubemap or pre-packed array)";
        return false;
    }
    if (!IsSupportedMaterialFormat(image.dxgiFormat)) {
        outError = "Unsupported layer DXGI format: " + std::to_string(image.dxgiFormat);
        return false;
    }
    if (m_spec.width == 0) {
        m_spec.width = image.width;
        m_spec.height = image.height;
        m_spec.mipLevels = image.mipLevels;
        m_spec.dxgiFormat = image.dxgiFormat;
        m_spec.srgb = IsSrgbFormat(image.dxgiFormat);
    } else {
        if (image.width != m_spec.width ||
            image.height != m_spec.height ||
            image.dxgiFormat != m_spec.dxgiFormat ||
            image.mipLevels != m_spec.mipLevels) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "MaterialBank array spec mismatch: expected (%ux%u, mips=%u, fmt=%s[%u]), "
                          "got (%ux%u, mips=%u, fmt=%s[%u])",
                          m_spec.width, m_spec.height, m_spec.mipLevels,
                          DxgiFormatName(m_spec.dxgiFormat), m_spec.dxgiFormat,
                          image.width, image.height, image.mipLevels,
                          DxgiFormatName(image.dxgiFormat), image.dxgiFormat);
            outError = buf;
            return false;
        }
    }
    m_layers.push_back(image);
    return true;
}

uint64_t TextureArrayBank::TotalBytes() const {
    uint64_t sum = 0;
    for (const auto& layer : m_layers) sum += layer.TotalBytes();
    return sum;
}

uint64_t TextureArrayBank::ContentHash() const {
    uint64_t h = kFnvOffset;
    h = FnvMixU32(h, m_spec.width);
    h = FnvMixU32(h, m_spec.height);
    h = FnvMixU32(h, m_spec.mipLevels);
    h = FnvMixU32(h, m_spec.dxgiFormat);
    h = FnvMixU32(h, (uint32_t)m_layers.size());
    for (const auto& layer : m_layers) h = FnvMixU64(h, layer.contentHash);
    return h;
}

// ---- MaterialBank ----

void MaterialBank::Clear() {
    matBase.Clear();
    matNormal.Clear();
    matRough.Clear();
    roomWindows.Clear();
    skyCube = TextureImage{};
    foliageAtlas = TextureImage{};
    defaultDepthAo = TextureImage{};
    defaultScreenRefl = TextureImage{};
    defaultShadowMap = TextureImage{};
    materialInfo.clear();
    layerNames.clear();
}

void MaterialBank::InitializeDefaults() {
    foliageAtlas = MakeSolidTexture2D(1u, 1u, 1u, DxgiFmt::R8G8B8A8UnormSrgb, 255, 255, 255, 255);
    defaultDepthAo    = MakeSolidTexture2DFloat32(1u, 1u, 1.0f);
    defaultScreenRefl = MakeSolidTexture2DFloat16x4(1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);
    defaultShadowMap  = MakeSolidTexture2DFloat32(1u, 1u, 1.0f);

    if (roomWindows.LayerCount() == 0) {
        std::string ignoreErr;
        TextureImage rw = MakeSolidTexture2D(1u, 1u, 1u, DxgiFmt::R8G8B8A8UnormSrgb, 24u, 28u, 36u, 255u);
        roomWindows.AddLayer(rw, ignoreErr);
    }

    if (!skyCube.Valid()) {
        InitializeSkyCubemap(1u);
    }
}

void MaterialBank::InitializeSkyCubemap(uint32_t faceSize) {
    if (faceSize == 0) faceSize = 1u;
    const uint32_t mips = CalcFullMipCount(faceSize, faceSize);
    skyCube = TextureImage{};
    skyCube.width = faceSize;
    skyCube.height = faceSize;
    skyCube.mipLevels = mips;
    skyCube.arraySize = 6u;
    skyCube.dxgiFormat = DxgiFmt::R16G16B16A16Float;
    skyCube.isCubemap = true;
    skyCube.subresources.resize((size_t)mips * 6u);

    size_t totalBytes = 0;
    for (uint32_t face = 0; face < 6u; ++face) {
        for (uint32_t m = 0; m < mips; ++m) {
            const uint32_t mw = std::max(1u, faceSize >> m);
            const uint32_t mh = std::max(1u, faceSize >> m);
            const uint32_t rowPitch = mw * 8u;
            const uint32_t slicePitch = rowPitch * mh;
            skyCube.subresources[skyCube.SubresourceIndex(m, face)] = { mw, mh, rowPitch, slicePitch, totalBytes };
            totalBytes += slicePitch;
        }
    }
    skyCube.data.resize(totalBytes);

    // Physical clear daylight sky reference direction matching StreetLight day sun (-0.48, 0.80, -0.36).
    const float sunLen = std::sqrt(0.48f * 0.48f + 0.80f * 0.80f + 0.36f * 0.36f);
    const float sunX = -0.48f / sunLen;
    const float sunY =  0.80f / sunLen;
    const float sunZ = -0.36f / sunLen;

    for (uint32_t face = 0; face < 6u; ++face) {
        const MipSlice& m0 = skyCube.subresources[skyCube.SubresourceIndex(0u, face)];
        uint8_t* dst0 = skyCube.data.data() + m0.dataOffset;

        for (uint32_t y = 0; y < faceSize; ++y) {
            const float v = ((float)y + 0.5f) / (float)faceSize * 2.0f - 1.0f;
            for (uint32_t x = 0; x < faceSize; ++x) {
                const float u = ((float)x + 0.5f) / (float)faceSize * 2.0f - 1.0f;
                float dx = 0.0f, dy = 0.0f, dz = 0.0f;
                switch (face) {
                case 0: dx =  1.0f; dy = -v;    dz = -u;    break; // +X
                case 1: dx = -1.0f; dy = -v;    dz =  u;    break; // -X
                case 2: dx =  u;    dy =  1.0f; dz =  v;    break; // +Y
                case 3: dx =  u;    dy = -1.0f; dz = -v;    break; // -Y
                case 4: dx =  u;    dy = -v;    dz =  1.0f; break; // +Z
                default:dx = -u;    dy = -v;    dz = -1.0f; break; // -Z
                }
                const float invL = 1.0f / std::sqrt(dx * dx + dy * dy + dz * dz);
                dx *= invL; dy *= invL; dz *= invL;

                float r = 0.0f, g = 0.0f, b = 0.0f;
                if (dy >= 0.0f) {
                    const float hor = std::pow(1.0f - std::clamp(dy, 0.0f, 1.0f), 2.8f);
                    r = 0.165f + (0.61f - 0.165f) * hor;
                    g = 0.390f + (0.79f - 0.390f) * hor;
                    b = 0.780f + (1.04f - 0.780f) * hor;
                    const float sDot = std::max(0.0f, dx * sunX + dy * sunY + dz * sunZ);
                    const float glow = 0.35f * std::pow(sDot, 8.0f) + 2.2f * std::pow(sDot, 96.0f);
                    r += 1.00f * glow;
                    g += 0.94f * glow;
                    b += 0.82f * glow;
                } else {
                    const float down = std::clamp(-dy, 0.0f, 1.0f);
                    r = 0.18f * (1.0f - 0.70f * down);
                    g = 0.21f * (1.0f - 0.70f * down);
                    b = 0.26f * (1.0f - 0.65f * down);
                }

                const uint16_t px[4] = { FloatToHalf(r), FloatToHalf(g), FloatToHalf(b), FloatToHalf(1.0f) };
                std::memcpy(dst0 + (size_t)y * m0.rowPitch + (size_t)x * 8u, px, 8u);
            }
        }

        // Box-filter down remaining mip levels in linear HDR space
        for (uint32_t m = 1; m < mips; ++m) {
            const MipSlice& prev = skyCube.subresources[skyCube.SubresourceIndex(m - 1u, face)];
            const MipSlice& cur  = skyCube.subresources[skyCube.SubresourceIndex(m, face)];
            const uint8_t* src = skyCube.data.data() + prev.dataOffset;
            uint8_t*       dst = skyCube.data.data() + cur.dataOffset;
            for (uint32_t y = 0; y < cur.height; ++y) {
                const uint32_t sy0 = std::min(y * 2u, prev.height - 1u);
                const uint32_t sy1 = std::min(y * 2u + 1u, prev.height - 1u);
                for (uint32_t x = 0; x < cur.width; ++x) {
                    const uint32_t sx0 = std::min(x * 2u, prev.width - 1u);
                    const uint32_t sx1 = std::min(x * 2u + 1u, prev.width - 1u);
                    const uint8_t* q[4] = {
                        src + (size_t)sy0 * prev.rowPitch + (size_t)sx0 * 8u,
                        src + (size_t)sy0 * prev.rowPitch + (size_t)sx1 * 8u,
                        src + (size_t)sy1 * prev.rowPitch + (size_t)sx0 * 8u,
                        src + (size_t)sy1 * prev.rowPitch + (size_t)sx1 * 8u,
                    };
                    float sum[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                    for (int k = 0; k < 4; ++k) {
                        uint16_t hpx[4]{};
                        std::memcpy(hpx, q[k], 8u);
                        for (int c = 0; c < 4; ++c) sum[c] += HalfToFloat(hpx[c]);
                    }
                    const uint16_t outPx[4] = {
                        FloatToHalf(sum[0] * 0.25f), FloatToHalf(sum[1] * 0.25f),
                        FloatToHalf(sum[2] * 0.25f), FloatToHalf(sum[3] * 0.25f)
                    };
                    std::memcpy(dst + (size_t)y * cur.rowPitch + (size_t)x * 8u, outPx, 8u);
                }
            }
        }
    }
    skyCube.contentHash = ComputeImageHash(skyCube);
}

bool MaterialBank::AddLayer(const std::string& name,
                            const TextureImage& baseImg,
                            const TextureImage& normalImg,
                            const TextureImage& roughImg,
                            const MaterialInfoEntry& info,
                            std::string& outError) {
    // Validate atomically by snapshotting existing counts if a later bank rejects.
    TextureArrayBank tmpBase = matBase;
    TextureArrayBank tmpNorm = matNormal;
    TextureArrayBank tmpRough = matRough;

    std::string err;
    if (!tmpBase.AddLayer(baseImg, err)) {
        outError = "gMatBase '" + name + "': " + err;
        return false;
    }
    if (!tmpNorm.AddLayer(normalImg, err)) {
        outError = "gMatNormal '" + name + "': " + err;
        return false;
    }
    if (!tmpRough.AddLayer(roughImg, err)) {
        outError = "gMatRough '" + name + "': " + err;
        return false;
    }

    matBase = std::move(tmpBase);
    matNormal = std::move(tmpNorm);
    matRough = std::move(tmpRough);
    materialInfo.push_back(info);
    layerNames.push_back(name);
    return true;
}

bool MaterialBank::LoadMaterialLayer(const std::string& name,
                                     const std::string& baseDir,
                                     const MaterialInfoEntry& info,
                                     bool allowFallback,
                                     std::string& outError) {
    std::string dir = baseDir;
    if (dir.empty()) {
        dir = ResolveSidecarPath("textures");
    }

    std::string folder;
    if (!dir.empty()) {
        folder = dir;
        if (folder.back() != '\\' && folder.back() != '/') folder.push_back('\\');
        folder += name + "\\";
    }

    const std::string ddsBase   = folder + name + "_base.dds";
    const std::string ddsNormal = folder + name + "_normal.dds";
    const std::string ddsRough  = folder + name + "_rough.dds";

    const std::string pngBase   = folder + name + "_base.png";
    const std::string pngNormal = folder + name + "_normal.png";
    const std::string pngRough  = folder + name + "_rough.png";

    TextureImage imgBase{}, imgNormal{}, imgRough{};
    bool loaded = false;

    if (!folder.empty() && FileExists(ddsBase) && FileExists(ddsNormal) && FileExists(ddsRough)) {
        if (!LoadDdsFile(ddsBase, imgBase, outError) ||
            !LoadDdsFile(ddsNormal, imgNormal, outError) ||
            !LoadDdsFile(ddsRough, imgRough, outError)) {
            return false;
        }
        loaded = true;
    } else if (!folder.empty() && FileExists(pngBase) && FileExists(pngNormal) && FileExists(pngRough)) {
        if (!LoadPngFile(pngBase, TextureSemantic::BaseColorSrgb, imgBase, outError) ||
            !LoadPngFile(pngNormal, TextureSemantic::Normal, imgNormal, outError) ||
            !LoadPngFile(pngRough, TextureSemantic::Roughness, imgRough, outError)) {
            return false;
        }
        loaded = true;
    }

    if (!loaded) {
        if (!allowFallback) {
            outError = "Material files not found for layer '" + name + "' in '" + folder + "'";
            return false;
        }
        const uint32_t bw = matBase.Spec().width ? matBase.Spec().width : 1u;
        const uint32_t bh = matBase.Spec().height ? matBase.Spec().height : 1u;
        const uint32_t bm = matBase.Spec().mipLevels ? matBase.Spec().mipLevels : 1u;
        const uint32_t bf = matBase.Spec().dxgiFormat ? matBase.Spec().dxgiFormat : DxgiFmt::R8G8B8A8UnormSrgb;

        const uint32_t nw = matNormal.Spec().width ? matNormal.Spec().width : 1u;
        const uint32_t nh = matNormal.Spec().height ? matNormal.Spec().height : 1u;
        const uint32_t nm = matNormal.Spec().mipLevels ? matNormal.Spec().mipLevels : 1u;
        const uint32_t nf = matNormal.Spec().dxgiFormat ? matNormal.Spec().dxgiFormat : DxgiFmt::R8G8B8A8Unorm;

        const uint32_t rw = matRough.Spec().width ? matRough.Spec().width : 1u;
        const uint32_t rh = matRough.Spec().height ? matRough.Spec().height : 1u;
        const uint32_t rm = matRough.Spec().mipLevels ? matRough.Spec().mipLevels : 1u;
        const uint32_t rf = matRough.Spec().dxgiFormat ? matRough.Spec().dxgiFormat : DxgiFmt::R8G8B8A8Unorm;

        imgBase   = MakeSolidTexture2D(bw, bh, bm, bf, 58u, 60u, 64u, 255u);
        imgNormal = MakeSolidTexture2D(nw, nh, nm, nf, 128u, 128u, 255u, 255u);
        imgRough  = MakeSolidTexture2D(rw, rh, rm, rf, 210u, 210u, 210u, 255u);
    }

    return AddLayer(name, imgBase, imgNormal, imgRough, info, outError);
}

bool MaterialBank::SetFoliageAtlas(const foliage_r3::SharedFoliageAtlas& atlas) {
    TextureImage img{};
    img.width = foliage_r3::kSharedAtlasWidth;
    img.height = foliage_r3::kSharedAtlasHeight;
    img.mipLevels = CalcFullMipCount(img.width, img.height);
    img.dxgiFormat = DxgiFmt::R8G8B8A8UnormSrgb;
    if (atlas.mips.size() != img.mipLevels) return false;
    for (uint32_t m = 0; m < img.mipLevels; ++m) {
        const auto& level = atlas.mips[m];
        const uint32_t w = std::max(1u, img.width >> m);
        const uint32_t h = std::max(1u, img.height >> m);
        if (level.width != w || level.height != h || level.rgba8.size() != w * h * 4u)
            return false;
        img.subresources.push_back({w, h, w * 4u, w * h * 4u, img.data.size()});
        img.data.insert(img.data.end(), level.rgba8.begin(), level.rgba8.end());
    }
    img.contentHash = ComputeImageHash(img);
    foliageAtlas = std::move(img);
    return true;
}

bool MaterialBank::AddRoomWindowLayer(const TextureImage& img, std::string& outError) {
    return roomWindows.AddLayer(img, outError);
}

uint64_t MaterialBank::TotalTextureBytes() const {
    uint64_t sum = 0;
    sum += matBase.TotalBytes();
    sum += matNormal.TotalBytes();
    sum += matRough.TotalBytes();
    sum += roomWindows.TotalBytes();
    sum += skyCube.TotalBytes();
    sum += foliageAtlas.TotalBytes();
    sum += defaultDepthAo.TotalBytes();
    sum += defaultScreenRefl.TotalBytes();
    sum += defaultShadowMap.TotalBytes();
    sum += (uint64_t)materialInfo.size() * sizeof(MaterialInfoEntry);
    return sum;
}

bool MaterialBank::CheckBudget(uint64_t geometryBytes, std::string& outError, uint64_t maxBytes) const {
    const uint64_t texBytes = TotalTextureBytes();
    const uint64_t totalBytes = geometryBytes + texBytes;
    if (totalBytes > maxBytes) {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "Scene VRAM budget exceeded: %llu bytes (geometry %llu + textures %llu) > limit %llu bytes",
                      (unsigned long long)totalBytes,
                      (unsigned long long)geometryBytes,
                      (unsigned long long)texBytes,
                      (unsigned long long)maxBytes);
        outError = buf;
        return false;
    }
    return true;
}

uint64_t MaterialBank::ManifestHash() const {
    uint64_t h = kFnvOffset;
    h = FnvMixU64(h, matBase.ContentHash());
    h = FnvMixU64(h, matNormal.ContentHash());
    h = FnvMixU64(h, matRough.ContentHash());
    h = FnvMixU64(h, roomWindows.ContentHash());
    h = FnvMixU64(h, skyCube.contentHash);
    if (foliageAtlas.width > 1) h = FnvMixU64(h, foliageAtlas.contentHash);
    h = FnvMixU32(h, (uint32_t)materialInfo.size());
    for (size_t i = 0; i < materialInfo.size(); ++i) {
        if (i < layerNames.size() && !layerNames[i].empty()) {
            h = FnvMixBytes(h, layerNames[i].data(), layerNames[i].size());
        }
        h = FnvMixBytes(h, &materialInfo[i], sizeof(MaterialInfoEntry));
    }
    return h;
}

} // namespace nagi
