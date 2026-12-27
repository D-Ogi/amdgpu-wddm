/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host unit tests for DSC 1.2a policy (driver/kmd/dsc_policy.h) in both release and lab flavours.
// Proves DCN 2.01 (DscCount == 0) always fails closed while DscCount > 0 rows plan DP SST,
// PCON Decompressor, and PCON DSC Pass-Through cleanly with uncompressed-first arbitration.
#include <stdio.h>
#include <string.h>
#include "../dsc_policy.h"

static unsigned g_checks, g_failures;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failures; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static BC250_DCN_CAPS MakeDcn3Caps(unsigned DscGate, unsigned PconGate)
{
    BC250_DCN_CAPS c = Bc250DcnCaps201;
    c.DscCount = 4u;
    c.DscMaxSliceWidth = 5184u;
    c.DscLineBufBitDepth = 13u;
    c.DscMaxThroughputMps = 1200u;
    c.DscSlicesPerEngineMask = BC250_DSC_SLICE_BIT(1u) | BC250_DSC_SLICE_BIT(2u) | BC250_DSC_SLICE_BIT(4u);
    c.Dsc = DscGate;
    c.Pcon = PconGate;
    return c;
}

static void InitDp14DscSink(BC250_SINK *s, uint8_t RateCode, uint8_t Lanes, int Fec)
{
    memset(s, 0, sizeof(*s));
    s->Kind = BC250_SINK_DP;
    s->Dpcd[0] = 0x14u;
    s->Dpcd[1] = RateCode;
    s->Dpcd[2] = (uint8_t)(0x80u | Lanes);
    s->ExtCaps.FecCapable = Fec ? 1u : 0u;
    s->DscCaps.Valid = 1u;
    s->DscCaps.DecompressionSupported = 1u;
    s->DscCaps.VersionMajor = 1u;
    s->DscCaps.VersionMinor = 2u;
    s->DscCaps.RcBufferBytes = 16384u;
    s->DscCaps.SliceCountMask = BC250_DSC_SLICE_BIT(1u) | BC250_DSC_SLICE_BIT(2u) |
                                BC250_DSC_SLICE_BIT(4u) | BC250_DSC_SLICE_BIT(8u);
    s->DscCaps.LineBufBitDepth = 13u;
    s->DscCaps.BlockPredSupported = 1u;
    s->DscCaps.ColorFormats = BC250_DSC_FMT_RGB | BC250_DSC_FMT_YCBCR444;
    s->DscCaps.ColorDepths = BC250_DSC_DEPTH_8BPC | BC250_DSC_DEPTH_10BPC | BC250_DSC_DEPTH_12BPC;
    s->DscCaps.ThroughputMode0Mps = 650u;
    s->DscCaps.MaxSliceWidth = 2560u;
    s->DscCaps.BppIncrementDiv = 16u;
}

static void InitPconSink(BC250_SINK *s, uint8_t DpRate, unsigned FrlGbps, int PconDecomp, int PconPass, int HdmiDsc)
{
    InitDp14DscSink(s, DpRate, 4u, 1);
    s->Dpcd[5] = 0x15u; // Detailed downstream port information, TMDS class.
    s->DownstreamRead = 1u;
    s->DownstreamPort[0] = 0x03u; // HDMI PCON (never DP++ 0x05)
    s->DownstreamPort[1] = 240u;  // 600 MHz TMDS
    s->DownstreamPort[2] = 0x3Au; // FRL 48 Gbps, source control, >= 10 bpc
    s->DownstreamKhz = Bc250DpDownstreamLimit(s->Dpcd, s->DownstreamPort, &s->DownstreamType);
    Bc250DpDecodeExtCaps(s->Dpcd, NULL, 0u, 0u, 0u, 0u, 1u,
        (uint8_t)((PconDecomp ? 1u : 0u) | (PconPass ? 2u : 0u)), 1u, 1u,
        s->DownstreamPort, s->DownstreamType, 0u, 0u, 0u, &s->ExtCaps);
    CHECK(s->DownstreamType == BC250_DP_DOWNSTREAM_HDMI && s->DownstreamKhz == 600000ul);
    CHECK(s->ExtCaps.PconMaxFrlGbps == FrlGbps && s->ExtCaps.PconSourceCtlMode);
    s->DscCaps.DecompressionSupported = PconDecomp ? 1u : 0u;
    s->DscCaps.PassthroughSupported = PconPass ? 1u : 0u;
    s->Info.Reason = BC250_EDID_OK;
    s->Info.Hdmi = 1;
    s->Info.HdmiDc30bit = 1;
    s->Info.HasHfVsdb = 1;
    s->Info.HfMaxTmdsClockKhz = 600000ul;
    s->Info.HfMaxFrlRate = 6u;
    s->Info.HfMaxFrlGbps = FrlGbps;
    s->Info.HasColorimetry = 1;
    s->Info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_RGB;
    s->Info.HasHdrStatic = 1;
    s->Info.HdrEotf = BC250_EDID_HDR_EOTF_PQ;
    s->Info.HdrStaticDescriptors = BC250_EDID_HDR_SM_TYPE1;
    if (HdmiDsc) {
        s->Info.HfDsc1p2 = 1;
        s->Info.HfDscAllBpp = 1;
        s->Info.HfDscMaxBpc = 12u;
        s->Info.HfDscMaxFrlRate = 6u;
        s->Info.HfDscMaxFrlGbps = FrlGbps;
        s->Info.HfDscMaxSlices = 5u; // up to 8 slices @ 400 MP/s
        s->Info.HfDscTotalChunkBytes = 32768ul;
    }
}

// Every extended case here uses an FEC-capable DP decoder.
static void DecodeExtension(BC250_SINK *s)
{
    Bc250DpDecodeExtCaps(s->Dpcd, s->ExtDpcd, 0u, 0u, 0u, 0u, 1u, 1u, 1u, 1u,
                         s->DownstreamRead ? s->DownstreamPort : NULL, s->DownstreamType,
                         0u, 0u, 0u, &s->ExtCaps);
    CHECK(s->ExtCaps.ExtCapsRead && s->ExtCaps.FecCapable);
}

static void CheckNoCompression(const BC250_DCN_CAPS *caps, const BC250_SINK *sink,
                               const BC250_TARGET_TIMING *timing)
{
    BC250_DSC_PLAN plan, empty;
    memset(&plan, 0xA5, sizeof(plan));
    memset(&empty, 0, sizeof(empty));
    CHECK(!Bc250DscPlanMode(caps, sink, timing, 10u, 0, 0u, 0u, 0, &plan));
    CHECK(memcmp(&plan, &empty, sizeof(plan)) == 0);
}

static void CheckBranchRoutes(const BC250_DCN_CAPS *caps, const BC250_TARGET_TIMING *timing,
                              const BC250_TARGET_TIMING *raw)
{
    BC250_DSC_PLAN plan;
    BC250_SINK s, direct, pcon;
    BC250_DCN_CAPS noPcon = *caps;
    noPcon.Pcon = BC250_DCN_FEAT_NONE;
    InitDp14DscSink(&direct, 30u, 4u, 1);
    InitPconSink(&pcon, 30u, 48u, 1, 0, 0);
    CHECK(Bc250DscPlanMode(caps, &direct, timing, 10u, 0, 0u, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_DSC_PLAN_DP_SST);
    CHECK(Bc250DscPlanMode(caps, &pcon, timing, 10u, 0, 0u, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_DSC_PLAN_PCON_DECOMPRESS);

    // A branch must never become a direct decoder when either FRL endpoint is missing.
    s = pcon;
    s.Info.HfMaxFrlGbps = 0ul;
    CheckNoCompression(caps, &s, timing);
    CheckNoCompression(&noPcon, &s, timing);
    CHECK(Bc250DscPlanMode(&noPcon, &s, raw, 8u, 0, 0u, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_DSC_PLAN_NONE && plan.RxMode == BC250_DP_DSC_RX_DISABLE);
    s = pcon;
    s.ExtCaps.PconMaxFrlGbps = 0u;
    CheckNoCompression(caps, &s, timing);
    s = pcon;
    s.DownstreamPort[0] = 5u; // DP++
    CheckNoCompression(caps, &s, timing);
    s = pcon;
    s.DownstreamRead = 0u;
    CheckNoCompression(caps, &s, timing);

    // Conflicting raw and decoded information also disqualifies a PCON plan.
    s = pcon;
    s.Dpcd[5] = 0x05u; // No detailed port data.
    CheckNoCompression(caps, &s, timing);
    s = pcon;
    s.DownstreamPort[2] = 0x36u; // 40 Gbps, cached value still 48.
    CheckNoCompression(caps, &s, timing);
    s = pcon;
    s.Dpcd[14] = 0x80u;
    memcpy(s.ExtDpcd, s.Dpcd, sizeof(s.ExtDpcd));
    DecodeExtension(&s);
    s.Dpcd[5] = 0u;
    CheckNoCompression(caps, &s, timing);

    // Each signal alone must prevent an ambiguous direct route.
    s = direct;
    s.DownstreamRead = 1u;
    CheckNoCompression(caps, &s, timing);
    s = direct;
    s.DownstreamType = BC250_DP_DOWNSTREAM_DP;
    CheckNoCompression(caps, &s, timing);
    s = direct;
    s.DownstreamKhz = 340000ul;
    CheckNoCompression(caps, &s, timing);
    s = direct;
    s.ExtCaps.PconMaxFrlGbps = 48u;
    CheckNoCompression(caps, &s, timing);
    s = direct;
    s.Dpcd[0] = 0x13u;
    CheckNoCompression(caps, &s, timing);
    s = direct;
    s.Dpcd[14] = 0x80u;
    CheckNoCompression(caps, &s, timing);
    memcpy(s.ExtDpcd, s.Dpcd, sizeof(s.ExtDpcd));
    DecodeExtension(&s);
    s.ExtDpcd[0] = 0xFFu;
    CheckNoCompression(caps, &s, timing);
    s.ExtDpcd[0] = 0x14u;
    s.ExtDpcd[14] = 0x87u;
    CheckNoCompression(caps, &s, timing);
    s.ExtDpcd[14] = 0x80u;
    s.ExtDpcd[5] = 1u;
    CheckNoCompression(caps, &s, timing);
    s.ExtDpcd[5] = 0u;
    s.Dpcd[5] = 1u;
    CheckNoCompression(caps, &s, timing);
    s = direct;
    s.Dpcd[5] = 0x05u;
    CheckNoCompression(caps, &s, timing);
}

// The CEC retry can supply new receiver bytes without a new feature decode.
// The original HBR2 budget still admits RGB8, but it does not admit RGB10.
static void CheckCecRetry(const BC250_DCN_CAPS *caps, const BC250_TARGET_TIMING *timing, int pcon)
{
    BC250_TARGET_TIMING raw = { 594000ul, 3840ul, 560ul, 176ul, 88ul, 2160ul, 90ul, 8ul, 10ul, 0x1Eu };
    BC250_SINK s;
    BC250_DSC_PLAN plan;
    if (pcon) InitPconSink(&s, 20u, 48u, 1, 0, 0);
    else InitDp14DscSink(&s, 20u, 4u, 1);
    s.Dpcd[14] = 0x80u;
    memcpy(s.ExtDpcd, s.Dpcd, sizeof(s.ExtDpcd));
    s.ExtDpcd[1] = 30u;
    CHECK(!s.ExtCaps.ExtCapsRead);
    CHECK(Bc250DscPlanMode(&Bc250DcnCaps201, &s, &raw, 8u, 0, 0u, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_DSC_PLAN_NONE && plan.RxMode == BC250_DP_DSC_RX_DISABLE);
    CHECK(plan.LinkRateCode == 20u && plan.Lanes == 4u);
    CheckNoCompression(caps, &s, &raw);
    CheckNoCompression(caps, &s, timing);

    // With no advertised extension, reject the same stray receiver data.
    s.Dpcd[14] = 0u;
    CHECK(!Bc250DscPlanMode(caps, &s, &raw, 8u, 0, 0u, 0u, 0, &plan));
    s.Dpcd[14] = 0x80u;
    DecodeExtension(&s);
    s.ExtDpcd[1] = 10u;
    CHECK(!Bc250DscPlanMode(&Bc250DcnCaps201, &s, &raw, 8u, 0, 0u, 0u, 0, &plan));
    s.ExtDpcd[0] = 0x13u;
    s.ExtDpcd[1] = 20u;
    CHECK(!Bc250DscPlanMode(caps, &s, &raw, 8u, 0, 0u, 0u, 0, &plan));
}

static void CheckRawCaps(const BC250_DCN_CAPS *caps, const BC250_TARGET_TIMING *raw)
{
    BC250_SINK s;
    BC250_DSC_PLAN plan;
    InitDp14DscSink(&s, 20u, 4u, 1);
    s.Dpcd[0] = 0xFFu;
    CHECK(!Bc250DscPlanMode(caps, &s, raw, 8u, 0, 0u, 0u, 0, &plan));
    s.Dpcd[0] = 0u;
    CHECK(!Bc250DscPlanMode(caps, &s, raw, 8u, 0, 0u, 0u, 0, &plan));
    s.Dpcd[0] = 0x13u;
    s.Dpcd[14] = 0x07u;
    CHECK(!Bc250DscPlanMode(caps, &s, raw, 8u, 0, 0u, 0u, 0, &plan));
    s.Dpcd[14] = 0x87u;
    CHECK(!Bc250DscPlanMode(caps, &s, raw, 8u, 0, 0u, 0u, 0, &plan));
    s.Dpcd[14] = 0x86u;
    CHECK(Bc250DscPlanMode(caps, &s, raw, 8u, 0, 0u, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_DSC_PLAN_NONE && plan.LinkRateCode == 20u);
}

static void CheckRouteInputs(void)
{
    BC250_SINK s;
    InitDp14DscSink(&s, 20u, 4u, 1);
    CHECK(!Bc250DscRouteValid(NULL, s.Dpcd, 0));
    CHECK(!Bc250DscRouteValid(&s, NULL, 0));
    s.Dpcd[0] = 0x13u;
    memcpy(s.ExtDpcd, s.Dpcd, sizeof(s.ExtDpcd));
    s.ExtDpcd[0] = 0x14u;
    CHECK(!Bc250DscRouteValid(&s, s.Dpcd, 0));
    s.ExtDpcd[0] = 0xFFu;
    CHECK(!Bc250DscRouteValid(&s, s.ExtDpcd, 0));
    InitPconSink(&s, 20u, 48u, 1, 0, 0);
    s.ExtCaps.PconMaxFrlGbps = 0u;
    s.DownstreamPort[2] = 0u;
    CHECK(!Bc250DscRouteValid(&s, s.Dpcd, 1));
}

static void CheckExtendedPcon(const BC250_DCN_CAPS *caps, const BC250_TARGET_TIMING *timing)
{
    BC250_TARGET_TIMING raw = { 594000ul, 3840ul, 560ul, 176ul, 88ul, 2160ul, 90ul, 8ul, 10ul, 0x1Eu };
    BC250_SINK sink;
    BC250_DSC_PLAN plan;
    BC250_PCON_PLAN base;

    // 594 MHz RGB10 is too large for HBR2 x4 (576 MHz) but fits HBR3 x4.
    InitPconSink(&sink, 20u, 48u, 1, 0, 0);
    sink.Dpcd[14] = 0x80u;
    memcpy(sink.ExtDpcd, sink.Dpcd, sizeof(sink.ExtDpcd));
    sink.ExtDpcd[1] = 30u;
    // A later CEC probe can fill ExtDpcd after the feature decode used the base.
    CHECK(!sink.ExtCaps.ExtCapsRead);
    CheckNoCompression(&Bc250DcnCaps201, &sink, &raw);
    CheckNoCompression(caps, &sink, timing);
    DecodeExtension(&sink);
    CHECK(sink.ExtCaps.PconMaxFrlGbps == 48u);
    CHECK(!Bc250PconPlanMode(&sink, &raw, 10u, 0, 0u, 0, &base));
    CHECK(Bc250DscPlanMode(caps, &sink, &raw, 10u, 0, 0u, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_DSC_PLAN_NONE && plan.LinkRateCode == 30u);
    CHECK(Bc250DscPlanMode(caps, &sink, &raw, 10u, 0, 20u, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_DSC_PLAN_PCON_DECOMPRESS && plan.LinkRateCode == 20u);
    CHECK(Bc250DscPlanMode(caps, &sink, timing, 10u, 0, 0u, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_DSC_PLAN_PCON_DECOMPRESS && plan.LinkRateCode == 30u);
    CHECK(!Bc250DscPlanMode(caps, &sink, timing, 10u, 0, 0u, 0u, 1, &plan));
    sink.ExtDpcd[5] = 0u;
    CheckNoCompression(caps, &sink, timing);
    CheckNoCompression(&Bc250DcnCaps201, &sink, &raw);
    sink.ExtDpcd[5] = sink.Dpcd[5];
    sink.Dpcd[14] = 0u;
    CheckNoCompression(&Bc250DcnCaps201, &sink, &raw);
    // Loss of an extension must not disable the lower, base-only raw mode.
    memset(sink.ExtDpcd, 0, sizeof(sink.ExtDpcd));
    sink.ExtCaps.ExtCapsRead = 0u;
    sink.Dpcd[14] = 0x80u;
    CHECK(Bc250DscPlanMode(&Bc250DcnCaps201, &sink, &raw, 8u, 0, 0u, 0u, 0, &plan));
    CHECK(plan.Mode == BC250_DSC_PLAN_NONE && plan.LinkRateCode == 20u);
}

int main(void)
{
    BC250_SINK sink;
    BC250_DSC_PLAN plan;
    BC250_DCN_CAPS dcn3Proven = MakeDcn3Caps(BC250_DCN_FEAT_PROVEN, BC250_DCN_FEAT_PROVEN);
    BC250_DCN_CAPS dcn3Witness = MakeDcn3Caps(BC250_DCN_FEAT_WITNESS, BC250_DCN_FEAT_WITNESS);
    BC250_DCN_CAPS zeroDscProven = dcn3Proven;
    // Timings: 4K@60 (533.25 MHz), 4K@144 (1276 MHz), 4K@165 (1485 MHz), 8K@60 (2376 MHz)
    BC250_TARGET_TIMING t4k60  = { 533250ul,  3840ul, 160ul, 48ul, 32ul, 2160ul, 62ul, 3ul, 5ul, 0x1Eu };
    BC250_TARGET_TIMING t4k144 = { 1276000ul, 3840ul, 160ul, 48ul, 32ul, 2160ul, 62ul, 3ul, 5ul, 0x1Eu };
    BC250_TARGET_TIMING t4k120 = { 1066500ul, 3840ul, 160ul, 48ul, 32ul, 2160ul, 62ul, 3ul, 5ul, 0x1Eu };
    BC250_TARGET_TIMING t8k60  = { 2376000ul, 7680ul, 320ul, 96ul, 64ul, 4320ul, 124ul, 6ul, 10ul, 0x1Eu };

    zeroDscProven.DscCount = 0u;
    CheckBranchRoutes(&dcn3Proven, &t4k120, &t4k60);
    CheckExtendedPcon(&dcn3Proven, &t4k120);
    CheckCecRetry(&dcn3Proven, &t4k120, 0);
    CheckCecRetry(&dcn3Proven, &t4k120, 1);
    CheckRawCaps(&dcn3Proven, &t4k60);
    CheckRouteInputs();

    // 1. Direct DP SST HBR3 x4: 4K@60 8 bpc fits uncompressed -> PLAN_NONE even on DCN 2.01.
    InitDp14DscSink(&sink, 30u, 4u, 1);
    CHECK(Bc250DscPlanMode(&Bc250DcnCaps201, &sink, &t4k60, 8u, 0, 0u, 0u, 0, &plan) == 1);
    CHECK(plan.Mode == BC250_DSC_PLAN_NONE && plan.RxMode == BC250_DP_DSC_RX_DISABLE);

    // 2. Hard BC-250 / DCN 2.01 fail-closed proof: 4K@144 10 bpc exceeds HBR3 x4 (38.28 Gbps > 25.92 Gbps).
    //    MUST be refused on Bc250DcnCaps201 AND on synthetic {DscCount=0, Dsc=PROVEN} in BOTH flavours!
    CHECK(Bc250DscPlanMode(&Bc250DcnCaps201, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 0);
    CHECK(Bc250DscPlanMode(&zeroDscProven, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 0);

    // 3. Synthetic DCN 3.x with WITNESS gate: admitted in lab flavour, refused in release flavour.
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    CHECK(Bc250DscPlanMode(&dcn3Witness, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 1);
    CHECK(plan.Mode == BC250_DSC_PLAN_DP_SST && plan.RxMode == BC250_DP_DSC_RX_DECOMPRESS);
#else
    CHECK(Bc250DscPlanMode(&dcn3Witness, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 0);
#endif

    // 4. Synthetic DCN 3.x with PROVEN gate: 4K@144 10 bpc RGB over HBR3 x4 selects DP SST DSC (2 slices @ 650 MP/s, 4 slices @ 400 MP/s).
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 1);
    CHECK(plan.Mode == BC250_DSC_PLAN_DP_SST && plan.RxMode == BC250_DP_DSC_RX_DECOMPRESS);
    CHECK(plan.RequireFec == 1u && plan.NumSlicesH == 2u && plan.SliceWidth == 1920u && plan.SliceHeight == 108u);
    CHECK(plan.TargetBppX16 >= 128u && plan.TargetBppX16 <= 256u);
    CHECK(plan.CompressedKbps <= plan.AvailableLinkKbps);
    sink.DscCaps.ThroughputMode0Mps = 400u;
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 1);
    CHECK(plan.RequireFec == 1u && plan.NumSlicesH == 4u && plan.SliceWidth == 960u && plan.SliceHeight == 108u);
    sink.DscCaps.ThroughputMode0Mps = 650u;

    // 5. Negative controls on direct DP SST: FEC missing, RateLimit too low/invalid, Lanes == 3,
    //    invalid RateCode, invalid timing, branch line width, and encoder total throughput enforcement.
    sink.ExtCaps.FecCapable = 0u;
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 0);
    sink.ExtCaps.FecCapable = 1u;
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k144, 10u, 1, 10u, 0u, 0, &plan) == 0); // HBR x4 < 8 bpp min
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k144, 10u, 1, 15u, 0u, 0, &plan) == 0); // invalid RateLimit
    sink.Dpcd[1] = 0xFFu;
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 0); // bogus RateCode
    sink.Dpcd[1] = 30u;
    sink.Dpcd[2] = 0x83u; // invalid 3-lane DP link
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 0);
    sink.Dpcd[2] = 0x84u;
    {
        BC250_TARGET_TIMING badTiming = t4k60;
        badTiming.HBlank = 0ul;
        CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &badTiming, 8u, 0, 0u, 0u, 0, &plan) == 0);
    }
    // ExtDpcd HBR3 overrides base DPCD HBR2 when extended receiver caps are valid.
    sink.Dpcd[1] = 20u; sink.Dpcd[14] = 0x80u;
    sink.ExtDpcd[0] = 0x14u; sink.ExtDpcd[1] = 30u; sink.ExtDpcd[2] = 0x84u;
    CheckNoCompression(&dcn3Proven, &sink, &t4k144);
    DecodeExtension(&sink);
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 1 && plan.LinkRateCode == 30u);
    sink.Dpcd[1] = 30u; sink.Dpcd[14] = 0u; memset(sink.ExtDpcd, 0, sizeof(sink.ExtDpcd));
    sink.ExtCaps.ExtCapsRead = 0u;
    // Single-engine total throughput enforcement: DscCount == 1 @ 1200 MP/s MUST reject 1276 MHz even with 4 slices;
    // 2 engines @ 1200 MP/s (2400 MP/s total) rejects 2500 MHz even with 8 slices.
    {
        BC250_DCN_CAPS oneEng = dcn3Proven;
        BC250_TARGET_TIMING tTooFast = t8k60;
        oneEng.DscCount = 1u;
        CHECK(Bc250DscPlanMode(&oneEng, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 0);
        tTooFast.PixelClockKhz = 2500000ul;
        CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &tTooFast, 8u, 0, 0u, 0u, 0, &plan) == 0);
    }
    sink.DscCaps.BranchMaxLineWidth = 2560u;
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k144, 10u, 1, 0u, 0u, 0, &plan) == 0);
    sink.DscCaps.BranchMaxLineWidth = 0u;

    // 6. PCON uncompressed-first arbitration: 4K@60 10 bpc fits HBR3 x4 & FRL 48G uncompressed -> PLAN_NONE.
    InitPconSink(&sink, 30u, 48u, 1, 1, 1);
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k60, 10u, 1, 0u, 0u, 0, &plan) == 1);
    CHECK(plan.Mode == BC250_DSC_PLAN_NONE);

    // 7. PCON Decompressor: 4K@120 10 bpc (31.995 Gbps) exceeds DP HBR3 x4 (25.92 Gbps) but fits FRL 40G/48G
    //    uncompressed -> selects PCON_DECOMPRESS (DPCD 0x160 = 0x01, FRL 40G).
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t4k120, 10u, 1, 0u, 0u, 0, &plan) == 1);
    CHECK(plan.Mode == BC250_DSC_PLAN_PCON_DECOMPRESS && plan.RxMode == BC250_DP_DSC_RX_DECOMPRESS);
    CHECK(plan.PconMinFrlGbps == 40u);
    // Still unconditionally refused on DCN 2.01 (DscCount == 0)!
    CHECK(Bc250DscPlanMode(&Bc250DcnCaps201, &sink, &t4k120, 10u, 1, 0u, 0u, 0, &plan) == 0);
    CHECK(Bc250DscPlanMode(&zeroDscProven, &sink, &t4k120, 10u, 1, 0u, 0u, 0, &plan) == 0);

    // 8. PCON DSC Pass-Through: 8K@60 10 bpc (71.28 Gbps) exceeds BOTH DP HBR3 x4 AND FRL 48G uncompressed ->
    //    selects PCON_PASSTHROUGH (DPCD 0x160 = 0x02, 8 slices @ 960 px) for HDMI 2.1 DSC sink!
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t8k60, 10u, 1, 0u, 0u, 0, &plan) == 1);
    CHECK(plan.Mode == BC250_DSC_PLAN_PCON_PASSTHROUGH && plan.RxMode == BC250_DP_DSC_RX_PASSTHROUGH);
    CHECK(plan.NumSlicesH == 8u && plan.SliceWidth == 960u && plan.PconMinFrlGbps >= 24u);
    // With DSC_All_bpp == 0, target bpp snaps to an integer multiple of 16 (1.0 bpp quantum).
    sink.Info.HfDscAllBpp = 0;
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t8k60, 10u, 1, 0u, 0u, 0, &plan) == 1);
    CHECK((plan.TargetBppX16 & 0x0Fu) == 0u);
    sink.Info.HfDscAllBpp = 1;
    // Refused if HDMI sink lacks HF-SCDS DSC 1.2, lacks DSC FRL rate, lacks BT2020_RGB for HDR10, or if DscCount == 0
    sink.Info.HfDsc1p2 = 0;
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t8k60, 10u, 1, 0u, 0u, 0, &plan) == 0);
    sink.Info.HfDsc1p2 = 1;
    sink.Info.HfDscMaxFrlGbps = 0ul;
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t8k60, 10u, 1, 0u, 0u, 0, &plan) == 0);
    sink.Info.HfDscMaxFrlGbps = 48ul;
    sink.Info.ColorimetryFlags = 0u;
    CHECK(Bc250DscPlanMode(&dcn3Proven, &sink, &t8k60, 10u, 1, 0u, 0u, 0, &plan) == 0);
    sink.Info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_RGB;
    CHECK(Bc250DscPlanMode(&Bc250DcnCaps201, &sink, &t8k60, 10u, 1, 0u, 0u, 0, &plan) == 0);

    printf("dsc_policy_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
