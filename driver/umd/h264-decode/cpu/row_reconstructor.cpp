/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "row_reconstructor.h"
#include "avx2_kernels.h"
#include <bit>
#include <string.h>

namespace bc250::h264dec::cpu {
namespace {

constexpr uint8_t kBx[16] = {0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
constexpr uint8_t kBy[16] = {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3};
constexpr uint8_t kRasterToBlk[16] = {0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15};
constexpr uint8_t kBottomBlk[4] = {10, 11, 14, 15};
constexpr uint8_t kRightBlk[4] = {5, 7, 13, 15};
constexpr uint8_t kTopBlk[4] = {0, 1, 4, 5};
constexpr uint8_t kLeftBlk[4] = {0, 2, 8, 10};

// Table 8-16 and Table 8-17.
constexpr uint8_t kAlpha[52] = {
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   4,   4,
    5,   6,   7,   8,   9,   10,  12,  13,  15,  17,  20,  22,  25,  28,  32,  36,  40,  45,
    50,  56,  63,  71,  80,  90,  101, 113, 127, 144, 162, 182, 203, 226, 255, 255};
constexpr uint8_t kBeta[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  2,  2,  2,  3,  3,  3,  3,  4,  4,  4,
    6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 18};
constexpr int8_t kTc0[52][3] = {
    {0, 0, 0},  {0, 0, 0},  {0, 0, 0},  {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},  {0, 0, 0},
    {0, 0, 0},  {0, 0, 0},  {0, 0, 0},  {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},  {0, 0, 1},
    {0, 0, 1},  {0, 0, 1},  {0, 0, 1},  {0, 1, 1},   {0, 1, 1},   {1, 1, 1},   {1, 1, 1},   {1, 1, 1},  {1, 1, 1},
    {1, 1, 2},  {1, 1, 2},  {1, 1, 2},  {1, 1, 2},   {1, 2, 3},   {1, 2, 3},   {2, 2, 3},   {2, 2, 4},  {2, 3, 4},
    {2, 3, 4},  {3, 3, 5},  {3, 4, 6},  {3, 4, 6},   {4, 5, 7},   {4, 5, 8},   {4, 6, 9},   {5, 7, 10}, {6, 8, 11},
    {6, 8, 13}, {7, 10, 14}, {8, 11, 16}, {9, 12, 18}, {10, 13, 20}, {11, 15, 23}, {13, 17, 25}};

inline int Clip3(int lo, int hi, int v) { return v < lo ? lo : (v > hi ? hi : v); }
inline int Abs(int v) { return v < 0 ? -v : v; }
inline bool IsIntra(uint8_t kind) { return kind <= kMbIntraPcm; }

void FillRect(uint8_t *dst, int stride, int bw, int bh, uint8_t val) {
    for (int y = 0; y < bh; ++y) memset(dst + ptrdiff_t(y) * stride, val, size_t(bw));
}

bool SameSubMotion(const MbMotion &m, unsigned pA, unsigned bA, unsigned pB, unsigned bB) {
    for (unsigned l = 0; l < 2; ++l) {
        if (m.refIdx[l][pA] != m.refIdx[l][pB]) return false;
        if (m.refIdx[l][pA] >= 0) {
            if (m.refSurface[l][pA] != m.refSurface[l][pB]) return false;
            if (m.mv[l][bA][0] != m.mv[l][bB][0] || m.mv[l][bA][1] != m.mv[l][bB][1]) return false;
        }
    }
    return true;
}

struct PredSet {
    int n;
    uint8_t pic[2];
    int mv[2][2];
};

inline bool Apart(const int *u, const int *v) {
    return Abs(u[0] - v[0]) >= 4 || Abs(u[1] - v[1]) >= 4;
}

inline uint8_t ComparePredSets(const PredSet &a, const PredSet &b) {
    if (a.n != b.n) return 1;
    if (a.n == 0) return 0;
    if (a.n == 1) {
        if (a.pic[0] != b.pic[0]) return 1;
        return Apart(a.mv[0], b.mv[0]) ? 1 : 0;
    }
    const bool same = (a.pic[0] == b.pic[0] && a.pic[1] == b.pic[1]) ||
                      (a.pic[0] == b.pic[1] && a.pic[1] == b.pic[0]);
    if (!same) return 1;
    if (a.pic[0] != a.pic[1]) {
        if (a.pic[0] == b.pic[0]) return (Apart(a.mv[0], b.mv[0]) || Apart(a.mv[1], b.mv[1])) ? 1 : 0;
        return (Apart(a.mv[0], b.mv[1]) || Apart(a.mv[1], b.mv[0])) ? 1 : 0;
    }
    const bool direct = Apart(a.mv[0], b.mv[0]) || Apart(a.mv[1], b.mv[1]);
    const bool crossed = Apart(a.mv[0], b.mv[1]) || Apart(a.mv[1], b.mv[0]);
    return (direct && crossed) ? 1 : 0;
}

inline PredSet PredFromEdge(const DeblockEdgeMeta &e, unsigned g) {
    PredSet r{0, {0, 0}, {{0, 0}, {0, 0}}};
    const unsigned q = g >> 1;
    for (unsigned l = 0; l < 2; ++l) {
        if (e.refIdx[l][q] < 0) continue;
        r.pic[r.n] = e.refSurface[l][q];
        r.mv[r.n][0] = e.mv[l][g][0];
        r.mv[r.n][1] = e.mv[l][g][1];
        ++r.n;
    }
    return r;
}

inline PredSet PredFromMb(const MbCompact &mb, const MbMotion *mot, unsigned part, unsigned blk) {
    PredSet r{0, {0, 0}, {{0, 0}, {0, 0}}};
    if (mb.flags & kMbFlagUniformL0) {
        if (mb.inter.refIdx >= 0) {
            r.n = 1;
            r.pic[0] = mb.inter.refSurface;
            r.mv[0][0] = mb.inter.mvx;
            r.mv[0][1] = mb.inter.mvy;
        }
        return r;
    }
    if (!mot) return r;
    for (unsigned l = 0; l < 2; ++l) {
        if (mot->refIdx[l][part] < 0) continue;
        r.pic[r.n] = mot->refSurface[l][part];
        r.mv[r.n][0] = mot->mv[l][blk][0];
        r.mv[r.n][1] = mot->mv[l][blk][1];
        ++r.n;
    }
    return r;
}

inline void FillEdgeMeta(DeblockEdgeMeta &out, const MbCompact &mb, const MbMotion *mot, bool bottom) {
    out.kind = mb.kind;
    out.qpY = mb.qpY;
    out.qpCb = mb.qpCb;
    out.qpCr = mb.qpCr;
    out.uniformL0 = (mb.flags & kMbFlagUniformL0) ? 1u : 0u;
    const uint8_t *blks = bottom ? kBottomBlk : kRightBlk;
    uint8_t nz = 0;
    for (unsigned g = 0; g < 4; ++g)
        if ((mb.nonZeroLuma >> blks[g]) & 1u) nz |= uint8_t(1u << g);
    out.nzEdge = nz;

    if (mb.flags & kMbFlagUniformL0) {
        for (unsigned g = 0; g < 4; ++g) {
            out.mv[0][g][0] = mb.inter.mvx;
            out.mv[0][g][1] = mb.inter.mvy;
            out.mv[1][g][0] = 0;
            out.mv[1][g][1] = 0;
        }
        out.refSurface[0][0] = out.refSurface[0][1] = mb.inter.refSurface;
        out.refIdx[0][0] = out.refIdx[0][1] = mb.inter.refIdx;
        out.refSurface[1][0] = out.refSurface[1][1] = kNoSurface;
        out.refIdx[1][0] = out.refIdx[1][1] = -1;
    } else if ((mb.flags & kMbFlagFullMotion) && mot) {
        const unsigned q0 = bottom ? 2u : 1u;
        const unsigned q1 = 3u;
        for (unsigned l = 0; l < 2; ++l) {
            for (unsigned g = 0; g < 4; ++g) {
                out.mv[l][g][0] = mot->mv[l][blks[g]][0];
                out.mv[l][g][1] = mot->mv[l][blks[g]][1];
            }
            out.refSurface[l][0] = mot->refSurface[l][q0];
            out.refSurface[l][1] = mot->refSurface[l][q1];
            out.refIdx[l][0] = mot->refIdx[l][q0];
            out.refIdx[l][1] = mot->refIdx[l][q1];
        }
    } else {
        memset(out.mv, 0, sizeof(out.mv));
        out.refSurface[0][0] = out.refSurface[0][1] = kNoSurface;
        out.refSurface[1][0] = out.refSurface[1][1] = kNoSurface;
        out.refIdx[0][0] = out.refIdx[0][1] = -1;
        out.refIdx[1][0] = out.refIdx[1][1] = -1;
    }
}

} // namespace

// =============================================================================
// SlicePool
// =============================================================================

void SlicePool::Reset() {
    m_sliceCount = 0;
    m_implicitCount = 0;
}

void SlicePool::PushSlice(const SliceRecord &sr, const int16_t *implicitWeights, size_t implicitCount) {
    SliceRecord copy = sr;
    if (sr.weightMode == kWeightImplicit) {
        const uint32_t tableIdx = m_implicitCount++;
        int16_t *dst = nullptr;
        if (tableIdx < kInlineImplicitTables) {
            dst = m_inlineImplicit[tableIdx];
        } else {
            const size_t ov = size_t(tableIdx - kInlineImplicitTables);
            const size_t chunk = ov / kImplicitChunkSize;
            const size_t slot = ov % kImplicitChunkSize;
            if (chunk < kMaxOverflowImplicitChunks) {
                if (!m_overflowImplicit[chunk]) {
                    m_overflowImplicit[chunk] =
                        std::make_unique<int16_t[]>(size_t(kImplicitChunkSize) * kImplicitTableSize);
                }
                dst = m_overflowImplicit[chunk].get() + slot * kImplicitTableSize;
            }
        }
        if (dst) {
            const size_t n = implicitCount < kImplicitTableSize ? implicitCount : kImplicitTableSize;
            if (implicitWeights && n > 0) memcpy(dst, implicitWeights, n * sizeof(int16_t));
            if (n < kImplicitTableSize) {
                for (size_t i = n; i < kImplicitTableSize; ++i) dst[i] = 32;
            }
        }
        copy.implicitOffset = tableIdx;
    }

    const uint32_t idx = m_sliceCount++;
    if (idx < kSliceChunkSize) {
        m_inlineSlices[idx] = copy;
        return;
    }
    const size_t chunk = size_t(idx - kSliceChunkSize) / kSliceChunkSize;
    const size_t slot = size_t(idx - kSliceChunkSize) % kSliceChunkSize;
    if (chunk >= kMaxOverflowSliceChunks) return;
    if (!m_overflowSlices[chunk]) {
        m_overflowSlices[chunk] = std::make_unique<SliceRecord[]>(kSliceChunkSize);
    }
    m_overflowSlices[chunk][slot] = copy;
}

const SliceRecord &SlicePool::Slice(uint16_t idx) const {
    if (idx < kSliceChunkSize) return m_inlineSlices[idx];
    const size_t chunk = size_t(idx - kSliceChunkSize) / kSliceChunkSize;
    const size_t slot = size_t(idx - kSliceChunkSize) % kSliceChunkSize;
    return m_overflowSlices[chunk][slot];
}

const int16_t *SlicePool::Implicit(uint32_t tableIdx) const {
    if (tableIdx < kInlineImplicitTables) return m_inlineImplicit[tableIdx];
    const size_t ov = size_t(tableIdx - kInlineImplicitTables);
    const size_t chunk = ov / kImplicitChunkSize;
    const size_t slot = ov % kImplicitChunkSize;
    return m_overflowImplicit[chunk].get() + slot * kImplicitTableSize;
}

// =============================================================================
// RowReconstructor
// =============================================================================

bool RowReconstructor::BeginPicture(uint16_t widthMbs, uint16_t heightMbs,
                                    const CpuPicture *const *refs, unsigned refCount,
                                    const CpuPicture *concealRef, CpuPicture &dst) {
    m_active = false;
    if (!widthMbs || !heightMbs || uint64_t(widthMbs) * heightMbs > 36864u) return false;
    if (!dst.Valid() || dst.WidthMbs() != widthMbs || dst.HeightMbs() != heightMbs) return false;

    m_widthMbs = widthMbs;
    m_heightMbs = heightMbs;
    m_mbCount = uint32_t(widthMbs) * uint32_t(heightMbs);
    m_refCount = refCount > kMaxSlots ? kMaxSlots : refCount;
    for (unsigned i = 0; i < m_refCount; ++i) m_refs[i] = refs ? refs[i] : nullptr;
    for (unsigned i = m_refCount; i < kMaxSlots; ++i) m_refs[i] = nullptr;
    m_concealRef = concealRef;
    m_dst = &dst;

    m_slices.Reset();
    m_contiguousCursor = 0;
    m_reconRows = 0;
    m_partialX = 0;
    m_deblockedRows = 0;
    m_paddedRows = 0;
    m_fallbackMode = false;
    m_currBuf = 0;
    m_stash.Clear();

    m_rowBuf[0].Reset(widthMbs);
    m_rowBuf[1].Reset(widthMbs);
    m_topEdge.resize(widthMbs);
    m_active = true;
    return true;
}

void RowReconstructor::OnSliceHeader(const SliceRecord &sr, const int16_t *implicitWeights, size_t implicitCount) {
    m_slices.PushSlice(sr, implicitWeights, implicitCount);
}

MbRowPacket &RowReconstructor::AcquireRow(uint16_t mby, uint16_t widthMbs, uint16_t startX) {
    m_scratchPacket.Reset(mby, widthMbs, startX);
    return m_scratchPacket;
}

void RowReconstructor::CommitRow(MbRowPacket &pkt) {
    ProcessPacket(pkt);
}

void RowReconstructor::StoreRowMbMeta(PendingRow &row, int mbx, const MbCompact &mb, const MbMotion *fullMot) {
    MbCompact copy = mb;
    if ((mb.flags & kMbFlagFullMotion) && fullMot) {
        copy.inter.motionIdx = static_cast<uint16_t>(row.fullMotion.size());
        row.fullMotion.push_back(*fullMot);
    }
    row.mbs[size_t(mbx)] = copy;
}

void RowReconstructor::AdvanceCompletedRow(int mby) {
    // Row `mby` is now fully reconstructed in m_rowBuf[m_currBuf].
    // Deblock row `mby - 1` (in m_rowBuf[1 - m_currBuf]), then pad L/R of row `mby - 2`.
    if (mby > 0) {
        DeblockRow(mby - 1, m_rowBuf[1 - m_currBuf]);
        m_deblockedRows = mby;
        if (mby >= 2) {
            m_dst->PadLeftRightMbRow(mby - 2);
            m_paddedRows = mby - 1;
        }
    }
    m_currBuf ^= 1;
    m_rowBuf[m_currBuf].fullMotion.clear();
    m_reconRows = mby + 1;
    m_partialX = 0;
}

void RowReconstructor::StashPacket(const MbRowPacket &pkt) {
    if (m_faultHook) m_faultHook(FaultSite::stashPacket, m_faultCtx);
    if (!m_fallbackMode) {
        m_fallbackMode = true;
        m_stash.Reset(m_mbCount);
    }
    const uint32_t baseCoeffs = static_cast<uint32_t>(m_stash.coeffs.size());
    const uint32_t basePcm = static_cast<uint32_t>(m_stash.pcm.size());
    if (!pkt.coeffs.empty())
        m_stash.coeffs.insert(m_stash.coeffs.end(), pkt.coeffs.begin(), pkt.coeffs.end());
    if (!pkt.pcm.empty())
        m_stash.pcm.insert(m_stash.pcm.end(), pkt.pcm.begin(), pkt.pcm.end());

    const uint32_t rowBase = uint32_t(pkt.mby) * m_widthMbs;
    const unsigned count = unsigned(pkt.mbEnd) - unsigned(pkt.mbStart);
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t addr = rowBase + uint32_t(pkt.mbStart) + i;
        if (addr >= m_mbCount) continue;
        MbCompact copy = pkt.mbs[i];
        copy.coeffOffset += (copy.kind == kMbIntraPcm ? basePcm : baseCoeffs);
        if (copy.flags & kMbFlagFullMotion) {
            const uint32_t newMotIdx = static_cast<uint32_t>(m_stash.fullMotion.size());
            m_stash.fullMotion.push_back(pkt.fullMotion[copy.inter.motionIdx]);
            // Note: fallback stash can hold > 65535 only if > 65535 MBs, but max MBs is 36864 so uint16_t always fits.
            copy.inter.motionIdx = static_cast<uint16_t>(newMotIdx);
        }
        m_stash.mbs[addr] = copy;
        m_stash.present[addr] = 1;
    }
}

void RowReconstructor::ProcessPacket(const MbRowPacket &pkt) {
    if (!m_active || pkt.mbEnd <= pkt.mbStart) return;
    if (pkt.mby >= m_heightMbs || pkt.mbEnd > m_widthMbs) return;

    const uint32_t pktAddr = uint32_t(pkt.mby) * m_widthMbs + uint32_t(pkt.mbStart);
    if (m_fallbackMode || pktAddr != m_contiguousCursor) {
        StashPacket(pkt);
        return;
    }

    const int mby = int(pkt.mby);
    const unsigned count = unsigned(pkt.mbEnd) - unsigned(pkt.mbStart);
    const int16_t *coeffsBase = pkt.coeffs.data();
    const uint8_t *pcmBase = pkt.pcm.data();
    PendingRow &currRow = m_rowBuf[m_currBuf];

    for (unsigned i = 0; i < count; ++i) {
        const int mbx = int(pkt.mbStart) + int(i);
        const MbCompact &mb = pkt.mbs[i];
        const MbMotion *mot = (mb.flags & kMbFlagFullMotion) ? &pkt.fullMotion[mb.inter.motionIdx] : nullptr;
        ReconstructMb(mbx, mby, mb, mot, coeffsBase, pcmBase);
        StoreRowMbMeta(currRow, mbx, mb, mot);
    }

    m_contiguousCursor += count;
    m_partialX = int(pkt.mbEnd);
    if (m_partialX == int(m_widthMbs)) {
        AdvanceCompletedRow(mby);
    }
}

void RowReconstructor::AbortPicture() noexcept {
    m_active = false;
    m_fallbackMode = false;
    m_contiguousCursor = 0;
    m_reconRows = 0;
    m_partialX = 0;
    m_deblockedRows = 0;
    m_paddedRows = 0;
    m_currBuf = 0;
    m_rowBuf[0].fullMotion.clear();
    m_rowBuf[1].fullMotion.clear();
    m_stash.Clear();
}

void RowReconstructor::EndPicture() {
    if (!m_active) return;
    if (m_faultHook) m_faultHook(FaultSite::endPicture, m_faultCtx);

    // Finish any remaining rows (partial row, concealed MBs, or fallback stashed rows) in strict raster order.
    if (m_reconRows < int(m_heightMbs)) {
        const int16_t *stashCoeffs = m_stash.coeffs.data();
        const uint8_t *stashPcm = m_stash.pcm.data();
        for (int mby = m_reconRows; mby < int(m_heightMbs); ++mby) {
            PendingRow &currRow = m_rowBuf[m_currBuf];
            const int startX = (mby == m_reconRows) ? m_partialX : 0;
            for (int mbx = startX; mbx < int(m_widthMbs); ++mbx) {
                const uint32_t addr = uint32_t(mby) * m_widthMbs + uint32_t(mbx);
                if (m_fallbackMode && m_stash.present[addr]) {
                    const MbCompact &mb = m_stash.mbs[addr];
                    const MbMotion *mot = (mb.flags & kMbFlagFullMotion) ? &m_stash.fullMotion[mb.inter.motionIdx] : nullptr;
                    ReconstructMb(mbx, mby, mb, mot, stashCoeffs, stashPcm);
                    StoreRowMbMeta(currRow, mbx, mb, mot);
                } else {
                    ConcealMb(mbx, mby);
                    MbCompact conc{};
                    conc.kind = kMbConcealed;
                    StoreRowMbMeta(currRow, mbx, conc, nullptr);
                }
            }
            AdvanceCompletedRow(mby);
        }
    }

    // Deblock the final row (heightMbs - 1), which is sitting in m_rowBuf[1 - m_currBuf].
    if (m_deblockedRows < int(m_heightMbs)) {
        DeblockRow(int(m_heightMbs) - 1, m_rowBuf[1 - m_currBuf]);
        m_deblockedRows = int(m_heightMbs);
    }

    // Pad L/R for any remaining unpadded rows (typically the last 2 rows), then top and bottom borders.
    for (int r = m_paddedRows; r < int(m_heightMbs); ++r)
        m_dst->PadLeftRightMbRow(r);
    m_paddedRows = int(m_heightMbs);
    m_dst->PadTop();
    m_dst->PadBottom();
    m_active = false;
}

// =============================================================================
// Macroblock Reconstruction
// =============================================================================

void RowReconstructor::ConcealMb(int mbx, int mby) {
    const int sY = m_dst->StrideY();
    const int sC = m_dst->StrideC();
    uint8_t *dstY = m_dst->Y() + ptrdiff_t(mby * 16) * sY + mbx * 16;
    uint8_t *dstCb = m_dst->Cb() + ptrdiff_t(mby * 8) * sC + mbx * 8;
    uint8_t *dstCr = m_dst->Cr() + ptrdiff_t(mby * 8) * sC + mbx * 8;

    if (!m_concealRef || !m_concealRef->Valid()) {
        FillRect(dstY, sY, 16, 16, 128);
        FillRect(dstCb, sC, 8, 8, 128);
        FillRect(dstCr, sC, 8, 8, 128);
        return;
    }

    const int cwY = m_concealRef->WidthY(), chY = m_concealRef->HeightY(), csY = m_concealRef->StrideY();
    const int cwC = m_concealRef->WidthC(), chC = m_concealRef->HeightC(), csC = m_concealRef->StrideC();
    if (mbx * 16 + 16 <= cwY && mby * 16 + 16 <= chY) {
        const uint8_t *srcY = m_concealRef->Y() + ptrdiff_t(mby * 16) * csY + mbx * 16;
        for (int y = 0; y < 16; ++y) memcpy(dstY + ptrdiff_t(y) * sY, srcY + ptrdiff_t(y) * csY, 16);
        const uint8_t *srcCb = m_concealRef->Cb() + ptrdiff_t(mby * 8) * csC + mbx * 8;
        const uint8_t *srcCr = m_concealRef->Cr() + ptrdiff_t(mby * 8) * csC + mbx * 8;
        for (int y = 0; y < 8; ++y) {
            memcpy(dstCb + ptrdiff_t(y) * sC, srcCb + ptrdiff_t(y) * csC, 8);
            memcpy(dstCr + ptrdiff_t(y) * sC, srcCr + ptrdiff_t(y) * csC, 8);
        }
        return;
    }

    for (int y = 0; y < 16; ++y) {
        const int sy = Clip3(0, chY - 1, mby * 16 + y);
        const uint8_t *srcRow = m_concealRef->Y() + ptrdiff_t(sy) * csY;
        uint8_t *dstRow = dstY + ptrdiff_t(y) * sY;
        for (int x = 0; x < 16; ++x) dstRow[x] = srcRow[Clip3(0, cwY - 1, mbx * 16 + x)];
    }
    for (int y = 0; y < 8; ++y) {
        const int sy = Clip3(0, chC - 1, mby * 8 + y);
        const uint8_t *sCb = m_concealRef->Cb() + ptrdiff_t(sy) * csC;
        const uint8_t *sCr = m_concealRef->Cr() + ptrdiff_t(sy) * csC;
        uint8_t *dCb = dstCb + ptrdiff_t(y) * sC;
        uint8_t *dCr = dstCr + ptrdiff_t(y) * sC;
        for (int x = 0; x < 8; ++x) {
            const int sx = Clip3(0, cwC - 1, mbx * 8 + x);
            dCb[x] = sCb[sx];
            dCr[x] = sCr[sx];
        }
    }
}

void RowReconstructor::ReconstructIntraChroma(int mbx, int mby, const MbCompact &mb, const int16_t *&cptr) {
    const int sC = m_dst->StrideC();
    const bool availLeft = (mb.neighbours & kIntraAvailA) != 0;
    const bool availTop = (mb.neighbours & kIntraAvailB) != 0;
    const bool availCorner = (mb.neighbours & kIntraAvailD) != 0;
    uint8_t *planes[2] = {
        m_dst->Cb() + ptrdiff_t(mby * 8) * sC + mbx * 8,
        m_dst->Cr() + ptrdiff_t(mby * 8) * sC + mbx * 8,
    };
    const uint32_t mask = mb.codedMask;
    for (unsigned c = 0; c < 2; ++c) {
        PredIntraChroma8x8(planes[c], sC, mb.chromaMode, availLeft, availTop, availCorner);
        const uint32_t cMask = (mask >> (16u + c * 4u)) & 0xFu;
        if (cMask) {
            for (unsigned b = 0; b < 4; ++b) {
                if (!(cMask & (1u << b))) continue;
                AddResidual4x4InPlace(cptr, planes[c] + ptrdiff_t(int(b >> 1) * 4) * sC + int(b & 1) * 4, sC);
                cptr += 16;
            }
        }
    }
}

void RowReconstructor::ReconstructInterUniform(int mbx, int mby, const MbCompact &mb, const SliceRecord &sr) {
    const int sY = m_dst->StrideY();
    const int sC = m_dst->StrideC();
    uint8_t *dstY = m_dst->Y() + ptrdiff_t(mby * 16) * sY + mbx * 16;
    uint8_t *dstCb = m_dst->Cb() + ptrdiff_t(mby * 8) * sC + mbx * 8;
    uint8_t *dstCr = m_dst->Cr() + ptrdiff_t(mby * 8) * sC + mbx * 8;

    const int refIdx = mb.inter.refIdx;
    const CpuPicture *ref = refIdx >= 0 ? Surface(mb.inter.refSurface) : nullptr;
    if (!ref) {
        FillRect(dstY, sY, 16, 16, 128);
        FillRect(dstCb, sC, 8, 8, 128);
        FillRect(dstCr, sC, 8, 8, 128);
        return;
    }

    const int mvx = mb.inter.mvx;
    const int mvy = mb.inter.mvy;
    McLuma(ref->Y(), ref->StrideY(), ref->WidthY(), ref->HeightY(),
           mbx * 16 + (mvx >> 2), mby * 16 + (mvy >> 2), mvx & 3, mvy & 3,
           dstY, sY, 16, 16);
    McChroma(ref->Cb(), ref->StrideC(), ref->WidthC(), ref->HeightC(),
             mbx * 8 + (mvx >> 3), mby * 8 + (mvy >> 3), mvx & 7, mvy & 7,
             dstCb, sC, 8, 8);
    McChroma(ref->Cr(), ref->StrideC(), ref->WidthC(), ref->HeightC(),
             mbx * 8 + (mvx >> 3), mby * 8 + (mvy >> 3), mvx & 7, mvy & 7,
             dstCr, sC, 8, 8);

    if (sr.weightMode == kWeightExplicit) [[unlikely]] {
        WeightUniInPlace(dstY, sY, 16, 16, sr.weights[0][refIdx][0][0], sr.weights[0][refIdx][0][1], sr.lumaLog2Wd);
        WeightUniInPlace(dstCb, sC, 8, 8, sr.weights[0][refIdx][1][0], sr.weights[0][refIdx][1][1], sr.chromaLog2Wd);
        WeightUniInPlace(dstCr, sC, 8, 8, sr.weights[0][refIdx][2][0], sr.weights[0][refIdx][2][1], sr.chromaLog2Wd);
    }
}

void RowReconstructor::ReconstructInterRect(int mbx, int mby, int bx4, int by4, int bw4, int bh4,
                                            unsigned part, unsigned blkIdx,
                                            const MbMotion &mot, const SliceRecord &sr) {
    const int sY = m_dst->StrideY();
    const int sC = m_dst->StrideC();
    const int bwY = bw4 * 4, bhY = bh4 * 4;
    const int bwC = bw4 * 2, bhC = bh4 * 2;
    const int xY = mbx * 16 + bx4 * 4, yY = mby * 16 + by4 * 4;
    const int xC = mbx * 8 + bx4 * 2, yC = mby * 8 + by4 * 2;
    uint8_t *dstY = m_dst->Y() + ptrdiff_t(yY) * sY + xY;
    uint8_t *dstCb = m_dst->Cb() + ptrdiff_t(yC) * sC + xC;
    uint8_t *dstCr = m_dst->Cr() + ptrdiff_t(yC) * sC + xC;

    const int r0 = mot.refIdx[0][part];
    const int r1 = mot.refIdx[1][part];
    const unsigned flags = (r0 >= 0 ? 1u : 0u) | (r1 >= 0 ? 2u : 0u);
    const CpuPicture *ref0 = (flags & 1u) ? Surface(mot.refSurface[0][part]) : nullptr;
    const CpuPicture *ref1 = (flags & 2u) ? Surface(mot.refSurface[1][part]) : nullptr;
    const bool usable = flags != 0 && (!(flags & 1u) || ref0) && (!(flags & 2u) || ref1);
    if (!usable) {
        FillRect(dstY, sY, bwY, bhY, 128);
        FillRect(dstCb, sC, bwC, bhC, 128);
        FillRect(dstCr, sC, bwC, bhC, 128);
        return;
    }

    if (flags != 3u) {
        const unsigned l = (flags == 1u) ? 0u : 1u;
        const int r = l ? r1 : r0;
        const CpuPicture *ref = l ? ref1 : ref0;
        const int mvx = mot.mv[l][blkIdx][0];
        const int mvy = mot.mv[l][blkIdx][1];
        McLuma(ref->Y(), ref->StrideY(), ref->WidthY(), ref->HeightY(),
               xY + (mvx >> 2), yY + (mvy >> 2), mvx & 3, mvy & 3, dstY, sY, bwY, bhY);
        McChroma(ref->Cb(), ref->StrideC(), ref->WidthC(), ref->HeightC(),
                 xC + (mvx >> 3), yC + (mvy >> 3), mvx & 7, mvy & 7, dstCb, sC, bwC, bhC);
        McChroma(ref->Cr(), ref->StrideC(), ref->WidthC(), ref->HeightC(),
                 xC + (mvx >> 3), yC + (mvy >> 3), mvx & 7, mvy & 7, dstCr, sC, bwC, bhC);
        if (sr.weightMode == kWeightExplicit) {
            WeightUniInPlace(dstY, sY, bwY, bhY, sr.weights[l][r][0][0], sr.weights[l][r][0][1], sr.lumaLog2Wd);
            WeightUniInPlace(dstCb, sC, bwC, bhC, sr.weights[l][r][1][0], sr.weights[l][r][1][1], sr.chromaLog2Wd);
            WeightUniInPlace(dstCr, sC, bwC, bhC, sr.weights[l][r][2][0], sr.weights[l][r][2][1], sr.chromaLog2Wd);
        }
        return;
    }

    // Bi-prediction: list 0 into dst, list 1 into stack temp, then blend/weight into dst.
    alignas(16) uint8_t tmpY[16 * 16];
    alignas(16) uint8_t tmpCb[8 * 8];
    alignas(16) uint8_t tmpCr[8 * 8];
    const int mvx0 = mot.mv[0][blkIdx][0], mvy0 = mot.mv[0][blkIdx][1];
    const int mvx1 = mot.mv[1][blkIdx][0], mvy1 = mot.mv[1][blkIdx][1];

    McLuma(ref0->Y(), ref0->StrideY(), ref0->WidthY(), ref0->HeightY(),
           xY + (mvx0 >> 2), yY + (mvy0 >> 2), mvx0 & 3, mvy0 & 3, dstY, sY, bwY, bhY);
    McLuma(ref1->Y(), ref1->StrideY(), ref1->WidthY(), ref1->HeightY(),
           xY + (mvx1 >> 2), yY + (mvy1 >> 2), mvx1 & 3, mvy1 & 3, tmpY, 16, bwY, bhY);

    McChroma(ref0->Cb(), ref0->StrideC(), ref0->WidthC(), ref0->HeightC(),
             xC + (mvx0 >> 3), yC + (mvy0 >> 3), mvx0 & 7, mvy0 & 7, dstCb, sC, bwC, bhC);
    McChroma(ref1->Cb(), ref1->StrideC(), ref1->WidthC(), ref1->HeightC(),
             xC + (mvx1 >> 3), yC + (mvy1 >> 3), mvx1 & 7, mvy1 & 7, tmpCb, 8, bwC, bhC);

    McChroma(ref0->Cr(), ref0->StrideC(), ref0->WidthC(), ref0->HeightC(),
             xC + (mvx0 >> 3), yC + (mvy0 >> 3), mvx0 & 7, mvy0 & 7, dstCr, sC, bwC, bhC);
    McChroma(ref1->Cr(), ref1->StrideC(), ref1->WidthC(), ref1->HeightC(),
             xC + (mvx1 >> 3), yC + (mvy1 >> 3), mvx1 & 7, mvy1 & 7, tmpCr, 8, bwC, bhC);

    if (sr.weightMode == kWeightDefault) {
        BiAvg(dstY, sY, tmpY, 16, dstY, sY, bwY, bhY);
        BiAvg(dstCb, sC, tmpCb, 8, dstCb, sC, bwC, bhC);
        BiAvg(dstCr, sC, tmpCr, 8, dstCr, sC, bwC, bhC);
    } else if (sr.weightMode == kWeightImplicit) {
        const int16_t *imp = m_slices.Implicit(sr.implicitOffset);
        const int w1 = imp[unsigned(r0) * 32u + unsigned(r1)];
        WeightBiImplicit(dstY, sY, tmpY, 16, dstY, sY, bwY, bhY, w1);
        WeightBiImplicit(dstCb, sC, tmpCb, 8, dstCb, sC, bwC, bhC, w1);
        WeightBiImplicit(dstCr, sC, tmpCr, 8, dstCr, sC, bwC, bhC, w1);
    } else {
        WeightBi(dstY, sY, tmpY, 16, dstY, sY, bwY, bhY,
                 sr.weights[0][r0][0][0], sr.weights[0][r0][0][1],
                 sr.weights[1][r1][0][0], sr.weights[1][r1][0][1], sr.lumaLog2Wd);
        WeightBi(dstCb, sC, tmpCb, 8, dstCb, sC, bwC, bhC,
                 sr.weights[0][r0][1][0], sr.weights[0][r0][1][1],
                 sr.weights[1][r1][1][0], sr.weights[1][r1][1][1], sr.chromaLog2Wd);
        WeightBi(dstCr, sC, tmpCr, 8, dstCr, sC, bwC, bhC,
                 sr.weights[0][r0][2][0], sr.weights[0][r0][2][1],
                 sr.weights[1][r1][2][0], sr.weights[1][r1][2][1], sr.chromaLog2Wd);
    }
}

void RowReconstructor::ReconstructInterFull(int mbx, int mby, const MbMotion &mot, const SliceRecord &sr) {
    bool qUniform[4];
    for (unsigned q = 0; q < 4; ++q) {
        const unsigned b0 = q * 4u;
        qUniform[q] = SameSubMotion(mot, q, b0, q, b0 + 1) &&
                      SameSubMotion(mot, q, b0, q, b0 + 2) &&
                      SameSubMotion(mot, q, b0, q, b0 + 3);
    }
    const bool topSame = qUniform[0] && qUniform[1] && SameSubMotion(mot, 0, 0, 1, 4);
    const bool botSame = qUniform[2] && qUniform[3] && SameSubMotion(mot, 2, 8, 3, 12);
    if (topSame && botSame && SameSubMotion(mot, 0, 0, 2, 8)) {
        ReconstructInterRect(mbx, mby, 0, 0, 4, 4, 0, 0, mot, sr);
        return;
    }
    if (topSame && botSame) {
        ReconstructInterRect(mbx, mby, 0, 0, 4, 2, 0, 0, mot, sr);
        ReconstructInterRect(mbx, mby, 0, 2, 4, 2, 2, 8, mot, sr);
        return;
    }
    const bool leftSame = qUniform[0] && qUniform[2] && SameSubMotion(mot, 0, 0, 2, 8);
    const bool rightSame = qUniform[1] && qUniform[3] && SameSubMotion(mot, 1, 4, 3, 12);
    if (leftSame && rightSame) {
        ReconstructInterRect(mbx, mby, 0, 0, 2, 4, 0, 0, mot, sr);
        ReconstructInterRect(mbx, mby, 2, 0, 2, 4, 1, 4, mot, sr);
        return;
    }

    for (unsigned q = 0; q < 4; ++q) {
        const int qx = int(q & 1u) * 2;
        const int qy = int(q >> 1u) * 2;
        const unsigned b0 = q * 4u;
        if (qUniform[q]) {
            ReconstructInterRect(mbx, mby, qx, qy, 2, 2, q, b0, mot, sr);
        } else if (SameSubMotion(mot, q, b0, q, b0 + 1) && SameSubMotion(mot, q, b0 + 2, q, b0 + 3)) {
            ReconstructInterRect(mbx, mby, qx, qy, 2, 1, q, b0, mot, sr);
            ReconstructInterRect(mbx, mby, qx, qy + 1, 2, 1, q, b0 + 2, mot, sr);
        } else if (SameSubMotion(mot, q, b0, q, b0 + 2) && SameSubMotion(mot, q, b0 + 1, q, b0 + 3)) {
            ReconstructInterRect(mbx, mby, qx, qy, 1, 2, q, b0, mot, sr);
            ReconstructInterRect(mbx, mby, qx + 1, qy, 1, 2, q, b0 + 1, mot, sr);
        } else {
            for (unsigned s = 0; s < 4; ++s) {
                const unsigned blk = b0 + s;
                ReconstructInterRect(mbx, mby, int(kBx[blk]), int(kBy[blk]), 1, 1, q, blk, mot, sr);
            }
        }
    }
}

void RowReconstructor::ReconstructMb(int mbx, int mby, const MbCompact &mb, const MbMotion *fullMot,
                                     const int16_t *coeffsBase, const uint8_t *pcmBase) {
    const int sY = m_dst->StrideY();
    const int sC = m_dst->StrideC();
    uint8_t *dstY = m_dst->Y() + ptrdiff_t(mby * 16) * sY + mbx * 16;

    if (mb.kind == kMbInter) [[likely]] {
        const SliceRecord &sr = m_slices.Slice(mb.slice);
        if (mb.flags & kMbFlagUniformL0) [[likely]] {
            ReconstructInterUniform(mbx, mby, mb, sr);
        } else if (fullMot) {
            ReconstructInterFull(mbx, mby, *fullMot, sr);
        } else {
            FillRect(dstY, sY, 16, 16, 128);
            FillRect(m_dst->Cb() + ptrdiff_t(mby * 8) * sC + mbx * 8, sC, 8, 8, 128);
            FillRect(m_dst->Cr() + ptrdiff_t(mby * 8) * sC + mbx * 8, sC, 8, 8, 128);
        }
        const uint32_t mask = mb.codedMask;
        if (!mask) return;
        const int16_t *cptr = coeffsBase + mb.coeffOffset;
        if (mask & 0xFFFFu) {
            if (mb.flags & kMbCompactTransform8x8) {
                for (unsigned b8 = 0; b8 < 4; ++b8) {
                    if (!(mask & (1u << (b8 * 4u)))) continue;
                    AddResidual8x8InPlace(cptr, dstY + ptrdiff_t(int(b8 >> 1) * 8) * sY + int(b8 & 1) * 8, sY);
                    cptr += 64;
                }
            } else {
                uint32_t lm = mask & 0xFFFFu;
                while (lm) {
                    const unsigned blk = static_cast<unsigned>(std::countr_zero(lm));
                    lm &= lm - 1u;
                    AddResidual4x4InPlace(cptr, dstY + ptrdiff_t(int(kBy[blk]) * 4) * sY + int(kBx[blk]) * 4, sY);
                    cptr += 16;
                }
            }
        }
        if (mask >> 16) {
            uint8_t *dstC[2] = {
                m_dst->Cb() + ptrdiff_t(mby * 8) * sC + mbx * 8,
                m_dst->Cr() + ptrdiff_t(mby * 8) * sC + mbx * 8,
            };
            uint32_t cm = (mask >> 16) & 0xFFu;
            while (cm) {
                const unsigned idx = static_cast<unsigned>(std::countr_zero(cm));
                cm &= cm - 1u;
                const unsigned c = idx >> 2;
                const unsigned b = idx & 3u;
                AddResidual4x4InPlace(cptr, dstC[c] + ptrdiff_t(int(b >> 1) * 4) * sC + int(b & 1) * 4, sC);
                cptr += 16;
            }
        }
        return;
    }

    switch (mb.kind) {
    case kMbIntraPcm: {
        const uint8_t *s = pcmBase + mb.coeffOffset;
        for (int y = 0; y < 16; ++y) memcpy(dstY + ptrdiff_t(y) * sY, s + y * 16, 16);
        s += 256;
        uint8_t *dstCb = m_dst->Cb() + ptrdiff_t(mby * 8) * sC + mbx * 8;
        uint8_t *dstCr = m_dst->Cr() + ptrdiff_t(mby * 8) * sC + mbx * 8;
        for (int y = 0; y < 8; ++y) memcpy(dstCb + ptrdiff_t(y) * sC, s + y * 8, 8);
        s += 64;
        for (int y = 0; y < 8; ++y) memcpy(dstCr + ptrdiff_t(y) * sC, s + y * 8, 8);
        break;
    }
    case kMbIntra4x4: {
        const bool availA = (mb.neighbours & kIntraAvailA) != 0;
        const bool availB = (mb.neighbours & kIntraAvailB) != 0;
        const bool availC = (mb.neighbours & kIntraAvailC) != 0;
        const bool availD = (mb.neighbours & kIntraAvailD) != 0;
        const int16_t *cptr = coeffsBase + mb.coeffOffset;
        for (unsigned blk = 0; blk < 16; ++blk) {
            const int bx = kBx[blk], by = kBy[blk];
            const bool left = bx > 0 || availA;
            const bool top = by > 0 || availB;
            const bool corner = (bx > 0 && by > 0) || (bx == 0 && by > 0 && availA) ||
                                (by == 0 && bx > 0 && availB) || (bx == 0 && by == 0 && availD);
            const bool topRight = (by == 0) ? (bx < 3 ? availB : availC) : (bx < 3 && blk != 3 && blk != 11);
            const unsigned mode = (mb.intraModes[blk >> 3] >> ((blk & 7u) * 4u)) & 15u;
            uint8_t *blkDst = dstY + ptrdiff_t(by * 4) * sY + bx * 4;
            PredIntra4x4(blkDst, sY, mode, left, top, corner, topRight);
            if (mb.codedMask & (1u << blk)) {
                AddResidual4x4InPlace(cptr, blkDst, sY);
                cptr += 16;
            }
        }
        ReconstructIntraChroma(mbx, mby, mb, cptr);
        break;
    }
    case kMbIntra8x8: {
        const bool availA = (mb.neighbours & kIntraAvailA) != 0;
        const bool availB = (mb.neighbours & kIntraAvailB) != 0;
        const bool availC = (mb.neighbours & kIntraAvailC) != 0;
        const bool availD = (mb.neighbours & kIntraAvailD) != 0;
        const int16_t *cptr = coeffsBase + mb.coeffOffset;
        for (unsigned b8 = 0; b8 < 4; ++b8) {
            const int bx = int(b8 & 1u), by = int(b8 >> 1u);
            const bool left = bx > 0 || availA;
            const bool top = by > 0 || availB;
            const bool corner = (b8 == 3) || (b8 == 0 && availD) || (b8 == 1 && availB) || (b8 == 2 && availA);
            const bool topRight = (b8 == 0) ? availB : (b8 == 1) ? availC : (b8 == 2);
            const unsigned mode = (mb.intraModes[0] >> (b8 * 4u)) & 15u;
            uint8_t *blkDst = dstY + ptrdiff_t(by * 8) * sY + bx * 8;
            PredIntra8x8(blkDst, sY, mode, left, top, corner, topRight);
            if (mb.codedMask & (1u << (b8 * 4u))) {
                AddResidual8x8InPlace(cptr, blkDst, sY);
                cptr += 64;
            }
        }
        ReconstructIntraChroma(mbx, mby, mb, cptr);
        break;
    }
    case kMbIntra16x16: {
        const bool availA = (mb.neighbours & kIntraAvailA) != 0;
        const bool availB = (mb.neighbours & kIntraAvailB) != 0;
        const bool availD = (mb.neighbours & kIntraAvailD) != 0;
        PredIntra16x16(dstY, sY, mb.intra16Mode, availA, availB, availD);
        const int16_t *cptr = coeffsBase + mb.coeffOffset;
        uint32_t lm = mb.codedMask & 0xFFFFu;
        while (lm) {
            const unsigned blk = static_cast<unsigned>(std::countr_zero(lm));
            lm &= lm - 1u;
            AddResidual4x4InPlace(cptr, dstY + ptrdiff_t(int(kBy[blk]) * 4) * sY + int(kBx[blk]) * 4, sY);
            cptr += 16;
        }
        ReconstructIntraChroma(mbx, mby, mb, cptr);
        break;
    }
    default:
        ConcealMb(mbx, mby);
        break;
    }
}

// =============================================================================
// Trailing-1-Row AVX2 Deblocking Filter (Clause 8.7)
// =============================================================================

void RowReconstructor::DeblockRow(int mby, const PendingRow &row) {
    const int sY = m_dst->StrideY();
    const int sC = m_dst->StrideC();
    uint8_t *rowY = m_dst->Y() + ptrdiff_t(mby * 16) * sY;
    uint8_t *rowCb = m_dst->Cb() + ptrdiff_t(mby * 8) * sC;
    uint8_t *rowCr = m_dst->Cr() + ptrdiff_t(mby * 8) * sC;

    DeblockEdgeMeta leftEdge{};
    leftEdge.kind = kMbConcealed;

    for (int mbx = 0; mbx < int(m_widthMbs); ++mbx) {
        const MbCompact &q = row.mbs[size_t(mbx)];
        const MbMotion *qMot = (q.flags & kMbFlagFullMotion) ? &row.fullMotion[q.inter.motionIdx] : nullptr;

        if (q.kind != kMbConcealed && (q.neighbours & kFilterInternalEdges)) {
            const SliceRecord &sr = m_slices.Slice(q.slice);
            const bool qIntra = IsIntra(q.kind);
            const bool qT8 = (q.flags & kMbCompactTransform8x8) != 0;
            const bool qUniL0 = (q.flags & kMbFlagUniformL0) != 0;
            const int offA = sr.filterOffsetA;
            const int offB = sr.filterOffsetB;

            uint8_t *mbY = rowY + mbx * 16;
            uint8_t *mbCb = rowCb + mbx * 8;
            uint8_t *mbCr = rowCr + mbx * 8;

            // Helper to filter one edge given bs[4] and neighbour QPs.
            auto filterEdge = [&](unsigned dir, unsigned e, const uint8_t bs[4],
                                  uint8_t pQpY, uint8_t pQpCb, uint8_t pQpCr) {
                if (!(bs[0] | bs[1] | bs[2] | bs[3])) return;
                const int qPavY = (int(pQpY) + int(q.qpY) + 1) >> 1;
                const int iAY = Clip3(0, 51, qPavY + offA);
                const int iBY = Clip3(0, 51, qPavY + offB);
                const int alphaY = kAlpha[iAY];
                const int betaY = kBeta[iBY];

                if (alphaY && betaY) {
                    uint8_t *edgeY = dir ? (mbY + ptrdiff_t(int(e) * 4) * sY) : (mbY + int(e) * 4);
                    if (bs[0] == 4) {
                        if (dir) DeblockLumaH_Bs4(edgeY, sY, alphaY, betaY);
                        else DeblockLumaV_Bs4(edgeY, sY, alphaY, betaY);
                    } else {
                        const int8_t tc[4] = {
                            bs[0] ? kTc0[iAY][bs[0] - 1] : int8_t(0),
                            bs[1] ? kTc0[iAY][bs[1] - 1] : int8_t(0),
                            bs[2] ? kTc0[iAY][bs[2] - 1] : int8_t(0),
                            bs[3] ? kTc0[iAY][bs[3] - 1] : int8_t(0),
                        };
                        if (dir) DeblockLumaH_Bs123(edgeY, sY, bs, alphaY, betaY, tc);
                        else DeblockLumaV_Bs123(edgeY, sY, bs, alphaY, betaY, tc);
                    }
                }

                if (e & 1u) return;
                const int qPavCb = (int(pQpCb) + int(q.qpCb) + 1) >> 1;
                const int iACb = Clip3(0, 51, qPavCb + offA);
                const int iBCb = Clip3(0, 51, qPavCb + offB);
                const int alphaCb = kAlpha[iACb], betaCb = kBeta[iBCb];

                const int qPavCr = (int(pQpCr) + int(q.qpCr) + 1) >> 1;
                const int iACr = Clip3(0, 51, qPavCr + offA);
                const int iBCr = Clip3(0, 51, qPavCr + offB);
                const int alphaCr = kAlpha[iACr], betaCr = kBeta[iBCr];

                if (!((alphaCb && betaCb) || (alphaCr && betaCr))) return;
                uint8_t *edgeCb = dir ? (mbCb + ptrdiff_t(int(e) * 2) * sC) : (mbCb + int(e) * 2);
                uint8_t *edgeCr = dir ? (mbCr + ptrdiff_t(int(e) * 2) * sC) : (mbCr + int(e) * 2);
                if (bs[0] == 4) {
                    if (dir) DeblockChromaH_Bs4(edgeCb, edgeCr, sC, alphaCb, betaCb, alphaCr, betaCr);
                    else DeblockChromaV_Bs4(edgeCb, edgeCr, sC, alphaCb, betaCb, alphaCr, betaCr);
                } else {
                    const int8_t tcCb[4] = {
                        bs[0] ? kTc0[iACb][bs[0] - 1] : int8_t(0),
                        bs[1] ? kTc0[iACb][bs[1] - 1] : int8_t(0),
                        bs[2] ? kTc0[iACb][bs[2] - 1] : int8_t(0),
                        bs[3] ? kTc0[iACb][bs[3] - 1] : int8_t(0),
                    };
                    const int8_t tcCr[4] = {
                        bs[0] ? kTc0[iACr][bs[0] - 1] : int8_t(0),
                        bs[1] ? kTc0[iACr][bs[1] - 1] : int8_t(0),
                        bs[2] ? kTc0[iACr][bs[2] - 1] : int8_t(0),
                        bs[3] ? kTc0[iACr][bs[3] - 1] : int8_t(0),
                    };
                    if (dir) DeblockChromaH_Bs123(edgeCb, edgeCr, sC, bs, alphaCb, betaCb, tcCb, alphaCr, betaCr, tcCr);
                    else DeblockChromaV_Bs123(edgeCb, edgeCr, sC, bs, alphaCb, betaCb, tcCb, alphaCr, betaCr, tcCr);
                }
            };

            // Compute bS[4] for MB boundary edge e == 0 against `pEdge` (left or top).
            auto deriveMbEdgeBs = [&](const DeblockEdgeMeta &pEdge, bool horiz, uint8_t bs[4]) {
                if (qIntra || IsIntra(pEdge.kind)) {
                    bs[0] = bs[1] = bs[2] = bs[3] = 4;
                    return;
                }
                const uint8_t *qBlks = horiz ? kTopBlk : kLeftBlk;
                // Fast path: both uniform L0 with zero coded luma along edge.
                if (qUniL0 && pEdge.uniformL0 && pEdge.nzEdge == 0) {
                    const uint32_t qEdgeNz = ((q.nonZeroLuma >> qBlks[0]) & 1u) |
                                             ((q.nonZeroLuma >> qBlks[1]) & 1u) |
                                             ((q.nonZeroLuma >> qBlks[2]) & 1u) |
                                             ((q.nonZeroLuma >> qBlks[3]) & 1u);
                    if (qEdgeNz == 0) {
                        uint8_t b = 0;
                        const bool pAct = pEdge.refIdx[0][0] >= 0;
                        const bool qAct = q.inter.refIdx >= 0;
                        if (pAct != qAct) b = 1;
                        else if (pAct) {
                            if (pEdge.refSurface[0][0] != q.inter.refSurface ||
                                Abs(int(pEdge.mv[0][0][0]) - int(q.inter.mvx)) >= 4 ||
                                Abs(int(pEdge.mv[0][0][1]) - int(q.inter.mvy)) >= 4) b = 1;
                        }
                        bs[0] = bs[1] = bs[2] = bs[3] = b;
                        return;
                    }
                }
                for (unsigned g = 0; g < 4; ++g) {
                    const unsigned qi = qBlks[g];
                    if (((pEdge.nzEdge >> g) & 1u) || ((q.nonZeroLuma >> qi) & 1u)) {
                        bs[g] = 2;
                        continue;
                    }
                    const unsigned qp = horiz ? (g >> 1) : ((g >> 1) * 2u);
                    const PredSet a = PredFromEdge(pEdge, g);
                    const PredSet b = PredFromMb(q, qMot, qp, qi);
                    bs[g] = ComparePredSets(a, b);
                }
            };

            // Compute bS[4] for internal edge e in {1, 2, 3}.
            auto deriveInternalBs = [&](bool horiz, unsigned e, uint8_t bs[4]) {
                if (qIntra) {
                    bs[0] = bs[1] = bs[2] = bs[3] = 3;
                    return;
                }
                for (unsigned g = 0; g < 4; ++g) {
                    const unsigned qb = horiz ? (e * 4u + g) : (g * 4u + e);
                    const unsigned pb = horiz ? ((e - 1u) * 4u + g) : (g * 4u + e - 1u);
                    const unsigned qi = kRasterToBlk[qb];
                    const unsigned pi = kRasterToBlk[pb];
                    if (((q.nonZeroLuma >> pi) & 1u) || ((q.nonZeroLuma >> qi) & 1u)) {
                        bs[g] = 2;
                        continue;
                    }
                    if (qUniL0) {
                        bs[g] = 0;
                        continue;
                    }
                    const unsigned pp = (pb >> 3) * 2u + ((pb & 3u) >> 1);
                    const unsigned qp = (qb >> 3) * 2u + ((qb & 3u) >> 1);
                    const PredSet a = PredFromMb(q, qMot, pp, pi);
                    const PredSet b = PredFromMb(q, qMot, qp, qi);
                    bs[g] = ComparePredSets(a, b);
                }
            };

            const bool skipAllInternal = qUniL0 && (q.nonZeroLuma == 0);

            // dir = 0: Vertical edges (e = 0..3)
            if ((q.neighbours & kFilterLeftEdge) && mbx > 0 && leftEdge.kind != kMbConcealed) {
                uint8_t bs[4];
                deriveMbEdgeBs(leftEdge, false, bs);
                filterEdge(0, 0, bs, leftEdge.qpY, leftEdge.qpCb, leftEdge.qpCr);
            }
            if (!skipAllInternal) {
                for (unsigned e = 1; e < 4; ++e) {
                    if (qT8 && (e & 1u)) continue;
                    uint8_t bs[4];
                    deriveInternalBs(false, e, bs);
                    filterEdge(0, e, bs, q.qpY, q.qpCb, q.qpCr);
                }
            }

            // dir = 1: Horizontal edges (e = 0..3)
            if ((q.neighbours & kFilterTopEdge) && mby > 0 && m_topEdge[size_t(mbx)].kind != kMbConcealed) {
                const DeblockEdgeMeta &top = m_topEdge[size_t(mbx)];
                uint8_t bs[4];
                deriveMbEdgeBs(top, true, bs);
                filterEdge(1, 0, bs, top.qpY, top.qpCb, top.qpCr);
            }
            if (!skipAllInternal) {
                for (unsigned e = 1; e < 4; ++e) {
                    if (qT8 && (e & 1u)) continue;
                    uint8_t bs[4];
                    deriveInternalBs(true, e, bs);
                    filterEdge(1, e, bs, q.qpY, q.qpCb, q.qpCr);
                }
            }
        }

        // Always update neighbour edge state for subsequent MBs (including concealed or idc=1 MBs).
        FillEdgeMeta(leftEdge, q, qMot, false);
        FillEdgeMeta(m_topEdge[size_t(mbx)], q, qMot, true);
    }
}

} // namespace bc250::h264dec::cpu
