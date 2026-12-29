// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "cavlc_reader.h"
#include "cavlc.h"
#include "h264_tables.h"

namespace bc250::h264dec {
using namespace bc250h264;

void CavlcPictureState::Reset(unsigned widthMbs, unsigned heightMbs) {
    w4 = widthMbs * 4;
    w2 = widthMbs * 2;
    luma.assign(size_t(w4) * heightMbs * 4, 0);
    for (auto &c : chroma) c.assign(size_t(w2) * heightMbs * 2, 0);
    mbFlags.assign(size_t(widthMbs) * heightMbs, 0);
}

void CavlcReader::StartMb() {
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x) m_st.luma[size_t(m_pos.mby * 4 + y) * m_st.w4 + m_pos.mbx * 4 + x] = 0;
    for (auto &c : m_st.chroma)
        for (unsigned y = 0; y < 2; ++y)
            for (unsigned x = 0; x < 2; ++x) c[size_t(m_pos.mby * 2 + y) * m_st.w2 + m_pos.mbx * 2 + x] = 0;
    m_st.mbFlags[m_pos.addr] = 0;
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
        if (m_r.Error() || run > uint32_t(m_pos.widthMbs) * m_pos.heightMbs - m_pos.addr) return false;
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
// macroblock. nN is TotalCoeff of the block, 0 in a skipped macroblock, 16 in an I_PCM one.
int CavlcReader::Nc(int bx, int by, int comp) const {
    const unsigned size = comp < 0 ? 4 : 2;
    const std::vector<uint8_t> &grid = comp < 0 ? m_st.luma : m_st.chroma[comp];
    const unsigned w = comp < 0 ? m_st.w4 : m_st.w2;
    int n[2] = {0, 0};
    bool avail[2] = {false, false};
    for (unsigned k = 0; k < 2; ++k) {
        const int dx = k == 0 ? bx - 1 : bx, dy = k == 0 ? by : by - 1;
        if (dx >= 0 && dy >= 0) {
            avail[k] = true;
            n[k] = grid[size_t(m_pos.mby * size + unsigned(dy)) * w + m_pos.mbx * size + unsigned(dx)];
            continue;
        }
        const int32_t a = m_pos.Neighbour(dx < 0 ? -1 : 0, dy < 0 ? -1 : 0);
        if (a < 0) continue;
        avail[k] = true;
        const uint8_t f = m_st.mbFlags[uint32_t(a)];
        if (f & CavlcPictureState::kPcm) { n[k] = 16; continue; }
        if (f & CavlcPictureState::kSkipped) { n[k] = 0; continue; }
        const int gx = int(m_pos.mbx * size) + dx, gy = int(m_pos.mby * size) + dy;
        n[k] = grid[size_t(gy) * w + size_t(gx)];
    }
    if (avail[0] && avail[1]) return (n[0] + n[1] + 1) >> 1;
    if (avail[0]) return n[0];
    if (avail[1]) return n[1];
    return 0;
}

bool CavlcReader::Residual(BlockCat cat, unsigned comp, unsigned blkIdx, unsigned startIdx, unsigned endIdx,
                           unsigned maxNumCoeff, int32_t *levels) {
    int nC;
    unsigned bx = 0, by = 0;
    switch (cat) {
    case kCatChromaDc: nC = -1; break;
    case kCatChromaAc: bx = blkIdx & 1; by = blkIdx >> 1; nC = Nc(int(bx), int(by), int(comp)); break;
    case kCatLumaDc: nC = Nc(0, 0, -1); break;
    default: bx = kBlk4x4X[blkIdx]; by = kBlk4x4Y[blkIdx]; nC = Nc(int(bx), int(by), -1); break;
    }
    unsigned total = 0;
    if (!ReadResidualBlockCavlc(m_r, nC, startIdx, endIdx, maxNumCoeff, levels, total)) return false;
    if (cat == kCatChromaAc)
        m_st.chroma[comp][size_t(m_pos.mby * 2 + by) * m_st.w2 + m_pos.mbx * 2 + bx] = uint8_t(total);
    else if (cat == kCatLumaAc || cat == kCatLuma4x4)
        m_st.luma[size_t(m_pos.mby * 4 + by) * m_st.w4 + m_pos.mbx * 4 + bx] = uint8_t(total);
    return true;
}

void CavlcReader::EndMb(const MbSummary &s) {
    uint8_t f = 0;
    if (s.skip) f |= CavlcPictureState::kSkipped;
    if (s.pcm) f |= CavlcPictureState::kPcm;
    m_st.mbFlags[m_pos.addr] = f;
}

} // namespace bc250::h264dec
