/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The decision of one path of DxgkDdiSetTimingsFromVidPn (docs/archive/design/set-timings-from-vidpn.md, "The DDI
 * adapter" and "The mapping of the path fields"): the request to the commit interface, and the TargetState, the glitch
 * values and the output flags that the outcome of that request gives. Plain C without WDK types and with no kernel
 * call, so the rules are tested on the development PC (driver/kmd/test/set_timings_test.c, the 'set-timings' gates of
 * tools/quality/quick.ps1). The decision is for every display core: the commit interface of the core does the work
 * and returns an outcome record; nothing here knows a register or a board.
 *
 * The contract, from the sources in the order they win:
 *   - WDK 10.0.26100 shared/d3dkmddi.h:9102-9145 (DXGK_PATH_UPDATE, DXGK_GLITCH_CAUSE, DXGK_GLITCH_EFFECT,
 *     DXGK_GLITCH_DURATION) and 9156-9219 (DXGK_SET_TIMING_PATH_INFO). The C build has no enumerators of these
 *     types, so the values are named here.
 *   - d3dkmddi.md:28364 (DXGK_SET_TIMING_RESULTS): "Any update to an active path requires that a LinkConfiguration*
 *     change be reported". ConnectionStatusChanges is for TargetStatus and MonitorStatus changes only.
 *   - DXGK_CONNECTION_CHANGE: an unchanged target state is a copy of the last one, with the same identifier.
 *   - dxgkrnl 26100.9974 of the development PC, static reading (VIDPN_MGR::CheckDdiSetTimingsViolationOnPathInfo):
 *     after a successful call, TargetState must have an identifier other than 0 and a status of 12, 13 or 14, and a
 *     REMOVED path must report 14. A violation records 0xC0000183 for the source. For a CommitVidPn driver dxgkrnl
 *     fills a changed path with TIMING_CHANGE, SYNC_LOSS and MULTI_FRAME. With PreserveInherited, a result other
 *     than 14 with cause 255 makes dxgkrnl turn the source invisible.
 *
 * The rules of this decision (design decisions):
 *   - Each path with a request (ADDED, MODIFIED, REMOVED, a change of Active, PreserveInherited) gets a new link
 *     change, also when the commit writes nothing. A path with no request gets a copy of the last link change of
 *     its target, or a new LinkConfigurationSucceeded when the start has none.
 *   - The commit completes each request in the call, so no path reports LinkConfigurationStarted.
 *   - A REMOVED path always reports LinkConfigurationSucceeded, as dxgkrnl requires.
 *   - Nothing written: glitch 255, 255, 255. A write: the values of the commit, else those that dxgkrnl gives a
 *     changed path. A failure: DRIVER_ERROR. */
#pragma once

#include "connection_change.h"

/* DXGK_PATH_UPDATE (d3dkmddi.h:9102-9107). */
#define WDDM_PATH_UPDATE_UNMODIFIED 0ul
#define WDDM_PATH_UPDATE_ADDED      1ul
#define WDDM_PATH_UPDATE_MODIFIED   2ul
#define WDDM_PATH_UPDATE_REMOVED    3ul

/* DXGK_GLITCH_CAUSE (d3dkmddi.h:9116-9125). */
#define WDDM_GLITCH_CAUSE_DRIVER_ERROR        0u
#define WDDM_GLITCH_CAUSE_TIMING_CHANGE       1u
#define WDDM_GLITCH_CAUSE_PIPELINE_CHANGE     2u
#define WDDM_GLITCH_CAUSE_MEMORY_TIMING       3u
#define WDDM_GLITCH_CAUSE_ENCODER_RECONFIG    4u
#define WDDM_GLITCH_CAUSE_MODIFIED_WIRE_USAGE 5u
#define WDDM_GLITCH_CAUSE_METADATA_CHANGE     6u
#define WDDM_GLITCH_CAUSE_NONE                255u

/* DXGK_GLITCH_EFFECT (d3dkmddi.h:9128-9135). */
#define WDDM_GLITCH_EFFECT_SYNC_LOSS          0u
#define WDDM_GLITCH_EFFECT_GARBAGE_CONTENT    1u
#define WDDM_GLITCH_EFFECT_STALE_CONTENT      2u
#define WDDM_GLITCH_EFFECT_BLACK_CONTENT      3u
#define WDDM_GLITCH_EFFECT_DEGRADED_CONTENT   4u
#define WDDM_GLITCH_EFFECT_SEAMLESS           255u

/* DXGK_GLITCH_DURATION (d3dkmddi.h:9138-9145). */
#define WDDM_GLITCH_DURATION_INDEFINITE       0u
#define WDDM_GLITCH_DURATION_MULTI_FRAME      1u
#define WDDM_GLITCH_DURATION_SINGLE_FRAME     2u
#define WDDM_GLITCH_DURATION_MULTI_LINE       3u
#define WDDM_GLITCH_DURATION_SINGLE_LINE      4u
#define WDDM_GLITCH_DURATION_NONE             255u

/* The request of one path to the commit interface. */
#define WDDM_TIMING_REQUEST_NONE      0ul  /* UNMODIFIED with no change of Active */
#define WDDM_TIMING_REQUEST_SET       1ul  /* ADDED or MODIFIED: the pinned source and target modes */
#define WDDM_TIMING_REQUEST_KEEP      2ul  /* PreserveInherited: keep the firmware timing, write nothing if possible */
#define WDDM_TIMING_REQUEST_DETACH    3ul  /* REMOVED */
#define WDDM_TIMING_REQUEST_POWER_OFF 4ul  /* UNMODIFIED, Active from 1 to 0 */
#define WDDM_TIMING_REQUEST_POWER_ON  5ul  /* UNMODIFIED, Active from 0 to 1 */
#define WDDM_TIMING_REQUEST_INVALID   6ul  /* an update value that the contract does not define */

/* The result in the outcome record of the commit interface. */
#define WDDM_TIMING_NO_WRITE         0ul  /* the request is done and the hardware did not change */
#define WDDM_TIMING_WRITTEN          1ul  /* the request is done and the hardware changed */
#define WDDM_TIMING_REFUSED          2ul  /* the request cannot be done; the hardware did not change */
#define WDDM_TIMING_FAILED_RECOVERED 3ul  /* the write failed and the previous mode is back */
#define WDDM_TIMING_FAILED_OFF       4ul  /* the write failed and the link is off */
#define WDDM_TIMING_INCOMPLETE       5ul  /* the change is on the wire, and the committed state is not settled */

typedef struct _WDDM_TIMING_OUTCOME {
    unsigned long Result;             /* WDDM_TIMING_* result */
    unsigned char HasGlitch;          /* the three values below are those of the write */
    unsigned char GlitchCause;
    unsigned char GlitchEffect;
    unsigned char GlitchDuration;
    unsigned char PlaneCapsChanged;   /* the plane capabilities of the source changed (RecheckMPO) */
} WDDM_TIMING_OUTCOME;

typedef struct _WDDM_TIMING_GLITCH {
    unsigned char Cause;
    unsigned char Effect;
    unsigned char Duration;
} WDDM_TIMING_GLITCH;

/* Update: VidPnPathUpdates. Active: Input.Active of this call. WasActive: Active of the last call on the path (0 for a
 * path that the start did not enable). Preserve: Input.PreserveInherited. */
static __inline unsigned long WddmTimingRequest(unsigned long Update, int Active, int WasActive, int Preserve)
{
    if (Update > WDDM_PATH_UPDATE_REMOVED) return WDDM_TIMING_REQUEST_INVALID;
    if (Update == WDDM_PATH_UPDATE_REMOVED) return WDDM_TIMING_REQUEST_DETACH;
    if (Preserve) return WDDM_TIMING_REQUEST_KEEP;
    if (Update != WDDM_PATH_UPDATE_UNMODIFIED) return WDDM_TIMING_REQUEST_SET;
    if (WasActive && !Active) return WDDM_TIMING_REQUEST_POWER_OFF;
    if (!WasActive && Active) return WDDM_TIMING_REQUEST_POWER_ON;
    return WDDM_TIMING_REQUEST_NONE;
}

/* TargetState of the path. Returns the result of the link append (WDDM_CONNECTION_QUEUED, _REFUSED or _INVALID), or
 * WDDM_CONNECTION_EQUAL for a copy of the last link change. *State is valid unless the result is
 * WDDM_CONNECTION_INVALID. */
static __inline int WddmTimingTargetState(WDDM_CONNECTION_QUEUE* Queue, unsigned long TargetId, unsigned long Request,
                                          const WDDM_TIMING_OUTCOME* Outcome, WDDM_CONNECTION_CHANGE* State)
{
    int succeeded;
    if (Request == WDDM_TIMING_REQUEST_NONE) {
        if (WddmConnectionLastLink(Queue, TargetId, State)) return WDDM_CONNECTION_EQUAL;
        return WddmConnectionAppendLink(Queue, TargetId, 1, State);
    }
    if (Request == WDDM_TIMING_REQUEST_DETACH) succeeded = 1;
    else if (Request == WDDM_TIMING_REQUEST_INVALID) succeeded = 0;
    else succeeded = Outcome->Result == WDDM_TIMING_NO_WRITE || Outcome->Result == WDDM_TIMING_WRITTEN;
    return WddmConnectionAppendLink(Queue, TargetId, succeeded, State);
}

/* DiagnosticInfo of the path. */
static __inline WDDM_TIMING_GLITCH WddmTimingGlitch(unsigned long Request, const WDDM_TIMING_OUTCOME* Outcome)
{
    WDDM_TIMING_GLITCH g;
    g.Cause = WDDM_GLITCH_CAUSE_NONE;
    g.Effect = WDDM_GLITCH_EFFECT_SEAMLESS;
    g.Duration = WDDM_GLITCH_DURATION_NONE;
    if (Request == WDDM_TIMING_REQUEST_NONE) return g;
    if (Outcome->Result == WDDM_TIMING_NO_WRITE || Outcome->Result == WDDM_TIMING_REFUSED) return g;
    if (Outcome->Result == WDDM_TIMING_WRITTEN) {
        if (Outcome->HasGlitch) {
            g.Cause = Outcome->GlitchCause;
            g.Effect = Outcome->GlitchEffect;
            g.Duration = Outcome->GlitchDuration;
            return g;
        }
        g.Cause = WDDM_GLITCH_CAUSE_TIMING_CHANGE;
        if (Request == WDDM_TIMING_REQUEST_DETACH || Request == WDDM_TIMING_REQUEST_POWER_OFF) {
            g.Effect = WDDM_GLITCH_EFFECT_BLACK_CONTENT;
            g.Duration = WDDM_GLITCH_DURATION_INDEFINITE;
        } else {
            g.Effect = WDDM_GLITCH_EFFECT_SYNC_LOSS;
            g.Duration = WDDM_GLITCH_DURATION_MULTI_FRAME;
        }
        return g;
    }
    if (Outcome->Result == WDDM_TIMING_INCOMPLETE && Outcome->HasGlitch) {
        g.Cause = Outcome->GlitchCause;
        g.Effect = Outcome->GlitchEffect;
        g.Duration = Outcome->GlitchDuration;
        return g;
    }
    g.Cause = WDDM_GLITCH_CAUSE_DRIVER_ERROR;
    if (Outcome->Result == WDDM_TIMING_FAILED_RECOVERED) {
        g.Effect = WDDM_GLITCH_EFFECT_SYNC_LOSS;
        g.Duration = WDDM_GLITCH_DURATION_MULTI_FRAME;
    } else {
        g.Effect = WDDM_GLITCH_EFFECT_BLACK_CONTENT;
        g.Duration = WDDM_GLITCH_DURATION_INDEFINITE;
    }
    return g;
}

/* OutputFlags.RecheckMPO of the path. */
static __inline unsigned long WddmTimingRecheckMpo(const WDDM_TIMING_OUTCOME* Outcome)
{
    return Outcome->PlaneCapsChanged ? 1ul : 0ul;
}

/* pResultsFlags->ConnectionStatusChanges of the call: a monitor change was queued since MonitorQueuedBefore, the
 * value of Queue->MonitorQueued at the start of the call. Link changes do not count. */
static __inline int WddmTimingStatusChanges(const WDDM_CONNECTION_QUEUE* Queue, unsigned long MonitorQueuedBefore)
{
    return Queue->MonitorQueued != MonitorQueuedBefore;
}

/* The checks of dxgkrnl on TargetState after a successful call, and the target of the path. The adapter checks each
 * state before it returns, so that a defect gives a log line and not a forced 13 with 0xC0000183. */
static __inline int WddmTimingStateValid(unsigned long Update, unsigned long PathTargetId,
                                         const WDDM_CONNECTION_CHANGE* State)
{
    if (State->Id == 0) return 0;
    if (State->TargetId != PathTargetId) return 0;
    if (State->Status < WDDM_CONNECTION_LINK_STARTED || State->Status > WDDM_CONNECTION_LINK_SUCCEEDED) return 0;
    if (Update == WDDM_PATH_UPDATE_REMOVED && State->Status != WDDM_CONNECTION_LINK_SUCCEEDED) return 0;
    return 1;
}
