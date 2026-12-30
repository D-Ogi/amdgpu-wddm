/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The CABAC entropy reader of clause 9.3: the register-resident arithmetic decoding engine
// (9.3.1.2, 9.3.3.2), the binarisations (9.3.2), and the single-row context index derivations
// (9.3.3.1) for frame macroblocks of I, P, and B slices.
#pragma once
#include "bitreader.h"
#include "cabac_tables.h"
#include "entropy.h"
#include "row_syntax.h"
#include "slice_header.h"
#include <bit>
#include <stdint.h>
#include <vector>

namespace bc250::h264dec {

// Structural checks of the CABAC tables and precomputed transition tables. Returns the number of failures.
int CabacSelfTest();

// Frame macroblocks only address context indices 0..459 (Table 9-34).
constexpr unsigned kCabacContextCount = 460;

// Compile-time state transition tables indexed by (pStateIdx << 1) | valMPS.
// Matches Table 9-45 of ITU-T Rec. H.264.
namespace cabac_detail {

constexpr uint8_t kLpsState64[64] = {
    0,  0,  1,  2,  2,  4,  4,  5,  6,  7,  8,  9,  9,  11, 11, 12,
    13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22, 23, 24,
    24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33,
    33, 33, 34, 34, 35, 35, 35, 36, 36, 36, 37, 37, 37, 38, 38, 63,
};

struct NextTables {
    uint8_t mps[128];
    uint8_t lps[128];
};

constexpr NextTables MakeNextTables() {
    NextTables t{};
    for (unsigned c = 0; c < 128; ++c) {
        const unsigned state = c >> 1;
        const unsigned sym = c & 1u;
        const unsigned nextMps = state < 62 ? state + 1u : state;
        const unsigned nextLps = kLpsState64[state];
        t.mps[c] = static_cast<uint8_t>((nextMps << 1) | sym);
        t.lps[c] = static_cast<uint8_t>((nextLps << 1) | (sym ^ (state == 0 ? 1u : 0u)));
    }
    return t;
}

inline constexpr NextTables kNext = MakeNextTables();

} // namespace cabac_detail

inline constexpr const uint8_t (&kNextMps)[128] = cabac_detail::kNext.mps;
inline constexpr const uint8_t (&kNextLps)[128] = cabac_detail::kNext.lps;

// Arithmetic decoder register state.
//
// `low` keeps the 9-bit codIOffset (plus 1 carry bit for Bypass) in bits 63..54 and up to 54
// lookahead bits in bits 53..0. `bitsLeft` holds (valid lookahead bits - 7), maintained >= 0
// before every Decision/Bypass/Terminate so any 0..7 bit renormalisation shifts valid bits without
// a pre-shift check. Speculative zero bits past `end` are counted in `padBits` (<= 32); an actual
// overread is detected as `bitsLeft + 7 < padBits`.
struct CabacRegState {
    static constexpr unsigned kFraction = 54;

    uint64_t low = 0;
    uint32_t range = 0;
    int32_t bitsLeft = 0;
    const uint8_t *ptr = nullptr;
    const uint8_t *end = nullptr;
    int32_t padBits = 0;
    bool bad = false;
    bool eof = false;

    bool InitFromBitReader(BitReader &r);
    void SyncToBitReader(BitReader &r);
    bool Error() const { return bad || (bitsLeft + 7 < padBits); }

    void Refill32();
    void RefillTail();

    inline unsigned Decision(uint8_t *states, unsigned ctxIdx) {
        const uint32_t context = states[ctxIdx];
        const uint32_t lps = bc250h264::kRangeTabLps[context >> 1][(range >> 6) & 3u];
        const uint32_t mps = range - lps;
        const uint64_t split = static_cast<uint64_t>(mps) << kFraction;
        const bool rare = low >= split;
        const uint32_t nextRange = rare ? lps : mps;
        low -= rare ? split : 0;
        states[ctxIdx] = rare ? kNextLps[context] : kNextMps[context];
        const uint32_t shift = static_cast<uint32_t>(std::countl_zero(nextRange)) - 23u;
        range = nextRange << shift;
        low <<= shift;
        bitsLeft -= static_cast<int32_t>(shift);
        if (bitsLeft < 0) [[unlikely]] Refill32();
        return (context & 1u) ^ static_cast<uint32_t>(rare);
    }

    inline unsigned Bypass() {
        low <<= 1;
        --bitsLeft;
        const uint64_t split = static_cast<uint64_t>(range) << kFraction;
        const uint32_t bin = static_cast<uint32_t>(low >= split);
        low -= bin ? split : 0;
        if (bitsLeft < 0) [[unlikely]] Refill32();
        return bin;
    }

    inline unsigned Terminate() {
        range -= 2u;
        if (low >= (static_cast<uint64_t>(range) << kFraction)) return 1u;
        const uint32_t shift = static_cast<uint32_t>(std::countl_zero(range)) - 23u;
        range <<= shift;
        low <<= shift;
        bitsLeft -= static_cast<int32_t>(shift);
        if (bitsLeft < 0) [[unlikely]] Refill32();
        return 0u;
    }
};

// The arithmetic decoding engine and the 460 frame context variables.
class CabacEngine {
public:
    explicit CabacEngine(BitReader &r) : m_r(r) {}
    // Clause 9.3.1.1 for the slice, then 9.3.1.2. `initType` is 0 for I slices, 1 + cabac_init_idc otherwise.
    bool Start(int sliceQp, unsigned initType);
    // Clause 9.3.1.2 alone, after the samples of an I_PCM macroblock.
    bool Restart();
    // Single-bin compatibility methods that keep BitReader::Position() synchronised on every call.
    unsigned Decision(unsigned ctxIdx);
    unsigned Bypass();
    unsigned Terminate();
    void SyncToBitReader() { m_reg.SyncToBitReader(m_r); }
    bool Error() const { return m_r.Error() || m_reg.Error(); }
    BitReader &Reader() { return m_r; }
    CabacRegState &Reg() { return m_reg; }
    const CabacRegState &Reg() const { return m_reg; }
    uint8_t *States() { return m_state; }

private:
    BitReader &m_r;
    CabacRegState m_reg;
    uint8_t m_state[kCabacContextCount] = {}; // (pStateIdx << 1) | valMPS
};

// Per-macroblock working CABAC state on the stack (cleared lazily; untouched on P_Skip).
struct CurMbCabac {
    uint8_t cbfDc = 0;               // bits 0..2: Y, Cb, Cr DC CBF
    uint16_t cbfLuma = 0;            // 16 bits, raster y*4+x
    uint8_t cbfChroma[2] = {0, 0};   // 4 bits each, raster y*2+x
    uint8_t refGt0[2] = {0, 0};      // 4 bits each, 8x8 quad; set ONLY in RefIdx() when refIdx > 0
    uint8_t absMvd[2][16][2] = {};   // [list][raster y*4+x][comp], clamped to 127
};

class CabacReader final {
public:
    CabacReader(BitReader &r, const EdgeMbState *topRow, const EdgeMbState &left, const SliceHeader &h)
        : m_e(r), m_topRow(topRow), m_left(left), m_h(h) {}

    // cabac_alignment_one_bit, then the initialisation of clause 9.3.1.
    bool Start(int sliceQp);

    inline void BeginMb(uint32_t, unsigned mbx, uint8_t availMask) {
        m_mbx = mbx;
        m_avail = availMask;
    }

    inline void PrepareCodedMb() {
        m_cur.cbfDc = 0;
        m_cur.cbfLuma = 0;
        m_cur.cbfChroma[0] = 0;
        m_cur.cbfChroma[1] = 0;
        m_cur.refGt0[0] = 0;
        m_cur.refGt0[1] = 0;
        m_curIntra = m_h.IsI();
    }

    void ClearCurAbsMvd();

    inline bool MbSkip(bool &skipped) {
        const unsigned condA = (m_avail & 1u) && !(m_left.flags & EdgeMbState::kSkip);
        const unsigned condB = (m_avail & 2u) && !(m_topRow[m_mbx].flags & EdgeMbState::kSkip);
        const unsigned base = m_h.IsB() ? 24u : 11u;
        skipped = m_e.Reg().Decision(m_e.States(), base + condA + condB) != 0;
        return !m_e.Reg().Error();
    }

    inline bool MoreData(bool, bool &more) {
        more = m_e.Reg().Terminate() == 0;
        return !m_e.Reg().Error();
    }

    bool MbType(unsigned &mbType);
    bool PcmSamples(uint8_t samples[384]);
    bool TransformSize8x8Flag(bool &flag);
    bool IntraPredMode(bool &prevFlag, unsigned &rem);
    bool IntraChromaPredMode(unsigned &mode);
    bool SubMbType(unsigned &type);
    bool RefIdx(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, unsigned numRefActive,
                unsigned &refIdx);
    bool Mvd(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, int mvd[2]);
    // Fast 16x16 L0 MVD path (reads only edge neighbours, returns clamped abs values directly).
    bool Mvd16x16L0(int mvd[2], uint8_t absOut[2]);
    bool CodedBlockPattern(bool intraNxN, unsigned &cbp);
    bool MbQpDelta(int &delta);
    bool Residual(BlockCat cat, unsigned comp, unsigned blkIdx, unsigned startIdx, unsigned endIdx,
                  unsigned maxNumCoeff, int32_t *levels);
    // Append scaled 4x4 or 8x8 luma coefficients directly when the block survives rounding.
    bool Luma4(unsigned blk, int qp, const int32_t *scale, std::vector<int16_t> &out,
               uint32_t &coded, uint32_t &nonZero);
    bool Luma8(unsigned b8, int qp, const int32_t *scale, std::vector<int16_t> &out,
               uint32_t &coded, uint32_t &nonZero);
    bool ChromaAc(unsigned comp, unsigned blkIdx, int32_t *levels, bool &hasCoeffs);

    inline void OnSkipCommitted() { m_prevQpDeltaNonZero = false; }
    inline void OnPcmCommitted() { m_prevQpDeltaNonZero = false; }
    // Writes CABAC edge context fields into topOut (bottom row) and leftOut (right column) on MB commit.
    void CommitCoded(const MbSummary &s, bool hasAbsMvd, EdgeMbState &topOut, EdgeMbState &leftOut);
    // Fast commit for uniform L0 16x16 inter macroblocks (P_L0_16x16 / B_L0_16x16).
    void CommitUniformL0(const MbSummary &s, const uint8_t absMvdL0[2], bool refGt0L0,
                         EdgeMbState &topOut, EdgeMbState &leftOut);

private:
    CabacEngine m_e;
    const EdgeMbState *m_topRow = nullptr;
    const EdgeMbState &m_left;
    const SliceHeader &m_h;
    unsigned m_mbx = 0;
    uint8_t m_avail = 0;
    bool m_prevQpDeltaNonZero = false;
    bool m_curIntra = false;
    CurMbCabac m_cur;

    unsigned CodedBlockFlagCtx(BlockCat cat, unsigned comp, unsigned raster) const;
    bool IntraType(unsigned offset, unsigned &type);
    bool MbTypeB(unsigned &mbType);
    template<class Store>
    bool ReadBlock4x4(BlockCat cat, unsigned comp, unsigned blkIdx, unsigned startIdx, unsigned endIdx,
                      Store store, bool *codedOut = nullptr);
    template<class Store>
    bool ReadBlock8x8(unsigned b8, Store store);
};

} // namespace bc250::h264dec
