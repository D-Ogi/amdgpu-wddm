/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Pure Display Stream Compression (DSC 1.2a) policy for DisplayPort SST and DP->HDMI 2.1 PCON.
// Strictly gated on Bc250DcnCapsDsc(Caps) (always refused whenever Caps->DscCount == 0, such as DCN 2.01).
// Header-only pure C, zero WDK headers, zero floating point; compiled identically in kernel and host tests.
#pragma once
#include "dcn_caps.h"
#include "pcon_policy.h"
#include "../shim/bc250_dp_dsc.h"
#include "../shim/bc250_dsc_pps.h"
#include <string.h>

enum BC250_DSC_PLAN_MODE {
    BC250_DSC_PLAN_NONE             = 0u, // Uncompressed (or DSC not needed)
    BC250_DSC_PLAN_DP_SST           = 1u, // Direct DP 1.4 SST sink decompression (DPCD 0x160 = 0x01)
    BC250_DSC_PLAN_PCON_DECOMPRESS  = 2u, // PCON decompresses DP DSC -> uncompressed FRL (0x160 = 0x01)
    BC250_DSC_PLAN_PCON_PASSTHROUGH = 3u  // PCON passes DP DSC -> HDMI 2.1 DSC sink (0x160 = 0x02)
};

typedef struct BC250_DSC_PLAN {
    unsigned Mode;                  // enum BC250_DSC_PLAN_MODE
    unsigned RxMode;                // enum BC250_DP_DSC_RX_MODE
    unsigned RequireFec;            // 1 on external DP 8b/10b SST links
    unsigned NumSlicesH, NumSlicesV;
    uint16_t SliceWidth, SliceHeight;
    uint16_t TargetBppX16;          // U6.4 compressed target bpp
    uint32_t LinkRateCode;          // DPCD LINK_BW_SET (6, 10, 20, 30)
    uint32_t Lanes;                 // 1, 2, or 4
    unsigned PconMinFrlGbps;        // required FRL lane total for PCON paths (0 for direct DP SST)
    uint64_t CompressedKbps;        // ceil(PixelClockKhz * bpp_x16 / 16) + slice overhead
    uint64_t AvailableLinkKbps;     // effective DP 8b/10b link capacity after FEC overhead
    BC250_DSC_PPS_CONFIG Pps;
} BC250_DSC_PLAN;

// Valid DP 1.4a 8b/10b LINK_BW_SET rate codes (RBR, HBR, HBR2, HBR3) and lane counts (1, 2, 4).
static inline int Bc250DscRateValid(uint32_t RateCode)
{
    return RateCode == 6u || RateCode == 10u || RateCode == 20u || RateCode == 30u;
}

static inline int Bc250DscLanesValid(uint32_t Lanes)
{
    return Lanes == 1u || Lanes == 2u || Lanes == 4u;
}

// Validates a progressive digital separate-sync timing for DSC planning (allows 4K@144 / 8K@60 clocks
// above the uncompressed DCN 2.01 ceiling while preventing zero/wrap hazards on HTotal and syncs).
static inline int Bc250DscTimingValid(const BC250_TARGET_TIMING *t)
{
    return t &&
           t->PixelClockKhz >= 25000ul && t->PixelClockKhz <= 6000000ul &&
           t->HActive >= 640ul && t->HActive <= 16384ul &&
           t->VActive >= 480ul && t->VActive <= 16384ul &&
           t->HBlank >= 1ul && t->HBlank <= 8192ul &&
           t->VBlank >= 1ul && t->VBlank <= 8192ul &&
           t->HSyncOffset > 0ul && t->HSyncOffset < t->HBlank &&
           t->HSyncWidth > 0ul && t->HSyncWidth <= t->HBlank - t->HSyncOffset &&
           t->VSyncOffset > 0ul && t->VSyncOffset < t->VBlank &&
           t->VSyncWidth > 0ul && t->VSyncWidth <= t->VBlank - t->VSyncOffset &&
           !(t->Flags & 0x80u) && (t->Flags & 0x18u) == 0x18u;
}

// Conservative DP 1.4 8b/10b effective payload capacity in kbps with 2.4% FEC overhead (976/1000).
static inline uint64_t Bc250DscDpFecAvailKbps(uint32_t RateCode, uint32_t Lanes)
{
    uint64_t rawKbps;
    if (!Bc250DscRateValid(RateCode) || !Bc250DscLanesValid(Lanes)) return 0ull;
    rawKbps = (uint64_t)RateCode * 27000ull * 8ull * (uint64_t)Lanes;
    return (rawKbps * 976ull) / 1000ull;
}

// DP 1.4 DSC per-slice EOC/padding overhead in kbps: ceil(NumSlicesH * 256 * PixelClockKhz / HTotal).
static inline uint64_t Bc250DscSliceOverheadKbps(unsigned NumSlicesH, unsigned long PixelClockKhz,
    unsigned long HTotal)
{
    if (!NumSlicesH || !PixelClockKhz || !HTotal) return 0ull;
    return ((uint64_t)NumSlicesH * 256ull * (uint64_t)PixelClockKhz + (uint64_t)HTotal - 1ull) / (uint64_t)HTotal;
}

// Picks the smallest slice height >= min(108, VActive) that evenly divides VActive (and is even for 4:2:0).
static inline uint16_t Bc250DscPickSliceHeight(unsigned long VActive, int Native420)
{
    unsigned long start, h;
    if (VActive < 8ul || VActive > 0xFFFFul) return 0u;
    start = VActive < 108ul ? VActive : 108ul;
    if (Native420 && (start & 1ul)) start++;
    for (h = start; h <= VActive; h += (Native420 ? 2ul : 1ul)) {
        if ((VActive % h) == 0ul && h >= 8ul) return (uint16_t)h;
    }
    return 0u;
}

// Common BPP step quantum in 1/16 bpp units (1, 2, 4, 8, or 16) supported by both encoder (1/16) and sink.
static inline uint16_t Bc250DscStepX16(unsigned SinkBppIncDiv)
{
    switch (SinkBppIncDiv) {
    case 16u: return 1u;
    case 8u:  return 2u;
    case 4u:  return 4u;
    case 2u:  return 8u;
    case 1u:  return 16u;
    default:  return 0u;
    }
}

// Helper: evaluates DSC compression feasibility for a single decoder capability target (direct DP sink,
// PCON decompressor, or downstream HDMI 2.1 DSC sink via PCON pass-through) over an already-bounded DP link.
static inline int Bc250DscSolveTarget(const BC250_DCN_CAPS *Caps, const BC250_DP_DSC_CAPS *Dec,
    const BC250_TARGET_TIMING *Timing, unsigned WireBpc, uint32_t LinkRateCode, uint32_t Lanes,
    uint64_t MaxTransportKbps, unsigned PlanMode, unsigned RxMode, unsigned PconMinFrlGbps,
    BC250_DSC_PLAN *Out)
{
    static const unsigned kSliceOrder[] = { 1u, 2u, 4u, 6u, 8u, 10u, 12u, 16u, 20u, 24u };
    uint32_t oneEngMask, twoEngMask = 0u, encSliceMask, commonMask, maxSliceW, sinkSliceTpMps;
    unsigned long hTotal;
    unsigned i, chosenSlices = 0u, lbDepth, maxEngines;
    int needTwoEngines;
    uint16_t sliceW, sliceH, stepX16, minBppX16, maxBppX16, targetBppX16;
    uint64_t availDpKbps, effLimitKbps, overheadKbps, fitBppX16, compKbps;
    BC250_DSC_PPS_INPUT ppsIn;

    if (!Caps || !Dec || !Dec->Valid || !Timing || !Out) return 0;
    if (Caps->DscCount == 0u || !Caps->DscMaxSliceWidth || !Caps->DscLineBufBitDepth ||
        !Caps->DscMaxThroughputMps || !Caps->DscSlicesPerEngineMask)
        return 0;
    if (WireBpc != 8u && WireBpc != 10u && WireBpc != 12u) return 0;
    if (!Bc250DscTimingValid(Timing)) return 0;

    // Color format (RGB 4:4:4) and depth check.
    if (!(Dec->ColorFormats & BC250_DSC_FMT_RGB)) return 0;
    if (WireBpc == 8u && !(Dec->ColorDepths & BC250_DSC_DEPTH_8BPC)) return 0;
    if (WireBpc == 10u && !(Dec->ColorDepths & BC250_DSC_DEPTH_10BPC)) return 0;
    if (WireBpc == 12u && !(Dec->ColorDepths & BC250_DSC_DEPTH_12BPC)) return 0;

    // Branch overall throughput & line width ceilings (DPCD 0x0A0..0x0A2).
    if (Dec->BranchMaxLineWidth > 0u && Timing->HActive > (unsigned long)Dec->BranchMaxLineWidth) return 0;
    if (Dec->BranchOverallThroughput0Mps > 0u &&
        (uint64_t)Timing->PixelClockKhz > (uint64_t)Dec->BranchOverallThroughput0Mps * 1000ull)
        return 0;

    // Enforce encoder total throughput (single engine or 2-engine ODM combine when DscCount >= 2).
    // Caps->DscMaxThroughputMps is peak pixel rate per DSC engine, NOT per slice.
    maxEngines = (Caps->DscCount >= 2u) ? 2u : 1u;
    if ((uint64_t)Timing->PixelClockKhz > (uint64_t)maxEngines * (uint64_t)Caps->DscMaxThroughputMps * 1000ull)
        return 0;
    needTwoEngines = ((uint64_t)Timing->PixelClockKhz > (uint64_t)Caps->DscMaxThroughputMps * 1000ull) ? 1 : 0;

    // Build single-engine and 2-engine ODM-combined slice masks (each engine handles n/2 slices in 2-engine mode).
    oneEngMask = Caps->DscSlicesPerEngineMask;
    if (Caps->DscCount >= 2u) {
        for (i = 1u; i <= 12u; ++i) {
            if (oneEngMask & BC250_DSC_SLICE_BIT(i)) twoEngMask |= BC250_DSC_SLICE_BIT(i * 2u);
        }
    }
    encSliceMask = needTwoEngines ? twoEngMask : (oneEngMask | twoEngMask);
    commonMask = encSliceMask & Dec->SliceCountMask;
    if (!commonMask) return 0;

    maxSliceW = Caps->DscMaxSliceWidth < Dec->MaxSliceWidth ? Caps->DscMaxSliceWidth : Dec->MaxSliceWidth;
    sinkSliceTpMps = Dec->ThroughputMode0Mps;
    if (sinkSliceTpMps == 0u) return 0;

    // Pick minimum horizontal slice count meeting divisibility, max slice width, and sink per-slice throughput.
    for (i = 0u; i < (sizeof(kSliceOrder) / sizeof(kSliceOrder[0])); ++i) {
        unsigned n = kSliceOrder[i];
        uint64_t slicePixKhz;
        if (!(commonMask & BC250_DSC_SLICE_BIT(n))) continue;
        if ((Timing->HActive % (unsigned long)n) != 0ul) continue;
        if ((Timing->HActive / (unsigned long)n) > (unsigned long)maxSliceW) continue;
        slicePixKhz = ((uint64_t)Timing->PixelClockKhz + (uint64_t)n - 1ull) / (uint64_t)n;
        if (slicePixKhz > (uint64_t)sinkSliceTpMps * 1000ull) continue;
        chosenSlices = n;
        break;
    }
    if (!chosenSlices) return 0;

    sliceW = (uint16_t)(Timing->HActive / (unsigned long)chosenSlices);
    sliceH = Bc250DscPickSliceHeight(Timing->VActive, 0);
    if (!sliceW || !sliceH) return 0;

    availDpKbps = Bc250DscDpFecAvailKbps(LinkRateCode, Lanes);
    if (!availDpKbps) return 0;
    effLimitKbps = availDpKbps;
    if (MaxTransportKbps > 0ull && MaxTransportKbps < effLimitKbps) effLimitKbps = MaxTransportKbps;

    hTotal = Timing->HActive + Timing->HBlank;
    if (hTotal <= Timing->HActive) return 0;
    overheadKbps = Bc250DscSliceOverheadKbps(chosenSlices, Timing->PixelClockKhz, hTotal);
    if (overheadKbps >= effLimitKbps) return 0;

    stepX16 = Bc250DscStepX16(Dec->BppIncrementDiv);
    if (!stepX16) return 0;

    minBppX16 = 8u * 16u;
    maxBppX16 = 16u * 16u; // AMD DC interoperability ceiling (16.0 bpp)
    if (WireBpc * 3u * 16u < (unsigned)maxBppX16) maxBppX16 = (uint16_t)(WireBpc * 3u * 16u);
    if (Dec->EdpMaxBppX16 > 0u && Dec->EdpMaxBppX16 < maxBppX16) maxBppX16 = Dec->EdpMaxBppX16;

    // Optional HDMI 2.1 HF-SCDS total chunk byte ceiling across all slices per line.
    if (Dec->MaxTotalChunkBytes > 0u) {
        uint64_t maxChunkBytesPerSlice = (uint64_t)Dec->MaxTotalChunkBytes / (uint64_t)chosenSlices;
        uint64_t chunkBppX16 = (maxChunkBytesPerSlice * 128ull) / (uint64_t)sliceW;
        if (chunkBppX16 < (uint64_t)maxBppX16) maxBppX16 = (uint16_t)chunkBppX16;
    }

    fitBppX16 = ((effLimitKbps - overheadKbps) * 16ull) / (uint64_t)Timing->PixelClockKhz;
    if (fitBppX16 > (uint64_t)maxBppX16) fitBppX16 = (uint64_t)maxBppX16;
    fitBppX16 = (fitBppX16 / (uint64_t)stepX16) * (uint64_t)stepX16;
    if (fitBppX16 < (uint64_t)minBppX16) return 0;
    targetBppX16 = (uint16_t)fitBppX16;

    compKbps = ((uint64_t)Timing->PixelClockKhz * (uint64_t)targetBppX16 + 15ull) / 16ull + overheadKbps;
    if (compKbps > effLimitKbps) {
        if (targetBppX16 < (uint16_t)(minBppX16 + stepX16)) return 0;
        targetBppX16 = (uint16_t)(targetBppX16 - stepX16);
        compKbps = ((uint64_t)Timing->PixelClockKhz * (uint64_t)targetBppX16 + 15ull) / 16ull + overheadKbps;
        if (compKbps > effLimitKbps) return 0;
    }

    lbDepth = Caps->DscLineBufBitDepth < Dec->LineBufBitDepth ? Caps->DscLineBufBitDepth : Dec->LineBufBitDepth;
    if (Dec->VersionMinor == 1u && lbDepth > 13u) lbDepth = 13u;
    if (lbDepth < 8u || lbDepth > 16u) return 0;

    memset(&ppsIn, 0, sizeof(ppsIn));
    ppsIn.PicWidth = (uint16_t)Timing->HActive;
    ppsIn.PicHeight = (uint16_t)Timing->VActive;
    ppsIn.SliceWidth = sliceW;
    ppsIn.SliceHeight = sliceH;
    ppsIn.TargetBppX16 = targetBppX16;
    ppsIn.BitsPerComponent = (uint8_t)WireBpc;
    ppsIn.LineBufDepth = (lbDepth == 16u) ? 0u : (uint8_t)lbDepth;
    ppsIn.VersionMinor = (uint8_t)(Dec->VersionMinor == 1u ? 1u : 2u);
    ppsIn.PixelFormat = BC250_DSC_PIXFMT_RGB;
    ppsIn.BlockPredEnable = Dec->BlockPredSupported ? 1u : 0u;
    ppsIn.VbrEnable = 0u;

    memset(Out, 0, sizeof(*Out));
    if (!Bc250DscComputeConfig(&ppsIn, &Out->Pps)) {
        memset(Out, 0, sizeof(*Out));
        return 0;
    }

    Out->Mode = PlanMode;
    Out->RxMode = RxMode;
    Out->RequireFec = 1u;
    Out->NumSlicesH = chosenSlices;
    Out->NumSlicesV = (unsigned)(Timing->VActive / (unsigned long)sliceH);
    Out->SliceWidth = sliceW;
    Out->SliceHeight = sliceH;
    Out->TargetBppX16 = targetBppX16;
    Out->LinkRateCode = LinkRateCode;
    Out->Lanes = Lanes;
    Out->PconMinFrlGbps = PconMinFrlGbps;
    Out->CompressedKbps = compKbps;
    Out->AvailableLinkKbps = availDpKbps;
    return 1;
}

// A failed FRL test does not identify a direct receiver. Check the original
// topology as well as the effective caps, which can come from DPCD 0x2200.
// An extended PCON link budget also requires a consistent converter route.
static inline int Bc250DscRouteValid(const BC250_SINK *Sink, const unsigned char *Effective, int IsPcon)
{
    unsigned baseType;
    if (!Sink || !Effective) return 0;
    if (!Bc250DpRevAtLeast14(Effective, NULL)) return 0;
    // Use the training parser to reject unknown revisions and invalid AUX intervals.
    if (!Bc250DpMaxPixelClockBpc(Effective, 8u)) return 0;
    if (Bc250DpExtCapsPresent(Sink->Dpcd) && Effective == Sink->Dpcd) return 0;
    (void)Bc250DpDownstreamLimit(Sink->Dpcd, NULL, &baseType);
    if (IsPcon) {
        return baseType != BC250_DP_DOWNSTREAM_NONE && Sink->ExtCaps.PconMaxFrlGbps > 0u &&
               Bc250DpPconMaxFrlGbps(Effective, Sink->DownstreamPort, Sink->DownstreamType) ==
                   Sink->ExtCaps.PconMaxFrlGbps;
    }
    return baseType == BC250_DP_DOWNSTREAM_NONE && !Bc250DpDownstreamPortReadable(Effective) &&
           !Sink->DownstreamRead && Sink->DownstreamType == BC250_DP_DOWNSTREAM_NONE &&
           !Sink->DownstreamKhz && !Sink->ExtCaps.PconMaxFrlGbps;
}

// Plans whether Timing at WireBpc over Sink needs DSC 1.2a.
// Returns 1 with Out->Mode == BC250_DSC_PLAN_NONE when the mode fits uncompressed.
// Returns 1 with Out->Mode != BC250_DSC_PLAN_NONE when DSC is admitted (DscCount > 0), required, and valid.
// Returns 0 when the mode does not fit uncompressed AND DSC is refused (including every DscCount == 0 ASIC).
static inline int Bc250DscPlanMode(const BC250_DCN_CAPS *Caps, const BC250_SINK *Sink,
    const BC250_TARGET_TIMING *Timing, unsigned WireBpc, int Hdr10,
    unsigned RateLimit, unsigned PconFrlCeilingGbps, int PconFrlBlocked, BC250_DSC_PLAN *Out)
{
    uint32_t maxRate, maxLanes, effRate;
    uint64_t reqUncompKbps, rawDpKbps;
    const unsigned char *effCaps;
    int isPcon, validPcon, present, valid;
    BC250_PCON_PLAN pconUncomp;

    if (!Out) return 0;
    memset(Out, 0, sizeof(*Out));
    if (!Sink || Sink->Kind != BC250_SINK_DP || !Bc250DscTimingValid(Timing)) return 0;
    if (WireBpc != 8u && WireBpc != 10u && WireBpc != 12u) return 0;
    if (RateLimit > 0u && !Bc250DscRateValid(RateLimit)) return 0;

    // CEC can fill ExtDpcd after the feature decode. Keep the base raw
    // budget in that case. Only the feature decode can select a new budget.
    present = Bc250DpExtCapsPresent(Sink->Dpcd);
    valid = Bc250DpExtCapsValid(Sink->Dpcd, Sink->ExtDpcd);
    if ((Sink->ExtCaps.ExtCapsRead && !valid) || (valid && !present)) return 0;
    effCaps = Sink->ExtCaps.ExtCapsRead ? Sink->ExtDpcd : Sink->Dpcd;
    if (!Bc250DpMaxPixelClockBpc(effCaps, 8u)) return 0;
    maxRate = (uint32_t)effCaps[1];
    maxLanes = (uint32_t)(effCaps[2] & 0x1Fu);
    if (!Bc250DscRateValid(maxRate) || !Bc250DscLanesValid(maxLanes)) return 0;
    effRate = (RateLimit > 0u && RateLimit < maxRate) ? RateLimit : maxRate;

    reqUncompKbps = (uint64_t)Timing->PixelClockKhz * (uint64_t)WireBpc * 3ull;
    rawDpKbps = (uint64_t)effRate * 27000ull * 8ull * (uint64_t)maxLanes;

    isPcon = Bc250PconCapable(Sink);
    if (!isPcon) {
        // A DP budget that fits needs no DSC. The receiver can still be a branch.
        if (reqUncompKbps <= rawDpKbps) {
            Out->Mode = BC250_DSC_PLAN_NONE;
            Out->RxMode = BC250_DP_DSC_RX_DISABLE;
            Out->LinkRateCode = effRate;
            Out->Lanes = maxLanes;
            return 1;
        }
        // Hard silicon gate: DscCount == 0 (DCN 2.01 / BC-250) always fails closed here.
        if (!Bc250DcnCapsDsc(Caps)) return 0;
        if (!Caps->SupportsDpFec || !Sink->ExtCaps.FecCapable) return 0;
        if (!Sink->DscCaps.Valid || !Sink->DscCaps.DecompressionSupported) return 0;
        if (!Bc250DscRouteValid(Sink, effCaps, isPcon)) return 0;
        return Bc250DscSolveTarget(Caps, &Sink->DscCaps, Timing, WireBpc, effRate, maxLanes,
            0ull, BC250_DSC_PLAN_DP_SST, BC250_DP_DSC_RX_DECOMPRESS, 0u, Out);
    }

    // PCON path: uncompressed (TMDS / uncompressed FRL / PCON 4:2:0) always wins first.
    validPcon = Bc250DscRouteValid(Sink, effCaps, isPcon);
    if (WireBpc <= 10u && (effCaps == Sink->Dpcd || validPcon) &&
        Bc250PconPlanModeWithCaps(Sink, effCaps, Timing, WireBpc, Hdr10,
            PconFrlCeilingGbps, PconFrlBlocked, &pconUncomp) &&
        reqUncompKbps <= rawDpKbps) {
        Out->Mode = BC250_DSC_PLAN_NONE;
        Out->RxMode = BC250_DP_DSC_RX_DISABLE;
        Out->LinkRateCode = effRate;
        Out->Lanes = maxLanes;
        return 1;
    }

    // PCON DSC requires both PCON and hardware DSC engines (always refused when DscCount == 0).
    // Both PCON DSC paths emit RGB 4:4:4, so HDR10 requires sink BT2020_RGB colorimetry.
    if (!Bc250DcnCapsPconDsc(Caps) || !validPcon) return 0;
    if (!Caps->SupportsDpFec || !Sink->ExtCaps.FecCapable) return 0;
    if (!Sink->DscCaps.Valid) return 0;
    if (Hdr10 && !(Sink->Info.ColorimetryFlags & BC250_EDID_COLOR_BT2020_RGB)) return 0;

    // Path A: PCON Decompressor (DP link compressed -> PCON decompresses to uncompressed HDMI FRL).
    {
        unsigned maxFrl = Bc250PconMaxFrlGbps(Sink, PconFrlCeilingGbps, PconFrlBlocked);
        unsigned minFrlUncomp = Bc250PconMinFrlForKbps(reqUncompKbps);
        if (Sink->DscCaps.DecompressionSupported && maxFrl > 0u &&
            minFrlUncomp > 0u && minFrlUncomp <= maxFrl &&
            (WireBpc == 8u || (WireBpc == 10u && Bc250PconSupports10Bpc(Sink) && Sink->Info.HdmiDc30bit))) {
            if (Bc250DscSolveTarget(Caps, &Sink->DscCaps, Timing, WireBpc, effRate, maxLanes,
                    0ull, BC250_DSC_PLAN_PCON_DECOMPRESS, BC250_DP_DSC_RX_DECOMPRESS, minFrlUncomp, Out)) {
                return 1;
            }
        }
    }

    // Path B: PCON DSC Pass-Through (GPU compresses for downstream HDMI 2.1 DSC sink).
    if (Sink->DscCaps.PassthroughSupported && Sink->Info.HfDsc1p2 && Sink->Info.HfDscMaxFrlGbps > 0ul) {
        BC250_DP_DSC_CAPS hdmiDec;
        unsigned maxDscFrl = Bc250PconMaxFrlGbps(Sink, PconFrlCeilingGbps, PconFrlBlocked);
        if ((unsigned)Sink->Info.HfDscMaxFrlGbps < maxDscFrl)
            maxDscFrl = (unsigned)Sink->Info.HfDscMaxFrlGbps;
        if (maxDscFrl > 0u &&
            Bc250DpDscCapsFromHfScds(&Sink->Info, Sink->DscBranchRead ? Sink->DscBranchDpcd : NULL, &hdmiDec)) {
            uint64_t frlCapKbps = Bc250PconFrlEffectiveKbps(maxDscFrl);
            if (Bc250DscSolveTarget(Caps, &hdmiDec, Timing, WireBpc, effRate, maxLanes,
                    frlCapKbps, BC250_DSC_PLAN_PCON_PASSTHROUGH, BC250_DP_DSC_RX_PASSTHROUGH,
                    maxDscFrl, Out)) {
                unsigned minFrlComp = Bc250PconMinFrlForKbps(Out->CompressedKbps);
                if (minFrlComp > 0u && minFrlComp <= maxDscFrl) {
                    Out->PconMinFrlGbps = minFrlComp;
                    return 1;
                }
                memset(Out, 0, sizeof(*Out));
            }
        }
    }

    return 0;
}
