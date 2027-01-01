/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The entropy decoding of the macroblock layer, behind one interface: CAVLC (clause 9.2) and CABAC (clause 9.3).
// The slice decoder calls it in the order of the syntax of clauses 7.3.4 and 7.3.5, and keeps every derivation
// that does not depend on the entropy coding mode. A reader keeps the state its own context derivations need.
#pragma once
#include <stdint.h>

namespace bc250::h264dec {

// The macroblock that the slice decoder works on, and the slice it belongs to (clauses 6.4.8 and 6.4.9).
struct MbPosition {
    uint16_t widthMbs = 0, heightMbs = 0;
    uint32_t firstMb = 0; // first macroblock of the slice
    uint32_t addr = 0;    // CurrMbAddr
    unsigned mbx = 0, mby = 0;

    void Set(uint32_t a) { addr = a; mbx = a % widthMbs; mby = a / widthMbs; }
    // A macroblock is available when it is inside the picture, in this slice and decoded before CurrMbAddr.
    bool Available(int x, int y) const {
        if (x < 0 || y < 0 || x >= int(widthMbs) || y >= int(heightMbs)) return false;
        const uint32_t a = uint32_t(y) * widthMbs + uint32_t(x);
        return a >= firstMb && a < addr;
    }
    // The address of the macroblock at (mbx + dx, mby + dy), or -1 when it is not available.
    int32_t Neighbour(int dx, int dy) const {
        const int x = int(mbx) + dx, y = int(mby) + dy;
        return Available(x, y) ? int32_t(uint32_t(y) * widthMbs + uint32_t(x)) : -1;
    }
};

// ctxBlockCat of Table 9-42. CAVLC uses the same names for its blocks.
enum BlockCat : uint8_t {
    kCatLumaDc = 0,   // Intra16x16DCLevel
    kCatLumaAc = 1,   // Intra16x16ACLevel
    kCatLuma4x4 = 2,  // LumaLevel4x4
    kCatChromaDc = 3, // ChromaDCLevel
    kCatChromaAc = 4, // ChromaACLevel
    kCatLuma8x8 = 5,  // LumaLevel8x8
};

// What the slice decoder knows about a macroblock at its end, for the context derivations of later ones.
struct MbSummary {
    bool skip = false;
    bool intra = false;
    bool pcm = false;
    bool intraNxN = false;     // I_NxN
    bool direct16 = false;     // B_Skip or B_Direct_16x16
    bool transform8x8 = false;
    uint8_t cbp = 0;
    uint8_t chromaMode = 0;
    bool qpDeltaNonZero = false;
};

class EntropyReader {
public:
    virtual ~EntropyReader() = default;

    // Before the syntax of the macroblock at `pos.addr`.
    virtual void StartMb() = 0;
    // mb_skip_run or mb_skip_flag of the current macroblock. Not called in I slices.
    virtual bool MbSkip(bool &skipped) = 0;
    // After a macroblock: more_rbsp_data() or the inverse of end_of_slice_flag.
    virtual bool MoreData(bool skipped, bool &more) = 0;
    // mb_type, in the numbering of the slice type (Tables 7-11, 7-13 and 7-14).
    virtual bool MbType(unsigned &mbType) = 0;
    // pcm_alignment_zero_bit, the 384 samples of an I_PCM macroblock, and the engine restart of CABAC.
    virtual bool PcmSamples(uint8_t samples[384]) = 0;
    virtual bool TransformSize8x8Flag(bool &flag) = 0;
    // prev_intra4x4_pred_mode_flag and rem_intra4x4_pred_mode (also the 8x8 forms).
    virtual bool IntraPredMode(bool &prevFlag, unsigned &rem) = 0;
    virtual bool IntraChromaPredMode(unsigned &mode) = 0;
    // sub_mb_type[mbPartIdx], in the numbering of the slice type (Tables 7-17 and 7-18).
    virtual bool SubMbType(unsigned &type) = 0;
    // ref_idx_lX of the partition at 4x4 position (x4, y4) with size (w4, h4). Called only when the syntax has it.
    virtual bool RefIdx(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, unsigned numRefActive,
                        unsigned &refIdx) = 0;
    // mvd_lX of the same partition.
    virtual bool Mvd(unsigned list, unsigned x4, unsigned y4, unsigned w4, unsigned h4, int mvd[2]) = 0;
    // coded_block_pattern. `intraNxN`: the mapping of Table 9-4 for Intra_4x4 and Intra_8x8.
    virtual bool CodedBlockPattern(bool intraNxN, unsigned &cbp) = 0;
    virtual bool MbQpDelta(int &delta) = 0;
    // One residual block. `blkIdx` is luma4x4BlkIdx, luma8x8BlkIdx or chroma4x4BlkIdx; `comp` is 0 for Cb and 1
    // for Cr. `levels` receives maxNumCoeff values from startIdx.
    virtual bool Residual(BlockCat cat, unsigned comp, unsigned blkIdx, unsigned startIdx, unsigned endIdx,
                          unsigned maxNumCoeff, int32_t *levels) = 0;
    // After the macroblock, decoded or skipped.
    virtual void EndMb(const MbSummary &s) = 0;
};

} // namespace bc250::h264dec
