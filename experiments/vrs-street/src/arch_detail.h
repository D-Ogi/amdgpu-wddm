// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "bridge_arch_mesh.h"

namespace nagi::scene1_arch {
// Use the nearest depth of the arch in view space, not the range
// to the centre of its bounding box. Keep the finer mesh at equality.
inline Detail SelectDetail(float nearestZ, float height, const Mat4& projection) {
    const float focalPixels = .5f * height * projection.m[5];
    if (nearestZ > kArchMaxSagittaFarM * focalPixels) return Detail::Far;
    if (nearestZ > kArchMaxSagittaMediumM * focalPixels) return Detail::Medium;
    return Detail::Near;
}
} // namespace nagi::scene1_arch
