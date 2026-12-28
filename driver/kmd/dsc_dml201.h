/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Match one current DP receiver, a compressed payload and the DML20 timing.
// This is an offline check. It cannot grant an engine or start a stream.
#pragma once
#include "dsc_policy.h"
#include "../shim/bc250_dml201.h"

typedef struct BC250_DSC_DML201_REQUEST {
    BC250_DML201_INPUT Pipe;
    unsigned TargetIndex;        // Unfiltered EDID timing in this discovery
    unsigned ExternalSst;        // Positive source identification, not inferred from DP
    unsigned InputBpc;           // Depth at the encoder
    unsigned LinkRateCode;       // Explicit candidate, including on a retry
} BC250_DSC_DML201_REQUEST;

typedef struct BC250_DSC_DML201_PLAN {
    BC250_DSC_PLAN Transport;
    BC250_DSC_PPS_SDP Packet;
    BC250_DML201_DSC_PLAN Display;
    uint64_t BudgetKbps;         // After FEC and link spread
} BC250_DSC_DML201_PLAN;

static inline int Bc250DscDml201Receiver(const BC250_SINK *sink)
{
    BC250_DP_DSC_CAPS decoded;
    // The parser clears the entire result, including padding. Do not mix
    // stored capabilities with a newer or incomplete receiver read.
    return sink && sink->Kind==BC250_SINK_DP && !sink->Status && !sink->CleanupStatus &&
        (sink->Info.Reason==BC250_EDID_OK || sink->Info.Reason==BC250_EDID_EXTENSION_DROPPED) &&
        sink->Adapter.type==BC250_ADAPTER_UNKNOWN && sink->ExtCaps.FecCapable &&
        sink->DscDpcdRead && !sink->DscBranchRead && sink->ExtCaps.DscDecompression &&
        Bc250DpDscParseDpcd(sink->DscDpcd,NULL,&decoded) &&
        decoded.VersionMajor==1 && decoded.VersionMinor==2 && decoded.DecompressionSupported &&
        !memcmp(&decoded,&sink->DscCaps,sizeof(decoded));
}

static inline int Bc250DscDml201Timing(const BC250_TARGET_TIMING *t, const BC250_DML201_INPUT *p)
{
    return Bc250TargetTimingValid(t) && t->PixelClockKhz==p->PixelClockKhz &&
        t->HActive==p->HActive && t->HActive+t->HBlank==p->HTotal &&
        t->VActive==p->VActive && t->VActive+t->VBlank==p->VTotal &&
        t->HSyncOffset==p->HFrontPorch && t->HSyncWidth==p->HSyncWidth &&
        t->VSyncOffset==p->VFrontPorch && t->VSyncWidth==p->VSyncWidth;
}

static inline int Bc250DscDml201Payload(const BC250_DCN_CAPS *caps, const BC250_DP_DSC_CAPS *dec,
    const BC250_DSC_DML201_REQUEST *request, const BC250_DSC_PLAN *t)
{
    const BC250_DML201_INPUT *p=&request->Pipe;
    const BC250_DSC_PPS_CONFIG *pps=&t->Pps;
    unsigned depth=caps->DscLineBufBitDepth;
    if (depth>dec->LineBufBitDepth) depth=dec->LineBufBitDepth;
    return t->Mode==BC250_DSC_PLAN_DP_SST && t->RxMode==BC250_DP_DSC_RX_DECOMPRESS &&
        t->RequireFec && t->LinkRateCode==request->LinkRateCode && t->Lanes==p->DpLanes &&
        // Compare the required RC buffer in bits with the reported bytes.
        // The PPS rc_model_size field alone does not include the HRD delay.
        pps->RcBits<=(uint64_t)dec->RcBufferBytes*8u &&
        pps->BitsPerComponent==p->OutputBpc && pps->BitsPerPixelX16==t->TargetBppX16 &&
        pps->DscVersionMajor==1 && pps->DscVersionMinor==2 &&
        pps->LineBufDepth==(depth&15u) && pps->ConvertRgb && !pps->VbrEnable &&
        !pps->Simple422 && !pps->Native422 && !pps->Native420 &&
        pps->PicWidth==p->HActive && pps->PicHeight==p->VActive &&
        pps->SliceWidth==t->SliceWidth && pps->SliceHeight==t->SliceHeight &&
        t->NumSlicesH*t->SliceWidth==p->HActive && t->NumSlicesV*t->SliceHeight==p->VActive &&
        pps->SliceChunkSize*128u==(unsigned)t->SliceWidth*t->TargetBppX16;
}

// A fallback can lower both link rate and lane count. Bound each by the
// current receiver. Do not select DSC for a candidate that can carry RGB.
static inline int Bc250DscDml201Link(const BC250_SINK *sink,
    const BC250_DSC_DML201_REQUEST *request, const BC250_TARGET_TIMING *timing)
{
    const unsigned char *link=Bc250DscLinkCaps(sink);
    unsigned rate=request->LinkRateCode, lanes=request->Pipe.DpLanes;
    return link && !Bc250PconCapable(sink) && Bc250DscRouteValid(sink,link,0) &&
        Bc250DscRateValid(rate) && rate>=10u && rate<=link[1] &&
        Bc250DscLanesValid(lanes) && lanes<=(link[2]&0x1Fu) &&
        Bc250DscRgbKbps(timing,request->Pipe.OutputBpc)>(uint64_t)rate*27000u*8u*lanes;
}

// Check one SDR RGB timing without changing a link. Use the original
// EDID list, before the raw bandwidth filter. A caller that activates a
// mode also needs a live connection, a raw recovery mode and proof of
// the actual engine and link. This arithmetic check grants none of them.
// The caller supplies the same floating-point context as Bc250Dml201Plan.
static inline int Bc250DscPlanDml201(const BC250_DCN_CAPS *caps, const BC250_SINK *sink,
    const BC250_DSC_DML201_REQUEST *request, void *workspace, size_t bytes, BC250_DSC_DML201_PLAN *out)
{
    const BC250_TARGET_TIMING *timing;
    BC250_DML201_DSC_INPUT d;
    BC250_DP_DSC_CAPS common;
    BC250_DSC_PLAN *t;
    if (!out) return 0;
    memset(out,0,sizeof(*out));
    if (!caps || caps->Version!=BC250_DCN_2_01 || caps->DscCount!=1 ||
        caps->Dsc!=BC250_DCN_FEAT_PROVEN || !request || request->ExternalSst!=1 ||
        !caps->SupportsDpFec || !Bc250DscDml201Receiver(sink) ||
        sink->Info.TargetCount>BC250_EDID_MAX_MODES || request->TargetIndex>=sink->Info.TargetCount)
        return 0;
    timing=&sink->Info.Targets[request->TargetIndex];
    if (!Bc250DscDml201Timing(timing,&request->Pipe) ||
        timing->HActive>caps->MaxTargetWidth || timing->VActive>caps->MaxTargetHeight ||
        request->Pipe.OutputBpc>caps->MaxWireBpc ||
        (request->Pipe.OutputBpc==10 && !Bc250DcnCapsHdr10(caps)) ||
        !Bc250DscDml201Link(sink,request,timing)) return 0;

    // Restrict the search to tuples the model can represent. All valid
    // receiver steps include whole bpp. The general solver prefers fewer
    // slices, which could exclude the only usable count on a wide link.
    common=sink->DscCaps;
    if (!Bc250DscStepX16(common.BppIncrementDiv)) return 0;
    common.BppIncrementDiv=1;
    common.SliceCountMask&=BC250_DSC_SLICE_BIT(Bc250Dml201DscSlices(timing->PixelClockKhz));

    // Bound the solver before it chooses bpp. Require byte-aligned
    // chunks so no additional rounded payload can escape the budget.
    t=&out->Transport;
    out->BudgetKbps=Bc250DpFecBudgetKbps(request->LinkRateCode,request->Pipe.DpLanes,
        request->Pipe.ZeroDownspread);
    if (!out->BudgetKbps) goto refuse;
    if (!Bc250DscSolveTarget(caps,&common,timing,request->Pipe.OutputBpc,
            request->LinkRateCode,request->Pipe.DpLanes,out->BudgetKbps,
            BC250_DSC_PLAN_DP_SST,BC250_DP_DSC_RX_DECOMPRESS,0,t) ||
        !Bc250DscDml201Payload(caps,&sink->DscCaps,request,t) ||
        !Bc250DscBuildDpPpsSdp(&t->Pps,&out->Packet)) goto refuse;

    d.EngineCount=caps->DscCount;
    d.LinkRateCode=t->LinkRateCode;
    d.InputBpc=request->InputBpc;
    d.TargetBppX16=t->TargetBppX16;
    d.Slices=t->NumSlicesH;
    if (Bc250Dml201PlanDsc(&request->Pipe,&d,workspace,bytes,&out->Display)==BC250_DML201_OK)
        return 1;
refuse:
    memset(out,0,sizeof(*out));
    return 0;
}

// Re-evaluate the exact timing against the current receiver before source setup.
// The caller owns the connection generation and the workspace. Keep both plan
// buffers off the kernel stack. Compare all fields, including the PPS and DLG.
// Bc250DscPlanDml201 clears both the structure and its padding before use.
static inline int Bc250DscDml201Training(const BC250_DCN_CAPS *caps, const BC250_SINK *sink,
    const BC250_DSC_DML201_REQUEST *request, const BC250_DSC_DML201_PLAN *selected,
    void *workspace, size_t bytes, BC250_DSC_DML201_PLAN *current, BC250_DP_DSC_TRAIN *out)
{
    const BC250_DSC_PLAN *t;
    if (!out) return 0;
    memset(out,0,sizeof(*out));
    if (!selected || !current || current==selected ||
        !Bc250DscPlanDml201(caps,sink,request,workspace,bytes,current) ||
        memcmp(selected,current,sizeof(*current))) return 0;
    t=&current->Transport;
    out->Rate=t->LinkRateCode;
    out->Lanes=t->Lanes;
    out->ZeroDownspread=request->Pipe.ZeroDownspread;
    out->PayloadKbps=t->CompressedKbps;
    out->BudgetKbps=current->BudgetKbps;
    return 1;
}
