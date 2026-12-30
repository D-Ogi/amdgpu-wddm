/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// One DXVA decoder object: the frames of a D3D11 video decoder in, NV12 pictures in the surfaces of the
// runtime out.
//
// This is the substance of the shell's video decoder entries, kept here so that the host gate reaches
// it. The entries of driver/umd/dxvk/ddi-video-decode.cpp only translate handles: BeginFrame gives the
// surface, SubmitBuffers gives the bytes of each compressed buffer, EndFrame gives the two plane views
// of the output view and the immediate context of the engine. Everything between those calls is here:
// the DXVA conversion, the syntax library, the motion records of the reference pictures, the conceal
// surface, the passes, the export and the submission.
//
// The submission is the pattern tests/submit_gate.cpp measures and the engine row of
// amdgpu_wddm_dxvk_engine_test confirms: the passes are recorded on a deferred context of the device,
// and the command list runs on the immediate context with RestoreContextState TRUE. FALSE would put
// the application's immediate context back to its default state, so this class never passes it.
#pragma once
#include "../gpu/export_pass.h"
#include "../syntax/params.h"
#include "../syntax/picture_decoder.h"
#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace bc250::h264dec::dxva {

// The compressed buffers of one frame, the four kinds the capability table reports.
enum class BufferKind : uint8_t { pictureParams, qmatrix, sliceControl, bitstream };

// The slice control form of the configuration: ConfigBitstreamRaw 2 is DXVA_Slice_H264_Short and 1 is
// DXVA_Slice_H264_Long. False for any other value, which no configuration of this decoder names.
enum class SliceForm : uint8_t { shortForm, longForm };
bool SliceFormFromConfig(uint8_t configBitstreamRaw, SliceForm &out);

// The surface a concealed macroblock copies: the short-term reference picture with the largest
// FrameNumWrap (clause 8.2.4.1), a frame the gaps in frame_num made excluded, because it holds no
// decoded samples. kNoSurface when the picture has none, for example an IDR picture. A pure function of
// the picture parameters, so that the choice is tested without a device.
uint8_t ConcealSurface(const PictureParams &pp);

// What EndFrame did with a frame, for one bounded diagnostic line.
struct FrameResult {
    PictureStatus status = PictureStatus::invalid;
    uint32_t slices = 0;       // slices given to the syntax library
    uint32_t badSlices = 0;    // slice control entries refused (chopped, or outside the bitstream)
    uint32_t concealedMbs = 0;
    const char *reason = "";   // the syntax library's first reason, "" when there is none
};

// The checks of this unit that need no device, in h264dec_host --selftest. 0 is a pass.
unsigned FrameDecoderSelfTest();

class FrameDecoder {
public:
    FrameDecoder();
    ~FrameDecoder();
    FrameDecoder(const FrameDecoder &) = delete;
    FrameDecoder &operator=(const FrameDecoder &) = delete;

    // `surfaces` is the array size of the output texture: a DXVA surface index is a slice of it, and
    // the store holds one picture for each. The device is referenced until this object is destroyed,
    // so the owner must destroy it before the final release of the device.
    bool Initialize(ID3D11Device *device, uint16_t widthMbs, uint16_t heightMbs, unsigned surfaces,
                    SliceForm form, std::string &error);

    // Starts a frame into `surface`, the array slice of the output view. A frame that was started and
    // not ended is dropped: the runtime starts a new one only after the old one failed.
    bool Begin(unsigned surface, std::string &error);

    // Keeps a copy of one compressed buffer of the frame. The runtime may give the buffer back to the
    // application when SubmitBuffers returns, so the bytes are copied here and not referenced. One
    // buffer of each kind in a frame; a second one is refused rather than silently replacing the first.
    bool Submit(BufferKind kind, const void *bytes, uint32_t size, std::string &error);

    // Decodes the frame into its surface and exports it into `planes`, the two plane views of the
    // array slice of the output view, then runs the work on `immediate`. The frame ends either way: a
    // failure leaves the frame state empty and records nothing on the immediate context.
    bool End(ID3D11DeviceContext *immediate, const gpu::Nv12Planes &planes, FrameResult &result,
             std::string &error);

    // Drops any pending frame state without recording work on a context.
    void Cancel();

    bool InFrame() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace bc250::h264dec::dxva
