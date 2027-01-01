/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The CAVLC entropy reader: Exp-Golomb codes (clause 9.1), mb_skip_run, and residual_block_cavlc() with the
// single-row nC derivation of clause 9.2.1.
#pragma once
#include "bitreader.h"
#include "entropy.h"
#include "row_syntax.h"

namespace bc250::h264dec {

class CavlcReader final {
public:
    CavlcReader(BitReader &r, uint32_t mbCount, CavlcEdge *topRow, CavlcEdge &left, bool iSlice)
        : m_r(r), m_mbCount(mbCount), m_topRow(topRow), m_left(left), m_iSlice(iSlice) {}

    void BeginMb(uint32_t addr, unsigned mbx, uint8_t availMask);
    void PrepareCodedMb();
    bool MbSkip(bool &skipped);
    bool MoreData(bool skipped, bool &more);
    bool MbType(unsigned &mbType);
    bool PcmSamples(uint8_t samples[384]);
    bool TransformSize8x8Flag(bool &flag);
    bool IntraPredMode(bool &prevFlag, unsigned &rem);
    bool IntraChromaPredMode(unsigned &mode);
    bool SubMbType(unsigned &type);
    bool RefIdx(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, unsigned numRefActive,
                unsigned &refIdx);
    bool Mvd(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, int mvd[2]);
    bool CodedBlockPattern(bool intraNxN, unsigned &cbp);
    bool MbQpDelta(int &delta);
    bool Residual(BlockCat cat, unsigned comp, unsigned blkIdx, unsigned startIdx, unsigned endIdx,
                  unsigned maxNumCoeff, int32_t *levels);
    bool ChromaAc(unsigned comp, unsigned blkIdx, int32_t *levels, bool &hasCoeffs);
    void CommitSkip();
    void CommitPcm();
    void CommitCoded();

private:
    BitReader &m_r;
    uint32_t m_mbCount = 0;
    CavlcEdge *m_topRow = nullptr;
    CavlcEdge &m_left;
    bool m_iSlice = false;
    uint32_t m_addr = 0;
    unsigned m_mbx = 0;
    uint8_t m_avail = 0;
    // mb_skip_run: kNone before the next run is read; a run of skipped macroblocks is followed by a coded one.
    static constexpr int32_t kNone = -1;
    int32_t m_run = kNone;
    bool m_afterRun = false;

    uint8_t m_curLuma[16] = {};
    uint8_t m_curChroma[2][4] = {};

    int Nc(int bx, int by, int comp) const; // comp -1 for luma
};

} // namespace bc250::h264dec
