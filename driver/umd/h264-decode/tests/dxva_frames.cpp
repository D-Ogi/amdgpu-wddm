// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dxva_frames.h"
#include <cstring>

namespace bc250::h264dec::tests {

namespace {
DXVA_PicEntry_H264 Entry(uint8_t surface, bool flag) {
    DXVA_PicEntry_H264 e{};
    if (surface == kNoSurface) {
        e.bPicEntry = 0xFF; // an unused entry (DXVA specification, H.264 section)
        return e;
    }
    e.Index7Bits = surface & 0x7Fu;
    e.AssociatedFlag = flag ? 1 : 0;
    return e;
}
} // namespace

void MakeDxvaFrame(const PictureParams &p, const ScalingLists &scaling, const SliceNal *slices, size_t count,
                   uint32_t statusReport, DxvaFrame &out) {
    out = DxvaFrame{};
    DXVA_PicParams_H264 &o = out.pp;
    o.wFrameWidthInMbsMinus1 = USHORT(p.widthMbs - 1u);
    o.wFrameHeightInMbsMinus1 = USHORT(p.heightMbs - 1u);
    o.CurrPic = Entry(p.currSurface, p.currBottomField);
    o.num_ref_frames = p.numRefFrames;
    o.field_pic_flag = p.fieldPic;
    o.MbaffFrameFlag = p.mbaff;
    o.residual_colour_transform_flag = p.residualColourTransform;
    o.sp_for_switch_flag = p.spForSwitch;
    o.chroma_format_idc = p.chromaFormatIdc & 3u;
    o.RefPicFlag = p.refPic;
    o.constrained_intra_pred_flag = p.constrainedIntraPred;
    o.weighted_pred_flag = p.weightedPred;
    o.weighted_bipred_idc = p.weightedBipredIdc & 3u;
    o.frame_mbs_only_flag = p.frameMbsOnly;
    o.transform_8x8_mode_flag = p.transform8x8Mode;
    o.IntraPicFlag = p.intraPic;
    o.bit_depth_luma_minus8 = UCHAR(p.bitDepthLuma - 8u);
    o.bit_depth_chroma_minus8 = UCHAR(p.bitDepthChroma - 8u);
    // Both are 0 in nothing an application sends: FFmpeg counts the status reports from 1 and says that the
    // parsing fields follow. A hardware decoder of the development PC refuses the frame without them.
    o.StatusReportFeedbackNumber = statusReport;
    o.ContinuationFlag = 1;
    for (unsigned i = 0; i < kMaxRefFrames; ++i) {
        const RefFrame &r = p.refs[i];
        o.RefFrameList[i] = Entry(r.surface, r.longTerm);
        o.UsedForReferenceFlags |= (r.usedTop ? 1u : 0u) << (2u * i);
        o.UsedForReferenceFlags |= (r.usedBottom ? 1u : 0u) << (2u * i + 1u);
        o.NonExistingFrameFlags = USHORT(o.NonExistingFrameFlags | ((r.nonExisting ? 1u : 0u) << i));
        o.FrameNumList[i] = r.frameNum;
        o.FieldOrderCntList[i][0] = r.poc[0];
        o.FieldOrderCntList[i][1] = r.poc[1];
    }
    o.CurrFieldOrderCnt[0] = p.currPoc[0];
    o.CurrFieldOrderCnt[1] = p.currPoc[1];
    o.pic_init_qs_minus26 = p.picInitQsMinus26;
    o.chroma_qp_index_offset = p.chromaQpIndexOffset;
    o.second_chroma_qp_index_offset = p.secondChromaQpIndexOffset;
    o.pic_init_qp_minus26 = p.picInitQpMinus26;
    o.num_ref_idx_l0_active_minus1 = p.numRefIdxL0DefaultMinus1;
    o.num_ref_idx_l1_active_minus1 = p.numRefIdxL1DefaultMinus1;
    o.frame_num = p.frameNum;
    o.log2_max_frame_num_minus4 = UCHAR(p.log2MaxFrameNum - 4u);
    o.pic_order_cnt_type = p.picOrderCntType;
    o.log2_max_pic_order_cnt_lsb_minus4 = UCHAR(p.log2MaxPocLsb - 4u);
    o.delta_pic_order_always_zero_flag = p.deltaPicOrderAlwaysZero;
    o.direct_8x8_inference_flag = p.direct8x8Inference;
    o.entropy_coding_mode_flag = p.entropyCodingMode;
    o.pic_order_present_flag = p.bottomFieldPicOrderInFramePresent;
    o.num_slice_groups_minus1 = p.numSliceGroupsMinus1;
    o.deblocking_filter_control_present_flag = p.deblockingFilterControlPresent;
    o.redundant_pic_cnt_present_flag = p.redundantPicCntPresent;

    static_assert(sizeof(out.qmatrix.bScalingLists4x4) == sizeof(scaling.list4x4), "same shape");
    static_assert(sizeof(out.qmatrix.bScalingLists8x8) == sizeof(scaling.list8x8), "same shape");
    std::memcpy(out.qmatrix.bScalingLists4x4, scaling.list4x4, sizeof(scaling.list4x4));
    std::memcpy(out.qmatrix.bScalingLists8x8, scaling.list8x8, sizeof(scaling.list8x8));

    for (size_t i = 0; i < count; ++i) {
        // Every second slice gets the 4-byte prefix, so both lengths are measured in one stream.
        static const uint8_t prefix3[] = {0, 0, 1};
        static const uint8_t prefix4[] = {0, 0, 0, 1};
        const bool four = (i & 1u) != 0;
        DXVA_Slice_H264_Short s{};
        s.BSNALunitDataLocation = UINT(out.bitstream.size());
        if (four) out.bitstream.insert(out.bitstream.end(), prefix4, prefix4 + 4);
        else out.bitstream.insert(out.bitstream.end(), prefix3, prefix3 + 3);
        out.bitstream.insert(out.bitstream.end(), slices[i].data, slices[i].data + slices[i].size);
        s.SliceBytesInBuffer = UINT(out.bitstream.size() - s.BSNALunitDataLocation);
        out.slices.push_back(s);
    }
    // FFmpeg's dxva2 code grows the bitstream to a multiple of 128 bytes with zeros and gives them to the last
    // slice. They are trailing_zero_8bits of Annex B, and a decoder must read past them, so the gate has them too.
    if (!out.slices.empty()) {
        const size_t padded = (out.bitstream.size() + 127u) / 128u * 128u;
        out.slices.back().SliceBytesInBuffer += UINT(padded - out.bitstream.size());
        out.bitstream.resize(padded, 0);
    }
}

} // namespace bc250::h264dec::tests
