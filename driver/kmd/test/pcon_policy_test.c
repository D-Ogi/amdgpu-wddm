/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host unit tests for DP 1.4 -> HDMI 2.1 PCON policy (pcon_policy.h), unclamped EDID target
// list & YCbCr 4:2:0 VIC matching (edid.c), HDR10 10-bit PCON admission (hdr10_policy.h),
// and HDMI 2.1 HF-VSDB VRR over PCON (vrr_policy.h).
#include <stdio.h>
#include <string.h>
#include "../pcon_policy.h"
#include "../hdr10_policy.h"
#include "../vrr_policy.h"

static unsigned g_checks, g_failures;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failures; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static BC250_TARGET_TIMING makeTiming(unsigned long khz, unsigned long w, unsigned long h,
    unsigned long hb, unsigned long vb)
{
    BC250_TARGET_TIMING t;
    memset(&t, 0, sizeof(t));
    t.PixelClockKhz = khz;
    t.HActive = w; t.HBlank = hb; t.HSyncOffset = 48ul; t.HSyncWidth = 32ul;
    t.VActive = h; t.VBlank = vb; t.VSyncOffset = 3ul; t.VSyncWidth = 5ul;
    t.Flags = 0x1Eu;
    return t;
}

static BC250_TARGET_TIMING makeVic97Timing(void)
{
    // CTA-861 VIC 97: 3840x2160 @ 60 Hz (594 MHz, HBlank 560, VBlank 90).
    BC250_TARGET_TIMING t;
    memset(&t, 0, sizeof(t));
    t.PixelClockKhz = 594000ul;
    t.HActive = 3840ul; t.HBlank = 560ul; t.HSyncOffset = 176ul; t.HSyncWidth = 88ul;
    t.VActive = 2160ul; t.VBlank = 90ul; t.VSyncOffset = 8ul; t.VSyncWidth = 10ul;
    t.Flags = 0x1Eu;
    return t;
}

static void initPconSink(BC250_SINK* s, unsigned pconFrlGbps, unsigned sinkFrlGbps, unsigned sourceCtl)
{
    memset(s, 0, sizeof(*s));
    s->Kind = BC250_SINK_DP;
    s->Dpcd[0] = 0x14u; // DPCD 1.4
    s->Dpcd[1] = 0x1Eu; // HBR3 (8.1 Gbps)
    s->Dpcd[2] = 0x84u; // 4 lanes + enhanced framing
    s->Dpcd[5] = 0x09u; // downstream present + detailed cap info
    s->Dpcd[7] = 0x41u; // 1 downstream port + IGNORE_MSA_TIMING
    s->DownstreamRead = 1u;
    s->DownstreamType = BC250_DP_DOWNSTREAM_HDMI;
    s->DownstreamPort[0] = 0x03u; // DP_DS_PORT_TYPE_HDMI (type 3)
    s->DownstreamPort[1] = 240u;  // 600 MHz TMDS
    s->DownstreamPort[2] = (unsigned char)(0x01u | (Bc250PconFrlCodeFromGbps(pconFrlGbps) << 2) | (sourceCtl ? 0x20u : 0u)); // 10 bpc + FRL
    s->DownstreamPort[3] = 0xD4u; // 420 pass-through + 444->420 + BT709 + BT2020
    s->DownstreamKhz = 600000ul;
    s->MaxPixelClockKhz = 600000ul;
    s->ExtCaps.IgnoreMsaTiming = 1u;
    s->ExtCaps.VscSdpColorimetry = 1u;
    s->ExtCaps.AdaptiveSyncSdp = 1u;
    s->ExtCaps.PconMaxFrlGbps = pconFrlGbps;
    s->ExtCaps.PconSourceCtlMode = sourceCtl;
    s->ExtCaps.PconYCbCr420PassThrough = 1u;
    s->ExtCaps.PconYCbCr444To420Conv = 1u;
    s->ExtCaps.PconRgbToYCbCrBt709 = 1u;
    s->ExtCaps.PconRgbToYCbCrBt2020 = 1u;

    s->Info.Reason = BC250_EDID_OK;
    s->Info.Hdmi = 1;
    s->Info.HdmiDc30bit = 1;
    s->Info.MaxTmdsClockKhz = 340000ul; // legacy HDMI 1.4 VSDB clamp
    s->Info.HasHfVsdb = 1;
    s->Info.HfVersion = 1u;
    s->Info.HfMaxTmdsClockKhz = 600000ul;
    s->Info.HfMaxFrlRate = (unsigned char)Bc250PconFrlCodeFromGbps(sinkFrlGbps);
    s->Info.HfMaxFrlGbps = sinkFrlGbps;
    s->Info.HfYCbCr420Dc = BC250_EDID_HF_DC_420_10BPC;
    s->Info.HasColorimetry = 1;
    s->Info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_RGB | BC250_EDID_COLOR_BT2020_YCC;
    s->Info.HasHdrStatic = 1;
    s->Info.HdrEotf = BC250_EDID_HDR_EOTF_PQ;
    s->Info.HdrStaticDescriptors = BC250_EDID_HDR_SM_TYPE1;
}

int main(void)
{
    BC250_SINK sink;
    BC250_PCON_PLAN plan;
    BC250_TARGET_TIMING t1080 = makeTiming(148500ul, 1920ul, 1080ul, 280ul, 45ul);
    BC250_TARGET_TIMING t1440_165 = makeTiming(645120ul, 2560ul, 1440ul, 160ul, 60ul);
    BC250_TARGET_TIMING t4k60 = makeVic97Timing();
    BC250_TARGET_TIMING t4k100 = makeTiming(864000ul, 3840ul, 2160ul, 160ul, 60ul);
    BC250_TARGET_TIMING t4k120 = makeTiming(1065000ul, 3840ul, 2160ul, 160ul, 60ul);
    unsigned long vmin = 0, vmax = 0;
    unsigned proto = 0;

    // 1. Rate ladder & bitmask math
    CHECK(Bc250PconFrlCodeFromGbps(9u) == 1u && Bc250PconFrlCodeFromGbps(48u) == 6u);
    CHECK(Bc250PconFrlCodeFromGbps(12u) == 0u && Bc250PconFrlCodeFromGbps(0u) == 0u);
    CHECK(Bc250PconFrlLowerGbps(48u) == 40u && Bc250PconFrlLowerGbps(18u) == 9u && Bc250PconFrlLowerGbps(9u) == 0u);
    CHECK(Bc250PconFrlMaskRange(24u, 48u) == 0x3Cu); // bits 2..5
    CHECK(Bc250PconFrlMaskRange(9u, 9u) == 0x01u);
    CHECK(Bc250PconFrlMaskRange(32u, 18u) == 0u);
    CHECK(Bc250PconMinFrlForKbps(14256000ull) == 18u); // 4K@60 8bpc -> 18G
    CHECK(Bc250PconMinFrlForKbps(17820000ull) == 24u); // 4K@60 10bpc -> 24G
    CHECK(Bc250PconMinFrlForKbps(15482880ull) == 24u); // 1440p@165 8bpc -> 24G
    CHECK(Bc250PconMinFrlForKbps(25920000ull) == 32u); // 4K@100 10bpc -> 32G
    CHECK(Bc250PconMinFrlForKbps(45000000ull) == 0u);  // > 48G uncompressed

    // 2. PCON capability gating & negative controls
    initPconSink(&sink, 48u, 40u, 1u);
    CHECK(Bc250PconCapable(&sink));
    CHECK(Bc250PconMaxFrlGbps(&sink, 0u, 0) == 40u);  // min(48, 40)
    CHECK(Bc250PconMaxFrlGbps(&sink, 24u, 0) == 24u); // attachment ceiling
    CHECK(Bc250PconMaxFrlGbps(&sink, 0u, 1) == 0u);   // blocked

    // DP++ (type 5) MUST be refused even if FRL bytes are non-zero.
    sink.DownstreamPort[0] = 0x05u;
    CHECK(!Bc250PconCapable(&sink));
    sink.DownstreamPort[0] = 0x03u;

    // Missing HF-VSDB or HfMaxFrlGbps == 0 refused.
    sink.Info.HasHfVsdb = 0;
    CHECK(!Bc250PconCapable(&sink));
    sink.Info.HasHfVsdb = 1;
    sink.Info.HfMaxFrlGbps = 0ul;
    CHECK(!Bc250PconCapable(&sink));
    sink.Info.HfMaxFrlGbps = 40ul;

    // 3. TMDS-sufficient vs FRL-required planning
    CHECK(Bc250PconPlanMode(&sink, &t1080, 8u, 0, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_PCON_MODE_TMDS && plan.ColorConv == BC250_PCON_COLOR_CONV_NONE && plan.TmdsFallbackAllowed);

    // 4K@60 8 bpc fits 600 MHz TMDS -> stays in TMDS.
    CHECK(Bc250PconPlanMode(&sink, &t4k60, 8u, 0, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_PCON_MODE_TMDS);

    // 4K@60 10 bpc HDR10 (594 * 5/4 = 742.5 MHz > 600 MHz TMDS) -> requires 24G FRL!
    CHECK(Bc250PconPlanMode(&sink, &t4k60, 10u, 1, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_PCON_MODE_FRL && plan.MinFrlGbps == 24u && plan.MaxFrlGbps == 40u && plan.SourceCtl == 1u);
    CHECK(plan.ColorConv == BC250_PCON_COLOR_CONV_NONE && !plan.TmdsFallbackAllowed);

    // Refused at 18G ceiling when no 4:2:0 VIC authorization exists.
    CHECK(!Bc250PconPlanMode(&sink, &t4k60, 10u, 1, 18u, 0, &plan));

    // 1440p@165 8 bpc (645.12 MHz > 600 MHz TMDS) -> 24G FRL.
    CHECK(Bc250PconPlanMode(&sink, &t1440_165, 8u, 0, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_PCON_MODE_FRL && plan.MinFrlGbps == 24u);

    // 4K@100 10 bpc (864 MHz, fits HBR3x4 10 bpc = 864 MHz) -> 32G FRL.
    CHECK(Bc250PconPlanMode(&sink, &t4k100, 10u, 1, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_PCON_MODE_FRL && plan.MinFrlGbps == 32u);

    // 4K@120 8 bpc (1065 MHz <= HBR3x4 1080 MHz) -> 32G FRL; 10 bpc exceeds DP HBR3x4 (864 MHz) -> refused.
    CHECK(Bc250PconPlanMode(&sink, &t4k120, 8u, 0, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_PCON_MODE_FRL && plan.MinFrlGbps == 32u);
    CHECK(!Bc250PconPlanMode(&sink, &t4k120, 10u, 1, 0u, 0, &plan));

    // PCON port[2]&3 == 0 (8 bpc only) refuses 10 bpc even with 48G FRL.
    sink.DownstreamPort[2] &= 0xFCu;
    CHECK(!Bc250PconSupports10Bpc(&sink));
    CHECK(!Bc250PconPlanMode(&sink, &t4k60, 10u, 1, 0u, 0, &plan));
    CHECK(!Bc250SinkTargetSupports10BitEx(&sink, &t4k60, 0u, 0u, 1, 1, 0u, 0));
    sink.DownstreamPort[2] |= 0x01u;

    // 4. HDR10 10-bit admission unlocks 4K@60 10-bit when PconAdmitted=1 (refused when PconAdmitted=0).
    CHECK(!Bc250SinkTargetSupports10BitEx(&sink, &t4k60, 0u, 0u, 0, 0, 0u, 0));
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &t4k60, 0u, 0u, 1, 1, 0u, 0));
    CHECK(!Bc250SinkTargetSupports10BitEx(&sink, &t4k60, 0u, 0u, 1, 1, 0u, 1)); // FrlBlocked -> refused

    // 5. PCON RGB->YCbCr 4:2:0 conversion path when FRL is capped to 18G (or blocked) & VIC 97 is in 4:2:0 CapMap.
    sink.Info.CtaVicCount = 2ul;
    sink.Info.CtaVics[0] = 16u;
    sink.Info.CtaVics[1] = 97u;
    sink.Info.HasYCbCr420CapMap = 1;
    sink.Info.YCbCr420CapMapMask = (1ull << 1); // bit 1 -> VIC 97
    CHECK(Bc250EdidTimingAllowsYCbCr420(&sink.Info, &t4k60));
    CHECK(!Bc250EdidTimingAllowsYCbCr420(&sink.Info, &t1080));

    // Reuse a single plan as the FRL ceiling and the downstream TMDS
    // limit change. RGB has priority over a permitted 4:2:0 conversion.
    CHECK(Bc250PconPlanMode(&sink, &t4k60, 10u, 1, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_PCON_MODE_FRL && plan.ColorConv == BC250_PCON_COLOR_CONV_NONE);
    CHECK(plan.MinFrlGbps == 24u && plan.MaxFrlGbps == 40u && !plan.TmdsFallbackAllowed);
    CHECK(plan.TmdsClockKhz == 742500ul && plan.RequiredKbps == 17820000ull);

    sink.DownstreamKhz = 300000ul;
    CHECK(Bc250PconPlanMode(&sink, &t4k60, 10u, 1, 18u, 0, &plan));
    CHECK(plan.Mode == BC250_PCON_MODE_FRL && plan.ColorConv == BC250_PCON_COLOR_CONV_BT2020_420);
    CHECK(plan.MinFrlGbps == 18u && plan.MaxFrlGbps == 18u && !plan.TmdsFallbackAllowed);
    CHECK(plan.TmdsClockKhz == 371250ul && plan.RequiredKbps == 8910000ull);
    sink.DownstreamKhz = 600000ul;

    // 4K@60 10 bpc HDR10 with FrlBlocked=1: TMDS RGB 742.5 > 600, halved 4:2:0 TMDS = 371.25 <= 600 -> TMDS + BT2020_420!
    CHECK(Bc250PconPlanMode(&sink, &t4k60, 10u, 1, 0u, 1, &plan));
    CHECK(plan.Mode == BC250_PCON_MODE_TMDS && plan.ColorConv == BC250_PCON_COLOR_CONV_BT2020_420);

    CHECK(plan.TmdsFallbackAllowed && !plan.MinFrlGbps && !plan.MaxFrlGbps);
    CHECK(plan.TmdsClockKhz == 371250ul && plan.RequiredKbps == 8910000ull);

    // Without 10-bit 4:2:0 deep color in HF-VSDB, 10-bit 4:2:0 MUST be refused.
    sink.Info.HfYCbCr420Dc = 0u;
    CHECK(!Bc250PconPlanMode(&sink, &t4k60, 10u, 1, 0u, 1, &plan));
    CHECK(plan.Mode == BC250_PCON_MODE_NONE && plan.ColorConv == BC250_PCON_COLOR_CONV_NONE);
    CHECK(!plan.TmdsFallbackAllowed && !plan.MinFrlGbps && !plan.MaxFrlGbps);
    CHECK(plan.SourceCtl && plan.TmdsClockKhz == 742500ul && plan.RequiredKbps == 17820000ull);
    sink.Info.HfYCbCr420Dc = BC250_EDID_HF_DC_420_10BPC;

    // Without BT2020 conversion matrix in 0x083[7], HDR10 4:2:0 refused while SDR 4:2:0 (BT709) still works.
    sink.ExtCaps.PconRgbToYCbCrBt2020 = 0u;
    CHECK(!Bc250PconPlanMode(&sink, &t4k60, 10u, 1, 0u, 1, &plan));
    CHECK(Bc250PconPlanMode(&sink, &t4k60, 10u, 0, 0u, 1, &plan));
    CHECK(plan.ColorConv == BC250_PCON_COLOR_CONV_BT709_420);
    sink.ExtCaps.PconRgbToYCbCrBt2020 = 1u;

    // 6. Bc250SinkApplyPconLimit lifts 340 MHz HDMI 1.4 EDID clamp + 600 MHz TMDS cap -> unlocks 4K@120!
    sink.Info.TargetCount = 3ul;
    sink.Info.Targets[0] = t1080;
    sink.Info.Targets[1] = t4k60;
    sink.Info.Targets[2] = t4k120;
    sink.TargetCount = Bc250EdidTargetList(&sink.Info, sink.MaxPixelClockKhz, 4096ul, 2160ul, sink.Targets, BC250_EDID_MAX_MODES);
    CHECK(sink.TargetCount == 1ul); // clamped by HDMI 1.4 MaxTmdsClockKhz = 340 MHz!
    CHECK(Bc250SinkApplyPconLimit(&sink, BC250_DP_MAX_PIXEL_KHZ, 4096ul, 2160ul));
    CHECK(sink.MaxPixelClockKhz == BC250_DP_MAX_PIXEL_KHZ); // 40G FRL > 1080 MHz, bounded by DP HBR3x4
    CHECK(sink.TargetCount == 3ul); // 1080p, 4K@60, and 4K@120 all admitted!

    // 7. VRR HDMI 2.1 HF-VSDB over PCON requires AdaptiveSyncSdp + IgnoreMsaTiming.
    sink.Info.HfVrrMinHz = 48ul;
    sink.Info.HfVrrMaxHz = 120ul;
    CHECK(Bc250SinkSupportsVrr(&sink, &vmin, &vmax, &proto));
    CHECK(vmin == 48ul && vmax == 120ul && proto == BC250_VRR_PROTO_DP);
    sink.ExtCaps.AdaptiveSyncSdp = 0u;
    CHECK(!Bc250SinkSupportsVrr(&sink, &vmin, &vmax, &proto));
    sink.ExtCaps.AdaptiveSyncSdp = 1u;
    sink.ExtCaps.IgnoreMsaTiming = 0u;
    CHECK(!Bc250SinkSupportsVrr(&sink, &vmin, &vmax, &proto));
    sink.ExtCaps.IgnoreMsaTiming = 1u;

    // 8. Round 1 audit regression tests:
    // (a) Mode-bound HDMI 2.1 VRR (HfVrrModeBound=1) over PCON at fractional 59.94 Hz keeps VTotalMin == VTotalNominal.
    {
        BC250_VRR_RANGE vr;
        BC250_TARGET_TIMING t5994 = makeTiming(593406ul, 3840ul, 2160ul, 560ul, 90ul); // 59.94 Hz
        sink.Info.HfVrrMaxHz = 0ul;
        sink.Info.HfVrrModeBound = 1;
        sink.Info.HasRange = 0;
        CHECK(Bc250VrrComputeRange(&sink, &t5994, BC250_VRR_OPTC2_MAX_VTOTAL, &vr));
        CHECK(vr.VTotalMin == vr.VTotalNominal && vr.MaxRefreshUhz == vr.NominalRefreshUhz);
        sink.Info.HfVrrModeBound = 0;
        sink.Info.HfVrrMaxHz = 120ul;
    }
    // (b) 8-bit-only HDMI 2.1 sink (HdmiDc30bit == 0, HfYCbCr420Dc == 0) refuses 10-bit RGB over FRL.
    sink.Info.HdmiDc30bit = 0;
    sink.Info.HfYCbCr420Dc = 0u;
    CHECK(!Bc250SinkSupports10BitEx(&sink, 1));
    CHECK(Bc250PconEffectiveMaxPixelClockKhz(&sink, 10u, 0u, 0) == 0ul);
    CHECK(!Bc250PconPlanMode(&sink, &t4k60, 10u, 1, 0u, 0, &plan));
    CHECK(plan.ColorConv == BC250_PCON_COLOR_CONV_NONE); // refused plan leaves ColorConv == NONE
    sink.Info.HdmiDc30bit = 1;
    sink.Info.HfYCbCr420Dc = BC250_EDID_HF_DC_420_10BPC;

    // (c) BT.2020-YCC-only TV (BT2020_RGB == 0) skips RGB Steps 1-2 and chooses BT2020_420 (refuses non-4:2:0 timing).
    sink.Info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_YCC;
    CHECK(Bc250SinkSupportsHdr10Ex(&sink, 1));
    CHECK(!Bc250SinkSupportsHdr10Ex(&sink, 0));
    CHECK(Bc250PconPlanMode(&sink, &t4k60, 10u, 1, 0u, 0, &plan));
    CHECK(plan.ColorConv == BC250_PCON_COLOR_CONV_BT2020_420);
    CHECK(!Bc250PconPlanMode(&sink, &t4k100, 10u, 1, 0u, 0, &plan)); // t4k100 is not in 4:2:0 CapMap -> refused

    printf("pcon_policy_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
