// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

#include "foliage_r2_mesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <vector>

namespace nagi::foliage_r2 {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;
constexpr float kGoldenAngle = 2.39996322972865332f;

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Vec3 operator+(Vec3 a, Vec3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
inline Vec3 operator-(Vec3 a) noexcept { return {-a.x, -a.y, -a.z}; }
inline float Dot(Vec3 a, Vec3 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(Vec3 a, Vec3 b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float Len(Vec3 v) noexcept { return std::sqrt(Dot(v, v)); }
inline Vec3 Norm(Vec3 v) noexcept {
    const float l = Len(v);
    return (l > 1e-12f) ? (v * (1.0f / l)) : Vec3{0.0f, 1.0f, 0.0f};
}
inline bool IsFiniteVec3(Vec3 v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
inline float Clamp01(float v) noexcept { return std::clamp(v, 0.0f, 1.0f); }
inline float Lerp(float a, float b, float t) noexcept { return a + (b - a) * t; }
inline Vec3 Lerp(Vec3 a, Vec3 b, float t) noexcept { return a + (b - a) * t; }

inline uint32_t HashU32(uint32_t x) noexcept {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

inline float Hash01(uint32_t seed, uint32_t salt) noexcept {
    const uint32_t h = HashU32(seed ^ (salt * 0x9e3779b9u));
    return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

inline float HashSigned(uint32_t seed, uint32_t salt) noexcept {
    return Hash01(seed, salt) * 2.0f - 1.0f;
}

// Pre-fill every parametric 2D Vec3 grid with quiet_NaN() so any uninitialized cell aborts.
inline std::vector<std::vector<Vec3>> MakeNanGrid(size_t rows, size_t cols) {
    constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
    return std::vector<std::vector<Vec3>>(rows, std::vector<Vec3>(cols, Vec3{kNaN, kNaN, kNaN}));
}

inline void BuildOrthonormalBasis(Vec3 axis, Vec3& outU, Vec3& outV) noexcept {
    const Vec3 a = Norm(axis);
    const Vec3 ref = (std::fabs(a.y) < 0.92f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    outU = Norm(Cross(ref, a));
    outV = Norm(Cross(a, outU));
}

inline Vec3 RotateEuler(Vec3 p, float yaw, float pitch, float roll) noexcept {
    const float cr = std::cos(roll), sr = std::sin(roll);
    const Vec3 p1{p.x * cr - p.y * sr, p.x * sr + p.y * cr, p.z};
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    const Vec3 p2{p1.x, p1.y * cp - p1.z * sp, p1.y * sp + p1.z * cp};
    const float cy = std::cos(yaw), sy = std::sin(yaw);
    return {p2.x * cy + p2.z * sy, p2.y, -p2.x * sy + p2.z * cy};
}

// ============================================================================
// SliceBuilder: enforces 32-byte Vertex finiteness, unit normals, outward winding
// ============================================================================
class SliceBuilder {
public:
    SliceBuilder(SceneGeometry& scene, uint32_t meshType) noexcept
        : scene_(scene)
        , meshType_(meshType)
        , vertexOffset_(static_cast<int32_t>(scene.vertices.size()))
        , indexOffset_(static_cast<uint32_t>(scene.indices.size())) {}

    uint32_t PushRaw(Vec3 p, Vec3 n, Float2 uv) {
        if (!IsFiniteVec3(p) || !IsFiniteVec3(n) || !std::isfinite(uv.x) || !std::isfinite(uv.y)) {
            std::abort();
        }
        const Vec3 un = Norm(n);
        if (!IsFiniteVec3(un) || std::fabs(Len(un) - 1.0f) > 1e-4f) {
            std::abort();
        }
        const uint32_t rel = static_cast<uint32_t>(
            static_cast<int32_t>(scene_.vertices.size()) - vertexOffset_);
        scene_.vertices.push_back({{p.x, p.y, p.z}, {un.x, un.y, un.z}, uv});
        return rel;
    }

    void AddTriRaw(Vec3 p0, Vec3 n0, Float2 uv0,
                   Vec3 p1, Vec3 n1, Float2 uv1,
                   Vec3 p2, Vec3 n2, Float2 uv2,
                   bool flipToMatchNormals = true) {
        Vec3 cr = Cross(p1 - p0, p2 - p0);
        const float area2 = Len(cr);
        if (!(area2 > 1e-9f)) return;
        Vec3 fN = cr * (1.0f / area2);

        if (flipToMatchNormals) {
            const Vec3 avgN = Norm(n0 + n1 + n2);
            if (Dot(fN, avgN) < 0.0f) {
                std::swap(p1, p2);
                std::swap(n1, n2);
                std::swap(uv1, uv2);
                fN = -fN;
            }
        }

        auto ensureOutward = [&](Vec3 n) -> Vec3 {
            Vec3 un = Norm(n);
            if (Dot(fN, un) < 0.20f) {
                un = Norm(un * 0.45f + fN * 0.55f);
                if (Dot(fN, un) < 0.20f) un = fN;
            }
            return un;
        };

        const uint32_t i0 = PushRaw(p0, ensureOutward(n0), uv0);
        const uint32_t i1 = PushRaw(p1, ensureOutward(n1), uv1);
        const uint32_t i2 = PushRaw(p2, ensureOutward(n2), uv2);
        scene_.indices.push_back(i0);
        scene_.indices.push_back(i1);
        scene_.indices.push_back(i2);
    }

    void AddTriPacked(Vec3 p0, Vec3 n0, float t0, float ph0, float w0,
                      Vec3 p1, Vec3 n1, float t1, float ph1, float w1,
                      Vec3 p2, Vec3 n2, float t2, float ph2, float w2) {
        AddTriRaw(p0, n0, {Clamp01(t0), PackWind01(ph0, w0)},
                  p1, n1, {Clamp01(t1), PackWind01(ph1, w1)},
                  p2, n2, {Clamp01(t2), PackWind01(ph2, w2)}, true);
    }

    MeshSlice Finish() const noexcept {
        MeshSlice s{};
        s.indexOffset = indexOffset_;
        s.indexCount = static_cast<uint32_t>(scene_.indices.size()) - indexOffset_;
        s.vertexOffset = vertexOffset_;
        s.instanceOffset = 0u;
        s.instanceCount = 0u;
        s.meshType = meshType_;
        return s;
    }

private:
    SceneGeometry& scene_;
    uint32_t meshType_;
    int32_t vertexOffset_;
    uint32_t indexOffset_;
};

// ============================================================================
// Shared Shrub 0 Botanical Envelope (Strict Apples-to-Apples for A and B!)
// ~2.35 m wide (X) x 1.32 m tall (Y) x 1.48 m deep (Z), resting on y = 0.
// ============================================================================
struct ClumpSpec {
    Vec3 center;
    Vec3 radii;
    float phase01;
    float tintBias;
    uint32_t seed;
    bool isTrailing;
};

constexpr Vec3 kBushCenter{0.0f, 0.44f, 0.0f};
constexpr float kShrubMaxY = 1.34f;
constexpr float kShrubMaxHorizR = 1.22f;

constexpr std::array<ClumpSpec, 9> kShrub0Clumps = {{
    // 0: Central-left tall crown lobe (~1.30 m)
    {{-0.15f, 0.72f, -0.05f}, {0.58f, 0.54f, 0.50f}, 0.12f,  0.04f, 101u, false},
    // 1: Right-mid billowing mound (~1.16 m)
    {{ 0.48f, 0.65f,  0.08f}, {0.54f, 0.47f, 0.46f}, 0.41f, -0.03f, 202u, false},
    // 2: Left shoulder mound (~1.06 m)
    {{-0.66f, 0.56f,  0.06f}, {0.48f, 0.44f, 0.42f}, 0.73f,  0.02f, 303u, false},
    // 3: Back-left crown tuft (~1.22 m)
    {{-0.42f, 0.73f, -0.28f}, {0.46f, 0.45f, 0.38f}, 0.27f,  0.05f, 404u, false},
    // 4: Back-right crown tuft (~1.12 m)
    {{ 0.26f, 0.66f, -0.30f}, {0.47f, 0.43f, 0.38f}, 0.62f, -0.04f, 505u, false},
    // 5: Front-left hedgerow skirt
    {{-0.42f, 0.36f,  0.36f}, {0.45f, 0.33f, 0.34f}, 0.85f, -0.04f, 606u, false},
    // 6: Front-right hedgerow skirt
    {{ 0.33f, 0.38f,  0.37f}, {0.47f, 0.34f, 0.34f}, 0.52f,  0.03f, 707u, false},
    // 7: Far-left trailing cushion
    {{-0.92f, 0.35f, -0.06f}, {0.30f, 0.30f, 0.31f}, 0.94f, -0.02f, 808u, true},
    // 8: Far-right trailing cushion
    {{ 0.90f, 0.37f, -0.04f}, {0.31f, 0.31f, 0.32f}, 0.05f,  0.04f, 909u, true},
}};

Vec3 ComputeBushDomeNormal(Vec3 p) noexcept {
    const Vec3 d = p - kBushCenter;
    return Norm(Vec3{d.x, d.y * 1.35f + 0.26f, d.z});
}

Vec3 ComputeBentCanopyNormal(Vec3 p, const ClumpSpec& c, Vec3 localN, float blend = 0.72f) noexcept {
    const Vec3 dome = ComputeBushDomeNormal(p);
    const Vec3 clumpOut = Norm((p - c.center) + Vec3{0.0f, 0.16f, 0.0f});
    const Vec3 canopy = Norm(dome * 0.68f + clumpOut * 0.32f);
    return Norm(canopy * blend + Norm(localN) * (1.0f - blend));
}

float ClumpSurfaceScale(const ClumpSpec& c, Vec3 unitDir) noexcept {
    const float f1 = std::sin(unitDir.x * 3.1f + unitDir.z * 2.4f + c.phase01 * kTwoPi);
    const float f2 = std::cos(unitDir.y * 3.7f - unitDir.x * 2.9f + c.phase01 * 4.3f);
    const float f3 = std::sin((unitDir.x - unitDir.z) * 5.2f + unitDir.y * 2.6f);
    return 1.0f + 0.060f * f1 + 0.042f * f2 + 0.024f * f3;
}

Vec3 ClumpEnvelopePoint(const ClumpSpec& c, Vec3 unitDir, float scaleMul) noexcept {
    const float org = ClumpSurfaceScale(c, unitDir) * scaleMul;
    Vec3 p{
        c.center.x + unitDir.x * c.radii.x * org,
        c.center.y + unitDir.y * c.radii.y * org,
        c.center.z + unitDir.z * c.radii.z * org,
    };
    if (p.y < 0.02f) p.y = 0.02f;
    return p;
}

float ComputeLeafWindWeight(Vec3 p, float tipBonus = 0.0f) noexcept {
    if (p.y <= 0.10f) return 0.0f;
    const float hNorm = Clamp01((p.y - 0.10f) / (kShrubMaxY - 0.10f));
    const float rNorm = Clamp01(std::sqrt(p.x * p.x + p.z * p.z) / kShrubMaxHorizR);
    const float base = 0.15f * hNorm + 0.72f * hNorm * hNorm + 0.18f * hNorm * rNorm;
    return Clamp01(base + tipBonus * hNorm);
}

float ComputeWoodWindWeight(Vec3 p) noexcept {
    if (p.y <= 0.10f) return 0.0f;
    const float hNorm = Clamp01((p.y - 0.10f) / (kShrubMaxY - 0.10f));
    return Clamp01(0.28f * hNorm * hNorm);
}

float ComputeLeafTint(Vec3 p, const ClumpSpec& c, float radialFrac, float jitter, float tipBoost) noexcept {
    const float radialAo = Clamp01((radialFrac - 0.48f) / 0.56f);
    const float heightGrad = Clamp01((p.y - 0.06f) / (kShrubMaxY - 0.08f));
    const float topExpose = Clamp01(0.5f + 0.5f * ComputeBushDomeNormal(p).y);
    return Clamp01(0.05f + 0.34f * radialAo + 0.35f * heightGrad + 0.14f * topExpose
                   + c.tintBias + jitter + tipBoost);
}

// ============================================================================
// Shared Woody Base Stems (MakeNanGrid + .at())
// ============================================================================
struct StemSpec {
    Vec3 p0, p1, p2, p3;
    float rBase, rTip, phase01;
};

Vec3 EvalBezier(Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, float t) noexcept {
    const float u = 1.0f - t;
    return p0 * (u * u * u) + p1 * (3.0f * u * u * t) + p2 * (3.0f * u * t * t) + p3 * (t * t * t);
}

Vec3 EvalBezierDeriv(Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, float t) noexcept {
    const float u = 1.0f - t;
    return (p1 - p0) * (3.0f * u * u) + (p2 - p1) * (6.0f * u * t) + (p3 - p2) * (3.0f * t * t);
}

void EmitWoodTube(SliceBuilder& wood, const StemSpec& stem, int rings, int sides, uint32_t seed,
                  bool applyGroundClamp = true) {
    auto grid = MakeNanGrid(static_cast<size_t>(rings + 1), static_cast<size_t>(sides + 1));
    std::vector<Vec3> centers(static_cast<size_t>(rings + 1));

    for (int r = 0; r <= rings; ++r) {
        const float t = static_cast<float>(r) / static_cast<float>(rings);
        Vec3 cen = EvalBezier(stem.p0, stem.p1, stem.p2, stem.p3, t);
        if (applyGroundClamp && r == 0) cen.y = 0.0f;
        centers.at(static_cast<size_t>(r)) = cen;

        const Vec3 tang = Norm(EvalBezierDeriv(stem.p0, stem.p1, stem.p2, stem.p3, t));
        Vec3 uA{}, vA{};
        BuildOrthonormalBasis(tang, uA, vA);

        const float flare = (r == 0) ? 1.24f : 1.0f;
        const float rad = Lerp(stem.rBase, stem.rTip, std::pow(t, 0.85f)) * flare;
        for (int s = 0; s <= sides; ++s) {
            const int sw = s % sides;
            const float ang = (static_cast<float>(sw) / static_cast<float>(sides)) * kTwoPi;
            const float gnarl = 1.0f + 0.12f * HashSigned(seed, static_cast<uint32_t>(r * 19 + sw));
            Vec3 pt = cen + (uA * std::cos(ang) + vA * std::sin(ang)) * (rad * gnarl);
            if (applyGroundClamp && r == 0) pt.y = 0.0f;
            if (applyGroundClamp && pt.y < 0.0f) pt.y = 0.0f;
            grid.at(static_cast<size_t>(r)).at(static_cast<size_t>(s)) = pt;
        }
    }

    for (int r = 0; r < rings; ++r) {
        const float tA = static_cast<float>(r) / static_cast<float>(rings);
        const float tB = static_cast<float>(r + 1) / static_cast<float>(rings);
        const Vec3 cA = centers.at(static_cast<size_t>(r));
        const Vec3 cB = centers.at(static_cast<size_t>(r + 1));
        for (int s = 0; s < sides; ++s) {
            const Vec3 p00 = grid.at(static_cast<size_t>(r)).at(static_cast<size_t>(s));
            const Vec3 p10 = grid.at(static_cast<size_t>(r)).at(static_cast<size_t>(s + 1));
            const Vec3 p01 = grid.at(static_cast<size_t>(r + 1)).at(static_cast<size_t>(s));
            const Vec3 p11 = grid.at(static_cast<size_t>(r + 1)).at(static_cast<size_t>(s + 1));

            const Vec3 n00 = Norm(p00 - cA);
            const Vec3 n10 = Norm(p10 - cA);
            const Vec3 n01 = Norm(p01 - cB);
            const Vec3 n11 = Norm(p11 - cB);

            const float kA = Clamp01(0.10f + 0.45f * tA);
            const float kB = Clamp01(0.10f + 0.45f * tB);
            wood.AddTriPacked(p00, n00, kA, stem.phase01, ComputeWoodWindWeight(p00),
                              p10, n10, kA, stem.phase01, ComputeWoodWindWeight(p10),
                              p11, n11, kB, stem.phase01, ComputeWoodWindWeight(p11));
            wood.AddTriPacked(p00, n00, kA, stem.phase01, ComputeWoodWindWeight(p00),
                              p11, n11, kB, stem.phase01, ComputeWoodWindWeight(p11),
                              p01, n01, kB, stem.phase01, ComputeWoodWindWeight(p01));
        }
    }
}

void BuildSharedShrubBaseWood(SliceBuilder& wood, Lod lod) {
    static constexpr std::array<StemSpec, 7> kStems = {{
        {{-0.05f, 0.0f,  0.00f}, {-0.08f, 0.28f, -0.02f}, {-0.13f, 0.56f, -0.04f}, {-0.16f, 0.84f, -0.05f}, 0.044f, 0.013f, 0.12f},
        {{ 0.06f, 0.0f,  0.02f}, { 0.19f, 0.23f,  0.05f}, { 0.36f, 0.46f,  0.07f}, { 0.50f, 0.70f,  0.08f}, 0.038f, 0.012f, 0.41f},
        {{-0.09f, 0.0f,  0.03f}, {-0.28f, 0.21f,  0.05f}, {-0.50f, 0.40f,  0.06f}, {-0.70f, 0.58f,  0.06f}, 0.036f, 0.011f, 0.73f},
        {{-0.04f, 0.0f, -0.06f}, {-0.17f, 0.28f, -0.15f}, {-0.32f, 0.52f, -0.24f}, {-0.43f, 0.76f, -0.28f}, 0.034f, 0.011f, 0.27f},
        {{ 0.04f, 0.0f, -0.05f}, { 0.13f, 0.25f, -0.14f}, { 0.21f, 0.48f, -0.23f}, { 0.28f, 0.68f, -0.29f}, 0.034f, 0.011f, 0.62f},
        {{-0.08f, 0.0f,  0.08f}, {-0.21f, 0.14f,  0.20f}, {-0.34f, 0.26f,  0.30f}, {-0.46f, 0.38f,  0.37f}, 0.028f, 0.010f, 0.85f},
        {{ 0.07f, 0.0f,  0.08f}, { 0.19f, 0.15f,  0.20f}, { 0.30f, 0.27f,  0.31f}, { 0.38f, 0.40f,  0.38f}, 0.028f, 0.010f, 0.52f},
    }};
    if (lod == Lod::Near) {
        // 7 stems x 2 rings x 4 sides x 2 tris = 112 T
        for (size_t i = 0; i < kStems.size(); ++i) {
            EmitWoodTube(wood, kStems[i], 2, 4, 1001u + static_cast<uint32_t>(i) * 31u, true);
        }
    } else if (lod == Lod::Medium) {
        // 5 stems x 1 ring x 3 sides x 2 tris = 30 T
        for (size_t i = 0; i < 5u; ++i) {
            EmitWoodTube(wood, kStems[i], 1, 3, 1001u + static_cast<uint32_t>(i) * 31u, true);
        }
    } else {
        // 1 central grounding stem = 6 T
        EmitWoodTube(wood, kStems[0], 1, 3, 1001u, true);
    }
}

// ============================================================================
// VARIANT A: Procedural 4x4 SSAA Fine-Leaved Botanical Sprig Atlas (2x2 Tiles)
// + Dark-Olive Edge-Bleed Dilation + Coverage-Preserving Mipmap Chain
// ============================================================================
struct SprigLeaf2D {
    float cx, cy;     // center in tile-local [0, 1]^2
    float cosA, sinA; // orientation
    float rx, ry;     // semi-axes (rx = half-length ~0.024..0.042 -> 1.5..3.0 cm real-world!)
    float shade;      // [0, 1] olive shade variation
    float ao;         // [0.25, 1.0] stem/depth ambient occlusion
    float zOrder;     // painter's depth (higher = closer to viewer)
};

struct SprigTwigSeg2D {
    float x0, y0, x1, y1;
    float radius;
    float shade;
};

struct SprigTilePlan {
    std::vector<SprigTwigSeg2D> twigs;
    std::vector<SprigLeaf2D> leaves;
};

SprigTilePlan BuildSprigTilePlan(uint32_t tileIdx) {
    SprigTilePlan plan{};
    const uint32_t baseSeed = 4099u + tileIdx * 104729u;
    const bool isInteriorTile = (tileIdx == 3u);

    // Dense organic woody branching skeleton + tightly attached tiny 1.6..3.1 cm privet/boxwood leaves.
    // Every leaf attaches directly to a twig or sub-twig (ZERO floating detached leaves!),
    // targeting ~42-50% alpha coverage inside [0.065..0.935]^2 to keep Variant A overdraw low (~4x).
    auto addBranch = [&](float x0, float y0, float ang, float len, float r0, float r1,
                         int segs, int pairsPerSeg, uint32_t bSeed, float aoScale, int depth) {
        float px = x0, py = y0;
        float curA = ang;
        for (int s = 0; s < segs; ++s) {
            const float f0 = static_cast<float>(s) / static_cast<float>(segs);
            const float f1 = static_cast<float>(s + 1) / static_cast<float>(segs);
            curA += 0.14f * HashSigned(bSeed, static_cast<uint32_t>(s * 7 + 1));
            const float step = len / static_cast<float>(segs);
            const float nx = std::clamp(px + std::cos(curA) * step, 0.10f, 0.90f);
            const float ny = std::clamp(py + std::sin(curA) * step, 0.10f, 0.90f);
            plan.twigs.push_back({px, py, nx, ny, Lerp(r0, r1, 0.5f * (f0 + f1)), Lerp(0.22f, 0.52f, f1)});

            // Attach dense opposite/whorled pairs of tiny oval privet leaves tightly along the twig
            for (int k = 0; k < pairsPerSeg; ++k) {
                for (int sideIdx = 0; sideIdx < 2; ++sideIdx) {
                    const uint32_t ls = bSeed * 41u + static_cast<uint32_t>(s * 53 + k * 17 + sideIdx * 7 + depth * 131);
                    const float along = (static_cast<float>(k) + 0.25f + 0.5f * Hash01(ls, 1u)) / static_cast<float>(pairsPerSeg);
                    const float side = (sideIdx == 0) ? -1.0f : 1.0f;
                    const float bx = Lerp(px, nx, along);
                    const float by = Lerp(py, ny, along);
                    const float leafAng = curA + side * Lerp(0.32f, 1.28f, Hash01(ls, 2u))
                                          + 0.18f * HashSigned(ls, 3u);
                    // Real-world ~1.8..3.3 cm tiny oval leaves on a 0.52 m sprig card
                    const float rx = Lerp(0.022f, 0.036f, Hash01(ls, 4u)) * (isInteriorTile ? 1.12f : 1.0f);
                    const float ry = rx * Lerp(0.52f, 0.68f, Hash01(ls, 5u));
                    // Keep leaf base touching the twig so zero leaves float detached!
                    const float offsetDist = rx * Lerp(0.65f, 1.05f, Hash01(ls, 6u));
                    const float lx = bx + std::cos(leafAng) * offsetDist;
                    const float ly = by + std::sin(leafAng) * offsetDist;
                    if (lx < 0.068f || lx > 0.932f || ly < 0.068f || ly > 0.932f) continue;

                    const float distFromCenter = std::sqrt((lx - 0.5f) * (lx - 0.5f) + (ly - 0.5f) * (ly - 0.5f));
                    const float leafAo = Clamp01((isInteriorTile ? 0.36f : 0.42f)
                                                 + 0.58f * (distFromCenter / 0.44f) * aoScale
                                                 + 0.16f * HashSigned(ls, 7u));
                    const float shade = Clamp01((isInteriorTile ? 0.22f : 0.46f)
                                                + 0.34f * HashSigned(ls, 8u)
                                                + 0.16f * (1.0f - by));
                    const float zOrd = Hash01(ls, 9u) + 0.24f * distFromCenter + 0.08f * static_cast<float>(depth);
                    plan.leaves.push_back({lx, ly, std::cos(leafAng), std::sin(leafAng),
                                           rx, ry, shade, leafAo, zOrd});
                }
            }
            px = nx;
            py = ny;
        }
        // Terminal rosette of 3 small leaves right at branch tip
        for (int t = 0; t < 3; ++t) {
            const uint32_t ts = bSeed * 73u + static_cast<uint32_t>(t * 19 + 3);
            const float ta = curA + (static_cast<float>(t) - 1.0f) * 0.52f + 0.12f * HashSigned(ts, 1u);
            const float rx = Lerp(0.020f, 0.032f, Hash01(ts, 2u));
            const float ry = rx * Lerp(0.52f, 0.66f, Hash01(ts, 3u));
            const float lx = px + std::cos(ta) * (rx * 0.85f);
            const float ly = py + std::sin(ta) * (rx * 0.85f);
            if (lx < 0.068f || lx > 0.932f || ly < 0.068f || ly > 0.932f) continue;
            const float ao = Clamp01((isInteriorTile ? 0.44f : 0.72f) + 0.18f * HashSigned(ts, 4u));
            const float sh = Clamp01((isInteriorTile ? 0.28f : 0.62f) + 0.24f * HashSigned(ts, 5u));
            plan.leaves.push_back({lx, ly, std::cos(ta), std::sin(ta), rx, ry, sh, ao, 0.95f + 0.05f * Hash01(ts, 6u)});
        }
    };

    // Main central woody stem from (0.50, 0.89) upward to (0.50, 0.13)
    const float stemStartX = 0.50f + 0.04f * HashSigned(baseSeed, 1u);
    addBranch(stemStartX, 0.89f, -0.5f * kPi + 0.08f * HashSigned(baseSeed, 2u),
              0.74f, 0.0095f, 0.0028f, 6, 4, baseSeed + 100u, isInteriorTile ? 0.65f : 0.92f, 0);

    // 11 radiating lateral branches + secondary twigs filling the sprig cluster organically
    const int numSub = 11;
    for (int b = 0; b < numSub; ++b) {
        const uint32_t bs = baseSeed + 500u + static_cast<uint32_t>(b) * 197u;
        const float frac = Lerp(0.10f, 0.88f, static_cast<float>(b) / static_cast<float>(numSub - 1));
        const float sx = stemStartX + 0.03f * HashSigned(bs, 1u);
        const float sy = Lerp(0.84f, 0.20f, frac);
        const float side = (b % 2 == 0) ? -1.0f : 1.0f;
        const float bAng = -0.5f * kPi + side * Lerp(0.48f, 1.48f, Hash01(bs, 2u));
        const float envelope = 1.0f - std::fabs(frac - 0.48f) * 0.92f;
        const float bLen = Lerp(0.24f, 0.42f, envelope);
        addBranch(sx, sy, bAng, bLen, 0.0062f, 0.0020f, 4, 4, bs, isInteriorTile ? 0.68f : 0.98f, 1);

        // Secondary fork off the midpoint of longer lateral branches for lush fine-twig fill
        if (bLen > 0.28f) {
            const float mx = std::clamp(sx + std::cos(bAng) * (bLen * 0.48f), 0.14f, 0.86f);
            const float my = std::clamp(sy + std::sin(bAng) * (bLen * 0.48f), 0.14f, 0.86f);
            const float fAng = bAng + side * Lerp(0.38f, 0.72f, Hash01(bs, 5u)) * ((b & 2) ? 1.0f : -1.0f);
            addBranch(mx, my, fAng, bLen * 0.56f, 0.0038f, 0.0016f, 3, 3, bs + 77u, isInteriorTile ? 0.65f : 1.0f, 2);
        }
    }

    std::sort(plan.leaves.begin(), plan.leaves.end(),
              [](const SprigLeaf2D& a, const SprigLeaf2D& b) { return a.zOrder < b.zOrder; });
    return plan;
}

float DistToSegSq(float px, float py, float x0, float y0, float x1, float y1) noexcept {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float l2 = dx * dx + dy * dy;
    const float t = (l2 > 1e-10f) ? Clamp01(((px - x0) * dx + (py - y0) * dy) / l2) : 0.0f;
    const float qx = x0 + dx * t - px;
    const float qy = y0 + dy * t - py;
    return qx * qx + qy * qy;
}

// Exact BFS nearest-opaque-texel edge-bleed dilation (ZERO contour-ring artifacts!):
// floods RGB smoothly from opaque leaf texels into alpha == 0 texels so bilinear filtering
// never produces bright/white or banded fringes at any mip level.
void DilateEdgeBleedRgba8(std::vector<uint8_t>& rgba, uint32_t w, uint32_t h, int maxDist) {
    const size_t n = static_cast<size_t>(w) * h;
    std::vector<int16_t> dist(n, -1);
    std::vector<uint32_t> queue;
    queue.reserve(n);

    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = static_cast<size_t>(y) * w + x;
            if (rgba[idx * 4u + 3u] >= 24u) {
                dist[idx] = 0;
                queue.push_back(static_cast<uint32_t>(idx));
            }
        }
    }

    size_t head = 0u;
    while (head < queue.size()) {
        const uint32_t cur = queue[head++];
        const int16_t cd = dist[cur];
        if (cd >= maxDist) continue;
        const int cx = static_cast<int>(cur % w);
        const int cy = static_cast<int>(cur / w);

        static constexpr int kDx[4] = {-1, 1, 0, 0};
        static constexpr int kDy[4] = {0, 0, -1, 1};
        for (int k = 0; k < 4; ++k) {
            const int nx = cx + kDx[k];
            const int ny = cy + kDy[k];
            if (nx < 0 || nx >= static_cast<int>(w) || ny < 0 || ny >= static_cast<int>(h)) continue;
            const size_t ni = static_cast<size_t>(ny) * w + static_cast<size_t>(nx);
            if (dist[ni] >= 0) continue;

            // Average already-settled 8-neighbors at distance <= cd for smooth bleed
            uint32_t sr = 0u, sg = 0u, sb = 0u, cnt = 0u;
            for (int oy = -1; oy <= 1; ++oy) {
                const int py = ny + oy;
                if (py < 0 || py >= static_cast<int>(h)) continue;
                for (int ox = -1; ox <= 1; ++ox) {
                    const int px = nx + ox;
                    if (px < 0 || px >= static_cast<int>(w)) continue;
                    const size_t pi = static_cast<size_t>(py) * w + static_cast<size_t>(px);
                    if (dist[pi] >= 0 && dist[pi] <= cd) {
                        sr += rgba[pi * 4u + 0u];
                        sg += rgba[pi * 4u + 1u];
                        sb += rgba[pi * 4u + 2u];
                        ++cnt;
                    }
                }
            }
            if (cnt > 0u) {
                rgba[ni * 4u + 0u] = static_cast<uint8_t>(sr / cnt);
                rgba[ni * 4u + 1u] = static_cast<uint8_t>(sg / cnt);
                rgba[ni * 4u + 2u] = static_cast<uint8_t>(sb / cnt);
                dist[ni] = static_cast<int16_t>(cd + 1);
                queue.push_back(static_cast<uint32_t>(ni));
            }
        }
    }

    // Far-empty transparent background texels get calibrated dark dusty-olive fallback RGB
    for (size_t i = 0; i < n; ++i) {
        if (dist[i] < 0) {
            rgba[i * 4u + 0u] = 44u;
            rgba[i * 4u + 1u] = 48u;
            rgba[i * 4u + 2u] = 30u;
        }
    }
}

float MeasureAlphaCoverage(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) noexcept {
    const size_t n = static_cast<size_t>(w) * h;
    if (n == 0u) return 0.0f;
    size_t pass = 0u;
    for (size_t i = 0; i < n; ++i) {
        if (rgba[i * 4u + 3u] >= 128u) ++pass;
    }
    return static_cast<float>(static_cast<double>(pass) / static_cast<double>(n));
}

SprigTextureAtlas BuildSprigAtlasImpl(uint32_t baseSize) {
    SprigTextureAtlas atlas{};
    const uint32_t safeSize = std::clamp(baseSize, 256u, 1024u);
    const uint32_t halfSize = safeSize / 2u;

    SprigMipLevel mip0{};
    mip0.width = safeSize;
    mip0.height = safeSize;
    mip0.rgba8.assign(static_cast<size_t>(safeSize) * safeSize * 4u, 0u);

    // Calibrated dark muted dusty-olive sRGB albedo matching 01_blue_gt_bridge.png
    // (sampled p5=(15,19,13), p50=(54,57,45), p90=(84,88,75): cool-dusty urban olive)
    const Vec3 colDeep  {0.18f, 0.21f, 0.14f};
    const Vec3 colMid   {0.38f, 0.41f, 0.30f};
    const Vec3 colLight {0.57f, 0.61f, 0.48f};
    const Vec3 colWood  {0.16f, 0.14f, 0.11f};

    // Render all 4 quadrants of the 2x2 atlas at 4x4 SSAA
    for (uint32_t tile = 0u; tile < 4u; ++tile) {
        const SprigTilePlan plan = BuildSprigTilePlan(tile);
        const uint32_t ox = (tile & 1u) * halfSize;
        const uint32_t oy = (tile >> 1u) * halfSize;

        // Spatial acceleration grid (16x16 bins) per tile so 4x4 SSAA on 1024x1024 runs in < 80 ms!
        constexpr int kBins = 16;
        std::array<std::vector<uint16_t>, kBins * kBins> leafBins{};
        for (size_t li = 0; li < plan.leaves.size(); ++li) {
            const SprigLeaf2D& lf = plan.leaves[li];
            const float pad = lf.rx * 1.15f;
            const int x0 = std::clamp(static_cast<int>(std::floor((lf.cx - pad) * kBins)), 0, kBins - 1);
            const int x1 = std::clamp(static_cast<int>(std::floor((lf.cx + pad) * kBins)), 0, kBins - 1);
            const int y0 = std::clamp(static_cast<int>(std::floor((lf.cy - pad) * kBins)), 0, kBins - 1);
            const int y1 = std::clamp(static_cast<int>(std::floor((lf.cy + pad) * kBins)), 0, kBins - 1);
            for (int by = y0; by <= y1; ++by) {
                for (int bx = x0; bx <= x1; ++bx) {
                    leafBins[static_cast<size_t>(by * kBins + bx)].push_back(static_cast<uint16_t>(li));
                }
            }
        }

        const float invHalf = 1.0f / static_cast<float>(halfSize);
        for (uint32_t ty = 0; ty < halfSize; ++ty) {
            const int by = std::min(kBins - 1, static_cast<int>(ty * kBins / halfSize));
            for (uint32_t tx = 0; tx < halfSize; ++tx) {
                const int bx = std::min(kBins - 1, static_cast<int>(tx * kBins / halfSize));
                const auto& bin = leafBins[static_cast<size_t>(by * kBins + bx)];

                Vec3 accRgb{0.0f, 0.0f, 0.0f};
                int hitCount = 0;

                // 4x4 stratified supersampling per texel
                for (int sy = 0; sy < 4; ++sy) {
                    const float py = (static_cast<float>(ty) + (static_cast<float>(sy) + 0.5f) * 0.25f) * invHalf;
                    for (int sx = 0; sx < 4; ++sx) {
                        const float px = (static_cast<float>(tx) + (static_cast<float>(sx) + 0.5f) * 0.25f) * invHalf;

                        bool hit = false;
                        Vec3 sampleCol{0.0f, 0.0f, 0.0f};

                        // Check twigs first (behind leaves)
                        for (const SprigTwigSeg2D& seg : plan.twigs) {
                            if (DistToSegSq(px, py, seg.x0, seg.y0, seg.x1, seg.y1) <= seg.radius * seg.radius) {
                                hit = true;
                                sampleCol = colWood * (0.65f + 0.55f * seg.shade);
                                break;
                            }
                        }

                        // Painter-order leaves (front-most last in sorted bin)
                        for (int bi = static_cast<int>(bin.size()) - 1; bi >= 0; --bi) {
                            const SprigLeaf2D& lf = plan.leaves[bin[static_cast<size_t>(bi)]];
                            const float dx = px - lf.cx;
                            const float dy = py - lf.cy;
                            const float u =  dx * lf.cosA + dy * lf.sinA;
                            const float v = -dx * lf.sinA + dy * lf.cosA;
                            const float nx = u / lf.rx;
                            const float ny = v / lf.ry;
                            // Pointed ovate leaf contour (slightly tapered at +nx tip!)
                            const float taper = 1.0f - 0.22f * std::max(0.0f, nx);
                            const float r2 = nx * nx + (ny / std::max(0.2f, taper)) * (ny / std::max(0.2f, taper));
                            if (r2 <= 1.0f) {
                                hit = true;
                                // Subtle midrib crease + base-to-tip tonal shift + AO
                                const float vein = 1.0f - 0.14f * std::exp(-ny * ny * 18.0f);
                                const float tipGrad = Clamp01(lf.shade + 0.10f * nx);
                                const Vec3 base = (tipGrad < 0.5f)
                                    ? Lerp(colDeep, colMid, tipGrad * 2.0f)
                                    : Lerp(colMid, colLight, (tipGrad - 0.5f) * 2.0f);
                                sampleCol = base * (lf.ao * vein);
                                break;
                            }
                        }

                        if (hit) {
                            accRgb = accRgb + sampleCol;
                            ++hitCount;
                        }
                    }
                }

                const size_t dst = (static_cast<size_t>(oy + ty) * safeSize + (ox + tx)) * 4u;
                if (hitCount > 0) {
                    const float invHit = 1.0f / static_cast<float>(hitCount);
                    const Vec3 avg = accRgb * invHit;
                    mip0.rgba8[dst + 0u] = static_cast<uint8_t>(std::lround(Clamp01(avg.x) * 255.0f));
                    mip0.rgba8[dst + 1u] = static_cast<uint8_t>(std::lround(Clamp01(avg.y) * 255.0f));
                    mip0.rgba8[dst + 2u] = static_cast<uint8_t>(std::lround(Clamp01(avg.z) * 255.0f));
                    mip0.rgba8[dst + 3u] = static_cast<uint8_t>(std::lround((static_cast<float>(hitCount) / 16.0f) * 255.0f));
                } else {
                    mip0.rgba8[dst + 3u] = 0u;
                }
            }
        }
    }

    DilateEdgeBleedRgba8(mip0.rgba8, mip0.width, mip0.height, 10);
    mip0.coverageAtHalf = MeasureAlphaCoverage(mip0.rgba8, mip0.width, mip0.height);
    const float targetCoverage = mip0.coverageAtHalf;
    atlas.mips.push_back(std::move(mip0));

    // Generate full coverage-preserving mipmap chain down to 1x1
    while (atlas.mips.back().width > 1u || atlas.mips.back().height > 1u) {
        const SprigMipLevel& prev = atlas.mips.back();
        const uint32_t nw = std::max(1u, prev.width / 2u);
        const uint32_t nh = std::max(1u, prev.height / 2u);

        SprigMipLevel cur{};
        cur.width = nw;
        cur.height = nh;
        cur.rgba8.resize(static_cast<size_t>(nw) * nh * 4u, 0u);
        std::vector<float> avgAlpha(static_cast<size_t>(nw) * nh, 0.0f);

        for (uint32_t y = 0; y < nh; ++y) {
            for (uint32_t x = 0; x < nw; ++x) {
                double sumR = 0.0, sumG = 0.0, sumB = 0.0, sumW = 0.0, sumA = 0.0;
                double rawR = 0.0, rawG = 0.0, rawB = 0.0;
                int count = 0;
                for (uint32_t dy = 0; dy < 2u; ++dy) {
                    const uint32_t py = std::min(prev.height - 1u, y * 2u + dy);
                    for (uint32_t dx = 0; dx < 2u; ++dx) {
                        const uint32_t px = std::min(prev.width - 1u, x * 2u + dx);
                        const size_t si = (static_cast<size_t>(py) * prev.width + px) * 4u;
                        const double a = static_cast<double>(prev.rgba8[si + 3u]) / 255.0;
                        const double r = static_cast<double>(prev.rgba8[si + 0u]);
                        const double g = static_cast<double>(prev.rgba8[si + 1u]);
                        const double b = static_cast<double>(prev.rgba8[si + 2u]);
                        sumR += r * a; sumG += g * a; sumB += b * a; sumW += a;
                        rawR += r; rawG += g; rawB += b;
                        sumA += a;
                        ++count;
                    }
                }
                const size_t di = (static_cast<size_t>(y) * nw + x) * 4u;
                if (sumW > 1e-6) {
                    cur.rgba8[di + 0u] = static_cast<uint8_t>(std::lround(std::clamp(sumR / sumW, 0.0, 255.0)));
                    cur.rgba8[di + 1u] = static_cast<uint8_t>(std::lround(std::clamp(sumG / sumW, 0.0, 255.0)));
                    cur.rgba8[di + 2u] = static_cast<uint8_t>(std::lround(std::clamp(sumB / sumW, 0.0, 255.0)));
                } else {
                    cur.rgba8[di + 0u] = static_cast<uint8_t>(std::lround(rawR / count));
                    cur.rgba8[di + 1u] = static_cast<uint8_t>(std::lround(rawG / count));
                    cur.rgba8[di + 2u] = static_cast<uint8_t>(std::lround(rawB / count));
                }
                avgAlpha[static_cast<size_t>(y) * nw + x] = static_cast<float>(sumA / count);
            }
        }

        // Binary-search alpha scale factor to preserve exact mip-0 coverage at alpha >= 0.5
        float lo = 0.25f, hi = 4.0f;
        for (int iter = 0; iter < 22; ++iter) {
            const float mid = 0.5f * (lo + hi);
            size_t pass = 0u;
            for (float a : avgAlpha) {
                const uint8_t q = static_cast<uint8_t>(std::lround(Clamp01(a * mid) * 255.0f));
                if (q >= 128u) ++pass;
            }
            const float cov = static_cast<float>(static_cast<double>(pass) / static_cast<double>(avgAlpha.size()));
            if (cov < targetCoverage) lo = mid;
            else hi = mid;
        }
        const float bestScale = 0.5f * (lo + hi);
        for (size_t i = 0; i < avgAlpha.size(); ++i) {
            cur.rgba8[i * 4u + 3u] = static_cast<uint8_t>(std::lround(Clamp01(avgAlpha[i] * bestScale) * 255.0f));
        }

        if (nw >= 8u && nh >= 8u) {
            DilateEdgeBleedRgba8(cur.rgba8, nw, nh, 4);
        }
        cur.coverageAtHalf = MeasureAlphaCoverage(cur.rgba8, nw, nh);
        atlas.mips.push_back(std::move(cur));
    }

    return atlas;
}

// ============================================================================
// Variant A Geometry Builder: Curved Intersecting Sprig Cards (Far/Med/Near)
// ============================================================================
// Emits a gently arched 4-triangle sprig card (center spine + 2 tilted wings)
// mapped cleanly into one quadrant of the 2x2 sprig atlas with bent bush normals.
void EmitCurvedSprigCardA(SliceBuilder& leaves, const ClumpSpec& c,
                          Vec3 center, Vec3 cardFwd, Vec3 cardUp,
                          float halfW, float halfH, float bendDepth,
                          uint32_t tileIdx, bool flipU) {
    const Vec3 f = Norm(cardFwd);
    Vec3 r = Cross(f, cardUp);
    if (Len(r) < 1e-5f) {
        Vec3 u{}, v{};
        BuildOrthonormalBasis(f, u, v);
        r = u;
    } else {
        r = Norm(r);
    }
    const Vec3 u = Norm(Cross(r, f)); // card face normal (outward)

    // Safe UV bounds inside the 2x2 atlas quadrant (inset 0.015 to prevent mip bleeding)
    const float uMin = (tileIdx & 1u) ? 0.515f : 0.015f;
    const float uMax = (tileIdx & 1u) ? 0.985f : 0.485f;
    const float vMin = (tileIdx >> 1u) ? 0.515f : 0.015f;
    const float vMax = (tileIdx >> 1u) ? 0.985f : 0.485f;
    const float uL = flipU ? uMax : uMin;
    const float uR = flipU ? uMin : uMax;
    const float uM = 0.5f * (uL + uR);

    // 3x2 curved grid via MakeNanGrid (rows: bottom, top; cols: left, mid-spine, right)
    auto g = MakeNanGrid(2u, 3u);
    auto clampG = [](Vec3 p) -> Vec3 { if (p.y < 0.015f) p.y = 0.015f; return p; };
    g.at(0u).at(0u) = clampG(center - f * halfH - r * halfW - u * bendDepth);
    g.at(0u).at(1u) = clampG(center - f * halfH + u * (bendDepth * 0.4f));
    g.at(0u).at(2u) = clampG(center - f * halfH + r * halfW - u * bendDepth);
    g.at(1u).at(0u) = clampG(center + f * halfH - r * halfW - u * bendDepth);
    g.at(1u).at(1u) = clampG(center + f * halfH + u * (bendDepth * 0.4f));
    g.at(1u).at(2u) = clampG(center + f * halfH + r * halfW - u * bendDepth);

    const std::array<std::array<Float2, 3>, 2> uvs = {{
        {{{uL, vMax}, {uM, vMax}, {uR, vMax}}},
        {{{uL, vMin}, {uM, vMin}, {uR, vMin}}},
    }};

    for (size_t col = 0; col < 2u; ++col) {
        const Vec3 p00 = g.at(0u).at(col);
        const Vec3 p10 = g.at(0u).at(col + 1u);
        const Vec3 p01 = g.at(1u).at(col);
        const Vec3 p11 = g.at(1u).at(col + 1u);
        const Vec3 n00 = ComputeBentCanopyNormal(p00, c, u, 0.76f);
        const Vec3 n10 = ComputeBentCanopyNormal(p10, c, u, 0.76f);
        const Vec3 n01 = ComputeBentCanopyNormal(p01, c, u, 0.76f);
        const Vec3 n11 = ComputeBentCanopyNormal(p11, c, u, 0.76f);

        leaves.AddTriRaw(p00, n00, uvs[0][col], p10, n10, uvs[0][col + 1u], p11, n11, uvs[1][col + 1u], true);
        leaves.AddTriRaw(p00, n00, uvs[0][col], p11, n11, uvs[1][col + 1u], p01, n01, uvs[1][col], true);
    }
}

void BuildVariantALeaves(SliceBuilder& leaves, Lod lod) {
    // With denser ~44% coverage sprigs, fewer cards give lush fullness AND lower overdraw (~4x)!
    // Near: 108 outer + 16 inner = 124 cards (496 T leaves)
    // Med:  54 outer + 8 inner   = 62 cards  (248 T leaves)
    // Far:  26 outer + 5 inner   = 31 cards  (124 T leaves, cutout sprigs -> ZERO smooth dome!)
    static constexpr std::array<int, 9> kOuterNear = {18, 15, 13, 11, 11, 14, 14, 6, 6}; // sum = 108
    static constexpr std::array<int, 9> kOuterMed  = { 9,  7,  7,  6,  5,  7,  7, 3, 3}; // sum = 54
    static constexpr std::array<int, 9> kOuterFar  = { 4,  4,  3,  3,  3,  3,  3, 2, 1}; // sum = 26

    const auto& counts = (lod == Lod::Near) ? kOuterNear : ((lod == Lod::Medium) ? kOuterMed : kOuterFar);
    const float cardRadiusScale = (lod == Lod::Near) ? 0.26f : ((lod == Lod::Medium) ? 0.35f : 0.46f);

    // 1) Deep dark interior shadow cards (tile 3 = dark dense interior sprig cluster!)
    const int innerCount = (lod == Lod::Near) ? 16 : ((lod == Lod::Medium) ? 8 : 5);
    for (int i = 0; i < innerCount; ++i) {
        const ClumpSpec& c = kShrub0Clumps[static_cast<size_t>(i) % kShrub0Clumps.size()];
        const uint32_t s = 9001u + static_cast<uint32_t>(i) * 131u;
        const float az = static_cast<float>(i) * kGoldenAngle + c.phase01 * kTwoPi;
        const float elev = Lerp(0.15f, 0.72f, Hash01(s, 1u));
        const float rH = std::sqrt(std::max(0.0f, 1.0f - elev * elev));
        const Vec3 dir = Norm({rH * std::cos(az), elev, rH * std::sin(az)});
        const Vec3 cen = ClumpEnvelopePoint(c, dir, 0.62f);
        const Vec3 out = Norm(Vec3{dir.x / c.radii.x, dir.y / c.radii.y, dir.z / c.radii.z});
        Vec3 tU{}, tV{};
        BuildOrthonormalBasis(out, tU, tV);
        const float roll = Hash01(s, 2u) * kTwoPi;
        const Vec3 fwd = Norm(tU * std::cos(roll) + tV * std::sin(roll));
        const float sz = cardRadiusScale * 1.18f;
        EmitCurvedSprigCardA(leaves, c, cen, fwd, out, sz, sz, sz * 0.22f, 3u, (i & 1) != 0);
    }

    // 2) Outer curved fine-leaved sprig cards across all 9 master clumps
    //    Note: Far STILL uses 30 curved cutout sprig cards with coverage-preserving mips ->
    //    ZERO smooth dome!
    for (size_t ci = 0; ci < kShrub0Clumps.size(); ++ci) {
        const ClumpSpec& c = kShrub0Clumps[ci];
        const int nCards = counts[ci];
        for (int i = 0; i < nCards; ++i) {
            const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(nCards);
            const float yDir = Lerp(0.95f, -0.46f, u);
            const float rRing = std::sqrt(std::max(0.0f, 1.0f - yDir * yDir));
            const uint32_t s = c.seed * 6151u + static_cast<uint32_t>(i) * 97u + 13u;
            const float theta = static_cast<float>(i) * kGoldenAngle + c.phase01 * kTwoPi
                                + 0.20f * HashSigned(s, 1u);
            const Vec3 dir = Norm({rRing * std::cos(theta), yDir, rRing * std::sin(theta)});
            const float radFrac = Lerp(0.80f, 0.96f, Hash01(s, 2u));
            const Vec3 cen = ClumpEnvelopePoint(c, dir, radFrac);
            const Vec3 surfOut = Norm(Vec3{dir.x / c.radii.x, dir.y / c.radii.y, dir.z / c.radii.z});

            Vec3 tU{}, tV{};
            BuildOrthonormalBasis(surfOut, tU, tV);
            const float spin = Hash01(s, 3u) * kTwoPi;
            const Vec3 tang = tU * std::cos(spin) + tV * std::sin(spin);
            // Slight organic tilt (12..28 deg) so intersecting cards show volumetric parallax
            const float tilt = Lerp(0.14f, 0.34f, Hash01(s, 4u));
            const Vec3 cardFwd = Norm(tang * (1.0f - tilt * 0.2f) + Vec3{0.0f, 0.22f, 0.0f} + surfOut * tilt);
            const Vec3 cardUp  = Norm(surfOut * 0.90f + Cross(cardFwd, surfOut) * (0.28f * HashSigned(s, 5u)));

            const float sz = cardRadiusScale * (c.isTrailing ? 0.84f : 1.0f) * Lerp(0.86f, 1.16f, Hash01(s, 6u));
            const uint32_t tile = static_cast<uint32_t>((i + ci) % 3u); // 3 varied outer sprig tiles
            EmitCurvedSprigCardA(leaves, c, cen, cardFwd, cardUp, sz, sz * 1.04f, sz * 0.24f,
                                 tile, Hash01(s, 7u) > 0.5f);
        }
    }
}

// ============================================================================
// VARIANT B: Pure-Geometry Tiny Leaves via Instanced Twigs (Zero Alpha-Test!)
// ============================================================================
// Helper: emit one tiny pointed 1-tri ovate leaf blade (2.2..3.8 cm at Near!).
void EmitMicroLeaf1Tri(SliceBuilder& leaves, Vec3 pBase, Vec3 dirFwd, Vec3 upOut,
                       float length, float halfWidth, float tint01, float phase01, float windWeight,
                       const ClumpSpec* bushClump = nullptr) {
    const Vec3 fwd = Norm(dirFwd);
    Vec3 right = Cross(fwd, upOut);
    if (Len(right) < 1e-5f) {
        Vec3 u{}, v{};
        BuildOrthonormalBasis(fwd, u, v);
        right = u;
    } else {
        right = Norm(right);
    }
    const Vec3 up = Norm(Cross(right, fwd));

    const Vec3 pL = pBase + fwd * (length * 0.14f) - right * halfWidth + up * (halfWidth * 0.18f);
    const Vec3 pR = pBase + fwd * (length * 0.14f) + right * halfWidth + up * (halfWidth * 0.18f);
    const Vec3 pT = pBase + fwd * length - up * (length * 0.12f);

    const Vec3 cr = Cross(pR - pL, pT - pL);
    if (Len(cr) <= 1e-9f) return;
    const Vec3 fN = Norm(cr);

    auto calcN = [&](Vec3 pt, Vec3 localOffset) -> Vec3 {
        const Vec3 ln = Norm(fN + localOffset);
        if (bushClump != nullptr) {
            return ComputeBentCanopyNormal(pt, *bushClump, ln, 0.72f);
        }
        return ln;
    };

    const Vec3 nL = calcN(pL, -right * 0.16f);
    const Vec3 nR = calcN(pR,  right * 0.16f);
    const Vec3 nT = calcN(pT,  fwd   * 0.12f);

    const float tBase = Clamp01(tint01 - 0.05f);
    const float tTip  = Clamp01(tint01 + 0.07f);
    const float wBase = bushClump ? ComputeLeafWindWeight(pL, 0.0f) : windWeight;
    const float wR    = bushClump ? ComputeLeafWindWeight(pR, 0.0f) : windWeight;
    const float wTip  = bushClump ? ComputeLeafWindWeight(pT, 0.06f) : Clamp01(windWeight + 0.06f);
    const float tipPh = std::fmod(phase01 + 0.012f, 1.0f);

    leaves.AddTriPacked(pL, nL, tBase, phase01, wBase,
                        pR, nR, tBase, phase01, wR,
                        pT, nT, tTip,  tipPh,   wTip);
}

// Build one reusable fine-leaved twig archetype in local space (origin at twig base 0,0,0).
// Near: ~380..420 TINY 2.4..3.8 cm pointed geometric leaves + thin woody forks (~440 T total).
// Med:  ~175 slightly fuller 3.8..5.5 cm leaves + thin woody stem (~187 T total).
// Far:  ~95 ragged coarse-twig foliage tufts (6.5..9.5 cm) -> ZERO smooth dome! (~101 T total).
FoliageSlices BuildTwigArchetypeImpl(SceneGeometry& scene, uint32_t archetypeId, Lod lod) {
    const uint32_t arch = archetypeId % kTwigArchetypeCountB;
    const uint32_t seed = 7001u + arch * 12377u;

    FoliageSlices out{};

    // 1) Thin woody twig spine + 2 forks (Near) or single thin spine (Med/Far)
    {
        SliceBuilder wood(scene, 3u);
        const float twigLen = (arch == 0u) ? 0.42f : ((arch == 1u) ? 0.45f : 0.38f);
        const float archX = (arch == 1u) ? 0.08f : ((arch == 2u) ? -0.06f : 0.03f);
        const float archZ = (arch == 0u) ? 0.07f : 0.12f;
        const StemSpec mainStem{
            {0.0f, 0.0f, 0.0f},
            {archX * 0.4f, twigLen * 0.36f, archZ * 0.35f},
            {archX * 0.8f, twigLen * 0.72f, archZ * 0.75f},
            {archX, twigLen, archZ},
            0.0055f, 0.0018f, 0.0f
        };
        if (lod == Lod::Near) {
            EmitWoodTube(wood, mainStem, 2, 3, seed + 1u, false); // 12 T
            for (int f = 0; f < 2; ++f) {
                const float side = (f == 0) ? -1.0f : 1.0f;
                const Vec3 fBase = EvalBezier(mainStem.p0, mainStem.p1, mainStem.p2, mainStem.p3, f == 0 ? 0.32f : 0.56f);
                const Vec3 fEnd = fBase + Vec3{side * 0.13f, 0.12f, 0.05f * (f == 0 ? 1.0f : -1.0f)};
                const StemSpec fork{fBase, Lerp(fBase, fEnd, 0.35f), Lerp(fBase, fEnd, 0.70f), fEnd, 0.0038f, 0.0014f, 0.0f};
                EmitWoodTube(wood, fork, 1, 3, seed + 20u + static_cast<uint32_t>(f), false);
            }
        } else {
            EmitWoodTube(wood, mainStem, 1, 3, seed + 1u, false); // 6 T
        }
        out.wood = wood.Finish();
    }

    // 2) Dense tiny geometric leaves clustered in lush outward-facing 3D privet rosettes
    {
        SliceBuilder leaves(scene, 3u);
        const float twigLen = (arch == 0u) ? 0.42f : ((arch == 1u) ? 0.45f : 0.38f);
        const float archX = (arch == 1u) ? 0.08f : ((arch == 2u) ? -0.06f : 0.03f);
        const float archZ = (arch == 0u) ? 0.07f : 0.12f;
        const StemSpec mainStem{
            {0.0f, 0.0f, 0.0f},
            {archX * 0.4f, twigLen * 0.36f, archZ * 0.35f},
            {archX * 0.8f, twigLen * 0.72f, archZ * 0.75f},
            {archX, twigLen, archZ},
            0.0055f, 0.0018f, 0.0f
        };

        // Near: 24 x 16 = 384 lush tiny 3.0..4.8 cm leaves per twig (x 38 twigs -> ~14.6k outer leaves!)
        // Med:  16 x 11 = 176 dense 4.4..6.4 cm leaves per twig (x 30 twigs -> ~5.3k outer leaves!)
        // Far:  11 x 7  = 77 compact 5.8..7.8 cm clustered tuft blades per twig (x 18 twigs -> ~1.38k outer!)
        const int subShootCount = (lod == Lod::Near) ? 24 : ((lod == Lod::Medium) ? 16 : 11);
        const int leavesPerSub  = (lod == Lod::Near) ? 16 : ((lod == Lod::Medium) ? 11 : 7);
        const float baseLeafLen = (lod == Lod::Near) ? 0.041f : ((lod == Lod::Medium) ? 0.056f : 0.072f);
        const float widthRatio  = (lod == Lod::Near) ? 0.64f  : ((lod == Lod::Medium) ? 0.68f  : 0.74f);

        for (int s = 0; s < subShootCount; ++s) {
            const uint32_t ss = seed + 300u + static_cast<uint32_t>(s) * 97u;
            const float tAlong = Lerp(0.06f, 0.98f, (static_cast<float>(s) + 0.5f) / static_cast<float>(subShootCount));
            const Vec3 stemPos = EvalBezier(mainStem.p0, mainStem.p1, mainStem.p2, mainStem.p3, tAlong);
            const Vec3 stemDir = Norm(EvalBezierDeriv(mainStem.p0, mainStem.p1, mainStem.p2, mainStem.p3, tAlong));
            Vec3 sU{}, sV{};
            BuildOrthonormalBasis(stemDir, sU, sV);

            const float az = static_cast<float>(s) * kGoldenAngle + 0.22f * HashSigned(ss, 1u);
            const Vec3 radDir = sU * std::cos(az) + sV * std::sin(az);
            const float splay = Lerp(0.95f, 0.36f, tAlong);
            const Vec3 subAxis = Norm(stemDir * (1.0f - splay * 0.42f) + radDir * splay);
            const float subLen = Lerp(0.20f, 0.10f, tAlong) * (arch == 2u ? 1.12f : 1.0f);

            Vec3 bU{}, bV{};
            BuildOrthonormalBasis(subAxis, bU, bV);

            for (int k = 0; k < leavesPerSub; ++k) {
                const uint32_t ls = ss * 29u + static_cast<uint32_t>(k) * 19u + 7u;
                const float f = (static_cast<float>(k) + 0.5f) / static_cast<float>(leavesPerSub);
                const float lPhi = static_cast<float>(k) * kGoldenAngle + Hash01(ls, 1u) * 0.45f;
                const Vec3 lRad = bU * std::cos(lPhi) + bV * std::sin(lPhi);

                const Vec3 pos = stemPos + subAxis * (subLen * f) + lRad * (0.026f * (0.35f + 0.65f * f));
                const Vec3 lDir = Norm(subAxis * Lerp(0.40f, 0.82f, f) + lRad * Lerp(0.88f, 0.44f, f)
                                       + Vec3{0.0f, 0.18f, 0.0f});
                // Outward-facing normal bias along twig exterior (+Y and radial out) so backface culling
                // never hollows out the foliage mass!
                const Vec3 lUp = Norm(Vec3{0.0f, 0.68f, 0.0f} + radDir * 0.62f + subAxis * 0.32f + lRad * 0.22f);

                const float len = baseLeafLen * Lerp(0.76f, 1.24f, Hash01(ls, 2u));
                const float hw = len * widthRatio * Lerp(0.86f, 1.16f, Hash01(ls, 3u));
                const float localTint = Clamp01(0.22f + 0.50f * tAlong + 0.18f * f + 0.14f * HashSigned(ls, 4u));
                const float localW = Clamp01(0.15f + 0.85f * tAlong);

                EmitMicroLeaf1Tri(leaves, pos, lDir, lUp, len, hw, localTint, 0.0f, localW, nullptr);
            }
        }
        out.leaves = leaves.Finish();
    }
    return out;
}

std::vector<TwigInstance> BuildShrub0VariantBLayoutImpl(Lod lod) {
    // Instanced twig counts across the 9 master clumps:
    // Near: 38 twigs + dense dark inner foliage tufts (~16,400 T total)
    // Med:  30 twigs + dense dark inner foliage tufts (~6,100 T total)
    // Far:  18 compact ragged-spray twigs + dark inner foliage tufts (~1,520 T total, ZERO smooth dome!)
    static constexpr std::array<int, 9> kTwigsNear = {7, 6, 5, 4, 4, 5, 4, 2, 1}; // sum = 38
    static constexpr std::array<int, 9> kTwigsMed  = {5, 5, 4, 3, 3, 4, 4, 2, 1}; // sum = 31
    static constexpr std::array<int, 9> kTwigsFar  = {4, 3, 3, 2, 2, 3, 3, 1, 1}; // sum = 22

    const auto& counts = (lod == Lod::Near) ? kTwigsNear : ((lod == Lod::Medium) ? kTwigsMed : kTwigsFar);
    const float baseScale = (lod == Lod::Near) ? 1.14f : ((lod == Lod::Medium) ? 1.20f : 1.20f);

    std::vector<TwigInstance> out;
    out.reserve(40u);

    for (size_t ci = 0; ci < kShrub0Clumps.size(); ++ci) {
        const ClumpSpec& c = kShrub0Clumps[ci];
        const int n = counts[ci];
        for (int i = 0; i < n; ++i) {
            const uint32_t s = c.seed * 8831u + static_cast<uint32_t>(i) * 173u + 19u;
            const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(n);
            const float yDir = Lerp(0.90f, -0.52f, u);
            const float rRing = std::sqrt(std::max(0.0f, 1.0f - yDir * yDir));
            const float theta = static_cast<float>(i) * kGoldenAngle + c.phase01 * kTwoPi
                                + 0.22f * HashSigned(s, 1u);
            const Vec3 dir = Norm({rRing * std::cos(theta), yDir, rRing * std::sin(theta)});
            const Vec3 anchor = ClumpEnvelopePoint(c, dir, Lerp(0.40f, 0.60f, Hash01(s, 2u)));

            // Orient twig +Y outward along clump direction (with gentle upward lift so lower skirt stays full!)
            const Vec3 aim = Norm(dir + Vec3{0.0f, 0.34f, 0.0f});
            const float yaw = std::atan2(aim.x, aim.z) + 0.25f * HashSigned(s, 3u);
            const float horiz = std::sqrt(aim.x * aim.x + aim.z * aim.z);
            const float pitch = std::atan2(horiz, std::max(0.05f, aim.y)) + 0.14f * HashSigned(s, 4u);
            const float roll = 0.35f * HashSigned(s, 5u);

            TwigInstance inst{};
            inst.offset = {anchor.x, anchor.y, anchor.z};
            inst.yawRad = yaw;
            inst.pitchRad = pitch;
            inst.rollRad = roll;
            inst.scale = baseScale * (c.isTrailing ? 0.78f : 1.0f) * Lerp(0.86f, 1.16f, Hash01(s, 6u));
            inst.archetypeId = static_cast<uint32_t>((i + ci) % kTwigArchetypeCountB);
            inst.tintShift = c.tintBias + 0.06f * HashSigned(s, 7u);
            inst.phase01 = std::fmod(c.phase01 + 0.04f * HashSigned(s, 8u) + 1.0f, 1.0f);
            out.push_back(inst);
        }
    }
    return out;
}

} // namespace

SprigTextureAtlas BuildSprigAtlasA(uint32_t baseSize) {
    return BuildSprigAtlasImpl(baseSize);
}

FoliageSlices BuildShrub0VariantA(SceneGeometry& scene, Lod lod) {
    FoliageSlices out{};
    {
        SliceBuilder wood(scene, 3u);
        BuildSharedShrubBaseWood(wood, lod);
        out.wood = wood.Finish();
    }
    {
        SliceBuilder leaves(scene, 3u);
        BuildVariantALeaves(leaves, lod);
        out.leaves = leaves.Finish();
    }
    return out;
}

FoliageSlices BuildTwigArchetypeB(SceneGeometry& scene, uint32_t archetypeId, Lod lod) {
    return BuildTwigArchetypeImpl(scene, archetypeId, lod);
}

std::vector<TwigInstance> BuildShrub0VariantBLayout(Lod lod) {
    return BuildShrub0VariantBLayoutImpl(lod);
}

FoliageSlices BakeShrub0VariantB(SceneGeometry& scene, Lod lod) {
    // Build the 3 reusable twig archetypes once into a temporary scratch SceneGeometry
    SceneGeometry archGeom{};
    std::array<FoliageSlices, kTwigArchetypeCountB> archSlices{};
    for (uint32_t a = 0; a < kTwigArchetypeCountB; ++a) {
        archSlices[a] = BuildTwigArchetypeImpl(archGeom, a, lod);
    }

    const std::vector<TwigInstance> layout = BuildShrub0VariantBLayoutImpl(lod);
    FoliageSlices out{};

    // 1) Shared base wood + instanced twig stems
    {
        SliceBuilder wood(scene, 3u);
        BuildSharedShrubBaseWood(wood, lod);

        for (const TwigInstance& inst : layout) {
            const MeshSlice& src = archSlices[inst.archetypeId].wood;
            const uint32_t tris = src.indexCount / 3u;
            const Vec3 off{inst.offset.x, inst.offset.y, inst.offset.z};
            for (uint32_t t = 0; t < tris; ++t) {
                const Vertex& v0 = archGeom.vertices[static_cast<size_t>(src.vertexOffset) + archGeom.indices[src.indexOffset + t * 3u + 0u]];
                const Vertex& v1 = archGeom.vertices[static_cast<size_t>(src.vertexOffset) + archGeom.indices[src.indexOffset + t * 3u + 1u]];
                const Vertex& v2 = archGeom.vertices[static_cast<size_t>(src.vertexOffset) + archGeom.indices[src.indexOffset + t * 3u + 2u]];

                auto xformP = [&](Float3 p) -> Vec3 {
                    Vec3 r = RotateEuler({p.x * inst.scale, p.y * inst.scale, p.z * inst.scale},
                                         inst.yawRad, inst.pitchRad, inst.rollRad) + off;
                    if (r.y < 0.01f) r.y = 0.01f;
                    return r;
                };
                auto xformN = [&](Float3 n) -> Vec3 {
                    return Norm(RotateEuler({n.x, n.y, n.z}, inst.yawRad, inst.pitchRad, inst.rollRad));
                };

                const Vec3 p0 = xformP(v0.pos), p1 = xformP(v1.pos), p2 = xformP(v2.pos);
                wood.AddTriPacked(p0, xformN(v0.normal), v0.uv.x, inst.phase01, ComputeWoodWindWeight(p0),
                                  p1, xformN(v1.normal), v1.uv.x, inst.phase01, ComputeWoodWindWeight(p1),
                                  p2, xformN(v2.normal), v2.uv.x, inst.phase01, ComputeWoodWindWeight(p2));
            }
        }
        out.wood = wood.Finish();
    }

    // 2) Recessed near-black inner shadow leaf clusters (prevents sky leaks through twigs, ZERO smooth sphere!)
    //    + instanced fine-leaved twigs with bush-wide bent canopy normals & locked uv.x/uv.y!
    {
        SliceBuilder leaves(scene, 3u);

        // 2a) Recessed crinkled near-black-olive inner shadow foliage massing inside each clump
        //     (0.58..0.72 of clump envelope, built via MakeNanGrid with high-frequency jagged leaf-tuft
        //     crinkling + deep interior tint uv.x=0.01..0.10): blocks sky/building light leaks through the
        //     bush core so crevices look almost black-olive ("prawie czarna w glebi") while outer instanced
        //     twigs form 100% of the ragged fine-leaved silhouette!
        const int crinkleLat = (lod == Lod::Near) ? 4 : ((lod == Lod::Medium) ? 3 : 3);
        const int crinkleLon = (lod == Lod::Near) ? 6 : ((lod == Lod::Medium) ? 5 : 4);
        const size_t coreClumps = (lod == Lod::Far) ? 7u : kShrub0Clumps.size();
        for (size_t ci = 0; ci < coreClumps; ++ci) {
            const ClumpSpec& c = kShrub0Clumps[ci];
            auto grid = MakeNanGrid(static_cast<size_t>(crinkleLat + 1), static_cast<size_t>(crinkleLon + 1));
            for (int r = 0; r <= crinkleLat; ++r) {
                const float vf = static_cast<float>(r) / static_cast<float>(crinkleLat);
                const float elev = Lerp(-0.42f * kPi, 0.46f * kPi, vf);
                const float ce = std::cos(elev), se = std::sin(elev);
                for (int s = 0; s <= crinkleLon; ++s) {
                    const int sw = s % crinkleLon;
                    const float az = (static_cast<float>(sw) / static_cast<float>(crinkleLon)) * kTwoPi + c.phase01 * kTwoPi;
                    const Vec3 dir = Norm({ce * std::cos(az), se, ce * std::sin(az)});
                    const uint32_t hs = c.seed * 4129u + static_cast<uint32_t>(r * 37 + sw * 13);
                    const float crinkle = Lerp(0.45f, 0.62f, Hash01(hs, 1u));
                    Vec3 pt = ClumpEnvelopePoint(c, dir, crinkle);
                    if (pt.y < 0.05f) pt.y = 0.05f;
                    grid.at(static_cast<size_t>(r)).at(static_cast<size_t>(s)) = pt;
                }
            }
            for (int r = 0; r < crinkleLat; ++r) {
                for (int s = 0; s < crinkleLon; ++s) {
                    const Vec3 p00 = grid.at(static_cast<size_t>(r)).at(static_cast<size_t>(s));
                    const Vec3 p10 = grid.at(static_cast<size_t>(r)).at(static_cast<size_t>(s + 1));
                    const Vec3 p01 = grid.at(static_cast<size_t>(r + 1)).at(static_cast<size_t>(s));
                    const Vec3 p11 = grid.at(static_cast<size_t>(r + 1)).at(static_cast<size_t>(s + 1));
                    const uint32_t hs = c.seed * 911u + static_cast<uint32_t>(r * 23 + s * 7);
                    const float hBoost = 0.14f * Clamp01(p00.y / kShrubMaxY);
                    const float t0 = Clamp01(0.11f + hBoost + 0.12f * Hash01(hs, 1u));
                    const float t1 = Clamp01(0.11f + hBoost + 0.12f * Hash01(hs, 2u));
                    const Vec3 n00 = ComputeBentCanopyNormal(p00, c, Norm(p00 - c.center), 0.75f);
                    const Vec3 n10 = ComputeBentCanopyNormal(p10, c, Norm(p10 - c.center), 0.75f);
                    const Vec3 n01 = ComputeBentCanopyNormal(p01, c, Norm(p01 - c.center), 0.75f);
                    const Vec3 n11 = ComputeBentCanopyNormal(p11, c, Norm(p11 - c.center), 0.75f);
                    leaves.AddTriPacked(p00, n00, t0, c.phase01, ComputeLeafWindWeight(p00, 0.0f),
                                        p10, n10, t0, c.phase01, ComputeLeafWindWeight(p10, 0.0f),
                                        p11, n11, t1, c.phase01, ComputeLeafWindWeight(p11, 0.0f));
                    leaves.AddTriPacked(p00, n00, t0, c.phase01, ComputeLeafWindWeight(p00, 0.0f),
                                        p11, n11, t1, c.phase01, ComputeLeafWindWeight(p11, 0.0f),
                                        p01, n01, t1, c.phase01, ComputeLeafWindWeight(p01, 0.0f));
                }
            }
        }

        // 2b) Overlapping mid-layer dark-olive foliage tuft buds (breaks up core outline with jagged leaf sprays!)
        const int tuftCount = (lod == Lod::Near) ? 140 : ((lod == Lod::Medium) ? 90 : 48);
        const float tuftLen = (lod == Lod::Near) ? 0.125f : ((lod == Lod::Medium) ? 0.150f : 0.175f);
        for (int i = 0; i < tuftCount; ++i) {
            const ClumpSpec& c = kShrub0Clumps[static_cast<size_t>(i) % kShrub0Clumps.size()];
            const uint32_t s = 17001u + static_cast<uint32_t>(i) * 89u;
            const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(tuftCount);
            const float yDir = Lerp(0.92f, -0.50f, u);
            const float rRing = std::sqrt(std::max(0.0f, 1.0f - yDir * yDir));
            const float theta = static_cast<float>(i) * kGoldenAngle + c.phase01 * kTwoPi;
            const Vec3 dir = Norm({rRing * std::cos(theta), yDir, rRing * std::sin(theta)});
            const Vec3 pos = ClumpEnvelopePoint(c, dir, Lerp(0.68f, 0.86f, Hash01(s, 1u)));
            const Vec3 surfOut = Norm(Vec3{dir.x / c.radii.x, dir.y / c.radii.y, dir.z / c.radii.z});
            Vec3 tU{}, tV{};
            BuildOrthonormalBasis(surfOut, tU, tV);
            const float baseA = Hash01(s, 2u) * kTwoPi;
            for (int p = 0; p < 2; ++p) {
                const float a = baseA + static_cast<float>(p) * kPi + 0.35f * HashSigned(s, 10u + static_cast<uint32_t>(p));
                const Vec3 lDir = Norm(tU * std::cos(a) + tV * std::sin(a) + surfOut * 0.20f);
                const float darkTint = Clamp01(0.05f + 0.16f * Hash01(s, 20u + static_cast<uint32_t>(p)) + 0.08f * Clamp01(pos.y));
                EmitMicroLeaf1Tri(leaves, pos - lDir * (tuftLen * 0.25f), lDir, surfOut,
                                  tuftLen * Lerp(0.84f, 1.16f, Hash01(s, 30u + static_cast<uint32_t>(p))),
                                  tuftLen * 0.56f, darkTint, c.phase01, ComputeLeafWindWeight(pos, 0.0f), &c);
            }
        }

        // Bake all instanced twigs with bush-wide bent canopy normals + shrub-space tint & wind
        for (const TwigInstance& inst : layout) {
            const MeshSlice& src = archSlices[inst.archetypeId].leaves;
            const uint32_t tris = src.indexCount / 3u;
            const Vec3 off{inst.offset.x, inst.offset.y, inst.offset.z};

            // Find nearest clump for coherent bent normal & tint
            size_t ci = 0u;
            float bestD2 = 1e9f;
            for (size_t k = 0; k < kShrub0Clumps.size(); ++k) {
                const Vec3 dd = off - kShrub0Clumps[k].center;
                const float d2 = Dot(dd, dd);
                if (d2 < bestD2) { bestD2 = d2; ci = k; }
            }
            const ClumpSpec& clump = kShrub0Clumps[ci];

            for (uint32_t t = 0; t < tris; ++t) {
                const Vertex& v0 = archGeom.vertices[static_cast<size_t>(src.vertexOffset) + archGeom.indices[src.indexOffset + t * 3u + 0u]];
                const Vertex& v1 = archGeom.vertices[static_cast<size_t>(src.vertexOffset) + archGeom.indices[src.indexOffset + t * 3u + 1u]];
                const Vertex& v2 = archGeom.vertices[static_cast<size_t>(src.vertexOffset) + archGeom.indices[src.indexOffset + t * 3u + 2u]];

                auto xformP = [&](Float3 p) -> Vec3 {
                    Vec3 r = RotateEuler({p.x * inst.scale, p.y * inst.scale, p.z * inst.scale},
                                         inst.yawRad, inst.pitchRad, inst.rollRad) + off;
                    if (r.y < 0.015f) r.y = 0.015f;
                    return r;
                };
                auto xformN = [&](Vec3 wp, Float3 ln) -> Vec3 {
                    const Vec3 wn = Norm(RotateEuler({ln.x, ln.y, ln.z}, inst.yawRad, inst.pitchRad, inst.rollRad));
                    return ComputeBentCanopyNormal(wp, clump, wn, 0.72f);
                };
                auto calcTint = [&](Vec3 wp, float localU) -> float {
                    const Vec3 dc = wp - clump.center;
                    const float rf = std::sqrt((dc.x * dc.x) / (clump.radii.x * clump.radii.x) +
                                               (dc.y * dc.y) / (clump.radii.y * clump.radii.y) +
                                               (dc.z * dc.z) / (clump.radii.z * clump.radii.z));
                    return ComputeLeafTint(wp, clump, rf, (localU - 0.5f) * 0.28f + inst.tintShift, 0.0f);
                };

                const Vec3 p0 = xformP(v0.pos), p1 = xformP(v1.pos), p2 = xformP(v2.pos);
                const float tipBonus = (t % 3u == 2u) ? 0.06f : 0.02f;
                leaves.AddTriPacked(p0, xformN(p0, v0.normal), calcTint(p0, v0.uv.x), inst.phase01, ComputeLeafWindWeight(p0, 0.0f),
                                    p1, xformN(p1, v1.normal), calcTint(p1, v1.uv.x), inst.phase01, ComputeLeafWindWeight(p1, 0.0f),
                                    p2, xformN(p2, v2.normal), calcTint(p2, v2.uv.x), inst.phase01, ComputeLeafWindWeight(p2, tipBonus));
            }
        }
        out.leaves = leaves.Finish();
    }

    return out;
}

} // namespace nagi::foliage_r2
