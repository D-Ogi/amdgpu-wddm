/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "hip_journal.h"
#include "phoenix_submit_bridge.h"
#include "umd_blob.h"

/* One submitter per node. A frozen bridge cannot accept a second recovery.
 * No pointer to a context survives the synchronous call. */
typedef struct PHOENIX_HIP_RECOVERY {
    ULONGLONG UnpublishedId;
    ULONGLONG Epoch;
    ULONGLONG Retry[BC250_GFX_PENDING_MAX];
    UINT Count;
    UINT HeldVmid;
} PHOENIX_HIP_RECOVERY;

static inline NTSTATUS PhoenixHipBind(const BC250_HIP_JOURNAL_OWNER *Owner,
                                     const struct umd_submit_view *View,
                                     UINT Node, UINT Fence, ULONGLONG *Id)
{
    *Id = 0;
    if (Node != BC250_PHX_NODE_COMPUTE || View->ip_type != UMD_BLOB_IP_COMPUTE ||
        !View->single_ib || View->num_ibs != 1u) {
        /* Ordinary unrecorded traffic can contain several IBs. Never bind
         * its first IB alone or accept a stale owner. */
        if (ReadAcquire8((const volatile CHAR *)&Owner->Registered))
            return ReadAcquire8((const volatile CHAR *)&Owner->Enabled) ?
                STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
        return Owner->Cookie ? STATUS_INVALID_DEVICE_STATE : STATUS_SUCCESS;
    }
    return HipJournalBind(Owner, View->ib_va, View->fence_va, View->fence_value,
                          Fence, View->ib_bytes, Id);
}

/* Under BridgeLock. An IRQ can retire the job in Publish itself. FULL can
 * consume the ticket without inserting the job. Keep that ID until halt. */
static inline BOOLEAN PhoenixHipPublished(PHOENIX_HIP_RECOVERY *Pending,
                                          const BC250_PHX_SUBMIT_TICKET *Ticket,
                                          BC250_PHX_BRIDGE_STATUS Result, UINT Vmid)
{
    if (!Ticket->Active &&
        (Result == BC250_PHX_BRIDGE_OK || Result == BC250_PHX_BRIDGE_MORE_DATA))
        return TRUE;
    Pending->HeldVmid = Vmid;
    Pending->UnpublishedId = Ticket->HipJournalId;
    Pending->Epoch = Ticket->ResetEpoch;
    return FALSE;
}

/* ResetEpoch removes at most one full queue across all batches. Count
 * unrecorded jobs too. The aborted head can have a zero ID. */
static inline void PhoenixHipCollect(PHOENIX_HIP_RECOVERY *Pending,
                                     const BC250_PHX_RESUBMIT_ITEM *Items, UINT Count)
{
    UINT i;
    for (i = 0; i < Count; ++i) {
        NT_ASSERT(Pending->Count < BC250_GFX_PENDING_MAX);
        Pending->Retry[Pending->Count++] = Items[i].HipJournalId;
    }
}

/* No bridge or WDDM lock. A refused commit leaves the queue frozen.
 * Only confirmed adapter halt can retire an unpublished submission. */
static inline void PhoenixHipResolve(PHOENIX_HIP_RECOVERY *Pending, BOOLEAN ReplayTail)
{
    UINT i;
    for (i = 0; i < Pending->Count; ++i)
        HipJournalReset(Pending->Retry[i], (BOOLEAN)(ReplayTail && i != 0u));
    Pending->Count = 0;
    if (Pending->UnpublishedId) {
        HipJournalReset(Pending->UnpublishedId, FALSE);
        Pending->UnpublishedId = 0;
    }
    Pending->Epoch = 0;
}
