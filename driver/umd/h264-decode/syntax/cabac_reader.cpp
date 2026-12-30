// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Clause 9.3 of ITU-T Rec. H.264 for frame macroblocks of I, P, and B slices.
#include "cabac_reader.h"
#include "cabac_tables.h"
#include "h264_tables.h"
#include "scaling.h"
#include <cstring>
#if defined(_MSC_VER)
#include <cstdlib>
#endif

namespace bc250::h264dec {
using namespace bc250h264;

namespace {

int Clip3(int lo, int hi, int v) { return v < lo ? lo : v > hi ? hi : v; }

inline uint32_t ByteSwap32(uint32_t v) {
    if constexpr (std::endian::native == std::endian::little) {
#if defined(_MSC_VER)
        return _byteswap_ulong(v);
#else
        return __builtin_bswap32(v);
#endif
    }
    return v;
}

#if defined(_MSC_VER)
#define H264_NOINLINE __declspec(noinline)
#define H264_FORCEINLINE __forceinline
#else
#define H264_NOINLINE __attribute__((noinline))
#define H264_FORCEINLINE inline __attribute__((always_inline))
#endif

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

// Register-resident CABAC cursor for hot inner loops.
// Keeping low, range, bitsLeft, and ptr in local non-address-taken variables guarantees SROA
// register allocation across significance map, level, and MVD loops.
template<bool kInlineFastRefill>
struct CabacLocal {
    uint64_t low;
    uint32_t range;
    int32_t bitsLeft;
    const uint8_t *ptr;
    const uint8_t *const end;
    CabacRegState &backing;

    explicit CabacLocal(CabacRegState &st)
        : low(st.low), range(st.range), bitsLeft(st.bitsLeft), ptr(st.ptr), end(st.end), backing(st) {}

    H264_FORCEINLINE void Flush() const {
        backing.low = low;
        backing.range = range;
        backing.bitsLeft = bitsLeft;
        backing.ptr = ptr;
    }

    H264_FORCEINLINE void RefillIfNeeded() {
        if (bitsLeft < 0) [[unlikely]] {
            if constexpr (kInlineFastRefill) {
                if (static_cast<size_t>(end - ptr) >= 4u) [[likely]] {
                    uint32_t v;
                    std::memcpy(&v, ptr, 4);
                    ptr += 4;
                    v = ByteSwap32(v);
                    low |= static_cast<uint64_t>(v) << (15 - bitsLeft);
                    bitsLeft += 32;
                    return;
                }
            }
            backing.low = low;
            backing.bitsLeft = bitsLeft;
            backing.ptr = ptr;
            if constexpr (kInlineFastRefill) backing.RefillTail();
            else backing.Refill32();
            low = backing.low;
            bitsLeft = backing.bitsLeft;
            ptr = backing.ptr;
        }
    }

    H264_FORCEINLINE unsigned Decision(uint8_t *__restrict states, unsigned ctxIdx) {
        const uint32_t context = states[ctxIdx];
        const uint32_t lps = kRangeTabLps[context >> 1][(range >> 6) & 3u];
        const uint32_t mps = range - lps;
        const uint64_t split = static_cast<uint64_t>(mps) << CabacRegState::kFraction;
        const bool rare = low >= split;
        const uint32_t nextRange = rare ? lps : mps;
        low -= rare ? split : 0;
        states[ctxIdx] = rare ? kNextLps[context] : kNextMps[context];
        const uint32_t shift = static_cast<uint32_t>(std::countl_zero(nextRange)) - 23u;
        range = nextRange << shift;
        low <<= shift;
        bitsLeft -= static_cast<int32_t>(shift);
        RefillIfNeeded();
        return (context & 1u) ^ static_cast<uint32_t>(rare);
    }

    H264_FORCEINLINE unsigned Bypass() {
        low <<= 1;
        --bitsLeft;
        const uint64_t split = static_cast<uint64_t>(range) << CabacRegState::kFraction;
        const uint32_t bin = static_cast<uint32_t>(low >= split);
        low -= bin ? split : 0;
        RefillIfNeeded();
        return bin;
    }

    H264_FORCEINLINE unsigned Terminate() {
        range -= 2u;
        if (low >= (static_cast<uint64_t>(range) << CabacRegState::kFraction)) return 1u;
        const uint32_t shift = static_cast<uint32_t>(std::countl_zero(range)) - 23u;
        range <<= shift;
        low <<= shift;
        bitsLeft -= static_cast<int32_t>(shift);
        RefillIfNeeded();
        return 0u;
    }

    H264_FORCEINLINE bool Error() const { return backing.bad || (bitsLeft + 7 < backing.padBits); }
};

} // namespace

int CabacSelfTest() {
    // Structural checks of the transcribed tables and precomputed 128-entry state transitions.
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
        for (unsigned m = 0; m < 2; ++m) {
            const unsigned c = (s << 1) | m;
            if (kNextMps[c] != uint8_t((kTransIdxMps[s] << 1) | m)) ++failures;
            if (kNextLps[c] != uint8_t((kTransIdxLps[s] << 1) | (m ^ (s == 0 ? 1u : 0u)))) ++failures;
        }
    }
    for (unsigned t = 0; t < 4; ++t)
        if (kCabacInitMN[276][t][0] != 0 || kCabacInitMN[276][t][1] != 0) ++failures;
    return failures;
}

// ---- The arithmetic decoding engine ----

bool CabacRegState::InitFromBitReader(BitReader &r) {
    low = 0;
    range = 510;
    bitsLeft = -7;
    ptr = r.Data();
    end = r.Data() ? r.Data() + (r.SizeBits() >> 3) : nullptr;
    padBits = 0;
    bad = false;
    eof = false;
    const unsigned offset = r.Bits(9);
    if (r.Error() || offset >= 510) {
        bad = true;
        return false;
    }
    const size_t pos = r.Position();
    const size_t byte = pos >> 3;
    const unsigned bitInByte = static_cast<unsigned>(pos & 7u);
    if (bitInByte != 0) {
        const unsigned rem = 8u - bitInByte;
        const uint8_t tail = static_cast<uint8_t>(static_cast<uint8_t>(ptr[byte] << bitInByte) >> bitInByte);
        low = (static_cast<uint64_t>(offset) << kFraction) | (static_cast<uint64_t>(tail) << (kFraction - rem));
        ptr = r.Data() + byte + 1;
        bitsLeft = static_cast<int32_t>(rem) - 7;
    } else {
        low = static_cast<uint64_t>(offset) << kFraction;
        ptr = r.Data() + byte;
        bitsLeft = -7;
    }
    if (bitsLeft < 0) Refill32();
    return true;
}

void CabacRegState::SyncToBitReader(BitReader &r) {
    if (eof || bitsLeft + 7 < padBits) {
        eof = true;
        bad = true;
        r.SyncFrom(r.SizeBits(), true);
        return;
    }
    if (bad) return;
    const size_t fetched = static_cast<size_t>(ptr - r.Data()) * 8u + static_cast<size_t>(padBits);
    const size_t valid = static_cast<size_t>(bitsLeft + 7);
    r.SyncFrom(fetched - valid, false);
}

H264_NOINLINE void CabacRegState::RefillTail() {
    if (bad || bitsLeft + 7 < padBits) {
        if (bitsLeft + 7 < padBits) eof = true;
        bad = true;
        bitsLeft = 31;
        return;
    }
    uint32_t v = 0;
    const size_t n = static_cast<size_t>(end - ptr);
    for (size_t i = 0; i < n; ++i)
        v |= static_cast<uint32_t>(ptr[i]) << (24u - 8u * static_cast<unsigned>(i));
    ptr = end;
    low |= static_cast<uint64_t>(v) << (15 - bitsLeft);
    bitsLeft += 32;
    padBits += static_cast<int32_t>(32u - n * 8u);
}

H264_NOINLINE void CabacRegState::Refill32() {
    if (static_cast<size_t>(end - ptr) >= 4u) [[likely]] {
        uint32_t v;
        std::memcpy(&v, ptr, 4);
        ptr += 4;
        v = ByteSwap32(v);
        low |= static_cast<uint64_t>(v) << (15 - bitsLeft);
        bitsLeft += 32;
        return;
    }
    RefillTail();
}

bool CabacEngine::Start(int sliceQp, unsigned initType) {
    // Clause 9.3.1.1 over the 460 frame macroblock contexts.
    const int qp = Clip3(0, 51, sliceQp);
    for (unsigned i = 0; i < kCabacContextCount; ++i) {
        const int m = kCabacInitMN[i][initType][0], n = kCabacInitMN[i][initType][1];
        const int pre = Clip3(1, 126, ((m * qp) >> 4) + n);
        m_state[i] = static_cast<uint8_t>(pre <= 63 ? 2 * (63 - pre) : 2 * (pre - 64) + 1);
    }
    return Restart();
}

bool CabacEngine::Restart() {
    // Clause 9.3.1.2.
    return m_reg.InitFromBitReader(m_r) && !Error();
}

unsigned CabacEngine::Decision(unsigned ctxIdx) {
    const unsigned b = m_reg.Decision(m_state, ctxIdx);
    m_reg.SyncToBitReader(m_r);
    return b;
}

unsigned CabacEngine::Bypass() {
    const unsigned b = m_reg.Bypass();
    m_reg.SyncToBitReader(m_r);
    return b;
}

unsigned CabacEngine::Terminate() {
    const unsigned b = m_reg.Terminate();
    m_reg.SyncToBitReader(m_r);
    return b;
}

// ---- The slice and the macroblock ----

bool CabacReader::Start(int sliceQp) {
    BitReader &r = m_e.Reader();
    while (!r.ByteAligned()) // cabac_alignment_one_bit
        if (!r.Bit()) return false;
    m_prevQpDeltaNonZero = false;
    return m_e.Start(sliceQp, m_h.IsI() ? 0u : 1u + m_h.cabacInitIdc);
}

void CabacReader::ClearCurAbsMvd() {
    std::memset(m_cur.absMvd, 0, sizeof(m_cur.absMvd));
}

bool CabacReader::IntraType(unsigned offset, unsigned &type) {
    // Table 9-36 after b0 = 1, with the ctxIdxInc of clause 9.3.3.1.2 and Table 9-39.
    CabacLocal<false> reg(m_e.Reg());
    uint8_t *states = m_e.States();
    if (reg.Terminate()) {
        type = 25;
        reg.Flush();
        return !reg.Error();
    } // I_PCM
    const bool slice = offset == kCtxMbTypeI;
    const unsigned luma = reg.Decision(states, offset + (slice ? 3u : 1u));
    unsigned chroma = 0;
    if (reg.Decision(states, offset + (slice ? 4u : 2u)))
        chroma = 1u + reg.Decision(states, offset + (slice ? 5u : 2u));
    const unsigned p1 = reg.Decision(states, offset + (slice ? 6u : 3u));
    const unsigned p0 = reg.Decision(states, offset + (slice ? 7u : 3u));
    type = 1u + (p1 * 2u + p0) + 4u * chroma + 12u * luma;
    reg.Flush();
    return !reg.Error();
}

bool CabacReader::MbType(unsigned &mbType) {
    if (m_h.IsI()) {
        // Clause 9.3.3.1.1.3: condTermFlagN is 0 when mbAddrN is not available or its mb_type is I_NxN.
        const unsigned condA = (m_avail & 1u) && !(m_left.flags & EdgeMbState::kIntraNxN);
        const unsigned condB = (m_avail & 2u) && !(m_topRow[m_mbx].flags & EdgeMbState::kIntraNxN);
        m_curIntra = true;
        if (!m_e.Reg().Decision(m_e.States(), kCtxMbTypeI + condA + condB)) {
            mbType = 0;
            return !m_e.Reg().Error();
        }
        return IntraType(kCtxMbTypeI, mbType);
    }
    if (m_h.IsB()) return MbTypeB(mbType);
    // Table 9-37 for P slices: the prefix, then the suffix of an intra type.
    CabacLocal<false> reg(m_e.Reg());
    uint8_t *states = m_e.States();
    if (reg.Decision(states, kCtxMbTypeP)) {
        m_curIntra = true;
        unsigned t = 0;
        const bool suffix = reg.Decision(states, kCtxMbTypeIInP) != 0;
        reg.Flush();
        if (suffix && !IntraType(kCtxMbTypeIInP, t)) return false;
        mbType = 5u + t;
        return !m_e.Reg().Error();
    }
    m_curIntra = false;
    if (!reg.Decision(states, kCtxMbTypeP + 1)) mbType = reg.Decision(states, kCtxMbTypeP + 2) ? 3u : 0u;
    else mbType = reg.Decision(states, kCtxMbTypeP + 3) ? 1u : 2u;
    reg.Flush();
    return !reg.Error();
}

bool CabacReader::MbTypeB(unsigned &mbType) {
    // Table 9-37 for B slices.
    const unsigned condA = (m_avail & 1u) && !(m_left.flags & (EdgeMbState::kSkip | EdgeMbState::kDirect16));
    const unsigned condB = (m_avail & 2u) && !(m_topRow[m_mbx].flags & (EdgeMbState::kSkip | EdgeMbState::kDirect16));
    CabacLocal<false> reg(m_e.Reg());
    uint8_t *states = m_e.States();
    m_curIntra = false;
    if (!reg.Decision(states, kCtxMbTypeB + condA + condB)) {
        mbType = 0;
        reg.Flush();
        return !reg.Error();
    }
    if (!reg.Decision(states, kCtxMbTypeB + 3)) {
        mbType = 1u + reg.Decision(states, kCtxMbTypeB + 5);
        reg.Flush();
        return !reg.Error();
    }
    const unsigned b2 = reg.Decision(states, kCtxMbTypeB + 4);
    const unsigned b3 = reg.Decision(states, kCtxMbTypeB + 5);
    const unsigned b4 = reg.Decision(states, kCtxMbTypeB + 5);
    const unsigned b5 = reg.Decision(states, kCtxMbTypeB + 5);
    if (!b2) {
        mbType = 3u + (b3 << 2) + (b4 << 1) + b5;
    } else if (b3 && b4) {
        mbType = b5 ? 22u : 11u;
    } else if (b3 && b5) {
        m_curIntra = true;
        unsigned t = 0;
        const bool suffix = reg.Decision(states, kCtxMbTypeIInB) != 0;
        reg.Flush();
        if (suffix && !IntraType(kCtxMbTypeIInB, t)) return false;
        mbType = 23u + t;
        return !m_e.Reg().Error();
    } else {
        const unsigned b6 = reg.Decision(states, kCtxMbTypeB + 5);
        mbType = b3 ? 20u + b6 : 12u + (b4 << 2) + (b5 << 1) + b6;
    }
    reg.Flush();
    return !reg.Error();
}

bool CabacReader::PcmSamples(uint8_t samples[384]) {
    m_e.SyncToBitReader();
    BitReader &r = m_e.Reader();
    if (r.Error()) return false;
    r.AlignToByte(); // pcm_alignment_zero_bit
    if (r.BitsLeft() < 384u * 8u) {
        r.Skip(384u * 8u);
        return false;
    }
    std::memcpy(samples, r.Data() + (r.Position() >> 3), 384);
    r.Skip(384u * 8u);
    return !r.Error() && m_e.Restart();
}

bool CabacReader::TransformSize8x8Flag(bool &flag) {
    const unsigned condA = (m_avail & 1u) && (m_left.flags & EdgeMbState::kTransform8x8);
    const unsigned condB = (m_avail & 2u) && (m_topRow[m_mbx].flags & EdgeMbState::kTransform8x8);
    flag = m_e.Reg().Decision(m_e.States(), kCtxTransform8x8 + condA + condB) != 0;
    return !m_e.Reg().Error();
}

bool CabacReader::IntraPredMode(bool &prevFlag, unsigned &rem) {
    CabacLocal<false> reg(m_e.Reg());
    uint8_t *states = m_e.States();
    prevFlag = reg.Decision(states, kCtxPrevIntraMode) != 0;
    rem = 0;
    if (!prevFlag) { // FL with cMax 7, least significant bit first
        rem = reg.Decision(states, kCtxRemIntraMode);
        rem |= reg.Decision(states, kCtxRemIntraMode) << 1;
        rem |= reg.Decision(states, kCtxRemIntraMode) << 2;
    }
    reg.Flush();
    return !reg.Error();
}

bool CabacReader::IntraChromaPredMode(unsigned &mode) {
    // Clause 9.3.3.1.1.8: condTermFlagN is 0 when mbAddrN is not available, inter, I_PCM or has mode 0.
    auto cond = [](bool avail, const EdgeMbState &m) {
        return static_cast<unsigned>(avail && (m.flags & EdgeMbState::kIntra) &&
                                     !(m.flags & EdgeMbState::kPcm) && m.chromaMode != 0);
    };
    const unsigned inc = cond((m_avail & 1u) != 0, m_left) + cond((m_avail & 2u) != 0, m_topRow[m_mbx]);
    CabacLocal<false> reg(m_e.Reg());
    uint8_t *states = m_e.States();
    mode = 0;
    if (reg.Decision(states, kCtxIntraChroma + inc)) { // TU with cMax 3
        mode = 1;
        if (reg.Decision(states, kCtxIntraChroma + 3)) mode = reg.Decision(states, kCtxIntraChroma + 3) ? 3u : 2u;
    }
    reg.Flush();
    return !reg.Error();
}

bool CabacReader::SubMbType(unsigned &type) {
    CabacLocal<false> reg(m_e.Reg());
    uint8_t *states = m_e.States();
    if (m_h.IsB()) {
        if (!reg.Decision(states, kCtxSubMbTypeB)) { type = 0; reg.Flush(); return !reg.Error(); }
        if (!reg.Decision(states, kCtxSubMbTypeB + 1)) {
            type = 1u + reg.Decision(states, kCtxSubMbTypeB + 3);
            reg.Flush();
            return !reg.Error();
        }
        if (!reg.Decision(states, kCtxSubMbTypeB + 2)) {
            const unsigned b3 = reg.Decision(states, kCtxSubMbTypeB + 3);
            type = 3u + (b3 << 1) + reg.Decision(states, kCtxSubMbTypeB + 3);
        } else if (reg.Decision(states, kCtxSubMbTypeB + 3)) {
            type = 11u + reg.Decision(states, kCtxSubMbTypeB + 3);
        } else {
            const unsigned b4 = reg.Decision(states, kCtxSubMbTypeB + 3);
            type = 7u + (b4 << 1) + reg.Decision(states, kCtxSubMbTypeB + 3);
        }
        reg.Flush();
        return !reg.Error();
    }
    if (reg.Decision(states, kCtxSubMbTypeP)) type = 0;
    else if (!reg.Decision(states, kCtxSubMbTypeP + 1)) type = 1;
    else type = reg.Decision(states, kCtxSubMbTypeP + 2) ? 2u : 3u;
    reg.Flush();
    return !reg.Error();
}

bool CabacReader::RefIdx(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, unsigned numRefActive,
                         unsigned &refIdx) {
    // Clause 9.3.3.1.1.6: condTermFlagN is 1 only when partition N explicitly coded ref_idx_lX > 0.
    unsigned condA = 0, condB = 0;
    if (x4 > 0) {
        const unsigned b8 = (y4 >> 1) * 2u + ((x4 - 1u) >> 1);
        condA = (m_cur.refGt0[list] >> b8) & 1u;
    } else if (m_avail & 1u) {
        condA = (m_left.cbfDcAndRefGt0 >> (4u + list * 2u + (y4 >> 1))) & 1u;
    }
    if (y4 > 0) {
        const unsigned b8 = ((y4 - 1u) >> 1) * 2u + (x4 >> 1);
        condB = (m_cur.refGt0[list] >> b8) & 1u;
    } else if (m_avail & 2u) {
        condB = (m_topRow[m_mbx].cbfDcAndRefGt0 >> (4u + list * 2u + (x4 >> 1))) & 1u;
    }

    CabacLocal<false> reg(m_e.Reg());
    uint8_t *states = m_e.States();
    unsigned v = 0;
    if (reg.Decision(states, kCtxRefIdx + condA + 2u * condB)) {
        v = 1;
        while (reg.Decision(states, kCtxRefIdx + (v == 1 ? 4u : 5u))) {
            if (++v >= numRefActive || reg.Error()) {
                reg.Flush();
                return false;
            }
        }
    }
    reg.Flush();
    if (reg.Error()) return false;
    refIdx = v;
    if (v > 0) {
        for (unsigned y = y4; y < y4 + h4; ++y)
            for (unsigned x = x4; x < x4 + w4; ++x)
                m_cur.refGt0[list] |= static_cast<uint8_t>(1u << ((y >> 1) * 2u + (x >> 1)));
    }
    return true;
}

bool CabacReader::Mvd(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, int mvd[2]) {
    CabacLocal<true> reg(m_e.Reg());
    uint8_t *__restrict states = m_e.States();
    const EdgeMbState &top = m_topRow[m_mbx];
    for (unsigned comp = 0; comp < 2; ++comp) {
        const unsigned valA = x4 > 0 ? m_cur.absMvd[list][y4 * 4u + (x4 - 1u)][comp]
                                     : ((m_avail & 1u) ? m_left.absMvd[list][y4][comp] : 0u);
        const unsigned valB = y4 > 0 ? m_cur.absMvd[list][(y4 - 1u) * 4u + x4][comp]
                                     : ((m_avail & 2u) ? top.absMvd[list][x4][comp] : 0u);
        const unsigned sum = valA + valB;
        const unsigned base = comp ? kCtxMvdY : kCtxMvdX;
        unsigned v = 0;
        if (reg.Decision(states, base + (sum < 3u ? 0u : sum <= 32u ? 1u : 2u))) {
            v = 1;
            while (v < 9 && reg.Decision(states, base + (v < 4 ? v + 2u : 6u))) ++v;
            if (v == 9) {
                unsigned k = 3;
                while (reg.Bypass()) {
                    v += 1u << k;
                    if (++k > 24 || reg.Error()) {
                        reg.Flush();
                        return false;
                    }
                }
                while (k--) v += reg.Bypass() << k;
            }
        }
        const int value = v && reg.Bypass() ? -static_cast<int>(v) : static_cast<int>(v);
        mvd[comp] = value;
        const uint8_t stored = static_cast<uint8_t>(v > 127u ? 127u : v);
        for (unsigned y = y4; y < y4 + h4; ++y)
            for (unsigned x = x4; x < x4 + w4; ++x)
                m_cur.absMvd[list][y * 4u + x][comp] = stored;
    }
    reg.Flush();
    return !reg.Error();
}

bool CabacReader::Mvd16x16L0(int mvd[2], uint8_t absOut[2]) {
    CabacLocal<true> reg(m_e.Reg());
    uint8_t *__restrict states = m_e.States();
    const EdgeMbState &top = m_topRow[m_mbx];
    const bool availA = (m_avail & 1u) != 0;
    const bool availB = (m_avail & 2u) != 0;
    for (unsigned comp = 0; comp < 2; ++comp) {
        const unsigned sum = (availA ? m_left.absMvd[0][0][comp] : 0u) +
                             (availB ? top.absMvd[0][0][comp] : 0u);
        const unsigned base = comp ? kCtxMvdY : kCtxMvdX;
        unsigned v = 0;
        if (reg.Decision(states, base + (sum < 3u ? 0u : sum <= 32u ? 1u : 2u))) {
            v = 1;
            while (v < 9 && reg.Decision(states, base + (v < 4 ? v + 2u : 6u))) ++v;
            if (v == 9) {
                unsigned k = 3;
                while (reg.Bypass()) {
                    v += 1u << k;
                    if (++k > 24 || reg.Error()) {
                        reg.Flush();
                        return false;
                    }
                }
                while (k--) v += reg.Bypass() << k;
            }
        }
        mvd[comp] = v && reg.Bypass() ? -static_cast<int>(v) : static_cast<int>(v);
        absOut[comp] = static_cast<uint8_t>(v > 127u ? 127u : v);
    }
    reg.Flush();
    return !reg.Error();
}

bool CabacReader::CodedBlockPattern(bool, unsigned &cbp) {
    // Clause 9.3.3.1.1.4.
    CabacLocal<false> reg(m_e.Reg());
    uint8_t *__restrict states = m_e.States();
    const EdgeMbState &top = m_topRow[m_mbx];
    const bool availA = (m_avail & 1u) != 0;
    const bool availB = (m_avail & 2u) != 0;
    auto condEdge = [](bool avail, const EdgeMbState &m, unsigned b8N) -> unsigned {
        if (!avail || (m.flags & EdgeMbState::kPcm)) return 0;
        if (!(m.flags & EdgeMbState::kSkip) && ((m.cbp >> b8N) & 1u)) return 0;
        return 1;
    };
    unsigned luma = 0;
    for (unsigned b8 = 0; b8 < 4; ++b8) {
        const unsigned condA = (b8 & 1u) ? (((luma >> (b8 - 1u)) & 1u) ? 0u : 1u)
                                         : condEdge(availA, m_left, b8 + 1u);
        const unsigned condB = (b8 & 2u) ? (((luma >> (b8 - 2u)) & 1u) ? 0u : 1u)
                                         : condEdge(availB, top, b8 + 2u);
        luma |= reg.Decision(states, kCtxCbpLuma + condA + 2u * condB) << b8;
    }
    auto condC = [](bool avail, const EdgeMbState &m, unsigned bin) -> unsigned {
        if (avail && (m.flags & EdgeMbState::kPcm)) return 1;
        if (!avail || (m.flags & EdgeMbState::kSkip)) return 0;
        const unsigned c = m.cbp >> 4;
        return bin == 0 ? static_cast<unsigned>(c != 0) : static_cast<unsigned>(c == 2);
    };
    unsigned chroma = 0;
    if (reg.Decision(states, kCtxCbpChroma + condC(availA, m_left, 0) + 2u * condC(availB, top, 0)))
        chroma = 1u + reg.Decision(states, kCtxCbpChroma + condC(availA, m_left, 1) + 2u * condC(availB, top, 1) + 4u);
    cbp = luma | (chroma << 4);
    reg.Flush();
    return !reg.Error();
}

bool CabacReader::MbQpDelta(int &delta) {
    CabacLocal<false> reg(m_e.Reg());
    uint8_t *states = m_e.States();
    unsigned k = 0;
    if (reg.Decision(states, kCtxMbQpDelta + (m_prevQpDeltaNonZero ? 1u : 0u))) {
        k = 1;
        while (reg.Decision(states, kCtxMbQpDelta + (k == 1 ? 2u : 3u))) {
            if (++k > 52 || reg.Error()) {
                reg.Flush();
                return false;
            }
        }
    }
    delta = (k & 1u) ? static_cast<int>(k + 1u) / 2 : -static_cast<int>(k / 2u);
    reg.Flush();
    return !reg.Error();
}

unsigned CabacReader::CodedBlockFlagCtx(BlockCat cat, unsigned comp, unsigned raster) const {
    const unsigned def = m_curIntra ? 1u : 0u;
    const EdgeMbState &top = m_topRow[m_mbx];
    unsigned condA, condB;
    if (cat == kCatLumaDc || cat == kCatChromaDc) {
        const unsigned bit = (cat == kCatLumaDc) ? 0u : (1u + comp);
        condA = !(m_avail & 1u) ? def
              : (m_left.flags & EdgeMbState::kPcm) ? 1u
              : ((m_left.cbfDcAndRefGt0 >> bit) & 1u);
        condB = !(m_avail & 2u) ? def
              : (top.flags & EdgeMbState::kPcm) ? 1u
              : ((top.cbfDcAndRefGt0 >> bit) & 1u);
    } else if (cat == kCatChromaAc) {
        const unsigned x = raster & 1u, y = raster >> 1;
        if (x > 0) {
            condA = (m_cur.cbfChroma[comp] >> (y * 2u)) & 1u;
        } else {
            condA = !(m_avail & 1u) ? def
                  : (m_left.flags & EdgeMbState::kPcm) ? 1u
                  : ((m_left.cbfEdge >> (4u + comp * 2u + y)) & 1u);
        }
        if (y > 0) {
            condB = (m_cur.cbfChroma[comp] >> x) & 1u;
        } else {
            condB = !(m_avail & 2u) ? def
                  : (top.flags & EdgeMbState::kPcm) ? 1u
                  : ((top.cbfEdge >> (4u + comp * 2u + x)) & 1u);
        }
    } else {
        const unsigned x = raster & 3u, y = raster >> 2;
        if (x > 0) {
            condA = (m_cur.cbfLuma >> (y * 4u + (x - 1u))) & 1u;
        } else {
            condA = !(m_avail & 1u) ? def
                  : (m_left.flags & EdgeMbState::kPcm) ? 1u
                  : ((m_left.cbfEdge >> y) & 1u);
        }
        if (y > 0) {
            condB = (m_cur.cbfLuma >> ((y - 1u) * 4u + x)) & 1u;
        } else {
            condB = !(m_avail & 2u) ? def
                  : (top.flags & EdgeMbState::kPcm) ? 1u
                  : ((top.cbfEdge >> x) & 1u);
        }
    }
    return kCtxCodedBlockFlag + kCbfCatOffset[cat] + condA + 2u * condB;
}

template<class Store>
bool CabacReader::ReadBlock4x4(BlockCat cat, unsigned comp, unsigned blkIdx, unsigned startIdx, unsigned endIdx,
                               Store store, bool *codedOut) {
    unsigned raster = 0;
    if (cat == kCatLumaAc || cat == kCatLuma4x4) raster = kBlk4x4Y[blkIdx] * 4u + kBlk4x4X[blkIdx];
    else if (cat == kCatChromaAc) raster = blkIdx;

    const unsigned cbfCtx = CodedBlockFlagCtx(cat, comp, raster);
    CabacLocal<true> reg(m_e.Reg());
    uint8_t *__restrict states = m_e.States();
    const unsigned cbf = reg.Decision(states, cbfCtx);
    switch (cat) {
    case kCatLumaDc: m_cur.cbfDc = static_cast<uint8_t>(m_cur.cbfDc | cbf); break;
    case kCatChromaDc: m_cur.cbfDc = static_cast<uint8_t>(m_cur.cbfDc | (cbf << (1u + comp))); break;
    case kCatChromaAc: m_cur.cbfChroma[comp] = static_cast<uint8_t>(m_cur.cbfChroma[comp] | (cbf << raster)); break;
    default: m_cur.cbfLuma = static_cast<uint16_t>(m_cur.cbfLuma | (cbf << raster)); break;
    }
    if (codedOut) *codedOut = cbf != 0;
    if (!cbf) {
        reg.Flush();
        return !reg.Error();
    }

    uint8_t positions[16];
    unsigned count = 0;
    unsigned last = endIdx;
    uint8_t *__restrict sigStates = states + kCtxSignificant + kSigCatOffset[cat];
    uint8_t *__restrict lastStates = states + kCtxLast + kSigCatOffset[cat];
    if (cat == kCatChromaDc) {
        for (unsigned i = startIdx; i < endIdx; ++i) {
            const unsigned inc = i > 2u ? 2u : i;
            if (!reg.Decision(sigStates, inc)) continue;
            if (reg.Decision(lastStates, inc)) {
                last = i;
                break;
            }
            positions[count++] = static_cast<uint8_t>(i);
        }
    } else {
        for (unsigned i = startIdx; i < endIdx; ++i) {
            if (!reg.Decision(sigStates, i)) continue;
            if (reg.Decision(lastStates, i)) {
                last = i;
                break;
            }
            positions[count++] = static_cast<uint8_t>(i);
        }
    }
    positions[count++] = static_cast<uint8_t>(last);

    unsigned eq1 = 0, gt1 = 0;
    uint8_t *__restrict absStates = states + kCtxAbsLevel + kAbsCatOffset[cat];
    const unsigned limit = 4u - (cat == kCatChromaDc ? 1u : 0u);
    while (count) {
        const unsigned i = positions[--count];
        unsigned v = 0;
        if (reg.Decision(absStates, gt1 ? 0u : (eq1 + 1u < 4u ? eq1 + 1u : 4u))) {
            const unsigned ctx = 5u + (gt1 < limit ? gt1 : limit);
            v = 1;
            while (v < 14 && reg.Decision(absStates, ctx)) ++v;
            if (v == 14) {
                unsigned k = 0;
                while (reg.Bypass()) {
                    v += 1u << k;
                    if (++k > 24 || reg.Error()) {
                        reg.Flush();
                        return false;
                    }
                }
                while (k--) v += reg.Bypass() << k;
            }
        }
        const int32_t level = static_cast<int32_t>(v + 1u);
        store(i, reg.Bypass() ? -level : level);
        if (v == 0) ++eq1;
        else ++gt1;
    }
    reg.Flush();
    return !reg.Error();
}

template<class Store>
bool CabacReader::ReadBlock8x8(unsigned b8, Store store) {
    // 4:2:0 has no coded_block_flag for an 8x8 block: it is 1 (clause 7.4.5.3.3).
    const unsigned r0 = (b8 >> 1) * 8u + (b8 & 1u) * 2u;
    m_cur.cbfLuma = static_cast<uint16_t>(m_cur.cbfLuma | (0x33u << r0));

    CabacLocal<true> reg(m_e.Reg());
    uint8_t *__restrict states = m_e.States();
    uint8_t *__restrict sigStates = states + kCtxSignificant8x8;
    uint8_t *__restrict lastStates = states + kCtxLast8x8;
    uint8_t positions[64];
    unsigned count = 0;
    unsigned last = 63;
    for (unsigned i = 0; i < 63; ++i) {
        if (!reg.Decision(sigStates, kSig8x8Frame[i])) continue;
        if (reg.Decision(lastStates, kLast8x8[i])) {
            last = i;
            break;
        }
        positions[count++] = static_cast<uint8_t>(i);
    }
    positions[count++] = static_cast<uint8_t>(last);

    unsigned eq1 = 0, gt1 = 0;
    uint8_t *__restrict absStates = states + kCtxAbsLevel8x8;
    while (count) {
        const unsigned i = positions[--count];
        unsigned v = 0;
        if (reg.Decision(absStates, gt1 ? 0u : (eq1 + 1u < 4u ? eq1 + 1u : 4u))) {
            const unsigned ctx = 5u + (gt1 < 4u ? gt1 : 4u);
            v = 1;
            while (v < 14 && reg.Decision(absStates, ctx)) ++v;
            if (v == 14) {
                unsigned k = 0;
                while (reg.Bypass()) {
                    v += 1u << k;
                    if (++k > 24 || reg.Error()) {
                        reg.Flush();
                        return false;
                    }
                }
                while (k--) v += reg.Bypass() << k;
            }
        }
        const int32_t level = static_cast<int32_t>(v + 1u);
        store(i, reg.Bypass() ? -level : level);
        if (v == 0) ++eq1;
        else ++gt1;
    }
    reg.Flush();
    return !reg.Error();
}

bool CabacReader::Residual(BlockCat cat, unsigned comp, unsigned blkIdx, unsigned startIdx, unsigned endIdx,
                           unsigned maxNumCoeff, int32_t *levels) {
    if (maxNumCoeff > (cat == kCatLuma8x8 ? 64u : 16u) || (cat == kCatLuma8x8 && blkIdx > 3u) ||
        endIdx >= maxNumCoeff || startIdx > endIdx) return false;
    for (unsigned i = 0; i < maxNumCoeff; ++i) levels[i] = 0;
    if (cat == kCatLuma8x8)
        return ReadBlock8x8(blkIdx, [&](unsigned i, int32_t value) { levels[i] = value; });
    return ReadBlock4x4(cat, comp, blkIdx, startIdx, endIdx,
                        [&](unsigned i, int32_t value) { levels[i] = value; });
}

bool CabacReader::Luma4(unsigned blk, int qp, const int32_t *scale, std::vector<int16_t> &out,
                        uint32_t &coded, uint32_t &nonZero) {
    const size_t base = out.size();
    const int qd = qp / 6;
    bool any = false, raw = false;
    auto store = [&](unsigned i, int32_t level) {
        raw = true;
        const unsigned pos = kZigZag4x4[i];
        const int64_t prod = static_cast<int64_t>(level) * scale[pos];
        const int64_t v = qp >= 24 ? prod * (int64_t(1) << (qd - 4))
                                   : (prod + (int64_t(1) << (3 - qd))) >> (4 - qd);
        if (!v) return;
        if (!any) out.resize(base + 16, 0);
        any = true;
        out[base + pos] = static_cast<int16_t>(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
    };
    if (!ReadBlock4x4(kCatLuma4x4, 0, blk, 0, 15, store)) return false;
    if (raw) nonZero |= 1u << blk;
    if (any) coded |= 1u << blk;
    return true;
}

bool CabacReader::Luma8(unsigned b8, int qp, const int32_t *scale, std::vector<int16_t> &out,
                        uint32_t &coded, uint32_t &nonZero) {
    const size_t base = out.size();
    const int qd = qp / 6;
    bool any = false, raw = false;
    auto store = [&](unsigned i, int32_t level) {
        raw = true;
        const unsigned pos = kZigZag8x8[i];
        const int64_t prod = static_cast<int64_t>(level) * scale[pos];
        const int64_t v = qp >= 36 ? prod * (int64_t(1) << (qd - 6))
                                   : (prod + (int64_t(1) << (5 - qd))) >> (6 - qd);
        if (!v) return;
        if (!any) out.resize(base + 64, 0);
        any = true;
        out[base + pos] = static_cast<int16_t>(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
    };
    if (!ReadBlock8x8(b8, store)) return false;
    if (raw) nonZero |= 0xFu << (b8 * 4u);
    if (any) coded |= 0xFu << (b8 * 4u);
    return true;
}

bool CabacReader::ChromaAc(unsigned comp, unsigned blkIdx, int32_t *levels, bool &hasCoeffs) {
    hasCoeffs = false;
    bool cleared = false;
    bool cbf = false;
    auto store = [&](unsigned i, int32_t value) {
        if (!cleared) {
            for (unsigned k = 0; k < 15; ++k) levels[k] = 0;
            cleared = true;
        }
        levels[i] = value;
    };
    if (!ReadBlock4x4(kCatChromaAc, comp, blkIdx, 0, 14, store, &cbf)) return false;
    hasCoeffs = cbf;
    return true;
}

void CabacReader::CommitCoded(const MbSummary &s, bool hasAbsMvd, EdgeMbState &topOut, EdgeMbState &leftOut) {
    uint8_t f = 0;
    if (s.skip) f |= EdgeMbState::kSkip;
    if (s.pcm) f |= EdgeMbState::kPcm;
    if (s.intra) f |= EdgeMbState::kIntra;
    if (s.intra && !s.pcm && !s.intraNxN) f |= EdgeMbState::kIntra16;
    if (s.intraNxN) f |= EdgeMbState::kIntraNxN;
    if (s.transform8x8) f |= EdgeMbState::kTransform8x8;
    if (s.direct16) f |= EdgeMbState::kDirect16;

    topOut.flags = leftOut.flags = f;
    topOut.cbp = leftOut.cbp = s.cbp;
    topOut.chromaMode = leftOut.chromaMode = s.chromaMode;

    // Bottom edge CBF (y=3 luma: bits 12..15; y=1 chroma: bits 2..3).
    topOut.cbfEdge = static_cast<uint8_t>(((m_cur.cbfLuma >> 12) & 0xFu) |
                                          (((m_cur.cbfChroma[0] >> 2) & 0x3u) << 4) |
                                          (((m_cur.cbfChroma[1] >> 2) & 0x3u) << 6));
    // Right edge CBF (x=3 luma: bits 3,7,11,15; x=1 chroma: bits 1,3).
    const uint16_t cl = m_cur.cbfLuma;
    const uint8_t c0 = m_cur.cbfChroma[0], c1 = m_cur.cbfChroma[1];
    leftOut.cbfEdge = static_cast<uint8_t>(((cl >> 3) & 1u) |
                                           (((cl >> 7) & 1u) << 1) |
                                           (((cl >> 11) & 1u) << 2) |
                                           (((cl >> 15) & 1u) << 3) |
                                           (((c0 >> 1) & 1u) << 4) |
                                           (((c0 >> 3) & 1u) << 5) |
                                           (((c1 >> 1) & 1u) << 6) |
                                           (((c1 >> 3) & 1u) << 7));

    // DC CBF (bits 0..2) + explicit refGt0 on edge 8x8 quadrants (bottom: b8=2,3; right: b8=1,3).
    const uint8_t dc = m_cur.cbfDc & 7u;
    const uint8_t r0 = m_cur.refGt0[0], r1 = m_cur.refGt0[1];
    topOut.cbfDcAndRefGt0 = static_cast<uint8_t>(dc |
                                                 (((r0 >> 2) & 3u) << 4) |
                                                 (((r1 >> 2) & 3u) << 6));
    leftOut.cbfDcAndRefGt0 = static_cast<uint8_t>(dc |
                                                  (((r0 >> 1) & 1u) << 4) |
                                                  (((r0 >> 3) & 1u) << 5) |
                                                  (((r1 >> 1) & 1u) << 6) |
                                                  (((r1 >> 3) & 1u) << 7));

    if (hasAbsMvd) {
        for (unsigned l = 0; l < 2; ++l) {
            for (unsigned k = 0; k < 4; ++k) {
                topOut.absMvd[l][k][0] = m_cur.absMvd[l][12 + k][0];
                topOut.absMvd[l][k][1] = m_cur.absMvd[l][12 + k][1];
                leftOut.absMvd[l][k][0] = m_cur.absMvd[l][k * 4 + 3][0];
                leftOut.absMvd[l][k][1] = m_cur.absMvd[l][k * 4 + 3][1];
            }
        }
    } else {
        std::memset(topOut.absMvd, 0, sizeof(topOut.absMvd));
        std::memset(leftOut.absMvd, 0, sizeof(leftOut.absMvd));
    }

    m_prevQpDeltaNonZero = s.qpDeltaNonZero;
}

void CabacReader::CommitUniformL0(const MbSummary &s, const uint8_t absMvdL0[2], bool refGt0L0,
                                  EdgeMbState &topOut, EdgeMbState &leftOut) {
    const uint8_t f = s.transform8x8 ? EdgeMbState::kTransform8x8 : 0u;
    topOut.flags = leftOut.flags = f;
    topOut.cbp = leftOut.cbp = s.cbp;
    topOut.chromaMode = leftOut.chromaMode = 0;

    if (s.cbp) {
        topOut.cbfEdge = static_cast<uint8_t>(((m_cur.cbfLuma >> 12) & 0xFu) |
                                              (((m_cur.cbfChroma[0] >> 2) & 0x3u) << 4) |
                                              (((m_cur.cbfChroma[1] >> 2) & 0x3u) << 6));
        const uint16_t cl = m_cur.cbfLuma;
        const uint8_t c0 = m_cur.cbfChroma[0], c1 = m_cur.cbfChroma[1];
        leftOut.cbfEdge = static_cast<uint8_t>(((cl >> 3) & 1u) |
                                               (((cl >> 7) & 1u) << 1) |
                                               (((cl >> 11) & 1u) << 2) |
                                               (((cl >> 15) & 1u) << 3) |
                                               (((c0 >> 1) & 1u) << 4) |
                                               (((c0 >> 3) & 1u) << 5) |
                                               (((c1 >> 1) & 1u) << 6) |
                                               (((c1 >> 3) & 1u) << 7));
        const uint8_t dcRef = static_cast<uint8_t>((m_cur.cbfDc & 7u) | (refGt0L0 ? 0x30u : 0u));
        topOut.cbfDcAndRefGt0 = leftOut.cbfDcAndRefGt0 = dcRef;
    } else {
        topOut.cbfEdge = leftOut.cbfEdge = 0;
        const uint8_t dcRef = refGt0L0 ? 0x30u : 0u;
        topOut.cbfDcAndRefGt0 = leftOut.cbfDcAndRefGt0 = dcRef;
    }

    for (unsigned k = 0; k < 4; ++k) {
        topOut.absMvd[0][k][0] = leftOut.absMvd[0][k][0] = absMvdL0[0];
        topOut.absMvd[0][k][1] = leftOut.absMvd[0][k][1] = absMvdL0[1];
        topOut.absMvd[1][k][0] = leftOut.absMvd[1][k][0] = 0;
        topOut.absMvd[1][k][1] = leftOut.absMvd[1][k][1] = 0;
    }

    m_prevQpDeltaNonZero = s.qpDeltaNonZero;
}

} // namespace bc250::h264dec
