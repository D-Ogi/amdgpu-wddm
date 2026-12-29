/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure-C Phoenix DCN 3.1.4 route allocator and feasibility gate (WDK-free).
 * Pins live panel pipe/OTG/DET0; enforces 3-bit DET limit, CRB/COMPBUF,
 * bandwidth, panel protection, DPIA refusal, and Generation invariants. */
#ifndef BC250_PHOENIX_ROUTE_ALLOC_H
#define BC250_PHOENIX_ROUTE_ALLOC_H
#include <string.h>

#define PHX_ROUTE_MAX                  4u
#define PHX_ROUTE_ENGINE_COUNT         5u
#define PHX_ROUTE_CRB_TOTAL_SEGMENTS   28u
#define PHX_ROUTE_MIN_COMPBUF_SEGMENTS 2u
#define PHX_ROUTE_MAX_PER_PIPE_DET     6u  /* DCN3_14_MAX_DET_SIZE = 384 KiB (3-bit reg) */
#define PHX_ROUTE_TARGET_NONE          0xFFFFFFFFul

typedef enum _PHX_DIO_OUTPUT_TYPE { PHX_DIO_DIRECT = 0, PHX_DIO_DPIA = 1 } PHX_DIO_OUTPUT_TYPE;
typedef enum _PHX_ROUTE_STATUS {
    PHX_ROUTE_OK = 0, PHX_ROUTE_REFUSE_INVALID, PHX_ROUTE_REFUSE_NO_PIPE,
    PHX_ROUTE_REFUSE_NO_OTG, PHX_ROUTE_REFUSE_DET_LIMIT, PHX_ROUTE_REFUSE_DET_BUDGET,
    PHX_ROUTE_REFUSE_PANEL_UNBOUNDED, PHX_ROUTE_REFUSE_PANEL_DET, PHX_ROUTE_REFUSE_PANEL_CLOCK,
    PHX_ROUTE_REFUSE_BANDWIDTH, PHX_ROUTE_REFUSE_DPIA_UNSUPPORTED,
    PHX_ROUTE_REFUSE_DUPLICATE_TARGET, PHX_ROUTE_STATUS_COUNT
} PHX_ROUTE_STATUS;

typedef struct _PHX_ROUTE_CAPS {
    unsigned Pipes, TimingGenerators, TotalCrbSegments, MinCompbufSegments;
    unsigned long long MaxBandwidthKbps; /* 0 = unlimited */
} PHX_ROUTE_CAPS;
typedef struct _PHX_ROUTE_DESC {
    unsigned IsPanel;
    unsigned long TargetId;
    unsigned SourceId, DetSegments, PixelClockKhz;
    unsigned long long BandwidthKbps, AllocSerial;
    unsigned AuxEngine, HpdEngine, LinkEncIndex, StreamEncIndex, PhyId; /* 0..4 */
    PHX_DIO_OUTPUT_TYPE DioOutputType;
    unsigned DioOutputId;
} PHX_ROUTE_DESC;
typedef struct _PHX_ROUTE_SLOT { unsigned Active, PipeIndex, OtgIndex; PHX_ROUTE_DESC Desc; } PHX_ROUTE_SLOT;
typedef struct _PHX_ROUTE_TABLE {
    PHX_ROUTE_SLOT Slots[PHX_ROUTE_MAX];
    unsigned PanelUnboundedDet, PanelDetSegments, Generation;
} PHX_ROUTE_TABLE;
typedef struct _PHX_ROUTE_REQUEST {
    PHX_ROUTE_DESC Desc;
    unsigned PanelDetSegments, RequiresPanelClockChange;
} PHX_ROUTE_REQUEST;
typedef struct _PHX_ROUTE_ADD_PLAN {
    unsigned SlotIndex;
    PHX_ROUTE_SLOT Slot;
    unsigned TotalDetSegments, Generation, PrevPanelUnboundedDet, PrevPanelDetSegments, Valid;
    unsigned long long TotalBandwidthKbps;
} PHX_ROUTE_ADD_PLAN;
typedef struct _PHX_ROUTE_SCAN {
    unsigned PipeMask, OtgMask, FreeSlot, HasPanel, PanelDet, UsedDet;
    unsigned long long UsedBw;
} PHX_ROUTE_SCAN;

static inline const char* PhxRouteStatusName(PHX_ROUTE_STATUS Status)
{
    static const char* const kNames[PHX_ROUTE_STATUS_COUNT] = {
        "ok", "invalid", "no-pipe", "no-otg", "det-limit", "det-budget", "panel-unbounded",
        "panel-det", "panel-clock", "bandwidth", "dpia-unsupported", "duplicate-target"
    };
    return ((unsigned)Status < (unsigned)PHX_ROUTE_STATUS_COUNT) ? kNames[(unsigned)Status] : "unknown";
}

static inline unsigned PhxRouteFirstFreeBit(unsigned UsedMask, unsigned Limit)
{
    unsigned i;
    for (i = 0u; i < Limit && i < PHX_ROUTE_MAX; i++) if ((UsedMask & (1u << i)) == 0u) return i;
    return PHX_ROUTE_MAX;
}

static inline PHX_ROUTE_STATUS PhxRouteValidateDesc(const PHX_ROUTE_DESC* D)
{
    if (D->TargetId == 0ul || D->TargetId == PHX_ROUTE_TARGET_NONE ||
        D->SourceId >= PHX_ROUTE_MAX || D->PixelClockKhz == 0u || D->BandwidthKbps == 0ull ||
        D->AuxEngine >= PHX_ROUTE_ENGINE_COUNT || D->HpdEngine >= PHX_ROUTE_ENGINE_COUNT ||
        D->LinkEncIndex >= PHX_ROUTE_ENGINE_COUNT || D->StreamEncIndex >= PHX_ROUTE_ENGINE_COUNT ||
        D->PhyId >= PHX_ROUTE_ENGINE_COUNT)
        return PHX_ROUTE_REFUSE_INVALID;
    if (D->DetSegments == 0u || D->DetSegments > PHX_ROUTE_MAX_PER_PIPE_DET)
        return PHX_ROUTE_REFUSE_DET_LIMIT;
    if (D->DioOutputType == PHX_DIO_DPIA) return PHX_ROUTE_REFUSE_DPIA_UNSUPPORTED;
    return (D->DioOutputType == PHX_DIO_DIRECT) ? PHX_ROUTE_OK : PHX_ROUTE_REFUSE_INVALID;
}

static inline PHX_ROUTE_STATUS PhxRouteSlotConflict(const PHX_ROUTE_DESC* A, const PHX_ROUTE_DESC* B)
{
    if (A->TargetId == B->TargetId || (A->IsPanel && B->IsPanel))
        return PHX_ROUTE_REFUSE_DUPLICATE_TARGET;
    if (A->SourceId == B->SourceId && A->AllocSerial != B->AllocSerial)
        return PHX_ROUTE_REFUSE_INVALID;
    if (A->DioOutputType == PHX_DIO_DIRECT && B->DioOutputType == PHX_DIO_DIRECT &&
        (A->LinkEncIndex == B->LinkEncIndex || A->StreamEncIndex == B->StreamEncIndex ||
         A->PhyId == B->PhyId || A->AuxEngine == B->AuxEngine || A->HpdEngine == B->HpdEngine))
        return PHX_ROUTE_REFUSE_INVALID;
    return PHX_ROUTE_OK;
}

static inline PHX_ROUTE_STATUS PhxRouteScanTable(
    const PHX_ROUTE_TABLE* Table, const PHX_ROUTE_DESC* Req,
    unsigned DetCap, unsigned long long BwCap, PHX_ROUTE_SCAN* Out)
{
    unsigned i;
    memset(Out, 0, sizeof(*Out));
    Out->FreeSlot = PHX_ROUTE_MAX;
    for (i = 0u; i < PHX_ROUTE_MAX; i++) {
        const PHX_ROUTE_SLOT* s = &Table->Slots[i];
        PHX_ROUTE_STATUS c;
        if (!s->Active) { if (Out->FreeSlot == PHX_ROUTE_MAX) Out->FreeSlot = i; continue; }
        c = PhxRouteSlotConflict(&s->Desc, Req);
        if (c != PHX_ROUTE_OK) return c;
        if (s->Desc.IsPanel) { Out->HasPanel = 1u; Out->PanelDet = s->Desc.DetSegments; }
        if (s->PipeIndex < PHX_ROUTE_MAX) Out->PipeMask |= (1u << s->PipeIndex);
        if (s->OtgIndex < PHX_ROUTE_MAX) Out->OtgMask |= (1u << s->OtgIndex);
        if (s->Desc.DetSegments > DetCap || Out->UsedDet > DetCap - s->Desc.DetSegments)
            return PHX_ROUTE_REFUSE_DET_BUDGET;
        Out->UsedDet += s->Desc.DetSegments;
        if (s->Desc.BandwidthKbps > BwCap || Out->UsedBw > BwCap - s->Desc.BandwidthKbps)
            return PHX_ROUTE_REFUSE_BANDWIDTH;
        Out->UsedBw += s->Desc.BandwidthKbps;
    }
    return PHX_ROUTE_OK;
}

static inline int PhxRouteSeedLivePanel(
    PHX_ROUTE_TABLE* Table, unsigned SlotIndex, const PHX_ROUTE_DESC* Desc,
    unsigned PipeIndex, unsigned OtgIndex, unsigned PanelUnboundedDet)
{
    PHX_ROUTE_SLOT* s;
    unsigned i;
    if (Table == 0 || Desc == 0 || !Desc->IsPanel ||
        SlotIndex >= PHX_ROUTE_MAX || PipeIndex >= PHX_ROUTE_MAX || OtgIndex >= PHX_ROUTE_MAX ||
        Table->Slots[SlotIndex].Active || PhxRouteValidateDesc(Desc) != PHX_ROUTE_OK) return 0;
    for (i = 0u; i < PHX_ROUTE_MAX; i++) {
        s = &Table->Slots[i];
        if (s->Active && (s->Desc.IsPanel || s->Desc.TargetId == Desc->TargetId || s->PipeIndex == PipeIndex ||
            s->OtgIndex == OtgIndex || PhxRouteSlotConflict(&s->Desc, Desc) != PHX_ROUTE_OK)) return 0;
    }
    s = &Table->Slots[SlotIndex];
    s->Active = 1u; s->PipeIndex = PipeIndex; s->OtgIndex = OtgIndex;
    s->Desc = *Desc; s->Desc.IsPanel = 1u;
    Table->PanelUnboundedDet = PanelUnboundedDet ? 1u : 0u; Table->PanelDetSegments = Desc->DetSegments;
    Table->Generation++; return 1;
}

static inline PHX_ROUTE_STATUS PhxRoutePlanAdd(
    const PHX_ROUTE_CAPS* Caps, const PHX_ROUTE_TABLE* Table,
    const PHX_ROUTE_REQUEST* Req, PHX_ROUTE_ADD_PLAN* OutPlan)
{
    PHX_ROUTE_STATUS st;
    PHX_ROUTE_SCAN scan;
    unsigned detCap, panelDet, pipe, otg;
    unsigned long long bwCap;

    if (OutPlan == 0) return PHX_ROUTE_REFUSE_INVALID;
    memset(OutPlan, 0, sizeof(*OutPlan));
    if (Caps == 0 || Table == 0 || Req == 0 ||
        Caps->Pipes == 0u || Caps->Pipes > PHX_ROUTE_MAX ||
        Caps->TimingGenerators == 0u || Caps->TimingGenerators > PHX_ROUTE_MAX ||
        Caps->MinCompbufSegments < PHX_ROUTE_MIN_COMPBUF_SEGMENTS ||
        Caps->MinCompbufSegments > Caps->TotalCrbSegments)
        return PHX_ROUTE_REFUSE_INVALID;
    st = PhxRouteValidateDesc(&Req->Desc);
    if (st != PHX_ROUTE_OK) return st;
    detCap = Caps->TotalCrbSegments - Caps->MinCompbufSegments;
    bwCap = (Caps->MaxBandwidthKbps > 0ull) ? Caps->MaxBandwidthKbps : ~0ull;
    st = PhxRouteScanTable(Table, &Req->Desc, detCap, bwCap, &scan);
    if (st != PHX_ROUTE_OK) return st;
    if (scan.HasPanel) {
        if (Table->PanelUnboundedDet != 0u) return PHX_ROUTE_REFUSE_PANEL_UNBOUNDED;
        if (Req->RequiresPanelClockChange != 0u) return PHX_ROUTE_REFUSE_PANEL_CLOCK;
        panelDet = (Table->PanelDetSegments != 0u) ? Table->PanelDetSegments : scan.PanelDet;
        if (panelDet != 0u &&
            ((Req->PanelDetSegments != 0u && Req->PanelDetSegments != panelDet) ||
             Req->Desc.DetSegments != panelDet))
            return PHX_ROUTE_REFUSE_PANEL_DET;
    }
    if (Req->Desc.DetSegments > detCap - scan.UsedDet) return PHX_ROUTE_REFUSE_DET_BUDGET;
    if (Req->Desc.BandwidthKbps > bwCap - scan.UsedBw) return PHX_ROUTE_REFUSE_BANDWIDTH;
    pipe = PhxRouteFirstFreeBit(scan.PipeMask, Caps->Pipes);
    if (pipe >= Caps->Pipes || scan.FreeSlot >= PHX_ROUTE_MAX) return PHX_ROUTE_REFUSE_NO_PIPE;
    otg = PhxRouteFirstFreeBit(scan.OtgMask, Caps->TimingGenerators);
    if (otg >= Caps->TimingGenerators) return PHX_ROUTE_REFUSE_NO_OTG;

    OutPlan->SlotIndex = scan.FreeSlot;
    OutPlan->Slot.Active = 1u; OutPlan->Slot.PipeIndex = pipe; OutPlan->Slot.OtgIndex = otg;
    OutPlan->Slot.Desc = Req->Desc; OutPlan->Slot.Desc.IsPanel = Req->Desc.IsPanel ? 1u : 0u;
    OutPlan->TotalDetSegments = scan.UsedDet + Req->Desc.DetSegments;
    OutPlan->TotalBandwidthKbps = scan.UsedBw + Req->Desc.BandwidthKbps;
    OutPlan->Generation = Table->Generation;
    OutPlan->PrevPanelUnboundedDet = Table->PanelUnboundedDet;
    OutPlan->PrevPanelDetSegments = Table->PanelDetSegments;
    OutPlan->Valid = 1u;
    return PHX_ROUTE_OK;
}

static inline int PhxRouteCommitAdd(PHX_ROUTE_TABLE* Table, const PHX_ROUTE_ADD_PLAN* Plan)
{
    unsigned i;
    if (Table == 0 || Plan == 0 || !Plan->Valid || Plan->SlotIndex >= PHX_ROUTE_MAX ||
        Plan->Generation != Table->Generation || Table->Slots[Plan->SlotIndex].Active) return 0;
    for (i = 0u; i < PHX_ROUTE_MAX; i++) {
        const PHX_ROUTE_SLOT* s = &Table->Slots[i];
        if (s->Active && (s->Desc.TargetId == Plan->Slot.Desc.TargetId ||
            s->PipeIndex == Plan->Slot.PipeIndex || s->OtgIndex == Plan->Slot.OtgIndex)) return 0;
    }
    Table->Slots[Plan->SlotIndex] = Plan->Slot;
    Table->Slots[Plan->SlotIndex].Active = 1u;
    if (Plan->Slot.Desc.IsPanel) Table->PanelDetSegments = Plan->Slot.Desc.DetSegments;
    Table->Generation++;
    return 1;
}

static inline int PhxRouteRollbackAdd(PHX_ROUTE_TABLE* Table, const PHX_ROUTE_ADD_PLAN* Plan)
{
    PHX_ROUTE_SLOT* s;
    if (Table == 0 || Plan == 0 || !Plan->Valid || Plan->SlotIndex >= PHX_ROUTE_MAX ||
        Table->Generation != Plan->Generation + 1u) return 0;
    s = &Table->Slots[Plan->SlotIndex];
    if (!s->Active || s->Desc.TargetId != Plan->Slot.Desc.TargetId ||
        s->PipeIndex != Plan->Slot.PipeIndex || s->OtgIndex != Plan->Slot.OtgIndex) return 0;
    if (s->Desc.IsPanel) { Table->PanelUnboundedDet = Plan->PrevPanelUnboundedDet; Table->PanelDetSegments = Plan->PrevPanelDetSegments; }
    memset(s, 0, sizeof(*s));
    Table->Generation++;
    return 1;
}

static inline int PhxRouteRemoveTarget(PHX_ROUTE_TABLE* Table, unsigned long TargetId, PHX_ROUTE_SLOT* OutRemoved)
{
    unsigned i;
    if (OutRemoved != 0) memset(OutRemoved, 0, sizeof(*OutRemoved));
    if (Table == 0 || TargetId == 0ul || TargetId == PHX_ROUTE_TARGET_NONE) return 0;
    for (i = 0u; i < PHX_ROUTE_MAX; i++) {
        if (!Table->Slots[i].Active || Table->Slots[i].Desc.TargetId != TargetId) continue;
        if (OutRemoved != 0) *OutRemoved = Table->Slots[i];
        if (Table->Slots[i].Desc.IsPanel) { Table->PanelUnboundedDet = 0u; Table->PanelDetSegments = 0u; }
        memset(&Table->Slots[i], 0, sizeof(Table->Slots[i]));
        Table->Generation++;
        return 1;
    }
    return 0;
}

static inline unsigned PhxRouteActiveCount(const PHX_ROUTE_TABLE* Table) {
    unsigned i, n = 0u;
    if (Table != 0) for (i = 0u; i < PHX_ROUTE_MAX; i++) if (Table->Slots[i].Active) n++;
    return n;
}
static inline unsigned PhxRouteSourceCloneCount(const PHX_ROUTE_TABLE* Table, unsigned SourceId) {
    unsigned i, n = 0u;
    if (Table != 0 && SourceId < PHX_ROUTE_MAX)
        for (i = 0u; i < PHX_ROUTE_MAX; i++) if (Table->Slots[i].Active && Table->Slots[i].Desc.SourceId == SourceId) n++;
    return n;
}
#endif /* BC250_PHOENIX_ROUTE_ALLOC_H */
