/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Project adapter: PolyForm Noncommercial 1.0.0, see LICENSE.md and NOTICE.
// Host unit tests for Wave D2a pure-C VRR policy, OPTC DRR VTotal math,
// MPO3 Duration conversion, and extended-VBlank scanline logic (vrr_policy.h).
#include <stdio.h>
#include <string.h>
#include "../vrr_policy.h"

static int g_checks = 0, g_failures = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failures; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static BC250_TARGET_TIMING Make1080p144(void)
{
    // 1920x1080 @ ~144 Hz (CEA/CVT-RB style: 2080 x 1111, 332.8 MHz -> 144.014 Hz)
    BC250_TARGET_TIMING t;
    memset(&t, 0, sizeof(t));
    t.PixelClockKhz = 332800ul;
    t.HActive = 1920ul; t.HBlank = 160ul; t.HSyncOffset = 48ul; t.HSyncWidth = 32ul;
    t.VActive = 1080ul; t.VBlank = 31ul; t.VSyncOffset = 3ul; t.VSyncWidth = 5ul;
    t.Flags = 0x1Eu;
    return t;
}

static BC250_TARGET_TIMING Make1080p60(void)
{
    // CEA VIC 16: 1920x1080 @ 60.000 Hz (2200 x 1125, 148.5 MHz)
    BC250_TARGET_TIMING t;
    memset(&t, 0, sizeof(t));
    t.PixelClockKhz = 148500ul;
    t.HActive = 1920ul; t.HBlank = 280ul; t.HSyncOffset = 88ul; t.HSyncWidth = 44ul;
    t.VActive = 1080ul; t.VBlank = 45ul; t.VSyncOffset = 4ul; t.VSyncWidth = 5ul;
    t.Flags = 0x1Eu;
    return t;
}

static void TestSinkAdmission(void)
{
    BC250_SINK s;
    unsigned long lo = 99ul, hi = 99ul;
    unsigned proto = 99u;

    // NULL / invalid EDID refused
    CHECK(!Bc250SinkSupportsVrr(0, &lo, &hi, &proto) && lo == 0 && hi == 0 && proto == BC250_VRR_PROTO_NONE);

    // DP sink without IgnoreMsaTiming refused even with EDID 1.4 continuous range
    memset(&s, 0, sizeof(s));
    s.Kind = BC250_SINK_DP;
    s.Info.Reason = BC250_EDID_OK;
    s.Info.HasRange = 1; s.Info.ContinuousFrequency = 1; s.Info.RangeLimitsOnly = 1;
    s.Info.MinVHz = 48ul; s.Info.MaxVHz = 144ul;
    CHECK(!Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));

    // DP sink with IgnoreMsaTiming + non-continuous or GTF/CVT Range Limits refused
    s.ExtCaps.IgnoreMsaTiming = 1;
    s.Info.ContinuousFrequency = 0;
    CHECK(!Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));
    s.Info.ContinuousFrequency = 1; s.Info.RangeLimitsOnly = 0;
    CHECK(!Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));

    // DP sink with IgnoreMsaTiming + EDID 1.4 ContinuousFrequency + RangeLimitsOnly -> admitted as DP
    s.Info.RangeLimitsOnly = 1;
    CHECK(Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));
    CHECK(lo == 48ul && hi == 144ul && proto == BC250_VRR_PROTO_DP);

    // DP sink with <10 Hz range refused
    s.Info.MinVHz = 55ul; s.Info.MaxVHz = 60ul;
    CHECK(!Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));

    // DP sink prefers FreeSync VSDB over Range Limits when present
    s.Info.HasFreeSync = 1; s.Info.FreeSyncVersion = 2u; s.Info.FreeSyncMinHz = 40ul; s.Info.FreeSyncMaxHz = 165ul;
    CHECK(Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));
    CHECK(lo == 40ul && hi == 165ul && proto == BC250_VRR_PROTO_DP);

    // DVI always refused even with FreeSync VSDB
    s.Kind = BC250_SINK_DVI;
    CHECK(!Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));

    // HDMI without Info.Hdmi refused
    s.Kind = BC250_SINK_HDMI;
    s.Info.Hdmi = 0;
    CHECK(!Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));

    // HDMI with FreeSync VSDB -> HDMI_FREESYNC (preferred over VTEM for TMDS compatibility)
    s.Info.Hdmi = 1;
    CHECK(Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));
    CHECK(lo == 40ul && hi == 165ul && proto == BC250_VRR_PROTO_HDMI_FREESYNC);

    // HDMI with explicit HF-VSDB VRR (no FreeSync VSDB) -> HDMI_VTEM
    s.Info.HasFreeSync = 0;
    s.Info.HasHfVsdb = 1; s.Info.HfVrrMinHz = 48ul; s.Info.HfVrrMaxHz = 120ul;
    CHECK(Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));
    CHECK(lo == 48ul && hi == 120ul && proto == BC250_VRR_PROTO_HDMI_VTEM);

    // HDMI 2.1 mode-bound VRR (VRRmax == 0): resolved via target timing or EDID MaxVHz
    s.Info.HfVrrMaxHz = 0ul; s.Info.HfVrrModeBound = 1; s.Info.HasRange = 0;
    CHECK(!Bc250SinkSupportsVrr(&s, &lo, &hi, &proto)); // no targets / no range -> refused
    s.TargetCount = 1ul; s.Targets[0] = Make1080p60();
    CHECK(Bc250SinkSupportsVrr(&s, &lo, &hi, &proto));
    CHECK(lo == 48ul && hi == 60ul && proto == BC250_VRR_PROTO_HDMI_VTEM);
}

static void TestComputeRangeAndDuration(void)
{
    BC250_SINK s;
    BC250_TARGET_TIMING t144 = Make1080p144();
    BC250_TARGET_TIMING t60 = Make1080p60();
    BC250_VRR_RANGE r;
    uint32_t vtMin = 0, vtMax = 0;
    unsigned st = 0, fhz = 0;

    memset(&s, 0, sizeof(s));
    s.Kind = BC250_SINK_DP;
    s.ExtCaps.IgnoreMsaTiming = 1;
    s.ExtCaps.AdaptiveSyncSdp = 1;
    s.Info.Reason = BC250_EDID_OK;
    s.Info.HasRange = 1; s.Info.ContinuousFrequency = 1; s.Info.RangeLimitsOnly = 1;
    s.Info.MinVHz = 48ul; s.Info.MaxVHz = 144ul;

    // 1080p144 on 48..144 Hz DP sink: VTotalNominal=1111, VTotalMax = floor(332800e9 / (2080 * 48e6)) = 3333
    CHECK(Bc250VrrComputeRange(&s, &t144, BC250_VRR_OPTC2_MAX_VTOTAL, &r));
    CHECK(r.Protocol == BC250_VRR_PROTO_DP && r.AdaptiveSyncSdp == 1);
    CHECK(r.VTotalNominal == 1111u);
    CHECK(r.VTotalMin >= 1111u && r.VTotalMin <= 1112u);
    CHECK(r.VTotalMax == 3333u);
    CHECK(r.MaxHwVTotal == BC250_VRR_OPTC2_MAX_VTOTAL - (t144.VSyncOffset + 1u));
    CHECK(r.MinDuration100Ns > 0u && r.MaxDuration100Ns > r.MinDuration100Ns);

    // MPO3 Duration == 0 -> nominal fixed INACTIVE
    CHECK(Bc250VrrComputeVTotalForDuration(&r, &t144, 0u, &vtMin, &vtMax, &st, &fhz));
    CHECK(vtMin == 1111u && vtMax == 1111u && st == BC250_VRR_STATE_INACTIVE && fhz == 0u);

    // MPO3 DURATION_MAX -> full variable [VTotalMin, VTotalMax]
    CHECK(Bc250VrrComputeVTotalForDuration(&r, &t144, BC250_VRR_DURATION_MAX, &vtMin, &vtMax, &st, &fhz));
    CHECK(vtMin == r.VTotalMin && vtMax == r.VTotalMax && st == BC250_VRR_STATE_ACTIVE_VARIABLE);

    // MPO3 Duration = 166667 (16.6667 ms = 60 Hz) -> ACTIVE_FIXED around VTotal ~ 2667, FixedHz = 60
    CHECK(Bc250VrrComputeVTotalForDuration(&r, &t144, 166667u, &vtMin, &vtMax, &st, &fhz));
    CHECK(vtMin == vtMax && vtMin >= 2666u && vtMin <= 2667u && st == BC250_VRR_STATE_ACTIVE_FIXED && fhz == 60u);

    // Out-of-range low Duration (1000 = 0.1 ms) clamps cleanly to VTotalMin (never < VTotalNominal)
    CHECK(Bc250VrrComputeVTotalForDuration(&r, &t144, 1000u, &vtMin, &vtMax, &st, &fhz));
    CHECK(vtMin == r.VTotalMin && vtMax == r.VTotalMin && st == BC250_VRR_STATE_ACTIVE_FIXED && fhz == 144u);

    // Out-of-range huge Duration (10000000 = 1 s) clamps cleanly to VTotalMax (48 Hz)
    CHECK(Bc250VrrComputeVTotalForDuration(&r, &t144, 10000000u, &vtMin, &vtMax, &st, &fhz));
    CHECK(vtMin == r.VTotalMax && vtMax == r.VTotalMax && st == BC250_VRR_STATE_ACTIVE_FIXED && fhz == 48u);

    // Same 48..144 Hz sink driven at 1080p60: MaxRefreshUhz clamps to nominal 60 Hz, range = 48..60 Hz (12 Hz >= 10 Hz)
    // VTotalNominal=1125, VTotalMax = floor(148500e9 / (2200 * 48e6)) = 1406
    CHECK(Bc250VrrComputeRange(&s, &t60, BC250_VRR_OPTC2_MAX_VTOTAL, &r));
    CHECK(r.VTotalNominal == 1125u && r.VTotalMin == 1125u && r.VTotalMax == 1406u);

    // Sink with 52..144 Hz driven at 60 Hz -> effective range 8 Hz < 10 Hz -> refused!
    s.Info.MinVHz = 52ul;
    CHECK(!Bc250VrrComputeRange(&s, &t60, BC250_VRR_OPTC2_MAX_VTOTAL, &r));

    // Hardware VTotal ceiling clamping (tiny MaxHwVTotal forces minHwUhz up; sub-FP2 cap refused cleanly)
    CHECK(!Bc250VrrComputeRange(&s, &t60, 4u, &r));
    s.Info.MinVHz = 20ul;
    CHECK(Bc250VrrComputeRange(&s, &t60, 1500u, &r));
    CHECK(r.VTotalMax <= 1500u - (t60.VSyncOffset + 1u));
    CHECK(r.VTotalMax > r.VTotalMin);

    // HDMI 2.1 mode-bound (VRRmax == 0) at 1080p60 uses nominal 60 Hz ceiling
    memset(&s, 0, sizeof(s));
    s.Kind = BC250_SINK_HDMI;
    s.Info.Reason = BC250_EDID_OK; s.Info.Hdmi = 1;
    s.Info.HasHfVsdb = 1; s.Info.HfVrrMinHz = 48ul; s.Info.HfVrrMaxHz = 0ul; s.Info.HfVrrModeBound = 1;
    s.TargetCount = 1ul; s.Targets[0] = t60;
    CHECK(Bc250VrrComputeRange(&s, &t60, BC250_VRR_OPTC2_MAX_VTOTAL, &r));
    CHECK(r.Protocol == BC250_VRR_PROTO_HDMI_VTEM && r.VTotalMin == 1125u && r.VTotalMax == 1406u);
}

static void TestScanLineExtendedVBlank(void)
{
    int inBlank = -1;
    unsigned scan = 999u;

    // Active line (< 1080)
    CHECK(Bc250VrrScanLineInBlank(500u, 1080u, 1125u, 3333u, &inBlank, &scan));
    CHECK(inBlank == 0 && scan == 500u);

    // Normal VBlank (1080..1124)
    CHECK(Bc250VrrScanLineInBlank(1080u, 1080u, 1125u, 3333u, &inBlank, &scan));
    CHECK(inBlank == 1 && scan == 0u);

    // VRR extended front porch (1125..3332) MUST succeed as InBlank=1, ScanLine=0
    CHECK(Bc250VrrScanLineInBlank(1125u, 1080u, 1125u, 3333u, &inBlank, &scan));
    CHECK(inBlank == 1 && scan == 0u);
    CHECK(Bc250VrrScanLineInBlank(3332u, 1080u, 1125u, 3333u, &inBlank, &scan));
    CHECK(inBlank == 1 && scan == 0u);

    // Beyond VrrMaxTotal (>= 3333) -> refused
    CHECK(!Bc250VrrScanLineInBlank(3333u, 1080u, 1125u, 3333u, &inBlank, &scan));

    // Non-VRR (VrrMaxTotal == 0): 1125 refused as before
    CHECK(!Bc250VrrScanLineInBlank(1125u, 1080u, 1125u, 0u, &inBlank, &scan));
}

int main(void)
{
    TestSinkAdmission();
    TestComputeRangeAndDuration();
    TestScanLineExtendedVBlank();
    printf("vrr_policy_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
