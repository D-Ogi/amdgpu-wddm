/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host unit and adversarial contract test for phoenix_submit_bridge.h.
 * Covers:
 * - Differing private hardware Seq vs OS SubmissionFenceId (single job, zero deferred work)
 * - 32-bit sequence wrap UINT32_MAX -> 1 (zero reserved/skipped)
 * - Long-lived epoch sliding window past 2^31 submissions and across wrap without reset
 * - Interrupt arriving BEFORE Publish returns (early evidence retention)
 * - Self-test isolation (self-test advances Seq and never completes an OS job)
 * - Multi-adapter and multi-queue scoping (foreign ticket preserved, zero ReservedCount leak)
 * - Out-of-order Publish rejection (strict FIFO Seq invariant)
 * - Ordered deferred software-only fences (empty immediate, tail fold, drain fold, reserved HW ordering, abort flush)
 * - Engine reset + MORE_DATA lossless continuation + LastResetCompleted preservation (up to 64 fences)
 * - Engine reset deferred/folded SW fence preservation (never silently dropped)
 * - Late IRQ vector from prior epoch and stale pre-reset writeback
 * - Resubmission rules (retained paging ID, new render ID, never replay already-completed job)
 * - Public Bc250PhxBridgeDrain after MORE_DATA, duplicate/regressing SW fence rejection
 */
#include <stdio.h>
#include <string.h>
#include "phoenix_submit_bridge.h"

static unsigned g_checks, g_failures;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failures; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static void check_hip_identity(void)
{
    BC250_PHX_QUEUE_BRIDGE q;
    BC250_PHX_SUBMIT_TICKET ticket;
    BC250_PHX_COMPLETION_EVENT done[2];
    BC250_PHX_RESUBMIT_ITEM retry[2];
    const unsigned long long id = 0x1234567800000042ull;
    unsigned n = 0, m = 0, i;
    int now = 0;
    memset(done, 0xff, sizeof(done));
    memset(retry, 0xff, sizeof(retry));
    CHECK(Bc250PhxBridgeInit(&q, 7ull, BC250_PHX_NODE_COMPUTE, 1u) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeReserve(&q, 0, &ticket) == BC250_PHX_BRIDGE_OK);
    CHECK(ticket.HipJournalId == 0ull);
    ticket.HipJournalId = id;
    CHECK(Bc250PhxBridgeObserveIrq(&q, 7ull, BC250_PHX_NODE_COMPUTE, 1ull,
                                   ticket.Seq, done, 2u, &n) == BC250_PHX_BRIDGE_OK && !n);
    CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 12u, &now) == BC250_PHX_BRIDGE_OK && !now);
    CHECK(Bc250PhxBridgePublish(&q, &ticket, 11u, done, 2u, &n) == BC250_PHX_BRIDGE_OK);
    CHECK(n == 1u && done[0].SubmissionFenceId == 12u && done[0].HipJournalId == id);
    CHECK(Bc250PhxBridgeDrain(&q, done, 2u, &n) == BC250_PHX_BRIDGE_OK && !n);

    /* A reused ticket and an immediate deferred completion must not leak the last ID. */
    CHECK(Bc250PhxBridgeReserve(&q, 0, &ticket) == BC250_PHX_BRIDGE_OK && !ticket.HipJournalId);
    CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 14u, &now) == BC250_PHX_BRIDGE_OK && !now);
    CHECK(Bc250PhxBridgeAbort(&q, &ticket, done, 2u, &n) == BC250_PHX_BRIDGE_OK);
    CHECK(n == 1u && !done[0].HardwareSeq && !done[0].HipJournalId);

    for (i = 0; i < 3u; ++i) {
        CHECK(Bc250PhxBridgeReserve(&q, 0, &ticket) == BC250_PHX_BRIDGE_OK && !ticket.HipJournalId);
        ticket.HipJournalId = id + i;
        CHECK(Bc250PhxBridgePublish(&q, &ticket, 20u + i, done, 2u, &n) == BC250_PHX_BRIDGE_OK && !n);
    }
    done[1].HipJournalId = retry[1].HipJournalId = ~0ull;
    CHECK(Bc250PhxBridgeResetEpoch(&q, ticket.Seq - 1u, done, 1u, &n, retry, 1u, &m) ==
          BC250_PHX_BRIDGE_MORE_DATA);
    CHECK(n == 1u && !m && done[0].HipJournalId == id);
    CHECK(done[1].HipJournalId == ~0ull && retry[1].HipJournalId == ~0ull);
    CHECK(Bc250PhxBridgeResetEpoch(&q, 0u, done, 1u, &n, retry, 1u, &m) == BC250_PHX_BRIDGE_OK);
    CHECK(n == 1u && m == 1u && done[0].HipJournalId == id + 1u &&
          retry[0].HipJournalId == id + 2u && retry[0].OldSubmissionFenceId == 22u);
    CHECK(done[1].HipJournalId == ~0ull && retry[1].HipJournalId == ~0ull);
    CHECK(q.ResetEpoch == 2ull && !q.Pending.Count);

    /* Reset may emit a software fence without a hardware job. */
    CHECK(Bc250PhxBridgeReserve(&q, 0, &ticket) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 35u, &now) == BC250_PHX_BRIDGE_OK && !now);
    done[0].HipJournalId = id;
    CHECK(Bc250PhxBridgeResetEpoch(&q, 0u, done, 1u, &n, retry, 1u, &m) == BC250_PHX_BRIDGE_OK);
    CHECK(n == 1u && !m && done[0].SubmissionFenceId == 35u &&
          !done[0].HardwareSeq && !done[0].HipJournalId);
    CHECK(Bc250PhxBridgePublish(&q, &ticket, 34u, done, 1u, &n) == BC250_PHX_BRIDGE_STALE);

    /* A pending software completion can be emitted at a self-test publish. */
    CHECK(Bc250PhxBridgeReserve(&q, 0, &ticket) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 37u, &now) == BC250_PHX_BRIDGE_OK && !now);
    done[0].HipJournalId = id;
    CHECK(Bc250PhxBridgeAbort(&q, &ticket, done, 0u, &n) == BC250_PHX_BRIDGE_MORE_DATA);
    CHECK(!n && done[0].HipJournalId == id);
    ticket.HipJournalId = id;
    CHECK(Bc250PhxBridgeReserve(&q, 1, &ticket) == BC250_PHX_BRIDGE_OK && !ticket.HipJournalId);
    /* Check publish independently of the reset at reserve. */
    ticket.HipJournalId = id + 1u;
    CHECK(Bc250PhxBridgePublish(&q, &ticket, 0u, done, 1u, &n) == BC250_PHX_BRIDGE_OK);
    CHECK(n == 1u && done[0].SubmissionFenceId == 37u && !done[0].HipJournalId);

    /* One output slot for two ready jobs. The next slot must not change. */
    CHECK(Bc250PhxBridgeInit(&q, 7ull, BC250_PHX_NODE_COMPUTE, 1u) == BC250_PHX_BRIDGE_OK);
    for (i = 0; i < 2u; ++i) {
        CHECK(Bc250PhxBridgeReserve(&q, 0, &ticket) == BC250_PHX_BRIDGE_OK);
        ticket.HipJournalId = id + i;
        CHECK(Bc250PhxBridgePublish(&q, &ticket, 40u + i, done, 2u, &n) == BC250_PHX_BRIDGE_OK && !n);
    }
    done[1].HipJournalId = ~0ull;
    CHECK(Bc250PhxBridgeObserveIrq(&q, 7ull, BC250_PHX_NODE_COMPUTE, 1ull,
                                   ticket.Seq, done, 1u, &n) == BC250_PHX_BRIDGE_MORE_DATA);
    CHECK(n == 1u && done[0].HipJournalId == id && done[1].HipJournalId == ~0ull);
    CHECK(Bc250PhxBridgeDrain(&q, done, 1u, &n) == BC250_PHX_BRIDGE_OK);
    CHECK(n == 1u && done[0].HipJournalId == id + 1u && done[1].HipJournalId == ~0ull);

    /* A paging or GFX job cannot carry a compute journal ID. */
    for (i = 0; i <= 1u; ++i) {
        CHECK(Bc250PhxBridgeInit(&q, 7ull, i, 1u) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&q, 0, &ticket) == BC250_PHX_BRIDGE_OK);
        ticket.HipJournalId = id;
        CHECK(Bc250PhxBridgePublish(&q, &ticket, 11u, done, 2u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeObserveIrq(&q, 7ull, i, 1ull, ticket.Seq, done, 2u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && !done[0].HipJournalId);
    }
}

int main(void)
{
    check_hip_identity();
    /* 1. Differing IDs (predecessor 1, successor 2, OS SubmissionFenceId 41): single job, no deferred work. */
    {
        BC250_PHX_QUEUE_BRIDGE q;
        BC250_PHX_SUBMIT_TICKET t;
        BC250_PHX_COMPLETION_EVENT ev[4];
        unsigned int n = 99u;

        CHECK(Bc250PhxBridgeInit(&q, 0xA001ull, BC250_PHX_NODE_GFX, 1u) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t) == BC250_PHX_BRIDGE_OK);
        CHECK(t.Seq == 2u && t.ResetEpoch == 1ull && t.NodeId == BC250_PHX_NODE_GFX && t.Active == 1);
        CHECK(Bc250PhxBridgePublish(&q, &t, 41u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 0u && t.Active == 0 && q.Pending.Count == 1u && q.ReservedCount == 0u);
        /* Hardware completes private Seq 2 (NOT OS ID 41); OS receives exact SubmissionFenceId 41 once. */
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xA001ull, BC250_PHX_NODE_GFX, 1ull, 2u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && ev[0].SubmissionFenceId == 41u && ev[0].HardwareSeq == 2u &&
              ev[0].AdapterId == 0xA001ull && ev[0].NodeId == BC250_PHX_NODE_GFX && ev[0].ResetEpoch == 1ull);
        CHECK(q.Pending.Count == 0u && q.CompletedCount == 1ull);
        /* Duplicate IRQ for Seq 2 emits 0 completions. */
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xA001ull, BC250_PHX_NODE_GFX, 1ull, 2u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 0u && q.CompletedCount == 1ull);
    }

    /* 2. Wrap UINT32_MAX -> 1 (0 skipped) across all 3 queue nodes. */
    {
        unsigned int node;
        for (node = BC250_PHX_NODE_GFX; node <= BC250_PHX_NODE_COMPUTE; ++node) {
            BC250_PHX_QUEUE_BRIDGE q;
            BC250_PHX_SUBMIT_TICKET t1, t2, t3;
            BC250_PHX_COMPLETION_EVENT ev[4];
            unsigned int n = 0u;

            CHECK(Bc250PhxBridgeNextSeq(0xFFFFFFFEu) == 0xFFFFFFFFu);
            CHECK(Bc250PhxBridgeNextSeq(0xFFFFFFFFu) == 1u);
            CHECK(Bc250PhxBridgeNextSeq(0u) == 1u);

            CHECK(Bc250PhxBridgeInit(&q, 0xB002ull, node, 0xFFFFFFFEu) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgeReserve(&q, 0, &t1) == BC250_PHX_BRIDGE_OK && t1.Seq == 0xFFFFFFFFu);
            CHECK(Bc250PhxBridgeReserve(&q, 0, &t2) == BC250_PHX_BRIDGE_OK && t2.Seq == 1u);
            CHECK(Bc250PhxBridgeReserve(&q, 0, &t3) == BC250_PHX_BRIDGE_OK && t3.Seq == 2u);
            /* Out-of-order Publish (t2 before t1) must be rejected after t1 is published: test t2 first vs t1 later. */
            CHECK(Bc250PhxBridgePublish(&q, &t1, 100u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
            CHECK(Bc250PhxBridgePublish(&q, &t3, 102u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
            /* Publishing older t2 (Seq 1) behind t3 (Seq 2) violates FIFO and is rejected cleanly! */
            CHECK(Bc250PhxBridgePublish(&q, &t2, 101u, ev, 4u, &n) == BC250_PHX_BRIDGE_INVALID && t2.Active == 1);
            CHECK(Bc250PhxBridgeAbort(&q, &t2, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u && t2.Active == 0);

            /* Hardware retires 0xFFFFFFFF: only fence 100 completes; 102 stays pending. */
            CHECK(Bc250PhxBridgeObserveIrq(&q, 0xB002ull, node, 1ull, 0xFFFFFFFFu, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
            CHECK(n == 1u && ev[0].SubmissionFenceId == 100u && q.Pending.Count == 1u);
            /* Zero writeback is always rejected as invalid. */
            CHECK(Bc250PhxBridgeObserveIrq(&q, 0xB002ull, node, 1ull, 0u, ev, 4u, &n) == BC250_PHX_BRIDGE_INVALID);
            CHECK(n == 0u && q.Pending.Count == 1u);
            /* Hardware retires 2 across the wrap: 102 completes. */
            CHECK(Bc250PhxBridgeObserveIrq(&q, 0xB002ull, node, 1ull, 2u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
            CHECK(n == 1u && ev[0].SubmissionFenceId == 102u && q.Pending.Count == 0u);
        }
    }

    /* 2b. Long-lived epoch (> 2^31 submissions without reset): ObserveIrq slides WindowFloorSeq automatically! */
    {
        BC250_PHX_QUEUE_BRIDGE q;
        BC250_PHX_SUBMIT_TICKET t;
        BC250_PHX_COMPLETION_EVENT ev[4];
        unsigned int n = 0u;
        static const unsigned int checkpoints[] = {
            0x00000000u, 0x30000000u, 0x60000000u, 0x90000000u,
            0xC0000000u, 0xF0000000u, 0xFFFFFFFEu, 0x00000001u, 0x30000001u
        };
        unsigned int k;

        CHECK(Bc250PhxBridgeInit(&q, 0xB100ull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
        for (k = 0u; k < sizeof(checkpoints) / sizeof(checkpoints[0]); ++k) {
            /* Advance only NextSeq by <= 0x30000000 between idle completions; WindowFloorSeq MUST slide on its own! */
            if (k > 0u) q.NextSeq = checkpoints[k];
            CHECK(Bc250PhxBridgeReserve(&q, 0, &t) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgePublish(&q, &t, 500u + k, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
            CHECK(Bc250PhxBridgeObserveIrq(&q, 0xB100ull, BC250_PHX_NODE_GFX, 1ull, t.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
            CHECK(n == 1u && ev[0].SubmissionFenceId == 500u + k && q.Pending.Count == 0u && q.WindowFloorSeq == t.Seq);
        }
    }

    /* 3. Interrupt arrives BEFORE Publish returns: early evidence retained and drained on Publish. */
    {
        BC250_PHX_QUEUE_BRIDGE q;
        BC250_PHX_SUBMIT_TICKET t;
        BC250_PHX_COMPLETION_EVENT ev[4];
        unsigned int n = 0u;

        CHECK(Bc250PhxBridgeInit(&q, 0xC003ull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t) == BC250_PHX_BRIDGE_OK && t.Seq == 1u);
        /* IRQ fires right after doorbell, BEFORE Publish registers OS fence 77. */
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xC003ull, BC250_PHX_NODE_GFX, 1ull, 1u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 0u && q.EarlyObservedValid == 1 && q.EarlyObservedSeq == 1u);
        /* Publish registers fence 77 and immediately retires it using retained early evidence. */
        CHECK(Bc250PhxBridgePublish(&q, &t, 77u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && ev[0].SubmissionFenceId == 77u && ev[0].HardwareSeq == 1u && q.Pending.Count == 0u);
    }

    /* 4. Self-test isolation: self-test never completes an OS job (before, between, or after OS jobs). */
    {
        BC250_PHX_QUEUE_BRIDGE q;
        BC250_PHX_SUBMIT_TICKET ts1, to1, ts2;
        BC250_PHX_COMPLETION_EVENT ev[4];
        unsigned int n = 0u;

        CHECK(Bc250PhxBridgeInit(&q, 0xD004ull, BC250_PHX_NODE_COMPUTE, 0u) == BC250_PHX_BRIDGE_OK);
        /* Self-test 1 at Seq=1 completes on hardware -> 0 OS completions. */
        CHECK(Bc250PhxBridgeReserve(&q, 1, &ts1) == BC250_PHX_BRIDGE_OK && ts1.Seq == 1u);
        CHECK(Bc250PhxBridgePublish(&q, &ts1, 0u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xD004ull, BC250_PHX_NODE_COMPUTE, 1ull, 1u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 0u && q.SelfTestCount == 1ull && q.CompletedCount == 0ull);
        /* OS Job at Seq=2 (Fence=900) is NOT completed by earlier self-test Seq=1 writeback. */
        CHECK(Bc250PhxBridgeReserve(&q, 0, &to1) == BC250_PHX_BRIDGE_OK && to1.Seq == 2u);
        CHECK(Bc250PhxBridgePublish(&q, &to1, 900u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 0u && q.Pending.Count == 1u);
        /* Self-test 2 at Seq=3 behind OS Job: publishing self-test does not complete OS Job. */
        CHECK(Bc250PhxBridgeReserve(&q, 1, &ts2) == BC250_PHX_BRIDGE_OK && ts2.Seq == 3u);
        CHECK(Bc250PhxBridgePublish(&q, &ts2, 999u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 0u && q.Pending.Count == 1u && q.SelfTestCount == 2ull);
        /* Only when hardware retires Seq=2 does OS fence 900 complete; Seq=3 retires cleanly with 0 extra OS events. */
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xD004ull, BC250_PHX_NODE_COMPUTE, 1ull, 2u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && ev[0].SubmissionFenceId == 900u && q.Pending.Count == 0u);
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xD004ull, BC250_PHX_NODE_COMPUTE, 1ull, 3u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 0u && q.CompletedCount == 1ull);
    }

    /* 5. Multi-adapter and multi-queue scoping: foreign ticket stays intact (ZERO ReservedCount leak). */
    {
        BC250_PHX_QUEUE_BRIDGE qA, qB;
        BC250_PHX_SUBMIT_TICKET tA, tB;
        BC250_PHX_COMPLETION_EVENT ev[4];
        unsigned int n = 0u;

        CHECK(Bc250PhxBridgeInit(&qA, 0x1111ull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeInit(&qB, 0x2222ull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&qA, 0, &tA) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&qB, 0, &tB) == BC250_PHX_BRIDGE_OK);
        /* Ticket from Adapter A cannot publish or abort on Adapter B, and remains Active for A. */
        CHECK(Bc250PhxBridgePublish(&qB, &tA, 50u, ev, 4u, &n) == BC250_PHX_BRIDGE_STALE && tA.Active == 1);
        CHECK(Bc250PhxBridgeAbort(&qB, &tA, ev, 4u, &n) == BC250_PHX_BRIDGE_STALE && tA.Active == 1);
        CHECK(qA.ReservedCount == 1u && qB.ReservedCount == 1u);
        /* Publish both on their owning bridges: ReservedCount drops cleanly to 0 on both. */
        CHECK(Bc250PhxBridgePublish(&qA, &tA, 51u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u && qA.ReservedCount == 0u);
        CHECK(Bc250PhxBridgePublish(&qB, &tB, 61u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u && qB.ReservedCount == 0u);
        /* Wrong adapter or wrong node IRQ dropped without retiring. */
        CHECK(Bc250PhxBridgeObserveIrq(&qA, 0x2222ull, BC250_PHX_NODE_GFX, 1ull, tA.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_STALE);
        CHECK(Bc250PhxBridgeObserveIrq(&qA, 0x1111ull, BC250_PHX_NODE_COMPUTE, 1ull, tA.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_STALE);
        CHECK(qA.Pending.Count == 1u && qA.StaleIrqDropped == 2ull && qB.Pending.Count == 1u);
        CHECK(Bc250PhxBridgeObserveIrq(&qB, 0x2222ull, BC250_PHX_NODE_GFX, 1ull, tB.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && ev[0].SubmissionFenceId == 61u && qA.Pending.Count == 1u && qB.Pending.Count == 0u);
    }

    /* 6. Ordered deferred software-only fences:
     *    - empty immediate, tail fold, drain fold, abort flush
     *    - NEVER completes prematurely ahead of an in-flight reserved HW job!
     *    - duplicate / regressing SW fence rejected; public Bc250PhxBridgeDrain recovers MORE_DATA! */
    {
        BC250_PHX_QUEUE_BRIDGE q;
        BC250_PHX_SUBMIT_TICKET t1, t2, tAbort;
        BC250_PHX_COMPLETION_EVENT ev[4];
        unsigned int n = 0u;
        int immediate = 0;

        CHECK(Bc250PhxBridgeInit(&q, 0xE005ull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
        /* Empty queue -> immediate software completion. */
        CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 10u, &immediate) == BC250_PHX_BRIDGE_OK && immediate == 1);
        /* HW job 1 (Fence 11), then SW fence 12, then HW job 2 (Fence 13): 12 attaches to job 1, never to job 2. */
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t1) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgePublish(&q, &t1, 11u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
        CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 11u, &immediate) == BC250_PHX_BRIDGE_INVALID); /* active duplicate */
        CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 10u, &immediate) == BC250_PHX_BRIDGE_INVALID); /* below Pending tail */
        CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 12u, &immediate) == BC250_PHX_BRIDGE_OK && immediate == 0);
        CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 12u, &immediate) == BC250_PHX_BRIDGE_INVALID); /* non-monotonic */
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t2) == BC250_PHX_BRIDGE_OK);
        /* Duplicate check against DeferredFence 12 on Publish. */
        CHECK(Bc250PhxBridgePublish(&q, &t2, 12u, ev, 4u, &n) == BC250_PHX_BRIDGE_INVALID && t2.Active == 1);
        CHECK(Bc250PhxBridgePublish(&q, &t2, 13u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
        /* SW fence 14 arrives behind job 2 (will fold when queue drains). */
        CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 14u, &immediate) == BC250_PHX_BRIDGE_OK && immediate == 0);
        /* Job 1 completes -> reports 12 (not 11, not 13, not 14). */
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xE005ull, BC250_PHX_NODE_GFX, 1ull, t1.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && ev[0].SubmissionFenceId == 12u && q.Pending.Count == 1u && q.DeferredValid == 1);
        /* Job 2 completes -> queue drains, folds 14. */
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xE005ull, BC250_PHX_NODE_GFX, 1ull, t2.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && ev[0].SubmissionFenceId == 14u && q.Pending.Count == 0u && q.DeferredValid == 0);

        /* Reserved-job ordering check: Job A (Fence 20) pending, Job B (Seq next) RESERVED, SW fence 22 deferred AFTER B's reserve.
         * Job A finishes BEFORE Job B publishes -> MUST report ONLY 20 (NOT 22 ahead of B's Fence 21!). */
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t1) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgePublish(&q, &t1, 20u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t2) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 22u, &immediate) == BC250_PHX_BRIDGE_OK && immediate == 0);
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xE005ull, BC250_PHX_NODE_GFX, 1ull, t1.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && ev[0].SubmissionFenceId == 20u && q.DeferredValid == 1 && q.DeferredFence == 22u);
        /* Now Job B (Fence 21) publishes and finishes -> reports 22 in strict FIFO order! */
        CHECK(Bc250PhxBridgePublish(&q, &t2, 21u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xE005ull, BC250_PHX_NODE_GFX, 1ull, t2.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && ev[0].SubmissionFenceId == 22u && q.DeferredValid == 0);

        /* SW fence arriving during a reserved submit that aborts with MaxEvents=0 -> MORE_DATA recovered via public Drain! */
        CHECK(Bc250PhxBridgeReserve(&q, 0, &tAbort) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 25u, &immediate) == BC250_PHX_BRIDGE_OK && immediate == 0);
        CHECK(Bc250PhxBridgeAbort(&q, &tAbort, ev, 0u, &n) == BC250_PHX_BRIDGE_MORE_DATA && n == 0u && q.DeferredValid == 1);
        CHECK(Bc250PhxBridgeDrain(&q, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && ev[0].SubmissionFenceId == 25u && ev[0].HardwareSeq == 0u && q.DeferredValid == 0);

        /* Self-test or aborted reservation between Job 1 and DeferSoftwareFence MUST NOT pollute DeferredAnchorSeq
         * or overwrite Job 2's higher SubmissionFenceId! */
        {
            BC250_PHX_QUEUE_BRIDGE q2;
            BC250_PHX_SUBMIT_TICKET j1, tSelf, j2, j3, tAb;
            CHECK(Bc250PhxBridgeInit(&q2, 0xE006ull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
            /* Case A: sequential self-test between Job 1 (10) and SW fence 11, then Job 2 (12). */
            CHECK(Bc250PhxBridgeReserve(&q2, 0, &j1) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgePublish(&q2, &j1, 10u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
            CHECK(Bc250PhxBridgeReserve(&q2, 1, &tSelf) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgePublish(&q2, &tSelf, 0u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
            CHECK(Bc250PhxBridgeDeferSoftwareFence(&q2, 11u, &immediate) == BC250_PHX_BRIDGE_OK && immediate == 0);
            CHECK(Bc250PhxBridgeReserve(&q2, 0, &j2) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgePublish(&q2, &j2, 12u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
            /* Job 1 retires 11 (folded); Job 2 retires 12 (never overwritten with 11!). */
            CHECK(Bc250PhxBridgeObserveIrq(&q2, 0xE006ull, BC250_PHX_NODE_GFX, 1ull, j1.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
            CHECK(n == 1u && ev[0].SubmissionFenceId == 11u);
            CHECK(Bc250PhxBridgeObserveIrq(&q2, 0xE006ull, BC250_PHX_NODE_GFX, 1ull, j2.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
            CHECK(n == 1u && ev[0].SubmissionFenceId == 12u && q2.Pending.Count == 0u);

            /* Case B: two concurrent OS reservations (j2, tAb), SW fence 25 deferred, then tAb aborts while j2 stays reserved. */
            CHECK(Bc250PhxBridgeReserve(&q2, 0, &j2) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgeReserve(&q2, 0, &tAb) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgeDeferSoftwareFence(&q2, 25u, &immediate) == BC250_PHX_BRIDGE_OK && immediate == 0);
            CHECK(q2.DeferredAnchorSeq == tAb.Seq);
            CHECK(Bc250PhxBridgeAbort(&q2, &tAb, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
            CHECK(q2.DeferredAnchorSeq == j2.Seq);
            CHECK(Bc250PhxBridgePublish(&q2, &j2, 24u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
            CHECK(Bc250PhxBridgeReserve(&q2, 0, &j3) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgePublish(&q2, &j3, 26u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
            CHECK(Bc250PhxBridgeObserveIrq(&q2, 0xE006ull, BC250_PHX_NODE_GFX, 1ull, j2.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
            CHECK(n == 1u && ev[0].SubmissionFenceId == 25u);
            CHECK(Bc250PhxBridgeObserveIrq(&q2, 0xE006ull, BC250_PHX_NODE_GFX, 1ull, j3.Seq, ev, 4u, &n) == BC250_PHX_BRIDGE_OK);
            CHECK(n == 1u && ev[0].SubmissionFenceId == 26u && q2.Pending.Count == 0u);
        }
    }

    /* 7. Engine reset + MORE_DATA lossless retry + deferred SW fence preservation + late IRQ + resubmission rules. */
    {
        BC250_PHX_QUEUE_BRIDGE qGfx, qPag;
        BC250_PHX_SUBMIT_TICKET t1, t2, t3, t4;
        BC250_PHX_COMPLETION_EVENT comp[4];
        BC250_PHX_RESUBMIT_ITEM resub[4];
        unsigned int nComp = 0u, nResub = 0u, n = 0u;
        int immediate = 0;

        /* GFX reset: Job 1 (Fence 200) & Job 2 (Fence 201) completed before reset; Job 3 (Fence 202) hung + SW fence 203! */
        CHECK(Bc250PhxBridgeInit(&qGfx, 0xF006ull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&qGfx, 0, &t1) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&qGfx, 0, &t2) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&qGfx, 0, &t3) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgePublish(&qGfx, &t1, 200u, comp, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgePublish(&qGfx, &t2, 201u, comp, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgePublish(&qGfx, &t3, 202u, comp, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeDeferSoftwareFence(&qGfx, 203u, &immediate) == BC250_PHX_BRIDGE_OK && immediate == 0);

        /* Step 1: MaxCompleted = 1 forces MORE_DATA; must report nComp=1 (200) and keep ResetInProgress=1. */
        CHECK(Bc250PhxBridgeResetEpoch(&qGfx, t2.Seq, comp, 1u, &nComp, resub, 1u, &nResub) == BC250_PHX_BRIDGE_MORE_DATA);
        CHECK(nComp == 1u && comp[0].SubmissionFenceId == 200u && nResub == 0u && qGfx.ResetInProgress == 1 && qGfx.ResetEpoch == 1ull);
        /* Step 2: retry ResetEpoch finishes draining 201 AND surfaces uncompleted 202 with folded SW fence 203! */
        CHECK(Bc250PhxBridgeResetEpoch(&qGfx, t2.Seq, comp, 4u, &nComp, resub, 4u, &nResub) == BC250_PHX_BRIDGE_OK);
        CHECK(nComp == 1u && comp[0].SubmissionFenceId == 201u && comp[0].ResetEpoch == 1ull);
        CHECK(nResub == 1u && resub[0].OldSubmissionFenceId == 202u && resub[0].OldReportFenceId == 203u &&
              resub[0].HasFoldedDeferred == 1 && resub[0].IsPaging == 0);
        CHECK(qGfx.ResetInProgress == 0 && qGfx.ResetEpoch == 2ull && qGfx.Pending.Count == 0u);
        /* BOTH 200 (from partial call 1) AND 201 (from call 2) MUST be in LastResetCompleted[]! */
        CHECK(Bc250PhxBridgeValidateResubmit(&qGfx, 200u, 205u) == BC250_PHX_BRIDGE_ALREADY_COMPLETED);
        CHECK(Bc250PhxBridgeValidateResubmit(&qGfx, 201u, 205u) == BC250_PHX_BRIDGE_ALREADY_COMPLETED);
        CHECK(Bc250PhxBridgeValidateResubmit(&qGfx, 202u, 200u) == BC250_PHX_BRIDGE_ALREADY_COMPLETED);

        /* Late IRQ from epoch 1 is dropped cleanly. */
        CHECK(Bc250PhxBridgeObserveIrq(&qGfx, 0xF006ull, BC250_PHX_NODE_GFX, 1ull, t3.Seq, comp, 4u, &n) == BC250_PHX_BRIDGE_STALE);
        CHECK(n == 0u && qGfx.StaleIrqDropped == 1ull);
        /* Stale pre-reset writeback value (t3.Seq) arriving even with epoch 2 before any new submit is dropped! */
        CHECK(Bc250PhxBridgeObserveIrq(&qGfx, 0xF006ull, BC250_PHX_NODE_GFX, 2ull, t3.Seq, comp, 4u, &n) == BC250_PHX_BRIDGE_STALE);
        CHECK(n == 0u && qGfx.StaleIrqDropped == 2ull);

        /* Render resubmission accepts a new OS SubmissionFenceId (205 for old 202). */
        CHECK(Bc250PhxBridgeValidateResubmit(&qGfx, 202u, 205u) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&qGfx, 0, &t4) == BC250_PHX_BRIDGE_OK && t4.ResetEpoch == 2ull && t4.Seq == 4u);
        CHECK(Bc250PhxBridgePublish(&qGfx, &t4, 200u, comp, 4u, &n) == BC250_PHX_BRIDGE_ALREADY_COMPLETED);
        CHECK(Bc250PhxBridgePublish(&qGfx, &t4, 205u, comp, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
        /* Stale writeback Seq=3 with epoch 2 STILL rejected because epoch 2 window starts at Seq=4! */
        CHECK(Bc250PhxBridgeObserveIrq(&qGfx, 0xF006ull, BC250_PHX_NODE_GFX, 2ull, t3.Seq, comp, 4u, &n) == BC250_PHX_BRIDGE_STALE);
        CHECK(n == 0u && qGfx.Pending.Count == 1u);
        /* Late IRQ carrying epoch 1 with in-window Seq=4 MUST be dropped by the epoch check alone. */
        CHECK(Bc250PhxBridgeObserveIrq(&qGfx, 0xF006ull, BC250_PHX_NODE_GFX, 1ull, t4.Seq, comp, 4u, &n) == BC250_PHX_BRIDGE_STALE);
        CHECK(n == 0u && qGfx.Pending.Count == 1u);
        /* Genuine epoch 2 Seq=4 completes 205 cleanly. */
        CHECK(Bc250PhxBridgeObserveIrq(&qGfx, 0xF006ull, BC250_PHX_NODE_GFX, 2ull, t4.Seq, comp, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(n == 1u && comp[0].SubmissionFenceId == 205u && comp[0].ResetEpoch == 2ull);

        /* Reset with Pending empty, ReservedCount=1, and waiting SW fence 210: flushes 210 into OutCompleted (never lost). */
        CHECK(Bc250PhxBridgeReserve(&qGfx, 0, &t1) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeDeferSoftwareFence(&qGfx, 210u, &immediate) == BC250_PHX_BRIDGE_OK && immediate == 0);
        CHECK(Bc250PhxBridgeResetEpoch(&qGfx, 0u, comp, 4u, &nComp, resub, 4u, &nResub) == BC250_PHX_BRIDGE_OK);
        CHECK(nComp == 1u && comp[0].SubmissionFenceId == 210u && comp[0].HardwareSeq == 0u && nResub == 0u);
        CHECK(Bc250PhxBridgeValidateResubmit(&qGfx, 210u, 211u) == BC250_PHX_BRIDGE_ALREADY_COMPLETED);

        /* Paging reset: uncompleted paging job MUST retain its exact original SubmissionFenceId. */
        CHECK(Bc250PhxBridgeInit(&qPag, 0xF006ull, BC250_PHX_NODE_PAGING, 0u) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&qPag, 0, &t1) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgePublish(&qPag, &t1, 300u, comp, 4u, &n) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeResetEpoch(&qPag, 0u, comp, 4u, &nComp, resub, 4u, &nResub) == BC250_PHX_BRIDGE_OK);
        CHECK(nComp == 0u && nResub == 1u && resub[0].OldSubmissionFenceId == 300u && resub[0].IsPaging == 1);
        CHECK(Bc250PhxBridgeValidateResubmit(&qPag, 300u, 301u) == BC250_PHX_BRIDGE_PAGING_FENCE_MISMATCH);
        CHECK(Bc250PhxBridgeValidateResubmit(&qPag, 300u, 300u) == BC250_PHX_BRIDGE_OK);
    }

    /* 8. Bounded capacity (32 slots), 64-entry LastResetCompleted (32 HW + 32 folded SW fences), and lossless MORE_DATA. */
    {
        BC250_PHX_QUEUE_BRIDGE q;
        BC250_PHX_SUBMIT_TICKET t;
        BC250_PHX_COMPLETION_EVENT ev[2];
        BC250_PHX_COMPLETION_EVENT compAll[BC250_GFX_PENDING_MAX];
        BC250_PHX_RESUBMIT_ITEM resubAll[BC250_GFX_PENDING_MAX];
        unsigned int i, n = 0u, total = 0u, nComp = 0u, nResub = 0u;
        int immediate = 0;

        CHECK(Bc250PhxBridgeInit(&q, 0x9999ull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
        for (i = 0u; i < BC250_GFX_PENDING_MAX; ++i) {
            CHECK(Bc250PhxBridgeReserve(&q, 0, &t) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgePublish(&q, &t, 1000u + i, ev, 2u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
        }
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t) == BC250_PHX_BRIDGE_FULL);
        /* Hardware retires all 32; caller supplies 2-slot buffer -> lossless MORE_DATA via ObserveIrq + public Drain. */
        {
            BC250_PHX_BRIDGE_STATUS st = Bc250PhxBridgeObserveIrq(
                &q, 0x9999ull, BC250_PHX_NODE_GFX, 1ull, BC250_GFX_PENDING_MAX, ev, 2u, &n);
            CHECK(st == BC250_PHX_BRIDGE_MORE_DATA && n == 2u);
            for (i = 0u; i < n; ++i) CHECK(ev[i].SubmissionFenceId == 1000u + i);
            total += n;
            while (st == BC250_PHX_BRIDGE_MORE_DATA) {
                st = Bc250PhxBridgeDrain(&q, ev, 2u, &n);
                CHECK(st == BC250_PHX_BRIDGE_MORE_DATA || st == BC250_PHX_BRIDGE_OK);
                for (i = 0u; i < n; ++i) CHECK(ev[i].SubmissionFenceId == 1000u + total + i);
                total += n;
            }
        }
        CHECK(total == BC250_GFX_PENDING_MAX && q.Pending.Count == 0u);

        /* Verify all 64 (32 HW + 32 folded SW) completed fence IDs fit in LastResetCompleted without truncation! */
        CHECK(Bc250PhxBridgeInit(&q, 0x999Aull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
        for (i = 0u; i < BC250_GFX_PENDING_MAX; ++i) {
            CHECK(Bc250PhxBridgeReserve(&q, 0, &t) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgePublish(&q, &t, 2000u + (2u * i), ev, 2u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
            CHECK(Bc250PhxBridgeDeferSoftwareFence(&q, 2001u + (2u * i), &immediate) == BC250_PHX_BRIDGE_OK && immediate == 0);
        }
        CHECK(Bc250PhxBridgeResetEpoch(&q, BC250_GFX_PENDING_MAX, compAll, BC250_GFX_PENDING_MAX, &nComp,
                                       resubAll, BC250_GFX_PENDING_MAX, &nResub) == BC250_PHX_BRIDGE_OK);
        CHECK(nComp == BC250_GFX_PENDING_MAX && nResub == 0u && q.LastResetCompletedCount == 2u * BC250_GFX_PENDING_MAX);
        for (i = 0u; i < 2u * BC250_GFX_PENDING_MAX; ++i)
            CHECK(Bc250PhxBridgeWasCompletedInLastReset(&q, 2000u + i) == 1);
    }

    /* 9. Pre-commit Abort zero-drift sequence rollback and quiesced-epoch SyncIdleSeq. */
    {
        BC250_PHX_QUEUE_BRIDGE q;
        BC250_PHX_SUBMIT_TICKET t1, t2;
        BC250_PHX_COMPLETION_EVENT ev[4];
        BC250_PHX_RESUBMIT_ITEM resub[4];
        unsigned int n = 0u, nComp = 0u, nResub = 0u;

        /* First submit of epoch aborted (seed=0 -> seq 1 -> rolled back -> next Reserve mints 1). */
        CHECK(Bc250PhxBridgeInit(&q, 0xA101ull, BC250_PHX_NODE_GFX, 0u) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t1) == BC250_PHX_BRIDGE_OK && t1.Seq == 1u);
        CHECK(Bc250PhxBridgeSyncIdleSeq(&q, 77u) == BC250_PHX_BRIDGE_STALE);
        CHECK(Bc250PhxBridgeAbort(&q, &t1, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
        CHECK(q.IssuedInEpoch == 0 && q.LastIssuedSeq == 0u && q.WindowFloorSeq == 0u);
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t1) == BC250_PHX_BRIDGE_OK && t1.Seq == 1u);
        CHECK(Bc250PhxBridgePublish(&q, &t1, 50u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);

        /* Wrap-around abort (0xFFFFFFFF -> 1 -> rolled back to 0xFFFFFFFF -> next Reserve mints 1). */
        CHECK(Bc250PhxBridgeInit(&q, 0xA102ull, BC250_PHX_NODE_COMPUTE, 0xFFFFFFFEu) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t1) == BC250_PHX_BRIDGE_OK && t1.Seq == 0xFFFFFFFFu);
        CHECK(Bc250PhxBridgePublish(&q, &t1, 60u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t2) == BC250_PHX_BRIDGE_OK && t2.Seq == 1u);
        CHECK(Bc250PhxBridgeAbort(&q, &t2, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
        CHECK(q.NextSeq == 0xFFFFFFFFu && q.LastIssuedSeq == 0xFFFFFFFFu);
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t2) == BC250_PHX_BRIDGE_OK && t2.Seq == 1u);
        CHECK(Bc250PhxBridgePublish(&q, &t2, 61u, ev, 4u, &n) == BC250_PHX_BRIDGE_OK && n == 0u);
        CHECK(Bc250PhxBridgeObserveIrq(&q, 0xA102ull, BC250_PHX_NODE_COMPUTE, 1ull, 1u, ev, 4u, &n) ==
              BC250_PHX_BRIDGE_OK && n == 2u && ev[0].SubmissionFenceId == 60u && ev[1].SubmissionFenceId == 61u);

        /* Post-reset quiesced SyncIdleSeq succeeds and seeds next Reserve; NULL rejected. */
        CHECK(Bc250PhxBridgeSyncIdleSeq(NULL, 10u) == BC250_PHX_BRIDGE_INVALID);
        CHECK(Bc250PhxBridgeSyncIdleSeq(&q, 10u) == BC250_PHX_BRIDGE_STALE);
        CHECK(Bc250PhxBridgeResetEpoch(&q, 0u, ev, 4u, &nComp, resub, 4u, &nResub) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeSyncIdleSeq(&q, 0x00001000u) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeReserve(&q, 0, &t1) == BC250_PHX_BRIDGE_OK && t1.Seq == 0x00001001u);
    }

    printf("phoenix_submit_bridge: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
