// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "pass_runner.h"
#include "dec_constants.h"
#include "raw_buffer.h"
#include "shaders/gen/cs_deblock.h"
#include "shaders/gen/cs_inter.h"
#include "shaders/gen/cs_intra.h"
#include <d3d11.h>
#include <cstring>
#include <vector>

namespace bc250::h264dec::gpu {

const char *UnsupportedName(Unsupported u) {
    switch (u) {
    case Unsupported::none: return "supported";
    case Unsupported::planRefused: return "the pass planner refused the picture";
    case Unsupported::macroblockKind: return "a macroblock kind that no pass covers yet";
    }
    return "unknown";
}

struct PassRunner::Impl {
    ID3D11Device *device = nullptr;
    ID3D11ComputeShader *intra = nullptr;
    ID3D11ComputeShader *deblock = nullptr;
    ID3D11ComputeShader *inter = nullptr;
    ID3D11Buffer *constants = nullptr;

    ID3D11Buffer *upload = nullptr;
    ID3D11ShaderResourceView *uploadSrv = nullptr;
    uint32_t uploadBytes = 0;

    void Reset() {
        ReleaseCom(uploadSrv);
        ReleaseCom(upload);
        uploadBytes = 0;
        ReleaseCom(constants);
        ReleaseCom(inter);
        ReleaseCom(deblock);
        ReleaseCom(intra);
        ReleaseCom(device);
    }

    ~Impl() { Reset(); }

    // The upload buffer is immutable to the shader, so a new picture needs a new one whenever its
    // contents change.
    HRESULT SetUpload(const std::vector<uint8_t> &blob) {
        ReleaseCom(uploadSrv);
        ReleaseCom(upload);
        uploadBytes = 0;
        if (!device || blob.size() > kMaxUploadBytes) return E_INVALIDARG;
        uploadBytes = RoundUp4(blob.size());
        std::vector<uint8_t> padded(uploadBytes, 0);
        if (!blob.empty()) std::memcpy(padded.data(), blob.data(), blob.size());
        return MakeRawBuffer(device, uploadBytes, padded.data(), false, &upload, &uploadSrv, nullptr);
    }

};

PassRunner::PassRunner() : m_impl(new Impl) {}
PassRunner::~PassRunner() = default;

bool PassRunner::Initialize(ID3D11Device *device, std::string &error) {
    Impl &d = *m_impl;
    d.Reset();
    if (!device) { error = "the passes need a device"; return false; }
    d.device = device;
    d.device->AddRef();

    HRESULT hr = d.device->CreateComputeShader(g_CSIntra, sizeof(g_CSIntra), nullptr, &d.intra);
    if (FAILED(hr)) { d.Reset(); error = "CreateComputeShader of CSIntra failed"; return false; }
    hr = d.device->CreateComputeShader(g_CSDeblock, sizeof(g_CSDeblock), nullptr, &d.deblock);
    if (FAILED(hr)) { d.Reset(); error = "CreateComputeShader of CSDeblock failed"; return false; }
    hr = d.device->CreateComputeShader(g_CSInter, sizeof(g_CSInter), nullptr, &d.inter);
    if (FAILED(hr)) { d.Reset(); error = "CreateComputeShader of CSInter failed"; return false; }

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = sizeof(Constants);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = d.device->CreateBuffer(&bd, nullptr, &d.constants);
    if (FAILED(hr)) { d.Reset(); error = "the constant buffer could not be created"; return false; }
    return true;
}

Unsupported PassRunner::Supported(const DecodedPicture &pic) {
    const PicturePlan plan = PlanPicture(pic);
    if (!plan.valid) return Unsupported::planRefused;
    for (const MbRecord &mb : pic.mbs) {
        switch (mb.kind) {
        case kMbIntra4x4:
        case kMbIntra8x8:
        case kMbIntra16x16:
        case kMbInter:
        case kMbConcealed:
        case kMbIntraPcm: break;
        default: return Unsupported::macroblockKind;
        }
    }
    return Unsupported::none;
}

bool PassRunner::Record(const DecodedPicture &pic, const StoreBindings &bindings,
                        ID3D11DeviceContext *context, std::string &error) {
    Impl &d = *m_impl;
    if (!d.device || !context) {
        error = "the passes have no device or context";
        return false;
    }
    const PicturePlan plan = PlanPicture(pic);
    if (!plan.valid) {
        error = "the pass planner refused the picture";
        return false;
    }
    const uint32_t lumaStride = uint32_t(pic.widthMbs) * 16u;
    const uint32_t chromaStride = lumaStride / 2u;
    if (!bindings.store || !bindings.table) {
        error = "the passes were given no picture store";
        return false;
    }

    // The one upload buffer, in the layout the planner chose.
    std::vector<uint8_t> blob(plan.upload.bytes, 0);
    auto put = [&blob](uint32_t at, const void *src, size_t count, size_t elemSize) -> bool {
        if (!count || !elemSize) return true;
        if (!src || at > blob.size() || count > (blob.size() - at) / elemSize) return false;
        std::memcpy(blob.data() + at, src, count * elemSize);
        return true;
    };
    if (!put(plan.upload.mbs, pic.mbs.data(), pic.mbs.size(), sizeof(MbRecord)) ||
        !put(plan.upload.motion, pic.motion.data(), pic.motion.size(), sizeof(MbMotion)) ||
        !put(plan.upload.coeffs, pic.coeffs.data(), pic.coeffs.size(), sizeof(int16_t)) ||
        !put(plan.upload.pcm, pic.pcm.data(), pic.pcm.size(), 1) ||
        !put(plan.upload.slices, pic.slices.data(), pic.slices.size(), sizeof(SliceRecord)) ||
        !put(plan.upload.implicitWeights, pic.implicitWeights.data(), pic.implicitWeights.size(), sizeof(int16_t))) {
        error = "the upload layout exceeded the upload buffer";
        return false;
    }

    if (FAILED(d.SetUpload(blob))) { error = "the upload buffer could not be created"; return false; }

    ID3D11UnorderedAccessView *uavs[1] = {bindings.store};
    ID3D11ShaderResourceView *srvs[2] = {d.uploadSrv, bindings.table};
    context->CSSetShaderResources(0, 2, srvs);
    context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    context->CSSetConstantBuffers(0, 1, &d.constants);

    // The plan's order is the order of the passes. Direct3D 11 keeps consecutive dispatches on one
    // context in order with respect to a buffer they share, so a dispatch boundary is the whole
    // synchronisation an anti-diagonal needs.
    for (const Dispatch &disp : plan.dispatches) {
        ID3D11ComputeShader *shader = nullptr;
        if (disp.kind == PassKind::intra) shader = d.intra;
        else if (disp.kind == PassKind::deblock) shader = d.deblock;
        else if (disp.kind == PassKind::inter) shader = d.inter;
        if (!shader) continue;
        Constants c = {};
        c.widthMbs = pic.widthMbs;
        c.heightMbs = pic.heightMbs;
        c.wave = disp.wave;
        c.firstRow = disp.firstRow;
        c.offMbs = plan.upload.mbs;
        c.offMotion = plan.upload.motion;
        c.offCoeffs = plan.upload.coeffs;
        c.offPcm = plan.upload.pcm;
        c.offSlices = plan.upload.slices;
        c.offWeights = plan.upload.implicitWeights;
        c.lumaStride = lumaStride;
        c.chromaStride = chromaStride;
        c.offCur = bindings.offCur;
        c.offConceal = bindings.offConceal;
        // WRITE_DISCARD gives each dispatch its own version of the buffer, on a deferred context as
        // well as on the immediate one, so the recorded dispatches do not all read the last values.
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (FAILED(context->Map(d.constants, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            error = "Map of the constant buffer failed";
            return false;
        }
        std::memcpy(m.pData, &c, sizeof(c));
        context->Unmap(d.constants, 0);
        context->CSSetShader(shader, nullptr, 0);
        context->Dispatch(disp.groups, 1, 1);
    }
    return true;
}

} // namespace bc250::h264dec::gpu
