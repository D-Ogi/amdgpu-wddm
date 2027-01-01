/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The CPU reference reconstruction: the oracle of the GPU back end. It reads only DecodedPicture, the
// same records the GPU passes read, and follows clauses 8.3 (intra), 8.4.2 (inter), 8.5 (transform)
// and 8.7 (deblocking) one sample at a time. It is slow on purpose: every step is a line of the standard.
#pragma once
#include "../syntax/records.h"
#include <stdint.h>
#include <vector>

namespace bc250::h264dec {

// One decoded 4:2:0 picture, 8 bits, the full macroblock area (no cropping).
struct Frame {
    unsigned width = 0, height = 0; // luma samples
    std::vector<uint8_t> y, cb, cr;
    void Allocate(unsigned widthMbs, unsigned heightMbs) {
        width = widthMbs * 16u;
        height = heightMbs * 16u;
        y.assign(size_t(width) * height, 0);
        cb.assign(size_t(width / 2) * (height / 2), 0);
        cr.assign(size_t(width / 2) * (height / 2), 0);
    }
};

// `surfaces[i]` is the picture that DPB surface i holds, or null. `out` must not be one of them.
// A concealed macroblock copies the co-located samples of `concealSurface`, or mid grey when that is null.
void Reconstruct(const DecodedPicture &pic, const Frame *const *surfaces, unsigned surfaceCount,
                 const Frame *concealSurface, Frame &out);

// Clause 8.7 alone, in place. Reconstruct() calls it; the tests call it on its own for the deblocking cases.
void Deblock(const DecodedPicture &pic, Frame &frame);

} // namespace bc250::h264dec
