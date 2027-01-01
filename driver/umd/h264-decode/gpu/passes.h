/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The pass plan of one picture: what the GPU back end puts into the command stream, in order. A pure
// function of the records of records.h, so the host test checks the plan without a GPU and without a
// device. docs/design/h264-compute-decoder.md, "The GPU back end".
#pragma once
#include "records.h"
#include <stdint.h>
#include <vector>

namespace bc250::h264dec::gpu {

enum class PassKind : uint8_t {
    inter,   // motion compensation, weighted prediction, the inverse transform and the residual
    intra,   // intra prediction, the inverse transform and the residual
    deblock, // the boundary strength from the records, then the filter of clause 8.7
    output,  // the copy of the filtered picture into the application's NV12 slice
};

// One entry of the plan. How a thread group finds its macroblock depends on the kind, because the inter
// pass has no order inside the picture and the other two passes follow the anti-diagonal schedule of
// h264/compute_schedule.h:
//
// - inter: `groups` is the whole picture. Group g is the macroblock g in raster order, and a group whose
//   macroblock is not inter returns at once. An inter macroblock reads only reference pictures, so the
//   order inside the dispatch does not matter.
// - intra and deblock: `groups` is the macroblock rows of the anti-diagonal `wave` that hold a macroblock.
//   Group g is the macroblock (wave - 2 * (firstRow + g), firstRow + g). An intra macroblock reads its
//   neighbours, and the filter writes into three of them, so the dispatch boundary is the order.
// - output: no dispatch. `groups` is 0 and the executor makes two draws, one for each plane of the slice.
struct Dispatch {
    PassKind kind = PassKind::inter;
    uint32_t wave = 0;     // the anti-diagonal t of compute_schedule.h; 0 for inter and output
    uint32_t firstRow = 0; // the first macroblock row, mby; 0 for inter and output
    uint32_t groups = 0;
};

// Maximum single-picture upload buffer size (256 MiB, strictly below UINT32_MAX - 16).
constexpr uint32_t kMaxUploadBytes = 256u * 1024u * 1024u;

// Where each array of the picture sits in the one upload buffer. Every offset is a multiple of 16 bytes,
// so a group reads any of them with the aligned loads of a ByteAddressBuffer. An empty array keeps the
// offset of the next one and a size of 0.
struct UploadLayout {
    uint32_t mbs = 0;
    uint32_t motion = 0;
    uint32_t coeffs = 0;
    uint32_t pcm = 0;
    uint32_t slices = 0;
    uint32_t implicitWeights = 0;
    uint32_t bytes = 0; // the size of the whole buffer
};

struct PicturePlan {
    uint32_t widthMbs = 0;
    uint32_t heightMbs = 0;
    uint32_t mbCount = 0;
    uint32_t waves = 0; // DeblockWaveCount(widthMbs, heightMbs)
    UploadLayout upload;
    std::vector<Dispatch> dispatches;
    // What the picture holds, counted from the records. The sum of the four is mbCount.
    uint32_t interMbs = 0;
    uint32_t intraMbs = 0;
    uint32_t pcmMbs = 0;
    uint32_t concealedMbs = 0;
    // False for a picture the back end cannot plan: no macroblocks, or a record array that does not hold
    // one entry for each macroblock. The caller then conceals the picture instead of dispatching it.
    bool valid = false;
};

// The plan of `pic`. The dispatches come in the order the command stream holds them: the inter pass, then
// the intra pass by increasing anti-diagonal, then the deblocking pass by increasing anti-diagonal, then
// the output pass. The inter pass comes first because an intra macroblock reads its neighbours before the
// deblocking, and with constrained_intra_pred_flag 0 those neighbours can be inter macroblocks.
//
// A pass with no work is left out: a picture with no inter macroblock has no inter dispatch, and an
// anti-diagonal with no intra macroblock has no intra dispatch. The deblocking pass keeps every
// anti-diagonal, because its filter reads across macroblocks that the dispatch itself does not hold.
PicturePlan PlanPicture(const DecodedPicture &pic);

// The checks of this planner, in h264dec_host --selftest. 0 is a pass.
unsigned PassPlanSelfTest();

} // namespace bc250::h264dec::gpu
