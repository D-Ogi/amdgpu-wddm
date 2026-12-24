/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Project adapter: PolyForm Noncommercial 1.0.0, see LICENSE.md and NOTICE.
// Pure-C wire format and output color space normalization/admission (Wave D1c).
// Zero external includes so display.c, set_timings.c, and host tests compile cleanly.
#ifndef BC250_WIRE_FORMAT_H
#define BC250_WIRE_FORMAT_H

// Normalized BC250_PATH_INPUT.WireFormat values produced by set_timings.c.
#define BC250_WIRE_FMT_DEFAULT      0u          // RGB 8 bpc (route default)
#define BC250_WIRE_FMT_RGB10        1u          // RGB 10 bpc
#define BC250_WIRE_FMT_UNSUPPORTED  0xFFFFFFFFu

// D3DDDI_OUTPUT_WIRE_COLOR_SPACE_TYPE values (asserted against d3dukmdt.h in set_timings.c / wddm.c).
#define BC250_WIRE_CS_SDR           0u          // D3DDDI_OUTPUT_WIRE_COLOR_SPACE_G22_P709
#define BC250_WIRE_CS_HDR10         12u         // D3DDDI_OUTPUT_WIRE_COLOR_SPACE_G2084_P2020

// D3DKMDT_WIRE_FORMAT_AND_PREFERENCE bit masks for RGB bpc (d3dkmdt.h).
#define BC250_WDDM_BPC_08           0x2u        // D3DKMDT_BITS_PER_COMPONENT_08
#define BC250_WDDM_BPC_10           0x4u        // D3DKMDT_BITS_PER_COMPONENT_10

// Normalize WDDM D3DKMDT_WIRE_FORMAT_AND_PREFERENCE fields into BC250_WIRE_FMT_*.
static __inline unsigned Bc250WireFormatNormalize(unsigned Rgb, unsigned YCbCr444,
    unsigned YCbCr422, unsigned YCbCr420, unsigned Intensity)
{
    if ((YCbCr444 | YCbCr422 | YCbCr420 | Intensity) != 0u)
        return BC250_WIRE_FMT_UNSUPPORTED;
    if (Rgb == 0u || Rgb == BC250_WDDM_BPC_08)
        return BC250_WIRE_FMT_DEFAULT;
    if (Rgb == BC250_WDDM_BPC_10)
        return BC250_WIRE_FMT_RGB10;
    return BC250_WIRE_FMT_UNSUPPORTED;
}

// Validate a path's (WireFormat, OutputColorSpace) tuple against per-IP Hdr10 admission.
// Returns 1 on admission and writes WireBpc (8 or 10) and Hdr10 (0 or 1); returns 0 on refusal.
// When Hdr10Capable == 0, strictly admits only (DEFAULT, SDR) -> (8, 0).
static __inline int Bc250PathWireDecode(int Hdr10Capable, unsigned WireFormat,
    unsigned OutputColorSpace, unsigned* WireBpc, int* Hdr10)
{
    if (!WireBpc || !Hdr10) return 0;
    *WireBpc = 8u;
    *Hdr10 = 0;
    if (WireFormat == BC250_WIRE_FMT_DEFAULT && OutputColorSpace == BC250_WIRE_CS_SDR)
        return 1;
    if (!Hdr10Capable)
        return 0;
    if (WireFormat == BC250_WIRE_FMT_RGB10 && OutputColorSpace == BC250_WIRE_CS_SDR) {
        *WireBpc = 10u;
        *Hdr10 = 0;
        return 1;
    }
    if (WireFormat == BC250_WIRE_FMT_RGB10 && OutputColorSpace == BC250_WIRE_CS_HDR10) {
        *WireBpc = 10u;
        *Hdr10 = 1;
        return 1;
    }
    return 0;
}

#endif // BC250_WIRE_FORMAT_H
