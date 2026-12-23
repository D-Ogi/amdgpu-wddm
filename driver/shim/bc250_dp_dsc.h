/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Pure DP 1.4a DSC 1.2a DPCD capability parser (0x060..0x06F, branch 0x0A0..0x0A2),
// HDMI 2.1 HF-SCDS decoder capability builder, and AUX DPCD enable/FEC helpers (0x120, 0x160).
// Zero WDK headers and zero MMIO access; compiled identically in kernel and host tests.
#pragma once
#include "bc250_atom_types.h"
#include "../kmd/edid.h"

// Slice-count bitmask helper: bit N represents N horizontal slices (supports 1..24).
#define BC250_DSC_SLICE_BIT(n) (1u << (n))

// Color-format capability flags matching DPCD 0x069 (DP_DSC_DEC_COLOR_FORMAT_CAP).
#define BC250_DSC_FMT_RGB        0x01u
#define BC250_DSC_FMT_YCBCR444   0x02u
#define BC250_DSC_FMT_SIMPLE_422 0x04u
#define BC250_DSC_FMT_NATIVE_422 0x08u
#define BC250_DSC_FMT_NATIVE_420 0x10u

// Color-depth capability flags matching DPCD 0x06A (DP_DSC_DEC_COLOR_DEPTH_CAP).
#define BC250_DSC_DEPTH_8BPC     0x02u
#define BC250_DSC_DEPTH_10BPC    0x04u
#define BC250_DSC_DEPTH_12BPC    0x08u

enum BC250_DP_DSC_STATUS {
    BC250_DP_DSC_OK          = 0,
    BC250_DP_DSC_ARGUMENT    = 1,
    BC250_DP_DSC_UNSUPPORTED = 2,
    BC250_DP_DSC_CANCELLED   = 3,
    BC250_DP_DSC_IO_ERROR    = 4
};

enum BC250_DP_DSC_RX_MODE {
    BC250_DP_DSC_RX_DISABLE     = 0u, // DPCD 0x160 = 0x00
    BC250_DP_DSC_RX_DECOMPRESS  = 1u, // DPCD 0x160 = DP_DECOMPRESSION_EN (0x01)
    BC250_DP_DSC_RX_PASSTHROUGH = 2u  // DPCD 0x160 = DP_DSC_PASSTHROUGH_EN (0x02)
};

typedef struct BC250_DP_DSC_CAPS {
    unsigned Valid;                      // 1 when basic DPCD decoded cleanly with decompression or passthrough
    unsigned DecompressionSupported;     // DPCD 0x060 bit 0
    unsigned PassthroughSupported;       // DPCD 0x060 bit 1
    unsigned DynamicPpsCompToComp;       // DPCD 0x060 bit 2
    unsigned DynamicPpsUncompToComp;     // DPCD 0x060 bit 3
    unsigned VersionMajor;               // DPCD 0x061[3:0] (1)
    unsigned VersionMinor;               // DPCD 0x061[7:4] (1 or 2)
    uint32_t RcBufferBytes;              // (0x063 + 1) * block_size
    uint32_t SliceCountMask;             // bit N set for N in {1,2,4,6,8,10,12,16,20,24}
    unsigned LineBufBitDepth;            // decoded 8..16
    unsigned BlockPredSupported;         // DPCD 0x066 bit 0
    unsigned RgbColorConvBypass;         // DPCD 0x066 bit 1
    uint16_t EdpMaxBppX16;               // eDP 1.4 10-bit fixed point (0 = unspecified)
    uint8_t  ColorFormats;               // BC250_DSC_FMT_*
    uint8_t  ColorDepths;                // BC250_DSC_DEPTH_*
    uint32_t ThroughputMode0Mps;         // RGB / YCbCr 4:4:4 / Simple 4:2:2 peak MP/s per slice
    uint32_t ThroughputMode1Mps;         // Native 4:2:2 / Native 4:2:0 peak MP/s per slice
    uint32_t MaxSliceWidth;              // pixels (0x06C * 320; >= 2560 for valid decompression sink)
    unsigned BppIncrementDiv;            // 16, 8, 4, 2, or 1 (meaning 1/Div bpp step)
    uint32_t BranchOverallThroughput0Mps;// DPCD 0x0A0 decoded MP/s (0 = unspecified)
    uint32_t BranchOverallThroughput1Mps;// DPCD 0x0A1 decoded MP/s (0 = unspecified)
    uint32_t BranchMaxLineWidth;         // DPCD 0x0A2 * 320 pixels (0 = unspecified)
    uint32_t MaxTotalChunkBytes;         // HDMI 2.1 HF-SCDS total chunk byte ceiling (0 = unspecified)
} BC250_DP_DSC_CAPS;

typedef struct BC250_DP_DSC_IO {
    void *Context;
    int (*Current)(void *Context);
    // Read / Write return 0 on success, non-zero on error (matching BC250_DP_PCON_IO).
    int (*Read)(void *Context, uint32_t Address, uint8_t *Data, uint32_t Length);
    int (*Write)(void *Context, uint32_t Address, const uint8_t *Data, uint32_t Length);
} BC250_DP_DSC_IO;

// Decodes DPCD 0x060..0x06F (and optional 3-byte branch caps 0x0A0..0x0A2).
// Always zeroes Out first. Returns 1 when Out->Valid == 1, 0 otherwise.
int Bc250DpDscParseDpcd(const uint8_t Basic[16], const uint8_t *Branch3, BC250_DP_DSC_CAPS *Out);

// Synthesizes downstream DSC 1.2a decoder capabilities from HDMI 2.1 HF-SCDS EDID fields
// and optional PCON branch caps (DPCD 0x0A0..0x0A2) for PCON DSC pass-through.
// Always zeroes Out first. Returns 1 when Out->Valid == 1, 0 otherwise.
int Bc250DpDscCapsFromHfScds(const BC250_EDID_INFO *Info, const uint8_t *Branch3, BC250_DP_DSC_CAPS *Out);

// Writes DPCD 0x160 (DP_DSC_ENABLE): 0x00 (disable), 0x01 (decompress), or 0x02 (passthrough).
enum BC250_DP_DSC_STATUS Bc250DpDscSetRxEnable(const BC250_DP_DSC_IO *Io, unsigned RxMode);

// Read-modify-writes DPCD 0x120 (DP_FEC_CONFIGURATION) bit 0 (DP_FEC_READY), preserving bits [7:1].
enum BC250_DP_DSC_STATUS Bc250DpFecSetReady(const BC250_DP_DSC_IO *Io, int Ready);
