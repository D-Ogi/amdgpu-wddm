/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The C++ side of the constant buffer of gpu/shaders/dec_constants.hlsli.
//
// Every pass of the decoder shares one constant buffer layout, so that two passes cannot disagree about
// a field. This file is that layout in C++, in one place for the same reason: the passes and the export
// fill it, and a second copy of the struct would be a second thing to keep in step with the shaders.
#pragma once
#include <cstdint>

namespace bc250::h264dec::gpu {

struct Constants {
    uint32_t widthMbs, heightMbs, wave, firstRow;
    uint32_t offMbs, offMotion, offCoeffs, offPcm;
    uint32_t offSlices, offWeights, lumaStride, chromaStride;
    uint32_t offCur, offConceal, pad0, pad1;
};
static_assert(sizeof(Constants) == 64, "the constant buffer of gpu/shaders/dec_constants.hlsli");

} // namespace bc250::h264dec::gpu
