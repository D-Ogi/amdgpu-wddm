/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* otg_vsync.h - per-timing-generator (OTG) VSync routing, epoch, and clone latch state.
 *
 * Each timing generator carries an explicit 3-state lifecycle (UNBOUND / STOPPED / RUNNING), its Windows
 * VidPnTargetId, feeding VidPnSourceId, strictly monotonic non-zero RouteGen token, one atomic PendingAckGen
 * handoff from ISR to DPC, and a self-validating LatchedGenToken (0 = unlatched; even PrimarySequence | 1u =
 * latched under L). Binding, unbinding, retargeting, running-state transitions, and hardware epoch invalidation
 * advance RouteGen under L without ever resetting it to zero and clear clone latches for affected sources.
 *
 * The including file supplies the Windows types and interlocked primitives. The driver and host tests share this
 * single definition. */
#ifndef BC250_OTG_VSYNC_H
#define BC250_OTG_VSYNC_H

#ifndef BC250_OTG_COUNT
#define BC250_OTG_COUNT 4u
#endif
typedef char bc250_otg_count_limit_check[
    (BC250_OTG_COUNT >= 1u && BC250_OTG_COUNT <= 31u) ? 1 : -1];

typedef enum _BC250_OTG_STATE {
    BC250_OTG_UNBOUND = 0,
    BC250_OTG_STOPPED = 1,
    BC250_OTG_RUNNING = 2
} BC250_OTG_STATE;

typedef struct _BC250_OTG_VSYNC {
    BC250_OTG_STATE State;          /* UNBOUND / STOPPED / RUNNING; written under L */
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId;
    ULONG SourceId;
    volatile LONG RouteGen;         /* strictly monotonic non-zero token (0 only before first bind; skips 0 on wrap) */
    volatile LONG PendingAckGen;    /* 0 = no pending ACK; single atomic (pending + RouteGen) handoff from ISR to DPC */
    volatile LONG EpochInvalidationPending; /* 0 = clean; 1 = failed WddmOtgInvalidateEpoch awaits flush under L */
    ULONG LatchedGenToken;          /* 0 = not latched; (even PrimarySequence | 1u) = latched under L */
    LARGE_INTEGER SoftwareLastQpc;  /* per-OTG software timer phase when VidPnFlipEnabled == 0 */
} BC250_OTG_VSYNC;

static __inline BOOLEAN Bc250OtgIsBound(const BC250_OTG_VSYNC* Otg)
{
    return (Otg != NULL && Otg->State != BC250_OTG_UNBOUND) ? TRUE : FALSE;
}

static __inline BOOLEAN Bc250OtgIsRunning(const BC250_OTG_VSYNC* Otg)
{
    return (Otg != NULL && Otg->State == BC250_OTG_RUNNING) ? TRUE : FALSE;
}

static __inline BOOLEAN Bc250OtgInvalidationPending(const BC250_OTG_VSYNC* Otg)
{
    return (Otg != NULL &&
            InterlockedCompareExchange((volatile LONG*)&Otg->EpochInvalidationPending, 0, 0) != 0) ? TRUE : FALSE;
}

static __inline BOOLEAN Bc250OtgAnyInvalidationPending(const BC250_OTG_VSYNC* Otgs)
{
    ULONG k;

    if (Otgs == NULL) return FALSE;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        if (Bc250OtgInvalidationPending(&Otgs[k])) return TRUE;
    }
    return FALSE;
}

static __inline void Bc250OtgMarkInvalidationPending(BC250_OTG_VSYNC* Otgs, ULONG OtgIndex)
{
    if (Otgs == NULL || OtgIndex >= BC250_OTG_COUNT) return;
    InterlockedExchange(&Otgs[OtgIndex].EpochInvalidationPending, 1);
}

static __inline BOOLEAN Bc250OtgHasLatched(const BC250_OTG_VSYNC* Otg)
{
    return (Otg != NULL && Otg->LatchedGenToken != 0u) ? TRUE : FALSE;
}

static __inline BOOLEAN Bc250OtgLatchedMatches(const BC250_OTG_VSYNC* Otg, ULONG Sequence)
{
    return (Otg != NULL && (Sequence & 1u) == 0u && Otg->LatchedGenToken == (Sequence | 1u)) ? TRUE : FALSE;
}

static __inline LONG Bc250OtgNextGen(LONG Current)
{
    ULONG next = (ULONG)Current + 1u;
    if (next == 0u) next = 1u;
    return (LONG)next;
}

static __inline void Bc250OtgClearSourceLatches(BC250_OTG_VSYNC* Otgs, ULONG SourceId)
{
    ULONG k;

    if (Otgs == NULL) return;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        if (Bc250OtgIsBound(&Otgs[k]) && Otgs[k].SourceId == SourceId)
            Otgs[k].LatchedGenToken = 0u;
    }
}

static __inline void Bc250OtgRecordLatch(BC250_OTG_VSYNC* Otg, ULONG Sequence)
{
    if (Otg == NULL || (Sequence & 1u) != 0u) return;
    Otg->LatchedGenToken = Sequence | 1u;
}

static __inline ULONG Bc250OtgRunningCloneCount(const BC250_OTG_VSYNC* Otgs, ULONG SourceId)
{
    ULONG k, count = 0u;

    if (Otgs == NULL) return 0u;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        if (Bc250OtgIsRunning(&Otgs[k]) && Otgs[k].SourceId == SourceId) count++;
    }
    return count;
}

static __inline BOOLEAN Bc250OtgAllRunningLatched(const BC250_OTG_VSYNC* Otgs, ULONG SourceId, ULONG Sequence)
{
    ULONG k, count = 0u;
    const ULONG token = Sequence | 1u;

    if (Otgs == NULL || (Sequence & 1u) != 0u) return FALSE;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        if (!Bc250OtgIsRunning(&Otgs[k]) || Otgs[k].SourceId != SourceId) continue;
        count++;
        if (Bc250OtgInvalidationPending(&Otgs[k]) || Otgs[k].LatchedGenToken != token) return FALSE;
    }
    return count > 0u ? TRUE : FALSE;
}

static __inline void Bc250OtgSetActiveBit(volatile LONG* ActiveMask, ULONG OtgIndex)
{
    LONG cur, next;
    do {
        cur = InterlockedCompareExchange(ActiveMask, 0, 0);
        next = (LONG)((ULONG)cur | (1u << OtgIndex));
    } while (InterlockedCompareExchange(ActiveMask, next, cur) != cur);
}

/* Caller must hold interrupt lock L (or run strictly before interrupts / after DPC teardown)
 * because this mutates OTG state/epoch and clears sibling LatchedGenToken entries. */
static __inline void Bc250OtgBindWithState(BC250_OTG_VSYNC* Otgs, volatile LONG* ActiveMask, ULONG OtgIndex,
                                           D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId, ULONG SourceId,
                                           BOOLEAN Running)
{
    BC250_OTG_VSYNC* otg;
    BOOLEAN wasBound;
    ULONG oldSourceId;
    LONG nextGen;

    if (Otgs == NULL || ActiveMask == NULL || OtgIndex >= BC250_OTG_COUNT) return;
    otg = &Otgs[OtgIndex];
    wasBound = Bc250OtgIsBound(otg);
    oldSourceId = otg->SourceId;
    otg->TargetId = TargetId;
    otg->SourceId = SourceId;
    nextGen = Bc250OtgNextGen(InterlockedCompareExchange(&otg->RouteGen, 0, 0));
    InterlockedExchange(&otg->RouteGen, nextGen);
    InterlockedExchange(&otg->PendingAckGen, 0);
    InterlockedExchange(&otg->EpochInvalidationPending, 0);
    otg->LatchedGenToken = 0u;
    otg->SoftwareLastQpc.QuadPart = 0;
    otg->State = Running ? BC250_OTG_RUNNING : BC250_OTG_STOPPED;
    Bc250OtgSetActiveBit(ActiveMask, OtgIndex);
    Bc250OtgClearSourceLatches(Otgs, SourceId);
    if (wasBound && oldSourceId != SourceId)
        Bc250OtgClearSourceLatches(Otgs, oldSourceId);
}

static __inline void Bc250OtgBind(BC250_OTG_VSYNC* Otgs, volatile LONG* ActiveMask, ULONG OtgIndex,
                                  D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId, ULONG SourceId)
{
    Bc250OtgBindWithState(Otgs, ActiveMask, OtgIndex, TargetId, SourceId, TRUE);
}

/* Caller must hold interrupt lock L (or run strictly before interrupts / after DPC teardown).
 * Unbinds one OTG and advances its RouteGen without clearing sibling clone LatchedGenToken entries. */
static __inline void Bc250OtgUnbindOne(BC250_OTG_VSYNC* Otgs, volatile LONG* ActiveMask, ULONG OtgIndex)
{
    BC250_OTG_VSYNC* otg;
    ULONG mask;
    LONG nextGen;

    if (Otgs == NULL || ActiveMask == NULL || OtgIndex >= BC250_OTG_COUNT) return;
    otg = &Otgs[OtgIndex];
    mask = (ULONG)InterlockedCompareExchange(ActiveMask, 0, 0) & ~(1u << OtgIndex);
    InterlockedExchange(ActiveMask, (LONG)mask);
    otg->State = BC250_OTG_UNBOUND;
    otg->LatchedGenToken = 0u;
    nextGen = Bc250OtgNextGen(InterlockedCompareExchange(&otg->RouteGen, 0, 0));
    InterlockedExchange(&otg->RouteGen, nextGen);
    InterlockedExchange(&otg->PendingAckGen, 0);
    InterlockedExchange(&otg->EpochInvalidationPending, 0);
    otg->SoftwareLastQpc.QuadPart = 0;
}

/* Caller must hold interrupt lock L (or run strictly before interrupts / after DPC teardown)
 * because this mutates OTG state/epoch and clears sibling LatchedGenToken entries for oldSourceId. */
static __inline void Bc250OtgUnbind(BC250_OTG_VSYNC* Otgs, volatile LONG* ActiveMask, ULONG OtgIndex)
{
    BC250_OTG_VSYNC* otg;
    ULONG oldSourceId;
    BOOLEAN wasBound;

    if (Otgs == NULL || ActiveMask == NULL || OtgIndex >= BC250_OTG_COUNT) return;
    otg = &Otgs[OtgIndex];
    wasBound = Bc250OtgIsBound(otg);
    oldSourceId = otg->SourceId;
    Bc250OtgUnbindOne(Otgs, ActiveMask, OtgIndex);
    if (wasBound)
        Bc250OtgClearSourceLatches(Otgs, oldSourceId);
}

/* Caller must hold interrupt lock L (or run strictly before interrupts / after DPC teardown)
 * because this mutates OTG state/epoch and clears sibling LatchedGenToken entries for SourceId. */
static __inline void Bc250OtgSetRunning(BC250_OTG_VSYNC* Otgs, ULONG OtgIndex, BOOLEAN Running)
{
    BC250_OTG_VSYNC* otg;
    BC250_OTG_STATE nextState;
    LONG nextGen;

    if (Otgs == NULL || OtgIndex >= BC250_OTG_COUNT) return;
    otg = &Otgs[OtgIndex];
    if (!Bc250OtgIsBound(otg)) return;
    nextState = Running ? BC250_OTG_RUNNING : BC250_OTG_STOPPED;
    if (otg->State == nextState) return;
    otg->State = nextState;
    nextGen = Bc250OtgNextGen(InterlockedCompareExchange(&otg->RouteGen, 0, 0));
    InterlockedExchange(&otg->RouteGen, nextGen);
    InterlockedExchange(&otg->PendingAckGen, 0);
    otg->SoftwareLastQpc.QuadPart = 0;
    Bc250OtgClearSourceLatches(Otgs, otg->SourceId);
}

/* Caller must hold interrupt lock L (or run strictly before interrupts / after DPC teardown)
 * because this advances RouteGen, clears PendingAckGen, and clears sibling LatchedGenToken entries. */
static __inline void Bc250OtgInvalidateEpoch(BC250_OTG_VSYNC* Otgs, ULONG OtgIndex)
{
    BC250_OTG_VSYNC* otg;
    LONG nextGen;

    if (Otgs == NULL || OtgIndex >= BC250_OTG_COUNT) return;
    otg = &Otgs[OtgIndex];
    nextGen = Bc250OtgNextGen(InterlockedCompareExchange(&otg->RouteGen, 0, 0));
    InterlockedExchange(&otg->RouteGen, nextGen);
    InterlockedExchange(&otg->PendingAckGen, 0);
    otg->LatchedGenToken = 0u;
    if (Bc250OtgIsBound(otg))
        Bc250OtgClearSourceLatches(Otgs, otg->SourceId);
    InterlockedExchange(&otg->EpochInvalidationPending, 0);
}

/* Caller must hold interrupt lock L (or run strictly before interrupts / after DPC teardown). */
static __inline void Bc250OtgInvalidateAll(BC250_OTG_VSYNC* Otgs)
{
    ULONG k;

    if (Otgs == NULL) return;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
        Bc250OtgInvalidateEpoch(Otgs, k);
}

/* Caller must hold interrupt lock L (or run strictly before interrupts / after DPC teardown). */
static __inline void Bc250OtgFlushPendingLocked(BC250_OTG_VSYNC* Otgs)
{
    ULONG k;

    if (Otgs == NULL) return;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        if (Bc250OtgInvalidationPending(&Otgs[k]))
            Bc250OtgInvalidateEpoch(Otgs, k);
    }
}

static __inline BOOLEAN Bc250OtgAckIsr(BC250_OTG_VSYNC* Otg)
{
    LONG gen;

    if (!Bc250OtgIsRunning(Otg) || Bc250OtgInvalidationPending(Otg)) return FALSE;
    gen = Otg->RouteGen;
    if (gen == 0) return FALSE;
    InterlockedExchange(&Otg->PendingAckGen, gen);
    return TRUE;
}

static __inline LONG Bc250OtgFindByTarget(const BC250_OTG_VSYNC* Otgs, ULONG ActiveMask,
                                          D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId)
{
    ULONG k;

    if (Otgs == NULL) return -1;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        if ((ActiveMask & (1u << k)) != 0u && Bc250OtgIsBound(&Otgs[k]) && Otgs[k].TargetId == TargetId)
            return (LONG)k;
    }
    return -1;
}

/* Counts distinct VidPn sources currently driven by at least one running OTG (a 1-source clone on 2 OTGs
 * counts as 1 active source). Writes SingleActiveSource when activeCount == 1, else 0. */
static __inline ULONG Bc250OtgActiveSourceTopology(const BC250_OTG_VSYNC* Otgs, ULONG ActiveMask,
                                                   ULONG SourceCount, ULONG* SingleActiveSource)
{
    ULONG sourceMask = 0u;
    ULONG activeCount = 0u;
    ULONG singleSource = 0u;
    ULONG k;

    if (SingleActiveSource != NULL) *SingleActiveSource = 0u;
    if (Otgs == NULL || SourceCount == 0u) return 0u;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        ULONG sid;
        if ((ActiveMask & (1u << k)) == 0u) continue;
        if (!Bc250OtgIsRunning(&Otgs[k])) continue;
        sid = Otgs[k].SourceId;
        if (sid >= SourceCount || sid >= 31u) continue;
        if ((sourceMask & (1u << sid)) == 0u)
        {
            sourceMask |= (1u << sid);
            singleSource = sid;
            activeCount++;
        }
    }
    if (SingleActiveSource != NULL)
        *SingleActiveSource = (activeCount == 1u) ? singleSource : 0u;
    return activeCount;
}

/* Count all bound (RUNNING or STOPPED) OTGs currently assigned to SourceId. */
static __inline ULONG Bc250OtgBoundCloneCount(const BC250_OTG_VSYNC* Otgs, ULONG SourceId)
{
    ULONG count = 0u, k;

    if (Otgs == NULL) return 0u;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        if (Bc250OtgIsBound(&Otgs[k]) && Otgs[k].SourceId == SourceId)
            count++;
    }
    return count;
}

/* Returns the bound TargetId for SourceId (even when the OTG is STOPPED), or Fallback when unbound. */
static __inline D3DDDI_VIDEO_PRESENT_TARGET_ID Bc250OtgBoundTargetForSource(
    const BC250_OTG_VSYNC* Otgs, ULONG SourceId, D3DDDI_VIDEO_PRESENT_TARGET_ID Fallback)
{
    ULONG k;

    if (Otgs == NULL) return Fallback;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        if (Bc250OtgIsBound(&Otgs[k]) && Otgs[k].SourceId == SourceId)
            return Otgs[k].TargetId;
    }
    return Fallback;
}

/* Returns a RUNNING TargetId for SourceId, falling back to any bound target or Fallback. */
static __inline D3DDDI_VIDEO_PRESENT_TARGET_ID Bc250OtgRunningTargetForSource(
    const BC250_OTG_VSYNC* Otgs, ULONG SourceId, D3DDDI_VIDEO_PRESENT_TARGET_ID Fallback)
{
    ULONG k;

    if (Otgs == NULL) return Fallback;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        if (Bc250OtgIsRunning(&Otgs[k]) && Otgs[k].SourceId == SourceId)
            return Otgs[k].TargetId;
    }
    return Bc250OtgBoundTargetForSource(Otgs, SourceId, Fallback);
}

/* Bitmask of child target slots (TargetId - FirstUid) currently driven by at least one RUNNING OTG. */
static __inline ULONG Bc250OtgRunningTargetSlotMask(const BC250_OTG_VSYNC* Otgs,
                                                    ULONG FirstUid,
                                                    ULONG MaxTargets)
{
    ULONG mask = 0u, k;
    const ULONG limit = (MaxTargets < 32u) ? MaxTargets : 32u;

    if (Otgs == NULL) return 0u;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        ULONG tid, slot;
        if (!Bc250OtgIsRunning(&Otgs[k])) continue;
        tid = (ULONG)Otgs[k].TargetId;
        if (tid < FirstUid) continue;
        slot = tid - FirstUid;
        if (slot < limit) mask |= (1u << slot);
    }
    return mask;
}

#endif
