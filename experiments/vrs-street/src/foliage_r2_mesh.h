// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

#include "bench_common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace nagi::foliage_r2 {

static_assert(sizeof(Vertex) == 32u, "Foliage r2 uses the standard 32-byte Vertex layout");

enum class Lod : uint32_t {
    Far    = 0,
    Medium = 1,
    Near   = 2,
};

// Exact IEEE-754 FP32 integer wind packing in [0, 65535]:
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

// Separate MeshSlices for woody stems/twigs and leaf foliage.
// Both slices use local 0-based indices relative to vertexOffset with
// instanceOffset = instanceCount = 0 and meshType = 3.
struct FoliageSlices {
    MeshSlice wood{};
    MeshSlice leaves{};
};

// ============================================================================
// Variant A: Alpha-Cutout Fine-Leaved Sprig Cards + Coverage-Preserving Mips
// ============================================================================
// Shader contract delta vs opaque foliage:
//   - Standard 32-byte Vertex (pos, normal, uv) is preserved unchanged.
//   - leaves slice: uv.x, uv.y in [0, 1] sample the 2x2 botanical sprig RGBA8
//     atlas (alpha cutoff = 0.5 in color, depth, AND shadow passes).
//     Vertex::normal carries bent outward canopy normals (75% bush dome + 25%
//     local sprig curve). Wind weight is evaluated in VS from local pos.y /
//     radial reach (0 at y <= 0.10 m -> 1 at upper tips) + per-instance phase.
//   - wood slice: opaque stems (zero alpha-test), uv.x = bark shade [0, 1],
//     uv.y = PackWind(phaseByte, weightByte).
struct SprigMipLevel {
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<uint8_t> rgba8; // width * height * 4, dark-olive edge-bled RGB + coverage-preserved A
    float coverageAtHalf = 0.0f;
};

struct SprigTextureAtlas {
    std::vector<SprigMipLevel> mips; // mip 0 (baseSize x baseSize) down to 1x1
};

inline constexpr uint32_t kSprigAtlasBaseSize = 1024u;
inline constexpr float kSprigAlphaCutoff = 0.5f;

// Deterministically generate the 2x2 fine-leaved botanical sprig RGBA8 atlas (4x4 SSAA)
// with dark-olive edge-bleed dilation and binary-search coverage-preserving mipmaps.
SprigTextureAtlas BuildSprigAtlasA(uint32_t baseSize = kSprigAtlasBaseSize);

// Build Shrub 0 Variant A (curved alpha-cutout sprig cards + woody stems) at Far/Med/Near.
// All 3 LODs use cutout sprig cards so Far retains a ragged foliage silhouette (no smooth dome).
FoliageSlices BuildShrub0VariantA(SceneGeometry& scene, Lod lod);

// ============================================================================
// Variant B: Pure-Geometry Tiny Leaves via Instanced Twigs (Zero Alpha-Test)
// ============================================================================
// Shader contract (100% drop-in compatible with locked opaque foliage pipeline):
//   - Standard 32-byte Vertex, zero texture bind, zero discard / alpha-test.
//   - uv.x = per-vertex tint/shade in [0, 1] (deep dark olive interior -> muted sunlit tip).
//   - uv.y = exact FP32 integer PackWind(phaseByte, weightByte) in [0, 65535].
inline constexpr uint32_t kTwigArchetypeCountB = 3u;

struct TwigInstance {
    Float3 offset{};
    float yawRad = 0.0f;
    float pitchRad = 0.0f;
    float rollRad = 0.0f;
    float scale = 1.0f;
    uint32_t archetypeId = 0u;
    float tintShift = 0.0f;
    float phase01 = 0.0f;
};

// Build one reusable fine-leaved twig archetype (archetypeId in [0, 2]) at Far/Med/Near.
// Local origin at twig base (0, 0, 0), growing primarily along +Y / +Z.
FoliageSlices BuildTwigArchetypeB(SceneGeometry& scene, uint32_t archetypeId, Lod lod);

// Return the deterministic instanced twig transforms composing Shrub 0 at Far/Med/Near.
std::vector<TwigInstance> BuildShrub0VariantBLayout(Lod lod);

// Bake Shrub 0 Variant B (instanced fine twigs + recessed near-black inner shadow twigs)
// into shrub-local space with bush-wide bent normals and locked uv.x / uv.y contract.
FoliageSlices BakeShrub0VariantB(SceneGeometry& scene, Lod lod);

} // namespace nagi::foliage_r2
