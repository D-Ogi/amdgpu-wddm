/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Pure DP 1.4 -> HDMI 2.1 Protocol Converter (PCON) policy: uncompressed FRL rate selection,
// TMDS vs FRL admission, optional PCON-side RGB->YCbCr 4:2:0 conversion, and sink clock-limit lifting.
// Header-only pure C, zero WDK headers, compiled in both kernel and host tests.
#pragma once
#include "../shim/bc250_atom_types.h"
#include "../shim/bc250_sink.h"

enum BC250_PCON_MODE {
    BC250_PCON_MODE_NONE = 0, // Not a DP->HDMI 2.1 FRL PCON
    BC250_PCON_MODE_TMDS = 1, // PCON stays in HDMI TMDS mode (clock fits TMDS ceiling)
    BC250_PCON_MODE_FRL  = 2  // PCON operates in HDMI 2.1 FRL mode (uncompressed)
};

enum BC250_PCON_COLOR_CONV {
    BC250_PCON_COLOR_CONV_NONE      = 0, // RGB 4:4:4 pass-through (no PCON color conversion)
    BC250_PCON_COLOR_CONV_BT709_420 = 1, // PCON converts RGB 4:4:4 -> YCbCr 4:2:0 (BT.709, SDR)
    BC250_PCON_COLOR_CONV_BT2020_420 = 2 // PCON converts RGB 4:4:4 -> YCbCr 4:2:0 (BT.2020, HDR10)
};

typedef struct BC250_PCON_PLAN {
    unsigned Mode;                // enum BC250_PCON_MODE
    unsigned ColorConv;           // enum BC250_PCON_COLOR_CONV
    unsigned SourceCtl;           // 1 = source-controlled FRL (0x305A/0x305B), 0 = autonomous
    unsigned TmdsFallbackAllowed; // 1 = mode can safely fall back to TMDS if FRL fails
    unsigned MinFrlGbps;          // minimum FRL lane total (9, 18, 24, 32, 40, or 48 Gbps)
    unsigned MaxFrlGbps;          // maximum FRL lane total (<= min(PCON, sink, attachment ceiling))
    uint64_t RequiredKbps;        // uncompressed video payload rate in kbps
    unsigned long TmdsClockKhz;   // equivalent TMDS character clock in kHz
    unsigned long MaxTmdsKhz;     // effective PCON + sink TMDS ceiling in kHz
} BC250_PCON_PLAN;

// HDMI 2.1 FRL rate ladder (total link bandwidth in Gbps):
//   code 1 = 3x3 (9G), 2 = 3x6 (18G), 3 = 4x6 (24G), 4 = 4x8 (32G), 5 = 4x10 (40G), 6 = 4x12 (48G).
static inline unsigned Bc250PconFrlCodeFromGbps(unsigned Gbps)
{
    switch (Gbps) {
    case 9u:  return 1u;
    case 18u: return 2u;
    case 24u: return 3u;
    case 32u: return 4u;
    case 40u: return 5u;
    case 48u: return 6u;
    default:  return 0u;
    }
}

static inline unsigned Bc250PconFrlGbpsFromCode(unsigned Code)
{
    static const unsigned table[7] = { 0u, 9u, 18u, 24u, 32u, 40u, 48u };
    return Code < 7u ? table[Code] : 0u;
}

// Next lower FRL step below Gbps (0 when Gbps <= 9 or unknown).
static inline unsigned Bc250PconFrlLowerGbps(unsigned Gbps)
{
    unsigned code = Bc250PconFrlCodeFromGbps(Gbps);
    return code > 1u ? Bc250PconFrlGbpsFromCode(code - 1u) : 0u;
}

// Bitmask for DPCD 0x305B (DP_PCON_HDMI_LINK_CONFIG_2) covering all rates in [MinGbps, MaxGbps].
static inline uint8_t Bc250PconFrlMaskRange(unsigned MinGbps, unsigned MaxGbps)
{
    unsigned lo = Bc250PconFrlCodeFromGbps(MinGbps);
    unsigned hi = Bc250PconFrlCodeFromGbps(MaxGbps);
    uint8_t mask = 0u;
    unsigned c;
    if (!lo || !hi || lo > hi) return 0u;
    for (c = lo; c <= hi; ++c) mask = (uint8_t)(mask | (1u << (c - 1u)));
    return mask;
}

// Conservative integer uncompressed FRL payload capacity in kbps.
// HDMI 2.1 uses 16b/18b encoding (88.89%) minus RS/SR/map/clock-tolerance and audio packet margin
// (aligned with Linux AMD DC link_validation.c). 83% of raw wire rate keeps integer-only math
// conservative: 9G->7.47, 18G->14.94, 24G->19.92, 32G->26.56, 40G->33.20, 48G->39.84 Gbps.
static inline uint64_t Bc250PconFrlEffectiveKbps(unsigned Gbps)
{
    if (!Bc250PconFrlCodeFromGbps(Gbps)) return 0ull;
    return (uint64_t)Gbps * 830000ull;
}

// Smallest FRL rate in the ladder whose effective payload >= RequiredKbps, or 0 if none fits.
static inline unsigned Bc250PconMinFrlForKbps(uint64_t RequiredKbps)
{
    static const unsigned ladder[6] = { 9u, 18u, 24u, 32u, 40u, 48u };
    unsigned i;
    if (!RequiredKbps) return 0u;
    for (i = 0u; i < 6u; ++i) {
        if (Bc250PconFrlEffectiveKbps(ladder[i]) >= RequiredKbps) return ladder[i];
    }
    return 0u;
}

// True when Sink is a DP 1.4 HDMI branch PCON (type 3, never DP++ type 5) with FRL bandwidth
// connected to an HDMI 2.1 sink advertising HF-VSDB/HF-SCDB FRL support.
static inline int Bc250PconCapable(const BC250_SINK* Sink)
{
    if (!Sink || Sink->Kind != BC250_SINK_DP) return 0;
    if (!Sink->DownstreamRead || Sink->DownstreamType != BC250_DP_DOWNSTREAM_HDMI) return 0;
    // DP_DS_PORT_TYPE_MASK = 0x07, DP_DS_PORT_TYPE_HDMI = 0x03 (excludes DP++ type 0x05).
    if ((Sink->DownstreamPort[0] & 0x07u) != 0x03u) return 0;
    if (!Sink->ExtCaps.PconMaxFrlGbps) return 0;
    if (!Sink->Info.HasHfVsdb || !Sink->Info.HfMaxFrlGbps) return 0;
    return 1;
}

// Effective maximum FRL rate (Gbps) bounded by PCON cap, sink HF-VSDB cap, and attachment ceiling.
static inline unsigned Bc250PconMaxFrlGbps(const BC250_SINK* Sink, unsigned FrlCeilingGbps, int FrlBlocked)
{
    unsigned maxFrl;
    if (!Bc250PconCapable(Sink) || FrlBlocked) return 0u;
    maxFrl = Sink->ExtCaps.PconMaxFrlGbps;
    if ((unsigned)Sink->Info.HfMaxFrlGbps < maxFrl) maxFrl = (unsigned)Sink->Info.HfMaxFrlGbps;
    if (FrlCeilingGbps > 0u && FrlCeilingGbps < maxFrl) maxFrl = FrlCeilingGbps;
    // Snap down to a valid ladder step in case a caller passed a non-ladder ceiling.
    if (maxFrl >= 48u) return 48u;
    if (maxFrl >= 40u) return 40u;
    if (maxFrl >= 32u) return 32u;
    if (maxFrl >= 24u) return 24u;
    if (maxFrl >= 18u) return 18u;
    if (maxFrl >= 9u) return 9u;
    return 0u;
}

// Effective TMDS character-clock ceiling (kHz) shared by PCON downstream port and HDMI sink EDID.
static inline unsigned long Bc250PconMaxTmdsKhz(const BC250_SINK* Sink)
{
    unsigned long pconTmds, sinkTmds;
    if (!Sink) return 0ul;
    pconTmds = Sink->DownstreamKhz ? Sink->DownstreamKhz : BC250_DP_CONVERTER_DEFAULT_KHZ;
    sinkTmds = Sink->Info.HfMaxTmdsClockKhz ? Sink->Info.HfMaxTmdsClockKhz : Sink->Info.MaxTmdsClockKhz;
    if (sinkTmds > 0ul && sinkTmds < pconTmds) return sinkTmds;
    return pconTmds;
}

// Nonzero when the PCON downstream port advertises at least 10 bpc HDMI color depth (DPCD 0x082[1:0] >= 1).
static inline int Bc250PconSupports10Bpc(const BC250_SINK* Sink)
{
    if (!Sink || !Sink->DownstreamRead) return 0;
    return (Sink->DownstreamPort[2] & 0x03u) >= 1u;
}

// Effective uncompressed RGB pixel-clock ceiling (kHz) for an FRL-capable PCON at Bpc (8 or 10).
// Bounded by the DP link's own capability at Bpc and the greater of the TMDS or FRL ceiling.
static inline unsigned long Bc250PconEffectiveMaxPixelClockKhz(const BC250_SINK* Sink,
    unsigned Bpc, unsigned FrlCeilingGbps, int FrlBlocked)
{
    uint32_t dpLinkKhz;
    unsigned long tmdsPixelKhz, frlPixelKhz = 0ul, bestKhz;
    unsigned maxFrl;
    if (!Sink || Sink->Kind != BC250_SINK_DP || (Bpc != 8u && Bpc != 10u)) return 0ul;
    if (Bpc == 10u && !Bc250PconSupports10Bpc(Sink)) return 0ul;
    dpLinkKhz = Bc250DpMaxPixelClockBpc(Sink->Dpcd, Bpc);
    if (!dpLinkKhz) return 0ul;
    tmdsPixelKhz = Bc250PconMaxTmdsKhz(Sink);
    if (Bpc == 10u) {
        if (!Sink->Info.HdmiDc30bit) tmdsPixelKhz = 0ul;
        else tmdsPixelKhz = (unsigned long)(((uint64_t)tmdsPixelKhz * 4ull) / 5ull);
    }
    maxFrl = Bc250PconMaxFrlGbps(Sink, FrlCeilingGbps, FrlBlocked);
    if (maxFrl > 0u && (Bpc == 8u || Sink->Info.HdmiDc30bit)) {
        uint64_t effKbps = Bc250PconFrlEffectiveKbps(maxFrl);
        uint64_t maxPix = effKbps / ((uint64_t)Bpc * 3ull);
        if (maxPix > 0xFFFFFFFFull) maxPix = 0xFFFFFFFFull;
        frlPixelKhz = (unsigned long)maxPix;
    }
    bestKhz = frlPixelKhz > tmdsPixelKhz ? frlPixelKhz : tmdsPixelKhz;
    if (bestKhz > (unsigned long)dpLinkKhz) bestKhz = (unsigned long)dpLinkKhz;
    return bestKhz;
}

// Plans whether Timing at WireBpc (8 or 10) over an admitted PCON uses TMDS, uncompressed FRL,
// or PCON-side RGB->YCbCr 4:2:0 conversion. Returns 1 when a valid plan exists, 0 when refused.
// For non-PCON sinks, returns 1 with Out->Mode = BC250_PCON_MODE_NONE.
static inline int Bc250PconPlanModeWithCaps(const BC250_SINK* Sink, const unsigned char DpCaps[16],
    const BC250_TARGET_TIMING* Timing,
    unsigned WireBpc, int Hdr10, unsigned FrlCeilingGbps, int FrlBlocked, BC250_PCON_PLAN* Out)
{
    unsigned long maxTmds, tmdsRgb, dpLinkKhz;
    uint64_t reqRgbKbps;
    unsigned maxFrl, minFrl;
    if (!Out) return 0;
    Out->Mode = BC250_PCON_MODE_NONE;
    Out->ColorConv = BC250_PCON_COLOR_CONV_NONE;
    Out->SourceCtl = 0u;
    Out->TmdsFallbackAllowed = 0u;
    Out->MinFrlGbps = 0u;
    Out->MaxFrlGbps = 0u;
    Out->RequiredKbps = 0ull;
    Out->TmdsClockKhz = 0ul;
    Out->MaxTmdsKhz = 0ul;
    if (!Sink || !Timing || !Bc250TargetTimingValid(Timing)) return 0;
    if (WireBpc != 8u && WireBpc != 10u) return 0;
    if (!Bc250PconCapable(Sink)) return 1;

    dpLinkKhz = (unsigned long)Bc250DpMaxPixelClockBpc(DpCaps, WireBpc);
    if (!dpLinkKhz || Timing->PixelClockKhz > dpLinkKhz) return 0;
    if (WireBpc == 10u && !Bc250PconSupports10Bpc(Sink)) return 0;

    maxTmds = Bc250PconMaxTmdsKhz(Sink);
    tmdsRgb = (WireBpc == 10u) ? ((Timing->PixelClockKhz * 5ul + 3ul) / 4ul) : Timing->PixelClockKhz;
    reqRgbKbps = (uint64_t)Timing->PixelClockKhz * (uint64_t)WireBpc * 3ull;
    Out->TmdsClockKhz = tmdsRgb;
    Out->MaxTmdsKhz = maxTmds;
    Out->RequiredKbps = reqRgbKbps;
    Out->SourceCtl = Sink->ExtCaps.PconSourceCtlMode ? 1u : 0u;

    // RGB 4:4:4 requires sink DC_30bit at 10 bpc and BT2020_RGB for HDR10.
    // A BT2020_YCC-only or 4:2:0-only 10-bit sink must skip Steps 1-2 and try Step 3 (PCON 4:2:0).
    {
        const int rgbOk = (WireBpc == 8u || Sink->Info.HdmiDc30bit) &&
            (!Hdr10 || (Sink->Info.ColorimetryFlags & BC250_EDID_COLOR_BT2020_RGB) != 0);

        // Step 1: RGB 4:4:4 fits within HDMI TMDS ceiling -> stay in TMDS, no FRL needed.
        if (rgbOk && tmdsRgb <= maxTmds) {
            Out->Mode = BC250_PCON_MODE_TMDS;
            Out->TmdsFallbackAllowed = 1u;
            return 1;
        }

        // Step 2: Try uncompressed RGB 4:4:4 over HDMI 2.1 FRL.
        maxFrl = Bc250PconMaxFrlGbps(Sink, FrlCeilingGbps, FrlBlocked);
        if (rgbOk && maxFrl > 0u) {
            minFrl = Bc250PconMinFrlForKbps(reqRgbKbps);
            if (minFrl > 0u && minFrl <= maxFrl) {
                Out->Mode = BC250_PCON_MODE_FRL;
                Out->MinFrlGbps = minFrl;
                Out->MaxFrlGbps = maxFrl;
                Out->TmdsFallbackAllowed = 0u;
                return 1;
            }
        }
    }

    // Step 3: Try PCON-side RGB->YCbCr 4:2:0 conversion (GPU still outputs RGB 4:4:4 on DP).
    // Strictly requires EDID 4:2:0 VIC authorization, PCON 444->420 capability, matching colorimetry
    // conversion matrix, and (for 10 bpc) sink HF-VSDB 10-bit 4:2:0 deep-color support.
    if (Sink->ExtCaps.PconYCbCr444To420Conv &&
        Bc250EdidTimingAllowsYCbCr420(&Sink->Info, Timing))
    {
        unsigned conv = BC250_PCON_COLOR_CONV_NONE;
        if (Hdr10) {
            if (Sink->ExtCaps.PconRgbToYCbCrBt2020 &&
                (Sink->Info.ColorimetryFlags & BC250_EDID_COLOR_BT2020_YCC))
                conv = BC250_PCON_COLOR_CONV_BT2020_420;
        } else {
            if (Sink->ExtCaps.PconRgbToYCbCrBt709)
                conv = BC250_PCON_COLOR_CONV_BT709_420;
        }
        if (conv != BC250_PCON_COLOR_CONV_NONE &&
            (WireBpc == 8u || (Sink->Info.HfYCbCr420Dc & BC250_EDID_HF_DC_420_10BPC)))
        {
            unsigned long tmds420 = (tmdsRgb + 1ul) / 2ul;
            uint64_t req420Kbps = (reqRgbKbps + 1ull) / 2ull;
            if (tmds420 <= maxTmds) {
                Out->TmdsClockKhz = tmds420;
                Out->RequiredKbps = req420Kbps;
                Out->ColorConv = conv;
                Out->Mode = BC250_PCON_MODE_TMDS;
                Out->TmdsFallbackAllowed = 1u;
                return 1;
            }
            if (maxFrl > 0u) {
                minFrl = Bc250PconMinFrlForKbps(req420Kbps);
                if (minFrl > 0u && minFrl <= maxFrl) {
                    Out->TmdsClockKhz = tmds420;
                    Out->RequiredKbps = req420Kbps;
                    Out->ColorConv = conv;
                    Out->Mode = BC250_PCON_MODE_FRL;
                    Out->MinFrlGbps = minFrl;
                    Out->MaxFrlGbps = maxFrl;
                    Out->TmdsFallbackAllowed = 0u;
                    return 1;
                }
            }
        }
    }

    return 0;
}

// The uncompressed connector path trains from the base receiver caps.
static inline int Bc250PconPlanMode(const BC250_SINK* Sink, const BC250_TARGET_TIMING* Timing,
    unsigned WireBpc, int Hdr10, unsigned FrlCeilingGbps, int FrlBlocked, BC250_PCON_PLAN* Out)
{
    return Bc250PconPlanModeWithCaps(Sink, Sink ? Sink->Dpcd : NULL, Timing, WireBpc, Hdr10,
        FrlCeilingGbps, FrlBlocked, Out);
}

// Lifts Sink->MaxPixelClockKhz and rebuilds Sink->Targets using the PCON FRL + DP ceiling
// when Sink is an FRL-capable DP->HDMI 2.1 PCON (called only when Bc250DcnCapsPcon() is admitted).
// Returns 1 when the sink was updated, 0 when left unchanged.
static inline int Bc250SinkApplyPconLimit(BC250_SINK* Sink, unsigned long MaxDpKhz,
    unsigned long MaxWidth, unsigned long MaxHeight)
{
    unsigned long effKhz, count;
    if (!Sink || !MaxDpKhz || !MaxWidth || !MaxHeight) return 0;
    if (!Bc250PconCapable(Sink)) return 0;
    effKhz = Bc250PconEffectiveMaxPixelClockKhz(Sink, 8u, 0u, 0);
    if (!effKhz) return 0;
    if (MaxDpKhz < effKhz) effKhz = MaxDpKhz;
    if (effKhz <= Sink->MaxPixelClockKhz && Sink->TargetCount > 0ul) {
        // Still rebuild unclamped if EDID HDMI 1.4 MaxTmdsClockKhz clamped targets below effKhz.
        if (!Sink->Info.MaxTmdsClockKhz || Sink->Info.MaxTmdsClockKhz >= effKhz) return 0;
    }
    count = Bc250EdidTargetListUnclamped(&Sink->Info, effKhz, MaxWidth, MaxHeight,
        Sink->Targets, BC250_EDID_MAX_MODES);
    if (!count) return 0;
    Sink->MaxPixelClockKhz = effKhz;
    Sink->TargetCount = count;
    return 1;
}
