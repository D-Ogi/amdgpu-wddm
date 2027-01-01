// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ref_lists.h"
#include <algorithm>

namespace bc250::h264dec {
namespace {

// A frame is a reference for frame decoding only when both of its fields are marked (clause 8.2.4.2.1, NOTE).
bool FrameReference(const RefFrame &f) { return f.surface != kNoSurface && f.usedTop && f.usedBottom; }

// Clause 8.2.4.1: FrameNumWrap and PicNum of a short-term frame. LongTermPicNum is LongTermFrameIdx.
int32_t PicNum(const PictureParams &pp, const RefFrame &f) {
    const int32_t maxFrameNum = 1 << pp.log2MaxFrameNum;
    const int32_t frameNum = f.frameNum;
    return frameNum > static_cast<int32_t>(pp.frameNum) ? frameNum - maxFrameNum : frameNum;
}

void InitP(const PictureParams &pp, std::vector<int> &l) {
    std::vector<int> st, lt;
    for (int i = 0; i < static_cast<int>(kMaxRefFrames); ++i) {
        const auto &f = pp.refs[i];
        if (!FrameReference(f)) continue;
        (f.longTerm ? lt : st).push_back(i);
    }
    std::stable_sort(st.begin(), st.end(), [&](int a, int b) { return PicNum(pp, pp.refs[a]) > PicNum(pp, pp.refs[b]); });
    std::stable_sort(lt.begin(), lt.end(), [&](int a, int b) { return pp.refs[a].frameNum < pp.refs[b].frameNum; });
    l = st;
    l.insert(l.end(), lt.begin(), lt.end());
}

void InitB(const PictureParams &pp, std::vector<int> &l0, std::vector<int> &l1) {
    const int32_t curr = CurrentFramePoc(pp);
    std::vector<int> before, after, lt;
    for (int i = 0; i < static_cast<int>(kMaxRefFrames); ++i) {
        const auto &f = pp.refs[i];
        if (!FrameReference(f)) continue;
        if (f.longTerm) { lt.push_back(i); continue; }
        if (f.nonExisting && pp.picOrderCntType == 0) continue; // clause 8.2.4.2.3
        (FramePoc(f) < curr ? before : after).push_back(i);
    }
    std::stable_sort(before.begin(), before.end(), [&](int a, int b) { return FramePoc(pp.refs[a]) > FramePoc(pp.refs[b]); });
    std::stable_sort(after.begin(), after.end(), [&](int a, int b) { return FramePoc(pp.refs[a]) < FramePoc(pp.refs[b]); });
    std::stable_sort(lt.begin(), lt.end(), [&](int a, int b) { return pp.refs[a].frameNum < pp.refs[b].frameNum; });
    l0 = before; l0.insert(l0.end(), after.begin(), after.end()); l0.insert(l0.end(), lt.begin(), lt.end());
    l1 = after; l1.insert(l1.end(), before.begin(), before.end()); l1.insert(l1.end(), lt.begin(), lt.end());
    if (l1.size() > 1 && l1 == l0) std::swap(l1[0], l1[1]);
}

// Clause 8.2.4.3: the modification of one list, in place over num_ref_idx_lX_active_minus1 + 2 entries as the
// standard writes it. The last entry is a scratch place: the shift drops it, and the result is the first entries.
bool Modify(const PictureParams &pp, const SliceHeader &h, unsigned list, std::vector<int> &l) {
    const int32_t maxPicNum = 1 << pp.log2MaxFrameNum; // frames
    if (h.frameNum >= static_cast<uint32_t>(maxPicNum)) return false;
    const int32_t currPicNum = static_cast<int32_t>(h.frameNum);
    int32_t picNumPred = currPicNum;
    const unsigned n = h.numRefIdxActive[list]; // num_ref_idx_lX_active_minus1 + 1
    l.resize(n + 1, -1);
    unsigned refIdx = 0;
    for (unsigned k = 0; k < h.modificationCount[list]; ++k) {
        const auto &m = h.modifications[list][k];
        if (refIdx >= n) return false;
        int pic = -1;
        bool longTerm = false;
        int32_t key = 0; // picNumLX or LongTermPicNum
        if (m.idc < 2) {
            if (m.value >= static_cast<uint32_t>(maxPicNum)) return false;
            const int32_t absDiff = static_cast<int32_t>(m.value + 1u);
            int32_t noWrap;
            if (m.idc == 0) {
                noWrap = picNumPred - absDiff;
                if (noWrap < 0) noWrap += maxPicNum;
            } else {
                noWrap = picNumPred + absDiff;
                if (noWrap >= maxPicNum) noWrap -= maxPicNum;
            }
            picNumPred = noWrap;
            key = noWrap > currPicNum ? noWrap - maxPicNum : noWrap;
        } else {
            if (m.value > 0xFFFFu) return false;
            key = static_cast<int32_t>(m.value);
            longTerm = true;
        }
        for (int i = 0; i < static_cast<int>(kMaxRefFrames); ++i) {
            const auto &f = pp.refs[i];
            if (!FrameReference(f) || f.longTerm != longTerm) continue;
            if ((longTerm ? static_cast<int32_t>(f.frameNum) : PicNum(pp, f)) == key) { pic = i; break; }
        }
        if (pic < 0) return false;
        auto matches = [&](int e) {
            if (e < 0 || pp.refs[e].longTerm != longTerm) return false;
            return (longTerm ? static_cast<int32_t>(pp.refs[e].frameNum) : PicNum(pp, pp.refs[e])) == key;
        };
        for (unsigned c = n; c > refIdx; --c) l[c] = l[c - 1];
        l[refIdx++] = pic;
        unsigned nIdx = refIdx;
        for (unsigned c = refIdx; c <= n; ++c)
            if (!matches(l[c])) l[nIdx++] = l[c];
    }
    l.resize(n);
    return true;
}

} // namespace

bool BuildRefLists(const PictureParams &pp, const SliceHeader &h, RefLists &out) {
    for (auto &l : out.list) for (auto &e : l) e = -1;
    out.count[0] = out.count[1] = 0;
    if (!ValidLog2Limits(pp) ||
        h.numRefIdxActive[0] > 32 || h.numRefIdxActive[1] > 32 ||
        h.modificationCount[0] > 32 || h.modificationCount[1] > 32)
        return false;
    out.count[0] = h.numRefIdxActive[0];
    out.count[1] = h.numRefIdxActive[1];
    if (h.IsI()) return true;
    std::vector<int> l[2];
    if (h.IsB()) InitB(pp, l[0], l[1]);
    else InitP(pp, l[0]);
    for (unsigned list = 0; list < (h.IsB() ? 2u : 1u); ++list) {
        // Clause 8.2.4.2: truncate or extend to num_ref_idx_lX_active_minus1 + 1 entries.
        l[list].resize(h.numRefIdxActive[list], -1);
        if (h.modificationFlag[list]) {
            if (!Modify(pp, h, list, l[list])) return false;
        }
        for (unsigned i = 0; i < h.numRefIdxActive[list]; ++i) out.list[list][i] = static_cast<int8_t>(l[list][i]);
    }
    return true;
}

} // namespace bc250::h264dec
