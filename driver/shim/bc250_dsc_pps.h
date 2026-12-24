/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Pure-integer VESA DSC 1.2a rate-control solver, 128-byte PPS packer, and DP 1.4 PPS SDP builder.
// Zero floating point, zero dynamic allocation, zero WDK headers; safe at PASSIVE_LEVEL and DISPATCH_LEVEL.
// Follows Linux v7.3 drivers/gpu/drm/display/drm_dsc_helper.c and drivers/gpu/drm/amd/display/dc/dml/dsc/rc_calc_fpu.c.
#pragma once
#include "bc250_atom_types.h"

enum BC250_DSC_PIXFMT {
    BC250_DSC_PIXFMT_RGB        = 0u,
    BC250_DSC_PIXFMT_YCBCR444   = 1u,
    BC250_DSC_PIXFMT_NATIVE_422 = 2u,
    BC250_DSC_PIXFMT_NATIVE_420 = 3u
};

typedef struct BC250_DSC_PPS_INPUT {
    uint16_t PicWidth, PicHeight;
    uint16_t SliceWidth, SliceHeight;
    uint16_t TargetBppX16;      // logical U6.4 bits per pixel (e.g. 128 = 8.0 bpp)
    uint8_t  BitsPerComponent;  // 8, 10, or 12
    uint8_t  LineBufDepth;      // 8..15, or 0 meaning 16 (DSC 1.2); 8..13 (DSC 1.1)
    uint8_t  VersionMinor;      // 1 (DSC 1.1) or 2 (DSC 1.2a)
    uint8_t  PixelFormat;       // enum BC250_DSC_PIXFMT
    uint8_t  BlockPredEnable;   // 0 or 1
    uint8_t  VbrEnable;         // 0 (CBR for DP SST)
} BC250_DSC_PPS_INPUT;

typedef struct BC250_DSC_PPS_CONFIG {
    uint8_t  DscVersionMajor, DscVersionMinor;
    uint8_t  BitsPerComponent, LineBufDepth;
    uint8_t  BlockPredEnable, ConvertRgb, Simple422, Native422, Native420, VbrEnable;
    uint16_t BitsPerPixelX16;   // wire PPS bits_per_pixel (doubled for Native 4:2:2 / 4:2:0)
    uint16_t PicWidth, PicHeight, SliceWidth, SliceHeight, SliceChunkSize;
    uint16_t InitialXmitDelay, InitialDecDelay;
    uint8_t  InitialScaleValue;
    uint16_t ScaleIncrementInterval, ScaleDecrementInterval;
    uint8_t  FirstLineBpgOffset, SecondLineBpgOffset;
    uint16_t NflBpgOffset, SliceBpgOffset, NslBpgOffset, SecondLineOffsetAdj;
    uint16_t InitialOffset, FinalOffset;
    uint8_t  FlatnessMinQp, FlatnessMaxQp;
    uint16_t RcModelSize;       // 8192
    uint8_t  RcEdgeFactor;      // 6
    uint8_t  RcQuantIncrLimit0, RcQuantIncrLimit1;
    uint8_t  RcTgtOffsetHigh, RcTgtOffsetLow;
    uint8_t  RcBufThresh[14];   // shifted >> 6 (wire PPS44..PPS57 format)
    uint8_t  RangeMinQp[15], RangeMaxQp[15];
    uint8_t  RangeBpgOffset[15];// 6-bit two's complement (val & 0x3F)
    uint32_t RcBits;            // DSCC_RATE_CONTROL_BUFFER_MODEL_SIZE
    uint32_t OptcBytesPerPixelU3_28; // ceil(SliceChunkSize * 2^28 / SliceWidth)
} BC250_DSC_PPS_CONFIG;

typedef struct BC250_DSC_PPS_SDP {
    uint8_t Header[4];          // { 0x00, 0x10 (DP_SDP_PPS), 0x7F (128-1), 0x00 }
    uint8_t Payload[128];       // VESA DSC 1.2a Table 4-1 big-endian PPS0..PPS127
} BC250_DSC_PPS_SDP;

// Computes all DSC 1.2a rate-control and PPS fields using pure 64-bit integer arithmetic.
// Always zeroes Out first. Returns 1 on success, 0 if any input or RC invariant fails.
int Bc250DscComputeConfig(const BC250_DSC_PPS_INPUT *In, BC250_DSC_PPS_CONFIG *Out);

// Packs a computed BC250_DSC_PPS_CONFIG into a 128-byte big-endian VESA DSC 1.2a PPS payload.
// Byte-for-byte compatible with Linux drm_dsc_pps_payload_pack(). Returns 1 on success, 0 on error.
int Bc250DscPackPps(const BC250_DSC_PPS_CONFIG *Cfg, uint8_t OutPps[128]);

// Builds a DisplayPort 1.4 PPS Secondary-Data Packet (HB0..HB3 + 128-byte PPS payload).
// Returns 1 on success, 0 on error.
int Bc250DscBuildDpPpsSdp(const BC250_DSC_PPS_CONFIG *Cfg, BC250_DSC_PPS_SDP *Out);
