/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Per-ring VMID TLB-flush elision state machine (driver/kmd/gfx.c).
//
// A hardware ring (GFX or Compute) may omit its 29-dword per-submit VM_CONTEXTx_PAGE_TABLE_BASE_ADDR +
// GCVM_INVALIDATE packet when all of the following hold:
//   1. EnableVmFlushElide is enabled (default on; 0 rolls back to unconditional flushes).
//   2. The VMID was reused for the same page-directory root (!Claim).
//   3. No SDMA paging submission is in flight (PagingInFlight == FALSE).
//   4. The global page-table / TLB generation counter (VidMmReadPteGen) equals the generation recorded when
//      this ring last completed a hardware VM flush for (Vmid, RootPhysical), and that flush itself ran with
//      zero paging in flight and an unchanged generation from before to after submission.
//
// Every CPU page-table write (before and after), shadow commit, FLUSH_TLB build, SDMA paging submission, SDMA
// paging retirement, VMID reset, soft recovery, and queue reset bumps the generation counter or clears ring
// state, ensuring zero stale TLB entries across GFX and Compute rings. Pure C, host-testable.
#ifndef BC250_VM_FLUSH_ELIDE_H
#define BC250_VM_FLUSH_ELIDE_H

#include "vmid_pool.h"

typedef struct _BC250_VM_FLUSH_RING_STATE {
    ULONGLONG Root[BC250_VMID_COUNT];
    ULONGLONG ClaimGen[BC250_VMID_COUNT];
    LONG64 Gen[BC250_VMID_COUNT];
    // Wave 7A: last GFX ring submission identity for CONTEXT_CONTROL reload elision (Linux gfx_v10_0_ring_emit_cntxcntl).
    BOOLEAN LastCtxValid;
    unsigned LastVmid;
    ULONGLONG LastContext;
    ULONGLONG LastRoot;
    ULONGLONG LastClaimGen;
} BC250_VM_FLUSH_RING_STATE;

static __inline void Bc250RingCtxClear(BC250_VM_FLUSH_RING_STATE* State)
{
    State->LastCtxValid = FALSE;
    State->LastVmid = 0;
    State->LastContext = 0;
    State->LastRoot = 0;
    State->LastClaimGen = 0;
}

static __inline void Bc250VmFlushRingReset(BC250_VM_FLUSH_RING_STATE* State)
{
    unsigned i;
    for (i = 0; i < BC250_VMID_COUNT; ++i) {
        State->Root[i] = 0;
        State->ClaimGen[i] = 0;
        State->Gen[i] = 0;
    }
    Bc250RingCtxClear(State);
}

static __inline void Bc250VmFlushClearVmid(BC250_VM_FLUSH_RING_STATE* State, unsigned Vmid)
{
    if (Vmid < BC250_VMID_COUNT) {
        State->Root[Vmid] = 0;
        State->ClaimGen[Vmid] = 0;
        State->Gen[Vmid] = 0;
    }
    if (State->LastCtxValid && State->LastVmid == Vmid)
        Bc250RingCtxClear(State);
}

static __inline BOOLEAN Bc250RingCtxSwitchNeeded(const BC250_VM_FLUSH_RING_STATE* State,
                                                 BOOLEAN GateOn, BOOLEAN Claim,
                                                 ULONGLONG Context, unsigned Vmid,
                                                 ULONGLONG RootPhysical, ULONGLONG ClaimGen)
{
    if (!GateOn || Claim || !State->LastCtxValid || Context == 0 ||
        Vmid == 0 || Vmid >= BC250_VMID_COUNT || RootPhysical == 0 || ClaimGen == 0)
        return TRUE;
    return (State->LastContext == Context && State->LastVmid == Vmid &&
            State->LastRoot == RootPhysical && State->LastClaimGen == ClaimGen) ? FALSE : TRUE;
}

static __inline void Bc250RingCtxRecord(BC250_VM_FLUSH_RING_STATE* State,
                                        ULONGLONG Context, unsigned Vmid,
                                        ULONGLONG RootPhysical, ULONGLONG ClaimGen)
{
    if (Context != 0 && Vmid != 0 && Vmid < BC250_VMID_COUNT && RootPhysical != 0 && ClaimGen != 0) {
        State->LastCtxValid = TRUE;
        State->LastVmid = Vmid;
        State->LastContext = Context;
        State->LastRoot = RootPhysical;
        State->LastClaimGen = ClaimGen;
    } else {
        Bc250RingCtxClear(State);
    }
}

static __inline BOOLEAN Bc250VmFlushNeeded(const BC250_VM_FLUSH_RING_STATE* State,
                                           BOOLEAN GateOn, BOOLEAN Claim, BOOLEAN PagingInFlight,
                                           unsigned Vmid, ULONGLONG RootPhysical, ULONGLONG ClaimGen,
                                           LONG64 PteGen)
{
    if (!GateOn || Claim || PagingInFlight || Vmid == 0 || Vmid >= BC250_VMID_COUNT ||
        RootPhysical == 0 || ClaimGen == 0 || PteGen <= 0)
        return TRUE;
    return (State->Root[Vmid] == RootPhysical && State->ClaimGen[Vmid] == ClaimGen &&
            State->Gen[Vmid] == PteGen) ? FALSE : TRUE;
}

static __inline void Bc250VmFlushRecord(BC250_VM_FLUSH_RING_STATE* State,
                                        BOOLEAN PagingInFlightBefore, BOOLEAN PagingInFlightAfter,
                                        unsigned Vmid, ULONGLONG RootPhysical, ULONGLONG ClaimGen,
                                        LONG64 PteGenBefore, LONG64 PteGenAfter)
{
    if (Vmid == 0 || Vmid >= BC250_VMID_COUNT)
        return;
    if (!PagingInFlightBefore && !PagingInFlightAfter && RootPhysical != 0 && ClaimGen != 0 &&
        PteGenBefore > 0 && PteGenBefore == PteGenAfter) {
        State->Root[Vmid] = RootPhysical;
        State->ClaimGen[Vmid] = ClaimGen;
        State->Gen[Vmid] = PteGenBefore;
    } else {
        State->Root[Vmid] = 0;
        State->ClaimGen[Vmid] = 0;
        State->Gen[Vmid] = 0;
    }
}

/* GFX11 (Phoenix) opt-in per-submit GL2 MEM_SYNC elision gate:
 * Elides the per-submit GL2 cache wipe ONLY when all five invariants hold:
 *   1. EnableVmFlushElide is enabled (GateOn == TRUE).
 *   2. System/GTT leaf PTEs carry hardware GL2 bypass MTYPE_UC (SystemMtypeUcActive == TRUE).
 *   3. No VM flush / TLB invalidation / paging barrier is needed (!VmFlushNeeded).
 *   4. No ring context switch occurred (!CtxSwitchNeeded).
 *   5. The UMD explicitly opted in via BC250_SUBMIT_FLAG_NO_MEM_SYNC (NoMemSyncOptIn == TRUE),
 *      guaranteeing all CPU-written IB1s, semaphores, events, and coherent uploads live in
 *      MTYPE_UC GTT rather than MTYPE_NC VRAM. */
static __inline BOOLEAN Bc250PhxMemSyncElideAllowed(BOOLEAN GateOn,
                                                    BOOLEAN SystemMtypeUcActive,
                                                    BOOLEAN VmFlushNeeded,
                                                    BOOLEAN CtxSwitchNeeded,
                                                    BOOLEAN NoMemSyncOptIn)
{
    return (GateOn && SystemMtypeUcActive && !VmFlushNeeded && !CtxSwitchNeeded && NoMemSyncOptIn)
               ? TRUE
               : FALSE;
}

#endif // BC250_VM_FLUSH_ELIDE_H
