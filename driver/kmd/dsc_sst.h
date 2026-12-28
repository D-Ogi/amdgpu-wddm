/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Offline direct SST selection for one current connector snapshot.
// The owner pins the immutable snapshot, serializes the operation and
// checks that its generation is still current during each I/O callback.
// Caller contract for selection and validation: keep the workspace and
// each writable object disjoint from one another and from all inputs.
// Reject identical plan pointers before clearing current to preserve the caller's selected plan.
// Read-only objects can refer to fields of the same snapshot.
#pragma once
#include "dsc_dml201.h"
#include "display_modes.h"

typedef struct BC250_DSC_SST_KEY {
    unsigned Generation;
    BC250_DSC_DML201_REQUEST Request;
    BC250_TARGET_TIMING Target, Recovery;
    unsigned ExtRead;
    unsigned char Base[16], Extended[16], Decoder[16];
} BC250_DSC_SST_KEY;

typedef struct BC250_DSC_SST_PLAN {
    BC250_DSC_SST_KEY Key;
    BC250_DSC_DML201_PLAN Mode;
} BC250_DSC_SST_PLAN;

// Recovery is the owner's known RGB8 mode on this attachment. Only a
// previously planned and advertised raw timing can serve that purpose.
static inline int Bc250DscSstRecovery(const BC250_SINK *sink,
    const BC250_TARGET_TIMING *recovery, unsigned limit)
{
    unsigned long i;
    if (!sink || !recovery || sink->Info.TargetCount>BC250_EDID_MAX_MODES ||
        !Bc250TargetTimingValid(recovery) ||
        recovery->PixelClockKhz>limit || recovery->PixelClockKhz>sink->MaxPixelClockKhz ||
        sink->TargetCount>BC250_EDID_MAX_MODES) return 0;
    for (i=0;i<sink->TargetCount;++i)
        if ((sink->TargetPlans[i]&BC250_SOURCE_PLAN_32) &&
            Bc250TargetTimingEqual(recovery,&sink->Targets[i])) break;
    if (i==sink->TargetCount) return 0;
    for (i=0;i<sink->Info.TargetCount;++i)
        if (Bc250TargetTimingEqual(recovery,&sink->Info.Targets[i])) return 1;
    return 0;
}

// Keep uncompressed RGB at the requested depth when it fits the receiver.
// A lower proposed rate must not force DSC on a raw-capable connection.
static inline int Bc250DscSstKey(const BC250_SINK *sink,
    unsigned generation, const BC250_DSC_DML201_REQUEST *request, unsigned hdr10,
    const BC250_TARGET_TIMING *recovery, BC250_DSC_SST_KEY *key)
{
    const unsigned char *link;
    unsigned limit;
    if (!key) return 0;
    memset(key,0,sizeof(*key));
    if (!generation || !sink || sink->Phase!=BC250_SINK_PHASE_READY || sink->AuxStatus ||
        sink->Status || sink->CleanupStatus ||
        !request || hdr10 || request->Pipe.SourceFormat!=BC250_DML201_SOURCE_RGB32 ||
        sink->Info.TargetCount>BC250_EDID_MAX_MODES || request->TargetIndex>=sink->Info.TargetCount)
        return 0;
    link=Bc250DscLinkCaps(sink);
    if (!link || sink->ExtCaps.ExtCapsRead>1u) return 0;
    limit=Bc250DpMaxPixelClockBpc(link,request->Pipe.OutputBpc);
    if (!limit || request->Pipe.PixelClockKhz<=limit ||
        !Bc250DscSstRecovery(sink,recovery,Bc250DpMaxPixelClockBpc(link,8u))) return 0;

    key->Generation=generation;
    key->Request=*request;
    key->Target=sink->Info.Targets[request->TargetIndex];
    key->Recovery=*recovery;
    key->ExtRead=sink->ExtCaps.ExtCapsRead;
    memcpy(key->Base,sink->Dpcd,sizeof(key->Base));
    if (key->ExtRead) memcpy(key->Extended,sink->ExtDpcd,sizeof(key->Extended));
    memcpy(key->Decoder,sink->DscDpcd,sizeof(key->Decoder));
    return 1;
}

// Select one current SST candidate. This arithmetic does not grant an
// engine or an attachment. Use the same FP context as the DML caller.
static inline int Bc250DscSelectSst(const BC250_DCN_CAPS *caps, const BC250_SINK *sink,
    unsigned generation, const BC250_DSC_DML201_REQUEST *request, unsigned hdr10,
    const BC250_TARGET_TIMING *recovery, void *workspace, size_t bytes, BC250_DSC_SST_PLAN *out)
{
    if (!out) return 0;
    memset(out,0,sizeof(*out));
    if (Bc250DscSstKey(sink,generation,request,hdr10,recovery,&out->Key) &&
        Bc250DscPlanDml201(caps,sink,request,workspace,bytes,&out->Mode)) return 1;
    memset(out,0,sizeof(*out));
    return 0;
}

// Revalidate before source setup and again before using the trained
// result. Keep both plans outside the kernel stack. On failure discard
// any previous link tuple.
static inline int Bc250DscSstCurrent(const BC250_DCN_CAPS *caps, const BC250_SINK *sink,
    unsigned generation, const BC250_DSC_DML201_REQUEST *request, unsigned hdr10,
    const BC250_TARGET_TIMING *recovery, const BC250_DSC_SST_PLAN *selected,
    void *workspace, size_t bytes, BC250_DSC_SST_PLAN *current, BC250_DP_DSC_TRAIN *link)
{
    if (!link) return 0;
    memset(link,0,sizeof(*link));
    if (!current || current==selected) return 0;
    memset(current,0,sizeof(*current));
    if (selected && generation==selected->Key.Generation &&
        Bc250DscSstKey(sink,generation,request,hdr10,recovery,&current->Key) &&
        !memcmp(&selected->Key,&current->Key,sizeof(current->Key)) &&
        Bc250DscDml201Training(caps,sink,request,&selected->Mode,workspace,bytes,&current->Mode,link))
        return 1;
    memset(current,0,sizeof(*current));
    return 0;
}

// Match only a successful single attempt to the freshly revalidated
// transport. A failed match needs teardown and a complete new plan.
// This report covers link training only. It cannot prove FEC or PPS.
static inline int Bc250DscSstTrained(const BC250_DP_DSC_TRAIN *link,
    const BC250_DP_TRAIN_RESULT *result)
{
    return link && result && link->Rate>=10u && link->PayloadKbps &&
        link->BudgetKbps==Bc250DpFecBudgetKbps(link->Rate,link->Lanes,link->ZeroDownspread) &&
        link->PayloadKbps<=link->BudgetKbps &&
        result->Status==BC250_DP_TRAIN_OK && !result->CleanupFailed &&
        result->Attempts==1 && result->Phase==3 && result->CrSamples && result->EqSamples &&
        result->FirstRate==link->Rate && result->Rate==link->Rate && result->Lanes==link->Lanes &&
        result->Tried[0].Rate==link->Rate && result->Tried[0].Phase==2 &&
        result->EqPattern>=2 && result->EqPattern<=4 && result->Tried[0].EqPattern==result->EqPattern &&
        !result->AmdResult && !result->Tried[0].AmdResult;
}
