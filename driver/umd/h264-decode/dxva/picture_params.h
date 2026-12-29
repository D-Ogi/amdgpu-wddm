/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The DXVA structures of one picture, in the syntax library's own types.
//
// This is the only part of the decoder that reads dxva.h. syntax/ and reference/ take no platform
// header, so they stay testable without Windows and a second front end can use them unchanged. The
// D3D11 shell and a later D3D12 decoder both pass the same DXVA structures, so the conversion belongs
// here rather than in either shell.
//
// The contract is dxva.h of SDK 10.0.26100.0: DXVA_PicParams_H264, DXVA_Qmatrix_H264 and the two slice
// control forms. Where a field needs the specification rather than the header, the comment says so.
#pragma once
#include "../syntax/params.h"
#include <dxva.h>

namespace bc250::h264dec::dxva {

// The picture parameters. Every field of PictureParams comes from one field of the DXVA structure, and
// nothing is inferred: a picture this decoder cannot decode is concealed later, by the picture decoder,
// not refused here.
PictureParams ToPictureParams(const DXVA_PicParams_H264 &p);

// The scaling lists. Both are in the zig-zag order of clause 7.3.2.1.1.1, so this is a copy.
ScalingLists ToScalingLists(const DXVA_Qmatrix_H264 &q);

// One slice of the picture. `bitstream` is the BITSTREAM buffer and `bytes` its size, because
// BSNALunitDataLocation is an offset into it and a buffer too short for the slice is a corrupt
// submission rather than a decode error.
//
// `chopping` is wBadSliceChopping: 0 is a whole slice, 1 is a slice whose beginning is missing, 2 one
// whose end is missing and 3 both (DXVA specification, H.264 section). Anything but 0 leaves `nal`
// empty, because a parser cannot start in the middle of a slice; the picture is then concealed.
struct SliceLocation {
    SliceNal nal;
    bool chopped = false; // wBadSliceChopping was not 0
    bool outside = false; // the slice does not fit in the bitstream buffer
    bool Valid() const { return nal.data && nal.size && !chopped && !outside; }
};
SliceLocation ToSliceLocation(uint32_t location, uint32_t sizeInBuffer, uint16_t chopping,
                              const uint8_t *bitstream, uint32_t bytes);
SliceLocation ToSliceLocation(const DXVA_Slice_H264_Short &s, const uint8_t *bitstream, uint32_t bytes);
SliceLocation ToSliceLocation(const DXVA_Slice_H264_Long &s, const uint8_t *bitstream, uint32_t bytes);

// The checks of this unit, in h264dec_host --selftest. 0 is a pass.
unsigned DxvaParamsSelfTest();

} // namespace bc250::h264dec::dxva
