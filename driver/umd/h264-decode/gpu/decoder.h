/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// A sequence of pictures on a Direct3D 11 device that somebody else owns, with the pictures kept on
// the GPU between them.
//
// This is the driver's case. The driver decodes picture after picture into the slices of the
// application's output array, and each decoded picture becomes a reference picture of the next ones
// without leaving the GPU. So this class holds a PictureStore and a PassRunner for the life of a
// decoder object, and a picture is one Decode() call: no upload of a reference picture, and no
// readback at all.
//
// The slot of a surface is its index. That is the driver's own mapping, because a DXVA surface index
// is a slice of the output array and a slice belongs to one surface for as long as the runtime holds
// it. The current picture's surface is left out of the table of each picture, which is both correct
// (clause 8.2.4 builds the reference lists from pictures that are already decoded) and what keeps the
// table clear of the self-reference the store refuses.
//
// Nothing here clears the slot of the current picture first. The passes write every macroblock of a
// picture they accept, and a macroblock that stopped being written would hold the picture that had the
// slot before, which differs from the decode of this picture. So a byte comparison over a whole
// sequence catches it, and the decoder does not pay an upload of a picture to find out.
//
// The DDI decoder object of the shell is this class plus the DXVA conversion and the frame entries.
#pragma once
#include "pass_runner.h"
#include "export_pass.h"
#include "picture_store.h"

namespace bc250::h264dec::gpu {

class Decoder {
public:
    Decoder();
    ~Decoder();
    Decoder(const Decoder &) = delete;
    Decoder &operator=(const Decoder &) = delete;

    // `slots` is how many surfaces the decoder may address: the array size of the output view in the
    // driver. `record` is the context the passes are recorded on, the deferred context of the engine
    // device in the driver. Both are referenced for the lifetime of this object.
    bool Initialize(ID3D11Device *device, ID3D11DeviceContext *record, uint16_t widthMbs,
                    uint16_t heightMbs, unsigned slots, std::string &error);

    // Records the passes of one picture into the slot of `currentSurface`. `concealSurface` is the
    // surface a concealed macroblock copies, or kNoSurfaceIndex. It refuses a picture that references
    // a surface the decoder cannot address, rather than reading mid grey for it, because the picture
    // would then be wrong in a way that looks like a missing reference.
    bool Decode(const DecodedPicture &pic, unsigned currentSurface, unsigned concealSurface,
                std::string &error);

    // Puts the bytes of a picture nobody decoded into its slot. A frame the stream says is missing
    // (clause 7.4.3, gaps_in_frame_num) is such a picture: it is installed without a decode, and a
    // later picture may reference it.
    bool Put(unsigned surface, const Frame &picture, std::string &error);

    // Records the export of a decoded surface into the two plane views of the NV12 surface of the
    // runtime, which is how a picture leaves the decoder. It records on the same context as the
    // passes, so it follows them in order and reads what they wrote. The caller owns the views, and
    // the array slice is part of them.
    bool Export(unsigned surface, const Nv12Planes &planes, std::string &error);

    // Reads a slot back. The driver does not do this: its pictures leave through the export pass into
    // the surface of the runtime. The byte comparison needs it. The context is a parameter and not the
    // one the passes record on, because this call maps and a deferred context cannot map for reading.
    bool Read(ID3D11DeviceContext *immediate, unsigned surface, Frame &out, std::string &error);

    // "No surface", in the parameters above. The value of kNoSurface in syntax/params.h.
    static constexpr unsigned kNoSurfaceIndex = 0x7F;

    static Unsupported Supported(const DecodedPicture &pic) { return PassRunner::Supported(pic); }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace bc250::h264dec::gpu
