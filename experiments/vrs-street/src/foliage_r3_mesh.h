// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

#include "bench_common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace nagi::foliage_r3 {

static_assert(sizeof(Vertex) == 32u, "Foliage r3 uses the standard 32-byte Vertex layout");

enum class Lod : uint32_t {
    Far    = 0,
    Medium = 1,
    Near   = 2,
};

enum class TreeVariant : uint32_t {
    UrbanPlane  = 0, // ~7.8 m tall, ~5.4 m wide upright boulevard vase canopy
    BroadCanopy = 1, // ~6.8 m tall, ~6.6 m wide asymmetric spreading shade canopy
};

// Exact IEEE-754 FP32 integer wind packing in [0, 65535] (used on opaque wood slices):
//   uv.y = float(phaseByte * 256u + weightByte)
// Unpacked in the vertex shader before interpolation so main, depth, shadow,
// and reflection passes produce identical wind displacement.
inline constexpr float PackWind(uint8_t phaseByte, uint8_t weightByte) noexcept {
    return static_cast<float>((static_cast<uint32_t>(phaseByte) << 8u) |
                              static_cast<uint32_t>(weightByte));
}

inline uint8_t QuantizeByte01(float value) noexcept {
    const float clamped = std::clamp(value, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(clamped * 255.0f));
}

inline float PackWind01(float phase01, float weight01) noexcept {
    return PackWind(QuantizeByte01(phase01), QuantizeByte01(weight01));
}

inline void UnpackWind(float packedUvY, uint8_t& phaseByte, uint8_t& weightByte) noexcept {
    const float clamped = std::clamp(packedUvY, 0.0f, 65535.0f);
    const uint32_t packed = static_cast<uint32_t>(std::lround(clamped));
    phaseByte  = static_cast<uint8_t>((packed >> 8u) & 0xFFu);
    weightByte = static_cast<uint8_t>(packed & 0xFFu);
}

// Separate MeshSlices for opaque wood (stems/trunks/limbs) and alpha-cutout leaves.
// Both slices use local 0-based indices relative to vertexOffset with
// instanceOffset = instanceCount = 0 and meshType = 3.
struct FoliageSlices {
    MeshSlice wood{};
    MeshSlice leaves{};
};

// ============================================================================
// Single Shared Procedural Foliage Atlas (1024 x 2048 sRGB RGBA8, 2x4 Tiles)
// ============================================================================
// ONE single texture SRV slot (gFoliageAtlas, sRGB RGBA8, 12 mips) serves ALL
// shrubs and ALL urban street trees across all scenes:
//   - Top half    (v in [0.0, 0.5], tiles 0..3): fine-leaved evergreen shrub sprigs
//                 (3 outer privet/boxwood sprigs + 1 deep dark-olive interior cluster)
//   - Bottom half (v in [0.5, 1.0], tiles 4..7): urban deciduous tree branch sprigs
//                 (3 dappled multi-leaf branch sprays + 1 deep interior canopy shadow cluster)
// Tile safety guarantees (unit-tested):
//   - Every 512x512 tile has a >= 16 px pure alpha == 0 gutter on all 4 sides at
//     mip 0 (>= 1 px pure alpha == 0 tile border preserved through mip 4).
//   - BFS dark-olive RGB edge-bleed dilation fills transparent pixels (zero fringes).
//   - Card UVs are inset safely inside each tile (u pad 0.015, v pad 0.008) for
//     zero cross-tile bleed with s0 (gLinearClamp, default) or s1 (gAnisoWrap).
//   - Coverage-preserving alpha scaling is solved independently on both halves so
//     shrub and tree alpha coverage each stay within <= 2.0% drift across mips 0..6.
//
// Shader contract (32-byte Vertex preserved unchanged):
//   - leaves slice: uv.x, uv.y in [0, 1] sample gFoliageAtlas (sRGB RGBA8,
//     default sampler gLinearClamp, alpha cutoff = 0.5 in color, depth, AND shadow
//     passes). Vertex::normal holds outward canopy-bent normals. Vertex shader
//     computes wind weight from local pos.y / radial reach + per-instance phase.
//   - wood slice: 100% opaque (zero alpha-test), uv.x = bark shade [0, 1],
//     uv.y = PackWind(phaseByte, weightByte).
struct FoliageMipLevel {
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<uint8_t> rgba8; // width * height * 4, dark-olive edge-bled RGB + coverage-preserved A
    float shrubCoverageAtHalf = 0.0f; // top half (v in [0.0, 0.5]) coverage at alpha >= 0.5
    float treeCoverageAtHalf  = 0.0f; // bottom half (v in [0.5, 1.0]) coverage at alpha >= 0.5
};

struct SharedFoliageAtlas {
    std::vector<FoliageMipLevel> mips; // mip 0 (1024x2048) down to 1x1
};

inline constexpr uint32_t kSharedAtlasWidth       = 1024u;
inline constexpr uint32_t kSharedAtlasHeight      = 2048u;
inline constexpr uint32_t kSharedAtlasTileGutter  = 16u;   // >= 16 px pure alpha==0 border per tile at mip 0
inline constexpr float    kFoliageAlphaCutoff     = 0.5f;

// Standard LOD distance thresholds for roadside shrubs (verified continuous at 33 m and 58 m)
inline constexpr float kShrubLodNearMaxDist = 33.0f;
inline constexpr float kShrubLodMedMaxDist  = 58.0f;

// Deterministically generate the single shared 1024x2048 sRGB RGBA8 foliage atlas (4x4 SSAA)
// with >= 16 px tile gutters, BFS dark-olive edge-bleed dilation, and per-half coverage mips.
SharedFoliageAtlas BuildSharedFoliageAtlas(uint32_t width = kSharedAtlasWidth,
                                           uint32_t height = kSharedAtlasHeight);

// ============================================================================
// Shrub 0 (Reused Exact Variant A Geometry: 608 / 278 / 130 T) + Varied Layout
// ============================================================================
// Shared variant-agnostic instance record usable verbatim for both alpha-cutout
// (Variant A) and pure-geometry (Variant B) runtime comparison modes.
struct ShrubInstance {
    Float3 pos{};          // world position (x = lateral, y = bank/ground, z = road axis)
    float yawRad = 0.0f;
    Float3 scale{1.0f, 1.0f, 1.0f}; // non-uniform organic height/width variation
    float tintShift = 0.0f; // [-0.25, +0.30] dark shaded clump -> brighter sunlit clump
    float warmth = 0.0f;    // [-0.20, +0.35] cool deep forest-olive -> warm sunlit olive-khaki
    float windPhase = 0.0f; // [0, 1] coherent per-shrub wind phase
    Lod lodHint = Lod::Near;
};

// Build the exact Shrub 0 geometry (Near=608T, Med=278T, Far=130T) sampling the top half
// (v in [0.0, 0.5]) of the shared foliage atlas. Far uses cutout sprigs (no smooth dome).
FoliageSlices BuildShrub0(SceneGeometry& scene, Lod lod);

// Build the varied organic Scene 1 roadside hedgerow layout using ONLY Shrub 0 instances:
// uneven clustered heights (scale.y 0.62..1.48), genuine breathing openings between mounds,
// and warm sunlit olive patches alternating with deep dark-olive shadow pockets.
std::vector<ShrubInstance> BuildScene1ShrubInstances(Float3 cameraPos = {5.89f, 1.24f, 4.95f});

// ============================================================================
// Urban Street Trees (Tree0: UrbanPlane, Tree1: BroadCanopy, 3 LODs Each)
// ============================================================================
// Build an urban street tree with gnarled opaque wood trunk/boughs/limbs (MakeNanGrid)
// and dappled alpha-cutout branch-sprig canopy sampling the bottom half (v in [0.5, 1.0])
// of the shared foliage atlas. Far LOD retains cutout branch sprigs (no smooth dome).
FoliageSlices BuildStreetTree(SceneGeometry& scene, TreeVariant variant, Lod lod);

} // namespace nagi::foliage_r3
