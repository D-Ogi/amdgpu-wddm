/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Spliced production host test for Phoenix M7 0x119 preemption-vs-completion
 * atomicity in driver/kmd/phoenix_paging.c, driver/kmd/wddm.c, and
 * driver/kmd/phoenix_irq_bridge.h. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "phoenix_irq_bridge.h"

#undef _In_
#undef _In_opt_
#undef _Out_
#undef _Inout_
#undef _In_reads_
#define _In_
#define _In_opt_
#define _Out_
#define _Inout_
#define _In_reads_(x)

typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uint32_t UINT;
typedef unsigned char BOOLEAN;
typedef unsigned char KIRQL;
typedef void *PVOID;

#define TRUE  ((BOOLEAN)1)
#define FALSE ((BOOLEAN)0)
#define PASSIVE_LEVEL  ((KIRQL)0)
#define DISPATCH_LEVEL ((KIRQL)2)
#define BC250_WDDM_NODE_COUNT_MAX 4u

enum {
    LOCK_TAG_NONE   = 0,
    LOCK_TAG_WDDM   = 1,
    LOCK_TAG_QUEUE  = 2,
    LOCK_TAG_BRIDGE = 3
};

typedef struct _MOCK_SPIN_LOCK {
    int Locked;
    int Tag;
} KSPIN_LOCK;

typedef struct _MOCK_KDPC {
    unsigned QueueCount;
} KDPC;

typedef struct _MOCK_WDDM {
    KSPIN_LOCK Lock;
    BOOLEAN Stopping;
    volatile LONG PreemptionPending[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN RejectedPending[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG CompletionPending[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG SubmittedFence[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG LastReportedFence[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN LastReportedValid[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN ReportActive;
    BOOLEAN ReportAgain;
    KDPC ReportDpc;
} BC250_WDDM;

typedef struct _MOCK_DEVICE {
    void *PhoenixKmd;
    void *Wddm;
} BC250_DEVICE;

typedef struct _PHOENIX_KMD_STATE {
    KSPIN_LOCK BridgeLock;
    BC250_PHX_QUEUE_BRIDGE NodeBridges[BC250_PHX_IRQ_QUEUE_COUNT];
    ULONG UnreportedCompletions[BC250_PHX_IRQ_QUEUE_COUNT];
    BOOLEAN BridgeResetFrozen[BC250_PHX_IRQ_QUEUE_COUNT];
    void *PagingState;
    NagiPhxAdapter *Adapter;
} PHOENIX_KMD_STATE;

typedef struct _PHOENIX_PAGING_STATE {
    KSPIN_LOCK QueueLock;
    ULONG QueueCount;
    BOOLEAN WorkerBusy;
} PHOENIX_PAGING_STATE;

static unsigned g_checks;
static unsigned g_fails;
#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fails++;                                                           \
            printf("FAIL line %u: %s\n", (unsigned)__LINE__, #cond);             \
        }                                                                        \
    } while (0)

static KIRQL g_irql = PASSIVE_LEVEL;
static unsigned g_lockAcquires;
static unsigned g_lockReleases;
static unsigned g_heldLockMask;
static unsigned g_dpcQueues;
static int g_lockSeq[32];
static unsigned g_lockSeqLen;

static void reset_lock_trace(void)
{
    g_lockSeqLen = 0u;
    memset(g_lockSeq, 0, sizeof(g_lockSeq));
}

static void KeAcquireSpinLock(KSPIN_LOCK *Lock, KIRQL *OldIrql)
{
    CHECK(Lock != NULL && OldIrql != NULL);
    if (Lock == NULL || OldIrql == NULL) {
        return;
    }
    CHECK(Lock->Locked == 0);
    /* Production lock hierarchy: WddmLock (1) < QueueLock (2) < BridgeLock (3). */
    if (Lock->Tag == LOCK_TAG_WDDM) {
        CHECK((g_heldLockMask & ((1u << LOCK_TAG_QUEUE) | (1u << LOCK_TAG_BRIDGE))) == 0u);
    } else if (Lock->Tag == LOCK_TAG_QUEUE) {
        CHECK((g_heldLockMask & (1u << LOCK_TAG_BRIDGE)) == 0u);
    }
    Lock->Locked = 1;
    if (Lock->Tag > LOCK_TAG_NONE && Lock->Tag <= LOCK_TAG_BRIDGE) {
        g_heldLockMask |= (1u << (unsigned)Lock->Tag);
    }
    if (g_lockSeqLen < (unsigned)(sizeof(g_lockSeq) / sizeof(g_lockSeq[0]))) {
        g_lockSeq[g_lockSeqLen++] = Lock->Tag;
    }
    g_lockAcquires++;
    *OldIrql = g_irql;
    g_irql = DISPATCH_LEVEL;
}

static void KeReleaseSpinLock(KSPIN_LOCK *Lock, KIRQL NewIrql)
{
    CHECK(Lock != NULL);
    if (Lock == NULL) {
        return;
    }
    CHECK(Lock->Locked == 1);
    Lock->Locked = 0;
    if (Lock->Tag > LOCK_TAG_NONE && Lock->Tag <= LOCK_TAG_BRIDGE) {
        g_heldLockMask &= ~(1u << (unsigned)Lock->Tag);
    }
    g_lockReleases++;
    g_irql = NewIrql;
}

static PVOID InterlockedCompareExchangePointer(PVOID volatile *Destination,
                                               PVOID Exchange,
                                               PVOID Comperand)
{
    PVOID prev = *Destination;
    if (prev == Comperand) {
        *Destination = Exchange;
    }
    return prev;
}

static BOOLEAN KeInsertQueueDpc(KDPC *Dpc, PVOID Arg1, PVOID Arg2)
{
    (void)Arg1;
    (void)Arg2;
    CHECK(Dpc != NULL);
    if (Dpc != NULL) {
        Dpc->QueueCount++;
    }
    g_dpcQueues++;
    return TRUE;
}

/* Forward declaration matching driver/kmd/bc250kmd.h for spliced helpers. */
void WddmKickPhoenixPendingReports(_Inout_ BC250_DEVICE *Device, ULONG NodeMask);

/* The fence pair of the SDMA ring, as PhoenixPagingIsInFlight reads it from the adapter. */
static int g_fenceResult;
static uint32_t g_fenceCompleted, g_fenceSubmitted;
int nagi_phx_queue_read_fence(const NagiPhxAdapter *adapter, uint32_t queue, uint32_t *completed, uint32_t *submitted)
{
    CHECK(adapter != NULL && queue == NAGI_PHX_QUEUE_SDMA);
    *completed = g_fenceCompleted;
    *submitted = g_fenceSubmitted;
    return g_fenceResult;
}

#include "phoenix_preempt_atomicity_actual.inc"

#define TEST_ADAPTER_ID 0x100215BFULL

static void init_env(BC250_DEVICE *dev,
                     BC250_WDDM *wddm,
                     PHOENIX_KMD_STATE *state,
                     PHOENIX_PAGING_STATE *pg,
                     int withPagingState)
{
    unsigned int n;

    g_irql = PASSIVE_LEVEL;
    g_lockAcquires = 0u;
    g_lockReleases = 0u;
    g_heldLockMask = 0u;
    g_dpcQueues = 0u;
    reset_lock_trace();

    memset(dev, 0, sizeof(*dev));
    memset(wddm, 0, sizeof(*wddm));
    memset(state, 0, sizeof(*state));
    if (pg != NULL) {
        memset(pg, 0, sizeof(*pg));
        pg->QueueLock.Tag = LOCK_TAG_QUEUE;
    }

    wddm->Lock.Tag = LOCK_TAG_WDDM;
    state->BridgeLock.Tag = LOCK_TAG_BRIDGE;
    dev->Wddm = wddm;
    dev->PhoenixKmd = state;
    state->PagingState = withPagingState ? (void *)pg : NULL;

    for (n = 0u; n < BC250_PHX_IRQ_QUEUE_COUNT; n++) {
        CHECK(Bc250PhxBridgeInit(&state->NodeBridges[n], TEST_ADAPTER_ID, n, 0u) == BC250_PHX_BRIDGE_OK);
    }
}

static unsigned int submit_os_job(PHOENIX_KMD_STATE *state, unsigned int node, unsigned int osFence)
{
    BC250_PHX_SUBMIT_TICKET ticket;
    BC250_PHX_COMPLETION_EVENT ev[4];
    unsigned int cnt = 0u;

    memset(&ticket, 0, sizeof(ticket));
    CHECK(Bc250PhxBridgeReserve(&state->NodeBridges[node], 0, &ticket) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgePublish(&state->NodeBridges[node], &ticket, osFence, ev, 4u, &cnt) == BC250_PHX_BRIDGE_OK);
    CHECK(cnt == 0u);
    return ticket.Seq;
}

/* Models WddmPublishReports preemption gate under wddm->Lock (driver/kmd/wddm.c). */
static BOOLEAN wddm_publish_can_preempt(BC250_DEVICE *dev, BC250_WDDM *wddm, UINT node)
{
    KIRQL irql;
    BOOLEAN busy;
    BOOLEAN canPreempt;

    KeAcquireSpinLock(&wddm->Lock, &irql);
    busy = PhoenixKmdNodeBusy(dev, (ULONG)node);
    canPreempt = (wddm->PreemptionPending[node] != 0 &&
                  wddm->CompletionPending[node] == 0 &&
                  !busy)
                     ? TRUE
                     : FALSE;
    KeReleaseSpinLock(&wddm->Lock, irql);
    return canPreempt;
}

/* Test 1 (Exact 0x119 race):
 * Pop fence N from NodeBridges[0] via Bc250PhxIrqProcessDpc + hold UnreportedCompletions[0].
 * Verify PhoenixKmdNodeBusy(dev, 0) == TRUE BEFORE WddmRecordPhoenixCompletion(N), so
 * preemption is deferred (cannot emit DMA_PREEMPTED(N-1)). Record N into CompletionPending[0],
 * release hold -> verify UnreportedCompletions[0] == 0, PhoenixKmdNodeBusy(dev, 0) == FALSE,
 * ReportDpc queued, AND ReportAgain == TRUE when ReportActive == TRUE. */
static void test_exact_0x119_race(void)
{
    BC250_DEVICE dev;
    BC250_WDDM wddm;
    PHOENIX_KMD_STATE state;
    PHOENIX_PAGING_STATE pg;
    BC250_PHX_QUEUE_BRIDGE *bridges[BC250_PHX_IRQ_QUEUE_COUNT];
    uint64_t epochs[BC250_PHX_IRQ_QUEUE_COUNT];
    BC250_PHX_QUEUE_FENCE_SNAPSHOT snap;
    BC250_PHX_COMPLETION_EVENT evBuf[8];
    BC250_PHX_IRQ_DPC_RESULT dpcRes;
    KIRQL irql;
    unsigned int seq1;
    unsigned int seq2;

    init_env(&dev, &wddm, &state, &pg, 1);

    /* Submit fence N = 100 on node 0 (GFX). */
    seq1 = submit_os_job(&state, BC250_PHX_NODE_GFX, 100u);
    CHECK(seq1 == 1u);
    CHECK(PhoenixKmdNodeBusy(&dev, 0u) == TRUE);
    CHECK(PhoenixKmdNodeUnreported(&dev, 0u) == FALSE);

    /* Preemption arrives for node 0 while last reported fence is N-1 = 99. */
    wddm.LastReportedValid[0] = TRUE;
    wddm.LastReportedFence[0] = 99;
    wddm.PreemptionPending[0] = 1;
    CHECK(wddm_publish_can_preempt(&dev, &wddm, 0u) == FALSE);

    /* DPC pops fence N = 100 from NodeBridges[0] via Bc250PhxIrqProcessDpc and holds
     * UnreportedCompletions[0] under BridgeLock before releasing BridgeLock. */
    memset(&snap, 0, sizeof(snap));
    memset(&dpcRes, 0, sizeof(dpcRes));
    KeAcquireSpinLock(&state.BridgeLock, &irql);
    bridges[0] = &state.NodeBridges[0];
    bridges[1] = &state.NodeBridges[1];
    bridges[2] = &state.NodeBridges[2];
    bridges[3] = &state.NodeBridges[3];
    epochs[0] = state.NodeBridges[0].ResetEpoch;
    epochs[1] = state.NodeBridges[1].ResetEpoch;
    epochs[2] = state.NodeBridges[2].ResetEpoch;
    epochs[3] = state.NodeBridges[3].ResetEpoch;
    snap.ValidMask = (1u << NAGI_PHX_QUEUE_GFX);
    snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = seq1;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = seq1;
    CHECK(Bc250PhxIrqProcessDpc(TEST_ADAPTER_ID, epochs, bridges, NULL, &snap,
                                evBuf, 8u, &dpcRes) == BC250_PHX_IRQ_OK);
    CHECK(dpcRes.EventCount == 1u);
    CHECK(evBuf[0].NodeId == BC250_PHX_NODE_GFX && evBuf[0].SubmissionFenceId == 100u);
    PhoenixBridgeHoldCompletionsLocked(&state, evBuf, dpcRes.EventCount);
    KeReleaseSpinLock(&state.BridgeLock, irql);

    /* Bridge is now empty, and WddmRecordPhoenixCompletion(100) has NOT run yet!
     * This is the exact 0x119 race window: NodeBusy MUST stay TRUE so WddmPublishReports
     * defers preemption and cannot emit DMA_PREEMPTED(99). */
    CHECK(state.NodeBridges[0].Pending.Count == 0u);
    CHECK(wddm.CompletionPending[0] == 0);
    CHECK(state.UnreportedCompletions[0] == 1u);
    CHECK(PhoenixKmdNodeUnreported(&dev, 0u) == TRUE);
    CHECK(PhoenixKmdNodeBusy(&dev, 0u) == TRUE);
    CHECK(wddm_publish_can_preempt(&dev, &wddm, 0u) == FALSE);
    CHECK(PhoenixKmdNodeBusy(&dev, 1u) == FALSE);
    CHECK(PhoenixKmdNodeBusy(&dev, 2u) == FALSE);

    /* Simulate WddmRecordPhoenixCompletion(100) landing into CompletionPending[0]. */
    wddm.SubmittedFence[0] = 100;
    wddm.CompletionPending[0] = 1;

    /* Case 1a: Release with ReportActive == FALSE -> drops to 0, NodeBusy FALSE, queues ReportDpc. */
    wddm.ReportActive = FALSE;
    wddm.ReportAgain = FALSE;
    PhoenixBridgeReleaseCompletions(&dev, &state, evBuf, dpcRes.EventCount);
    CHECK(state.UnreportedCompletions[0] == 0u);
    CHECK(PhoenixKmdNodeUnreported(&dev, 0u) == FALSE);
    CHECK(PhoenixKmdNodeBusy(&dev, 0u) == FALSE);
    CHECK(wddm.ReportDpc.QueueCount == 1u && g_dpcQueues == 1u);
    CHECK(wddm.ReportAgain == FALSE);
    CHECK(g_lockAcquires == g_lockReleases && g_heldLockMask == 0u);

    /* Case 1b: ReportActive == TRUE (DPC already running and already observed NodeBusy == TRUE).
     * Submit fence N = 101, pop + hold, record into CompletionPending[0], release ->
     * MUST queue ReportDpc AND set wddm.ReportAgain = TRUE so the running DPC re-loops! */
    wddm.CompletionPending[0] = 0;
    wddm.LastReportedFence[0] = 100;
    wddm.PreemptionPending[0] = 1;
    wddm.ReportActive = TRUE;
    wddm.ReportAgain = FALSE;

    seq2 = submit_os_job(&state, BC250_PHX_NODE_GFX, 101u);
    CHECK(seq2 == 2u);
    memset(&snap, 0, sizeof(snap));
    memset(&dpcRes, 0, sizeof(dpcRes));
    KeAcquireSpinLock(&state.BridgeLock, &irql);
    epochs[0] = state.NodeBridges[0].ResetEpoch;
    snap.ValidMask = (1u << NAGI_PHX_QUEUE_GFX);
    snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = seq2;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = seq2;
    CHECK(Bc250PhxIrqProcessDpc(TEST_ADAPTER_ID, epochs, bridges, NULL, &snap,
                                evBuf, 8u, &dpcRes) == BC250_PHX_IRQ_OK);
    CHECK(dpcRes.EventCount == 1u && evBuf[0].SubmissionFenceId == 101u);
    PhoenixBridgeHoldCompletionsLocked(&state, evBuf, dpcRes.EventCount);
    KeReleaseSpinLock(&state.BridgeLock, irql);

    CHECK(PhoenixKmdNodeBusy(&dev, 0u) == TRUE);
    CHECK(wddm_publish_can_preempt(&dev, &wddm, 0u) == FALSE);

    wddm.SubmittedFence[0] = 101;
    wddm.CompletionPending[0] = 1;
    PhoenixBridgeReleaseCompletions(&dev, &state, evBuf, dpcRes.EventCount);
    CHECK(state.UnreportedCompletions[0] == 0u);
    CHECK(PhoenixKmdNodeBusy(&dev, 0u) == FALSE);
    CHECK(wddm.ReportDpc.QueueCount == 2u && g_dpcQueues == 2u);
    CHECK(wddm.ReportAgain == TRUE);

    /* RejectedPending alone also triggers kick + ReportAgain, while Stopping or idle suppresses kick. */
    wddm.PreemptionPending[0] = 0;
    wddm.RejectedPending[0] = TRUE;
    wddm.ReportActive = TRUE;
    wddm.ReportAgain = FALSE;
    WddmKickPhoenixPendingReports(&dev, 1u << 0);
    CHECK(wddm.ReportDpc.QueueCount == 3u && wddm.ReportAgain == TRUE);

    wddm.Stopping = TRUE;
    wddm.ReportAgain = FALSE;
    WddmKickPhoenixPendingReports(&dev, 1u << 0);
    CHECK(wddm.ReportDpc.QueueCount == 3u && wddm.ReportAgain == FALSE);

    wddm.Stopping = FALSE;
    wddm.RejectedPending[0] = FALSE;
    WddmKickPhoenixPendingReports(&dev, 1u << 0);
    CHECK(wddm.ReportDpc.QueueCount == 3u && wddm.ReportAgain == FALSE);
    CHECK(g_lockAcquires == g_lockReleases && g_heldLockMask == 0u);
}

/* Test 2 (Multi-node / multi-event refcount):
 * Two concurrent drainers hold events on node 0 -> releasing first keeps NodeBusy == TRUE
 * and does NOT kick; releasing second drops to 0 and kicks WddmKickPhoenixPendingReports for
 * node 0 only. Also exercises multi-queue MORE_DATA + Bc250PhxIrqDrainPending continuation. */
static void test_multinode_refcount(void)
{
    BC250_DEVICE dev;
    BC250_WDDM wddm;
    PHOENIX_KMD_STATE state;
    PHOENIX_PAGING_STATE pg;
    BC250_PHX_COMPLETION_EVENT ev0;
    BC250_PHX_COMPLETION_EVENT ev2;
    KIRQL irql;

    init_env(&dev, &wddm, &state, &pg, 1);

    memset(&ev0, 0, sizeof(ev0));
    ev0.AdapterId = TEST_ADAPTER_ID;
    ev0.ResetEpoch = 1ULL;
    ev0.NodeId = BC250_PHX_NODE_GFX;
    ev0.SubmissionFenceId = 200u;

    memset(&ev2, 0, sizeof(ev2));
    ev2.AdapterId = TEST_ADAPTER_ID;
    ev2.ResetEpoch = 1ULL;
    ev2.NodeId = BC250_PHX_NODE_COMPUTE;
    ev2.SubmissionFenceId = 300u;

    /* Two concurrent drainers hold on node 0, plus one hold on node 2. */
    KeAcquireSpinLock(&state.BridgeLock, &irql);
    PhoenixBridgeHoldCompletionsLocked(&state, &ev0, 1u);
    PhoenixBridgeHoldNodeCompletionLocked(&state, BC250_PHX_NODE_GFX, 1u);
    PhoenixBridgeHoldCompletionsLocked(&state, &ev2, 1u);
    KeReleaseSpinLock(&state.BridgeLock, irql);

    CHECK(state.UnreportedCompletions[0] == 2u);
    CHECK(state.UnreportedCompletions[2] == 1u);

    wddm.PreemptionPending[0] = 1;
    wddm.PreemptionPending[2] = 1;
    wddm.ReportActive = TRUE;
    wddm.ReportAgain = FALSE;

    /* First drainer releases on node 0: refcount 2 -> 1, still busy, NO kick! */
    PhoenixBridgeReleaseCompletions(&dev, &state, &ev0, 1u);
    CHECK(state.UnreportedCompletions[0] == 1u);
    CHECK(PhoenixKmdNodeBusy(&dev, 0u) == TRUE);
    CHECK(PhoenixKmdNodeUnreported(&dev, 0u) == TRUE);
    CHECK(wddm.ReportDpc.QueueCount == 0u && wddm.ReportAgain == FALSE);

    /* Second drainer releases on node 0: refcount 1 -> 0, idle, kicks for node 0 only! */
    PhoenixBridgeReleaseNodeCompletion(&dev, &state, BC250_PHX_NODE_GFX, 1u);
    CHECK(state.UnreportedCompletions[0] == 0u);
    CHECK(PhoenixKmdNodeBusy(&dev, 0u) == FALSE);
    CHECK(PhoenixKmdNodeUnreported(&dev, 0u) == FALSE);
    CHECK(wddm.ReportDpc.QueueCount == 1u && wddm.ReportAgain == TRUE);
    /* Node 2 still held and busy. */
    CHECK(state.UnreportedCompletions[2] == 1u);
    CHECK(PhoenixKmdNodeBusy(&dev, 2u) == TRUE);

    /* Verify zeroMask isolation: with PreemptionPending[0] == 0 and PreemptionPending[2] == 1,
     * holding & releasing node 0 MUST NOT kick based on node 2's PreemptionPending! */
    wddm.PreemptionPending[0] = 0;
    wddm.ReportDpc.QueueCount = 0u;
    wddm.ReportAgain = FALSE;
    KeAcquireSpinLock(&state.BridgeLock, &irql);
    PhoenixBridgeHoldNodeCompletionLocked(&state, BC250_PHX_NODE_GFX, 1u);
    KeReleaseSpinLock(&state.BridgeLock, irql);
    PhoenixBridgeReleaseNodeCompletion(&dev, &state, BC250_PHX_NODE_GFX, 1u);
    CHECK(state.UnreportedCompletions[0] == 0u);
    CHECK(wddm.ReportDpc.QueueCount == 0u && wddm.ReportAgain == FALSE);

    /* Now releasing node 2 drops node 2 to 0 and kicks because PreemptionPending[2] == 1. */
    PhoenixBridgeReleaseCompletions(&dev, &state, &ev2, 1u);
    CHECK(state.UnreportedCompletions[2] == 0u);
    CHECK(PhoenixKmdNodeBusy(&dev, 2u) == FALSE);
    CHECK(wddm.ReportDpc.QueueCount == 1u && wddm.ReportAgain == TRUE);

    /* Multi-count hold/release & underflow clamp on node 1. */
    wddm.PreemptionPending[1] = 1;
    wddm.ReportDpc.QueueCount = 0u;
    wddm.ReportAgain = FALSE;
    KeAcquireSpinLock(&state.BridgeLock, &irql);
    PhoenixBridgeHoldNodeCompletionLocked(&state, BC250_PHX_NODE_PAGING, 3u);
    KeReleaseSpinLock(&state.BridgeLock, irql);
    PhoenixBridgeReleaseNodeCompletion(&dev, &state, BC250_PHX_NODE_PAGING, 2u);
    CHECK(state.UnreportedCompletions[1] == 1u);
    CHECK(PhoenixKmdNodeBusy(&dev, 1u) == TRUE);
    CHECK(wddm.ReportDpc.QueueCount == 0u && wddm.ReportAgain == FALSE);
    /* Over-release clamps cleanly to 0 and kicks once; subsequent release on 0 does not kick. */
    PhoenixBridgeReleaseNodeCompletion(&dev, &state, BC250_PHX_NODE_PAGING, 5u);
    CHECK(state.UnreportedCompletions[1] == 0u);
    CHECK(PhoenixKmdNodeBusy(&dev, 1u) == FALSE);
    CHECK(wddm.ReportDpc.QueueCount == 1u && wddm.ReportAgain == TRUE);
    wddm.ReportAgain = FALSE;
    PhoenixBridgeReleaseNodeCompletion(&dev, &state, BC250_PHX_NODE_PAGING, 1u);
    CHECK(wddm.ReportDpc.QueueCount == 1u && wddm.ReportAgain == FALSE);

    /* Multi-queue MORE_DATA + Bc250PhxIrqDrainPending continuation with hold/release refcount. */
    {
        BC250_PHX_QUEUE_BRIDGE *bridges[BC250_PHX_IRQ_QUEUE_COUNT];
        uint64_t epochs[BC250_PHX_IRQ_QUEUE_COUNT];
        BC250_PHX_QUEUE_FENCE_SNAPSHOT snap;
        BC250_PHX_IRQ_DPC_RESULT dpcRes;
        BC250_PHX_COMPLETION_EVENT batch1[1];
        BC250_PHX_COMPLETION_EVENT batch2[4];
        uint32_t moreCount = 0u;
        uint32_t nextMoreMask = 0u;
        unsigned int seqGfx = submit_os_job(&state, BC250_PHX_NODE_GFX, 501u);
        unsigned int seqCmp = submit_os_job(&state, BC250_PHX_NODE_COMPUTE, 601u);

        memset(&snap, 0, sizeof(snap));
        memset(&dpcRes, 0, sizeof(dpcRes));
        KeAcquireSpinLock(&state.BridgeLock, &irql);
        bridges[0] = &state.NodeBridges[0];
        bridges[1] = &state.NodeBridges[1];
        bridges[2] = &state.NodeBridges[2];
        bridges[3] = &state.NodeBridges[3];
        epochs[0] = state.NodeBridges[0].ResetEpoch;
        epochs[1] = state.NodeBridges[1].ResetEpoch;
        epochs[2] = state.NodeBridges[2].ResetEpoch;
        epochs[3] = state.NodeBridges[3].ResetEpoch;
        snap.ValidMask = (1u << NAGI_PHX_QUEUE_GFX) | (1u << NAGI_PHX_QUEUE_COMPUTE);
        snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = seqGfx;
        snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = seqGfx;
        snap.CompletedSeq[NAGI_PHX_QUEUE_COMPUTE] = seqCmp;
        snap.SubmittedSeq[NAGI_PHX_QUEUE_COMPUTE] = seqCmp;
        CHECK(Bc250PhxIrqProcessDpc(TEST_ADAPTER_ID, epochs, bridges, NULL, &snap,
                                    batch1, 1u, &dpcRes) == BC250_PHX_IRQ_OK);
        CHECK(dpcRes.EventCount == 1u && batch1[0].NodeId == BC250_PHX_NODE_GFX &&
              batch1[0].SubmissionFenceId == 501u);
        CHECK(dpcRes.MoreDataQueueMask == (1u << NAGI_PHX_QUEUE_COMPUTE));
        PhoenixBridgeHoldCompletionsLocked(&state, batch1, dpcRes.EventCount);
        KeReleaseSpinLock(&state.BridgeLock, irql);

        CHECK(PhoenixKmdNodeBusy(&dev, 0u) == TRUE);
        CHECK(PhoenixKmdNodeBusy(&dev, 2u) == TRUE);

        KeAcquireSpinLock(&state.BridgeLock, &irql);
        CHECK(Bc250PhxIrqDrainPending(bridges, batch2, 4u, &moreCount, &nextMoreMask) == BC250_PHX_IRQ_OK);
        CHECK(moreCount == 1u && nextMoreMask == 0u &&
              batch2[0].NodeId == BC250_PHX_NODE_COMPUTE &&
              batch2[0].SubmissionFenceId == 601u);
        PhoenixBridgeHoldCompletionsLocked(&state, batch2, moreCount);
        KeReleaseSpinLock(&state.BridgeLock, irql);

        CHECK(state.UnreportedCompletions[0] == 1u && state.UnreportedCompletions[2] == 1u);
        CHECK(PhoenixKmdNodeBusy(&dev, 0u) == TRUE && PhoenixKmdNodeBusy(&dev, 2u) == TRUE);

        PhoenixBridgeReleaseCompletions(&dev, &state, batch1, 1u);
        CHECK(PhoenixKmdNodeBusy(&dev, 0u) == FALSE && PhoenixKmdNodeBusy(&dev, 2u) == TRUE);
        PhoenixBridgeReleaseCompletions(&dev, &state, batch2, moreCount);
        CHECK(PhoenixKmdNodeBusy(&dev, 0u) == FALSE && PhoenixKmdNodeBusy(&dev, 2u) == FALSE);
    }
    CHECK(g_lockAcquires == g_lockReleases && g_heldLockMask == 0u);
}

/* Test 3 (Node 1 paging pipeline & PagingState == NULL):
 * Verify PhoenixKmdNodeBusy(dev, 1) returns TRUE when QueueCount > 0, WorkerBusy == TRUE,
 * and when PagingState == NULL while NodeBridges[1] or UnreportedCompletions[1] is non-empty.
 * Verify PhoenixKmdNodeBusy(dev, 0) returns TRUE when PagingState == NULL and
 * UnreportedCompletions[0] > 0. Verify QueueLock is acquired before BridgeLock. */
static void test_paging_pipeline_and_null_paging_state(void)
{
    BC250_DEVICE dev;
    BC250_WDDM wddm;
    PHOENIX_KMD_STATE state;
    PHOENIX_PAGING_STATE pg;
    BC250_PHX_SUBMIT_TICKET ticket;
    BC250_PHX_COMPLETION_EVENT ev[4];
    unsigned int cnt = 0u;
    KIRQL irql;

    init_env(&dev, &wddm, &state, &pg, 1);

    /* Idle node 1: must acquire QueueLock BEFORE BridgeLock and return FALSE. */
    reset_lock_trace();
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_PAGING) == FALSE);
    CHECK(g_lockSeqLen == 2u && g_lockSeq[0] == LOCK_TAG_QUEUE && g_lockSeq[1] == LOCK_TAG_BRIDGE);

    /* QueueCount > 0 -> busy (short-circuits under QueueLock). */
    pg.QueueCount = 1u;
    pg.WorkerBusy = FALSE;
    reset_lock_trace();
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_PAGING) == TRUE);
    CHECK(g_lockSeqLen == 1u && g_lockSeq[0] == LOCK_TAG_QUEUE);
    /* Non-paging nodes are unaffected by QueueCount / WorkerBusy and never touch QueueLock. */
    reset_lock_trace();
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_GFX) == FALSE);
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_COMPUTE) == FALSE);
    CHECK(g_lockSeqLen == 2u && g_lockSeq[0] == LOCK_TAG_BRIDGE && g_lockSeq[1] == LOCK_TAG_BRIDGE);

    /* WorkerBusy == TRUE with QueueCount == 0 -> busy. */
    pg.QueueCount = 0u;
    pg.WorkerBusy = TRUE;
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_PAGING) == TRUE);

    /* PagingState == NULL while NodeBridges[1] has a pending job -> MUST return TRUE! */
    init_env(&dev, &wddm, &state, NULL, 0);
    CHECK(state.PagingState == NULL);
    (void)submit_os_job(&state, BC250_PHX_NODE_PAGING, 700u);
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_PAGING) == TRUE);

    /* PagingState == NULL while NodeBridges[1] is empty and UnreportedCompletions[1] > 0 -> TRUE! */
    init_env(&dev, &wddm, &state, NULL, 0);
    KeAcquireSpinLock(&state.BridgeLock, &irql);
    PhoenixBridgeHoldNodeCompletionLocked(&state, BC250_PHX_NODE_PAGING, 1u);
    KeReleaseSpinLock(&state.BridgeLock, irql);
    CHECK(state.NodeBridges[BC250_PHX_NODE_PAGING].Pending.Count == 0u);
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_PAGING) == TRUE);
    PhoenixBridgeReleaseNodeCompletion(&dev, &state, BC250_PHX_NODE_PAGING, 1u);
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_PAGING) == FALSE);

    /* PagingState == NULL on node 0 with UnreportedCompletions[0] > 0 -> MUST return TRUE! */
    KeAcquireSpinLock(&state.BridgeLock, &irql);
    PhoenixBridgeHoldNodeCompletionLocked(&state, BC250_PHX_NODE_GFX, 1u);
    KeReleaseSpinLock(&state.BridgeLock, irql);
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_GFX) == TRUE);
    PhoenixBridgeReleaseNodeCompletion(&dev, &state, BC250_PHX_NODE_GFX, 1u);
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_GFX) == FALSE);

    /* PagingState == NULL with ReservedCount > 0 and DeferredValid != 0 -> busy. */
    memset(&ticket, 0, sizeof(ticket));
    CHECK(Bc250PhxBridgeReserve(&state.NodeBridges[BC250_PHX_NODE_COMPUTE], 0, &ticket) == BC250_PHX_BRIDGE_OK);
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_COMPUTE) == TRUE);
    CHECK(Bc250PhxBridgeAbort(&state.NodeBridges[BC250_PHX_NODE_COMPUTE], &ticket, ev, 4u, &cnt) == BC250_PHX_BRIDGE_OK);
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_COMPUTE) == FALSE);

    state.NodeBridges[BC250_PHX_NODE_COMPUTE].DeferredValid = 1;
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_COMPUTE) == TRUE);
    state.NodeBridges[BC250_PHX_NODE_COMPUTE].DeferredValid = 0;
    CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_COMPUTE) == FALSE);

    /* NULL / out-of-range guards. */
    CHECK(PhoenixKmdNodeBusy(NULL, 0u) == FALSE);
    CHECK(PhoenixKmdNodeBusy(&dev, 3u) == FALSE);
    CHECK(PhoenixKmdNodeUnreported(NULL, 0u) == FALSE);
    CHECK(PhoenixKmdNodeUnreported(&dev, 3u) == FALSE);
    dev.PhoenixKmd = NULL;
    CHECK(PhoenixKmdNodeBusy(&dev, 0u) == FALSE);
    CHECK(PhoenixKmdNodeUnreported(&dev, 0u) == FALSE);
    CHECK(g_lockAcquires == g_lockReleases && g_heldLockMask == 0u);
}

/* Test 4 (BridgeResetFrozen[3]):
 * Verify PhoenixKmdNodeBusy returns TRUE when BridgeResetFrozen[node] == TRUE, and
 * Bc250PhxIrqProcessDpc / Bc250PhxIrqDrainPending with NULL slot for a frozen node
 * skips that node without popping pending jobs while still draining other nodes. */
static void test_bridge_reset_frozen(void)
{
    BC250_DEVICE dev;
    BC250_WDDM wddm;
    PHOENIX_KMD_STATE state;
    PHOENIX_PAGING_STATE pg;
    BC250_PHX_QUEUE_BRIDGE *bridges[BC250_PHX_IRQ_QUEUE_COUNT];
    uint64_t epochs[BC250_PHX_IRQ_QUEUE_COUNT];
    BC250_PHX_QUEUE_FENCE_SNAPSHOT snap;
    BC250_PHX_COMPLETION_EVENT evBuf[8];
    BC250_PHX_IRQ_DPC_RESULT dpcRes;
    unsigned int n;
    unsigned int seq0, seq1, seq2, seq2b;
    unsigned int obsCnt = 0u;
    uint32_t drainCount = 0u;
    uint32_t nextMoreMask = 0u;
    int seenPaging = 0;
    int seenCompute = 0;
    uint32_t i;

    init_env(&dev, &wddm, &state, &pg, 1);

    /* Atomic TryFreezeForReset refuses while UnreportedCompletions[node] > 0, latches
     * BridgeResetFrozen[node] = TRUE when == 0, and UnfreezeReset clears it cleanly. */
    {
        KIRQL irql;
        KeAcquireSpinLock(&state.BridgeLock, &irql);
        PhoenixBridgeHoldNodeCompletionLocked(&state, BC250_PHX_NODE_GFX, 1u);
        KeReleaseSpinLock(&state.BridgeLock, irql);
        CHECK(PhoenixKmdTryFreezeForReset(&dev, BC250_PHX_NODE_GFX) == FALSE);
        CHECK(state.BridgeResetFrozen[BC250_PHX_NODE_GFX] == FALSE);
        PhoenixBridgeReleaseNodeCompletion(&dev, &state, BC250_PHX_NODE_GFX, 1u);
        CHECK(PhoenixKmdTryFreezeForReset(&dev, BC250_PHX_NODE_GFX) == TRUE);
        CHECK(state.BridgeResetFrozen[BC250_PHX_NODE_GFX] == TRUE);
        CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_GFX) == TRUE);
        PhoenixKmdUnfreezeReset(&dev, BC250_PHX_NODE_GFX);
        CHECK(state.BridgeResetFrozen[BC250_PHX_NODE_GFX] == FALSE);
        CHECK(PhoenixKmdNodeBusy(&dev, BC250_PHX_NODE_GFX) == FALSE);
        CHECK(PhoenixKmdTryFreezeForReset(NULL, 0u) == FALSE);
        CHECK(PhoenixKmdTryFreezeForReset(&dev, BC250_PHX_NODE_VCN) == TRUE);
        CHECK(state.BridgeResetFrozen[BC250_PHX_NODE_VCN] == TRUE);
        PhoenixKmdUnfreezeReset(&dev, BC250_PHX_NODE_VCN);
        CHECK(state.BridgeResetFrozen[BC250_PHX_NODE_VCN] == FALSE);
        CHECK(PhoenixKmdTryFreezeForReset(&dev, 4u) == FALSE);
    }

    /* Per-node BridgeResetFrozen[node] makes ONLY that node busy. */
    for (n = 0u; n < BC250_PHX_IRQ_QUEUE_COUNT; n++) {
        state.BridgeResetFrozen[n] = TRUE;
        CHECK(PhoenixKmdNodeBusy(&dev, n) == TRUE);
        CHECK(PhoenixKmdNodeBusy(&dev, (n + 1u) % BC250_PHX_IRQ_QUEUE_COUNT) == FALSE);
        CHECK(PhoenixKmdNodeBusy(&dev, (n + 2u) % BC250_PHX_IRQ_QUEUE_COUNT) == FALSE);
        CHECK(PhoenixKmdNodeBusy(&dev, (n + 3u) % BC250_PHX_IRQ_QUEUE_COUNT) == FALSE);
        state.BridgeResetFrozen[n] = FALSE;
        CHECK(PhoenixKmdNodeBusy(&dev, n) == FALSE);
    }

    /* Also holds when PagingState == NULL. */
    state.PagingState = NULL;
    state.BridgeResetFrozen[0] = TRUE;
    CHECK(PhoenixKmdNodeBusy(&dev, 0u) == TRUE);
    state.BridgeResetFrozen[0] = FALSE;
    state.PagingState = &pg;

    /* Submit 1 job on each of the 3 nodes, freeze node 0, and run Bc250PhxIrqProcessDpc
     * with NULL for frozen node 0 (exact PhoenixKmdDpc wiring). */
    seq0 = submit_os_job(&state, BC250_PHX_NODE_GFX, 800u);
    seq1 = submit_os_job(&state, BC250_PHX_NODE_PAGING, 810u);
    seq2 = submit_os_job(&state, BC250_PHX_NODE_COMPUTE, 820u);
    CHECK(seq0 == 1u && seq1 == 1u && seq2 == 1u);

    state.BridgeResetFrozen[BC250_PHX_NODE_GFX] = TRUE;
    bridges[0] = state.BridgeResetFrozen[0] ? NULL : &state.NodeBridges[0];
    bridges[1] = state.BridgeResetFrozen[1] ? NULL : &state.NodeBridges[1];
    bridges[2] = state.BridgeResetFrozen[2] ? NULL : &state.NodeBridges[2];
    bridges[3] = state.BridgeResetFrozen[3] ? NULL : &state.NodeBridges[3];
    epochs[0] = state.NodeBridges[0].ResetEpoch;
    epochs[1] = state.NodeBridges[1].ResetEpoch;
    epochs[2] = state.NodeBridges[2].ResetEpoch;
    epochs[3] = state.NodeBridges[3].ResetEpoch;

    memset(&snap, 0, sizeof(snap));
    memset(&dpcRes, 0, sizeof(dpcRes));
    snap.ValidMask = BC250_PHX_IRQ_QUEUE_MASK_ALL;
    snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = seq0;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = seq0;
    snap.CompletedSeq[NAGI_PHX_QUEUE_SDMA] = seq1;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_SDMA] = seq1;
    snap.CompletedSeq[NAGI_PHX_QUEUE_COMPUTE] = seq2;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_COMPUTE] = seq2;

    CHECK(Bc250PhxIrqProcessDpc(TEST_ADAPTER_ID, epochs, bridges, NULL, &snap,
                                evBuf, 8u, &dpcRes) == BC250_PHX_IRQ_OK);
    CHECK(dpcRes.EventCount == 2u);
    CHECK((dpcRes.ObservedQueueMask & (1u << NAGI_PHX_QUEUE_GFX)) == 0u);
    CHECK((dpcRes.ObservedQueueMask & (1u << NAGI_PHX_QUEUE_SDMA)) != 0u);
    CHECK((dpcRes.ObservedQueueMask & (1u << NAGI_PHX_QUEUE_COMPUTE)) != 0u);
    for (i = 0u; i < dpcRes.EventCount; i++) {
        CHECK(evBuf[i].NodeId != BC250_PHX_NODE_GFX);
        if (evBuf[i].NodeId == BC250_PHX_NODE_PAGING && evBuf[i].SubmissionFenceId == 810u) {
            seenPaging = 1;
        }
        if (evBuf[i].NodeId == BC250_PHX_NODE_COMPUTE && evBuf[i].SubmissionFenceId == 820u) {
            seenCompute = 1;
        }
    }
    CHECK(seenPaging == 1 && seenCompute == 1);
    /* Frozen node 0 still retains its pending job untouched; nodes 1 & 2 are drained. */
    CHECK(state.NodeBridges[BC250_PHX_NODE_GFX].Pending.Count == 1u);
    CHECK(state.NodeBridges[BC250_PHX_NODE_GFX].CompletedCount == 0ULL);
    CHECK(state.NodeBridges[BC250_PHX_NODE_PAGING].Pending.Count == 0u);
    CHECK(state.NodeBridges[BC250_PHX_NODE_COMPUTE].Pending.Count == 0u);

    /* Bc250PhxIrqDrainPending with NULL frozen node 0 skips node 0 even if EarlyObservedValid
     * is set on node 0, while draining pending completions from node 2. */
    seq2b = submit_os_job(&state, BC250_PHX_NODE_COMPUTE, 821u);
    CHECK(Bc250PhxBridgeObserveIrq(&state.NodeBridges[BC250_PHX_NODE_GFX], TEST_ADAPTER_ID,
                                   BC250_PHX_NODE_GFX, epochs[0], seq0, NULL, 0u, &obsCnt) ==
          BC250_PHX_BRIDGE_MORE_DATA);
    CHECK(Bc250PhxBridgeObserveIrq(&state.NodeBridges[BC250_PHX_NODE_COMPUTE], TEST_ADAPTER_ID,
                                   BC250_PHX_NODE_COMPUTE, epochs[2], seq2b, NULL, 0u, &obsCnt) ==
          BC250_PHX_BRIDGE_MORE_DATA);
    CHECK(Bc250PhxIrqDrainPending(bridges, evBuf, 8u, &drainCount, &nextMoreMask) == BC250_PHX_IRQ_OK);
    CHECK(drainCount == 1u && nextMoreMask == 0u);
    CHECK(evBuf[0].NodeId == BC250_PHX_NODE_COMPUTE && evBuf[0].SubmissionFenceId == 821u);
    CHECK(state.NodeBridges[BC250_PHX_NODE_GFX].Pending.Count == 1u);
    CHECK(state.NodeBridges[BC250_PHX_NODE_COMPUTE].Pending.Count == 0u);
    CHECK(g_lockAcquires == g_lockReleases && g_heldLockMask == 0u);
}

/* A TDR reads this before and after the ring reset: a paging job in the queue, in the worker, on the bridge or on the
 * SDMA ring counts as in flight. A fence that cannot be read counts too. */
static void test_paging_in_flight(void)
{
    PHOENIX_KMD_STATE state;
    PHOENIX_PAGING_STATE pg;
    int adapter;

    memset(&state, 0, sizeof(state));
    memset(&pg, 0, sizeof(pg));
    state.BridgeLock.Tag = LOCK_TAG_BRIDGE;
    pg.QueueLock.Tag = LOCK_TAG_QUEUE;
    CHECK(PhoenixPagingIsInFlight(&state, &pg) == FALSE);

    pg.QueueCount = 1u;
    CHECK(PhoenixPagingIsInFlight(&state, &pg) == TRUE);
    pg.QueueCount = 0u; pg.WorkerBusy = TRUE;
    CHECK(PhoenixPagingIsInFlight(&state, &pg) == TRUE);
    pg.WorkerBusy = FALSE; state.NodeBridges[BC250_PHX_NODE_PAGING].Pending.Count = 1u;
    CHECK(PhoenixPagingIsInFlight(&state, &pg) == TRUE);
    state.NodeBridges[BC250_PHX_NODE_PAGING].Pending.Count = 0u; state.NodeBridges[BC250_PHX_NODE_PAGING].ReservedCount = 1u;
    CHECK(PhoenixPagingIsInFlight(&state, &pg) == TRUE);
    state.NodeBridges[BC250_PHX_NODE_PAGING].ReservedCount = 0u; state.NodeBridges[BC250_PHX_NODE_GFX].Pending.Count = 1u;
    CHECK(PhoenixPagingIsInFlight(&state, &pg) == FALSE);
    state.NodeBridges[BC250_PHX_NODE_GFX].Pending.Count = 0u;

    state.Adapter = (NagiPhxAdapter *)&adapter;
    g_fenceResult = NAGI_PHX_OK; g_fenceCompleted = 7u; g_fenceSubmitted = 7u;
    CHECK(PhoenixPagingIsInFlight(&state, &pg) == FALSE);
    g_fenceSubmitted = 8u;
    CHECK(PhoenixPagingIsInFlight(&state, &pg) == TRUE);
    g_fenceSubmitted = 7u; g_fenceResult = NAGI_PHX_OK - 1;
    CHECK(PhoenixPagingIsInFlight(&state, &pg) == TRUE);
    CHECK(g_lockAcquires == g_lockReleases && g_heldLockMask == 0u);
}

int main(void)
{
    test_exact_0x119_race();
    test_multinode_refcount();
    test_paging_pipeline_and_null_paging_state();
    test_bridge_reset_frozen();
    test_paging_in_flight();

    printf("phoenix_preempt_atomicity_test: %u checks, %u failures\n", g_checks, g_fails);
    return g_fails == 0u ? 0 : 1;
}
