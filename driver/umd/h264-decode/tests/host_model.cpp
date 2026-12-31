// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "host_model.h"
#include "../syntax/bitreader.h"
#include "../syntax/scaling.h"
#include "../syntax/slice_header.h"
#include <algorithm>
#include <string.h>

namespace bc250::h264dec::host {
namespace {

struct Sps {
    bool valid = false;
    unsigned profile = 0;
    unsigned chromaFormatIdc = 1;
    unsigned bitDepthLuma = 8, bitDepthChroma = 8;
    ScalingMatrixSyntax scaling;
    unsigned log2MaxFrameNum = 4;
    unsigned pocType = 0;
    unsigned log2MaxPocLsb = 4;
    bool deltaPicOrderAlwaysZero = false;
    int offsetForNonRefPic = 0, offsetForTopToBottomField = 0;
    unsigned numRefFramesInPocCycle = 0;
    int offsetForRefFrame[256] = {};
    unsigned maxNumRefFrames = 0;
    bool gapsAllowed = false;
    unsigned widthMbs = 0, heightMapUnits = 0;
    bool frameMbsOnly = true, mbaff = false, direct8x8 = false;
    unsigned crop[4] = {0, 0, 0, 0}; // left, right, top, bottom
};

struct Pps {
    bool valid = false;
    unsigned spsId = 0;
    bool entropy = false, bottomFieldPicOrder = false;
    unsigned numSliceGroupsMinus1 = 0;
    unsigned numRefIdxDefaultMinus1[2] = {0, 0};
    bool weightedPred = false;
    unsigned weightedBipredIdc = 0;
    int picInitQpMinus26 = 0, picInitQsMinus26 = 0, chromaQpIndexOffset = 0, secondChromaQpIndexOffset = 0;
    bool deblockingControl = false, constrainedIntra = false, redundantPicCnt = false;
    bool transform8x8 = false;
    ScalingMatrixSyntax scaling;
};

bool ParseSps(BitReader &r, Sps &s, unsigned &id) {
    s = Sps{};
    s.profile = r.Bits(8);
    r.Bits(8); // constraint flags and reserved bits
    r.Bits(8); // level_idc
    id = r.Ue();
    if (id > 31) return false;
    static const unsigned kHigh[] = {100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135};
    if (std::find(std::begin(kHigh), std::end(kHigh), s.profile) != std::end(kHigh)) {
        s.chromaFormatIdc = r.Ue();
        if (r.Error() || s.chromaFormatIdc > 3u) return false;
        if (s.chromaFormatIdc == 3) r.Bit(); // separate_colour_plane_flag
        const uint32_t bdLumaMinus8 = r.Ue();
        const uint32_t bdChromaMinus8 = r.Ue();
        if (r.Error() || bdLumaMinus8 > 6u || bdChromaMinus8 > 6u) return false;
        s.bitDepthLuma = 8u + bdLumaMinus8;
        s.bitDepthChroma = 8u + bdChromaMinus8;
        r.Bit(); // qpprime_y_zero_transform_bypass_flag
        if (r.Flag() && !ParseScalingMatrix(r, s.chromaFormatIdc != 3 ? 8u : 12u, s.scaling)) return false;
    }
    const uint32_t log2FrameMinus4 = r.Ue();
    if (r.Error() || log2FrameMinus4 > 12u) return false;
    s.log2MaxFrameNum = log2FrameMinus4 + 4u;
    s.pocType = r.Ue();
    if (s.pocType == 0) {
        const uint32_t log2PocMinus4 = r.Ue();
        if (r.Error() || log2PocMinus4 > 12u) return false;
        s.log2MaxPocLsb = log2PocMinus4 + 4u;
    } else if (s.pocType == 1) {
        s.deltaPicOrderAlwaysZero = r.Flag();
        s.offsetForNonRefPic = r.Se();
        s.offsetForTopToBottomField = r.Se();
        s.numRefFramesInPocCycle = r.Ue();
        if (s.numRefFramesInPocCycle > 255) return false;
        for (unsigned i = 0; i < s.numRefFramesInPocCycle; ++i) s.offsetForRefFrame[i] = r.Se();
    } else if (s.pocType != 2) {
        return false;
    }
    s.maxNumRefFrames = r.Ue();
    s.gapsAllowed = r.Flag();
    const uint32_t widthMinus1 = r.Ue();
    const uint32_t heightMinus1 = r.Ue();
    s.frameMbsOnly = r.Flag();
    if (!s.frameMbsOnly) s.mbaff = r.Flag();
    s.direct8x8 = r.Flag();
    if (r.Flag())
        for (auto &c : s.crop) c = r.Ue();
    if (r.Error() || widthMinus1 >= 36864u || heightMinus1 >= 36864u) return false;
    s.widthMbs = widthMinus1 + 1;
    s.heightMapUnits = heightMinus1 + 1;
    const uint64_t frameMbs = uint64_t(s.widthMbs) * s.heightMapUnits * (s.frameMbsOnly ? 1u : 2u);
    if (frameMbs > 36864u) return false;
    if (s.log2MaxFrameNum > 16 || s.log2MaxPocLsb > 16 || s.maxNumRefFrames > 16) return false;
    s.valid = true;
    return s.valid;
}

bool ParsePps(BitReader &r, Pps &p, unsigned &id) {
    p = Pps{};
    id = r.Ue();
    if (id > 255) return false;
    p.spsId = r.Ue();
    if (p.spsId > 31) return false;
    p.entropy = r.Flag();
    p.bottomFieldPicOrder = r.Flag();
    p.numSliceGroupsMinus1 = r.Ue();
    if (p.numSliceGroupsMinus1 > 0) return false; // FMO: refused by the decoder as well
    p.numRefIdxDefaultMinus1[0] = r.Ue();
    p.numRefIdxDefaultMinus1[1] = r.Ue();
    if (p.numRefIdxDefaultMinus1[0] > 31 || p.numRefIdxDefaultMinus1[1] > 31) return false;
    p.weightedPred = r.Flag();
    p.weightedBipredIdc = r.Bits(2);
    p.picInitQpMinus26 = r.Se();
    p.picInitQsMinus26 = r.Se();
    p.chromaQpIndexOffset = r.Se();
    if (p.picInitQpMinus26 < -62 || p.picInitQpMinus26 > 25 ||
        p.picInitQsMinus26 < -26 || p.picInitQsMinus26 > 25 ||
        p.chromaQpIndexOffset < -12 || p.chromaQpIndexOffset > 12) return false;
    p.deblockingControl = r.Flag();
    p.constrainedIntra = r.Flag();
    p.redundantPicCnt = r.Flag();
    p.secondChromaQpIndexOffset = p.chromaQpIndexOffset;
    if (r.MoreRbspData()) {
        p.transform8x8 = r.Flag();
        // The count of lists depends on chroma_format_idc of the SPS. The decoder refuses 4:4:4, so 4:2:0 only here.
        if (r.Flag() && !ParseScalingMatrix(r, 6u + (p.transform8x8 ? 2u : 0u), p.scaling)) return false;
        p.secondChromaQpIndexOffset = r.Se();
        if (p.secondChromaQpIndexOffset < -12 || p.secondChromaQpIndexOffset > 12) return false;
    }
    p.valid = !r.Error();
    return p.valid;
}

struct DpbFrame {
    std::shared_ptr<Frame> frame;
    std::shared_ptr<const std::vector<MbMotion>> motion; // null for a non-existing frame
    uint8_t surface = kNoSurface;
    bool shortTerm = false, longTerm = false, nonExisting = false;
    uint32_t frameNum = 0;
    uint32_t longTermFrameIdx = 0;
    int32_t poc[2] = {0, 0};
    bool Reference() const { return shortTerm || longTerm; }
};

struct PendingSlice {
    std::vector<uint8_t> nal; // from the NAL header, start code removed
};

} // namespace

struct StreamDecoder::Impl {
    Sps sps[32];
    Pps pps[256];
    PictureDecoder decoder;
    std::vector<DpbFrame> dpb; // reference frames only
    std::shared_ptr<Frame> surfaces[128];
    int maxLongTermFrameIdx = -1; // "no long-term frame indices"

    // Clause 8.2.1 state of the previous pictures.
    int32_t prevPocMsb = 0, prevPocLsb = 0;
    uint32_t prevFrameNumOffset = 0, prevFrameNum = 0, prevRefFrameNum = 0;
    bool prevMmco5 = false;

    // The picture being collected.
    std::vector<PendingSlice> slices;
    SliceHeader first;
    Pps firstPps;  // copies: a later parameter set with the same id does not change this picture
    Sps firstSps;

    // Output order (clause C.4): the pictures of one period between IDR pictures or MMCO 5, sorted by POC.
    struct Out { int32_t poc; unsigned order; std::shared_ptr<Frame> frame; unsigned crop[4]; bool unimplemented; };
    std::vector<Out> group;
    unsigned decodeOrder = 0;

    DecodeStats *stats = nullptr;
    PictureWatcher watcher; // see StreamDecoder::SetPictureWatcher
    const std::function<void(const OutputPicture &)> *sink = nullptr;

    void Problem(const std::string &s, bool unimplemented = false) {
        if (stats->firstProblem.empty() || (!unimplemented && !stats->decodeError)) stats->firstProblem = s;
        if (!unimplemented) stats->decodeError = true;
    }

    void FlushGroup() {
        std::stable_sort(group.begin(), group.end(), [](const Out &a, const Out &b) { return a.poc < b.poc; });
        for (const auto &o : group) {
            OutputPicture p;
            p.unimplemented = o.unimplemented;
            const Frame &f = *o.frame;
            if (!CropFits(f.width, f.height, o.crop)) {
                Problem("frame cropping outside the picture");
                continue;
            }
            const unsigned l = o.crop[0] * 2, r = o.crop[1] * 2, t = o.crop[2] * 2, b = o.crop[3] * 2;
            p.width = f.width - l - r;
            p.height = f.height - t - b;
            p.i420.reserve(size_t(p.width) * p.height * 3 / 2);
            // The row offsets are computed in size_t: a product of unsigned ints would wrap before it reached
            // the iterator's signed difference type.
            for (unsigned y = 0; y < p.height; ++y) {
                const size_t row = (size_t(y) + t) * f.width + l;
                p.i420.insert(p.i420.end(), f.y.begin() + row, f.y.begin() + row + p.width);
            }
            for (const auto *pl : {&f.cb, &f.cr})
                for (unsigned y = 0; y < p.height / 2; ++y) {
                    const size_t row = (size_t(y) + t / 2) * (f.width / 2) + l / 2;
                    p.i420.insert(p.i420.end(), pl->begin() + row, pl->begin() + row + p.width / 2);
                }
            (*sink)(p);
        }
        group.clear();
    }

    uint8_t FreeSurface() const {
        for (uint8_t s = 0; s < 127; ++s) {
            bool used = false;
            for (const auto &d : dpb) used = used || d.surface == s;
            if (!used) return s;
        }
        return kNoSurface;
    }

    int32_t FrameNumWrap(const DpbFrame &d, uint32_t currFrameNum, const Sps &s) const {
        return d.frameNum > currFrameNum ? int32_t(d.frameNum) - (1 << s.log2MaxFrameNum) : int32_t(d.frameNum);
    }

    // Clause 8.2.5.3.
    void SlidingWindow(uint32_t currFrameNum, const Sps &s) {
        unsigned numShort = 0, numLong = 0;
        for (const auto &d : dpb) { numShort += d.shortTerm; numLong += d.longTerm; }
        if (numShort + numLong < std::max(s.maxNumRefFrames, 1u) || numShort == 0) return;
        size_t victim = SIZE_MAX;
        for (size_t i = 0; i < dpb.size(); ++i) {
            if (!dpb[i].shortTerm) continue;
            if (victim == SIZE_MAX || FrameNumWrap(dpb[i], currFrameNum, s) < FrameNumWrap(dpb[victim], currFrameNum, s)) victim = i;
        }
        dpb[victim].shortTerm = false;
    }

    void DropUnused() {
        dpb.erase(std::remove_if(dpb.begin(), dpb.end(), [](const DpbFrame &d) { return !d.Reference(); }), dpb.end());
    }

    // Clause 8.2.5.2: frames for the gaps in frame_num.
    void FillGaps(const SliceHeader &h, const Sps &s) {
        const uint32_t maxFrameNum = 1u << s.log2MaxFrameNum;
        if (h.idr || h.frameNum == prevRefFrameNum || h.frameNum == (prevRefFrameNum + 1) % maxFrameNum) return;
        if (!s.gapsAllowed) { Problem("frame_num gap without gaps_in_frame_num_value_allowed_flag"); return; }
        const uint32_t gap = (h.frameNum + maxFrameNum - prevRefFrameNum - 1u) % maxFrameNum;
        const uint32_t keep = std::max(s.maxNumRefFrames, 1u) + 1u;
        uint32_t fn = gap > keep ? (h.frameNum + maxFrameNum - keep) % maxFrameNum : (prevRefFrameNum + 1u) % maxFrameNum;
        const uint32_t heightMbs = s.heightMapUnits * (s.frameMbsOnly ? 1u : 2u);
        while (fn != h.frameNum) {
            SlidingWindow(fn, s);
            DropUnused();
            const uint8_t surf = FreeSurface();
            if (surf == kNoSurface) { Problem("no free DPB surface for gap frame"); break; }
            DpbFrame d;
            d.frame = std::make_shared<Frame>();
            d.frame->Allocate(s.widthMbs, heightMbs);
            std::fill(d.frame->y.begin(), d.frame->y.end(), uint8_t(128));
            std::fill(d.frame->cb.begin(), d.frame->cb.end(), uint8_t(128));
            std::fill(d.frame->cr.begin(), d.frame->cr.end(), uint8_t(128));
            d.surface = surf;
            surfaces[d.surface] = d.frame;
            d.shortTerm = true;
            d.nonExisting = true;
            d.frameNum = fn;
            // POC of a non-existing frame is not used for frames (clause 8.2.5.2): leave it 0.
            dpb.push_back(d);
            prevRefFrameNum = fn;
            prevFrameNum = fn;
            fn = (fn + 1) % maxFrameNum;
        }
    }

    // Clause 8.2.1.
    void ComputePoc(const SliceHeader &h, const Sps &s, bool refPic, int32_t poc[2], uint32_t &frameNumOffset) {
        const uint32_t maxFrameNum = 1u << s.log2MaxFrameNum;
        frameNumOffset = 0;
        if (s.pocType == 0) {
            int64_t pMsb = prevPocMsb, pLsb = prevPocLsb;
            if (h.idr) { pMsb = 0; pLsb = 0; }
            const int64_t maxLsb = int64_t(1) << s.log2MaxPocLsb, lsb = int64_t(h.pocLsb);
            int64_t msb = pMsb;
            if (lsb < pLsb && pLsb - lsb >= maxLsb / 2) msb = pMsb + maxLsb;
            else if (lsb > pLsb && lsb - pLsb > maxLsb / 2) msb = pMsb - maxLsb;
            const int64_t topPoc = msb + lsb;
            poc[0] = static_cast<int32_t>(static_cast<uint32_t>(topPoc));
            poc[1] = static_cast<int32_t>(static_cast<uint32_t>(topPoc + h.deltaPocBottom));
            if (refPic) {
                prevPocMsb = static_cast<int32_t>(static_cast<uint32_t>(msb));
                prevPocLsb = static_cast<int32_t>(lsb);
            }
            return;
        }
        const uint32_t pOffset = prevMmco5 ? 0 : prevFrameNumOffset;
        if (h.idr) frameNumOffset = 0;
        else if (prevFrameNum > h.frameNum) frameNumOffset = pOffset + maxFrameNum;
        else frameNumOffset = pOffset;
        if (s.pocType == 1) {
            uint32_t absFrameNum = s.numRefFramesInPocCycle ? frameNumOffset + h.frameNum : 0;
            if (!refPic && absFrameNum > 0) --absFrameNum;
            int64_t expected = 0;
            if (absFrameNum > 0) {
                int64_t deltaPerCycle = 0;
                for (unsigned i = 0; i < s.numRefFramesInPocCycle; ++i) deltaPerCycle += s.offsetForRefFrame[i];
                const uint32_t cycle = (absFrameNum - 1) / s.numRefFramesInPocCycle;
                const uint32_t inCycle = (absFrameNum - 1) % s.numRefFramesInPocCycle;
                expected = int64_t(cycle) * deltaPerCycle;
                for (uint32_t i = 0; i <= inCycle; ++i) expected += s.offsetForRefFrame[i];
            }
            if (!refPic) expected += s.offsetForNonRefPic;
            const int64_t topPoc = expected + h.deltaPoc[0];
            poc[0] = static_cast<int32_t>(static_cast<uint32_t>(topPoc));
            poc[1] = static_cast<int32_t>(static_cast<uint32_t>(topPoc + s.offsetForTopToBottomField + h.deltaPoc[1]));
        } else {
            const uint32_t sum = frameNumOffset + h.frameNum;
            const uint32_t t = h.idr ? 0u : (refPic ? 2u * sum : 2u * sum - 1u);
            poc[0] = poc[1] = static_cast<int32_t>(t);
        }
    }

    // Clause 8.2.5.4 for frames. Returns true when operation 5 ran.
    bool Mmco(const SliceHeader &h, const Sps &s, DpbFrame &curr) {
        bool five = false;
        const int64_t currPicNum = int64_t(h.frameNum);
        for (unsigned k = 0; k < h.mmcoCount; ++k) {
            const auto &m = h.mmco[k];
            switch (m.op) {
            case 1: {
                const int64_t x = currPicNum - (int64_t(m.differenceOfPicNumsMinus1) + 1);
                for (auto &d : dpb) if (d.shortTerm && int64_t(FrameNumWrap(d, h.frameNum, s)) == x) d.shortTerm = false;
                break;
            }
            case 2:
                for (auto &d : dpb) if (d.longTerm && d.longTermFrameIdx == m.longTermPicNum) d.longTerm = false;
                break;
            case 3: {
                const int64_t x = currPicNum - (int64_t(m.differenceOfPicNumsMinus1) + 1);
                for (auto &d : dpb) if (d.longTerm && d.longTermFrameIdx == m.longTermFrameIdx) d.longTerm = false;
                for (auto &d : dpb)
                    if (d.shortTerm && int64_t(FrameNumWrap(d, h.frameNum, s)) == x) {
                        d.shortTerm = false;
                        d.longTerm = true;
                        d.longTermFrameIdx = m.longTermFrameIdx;
                    }
                break;
            }
            case 4: {
                const int64_t lim = int64_t(m.maxLongTermFrameIdxPlus1) - 1;
                maxLongTermFrameIdx = lim > 16 ? 16 : int(lim);
                for (auto &d : dpb) if (d.longTerm && int64_t(d.longTermFrameIdx) > maxLongTermFrameIdx) d.longTerm = false;
                break;
            }
            case 5:
                for (auto &d : dpb) d.shortTerm = d.longTerm = false;
                maxLongTermFrameIdx = -1;
                five = true;
                break;
            case 6:
                for (auto &d : dpb) if (d.longTerm && d.longTermFrameIdx == m.longTermFrameIdx) d.longTerm = false;
                curr.longTerm = true;
                curr.longTermFrameIdx = m.longTermFrameIdx;
                break;
            default: break;
            }
        }
        return five;
    }

    void FinishPicture() {
        if (slices.empty()) return;
        const SliceHeader &h = first;
        const Pps &p = firstPps;
        const Sps &s = firstSps;
        const bool refPic = h.nalRefIdc != 0;
        ++stats->pictures;

        if (h.idr) {
            FlushGroup();
            for (auto &d : dpb) d.shortTerm = d.longTerm = false;
            DropUnused();
            prevRefFrameNum = 0;
            maxLongTermFrameIdx = h.longTermReference ? 0 : -1;
        } else {
            FillGaps(h, s);
        }
        int32_t poc[2];
        uint32_t frameNumOffset = 0;
        ComputePoc(h, s, refPic, poc, frameNumOffset);

        PictureParams pp;
        pp.widthMbs = uint16_t(s.widthMbs);
        pp.heightMbs = uint16_t(s.heightMapUnits * (s.frameMbsOnly ? 1 : 2));
        pp.numRefFrames = uint8_t(s.maxNumRefFrames);
        pp.fieldPic = h.fieldPic;
        pp.mbaff = s.mbaff && !h.fieldPic;
        pp.chromaFormatIdc = uint8_t(s.chromaFormatIdc);
        pp.refPic = refPic;
        pp.constrainedIntraPred = p.constrainedIntra;
        pp.weightedPred = p.weightedPred;
        pp.weightedBipredIdc = uint8_t(p.weightedBipredIdc);
        pp.frameMbsOnly = s.frameMbsOnly;
        pp.transform8x8Mode = p.transform8x8;
        pp.bitDepthLuma = uint8_t(s.bitDepthLuma);
        pp.bitDepthChroma = uint8_t(s.bitDepthChroma);
        pp.currPoc[0] = poc[0];
        pp.currPoc[1] = poc[1];
        pp.picInitQsMinus26 = int8_t(p.picInitQsMinus26);
        pp.chromaQpIndexOffset = int8_t(p.chromaQpIndexOffset);
        pp.secondChromaQpIndexOffset = int8_t(p.secondChromaQpIndexOffset);
        pp.picInitQpMinus26 = int8_t(p.picInitQpMinus26);
        pp.numRefIdxL0DefaultMinus1 = uint8_t(p.numRefIdxDefaultMinus1[0]);
        pp.numRefIdxL1DefaultMinus1 = uint8_t(p.numRefIdxDefaultMinus1[1]);
        pp.frameNum = uint16_t(h.frameNum);
        pp.log2MaxFrameNum = uint8_t(s.log2MaxFrameNum);
        pp.picOrderCntType = uint8_t(s.pocType);
        pp.log2MaxPocLsb = uint8_t(s.log2MaxPocLsb);
        pp.deltaPicOrderAlwaysZero = s.deltaPicOrderAlwaysZero;
        pp.direct8x8Inference = s.direct8x8;
        pp.entropyCodingMode = p.entropy;
        pp.bottomFieldPicOrderInFramePresent = p.bottomFieldPicOrder;
        pp.numSliceGroupsMinus1 = uint8_t(p.numSliceGroupsMinus1);
        pp.deblockingFilterControlPresent = p.deblockingControl;
        pp.redundantPicCntPresent = p.redundantPicCnt;
        for (size_t i = 0; i < dpb.size() && i < kMaxRefFrames; ++i) {
            const auto &d = dpb[i];
            auto &r = pp.refs[i];
            r.surface = d.surface;
            r.longTerm = d.longTerm;
            r.usedTop = r.usedBottom = true;
            r.nonExisting = d.nonExisting;
            r.frameNum = uint16_t(d.longTerm ? d.longTermFrameIdx : d.frameNum);
            r.poc[0] = d.poc[0];
            r.poc[1] = d.poc[1];
        }
        const uint8_t surface = FreeSurface();
        pp.currSurface = surface;

        // What DXVA_Qmatrix_H264 carries: the lists after the fall-back rules.
        const ScalingLists scaling = DeriveScalingLists(s.scaling, p.scaling);
        const ScalingLists flat = ScalingLists::Flat();
        if (memcmp(&scaling, &flat, sizeof(flat)) != 0) ++stats->scaledPictures;
        std::vector<SliceNal> nals;
        for (const auto &sl : slices) nals.push_back(SliceNal{sl.nal.data(), uint32_t(sl.nal.size())});
        DecodedPicture pic;
        ReferenceMotion refMotion;
        for (const auto &d : dpb)
            if (d.motion && d.surface < 128) refMotion.bySurface[d.surface] = *d.motion;
        const PictureStatus st = decoder.Decode(pp, scaling, refMotion, nals.data(), nals.size(), pic);
        const bool unimplemented = st != PictureStatus::ok && decoder.LastReasonIsUnimplemented();
        if (st != PictureStatus::ok) {
            if (st == PictureStatus::concealed) ++stats->concealedPictures;
            else ++stats->refusedPictures;
            if (unimplemented) ++stats->unimplementedPictures;
            Problem("picture " + std::to_string(stats->pictures - 1) + ": " + PictureStatusName(st) + " (" +
                    decoder.LastReason() + ", " + std::to_string(pic.concealedMbs) + " macroblocks concealed)",
                    unimplemented);
        }
        for (const MbRecord &mb : pic.mbs)
            if (mb.flags & kMbTransform8x8) ++(mb.kind == kMbIntra8x8 ? stats->intra8x8Mbs : stats->inter8x8Mbs);

        auto frame = std::make_shared<Frame>();
        const Frame *table[128] = {};
        for (unsigned i = 0; i < 128; ++i) table[i] = surfaces[i].get();
        const Frame *conceal = nullptr;
        unsigned concealIndex = 0;
        int32_t best = INT32_MIN;
        for (const auto &d : dpb)
            if (d.shortTerm && !d.nonExisting && FrameNumWrap(d, h.frameNum, s) > best) {
                best = FrameNumWrap(d, h.frameNum, s);
                conceal = d.frame.get();
                concealIndex = d.surface;
            }
        PictureSurfaces surf;
        surf.unimplemented = unimplemented;
        surf.table = table;
        surf.count = 128;
        surf.current = surface;
        surf.conceal = conceal;
        surf.concealIndex = concealIndex;
        surf.params = &pp;
        surf.scaling = &scaling;
        surf.slices = nals.data();
        surf.sliceCount = nals.size();
        if (pic.mbs.empty()) {
            if (!pp.widthMbs || !pp.heightMbs || pp.MbCount() > 36864u) {
                slices.clear();
                return;
            }
            frame->Allocate(pp.widthMbs, pp.heightMbs);
            std::fill(frame->y.begin(), frame->y.end(), uint8_t(128));
            std::fill(frame->cb.begin(), frame->cb.end(), uint8_t(128));
            std::fill(frame->cr.begin(), frame->cr.end(), uint8_t(128));
        } else {
            Reconstruct(pic, table, 128, conceal, *frame);
            surf.reconstructed = true;
        }
        // Every installed picture, decoded or not. A store of slots needs the bytes of the ones that
        // were not decoded as well, because a later picture may reference them.
        if (watcher) watcher(pic, surf, *frame);

        // Clause 8.2.5.
        DpbFrame curr;
        curr.frame = frame;
        if (!pic.motion.empty()) curr.motion = std::make_shared<const std::vector<MbMotion>>(pic.motion);
        curr.surface = surface;
        curr.frameNum = h.frameNum;
        curr.poc[0] = poc[0];
        curr.poc[1] = poc[1];
        bool five = false;
        if (refPic) {
            if (h.idr) {
                if (h.longTermReference) { curr.longTerm = true; curr.longTermFrameIdx = 0; }
                else curr.shortTerm = true;
            } else {
                if (h.adaptiveRefPicMarking) five = Mmco(h, s, curr);
                else SlidingWindow(h.frameNum, s);
                if (!curr.longTerm) curr.shortTerm = true;
            }
        }
        int32_t outPoc = std::min(poc[0], poc[1]);
        if (five) {
            // Clause 8.2.1: after operation 5 the picture counts as POC 0 relative to itself, frame_num 0.
            const int64_t temp = std::min(poc[0], poc[1]);
            curr.poc[0] = static_cast<int32_t>(static_cast<uint32_t>(int64_t(curr.poc[0]) - temp));
            curr.poc[1] = static_cast<int32_t>(static_cast<uint32_t>(int64_t(curr.poc[1]) - temp));
            curr.frameNum = 0;
            FlushGroup();
            outPoc = 0;
            prevPocMsb = 0;
            prevPocLsb = curr.poc[0];
        }
        DropUnused();
        if (refPic && surface < 128) {
            dpb.push_back(curr);
            surfaces[surface] = frame;
            prevRefFrameNum = five ? 0 : h.frameNum;
        }
        prevMmco5 = five;
        prevFrameNumOffset = frameNumOffset;
        prevFrameNum = five ? 0 : h.frameNum;
        Out o{outPoc, decodeOrder++, frame, {}, unimplemented};
        memcpy(o.crop, s.crop, sizeof(o.crop));
        group.push_back(o);
        slices.clear();
    }
};

StreamDecoder::StreamDecoder() : m_impl(new Impl) {}
StreamDecoder::~StreamDecoder() = default;

void StreamDecoder::SetPictureWatcher(PictureWatcher watcher) { m_impl->watcher = std::move(watcher); }

bool StreamDecoder::DecodeStream(const uint8_t *data, size_t size, const std::function<void(const OutputPicture &)> &sink) {
    Impl &d = *m_impl;
    d.stats = &m_stats;
    d.sink = &sink;
    for (const NalSpan &n : SplitAnnexB(data, size)) {
        const uint8_t *nal = data + n.offset;
        Rbsp rbsp;
        if (!ExtractRbsp(nal, n.size, rbsp)) { d.Problem("NAL unit header"); continue; }
        BitReader r(rbsp.bytes.data(), rbsp.bytes.size());
        unsigned id = 0;
        // Clause 7.4.1.2.3: an SEI, a parameter set or an access unit delimiter starts the next access unit.
        if (rbsp.nalUnitType >= 6 && rbsp.nalUnitType <= 9) d.FinishPicture();
        switch (rbsp.nalUnitType) {
        case 7: {
            Sps s;
            if (ParseSps(r, s, id)) d.sps[id] = s;
            else d.Problem("sequence parameter set");
            break;
        }
        case 8: {
            Pps p;
            if (ParsePps(r, p, id) && p.spsId < 32 && d.sps[p.spsId].valid) d.pps[id] = p;
            else d.Problem("picture parameter set");
            break;
        }
        case 1:
        case 5: {
            // Peek at first_mb_in_slice and pic_parameter_set_id, then parse the header with that PPS.
            BitReader peek(rbsp.bytes.data(), rbsp.bytes.size());
            const uint32_t firstMb = peek.Ue();
            peek.Ue();
            const uint32_t ppsId = peek.Ue();
            if (peek.Error() || ppsId > 255 || !d.pps[ppsId].valid) { d.Problem("slice names an unknown PPS"); break; }
            if (firstMb == 0) d.FinishPicture();
            if (d.slices.empty()) {
                const Pps &p = d.pps[ppsId];
                const Sps &s = d.sps[p.spsId];
                PictureParams pp;
                pp.widthMbs = uint16_t(s.widthMbs);
                pp.heightMbs = uint16_t(s.heightMapUnits * (s.frameMbsOnly ? 1u : 2u));
                pp.frameMbsOnly = s.frameMbsOnly;
                pp.mbaff = s.mbaff;
                pp.chromaFormatIdc = uint8_t(s.chromaFormatIdc);
                pp.log2MaxFrameNum = uint8_t(s.log2MaxFrameNum);
                pp.picOrderCntType = uint8_t(s.pocType);
                pp.log2MaxPocLsb = uint8_t(s.log2MaxPocLsb);
                pp.deltaPicOrderAlwaysZero = s.deltaPicOrderAlwaysZero;
                pp.bottomFieldPicOrderInFramePresent = p.bottomFieldPicOrder;
                pp.redundantPicCntPresent = p.redundantPicCnt;
                pp.numRefIdxL0DefaultMinus1 = uint8_t(p.numRefIdxDefaultMinus1[0]);
                pp.numRefIdxL1DefaultMinus1 = uint8_t(p.numRefIdxDefaultMinus1[1]);
                pp.weightedPred = p.weightedPred;
                pp.weightedBipredIdc = uint8_t(p.weightedBipredIdc);
                pp.entropyCodingMode = p.entropy;
                pp.deblockingFilterControlPresent = p.deblockingControl;
                pp.picInitQpMinus26 = int8_t(p.picInitQpMinus26);
                pp.refPic = rbsp.nalRefIdc != 0;
                if (ParseSliceHeader(r, rbsp.nalUnitType, rbsp.nalRefIdc, pp, d.first) != SliceStatus::ok) {
                    d.Problem("slice header of the first slice of picture " + std::to_string(m_stats.pictures));
                    break;
                }
                d.firstPps = p;
                d.firstSps = s;
            }
            if (d.slices.size() < 36864u)
                d.slices.push_back(PendingSlice{std::vector<uint8_t>(nal, nal + n.size)});
            else
                d.Problem("too many slices in picture");
            break;
        }
        default: break;
        }
    }
    d.FinishPicture();
    d.FlushGroup();
    return m_stats.concealedPictures == 0 && m_stats.refusedPictures == 0 && m_stats.firstProblem.empty();
}

} // namespace bc250::h264dec::host
