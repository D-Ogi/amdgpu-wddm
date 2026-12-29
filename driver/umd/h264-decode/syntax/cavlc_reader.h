/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The CAVLC entropy reader: Exp-Golomb codes (clause 9.1), mb_skip_run, and residual_block_cavlc() with the
// nC derivation of clause 9.2.1.
#pragma once
#include "bitreader.h"
#include "entropy.h"
#include <vector>

namespace bc250::h264dec {

// The picture-wide state of the nC derivation: TotalCoeff( coeff_token ) of every 4x4 block, and the
// macroblocks that are skipped or I_PCM. Each slice writes only its own macroblocks.
struct CavlcPictureState {
    unsigned w4 = 0, w2 = 0;
    std::vector<uint8_t> luma;      // by 4x4 block, raster order of the picture
    std::vector<uint8_t> chroma[2]; // by chroma 4x4 block
    std::vector<uint8_t> mbFlags;   // kSkipped | kPcm, by macroblock
    enum : uint8_t { kSkipped = 1, kPcm = 2 };
    void Reset(unsigned widthMbs, unsigned heightMbs);
};

class CavlcReader final : public EntropyReader {
public:
    CavlcReader(BitReader &r, const MbPosition &pos, CavlcPictureState &st, bool iSlice)
        : m_r(r), m_pos(pos), m_st(st), m_iSlice(iSlice) {}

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
    BitReader &m_r;
    const MbPosition &m_pos;
    CavlcPictureState &m_st;
    bool m_iSlice;
    // mb_skip_run: kNone before the next run is read; a run of skipped macroblocks is followed by a coded one.
    static constexpr int32_t kNone = -1;
    int32_t m_run = kNone;
    bool m_afterRun = false;

    int Nc(int bx, int by, int comp) const; // comp -1 for luma
};

} // namespace bc250::h264dec
