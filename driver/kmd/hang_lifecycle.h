/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure-C, WDK-free multi-adapter refcount state machine for the driver-wide hang detector.
 *
 * The hang detector monitors system-wide thread starvation (g_Bc250Progress) rather than a
 * single GPU's registers, so one heartbeat thread and timer serve all started full-WDDM
 * adapters. Refcounting ensures stopping adapter B never tears down the detector while
 * adapter A is still running, and a power transition on one adapter pauses judging until
 * every active adapter is back in D0 (or stops while paused).
 *
 * Caller serializes all transitions under a PASSIVE_LEVEL mutex (g_HangLock). */
#ifndef BC250_HANG_LIFECYCLE_H
#define BC250_HANG_LIFECYCLE_H

#if defined(_MSC_VER)
#define BC250_HANG_LC_INLINE static __inline
#else
#define BC250_HANG_LC_INLINE static inline
#endif

typedef struct _BC250_HANG_LIFECYCLE {
    unsigned ActiveAdapters;
    unsigned PausedAdapters;
    int      Created;
} BC250_HANG_LIFECYCLE;

typedef struct _BC250_HANG_ADAPTER_CLAIM {
    unsigned char Claimed;
    unsigned char Paused;
} BC250_HANG_ADAPTER_CLAIM;

/* Return values for Bc250HangClaimBegin:
 *   -1: adapter already holds a claim (no-op)
 *    0: detector already created; adapter claim recorded immediately
 *    1: detector not created yet; caller should create thread/timer/callback and then call
 *       Bc250HangClaimCreated on success (or leave state untouched on refusal/error). */
BC250_HANG_LC_INLINE int Bc250HangClaimBegin(
    BC250_HANG_LIFECYCLE* lc,
    BC250_HANG_ADAPTER_CLAIM* claim,
    int* outWatchActive)
{
    if (outWatchActive != 0) *outWatchActive = 0;
    if (lc == 0 || claim == 0 || claim->Claimed != 0u) return -1;
    if (!lc->Created) return 1;
    lc->ActiveAdapters++;
    claim->Claimed = 1u;
    claim->Paused = 0u;
    if (outWatchActive != 0) *outWatchActive = (lc->PausedAdapters == 0u) ? 1 : 0;
    return 0;
}

/* Complete a 0 -> 1 detector creation started by Bc250HangClaimBegin() == 1. */
BC250_HANG_LC_INLINE void Bc250HangClaimCreated(
    BC250_HANG_LIFECYCLE* lc,
    BC250_HANG_ADAPTER_CLAIM* claim)
{
    if (lc == 0 || claim == 0) return;
    lc->Created = 1;
    lc->ActiveAdapters = 1u;
    lc->PausedAdapters = 0u;
    claim->Claimed = 1u;
    claim->Paused = 0u;
}

/* Release an adapter's claim (StopDevice / RemoveDevice).
 * Returns 1 when the last active adapter left and the caller must tear down the detector;
 * returns 0 otherwise (no-op if not claimed, or other adapters remain active). */
BC250_HANG_LC_INLINE int Bc250HangRelease(
    BC250_HANG_LIFECYCLE* lc,
    BC250_HANG_ADAPTER_CLAIM* claim,
    int* outWatchActive,
    int* outReprime)
{
    int wasPaused;
    if (outWatchActive != 0) *outWatchActive = 0;
    if (outReprime != 0) *outReprime = 0;
    if (lc == 0 || claim == 0 || claim->Claimed == 0u) return 0;

    wasPaused = (claim->Paused != 0u) ? 1 : 0;
    claim->Claimed = 0u;
    claim->Paused = 0u;
    if (wasPaused && lc->PausedAdapters > 0u) lc->PausedAdapters--;
    if (lc->ActiveAdapters > 0u) lc->ActiveAdapters--;

    if (lc->ActiveAdapters == 0u) {
        int needTeardown = lc->Created ? 1 : 0;
        lc->Created = 0;
        lc->PausedAdapters = 0u;
        return needTeardown;
    }

    if (lc->Created) {
        int activeNow = (lc->PausedAdapters == 0u) ? 1 : 0;
        if (outWatchActive != 0) *outWatchActive = activeNow;
        if (outReprime != 0) *outReprime = (wasPaused && activeNow) ? 1 : 0;
    }
    return 0;
}

/* Pause judging while an active adapter leaves D0. Returns 1 when judging should be paused. */
BC250_HANG_LC_INLINE int Bc250HangPause(
    BC250_HANG_LIFECYCLE* lc,
    BC250_HANG_ADAPTER_CLAIM* claim)
{
    if (lc == 0 || claim == 0 || !lc->Created || claim->Claimed == 0u || claim->Paused != 0u)
        return 0;
    claim->Paused = 1u;
    lc->PausedAdapters++;
    return 1;
}

/* Resume judging when an adapter returns to D0. Returns 1 only when every active adapter is
 * back in D0 (PausedAdapters == 0), keeping judging paused if another adapter is still out of D0. */
BC250_HANG_LC_INLINE int Bc250HangResume(
    BC250_HANG_LIFECYCLE* lc,
    BC250_HANG_ADAPTER_CLAIM* claim)
{
    if (lc == 0 || claim == 0 || !lc->Created || claim->Claimed == 0u || claim->Paused == 0u)
        return 0;
    claim->Paused = 0u;
    if (lc->PausedAdapters > 0u) lc->PausedAdapters--;
    return (lc->ActiveAdapters > 0u && lc->PausedAdapters == 0u) ? 1 : 0;
}

/* DriverUnload safety net: force teardown if any adapter left the detector running. */
BC250_HANG_LC_INLINE int Bc250HangForceUnload(BC250_HANG_LIFECYCLE* lc)
{
    int needTeardown;
    if (lc == 0) return 0;
    needTeardown = lc->Created ? 1 : 0;
    lc->Created = 0;
    lc->ActiveAdapters = 0u;
    lc->PausedAdapters = 0u;
    return needTeardown;
}

#endif /* BC250_HANG_LIFECYCLE_H */
