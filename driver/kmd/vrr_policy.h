/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Project adapter: PolyForm Noncommercial 1.0.0, see LICENSE.md and NOTICE.
// Pure-C WDDM VRR / Adaptive-Sync admission policy, OPTC DRR VTotal math,
// MPO3 Duration mapping, and extended-VBlank scan-line rules (Wave D2).
// Plain integers and no WDK header, so host unit tests compile the production
// rules identically to the kernel miniport.
#ifndef BC250_VRR_POLICY_H
#define BC250_VRR_POLICY_H

#include "edid.h"
#include "../shim/bc250_sink.h"
#include "../shim/bc250_vrr_packet.h"

enum BC250_VRR_PROTOCOL {
    BC250_VRR_PROTO_NONE          = 0u,
    BC250_VRR_PROTO_DP            = 1u, // DPCD 0x0107 MSA ignore + optional FreeSync SPD / AS SDP
    BC250_VRR_PROTO_HDMI_FREESYNC = 2u, // AMD FreeSync SPD InfoFrame (HDMI generic slot 4)
    BC250_VRR_PROTO_HDMI_VTEM     = 3u, // HDMI 2.1 Forum VRR VTEM EMP (HDMI generic slot 6)
};

#define BC250_VRR_MIN_RANGE_HZ      10ul
#define BC250_VRR_MIN_RANGE_UHZ     10000000ULL
#define BC250_VRR_OPTC2_MAX_VTOTAL  32768u
#define BC250_VRR_MAX_HW_VTOTAL     65536u
#define BC250_VRR_DURATION_MAX      0xFFFFFFFFu // DXGK_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3_DURATION_MAX

typedef struct BC250_VRR_RANGE {
    unsigned Protocol;             // enum BC250_VRR_PROTOCOL
    unsigned FreeSyncVersion;      // 1 or 2 when EDID has AMD FreeSync VSDB, else 0
    int AdaptiveSyncSdp;           // nonzero on DP sinks advertising DPCD 0x2214 bit 0
    unsigned long SinkMinHz;       // sink advertised minimum vertical refresh (Hz)
    unsigned long SinkMaxHz;       // sink advertised ceiling (Hz; 0 when mode-bound before timing)
    uint32_t NominalRefreshUhz;    // timing nominal vertical refresh (microHz)
    uint32_t MinRefreshUhz;        // effective clamped VRR minimum (microHz)
    uint32_t MaxRefreshUhz;        // effective clamped VRR maximum (microHz)
    uint32_t VTotalNominal;        // timing VActive + VBlank
    uint32_t VTotalMin;            // OPTC DRR minimum VTotal (>= VTotalNominal)
    uint32_t VTotalMax;            // OPTC DRR maximum VTotal (<= MaxHwVTotal)
    uint32_t MaxHwVTotal;          // hardware OTG_V_TOTAL_MAX ceiling minus FP2 safety margin
    uint32_t MinDuration100Ns;     // minimum frame period (100 ns units, at MaxRefreshUhz)
    uint32_t MaxDuration100Ns;     // maximum frame period (100 ns units, at MinRefreshUhz)
} BC250_VRR_RANGE;

static __inline int Bc250VrrEdidUsable(const BC250_EDID_INFO* Info)
{
    return Info != 0 && (Info->Reason == BC250_EDID_OK || Info->Reason == BC250_EDID_EXTENSION_DROPPED);
}

// Helper: highest vertical refresh (Hz, rounded down) across parsed EDID preferred/target timings.
static __inline unsigned long Bc250VrrMaxTargetRefreshHz(const BC250_SINK* Sink)
{
    unsigned long bestMilli = 0ul, i;
    if (!Sink) return 0ul;
    if (Sink->Info.HasPreferred && Sink->Info.PreferredRefreshMilliHz > bestMilli)
        bestMilli = Sink->Info.PreferredRefreshMilliHz;
    for (i = 0ul; i < Sink->TargetCount && i < BC250_EDID_MAX_MODES; ++i) {
        unsigned long mhz = Bc250TargetRefreshMilliHz(&Sink->Targets[i]);
        if (mhz > bestMilli) bestMilli = mhz;
    }
    for (i = 0ul; i < Sink->Info.TargetCount && i < BC250_EDID_MAX_MODES; ++i) {
        unsigned long mhz = Bc250TargetRefreshMilliHz(&Sink->Info.Targets[i]);
        if (mhz > bestMilli) bestMilli = mhz;
    }
    return bestMilli / 1000ul;
}

// Nonzero when the discovered sink supports VRR / Adaptive-Sync over its physical protocol.
// Writes OutMinHz, OutMaxHz (0 when HDMI 2.1 mode-bound without an EDID MaxVHz ceiling),
// and OutProto (BC250_VRR_PROTO_*) when non-NULL.
static __inline int Bc250SinkSupportsVrr(const BC250_SINK* Sink,
    unsigned long* OutMinHz, unsigned long* OutMaxHz, unsigned* OutProto)
{
    unsigned long lo = 0ul, hi = 0ul;
    unsigned proto = BC250_VRR_PROTO_NONE;

    if (OutMinHz) *OutMinHz = 0ul;
    if (OutMaxHz) *OutMaxHz = 0ul;
    if (OutProto) *OutProto = BC250_VRR_PROTO_NONE;
    if (!Sink || !Bc250VrrEdidUsable(&Sink->Info)) return 0;

    if (Sink->Kind == BC250_SINK_DP) {
        if (!Sink->ExtCaps.IgnoreMsaTiming) return 0;
        if (Sink->Info.HasFreeSync && Sink->Info.FreeSyncMinHz > 0ul &&
            Sink->Info.FreeSyncMaxHz >= Sink->Info.FreeSyncMinHz + BC250_VRR_MIN_RANGE_HZ) {
            lo = Sink->Info.FreeSyncMinHz;
            hi = Sink->Info.FreeSyncMaxHz;
            proto = BC250_VRR_PROTO_DP;
        } else if (Sink->Info.HasRange && Sink->Info.ContinuousFrequency && Sink->Info.RangeLimitsOnly &&
                   Sink->Info.MinVHz > 0ul &&
                   Sink->Info.MaxVHz >= Sink->Info.MinVHz + BC250_VRR_MIN_RANGE_HZ) {
            lo = Sink->Info.MinVHz;
            hi = Sink->Info.MaxVHz;
            proto = BC250_VRR_PROTO_DP;
        } else if (Sink->DownstreamRead &&
                   Sink->DownstreamType == BC250_DP_DOWNSTREAM_HDMI &&
                   (Sink->DownstreamPort[0] & 0x07u) == 0x03u &&
                   Sink->ExtCaps.PconMaxFrlGbps > 0u &&
                   Sink->ExtCaps.AdaptiveSyncSdp &&
                   Sink->Info.HasHfVsdb && Sink->Info.HfVrrMinHz > 0ul) {
            // DP 1.4 -> HDMI 2.1 PCON translates DP Adaptive-Sync SDP + MSA-ignore into HDMI VTEM.
            if (Sink->Info.HfVrrMaxHz >= Sink->Info.HfVrrMinHz + BC250_VRR_MIN_RANGE_HZ) {
                lo = Sink->Info.HfVrrMinHz;
                hi = Sink->Info.HfVrrMaxHz;
                proto = BC250_VRR_PROTO_DP;
            } else if (Sink->Info.HfVrrModeBound) {
                unsigned long boundHi = 0ul;
                if (Sink->Info.HasRange && Sink->Info.MaxVHz >= Sink->Info.HfVrrMinHz + BC250_VRR_MIN_RANGE_HZ)
                    boundHi = Sink->Info.MaxVHz;
                else {
                    unsigned long tgtHi = Bc250VrrMaxTargetRefreshHz(Sink);
                    if (tgtHi >= Sink->Info.HfVrrMinHz + BC250_VRR_MIN_RANGE_HZ)
                        boundHi = tgtHi;
                }
                if (boundHi == 0ul) return 0;
                lo = Sink->Info.HfVrrMinHz;
                hi = boundHi;
                proto = BC250_VRR_PROTO_DP;
            } else {
                return 0;
            }
        } else {
            return 0;
        }
    } else if (Sink->Kind == BC250_SINK_HDMI) {
        if (!Sink->Info.Hdmi) return 0;
        if (Sink->Info.HasFreeSync && Sink->Info.FreeSyncMinHz > 0ul &&
            Sink->Info.FreeSyncMaxHz >= Sink->Info.FreeSyncMinHz + BC250_VRR_MIN_RANGE_HZ) {
            lo = Sink->Info.FreeSyncMinHz;
            hi = Sink->Info.FreeSyncMaxHz;
            proto = BC250_VRR_PROTO_HDMI_FREESYNC;
        } else if (Sink->Info.HasHfVsdb && Sink->Info.HfVrrMinHz > 0ul) {
            if (Sink->Info.HfVrrMaxHz >= Sink->Info.HfVrrMinHz + BC250_VRR_MIN_RANGE_HZ) {
                lo = Sink->Info.HfVrrMinHz;
                hi = Sink->Info.HfVrrMaxHz;
                proto = BC250_VRR_PROTO_HDMI_VTEM;
            } else if (Sink->Info.HfVrrModeBound) {
                unsigned long boundHi = 0ul;
                if (Sink->Info.HasRange && Sink->Info.MaxVHz >= Sink->Info.HfVrrMinHz + BC250_VRR_MIN_RANGE_HZ)
                    boundHi = Sink->Info.MaxVHz;
                else {
                    unsigned long tgtHi = Bc250VrrMaxTargetRefreshHz(Sink);
                    if (tgtHi >= Sink->Info.HfVrrMinHz + BC250_VRR_MIN_RANGE_HZ)
                        boundHi = tgtHi;
                }
                if (boundHi == 0ul) return 0;
                lo = Sink->Info.HfVrrMinHz;
                hi = boundHi;
                proto = BC250_VRR_PROTO_HDMI_VTEM;
            } else {
                return 0;
            }
        } else {
            return 0;
        }
    } else {
        return 0;
    }

    if (OutMinHz) *OutMinHz = lo;
    if (OutMaxHz) *OutMaxHz = hi;
    if (OutProto) *OutProto = proto;
    return 1;
}

// Computes exact integer OPTC DRR VTotal bounds for Timing on Sink.
// MaxHwVTotal is the timing generator ceiling (32768 on DCN 2.01 OPTC2).
// Returns 1 when Timing has at least a 10 Hz effective VRR range and positive VTotal headroom.
static __inline int Bc250VrrComputeRange(const BC250_SINK* Sink,
    const BC250_TARGET_TIMING* Timing, unsigned MaxHwVTotal, BC250_VRR_RANGE* Out)
{
    unsigned long sinkMinHz = 0ul, sinkMaxHz = 0ul;
    unsigned proto = BC250_VRR_PROTO_NONE;
    uint64_t hTotal, vTotal, hwCap, num, denom, nomUhz, minHwUhz, effMinUhz, effMaxUhz;
    uint64_t vtMin, vtMax, minDur, maxDur;

    if (!Out) return 0;
    Out->Protocol = BC250_VRR_PROTO_NONE;
    Out->FreeSyncVersion = 0u;
    Out->AdaptiveSyncSdp = 0;
    Out->SinkMinHz = 0ul;
    Out->SinkMaxHz = 0ul;
    Out->NominalRefreshUhz = 0u;
    Out->MinRefreshUhz = 0u;
    Out->MaxRefreshUhz = 0u;
    Out->VTotalNominal = 0u;
    Out->VTotalMin = 0u;
    Out->VTotalMax = 0u;
    Out->MaxHwVTotal = 0u;
    Out->MinDuration100Ns = 0u;
    Out->MaxDuration100Ns = 0u;

    if (!Sink || !Timing || !Bc250TargetTimingValid(Timing)) return 0;
    if (Timing->PixelClockKhz < 25000ul || Timing->PixelClockKhz > BC250_TARGET_MAX_PIXEL_KHZ) return 0;
    if (MaxHwVTotal == 0u || MaxHwVTotal > BC250_VRR_MAX_HW_VTOTAL) return 0;
    if (!Bc250SinkSupportsVrr(Sink, &sinkMinHz, &sinkMaxHz, &proto)) return 0;

    hTotal = (uint64_t)Timing->HActive + (uint64_t)Timing->HBlank;
    vTotal = (uint64_t)Timing->VActive + (uint64_t)Timing->VBlank;
    if (hTotal == 0ULL || vTotal == 0ULL) return 0;

    // Mirror Linux freesync.c calc_max_hardware_v_total FP2 margin: reserve VSyncOffset + 1 lines.
    hwCap = (uint64_t)MaxHwVTotal;
    if ((uint64_t)Timing->VSyncOffset + 1ULL >= hwCap) return 0;
    hwCap -= ((uint64_t)Timing->VSyncOffset + 1ULL);
    if (vTotal >= hwCap) return 0;

    // num = PixelClockHz * 1e6 = PixelClockKhz * 1e9 (max 1.08e15, fits easily in uint64_t).
    num = (uint64_t)Timing->PixelClockKhz * 1000000000ULL;
    nomUhz = num / (hTotal * vTotal);
    if (nomUhz == 0ULL || nomUhz > 0xFFFFFFFFULL) return 0;

    // Ceil minimum hardware refresh so VTotalMax never exceeds hwCap.
    denom = hTotal * hwCap;
    minHwUhz = (num + denom - 1ULL) / denom;

    effMaxUhz = (uint64_t)sinkMaxHz * 1000000ULL;
    if (Sink->Info.HfVrrModeBound &&
        ((Sink->Kind == BC250_SINK_HDMI && proto == BC250_VRR_PROTO_HDMI_VTEM) ||
         (Sink->Kind == BC250_SINK_DP && proto == BC250_VRR_PROTO_DP &&
          !Sink->Info.HasFreeSync &&
          !(Sink->Info.HasRange && Sink->Info.ContinuousFrequency && Sink->Info.RangeLimitsOnly &&
            Sink->Info.MinVHz > 0ul && Sink->Info.MaxVHz >= Sink->Info.MinVHz + BC250_VRR_MIN_RANGE_HZ)))) {
        // HDMI 2.1 VRRmax == 0 (native HDMI or DP->HDMI 2.1 PCON): ceiling is active timing nominal refresh
        // (or EDID MaxVHz if lower), preserving fractional rates like 59.94/119.88 Hz without truncation.
        effMaxUhz = nomUhz;
        if (Sink->Info.HasRange && Sink->Info.MaxVHz > 0ul &&
            (uint64_t)Sink->Info.MaxVHz * 1000000ULL < effMaxUhz)
            effMaxUhz = (uint64_t)Sink->Info.MaxVHz * 1000000ULL;
    }
    if (effMaxUhz > nomUhz) effMaxUhz = nomUhz;

    effMinUhz = (uint64_t)sinkMinHz * 1000000ULL;
    if (minHwUhz > effMinUhz) effMinUhz = minHwUhz;

    if (effMaxUhz <= effMinUhz || (effMaxUhz - effMinUhz) < BC250_VRR_MIN_RANGE_UHZ)
        return 0;

    // Floor VTotalMax (never drop below panel min refresh) and ceil VTotalMin (never exceed panel max refresh).
    vtMax = num / (hTotal * effMinUhz);
    vtMin = (num + (hTotal * effMaxUhz) - 1ULL) / (hTotal * effMaxUhz);
    if (vtMin < vTotal) vtMin = vTotal;
    if (vtMax > hwCap) vtMax = hwCap;
    if (vtMax <= vtMin) return 0;

    // Duration in 100 ns units: 10^13 / refresh_uhz.
    minDur = (10000000000000ULL + effMaxUhz - 1ULL) / effMaxUhz;
    maxDur = 10000000000000ULL / effMinUhz;
    if (minDur == 0ULL || maxDur < minDur || maxDur >= (uint64_t)BC250_VRR_DURATION_MAX)
        return 0;

    Out->Protocol = proto;
    Out->FreeSyncVersion = Sink->Info.HasFreeSync ? (unsigned)Sink->Info.FreeSyncVersion : 0u;
    Out->AdaptiveSyncSdp = (Sink->Kind == BC250_SINK_DP && Sink->ExtCaps.AdaptiveSyncSdp) ? 1 : 0;
    Out->SinkMinHz = sinkMinHz;
    Out->SinkMaxHz = sinkMaxHz;
    Out->NominalRefreshUhz = (uint32_t)nomUhz;
    Out->MinRefreshUhz = (uint32_t)effMinUhz;
    Out->MaxRefreshUhz = (uint32_t)effMaxUhz;
    Out->VTotalNominal = (uint32_t)vTotal;
    Out->VTotalMin = (uint32_t)vtMin;
    Out->VTotalMax = (uint32_t)vtMax;
    Out->MaxHwVTotal = (uint32_t)hwCap;
    Out->MinDuration100Ns = (uint32_t)minDur;
    Out->MaxDuration100Ns = (uint32_t)maxDur;
    return 1;
}

// The frame time of one flip. Immediate: the flip has FlipImmediate or FlipImmediateNoTearing.
// DEVIATION from the DDI: there, a Duration of 0 is the rate of the mode for every flip
// (DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3, WDK 10.0.26100). Here, an immediate flip with Duration 0 opens
// the whole variable range. Reason: Windows can give the immediate flips of a full-screen program Duration 0 (fact
// M985), and the rule of the DDI gives such a program no variable refresh. Another program gets BC250_VRR_DURATION_MAX
// from Windows (fact M988), which is the whole range here too. A flip on the next vertical blank with Duration 0 keeps
// the rate of the mode: the desktop and a program that counts blanks stay at a fixed rate. ADR 0024 compares the rules.
static __inline uint32_t Bc250VrrFlipFrameTime(uint32_t Duration100Ns, int Immediate)
{
    if (Duration100Ns != 0u) return Duration100Ns;
    return Immediate ? BC250_VRR_DURATION_MAX : 0u;
}

// Maps WDDM MPO3 Duration (100 ns units) to OPTC (VTotalMin, VTotalMax) and VRR state.
// Duration == 0 -> nominal fixed (INACTIVE); DURATION_MAX -> full variable (ACTIVE_VARIABLE);
// 0 < Duration < DURATION_MAX -> clamped fixed cadence (ACTIVE_FIXED).
// DIRQL-safe: pure integer arithmetic, no division by zero, no floating point.
static __inline int Bc250VrrComputeVTotalForDuration(const BC250_VRR_RANGE* Range,
    const BC250_TARGET_TIMING* Timing, uint32_t Duration100Ns,
    uint32_t* OutMin, uint32_t* OutMax, unsigned* OutState, unsigned* OutFixedHz)
{
    uint64_t hTotal, dur, denom, bias, vt, fixedUhz;

    if (!Range || !Timing || !OutMin || !OutMax || !OutState) return 0;
    if (Range->Protocol == BC250_VRR_PROTO_NONE || Range->VTotalNominal == 0u ||
        Range->VTotalMax < Range->VTotalMin || Range->VTotalMin < Range->VTotalNominal)
        return 0;
    if (OutFixedHz) *OutFixedHz = 0u;

    if (Duration100Ns == 0u) {
        *OutMin = Range->VTotalNominal;
        *OutMax = Range->VTotalNominal;
        *OutState = BC250_VRR_STATE_INACTIVE;
        return 1;
    }
    if (Duration100Ns == BC250_VRR_DURATION_MAX) {
        *OutMin = Range->VTotalMin;
        *OutMax = Range->VTotalMax;
        *OutState = BC250_VRR_STATE_ACTIVE_VARIABLE;
        return 1;
    }

    hTotal = (uint64_t)Timing->HActive + (uint64_t)Timing->HBlank;
    if (hTotal == 0ULL || Timing->PixelClockKhz == 0ul) return 0;

    dur = (uint64_t)Duration100Ns;
    if (dur < (uint64_t)Range->MinDuration100Ns) dur = (uint64_t)Range->MinDuration100Ns;
    if (dur > (uint64_t)Range->MaxDuration100Ns) dur = (uint64_t)Range->MaxDuration100Ns;

    // v_total = (dur_100ns * pixel_khz) / (h_total * 10000).
    // HDMI uses ceiling rounding (Linux freesync.c calc_v_total_from_duration); DP uses nearest-integer rounding.
    denom = hTotal * 10000ULL;
    bias = (Range->Protocol == BC250_VRR_PROTO_DP) ? (denom / 2ULL) : (denom - 1ULL);
    vt = (dur * (uint64_t)Timing->PixelClockKhz + bias) / denom;
    if (vt < (uint64_t)Range->VTotalMin) vt = (uint64_t)Range->VTotalMin;
    if (vt > (uint64_t)Range->VTotalMax) vt = (uint64_t)Range->VTotalMax;

    *OutMin = (uint32_t)vt;
    *OutMax = (uint32_t)vt;
    *OutState = BC250_VRR_STATE_ACTIVE_FIXED;
    if (OutFixedHz) {
        unsigned loHz = (unsigned)(((uint64_t)Range->MinRefreshUhz + 500000ULL) / 1000000ULL);
        unsigned hiHz = (unsigned)(((uint64_t)Range->MaxRefreshUhz + 500000ULL) / 1000000ULL);
        unsigned hz;
        fixedUhz = ((uint64_t)Timing->PixelClockKhz * 1000000000ULL) / (hTotal * vt);
        hz = (unsigned)((fixedUhz + 500000ULL) / 1000000ULL);
        if (hz < loHz) hz = loHz;
        if (hz > hiHz) hz = hiHz;
        *OutFixedHz = hz;
    }
    return 1;
}

#endif // BC250_VRR_POLICY_H
