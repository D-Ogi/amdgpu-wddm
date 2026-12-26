/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The paging journal (paging_journal.h): who mapped, unmapped, filled, moved or destroyed what, and when, as
// VidMm's operations reach this driver. Written for the 118/119/151 class of GPU page faults (game-recon
// bsod-151, REPORT-151.md): a job faulted on 65 pages that a paging buffer had touched 0.3 ms earlier, and
// nothing in the dump said which operation, on whose allocation, or why. The ring lives in the image (nonpaged,
// zero-initialized data) so that a kernel dump holds it whole: no pool, no MDL, no register. Kto nie ma w głowie,
// ten ma w nogach (who has no memory walks twice): the journal is the memory, so that the next dump walks once.
#include "bc250kmd.h"
#include "paging_journal.h"
#include "paging_identity.h"

BC250_PAGING_JOURNAL g_PagingJournal;
// Internal per-slot adapter tag parallel to g_PagingJournal.Entry so multi-adapter systems with colliding GPU
// paging-buffer VAs or SubmissionFenceId values never cross-stamp each other, while keeping g_PagingJournal's
// on-wire / dump layout byte-identical (paging_journal.h).
static ULONG_PTR g_PagingJournalAdapter[BC250_PAGING_JOURNAL_ENTRIES];
static KSPIN_LOCK g_PagingJournalLock;
static BOOLEAN g_PagingJournalReady;

void PagingJournalInit(void)
{
    RtlZeroMemory(&g_PagingJournal, sizeof(g_PagingJournal));
    RtlZeroMemory(g_PagingJournalAdapter, sizeof(g_PagingJournalAdapter));
    KeInitializeSpinLock(&g_PagingJournalLock);
    g_PagingJournal.Magic = BC250_PAGING_JOURNAL_MAGIC;
    g_PagingJournal.Version = BC250_PAGING_JOURNAL_VERSION;
    g_PagingJournal.EntryBytes = sizeof(BC250_PAGING_JOURNAL_RECORD);
    g_PagingJournal.Entries = BC250_PAGING_JOURNAL_ENTRIES;
    g_PagingJournalReady = TRUE;
}

// The time is taken inside the lock, so that times rise with record indices (as GuardLog's do). A caller above
// DISPATCH_LEVEL (none today) loses its record rather than the machine.
static void PagingJournalCommit(_In_opt_ const void* Adapter, _In_ const BC250_PAGING_JOURNAL_RECORD* Record)
{
    ULONGLONG index;
    BC250_PAGING_JOURNAL_RECORD* slot;
    KIRQL irql;

    if (!g_PagingJournalReady || KeGetCurrentIrql() > DISPATCH_LEVEL) return;
    KeAcquireSpinLock(&g_PagingJournalLock, &irql);
    index = g_PagingJournal.Next % BC250_PAGING_JOURNAL_ENTRIES;
    slot = &g_PagingJournal.Entry[index];
    *slot = *Record;
    slot->Time = KeQueryInterruptTime();
    g_PagingJournalAdapter[index] = (ULONG_PTR)Adapter;
    g_PagingJournal.Next++;
    KeReleaseSpinLock(&g_PagingJournalLock, irql);
}

// Only a record that a BuildPagingBuffer call wrote into a paging buffer takes a fence and an SDMA sequence
// from a later submission of that buffer. KMD193 made this explicit instead of leaning on "Dma is zero":
// DESTROY now carries the BC2A gem_flags in Dma and GFX_SUBMIT carries a GFX fence and sequence of its own, and
// a stamp walk that mistook either for a paging slice would stop at it and leave the real slice unstamped.
static BOOLEAN PagingJournalBuiltIntoBuffer(ULONG Kind)
{
    return Kind == BC250_PJ_UPDATE_CPU || Kind == BC250_PJ_UPDATE_GPU || Kind == BC250_PJ_VIRTUAL_FILL ||
           Kind == BC250_PJ_VIRTUAL_TRANSFER || Kind == BC250_PJ_FLUSH_TLB || Kind == BC250_PJ_TRANSFER ||
           Kind == BC250_PJ_FILL;
}

// One BuildPagingBuffer slice of an UPDATE_PAGE_TABLE request: its entries [SliceStart, SliceStart + SliceCount).
// Va is what the slice's first entry maps: FirstPteVirtualAddress is the request's first entry (d3dkmddi.h,
// WDDM 2.0), and a level-L entry of this driver's 512-entry tables (BC250_WDDM_PTES_PER_LEVEL) spans
// 4 KiB << (9 * L). Valid counts the Windows Valid bits of the slice; the others zero their entries.
void PagingJournalUpdate(_In_opt_ const void* Adapter, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update,
                         ULONG SliceStart, ULONG SliceCount, ULONGLONG Dma, BOOLEAN Cpu)
{
    BC250_PAGING_JOURNAL_RECORD r;
    ULONG i, valid = 0, span, segments = 0, large = 0;

    if (Update == NULL) return;
    RtlZeroMemory(&r, sizeof(r));
    if (Update->pPageTableEntries != NULL && SliceStart <= Update->NumPageTableEntries &&
        SliceCount <= Update->NumPageTableEntries - SliceStart)
        for (i = 0; i < SliceCount; i++) {
            const DXGK_PTE* pte = &Update->pPageTableEntries[Update->Flags.Repeat ? 0 : SliceStart + i];
            if (!pte->Valid) continue;
            valid++;
            // KMD183: which segments the slice's valid entries point into (DXGK_PTE.Segment, d3dukmdt.h; 0 is
            // system memory). Read from the same entries Valid counts, so it costs no extra pass.
            segments |= BC250_PJ_FLAG_SEGMENT((ULONG)pte->Segment);
            if (pte->LargePage) large = BC250_PJ_FLAG_LARGE;
        }
    span = Update->PageTableLevel < 5 ? 12 + 9 * Update->PageTableLevel : 63;
    r.Kind = Cpu ? BC250_PJ_UPDATE_CPU : BC250_PJ_UPDATE_GPU;
    r.Level = Update->PageTableLevel;
    r.Index = Update->StartIndex + SliceStart;
    r.Count = SliceCount;
    r.Valid = valid;
    r.Flags = (Update->Flags.Repeat ? BC250_PJ_FLAG_REPEAT : 0u) | (Update->Flags.InitialUpdate ? BC250_PJ_FLAG_INITIAL : 0u) |
              (Update->Flags.NotifyEviction ? BC250_PJ_FLAG_EVICTION : 0u) | (Update->Flags.Use64KBPages ? BC250_PJ_FLAG_64KB : 0u) |
              large | segments;
    r.Va = Update->FirstPteVirtualAddress + ((ULONGLONG)SliceStart << span);
    r.Allocation = (ULONGLONG)(ULONG_PTR)Update->hAllocation;
    r.Offset = Update->AllocationOffsetInBytes;
    r.Dma = Dma;
    // KMD193: an unmap carries no hAllocation, so the record used to name nobody at all - which is exactly the
    // record 245 needed (seq 604862 unmapped the faulting page). hProcess is VidMm's own handle for the
    // process whose address space this slice belongs to; the flag says the word is not an allocation handle.
    Bc250PjUpdateProcess(&r, (ULONGLONG)(ULONG_PTR)Update->hProcess);
    PagingJournalCommit(Adapter, &r);
}

// Every other kind: a virtual fill or transfer (Va is the destination or source address, Bytes what the build
// moved), a physical one (Va 0), a TLB flush (only its position in the paging buffer) or DestroyAllocation
// (Va the UMD's requested address, Bytes the allocation's size). Failure is 0, or the status of a build that
// failed after it wrote Bytes: the record keeps that prefix, takes BC250_PJ_FLAG_FAILED and the status in Index,
// and no submission stamps it (BD-235: the fill that stopped after 2528 pages).
void PagingJournalNote(_In_opt_ const void* Adapter, ULONG Kind, ULONGLONG Va, _In_opt_ HANDLE Allocation,
                       ULONGLONG Bytes, ULONGLONG Dma, ULONG Flags, ULONG Failure)
{
    BC250_PAGING_JOURNAL_RECORD r;

    RtlZeroMemory(&r, sizeof(r));
    r.Kind = Kind;
    r.Flags = Flags;
    r.Va = Va;
    r.Allocation = (ULONGLONG)(ULONG_PTR)Allocation;
    r.Offset = Bytes;
    r.Dma = Dma;
    if (Failure != 0) {
        r.Flags |= BC250_PJ_FLAG_FAILED;
        r.Index = Failure;
    }
    PagingJournalCommit(Adapter, &r);
}

// DestroyAllocation, with the identity 245 needed and did not have: who called the destroy (a System worker
// means VidMm deferred it; the application's own submit thread means the UMD released the memory itself), and
// what CreateAllocation had kept about the allocation. Flags, Va and Bytes are PagingJournalNote's.
void PagingJournalDestroy(_In_opt_ const void* Adapter, ULONGLONG Va, _In_opt_ HANDLE Allocation, ULONGLONG Bytes,
                          ULONG Flags, ULONG Creator, ULONG BlobVersion, ULONGLONG GemFlags)
{
    BC250_PAGING_JOURNAL_RECORD r;

    RtlZeroMemory(&r, sizeof(r));
    r.Kind = BC250_PJ_DESTROY_ALLOCATION;
    r.Flags = Flags;
    r.Va = Va;
    r.Allocation = (ULONGLONG)(ULONG_PTR)Allocation;
    r.Offset = Bytes;
    Bc250PjDestroyIdentity(&r, HandleToULong(PsGetCurrentProcessId()), HandleToULong(PsGetCurrentThreadId()),
                           Creator, BlobVersion, GemFlags);
    PagingJournalCommit(Adapter, &r);
}

// One record per GFX IB that reached the ring (gfx.c SubmitIbsLocked, PASSIVE_LEVEL under GartLock). At a game's
// submission rate this is the journal's busiest writer by far.
void PagingJournalGfxSubmit(_In_opt_ const void* Adapter, ULONG Seq, ULONG Fence, ULONGLONG Ib1, ULONGLONG Root,
                            ULONGLONG Context, ULONG Node, ULONG Process, ULONG ContextFlags, ULONG Vmid)
{
    BC250_PAGING_JOURNAL_RECORD r;

    RtlZeroMemory(&r, sizeof(r));
    Bc250PjGfxSubmit(&r, Seq, Fence, Ib1, Root, Context, Node, Process, ContextFlags, Vmid);
    PagingJournalCommit(Adapter, &r);
}

// The OS submits the paging buffer the records were built into: DmaStart/DmaBytes is that submission's GPU
// range (SubmitCommand's DmaBufferVirtualAddress and DmaBufferSize), Fence its SubmissionFenceId. Records built
// into the range for this Adapter and not yet claimed take it. The walk runs backwards and stops at the first
// claimed record of the same Adapter and range, which is the previous submission of a reused buffer. A record
// of a failed build (BC250_PJ_FLAG_FAILED) is never claimed: the OS submitted none of its words, and before
// BD-235 Q3a the next submission of the same range took it, so a dump showed a prefix that never ran as submitted
// with that fence. The walk passes it and goes on, because records built before it can still be unclaimed.
void PagingJournalStampFence(_In_opt_ const void* Adapter, ULONGLONG DmaStart, ULONG DmaBytes, ULONG Fence)
{
    ULONGLONG n, live;
    KIRQL irql;

    if (!g_PagingJournalReady || KeGetCurrentIrql() > DISPATCH_LEVEL || Adapter == NULL || DmaBytes == 0 || Fence == 0)
        return;
    KeAcquireSpinLock(&g_PagingJournalLock, &irql);
    live = g_PagingJournal.Next < BC250_PAGING_JOURNAL_ENTRIES ? g_PagingJournal.Next : BC250_PAGING_JOURNAL_ENTRIES;
    for (n = 0; n < live; n++) {
        ULONGLONG index = (g_PagingJournal.Next - 1 - n) % BC250_PAGING_JOURNAL_ENTRIES;
        BC250_PAGING_JOURNAL_RECORD* r = &g_PagingJournal.Entry[index];
        if (g_PagingJournalAdapter[index] != (ULONG_PTR)Adapter) continue;
        if (!PagingJournalBuiltIntoBuffer(r->Kind)) continue;
        if (r->Flags & BC250_PJ_FLAG_FAILED) continue;
        if (r->Dma == 0 || r->Dma < DmaStart || r->Dma - DmaStart >= DmaBytes) continue;
        if (r->Fence != 0) break;
        r->Fence = Fence;
    }
    KeReleaseSpinLock(&g_PagingJournalLock, irql);
}

// The paging submit gave the buffer that carries Fence on this Adapter its SDMA sequence (GfxSubmitPaging,
// under wddm->Lock at DISPATCH_LEVEL). Same walk, which also passes a failed build's record; a resubmission of
// a preempted packet keeps the first sequence recorded.
void PagingJournalStampSeq(_In_opt_ const void* Adapter, ULONG Fence, ULONG Seq)
{
    ULONGLONG n, live;
    KIRQL irql;

    if (!g_PagingJournalReady || KeGetCurrentIrql() > DISPATCH_LEVEL || Adapter == NULL || Fence == 0 || Seq == 0)
        return;
    KeAcquireSpinLock(&g_PagingJournalLock, &irql);
    live = g_PagingJournal.Next < BC250_PAGING_JOURNAL_ENTRIES ? g_PagingJournal.Next : BC250_PAGING_JOURNAL_ENTRIES;
    for (n = 0; n < live; n++) {
        ULONGLONG index = (g_PagingJournal.Next - 1 - n) % BC250_PAGING_JOURNAL_ENTRIES;
        BC250_PAGING_JOURNAL_RECORD* r = &g_PagingJournal.Entry[index];
        if (g_PagingJournalAdapter[index] != (ULONG_PTR)Adapter) continue;
        if (!PagingJournalBuiltIntoBuffer(r->Kind)) continue;
        if (r->Flags & BC250_PJ_FLAG_FAILED) continue;
        if (r->Fence != Fence) continue;
        if (r->Seq != 0) break;
        r->Seq = Seq;
    }
    KeReleaseSpinLock(&g_PagingJournalLock, irql);
}

// Records from index From on, at most Max, into the caller's nonpaged page (the copy runs under the spin lock).
// Lost says how many of the requested records the ring had already overwritten; Next is the index to ask for
// next and Total the records written so far.
ULONG PagingJournalRead(ULONGLONG From, _Out_writes_to_(Max, return) BC250_PAGING_JOURNAL_RECORD* Page, ULONG Max,
                        _Out_ ULONGLONG* Next, _Out_ ULONGLONG* Total, _Out_ ULONGLONG* Lost)
{
    ULONGLONG total, oldest, from;
    ULONG count = 0;
    KIRQL irql;

    *Next = From;
    *Total = 0;
    *Lost = 0;
    if (!g_PagingJournalReady || Page == NULL || Max == 0) return 0;
    KeAcquireSpinLock(&g_PagingJournalLock, &irql);
    total = g_PagingJournal.Next;
    oldest = total > BC250_PAGING_JOURNAL_ENTRIES ? total - BC250_PAGING_JOURNAL_ENTRIES : 0;
    *Lost = From < oldest ? oldest - From : 0;
    from = From < oldest ? oldest : From;
    if (from > total) from = total;
    while (count < Max && from + count < total) {
        Page[count] = g_PagingJournal.Entry[(from + count) % BC250_PAGING_JOURNAL_ENTRIES];
        count++;
    }
    *Next = from + count;
    *Total = total;
    KeReleaseSpinLock(&g_PagingJournalLock, irql);
    return count;
}

// Clear an adapter's per-slot tag on stop/remove so a restarted or re-added BC250_DEVICE at the same pool address
// cannot stamp stale pre-stop records. The ring records themselves remain intact for dumps and live reads.
void PagingJournalDetachAdapter(_In_opt_ const void* Adapter)
{
    ULONG i;
    KIRQL irql;

    if (!g_PagingJournalReady || KeGetCurrentIrql() > DISPATCH_LEVEL || Adapter == NULL) return;
    KeAcquireSpinLock(&g_PagingJournalLock, &irql);
    for (i = 0; i < BC250_PAGING_JOURNAL_ENTRIES; i++) {
        if (g_PagingJournalAdapter[i] == (ULONG_PTR)Adapter) g_PagingJournalAdapter[i] = 0;
    }
    KeReleaseSpinLock(&g_PagingJournalLock, irql);
}
