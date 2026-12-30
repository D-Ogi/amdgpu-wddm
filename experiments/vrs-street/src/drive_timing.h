/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "bench_common.h"
#include <ostream>
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace nagi {

inline bool ParseDriveTime(const char* text, double& value) {
    char* end = nullptr;
    double parsed = std::strtod(text, &end);
    if (end == text || *end || !std::isfinite(parsed) || parsed < 0.) return false;
    value = parsed;
    return true;
}

// The window begins at the first measured picture. Warmup can show
// the preceding road but never wraps to the end of the route.
inline double DriveTime(double from, double relative) {
    double time = std::max(0., from + relative);
    // Adding the start offset can move a half-frame boundary by one ULP.
    // Restore exact traffic ticks without quantizing intermediate samples.
    double tick = std::round(time * 120.);
    return std::abs(time * 120. - tick) < 1.e-9 ? tick / 120. : time;
}

inline uint32_t DriveStep(double seconds) {
    return uint32_t(std::llround(seconds * 60.));
}

// The CSV from the GPU uses the absolute frame index, including warmup.
// The CSV from the CPU numbers only measured frames, in array order.
inline void WriteDriveSamples(std::ostream& out, const BenchResult& result) {
    if (result.driveSamples.size() != result.frameTimesMs.size()) {
        out.setstate(std::ios::failbit);
        return;
    }
    out << "      \"frames\": [";
    for (size_t i = 0; i < result.driveSamples.size(); ++i) {
        const DriveSample& s = result.driveSamples[i];
        out << (i ? ",\n" : "\n") << "        {\"frame\":" << s.frame
            << ",\"step\":" << s.step
            << ",\"frame_ms\":" << result.frameTimesMs[i]
            << ",\"render_ms\":" << s.renderMs
            << (result.api == ApiKind::D3D11 ? ",\"immediate_ms\":" : ",\"record_ms\":")
            << s.parts.recordMs
            << ",\"wait_ms\":" << s.parts.waitMs
            << ",\"submit_ms\":" << s.parts.submitMs
            << ",\"present_ms\":" << s.parts.presentMs
            << ",\"uploads\":" << s.uploads
            << ",\"stalled\":" << (s.stalled ? "true" : "false")
            << ",\"capture\":" << (s.capture ? "true" : "false") << "}";
    }
    out << "\n      ],\n";
}

} // namespace nagi
