/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* guard_keep_prune.h - which of the kept log ring files in the shared Logs directory may stay (guard.c GuardLogKeep).
 *
 * KeepLog writes the ring into a file, and until 0.7.216.10 every call of GuardLogKeep made a new one. A start with
 * the tracing gates open calls it about fifteen times (startup.c at each stage, gfx.c at each CP step and RLC
 * boundary, gpumem.c at the bootstrap TLB), so one start left fifteen files holding the same early lines, and
 * nothing ever removed one: unit A had 11993 files and 134 MB after a fortnight. The driver now writes one file per
 * start and one per stop, appending each checkpoint to the file of its episode, and keeps at most the newest
 * BC250_KEEP_FILES of them.
 *
 * The selection is here, as pure integer and character work, because the kernel half of it (ZwQueryDirectoryFile,
 * ZwDeleteFile in a PnP start) is the half a host test cannot drive. Offer every name in the directory, in any
 * order, and the table holds the BC250_KEEP_FILES largest. Bc250KeepPruneLimit then names the oldest file that may
 * stay, and Bc250KeepPruneGoes answers for each name whether it is older than that - which is the second pass over
 * the directory.
 *
 * Ordinal comparison of the name is comparison by time, because the name is
 * ring-<YYYYMMDD>-<HHMMSS>-<mmm>[-<label>].log: a constant prefix, then the UTC time in fixed-width fields, and
 * only then anything of variable length. Two files of the same millisecond are ordered by their label, which is
 * arbitrary but stable, and one of them is kept over the other. The files of a driver before 0.7.216.10 carry no
 * label and sort by the same rule.
 *
 * Nothing here allocates, and the table is 25 KB: guard.c keeps it in paged pool for the length of one prune, never
 * on the stack. PASSIVE_LEVEL in the caller, for the file work; this header itself needs no IRQL at all.
 */
#ifndef BC250_GUARD_KEEP_PRUNE_H
#define BC250_GUARD_KEEP_PRUNE_H

#define BC250_KEEP_FILES 200u           /* kept ring files; older ones go */
#define BC250_KEEP_NAME 64u             /* wide characters per name, the terminator included */
#define BC250_KEEP_PREFIX L"ring-"
#define BC250_KEEP_SUFFIX L".log"
#define BC250_KEEP_PATTERN L"ring-*.log"        /* the same two, as the file system's search pattern */

typedef struct _BC250_KEEP_PRUNE {
    wchar_t Newest[BC250_KEEP_FILES][BC250_KEEP_NAME];  /* fixed slots; ring in Mode 0, min-heap slots in Mode 1 */
    unsigned short Heap[BC250_KEEP_FILES];              /* binary min-heap of slot indices when Mode == 1 */
    unsigned short Head;                                /* oldest slot index when Mode == 0 (ascending ring) */
    unsigned char Mode;                                 /* 0 = O(1) ascending ring, 1 = O(log K) index min-heap */
    unsigned Count;                                     /* names the table holds */
    unsigned Offered;                                   /* ring files offered to it */
    unsigned Ignored;                                   /* names that are not ring files of ours, or are too long */
} BC250_KEEP_PRUNE;

/* Ordinal, case sensitive, on the characters a file system gives us. No CRT: this header is included by the driver
 * and by its host test, and the driver links none. */
static __inline int Bc250KeepCompare(const wchar_t* a, const wchar_t* b)
{
    while (*a != 0 && *a == *b) { ++a; ++b; }
    return (*a < *b) ? -1 : ((*a > *b) ? 1 : 0);
}

static __inline int Bc250KeepStarts(const wchar_t* name, const wchar_t* prefix)
{
    while (*prefix != 0) { if (*name != *prefix) return 0; ++name; ++prefix; }
    return 1;
}

/* A kept ring file of ours: ring-....log, short enough to hold. Length is in characters, without a terminator. */
static __inline int Bc250KeepIsRing(const wchar_t* name, unsigned length)
{
    static const wchar_t suffix[] = BC250_KEEP_SUFFIX;
    unsigned tail = (unsigned)(sizeof(suffix) / sizeof(suffix[0]) - 1u);
    unsigned i;

    if (length == 0 || length >= BC250_KEEP_NAME) return 0;
    if (length <= tail) return 0;
    if (!Bc250KeepStarts(name, BC250_KEEP_PREFIX)) return 0;
    for (i = 0; i < tail; ++i) if (name[length - tail + i] != suffix[i]) return 0;
    return 1;
}

static __inline int Bc250KeepCompareLen(const wchar_t* a, unsigned alen, const wchar_t* b)
{
    unsigned i = 0u;
    wchar_t ca, cb;
    while (i < alen && a[i] != 0 && b[i] != 0 && a[i] == b[i]) ++i;
    ca = (i < alen) ? a[i] : 0;
    cb = b[i];
    return (ca < cb) ? -1 : ((ca > cb) ? 1 : 0);
}

static __inline void Bc250KeepCopyName(wchar_t* dst, const wchar_t* src, unsigned length)
{
    unsigned i;
    for (i = 0; i < length; ++i) dst[i] = src[i];
    dst[length] = 0;
}

static __inline void Bc250KeepSiftUp(BC250_KEEP_PRUNE* table, unsigned idx)
{
    unsigned short moved = table->Heap[idx];
    while (idx > 0u) {
        unsigned parent = (idx - 1u) >> 1;
        unsigned short pslot = table->Heap[parent];
        if (Bc250KeepCompare(table->Newest[pslot], table->Newest[moved]) <= 0) break;
        table->Heap[idx] = pslot;
        idx = parent;
    }
    table->Heap[idx] = moved;
}

static __inline void Bc250KeepSiftDown(BC250_KEEP_PRUNE* table, unsigned idx)
{
    unsigned count = table->Count;
    unsigned short moved = table->Heap[idx];
    for (;;) {
        unsigned left = (idx << 1) + 1u;
        unsigned best = left;
        if (left >= count) break;
        if (left + 1u < count &&
            Bc250KeepCompare(table->Newest[table->Heap[left + 1u]], table->Newest[table->Heap[left]]) < 0) {
            best = left + 1u;
        }
        if (Bc250KeepCompare(table->Newest[moved], table->Newest[table->Heap[best]]) <= 0) break;
        table->Heap[idx] = table->Heap[best];
        idx = best;
    }
    table->Heap[idx] = moved;
}

/* Convert an ascending ring (Mode 0) into a valid min-heap (Mode 1) in O(Count): sorted ascending order already
 * satisfies every parent <= child heap invariant without sifting. */
static __inline void Bc250KeepPromoteToHeap(BC250_KEEP_PRUNE* table)
{
    unsigned i;
    unsigned head = table->Head;
    unsigned count = table->Count;
    for (i = 0; i < count; ++i) {
        unsigned slot = head + i;
        if (slot >= BC250_KEEP_FILES) slot -= BC250_KEEP_FILES;
        table->Heap[i] = (unsigned short)slot;
    }
    table->Mode = 1u;
}

static __inline void Bc250KeepPruneBegin(BC250_KEEP_PRUNE* table)
{
    table->Count = 0;
    table->Offered = 0;
    table->Ignored = 0;
    table->Head = 0;
    table->Mode = 0;
    table->Heap[0] = 0;
    table->Newest[0][0] = 0;
}

/* Mode 0 fast path: monotonic ascending enumeration (the normal NTFS B-tree order) runs in O(1) with zero sifts.
 * Returns 1 when handled in Mode 0, or 0 after promoting the ring to Mode 1 (index min-heap). */
static __inline int Bc250KeepOfferRing(BC250_KEEP_PRUNE* table, const wchar_t* name, unsigned length)
{
    unsigned last;
    unsigned short slot;

    if (table->Count == 0u) {
        Bc250KeepCopyName(table->Newest[0], name, length);
        table->Head = 0u;
        table->Count = 1u;
        return 1;
    }
    last = table->Head + table->Count - 1u;
    if (last >= BC250_KEEP_FILES) last -= BC250_KEEP_FILES;
    if (Bc250KeepCompareLen(name, length, table->Newest[last]) < 0) {
        Bc250KeepPromoteToHeap(table);
        return 0;
    }
    if (table->Count < BC250_KEEP_FILES) {
        slot = (unsigned short)table->Count;
        Bc250KeepCopyName(table->Newest[slot], name, length);
        table->Count++;
    } else {
        slot = table->Head;
        Bc250KeepCopyName(table->Newest[slot], name, length);
        table->Head = (unsigned short)((slot + 1u == BC250_KEEP_FILES) ? 0u : (slot + 1u));
    }
    return 1;
}

/* One directory entry. Returns 1 when it was counted as a ring file of ours, 0 when it was ignored. The name need
 * not be terminated: Length says how long it is. */
static __inline int Bc250KeepPruneOffer(BC250_KEEP_PRUNE* table, const wchar_t* name, unsigned length)
{
    unsigned short slot;
    unsigned short oldest;

    if (!Bc250KeepIsRing(name, length)) { table->Ignored++; return 0; }
    table->Offered++;

    /* The table is full and this name is not newer than the oldest it holds: nothing to do. */
    oldest = table->Mode ? table->Heap[0] : table->Head;
    if (table->Count == BC250_KEEP_FILES && Bc250KeepCompareLen(name, length, table->Newest[oldest]) <= 0) return 1;

    if (!table->Mode && Bc250KeepOfferRing(table, name, length)) return 1;

    if (table->Count < BC250_KEEP_FILES) {
        slot = (unsigned short)table->Count;
        Bc250KeepCopyName(table->Newest[slot], name, length);
        table->Heap[table->Count] = slot;
        table->Count++;
        Bc250KeepSiftUp(table, table->Count - 1u);
        return 1;
    }
    /* Replace the oldest kept slot in place and restore the min-heap in O(log K) index swaps. */
    slot = table->Heap[0];
    Bc250KeepCopyName(table->Newest[slot], name, length);
    Bc250KeepSiftDown(table, 0u);
    return 1;
}

/* The oldest name that may stay, or NULL when every offered file may stay. */
static __inline const wchar_t* Bc250KeepPruneLimit(const BC250_KEEP_PRUNE* table)
{
    if (table->Offered <= BC250_KEEP_FILES) return 0;
    return table->Mode ? table->Newest[table->Heap[0]] : table->Newest[table->Head];
}

/* How many files the second pass has to remove. */
static __inline unsigned Bc250KeepPruneGoing(const BC250_KEEP_PRUNE* table)
{
    return (table->Offered > BC250_KEEP_FILES) ? table->Offered - BC250_KEEP_FILES : 0u;
}

/* Does this directory entry go? Only a ring file of ours, and only one older than the limit. */
static __inline int Bc250KeepPruneGoes(const BC250_KEEP_PRUNE* table, const wchar_t* name, unsigned length)
{
    const wchar_t* limit = Bc250KeepPruneLimit(table);

    if (limit == 0) return 0;
    if (!Bc250KeepIsRing(name, length)) return 0;
    return Bc250KeepCompareLen(name, length, limit) < 0;
}

#endif /* BC250_GUARD_KEEP_PRUNE_H */
