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
#include <string.h>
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
            const unsigned i = pos >> 2, j = pos & 3; // row, column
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
void ImplicitWeights(const PictureParams &pp, const RefLists &lists, std::vector<int16_t> &table) {
    const size_t base = table.size();
    table.resize(base + 32 * 32, 32);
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
            table[base + i * 32 + j] = static_cast<int16_t>(dsf >> 2);
        }
    }
}
enum : uint8_t { kPartNone = 0xFF };

struct MbInfo {
    int32_t slice = -1;     // index of the slice that decoded it, -1 for not decoded
    uint8_t kind = kMbConcealed;
    bool skip = false;
    bool intra = false;
    bool pcm = false;
    uint8_t cbp = 0;
    uint8_t qpY = 0;
};

struct SliceContext {
    SliceHeader h;
    RefLists lists;
    uint32_t firstMb = 0;
    uint16_t index = 0;
};

} // namespace

struct PictureDecoder::State {
    // The picture being decoded.
    const PictureParams *pp = nullptr;
    DecodedPicture *out = nullptr;
    unsigned w4 = 0, h4 = 0, w2 = 0;
    std::vector<MbInfo> mb;
    std::vector<int8_t> ipred;        // Intra4x4PredMode or Intra8x8PredMode per 4x4 block, -1 when none
    CavlcPictureState cavlc;          // the nC state of the CAVLC slices
    CabacPictureState cabac;          // the context derivation state of the CABAC slices
    std::vector<int16_t> mv[2];       // per luma 4x4 block, x and y
    std::vector<int8_t> ref[2];       // per luma 4x4 block
    LevelScale4 scale4[6];
    LevelScale8 scale8[2];            // intra Y, inter Y
    const ReferenceMotion *motion = nullptr; // the co-located pictures of the direct prediction

    void Reset(const PictureParams &p, const ReferenceMotion &m, DecodedPicture &o) {
        pp = &p;
        motion = &m;
        out = &o;
        w4 = p.widthMbs * 4u;
        h4 = p.heightMbs * 4u;
        w2 = p.widthMbs * 2u;
        const size_t n = p.MbCount();
        mb.assign(n, MbInfo{});
        ipred.assign(size_t(w4) * h4, -1);
        if (p.entropyCodingMode) cabac.Reset(unsigned(n));
        else cavlc.Reset(p.widthMbs, p.heightMbs);
        for (auto &m : mv) m.assign(size_t(w4) * h4 * 2u, 0);
        for (auto &r : ref) r.assign(size_t(w4) * h4, -1);
    }
};

namespace {

// The decoding of one slice. One object per slice, so slices can run on separate threads later: it writes only
// the macroblocks of its own slice, and reads only macroblocks of its own slice through Available().
class SliceDecoder {
public:
    SliceDecoder(PictureDecoder::State &s, SliceContext &c, EntropyReader &e, MbPosition &pos)
        : m_s(s), m_c(c), m_e(e), m_pos(pos), m_pp(*s.pp), m_out(*s.out) {}

    // Returns false at a syntax error. Macroblocks decoded before it stay decoded.
    bool Run(const char *&reason);
    // True when the slice stopped at a feature that this decoder does not decode yet, not at a syntax error.
    bool Unimplemented() const { return m_unimplemented; }

private:
    PictureDecoder::State &m_s;
    SliceContext &m_c;
    EntropyReader &m_e;
    MbPosition &m_pos; // shared with the entropy reader
    const PictureParams &m_pp;
    DecodedPicture &m_out;

    uint32_t m_curr = 0;
    bool m_unimplemented = false;
    unsigned m_mbx = 0, m_mby = 0;
    int m_qp = 0;          // QPY of the previous macroblock in decoding order (QPY,PRED)
    uint8_t m_order[16];   // decoding order of the partition that covers each 4x4 block of the current macroblock

    // Clause 6.4.8 and 6.4.9 for this slice: a macroblock is available when it is inside the picture, belongs to
    // this slice and comes before the current macroblock.
    bool Available(int mbx, int mby) const {
        if (mbx < 0 || mby < 0 || mbx >= static_cast<int>(m_pp.widthMbs) || mby >= static_cast<int>(m_pp.heightMbs))
            return false;
        const uint32_t a = uint32_t(mby) * m_pp.widthMbs + uint32_t(mbx);
        return a >= m_c.firstMb && a < m_curr;
    }
    size_t G4(unsigned gx, unsigned gy) const { return size_t(gy) * m_s.w4 + gx; }

    // A neighbouring luma 4x4 block (clause 6.4.11.4). (dx, dy) is the 4x4 position relative to the current
    // macroblock and can be -1 or 4. Returns false when it is not available. Inside the current macroblock a
    // block is available only when its partition comes earlier in decoding order than `order`.
    bool Neighbour4x4(int dx, int dy, unsigned order, size_t &g, uint32_t &mbAddr) const {
        if (dx >= 0 && dx < 4 && dy >= 0 && dy < 4) {
            if (m_order[kBlkAt[dy][dx]] >= order) return false;
            g = G4(m_mbx * 4 + unsigned(dx), m_mby * 4 + unsigned(dy));
            mbAddr = m_curr;
            return true;
        }
        if (dy >= 4) return false;
        if (dx >= 4 && dy >= 0) return false; // the macroblock to the right is not decoded yet
        const int mbx = int(m_mbx) + (dx < 0 ? -1 : dx >= 4 ? 1 : 0);
        const int mby = int(m_mby) + (dy < 0 ? -1 : 0);
        if (!Available(mbx, mby)) return false;
        const int gx = int(m_mbx) * 4 + dx, gy = int(m_mby) * 4 + dy;
        g = G4(unsigned(gx), unsigned(gy));
        mbAddr = uint32_t(mby) * m_pp.widthMbs + uint32_t(mbx);
        return true;
    }

    bool DecodeMacroblock(const char *&reason);
    bool DecodeSkip(const char *&reason);
    void ClearMbGrids();
    // intraMxMPredModeN of clauses 8.3.1.1 and 8.3.2.1 for the 4x4 block at (dx, dy) relative to the macroblock.
    // The grid holds Intra4x4PredMode, or Intra8x8PredMode in each 4x4 block of an 8x8 block, so the block next to
    // the top-left 4x4 block of the current block is the one that both clauses name (n = 1 for A, 2 for B).
    int NeighbourIntraMode(int dx, int dy, bool &dcFlag) const;
    bool IntraModes4x4(const char *&reason);
    bool IntraModes8x8(const char *&reason);
    bool InterPrediction(unsigned mbType, const char *&reason);
    // Clause 8.4.1.2: the direct prediction of the 8x8 quadrants in `quads` (bit i for quadrant i).
    bool DirectMotion(unsigned quads, const char *&reason);
    bool PutMotion(unsigned x4, unsigned y4, unsigned list, int refIdx, int64_t mvx, int64_t mvy);
    bool Residual(bool intra16, unsigned cbp, const char *&reason);
    void ClearLevels() {
        for (auto &l : m_luma) for (auto &v : l) v = 0;
        for (auto &l : m_luma8) for (auto &v : l) v = 0;
        for (auto &v : m_dc) v = 0;
        for (auto &c : m_cdc) for (auto &v : c) v = 0;
        for (auto &c : m_cac) for (auto &b : c) for (auto &v : b) v = 0;
    }
    void PredictMv(unsigned list, int refIdx, unsigned x4, unsigned y4, unsigned w4, unsigned order,
                   unsigned shape, unsigned part, int mvp[2]);
    void FinishRecord(MbRecord &rec, MbMotion &mot, bool intra);
    void BeginMb();
    void EndMb(bool skip, bool pcm, bool intra, bool qpDeltaNonZero);

    // The levels of the current macroblock, as the residual syntax delivers them.
    int32_t m_dc[16];             // Intra16x16DCLevel
    int32_t m_luma[16][16];       // by luma4x4BlkIdx, in scan order (index 0 is the DC position)
    int32_t m_luma8[4][64];       // LumaLevel8x8 by luma8x8BlkIdx, in 8x8 scan order
    int32_t m_cdc[2][4];          // ChromaDCLevel
    int32_t m_cac[2][4][16];      // ChromaACLevel, index 0 unused
    uint8_t m_kind = kMbConcealed;
    uint8_t m_cbp = 0;
    uint8_t m_i16mode = 0;
    uint8_t m_chromaMode = 0;
    int8_t m_modes[16];
    bool m_direct16 = false; // B_Skip or B_Direct_16x16
    bool m_t8 = false;       // transform_size_8x8_flag
    bool m_noSmall = true;   // noSubMbPartSizeLessThan8x8Flag of clause 7.3.5
    // The spatial direct prediction of the current macroblock (clause 8.4.1.2.2), the same for all its quadrants.
    bool m_spatialReady = false;
    bool m_directZero = false;
    int m_spatialRef[2] = {0, 0};
    int m_spatialMv[2][2] = {};
};

bool SliceDecoder::Run(const char *&reason) {
    const auto &h = m_c.h;
    m_qp = static_cast<int>(h.SliceQp(m_pp));
    m_curr = h.firstMbInSlice;
    const uint32_t count = m_pp.MbCount();
    for (bool more = true; more;) {
        if (m_curr >= count) { reason = "macroblock address past the picture"; return false; }
        if (m_s.mb[m_curr].slice >= 0) { reason = "overlapping macroblock"; return false; }
        BeginMb();
        bool skipped = false;
        if (!h.IsI() && !m_e.MbSkip(skipped)) { reason = "mb_skip_run or mb_skip_flag"; return false; }
        if (skipped ? !DecodeSkip(reason) : !DecodeMacroblock(reason)) return false;
        ++m_curr;
        if (!m_e.MoreData(skipped, more)) { reason = "end of the slice data"; return false; }
    }
    return true;
}

void SliceDecoder::BeginMb() {
    m_mbx = m_curr % m_pp.widthMbs;
    m_mby = m_curr / m_pp.widthMbs;
    m_pos.Set(m_curr);
    for (auto &o : m_order) o = 0;
    m_direct16 = false;
    m_t8 = false;
    m_noSmall = true;
    m_spatialReady = false;
    m_e.StartMb();
}

void SliceDecoder::ClearMbGrids() {
    // A neighbour derivation inside the macroblock reads only blocks that are written after this.
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x) {
            const size_t g = G4(m_mbx * 4 + x, m_mby * 4 + y);
            m_s.ipred[g] = -1;
            for (unsigned l = 0; l < 2; ++l) { m_s.ref[l][g] = -1; m_s.mv[l][g * 2] = m_s.mv[l][g * 2 + 1] = 0; }
        }
}

bool SliceDecoder::PutMotion(unsigned x4, unsigned y4, unsigned list, int refIdx, int64_t mvx, int64_t mvy) {
    if (mvx < -32768 || mvx > 32767 || mvy < -32768 || mvy > 32767) return false;
    const size_t g = G4(m_mbx * 4 + x4, m_mby * 4 + y4);
    m_s.ref[list][g] = static_cast<int8_t>(refIdx);
    m_s.mv[list][g * 2] = static_cast<int16_t>(mvx);
    m_s.mv[list][g * 2 + 1] = static_cast<int16_t>(mvy);
    return true;
}

bool SliceDecoder::DirectMotion(unsigned quads, const char *&reason) {
    const auto &L = m_c.lists;
    const int e1 = L.list[1][0];
    if (e1 < 0) { reason = "RefPicList1[0] names no reference picture"; return false; }
    const RefFrame &pic1 = m_pp.refs[e1];
    const MbMotion *col = nullptr;
    if (!m_s.motion->Colocated(pic1.surface, m_pp.MbCount(), m_curr, col)) {
        reason = "reference motion size";
        return false;
    }

    // Clause 8.4.1.2.1 for frames: the co-located 4x4 block, the corner block of its quadrant with
    // direct_8x8_inference_flag. An intra co-located block gives mvCol 0 and refIdxCol -1.
    struct Col { int mv[2]; int refIdx; uint8_t surface; };
    auto colocated = [&](unsigned x, unsigned y) {
        Col c{{0, 0}, -1, kNoSurface};
        if (m_pp.direct8x8Inference) { x = (x >> 1) * 3; y = (y >> 1) * 3; }
        if (!col) return c;
        const unsigned q = (y >> 1) * 2 + (x >> 1), blk = kBlkAt[y][x];
        const int l = col->refIdx[0][q] >= 0 ? 0 : col->refIdx[1][q] >= 0 ? 1 : -1;
        if (l < 0) return c;
        c.mv[0] = col->mv[l][blk][0];
        c.mv[1] = col->mv[l][blk][1];
        c.refIdx = col->refIdx[l][q];
        c.surface = col->refSurface[l][q];
        return c;
    };

    if (m_c.h.directSpatialMvPred && !m_spatialReady) {
        // Clause 8.4.1.2.2: the reference indices from the neighbours A, B and C (D when C is not available) of the
        // macroblock, then the 16x16 vector prediction for each list.
        auto minPositive = [](int a, int b) { return a >= 0 && b >= 0 ? (a < b ? a : b) : (a > b ? a : b); };
        for (unsigned l = 0; l < 2; ++l) {
            auto refAt = [&](int dx, int dy, bool &avail) {
                size_t g = 0;
                uint32_t a = 0;
                avail = Neighbour4x4(dx, dy, 0, g, a);
                return avail ? int(m_s.ref[l][g]) : -1;
            };
            bool av = false;
            const int rA = refAt(-1, 0, av), rB = refAt(0, -1, av);
            int rC = refAt(4, -1, av);
            if (!av) rC = refAt(-1, -1, av);
            m_spatialRef[l] = minPositive(rA, minPositive(rB, rC));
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
            if (!(quads & (1u << ((y >> 1) * 2 + (x >> 1))))) continue;
            const Col c = colocated(x, y);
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
            // Clause 8.4.1.2.3: refIdxL0 is the lowest index of RefPicList0 that names the picture of refIdxCol.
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

void SliceDecoder::EndMb(bool skip, bool pcm, bool intra, bool qpDeltaNonZero) {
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
    m_e.EndMb(sum);
}

bool SliceDecoder::DecodeSkip(const char *&reason) {
    auto &info = m_s.mb[m_curr];
    info = MbInfo{};
    ClearMbGrids();
    if (m_c.h.IsB()) {
        // B_Skip: the direct prediction of the whole macroblock, no residual.
        m_direct16 = true;
        if (!DirectMotion(0xF, reason)) return false;
    } else {
        // Clause 8.4.1.1: P_Skip. The motion vector is 0 when A or B is not available, or when A or B uses
        // reference index 0 with a zero vector. Otherwise it is the 16x16 prediction for reference index 0.
        int mvp[2] = {0, 0};
        size_t gA = 0, gB = 0;
        uint32_t aA = 0, aB = 0;
        const bool availA = Neighbour4x4(-1, 0, 0, gA, aA);
        const bool availB = Neighbour4x4(0, -1, 0, gB, aB);
        bool zero = !availA || !availB;
        if (!zero) {
            const bool aZero = m_s.ref[0][gA] == 0 && m_s.mv[0][gA * 2] == 0 && m_s.mv[0][gA * 2 + 1] == 0;
            const bool bZero = m_s.ref[0][gB] == 0 && m_s.mv[0][gB * 2] == 0 && m_s.mv[0][gB * 2 + 1] == 0;
            zero = aZero || bZero;
        }
        if (!zero) PredictMv(0, 0, 0, 0, 4, 0, 0, 0, mvp);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < 4; ++x) PutMotion(x, y, 0, 0, mvp[0], mvp[1]);
    }
    info.slice = m_c.index;
    info.kind = kMbInter;
    info.skip = true;
    info.qpY = static_cast<uint8_t>(m_qp);
    auto &rec = m_out.mbs[m_curr];
    rec = MbRecord{};
    rec.kind = kMbInter;
    m_cbp = 0;
    m_chromaMode = 0;
    m_kind = kMbInter;
    ClearLevels();
    FinishRecord(rec, m_out.motion[m_curr], false);
    EndMb(true, false, false, false);
    return true;
}

// Clause 8.4.1.3: the motion vector predictor of one partition at 4x4 position (x4, y4), w4 blocks wide.
// shape: 0 for a square or sub-macroblock partition, 1 for 16x8, 2 for 8x16. part: mbPartIdx for 16x8 and 8x16.
void SliceDecoder::PredictMv(unsigned list, int refIdx, unsigned x4, unsigned y4, unsigned w4,
                             unsigned order, unsigned shape, unsigned part, int mvp[2]) {
    struct N { bool avail; int ref; int mv[2]; };
    auto fetch = [&](int dx, int dy) {
        N n{false, -1, {0, 0}};
        size_t g = 0;
        uint32_t a = 0;
        if (!Neighbour4x4(dx, dy, order, g, a)) return n;
        n.avail = true;
        // An intra macroblock or a partition without this list gives reference -1 and a zero vector.
        if (a != m_curr && m_s.mb[a].intra) return n;
        n.ref = m_s.ref[list][g];
        if (n.ref >= 0) { n.mv[0] = m_s.mv[list][g * 2]; n.mv[1] = m_s.mv[list][g * 2 + 1]; }
        return n;
    };
    N A = fetch(int(x4) - 1, int(y4));
    N B = fetch(int(x4), int(y4) - 1);
    N C = fetch(int(x4 + w4), int(y4) - 1);
    if (!C.avail) C = fetch(int(x4) - 1, int(y4) - 1); // D replaces C (clause 8.4.1.3.2)
    if (shape == 1) {
        if (part == 0 && B.ref == refIdx) { mvp[0] = B.mv[0]; mvp[1] = B.mv[1]; return; }
        if (part == 1 && A.ref == refIdx) { mvp[0] = A.mv[0]; mvp[1] = A.mv[1]; return; }
    } else if (shape == 2) {
        if (part == 0 && A.ref == refIdx) { mvp[0] = A.mv[0]; mvp[1] = A.mv[1]; return; }
        if (part == 1 && C.ref == refIdx) { mvp[0] = C.mv[0]; mvp[1] = C.mv[1]; return; }
    }
    // Clause 8.4.1.3.1.
    if (!B.avail && !C.avail && A.avail) { B = A; C = A; }
    const int matches = (A.ref == refIdx) + (B.ref == refIdx) + (C.ref == refIdx);
    if (matches == 1) {
        const N &m = A.ref == refIdx ? A : B.ref == refIdx ? B : C;
        mvp[0] = m.mv[0]; mvp[1] = m.mv[1];
        return;
    }
    mvp[0] = Median(A.mv[0], B.mv[0], C.mv[0]);
    mvp[1] = Median(A.mv[1], B.mv[1], C.mv[1]);
}

int SliceDecoder::NeighbourIntraMode(int dx, int dy, bool &dcFlag) const {
    if (dx >= 0 && dy >= 0) return m_modes[kBlkAt[dy][dx]];
    const int mbx = int(m_mbx) + (dx < 0 ? -1 : 0), mby = int(m_mby) + (dy < 0 ? -1 : 0);
    if (!Available(mbx, mby)) { dcFlag = true; return 2; }
    const auto &info = m_s.mb[size_t(mby) * m_pp.widthMbs + size_t(mbx)];
    if (!info.intra && m_pp.constrainedIntraPred) { dcFlag = true; return 2; }
    // A macroblock that is not I_NxN has no modes in the grid: Intra_4x4_DC or Intra_8x8_DC.
    const int8_t m = m_s.ipred[G4(unsigned(int(m_mbx) * 4 + dx), unsigned(int(m_mby) * 4 + dy))];
    return m < 0 ? 2 : m;
}

bool SliceDecoder::IntraModes4x4(const char *&reason) {
    // Clause 8.3.1.1 for each luma4x4BlkIdx in order.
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
        m_s.ipred[G4(m_mbx * 4 + bx, m_mby * 4 + by)] = static_cast<int8_t>(mode);
    }
    return true;
}

bool SliceDecoder::IntraModes8x8(const char *&reason) {
    // Clause 8.3.2.1 for each luma8x8BlkIdx in order. The mode goes to the four 4x4 blocks of the 8x8 block.
    for (unsigned b8 = 0; b8 < 4; ++b8) {
        const unsigned bx = (b8 & 1) * 2, by = (b8 >> 1) * 2;
        bool prevFlag = false;
        unsigned rem = 0;
        if (!m_e.IntraPredMode(prevFlag, rem)) { reason = "intra 8x8 modes"; return false; }
        bool dcFlag = false;
        const int a = NeighbourIntraMode(int(bx) - 1, int(by), dcFlag);
        const int b = NeighbourIntraMode(int(bx), int(by) - 1, dcFlag);
        const int pred = dcFlag ? 2 : (a < b ? a : b);
        const int mode = prevFlag ? pred : (int(rem) < pred ? int(rem) : int(rem) + 1);
        for (unsigned y = by; y < by + 2; ++y)
            for (unsigned x = bx; x < bx + 2; ++x) {
                m_modes[kBlkAt[y][x]] = static_cast<int8_t>(mode);
                m_s.ipred[G4(m_mbx * 4 + x, m_mby * 4 + y)] = static_cast<int8_t>(mode);
            }
    }
    return true;
}

bool SliceDecoder::InterPrediction(unsigned mbType, const char *&reason) {
    // mb_pred() and sub_mb_pred() of clauses 7.3.5.1 and 7.3.5.2 for P and B macroblocks, with the macroblock
    // types of Tables 7-13 and 7-14 and the sub-macroblock types of Tables 7-17 and 7-18.
    const auto &h = m_c.h;
    const bool bSlice = h.IsB();
    enum : uint8_t { kL0 = 1, kL1 = 2, kBi = 3, kDirect = 4 };
    // The prediction of each area: the mb partitions, or the four sub-macroblocks.
    uint8_t pred[4] = {kL0, kL0, kL0, kL0};
    unsigned shape = 0; // 0 16x16, 1 16x8, 2 8x16
    bool sub8x8 = false, refZero = false;
    if (!bSlice) {
        if (mbType >= 3) { sub8x8 = true; refZero = mbType == 4; } // P_8x8, P_8x8ref0
        else shape = mbType;
    } else if (mbType == 22) {
        sub8x8 = true; // B_8x8
    } else if (mbType <= 3) {
        pred[0] = static_cast<uint8_t>(mbType); // B_L0_16x16, B_L1_16x16, B_Bi_16x16
    } else {
        static const uint8_t kPairs[9][2] = {{kL0, kL0}, {kL1, kL1}, {kL0, kL1}, {kL1, kL0}, {kL0, kBi},
                                             {kL1, kBi}, {kBi, kL0}, {kBi, kL1}, {kBi, kBi}};
        shape = 1 + (mbType - 4) % 2;
        pred[0] = kPairs[(mbType - 4) / 2][0];
        pred[1] = kPairs[(mbType - 4) / 2][1];
    }
    // Sub-macroblock shapes: 0 8x8, 1 8x4, 2 4x8, 3 4x4.
    unsigned subShape[4] = {0, 0, 0, 0};
    if (sub8x8) {
        for (unsigned i = 0; i < 4; ++i) {
            unsigned t = 0;
            if (!m_e.SubMbType(t) || t > (bSlice ? 12u : 3u)) { reason = "sub_mb_type"; return false; }
            if (!bSlice) { subShape[i] = t; continue; }
            static const uint8_t kPred4[6] = {kL0, kL0, kL1, kL1, kBi, kBi};
            if (t == 0) pred[i] = kDirect;
            else if (t <= 3) pred[i] = static_cast<uint8_t>(t);
            else if (t <= 9) { pred[i] = kPred4[t - 4]; subShape[i] = (t - 4) % 2 ? 2 : 1; }
            else { pred[i] = static_cast<uint8_t>(t - 9); subShape[i] = 3; }
        }
        // noSubMbPartSizeLessThan8x8Flag: a sub-macroblock with more than one partition, or B_Direct_8x8 without
        // direct_8x8_inference_flag, clears it.
        for (unsigned i = 0; i < 4; ++i)
            if (subShape[i] != 0 || (pred[i] == kDirect && !m_pp.direct8x8Inference)) m_noSmall = false;
    }
    const unsigned areas = sub8x8 ? 4 : shape ? 2 : 1;
    static const uint8_t kArea[3][2][4] = {{{0, 0, 4, 4}, {0, 0, 0, 0}}, {{0, 0, 4, 2}, {0, 2, 4, 2}},
                                           {{0, 0, 2, 4}, {2, 0, 2, 4}}};
    auto areaOf = [&](unsigned i, unsigned a[4]) {
        if (sub8x8) { a[0] = (i & 1) * 2; a[1] = (i >> 1) * 2; a[2] = a[3] = 2; return; }
        for (unsigned k = 0; k < 4; ++k) a[k] = kArea[shape][i][k];
    };

    // ref_idx_l0 of every area, then ref_idx_l1. An area without the list keeps -1; a single reference infers 0.
    int refIdx[2][4] = {{-1, -1, -1, -1}, {-1, -1, -1, -1}};
    for (unsigned l = 0; l < (bSlice ? 2u : 1u); ++l) {
        const unsigned numRef = h.numRefIdxActive[l];
        for (unsigned i = 0; i < areas; ++i) {
            if (pred[i] == kDirect || !(pred[i] & (1u << l))) continue;
            unsigned r = 0;
            if (numRef > 1 && !refZero) {
                unsigned a[4];
                areaOf(i, a);
                if (!m_e.RefIdx(l, a[0], a[1], a[2], a[3], numRef, r)) { reason = l ? "ref_idx_l1" : "ref_idx_l0"; return false; }
            }
            if (r >= numRef || m_c.lists.list[l][r] < 0) {
                reason = "ref_idx names no reference picture";
                return false;
            }
            refIdx[l][i] = static_cast<int>(r);
        }
    }

    // The partitions in decoding order, and the order of each 4x4 block for the neighbour availability.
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
            const unsigned x0 = (i & 1) * 2, y0 = (i >> 1) * 2, o = i * 4;
            if (pred[i] == kDirect) {
                for (unsigned y = y0; y < y0 + 2; ++y)
                    for (unsigned x = x0; x < x0 + 2; ++x) m_order[kBlkAt[y][x]] = static_cast<uint8_t>(o);
                continue;
            }
            switch (subShape[i]) {
            case 0: list[n++] = {x0, y0, 2, 2, 0, 0, o, i}; break;
            case 1: list[n++] = {x0, y0, 2, 1, 0, 0, o, i}; list[n++] = {x0, y0 + 1, 2, 1, 0, 0, o + 1, i}; break;
            case 2: list[n++] = {x0, y0, 1, 2, 0, 0, o, i}; list[n++] = {x0 + 1, y0, 1, 2, 0, 0, o + 1, i}; break;
            default:
                list[n++] = {x0, y0, 1, 1, 0, 0, o, i};
                list[n++] = {x0 + 1, y0, 1, 1, 0, 0, o + 1, i};
                list[n++] = {x0, y0 + 1, 1, 1, 0, 0, o + 2, i};
                list[n++] = {x0 + 1, y0 + 1, 1, 1, 0, 0, o + 3, i};
                break;
            }
        }
    }
    for (unsigned i = 0; i < n; ++i)
        for (unsigned y = list[i].y; y < list[i].y + list[i].h; ++y)
            for (unsigned x = list[i].x; x < list[i].x + list[i].w; ++x)
                m_order[kBlkAt[y][x]] = static_cast<uint8_t>(list[i].order);

    // The direct sub-macroblocks first: their motion depends only on the co-located picture and on neighbours
    // outside the macroblock, and later partitions predict from it.
    unsigned directQuads = 0;
    for (unsigned i = 0; i < 4; ++i)
        if (sub8x8 && pred[i] == kDirect) directQuads |= 1u << i;
    if (directQuads && !DirectMotion(directQuads, reason)) return false;

    // mvd_l0 of every partition, then mvd_l1.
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

bool SliceDecoder::Residual(bool intra16, unsigned cbp, const char *&reason) {
    // Clause 7.3.5.3. residual_luma() with startIdx 0 and endIdx 15.
    const unsigned cbpLuma = cbp & 15, cbpChroma = cbp >> 4;
    ClearLevels();
    if (intra16 && !m_e.Residual(kCatLumaDc, 0, 0, 0, 15, 16, m_dc)) { reason = "Intra16x16DCLevel"; return false; }
    for (unsigned blk = 0; blk < 16; ++blk) {
        if (!(cbpLuma & (1u << (blk >> 2)))) continue;
        if (m_t8 && m_pp.entropyCodingMode) {
            // CABAC reads the 64 levels of an 8x8 block as one block.
            if ((blk & 3) == 0 && !m_e.Residual(kCatLuma8x8, 0, blk >> 2, 0, 63, 64, m_luma8[blk >> 2])) {
                reason = "LumaLevel8x8";
                return false;
            }
        } else if (m_t8) {
            // CAVLC reads four 4x4 blocks, and the 8x8 block takes every fourth level from each of them.
            int32_t l4[16];
            if (!m_e.Residual(kCatLuma4x4, 0, blk, 0, 15, 16, l4)) { reason = "LumaLevel8x8"; return false; }
            for (unsigned i = 0; i < 16; ++i) m_luma8[blk >> 2][4 * i + (blk & 3)] = l4[i];
        } else if (intra16) {
            int32_t ac[15];
            if (!m_e.Residual(kCatLumaAc, 0, blk, 0, 14, 15, ac)) { reason = "Intra16x16ACLevel"; return false; }
            for (unsigned k = 0; k < 15; ++k) m_luma[blk][k + 1] = ac[k];
        } else if (!m_e.Residual(kCatLuma4x4, 0, blk, 0, 15, 16, m_luma[blk])) {
            reason = "LumaLevel4x4";
            return false;
        }
    }
    if (cbpChroma) {
        for (unsigned c = 0; c < 2; ++c)
            if (!m_e.Residual(kCatChromaDc, c, 0, 0, 3, 4, m_cdc[c])) { reason = "ChromaDCLevel"; return false; }
    }
    if (cbpChroma & 2) {
        for (unsigned c = 0; c < 2; ++c) {
            for (unsigned blk = 0; blk < 4; ++blk) {
                int32_t ac[15];
                if (!m_e.Residual(kCatChromaAc, c, blk, 0, 14, 15, ac)) { reason = "ChromaACLevel"; return false; }
                for (unsigned k = 0; k < 15; ++k) m_cac[c][blk][k + 1] = ac[k];
            }
        }
    }
    return true;
}

bool SliceDecoder::DecodeMacroblock(const char *&reason) {
    auto &info = m_s.mb[m_curr];
    info = MbInfo{};
    const auto &h = m_c.h;
    unsigned mbType = 0;
    if (!m_e.MbType(mbType)) { reason = "mb_type"; return false; }
    bool intra = h.IsI();
    if (h.IsP() && mbType >= 5) { intra = true; mbType -= 5; }
    if (h.IsB() && mbType >= 23) { intra = true; mbType -= 23; }
    if (intra ? mbType > 25 : mbType > (h.IsB() ? 22u : 4u)) { reason = "mb_type"; return false; }
    info.intra = intra;
    m_cbp = 0;
    m_i16mode = 0;
    m_chromaMode = 0;
    for (auto &m : m_modes) m = -1;

    ClearMbGrids();

    auto &rec = m_out.mbs[m_curr];
    rec = MbRecord{};
    if (intra && mbType == 25) {
        // I_PCM: pcm_alignment_zero_bit, then 384 samples (clause 7.3.5).
        info.pcm = true;
        const size_t off = m_out.pcm.size();
        m_out.pcm.resize(off + 384);
        if (!m_e.PcmSamples(m_out.pcm.data() + off)) {
            m_out.pcm.resize(off);
            reason = "pcm samples";
            return false;
        }
        info.slice = m_c.index;
        info.kind = kMbIntraPcm;
        info.qpY = static_cast<uint8_t>(m_qp);
        m_kind = kMbIntraPcm;
        rec.kind = kMbIntraPcm;
        rec.coeffOffset = static_cast<uint32_t>(off);
        FinishRecord(rec, m_out.motion[m_curr], true);
        EndMb(false, true, true, false);
        return true;
    }

    bool intra16 = false;
    if (intra) {
        if (mbType == 0) { // I_NxN
            if (m_pp.transform8x8Mode && !m_e.TransformSize8x8Flag(m_t8)) { reason = "transform_size_8x8_flag"; return false; }
            m_kind = m_t8 ? kMbIntra8x8 : kMbIntra4x4;
            if (m_t8 ? !IntraModes8x8(reason) : !IntraModes4x4(reason)) return false;
        } else {
            intra16 = true;
            m_kind = kMbIntra16x16;
            m_i16mode = static_cast<uint8_t>((mbType - 1) % 4);
            const unsigned chroma = ((mbType - 1) / 4) % 3;
            const unsigned luma = mbType >= 13 ? 15 : 0;
            m_cbp = static_cast<uint8_t>(luma | (chroma << 4));
        }
        unsigned cm = 0;
        if (!m_e.IntraChromaPredMode(cm)) { reason = "intra_chroma_pred_mode"; return false; }
        m_chromaMode = static_cast<uint8_t>(cm);
    } else {
        m_kind = kMbInter;
        if (h.IsB() && mbType == 0) { // B_Direct_16x16
            m_direct16 = true;
            m_noSmall = m_pp.direct8x8Inference;
            if (!DirectMotion(0xF, reason)) return false;
        } else if (!InterPrediction(mbType, reason)) {
            return false;
        }
    }
    if (!intra16) {
        unsigned cbp = 0;
        if (!m_e.CodedBlockPattern(intra, cbp)) { reason = "coded_block_pattern"; return false; }
        m_cbp = static_cast<uint8_t>(cbp);
        // Clause 7.3.5: an inter macroblock reads transform_size_8x8_flag after coded_block_pattern.
        if (!intra && (m_cbp & 15) && m_pp.transform8x8Mode && m_noSmall && !m_e.TransformSize8x8Flag(m_t8)) {
            reason = "transform_size_8x8_flag";
            return false;
        }
    }
    int delta = 0;
    if ((m_cbp & 15) || (m_cbp >> 4) || intra16) {
        if (!m_e.MbQpDelta(delta) || delta < -26 || delta > 25) { reason = "mb_qp_delta"; return false; }
        m_qp = ((m_qp + delta + 52) % 52);
        if (!Residual(intra16, m_cbp, reason)) return false;
    } else {
        ClearLevels();
    }
    info.slice = m_c.index;
    info.kind = m_kind;
    info.cbp = m_cbp;
    info.qpY = static_cast<uint8_t>(m_qp);
    rec.kind = m_kind;
    FinishRecord(rec, m_out.motion[m_curr], intra);
    EndMb(false, false, intra, delta != 0);
    return true;
}

// The scaled coefficients, the masks and the motion of the record (clause 8.5).
void SliceDecoder::FinishRecord(MbRecord &rec, MbMotion &mot, bool intra) {
    const int qpY = m_qp;
    const int qpCb = ChromaQp(qpY, m_pp.chromaQpIndexOffset);
    const int qpCr = ChromaQp(qpY, m_pp.secondChromaQpIndexOffset);
    rec.cbp = m_cbp;
    rec.qpY = static_cast<uint8_t>(m_kind == kMbIntraPcm ? 0 : qpY);
    // Clause 8.7.2.4: for chroma edges of an I_PCM macroblock, QPc derives from QPY 0.
    rec.qpCb = static_cast<uint8_t>(m_kind == kMbIntraPcm ? ChromaQp(0, m_pp.chromaQpIndexOffset) : qpCb);
    rec.qpCr = static_cast<uint8_t>(m_kind == kMbIntraPcm ? ChromaQp(0, m_pp.secondChromaQpIndexOffset) : qpCr);
    rec.slice = m_c.index;
    rec.intra16Mode = m_i16mode;
    rec.chromaMode = m_chromaMode;
    rec.intraModes[0] = rec.intraModes[1] = 0;
    if (m_kind == kMbIntra4x4)
        for (unsigned b = 0; b < 16; ++b) rec.intraModes[b >> 3] |= uint32_t(m_modes[b] & 15) << ((b & 7) * 4);
    if (m_kind == kMbIntra8x8)
        for (unsigned b8 = 0; b8 < 4; ++b8) rec.intraModes[0] |= uint32_t(m_modes[b8 * 4] & 15) << (b8 * 4);
    rec.flags = m_t8 ? kMbTransform8x8 : 0;

    // Neighbour flags.
    const bool cip = m_pp.constrainedIntraPred;
    auto intraAvail = [&](int dx, int dy) {
        const int mbx = int(m_mbx) + dx, mby = int(m_mby) + dy;
        if (!Available(mbx, mby)) return false;
        return !cip || m_s.mb[size_t(mby) * m_pp.widthMbs + size_t(mbx)].intra;
    };
    uint8_t nb = 0;
    if (intraAvail(-1, 0)) nb |= kIntraAvailA;
    if (intraAvail(0, -1)) nb |= kIntraAvailB;
    if (intraAvail(1, -1)) nb |= kIntraAvailC;
    if (intraAvail(-1, -1)) nb |= kIntraAvailD;
    const unsigned idc = m_c.h.disableDeblockingFilterIdc;
    if (idc != 1) {
        nb |= kFilterInternalEdges;
        if (m_mbx > 0 && (idc == 0 || Available(int(m_mbx) - 1, int(m_mby)))) nb |= kFilterLeftEdge;
        if (m_mby > 0 && (idc == 0 || Available(int(m_mbx), int(m_mby) - 1))) nb |= kFilterTopEdge;
    }
    rec.neighbours = nb;

    // Clause 8.5.12.1 for 4x4 luma blocks, 8.5.10 for the Intra16x16 DC, 8.5.11 for the chroma DC.
    int32_t d[24][16];
    int32_t d8[4][64];
    for (auto &b : d) for (auto &v : b) v = 0;
    for (auto &b : d8) for (auto &v : b) v = 0;
    uint32_t coded = 0, nonZero = 0;
    if (m_kind != kMbIntraPcm) rec.coeffOffset = static_cast<uint32_t>(m_out.coeffs.size());
    // Intra16x16 can carry luma DC even when the coded block pattern is zero.
    if (m_kind != kMbIntraPcm && (m_cbp || m_kind == kMbIntra16x16)) {
        const LevelScale4 &lsY = m_s.scale4[intra ? 0 : 3];
        const int qm = qpY % 6, qd = qpY / 6;
        int64_t dcY[16] = {};
        if (m_kind == kMbIntra16x16) {
            int64_t c[16];
            for (unsigned k = 0; k < 16; ++k) c[kZigZag4x4[k]] = m_dc[k];
            int64_t f[16], t[16];
            for (unsigned i = 0; i < 4; ++i) { // rows
                const int64_t *r = c + i * 4;
                t[i * 4 + 0] = r[0] + r[1] + r[2] + r[3];
                t[i * 4 + 1] = r[0] + r[1] - r[2] - r[3];
                t[i * 4 + 2] = r[0] - r[1] - r[2] + r[3];
                t[i * 4 + 3] = r[0] - r[1] + r[2] - r[3];
            }
            for (unsigned j = 0; j < 4; ++j) { // columns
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
        // Clause 8.5.13.1 for the 8x8 luma blocks. An 8x8 block sets the bits of its four 4x4 blocks.
        for (unsigned b8 = 0; m_t8 && b8 < 4; ++b8) {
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
            if (any) coded |= 0xFu << (b8 * 4);
            if (anyLevel) nonZero |= 0xFu << (b8 * 4);
        }
        for (unsigned blk = 0; !m_t8 && blk < 16; ++blk) {
            int32_t c[16];
            for (unsigned k = 0; k < 16; ++k) c[kZigZag4x4[k]] = m_luma[blk][k];
            bool any = false, anyLevel = false;
            for (unsigned pos = 0; pos < 16; ++pos) {
                int64_t v;
                if (pos == 0 && m_kind == kMbIntra16x16) {
                    v = dcY[kBlk4x4Y[blk] * 4 + kBlk4x4X[blk]];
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
        for (unsigned comp = 0; comp < 2; ++comp) {
            const int qpc = comp ? qpCr : qpCb;
            const LevelScale4 &ls = m_s.scale4[(intra ? 1 : 4) + comp];
            const int cm = qpc % 6, cd = qpc / 6;
            const int32_t *c = m_cdc[comp];
            const int64_t f[4] = {
                int64_t(c[0]) + c[1] + c[2] + c[3], int64_t(c[0]) - c[1] + c[2] - c[3],
                int64_t(c[0]) + c[1] - c[2] - c[3], int64_t(c[0]) - c[1] - c[2] + c[3]};
            for (unsigned blk = 0; blk < 4; ++blk) {
                int32_t cc[16];
                for (unsigned k = 0; k < 16; ++k) cc[kZigZag4x4[k]] = m_cac[comp][blk][k];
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
                    d[16 + comp * 4 + blk][pos] = static_cast<int32_t>(Clip3I64(-32768, 32767, v));
                    if (d[16 + comp * 4 + blk][pos]) any = true;
                }
                if (any) coded |= 1u << (16 + comp * 4 + blk);
            }
        }
        for (unsigned b = 0; b < 24; ++b) {
            if (!(coded & (1u << b))) continue;
            if (b < 16 && m_t8) { // 64 values in raster order at the first 4x4 block of the 8x8 block
                if ((b & 3) == 0)
                    for (unsigned pos = 0; pos < 64; ++pos) m_out.coeffs.push_back(static_cast<int16_t>(d8[b >> 2][pos]));
                continue;
            }
            for (unsigned pos = 0; pos < 16; ++pos) m_out.coeffs.push_back(static_cast<int16_t>(d[b][pos]));
        }
    }
    rec.codedMask = coded;
    rec.nonZeroLuma = nonZero;

    // Motion: by list, luma4x4BlkIdx and 8x8 partition.
    memset(&mot, 0, sizeof(mot));
    for (unsigned l = 0; l < 2; ++l)
        for (unsigned p = 0; p < 4; ++p) { mot.refSurface[l][p] = kNoSurface; mot.refIdx[l][p] = -1; }
    if (!intra) {
        for (unsigned l = 0; l < 2; ++l) {
            for (unsigned blk = 0; blk < 16; ++blk) {
                const size_t g = G4(m_mbx * 4 + kBlk4x4X[blk], m_mby * 4 + kBlk4x4Y[blk]);
                mot.mv[l][blk][0] = m_s.mv[l][g * 2];
                mot.mv[l][blk][1] = m_s.mv[l][g * 2 + 1];
            }
            for (unsigned p = 0; p < 4; ++p) {
                const size_t g = G4(m_mbx * 4 + (p & 1) * 2, m_mby * 4 + (p >> 1) * 2);
                const int r = m_s.ref[l][g];
                mot.refIdx[l][p] = static_cast<int8_t>(r);
                if (r >= 0) {
                    const int e = m_c.lists.list[l][r];
                    mot.refSurface[l][p] = e >= 0 ? m_pp.refs[e].surface : kNoSurface;
                }
            }
        }
    }
}

} // namespace

PictureDecoder::PictureDecoder() : m_state(new State) {}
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
        // The assignments below replace every macroblock and motion record.
        out.coeffs.clear();
        out.pcm.clear();
        out.slices.clear();
        out.implicitWeights.clear();
        out.concealedMbs = out.decodedSlices = out.failedSlices = out.skippedSlices = 0;
    }
    out.widthMbs = pp.widthMbs;
    out.heightMbs = pp.heightMbs;
    const uint32_t n = pp.MbCount();
    out.mbs.assign(n, MbRecord{});
    out.motion.assign(n, MbMotion{});
    for (auto &m : out.motion)
        for (unsigned l = 0; l < 2; ++l)
            for (unsigned p = 0; p < 4; ++p) { m.refSurface[l][p] = kNoSurface; m.refIdx[l][p] = -1; }
    for (auto &r : out.mbs) r.kind = kMbConcealed;

    const char *unsupported = nullptr;
    if (pp.fieldPic || pp.mbaff || !pp.frameMbsOnly) unsupported = "field or MBAFF coding";
    else if (pp.chromaFormatIdc != 1) unsupported = "chroma format other than 4:2:0";
    else if (pp.bitDepthLuma != 8 || pp.bitDepthChroma != 8) unsupported = "bit depth above 8";
    else if (pp.numSliceGroupsMinus1 > 0) unsupported = "slice groups (FMO)";
    if (unsupported) {
        m_reason = unsupported;
        m_unimplemented = true; // a feature outside this decoder, not a defect of it
        out.concealedMbs = n;
        return PictureStatus::unsupported;
    }

    State &s = *m_state;
    s.Reset(pp, motion, out);
    for (unsigned i = 0; i < 6; ++i) BuildLevelScale(scaling.list4x4[i], s.scale4[i]);
    for (unsigned i = 0; i < 2; ++i) BuildLevelScale8(scaling.list8x8[i], s.scale8[i]);

    PictureStatus status = PictureStatus::ok;
    // Cap submitted slices at the picture's macroblock count (<= 36864 < 65536), which bounds
    // out.slices, out.implicitWeights, and keeps MbRecord::slice (uint16_t) free of wrap.
    const size_t maxSlices = n;
    const size_t limit = count < maxSlices ? count : maxSlices;
    for (size_t i = 0; i < limit; ++i) {
        Rbsp rbsp;
        if (!ExtractRbsp(slices[i].data, slices[i].size, rbsp)) { ++out.failedSlices; continue; }
        BitReader r(rbsp.bytes.data(), rbsp.bytes.size());
        SliceContext c;
        const SliceStatus st = ParseSliceHeader(r, rbsp.nalUnitType, rbsp.nalRefIdc, pp, c.h);
        if (st != SliceStatus::ok) {
            ++out.failedSlices;
            // The first problem decides, as in the macroblock loop below: a syntax error is a defect of this
            // decoder, SliceStatus::unsupported is a feature outside it (data partitioning, 4:4:4, slice groups).
            if (!*m_reason) {
                m_reason = st == SliceStatus::unsupported ? "slice type or NAL type" : "slice header";
                m_unimplemented = st == SliceStatus::unsupported;
            }
            continue;
        }
        if (c.h.redundantPicCnt > 0) { ++out.skippedSlices; continue; } // clause 8: a decoder may ignore them
        if (c.h.sliceType == kSliceSP || c.h.sliceType == kSliceSI) {
            ++out.failedSlices;
            if (!*m_reason) m_reason = "SP or SI slice";
            continue;
        }
        if (!BuildRefLists(pp, c.h, c.lists)) {
            ++out.failedSlices;
            if (!*m_reason) m_reason = "reference list modification";
            continue;
        }
        c.firstMb = c.h.firstMbInSlice;
        c.index = static_cast<uint16_t>(out.slices.size());
        SliceRecord sr{};
        sr.sliceType = c.h.sliceType;
        sr.disableDeblockingFilterIdc = static_cast<uint8_t>(c.h.disableDeblockingFilterIdc);
        sr.filterOffsetA = static_cast<int8_t>(c.h.sliceAlphaC0OffsetDiv2 * 2);
        sr.filterOffsetB = static_cast<int8_t>(c.h.sliceBetaOffsetDiv2 * 2);
        sr.chromaQpIndexOffset = pp.chromaQpIndexOffset;
        sr.secondChromaQpIndexOffset = pp.secondChromaQpIndexOffset;
        sr.weightMode = kWeightDefault;
        if (c.h.hasWeightTable) {
            // Explicit weights (clause 8.4.2.3): weighted_pred_flag for P, weighted_bipred_idc 1 for B.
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
            sr.implicitOffset = static_cast<uint32_t>(out.implicitWeights.size());
            ImplicitWeights(pp, c.lists, out.implicitWeights);
        }
        out.slices.push_back(sr);
        MbPosition pos;
        pos.widthMbs = pp.widthMbs;
        pos.heightMbs = pp.heightMbs;
        pos.firstMb = c.firstMb;
        const char *why = "";
        bool ok = false, unimplemented = false;
        auto run = [&](EntropyReader &reader) {
            SliceDecoder d(s, c, reader, pos);
            ok = d.Run(why);
            unimplemented = d.Unimplemented();
        };
        if (pp.entropyCodingMode) {
            CabacReader reader(r, pos, s.cabac, c.h);
            if (reader.Start(static_cast<int>(c.h.SliceQp(pp)))) run(reader);
            else why = "cabac_alignment_one_bit or the CABAC initialisation";
        } else {
            CavlcReader reader(r, pos, s.cavlc, c.h.IsI());
            run(reader);
        }
        if (ok) {
            ++out.decodedSlices;
        } else {
            ++out.failedSlices;
            if (!*m_reason) { m_reason = why; m_unimplemented = unimplemented; }
        }
    }
    if (count > maxSlices) {
        const size_t excess = count - maxSlices;
        const uint32_t room = UINT32_MAX - out.failedSlices;
        out.failedSlices += static_cast<uint32_t>(excess > room ? room : excess);
        if (!*m_reason) m_reason = "too many slices";
    }

    // Every macroblock that no slice decoded is concealed.
    for (uint32_t a = 0; a < n; ++a) {
        if (s.mb[a].slice >= 0) continue;
        ++out.concealedMbs;
        auto &rec = out.mbs[a];
        rec = MbRecord{};
        rec.kind = kMbConcealed;
    }
    if (out.concealedMbs) status = PictureStatus::concealed;
    return status;
}

} // namespace bc250::h264dec
