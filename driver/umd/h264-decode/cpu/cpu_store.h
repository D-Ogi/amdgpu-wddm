/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Planar 8-bit 4:2:0 CPU picture buffer and DPB store with edge-replicated border padding
// and L1D set-aliasing-safe strides.
#pragma once
#include "../reference/reconstruct.h"
#include <stddef.h>
#include <stdint.h>
#include <memory>

namespace bc250::h264dec::cpu {

constexpr unsigned kMaxSlots = 128;

// Border padding in samples around the active picture area.
// Wide enough for clamped 6-tap luma MC ([-2..+19]) and 32-byte SIMD loads without per-pixel bounds checks.
constexpr int kPadLeftY = 32;
constexpr int kPadRightY = 32;
constexpr int kPadTopY = 24;
constexpr int kPadBottomY = 24;

constexpr int kPadLeftC = 16;
constexpr int kPadRightC = 16;
constexpr int kPadTopC = 16;
constexpr int kPadBottomC = 16;

// Computes a 64-byte aligned stride that avoids multiples of 1024 bytes to prevent 8-way L1D set aliasing.
inline int ComputeSafeStride(int minBytes) {
    const int aligned = (minBytes + 63) & ~63;
    return (aligned & 1023) == 0 ? aligned + 64 : aligned;
}

class CpuPicture {
public:
    CpuPicture() = default;
    ~CpuPicture();
    CpuPicture(const CpuPicture &) = delete;
    CpuPicture &operator=(const CpuPicture &) = delete;
    CpuPicture(CpuPicture &&other) noexcept;
    CpuPicture &operator=(CpuPicture &&other) noexcept;

    bool Allocate(uint16_t widthMbs, uint16_t heightMbs);
    void Release();

    bool Valid() const { return m_raw != nullptr; }
    uint16_t WidthMbs() const { return m_widthMbs; }
    uint16_t HeightMbs() const { return m_heightMbs; }
    int WidthY() const { return m_widthY; }
    int HeightY() const { return m_heightY; }
    int StrideY() const { return m_strideY; }
    int WidthC() const { return m_widthC; }
    int HeightC() const { return m_heightC; }
    int StrideC() const { return m_strideC; }

    uint8_t *Y() { return m_y; }
    uint8_t *Cb() { return m_cb; }
    uint8_t *Cr() { return m_cr; }
    const uint8_t *Y() const { return m_y; }
    const uint8_t *Cb() const { return m_cb; }
    const uint8_t *Cr() const { return m_cr; }

    void PadLeftRightY(int yStart, int yEnd);
    void PadLeftRightC(int yStart, int yEnd);
    void PadLeftRightMbRow(int mby);
    void PadTop();
    void PadBottom();
    void PadAll();

    void FillMidGrey();
    bool ImportFromFrame(const Frame &src);
    void ExportToFrame(Frame &dst) const;

private:
    uint8_t *m_raw = nullptr;
    size_t m_rawBytes = 0;
    uint16_t m_widthMbs = 0;
    uint16_t m_heightMbs = 0;
    int m_widthY = 0;
    int m_heightY = 0;
    int m_strideY = 0;
    int m_widthC = 0;
    int m_heightC = 0;
    int m_strideC = 0;
    uint8_t *m_y = nullptr;
    uint8_t *m_cb = nullptr;
    uint8_t *m_cr = nullptr;
};

class CpuPictureStore {
public:
    CpuPictureStore() = default;
    ~CpuPictureStore() = default;
    CpuPictureStore(const CpuPictureStore &) = delete;
    CpuPictureStore &operator=(const CpuPictureStore &) = delete;

    bool Configure(uint16_t widthMbs, uint16_t heightMbs);
    void Clear();

    uint16_t WidthMbs() const { return m_widthMbs; }
    uint16_t HeightMbs() const { return m_heightMbs; }

    const CpuPicture *Slot(unsigned index) const;
    CpuPicture *AcquireSlot(unsigned index);
    CpuPicture *Staging();

    // Publishes the staging picture into `index` in O(1) via buffer swap (old slot becomes next staging).
    bool CommitStagingToSlot(unsigned index);

    // Populates a 128-entry reference pointer table for RowReconstructor::BeginPicture.
    void FillRefTable(const CpuPicture *out[kMaxSlots]) const;

private:
    uint16_t m_widthMbs = 0;
    uint16_t m_heightMbs = 0;
    std::unique_ptr<CpuPicture> m_slots[kMaxSlots];
    std::unique_ptr<CpuPicture> m_staging;
};

} // namespace bc250::h264dec::cpu
