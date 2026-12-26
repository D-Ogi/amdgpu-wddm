/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host test of driver/kmd/vm_flush_elide.h (Perf Wave 2B: per-ring VMID TLB-flush elision).
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

typedef unsigned char BOOLEAN;
typedef unsigned long ULONG;
typedef unsigned short USHORT;
typedef unsigned long long ULONGLONG;
typedef long long LONG64;
#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

#include "../vm_flush_elide.h"

static unsigned g_checks = 0;
static unsigned g_failures = 0;

static void check(int cond, const char* msg)
{
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL: %s\n", msg);
    }
}

int main(void)
{
    BC250_VM_FLUSH_RING_STATE gfx, compute;
    const ULONGLONG rootA = 0x100000000ULL;
    const ULONGLONG rootB = 0x200000000ULL;

    Bc250VmFlushRingReset(&gfx);
    Bc250VmFlushRingReset(&compute);

    /* 1. Fresh state always requires flush. */
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 1, 10) == TRUE, "fresh state requires flush");

    /* 2. Record clean flush -> subsequent reuse with same (vmid, root, claimGen, gen) elides. */
    Bc250VmFlushRecord(&gfx, FALSE, FALSE, 3, rootA, 1, 10, 10);
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 1, 10) == FALSE, "same vmid/root/claimGen/gen elides");

    /* 3. Compute ring is tracked independently from GFX ring. */
    check(Bc250VmFlushNeeded(&compute, TRUE, FALSE, FALSE, 3, rootA, 1, 10) == TRUE, "compute ring still needs own flush");
    Bc250VmFlushRecord(&compute, FALSE, FALSE, 3, rootA, 1, 10, 10);
    check(Bc250VmFlushNeeded(&compute, TRUE, FALSE, FALSE, 3, rootA, 1, 10) == FALSE, "compute ring elides after own flush");

    /* 4. Gate off (EnableVmFlushElide=0) forces unconditional flush. */
    check(Bc250VmFlushNeeded(&gfx, FALSE, FALSE, FALSE, 3, rootA, 1, 10) == TRUE, "gate off disables elision");

    /* 5. VMID 0, out-of-range VMID, zero root, zero claimGen, or non-positive gen always flush. */
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 0, rootA, 1, 10) == TRUE, "VMID 0 never elides");
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, BC250_VMID_COUNT, rootA, 1, 10) == TRUE, "OOB VMID never elides");
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, 0, 1, 10) == TRUE, "zero root never elides");
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 0, 10) == TRUE, "zero claimGen never elides");
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 1, 0) == TRUE, "gen 0 never elides");
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 1, -1) == TRUE, "negative gen never elides");

    /* 6. Claim always flushes; cross-ring ClaimGen bump prevents A->B->A ABA without touching other ring state. */
    check(Bc250VmFlushNeeded(&gfx, TRUE, TRUE, FALSE, 3, rootA, 1, 10) == TRUE, "claim always forces flush");
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 3, 10) == TRUE, "cross-ring ClaimGen bump forces flush");
    check(Bc250VmFlushNeeded(&compute, TRUE, FALSE, FALSE, 3, rootA, 3, 10) == TRUE, "compute ClaimGen bump forces flush");
    Bc250VmFlushClearVmid(&gfx, 3);
    Bc250VmFlushClearVmid(&compute, 3);
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 1, 10) == TRUE, "cleared gfx VMID requires flush");
    check(Bc250VmFlushNeeded(&compute, TRUE, FALSE, FALSE, 3, rootA, 1, 10) == TRUE, "cleared compute VMID requires flush");

    /* 7. Different root at same VMID requires flush. */
    Bc250VmFlushRecord(&gfx, FALSE, FALSE, 3, rootA, 2, 10, 10);
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootB, 2, 10) == TRUE, "different root requires flush");

    /* 8. Any PteGen bump forces flush. */
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 2, 11) == TRUE, "PteGen bump requires flush");

    /* 9. Paging in flight forces flush and refuses to latch clean state. */
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, TRUE, 3, rootA, 2, 10) == TRUE, "paging in flight forces flush");
    Bc250VmFlushRecord(&gfx, TRUE, FALSE, 3, rootA, 2, 11, 11);
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 2, 11) == TRUE, "record with pagingBefore does not latch");
    Bc250VmFlushRecord(&gfx, FALSE, TRUE, 3, rootA, 2, 11, 11);
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 2, 11) == TRUE, "record with pagingAfter does not latch");

    /* 10. Concurrent PteGen bump during submit refuses to latch clean state. */
    Bc250VmFlushRecord(&gfx, FALSE, FALSE, 3, rootA, 2, 11, 12);
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 2, 11) == TRUE, "concurrent gen change does not latch old gen");
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 2, 12) == TRUE, "concurrent gen change does not latch new gen");

    /* 11. Ring reset clears all VMIDs. */
    Bc250VmFlushRecord(&gfx, FALSE, FALSE, 3, rootA, 2, 12, 12);
    Bc250VmFlushRecord(&gfx, FALSE, FALSE, 4, rootB, 2, 12, 12);
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 2, 12) == FALSE, "vmid 3 elides before reset");
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 4, rootB, 2, 12) == FALSE, "vmid 4 elides before reset");
    Bc250VmFlushRingReset(&gfx);
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 2, 12) == TRUE, "vmid 3 flushes after ring reset");
    check(Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 4, rootB, 2, 12) == TRUE, "vmid 4 flushes after ring reset");

    // Wave 7A: GFX context-switch tracking for CONTEXT_CONTROL reload elision.
    {
        const ULONGLONG ctxA = 0xFFFFF80010001000ull;
        const ULONGLONG ctxB = 0xFFFFF80020002000ull;
        Bc250VmFlushRingReset(&gfx);
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 3, rootA, 1) == TRUE, "ctx: initial submit needs switch");
        Bc250RingCtxRecord(&gfx, ctxA, 3, rootA, 1);
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 3, rootA, 1) == FALSE, "ctx: consecutive same ctx/vmid/root elides reload");
        check(Bc250RingCtxSwitchNeeded(&gfx, FALSE, FALSE, ctxA, 3, rootA, 1) == TRUE, "ctx: gate off forces switch");
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, TRUE, ctxA, 3, rootA, 1) == TRUE, "ctx: VMID claim forces switch");
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxB, 3, rootA, 1) == TRUE, "ctx: different context forces switch");
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 4, rootA, 1) == TRUE, "ctx: different VMID forces switch");
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 3, rootB, 1) == TRUE, "ctx: different root forces switch");
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 3, rootA, 2) == TRUE, "ctx: different claimGen forces switch");
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, 0, 3, rootA, 1) == TRUE, "ctx: zero context forces switch");
        Bc250VmFlushClearVmid(&gfx, 4);
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 3, rootA, 1) == FALSE, "ctx: clearing unrelated VMID keeps ctxA");
        Bc250VmFlushClearVmid(&gfx, 3);
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 3, rootA, 1) == TRUE, "ctx: clearing last VMID invalidates ctxA");
        Bc250RingCtxRecord(&gfx, ctxA, 3, rootA, 1);
        Bc250VmFlushRingReset(&gfx);
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 3, rootA, 1) == TRUE, "ctx: ring reset invalidates ctxA");

        /* Compute ring context tracking (independent from GFX, triggers PIPELINE_SYNC on cross-context in same VMID). */
        Bc250VmFlushRingReset(&gfx);
        Bc250VmFlushRingReset(&compute);
        Bc250RingCtxRecord(&gfx, ctxA, 3, rootA, 1);
        check(Bc250RingCtxSwitchNeeded(&compute, TRUE, FALSE, ctxA, 3, rootA, 1) == TRUE, "compute ctx: initial submit needs pipeline sync");
        Bc250RingCtxRecord(&compute, ctxA, 3, rootA, 1);
        check(Bc250RingCtxSwitchNeeded(&compute, TRUE, FALSE, ctxA, 3, rootA, 1) == FALSE, "compute ctx: same ctx/vmid/root elides pipeline sync");
        check(Bc250RingCtxSwitchNeeded(&compute, TRUE, FALSE, ctxB, 3, rootA, 1) == TRUE, "compute ctx: different ctx in same VMID forces pipeline sync");
        Bc250RingCtxClear(&compute);
        check(Bc250RingCtxSwitchNeeded(&compute, TRUE, FALSE, ctxA, 3, rootA, 1) == TRUE, "compute ctx: clear forces pipeline sync");
        check(Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 3, rootA, 1) == FALSE, "compute ctx: clear does not touch gfx ctx state");

        /* Wave 3 Phoenix opt-in GL2 MEM_SYNC elision (BC250_SUBMIT_FLAG_NO_MEM_SYNC). */
        {
            BOOLEAN vmFlush, ctxSw;
            Bc250VmFlushRingReset(&gfx);
            Bc250VmFlushRingReset(&compute);

            /* Direct truth-table checks on Bc250PhxMemSyncElideAllowed. */
            check(Bc250PhxMemSyncElideAllowed(TRUE,  TRUE,  FALSE, FALSE, TRUE)  == TRUE,  "mem_sync: elides when gate+uc+same_vmid+same_ctx+optin");
            check(Bc250PhxMemSyncElideAllowed(TRUE,  TRUE,  FALSE, FALSE, FALSE) == FALSE, "mem_sync: clear flag keeps MEM_SYNC");
            check(Bc250PhxMemSyncElideAllowed(FALSE, TRUE,  FALSE, FALSE, TRUE)  == FALSE, "mem_sync: gate off forces MEM_SYNC");
            check(Bc250PhxMemSyncElideAllowed(TRUE,  FALSE, FALSE, FALSE, TRUE)  == FALSE, "mem_sync: SystemMtypeUcActive off forces MEM_SYNC");
            check(Bc250PhxMemSyncElideAllowed(TRUE,  TRUE,  TRUE,  FALSE, TRUE)  == FALSE, "mem_sync: vmFlushNeeded forces MEM_SYNC");
            check(Bc250PhxMemSyncElideAllowed(TRUE,  TRUE,  FALSE, TRUE,  TRUE)  == FALSE, "mem_sync: ctxSwitchNeeded forces MEM_SYNC");
            check(Bc250PhxMemSyncElideAllowed(TRUE,  TRUE,  TRUE,  TRUE,  TRUE)  == FALSE, "mem_sync: vmFlush+ctxSwitch forces MEM_SYNC");

            /* Integrated ring sequence: first GFX submit forces MEM_SYNC, second same-ctx opt-in elides,
             * opt-in clear keeps MEM_SYNC, cross-context or cross-VMID forces MEM_SYNC. */
            vmFlush = Bc250VmFlushNeeded(&gfx, TRUE, TRUE, FALSE, 3, rootA, 1, 10);
            ctxSw = Bc250RingCtxSwitchNeeded(&gfx, TRUE, TRUE, ctxA, 3, rootA, 1);
            check(Bc250PhxMemSyncElideAllowed(TRUE, TRUE, vmFlush, ctxSw, TRUE) == FALSE, "mem_sync gfx: initial VMID claim forces MEM_SYNC");
            Bc250VmFlushRecord(&gfx, FALSE, FALSE, 3, rootA, 1, 10, 10);
            Bc250RingCtxRecord(&gfx, ctxA, 3, rootA, 1);

            vmFlush = Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 1, 10);
            ctxSw = Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 3, rootA, 1);
            check(Bc250PhxMemSyncElideAllowed(TRUE, TRUE, vmFlush, ctxSw, TRUE) == TRUE, "mem_sync gfx: consecutive same ctx/vmid with opt-in elides");
            check(Bc250PhxMemSyncElideAllowed(TRUE, TRUE, vmFlush, ctxSw, FALSE) == FALSE, "mem_sync gfx: consecutive same ctx/vmid without opt-in keeps MEM_SYNC");

            /* Cross-context in same VMID forces MEM_SYNC even with opt-in set. */
            vmFlush = Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 1, 10);
            ctxSw = Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxB, 3, rootA, 1);
            check(Bc250PhxMemSyncElideAllowed(TRUE, TRUE, vmFlush, ctxSw, TRUE) == FALSE, "mem_sync gfx: cross-context forces MEM_SYNC");

            /* Cross-VMID (different VMID/root) forces MEM_SYNC even with opt-in set. */
            vmFlush = Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 4, rootB, 2, 10);
            ctxSw = Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 4, rootB, 2);
            check(Bc250PhxMemSyncElideAllowed(TRUE, TRUE, vmFlush, ctxSw, TRUE) == FALSE, "mem_sync gfx: cross-VMID forces MEM_SYNC");

            /* PTE generation bump forces MEM_SYNC even with opt-in set. */
            vmFlush = Bc250VmFlushNeeded(&gfx, TRUE, FALSE, FALSE, 3, rootA, 1, 11);
            ctxSw = Bc250RingCtxSwitchNeeded(&gfx, TRUE, FALSE, ctxA, 3, rootA, 1);
            check(Bc250PhxMemSyncElideAllowed(TRUE, TRUE, vmFlush, ctxSw, TRUE) == FALSE, "mem_sync gfx: PteGen bump forces MEM_SYNC");

            /* Compute/ACE gang submit ring follows the exact same opt-in rule independently. */
            vmFlush = Bc250VmFlushNeeded(&compute, TRUE, FALSE, FALSE, 3, rootA, 1, 10);
            ctxSw = Bc250RingCtxSwitchNeeded(&compute, TRUE, FALSE, ctxA, 3, rootA, 1);
            check(Bc250PhxMemSyncElideAllowed(TRUE, TRUE, vmFlush, ctxSw, TRUE) == FALSE, "mem_sync compute: first submit forces MEM_SYNC");
            Bc250VmFlushRecord(&compute, FALSE, FALSE, 3, rootA, 1, 10, 10);
            Bc250RingCtxRecord(&compute, ctxA, 3, rootA, 1);
            vmFlush = Bc250VmFlushNeeded(&compute, TRUE, FALSE, FALSE, 3, rootA, 1, 10);
            ctxSw = Bc250RingCtxSwitchNeeded(&compute, TRUE, FALSE, ctxA, 3, rootA, 1);
            check(Bc250PhxMemSyncElideAllowed(TRUE, TRUE, vmFlush, ctxSw, TRUE) == TRUE, "mem_sync compute: consecutive same ctx/vmid with opt-in elides");
            check(Bc250PhxMemSyncElideAllowed(TRUE, TRUE, vmFlush, ctxSw, FALSE) == FALSE, "mem_sync compute: consecutive without opt-in keeps MEM_SYNC");
        }
    }

    printf("vm_flush_elide_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
