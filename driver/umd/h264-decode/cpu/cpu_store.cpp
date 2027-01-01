/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "cpu_store.h"
#include <malloc.h>
#include <string.h>
#include <utility>

namespace bc250::h264dec::cpu {

namespace {

size_t AlignUp64(size_t n) { return (n + 63u) & ~size_t(63u); }

} // namespace

CpuPicture::~CpuPicture() { Release(); }

CpuPicture::CpuPicture(CpuPicture &&other) noexcept
    : m_raw(other.m_raw), m_rawBytes(other.m_rawBytes),
      m_widthMbs(other.m_widthMbs), m_heightMbs(other.m_heightMbs),
      m_widthY(other.m_widthY), m_heightY(other.m_heightY), m_strideY(other.m_strideY),
      m_widthC(other.m_widthC), m_heightC(other.m_heightC), m_strideC(other.m_strideC),
      m_y(other.m_y), m_cb(other.m_cb), m_cr(other.m_cr) {
    other.m_raw = nullptr;
    other.m_rawBytes = 0;
    other.m_widthMbs = 0;
    other.m_heightMbs = 0;
    other.m_widthY = 0;
    other.m_heightY = 0;
    other.m_strideY = 0;
    other.m_widthC = 0;
    other.m_heightC = 0;
    other.m_strideC = 0;
    other.m_y = nullptr;
    other.m_cb = nullptr;
    other.m_cr = nullptr;
}

CpuPicture &CpuPicture::operator=(CpuPicture &&other) noexcept {
    if (this == &other) return *this;
    Release();
    m_raw = other.m_raw;
    m_rawBytes = other.m_rawBytes;
    m_widthMbs = other.m_widthMbs;
    m_heightMbs = other.m_heightMbs;
    m_widthY = other.m_widthY;
    m_heightY = other.m_heightY;
    m_strideY = other.m_strideY;
    m_widthC = other.m_widthC;
    m_heightC = other.m_heightC;
    m_strideC = other.m_strideC;
    m_y = other.m_y;
    m_cb = other.m_cb;
    m_cr = other.m_cr;
    other.m_raw = nullptr;
    other.m_rawBytes = 0;
    other.m_widthMbs = 0;
    other.m_heightMbs = 0;
    other.m_widthY = 0;
    other.m_heightY = 0;
    other.m_strideY = 0;
    other.m_widthC = 0;
    other.m_heightC = 0;
    other.m_strideC = 0;
    other.m_y = nullptr;
    other.m_cb = nullptr;
    other.m_cr = nullptr;
    return *this;
}

void CpuPicture::Release() {
    if (m_raw) {
        _aligned_free(m_raw);
        m_raw = nullptr;
    }
    m_rawBytes = 0;
    m_widthMbs = 0;
    m_heightMbs = 0;
    m_widthY = 0;
    m_heightY = 0;
    m_strideY = 0;
    m_widthC = 0;
    m_heightC = 0;
    m_strideC = 0;
    m_y = nullptr;
    m_cb = nullptr;
    m_cr = nullptr;
}

bool CpuPicture::Allocate(uint16_t widthMbs, uint16_t heightMbs) {
    if (!widthMbs || !heightMbs || uint64_t(widthMbs) * heightMbs > 36864u) return false;
    if (m_raw && m_widthMbs == widthMbs && m_heightMbs == heightMbs) return true;

    const int wY = int(widthMbs) * 16;
    const int hY = int(heightMbs) * 16;
    const int wC = int(widthMbs) * 8;
    const int hC = int(heightMbs) * 8;
    const int sY = ComputeSafeStride(wY + kPadLeftY + kPadRightY);
    const int sC = ComputeSafeStride(wC + kPadLeftC + kPadRightC);

    const size_t yPlaneBytes = AlignUp64(size_t(sY) * size_t(hY + kPadTopY + kPadBottomY));
    const size_t cPlaneBytes = AlignUp64(size_t(sC) * size_t(hC + kPadTopC + kPadBottomC));
    // Add 64-byte guard between planes so Cb/Cr bases do not alias Y in L1D.
    const size_t cbOff = yPlaneBytes + ((yPlaneBytes & 1023u) == 0u ? 64u : 0u);
    const size_t crOff = cbOff + cPlaneBytes + ((cPlaneBytes & 1023u) == 0u ? 64u : 0u);
    const size_t totalBytes = crOff + cPlaneBytes + 64u;

    uint8_t *raw = static_cast<uint8_t *>(_aligned_malloc(totalBytes, 64));
    if (!raw) return false;

    Release();
    m_raw = raw;
    m_rawBytes = totalBytes;
    m_widthMbs = widthMbs;
    m_heightMbs = heightMbs;
    m_widthY = wY;
    m_heightY = hY;
    m_strideY = sY;
    m_widthC = wC;
    m_heightC = hC;
    m_strideC = sC;
    m_y = raw + size_t(kPadTopY) * size_t(sY) + size_t(kPadLeftY);
    m_cb = raw + cbOff + size_t(kPadTopC) * size_t(sC) + size_t(kPadLeftC);
    m_cr = raw + crOff + size_t(kPadTopC) * size_t(sC) + size_t(kPadLeftC);
    return true;
}

void CpuPicture::PadLeftRightY(int yStart, int yEnd) {
    if (!m_y) return;
    if (yStart < 0) yStart = 0;
    if (yEnd > m_heightY) yEnd = m_heightY;
    for (int y = yStart; y < yEnd; ++y) {
        uint8_t *row = m_y + ptrdiff_t(y) * m_strideY;
        memset(row - kPadLeftY, row[0], size_t(kPadLeftY));
        memset(row + m_widthY, row[m_widthY - 1], size_t(kPadRightY));
    }
}

void CpuPicture::PadLeftRightC(int yStart, int yEnd) {
    if (!m_cb || !m_cr) return;
    if (yStart < 0) yStart = 0;
    if (yEnd > m_heightC) yEnd = m_heightC;
    for (int y = yStart; y < yEnd; ++y) {
        uint8_t *rcb = m_cb + ptrdiff_t(y) * m_strideC;
        memset(rcb - kPadLeftC, rcb[0], size_t(kPadLeftC));
        memset(rcb + m_widthC, rcb[m_widthC - 1], size_t(kPadRightC));
        uint8_t *rcr = m_cr + ptrdiff_t(y) * m_strideC;
        memset(rcr - kPadLeftC, rcr[0], size_t(kPadLeftC));
        memset(rcr + m_widthC, rcr[m_widthC - 1], size_t(kPadRightC));
    }
}

void CpuPicture::PadLeftRightMbRow(int mby) {
    PadLeftRightY(mby * 16, (mby + 1) * 16);
    PadLeftRightC(mby * 8, (mby + 1) * 8);
}

void CpuPicture::PadTop() {
    if (!m_raw) return;
    const size_t fullY = size_t(m_widthY + kPadLeftY + kPadRightY);
    const uint8_t *srcY = m_y - kPadLeftY;
    for (int r = 1; r <= kPadTopY; ++r)
        memcpy(m_y - ptrdiff_t(r) * m_strideY - kPadLeftY, srcY, fullY);

    const size_t fullC = size_t(m_widthC + kPadLeftC + kPadRightC);
    const uint8_t *srcCb = m_cb - kPadLeftC;
    const uint8_t *srcCr = m_cr - kPadLeftC;
    for (int r = 1; r <= kPadTopC; ++r) {
        memcpy(m_cb - ptrdiff_t(r) * m_strideC - kPadLeftC, srcCb, fullC);
        memcpy(m_cr - ptrdiff_t(r) * m_strideC - kPadLeftC, srcCr, fullC);
    }
}

void CpuPicture::PadBottom() {
    if (!m_raw) return;
    const size_t fullY = size_t(m_widthY + kPadLeftY + kPadRightY);
    const uint8_t *srcY = m_y + ptrdiff_t(m_heightY - 1) * m_strideY - kPadLeftY;
    for (int r = 0; r < kPadBottomY; ++r)
        memcpy(m_y + ptrdiff_t(m_heightY + r) * m_strideY - kPadLeftY, srcY, fullY);

    const size_t fullC = size_t(m_widthC + kPadLeftC + kPadRightC);
    const uint8_t *srcCb = m_cb + ptrdiff_t(m_heightC - 1) * m_strideC - kPadLeftC;
    const uint8_t *srcCr = m_cr + ptrdiff_t(m_heightC - 1) * m_strideC - kPadLeftC;
    for (int r = 0; r < kPadBottomC; ++r) {
        memcpy(m_cb + ptrdiff_t(m_heightC + r) * m_strideC - kPadLeftC, srcCb, fullC);
        memcpy(m_cr + ptrdiff_t(m_heightC + r) * m_strideC - kPadLeftC, srcCr, fullC);
    }
}

void CpuPicture::PadAll() {
    PadLeftRightY(0, m_heightY);
    PadLeftRightC(0, m_heightC);
    PadTop();
    PadBottom();
}

void CpuPicture::FillMidGrey() {
    if (m_raw && m_rawBytes) memset(m_raw, 128, m_rawBytes);
}

bool CpuPicture::ImportFromFrame(const Frame &src) {
    if ((src.width & 15u) || (src.height & 15u) || !src.width || !src.height) return false;
    const uint64_t wMbs64 = uint64_t(src.width) / 16u;
    const uint64_t hMbs64 = uint64_t(src.height) / 16u;
    if (wMbs64 > 0xFFFFu || hMbs64 > 0xFFFFu || wMbs64 * hMbs64 > 36864u) return false;
    const uint64_t needY = uint64_t(src.width) * uint64_t(src.height);
    const uint64_t needC = uint64_t(src.width / 2u) * uint64_t(src.height / 2u);
    if (src.y.size() < needY || src.cb.size() < needC || src.cr.size() < needC) return false;
    const uint16_t wMbs = static_cast<uint16_t>(wMbs64);
    const uint16_t hMbs = static_cast<uint16_t>(hMbs64);
    if (!Allocate(wMbs, hMbs)) return false;
    for (int y = 0; y < m_heightY; ++y)
        memcpy(m_y + ptrdiff_t(y) * m_strideY, src.y.data() + size_t(y) * size_t(m_widthY), size_t(m_widthY));
    for (int y = 0; y < m_heightC; ++y) {
        memcpy(m_cb + ptrdiff_t(y) * m_strideC, src.cb.data() + size_t(y) * size_t(m_widthC), size_t(m_widthC));
        memcpy(m_cr + ptrdiff_t(y) * m_strideC, src.cr.data() + size_t(y) * size_t(m_widthC), size_t(m_widthC));
    }
    PadAll();
    return true;
}

void CpuPicture::ExportToFrame(Frame &dst) const {
    if (!m_raw) {
        dst = Frame{};
        return;
    }
    dst.Allocate(m_widthMbs, m_heightMbs);
    for (int y = 0; y < m_heightY; ++y)
        memcpy(dst.y.data() + size_t(y) * size_t(m_widthY), m_y + ptrdiff_t(y) * m_strideY, size_t(m_widthY));
    for (int y = 0; y < m_heightC; ++y) {
        memcpy(dst.cb.data() + size_t(y) * size_t(m_widthC), m_cb + ptrdiff_t(y) * m_strideC, size_t(m_widthC));
        memcpy(dst.cr.data() + size_t(y) * size_t(m_widthC), m_cr + ptrdiff_t(y) * m_strideC, size_t(m_widthC));
    }
}

bool CpuPictureStore::Configure(uint16_t widthMbs, uint16_t heightMbs) {
    if (!widthMbs || !heightMbs || uint64_t(widthMbs) * heightMbs > 36864u) return false;
    if (m_widthMbs == widthMbs && m_heightMbs == heightMbs) return true;
    Clear();
    m_widthMbs = widthMbs;
    m_heightMbs = heightMbs;
    return true;
}

void CpuPictureStore::Clear() {
    for (auto &s : m_slots) s.reset();
    m_staging.reset();
    m_widthMbs = 0;
    m_heightMbs = 0;
}

const CpuPicture *CpuPictureStore::Slot(unsigned index) const {
    if (index >= kMaxSlots) return nullptr;
    return m_slots[index].get();
}

CpuPicture *CpuPictureStore::AcquireSlot(unsigned index) {
    if (index >= kMaxSlots || !m_widthMbs || !m_heightMbs) return nullptr;
    if (!m_slots[index]) {
        auto pic = std::make_unique<CpuPicture>();
        if (!pic->Allocate(m_widthMbs, m_heightMbs)) return nullptr;
        m_slots[index] = std::move(pic);
    } else if (m_slots[index]->WidthMbs() != m_widthMbs || m_slots[index]->HeightMbs() != m_heightMbs) {
        if (!m_slots[index]->Allocate(m_widthMbs, m_heightMbs)) return nullptr;
    }
    return m_slots[index].get();
}

CpuPicture *CpuPictureStore::Staging() {
    if (!m_widthMbs || !m_heightMbs) return nullptr;
    if (!m_staging) {
        auto pic = std::make_unique<CpuPicture>();
        if (!pic->Allocate(m_widthMbs, m_heightMbs)) return nullptr;
        m_staging = std::move(pic);
    } else if (m_staging->WidthMbs() != m_widthMbs || m_staging->HeightMbs() != m_heightMbs) {
        if (!m_staging->Allocate(m_widthMbs, m_heightMbs)) return nullptr;
    }
    return m_staging.get();
}

bool CpuPictureStore::CommitStagingToSlot(unsigned index) {
    if (index >= kMaxSlots || !m_staging || !m_staging->Valid()) return false;
    std::swap(m_slots[index], m_staging);
    return true;
}

void CpuPictureStore::FillRefTable(const CpuPicture *out[kMaxSlots]) const {
    for (unsigned i = 0; i < kMaxSlots; ++i) out[i] = m_slots[i].get();
}

} // namespace bc250::h264dec::cpu
