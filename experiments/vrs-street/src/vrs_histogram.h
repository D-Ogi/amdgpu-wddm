/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>

namespace nagi::vrs {
struct TileCounts {
    uint64_t full = 0;
    uint64_t coarse = 0;
};

// Only the two codes emitted by ExpandDetail are valid. A requested rate
// does not prove that the GPU used it for a fragment.
inline std::optional<TileCounts> CountTiles(const uint8_t* src, size_t bytes,
        size_t pitch, uint32_t cols, uint32_t rows, uint8_t coarseCode) {
    if (!src || !cols || !rows || !coarseCode || pitch < cols || bytes < cols ||
        (bytes - cols) / pitch < rows - 1) return std::nullopt;
    TileCounts counts;
    for (size_t y = 0; y < rows; ++y) {
        const auto* row = src + y * pitch;
        for (size_t x = 0; x < cols; ++x) {
            if (row[x] == 0) ++counts.full;
            else if (row[x] == coarseCode) ++counts.coarse;
            else return std::nullopt;
        }
    }
    return counts;
}
} // namespace nagi::vrs
