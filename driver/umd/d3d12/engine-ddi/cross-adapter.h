/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include <d3d12.h>
#include <d3d12umddi.h>
#include <cstdint>

namespace engine_ddi::cross_adapter {
// Tier 1 of the cross-adapter resources (driver/kmd/cross_adapter.h has the kernel contract): a buffer placed in a
// SHARED|SHARED_CROSS_ADAPTER heap, plus copy-only ROW_MAJOR 2D textures (placed or committed) and copy-only
// 64KB_STANDARD_SWIZZLE 2D/3D textures emulated over a backing buffer in the cross-adapter heap.
//
// The engine does not get ALLOW_CROSS_ADAPTER on a buffer. vkd3d-proton reads ALLOW_CROSS_ADAPTER on a buffer as the
// OpenExistingHeapFrom* case and creates the VkBuffer with VkExternalMemoryBufferCreateInfo of
// VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT (libs/vkd3d/resource.c, vkd3d_create_buffer). The memory of
// a placed resource here is the heap's imported runtime allocation, not host memory, so a buffer created for host
// memory would be bound out of the Vulkan contract. A linear buffer is the same bytes with or without the flag.
//
// Only the description handed to the engine's create changes. Sizing keeps the flag, so that a cross-adapter buffer
// with tight alignment keeps the 64 KiB placement alignment of the D3D12 rule (tight-alignment.h, normalize).
constexpr D3D12_RESOURCE_FLAGS engine_create_flags(D3D12_RESOURCE_DIMENSION dimension,
                                                   D3D12_RESOURCE_FLAGS flags) noexcept {
    // In UINT: the enum's ~ gives a value outside the enumeration's range, which is not a constant expression.
    return dimension == D3D12_RESOURCE_DIMENSION_BUFFER
               ? static_cast<D3D12_RESOURCE_FLAGS>(static_cast<UINT>(flags) &
                                                   ~static_cast<UINT>(D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER))
               : flags;
}

// Preserved 2-arg predicate (referenced by record-pairs.json): a non-buffer cross-adapter resource without a known
// copy-only layout is tier 2, which this driver does not offer.
constexpr bool create_refused(D3D12_RESOURCE_DIMENSION dimension, D3D12_RESOURCE_FLAGS flags) noexcept {
    return (flags & D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER) && dimension != D3D12_RESOURCE_DIMENSION_BUFFER;
}

enum class Emulation : uint32_t {
    None = 0,
    RowMajor2D = 1,
    StdSwizzle64KB = 2,
};

struct FormatInfo {
    uint32_t bpb;     // bytes per element (uncompressed) or per block (BC)
    uint32_t block_w; // 1 for uncompressed, 4 for BC
    uint32_t block_h; // 1 for uncompressed, 4 for BC
};

constexpr FormatInfo format_info(DXGI_FORMAT format) noexcept {
    switch (format) {
    // 1 byte per pixel
    case DXGI_FORMAT_R8_TYPELESS:
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SNORM:
    case DXGI_FORMAT_R8_SINT:
    case DXGI_FORMAT_A8_UNORM:
        return {1, 1, 1};
    // 2 bytes per pixel
    case DXGI_FORMAT_R8G8_TYPELESS:
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SNORM:
    case DXGI_FORMAT_R8G8_SINT:
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SNORM:
    case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_B5G6R5_UNORM:
    case DXGI_FORMAT_B5G5R5A1_UNORM:
    case DXGI_FORMAT_B4G4R4A4_UNORM:
    case DXGI_FORMAT_A4B4G4R4_UNORM:
        return {2, 1, 1};
    // 4 bytes per pixel
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UINT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SNORM:
    case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SNORM:
    case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return {4, 1, 1};
    // 4 bytes per 2x1 macropixel
    case DXGI_FORMAT_R8G8_B8G8_UNORM:
    case DXGI_FORMAT_G8R8_G8B8_UNORM:
        return {4, 2, 1};
    // 8 bytes per pixel
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32_TYPELESS:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:
        return {8, 1, 1};
    // 12 bytes per pixel (ROW_MAJOR only; not supported for 64KB_STANDARD_SWIZZLE)
    case DXGI_FORMAT_R32G32B32_TYPELESS:
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_UINT:
    case DXGI_FORMAT_R32G32B32_SINT:
        return {12, 1, 1};
    // 16 bytes per pixel
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
        return {16, 1, 1};
    // 8 bytes per 4x4 block (BC1, BC4)
    case DXGI_FORMAT_BC1_TYPELESS:
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC4_TYPELESS:
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
        return {8, 4, 4};
    // 16 bytes per 4x4 block (BC2, BC3, BC5, BC6H, BC7)
    case DXGI_FORMAT_BC2_TYPELESS:
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC5_TYPELESS:
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_TYPELESS:
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_TYPELESS:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        return {16, 4, 4};
    default:
        return {0, 0, 0};
    }
}

constexpr bool copy_only_flags(D3D12_RESOURCE_FLAGS flags) noexcept {
    constexpr UINT forbidden = static_cast<UINT>(D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) |
                               static_cast<UINT>(D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) |
                               static_cast<UINT>(D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) |
                               static_cast<UINT>(D3D12_RESOURCE_FLAG_VIDEO_DECODE_REFERENCE_ONLY) |
                               static_cast<UINT>(D3D12_RESOURCE_FLAG_VIDEO_ENCODE_REFERENCE_ONLY) |
                               static_cast<UINT>(D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE);
    return (static_cast<UINT>(flags) & forbidden) == 0;
}

constexpr bool is_row_major_2d(D3D12_RESOURCE_DIMENSION dimension, D3D12_TEXTURE_LAYOUT layout,
                               D3D12_RESOURCE_FLAGS flags) noexcept {
    return (flags & D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER) && dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
           layout == D3D12_TEXTURE_LAYOUT_ROW_MAJOR && copy_only_flags(flags);
}

constexpr bool is_std_swizzle(D3D12_RESOURCE_DIMENSION dimension, D3D12_TEXTURE_LAYOUT layout,
                              D3D12_RESOURCE_FLAGS flags) noexcept {
    return (flags & D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER) &&
           (dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D || dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D) &&
           layout == D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE && copy_only_flags(flags);
}

// Tier-1 cross-adapter admission: buffers, copy-only ROW_MAJOR 2D textures, and copy-only 64KB_STANDARD_SWIZZLE
// 2D/3D textures. RT/DS/UAV cross-adapter textures remain Tier-2 and are refused.
constexpr bool create_refused(D3D12_RESOURCE_DIMENSION dimension, D3D12_TEXTURE_LAYOUT layout,
                              D3D12_RESOURCE_FLAGS flags) noexcept {
    if (!(flags & D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER)) return false;
    if (dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return false;
    if (is_row_major_2d(dimension, layout, flags)) return false;
    if (is_std_swizzle(dimension, layout, flags)) return false;
    return true;
}

struct RowMajorLayout {
    uint32_t row_pitch;
    uint64_t alloc_size;
};

constexpr bool compute_row_major_2d(const D3D12_RESOURCE_DESC1& desc,
                                    const D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT* custom,
                                    RowMajorLayout* out) noexcept {
    if (!out || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.MipLevels != 1 ||
        desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality != 0 ||
        !desc.Width || desc.Width > 16384 || !desc.Height || desc.Height > 16384)
        return false;
    const FormatInfo fi = format_info(desc.Format);
    if (!fi.bpb) return false;
    const uint64_t bx = (desc.Width + fi.block_w - 1) / fi.block_w;
    const uint64_t by = (desc.Height + fi.block_h - 1) / fi.block_h;
    const uint64_t min_row = bx * fi.bpb;
    uint64_t pitch = 0;
    if (custom && custom->RowPitch) {
        // 16-byte alignment implies divisibility by every power-of-2 bpb (1,2,4,8,16) and 4-byte component alignment
        // for 12-bpp R32G32B32_* whose 256-byte D3D12 row pitch is not generally divisible by 12.
        if (custom->RowPitch < min_row || (custom->RowPitch & 15u) != 0)
            return false;
        pitch = custom->RowPitch;
    } else {
        // 256 satisfies both D3D12_TEXTURE_DATA_PITCH_ALIGNMENT (256) and WDDM 1.3 cross-adapter pitch (128).
        pitch = (min_row + 255ull) & ~255ull;
    }
    if (!pitch || pitch > 0x7fffff00ull) return false;
    const uint64_t by4 = (by + 3ull) & ~3ull;
    uint64_t need = pitch * by4;
    if (custom && custom->SlicePitch > need) need = custom->SlicePitch;
    if (need > 0xffff0000ull) return false;
    const uint64_t alloc = (need + 65535ull) & ~65535ull;
    out->row_pitch = static_cast<uint32_t>(pitch);
    out->alloc_size = alloc;
    return true;
}

// D3D12 64KB Standard Swizzle specification (verified bit-for-bit against Microsoft WARP d3d12warp.dll across
// all 5 2D BPEs and all 5 3D BPEs).
struct SwizzleSpec {
    uint32_t bpe;     // bytes per element or BC block (1, 2, 4, 8, 16)
    uint32_t block_w; // 1 or 4
    uint32_t block_h; // 1 or 4
    uint32_t tile_w;  // elements/blocks per 64KB tile in X
    uint32_t tile_h;  // elements/blocks per 64KB tile in Y
    uint32_t tile_d;  // slices per 64KB tile in Z (1 for 2D)
    uint32_t x_mask;  // 16-bit PDEP mask for (lx * bpe)
    uint32_t y_mask;  // 16-bit PDEP mask for ly
    uint32_t z_mask;  // 16-bit PDEP mask for lz (0 for 2D)
};

constexpr bool std_swizzle_spec(D3D12_RESOURCE_DIMENSION dimension, DXGI_FORMAT format, SwizzleSpec* out) noexcept {
    if (!out) return false;
    const FormatInfo fi = format_info(format);
    if (!fi.bpb) return false;
    if (dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
        switch (fi.bpb) {
        case 1:  *out = {1,  fi.block_w, fi.block_h, 256, 256, 1, 0xAA0Fu, 0x55F0u, 0u}; return true;
        case 2:  *out = {2,  fi.block_w, fi.block_h, 256, 128, 1, 0xAA8Fu, 0x5570u, 0u}; return true;
        case 4:  *out = {4,  fi.block_w, fi.block_h, 128, 128, 1, 0xAA8Fu, 0x5570u, 0u}; return true;
        case 8:  *out = {8,  fi.block_w, fi.block_h, 128,  64, 1, 0xAACFu, 0x5530u, 0u}; return true;
        case 16: *out = {16, fi.block_w, fi.block_h,  64,  64, 1, 0xAACFu, 0x5530u, 0u}; return true;
        default: return false;
        }
    }
    if (dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
        switch (fi.bpb) {
        case 1:  *out = {1,  fi.block_w, fi.block_h, 64, 32, 32, 0x900Fu, 0x4A30u, 0x25C0u}; return true;
        case 2:  *out = {2,  fi.block_w, fi.block_h, 32, 32, 32, 0x900Fu, 0x4A30u, 0x25C0u}; return true;
        case 4:  *out = {4,  fi.block_w, fi.block_h, 32, 32, 16, 0x920Fu, 0x4930u, 0x24C0u}; return true;
        case 8:  *out = {8,  fi.block_w, fi.block_h, 32, 16, 16, 0x930Fu, 0x4830u, 0x24C0u}; return true;
        case 16: *out = {16, fi.block_w, fi.block_h, 16, 16, 16, 0x930Fu, 0x4830u, 0x24C0u}; return true;
        default: return false;
        }
    }
    return false;
}

constexpr uint32_t pdep16(uint32_t v, uint32_t mask) noexcept {
    uint32_t outv = 0;
    uint32_t src_bit = 0;
    for (uint32_t b = 0; b < 16; ++b) {
        if ((mask & (1u << b)) != 0u) {
            if ((v & (1u << src_bit)) != 0u) outv |= (1u << b);
            ++src_bit;
        }
    }
    return outv;
}

constexpr uint32_t swizzle_tile_offset(uint32_t lx, uint32_t ly, uint32_t lz, const SwizzleSpec& s) noexcept {
    return pdep16(lx * s.bpe, s.x_mask) | pdep16(ly, s.y_mask) | pdep16(lz, s.z_mask);
}

struct SwizzleSubresource {
    uint64_t offset;
    uint64_t byte_size;
    uint32_t mip_w;
    uint32_t mip_h;
    uint32_t mip_d;
    uint32_t blocks_x;
    uint32_t blocks_y;
    uint32_t tiles_x;
    uint32_t tiles_y;
    uint32_t tiles_z;
};

constexpr bool std_swizzle_layout(const D3D12_RESOURCE_DESC1& desc, uint32_t target_subresource,
                                  SwizzleSubresource* out_sub, uint64_t* out_total) noexcept {
    if (desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality != 0 || !desc.Width || desc.Width > 16384 ||
        !desc.Height || desc.Height > 16384 || !desc.DepthOrArraySize)
        return false;
    SwizzleSpec spec{};
    if (!std_swizzle_spec(desc.Dimension, desc.Format, &spec)) return false;
    const bool is3d = desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    if (is3d && desc.DepthOrArraySize > 2048) return false;
    if (!is3d && desc.DepthOrArraySize > 2048) return false;
    const uint32_t max_dim =
        static_cast<uint32_t>(desc.Width > desc.Height ? desc.Width : desc.Height);
    const uint32_t max_extent = is3d && desc.DepthOrArraySize > max_dim ? desc.DepthOrArraySize : max_dim;
    uint32_t max_mips = 1;
    for (uint32_t e = max_extent; e > 1; e >>= 1) ++max_mips;
    const uint32_t mips = desc.MipLevels ? desc.MipLevels : max_mips;
    if (mips > max_mips) return false;
    const uint32_t array_slices = is3d ? 1u : static_cast<uint32_t>(desc.DepthOrArraySize);
    const uint32_t total_subs = array_slices * mips;
    if (out_sub && target_subresource >= total_subs) return false;

    uint64_t cursor = 0;
    for (uint32_t slice = 0; slice < array_slices; ++slice) {
        for (uint32_t mip = 0; mip < mips; ++mip) {
            const uint32_t mw = static_cast<uint32_t>((desc.Width >> mip) ? (desc.Width >> mip) : 1ull);
            const uint32_t mh = (desc.Height >> mip) ? (desc.Height >> mip) : 1u;
            const uint32_t md = is3d ? ((desc.DepthOrArraySize >> mip) ? (desc.DepthOrArraySize >> mip) : 1u) : 1u;
            const uint32_t bx = (mw + spec.block_w - 1u) / spec.block_w;
            const uint32_t by = (mh + spec.block_h - 1u) / spec.block_h;
            const uint32_t tx = (bx + spec.tile_w - 1u) / spec.tile_w;
            const uint32_t ty = (by + spec.tile_h - 1u) / spec.tile_h;
            const uint32_t tz = (md + spec.tile_d - 1u) / spec.tile_d;
            const uint64_t tiles = uint64_t(tx) * ty * tz;
            if (!tiles || tiles > (0x100000000ull >> 16)) return false;
            const uint64_t bytes = tiles << 16;
            if (cursor > UINT64_MAX - bytes) return false;
            const uint32_t sub_idx = slice * mips + mip;
            if (out_sub && sub_idx == target_subresource) {
                *out_sub = {cursor, bytes, mw, mh, md, bx, by, tx, ty, tz};
            }
            cursor += bytes;
        }
    }
    if (out_total) *out_total = cursor;
    return cursor != 0;
}

} // namespace engine_ddi::cross_adapter
