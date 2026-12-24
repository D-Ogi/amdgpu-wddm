/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Project adapter: PolyForm Noncommercial 1.0.0, see LICENSE.md and NOTICE.
// Host unit tests for Wave D2a pure-C VRR packet builders (bc250_vrr_packet.c).
#include <stdio.h>
#include <string.h>
#include "../shim/bc250_vrr_packet.h"

static int g_checks = 0, g_failures = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failures; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static unsigned ChecksumOf(const BC250_HDR_PACKET* p, unsigned payloadLen)
{
    unsigned sum = (unsigned)p->Header[0] + (unsigned)p->Header[1] +
                   (unsigned)p->Header[2] + (unsigned)p->Header[3];
    unsigned i;
    for (i = 0u; i <= payloadLen; ++i) sum += (unsigned)p->Payload[i];
    return sum & 0xFFu;
}

static void TestFreeSyncSpdHdmi(void)
{
    BC250_HDR_PACKET pkt;

    // v1 ACTIVE_VARIABLE: 48..144 Hz
    CHECK(Bc250VrrBuildFreeSyncSpd(0, 1u, BC250_VRR_STATE_ACTIVE_VARIABLE, 48u, 144u, 0u, 0, &pkt));
    CHECK(pkt.Header[0] == 0x83u && pkt.Header[1] == 0x01u && pkt.Header[2] == 0x08u && pkt.Header[3] == 0x00u);
    CHECK(pkt.Payload[1] == 0x1Au && pkt.Payload[2] == 0x00u && pkt.Payload[3] == 0x00u);
    CHECK(pkt.Payload[6] == 0x07u); // Supported | Enabled | Active
    CHECK(pkt.Payload[7] == 48u && pkt.Payload[8] == 144u);
    CHECK(ChecksumOf(&pkt, 8u) == 0u);

    // v1 INACTIVE: PB6 = Supported|Enabled (0x03), PB7 = MaxHz (144), PB8 = MaxHz (144)
    CHECK(Bc250VrrBuildFreeSyncSpd(0, 1u, BC250_VRR_STATE_INACTIVE, 48u, 144u, 0u, 0, &pkt));
    CHECK(pkt.Payload[6] == 0x03u && pkt.Payload[7] == 144u && pkt.Payload[8] == 144u);
    CHECK(ChecksumOf(&pkt, 8u) == 0u);

    // v2 DISABLED: PB6 = Supported (0x01), length 0x09
    CHECK(Bc250VrrBuildFreeSyncSpd(0, 2u, BC250_VRR_STATE_DISABLED, 48u, 144u, 0u, 0, &pkt));
    CHECK(pkt.Header[0] == 0x83u && pkt.Header[1] == 0x02u && pkt.Header[2] == 0x09u && pkt.Header[3] == 0x00u);
    CHECK(pkt.Payload[6] == 0x01u && pkt.Payload[7] == 144u && pkt.Payload[8] == 144u);
    CHECK(ChecksumOf(&pkt, 9u) == 0u);

    // v3 ACTIVE_FIXED at 280 Hz in 48..360 Hz (>255 Hz uses PB11/PB12 MSB bits + PB16=1)
    CHECK(Bc250VrrBuildFreeSyncSpd(0, 3u, BC250_VRR_STATE_ACTIVE_FIXED, 48u, 360u, 280u, 0, &pkt));
    CHECK(pkt.Header[0] == 0x83u && pkt.Header[1] == 0x03u && pkt.Header[2] == 0x10u && pkt.Header[3] == 0x00u);
    CHECK(pkt.Payload[6] == 0x07u);
    CHECK(pkt.Payload[7] == (280u & 0xFFu) && pkt.Payload[11] == ((280u >> 8) & 0x0Fu));
    CHECK(pkt.Payload[8] == (360u & 0xFFu) && pkt.Payload[12] == ((360u >> 8) & 0x0Fu));
    CHECK(pkt.Payload[16] == 1u);
    CHECK(ChecksumOf(&pkt, 0x10u) == 0u);

    // v3 INACTIVE: PB7/PB11 carry minHz (48), PB16 = 0
    CHECK(Bc250VrrBuildFreeSyncSpd(0, 3u, BC250_VRR_STATE_INACTIVE, 48u, 360u, 0u, 0, &pkt));
    CHECK(pkt.Payload[6] == 0x03u && pkt.Payload[7] == 48u && pkt.Payload[11] == 0u && pkt.Payload[16] == 0u);
    CHECK(ChecksumOf(&pkt, 0x10u) == 0u);
}

static void TestFreeSyncSpdDp(void)
{
    BC250_HDR_PACKET pkt;

    // DP SDP v1.2 framing (version 2)
    CHECK(Bc250VrrBuildFreeSyncSpd(1, 2u, BC250_VRR_STATE_ACTIVE_VARIABLE, 48u, 144u, 0u, 0, &pkt));
    CHECK(pkt.Header[0] == 0x00u && pkt.Header[1] == 0x83u && pkt.Header[2] == 0x1Bu && pkt.Header[3] == 0x08u);
    CHECK(pkt.Payload[1] == 0x1Au && pkt.Payload[6] == 0x07u && pkt.Payload[7] == 48u && pkt.Payload[8] == 144u);
    CHECK(ChecksumOf(&pkt, 0x1Bu) == 0u);

    // DP SDP v1.3 repacking (version 2 -> HB2=0x1D, HB3=0x4C, SB0=2, SB1=0x09, SB2=0x1A, SB7=0x07, SB8=48, SB9=144)
    CHECK(Bc250VrrBuildFreeSyncSpd(1, 2u, BC250_VRR_STATE_ACTIVE_VARIABLE, 48u, 144u, 0u, 1, &pkt));
    CHECK(pkt.Header[0] == 0x00u && pkt.Header[1] == 0x83u && pkt.Header[2] == 0x1Du && pkt.Header[3] == 0x4Cu);
    CHECK(pkt.Payload[0] == 0x02u && pkt.Payload[1] == 0x09u && pkt.Payload[2] == 0x1Au);
    CHECK(pkt.Payload[7] == 0x07u && pkt.Payload[8] == 48u && pkt.Payload[9] == 144u);
}

static void TestDpAdaptiveSyncSdp(void)
{
    BC250_HDR_PACKET pkt;

    CHECK(Bc250VrrBuildDpAdaptiveSyncSdp(1u, 0u, &pkt));
    CHECK(pkt.Header[0] == 0x00u && pkt.Header[1] == 0x22u && pkt.Header[2] == 0x01u && pkt.Header[3] == 0x00u);
    CHECK(pkt.Payload[0] == 0u && pkt.Payload[1] == 0u && pkt.Payload[2] == 0u);

    CHECK(Bc250VrrBuildDpAdaptiveSyncSdp(2u, 1125u, &pkt));
    CHECK(pkt.Header[0] == 0x00u && pkt.Header[1] == 0x22u && pkt.Header[2] == 0x02u && pkt.Header[3] == 0x09u);
    CHECK(pkt.Payload[0] == 0x01u && pkt.Payload[1] == (1125u & 0xFFu) && pkt.Payload[2] == (1125u >> 8));
}

static void TestHdmiVtem(void)
{
    BC250_HDR_PACKET pkt;

    CHECK(Bc250VrrBuildHdmiVtem(1, 8u, 120u, 0, &pkt));
    CHECK(pkt.Header[0] == 0x7Fu && pkt.Header[1] == 0xC0u && pkt.Header[2] == 0x00u && pkt.Header[3] == 0x00u);
    CHECK(pkt.Payload[0] == 0x86u && pkt.Payload[1] == 0x00u && pkt.Payload[2] == 0x01u);
    CHECK(pkt.Payload[3] == 0x00u && pkt.Payload[4] == 0x01u && pkt.Payload[5] == 0x00u && pkt.Payload[6] == 0x04u);
    CHECK(pkt.Payload[7] == 0x01u && pkt.Payload[8] == 8u && pkt.Payload[9] == 0x00u && pkt.Payload[10] == 120u);

    // BaseRefreshHz > 255 + ReducedBlank + VrrEnable=0 + BaseVFront clamp (>255)
    CHECK(Bc250VrrBuildHdmiVtem(0, 300u, 360u, 1, &pkt));
    CHECK(pkt.Payload[7] == 0x00u && pkt.Payload[8] == 255u);
    CHECK(pkt.Payload[9] == (uint8_t)(((360u >> 8) & 0x03u) | 0x04u));
    CHECK(pkt.Payload[10] == (uint8_t)(360u & 0xFFu));
}

static void TestInvalidInputs(void)
{
    BC250_HDR_PACKET pkt;
    memset(&pkt, 0xAA, sizeof(pkt));

    CHECK(!Bc250VrrBuildFreeSyncSpd(0, 1u, BC250_VRR_STATE_INACTIVE, 48u, 144u, 0u, 0, 0));
    CHECK(!Bc250VrrBuildFreeSyncSpd(0, 0u, BC250_VRR_STATE_INACTIVE, 48u, 144u, 0u, 0, &pkt));
    CHECK(pkt.Header[0] == 0u && pkt.Payload[0] == 0u);
    CHECK(!Bc250VrrBuildFreeSyncSpd(0, 4u, BC250_VRR_STATE_INACTIVE, 48u, 144u, 0u, 0, &pkt));
    CHECK(!Bc250VrrBuildFreeSyncSpd(0, 1u, 99u, 48u, 144u, 0u, 0, &pkt));
    CHECK(!Bc250VrrBuildFreeSyncSpd(0, 1u, BC250_VRR_STATE_ACTIVE_VARIABLE, 48u, 300u, 0u, 0, &pkt)); // >255 in v1
    CHECK(!Bc250VrrBuildFreeSyncSpd(0, 3u, BC250_VRR_STATE_ACTIVE_FIXED, 48u, 144u, 30u, 0, &pkt)); // fixed < min
    CHECK(!Bc250VrrBuildFreeSyncSpd(0, 3u, BC250_VRR_STATE_ACTIVE_FIXED, 48u, 144u, 200u, 0, &pkt)); // fixed > max
    CHECK(!Bc250VrrBuildFreeSyncSpd(0, 1u, BC250_VRR_STATE_INACTIVE, 60u, 60u, 0u, 0, &pkt)); // max <= min

    CHECK(!Bc250VrrBuildDpAdaptiveSyncSdp(0u, 1125u, &pkt));
    CHECK(!Bc250VrrBuildDpAdaptiveSyncSdp(3u, 1125u, &pkt));
    CHECK(!Bc250VrrBuildDpAdaptiveSyncSdp(2u, 0u, &pkt));
    CHECK(!Bc250VrrBuildDpAdaptiveSyncSdp(2u, 0x10000u, &pkt));
    CHECK(!Bc250VrrBuildDpAdaptiveSyncSdp(2u, 1125u, 0));

    CHECK(!Bc250VrrBuildHdmiVtem(1, 8u, 0u, 0, &pkt));
    CHECK(!Bc250VrrBuildHdmiVtem(1, 8u, 1024u, 0, &pkt));
    CHECK(!Bc250VrrBuildHdmiVtem(1, 8u, 60u, 0, 0));
}

int main(void)
{
    TestFreeSyncSpdHdmi();
    TestFreeSyncSpdDp();
    TestDpAdaptiveSyncSdp();
    TestHdmiVtem();
    TestInvalidInputs();
    printf("vrr_packet_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
