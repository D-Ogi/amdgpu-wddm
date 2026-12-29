// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Clause 9.3 of ITU-T Rec. H.264 for frame macroblocks of I and P slices with 4x4 transforms.
#include "cabac_reader.h"
#include "cabac_tables.h"
#include "h264_tables.h"

namespace bc250::h264dec {
using namespace bc250h264;

namespace {

int Clip3(int lo, int hi, int v) { return v < lo ? lo : v > hi ? hi : v; }

// ctxIdxOffset of Table 9-34 for the syntax elements of frame macroblocks.
enum : unsigned {
    kCtxMbTypeI = 3,
    kCtxMbSkipP = 11,
    kCtxMbTypeP = 14,
    kCtxMbTypeIInP = 17,
    kCtxSubMbTypeP = 21,
    kCtxMbSkipB = 24,
    kCtxMbTypeB = 27,
    kCtxMbTypeIInB = 32,
    kCtxSubMbTypeB = 36,
    kCtxMvdX = 40,
    kCtxMvdY = 47,
    kCtxRefIdx = 54,
    kCtxMbQpDelta = 60,
    kCtxIntraChroma = 64,
    kCtxPrevIntraMode = 68,
    kCtxRemIntraMode = 69,
    kCtxCbpLuma = 73,
    kCtxCbpChroma = 77,
    kCtxCodedBlockFlag = 85,
    kCtxSignificant = 105,
    kCtxLast = 166,
    kCtxAbsLevel = 227,
    kCtxTransform8x8 = 399,
    kCtxSignificant8x8 = 402, // frame coded blocks with ctxBlockCat 5
    kCtxLast8x8 = 417,
    kCtxAbsLevel8x8 = 426,
};

// ctxBlockCatOffset of Table 9-40 for ctxBlockCat 0 to 4. ctxBlockCat 5 has its own ctxIdxOffset values above.
const uint8_t kCbfCatOffset[5] = {0, 4, 8, 12, 16};
const uint8_t kSigCatOffset[5] = {0, 15, 29, 44, 47};
const uint8_t kAbsCatOffset[5] = {0, 10, 20, 30, 39};

// Table 9-43, frame coded macroblocks: ctxIdxInc of significant_coeff_flag and of last_significant_coeff_flag by
// levelListIdx 0..62.
const uint8_t kSig8x8Frame[63] = {
    0,  1,  2,  3,  4,  5,  5,  4,  4,  3,  3,  4,  4,  4,  5,  5,  4,  4,  4,  4,  3,
    3,  6,  7,  7,  7,  8,  9,  10, 9,  8,  7,  7,  6,  11, 12, 13, 11, 6,  7,  8,  9,
    14, 10, 9,  8,  6,  11, 12, 13, 11, 6,  9,  14, 10, 9,  11, 12, 13, 11, 14, 10, 12};
const uint8_t kLast8x8[63] = {
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8};

} // namespace

int CabacSelfTest() {
    // Structural checks of the transcribed tables: the known first and last rows of Table 9-44, rows that do not
    // grow with pStateIdx, the MPS transition of Table 9-45, and the ctxIdx 276 of the terminate bin.
    int failures = 0;
    const uint8_t first[4] = {128, 176, 208, 240}, last[4] = {2, 2, 2, 2};
    for (unsigned q = 0; q < 4; ++q) {
        if (kRangeTabLps[0][q] != first[q] || kRangeTabLps[63][q] != last[q]) ++failures;
        for (unsigned s = 1; s < 64; ++s)
            if (kRangeTabLps[s][q] > kRangeTabLps[s - 1][q]) ++failures;
    }
    for (unsigned s = 0; s < 64; ++s) {
        if (kTransIdxMps[s] != (s < 62 ? s + 1 : s)) ++failures;
        if (kTransIdxLps[s] > s) ++failures;
    }
    for (unsigned t = 0; t < 4; ++t)
        if (kCabacInitMN[276][t][0] != 0 || kCabacInitMN[276][t][1] != 0) ++failures;
    return failures;
}

// ---- The arithmetic decoding engine ----

bool CabacEngine::Start(int sliceQp, unsigned initType) {
    // Clause 9.3.1.1.
    const int qp = Clip3(0, 51, sliceQp);
    for (unsigned i = 0; i < 1024; ++i) {
        const int m = kCabacInitMN[i][initType][0], n = kCabacInitMN[i][initType][1];
        const int pre = Clip3(1, 126, ((m * qp) >> 4) + n);
        if (pre <= 63) { m_state[i] = uint8_t(63 - pre); m_mps[i] = 0; }
        else { m_state[i] = uint8_t(pre - 64); m_mps[i] = 1; }
    }
    return Restart();
}

bool CabacEngine::Restart() {
    // Clause 9.3.1.2.
    m_range = 510;
    m_offset = m_r.Bits(9);
    if (m_offset >= 510) m_bad = true;
    return !Error();
}

void CabacEngine::Renorm() {
    // Clause 9.3.3.2.2.
    while (m_range < 256) {
        m_range <<= 1;
        m_offset = (m_offset << 1) | m_r.Bit();
    }
}

unsigned CabacEngine::Decision(unsigned ctxIdx) {
    // Clause 9.3.3.2.1.
    const unsigned s = m_state[ctxIdx];
    const uint32_t lps = kRangeTabLps[s][(m_range >> 6) & 3];
    m_range -= lps;
    unsigned bin;
    if (m_offset >= m_range) {
        bin = 1u - m_mps[ctxIdx];
        m_offset -= m_range;
        m_range = lps;
        if (s == 0) m_mps[ctxIdx] = uint8_t(1u - m_mps[ctxIdx]);
        m_state[ctxIdx] = kTransIdxLps[s];
    } else {
        bin = m_mps[ctxIdx];
        m_state[ctxIdx] = kTransIdxMps[s];
    }
    Renorm();
    return bin;
}

unsigned CabacEngine::Bypass() {
    // Clause 9.3.3.2.3.
    m_offset = (m_offset << 1) | m_r.Bit();
    if (m_offset >= m_range) { m_offset -= m_range; return 1; }
    return 0;
}

unsigned CabacEngine::Terminate() {
    // Clause 9.3.3.2.4. On 1 there is no renormalisation: the last bit read is the rbsp_stop_one_bit or the bit
    // before the pcm_alignment_zero_bit.
    m_range -= 2;
    if (m_offset >= m_range) return 1;
    Renorm();
    return 0;
}

// ---- Neighbours ----

const CabacMbState *CabacReader::Mb(int dx, int dy) const {
    const int32_t a = m_pos.Neighbour(dx, dy);
    return a < 0 ? nullptr : &m_st.mb[uint32_t(a)];
}

const CabacMbState *CabacReader::Block(unsigned n, int x, int y, int dx, int dy, unsigned &blk) const {
    const int nx = x + dx, ny = y + dy;
    if (nx >= 0 && ny >= 0) {
        blk = unsigned(ny) * n + unsigned(nx);
        return &m_st.mb[m_pos.addr];
    }
    blk = unsigned((ny + int(n)) % int(n)) * n + unsigned((nx + int(n)) % int(n));
    return Mb(nx < 0 ? -1 : 0, ny < 0 ? -1 : 0);
}

// ---- The slice and the macroblock ----

bool CabacReader::Start(int sliceQp) {
    BitReader &r = m_e.Reader();
    while (!r.ByteAligned()) // cabac_alignment_one_bit
        if (!r.Bit()) return false;
    m_prevQpDeltaNonZero = false;
    return m_e.Start(sliceQp, m_h.IsI() ? 0u : 1u + m_h.cabacInitIdc);
}

void CabacReader::StartMb() {
    Cur() = CabacMbState{};
    m_curIntra = m_h.IsI();
}

bool CabacReader::MbSkip(bool &skipped) {
    // Clause 9.3.3.1.1.1: condTermFlagN is 0 when mbAddrN is not available or mb_skip_flag of it is 1.
    const CabacMbState *a = Mb(-1, 0), *b = Mb(0, -1);
    const unsigned inc = unsigned(a && !(a->flags & CabacMbState::kSkip)) + unsigned(b && !(b->flags & CabacMbState::kSkip));
    skipped = m_e.Decision((m_h.IsB() ? kCtxMbSkipB : kCtxMbSkipP) + inc) != 0;
    return !m_e.Error();
}

bool CabacReader::MoreData(bool, bool &more) {
    more = m_e.Terminate() == 0; // end_of_slice_flag
    return !m_e.Error();
}

bool CabacReader::IntraType(unsigned offset, unsigned &type) {
    // Table 9-36 after b0 = 1, with the ctxIdxInc of clause 9.3.3.1.2 and Table 9-39.
    if (m_e.Terminate()) { type = 25; return !m_e.Error(); } // I_PCM
    const bool slice = offset == kCtxMbTypeI;
    const unsigned luma = m_e.Decision(offset + (slice ? 3 : 1));
    unsigned chroma = 0;
    if (m_e.Decision(offset + (slice ? 4 : 2))) chroma = 1 + m_e.Decision(offset + (slice ? 5 : 2));
    const unsigned p1 = m_e.Decision(offset + (slice ? 6 : 3));
    const unsigned p0 = m_e.Decision(offset + (slice ? 7 : 3));
    type = 1 + (p1 * 2 + p0) + 4 * chroma + 12 * luma;
    return !m_e.Error();
}

bool CabacReader::MbType(unsigned &mbType) {
    if (m_h.IsI()) {
        // Clause 9.3.3.1.1.3: condTermFlagN is 0 when mbAddrN is not available or its mb_type is I_NxN.
        const CabacMbState *a = Mb(-1, 0), *b = Mb(0, -1);
        const unsigned inc = unsigned(a && !(a->flags & CabacMbState::kIntraNxN)) +
                             unsigned(b && !(b->flags & CabacMbState::kIntraNxN));
        m_curIntra = true;
        if (!m_e.Decision(kCtxMbTypeI + inc)) { mbType = 0; return !m_e.Error(); }
        return IntraType(kCtxMbTypeI, mbType);
    }
    if (m_h.IsB()) return MbTypeB(mbType);
    // Table 9-37 for P slices: the prefix, then the suffix of an intra type.
    if (m_e.Decision(kCtxMbTypeP)) {
        m_curIntra = true;
        unsigned t = 0;
        if (m_e.Decision(kCtxMbTypeIInP) && !IntraType(kCtxMbTypeIInP, t)) return false;
        mbType = 5 + t;
        return !m_e.Error();
    }
    m_curIntra = false;
    if (!m_e.Decision(kCtxMbTypeP + 1)) mbType = m_e.Decision(kCtxMbTypeP + 2) ? 3 : 0; // P_8x8 : P_L0_16x16
    else mbType = m_e.Decision(kCtxMbTypeP + 3) ? 1 : 2;                                // P_L0_L0_16x8 : 8x16
    return !m_e.Error();
}

bool CabacReader::MbTypeB(unsigned &mbType) {
    // Table 9-37 for B slices. Bin 0: clause 9.3.3.1.1.3, condTermFlagN is 0 when mbAddrN is not available or is
    // B_Skip or B_Direct_16x16. Bin 1 has ctxIdxInc 3, bin 2 is 4 or 5 by b1 (Table 9-41), later bins 5.
    const CabacMbState *a = Mb(-1, 0), *b = Mb(0, -1);
    auto cond = [](const CabacMbState *m) { return unsigned(m && !(m->flags & (CabacMbState::kSkip | CabacMbState::kDirect16))); };
    m_curIntra = false;
    if (!m_e.Decision(kCtxMbTypeB + cond(a) + cond(b))) { mbType = 0; return !m_e.Error(); } // B_Direct_16x16
    if (!m_e.Decision(kCtxMbTypeB + 3)) { mbType = 1 + m_e.Decision(kCtxMbTypeB + 5); return !m_e.Error(); }
    const unsigned b2 = m_e.Decision(kCtxMbTypeB + 4);
    const unsigned b3 = m_e.Decision(kCtxMbTypeB + 5);
    const unsigned b4 = m_e.Decision(kCtxMbTypeB + 5);
    const unsigned b5 = m_e.Decision(kCtxMbTypeB + 5);
    if (!b2) {
        mbType = 3 + (b3 << 2) + (b4 << 1) + b5;
    } else if (b3 && b4) {
        mbType = b5 ? 22 : 11; // B_8x8, B_L1_L0_8x16
    } else if (b3 && b5) {
        // The prefix of an intra type: the suffix of Table 9-36 with ctxIdxOffset 32.
        m_curIntra = true;
        unsigned t = 0;
        if (m_e.Decision(kCtxMbTypeIInB) && !IntraType(kCtxMbTypeIInB, t)) return false;
        mbType = 23 + t;
    } else {
        const unsigned b6 = m_e.Decision(kCtxMbTypeB + 5);
        mbType = b3 ? 20 + b6 : 12 + (b4 << 2) + (b5 << 1) + b6;
    }
    return !m_e.Error();
}

bool CabacReader::PcmSamples(uint8_t samples[384]) {
    BitReader &r = m_e.Reader();
    r.AlignToByte(); // pcm_alignment_zero_bit
    for (unsigned i = 0; i < 384; ++i) samples[i] = static_cast<uint8_t>(r.Bits(8));
    return !r.Error() && m_e.Restart();
}

bool CabacReader::TransformSize8x8Flag(bool &flag) {
    const CabacMbState *a = Mb(-1, 0), *b = Mb(0, -1);
    const unsigned inc = unsigned(a && (a->flags & CabacMbState::kTransform8x8)) +
                         unsigned(b && (b->flags & CabacMbState::kTransform8x8));
    flag = m_e.Decision(kCtxTransform8x8 + inc) != 0;
    return !m_e.Error();
}

bool CabacReader::IntraPredMode(bool &prevFlag, unsigned &rem) {
    prevFlag = m_e.Decision(kCtxPrevIntraMode) != 0;
    rem = 0;
    if (!prevFlag) { // FL with cMax 7, the least significant bit first
        rem = m_e.Decision(kCtxRemIntraMode);
        rem |= m_e.Decision(kCtxRemIntraMode) << 1;
        rem |= m_e.Decision(kCtxRemIntraMode) << 2;
    }
    return !m_e.Error();
}

bool CabacReader::IntraChromaPredMode(unsigned &mode) {
    // Clause 9.3.3.1.1.8: condTermFlagN is 0 when mbAddrN is not available, inter, I_PCM or has mode 0.
    auto cond = [](const CabacMbState *m) {
        return unsigned(m && (m->flags & CabacMbState::kIntra) && !(m->flags & CabacMbState::kPcm) && m->chromaMode != 0);
    };
    mode = 0;
    if (m_e.Decision(kCtxIntraChroma + cond(Mb(-1, 0)) + cond(Mb(0, -1)))) { // TU with cMax 3
        mode = 1;
        if (m_e.Decision(kCtxIntraChroma + 3)) mode = m_e.Decision(kCtxIntraChroma + 3) ? 3 : 2;
    }
    return !m_e.Error();
}

bool CabacReader::SubMbType(unsigned &type) {
    if (m_h.IsB()) {
        // Table 9-38 for B slices, ctxIdxInc of Tables 9-39 and 9-41.
        if (!m_e.Decision(kCtxSubMbTypeB)) { type = 0; return !m_e.Error(); } // B_Direct_8x8
        if (!m_e.Decision(kCtxSubMbTypeB + 1)) { type = 1 + m_e.Decision(kCtxSubMbTypeB + 3); return !m_e.Error(); }
        if (!m_e.Decision(kCtxSubMbTypeB + 2)) {
            const unsigned b3 = m_e.Decision(kCtxSubMbTypeB + 3);
            type = 3 + (b3 << 1) + m_e.Decision(kCtxSubMbTypeB + 3);
        } else if (m_e.Decision(kCtxSubMbTypeB + 3)) {
            type = 11 + m_e.Decision(kCtxSubMbTypeB + 3);
        } else {
            const unsigned b4 = m_e.Decision(kCtxSubMbTypeB + 3);
            type = 7 + (b4 << 1) + m_e.Decision(kCtxSubMbTypeB + 3);
        }
        return !m_e.Error();
    }
    // Table 9-38 for P slices.
    if (m_e.Decision(kCtxSubMbTypeP)) type = 0;                                   // P_L0_8x8
    else if (!m_e.Decision(kCtxSubMbTypeP + 1)) type = 1;                         // P_L0_8x4
    else type = m_e.Decision(kCtxSubMbTypeP + 2) ? 2 : 3;                         // P_L0_4x8 : P_L0_4x4
    return !m_e.Error();
}

bool CabacReader::RefIdx(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, unsigned numRefActive,
                         unsigned &refIdx) {
    // Clause 9.3.3.1.1.6: condTermFlagN is 1 when the partition N uses list X with ref_idx_lX above 0. Skipped
    // and intra macroblocks keep refGt0 at 0.
    auto cond = [&](int dx, int dy) {
        unsigned blk = 0;
        const CabacMbState *m = Block(4, int(x4), int(y4), dx, dy, blk);
        const unsigned b8 = (blk >> 3) * 2 + ((blk & 3) >> 1);
        return m ? unsigned((m->refGt0[list] >> b8) & 1) : 0u;
    };
    const unsigned inc = cond(-1, 0) + 2 * cond(0, -1);
    unsigned v = 0;
    if (m_e.Decision(kCtxRefIdx + inc)) { // U binarisation
        v = 1;
        while (m_e.Decision(kCtxRefIdx + (v == 1 ? 4 : 5))) {
            if (++v >= numRefActive || m_e.Error()) return false;
        }
    }
    refIdx = v;
    if (v > 0)
        for (unsigned y = y4; y < y4 + h4; ++y)
            for (unsigned x = x4; x < x4 + w4; ++x) Cur().refGt0[list] |= uint8_t(1u << ((y >> 1) * 2 + (x >> 1)));
    return !m_e.Error();
}

bool CabacReader::Mvd(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, int mvd[2]) {
    for (unsigned comp = 0; comp < 2; ++comp) {
        // Clause 9.3.3.1.1.7: the sum of Abs( mvd ) of the partitions A and B.
        unsigned blkA = 0, blkB = 0;
        const CabacMbState *a = Block(4, int(x4), int(y4), -1, 0, blkA);
        const CabacMbState *b = Block(4, int(x4), int(y4), 0, -1, blkB);
        const unsigned sum = (a ? a->absMvd[list][blkA][comp] : 0u) + (b ? b->absMvd[list][blkB][comp] : 0u);
        const unsigned base = comp ? kCtxMvdY : kCtxMvdX;
        // UEG3 with signedValFlag 1 and uCoff 9 (clause 9.3.2.3). Prefix bins 1, 2, 3 and 4+ use ctxIdxInc 3 to 6.
        unsigned v = 0;
        if (m_e.Decision(base + (sum < 3 ? 0 : sum <= 32 ? 1 : 2))) {
            v = 1;
            while (v < 9 && m_e.Decision(base + (v < 4 ? v + 2 : 6))) ++v;
            if (v == 9) {
                unsigned k = 3;
                while (m_e.Bypass()) {
                    v += 1u << k;
                    if (++k > 24 || m_e.Error()) return false;
                }
                while (k--) v += m_e.Bypass() << k;
            }
        }
        const int value = v && m_e.Bypass() ? -int(v) : int(v);
        mvd[comp] = value;
        const uint8_t stored = static_cast<uint8_t>(v > 127 ? 127 : v);
        for (unsigned y = y4; y < y4 + h4; ++y)
            for (unsigned x = x4; x < x4 + w4; ++x) Cur().absMvd[list][y * 4 + x][comp] = stored;
    }
    return !m_e.Error();
}

bool CabacReader::CodedBlockPattern(bool, unsigned &cbp) {
    // Clause 9.3.3.1.1.4. The prefix: one bin per 8x8 luma block, luma8x8BlkIdx = binIdx.
    unsigned luma = 0;
    for (unsigned b8 = 0; b8 < 4; ++b8) {
        auto cond = [&](bool inside, unsigned b8N, int dx, int dy) -> unsigned {
            if (inside) return ((luma >> b8N) & 1) ? 0u : 1u;
            const CabacMbState *m = Mb(dx, dy);
            if (!m || (m->flags & CabacMbState::kPcm)) return 0;
            if (!(m->flags & CabacMbState::kSkip) && ((m->cbp >> b8N) & 1)) return 0;
            return 1;
        };
        const unsigned condA = (b8 & 1) ? cond(true, b8 - 1, 0, 0) : cond(false, b8 + 1, -1, 0);
        const unsigned condB = (b8 & 2) ? cond(true, b8 - 2, 0, 0) : cond(false, b8 + 2, 0, -1);
        luma |= m_e.Decision(kCtxCbpLuma + condA + 2 * condB) << b8;
    }
    // The suffix: TU with cMax 2.
    auto condC = [&](const CabacMbState *m, unsigned bin) -> unsigned {
        if (m && (m->flags & CabacMbState::kPcm)) return 1;
        if (!m || (m->flags & CabacMbState::kSkip)) return 0;
        const unsigned c = m->cbp >> 4;
        return bin == 0 ? unsigned(c != 0) : unsigned(c == 2);
    };
    const CabacMbState *a = Mb(-1, 0), *b = Mb(0, -1);
    unsigned chroma = 0;
    if (m_e.Decision(kCtxCbpChroma + condC(a, 0) + 2 * condC(b, 0)))
        chroma = 1 + m_e.Decision(kCtxCbpChroma + condC(a, 1) + 2 * condC(b, 1) + 4);
    cbp = luma | chroma << 4;
    return !m_e.Error();
}

bool CabacReader::MbQpDelta(int &delta) {
    // Clause 9.3.3.1.1.5 for bin 0; bin 1 has ctxIdxInc 2 and the later bins 3. The value k maps to
    // (-1)^(k+1) * Ceil( k / 2 ) (Table 9-3).
    unsigned k = 0;
    if (m_e.Decision(kCtxMbQpDelta + (m_prevQpDeltaNonZero ? 1 : 0))) {
        k = 1;
        while (m_e.Decision(kCtxMbQpDelta + (k == 1 ? 2 : 3))) {
            if (++k > 52 || m_e.Error()) return false;
        }
    }
    delta = (k & 1) ? int(k + 1) / 2 : -int(k / 2);
    return !m_e.Error();
}

bool CabacReader::CodedBlockFlag(BlockCat cat, unsigned comp, unsigned raster, unsigned &flag) {
    // Clause 9.3.3.1.1.9. A block that was not coded has coded_block_flag 0 in the state, so "transBlockN not
    // available" and "coded_block_flag of transBlockN" read the same bit. Slice data partitioning does not use
    // CABAC, so its condition does not apply.
    auto cond = [&](const CabacMbState *m, unsigned blk, bool current) -> unsigned {
        if (!m) return m_curIntra ? 1u : 0u;
        if (!current && (m->flags & CabacMbState::kPcm)) return 1;
        switch (cat) {
        case kCatLumaDc: return m->cbfDc & 1u;
        case kCatLumaAc:
        case kCatLuma4x4: return (m->cbfLuma >> blk) & 1u;
        case kCatChromaDc: return (m->cbfDc >> (1 + comp)) & 1u;
        default: return (m->cbfChroma[comp] >> blk) & 1u;
        }
    };
    const CabacMbState *cur = &m_st.mb[m_pos.addr];
    unsigned condA, condB;
    if (cat == kCatLumaDc || cat == kCatChromaDc) {
        condA = cond(Mb(-1, 0), 0, false);
        condB = cond(Mb(0, -1), 0, false);
    } else {
        const unsigned n = cat == kCatChromaAc ? 2 : 4;
        const int x = int(raster % n), y = int(raster / n);
        unsigned blkA = 0, blkB = 0;
        const CabacMbState *a = Block(n, x, y, -1, 0, blkA), *b = Block(n, x, y, 0, -1, blkB);
        condA = cond(a, blkA, a == cur);
        condB = cond(b, blkB, b == cur);
    }
    flag = m_e.Decision(kCtxCodedBlockFlag + kCbfCatOffset[cat] + condA + 2 * condB);
    return !m_e.Error();
}

bool CabacReader::Residual(BlockCat cat, unsigned comp, unsigned blkIdx, unsigned startIdx, unsigned endIdx,
                           unsigned maxNumCoeff, int32_t *levels) {
    const bool b8 = cat == kCatLuma8x8;
    if (maxNumCoeff > (b8 ? 64u : 16u) || (b8 && blkIdx > 3) || endIdx >= maxNumCoeff || startIdx > endIdx) return false;
    for (unsigned i = 0; i < maxNumCoeff; ++i) levels[i] = 0;
    unsigned raster = 0;
    if (cat == kCatLumaAc || cat == kCatLuma4x4) raster = kBlk4x4Y[blkIdx] * 4u + kBlk4x4X[blkIdx];
    else if (cat == kCatChromaAc) raster = blkIdx;
    CabacMbState &st = Cur();
    unsigned cbf = 1;
    if (b8) {
        // 4:2:0 has no coded_block_flag for an 8x8 block: it is 1 (clause 7.4.5.3.3). The 4x4 blocks of the 8x8 block
        // carry it for the neighbours of later macroblocks (clause 9.3.3.1.1.9).
        const unsigned r0 = (blkIdx >> 1) * 8u + (blkIdx & 1) * 2u;
        st.cbfLuma = uint16_t(st.cbfLuma | (0x33u << r0));
    } else {
        if (!CodedBlockFlag(cat, comp, raster, cbf)) return false;
        switch (cat) {
        case kCatLumaDc: st.cbfDc = uint8_t(st.cbfDc | cbf); break;
        case kCatChromaDc: st.cbfDc = uint8_t(st.cbfDc | (cbf << (1 + comp))); break;
        case kCatChromaAc: st.cbfChroma[comp] = uint8_t(st.cbfChroma[comp] | (cbf << raster)); break;
        default: st.cbfLuma = uint16_t(st.cbfLuma | (cbf << raster)); break;
        }
        if (!cbf) return true;
    }

    // The significance map (clause 7.3.5.3.3), ctxIdxInc of clause 9.3.3.1.3: levelListIdx, Min( i, 2 ) for
    // chroma DC in 4:2:0, or Table 9-43 for 8x8 blocks.
    uint8_t sig[64] = {};
    unsigned numCoeff = endIdx + 1;
    for (unsigned i = startIdx; i + 1 < numCoeff; ++i) {
        if (b8) {
            sig[i] = uint8_t(m_e.Decision(kCtxSignificant8x8 + kSig8x8Frame[i]));
            if (sig[i] && m_e.Decision(kCtxLast8x8 + kLast8x8[i])) {
                numCoeff = i + 1;
                break;
            }
            continue;
        }
        const unsigned inc = cat == kCatChromaDc ? (i < 2 ? i : 2) : i;
        sig[i] = uint8_t(m_e.Decision(kCtxSignificant + kSigCatOffset[cat] + inc));
        if (sig[i] && m_e.Decision(kCtxLast + kSigCatOffset[cat] + inc)) {
            numCoeff = i + 1;
            break;
        }
    }
    sig[numCoeff - 1] = 1;

    // The levels in reverse scan order: coeff_abs_level_minus1 as UEG0 with uCoff 14 (clause 9.3.2.3) and the
    // ctxIdxInc of clause 9.3.3.1.3, then coeff_sign_flag in bypass.
    unsigned eq1 = 0, gt1 = 0;
    const unsigned absBase = b8 ? unsigned(kCtxAbsLevel8x8) : kCtxAbsLevel + kAbsCatOffset[cat];
    for (unsigned i = numCoeff; i-- > startIdx;) {
        if (!sig[i]) continue;
        unsigned v = 0;
        if (m_e.Decision(absBase + (gt1 ? 0 : (eq1 + 1 < 4 ? eq1 + 1 : 4)))) {
            const unsigned limit = 4 - (cat == kCatChromaDc ? 1u : 0u);
            const unsigned ctx = absBase + 5 + (gt1 < limit ? gt1 : limit);
            v = 1;
            while (v < 14 && m_e.Decision(ctx)) ++v;
            if (v == 14) {
                unsigned k = 0;
                while (m_e.Bypass()) {
                    v += 1u << k;
                    if (++k > 24 || m_e.Error()) return false;
                }
                while (k--) v += m_e.Bypass() << k;
            }
        }
        const int32_t level = int32_t(v + 1);
        levels[i] = m_e.Bypass() ? -level : level;
        if (v == 0) ++eq1;
        else ++gt1;
        if (m_e.Error()) return false;
    }
    return !m_e.Error();
}

void CabacReader::EndMb(const MbSummary &s) {
    CabacMbState &st = Cur();
    uint8_t f = 0;
    if (s.skip) f |= CabacMbState::kSkip;
    if (s.pcm) f |= CabacMbState::kPcm;
    if (s.intra) f |= CabacMbState::kIntra;
    if (s.intra && !s.pcm && !s.intraNxN) f |= CabacMbState::kIntra16;
    if (s.intraNxN) f |= CabacMbState::kIntraNxN;
    if (s.transform8x8) f |= CabacMbState::kTransform8x8;
    if (s.direct16) f |= CabacMbState::kDirect16;
    st.flags = f;
    st.cbp = s.cbp;
    st.chromaMode = s.chromaMode;
    m_prevQpDeltaNonZero = s.qpDeltaNonZero;
}

} // namespace bc250::h264dec
