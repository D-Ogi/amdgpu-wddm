/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host unit tests for driver/kmd/phoenix_uma_probe_bridge.h.
 * Exercises Legion Go 3 GiB carve-out vs 256 MiB BAR0 and 4 GiB Resizable BAR
 * geometry validation, MMHUB 3.0.1 / NBIO 7.7 MEMSIZE agreement, OS-RAM
 * disjointness, PCIe natural BAR alignment, complete non-reserved probe page
 * selection (excluding IP discovery TMR / RecommendedVramTopReserved, mid-window
 * free gaps, GOP, PSP TMR, mem_scratch, VRAM GART PD, and overlapping MC/PA
 * windows), downward OffsetHi > OffsetMid placement, BAR0 alias rejection,
 * full 3-segment admission, 4-segment BAR0-capped fallback trigger, strict 0/1
 * result flags, tampered plan rejection, and overlap/NULL guards.
 */
#include <stdio.h>
#include <string.h>

#include "phoenix_uma_probe_bridge.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (cond) {                                                           \
            g_pass++;                                                         \
        } else {                                                              \
            g_fail++;                                                         \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (msg));           \
        }                                                                     \
    } while (0)

/* Realistic Legion Go Phoenix geometry:
 *   VramPhysical = 0x3_4000_0000 (13 GiB, fbOffset = 0x340)
 *   VramLength   = 3 GiB (0xC000_0000 = 3072 MiB = 192 * 16 MiB: base=0x008000, top=0x0080BF)
 *   VramMcBase   = 0x80_0000_0000 (base = 0x8000 << 24)
 *   Bar0Physical = 0x7C_0000_0000, Bar0Length = 256 MiB (0x1000_0000) */
static BC250_PHX_UMA_GEO_INPUT make_legion_geo_input(void)
{
    BC250_PHX_UMA_GEO_INPUT in;
    memset(&in, 0, sizeof(in));
    in.MmhubFbOffset = 0x00000340u;
    in.MmhubFbLocationBase = 0x00008000u;
    in.MmhubFbLocationTop = 0x000080BFu;
    in.NbioConfigMemsizeMib = 3072u;
    in.Bar0Physical = 0x0000007C00000000ULL;
    in.Bar0Length = 256ULL * BC250_PHX_UMA_MIB_BYTES;
    return in;
}

static void make_legion_os_ranges(BC250_PHX_UMA_OS_RANGE out[2])
{
    out[0].BaseAddress = 0x0000000000100000ULL;
    out[0].NumberOfBytes = 0x00000000BFF00000ULL;
    out[1].BaseAddress = 0x0000000100000000ULL;
    out[1].NumberOfBytes = 0x0000000240000000ULL; /* ends right at 0x3_4000_0000 */
}

static BC250_PHX_UMA_PROBE_RESULTS make_all_pass_results(const BC250_PHX_UMA_PROBE_PLAN *plan)
{
    BC250_PHX_UMA_PROBE_RESULTS r;
    memset(&r, 0, sizeof(r));
    r.AliasMapOk = 1u;
    r.AliasWcMapOk = 1u;
    r.MidUcMapOk = 1u;
    r.MidWcMapOk = 1u;
    r.MidCpuToGpuOk = 1u;
    r.MidGpuToCpuOk = 1u;
    r.HiUcMapOk = 1u;
    r.HiWcMapOk = 1u;
    r.HiCpuToGpuOk = 1u;
    r.HiGpuToCpuOk = 1u;
    r.AliasReadback = plan->CanaryAlias;
    r.MidCpuToGpuReadback = plan->CanaryCpuToGpu;
    r.MidGpuToCpuReadback = plan->CanaryGpuToCpu;
    r.HiCpuToGpuReadback = plan->CanaryCpuToGpu;
    r.HiGpuToCpuReadback = plan->CanaryGpuToCpu;
    return r;
}

static void test_stage1_geometry_validation(void)
{
    BC250_PHX_UMA_GEO_INPUT in = make_legion_geo_input();
    BC250_PHX_UMA_GEO_INPUT bad;
    BC250_PHX_UMA_OS_RANGE os[2];
    BC250_PHX_UMA_OS_RANGE badOs[2];
    BC250_PHX_UMA_GEOMETRY geo;

    make_legion_os_ranges(os);

    /* NULL, zero count, and overlap guards. */
    CHECK(Bc250PhxUmaValidateGeometry(NULL, os, 2u, &geo) == BC250_PHX_UMA_ERR_NULL, "NULL input rejected");
    CHECK(Bc250PhxUmaValidateGeometry(&in, NULL, 2u, &geo) == BC250_PHX_UMA_ERR_NULL, "NULL os ranges rejected");
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, NULL) == BC250_PHX_UMA_ERR_NULL, "NULL out geo rejected");
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 0u, &geo) == BC250_PHX_UMA_ERR_INVALID, "zero os count rejected");
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, (BC250_PHX_UMA_GEOMETRY *)(void *)&in) ==
              BC250_PHX_UMA_ERR_INVALID,
          "input/out overlap rejected");
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, (BC250_PHX_UMA_GEOMETRY *)(void *)os) ==
              BC250_PHX_UMA_ERR_INVALID,
          "os/out overlap rejected");

    /* Valid Legion Go 3 GiB carve-out passes. */
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK, "valid Legion Go geometry accepted");
    CHECK(geo.Valid == 1u, "geo.Valid == 1");
    CHECK(geo.VramPhysical == 0x0000000340000000ULL, "VramPhysical == 0x3_4000_0000");
    CHECK(geo.VramLength == 3ULL * 1024ULL * BC250_PHX_UMA_MIB_BYTES, "VramLength == 3 GiB");
    CHECK(geo.VramMcBase == 0x0000008000000000ULL, "VramMcBase == 0x80_0000_0000");
    CHECK(geo.Bar0Physical == 0x0000007C00000000ULL && geo.Bar0Length == 256ULL * BC250_PHX_UMA_MIB_BYTES,
          "BAR0 preserved");

    /* High 64-bit host PCI MMIO BAR0 (>= 1ULL << 44) and VramMcBase == 0 with 16 MiB min carve-out accepted. */
    bad = in;
    bad.Bar0Physical = 0x0000380000000000ULL;
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_OK,
          "64-bit PCI MMIO BAR0 >= 44-bit accepted");
    bad = in;
    bad.MmhubFbLocationBase = 0u;
    bad.MmhubFbLocationTop = 0u;
    bad.NbioConfigMemsizeMib = 16u;
    bad.Bar0Length = 16ULL * BC250_PHX_UMA_MIB_BYTES;
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_OK &&
          geo.VramMcBase == 0ULL && geo.VramLength == 16ULL * BC250_PHX_UMA_MIB_BYTES,
          "VramMcBase == 0 with 16 MiB minimum carve-out accepted");

    /* Corrupt MMHUB registers (all-ones bus error, top < base, zero offset). */
    bad = in;
    bad.MmhubFbOffset = 0xFFFFFFFFu;
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_ERR_BAD_FB_REGS && geo.Valid == 0u,
          "0xFFFFFFFF fbOffset rejected and zeroes OutGeo");
    bad = in;
    bad.MmhubFbLocationTop = bad.MmhubFbLocationBase - 1u;
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_ERR_BAD_FB_REGS,
          "fbTop < fbBase rejected");
    bad = in;
    bad.MmhubFbOffset = 0u;
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_ERR_BAD_FB_REGS,
          "zero fbOffset rejected");

    /* NBIO MEMSIZE disagreement and overflow (> 0x00FFFFFFu) rejected. */
    bad = in;
    bad.NbioConfigMemsizeMib = 4096u;
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_ERR_MEMSIZE_MISMATCH,
          "NBIO MEMSIZE mismatch rejected");
    bad = in;
    bad.NbioConfigMemsizeMib = 0u;
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_ERR_MEMSIZE_MISMATCH,
          "zero NBIO MEMSIZE rejected");
    bad = in;
    bad.NbioConfigMemsizeMib = 0xFFFFFFFFu;
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_ERR_MEMSIZE_MISMATCH,
          "overflowing NBIO MEMSIZE rejected");

    /* Invalid BAR0: non-power-of-two, not naturally aligned, Bar0Physical == VramPhysical, partial overlap. */
    bad = in;
    bad.Bar0Length = 300ULL * BC250_PHX_UMA_MIB_BYTES;
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_ERR_BAR0_INVALID,
          "non-power-of-two BAR0 rejected");
    bad = in;
    bad.Bar0Physical += 4096ULL; /* page-aligned, but violates 256 MiB natural BAR alignment */
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_ERR_BAR0_INVALID,
          "BAR0 violating PCIe natural alignment rejected");
    bad = in;
    bad.Bar0Physical = 0x0000000340000000ULL; /* Bar0Physical == VramPhysical would make alias check vacuous */
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_ERR_BAR0_INVALID,
          "Bar0Physical == VramPhysical rejected");
    bad = in;
    bad.Bar0Physical = 0x0000000350000000ULL; /* naturally aligned 256 MiB inside carve-out */
    CHECK(Bc250PhxUmaValidateGeometry(&bad, os, 2u, &geo) == BC250_PHX_UMA_ERR_BAR0_INVALID,
          "BAR0 overlapping carve-out rejected");

    /* OS-RAM overlap with carve-out or BAR0 rejected; zero/wrapping OS entry rejected. */
    make_legion_os_ranges(badOs);
    badOs[1].NumberOfBytes += 4096ULL;
    CHECK(Bc250PhxUmaValidateGeometry(&in, badOs, 2u, &geo) == BC250_PHX_UMA_ERR_OS_RAM_OVERLAP,
          "OS RAM overlapping carve-out rejected");
    make_legion_os_ranges(badOs);
    badOs[1].BaseAddress = in.Bar0Physical + 0x10000ULL;
    badOs[1].NumberOfBytes = 0x10000ULL;
    CHECK(Bc250PhxUmaValidateGeometry(&in, badOs, 2u, &geo) == BC250_PHX_UMA_ERR_OS_RAM_OVERLAP,
          "OS RAM overlapping BAR0 rejected");
    make_legion_os_ranges(badOs);
    badOs[0].NumberOfBytes = 0ULL;
    CHECK(Bc250PhxUmaValidateGeometry(&in, badOs, 2u, &geo) == BC250_PHX_UMA_ERR_INVALID,
          "zero-length OS RAM range rejected");
    make_legion_os_ranges(badOs);
    badOs[0].BaseAddress = (~(uint64_t)0ULL) - 4095ULL;
    badOs[0].NumberOfBytes = 8192ULL;
    CHECK(Bc250PhxUmaValidateGeometry(&in, badOs, 2u, &geo) == BC250_PHX_UMA_ERR_INVALID,
          "wrapping OS RAM range rejected");

    /* GeoSelfValid rejects manually tampered geometry (< 16 MiB, BAR0/VRAM overlap, MC >= 48-bit). */
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK, "fresh valid geo");
    geo.VramLength = 4096ULL;
    CHECK(!Bc250PhxUmaGeoSelfValid(&geo), "GeoSelfValid rejects < 16 MiB VramLength");
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK, "reset geo");
    geo.Bar0Physical = geo.VramPhysical;
    CHECK(!Bc250PhxUmaGeoSelfValid(&geo), "GeoSelfValid rejects BAR0 == VramPhysical");
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK, "reset geo");
    geo.VramMcBase = (1ULL << 48);
    CHECK(!Bc250PhxUmaGeoSelfValid(&geo), "GeoSelfValid rejects 48-bit MC overflow");
}

static void test_stage2_probe_planning_and_reserved_avoidance(void)
{
    BC250_PHX_UMA_GEO_INPUT in = make_legion_geo_input();
    BC250_PHX_UMA_GEO_INPUT smallIn;
    BC250_PHX_UMA_OS_RANGE os[2];
    BC250_PHX_UMA_GEOMETRY geo;
    BC250_PHX_UMA_PROBE_PLAN plan;
    NagiPhxRange reserved[5];
    NagiPhxInventory inv;
    uint64_t usableEnd;

    make_legion_os_ranges(os);
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK, "valid geo");

    /* Realistic reserved ranges including collisions on preferred Lo/Mid/Hi + PSP/discovery TMR tail. */
    reserved[0].start = geo.VramMcBase;
    reserved[0].size = 16ULL * BC250_PHX_UMA_MIB_BYTES;
    reserved[1].start = geo.VramMcBase + BC250_PHX_UMA_PREF_LO_OFFSET;
    reserved[1].size = 2ULL * BC250_PHX_UMA_MIB_BYTES;
    reserved[2].start = geo.VramMcBase + BC250_PHX_UMA_PREF_MID_OFFSET;
    reserved[2].size = 2ULL * BC250_PHX_UMA_MIB_BYTES;
    reserved[3].start = geo.VramMcBase + (geo.VramLength - BC250_PHX_UMA_PREF_HI_MARGIN);
    reserved[3].size = 4ULL * BC250_PHX_UMA_MIB_BYTES;
    reserved[4].start = geo.VramMcBase + (geo.VramLength - 40ULL * BC250_PHX_UMA_MIB_BYTES);
    reserved[4].size = 40ULL * BC250_PHX_UMA_MIB_BYTES;

    CHECK(Bc250PhxUmaPlanProbePages(&geo, reserved, 5u, &plan) == BC250_PHX_UMA_OK, "plan probe pages succeeds");
    usableEnd = geo.VramLength - plan.RecommendedVramTopReserved;
    CHECK(plan.Valid == 1u && plan.RequiresAboveBar0Probe == 1u, "3 GiB > 256 MiB requires above-BAR0 probe");
    CHECK(plan.RecommendedVramTopReserved == 64ULL * BC250_PHX_UMA_MIB_BYTES,
          "RecommendedVramTopReserved covers highest reserved block (64 MiB)");
    CHECK(plan.OffsetLo < geo.Bar0Length && plan.OffsetLo < usableEnd && (plan.OffsetLo & 4095ULL) == 0ULL,
          "OffsetLo inside BAR0, below usableEnd, and aligned");
    CHECK(plan.OffsetLo != BC250_PHX_UMA_PREF_LO_OFFSET, "OffsetLo avoided reserved 240 MiB page");
    CHECK(plan.OffsetMid >= geo.Bar0Length && plan.OffsetMid < plan.OffsetHi, "Bar0Length <= OffsetMid < OffsetHi");
    CHECK(plan.OffsetHi < usableEnd && plan.OffsetHi >= (geo.VramLength - 128ULL * BC250_PHX_UMA_MIB_BYTES),
          "OffsetHi stays in upper VRAM strictly below usableEnd (never collapses to BAR0)");
    CHECK(!Bc250PhxUmaOffsetReserved(&geo, plan.OffsetLo, reserved, 5u) &&
              !Bc250PhxUmaOffsetReserved(&geo, plan.OffsetMid, reserved, 5u) &&
              !Bc250PhxUmaOffsetReserved(&geo, plan.OffsetHi, reserved, 5u),
          "all 3 planned probe pages strictly disjoint from all reserved ranges");
    CHECK(Bc250VramTailCovers(plan.RecommendedVramTopReserved, 32ULL * BC250_PHX_UMA_MIB_BYTES,
                              64ULL * BC250_PHX_UMA_MIB_BYTES) == 1,
          "Bc250VramTailCovers agrees with RecommendedVramTopReserved");

    /* Small carve-out with 0 reserved ranges MUST STILL exclude top 64 KiB IP discovery TMR / 2 MiB tail. */
    smallIn = make_legion_geo_input();
    smallIn.MmhubFbLocationTop = smallIn.MmhubFbLocationBase + 1u; /* 32 MiB */
    smallIn.NbioConfigMemsizeMib = 32u;
    smallIn.Bar0Length = 16ULL * BC250_PHX_UMA_MIB_BYTES;
    CHECK(Bc250PhxUmaValidateGeometry(&smallIn, os, 2u, &geo) == BC250_PHX_UMA_OK, "32 MiB carve-out / 16 MiB BAR0");
    CHECK(Bc250PhxUmaPlanProbePages(&geo, NULL, 0u, &plan) == BC250_PHX_UMA_OK, "plan 32 MiB with 0 reserved");
    CHECK(plan.OffsetHi < (geo.VramLength - plan.RecommendedVramTopReserved) &&
              plan.OffsetHi < (geo.VramLength - BC250_PHX_UMA_MIN_TOP_RESERVED) &&
              plan.OffsetMid < plan.OffsetHi,
          "32 MiB carve-out keeps OffsetHi strictly below 64 KiB TMR and 2 MiB tail");

    /* Mid-window free gap not on 1 MiB boundaries and outside 2 MiB margins MUST still be found. */
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK, "restore 3 GiB geo");
    reserved[0].start = geo.VramMcBase;
    reserved[0].size = (128ULL * BC250_PHX_UMA_MIB_BYTES) + 4096ULL;
    reserved[1].start = geo.VramMcBase + (128ULL * BC250_PHX_UMA_MIB_BYTES) + (512ULL * 1024ULL);
    reserved[1].size = geo.Bar0Length - ((128ULL * BC250_PHX_UMA_MIB_BYTES) + (512ULL * 1024ULL));
    CHECK(Bc250PhxUmaPlanProbePages(&geo, reserved, 2u, &plan) == BC250_PHX_UMA_OK &&
          plan.OffsetLo >= (128ULL * BC250_PHX_UMA_MIB_BYTES) + 4096ULL &&
          plan.OffsetLo < (128ULL * BC250_PHX_UMA_MIB_BYTES) + (512ULL * 1024ULL),
          "complete boundary search finds mid-window non-MiB-aligned free gap");

    /* Range starting below halfVram and extending above halfVram MUST be covered by RecommendedVramTopReserved. */
    reserved[0].start = geo.VramMcBase + (geo.VramLength / 2ULL) - 4096ULL;
    reserved[0].size = 128ULL * BC250_PHX_UMA_MIB_BYTES;
    CHECK(Bc250PhxUmaPlanProbePages(&geo, reserved, 1u, &plan) == BC250_PHX_UMA_OK &&
          plan.RecommendedVramTopReserved >= (geo.VramLength / 2ULL) + 4096ULL &&
          plan.OffsetHi < (geo.VramLength - plan.RecommendedVramTopReserved),
          "reserved range crossing halfVram is fully covered by RecommendedVramTopReserved");

    /* Range starting before VramMcBase and extending into upper VRAM fails closed (covers all VRAM -> NO_FREE_PAGE). */
    reserved[0].start = geo.VramMcBase - 4096ULL;
    reserved[0].size = geo.VramLength + 4096ULL;
    CHECK(Bc250PhxUmaPlanProbePages(&geo, reserved, 1u, &plan) == BC250_PHX_UMA_ERR_NO_FREE_PAGE,
          "range spanning before VramMcBase across full VRAM fails closed");

    /* BAR0-space reserved range at top of 256 MiB carve-out updates RecommendedVramTopReserved. */
    smallIn = make_legion_geo_input();
    smallIn.MmhubFbLocationTop = smallIn.MmhubFbLocationBase + 15u; /* 256 MiB */
    smallIn.NbioConfigMemsizeMib = 256u;
    CHECK(Bc250PhxUmaValidateGeometry(&smallIn, os, 2u, &geo) == BC250_PHX_UMA_OK, "256 MiB geo");
    reserved[0].start = geo.Bar0Physical + (240ULL * BC250_PHX_UMA_MIB_BYTES);
    reserved[0].size = 16ULL * BC250_PHX_UMA_MIB_BYTES;
    CHECK(Bc250PhxUmaPlanProbePages(&geo, reserved, 1u, &plan) == BC250_PHX_UMA_OK &&
          plan.RecommendedVramTopReserved == 16ULL * BC250_PHX_UMA_MIB_BYTES &&
          plan.OffsetLo < (240ULL * BC250_PHX_UMA_MIB_BYTES),
          "BAR0-space high reserved range updates RecommendedVramTopReserved and bounds OffsetLo");

    /* aboveSpan == 4096 (< 2 pages above BAR0) fails closed with ERR_NO_FREE_PAGE. */
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK, "restore 3 GiB geo");
    reserved[0].start = geo.VramMcBase + geo.Bar0Length + 4096ULL;
    reserved[0].size = geo.VramLength - (geo.Bar0Length + 4096ULL);
    CHECK(Bc250PhxUmaPlanProbePages(&geo, reserved, 1u, &plan) == BC250_PHX_UMA_ERR_NO_FREE_PAGE,
          "single free page above BAR0 fails closed (needs distinct OffsetMid < OffsetHi)");

    /* Entire BAR0 reserved -> fails closed with ERR_NO_FREE_PAGE. */
    reserved[0].start = geo.VramMcBase;
    reserved[0].size = geo.Bar0Length;
    CHECK(Bc250PhxUmaPlanProbePages(&geo, reserved, 1u, &plan) == BC250_PHX_UMA_ERR_NO_FREE_PAGE && plan.Valid == 0u,
          "fully reserved BAR0 fails closed with ERR_NO_FREE_PAGE");

    /* Invalid / overflowing reserved range rejected. */
    reserved[0].start = geo.VramMcBase;
    reserved[0].size = 0ULL;
    CHECK(Bc250PhxUmaPlanProbePages(&geo, reserved, 1u, &plan) == BC250_PHX_UMA_ERR_RESERVED_INVALID,
          "zero-size reserved range rejected");
    reserved[0].start = (~(uint64_t)0ULL) - 1023ULL;
    reserved[0].size = 4096ULL;
    CHECK(Bc250PhxUmaPlanProbePages(&geo, reserved, 1u, &plan) == BC250_PHX_UMA_ERR_RESERVED_INVALID,
          "wrapping reserved range rejected");
    CHECK(Bc250PhxUmaPlanProbePages(&geo, reserved, NAGI_PHX_MAX_RESERVED + 1u, &plan) ==
              BC250_PHX_UMA_ERR_RESERVED_INVALID,
          "excess reserved count rejected");
    CHECK(Bc250PhxUmaPlanProbePages(&geo, NULL, 1u, &plan) == BC250_PHX_UMA_ERR_NULL,
          "NULL reserved array with non-zero count rejected");

    /* FromInventory: zero-size defaults (4 KiB), PA->MC VRAM GART PD translation (even when MC overlaps Phys),
     * dummy_page_pa overlap rejection, overlap/excess-count guards. */
    smallIn = make_legion_geo_input();
    smallIn.MmhubFbLocationBase = 0x00000380u; /* MC 0x3_8000_0000 overlaps Phys 0x3_4000_0000 */
    smallIn.MmhubFbLocationTop = 0x00000380u + 191u;
    CHECK(Bc250PhxUmaValidateGeometry(&smallIn, os, 2u, &geo) == BC250_PHX_UMA_OK, "MC-overlapping-Phys geo");
    memset(&inv, 0, sizeof(inv));
    inv.vram_start = geo.VramMcBase;
    inv.vram_size = geo.VramLength;
    inv.vram_base_offset = geo.VramPhysical;
    inv.bar0_fb_start = geo.Bar0Physical;
    inv.bar0_fb_len = geo.Bar0Length;
    inv.reserved_range_count = 1u;
    inv.reserved_ranges[0].start = geo.VramMcBase;
    inv.reserved_ranges[0].size = 16ULL * BC250_PHX_UMA_MIB_BYTES;
    /* Non-zero address with size == 0 defaults to 4 KiB (matching nagi_phx_adapter.c). */
    inv.mem_scratch_gpu_addr = geo.VramMcBase + BC250_PHX_UMA_PREF_LO_OFFSET;
    inv.mem_scratch_size = 0ULL;
    /* VRAM GART PD placed in upper half (offset 2 GiB): PA -> MC translation ensures full tail coverage. */
    inv.gart_pd_in_system = false;
    inv.gart_pd_addr = geo.VramPhysical + (2048ULL * BC250_PHX_UMA_MIB_BYTES);
    inv.gart_pd_size = 0ULL;
    inv.dummy_page_pa = 0x0000000100010000ULL; /* safe OS RAM */
    inv.dummy_page_size = 4096ULL;
    CHECK(Bc250PhxUmaPlanProbePagesFromInventory(&geo, &inv, &plan) == BC250_PHX_UMA_OK &&
          plan.OffsetLo != BC250_PHX_UMA_PREF_LO_OFFSET &&
          plan.RecommendedVramTopReserved >= (1024ULL * BC250_PHX_UMA_MIB_BYTES),
          "FromInventory protects zero-size mem_scratch + translates VRAM GART PD PA->MC for topReserved");

    inv.dummy_page_pa = geo.VramPhysical + 0x20000ULL;
    CHECK(Bc250PhxUmaPlanProbePagesFromInventory(&geo, &inv, &plan) == BC250_PHX_UMA_ERR_RESERVED_INVALID,
          "FromInventory rejects dummy_page_pa overlapping VRAM");
    inv.dummy_page_pa = 0x0000000100010000ULL;
    inv.gart_pd_addr = geo.VramPhysical - 4096ULL;
    CHECK(Bc250PhxUmaPlanProbePagesFromInventory(&geo, &inv, &plan) == BC250_PHX_UMA_ERR_RESERVED_INVALID,
          "FromInventory rejects out-of-VRAM gart_pd_addr");
    inv.gart_pd_addr = 0ULL;
    inv.gart_pd_size = 4096ULL;
    CHECK(Bc250PhxUmaPlanProbePagesFromInventory(&geo, &inv, &plan) == BC250_PHX_UMA_ERR_RESERVED_INVALID,
          "FromInventory rejects zero gart_pd_addr with non-zero size");
    inv.gart_pd_size = 0ULL;
    inv.reserved_range_count = NAGI_PHX_MAX_RESERVED + 1u;
    CHECK(Bc250PhxUmaPlanProbePagesFromInventory(&geo, &inv, &plan) == BC250_PHX_UMA_ERR_RESERVED_INVALID,
          "FromInventory rejects excess reserved_range_count");
    inv.reserved_range_count = 0u;
    CHECK(Bc250PhxUmaPlanProbePagesFromInventory(&geo, &inv, (BC250_PHX_UMA_PROBE_PLAN *)(void *)&inv) ==
              BC250_PHX_UMA_ERR_INVALID,
          "FromInventory rejects Inv/OutPlan overlap");
    inv.vram_size -= 4096ULL;
    CHECK(Bc250PhxUmaPlanProbePagesFromInventory(&geo, &inv, &plan) == BC250_PHX_UMA_ERR_PLAN_MISMATCH,
          "FromInventory rejects vram_size mismatch");
}

static void test_stage3_verdict_and_rebar_paths(void)
{
    BC250_PHX_UMA_GEO_INPUT in = make_legion_geo_input();
    BC250_PHX_UMA_OS_RANGE os[2];
    BC250_PHX_UMA_GEOMETRY geo;
    BC250_PHX_UMA_PROBE_PLAN plan;
    BC250_PHX_UMA_PROBE_PLAN badPlan;
    BC250_PHX_UMA_PROBE_RESULTS res;
    BC250_PHX_UMA_VERDICT verdict;

    make_legion_os_ranges(os);
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK, "valid geo");
    CHECK(Bc250PhxUmaPlanProbePages(&geo, NULL, 0u, &plan) == BC250_PHX_UMA_OK, "plan with 0 reserved ranges");
    CHECK(plan.RecommendedVramTopReserved == BC250_PHX_UMA_TOP_ALIGN_BYTES,
          "0 reserved ranges aligns 64 KiB TMR minimum up to 2 MiB");

    /* 1. All checks pass -> VERDICT_FULL_CARVEOUT_3SEG. */
    res = make_all_pass_results(&plan);
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &plan, &res, &verdict) == BC250_PHX_UMA_OK &&
          verdict.Verdict == BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG &&
          verdict.Admit3Segment == 1u &&
          verdict.Trigger4SegmentFallback == 0u &&
          verdict.WriteCombineVerified == 1u &&
          verdict.FailureMask == 0u &&
          verdict.CpuVisibleVramBytes == geo.VramLength &&
          verdict.TotalVramBytes == geo.VramLength &&
          verdict.VramTopReserved == plan.RecommendedVramTopReserved,
          "all-pass probe admits 3-segment full 3 GiB carve-out");

    /* UC passes but WC fails -> 3-segment admitted with WriteCombineVerified == 0. */
    res = make_all_pass_results(&plan);
    res.HiWcMapOk = 0u;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &plan, &res, &verdict) == BC250_PHX_UMA_OK &&
          verdict.Verdict == BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG &&
          verdict.Admit3Segment == 1u &&
          verdict.WriteCombineVerified == 0u,
          "UC pass with WC fail admits 3-segment with WriteCombineVerified == 0");

    /* Non-boolean (> 1u) result flag rejected fail-closed (no uninitialized/0xFF false positive). */
    res = make_all_pass_results(&plan);
    res.AliasWcMapOk = 0xCCCCCCCCu;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &plan, &res, &verdict) == BC250_PHX_UMA_ERR_INVALID,
          "non-boolean > 1u result flag rejected");

    /* 2. BAR0 alias mismatch or unmapped -> VERDICT_REJECT_ALIAS_MISMATCH. */
    res = make_all_pass_results(&plan);
    res.AliasReadback = 0xFFFFFFFFFFFFFFFFULL;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &plan, &res, &verdict) == BC250_PHX_UMA_OK &&
          verdict.Verdict == BC250_PHX_UMA_VERDICT_REJECT_ALIAS_MISMATCH &&
          verdict.Admit3Segment == 0u &&
          verdict.Trigger4SegmentFallback == 0u &&
          verdict.CpuVisibleVramBytes == 0ULL &&
          (verdict.FailureMask & BC250_PHX_UMA_FAIL_ALIAS_MISMATCH) != 0u,
          "BAR0 alias readback 0xFF..FF rejects VRAM admission");
    res = make_all_pass_results(&plan);
    res.AliasMapOk = 0u;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &plan, &res, &verdict) == BC250_PHX_UMA_OK &&
          verdict.Verdict == BC250_PHX_UMA_VERDICT_REJECT_ALIAS_MISMATCH &&
          (verdict.FailureMask & BC250_PHX_UMA_FAIL_ALIAS_MAP) != 0u,
          "BAR0 alias map failure rejects VRAM admission");

    /* 3. BAR0 alias passes, any above-BAR0 check fails -> VERDICT_BAR0_ONLY_NEEDS_4SEG. */
    res = make_all_pass_results(&plan);
    res.HiGpuToCpuReadback = 0ULL;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &plan, &res, &verdict) == BC250_PHX_UMA_OK &&
          verdict.Verdict == BC250_PHX_UMA_VERDICT_BAR0_ONLY_NEEDS_4SEG &&
          verdict.Admit3Segment == 0u &&
          verdict.Trigger4SegmentFallback == 1u &&
          verdict.CpuVisibleVramBytes == geo.Bar0Length &&
          verdict.FailureMask == BC250_PHX_UMA_FAIL_HI_GPU_TO_CPU,
          "above-BAR0 HiGpuToCpu mismatch triggers 4-segment BAR0-capped fallback");

    res = make_all_pass_results(&plan);
    res.MidUcMapOk = 0u;
    res.MidCpuToGpuOk = 0u;
    res.MidGpuToCpuReadback = 0x1111ULL;
    res.HiUcMapOk = 0u;
    res.HiCpuToGpuReadback = 0xDEADBEEFULL;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &plan, &res, &verdict) == BC250_PHX_UMA_OK &&
          verdict.Verdict == BC250_PHX_UMA_VERDICT_BAR0_ONLY_NEEDS_4SEG &&
          verdict.FailureMask == (BC250_PHX_UMA_FAIL_MID_UC_MAP |
                                  BC250_PHX_UMA_FAIL_MID_CPU_TO_GPU |
                                  BC250_PHX_UMA_FAIL_MID_GPU_TO_CPU |
                                  BC250_PHX_UMA_FAIL_HI_UC_MAP |
                                  BC250_PHX_UMA_FAIL_HI_CPU_TO_GPU),
          "multiple above-BAR0 failure bits recorded accurately");

    /* 4. Tampered Plan fields (Valid, offsets, TopReserved, canaries, RequiresAboveBar0Probe) rejected. */
    res = make_all_pass_results(&plan);
    badPlan = plan;
    badPlan.Valid = 0u;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &badPlan, &res, &verdict) == BC250_PHX_UMA_ERR_INVALID,
          "Plan->Valid == 0 rejected");
    badPlan = plan;
    badPlan.VramLength -= 4096ULL;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &badPlan, &res, &verdict) == BC250_PHX_UMA_ERR_PLAN_MISMATCH,
          "mismatched Plan vs Geo rejected");
    badPlan = plan;
    badPlan.OffsetHi = badPlan.OffsetMid;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &badPlan, &res, &verdict) == BC250_PHX_UMA_ERR_PLAN_MISMATCH,
          "tampered OffsetHi == OffsetMid rejected");
    badPlan = plan;
    badPlan.OffsetLo = geo.Bar0Length;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &badPlan, &res, &verdict) == BC250_PHX_UMA_ERR_PLAN_MISMATCH,
          "tampered OffsetLo >= Bar0Length rejected");
    badPlan = plan;
    badPlan.RecommendedVramTopReserved = geo.VramLength;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &badPlan, &res, &verdict) == BC250_PHX_UMA_ERR_PLAN_MISMATCH,
          "tampered TopReserved >= VramLength rejected");
    badPlan = plan;
    badPlan.CanaryGpuToCpu = badPlan.CanaryCpuToGpu;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &badPlan, &res, &verdict) == BC250_PHX_UMA_ERR_PLAN_MISMATCH,
          "equal CpuToGpu/GpuToCpu canaries rejected");
    badPlan = plan;
    badPlan.CanaryAlias = 0ULL;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &badPlan, &res, &verdict) == BC250_PHX_UMA_ERR_PLAN_MISMATCH,
          "zero CanaryAlias rejected");
    badPlan = plan;
    badPlan.RequiresAboveBar0Probe = 0u;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &badPlan, &res, &verdict) == BC250_PHX_UMA_ERR_PLAN_MISMATCH,
          "mismatched RequiresAboveBar0Probe rejected");
    CHECK(Bc250PhxUmaEvaluateVerdict(NULL, &plan, &res, &verdict) == BC250_PHX_UMA_ERR_NULL, "NULL Geo rejected");
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &plan, &res, (BC250_PHX_UMA_VERDICT *)(void *)&geo) ==
              BC250_PHX_UMA_ERR_INVALID,
          "Geo/Verdict overlap rejected");

    /* 5. Resizable BAR (4 GiB BAR0 > 3 GiB Legion Go UMA carve-out): valid and clamped to 3 GiB. */
    in = make_legion_geo_input();
    in.Bar0Physical = 0x0000007C00000000ULL; /* naturally 4 GiB aligned */
    in.Bar0Length = 4096ULL * BC250_PHX_UMA_MIB_BYTES;
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK &&
          geo.Bar0Length > geo.VramLength,
          "4 GiB ReBAR > 3 GiB Legion Go UMA accepted");
    CHECK(Bc250PhxUmaPlanProbePages(&geo, NULL, 0u, &plan) == BC250_PHX_UMA_OK &&
          plan.RequiresAboveBar0Probe == 0u &&
          plan.OffsetLo < (geo.VramLength - plan.RecommendedVramTopReserved) &&
          plan.OffsetMid == 0ULL && plan.OffsetHi == 0ULL,
          "4 GiB ReBAR clamps OffsetLo strictly below 3 GiB carve-out usableEnd");
    /* Verify OffsetLo clamp even when BAR0 is 4 GiB and carve-out is 128 MiB (< 240 MiB prefLo). */
    in.MmhubFbLocationTop = in.MmhubFbLocationBase + 7u; /* 128 MiB */
    in.NbioConfigMemsizeMib = 128u;
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK &&
          Bc250PhxUmaPlanProbePages(&geo, NULL, 0u, &plan) == BC250_PHX_UMA_OK &&
          plan.OffsetLo < geo.VramLength,
          "4 GiB ReBAR on 128 MiB UMA clamps OffsetLo below 128 MiB");
    memset(&res, 0, sizeof(res));
    res.AliasMapOk = 1u;
    res.AliasWcMapOk = 1u;
    res.AliasReadback = plan.CanaryAlias;
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &plan, &res, &verdict) == BC250_PHX_UMA_OK &&
          verdict.Verdict == BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG &&
          verdict.Admit3Segment == 1u &&
          verdict.CpuVisibleVramBytes == geo.VramLength &&
          verdict.WriteCombineVerified == 1u,
          "ReBAR carve-out <= BAR0 admits 3-segment with CpuVisible == VramLength");
}

static void test_stage3_stale_tmr_hotswap_retry(void)
{
    BC250_PHX_UMA_GEO_INPUT in = make_legion_geo_input();
    BC250_PHX_UMA_GEO_INPUT smallIn;
    BC250_PHX_UMA_OS_RANGE os[2];
    BC250_PHX_UMA_GEOMETRY geo;
    BC250_PHX_UMA_GEOMETRY smallGeo;
    BC250_PHX_UMA_PROBE_PLAN plan;
    BC250_PHX_UMA_PROBE_PLAN retryPlan;
    BC250_PHX_UMA_PROBE_RESULTS res;
    BC250_PHX_UMA_PROBE_RESULTS retryRes;
    BC250_PHX_UMA_VERDICT verdict;
    NagiPhxRange gopRes[1];
    NagiPhxRange fullRes[NAGI_PHX_MAX_RESERVED];
    uint32_t i;

    make_legion_os_ranges(os);
    CHECK(Bc250PhxUmaValidateGeometry(&in, os, 2u, &geo) == BC250_PHX_UMA_OK, "stale-tmr valid 3 GiB geo");
    gopRes[0].start = geo.VramMcBase;
    gopRes[0].size = 16ULL * BC250_PHX_UMA_MIB_BYTES;
    CHECK(Bc250PhxUmaPlanProbePages(&geo, gopRes, 1u, &plan) == BC250_PHX_UMA_OK, "stale-tmr initial plan");
    CHECK(plan.OffsetMid == 0x20000000ULL && plan.OffsetHi == 0xBC000000ULL,
          "Legion Go 3 GiB initial plan probes Mid=0x20000000 and Hi=0xBC000000");

    /* Exact live silicon hot-swap signature: Mid passes, Hi at 0xBC000000 fails with c2g=0, g2c=0xFFFFFFFFFFFFFFFF. */
    res = make_all_pass_results(&plan);
    res.HiCpuToGpuOk = 0u;
    res.HiCpuToGpuReadback = 0ULL;
    res.HiGpuToCpuOk = 0u;
    res.HiGpuToCpuReadback = 0xFFFFFFFFFFFFFFFFULL;

    CHECK(Bc250PhxUmaMatchesStaleTmrSignature(&geo, &plan, &res) == 1,
          "exact hot-swap 0xBC000000 stale-TMR signature detected");

    /* Re-plan with 128 MiB top reservation: OffsetHi moves strictly below 0xB8000000 and TopReserved == 128 MiB. */
    CHECK(Bc250PhxUmaPlanStaleTmrRetry(&geo, gopRes, 1u, &retryPlan) == BC250_PHX_UMA_OK,
          "stale-TMR retry plan succeeds");
    CHECK(retryPlan.Valid == 1u &&
          retryPlan.RequiresAboveBar0Probe == 1u &&
          retryPlan.OffsetLo == plan.OffsetLo &&
          retryPlan.OffsetMid == plan.OffsetMid &&
          retryPlan.RecommendedVramTopReserved == BC250_PHX_UMA_STALE_TMR_TOP_RESERVED &&
          retryPlan.OffsetHi < (geo.VramLength - BC250_PHX_UMA_STALE_TMR_TOP_RESERVED) &&
          retryPlan.OffsetHi > retryPlan.OffsetMid,
          "stale-TMR retry keeps TopReserved=128 MiB and OffsetHi strictly below 0xB8000000");

    /* When retried lower OffsetHi passes (c2g=1, g2c=1, wc=1) -> 3-segment verdict with TopReserved=128 MiB. */
    retryRes = make_all_pass_results(&retryPlan);
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &retryPlan, &retryRes, &verdict) == BC250_PHX_UMA_OK &&
          verdict.Verdict == BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG &&
          verdict.Admit3Segment == 1u &&
          verdict.Trigger4SegmentFallback == 0u &&
          verdict.WriteCombineVerified == 1u &&
          verdict.CpuVisibleVramBytes == geo.VramLength &&
          verdict.VramTopReserved == BC250_PHX_UMA_STALE_TMR_TOP_RESERVED,
          "passing stale-TMR retry admits 3-segment full VRAM with 128 MiB top reservation");

    /* If the retried lower OffsetHi ALSO fails, verdict honestly falls back to 4-segment. */
    retryRes.HiCpuToGpuOk = 0u;
    retryRes.HiCpuToGpuReadback = 0ULL;
    retryRes.HiGpuToCpuOk = 0u;
    retryRes.HiGpuToCpuReadback = 0xFFFFFFFFFFFFFFFFULL;
    CHECK(Bc250PhxUmaMatchesStaleTmrSignature(&geo, &retryPlan, &retryRes) == 0,
          "already-128 MiB retry plan never triggers a second stale-TMR retry");
    CHECK(Bc250PhxUmaEvaluateVerdict(&geo, &retryPlan, &retryRes, &verdict) == BC250_PHX_UMA_OK &&
          verdict.Verdict == BC250_PHX_UMA_VERDICT_BAR0_ONLY_NEEDS_4SEG &&
          verdict.Admit3Segment == 0u &&
          verdict.Trigger4SegmentFallback == 1u &&
          verdict.CpuVisibleVramBytes == geo.Bar0Length,
          "failing stale-TMR retry honestly falls back to 4-segment");

    /* Negative signature checks: non-all-ones CPU readback, failed Mid probe, failed HiUcMap, or < 1 GiB VRAM. */
    res = make_all_pass_results(&plan);
    res.HiCpuToGpuOk = 0u;
    res.HiCpuToGpuReadback = 0ULL;
    res.HiGpuToCpuOk = 0u;
    res.HiGpuToCpuReadback = 0x12345678ULL;
    CHECK(Bc250PhxUmaMatchesStaleTmrSignature(&geo, &plan, &res) == 0,
          "non-0xFF..FF HiGpuToCpuReadback does not match stale-TMR signature");

    res = make_all_pass_results(&plan);
    res.HiCpuToGpuOk = 0u;
    res.HiGpuToCpuOk = 0u;
    res.HiGpuToCpuReadback = 0xFFFFFFFFFFFFFFFFULL;
    res.MidCpuToGpuOk = 0u;
    CHECK(Bc250PhxUmaMatchesStaleTmrSignature(&geo, &plan, &res) == 0,
          "failed Mid probe does not match stale-TMR signature");

    res = make_all_pass_results(&plan);
    res.HiUcMapOk = 0u;
    res.HiCpuToGpuOk = 0u;
    res.HiGpuToCpuOk = 0u;
    res.HiGpuToCpuReadback = 0xFFFFFFFFFFFFFFFFULL;
    CHECK(Bc250PhxUmaMatchesStaleTmrSignature(&geo, &plan, &res) == 0,
          "failed HiUcMap does not match stale-TMR signature");

    smallIn = make_legion_geo_input();
    smallIn.MmhubFbLocationTop = smallIn.MmhubFbLocationBase + 31u; /* 512 MiB < 1 GiB */
    smallIn.NbioConfigMemsizeMib = 512u;
    CHECK(Bc250PhxUmaValidateGeometry(&smallIn, os, 2u, &smallGeo) == BC250_PHX_UMA_OK &&
          Bc250PhxUmaPlanProbePages(&smallGeo, NULL, 0u, &plan) == BC250_PHX_UMA_OK,
          "512 MiB geo and plan valid");
    res = make_all_pass_results(&plan);
    res.HiCpuToGpuOk = 0u;
    res.HiCpuToGpuReadback = 0ULL;
    res.HiGpuToCpuOk = 0u;
    res.HiGpuToCpuReadback = 0xFFFFFFFFFFFFFFFFULL;
    CHECK(Bc250PhxUmaMatchesStaleTmrSignature(&smallGeo, &plan, &res) == 0,
          "< 1 GiB carve-out does not trigger stale-TMR retry");
    CHECK(Bc250PhxUmaPlanStaleTmrRetry(&smallGeo, NULL, 0u, &retryPlan) == BC250_PHX_UMA_ERR_INVALID,
          "PlanStaleTmrRetry rejects < 1 GiB carve-out");

    /* Max NAGI_PHX_MAX_RESERVED ranges + synthetic 128 MiB top range fits cleanly; NULL/overlap rejected. */
    for (i = 0u; i < NAGI_PHX_MAX_RESERVED; i++) {
        fullRes[i].start = geo.VramMcBase + ((uint64_t)i * 65536ULL);
        fullRes[i].size = 4096ULL;
    }
    CHECK(Bc250PhxUmaPlanStaleTmrRetry(&geo, fullRes, NAGI_PHX_MAX_RESERVED, &retryPlan) == BC250_PHX_UMA_OK &&
          retryPlan.RecommendedVramTopReserved == BC250_PHX_UMA_STALE_TMR_TOP_RESERVED,
          "PlanStaleTmrRetry handles full NAGI_PHX_MAX_RESERVED entries + 128 MiB top range");
    CHECK(Bc250PhxUmaPlanStaleTmrRetry(NULL, NULL, 0u, &retryPlan) == BC250_PHX_UMA_ERR_NULL,
          "PlanStaleTmrRetry rejects NULL Geo");
    CHECK(Bc250PhxUmaPlanStaleTmrRetry(&geo, NULL, 1u, &retryPlan) == BC250_PHX_UMA_ERR_NULL,
          "PlanStaleTmrRetry rejects NULL ReservedRanges with non-zero count");
    CHECK(Bc250PhxUmaPlanStaleTmrRetry(&geo, fullRes, NAGI_PHX_MAX_RESERVED + 1u, &retryPlan) ==
              BC250_PHX_UMA_ERR_RESERVED_INVALID,
          "PlanStaleTmrRetry rejects excess ReservedCount");
    CHECK(Bc250PhxUmaPlanStaleTmrRetry(&geo, NULL, 0u, (BC250_PHX_UMA_PROBE_PLAN *)(void *)&geo) ==
              BC250_PHX_UMA_ERR_INVALID,
          "PlanStaleTmrRetry rejects Geo/OutRetryPlan overlap");
    CHECK(Bc250PhxUmaMatchesStaleTmrSignature(NULL, &plan, &res) == 0 &&
          Bc250PhxUmaMatchesStaleTmrSignature(&geo, NULL, &res) == 0 &&
          Bc250PhxUmaMatchesStaleTmrSignature(&geo, &plan, NULL) == 0,
          "MatchesStaleTmrSignature rejects NULL arguments");

    /* Window top-reservation clamping under 44-bit DMA clipping and fallback step-down. */
    {
        const uint64_t vram3g = 3072ULL * BC250_PHX_UMA_MIB_BYTES;
        const uint64_t res128m = BC250_PHX_UMA_STALE_TMR_TOP_RESERVED;
        const uint64_t min2m = 2ULL * BC250_PHX_UMA_MIB_BYTES;
        const uint64_t clip3040m = 3040ULL * BC250_PHX_UMA_MIB_BYTES; /* inside (2944 MiB, 3072 MiB) */
        const uint64_t win512m = 512ULL * BC250_PHX_UMA_MIB_BYTES;
        const uint64_t clip2945m = 2945ULL * BC250_PHX_UMA_MIB_BYTES; /* 1 MiB above 2944 MiB floor */

        CHECK(Bc250PhxUmaComputeWindowTopReserved(vram3g, min2m, vram3g, min2m) == min2m,
              "cold boot full 3 GiB preserves 2 MiB top reservation");
        CHECK(Bc250PhxUmaComputeWindowTopReserved(vram3g, res128m, vram3g, min2m) == res128m,
              "hot-swap stale-TMR full 3 GiB preserves 128 MiB top reservation");
        CHECK(Bc250PhxUmaComputeWindowTopReserved(vram3g, res128m, clip3040m, min2m) ==
                  (96ULL * BC250_PHX_UMA_MIB_BYTES) &&
              (clip3040m - Bc250PhxUmaComputeWindowTopReserved(vram3g, res128m, clip3040m, min2m)) ==
                  (vram3g - res128m),
              "44-bit clip inside (VramLength-128M, VramLength) keeps usable end strictly <= VramLength-128M");
        CHECK(Bc250PhxUmaComputeWindowTopReserved(vram3g, res128m, clip2945m, min2m) == min2m &&
              (clip2945m - Bc250PhxUmaComputeWindowTopReserved(vram3g, res128m, clip2945m, min2m)) <
                  (vram3g - res128m),
              "1 MiB overlap with top-reserved tail honors MinTopReserved (2 MiB)");
        CHECK(Bc250PhxUmaComputeWindowTopReserved(vram3g, res128m, win512m, min2m) == min2m,
              "512 MiB step-down strictly below 2944 MiB floor keeps 2 MiB top reservation");
    }
}

int main(void)
{
    test_stage1_geometry_validation();
    test_stage2_probe_planning_and_reserved_avoidance();
    test_stage3_verdict_and_rebar_paths();
    test_stage3_stale_tmr_hotswap_retry();

    printf("phoenix_uma_probe_bridge_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
