/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Compact row-based syntax output and single-row neighbour edge state for H.264 decoding.
//
// Each completed macroblock row span [mbStart, mbEnd) is emitted as an MbRowPacket whose
// MbCompact entries embed uniform L0 motion inline, avoiding dense 144-byte MbMotion storage
// on common P and B macroblocks. RowToDecodedPictureSink converts emitted rows into the
// flat DecodedPicture layout used by existing reconstruction and GPU back ends.
#pragma once
#include "params.h"
#include "records.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <vector>

namespace bc250::h264dec {

// One committed macroblock edge (bottom row y=3 in topRow[mbx], or right column x=3 in left).
// Aligned and sized to one 64-byte cache line.
struct alignas(64) EdgeMbState {
    enum : uint8_t {
        kSkip = 1u << 0,
        kPcm = 1u << 1,
        kIntra = 1u << 2,
        kIntra16 = 1u << 3,
        kIntraNxN = 1u << 4,
        kTransform8x8 = 1u << 5,
        kDirect16 = 1u << 6,
    };

    int16_t mv[2][4][2];       // [list][edge 4x4 index 0..3][x, y]
    uint8_t absMvd[2][4][2];   // [list][edge 4x4 index 0..3][x, y], clamped to 127
    int8_t ref[2][2];          // [list][edge 8x8 quadrant 0..1], -1 when unused or intra
    int8_t ipred[4];           // Intra4x4PredMode / Intra8x8PredMode on edge 4x4 blocks, -1 when none
    uint8_t flags;             // bitmask of kSkip..kDirect16
    uint8_t cbp;               // CodedBlockPatternLuma | (CodedBlockPatternChroma << 4)
    uint8_t chromaMode;        // intra_chroma_pred_mode (0..3)
    // Bits 0..3: edge luma 4x4 CBF; bits 4..5: edge Cb 4x4 CBF; bits 6..7: edge Cr 4x4 CBF.
    uint8_t cbfEdge;
    // Bits 0..2: DC CBF (Y, Cb, Cr).
    // Bits 4..5: explicit ref_idx_l0 > 0 for edge 8x8 quadrants 0..1 (clause 9.3.3.1.1.6).
    // Bits 6..7: explicit ref_idx_l1 > 0 for edge 8x8 quadrants 0..1.
    uint8_t cbfDcAndRefGt0;
    uint8_t pad[3];
};
static_assert(sizeof(EdgeMbState) == 64, "EdgeMbState must fit one 64-byte cache line");

// Saved bottom-right 4x4 cell of (mbx - 1, mby - 1) for top-left (D) neighbour queries.
struct TopLeftCell {
    int16_t mv[2][2]; // [list][x, y]
    int8_t ref[2];    // [list], -1 when unused or intra
    uint8_t flags;    // EdgeMbState flags (kIntra)
    uint8_t pad[5];
};
static_assert(sizeof(TopLeftCell) == 16, "TopLeftCell must be 16 bytes");

// Single-edge TotalCoeff state for CAVLC nC derivation (clause 9.2.1).
// Stores 16 for I_PCM and 0 for skipped macroblocks so no separate flag table is needed.
struct CavlcEdge {
    uint8_t luma[4];      // bottom row (y=3, x=0..3) in top strip, or right column (x=3, y=0..3) in left
    uint8_t chroma[2][2]; // [Cb, Cr][edge 4x4 index 0..1]
};
static_assert(sizeof(CavlcEdge) == 8, "CavlcEdge must be 8 bytes");

// MbCompact::flags
enum : uint8_t {
    kMbCompactTransform8x8 = 1u << 0, // matches kMbTransform8x8
    kMbFlagUniformL0 = 1u << 1,       // inter MB with uniform L0 motion inline, L1 unused
    kMbFlagFullMotion = 1u << 2,      // inter MB with full MbMotion at MbRowPacket::fullMotion[inter.motionIdx]
};

// Compact 32-byte macroblock syntax record emitted in each MbRowPacket.
struct MbCompact {
    uint8_t kind;        // MbKind
    uint8_t flags;       // kMbCompactTransform8x8 | kMbFlagUniformL0 | kMbFlagFullMotion
    uint8_t intra16Mode; // Intra16x16PredMode (0..3) when kMbIntra16x16
    uint8_t chromaMode;  // intra_chroma_pred_mode (0..3) when intra
    uint8_t cbp;         // CodedBlockPatternLuma | (CodedBlockPatternChroma << 4)
    uint8_t qpY;         // QPY, 0 for I_PCM
    uint8_t qpCb;        // QPc Cb
    uint8_t qpCr;        // QPc Cr
    uint16_t slice;      // index into slice records
    uint8_t neighbours;  // kIntraAvail* | kFilter*
    uint8_t reserved0;
    union {
        uint32_t intraModes[2]; // when kMbIntra4x4 or kMbIntra8x8
        struct {
            int16_t mvx;        // uniform L0 x (quarter samples)
            int16_t mvy;        // uniform L0 y (quarter samples)
            uint8_t refSurface; // uniform L0 reference surface
            int8_t refIdx;      // uniform L0 reference index
            uint16_t motionIdx; // index into MbRowPacket::fullMotion when kMbFlagFullMotion
        } inter;
    };
    uint32_t codedMask;   // bits 0..15 luma, 16..19 Cb, 20..23 Cr
    uint32_t coeffOffset; // offset in MbRowPacket::coeffs, or MbRowPacket::pcm bytes for I_PCM
    uint32_t nonZeroLuma; // bits 0..15 luma 4x4 blocks with non-zero unscaled levels
};
static_assert(sizeof(MbCompact) == 32, "MbCompact must be 32 bytes");

constexpr unsigned kMaxRowPacketMbs = 256;

// One contiguous macroblock span [mbStart, mbEnd) within row mby (mbEnd - mbStart <= 256).
// Macroblock at column mbx is stored at mbs[mbx - mbStart].
struct MbRowPacket {
    uint16_t mby = 0;
    uint16_t widthMbs = 0;
    uint16_t mbStart = 0;
    uint16_t mbEnd = 0;
    MbCompact mbs[kMaxRowPacketMbs];
    std::vector<MbMotion> fullMotion;
    std::vector<int16_t> coeffs;
    std::vector<uint8_t> pcm;

    void Reset(uint16_t y, uint16_t width, uint16_t startX) {
        mby = y;
        widthMbs = width;
        mbStart = startX;
        mbEnd = startX;
        fullMotion.clear();
        coeffs.clear();
        pcm.clear();
    }
};

// Compact co-located motion stored per reference picture for B-slice direct prediction (clause 8.4.1.2).
// Direct prediction only reads whichever list has refIdx >= 0 (preferring L0 over L1), so a single
// resolved motion field per block suffices.
enum ColMbKind : uint8_t {
    kColIntra = 0,
    kColUniform = 1,
    kColFull = 2,
};

struct ColMbCompact {
    uint8_t kind;       // ColMbKind
    uint8_t refSurface; // kColUniform: reference surface (kNoSurface if none)
    int8_t refIdx;      // kColUniform: reference index (-1 if none)
    uint8_t reserved;
    union {
        struct {
            int16_t mvx;
            int16_t mvy;
        } u;
        uint32_t fullIdx; // kColFull: index into CompactRefMotion::full
    };
};
static_assert(sizeof(ColMbCompact) == 8, "ColMbCompact must be 8 bytes");

struct ColMbFull {
    int16_t mv[16][2];     // by luma4x4BlkIdx: L0 when refIdxL0 >= 0, else L1
    uint8_t refSurface[4]; // by 8x8 quadrant
    int8_t refIdx[4];      // by 8x8 quadrant, -1 when intra or unused
};
static_assert(sizeof(ColMbFull) == 72, "ColMbFull must be 72 bytes");

struct CompactRefMotion {
    std::vector<ColMbCompact> mbs;
    std::vector<ColMbFull> full;

    void Reset(uint32_t mbCount) {
        ColMbCompact intra{};
        intra.kind = kColIntra;
        intra.refSurface = kNoSurface;
        intra.refIdx = -1;
        mbs.assign(mbCount, intra);
        full.clear();
    }
    void Clear() {
        mbs.clear();
        full.clear();
    }
};

struct CompactReferenceMotion {
    const CompactRefMotion *bySurface[128] = {};
};

// Summary counters populated by PictureDecoder::DecodeRows.
struct PictureRowSummary {
    uint16_t widthMbs = 0;
    uint16_t heightMbs = 0;
    uint32_t concealedMbs = 0;
    uint32_t decodedSlices = 0;
    uint32_t failedSlices = 0;
    uint32_t skippedSlices = 0;
    uint64_t rbspTailScanBytes = 0;
};

// Row-level output sink for PictureDecoder::DecodeRows.
// AcquireRow and CommitRow are invoked at most once per macroblock row span.
struct RowSinkInterface {
    virtual ~RowSinkInterface() = default;
    virtual void OnSliceHeader(const SliceRecord &sr, const int16_t *implicitWeights, size_t implicitCount) = 0;
    virtual MbRowPacket &AcquireRow(uint16_t mby, uint16_t widthMbs, uint16_t startX) = 0;
    virtual void CommitRow(MbRowPacket &pkt) = 0;
};

inline void FillDefaultMotion(MbMotion &mot) {
    memset(&mot, 0, sizeof(mot));
    for (unsigned l = 0; l < 2; ++l)
        for (unsigned p = 0; p < 4; ++p) {
            mot.refSurface[l][p] = kNoSurface;
            mot.refIdx[l][p] = -1;
        }
}

// Adapter that materializes emitted MbRowPackets into a flat DecodedPicture with exact
// MbRecord, MbMotion, coeffs, pcm, slices, and implicitWeights parity.
struct RowToDecodedPictureSink final : public RowSinkInterface {
    DecodedPicture &out;
    MbRowPacket &scratch;

    RowToDecodedPictureSink(DecodedPicture &o, MbRowPacket &s) : out(o), scratch(s) {}

    void OnSliceHeader(const SliceRecord &sr, const int16_t *implicitWeights, size_t implicitCount) override {
        SliceRecord copy = sr;
        if (sr.weightMode == kWeightImplicit) {
            copy.implicitOffset = static_cast<uint32_t>(out.implicitWeights.size());
            out.implicitWeights.insert(out.implicitWeights.end(), implicitWeights, implicitWeights + implicitCount);
        }
        out.slices.push_back(copy);
    }

    MbRowPacket &AcquireRow(uint16_t mby, uint16_t widthMbs, uint16_t startX) override {
        scratch.Reset(mby, widthMbs, startX);
        return scratch;
    }

    void CommitRow(MbRowPacket &pkt) override {
        const uint32_t baseCoeffOffset = static_cast<uint32_t>(out.coeffs.size());
        const uint32_t basePcmOffset = static_cast<uint32_t>(out.pcm.size());
        if (!pkt.coeffs.empty())
            out.coeffs.insert(out.coeffs.end(), pkt.coeffs.begin(), pkt.coeffs.end());
        if (!pkt.pcm.empty())
            out.pcm.insert(out.pcm.end(), pkt.pcm.begin(), pkt.pcm.end());

        const uint32_t rowBase = uint32_t(pkt.mby) * pkt.widthMbs;
        const unsigned count = unsigned(pkt.mbEnd) - unsigned(pkt.mbStart);
        for (unsigned i = 0; i < count; ++i) {
            const MbCompact &src = pkt.mbs[i];
            const uint32_t addr = rowBase + uint32_t(pkt.mbStart) + i;
            MbRecord &rec = out.mbs[addr];
            rec.kind = src.kind;
            rec.flags = src.flags & kMbTransform8x8;
            rec.intra16Mode = src.intra16Mode;
            rec.chromaMode = src.chromaMode;
            rec.cbp = src.cbp;
            rec.qpY = src.qpY;
            rec.qpCb = src.qpCb;
            rec.qpCr = src.qpCr;
            rec.slice = src.slice;
            rec.neighbours = src.neighbours;
            rec.reserved0 = 0;
            if (src.kind == kMbIntra4x4 || src.kind == kMbIntra8x8) {
                rec.intraModes[0] = src.intraModes[0];
                rec.intraModes[1] = src.intraModes[1];
            } else {
                rec.intraModes[0] = 0;
                rec.intraModes[1] = 0;
            }
            rec.codedMask = src.codedMask;
            rec.coeffOffset = (src.kind == kMbIntraPcm ? basePcmOffset : baseCoeffOffset) + src.coeffOffset;
            rec.nonZeroLuma = src.nonZeroLuma;

            MbMotion &mot = out.motion[addr];
            if (src.flags & kMbFlagUniformL0) {
                for (unsigned blk = 0; blk < 16; ++blk) {
                    mot.mv[0][blk][0] = src.inter.mvx;
                    mot.mv[0][blk][1] = src.inter.mvy;
                    mot.mv[1][blk][0] = 0;
                    mot.mv[1][blk][1] = 0;
                }
                for (unsigned p = 0; p < 4; ++p) {
                    mot.refSurface[0][p] = src.inter.refSurface;
                    mot.refIdx[0][p] = src.inter.refIdx;
                    mot.refSurface[1][p] = kNoSurface;
                    mot.refIdx[1][p] = -1;
                }
            } else if (src.flags & kMbFlagFullMotion) {
                mot = pkt.fullMotion[src.inter.motionIdx];
            } else {
                FillDefaultMotion(mot);
            }
        }
    }

    // Fills any macroblock whose bit is unset in decodedMbBits with kMbConcealed.
    void FillConcealed(uint32_t mbCount, const uint64_t *decodedMbBits) {
        uint32_t concealed = 0;
        for (uint32_t a = 0; a < mbCount; ++a) {
            if ((decodedMbBits[a >> 6] >> (a & 63u)) & 1ull) continue;
            ++concealed;
            MbRecord &rec = out.mbs[a];
            rec = MbRecord{};
            rec.kind = kMbConcealed;
            FillDefaultMotion(out.motion[a]);
        }
        out.concealedMbs = concealed;
    }
};

} // namespace bc250::h264dec
