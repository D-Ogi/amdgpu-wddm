// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "foliage_r2_mesh.h"
#include "foliage_r3_mesh.h"

namespace nagi {


// Both representations use the same positions, scales, wind and distance bands.
// Only the leaf material changes. Wood and opaque leaves carry packed wind in UV.y.
inline void AppendHedge(SceneGeometry& scene, Hedge mode, Float3 camera) {
    if (mode == Hedge::Off) return;
    const auto shrubs = foliage_r3::BuildScene1ShrubInstances(camera);
    for (auto lod : {foliage_r3::Lod::Near, foliage_r3::Lod::Medium, foliage_r3::Lod::Far}) {
        if (std::none_of(shrubs.begin(), shrubs.end(),
                         [lod](const auto& s) { return s.lodHint == lod; })) continue;
        auto append = [&](MeshSlice slice, float material) {
            if (!slice.indexCount) return;
            slice.instanceOffset = static_cast<uint32_t>(scene.solidInstances.size());
            slice.instanceCount = 0;
            for (const auto& s : shrubs) {
                if (s.lodHint != lod) continue;
                scene.solidInstances.push_back({
                    {s.pos.x, s.pos.y, s.pos.z, s.scale.x},
                    {s.yawRad, s.scale.y, s.windPhase, s.scale.z},
                    {1.f + s.tintShift, s.warmth, 0.f, 0.f},
                    {3.f, material, 0.f, 0.f}});
                ++slice.instanceCount;
            }
            scene.solidSlices.push_back(slice);
        };
        if (mode == Hedge::Cutout) {
            const auto mesh = foliage_r3::BuildShrub0(scene, lod);
            append(mesh.wood, 6.f);
            append(mesh.leaves, 8.f);
        } else {
            const auto mesh = foliage_r2::BakeShrub0VariantB(scene, static_cast<foliage_r2::Lod>(lod));
            append(mesh.wood, 6.f);
            append(mesh.leaves, 7.f);
        }
    }
}
} // namespace nagi
