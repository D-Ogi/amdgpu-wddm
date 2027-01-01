// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "slice_header.h"

namespace bc250::h264dec {
namespace {

bool ParseModifications(BitReader &r, SliceHeader &h, unsigned list) {
    h.modificationFlag[list] = r.Flag();
    h.modificationCount[list] = 0;
    if (!h.modificationFlag[list]) return true;
    for (;;) {
        const uint32_t idc = r.Ue();
        if (r.Error() || idc > 3) return false;
        if (idc == 3) return true;
        // Clause 7.4.3.1: at most num_ref_idx_lX_active_minus1 + 1 operations before the end code.
        if (h.modificationCount[list] >= h.numRefIdxActive[list] || h.modificationCount[list] >= 32) return false;
        auto &m = h.modifications[list][h.modificationCount[list]++];
        m.idc = static_cast<uint8_t>(idc);
        m.value = r.Ue();
    }
}

bool ParseWeights(BitReader &r, const PictureParams &pp, SliceHeader &h) {
    h.hasWeightTable = true;
    const uint32_t lumaDenom = r.Ue();
    const bool chroma = pp.chromaFormatIdc != 0;
    const uint32_t chromaDenom = chroma ? r.Ue() : 0u;
    if (r.Error() || lumaDenom > 7u || chromaDenom > 7u) return false;
    h.lumaLog2WeightDenom = static_cast<uint8_t>(lumaDenom);
    h.chromaLog2WeightDenom = static_cast<uint8_t>(chromaDenom);
    for (unsigned list = 0; list < (h.IsB() ? 2u : 1u); ++list) {
        for (unsigned i = 0; i < h.numRefIdxActive[list]; ++i) {
            auto &w = h.weights[list][i];
            // Clause 7.4.3.2: an absent weight is 2^denom and an absent offset is 0.
            w.lumaWeight = static_cast<int16_t>(1 << h.lumaLog2WeightDenom);
            w.lumaOffset = 0;
            w.chromaWeight[0] = w.chromaWeight[1] = static_cast<int16_t>(1 << h.chromaLog2WeightDenom);
            w.chromaOffset[0] = w.chromaOffset[1] = 0;
            w.lumaFlag = r.Flag();
            if (w.lumaFlag) {
                const int32_t lw = r.Se(), lo = r.Se();
                if (lw < -128 || lw > 127 || lo < -128 || lo > 127) return false;
                w.lumaWeight = static_cast<int16_t>(lw);
                w.lumaOffset = static_cast<int16_t>(lo);
            }
            w.chromaFlag = false;
            if (chroma) {
                w.chromaFlag = r.Flag();
                if (w.chromaFlag) {
                    for (unsigned j = 0; j < 2; ++j) {
                        const int32_t cw = r.Se(), co = r.Se();
                        if (cw < -128 || cw > 127 || co < -128 || co > 127) return false;
                        w.chromaWeight[j] = static_cast<int16_t>(cw);
                        w.chromaOffset[j] = static_cast<int16_t>(co);
                    }
                }
            }
        }
    }
    return !r.Error();
}

bool ParseMarking(BitReader &r, SliceHeader &h) {
    if (h.idr) {
        h.noOutputOfPriorPics = r.Flag();
        h.longTermReference = r.Flag();
        return !r.Error();
    }
    h.adaptiveRefPicMarking = r.Flag();
    h.mmcoCount = 0;
    if (!h.adaptiveRefPicMarking) return true;
    for (;;) {
        const uint32_t op = r.Ue();
        if (r.Error() || op > 6) return false;
        if (op == 0) return true;
        if (h.mmcoCount >= 66) return false;
        MemoryManagementOp m{};
        m.op = static_cast<uint8_t>(op);
        if (op == 1 || op == 3) m.differenceOfPicNumsMinus1 = r.Ue();
        if (op == 2) m.longTermPicNum = r.Ue();
        if (op == 3 || op == 6) m.longTermFrameIdx = r.Ue();
        if (op == 4) m.maxLongTermFrameIdxPlus1 = r.Ue();
        h.mmco[h.mmcoCount++] = m;
    }
}

} // namespace

SliceStatus ParseSliceHeader(BitReader &r, uint8_t nalUnitType, uint8_t nalRefIdc, const PictureParams &pp,
                             SliceHeader &h) {
    h = SliceHeader{};
    if (!pp.ValidReferenceCounts() || !ValidLog2Limits(pp)) return SliceStatus::syntax_error;
    h.nalUnitType = nalUnitType;
    h.nalRefIdc = nalRefIdc;
    h.idr = nalUnitType == 5;
    if (nalUnitType != 1 && nalUnitType != 5) return SliceStatus::unsupported; // partitions (2..4) are Extended only
    h.firstMbInSlice = r.Ue();
    const uint32_t sliceType = r.Ue();
    if (sliceType > 9) return SliceStatus::syntax_error;
    h.sliceType = static_cast<uint8_t>(sliceType % 5);
    h.ppsId = r.Ue();
    if (pp.chromaFormatIdc == 3) return SliceStatus::unsupported; // separate_colour_plane_flag is not in DXVA
    h.frameNum = r.Bits(pp.log2MaxFrameNum);
    if (!pp.frameMbsOnly) {
        h.fieldPic = r.Flag();
        if (h.fieldPic) h.bottomField = r.Flag();
    }
    if (h.idr) h.idrPicId = r.Ue();
    if (pp.picOrderCntType == 0) {
        h.pocLsb = r.Bits(pp.log2MaxPocLsb);
        if (pp.bottomFieldPicOrderInFramePresent && !h.fieldPic) h.deltaPocBottom = r.Se();
    }
    if (pp.picOrderCntType == 1 && !pp.deltaPicOrderAlwaysZero) {
        h.deltaPoc[0] = r.Se();
        if (pp.bottomFieldPicOrderInFramePresent && !h.fieldPic) h.deltaPoc[1] = r.Se();
    }
    if (pp.redundantPicCntPresent) h.redundantPicCnt = r.Ue();
    if (h.IsB()) h.directSpatialMvPred = r.Flag();
    h.numRefIdxActive[0] = static_cast<uint8_t>(pp.numRefIdxL0DefaultMinus1 + 1);
    h.numRefIdxActive[1] = static_cast<uint8_t>(pp.numRefIdxL1DefaultMinus1 + 1);
    if (h.IsP() || h.IsB()) {
        if (r.Flag()) { // num_ref_idx_active_override_flag
            const uint32_t l0 = r.Ue();
            const uint32_t l1 = h.IsB() ? r.Ue() : 0;
            // Clause 7.4.3: at most 15 for a frame and 31 for a field.
            const uint32_t limit = h.fieldPic ? 31u : 15u;
            if (l0 > limit || l1 > limit) return SliceStatus::syntax_error;
            h.numRefIdxActive[0] = static_cast<uint8_t>(l0 + 1);
            if (h.IsB()) h.numRefIdxActive[1] = static_cast<uint8_t>(l1 + 1);
        }
    }
    if (!h.IsB()) h.numRefIdxActive[1] = 0;
    if (h.IsI()) h.numRefIdxActive[0] = 0;
    // Clause 7.3.3.1: ref_pic_list_modification(). Types 20 and 21 use the MVC form, which is refused above.
    if (!h.IsI()) {
        if (!ParseModifications(r, h, 0)) return SliceStatus::syntax_error;
        if (h.IsB() && !ParseModifications(r, h, 1)) return SliceStatus::syntax_error;
    }
    if ((pp.weightedPred && h.IsP()) || (pp.weightedBipredIdc == 1 && h.IsB())) {
        if (!ParseWeights(r, pp, h)) return SliceStatus::syntax_error;
    }
    if (nalRefIdc != 0 && !ParseMarking(r, h)) return SliceStatus::syntax_error;
    if (pp.entropyCodingMode && !h.IsI()) {
        h.cabacInitIdc = r.Ue();
        if (h.cabacInitIdc > 2) return SliceStatus::syntax_error;
    }
    h.sliceQpDelta = r.Se();
    const int64_t qp = h.SliceQp(pp);
    if (qp < 0 || qp > 51) return SliceStatus::syntax_error;
    if (h.sliceType == kSliceSP || h.sliceType == kSliceSI) {
        if (h.sliceType == kSliceSP) h.spForSwitch = r.Flag();
        h.sliceQsDelta = r.Se();
    }
    if (pp.deblockingFilterControlPresent) {
        h.disableDeblockingFilterIdc = r.Ue();
        if (h.disableDeblockingFilterIdc > 2) return SliceStatus::syntax_error;
        if (h.disableDeblockingFilterIdc != 1) {
            h.sliceAlphaC0OffsetDiv2 = r.Se();
            h.sliceBetaOffsetDiv2 = r.Se();
            if (h.sliceAlphaC0OffsetDiv2 < -6 || h.sliceAlphaC0OffsetDiv2 > 6 ||
                h.sliceBetaOffsetDiv2 < -6 || h.sliceBetaOffsetDiv2 > 6)
                return SliceStatus::syntax_error;
        }
    }
    // slice_group_change_cycle exists only with FMO, which the decoder refuses before it parses a slice.
    if (pp.numSliceGroupsMinus1 > 0) return SliceStatus::unsupported;
    h.dataBitOffset = r.Position();
    if (r.Error()) return SliceStatus::syntax_error;
    if (h.firstMbInSlice >= pp.MbCount()) return SliceStatus::syntax_error;
    return SliceStatus::ok;
}

} // namespace bc250::h264dec
