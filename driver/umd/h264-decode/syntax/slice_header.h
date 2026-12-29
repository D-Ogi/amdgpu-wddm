/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The slice header of clause 7.3.3, parsed with the SPS and PPS fields of PictureParams.
#pragma once
#include "bitreader.h"
#include "params.h"
#include <stdint.h>

namespace bc250::h264dec {

enum SliceType : uint8_t { kSliceP = 0, kSliceB = 1, kSliceI = 2, kSliceSP = 3, kSliceSI = 4 };

struct RefListModification {
    uint8_t idc;      // modification_of_pic_nums_idc: 0, 1 (short term), 2 (long term)
    uint32_t value;   // abs_diff_pic_num_minus1 or long_term_pic_num
};

struct MemoryManagementOp {
    uint8_t op; // memory_management_control_operation 1..6
    uint32_t differenceOfPicNumsMinus1;
    uint32_t longTermPicNum;
    uint32_t longTermFrameIdx;
    uint32_t maxLongTermFrameIdxPlus1;
};

struct WeightEntry {
    int16_t lumaWeight, lumaOffset;
    int16_t chromaWeight[2], chromaOffset[2];
    bool lumaFlag, chromaFlag;
};

struct SliceHeader {
    uint8_t nalUnitType = 0;
    uint8_t nalRefIdc = 0;
    bool idr = false;
    uint32_t firstMbInSlice = 0;
    uint8_t sliceType = kSliceI; // modulo 5
    uint32_t ppsId = 0;
    uint32_t frameNum = 0;
    bool fieldPic = false;
    bool bottomField = false;
    uint32_t idrPicId = 0;
    uint32_t pocLsb = 0;
    int32_t deltaPocBottom = 0;
    int32_t deltaPoc[2] = {0, 0};
    uint32_t redundantPicCnt = 0;
    bool directSpatialMvPred = false;
    uint8_t numRefIdxActive[2] = {0, 0}; // num_ref_idx_lX_active_minus1 + 1
    bool modificationFlag[2] = {false, false};
    uint8_t modificationCount[2] = {0, 0};
    RefListModification modifications[2][33];
    uint8_t lumaLog2WeightDenom = 0;
    uint8_t chromaLog2WeightDenom = 0;
    bool hasWeightTable = false;
    WeightEntry weights[2][32];
    bool noOutputOfPriorPics = false;
    bool longTermReference = false;
    bool adaptiveRefPicMarking = false;
    uint8_t mmcoCount = 0;
    MemoryManagementOp mmco[66];
    uint32_t cabacInitIdc = 0;
    int32_t sliceQpDelta = 0;
    bool spForSwitch = false;
    int32_t sliceQsDelta = 0;
    uint32_t disableDeblockingFilterIdc = 0;
    int32_t sliceAlphaC0OffsetDiv2 = 0;
    int32_t sliceBetaOffsetDiv2 = 0;
    uint32_t sliceGroupChangeCycle = 0;
    // The bit position of slice_data() in the RBSP. CABAC aligns from here (clause 7.3.4).
    size_t dataBitOffset = 0;

    bool IsB() const { return sliceType == kSliceB; }
    bool IsP() const { return sliceType == kSliceP || sliceType == kSliceSP; }
    bool IsI() const { return sliceType == kSliceI || sliceType == kSliceSI; }
    int64_t SliceQp(const PictureParams &pp) const { return int64_t(26) + pp.picInitQpMinus26 + sliceQpDelta; }
};

enum class SliceStatus { ok, syntax_error, unsupported };

// Parses the header from `r`, positioned after the NAL unit header byte. `pp` gives the SPS and PPS fields.
SliceStatus ParseSliceHeader(BitReader &r, uint8_t nalUnitType, uint8_t nalRefIdc, const PictureParams &pp,
                             SliceHeader &h);

} // namespace bc250::h264dec
