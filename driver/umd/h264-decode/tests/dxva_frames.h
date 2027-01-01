/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The DXVA buffers of one picture, made from what the host model decoded, as an application such as
// Media Foundation or FFmpeg fills them: the picture parameters, the quantization matrix, a bitstream
// buffer with a start code before each slice, and the short slice control.
//
// It is the inverse of dxva/picture_params.cpp, and it exists for the gate of dxva/frame_decoder.cpp:
// the host model knows each picture as library types, and the frame decoder takes DXVA structures. So a
// field this file writes to the wrong place and the conversion reads from the same wrong place would
// agree. The gate still catches it, because the result is compared with the CPU reference picture and
// not with the input.
#pragma once
#include "../syntax/params.h"
#include <dxva.h>
#include <stddef.h>
#include <vector>

namespace bc250::h264dec::tests {

struct DxvaFrame {
    DXVA_PicParams_H264 pp{};
    DXVA_Qmatrix_H264 qmatrix{};
    std::vector<uint8_t> bitstream;
    std::vector<DXVA_Slice_H264_Short> slices;
};

// Every second slice gets a 4-byte start code and the others a 3-byte one, so that both prefix
// lengths reach the conversion in one stream. The bitstream ends with zeros to a multiple of 128 bytes,
// as FFmpeg sends it. `statusReport` is StatusReportFeedbackNumber, which an application counts from 1.
void MakeDxvaFrame(const PictureParams &pp, const ScalingLists &scaling, const SliceNal *slices, size_t count,
                   uint32_t statusReport, DxvaFrame &out);

} // namespace bc250::h264dec::tests
