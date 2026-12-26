/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_uma_probe_bridge.h - pure-C, WDK-free Phoenix M4 5-step
 * FB_OFFSET << 24 UMA carve-out CPU-visibility probe contract and 3-segment vs
 * 4-segment verdict evaluator (ADR 0022).
 *
 * Responsibilities enforced fail-closed:
 *   1. Stage 1 (Bc250PhxUmaValidateGeometry): validates MMHUB 3.0.1
 *      MMMC_VM_FB_OFFSET / LOCATION_BASE / LOCATION_TOP via shared
 *      Bc250VramRangeValid() (memory_limits.h), enforces exact agreement with
 *      NBIO 7.7 RCC_CONFIG_MEMSIZE (MiB), validates PCIe naturally-aligned
 *      power-of-two BAR0 strictly disjoint from the DRAM carve-out (supporting
 *      both 256 MiB BAR0 < 3 GiB carve-out and Resizable BAR0 > carve-out),
 *      and enforces strict disjointness of BOTH [VramPhysical, VramLength) and
 *      [Bar0Physical, Bar0Length) from every OS physical RAM range.
 *   2. Stage 2 (Bc250PhxUmaPlanProbePages / FromInventory): computes
 *      RecommendedVramTopReserved across MC, Physical, and BAR0 spaces
 *      (covering all reserved ranges intersecting the upper half of VRAM and
 *      the hardware 64 KiB IP discovery TMR), clamps all probe windows strictly
 *      below usableEnd = VramLength - RecommendedVramTopReserved, and selects
 *      4 KiB-aligned probe pages (OffsetLo < min(Bar0Length, usableEnd), and
 *      Bar0Length <= OffsetMid < OffsetHi < usableEnd whenever VramLength >
 *      Bar0Length) with complete O(N^2) boundary search so mid-window free gaps
 *      are never missed and OffsetHi always probes upper VRAM.
 *   3. Stage 3 (Bc250PhxUmaEvaluateVerdict): re-validates Geo, Plan offsets,
 *      VramTopReserved, distinct non-trivial canaries, and strict 0/1 result
 *      booleans, then produces an explicit fail-closed admission verdict:
 *        - VERDICT_FULL_CARVEOUT_3SEG (3-segment full carve-out visibility)
 *        - VERDICT_BAR0_ONLY_NEEDS_4SEG (4-segment BAR0-capped fallback trigger)
 *        - VERDICT_REJECT_ALIAS_MISMATCH (refuse VRAM admission)
 */
#ifndef BC250_PHOENIX_UMA_PROBE_BRIDGE_H
#define BC250_PHOENIX_UMA_PROBE_BRIDGE_H

#include <stddef.h>
#include "memory_limits.h"

/* Isolate amdgpu.h's `#define bool bc250_shim_bool` around nagi_phoenix_api.h in both
 * MSVC and clang-cl (kernel and user mode) C translation units so both include orders
 * with bc250_gfx.h compile cleanly with identical 1-byte _Bool ABI and zero C2371/
 * C4005/-Wmacro-redefined warnings. */
#if !defined(__cplusplus)
#if defined(bool) && !defined(__bool_true_false_are_defined)
#define BC250_PHX_UMA_RESTORE_BOOL_MACRO 1
#pragma push_macro("bool")
#pragma push_macro("true")
#pragma push_macro("false")
#undef bool
#undef true
#undef false
#endif
#endif

#include "../phoenix/include/nagi_phoenix_api.h"

#if !defined(__cplusplus)
#if defined(BC250_PHX_UMA_RESTORE_BOOL_MACRO)
#pragma pop_macro("false")
#pragma pop_macro("true")
#pragma pop_macro("bool")
#undef BC250_PHX_UMA_RESTORE_BOOL_MACRO
#elif !defined(bool)
#define bool bool
#endif
#endif

#if defined(__cplusplus)
extern "C" {
#endif

#if defined(_MSC_VER)
#define BC250_PHX_UMA_INLINE static __inline
#else
#define BC250_PHX_UMA_INLINE static inline
#endif

/* Page / alignment / probe constants. */
#define BC250_PHX_UMA_PAGE_BYTES       4096ULL
#define BC250_PHX_UMA_MIB_BYTES        (1024ULL * 1024ULL)
#define BC250_PHX_UMA_MMHUB_UNIT_BYTES (16ULL * BC250_PHX_UMA_MIB_BYTES)
#define BC250_PHX_UMA_MC_ADDR_LIMIT    (1ULL << 48)
#define BC250_PHX_UMA_TOP_ALIGN_BYTES  (2ULL * BC250_PHX_UMA_MIB_BYTES)
#define BC250_PHX_UMA_MIN_TOP_RESERVED (64ULL * 1024ULL) /* 64 KiB IP discovery TMR */
#define BC250_PHX_UMA_PREF_LO_OFFSET   (240ULL * BC250_PHX_UMA_MIB_BYTES)
#define BC250_PHX_UMA_PREF_MID_OFFSET  (512ULL * BC250_PHX_UMA_MIB_BYTES)
#define BC250_PHX_UMA_PREF_HI_MARGIN   (64ULL * BC250_PHX_UMA_MIB_BYTES)
#define BC250_PHX_UMA_STALE_TMR_MIN_VRAM     (1024ULL * BC250_PHX_UMA_MIB_BYTES) /* 1 GiB */
#define BC250_PHX_UMA_STALE_TMR_TOP_RESERVED (128ULL * BC250_PHX_UMA_MIB_BYTES)  /* 128 MiB */
#define BC250_PHX_UMA_MAX_EXTRA_RANGES (NAGI_PHX_MAX_RESERVED + 2u)

/* Non-zero, non-all-ones, mutually distinct 64-bit canary patterns. */
#define BC250_PHX_UMA_CANARY_ALIAS      0x5AC3A53C96E11E69ULL
#define BC250_PHX_UMA_CANARY_CPU_TO_GPU 0xA53C5AC31E6996E1ULL
#define BC250_PHX_UMA_CANARY_GPU_TO_CPU 0x3C5AA5C3691EE196ULL

/* Return codes (0 = success, negative = fail-closed refusal). */
#define BC250_PHX_UMA_OK                    0
#define BC250_PHX_UMA_ERR_NULL             -1
#define BC250_PHX_UMA_ERR_INVALID          -2
#define BC250_PHX_UMA_ERR_BAD_FB_REGS      -3
#define BC250_PHX_UMA_ERR_MEMSIZE_MISMATCH -4
#define BC250_PHX_UMA_ERR_BAR0_INVALID     -5
#define BC250_PHX_UMA_ERR_OS_RAM_OVERLAP   -6
#define BC250_PHX_UMA_ERR_RESERVED_INVALID -7
#define BC250_PHX_UMA_ERR_NO_FREE_PAGE     -8
#define BC250_PHX_UMA_ERR_PLAN_MISMATCH    -9

/* Admission verdicts produced by Bc250PhxUmaEvaluateVerdict(). */
#define BC250_PHX_UMA_VERDICT_REJECT_ALIAS_MISMATCH 0u
#define BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG    1u
#define BC250_PHX_UMA_VERDICT_BAR0_ONLY_NEEDS_4SEG  2u

/* Verdict failure-reason bitmask. */
#define BC250_PHX_UMA_FAIL_ALIAS_MAP      (1u << 0)
#define BC250_PHX_UMA_FAIL_ALIAS_MISMATCH (1u << 1)
#define BC250_PHX_UMA_FAIL_MID_UC_MAP     (1u << 2)
#define BC250_PHX_UMA_FAIL_MID_CPU_TO_GPU (1u << 3)
#define BC250_PHX_UMA_FAIL_MID_GPU_TO_CPU (1u << 4)
#define BC250_PHX_UMA_FAIL_HI_UC_MAP      (1u << 5)
#define BC250_PHX_UMA_FAIL_HI_CPU_TO_GPU  (1u << 6)
#define BC250_PHX_UMA_FAIL_HI_GPU_TO_CPU  (1u << 7)

typedef struct _BC250_PHX_UMA_OS_RANGE {
    uint64_t BaseAddress;
    uint64_t NumberOfBytes;
} BC250_PHX_UMA_OS_RANGE;

typedef struct _BC250_PHX_UMA_GEO_INPUT {
    uint32_t MmhubFbOffset;
    uint32_t MmhubFbLocationBase;
    uint32_t MmhubFbLocationTop;
    uint32_t NbioConfigMemsizeMib;
    uint64_t Bar0Physical;
    uint64_t Bar0Length;
} BC250_PHX_UMA_GEO_INPUT;

typedef struct _BC250_PHX_UMA_GEOMETRY {
    uint64_t VramPhysical;
    uint64_t VramLength;
    uint64_t VramMcBase;
    uint64_t Bar0Physical;
    uint64_t Bar0Length;
    uint32_t Valid;
    uint32_t Reserved;
} BC250_PHX_UMA_GEOMETRY;

typedef struct _BC250_PHX_UMA_PROBE_PLAN {
    uint64_t VramPhysical;
    uint64_t VramLength;
    uint64_t VramMcBase;
    uint64_t Bar0Physical;
    uint64_t Bar0Length;
    uint64_t OffsetLo;
    uint64_t OffsetMid;
    uint64_t OffsetHi;
    uint64_t RecommendedVramTopReserved;
    uint64_t CanaryAlias;
    uint64_t CanaryCpuToGpu;
    uint64_t CanaryGpuToCpu;
    uint32_t RequiresAboveBar0Probe;
    uint32_t Valid;
} BC250_PHX_UMA_PROBE_PLAN;

typedef struct _BC250_PHX_UMA_PROBE_RESULTS {
    uint32_t AliasMapOk;
    uint32_t AliasWcMapOk;
    uint32_t MidUcMapOk;
    uint32_t MidWcMapOk;
    uint32_t MidCpuToGpuOk;
    uint32_t MidGpuToCpuOk;
    uint32_t HiUcMapOk;
    uint32_t HiWcMapOk;
    uint32_t HiCpuToGpuOk;
    uint32_t HiGpuToCpuOk;
    uint64_t AliasReadback;
    uint64_t MidCpuToGpuReadback;
    uint64_t MidGpuToCpuReadback;
    uint64_t HiCpuToGpuReadback;
    uint64_t HiGpuToCpuReadback;
} BC250_PHX_UMA_PROBE_RESULTS;

typedef struct _BC250_PHX_UMA_VERDICT {
    uint32_t Verdict;
    uint32_t Admit3Segment;
    uint32_t Trigger4SegmentFallback;
    uint32_t WriteCombineVerified;
    uint32_t FailureMask;
    uint32_t Reserved;
    uint64_t CpuVisibleVramBytes;
    uint64_t TotalVramBytes;
    uint64_t VramTopReserved;
} BC250_PHX_UMA_VERDICT;

BC250_PHX_UMA_INLINE void
Bc250PhxUmaZeroBytes(void *Ptr, size_t Len)
{
    unsigned char *p = (unsigned char *)Ptr;
    size_t i;

    if (p == 0) {
        return;
    }
    for (i = 0u; i < Len; ++i) {
        p[i] = 0u;
    }
}

BC250_PHX_UMA_INLINE int
Bc250PhxUmaPtrRangesOverlap(const void *A, size_t LenA, const void *B, size_t LenB)
{
    size_t aStart;
    size_t bStart;

    if (A == 0 || B == 0 || LenA == 0u || LenB == 0u) {
        return 0;
    }
    aStart = (size_t)A;
    bStart = (size_t)B;
    if (LenA > ((~(size_t)0u) - aStart) || LenB > ((~(size_t)0u) - bStart)) {
        return 1;
    }
    if (aStart <= bStart) {
        return ((bStart - aStart) < LenA) ? 1 : 0;
    }
    return ((aStart - bStart) < LenB) ? 1 : 0;
}

/* Overflow-safe [StartA, StartA + LenA) vs [StartB, StartB + LenB) overlap check.
 * Treats any wrapping interval as overlapping (fail-closed). */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaU64RangesOverlap(uint64_t StartA, uint64_t LenA, uint64_t StartB, uint64_t LenB)
{
    if (LenA == 0ULL || LenB == 0ULL) {
        return 0;
    }
    if (LenA > ((~(uint64_t)0ULL) - StartA) || LenB > ((~(uint64_t)0ULL) - StartB)) {
        return 1;
    }
    if (StartA <= StartB) {
        return ((StartB - StartA) < LenA) ? 1 : 0;
    }
    return ((StartA - StartB) < LenB) ? 1 : 0;
}

BC250_PHX_UMA_INLINE int
Bc250PhxUmaIsPowerOfTwo(uint64_t Val)
{
    return (Val != 0ULL && (Val & (Val - 1ULL)) == 0ULL) ? 1 : 0;
}

/* Effective BAR0 coverage clamped to the carve-out size (handles Resizable BAR
 * where power-of-two Bar0Length exceeds non-power-of-two 3 GiB / 6 GiB UMA). */
BC250_PHX_UMA_INLINE uint64_t
Bc250PhxUmaEffectiveBar0Length(const BC250_PHX_UMA_GEOMETRY *Geo)
{
    return (Geo->Bar0Length < Geo->VramLength) ? Geo->Bar0Length : Geo->VramLength;
}

BC250_PHX_UMA_INLINE int
Bc250PhxUmaGeoSelfValid(const BC250_PHX_UMA_GEOMETRY *Geo)
{
    if (Geo == 0 || Geo->Valid != 1u) {
        return 0;
    }
    if (Geo->VramPhysical == 0ULL || Geo->VramLength < BC250_PHX_UMA_MMHUB_UNIT_BYTES ||
        Geo->Bar0Physical == 0ULL || Geo->Bar0Length < BC250_PHX_UMA_PAGE_BYTES)
    {
        return 0;
    }
    /* MMHUB 3.0.1 FB registers express 16 MiB units. */
    if (((Geo->VramPhysical | Geo->VramLength | Geo->VramMcBase) &
         (BC250_PHX_UMA_MMHUB_UNIT_BYTES - 1ULL)) != 0ULL)
    {
        return 0;
    }
    /* PCIe BAR0 must be page-aligned, power-of-two, naturally aligned, and non-wrapping. */
    if (!Bc250PhxUmaIsPowerOfTwo(Geo->Bar0Length) ||
        (Geo->Bar0Physical & (Geo->Bar0Length - 1ULL)) != 0ULL ||
        Geo->Bar0Length > ((~(uint64_t)0ULL) - Geo->Bar0Physical))
    {
        return 0;
    }
    /* 44-bit GMC physical ceiling and 48-bit GMC MC ceiling. */
    if (Geo->VramPhysical >= BC250_VRAM_HW_ADDR_LIMIT ||
        Geo->VramLength > (BC250_VRAM_HW_ADDR_LIMIT - Geo->VramPhysical) ||
        Geo->VramMcBase >= BC250_PHX_UMA_MC_ADDR_LIMIT ||
        Geo->VramLength > (BC250_PHX_UMA_MC_ADDR_LIMIT - Geo->VramMcBase))
    {
        return 0;
    }
    /* BAR0 PCI MMIO window must be strictly disjoint from the DRAM carve-out so
     * Step 2 alias verification cannot collapse into a vacuous self-read. */
    if (Bc250PhxUmaU64RangesOverlap(Geo->Bar0Physical, Geo->Bar0Length,
                                    Geo->VramPhysical, Geo->VramLength))
    {
        return 0;
    }
    return 1;
}

/* Stage 1: validate MMHUB 3.0.1 FB registers, NBIO 7.7 MEMSIZE agreement, BAR0
 * geometry, and strict OS-RAM disjointness before any CPU probe mapping. */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaValidateGeometry(const BC250_PHX_UMA_GEO_INPUT *Input,
                            const BC250_PHX_UMA_OS_RANGE *OsMemRanges,
                            uint32_t OsMemCount,
                            BC250_PHX_UMA_GEOMETRY *OutGeo)
{
    unsigned long long vramLen = 0ULL;
    unsigned long long vramPhys = 0ULL;
    unsigned long long vramMc = 0ULL;
    uint64_t memsizeBytes;
    uint32_t i;

    if (Input == 0 || OsMemRanges == 0 || OutGeo == 0) {
        return BC250_PHX_UMA_ERR_NULL;
    }
    if (OsMemCount == 0u || (size_t)OsMemCount > ((~(size_t)0u) / sizeof(BC250_PHX_UMA_OS_RANGE))) {
        return BC250_PHX_UMA_ERR_INVALID;
    }
    if (Bc250PhxUmaPtrRangesOverlap(Input, sizeof(*Input), OutGeo, sizeof(*OutGeo)) ||
        Bc250PhxUmaPtrRangesOverlap(OsMemRanges, (size_t)OsMemCount * sizeof(BC250_PHX_UMA_OS_RANGE),
                                    OutGeo, sizeof(*OutGeo)))
    {
        return BC250_PHX_UMA_ERR_INVALID;
    }

    Bc250PhxUmaZeroBytes(OutGeo, sizeof(*OutGeo));

    if (!Bc250VramRangeValid((unsigned long)Input->MmhubFbOffset,
                             (unsigned long)Input->MmhubFbLocationBase,
                             (unsigned long)Input->MmhubFbLocationTop,
                             &vramLen,
                             &vramPhys,
                             &vramMc))
    {
        return BC250_PHX_UMA_ERR_BAD_FB_REGS;
    }

    /* NBIO 7.7 RCC_CONFIG_MEMSIZE is in MiB (<< 20). Enforce exact agreement with MMHUB. */
    if (Input->NbioConfigMemsizeMib == 0u || Input->NbioConfigMemsizeMib > 0x00FFFFFFu) {
        return BC250_PHX_UMA_ERR_MEMSIZE_MISMATCH;
    }
    memsizeBytes = ((uint64_t)Input->NbioConfigMemsizeMib) << 20;
    if ((uint64_t)vramLen != memsizeBytes) {
        return BC250_PHX_UMA_ERR_MEMSIZE_MISMATCH;
    }

    /* Validate PCIe BAR0: non-zero, >= 4 KiB, power-of-two, naturally aligned,
     * non-wrapping, and strictly disjoint from the DRAM carve-out. Power-of-two
     * Bar0Length > VramLength (e.g. 4 GiB ReBAR on 3 GiB UMA) is valid and
     * clamped to VramLength in Stage 2/3. */
    if (Input->Bar0Physical == 0ULL ||
        Input->Bar0Length < BC250_PHX_UMA_PAGE_BYTES ||
        !Bc250PhxUmaIsPowerOfTwo(Input->Bar0Length) ||
        (Input->Bar0Physical & (Input->Bar0Length - 1ULL)) != 0ULL ||
        Input->Bar0Length > ((~(uint64_t)0ULL) - Input->Bar0Physical))
    {
        return BC250_PHX_UMA_ERR_BAR0_INVALID;
    }
    if (Bc250PhxUmaU64RangesOverlap(Input->Bar0Physical, Input->Bar0Length,
                                    (uint64_t)vramPhys, (uint64_t)vramLen))
    {
        return BC250_PHX_UMA_ERR_BAR0_INVALID;
    }

    /* Enforce strict OS physical RAM disjointness for both carve-out and BAR0. */
    for (i = 0u; i < OsMemCount; ++i) {
        uint64_t osBase = OsMemRanges[i].BaseAddress;
        uint64_t osLen = OsMemRanges[i].NumberOfBytes;
        if (osLen == 0ULL || osLen > ((~(uint64_t)0ULL) - osBase)) {
            return BC250_PHX_UMA_ERR_INVALID;
        }
        if (Bc250PhxUmaU64RangesOverlap((uint64_t)vramPhys, (uint64_t)vramLen, osBase, osLen) ||
            Bc250PhxUmaU64RangesOverlap(Input->Bar0Physical, Input->Bar0Length, osBase, osLen))
        {
            return BC250_PHX_UMA_ERR_OS_RAM_OVERLAP;
        }
    }

    OutGeo->VramPhysical = (uint64_t)vramPhys;
    OutGeo->VramLength = (uint64_t)vramLen;
    OutGeo->VramMcBase = (uint64_t)vramMc;
    OutGeo->Bar0Physical = Input->Bar0Physical;
    OutGeo->Bar0Length = Input->Bar0Length;
    OutGeo->Valid = 1u;
    OutGeo->Reserved = 0u;
    return BC250_PHX_UMA_OK;
}

/* Compute intersection of [RStart, RStart + RSize) with window [WinBase, WinBase + WinLen),
 * returning relative offsets [*OutRelStart, *OutRelEnd) inside [0, WinLen). */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaIntersectWindow(uint64_t WinBase,
                           uint64_t WinLen,
                           uint64_t RStart,
                           uint64_t RSize,
                           uint64_t *OutRelStart,
                           uint64_t *OutRelEnd)
{
    uint64_t winEnd;
    uint64_t rEnd;
    uint64_t ovStart;
    uint64_t ovEnd;

    if (WinLen == 0ULL || RSize == 0ULL ||
        WinLen > ((~(uint64_t)0ULL) - WinBase) ||
        RSize > ((~(uint64_t)0ULL) - RStart))
    {
        return 0;
    }
    winEnd = WinBase + WinLen;
    rEnd = RStart + RSize;
    ovStart = (RStart > WinBase) ? RStart : WinBase;
    ovEnd = (rEnd < winEnd) ? rEnd : winEnd;
    if (ovStart >= ovEnd) {
        return 0;
    }
    *OutRelStart = ovStart - WinBase;
    *OutRelEnd = ovEnd - WinBase;
    return 1;
}

/* Check whether a 4 KiB probe page at VRAM Offset conflicts with any reserved range
 * (checked in GPU MC space, carve-out physical space, and effective BAR0 space). */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaOffsetReserved(const BC250_PHX_UMA_GEOMETRY *Geo,
                          uint64_t Offset,
                          const NagiPhxRange *ReservedRanges,
                          uint32_t ReservedCount)
{
    uint64_t effBar0Len = Bc250PhxUmaEffectiveBar0Length(Geo);
    uint64_t mcAddr = Geo->VramMcBase + Offset;
    uint64_t physAddr = Geo->VramPhysical + Offset;
    int inBar0 = (Offset < effBar0Len) ? 1 : 0;
    uint64_t bar0Addr = inBar0 ? (Geo->Bar0Physical + Offset) : 0ULL;
    uint32_t i;

    for (i = 0u; i < ReservedCount; ++i) {
        uint64_t rStart = ReservedRanges[i].start;
        uint64_t rSize = ReservedRanges[i].size;
        if (Bc250PhxUmaU64RangesOverlap(mcAddr, BC250_PHX_UMA_PAGE_BYTES, rStart, rSize) ||
            Bc250PhxUmaU64RangesOverlap(physAddr, BC250_PHX_UMA_PAGE_BYTES, rStart, rSize) ||
            (inBar0 && Bc250PhxUmaU64RangesOverlap(bar0Addr, BC250_PHX_UMA_PAGE_BYTES, rStart, rSize)))
        {
            return 1;
        }
    }
    return 0;
}

/* Test a single aligned candidate against [WindowStart, WindowEnd - 4 KiB] and reserved ranges. */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaCandidateFree(const BC250_PHX_UMA_GEOMETRY *Geo,
                         uint64_t WindowStart,
                         uint64_t WindowEnd,
                         uint64_t Cand,
                         const NagiPhxRange *ReservedRanges,
                         uint32_t ReservedCount)
{
    if (WindowEnd <= WindowStart || (WindowEnd - WindowStart) < BC250_PHX_UMA_PAGE_BYTES) {
        return 0;
    }
    if (Cand < WindowStart || Cand > (WindowEnd - BC250_PHX_UMA_PAGE_BYTES)) {
        return 0;
    }
    if ((Cand & (BC250_PHX_UMA_PAGE_BYTES - 1ULL)) != 0ULL) {
        return 0;
    }
    return !Bc250PhxUmaOffsetReserved(Geo, Cand, ReservedRanges, ReservedCount);
}

/* Complete deterministic O(N^2) search for a non-reserved 4 KiB probe page inside
 * [WindowStart, WindowEnd).
 *   - SearchDown == 0: tries Preferred, then chooses the lowest free page
 *     (checking WindowStart, coarse 1 MiB grid, and the aligned page immediately
 *     before/after every reserved interval projected across MC/Phys/BAR0).
 *   - SearchDown != 0: tries Preferred, then chooses the highest free page
 *     (checking WindowEnd - 4 KiB, downward 1 MiB grid, and the aligned page
 *     immediately before/after every reserved interval).
 * Because any non-empty free gap in a union of N intervals has an endpoint at
 * WindowStart, WindowEnd - 4 KiB, or adjacent to some interval endpoint, this
 * search is mathematically complete for arbitrary window sizes and N <= 18. */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaPickProbeOffset(const BC250_PHX_UMA_GEOMETRY *Geo,
                           uint64_t WindowStart,
                           uint64_t WindowEnd,
                           uint64_t Preferred,
                           int SearchDown,
                           const NagiPhxRange *ReservedRanges,
                           uint32_t ReservedCount,
                           uint64_t *OutOffset)
{
    uint64_t lastValid;
    uint64_t effBar0Len;
    uint64_t best = 0ULL;
    int found = 0;
    uint32_t i;
    uint32_t space;

    if (WindowEnd <= WindowStart || (WindowEnd - WindowStart) < BC250_PHX_UMA_PAGE_BYTES) {
        return 0;
    }
    lastValid = WindowEnd - BC250_PHX_UMA_PAGE_BYTES;

    /* 1. Try Preferred first. */
    if (Bc250PhxUmaCandidateFree(Geo, WindowStart, WindowEnd, Preferred, ReservedRanges, ReservedCount)) {
        *OutOffset = Preferred;
        return 1;
    }

    /* 2. Try primary boundary endpoint (WindowEnd - 4 KiB for SearchDown, WindowStart otherwise). */
    if (SearchDown != 0) {
        if (Bc250PhxUmaCandidateFree(Geo, WindowStart, WindowEnd, lastValid, ReservedRanges, ReservedCount)) {
            *OutOffset = lastValid;
            return 1;
        }
    } else {
        if (Bc250PhxUmaCandidateFree(Geo, WindowStart, WindowEnd, WindowStart, ReservedRanges, ReservedCount)) {
            *OutOffset = WindowStart;
            return 1;
        }
    }

    /* 3. Exact interval-boundary sweep across all 3 address spaces (guarantees completeness). */
    effBar0Len = Bc250PhxUmaEffectiveBar0Length(Geo);
    for (i = 0u; i < ReservedCount; ++i) {
        for (space = 0u; space < 3u; ++space) {
            uint64_t winBase = (space == 0u) ? Geo->VramMcBase
                                             : ((space == 1u) ? Geo->VramPhysical : Geo->Bar0Physical);
            uint64_t winLen = (space == 2u) ? effBar0Len : Geo->VramLength;
            uint64_t relStart = 0ULL;
            uint64_t relEnd = 0ULL;

            if (!Bc250PhxUmaIntersectWindow(winBase, winLen,
                                            ReservedRanges[i].start, ReservedRanges[i].size,
                                            &relStart, &relEnd))
            {
                continue;
            }
            /* Aligned page strictly before relStart. */
            if (relStart >= BC250_PHX_UMA_PAGE_BYTES) {
                uint64_t before = (relStart & ~(BC250_PHX_UMA_PAGE_BYTES - 1ULL));
                if (before == relStart) {
                    before -= BC250_PHX_UMA_PAGE_BYTES;
                } else if (before >= BC250_PHX_UMA_PAGE_BYTES) {
                    before -= BC250_PHX_UMA_PAGE_BYTES;
                }
                if (Bc250PhxUmaCandidateFree(Geo, WindowStart, WindowEnd, before, ReservedRanges, ReservedCount)) {
                    if (!found || (SearchDown != 0 ? (before > best) : (before < best))) {
                        best = before;
                        found = 1;
                    }
                }
            }
            /* Aligned page at or immediately after relEnd. */
            {
                uint64_t after = (relEnd + (BC250_PHX_UMA_PAGE_BYTES - 1ULL)) &
                                 ~(BC250_PHX_UMA_PAGE_BYTES - 1ULL);
                if (after >= relEnd &&
                    Bc250PhxUmaCandidateFree(Geo, WindowStart, WindowEnd, after, ReservedRanges, ReservedCount))
                {
                    if (!found || (SearchDown != 0 ? (after > best) : (after < best))) {
                        best = after;
                        found = 1;
                    }
                }
            }
        }
    }

    /* 4. Check opposite boundary endpoint as final fallback. */
    {
        uint64_t alt = (SearchDown != 0) ? WindowStart : lastValid;
        if (Bc250PhxUmaCandidateFree(Geo, WindowStart, WindowEnd, alt, ReservedRanges, ReservedCount)) {
            if (!found || (SearchDown != 0 ? (alt > best) : (alt < best))) {
                best = alt;
                found = 1;
            }
        }
    }

    if (found) {
        *OutOffset = best;
        return 1;
    }
    return 0;
}

/* Internal core planner supporting up to BC250_PHX_UMA_MAX_EXTRA_RANGES entries. */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaPlanProbePagesCore(const BC250_PHX_UMA_GEOMETRY *Geo,
                              const NagiPhxRange *ReservedRanges,
                              uint32_t ReservedCount,
                              uint32_t MaxAllowedRanges,
                              BC250_PHX_UMA_PROBE_PLAN *OutPlan)
{
    uint64_t effBar0Len;
    uint64_t topReserved = BC250_PHX_UMA_MIN_TOP_RESERVED;
    uint64_t halfVram;
    uint64_t usableEnd;
    uint64_t loWindowEnd;
    uint64_t prefLo;
    uint64_t offLo = 0ULL;
    uint64_t offMid = 0ULL;
    uint64_t offHi = 0ULL;
    uint32_t i;
    uint32_t space;

    if (Geo == 0 || OutPlan == 0) {
        return BC250_PHX_UMA_ERR_NULL;
    }
    if (ReservedCount > 0u && ReservedRanges == 0) {
        return BC250_PHX_UMA_ERR_NULL;
    }
    if (ReservedCount > MaxAllowedRanges) {
        return BC250_PHX_UMA_ERR_RESERVED_INVALID;
    }
    if (Bc250PhxUmaPtrRangesOverlap(Geo, sizeof(*Geo), OutPlan, sizeof(*OutPlan)) ||
        (ReservedCount > 0u &&
         Bc250PhxUmaPtrRangesOverlap(ReservedRanges, (size_t)ReservedCount * sizeof(NagiPhxRange),
                                     OutPlan, sizeof(*OutPlan))))
    {
        return BC250_PHX_UMA_ERR_INVALID;
    }

    Bc250PhxUmaZeroBytes(OutPlan, sizeof(*OutPlan));

    if (!Bc250PhxUmaGeoSelfValid(Geo)) {
        return BC250_PHX_UMA_ERR_INVALID;
    }

    effBar0Len = Bc250PhxUmaEffectiveBar0Length(Geo);
    halfVram = Geo->VramLength / 2ULL;

    /* Validate every reserved range upfront and accumulate high-end VramTopReserved
     * independently across MC, Physical, and BAR0 spaces (never skipping overlapping
     * spaces and covering any interval that reaches into [halfVram, VramLength)). */
    for (i = 0u; i < ReservedCount; ++i) {
        uint64_t rStart = ReservedRanges[i].start;
        uint64_t rSize = ReservedRanges[i].size;

        if (rSize == 0ULL || rSize > ((~(uint64_t)0ULL) - rStart)) {
            return BC250_PHX_UMA_ERR_RESERVED_INVALID;
        }
        for (space = 0u; space < 3u; ++space) {
            uint64_t winBase = (space == 0u) ? Geo->VramMcBase
                                             : ((space == 1u) ? Geo->VramPhysical : Geo->Bar0Physical);
            uint64_t winLen = (space == 2u) ? effBar0Len : Geo->VramLength;
            uint64_t relStart = 0ULL;
            uint64_t relEnd = 0ULL;

            if (Bc250PhxUmaIntersectWindow(winBase, winLen, rStart, rSize, &relStart, &relEnd) &&
                relEnd > halfVram)
            {
                uint64_t neededTail = Geo->VramLength - (relStart & ~(BC250_PHX_UMA_PAGE_BYTES - 1ULL));
                if (neededTail > topReserved) {
                    topReserved = neededTail;
                }
            }
        }
    }

    /* Align RecommendedVramTopReserved up to 2 MiB when doing so stays strictly below
     * VramLength (preserving at least one usable page). */
    if (topReserved < Geo->VramLength) {
        uint64_t rem = topReserved % BC250_PHX_UMA_TOP_ALIGN_BYTES;
        if (rem != 0ULL &&
            (BC250_PHX_UMA_TOP_ALIGN_BYTES - rem) < (Geo->VramLength - topReserved))
        {
            topReserved += (BC250_PHX_UMA_TOP_ALIGN_BYTES - rem);
        }
    }
    if (topReserved >= Geo->VramLength) {
        return BC250_PHX_UMA_ERR_NO_FREE_PAGE;
    }

    /* Clamp ALL probe page windows strictly below usableEnd = VramLength - topReserved
     * so canary writes can never touch the 64 KiB IP discovery TMR or reserved tail. */
    usableEnd = Geo->VramLength - topReserved;
    loWindowEnd = (effBar0Len < usableEnd) ? effBar0Len : usableEnd;
    if (loWindowEnd < BC250_PHX_UMA_PAGE_BYTES) {
        return BC250_PHX_UMA_ERR_NO_FREE_PAGE;
    }

    prefLo = (loWindowEnd > BC250_PHX_UMA_PREF_LO_OFFSET)
                 ? BC250_PHX_UMA_PREF_LO_OFFSET
                 : (loWindowEnd - BC250_PHX_UMA_PAGE_BYTES);
    if (!Bc250PhxUmaPickProbeOffset(Geo, 0ULL, loWindowEnd, prefLo, 0,
                                    ReservedRanges, ReservedCount, &offLo))
    {
        return BC250_PHX_UMA_ERR_NO_FREE_PAGE;
    }

    if (Geo->VramLength > Geo->Bar0Length) {
        uint64_t aboveStart = Geo->Bar0Length;
        uint64_t aboveEnd = usableEnd;
        uint64_t prefHi;
        uint64_t prefMid;

        if (aboveEnd <= aboveStart || (aboveEnd - aboveStart) < (2ULL * BC250_PHX_UMA_PAGE_BYTES)) {
            return BC250_PHX_UMA_ERR_NO_FREE_PAGE;
        }

        /* Pick OffsetHi FIRST searching downward from upper VRAM inside
         * [aboveStart + 4 KiB, aboveEnd), then pick OffsetMid searching upward
         * inside [aboveStart, OffsetHi). Guarantees Bar0Length <= OffsetMid < OffsetHi < usableEnd
         * and maximizes upper-VRAM probe coverage. */
        prefHi = (Geo->VramLength > (aboveStart + BC250_PHX_UMA_PREF_HI_MARGIN) &&
                  (Geo->VramLength - BC250_PHX_UMA_PREF_HI_MARGIN) < aboveEnd)
                     ? (Geo->VramLength - BC250_PHX_UMA_PREF_HI_MARGIN)
                     : (aboveEnd - BC250_PHX_UMA_PAGE_BYTES);
        if (!Bc250PhxUmaPickProbeOffset(Geo, aboveStart + BC250_PHX_UMA_PAGE_BYTES, aboveEnd,
                                        prefHi, 1, ReservedRanges, ReservedCount, &offHi))
        {
            return BC250_PHX_UMA_ERR_NO_FREE_PAGE;
        }

        prefMid = (BC250_PHX_UMA_PREF_MID_OFFSET >= aboveStart &&
                   BC250_PHX_UMA_PREF_MID_OFFSET < offHi)
                      ? BC250_PHX_UMA_PREF_MID_OFFSET
                      : ((aboveStart + ((offHi - aboveStart) / 2ULL)) &
                         ~(BC250_PHX_UMA_PAGE_BYTES - 1ULL));
        if (!Bc250PhxUmaPickProbeOffset(Geo, aboveStart, offHi,
                                        prefMid, 0, ReservedRanges, ReservedCount, &offMid))
        {
            return BC250_PHX_UMA_ERR_NO_FREE_PAGE;
        }
        if (offHi <= offMid) {
            return BC250_PHX_UMA_ERR_NO_FREE_PAGE;
        }
        OutPlan->RequiresAboveBar0Probe = 1u;
        OutPlan->OffsetMid = offMid;
        OutPlan->OffsetHi = offHi;
    } else {
        OutPlan->RequiresAboveBar0Probe = 0u;
        OutPlan->OffsetMid = 0ULL;
        OutPlan->OffsetHi = 0ULL;
    }

    OutPlan->VramPhysical = Geo->VramPhysical;
    OutPlan->VramLength = Geo->VramLength;
    OutPlan->VramMcBase = Geo->VramMcBase;
    OutPlan->Bar0Physical = Geo->Bar0Physical;
    OutPlan->Bar0Length = Geo->Bar0Length;
    OutPlan->OffsetLo = offLo;
    OutPlan->RecommendedVramTopReserved = topReserved;
    OutPlan->CanaryAlias = BC250_PHX_UMA_CANARY_ALIAS;
    OutPlan->CanaryCpuToGpu = BC250_PHX_UMA_CANARY_CPU_TO_GPU;
    OutPlan->CanaryGpuToCpu = BC250_PHX_UMA_CANARY_GPU_TO_CPU;
    OutPlan->Valid = 1u;
    return BC250_PHX_UMA_OK;
}

/* Stage 2: plan non-reserved probe pages from explicit NagiPhxRange[] list. */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaPlanProbePages(const BC250_PHX_UMA_GEOMETRY *Geo,
                          const NagiPhxRange *ReservedRanges,
                          uint32_t ReservedCount,
                          BC250_PHX_UMA_PROBE_PLAN *OutPlan)
{
    return Bc250PhxUmaPlanProbePagesCore(Geo, ReservedRanges, ReservedCount,
                                         NAGI_PHX_MAX_RESERVED, OutPlan);
}

/* Stage 2 convenience helper: verify NagiPhxInventory matches Geo, check
 * dummy_page_pa / system gart_pd_addr disjointness from VRAM and BAR0, and
 * exclude reserved_ranges[] plus mem_scratch and VRAM-resident GART PD
 * (defaulting size 0 to 4 KiB when address is non-zero, matching nagi_phx_adapter.c). */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaPlanProbePagesFromInventory(const BC250_PHX_UMA_GEOMETRY *Geo,
                                       const NagiPhxInventory *Inv,
                                       BC250_PHX_UMA_PROBE_PLAN *OutPlan)
{
    NagiPhxRange combined[BC250_PHX_UMA_MAX_EXTRA_RANGES];
    uint32_t count = 0u;
    uint32_t i;

    if (Geo == 0 || Inv == 0 || OutPlan == 0) {
        return BC250_PHX_UMA_ERR_NULL;
    }
    if (Bc250PhxUmaPtrRangesOverlap(Geo, sizeof(*Geo), OutPlan, sizeof(*OutPlan)) ||
        Bc250PhxUmaPtrRangesOverlap(Inv, sizeof(*Inv), OutPlan, sizeof(*OutPlan)))
    {
        return BC250_PHX_UMA_ERR_INVALID;
    }
    Bc250PhxUmaZeroBytes(OutPlan, sizeof(*OutPlan));
    if (!Bc250PhxUmaGeoSelfValid(Geo)) {
        return BC250_PHX_UMA_ERR_INVALID;
    }
    if (Inv->vram_start != Geo->VramMcBase ||
        Inv->vram_size != Geo->VramLength ||
        Inv->vram_base_offset != Geo->VramPhysical ||
        Inv->bar0_fb_start != Geo->Bar0Physical ||
        Inv->bar0_fb_len != Geo->Bar0Length)
    {
        return BC250_PHX_UMA_ERR_PLAN_MISMATCH;
    }
    if (Inv->reserved_range_count > NAGI_PHX_MAX_RESERVED) {
        return BC250_PHX_UMA_ERR_RESERVED_INVALID;
    }

    /* Validate dummy_page_pa (host system page must not overlap VRAM or BAR0). */
    if (Inv->dummy_page_pa == 0ULL && Inv->dummy_page_size > 0ULL) {
        return BC250_PHX_UMA_ERR_RESERVED_INVALID;
    }
    if (Inv->dummy_page_pa != 0ULL) {
        uint64_t dummyLen = (Inv->dummy_page_size > 0ULL) ? Inv->dummy_page_size : BC250_PHX_UMA_PAGE_BYTES;
        if (dummyLen > ((~(uint64_t)0ULL) - Inv->dummy_page_pa) ||
            Bc250PhxUmaU64RangesOverlap(Inv->dummy_page_pa, dummyLen, Geo->VramPhysical, Geo->VramLength) ||
            Bc250PhxUmaU64RangesOverlap(Inv->dummy_page_pa, dummyLen, Geo->Bar0Physical, Geo->Bar0Length))
        {
            return BC250_PHX_UMA_ERR_RESERVED_INVALID;
        }
    }

    for (i = 0u; i < Inv->reserved_range_count; ++i) {
        combined[count++] = Inv->reserved_ranges[i];
    }

    /* mem_scratch_gpu_addr lives in GPU MC VRAM space; size 0 defaults to 4 KiB. */
    if (Inv->mem_scratch_gpu_addr == 0ULL && Inv->mem_scratch_size > 0ULL) {
        return BC250_PHX_UMA_ERR_RESERVED_INVALID;
    }
    if (Inv->mem_scratch_gpu_addr != 0ULL) {
        uint64_t scratchLen = (Inv->mem_scratch_size > 0ULL) ? Inv->mem_scratch_size : BC250_PHX_UMA_PAGE_BYTES;
        if (scratchLen > ((~(uint64_t)0ULL) - Inv->mem_scratch_gpu_addr) ||
            Inv->mem_scratch_gpu_addr < Geo->VramMcBase ||
            (Inv->mem_scratch_gpu_addr - Geo->VramMcBase) >= Geo->VramLength ||
            scratchLen > (Geo->VramLength - (Inv->mem_scratch_gpu_addr - Geo->VramMcBase)))
        {
            return BC250_PHX_UMA_ERR_RESERVED_INVALID;
        }
        combined[count].start = Inv->mem_scratch_gpu_addr;
        combined[count].size = scratchLen;
        ++count;
    }

    /* gart_pd_addr: if in system memory, must be disjoint from VRAM/BAR0; if in VRAM,
     * must lie inside [VramPhysical, VramPhysical + VramLength) and is translated PA -> MC. */
    if (Inv->gart_pd_addr == 0ULL && Inv->gart_pd_size > 0ULL) {
        return BC250_PHX_UMA_ERR_RESERVED_INVALID;
    }
    if (Inv->gart_pd_addr != 0ULL) {
        uint64_t pdLen = (Inv->gart_pd_size > 0ULL) ? Inv->gart_pd_size : BC250_PHX_UMA_PAGE_BYTES;
        if (pdLen > ((~(uint64_t)0ULL) - Inv->gart_pd_addr)) {
            return BC250_PHX_UMA_ERR_RESERVED_INVALID;
        }
        if (Inv->gart_pd_in_system) {
            if (Bc250PhxUmaU64RangesOverlap(Inv->gart_pd_addr, pdLen, Geo->VramPhysical, Geo->VramLength) ||
                Bc250PhxUmaU64RangesOverlap(Inv->gart_pd_addr, pdLen, Geo->Bar0Physical, Geo->Bar0Length))
            {
                return BC250_PHX_UMA_ERR_RESERVED_INVALID;
            }
        } else {
            uint64_t relOff;
            if (Inv->gart_pd_addr < Geo->VramPhysical ||
                (Inv->gart_pd_addr - Geo->VramPhysical) >= Geo->VramLength ||
                pdLen > (Geo->VramLength - (Inv->gart_pd_addr - Geo->VramPhysical)))
            {
                return BC250_PHX_UMA_ERR_RESERVED_INVALID;
            }
            relOff = Inv->gart_pd_addr - Geo->VramPhysical;
            combined[count].start = Geo->VramMcBase + relOff;
            combined[count].size = pdLen;
            ++count;
        }
    }

    return Bc250PhxUmaPlanProbePagesCore(Geo, combined, count,
                                         BC250_PHX_UMA_MAX_EXTRA_RANGES, OutPlan);
}

/* Stage 3: evaluate observed BAR0 alias and above-BAR0 CPU<->SDMA probe outcomes
 * into an explicit 3-segment admission vs 4-segment fallback vs reject verdict. */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaEvaluateVerdict(const BC250_PHX_UMA_GEOMETRY *Geo,
                           const BC250_PHX_UMA_PROBE_PLAN *Plan,
                           const BC250_PHX_UMA_PROBE_RESULTS *Results,
                           BC250_PHX_UMA_VERDICT *OutVerdict)
{
    uint64_t effBar0Len;
    uint64_t usableEnd;
    uint32_t failMask = 0u;

    if (Geo == 0 || Plan == 0 || Results == 0 || OutVerdict == 0) {
        return BC250_PHX_UMA_ERR_NULL;
    }
    if (Bc250PhxUmaPtrRangesOverlap(Geo, sizeof(*Geo), OutVerdict, sizeof(*OutVerdict)) ||
        Bc250PhxUmaPtrRangesOverlap(Plan, sizeof(*Plan), OutVerdict, sizeof(*OutVerdict)) ||
        Bc250PhxUmaPtrRangesOverlap(Results, sizeof(*Results), OutVerdict, sizeof(*OutVerdict)))
    {
        return BC250_PHX_UMA_ERR_INVALID;
    }

    Bc250PhxUmaZeroBytes(OutVerdict, sizeof(*OutVerdict));

    if (!Bc250PhxUmaGeoSelfValid(Geo) || Plan->Valid != 1u) {
        return BC250_PHX_UMA_ERR_INVALID;
    }
    /* Reject non-boolean (> 1u) result flags fail-closed (prevents uninit/0xFF false positives). */
    if (Results->AliasMapOk > 1u || Results->AliasWcMapOk > 1u ||
        Results->MidUcMapOk > 1u || Results->MidWcMapOk > 1u ||
        Results->MidCpuToGpuOk > 1u || Results->MidGpuToCpuOk > 1u ||
        Results->HiUcMapOk > 1u || Results->HiWcMapOk > 1u ||
        Results->HiCpuToGpuOk > 1u || Results->HiGpuToCpuOk > 1u)
    {
        return BC250_PHX_UMA_ERR_INVALID;
    }
    if (Plan->VramPhysical != Geo->VramPhysical ||
        Plan->VramLength != Geo->VramLength ||
        Plan->VramMcBase != Geo->VramMcBase ||
        Plan->Bar0Physical != Geo->Bar0Physical ||
        Plan->Bar0Length != Geo->Bar0Length ||
        Plan->CanaryAlias == 0ULL || Plan->CanaryAlias == (~(uint64_t)0ULL) ||
        Plan->CanaryCpuToGpu == 0ULL || Plan->CanaryCpuToGpu == (~(uint64_t)0ULL) ||
        Plan->CanaryGpuToCpu == 0ULL || Plan->CanaryGpuToCpu == (~(uint64_t)0ULL) ||
        Plan->CanaryCpuToGpu == Plan->CanaryGpuToCpu)
    {
        return BC250_PHX_UMA_ERR_PLAN_MISMATCH;
    }
    if (Plan->RequiresAboveBar0Probe != ((Geo->VramLength > Geo->Bar0Length) ? 1u : 0u)) {
        return BC250_PHX_UMA_ERR_PLAN_MISMATCH;
    }
    /* Re-validate RecommendedVramTopReserved and all planned probe offsets against Geo. */
    if (Plan->RecommendedVramTopReserved < BC250_PHX_UMA_MIN_TOP_RESERVED ||
        Plan->RecommendedVramTopReserved >= Geo->VramLength ||
        (Plan->RecommendedVramTopReserved & (BC250_PHX_UMA_PAGE_BYTES - 1ULL)) != 0ULL)
    {
        return BC250_PHX_UMA_ERR_PLAN_MISMATCH;
    }
    effBar0Len = Bc250PhxUmaEffectiveBar0Length(Geo);
    usableEnd = Geo->VramLength - Plan->RecommendedVramTopReserved;
    if ((Plan->OffsetLo & (BC250_PHX_UMA_PAGE_BYTES - 1ULL)) != 0ULL ||
        Plan->OffsetLo >= effBar0Len ||
        Plan->OffsetLo >= usableEnd)
    {
        return BC250_PHX_UMA_ERR_PLAN_MISMATCH;
    }
    if (Plan->RequiresAboveBar0Probe != 0u) {
        if (((Plan->OffsetMid | Plan->OffsetHi) & (BC250_PHX_UMA_PAGE_BYTES - 1ULL)) != 0ULL ||
            Plan->OffsetMid < Geo->Bar0Length ||
            Plan->OffsetHi <= Plan->OffsetMid ||
            Plan->OffsetHi >= usableEnd)
        {
            return BC250_PHX_UMA_ERR_PLAN_MISMATCH;
        }
    } else if (Plan->OffsetMid != 0ULL || Plan->OffsetHi != 0ULL) {
        return BC250_PHX_UMA_ERR_PLAN_MISMATCH;
    }

    OutVerdict->TotalVramBytes = Geo->VramLength;
    OutVerdict->VramTopReserved = Plan->RecommendedVramTopReserved;

    /* Step 2 gate: BAR0 vs FB_OFFSET<<24 alias check MUST pass before any admission. */
    if (Results->AliasMapOk == 0u) {
        failMask |= BC250_PHX_UMA_FAIL_ALIAS_MAP;
    }
    if (Results->AliasReadback != Plan->CanaryAlias) {
        failMask |= BC250_PHX_UMA_FAIL_ALIAS_MISMATCH;
    }
    if (failMask != 0u) {
        OutVerdict->Verdict = BC250_PHX_UMA_VERDICT_REJECT_ALIAS_MISMATCH;
        OutVerdict->Admit3Segment = 0u;
        OutVerdict->Trigger4SegmentFallback = 0u;
        OutVerdict->WriteCombineVerified = 0u;
        OutVerdict->FailureMask = failMask;
        OutVerdict->CpuVisibleVramBytes = 0ULL;
        return BC250_PHX_UMA_OK;
    }

    /* Entire carve-out fits inside BAR0 (e.g. 256 MiB UMA or Resizable BAR): full 3-segment visible. */
    if (Plan->RequiresAboveBar0Probe == 0u) {
        OutVerdict->Verdict = BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG;
        OutVerdict->Admit3Segment = 1u;
        OutVerdict->Trigger4SegmentFallback = 0u;
        OutVerdict->WriteCombineVerified = (Results->AliasWcMapOk != 0u) ? 1u : 0u;
        OutVerdict->FailureMask = 0u;
        OutVerdict->CpuVisibleVramBytes = Geo->VramLength;
        return BC250_PHX_UMA_OK;
    }

    /* Steps 3-4 gate: above-BAR0 CPU->GPU and GPU->CPU coherence at BOTH OffsetMid and OffsetHi. */
    if (Results->MidUcMapOk == 0u) {
        failMask |= BC250_PHX_UMA_FAIL_MID_UC_MAP;
    }
    if (Results->MidCpuToGpuOk == 0u || Results->MidCpuToGpuReadback != Plan->CanaryCpuToGpu) {
        failMask |= BC250_PHX_UMA_FAIL_MID_CPU_TO_GPU;
    }
    if (Results->MidGpuToCpuOk == 0u || Results->MidGpuToCpuReadback != Plan->CanaryGpuToCpu) {
        failMask |= BC250_PHX_UMA_FAIL_MID_GPU_TO_CPU;
    }
    if (Results->HiUcMapOk == 0u) {
        failMask |= BC250_PHX_UMA_FAIL_HI_UC_MAP;
    }
    if (Results->HiCpuToGpuOk == 0u || Results->HiCpuToGpuReadback != Plan->CanaryCpuToGpu) {
        failMask |= BC250_PHX_UMA_FAIL_HI_CPU_TO_GPU;
    }
    if (Results->HiGpuToCpuOk == 0u || Results->HiGpuToCpuReadback != Plan->CanaryGpuToCpu) {
        failMask |= BC250_PHX_UMA_FAIL_HI_GPU_TO_CPU;
    }

    if (failMask == 0u) {
        OutVerdict->Verdict = BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG;
        OutVerdict->Admit3Segment = 1u;
        OutVerdict->Trigger4SegmentFallback = 0u;
        OutVerdict->WriteCombineVerified =
            (Results->AliasWcMapOk != 0u && Results->MidWcMapOk != 0u && Results->HiWcMapOk != 0u) ? 1u : 0u;
        OutVerdict->FailureMask = 0u;
        OutVerdict->CpuVisibleVramBytes = Geo->VramLength;
    } else {
        /* BAR0 alias succeeded, but above-BAR0 carve-out failed: trigger 4-segment BAR0-capped fallback. */
        OutVerdict->Verdict = BC250_PHX_UMA_VERDICT_BAR0_ONLY_NEEDS_4SEG;
        OutVerdict->Admit3Segment = 0u;
        OutVerdict->Trigger4SegmentFallback = 1u;
        OutVerdict->WriteCombineVerified = 0u;
        OutVerdict->FailureMask = failMask;
        OutVerdict->CpuVisibleVramBytes = effBar0Len;
    }
    return BC250_PHX_UMA_OK;
}

/* Detect the hot-swap stale top-64-MiB PSP TMR signature:
 *   - Valid geometry >= 1 GiB with room above BAR0 + 128 MiB top reservation
 *   - Initial plan reserved < 128 MiB and placed OffsetHi inside the top 128 MiB
 *   - BAR0 alias and OffsetMid both passed cleanly (c2g=1, g2c=1)
 *   - OffsetHi UC map succeeded, both SDMA directions failed, and CPU readback returned 0xFFFFFFFFFFFFFFFFULL */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaMatchesStaleTmrSignature(const BC250_PHX_UMA_GEOMETRY *Geo,
                                    const BC250_PHX_UMA_PROBE_PLAN *Plan,
                                    const BC250_PHX_UMA_PROBE_RESULTS *Results)
{
    uint64_t staleTmrFloor;

    if (Geo == 0 || Plan == 0 || Results == 0) {
        return 0;
    }
    if (!Bc250PhxUmaGeoSelfValid(Geo) || Plan->Valid != 1u || Plan->RequiresAboveBar0Probe != 1u) {
        return 0;
    }
    if (Plan->VramPhysical != Geo->VramPhysical ||
        Plan->VramLength != Geo->VramLength ||
        Plan->VramMcBase != Geo->VramMcBase ||
        Plan->Bar0Physical != Geo->Bar0Physical ||
        Plan->Bar0Length != Geo->Bar0Length)
    {
        return 0;
    }
    if (Geo->VramLength < BC250_PHX_UMA_STALE_TMR_MIN_VRAM ||
        Geo->VramLength <= BC250_PHX_UMA_STALE_TMR_TOP_RESERVED ||
        Plan->RecommendedVramTopReserved >= BC250_PHX_UMA_STALE_TMR_TOP_RESERVED)
    {
        return 0;
    }
    staleTmrFloor = Geo->VramLength - BC250_PHX_UMA_STALE_TMR_TOP_RESERVED;
    if (staleTmrFloor <= Geo->Bar0Length ||
        (staleTmrFloor - Geo->Bar0Length) < (2ULL * BC250_PHX_UMA_PAGE_BYTES))
    {
        return 0;
    }
    if (Plan->OffsetHi < staleTmrFloor || Plan->OffsetHi >= Geo->VramLength) {
        return 0;
    }
    if (Results->AliasMapOk != 1u || Results->AliasReadback != Plan->CanaryAlias) {
        return 0;
    }
    if (Results->MidUcMapOk != 1u ||
        Results->MidCpuToGpuOk != 1u ||
        Results->MidGpuToCpuOk != 1u ||
        Results->MidCpuToGpuReadback != Plan->CanaryCpuToGpu ||
        Results->MidGpuToCpuReadback != Plan->CanaryGpuToCpu)
    {
        return 0;
    }
    if (Results->HiUcMapOk != 1u ||
        Results->HiCpuToGpuOk != 0u ||
        Results->HiGpuToCpuOk != 0u ||
        Results->HiGpuToCpuReadback != 0xFFFFFFFFFFFFFFFFULL)
    {
        return 0;
    }
    return 1;
}

/* Re-plan Stage 2 probe pages with a 128 MiB top-of-VRAM reservation so OffsetHi
 * and all subsequent VidMm allocations stay strictly below a stale top-64-MiB PSP TMR. */
BC250_PHX_UMA_INLINE int
Bc250PhxUmaPlanStaleTmrRetry(const BC250_PHX_UMA_GEOMETRY *Geo,
                             const NagiPhxRange *ReservedRanges,
                             uint32_t ReservedCount,
                             BC250_PHX_UMA_PROBE_PLAN *OutRetryPlan)
{
    NagiPhxRange combined[BC250_PHX_UMA_MAX_EXTRA_RANGES];
    uint32_t i;

    if (Geo == 0 || OutRetryPlan == 0) {
        return BC250_PHX_UMA_ERR_NULL;
    }
    if (ReservedCount > 0u && ReservedRanges == 0) {
        return BC250_PHX_UMA_ERR_NULL;
    }
    if (ReservedCount > NAGI_PHX_MAX_RESERVED) {
        return BC250_PHX_UMA_ERR_RESERVED_INVALID;
    }
    if (Bc250PhxUmaPtrRangesOverlap(Geo, sizeof(*Geo), OutRetryPlan, sizeof(*OutRetryPlan)) ||
        (ReservedCount > 0u &&
         Bc250PhxUmaPtrRangesOverlap(ReservedRanges, (size_t)ReservedCount * sizeof(NagiPhxRange),
                                     OutRetryPlan, sizeof(*OutRetryPlan))))
    {
        return BC250_PHX_UMA_ERR_INVALID;
    }

    Bc250PhxUmaZeroBytes(OutRetryPlan, sizeof(*OutRetryPlan));

    if (!Bc250PhxUmaGeoSelfValid(Geo) ||
        Geo->VramLength < BC250_PHX_UMA_STALE_TMR_MIN_VRAM ||
        Geo->VramLength <= BC250_PHX_UMA_STALE_TMR_TOP_RESERVED)
    {
        return BC250_PHX_UMA_ERR_INVALID;
    }

    for (i = 0u; i < ReservedCount; ++i) {
        combined[i] = ReservedRanges[i];
    }
    combined[ReservedCount].start = Geo->VramMcBase + (Geo->VramLength - BC250_PHX_UMA_STALE_TMR_TOP_RESERVED);
    combined[ReservedCount].size = BC250_PHX_UMA_STALE_TMR_TOP_RESERVED;

    return Bc250PhxUmaPlanProbePagesCore(Geo,
                                         combined,
                                         ReservedCount + 1u,
                                         BC250_PHX_UMA_MAX_EXTRA_RANGES,
                                         OutRetryPlan);
}

/* Compute the effective WDDM VramTopReserved for a chosen CPU-visible WindowBytes <= TotalVramBytes
 * so that [WindowBytes - result, WindowBytes) ALWAYS stays strictly clear of the top UmaTopReserved
 * region [TotalVramBytes - UmaTopReserved, TotalVramBytes), even when 44-bit DMA clipping trims
 * WindowBytes into (TotalVramBytes - UmaTopReserved, TotalVramBytes). */
BC250_PHX_UMA_INLINE uint64_t
Bc250PhxUmaComputeWindowTopReserved(uint64_t TotalVramBytes,
                                    uint64_t UmaTopReserved,
                                    uint64_t WindowBytes,
                                    uint64_t MinTopReserved)
{
    uint64_t usableFloor = (TotalVramBytes > UmaTopReserved)
                               ? (TotalVramBytes - UmaTopReserved)
                               : 0ULL;
    uint64_t topRes = MinTopReserved;

    if (WindowBytes > usableFloor) {
        uint64_t needed = WindowBytes - usableFloor;
        if (needed > topRes) {
            topRes = needed;
        }
    }
    return topRes;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_UMA_PROBE_BRIDGE_H */
