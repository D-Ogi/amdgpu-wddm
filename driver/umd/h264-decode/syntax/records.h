/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The output of the syntax library for one picture, and the input of every reconstruction back end:
// one fixed record and one motion record for each macroblock, the scaled residual blocks, and one
// record for each slice. docs/design/h264-compute-decoder.md, "Data from the CPU to the GPU".
//
// The GPU back end reads the same bytes, so every structure has a fixed size and no padding that the
// compiler chooses. The static checks below hold that.
#pragma once
#include <stdint.h>
#include <vector>

namespace bc250::h264dec {

enum MbKind : uint8_t {
    kMbIntra4x4 = 0,
    kMbIntra8x8 = 1,
    kMbIntra16x16 = 2,
    kMbIntraPcm = 3,
    kMbInter = 4,     // P and B macroblocks, skipped ones included
    kMbConcealed = 5, // not decoded: the back end copies the co-located samples of `MbMotion::refSurface[0][0]`
};

// MbRecord::neighbours
enum : uint8_t {
    kIntraAvailA = 1u << 0, // left macroblock, for intra prediction
    kIntraAvailB = 1u << 1, // top
    kIntraAvailC = 1u << 2, // top right
    kIntraAvailD = 1u << 3, // top left
    kFilterLeftEdge = 1u << 4,
    kFilterTopEdge = 1u << 5,
    kFilterInternalEdges = 1u << 6,
};
// MbRecord::flags
enum : uint8_t {
    kMbTransform8x8 = 1u << 0,
};

struct MbRecord {
    uint8_t kind;        // MbKind
    uint8_t flags;
    uint8_t intra16Mode; // Intra16x16PredMode, 0..3
    uint8_t chromaMode;  // intra_chroma_pred_mode, 0..3
    uint8_t cbp;         // CodedBlockPatternLuma | CodedBlockPatternChroma << 4
    uint8_t qpY;         // QPY, 0 for I_PCM (clause 8.7.2.2)
    uint8_t qpCb;        // QPc of Cb for QPY
    uint8_t qpCr;        // QPc of Cr for QPY
    uint16_t slice;      // index into DecodedPicture::slices
    uint8_t neighbours;
    uint8_t reserved0;
    uint32_t intraModes[2]; // Intra4x4PredMode by luma4x4BlkIdx (4 bits each), or Intra8x8PredMode in the first four
    // Bits 0..15: luma 4x4 blocks by luma4x4BlkIdx, 16..19 Cb, 20..23 Cr: the blocks with stored residual.
    // An 8x8 transform block sets the four bits of its 4x4 blocks and stores 64 values.
    uint32_t codedMask;
    uint32_t coeffOffset; // index of the first stored value in DecodedPicture::coeffs
    // Bits 0..15: the luma 4x4 blocks that hold non-zero transform coefficient levels (clause 8.7.2.1).
    uint32_t nonZeroLuma; // luma4x4BlkIdx blocks with non-zero levels, for bS 2 (clause 8.7.2.1)
};
static_assert(sizeof(MbRecord) == 32, "MbRecord is shared with the shaders");

struct MbMotion {
    int16_t mv[2][16][2];     // by list, luma4x4BlkIdx, (x, y) in quarter samples
    uint8_t refSurface[2][4]; // by list and 8x8 partition: the surface of the reference, kNoSurface for none
    int8_t refIdx[2][4];      // by list and 8x8 partition, -1 for none
};
static_assert(sizeof(MbMotion) == 144, "MbMotion is shared with the shaders");

enum : uint8_t { kWeightDefault = 0, kWeightExplicit = 1, kWeightImplicit = 2 };

struct SliceRecord {
    uint8_t sliceType;
    uint8_t disableDeblockingFilterIdc;
    int8_t filterOffsetA; // slice_alpha_c0_offset_div2 << 1
    int8_t filterOffsetB; // slice_beta_offset_div2 << 1
    uint8_t weightMode;
    uint8_t lumaLog2Wd;
    uint8_t chromaLog2Wd;
    int8_t chromaQpIndexOffset; // for the deblocking of chroma edges between macroblocks (clause 8.7.2.4)
    int8_t secondChromaQpIndexOffset;
    uint8_t reserved[3];
    uint32_t implicitOffset; // implicit mode: index of the 32x32 table of w1 in DecodedPicture::implicitWeights
    // Explicit weights: [list][refIdx][Y, Cb, Cr][weight, offset].
    int16_t weights[2][32][3][2];
};
static_assert(sizeof(SliceRecord) == 16 + 2 * 32 * 3 * 2 * 2, "SliceRecord is shared with the shaders");

struct DecodedPicture {
    uint16_t widthMbs = 0;
    uint16_t heightMbs = 0;
    std::vector<MbRecord> mbs;
    std::vector<MbMotion> motion;
    std::vector<int16_t> coeffs;
    // I_PCM samples: 384 bytes for each I_PCM macroblock, Y then Cb then Cr, at MbRecord::coeffOffset bytes.
    std::vector<uint8_t> pcm;
    std::vector<SliceRecord> slices;
    std::vector<int16_t> implicitWeights; // w1 of clause 8.4.2.3.1 by [refIdxL0 * 32 + refIdxL1], -64..128
    uint32_t concealedMbs = 0;
    uint32_t decodedSlices = 0;
    uint32_t failedSlices = 0;
    uint32_t skippedSlices = 0; // redundant slices
};

} // namespace bc250::h264dec
