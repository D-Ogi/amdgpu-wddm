/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host tests for pure-C DP 1.4 VSC SDP and CTA-861.3 DRM InfoFrame packet builders.
#include <stdio.h>
#include <string.h>
#include "../../shim/bc250_hdr_packet.h"

static unsigned g_checks, g_failures;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failures; printf("FAIL line %u: %s\n", (unsigned)__LINE__, #x); } } while (0)

static unsigned hdmiChecksumSum(const BC250_HDR_PACKET* p)
{
    unsigned sum = (unsigned)p->Header[0] + (unsigned)p->Header[1] + (unsigned)p->Header[2];
    unsigned i;
    for (i = 0; i <= 26u; ++i) sum += (unsigned)p->Payload[i];
    return sum & 0xFFu;
}

static uint16_t getLe16(const uint8_t* p)
{
    return (uint16_t)((unsigned)p[0] | ((unsigned)p[1] << 8));
}

int main(void)
{
    BC250_HDR_PACKET pkt;
    BC250_HDR10_METADATA meta;
    unsigned i;

    // 1. DP 1.4 VSC SDP: BT.2020 RGB 10 bpc full range (DisplayPort 1.4a Table 2-117).
    CHECK(Bc250HdrBuildDpVscSdp(10u, BC250_WIRE_COLOR_BT2020_RGB, 0, &pkt) == 1);
    CHECK(pkt.Header[0] == 0x00u && pkt.Header[1] == 0x07u && pkt.Header[2] == 0x05u && pkt.Header[3] == 0x13u);
    CHECK(pkt.Payload[16] == 0x06u && pkt.Payload[17] == 0x02u && pkt.Payload[18] == 0x00u);
    for (i = 0; i < 16u; ++i) CHECK(pkt.Payload[i] == 0u);
    for (i = 19u; i < 32u; ++i) CHECK(pkt.Payload[i] == 0u);

    // 2. DP 1.4 VSC SDP: sRGB 8 bpc limited range.
    CHECK(Bc250HdrBuildDpVscSdp(8u, BC250_WIRE_COLOR_SRGB, 1, &pkt) == 1);
    CHECK(pkt.Payload[16] == 0x00u && pkt.Payload[17] == 0x81u && pkt.Payload[18] == 0x00u);

    // 3. DP VSC SDP invalid arguments fail closed and zero Out.
    CHECK(Bc250HdrBuildDpVscSdp(12u, BC250_WIRE_COLOR_BT2020_RGB, 0, &pkt) == 0 && pkt.Header[1] == 0u);
    CHECK(Bc250HdrBuildDpVscSdp(10u, 99u, 0, &pkt) == 0 && pkt.Header[1] == 0u);
    CHECK(Bc250HdrBuildDpVscSdp(10u, BC250_WIRE_COLOR_BT2020_RGB, 0, NULL) == 0);

    // 4. Default BT.2020 / D65 HDR10 metadata values.
    Bc250Hdr10DefaultMetadata(&meta, 0u, 400u, 50u);
    CHECK(meta.RedPrimaryX == 35400u && meta.RedPrimaryY == 14600u);
    CHECK(meta.GreenPrimaryX == 8500u && meta.GreenPrimaryY == 39850u);
    CHECK(meta.BluePrimaryX == 6550u && meta.BluePrimaryY == 2300u);
    CHECK(meta.WhitePointX == 15635u && meta.WhitePointY == 16450u);
    CHECK(meta.MaxMasteringLuminance == 1000u && meta.MinMasteringLuminance == 50u);
    CHECK(meta.MaxContentLightLevel == 0u && meta.MaxFrameAverageLightLevel == 400u);

    // 5. Explicit HDR10 metadata with >65535 clamping in both DP DRM SDP and HDMI DRM InfoFrame.
    meta.RedPrimaryX = 34000u; meta.RedPrimaryY = 16000u;
    meta.GreenPrimaryX = 13250u; meta.GreenPrimaryY = 34500u;
    meta.BluePrimaryX = 7500u; meta.BluePrimaryY = 3000u;
    meta.WhitePointX = 15635u; meta.WhitePointY = 16450u;
    meta.MaxMasteringLuminance = 100000u; // clamps to 65535
    meta.MinMasteringLuminance = 99999u;  // clamps to 65535
    meta.MaxContentLightLevel = 1200u;
    meta.MaxFrameAverageLightLevel = 450u;

    CHECK(Bc250HdrBuildDpDrmSdp(BC250_HDR_EOTF_PQ, &meta, &pkt) == 1);
    CHECK(pkt.Header[0] == 0x00u && pkt.Header[1] == 0x87u && pkt.Header[2] == 0x1Du && pkt.Header[3] == 0x4Cu);
    CHECK(pkt.Payload[0] == 0x01u && pkt.Payload[1] == 0x1Au);
    CHECK(pkt.Payload[2] == 0x02u && pkt.Payload[3] == 0x00u);
    CHECK(getLe16(pkt.Payload + 4) == 34000u && getLe16(pkt.Payload + 6) == 16000u);
    CHECK(getLe16(pkt.Payload + 8) == 13250u && getLe16(pkt.Payload + 10) == 34500u);
    CHECK(getLe16(pkt.Payload + 12) == 7500u && getLe16(pkt.Payload + 14) == 3000u);
    CHECK(getLe16(pkt.Payload + 16) == 15635u && getLe16(pkt.Payload + 18) == 16450u);
    CHECK(getLe16(pkt.Payload + 20) == 65535u && getLe16(pkt.Payload + 22) == 65535u);
    CHECK(getLe16(pkt.Payload + 24) == 1200u && getLe16(pkt.Payload + 26) == 450u);
    for (i = 28u; i < 32u; ++i) CHECK(pkt.Payload[i] == 0u);

    CHECK(Bc250HdrBuildHdmiDrmInfoFrame(BC250_HDR_EOTF_PQ, &meta, &pkt) == 1);
    CHECK(pkt.Header[0] == 0x87u && pkt.Header[1] == 0x01u && pkt.Header[2] == 0x1Au && pkt.Header[3] == 0x00u);
    CHECK(hdmiChecksumSum(&pkt) == 0u);
    CHECK(pkt.Payload[1] == 0x02u && pkt.Payload[2] == 0x00u);
    CHECK(getLe16(pkt.Payload + 3) == 34000u && getLe16(pkt.Payload + 19) == 65535u);
    CHECK(getLe16(pkt.Payload + 23) == 1200u && getLe16(pkt.Payload + 25) == 450u);
    for (i = 27u; i < 32u; ++i) CHECK(pkt.Payload[i] == 0u);

    // 6. NULL Meta falls back to BT.2020/D65 1000-nit defaults with valid HDMI checksum.
    CHECK(Bc250HdrBuildHdmiDrmInfoFrame(BC250_HDR_EOTF_PQ, NULL, &pkt) == 1);
    CHECK(hdmiChecksumSum(&pkt) == 0u && getLe16(pkt.Payload + 3) == 35400u && getLe16(pkt.Payload + 19) == 1000u);
    CHECK(Bc250HdrBuildDpDrmSdp(BC250_HDR_EOTF_SDR, NULL, &pkt) == 1 && pkt.Payload[2] == 0x00u);
    CHECK(Bc250HdrBuildDpDrmSdp(BC250_HDR_EOTF_HLG, NULL, &pkt) == 1 && pkt.Payload[2] == 0x03u);

    // 7. Invalid EOTF / NULL Out fail closed.
    CHECK(Bc250HdrBuildDpDrmSdp(1u, NULL, &pkt) == 0 && pkt.Header[1] == 0u);
    CHECK(Bc250HdrBuildHdmiDrmInfoFrame(4u, NULL, &pkt) == 0 && pkt.Header[0] == 0u);
    CHECK(Bc250HdrBuildDpDrmSdp(BC250_HDR_EOTF_PQ, NULL, NULL) == 0);
    CHECK(Bc250HdrBuildHdmiDrmInfoFrame(BC250_HDR_EOTF_PQ, NULL, NULL) == 0);

    printf("hdr_packet_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
