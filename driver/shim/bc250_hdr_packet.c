/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Project adapter: PolyForm Noncommercial 1.0.0, see LICENSE.md and NOTICE.
// Pure-C builders for DP 1.4 VSC SDP and CTA-861.3 DRM InfoFrame packets.
// Byte layouts verified against DisplayPort 1.4a Table 2-117, CTA-861.3 Table 42,
// and Linux AMD DC (modules/info_packet/info_packet.c and amdgpu_dm_connector.c).
#include "bc250_hdr_packet.h"
#include <string.h>

static uint16_t clampU16(uint32_t v)
{
    return v > 65535u ? 65535u : (uint16_t)v;
}

static void putLe16(uint8_t* dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static int validEotf(unsigned eotf)
{
    return eotf == BC250_HDR_EOTF_SDR ||
           eotf == BC250_HDR_EOTF_PQ ||
           eotf == BC250_HDR_EOTF_HLG;
}

void Bc250Hdr10DefaultMetadata(BC250_HDR10_METADATA* out, uint32_t maxLumNits,
    uint32_t maxFallNits, uint32_t minLumTenthMilliNits)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    // ITU-R BT.2020 primaries & D65 white point in 0.00002 units:
    // R=(0.708,0.292), G=(0.170,0.797), B=(0.131,0.046), W=(0.3127,0.3290).
    out->RedPrimaryX = 35400u;
    out->RedPrimaryY = 14600u;
    out->GreenPrimaryX = 8500u;
    out->GreenPrimaryY = 39850u;
    out->BluePrimaryX = 6550u;
    out->BluePrimaryY = 2300u;
    out->WhitePointX = 15635u;
    out->WhitePointY = 16450u;
    out->MaxMasteringLuminance = maxLumNits ? clampU16(maxLumNits) : 1000u;
    out->MinMasteringLuminance = clampU16(minLumTenthMilliNits);
    out->MaxContentLightLevel = clampU16(maxLumNits);
    out->MaxFrameAverageLightLevel = clampU16(maxFallNits);
}

static void encodeDrmBody(unsigned eotf, const BC250_HDR10_METADATA* meta, uint8_t body[26])
{
    BC250_HDR10_METADATA fallback;
    const BC250_HDR10_METADATA* m = meta;
    if (!m) {
        Bc250Hdr10DefaultMetadata(&fallback, 1000u, 500u, 0u);
        m = &fallback;
    }
    body[0] = (uint8_t)eotf;
    body[1] = 0x00u; // CTA-861.3 Static Metadata Descriptor ID: Type 1
    putLe16(body + 2, m->RedPrimaryX);
    putLe16(body + 4, m->RedPrimaryY);
    putLe16(body + 6, m->GreenPrimaryX);
    putLe16(body + 8, m->GreenPrimaryY);
    putLe16(body + 10, m->BluePrimaryX);
    putLe16(body + 12, m->BluePrimaryY);
    putLe16(body + 14, m->WhitePointX);
    putLe16(body + 16, m->WhitePointY);
    putLe16(body + 18, clampU16(m->MaxMasteringLuminance));
    putLe16(body + 20, clampU16(m->MinMasteringLuminance));
    putLe16(body + 22, m->MaxContentLightLevel);
    putLe16(body + 24, m->MaxFrameAverageLightLevel);
}

int Bc250HdrBuildDpVscSdp(unsigned bpc, unsigned colorimetry, int limitedRange,
    BC250_HDR_PACKET* out)
{
    uint8_t db16, db17;
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (bpc != 8u && bpc != 10u) return 0;
    if (colorimetry == BC250_WIRE_COLOR_SRGB) db16 = 0x00u;
    else if (colorimetry == BC250_WIRE_COLOR_BT2020_RGB) db16 = 0x06u;
    else return 0;

    // DP 1.4a Table 2-117: VSC SDP rev 5 with pixel encoding/colorimetry format.
    out->Header[0] = 0x00u;
    out->Header[1] = 0x07u; // Packet Type = VSC SDP
    out->Header[2] = 0x05u; // Revision 5 (pixel encoding/colorimetry in DB16..18)
    out->Header[3] = 0x13u; // Valid data bytes = 0x13 (DB0..DB18)
    db17 = (uint8_t)((bpc == 10u ? 0x02u : 0x01u) | (limitedRange ? 0x80u : 0x00u));
    out->Payload[16] = db16;
    out->Payload[17] = db17;
    out->Payload[18] = 0x00u; // Content Type = Not defined
    return 1;
}

int Bc250HdrBuildDpDrmSdp(unsigned eotf, const BC250_HDR10_METADATA* meta,
    BC250_HDR_PACKET* out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (!validEotf(eotf)) return 0;

    // DP 1.4a / CTA-861.3 InfoFrame SDP framing (Linux amdgpu_dm_connector.c):
    // HB0=0x00, HB1=0x87 (DRM InfoFrame), HB2=0x1D (26+4-1), HB3=0x4C (version 1.3 << 2).
    out->Header[0] = 0x00u;
    out->Header[1] = 0x87u;
    out->Header[2] = 0x1Du;
    out->Header[3] = 0x4Cu;
    out->Payload[0] = 0x01u; // InfoFrame Version 1
    out->Payload[1] = 0x1Au; // Payload Length = 26 bytes
    encodeDrmBody(eotf, meta, out->Payload + 2);
    return 1;
}

int Bc250HdrBuildHdmiDrmInfoFrame(unsigned eotf, const BC250_HDR10_METADATA* meta,
    BC250_HDR_PACKET* out)
{
    unsigned sum, i;
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (!validEotf(eotf)) return 0;

    out->Header[0] = 0x87u; // CTA-861.3 DRM InfoFrame Type
    out->Header[1] = 0x01u; // Version 1
    out->Header[2] = 0x1Au; // Length 26
    out->Header[3] = 0x00u;
    encodeDrmBody(eotf, meta, out->Payload + 1);
    sum = (unsigned)out->Header[0] + (unsigned)out->Header[1] + (unsigned)out->Header[2];
    for (i = 1u; i <= 26u; ++i) sum += (unsigned)out->Payload[i];
    out->Payload[0] = (uint8_t)((0x100u - (sum & 0xFFu)) & 0xFFu);
    return 1;
}
