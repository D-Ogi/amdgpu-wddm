/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_irq_bridge.h - pure-C, WDK-free DISPATCH-safe router from
 * Phoenix IH 6.0 DPC drain stats (nagi_phx_irq_drain_dpc) and per-queue hardware
 * fence readbacks (nagi_phx_queue_read_fence) into WDDM2 per-node completion queues
 * (BC250_PHX_QUEUE_BRIDGE[3]) and fault/desync telemetry.
 *
 * Key invariants enforced fail-closed:
 *   - Explicit Phoenix queue -> WDDM node routing via Bc250PhxQueueTypeToWddmNode():
 *       NAGI_PHX_QUEUE_GFX     (0) -> BC250_PHX_NODE_GFX     (0)
 *       NAGI_PHX_QUEUE_COMPUTE (1) -> BC250_PHX_NODE_COMPUTE (2)
 *       NAGI_PHX_QUEUE_SDMA    (2) -> BC250_PHX_NODE_PAGING  (1)
 *   - Hardware faults (CP, GFXHUB VM, MMHUB VM, DF) are ALWAYS classified into
 *     BC250_PHX_IRQ_FAULT_* and preserved even when MaxEvents == 0 or completion
 *     buffers hit MORE_DATA.
 *   - Lossless multi-queue MORE_DATA: when OutEvents fills while processing an
 *     earlier queue, later queues still call Bc250PhxBridgeObserveIrq(..., 0, ...)
 *     so their hardware writebacks are latched into EarlyObservedSeq and flagged
 *     in MoreDataQueueMask for subsequent Bc250PhxIrqDrainPending() calls.
 *   - Fail-closed active sequence drift detection: when a sampled queue's hardware
 *     SubmittedSeq disagrees with an active, non-reserved, non-resetting bridge's
 *     LastIssuedSeq, SequenceDesyncMask flags that queue and skips ObserveIrq()
 *     entirely so bogus completions are never emitted before engine reset.
 *   - Locking requirement for Snapshot coherence: because nagi_phx_queue_read_fence()
 *     is DIRQL-safe and lockless while nagi_phx_queue_submit_ibs() runs at PASSIVE_LEVEL,
 *     callers must sample Snapshot under the same bridge lock that serializes
 *     Reserve/Publish/Abort/ProcessDpc so a concurrent commit cannot race with
 *     ReservedCount == 0 and produce a false SequenceDesyncMask.
 */
#ifndef BC250_PHOENIX_IRQ_BRIDGE_H
#define BC250_PHOENIX_IRQ_BRIDGE_H

#include "phoenix_submit_ib_bridge.h"

#if defined(__cplusplus)
extern "C" {
#endif

#if defined(_MSC_VER)
#define BC250_PHX_IRQ_INLINE static __inline
#else
#define BC250_PHX_IRQ_INLINE static inline
#endif

#define BC250_PHX_IRQ_QUEUE_COUNT      4u
#define BC250_PHX_IRQ_QUEUE_MASK_ALL   0xFu /* bits 0=GFX, 1=COMPUTE, 2=SDMA, 3=VCN */

typedef char Bc250PhxIrqQueueCountParity[
    (BC250_PHX_IRQ_QUEUE_COUNT == BC250_PHX_SUBIB_MAX_NODES) ? 1 : -1];
typedef char Bc250PhxIrqQueueGfxParity[
    (NAGI_PHX_QUEUE_GFX == 0u) ? 1 : -1];
typedef char Bc250PhxIrqQueueComputeParity[
    (NAGI_PHX_QUEUE_COMPUTE == 1u) ? 1 : -1];
typedef char Bc250PhxIrqQueueSdmaParity[
    (NAGI_PHX_QUEUE_SDMA == 2u) ? 1 : -1];
typedef char Bc250PhxIrqQueueVcnParity[
    (NAGI_PHX_QUEUE_VCN == 3u) ? 1 : -1];

/* Hardware fault classification bits surfaced from NagiPhxIrqDrainStats. */
#define BC250_PHX_IRQ_FAULT_NONE       0u
#define BC250_PHX_IRQ_FAULT_CP         (1u << 0)
#define BC250_PHX_IRQ_FAULT_GFXHUB_VM  (1u << 1)
#define BC250_PHX_IRQ_FAULT_MMHUB_VM   (1u << 2)
#define BC250_PHX_IRQ_FAULT_DF         (1u << 3)

/* Return codes (0 on success, negative on fail-closed refusal). */
#define BC250_PHX_IRQ_OK               0
#define BC250_PHX_IRQ_ERR_NULL        -1
#define BC250_PHX_IRQ_ERR_INVALID     -2

/* Hardware fence readbacks indexed by Phoenix queue_type (0=GFX, 1=COMPUTE, 2=SDMA). */
typedef struct _BC250_PHX_QUEUE_FENCE_SNAPSHOT {
    uint32_t ValidMask;                            /* subset of BC250_PHX_IRQ_QUEUE_MASK_ALL */
    uint32_t CompletedSeq[BC250_PHX_IRQ_QUEUE_COUNT];
    uint32_t SubmittedSeq[BC250_PHX_IRQ_QUEUE_COUNT];
} BC250_PHX_QUEUE_FENCE_SNAPSHOT;

/* Per-DPC routing outcome across all 3 Phoenix queues. */
typedef struct _BC250_PHX_IRQ_DPC_RESULT {
    uint32_t FaultMask;          /* BC250_PHX_IRQ_FAULT_* bits from DrainStats */
    uint32_t PollQueueMask;      /* Phoenix queue bits signaled by DrainStats */
    uint32_t ObservedQueueMask;  /* Phoenix queue bits passed to ObserveIrq (CompletedSeq != 0) */
    uint32_t StaleQueueMask;     /* Phoenix queue bits whose ObserveIrq returned STALE */
    uint32_t MoreDataQueueMask;  /* Phoenix queue bits with remaining completions to drain */
    uint32_t SequenceDesyncMask; /* Phoenix queue bits whose SubmittedSeq != LastIssuedSeq */
    uint32_t EventCount;         /* Total WDDM completion events written to OutEvents[] */
} BC250_PHX_IRQ_DPC_RESULT;

/* Return 1 iff range [Ptr, Ptr + Bytes) overlaps NodeBridges[] pointer table or any
 * non-NULL BC250_PHX_QUEUE_BRIDGE element in NodeBridges[]. */
BC250_PHX_IRQ_INLINE int
Bc250PhxIrqOverlapsNodeBridges(const void *Ptr,
                               size_t Bytes,
                               BC250_PHX_QUEUE_BRIDGE *const NodeBridges[BC250_PHX_IRQ_QUEUE_COUNT])
{
    uint32_t i;
    if (Ptr == 0 || Bytes == 0u || NodeBridges == 0) {
        return 0;
    }
    if (Bc250PhxSubIbRangesOverlap(Ptr, Bytes, NodeBridges,
                                   sizeof(NodeBridges[0]) * BC250_PHX_IRQ_QUEUE_COUNT))
    {
        return 1;
    }
    for (i = 0u; i < BC250_PHX_IRQ_QUEUE_COUNT; i++) {
        if (NodeBridges[i] != 0 &&
            Bc250PhxSubIbRangesOverlap(Ptr, Bytes, NodeBridges[i], sizeof(*NodeBridges[i])))
        {
            return 1;
        }
    }
    return 0;
}

/* Return 1 iff any two distinct non-NULL entries in NodeBridges[] overlap or alias. */
BC250_PHX_IRQ_INLINE int
Bc250PhxIrqNodeBridgesAliased(BC250_PHX_QUEUE_BRIDGE *const NodeBridges[BC250_PHX_IRQ_QUEUE_COUNT])
{
    uint32_t i, j;
    if (NodeBridges == 0) {
        return 0;
    }
    for (i = 0u; i < BC250_PHX_IRQ_QUEUE_COUNT; i++) {
        if (NodeBridges[i] == 0) {
            continue;
        }
        for (j = i + 1u; j < BC250_PHX_IRQ_QUEUE_COUNT; j++) {
            if (NodeBridges[j] != 0 &&
                Bc250PhxSubIbRangesOverlap(NodeBridges[i], sizeof(*NodeBridges[i]),
                                           NodeBridges[j], sizeof(*NodeBridges[j])))
            {
                return 1;
            }
        }
    }
    return 0;
}

/* Classify hardware faults from NagiPhxIrqDrainStats (NULL-safe, returns 0 if none). */
BC250_PHX_IRQ_INLINE uint32_t
Bc250PhxIrqClassifyFaults(const NagiPhxIrqDrainStats *Stats)
{
    uint32_t mask = BC250_PHX_IRQ_FAULT_NONE;
    if (Stats == 0) {
        return BC250_PHX_IRQ_FAULT_NONE;
    }
    if (Stats->cp_fault_count != 0u) {
        mask |= BC250_PHX_IRQ_FAULT_CP;
    }
    if (Stats->gfxhub_vm_fault_count != 0u) {
        mask |= BC250_PHX_IRQ_FAULT_GFXHUB_VM;
    }
    if (Stats->mmhub_vm_fault_count != 0u) {
        mask |= BC250_PHX_IRQ_FAULT_MMHUB_VM;
    }
    if (Stats->df_fault_count != 0u) {
        mask |= BC250_PHX_IRQ_FAULT_DF;
    }
    return mask;
}

/* Return bitmask of Phoenix queues (1u << NAGI_PHX_QUEUE_*) with completion activity
 * indicated by DrainStats. CP EOP aggregates KGQ + KCQ, so cp_eop_count signals both
 * GFX and COMPUTE; SDMA trap/fence signals SDMA. */
BC250_PHX_IRQ_INLINE uint32_t
Bc250PhxIrqPollQueueMask(const NagiPhxIrqDrainStats *Stats)
{
    uint32_t mask = 0u;
    if (Stats == 0) {
        return 0u;
    }
    if (Stats->cp_eop_count != 0u) {
        mask |= (1u << NAGI_PHX_QUEUE_GFX) | (1u << NAGI_PHX_QUEUE_COMPUTE);
    }
    if (Stats->sdma_trap_count != 0u || Stats->sdma_fence_count != 0u) {
        mask |= (1u << NAGI_PHX_QUEUE_SDMA);
    }
    if (Stats->vcn_unified_count != 0u) {
        mask |= (1u << NAGI_PHX_QUEUE_VCN);
    }
    return mask;
}

/* Route one Phoenix IH 6.0 DPC drain + per-queue fence snapshot into WDDM node bridges
 * (NodeBridges[0]=GFX, NodeBridges[1]=PAGING, NodeBridges[2]=COMPUTE; inactive nodes NULL).
 * ObservedEpochs[] is indexed by WDDM node (0=GFX, 1=PAGING, 2=COMPUTE).
 * DrainStats may be NULL for pure timer/watchdog polling.
 * Checks all aliasing/overlap hazards before zeroing *OutResult (never clobbers inputs). */
BC250_PHX_IRQ_INLINE int
Bc250PhxIrqProcessDpc(uint64_t AdapterId,
                      const uint64_t ObservedEpochs[BC250_PHX_IRQ_QUEUE_COUNT],
                      BC250_PHX_QUEUE_BRIDGE *const NodeBridges[BC250_PHX_IRQ_QUEUE_COUNT],
                      const NagiPhxIrqDrainStats *DrainStats,
                      const BC250_PHX_QUEUE_FENCE_SNAPSHOT *Snapshot,
                      BC250_PHX_COMPLETION_EVENT *OutEvents,
                      uint32_t MaxEvents,
                      BC250_PHX_IRQ_DPC_RESULT *OutResult)
{
    uint32_t q;
    uint32_t emitted = 0u;
    size_t outEventsBytes = 0u;
    int outResultOverlaps = 0;

    if (OutResult == 0) {
        return BC250_PHX_IRQ_ERR_NULL;
    }
    if ((size_t)MaxEvents > (~(size_t)0u / sizeof(*OutEvents))) {
        outResultOverlaps =
            (Snapshot != 0 && Bc250PhxSubIbRangesOverlap(OutResult, sizeof(*OutResult), Snapshot, sizeof(*Snapshot))) ||
            (ObservedEpochs != 0 && Bc250PhxSubIbRangesOverlap(OutResult, sizeof(*OutResult), ObservedEpochs,
                                                               sizeof(uint64_t) * BC250_PHX_IRQ_QUEUE_COUNT)) ||
            (DrainStats != 0 && Bc250PhxSubIbRangesOverlap(OutResult, sizeof(*OutResult), DrainStats, sizeof(*DrainStats))) ||
            Bc250PhxIrqOverlapsNodeBridges(OutResult, sizeof(*OutResult), NodeBridges);
        if (!outResultOverlaps) {
            Bc250PhxSubIbZeroBytes(OutResult, (unsigned long)sizeof(*OutResult));
        }
        return BC250_PHX_IRQ_ERR_INVALID;
    }
    outEventsBytes = (size_t)MaxEvents * sizeof(*OutEvents);

    outResultOverlaps =
        (Snapshot != 0 && Bc250PhxSubIbRangesOverlap(OutResult, sizeof(*OutResult), Snapshot, sizeof(*Snapshot))) ||
        (ObservedEpochs != 0 && Bc250PhxSubIbRangesOverlap(OutResult, sizeof(*OutResult), ObservedEpochs,
                                                           sizeof(uint64_t) * BC250_PHX_IRQ_QUEUE_COUNT)) ||
        (DrainStats != 0 && Bc250PhxSubIbRangesOverlap(OutResult, sizeof(*OutResult), DrainStats, sizeof(*DrainStats))) ||
        Bc250PhxIrqOverlapsNodeBridges(OutResult, sizeof(*OutResult), NodeBridges) ||
        (OutEvents != 0 && outEventsBytes > 0u &&
         Bc250PhxSubIbRangesOverlap(OutResult, sizeof(*OutResult), OutEvents, outEventsBytes));
    if (outResultOverlaps) {
        return BC250_PHX_IRQ_ERR_NULL;
    }

    Bc250PhxSubIbZeroBytes(OutResult, (unsigned long)sizeof(*OutResult));

    if (ObservedEpochs == 0 || NodeBridges == 0 || Snapshot == 0) {
        return BC250_PHX_IRQ_ERR_NULL;
    }
    if (MaxEvents > 0u && OutEvents == 0) {
        return BC250_PHX_IRQ_ERR_NULL;
    }
    if (MaxEvents > 0u &&
        (Bc250PhxSubIbRangesOverlap(OutEvents, outEventsBytes, Snapshot, sizeof(*Snapshot)) ||
         Bc250PhxSubIbRangesOverlap(OutEvents, outEventsBytes, ObservedEpochs,
                                    sizeof(uint64_t) * BC250_PHX_IRQ_QUEUE_COUNT) ||
         (DrainStats != 0 &&
          Bc250PhxSubIbRangesOverlap(OutEvents, outEventsBytes, DrainStats, sizeof(*DrainStats))) ||
         Bc250PhxIrqOverlapsNodeBridges(OutEvents, outEventsBytes, NodeBridges)))
    {
        return BC250_PHX_IRQ_ERR_NULL;
    }
    if (AdapterId == 0ull || (Snapshot->ValidMask & ~BC250_PHX_IRQ_QUEUE_MASK_ALL) != 0u ||
        Bc250PhxIrqNodeBridgesAliased(NodeBridges))
    {
        return BC250_PHX_IRQ_ERR_INVALID;
    }

    /* Always classify faults and poll hints upfront so buffer exhaustion never hides a fault. */
    OutResult->FaultMask = Bc250PhxIrqClassifyFaults(DrainStats);
    OutResult->PollQueueMask = Bc250PhxIrqPollQueueMask(DrainStats);

    for (q = 0u; q < BC250_PHX_IRQ_QUEUE_COUNT; q++) {
        uint32_t wddmNode = 0u;
        BC250_PHX_QUEUE_BRIDGE *bridge;
        uint32_t completedSeq;
        uint32_t submittedSeq;
        uint32_t remaining;
        unsigned int count = 0u;
        BC250_PHX_BRIDGE_STATUS st;

        if ((Snapshot->ValidMask & (1u << q)) == 0u) {
            continue;
        }
        (void)Bc250PhxQueueTypeToWddmNode(q, &wddmNode);
        bridge = NodeBridges[wddmNode];
        if (bridge == 0) {
            continue;
        }

        submittedSeq = Snapshot->SubmittedSeq[q];
        if (!bridge->ResetInProgress &&
            bridge->AdapterId == AdapterId &&
            bridge->NodeId == wddmNode &&
            ObservedEpochs[wddmNode] == bridge->ResetEpoch &&
            bridge->IssuedInEpoch &&
            bridge->ReservedCount == 0u &&
            submittedSeq != bridge->LastIssuedSeq)
        {
            /* Fail closed: never retire pending WDDM jobs on a desynchronized sequence stream. */
            OutResult->SequenceDesyncMask |= (1u << q);
            continue;
        }

        completedSeq = Snapshot->CompletedSeq[q];
        if (completedSeq == 0u) {
            continue;
        }

        remaining = (emitted < MaxEvents) ? (MaxEvents - emitted) : 0u;
        st = Bc250PhxBridgeObserveIrq(
            bridge,
            AdapterId,
            wddmNode,
            ObservedEpochs[wddmNode],
            completedSeq,
            (remaining > 0u) ? (OutEvents + emitted) : 0,
            remaining,
            &count);
        OutResult->ObservedQueueMask |= (1u << q);
        emitted += (uint32_t)count;

        if (st == BC250_PHX_BRIDGE_MORE_DATA) {
            OutResult->MoreDataQueueMask |= (1u << q);
        } else if (st == BC250_PHX_BRIDGE_STALE) {
            OutResult->StaleQueueMask |= (1u << q);
        }
    }

    OutResult->EventCount = emitted;
    return BC250_PHX_IRQ_OK;
}

/* Lossless continuation drain after Bc250PhxIrqProcessDpc() reported MoreDataQueueMask != 0.
 * Validates all NodeBridges[] wiring (distinct non-overlapping bridges with matching NodeId)
 * and all buffer overlap hazards before draining any queue. */
BC250_PHX_IRQ_INLINE int
Bc250PhxIrqDrainPending(BC250_PHX_QUEUE_BRIDGE *const NodeBridges[BC250_PHX_IRQ_QUEUE_COUNT],
                        BC250_PHX_COMPLETION_EVENT *OutEvents,
                        uint32_t MaxEvents,
                        uint32_t *OutEventCount,
                        uint32_t *OutMoreDataQueueMask)
{
    uint32_t q;
    uint32_t emitted = 0u;
    uint32_t moreMask = 0u;
    size_t outEventsBytes = 0u;
    int countOverlaps = 0;
    int moreOverlaps = 0;

    if ((size_t)MaxEvents > (~(size_t)0u / sizeof(*OutEvents))) {
        countOverlaps = (OutEventCount != 0) &&
            ((OutMoreDataQueueMask != 0 &&
              Bc250PhxSubIbRangesOverlap(OutEventCount, sizeof(*OutEventCount),
                                         OutMoreDataQueueMask, sizeof(*OutMoreDataQueueMask))) ||
             Bc250PhxIrqOverlapsNodeBridges(OutEventCount, sizeof(*OutEventCount), NodeBridges));
        moreOverlaps = (OutMoreDataQueueMask != 0) &&
            ((OutEventCount != 0 &&
              Bc250PhxSubIbRangesOverlap(OutMoreDataQueueMask, sizeof(*OutMoreDataQueueMask),
                                         OutEventCount, sizeof(*OutEventCount))) ||
             Bc250PhxIrqOverlapsNodeBridges(OutMoreDataQueueMask, sizeof(*OutMoreDataQueueMask), NodeBridges));
        if (OutEventCount != 0 && !countOverlaps) {
            *OutEventCount = 0u;
        }
        if (OutMoreDataQueueMask != 0 && !moreOverlaps) {
            *OutMoreDataQueueMask = 0u;
        }
        return BC250_PHX_IRQ_ERR_INVALID;
    }
    outEventsBytes = (size_t)MaxEvents * sizeof(*OutEvents);

    countOverlaps = (OutEventCount != 0) &&
        ((OutMoreDataQueueMask != 0 &&
          Bc250PhxSubIbRangesOverlap(OutEventCount, sizeof(*OutEventCount),
                                     OutMoreDataQueueMask, sizeof(*OutMoreDataQueueMask))) ||
         Bc250PhxIrqOverlapsNodeBridges(OutEventCount, sizeof(*OutEventCount), NodeBridges) ||
         (OutEvents != 0 && outEventsBytes > 0u &&
          Bc250PhxSubIbRangesOverlap(OutEventCount, sizeof(*OutEventCount), OutEvents, outEventsBytes)));
    moreOverlaps = (OutMoreDataQueueMask != 0) &&
        ((OutEventCount != 0 &&
          Bc250PhxSubIbRangesOverlap(OutMoreDataQueueMask, sizeof(*OutMoreDataQueueMask),
                                     OutEventCount, sizeof(*OutEventCount))) ||
         Bc250PhxIrqOverlapsNodeBridges(OutMoreDataQueueMask, sizeof(*OutMoreDataQueueMask), NodeBridges) ||
         (OutEvents != 0 && outEventsBytes > 0u &&
          Bc250PhxSubIbRangesOverlap(OutMoreDataQueueMask, sizeof(*OutMoreDataQueueMask), OutEvents, outEventsBytes)));

    if (OutEventCount != 0 && !countOverlaps) {
        *OutEventCount = 0u;
    }
    if (OutMoreDataQueueMask != 0 && !moreOverlaps) {
        *OutMoreDataQueueMask = 0u;
    }

    if (OutEventCount == 0 || OutMoreDataQueueMask == 0 || NodeBridges == 0) {
        return BC250_PHX_IRQ_ERR_NULL;
    }
    if (countOverlaps || moreOverlaps) {
        return BC250_PHX_IRQ_ERR_NULL;
    }
    if (MaxEvents > 0u && OutEvents == 0) {
        return BC250_PHX_IRQ_ERR_NULL;
    }
    if (MaxEvents > 0u && Bc250PhxIrqOverlapsNodeBridges(OutEvents, outEventsBytes, NodeBridges)) {
        return BC250_PHX_IRQ_ERR_NULL;
    }
    if (Bc250PhxIrqNodeBridgesAliased(NodeBridges)) {
        return BC250_PHX_IRQ_ERR_INVALID;
    }

    /* Validate per-slot NodeId upfront so a mis-wired slot fails atomically before draining. */
    for (q = 0u; q < BC250_PHX_IRQ_QUEUE_COUNT; q++) {
        uint32_t wddmNode = 0u;
        (void)Bc250PhxQueueTypeToWddmNode(q, &wddmNode);
        if (NodeBridges[wddmNode] != 0 && NodeBridges[wddmNode]->NodeId != wddmNode) {
            return BC250_PHX_IRQ_ERR_INVALID;
        }
    }

    for (q = 0u; q < BC250_PHX_IRQ_QUEUE_COUNT; q++) {
        uint32_t wddmNode = 0u;
        BC250_PHX_QUEUE_BRIDGE *bridge;
        uint32_t remaining;
        unsigned int count = 0u;
        BC250_PHX_BRIDGE_STATUS st;

        (void)Bc250PhxQueueTypeToWddmNode(q, &wddmNode);
        bridge = NodeBridges[wddmNode];
        if (bridge == 0 || bridge->ResetInProgress) {
            continue;
        }
        remaining = (emitted < MaxEvents) ? (MaxEvents - emitted) : 0u;
        st = Bc250PhxBridgeDrain(
            bridge,
            (remaining > 0u) ? (OutEvents + emitted) : 0,
            remaining,
            &count);
        emitted += (uint32_t)count;
        if (st == BC250_PHX_BRIDGE_MORE_DATA) {
            moreMask |= (1u << q);
        }
    }

    *OutEventCount = emitted;
    *OutMoreDataQueueMask = moreMask;
    return BC250_PHX_IRQ_OK;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_IRQ_BRIDGE_H */
