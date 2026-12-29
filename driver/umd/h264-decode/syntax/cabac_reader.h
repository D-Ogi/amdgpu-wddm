/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The CABAC entropy reader of clause 9.3: the arithmetic decoding engine (9.3.1.2, 9.3.3.2), the
// binarisations (9.3.2) and the context index derivations (9.3.3.1) for frame macroblocks of I, P and B slices.
#pragma once
#include "bitreader.h"
#include "entropy.h"
#include "slice_header.h"
#include <vector>

namespace bc250::h264dec {

// Structural checks of the CABAC tables. Returns the number of failures.
int CabacSelfTest();

// The arithmetic decoding engine and the 1024 context variables.
class CabacEngine {
public:
    explicit CabacEngine(BitReader &r) : m_r(r) {}
    // Clause 9.3.1.1 for the slice, then 9.3.1.2. `initType` is 0 for I slices, 1 + cabac_init_idc otherwise.
    bool Start(int sliceQp, unsigned initType);
    // Clause 9.3.1.2 alone, after the samples of an I_PCM macroblock.
    bool Restart();
    unsigned Decision(unsigned ctxIdx);
    unsigned Bypass();
    unsigned Terminate();
    bool Error() const { return m_r.Error() || m_bad; }
    BitReader &Reader() { return m_r; }

private:
    BitReader &m_r;
    uint32_t m_range = 0, m_offset = 0;
    bool m_bad = false;
    uint8_t m_state[1024] = {}; // pStateIdx
    uint8_t m_mps[1024] = {};   // valMPS

    void Renorm();
};

// What a macroblock leaves for the context derivations of its neighbours. The block arrays use the raster
// index of the 4x4 block in the macroblock (y * 4 + x for luma, y * 2 + x for chroma).
struct CabacMbState {
    enum : uint8_t { kSkip = 1, kPcm = 2, kIntra = 4, kIntra16 = 8, kIntraNxN = 16, kTransform8x8 = 32, kDirect16 = 64 };
    uint8_t flags = 0;
    uint8_t cbp = 0;               // CodedBlockPatternLuma | CodedBlockPatternChroma << 4
    uint8_t chromaMode = 0;        // intra_chroma_pred_mode
    uint8_t cbfDc = 0;             // coded_block_flag of the DC blocks: bit 0 luma, bit 1 Cb, bit 2 Cr
    uint16_t cbfLuma = 0;          // coded_block_flag of the luma 4x4 blocks
    uint8_t cbfChroma[2] = {0, 0}; // coded_block_flag of the chroma AC blocks
    uint8_t refGt0[2] = {0, 0};    // ref_idx_lX > 0, one bit per 8x8 partition
    uint8_t absMvd[2][16][2] = {}; // Abs( mvd_lX ), limited to 127
};

struct CabacPictureState {
    std::vector<CabacMbState> mb;
    void Reset(unsigned mbCount) { mb.assign(mbCount, CabacMbState{}); }
};

class CabacReader final : public EntropyReader {
public:
    CabacReader(BitReader &r, const MbPosition &pos, CabacPictureState &st, const SliceHeader &h)
        : m_e(r), m_pos(pos), m_st(st), m_h(h) {}
    // cabac_alignment_one_bit, then the initialisation of clause 9.3.1.
    bool Start(int sliceQp);

    void StartMb() override;
    bool MbSkip(bool &skipped) override;
    bool MoreData(bool skipped, bool &more) override;
    bool MbType(unsigned &mbType) override;
    bool PcmSamples(uint8_t samples[384]) override;
    bool TransformSize8x8Flag(bool &flag) override;
    bool IntraPredMode(bool &prevFlag, unsigned &rem) override;
    bool IntraChromaPredMode(unsigned &mode) override;
    bool SubMbType(unsigned &type) override;
    bool RefIdx(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, unsigned numRefActive,
                unsigned &refIdx) override;
    bool Mvd(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, int mvd[2]) override;
    bool CodedBlockPattern(bool intraNxN, unsigned &cbp) override;
    bool MbQpDelta(int &delta) override;
    bool Residual(BlockCat cat, unsigned comp, unsigned blkIdx, unsigned startIdx, unsigned endIdx,
                  unsigned maxNumCoeff, int32_t *levels) override;
    void EndMb(const MbSummary &s) override;

private:
    CabacEngine m_e;
    const MbPosition &m_pos;
    CabacPictureState &m_st;
    const SliceHeader &m_h;
    bool m_prevQpDeltaNonZero = false; // for the ctxIdxInc of mb_qp_delta (clause 9.3.3.1.1.5)
    bool m_curIntra = false;           // the current macroblock is intra, from its mb_type

    CabacMbState &Cur() { return m_st.mb[m_pos.addr]; }
    // A neighbouring macroblock (clause 6.4.11.1), null when it is not available.
    const CabacMbState *Mb(int dx, int dy) const;
    // The block next to block (x, y) of the current macroblock at (x + dx, y + dy), with dx or dy equal to -1, in a
    // grid of n x n blocks per macroblock (clauses 6.4.11.4 and 6.4.11.5). Null when it is not available. `blk`
    // receives the raster index of that block in its macroblock.
    const CabacMbState *Block(unsigned n, int x, int y, int dx, int dy, unsigned &blk) const;
    // The bins of mb_type after the first bin of an intra type that is not I_NxN (Table 9-36). `offset` is 3 in
    // I slices, and 17 or 32 for the suffix in P or B slices.
    bool IntraType(unsigned offset, unsigned &type);
    bool MbTypeB(unsigned &mbType);
    bool CodedBlockFlag(BlockCat cat, unsigned comp, unsigned raster, unsigned &flag);
};

} // namespace bc250::h264dec
