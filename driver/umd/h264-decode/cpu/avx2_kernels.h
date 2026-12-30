/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Bit-exact AVX2 kernels for H.264 High Profile reconstruction and deblocking:
// inverse transforms (clauses 8.5.12.2 / 8.5.13.2), intra prediction (clauses 8.3.1-8.3.4),
// luma 6-tap and chroma 1/8-pel motion compensation (clause 8.4.2.2), weighted prediction
// (clause 8.4.2.3), and deblocking filter (clause 8.7.2.3 / 8.7.2.4).
#pragma once
#include <stdint.h>

namespace bc250::h264dec::cpu {

// Inverse 4x4 transform in int32_t and in-place saturating addition to 8-bit prediction in `dst`.
void AddResidual4x4InPlace(const int16_t *coeffs, uint8_t *dst, int stride);

// Inverse 8x8 transform in int32_t AVX2 and in-place saturating addition to 8-bit prediction in `dst`.
void AddResidual8x8InPlace(const int16_t *coeffs, uint8_t *dst, int stride);

// Intra_16x16 prediction (clause 8.3.3) written directly into `dst`.
void PredIntra16x16(uint8_t *dst, int stride, unsigned mode, bool availLeft, bool availTop, bool availCorner);

// Intra_Chroma 8x8 prediction (clause 8.3.4) written directly into `dst`.
void PredIntraChroma8x8(uint8_t *dst, int stride, unsigned mode, bool availLeft, bool availTop, bool availCorner);

// Intra_4x4 prediction (clause 8.3.1.2) for one 4x4 block written directly into `dst`.
void PredIntra4x4(uint8_t *dst, int stride, unsigned mode,
                  bool availLeft, bool availTop, bool availCorner, bool availTopRight);

// Intra_8x8 prediction (clause 8.3.2.2, including 8.3.2.2.1 1-2-1 reference filter) written directly into `dst`.
void PredIntra8x8(uint8_t *dst, int stride, unsigned mode,
                  bool availLeft, bool availTop, bool availCorner, bool availTopRight);

// Luma quarter-pel motion compensation (clause 8.4.2.2.1).
// `src` points to sample (0, 0) of a padded reference plane (at least kPadLeftY/RightY/TopY/BottomY border).
// `xInt`, `yInt` are unclamped integer sample coordinates; this function clamps safely against the padded borders.
// `bw`, `bh` are in {4, 8, 16}.
void McLuma(const uint8_t *srcBase, int srcStride, int refWidth, int refHeight,
            int xInt, int yInt, int xFrac, int yFrac,
            uint8_t *dst, int dstStride, int bw, int bh);

// Chroma 1/8-pel bilinear motion compensation (clause 8.4.2.2.2).
// `bw`, `bh` are in {2, 4, 8}.
void McChroma(const uint8_t *srcBase, int srcStride, int refWidth, int refHeight,
              int xInt, int yInt, int xFrac, int yFrac,
              uint8_t *dst, int dstStride, int bw, int bh);

// Default bi-prediction average: dst = (a + b + 1) >> 1. `bw` in {2, 4, 8, 16}.
void BiAvg(const uint8_t *a, int aStride, const uint8_t *b, int bStride,
           uint8_t *dst, int dstStride, int bw, int bh);

// Explicit uni-prediction weighted sample prediction (clause 8.4.2.3.2), in-place on `dst`.
void WeightUniInPlace(uint8_t *dst, int dstStride, int bw, int bh, int w, int o, int logWD);

// Explicit bi-prediction weighted sample prediction (clause 8.4.2.3.2).
void WeightBi(const uint8_t *a, int aStride, const uint8_t *b, int bStride,
              uint8_t *dst, int dstStride, int bw, int bh,
              int w0, int o0, int w1, int o1, int logWD);

// Implicit bi-prediction weighted sample prediction (clause 8.4.2.3.1): Clip1((a*(64-w1) + b*w1 + 32) >> 6).
void WeightBiImplicit(const uint8_t *a, int aStride, const uint8_t *b, int bStride,
                      uint8_t *dst, int dstStride, int bw, int bh, int w1);

// Deblocking filter kernels (clauses 8.7.2.3 and 8.7.2.4).
// Horizontal edges: `edge` points to row q0 (rows p3..p0 are at edge - 4*stride .. edge - stride).
// Vertical edges: `edge` points to column q0 (columns p3..p0 are at edge - 4 .. edge - 1).
// `bs[4]` holds the boundary strength for each 4-sample luma (2-sample chroma) segment.
void DeblockLumaH_Bs123(uint8_t *edge, int stride, const uint8_t bs[4], int alpha, int beta, const int8_t tc0[4]);
void DeblockLumaH_Bs4(uint8_t *edge, int stride, int alpha, int beta);
void DeblockLumaV_Bs123(uint8_t *edge, int stride, const uint8_t bs[4], int alpha, int beta, const int8_t tc0[4]);
void DeblockLumaV_Bs4(uint8_t *edge, int stride, int alpha, int beta);

// Chroma deblocking filters both Cb and Cr planes in a single call (different QPs supported).
void DeblockChromaH_Bs123(uint8_t *edgeCb, uint8_t *edgeCr, int stride, const uint8_t bs[4],
                          int alphaCb, int betaCb, const int8_t tc0Cb[4],
                          int alphaCr, int betaCr, const int8_t tc0Cr[4]);
void DeblockChromaH_Bs4(uint8_t *edgeCb, uint8_t *edgeCr, int stride,
                        int alphaCb, int betaCb, int alphaCr, int betaCr);
void DeblockChromaV_Bs123(uint8_t *edgeCb, uint8_t *edgeCr, int stride, const uint8_t bs[4],
                          int alphaCb, int betaCb, const int8_t tc0Cb[4],
                          int alphaCr, int betaCr, const int8_t tc0Cr[4]);
void DeblockChromaV_Bs4(uint8_t *edgeCb, uint8_t *edgeCr, int stride,
                        int alphaCb, int betaCb, int alphaCr, int betaCr);

} // namespace bc250::h264dec::cpu
