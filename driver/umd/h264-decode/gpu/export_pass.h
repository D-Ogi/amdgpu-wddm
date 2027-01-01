/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The export pass: one picture of the store into the NV12 surface the runtime gave the decoder.
//
// It is the only pass that writes something the decoder does not own, so it takes the destination from
// the caller and makes no view of it: the driver has the two plane views of its output view, and the
// test makes its own. Both are unordered access views of one array slice, plane 0 as R8_UINT and plane
// 1 as R8G8_UINT, and gpu/shaders/cs_export.hlsl says why a dispatch rather than a draw and why UINT
// rather than UNORM.
//
// It records on the context it is given, like PassRunner, and belongs after the passes of the same
// picture on the same context: the dispatch boundary between them is the whole synchronisation, so the
// export reads what the passes wrote.
#pragma once
#include "picture_store.h"
#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11UnorderedAccessView;

namespace bc250::h264dec::gpu {

// The two plane views of one array slice of an NV12 surface.
struct Nv12Planes {
    ID3D11UnorderedAccessView *luma = nullptr;   // plane 0, R8_UINT
    ID3D11UnorderedAccessView *chroma = nullptr; // plane 1, R8G8_UINT
};

class ExportPass {
public:
    ExportPass();
    ~ExportPass();
    ExportPass(const ExportPass &) = delete;
    ExportPass &operator=(const ExportPass &) = delete;

    bool Initialize(ID3D11Device *device, std::string &error);

    // Records the export of the slot `bindings.offCur` names into `planes`. The picture size is the one
    // of the store, and the destination must hold it.
    bool Record(ID3D11DeviceContext *context, const StoreBindings &bindings, uint16_t widthMbs,
                uint16_t heightMbs, const Nv12Planes &planes, std::string &error);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace bc250::h264dec::gpu
