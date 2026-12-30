// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

#include "bench_common.h"
#include "traffic_state.h"

#include <cstdint>

namespace nagi::vehicle {

enum class Detail : uint32_t { Far, Medium, Near };

// Constant per-triangle material tag stored in vertex uv.y.
// Do not share vertices across different surfaces (no blended material boundaries).
enum class Surface : uint32_t {
    Paint,      // 0.20f - body panels (per-instance color modulated in shader)
    Tire,       // 0.44f - dark matte rubber sidewall & tread
    Glass,      // 0.54f - windshield, side windows, rear glass
    Trim,       // 0.56f - bumpers, grille, pillars, rocker molding, mirrors, roof rails, bed liner
    Rim,        // 0.62f - alloy wheel spokes, barrel, and hub cap
    BrakeDisc,  // 0.66f - brushed metal brake rotor inside wheel
    TailLight,  // 0.80f - rear tail & brake lamp housing
    HeadLight,  // 0.92f - front headlamp lens/reflector
    Indicator,  // 0.98f - front/rear/side amber turn signal lens
};

inline constexpr float MaterialV(Surface surface) noexcept {
    switch (surface) {
    case Surface::Paint:     return 0.20f;
    case Surface::Tire:      return 0.44f;
    case Surface::Glass:     return 0.54f;
    case Surface::Trim:      return 0.56f;
    case Surface::Rim:       return 0.62f;
    case Surface::BrakeDisc: return 0.66f;
    case Surface::TailLight: return 0.80f;
    case Surface::HeadLight: return 0.92f;
    case Surface::Indicator: return 0.98f;
    }
    return 0.20f;
}

inline constexpr Float2 Material(Surface surface, float u = 0.0f) noexcept {
    return { u, MaterialV(surface) };
}

// Hub geometry matching nagi::traffic::GetVehicleSpec(model).
// Body origin is at (0, 0, 0) on the road surface midway between front and rear axles.
// Coordinates: metres, +X right, +Y up, -Z forward.
// Hubs sit at:
//   FL: (-halfTrack, wheelRadius, -wheelbase * 0.5f)
//   FR: (+halfTrack, wheelRadius, -wheelbase * 0.5f)
//   RL: (-halfTrack, wheelRadius, +wheelbase * 0.5f)
//   RR: (+halfTrack, wheelRadius, +wheelbase * 0.5f)
struct WheelLayout {
    float halfTrack;
    float wheelRadius;
    float wheelbase;
    float tireWidth;
};

// Five MeshSlices per (Model, Detail), all with meshType = 5,
// local indices starting at 0 relative to vertexOffset, and both instance fields = 0.
// Each wheel mesh is built around local origin (0, 0, 0) with spin axis along X;
// outboard wheel face points toward -X for FL/RL and +X for FR/RR.
// Caller applies: forward spin around -X, front steer (+ right), suspension heave (+Y),
// then body transform.
struct VehicleSlices {
    MeshSlice body;
    MeshSlice wheelFL;
    MeshSlice wheelFR;
    MeshSlice wheelRL;
    MeshSlice wheelRR;
};

// Primary traffic archetypes: DarkSUV, Sedan, Van, Pickup.
// Hatchback and Estate map cleanly to dedicated/compatible traffic bodies so every
// background traffic Model in nagi::traffic::Model has valid geometry.
bool IsTrafficModel(nagi::traffic::Model model) noexcept;

WheelLayout GetWheelLayout(nagi::traffic::Model model) noexcept;

// Append vertices and triangle indices for one (model, detail) vehicle.
// Unit outward normals with cross(b-a, c-a) pointing out.
// No manufacturer badges, logos, or readable license plates.
VehicleSlices Build(SceneGeometry& scene, nagi::traffic::Model model, Detail detail);

} // namespace nagi::vehicle
