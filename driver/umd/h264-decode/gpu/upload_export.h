/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Single-frame dynamic R32_TYPELESS upload buffer and 4-pixels-per-thread NV12 compute export.
//
// Uploads an unpadded planar 4:2:0 CPU picture via Map(D3D11_MAP_WRITE_DISCARD) with AVX2 row
// copies and records a single CSUploadExport dispatch into the caller's NV12 plane UAVs, then
// unbinds t0, u0, and u1 so no application or staging resource stays referenced on the context.
#pragma once
#include "../cpu/cpu_store.h"
#include "export_pass.h" // gpu::Nv12Planes
#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace bc250::h264dec::gpu {

class UploadExport {
public:
    UploadExport();
    ~UploadExport();
    UploadExport(const UploadExport &) = delete;
    UploadExport &operator=(const UploadExport &) = delete;

    // Allocates the compute shader, immutable constant buffer, and single-frame dynamic raw SRV
    // buffer for pictures of `width` x `height` luma samples (both even, >= 2).
    bool Initialize(ID3D11Device *device, uint32_t width, uint32_t height, std::string &error);

    // Uploads unpadded Y/Cb/Cr rows into the dynamic upload buffer via Map(WRITE_DISCARD) on
    // `uploadContext` (preferring the immediate context to avoid deferred-context shadow copies;
    // touches no pipeline bindings).
    bool Upload(ID3D11DeviceContext *uploadContext, const cpu::CpuPicture &src, std::string &error);
    bool UploadRaw(ID3D11DeviceContext *uploadContext,
                   const uint8_t *y, int strideY,
                   const uint8_t *cb, const uint8_t *cr, int strideC,
                   std::string &error);

    // Records one CSUploadExport dispatch from the uploaded buffer into `planes` on `recordContext`
    // (typically the deferred context) and unbinds t0, u0, and u1.
    bool Dispatch(ID3D11DeviceContext *recordContext, const Nv12Planes &planes, std::string &error);

    // Convenience combined upload + dispatch on a single context.
    bool Record(ID3D11DeviceContext *context, const cpu::CpuPicture &src, const Nv12Planes &planes,
                std::string &error);
    bool RecordRaw(ID3D11DeviceContext *context,
                   const uint8_t *y, int strideY,
                   const uint8_t *cb, const uint8_t *cr, int strideC,
                   const Nv12Planes &planes, std::string &error);

    uint32_t BufferBytes() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace bc250::h264dec::gpu
