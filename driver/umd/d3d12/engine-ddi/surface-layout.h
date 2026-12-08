// SPDX-License-Identifier: MIT
// engine-ddi: device-dependent texture layouts and D3D12DDI_SWIZZLE_PATTERN_DESC_0022 patterns built from the
// adapter's address equations (engine ABI 1.12, V16, BD-430).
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

class SurfaceLayoutTable {
public:
    void clear() noexcept {
        patterns_.clear();
        equation_to_layout_.clear();
        linear_layout_ = kNoSurfaceLayout;
        raw_equation_count_ = 0;
    }

    bool copy_from(const SurfaceLayoutTable& other) noexcept {
        try {
            std::vector<D3D12DDI_SWIZZLE_PATTERN_DESC_0022> patterns = other.patterns_;
            std::vector<uint32_t> eq_map = other.equation_to_layout_;
            patterns_ = std::move(patterns);
            equation_to_layout_ = std::move(eq_map);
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

    bool build(const BC250_VKD3D_SURFACE_EQUATION* equations, uint32_t count) noexcept {
        clear();
        if (!count || !equations) return true;
        try {
            equation_to_layout_.assign(count, kNoSurfaceLayout);
            auto add_unique = [&](const D3D12DDI_SWIZZLE_PATTERN_DESC_0022& pat) -> uint32_t {
                for (uint32_t j = 0; j < static_cast<uint32_t>(patterns_.size()); ++j) {
                    if (std::memcmp(&patterns_[j], &pat, sizeof(pat)) == 0) return j;
                }
                const uint32_t idx = static_cast<uint32_t>(patterns_.size());
                patterns_.push_back(pat);
                return idx;
            };
            for (uint32_t e = 0; e < count; ++e) {
                D3D12DDI_SWIZZLE_PATTERN_DESC_0022 pat{};
                if (equation_to_pattern(equations[e], pat)) equation_to_layout_[e] = add_unique(pat);
            }
            linear_layout_ = add_unique(linear_pattern());
            raw_equation_count_ = count;
            return true;
        } catch (...) {
            clear();
            return false;
        }
    }

    uint32_t layout_count() const noexcept { return static_cast<uint32_t>(patterns_.size()); }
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

    // One layout uses one swizzle pattern across all mips and planes (GFX10 keeps one equation for every mip).
    bool fill_layout_patterns(uint32_t layout_index, D3D12DDI_SWIZZLE_PATTERN (&out)[18]) const noexcept {
        if (layout_index >= patterns_.size()) return false;
        const auto sp = static_cast<D3D12DDI_SWIZZLE_PATTERN>(
            static_cast<uint32_t>(D3D12DDI_SP_DEVICE_DEPENDENT_0) + layout_index);
        for (D3D12DDI_SWIZZLE_PATTERN& entry : out) entry = sp;
        return true;
    }

    bool resolve_layout(const BC250_VKD3D_IMAGE_SURFACE& surface, D3D12DDI_TEXTURE_LAYOUT* out_layout,
                        uint32_t* out_pattern_index = nullptr) const noexcept {
        if (empty() || !out_layout) return false;
        // A per-resource pipe/bank XOR cannot be stated in a layout-level DESC_0022 pattern (design f.2).
        if (surface.TileSwizzle != 0) return false;
        if (surface.LevelCount == 0 || surface.LevelCount > BC250_VKD3D_SURFACE_MAX_LEVELS) return false;
        if (surface.SliceCount == 0 || surface.ElementBytes == 0) return false;
        uint32_t idx = kNoSurfaceLayout;
        if (surface.SwizzleMode == 0) {
            idx = linear_layout_;
        } else {
            if (surface.EquationIndex >= equation_to_layout_.size()) return false;
            if (surface.BlockWidth == 0 || surface.BlockHeight == 0 || surface.BlockSlices == 0) return false;
            idx = equation_to_layout_[surface.EquationIndex];
        }
        if (idx == kNoSurfaceLayout || idx >= patterns_.size()) return false;
        *out_layout = static_cast<D3D12DDI_TEXTURE_LAYOUT>(
            static_cast<uint32_t>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0) + idx);
        if (out_pattern_index) *out_pattern_index = idx;
        return true;
    }

    bool subresource_info(const BC250_VKD3D_IMAGE_SURFACE& surface, uint32_t subresource,
                          D3D12DDI_SUBRESOURCE_INFO* out) const noexcept {
        if (out) *out = D3D12DDI_SUBRESOURCE_INFO{};
        if (!out || surface.ResourceType > 2u) return false;
        D3D12DDI_TEXTURE_LAYOUT layout = D3D12DDI_TL_UNDEFINED;
        uint32_t pat_idx = kNoSurfaceLayout;
        if (!resolve_layout(surface, &layout, &pat_idx)) return false;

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
        uint32_t block_bits = 0;
        while (block_bits < 32 && pat.InterleavePatternSourceBits[block_bits].Valid) ++block_bits;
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

private:
    std::vector<D3D12DDI_SWIZZLE_PATTERN_DESC_0022> patterns_;
    std::vector<uint32_t> equation_to_layout_;
    uint32_t linear_layout_ = kNoSurfaceLayout;
    uint32_t raw_equation_count_ = 0;
};

} // namespace engine_ddi
