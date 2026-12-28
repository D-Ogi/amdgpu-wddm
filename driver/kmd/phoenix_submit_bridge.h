/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Per-(adapter, queue, reset_epoch) Phoenix hardware Seq -> WDDM SubmissionFenceId bridge.
 * Pure C, WDK-free, allocation-free, zero global statics: compiles identically in KMD and host tests.
 *
 * Contract:
 * - Hardware rings carry a private nonzero 32-bit sequence (UINT32_MAX wraps to 1, 0 is reserved).
 * - OS jobs carry an independent WDDM SubmissionFenceId scoped to (AdapterId, NodeId, ResetEpoch).
 * - Sliding epoch window [WindowFloorSeq..LastIssuedSeq] advances with retired progress so long-lived
 *   epochs stay valid across arbitrary 32-bit sequence wraps (> 2^31 submissions without reset).
 * - Early hardware writeback observed before Publish is retained and drained on Publish.
 * - Internal self-test submissions advance the private hardware sequence and never complete an OS job.
 * - Late IRQ vectors from a prior ResetEpoch, wrong adapter/node, or outside the active epoch window
 *   are dropped without retiring any job.
 * - Deferred software-only fences preserve strict FIFO order relative to both published and reserved HW jobs.
 * - ResetEpoch drains already-completed jobs first (preserving LastResetCompleted across MORE_DATA retries
 *   so completed jobs are never replayed), surfaces deferred/folded SW fences cleanly, bumps ResetEpoch,
 *   and enforces retained paging SubmissionFenceId vs new render/compute SubmissionFenceId on resubmission.
 */
#ifndef BC250_PHOENIX_SUBMIT_BRIDGE_H
#define BC250_PHOENIX_SUBMIT_BRIDGE_H

#include "gfx_completion_queue.h"

#define BC250_PHX_NODE_GFX     0u
#define BC250_PHX_NODE_PAGING  1u
#define BC250_PHX_NODE_COMPUTE 2u
#define BC250_PHX_NODE_VCN     3u

/* Each of the 32 pending jobs can record both its original Fence and a folded ReportFence on reset. */
#define BC250_PHX_RESET_HISTORY_MAX (2u * BC250_GFX_PENDING_MAX)

typedef enum _BC250_PHX_BRIDGE_STATUS {
    BC250_PHX_BRIDGE_OK = 0,
    BC250_PHX_BRIDGE_INVALID = 1,
    BC250_PHX_BRIDGE_FULL = 2,
    BC250_PHX_BRIDGE_STALE = 3,
    BC250_PHX_BRIDGE_ALREADY_COMPLETED = 4,
    BC250_PHX_BRIDGE_PAGING_FENCE_MISMATCH = 5,
    BC250_PHX_BRIDGE_MORE_DATA = 6
} BC250_PHX_BRIDGE_STATUS;

typedef struct _BC250_PHX_SUBMIT_TICKET {
    unsigned long long AdapterId;
    unsigned long long ResetEpoch;
    unsigned int NodeId;
    unsigned int Seq;
    int IsSelfTest;
    int Active;
    unsigned long long HipJournalId; /* Zero for work outside the HIP compute queue. */
} BC250_PHX_SUBMIT_TICKET;

typedef struct _BC250_PHX_COMPLETION_EVENT {
    unsigned long long AdapterId;
    unsigned long long ResetEpoch;
    unsigned int NodeId;
    unsigned int SubmissionFenceId;
    unsigned int HardwareSeq; /* 0 for pure software/deferred completion without hardware seq */
    unsigned long long HipJournalId; /* Zero for work outside the HIP compute queue. */
} BC250_PHX_COMPLETION_EVENT;

typedef struct _BC250_PHX_RESUBMIT_ITEM {
    unsigned int OldSubmissionFenceId;
    unsigned int OldReportFenceId; /* Equals OldSubmissionFenceId unless a deferred SW fence was folded */
    unsigned int NodeId;
    int IsPaging;
    int HasFoldedDeferred;
    unsigned long long HipJournalId; /* Zero for work outside the HIP compute queue. */
} BC250_PHX_RESUBMIT_ITEM;

typedef struct _BC250_PHX_QUEUE_BRIDGE {
    unsigned long long AdapterId;
    unsigned long long ResetEpoch;
    unsigned int NodeId;
    unsigned int NextSeq;
    unsigned int WindowFloorSeq; /* Sliding lower bound of valid HW writeback in current epoch */
    unsigned int LastIssuedSeq;
    int IssuedInEpoch;
    unsigned int ReservedCount;
    unsigned int ReservedOsSeqs[BC250_GFX_PENDING_MAX];
    unsigned int ReservedOsCount;

    int EarlyObservedValid;
    unsigned int EarlyObservedSeq;

    int DeferredValid;
    unsigned int DeferredFence;
    unsigned int DeferredAnchorSeq; /* Hardware Seq that must retire before DeferredFence can complete */

    int ResetInProgress;
    unsigned int LastResetCompleted[BC250_PHX_RESET_HISTORY_MAX];
    unsigned int LastResetCompletedCount;

    unsigned long long CompletedCount;
    unsigned long long SelfTestCount;
    unsigned long long StaleIrqDropped;

    BC250_GFX_COMPLETION_QUEUE Pending;
} BC250_PHX_QUEUE_BRIDGE;

/* Advance private nonzero hardware sequence: 0 -> 1, 0xFFFFFFFF -> 1 (never returns 0). */
static inline unsigned int Bc250PhxBridgeNextSeq(unsigned int CurrentSeq)
{
    unsigned int next = CurrentSeq + 1u;
    return next == 0u ? 1u : next;
}

static inline unsigned int Bc250PhxBridgePrevSeq(unsigned int Seq)
{
    return (Seq <= 1u) ? 0xFFFFFFFFu : (Seq - 1u);
}

/* Modular 32-bit wrap-safe ordering: nonzero if Observed has reached or passed Target.
 * Both inputs must be nonzero and within the active bounded in-flight window (<< 2^31). */
static inline int Bc250PhxBridgeSeqReached(unsigned int Observed, unsigned int Target)
{
    if (Observed == 0u || Target == 0u) return 0;
    return ((int)(Observed - Target)) >= 0;
}

/* Nonzero if Seq lies within the closed modular interval [FloorSeq..LastSeq] of the current epoch. */
static inline int Bc250PhxBridgeSeqInEpochWindow(unsigned int Seq, unsigned int FloorSeq, unsigned int LastSeq)
{
    if (Seq == 0u || FloorSeq == 0u || LastSeq == 0u) return 0;
    return Bc250PhxBridgeSeqReached(Seq, FloorSeq) && Bc250PhxBridgeSeqReached(LastSeq, Seq);
}

static inline BC250_PHX_BRIDGE_STATUS Bc250PhxBridgeInit(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    unsigned long long AdapterId,
    unsigned int NodeId,
    unsigned int InitialSeqSeed)
{
    unsigned int i;
    if (!Bridge || AdapterId == 0ull || NodeId > BC250_PHX_NODE_VCN)
        return BC250_PHX_BRIDGE_INVALID;
    Bridge->AdapterId = AdapterId;
    Bridge->ResetEpoch = 1ull;
    Bridge->NodeId = NodeId;
    Bridge->NextSeq = InitialSeqSeed;
    Bridge->WindowFloorSeq = 0u;
    Bridge->LastIssuedSeq = 0u;
    Bridge->IssuedInEpoch = 0;
    Bridge->ReservedCount = 0u;
    Bridge->ReservedOsCount = 0u;
    for (i = 0u; i < BC250_GFX_PENDING_MAX; ++i) Bridge->ReservedOsSeqs[i] = 0u;
    Bridge->EarlyObservedValid = 0;
    Bridge->EarlyObservedSeq = 0u;
    Bridge->DeferredValid = 0;
    Bridge->DeferredFence = 0u;
    Bridge->DeferredAnchorSeq = 0u;
    Bridge->ResetInProgress = 0;
    Bridge->LastResetCompletedCount = 0u;
    for (i = 0u; i < BC250_PHX_RESET_HISTORY_MAX; ++i) Bridge->LastResetCompleted[i] = 0u;
    Bridge->CompletedCount = 0ull;
    Bridge->SelfTestCount = 0ull;
    Bridge->StaleIrqDropped = 0ull;
    Bridge->Pending.Head = 0u;
    Bridge->Pending.Count = 0u;
    return BC250_PHX_BRIDGE_OK;
}

static inline int Bc250PhxBridgeWasCompletedInLastReset(
    const BC250_PHX_QUEUE_BRIDGE* Bridge,
    unsigned int FenceId)
{
    unsigned int i;
    if (!Bridge || FenceId == 0u) return 0;
    for (i = 0u; i < Bridge->LastResetCompletedCount && i < BC250_PHX_RESET_HISTORY_MAX; ++i) {
        if (Bridge->LastResetCompleted[i] == FenceId) return 1;
    }
    return 0;
}

static inline int Bc250PhxBridgeHasActiveFence(
    const BC250_PHX_QUEUE_BRIDGE* Bridge,
    unsigned int FenceId)
{
    unsigned int i;
    if (!Bridge || FenceId == 0u) return 0;
    for (i = 0u; i < Bridge->Pending.Count; ++i) {
        const BC250_GFX_COMPLETION* existing =
            &Bridge->Pending.Items[(Bridge->Pending.Head + i) % BC250_GFX_PENDING_MAX];
        if (existing->Fence == FenceId || existing->ReportFence == FenceId) return 1;
    }
    return 0;
}

static inline void Bc250PhxBridgeRemoveReservedOsSeq(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    unsigned int Seq)
{
    unsigned int i, j;
    if (!Bridge || Seq == 0u) return;
    for (i = 0u; i < Bridge->ReservedOsCount && i < BC250_GFX_PENDING_MAX; ++i) {
        if (Bridge->ReservedOsSeqs[i] == Seq) {
            for (j = i + 1u; j < Bridge->ReservedOsCount && j < BC250_GFX_PENDING_MAX; ++j)
                Bridge->ReservedOsSeqs[j - 1u] = Bridge->ReservedOsSeqs[j];
            --Bridge->ReservedOsCount;
            Bridge->ReservedOsSeqs[Bridge->ReservedOsCount] = 0u;
            return;
        }
    }
}

static inline unsigned int Bc250PhxBridgeComputeDeferredAnchor(const BC250_PHX_QUEUE_BRIDGE* Bridge)
{
    unsigned int best = 0u;
    unsigned int i;
    if (!Bridge) return 0u;
    for (i = 0u; i < Bridge->ReservedOsCount && i < BC250_GFX_PENDING_MAX; ++i) {
        unsigned int s = Bridge->ReservedOsSeqs[i];
        if (s != 0u && (best == 0u || Bc250PhxBridgeSeqReached(s, best)))
            best = s;
    }
    if (best != 0u) return best;
    if (Bridge->Pending.Count > 0u) {
        const BC250_GFX_COMPLETION* tail =
            &Bridge->Pending.Items[(Bridge->Pending.Head + Bridge->Pending.Count - 1u) % BC250_GFX_PENDING_MAX];
        return tail->Seq;
    }
    return 0u;
}

static inline void Bc250PhxBridgeRecordResetCompleted(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    unsigned int FenceId)
{
    if (!Bridge || FenceId == 0u) return;
    if (Bc250PhxBridgeWasCompletedInLastReset(Bridge, FenceId)) return;
    if (Bridge->LastResetCompletedCount < BC250_PHX_RESET_HISTORY_MAX)
        Bridge->LastResetCompleted[Bridge->LastResetCompletedCount++] = FenceId;
}

/* Public drain helper: emits ready OS completions against observed hardware writeback and flushes
 * any waiting deferred software fence once its anchor has retired (or no HW work remains).
 * Safe to call repeatedly after receiving BC250_PHX_BRIDGE_MORE_DATA. */
static inline BC250_PHX_BRIDGE_STATUS Bc250PhxBridgeDrain(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    BC250_PHX_COMPLETION_EVENT* OutEvents,
    unsigned int MaxEvents,
    unsigned int* OutCount)
{
    unsigned int emitted = 0u;
    BC250_GFX_COMPLETION* job;

    if (!Bridge || !OutCount) return BC250_PHX_BRIDGE_INVALID;
    if (MaxEvents > 0u && !OutEvents) return BC250_PHX_BRIDGE_INVALID;
    *OutCount = 0u;
    if (Bridge->ResetInProgress) return BC250_PHX_BRIDGE_STALE;

    if (Bridge->EarlyObservedValid) {
        while ((job = Bc250GfxQueueHead(&Bridge->Pending)) != 0 &&
               job->Epoch == Bridge->ResetEpoch &&
               Bc250PhxBridgeSeqReached(Bridge->EarlyObservedSeq, job->Seq))
        {
            unsigned int reportFence;
            unsigned int hwSeq;
            unsigned long long hipId;
            if (emitted >= MaxEvents) {
                *OutCount = emitted;
                return BC250_PHX_BRIDGE_MORE_DATA;
            }
            reportFence = job->ReportFence;
            hwSeq = job->Seq;
            hipId = job->HipJournalId;
            Bc250GfxQueuePop(&Bridge->Pending);
            /* Only fold DeferredFence onto the final pending HW completion if the deferred fence's
             * anchor has already been satisfied (never ahead of an in-flight reserved HW job). */
            if (Bridge->Pending.Count == 0u && Bridge->DeferredValid &&
                (Bridge->DeferredAnchorSeq == 0u ||
                 Bc250PhxBridgeSeqReached(hwSeq, Bridge->DeferredAnchorSeq)))
            {
                if (((int)(Bridge->DeferredFence - reportFence)) > 0)
                    reportFence = Bridge->DeferredFence;
                Bridge->DeferredValid = 0;
                Bridge->DeferredFence = 0u;
                Bridge->DeferredAnchorSeq = 0u;
            }
            OutEvents[emitted].AdapterId = Bridge->AdapterId;
            OutEvents[emitted].ResetEpoch = Bridge->ResetEpoch;
            OutEvents[emitted].NodeId = Bridge->NodeId;
            OutEvents[emitted].SubmissionFenceId = reportFence;
            OutEvents[emitted].HardwareSeq = hwSeq;
            OutEvents[emitted].HipJournalId = hipId;
            ++emitted;
            ++Bridge->CompletedCount;
        }
    }

    /* If no OS hardware work remains in Pending or ReservedOsCount, flush any waiting SW fence. */
    if (Bridge->Pending.Count == 0u && Bridge->ReservedOsCount == 0u && Bridge->DeferredValid) {
        if (emitted >= MaxEvents) {
            *OutCount = emitted;
            return BC250_PHX_BRIDGE_MORE_DATA;
        }
        OutEvents[emitted].AdapterId = Bridge->AdapterId;
        OutEvents[emitted].ResetEpoch = Bridge->ResetEpoch;
        OutEvents[emitted].NodeId = Bridge->NodeId;
        OutEvents[emitted].SubmissionFenceId = Bridge->DeferredFence;
        OutEvents[emitted].HardwareSeq = 0u;
        OutEvents[emitted].HipJournalId = 0ull;
        Bridge->DeferredValid = 0;
        Bridge->DeferredFence = 0u;
        Bridge->DeferredAnchorSeq = 0u;
        ++emitted;
        ++Bridge->CompletedCount;
    }

    *OutCount = emitted;
    return BC250_PHX_BRIDGE_OK;
}

/* Phase 1 (before writing the hardware ring): reserve capacity and allocate the next nonzero Seq. */
static inline BC250_PHX_BRIDGE_STATUS Bc250PhxBridgeReserve(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    int IsSelfTest,
    BC250_PHX_SUBMIT_TICKET* OutTicket)
{
    unsigned int seq;
    if (!Bridge || !OutTicket) return BC250_PHX_BRIDGE_INVALID;
    if (Bridge->ResetInProgress) return BC250_PHX_BRIDGE_STALE;
    if (Bridge->Pending.Count + Bridge->ReservedCount >= BC250_GFX_PENDING_MAX)
        return BC250_PHX_BRIDGE_FULL;

    seq = Bc250PhxBridgeNextSeq(Bridge->NextSeq);
    Bridge->NextSeq = seq;
    if (!Bridge->IssuedInEpoch) {
        Bridge->WindowFloorSeq = seq;
        Bridge->IssuedInEpoch = 1;
    } else if (Bridge->Pending.Count == 0u && Bridge->ReservedCount == 0u && Bridge->EarlyObservedValid) {
        /* Slide the lower window bound forward on an idle queue so epochs stay valid past 2^31 submits. */
        Bridge->WindowFloorSeq = Bridge->EarlyObservedSeq;
    }
    Bridge->LastIssuedSeq = seq;
    ++Bridge->ReservedCount;
    if (!IsSelfTest && Bridge->ReservedOsCount < BC250_GFX_PENDING_MAX)
        Bridge->ReservedOsSeqs[Bridge->ReservedOsCount++] = seq;

    OutTicket->AdapterId = Bridge->AdapterId;
    OutTicket->ResetEpoch = Bridge->ResetEpoch;
    OutTicket->NodeId = Bridge->NodeId;
    OutTicket->Seq = seq;
    OutTicket->IsSelfTest = IsSelfTest ? 1 : 0;
    OutTicket->HipJournalId = 0ull;
    OutTicket->Active = 1;
    return BC250_PHX_BRIDGE_OK;
}

/* Abort a reserved ticket if ring submission failed before ringing the doorbell.
 * Preserves foreign tickets untouched on adapter/node mismatch (no ReservedCount leak). */
static inline BC250_PHX_BRIDGE_STATUS Bc250PhxBridgeAbort(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    BC250_PHX_SUBMIT_TICKET* Ticket,
    BC250_PHX_COMPLETION_EVENT* OutEvents,
    unsigned int MaxEvents,
    unsigned int* OutCount)
{
    if (!Bridge || !Ticket || !Ticket->Active || !OutCount)
        return BC250_PHX_BRIDGE_INVALID;
    if (MaxEvents > 0u && !OutEvents) return BC250_PHX_BRIDGE_INVALID;
    *OutCount = 0u;
    if (Bridge->ResetInProgress) return BC250_PHX_BRIDGE_STALE;

    /* Foreign adapter/node: do NOT deactivate Ticket so its owner can still Publish/Abort without leak. */
    if (Ticket->AdapterId != Bridge->AdapterId || Ticket->NodeId != Bridge->NodeId)
        return BC250_PHX_BRIDGE_STALE;
    if (Ticket->ResetEpoch != Bridge->ResetEpoch) {
        Ticket->Active = 0;
        return BC250_PHX_BRIDGE_STALE;
    }

    if (Bridge->ReservedCount > 0u) --Bridge->ReservedCount;
    if (!Ticket->IsSelfTest) Bc250PhxBridgeRemoveReservedOsSeq(Bridge, Ticket->Seq);
    Ticket->Active = 0;

    /* If aborting the most recently reserved sequence before any hardware writeback observed it
     * (e.g. pre-commit ring-full refusal where the backend ring sync_seq did not advance), roll
     * NextSeq/LastIssuedSeq back by one step so subsequent submits stay in lockstep with hardware. */
    if (Bridge->IssuedInEpoch &&
        Ticket->Seq == Bridge->LastIssuedSeq &&
        (!Bridge->EarlyObservedValid ||
         !Bc250PhxBridgeSeqReached(Bridge->EarlyObservedSeq, Ticket->Seq)))
    {
        unsigned int prevSeq = Bc250PhxBridgePrevSeq(Ticket->Seq);
        Bridge->NextSeq = prevSeq;
        if (Bridge->Pending.Count == 0u &&
            Bridge->ReservedCount == 0u &&
            !Bridge->EarlyObservedValid &&
            Bridge->WindowFloorSeq == Ticket->Seq)
        {
            Bridge->IssuedInEpoch = 0;
            Bridge->WindowFloorSeq = 0u;
            Bridge->LastIssuedSeq = 0u;
        } else {
            Bridge->LastIssuedSeq = prevSeq;
        }
    }

    /* If a deferred SW fence was anchored on this aborted OS reservation, re-anchor to the highest
     * remaining active OS reservation or Pending tail (or 0 if none) so it will neither deadlock
     * nor stay pinned to an aborted sequence. */
    if (!Ticket->IsSelfTest && Bridge->DeferredValid && Bridge->DeferredAnchorSeq == Ticket->Seq)
        Bridge->DeferredAnchorSeq = Bc250PhxBridgeComputeDeferredAnchor(Bridge);

    return Bc250PhxBridgeDrain(Bridge, OutEvents, MaxEvents, OutCount);
}

/* Phase 2 (after hardware submission): associate Seq with OS SubmissionFenceId and drain any early IRQ.
 * A self-test ticket advances hardware state only and NEVER queues or completes an OS job.
 * Enforces strict FIFO hardware Seq order in Pending and preserves foreign tickets on mismatch. */
static inline BC250_PHX_BRIDGE_STATUS Bc250PhxBridgePublish(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    BC250_PHX_SUBMIT_TICKET* Ticket,
    unsigned int OsSubmissionFenceId,
    BC250_PHX_COMPLETION_EVENT* OutEvents,
    unsigned int MaxEvents,
    unsigned int* OutCount)
{
    BC250_GFX_COMPLETION job;
    BC250_GFX_COMPLETION* tail;

    if (!Bridge || !Ticket || !Ticket->Active || !OutCount)
        return BC250_PHX_BRIDGE_INVALID;
    if (MaxEvents > 0u && !OutEvents) return BC250_PHX_BRIDGE_INVALID;
    *OutCount = 0u;
    if (Bridge->ResetInProgress) return BC250_PHX_BRIDGE_STALE;

    /* Foreign adapter/node: leave Ticket->Active intact so owning bridge does not leak ReservedCount. */
    if (Ticket->AdapterId != Bridge->AdapterId || Ticket->NodeId != Bridge->NodeId)
        return BC250_PHX_BRIDGE_STALE;
    if (Ticket->ResetEpoch != Bridge->ResetEpoch || Ticket->Seq == 0u) {
        Ticket->Active = 0;
        return BC250_PHX_BRIDGE_STALE;
    }

    if (Ticket->IsSelfTest) {
        if (Bridge->ReservedCount > 0u) --Bridge->ReservedCount;
        Ticket->Active = 0;
        ++Bridge->SelfTestCount;
        /* A self-test must NEVER complete an OS job. If a pure SW deferred fence has no OS HW work left,
         * flush that SW fence; never touch Pending OS jobs. */
        if (Bridge->Pending.Count == 0u && Bridge->ReservedOsCount == 0u && Bridge->DeferredValid) {
            if (MaxEvents == 0u) return BC250_PHX_BRIDGE_MORE_DATA;
            OutEvents[0].AdapterId = Bridge->AdapterId;
            OutEvents[0].ResetEpoch = Bridge->ResetEpoch;
            OutEvents[0].NodeId = Bridge->NodeId;
            OutEvents[0].SubmissionFenceId = Bridge->DeferredFence;
            OutEvents[0].HardwareSeq = 0u;
            OutEvents[0].HipJournalId = 0ull;
            Bridge->DeferredValid = 0;
            Bridge->DeferredFence = 0u;
            Bridge->DeferredAnchorSeq = 0u;
            *OutCount = 1u;
            ++Bridge->CompletedCount;
        }
        return BC250_PHX_BRIDGE_OK;
    }

    if (OsSubmissionFenceId == 0u) return BC250_PHX_BRIDGE_INVALID;
    if (Bc250PhxBridgeWasCompletedInLastReset(Bridge, OsSubmissionFenceId))
        return BC250_PHX_BRIDGE_ALREADY_COMPLETED;
    if (Bc250PhxBridgeHasActiveFence(Bridge, OsSubmissionFenceId))
        return BC250_PHX_BRIDGE_INVALID;
    if (Bridge->DeferredValid && Bridge->DeferredFence == OsSubmissionFenceId)
        return BC250_PHX_BRIDGE_INVALID;

    /* Enforce strict FIFO hardware Seq order in Pending (reject out-of-order publication). */
    tail = Bc250GfxQueueTail(&Bridge->Pending);
    if (tail != 0 &&
        (Ticket->Seq == tail->Seq || !Bc250PhxBridgeSeqReached(Ticket->Seq, tail->Seq)))
    {
        return BC250_PHX_BRIDGE_INVALID;
    }

    if (Bridge->ReservedCount > 0u) --Bridge->ReservedCount;
    Bc250PhxBridgeRemoveReservedOsSeq(Bridge, Ticket->Seq);
    Ticket->Active = 0;

    /* Fold a waiting deferred software-only fence onto the preceding HW tail ONLY when that
     * deferred fence was ordered before this new HW job (its anchor is <= tail->Seq). */
    if (Bridge->DeferredValid && tail != 0 &&
        (Bridge->DeferredAnchorSeq == 0u ||
         Bc250PhxBridgeSeqReached(tail->Seq, Bridge->DeferredAnchorSeq)))
    {
        if (((int)(Bridge->DeferredFence - tail->ReportFence)) > 0)
            tail->ReportFence = Bridge->DeferredFence;
        Bridge->DeferredValid = 0;
        Bridge->DeferredFence = 0u;
        Bridge->DeferredAnchorSeq = 0u;
    }

    job.Seq = Ticket->Seq;
    job.Fence = OsSubmissionFenceId;
    job.ReportFence = OsSubmissionFenceId;
    job.Node = Bridge->NodeId;
    job.Epoch = Bridge->ResetEpoch;
    job.Submitted = 0ull;
    job.Deadline = 0ull;
    job.HeadSince = 0ull;
    job.Context = 0ull;
    job.ProcessId = 0ul;
    job.ContextFlags = 0ul;
    job.Vmid = 0ul;
    job.HipJournalId = Bridge->NodeId == BC250_PHX_NODE_COMPUTE ? Ticket->HipJournalId : 0ull;

    if (!Bc250GfxQueuePush(&Bridge->Pending, job))
        return BC250_PHX_BRIDGE_FULL;

    return Bc250PhxBridgeDrain(Bridge, OutEvents, MaxEvents, OutCount);
}

/* Record hardware writeback observed from IRQ/DPC and retire matching OS submissions in FIFO order. */
static inline BC250_PHX_BRIDGE_STATUS Bc250PhxBridgeObserveIrq(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    unsigned long long AdapterId,
    unsigned int NodeId,
    unsigned long long ObservedEpoch,
    unsigned int HardwareWbSeq,
    BC250_PHX_COMPLETION_EVENT* OutEvents,
    unsigned int MaxEvents,
    unsigned int* OutCount)
{
    if (!Bridge || !OutCount) return BC250_PHX_BRIDGE_INVALID;
    if (MaxEvents > 0u && !OutEvents) return BC250_PHX_BRIDGE_INVALID;
    *OutCount = 0u;

    if (Bridge->ResetInProgress ||
        AdapterId != Bridge->AdapterId ||
        NodeId != Bridge->NodeId ||
        ObservedEpoch != Bridge->ResetEpoch)
    {
        ++Bridge->StaleIrqDropped;
        return BC250_PHX_BRIDGE_STALE;
    }
    if (HardwareWbSeq == 0u) return BC250_PHX_BRIDGE_INVALID;
    if (!Bridge->IssuedInEpoch ||
        !Bc250PhxBridgeSeqInEpochWindow(HardwareWbSeq, Bridge->WindowFloorSeq, Bridge->LastIssuedSeq))
    {
        ++Bridge->StaleIrqDropped;
        return BC250_PHX_BRIDGE_STALE;
    }
    if (Bridge->EarlyObservedValid &&
        !Bc250PhxBridgeSeqReached(HardwareWbSeq, Bridge->EarlyObservedSeq))
    {
        ++Bridge->StaleIrqDropped;
        return BC250_PHX_BRIDGE_STALE;
    }

    Bridge->EarlyObservedValid = 1;
    Bridge->EarlyObservedSeq = HardwareWbSeq;
    /* Advance sliding window floor with confirmed hardware progress so long-lived epochs wrap cleanly. */
    Bridge->WindowFloorSeq = HardwareWbSeq;

    return Bc250PhxBridgeDrain(Bridge, OutEvents, MaxEvents, OutCount);
}

/* Queue an ordered software-only fence. Completes immediately when no HW work is pending or reserved. */
static inline BC250_PHX_BRIDGE_STATUS Bc250PhxBridgeDeferSoftwareFence(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    unsigned int OsSubmissionFenceId,
    int* OutImmediateComplete)
{
    BC250_GFX_COMPLETION* tail;
    if (!Bridge || OsSubmissionFenceId == 0u || !OutImmediateComplete)
        return BC250_PHX_BRIDGE_INVALID;
    *OutImmediateComplete = 0;
    if (Bridge->ResetInProgress) return BC250_PHX_BRIDGE_STALE;

    if (Bc250PhxBridgeWasCompletedInLastReset(Bridge, OsSubmissionFenceId))
        return BC250_PHX_BRIDGE_ALREADY_COMPLETED;
    if (Bc250PhxBridgeHasActiveFence(Bridge, OsSubmissionFenceId))
        return BC250_PHX_BRIDGE_INVALID;
    tail = Bc250GfxQueueTail(&Bridge->Pending);
    if (tail && ((int)(OsSubmissionFenceId - tail->ReportFence) <= 0))
        return BC250_PHX_BRIDGE_INVALID;
    if (Bridge->DeferredValid && ((int)(OsSubmissionFenceId - Bridge->DeferredFence) <= 0))
        return BC250_PHX_BRIDGE_INVALID;

    if (Bridge->Pending.Count == 0u && Bridge->ReservedOsCount == 0u) {
        *OutImmediateComplete = 1;
        ++Bridge->CompletedCount;
        return BC250_PHX_BRIDGE_OK;
    }
    Bridge->DeferredValid = 1;
    Bridge->DeferredFence = OsSubmissionFenceId;
    Bridge->DeferredAnchorSeq = Bc250PhxBridgeComputeDeferredAnchor(Bridge);
    return BC250_PHX_BRIDGE_OK;
}

/* Queue/engine reset transition (safe to retry on BC250_PHX_BRIDGE_MORE_DATA without losing state):
 * 1. On first entry of a reset, clears LastResetCompleted[] and marks ResetInProgress = 1.
 * 2. Drains pending OS jobs already proven complete by ObservedWbSeqBeforeReset so they are never replayed.
 * 3. If no uncompleted HW jobs remain, flushes any waiting deferred SW fence into OutCompleted.
 *    Otherwise folds any waiting deferred SW fence onto the tail uncompleted HW job so nothing is lost.
 * 4. Emits remaining uncompleted OS jobs into OutResubmit (with OldSubmissionFenceId + OldReportFenceId).
 * 5. Clears Pending/Deferred/EarlyObserved/ReservedCount/ResetInProgress and bumps ResetEpoch. */
static inline BC250_PHX_BRIDGE_STATUS Bc250PhxBridgeResetEpoch(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    unsigned int ObservedWbSeqBeforeReset,
    BC250_PHX_COMPLETION_EVENT* OutCompleted,
    unsigned int MaxCompleted,
    unsigned int* OutCompletedCount,
    BC250_PHX_RESUBMIT_ITEM* OutResubmit,
    unsigned int MaxResubmit,
    unsigned int* OutResubmitCount)
{
    unsigned int compCount = 0u;
    unsigned int resubCount = 0u;
    unsigned int i;
    BC250_GFX_COMPLETION* job;

    if (!Bridge || !OutCompletedCount || !OutResubmitCount)
        return BC250_PHX_BRIDGE_INVALID;
    if ((MaxCompleted > 0u && !OutCompleted) || (MaxResubmit > 0u && !OutResubmit))
        return BC250_PHX_BRIDGE_INVALID;
    *OutCompletedCount = 0u;
    *OutResubmitCount = 0u;

    if (!Bridge->ResetInProgress) {
        for (i = 0u; i < BC250_PHX_RESET_HISTORY_MAX; ++i) Bridge->LastResetCompleted[i] = 0u;
        Bridge->LastResetCompletedCount = 0u;
        Bridge->ResetInProgress = 1;

        /* Incorporate pre-reset hardware writeback evidence if valid for this epoch. */
        if (ObservedWbSeqBeforeReset != 0u &&
            Bridge->IssuedInEpoch &&
            Bc250PhxBridgeSeqInEpochWindow(ObservedWbSeqBeforeReset, Bridge->WindowFloorSeq, Bridge->LastIssuedSeq) &&
            (!Bridge->EarlyObservedValid ||
             Bc250PhxBridgeSeqReached(ObservedWbSeqBeforeReset, Bridge->EarlyObservedSeq)))
        {
            Bridge->EarlyObservedValid = 1;
            Bridge->EarlyObservedSeq = ObservedWbSeqBeforeReset;
            Bridge->WindowFloorSeq = ObservedWbSeqBeforeReset;
        }
    }

    if (Bridge->EarlyObservedValid) {
        while ((job = Bc250GfxQueueHead(&Bridge->Pending)) != 0 &&
               job->Epoch == Bridge->ResetEpoch &&
               Bc250PhxBridgeSeqReached(Bridge->EarlyObservedSeq, job->Seq))
        {
            unsigned int origFence;
            unsigned int reportFence;
            unsigned int hwSeq;
            unsigned long long hipId;
            if (compCount >= MaxCompleted) {
                *OutCompletedCount = compCount;
                *OutResubmitCount = resubCount;
                return BC250_PHX_BRIDGE_MORE_DATA;
            }
            origFence = job->Fence;
            reportFence = job->ReportFence;
            hwSeq = job->Seq;
            hipId = job->HipJournalId;
            Bc250GfxQueuePop(&Bridge->Pending);
            if (Bridge->Pending.Count == 0u && Bridge->DeferredValid &&
                (Bridge->DeferredAnchorSeq == 0u ||
                 Bc250PhxBridgeSeqReached(hwSeq, Bridge->DeferredAnchorSeq)))
            {
                if (((int)(Bridge->DeferredFence - reportFence)) > 0)
                    reportFence = Bridge->DeferredFence;
                Bridge->DeferredValid = 0;
                Bridge->DeferredFence = 0u;
                Bridge->DeferredAnchorSeq = 0u;
            }
            Bc250PhxBridgeRecordResetCompleted(Bridge, origFence);
            if (reportFence != origFence)
                Bc250PhxBridgeRecordResetCompleted(Bridge, reportFence);
            OutCompleted[compCount].AdapterId = Bridge->AdapterId;
            OutCompleted[compCount].ResetEpoch = Bridge->ResetEpoch;
            OutCompleted[compCount].NodeId = Bridge->NodeId;
            OutCompleted[compCount].SubmissionFenceId = reportFence;
            OutCompleted[compCount].HardwareSeq = hwSeq;
            OutCompleted[compCount].HipJournalId = hipId;
            ++compCount;
            ++Bridge->CompletedCount;
        }
    }

    /* If no uncompleted HW jobs remain in Pending, flush any waiting deferred SW fence into OutCompleted. */
    if (Bridge->Pending.Count == 0u && Bridge->DeferredValid) {
        if (compCount >= MaxCompleted) {
            *OutCompletedCount = compCount;
            *OutResubmitCount = resubCount;
            return BC250_PHX_BRIDGE_MORE_DATA;
        }
        Bc250PhxBridgeRecordResetCompleted(Bridge, Bridge->DeferredFence);
        OutCompleted[compCount].AdapterId = Bridge->AdapterId;
        OutCompleted[compCount].ResetEpoch = Bridge->ResetEpoch;
        OutCompleted[compCount].NodeId = Bridge->NodeId;
        OutCompleted[compCount].SubmissionFenceId = Bridge->DeferredFence;
        OutCompleted[compCount].HardwareSeq = 0u;
        OutCompleted[compCount].HipJournalId = 0ull;
        Bridge->DeferredValid = 0;
        Bridge->DeferredFence = 0u;
        Bridge->DeferredAnchorSeq = 0u;
        ++compCount;
        ++Bridge->CompletedCount;
    }

    /* If uncompleted HW jobs remain AND a deferred SW fence was queued behind them, fold it onto
     * the tail uncompleted job so OutResubmit surfaces it cleanly without dropping it. */
    if (Bridge->Pending.Count > 0u && Bridge->DeferredValid) {
        BC250_GFX_COMPLETION* tail = Bc250GfxQueueTail(&Bridge->Pending);
        if (tail && ((int)(Bridge->DeferredFence - tail->ReportFence)) > 0)
            tail->ReportFence = Bridge->DeferredFence;
        Bridge->DeferredValid = 0;
        Bridge->DeferredFence = 0u;
        Bridge->DeferredAnchorSeq = 0u;
    }

    while ((job = Bc250GfxQueueHead(&Bridge->Pending)) != 0) {
        if (resubCount >= MaxResubmit) {
            *OutCompletedCount = compCount;
            *OutResubmitCount = resubCount;
            return BC250_PHX_BRIDGE_MORE_DATA;
        }
        OutResubmit[resubCount].HipJournalId = job->HipJournalId;
        OutResubmit[resubCount].OldSubmissionFenceId = job->Fence;
        OutResubmit[resubCount].OldReportFenceId = job->ReportFence;
        OutResubmit[resubCount].NodeId = job->Node;
        OutResubmit[resubCount].IsPaging = (job->Node == BC250_PHX_NODE_PAGING) ? 1 : 0;
        OutResubmit[resubCount].HasFoldedDeferred = (job->ReportFence != job->Fence) ? 1 : 0;
        ++resubCount;
        Bc250GfxQueuePop(&Bridge->Pending);
    }

    Bridge->ReservedCount = 0u;
    Bridge->ReservedOsCount = 0u;
    for (i = 0u; i < BC250_GFX_PENDING_MAX; ++i) Bridge->ReservedOsSeqs[i] = 0u;
    Bridge->EarlyObservedValid = 0;
    Bridge->EarlyObservedSeq = 0u;
    Bridge->DeferredValid = 0;
    Bridge->DeferredFence = 0u;
    Bridge->DeferredAnchorSeq = 0u;
    Bridge->IssuedInEpoch = 0;
    Bridge->WindowFloorSeq = 0u;
    Bridge->LastIssuedSeq = 0u;
    Bridge->ResetInProgress = 0;
    ++Bridge->ResetEpoch;

    *OutCompletedCount = compCount;
    *OutResubmitCount = resubCount;
    return BC250_PHX_BRIDGE_OK;
}

/* Re-synchronize NextSeq on a quiesced, empty epoch (immediately after Init or ResetEpoch) to the
 * hardware ring's current submitted sequence (e.g. from nagi_phx_queue_read_fence()). */
static inline BC250_PHX_BRIDGE_STATUS Bc250PhxBridgeSyncIdleSeq(
    BC250_PHX_QUEUE_BRIDGE* Bridge,
    unsigned int HardwareSubmittedSeq)
{
    if (!Bridge) return BC250_PHX_BRIDGE_INVALID;
    if (Bridge->ResetInProgress || Bridge->IssuedInEpoch ||
        Bridge->Pending.Count != 0u || Bridge->ReservedCount != 0u ||
        Bridge->EarlyObservedValid)
    {
        return BC250_PHX_BRIDGE_STALE;
    }
    Bridge->NextSeq = HardwareSubmittedSeq;
    return BC250_PHX_BRIDGE_OK;
}

/* Validate WDDM resubmission fence ID rules after an engine reset:
 * - Never replay an already-completed job.
 * - Paging node retains its original SubmissionFenceId.
 * - Render/Compute nodes accept a new nonzero SubmissionFenceId (distinct from completed jobs). */
static inline BC250_PHX_BRIDGE_STATUS Bc250PhxBridgeValidateResubmit(
    const BC250_PHX_QUEUE_BRIDGE* Bridge,
    unsigned int OldSubmissionFenceId,
    unsigned int NewSubmissionFenceId)
{
    if (!Bridge || OldSubmissionFenceId == 0u || NewSubmissionFenceId == 0u)
        return BC250_PHX_BRIDGE_INVALID;
    if (Bc250PhxBridgeWasCompletedInLastReset(Bridge, OldSubmissionFenceId) ||
        Bc250PhxBridgeWasCompletedInLastReset(Bridge, NewSubmissionFenceId))
        return BC250_PHX_BRIDGE_ALREADY_COMPLETED;
    if (Bridge->NodeId == BC250_PHX_NODE_PAGING && NewSubmissionFenceId != OldSubmissionFenceId)
        return BC250_PHX_BRIDGE_PAGING_FENCE_MISMATCH;
    return BC250_PHX_BRIDGE_OK;
}

#endif /* BC250_PHOENIX_SUBMIT_BRIDGE_H */
