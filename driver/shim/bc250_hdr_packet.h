/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Project adapter: PolyForm Noncommercial 1.0.0, see LICENSE.md and NOTICE.
// Pure-C builders for DP 1.4 VSC SDP (BT.2020 RGB 8/10 bpc) and CTA-861.3 Static
// Metadata Type 1 Dynamic Range and Mastering (DRM) InfoFrames (HDMI and DP SDP).
// Plain C, no WDK header, no floating point, host-testable identically to the KMD.
#pragma once
#include "bc250_atom_types.h"

typedef struct BC250_HDR_PACKET {
    uint8_t Header[4];
    uint8_t Payload[32];
} BC250_HDR_PACKET;

// CTA-861.3 Static Metadata Type 1 payload values (units match WDDM D3DDDI_HDR_METADATA_HDR10).
typedef struct BC250_HDR10_METADATA {
    uint16_t RedPrimaryX;              // 0.00002 chromaticity units (0..50000)
    uint16_t RedPrimaryY;
    uint16_t GreenPrimaryX;
    uint16_t GreenPrimaryY;
    uint16_t BluePrimaryX;
    uint16_t BluePrimaryY;
    uint16_t WhitePointX;
    uint16_t WhitePointY;
    uint32_t MaxMasteringLuminance;    // 1 cd/m^2 (nit), clamped to 65535 on the wire
    uint32_t MinMasteringLuminance;    // 0.0001 cd/m^2, clamped to 65535 on the wire
    uint16_t MaxContentLightLevel;     // 1 cd/m^2 (MaxCLL)
    uint16_t MaxFrameAverageLightLevel; // 1 cd/m^2 (MaxFALL)
} BC250_HDR10_METADATA;

enum BC250_HDR_EOTF {
    BC250_HDR_EOTF_SDR = 0u,           // CTA-861.3 traditional gamma SDR
    BC250_HDR_EOTF_PQ  = 2u,           // CTA-861.3 SMPTE ST 2084 (HDR10)
    BC250_HDR_EOTF_HLG = 3u,           // CTA-861.3 Hybrid Log-Gamma
};

enum BC250_WIRE_COLORIMETRY {
    BC250_WIRE_COLOR_SRGB       = 0u,  // DP VSC DB16 colorimetry 0x0 (sRGB)
    BC250_WIRE_COLOR_BT2020_RGB = 1u,  // DP VSC DB16 colorimetry 0x6 (ITU-R BT.2020 RGB)
};

// Populates default BT.2020 / D65 HDR10 static metadata. Zero MaxLumNits defaults to 1000 nits.
void Bc250Hdr10DefaultMetadata(BC250_HDR10_METADATA* Out, uint32_t MaxLumNits,
    uint32_t MaxFallNits, uint32_t MinLumTenthMilliNits);

// Builds a DP 1.4 VSC SDP (HB = 00 07 05 13) carrying RGB 4:4:4 pixel encoding/colorimetry
// in DB16..DB18. Admits Bpc in {8, 10} and Colorimetry in {SRGB, BT2020_RGB}.
// Returns 1 on success, 0 on invalid arguments (Out is zeroed on failure if non-NULL).
int Bc250HdrBuildDpVscSdp(unsigned Bpc, unsigned Colorimetry, int LimitedRange,
    BC250_HDR_PACKET* Out);

// Builds a DP 1.4 CTA-861.3 DRM InfoFrame SDP (HB = 00 87 1D 4C, SB0=0x01, SB1=0x1A,
// SB2..27=26-byte payload, no checksum byte). If Meta is NULL, uses BT.2020/D65 defaults.
// Returns 1 on success, 0 on invalid arguments.
int Bc250HdrBuildDpDrmSdp(unsigned Eotf, const BC250_HDR10_METADATA* Meta,
    BC250_HDR_PACKET* Out);

// Builds an HDMI CTA-861.3 DRM InfoFrame (HB = 87 01 1A 00, SB0=checksum, SB1..26=26-byte
// payload). If Meta is NULL, uses BT.2020/D65 defaults.
// Returns 1 on success, 0 on invalid arguments.
int Bc250HdrBuildHdmiDrmInfoFrame(unsigned Eotf, const BC250_HDR10_METADATA* Meta,
    BC250_HDR_PACKET* Out);
