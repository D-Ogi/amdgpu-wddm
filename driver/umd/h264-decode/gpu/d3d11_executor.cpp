// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "d3d11_executor.h"
#include "raw_buffer.h"
#include "../syntax/params.h" // kNoSurface
#include <vector>

namespace bc250::h264dec::gpu {

struct D3d11Executor::Impl {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    PassRunner runner;
    PictureStore store;
    std::string adapter;

    // The slot each surface index of this picture has in the store, and the slot of the current
    // picture. The test gives a surface a slot only when the picture references it, because a store of
    // 128 slots would be hundreds of megabytes for a large picture. The driver assigns the slots
    // differently: a slot belongs to a slice of the output array for as long as the runtime holds it.
    std::vector<uint32_t> surfaceToSlot;
    uint32_t currentSlot = 0;
    uint32_t concealSlot = kNoSlot;

    ~Impl() {
        ReleaseCom(context);
        ReleaseCom(device);
    }

    // Puts every surface this picture uses into a slot, the current picture last, and fills the slots
    // from the Frame objects the test compares against.
    bool Load(const DecodedPicture &pic, const Frame *const *surfaces, unsigned surfaceCount,
              const Frame *concealSurface, std::string &error) {
        surfaceToSlot.assign(kSurfaceSlots, kNoSlot);
        std::vector<const Frame *> contents;
        const auto place = [&contents](const Frame &f) {
            for (uint32_t i = 0; i < contents.size(); ++i) {
                if (contents[i] == &f) return i; // one slot, however many lists name the surface
            }
            contents.push_back(&f);
            return uint32_t(contents.size() - 1u);
        };
        // The host table can still contain frames of an old size after an IDR. Only inter
        // partitions with a reference index read the corresponding surface.
        bool used[kSurfaceSlots]{};
        for (size_t i = 0; i < pic.mbs.size(); ++i) {
            if (pic.mbs[i].kind != kMbInter) continue;
            const MbMotion &m = pic.motion[i];
            for (unsigned l = 0; l < 2; ++l) {
                for (unsigned p = 0; p < 4; ++p) {
                    const unsigned s = m.refSurface[l][p];
                    if (m.refIdx[l][p] >= 0 && s < kSurfaceSlots && s != kNoSurface) used[s] = true;
                }
            }
        }
        for (unsigned s = 0; s < surfaceCount && s < kSurfaceSlots; ++s) {
            if (!used[s]) continue;
            const Frame *f = surfaces[s];
            if (!f || f->y.empty()) continue;
            surfaceToSlot[s] = place(*f);
        }
        // The conceal surface is chosen separately from the reference lists, so it may be in no list.
        concealSlot = kNoSlot;
        if (concealSurface && !concealSurface->y.empty()) concealSlot = place(*concealSurface);
        // The current picture takes a slot of its own, after the references. That is what keeps the
        // test clear of the self-reference case TableIsSafe refuses: a reference never has this slot.
        currentSlot = uint32_t(contents.size());

        if (!store.Configure(device, pic.widthMbs, pic.heightMbs, unsigned(contents.size()) + 1u, error))
            return false;
        for (uint32_t i = 0; i < contents.size(); ++i) {
            if (!store.WriteSlot(context, i, *contents[i], error)) return false;
        }
        // The current picture starts from zero, the state the CPU reference starts from. Every
        // macroblock of a picture the passes accept is written, so this changes no measured byte: with
        // the line removed the gate gives the same numbers. It is there so that a pass which stops
        // covering a macroblock gives a plain wrong value instead of the picture that held the slot.
        store.ClearSlot(context, currentSlot);
        return store.SetPicture(context, currentSlot, surfaceToSlot.data(), kSurfaceSlots, concealSlot,
                                error);
    }
};

D3d11Executor::D3d11Executor() : m_impl(new Impl) {}
D3d11Executor::~D3d11Executor() = default;

const std::string &D3d11Executor::AdapterName() const { return m_impl->adapter; }
ID3D11Device *D3d11Executor::Device() const { return m_impl->device; }
ID3D11DeviceContext *D3d11Executor::Context() const { return m_impl->context; }

bool D3d11Executor::Initialize(bool useWarp, std::string &error) {
    Impl &d = *m_impl;
    const D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDevice(nullptr, useWarp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE,
                                         nullptr, 0, want, 2u, D3D11_SDK_VERSION, &d.device, &got, &d.context);
    if (FAILED(hr)) { error = "D3D11CreateDevice failed"; return false; }
    d.adapter = useWarp ? "WARP, the software rasterizer" : "the default hardware adapter";
    return d.runner.Initialize(d.device, error);
}

bool D3d11Executor::Reconstruct(const DecodedPicture &pic, const Frame *const *surfaces, unsigned surfaceCount,
                                const Frame *concealSurface, Frame &out, Unsupported &why, std::string &error) {
    why = Supported(pic);
    if (why != Unsupported::none) return true;
    Impl &d = *m_impl;
    if (!d.Load(pic, surfaces, surfaceCount, concealSurface, error)) return false;
    // The test records on the immediate context and reads back at once. The driver's back end records
    // the same passes on a deferred context instead, because it shares the device with an application.
    if (!d.runner.Record(pic, d.store.Bindings(), d.context, error)) return false;
    return d.store.ReadSlot(d.context, d.currentSlot, out, error);
}

} // namespace bc250::h264dec::gpu
