// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The macroblock layer and the derivations around it: clauses 7.3.4, 7.3.5, 8.3.1.1, 8.4.1 and 8.5.
#include "picture_decoder.h"
#include "bitreader.h"
#include "cabac_reader.h"
#include "cavlc_reader.h"
#include "entropy.h"
#include "h264_tables.h"
#include "ref_lists.h"
#include "scaling.h"
#include "slice_header.h"
#include <bit>
#include <string.h>
#include <type_traits>
#include <vector>

namespace bc250::h264dec {
using namespace bc250h264;

const char *PictureStatusName(PictureStatus s) {
    switch (s) {
    case PictureStatus::ok: return "ok";
    case PictureStatus::concealed: return "concealed";
    case PictureStatus::unsupported: return "unsupported";
    case PictureStatus::invalid: return "invalid";
    }
    return "?";
}

namespace {

// Clause 6.4.3: luma4x4BlkIdx from the 4x4 position inside the macroblock.
constexpr uint8_t kBlkAt[4][4] = {{0, 1, 4, 5}, {2, 3, 6, 7}, {8, 9, 12, 13}, {10, 11, 14, 15}};

int Clip3(int lo, int hi, int v) { return v < lo ? lo : v > hi ? hi : v; }
int64_t Clip3I64(int64_t lo, int64_t hi, int64_t v) { return v < lo ? lo : v > hi ? hi : v; }
int Median(int a, int b, int c) {
    const int mx = a > b ? a : b, mn = a < b ? a : b;
    return c > mx ? mx : c < mn ? mn : c;
}

// Clause 8.5.9: LevelScale4x4 for one scaling list, in raster order (row y, column x).
struct LevelScale4 { int32_t v[6][16]; };

void BuildLevelScale(const uint8_t list[16], LevelScale4 &out) {
    int weight[16];
    for (unsigned k = 0; k < 16; ++k) weight[kZigZag4x4[k]] = list[k]; // clause 8.5.6, frame scan
    for (unsigned m = 0; m < 6; ++m) {
        for (unsigned pos = 0; pos < 16; ++pos) {
            const unsigned i = pos >> 2, j = pos & 3;
            const unsigned cls = ((i & 1) == 0 && (j & 1) == 0) ? 0 : ((i & 1) && (j & 1)) ? 1 : 2;
            out.v[m][pos] = weight[pos] * kNormAdjust4x4[m][cls];
        }
    }
}

// Clause 8.5.9: LevelScale8x8 for one scaling list, in raster order (row i, column j).
struct LevelScale8 { int32_t v[6][64]; };

void BuildLevelScale8(const uint8_t list[64], LevelScale8 &out) {
    int weight[64];
    for (unsigned k = 0; k < 64; ++k) weight[kZigZag8x8[k]] = list[k]; // clause 8.5.7, frame scan
    for (unsigned m = 0; m < 6; ++m)
        for (unsigned pos = 0; pos < 64; ++pos)
            out.v[m][pos] = weight[pos] * kNormAdjust8x8[m][Norm8x8Class(pos >> 3, pos & 7)];
}

int ChromaQp(int qpY, int offset) {
    const int qpi = Clip3(0, 51, qpY + offset); // QpBdOffsetC is 0 for 8-bit
    return qpi < 30 ? qpi : kChromaQpFromQpi30[qpi - 30];
}

// Clause 8.4.2.3.1: w1 of the implicit mode for every pair (refIdxL0, refIdxL1) of the slice, 32 x 32 entries.
// w0 is 64 - w1, logWD 5 and both offsets 0.
void BuildImplicitWeights(const PictureParams &pp, const RefLists &lists, int16_t table[32 * 32]) {
    for (unsigned i = 0; i < 32 * 32; ++i) table[i] = 32;
    const int64_t curr = CurrentFramePoc(pp);
    for (unsigned i = 0; i < lists.count[0]; ++i) {
        for (unsigned j = 0; j < lists.count[1]; ++j) {
            const int e0 = lists.list[0][i], e1 = lists.list[1][j];
            if (e0 < 0 || e1 < 0) continue;
            const RefFrame &p0 = pp.refs[e0], &p1 = pp.refs[e1];
            const int64_t poc0 = FramePoc(p0), poc1 = FramePoc(p1);
            if (poc1 == poc0 || p0.longTerm || p1.longTerm) continue;
            const int tb = static_cast<int>(Clip3I64(-128, 127, curr - poc0));
            const int td = static_cast<int>(Clip3I64(-128, 127, poc1 - poc0));
            const int tx = (16384 + (td / 2 < 0 ? -(td / 2) : td / 2)) / td;
            const int dsf = Clip3(-1024, 1023, (tb * tx + 32) >> 6);
            if ((dsf >> 2) < -64 || (dsf >> 2) > 128) continue;
            table[i * 32 + j] = static_cast<int16_t>(dsf >> 2);
        }
    }
}

struct SliceContext {
    SliceHeader h;
    RefLists lists;
    uint32_t firstMb = 0;
    uint16_t index = 0;
};

struct ColSample {
    int mv[2];
    int refIdx;
    uint8_t surface;
};

struct FullColMotionAdapter {
    const ReferenceMotion &rm;
    using Handle = const MbMotion *;

    bool Fetch(unsigned surface, uint32_t mbCount, uint32_t addr, Handle &out) const {
        return rm.Colocated(surface, mbCount, addr, out);
    }
    ColSample Read(Handle col, unsigned x, unsigned y) const {
        ColSample c{{0, 0}, -1, kNoSurface};
        if (!col) return c;
        const unsigned q = (y >> 1) * 2u + (x >> 1), blk = kBlkAt[y][x];
        const int l = col->refIdx[0][q] >= 0 ? 0 : col->refIdx[1][q] >= 0 ? 1 : -1;
        if (l < 0) return c;
        c.mv[0] = col->mv[l][blk][0];
        c.mv[1] = col->mv[l][blk][1];
        c.refIdx = col->refIdx[l][q];
        c.surface = col->refSurface[l][q];
        return c;
    }
};

struct CompactColMotionAdapter {
    const CompactReferenceMotion &rm;
    struct Handle {
        const CompactRefMotion *pic = nullptr;
        const ColMbCompact *mb = nullptr;
    };

    bool Fetch(unsigned surface, uint32_t mbCount, uint32_t addr, Handle &out) const {
        out = {};
        if (surface >= 128 || addr >= mbCount) return false;
        const CompactRefMotion *pic = rm.bySurface[surface];
        if (!pic || pic->mbs.empty()) return true;
        if (pic->mbs.size() != mbCount) return false;
        const ColMbCompact &cm = pic->mbs[addr];
        if (cm.kind > kColFull) return false;
        if (cm.kind == kColFull && cm.fullIdx >= pic->full.size()) return false;
        out = {pic, &cm};
        return true;
    }
    ColSample Read(Handle h, unsigned x, unsigned y) const {
        ColSample c{{0, 0}, -1, kNoSurface};
        if (!h.mb || h.mb->kind == kColIntra) return c;
        if (h.mb->kind == kColUniform) {
            c.mv[0] = h.mb->u.mvx;
            c.mv[1] = h.mb->u.mvy;
            c.refIdx = h.mb->refIdx;
            c.surface = h.mb->refSurface;
            return c;
        }
        const ColMbFull &cf = h.pic->full[h.mb->fullIdx];
        const unsigned q = (y >> 1) * 2u + (x >> 1), blk = kBlkAt[y][x];
        if (cf.refIdx[q] < 0) return c;
        c.mv[0] = cf.mv[blk][0];
        c.mv[1] = cf.mv[blk][1];
        c.refIdx = cf.refIdx[q];
        c.surface = cf.refSurface[q];
        return c;
    }
};

} // namespace

// Single-row L1-resident parser state (~10 KiB touched at 1080p).
struct PictureDecoder::State {
    static constexpr unsigned kInlineMaxWidthMbs = 256;
    static constexpr unsigned kMaxMbWords = (36864u + 63u) / 64u; // 576 words (1,024 B touched at 1080p)

    alignas(64) EdgeMbState topRowInline[kInlineMaxWidthMbs];
    alignas(64) CavlcEdge cavlcTopInline[kInlineMaxWidthMbs];
    uint64_t decodedMbBits[kMaxMbWords];
    LevelScale4 scale4[6];
    LevelScale8 scale8[2];
    ScalingLists cachedScaling{};
    bool scalingReady = false;
    Rbsp rbsp;
    MbRowPacket rowPacket;

    // Fallback for pictures wider than 256 macroblocks (degenerate 1D shapes within MbCount <= 36864).
    std::vector<EdgeMbState> topRowOverflow;
    std::vector<CavlcEdge> cavlcTopOverflow;

    EdgeMbState *TopRow(unsigned widthMbs) {
        if (widthMbs <= kInlineMaxWidthMbs) [[likely]] return topRowInline;
        if (topRowOverflow.size() < widthMbs) topRowOverflow.resize(widthMbs);
        return topRowOverflow.data();
    }
    CavlcEdge *CavlcTop(unsigned widthMbs) {
        if (widthMbs <= kInlineMaxWidthMbs) [[likely]] return cavlcTopInline;
        if (cavlcTopOverflow.size() < widthMbs) cavlcTopOverflow.resize(widthMbs);
        return cavlcTopOverflow.data();
    }
    void PreparePicture(uint32_t mbCount, const ScalingLists &scaling) {
        const size_t words = (size_t(mbCount) + 63u) / 64u;
        memset(decodedMbBits, 0, words * sizeof(uint64_t));
        if (!scalingReady || memcmp(&cachedScaling, &scaling, sizeof(ScalingLists)) != 0) {
            cachedScaling = scaling;
            scalingReady = true;
            for (unsigned i = 0; i < 6; ++i) BuildLevelScale(scaling.list4x4[i], scale4[i]);
            for (unsigned i = 0; i < 2; ++i) BuildLevelScale8(scaling.list8x8[i], scale8[i]);
        }
    }
};

namespace {

// Devirtualized, single-row slice decoder.
// Commits neighbour edge state, decoded bitmap, and co-located motion only after a macroblock succeeds,
// so a failed macroblock leaves no partial state for a subsequent slice.
template<class Reader, class RowSink, class ColRef>
class SliceDecoder {
public:
    static constexpr bool kIsCabac = std::is_same_v<Reader, CabacReader>;

    SliceDecoder(PictureDecoder::State &s, const PictureParams &pp, EdgeMbState *topRow, EdgeMbState &left,
                 SliceContext &c, Reader &e, RowSink &sink, const ColRef &colRef, CompactRefMotion *outColMotion)
        : m_s(s), m_pp(pp), m_topRow(topRow), m_left(left), m_c(c), m_e(e), m_sink(sink), m_colRef(colRef),
          m_outColMotion(outColMotion), m_widthMbs(pp.widthMbs), m_mbCount(pp.MbCount()) {
        const int e0 = m_c.lists.list[0][0];
        m_ref0Surface = e0 >= 0 ? m_pp.refs[e0].surface : kNoSurface;
    }

    bool Run(const char *&reason);
    bool Unimplemented() const { return m_unimplemented; }

private:
    PictureDecoder::State &m_s;
    const PictureParams &m_pp;
    EdgeMbState *m_topRow;
    EdgeMbState &m_left;
    TopLeftCell m_topLeft{};
    SliceContext &m_c;
    Reader &m_e;
    RowSink &m_sink;
    ColRef m_colRef;
    CompactRefMotion *m_outColMotion;

    uint32_t m_widthMbs = 0;
    uint32_t m_mbCount = 0;
    uint8_t m_ref0Surface = kNoSurface;

    uint32_t m_curr = 0;
    unsigned m_mbx = 0, m_mby = 0;
    uint8_t m_avail = 0;
    bool m_unimplemented = false;
    int m_qp = 0, m_qpCb = 0, m_qpCr = 0;

    // Per-macroblock working state on the stack (not cleared on P_Skip).
    uint8_t m_order[16];
    int16_t m_curMv[2][16][2];
    int8_t m_curRef[2][4];
    int8_t m_modes[16];
    int32_t m_dc[16];
    int32_t m_luma[16][16];
    int32_t m_luma8[4][64];
    int32_t m_cdc[2][4];
    int32_t m_cac[2][4][16];
    uint8_t m_kind = kMbConcealed;
    uint8_t m_cbp = 0;
    uint8_t m_i16mode = 0;
    uint8_t m_chromaMode = 0;
    uint8_t m_chromaAcCoded = 0;
    bool m_direct16 = false;
    bool m_t8 = false;
    bool m_noSmall = true;
    bool m_hasAbsMvd = false;
    bool m_uniformL0 = false;
    bool m_uniformCol = false;
    bool m_spatialReady = false;
    bool m_directZero = false;
    int m_spatialRef[2] = {0, 0};
    int m_spatialMv[2][2] = {};

    inline void UpdateChromaQp() {
        m_qpCb = ChromaQp(m_qp, m_pp.chromaQpIndexOffset);
        m_qpCr = ChromaQp(m_qp, m_pp.secondChromaQpIndexOffset);
    }

    inline uint8_t ComputeAvailMask() const {
        const uint32_t first = m_c.firstMb;
        uint8_t a = 0;
        if (m_mbx > 0 && m_curr > first) a |= 1u;
        if (m_mby > 0) {
            const uint32_t topAddr = m_curr - m_widthMbs;
            if (topAddr >= first) a |= 2u;
            if (m_mbx + 1u < m_widthMbs && topAddr + 1u >= first) a |= 4u;
            if (m_mbx > 0 && topAddr >= first + 1u) a |= 8u;
        }
        return a;
    }

    inline uint8_t ComputeNeighbours() const {
        uint8_t nb = 0;
        if (!m_pp.constrainedIntraPred) {
            nb = m_avail;
        } else {
            if ((m_avail & 1u) && (m_left.flags & EdgeMbState::kIntra)) nb |= kIntraAvailA;
            if ((m_avail & 2u) && (m_topRow[m_mbx].flags & EdgeMbState::kIntra)) nb |= kIntraAvailB;
            if ((m_avail & 4u) && (m_topRow[m_mbx + 1u].flags & EdgeMbState::kIntra)) nb |= kIntraAvailC;
            if ((m_avail & 8u) && (m_topLeft.flags & EdgeMbState::kIntra)) nb |= kIntraAvailD;
        }
        const unsigned idc = m_c.h.disableDeblockingFilterIdc;
        if (idc != 1u) {
            nb |= kFilterInternalEdges;
            if (m_mbx > 0 && (idc == 0 || (m_avail & 1u))) nb |= kFilterLeftEdge;
            if (m_mby > 0 && (idc == 0 || (m_avail & 2u))) nb |= kFilterTopEdge;
        }
        return nb;
    }

    inline void SaveTopLeftFromTopRow() {
        if (m_mby == 0) return;
        const EdgeMbState &oldTop = m_topRow[m_mbx];
        m_topLeft.mv[0][0] = oldTop.mv[0][3][0];
        m_topLeft.mv[0][1] = oldTop.mv[0][3][1];
        m_topLeft.mv[1][0] = oldTop.mv[1][3][0];
        m_topLeft.mv[1][1] = oldTop.mv[1][3][1];
        m_topLeft.ref[0] = oldTop.ref[0][1];
        m_topLeft.ref[1] = oldTop.ref[1][1];
        m_topLeft.flags = oldTop.flags;
    }

    inline void MarkDecoded() {
        m_s.decodedMbBits[m_curr >> 6] |= uint64_t(1) << (m_curr & 63u);
    }

    inline bool IsDecoded(uint32_t addr) const {
        return ((m_s.decodedMbBits[addr >> 6] >> (addr & 63u)) & 1ull) != 0;
    }

    struct MotionNeighbour {
        bool avail;
        int ref;
        int mv[2];
    };

    MotionNeighbour FetchMotion(unsigned list, int dx, int dy, unsigned order) const {
        if (dx >= 0 && dx < 4 && dy >= 0 && dy < 4) {
            const unsigned blk = kBlkAt[dy][dx];
            if (m_order[blk] >= order) return {false, -1, {0, 0}};
            const unsigned q = (unsigned(dy) >> 1) * 2u + (unsigned(dx) >> 1);
            const int r = m_curRef[list][q];
            if (r >= 0) return {true, r, {m_curMv[list][blk][0], m_curMv[list][blk][1]}};
            return {true, -1, {0, 0}};
        }
        if (dy >= 4 || (dx >= 4 && dy >= 0)) return {false, -1, {0, 0}};
        if (dx < 0 && dy >= 0) { // Left MB (A)
            if (!(m_avail & 1u)) return {false, -1, {0, 0}};
            const int r = m_left.ref[list][unsigned(dy) >> 1];
            if (r >= 0) return {true, r, {m_left.mv[list][dy][0], m_left.mv[list][dy][1]}};
            return {true, -1, {0, 0}};
        }
        if (dy < 0 && dx >= 0 && dx < 4) { // Top MB (B)
            if (!(m_avail & 2u)) return {false, -1, {0, 0}};
            const EdgeMbState &top = m_topRow[m_mbx];
            const int r = top.ref[list][unsigned(dx) >> 1];
            if (r >= 0) return {true, r, {top.mv[list][dx][0], top.mv[list][dx][1]}};
            return {true, -1, {0, 0}};
        }
        if (dy < 0 && dx >= 4) { // Top-right MB (C)
            if (!(m_avail & 4u)) return {false, -1, {0, 0}};
            const EdgeMbState &tr = m_topRow[m_mbx + 1u];
            const int r = tr.ref[list][0];
            if (r >= 0) return {true, r, {tr.mv[list][0][0], tr.mv[list][0][1]}};
            return {true, -1, {0, 0}};
        }
        // Top-left MB (D): dx < 0 && dy < 0
        if (!(m_avail & 8u)) return {false, -1, {0, 0}};
        const int r = m_topLeft.ref[list];
        if (r >= 0) return {true, r, {m_topLeft.mv[list][0], m_topLeft.mv[list][1]}};
        return {true, -1, {0, 0}};
    }

    void PredictMv(unsigned list, int refIdx, unsigned x4, unsigned y4, unsigned w4,
                   unsigned order, unsigned shape, unsigned part, int mvp[2]) const {
        MotionNeighbour A = FetchMotion(list, int(x4) - 1, int(y4), order);
        MotionNeighbour B = FetchMotion(list, int(x4), int(y4) - 1, order);
        MotionNeighbour C = FetchMotion(list, int(x4 + w4), int(y4) - 1, order);
        if (!C.avail) C = FetchMotion(list, int(x4) - 1, int(y4) - 1, order);
        if (shape == 1u) {
            if (part == 0 && B.ref == refIdx) { mvp[0] = B.mv[0]; mvp[1] = B.mv[1]; return; }
            if (part == 1 && A.ref == refIdx) { mvp[0] = A.mv[0]; mvp[1] = A.mv[1]; return; }
        } else if (shape == 2u) {
            if (part == 0 && A.ref == refIdx) { mvp[0] = A.mv[0]; mvp[1] = A.mv[1]; return; }
            if (part == 1 && C.ref == refIdx) { mvp[0] = C.mv[0]; mvp[1] = C.mv[1]; return; }
        }
        if (!B.avail && !C.avail && A.avail) { B = A; C = A; }
        const int matches = (A.ref == refIdx) + (B.ref == refIdx) + (C.ref == refIdx);
        if (matches == 1) {
            const MotionNeighbour &m = A.ref == refIdx ? A : B.ref == refIdx ? B : C;
            mvp[0] = m.mv[0];
            mvp[1] = m.mv[1];
            return;
        }
        mvp[0] = Median(A.mv[0], B.mv[0], C.mv[0]);
        mvp[1] = Median(A.mv[1], B.mv[1], C.mv[1]);
    }

    bool PutMotion(unsigned x4, unsigned y4, unsigned list, int refIdx, int64_t mvx, int64_t mvy) {
        if (mvx < -32768 || mvx > 32767 || mvy < -32768 || mvy > 32767) return false;
        const unsigned blk = kBlkAt[y4][x4];
        const unsigned q = (y4 >> 1) * 2u + (x4 >> 1);
        m_curRef[list][q] = static_cast<int8_t>(refIdx);
        m_curMv[list][blk][0] = static_cast<int16_t>(mvx);
        m_curMv[list][blk][1] = static_cast<int16_t>(mvy);
        return true;
    }

    int NeighbourIntraMode(int dx, int dy, bool &dcFlag) const {
        if (dx >= 0 && dy >= 0) return m_modes[kBlkAt[dy][dx]];
        if (dx < 0) {
            if (!(m_avail & 1u)) { dcFlag = true; return 2; }
            if (!(m_left.flags & EdgeMbState::kIntra) && m_pp.constrainedIntraPred) { dcFlag = true; return 2; }
            const int8_t m = m_left.ipred[dy];
            return m < 0 ? 2 : m;
        }
        if (!(m_avail & 2u)) { dcFlag = true; return 2; }
        const EdgeMbState &top = m_topRow[m_mbx];
        if (!(top.flags & EdgeMbState::kIntra) && m_pp.constrainedIntraPred) { dcFlag = true; return 2; }
        const int8_t m = top.ipred[dx];
        return m < 0 ? 2 : m;
    }

    bool DecodePSkip(MbRowPacket &pkt, MbCompact &mb, const char *&reason);
    bool DecodeBSkip(MbRowPacket &pkt, MbCompact &mb, const char *&reason);
    bool DecodePL016x16(MbRowPacket &pkt, MbCompact &mb, const char *&reason);
    bool DecodeMacroblock(MbRowPacket &pkt, MbCompact &mb, const char *&reason);
    bool IntraModes4x4(const char *&reason);
    bool IntraModes8x8(const char *&reason);
    bool DirectMotion(unsigned quads, const char *&reason);
    bool InterPrediction(unsigned mbType, const char *&reason);
    bool Residual(bool intra16, unsigned cbp, std::vector<int16_t> &coeffs,
                  uint32_t &codedMask, uint32_t &nonZeroLuma, const char *&reason);
    void ScaleResidual(bool intra, std::vector<int16_t> &coeffs, uint32_t &coded, uint32_t &nonZero);
    void EmitAndCommit(MbRowPacket &pkt, MbCompact &mb, uint32_t coeffStart,
                       uint32_t codedMask, uint32_t nonZeroLuma, bool intra, bool skip, bool pcm,
                       bool qpDeltaNonZero);
};

template<class Reader, class RowSink, class ColRef>
bool SliceDecoder<Reader, RowSink, ColRef>::Run(const char *&reason) {
    const auto &h = m_c.h;
    m_qp = static_cast<int>(h.SliceQp(m_pp));
    UpdateChromaQp();
    m_curr = h.firstMbInSlice;
    if (m_curr >= m_mbCount) {
        reason = "macroblock address past the picture";
        return false;
    }
    m_mbx = m_curr % m_widthMbs;
    m_mby = m_curr / m_widthMbs;

    MbRowPacket *pkt = nullptr;
    auto flushOpenRow = [&]() {
        if (pkt && pkt->mbEnd > pkt->mbStart) m_sink.CommitRow(*pkt);
        pkt = nullptr;
    };

    for (bool more = true; more;) {
        if (m_curr >= m_mbCount) {
            flushOpenRow();
            reason = "macroblock address past the picture";
            return false;
        }
        if (IsDecoded(m_curr)) {
            flushOpenRow();
            reason = "overlapping macroblock";
            return false;
        }
        if (!pkt) {
            pkt = &m_sink.AcquireRow(static_cast<uint16_t>(m_mby), static_cast<uint16_t>(m_widthMbs),
                                     static_cast<uint16_t>(m_mbx));
        }

        m_avail = ComputeAvailMask();
        m_e.BeginMb(m_curr, m_mbx, m_avail);
        bool skipped = false;
        if (!h.IsI() && !m_e.MbSkip(skipped)) {
            flushOpenRow();
            reason = "mb_skip_run or mb_skip_flag";
            return false;
        }

        MbCompact &mb = pkt->mbs[m_mbx - pkt->mbStart];
        bool ok = true;
        if (skipped) {
            if (h.IsP()) ok = DecodePSkip(*pkt, mb, reason);
            else ok = DecodeBSkip(*pkt, mb, reason);
        } else {
            ok = DecodeMacroblock(*pkt, mb, reason);
        }
        if (!ok) {
            flushOpenRow();
            return false;
        }

        ++pkt->mbEnd;
        ++m_curr;
        ++m_mbx;
        if (m_mbx == m_widthMbs) {
            m_sink.CommitRow(*pkt);
            pkt = nullptr;
            m_mbx = 0;
            ++m_mby;
        } else if (pkt->mbEnd - pkt->mbStart == kMaxRowPacketMbs) {
            m_sink.CommitRow(*pkt);
            pkt = nullptr;
        }

        if (!m_e.MoreData(skipped, more)) {
            flushOpenRow();
            reason = "end of the slice data";
            return false;
        }
    }
    flushOpenRow();
    return true;
}

template<class Reader, class RowSink, class ColRef>
bool SliceDecoder<Reader, RowSink, ColRef>::DecodePSkip(MbRowPacket &pkt, MbCompact &mb, const char *&reason) {
    if (!m_c.h.numRefIdxActive[0] || m_ref0Surface == kNoSurface) {
        reason = "ref_idx names no reference picture";
        return false;
    }
    // Clause 8.4.1.1: P_Skip motion prediction directly from single-row edge state.
    int16_t mvx = 0, mvy = 0;
    if ((m_avail & 3u) == 3u) {
        const int rA = m_left.ref[0][0];
        const int16_t ax = rA >= 0 ? m_left.mv[0][0][0] : 0;
        const int16_t ay = rA >= 0 ? m_left.mv[0][0][1] : 0;
        const EdgeMbState &top = m_topRow[m_mbx];
        const int rB = top.ref[0][0];
        const int16_t bx = rB >= 0 ? top.mv[0][0][0] : 0;
        const int16_t by = rB >= 0 ? top.mv[0][0][1] : 0;
        const bool aZero = (rA == 0 && (ax | ay) == 0);
        const bool bZero = (rB == 0 && (bx | by) == 0);
        if (!aZero && !bZero) {
            int rC = -1;
            int16_t cx = 0, cy = 0;
            if (m_avail & 4u) {
                const EdgeMbState &tr = m_topRow[m_mbx + 1u];
                rC = tr.ref[0][0];
                if (rC >= 0) { cx = tr.mv[0][0][0]; cy = tr.mv[0][0][1]; }
            } else if (m_avail & 8u) {
                rC = m_topLeft.ref[0];
                if (rC >= 0) { cx = m_topLeft.mv[0][0]; cy = m_topLeft.mv[0][1]; }
            }
            const int matches = (rA == 0) + (rB == 0) + (rC == 0);
            if (matches == 1) {
                if (rA == 0) { mvx = ax; mvy = ay; }
                else if (rB == 0) { mvx = bx; mvy = by; }
                else { mvx = cx; mvy = cy; }
            } else {
                mvx = static_cast<int16_t>(Median(ax, bx, cx));
                mvy = static_cast<int16_t>(Median(ay, by, cy));
            }
        }
    }

    mb.kind = kMbInter;
    mb.flags = kMbFlagUniformL0;
    mb.intra16Mode = m_i16mode;
    mb.chromaMode = 0;
    mb.cbp = 0;
    mb.qpY = static_cast<uint8_t>(m_qp);
    mb.qpCb = static_cast<uint8_t>(m_qpCb);
    mb.qpCr = static_cast<uint8_t>(m_qpCr);
    mb.slice = m_c.index;
    mb.neighbours = ComputeNeighbours();
    mb.reserved0 = 0;
    mb.inter.mvx = mvx;
    mb.inter.mvy = mvy;
    mb.inter.refSurface = m_ref0Surface;
    mb.inter.refIdx = 0;
    mb.inter.motionIdx = 0;
    mb.codedMask = 0;
    mb.coeffOffset = static_cast<uint32_t>(pkt.coeffs.size());
    mb.nonZeroLuma = 0;

    SaveTopLeftFromTopRow();
    EdgeMbState edge{};
    for (unsigned k = 0; k < 4; ++k) {
        edge.mv[0][k][0] = mvx;
        edge.mv[0][k][1] = mvy;
        edge.ipred[k] = -1;
    }
    edge.ref[0][0] = edge.ref[0][1] = 0;
    edge.ref[1][0] = edge.ref[1][1] = -1;
    edge.flags = EdgeMbState::kSkip;
    m_left = edge;
    m_topRow[m_mbx] = edge;

    if constexpr (kIsCabac) m_e.OnSkipCommitted();
    else m_e.CommitSkip();
    MarkDecoded();

    if (m_outColMotion) {
        ColMbCompact cm{};
        cm.kind = kColUniform;
        cm.refSurface = m_ref0Surface;
        cm.refIdx = 0;
        cm.u.mvx = mvx;
        cm.u.mvy = mvy;
        m_outColMotion->mbs[m_curr] = cm;
    }
    return true;
}

template<class Reader, class RowSink, class ColRef>
bool SliceDecoder<Reader, RowSink, ColRef>::DecodeBSkip(MbRowPacket &pkt, MbCompact &mb, const char *&reason) {
    m_e.PrepareCodedMb();
    memset(m_order, 0, sizeof(m_order));
    memset(m_curMv, 0, sizeof(m_curMv));
    memset(m_curRef, -1, sizeof(m_curRef));
    m_kind = kMbInter;
    m_cbp = 0;
    m_chromaMode = 0;
    m_chromaAcCoded = 0;
    m_direct16 = true;
    m_t8 = false;
    m_hasAbsMvd = false;
    m_uniformL0 = false;
    m_uniformCol = false;
    m_spatialReady = false;
    if (!DirectMotion(0xFu, reason)) return false;
    const uint32_t coeffStart = static_cast<uint32_t>(pkt.coeffs.size());
    EmitAndCommit(pkt, mb, coeffStart, 0, 0, false, true, false, false);
    return true;
}

template<class Reader, class RowSink, class ColRef>
bool SliceDecoder<Reader, RowSink, ColRef>::DecodePL016x16(MbRowPacket &pkt, MbCompact &mb, const char *&reason) {
    unsigned r = 0;
    const unsigned numRef = m_c.h.numRefIdxActive[0];
    if (numRef > 1u) {
        if (!m_e.RefIdx(0, 0, 0, 4, 4, numRef, r)) { reason = "ref_idx_l0"; return false; }
    }
    if (r >= numRef || m_c.lists.list[0][r] < 0) {
        reason = "ref_idx names no reference picture";
        return false;
    }

    int mvd[2] = {0, 0};
    uint8_t absMvd[2] = {0, 0};
    if constexpr (kIsCabac) {
        if (!m_e.Mvd16x16L0(mvd, absMvd)) { reason = "mvd_l0"; return false; }
    } else {
        if (!m_e.Mvd(0, 0, 0, 4, 4, mvd)) { reason = "mvd_l0"; return false; }
    }

    // Clause 8.4.1.3: 16x16 L0 motion vector prediction directly from edge state.
    const bool availA = (m_avail & 1u) != 0;
    const bool availB = (m_avail & 2u) != 0;
    bool availC = (m_avail & 4u) != 0;
    int rA = -1, rB = -1, rC = -1;
    int ax = 0, ay = 0, bx = 0, by = 0, cx = 0, cy = 0;
    if (availA) {
        rA = m_left.ref[0][0];
        if (rA >= 0) { ax = m_left.mv[0][0][0]; ay = m_left.mv[0][0][1]; }
    }
    if (availB) {
        const EdgeMbState &top = m_topRow[m_mbx];
        rB = top.ref[0][0];
        if (rB >= 0) { bx = top.mv[0][0][0]; by = top.mv[0][0][1]; }
    }
    if (availC) {
        const EdgeMbState &tr = m_topRow[m_mbx + 1u];
        rC = tr.ref[0][0];
        if (rC >= 0) { cx = tr.mv[0][0][0]; cy = tr.mv[0][0][1]; }
    } else if (m_avail & 8u) {
        availC = true;
        rC = m_topLeft.ref[0];
        if (rC >= 0) { cx = m_topLeft.mv[0][0]; cy = m_topLeft.mv[0][1]; }
    }
    if (!availB && !availC && availA) {
        rB = rC = rA;
        bx = cx = ax;
        by = cy = ay;
    }
    const int refI = static_cast<int>(r);
    const int matches = (rA == refI) + (rB == refI) + (rC == refI);
    int mvpx, mvpy;
    if (matches == 1) {
        if (rA == refI) { mvpx = ax; mvpy = ay; }
        else if (rB == refI) { mvpx = bx; mvpy = by; }
        else { mvpx = cx; mvpy = cy; }
    } else {
        mvpx = Median(ax, bx, cx);
        mvpy = Median(ay, by, cy);
    }

    const int64_t mvx64 = int64_t(mvpx) + mvd[0];
    const int64_t mvy64 = int64_t(mvpy) + mvd[1];
    if (mvx64 < -32768 || mvx64 > 32767 || mvy64 < -32768 || mvy64 > 32767) {
        reason = "motion vector range";
        return false;
    }
    const int16_t mvx = static_cast<int16_t>(mvx64);
    const int16_t mvy = static_cast<int16_t>(mvy64);

    unsigned cbp = 0;
    if (!m_e.CodedBlockPattern(false, cbp)) { reason = "coded_block_pattern"; return false; }
    bool t8 = false;
    if ((cbp & 15u) && m_pp.transform8x8Mode) {
        if (!m_e.TransformSize8x8Flag(t8)) { reason = "transform_size_8x8_flag"; return false; }
    }

    const uint32_t coeffStart = static_cast<uint32_t>(pkt.coeffs.size());
    int delta = 0;
    uint32_t codedMask = 0, nonZeroLuma = 0;
    m_kind = kMbInter;
    m_cbp = static_cast<uint8_t>(cbp);
    m_t8 = t8;
    m_chromaAcCoded = 0;
    if (cbp) {
        if (!m_e.MbQpDelta(delta) || delta < -26 || delta > 25) { reason = "mb_qp_delta"; return false; }
        if (delta != 0) {
            m_qp = (m_qp + delta + 52) % 52;
            UpdateChromaQp();
        }
        if (!Residual(false, cbp, pkt.coeffs, codedMask, nonZeroLuma, reason)) {
            pkt.coeffs.resize(coeffStart);
            return false;
        }
        ScaleResidual(false, pkt.coeffs, codedMask, nonZeroLuma);
    }

    const int e = m_c.lists.list[0][r];
    const uint8_t refSurf = e >= 0 ? m_pp.refs[e].surface : kNoSurface;

    mb.kind = kMbInter;
    mb.flags = static_cast<uint8_t>((t8 ? kMbCompactTransform8x8 : 0u) | kMbFlagUniformL0);
    mb.intra16Mode = 0;
    mb.chromaMode = 0;
    mb.cbp = static_cast<uint8_t>(cbp);
    mb.qpY = static_cast<uint8_t>(m_qp);
    mb.qpCb = static_cast<uint8_t>(m_qpCb);
    mb.qpCr = static_cast<uint8_t>(m_qpCr);
    mb.slice = m_c.index;
    mb.neighbours = ComputeNeighbours();
    mb.reserved0 = 0;
    mb.inter.mvx = mvx;
    mb.inter.mvy = mvy;
    mb.inter.refSurface = refSurf;
    mb.inter.refIdx = static_cast<int8_t>(r);
    mb.inter.motionIdx = 0;
    mb.codedMask = codedMask;
    mb.coeffOffset = coeffStart;
    mb.nonZeroLuma = nonZeroLuma;

    SaveTopLeftFromTopRow();
    EdgeMbState &top = m_topRow[m_mbx];
    for (unsigned k = 0; k < 4; ++k) {
        top.mv[0][k][0] = m_left.mv[0][k][0] = mvx;
        top.mv[0][k][1] = m_left.mv[0][k][1] = mvy;
        top.mv[1][k][0] = m_left.mv[1][k][0] = 0;
        top.mv[1][k][1] = m_left.mv[1][k][1] = 0;
        top.ipred[k] = m_left.ipred[k] = -1;
    }
    top.ref[0][0] = top.ref[0][1] = m_left.ref[0][0] = m_left.ref[0][1] = static_cast<int8_t>(r);
    top.ref[1][0] = top.ref[1][1] = m_left.ref[1][0] = m_left.ref[1][1] = -1;
    top.pad[0] = top.pad[1] = top.pad[2] = 0;
    m_left.pad[0] = m_left.pad[1] = m_left.pad[2] = 0;

    if constexpr (kIsCabac) {
        MbSummary sum{};
        sum.cbp = static_cast<uint8_t>(cbp);
        sum.transform8x8 = t8;
        sum.qpDeltaNonZero = delta != 0;
        m_e.CommitUniformL0(sum, absMvd, r > 0, top, m_left);
    } else {
        top.flags = m_left.flags = t8 ? EdgeMbState::kTransform8x8 : 0u;
        top.cbp = m_left.cbp = static_cast<uint8_t>(cbp);
        top.chromaMode = m_left.chromaMode = 0;
        top.cbfEdge = m_left.cbfEdge = 0;
        top.cbfDcAndRefGt0 = m_left.cbfDcAndRefGt0 = 0;
        m_e.CommitCoded();
    }
    MarkDecoded();

    if (m_outColMotion) {
        ColMbCompact cm{};
        cm.kind = kColUniform;
        cm.refSurface = refSurf;
        cm.refIdx = static_cast<int8_t>(r);
        cm.u.mvx = mvx;
        cm.u.mvy = mvy;
        m_outColMotion->mbs[m_curr] = cm;
    }
    return true;
}

template<class Reader, class RowSink, class ColRef>
bool SliceDecoder<Reader, RowSink, ColRef>::DirectMotion(unsigned quads, const char *&reason) {
    const auto &L = m_c.lists;
    const int e1 = L.list[1][0];
    if (e1 < 0) { reason = "RefPicList1[0] names no reference picture"; return false; }
    const RefFrame &pic1 = m_pp.refs[e1];
    typename ColRef::Handle col{};
    if (!m_colRef.Fetch(pic1.surface, m_mbCount, m_curr, col)) {
        reason = "reference motion size";
        return false;
    }

    auto colocated = [&](unsigned x, unsigned y) -> ColSample {
        if (m_pp.direct8x8Inference) { x = (x >> 1) * 3u; y = (y >> 1) * 3u; }
        return m_colRef.Read(col, x, y);
    };

    if (m_c.h.directSpatialMvPred && !m_spatialReady) {
        auto minPositive = [](int a, int b) { return a >= 0 && b >= 0 ? (a < b ? a : b) : (a > b ? a : b); };
        for (unsigned l = 0; l < 2; ++l) {
            const MotionNeighbour nA = FetchMotion(l, -1, 0, 0);
            const MotionNeighbour nB = FetchMotion(l, 0, -1, 0);
            MotionNeighbour nC = FetchMotion(l, 4, -1, 0);
            if (!nC.avail) nC = FetchMotion(l, -1, -1, 0);
            m_spatialRef[l] = minPositive(nA.ref, minPositive(nB.ref, nC.ref));
        }
        m_directZero = m_spatialRef[0] < 0 && m_spatialRef[1] < 0;
        if (m_directZero) m_spatialRef[0] = m_spatialRef[1] = 0;
        for (unsigned l = 0; l < 2; ++l) {
            m_spatialMv[l][0] = m_spatialMv[l][1] = 0;
            if (!m_directZero && m_spatialRef[l] >= 0) PredictMv(l, m_spatialRef[l], 0, 0, 4, 0, 0, 0, m_spatialMv[l]);
        }
        m_spatialReady = true;
    }

    for (unsigned y = 0; y < 4; ++y) {
        for (unsigned x = 0; x < 4; ++x) {
            if (!(quads & (1u << ((y >> 1) * 2u + (x >> 1))))) continue;
            const ColSample c = colocated(x, y);
            if (m_c.h.directSpatialMvPred) {
                const bool colZero = !pic1.longTerm && c.refIdx == 0 && c.mv[0] >= -1 && c.mv[0] <= 1 &&
                                     c.mv[1] >= -1 && c.mv[1] <= 1;
                for (unsigned l = 0; l < 2; ++l) {
                    const int r = m_spatialRef[l];
                    const bool zero = m_directZero || r < 0 || (r == 0 && colZero);
                    PutMotion(x, y, l, r, zero ? 0 : m_spatialMv[l][0], zero ? 0 : m_spatialMv[l][1]);
                }
                continue;
            }
            int refL0 = 0;
            if (c.refIdx >= 0) {
                refL0 = -1;
                for (unsigned i = 0; i < L.count[0] && refL0 < 0; ++i)
                    if (L.list[0][i] >= 0 && m_pp.refs[L.list[0][i]].surface == c.surface) refL0 = int(i);
                if (refL0 < 0) { reason = "the co-located reference picture is not in RefPicList0"; return false; }
            }
            const int e0 = L.list[0][refL0];
            if (e0 < 0) { reason = "RefPicList0 names no reference picture"; return false; }
            const RefFrame &pic0 = m_pp.refs[e0];
            const int64_t poc0 = FramePoc(pic0), poc1 = FramePoc(pic1);
            int64_t mv0[2], mv1[2];
            if (pic0.longTerm || poc1 == poc0) {
                mv0[0] = c.mv[0]; mv0[1] = c.mv[1];
                mv1[0] = mv1[1] = 0;
            } else {
                const int tb = static_cast<int>(Clip3I64(-128, 127, int64_t(CurrentFramePoc(m_pp)) - poc0));
                const int td = static_cast<int>(Clip3I64(-128, 127, poc1 - poc0));
                const int tx = (16384 + (td / 2 < 0 ? -(td / 2) : td / 2)) / td;
                const int dsf = Clip3(-1024, 1023, (tb * tx + 32) >> 6);
                for (unsigned k = 0; k < 2; ++k) {
                    mv0[k] = (int64_t(dsf) * c.mv[k] + 128) >> 8;
                    mv1[k] = mv0[k] - c.mv[k];
                }
            }
            if (!PutMotion(x, y, 0, refL0, mv0[0], mv0[1]) || !PutMotion(x, y, 1, 0, mv1[0], mv1[1])) {
                reason = "motion vector range";
                return false;
            }
        }
    }
    return true;
}

template<class Reader, class RowSink, class ColRef>
bool SliceDecoder<Reader, RowSink, ColRef>::IntraModes4x4(const char *&reason) {
    for (unsigned blk = 0; blk < 16; ++blk) {
        const unsigned bx = kBlk4x4X[blk], by = kBlk4x4Y[blk];
        bool prevFlag = false;
        unsigned rem = 0;
        if (!m_e.IntraPredMode(prevFlag, rem)) { reason = "intra 4x4 modes"; return false; }
        bool dcFlag = false;
        const int a = NeighbourIntraMode(int(bx) - 1, int(by), dcFlag);
        const int b = NeighbourIntraMode(int(bx), int(by) - 1, dcFlag);
        const int pred = dcFlag ? 2 : (a < b ? a : b);
        const int mode = prevFlag ? pred : (int(rem) < pred ? int(rem) : int(rem) + 1);
        m_modes[blk] = static_cast<int8_t>(mode);
    }
    return true;
}

template<class Reader, class RowSink, class ColRef>
bool SliceDecoder<Reader, RowSink, ColRef>::IntraModes8x8(const char *&reason) {
    for (unsigned b8 = 0; b8 < 4; ++b8) {
        const unsigned bx = (b8 & 1u) * 2u, by = (b8 >> 1) * 2u;
        bool prevFlag = false;
        unsigned rem = 0;
        if (!m_e.IntraPredMode(prevFlag, rem)) { reason = "intra 8x8 modes"; return false; }
        bool dcFlag = false;
        const int a = NeighbourIntraMode(int(bx) - 1, int(by), dcFlag);
        const int b = NeighbourIntraMode(int(bx), int(by) - 1, dcFlag);
        const int pred = dcFlag ? 2 : (a < b ? a : b);
        const int mode = prevFlag ? pred : (int(rem) < pred ? int(rem) : int(rem) + 1);
        for (unsigned y = by; y < by + 2u; ++y)
            for (unsigned x = bx; x < bx + 2u; ++x)
                m_modes[kBlkAt[y][x]] = static_cast<int8_t>(mode);
    }
    return true;
}

template<class Reader, class RowSink, class ColRef>
bool SliceDecoder<Reader, RowSink, ColRef>::InterPrediction(unsigned mbType, const char *&reason) {
    const auto &h = m_c.h;
    const bool bSlice = h.IsB();
    enum : uint8_t { kL0 = 1, kL1 = 2, kBi = 3, kDirect = 4 };
    uint8_t pred[4] = {kL0, kL0, kL0, kL0};
    unsigned shape = 0;
    bool sub8x8 = false, refZero = false;
    if (!bSlice) {
        if (mbType >= 3u) { sub8x8 = true; refZero = mbType == 4u; }
        else shape = mbType;
    } else if (mbType == 22u) {
        sub8x8 = true;
    } else if (mbType <= 3u) {
        pred[0] = static_cast<uint8_t>(mbType);
        if (mbType == 1u) m_uniformL0 = true;
        m_uniformCol = true;
    } else {
        static const uint8_t kPairs[9][2] = {{kL0, kL0}, {kL1, kL1}, {kL0, kL1}, {kL1, kL0}, {kL0, kBi},
                                             {kL1, kBi}, {kBi, kL0}, {kBi, kL1}, {kBi, kBi}};
        shape = 1u + (mbType - 4u) % 2u;
        pred[0] = kPairs[(mbType - 4u) / 2u][0];
        pred[1] = kPairs[(mbType - 4u) / 2u][1];
    }

    unsigned subShape[4] = {0, 0, 0, 0};
    if (sub8x8) {
        for (unsigned i = 0; i < 4; ++i) {
            unsigned t = 0;
            if (!m_e.SubMbType(t) || t > (bSlice ? 12u : 3u)) { reason = "sub_mb_type"; return false; }
            if (!bSlice) { subShape[i] = t; continue; }
            static const uint8_t kPred4[6] = {kL0, kL0, kL1, kL1, kBi, kBi};
            if (t == 0) pred[i] = kDirect;
            else if (t <= 3u) pred[i] = static_cast<uint8_t>(t);
            else if (t <= 9u) { pred[i] = kPred4[t - 4u]; subShape[i] = (t - 4u) % 2u ? 2u : 1u; }
            else { pred[i] = static_cast<uint8_t>(t - 9u); subShape[i] = 3u; }
        }
        for (unsigned i = 0; i < 4; ++i)
            if (subShape[i] != 0 || (pred[i] == kDirect && !m_pp.direct8x8Inference)) m_noSmall = false;
    }

    const unsigned areas = sub8x8 ? 4u : shape ? 2u : 1u;
    static const uint8_t kArea[3][2][4] = {{{0, 0, 4, 4}, {0, 0, 0, 0}}, {{0, 0, 4, 2}, {0, 2, 4, 2}},
                                           {{0, 0, 2, 4}, {2, 0, 2, 4}}};
    auto areaOf = [&](unsigned i, unsigned a[4]) {
        if (sub8x8) { a[0] = (i & 1u) * 2u; a[1] = (i >> 1) * 2u; a[2] = a[3] = 2u; return; }
        for (unsigned k = 0; k < 4; ++k) a[k] = kArea[shape][i][k];
    };

    int refIdx[2][4] = {{-1, -1, -1, -1}, {-1, -1, -1, -1}};
    for (unsigned l = 0; l < (bSlice ? 2u : 1u); ++l) {
        const unsigned numRef = h.numRefIdxActive[l];
        for (unsigned i = 0; i < areas; ++i) {
            if (pred[i] == kDirect || !(pred[i] & (1u << l))) continue;
            unsigned r = 0;
            if (numRef > 1u && !refZero) {
                unsigned a[4];
                areaOf(i, a);
                if (!m_e.RefIdx(l, a[0], a[1], a[2], a[3], numRef, r)) {
                    reason = l ? "ref_idx_l1" : "ref_idx_l0";
                    return false;
                }
            }
            if (r >= numRef || m_c.lists.list[l][r] < 0) {
                reason = "ref_idx names no reference picture";
                return false;
            }
            refIdx[l][i] = static_cast<int>(r);
        }
    }

    struct Part { unsigned x, y, w, h, shape, part, order, area; };
    Part list[16];
    unsigned n = 0;
    if (!sub8x8) {
        for (unsigned i = 0; i < areas; ++i) {
            unsigned a[4];
            areaOf(i, a);
            list[n++] = {a[0], a[1], a[2], a[3], shape, i, i, i};
        }
    } else {
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned x0 = (i & 1u) * 2u, y0 = (i >> 1) * 2u, o = i * 4u;
            if (pred[i] == kDirect) {
                for (unsigned y = y0; y < y0 + 2u; ++y)
                    for (unsigned x = x0; x < x0 + 2u; ++x) m_order[kBlkAt[y][x]] = static_cast<uint8_t>(o);
                continue;
            }
            switch (subShape[i]) {
            case 0: list[n++] = {x0, y0, 2, 2, 0, 0, o, i}; break;
            case 1:
                list[n++] = {x0, y0, 2, 1, 0, 0, o, i};
                list[n++] = {x0, y0 + 1u, 2, 1, 0, 0, o + 1u, i};
                break;
            case 2:
                list[n++] = {x0, y0, 1, 2, 0, 0, o, i};
                list[n++] = {x0 + 1u, y0, 1, 2, 0, 0, o + 1u, i};
                break;
            default:
                list[n++] = {x0, y0, 1, 1, 0, 0, o, i};
                list[n++] = {x0 + 1u, y0, 1, 1, 0, 0, o + 1u, i};
                list[n++] = {x0, y0 + 1u, 1, 1, 0, 0, o + 2u, i};
                list[n++] = {x0 + 1u, y0 + 1u, 1, 1, 0, 0, o + 3u, i};
                break;
            }
        }
    }
    for (unsigned i = 0; i < n; ++i)
        for (unsigned y = list[i].y; y < list[i].y + list[i].h; ++y)
            for (unsigned x = list[i].x; x < list[i].x + list[i].w; ++x)
                m_order[kBlkAt[y][x]] = static_cast<uint8_t>(list[i].order);

    unsigned directQuads = 0;
    for (unsigned i = 0; i < 4; ++i)
        if (sub8x8 && pred[i] == kDirect) directQuads |= 1u << i;
    if (directQuads && !DirectMotion(directQuads, reason)) return false;

    if constexpr (kIsCabac) {
        m_e.ClearCurAbsMvd();
        m_hasAbsMvd = true;
    }

    for (unsigned l = 0; l < (bSlice ? 2u : 1u); ++l) {
        for (unsigned i = 0; i < n; ++i) {
            const Part &p = list[i];
            const int r = refIdx[l][p.area];
            if (r < 0) continue;
            int mvd[2] = {0, 0};
            if (!m_e.Mvd(l, p.x, p.y, p.w, p.h, mvd)) { reason = l ? "mvd_l1" : "mvd_l0"; return false; }
            int mvp[2];
            PredictMv(l, r, p.x, p.y, p.w, p.order, p.shape, p.part, mvp);
            for (unsigned y = p.y; y < p.y + p.h; ++y)
                for (unsigned x = p.x; x < p.x + p.w; ++x)
                    if (!PutMotion(x, y, l, r, int64_t(mvp[0]) + mvd[0], int64_t(mvp[1]) + mvd[1])) {
                        reason = "motion vector range";
                        return false;
                    }
        }
    }
    return true;
}

template<class Reader, class RowSink, class ColRef>
bool SliceDecoder<Reader, RowSink, ColRef>::Residual(bool intra16, unsigned cbp, std::vector<int16_t> &coeffs,
                                                     uint32_t &codedMask, uint32_t &nonZeroLuma,
                                                     const char *&reason) {
    const unsigned cbpLuma = cbp & 15u, cbpChroma = cbp >> 4;
    if (intra16 && !m_e.Residual(kCatLumaDc, 0, 0, 0, 15, 16, m_dc)) { reason = "Intra16x16DCLevel"; return false; }
    for (unsigned blk = 0; blk < 16; ++blk) {
        if (!(cbpLuma & (1u << (blk >> 2)))) continue;
        if (m_t8) {
            if constexpr (kIsCabac) {
                if ((blk & 3u) == 0) {
                    const auto &scale8 = m_s.scale8[m_kind == kMbInter ? 1 : 0];
                    if (!m_e.Luma8(blk >> 2, m_qp, scale8.v[m_qp % 6], coeffs, codedMask, nonZeroLuma)) {
                        reason = "LumaLevel8x8";
                        return false;
                    }
                }
            } else {
                int32_t l4[16];
                if (!m_e.Residual(kCatLuma4x4, 0, blk, 0, 15, 16, l4)) { reason = "LumaLevel8x8"; return false; }
                for (unsigned i = 0; i < 16; ++i) m_luma8[blk >> 2][4u * i + (blk & 3u)] = l4[i];
            }
        } else if (intra16) {
            if (!m_e.Residual(kCatLumaAc, 0, blk, 0, 14, 15, m_luma[blk] + 1)) {
                reason = "Intra16x16ACLevel";
                return false;
            }
        } else {
            if constexpr (kIsCabac) {
                const auto &scale = m_s.scale4[m_kind == kMbInter ? 3 : 0];
                if (!m_e.Luma4(blk, m_qp, scale.v[m_qp % 6], coeffs, codedMask, nonZeroLuma)) {
                    reason = "LumaLevel4x4";
                    return false;
                }
            } else {
                if (!m_e.Residual(kCatLuma4x4, 0, blk, 0, 15, 16, m_luma[blk])) {
                    reason = "LumaLevel4x4";
                    return false;
                }
            }
        }
    }
    if (cbpChroma) {
        for (unsigned c = 0; c < 2; ++c)
            if (!m_e.Residual(kCatChromaDc, c, 0, 0, 3, 4, m_cdc[c])) { reason = "ChromaDCLevel"; return false; }
    }
    if (cbpChroma & 2u) {
        for (unsigned c = 0; c < 2; ++c) {
            for (unsigned blk = 0; blk < 4; ++blk) {
                bool hasCoeffs = false;
                if (!m_e.ChromaAc(c, blk, m_cac[c][blk] + 1, hasCoeffs)) { reason = "ChromaACLevel"; return false; }
                if (hasCoeffs) m_chromaAcCoded |= static_cast<uint8_t>(1u << (c * 4u + blk));
            }
        }
    }
    return true;
}

template<class Reader, class RowSink, class ColRef>
void SliceDecoder<Reader, RowSink, ColRef>::ScaleResidual(bool intra, std::vector<int16_t> &coeffs,
                                                          uint32_t &coded, uint32_t &nonZero) {
    // CABAC scales non-Intra16x16 luma 4x4 and 8x8 blocks directly into coeffs during Residual().
    const bool directLuma = kIsCabac && (m_cbp & 15u) && m_kind != kMbIntra16x16;
    const int qpY = m_qp;
    const int qm = qpY % 6, qd = qpY / 6;
    int32_t d[24][16];
    int32_t d8[4][64];

    if (!directLuma && ((m_cbp & 15u) || m_kind == kMbIntra16x16)) {
        const LevelScale4 &lsY = m_s.scale4[intra ? 0 : 3];
        int64_t dcY[16] = {};
        if (m_kind == kMbIntra16x16) {
            int64_t c[16];
            for (unsigned k = 0; k < 16; ++k) c[kZigZag4x4[k]] = m_dc[k];
            int64_t f[16], t[16];
            for (unsigned i = 0; i < 4; ++i) {
                const int64_t *r = c + i * 4;
                t[i * 4 + 0] = r[0] + r[1] + r[2] + r[3];
                t[i * 4 + 1] = r[0] + r[1] - r[2] - r[3];
                t[i * 4 + 2] = r[0] - r[1] - r[2] + r[3];
                t[i * 4 + 3] = r[0] - r[1] + r[2] - r[3];
            }
            for (unsigned j = 0; j < 4; ++j) {
                f[0 * 4 + j] = t[0 * 4 + j] + t[1 * 4 + j] + t[2 * 4 + j] + t[3 * 4 + j];
                f[1 * 4 + j] = t[0 * 4 + j] + t[1 * 4 + j] - t[2 * 4 + j] - t[3 * 4 + j];
                f[2 * 4 + j] = t[0 * 4 + j] - t[1 * 4 + j] - t[2 * 4 + j] + t[3 * 4 + j];
                f[3 * 4 + j] = t[0 * 4 + j] - t[1 * 4 + j] + t[2 * 4 + j] - t[3 * 4 + j];
            }
            const int64_t ls = lsY.v[qm][0];
            for (unsigned k = 0; k < 16; ++k) {
                const int64_t prod = f[k] * ls;
                dcY[k] = qpY >= 36 ? prod * (int64_t(1) << (qd - 6))
                                   : (prod + (int64_t(1) << (5 - qd))) >> (6 - qd);
            }
        }
        for (unsigned b8 = 0; m_t8 && b8 < 4; ++b8) {
            if (!(m_cbp & (1u << b8))) continue;
            const LevelScale8 &ls8 = m_s.scale8[intra ? 0 : 1];
            int32_t c[64];
            for (unsigned k = 0; k < 64; ++k) c[kZigZag8x8[k]] = m_luma8[b8][k];
            bool any = false, anyLevel = false;
            for (unsigned pos = 0; pos < 64; ++pos) {
                const int32_t lv = c[pos];
                if (lv) anyLevel = true;
                const int64_t prod = int64_t(lv) * ls8.v[qm][pos];
                const int64_t v = qpY >= 36 ? prod * (int64_t(1) << (qd - 6))
                                            : (prod + (int64_t(1) << (5 - qd))) >> (6 - qd);
                d8[b8][pos] = static_cast<int32_t>(Clip3I64(-32768, 32767, v));
                if (d8[b8][pos]) any = true;
            }
            if (any) coded |= 0xFu << (b8 * 4u);
            if (anyLevel) nonZero |= 0xFu << (b8 * 4u);
        }
        for (unsigned blk = 0; !m_t8 && blk < 16; ++blk) {
            const bool codedGroup = (m_cbp & (1u << (blk >> 2))) != 0;
            const bool intra16 = m_kind == kMbIntra16x16;
            if (!codedGroup && !intra16) continue;
            int32_t c[16] = {};
            if (codedGroup) {
                for (unsigned k = intra16 ? 1u : 0u; k < 16; ++k) c[kZigZag4x4[k]] = m_luma[blk][k];
            }
            bool any = false, anyLevel = false;
            for (unsigned pos = 0; pos < 16; ++pos) {
                int64_t v;
                if (pos == 0 && intra16) {
                    v = dcY[kBlk4x4Y[blk] * 4u + kBlk4x4X[blk]];
                } else {
                    const int32_t lv = c[pos];
                    if (lv) anyLevel = true;
                    const int64_t prod = int64_t(lv) * lsY.v[qm][pos];
                    v = qpY >= 24 ? prod * (int64_t(1) << (qd - 4))
                                  : (prod + (int64_t(1) << (3 - qd))) >> (4 - qd);
                }
                d[blk][pos] = static_cast<int32_t>(Clip3I64(-32768, 32767, v));
                if (d[blk][pos]) any = true;
            }
            if (any) coded |= 1u << blk;
            if (anyLevel) nonZero |= 1u << blk;
        }
    }

    const unsigned cbpChroma = m_cbp >> 4;
    for (unsigned comp = 0; cbpChroma && comp < 2; ++comp) {
        const int qpc = comp ? m_qpCr : m_qpCb;
        const LevelScale4 &ls = m_s.scale4[(intra ? 1 : 4) + comp];
        const int cm = qpc % 6, cd = qpc / 6;
        const int32_t *c = m_cdc[comp];
        const int64_t f[4] = {
            int64_t(c[0]) + c[1] + c[2] + c[3], int64_t(c[0]) - c[1] + c[2] - c[3],
            int64_t(c[0]) + c[1] - c[2] - c[3], int64_t(c[0]) - c[1] - c[2] + c[3]};
        for (unsigned blk = 0; blk < 4; ++blk) {
            const unsigned index = 16u + comp * 4u + blk;
            if (!(m_chromaAcCoded & (1u << (comp * 4u + blk)))) {
                const int64_t dc = (f[blk] * ls.v[cm][0] * (int64_t(1) << cd)) >> 5;
                const int32_t v = static_cast<int32_t>(Clip3I64(-32768, 32767, dc));
                if (v) {
                    d[index][0] = v;
                    for (unsigned pos = 1; pos < 16; ++pos) d[index][pos] = 0;
                    coded |= 1u << index;
                }
                continue;
            }
            // Keep the contiguous 16-element staging buffer so vectorization is preserved for
            // both chroma and luma scaling loops.
            int32_t cc[16] = {};
            for (unsigned k = 1; k < 16; ++k) cc[kZigZag4x4[k]] = m_cac[comp][blk][k];
            bool any = false;
            for (unsigned pos = 0; pos < 16; ++pos) {
                int64_t v;
                if (pos == 0) {
                    v = (f[blk] * ls.v[cm][0] * (int64_t(1) << cd)) >> 5;
                } else {
                    const int64_t prod = int64_t(cc[pos]) * ls.v[cm][pos];
                    v = qpc >= 24 ? prod * (int64_t(1) << (cd - 4))
                                  : (prod + (int64_t(1) << (3 - cd))) >> (4 - cd);
                }
                d[index][pos] = static_cast<int32_t>(Clip3I64(-32768, 32767, v));
                if (d[index][pos]) any = true;
            }
            if (any) coded |= 1u << index;
        }
    }

    for (unsigned b = directLuma ? 16u : 0u; b < 24u; ++b) {
        if (!(coded & (1u << b))) continue;
        if (b < 16u && m_t8) {
            if ((b & 3u) == 0)
                for (unsigned pos = 0; pos < 64; ++pos) coeffs.push_back(static_cast<int16_t>(d8[b >> 2][pos]));
            continue;
        }
        for (unsigned pos = 0; pos < 16; ++pos) coeffs.push_back(static_cast<int16_t>(d[b][pos]));
    }
}

template<class Reader, class RowSink, class ColRef>
bool SliceDecoder<Reader, RowSink, ColRef>::DecodeMacroblock(MbRowPacket &pkt, MbCompact &mb, const char *&reason) {
    m_e.PrepareCodedMb();
    const auto &h = m_c.h;
    unsigned mbType = 0;
    if (!m_e.MbType(mbType)) { reason = "mb_type"; return false; }

    // Fast path for P_L0_16x16 (no 144-byte MbMotion, no absMvd grid clear).
    if (h.IsP() && mbType == 0) {
        m_i16mode = 0;
        return DecodePL016x16(pkt, mb, reason);
    }

    bool intra = h.IsI();
    if (h.IsP() && mbType >= 5u) { intra = true; mbType -= 5u; }
    if (h.IsB() && mbType >= 23u) { intra = true; mbType -= 23u; }
    if (intra ? mbType > 25u : mbType > (h.IsB() ? 22u : 4u)) { reason = "mb_type"; return false; }

    m_cbp = 0;
    m_i16mode = 0;
    m_chromaMode = 0;
    m_chromaAcCoded = 0;
    m_direct16 = false;
    m_t8 = false;
    m_noSmall = true;
    m_hasAbsMvd = false;
    m_uniformL0 = false;
    m_uniformCol = false;
    m_spatialReady = false;

    if (intra && mbType == 25u) {
        const uint32_t pcmOff = static_cast<uint32_t>(pkt.pcm.size());
        pkt.pcm.resize(size_t(pcmOff) + 384u);
        if (!m_e.PcmSamples(pkt.pcm.data() + pcmOff)) {
            pkt.pcm.resize(pcmOff);
            reason = "pcm samples";
            return false;
        }
        m_kind = kMbIntraPcm;
        EmitAndCommit(pkt, mb, pcmOff, 0, 0, true, false, true, false);
        return true;
    }

    bool intra16 = false;
    if (intra) {
        if (mbType == 0) {
            if (m_pp.transform8x8Mode && !m_e.TransformSize8x8Flag(m_t8)) {
                reason = "transform_size_8x8_flag";
                return false;
            }
            m_kind = m_t8 ? kMbIntra8x8 : kMbIntra4x4;
            if (m_t8 ? !IntraModes8x8(reason) : !IntraModes4x4(reason)) return false;
        } else {
            intra16 = true;
            m_kind = kMbIntra16x16;
            m_i16mode = static_cast<uint8_t>((mbType - 1u) % 4u);
            const unsigned chroma = ((mbType - 1u) / 4u) % 3u;
            const unsigned luma = mbType >= 13u ? 15u : 0u;
            m_cbp = static_cast<uint8_t>(luma | (chroma << 4));
        }
        unsigned cm = 0;
        if (!m_e.IntraChromaPredMode(cm)) { reason = "intra_chroma_pred_mode"; return false; }
        m_chromaMode = static_cast<uint8_t>(cm);
    } else {
        memset(m_order, 0, sizeof(m_order));
        memset(m_curMv, 0, sizeof(m_curMv));
        memset(m_curRef, -1, sizeof(m_curRef));
        m_kind = kMbInter;
        if (h.IsB() && mbType == 0) {
            m_direct16 = true;
            m_noSmall = m_pp.direct8x8Inference;
            if (!DirectMotion(0xFu, reason)) return false;
        } else if (!InterPrediction(mbType, reason)) {
            return false;
        }
    }

    if (!intra16) {
        unsigned cbp = 0;
        if (!m_e.CodedBlockPattern(intra, cbp)) { reason = "coded_block_pattern"; return false; }
        m_cbp = static_cast<uint8_t>(cbp);
        if (!intra && (m_cbp & 15u) && m_pp.transform8x8Mode && m_noSmall && !m_e.TransformSize8x8Flag(m_t8)) {
            reason = "transform_size_8x8_flag";
            return false;
        }
    }

    const uint32_t coeffStart = static_cast<uint32_t>(pkt.coeffs.size());
    int delta = 0;
    uint32_t codedMask = 0, nonZeroLuma = 0;
    if ((m_cbp & 15u) || (m_cbp >> 4) || intra16) {
        if (!m_e.MbQpDelta(delta) || delta < -26 || delta > 25) { reason = "mb_qp_delta"; return false; }
        if (delta != 0) {
            m_qp = (m_qp + delta + 52) % 52;
            UpdateChromaQp();
        }
        if (!Residual(intra16, m_cbp, pkt.coeffs, codedMask, nonZeroLuma, reason)) {
            pkt.coeffs.resize(coeffStart);
            return false;
        }
        ScaleResidual(intra, pkt.coeffs, codedMask, nonZeroLuma);
    }

    EmitAndCommit(pkt, mb, coeffStart, codedMask, nonZeroLuma, intra, false, false, delta != 0);
    return true;
}

template<class Reader, class RowSink, class ColRef>
void SliceDecoder<Reader, RowSink, ColRef>::EmitAndCommit(MbRowPacket &pkt, MbCompact &mb, uint32_t coeffStart,
                                                          uint32_t codedMask, uint32_t nonZeroLuma,
                                                          bool intra, bool skip, bool pcm, bool qpDeltaNonZero) {
    mb.kind = m_kind;
    mb.flags = m_t8 ? kMbCompactTransform8x8 : 0u;
    mb.intra16Mode = m_i16mode;
    mb.chromaMode = m_chromaMode;
    mb.cbp = m_cbp;
    mb.qpY = static_cast<uint8_t>(pcm ? 0 : m_qp);
    mb.qpCb = static_cast<uint8_t>(pcm ? ChromaQp(0, m_pp.chromaQpIndexOffset) : m_qpCb);
    mb.qpCr = static_cast<uint8_t>(pcm ? ChromaQp(0, m_pp.secondChromaQpIndexOffset) : m_qpCr);
    mb.slice = m_c.index;
    mb.neighbours = ComputeNeighbours();
    mb.reserved0 = 0;
    mb.intraModes[0] = 0;
    mb.intraModes[1] = 0;
    if (m_kind == kMbIntra4x4) {
        for (unsigned b = 0; b < 16; ++b)
            mb.intraModes[b >> 3] |= static_cast<uint32_t>(m_modes[b] & 15) << ((b & 7u) * 4u);
    } else if (m_kind == kMbIntra8x8) {
        for (unsigned b8 = 0; b8 < 4; ++b8)
            mb.intraModes[0] |= static_cast<uint32_t>(m_modes[b8 * 4u] & 15) << (b8 * 4u);
    }
    mb.codedMask = codedMask;
    mb.coeffOffset = coeffStart;
    mb.nonZeroLuma = nonZeroLuma;

    // Emit compact or full motion record.
    if (!intra) {
        if (m_uniformL0) {
            const int r0 = m_curRef[0][0];
            const int e0 = r0 >= 0 ? m_c.lists.list[0][r0] : -1;
            mb.flags |= kMbFlagUniformL0;
            mb.inter.mvx = m_curMv[0][0][0];
            mb.inter.mvy = m_curMv[0][0][1];
            mb.inter.refSurface = e0 >= 0 ? m_pp.refs[e0].surface : kNoSurface;
            mb.inter.refIdx = static_cast<int8_t>(r0);
            mb.inter.motionIdx = 0;
        } else {
            mb.flags |= kMbFlagFullMotion;
            mb.inter.motionIdx = static_cast<uint16_t>(pkt.fullMotion.size());
            MbMotion &mot = pkt.fullMotion.emplace_back();
            for (unsigned l = 0; l < 2; ++l) {
                for (unsigned blk = 0; blk < 16; ++blk) {
                    mot.mv[l][blk][0] = m_curMv[l][blk][0];
                    mot.mv[l][blk][1] = m_curMv[l][blk][1];
                }
                for (unsigned p = 0; p < 4; ++p) {
                    const int r = m_curRef[l][p];
                    mot.refIdx[l][p] = static_cast<int8_t>(r);
                    if (r >= 0) {
                        const int e = m_c.lists.list[l][r];
                        mot.refSurface[l][p] = e >= 0 ? m_pp.refs[e].surface : kNoSurface;
                    } else {
                        mot.refSurface[l][p] = kNoSurface;
                    }
                }
            }
        }
    }

    // Commit neighbour edge state (topLeft saved before overwriting topRow[m_mbx]).
    SaveTopLeftFromTopRow();
    EdgeMbState &top = m_topRow[m_mbx];
    if (intra) {
        memset(top.mv, 0, sizeof(top.mv));
        memset(m_left.mv, 0, sizeof(m_left.mv));
        top.ref[0][0] = top.ref[0][1] = top.ref[1][0] = top.ref[1][1] = -1;
        m_left.ref[0][0] = m_left.ref[0][1] = m_left.ref[1][0] = m_left.ref[1][1] = -1;
        if (m_kind == kMbIntra4x4 || m_kind == kMbIntra8x8) {
            for (unsigned k = 0; k < 4; ++k) {
                top.ipred[k] = m_modes[kBlkAt[3][k]];
                m_left.ipred[k] = m_modes[kBlkAt[k][3]];
            }
        } else {
            for (unsigned k = 0; k < 4; ++k) top.ipred[k] = m_left.ipred[k] = -1;
        }
    } else {
        for (unsigned l = 0; l < 2; ++l) {
            for (unsigned k = 0; k < 4; ++k) {
                const unsigned botBlk = kBlkAt[3][k];
                const unsigned rgtBlk = kBlkAt[k][3];
                top.mv[l][k][0] = m_curMv[l][botBlk][0];
                top.mv[l][k][1] = m_curMv[l][botBlk][1];
                m_left.mv[l][k][0] = m_curMv[l][rgtBlk][0];
                m_left.mv[l][k][1] = m_curMv[l][rgtBlk][1];
            }
            top.ref[l][0] = m_curRef[l][2];
            top.ref[l][1] = m_curRef[l][3];
            m_left.ref[l][0] = m_curRef[l][1];
            m_left.ref[l][1] = m_curRef[l][3];
        }
        for (unsigned k = 0; k < 4; ++k) top.ipred[k] = m_left.ipred[k] = -1;
    }
    top.pad[0] = top.pad[1] = top.pad[2] = 0;
    m_left.pad[0] = m_left.pad[1] = m_left.pad[2] = 0;

    MbSummary sum;
    sum.skip = skip;
    sum.pcm = pcm;
    sum.intra = intra;
    sum.intraNxN = m_kind == kMbIntra4x4 || m_kind == kMbIntra8x8;
    sum.cbp = m_cbp;
    sum.chromaMode = m_chromaMode;
    sum.qpDeltaNonZero = qpDeltaNonZero;
    sum.direct16 = m_direct16;
    sum.transform8x8 = m_t8;

    if constexpr (kIsCabac) {
        if (pcm) {
            memset(top.absMvd, 0, sizeof(top.absMvd));
            memset(m_left.absMvd, 0, sizeof(m_left.absMvd));
            top.flags = m_left.flags = EdgeMbState::kPcm | EdgeMbState::kIntra;
            top.cbp = m_left.cbp = 0;
            top.chromaMode = m_left.chromaMode = 0;
            top.cbfEdge = m_left.cbfEdge = 0;
            top.cbfDcAndRefGt0 = m_left.cbfDcAndRefGt0 = 0;
            m_e.OnPcmCommitted();
        } else {
            m_e.CommitCoded(sum, m_hasAbsMvd, top, m_left);
        }
    } else {
        uint8_t f = 0;
        if (skip) f |= EdgeMbState::kSkip;
        if (pcm) f |= EdgeMbState::kPcm;
        if (intra) f |= EdgeMbState::kIntra;
        if (intra && !pcm && !sum.intraNxN) f |= EdgeMbState::kIntra16;
        if (sum.intraNxN) f |= EdgeMbState::kIntraNxN;
        if (m_t8) f |= EdgeMbState::kTransform8x8;
        if (m_direct16) f |= EdgeMbState::kDirect16;
        top.flags = m_left.flags = f;
        top.cbp = m_left.cbp = m_cbp;
        top.chromaMode = m_left.chromaMode = m_chromaMode;
        top.cbfEdge = m_left.cbfEdge = 0;
        top.cbfDcAndRefGt0 = m_left.cbfDcAndRefGt0 = 0;
        if (pcm) m_e.CommitPcm();
        else if (skip) m_e.CommitSkip();
        else m_e.CommitCoded();
    }

    MarkDecoded();

    // Write compact co-located motion only for reference pictures.
    if (m_outColMotion) {
        if (intra) {
            ColMbCompact cm{};
            cm.kind = kColIntra;
            cm.refSurface = kNoSurface;
            cm.refIdx = -1;
            m_outColMotion->mbs[m_curr] = cm;
        } else if (m_uniformL0 || m_uniformCol) {
            const int l = m_curRef[0][0] >= 0 ? 0 : m_curRef[1][0] >= 0 ? 1 : -1;
            ColMbCompact cm{};
            if (l < 0) {
                cm.kind = kColIntra;
                cm.refSurface = kNoSurface;
                cm.refIdx = -1;
            } else {
                const int r = m_curRef[l][0];
                const int e = m_c.lists.list[l][r];
                cm.kind = kColUniform;
                cm.refSurface = e >= 0 ? m_pp.refs[e].surface : kNoSurface;
                cm.refIdx = static_cast<int8_t>(r);
                cm.u.mvx = m_curMv[l][0][0];
                cm.u.mvy = m_curMv[l][0][1];
            }
            m_outColMotion->mbs[m_curr] = cm;
        } else {
            ColMbFull cf{};
            for (unsigned q = 0; q < 4; ++q) {
                const int l = m_curRef[0][q] >= 0 ? 0 : m_curRef[1][q] >= 0 ? 1 : -1;
                if (l < 0) {
                    cf.refIdx[q] = -1;
                    cf.refSurface[q] = kNoSurface;
                } else {
                    const int r = m_curRef[l][q];
                    const int e = m_c.lists.list[l][r];
                    cf.refIdx[q] = static_cast<int8_t>(r);
                    cf.refSurface[q] = e >= 0 ? m_pp.refs[e].surface : kNoSurface;
                    for (unsigned sub = 0; sub < 4; ++sub) {
                        const unsigned blk = q * 4u + sub;
                        cf.mv[blk][0] = m_curMv[l][blk][0];
                        cf.mv[blk][1] = m_curMv[l][blk][1];
                    }
                }
            }
            const uint32_t fullIdx = static_cast<uint32_t>(m_outColMotion->full.size());
            m_outColMotion->full.push_back(cf);
            ColMbCompact cm{};
            cm.kind = kColFull;
            cm.refSurface = kNoSurface;
            cm.refIdx = -1;
            cm.fullIdx = fullIdx;
            m_outColMotion->mbs[m_curr] = cm;
        }
    }
}

template<class RowSink, class ColRef>
void DecodeSlicesCore(PictureDecoder::State &s, const PictureParams &pp, const ScalingLists &scaling,
                      const ColRef &colRef, const SliceNal *slices, size_t count,
                      RowSink &sink, CompactRefMotion *outColMotion,
                      uint32_t &decodedSlices, uint32_t &failedSlices, uint32_t &skippedSlices,
                      uint64_t &rbspTailScanBytes, const char *&reason, bool &unimplemented) {
    const uint32_t n = pp.MbCount();
    s.PreparePicture(n, scaling);
    EdgeMbState *topRow = s.TopRow(pp.widthMbs);
    CavlcEdge *cavlcTop = pp.entropyCodingMode ? nullptr : s.CavlcTop(pp.widthMbs);

    uint16_t sliceIndex = 0;
    const size_t maxSlices = n;
    const size_t limit = count < maxSlices ? count : maxSlices;
    int16_t implicitBuf[32 * 32];

    for (size_t i = 0; i < limit; ++i) {
        if (!ExtractRbsp(slices[i].data, slices[i].size, s.rbsp)) { ++failedSlices; continue; }
        BitReader r(s.rbsp.bytes.data(), s.rbsp.bytes.size());
        struct TailScanAccum {
            const BitReader &reader;
            uint64_t &total;
            ~TailScanAccum() { total += reader.RbspTailScanBytes(); }
        } tailAccum{r, rbspTailScanBytes};
        SliceContext c;
        const SliceStatus st = ParseSliceHeader(r, s.rbsp.nalUnitType, s.rbsp.nalRefIdc, pp, c.h);
        if (st != SliceStatus::ok) {
            ++failedSlices;
            if (!*reason) {
                reason = st == SliceStatus::unsupported ? "slice type or NAL type" : "slice header";
                unimplemented = st == SliceStatus::unsupported;
            }
            continue;
        }
        if (c.h.redundantPicCnt > 0) { ++skippedSlices; continue; }
        if (c.h.sliceType == kSliceSP || c.h.sliceType == kSliceSI) {
            ++failedSlices;
            if (!*reason) reason = "SP or SI slice";
            continue;
        }
        if (!BuildRefLists(pp, c.h, c.lists)) {
            ++failedSlices;
            if (!*reason) reason = "reference list modification";
            continue;
        }
        c.firstMb = c.h.firstMbInSlice;
        c.index = sliceIndex++;

        SliceRecord sr{};
        sr.sliceType = c.h.sliceType;
        sr.disableDeblockingFilterIdc = static_cast<uint8_t>(c.h.disableDeblockingFilterIdc);
        sr.filterOffsetA = static_cast<int8_t>(c.h.sliceAlphaC0OffsetDiv2 * 2);
        sr.filterOffsetB = static_cast<int8_t>(c.h.sliceBetaOffsetDiv2 * 2);
        sr.chromaQpIndexOffset = pp.chromaQpIndexOffset;
        sr.secondChromaQpIndexOffset = pp.secondChromaQpIndexOffset;
        sr.weightMode = kWeightDefault;
        const int16_t *implicitPtr = nullptr;
        size_t implicitCount = 0;
        if (c.h.hasWeightTable) {
            sr.weightMode = kWeightExplicit;
            sr.lumaLog2Wd = c.h.lumaLog2WeightDenom;
            sr.chromaLog2Wd = c.h.chromaLog2WeightDenom;
            for (unsigned l = 0; l < (c.h.IsB() ? 2u : 1u); ++l) {
                for (unsigned i2 = 0; i2 < c.h.numRefIdxActive[l]; ++i2) {
                    const auto &w = c.h.weights[l][i2];
                    sr.weights[l][i2][0][0] = w.lumaWeight;
                    sr.weights[l][i2][0][1] = w.lumaOffset;
                    for (unsigned j = 0; j < 2; ++j) {
                        sr.weights[l][i2][1 + j][0] = w.chromaWeight[j];
                        sr.weights[l][i2][1 + j][1] = w.chromaOffset[j];
                    }
                }
            }
        } else if (c.h.IsB() && pp.weightedBipredIdc == 2) {
            sr.weightMode = kWeightImplicit;
            BuildImplicitWeights(pp, c.lists, implicitBuf);
            implicitPtr = implicitBuf;
            implicitCount = 32 * 32;
        }
        sink.OnSliceHeader(sr, implicitPtr, implicitCount);

        EdgeMbState left{};
        const char *why = "";
        bool ok = false, sliceUnimpl = false;
        if (pp.entropyCodingMode) {
            CabacReader reader(r, topRow, left, c.h);
            if (reader.Start(static_cast<int>(c.h.SliceQp(pp)))) {
                SliceDecoder<CabacReader, RowSink, ColRef> d(s, pp, topRow, left, c, reader, sink, colRef, outColMotion);
                ok = d.Run(why);
                sliceUnimpl = d.Unimplemented();
            } else {
                why = "cabac_alignment_one_bit or the CABAC initialisation";
            }
        } else {
            CavlcEdge cavlcLeft{};
            CavlcReader reader(r, n, cavlcTop, cavlcLeft, c.h.IsI());
            SliceDecoder<CavlcReader, RowSink, ColRef> d(s, pp, topRow, left, c, reader, sink, colRef, outColMotion);
            ok = d.Run(why);
            sliceUnimpl = d.Unimplemented();
        }
        if (ok) {
            ++decodedSlices;
        } else {
            ++failedSlices;
            if (!*reason) { reason = why; unimplemented = sliceUnimpl; }
        }
    }
    if (count > maxSlices) {
        const size_t excess = count - maxSlices;
        const uint32_t room = UINT32_MAX - failedSlices;
        failedSlices += static_cast<uint32_t>(excess > room ? room : excess);
        if (!*reason) reason = "too many slices";
    }
}

uint32_t CountConcealedMbs(uint32_t mbCount, const uint64_t *decodedMbBits) {
    uint32_t decoded = 0;
    const uint32_t fullWords = mbCount >> 6;
    for (uint32_t w = 0; w < fullWords; ++w)
        decoded += static_cast<uint32_t>(std::popcount(decodedMbBits[w]));
    const uint32_t rem = mbCount & 63u;
    if (rem) {
        const uint64_t mask = (uint64_t(1) << rem) - 1ull;
        decoded += static_cast<uint32_t>(std::popcount(decodedMbBits[fullWords] & mask));
    }
    return mbCount - decoded;
}

const char *CheckUnsupportedPicture(const PictureParams &pp) {
    if (pp.fieldPic || pp.mbaff || !pp.frameMbsOnly) return "field or MBAFF coding";
    if (pp.chromaFormatIdc != 1) return "chroma format other than 4:2:0";
    if (pp.bitDepthLuma != 8 || pp.bitDepthChroma != 8) return "bit depth above 8";
    if (pp.numSliceGroupsMinus1 > 0) return "slice groups (FMO)";
    return nullptr;
}

} // namespace

PictureDecoder::PictureDecoder() : m_state(new State()) {}
PictureDecoder::~PictureDecoder() { delete m_state; }

PictureStatus PictureDecoder::Decode(const PictureParams &pp, const ScalingLists &scaling, const ReferenceMotion &motion,
                                     const SliceNal *slices, size_t count, DecodedPicture &out) {
    m_reason = "";
    m_unimplemented = false;
    const bool validSize = pp.widthMbs && pp.heightMbs && pp.MbCount() <= 36864;
    if (!validSize || !pp.ValidReferenceCounts() || !ValidLog2Limits(pp) || (count && !slices)) {
        out = DecodedPicture{};
        m_reason = !validSize ? "picture size"
                 : !pp.ValidReferenceCounts() ? "reference index count"
                 : !ValidLog2Limits(pp) ? "log2 frame or POC limit"
                 : "slice array";
        return PictureStatus::invalid;
    }
    if (out.widthMbs != pp.widthMbs || out.heightMbs != pp.heightMbs) {
        out = DecodedPicture{};
    } else {
        out.coeffs.clear();
        out.pcm.clear();
        out.slices.clear();
        out.implicitWeights.clear();
        out.concealedMbs = out.decodedSlices = out.failedSlices = out.skippedSlices = 0;
    }
    out.widthMbs = pp.widthMbs;
    out.heightMbs = pp.heightMbs;
    const uint32_t n = pp.MbCount();
    out.mbs.resize(n);
    out.motion.resize(n);

    if (const char *unsupported = CheckUnsupportedPicture(pp)) {
        for (auto &r : out.mbs) { r = MbRecord{}; r.kind = kMbConcealed; }
        for (auto &m : out.motion) FillDefaultMotion(m);
        m_reason = unsupported;
        m_unimplemented = true;
        out.concealedMbs = n;
        return PictureStatus::unsupported;
    }

    State &s = *m_state;
    RowToDecodedPictureSink sink(out, s.rowPacket);
    FullColMotionAdapter colAdapter{motion};
    uint64_t tailScanBytes = 0;
    DecodeSlicesCore(s, pp, scaling, colAdapter, slices, count, sink, nullptr,
                     out.decodedSlices, out.failedSlices, out.skippedSlices, tailScanBytes, m_reason, m_unimplemented);

    const uint32_t concealed = CountConcealedMbs(n, s.decodedMbBits);
    if (concealed) {
        sink.FillConcealed(n, s.decodedMbBits);
        return PictureStatus::concealed;
    }
    out.concealedMbs = 0;
    return PictureStatus::ok;
}

PictureStatus PictureDecoder::DecodeRows(const PictureParams &pp, const ScalingLists &scaling,
                                         const CompactReferenceMotion &motion,
                                         const SliceNal *slices, size_t count,
                                         RowSinkInterface &sink,
                                         CompactRefMotion *outColMotion,
                                         PictureRowSummary &summary) {
    m_reason = "";
    m_unimplemented = false;
    summary = PictureRowSummary{};
    const bool validSize = pp.widthMbs && pp.heightMbs && pp.MbCount() <= 36864;
    if (!validSize || !pp.ValidReferenceCounts() || !ValidLog2Limits(pp) || (count && !slices)) {
        if (outColMotion) outColMotion->Clear();
        m_reason = !validSize ? "picture size"
                 : !pp.ValidReferenceCounts() ? "reference index count"
                 : !ValidLog2Limits(pp) ? "log2 frame or POC limit"
                 : "slice array";
        return PictureStatus::invalid;
    }

    const uint32_t n = pp.MbCount();
    summary.widthMbs = pp.widthMbs;
    summary.heightMbs = pp.heightMbs;

    if (const char *unsupported = CheckUnsupportedPicture(pp)) {
        if (outColMotion) outColMotion->Clear();
        m_reason = unsupported;
        m_unimplemented = true;
        summary.concealedMbs = n;
        return PictureStatus::unsupported;
    }

    CompactRefMotion *colOut = nullptr;
    if (outColMotion) {
        if (pp.refPic) {
            outColMotion->Reset(n);
            colOut = outColMotion;
        } else {
            outColMotion->Clear();
        }
    }

    State &s = *m_state;
    CompactColMotionAdapter colAdapter{motion};
    DecodeSlicesCore(s, pp, scaling, colAdapter, slices, count, sink, colOut,
                     summary.decodedSlices, summary.failedSlices, summary.skippedSlices,
                     summary.rbspTailScanBytes, m_reason, m_unimplemented);

    summary.concealedMbs = CountConcealedMbs(n, s.decodedMbBits);
    return summary.concealedMbs ? PictureStatus::concealed : PictureStatus::ok;
}

} // namespace bc250::h264dec
