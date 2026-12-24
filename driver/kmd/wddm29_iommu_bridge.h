/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/wddm29_iommu_bridge.h - pure-C, WDK-free WDDM 2.9 IOMMU exclusive-
 * access lifecycle state machine and multi-pass DXGK_OPERATION_MAP_APERTURE_SEGMENT2
 * (DXGK_ADL) / UNMAP_APERTURE_SEGMENT GART PTE emitter (ADR 0022).
 *
 * Responsibilities enforced fail-closed:
 *   - DxgkDdiBeginExclusiveAccess / DxgkDdiEndExclusiveAccess state transitions:
 *       1. Uninitialized (zeroed) or corrupt states are rejected fail-closed by
 *          every lifecycle mutator and AllowGpuWork().
 *       2. Pre-start / stopped adapters (AdapterStarted == 0) enter and leave
 *          EXCLUSIVE_ACTIVE with zero hardware quiesce or recovery needed.
 *       3. Started adapters transition NORMAL/RECOVERING -> QUIESCING -> ACTIVE
 *          (or roll back cleanly to prior state if quiesce fails), blocking all
 *          GPU work and aperture updates while QUIESCING, ACTIVE, or RECOVERING.
 *       4. Nested BeginExclusiveAccess, unmatched EndExclusiveAccess, start/stop
 *          during active exclusive access (or StartDevice during RECOVERING), and
 *          stale-epoch CompleteRecovery calls all fail closed without mutation.
 *       5. EndExclusiveAccess bumps a monotonic non-zero DomainEpoch and arms
 *          NeedsGartRecovery + NeedsTlbInvalidate until CompleteRecovery(epoch)
 *          completes at PASSIVE_LEVEL before returning from EndExclusiveAccess.
 *   - Multi-pass DXGK_OPERATION_MAP_APERTURE_SEGMENT2 (DXGK_ADL) and
 *     UNMAP_APERTURE_SEGMENT GART PTE emission:
 *       1. Preserves full 64-bit WDK SIZE_T OffsetInPages and NumberOfPages
 *          (never silently truncating > 32-bit values).
 *       2. Copies raw DXGK_ADL header bytes into a local BC250_WDDM29_ADL_RAW
 *          struct (zero strict-aliasing or unaligned-load UB) and rejects
 *          reserved ADL flags [31:1] without reading raw CPU PMDL PFNs.
 *       3. Enforces upfront aperture + ADL span bounds, full output/input
 *          non-overlap (including OutWritten/OutNextPage vs RawAdl and Pages[]),
 *          per-profile DmaAddressBits (44-bit Phoenix / 48-bit BC-250 via
 *          memory_limits.h), and atomic two-pass batch validation so a refused
 *          page leaves OutPtes unmodified.
 *       4. Rejects PFN 0 on Map; on Unmap emits DummyPage (if non-zero), else
 *          FallbackDummyPage (if non-zero), else invalid 0ULL (VALID=0, SYSTEM=0
 *          per Linux amdgpu_gart.c) rather than a valid mapping to address 0.
 */
#ifndef BC250_WDDM29_IOMMU_BRIDGE_H
#define BC250_WDDM29_IOMMU_BRIDGE_H

#include <stddef.h>
#include "memory_limits.h"

#if defined(__cplusplus)
extern "C" {
#endif

#if defined(_MSC_VER)
#define BC250_WDDM29_INLINE static __inline
#else
#define BC250_WDDM29_INLINE static inline
#endif

/* Fixed WDDM aperture segment ID matching driver/kmd/bc250kmd.h. */
#define BC250_WDDM29_SEGMENT_APERTURE 2u

/* Exact GFX10 / GFX11 GART PTE bits (verified against amdgpu.h, navi10_enum.h,
 * bc250_gart.c, and Linux v7.3 gmc_v11_0.c:734 in WDK /kernel compile probes). */
#define BC250_WDDM29_PTE_VALID        (1ULL << 0)
#define BC250_WDDM29_PTE_SYSTEM       (1ULL << 1)
#define BC250_WDDM29_PTE_SNOOPED      (1ULL << 2)
#define BC250_WDDM29_PTE_EXECUTABLE   (1ULL << 4)
#define BC250_WDDM29_PTE_READABLE     (1ULL << 5)
#define BC250_WDDM29_PTE_WRITEABLE    (1ULL << 6)
#define BC250_WDDM29_PTE_MTYPE_UC     (3ULL << 48)

#define BC250_WDDM29_GART_FLAGS_NONCOHERENT \
    (BC250_WDDM29_PTE_VALID | BC250_WDDM29_PTE_SYSTEM | BC250_WDDM29_PTE_EXECUTABLE | \
     BC250_WDDM29_PTE_READABLE | BC250_WDDM29_PTE_WRITEABLE | BC250_WDDM29_PTE_MTYPE_UC)

#define BC250_WDDM29_GART_FLAGS_COHERENT \
    (BC250_WDDM29_GART_FLAGS_NONCOHERENT | BC250_WDDM29_PTE_SNOOPED)

/* Vega10+ / GFX10 / GFX11 invalid GART entry (VALID=0, SYSTEM=0). */
#define BC250_WDDM29_GART_PTE_INVALID 0ULL

/* Exclusive-access lifecycle states. */
#define BC250_WDDM29_EXCL_NORMAL     0u
#define BC250_WDDM29_EXCL_QUIESCING  1u
#define BC250_WDDM29_EXCL_ACTIVE     2u
#define BC250_WDDM29_EXCL_RECOVERING 3u

/* Return codes (0 = complete, 1 = multipass more data, negative = refusal). */
#define BC250_WDDM29_OK                    0
#define BC250_WDDM29_MORE_DATA             1
#define BC250_WDDM29_ERR_NULL             -1
#define BC250_WDDM29_ERR_INVALID          -2
#define BC250_WDDM29_ERR_INVALID_STATE    -3
#define BC250_WDDM29_ERR_BUSY             -4
#define BC250_WDDM29_ERR_EXCLUSIVE_ACTIVE -5
#define BC250_WDDM29_ERR_BAD_ADL          -6
#define BC250_WDDM29_ERR_ADDR_RANGE       -7

typedef struct _BC250_WDDM29_IOMMU_STATE {
    unsigned           State;
    unsigned           AdapterStarted;
    unsigned           DmaAddressBits;
    unsigned           QuiescePriorState;
    unsigned           NeedsGartRecovery;
    unsigned           NeedsTlbInvalidate;
    unsigned long long DomainEpoch;
    unsigned long long BeginCount;
    unsigned long long EndCount;
} BC250_WDDM29_IOMMU_STATE;

/* Binary-equivalent view of 64-bit WDK DXGK_ADL (d3dkmddi.h:3111-3118, WDDM 2.9+).
 * Layout asserted at compile time below and against real DXGK_ADL in WDK /kernel probes. */
typedef struct _BC250_WDDM29_ADL_RAW {
    unsigned           PageCount;
    unsigned           FlagsValue; /* bit 0 = Contiguous, bits [31:1] Reserved */
    union {
        unsigned long long        BasePageNumber;
        const unsigned long long *Pages;
    } Data;
} BC250_WDDM29_ADL_RAW;

typedef char Bc250Wddm29U32SizeOk[(sizeof(unsigned) == 4u) ? 1 : -1];
typedef char Bc250Wddm29U64SizeOk[(sizeof(unsigned long long) == 8u) ? 1 : -1];
typedef char Bc250Wddm29PtrSizeOk[(sizeof(const void *) == 8u) ? 1 : -1];
typedef char Bc250Wddm29AdlRawSizeOk[(sizeof(BC250_WDDM29_ADL_RAW) == 16u) ? 1 : -1];

typedef struct _BC250_WDDM29_APERTURE_DESC {
    unsigned           SegmentId;
    unsigned           DmaAddressBits;
    unsigned long long TotalPages;
    unsigned long long FallbackDummyPage;
} BC250_WDDM29_APERTURE_DESC;

typedef struct _BC250_WDDM29_MAP2_REQ {
    unsigned           SegmentId;
    unsigned           FlagsValue; /* bit 0 = CacheCoherent, bits [31:1] Reserved */
    unsigned           AdlOffset;
    unsigned           Reserved;
    unsigned long long OffsetInPages;
    unsigned long long NumberOfPages;
    const void        *RawAdl;
} BC250_WDDM29_MAP2_REQ;

typedef struct _BC250_WDDM29_UNMAP_REQ {
    unsigned           SegmentId;
    unsigned           Reserved;
    unsigned long long OffsetInPages;
    unsigned long long NumberOfPages;
    unsigned long long DummyPage;
} BC250_WDDM29_UNMAP_REQ;

BC250_WDDM29_INLINE int
Bc250Wddm29RangesOverlap(const void *A, size_t LenA, const void *B, size_t LenB)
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

/* Verify that State was initialized via Bc250Wddm29IommuInit() and holds a
 * valid enum state, non-zero DomainEpoch, and valid [16..48] DmaAddressBits. */
BC250_WDDM29_INLINE int
Bc250Wddm29StateInitialized(const BC250_WDDM29_IOMMU_STATE *State)
{
    if (State == 0) {
        return 0;
    }
    if (State->DomainEpoch == 0ULL ||
        State->DmaAddressBits < 16u || State->DmaAddressBits > 48u ||
        State->State > BC250_WDDM29_EXCL_RECOVERING)
    {
        return 0;
    }
    return 1;
}

/* Strict-aliasing-safe and alignment-safe byte copy of a raw WDK DXGK_ADL header. */
BC250_WDDM29_INLINE void
Bc250Wddm29ReadAdlHeader(const void *RawAdl, BC250_WDDM29_ADL_RAW *Out)
{
    const unsigned char *src = (const unsigned char *)RawAdl;
    unsigned char *dst = (unsigned char *)Out;
    size_t i;

    for (i = 0u; i < sizeof(*Out); i++) {
        dst[i] = src[i];
    }
}

/* Initialize per-adapter WDDM 2.9 IOMMU state (call in AddDevice before pre-start queries). */
BC250_WDDM29_INLINE int
Bc250Wddm29IommuInit(BC250_WDDM29_IOMMU_STATE *State, unsigned DmaAddressBits)
{
    unsigned char *p;
    size_t i;

    if (State == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if (DmaAddressBits < 16u || DmaAddressBits > 48u) {
        return BC250_WDDM29_ERR_INVALID;
    }
    p = (unsigned char *)State;
    for (i = 0u; i < sizeof(*State); i++) {
        p[i] = 0u;
    }
    State->State = BC250_WDDM29_EXCL_NORMAL;
    State->DmaAddressBits = DmaAddressBits;
    State->DomainEpoch = 1ULL;
    return BC250_WDDM29_OK;
}

/* Notify StartDevice (Started=1) or StopDevice (Started=0).
 * Whitelist-only transitions:
 *   - StartDevice requires State == NORMAL.
 *   - StopDevice requires State == NORMAL or RECOVERING (refuses QUIESCING/ACTIVE). */
BC250_WDDM29_INLINE int
Bc250Wddm29SetAdapterStarted(BC250_WDDM29_IOMMU_STATE *State, unsigned Started)
{
    if (State == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if (!Bc250Wddm29StateInitialized(State)) {
        return BC250_WDDM29_ERR_INVALID_STATE;
    }
    if (State->State == BC250_WDDM29_EXCL_QUIESCING ||
        State->State == BC250_WDDM29_EXCL_ACTIVE)
    {
        return BC250_WDDM29_ERR_BUSY;
    }
    if (Started != 0u) {
        if (State->State != BC250_WDDM29_EXCL_NORMAL) {
            return BC250_WDDM29_ERR_INVALID_STATE;
        }
        State->AdapterStarted = 1u;
    } else {
        State->AdapterStarted = 0u;
        State->QuiescePriorState = BC250_WDDM29_EXCL_NORMAL;
        State->NeedsGartRecovery = 0u;
        State->NeedsTlbInvalidate = 0u;
        State->State = BC250_WDDM29_EXCL_NORMAL;
    }
    return BC250_WDDM29_OK;
}

/* Phase 1 of DxgkDdiBeginExclusiveAccess (PASSIVE_LEVEL):
 * - Zeroes *OutQuiesceNeeded upfront (after NULL/overlap checks).
 * - Rejects uninitialized state and nested Begin while QUIESCING or ACTIVE.
 * - If AdapterStarted == 0, enters ACTIVE directly with *OutQuiesceNeeded = 0.
 * - If AdapterStarted != 0, enters QUIESCING with *OutQuiesceNeeded = 1; caller
 *   must drain/quiesce GPU engines & DPCs and then call BeginExclusiveCommit(). */
BC250_WDDM29_INLINE int
Bc250Wddm29BeginExclusiveStart(BC250_WDDM29_IOMMU_STATE *State, unsigned *OutQuiesceNeeded)
{
    if (State == 0 || OutQuiesceNeeded == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if (Bc250Wddm29RangesOverlap(State, sizeof(*State), OutQuiesceNeeded, sizeof(*OutQuiesceNeeded))) {
        return BC250_WDDM29_ERR_INVALID;
    }
    *OutQuiesceNeeded = 0u;
    if (!Bc250Wddm29StateInitialized(State)) {
        return BC250_WDDM29_ERR_INVALID_STATE;
    }
    if (State->State != BC250_WDDM29_EXCL_NORMAL && State->State != BC250_WDDM29_EXCL_RECOVERING) {
        return BC250_WDDM29_ERR_INVALID_STATE;
    }
    if (State->AdapterStarted == 0u) {
        State->State = BC250_WDDM29_EXCL_ACTIVE;
        State->BeginCount++;
        return BC250_WDDM29_OK;
    }
    State->QuiescePriorState = State->State;
    State->State = BC250_WDDM29_EXCL_QUIESCING;
    *OutQuiesceNeeded = 1u;
    return BC250_WDDM29_OK;
}

/* Phase 2 of DxgkDdiBeginExclusiveAccess: commit ACTIVE if engine quiesce
 * succeeded, or roll back cleanly to QuiescePriorState if quiesce failed. */
BC250_WDDM29_INLINE int
Bc250Wddm29BeginExclusiveCommit(BC250_WDDM29_IOMMU_STATE *State, int QuiesceSucceeded)
{
    if (State == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if (!Bc250Wddm29StateInitialized(State) || State->State != BC250_WDDM29_EXCL_QUIESCING) {
        return BC250_WDDM29_ERR_INVALID_STATE;
    }
    if (QuiesceSucceeded != 0) {
        State->State = BC250_WDDM29_EXCL_ACTIVE;
        State->BeginCount++;
    } else {
        State->State = (State->QuiescePriorState == BC250_WDDM29_EXCL_RECOVERING)
                           ? BC250_WDDM29_EXCL_RECOVERING
                           : BC250_WDDM29_EXCL_NORMAL;
    }
    State->QuiescePriorState = BC250_WDDM29_EXCL_NORMAL;
    return BC250_WDDM29_OK;
}

/* DxgkDdiEndExclusiveAccess (PASSIVE_LEVEL):
 * - Zeroes *OutNeedsRecovery upfront (when non-NULL, after overlap check).
 * - Only allowed from ACTIVE on an initialized state.
 * - Bumps monotonic non-zero DomainEpoch and increments EndCount.
 * - If AdapterStarted != 0, enters RECOVERING and sets NeedsGartRecovery +
 *   NeedsTlbInvalidate; caller must complete recovery and invoke
 *   Bc250Wddm29CompleteRecovery(State, State->DomainEpoch) before resuming GPU work. */
BC250_WDDM29_INLINE int
Bc250Wddm29EndExclusive(BC250_WDDM29_IOMMU_STATE *State, unsigned *OutNeedsRecovery)
{
    unsigned long long nextEpoch;

    if (State == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if (OutNeedsRecovery != 0) {
        if (Bc250Wddm29RangesOverlap(State, sizeof(*State), OutNeedsRecovery, sizeof(*OutNeedsRecovery))) {
            return BC250_WDDM29_ERR_INVALID;
        }
        *OutNeedsRecovery = 0u;
    }
    if (!Bc250Wddm29StateInitialized(State) || State->State != BC250_WDDM29_EXCL_ACTIVE) {
        return BC250_WDDM29_ERR_INVALID_STATE;
    }
    nextEpoch = State->DomainEpoch + 1ULL;
    if (nextEpoch == 0ULL) {
        nextEpoch = 1ULL;
    }
    State->DomainEpoch = nextEpoch;
    State->EndCount++;
    if (State->AdapterStarted != 0u) {
        State->State = BC250_WDDM29_EXCL_RECOVERING;
        State->NeedsGartRecovery = 1u;
        State->NeedsTlbInvalidate = 1u;
        if (OutNeedsRecovery != 0) {
            *OutNeedsRecovery = 1u;
        }
    } else {
        State->State = BC250_WDDM29_EXCL_NORMAL;
        State->NeedsGartRecovery = 0u;
        State->NeedsTlbInvalidate = 0u;
    }
    return BC250_WDDM29_OK;
}

/* Complete post-exclusive GART recovery and TLB invalidation for ExpectedEpoch.
 * Refuses stale epochs so an older recovery cannot unlock a newer domain cycle. */
BC250_WDDM29_INLINE int
Bc250Wddm29CompleteRecovery(BC250_WDDM29_IOMMU_STATE *State, unsigned long long ExpectedEpoch)
{
    if (State == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if (!Bc250Wddm29StateInitialized(State) ||
        State->State != BC250_WDDM29_EXCL_RECOVERING || ExpectedEpoch != State->DomainEpoch)
    {
        return BC250_WDDM29_ERR_INVALID_STATE;
    }
    State->NeedsGartRecovery = 0u;
    State->NeedsTlbInvalidate = 0u;
    State->State = BC250_WDDM29_EXCL_NORMAL;
    return BC250_WDDM29_OK;
}

/* Return 1 iff State is initialized, adapter is started, not in exclusive
 * access / quiescing, and post-exclusive recovery/TLB invalidation is complete. */
BC250_WDDM29_INLINE int
Bc250Wddm29AllowGpuWork(const BC250_WDDM29_IOMMU_STATE *State)
{
    if (!Bc250Wddm29StateInitialized(State)) {
        return 0;
    }
    return (State->AdapterStarted != 0u && State->State == BC250_WDDM29_EXCL_NORMAL &&
            State->NeedsGartRecovery == 0u && State->NeedsTlbInvalidate == 0u) ? 1 : 0;
}

/* Return 1 iff State is currently inside an IOMMU exclusive-access or unrecovered
 * post-exclusive window (QUIESCING, ACTIVE, RECOVERING, corrupt State, or pending
 * GART/TLB recovery). Safe on zero-initialized test structs (returns 0). */
BC250_WDDM29_INLINE int
Bc250Wddm29ExclusiveBlocking(const BC250_WDDM29_IOMMU_STATE *State)
{
    if (State == 0) {
        return 0;
    }
    return (State->State != BC250_WDDM29_EXCL_NORMAL ||
            State->NeedsGartRecovery != 0u ||
            State->NeedsTlbInvalidate != 0u) ? 1 : 0;
}

/* Forced StopDevice cleanup when Bc250Wddm29SetAdapterStarted(State, 0) fails:
 * - Uninitialized/corrupt state: re-initializes via Bc250Wddm29IommuInit().
 * - Pre-start active exclusive window (AdapterStarted == 0 && State == ACTIVE):
 *   PRESERVES State == ACTIVE, DomainEpoch, BeginCount, and EndCount so a failed
 *   or stray StopDevice cannot destroy an OS-held pre-start IOMMU domain switch.
 * - Started adapter interrupted in QUIESCING/ACTIVE: transitions to stopped
 *   NORMAL while monotonically advancing DomainEpoch (never regressing to 1)
 *   and preserving BeginCount/EndCount. */
BC250_WDDM29_INLINE int
Bc250Wddm29ForceStopAdapter(BC250_WDDM29_IOMMU_STATE *State, unsigned DmaAddressBits)
{
    unsigned long long nextEpoch;

    if (State == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if (!Bc250Wddm29StateInitialized(State)) {
        return Bc250Wddm29IommuInit(State, DmaAddressBits);
    }
    if (State->AdapterStarted == 0u && State->State == BC250_WDDM29_EXCL_ACTIVE) {
        return BC250_WDDM29_OK;
    }
    if (State->State == BC250_WDDM29_EXCL_NORMAL || State->State == BC250_WDDM29_EXCL_RECOVERING) {
        return Bc250Wddm29SetAdapterStarted(State, 0u);
    }
    nextEpoch = State->DomainEpoch + 1ULL;
    if (nextEpoch == 0ULL) {
        nextEpoch = 1ULL;
    }
    State->DomainEpoch = nextEpoch;
    State->AdapterStarted = 0u;
    State->QuiescePriorState = BC250_WDDM29_EXCL_NORMAL;
    State->NeedsGartRecovery = 0u;
    State->NeedsTlbInvalidate = 0u;
    State->State = BC250_WDDM29_EXCL_NORMAL;
    return BC250_WDDM29_OK;
}

/* Read and validate one 4 KiB page address from a pre-copied BC250_WDDM29_ADL_RAW.
 * Rejects reserved flags, OOB indices, shift overflow, PFN 0 (NULL IOVA), and
 * any address bit outside AddrMask (44-bit / 48-bit). */
BC250_WDDM29_INLINE int
Bc250Wddm29ReadAdlPageParsed(const BC250_WDDM29_ADL_RAW *Adl,
                             unsigned AdlOffset,
                             unsigned PageIndex,
                             unsigned long long AddrMask,
                             unsigned long long *OutAddr)
{
    unsigned absIndex;
    unsigned long long pfn;
    unsigned long long addr;

    if (Adl == 0 || OutAddr == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if ((Adl->FlagsValue & ~1u) != 0u) {
        return BC250_WDDM29_ERR_BAD_ADL;
    }
    absIndex = AdlOffset + PageIndex;
    if (absIndex < AdlOffset || absIndex >= Adl->PageCount) {
        return BC250_WDDM29_ERR_BAD_ADL;
    }
    if ((Adl->FlagsValue & 1u) != 0u) {
        if (Adl->Data.BasePageNumber > ((~(unsigned long long)0ULL) - (unsigned long long)absIndex)) {
            return BC250_WDDM29_ERR_ADDR_RANGE;
        }
        pfn = Adl->Data.BasePageNumber + (unsigned long long)absIndex;
    } else {
        if (Adl->Data.Pages == 0) {
            return BC250_WDDM29_ERR_BAD_ADL;
        }
        pfn = Adl->Data.Pages[absIndex];
    }
    if (pfn > ((~(unsigned long long)0ULL) >> 12)) {
        return BC250_WDDM29_ERR_ADDR_RANGE;
    }
    addr = pfn << 12;
    if (addr == 0ULL || (addr & ~AddrMask) != 0ULL) {
        return BC250_WDDM29_ERR_ADDR_RANGE;
    }
    *OutAddr = addr;
    return BC250_WDDM29_OK;
}

/* Convenience wrapper reading directly from a raw WDK DXGK_ADL pointer via byte copy. */
BC250_WDDM29_INLINE int
Bc250Wddm29ReadAdlPage(const void *RawAdl,
                       unsigned AdlOffset,
                       unsigned PageIndex,
                       unsigned long long AddrMask,
                       unsigned long long *OutAddr)
{
    BC250_WDDM29_ADL_RAW adl;

    if (RawAdl == 0 || OutAddr == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    Bc250Wddm29ReadAdlHeader(RawAdl, &adl);
    return Bc250Wddm29ReadAdlPageParsed(&adl, AdlOffset, PageIndex, AddrMask, OutAddr);
}

/* Multi-pass GART PTE emitter for DXGK_OPERATION_MAP_APERTURE_SEGMENT2.
 * Validates IOMMU state, full 64-bit aperture bounds, full ADL span, all buffer
 * overlaps (including OutWritten/OutNextPage vs RawAdl & Pages[]) BEFORE mutating
 * any output, and validates every page in the batch atomically before writing OutPtes[].
 * Returns BC250_WDDM29_OK when complete, BC250_WDDM29_MORE_DATA for additional
 * passes, or a negative error code on refusal. */
BC250_WDDM29_INLINE int
Bc250Wddm29EmitMapAperture2(const BC250_WDDM29_IOMMU_STATE *State,
                            const BC250_WDDM29_APERTURE_DESC *Aperture,
                            const BC250_WDDM29_MAP2_REQ *Req,
                            unsigned StartPage,
                            unsigned long long *OutPtes,
                            unsigned MaxPtes,
                            unsigned *OutWritten,
                            unsigned *OutNextPage)
{
    BC250_WDDM29_ADL_RAW adl;
    unsigned long long addrMask;
    unsigned long long pteFlags;
    unsigned long long remaining64;
    unsigned batch;
    unsigned i;
    size_t outBytes;

    if (State == 0 || Aperture == 0 || Req == 0 || OutWritten == 0 || OutNextPage == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if (MaxPtes > 0u && OutPtes == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if ((size_t)MaxPtes > ((~(size_t)0u) / sizeof(*OutPtes))) {
        return BC250_WDDM29_ERR_INVALID;
    }
    outBytes = (size_t)MaxPtes * sizeof(*OutPtes);

    /* Check all input/output overlaps (including RawAdl) BEFORE any output write. */
    if (Bc250Wddm29RangesOverlap(OutWritten, sizeof(*OutWritten), OutNextPage, sizeof(*OutNextPage)) ||
        Bc250Wddm29RangesOverlap(OutWritten, sizeof(*OutWritten), State, sizeof(*State)) ||
        Bc250Wddm29RangesOverlap(OutWritten, sizeof(*OutWritten), Aperture, sizeof(*Aperture)) ||
        Bc250Wddm29RangesOverlap(OutWritten, sizeof(*OutWritten), Req, sizeof(*Req)) ||
        Bc250Wddm29RangesOverlap(OutNextPage, sizeof(*OutNextPage), State, sizeof(*State)) ||
        Bc250Wddm29RangesOverlap(OutNextPage, sizeof(*OutNextPage), Aperture, sizeof(*Aperture)) ||
        Bc250Wddm29RangesOverlap(OutNextPage, sizeof(*OutNextPage), Req, sizeof(*Req)) ||
        (Req->RawAdl != 0 &&
         (Bc250Wddm29RangesOverlap(OutWritten, sizeof(*OutWritten), Req->RawAdl, sizeof(BC250_WDDM29_ADL_RAW)) ||
          Bc250Wddm29RangesOverlap(OutNextPage, sizeof(*OutNextPage), Req->RawAdl, sizeof(BC250_WDDM29_ADL_RAW)))) ||
        (MaxPtes > 0u &&
         (Bc250Wddm29RangesOverlap(OutPtes, outBytes, State, sizeof(*State)) ||
          Bc250Wddm29RangesOverlap(OutPtes, outBytes, Aperture, sizeof(*Aperture)) ||
          Bc250Wddm29RangesOverlap(OutPtes, outBytes, Req, sizeof(*Req)) ||
          Bc250Wddm29RangesOverlap(OutPtes, outBytes, OutWritten, sizeof(*OutWritten)) ||
          Bc250Wddm29RangesOverlap(OutPtes, outBytes, OutNextPage, sizeof(*OutNextPage)) ||
          (Req->RawAdl != 0 &&
           Bc250Wddm29RangesOverlap(OutPtes, outBytes, Req->RawAdl, sizeof(BC250_WDDM29_ADL_RAW))))))
    {
        return BC250_WDDM29_ERR_INVALID;
    }

    /* Copy ADL header safely and check non-contiguous Pages[] overlap BEFORE writing outputs. */
    if (Req->RawAdl != 0) {
        Bc250Wddm29ReadAdlHeader(Req->RawAdl, &adl);
        if ((adl.FlagsValue & ~1u) == 0u && (adl.FlagsValue & 1u) == 0u && adl.Data.Pages != 0) {
            size_t pagesBytes;
            if ((size_t)adl.PageCount > ((~(size_t)0u) / sizeof(*adl.Data.Pages))) {
                return BC250_WDDM29_ERR_BAD_ADL;
            }
            pagesBytes = (size_t)adl.PageCount * sizeof(*adl.Data.Pages);
            if (Bc250Wddm29RangesOverlap(OutWritten, sizeof(*OutWritten), adl.Data.Pages, pagesBytes) ||
                Bc250Wddm29RangesOverlap(OutNextPage, sizeof(*OutNextPage), adl.Data.Pages, pagesBytes) ||
                (MaxPtes > 0u && Bc250Wddm29RangesOverlap(OutPtes, outBytes, adl.Data.Pages, pagesBytes)))
            {
                return BC250_WDDM29_ERR_INVALID;
            }
        }
    } else {
        unsigned char *ap = (unsigned char *)&adl;
        for (i = 0u; i < (unsigned)sizeof(adl); i++) {
            ap[i] = 0u;
        }
    }

    *OutWritten = 0u;
    *OutNextPage = StartPage;

    if (!Bc250Wddm29StateInitialized(State) || State->AdapterStarted == 0u) {
        return BC250_WDDM29_ERR_INVALID_STATE;
    }
    if (!Bc250Wddm29AllowGpuWork(State)) {
        return BC250_WDDM29_ERR_EXCLUSIVE_ACTIVE;
    }
    if (Aperture->SegmentId != BC250_WDDM29_SEGMENT_APERTURE || Aperture->TotalPages == 0ULL ||
        Aperture->DmaAddressBits < 16u || Aperture->DmaAddressBits > 48u ||
        Aperture->DmaAddressBits != State->DmaAddressBits)
    {
        return BC250_WDDM29_ERR_INVALID;
    }
    if (Req->SegmentId != BC250_WDDM29_SEGMENT_APERTURE || Req->NumberOfPages == 0ULL ||
        Req->NumberOfPages > 0xFFFFFFFFULL ||
        (Req->FlagsValue & ~1u) != 0u || Req->RawAdl == 0)
    {
        return BC250_WDDM29_ERR_INVALID;
    }
    if (Req->OffsetInPages > Aperture->TotalPages ||
        Req->NumberOfPages > (Aperture->TotalPages - Req->OffsetInPages) ||
        (unsigned long long)StartPage > Req->NumberOfPages)
    {
        return BC250_WDDM29_ERR_INVALID;
    }

    /* Validate full ADL header & span upfront before any batch work (vidmm.c:398-400). */
    if ((adl.FlagsValue & ~1u) != 0u ||
        Req->AdlOffset > adl.PageCount ||
        Req->NumberOfPages > (unsigned long long)(adl.PageCount - Req->AdlOffset))
    {
        return BC250_WDDM29_ERR_BAD_ADL;
    }
    if ((adl.FlagsValue & 1u) == 0u && adl.Data.Pages == 0) {
        return BC250_WDDM29_ERR_BAD_ADL;
    }

    remaining64 = Req->NumberOfPages - (unsigned long long)StartPage;
    if (remaining64 == 0ULL) {
        return BC250_WDDM29_OK;
    }
    if (MaxPtes == 0u) {
        return BC250_WDDM29_MORE_DATA;
    }

    addrMask = Bc250ApertureValidAddrMask(Aperture->DmaAddressBits);
    pteFlags = ((Req->FlagsValue & 1u) != 0u)
                   ? BC250_WDDM29_GART_FLAGS_COHERENT
                   : BC250_WDDM29_GART_FLAGS_NONCOHERENT;
    batch = (remaining64 < (unsigned long long)MaxPtes) ? (unsigned)remaining64 : MaxPtes;

    /* Pass 1: validate every page in this batch before writing any entry. */
    for (i = 0u; i < batch; i++) {
        unsigned long long addr = 0ULL;
        int rc = Bc250Wddm29ReadAdlPageParsed(&adl, Req->AdlOffset, StartPage + i, addrMask, &addr);
        if (rc != BC250_WDDM29_OK) {
            return rc;
        }
    }
    /* Pass 2: emit validated GART PTEs. */
    for (i = 0u; i < batch; i++) {
        unsigned long long addr = 0ULL;
        (void)Bc250Wddm29ReadAdlPageParsed(&adl, Req->AdlOffset, StartPage + i, addrMask, &addr);
        OutPtes[i] = addr | pteFlags;
    }

    *OutWritten = batch;
    *OutNextPage = StartPage + batch;
    return ((unsigned long long)(*OutNextPage) == Req->NumberOfPages)
               ? BC250_WDDM29_OK
               : BC250_WDDM29_MORE_DATA;
}

/* Multi-pass GART PTE emitter for DXGK_OPERATION_UNMAP_APERTURE_SEGMENT.
 * Emits DummyPage | COHERENT if DummyPage != 0, else FallbackDummyPage | COHERENT
 * if FallbackDummyPage != 0, else invalid 0ULL (VALID=0, SYSTEM=0). */
BC250_WDDM29_INLINE int
Bc250Wddm29EmitUnmapAperture(const BC250_WDDM29_IOMMU_STATE *State,
                             const BC250_WDDM29_APERTURE_DESC *Aperture,
                             const BC250_WDDM29_UNMAP_REQ *Req,
                             unsigned StartPage,
                             unsigned long long *OutPtes,
                             unsigned MaxPtes,
                             unsigned *OutWritten,
                             unsigned *OutNextPage)
{
    unsigned long long unmapPte;
    unsigned long long remaining64;
    unsigned batch;
    unsigned i;
    size_t outBytes;

    if (State == 0 || Aperture == 0 || Req == 0 || OutWritten == 0 || OutNextPage == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if (MaxPtes > 0u && OutPtes == 0) {
        return BC250_WDDM29_ERR_NULL;
    }
    if ((size_t)MaxPtes > ((~(size_t)0u) / sizeof(*OutPtes))) {
        return BC250_WDDM29_ERR_INVALID;
    }
    outBytes = (size_t)MaxPtes * sizeof(*OutPtes);
    if (Bc250Wddm29RangesOverlap(OutWritten, sizeof(*OutWritten), OutNextPage, sizeof(*OutNextPage)) ||
        Bc250Wddm29RangesOverlap(OutWritten, sizeof(*OutWritten), State, sizeof(*State)) ||
        Bc250Wddm29RangesOverlap(OutWritten, sizeof(*OutWritten), Aperture, sizeof(*Aperture)) ||
        Bc250Wddm29RangesOverlap(OutWritten, sizeof(*OutWritten), Req, sizeof(*Req)) ||
        Bc250Wddm29RangesOverlap(OutNextPage, sizeof(*OutNextPage), State, sizeof(*State)) ||
        Bc250Wddm29RangesOverlap(OutNextPage, sizeof(*OutNextPage), Aperture, sizeof(*Aperture)) ||
        Bc250Wddm29RangesOverlap(OutNextPage, sizeof(*OutNextPage), Req, sizeof(*Req)) ||
        (MaxPtes > 0u &&
         (Bc250Wddm29RangesOverlap(OutPtes, outBytes, State, sizeof(*State)) ||
          Bc250Wddm29RangesOverlap(OutPtes, outBytes, Aperture, sizeof(*Aperture)) ||
          Bc250Wddm29RangesOverlap(OutPtes, outBytes, Req, sizeof(*Req)) ||
          Bc250Wddm29RangesOverlap(OutPtes, outBytes, OutWritten, sizeof(*OutWritten)) ||
          Bc250Wddm29RangesOverlap(OutPtes, outBytes, OutNextPage, sizeof(*OutNextPage)))))
    {
        return BC250_WDDM29_ERR_INVALID;
    }

    *OutWritten = 0u;
    *OutNextPage = StartPage;

    if (!Bc250Wddm29StateInitialized(State) || State->AdapterStarted == 0u) {
        return BC250_WDDM29_ERR_INVALID_STATE;
    }
    if (!Bc250Wddm29AllowGpuWork(State)) {
        return BC250_WDDM29_ERR_EXCLUSIVE_ACTIVE;
    }
    if (Aperture->SegmentId != BC250_WDDM29_SEGMENT_APERTURE || Aperture->TotalPages == 0ULL ||
        Aperture->DmaAddressBits < 16u || Aperture->DmaAddressBits > 48u ||
        Aperture->DmaAddressBits != State->DmaAddressBits)
    {
        return BC250_WDDM29_ERR_INVALID;
    }
    if (Req->SegmentId != BC250_WDDM29_SEGMENT_APERTURE || Req->NumberOfPages == 0ULL ||
        Req->NumberOfPages > 0xFFFFFFFFULL ||
        Req->OffsetInPages > Aperture->TotalPages ||
        Req->NumberOfPages > (Aperture->TotalPages - Req->OffsetInPages) ||
        (unsigned long long)StartPage > Req->NumberOfPages)
    {
        return BC250_WDDM29_ERR_INVALID;
    }
    if (!Bc250DmaPageAddressValid(Req->DummyPage, Aperture->DmaAddressBits) ||
        !Bc250DmaPageAddressValid(Aperture->FallbackDummyPage, Aperture->DmaAddressBits))
    {
        return BC250_WDDM29_ERR_ADDR_RANGE;
    }

    remaining64 = Req->NumberOfPages - (unsigned long long)StartPage;
    if (remaining64 == 0ULL) {
        return BC250_WDDM29_OK;
    }
    if (MaxPtes == 0u) {
        return BC250_WDDM29_MORE_DATA;
    }

    if (Req->DummyPage != 0ULL) {
        unmapPte = Req->DummyPage | BC250_WDDM29_GART_FLAGS_COHERENT;
    } else if (Aperture->FallbackDummyPage != 0ULL) {
        unmapPte = Aperture->FallbackDummyPage | BC250_WDDM29_GART_FLAGS_COHERENT;
    } else {
        unmapPte = BC250_WDDM29_GART_PTE_INVALID;
    }

    batch = (remaining64 < (unsigned long long)MaxPtes) ? (unsigned)remaining64 : MaxPtes;
    for (i = 0u; i < batch; i++) {
        OutPtes[i] = unmapPte;
    }

    *OutWritten = batch;
    *OutNextPage = StartPage + batch;
    return ((unsigned long long)(*OutNextPage) == Req->NumberOfPages)
               ? BC250_WDDM29_OK
               : BC250_WDDM29_MORE_DATA;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_WDDM29_IOMMU_BRIDGE_H */
