/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace nagi::vrs {

enum class StreetPass { Off, Map1x1, On };
using PassOrder = std::array<StreetPass, 2>;

constexpr std::optional<PassOrder> ParseOrder(std::string_view text) {
    using P = StreetPass;
    if (text == "off,on")  return PassOrder{P::Off, P::On};
    if (text == "on,off")  return PassOrder{P::On, P::Off};
    if (text == "off,1x1") return PassOrder{P::Off, P::Map1x1};
    if (text == "1x1,off") return PassOrder{P::Map1x1, P::Off};
    if (text == "1x1,on")  return PassOrder{P::Map1x1, P::On};
    if (text == "on,1x1")  return PassOrder{P::On, P::Map1x1};
    return std::nullopt;
}

// The two passes use the same fixed scene frames. Only the diagnostic pass
// reads the map and the shader observations back to the CPU.
enum class Use { Unsupported, NotBound, FullRateOnly, Unverified, Active, Cancelled };
enum class Execution { Unknown, Hardware, Software };

struct Evidence {
    bool cancelled = false;
    bool supported = false;
    bool mapBound = false;
    bool complete = false;
    uint64_t tiles = 0;
    uint64_t coarseTiles = 0;
    // Count only fragments that report a coarse rate in a matching coarse tile.
    uint64_t matchedCoarse = 0;
    uint64_t unexpectedCoarse = 0;
    // Independent backend evidence. Do not infer this from rate support or FPS.
    Execution execution = Execution::Unknown;
};

// Compare paired display frames before the HUD. Both buffers must use the
// same 8-bit RGBA or BGRA format. Ignore alpha and row padding.
struct ImageError {
    uint32_t lastFrame = 0;
    uint32_t imageWidth = 0;
    uint32_t imageHeight = 0;
    uint32_t worstFrame = 0;
    int peak = 0;
    uint32_t peakFrame = 0;
    uint32_t count = 0;
    double mean = 0;
    double worst = 0;

    bool Add(uint32_t offFrame, uint32_t onFrame, const uint8_t* off, size_t offBytes,
             size_t offPitch, const uint8_t* on, size_t onBytes, size_t onPitch,
             uint32_t width, uint32_t height) {
        if (!width || !height || !off || !on || offFrame != onFrame ||
            (count && (offFrame <= lastFrame || width != imageWidth || height != imageHeight))) return false;
        const uint64_t row = uint64_t(width) * 4;
        if (offPitch < row || onPitch < row || offBytes < row || onBytes < row ||
            (offBytes - row) / offPitch < height - 1 ||
            (onBytes - row) / onPitch < height - 1) return false;
        // A small but bright highlight can disappear in a whole-frame mean.
        if (!count) peakFrame = offFrame;
        double total = 0;
        for (size_t y = 0; y < height; ++y) {
            const auto* a = off + y * offPitch;
            const auto* b = on + y * onPitch;
            uint64_t error = 0;
            for (size_t x = 0; x < row; x += 4)
                for (size_t c = 0; c < 3; ++c) {
                    const int delta = std::abs(int(a[x+c]) - int(b[x+c]));
                    error += delta;
                    if (delta > peak) {
                        peak = delta;
                        peakFrame = offFrame;
                    }
                }
            total += double(error);
        }
        const double value = total / (double(width) * height * 3);
        lastFrame = offFrame;
        imageWidth = width;
        imageHeight = height;
        if (!count || value > worst) {
            worst = value;
            worstFrame = offFrame;
        }
        ++count;
        mean += (value - mean) / count;
        return true;
    }
};

struct Result {
    Use use;
    Execution execution;
    std::optional<double> fpsChangePercent;
};

inline Result Compare(const Evidence& e, double offFps, double onFps) {
    constexpr Execution unknown = Execution::Unknown;
    if (e.cancelled) return {Use::Cancelled, unknown, {}};
    if (!e.supported) return {Use::Unsupported, unknown, {}};
    if (!e.mapBound) return {Use::NotBound, unknown, {}};
    if (!e.complete || !e.tiles || e.coarseTiles > e.tiles || e.unexpectedCoarse)
        return {Use::Unverified, unknown, {}};
    if (!e.coarseTiles)
        return {e.matchedCoarse ? Use::Unverified : Use::FullRateOnly, unknown, {}};
    if (!e.matchedCoarse) return {Use::Unverified, unknown, {}};

    Result result{Use::Active, e.execution, {}};
    if (offFps > 0 && onFps > 0 && std::isfinite(offFps) && std::isfinite(onFps)) {
        const double change = (onFps / offFps - 1.0) * 100.0;
        if (std::isfinite(change)) result.fpsChangePercent = change;
    }
    return result;
}

} // namespace nagi::vrs
