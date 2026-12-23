/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Pure-integer VESA DSC 1.2a rate-control solver, PPS packer, and DP 1.4 PPS SDP builder.
// Follows Linux v7.3 drm_dsc_helper.c, rc_calc_fpu.c, rc_calc_dpi.c, and dcn20_dsc.c (MIT).
#include "bc250_dsc_pps.h"
#include "dpcd_constants.inc"
#include "dsc_qp_tables.inc"
#include <string.h>

#define DSC_RC_MODEL_SIZE_CONST          8192u
#define DSC_RC_EDGE_FACTOR_CONST         6u
#define DSC_RC_TGT_OFFSET_HI_CONST       3u
#define DSC_RC_TGT_OFFSET_LO_CONST       3u
#define DSC_SCALE_DECREMENT_INTERVAL_MAX 4095u
#define DSC_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static int Median3Int(int a, int b, int c)
{
    int t;
    if (a > b) { t = a; a = b; b = t; }
    /* b alone carries the answer from here, so the second and third steps move b only: b takes the smaller of
     * b and c, then the larger of a and b, which is the median of the three. */
    if (b > c) { b = c; }
    if (a > b) { b = a; }
    return b;
}

// Round-half-away-from-zero for non-negative rational Num / Den (matches dsc_roundf for >= 0).
static uint32_t RoundHalfUpU64(uint64_t Num, uint64_t Den)
{
    return (uint32_t)((2ull * Num + Den) / (2ull * Den));
}

// Exact integer equivalent of dsc_roundf((bpp - BaseBpp) * (Num / (double)Den)) where BppX16 > BaseBpp*16.
static int RampRoundUp(uint32_t BppX16, uint32_t BaseBpp, uint32_t Num, uint32_t Den)
{
    uint64_t deltaX16 = (uint64_t)(BppX16 - BaseBpp * 16u);
    return (int)RoundHalfUpU64(deltaX16 * (uint64_t)Num, (uint64_t)Den * 16ull);
}

static int LookupQpRow(uint8_t PixelFormat, uint8_t Bpc, int IsMax, uint16_t TargetBppX16, uint8_t OutQps[15])
{
    const BC250_DSC_QP_ROW *table = NULL;
    size_t count = 0u;
    uint32_t bppX2, minX2, idx;

    if (PixelFormat == BC250_DSC_PIXFMT_RGB || PixelFormat == BC250_DSC_PIXFMT_YCBCR444) {
        if (Bpc == 8u) {
            table = IsMax ? bc250_qp_table_444_8bpc_max : bc250_qp_table_444_8bpc_min;
            count = IsMax ? DSC_ARRAY_SIZE(bc250_qp_table_444_8bpc_max) : DSC_ARRAY_SIZE(bc250_qp_table_444_8bpc_min);
        } else if (Bpc == 10u) {
            table = IsMax ? bc250_qp_table_444_10bpc_max : bc250_qp_table_444_10bpc_min;
            count = IsMax ? DSC_ARRAY_SIZE(bc250_qp_table_444_10bpc_max) : DSC_ARRAY_SIZE(bc250_qp_table_444_10bpc_min);
        } else {
            table = IsMax ? bc250_qp_table_444_12bpc_max : bc250_qp_table_444_12bpc_min;
            count = IsMax ? DSC_ARRAY_SIZE(bc250_qp_table_444_12bpc_max) : DSC_ARRAY_SIZE(bc250_qp_table_444_12bpc_min);
        }
    } else if (PixelFormat == BC250_DSC_PIXFMT_NATIVE_422) {
        if (Bpc == 8u) {
            table = IsMax ? bc250_qp_table_422_8bpc_max : bc250_qp_table_422_8bpc_min;
            count = IsMax ? DSC_ARRAY_SIZE(bc250_qp_table_422_8bpc_max) : DSC_ARRAY_SIZE(bc250_qp_table_422_8bpc_min);
        } else if (Bpc == 10u) {
            table = IsMax ? bc250_qp_table_422_10bpc_max : bc250_qp_table_422_10bpc_min;
            count = IsMax ? DSC_ARRAY_SIZE(bc250_qp_table_422_10bpc_max) : DSC_ARRAY_SIZE(bc250_qp_table_422_10bpc_min);
        } else {
            table = IsMax ? bc250_qp_table_422_12bpc_max : bc250_qp_table_422_12bpc_min;
            count = IsMax ? DSC_ARRAY_SIZE(bc250_qp_table_422_12bpc_max) : DSC_ARRAY_SIZE(bc250_qp_table_422_12bpc_min);
        }
    } else {
        if (Bpc == 8u) {
            table = IsMax ? bc250_qp_table_420_8bpc_max : bc250_qp_table_420_8bpc_min;
            count = IsMax ? DSC_ARRAY_SIZE(bc250_qp_table_420_8bpc_max) : DSC_ARRAY_SIZE(bc250_qp_table_420_8bpc_min);
        } else if (Bpc == 10u) {
            table = IsMax ? bc250_qp_table_420_10bpc_max : bc250_qp_table_420_10bpc_min;
            count = IsMax ? DSC_ARRAY_SIZE(bc250_qp_table_420_10bpc_max) : DSC_ARRAY_SIZE(bc250_qp_table_420_10bpc_min);
        } else {
            table = IsMax ? bc250_qp_table_420_12bpc_max : bc250_qp_table_420_12bpc_min;
            count = IsMax ? DSC_ARRAY_SIZE(bc250_qp_table_420_12bpc_max) : DSC_ARRAY_SIZE(bc250_qp_table_420_12bpc_min);
        }
    }

    // Matches rc_calc_fpu.c: index = (int)((bpp - table[0].bpp) * 2)
    bppX2 = (uint32_t)TargetBppX16 / 8u;
    minX2 = (uint32_t)table[0].BppX2;
    if (bppX2 < minX2) return 0;
    idx = bppX2 - minX2;
    if (idx >= count) return 0;

    memcpy(OutQps, table[idx].Qps, 15u);
    return 1;
}

static void ComputeOffsetSet(uint8_t PixelFormat, uint16_t TargetBppX16, int OutOfs[15])
{
    uint32_t b = (uint32_t)TargetBppX16;

    if (PixelFormat == BC250_DSC_PIXFMT_RGB || PixelFormat == BC250_DSC_PIXFMT_YCBCR444) {
        if (b <= 6u * 16u) {
            OutOfs[0] = 0;  OutOfs[1] = -2; OutOfs[2] = -2; OutOfs[3] = -4; OutOfs[4] = -6;
            OutOfs[5] = -6; OutOfs[6] = -8; OutOfs[7] = -8; OutOfs[8] = -8; OutOfs[9] = -10;
            OutOfs[10] = -10; OutOfs[11] = -12; OutOfs[12] = -12; OutOfs[13] = -12; OutOfs[14] = -12;
        } else if (b < 8u * 16u) {
            int d = RampRoundUp(b, 6u, 2u, 2u);
            OutOfs[0] = 0 + d;  OutOfs[1] = -2 + d; OutOfs[2] = -2 + d; OutOfs[3] = -4 + d; OutOfs[4] = -6 + d;
            OutOfs[5] = -6; OutOfs[6] = -8; OutOfs[7] = -8; OutOfs[8] = -8; OutOfs[9] = -10;
            OutOfs[10] = -10; OutOfs[11] = -12 + d; OutOfs[12] = -12; OutOfs[13] = -12; OutOfs[14] = -12;
        } else if (b <= 12u * 16u) {
            OutOfs[0] = 2;  OutOfs[1] = 0;  OutOfs[2] = 0;  OutOfs[3] = -2; OutOfs[4] = -4;
            OutOfs[5] = -6; OutOfs[6] = -8; OutOfs[7] = -8; OutOfs[8] = -8; OutOfs[9] = -10;
            OutOfs[10] = -10; OutOfs[11] = -10; OutOfs[12] = -12; OutOfs[13] = -12; OutOfs[14] = -12;
        } else if (b < 15u * 16u) {
            int d8 = RampRoundUp(b, 12u, 8u, 3u);
            int d6 = RampRoundUp(b, 12u, 6u, 3u);
            int d4 = RampRoundUp(b, 12u, 4u, 3u);
            int d2 = RampRoundUp(b, 12u, 2u, 3u);
            OutOfs[0] = 2 + d8;  OutOfs[1] = 0 + d8;  OutOfs[2] = 0 + d6;  OutOfs[3] = -2 + d6; OutOfs[4] = -4 + d6;
            OutOfs[5] = -6 + d6; OutOfs[6] = -8 + d6; OutOfs[7] = -8 + d4; OutOfs[8] = -8 + d2; OutOfs[9] = -10 + d2;
            OutOfs[10] = -10; OutOfs[11] = -10; OutOfs[12] = -12; OutOfs[13] = -12; OutOfs[14] = -12;
        } else {
            OutOfs[0] = 10; OutOfs[1] = 8;  OutOfs[2] = 6;  OutOfs[3] = 4;  OutOfs[4] = 2;
            OutOfs[5] = 0;  OutOfs[6] = -2; OutOfs[7] = -4; OutOfs[8] = -6; OutOfs[9] = -8;
            OutOfs[10] = -10; OutOfs[11] = -10; OutOfs[12] = -12; OutOfs[13] = -12; OutOfs[14] = -12;
        }
    } else if (PixelFormat == BC250_DSC_PIXFMT_NATIVE_422) {
        if (b <= 8u * 16u) {
            OutOfs[0] = 2;  OutOfs[1] = 0;  OutOfs[2] = 0;  OutOfs[3] = -2; OutOfs[4] = -4;
            OutOfs[5] = -6; OutOfs[6] = -8; OutOfs[7] = -8; OutOfs[8] = -8; OutOfs[9] = -10;
        } else if (b < 10u * 16u) {
            int d8 = RampRoundUp(b, 8u, 8u, 2u);
            int d6 = RampRoundUp(b, 8u, 6u, 2u);
            int d4 = RampRoundUp(b, 8u, 4u, 2u);
            int d2 = RampRoundUp(b, 8u, 2u, 2u);
            OutOfs[0] = 2 + d8;  OutOfs[1] = 0 + d8;  OutOfs[2] = 0 + d6;  OutOfs[3] = -2 + d6; OutOfs[4] = -4 + d6;
            OutOfs[5] = -6 + d6; OutOfs[6] = -8 + d6; OutOfs[7] = -8 + d4; OutOfs[8] = -8 + d2; OutOfs[9] = -10 + d2;
        } else {
            OutOfs[0] = 10; OutOfs[1] = 8;  OutOfs[2] = 6;  OutOfs[3] = 4;  OutOfs[4] = 2;
            OutOfs[5] = 0;  OutOfs[6] = -2; OutOfs[7] = -4; OutOfs[8] = -6; OutOfs[9] = -8;
        }
        OutOfs[10] = -10;
        if (b <= 6u * 16u) OutOfs[11] = -12;
        else if (b >= 7u * 16u) OutOfs[11] = -10;
        else OutOfs[11] = -12 + RampRoundUp(b, 6u, 2u, 1u);
        OutOfs[12] = -12; OutOfs[13] = -12; OutOfs[14] = -12;
    } else {
        // Native 4:2:0
        if (b <= 6u * 16u) {
            OutOfs[0] = 2;  OutOfs[1] = 0;  OutOfs[2] = 0;  OutOfs[3] = -2; OutOfs[4] = -4;
            OutOfs[5] = -6; OutOfs[6] = -8; OutOfs[7] = -8; OutOfs[8] = -8; OutOfs[9] = -10;
        } else if (b < 8u * 16u) {
            int d8 = RampRoundUp(b, 6u, 8u, 2u);
            int d6 = RampRoundUp(b, 6u, 6u, 2u);
            int d4 = RampRoundUp(b, 6u, 4u, 2u);
            int d2 = RampRoundUp(b, 6u, 2u, 2u);
            OutOfs[0] = 2 + d8;  OutOfs[1] = 0 + d8;  OutOfs[2] = 0 + d6;  OutOfs[3] = -2 + d6; OutOfs[4] = -4 + d6;
            OutOfs[5] = -6 + d6; OutOfs[6] = -8 + d6; OutOfs[7] = -8 + d4; OutOfs[8] = -8 + d2; OutOfs[9] = -10 + d2;
        } else {
            OutOfs[0] = 10; OutOfs[1] = 8;  OutOfs[2] = 6;  OutOfs[3] = 4;  OutOfs[4] = 2;
            OutOfs[5] = 0;  OutOfs[6] = -2; OutOfs[7] = -4; OutOfs[8] = -6; OutOfs[9] = -8;
        }
        OutOfs[10] = -10;
        if (b <= 4u * 16u) OutOfs[11] = -12;
        else if (b >= 5u * 16u) OutOfs[11] = -10;
        else OutOfs[11] = -12 + RampRoundUp(b, 4u, 2u, 1u);
        OutOfs[12] = -12; OutOfs[13] = -12; OutOfs[14] = -12;
    }
}

static void PutBe16(uint8_t *Dst, uint16_t Val)
{
    Dst[0] = (uint8_t)((Val >> 8) & 0xFFu);
    Dst[1] = (uint8_t)(Val & 0xFFu);
}

int Bc250DscComputeConfig(const BC250_DSC_PPS_INPUT *In, BC250_DSC_PPS_CONFIG *Out)
{
    static const uint16_t kBufThresh[14] = {
        896u, 1792u, 2688u, 3584u, 4480u, 5376u, 6272u,
        6720u, 7168u, 7616u, 7744u, 7872u, 8000u, 8064u
    };
    int isNativeSub, is420, is422, isRgb, is444;
    uint32_t ppsBppX16, bppGroupX16, effSliceWidth;
    uint32_t initialOffset, xmitDelay, paddingPixels;
    int maxFirstLineBpg, firstLineBpg, secondLineBpg = 0;
    int deltaSh, shAdj;
    int ofs[15];
    uint8_t qpMin[15], qpMax[15];
    uint64_t groupsPerLine, groupsTotal, sliceChunkSize, sliceBits, muxWordSize, numExtraMuxBits;
    uint64_t initialScale, scaleDecInt, finalOffset, finalScale, nflBpg, nslBpg = 0ull, sliceBpg;
    uint64_t scaleIncInt, rbsMin, hrdDelay, rcBits, optcBpp;
    unsigned i, quantLimit, flatMin, flatMax;

    if (!Out) return 0;
    memset(Out, 0, sizeof(*Out));
    if (!In) return 0;

    if (In->VersionMinor != 1u && In->VersionMinor != 2u) return 0;
    if (In->BitsPerComponent != 8u && In->BitsPerComponent != 10u && In->BitsPerComponent != 12u) return 0;
    if (In->PixelFormat > BC250_DSC_PIXFMT_NATIVE_420) return 0;
    if (In->VbrEnable > 1u || In->BlockPredEnable > 1u) return 0;
    if (In->PicWidth == 0u || In->PicHeight == 0u || In->SliceWidth == 0u || In->SliceHeight < 8u) return 0;
    if (In->SliceWidth > In->PicWidth || In->SliceHeight > In->PicHeight) return 0;
    if ((In->PicHeight % In->SliceHeight) != 0u) return 0;

    // Validate line buffer bit depth per VESA DSC 1.1 (8..13) and DSC 1.2 (8..15, or 0 for 16).
    if (In->VersionMinor == 1u) {
        if (In->LineBufDepth < 8u || In->LineBufDepth > 13u) return 0;
    } else {
        if (In->LineBufDepth != 0u && (In->LineBufDepth < 8u || In->LineBufDepth > 15u)) return 0;
    }

    isRgb = (In->PixelFormat == BC250_DSC_PIXFMT_RGB);
    is444 = (In->PixelFormat == BC250_DSC_PIXFMT_YCBCR444);
    is422 = (In->PixelFormat == BC250_DSC_PIXFMT_NATIVE_422);
    is420 = (In->PixelFormat == BC250_DSC_PIXFMT_NATIVE_420);
    isNativeSub = (is422 || is420);

    // Native 4:2:2 / 4:2:0 require DSC 1.2 and even picture/slice width (and even slice height for 4:2:0).
    if (isNativeSub) {
        if (In->VersionMinor < 2u) return 0;
        if ((In->PicWidth & 1u) != 0u || (In->SliceWidth & 1u) != 0u) return 0;
        if (is420 && ((In->SliceHeight & 1u) != 0u)) return 0;
    }

    // Logical target bpp bounds matching dcn20_dsc.c (6.0 bpp minimum, or 4.0 bpp for Native 4:2:0)
    // and wire PPS 10-bit field ceiling (<= 0x3FF).
    ppsBppX16 = isNativeSub ? ((uint32_t)In->TargetBppX16 * 2u) : (uint32_t)In->TargetBppX16;
    if (is420) {
        if (In->TargetBppX16 < 4u * 16u || ppsBppX16 > 0x3FFu) return 0;
    } else {
        if (In->TargetBppX16 < 6u * 16u || ppsBppX16 > 0x3FFu) return 0;
    }

    if (!LookupQpRow(In->PixelFormat, In->BitsPerComponent, 0, In->TargetBppX16, qpMin) ||
        !LookupQpRow(In->PixelFormat, In->BitsPerComponent, 1, In->TargetBppX16, qpMax))
        return 0;

    bppGroupX16 = isNativeSub ? ((uint32_t)In->TargetBppX16 * 2u) : (uint32_t)In->TargetBppX16;

    // 12 + (int)(0.09 * min(34, slice_height - 8)) in exact integer math.
    deltaSh = (int)In->SliceHeight - 8;
    if (deltaSh > 34) deltaSh = 34;
    shAdj = 12 + (9 * deltaSh) / 100;

    if (is420) {
        uint32_t b = (uint32_t)In->TargetBppX16;
        if (b >= 6u * 16u) initialOffset = 2048u;
        else if (b <= 4u * 16u) initialOffset = 6144u;
        else if (b <= 5u * 16u) initialOffset = 6144u - (uint32_t)RampRoundUp(b, 4u, 512u, 1u);
        else initialOffset = 5632u - (uint32_t)RampRoundUp(b, 5u, 3584u, 1u);
        {
            int maxBpgNum = (int)(3u * (uint32_t)In->BitsPerComponent * 3u * 16u) - (int)(3u * bppGroupX16);
            maxFirstLineBpg = maxBpgNum >= 0 ? (maxBpgNum / 16) : -((-maxBpgNum) / 16);
        }
        firstLineBpg = Median3Int(0, shAdj, maxFirstLineBpg);
        secondLineBpg = Median3Int(0, 12, maxFirstLineBpg);
    } else if (is422) {
        uint32_t b = (uint32_t)In->TargetBppX16;
        if (b >= 8u * 16u) initialOffset = 2048u;
        else if (b <= 7u * 16u) initialOffset = 5632u;
        else initialOffset = 5632u - (uint32_t)RampRoundUp(b, 7u, 3584u, 1u);
        {
            int maxBpgNum = (int)(3u * (uint32_t)In->BitsPerComponent * 4u * 16u) - (int)(3u * bppGroupX16);
            maxFirstLineBpg = maxBpgNum >= 0 ? (maxBpgNum / 16) : -((-maxBpgNum) / 16);
        }
        firstLineBpg = Median3Int(0, shAdj, maxFirstLineBpg);
        secondLineBpg = 0;
    } else {
        uint32_t b = (uint32_t)In->TargetBppX16;
        if (b >= 12u * 16u) initialOffset = 2048u;
        else if (b <= 8u * 16u) initialOffset = 6144u;
        else if (b <= 10u * 16u) initialOffset = 6144u - (uint32_t)RampRoundUp(b, 8u, 512u, 2u);
        else initialOffset = 5632u - (uint32_t)RampRoundUp(b, 10u, 3584u, 2u);
        {
            uint32_t compBits = 3u * (uint32_t)In->BitsPerComponent + (is444 ? 0u : 2u);
            int maxBpgNum = (int)(compBits * 3u * 16u) - (int)(3u * bppGroupX16);
            maxFirstLineBpg = maxBpgNum >= 0 ? (maxBpgNum / 16) : -((-maxBpgNum) / 16);
        }
        firstLineBpg = Median3Int(0, shAdj, maxFirstLineBpg);
        secondLineBpg = 0;
    }

    // initial_xmit_delay = round_half_up(4096 * 16 / pps_bpp_x16)
    xmitDelay = RoundHalfUpU64(4096ull * 16ull, (uint64_t)ppsBppX16);
    effSliceWidth = isNativeSub ? ((uint32_t)In->SliceWidth / 2u) : (uint32_t)In->SliceWidth;
    if (effSliceWidth == 0u) return 0;

    paddingPixels = ((effSliceWidth % 3u) != 0u) ? ((3u - (effSliceWidth % 3u)) * (xmitDelay / effSliceWidth)) : 0u;
    if (3u * bppGroupX16 >= 16u * (((xmitDelay + 2u) / 3u) * (3u + (is422 ? 1u : 0u)))) {
        if (((xmitDelay + paddingPixels) % 3u) == 1u) xmitDelay++;
    }
    if (xmitDelay > 0x3FFu) return 0;

    quantLimit = (In->BitsPerComponent == 8u) ? 11u : (In->BitsPerComponent == 10u ? 15u : 19u);
    flatMin    = (In->BitsPerComponent == 8u) ? 3u  : (In->BitsPerComponent == 10u ? 7u  : 11u);
    flatMax    = (In->BitsPerComponent == 8u) ? 12u : (In->BitsPerComponent == 10u ? 16u : 20u);
    if (In->VersionMinor == 1u && is444) {
        quantLimit -= 1u;
        flatMin -= 1u;
        flatMax -= 1u;
        for (i = 0u; i < 15u; ++i) {
            if (qpMin[i] > 0u) qpMin[i]--;
            if (qpMax[i] > 0u) qpMax[i]--;
        }
    }

    ComputeOffsetSet(In->PixelFormat, In->TargetBppX16, ofs);

    // Core VESA DSC 1.2a / drm_dsc_compute_rc_parameters() 64-bit integer equations.
    groupsPerLine = ((uint64_t)effSliceWidth + 2ull) / 3ull;
    sliceChunkSize = ((uint64_t)effSliceWidth * (uint64_t)ppsBppX16 + 127ull) / 128ull;
    if (sliceChunkSize == 0ull || sliceChunkSize > 0xFFFFull) return 0;

    muxWordSize = (In->BitsPerComponent <= 10u) ? 48ull : 64ull;
    if (isRgb) {
        numExtraMuxBits = 3ull * (muxWordSize + (4ull * (uint64_t)In->BitsPerComponent + 4ull) - 2ull);
    } else if (is422) {
        numExtraMuxBits = 4ull * muxWordSize + (4ull * (uint64_t)In->BitsPerComponent + 4ull) +
                          3ull * (4ull * (uint64_t)In->BitsPerComponent) - 2ull;
    } else {
        numExtraMuxBits = 3ull * muxWordSize + (4ull * (uint64_t)In->BitsPerComponent + 4ull) +
                          2ull * (4ull * (uint64_t)In->BitsPerComponent) - 2ull;
    }

    sliceBits = 8ull * sliceChunkSize * (uint64_t)In->SliceHeight;
    if (numExtraMuxBits >= sliceBits) return 0;
    while (numExtraMuxBits > 0ull && ((sliceBits - numExtraMuxBits) % muxWordSize) != 0ull)
        numExtraMuxBits--;

    if (initialOffset >= DSC_RC_MODEL_SIZE_CONST) return 0;
    initialScale = (8ull * (uint64_t)DSC_RC_MODEL_SIZE_CONST) /
                   ((uint64_t)DSC_RC_MODEL_SIZE_CONST - (uint64_t)initialOffset);
    if (initialScale > 8ull && groupsPerLine < initialScale - 8ull)
        initialScale = groupsPerLine + 8ull;
    if (initialScale > 0x3Full) return 0;

    if (initialScale > 8ull) {
        scaleDecInt = groupsPerLine / (initialScale - 8ull);
        if (scaleDecInt > DSC_SCALE_DECREMENT_INTERVAL_MAX) return 0;
    } else {
        scaleDecInt = DSC_SCALE_DECREMENT_INTERVAL_MAX;
    }

    {
        uint64_t xmitBits = ((uint64_t)xmitDelay * (uint64_t)ppsBppX16 + 8ull) / 16ull;
        if (xmitBits > (uint64_t)DSC_RC_MODEL_SIZE_CONST + numExtraMuxBits) return 0;
        finalOffset = (uint64_t)DSC_RC_MODEL_SIZE_CONST - xmitBits + numExtraMuxBits;
    }
    if (finalOffset >= (uint64_t)DSC_RC_MODEL_SIZE_CONST) return 0;

    finalScale = (8ull * (uint64_t)DSC_RC_MODEL_SIZE_CONST) /
                 ((uint64_t)DSC_RC_MODEL_SIZE_CONST - finalOffset);

    nflBpg = (((uint64_t)firstLineBpg << 11) + (uint64_t)(In->SliceHeight - 2u)) /
             (uint64_t)(In->SliceHeight - 1u);
    if (is420 && secondLineBpg > 0) {
        nslBpg = (((uint64_t)secondLineBpg << 11) + (uint64_t)(In->SliceHeight - 2u)) /
                 (uint64_t)(In->SliceHeight - 1u);
    }
    groupsTotal = groupsPerLine * (uint64_t)In->SliceHeight;
    if (groupsTotal == 0ull) return 0;
    sliceBpg = ((((uint64_t)DSC_RC_MODEL_SIZE_CONST - (uint64_t)initialOffset + numExtraMuxBits) << 11) +
                (groupsTotal - 1ull)) / groupsTotal;
    if (nflBpg > 0xFFFFull || nslBpg > 0xFFFFull || sliceBpg > 0xFFFFull) return 0;

    if (finalScale > 9ull) {
        uint64_t denom = (nflBpg + sliceBpg + nslBpg) * (finalScale - 9ull);
        if (denom == 0ull) return 0;
        scaleIncInt = (finalOffset << 11) / denom;
        if (scaleIncInt > 0xFFFFull) return 0;
    } else {
        scaleIncInt = 0ull;
    }

    rbsMin = (uint64_t)DSC_RC_MODEL_SIZE_CONST - (uint64_t)initialOffset +
             (((uint64_t)xmitDelay * (uint64_t)ppsBppX16 + 15ull) / 16ull) +
             groupsPerLine * (uint64_t)firstLineBpg;
    hrdDelay = (rbsMin * 16ull + (uint64_t)ppsBppX16 - 1ull) / (uint64_t)ppsBppX16;
    if (hrdDelay < (uint64_t)xmitDelay || (hrdDelay - (uint64_t)xmitDelay) > 0xFFFFull) return 0;
    rcBits = (hrdDelay * (uint64_t)ppsBppX16) / 16ull;
    if (rcBits > 0xFFFFFFFFull) return 0;

    optcBpp = (sliceChunkSize * 0x10000000ull + (uint64_t)(In->SliceWidth - 1u)) / (uint64_t)In->SliceWidth;
    if (optcBpp > 0xFFFFFFFFull) return 0;

    Out->DscVersionMajor = 1u;
    Out->DscVersionMinor = In->VersionMinor;
    Out->BitsPerComponent = In->BitsPerComponent;
    Out->LineBufDepth = In->LineBufDepth;
    Out->BlockPredEnable = In->BlockPredEnable;
    Out->ConvertRgb = isRgb ? 1u : 0u;
    Out->Simple422 = 0u;
    Out->Native422 = is422 ? 1u : 0u;
    Out->Native420 = is420 ? 1u : 0u;
    Out->VbrEnable = In->VbrEnable;
    Out->BitsPerPixelX16 = (uint16_t)ppsBppX16;
    Out->PicWidth = In->PicWidth;
    Out->PicHeight = In->PicHeight;
    Out->SliceWidth = In->SliceWidth;
    Out->SliceHeight = In->SliceHeight;
    Out->SliceChunkSize = (uint16_t)sliceChunkSize;
    Out->InitialXmitDelay = (uint16_t)xmitDelay;
    Out->InitialDecDelay = (uint16_t)(hrdDelay - (uint64_t)xmitDelay);
    Out->InitialScaleValue = (uint8_t)initialScale;
    Out->ScaleIncrementInterval = (uint16_t)scaleIncInt;
    Out->ScaleDecrementInterval = (uint16_t)scaleDecInt;
    Out->FirstLineBpgOffset = (uint8_t)firstLineBpg;
    Out->SecondLineBpgOffset = (uint8_t)secondLineBpg;
    Out->NflBpgOffset = (uint16_t)nflBpg;
    Out->SliceBpgOffset = (uint16_t)sliceBpg;
    Out->NslBpgOffset = (uint16_t)nslBpg;
    Out->SecondLineOffsetAdj = is420 ? 512u : 0u;
    Out->InitialOffset = (uint16_t)initialOffset;
    Out->FinalOffset = (uint16_t)finalOffset;
    Out->FlatnessMinQp = (uint8_t)flatMin;
    Out->FlatnessMaxQp = (uint8_t)flatMax;
    Out->RcModelSize = (uint16_t)DSC_RC_MODEL_SIZE_CONST;
    Out->RcEdgeFactor = (uint8_t)DSC_RC_EDGE_FACTOR_CONST;
    Out->RcQuantIncrLimit0 = (uint8_t)quantLimit;
    Out->RcQuantIncrLimit1 = (uint8_t)quantLimit;
    Out->RcTgtOffsetHigh = (uint8_t)DSC_RC_TGT_OFFSET_HI_CONST;
    Out->RcTgtOffsetLow = (uint8_t)DSC_RC_TGT_OFFSET_LO_CONST;

    for (i = 0u; i < 14u; ++i)
        Out->RcBufThresh[i] = (uint8_t)(kBufThresh[i] >> 6);
    if (ppsBppX16 == 6u * 16u) {
        Out->RcBufThresh[12] = (uint8_t)(7936u >> 6);
        Out->RcBufThresh[13] = (uint8_t)(8000u >> 6);
    }

    for (i = 0u; i < 15u; ++i) {
        Out->RangeMinQp[i] = qpMin[i];
        Out->RangeMaxQp[i] = qpMax[i];
        Out->RangeBpgOffset[i] = (uint8_t)((uint32_t)ofs[i] & 0x3Fu);
    }

    Out->RcBits = (uint32_t)rcBits;
    Out->OptcBytesPerPixelU3_28 = (uint32_t)optcBpp;
    return 1;
}

int Bc250DscPackPps(const BC250_DSC_PPS_CONFIG *Cfg, uint8_t OutPps[128])
{
    unsigned i;

    if (!Cfg || !OutPps) return 0;
    if (Cfg->DscVersionMajor != 1u || (Cfg->DscVersionMinor != 1u && Cfg->DscVersionMinor != 2u)) return 0;
    if (Cfg->PicWidth == 0u || Cfg->PicHeight == 0u || Cfg->SliceWidth == 0u || Cfg->SliceHeight == 0u) return 0;

    memset(OutPps, 0, 128u);

    // PPS0: dsc_version_major[7:4] | dsc_version_minor[3:0]
    OutPps[0] = (uint8_t)(((Cfg->DscVersionMajor & 0x0Fu) << 4) | (Cfg->DscVersionMinor & 0x0Fu));
    // PPS1..2: pps_identifier = 0, reserved = 0
    // PPS3: bits_per_component[7:4] | linebuf_depth[3:0]
    OutPps[3] = (uint8_t)(((Cfg->BitsPerComponent & 0x0Fu) << 4) | (Cfg->LineBufDepth & 0x0Fu));
    // PPS4: block_pred[5] | convert_rgb[4] | simple_422[3] | vbr[2] | bpp[9:8]
    OutPps[4] = (uint8_t)(((Cfg->BitsPerPixelX16 >> 8) & 0x03u) |
                          ((Cfg->VbrEnable & 0x01u) << 2) |
                          ((Cfg->Simple422 & 0x01u) << 3) |
                          ((Cfg->ConvertRgb & 0x01u) << 4) |
                          ((Cfg->BlockPredEnable & 0x01u) << 5));
    // PPS5: bpp[7:0]
    OutPps[5] = (uint8_t)(Cfg->BitsPerPixelX16 & 0xFFu);

    PutBe16(&OutPps[6],  Cfg->PicHeight);
    PutBe16(&OutPps[8],  Cfg->PicWidth);
    PutBe16(&OutPps[10], Cfg->SliceHeight);
    PutBe16(&OutPps[12], Cfg->SliceWidth);
    PutBe16(&OutPps[14], Cfg->SliceChunkSize);

    OutPps[16] = (uint8_t)((Cfg->InitialXmitDelay >> 8) & 0x03u);
    OutPps[17] = (uint8_t)(Cfg->InitialXmitDelay & 0xFFu);
    PutBe16(&OutPps[18], Cfg->InitialDecDelay);

    // PPS20 = 0
    OutPps[21] = (uint8_t)(Cfg->InitialScaleValue & 0x3Fu);
    PutBe16(&OutPps[22], Cfg->ScaleIncrementInterval);
    OutPps[24] = (uint8_t)((Cfg->ScaleDecrementInterval >> 8) & 0x0Fu);
    OutPps[25] = (uint8_t)(Cfg->ScaleDecrementInterval & 0xFFu);

    // PPS26 = 0
    OutPps[27] = (uint8_t)(Cfg->FirstLineBpgOffset & 0x1Fu);
    PutBe16(&OutPps[28], Cfg->NflBpgOffset);
    PutBe16(&OutPps[30], Cfg->SliceBpgOffset);
    PutBe16(&OutPps[32], Cfg->InitialOffset);
    PutBe16(&OutPps[34], Cfg->FinalOffset);

    OutPps[36] = (uint8_t)(Cfg->FlatnessMinQp & 0x1Fu);
    OutPps[37] = (uint8_t)(Cfg->FlatnessMaxQp & 0x1Fu);
    PutBe16(&OutPps[38], Cfg->RcModelSize);
    OutPps[40] = (uint8_t)(Cfg->RcEdgeFactor & 0x0Fu);
    OutPps[41] = (uint8_t)(Cfg->RcQuantIncrLimit0 & 0x1Fu);
    OutPps[42] = (uint8_t)(Cfg->RcQuantIncrLimit1 & 0x1Fu);
    OutPps[43] = (uint8_t)(((Cfg->RcTgtOffsetHigh & 0x0Fu) << 4) | (Cfg->RcTgtOffsetLow & 0x0Fu));

    for (i = 0u; i < 14u; ++i)
        OutPps[44u + i] = Cfg->RcBufThresh[i];

    for (i = 0u; i < 15u; ++i) {
        uint16_t word = (uint16_t)((((uint16_t)(Cfg->RangeMinQp[i] & 0x1Fu)) << 11) |
                                   (((uint16_t)(Cfg->RangeMaxQp[i] & 0x1Fu)) << 6) |
                                   ((uint16_t)(Cfg->RangeBpgOffset[i] & 0x3Fu)));
        PutBe16(&OutPps[58u + i * 2u], word);
    }

    OutPps[88] = (uint8_t)(((Cfg->Native420 & 0x01u) << 1) | (Cfg->Native422 & 0x01u));
    OutPps[89] = (uint8_t)(Cfg->SecondLineBpgOffset & 0x1Fu);
    PutBe16(&OutPps[90], Cfg->NslBpgOffset);
    PutBe16(&OutPps[92], Cfg->SecondLineOffsetAdj);
    // PPS94..PPS127 stay zero.
    return 1;
}

int Bc250DscBuildDpPpsSdp(const BC250_DSC_PPS_CONFIG *Cfg, BC250_DSC_PPS_SDP *Out)
{
    if (!Cfg || !Out) return 0;
    memset(Out, 0, sizeof(*Out));
    Out->Header[0] = 0x00u;
    Out->Header[1] = (uint8_t)DP_SDP_PPS;
    Out->Header[2] = (uint8_t)DP_SDP_PPS_HEADER_PAYLOAD_BYTES_MINUS_1;
    Out->Header[3] = 0x00u;
    if (!Bc250DscPackPps(Cfg, Out->Payload)) {
        memset(Out, 0, sizeof(*Out));
        return 0;
    }
    return 1;
}
