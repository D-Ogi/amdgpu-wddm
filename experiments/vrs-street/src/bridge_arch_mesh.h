// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "bench_common.h"

namespace nagi::scene1_arch {

enum class Detail : uint32_t { Far, Medium, Near };

// Exact height (metres) of the sharp geometric seam splitting the Overhead Arch
// matte accent trim between lower-haunch teal (y <= kArchAccentSplitY) and
// upper-span pink (y >= kArchAccentSplitY). Both sides use separate non-shared
// vertices and distinct UV material tags so linear interpolation never bleeds.
inline constexpr float kArchAccentSplitY = 3.05f;

// Material UV conventions matching shaders.hlsl / street_surfaces.hlsl:
//   meshType = 3 (OverheadArch, HighwayGantry):
//     Concrete       : uv.y <= 0.21 (0.14) -> FormedSteel concrete abutment/base branch
//     Steel          : uv.y in (0.21, 0.54) (0.30) -> FormedSteel clad steel branch
//     SignFace       : uv.x in [0, 1], uv.y in [0.56, 0.74] -> EnamelSign highway sign
//     AccentTrimTeal : uv.y = 0.89 (in (0.86, 0.905)) -> matte teal lower haunches (sharp seam)
//     AccentTrimPink : uv.y = 0.92 (in [0.905, 0.935)) -> matte pink upper arch span (sharp seam)
//     LightBar       : uv.y = 0.95 (>= 0.935) -> gantry sign illuminator bar
//   meshType = 5 (SuspensionBridge, instExtra.y >= 1.5):
//     BridgeConcrete : uv.y = 0.18
//     BridgeSteel    : uv.y = 0.30
//     BridgeHanger   : uv.y = 0.70
//     BridgeCable    : uv.y = 0.74
//     BridgeBeacon   : uv.y = 0.82
//     BridgeDeckEdge : uv.y = 0.92
enum class Surface : uint32_t {
    Concrete,
    Steel,
    SignFace,
    AccentTrimTeal,
    AccentTrimPink,
    AccentTrim = AccentTrimPink,
    LightBar,
    BridgeConcrete,
    BridgeSteel,
    BridgeHanger,
    BridgeCable,
    BridgeBeacon,
    BridgeDeckEdge,
};

inline Float2 MaterialUv(Surface surface, float uAlong = 0.5f) {
    switch (surface) {
    case Surface::Concrete:       return {uAlong, 0.14f};
    case Surface::Steel:          return {uAlong, 0.30f};
    case Surface::SignFace:       return {uAlong, 0.65f};
    case Surface::AccentTrimTeal: return {uAlong, 0.89f};
    case Surface::AccentTrimPink: return {uAlong, 0.92f};
    case Surface::LightBar:       return {uAlong, 0.95f};
    case Surface::BridgeConcrete: return {uAlong, 0.18f};
    case Surface::BridgeSteel:    return {uAlong, 0.30f};
    case Surface::BridgeHanger:   return {uAlong, 0.70f};
    case Surface::BridgeCable:    return {uAlong, 0.74f};
    case Surface::BridgeBeacon:   return {uAlong, 0.82f};
    case Surface::BridgeDeckEdge: return {uAlong, 0.92f};
    }
    return {uAlong, 0.30f};
}

// Overhead Arch chord tessellation error and 1080p (vertical FOV = 55 deg)
// < 1.0 px switch-distance contract.
//
// Focal scale at 1080p, vertical FOV = 55 deg:
//   F_px = 1080 / (2 * tan(27.5 deg)) = 1037.3304 px.
//   A chord sagitta error e (metres) projects to < 1.0 px at camera distance
//   D > e * F_px.
//
// Verified exact worst-case chord sagitta across centerline, extrados, and soffit
// (computed by ComputeOverheadArchLodMetrics and asserted in city_s1_s2_test.cpp):
//   - Near   (base 48, actual 50 segs): max sagitta = 0.00788 m -> < 1.0 px beyond  8.17 m
//   - Medium (base 32, actual 34 segs): max sagitta = 0.01770 m -> < 1.0 px beyond 18.37 m (Near -> Medium switch)
//   - Far    (base 20, actual 22 segs): max sagitta = 0.04519 m -> < 1.0 px beyond 46.88 m (Medium -> Far switch)
inline constexpr float kArchMaxSagittaNearM = 0.00788f;
inline constexpr float kArchMaxSagittaMediumM = 0.01770f;
inline constexpr float kArchMaxSagittaFarM = 0.04519f;
inline constexpr float kArchSwitchNearToMedium1080p55M = 18.4f; // > 18.37 m => strictly < 1.0 px at 1080p, 55 deg FOV
inline constexpr float kArchSwitchMediumToFar1080p55M = 46.9f;  // > 46.88 m => strictly < 1.0 px at 1080p, 55 deg FOV

struct ArchLodMetrics {
    uint32_t baseSegments;
    uint32_t actualSegments;
    float maxChordSagittaM;
    float switchDist1080p55DegM;
};

ArchLodMetrics ComputeOverheadArchLodMetrics(Detail detail);

// Sculpted overhead expressway portal arch (meshType = 3).
// Spans 4-lane expressway x in [-11.5, +11.5] m (abutments centered at x = +-11.45 m),
// clear soffit height ~8.4 m at centerline. Includes dual chamfered ribs, cross-bracing
// struts (Near/Medium), concrete abutment pedestals, and a wide flat matte accent trim
// band split sharply (zero gradient bleed, non-shared vertices) into matte teal on the
// lower haunches (y <= 3.05 m) and matte pink across the upper arch span (y >= 3.05 m).
MeshSlice BuildOverheadArch(SceneGeometry& scene, Detail detail);

// Overhead expressway sign gantry (meshType = 3).
// Spans x in [-11.2, +11.2] m, height ~8.2 m. Includes twin steel H-columns on concrete
// bases, horizontal twin-tube truss crossbar with diagonal web members (Near), and two
// recessed-frame overhead highway sign panels with top/bottom mounting brackets.
MeshSlice BuildHighwayGantry(SceneGeometry& scene, Detail detail);

// Iconic coastal suspension bridge (meshType = 5).
// World-space origin at tower base (0, 0, 0) on waterline y = 0. Span runs along X
// (length ~420 m, x in [-210, +210] m) with a tapered A-frame / H-pylon tower
// (height ~110 m), aerodynamic box-girder deck, end anchor piers, catenary main
// suspension cables, and vertical hanger cables.
MeshSlice BuildSuspensionBridge(SceneGeometry& scene, Detail detail);

} // namespace nagi::scene1_arch
