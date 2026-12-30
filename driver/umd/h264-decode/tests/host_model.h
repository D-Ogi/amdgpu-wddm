/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The application side of the decoder, for the host tests: what a DXVA application computes before it calls
// the driver. It parses the parameter sets (clause 7.3.2), derives the picture order count (8.2.1), keeps the
// reference marking (8.2.5) and the output order (C.4), and fills PictureParams for each picture. The driver
// never runs this code; it receives the same values in DXVA_PicParams_H264.
#pragma once
#include "../reference/reconstruct.h"
#include "../syntax/picture_decoder.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace bc250::h264dec::host {

// Cropping units are pairs of samples in the supported progressive 4:2:0 pictures.
// Widen before addition and multiplication. Leave at least one chroma sample per axis.
inline bool CropFits(unsigned width, unsigned height, const unsigned (&crop)[4]) {
    return (uint64_t(crop[0]) + crop[1]) * 2 < width &&
           (uint64_t(crop[2]) + crop[3]) * 2 < height;
}

struct DecodeStats {
    unsigned pictures = 0;
    unsigned concealedPictures = 0;
    unsigned refusedPictures = 0;
    unsigned unimplementedPictures = 0; // pictures that use a feature this decoder does not decode yet
    // Coverage: what the decoded pictures used, so that a pass says which tools it covers.
    unsigned scaledPictures = 0;  // pictures whose scaling lists are not all Flat_4x4_16 and Flat_8x8_16
    unsigned intra8x8Mbs = 0;     // I_NxN macroblocks with transform_size_8x8_flag
    unsigned inter8x8Mbs = 0;     // inter macroblocks with transform_size_8x8_flag
    std::string firstProblem;
    bool decodeError = false; // a problem other than an unsupported feature

    int ExitCode(bool comparisonsMatch) const {
        if (decodeError || !comparisonsMatch) return 1;
        return unimplementedPictures ? 3 : 0;
    }
};

// One output picture, cropped, as planar 4:2:0 (Y, then Cb, then Cr).
struct OutputPicture {
    unsigned width = 0, height = 0;
    std::vector<uint8_t> i420;
    bool unimplemented = false;
};

// The surfaces of one picture, as a DXVA application names them: the table by surface index, which is
// what Reconstruct() takes, and the indices themselves, which a store of slots needs. A driver gets
// `current` as the array slice of the output view and the rest in DXVA_PicParams_H264.
struct PictureSurfaces {
    const Frame *const *table = nullptr; // `count` entries, by surface index
    unsigned count = 0;
    unsigned current = 0;                // the surface the picture is decoded into
    const Frame *conceal = nullptr;      // the surface a concealed macroblock copies, or null
    unsigned concealIndex = 0;           // its surface index; only valid when `conceal` is not null
    // False for a picture the CPU reference did not reconstruct: a frame that the stream says is
    // missing (clause 7.4.3, gaps_in_frame_num) is installed as mid grey without a decode. `out` holds
    // those bytes. A gate that reconstructs the picture a second time must leave such a picture alone,
    // and a store of slots must take the bytes as they are.
    bool reconstructed = false;
    bool unimplemented = false; // keep the reference state, exclude this picture from comparisons
    // The input of the picture as a DXVA application holds it: the picture parameters, the scaling
    // lists after the fall-back rules, and the slice NAL units. The gate of dxva/frame_decoder.cpp
    // makes the DXVA buffers from them. They are valid for the length of the watcher call.
    const PictureParams *params = nullptr;
    const ScalingLists *scaling = nullptr;
    const SliceNal *slices = nullptr;
    size_t sliceCount = 0;
};

// Called for each picture the model installs, after the CPU reference has run on it. `out` is the
// picture. The GPU back end's gates use this to reconstruct the same picture and compare. It never
// changes the decode.
using PictureWatcher =
    std::function<void(const DecodedPicture &pic, const PictureSurfaces &surfaces, const Frame &out)>;

class StreamDecoder {
public:
    StreamDecoder();
    ~StreamDecoder();
    // Decodes a whole Annex B stream. `sink` receives the pictures in output order.
    bool DecodeStream(const uint8_t *data, size_t size, const std::function<void(const OutputPicture &)> &sink);
    const DecodeStats &Stats() const { return m_stats; }
    // Installs a watcher for each reconstructed picture. Pass an empty function to remove it.
    void SetPictureWatcher(PictureWatcher watcher);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    DecodeStats m_stats;
};

} // namespace bc250::h264dec::host
