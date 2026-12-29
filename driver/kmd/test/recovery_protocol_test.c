/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Deterministic interleavings over production recovery helpers. No kernel or GPU calls. */
#include <stdio.h>
#include <string.h>
#include "hang_recovery.h"


static unsigned checks;
static unsigned failures;
#define CHECK(x) do { checks++; if (!(x)) { printf("FAIL CHECK line %u: %s\n", (unsigned)__LINE__, #x); failures++; } } while (0)

#include "timeout_latch.inc"

static void complete(BC250_HANG_NODE_STATE *s, unsigned fence)
{
    Bc250HangObserveCompleted(s, fence);
}

static int abort_at(BC250_HANG_NODE_STATE *s, unsigned notified, unsigned submitted, unsigned *out)
{
    return Bc250HangAbortCompletedFence(s, 0, 0, 1, notified, 1, submitted, out);
}

static void publication(void)
{
    BC250_HANG_NODE_STATE s = {0};
    unsigned out = 0xdeadbeefu;
    CHECK(!abort_at(&s, 7, 9, &out)); /* A notification alone is not a hardware witness. */
    CHECK(out == 0xdeadbeefu);
    complete(&s, 7);
    CHECK(abort_at(&s, 7, 9, &out) && out == 7);
    complete(&s, 8);
    CHECK(!abort_at(&s, 7, 9, &out)); /* Completion pending was cleared before publication. */
    Bc250HangReportBegin(&s);
    CHECK(!abort_at(&s, 8, 9, &out)); /* even if notified store raced ahead */
    CHECK(!Bc250HangResetBegin(&s, 0));
    Bc250HangReportEnd(&s, 8, 1, 0);
    CHECK(abort_at(&s, 8, 9, &out) && out == 8);
    complete(&s, 9);
    Bc250HangReportBegin(&s);
    Bc250HangReportEnd(&s, 9, 0, 1); /* retry exhaustion */
    CHECK(!abort_at(&s, 8, 10, &out));
    CHECK(!abort_at(&s, 9, 10, &out)); /* Lost is independent of numeric coincidence. */
    CHECK(!Bc250HangAbortCompletedFence(&s, 1, 0, 1, 9, 1, 10, &out));
    CHECK(!Bc250HangAbortCompletedFence(&s, 0, 1, 1, 9, 1, 10, &out));
    CHECK(Bc250HangReportBegin(&s));
    Bc250HangReportEnd(&s, 8, 1, 0);
    CHECK(s.ReportLost); /* An older report cannot erase the newer dropped report. */
    CHECK(Bc250HangReportBegin(&s));
    Bc250HangReportEnd(&s, 9, 1, 0);
    CHECK(!s.ReportLost && abort_at(&s, 9, 10, &out) && out == 9);
}

static void node_and_wrap(void)
{
    BC250_HANG_NODE_STATE nodes[2] = {{0}};
    unsigned out;
    complete(&nodes[0], 0xfffffffeu);
    complete(&nodes[1], 9000);
#ifdef SHARE_NODE_WATERMARK
    nodes[0] = nodes[1];
#endif
    CHECK(abort_at(&nodes[0], 0xfffffffeu, 1, &out) && out == 0xfffffffeu);
    complete(&nodes[0], 0xffffffffu);
    complete(&nodes[0], 0);
    CHECK(abort_at(&nodes[0], 0, 1, &out) && out == 0);
    CHECK(nodes[1].CompletedFence == 9000);
    CHECK(!abort_at(&nodes[0], 0, 0xffffffffu, &out));
    CHECK(!Bc250HangAbortCompletedFence(&nodes[0], 0, 0, 0, 0, 1, 1, &out));
    CHECK(!Bc250HangAbortCompletedFence(&nodes[0], 0, 0, 1, 0, 0, 1, &out));
}

static void reset_protocol(void)
{
    BC250_HANG_NODE_STATE s = {0};
    unsigned long long old_epoch;
    unsigned out;
    complete(&s, 10);
    CHECK(!Bc250HangResetBegin(&s, 1));
    old_epoch = s.Epoch;
    CHECK(Bc250HangTimeoutCurrent(&s, old_epoch));
    CHECK(Bc250HangResetBegin(&s, 0));
    CHECK(!Bc250HangResetBegin(&s, 0));
    CHECK(!Bc250HangReportBegin(&s));
    CHECK(!Bc250HangTimeoutCurrent(&s, old_epoch));
    CHECK(!Bc250HangTimeoutCurrent(&s, s.Epoch));
    Bc250HangResetEnd(&s, 1, 12);
    CHECK(!s.ResetActive);
    CHECK(s.CompletedFence == 10); /* Reset boundary is NOT a hardware completion. */
    CHECK(s.BoundaryKnown && s.BoundaryFence == 12);
    CHECK(!Bc250HangTimeoutCurrent(&s, old_epoch));
    CHECK(Bc250HangTimeoutCurrent(&s, s.Epoch));
    CHECK(!abort_at(&s, 10, 13, &out)); /* Historical completion precedes reset boundary. */
    complete(&s, 13);
    CHECK(abort_at(&s, 13, 14, &out) && out == 13);
    CHECK(Bc250HangResetBegin(&s, 0));
    Bc250HangResetEnd(&s, 0, 15);
    CHECK(s.CompletedFence == 13 && s.BoundaryFence == 12);
    CHECK(Bc250HangReportBegin(&s));
    Bc250HangReportEnd(&s, 13, 1, 0);
    CHECK(!s.BoundaryKnown); /* A covered historical boundary must leave modular comparisons. */
    complete(&s, 0x8000000eu);
    CHECK(abort_at(&s, 0x8000000eu, 0x8000000fu, &out) && out == 0x8000000eu);
}

/* Admission tests run the extracted production loop. The fake clock advances only at waits;
 * a 600-wait safety trip makes a broken deadline terminate, then fail the 500 ms CHECK. */
static void admission_setup(BC250_DEVICE *d, BC250_WDDM *w, BC250_GFX *g)
{
    memset(d, 0, sizeof(*d));
    memset(w, 0, sizeof(*w));
    memset(g, 0, sizeof(*g));
    d->Gfx = g;
    g->SubmitAdev = g;
    MockWddm = w;
    MockDevice = d;
    MockNow = 10000000ull;
    MockStart = MockNow;
    MockDrainMs = ~0u;
    MockSecondaryMs = ~0u;
    MockFaultMs = ~0u;
    MockWaits = MockLockDepth = MockSafetyTrips = MockPoisonRelease = 0;
    MockGfxAccessClosed = 0;
    memset(MockGfxFenceSlot, 0, sizeof(MockGfxFenceSlot));
    MockGfxFenceSlot[BC250_SUBMIT_FENCE_SLOT] = 123;
    MockGfxFenceSlot[BC250_COMPUTE_FENCE_SLOT] = 123;
    MockSdmaFenceSlot = 123;
    MockLogCount = 0;
    MockLastLog[0] = '\0';
}

static void admission_reasons(void)
{
    unsigned bits;
    for (bits = 0; bits < 64; bits++) {
        BC250_HANG_NODE_STATE s = {0};
        s.ReportLost = !!(bits & 4);
        s.ReportInFlight = !!(bits & 8);
        s.ResetActive = !!(bits & 32);
        CHECK(Bc250HangAdmissionReasons(&s, !!(bits & 1), !!(bits & 2), !!(bits & 16)) == bits);
    }
    CHECK(BC250_HANG_VERDICT_ADMISSION_GUARD == 8u);
    CHECK(!Bc250HangVerdictRecovered(BC250_HANG_VERDICT_ADMISSION_GUARD));
    CHECK(Bc250HangVerdictCounts(BC250_HANG_VERDICT_ADMISSION_GUARD) ==
          (BC250_HANG_COUNT_ATTEMPT | BC250_HANG_COUNT_REFUSED));
}

/* Success deliberately returns the production lock held so the caller can snapshot atomically. */
static unsigned TestResetAdmit(BC250_DEVICE *d, BC250_WDDM *w, unsigned node)
{
    KIRQL irql = 0;
    unsigned reasons = WddmResetAdmit(d, w, node, &irql);
    CHECK(MockLockDepth == (reasons ? 0u : 1u));
    if (!reasons) KeReleaseSpinLock(&w->Lock, irql);
    return reasons;
}

static void admission_paths(void)
{
    BC250_DEVICE d;
    BC250_WDDM w;
    BC250_GFX g;
    unsigned bits, reasons, i;
    static const unsigned drains[] = {100, 499};
    admission_setup(&d, &w, &g);
    CHECK(TestResetAdmit(&d, &w, 0) == 0);
    CHECK(w.Recovery[0].ResetActive && w.WatchdogFaulted[0] && g.SubmitFailed);
    CHECK(!d.HealthFault && d.Calls == 0 && MockWaits == 0 && MockLockDepth == 0);
    /* Model the successful locked commit after the actual admission. It does not invoke admission again. */
    w.WatchdogFaulted[0] = 0;
    g.SubmitFailed = 0;
    d.GfxClosed = 0;
    Bc250HangResetEnd(&w.Recovery[0], 1, 5);
    CHECK(!d.HealthFault && !w.Recovery[0].ResetActive && !w.WatchdogFaulted[0] && !g.SubmitFailed);
    admission_setup(&d, &w, &g);
    CHECK(!TestResetAdmit(&d, &w, 0));
    /* A later refusal ends the transaction but leaves both submission gates closed. */
    Bc250HangResetEnd(&w.Recovery[0], 0, 0);
    CHECK(!w.Recovery[0].ResetActive && w.WatchdogFaulted[0] && g.SubmitFailed && !d.HealthFault);
    CHECK(run_refusal_tail(&d) == STATUS_NOT_SUPPORTED);
    CHECK(w.WatchdogFaulted[0] && g.SubmitFailed && d.HealthFault);
    /* A successful recovery does not invent a health fault, nor erase an earlier real fault. */
    admission_setup(&d, &w, &g);
    d.HealthFault = 1;
    CHECK(!TestResetAdmit(&d, &w, 0));
    Bc250HangResetEnd(&w.Recovery[0], 1, 5);
    CHECK(d.HealthFault && d.Calls == 0);
    admission_setup(&d, &w, &g);
    GfxSubmitFail(&d);
    CHECK(d.HealthFault && d.Calls == 1 && g.SubmitFailed);

    /* Every early refusal preserves gates/epoch and records all simultaneous reasons. */
    for (bits = 1; bits < 64; bits++) {
        if (bits == 16) continue; /* sole active submit has a bounded drain path */
        admission_setup(&d, &w, &g);
        w.Stopping = !!(bits & 1);
        w.CompletionPending[0] = !!(bits & 2);
        w.Recovery[0].ReportLost = !!(bits & 4);
        w.Recovery[0].ReportInFlight = !!(bits & 8);
        w.ActiveSubmissions[0] = !!(bits & 16);
        w.Recovery[0].ResetActive = !!(bits & 32);
        reasons = TestResetAdmit(&d, &w, 0);
        CHECK(reasons == bits && MockWaits == 0);
        CHECK(!w.WatchdogFaulted[0] && !g.SubmitFailed && !d.HealthFault && w.Recovery[0].Epoch == 0);
        CHECK(w.Recovery[0].ResetActive == !!(bits & 32) && MockLockDepth == 0);
        CHECK(run_refusal_tail(&d) == STATUS_NOT_SUPPORTED);
        CHECK(!w.WatchdogFaulted[0] && !g.SubmitFailed && d.HealthFault);
    }
    for (i = 0; i < sizeof(drains)/sizeof(drains[0]); i++) {
        admission_setup(&d, &w, &g);
        w.ActiveSubmissions[0] = 1;
        MockDrainMs = drains[i];
        CHECK(TestResetAdmit(&d, &w, 0) == 0);
        CHECK((MockNow - MockStart)/10000ull == drains[i] && MockWaits == drains[i]);
        CHECK(w.Recovery[0].ResetActive && w.WatchdogFaulted[0] && g.SubmitFailed);
        CHECK(!d.HealthFault && MockSafetyTrips == 0 && MockLockDepth == 0 && d.DrainWakes == 1);
    }
    admission_setup(&d, &w, &g);
    w.ActiveSubmissions[0] = 1;
    CHECK(TestResetAdmit(&d, &w, 0) == 16u);
    CHECK(d.DrainWakes == 1);
    CHECK(MockWaits == 500 && MockNow - MockStart == 500ull * 10000ull && MockSafetyTrips == 0);
    CHECK(!w.Recovery[0].ResetActive && !w.WatchdogFaulted[0] && !g.SubmitFailed && !d.HealthFault);
    admission_setup(&d, &w, &g);
    w.ActiveSubmissions[0] = 1;
    MockSecondaryMs = 100;
    CHECK(TestResetAdmit(&d, &w, 0) == (16u | 4u));
    CHECK(MockWaits == 100 && !w.Recovery[0].ResetActive && !g.SubmitFailed && MockSafetyTrips == 0);
    CHECK(MockLockDepth == 0);
    /* A real hold-path failure during the wait stays faulted after admission succeeds. */
    admission_setup(&d, &w, &g);
    w.ActiveSubmissions[0] = 1;
    MockFaultMs = 300;
    MockDrainMs = 301;
    CHECK(!TestResetAdmit(&d, &w, 0));
    CHECK(MockWaits == 301 && d.HealthFault && d.Calls == 1);
    CHECK(w.Recovery[0].ResetActive && w.WatchdogFaulted[0] && g.SubmitFailed);
}

/* Node 2 (compute-node.md section 6): its admission closes the compute gate and timer only. The gfx gate, its
 * timer and the start witness stay as they were, because node 2 does not witness the start. */
static void admission_compute(void)
{
    BC250_DEVICE d;
    BC250_WDDM w;
    BC250_GFX g;
    admission_setup(&d, &w, &g);
    g.ComputeAdev = &g;
    w.Gfx.Timer = 1; w.Compute.Timer = 1;
    CHECK(TestResetAdmit(&d, &w, BC250_WDDM_NODE_COMPUTE) == 0);
    CHECK(w.Recovery[2].ResetActive && w.WatchdogFaulted[2] && g.ComputeFailed && !w.Compute.Timer);
    CHECK(!w.Recovery[0].ResetActive && !w.WatchdogFaulted[0] && !g.SubmitFailed && w.Gfx.Timer);
    CHECK(!d.HealthFault && d.Calls == 0 && d.Wakes == 1 && MockLockDepth == 0);
    /* A node 2 refusal reason refuses node 2 only. */
    admission_setup(&d, &w, &g);
    w.CompletionPending[2] = 1;
    CHECK(TestResetAdmit(&d, &w, BC250_WDDM_NODE_COMPUTE) == 2u);
    CHECK(!g.ComputeFailed && !w.WatchdogFaulted[2] && !w.Recovery[2].ResetActive);
    CHECK(TestResetAdmit(&d, &w, 0) == 0 && g.SubmitFailed && !g.ComputeFailed);
}

/* Diagnostic sampling must not create a close for ResetEngine to recover. */
static void witness_ownership(void)
{
    BC250_DEVICE d;
    BC250_WDDM w;
    BC250_GFX g;
    ULONGLONG epoch = 1;
    admission_setup(&d, &w, &g);
    CHECK(WddmLatchSubmitDiagnosticLocked(&w, w.Recovery[0].Epoch));
    CHECK(!d.HealthFault && !d.HealthPendingReset && d.Calls == 0 && !g.SubmitFailed);
    CHECK(StartHealthRecovered(&d, &epoch) == 2 && !d.HealthFault);
    /* Genuine submission failures remain sticky, before or after sampling. */
    admission_setup(&d, &w, &g);
    GfxSubmitFail(&d);
    CHECK(WddmLatchSubmitDiagnosticLocked(&w, w.Recovery[0].Epoch));
    CHECK(StartHealthRecovered(&d, &epoch) == 0 && d.HealthFault);
    admission_setup(&d, &w, &g);
    CHECK(WddmLatchSubmitDiagnosticLocked(&w, w.Recovery[0].Epoch));
    GfxSubmitFail(&d);
    CHECK(StartHealthRecovered(&d, &epoch) == 0 && d.HealthFault);
    /* The reset policy still distinguishes pending-owned from sticky closes. */
    admission_setup(&d, &w, &g);
    StartHealthFaultPendingReset(&d);
    CHECK(run_refusal_tail_node(&d, 1) == STATUS_NOT_SUPPORTED);
    CHECK(d.HealthPendingReset && StartHealthRecovered(&d, &epoch) == 1);
    StartHealthFaultPendingReset(&d);
    CHECK(run_refusal_tail(&d) == STATUS_NOT_SUPPORTED);
    CHECK(!d.HealthPendingReset && StartHealthRecovered(&d, &epoch) == 0);
    /* TDR recovery S1: with AdapterRecoveryMode on, a node-0 refusal keeps the mark, so that the adapter reset
     * that follows can reopen the witness when it proves the engines idle. With the mode off it clears it. */
    admission_setup(&d, &w, &g);
    MockTailWddm = &w;
    w.AdapterRecovery = 2;
    StartHealthFaultPendingReset(&d);
    CHECK(run_refusal_tail(&d) == STATUS_NOT_SUPPORTED);
    CHECK(d.HealthPendingReset && StartHealthRecovered(&d, &epoch) == 1);
    w.AdapterRecovery = BC250_ADAPTER_RECOVERY_OFF;
    StartHealthFaultPendingReset(&d);
    CHECK(run_refusal_tail(&d) == STATUS_NOT_SUPPORTED);
    CHECK(!d.HealthPendingReset && StartHealthRecovered(&d, &epoch) == 0);
    /* TDR recovery S1 in the order of the tester.34 lab (S1-C): the OS TDR finds the witness open, the refusal
     * tail runs first, then the close of ResetFromTimeout, then the restart. The adapter reset adopts the
     * refusal's close, on node 1 and on node 0 with the mode on; with the mode off a node-0 refusal stays sticky. */
    admission_setup(&d, &w, &g);
    MockTailWddm = &w;
    w.AdapterRecovery = 1;
    CHECK(run_refusal_tail_node(&d, 1) == STATUS_NOT_SUPPORTED);
    CHECK(run_refusal_tail_node(&d, 1) == STATUS_NOT_SUPPORTED);
    CHECK(d.HealthFault && !d.HealthPendingReset);
    StartHealthFaultPendingReset(&d);
    CHECK(d.HealthPendingReset && StartHealthRecovered(&d, &epoch) == 1);
    CHECK(StartHealthRecovered(&d, &epoch) == 2);   /* S1-E after it: the witness is open */
    CHECK(run_refusal_tail(&d) == STATUS_NOT_SUPPORTED);
    StartHealthFaultPendingReset(&d);
    CHECK(d.HealthPendingReset && StartHealthRecovered(&d, &epoch) == 1);
    w.AdapterRecovery = BC250_ADAPTER_RECOVERY_OFF;
    CHECK(run_refusal_tail(&d) == STATUS_NOT_SUPPORTED);
    StartHealthFaultPendingReset(&d);
    CHECK(!d.HealthPendingReset && StartHealthRecovered(&d, &epoch) == 0);
    /* A real fault between the refusal and the adapter reset stays sticky. */
    admission_setup(&d, &w, &g);
    MockTailWddm = &w;
    w.AdapterRecovery = 1;
    CHECK(run_refusal_tail_node(&d, 1) == STATUS_NOT_SUPPORTED);
    GfxSubmitFail(&d);
    StartHealthFaultPendingReset(&d);
    CHECK(!d.HealthPendingReset && StartHealthRecovered(&d, &epoch) == 0);
    MockTailWddm = NULL;
    admission_setup(&d, &w, &g);
    CHECK(TestResetAdmit(&d, &w, 0) == 0);
    CHECK(w.WatchdogFaulted[0] && g.SubmitFailed && !d.HealthFault && !d.HealthPendingReset);
    CHECK(StartHealthRecovered(&d, &epoch) == 2 && !d.HealthFault);
    CHECK(PRODUCTION_WITNESS_PROTOCOL);
}

static void submission_freeze(void)
{
    BC250_DEVICE d;
    BC250_WDDM w;
    BC250_GFX g;
    admission_setup(&d, &w, &g);
    CHECK(WddmBeginSubmissionLocked(&w, 0, 17));
    CHECK(w.ActiveSubmissions[0] == 1 && w.NoteCalls == 1 && w.NotedFence[0] == 17);
    w.Recovery[0].ResetActive = 1;
    CHECK(!WddmBeginSubmissionLocked(&w, 0, 18));
    CHECK(w.ActiveSubmissions[0] == 1 && w.NoteCalls == 2 && w.NotedFence[0] == 18);
    CHECK(WddmBeginSubmissionLocked(&w, 1, 23));
    CHECK(w.ActiveSubmissions[1] == 1 && w.NoteCalls == 3 && w.NotedFence[1] == 23);
    CHECK(PRODUCTION_ADMISSION_PROTOCOL);
}

static void reopen_unused_and_used_queues(void)
{
    BC250_DEVICE d;
    BC250_WDDM w;
    BC250_GFX g;

    /* Variant A: never-used queues (Adev == NULL, InFlight == 0, Seq == 0) must reopen cleanly. */
    admission_setup(&d, &w, &g);
    g.ComputeAdev = NULL;
    g.ComputeInFlight = 0;
    g.ComputeSeq = 0;
    g.ComputeFailed = 1;
    CHECK(GfxComputeReopenAfterAbort(&d));
    CHECK(g.ComputeFailed == 0 && MockLogCount == 1u && MockLastLog[0] != '\0');

    admission_setup(&d, &w, &g);
    g.SubmitAdev = NULL;
    g.SubmitInFlight = 0;
    g.SubmitSeq = 0;
    g.SubmitFailed = 1;
    CHECK(GfxReopenAfterAbort(&d));
    CHECK(g.SubmitFailed == 0 && MockLogCount == 1u && MockLastLog[0] != '\0');

    admission_setup(&d, &w, &g);
    g.PagingDevicePtr = NULL;
    g.PagingSubmitInFlight = 0;
    g.PagingSubmitSeq = 0;
    g.PagingSubmitFailed = 1;
    CHECK(GfxPagingReopenAfterReset(&d));
    CHECK(g.PagingSubmitFailed == 0 && MockLogCount == 1u && MockLastLog[0] != '\0');

    /* Variant B: Adev == NULL with InFlight != 0 or Seq != 0 is an invariant violation -> fail-closed + log. */
    admission_setup(&d, &w, &g);
    g.ComputeAdev = NULL; g.ComputeInFlight = 1; g.ComputeSeq = 0; g.ComputeFailed = 1;
    CHECK(!GfxComputeReopenAfterAbort(&d));
    CHECK(g.ComputeFailed == 1 && MockLogCount == 1u && MockLastLog[0] != '\0');

    admission_setup(&d, &w, &g);
    g.ComputeAdev = NULL; g.ComputeInFlight = 0; g.ComputeSeq = 7; g.ComputeFailed = 1;
    CHECK(!GfxComputeReopenAfterAbort(&d));
    CHECK(g.ComputeFailed == 1 && MockLogCount == 1u && MockLastLog[0] != '\0');

    admission_setup(&d, &w, &g);
    g.SubmitAdev = NULL; g.SubmitInFlight = 1; g.SubmitSeq = 0; g.SubmitFailed = 1;
    CHECK(!GfxReopenAfterAbort(&d));
    CHECK(g.SubmitFailed == 1 && MockLogCount == 1u && MockLastLog[0] != '\0');

    admission_setup(&d, &w, &g);
    g.SubmitAdev = NULL; g.SubmitInFlight = 0; g.SubmitSeq = 7; g.SubmitFailed = 1;
    CHECK(!GfxReopenAfterAbort(&d));
    CHECK(g.SubmitFailed == 1 && MockLogCount == 1u && MockLastLog[0] != '\0');

    admission_setup(&d, &w, &g);
    g.PagingDevicePtr = NULL; g.PagingSubmitInFlight = 1; g.PagingSubmitSeq = 0; g.PagingSubmitFailed = 1;
    CHECK(!GfxPagingReopenAfterReset(&d));
    CHECK(g.PagingSubmitFailed == 1 && MockLogCount == 1u && MockLastLog[0] != '\0');

    admission_setup(&d, &w, &g);
    g.PagingDevicePtr = NULL; g.PagingSubmitInFlight = 0; g.PagingSubmitSeq = 7; g.PagingSubmitFailed = 1;
    CHECK(!GfxPagingReopenAfterReset(&d));
    CHECK(g.PagingSubmitFailed == 1 && MockLogCount == 1u && MockLastLog[0] != '\0');

    /* Closed GfxAccess must also refuse non-silently on all three rings. */
    admission_setup(&d, &w, &g);
    MockGfxAccessClosed = 1;
    g.ComputeFailed = 1; g.SubmitFailed = 1; g.PagingSubmitFailed = 1;
    CHECK(!GfxComputeReopenAfterAbort(&d) && g.ComputeFailed == 1 && MockLogCount == 1u);
    CHECK(!GfxReopenAfterAbort(&d) && g.SubmitFailed == 1 && MockLogCount == 2u);
    CHECK(!GfxPagingReopenAfterReset(&d) && g.PagingSubmitFailed == 1 && MockLogCount == 3u);

    /* Variant C: used queues (Adev != NULL, Seq > 0) still require hardware fence confirmation. */
    admission_setup(&d, &w, &g);
    g.ComputeAdev = &g; g.ComputeInFlight = 10; g.ComputeSeq = 10; g.ComputeFailed = 1;
    MockGfxFenceSlot[BC250_COMPUTE_FENCE_SLOT] = 9;
    CHECK(!GfxComputeReopenAfterAbort(&d));
    CHECK(g.ComputeFailed == 1 && g.ComputeInFlight == 10 && d.DpmBusyEnds == 0 && MockLogCount == 1u);
    MockGfxFenceSlot[BC250_COMPUTE_FENCE_SLOT] = 10;
    CHECK(GfxComputeReopenAfterAbort(&d));
    CHECK(g.ComputeFailed == 0 && g.ComputeInFlight == 0 && d.DpmBusyEnds == 1 && MockLogCount == 2u);

    admission_setup(&d, &w, &g);
    g.SubmitAdev = &g; g.SubmitInFlight = 10; g.SubmitSeq = 10; g.SubmitFailed = 1;
    g.ComputeInFlight = 4; /* other ring still busy -> no DpmBusyEnd */
    MockGfxFenceSlot[BC250_SUBMIT_FENCE_SLOT] = 9;
    CHECK(!GfxReopenAfterAbort(&d));
    CHECK(g.SubmitFailed == 1 && g.SubmitInFlight == 10 && d.DpmBusyEnds == 0);
    MockGfxFenceSlot[BC250_SUBMIT_FENCE_SLOT] = 10;
    CHECK(GfxReopenAfterAbort(&d));
    CHECK(g.SubmitFailed == 0 && g.SubmitInFlight == 0 && d.DpmBusyEnds == 0);

    admission_setup(&d, &w, &g);
    g.PagingDevicePtr = &g; g.PagingSubmitInFlight = 1; g.PagingSubmitSeq = 10; g.PagingSubmitFailed = 1;
    MockSdmaFenceSlot = 9;
    CHECK(!GfxPagingReopenAfterReset(&d));
    CHECK(g.PagingSubmitFailed == 1 && g.PagingSubmitInFlight == 1 && d.PteBumps == 0);
    MockSdmaFenceSlot = 10;
    CHECK(GfxPagingReopenAfterReset(&d));
    CHECK(g.PagingSubmitFailed == 0 && g.PagingSubmitInFlight == 0 && d.PteBumps == 1);
}

int main(void)
{
    publication();
    node_and_wrap();
    reset_protocol();
    test_timeout_latch();
    admission_reasons();
    admission_paths();
    admission_compute();
    witness_ownership();
    submission_freeze();
    reopen_unused_and_used_queues();
    printf("recovery protocol: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
