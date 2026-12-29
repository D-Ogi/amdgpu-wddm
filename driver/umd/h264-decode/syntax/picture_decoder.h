/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The syntax library's entry: the slices of one picture in, the records of DecodedPicture out.
// docs/design/h264-compute-decoder.md, "The syntax library".
#pragma once
#include "params.h"
#include "records.h"
#include <stddef.h>
#include <span>

namespace bc250::h264dec {

enum class PictureStatus {
    ok,          // every macroblock decoded
    concealed,   // at least one macroblock is concealed (DecodedPicture::concealedMbs)
    unsupported, // the picture uses a feature outside this decoder; every macroblock is concealed
    invalid,     // the picture parameters are not usable; nothing is decoded
};
const char *PictureStatusName(PictureStatus s);

// The motion records of the decoded reference pictures, by surface (Index7Bits). The direct prediction of B slices
// (clause 8.4.1.2) reads the co-located picture from it. An empty span is a picture without motion records, for
// example a frame that the gaps in frame_num made: its macroblocks count as intra.
struct ReferenceMotion {
    std::span<const MbMotion> bySurface[128] = {};

    // A missing reference has no motion. A present one must match the current picture.
    bool Colocated(unsigned surface, uint32_t count, uint32_t index, const MbMotion *&out) const {
        out = nullptr;
        if (surface >= 128 || index >= count) return false;
        const auto records = bySurface[surface];
        if (records.empty()) return true;
        if (records.size() != count) return false;
        out = &records[index];
        return true;
    }
};

class PictureDecoder {
public:
    PictureDecoder();
    ~PictureDecoder();
    PictureDecoder(const PictureDecoder &) = delete;
    PictureDecoder &operator=(const PictureDecoder &) = delete;

    // Decodes one picture. `slices` are the slice NAL units without start codes, in bitstream order. Each entry of
    // `motion` that a reference list names holds the MbCount() motion records of that picture.
    PictureStatus Decode(const PictureParams &pp, const ScalingLists &scaling, const ReferenceMotion &motion,
                         const SliceNal *slices, size_t count, DecodedPicture &out);

    // The first reason of the last refusal or syntax error, for a bounded diagnostic line.
    const char *LastReason() const { return m_reason; }
    // True when that first reason is a feature this decoder does not decode yet (the 8x8 transform).
    bool LastReasonIsUnimplemented() const { return m_unimplemented; }

    struct State; // the per-picture grids, private to picture_decoder.cpp

private:
    State *m_state;
    const char *m_reason = "";
    bool m_unimplemented = false;
};

} // namespace bc250::h264dec
