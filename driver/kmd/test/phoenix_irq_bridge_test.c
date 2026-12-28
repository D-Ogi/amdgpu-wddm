/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host unit and adversarial contract test for driver/kmd/phoenix_irq_bridge.h:
 * verifies IH 6.0 fault classification, poll-queue hints, Phoenix-queue <-> WDDM-node
 * completion routing across all 3 queues (0=GFX, 1=PAGING/SDMA, 2=COMPUTE), partial
 * ValidMask filtering, 32-bit sequence wrap-around, lossless multi-queue MORE_DATA
 * drain via Bc250PhxIrqDrainPending(), fail-closed sequence-desync isolation (never
 * retiring pending WDDM jobs on desync), ResetInProgress/stale-epoch/wrong-adapter
 * guards, atomic NodeId/alias validation, and complete NULL/overlap/overflow checks.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "phoenix_irq_bridge.h"

static unsigned g_checks = 0u;
static unsigned g_failures = 0u;

#define CHECK(expr)                                                               \
    do {                                                                          \
        g_checks++;                                                               \
        if (!(expr)) {                                                            \
            g_failures++;                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);       \
        }                                                                         \
    } while (0)

static int
IsAllZero(const void *buf, size_t n)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t i;
    for (i = 0u; i < n; i++) {
        if (p[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

static void
TestFaultAndPollClassification(void)
{
    NagiPhxIrqDrainStats st;

    CHECK(Bc250PhxIrqClassifyFaults(NULL) == BC250_PHX_IRQ_FAULT_NONE);
    CHECK(Bc250PhxIrqPollQueueMask(NULL) == 0u);

    memset(&st, 0, sizeof(st));
    st.drained = 3u;
    st.unhandled_count = 3u;
    CHECK(Bc250PhxIrqClassifyFaults(&st) == BC250_PHX_IRQ_FAULT_NONE);
    CHECK(Bc250PhxIrqPollQueueMask(&st) == 0u);

    memset(&st, 0, sizeof(st));
    st.cp_eop_count = 1u;
    CHECK(Bc250PhxIrqClassifyFaults(&st) == BC250_PHX_IRQ_FAULT_NONE);
    CHECK(Bc250PhxIrqPollQueueMask(&st) ==
          ((1u << NAGI_PHX_QUEUE_GFX) | (1u << NAGI_PHX_QUEUE_COMPUTE)));

    memset(&st, 0, sizeof(st));
    st.sdma_trap_count = 1u;
    CHECK(Bc250PhxIrqPollQueueMask(&st) == (1u << NAGI_PHX_QUEUE_SDMA));

    memset(&st, 0, sizeof(st));
    st.sdma_fence_count = 2u;
    CHECK(Bc250PhxIrqPollQueueMask(&st) == (1u << NAGI_PHX_QUEUE_SDMA));

    memset(&st, 0, sizeof(st));
    st.vcn_unified_count = 1u;
    CHECK(Bc250PhxIrqPollQueueMask(&st) == (1u << NAGI_PHX_QUEUE_VCN));

    memset(&st, 0, sizeof(st));
    st.cp_fault_count = 1u;
    CHECK(Bc250PhxIrqClassifyFaults(&st) == BC250_PHX_IRQ_FAULT_CP);
    st.gfxhub_vm_fault_count = 2u;
    CHECK(Bc250PhxIrqClassifyFaults(&st) == (BC250_PHX_IRQ_FAULT_CP | BC250_PHX_IRQ_FAULT_GFXHUB_VM));
    st.mmhub_vm_fault_count = 1u;
    st.df_fault_count = 1u;
    CHECK(Bc250PhxIrqClassifyFaults(&st) ==
          (BC250_PHX_IRQ_FAULT_CP | BC250_PHX_IRQ_FAULT_GFXHUB_VM |
           BC250_PHX_IRQ_FAULT_MMHUB_VM | BC250_PHX_IRQ_FAULT_DF));
}

static void
TestThreeQueueRoutingPartialMaskAndWrap(void)
{
    BC250_PHX_QUEUE_BRIDGE bGfx, bPag, bCmp, bVcn;
    BC250_PHX_QUEUE_BRIDGE *bridges[BC250_PHX_IRQ_QUEUE_COUNT];
    uint64_t epochs[BC250_PHX_IRQ_QUEUE_COUNT] = { 1ull, 1ull, 1ull, 1ull };
    BC250_PHX_SUBMIT_TICKET t;
    BC250_PHX_COMPLETION_EVENT ev[8];
    NagiPhxIrqDrainStats stats;
    BC250_PHX_QUEUE_FENCE_SNAPSHOT snap;
    BC250_PHX_IRQ_DPC_RESULT res;
    unsigned n = 0u;
    const uint64_t adapterId = 0x15BF0001ull;

    /* Seed GFX near 32-bit wrap (0xFFFFFFFE -> 0xFFFFFFFF -> 1 -> 2)! */
    CHECK(Bc250PhxBridgeInit(&bGfx, adapterId, BC250_PHX_NODE_GFX, 0xFFFFFFFEu) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeInit(&bPag, adapterId, BC250_PHX_NODE_PAGING, 100u) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeInit(&bCmp, adapterId, BC250_PHX_NODE_COMPUTE, 200u) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeInit(&bVcn, adapterId, BC250_PHX_NODE_VCN, 300u) == BC250_PHX_BRIDGE_OK);
    bridges[BC250_PHX_NODE_GFX] = &bGfx;
    bridges[BC250_PHX_NODE_PAGING] = &bPag;
    bridges[BC250_PHX_NODE_COMPUTE] = &bCmp;
    bridges[BC250_PHX_NODE_VCN] = &bVcn;

    /* Publish 2 GFX jobs across 0xFFFFFFFF -> 1 wrap, plus 1 PAGING and 1 COMPUTE job. */
    CHECK(Bc250PhxBridgeReserve(&bGfx, 0, &t) == BC250_PHX_BRIDGE_OK && t.Seq == 0xFFFFFFFFu);
    CHECK(Bc250PhxBridgePublish(&bGfx, &t, 1001u, ev, 8u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
    CHECK(Bc250PhxBridgeReserve(&bGfx, 0, &t) == BC250_PHX_BRIDGE_OK && t.Seq == 1u);
    CHECK(Bc250PhxBridgePublish(&bGfx, &t, 1002u, ev, 8u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
    CHECK(Bc250PhxBridgeReserve(&bPag, 0, &t) == BC250_PHX_BRIDGE_OK && t.Seq == 101u);
    CHECK(Bc250PhxBridgePublish(&bPag, &t, 2001u, ev, 8u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
    CHECK(Bc250PhxBridgeReserve(&bCmp, 0, &t) == BC250_PHX_BRIDGE_OK && t.Seq == 201u);
    CHECK(Bc250PhxBridgePublish(&bCmp, &t, 3001u, ev, 8u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);

    /* Partial ValidMask == 0x0: processes zero queues while preserving DrainStats hints. */
    memset(&stats, 0, sizeof(stats));
    stats.cp_eop_count = 1u;
    memset(&snap, 0, sizeof(snap));
    snap.ValidMask = 0u;
    snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = 1u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = 1u;
    CHECK(Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, &stats, &snap, ev, 8u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.ObservedQueueMask == 0u && res.EventCount == 0u && bGfx.Pending.Count == 2u);
    CHECK(res.PollQueueMask == ((1u << NAGI_PHX_QUEUE_GFX) | (1u << NAGI_PHX_QUEUE_COMPUTE)));

    /* Partial ValidMask == 0x5 (GFX + SDMA only, COMPUTE unsampled -> untouched!). */
    memset(&stats, 0, sizeof(stats));
    stats.drained = 3u;
    stats.cp_eop_count = 2u;
    stats.sdma_fence_count = 1u;
    memset(&snap, 0, sizeof(snap));
    snap.ValidMask = (1u << NAGI_PHX_QUEUE_GFX) | (1u << NAGI_PHX_QUEUE_SDMA);
    snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = 1u; /* retires both 0xFFFFFFFF and 1 across wrap! */
    snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = 1u;
    snap.CompletedSeq[NAGI_PHX_QUEUE_COMPUTE] = 201u; /* masked out by ValidMask */
    snap.SubmittedSeq[NAGI_PHX_QUEUE_COMPUTE] = 999u; /* masked out -> no false desync */
    snap.CompletedSeq[NAGI_PHX_QUEUE_SDMA] = 101u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_SDMA] = 101u;

    memset(&res, 0xCC, sizeof(res));
    CHECK(Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, &stats, &snap, ev, 8u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.FaultMask == BC250_PHX_IRQ_FAULT_NONE);
    CHECK(res.ObservedQueueMask == ((1u << NAGI_PHX_QUEUE_GFX) | (1u << NAGI_PHX_QUEUE_SDMA)));
    CHECK(res.StaleQueueMask == 0u && res.MoreDataQueueMask == 0u && res.SequenceDesyncMask == 0u);
    CHECK(res.EventCount == 3u);
    CHECK(ev[0].NodeId == BC250_PHX_NODE_GFX && ev[0].SubmissionFenceId == 1001u && ev[0].HardwareSeq == 0xFFFFFFFFu);
    CHECK(ev[1].NodeId == BC250_PHX_NODE_GFX && ev[1].SubmissionFenceId == 1002u && ev[1].HardwareSeq == 1u);
    CHECK(ev[2].NodeId == BC250_PHX_NODE_PAGING && ev[2].SubmissionFenceId == 2001u && ev[2].HardwareSeq == 101u);
    CHECK(bGfx.Pending.Count == 0u && bPag.Pending.Count == 0u && bCmp.Pending.Count == 1u);

    /* Now poll COMPUTE alone (ValidMask == 0x2) -> retires WDDM node 2! */
    memset(&snap, 0, sizeof(snap));
    snap.ValidMask = (1u << NAGI_PHX_QUEUE_COMPUTE);
    snap.CompletedSeq[NAGI_PHX_QUEUE_COMPUTE] = 201u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_COMPUTE] = 201u;
    CHECK(Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, NULL, &snap, ev, 8u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.ObservedQueueMask == (1u << NAGI_PHX_QUEUE_COMPUTE) && res.EventCount == 1u);
    CHECK(ev[0].NodeId == BC250_PHX_NODE_COMPUTE && ev[0].SubmissionFenceId == 3001u && ev[0].HardwareSeq == 201u);
    CHECK(bCmp.Pending.Count == 0u);

    /* Publish & poll VCN unified queue (ValidMask == 0x8) -> retires WDDM node 3! */
    CHECK(Bc250PhxBridgeReserve(&bVcn, 0, &t) == BC250_PHX_BRIDGE_OK && t.Seq == 301u);
    CHECK(Bc250PhxBridgePublish(&bVcn, &t, 4001u, ev, 8u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
    memset(&stats, 0, sizeof(stats));
    stats.vcn_unified_count = 1u;
    memset(&snap, 0, sizeof(snap));
    snap.ValidMask = (1u << NAGI_PHX_QUEUE_VCN);
    snap.CompletedSeq[NAGI_PHX_QUEUE_VCN] = 301u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_VCN] = 301u;
    CHECK(Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, &stats, &snap, ev, 8u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.PollQueueMask == (1u << NAGI_PHX_QUEUE_VCN));
    CHECK(res.ObservedQueueMask == (1u << NAGI_PHX_QUEUE_VCN) && res.EventCount == 1u);
    CHECK(ev[0].NodeId == BC250_PHX_NODE_VCN && ev[0].SubmissionFenceId == 4001u && ev[0].HardwareSeq == 301u);
    CHECK(bVcn.Pending.Count == 0u);

    /* Inactive COMPUTE and VCN nodes (NULL bridges) + NULL DrainStats (timer poll). */
    bridges[BC250_PHX_NODE_COMPUTE] = NULL;
    bridges[BC250_PHX_NODE_VCN] = NULL;
    CHECK(Bc250PhxBridgeReserve(&bGfx, 0, &t) == BC250_PHX_BRIDGE_OK && t.Seq == 2u);
    CHECK(Bc250PhxBridgePublish(&bGfx, &t, 1003u, ev, 8u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
    memset(&snap, 0, sizeof(snap));
    snap.ValidMask = BC250_PHX_IRQ_QUEUE_MASK_ALL;
    snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = 2u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = 2u;
    snap.CompletedSeq[NAGI_PHX_QUEUE_COMPUTE] = 202u; /* ignored cleanly because bridge is NULL */
    snap.SubmittedSeq[NAGI_PHX_QUEUE_COMPUTE] = 202u;
    snap.CompletedSeq[NAGI_PHX_QUEUE_SDMA] = 0u; /* idle zero completedSeq skipped */
    snap.SubmittedSeq[NAGI_PHX_QUEUE_SDMA] = 101u;
    CHECK(Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, NULL, &snap, ev, 8u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.FaultMask == 0u && res.PollQueueMask == 0u);
    CHECK(res.ObservedQueueMask == (1u << NAGI_PHX_QUEUE_GFX));
    CHECK(res.EventCount == 1u && ev[0].SubmissionFenceId == 1003u);
}

static void
TestLosslessMoreDataDesyncFailClosedAndReset(void)
{
    BC250_PHX_QUEUE_BRIDGE bGfx, bPag, bCmp;
    BC250_PHX_QUEUE_BRIDGE *bridges[BC250_PHX_IRQ_QUEUE_COUNT];
    uint64_t epochs[BC250_PHX_IRQ_QUEUE_COUNT] = { 1ull, 1ull, 1ull, 1ull };
    BC250_PHX_SUBMIT_TICKET t, tReserved;
    BC250_PHX_COMPLETION_EVENT ev[2];
    BC250_PHX_COMPLETION_EVENT collected[16];
    NagiPhxIrqDrainStats stats;
    BC250_PHX_QUEUE_FENCE_SNAPSHOT snap;
    BC250_PHX_IRQ_DPC_RESULT res;
    unsigned n = 0u;
    uint32_t total = 0u, batch = 0u, moreMask = 0u, i;
    const uint64_t adapterId = 0x15BF0002ull;

    CHECK(Bc250PhxBridgeInit(&bGfx, adapterId, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeInit(&bPag, adapterId, BC250_PHX_NODE_PAGING, 0u) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeInit(&bCmp, adapterId, BC250_PHX_NODE_COMPUTE, 0u) == BC250_PHX_BRIDGE_OK);
    bridges[BC250_PHX_NODE_GFX] = &bGfx;
    bridges[BC250_PHX_NODE_PAGING] = &bPag;
    bridges[BC250_PHX_NODE_COMPUTE] = &bCmp;
    bridges[BC250_PHX_NODE_VCN] = NULL;

    /* Idle post-Init epoch (IssuedInEpoch == 0): stray writeback is STALE, zero desync. */
    memset(&snap, 0, sizeof(snap));
    snap.ValidMask = (1u << NAGI_PHX_QUEUE_GFX);
    snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = 1u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = 1u;
    CHECK(Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, NULL, &snap, ev, 2u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.StaleQueueMask == (1u << NAGI_PHX_QUEUE_GFX) && res.SequenceDesyncMask == 0u && res.EventCount == 0u);

    /* Queue 3 GFX + 2 COMPUTE + 2 SDMA jobs = 7 completions; buffer holds only 2! */
    for (i = 0u; i < 3u; i++) {
        CHECK(Bc250PhxBridgeReserve(&bGfx, 0, &t) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgePublish(&bGfx, &t, 100u + i, ev, 2u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
    }
    for (i = 0u; i < 2u; i++) {
        CHECK(Bc250PhxBridgeReserve(&bCmp, 0, &t) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgePublish(&bCmp, &t, 200u + i, ev, 2u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
    }
    for (i = 0u; i < 2u; i++) {
        CHECK(Bc250PhxBridgeReserve(&bPag, 0, &t) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgePublish(&bPag, &t, 300u + i, ev, 2u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
    }

    memset(&stats, 0, sizeof(stats));
    stats.cp_eop_count = 5u;
    stats.sdma_trap_count = 2u;
    stats.gfxhub_vm_fault_count = 1u; /* Fault must surface even while OutEvents overflows! */

    memset(&snap, 0, sizeof(snap));
    snap.ValidMask = BC250_PHX_IRQ_QUEUE_MASK_ALL;
    snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = 3u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = 3u;
    snap.CompletedSeq[NAGI_PHX_QUEUE_COMPUTE] = 2u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_COMPUTE] = 2u;
    snap.CompletedSeq[NAGI_PHX_QUEUE_SDMA] = 2u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_SDMA] = 2u;

    CHECK(Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, &stats, &snap, ev, 2u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.FaultMask == BC250_PHX_IRQ_FAULT_GFXHUB_VM);
    CHECK(res.ObservedQueueMask == 0x7u);
    CHECK(res.MoreDataQueueMask == 0x7u);
    CHECK(res.EventCount == 2u);
    memcpy(&collected[total], ev, res.EventCount * sizeof(ev[0]));
    total += res.EventCount;

    /* Probe DrainPending with MaxEvents == 0 (OutEvents == NULL): returns 0 events, full 3-active-queue moreMask. */
    CHECK(Bc250PhxIrqDrainPending(bridges, NULL, 0u, &batch, &moreMask) == BC250_PHX_IRQ_OK);
    CHECK(batch == 0u && moreMask == 0x7u);

    while (moreMask != 0u) {
        CHECK(Bc250PhxIrqDrainPending(bridges, ev, 2u, &batch, &moreMask) == BC250_PHX_IRQ_OK);
        CHECK(batch > 0u && total + batch <= 16u);
        memcpy(&collected[total], ev, batch * sizeof(ev[0]));
        total += batch;
    }
    CHECK(total == 7u);
    CHECK(collected[0].NodeId == BC250_PHX_NODE_GFX && collected[0].SubmissionFenceId == 100u);
    CHECK(collected[1].NodeId == BC250_PHX_NODE_GFX && collected[1].SubmissionFenceId == 101u);
    CHECK(collected[2].NodeId == BC250_PHX_NODE_GFX && collected[2].SubmissionFenceId == 102u);
    CHECK(collected[3].NodeId == BC250_PHX_NODE_COMPUTE && collected[3].SubmissionFenceId == 200u);
    CHECK(collected[4].NodeId == BC250_PHX_NODE_COMPUTE && collected[4].SubmissionFenceId == 201u);
    CHECK(collected[5].NodeId == BC250_PHX_NODE_PAGING && collected[5].SubmissionFenceId == 300u);
    CHECK(collected[6].NodeId == BC250_PHX_NODE_PAGING && collected[6].SubmissionFenceId == 301u);
    CHECK(bGfx.Pending.Count == 0u && bCmp.Pending.Count == 0u && bPag.Pending.Count == 0u);

    /* Critical fail-closed desync proof: queue COMPUTE has pending job (seq 3, fence 203),
     * CompletedSeq == 3 lies inside [2..3], BUT SubmittedSeq == 5 != LastIssuedSeq (3)!
     * ProcessDpc MUST set SequenceDesyncMask, MUST NOT call ObserveIrq, MUST emit 0 events,
     * and MUST leave bCmp.Pending.Count == 1 intact for ResetEpoch! */
    CHECK(Bc250PhxBridgeReserve(&bCmp, 0, &t) == BC250_PHX_BRIDGE_OK && t.Seq == 3u);
    CHECK(Bc250PhxBridgePublish(&bCmp, &t, 203u, ev, 2u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
    CHECK(Bc250PhxBridgeReserve(&bGfx, 0, &t) == BC250_PHX_BRIDGE_OK && t.Seq == 4u);
    CHECK(Bc250PhxBridgePublish(&bGfx, &t, 104u, ev, 2u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
    CHECK(Bc250PhxBridgeReserve(&bPag, 0, &tReserved) == BC250_PHX_BRIDGE_OK && tReserved.Seq == 3u);

    epochs[BC250_PHX_NODE_GFX] = 99ull; /* stale epoch on GFX */
    memset(&stats, 0, sizeof(stats));
    stats.cp_fault_count = 1u;
    stats.df_fault_count = 1u;
    memset(&snap, 0, sizeof(snap));
    snap.ValidMask = BC250_PHX_IRQ_QUEUE_MASK_ALL;
    snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = 4u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = 4u;
    snap.CompletedSeq[NAGI_PHX_QUEUE_COMPUTE] = 3u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_COMPUTE] = 5u; /* desync on pending job! */
    snap.CompletedSeq[NAGI_PHX_QUEUE_SDMA] = 2u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_SDMA] = 2u; /* ReservedCount == 1 -> no false desync */

    CHECK(Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, &stats, &snap, ev, 2u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.FaultMask == (BC250_PHX_IRQ_FAULT_CP | BC250_PHX_IRQ_FAULT_DF));
    CHECK(res.StaleQueueMask == (1u << NAGI_PHX_QUEUE_GFX));
    CHECK(res.SequenceDesyncMask == (1u << NAGI_PHX_QUEUE_COMPUTE));
    CHECK((res.ObservedQueueMask & (1u << NAGI_PHX_QUEUE_COMPUTE)) == 0u);
    CHECK(res.EventCount == 0u && bGfx.Pending.Count == 1u && bCmp.Pending.Count == 1u);

    /* SubmittedSeq == 0 on active epoch also triggers SequenceDesyncMask and leaves Pending intact! */
    memset(&snap, 0, sizeof(snap));
    snap.ValidMask = (1u << NAGI_PHX_QUEUE_COMPUTE);
    snap.CompletedSeq[NAGI_PHX_QUEUE_COMPUTE] = 3u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_COMPUTE] = 0u;
    CHECK(Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, NULL, &snap, ev, 2u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.SequenceDesyncMask == (1u << NAGI_PHX_QUEUE_COMPUTE) && res.EventCount == 0u && bCmp.Pending.Count == 1u);

    /* ResetInProgress == 1 on GFX: ProcessDpc reports STALE (zero desync), DrainPending skips cleanly. */
    epochs[BC250_PHX_NODE_GFX] = 1ull;
    bGfx.ResetInProgress = 1;
    memset(&snap, 0, sizeof(snap));
    snap.ValidMask = (1u << NAGI_PHX_QUEUE_GFX);
    snap.CompletedSeq[NAGI_PHX_QUEUE_GFX] = 4u;
    snap.SubmittedSeq[NAGI_PHX_QUEUE_GFX] = 99u;
    CHECK(Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, NULL, &snap, ev, 2u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.StaleQueueMask == (1u << NAGI_PHX_QUEUE_GFX) && res.SequenceDesyncMask == 0u && res.EventCount == 0u);
    bridges[BC250_PHX_NODE_COMPUTE] = NULL; /* also exercises NULL slot inside DrainPending */
    CHECK(Bc250PhxIrqDrainPending(bridges, ev, 2u, &batch, &moreMask) == BC250_PHX_IRQ_OK);
    CHECK(batch == 0u && moreMask == 0u);
    bGfx.ResetInProgress = 0;

    /* Wrong AdapterId passed to ProcessDpc: bridge marks STALE and retires nothing. */
    CHECK(Bc250PhxIrqProcessDpc(0xDEADull, epochs, bridges, NULL, &snap, ev, 2u, &res) == BC250_PHX_IRQ_OK);
    CHECK(res.StaleQueueMask == (1u << NAGI_PHX_QUEUE_GFX) && res.EventCount == 0u && bGfx.Pending.Count == 1u);

    /* Abort the reserved SDMA ticket cleanly. */
    CHECK(Bc250PhxBridgeAbort(&bPag, &tReserved, ev, 2u, &n) == BC250_PHX_BRIDGE_OK);
}

static void
TestFailClosedContracts(void)
{
    BC250_PHX_QUEUE_BRIDGE bGfx, bPag;
    BC250_PHX_QUEUE_BRIDGE *bridges[BC250_PHX_IRQ_QUEUE_COUNT] = { &bGfx, &bPag, NULL, NULL };
    BC250_PHX_QUEUE_BRIDGE *dupBridges[BC250_PHX_IRQ_QUEUE_COUNT] = { &bGfx, &bGfx, NULL, NULL };
    BC250_PHX_QUEUE_BRIDGE *swappedBridges[BC250_PHX_IRQ_QUEUE_COUNT] = { &bPag, &bGfx, NULL, NULL };
    uint64_t epochs[BC250_PHX_IRQ_QUEUE_COUNT] = { 1ull, 1ull, 1ull, 1ull };
    BC250_PHX_QUEUE_FENCE_SNAPSHOT snap;
    NagiPhxIrqDrainStats stats;
    BC250_PHX_IRQ_DPC_RESULT res;
    BC250_PHX_COMPLETION_EVENT ev[2];
    uint32_t cnt = 99u, more = 99u;

    CHECK(Bc250PhxBridgeInit(&bGfx, 1ull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeInit(&bPag, 1ull, BC250_PHX_NODE_PAGING, 0u) == BC250_PHX_BRIDGE_OK);
    memset(&snap, 0, sizeof(snap));
    memset(&stats, 0, sizeof(stats));

    /* NULL arguments fail closed and zero *OutResult when non-overlapping. */
    memset(&res, 0x5A, sizeof(res));
    CHECK(Bc250PhxIrqProcessDpc(1ull, NULL, bridges, NULL, &snap, ev, 2u, &res) == BC250_PHX_IRQ_ERR_NULL &&
          IsAllZero(&res, sizeof(res)));
    memset(&res, 0x5A, sizeof(res));
    CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, NULL, NULL, &snap, ev, 2u, &res) == BC250_PHX_IRQ_ERR_NULL &&
          IsAllZero(&res, sizeof(res)));
    memset(&res, 0x5A, sizeof(res));
    CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, NULL, NULL, ev, 2u, &res) == BC250_PHX_IRQ_ERR_NULL &&
          IsAllZero(&res, sizeof(res)));
    CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, NULL, &snap, ev, 2u, NULL) == BC250_PHX_IRQ_ERR_NULL);
    memset(&res, 0x5A, sizeof(res));
    CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, NULL, &snap, NULL, 2u, &res) == BC250_PHX_IRQ_ERR_NULL &&
          IsAllZero(&res, sizeof(res)));

    /* Overlap guards: OutResult vs every input/bridge/OutEvents (NEVER clobbers input even when another arg is NULL!). */
    {
        union {
            BC250_PHX_QUEUE_FENCE_SNAPSHOT snap;
            NagiPhxIrqDrainStats stats;
            uint64_t epochs[BC250_PHX_IRQ_QUEUE_COUNT];
            BC250_PHX_COMPLETION_EVENT ev[2];
            BC250_PHX_QUEUE_BRIDGE *bridges[BC250_PHX_IRQ_QUEUE_COUNT];
            BC250_PHX_IRQ_DPC_RESULT res;
        } u;

        memset(&u, 0, sizeof(u));
        u.snap.ValidMask = 1u;
        u.snap.CompletedSeq[0] = 7u;
        CHECK(Bc250PhxIrqProcessDpc(1ull, NULL, bridges, NULL, &u.snap, ev, 2u, &u.res) == BC250_PHX_IRQ_ERR_NULL);
        CHECK(u.snap.ValidMask == 1u && u.snap.CompletedSeq[0] == 7u);

        memset(&u, 0, sizeof(u));
        u.epochs[0] = 42ull;
        CHECK(Bc250PhxIrqProcessDpc(1ull, u.epochs, bridges, NULL, &snap, ev, 2u, &u.res) == BC250_PHX_IRQ_ERR_NULL);
        CHECK(u.epochs[0] == 42ull);

        memset(&u, 0, sizeof(u));
        u.stats.cp_fault_count = 3u;
        CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, &u.stats, &snap, ev, 2u, &u.res) == BC250_PHX_IRQ_ERR_NULL);
        CHECK(u.stats.cp_fault_count == 3u);

        memset(&u, 0, sizeof(u));
        u.ev[0].SubmissionFenceId = 999u;
        CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, NULL, &snap, u.ev, 2u, &u.res) == BC250_PHX_IRQ_ERR_NULL);
        CHECK(u.ev[0].SubmissionFenceId == 999u);

        memset(&u, 0, sizeof(u));
        u.bridges[0] = &bGfx;
        CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, u.bridges, NULL, &snap, ev, 2u, &u.res) == BC250_PHX_IRQ_ERR_NULL);
        CHECK(u.bridges[0] == &bGfx);

        /* OutResult overlapping NodeBridges[0] (live bridge state must stay intact!). */
        CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, NULL, &snap, ev, 2u,
                                    (BC250_PHX_IRQ_DPC_RESULT *)(void *)&bGfx) == BC250_PHX_IRQ_ERR_NULL);
        CHECK(bGfx.AdapterId == 1ull && bGfx.ResetEpoch == 1ull);

        /* OutEvents overlapping Snapshot / ObservedEpochs / DrainStats / NodeBridges / NodeBridges[0]. */
        CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, NULL, &snap,
                                    (BC250_PHX_COMPLETION_EVENT *)(void *)&snap, 1u, &res) == BC250_PHX_IRQ_ERR_NULL);
        CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, NULL, &snap,
                                    (BC250_PHX_COMPLETION_EVENT *)(void *)epochs, 1u, &res) == BC250_PHX_IRQ_ERR_NULL);
        CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, &stats, &snap,
                                    (BC250_PHX_COMPLETION_EVENT *)(void *)&stats, 1u, &res) == BC250_PHX_IRQ_ERR_NULL);
        CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, NULL, &snap,
                                    (BC250_PHX_COMPLETION_EVENT *)(void *)bridges, 1u, &res) == BC250_PHX_IRQ_ERR_NULL);
        CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, NULL, &snap,
                                    (BC250_PHX_COMPLETION_EVENT *)(void *)&bGfx, 1u, &res) == BC250_PHX_IRQ_ERR_NULL);
    }

    /* Invalid AdapterId == 0, out-of-range ValidMask bits >= 4, and aliased NodeBridges[] fail closed. */
    memset(&res, 0x5A, sizeof(res));
    CHECK(Bc250PhxIrqProcessDpc(0ull, epochs, bridges, NULL, &snap, ev, 2u, &res) == BC250_PHX_IRQ_ERR_INVALID &&
          IsAllZero(&res, sizeof(res)));
    snap.ValidMask = 0x10u;
    memset(&res, 0x5A, sizeof(res));
    CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, bridges, NULL, &snap, ev, 2u, &res) == BC250_PHX_IRQ_ERR_INVALID &&
          IsAllZero(&res, sizeof(res)));
    snap.ValidMask = BC250_PHX_IRQ_QUEUE_MASK_ALL;
    memset(&res, 0x5A, sizeof(res));
    CHECK(Bc250PhxIrqProcessDpc(1ull, epochs, dupBridges, NULL, &snap, ev, 2u, &res) == BC250_PHX_IRQ_ERR_INVALID &&
          IsAllZero(&res, sizeof(res)));

    /* DrainPending fail-closed checks: NULL, overlaps, duplicate bridges, and mis-wired NodeId (atomic!). */
    CHECK(Bc250PhxIrqDrainPending(NULL, ev, 2u, &cnt, &more) == BC250_PHX_IRQ_ERR_NULL && cnt == 0u && more == 0u);
    cnt = 99u; more = 99u;
    CHECK(Bc250PhxIrqDrainPending(bridges, NULL, 2u, &cnt, &more) == BC250_PHX_IRQ_ERR_NULL && cnt == 0u && more == 0u);
    CHECK(Bc250PhxIrqDrainPending(bridges, ev, 2u, NULL, &more) == BC250_PHX_IRQ_ERR_NULL && more == 0u);
    CHECK(Bc250PhxIrqDrainPending(bridges, ev, 2u, &cnt, NULL) == BC250_PHX_IRQ_ERR_NULL && cnt == 0u);
    CHECK(Bc250PhxIrqDrainPending(bridges, ev, 2u, &cnt, &cnt) == BC250_PHX_IRQ_ERR_NULL);
    CHECK(Bc250PhxIrqDrainPending(bridges, ev, 2u, (uint32_t *)(void *)&ev[0], &more) == BC250_PHX_IRQ_ERR_NULL);
    CHECK(Bc250PhxIrqDrainPending(bridges, ev, 2u, &cnt, (uint32_t *)(void *)&bGfx) == BC250_PHX_IRQ_ERR_NULL);
    CHECK(Bc250PhxIrqDrainPending(bridges, (BC250_PHX_COMPLETION_EVENT *)(void *)bridges, 1u, &cnt, &more) ==
          BC250_PHX_IRQ_ERR_NULL);
    CHECK(Bc250PhxIrqDrainPending(bridges, (BC250_PHX_COMPLETION_EVENT *)(void *)&bGfx, 1u, &cnt, &more) ==
          BC250_PHX_IRQ_ERR_NULL);
    CHECK(Bc250PhxIrqDrainPending(dupBridges, ev, 2u, &cnt, &more) == BC250_PHX_IRQ_ERR_INVALID);
    CHECK(Bc250PhxIrqDrainPending(swappedBridges, ev, 2u, &cnt, &more) == BC250_PHX_IRQ_ERR_INVALID);
}

int
main(void)
{
    TestFaultAndPollClassification();
    TestThreeQueueRoutingPartialMaskAndWrap();
    TestLosslessMoreDataDesyncFailClosedAndReset();
    TestFailClosedContracts();
    printf("phoenix_irq_bridge: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
