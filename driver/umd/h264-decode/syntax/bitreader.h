/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The RBSP of one NAL unit and a bounded bit reader over it (ITU-T H.264 clauses 7.3.1, 7.4.1 and 9.1).
//
// The reader never reads outside its bytes. A read past the end returns zero bits and sets the
// error flag, so a damaged slice stops at the next check of the caller instead of at a fault.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vector>

namespace bc250::h264dec {

// Clause 7.4.1: the payload of a NAL unit without its emulation prevention bytes. `nal` starts at the
// NAL unit header (after the start code). The header byte is not part of the result.
struct Rbsp {
    uint8_t nalRefIdc = 0;
    uint8_t nalUnitType = 0;
    std::vector<uint8_t> bytes;
};
bool ExtractRbsp(const uint8_t *nal, size_t size, Rbsp &out);

// Finds the NAL units of an Annex B byte stream (clause B.2). Each element is [offset, size) of one NAL
// unit without its start code and without trailing zero bytes.
struct NalSpan { size_t offset; size_t size; };
std::vector<NalSpan> SplitAnnexB(const uint8_t *data, size_t size);

class BitReader {
public:
    BitReader() = default;
    BitReader(const uint8_t *data, size_t size);

    uint32_t Bits(unsigned n) {
        uint32_t v = 0;
        for (unsigned i = 0; i < n; ++i) v = (v << 1) | Bit();
        return v;
    }
    uint32_t Bit() {
        if (m_pos >= m_bits) { m_error = true; return 0; }
        const uint32_t b = (m_data[m_pos >> 3] >> (7 - (m_pos & 7))) & 1u;
        ++m_pos;
        return b;
    }
    bool Flag() { return Bit() != 0; }
    // Clause 9.1: ue(v). A prefix longer than 31 zero bits is not a valid code and sets the error flag.
    uint32_t Ue() {
        unsigned zeros = 0;
        while (!Bit()) {
            if (m_error || ++zeros > 31) { m_error = true; return 0; }
        }
        if (!zeros) return 0;
        return ((1u << zeros) - 1u) + Bits(zeros);
    }
    // Clause 9.1.1: se(v).
    int32_t Se() {
        const uint32_t k = Ue();
        return (k & 1u) ? static_cast<int32_t>((k + 1) / 2) : -static_cast<int32_t>(k / 2);
    }
    // Clause 9.1: te(v) with the range of the syntax element.
    uint32_t Te(uint32_t range) { return range > 1 ? Ue() : (Bit() ^ 1u); }
    uint32_t Peek(unsigned n) const {
        uint32_t v = 0;
        for (unsigned i = 0; i < n; ++i) {
            const size_t p = m_pos + i;
            const uint32_t b = p < m_bits ? (m_data[p >> 3] >> (7 - (p & 7))) & 1u : 0u;
            v = (v << 1) | b;
        }
        return v;
    }
    void Skip(unsigned n) { if (m_pos + n > m_bits) { m_error = true; m_pos = m_bits; } else m_pos += n; }
    // Updates the reader cursor from an external byte-oriented entropy engine.
    void SyncFrom(size_t pos, bool err) {
        if (err || pos > m_bits) {
            m_error = true;
            m_pos = m_bits;
        } else {
            m_pos = pos;
        }
    }
    bool ByteAligned() const { return (m_pos & 7) == 0; }
    void AlignToByte() { m_pos = (m_pos + 7) & ~size_t(7); if (m_pos > m_bits) { m_pos = m_bits; } }
    size_t Position() const { return m_pos; }
    size_t SizeBits() const { return m_bits; }
    size_t BitsLeft() const { return m_pos < m_bits ? m_bits - m_pos : 0; }
    const uint8_t *Data() const { return m_data; }
    bool Error() const { return m_error; }
    // Clause 7.2: more_rbsp_data(). True while there is data before the rbsp_stop_one_bit.
    bool MoreRbspData() const { return m_pos < m_rbspEndBit; }
    // Number of bytes inspected during the backward RBSP stop-bit scan.
    size_t RbspTailScanBytes() const { return m_rbspTailScanBytes; }

private:
    const uint8_t *m_data = nullptr;
    size_t m_bits = 0;
    size_t m_pos = 0;
    size_t m_rbspEndBit = 0;
    size_t m_rbspTailScanBytes = 0;
    bool m_error = false;
};

} // namespace bc250::h264dec
