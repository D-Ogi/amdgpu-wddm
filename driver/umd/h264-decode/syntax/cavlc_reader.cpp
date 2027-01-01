// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "cavlc_reader.h"
#include "cavlc.h"
#include "h264_tables.h"
#include <string.h>

namespace bc250::h264dec {
using namespace bc250h264;

void CavlcReader::BeginMb(uint32_t addr, unsigned mbx, uint8_t availMask) {
    m_addr = addr;
    m_mbx = mbx;
    m_avail = availMask;
}

void CavlcReader::PrepareCodedMb() {
    memset(m_curLuma, 0, sizeof(m_curLuma));
    memset(m_curChroma, 0, sizeof(m_curChroma));
}

bool CavlcReader::MbSkip(bool &skipped) {
    skipped = false;
    if (m_iSlice) return true;
    if (m_afterRun) { // the macroblock after a run of skipped ones is coded
        m_afterRun = false;
        m_run = kNone;
        return true;
    }
    if (m_run == kNone) {
        const uint32_t run = m_r.Ue();
        if (m_r.Error() || run > m_mbCount - m_addr) return false;
        m_run = int32_t(run);
    }
    if (m_run > 0) {
        skipped = true;
        if (--m_run == 0) m_afterRun = true;
        return true;
    }
    m_run = kNone;
    return true;
}

bool CavlcReader::MoreData(bool skipped, bool &more) {
    // Clause 7.3.4: inside a run of skipped macroblocks there is more data; after it and after a coded
    // macroblock, more_rbsp_data() decides.
    more = (skipped && m_run > 0) || m_r.MoreRbspData();
    if (!more) m_afterRun = false;
    return !m_r.Error();
}

bool CavlcReader::MbType(unsigned &mbType) {
    mbType = m_r.Ue();
    return !m_r.Error();
}

bool CavlcReader::PcmSamples(uint8_t samples[384]) {
    m_r.AlignToByte(); // pcm_alignment_zero_bit
    for (unsigned i = 0; i < 384; ++i) samples[i] = static_cast<uint8_t>(m_r.Bits(8));
    return !m_r.Error();
}

bool CavlcReader::TransformSize8x8Flag(bool &flag) {
    flag = m_r.Flag();
    return !m_r.Error();
}

bool CavlcReader::IntraPredMode(bool &prevFlag, unsigned &rem) {
    prevFlag = m_r.Flag();
    rem = prevFlag ? 0 : m_r.Bits(3);
    return !m_r.Error();
}

bool CavlcReader::IntraChromaPredMode(unsigned &mode) {
    mode = m_r.Ue();
    return !m_r.Error() && mode <= 3;
}

bool CavlcReader::SubMbType(unsigned &type) {
    type = m_r.Ue();
    return !m_r.Error();
}

bool CavlcReader::RefIdx(unsigned, unsigned, unsigned, unsigned, unsigned, unsigned numRefActive, unsigned &refIdx) {
    if (!numRefActive) return false;
    refIdx = m_r.Te(numRefActive - 1); // te(v) with the range num_ref_idx_lX_active_minus1
    return !m_r.Error() && refIdx < numRefActive;
}

bool CavlcReader::Mvd(unsigned, unsigned, unsigned, unsigned, unsigned, int mvd[2]) {
    mvd[0] = m_r.Se();
    mvd[1] = m_r.Se();
    return !m_r.Error();
}

bool CavlcReader::CodedBlockPattern(bool intraNxN, unsigned &cbp) {
    const uint32_t code = m_r.Ue();
    if (m_r.Error() || code > 47) return false;
    cbp = intraNxN ? kCbpIntraFromCodeNum[code] : kCbpInterFromCodeNum[code];
    return true;
}

bool CavlcReader::MbQpDelta(int &delta) {
    delta = m_r.Se();
    return !m_r.Error();
}

// Clause 9.2.1: nC from the blocks to the left (A) and above (B). (bx, by) is the 4x4 position inside the
// macroblock. Edge strips already hold 0 for skipped macroblocks and 16 for I_PCM macroblocks.
int CavlcReader::Nc(int bx, int by, int comp) const {
    int nA = 0, nB = 0;
    bool availA = false, availB = false;
    if (comp < 0) {
        if (bx > 0) {
            availA = true;
            nA = m_curLuma[unsigned(by) * 4u + unsigned(bx - 1)];
        } else if (m_avail & 1u) {
            availA = true;
            nA = m_left.luma[by];
        }
        if (by > 0) {
            availB = true;
            nB = m_curLuma[unsigned(by - 1) * 4u + unsigned(bx)];
        } else if (m_avail & 2u) {
            availB = true;
            nB = m_topRow[m_mbx].luma[bx];
        }
    } else {
        if (bx > 0) {
            availA = true;
            nA = m_curChroma[comp][unsigned(by) * 2u + unsigned(bx - 1)];
        } else if (m_avail & 1u) {
            availA = true;
            nA = m_left.chroma[comp][by];
        }
        if (by > 0) {
            availB = true;
            nB = m_curChroma[comp][unsigned(by - 1) * 2u + unsigned(bx)];
        } else if (m_avail & 2u) {
            availB = true;
            nB = m_topRow[m_mbx].chroma[comp][bx];
        }
    }
    if (availA && availB) return (nA + nB + 1) >> 1;
    if (availA) return nA;
    if (availB) return nB;
    return 0;
}

bool CavlcReader::Residual(BlockCat cat, unsigned comp, unsigned blkIdx, unsigned startIdx, unsigned endIdx,
                           unsigned maxNumCoeff, int32_t *levels) {
    int nC;
    unsigned bx = 0, by = 0;
    switch (cat) {
    case kCatChromaDc: nC = -1; break;
    case kCatChromaAc: bx = blkIdx & 1u; by = blkIdx >> 1; nC = Nc(int(bx), int(by), int(comp)); break;
    case kCatLumaDc: nC = Nc(0, 0, -1); break;
    default: bx = kBlk4x4X[blkIdx]; by = kBlk4x4Y[blkIdx]; nC = Nc(int(bx), int(by), -1); break;
    }
    unsigned total = 0;
    if (!ReadResidualBlockCavlc(m_r, nC, startIdx, endIdx, maxNumCoeff, levels, total)) return false;
    if (cat == kCatChromaAc)
        m_curChroma[comp][by * 2u + bx] = uint8_t(total);
    else if (cat == kCatLumaAc || cat == kCatLuma4x4)
        m_curLuma[by * 4u + bx] = uint8_t(total);
    return true;
}

bool CavlcReader::ChromaAc(unsigned comp, unsigned blkIdx, int32_t *levels, bool &hasCoeffs) {
    const unsigned bx = blkIdx & 1u, by = blkIdx >> 1;
    const int nC = Nc(int(bx), int(by), int(comp));
    unsigned total = 0;
    if (!ReadResidualBlockCavlc(m_r, nC, 0, 14, 15, levels, total)) return false;
    m_curChroma[comp][by * 2u + bx] = uint8_t(total);
    hasCoeffs = total != 0;
    return true;
}

void CavlcReader::CommitSkip() {
    memset(&m_topRow[m_mbx], 0, sizeof(CavlcEdge));
    memset(&m_left, 0, sizeof(CavlcEdge));
}

void CavlcReader::CommitPcm() {
    memset(&m_topRow[m_mbx], 16, sizeof(CavlcEdge));
    memset(&m_left, 16, sizeof(CavlcEdge));
}

void CavlcReader::CommitCoded() {
    CavlcEdge &top = m_topRow[m_mbx];
    top.luma[0] = m_curLuma[12];
    top.luma[1] = m_curLuma[13];
    top.luma[2] = m_curLuma[14];
    top.luma[3] = m_curLuma[15];
    for (unsigned c = 0; c < 2; ++c) {
        top.chroma[c][0] = m_curChroma[c][2];
        top.chroma[c][1] = m_curChroma[c][3];
    }

    m_left.luma[0] = m_curLuma[3];
    m_left.luma[1] = m_curLuma[7];
    m_left.luma[2] = m_curLuma[11];
    m_left.luma[3] = m_curLuma[15];
    for (unsigned c = 0; c < 2; ++c) {
        m_left.chroma[c][0] = m_curChroma[c][1];
        m_left.chroma[c][1] = m_curChroma[c][3];
    }
}

} // namespace bc250::h264dec
