/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The byte-equality test back end: a Direct3D 11 device of its own, for a development PC.
//
// Reconstruct() has the same parameters as the CPU reference in reference/reconstruct.h, because the
// test compares the two results byte for byte. Neither the passes nor the pictures are here: the
// passes are in PassRunner (pass_runner.h) and the pictures in PictureStore (picture_store.h), and the
// driver's back end uses both. What is left here is the device, the immediate context and the slot
// assignment of the test, none of which the driver has or wants. The driver is itself a Direct3D 11
// user mode driver, so its device is the engine's, and its slots belong to the output array.
#pragma once
#include "pass_runner.h"

namespace bc250::h264dec::gpu {

class D3d11Executor {
public:
    D3d11Executor();
    ~D3d11Executor();
    D3d11Executor(const D3d11Executor &) = delete;
    D3d11Executor &operator=(const D3d11Executor &) = delete;

    // Creates the device and the pipeline objects. With `useWarp`, the device is the software
    // rasterizer, which every Windows installation has and which gives the same bytes on every
    // machine. `error` says what failed.
    bool Initialize(bool useWarp, std::string &error);
    // The name of the adapter in use, for the test's report.
    const std::string &AdapterName() const;

    // The device and its immediate context, borrowed. Another test consumer may run its own passes on
    // them rather than make a second device: the test's device is what this class is for. They stay
    // valid until this object is destroyed.
    ID3D11Device *Device() const;
    ID3D11DeviceContext *Context() const;

    // Reconstructs one picture into `out`, which this call allocates. The parameters are the ones of
    // Reconstruct() in reference/reconstruct.h. A result other than Unsupported::none leaves `out`
    // untouched and is not a failure: it says which pass is still missing. A false return is a
    // failure of the device or of this code, and `error` says what it was.
    bool Reconstruct(const DecodedPicture &pic, const Frame *const *surfaces, unsigned surfaceCount,
                     const Frame *concealSurface, Frame &out, Unsupported &why, std::string &error);

    // What Reconstruct() would answer, without a device and without touching `out`.
    static Unsupported Supported(const DecodedPicture &pic) { return PassRunner::Supported(pic); }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace bc250::h264dec::gpu
