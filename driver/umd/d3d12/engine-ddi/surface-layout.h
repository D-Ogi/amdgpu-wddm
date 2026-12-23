/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
// engine-ddi: device-dependent texture layouts and D3D12DDI_SWIZZLE_PATTERN_DESC_0022 patterns built from the
// adapter's address equations (engine ABI 1.12 single-plane and ABI 1.14 planar V16, BD-430).
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <d3d12umddi.h>
#include "bc250_vkd3d_engine.h"
#include <cstdint>
#include <cstring>
#include <vector>

namespace engine_ddi {

inline constexpr uint32_t kNoSurfaceLayout = UINT32_MAX;
inline constexpr uint32_t kMaxSurfaceLayouts = 4096u;

class SurfaceLayoutTable {
public:
    struct LayoutEntry {
        uint32_t plane0;
        uint32_t plane1;
    };

    void clear() noexcept {
        patterns_.clear();
        layouts_.clear();
        equation_to_pattern_.clear();
        linear_layout_ = kNoSurfaceLayout;
        raw_equation_count_ = 0;
    }

    bool copy_from(const SurfaceLayoutTable& other) noexcept {
        try {
            std::vector<D3D12DDI_SWIZZLE_PATTERN_DESC_0022> patterns = other.patterns_;
            std::vector<LayoutEntry> layouts = other.layouts_;
            std::vector<uint32_t> eq_map = other.equation_to_pattern_;
            patterns_ = std::move(patterns);
            layouts_ = std::move(layouts);
            equation_to_pattern_ = std::move(eq_map);
            linear_layout_ = other.linear_layout_;
            raw_equation_count_ = other.raw_equation_count_;
            return true;
        } catch (...) {
            return false;
        }
    }

    static bool equation_to_pattern(const BC250_VKD3D_SURFACE_EQUATION& eq,
                                    D3D12DDI_SWIZZLE_PATTERN_DESC_0022& out) noexcept {
        out = D3D12DDI_SWIZZLE_PATTERN_DESC_0022{};
        if (eq.NumBits == 0 || eq.NumBits > BC250_VKD3D_SURFACE_EQUATION_BITS) return false;
        if (eq.Flags & BC250_VKD3D_SURFACE_EQUATION_STACKED_DEPTH_SLICES) return false;
        D3D12DDI_SWIZZLE_BIT_ENTRY* const rows[BC250_VKD3D_SURFACE_EQUATION_TERMS] = {
            out.InterleavePatternSourceBits,
            out.InterleavePatternXORSourceBits,
            out.InterleavePatternXOR2SourceBits,
            out.InterleavePatternXOR3SourceBits,
            out.InterleavePatternXOR4SourceBits,
        };
        for (uint32_t b = 0; b < eq.NumBits; ++b) {
            if (!eq.Terms[0][b].Valid) {
                out = D3D12DDI_SWIZZLE_PATTERN_DESC_0022{};
                return false;
            }
            for (uint32_t c = 0; c < BC250_VKD3D_SURFACE_EQUATION_TERMS; ++c) {
                const BC250_VKD3D_SURFACE_TERM& t = eq.Terms[c][b];
                if (!t.Valid) continue;
                // Sample channel (3) and bit indices outside 0..31 are excluded from parameterized swizzle.
                if (t.Channel > 2u || t.Index >= 32u) {
                    out = D3D12DDI_SWIZZLE_PATTERN_DESC_0022{};
                    return false;
                }
                rows[c][b].Valid = 1;
                rows[c][b].ChannelIndex = t.Channel;
                rows[c][b].SourceBitIndex = t.Index;
            }
        }
        out.PostambleXORImmediate = 0;
        out.Flags = D3D12DDI_SWIZZLE_PATTERN_FLAGS_NONE;
        return true;
    }

    // LINEAR has no addrlib equation: an 8-bit X block (256 bytes in one row) with RowStride = pitch * bpe
    // produces the exact linear address for every coordinate (DirectX-Specs ResourceHeaps.md).
    static D3D12DDI_SWIZZLE_PATTERN_DESC_0022 linear_pattern() noexcept {
        D3D12DDI_SWIZZLE_PATTERN_DESC_0022 p{};
        for (UINT8 b = 0; b < 8; ++b) {
            p.InterleavePatternSourceBits[b].Valid = 1;
            p.InterleavePatternSourceBits[b].ChannelIndex = 0;
            p.InterleavePatternSourceBits[b].SourceBitIndex = b;
        }
        p.Flags = D3D12DDI_SWIZZLE_PATTERN_FLAGS_NONE;
        return p;
    }

    static uint32_t pattern_block_bits(const D3D12DDI_SWIZZLE_PATTERN_DESC_0022& pat) noexcept {
        uint32_t bits = 0;
        while (bits < 32 && pat.InterleavePatternSourceBits[bits].Valid) ++bits;
        return bits;
    }

    // Planar YUV textures (NV12, P010, P016, etc.) are 2D surfaces; 3D thick patterns (Z in the primary
    // interleave bits) never participate in multi-plane layouts.
    static bool is_2d_pattern(const D3D12DDI_SWIZZLE_PATTERN_DESC_0022& pat) noexcept {
        const uint32_t bits = pattern_block_bits(pat);
        if (bits == 0) return false;
        for (uint32_t b = 0; b < bits; ++b) {
            if (pat.InterleavePatternSourceBits[b].ChannelIndex == 2u) return false;
        }
        return true;
    }

    bool build(const BC250_VKD3D_SURFACE_EQUATION* equations, uint32_t count) noexcept {
        clear();
        if (!count || !equations) return true;
        try {
            equation_to_pattern_.assign(count, kNoSurfaceLayout);
            auto add_unique_pattern = [&](const D3D12DDI_SWIZZLE_PATTERN_DESC_0022& pat) -> uint32_t {
                for (uint32_t j = 0; j < static_cast<uint32_t>(patterns_.size()); ++j) {
                    if (std::memcmp(&patterns_[j], &pat, sizeof(pat)) == 0) return j;
                }
                const uint32_t idx = static_cast<uint32_t>(patterns_.size());
                patterns_.push_back(pat);
                return idx;
            };
            for (uint32_t e = 0; e < count; ++e) {
                D3D12DDI_SWIZZLE_PATTERN_DESC_0022 pat{};
                if (equation_to_pattern(equations[e], pat)) equation_to_pattern_[e] = add_unique_pattern(pat);
            }
            linear_layout_ = add_unique_pattern(linear_pattern());
            raw_equation_count_ = count;

            // 1. Single-plane layouts occupy indices 0..patterns_.size()-1 so 1-plane indices stay stable.
            const uint32_t pat_count = static_cast<uint32_t>(patterns_.size());
            layouts_.reserve(pat_count);
            for (uint32_t i = 0; i < pat_count; ++i) layouts_.push_back({i, i});

            // 2. Append distinct 2-plane (plane0, plane1) layouts for 2D patterns:
            //    Pass 0: near-index same-block-size pairs (|a - b| <= 2), guaranteeing every swizzle mode's
            //            adjacent bpp pairs (e.g. 1B Y + 2B UV, 2B Y + 4B UV) are admitted even on large tables.
            //    Pass 1: remaining same-block-size pairs.
            //    Pass 2: mixed-block-size pairs (e.g. tiled + linear).
            std::vector<uint32_t> pats_2d;
            std::vector<uint32_t> bits_2d;
            for (uint32_t i = 0; i < pat_count; ++i) {
                if (is_2d_pattern(patterns_[i])) {
                    pats_2d.push_back(i);
                    bits_2d.push_back(pattern_block_bits(patterns_[i]));
                }
            }
            for (int pass = 0; pass < 3 && layouts_.size() < kMaxSurfaceLayouts; ++pass) {
                for (size_t a = 0; a < pats_2d.size() && layouts_.size() < kMaxSurfaceLayouts; ++a) {
                    for (size_t b = 0; b < pats_2d.size() && layouts_.size() < kMaxSurfaceLayouts; ++b) {
                        if (a == b) continue;
                        const bool same_bits = (bits_2d[a] == bits_2d[b]);
                        const size_t diff = a > b ? (a - b) : (b - a);
                        const bool near_same = same_bits && diff <= 2;
                        if (pass == 0 && !near_same) continue;
                        if (pass == 1 && (!same_bits || near_same)) continue;
                        if (pass == 2 && same_bits) continue;
                        layouts_.push_back({pats_2d[a], pats_2d[b]});
                    }
                }
            }
            return true;
        } catch (...) {
            clear();
            return false;
        }
    }

    uint32_t layout_count() const noexcept { return static_cast<uint32_t>(layouts_.size()); }
    uint32_t swizzle_count() const noexcept { return static_cast<uint32_t>(patterns_.size()); }
    uint32_t raw_equation_count() const noexcept { return raw_equation_count_; }
    uint32_t linear_layout() const noexcept { return linear_layout_; }
    bool empty() const noexcept { return patterns_.empty(); }

    bool has_layout(D3D12DDI_TEXTURE_LAYOUT layout) const noexcept {
        const uint32_t v = static_cast<uint32_t>(layout);
        const uint32_t base = static_cast<uint32_t>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0);
        return v >= base && (v - base) < layout_count();
    }

    const D3D12DDI_SWIZZLE_PATTERN_DESC_0022* pattern(uint32_t index) const noexcept {
        return index < patterns_.size() ? &patterns_[index] : nullptr;
    }

    // 3x6 plane-major swizzle pattern array (DirectX-Specs ResourceHeaps.md):
    // plane slice 0 -> slots 0..5, plane slice 1 -> slots 6..11, plane slice 2 -> slots 12..17.
    bool fill_layout_patterns(uint32_t layout_index, D3D12DDI_SWIZZLE_PATTERN (&out)[18]) const noexcept {
        if (layout_index >= layouts_.size()) return false;
        const LayoutEntry& entry = layouts_[layout_index];
        const auto sp0 = static_cast<D3D12DDI_SWIZZLE_PATTERN>(
            static_cast<uint32_t>(D3D12DDI_SP_DEVICE_DEPENDENT_0) + entry.plane0);
        const auto sp1 = static_cast<D3D12DDI_SWIZZLE_PATTERN>(
            static_cast<uint32_t>(D3D12DDI_SP_DEVICE_DEPENDENT_0) + entry.plane1);
        for (uint32_t i = 0; i < 6; ++i) out[i] = sp0;
        for (uint32_t i = 6; i < 18; ++i) out[i] = sp1;
        return true;
    }

    bool resolve_pattern(const BC250_VKD3D_IMAGE_SURFACE& surface, uint32_t* out_pattern_index) const noexcept {
        if (empty() || !out_pattern_index) return false;
        // A per-resource pipe/bank XOR cannot be stated in a layout-level DESC_0022 pattern (design f.2).
        if (surface.TileSwizzle != 0) return false;
        if (surface.LevelCount == 0 || surface.LevelCount > BC250_VKD3D_SURFACE_MAX_LEVELS) return false;
        if (surface.SliceCount == 0 || surface.ElementBytes == 0) return false;
        uint32_t idx = kNoSurfaceLayout;
        if (surface.SwizzleMode == 0) {
            idx = linear_layout_;
        } else {
            if (surface.EquationIndex >= equation_to_pattern_.size()) return false;
            if (surface.BlockWidth == 0 || surface.BlockHeight == 0 || surface.BlockSlices == 0) return false;
            idx = equation_to_pattern_[surface.EquationIndex];
        }
        if (idx == kNoSurfaceLayout || idx >= patterns_.size()) return false;
        *out_pattern_index = idx;
        return true;
    }

    bool resolve_layout(const BC250_VKD3D_IMAGE_SURFACE& surface, D3D12DDI_TEXTURE_LAYOUT* out_layout,
                        uint32_t* out_pattern_index = nullptr) const noexcept {
        if (!out_layout) return false;
        uint32_t idx = kNoSurfaceLayout;
        if (!resolve_pattern(surface, &idx)) return false;
        *out_layout = static_cast<D3D12DDI_TEXTURE_LAYOUT>(
            static_cast<uint32_t>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0) + idx);
        if (out_pattern_index) *out_pattern_index = idx;
        return true;
    }

    // Resolves a 1..3 plane surface description to a device-dependent layout index and PlaneSliceSwizzleTransition.
    bool resolve_planes_layout(const BC250_VKD3D_IMAGE_SURFACE* planes, uint32_t plane_count,
                               D3D12DDI_TEXTURE_LAYOUT* out_layout,
                               uint8_t (&out_plane_transitions)[2]) const noexcept {
        out_plane_transitions[0] = UINT8_MAX;
        out_plane_transitions[1] = UINT8_MAX;
        if (empty() || !planes || !out_layout || plane_count == 0 || plane_count > BC250_VKD3D_SURFACE_MAX_PLANES)
            return false;
        uint32_t pats[BC250_VKD3D_SURFACE_MAX_PLANES]{};
        for (uint32_t p = 0; p < plane_count; ++p) {
            if (!resolve_pattern(planes[p], &pats[p])) return false;
        }
        const uint32_t p0 = pats[0];
        if (plane_count == 1u || (plane_count == 2u && pats[1] == p0) ||
            (plane_count == 3u && pats[1] == p0 && pats[2] == p0)) {
            *out_layout = static_cast<D3D12DDI_TEXTURE_LAYOUT>(
                static_cast<uint32_t>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0) + p0);
            return true;
        }
        // Two-plane (pat0, pat1) or three-plane YUV where chroma planes share pat1 == pat2.
        if (plane_count == 3u && pats[1] != pats[2]) return false;
        const uint32_t p1 = pats[1];
        const uint32_t first_pair = static_cast<uint32_t>(patterns_.size());
        for (uint32_t i = first_pair; i < static_cast<uint32_t>(layouts_.size()); ++i) {
            if (layouts_[i].plane0 == p0 && layouts_[i].plane1 == p1) {
                *out_layout = static_cast<D3D12DDI_TEXTURE_LAYOUT>(
                    static_cast<uint32_t>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0) + i);
                out_plane_transitions[0] = 1u;
                out_plane_transitions[1] = UINT8_MAX;
                return true;
            }
        }
        return false;
    }

    bool subresource_info(const BC250_VKD3D_IMAGE_SURFACE& surface, uint32_t subresource,
                          D3D12DDI_SUBRESOURCE_INFO* out) const noexcept {
        if (out) *out = D3D12DDI_SUBRESOURCE_INFO{};
        if (!out || surface.ResourceType > 2u) return false;
        uint32_t pat_idx = kNoSurfaceLayout;
        if (!resolve_pattern(surface, &pat_idx)) return false;

        const bool is_3d = surface.ResourceType == 2u;
        const uint32_t mips = surface.LevelCount;
        const uint32_t array_slices = is_3d ? 1u : surface.SliceCount;
        if (uint64_t{subresource} >= uint64_t{mips} * array_slices) return false;
        const uint32_t mip = subresource % mips;
        const uint32_t layer = subresource / mips;
        const BC250_VKD3D_SURFACE_LEVEL& lv = surface.Levels[mip];

        if (surface.SwizzleMode == 0) {
            out->Offset = surface.SurfaceOffset + lv.Offset + (is_3d ? 0ull : surface.SliceSize * layer);
            out->RowStride = uint64_t{lv.Pitch} * surface.ElementBytes;
            out->DepthStride = is_3d ? surface.SliceSize : 0ull;
            return true;
        }

        const D3D12DDI_SWIZZLE_PATTERN_DESC_0022& pat = patterns_[pat_idx];
        const uint32_t block_bits = pattern_block_bits(pat);
        if (block_bits == 0 || block_bits > BC250_VKD3D_SURFACE_EQUATION_BITS) return false;

        const bool thin = surface.BlockSlices == 1u;
        const bool in_tail = (mip >= surface.FirstMipInTail) || (lv.MipTailOffset != 0u);
        if (!in_tail && (lv.Pitch % surface.BlockWidth) != 0) return false;
        const uint64_t pre_x = in_tail ? uint64_t{lv.MipTailX} * surface.ElementBytes : 0ull;
        const uint64_t pre_y = in_tail ? uint64_t{lv.MipTailY} : 0ull;
        // Thin 2D equations XOR array layer bits into Z0..Z3, so the array layer goes into DepthPreSwizzleOffset.
        const uint64_t pre_z = (in_tail ? uint64_t{lv.MipTailZ} : 0ull) + (is_3d ? 0ull : uint64_t{layer});
        if (pre_x > UINT16_MAX || pre_y > UINT16_MAX || pre_z > UINT16_MAX) return false;

        out->Offset = surface.SurfaceOffset + lv.MacroBlockOffset + (is_3d ? 0ull : surface.SliceSize * layer);
        out->RowStride = (uint64_t{lv.Pitch} / surface.BlockWidth) << block_bits;
        out->DepthStride = is_3d ? (thin ? surface.SliceSize : surface.SliceSize * surface.BlockSlices) : 0ull;
        out->RowBytePreSwizzleOffset = static_cast<uint16_t>(pre_x);
        out->ColumnPreSwizzleOffset = static_cast<uint16_t>(pre_y);
        out->DepthPreSwizzleOffset = static_cast<uint16_t>(pre_z);
        return true;
    }

    // Resolves CheckSubresourceInfo for a 1..3 plane image. Sets *out_oob when subresource >= per_plane * plane_count.
    bool planes_subresource_info(const BC250_VKD3D_IMAGE_SURFACE* planes, uint32_t plane_count, uint32_t subresource,
                                 D3D12DDI_SUBRESOURCE_INFO* out, bool* out_oob = nullptr) const noexcept {
        if (out) *out = D3D12DDI_SUBRESOURCE_INFO{};
        if (out_oob) *out_oob = false;
        if (!out || !planes || plane_count == 0 || plane_count > BC250_VKD3D_SURFACE_MAX_PLANES) return false;
        const uint32_t mips = planes[0].LevelCount;
        const uint32_t slices = planes[0].ResourceType == 2u ? 1u : planes[0].SliceCount;
        if (mips == 0 || mips > BC250_VKD3D_SURFACE_MAX_LEVELS || slices == 0 || planes[0].ResourceType > 2u)
            return false;
        for (uint32_t p = 1; p < plane_count; ++p) {
            const uint32_t p_slices = planes[p].ResourceType == 2u ? 1u : planes[p].SliceCount;
            if (planes[p].ResourceType != planes[0].ResourceType || planes[p].LevelCount != mips ||
                p_slices != slices)
                return false;
        }
        const uint64_t per_plane = uint64_t{mips} * slices;
        if (uint64_t{subresource} >= per_plane * plane_count) {
            if (out_oob) *out_oob = true;
            return false;
        }
        D3D12DDI_TEXTURE_LAYOUT resolved = D3D12DDI_TL_UNDEFINED;
        uint8_t transitions[2]{};
        if (!resolve_planes_layout(planes, plane_count, &resolved, transitions)) return false;
        const uint32_t plane = static_cast<uint32_t>(subresource / per_plane);
        const uint32_t plane_sub = static_cast<uint32_t>(subresource % per_plane);
        return subresource_info(planes[plane], plane_sub, out);
    }

private:
    std::vector<D3D12DDI_SWIZZLE_PATTERN_DESC_0022> patterns_;
    std::vector<LayoutEntry> layouts_;
    std::vector<uint32_t> equation_to_pattern_;
    uint32_t linear_layout_ = kNoSurfaceLayout;
    uint32_t raw_equation_count_ = 0;
};

} // namespace engine_ddi
