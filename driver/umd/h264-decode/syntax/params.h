/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The input of the decoder for one picture: what DXVA_PicParams_H264 and DXVA_Qmatrix_H264 carry
// (dxva.h of SDK 10.0.26100.0, lines 716-805), in this library's own type. The DDI glue converts the
// DXVA structures. The host test fills the same type from parsed SPS and PPS units.
#pragma once
#include <stdint.h>

namespace bc250::h264dec {

constexpr unsigned kMaxRefFrames = 16;
constexpr uint8_t kNoSurface = 0x7F; // DXVA marks an unused DPB entry with bPicEntry 0xFF (Index7Bits 127)

struct RefFrame {
    uint8_t surface = kNoSurface; // Index7Bits: the output array slice that holds the picture
    bool longTerm = false;        // AssociatedFlag of RefFrameList
    bool usedTop = false;         // UsedForReferenceFlags, bit 2i
    bool usedBottom = false;      // UsedForReferenceFlags, bit 2i+1
    bool nonExisting = false;     // NonExistingFrameFlags, bit i
    uint16_t frameNum = 0;        // FrameNumList: FrameNum, or LongTermFrameIdx for a long-term picture
    int32_t poc[2] = {0, 0};      // FieldOrderCntList: top and bottom
    bool Valid() const { return surface != kNoSurface && (usedTop || usedBottom); }
};

struct PictureParams {
    uint16_t widthMbs = 0;  // wFrameWidthInMbsMinus1 + 1
    uint16_t heightMbs = 0; // wFrameHeightInMbsMinus1 + 1 (in frame macroblocks)
    uint8_t currSurface = kNoSurface;
    bool currBottomField = false;
    uint8_t numRefFrames = 0;

    bool fieldPic = false;
    bool mbaff = false;
    bool residualColourTransform = false;
    bool spForSwitch = false;
    uint8_t chromaFormatIdc = 1;
    bool refPic = false; // RefPicFlag: nal_ref_idc != 0
    bool constrainedIntraPred = false;
    bool weightedPred = false;
    uint8_t weightedBipredIdc = 0;
    bool frameMbsOnly = true;
    bool transform8x8Mode = false;
    bool intraPic = false;
    uint8_t bitDepthLuma = 8;
    uint8_t bitDepthChroma = 8;

    RefFrame refs[kMaxRefFrames];
    int32_t currPoc[2] = {0, 0};

    int8_t picInitQsMinus26 = 0;
    int8_t chromaQpIndexOffset = 0;
    int8_t secondChromaQpIndexOffset = 0;
    int8_t picInitQpMinus26 = 0;
    uint8_t numRefIdxL0DefaultMinus1 = 0;
    uint8_t numRefIdxL1DefaultMinus1 = 0;

    uint16_t frameNum = 0;
    uint8_t log2MaxFrameNum = 4;
    uint8_t picOrderCntType = 0;
    uint8_t log2MaxPocLsb = 4;
    bool deltaPicOrderAlwaysZero = false;
    bool direct8x8Inference = false;
    bool entropyCodingMode = false; // CABAC
    bool bottomFieldPicOrderInFramePresent = false; // pic_order_present_flag
    uint8_t numSliceGroupsMinus1 = 0;
    bool deblockingFilterControlPresent = false;
    bool redundantPicCntPresent = false;

    // Clause 7.4.2.2. Both lists have room for 32 entries.
    bool ValidReferenceCounts() const {
        return numRefIdxL0DefaultMinus1 <= 31 && numRefIdxL1DefaultMinus1 <= 31;
    }
    // Clause 7.4.2.1.1: log2_max_frame_num_minus4 and log2_max_pic_order_cnt_lsb_minus4 are in 0..12.
    bool ValidLog2Limits() const {
        return log2MaxFrameNum >= 4 && log2MaxFrameNum <= 16 &&
               log2MaxPocLsb >= 4 && log2MaxPocLsb <= 16;
    }
    uint32_t MbCount() const { return uint32_t(widthMbs) * heightMbs; }
};

inline bool ValidLog2Limits(const PictureParams &pp) { return pp.ValidLog2Limits(); }

// DXVA_Qmatrix_H264. Index 0..2 are intra Y, Cb, Cr and 3..5 inter Y, Cb, Cr for 4x4. 8x8 index 0 is
// intra Y and 1 inter Y. The entries are in the zig-zag order of the scaling_list() syntax (clause 7.3.2.1.1.1).
struct ScalingLists {
    uint8_t list4x4[6][16];
    uint8_t list8x8[2][64];
    static ScalingLists Flat() {
        ScalingLists s{};
        for (auto &l : s.list4x4) for (auto &v : l) v = 16;
        for (auto &l : s.list8x8) for (auto &v : l) v = 16;
        return s;
    }
};

// One slice NAL unit of the picture, as DXVA_Slice_H264_Short gives it: the bytes start at the NAL unit
// header, after the start code.
struct SliceNal {
    const uint8_t *data = nullptr;
    uint32_t size = 0;
};

} // namespace bc250::h264dec
