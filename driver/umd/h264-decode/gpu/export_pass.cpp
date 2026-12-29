// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "export_pass.h"
#include "dec_constants.h"
#include "raw_buffer.h"
#include "shaders/gen/cs_export.h"
#include <d3d11.h>
#include <cstring>

namespace bc250::h264dec::gpu {
namespace {

// The thread group of gpu/shaders/cs_export.hlsl.
constexpr uint32_t kGroup = 8;

} // namespace

struct ExportPass::Impl {
    ID3D11Device *device = nullptr;
    ID3D11ComputeShader *shader = nullptr;
    ID3D11Buffer *constants = nullptr;

    ~Impl() {
        ReleaseCom(constants);
        ReleaseCom(shader);
        ReleaseCom(device);
    }
};

ExportPass::ExportPass() : m_impl(new Impl) {}
ExportPass::~ExportPass() = default;

bool ExportPass::Initialize(ID3D11Device *device, std::string &error) {
    Impl &d = *m_impl;
    if (!device) { error = "the export pass needs a device"; return false; }
    ReleaseCom(d.device);
    d.device = device;
    d.device->AddRef();
    HRESULT hr = d.device->CreateComputeShader(g_CSExport, sizeof(g_CSExport), nullptr, &d.shader);
    if (FAILED(hr)) { error = "CreateComputeShader of CSExport failed"; return false; }

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = sizeof(Constants);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = d.device->CreateBuffer(&bd, nullptr, &d.constants);
    if (FAILED(hr)) { error = "the constant buffer of the export pass could not be created"; return false; }
    return true;
}

bool ExportPass::Record(ID3D11DeviceContext *context, const StoreBindings &bindings, uint16_t widthMbs,
                        uint16_t heightMbs, const Nv12Planes &planes, std::string &error) {
    Impl &d = *m_impl;
    if (!context || !bindings.store) { error = "the export pass needs a context and the store"; return false; }
    if (!planes.luma || !planes.chroma) { error = "the export pass needs both plane views"; return false; }
    if (!widthMbs || !heightMbs) { error = "the export pass needs a picture size"; return false; }

    Constants c = {};
    c.widthMbs = widthMbs;
    c.heightMbs = heightMbs;
    c.lumaStride = uint32_t(widthMbs) * 16u;
    c.chromaStride = c.lumaStride / 2u;
    c.offCur = bindings.offCur;
    c.offConceal = kRefAbsent;
    // WRITE_DISCARD for the same reason as in the passes: on a deferred context each recorded
    // dispatch then reads the values it was recorded with.
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(context->Map(d.constants, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        error = "Map of the constant buffer of the export pass failed";
        return false;
    }
    std::memcpy(m.pData, &c, sizeof(c));
    context->Unmap(d.constants, 0);

    // The store stays at u0, where the passes bind it, and the two planes follow it. The passes leave
    // nothing else bound that this pass must clear.
    ID3D11UnorderedAccessView *uavs[3] = {bindings.store, planes.luma, planes.chroma};
    context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
    context->CSSetConstantBuffers(0, 1, &d.constants);
    context->CSSetShader(d.shader, nullptr, 0);

    const uint32_t w = uint32_t(widthMbs) * 16u, h = uint32_t(heightMbs) * 16u;
    context->Dispatch((w + kGroup - 1u) / kGroup, (h + kGroup - 1u) / kGroup, 1);

    // The plane views belong to the runtime's surface, so they do not stay bound after the frame.
    // Leaving them bound would also keep the application's texture referenced by our context.
    ID3D11UnorderedAccessView *none[3] = {nullptr, nullptr, nullptr};
    context->CSSetUnorderedAccessViews(0, 3, none, nullptr);
    return true;
}

} // namespace bc250::h264dec::gpu
