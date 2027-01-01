/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "../dxva/picture_params.h"
#include "../syntax/bitreader.h"
#include "../syntax/cavlc_reader.h"
#include "../syntax/ref_lists.h"
#include "../syntax/slice_header.h"
#include "host_model.h"
#include <cstdio>
#include <cstring>
#include <vector>

namespace bc250::h264dec::tests {

namespace detail {

struct BitWriter {
    std::vector<uint8_t> bytes;
    unsigned bitCount = 0;

    void Bit(uint32_t b) {
        if ((bitCount & 7u) == 0) bytes.push_back(0);
        if (b & 1u) bytes[bitCount >> 3] |= uint8_t(128u >> (bitCount & 7u));
        ++bitCount;
    }
    void Bits(uint32_t v, unsigned n) {
        for (unsigned i = n; i > 0; --i) Bit((v >> (i - 1)) & 1u);
    }
    void Ue(uint32_t v) {
        const uint64_t code = uint64_t(v) + 1u;
        unsigned bits = 0;
        for (uint64_t t = code; t; t >>= 1) ++bits;
        for (unsigned i = 1; i < bits; ++i) Bit(0);
        for (unsigned i = bits; i > 0; --i) Bit(uint32_t((code >> (i - 1)) & 1u));
    }
    void Se(int32_t v) {
        Ue(v > 0 ? uint32_t(v) * 2u - 1u : uint32_t(-v) * 2u);
    }
    void FinishRbsp() {
        Bit(1);
        while (bitCount & 7u) Bit(0);
    }
};

inline void AppendAnnexBNal(std::vector<uint8_t> &stream, uint8_t header, const std::vector<uint8_t> &rbsp) {
    stream.push_back(0);
    stream.push_back(0);
    stream.push_back(0);
    stream.push_back(1);
    stream.push_back(header);
    unsigned zeros = 0;
    for (uint8_t b : rbsp) {
        if (zeros >= 2 && b <= 3) {
            stream.push_back(3);
            zeros = 0;
        }
        stream.push_back(b);
        zeros = b == 0 ? zeros + 1 : 0;
    }
}

inline std::vector<uint8_t> MakeMinimalStream(uint32_t widthMbs, uint32_t heightMbs, const uint32_t (&crop)[4],
                                              bool high10 = false) {
    std::vector<uint8_t> stream;
    // SPS: Baseline or High 10, level 10, POC type 2, frame_mbs_only = 1.
    {
        BitWriter w;
        w.Bits(high10 ? 110 : 66, 8); // profile_idc
        w.Bits(0, 8);  // constraint flags
        w.Bits(10, 8); // level_idc
        w.Ue(0);       // seq_parameter_set_id
        if (high10) {
            w.Ue(1);             // 4:2:0
            w.Ue(2); w.Ue(2);    // 10-bit luma and chroma
            w.Bit(0); w.Bit(0);  // no transform bypass or scaling matrix
        }
        w.Ue(0);       // log2_max_frame_num_minus4
        w.Ue(2);       // pic_order_cnt_type
        w.Ue(0);       // max_num_ref_frames
        w.Bit(0);      // gaps_in_frame_num_value_allowed_flag
        w.Ue(widthMbs - 1);
        w.Ue(heightMbs - 1);
        w.Bit(1); // frame_mbs_only_flag
        w.Bit(1); // direct_8x8_inference_flag
        const bool hasCrop = crop[0] || crop[1] || crop[2] || crop[3];
        w.Bit(hasCrop ? 1u : 0u);
        if (hasCrop)
            for (uint32_t c : crop) w.Ue(c);
        w.Bit(0); // vui_parameters_present_flag
        w.FinishRbsp();
        AppendAnnexBNal(stream, 0x67, w.bytes);
    }
    // PPS: CAVLC, no FMO, 1 ref default.
    {
        BitWriter w;
        w.Ue(0);     // pic_parameter_set_id
        w.Ue(0);     // seq_parameter_set_id
        w.Bit(0);    // entropy_coding_mode_flag (CAVLC)
        w.Bit(0);    // bottom_field_pic_order_in_frame_present_flag
        w.Ue(0);     // num_slice_groups_minus1
        w.Ue(0);     // num_ref_idx_l0_default_active_minus1
        w.Ue(0);     // num_ref_idx_l1_default_active_minus1
        w.Bit(0);    // weighted_pred_flag
        w.Bits(0, 2); // weighted_bipred_idc
        w.Se(0);     // pic_init_qp_minus26
        w.Se(0);     // pic_init_qs_minus26
        w.Se(0);     // chroma_qp_index_offset
        w.Bit(0);    // deblocking_filter_control_present_flag
        w.Bit(0);    // constrained_intra_pred_flag
        w.Bit(0);    // redundant_pic_cnt_present_flag
        w.FinishRbsp();
        AppendAnnexBNal(stream, 0x68, w.bytes);
    }
    // IDR I-slice with one I_16x16_2_0_0 (DC, zero residual) macroblock.
    {
        BitWriter w;
        w.Ue(0);      // first_mb_in_slice
        w.Ue(2);      // slice_type = I
        w.Ue(0);      // pic_parameter_set_id
        w.Bits(0, 4); // frame_num
        w.Ue(0);      // idr_pic_id
        w.Bit(0);     // no_output_of_prior_pics_flag
        w.Bit(0);     // long_term_reference_flag
        w.Se(0);      // slice_qp_delta
        // Macroblock 0: I_16x16_2_0_0 (mb_type = 3 -> DC pred, cbp = 0).
        w.Ue(3);  // mb_type
        w.Ue(0);  // intra_chroma_pred_mode (DC)
        w.Se(0);  // mb_qp_delta
        w.Bit(1); // LumaDC coeff_token(nC=0, tc=0) = "1"
        w.FinishRbsp();
        AppendAnnexBNal(stream, 0x65, w.bytes);
    }
    return stream;
}

inline void AppendMinimalPps(std::vector<uint8_t> &stream, uint32_t ppsId, uint32_t spsId) {
    BitWriter w;
    w.Ue(ppsId);
    w.Ue(spsId);
    w.Bit(0);     // entropy_coding_mode_flag
    w.Bit(0);     // bottom_field_pic_order_in_frame_present_flag
    w.Ue(0);      // num_slice_groups_minus1
    w.Ue(0);      // num_ref_idx_l0_default_active_minus1
    w.Ue(0);      // num_ref_idx_l1_default_active_minus1
    w.Bit(0);     // weighted_pred_flag
    w.Bits(0, 2); // weighted_bipred_idc
    w.Se(0);      // pic_init_qp_minus26
    w.Se(0);      // pic_init_qs_minus26
    w.Se(0);      // chroma_qp_index_offset
    w.Bit(0);     // deblocking_filter_control_present_flag
    w.Bit(0);     // constrained_intra_pred_flag
    w.Bit(0);     // redundant_pic_cnt_present_flag
    w.FinishRbsp();
    AppendAnnexBNal(stream, 0x68, w.bytes);
}

inline std::vector<uint8_t> MakeSpsLog2Stream(uint32_t log2FrameMinus4, uint32_t pocType, uint32_t log2PocMinus4) {
    std::vector<uint8_t> stream;
    BitWriter w;
    w.Bits(66, 8);
    w.Bits(0, 8);
    w.Bits(10, 8);
    w.Ue(0); // seq_parameter_set_id
    w.Ue(log2FrameMinus4);
    w.Ue(pocType);
    if (pocType == 0) w.Ue(log2PocMinus4);
    w.Ue(0);  // max_num_ref_frames
    w.Bit(0); // gaps_in_frame_num_value_allowed_flag
    w.Ue(0);  // widthMbs - 1
    w.Ue(0);  // heightMapUnits - 1
    w.Bit(1); // frame_mbs_only_flag
    w.Bit(1); // direct_8x8_inference_flag
    w.Bit(0); // frame_cropping_flag
    w.Bit(0); // vui_parameters_present_flag
    w.FinishRbsp();
    AppendAnnexBNal(stream, 0x67, w.bytes);
    return stream;
}

} // namespace detail

inline unsigned DecoderBounds() {
    unsigned failures = 0, checks = 0;
    const auto check = [&](bool ok, const char *what) {
        ++checks;
        if (!ok) {
            ++failures;
            std::fprintf(stderr, "decoder limit failed: %s\n", what);
        }
    };
    PictureDecoder decoder;
    DecodedPicture picture;
    const auto decode = [&](const PictureParams &p) {
        return decoder.Decode(p, ScalingLists::Flat(), {}, nullptr, 0, picture);
    };
    for (unsigned list = 0; list < 2; ++list) {
        for (const unsigned last : {0u, 31u, 32u, 255u}) {
            DXVA_PicParams_H264 raw{};
            raw.frame_mbs_only_flag = 1;
            raw.chroma_format_idc = 1;
            if (list) raw.num_ref_idx_l1_active_minus1 = uint8_t(last);
            else raw.num_ref_idx_l0_active_minus1 = uint8_t(last);
            const auto status = decode(dxva::ToPictureParams(raw));
            if (last <= 31) {
                check(status == PictureStatus::concealed && picture.mbs.size() == 1, "legal list, no slices");
            } else {
                check(status == PictureStatus::invalid && picture.mbs.empty() &&
                      !decoder.LastReasonIsUnimplemented() &&
                      std::strcmp(decoder.LastReason(), "reference index count") == 0, "list count");
            }
        }
    }

    // Valid maximum picture vs invalid picture dimensions (catches m3 and zero-axis regressions).
    PictureParams p;
    p.widthMbs = p.heightMbs = 192;
    check(decode(p) == PictureStatus::concealed && picture.concealedMbs == 36864 &&
          !decoder.LastReasonIsUnimplemented(), "maximum picture");
    for (const auto &bad : std::vector<std::pair<uint16_t, uint16_t>>{{0, 1}, {1, 0}, {36865, 1}}) {
        PictureParams inv;
        inv.widthMbs = bad.first;
        inv.heightMbs = bad.second;
        check(decode(inv) == PictureStatus::invalid && picture.mbs.empty() &&
              !decoder.LastReasonIsUnimplemented() &&
              std::strcmp(decoder.LastReason(), "picture size") == 0, "invalid picture size");
    }

    // Unsupported coding tools stay distinct from invalid parameters.
    {
        PictureParams u;
        u.widthMbs = 1;
        u.heightMbs = 1;
        u.fieldPic = true;
        check(decode(u) == PictureStatus::unsupported && decoder.LastReasonIsUnimplemented() &&
              picture.concealedMbs == 1 &&
              std::strcmp(decoder.LastReason(), "field or MBAFF coding") == 0, "unsupported field coding");
    }
    {
        PictureParams u;
        u.widthMbs = 1;
        u.heightMbs = 1;
        u.chromaFormatIdc = 0;
        check(decode(u) == PictureStatus::unsupported && decoder.LastReasonIsUnimplemented() &&
              picture.concealedMbs == 1 &&
              std::strcmp(decoder.LastReason(), "chroma format other than 4:2:0") == 0, "unsupported monochrome");
    }
    {
        PictureParams u;
        u.widthMbs = 1;
        u.heightMbs = 1;
        u.bitDepthLuma = 10;
        check(decode(u) == PictureStatus::unsupported && decoder.LastReasonIsUnimplemented() &&
              picture.concealedMbs == 1 &&
              std::strcmp(decoder.LastReason(), "bit depth above 8") == 0, "unsupported 10-bit luma");
    }
    {
        PictureParams u;
        u.widthMbs = 1;
        u.heightMbs = 1;
        u.numSliceGroupsMinus1 = 1;
        check(decode(u) == PictureStatus::unsupported && decoder.LastReasonIsUnimplemented() &&
              picture.concealedMbs == 1 &&
              std::strcmp(decoder.LastReason(), "slice groups (FMO)") == 0, "unsupported slice groups");
    }

    ReferenceMotion motion;
    const MbMotion *col = nullptr;
    MbMotion records[2]{};
    motion.bySurface[0] = records;
    check(motion.Colocated(0, 2, 1, col) && col == &records[1], "last motion record");
    check(!motion.Colocated(0, 3, 0, col) && !col, "short motion array");
    check(!motion.Colocated(0, 1, 0, col) && !col, "long motion array");
    check(!motion.Colocated(0, 2, 2, col) && !col, "motion index");
    check(motion.Colocated(1, 2, 1, col) && !col, "absent motion");
    check(!motion.Colocated(128, 2, 0, col) && !col, "motion surface");

    // End-to-end H1: B-slice direct MB (B_Skip) with short co-located motion span vs exact span.
    {
        PictureParams bp;
        bp.widthMbs = 2;
        bp.heightMbs = 1;
        bp.log2MaxFrameNum = 4;
        bp.picOrderCntType = 2;
        bp.currPoc[0] = bp.currPoc[1] = 2;
        bp.refs[0].surface = 0;
        bp.refs[0].usedTop = bp.refs[0].usedBottom = true;
        bp.refs[0].frameNum = 0;
        bp.refs[0].poc[0] = bp.refs[0].poc[1] = 0;
        bp.refs[1].surface = 1;
        bp.refs[1].usedTop = bp.refs[1].usedBottom = true;
        bp.refs[1].frameNum = 1;
        bp.refs[1].poc[0] = bp.refs[1].poc[1] = 4;

        detail::BitWriter w;
        w.Ue(0);      // first_mb_in_slice
        w.Ue(1);      // slice_type = B
        w.Ue(0);      // pic_parameter_set_id
        w.Bits(0, 4); // frame_num
        w.Bit(1);     // direct_spatial_mv_pred_flag
        w.Bit(0);     // num_ref_idx_active_override_flag
        w.Bit(0);     // ref_pic_list_modification_flag_l0
        w.Bit(0);     // ref_pic_list_modification_flag_l1
        w.Se(0);      // slice_qp_delta
        w.Ue(2);      // mb_skip_run = 2 (both MBs are B_Skip)
        w.FinishRbsp();
        std::vector<uint8_t> nal;
        nal.push_back(0x01); // non-IDR slice, nal_ref_idc = 0
        nal.insert(nal.end(), w.bytes.begin(), w.bytes.end());
        const SliceNal slice{nal.data(), uint32_t(nal.size())};

        ReferenceMotion shortRef;
        MbMotion one[1]{};
        shortRef.bySurface[1] = one;
        const auto badSt = decoder.Decode(bp, ScalingLists::Flat(), shortRef, &slice, 1, picture);
        check(badSt == PictureStatus::concealed && picture.failedSlices == 1 &&
              std::strcmp(decoder.LastReason(), "reference motion size") == 0,
              "end-to-end B-slice direct short reference motion");

        ReferenceMotion okRef;
        MbMotion two[2]{};
        okRef.bySurface[1] = two;
        const auto okSt = decoder.Decode(bp, ScalingLists::Flat(), okRef, &slice, 1, picture);
        check(okSt == PictureStatus::ok && picture.failedSlices == 0 && picture.concealedMbs == 0,
              "end-to-end B-slice direct matching reference motion");
    }

    check(host::CropFits(16, 16, {4, 3, 3, 4}), "last chroma sample");
    check(!host::CropFits(16, 16, {4, 4, 0, 0}), "empty cropped row");
    check(!host::CropFits(16, 16, {0, 0, 0, 9}), "crop beyond height");
    check(!host::CropFits(16, 16, {0x80000000u, 0, 0, 0}), "wide crop product");
    check(!host::CropFits(16, 16, {0, 0, 1, 0xffffffffu}), "wide crop sum");

    // End-to-end H2: wide crop in SPS via StreamDecoder and huge SPS OOM guard.
    {
        const auto good = detail::MakeMinimalStream(1, 1, {0, 0, 0, 0});
        host::StreamDecoder okDec;
        unsigned emitted = 0;
        const bool ok = okDec.DecodeStream(good.data(), good.size(), [&](const host::OutputPicture &out) {
            if (out.width == 16 && out.height == 16) ++emitted;
        });
        check(ok && emitted == 1 && okDec.Stats().pictures == 1, "end-to-end minimal stream");

        // A feature gap in one picture must not hide a mismatch or decode error in another.
        auto mixed = detail::MakeMinimalStream(1, 1, {0, 0, 0, 0}, true);
        mixed.insert(mixed.end(), good.begin(), good.end());
        host::StreamDecoder stream;
        std::vector<bool> decoded, output;
        stream.SetPictureWatcher([&](const DecodedPicture &, const host::PictureSurfaces &surf, const Frame &) {
            decoded.push_back(surf.unimplemented);
        });
        stream.DecodeStream(mixed.data(), mixed.size(), [&](const host::OutputPicture &p) {
            output.push_back(p.unimplemented);
        });
        check(decoded == std::vector<bool>{true, false} && output == decoded &&
                  stream.Stats().ExitCode(true) == 3 && stream.Stats().ExitCode(false) == 1,
              "only the unsupported picture is excluded from comparisons");

        const auto wideCrop = detail::MakeMinimalStream(1, 1, {0x80000000u, 0, 0, 0});
        host::StreamDecoder cropDec;
        unsigned wideEmitted = 0;
        const bool wideOk = cropDec.DecodeStream(wideCrop.data(), wideCrop.size(),
                                                 [&](const host::OutputPicture &) { ++wideEmitted; });
        check(!wideOk && wideEmitted == 0 && cropDec.Stats().pictures == 1 &&
              cropDec.Stats().firstProblem == "frame cropping outside the picture",
              "end-to-end StreamDecoder wide crop refused");

        mixed.insert(mixed.end(), wideCrop.begin(), wideCrop.end());
        host::StreamDecoder broken;
        broken.DecodeStream(mixed.data(), mixed.size(), [](const host::OutputPicture &) {});
        check(broken.Stats().unimplementedPictures == 1 && broken.Stats().ExitCode(true) == 1,
              "an unsupported picture does not mask a later error");

        for (const auto &huge : std::vector<std::pair<uint32_t, uint32_t>>{{36865u, 1u}, {10000u, 10000u}}) {
            const auto big = detail::MakeMinimalStream(huge.first, huge.second, {0, 0, 0, 0});
            host::StreamDecoder bigDec;
            unsigned bigEmitted = 0;
            const bool bigOk = bigDec.DecodeStream(big.data(), big.size(),
                                                   [&](const host::OutputPicture &) { ++bigEmitted; });
            check(!bigOk && bigEmitted == 0 && bigDec.Stats().pictures == 0 &&
                  bigDec.Stats().firstProblem == "sequence parameter set",
                  "end-to-end StreamDecoder huge SPS refused");
        }

        // HIGH-1: PPS with out-of-range seq_parameter_set_id (32 aliases d.pps[0].valid; 100000 reads heap OOB).
        for (const uint32_t badSpsId : {32u, 100000u}) {
            auto badPpsStream = detail::MakeSpsLog2Stream(0, 2, 0); // installs valid sps[0]
            detail::AppendMinimalPps(badPpsStream, 0, 0);           // installs valid pps[0] (triggers sps[32] alias)
            detail::AppendMinimalPps(badPpsStream, 1, badSpsId);    // malicious PPS referencing out-of-range SPS
            host::StreamDecoder ppsDec;
            unsigned ppsEmitted = 0;
            const bool ppsOk = ppsDec.DecodeStream(badPpsStream.data(), badPpsStream.size(),
                                                   [&](const host::OutputPicture &) { ++ppsEmitted; });
            check(!ppsOk && ppsEmitted == 0 && ppsDec.Stats().pictures == 0 &&
                  ppsDec.Stats().firstProblem == "picture parameter set",
                  "end-to-end StreamDecoder PPS out-of-range spsId refused");
        }

        // LOW-1: ParseSps wrapped/oversized log2_max_frame_num_minus4 and log2_max_pic_order_cnt_lsb_minus4.
        for (const uint32_t badMinus4 : {13u, 0xFFFFFFFCu}) {
            const auto s1 = detail::MakeSpsLog2Stream(badMinus4, 2, 0);
            host::StreamDecoder d1;
            const bool ok1 = d1.DecodeStream(s1.data(), s1.size(), [](const host::OutputPicture &) {});
            check(!ok1 && d1.Stats().firstProblem == "sequence parameter set",
                  "StreamDecoder SPS invalid log2_max_frame_num_minus4 refused");

            const auto s2 = detail::MakeSpsLog2Stream(0, 0, badMinus4);
            host::StreamDecoder d2;
            const bool ok2 = d2.DecodeStream(s2.data(), s2.size(), [](const host::OutputPicture &) {});
            check(!ok2 && d2.Stats().firstProblem == "sequence parameter set",
                  "StreamDecoder SPS invalid log2_max_pic_order_cnt_lsb_minus4 refused");
        }
    }

    // LOW-1: log2MaxFrameNum and log2MaxPocLsb bounds in PictureParams, DXVA, ParseSliceHeader, BuildRefLists.
    {
        for (const uint8_t okLog2 : {uint8_t(4), uint8_t(16)}) {
            PictureParams lp;
            lp.widthMbs = lp.heightMbs = 1;
            lp.log2MaxFrameNum = okLog2;
            lp.log2MaxPocLsb = okLog2;
            check(decode(lp) == PictureStatus::concealed && picture.mbs.size() == 1, "valid log2 limits");
        }
        for (const uint8_t badLog2 : {uint8_t(3), uint8_t(17), uint8_t(32), uint8_t(255)}) {
            PictureParams lp;
            lp.widthMbs = lp.heightMbs = 1;
            lp.log2MaxFrameNum = badLog2;
            check(decode(lp) == PictureStatus::invalid && picture.mbs.empty() &&
                  !decoder.LastReasonIsUnimplemented(), "invalid log2MaxFrameNum in Decode");

            const uint8_t bits[] = {0xE0, 0x00};
            BitReader r(bits, sizeof(bits));
            SliceHeader sh{};
            check(ParseSliceHeader(r, 1, 0, lp, sh) == SliceStatus::syntax_error,
                  "invalid log2MaxFrameNum in ParseSliceHeader");

            SliceHeader psh{};
            psh.sliceType = kSliceP;
            psh.numRefIdxActive[0] = 1;
            RefLists lists{};
            lists.count[0] = lists.count[1] = 7;
            check(!BuildRefLists(lp, psh, lists) && lists.count[0] == 0 && lists.count[1] == 0,
                  "invalid log2MaxFrameNum in BuildRefLists");
        }
        for (const uint8_t badPoc : {uint8_t(3), uint8_t(17), uint8_t(32), uint8_t(255)}) {
            PictureParams lp;
            lp.widthMbs = lp.heightMbs = 1;
            lp.log2MaxPocLsb = badPoc;
            check(decode(lp) == PictureStatus::invalid && picture.mbs.empty() &&
                  !decoder.LastReasonIsUnimplemented(), "invalid log2MaxPocLsb in Decode");

            const uint8_t bits[] = {0xE0, 0x00};
            BitReader r(bits, sizeof(bits));
            SliceHeader sh{};
            check(ParseSliceHeader(r, 1, 0, lp, sh) == SliceStatus::syntax_error,
                  "invalid log2MaxPocLsb in ParseSliceHeader");

            SliceHeader psh{};
            psh.sliceType = kSliceP;
            psh.numRefIdxActive[0] = 1;
            RefLists lists{};
            lists.count[0] = lists.count[1] = 7;
            check(!BuildRefLists(lp, psh, lists) && lists.count[0] == 0 && lists.count[1] == 0,
                  "invalid log2MaxPocLsb in BuildRefLists");
        }
        for (const uint8_t badDxva : {uint8_t(13), uint8_t(28), uint8_t(252), uint8_t(255)}) {
            DXVA_PicParams_H264 raw{};
            raw.frame_mbs_only_flag = 1;
            raw.chroma_format_idc = 1;
            raw.log2_max_frame_num_minus4 = badDxva;
            check(decode(dxva::ToPictureParams(raw)) == PictureStatus::invalid && picture.mbs.empty(),
                  "invalid DXVA log2_max_frame_num_minus4");
            raw.log2_max_frame_num_minus4 = 0;
            raw.log2_max_pic_order_cnt_lsb_minus4 = badDxva;
            check(decode(dxva::ToPictureParams(raw)) == PictureStatus::invalid && picture.mbs.empty(),
                  "invalid DXVA log2_max_pic_order_cnt_lsb_minus4");
        }
    }

    // m5: 9-byte 32-zero prefix (72 bits >= 65 bits so EOF cannot mask a >31 -> >32 mutation),
    // paired with a valid 31-zero prefix.
    const uint8_t prefix32[] = {0, 0, 0, 0, 128, 0, 0, 0, 0};
    BitReader reader32(prefix32, sizeof(prefix32));
    (void)reader32.Ue();
    check(reader32.Error(), "32 zero bits before ue(v)");

    const uint8_t prefix31[] = {0, 0, 0, 1, 0, 0, 0, 0};
    BitReader reader31(prefix31, sizeof(prefix31));
    const uint32_t maxUe = reader31.Ue();
    check(!reader31.Error() && maxUe == 0x7fffffffu, "31 zero bits before ue(v)");

    // C1 / m1: direct BuildRefLists bounds checks.
    {
        PictureParams rp;
        rp.widthMbs = rp.heightMbs = 1;
        rp.log2MaxFrameNum = 4;
        rp.refs[0].surface = 0;
        rp.refs[0].usedTop = rp.refs[0].usedBottom = true;
        rp.refs[0].frameNum = 0;

        SliceHeader sh{};
        sh.sliceType = kSliceP;
        sh.numRefIdxActive[0] = 32;
        RefLists lists{};
        check(BuildRefLists(rp, sh, lists) && lists.count[0] == 32 && lists.list[0][0] == 0,
              "BuildRefLists 32 active refs");

        sh.numRefIdxActive[0] = 33;
        lists.count[0] = lists.count[1] = 7;
        check(!BuildRefLists(rp, sh, lists) && lists.count[0] == 0 && lists.count[1] == 0,
              "BuildRefLists 33 active L0 refs refused");

        sh = SliceHeader{};
        sh.sliceType = kSliceB;
        sh.numRefIdxActive[0] = 1;
        sh.numRefIdxActive[1] = 33;
        lists.count[0] = lists.count[1] = 7;
        check(!BuildRefLists(rp, sh, lists) && lists.count[0] == 0 && lists.count[1] == 0,
              "BuildRefLists 33 active L1 refs refused");

        sh = SliceHeader{};
        sh.sliceType = kSliceP;
        sh.numRefIdxActive[0] = 32;
        sh.modificationFlag[0] = true;
        sh.modificationCount[0] = 33;
        lists.count[0] = lists.count[1] = 7;
        check(!BuildRefLists(rp, sh, lists) && lists.count[0] == 0 && lists.count[1] == 0,
              "BuildRefLists 33 L0 modifications refused");

        sh = SliceHeader{};
        sh.sliceType = kSliceB;
        sh.numRefIdxActive[0] = 1;
        sh.numRefIdxActive[1] = 32;
        sh.modificationFlag[1] = true;
        sh.modificationCount[1] = 33;
        lists.count[0] = lists.count[1] = 7;
        check(!BuildRefLists(rp, sh, lists) && lists.count[0] == 0 && lists.count[1] == 0,
              "BuildRefLists 33 L1 modifications refused");
    }

    // Direct ParseSliceHeader refusal for invalid default reference counts.
    for (unsigned list = 0; list < 2; ++list) {
        for (const unsigned bad : {32u, 255u}) {
            PictureParams sp;
            sp.widthMbs = sp.heightMbs = 1;
            sp.picOrderCntType = 2;
            if (list) sp.numRefIdxL1DefaultMinus1 = uint8_t(bad);
            else sp.numRefIdxL0DefaultMinus1 = uint8_t(bad);
            const uint8_t bits[] = {0xE0, 0x00};
            BitReader r(bits, sizeof(bits));
            SliceHeader h{};
            check(ParseSliceHeader(r, 1, 0, sp, h) == SliceStatus::syntax_error,
                  "ParseSliceHeader invalid default ref count");
        }
    }

    // Reference list modification count limits: numRefIdxActive = 1 (n=1 ok, n=2 refused) and 32 (n=32 ok, n=33 refused).
    for (const unsigned active : {1u, 32u}) {
        PictureParams sp;
        sp.widthMbs = sp.heightMbs = 1;
        sp.picOrderCntType = 2;
        sp.numRefIdxL0DefaultMinus1 = uint8_t(active - 1);
        for (const unsigned n : {active, active + 1}) {
            uint8_t bits[12]{};
            unsigned pos = 0;
            const auto append = [&](const char *s) {
                for (; *s; ++s, ++pos)
                    if (*s == '1') bits[pos / 8] |= uint8_t(128u >> (pos % 8));
            };
            append("111000001"); // first MB, slice type, PPS, frame number, override off, modify on
            for (unsigned i = 0; i < n; ++i) append("11");
            append("001001"); // end of modifications and zero QP delta
            BitReader r(bits, (pos + 7) / 8);
            SliceHeader h{};
            const auto status = ParseSliceHeader(r, 1, 0, sp, h);
            check(status == (n == active ? SliceStatus::ok : SliceStatus::syntax_error) &&
                  h.modificationCount[0] == active, "reference list modifications");
        }
    }

    // C-1 Guard A: overlapping macroblock rejection, failed I_PCM rollback, and picture-size slice cap.
    {
        PictureParams cp;
        cp.widthMbs = 1; cp.heightMbs = 1;
        cp.log2MaxFrameNum = 4; cp.picOrderCntType = 2;

        // Two valid slices targeting MB 0 of a 1x1 picture -> second slice rejected by slice cap (maxSlices = 1).
        detail::BitWriter w;
        w.Ue(0); w.Ue(2); w.Ue(0); w.Bits(0, 4); w.Ue(0); w.Bit(0); w.Bit(0); w.Se(0);
        w.Ue(3); w.Ue(0); w.Se(0); w.Bit(1); // I_16x16_2_0_0
        w.FinishRbsp();
        std::vector<uint8_t> iNal = {0x65};
        iNal.insert(iNal.end(), w.bytes.begin(), w.bytes.end());

        SliceNal capSlices[6];
        for (auto &sl : capSlices) sl = {iNal.data(), uint32_t(iNal.size())};
        const auto capSt = decoder.Decode(cp, ScalingLists::Flat(), {}, capSlices, 6, picture);
        check(capSt == PictureStatus::ok && picture.slices.size() == 1 && picture.decodedSlices == 1 &&
              picture.failedSlices == 5 && std::strcmp(decoder.LastReason(), "too many slices") == 0,
              "C-1 Guard A: slice cap bounds out.slices to MbCount()");

        // Two slices targeting MB 0 of a 2x1 picture (maxSlices = 2) -> slice 1 rejected for overlapping MB.
        PictureParams cp2 = cp;
        cp2.widthMbs = 2;
        SliceNal ovSlices[2] = {{iNal.data(), uint32_t(iNal.size())}, {iNal.data(), uint32_t(iNal.size())}};
        const auto ovSt = decoder.Decode(cp2, ScalingLists::Flat(), {}, ovSlices, 2, picture);
        check(ovSt == PictureStatus::concealed && picture.decodedSlices == 1 && picture.failedSlices == 1 &&
              std::strcmp(decoder.LastReason(), "overlapping macroblock") == 0,
              "C-1 Guard A: overlapping macroblock rejected");

        // Truncated I_PCM rolls back out.pcm instead of leaving 384 orphaned bytes.
        detail::BitWriter pw;
        pw.Ue(0); pw.Ue(2); pw.Ue(0); pw.Bits(0, 4); pw.Ue(0); pw.Bit(0); pw.Bit(0); pw.Se(0);
        pw.Ue(25); // I_PCM without 384 sample bytes
        pw.FinishRbsp();
        std::vector<uint8_t> pcmNal = {0x65};
        pcmNal.insert(pcmNal.end(), pw.bytes.begin(), pw.bytes.end());
        SliceNal pcmSl{pcmNal.data(), uint32_t(pcmNal.size())};
        const auto pcmSt = decoder.Decode(cp, ScalingLists::Flat(), {}, &pcmSl, 1, picture);
        check(pcmSt == PictureStatus::concealed && picture.pcm.empty() &&
              std::strcmp(decoder.LastReason(), "pcm samples") == 0,
              "C-1 Guard A: failed I_PCM rolls back out.pcm");

        // Null slice pointer with nonzero count is refused cleanly.
        check(decoder.Decode(cp, ScalingLists::Flat(), {}, nullptr, 1, picture) == PictureStatus::invalid &&
              std::strcmp(decoder.LastReason(), "slice array") == 0,
              "C-1 Guard A: null slice array with count > 0 refused");
    }

    // A P-skip takes list 0, index 0 implicitly. Both decoders must conceal a missing reference.
    {
        PictureParams pp;
        pp.widthMbs = pp.heightMbs = 1;
        pp.log2MaxFrameNum = 4;
        pp.picOrderCntType = 2;
        detail::BitWriter w;
        w.Ue(0); w.Ue(0); w.Ue(0); w.Bits(1, 4); w.Bit(0); w.Bit(0); w.Se(0);
        w.Ue(1); // mb_skip_run
        w.FinishRbsp();
        std::vector<uint8_t> nal = {0x01};
        nal.insert(nal.end(), w.bytes.begin(), w.bytes.end());
        const SliceNal slice{nal.data(), uint32_t(nal.size())};
        const auto status = decoder.Decode(pp, ScalingLists::Flat(), {}, &slice, 1, picture);
        check(status == PictureStatus::concealed && picture.failedSlices == 1 && picture.concealedMbs == 1 &&
                  picture.mbs[0].kind == kMbConcealed,
              "P-skip without a reference is concealed");
        MbRowPacket scratch;
        RowToDecodedPictureSink sink(picture, scratch);
        PictureRowSummary summary{};
        const auto rows = decoder.DecodeRows(pp, ScalingLists::Flat(), {}, &slice, 1, sink, nullptr, summary);
        check(rows == PictureStatus::concealed && summary.failedSlices == 1 && summary.concealedMbs == 1,
              "P-skip without a reference fails before row commit");
        pp.refs[0].surface = 5;
        pp.refs[0].usedTop = pp.refs[0].usedBottom = true;
        check(decoder.Decode(pp, ScalingLists::Flat(), {}, &slice, 1, picture) == PictureStatus::ok &&
                  picture.motion[0].refSurface[0][0] == 5,
              "P-skip with a valid list 0 entry keeps its surface");
    }

    // H-1: CAVLC ref_idx = 0x80000000u must not bypass validation via signed int wrap.
    {
        PictureParams hp;
        hp.widthMbs = 1; hp.heightMbs = 1;
        hp.log2MaxFrameNum = 4; hp.picOrderCntType = 2;
        hp.numRefIdxL0DefaultMinus1 = 2; // 3 active refs -> te(2) calls ue(v)
        for (unsigned i = 0; i < 3; ++i) {
            hp.refs[i].surface = uint8_t(i);
            hp.refs[i].usedTop = hp.refs[i].usedBottom = true;
            hp.refs[i].frameNum = uint16_t(i);
        }
        detail::BitWriter w;
        w.Ue(0); w.Ue(0); w.Ue(0); w.Bits(3, 4); w.Bit(0); w.Bit(0); w.Se(0);
        w.Ue(0);           // mb_skip_run = 0
        w.Ue(0);           // P_L0_16x16
        w.Ue(0x80000000u); // wrapped to INT32_MIN on r2!
        w.Ue(0);           // cbp = 0
        w.FinishRbsp();
        std::vector<uint8_t> nal = {0x01};
        nal.insert(nal.end(), w.bytes.begin(), w.bytes.end());
        SliceNal s{nal.data(), uint32_t(nal.size())};
        const auto st = decoder.Decode(hp, ScalingLists::Flat(), {}, &s, 1, picture);
        check(st == PictureStatus::concealed && picture.failedSlices == 1 &&
              std::strcmp(decoder.LastReason(), "ref_idx_l0") == 0,
              "H-1: CAVLC ref_idx 0x80000000u rejected");
    }

    // H-2: Modify() negative-wrap / UB, SliceQp overflow, mvd overflow, extreme POCs, and FinishRecord huge level.
    {
        PictureParams mp;
        mp.widthMbs = 1; mp.heightMbs = 1; mp.log2MaxFrameNum = 4;
        mp.refs[0].surface = 0; mp.refs[0].usedTop = mp.refs[0].usedBottom = true; mp.refs[0].frameNum = 0;
        for (const uint32_t badVal : {0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu}) {
            SliceHeader sh{};
            sh.sliceType = kSliceP;
            sh.frameNum = 0;
            sh.numRefIdxActive[0] = 1;
            sh.modificationFlag[0] = true;
            sh.modificationCount[0] = 1;
            sh.modifications[0][0] = {0, badVal};
            RefLists lists{};
            check(!BuildRefLists(mp, sh, lists), "H-2: Modify() rejects overflowing short-term value");
        }
        {
            SliceHeader sh{};
            sh.sliceType = kSliceP;
            sh.frameNum = 0;
            sh.numRefIdxActive[0] = 1;
            sh.modificationFlag[0] = true;
            sh.modificationCount[0] = 1;
            sh.modifications[0][0] = {2, 0x10000u};
            RefLists lists{};
            check(!BuildRefLists(mp, sh, lists), "H-2: Modify() rejects long-term value > 0xFFFF");
        }
        // SliceQp overflow when sliceQpDelta = INT32_MAX or -INT32_MAX.
        {
            PictureParams qp;
            qp.widthMbs = 1; qp.heightMbs = 1; qp.log2MaxFrameNum = 4; qp.picOrderCntType = 2;
            for (const int32_t badDelta : {INT32_MAX, -INT32_MAX}) {
                detail::BitWriter w;
                w.Ue(0); w.Ue(2); w.Ue(0); w.Bits(0, 4); w.Ue(0); w.Bit(0); w.Bit(0);
                w.Se(badDelta);
                w.FinishRbsp();
                BitReader r(w.bytes.data(), w.bytes.size());
                SliceHeader sh{};
                check(ParseSliceHeader(r, 5, 3, qp, sh) == SliceStatus::syntax_error,
                      "H-2: ParseSliceHeader rejects overflowing sliceQpDelta");
            }
        }
        // mvd overflow when mvd = INT32_MAX (and -INT32_MAX).
        {
            PictureParams vp;
            vp.widthMbs = 1; vp.heightMbs = 1; vp.log2MaxFrameNum = 4; vp.picOrderCntType = 2;
            vp.refs[0].surface = 0; vp.refs[0].usedTop = vp.refs[0].usedBottom = true; vp.refs[0].frameNum = 0;
            detail::BitWriter w;
            w.Ue(0); w.Ue(0); w.Ue(0); w.Bits(1, 4); w.Bit(0); w.Bit(0); w.Se(0);
            w.Ue(0); // mb_skip_run = 0
            w.Ue(0); // P_L0_16x16
            w.Se(INT32_MAX); w.Se(0);
            w.Ue(0);
            w.FinishRbsp();
            std::vector<uint8_t> nal = {0x01};
            nal.insert(nal.end(), w.bytes.begin(), w.bytes.end());
            SliceNal s{nal.data(), uint32_t(nal.size())};
            const auto st = decoder.Decode(vp, ScalingLists::Flat(), {}, &s, 1, picture);
            check(st == PictureStatus::concealed && std::strcmp(decoder.LastReason(), "motion vector range") == 0,
                  "H-2: extreme mvd rejected without signed overflow");
        }
        // Extreme POC differences in ImplicitWeights + temporal DirectMotion (INT32_MAX vs -1 and INT32_MIN).
        {
            PictureParams ep;
            ep.widthMbs = 1; ep.heightMbs = 1; ep.log2MaxFrameNum = 4; ep.picOrderCntType = 2;
            ep.weightedBipredIdc = 2;
            ep.currPoc[0] = ep.currPoc[1] = INT32_MAX;
            ep.refs[0].surface = 0; ep.refs[0].usedTop = ep.refs[0].usedBottom = true;
            ep.refs[0].frameNum = 0; ep.refs[0].poc[0] = ep.refs[0].poc[1] = -1;
            ep.refs[1].surface = 1; ep.refs[1].usedTop = ep.refs[1].usedBottom = true;
            ep.refs[1].frameNum = 1; ep.refs[1].poc[0] = ep.refs[1].poc[1] = INT32_MIN;
            detail::BitWriter w;
            w.Ue(0); w.Ue(1); w.Ue(0); w.Bits(2, 4);
            w.Bit(0); // direct_spatial_mv_pred_flag = 0 (temporal!)
            w.Bit(0); w.Bit(0); w.Bit(0); w.Se(0);
            w.Ue(1);  // mb_skip_run = 1 (B_Skip)
            w.FinishRbsp();
            std::vector<uint8_t> nal = {0x01};
            nal.insert(nal.end(), w.bytes.begin(), w.bytes.end());
            SliceNal s{nal.data(), uint32_t(nal.size())};
            ReferenceMotion rm;
            MbMotion col[1]{};
            col[0].refIdx[0][0] = 0; col[0].refSurface[0][0] = 0; col[0].mv[0][0][0] = 16; col[0].mv[0][0][1] = -16;
            rm.bySurface[1] = col;
            const auto st = decoder.Decode(ep, ScalingLists::Flat(), rm, &s, 1, picture);
            check(st == PictureStatus::ok && !picture.implicitWeights.empty(),
                  "H-2: extreme POC diffs in ImplicitWeights & DirectMotion UBSan-clean");
        }
        // FinishRecord huge negative CAVLC level (levelPrefix = 31) in I_16x16 DC with QP = 48 (qd = 8 -> shift 2).
        {
            PictureParams fp;
            fp.widthMbs = 1; fp.heightMbs = 1; fp.log2MaxFrameNum = 4; fp.picOrderCntType = 2;
            detail::BitWriter w;
            w.Ue(0); w.Ue(2); w.Ue(0); w.Bits(0, 4); w.Ue(0); w.Bit(0); w.Bit(0);
            w.Se(22); // slice QP = 26 + 22 = 48 (qpY >= 36 -> left-shift / multiply path)
            w.Ue(3);  // I_16x16_2_0_0 (DC pred, cbp = 0, still reads Intra16x16DCLevel)
            w.Ue(0);  // intra_chroma_pred_mode = 0
            w.Se(0);  // mb_qp_delta = 0
            // CAVLC Intra16x16DC (nC=0): coeff_token(tc=1, t1=0) = "000101" (len 6, bits 5).
            w.Bits(5, 6);
            // levelPrefix = 31 (31 zeros + 1), suffixSize = 28, suffix = 0xFFFFFFF (odd -> negative large level!)
            for (unsigned z = 0; z < 31; ++z) w.Bit(0);
            w.Bit(1);
            w.Bits(0x0FFFFFFFu, 28);
            // total_zeros (tc=1, max16): tz = 0 -> "1"
            w.Bit(1);
            w.FinishRbsp();
            std::vector<uint8_t> nal = {0x65};
            nal.insert(nal.end(), w.bytes.begin(), w.bytes.end());
            SliceNal s{nal.data(), uint32_t(nal.size())};
            const auto st = decoder.Decode(fp, ScalingLists::Flat(), {}, &s, 1, picture);
            check(st == PictureStatus::ok && !picture.coeffs.empty() && picture.coeffs[0] == -32768,
                  "H-2: FinishRecord huge negative DC level saturates cleanly without UB");
        }
    }

    // M-2: ParseWeights() rejects luma/chroma weight denom >= 256 (no uint8_t wrap bypass).
    {
        PictureParams wp;
        wp.widthMbs = 1; wp.heightMbs = 1; wp.log2MaxFrameNum = 4; wp.picOrderCntType = 2;
        wp.weightedPred = true;
        for (const std::pair<uint32_t, uint32_t> bad : std::vector<std::pair<uint32_t, uint32_t>>{{256u, 0u}, {0u, 257u}}) {
            detail::BitWriter w;
            w.Ue(0); w.Ue(0); w.Ue(0); w.Bits(0, 4); w.Bit(0); w.Bit(0);
            w.Ue(bad.first);
            w.Ue(bad.second);
            w.Bit(0); w.Bit(0);
            w.Se(0);
            w.FinishRbsp();
            BitReader r(w.bytes.data(), w.bytes.size());
            SliceHeader sh{};
            check(ParseSliceHeader(r, 1, 0, wp, sh) == SliceStatus::syntax_error,
                  "M-2: ParseWeights rejects denom >= 256");
        }
    }

    // L-1: BitReader null pointer & bit-count overflow guard.
    {
        BitReader rn(nullptr, 4);
        check(rn.Error() && rn.SizeBits() == 0, "L-1: BitReader(nullptr, 4) refused");
        const uint8_t b = 0xFF;
        BitReader ro(&b, SIZE_MAX / 8u + 1u);
        check(ro.Error() && ro.SizeBits() == 0, "L-1: BitReader(p, SIZE_MAX/8 + 1) refused");
        BitReader rz(nullptr, 0);
        check(!rz.Error() && rz.SizeBits() == 0, "L-1: BitReader(nullptr, 0) allowed empty");
    }

    // L-3: SplitAnnexB null/short guards and host_model ParseSps bit-depth/chroma/interlaced guards.
    {
        check(SplitAnnexB(nullptr, 10).empty(), "L-3: SplitAnnexB(nullptr, 10) empty");
        const uint8_t tiny[2] = {0, 0};
        check(SplitAnnexB(tiny, 2).empty(), "L-3: SplitAnnexB(tiny, 2) empty");

        // High-profile SPS with bit_depth_luma_minus8 = 0xFFFFFFFCu (wrapped 8+Ue to 4) or chroma_format_idc = 4.
        for (const uint32_t badChroma : {4u, 255u}) {
            std::vector<uint8_t> s;
            detail::BitWriter w;
            w.Bits(100, 8); w.Bits(0, 8); w.Bits(31, 8); w.Ue(0);
            w.Ue(badChroma); w.Ue(0); w.Ue(0); w.Bit(0); w.Bit(0);
            w.Ue(0); w.Ue(2); w.Ue(0); w.Bit(0); w.Ue(0); w.Ue(0); w.Bit(1); w.Bit(1); w.Bit(0); w.Bit(0);
            w.FinishRbsp();
            detail::AppendAnnexBNal(s, 0x67, w.bytes);
            host::StreamDecoder sd;
            check(!sd.DecodeStream(s.data(), s.size(), [](const host::OutputPicture &) {}) &&
                  sd.Stats().firstProblem == "sequence parameter set",
                  "L-3: ParseSps rejects chroma_format_idc > 3");
        }
        for (const uint32_t badBd : {7u, 0xFFFFFFF8u}) {
            std::vector<uint8_t> s;
            detail::BitWriter w;
            w.Bits(100, 8); w.Bits(0, 8); w.Bits(31, 8); w.Ue(0);
            w.Ue(1); w.Ue(badBd); w.Ue(0); w.Bit(0); w.Bit(0);
            w.Ue(0); w.Ue(2); w.Ue(0); w.Bit(0); w.Ue(0); w.Ue(0); w.Bit(1); w.Bit(1); w.Bit(0); w.Bit(0);
            w.FinishRbsp();
            detail::AppendAnnexBNal(s, 0x67, w.bytes);
            host::StreamDecoder sd;
            check(!sd.DecodeStream(s.data(), s.size(), [](const host::OutputPicture &) {}) &&
                  sd.Stats().firstProblem == "sequence parameter set",
                  "L-3: ParseSps rejects wrapped/oversized bit_depth_luma_minus8");
        }
    }

    // MoreRbspData O(1) precomputed stop-bit edge cases and deterministic byte-read bounds.
    {
        auto refMoreRbsp = [](const uint8_t *data, size_t size, size_t pos) -> bool {
            const size_t bits = size * 8u;
            if (pos >= bits) return false;
            size_t last = bits;
            while (last > pos) {
                const size_t p = last - 1u;
                if ((data[p >> 3] >> (7u - (p & 7u))) & 1u) break;
                --last;
            }
            if (last == pos) return false;
            return last - 1u > pos;
        };

        auto checkEveryPos = [&](const std::vector<uint8_t> &buf, const char *label) {
            BitReader r(buf.data(), buf.size());
            bool match = true;
            const size_t totalBits = buf.size() * 8u;
            for (size_t pos = 0; pos <= totalBits; ++pos) {
                r.SyncFrom(pos, false);
                if (r.MoreRbspData() != refMoreRbsp(buf.data(), buf.size(), pos)) {
                    match = false;
                    break;
                }
            }
            check(match, label);
        };

        // Empty slice and error-constructed readers.
        {
            BitReader emptyDefault;
            BitReader emptyNull(nullptr, 0);
            const uint8_t dummy = 0x80;
            BitReader emptyPtr(&dummy, 0);
            BitReader errNull(nullptr, 4);
            BitReader errOverflow(&dummy, SIZE_MAX / 8u + 1u);
            check(!emptyDefault.MoreRbspData() && !emptyNull.MoreRbspData() && !emptyPtr.MoreRbspData() &&
                      !errNull.MoreRbspData() && !errOverflow.MoreRbspData() &&
                      emptyNull.RbspTailScanBytes() == 0 && emptyPtr.RbspTailScanBytes() == 0,
                  "MoreRbspData: empty and error readers return false with 0 scans");
        }

        // All-zero slices of multiple sizes.
        for (const size_t zlen : {size_t(1), size_t(7), size_t(64)}) {
            std::vector<uint8_t> zeros(zlen, 0);
            checkEveryPos(zeros, "MoreRbspData: all-zero slice matches reference at every bit");
        }

        // Stop bit in the first byte (every bit position 0..7 + multi-bit patterns), with 0 and 16 trailing zeros.
        for (const uint8_t b0 : {uint8_t(0x80), uint8_t(0x40), uint8_t(0x20), uint8_t(0x10),
                                 uint8_t(0x08), uint8_t(0x04), uint8_t(0x02), uint8_t(0x01),
                                 uint8_t(0xC0), uint8_t(0xA8), uint8_t(0xFF)}) {
            for (const size_t tail : {size_t(0), size_t(16)}) {
                std::vector<uint8_t> buf(1u + tail, 0);
                buf[0] = b0;
                checkEveryPos(buf, "MoreRbspData: stop bit in first byte matches reference");
            }
        }

        // Stop bit in the last byte (every bit position 0..7), with leading zeros and leading non-zeros.
        for (const uint8_t blast : {uint8_t(0x80), uint8_t(0x40), uint8_t(0x20), uint8_t(0x10),
                                    uint8_t(0x08), uint8_t(0x04), uint8_t(0x02), uint8_t(0x01),
                                    uint8_t(0xFF)}) {
            std::vector<uint8_t> leadZero = {0x00, 0x00, blast};
            std::vector<uint8_t> leadData = {0xAB, 0xCD, blast};
            checkEveryPos(leadZero, "MoreRbspData: stop bit in last byte (leading zeros)");
            checkEveryPos(leadData, "MoreRbspData: stop bit in last byte (leading data)");
        }

        // Direct BitReader deterministic byte-read count on a 64 KiB zero tail.
        {
            constexpr size_t kZeroTail = 65536u;
            std::vector<uint8_t> tailBuf(1u + kZeroTail, 0);
            tailBuf[0] = 0xC0; // 1 payload bit + stop bit at bit 1
            BitReader r(tailBuf.data(), tailBuf.size());
            const size_t scansBefore = r.RbspTailScanBytes();
            bool okVals = true;
            for (unsigned i = 0; i < 1000u; ++i) {
                const size_t pos = i & 3u;
                r.SyncFrom(pos, false);
                if (r.MoreRbspData() != (pos < 1u)) okVals = false;
            }
            const size_t scansAfter = r.RbspTailScanBytes();
            if (scansAfter > tailBuf.size() || scansAfter != scansBefore) {
                std::fprintf(stderr, "  MoreRbspData BitReader tail scan: before=%zu after=%zu buf=%zu\n",
                             scansBefore, scansAfter, tailBuf.size());
            }
            check(okVals && scansBefore == kZeroTail + 1u && scansAfter == scansBefore,
                  "MoreRbspData: 1000 calls on 64 KiB zero tail stay O(1)");
        }

        // Build a valid 16x16 (256-MB) CAVLC IDR I-slice with and without a 64 KiB trailing zero tail,
        // and verify both direct CavlcReader::MoreData and PictureDecoder::DecodeRows scan the tail once.
        {
            constexpr uint32_t kWidthMbs = 16u;
            constexpr uint32_t kHeightMbs = 16u;
            constexpr uint32_t kMbCount = kWidthMbs * kHeightMbs;
            constexpr size_t kZeroTail = 65536u;

            // Raw CAVLC macroblock payload (256x I_16x16_2_0_0 DC-only, 0 residual).
            detail::BitWriter mbBits;
            for (uint32_t m = 0; m < kMbCount; ++m) {
                mbBits.Ue(3);  // mb_type = I_16x16_2_0_0
                mbBits.Ue(0);  // intra_chroma_pred_mode = DC
                mbBits.Se(0);  // mb_qp_delta = 0
                mbBits.Bit(1); // LumaDC coeff_token(nC=0, tc=0) = "1"
            }
            mbBits.FinishRbsp();
            std::vector<uint8_t> cavlcPadded = mbBits.bytes;
            cavlcPadded.resize(cavlcPadded.size() + kZeroTail, 0);

            BitReader cr(cavlcPadded.data(), cavlcPadded.size());
            std::vector<CavlcEdge> top(kWidthMbs);
            CavlcEdge left{};
            CavlcReader cavlc(cr, kMbCount, top.data(), left, true);
            bool cavlcOk = true;
            for (uint32_t m = 0; m < kMbCount; ++m) {
                cavlc.BeginMb(m, m % kWidthMbs, 0);
                unsigned mbType = 0, chromaMode = 0;
                int qpDelta = 0;
                int32_t dcLevels[16] = {};
                if (!cavlc.MbType(mbType) || mbType != 3u ||
                    !cavlc.IntraChromaPredMode(chromaMode) || chromaMode != 0u ||
                    !cavlc.MbQpDelta(qpDelta) || qpDelta != 0 ||
                    !cavlc.Residual(kCatLumaDc, 0, 0, 0, 15, 16, dcLevels)) {
                    cavlcOk = false;
                    break;
                }
                bool more = false;
                if (!cavlc.MoreData(false, more) || more != (m + 1u < kMbCount)) {
                    cavlcOk = false;
                    break;
                }
            }
            const size_t cavlcScans = cr.RbspTailScanBytes();
            if (cavlcScans > cavlcPadded.size()) {
                std::fprintf(stderr, "  MoreRbspData CavlcReader tail scan: scans=%zu buf=%zu\n",
                             cavlcScans, cavlcPadded.size());
            }
            check(cavlcOk && cavlcScans == kZeroTail + 1u,
                  "MoreRbspData: CavlcReader 256 MBs + 64 KiB zero tail stays O(1)");

            // Full IDR slice NAL for PictureDecoder::DecodeRows (unpadded vs +64 KiB zero tail).
            detail::BitWriter sliceW;
            sliceW.Ue(0);      // first_mb_in_slice
            sliceW.Ue(2);      // slice_type = I
            sliceW.Ue(0);      // pic_parameter_set_id
            sliceW.Bits(0, 4); // frame_num
            sliceW.Ue(0);      // idr_pic_id
            sliceW.Bit(0);     // no_output_of_prior_pics_flag
            sliceW.Bit(0);     // long_term_reference_flag
            sliceW.Se(0);      // slice_qp_delta
            for (uint32_t m = 0; m < kMbCount; ++m) {
                sliceW.Ue(3);
                sliceW.Ue(0);
                sliceW.Se(0);
                sliceW.Bit(1);
            }
            sliceW.FinishRbsp();

            std::vector<uint8_t> nalUnpadded;
            nalUnpadded.reserve(1u + sliceW.bytes.size() + 16u);
            nalUnpadded.push_back(0x65);
            unsigned zeros = 0;
            for (uint8_t b : sliceW.bytes) {
                if (zeros >= 2u && b <= 3u) { nalUnpadded.push_back(3); zeros = 0; }
                nalUnpadded.push_back(b);
                zeros = (b == 0) ? zeros + 1u : 0u;
            }
            std::vector<uint8_t> nalPadded = nalUnpadded;
            nalPadded.resize(nalPadded.size() + kZeroTail, 0);

            PictureParams pp{};
            pp.widthMbs = kWidthMbs;
            pp.heightMbs = kHeightMbs;
            pp.log2MaxFrameNum = 4;
            pp.picOrderCntType = 2;
            pp.entropyCodingMode = false; // CAVLC
            pp.picInitQpMinus26 = 0;
            pp.frameMbsOnly = true;
            pp.chromaFormatIdc = 1;
            pp.bitDepthLuma = 8;
            pp.bitDepthChroma = 8;
            pp.refPic = true;

            PictureDecoder dec;
            CompactReferenceMotion emptyRef{};
            DecodedPicture picUnpadded{}, picPadded{};
            picUnpadded.widthMbs = kWidthMbs; picUnpadded.heightMbs = kHeightMbs;
            picUnpadded.mbs.resize(kMbCount); picUnpadded.motion.resize(kMbCount);
            picPadded.widthMbs = kWidthMbs; picPadded.heightMbs = kHeightMbs;
            picPadded.mbs.resize(kMbCount); picPadded.motion.resize(kMbCount);

            MbRowPacket scratchA, scratchB;
            RowToDecodedPictureSink sinkA(picUnpadded, scratchA);
            RowToDecodedPictureSink sinkB(picPadded, scratchB);
            PictureRowSummary sumUnpadded{}, sumPadded{};

            const SliceNal sUnpadded{nalUnpadded.data(), static_cast<uint32_t>(nalUnpadded.size())};
            const SliceNal sPadded{nalPadded.data(), static_cast<uint32_t>(nalPadded.size())};
            const PictureStatus stA = dec.DecodeRows(pp, ScalingLists::Flat(), emptyRef,
                                                     &sUnpadded, 1, sinkA, nullptr, sumUnpadded);
            const PictureStatus stB = dec.DecodeRows(pp, ScalingLists::Flat(), emptyRef,
                                                     &sPadded, 1, sinkB, nullptr, sumPadded);

            const bool mbsEqual =
                picUnpadded.mbs.size() == picPadded.mbs.size() &&
                std::memcmp(picUnpadded.mbs.data(), picPadded.mbs.data(),
                            picUnpadded.mbs.size() * sizeof(MbRecord)) == 0 &&
                picUnpadded.coeffs == picPadded.coeffs &&
                picUnpadded.pcm == picPadded.pcm &&
                picUnpadded.slices.size() == picPadded.slices.size();

            if (sumPadded.rbspTailScanBytes > nalPadded.size()) {
                std::fprintf(stderr, "  MoreRbspData DecodeRows tail scan: unpadded=%llu padded=%llu nal=%zu\n",
                             static_cast<unsigned long long>(sumUnpadded.rbspTailScanBytes),
                             static_cast<unsigned long long>(sumPadded.rbspTailScanBytes),
                             nalPadded.size());
            }
            check(stA == PictureStatus::ok && stB == PictureStatus::ok &&
                      sumUnpadded.concealedMbs == 0 && sumPadded.concealedMbs == 0 &&
                      sumUnpadded.decodedSlices == 1 && sumPadded.decodedSlices == 1 &&
                      mbsEqual &&
                      sumUnpadded.rbspTailScanBytes == 1u &&
                      sumPadded.rbspTailScanBytes == kZeroTail + 1u,
                  "MoreRbspData: DecodeRows 256 MBs + 64 KiB zero tail stays O(1) and identical");
        }
    }

    std::printf("decoder limits: %u checks, %u failures\n", checks, failures);
    return failures;
}

} // namespace bc250::h264dec::tests
