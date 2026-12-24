/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Pure DP 1.4a DSC 1.2a DPCD parser, HF-SCDS decoder capability builder, and AUX enable/FEC helpers.
// Follows Linux v7.3 drivers/gpu/drm/amd/display/dc/dsc/dc_dsc.c and drm_dp.h (MIT).
#include "bc250_dp_dsc.h"
#include "dpcd_constants.inc"
#include <string.h>

static uint32_t DecodePeakThroughputMps(unsigned Code)
{
    static const uint32_t table[16] = {
        0u, 340u, 400u, 450u, 500u, 550u, 600u, 650u,
        700u, 750u, 800u, 850u, 900u, 950u, 1000u, 170u
    };
    return Code < 16u ? table[Code] : 0u;
}

static uint32_t DecodeBranchThroughputMps(uint8_t Raw)
{
    if (Raw == 0u) return 0u;
    if (Raw == 1u) return 680u;
    return 600u + (uint32_t)Raw * 50u;
}

static unsigned DecodeLineBufBitDepth(uint8_t Raw)
{
    unsigned code = (unsigned)(Raw & DP_DSC_LINE_BUF_BIT_DEPTH_MASK);
    if (code <= 7u) return 9u + code;
    if (code == DP_DSC_LINE_BUF_BIT_DEPTH_8) return 8u;
    return 0u;
}

static unsigned DecodeBppIncrementDiv(uint8_t Raw)
{
    switch (Raw & DP_DSC_BITS_PER_PIXEL_MASK) {
    case DP_DSC_BITS_PER_PIXEL_1_16: return 16u;
    case DP_DSC_BITS_PER_PIXEL_1_8:  return 8u;
    case DP_DSC_BITS_PER_PIXEL_1_4:  return 4u;
    case DP_DSC_BITS_PER_PIXEL_1_2:  return 2u;
    case DP_DSC_BITS_PER_PIXEL_1_1:  return 1u;
    default: return 0u;
    }
}

static uint32_t DecodeSliceMask(uint8_t Cap1, uint8_t Cap2)
{
    uint32_t mask = 0u;
    if (Cap1 & DP_DSC_1_PER_DP_DSC_SINK)  mask |= BC250_DSC_SLICE_BIT(1u);
    if (Cap1 & DP_DSC_2_PER_DP_DSC_SINK)  mask |= BC250_DSC_SLICE_BIT(2u);
    if (Cap1 & DP_DSC_4_PER_DP_DSC_SINK)  mask |= BC250_DSC_SLICE_BIT(4u);
    if (Cap1 & DP_DSC_6_PER_DP_DSC_SINK)  mask |= BC250_DSC_SLICE_BIT(6u);
    if (Cap1 & DP_DSC_8_PER_DP_DSC_SINK)  mask |= BC250_DSC_SLICE_BIT(8u);
    if (Cap1 & DP_DSC_10_PER_DP_DSC_SINK) mask |= BC250_DSC_SLICE_BIT(10u);
    if (Cap1 & DP_DSC_12_PER_DP_DSC_SINK) mask |= BC250_DSC_SLICE_BIT(12u);
    if (Cap2 & DP_DSC_16_PER_DP_DSC_SINK) mask |= BC250_DSC_SLICE_BIT(16u);
    if (Cap2 & DP_DSC_20_PER_DP_DSC_SINK) mask |= BC250_DSC_SLICE_BIT(20u);
    if (Cap2 & DP_DSC_24_PER_DP_DSC_SINK) mask |= BC250_DSC_SLICE_BIT(24u);
    return mask;
}

static void ParseBranchCaps(const uint8_t *Branch3, BC250_DP_DSC_CAPS *Out)
{
    if (!Branch3) return;
    Out->BranchOverallThroughput0Mps = DecodeBranchThroughputMps(Branch3[0]);
    Out->BranchOverallThroughput1Mps = DecodeBranchThroughputMps(Branch3[1]);
    if (Branch3[2] != 0u) {
        uint32_t w = (uint32_t)Branch3[2] * (uint32_t)DP_DSC_SLICE_WIDTH_MULTIPLIER;
        if (w >= 5120u) Out->BranchMaxLineWidth = w;
    }
}

int Bc250DpDscParseDpcd(const uint8_t Basic[16], const uint8_t *Branch3, BC250_DP_DSC_CAPS *Out)
{
    unsigned support, verMajor, verMinor, lbDepth, bppDiv;
    uint32_t blkSize, sliceMask, tp0, tp1, maxSliceW;

    if (!Out) return 0;
    memset(Out, 0, sizeof(*Out));
    if (!Basic) return 0;

    support = Basic[DP_DSC_SUPPORT - DP_DSC_SUPPORT];
    Out->DecompressionSupported = (support & DP_DSC_DECOMPRESSION_IS_SUPPORTED) ? 1u : 0u;
    Out->PassthroughSupported   = (support & DP_DSC_PASSTHROUGH_IS_SUPPORTED) ? 1u : 0u;
    Out->DynamicPpsCompToComp   = (support & DP_DSC_DYNAMIC_PPS_UPDATE_SUPPORT_COMP_TO_COMP) ? 1u : 0u;
    Out->DynamicPpsUncompToComp = (support & DP_DSC_DYNAMIC_PPS_UPDATE_SUPPORT_UNCOMP_TO_COMP) ? 1u : 0u;

    if (!Out->DecompressionSupported && !Out->PassthroughSupported) {
        memset(Out, 0, sizeof(*Out));
        return 0;
    }

    ParseBranchCaps(Branch3, Out);

    // A passthrough-only branch (such as a DP->HDMI 2.1 PCON) may not advertise local
    // decompression parameters in 0x061..0x06F; its downstream HDMI sink EDID HF-SCDS
    // supplies decoder capabilities instead.
    if (!Out->DecompressionSupported) {
        Out->Valid = 1u;
        return 1;
    }

    verMajor = (unsigned)((Basic[DP_DSC_REV - DP_DSC_SUPPORT] & DP_DSC_MAJOR_MASK) >> DP_DSC_MAJOR_SHIFT);
    verMinor = (unsigned)((Basic[DP_DSC_REV - DP_DSC_SUPPORT] & DP_DSC_MINOR_MASK) >> DP_DSC_MINOR_SHIFT);
    if (verMajor != 1u || (verMinor != 1u && verMinor != 2u)) {
        memset(Out, 0, sizeof(*Out));
        return 0;
    }

    lbDepth = DecodeLineBufBitDepth(Basic[DP_DSC_LINE_BUF_BIT_DEPTH - DP_DSC_SUPPORT]);
    if (!lbDepth || (verMinor == 1u && lbDepth > 13u)) {
        memset(Out, 0, sizeof(*Out));
        return 0;
    }

    bppDiv = DecodeBppIncrementDiv(Basic[DP_DSC_BITS_PER_PIXEL_INC - DP_DSC_SUPPORT]);
    if (!bppDiv) {
        memset(Out, 0, sizeof(*Out));
        return 0;
    }

    sliceMask = DecodeSliceMask(
        Basic[DP_DSC_SLICE_CAP_1 - DP_DSC_SUPPORT],
        Basic[DP_DSC_SLICE_CAP_2 - DP_DSC_SUPPORT]);
    if (!sliceMask) {
        memset(Out, 0, sizeof(*Out));
        return 0;
    }

    maxSliceW = (uint32_t)Basic[DP_DSC_MAX_SLICE_WIDTH - DP_DSC_SUPPORT] * (uint32_t)DP_DSC_SLICE_WIDTH_MULTIPLIER;
    if (maxSliceW < (uint32_t)DP_DSC_MIN_SLICE_WIDTH_VALUE) {
        memset(Out, 0, sizeof(*Out));
        return 0;
    }

    switch (Basic[DP_DSC_RC_BUF_BLK_SIZE - DP_DSC_SUPPORT] & 0x03u) {
    case DP_DSC_RC_BUF_BLK_SIZE_1:  blkSize = 1024u;  break;
    case DP_DSC_RC_BUF_BLK_SIZE_4:  blkSize = 4096u;  break;
    case DP_DSC_RC_BUF_BLK_SIZE_16: blkSize = 16384u; break;
    default:                        blkSize = 65536u; break;
    }

    tp0 = DecodePeakThroughputMps(
        (unsigned)((Basic[DP_DSC_PEAK_THROUGHPUT - DP_DSC_SUPPORT] & DP_DSC_THROUGHPUT_MODE_0_MASK) >>
                   DP_DSC_THROUGHPUT_MODE_0_SHIFT));
    if (tp0 > 0u) {
        // DP 1.4a granular delta in DPCD 0x062[7:3] (* 2 MP/s) applies only to non-zero Mode 0.
        tp0 += ((uint32_t)(Basic[DP_DSC_RC_BUF_BLK_SIZE - DP_DSC_SUPPORT] >> 3) & 0x1Fu) * 2u;
    }
    tp1 = DecodePeakThroughputMps(
        (unsigned)((Basic[DP_DSC_PEAK_THROUGHPUT - DP_DSC_SUPPORT] & DP_DSC_THROUGHPUT_MODE_1_MASK) >>
                   DP_DSC_THROUGHPUT_MODE_1_SHIFT));

    if (tp0 == 0u && tp1 == 0u) {
        memset(Out, 0, sizeof(*Out));
        return 0;
    }

    Out->VersionMajor = verMajor;
    Out->VersionMinor = verMinor;
    Out->RcBufferBytes = ((uint32_t)Basic[DP_DSC_RC_BUF_SIZE - DP_DSC_SUPPORT] + 1u) * blkSize;
    Out->SliceCountMask = sliceMask;
    Out->LineBufBitDepth = lbDepth;
    Out->BlockPredSupported = (Basic[DP_DSC_BLK_PREDICTION_SUPPORT - DP_DSC_SUPPORT] &
                               DP_DSC_BLK_PREDICTION_IS_SUPPORTED) ? 1u : 0u;
    Out->RgbColorConvBypass = (Basic[DP_DSC_BLK_PREDICTION_SUPPORT - DP_DSC_SUPPORT] &
                               DP_DSC_RGB_COLOR_CONV_BYPASS_SUPPORT) ? 1u : 0u;
    Out->EdpMaxBppX16 = (uint16_t)((uint16_t)Basic[DP_DSC_MAX_BITS_PER_PIXEL_LOW - DP_DSC_SUPPORT] |
        (((uint16_t)Basic[DP_DSC_MAX_BITS_PER_PIXEL_HI - DP_DSC_SUPPORT] &
          (uint16_t)DP_DSC_MAX_BITS_PER_PIXEL_HI_MASK) << 8));
    Out->ColorFormats = (uint8_t)(Basic[DP_DSC_DEC_COLOR_FORMAT_CAP - DP_DSC_SUPPORT] & 0x1Fu);
    Out->ColorDepths  = (uint8_t)(Basic[DP_DSC_DEC_COLOR_DEPTH_CAP - DP_DSC_SUPPORT] &
        (DP_DSC_8_BPC | DP_DSC_10_BPC | DP_DSC_12_BPC));
    Out->ThroughputMode0Mps = tp0;
    Out->ThroughputMode1Mps = tp1;
    Out->MaxSliceWidth = maxSliceW;
    Out->BppIncrementDiv = bppDiv;
    Out->Valid = 1u;
    return 1;
}

int Bc250DpDscCapsFromHfScds(const BC250_EDID_INFO *Info, const uint8_t *Branch3, BC250_DP_DSC_CAPS *Out)
{
    uint32_t sliceMask = 0u;
    uint32_t perSliceMps = 340u;

    if (!Out) return 0;
    memset(Out, 0, sizeof(*Out));
    if (!Info || !Info->HasHfVsdb || !Info->HfDsc1p2 || !Info->HfDscMaxSlices) return 0;

    // HDMI 2.1a Table 10-7 DSC_Max_Slices encoding (matches Linux drm_edid.c, codes 1..7).
    switch (Info->HfDscMaxSlices) {
    case 1u:
        sliceMask = BC250_DSC_SLICE_BIT(1u);
        perSliceMps = 340u;
        break;
    case 2u:
        sliceMask = BC250_DSC_SLICE_BIT(1u) | BC250_DSC_SLICE_BIT(2u);
        perSliceMps = 340u;
        break;
    case 3u:
        sliceMask = BC250_DSC_SLICE_BIT(1u) | BC250_DSC_SLICE_BIT(2u) | BC250_DSC_SLICE_BIT(4u);
        perSliceMps = 340u;
        break;
    case 4u:
        sliceMask = BC250_DSC_SLICE_BIT(1u) | BC250_DSC_SLICE_BIT(2u) | BC250_DSC_SLICE_BIT(4u) |
                    BC250_DSC_SLICE_BIT(8u);
        perSliceMps = 340u;
        break;
    case 5u:
        sliceMask = BC250_DSC_SLICE_BIT(1u) | BC250_DSC_SLICE_BIT(2u) | BC250_DSC_SLICE_BIT(4u) |
                    BC250_DSC_SLICE_BIT(8u);
        perSliceMps = 400u;
        break;
    case 6u:
        sliceMask = BC250_DSC_SLICE_BIT(1u) | BC250_DSC_SLICE_BIT(2u) | BC250_DSC_SLICE_BIT(4u) |
                    BC250_DSC_SLICE_BIT(8u) | BC250_DSC_SLICE_BIT(12u);
        perSliceMps = 400u;
        break;
    case 7u:
        sliceMask = BC250_DSC_SLICE_BIT(1u) | BC250_DSC_SLICE_BIT(2u) | BC250_DSC_SLICE_BIT(4u) |
                    BC250_DSC_SLICE_BIT(8u) | BC250_DSC_SLICE_BIT(12u) | BC250_DSC_SLICE_BIT(16u);
        perSliceMps = 400u;
        break;
    default:
        return 0;
    }

    Out->Valid = 1u;
    Out->DecompressionSupported = 1u;
    Out->VersionMajor = 1u;
    Out->VersionMinor = 2u;
    Out->RcBufferBytes = 16384u;
    Out->SliceCountMask = sliceMask;
    Out->LineBufBitDepth = 13u;
    Out->BlockPredSupported = 1u;
    Out->ColorFormats = BC250_DSC_FMT_RGB |
        ((Info->CtaSupportFlags & BC250_EDID_CTA_YCBCR444) ? BC250_DSC_FMT_YCBCR444 : 0u) |
        ((Info->CtaSupportFlags & BC250_EDID_CTA_YCBCR422) ? BC250_DSC_FMT_NATIVE_422 : 0u) |
        (Info->HfDscNative420 ? BC250_DSC_FMT_NATIVE_420 : 0u);
    Out->ColorDepths = BC250_DSC_DEPTH_8BPC |
        (Info->HfDscMaxBpc >= 10u ? BC250_DSC_DEPTH_10BPC : 0u) |
        (Info->HfDscMaxBpc >= 12u ? BC250_DSC_DEPTH_12BPC : 0u);
    Out->ThroughputMode0Mps = perSliceMps;
    Out->ThroughputMode1Mps = perSliceMps * 2u; // Native 4:2:2 / 4:2:0 processes 2 pixels per clock
    Out->MaxSliceWidth = 2720u; // HDMI 2.1 Section 7.7.1 max slice width
    Out->BppIncrementDiv = Info->HfDscAllBpp ? 16u : 1u;
    Out->MaxTotalChunkBytes = (uint32_t)Info->HfDscTotalChunkBytes;
    ParseBranchCaps(Branch3, Out);
    return 1;
}

enum BC250_DP_DSC_STATUS Bc250DpDscSetRxEnable(const BC250_DP_DSC_IO *Io, unsigned RxMode)
{
    uint8_t val;

    if (!Io || !Io->Write) return BC250_DP_DSC_ARGUMENT;
    switch (RxMode) {
    case BC250_DP_DSC_RX_DISABLE:     val = 0x00u; break;
    case BC250_DP_DSC_RX_DECOMPRESS:  val = (uint8_t)DP_DECOMPRESSION_EN; break;
    case BC250_DP_DSC_RX_PASSTHROUGH: val = (uint8_t)DP_DSC_PASSTHROUGH_EN; break;
    default: return BC250_DP_DSC_ARGUMENT;
    }
    if (Io->Current && !Io->Current(Io->Context)) return BC250_DP_DSC_CANCELLED;
    if (Io->Write(Io->Context, DP_DSC_ENABLE, &val, 1u) != 0)
        return (Io->Current && !Io->Current(Io->Context)) ? BC250_DP_DSC_CANCELLED : BC250_DP_DSC_IO_ERROR;
    return BC250_DP_DSC_OK;
}

enum BC250_DP_DSC_STATUS Bc250DpFecSetReady(const BC250_DP_DSC_IO *Io, int Ready)
{
    uint8_t cur = 0u, next;

    if (!Io || !Io->Read || !Io->Write) return BC250_DP_DSC_ARGUMENT;
    if (Io->Current && !Io->Current(Io->Context)) return BC250_DP_DSC_CANCELLED;
    if (Io->Read(Io->Context, DP_FEC_CONFIGURATION, &cur, 1u) != 0)
        return (Io->Current && !Io->Current(Io->Context)) ? BC250_DP_DSC_CANCELLED : BC250_DP_DSC_IO_ERROR;

    next = Ready ? (uint8_t)(cur | DP_FEC_READY) : (uint8_t)(cur & (uint8_t)~DP_FEC_READY);
    if (next == cur) return BC250_DP_DSC_OK;
    if (Io->Current && !Io->Current(Io->Context)) return BC250_DP_DSC_CANCELLED;
    if (Io->Write(Io->Context, DP_FEC_CONFIGURATION, &next, 1u) != 0)
        return (Io->Current && !Io->Current(Io->Context)) ? BC250_DP_DSC_CANCELLED : BC250_DP_DSC_IO_ERROR;
    return BC250_DP_DSC_OK;
}
