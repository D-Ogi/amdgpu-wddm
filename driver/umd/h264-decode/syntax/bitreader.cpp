// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bitreader.h"

namespace bc250::h264dec {

bool ExtractRbsp(const uint8_t *nal, size_t size, Rbsp &out) {
    out.bytes.clear();
    if (!nal || size < 1) return false;
    // Clause 7.3.1: forbidden_zero_bit, nal_ref_idc, nal_unit_type.
    if (nal[0] & 0x80) return false;
    out.nalRefIdc = static_cast<uint8_t>((nal[0] >> 5) & 3);
    out.nalUnitType = static_cast<uint8_t>(nal[0] & 31);
    size_t header = 1;
    // Clause 7.3.1: types 14, 20 and 21 carry a header extension. This decoder decodes none of them, and the
    // caller refuses them by type, so the extension bytes need no parse here.
    const size_t payload = size - header;
    out.bytes.resize(payload);
    uint8_t *dst = out.bytes.data();
    const uint8_t *src = nal + header;
    const uint8_t *const end = nal + size;
    unsigned zeros = 0;
    while (src < end) {
        const uint8_t b = *src++;
        if (zeros >= 2 && b == 0x03) {
            zeros = 0;
            continue; // emulation_prevention_three_byte
        }
        *dst++ = b;
        zeros = b == 0 ? zeros + 1 : 0;
    }
    out.bytes.resize(static_cast<size_t>(dst - out.bytes.data()));
    return true;
}

std::vector<NalSpan> SplitAnnexB(const uint8_t *data, size_t size) {
    std::vector<NalSpan> out;
    if (!data || size < 3) return out;
    size_t i = 0;
    auto startCodeAt = [&](size_t p) { return p + 2 < size && data[p] == 0 && data[p + 1] == 0 && data[p + 2] == 1; };
    while (i < size && !startCodeAt(i)) ++i;
    while (i < size) {
        i += 3;
        const size_t begin = i;
        while (i < size && !startCodeAt(i)) ++i;
        size_t end = i;
        while (end > begin && data[end - 1] == 0) --end; // trailing_zero_8bits and the zero_byte of the next code
        if (end > begin) out.push_back({begin, end - begin});
    }
    return out;
}

BitReader::BitReader(const uint8_t *data, size_t size) {
    if ((!data && size > 0) || size > SIZE_MAX / 8u) {
        m_error = true;
        return;
    }
    m_data = data;
    m_bits = size * 8u;
    // Precompute the position of the trailing rbsp_stop_one_bit once so MoreRbspData() is O(1)
    // even when a slice carries a long tail of trailing zero bytes.
    size_t endByte = size;
    while (endByte > 0) {
        ++m_rbspTailScanBytes;
        const uint8_t b = m_data[--endByte];
        if (b != 0) {
            unsigned trailingZeros = 0;
            while (((b >> trailingZeros) & 1u) == 0u) ++trailingZeros;
            m_rbspEndBit = endByte * 8u + (7u - trailingZeros);
            return;
        }
    }
}

} // namespace bc250::h264dec
