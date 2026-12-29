// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "picture_store.h"
#include "raw_buffer.h"
#include <cstring>
#include <vector>

namespace bc250::h264dec::gpu {
namespace {

// A slot starts at a multiple of this, so that every plane address the shaders compute is a multiple
// of four, which a byte address buffer store needs.
constexpr uint32_t kSlotAlign = 256u;

// The largest buffer a Direct3D 11 device must accept is
// min(max(128, 0.25 * dedicated video memory), 2048) megabytes (the resource limits of the Direct3D 11
// documentation). So 2048 MB is refused here and anything above 128 MB is a size only a measurement on
// the target can confirm. A full reference list of large pictures reaches that range: 17 slots of a
// 4096 by 2304 picture are about 240 MB.
constexpr uint64_t kMaxStoreBytes = 2048ull * 1024ull * 1024ull;

uint32_t RoundUpTo(uint32_t n, uint32_t to) { return (n + to - 1u) / to * to; }

} // namespace

bool TableIsSafe(const uint32_t *surfaceToSlot, unsigned count, uint32_t currentSlot) {
    if (!surfaceToSlot) return true;
    for (unsigned i = 0; i < count; ++i) {
        if (surfaceToSlot[i] != kNoSlot && surfaceToSlot[i] == currentSlot) return false;
    }
    return true;
}

unsigned PictureStoreSelfTest() {
    unsigned failures = 0;
    const auto check = [&failures](bool ok) {
        if (!ok) ++failures;
    };
    const uint32_t none[4] = {kNoSlot, kNoSlot, kNoSlot, kNoSlot};
    const uint32_t refs[4] = {1u, kNoSlot, 3u, kNoSlot};
    check(TableIsSafe(none, 4, 0u));
    check(TableIsSafe(refs, 4, 0u));
    check(TableIsSafe(refs, 4, 2u));
    // The current slot in the map is the case this refuses, in the first entry and in a later one.
    check(!TableIsSafe(refs, 4, 1u));
    check(!TableIsSafe(refs, 4, 3u));
    // kNoSlot as the current slot must not match the empty entries, which carry the same value.
    check(TableIsSafe(none, 4, kNoSlot));
    // `count` bounds the search: a self reference past it is not seen, so a caller that passes a
    // shorter count than its map gets no promise about the rest of it.
    check(TableIsSafe(refs, 2, 3u));
    return failures;
}

struct PictureStore::Impl {
    ID3D11Device *device = nullptr;
    ID3D11Buffer *store = nullptr;
    ID3D11UnorderedAccessView *storeUav = nullptr;
    ID3D11Buffer *table = nullptr;
    ID3D11ShaderResourceView *tableSrv = nullptr;
    ID3D11Buffer *staging = nullptr;
    StoreBindings bindings;

    uint16_t widthMbs = 0, heightMbs = 0;
    unsigned slots = 0;
    uint32_t lumaBytes = 0, chromaBytes = 0, slotBytes = 0;

    ~Impl() {
        ReleaseCom(staging);
        ReleaseCom(tableSrv);
        ReleaseCom(table);
        ReleaseCom(storeUav);
        ReleaseCom(store);
        ReleaseCom(device);
    }

    // Releases everything of one configuration, the table included: the table belongs to the device
    // it was made on, so a store that changes device must not keep it.
    void ResetStore() {
        ReleaseCom(staging);
        ReleaseCom(tableSrv);
        ReleaseCom(table);
        ReleaseCom(storeUav);
        ReleaseCom(store);
        bindings = StoreBindings{};
        widthMbs = heightMbs = 0;
        slots = 0;
        lumaBytes = chromaBytes = slotBytes = 0;
    }

    // Writes bytes into a region of a buffer. The pitch arguments are ignored for a buffer, and the
    // box is in bytes.
    static void WriteRegion(ID3D11DeviceContext *context, ID3D11Buffer *buffer, uint32_t at,
                            const void *data, uint32_t bytes) {
        D3D11_BOX box = {};
        box.left = at;
        box.right = at + bytes;
        box.bottom = 1;
        box.back = 1;
        context->UpdateSubresource(buffer, 0, &box, data, bytes, 0);
    }
};

PictureStore::PictureStore() : m_impl(new Impl) {}
PictureStore::~PictureStore() = default;

unsigned PictureStore::Slots() const { return m_impl->slots; }
uint32_t PictureStore::SlotBytes() const { return m_impl->slotBytes; }

uint32_t PictureStore::SlotOffset(uint32_t slot) const {
    const Impl &d = *m_impl;
    if (slot == kNoSlot || slot >= d.slots) return kRefAbsent;
    return slot * d.slotBytes;
}

const StoreBindings &PictureStore::Bindings() const { return m_impl->bindings; }

StoreBindings PictureStore::At(uint32_t slot) const {
    StoreBindings b = m_impl->bindings;
    b.offCur = SlotOffset(slot);
    b.offConceal = kRefAbsent;
    return b;
}

bool PictureStore::Configure(ID3D11Device *device, uint16_t widthMbs, uint16_t heightMbs, unsigned slots,
                             std::string &error) {
    Impl &d = *m_impl;
    if (!device || !widthMbs || !heightMbs || !slots) {
        error = "the store needs a device, a picture size and at least one slot";
        return false;
    }
    if (d.device != device) {
        ReleaseCom(d.device);
        d.device = device;
        d.device->AddRef();
        d.ResetStore();
    }
    if (d.widthMbs == widthMbs && d.heightMbs == heightMbs && d.slots == slots) return true;

    const uint32_t lumaBytes = uint32_t(widthMbs) * 16u * uint32_t(heightMbs) * 16u;
    const uint32_t chromaBytes = uint32_t(widthMbs) * 8u * uint32_t(heightMbs) * 8u;
    const uint32_t slotBytes = RoundUpTo(lumaBytes + 2u * chromaBytes, kSlotAlign);
    const uint64_t total = uint64_t(slotBytes) * uint64_t(slots);
    if (total > kMaxStoreBytes) {
        error = "the picture store would be larger than a Direct3D 11 buffer may be";
        return false;
    }

    d.ResetStore();
    HRESULT hr = MakeRawBuffer(d.device, uint32_t(total), nullptr, true, &d.store, nullptr, &d.storeUav);
    if (FAILED(hr)) { error = "the picture store buffer could not be created"; return false; }

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = slotBytes;
    bd.Usage = D3D11_USAGE_STAGING;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = d.device->CreateBuffer(&bd, nullptr, &d.staging);
    if (FAILED(hr)) { error = "the readback buffer of the picture store could not be created"; return false; }

    const std::vector<uint32_t> absent(kSurfaceSlots, kRefAbsent);
    hr = MakeRawBuffer(d.device, uint32_t(absent.size() * 4u), absent.data(), false, &d.table,
                       &d.tableSrv, nullptr);
    if (FAILED(hr)) { error = "the reference table could not be created"; return false; }

    d.widthMbs = widthMbs;
    d.heightMbs = heightMbs;
    d.slots = slots;
    d.lumaBytes = lumaBytes;
    d.chromaBytes = chromaBytes;
    d.slotBytes = slotBytes;
    d.bindings.store = d.storeUav;
    d.bindings.table = d.tableSrv;
    return true;
}

bool PictureStore::SetPicture(ID3D11DeviceContext *context, uint32_t currentSlot,
                              const uint32_t *surfaceToSlot, unsigned count, uint32_t concealSlot,
                              std::string &error) {
    Impl &d = *m_impl;
    if (!d.store) { error = "the picture store is not configured"; return false; }
    const uint32_t offCur = SlotOffset(currentSlot);
    if (offCur == kRefAbsent) { error = "the current picture has no slot in the store"; return false; }
    if (!TableIsSafe(surfaceToSlot, count, currentSlot)) {
        error = "a reference of the picture is the picture itself, which the passes cannot read";
        return false;
    }

    std::vector<uint32_t> offsets(kSurfaceSlots, kRefAbsent);
    for (unsigned s = 0; s < count && s < kSurfaceSlots; ++s) offsets[s] = SlotOffset(surfaceToSlot[s]);
    Impl::WriteRegion(context, d.table, 0, offsets.data(), uint32_t(offsets.size() * 4u));

    d.bindings.offCur = offCur;
    d.bindings.offConceal = SlotOffset(concealSlot);
    return true;
}

void PictureStore::ClearSlot(ID3D11DeviceContext *context, uint32_t slot) {
    Impl &d = *m_impl;
    const uint32_t at = SlotOffset(slot);
    if (at == kRefAbsent) return;
    const std::vector<uint8_t> zero(d.slotBytes, 0);
    Impl::WriteRegion(context, d.store, at, zero.data(), d.slotBytes);
}

bool PictureStore::WriteSlot(ID3D11DeviceContext *context, uint32_t slot, const Frame &picture,
                             std::string &error) {
    Impl &d = *m_impl;
    const uint32_t at = SlotOffset(slot);
    if (at == kRefAbsent) { error = "a picture was written to a slot the store does not have"; return false; }
    if (picture.y.size() != d.lumaBytes || picture.cb.size() != d.chromaBytes ||
        picture.cr.size() != d.chromaBytes) {
        error = "a picture of another size was written to the store";
        return false;
    }
    Impl::WriteRegion(context, d.store, at, picture.y.data(), d.lumaBytes);
    Impl::WriteRegion(context, d.store, at + d.lumaBytes, picture.cb.data(), d.chromaBytes);
    Impl::WriteRegion(context, d.store, at + d.lumaBytes + d.chromaBytes, picture.cr.data(), d.chromaBytes);
    return true;
}

bool PictureStore::ReadSlot(ID3D11DeviceContext *context, uint32_t slot, Frame &out,
                            std::string &error) {
    Impl &d = *m_impl;
    const uint32_t at = SlotOffset(slot);
    if (at == kRefAbsent) { error = "a picture was read from a slot the store does not have"; return false; }
    D3D11_BOX box = {};
    box.left = at;
    box.right = at + d.slotBytes;
    box.bottom = 1;
    box.back = 1;
    context->CopySubresourceRegion(d.staging, 0, 0, 0, 0, d.store, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(context->Map(d.staging, 0, D3D11_MAP_READ, 0, &m))) {
        error = "Map of the readback buffer of the picture store failed";
        return false;
    }
    out.Allocate(d.widthMbs, d.heightMbs);
    const uint8_t *src = static_cast<const uint8_t *>(m.pData);
    std::memcpy(out.y.data(), src, d.lumaBytes);
    std::memcpy(out.cb.data(), src + d.lumaBytes, d.chromaBytes);
    std::memcpy(out.cr.data(), src + d.lumaBytes + d.chromaBytes, d.chromaBytes);
    context->Unmap(d.staging, 0);
    return true;
}

} // namespace bc250::h264dec::gpu
