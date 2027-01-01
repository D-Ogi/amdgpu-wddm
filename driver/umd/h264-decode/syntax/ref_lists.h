/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Clause 8.2.4: the reference picture lists of one slice of a coded frame, from the DPB state that
// PictureParams carries. An entry is an index into PictureParams::refs, or -1 for "no reference picture".
#pragma once
#include "params.h"
#include "slice_header.h"

namespace bc250::h264dec {

struct RefLists {
    int8_t list[2][32];
    uint8_t count[2]; // num_ref_idx_lX_active_minus1 + 1
};

// False when a modification names a picture that the DPB does not hold.
bool BuildRefLists(const PictureParams &pp, const SliceHeader &h, RefLists &out);

// PicOrderCnt() of clause 8.2.1 for a frame or complementary field pair of the DPB.
inline int32_t FramePoc(const RefFrame &f) {
    if (f.usedTop && f.usedBottom) return f.poc[0] < f.poc[1] ? f.poc[0] : f.poc[1];
    return f.usedTop ? f.poc[0] : f.poc[1];
}
inline int32_t CurrentFramePoc(const PictureParams &pp) {
    return pp.currPoc[0] < pp.currPoc[1] ? pp.currPoc[0] : pp.currPoc[1];
}

} // namespace bc250::h264dec
