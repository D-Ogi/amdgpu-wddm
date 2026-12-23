/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host unit tests for pure-integer VESA DSC 1.2a RC parameter solver, 128-byte PPS packer,
// and DP 1.4 PPS SDP builder (driver/shim/bc250_dsc_pps.c).
// Golden expectations match Linux v7.3 drm_dsc_compute_rc_parameters + drm_dsc_pps_payload_pack + rc_calc_fpu.c.
#include <stdio.h>
#include <string.h>
#include "../../shim/bc250_dsc_pps.h"

static unsigned g_checks, g_failures;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failures; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static uint16_t GetBe16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void TestGolden4kRgb8Bpc8Bpp(void)
{
    BC250_DSC_PPS_INPUT in;
    BC250_DSC_PPS_CONFIG cfg;
    BC250_DSC_PPS_SDP sdp;
    unsigned i;

    memset(&in, 0, sizeof(in));
    in.PicWidth = 3840u;
    in.PicHeight = 2160u;
    in.SliceWidth = 960u;
    in.SliceHeight = 108u;
    in.TargetBppX16 = 8u * 16u; // 8.0 bpp
    in.BitsPerComponent = 8u;
    in.LineBufDepth = 9u;
    in.VersionMinor = 2u;
    in.PixelFormat = BC250_DSC_PIXFMT_RGB;
    in.BlockPredEnable = 1u;

    CHECK(Bc250DscComputeConfig(&in, &cfg) == 1);
    CHECK(cfg.DscVersionMajor == 1u && cfg.DscVersionMinor == 2u);
    CHECK(cfg.BitsPerPixelX16 == 128u);
    CHECK(cfg.SliceChunkSize == 960u);
    CHECK(cfg.InitialXmitDelay == 512u);
    CHECK(cfg.InitialOffset == 6144u);
    CHECK(cfg.FirstLineBpgOffset == 15u); // 12 + floor(0.09 * 34) = 15
    CHECK(cfg.InitialScaleValue == 32u);  // 8 * 8192 / 2048 = 32
    CHECK(cfg.ScaleDecrementInterval == 13u); // 320 / 24 = 13
    CHECK(cfg.FinalOffset == 4336u);      // 8192 - 4096 + 240 = 4336 (num_extra_mux_bits=246 -> 240)
    CHECK(cfg.NflBpgOffset == 288u);      // ceil(15*2048/107) = 288
    CHECK(cfg.SliceBpgOffset == 136u);    // ceil((2048+240)*2048 / 34560) = 136
    CHECK(cfg.ScaleIncrementInterval == 2991u); // final_scale=16 -> (4336<<11) / (424 * 7) = 2991
    CHECK(cfg.InitialDecDelay == 856u);   // rbs_min = 2048+4096+320*15=10944 -> hrd=1368 -> dec=856
    CHECK(cfg.RcModelSize == 8192u && cfg.RcEdgeFactor == 6u);
    CHECK(cfg.RcQuantIncrLimit0 == 11u && cfg.RcQuantIncrLimit1 == 11u);
    CHECK(cfg.FlatnessMinQp == 3u && cfg.FlatnessMaxQp == 12u);
    CHECK(cfg.RcBufThresh[0] == 14u && cfg.RcBufThresh[13] == 126u);
    CHECK(cfg.RangeMinQp[0] == 0u && cfg.RangeMaxQp[0] == 4u && cfg.RangeBpgOffset[0] == 2u);
    CHECK(cfg.RangeMinQp[14] == 12u && cfg.RangeMaxQp[14] == 13u && cfg.RangeBpgOffset[14] == (uint8_t)(-12 & 0x3F));
    CHECK(cfg.OptcBytesPerPixelU3_28 == 0x10000000u); // 960/960 = 1.0 B/px

    // Pack into DP 1.4 PPS SDP and check header + big-endian wire fields
    CHECK(Bc250DscBuildDpPpsSdp(&cfg, &sdp) == 1);
    CHECK(sdp.Header[0] == 0x00u && sdp.Header[1] == 0x10u && sdp.Header[2] == 0x7Fu && sdp.Header[3] == 0x00u);
    CHECK(sdp.Payload[0] == 0x12u);
    CHECK(sdp.Payload[1] == 0x00u && sdp.Payload[2] == 0x00u);
    CHECK(sdp.Payload[3] == 0x89u); // 8 bpc | 9 linebuf
    CHECK(sdp.Payload[4] == 0x30u); // block_pred(1)<<5 | convert_rgb(1)<<4
    CHECK(sdp.Payload[5] == 0x80u); // 128 low byte
    CHECK(GetBe16(&sdp.Payload[6])  == 2160u);
    CHECK(GetBe16(&sdp.Payload[8])  == 3840u);
    CHECK(GetBe16(&sdp.Payload[10]) == 108u);
    CHECK(GetBe16(&sdp.Payload[12]) == 960u);
    CHECK(GetBe16(&sdp.Payload[14]) == 960u);
    CHECK(GetBe16(&sdp.Payload[16]) == 512u);
    CHECK(GetBe16(&sdp.Payload[32]) == 6144u);
    CHECK(GetBe16(&sdp.Payload[34]) == 4336u);
    CHECK(GetBe16(&sdp.Payload[38]) == 8192u);
    CHECK(sdp.Payload[43] == 0x33u);
    CHECK(sdp.Payload[88] == 0x00u);
    for (i = 94u; i < 128u; ++i) CHECK(sdp.Payload[i] == 0x00u);
}

static void TestGolden4kRgb10BpcAndFractionalBpp(void)
{
    BC250_DSC_PPS_INPUT in;
    BC250_DSC_PPS_CONFIG cfg;
    uint8_t pps[128];

    // 3840x2160 RGB 10 bpc @ 12.0 bpp, 4 slices (960x108), 16-bit linebuf encoded as 0 in DSC 1.2
    memset(&in, 0, sizeof(in));
    in.PicWidth = 3840u; in.PicHeight = 2160u;
    in.SliceWidth = 960u; in.SliceHeight = 108u;
    in.TargetBppX16 = 12u * 16u;
    in.BitsPerComponent = 10u;
    in.LineBufDepth = 0u; // 16-bit linebuf in DSC 1.2
    in.VersionMinor = 2u;
    in.PixelFormat = BC250_DSC_PIXFMT_RGB;
    in.BlockPredEnable = 1u;

    CHECK(Bc250DscComputeConfig(&in, &cfg) == 1);
    CHECK(cfg.InitialOffset == 2048u);
    CHECK(cfg.InitialXmitDelay == 341u);
    CHECK(cfg.SliceChunkSize == 1440u);
    CHECK(cfg.RcQuantIncrLimit0 == 15u && cfg.FlatnessMinQp == 7u && cfg.FlatnessMaxQp == 16u);
    CHECK(Bc250DscPackPps(&cfg, pps) == 1);
    CHECK(pps[3] == 0xA0u); // 10 bpc | linebuf 0 (16-bit)

    // 5120x2880 RGB 10 bpc @ 10.5 bpp (fractional bpp_x16 = 168), 4 slices (1280x120)
    in.PicWidth = 5120u; in.PicHeight = 2880u;
    in.SliceWidth = 1280u; in.SliceHeight = 120u;
    in.TargetBppX16 = 168u; // 10.5 bpp
    in.LineBufDepth = 13u;
    CHECK(Bc250DscComputeConfig(&in, &cfg) == 1);
    // initial_offset = 5632 - round((10.5 - 10) * 1792) = 5632 - 896 = 4736
    CHECK(cfg.InitialOffset == 4736u);
    // initial_xmit_delay = round(4096 / 10.5) = 390
    CHECK(cfg.InitialXmitDelay == 390u);
    CHECK(cfg.SliceChunkSize == 1680u);
    CHECK(cfg.FinalOffset < cfg.RcModelSize);
    CHECK(Bc250DscPackPps(&cfg, pps) == 1);
    CHECK(pps[3] == 0xADu);
}

static void TestGoldenNative420And6BppThresh(void)
{
    BC250_DSC_PPS_INPUT in;
    BC250_DSC_PPS_CONFIG cfg;
    uint8_t pps[128];

    // Native 4:2:0 8 bpc @ 6.0 logical bpp -> wire PPS bpp = 12.0 (192)
    memset(&in, 0, sizeof(in));
    in.PicWidth = 3840u; in.PicHeight = 2160u;
    in.SliceWidth = 960u; in.SliceHeight = 108u;
    in.TargetBppX16 = 6u * 16u;
    in.BitsPerComponent = 8u;
    in.LineBufDepth = 13u;
    in.VersionMinor = 2u;
    in.PixelFormat = BC250_DSC_PIXFMT_NATIVE_420;
    in.BlockPredEnable = 1u;

    CHECK(Bc250DscComputeConfig(&in, &cfg) == 1);
    CHECK(cfg.Native420 == 1u && cfg.ConvertRgb == 0u);
    CHECK(cfg.BitsPerPixelX16 == 12u * 16u); // doubled wire bpp for Native 4:2:0
    CHECK(cfg.SecondLineOffsetAdj == 512u);
    CHECK(cfg.SecondLineBpgOffset == 12u);
    CHECK(cfg.NslBpgOffset > 0u);
    CHECK(Bc250DscPackPps(&cfg, pps) == 1);
    CHECK(pps[88] == 0x02u);
    CHECK(pps[89] == 12u);
    CHECK(GetBe16(&pps[92]) == 512u);

    // RGB 8 bpc @ 6.0 bpp -> verifies 6 bpp RC buffer threshold 12/13 rule (7936>>6=124, 8000>>6=125)
    in.PixelFormat = BC250_DSC_PIXFMT_RGB;
    CHECK(Bc250DscComputeConfig(&in, &cfg) == 1);
    CHECK(cfg.RcBufThresh[12] == 124u && cfg.RcBufThresh[13] == 125u);
}

static void TestNegativeControls(void)
{
    BC250_DSC_PPS_INPUT in;
    BC250_DSC_PPS_CONFIG cfg;
    uint8_t pps[128];

    CHECK(Bc250DscComputeConfig(NULL, &cfg) == 0);
    CHECK(Bc250DscComputeConfig(&in, NULL) == 0);
    CHECK(Bc250DscPackPps(NULL, pps) == 0);

    memset(&in, 0, sizeof(in));
    in.PicWidth = 3840u; in.PicHeight = 2160u;
    in.SliceWidth = 960u; in.SliceHeight = 108u;
    in.TargetBppX16 = 128u; in.BitsPerComponent = 8u;
    in.LineBufDepth = 13u; in.VersionMinor = 2u;
    in.PixelFormat = BC250_DSC_PIXFMT_RGB; in.BlockPredEnable = 1u;

    // Zero dimensions / non-divisible height / slice_height < 8
    in.PicWidth = 0u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0); in.PicWidth = 3840u;
    in.SliceHeight = 7u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0);
    in.SliceHeight = 100u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0); // 2160 % 100 != 0
    in.SliceHeight = 108u;

    // Invalid BPC, version, linebuf depth, BPP bounds
    in.BitsPerComponent = 6u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0); in.BitsPerComponent = 8u;
    in.VersionMinor = 3u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0); in.VersionMinor = 2u;
    in.LineBufDepth = 7u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0);
    in.VersionMinor = 1u; in.LineBufDepth = 14u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0);
    in.VersionMinor = 2u; in.LineBufDepth = 13u;
    in.TargetBppX16 = 95u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0);
    in.TargetBppX16 = 1024u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0);
    in.TargetBppX16 = 128u;

    // Odd pic/slice width or odd slice height on Native 4:2:0/4:2:2, or Native subsampling on DSC 1.1 rejected
    in.PixelFormat = BC250_DSC_PIXFMT_NATIVE_420;
    in.VersionMinor = 1u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0); in.VersionMinor = 2u;
    in.PicWidth = 1921u; in.SliceWidth = 962u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0);
    in.PixelFormat = BC250_DSC_PIXFMT_NATIVE_422;
    CHECK(Bc250DscComputeConfig(&in, &cfg) == 0);
    in.PixelFormat = BC250_DSC_PIXFMT_NATIVE_420;
    in.PicWidth = 3840u; in.SliceWidth = 961u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0); in.SliceWidth = 960u;
    in.PicHeight = 2163u; in.SliceHeight = 103u; CHECK(Bc250DscComputeConfig(&in, &cfg) == 0);
}

int main(void)
{
    TestGolden4kRgb8Bpc8Bpp();
    TestGolden4kRgb10BpcAndFractionalBpp();
    TestGoldenNative420And6BppThresh();
    TestNegativeControls();
    printf("dsc_pps_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
