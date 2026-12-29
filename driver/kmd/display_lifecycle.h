/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure-C, WDK-free display stop, POST handover, zero-MMIO fence, and per-target lifecycle helpers.
 *
 * Shared between the kernel-mode driver (KMD) and standalone host unit tests. All persistent fields on
 * BC250_DISPLAY_LIFECYCLE use plain integer bitmasks or verified handover data (no loose BOOLEAN/enum flags). */
#ifndef BC250_DISPLAY_LIFECYCLE_H
#define BC250_DISPLAY_LIFECYCLE_H

#include "power_phase.h"
#include "display_backend.h"

#if defined(_MSC_VER) && !defined(_WDMDDK_)
#if defined(__cplusplus)
extern "C" {
#endif
long _InterlockedOr(long volatile* Destination, long Value);
long _InterlockedAnd(long volatile* Destination, long Value);
long _InterlockedExchange(long volatile* Target, long Value);
long _InterlockedCompareExchange(long volatile* Destination, long Exchange, long Comparand);
#pragma intrinsic(_InterlockedOr)
#pragma intrinsic(_InterlockedAnd)
#pragma intrinsic(_InterlockedExchange)
#pragma intrinsic(_InterlockedCompareExchange)
#if defined(__cplusplus)
}
#endif
#endif

#ifndef BC250_SCANOUT_SOURCES
#define BC250_SCANOUT_SOURCES 4u
#endif

#define BC250_DISPLAY_TARGET_UNINITIALIZED 0xFFFFFFFFul
#define BC250_DISPLAY_SOURCE_UNINITIALIZED 0xFFFFFFFFul

/* Zero-MMIO hardware-access fence bitmask (mutated via |= / &= / 0ul). */
#define BC250_DISPLAY_FENCE_NONE        0x00ul
#define BC250_DISPLAY_FENCE_ACCESS_LOST 0x01ul
#define BC250_DISPLAY_FENCE_D3_POWER    0x02ul
#define BC250_DISPLAY_FENCE_STOPPED     0x04ul

/* Verified POST target flags bitmask. */
#define BC250_POST_TARGET_FLAG_VALID        0x01ul
#define BC250_POST_TARGET_FLAG_RUNTIME      0x02ul
#define BC250_POST_TARGET_FLAG_CPU_VERIFIED 0x04ul

/* Handover / bugcheck admission verdicts. */
#define BC250_POST_HANDOVER_OK              0
#define BC250_POST_HANDOVER_NO_POST         1
#define BC250_POST_HANDOVER_TARGET_MISMATCH 2
#define BC250_POST_HANDOVER_INVALID_SURFACE 3
#define BC250_POST_HANDOVER_FENCED          4

/* Multi-source stop / suspend modes. */
#define BC250_STOP_MODE_ORDINARY     0u
#define BC250_STOP_MODE_POST_RELEASE 1u
#define BC250_STOP_MODE_D3_SUSPEND   2u

/* Per-source teardown action computed for one VidPn source slot. */
#define BC250_SOURCE_STOP_NONE          0u
#define BC250_SOURCE_STOP_TEARDOWN      1u
#define BC250_SOURCE_STOP_PRESERVE_POST 2u

/* WddmSection writer admission barrier bitmask (mutated via |= / &= / 0ul). */
#define BC250_WRITER_BARRIER_NONE   0x00ul
#define BC250_WRITER_BARRIER_D3     0x01ul
#define BC250_WRITER_BARRIER_TDR    0x02ul
#define BC250_WRITER_BARRIER_COMMIT 0x04ul

/* Scanout synchronization certainty bitmask (mutated via |= / &= / 0ul). */
#define BC250_SYNC_UNCERTAIN_NONE          0x00ul
#define BC250_SYNC_UNCERTAIN_BEFORE_CB     0x01ul
#define BC250_SYNC_UNCERTAIN_AFTER_CB      0x02ul
#define BC250_SYNC_UNCERTAIN_EPOCH_PENDING 0x04ul

#define BC250_WRITER_KIND_BIT(Kind) (((unsigned long)(Kind) < 32ul) ? (1ul << (unsigned long)(Kind)) : 0ul)

typedef struct _BC250_WRITER_GATE {
    unsigned long AdmissionClosed;      /* BC250_WRITER_BARRIER_* bitmask closing new writer claims */
    unsigned long ExemptOwnerKind;      /* BC250_WRITER_KIND_BIT(...) mask exempt during active barrier */
    unsigned long LifecycleEpoch;       /* strictly monotonic non-zero adapter/route lifecycle epoch */
    volatile long ScanoutSyncUncertain; /* BC250_SYNC_UNCERTAIN_* bitmask from failed SynchronizeExecution */
} BC250_WRITER_GATE;

typedef struct _BC250_WRITER_CLAIM {
    unsigned long SourceId;
    unsigned long Generation;
    unsigned long Epoch;
} BC250_WRITER_CLAIM;

typedef struct _BC250_WDDM_MULTI_CLAIM {
    unsigned long SourceMask;
    unsigned long ClaimedMask;
    BC250_WRITER_CLAIM Claims[BC250_SCANOUT_SOURCES];
} BC250_WDDM_MULTI_CLAIM;

typedef struct _BC250_POST_TARGET {
    unsigned long Flags;
    unsigned long TargetId;
    unsigned long SourceId;
    unsigned long OtgIndex;
    unsigned long Width;
    unsigned long Height;
    unsigned long Pitch;
    unsigned long ColorFormat;
    unsigned long long PhysicalAddress;
    unsigned long long CpuLength;
} BC250_POST_TARGET;

typedef struct _BC250_POST_HANDOVER_QUERY {
    unsigned long RequestedTargetId;
    unsigned long FallbackTargetId;
    int HasFirmwarePost;
    int RuntimePostValid;
    unsigned long Width;
    unsigned long Height;
    unsigned long Pitch;
    unsigned long ColorFormat;
    unsigned long long PhysicalAddress;
} BC250_POST_HANDOVER_QUERY;

typedef struct _BC250_DISPLAY_LIFECYCLE {
    BC250_POST_TARGET PostTarget;   /* verified firmware or runtime POST handover record */
    unsigned long AccessLostFence;  /* BC250_DISPLAY_FENCE_* bitmask */
    unsigned long VsyncArmedMask;   /* bit k = hardware VSync currently armed on OTG k */
    volatile long TargetDpmsOffMask;/* bit i = child target i currently in DPMS off at Adapter D0 (atomic) */
    unsigned long TargetVisibleMask;/* bit s = VidPn source s currently visible */
    BC250_WRITER_GATE WriterGate;   /* WddmSection writer admission, epoch, and sync-certainty gate */
    volatile long ReadyGateBlockedState;
} BC250_DISPLAY_LIFECYCLE;

typedef struct _BC250_STOP_SOURCE_STATE {
    unsigned long Active;   /* nonzero if source slot drives a live route */
    unsigned long TargetId; /* bound VidPnTargetId, or 0 / UNINITIALIZED if none */
    unsigned long OtgIndex; /* bound OTG index (< 32u), or UNINITIALIZED if none */
} BC250_STOP_SOURCE_STATE;

typedef struct _BC250_STOP_REQUEST {
    unsigned long Mode;                      /* BC250_STOP_MODE_* */
    unsigned long RequestedTargetId;         /* requested POST target, or UNINITIALIZED */
    unsigned long SourceCount;               /* array entries, clamped to BC250_SCANOUT_SOURCES */
    const BC250_STOP_SOURCE_STATE* Sources;  /* per-source active topology */
} BC250_STOP_REQUEST;

typedef struct _BC250_STOP_PLAN {
    unsigned long Mode;
    int HandoverVerdict;
    unsigned long PreservedSourceId;
    unsigned long PreservedTargetId;
    unsigned long PreservedOtgIndex;
    unsigned long TeardownSourceMask;
    unsigned long TeardownOtgMask;
    unsigned long PreservedSourceMask;
    unsigned long PreservedOtgMask;
    unsigned long TeardownCount;
    unsigned long TeardownOrder[BC250_SCANOUT_SOURCES];
    unsigned long SourceAction[BC250_SCANOUT_SOURCES];
    int AlreadyStopped;
} BC250_STOP_PLAN;

static __inline void Bc250PostTargetClear(BC250_POST_TARGET* Target)
{
    if (Target == 0) return;
    Target->Flags = 0ul;
    Target->TargetId = 0ul;
    Target->SourceId = 0ul;
    Target->OtgIndex = 0ul;
    Target->Width = 0ul;
    Target->Height = 0ul;
    Target->Pitch = 0ul;
    Target->ColorFormat = 0ul;
    Target->PhysicalAddress = 0ull;
    Target->CpuLength = 0ull;
}

static __inline void Bc250PostTargetDropCpuMap(BC250_POST_TARGET* Target)
{
    if (Target == 0) return;
    Target->Flags &= ~BC250_POST_TARGET_FLAG_CPU_VERIFIED;
    Target->CpuLength = 0ull;
}

static __inline void Bc250PostTargetInvalidateRuntime(BC250_POST_TARGET* Target, int RuntimeDisplayChanged)
{
    if (Target == 0) return;
    (void)RuntimeDisplayChanged;
    Bc250PostTargetClear(Target);
}

/* Map a firmware/previous-owner PostDisplayInfo.TargetId onto this adapter's child inventory.
 * - Children == 0: no display target; refuse (0ul).
 * - Children == 1: always map to our sole child UID (never trust the previous driver's TargetId).
 * - Children > 1: require a hardware-confirmed owned child UID; refuse (0ul) without proof rather than guessing. */
static __inline unsigned long Bc250PostTargetResolveFirmwareUid(unsigned Children,
                                                                unsigned long VerifiedTargetId,
                                                                int HardwareVerified)
{
    if (Children == 0u) return 0ul;
    if (Children == 1u) return BC250_DISPLAY_FIRST_UID;
    if (HardwareVerified != 0 && Bc250DisplayChildIndexForCount(Children, VerifiedTargetId) >= 0)
        return VerifiedTargetId;
    return 0ul;
}

/* Preserve an already-verified owned runtime target UID (including secondary targets when Children > 1);
 * fall back to the sole child only when Children == 1, and refuse unknown or foreign UIDs on multi-child adapters. */
static __inline unsigned long Bc250PostTargetNormalizeRuntimeUid(unsigned Children,
                                                                 unsigned long CandidateTargetId)
{
    if (Bc250DisplayChildIndexForCount(Children, CandidateTargetId) >= 0)
        return CandidateTargetId;
    return (Children == 1u) ? BC250_DISPLAY_FIRST_UID : 0ul;
}

/* Single-child firmware UID helper: when DefaultChildUid names our sole child, map every previous-owner UID
 * (including foreign values) to DefaultChildUid; otherwise refuse (0ul). */
static __inline unsigned long Bc250PostTargetNormalizeUid(unsigned long CandidateTargetId,
                                                          unsigned long DefaultChildUid)
{
    (void)CandidateTargetId;
    if (DefaultChildUid >= BC250_DISPLAY_FIRST_UID &&
        DefaultChildUid != BC250_DISPLAY_TARGET_UNINITIALIZED)
        return DefaultChildUid;
    return 0ul;
}

static __inline int Bc250PostTargetRecord(BC250_POST_TARGET* Out, const BC250_POST_TARGET* In)
{
    if (Out == 0) return 0;
    if (In == 0 || In->TargetId == 0ul || In->TargetId == BC250_DISPLAY_TARGET_UNINITIALIZED) {
        Bc250PostTargetClear(Out);
        return 0;
    }
    if (In->SourceId >= (unsigned long)BC250_SCANOUT_SOURCES || In->OtgIndex >= 32ul ||
        In->Width == 0ul || In->Height == 0ul || In->Pitch == 0ul || In->PhysicalAddress == 0ull ||
        (unsigned long long)In->Width * 4ull > (unsigned long long)In->Pitch) {
        Bc250PostTargetClear(Out);
        return 0;
    }
    if ((In->Flags & BC250_POST_TARGET_FLAG_CPU_VERIFIED) != 0ul &&
        (unsigned long long)In->Pitch * (unsigned long long)In->Height > In->CpuLength) {
        Bc250PostTargetClear(Out);
        return 0;
    }
    *Out = *In;
    Out->Flags |= BC250_POST_TARGET_FLAG_VALID;
    return 1;
}

static __inline unsigned long Bc250WriterGateNextEpoch(unsigned long Current)
{
    unsigned long next = Current + 1ul;
    return (next == 0ul) ? 1ul : next;
}

static __inline unsigned long Bc250WriterGateEpoch(const BC250_WRITER_GATE* Gate)
{
    if (Gate == 0) return 1ul;
    return (Gate->LifecycleEpoch != 0ul) ? Gate->LifecycleEpoch : 1ul;
}

static __inline unsigned long Bc250WriterGateEnsureEpoch(BC250_WRITER_GATE* Gate)
{
    if (Gate == 0) return 1ul;
    if (Gate->LifecycleEpoch == 0ul) Gate->LifecycleEpoch = 1ul;
    return Gate->LifecycleEpoch;
}

static __inline void Bc250WriterGateClose(BC250_WRITER_GATE* Gate, unsigned long BarrierBits,
                                          unsigned long ExemptKindMask)
{
    if (Gate == 0 || BarrierBits == BC250_WRITER_BARRIER_NONE) return;
    if (Gate->AdmissionClosed == BC250_WRITER_BARRIER_NONE)
        Gate->ExemptOwnerKind = ExemptKindMask;
    else
        Gate->ExemptOwnerKind &= ExemptKindMask;
    Gate->AdmissionClosed |= BarrierBits;
}

static __inline unsigned long Bc250WriterGateAdvanceEpoch(BC250_WRITER_GATE* Gate)
{
    unsigned long cur;
    if (Gate == 0) return 1ul;
    cur = Bc250WriterGateEpoch(Gate);
    Gate->LifecycleEpoch = Bc250WriterGateNextEpoch(cur);
    return Gate->LifecycleEpoch;
}

static __inline void Bc250WriterGateOpen(BC250_WRITER_GATE* Gate, unsigned long BarrierBits)
{
    if (Gate == 0) return;
    Gate->AdmissionClosed &= ~BarrierBits;
    if (Gate->AdmissionClosed == BC250_WRITER_BARRIER_NONE)
        Gate->ExemptOwnerKind = 0ul;
}

static __inline int Bc250WriterGateAdmits(const BC250_WRITER_GATE* Gate, unsigned long WriterKind)
{
    if (Gate == 0 || Gate->AdmissionClosed == BC250_WRITER_BARRIER_NONE)
        return 1;
    if ((Gate->ExemptOwnerKind & BC250_WRITER_KIND_BIT(WriterKind)) != 0ul)
        return 1;
    return 0;
}

static __inline int Bc250WriterGateEpochMatches(const BC250_WRITER_GATE* Gate, unsigned long StampedEpoch)
{
    if (Gate == 0 || StampedEpoch == 0ul) return 0;
    return (StampedEpoch == Bc250WriterGateEpoch(Gate)) ? 1 : 0;
}

static __inline void Bc250WriterGateSetSyncUncertain(BC250_WRITER_GATE* Gate, unsigned long Bits)
{
    if (Gate == 0) return;
    Gate->ScanoutSyncUncertain = (long)((unsigned long)Gate->ScanoutSyncUncertain | Bits);
}

static __inline void Bc250WriterGateClearSyncUncertain(BC250_WRITER_GATE* Gate)
{
    if (Gate == 0) return;
    Gate->ScanoutSyncUncertain = (long)BC250_SYNC_UNCERTAIN_NONE;
}

static __inline int Bc250WriterGateIsSyncUncertain(const BC250_WRITER_GATE* Gate)
{
    if (Gate == 0) return 0;
    return (Gate->ScanoutSyncUncertain != (long)BC250_SYNC_UNCERTAIN_NONE) ? 1 : 0;
}

static __inline int Bc250DisplayReadyPictureAllowed(const BC250_DISPLAY_LIFECYCLE* State)
{
    if (State == 0) return 0;
    return (State->AccessLostFence == BC250_DISPLAY_FENCE_NONE &&
            !Bc250WriterGateIsSyncUncertain(&State->WriterGate)) ? 1 : 0;
}

static __inline unsigned long Bc250DisplayTargetDpmsOffMask(const BC250_DISPLAY_LIFECYCLE* State)
{
    if (State == 0) return 0ul;
#if defined(_MSC_VER)
    return (unsigned long)_InterlockedCompareExchange((volatile long*)&State->TargetDpmsOffMask, 0L, 0L);
#else
    return (unsigned long)__atomic_load_n(&State->TargetDpmsOffMask, __ATOMIC_SEQ_CST);
#endif
}

static __inline void Bc250DisplayTargetSetDpms(BC250_DISPLAY_LIFECYCLE* State, unsigned long TargetIndex, int On)
{
    long bit;
    if (State == 0 || TargetIndex >= (unsigned long)BC250_DISPLAY_MAX_TARGETS || TargetIndex >= 31ul)
        return;
    bit = (long)(1ul << TargetIndex);
#if defined(_MSC_VER)
    if (On != 0) (void)_InterlockedAnd(&State->TargetDpmsOffMask, ~bit);
    else (void)_InterlockedOr(&State->TargetDpmsOffMask, bit);
#else
    if (On != 0) (void)__atomic_fetch_and(&State->TargetDpmsOffMask, ~bit, __ATOMIC_SEQ_CST);
    else (void)__atomic_fetch_or(&State->TargetDpmsOffMask, bit, __ATOMIC_SEQ_CST);
#endif
}

static __inline int Bc250DisplayTargetIsDpmsOff(const BC250_DISPLAY_LIFECYCLE* State, unsigned long TargetIndex)
{
    if (State == 0 || TargetIndex >= (unsigned long)BC250_DISPLAY_MAX_TARGETS || TargetIndex >= 31ul)
        return 0;
    return ((Bc250DisplayTargetDpmsOffMask(State) & (1ul << TargetIndex)) != 0ul) ? 1 : 0;
}

static __inline int Bc250DisplayHasSiblingRunningTarget(unsigned long ActiveTargetMask,
                                                        unsigned long TargetDpmsOffMask,
                                                        unsigned long SelfTargetIndex)
{
    unsigned long selfBit = (SelfTargetIndex < 32ul) ? (1ul << SelfTargetIndex) : 0ul;
    unsigned long siblings = ActiveTargetMask & ~selfBit & ~TargetDpmsOffMask;
    return (siblings != 0ul) ? 1 : 0;
}

static __inline void Bc250DisplaySetSourceVisible(BC250_DISPLAY_LIFECYCLE* State, unsigned long SourceId, int Visible)
{
    unsigned long bit;
    if (State == 0 || SourceId >= (unsigned long)BC250_SCANOUT_SOURCES || SourceId >= 32ul)
        return;
    bit = 1ul << SourceId;
    if (Visible != 0) State->TargetVisibleMask |= bit;
    else State->TargetVisibleMask &= ~bit;
}

static __inline void Bc250DisplayClearSourceVisibility(BC250_DISPLAY_LIFECYCLE* State)
{
    if (State == 0) return;
    State->TargetVisibleMask = 0ul;
}

static __inline int Bc250DisplayAllSourcesBlanked(const BC250_DISPLAY_LIFECYCLE* State,
                                                  int LegacySourceVisible,
                                                  int DcnBlanked)
{
    if (LegacySourceVisible != 0 || DcnBlanked == 0) return 0;
    if (State != 0 && State->TargetVisibleMask != 0ul) return 0;
    return 1;
}

static __inline void Bc250DisplayLifecycleReset(BC250_DISPLAY_LIFECYCLE* State)
{
    if (State == 0) return;
    Bc250PostTargetClear(&State->PostTarget);
    State->AccessLostFence = BC250_DISPLAY_FENCE_NONE;
    State->VsyncArmedMask = 0ul;
#if defined(_MSC_VER)
    (void)_InterlockedExchange(&State->TargetDpmsOffMask, 0L);
#else
    __atomic_store_n(&State->TargetDpmsOffMask, 0L, __ATOMIC_SEQ_CST);
#endif
    State->TargetVisibleMask = 0ul;
    State->WriterGate.AdmissionClosed = BC250_WRITER_BARRIER_NONE;
    State->WriterGate.ExemptOwnerKind = 0ul;
    State->WriterGate.ScanoutSyncUncertain = (long)BC250_SYNC_UNCERTAIN_NONE;
    State->WriterGate.LifecycleEpoch = Bc250WriterGateNextEpoch(State->WriterGate.LifecycleEpoch);
    State->ReadyGateBlockedState = 0l;
}

static __inline void Bc250DisplayLifecycleSetFence(BC250_DISPLAY_LIFECYCLE* State, unsigned long FenceBits)
{
    if (State == 0) return;
    State->AccessLostFence |= FenceBits;
}

static __inline void Bc250DisplayLifecycleClearFence(BC250_DISPLAY_LIFECYCLE* State, unsigned long FenceBits)
{
    if (State == 0) return;
    State->AccessLostFence &= ~FenceBits;
}

static __inline int Bc250DisplayZeroMmioBlocked(long RetainedPowerPhase, unsigned long AccessLostFence,
                                                int PhoenixHwAccessLost)
{
    if (RetainedPowerPhase != BC250_POWER_ACTIVE ||
        AccessLostFence != BC250_DISPLAY_FENCE_NONE ||
        PhoenixHwAccessLost != 0)
        return 1;
    return 0;
}

static __inline unsigned long Bc250DisplayLifecycleOtgBitLimit(unsigned long Count)
{
    if (Count == 0ul) return 0ul;
    if (Count >= 32ul) return ~0ul;
    return (1ul << Count) - 1ul;
}

static __inline unsigned long Bc250DisplayLifecycleVsyncMask(unsigned long ActiveMask, unsigned long ArmedMask,
                                                             unsigned long OtgCount, int On)
{
    unsigned long limit = Bc250DisplayLifecycleOtgBitLimit(OtgCount);
    unsigned long mask = (On != 0) ? (ActiveMask & limit) : ((ActiveMask | ArmedMask) & limit);
    return mask != 0ul ? mask : (limit & 1ul);
}

static __inline unsigned long Bc250DisplayLifecycleApplyVsyncBit(unsigned long ArmedMask,
                                                                 unsigned long OtgIndex,
                                                                 int On)
{
    unsigned long bit = (OtgIndex < 32ul) ? (1ul << OtgIndex) : 0ul;
    return (On != 0) ? (ArmedMask | bit) : (ArmedMask & ~bit);
}

static __inline unsigned long Bc250DisplayLifecycleTrackNewVsyncBit(unsigned long NewlyArmed,
                                                                    unsigned long ArmedMask,
                                                                    unsigned long OtgIndex,
                                                                    int On)
{
    unsigned long bit = (OtgIndex < 32ul) ? (1ul << OtgIndex) : 0ul;
    if (On != 0 && (ArmedMask & bit) == 0ul) return NewlyArmed | bit;
    return NewlyArmed;
}

static __inline unsigned long Bc250DisplayLifecycleVsyncBitVal(unsigned long BitMask, int On)
{
    return (On != 0) ? BitMask : 0ul;
}

static __inline long Bc250DisplayLifecycleFirstError(long FirstErr, long Status)
{
    return (FirstErr >= 0L) ? Status : FirstErr;
}

static __inline unsigned long Bc250DisplayLifecycleRollbackMask(int On, long FirstErr, unsigned long NewlyArmed)
{
    return (On != 0 && FirstErr < 0L) ? NewlyArmed : 0ul;
}

static __inline unsigned long Bc250DisplayLifecycleInitialArmedMask(unsigned long ArmedMask,
                                                                    int VsyncArmedFlag,
                                                                    int On)
{
    if (On != 0 && VsyncArmedFlag == 0) return 0ul;
    return ArmedMask;
}

static __inline unsigned long Bc250DisplayLifecycleActivePipeMask(unsigned long ActiveMask, unsigned long PipeCount)
{
    unsigned long limit = Bc250DisplayLifecycleOtgBitLimit(PipeCount);
    unsigned long mask = ActiveMask & limit;
    return mask != 0ul ? mask : (limit & 1ul);
}

static __inline int Bc250PostTargetResolveHandover(const BC250_POST_TARGET* Recorded,
                                                   const BC250_POST_HANDOVER_QUERY* Query,
                                                   unsigned long* OutTargetId)
{
    unsigned long verifiedTarget;

    if (OutTargetId != 0) *OutTargetId = 0ul;
    if (Query == 0 || (Query->RuntimePostValid == 0 && Query->HasFirmwarePost == 0))
        return BC250_POST_HANDOVER_NO_POST;
    verifiedTarget = (Recorded != 0 && (Recorded->Flags & BC250_POST_TARGET_FLAG_VALID) != 0ul)
        ? Recorded->TargetId
        : Query->FallbackTargetId;
    if (verifiedTarget == 0ul || verifiedTarget == BC250_DISPLAY_TARGET_UNINITIALIZED)
        return BC250_POST_HANDOVER_NO_POST;
    if (Query->RequestedTargetId != BC250_DISPLAY_TARGET_UNINITIALIZED &&
        Query->RequestedTargetId != verifiedTarget)
        return BC250_POST_HANDOVER_TARGET_MISMATCH;
    if (Query->Width == 0ul || Query->Height == 0ul || Query->Pitch == 0ul ||
        Query->PhysicalAddress == 0ull ||
        (unsigned long long)Query->Width * 4ull > (unsigned long long)Query->Pitch)
        return BC250_POST_HANDOVER_INVALID_SURFACE;
    if (Recorded != 0 && (Recorded->Flags & BC250_POST_TARGET_FLAG_VALID) != 0ul &&
        (((Recorded->Flags & BC250_POST_TARGET_FLAG_RUNTIME) != 0ul) == (Query->RuntimePostValid != 0)) &&
        Recorded->ColorFormat != 0ul && Query->ColorFormat != 0ul &&
        Recorded->ColorFormat != Query->ColorFormat)
        return BC250_POST_HANDOVER_INVALID_SURFACE;
    if (OutTargetId != 0) *OutTargetId = verifiedTarget;
    return BC250_POST_HANDOVER_OK;
}

static __inline int Bc250PostTargetAdmitSystemDisplay(const BC250_DISPLAY_LIFECYCLE* Lifecycle,
                                                      long RetainedPowerPhase,
                                                      unsigned long RequestedTargetId,
                                                      unsigned long FallbackTargetId,
                                                      unsigned long* OutTargetId)
{
    unsigned long verifiedTarget;
    unsigned long fence = (Lifecycle != 0) ? Lifecycle->AccessLostFence : BC250_DISPLAY_FENCE_ACCESS_LOST;

    if (OutTargetId != 0) *OutTargetId = 0ul;
    if (Bc250DisplayZeroMmioBlocked(RetainedPowerPhase, fence, 0) != 0)
        return BC250_POST_HANDOVER_FENCED;
    verifiedTarget = (Lifecycle != 0 && (Lifecycle->PostTarget.Flags & BC250_POST_TARGET_FLAG_VALID) != 0ul)
        ? Lifecycle->PostTarget.TargetId
        : FallbackTargetId;
    if (verifiedTarget == 0ul || verifiedTarget == BC250_DISPLAY_TARGET_UNINITIALIZED)
        return BC250_POST_HANDOVER_NO_POST;
    if (RequestedTargetId != BC250_DISPLAY_TARGET_UNINITIALIZED &&
        RequestedTargetId != verifiedTarget)
        return BC250_POST_HANDOVER_TARGET_MISMATCH;
    if (OutTargetId != 0) *OutTargetId = verifiedTarget;
    return BC250_POST_HANDOVER_OK;
}

static __inline const char* Bc250PostHandoverFailureText(unsigned long HandoffAction,
                                                         unsigned long NoSinkAction,
                                                         unsigned long FailedAction,
                                                         int HandoverResult,
                                                         int NoPost)
{
    if (HandoffAction == NoSinkAction) return "no display connected";
    if (HandoffAction == FailedAction) return "the target enable failed";
    if (HandoverResult == BC250_POST_HANDOVER_TARGET_MISMATCH)
        return "the requested target does not own POST";
    if (HandoverResult == BC250_POST_HANDOVER_FENCED)
        return "hardware access is fenced";
    if (NoPost != 0 || HandoverResult == BC250_POST_HANDOVER_NO_POST)
        return "the start had no firmware display";
    if (HandoverResult == BC250_POST_HANDOVER_INVALID_SURFACE)
        return "the handoff surface is invalid";
    return "the display restore failed, see stop: display handoff";
}

static __inline void Bc250DisplayPathStateReset(unsigned long* States, unsigned long Count)
{
    unsigned long i;

    if (States == 0) return;
    for (i = 0ul; i < Count; i++) States[i] = 0ul;
}

static __inline unsigned long Bc250DisplayPathStateGet(const unsigned long* States,
                                                       unsigned long Count, int TargetIndex)
{
    if (States == 0 || TargetIndex < 0 || (unsigned long)TargetIndex >= Count)
        return 0ul;
    return States[TargetIndex];
}

static __inline void Bc250DisplayPathStateSet(unsigned long* States, unsigned long Count,
                                              int TargetIndex, unsigned long Value)
{
    if (States == 0 || TargetIndex < 0 || (unsigned long)TargetIndex >= Count)
        return;
    States[TargetIndex] = Value;
}

static __inline void Bc250StopPlanInit(BC250_STOP_PLAN* Plan, unsigned long Mode)
{
    unsigned long s;

    Plan->Mode = Mode;
    Plan->HandoverVerdict = BC250_POST_HANDOVER_OK;
    Plan->PreservedSourceId = BC250_DISPLAY_SOURCE_UNINITIALIZED;
    Plan->PreservedTargetId = 0ul;
    Plan->PreservedOtgIndex = BC250_DISPLAY_TARGET_UNINITIALIZED;
    Plan->TeardownSourceMask = 0ul;
    Plan->TeardownOtgMask = 0ul;
    Plan->PreservedSourceMask = 0ul;
    Plan->PreservedOtgMask = 0ul;
    Plan->TeardownCount = 0ul;
    Plan->AlreadyStopped = 0;
    for (s = 0ul; s < (unsigned long)BC250_SCANOUT_SOURCES; s++) {
        Plan->TeardownOrder[s] = BC250_DISPLAY_SOURCE_UNINITIALIZED;
        Plan->SourceAction[s] = BC250_SOURCE_STOP_NONE;
    }
}

static __inline unsigned long Bc250DisplayFindActivePostSource(const BC250_STOP_SOURCE_STATE* Sources,
                                                               unsigned long Bound,
                                                               unsigned long TargetId,
                                                               unsigned long PreferredSourceId)
{
    unsigned long s;

    if (Sources == 0 || TargetId == 0ul || TargetId == BC250_DISPLAY_TARGET_UNINITIALIZED)
        return BC250_DISPLAY_SOURCE_UNINITIALIZED;
    if (PreferredSourceId < Bound && Sources[PreferredSourceId].Active != 0ul &&
        Sources[PreferredSourceId].TargetId == TargetId)
        return PreferredSourceId;
    for (s = 0ul; s < Bound; s++) {
        if (Sources[s].Active != 0ul && Sources[s].TargetId == TargetId)
            return s;
    }
    return BC250_DISPLAY_SOURCE_UNINITIALIZED;
}

static __inline void Bc250DisplayResolveStopPostOwner(const BC250_DISPLAY_LIFECYCLE* State,
                                                      const BC250_STOP_REQUEST* Request,
                                                      unsigned long Bound,
                                                      BC250_STOP_PLAN* Plan)
{
    BC250_POST_HANDOVER_QUERY query;
    unsigned long targetId = 0ul;
    unsigned long src;

    if ((State->AccessLostFence & (BC250_DISPLAY_FENCE_ACCESS_LOST | BC250_DISPLAY_FENCE_D3_POWER)) != 0ul) {
        Plan->HandoverVerdict = BC250_POST_HANDOVER_FENCED;
        return;
    }
    if ((State->PostTarget.Flags & BC250_POST_TARGET_FLAG_VALID) == 0ul) {
        Plan->HandoverVerdict = BC250_POST_HANDOVER_NO_POST;
        return;
    }
    query.RequestedTargetId = Request->RequestedTargetId;
    query.FallbackTargetId = 0ul;
    query.RuntimePostValid = ((State->PostTarget.Flags & BC250_POST_TARGET_FLAG_RUNTIME) != 0ul) ? 1 : 0;
    query.HasFirmwarePost = (query.RuntimePostValid == 0) ? 1 : 0;
    query.Width = State->PostTarget.Width;
    query.Height = State->PostTarget.Height;
    query.Pitch = State->PostTarget.Pitch;
    query.ColorFormat = State->PostTarget.ColorFormat;
    query.PhysicalAddress = State->PostTarget.PhysicalAddress;
    Plan->HandoverVerdict = Bc250PostTargetResolveHandover(&State->PostTarget, &query, &targetId);
    if (Plan->HandoverVerdict != BC250_POST_HANDOVER_OK) return;
    src = Bc250DisplayFindActivePostSource(Request->Sources, Bound, targetId, State->PostTarget.SourceId);
    if (src >= Bound) {
        Plan->HandoverVerdict = BC250_POST_HANDOVER_NO_POST;
        return;
    }
    Plan->PreservedSourceId = src;
    Plan->PreservedTargetId = targetId;
    Plan->PreservedOtgIndex = Request->Sources[src].OtgIndex;
    Plan->PreservedSourceMask = 1ul << src;
    if (Plan->PreservedOtgIndex < 32ul)
        Plan->PreservedOtgMask = 1ul << Plan->PreservedOtgIndex;
}

static __inline int Bc250DisplayPlanStop(const BC250_DISPLAY_LIFECYCLE* State,
                                         const BC250_STOP_REQUEST* Request,
                                         BC250_STOP_PLAN* Plan)
{
    unsigned long bound, s;

    if (Plan == 0) return 0;
    Bc250StopPlanInit(Plan, (Request != 0) ? Request->Mode : BC250_STOP_MODE_ORDINARY);
    if (State == 0 || Request == 0) {
        Plan->HandoverVerdict = BC250_POST_HANDOVER_NO_POST;
        return 0;
    }
    if ((State->AccessLostFence & BC250_DISPLAY_FENCE_STOPPED) != 0ul ||
        (Request->Mode == BC250_STOP_MODE_D3_SUSPEND &&
         (State->AccessLostFence & BC250_DISPLAY_FENCE_D3_POWER) != 0ul)) {
        Plan->AlreadyStopped = 1;
        Plan->HandoverVerdict = (Request->Mode == BC250_STOP_MODE_POST_RELEASE)
            ? BC250_POST_HANDOVER_FENCED
            : BC250_POST_HANDOVER_OK;
        return 1;
    }
    bound = (Request->Sources != 0) ? Request->SourceCount : 0ul;
    if (bound > (unsigned long)BC250_SCANOUT_SOURCES)
        bound = (unsigned long)BC250_SCANOUT_SOURCES;
    if (Request->Mode == BC250_STOP_MODE_POST_RELEASE)
        Bc250DisplayResolveStopPostOwner(State, Request, bound, Plan);
    for (s = 0ul; s < bound; s++) {
        if (Request->Sources[s].Active == 0ul) continue;
        if (s == Plan->PreservedSourceId) {
            Plan->SourceAction[s] = BC250_SOURCE_STOP_PRESERVE_POST;
            continue;
        }
        Plan->SourceAction[s] = BC250_SOURCE_STOP_TEARDOWN;
        Plan->TeardownSourceMask |= (1ul << s);
        if (Request->Sources[s].OtgIndex < 32ul)
            Plan->TeardownOtgMask |= (1ul << Request->Sources[s].OtgIndex);
        Plan->TeardownOrder[Plan->TeardownCount++] = s;
    }
    Plan->TeardownOtgMask &= ~Plan->PreservedOtgMask;
    return 1;
}

static __inline int Bc250DisplayApplyStopPlan(BC250_DISPLAY_LIFECYCLE* State, const BC250_STOP_PLAN* Plan)
{
    if (State == 0 || Plan == 0 || Plan->AlreadyStopped != 0) return 0;
    State->VsyncArmedMask = 0ul;
    if (Plan->Mode == BC250_STOP_MODE_D3_SUSPEND) {
        Bc250DisplayLifecycleSetFence(State, BC250_DISPLAY_FENCE_D3_POWER);
        return 1;
    }
    Bc250PostTargetDropCpuMap(&State->PostTarget);
    Bc250DisplayLifecycleSetFence(State, BC250_DISPLAY_FENCE_STOPPED);
    return 1;
}

static __inline int Bc250DisplayLifecycleResumeD0(BC250_DISPLAY_LIFECYCLE* State, long RetainedPowerPhase)
{
    if (State == 0 || RetainedPowerPhase != BC250_POWER_ACTIVE) return 0;
    if ((State->AccessLostFence & (BC250_DISPLAY_FENCE_ACCESS_LOST | BC250_DISPLAY_FENCE_STOPPED)) != 0ul)
        return 0;
    Bc250DisplayLifecycleClearFence(State, BC250_DISPLAY_FENCE_D3_POWER);
    return 1;
}

#endif /* BC250_DISPLAY_LIFECYCLE_H */
