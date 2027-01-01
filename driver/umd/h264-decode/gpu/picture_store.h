/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Every picture the decoder holds, in one buffer on the GPU.
//
// The store has one slot for each surface, and a slot holds the three planes of a picture one after
// another, in the layout of Frame. The passes write the slot of the current picture and the inter pass
// reads the slots of the reference pictures, so a decoded picture is already a reference picture and
// nothing is copied between the two roles. That is the point of the store: a reference picture never
// leaves the GPU, and the decoder never moves a whole picture across the bus to make the buffer of the
// next one.
//
// It is one resource and one unordered access view, not a view for the current picture and a shader
// resource view for the references, because a shader resource view and an unordered access view of one
// resource cannot be bound together. So the shaders read the references through the same unordered
// access view they write, and `gOffCur` of gpu/shaders/dec_constants.hlsli says which slot is theirs.
//
// The table gives a surface's byte offset in the store by its index in the records
// (MbMotion::refSurface), or kRefAbsent when the picture does not reference that surface. It is almost
// constant from picture to picture, because a surface index keeps its slot for as long as the runtime
// holds that surface.
//
// docs/design/h264-compute-decoder.md, "The picture store", says why this shape and not a copy.
#pragma once
#include "../reference/reconstruct.h" // Frame
#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;
struct ID3D11UnorderedAccessView;

namespace bc250::h264dec::gpu {

// "No surface here", in the table and in the conceal offset. The same value as kRefAbsent of
// gpu/shaders/dec_constants.hlsli, which the shaders compare against.
constexpr uint32_t kRefAbsent = 0xFFFFFFFFu;

// "No slot here", in a surface-to-slot map. A slot index, not a byte offset: only the store turns one
// into the other, so no caller computes an address into the store.
constexpr uint32_t kNoSlot = 0xFFFFFFFFu;

// MbMotion::refSurface is a byte and the records use 0xFF for "no surface", so a picture has at most
// 128 reference surfaces. The same number is the size of the table in
// gpu/shaders/dec_constants.hlsli.
constexpr unsigned kSurfaceSlots = 128;

// What the passes need in order to find the pictures. PassRunner does not own any of it, and all of it
// must stay alive until the recorded work has run.
struct StoreBindings {
    ID3D11UnorderedAccessView *store = nullptr; // bufStore, the whole store
    ID3D11ShaderResourceView *table = nullptr;  // bufRefTable, kSurfaceSlots dwords
    uint32_t offCur = 0;                        // byte offset of the slot the passes write
    uint32_t offConceal = kRefAbsent;           // kRefAbsent: the picture has no conceal surface
};

// True when no entry of a surface-to-slot map names `currentSlot`.
//
// A picture that references its own slot would read samples that the passes of the same picture are
// writing, and the result would depend on the order of the groups. No conformant stream does it,
// because clause 8.2.4 builds the reference lists from pictures the decoder has already decoded, but a
// corrupt or hostile stream can ask for it, and the DXVA picture parameters are an application's
// input. It is a pure function so that the refusal is tested without a device.
bool TableIsSafe(const uint32_t *surfaceToSlot, unsigned count, uint32_t currentSlot);

// Checks TableIsSafe against the cases that matter. Returns the number of failures.
unsigned PictureStoreSelfTest();

class PictureStore {
public:
    PictureStore();
    ~PictureStore();
    PictureStore(const PictureStore &) = delete;
    PictureStore &operator=(const PictureStore &) = delete;

    // Makes the store hold `slots` pictures of this size, and the table. It keeps what it has when the
    // three agree with the last call, because the driver's store lives for as long as the decoder and
    // reallocating it would throw away every reference picture. The device is referenced for the
    // lifetime of this object.
    bool Configure(ID3D11Device *device, uint16_t widthMbs, uint16_t heightMbs, unsigned slots,
                   std::string &error);

    unsigned Slots() const;
    uint32_t SlotBytes() const;
    // The byte offset of a slot in the store. kRefAbsent for kNoSlot and for a slot out of range, so
    // that a missing surface stays missing instead of becoming the offset of slot 0.
    uint32_t SlotOffset(uint32_t slot) const;

    // Points the passes at `currentSlot` and writes the table from a surface-to-slot map of `count`
    // entries. `concealSlot` is the slot a concealed macroblock copies, or kNoSlot. It refuses a map
    // that names the current slot (TableIsSafe).
    bool SetPicture(ID3D11DeviceContext *context, uint32_t currentSlot, const uint32_t *surfaceToSlot,
                    unsigned count, uint32_t concealSlot, std::string &error);

    // The views and offsets for PassRunner::Record, as the last SetPicture left them.
    const StoreBindings &Bindings() const;

    // The bindings for a pass that reads one named slot and no reference: the export. It needs no
    // reference table and no conceal slot, so it must not have to set a picture to get an offset.
    StoreBindings At(uint32_t slot) const;

    // Fills a slot with zero. Nothing in the decode needs it, because every macroblock of a picture
    // the passes accept is written. It is there so that a pass which stops covering a macroblock gives
    // a plain wrong value instead of the picture that held the slot before, which would look right.
    void ClearSlot(ID3D11DeviceContext *context, uint32_t slot);

    // Puts a picture into a slot from the CPU, and reads one back. The test needs both, because its
    // reference pictures are Frame objects of the CPU reference and its comparison is against the
    // bytes it reads. The driver's own path needs neither: its pictures arrive as bitstream and leave
    // through the export pass into the surface of the runtime.
    bool WriteSlot(ID3D11DeviceContext *context, uint32_t slot, const Frame &picture,
                   std::string &error);
    bool ReadSlot(ID3D11DeviceContext *context, uint32_t slot, Frame &out, std::string &error);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace bc250::h264dec::gpu
