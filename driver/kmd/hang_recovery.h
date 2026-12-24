/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* M15.12 hang recovery (docs/archive/design/hang-recovery.md): the pure decisions behind DxgkDdiResetEngine's stage-1
 * soft recovery, in a header so wddm.c, guard.c, gfx.c and the host test (test/hang_recovery_test.c,
 * run_hang_recovery.ps1) share one definition. No kernel types, no I/O: the gate, the fence-range guard, the
 * VMID guard, the kill loop and the verdicts of the sticky record. The wave kill itself (SQ_CMD), the register
 * path it takes and the fence reads are in driver/shim/bc250_gfx.c and driver/kmd/gfx.c (they touch hardware) and
 * reach the hardware only on the lab, behind the HangRecoveryMode switch - never here. */
#ifndef BC250_HANG_RECOVERY_H
#define BC250_HANG_RECOVERY_H

/* vmid_pool.h is pure data and integer arithmetic (it says so itself), and it owns the VMID numbers this file's
 * kill guard must agree with: 0 is the GART/system domain and 2 is SDMA paging's, so neither may ever be the
 * target of a wave kill. Naming them here instead would be a second copy of those constants. */
#include "vmid_pool.h"
#include "queue_reset_caps.h"

/* Attempt a soft recovery only with the switch on and only for a node that runs IBs at a VMID: the 3D node
 * (ordinal 0) and the compute node (ordinal 2, docs/design/compute-node.md). The paging node (ordinal 1) is never
 * soft-recovered: a successful reset of a paging packet makes dxgkrnl follow with an adapter-wide reset (TDR
 * changes in Windows 8, step 9), which on this part is the 0x116 path anyway, and the hang class never involves
 * node 1. Whether node 2 exists is not this function's question: dxgkrnl resets only nodes the adapter reported. */
static __inline int Bc250SoftRecoveryWanted(int hangRecoveryMode, unsigned nodeOrdinal)
{
    return hangRecoveryMode != 0 && (nodeOrdinal == 0u || nodeOrdinal == 2u);
}

/* The engine-reset contract: the LastAbortedFenceId returned from DxgkDdiResetEngine must be in
 * [last completed fence, last submitted fence] or dxgkrnl bugchecks 0x119 (parameter 0xA, "invalid aborted
 * fence id"; tdr-changes-in-windows-8.md step 8). Submission fence ids are 32-bit and wrap, so the comparison is
 * a signed difference, the same ordering bc250_fence_reached uses: aborted is valid iff
 * lastCompleted <= aborted <= lastSubmitted in that wrap-aware order. This is a last-line guard - the fence we
 * abort is the in-flight job's own fence, which is by construction above the last completed and no newer than the
 * last submitted - but a guard that costs nothing and keeps a future caller from ever handing dxgkrnl an
 * out-of-range value. */
static __inline int Bc250AbortedFenceValid(unsigned aborted, unsigned lastCompleted, unsigned lastSubmitted)
{
    return (int)(aborted - lastCompleted) >= 0 && (int)(lastSubmitted - aborted) >= 0;
}

/* The lower bound of that range is the last completed fence OF THE NODE BEING RESET. Submission fence ids are
 * counted per node: node 0 (3D) and node 1 (paging) each have their own sequence, and on the lab node 1's ids run
 * far ahead of node 0's (trial D, 2026-10-07: node 0 had reported 1185 and hung at 1186, node 1 had reported
 * 9228). Up to 0.7.216.13 ResetEngine read the adapter-wide LastCompletedFence, which holds the newest report of
 * EITHER node, so whenever paging work completed after the hang the guard compared node 0's 1186 with node 1's
 * 9228 and refused a valid recovery (verdict 4, then 0x116). The value to compare with is what the report DPC last
 * told dxgkrnl for this node: LastReportedFence[node], valid once LastReportedValid[node] is set. Returns 0 when
 * the node has no reported fence yet (or is out of range): the range cannot be proven then, and the caller
 * refuses. The arrays are wddm.c's own (volatile LONG and BOOLEAN there, long and unsigned char here). */
static __inline int Bc250HangNodeLastCompleted(const volatile long* lastReportedFence,
                                               const unsigned char* lastReportedValid, unsigned nodeCount,
                                               unsigned node, unsigned* lastCompleted)
{
    if (node >= nodeCount || !lastReportedValid[node]) return 0;
    *lastCompleted = (unsigned)lastReportedFence[node];
    return 1;
}

/* Which VMID a wave kill may name. Up to 0.7.213.1 every WDDM job ran at VMID 1 and the kill could name that
 * constant; with the VMID pool (0.7.214, vmid_pool.h) the hung job's VMID comes out of the completion-queue
 * entry, so it is a value the kill has to check. VMID 0 is the GART/system domain and VMID 2 is SDMA paging's:
 * a broadcast CHECK_VMID kill on either would terminate waves that are not the hung application's. A 0 also
 * means "this entry recorded no VMID", which is not something to kill on either. */
static __inline int Bc250KillVmidValid(unsigned vmid)
{
    return vmid < BC250_VMID_COUNT && vmid != BC250_VMID_GART && vmid != BC250_VMID_SDMA_PAGING;
}

/* The verdict of one ResetEngine call that reached stage 1 (the record, docs/archive/design/hang-recovery.md). guard.c
 * GuardRecordHangRecovery writes it, flushed, to the non-volatile HangRecovery state records, because the
 * KMD log ring (about 1024 lines, in memory) does not outlive the 0x116 and the reboot that follow a refusal. */
#define BC250_HANG_VERDICT_PENDING          0u  /* on disk before the first kill; still 0 after a reboot = the
                                                   machine went down between the kill and the verdict */
#define BC250_HANG_VERDICT_DRAINED          1u  /* the kills retired the newest sequence: reset reported, node 0 open */
#define BC250_HANG_VERDICT_NOT_DRAINED      2u  /* the bound ran out (or there was no ring to kill on): refused */
#define BC250_HANG_VERDICT_NOTHING_ON_RING  3u  /* no node-0 job on the ring after late fences retired: refused */
#define BC250_HANG_VERDICT_FENCE_GUARD      4u  /* the abort fence fails the 0x119 range guard: refused */
#define BC250_HANG_VERDICT_ALREADY_RETIRED  5u  /* retired before the first kill: the ring is idle, reset reported */
#define BC250_HANG_VERDICT_VMID_GUARD       6u  /* the hung job named no VMID of the pool: refused, nothing killed */
#define BC250_HANG_VERDICT_ABORT_REPORTED   7u  /* BD-114: nothing on the ring, so this node's observed completion
                                                   is named as aborted. Nothing was killed: the packet completed
                                                   between the watchdog and the TDR, and the ring is already idle */
#define BC250_HANG_VERDICT_ADMISSION_GUARD  8u  /* no reset transaction began; LastSeq is the reason mask below,
                                                   not a hardware sequence. LastFence/Kills/Micros are zero */
/* TDR recovery S1 (adapter_reset.h): the adapter path, DxgkDdiResetFromTimeout.
 * Its call writes PENDING first (with LastPath 2), before any wave kill, and then one of these two. LastFence is
 * node 0's advanced fence, LastKills the wave kills of the call, LastMicros the time of the whole call. */
#define BC250_HANG_VERDICT_ADAPTER_RESET    9u  /* every witness idle: success returned, render nodes closed until
                                                   RestartFromTimeout */
#define BC250_HANG_VERDICT_ADAPTER_BUSY    10u  /* a witness busy: failure returned (0x116), LastSeq is the
                                                   BC250_ADAPTER_BUSY_* mask, not a hardware sequence */
#define BC250_HANG_VERDICT_QUEUE_RESET     11u  /* stage 2 (docs/design/queue-reset.md): stage 1 did not drain, the
                                                 * KIQ reset the queue, a ring test passed, no wave of the VMID is
                                                 * left: reset reported, node open. Nodes 0 and 2
                                                 * in both flavours since tester.38 (Bc250QueueResetWanted). */
#define BC250_HANG_VERDICT_QUEUE_RESET_FAILED 12u /* stage 2 failed: refused as before (0x116). LastSeq is the failed
                                                 * step, enum bc250_qreset_step of bc250_gfx.h, or 9 for the wave
                                                 * proof and 10 for a register refused by the gfx sequence. */
#define BC250_HANG_VERDICT_POWER_LOST    13u /* BD-188 D-2: the head job was on its ring when the power went
                                                 * (power_loss.h Bc250HangPowerLost): refused before any kill, so that
                                                 * the adapter reset retires it. LastSeq is the newest sequence of
                                                 * the ring, as for the other refusals. */

/* Which DDI wrote the record: HangRecovery\LastPath of the state store. */
#define BC250_HANG_PATH_ENGINE   1u     /* DxgkDdiResetEngine, stage 1 of hang-recovery.md */
#define BC250_HANG_PATH_ADAPTER  2u     /* DxgkDdiResetFromTimeout, TDR recovery S1 */

/* Stable on-disk bit assignments for verdict 8 (HangRecovery\LastSeq of the state store).
 * Multiple bits preserve every failed condition from the same locked observation. */
#define BC250_HANG_ADMISSION_STOPPING           0x01u
#define BC250_HANG_ADMISSION_COMPLETION_PENDING 0x02u
#define BC250_HANG_ADMISSION_REPORT_LOST        0x04u
#define BC250_HANG_ADMISSION_REPORT_IN_FLIGHT   0x08u
#define BC250_HANG_ADMISSION_ACTIVE_SUBMISSIONS 0x10u
#define BC250_HANG_ADMISSION_RESET_ACTIVE       0x20u
#define BC250_HANG_ADMISSION_WAIT_MS            500u

/* Before any kill: stage 1 needs a job of the reset's own node on the ring (the WDDM queue's view, after late
 * fences have been retired), an abort fence the engine-reset contract accepts, and a VMID a kill may name.
 * lastCompletedKnown and lastCompleted are Bc250HangNodeLastCompleted's answer for the reset node; a node with no
 * reported fence fails the fence guard, because nothing proves the abort fence is in range.
 * PENDING = go ahead: record, then kill. The others are refusals decided without touching the hardware. */
static __inline unsigned Bc250HangPreKillVerdict(int jobOnRing, unsigned abortFence, int lastCompletedKnown,
                                                 unsigned lastCompleted, unsigned vmid)
{
    if (!jobOnRing) return BC250_HANG_VERDICT_NOTHING_ON_RING;
    if (!lastCompletedKnown) return BC250_HANG_VERDICT_FENCE_GUARD;
    if (!Bc250AbortedFenceValid(abortFence, lastCompleted, abortFence)) return BC250_HANG_VERDICT_FENCE_GUARD;
    if (!Bc250KillVmidValid(vmid)) return BC250_HANG_VERDICT_VMID_GUARD;
    return BC250_HANG_VERDICT_PENDING;
}

/* Per-node state, always under the WDDM lock. CompletedFence is written ONLY by
 * ordered packet retirement (hardware or completed software work), before publication. It is neither the notification
 * watermark nor BoundaryFence (the scheduler's reset/rejected-packet boundary).
 * A failed publication remains uncertain until a later successful report covers
 * it. ResetActive excludes new retirement/publication while a reset is in progress.
 * Epoch invalidates observations taken before that reset began. */
typedef struct bc250_hang_node_state {
    unsigned CompletedFence;
    int CompletedKnown;
    int ReportInFlight;
    int ReportLost;
    unsigned ReportLostFence;
    int ResetActive;
    unsigned long long Epoch;
    unsigned BoundaryFence;
    int BoundaryKnown;
} BC250_HANG_NODE_STATE;

static __inline unsigned Bc250HangAdmissionReasons(const BC250_HANG_NODE_STATE* state,
                                                    int stopping, int pending, int active)
{
    return (stopping ? BC250_HANG_ADMISSION_STOPPING : 0u) |
           (pending ? BC250_HANG_ADMISSION_COMPLETION_PENDING : 0u) |
           (state->ReportLost ? BC250_HANG_ADMISSION_REPORT_LOST : 0u) |
           (state->ReportInFlight ? BC250_HANG_ADMISSION_REPORT_IN_FLIGHT : 0u) |
           (active ? BC250_HANG_ADMISSION_ACTIVE_SUBMISSIONS : 0u) |
           (state->ResetActive ? BC250_HANG_ADMISSION_RESET_ACTIVE : 0u);
}

static __inline void Bc250HangObserveCompleted(BC250_HANG_NODE_STATE* state, unsigned fence)
{
    state->CompletedFence = fence;
    state->CompletedKnown = 1;
}

static __inline int Bc250HangReportBegin(BC250_HANG_NODE_STATE* state)
{
    if (state->ResetActive || state->ReportInFlight) return 0;
    state->ReportInFlight = 1;
    return 1;
}

static __inline void Bc250HangReportEnd(BC250_HANG_NODE_STATE* state, unsigned fence,
                                        int success, int dropped)
{
    if (success && state->ReportLost && (int)(fence - state->ReportLostFence) >= 0)
        state->ReportLost = 0;
    // Do not retain an already covered boundary in modular comparisons forever.
    // After 2^31 later IDs an ancient value would otherwise appear to be ahead.
    if (success && state->BoundaryKnown && (int)(fence - state->BoundaryFence) >= 0)
        state->BoundaryKnown = 0;
    if (dropped) { state->ReportLost = 1; state->ReportLostFence = fence; }
    state->ReportInFlight = 0;
}

static __inline int Bc250HangResetBegin(BC250_HANG_NODE_STATE* state, int activeSubmissions)
{
    if (state->ResetActive || state->ReportInFlight || activeSubmissions) return 0;
    state->Epoch++;
    state->ResetActive = 1;
    return 1;
}

static __inline void Bc250HangResetEnd(BC250_HANG_NODE_STATE* state, int success, unsigned boundary)
{
    if (success) { state->BoundaryFence = boundary; state->BoundaryKnown = 1; }
    state->ResetActive = 0;
}

static __inline int Bc250HangTimeoutCurrent(const BC250_HANG_NODE_STATE* state,
                                            unsigned long long epoch)
{
    return !state->ResetActive && state->Epoch == epoch;
}

/* The scheduler can account for a reset or rejected packet without a DMA_COMPLETED
 * callback. Combine its boundary with the notification watermark for preemption
 * and range checks, without inventing a hardware completion or notification. */
static __inline int Bc250HangSchedulerBoundary(const BC250_HANG_NODE_STATE* state,
                                               int notifiedKnown, unsigned notified, unsigned* fence)
{
    if (!notifiedKnown && !state->BoundaryKnown) return 0;
    *fence = notified;
    if (state->BoundaryKnown && (!notifiedKnown || (int)(state->BoundaryFence - notified) > 0))
        *fence = state->BoundaryFence;
    return 1;
}

/* Empty hardware queue special case (TDR changes in Windows 8). Pending, in-flight
 * or lost publication is deliberately refused. Equality is a cross-check, not the
 * source of truth: the returned fence comes from ordered completion observation.
 * Modular comparisons assume fewer than 2^31 outstanding fence IDs, as elsewhere.
 * The caller freezes this node under the same lock before dropping it for recovery,
 * and separately proves the gfx ring idle before committing the reopen. */
static __inline int Bc250HangAbortCompletedFence(const BC250_HANG_NODE_STATE* state,
                                                 int jobOnRing, int completionPending,
                                                 int lastReportedKnown, unsigned lastReported,
                                                 int lastSubmittedKnown, unsigned lastSubmitted,
                                                 unsigned* abortFence)
{
    unsigned lower = 0;
    if (jobOnRing || completionPending || !lastReportedKnown || !lastSubmittedKnown) return 0;
    if (!state->CompletedKnown || state->ReportInFlight || state->ReportLost) return 0;
    if (state->CompletedFence != lastReported) return 0;
    if (!Bc250HangSchedulerBoundary(state, lastReportedKnown, lastReported, &lower)) return 0;
    if (!Bc250AbortedFenceValid(state->CompletedFence, lower, lastSubmitted)) return 0;
    *abortFence = state->CompletedFence;
    return 1;
}

/* The kill loop of amdgpu_ring_soft_recovery, with its hardware behind four callbacks so that gfx.c and the host
 * test run the same loop. Retired: the newest sequence's fence has been reached. Expired: the 10 ms budget ran
 * out. Kill: one SQ_CMD wave kill; it returns 1 when the write reached the register and 0 when the register path
 * refused it. Stall: the 100 us between kills.
 *
 * Only a kill that reached the register is counted, and a refused kill ends the loop at once: the refusal is
 * sticky (a stopped sequence drops every later write), so repeating it would only count kills that never
 * happened. 0.7.216.16 (lab trial D1, 2026-10-07) issued the kill through the GART sequence, whose table has no
 * SQ_CMD: the first write was refused, the next 94 were dropped, and the record still said 95 kills. The loop
 * leaves only from a look at the fence, so a sequence that retired on its own is still found. *refused tells a
 * refused kill from a budget that ran out: both are NOT_DRAINED. */
typedef struct bc250_hang_kill_ops {
    int (*Retired)(void* context);
    int (*Expired)(void* context);
    int (*Kill)(void* context);
    void (*Stall)(void* context);
} BC250_HANG_KILL_OPS;

static __inline unsigned Bc250HangKillLoop(const BC250_HANG_KILL_OPS* ops, void* context, unsigned* kills,
                                           int* refused)
{
    *kills = 0;
    *refused = 0;
    for (;;) {
        if (ops->Retired(context))
            return *kills == 0 ? BC250_HANG_VERDICT_ALREADY_RETIRED : BC250_HANG_VERDICT_DRAINED;
        if (*refused || ops->Expired(context)) return BC250_HANG_VERDICT_NOT_DRAINED;
        if (!ops->Kill(context)) { *refused = 1; continue; }     /* one last look, then out */
        (*kills)++;
        ops->Stall(context);
    }
}

/* The verdicts after which ResetEngine reports success: in each the newest sequence retired and the ring is
 * idle. ABORT_REPORTED (BD-114) is the third: no kill ran there, because the packet had already completed, and
 * the fence named as aborted is the observed completed packet (publication must be settled). */
static __inline int Bc250HangVerdictRecovered(unsigned verdict)
{
    return verdict == BC250_HANG_VERDICT_DRAINED || verdict == BC250_HANG_VERDICT_ALREADY_RETIRED ||
           verdict == BC250_HANG_VERDICT_ABORT_REPORTED || verdict == BC250_HANG_VERDICT_QUEUE_RESET;
}

/* Stage 2 (docs/design/queue-reset.md): only after a stage-1 kill loop that did not drain, never with
 * HangRecoveryMode 0, and only for a queue whose reset the device has (queue_reset_caps.h, BC250_QRESET_CAP_*).
 * Node 2 (compute) in both flavours: the lab Q2 trials of 2026-11-04 recovered 3 of 3 hangs that stage 1 could
 * not drain (section 11). Node 0 (GFX) in both flavours since tester.38 (BD-180 point 3, decided on
 * 2026-11-08: the KIQ reset closes in tester.38): BC250_QRESET_GFX_DEFAULT. Its evidence is M944 (amdgpu's
 * gfx_v10_0_reset_kgq on unit A under Linux) and lab trial Q3 (section 8); a failed GFX reset ends where every
 * refusal ends (0x116), so the default changes no path that worked. When Q3 fails, this constant goes to 0 and the
 * lab selector LabQueueReset 1 keeps the GFX half for the lab flavour, as before. Node 1 (paging, SDMA) is never
 * reset here: dxgkrnl answers an engine reset that touched a paging packet with an adapter reset
 * (tdr-changes-in-windows-8.md step 9), so its reset is ResetFromTimeout's (Bc250AdapterQueueResetPlan). */
#define BC250_QRESET_GFX_DEFAULT 1u

static __inline int Bc250QueueResetNodeAllowed(unsigned caps, unsigned long labQueueReset, unsigned nodeOrdinal)
{
    if (nodeOrdinal == 2u) return (caps & BC250_QRESET_CAP_COMPUTE) != 0;
#if BC250_QRESET_GFX_DEFAULT
    (void)labQueueReset;
    if (nodeOrdinal == 0u) return (caps & BC250_QRESET_CAP_GFX) != 0;
#else
    if (nodeOrdinal == 0u) return (caps & BC250_QRESET_CAP_GFX) != 0 && labQueueReset == 1u;
#endif
    return 0;
}

static __inline int Bc250QueueResetWanted(unsigned caps, unsigned long labQueueReset, int hangRecoveryMode,
                                          unsigned nodeOrdinal, unsigned stage1Verdict, int killLoopRan)
{
    if (hangRecoveryMode == 0 || !killLoopRan || stage1Verdict != BC250_HANG_VERDICT_NOT_DRAINED) return 0;
    return Bc250QueueResetNodeAllowed(caps, labQueueReset, nodeOrdinal);
}

/* Which counters of the record one write adds 1 to. Every attempt counts one Attempt in its first write (the
 * pending record before a kill, or an outcome decided before any kill - a refusal, or BD-114's ABORT_REPORTED)
 * and one outcome in its last, so after every finished attempt Attempts == Recovered + NotDrained + Refused; an
 * attempt the machine did not survive leaves Attempts one ahead with LastVerdict 0. */
#define BC250_HANG_COUNT_ATTEMPT     0x1u
#define BC250_HANG_COUNT_RECOVERED   0x2u
#define BC250_HANG_COUNT_NOT_DRAINED 0x4u
#define BC250_HANG_COUNT_REFUSED     0x8u

static __inline unsigned Bc250HangVerdictCounts(unsigned verdict)
{
    switch (verdict) {
    case BC250_HANG_VERDICT_PENDING:          return BC250_HANG_COUNT_ATTEMPT;
    case BC250_HANG_VERDICT_DRAINED:
    case BC250_HANG_VERDICT_ALREADY_RETIRED:  return BC250_HANG_COUNT_RECOVERED;
    /* BD-114: decided before any kill, like the refusals, so it counts its own attempt - there is no PENDING
     * write ahead of it to have counted one. Without this the record's invariant would break the other way. */
    case BC250_HANG_VERDICT_ABORT_REPORTED:   return BC250_HANG_COUNT_ATTEMPT | BC250_HANG_COUNT_RECOVERED;
    case BC250_HANG_VERDICT_NOT_DRAINED:      return BC250_HANG_COUNT_NOT_DRAINED;
    case BC250_HANG_VERDICT_QUEUE_RESET:      return BC250_HANG_COUNT_RECOVERED;
    case BC250_HANG_VERDICT_QUEUE_RESET_FAILED: return BC250_HANG_COUNT_NOT_DRAINED;
    /* The adapter path always writes PENDING first, which counted its attempt: the outcome counts only itself. */
    case BC250_HANG_VERDICT_ADAPTER_RESET:    return BC250_HANG_COUNT_RECOVERED;
    case BC250_HANG_VERDICT_ADAPTER_BUSY:     return BC250_HANG_COUNT_REFUSED;
    default:                                  return BC250_HANG_COUNT_ATTEMPT | BC250_HANG_COUNT_REFUSED;
    }
}

#endif /* BC250_HANG_RECOVERY_H */
