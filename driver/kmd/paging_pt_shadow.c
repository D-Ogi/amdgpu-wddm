/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "paging_pt_shadow.h"

static int ValidTable(PAGING_PT_U64 Physical)
{
    return (Physical & 4095u)==0 && Physical<=0xfffffffff000ull;
}

// No deletions. An empty slot ends the search. Limit extra probes across a whole fill.
static PAGING_PT_SHADOW_SLOT* Probe(const PAGING_PT_SHADOW* State, PAGING_PT_U64 Physical,
                                    unsigned* CollisionsLeft)
{
    unsigned capacity = State->Capacity;
    unsigned index = (unsigned)((Physical >> 12) % capacity);
    for (;;) {
        PAGING_PT_SHADOW_SLOT* slot = &State->Slots[index];
        if (!slot->Occupied || slot->Physical == Physical) return slot;
        if (!*CollisionsLeft) return 0;
        --*CollisionsLeft;
        if (++index == capacity) index = 0;
    }
}

static PAGING_PT_SHADOW_SLOT* Find(const PAGING_PT_SHADOW* State, PAGING_PT_U64 Physical)
{
    unsigned left;
    if (!State || !State->Slots || !State->Capacity) return 0;
    left = State->Capacity - 1u;
    return Probe(State, Physical, &left);
}

int PagingPtShadowInit(PAGING_PT_SHADOW* State, PAGING_PT_SHADOW_SLOT* Slots, unsigned Capacity)
{
    unsigned i,j;
    if (!State || !Slots || !Capacity) return PAGING_PT_INVALID;
    State->Slots=Slots;State->Capacity=Capacity;State->Used=0;
    for (i=0;i<Capacity;i++) {
        Slots[i].Occupied=0;Slots[i].Physical=0;
        for (j=0;j<64;j++) Slots[i].Known[j]=0;
        // Entries stay uninitialized until at least one byte is written.
    }
    return PAGING_PT_OK;
}

int PagingPtShadowApply(PAGING_PT_SHADOW* State, PAGING_PT_U64 Physical,
                       unsigned First, unsigned Count, const PAGING_PT_U64* Entries, int Register)
{
    PAGING_PT_SHADOW_SLOT* slot;
    unsigned i;
    if (!State || !State->Slots || !State->Capacity || !ValidTable(Physical) || !Entries ||
        First>=PAGING_PT_ENTRIES || !Count || Count>PAGING_PT_ENTRIES-First)
        return PAGING_PT_INVALID;
    slot=Find(State,Physical);
    if (!slot) return Register ? PAGING_PT_FULL : PAGING_PT_MISSING;
    if (!slot->Occupied) {
        if (!Register) return PAGING_PT_MISSING;
        slot->Physical=Physical;slot->Occupied=1;State->Used++;
    }
    for (i=0;i<Count;i++) {
        unsigned index=First+i;
        slot->Entries[index]=Entries[i];
        slot->Known[index/8]|=255ull<<((index%8)*8);
    }
    return PAGING_PT_OK;
}

const PAGING_PT_SHADOW_SLOT* PagingPtShadowFindTable(const PAGING_PT_SHADOW* State, PAGING_PT_U64 Physical)
{
    PAGING_PT_SHADOW_SLOT* slot;
    if (!State || !State->Slots || !State->Capacity || !ValidTable(Physical)) return 0;
    slot=Find(State,Physical);
    return (slot && slot->Occupied) ? slot : 0;
}

int PagingPtShadowReadSlot(const PAGING_PT_SHADOW_SLOT* Slot, unsigned Index, PAGING_PT_U64* Entry)
{
    if (!Entry) return PAGING_PT_INVALID;
    *Entry=0;
    if (!Slot || !Slot->Occupied || Index>=PAGING_PT_ENTRIES) return PAGING_PT_INVALID;
    if (((Slot->Known[Index/8]>>((Index%8)*8))&255)!=255) return PAGING_PT_MISSING;
    *Entry=Slot->Entries[Index];
    return PAGING_PT_OK;
}

int PagingPtShadowRead(const PAGING_PT_SHADOW* State, PAGING_PT_U64 Physical,
                      unsigned Index, PAGING_PT_U64* Entry)
{
    const PAGING_PT_SHADOW_SLOT* slot;
    if (!Entry) return PAGING_PT_INVALID;
    *Entry=0;
    if (!State || !State->Slots || !State->Capacity || !ValidTable(Physical) || Index>=PAGING_PT_ENTRIES)
        return PAGING_PT_INVALID;
    slot=PagingPtShadowFindTable(State,Physical);
    if (!slot) return PAGING_PT_MISSING;
    return PagingPtShadowReadSlot(slot, Index, Entry);
}

unsigned PagingPtShadowTableCount(PAGING_PT_U64 VirtualBytes, unsigned Levels)
{
    PAGING_PT_U64 pages,total=0;
    unsigned i;
    if (!VirtualBytes || VirtualBytes>(1ull<<48) || !Levels || Levels>4) return 0;
    pages=(VirtualBytes+4095)/4096;
    for(i=0;i<Levels;i++) { pages=(pages+511)/512;total+=pages; }
    if(pages!=1 || total>0xffffffffu)return 0;
    return (unsigned)total;
}

int PagingPtShadowCanApply(const PAGING_PT_SHADOW* State, PAGING_PT_U64 Physical,
                          unsigned First, unsigned Count, int Register)
{
    PAGING_PT_SHADOW_SLOT* slot;
    if(!State || !State->Slots || !State->Capacity || !ValidTable(Physical) ||
       First>=PAGING_PT_ENTRIES || !Count || Count>PAGING_PT_ENTRIES-First)return PAGING_PT_INVALID;
    slot=Find(State,Physical);
    if(!slot)return Register?PAGING_PT_FULL:PAGING_PT_MISSING;
    if(!slot->Occupied && !Register)return PAGING_PT_MISSING;
    return PAGING_PT_OK;
}

static void SetSlotKnownPtes(PAGING_PT_SHADOW_SLOT* Slot, unsigned FirstPte, unsigned EndPte)
{
    unsigned firstWord = FirstPte >> 3;
    unsigned lastWord = (EndPte - 1u) >> 3;
    unsigned headShift = (FirstPte & 7u) * 8u;
    unsigned tailPtes = EndPte & 7u;
    PAGING_PT_U64 tailMask = tailPtes ? ((1ull << (tailPtes * 8u)) - 1ull) : ~0ull;
    unsigned w;
    if (firstWord == lastWord) {
        unsigned count = EndPte - FirstPte;
        PAGING_PT_U64 mask = (count == 8u) ? ~0ull : (((1ull << (count * 8u)) - 1ull) << headShift);
        Slot->Known[firstWord] |= mask;
        return;
    }
    Slot->Known[firstWord] |= ~0ull << headShift;
    for (w = firstWord + 1u; w < lastWord; w++) Slot->Known[w] = ~0ull;
    Slot->Known[lastWord] |= tailMask;
}

static void FillSlotHalfPte(PAGING_PT_SHADOW_SLOT* Slot, unsigned Index,
    unsigned Pattern, int LowHalf)
{
    unsigned shift = (Index & 7u) * 8u;
    PAGING_PT_U64 known = (Slot->Known[Index >> 3] >> shift) & 255ull;
    // Zero initializes storage only. The unwritten half stays unknown.
    PAGING_PT_U64 old = known ? Slot->Entries[Index] : 0ull;
    Slot->Entries[Index] = LowHalf
        ? ((old & 0xffffffff00000000ull) | (PAGING_PT_U64)Pattern)
        : ((old & 0xffffffffull) | ((PAGING_PT_U64)Pattern << 32));
    Slot->Known[Index >> 3] |= (LowHalf ? 15ull : 240ull) << shift;
}

static void FillSlotRange(PAGING_PT_SHADOW_SLOT* Slot, unsigned Begin,
    unsigned Limit, unsigned Pattern)
{
    PAGING_PT_U64 pattern64 = ((PAGING_PT_U64)Pattern << 32) | (PAGING_PT_U64)Pattern;
    unsigned firstPte, endPte, pte;
    if (Begin == 0u && Limit == 4096u) {
        unsigned w;
        for (pte = 0; pte < PAGING_PT_ENTRIES; pte++) Slot->Entries[pte] = pattern64;
        for (w = 0; w < 64u; w++) Slot->Known[w] = ~0ull;
        return;
    }
    if ((Begin & 7u) != 0u) {
        FillSlotHalfPte(Slot, Begin >> 3, Pattern, 0);
        Begin += 4u;
    }
    firstPte = Begin >> 3;
    endPte = Limit >> 3;
    if (firstPte < endPte) {
        for (pte = firstPte; pte < endPte; pte++) Slot->Entries[pte] = pattern64;
        SetSlotKnownPtes(Slot, firstPte, endPte);
    }
    if ((Limit & 7u) != 0u) {
        FillSlotHalfPte(Slot, Limit >> 3, Pattern, 1);
    }
}

static void FillSlotIntersect(PAGING_PT_SHADOW_SLOT* Slot, PAGING_PT_U64 Physical,
    PAGING_PT_U64 End, unsigned Pattern)
{
    unsigned begin = Physical > Slot->Physical ? (unsigned)(Physical - Slot->Physical) : 0u;
    PAGING_PT_U64 span = End - Slot->Physical;
    unsigned limit = span > 4096ull ? 4096u : (unsigned)span;
    FillSlotRange(Slot, begin, limit, Pattern);
}

static void ClearSlotKnownBits(PAGING_PT_SHADOW_SLOT* Slot, unsigned Offset, unsigned Bytes)
{
    unsigned firstWord = Offset >> 6;
    unsigned endBit = Offset + Bytes;
    unsigned lastWord = (endBit - 1u) >> 6;
    unsigned lead = Offset & 63u;
    unsigned tail = endBit & 63u;
    unsigned w;
    if (firstWord == lastWord) {
        PAGING_PT_U64 mask = (Bytes == 64u) ? ~0ull : (((1ull << Bytes) - 1ull) << lead);
        Slot->Known[firstWord] &= ~mask;
        return;
    }
    Slot->Known[firstWord] &= lead ? ((1ull << lead) - 1ull) : 0ull;
    for (w = firstWord + 1u; w < lastWord; w++) Slot->Known[w] = 0ull;
    Slot->Known[lastWord] &= tail ? ~((1ull << tail) - 1ull) : 0ull;
}

static void CopySlotBlock64(const PAGING_PT_SHADOW_SLOT* Source, unsigned SrcWord,
    PAGING_PT_SHADOW_SLOT* Destination, unsigned DstWord)
{
    PAGING_PT_U64 known = Source->Known[SrcWord];
    unsigned sPte = SrcWord << 3;
    unsigned dPte = DstWord << 3;
    unsigned j;
    Destination->Known[DstWord] = known;
    if (known == ~0ull) {
        for (j = 0; j < 8u; j++) Destination->Entries[dPte + j] = Source->Entries[sPte + j];
        return;
    }
    if (!known) return;
    for (j = 0; j < 8u; j++) {
        if ((known >> (j * 8u)) & 255ull) {
            Destination->Entries[dPte + j] = Source->Entries[sPte + j];
        }
    }
}

static void CopySlotBlocks64(const PAGING_PT_SHADOW_SLOT* Source, unsigned SrcWord,
    PAGING_PT_SHADOW_SLOT* Destination, unsigned DstWord, unsigned Words, int Reverse)
{
    unsigned i;
    if (Reverse) {
        for (i = Words; i > 0u; i--) {
            CopySlotBlock64(Source, SrcWord + i - 1u, Destination, DstWord + i - 1u);
        }
        return;
    }
    for (i = 0; i < Words; i++) {
        CopySlotBlock64(Source, SrcWord + i, Destination, DstWord + i);
    }
}

static void CopySlotQwords(const PAGING_PT_SHADOW_SLOT* Source, unsigned SrcFirst,
    PAGING_PT_SHADOW_SLOT* Destination, unsigned DstFirst, unsigned Count, int Reverse)
{
    unsigned i;
    if (((SrcFirst | DstFirst | Count) & 7u) == 0u) {
        CopySlotBlocks64(Source, SrcFirst >> 3, Destination, DstFirst >> 3, Count >> 3, Reverse);
        return;
    }
    for (i = 0; i < Count; i++) {
        unsigned at = Reverse ? Count - 1u - i : i;
        unsigned src = SrcFirst + at;
        unsigned dst = DstFirst + at;
        unsigned shift = (dst & 7u) * 8u;
        PAGING_PT_U64 mask = 255ull << shift;
        PAGING_PT_U64 known = (Source->Known[src >> 3] >> ((src & 7u) * 8u)) & 255ull;
        // A first partial fill initialized the whole storage word, but only
        // the marked bytes represent known data. No read when all are unknown.
        if (known) Destination->Entries[dst] = Source->Entries[src];
        Destination->Known[dst >> 3] = (Destination->Known[dst >> 3] & ~mask) | (known << shift);
    }
}

static void CopySlotScalar(const PAGING_PT_SHADOW_SLOT* Source, unsigned SrcOffset,
    PAGING_PT_SHADOW_SLOT* Destination, unsigned DstOffset, unsigned Bytes, int Reverse)
{
    unsigned i;
    for (i = 0; i < Bytes; i++) {
        unsigned at = Reverse ? Bytes - 1u - i : i;
        unsigned src = SrcOffset + at;
        unsigned dst = DstOffset + at;
        PAGING_PT_U64 mask = 1ull << (dst & 63u);
        if (Source->Known[src >> 6] & (1ull << (src & 63u))) {
            unsigned shift = (dst & 7u) * 8u;
            PAGING_PT_U64 value = (Source->Entries[src >> 3] >> ((src & 7u) * 8u)) & 255ull;
            PAGING_PT_U64 old = ((Destination->Known[dst >> 6] >> (((dst >> 3) & 7u) * 8u)) & 255ull)
                ? Destination->Entries[dst >> 3] : 0ull;
            Destination->Entries[dst >> 3] = (old & ~(255ull << shift)) | (value << shift);
            Destination->Known[dst >> 6] |= mask;
        } else {
            Destination->Known[dst >> 6] &= ~mask;
        }
    }
}

static void CopySlotSamePhase(const PAGING_PT_SHADOW_SLOT* Source, unsigned SrcOffset,
    PAGING_PT_SHADOW_SLOT* Destination, unsigned DstOffset, unsigned Bytes, int Reverse)
{
    unsigned head = (8u - (SrcOffset & 7u)) & 7u;
    unsigned midBytes = (Bytes - head) & ~7u;
    unsigned tail = Bytes - head - midBytes;
    unsigned tailSrc = SrcOffset + head + midBytes;
    unsigned tailDst = DstOffset + head + midBytes;
    if (Reverse) {
        if (tail) CopySlotScalar(Source, tailSrc, Destination, tailDst, tail, 1);
        CopySlotQwords(Source, (SrcOffset + head) >> 3, Destination, (DstOffset + head) >> 3, midBytes >> 3, 1);
        if (head) CopySlotScalar(Source, SrcOffset, Destination, DstOffset, head, 1);
        return;
    }
    if (head) CopySlotScalar(Source, SrcOffset, Destination, DstOffset, head, 0);
    CopySlotQwords(Source, (SrcOffset + head) >> 3, Destination, (DstOffset + head) >> 3, midBytes >> 3, 0);
    if (tail) CopySlotScalar(Source, tailSrc, Destination, tailDst, tail, 0);
}

// Caller serializes source, destination and external scratch through publication.
static int CopySlotBytes(const PAGING_PT_SHADOW_SLOT* source, unsigned srcOffset,
    PAGING_PT_SHADOW_SLOT* destination, unsigned dstOffset, unsigned Bytes)
{
    int reverse;
    if (!source) {
        ClearSlotKnownBits(destination, dstOffset, Bytes);
        return PAGING_PT_OK;
    }
    if (source == destination && srcOffset == dstOffset) return PAGING_PT_OK;
    reverse = source == destination && dstOffset > srcOffset && dstOffset - srcOffset < Bytes;
    if (((srcOffset | dstOffset | Bytes) & 7u) == 0u) {
        CopySlotQwords(source, srcOffset >> 3, destination, dstOffset >> 3, Bytes >> 3, reverse);
        return PAGING_PT_OK;
    }
    if ((srcOffset & 7u) == (dstOffset & 7u) && Bytes >= 16u) {
        CopySlotSamePhase(source, srcOffset, destination, dstOffset, Bytes, reverse);
        return PAGING_PT_OK;
    }
    CopySlotScalar(source, srcOffset, destination, dstOffset, Bytes, reverse);
    return PAGING_PT_OK;
}

int PagingPtShadowCopy(PAGING_PT_SHADOW* State, PAGING_PT_U64 Source, unsigned SourceFirst,
                      PAGING_PT_U64 Destination, unsigned DestinationFirst, unsigned Count)
{
    PAGING_PT_SHADOW_SLOT *source, *destination;
    if (!State || !State->Slots || !State->Capacity || !ValidTable(Source) || !ValidTable(Destination) ||
        SourceFirst >= PAGING_PT_ENTRIES || DestinationFirst >= PAGING_PT_ENTRIES || !Count ||
        Count > PAGING_PT_ENTRIES - SourceFirst || Count > PAGING_PT_ENTRIES - DestinationFirst)
        return PAGING_PT_INVALID;
    destination = Find(State, Destination);
    if (!destination || !destination->Occupied) return PAGING_PT_MISSING;
    source = Find(State, Source);
    if (source && !source->Occupied) source = 0;
    return CopySlotBytes(source, SourceFirst * 8u, destination, DestinationFirst * 8u, Count * 8u);
}

// Scan once for a large range or the suffix that a long cluster left unresolved.
static void FillScan(PAGING_PT_SHADOW* State, PAGING_PT_U64 Physical, PAGING_PT_U64 End,
                     unsigned Pattern)
{
    unsigned i;
    for (i = 0; i < State->Capacity; i++) {
        PAGING_PT_SHADOW_SLOT* slot = &State->Slots[i];
        if (!slot->Occupied || slot->Physical >= End || slot->Physical + 4096ull <= Physical) continue;
        FillSlotIntersect(slot, Physical, End, Pattern);
    }
}

int PagingPtShadowFill(PAGING_PT_SHADOW* State, PAGING_PT_U64 Physical,
                       PAGING_PT_U64 Bytes, unsigned Pattern)
{
    PAGING_PT_U64 end, firstPage, lastPage, pageCount;
    unsigned i, left;
    if (!State || !State->Slots || !State->Capacity || !Bytes ||
        ((Physical | Bytes) & 3u) != 0u || Physical > 0xffffffffffffull ||
        Bytes > 0x1000000000000ull - Physical) return PAGING_PT_INVALID;
    if (!State->Used) return PAGING_PT_OK;
    end = Physical + Bytes;
    firstPage = Physical & ~4095ull;
    lastPage = (end - 1ull) & ~4095ull;
    pageCount = ((lastPage - firstPage) >> 12) + 1ull;
    if (pageCount > (PAGING_PT_U64)(State->Capacity >> 2) ||
        State->Used > State->Capacity - (State->Capacity >> 2)) {
        FillScan(State, Physical, end, Pattern);
        return PAGING_PT_OK;
    }

    // One lookup already costs at most one scan. For multiple pages allow at most
    // 1/64 of the table in extra probes, shared across every page in this fill.
    left = pageCount == 1 ? State->Capacity - 1u : State->Capacity >> 6;
    for (i = 0; i < (unsigned)pageCount; i++) {
        PAGING_PT_U64 page = firstPage + ((PAGING_PT_U64)i << 12);
        PAGING_PT_SHADOW_SLOT* slot = Probe(State, page, &left);
        if (!slot) {
            FillScan(State, i ? page : Physical, end, Pattern);
            break;
        }
        if (slot->Occupied) FillSlotIntersect(slot, Physical, end, Pattern);
    }
    return PAGING_PT_OK;
}

int PagingPtShadowCopyBytes(PAGING_PT_SHADOW* State, PAGING_PT_U64 Source,
    PAGING_PT_U64 Destination, unsigned Bytes, int SourceTracked)
{
    PAGING_PT_SHADOW_SLOT *source,*destination;
    unsigned srcOffset=(unsigned)(Source&4095),dstOffset=(unsigned)(Destination&4095);
    if (!State || !State->Slots || !State->Capacity || !Bytes ||
        (SourceTracked!=0 && SourceTracked!=1) || Source>0xffffffffffffull || Destination>0xffffffffffffull ||
        Bytes>4096u-srcOffset || Bytes>4096u-dstOffset) return PAGING_PT_INVALID;
    destination=Find(State,Destination&~4095ull);
    if (!destination || !destination->Occupied) return PAGING_PT_MISSING;
    source=SourceTracked ? Find(State,Source&~4095ull) : 0;
    if (source && !source->Occupied) source=0;
    return CopySlotBytes(source,srcOffset,destination,dstOffset,Bytes);
}

int PagingPtShadowSaveBytes(PAGING_PT_SHADOW* State,PAGING_PT_U64 Source,
    unsigned Bytes,int SourceTracked,PAGING_PT_SHADOW_SLOT* Scratch)
{
    PAGING_PT_SHADOW_SLOT* source;
    unsigned offset=(unsigned)(Source&4095),i;
    if(!State || !State->Slots || !State->Capacity || !Scratch || !Bytes ||
       Bytes>4096-offset || Source>0xffffffffffffull ||
       (SourceTracked!=0 && SourceTracked!=1))return PAGING_PT_INVALID;
    source=SourceTracked?Find(State,Source&~4095ull):0;
    if(source && !source->Occupied)source=0;
    // Scratch is caller-owned and separate from registered table slots. A new
    // SAVE invalidates the complete old scratch, including bytes outside this band.
    Scratch->Occupied=0;Scratch->Physical=0;
    for(i=0;i<64;i++)Scratch->Known[i]=0;
    return CopySlotBytes(source,offset,Scratch,0,Bytes);
}

int PagingPtShadowRestoreBytes(PAGING_PT_SHADOW* State,const PAGING_PT_SHADOW_SLOT* Scratch,
    PAGING_PT_U64 Destination,unsigned Bytes)
{
    PAGING_PT_SHADOW_SLOT* destination;
    unsigned offset=(unsigned)(Destination&4095);
    if(!State || !State->Slots || !State->Capacity || !Scratch || !Bytes ||
       Bytes>4096-offset || Destination>0xffffffffffffull)return PAGING_PT_INVALID;
    destination=Find(State,Destination&~4095ull);
    if(!destination || !destination->Occupied)return PAGING_PT_MISSING;
    return CopySlotBytes(Scratch,0,destination,offset,Bytes);
}

int PagingPtShadowApplyPageMoves(PAGING_PT_SHADOW* State,PAGING_PT_SHADOW_SLOT* Scratch,
    const PAGING_PT_U64* Pages,const unsigned char* SystemPages,unsigned Identities,
    const PAGING_PAGE_MOVE* Moves,unsigned Count,unsigned Offset,unsigned Bytes)
{
    unsigned i,next=0,required=0;
    if(!State || !State->Slots || !State->Capacity || !Scratch || !Pages ||
       !SystemPages || !Identities || !Moves || !Bytes || Offset>=4096 || Bytes>4096-Offset)
        return PAGING_PT_INVALID;
    if(PagingPermutationBatch(Moves,Count,0,Count,&next,&required)!=PagingPermutationDone || next!=Count)
        return PAGING_PT_INVALID;
    for(i=0;i<Count;i++) {
        unsigned src=Moves[i].source,dst=Moves[i].destination;
        if(src!=PAGING_PERMUTATION_SCRATCH &&
           (src>=Identities || !ValidTable(Pages[src]) || SystemPages[src]>1))return PAGING_PT_INVALID;
        if(dst!=PAGING_PERMUTATION_SCRATCH &&
           (dst>=Identities || !ValidTable(Pages[dst]) || SystemPages[dst]>1))return PAGING_PT_INVALID;
    }
    // Every operation below is now address-valid and allocation-free. Missing
    // table destinations are ordinary data pages, not registration requests.
    for(i=0;i<Count;i++) {
        unsigned src=Moves[i].source,dst=Moves[i].destination;
        if(dst==PAGING_PERMUTATION_SCRATCH)
            (void)PagingPtShadowSaveBytes(State,Pages[src]+Offset,Bytes,!SystemPages[src],Scratch);
        else if(!SystemPages[dst]) {
            if(src==PAGING_PERMUTATION_SCRATCH)
                (void)PagingPtShadowRestoreBytes(State,Scratch,Pages[dst]+Offset,Bytes);
            else
                (void)PagingPtShadowCopyBytes(State,Pages[src]+Offset,Pages[dst]+Offset,Bytes,!SystemPages[src]);
        }
    }
    return PAGING_PT_OK;
}
