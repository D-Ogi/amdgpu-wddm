/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure decisions for one static BGRA8 plane on pipe 0. No I/O or allocation.
 * This header has no driver caller. Only the host test opts in.
 * The caller must serialize entry and take both references before admission.
 * Check the ledger under BoLock. Never wait for a frame under that lock. */
#ifndef BC250_PHOENIX_DCN314_TRIAL_H
#define BC250_PHOENIX_DCN314_TRIAL_H
#if defined(BC250_PHX_DCN314_HOST_TRIAL) && BC250_PHX_DCN314_HOST_TRIAL

#include "phoenix_dcn314_regs.h"
#include "phoenix_host_ops_bridge.h"

#define PHX_TRIAL_LINEAR 1u
#define PHX_TRIAL_RX     27u

/* Positive evidence. A zero-initialized request is disabled. */
#define PHX_TRIAL_ENABLED       0x001u
#define PHX_TRIAL_EXCLUSIVE     0x002u  /* pre-VidPN, no other producer */
#define PHX_TRIAL_IDLE_PIPE     0x004u  /* no pending flip or cursor write */
#define PHX_TRIAL_PINNED        0x008u  /* plane and recovery span */
#define PHX_TRIAL_TIMING        0x010u  /* verified clocks, DET and VM */
#define PHX_TRIAL_SAVED         0x020u  /* complete unrotated linear GOP */
#define PHX_TRIAL_IMMUTABLE     0x040u  /* finished BGRA8, no DCC or extra XOR */
#define PHX_TRIAL_FIXED_END     0x080u  /* VRAM reserved before publication */
#define PHX_TRIAL_READY (PHX_TRIAL_ENABLED | PHX_TRIAL_EXCLUSIVE | PHX_TRIAL_IDLE_PIPE | \
                         PHX_TRIAL_PINNED | PHX_TRIAL_TIMING | PHX_TRIAL_SAVED | \
                         PHX_TRIAL_IMMUTABLE | PHX_TRIAL_FIXED_END)

typedef struct {
    uint32_t Pipes, Interleave, Frags, Packers;
} PHX_TRIAL_FIELDS;

typedef struct {
    uint32_t Gb, Hubp, GbRead, HubpRead, Pipe;
} PHX_TRIAL_SAMPLE;

typedef struct {
    uint64_t Top, End; /* excluded top bytes and exclusive offset from VRAM base */
    uint64_t Epoch, PinEpoch;
    uint32_t Proof, Layout, Width, Height, Pitch, Vmid, OriginX, OriginY;
    PHX_TRIAL_SAMPLE Sample[2];
    PHX_TRIAL_FIELDS Adapter, Pattern;
    BC250_PHX_DCN314_MC_SPAN Old[3]; /* saved GOP, PRI and EARLIEST_INUSE */
    uint32_t OldPitch[3];
    uint32_t GopSlot; /* one-based owned inventory slot, or zero for a separate pin */
    NagiPhxDmaBo Bo;
} PHX_TRIAL_VIEW;

BC250_PHX_DCN314_INLINE int
PhxTrialSameFields(const PHX_TRIAL_FIELDS *a, const PHX_TRIAL_FIELDS *b)
{
    return a->Pipes == b->Pipes && a->Interleave == b->Interleave &&
           a->Frags == b->Frags && a->Packers == b->Packers;
}

/* Only the 0x242 pattern has a checked address equation. Do not repair a
 * failed read with a default, or truncate the three-bit GB interleave. */
BC250_PHX_DCN314_INLINE int
PhxTrialConfig(const PHX_TRIAL_VIEW *v)
{
    unsigned i;
    PHX_TRIAL_FIELDS gb, dc;
    uint32_t g = v->Sample[0].Gb;
    uint32_t h = v->Sample[0].Hubp;
    const uint32_t mask = BC250_PHX_DCN314_ADDR_CONFIG_NUM_PIPES_MASK |
                          BC250_PHX_DCN314_ADDR_CONFIG_PIPE_INTERLEAVE_MASK |
                          BC250_PHX_DCN314_ADDR_CONFIG_MAX_COMP_FRAGS_MASK |
                          BC250_PHX_DCN314_ADDR_CONFIG_NUM_PKRS_MASK;
    for (i = 0; i < 2; ++i) {
        const PHX_TRIAL_SAMPLE *s = &v->Sample[i];
        if (s->GbRead != 1 || s->HubpRead != 1 || s->Pipe != 0 ||
            s->Gb != g || s->Hubp != h) return 0;
    }
    if (g != 0x242u || (h & ~mask) != 0) return 0;
    gb.Pipes = 1u << (g & 7u);
    gb.Interleave = 256u << ((g >> 3) & 7u);
    gb.Frags = 1u << ((g >> 6) & 3u);
    gb.Packers = 1u << ((g >> 8) & 7u);
    dc.Pipes = 1u << (h & BC250_PHX_DCN314_ADDR_CONFIG_NUM_PIPES_MASK);
    dc.Interleave = 256u << ((h & BC250_PHX_DCN314_ADDR_CONFIG_PIPE_INTERLEAVE_MASK) >> 6);
    dc.Frags = 1u << ((h & BC250_PHX_DCN314_ADDR_CONFIG_MAX_COMP_FRAGS_MASK) >> 12);
    dc.Packers = 1u << ((h & BC250_PHX_DCN314_ADDR_CONFIG_NUM_PKRS_MASK) >> 16);
    return PhxTrialSameFields(&gb, &dc) && PhxTrialSameFields(&gb, &v->Adapter) &&
           PhxTrialSameFields(&gb, &v->Pattern);
}

BC250_PHX_DCN314_INLINE int
PhxTrialSameBo(const NagiPhxDmaBo *a, const NagiPhxDmaBo *b)
{
    return a->handle == b->handle && a->gpu_mc_addr == b->gpu_mc_addr &&
           a->size == b->size && a->cpu_va == b->cpu_va &&
           a->phys_addr == b->phys_addr && !a->in_system && !b->in_system;
}

/* The three saved spans must agree before this check. No other allocation
 * may overlap either the trial or the recovery scanout. */
BC250_PHX_DCN314_INLINE int
PhxTrialOwner(const PHX_TRIAL_VIEW *v, const BC250_PHX_HOST_BO_LEDGER *list)
{
    unsigned i, seen = 0, live = 0;
    if (list->QuarantineMode || list->QuarantinedCount || list->GpuHaltConfirmed) return 0;
    for (i = 0; i < BC250_PHX_HOST_MAX_BOS; ++i) {
        const BC250_PHX_HOST_BO_ENTRY *e = &list->Entries[i];
        const NagiPhxDmaBo *b = &e->Bo;
        if (e->State == BC250_PHX_BO_SLOT_FREE) continue;
        if (e->State != BC250_PHX_BO_SLOT_LIVE || !b->size || !b->handle || !b->cpu_va) return 0;
        ++live;
        if (b->handle == v->Bo.handle) {
            if (e->Domain != BC250_PHX_DMA_DOMAIN_VRAM || !PhxTrialSameBo(b, &v->Bo)) return 0;
            ++seen;
        } else if (Bc250PhxHostRangesOverlap(b->cpu_va, (size_t)b->size,
                                             v->Bo.cpu_va, (size_t)v->Bo.size) ||
                   Bc250PhxDcn314SpansOverlap(b->gpu_mc_addr, b->size, v->Bo.gpu_mc_addr, v->Bo.size) ||
                   Bc250PhxDcn314SpansOverlap(b->gpu_mc_addr, b->size, v->Old[0].Start, v->Old[0].Size)) {
            return 0;
        }
    }
    return seen == 1 && live == list->LiveCount;
}

BC250_PHX_DCN314_INLINE int
PhxTrialInside(uint64_t start, uint64_t size, uint64_t base, uint64_t end)
{
    return start >= base && start - base < end && size <= end - (start - base);
}

/* No reservation may cover the new allocation. Only the identified GOP
 * reservation may cover the saved image. Do not infer identity from size. */
BC250_PHX_DCN314_INLINE int
PhxTrialGopClear(const PHX_TRIAL_VIEW *v, const NagiPhxInventory *inv)
{
    unsigned i;
    const BC250_PHX_DCN314_MC_SPAN *old = v->Old;
    if (v->GopSlot > inv->reserved_range_count ||
        inv->reserved_range_count > NAGI_PHX_MAX_RESERVED) return 0;
    for (i = 0; i < inv->reserved_range_count; ++i) {
        uint64_t start = inv->reserved_ranges[i].start;
        uint64_t size = inv->reserved_ranges[i].size;
        if (v->GopSlot == i + 1u) {
            if (start != old->Start || size != old->Size) return 0;
        } else if (Bc250PhxDcn314SpansOverlap(start, size, old->Start, old->Size)) {
            return 0;
        }
    }
    return 1;
}

BC250_PHX_DCN314_INLINE int
PhxTrialRanges(const PHX_TRIAL_VIEW *v, const NagiPhxInventory *inv)
{
    unsigned i;
    const BC250_PHX_DCN314_MC_SPAN *old = v->Old;
    if (v->Top >= inv->vram_size || v->End >= inv->vram_size - v->Top ||
        !PhxTrialInside(v->Bo.gpu_mc_addr, v->Bo.size, inv->vram_start, v->End)) return 0;
    if (v->OldPitch[0] < 6400 || (v->OldPitch[0] & 3u) ||
        old->Size < (uint64_t)v->OldPitch[0] * 2560u || !old->Start || (old->Start & 255u) ||
        !PhxTrialInside(old->Start, old->Size, inv->vram_start, v->End)) return 0;
    for (i = 1; i < 3; ++i) {
        if (old[i].Start != old->Start || old[i].Size != old->Size ||
            v->OldPitch[i] != v->OldPitch[0]) return 0;
    }
    return !Bc250PhxDcn314SpansOverlap(v->Bo.gpu_mc_addr, v->Bo.size, old->Start, old->Size);
}

BC250_PHX_DCN314_INLINE int
PhxTrialAdmit(const PHX_TRIAL_VIEW *v, const NagiPhxInventory *inv,
              const BC250_PHX_HOST_BO_LEDGER *list)
{
    if (!v || !inv || !list || v->Proof != PHX_TRIAL_READY ||
        !v->Epoch || v->Epoch != v->PinEpoch) return 0;
    if (v->Width != 1600 || v->Height != 2560 || v->Vmid || v->OriginX || v->OriginY ||
        v->Bo.size != (uint64_t)v->Pitch * v->Height) return 0;
    if (v->Layout == PHX_TRIAL_RX) {
        if (v->Pitch != 6656 || !PhxTrialConfig(v)) return 0;
    } else if (v->Layout != PHX_TRIAL_LINEAR || v->Pitch != 6400) {
        return 0;
    }
    if (Bc250PhxHostDmaBoValidate(inv, v->Bo.size, 65536, BC250_PHX_DMA_DOMAIN_VRAM,
                                  &v->Bo) != BC250_PHX_HOST_OK) return 0;
    return PhxTrialRanges(v, inv) && PhxTrialGopClear(v, inv) && PhxTrialOwner(v, list);
}

#define PHX_TRIAL_FLIP   1u
#define PHX_TRIAL_VIDPN  2u
#define PHX_TRIAL_CURSOR 4u
#define PHX_TRIAL_STOP   8u

typedef enum {
    PhxTrialIdle, PhxTrialWriting, PhxTrialActive, PhxTrialReturning, PhxTrialHeld, PhxTrialDone
} PHX_TRIAL_PHASE;

typedef struct {
    PHX_TRIAL_PHASE Phase;
    uint32_t Conflict, Layout, OldPitch, GopSlot;
    uint64_t Epoch, End, Top, Base, Length;
    BC250_PHX_DCN314_MC_SPAN Gop;
    NagiPhxDmaBo Bo;
} PHX_TRIAL_STATE;

#define PHX_TRIAL_VBLANK    1u
#define PHX_TRIAL_FULL_GOP  2u
#define PHX_TRIAL_DRAINED   4u
#define PHX_TRIAL_NO_USERS  8u
#define PHX_TRIAL_READ_OK  16u
#define PHX_TRIAL_RESTORED (PHX_TRIAL_VBLANK | PHX_TRIAL_FULL_GOP | PHX_TRIAL_DRAINED | \
                            PHX_TRIAL_NO_USERS | PHX_TRIAL_READ_OK)
typedef struct {
    uint64_t Primary, Earliest, Epoch;
    uint32_t Proof, Vmid, Pending, Locked;
} PHX_TRIAL_RETURN;

/* Extra veto only. The existing pitch and format checks still apply.
 * Both transitions to and from the pattern require a full commit. */
BC250_PHX_DCN314_INLINE int
PhxTrialAddressOnly(const PHX_TRIAL_STATE *t, uint32_t from, uint32_t to)
{
    return t && (t->Phase == PhxTrialIdle || t->Phase == PhxTrialDone) &&
           from == PHX_TRIAL_LINEAR && to == PHX_TRIAL_LINEAR;
}

BC250_PHX_DCN314_INLINE int
PhxTrialBegin(PHX_TRIAL_STATE *t, const PHX_TRIAL_VIEW *v, const NagiPhxInventory *inv,
              const BC250_PHX_HOST_BO_LEDGER *list)
{
    if (!t || t->Phase != PhxTrialIdle || !PhxTrialAdmit(v, inv, list)) return 0;
    t->Bo = v->Bo;
    t->Gop = v->Old[0];
    t->GopSlot = v->GopSlot;
    t->OldPitch = v->OldPitch[0];
    t->Layout = v->Layout;
    t->Epoch = v->Epoch;
    t->End = v->End;
    t->Top = v->Top;
    t->Base = inv->vram_start;
    t->Length = inv->vram_size;
    t->Phase = PhxTrialWriting;
    return 1;
}

BC250_PHX_DCN314_INLINE int
PhxTrialLatch(PHX_TRIAL_STATE *t)
{
    if (!t || t->Phase != PhxTrialWriting) return 0;
    t->Phase = PhxTrialActive;
    return 1;
}

BC250_PHX_DCN314_INLINE void
PhxTrialRestore(PHX_TRIAL_STATE *t, uint32_t conflict)
{
    if (t && (t->Phase == PhxTrialWriting || t->Phase == PhxTrialActive ||
              t->Phase == PhxTrialReturning)) {
        t->Conflict |= conflict;
        t->Phase = PhxTrialReturning;
    }
}

/* Recheck the retained snapshot and current ledger. The old spans describe
 * the saved image, not live PRI. The latter must come from a fresh readback.
 * Call once, after the bounded wait. Uncertainty retains both references. */
BC250_PHX_DCN314_INLINE int
PhxTrialRelease(PHX_TRIAL_STATE *t, const PHX_TRIAL_VIEW *v, const NagiPhxInventory *inv,
                const BC250_PHX_HOST_BO_LEDGER *list, const PHX_TRIAL_RETURN *r)
{
    if (!t || t->Phase != PhxTrialReturning) return 0;
    t->Phase = PhxTrialHeld;
    if (!r || r->Proof != PHX_TRIAL_RESTORED || r->Epoch != t->Epoch ||
        r->Locked || r->Pending || r->Vmid ||
        r->Primary != t->Gop.Start || r->Earliest != t->Gop.Start) return 0;
    if (!PhxTrialAdmit(v, inv, list) || !PhxTrialSameBo(&t->Bo, &v->Bo) ||
        v->Epoch != t->Epoch || v->Layout != t->Layout || v->End != t->End ||
        v->Top != t->Top || inv->vram_start != t->Base || inv->vram_size != t->Length ||
        v->Old[0].Start != t->Gop.Start || v->Old[0].Size != t->Gop.Size ||
        v->OldPitch[0] != t->OldPitch || v->GopSlot != t->GopSlot) return 0;
    t->Phase = PhxTrialDone;
    return 1;
}

#endif
#endif
