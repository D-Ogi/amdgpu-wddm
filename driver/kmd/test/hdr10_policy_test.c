/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host unit tests for Wave D1c pure-C HDR10 / 10-bit wire admission policy (hdr10_policy.h, wire_format.h,
// dcn_caps.h Hdr10 tri-state gate, and mpo3_track.h AllowHdr10).
#include <stdio.h>
#include <string.h>
#include "../dcn_caps.h"
#include "../hdr10_policy.h"
#include "../mpo3_track.h"
#include "../../shim/dpcd_constants.inc"
#include "edid_lab_redacted.h"

static unsigned g_checks = 0, g_failures = 0;
#define CHECK(expr) do { \
    ++g_checks; \
    if (!(expr)) { ++g_failures; printf("FAIL line %d: %s\n", __LINE__, #expr); } \
} while (0)

static BC250_TARGET_TIMING make_timing(unsigned long khz, unsigned long w, unsigned long h)
{
    BC250_TARGET_TIMING t;
    memset(&t, 0, sizeof(t));
    t.PixelClockKhz = khz;
    t.HActive = w; t.HBlank = 280; t.HSyncOffset = 88; t.HSyncWidth = 44;
    t.VActive = h; t.VBlank = 45;  t.VSyncOffset = 4;  t.VSyncWidth = 5;
    t.Flags = 0x1Eu; // progressive digital separate sync (EDID DTD byte 17)
    return t;
}

// Pair the redacted base with synthetic color data. DP carries it in DisplayID,
// HDMI in ordinary CTA with an HDMI VSDB and no deep color bit.
static void init_hdr10_edid(BC250_SINK* sink, unsigned char color)
{
    static const unsigned char dp[] = { 0x70, 0x20, 11, 0, 0, 0x81, 0, 8 };
    static const unsigned char hdmi[] = { 2, 3, 18, 0, 0x65, 3, 12, 0, 16, 0 };
    unsigned char blocks[8] = { 0xE3, 5, 0, 0, 0xE3, 6, 5, 1 };
    unsigned char* ext = sink->Edid + 128;
    unsigned long i;

    blocks[2] = color;
    memcpy(sink->Edid, g_LabEdid, 128);
    memset(ext, 0, 128);
    if (sink->Kind == BC250_SINK_DP) {
        const unsigned long end = (unsigned long)(sizeof(dp) + sizeof(blocks));
        memcpy(ext, dp, sizeof(dp));
        memcpy(ext + sizeof(dp), blocks, sizeof(blocks));
        for (i = 1; i < end; i++) ext[end] = (unsigned char)(ext[end] - ext[i]);
    } else {
        memcpy(ext, hdmi, sizeof(hdmi));
        memcpy(ext + sizeof(hdmi), blocks, sizeof(blocks));
    }
    for (i = 0; i < 127; i++) ext[127] = (unsigned char)(ext[127] - ext[i]);
    sink->EdidLength = 256;
    CHECK(Bc250EdidParse(sink->Edid, sink->EdidLength, &sink->Info) == BC250_EDID_OK);
    CHECK(Bc250EdidSupportsHdr10(&sink->Info));
}

static void test_dcn_caps_flavour_gate(void)
{
    const BC250_DCN_CAPS* c = Bc250DcnCapsForPci(0x1002u, 0x13FEu);
    volatile int anyProven = BC250_DCN_HDR10_ANY_PROVEN;
    volatile int anyWitness = BC250_DCN_HDR10_ANY_WITNESS;
    CHECK(c != NULL);
    CHECK(c->Hdr10 == BC250_DCN_FEAT_WITNESS);
    CHECK(anyProven == 0);
    CHECK(anyWitness == 1);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    CHECK(Bc250DcnCapsHdr10(c) == 1);
#else
    CHECK(Bc250DcnCapsHdr10(c) == 0);
#endif
    CHECK(Bc250DcnCapsHdr10(NULL) == 0);
}

static void test_wire_format_and_decode(void)
{
    unsigned bpc = 0;
    int hdr = 0;
    // Normalization of WDDM wire format fields.
    CHECK(Bc250WireFormatNormalize(0u, 0u, 0u, 0u, 0u) == BC250_WIRE_FMT_DEFAULT);
    CHECK(Bc250WireFormatNormalize(BC250_WDDM_BPC_08, 0u, 0u, 0u, 0u) == BC250_WIRE_FMT_DEFAULT);
    CHECK(Bc250WireFormatNormalize(BC250_WDDM_BPC_10, 0u, 0u, 0u, 0u) == BC250_WIRE_FMT_RGB10);
    CHECK(Bc250WireFormatNormalize(0x8u, 0u, 0u, 0u, 0u) == BC250_WIRE_FMT_UNSUPPORTED); // 12 bpc refused
    CHECK(Bc250WireFormatNormalize(BC250_WDDM_BPC_08 | BC250_WDDM_BPC_10, 0u, 0u, 0u, 0u) == BC250_WIRE_FMT_UNSUPPORTED);
    CHECK(Bc250WireFormatNormalize(BC250_WDDM_BPC_08, 0x2u, 0u, 0u, 0u) == BC250_WIRE_FMT_UNSUPPORTED);
    CHECK(Bc250WireFormatNormalize(0u, 0u, 0u, 0x2u, 0u) == BC250_WIRE_FMT_UNSUPPORTED);

    // Gate closed (release flavour): only 8-bit SDR passes.
    CHECK(Bc250PathWireDecode(0, BC250_WIRE_FMT_DEFAULT, BC250_WIRE_CS_SDR, &bpc, &hdr) == 1 && bpc == 8u && hdr == 0);
    CHECK(Bc250PathWireDecode(0, BC250_WIRE_FMT_RGB10, BC250_WIRE_CS_SDR, &bpc, &hdr) == 0);
    CHECK(Bc250PathWireDecode(0, BC250_WIRE_FMT_RGB10, BC250_WIRE_CS_HDR10, &bpc, &hdr) == 0);
    CHECK(Bc250PathWireDecode(0, BC250_WIRE_FMT_DEFAULT, BC250_WIRE_CS_HDR10, &bpc, &hdr) == 0);

    // Gate open (lab flavour / PROVEN): 8-bit SDR, 10-bit SDR, 10-bit HDR10 pass; 8-bit HDR10 & invalid refused.
    CHECK(Bc250PathWireDecode(1, BC250_WIRE_FMT_DEFAULT, BC250_WIRE_CS_SDR, &bpc, &hdr) == 1 && bpc == 8u && hdr == 0);
    CHECK(Bc250PathWireDecode(1, BC250_WIRE_FMT_RGB10, BC250_WIRE_CS_SDR, &bpc, &hdr) == 1 && bpc == 10u && hdr == 0);
    CHECK(Bc250PathWireDecode(1, BC250_WIRE_FMT_RGB10, BC250_WIRE_CS_HDR10, &bpc, &hdr) == 1 && bpc == 10u && hdr == 1);
    CHECK(Bc250PathWireDecode(1, BC250_WIRE_FMT_DEFAULT, BC250_WIRE_CS_HDR10, &bpc, &hdr) == 0);
    CHECK(Bc250PathWireDecode(1, BC250_WIRE_FMT_RGB10, 30u, &bpc, &hdr) == 0);
    CHECK(Bc250PathWireDecode(1, BC250_WIRE_FMT_UNSUPPORTED, BC250_WIRE_CS_SDR, &bpc, &hdr) == 0);
    CHECK(Bc250PathWireDecode(1, BC250_WIRE_FMT_DEFAULT, BC250_WIRE_CS_SDR, NULL, &hdr) == 0);
}

static void test_dp_sink_admission(void)
{
    BC250_SINK sink;
    BC250_TARGET_TIMING m1080 = make_timing(148500ul, 1920, 1080);
    BC250_TARGET_TIMING m4k60 = make_timing(594000ul, 3840, 2160);
    BC250_TARGET_TIMING m4k90 = make_timing(880000ul, 3840, 2160); // > 864 MHz 10-bit HBR3 x4 cap

    memset(&sink, 0, sizeof(sink));
    sink.Kind = BC250_SINK_DP;
    sink.Dpcd[0] = 0x14u;
    sink.Dpcd[1] = DP_LINK_BW_8_1;
    sink.Dpcd[2] = 4u;
    sink.MaxPixelClockKhz = BC250_DP_MAX_PIXEL_KHZ;
    init_hdr10_edid(&sink, BC250_EDID_COLOR_BT2020_RGB);

    // Without DPCD 0x2210 VSC SDP colorimetry, 10-bit SDR is OK but DP HDR10 is refused.
    CHECK(Bc250SinkSupports10BitEx(&sink,0) == 1);
    CHECK(Bc250SinkSupportsHdr10Ex(&sink,0) == 0);

    // With VSC SDP colorimetry enabled, DP HDR10 is admitted.
    sink.ExtCaps.VscSdpColorimetry = 1u;
    CHECK(Bc250SinkSupportsHdr10Ex(&sink,0) == 1);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m1080, 0u, 0u, 0, 0, 0u, 0) == 1);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m4k60, 0u, 0u, 0, 0, 0u, 0) == 1);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m4k90, 0u, 0u, 0, 0, 0u, 0) == 0); // exceeds HBR3 x4 10-bit (864 MHz)

    // RateLimit = HBR (270 MHz/lane -> 4*270*8/30 = 288 MHz max at 10 bpc) refuses 4K60, admits 1080p60.
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m1080, 0u, DP_LINK_BW_2_7, 0, 0, 0u, 0) == 1);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m4k60, 0u, DP_LINK_BW_2_7, 0, 0, 0u, 0) == 0);

    // PixelLimitKhz respected.
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m4k60, 500000u, 0u, 0, 0, 0u, 0) == 0);

    // Active DP->DVI downstream converter refuses 10 bpc & HDR10.
    sink.Dpcd[DP_DOWNSTREAMPORT_PRESENT] = DP_DWN_STRM_PORT_PRESENT | (2u << 1); // DVI
    CHECK(Bc250SinkSupports10BitEx(&sink,0) == 0);
    CHECK(Bc250SinkSupportsHdr10Ex(&sink,0) == 0);

    // Active DP->VGA downstream converter refuses 10 bpc & HDR10.
    sink.Dpcd[DP_DOWNSTREAMPORT_PRESENT] = DP_DWN_STRM_PORT_PRESENT | (1u << 1); // VGA
    CHECK(Bc250SinkSupports10BitEx(&sink,0) == 0);
    CHECK(Bc250SinkSupportsHdr10Ex(&sink,0) == 0);

    // Active DP->HDMI converter: detailed caps DP_DS_MAX_BPC=0 (8 bpc only) refuses 10 bpc;
    // DP_DS_MAX_BPC=1 (10 bpc) admits 10 bpc with 4/5 TMDS scaling (300 MHz TMDS -> 240 MHz @ 10 bpc).
    sink.Dpcd[DP_DOWNSTREAMPORT_PRESENT] = DP_DWN_STRM_PORT_PRESENT | (2u << 1) | DP_DETAILED_CAP_INFO_AVAILABLE;
    sink.DownstreamRead = 1;
    memset(sink.DownstreamPort, 0, sizeof(sink.DownstreamPort));
    sink.DownstreamPort[0] = DP_DS_PORT_TYPE_HDMI; // HDMI
    sink.DownstreamPort[1] = 120u; // 120 * 2.5 MHz = 300 MHz TMDS -> 240 MHz @ 10 bpc (4/5 scaling)
    sink.DownstreamPort[2] = 0u; // DP_DS_MAX_BPC = 0 (8 bpc only)
    CHECK(Bc250SinkSupports10BitEx(&sink,0) == 0);
    sink.DownstreamPort[2] = 1u; // DP_DS_MAX_BPC = 1 (10 bpc)
    CHECK(Bc250SinkSupports10BitEx(&sink,0) == 1);
    CHECK(Bc250SinkSupportsHdr10Ex(&sink,0) == 1);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m1080, 0u, 0u, 0, 0, 0u, 0) == 1);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m4k60, 0u, 0u, 0, 0, 0u, 0) == 0); // 594 MHz > 240 MHz (4/5 * 300 MHz)

    // BT2020_YCC-only EDID must be refused for Wave D1c RGB HDR10 (M6).
    init_hdr10_edid(&sink, BC250_EDID_COLOR_BT2020_YCC);
    CHECK(Bc250SinkSupports10BitEx(&sink,0) == 1);
    CHECK(Bc250SinkSupportsHdr10Ex(&sink,0) == 0);
    init_hdr10_edid(&sink, BC250_EDID_COLOR_BT2020_RGB);
    CHECK(Bc250SinkSupportsHdr10Ex(&sink,0) == 1);

    // NULL / invalid timing safety checks.
    CHECK(Bc250SinkSupports10BitEx(NULL,0) == 0);
    CHECK(Bc250SinkSupportsHdr10Ex(NULL,0) == 0);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, NULL, 0u, 0u, 0, 0, 0u, 0) == 0);
    {
        BC250_TARGET_TIMING bad = m1080;
        bad.Flags = 0u; // invalid sync flags
        CHECK(Bc250SinkTargetSupports10BitEx(&sink, &bad, 0u, 0u, 0, 0, 0u, 0) == 0);
    }
}

static void test_hdmi_and_dvi_admission(void)
{
    BC250_SINK sink;
    BC250_TARGET_TIMING m1080 = make_timing(148500ul, 1920, 1080); // 10-bit sym = 185.625 MHz
    BC250_TARGET_TIMING m240  = make_timing(240000ul, 2560, 1440); // 10-bit sym = 300.000 MHz
    BC250_TARGET_TIMING m250  = make_timing(250000ul, 2560, 1440); // 10-bit sym = 312.5 MHz (> 300 MHz)

    memset(&sink, 0, sizeof(sink));
    sink.Kind = BC250_SINK_HDMI;
    sink.MaxPixelClockKhz = 300000ul;
    init_hdr10_edid(&sink, BC250_EDID_COLOR_BT2020_RGB);
    CHECK(sink.Info.Hdmi && !sink.Info.HdmiDc30bit);

    // Without DC_30bit in HDMI VSDB, refuse 10-bit & HDR10.
    CHECK(Bc250SinkSupports10BitEx(&sink,0) == 0);
    CHECK(Bc250SinkSupportsHdr10Ex(&sink,0) == 0);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m1080, 0u, 0u, 0, 0, 0u, 0) == 0);

    // With DC_30bit enabled: 148.5 MHz and 240 MHz fit 300 MHz TMDS; 250 MHz refused.
    sink.Info.HdmiDc30bit = 1;
    CHECK(Bc250SinkSupports10BitEx(&sink,0) == 1);
    CHECK(Bc250SinkSupportsHdr10Ex(&sink,0) == 1);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m1080, 0u, 0u, 0, 0, 0u, 0) == 1);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m240, 0u, 0u, 0, 0, 0u, 0) == 1);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m250, 0u, 0u, 0, 0, 0u, 0) == 0);

    // HDMI sink capped at 225 MHz TMDS: 148.5 MHz (sym 185.625 MHz) fits, 240 MHz (sym 300 MHz) refused.
    sink.MaxPixelClockKhz = 225000ul;
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m1080, 0u, 0u, 0, 0, 0u, 0) == 1);
    CHECK(Bc250SinkTargetSupports10BitEx(&sink, &m240, 0u, 0u, 0, 0, 0u, 0) == 0);

    // DVI never admits 10-bit or HDR10.
    sink.Kind = BC250_SINK_DVI;
    CHECK(Bc250SinkSupports10BitEx(&sink,0) == 0);
    CHECK(Bc250SinkSupportsHdr10Ex(&sink,0) == 0);
}

static void test_mpo3_hdr10_rule_and_meta(void)
{
    BC250_MPO3_PLANE p;
    BC250_HDR10_METADATA meta;
    memset(&p, 0, sizeof(p));
    p.PlaneCount = 1u; p.SourceId = 0u; p.LayerIndex = 0u;
    p.ModeWidth = 1920; p.ModeHeight = 1080;
    p.Src.Right = p.Dst.Right = p.Clip.Right = 1920;
    p.Src.Bottom = p.Dst.Bottom = p.Clip.Bottom = 1080;
    p.Rotation = BC250_MPO3_ROTATION_IDENTITY;
    p.ColorSpace = BC250_MPO3_COLOR_HDR10;

    // AllowHdr10 == 0 refuses HDR10 plane.
    CHECK(Bc250Mpo3PlaneVerdict(&p) == BC250_MPO3_COLOR);
    // AllowHdr10 == 1 admits HDR10 plane, still refuses arbitrary color spaces.
    p.AllowHdr10 = 1u;
    CHECK(Bc250Mpo3PlaneVerdict(&p) == BC250_MPO3_OK);
    p.ColorSpace = 17u; // G22_P2020 not admitted
    CHECK(Bc250Mpo3PlaneVerdict(&p) == BC250_MPO3_COLOR);

    Bc250Hdr10MetaFromFields(35400, 14600, 8500, 39850, 6550, 2300, 15635, 16450, 1000, 50, 400, 200, &meta);
    CHECK(meta.RedPrimaryX == 35400 && meta.RedPrimaryY == 14600);
    CHECK(meta.MaxMasteringLuminance == 1000u && meta.MinMasteringLuminance == 50u);
    CHECK(meta.MaxContentLightLevel == 400u && meta.MaxFrameAverageLightLevel == 200u);
    Bc250Hdr10MetaFromFields(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, NULL); // NULL Out safe no-op
}

int main(void)
{
    test_dcn_caps_flavour_gate();
    test_wire_format_and_decode();
    test_dp_sink_admission();
    test_hdmi_and_dvi_admission();
    test_mpo3_hdr10_rule_and_meta();
    printf("hdr10_policy_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
