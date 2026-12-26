// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of SurfaceLayoutTable (surface-layout.h, engine ABI 1.12, V16, BD-430): equation-to-DESC_0022
// conversion, deduplication, rejection of unsupported equations, LINEAR pattern, layout-to-swizzle mapping,
// CheckSubresourceInfo derivation for 1D/2D/2D-array/3D/mip-tail/LINEAR surfaces, and SimpleSwizzle verification.
#include "surface-layout.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace {
int g_failures = 0;

void check(bool ok, const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", text);
    if (!ok) ++g_failures;
}

// Reference SimpleSwizzle from DirectX-Specs d3d/ResourceHeaps.md (lines 2222-2353) over the real WDK
// D3D12DDI_SWIZZLE_PATTERN_DESC_0022 and D3D12DDI_SUBRESOURCE_INFO structures.
uint64_t simple_swizzle(const D3D12DDI_SWIZZLE_PATTERN_DESC_0022& p, const D3D12DDI_SUBRESOURCE_INFO& sub,
                        uint32_t x_bytes, uint32_t y, uint32_t z) {
    uint32_t block_bits = 0;
    uint32_t count[4]{};
    while (block_bits < 32 && p.InterleavePatternSourceBits[block_bits].Valid) {
        ++count[p.InterleavePatternSourceBits[block_bits].ChannelIndex & 3u];
        ++block_bits;
    }
    const uint32_t source[3] = {x_bytes, y, z};
    const uint32_t pre[3] = {sub.RowBytePreSwizzleOffset, sub.ColumnPreSwizzleOffset, sub.DepthPreSwizzleOffset};
    uint32_t offset_src[3]{};
    uint32_t block_idx[3]{};
    for (int i = 0; i < 3; ++i) {
        offset_src[i] = source[i] + pre[i];
        block_idx[i] = offset_src[i] >> count[i];
    }
    const uint64_t block_size = uint64_t{1} << block_bits;
    const uint64_t block_off = block_size * block_idx[0] + uint64_t{block_idx[1]} * sub.RowStride +
                               uint64_t{block_idx[2]} * sub.DepthStride;
    auto bit_of = [&](const D3D12DDI_SWIZZLE_BIT_ENTRY& e) -> uint32_t {
        return e.Valid ? ((offset_src[e.ChannelIndex & 3u] >> e.SourceBitIndex) & 1u) : 0u;
    };
    uint64_t in_block = 0;
    for (uint32_t b = 0; b < block_bits; ++b) {
        const uint32_t bit = bit_of(p.InterleavePatternSourceBits[b]) ^
                             bit_of(p.InterleavePatternXORSourceBits[b]) ^
                             bit_of(p.InterleavePatternXOR2SourceBits[b]) ^
                             bit_of(p.InterleavePatternXOR3SourceBits[b]) ^
                             bit_of(p.InterleavePatternXOR4SourceBits[b]);
        in_block |= uint64_t{bit} << b;
    }
    in_block ^= p.PostambleXORImmediate;
    return sub.Offset + block_off + in_block;
}

void set_term(BC250_VKD3D_SURFACE_EQUATION& eq, uint32_t term, uint32_t bit, uint8_t ch, uint8_t idx) {
    eq.Terms[term][bit] = {1, ch, idx, 0};
}

// The measured gfx1013 2D 64KB_R_X 4-byte equation (cpu-visible-textures.md section f.1):
//   0:X0 1:X1 2:X2 3:X3 4:Y0 5:Y1 6:Y2 7:X4
//   8:X5^Y3^Z3 9:Y4^X6^Z2 10:Y5^X8^Z1 11:X7^Y6^Z0
//   12:Y3 13:X6 14:Y6 15:X8
BC250_VKD3D_SURFACE_EQUATION gfx1013_64kb_r_x_4b() {
    BC250_VKD3D_SURFACE_EQUATION eq{};
    eq.NumBits = 16;
    const uint8_t interleave[16][2] = {
        {0, 0}, {0, 1}, {0, 2}, {0, 3}, {1, 0}, {1, 1}, {1, 2}, {0, 4},
        {0, 5}, {1, 4}, {1, 5}, {0, 7}, {1, 3}, {0, 6}, {1, 6}, {0, 8},
    };
    for (uint32_t b = 0; b < 16; ++b) set_term(eq, 0, b, interleave[b][0], interleave[b][1]);
    set_term(eq, 1, 8, 1, 3);  set_term(eq, 2, 8, 2, 3);
    set_term(eq, 1, 9, 0, 6);  set_term(eq, 2, 9, 2, 2);
    set_term(eq, 1, 10, 0, 8); set_term(eq, 2, 10, 2, 1);
    set_term(eq, 1, 11, 1, 6); set_term(eq, 2, 11, 2, 0);
    return eq;
}

// A 12-bit 4KB 3D equation (8x8x16x1 = 4 KiB thick block: 2 X, 3 Y, 4 Z, plus X2..X4 = 5 X, 3 Y, 4 Z).
BC250_VKD3D_SURFACE_EQUATION simple_3d_4kb_4b() {
    BC250_VKD3D_SURFACE_EQUATION eq{};
    eq.NumBits = 12;
    const uint8_t interleave[12][2] = {
        {0, 0}, {0, 1}, {0, 2}, {0, 3}, // X0..X3 (16 bytes = 4 elements)
        {1, 0}, {1, 1}, {1, 2},         // Y0..Y2 (8 rows)
        {2, 0}, {2, 1}, {2, 2}, {2, 3}, // Z0..Z3 (16 slices)
        {0, 4},                         // X4 (32 bytes = 8 elements)
    };
    for (uint32_t b = 0; b < 12; ++b) set_term(eq, 0, b, interleave[b][0], interleave[b][1]);
    return eq;
}

uint64_t eval_equation(const BC250_VKD3D_SURFACE_EQUATION& eq, uint32_t x_bytes, uint32_t y, uint32_t z) {
    const uint32_t src[3] = {x_bytes, y, z};
    uint64_t out = 0;
    for (uint32_t b = 0; b < eq.NumBits; ++b) {
        uint32_t bit = 0;
        for (uint32_t c = 0; c < BC250_VKD3D_SURFACE_EQUATION_TERMS; ++c)
            if (eq.Terms[c][b].Valid) bit ^= (src[eq.Terms[c][b].Channel] >> eq.Terms[c][b].Index) & 1u;
        out |= uint64_t{bit} << b;
    }
    return out;
}
} // namespace

int main() {
    using engine_ddi::SurfaceLayoutTable;
    using engine_ddi::kNoSurfaceLayout;

    // 1. Empty table
    {
        SurfaceLayoutTable empty;
        D3D12DDI_TEXTURE_LAYOUT tl = D3D12DDI_TL_UNDEFINED;
        D3D12DDI_SUBRESOURCE_INFO sub{};
        D3D12DDI_SWIZZLE_PATTERN pats[18]{};
        uint8_t transitions[2]{};
        BC250_VKD3D_IMAGE_SURFACE surf{};
        surf.Size = sizeof(surf);
        surf.Revision = BC250_VKD3D_SURFACE_REVISION;
        surf.LevelCount = 1;
        surf.SliceCount = 1;
        surf.ElementBytes = 4;
        check(empty.empty() && empty.layout_count() == 0 && empty.swizzle_count() == 0 &&
                  !empty.has_layout(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0) &&
                  empty.pattern(0) == nullptr && !empty.fill_layout_patterns(0, pats) &&
                  !empty.resolve_planes_layout(&surf, 1, &tl, transitions) && !empty.subresource_info(surf, 0, &sub),
              "empty table has 0 layouts and resolves nothing");
    }

    // 2. Build from equations: deduplication + rejection of invalid/unsupported equations + LINEAR pattern
    BC250_VKD3D_SURFACE_EQUATION eqs[7]{};
    eqs[0] = gfx1013_64kb_r_x_4b();
    eqs[1] = gfx1013_64kb_r_x_4b();                     // duplicate of 0
    eqs[2] = simple_3d_4kb_4b();
    eqs[3] = gfx1013_64kb_r_x_4b();
    eqs[3].Flags = BC250_VKD3D_SURFACE_EQUATION_STACKED_DEPTH_SLICES; // rejected
    eqs[4] = gfx1013_64kb_r_x_4b();
    eqs[4].Terms[1][8] = {1, 3, 0, 0};                  // sample channel 3: rejected
    eqs[5] = gfx1013_64kb_r_x_4b();
    eqs[5].Terms[0][4].Valid = 0;                       // missing interleave term: rejected
    eqs[6].NumBits = 0;                                 // empty: rejected

    SurfaceLayoutTable table;
    check(table.build(eqs, 7), "build succeeds on mixed valid, duplicate and rejected equations");
    // 3 unique patterns (2D tiled 0, 3D thick 1, LINEAR 2); 3 1-plane layouts + 2 2D pairs (0,2) and (2,0) = 5 layouts.
    check(table.layout_count() == 5 && table.swizzle_count() == 3 && table.raw_equation_count() == 7,
          "table has 5 layouts (3 single + 2 planar 2D pairs) and 3 unique patterns, got %u/%u",
          table.layout_count(), table.swizzle_count());
    check(table.has_layout(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0) &&
              table.has_layout(static_cast<D3D12DDI_TEXTURE_LAYOUT>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 + 4)) &&
              !table.has_layout(static_cast<D3D12DDI_TEXTURE_LAYOUT>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 + 5)) &&
              !table.has_layout(D3D12DDI_TL_UNDEFINED) && !table.has_layout(D3D12DDI_TL_ROW_MAJOR),
          "has_layout admits exactly 0x100..0x104");

    // 3. fill_layout_patterns returns 18 valid swizzle pattern IDs per layout (1-plane 0..2, 2-plane 3..4)
    {
        D3D12DDI_SWIZZLE_PATTERN pats[18]{};
        bool all_ok = true;
        for (uint32_t i = 0; i < 3; ++i) {
            if (!table.fill_layout_patterns(i, pats)) all_ok = false;
            const auto expected = static_cast<D3D12DDI_SWIZZLE_PATTERN>(D3D12DDI_SP_DEVICE_DEPENDENT_0 + i);
            for (const auto p : pats)
                if (p != expected) all_ok = false;
        }
        // Layout 3 = (0, 2): plane 0 slots 0..5 -> 0x100, plane 1/2 slots 6..17 -> 0x102.
        if (!table.fill_layout_patterns(3, pats)) all_ok = false;
        for (uint32_t j = 0; j < 6; ++j)
            if (pats[j] != D3D12DDI_SP_DEVICE_DEPENDENT_0) all_ok = false;
        for (uint32_t j = 6; j < 18; ++j)
            if (pats[j] != static_cast<D3D12DDI_SWIZZLE_PATTERN>(D3D12DDI_SP_DEVICE_DEPENDENT_0 + 2)) all_ok = false;
        check(all_ok && !table.fill_layout_patterns(5, pats),
              "fill_layout_patterns fills 1-plane and 2-plane plane-major slots and rejects >= count");
    }

    // 4. One plane: duplicate equations map to the same layout; rejected equations and non-zero TileSwizzle fail
    {
        BC250_VKD3D_IMAGE_SURFACE s{};
        s.Size = sizeof(s);
        s.Revision = BC250_VKD3D_SURFACE_REVISION;
        s.SwizzleMode = 27; // 64KB_R_X
        s.ResourceType = 1; // 2D
        s.ElementBytes = 4;
        s.BlockWidth = 128;
        s.BlockHeight = 128;
        s.BlockSlices = 1;
        s.LevelCount = 1;
        s.SliceCount = 1;
        s.EquationIndex = 0;
        D3D12DDI_TEXTURE_LAYOUT l0 = D3D12DDI_TL_UNDEFINED, l1 = D3D12DDI_TL_UNDEFINED, llin = D3D12DDI_TL_UNDEFINED;
        uint8_t transitions[2]{};
        check(table.resolve_planes_layout(&s, 1, &l0, transitions) && table.has_layout(l0) &&
                  transitions[0] == UINT8_MAX && transitions[1] == UINT8_MAX,
              "equation 0 resolves to a layout of the table without a plane transition");
        s.EquationIndex = 1;
        check(table.resolve_planes_layout(&s, 1, &l1, transitions) && l0 == l1,
              "duplicate equation 1 resolves to the same layout as equation 0");
        s.TileSwizzle = 1;
        check(!table.resolve_planes_layout(&s, 1, &l1, transitions), "non-zero TileSwizzle is refused");
        s.TileSwizzle = 0;
        for (uint32_t bad = 3; bad <= 7; ++bad) {
            s.EquationIndex = bad;
            check(!table.resolve_planes_layout(&s, 1, &l1, transitions), "rejected or out-of-range equation %u is refused", bad);
        }
        s.SwizzleMode = 0;
        s.EquationIndex = BC250_VKD3D_SURFACE_NO_EQUATION;
        check(table.resolve_planes_layout(&s, 1, &llin, transitions) && llin != l0 &&
                  llin == static_cast<D3D12DDI_TEXTURE_LAYOUT>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 + table.linear_layout()),
              "LINEAR surface resolves to the LINEAR layout");
    }

    // 5. SubresourceInfo + SimpleSwizzle: 2D array with mip tail on gfx1013 64KB_R_X
    {
        BC250_VKD3D_IMAGE_SURFACE s{};
        s.Size = sizeof(s);
        s.Revision = BC250_VKD3D_SURFACE_REVISION;
        s.SwizzleMode = 27;
        s.ResourceType = 1; // 2D
        s.ElementBytes = 4;
        s.EquationIndex = 0;
        s.BlockWidth = 128;
        s.BlockHeight = 128;
        s.BlockSlices = 1;
        s.FirstMipInTail = 1;
        s.LevelCount = 2;
        s.SliceCount = 4;
        s.SurfaceOffset = 4096;
        s.SliceSize = 0x50000;
        // Mip 0: 256x256 (2x2 blocks of 128x128), macroBlockOffset 0
        s.Levels[0].MacroBlockOffset = 0;
        s.Levels[0].Pitch = 256;
        s.Levels[0].Height = 256;
        s.Levels[0].Depth = 1;
        // Mip 1 (in tail): macroBlockOffset 0x40000, tail coord (64, 32, 0), pitch 32 (< BlockWidth 128, as in real
        // addrlib mip tails where the level fits inside one swizzle block and RowStride is 0).
        s.Levels[1].MacroBlockOffset = 0x40000;
        s.Levels[1].Pitch = 32;
        s.Levels[1].Height = 32;
        s.Levels[1].Depth = 1;
        s.Levels[1].MipTailOffset = 0x2000;
        s.Levels[1].MipTailX = 64;
        s.Levels[1].MipTailY = 32;
        s.Levels[1].MipTailZ = 0;

        uint32_t pat_idx = kNoSurfaceLayout;
        check(table.resolve_pattern(s, &pat_idx), "2D array resolves to a pattern");
        const D3D12DDI_SWIZZLE_PATTERN_DESC_0022* pat = table.pattern(pat_idx);
        check(pat != nullptr, "pattern pointer valid");

        // Subresource = layer * mips + mip: layer 3, mip 0 -> subresource 6
        D3D12DDI_SUBRESOURCE_INFO sub0{};
        check(table.subresource_info(s, 6, &sub0) &&
                  sub0.Offset == 4096ull + 3ull * 0x50000ull &&
                  sub0.RowStride == (256ull / 128ull) * 65536ull &&
                  sub0.DepthStride == 0 &&
                  sub0.RowBytePreSwizzleOffset == 0 && sub0.ColumnPreSwizzleOffset == 0 &&
                  sub0.DepthPreSwizzleOffset == 3,
              "2D array layer 3 mip 0 subresource info matches formula");
        if (pat) {
            // Check address of (x=133, y=141) on layer 3: block (1, 1) + equation((133*4), 141, 3)
            const uint64_t got = simple_swizzle(*pat, sub0, 133u * 4u, 141u, 0u);
            const uint64_t expected = 4096ull + 3ull * 0x50000ull + 1ull * 65536ull + 1ull * sub0.RowStride +
                                      eval_equation(eqs[0], 133u * 4u, 141u, 3u);
            check(got == expected, "SimpleSwizzle matches equation for 2D array layer 3 mip 0 (%llx vs %llx)",
                  static_cast<unsigned long long>(got), static_cast<unsigned long long>(expected));
        }

        // Layer 2, mip 1 (in mip tail) -> subresource 5
        D3D12DDI_SUBRESOURCE_INFO sub1{};
        check(table.subresource_info(s, 5, &sub1) &&
                  sub1.Offset == 4096ull + 2ull * 0x50000ull + 0x40000ull &&
                  sub1.RowStride == 0ull && sub1.DepthStride == 0 &&
                  sub1.RowBytePreSwizzleOffset == 64u * 4u &&
                  sub1.ColumnPreSwizzleOffset == 32u &&
                  sub1.DepthPreSwizzleOffset == 2u,
              "2D array layer 2 mip 1 (tail, pitch < BlockWidth) subresource info carries tail + layer pre-swizzle");
        if (pat) {
            const uint64_t got = simple_swizzle(*pat, sub1, 5u * 4u, 7u, 0u);
            const uint64_t expected = 4096ull + 2ull * 0x50000ull + 0x40000ull +
                                      eval_equation(eqs[0], (5u + 64u) * 4u, 7u + 32u, 2u);
            check(got == expected, "SimpleSwizzle matches equation for 2D array mip tail (%llx vs %llx)",
                  static_cast<unsigned long long>(got), static_cast<unsigned long long>(expected));
        }

        D3D12DDI_SUBRESOURCE_INFO bad{};
        check(!table.subresource_info(s, 8, &bad), "out-of-range subresource 8 refused");
    }

    // 6. 3D thick block + LINEAR 2D array
    {
        BC250_VKD3D_IMAGE_SURFACE s3d{};
        s3d.Size = sizeof(s3d);
        s3d.Revision = BC250_VKD3D_SURFACE_REVISION;
        s3d.SwizzleMode = 21; // 4KB_S_X
        s3d.ResourceType = 2; // 3D
        s3d.ElementBytes = 4;
        s3d.EquationIndex = 2;
        s3d.BlockWidth = 8;
        s3d.BlockHeight = 8;
        s3d.BlockSlices = 16;
        s3d.FirstMipInTail = 1;
        s3d.LevelCount = 1;
        s3d.SliceCount = 32;
        s3d.SliceSize = 0x2000;
        s3d.Levels[0].MacroBlockOffset = 0;
        s3d.Levels[0].Pitch = 16;
        s3d.Levels[0].Height = 16;
        s3d.Levels[0].Depth = 32;

        uint32_t pat_idx = kNoSurfaceLayout;
        D3D12DDI_SUBRESOURCE_INFO sub{};
        check(table.resolve_pattern(s3d, &pat_idx) && table.subresource_info(s3d, 0, &sub) &&
                  sub.Offset == 0 && sub.RowStride == 2ull * 4096ull && sub.DepthStride == 0x2000ull * 16ull &&
                  sub.DepthPreSwizzleOffset == 0,
              "3D thick block computes DepthStride = SliceSize * BlockSlices");
        if (const auto* pat = table.pattern(pat_idx)) {
            const uint64_t got = simple_swizzle(*pat, sub, 10u * 4u, 9u, 19u);
            // block (1, 1, 1): offset 4096 + 8192 + 0x20000 + eq(10*4, 9, 19)
            const uint64_t expected = 4096ull + sub.RowStride + sub.DepthStride + eval_equation(eqs[2], 10u * 4u, 9u, 19u);
            check(got == expected, "SimpleSwizzle matches 3D thick block (%llx vs %llx)",
                  static_cast<unsigned long long>(got), static_cast<unsigned long long>(expected));
        }

        // LINEAR 2D array
        BC250_VKD3D_IMAGE_SURFACE slin{};
        slin.Size = sizeof(slin);
        slin.Revision = BC250_VKD3D_SURFACE_REVISION;
        slin.SwizzleMode = 0;
        slin.ResourceType = 1;
        slin.ElementBytes = 4;
        slin.EquationIndex = BC250_VKD3D_SURFACE_NO_EQUATION;
        slin.LevelCount = 2;
        slin.SliceCount = 3;
        slin.SliceSize = 0x10000;
        slin.Levels[1].Offset = 0x4000;
        slin.Levels[1].Pitch = 128;
        slin.Levels[1].Height = 32;
        slin.Levels[1].Depth = 1;
        check(table.resolve_pattern(slin, &pat_idx) && table.subresource_info(slin, 5, &sub) &&
                  sub.Offset == 2ull * 0x10000ull + 0x4000ull &&
                  sub.RowStride == 128ull * 4ull && sub.DepthStride == 0 &&
                  !sub.RowBytePreSwizzleOffset && !sub.ColumnPreSwizzleOffset && !sub.DepthPreSwizzleOffset,
              "LINEAR 2D array layer 2 mip 1 subresource info");
        if (const auto* pat = table.pattern(pat_idx)) {
            const uint64_t got = simple_swizzle(*pat, sub, 77u * 4u, 13u, 0u);
            const uint64_t expected = 2ull * 0x10000ull + 0x4000ull + 13ull * 512ull + 77ull * 4ull;
            check(got == expected, "SimpleSwizzle matches LINEAR 2D array (%llx vs %llx)",
                  static_cast<unsigned long long>(got), static_cast<unsigned long long>(expected));
        }
    }

    // 7. Planar 2-plane (NV12/P010/P016) and 3-plane YUV layout resolution and per-plane CheckSubresourceInfo.
    {
        // Two distinct 2D 64KB equations (e.g. 1B Y plane and 2B UV plane).
        BC250_VKD3D_SURFACE_EQUATION eq_y = gfx1013_64kb_r_x_4b();
        BC250_VKD3D_SURFACE_EQUATION eq_uv = gfx1013_64kb_r_x_4b();
        eq_uv.Terms[0][7] = {1, 1, 3, 0};
        eq_uv.Terms[0][12] = {1, 0, 4, 0};
        BC250_VKD3D_SURFACE_EQUATION planar_eqs[2] = {eq_y, eq_uv};

        SurfaceLayoutTable ptab;
        check(ptab.build(planar_eqs, 2) && ptab.swizzle_count() == 3 && ptab.layout_count() == 9,
              "planar table: 3 patterns (Y, UV, LINEAR) -> 9 layouts (3 single + 6 pairs), got %u/%u",
              ptab.layout_count(), ptab.swizzle_count());

        BC250_VKD3D_IMAGE_SURFACE planes[2]{};
        for (int p = 0; p < 2; ++p) {
            planes[p].Size = sizeof(planes[p]);
            planes[p].Revision = BC250_VKD3D_SURFACE_REVISION;
            planes[p].SwizzleMode = 25;
            planes[p].ResourceType = 1;
            planes[p].ElementBytes = p == 0 ? 1u : 2u;
            planes[p].EquationIndex = static_cast<uint32_t>(p);
            planes[p].BlockWidth = p == 0 ? 256u : 256u;
            planes[p].BlockHeight = p == 0 ? 256u : 128u;
            planes[p].BlockSlices = 1;
            planes[p].FirstMipInTail = 1;
            planes[p].LevelCount = 1;
            planes[p].SliceCount = 2;
            planes[p].SliceSize = 0x20000;
            planes[p].SurfaceOffset = p == 0 ? 0ull : 0x40000ull;
            planes[p].Levels[0].MacroBlockOffset = 0;
            planes[p].Levels[0].Pitch = 512;
            planes[p].Levels[0].Height = p == 0 ? 256u : 128u;
            planes[p].Levels[0].Depth = 1;
        }
        D3D12DDI_TEXTURE_LAYOUT resolved = D3D12DDI_TL_UNDEFINED;
        uint8_t transitions[2]{};
        check(ptab.resolve_planes_layout(planes, 2, &resolved, transitions) &&
                  resolved >= static_cast<D3D12DDI_TEXTURE_LAYOUT>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 + 3) &&
                  transitions[0] == 1 && transitions[1] == UINT8_MAX,
              "planar 2-plane (Y, UV) resolves to pair layout 0x%x with PlaneSliceSwizzleTransition={1,255}",
              static_cast<unsigned>(resolved));

        // Verify 1060 pattern table for the resolved pair layout maps slot 0..5 -> 0x100, slot 6..17 -> 0x101.
        D3D12DDI_SWIZZLE_PATTERN slot_pats[18]{};
        const uint32_t pair_idx = static_cast<uint32_t>(resolved) - static_cast<uint32_t>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0);
        bool slots_ok = ptab.fill_layout_patterns(pair_idx, slot_pats);
        for (uint32_t i = 0; i < 6; ++i)
            if (slot_pats[i] != D3D12DDI_SP_DEVICE_DEPENDENT_0) slots_ok = false;
        for (uint32_t i = 6; i < 18; ++i)
            if (slot_pats[i] != static_cast<D3D12DDI_SWIZZLE_PATTERN>(D3D12DDI_SP_DEVICE_DEPENDENT_0 + 1)) slots_ok = false;
        check(slots_ok, "planar pair layout 0x%x maps plane 0 -> pat 0 and plane 1 -> pat 1",
              static_cast<unsigned>(resolved));

        // Subresource indexing: per_plane = 1 mip * 2 slices = 2.
        // sub 0 -> plane 0 slice 0 (Offset 0); sub 1 -> plane 0 slice 1 (Offset 0x20000);
        // sub 2 -> plane 1 slice 0 (Offset 0x40000); sub 3 -> plane 1 slice 1 (Offset 0x60000); sub 4 -> OOB.
        D3D12DDI_SUBRESOURCE_INFO s0{}, s2{}, s3{}, soob{};
        bool oob = false;
        check(ptab.planes_subresource_info(planes, 2, 0, &s0, &oob) && !oob &&
                  s0.Offset == 0 && s0.RowStride == 2ull * 65536ull && s0.DepthPreSwizzleOffset == 0,
              "planar subresource 0 (plane 0 slice 0) offset=0x%llx row=%llu",
              static_cast<unsigned long long>(s0.Offset), static_cast<unsigned long long>(s0.RowStride));
        check(ptab.planes_subresource_info(planes, 2, 2, &s2, &oob) && !oob &&
                  s2.Offset == 0x40000ull && s2.RowStride == 2ull * 65536ull && s2.DepthPreSwizzleOffset == 0,
              "planar subresource 2 (plane 1 slice 0) includes SurfaceOffset 0x%llx",
              static_cast<unsigned long long>(s2.Offset));
        check(ptab.planes_subresource_info(planes, 2, 3, &s3, &oob) && !oob &&
                  s3.Offset == 0x60000ull && s3.RowStride == 2ull * 65536ull && s3.DepthPreSwizzleOffset == 1,
              "planar subresource 3 (plane 1 slice 1) includes SurfaceOffset + SliceSize 0x%llx",
              static_cast<unsigned long long>(s3.Offset));
        check(!ptab.planes_subresource_info(planes, 2, 4, &soob, &oob) && oob,
              "planar subresource 4 (out of range for 2 planes * 2 slices) flags OOB");

        // Same-pattern 2-plane (e.g. both LINEAR) reuses 1-plane layout with transitions {255, 255}.
        BC250_VKD3D_IMAGE_SURFACE lin2[2]{};
        for (int p = 0; p < 2; ++p) {
            lin2[p].Size = sizeof(lin2[p]);
            lin2[p].Revision = BC250_VKD3D_SURFACE_REVISION;
            lin2[p].SwizzleMode = 0;
            lin2[p].ResourceType = 1;
            lin2[p].ElementBytes = p == 0 ? 1u : 2u;
            lin2[p].EquationIndex = BC250_VKD3D_SURFACE_NO_EQUATION;
            lin2[p].LevelCount = 1;
            lin2[p].SliceCount = 1;
            lin2[p].SurfaceOffset = p == 0 ? 0ull : 0x10000ull;
            lin2[p].Levels[0].Pitch = 256;
            lin2[p].Levels[0].Height = p == 0 ? 256u : 128u;
            lin2[p].Levels[0].Depth = 1;
        }
        check(ptab.resolve_planes_layout(lin2, 2, &resolved, transitions) &&
                  resolved == static_cast<D3D12DDI_TEXTURE_LAYOUT>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 + ptab.linear_layout()) &&
                  transitions[0] == UINT8_MAX && transitions[1] == UINT8_MAX,
              "same-pattern 2-plane LINEAR reuses single-plane LINEAR layout with transitions {255,255}");

        // 3-plane shared-chroma (I420-style: Y uses pat 0, U and V both use pat 1) resolves cleanly and maps plane 2.
        BC250_VKD3D_IMAGE_SURFACE yuv3[3]{planes[0], planes[1], planes[1]};
        yuv3[2].SurfaceOffset = 0x80000ull;
        check(ptab.resolve_planes_layout(yuv3, 3, &resolved, transitions) &&
                  transitions[0] == 1 && transitions[1] == UINT8_MAX,
              "3-plane shared-chroma (Y, U, V) resolves with PlaneSliceSwizzleTransition={1,255}");
        D3D12DDI_SUBRESOURCE_INFO s4{};
        check(ptab.planes_subresource_info(yuv3, 3, 4, &s4, &oob) && !oob && s4.Offset == 0x80000ull,
              "3-plane subresource 4 (plane 2 slice 0) offset=0x%llx",
              static_cast<unsigned long long>(s4.Offset));

        // 3-plane with 3 distinct patterns (Y=pat 0, U=pat 1, V=LINEAR) must be refused cleanly.
        BC250_VKD3D_IMAGE_SURFACE yuv3_bad[3]{planes[0], planes[1], lin2[1]};
        yuv3_bad[2].SliceCount = 2;
        check(!ptab.resolve_planes_layout(yuv3_bad, 3, &resolved, transitions),
              "3-plane with 3 distinct patterns refused");

        // Malformed LevelCount > BC250_VKD3D_SURFACE_MAX_LEVELS rejected before per_plane * plane_count multiply.
        BC250_VKD3D_IMAGE_SURFACE bad_mips[2]{planes[0], planes[1]};
        bad_mips[0].LevelCount = UINT32_MAX;
        bad_mips[1].LevelCount = UINT32_MAX;
        bad_mips[0].SliceCount = UINT32_MAX;
        bad_mips[1].SliceCount = UINT32_MAX;
        check(!ptab.planes_subresource_info(bad_mips, 2, 0, &s0, &oob) && !oob,
              "overflow-risk LevelCount > MAX_LEVELS refused cleanly without false OOB");

        // Large multi-GPU table (>64 distinct 2D 64KB patterns): high-index adjacent pair (62, 63) must NOT be starved
        // by kMaxSurfaceLayouts cap, and total layouts stay <= kMaxSurfaceLayouts.
        std::vector<BC250_VKD3D_SURFACE_EQUATION> many(68);
        for (uint32_t i = 0; i < 68; ++i) {
            many[i] = gfx1013_64kb_r_x_4b();
            // Vary XOR bits cleanly on valid channels 0..1 / indices 0..15 to produce 68 distinct 2D 16-bit patterns.
            many[i].Terms[1][10] = {1, static_cast<uint8_t>(i & 1u), static_cast<uint8_t>((i >> 1) & 15u), 0};
            many[i].Terms[1][11] = {1, static_cast<uint8_t>((i >> 5) & 1u), static_cast<uint8_t>(((i >> 1) + 3u) & 15u), 0};
        }
        SurfaceLayoutTable bigtab;
        check(bigtab.build(many.data(), static_cast<uint32_t>(many.size())) &&
                  bigtab.swizzle_count() >= 65 && bigtab.layout_count() <= engine_ddi::kMaxSurfaceLayouts,
              "large 68-pattern table stays bounded (layouts=%u <= %u, swizzles=%u)",
              bigtab.layout_count(), engine_ddi::kMaxSurfaceLayouts, bigtab.swizzle_count());
        BC250_VKD3D_IMAGE_SURFACE hi_pair[2]{planes[0], planes[1]};
        hi_pair[0].EquationIndex = 66;
        hi_pair[1].EquationIndex = 67;
        check(bigtab.resolve_planes_layout(hi_pair, 2, &resolved, transitions) &&
                  transitions[0] == 1 && transitions[1] == UINT8_MAX,
              "high-index adjacent pair (66, 67) is prioritized and never starved by kMaxSurfaceLayouts cap");
    }

    std::printf("surface-layout-test: %s (%d failures)\n", g_failures ? "FAILED" : "PASSED", g_failures);
    return g_failures ? 1 : 0;
}
