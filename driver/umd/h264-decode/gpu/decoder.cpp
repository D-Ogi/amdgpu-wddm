// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "decoder.h"
#include "../syntax/params.h" // kNoSurface
#include "raw_buffer.h"
#include <d3d11.h>
#include <vector>

namespace bc250::h264dec::gpu {

static_assert(Decoder::kNoSurfaceIndex == kNoSurface, "the two names of 'no surface' must agree");

struct Decoder::Impl {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *record = nullptr;
    PictureStore store;
    PassRunner runner;
    ExportPass exporter;
    unsigned slots = 0;
    uint16_t widthMbs = 0, heightMbs = 0;
    std::vector<uint32_t> map; // surface index to slot, rebuilt for each picture

    ~Impl() {
        ReleaseCom(record);
        ReleaseCom(device);
    }

    // The highest surface index any macroblock of the picture references, or kNoSurface when it
    // references none. Concealed macroblocks name their surface the same way (records.h).
    static unsigned HighestReference(const DecodedPicture &pic) {
        unsigned highest = kNoSurface;
        for (const MbMotion &m : pic.motion) {
            for (unsigned list = 0; list < 2; ++list) {
                for (unsigned part = 0; part < 4; ++part) {
                    const unsigned s = m.refSurface[list][part];
                    if (s == kNoSurface) continue;
                    if (highest == kNoSurface || s > highest) highest = s;
                }
            }
        }
        return highest;
    }
};

Decoder::Decoder() : m_impl(new Impl) {}
Decoder::~Decoder() = default;

bool Decoder::Initialize(ID3D11Device *device, ID3D11DeviceContext *record, uint16_t widthMbs,
                         uint16_t heightMbs, unsigned slots, std::string &error) {
    Impl &d = *m_impl;
    if (!device || !record) { error = "the decoder needs a device and a context to record on"; return false; }
    if (!slots || slots > kSurfaceSlots) {
        error = "the decoder needs between one and 128 surfaces";
        return false;
    }
    ReleaseCom(d.device);
    ReleaseCom(d.record);
    d.device = device;
    d.device->AddRef();
    d.record = record;
    d.record->AddRef();
    d.slots = slots;
    d.widthMbs = widthMbs;
    d.heightMbs = heightMbs;
    d.map.assign(kSurfaceSlots, kNoSlot);
    if (!d.store.Configure(d.device, widthMbs, heightMbs, slots, error)) return false;
    if (!d.runner.Initialize(d.device, error)) return false;
    return d.exporter.Initialize(d.device, error);
}

bool Decoder::Decode(const DecodedPicture &pic, unsigned currentSurface, unsigned concealSurface,
                     std::string &error) {
    Impl &d = *m_impl;
    if (currentSurface >= d.slots) {
        error = "the picture is decoded into a surface the decoder cannot address";
        return false;
    }
    const unsigned highest = Impl::HighestReference(pic);
    if (highest != kNoSurface && highest >= d.slots) {
        error = "the picture references a surface the decoder cannot address";
        return false;
    }
    if (concealSurface != kNoSurfaceIndex && concealSurface >= d.slots) {
        error = "the conceal surface of the picture is one the decoder cannot address";
        return false;
    }

    // Every surface the decoder addresses, each in the slot of its own index, except the current one:
    // a picture does not reference itself, and the store refuses a table that says it does.
    d.map.assign(kSurfaceSlots, kNoSlot);
    for (unsigned s = 0; s < d.slots; ++s) d.map[s] = s;
    d.map[currentSurface] = kNoSlot;

    const uint32_t conceal = concealSurface == kNoSurfaceIndex ? kNoSlot : uint32_t(concealSurface);
    if (!d.store.SetPicture(d.record, currentSurface, d.map.data(), kSurfaceSlots, conceal, error))
        return false;
    return d.runner.Record(pic, d.store.Bindings(), d.record, error);
}

bool Decoder::Put(unsigned surface, const Frame &picture, std::string &error) {
    Impl &d = *m_impl;
    if (surface >= d.slots) { error = "a picture was put into a surface the decoder cannot address"; return false; }
    return d.store.WriteSlot(d.record, surface, picture, error);
}

bool Decoder::Export(unsigned surface, const Nv12Planes &planes, std::string &error) {
    Impl &d = *m_impl;
    if (surface >= d.slots) { error = "a picture was exported from a surface the decoder cannot address"; return false; }
    return d.exporter.Record(d.record, d.store.At(surface), d.widthMbs, d.heightMbs, planes, error);
}

bool Decoder::Read(ID3D11DeviceContext *immediate, unsigned surface, Frame &out, std::string &error) {
    Impl &d = *m_impl;
    if (!immediate) { error = "the readback of a picture needs an immediate context"; return false; }
    if (surface >= d.slots) { error = "a picture was read from a surface the decoder cannot address"; return false; }
    return d.store.ReadSlot(immediate, surface, out, error);
}

} // namespace bc250::h264dec::gpu
