/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The passes of one picture on a Direct3D 11 device that somebody else owns.
//
// Two back ends run these passes and they differ only in whose device it is. The byte-equality test
// makes its own device and reads the picture back (d3d11_executor.{h,cpp}). The driver has no device
// of its own: it is a Direct3D 11 user mode driver, so the device is the engine's, which it shares
// with the application. This class holds everything that is the same for both: the shaders, the
// constant buffer, the upload buffer of one picture's records and the dispatch loop of the plan.
//
// It does not own a picture. The pictures are in the store (picture_store.h), which both back ends
// give it as views and offsets, because the store is the part whose lifetime differs: the driver's
// lives for as long as the decoder, and the test's for as long as one comparison.
//
// It records on the context it is given, not on one of its own. The driver gives it a deferred context
// of the engine device, because the application's state on the immediate context must survive the
// decode (docs/design/h264-compute-decoder.md, and tests/submit_gate.cpp for the pattern). The test
// gives it the immediate context. Nothing here needs to know which it got.
#pragma once
#include "../syntax/records.h"
#include "passes.h"
#include "picture_store.h"
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace bc250::h264dec::gpu {

// Why a picture cannot be reconstructed by these passes. The test counts these instead of failing, so
// that the gate grows with the passes and never passes on nothing.
enum class Unsupported : uint8_t {
    none = 0,
    planRefused,    // PlanPicture gave valid = false
    macroblockKind, // a macroblock kind that no pass here covers yet
};
const char *UnsupportedName(Unsupported u);

class PassRunner {
public:
    PassRunner();
    ~PassRunner();
    PassRunner(const PassRunner &) = delete;
    PassRunner &operator=(const PassRunner &) = delete;

    // Creates the three compute shaders and the constant buffer on `device`. The device is referenced
    // for the lifetime of this object, so the caller may release its own reference.
    bool Initialize(ID3D11Device *device, std::string &error);

    // Records the passes of one picture on `context`. The slot `bindings.offCur` names holds the
    // result when the recorded work has run, which for a deferred context is when its command list is
    // executed. The views of `bindings` must stay alive until then, so the store that owns them
    // outlives the command list.
    bool Record(const DecodedPicture &pic, const StoreBindings &bindings,
                ID3D11DeviceContext *context, std::string &error);

    // What Record() would answer, without a device and without recording anything.
    static Unsupported Supported(const DecodedPicture &pic);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace bc250::h264dec::gpu
