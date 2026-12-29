// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "picture_params.h"
#include <cstring>

namespace bc250::h264dec::dxva {

PictureParams ToPictureParams(const DXVA_PicParams_H264 &p) {
    PictureParams o;
    o.widthMbs = uint16_t(p.wFrameWidthInMbsMinus1 + 1);
    o.heightMbs = uint16_t(p.wFrameHeightInMbsMinus1 + 1);
    // An unused entry has bPicEntry 0xFF, so Index7Bits is 127, which is kNoSurface. No test for the
    // unused value is needed here, because the two agree by construction.
    o.currSurface = uint8_t(p.CurrPic.Index7Bits);
    o.currBottomField = p.CurrPic.AssociatedFlag != 0; // "flag is bot field flag" (dxva.h)
    o.numRefFrames = p.num_ref_frames;

    o.fieldPic = p.field_pic_flag != 0;
    o.mbaff = p.MbaffFrameFlag != 0;
    o.residualColourTransform = p.residual_colour_transform_flag != 0;
    o.spForSwitch = p.sp_for_switch_flag != 0;
    o.chromaFormatIdc = uint8_t(p.chroma_format_idc);
    o.refPic = p.RefPicFlag != 0;
    o.constrainedIntraPred = p.constrained_intra_pred_flag != 0;
    o.weightedPred = p.weighted_pred_flag != 0;
    o.weightedBipredIdc = uint8_t(p.weighted_bipred_idc);
    o.frameMbsOnly = p.frame_mbs_only_flag != 0;
    o.transform8x8Mode = p.transform_8x8_mode_flag != 0;
    o.intraPic = p.IntraPicFlag != 0;
    // MbsConsecutiveFlag and MinLumaBipredSize8x8Flag have no field here. The first describes the
    // macroblock order of an FMO stream, which this decoder conceals, and the second is a constraint
    // the stream already obeys, so neither changes the reconstruction.
    o.bitDepthLuma = uint8_t(p.bit_depth_luma_minus8 + 8);
    o.bitDepthChroma = uint8_t(p.bit_depth_chroma_minus8 + 8);

    for (unsigned i = 0; i < kMaxRefFrames; ++i) {
        RefFrame &r = o.refs[i];
        r.surface = uint8_t(p.RefFrameList[i].Index7Bits);
        r.longTerm = p.RefFrameList[i].AssociatedFlag != 0; // "flag LT" (dxva.h)
        // UsedForReferenceFlags: bit 2i is the top field of entry i and bit 2i+1 the bottom field
        // (DXVA specification, H.264 section). The 16 entries therefore use all 32 bits.
        r.usedTop = (p.UsedForReferenceFlags >> (2u * i)) & 1u;
        r.usedBottom = (p.UsedForReferenceFlags >> (2u * i + 1u)) & 1u;
        r.nonExisting = (p.NonExistingFrameFlags >> i) & 1u;
        // FrameNum for a short-term picture, LongTermFrameIdx for a long-term one.
        r.frameNum = p.FrameNumList[i];
        r.poc[0] = p.FieldOrderCntList[i][0];
        r.poc[1] = p.FieldOrderCntList[i][1];
    }
    o.currPoc[0] = p.CurrFieldOrderCnt[0];
    o.currPoc[1] = p.CurrFieldOrderCnt[1];

    o.picInitQsMinus26 = p.pic_init_qs_minus26;
    o.chromaQpIndexOffset = p.chroma_qp_index_offset;
    o.secondChromaQpIndexOffset = p.second_chroma_qp_index_offset;
    o.picInitQpMinus26 = p.pic_init_qp_minus26;
    // The DXVA names say "active", but these are the two PPS defaults
    // (num_ref_idx_l0_default_active_minus1 of clause 7.4.2.2). A slice header may override them, and
    // the slice parser does that from the bits, not from here.
    o.numRefIdxL0DefaultMinus1 = p.num_ref_idx_l0_active_minus1;
    o.numRefIdxL1DefaultMinus1 = p.num_ref_idx_l1_active_minus1;

    o.frameNum = p.frame_num;
    o.log2MaxFrameNum = p.log2_max_frame_num_minus4 <= 12 ? uint8_t(p.log2_max_frame_num_minus4 + 4) : 0;
    o.picOrderCntType = p.pic_order_cnt_type;
    o.log2MaxPocLsb = p.log2_max_pic_order_cnt_lsb_minus4 <= 12 ? uint8_t(p.log2_max_pic_order_cnt_lsb_minus4 + 4) : 0;
    o.deltaPicOrderAlwaysZero = p.delta_pic_order_always_zero_flag != 0;
    o.direct8x8Inference = p.direct_8x8_inference_flag != 0;
    o.entropyCodingMode = p.entropy_coding_mode_flag != 0;
    o.bottomFieldPicOrderInFramePresent = p.pic_order_present_flag != 0;
    o.numSliceGroupsMinus1 = p.num_slice_groups_minus1;
    o.deblockingFilterControlPresent = p.deblocking_filter_control_present_flag != 0;
    o.redundantPicCntPresent = p.redundant_pic_cnt_present_flag != 0;
    return o;
}

ScalingLists ToScalingLists(const DXVA_Qmatrix_H264 &q) {
    ScalingLists o{};
    static_assert(sizeof(o.list4x4) == sizeof(q.bScalingLists4x4), "the 4x4 lists have the same shape");
    static_assert(sizeof(o.list8x8) == sizeof(q.bScalingLists8x8), "the 8x8 lists have the same shape");
    std::memcpy(o.list4x4, q.bScalingLists4x4, sizeof(o.list4x4));
    std::memcpy(o.list8x8, q.bScalingLists8x8, sizeof(o.list8x8));
    return o;
}

SliceLocation ToSliceLocation(uint32_t location, uint32_t sizeInBuffer, uint16_t chopping,
                              const uint8_t *bitstream, uint32_t bytes) {
    SliceLocation o;
    o.chopped = chopping != 0;
    // The sum is computed in 64 bits, because two values near 2^32 would wrap and a wrapped sum would
    // look like a slice that fits.
    const uint64_t end = uint64_t(location) + uint64_t(sizeInBuffer);
    o.outside = !bitstream || !sizeInBuffer || end > uint64_t(bytes);
    if (o.outside || o.chopped) return o;
    // BSNALunitDataLocation names the start code prefix of the slice (DXVA specification, H.264
    // section), 00 00 01 or 00 00 00 01. The syntax library takes the NAL unit after it. A NAL unit
    // header is never 0 (forbidden_zero_bit is 0 and a slice has nal_unit_type 1 to 5), so the prefix
    // cannot be confused with the first byte of a slice.
    const uint8_t *data = bitstream + location;
    uint32_t size = sizeInBuffer;
    uint32_t prefix = 0;
    if (size >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1) prefix = 3;
    else if (size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1) prefix = 4;
    if (prefix == size) {
        o.outside = true; // a prefix and no NAL unit: nothing the slice parser can read
        return o;
    }
    o.nal.data = data + prefix;
    o.nal.size = size - prefix;
    return o;
}

// Both slice control forms begin with the same three fields, which is why one parser reads either. The
// long form adds the parsed slice header, and the decoder parses the header from the bits regardless.
SliceLocation ToSliceLocation(const DXVA_Slice_H264_Short &s, const uint8_t *bitstream, uint32_t bytes) {
    return ToSliceLocation(s.BSNALunitDataLocation, s.SliceBytesInBuffer, s.wBadSliceChopping, bitstream, bytes);
}
SliceLocation ToSliceLocation(const DXVA_Slice_H264_Long &s, const uint8_t *bitstream, uint32_t bytes) {
    return ToSliceLocation(s.BSNALunitDataLocation, s.SliceBytesInBuffer, s.wBadSliceChopping, bitstream, bytes);
}

unsigned DxvaParamsSelfTest() {
    unsigned failures = 0;
    const auto check = [&failures](bool ok) { if (!ok) ++failures; };

    // Every field gets a distinct value, so that a field read from the wrong place gives a wrong
    // answer. A structure of zeros would pass for almost any mistake.
    DXVA_PicParams_H264 p{};
    p.wFrameWidthInMbsMinus1 = 119; // 1920
    p.wFrameHeightInMbsMinus1 = 67; // 1088
    p.CurrPic.bPicEntry = 0;
    p.CurrPic.Index7Bits = 5;
    p.CurrPic.AssociatedFlag = 1;
    p.num_ref_frames = 4;
    // The fifteen bit fields, each one on its own so that a wrong bit position shows.
    p.field_pic_flag = 1;
    p.MbaffFrameFlag = 0;
    p.residual_colour_transform_flag = 1;
    p.sp_for_switch_flag = 0;
    p.chroma_format_idc = 1;
    p.RefPicFlag = 1;
    p.constrained_intra_pred_flag = 0;
    p.weighted_pred_flag = 1;
    p.weighted_bipred_idc = 2;
    p.frame_mbs_only_flag = 0;
    p.transform_8x8_mode_flag = 1;
    p.IntraPicFlag = 1;
    p.bit_depth_luma_minus8 = 0;
    p.bit_depth_chroma_minus8 = 0;
    p.pic_init_qs_minus26 = -7;
    p.chroma_qp_index_offset = 3;
    p.second_chroma_qp_index_offset = -5;
    p.pic_init_qp_minus26 = 9;
    p.num_ref_idx_l0_active_minus1 = 2;
    p.num_ref_idx_l1_active_minus1 = 1;
    p.frame_num = 300;
    p.log2_max_frame_num_minus4 = 3;             // 7
    p.pic_order_cnt_type = 1;
    p.log2_max_pic_order_cnt_lsb_minus4 = 2;     // 6
    p.delta_pic_order_always_zero_flag = 1;
    p.direct_8x8_inference_flag = 1;
    p.entropy_coding_mode_flag = 1;
    p.pic_order_present_flag = 1;
    p.num_slice_groups_minus1 = 0;
    p.deblocking_filter_control_present_flag = 1;
    p.redundant_pic_cnt_present_flag = 1;
    p.CurrFieldOrderCnt[0] = 40;
    p.CurrFieldOrderCnt[1] = 41;
    // Entry i: surface i + 10, long term on the odd entries, used fields in a pattern that is not the
    // same for top and bottom, and a POC pair that differs between the two fields.
    uint32_t used = 0;
    uint16_t missing = 0;
    for (unsigned i = 0; i < kMaxRefFrames; ++i) {
        p.RefFrameList[i].bPicEntry = 0;
        p.RefFrameList[i].Index7Bits = UCHAR(i + 10);
        p.RefFrameList[i].AssociatedFlag = UCHAR(i & 1u);
        p.FrameNumList[i] = uint16_t(1000 + i);
        p.FieldOrderCntList[i][0] = int(100 + i * 2);
        p.FieldOrderCntList[i][1] = int(101 + i * 2);
        if (i % 3u != 2u) used |= 1u << (2u * i);      // top
        if (i % 3u != 0u) used |= 1u << (2u * i + 1u); // bottom
        if (i % 5u == 4u) missing |= uint16_t(1u << i);
    }
    p.UsedForReferenceFlags = used;
    p.NonExistingFrameFlags = missing;

    const PictureParams o = ToPictureParams(p);
    check(o.widthMbs == 120 && o.heightMbs == 68);
    check(o.MbCount() == 120u * 68u);
    check(o.currSurface == 5 && o.currBottomField);
    check(o.numRefFrames == 4);
    check(o.fieldPic && !o.mbaff && o.residualColourTransform && !o.spForSwitch);
    check(o.chromaFormatIdc == 1 && o.refPic && !o.constrainedIntraPred);
    check(o.weightedPred && o.weightedBipredIdc == 2 && !o.frameMbsOnly);
    check(o.transform8x8Mode && o.intraPic);
    check(o.bitDepthLuma == 8 && o.bitDepthChroma == 8);
    check(o.picInitQsMinus26 == -7 && o.chromaQpIndexOffset == 3);
    check(o.secondChromaQpIndexOffset == -5 && o.picInitQpMinus26 == 9);
    check(o.numRefIdxL0DefaultMinus1 == 2 && o.numRefIdxL1DefaultMinus1 == 1);
    check(o.frameNum == 300 && o.log2MaxFrameNum == 7);
    check(o.picOrderCntType == 1 && o.log2MaxPocLsb == 6);
    check(o.deltaPicOrderAlwaysZero && o.direct8x8Inference && o.entropyCodingMode);
    check(o.bottomFieldPicOrderInFramePresent && o.numSliceGroupsMinus1 == 0);
    check(o.deblockingFilterControlPresent && o.redundantPicCntPresent);
    check(o.currPoc[0] == 40 && o.currPoc[1] == 41);
    for (unsigned i = 0; i < kMaxRefFrames; ++i) {
        const RefFrame &r = o.refs[i];
        check(r.surface == i + 10);
        check(r.longTerm == bool(i & 1u));
        check(r.usedTop == (i % 3u != 2u));
        check(r.usedBottom == (i % 3u != 0u));
        check(r.nonExisting == (i % 5u == 4u));
        check(r.frameNum == 1000 + i);
        check(r.poc[0] == int(100 + i * 2) && r.poc[1] == int(101 + i * 2));
    }
    // The top and bottom flags must not be the same function of i, or a converter that read one bit
    // for both would pass. Entry 0 is top only and entry 2 is bottom only.
    check(o.refs[0].usedTop && !o.refs[0].usedBottom);
    check(!o.refs[2].usedTop && o.refs[2].usedBottom);
    // Entry 15 uses the top bit at position 30 and the bottom at 31, the last two of the word.
    check(o.refs[15].usedTop == (15u % 3u != 2u));

    // An unused entry: bPicEntry 0xFF is surface 127, which is kNoSurface, and the entry is not valid
    // even though its flags would otherwise make it so.
    DXVA_PicParams_H264 q{};
    q.RefFrameList[0].bPicEntry = 0xFF;
    q.UsedForReferenceFlags = 1u;
    const PictureParams u = ToPictureParams(q);
    check(u.refs[0].surface == kNoSurface);
    check(u.refs[0].longTerm); // 0xFF also sets the flag bit, which is what the byte says
    check(!u.refs[0].Valid());

    // The scaling lists. Each entry gets its own value, so a copy of the wrong list or a wrong stride
    // shows up.
    DXVA_Qmatrix_H264 m{};
    for (unsigned l = 0; l < 6; ++l)
        for (unsigned k = 0; k < 16; ++k) m.bScalingLists4x4[l][k] = UCHAR(1 + l * 16 + k);
    for (unsigned l = 0; l < 2; ++l)
        for (unsigned k = 0; k < 64; ++k) m.bScalingLists8x8[l][k] = UCHAR(100 + l * 64 + k);
    const ScalingLists s = ToScalingLists(m);
    for (unsigned l = 0; l < 6; ++l)
        for (unsigned k = 0; k < 16; ++k) check(s.list4x4[l][k] == 1 + l * 16 + k);
    for (unsigned l = 0; l < 2; ++l)
        for (unsigned k = 0; k < 64; ++k) check(s.list8x8[l][k] == UCHAR(100 + l * 64 + k));

    // The slice location. The offset is not 0 and the size is not the whole buffer, so a converter that
    // ignored either would give a different answer.
    const uint8_t stream[64] = {};
    {
        DXVA_Slice_H264_Short sl{};
        sl.BSNALunitDataLocation = 8;
        sl.SliceBytesInBuffer = 20;
        const SliceLocation at = ToSliceLocation(sl, stream, sizeof(stream));
        check(at.Valid() && at.nal.data == stream + 8 && at.nal.size == 20);
    }
    {
        // The long form gives the same answer from the same three fields.
        DXVA_Slice_H264_Long sl{};
        sl.BSNALunitDataLocation = 8;
        sl.SliceBytesInBuffer = 20;
        const SliceLocation at = ToSliceLocation(sl, stream, sizeof(stream));
        check(at.Valid() && at.nal.data == stream + 8 && at.nal.size == 20);
    }
    {
        // A slice that ends one byte past the buffer.
        DXVA_Slice_H264_Short sl{};
        sl.BSNALunitDataLocation = 60;
        sl.SliceBytesInBuffer = 5;
        const SliceLocation at = ToSliceLocation(sl, stream, sizeof(stream));
        check(at.outside && !at.Valid() && !at.nal.data);
    }
    {
        // A pair whose sum wraps a 32-bit addition. Without the 64-bit sum this would look like a
        // slice that fits, and the decoder would read far outside the buffer.
        const SliceLocation at = ToSliceLocation(0xFFFFFFF0u, 0x20u, 0, stream, sizeof(stream));
        check(at.outside && !at.Valid());
    }
    {
        // A chopped slice: the bytes are inside the buffer, but a parser cannot start in the middle.
        DXVA_Slice_H264_Short sl{};
        sl.BSNALunitDataLocation = 0;
        sl.SliceBytesInBuffer = 16;
        sl.wBadSliceChopping = 1;
        const SliceLocation at = ToSliceLocation(sl, stream, sizeof(stream));
        check(at.chopped && !at.Valid() && !at.nal.data);
    }
    {
        // A size of zero is no slice, and a null buffer is no slice.
        check(!ToSliceLocation(0, 0, 0, stream, sizeof(stream)).Valid());
        check(!ToSliceLocation(0, 4, 0, nullptr, 64).Valid());
    }
    {
        // BSNALunitDataLocation names the start code prefix of the slice (DXVA specification, H.264
        // section), and the syntax library takes the NAL unit after it. A 3-byte and a 4-byte prefix,
        // at offsets that are not 0, and a header byte that differs between the two slices.
        const uint8_t annexB[] = {0xEE, 0, 0, 1, 0x65, 0x88, 0x84, 0xEE, 0, 0, 0, 1, 0x41, 0x9A, 0xEE};
        const SliceLocation three = ToSliceLocation(1, 6, 0, annexB, sizeof(annexB));
        check(three.Valid() && three.nal.data == annexB + 4 && three.nal.size == 3);
        const SliceLocation four = ToSliceLocation(8, 6, 0, annexB, sizeof(annexB));
        check(four.Valid() && four.nal.data == annexB + 12 && four.nal.size == 2);
        // A slice of nothing but a prefix holds no NAL unit.
        check(!ToSliceLocation(1, 3, 0, annexB, sizeof(annexB)).Valid());
        // Without a prefix the bytes are the NAL unit, as before.
        const SliceLocation bare = ToSliceLocation(4, 3, 0, annexB, sizeof(annexB));
        check(bare.Valid() && bare.nal.data == annexB + 4 && bare.nal.size == 3);
    }
    return failures;
}

} // namespace bc250::h264dec::dxva
