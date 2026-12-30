// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

#include "foliage_r3_mesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <vector>

namespace nagi::foliage_r3 {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;
constexpr float kGoldenAngle = 2.39996322972865332f;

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
// Bezier Woody Tube Emitter (MakeNanGrid + .at()) for Shrubs & Street Trees
// ============================================================================
struct WoodTubeSpec {
    Vec3 p0, p1, p2, p3;
    float rBase, rTip;
    float phase01;
    float maxHeightForWind;
    float windScale;
    float flareBase;
    bool clampGround;
    bool capTip;
};

Vec3 EvalBezier(Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, float t) noexcept {
    const float u = 1.0f - t;
    return p0 * (u * u * u) + p1 * (3.0f * u * u * t) + p2 * (3.0f * u * t * t) + p3 * (t * t * t);
}

Vec3 EvalBezierDeriv(Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, float t) noexcept {
    const float u = 1.0f - t;
    return (p1 - p0) * (3.0f * u * u) + (p2 - p1) * (6.0f * u * t) + (p3 - p2) * (3.0f * t * t);
}

float EvalWoodWindWeight(Vec3 p, float maxH, float scale) noexcept {
    if (p.y <= 0.12f) return 0.0f;
    const float h = Clamp01((p.y - 0.12f) / std::max(0.5f, maxH - 0.12f));
    return Clamp01(scale * h * h);
}

void EmitWoodTube(SliceBuilder& wood, const WoodTubeSpec& spec, int rings, int sides, uint32_t seed) {
    auto grid = MakeNanGrid(static_cast<size_t>(rings + 1), static_cast<size_t>(sides + 1));
    std::vector<Vec3> centers(static_cast<size_t>(rings + 1));

    for (int r = 0; r <= rings; ++r) {
        const float t = static_cast<float>(r) / static_cast<float>(rings);
        Vec3 cen = EvalBezier(spec.p0, spec.p1, spec.p2, spec.p3, t);
        if (spec.clampGround && r == 0) cen.y = 0.0f;
        centers.at(static_cast<size_t>(r)) = cen;

        const Vec3 tang = Norm(EvalBezierDeriv(spec.p0, spec.p1, spec.p2, spec.p3, t));
        Vec3 uA{}, vA{};
        BuildOrthonormalBasis(tang, uA, vA);

        const float flare = (r == 0) ? spec.flareBase : ((r == 1 && spec.flareBase > 1.3f) ? 1.12f : 1.0f);
        const float rad = Lerp(spec.rBase, spec.rTip, std::pow(t, 0.85f)) * flare;
        for (int s = 0; s <= sides; ++s) {
            const int sw = s % sides;
            const float ang = (static_cast<float>(sw) / static_cast<float>(sides)) * kTwoPi;
            // Subtle root buttress fluting at base + bark gnarl
            const float flute = (r == 0 && spec.flareBase > 1.3f) ? (1.0f + 0.12f * std::cos(ang * 4.0f)) : 1.0f;
            const float gnarl = 1.0f + 0.10f * HashSigned(seed, static_cast<uint32_t>(r * 19 + sw));
            Vec3 pt = cen + (uA * std::cos(ang) + vA * std::sin(ang)) * (rad * gnarl * flute);
            if (spec.clampGround && r == 0) pt.y = 0.0f;
            if (spec.clampGround && pt.y < 0.0f) pt.y = 0.0f;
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

            const float furrow = 0.14f * std::sin(static_cast<float>(s) * 2.1f + static_cast<float>(r) * 1.3f);
            const float kA = Clamp01(0.18f + 0.44f * tA + furrow);
            const float kB = Clamp01(0.18f + 0.44f * tB + furrow);
            wood.AddTriPacked(p00, n00, kA, spec.phase01, EvalWoodWindWeight(p00, spec.maxHeightForWind, spec.windScale),
                              p10, n10, kA, spec.phase01, EvalWoodWindWeight(p10, spec.maxHeightForWind, spec.windScale),
                              p11, n11, kB, spec.phase01, EvalWoodWindWeight(p11, spec.maxHeightForWind, spec.windScale));
            wood.AddTriPacked(p00, n00, kA, spec.phase01, EvalWoodWindWeight(p00, spec.maxHeightForWind, spec.windScale),
                              p11, n11, kB, spec.phase01, EvalWoodWindWeight(p11, spec.maxHeightForWind, spec.windScale),
                              p01, n01, kB, spec.phase01, EvalWoodWindWeight(p01, spec.maxHeightForWind, spec.windScale));
        }
    }

    if (spec.capTip) {
        const Vec3 tip = centers.at(static_cast<size_t>(rings)) +
                         Norm(EvalBezierDeriv(spec.p0, spec.p1, spec.p2, spec.p3, 1.0f)) * (spec.rTip * 1.4f);
        const Vec3 tipN = Norm(EvalBezierDeriv(spec.p0, spec.p1, spec.p2, spec.p3, 1.0f));
        const float wTip = EvalWoodWindWeight(tip, spec.maxHeightForWind, spec.windScale);
        for (int s = 0; s < sides; ++s) {
            const Vec3 p0 = grid.at(static_cast<size_t>(rings)).at(static_cast<size_t>(s));
            const Vec3 p1 = grid.at(static_cast<size_t>(rings)).at(static_cast<size_t>(s + 1));
            const Vec3 n0 = Norm(p0 - centers.at(static_cast<size_t>(rings)));
            const Vec3 n1 = Norm(p1 - centers.at(static_cast<size_t>(rings)));
            wood.AddTriPacked(p0, n0, 0.55f, spec.phase01, EvalWoodWindWeight(p0, spec.maxHeightForWind, spec.windScale),
                              p1, n1, 0.55f, spec.phase01, EvalWoodWindWeight(p1, spec.maxHeightForWind, spec.windScale),
                              tip, tipN, 0.62f, spec.phase01, wTip);
        }
    }
}

// ============================================================================
// SINGLE SHARED 1024 x 2048 RGBA8 FOLIAGE ATLAS (2x4 Tiles, 512x512 per Tile)
//   Tiles 0..3 (top half,    v in [0.0, 0.5]): Shrub 0 fine-leaved privet sprigs
//   Tiles 4..7 (bottom half, v in [0.5, 1.0]): Urban street tree branch sprigs
// ============================================================================
struct SprigLeaf2D {
    float cx, cy;
    float cosA, sinA;
    float rx, ry;
    float shade;
    float ao;
    float zOrder;
    float taper; // 0.22 = oval privet leaf, 0.36 = pointed urban plane/deciduous leaf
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

// Tiles 0..3: exact approved fine-leaved evergreen shrub sprigs (~1.8..3.3 cm oval privet leaves)
SprigTilePlan BuildShrubTilePlan(uint32_t tileIdx) {
    SprigTilePlan plan{};
    const uint32_t baseSeed = 4099u + tileIdx * 104729u;
    const bool isInteriorTile = (tileIdx == 3u);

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

            for (int k = 0; k < pairsPerSeg; ++k) {
                for (int sideIdx = 0; sideIdx < 2; ++sideIdx) {
                    const uint32_t ls = bSeed * 41u + static_cast<uint32_t>(s * 53 + k * 17 + sideIdx * 7 + depth * 131);
                    const float along = (static_cast<float>(k) + 0.25f + 0.5f * Hash01(ls, 1u)) / static_cast<float>(pairsPerSeg);
                    const float side = (sideIdx == 0) ? -1.0f : 1.0f;
                    const float bx = Lerp(px, nx, along);
                    const float by = Lerp(py, ny, along);
                    const float leafAng = curA + side * Lerp(0.32f, 1.28f, Hash01(ls, 2u)) + 0.18f * HashSigned(ls, 3u);
                    const float rx = Lerp(0.022f, 0.036f, Hash01(ls, 4u)) * (isInteriorTile ? 1.12f : 1.0f);
                    const float ry = rx * Lerp(0.52f, 0.68f, Hash01(ls, 5u));
                    const float offsetDist = rx * Lerp(0.65f, 1.05f, Hash01(ls, 6u));
                    const float lx = bx + std::cos(leafAng) * offsetDist;
                    const float ly = by + std::sin(leafAng) * offsetDist;
                    if (lx - rx < 0.038f || lx + rx > 0.962f || ly - rx < 0.038f || ly + rx > 0.962f) continue;

                    const float distFromCenter = std::sqrt((lx - 0.5f) * (lx - 0.5f) + (ly - 0.5f) * (ly - 0.5f));
                    const float leafAo = Clamp01((isInteriorTile ? 0.36f : 0.42f)
                                                 + 0.58f * (distFromCenter / 0.44f) * aoScale
                                                 + 0.16f * HashSigned(ls, 7u));
                    const float shade = Clamp01((isInteriorTile ? 0.22f : 0.46f)
                                                + 0.34f * HashSigned(ls, 8u)
                                                + 0.16f * (1.0f - by));
                    const float zOrd = Hash01(ls, 9u) + 0.24f * distFromCenter + 0.08f * static_cast<float>(depth);
                    plan.leaves.push_back({lx, ly, std::cos(leafAng), std::sin(leafAng),
                                           rx, ry, shade, leafAo, zOrd, 0.22f});
                }
            }
            px = nx;
            py = ny;
        }
        for (int t = 0; t < 3; ++t) {
            const uint32_t ts = bSeed * 73u + static_cast<uint32_t>(t * 19 + 3);
            const float ta = curA + (static_cast<float>(t) - 1.0f) * 0.52f + 0.12f * HashSigned(ts, 1u);
            const float rx = Lerp(0.020f, 0.032f, Hash01(ts, 2u));
            const float ry = rx * Lerp(0.52f, 0.66f, Hash01(ts, 3u));
            const float lx = px + std::cos(ta) * (rx * 0.85f);
            const float ly = py + std::sin(ta) * (rx * 0.85f);
            if (lx - rx < 0.038f || lx + rx > 0.962f || ly - rx < 0.038f || ly + rx > 0.962f) continue;
            const float ao = Clamp01((isInteriorTile ? 0.44f : 0.72f) + 0.18f * HashSigned(ts, 4u));
            const float sh = Clamp01((isInteriorTile ? 0.28f : 0.62f) + 0.24f * HashSigned(ts, 5u));
            plan.leaves.push_back({lx, ly, std::cos(ta), std::sin(ta), rx, ry, sh, ao, 0.95f + 0.05f * Hash01(ts, 6u), 0.22f});
        }
    };

    const float stemStartX = 0.50f + 0.04f * HashSigned(baseSeed, 1u);
    addBranch(stemStartX, 0.89f, -0.5f * kPi + 0.08f * HashSigned(baseSeed, 2u),
              0.74f, 0.0095f, 0.0028f, 6, 4, baseSeed + 100u, isInteriorTile ? 0.65f : 0.92f, 0);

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

// Tiles 4..7: urban deciduous street-tree branch sprigs (~3.5..6.2 cm pointed ovate leaves
// along airy branching twigs with organic dappled sunlight apertures!)
SprigTilePlan BuildTreeTilePlan(uint32_t localIdx) {
    SprigTilePlan plan{};
    const uint32_t baseSeed = 29009u + localIdx * 131071u;
    const bool isInteriorTile = (localIdx == 3u);

    auto addTreeTwig = [&](float x0, float y0, float ang, float len, float r0, float r1,
                           int segs, int clustersPerSeg, uint32_t bSeed, float aoScale, int depth) {
        float px = x0, py = y0;
        float curA = ang;
        for (int s = 0; s < segs; ++s) {
            const float f0 = static_cast<float>(s) / static_cast<float>(segs);
            const float f1 = static_cast<float>(s + 1) / static_cast<float>(segs);
            curA += 0.18f * HashSigned(bSeed, static_cast<uint32_t>(s * 11 + 3));
            const float step = len / static_cast<float>(segs);
            const float nx = std::clamp(px + std::cos(curA) * step, 0.09f, 0.91f);
            const float ny = std::clamp(py + std::sin(curA) * step, 0.09f, 0.91f);
            plan.twigs.push_back({px, py, nx, ny, Lerp(r0, r1, 0.5f * (f0 + f1)), Lerp(0.24f, 0.56f, f1)});

            for (int k = 0; k < clustersPerSeg; ++k) {
                for (int sideIdx = 0; sideIdx < 2; ++sideIdx) {
                    const uint32_t ls = bSeed * 59u + static_cast<uint32_t>(s * 43 + k * 23 + sideIdx * 11 + depth * 97);
                    // Leave organic small gaps (~15% skip) on outer tree twigs for crisp dappled sunlight!
                    if (!isInteriorTile && Hash01(ls, 13u) < 0.14f) continue;

                    const float along = (static_cast<float>(k) + 0.25f + 0.5f * Hash01(ls, 1u)) / static_cast<float>(clustersPerSeg);
                    const float side = (sideIdx == 0) ? -1.0f : 1.0f;
                    const float bx = Lerp(px, nx, along);
                    const float by = Lerp(py, ny, along);
                    const float leafAng = curA + side * Lerp(0.35f, 1.32f, Hash01(ls, 2u)) + 0.22f * HashSigned(ls, 3u);

                    // Larger pointed deciduous tree leaves (~3.5..6.2 cm on a 1.05 m branch card)
                    const float rx = Lerp(0.025f, 0.044f, Hash01(ls, 4u)) * (isInteriorTile ? 1.12f : 1.0f);
                    const float ry = rx * Lerp(0.46f, 0.64f, Hash01(ls, 5u));
                    const float offsetDist = rx * Lerp(0.70f, 1.12f, Hash01(ls, 6u));
                    const float lx = bx + std::cos(leafAng) * offsetDist;
                    const float ly = by + std::sin(leafAng) * offsetDist;
                    if (lx - rx < 0.038f || lx + rx > 0.962f || ly - rx < 0.038f || ly + rx > 0.962f) continue;

                    const float distFromCenter = std::sqrt((lx - 0.5f) * (lx - 0.5f) + (ly - 0.5f) * (ly - 0.5f));
                    const float leafAo = Clamp01((isInteriorTile ? 0.34f : 0.44f)
                                                 + 0.56f * (distFromCenter / 0.44f) * aoScale
                                                 + 0.18f * HashSigned(ls, 7u));
                    const float shade = Clamp01((isInteriorTile ? 0.20f : 0.52f)
                                                + 0.36f * HashSigned(ls, 8u)
                                                + 0.18f * (1.0f - by));
                    const float zOrd = Hash01(ls, 9u) + 0.24f * distFromCenter + 0.08f * static_cast<float>(depth);
                    plan.leaves.push_back({lx, ly, std::cos(leafAng), std::sin(leafAng),
                                           rx, ry, shade, leafAo, zOrd, 0.34f});
                }
            }
            px = nx;
            py = ny;
        }
        // Terminal fan of 3 pointed tree leaves at twig tip
        for (int t = 0; t < 3; ++t) {
            const uint32_t ts = bSeed * 83u + static_cast<uint32_t>(t * 29 + 5);
            const float ta = curA + (static_cast<float>(t) - 1.0f) * 0.56f + 0.14f * HashSigned(ts, 1u);
            const float rx = Lerp(0.024f, 0.040f, Hash01(ts, 2u));
            const float ry = rx * Lerp(0.46f, 0.62f, Hash01(ts, 3u));
            const float lx = px + std::cos(ta) * (rx * 0.88f);
            const float ly = py + std::sin(ta) * (rx * 0.88f);
            if (lx - rx < 0.038f || lx + rx > 0.962f || ly - rx < 0.038f || ly + rx > 0.962f) continue;
            const float ao = Clamp01((isInteriorTile ? 0.42f : 0.76f) + 0.18f * HashSigned(ts, 4u));
            const float sh = Clamp01((isInteriorTile ? 0.26f : 0.66f) + 0.24f * HashSigned(ts, 5u));
            plan.leaves.push_back({lx, ly, std::cos(ta), std::sin(ta), rx, ry, sh, ao, 0.95f + 0.05f * Hash01(ts, 6u), 0.34f});
        }
    };

    // Main curved woody branchlet entering from bottom-center
    const float stemStartX = 0.50f + 0.05f * HashSigned(baseSeed, 1u);
    addTreeTwig(stemStartX, 0.90f, -0.5f * kPi + 0.10f * HashSigned(baseSeed, 2u),
                0.76f, 0.0115f, 0.0028f, 6, 3, baseSeed + 100u, isInteriorTile ? 0.65f : 0.94f, 0);

    // 9 wider-splayed deciduous branchlets creating lacy open dappled foliage clusters (~35-42% coverage)
    const int numSub = isInteriorTile ? 10 : 9;
    for (int b = 0; b < numSub; ++b) {
        const uint32_t bs = baseSeed + 600u + static_cast<uint32_t>(b) * 211u;
        const float frac = Lerp(0.12f, 0.88f, static_cast<float>(b) / static_cast<float>(numSub - 1));
        const float sx = stemStartX + 0.03f * HashSigned(bs, 1u);
        const float sy = Lerp(0.84f, 0.20f, frac);
        const float side = (b % 2 == 0) ? -1.0f : 1.0f;
        const float bAng = -0.5f * kPi + side * Lerp(0.50f, 1.48f, Hash01(bs, 2u));
        const float envelope = 1.0f - std::fabs(frac - 0.46f) * 0.88f;
        const float bLen = Lerp(0.24f, 0.43f, envelope);
        addTreeTwig(sx, sy, bAng, bLen, 0.0070f, 0.0020f, 4, 3, bs, isInteriorTile ? 0.66f : 0.98f, 1);

        if (bLen > 0.29f) {
            const float mx = std::clamp(sx + std::cos(bAng) * (bLen * 0.50f), 0.14f, 0.86f);
            const float my = std::clamp(sy + std::sin(bAng) * (bLen * 0.50f), 0.14f, 0.86f);
            const float fAng = bAng + side * Lerp(0.42f, 0.78f, Hash01(bs, 5u)) * ((b & 2) ? 1.0f : -1.0f);
            addTreeTwig(mx, my, fAng, bLen * 0.54f, 0.0042f, 0.0016f, 3, 2, bs + 89u, isInteriorTile ? 0.64f : 1.0f, 2);
        }
    }

    std::sort(plan.leaves.begin(), plan.leaves.end(),
              [](const SprigLeaf2D& a, const SprigLeaf2D& b) { return a.zOrder < b.zOrder; });
    return plan;
}

inline float DistToSegSq(float px, float py, float x0, float y0, float x1, float y1) noexcept {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float l2 = dx * dx + dy * dy;
    const float t = (l2 > 1e-10f) ? Clamp01(((px - x0) * dx + (py - y0) * dy) / l2) : 0.0f;
    const float qx = x0 + dx * t - px;
    const float qy = y0 + dy * t - py;
    return qx * qx + qy * qy;
}

// Exact BFS nearest-opaque-texel edge-bleed dilation (zero contour rings, zero bright halos).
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

    for (size_t i = 0; i < n; ++i) {
        if (dist[i] < 0) {
            rgba[i * 4u + 0u] = 44u;
            rgba[i * 4u + 1u] = 48u;
            rgba[i * 4u + 2u] = 30u;
        }
    }
}

float MeasureRegionAlphaCoverage(const std::vector<uint8_t>& rgba, uint32_t w,
                                 uint32_t yStart, uint32_t yEnd) noexcept {
    if (w == 0u || yEnd <= yStart) return 0.0f;
    const size_t n = static_cast<size_t>(w) * (yEnd - yStart);
    size_t pass = 0u;
    for (uint32_t y = yStart; y < yEnd; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t i = static_cast<size_t>(y) * w + x;
            if (rgba[i * 4u + 3u] >= 128u) ++pass;
        }
    }
    return static_cast<float>(static_cast<double>(pass) / static_cast<double>(n));
}

void ScaleRegionAlphaToTargetCoverage(std::vector<uint8_t>& rgba, const std::vector<float>& avgAlpha,
                                      uint32_t w, uint32_t yStart, uint32_t yEnd, float targetCov) noexcept {
    const size_t count = static_cast<size_t>(w) * (yEnd - yStart);
    if (count == 0u) return;
    float lo = 0.25f, hi = 4.0f;
    for (int iter = 0; iter < 22; ++iter) {
        const float mid = 0.5f * (lo + hi);
        size_t pass = 0u;
        for (uint32_t y = yStart; y < yEnd; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t idx = static_cast<size_t>(y) * w + x;
                const uint8_t q = static_cast<uint8_t>(std::lround(Clamp01(avgAlpha[idx] * mid) * 255.0f));
                if (q >= 128u) ++pass;
            }
        }
        const float cov = static_cast<float>(static_cast<double>(pass) / static_cast<double>(count));
        if (cov < targetCov) lo = mid;
        else hi = mid;
    }
    const float bestScale = 0.5f * (lo + hi);
    for (uint32_t y = yStart; y < yEnd; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = static_cast<size_t>(y) * w + x;
            rgba[idx * 4u + 3u] = static_cast<uint8_t>(std::lround(Clamp01(avgAlpha[idx] * bestScale) * 255.0f));
        }
    }
}

SharedFoliageAtlas BuildSharedAtlasImpl(uint32_t width, uint32_t height) {
    SharedFoliageAtlas atlas{};
    const uint32_t safeW = std::clamp(width, 256u, 2048u);
    const uint32_t safeH = std::clamp(height, 512u, 4096u);
    const uint32_t tileW = safeW / 2u;
    const uint32_t tileH = safeH / 4u;

    FoliageMipLevel mip0{};
    mip0.width = safeW;
    mip0.height = safeH;
    mip0.rgba8.assign(static_cast<size_t>(safeW) * safeH * 4u, 0u);

    // Calibrated dusty-olive palette for shrubs (top 4 tiles) and warm sunlit urban olive-green for trees (bottom 4 tiles)
    const Vec3 shrubDeep  {0.18f, 0.21f, 0.14f};
    const Vec3 shrubMid   {0.38f, 0.41f, 0.30f};
    const Vec3 shrubLight {0.57f, 0.61f, 0.48f};

    const Vec3 treeDeep   {0.15f, 0.20f, 0.11f};
    const Vec3 treeMid    {0.36f, 0.44f, 0.24f};
    const Vec3 treeLight  {0.58f, 0.67f, 0.38f};

    const Vec3 colWood    {0.16f, 0.14f, 0.11f};

    // Rasterize all 8 tiles (2 cols x 4 rows) with fast 24x24 spatial binning for leaves AND twigs!
    constexpr int kBins = 24;
    for (uint32_t tile = 0u; tile < 8u; ++tile) {
        const bool isTree = (tile >= 4u);
        const SprigTilePlan plan = isTree ? BuildTreeTilePlan(tile - 4u) : BuildShrubTilePlan(tile);
        const uint32_t ox = (tile & 1u) * tileW;
        const uint32_t oy = (tile >> 1u) * tileH;

        const Vec3 cDeep  = isTree ? treeDeep  : shrubDeep;
        const Vec3 cMid   = isTree ? treeMid   : shrubMid;
        const Vec3 cLight = isTree ? treeLight : shrubLight;

        std::array<std::vector<uint16_t>, kBins * kBins> leafBins{};
        std::array<std::vector<uint16_t>, kBins * kBins> twigBins{};

        for (size_t li = 0; li < plan.leaves.size(); ++li) {
            const SprigLeaf2D& lf = plan.leaves[li];
            const float pad = lf.rx * 1.12f;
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

        for (size_t ti = 0; ti < plan.twigs.size(); ++ti) {
            const SprigTwigSeg2D& seg = plan.twigs[ti];
            const float pad = seg.radius + 0.004f;
            const int x0 = std::clamp(static_cast<int>(std::floor((std::min(seg.x0, seg.x1) - pad) * kBins)), 0, kBins - 1);
            const int x1 = std::clamp(static_cast<int>(std::floor((std::max(seg.x0, seg.x1) + pad) * kBins)), 0, kBins - 1);
            const int y0 = std::clamp(static_cast<int>(std::floor((std::min(seg.y0, seg.y1) - pad) * kBins)), 0, kBins - 1);
            const int y1 = std::clamp(static_cast<int>(std::floor((std::max(seg.y0, seg.y1) + pad) * kBins)), 0, kBins - 1);
            for (int by = y0; by <= y1; ++by) {
                for (int bx = x0; bx <= x1; ++bx) {
                    twigBins[static_cast<size_t>(by * kBins + bx)].push_back(static_cast<uint16_t>(ti));
                }
            }
        }

        const float invW = 1.0f / static_cast<float>(tileW);
        const float invH = 1.0f / static_cast<float>(tileH);
        const uint32_t gutter = std::min(kSharedAtlasTileGutter, std::min(tileW, tileH) / 8u);
        for (uint32_t ty = gutter; ty + gutter < tileH; ++ty) {
            const int by = std::min(kBins - 1, static_cast<int>(ty * kBins / tileH));
            for (uint32_t tx = gutter; tx + gutter < tileW; ++tx) {
                const int bx = std::min(kBins - 1, static_cast<int>(tx * kBins / tileW));
                const size_t binIdx = static_cast<size_t>(by * kBins + bx);
                const auto& lBin = leafBins[binIdx];
                const auto& tBin = twigBins[binIdx];
                if (lBin.empty() && tBin.empty()) continue;

                Vec3 accRgb{0.0f, 0.0f, 0.0f};
                int hitCount = 0;

                for (int sy = 0; sy < 4; ++sy) {
                    const float py = (static_cast<float>(ty) + (static_cast<float>(sy) + 0.5f) * 0.25f) * invH;
                    for (int sx = 0; sx < 4; ++sx) {
                        const float px = (static_cast<float>(tx) + (static_cast<float>(sx) + 0.5f) * 0.25f) * invW;
                        bool hit = false;
                        Vec3 sampleCol{0.0f, 0.0f, 0.0f};

                        // Painter-order leaves (front-most first -> immediate break on hit!)
                        for (int bi = static_cast<int>(lBin.size()) - 1; bi >= 0; --bi) {
                            const SprigLeaf2D& lf = plan.leaves[lBin[static_cast<size_t>(bi)]];
                            const float dx = px - lf.cx;
                            const float dy = py - lf.cy;
                            if (dx * dx + dy * dy > lf.rx * lf.rx) continue;
                            const float u =  dx * lf.cosA + dy * lf.sinA;
                            const float v = -dx * lf.sinA + dy * lf.cosA;
                            const float nx = u / lf.rx;
                            const float ny = v / lf.ry;
                            const float taper = 1.0f - lf.taper * std::max(0.0f, nx);
                            const float nyT = ny / std::max(0.18f, taper);
                            if (nx * nx + nyT * nyT <= 1.0f) {
                                hit = true;
                                const float vein = 1.0f - 0.14f * std::exp(-ny * ny * 18.0f);
                                const float tipGrad = Clamp01(lf.shade + 0.10f * nx);
                                const Vec3 base = (tipGrad < 0.5f)
                                    ? Lerp(cDeep, cMid, tipGrad * 2.0f)
                                    : Lerp(cMid, cLight, (tipGrad - 0.5f) * 2.0f);
                                sampleCol = base * (lf.ao * vein);
                                break;
                            }
                        }

                        if (!hit) {
                            for (uint16_t ti : tBin) {
                                const SprigTwigSeg2D& seg = plan.twigs[ti];
                                if (DistToSegSq(px, py, seg.x0, seg.y0, seg.x1, seg.y1) <= seg.radius * seg.radius) {
                                    hit = true;
                                    sampleCol = colWood * (0.65f + 0.55f * seg.shade);
                                    break;
                                }
                            }
                        }

                        if (hit) {
                            accRgb = accRgb + sampleCol;
                            ++hitCount;
                        }
                    }
                }

                if (hitCount > 0) {
                    const size_t dst = (static_cast<size_t>(oy + ty) * safeW + (ox + tx)) * 4u;
                    const float invHit = 1.0f / static_cast<float>(hitCount);
                    const Vec3 avg = accRgb * invHit;
                    mip0.rgba8[dst + 0u] = static_cast<uint8_t>(std::lround(Clamp01(avg.x) * 255.0f));
                    mip0.rgba8[dst + 1u] = static_cast<uint8_t>(std::lround(Clamp01(avg.y) * 255.0f));
                    mip0.rgba8[dst + 2u] = static_cast<uint8_t>(std::lround(Clamp01(avg.z) * 255.0f));
                    mip0.rgba8[dst + 3u] = static_cast<uint8_t>(std::lround((static_cast<float>(hitCount) / 16.0f) * 255.0f));
                }
            }
        }
    }

    DilateEdgeBleedRgba8(mip0.rgba8, mip0.width, mip0.height, 10);
    mip0.shrubCoverageAtHalf = MeasureRegionAlphaCoverage(mip0.rgba8, mip0.width, 0u, mip0.height / 2u);
    mip0.treeCoverageAtHalf  = MeasureRegionAlphaCoverage(mip0.rgba8, mip0.width, mip0.height / 2u, mip0.height);
    const float targetShrubCov = mip0.shrubCoverageAtHalf;
    const float targetTreeCov  = mip0.treeCoverageAtHalf;
    atlas.mips.push_back(std::move(mip0));

    // Full per-half coverage-preserving mipmap chain down to 1x1
    while (atlas.mips.back().width > 1u || atlas.mips.back().height > 1u) {
        const FoliageMipLevel& prev = atlas.mips.back();
        const uint32_t nw = std::max(1u, prev.width / 2u);
        const uint32_t nh = std::max(1u, prev.height / 2u);

        FoliageMipLevel cur{};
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

        if (nh >= 2u) {
            ScaleRegionAlphaToTargetCoverage(cur.rgba8, avgAlpha, nw, 0u, nh / 2u, targetShrubCov);
            ScaleRegionAlphaToTargetCoverage(cur.rgba8, avgAlpha, nw, nh / 2u, nh, targetTreeCov);
        } else {
            ScaleRegionAlphaToTargetCoverage(cur.rgba8, avgAlpha, nw, 0u, nh, 0.5f * (targetShrubCov + targetTreeCov));
        }

        if (nw >= 8u && nh >= 16u) {
            DilateEdgeBleedRgba8(cur.rgba8, nw, nh, 4);
        }
        cur.shrubCoverageAtHalf = (nh >= 2u)
            ? MeasureRegionAlphaCoverage(cur.rgba8, nw, 0u, nh / 2u)
            : MeasureRegionAlphaCoverage(cur.rgba8, nw, 0u, nh);
        cur.treeCoverageAtHalf = (nh >= 2u)
            ? MeasureRegionAlphaCoverage(cur.rgba8, nw, nh / 2u, nh)
            : MeasureRegionAlphaCoverage(cur.rgba8, nw, 0u, nh);
        atlas.mips.push_back(std::move(cur));
    }
    return atlas;
}

// ============================================================================
// Curved 4-Triangle Sprig Card Emitter (2x4 Shared Atlas Tile Mapping)
// ============================================================================
void EmitCurvedAtlasCard(SliceBuilder& leaves, Vec3 center, Vec3 cardFwd, Vec3 cardUp,
                         float halfW, float halfH, float bendDepth,
                         uint32_t tileIdx, bool flipU, float minY,
                         const auto& calcNormal) {
    const Vec3 f = Norm(cardFwd);
    Vec3 r = Cross(f, cardUp);
    if (Len(r) < 1e-5f) {
        Vec3 u{}, v{};
        BuildOrthonormalBasis(f, u, v);
        r = u;
    } else {
        r = Norm(r);
    }
    const Vec3 u = Norm(Cross(r, f));

    // Safe UV bounds inside the 2-col x 4-row atlas cell (inset to prevent mip bleed!)
    const uint32_t colIdx = tileIdx & 1u;
    const uint32_t rowIdx = tileIdx >> 1u;
    const float uMin = static_cast<float>(colIdx) * 0.5f + 0.015f;
    const float uMax = static_cast<float>(colIdx + 1u) * 0.5f - 0.015f;
    const float vMin = static_cast<float>(rowIdx) * 0.25f + 0.008f;
    const float vMax = static_cast<float>(rowIdx + 1u) * 0.25f - 0.008f;
    const float uL = flipU ? uMax : uMin;
    const float uR = flipU ? uMin : uMax;
    const float uM = 0.5f * (uL + uR);

    auto g = MakeNanGrid(2u, 3u);
    auto clampG = [minY](Vec3 p) -> Vec3 { if (p.y < minY) p.y = minY; return p; };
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
        leaves.AddTriRaw(p00, calcNormal(p00, u), uvs[0][col],
                         p10, calcNormal(p10, u), uvs[0][col + 1u],
                         p11, calcNormal(p11, u), uvs[1][col + 1u], true);
        leaves.AddTriRaw(p00, calcNormal(p00, u), uvs[0][col],
                         p11, calcNormal(p11, u), uvs[1][col + 1u],
                         p01, calcNormal(p01, u), uvs[1][col], true);
    }
}

// ============================================================================
// SHRUB 0 (Exact Approved Variant A Geometry: 608 / 278 / 130 T)
// ============================================================================
struct ShrubClumpSpec {
    Vec3 center;
    Vec3 radii;
    float phase01;
    uint32_t seed;
    bool isTrailing;
};

constexpr Vec3 kBushCenter{0.0f, 0.44f, 0.0f};
constexpr float kShrubMaxY = 1.34f;

constexpr std::array<ShrubClumpSpec, 9> kShrub0Clumps = {{
    {{-0.15f, 0.72f, -0.05f}, {0.58f, 0.54f, 0.50f}, 0.12f, 101u, false},
    {{ 0.48f, 0.65f,  0.08f}, {0.54f, 0.47f, 0.46f}, 0.41f, 202u, false},
    {{-0.66f, 0.56f,  0.06f}, {0.48f, 0.44f, 0.42f}, 0.73f, 303u, false},
    {{-0.42f, 0.73f, -0.28f}, {0.46f, 0.45f, 0.38f}, 0.27f, 404u, false},
    {{ 0.26f, 0.66f, -0.30f}, {0.47f, 0.43f, 0.38f}, 0.62f, 505u, false},
    {{-0.42f, 0.36f,  0.36f}, {0.45f, 0.33f, 0.34f}, 0.85f, 606u, false},
    {{ 0.33f, 0.38f,  0.37f}, {0.47f, 0.34f, 0.34f}, 0.52f, 707u, false},
    {{-0.92f, 0.35f, -0.06f}, {0.30f, 0.30f, 0.31f}, 0.94f, 808u, true},
    {{ 0.90f, 0.37f, -0.04f}, {0.31f, 0.31f, 0.32f}, 0.05f, 909u, true},
}};

Vec3 ShrubEnvelopePoint(const ShrubClumpSpec& c, Vec3 unitDir, float scaleMul) noexcept {
    const float f1 = std::sin(unitDir.x * 3.1f + unitDir.z * 2.4f + c.phase01 * kTwoPi);
    const float f2 = std::cos(unitDir.y * 3.7f - unitDir.x * 2.9f + c.phase01 * 4.3f);
    const float f3 = std::sin((unitDir.x - unitDir.z) * 5.2f + unitDir.y * 2.6f);
    const float org = (1.0f + 0.060f * f1 + 0.042f * f2 + 0.024f * f3) * scaleMul;
    Vec3 p{
        c.center.x + unitDir.x * c.radii.x * org,
        c.center.y + unitDir.y * c.radii.y * org,
        c.center.z + unitDir.z * c.radii.z * org,
    };
    if (p.y < 0.02f) p.y = 0.02f;
    return p;
}

Vec3 ShrubBentNormal(Vec3 p, const ShrubClumpSpec& c, Vec3 localN) noexcept {
    const Vec3 d = p - kBushCenter;
    const Vec3 dome = Norm(Vec3{d.x, d.y * 1.35f + 0.26f, d.z});
    const Vec3 clumpOut = Norm((p - c.center) + Vec3{0.0f, 0.16f, 0.0f});
    const Vec3 canopy = Norm(dome * 0.68f + clumpOut * 0.32f);
    return Norm(canopy * 0.76f + Norm(localN) * 0.24f);
}

FoliageSlices BuildShrub0Impl(SceneGeometry& scene, Lod lod) {
    FoliageSlices out{};

    // 1) Woody base stems (112 T Near, 30 T Med, 6 T Far)
    {
        SliceBuilder wood(scene, 3u);
        static constexpr std::array<WoodTubeSpec, 7> kStems = {{
            {{-0.05f, 0.0f,  0.00f}, {-0.08f, 0.28f, -0.02f}, {-0.13f, 0.56f, -0.04f}, {-0.16f, 0.84f, -0.05f}, 0.044f, 0.013f, 0.12f, kShrubMaxY, 0.28f, 1.24f, true, false},
            {{ 0.06f, 0.0f,  0.02f}, { 0.19f, 0.23f,  0.05f}, { 0.36f, 0.46f,  0.07f}, { 0.50f, 0.70f,  0.08f}, 0.038f, 0.012f, 0.41f, kShrubMaxY, 0.28f, 1.24f, true, false},
            {{-0.09f, 0.0f,  0.03f}, {-0.28f, 0.21f,  0.05f}, {-0.50f, 0.40f,  0.06f}, {-0.70f, 0.58f,  0.06f}, 0.036f, 0.011f, 0.73f, kShrubMaxY, 0.28f, 1.24f, true, false},
            {{-0.04f, 0.0f, -0.06f}, {-0.17f, 0.28f, -0.15f}, {-0.32f, 0.52f, -0.24f}, {-0.43f, 0.76f, -0.28f}, 0.034f, 0.011f, 0.27f, kShrubMaxY, 0.28f, 1.24f, true, false},
            {{ 0.04f, 0.0f, -0.05f}, { 0.13f, 0.25f, -0.14f}, { 0.21f, 0.48f, -0.23f}, { 0.28f, 0.68f, -0.29f}, 0.034f, 0.011f, 0.62f, kShrubMaxY, 0.28f, 1.24f, true, false},
            {{-0.08f, 0.0f,  0.08f}, {-0.21f, 0.14f,  0.20f}, {-0.34f, 0.26f,  0.30f}, {-0.46f, 0.38f,  0.37f}, 0.028f, 0.010f, 0.85f, kShrubMaxY, 0.28f, 1.24f, true, false},
            {{ 0.07f, 0.0f,  0.08f}, { 0.19f, 0.15f,  0.20f}, { 0.30f, 0.27f,  0.31f}, { 0.38f, 0.40f,  0.38f}, 0.028f, 0.010f, 0.52f, kShrubMaxY, 0.28f, 1.24f, true, false},
        }};
        if (lod == Lod::Near) {
            for (size_t i = 0; i < kStems.size(); ++i) EmitWoodTube(wood, kStems[i], 2, 4, 1001u + static_cast<uint32_t>(i) * 31u);
        } else if (lod == Lod::Medium) {
            for (size_t i = 0; i < 5u; ++i) EmitWoodTube(wood, kStems[i], 1, 3, 1001u + static_cast<uint32_t>(i) * 31u);
        } else {
            EmitWoodTube(wood, kStems[0], 1, 3, 1001u);
        }
        out.wood = wood.Finish();
    }

    // 2) Exact Variant A cutout sprig cards (496 T Near, 248 T Med, 124 T Far; tiles 0..3 -> v in [0.0, 0.5])
    {
        SliceBuilder leaves(scene, 3u);
        static constexpr std::array<int, 9> kOuterNear = {18, 15, 13, 11, 11, 14, 14, 6, 6}; // 108
        static constexpr std::array<int, 9> kOuterMed  = { 9,  7,  7,  6,  5,  7,  7, 3, 3}; // 54
        static constexpr std::array<int, 9> kOuterFar  = { 4,  4,  3,  3,  3,  3,  3, 2, 1}; // 26
        const auto& counts = (lod == Lod::Near) ? kOuterNear : ((lod == Lod::Medium) ? kOuterMed : kOuterFar);
        const float cardR = (lod == Lod::Near) ? 0.26f : ((lod == Lod::Medium) ? 0.35f : 0.46f);
        const int innerCount = (lod == Lod::Near) ? 16 : ((lod == Lod::Medium) ? 8 : 5);

        for (int i = 0; i < innerCount; ++i) {
            const ShrubClumpSpec& c = kShrub0Clumps[static_cast<size_t>(i) % kShrub0Clumps.size()];
            const uint32_t s = 9001u + static_cast<uint32_t>(i) * 131u;
            const float az = static_cast<float>(i) * kGoldenAngle + c.phase01 * kTwoPi;
            const float elev = Lerp(0.15f, 0.72f, Hash01(s, 1u));
            const float rH = std::sqrt(std::max(0.0f, 1.0f - elev * elev));
            const Vec3 dir = Norm({rH * std::cos(az), elev, rH * std::sin(az)});
            const Vec3 cen = ShrubEnvelopePoint(c, dir, 0.62f);
            const Vec3 outN = Norm(Vec3{dir.x / c.radii.x, dir.y / c.radii.y, dir.z / c.radii.z});
            Vec3 tU{}, tV{};
            BuildOrthonormalBasis(outN, tU, tV);
            const float roll = Hash01(s, 2u) * kTwoPi;
            const Vec3 fwd = Norm(tU * std::cos(roll) + tV * std::sin(roll));
            const float sz = cardR * 1.18f;
            EmitCurvedAtlasCard(leaves, cen, fwd, outN, sz, sz, sz * 0.22f, 3u, (i & 1) != 0, 0.015f,
                                [&](Vec3 p, Vec3 ln) { return ShrubBentNormal(p, c, ln); });
        }

        for (size_t ci = 0; ci < kShrub0Clumps.size(); ++ci) {
            const ShrubClumpSpec& c = kShrub0Clumps[ci];
            const int nCards = counts[ci];
            for (int i = 0; i < nCards; ++i) {
                const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(nCards);
                const float yDir = Lerp(0.95f, -0.46f, u);
                const float rRing = std::sqrt(std::max(0.0f, 1.0f - yDir * yDir));
                const uint32_t s = c.seed * 6151u + static_cast<uint32_t>(i) * 97u + 13u;
                const float theta = static_cast<float>(i) * kGoldenAngle + c.phase01 * kTwoPi + 0.20f * HashSigned(s, 1u);
                const Vec3 dir = Norm({rRing * std::cos(theta), yDir, rRing * std::sin(theta)});
                const float radFrac = Lerp(0.80f, 0.96f, Hash01(s, 2u));
                const Vec3 cen = ShrubEnvelopePoint(c, dir, radFrac);
                const Vec3 surfOut = Norm(Vec3{dir.x / c.radii.x, dir.y / c.radii.y, dir.z / c.radii.z});

                Vec3 tU{}, tV{};
                BuildOrthonormalBasis(surfOut, tU, tV);
                const float spin = Hash01(s, 3u) * kTwoPi;
                const Vec3 tang = tU * std::cos(spin) + tV * std::sin(spin);
                const float tilt = Lerp(0.14f, 0.34f, Hash01(s, 4u));
                const Vec3 cardFwd = Norm(tang * (1.0f - tilt * 0.2f) + Vec3{0.0f, 0.22f, 0.0f} + surfOut * tilt);
                const Vec3 cardUp  = Norm(surfOut * 0.90f + Cross(cardFwd, surfOut) * (0.28f * HashSigned(s, 5u)));

                const float sz = cardR * (c.isTrailing ? 0.84f : 1.0f) * Lerp(0.86f, 1.16f, Hash01(s, 6u));
                const uint32_t tile = static_cast<uint32_t>((i + ci) % 3u);
                EmitCurvedAtlasCard(leaves, cen, cardFwd, cardUp, sz, sz * 1.04f, sz * 0.24f, tile,
                                    Hash01(s, 7u) > 0.5f, 0.015f,
                                    [&](Vec3 p, Vec3 ln) { return ShrubBentNormal(p, c, ln); });
            }
        }
        out.leaves = leaves.Finish();
    }
    return out;
}

// ============================================================================
// Varied Organic Scene 1 Hedgerow Layout (ZERO New Shrub Geometry!)
// Clustered groups of 2-4 shrubs, uneven height rhythm (scale.y 0.62..1.48),
// real breathing openings (gaps) between mounds, and warm sunlit olive pools
// alternating with cool deep dark-olive shadow pockets.
// ============================================================================
std::vector<ShrubInstance> BuildScene1ShrubInstancesImpl(Float3 cameraPos) {
    std::vector<ShrubInstance> out;
    out.reserve(64u);

    // Organic macro rhythm along z = -6.0 m to -96.0 m:
    // Alternating tall billowing clusters, low clipped dips, and real openings where
    // buildings/concrete peek through behind the barrier!
    float z = -5.8f;
    uint32_t clusterIdx = 0u;
    while (z > -96.0f) {
        const uint32_t cs = 51001u + clusterIdx * 3571u;
        const int groupSize = 2 + static_cast<int>(HashU32(cs + 1u) % 3u); // 2, 3, or 4 shrubs per cluster
        // Macro sunlit patch warmth vs deep shaded cluster pocket
        const float macroSun = std::sin(z * 0.145f + 0.6f) * 0.55f + 0.45f * HashSigned(cs, 2u);
        const bool isTallCluster = ((clusterIdx % 3u) != 1u);

        for (int g = 0; g < groupSize && z > -96.0f; ++g) {
            const uint32_t hs = cs * 31u + static_cast<uint32_t>(g) * 193u + 17u;
            const float archEnv = (groupSize > 1)
                ? (1.0f - 0.34f * std::fabs((static_cast<float>(g) / static_cast<float>(groupSize - 1)) * 2.0f - 1.0f))
                : 1.0f;

            // Front hedgerow shrub right behind left wall (lat ~ -12.1..-12.6)
            {
                const float lat = -12.22f + 0.42f * HashSigned(hs, 1u);
                const float syBase = isTallCluster ? Lerp(0.95f, 1.44f, Hash01(hs, 2u) * 0.65f + archEnv * 0.35f)
                                                   : Lerp(0.62f, 0.96f, Hash01(hs, 2u));
                const float sx = Lerp(0.82f, 1.24f, Hash01(hs, 3u));
                const float sz = Lerp(0.80f, 1.26f, Hash01(hs, 4u));
                const float yaw = 0.5f * kPi + 0.55f * HashSigned(hs, 5u) + ((g & 1) ? kPi : 0.0f);
                const float yBank = 0.58f + 0.12f * HashSigned(hs, 6u);
                const float dist = std::sqrt((lat - cameraPos.x) * (lat - cameraPos.x) +
                                             (z - cameraPos.z) * (z - cameraPos.z));
                const Lod lod = (dist < kShrubLodNearMaxDist) ? Lod::Near
                              : ((dist < kShrubLodMedMaxDist) ? Lod::Medium : Lod::Far);

                ShrubInstance inst{};
                inst.pos = {lat, yBank, z};
                inst.yawRad = yaw;
                inst.scale = {sx, std::clamp(syBase, 0.62f, 1.48f), sz};
                inst.tintShift = std::clamp(0.05f + macroSun * 0.22f + 0.14f * HashSigned(hs, 7u), -0.25f, 0.30f);
                inst.warmth    = std::clamp(0.08f + macroSun * 0.28f + 0.14f * HashSigned(hs, 8u), -0.20f, 0.35f);
                inst.windPhase = Hash01(hs, 9u);
                inst.lodHint = lod;
                out.push_back(inst);
            }

            // Second deeper-bank shrub on ~68% of slots (leaving real background gaps/openings!)
            if (Hash01(hs, 10u) < 0.68f) {
                const uint32_t bs = hs + 9973u;
                const float latB = -13.95f + 0.55f * HashSigned(bs, 1u);
                const float zB = z - 0.95f + 0.60f * HashSigned(bs, 2u);
                const float syB = isTallCluster ? Lerp(1.02f, 1.48f, Hash01(bs, 3u))
                                                : Lerp(0.68f, 1.04f, Hash01(bs, 3u));
                const float sxB = Lerp(0.86f, 1.28f, Hash01(bs, 4u));
                const float szB = Lerp(0.84f, 1.28f, Hash01(bs, 5u));
                const float yawB = 0.5f * kPi + 0.70f * HashSigned(bs, 6u);
                const float yBankB = 0.86f + 0.18f * HashSigned(bs, 7u);
                const float dist = std::sqrt((latB - cameraPos.x) * (latB - cameraPos.x) +
                                             (zB - cameraPos.z) * (zB - cameraPos.z));
                const Lod lod = (dist < kShrubLodNearMaxDist) ? Lod::Near
                              : ((dist < kShrubLodMedMaxDist) ? Lod::Medium : Lod::Far);

                ShrubInstance inst{};
                inst.pos = {latB, yBankB, zB};
                inst.yawRad = yawB;
                inst.scale = {sxB, std::clamp(syB, 0.62f, 1.48f), szB};
                // Back-row tops catch warm sunlit pools OR drop into cool deep shadow hollows
                inst.tintShift = std::clamp(0.08f + macroSun * 0.24f + 0.16f * HashSigned(bs, 8u), -0.25f, 0.30f);
                inst.warmth    = std::clamp(0.10f + macroSun * 0.30f + 0.15f * HashSigned(bs, 9u), -0.20f, 0.35f);
                inst.windPhase = Hash01(bs, 10u);
                inst.lodHint = lod;
                out.push_back(inst);
            }

            // Tight spacing inside a shrub cluster (1.75..2.45 m)
            z -= Lerp(1.75f, 2.45f, Hash01(hs, 11u));
        }

        // Genuine organic breathing opening (przeswit) between clusters (1.15..2.35 m extra gap!)
        z -= Lerp(1.15f, 2.35f, Hash01(cs, 12u));
        ++clusterIdx;
    }
    return out;
}

// ============================================================================
// URBAN STREET TREES (Tree0: UrbanPlane, Tree1: BroadCanopy, 3 LODs Each)
// ============================================================================
struct TreeCrownLobe {
    Vec3 center;
    Vec3 radii;
    float phase01;
    uint32_t seed;
    int nearCards;
    int medCards;
    int farCards;
};

struct TreeBlueprint {
    Vec3 crownCenter;
    float maxH;
    WoodTubeSpec trunk;
    std::vector<WoodTubeSpec> primaryBoughs;
    std::vector<WoodTubeSpec> secondaryLimbs;
    std::vector<TreeCrownLobe> lobes;
    float nearCardR, medCardR, farCardR;
    int nearInnerCards, medInnerCards, farInnerCards;
};

TreeBlueprint BuildTreeBlueprint(TreeVariant variant) {
    TreeBlueprint bp{};
    const bool isBroad = (variant == TreeVariant::BroadCanopy);
    const uint32_t baseSeed = isBroad ? 81001u : 71001u;

    bp.maxH = isBroad ? 6.85f : 7.85f;
    bp.crownCenter = isBroad ? Vec3{0.08f, 4.55f, 0.04f} : Vec3{0.0f, 5.15f, 0.0f};
    // Leaner card sizes preserve ~25-35% genuine sky apertures & crisp dappled shadows!
    bp.nearCardR = isBroad ? 0.45f : 0.42f;
    bp.medCardR  = isBroad ? 0.64f : 0.60f;
    bp.farCardR  = isBroad ? 0.92f : 0.86f;
    bp.nearInnerCards = isBroad ? 28 : 24;
    bp.medInnerCards  = isBroad ? 14 : 12;
    bp.farInnerCards  = isBroad ?  6 :  6;

    // 1) Main flared trunk (clear stem ~2.15-2.40 m so cars/pedestrians/signs stay clear)
    if (!isBroad) {
        // Tree0 (UrbanPlane): tall upright vase-shaped boulevard plane tree (~7.8 m tall, ~5.5 m wide)
        bp.trunk = {
            {0.00f, 0.00f, 0.00f},
            {0.04f, 0.85f, -0.03f},
            {0.08f, 1.72f,  0.04f},
            {0.03f, 2.55f,  0.02f},
            0.25f, 0.160f, 0.10f, bp.maxH, 0.10f, 1.48f, true, false
        };
        struct BoughDef { float azDeg, horizR, endY, midBow, r0, r1; };
        const std::array<BoughDef, 5> boughs = {{
            {  18.0f, 1.38f, 5.45f, 0.28f, 0.132f, 0.046f},
            {  92.0f, 1.52f, 5.15f, 0.32f, 0.128f, 0.045f},
            { 168.0f, 1.32f, 5.60f, 0.26f, 0.130f, 0.044f},
            { 242.0f, 1.46f, 5.25f, 0.30f, 0.126f, 0.045f},
            { 312.0f, 1.18f, 5.90f, 0.22f, 0.124f, 0.043f},
        }};

        for (size_t i = 0; i < boughs.size(); ++i) {
            const auto& bd = boughs[i];
            const float az = bd.azDeg * kPi / 180.0f;
            const Vec3 rad{std::cos(az), 0.0f, std::sin(az)};
            const Vec3 p0 = EvalBezier(bp.trunk.p0, bp.trunk.p1, bp.trunk.p2, bp.trunk.p3, 0.88f + 0.025f * static_cast<float>(i % 4u));
            const Vec3 p3 = {rad.x * bd.horizR, bd.endY, rad.z * bd.horizR};
            const Vec3 p1 = Lerp(p0, p3, 0.35f) + Vec3{0.0f, 0.45f, 0.0f} + rad * (bd.midBow * 0.4f);
            const Vec3 p2 = Lerp(p0, p3, 0.72f) + Vec3{0.0f, 0.22f, 0.0f} + rad * bd.midBow;
            const float ph = Hash01(baseSeed, static_cast<uint32_t>(i * 13 + 1));
            bp.primaryBoughs.push_back({p0, p1, p2, p3, bd.r0, bd.r1, ph, bp.maxH, 0.22f, 1.08f, false, true});

            const int subCount = (i < 2u) ? 3 : 2;
            for (int k = 0; k < subCount; ++k) {
                const uint32_t ls = baseSeed + 500u + static_cast<uint32_t>(i * 37 + k * 19);
                const float tSplit = Lerp(0.42f, 0.76f, static_cast<float>(k) / static_cast<float>(std::max(1, subCount - 1)));
                const Vec3 s0 = EvalBezier(p0, p1, p2, p3, tSplit);
                const float side = (k % 2 == 0) ? 1.0f : -1.0f;
                const float sAz = az + side * Lerp(0.42f, 0.88f, Hash01(ls, 1u));
                const float sLen = Lerp(0.82f, 1.18f, Hash01(ls, 2u));
                const Vec3 sDir = Norm({std::cos(sAz), Lerp(0.36f, 0.80f, Hash01(ls, 3u)), std::sin(sAz)});
                const Vec3 s3 = s0 + sDir * sLen;
                const Vec3 s1 = Lerp(s0, s3, 0.38f) + Vec3{0.0f, 0.16f, 0.0f};
                const Vec3 s2 = Lerp(s0, s3, 0.74f) + Vec3{0.0f, 0.08f, 0.0f};
                bp.secondaryLimbs.push_back({s0, s1, s2, s3, bd.r1 * 1.15f, 0.019f, ph, bp.maxH, 0.34f, 1.05f, false, true});

                const Vec3 lobeCen = Lerp(s2, s3, 0.78f) + Vec3{0.0f, 0.24f, 0.0f};
                const Vec3 lobeRad{Lerp(0.68f, 0.94f, Hash01(ls, 4u)),
                                   Lerp(0.56f, 0.78f, Hash01(ls, 5u)),
                                   Lerp(0.68f, 0.92f, Hash01(ls, 6u))};
                bp.lobes.push_back({lobeCen, lobeRad, ph, ls, 30, 13, 5});
            }

            bp.lobes.push_back({
                p3 + Vec3{0.0f, 0.56f, 0.0f},
                {0.82f, 0.72f, 0.80f}, ph, baseSeed + 900u + static_cast<uint32_t>(i * 23), 22, 9, 4
            });
        }
        bp.lobes.push_back({{0.0f, 6.72f, 0.0f}, {0.96f, 0.76f, 0.92f}, 0.55f, baseSeed + 1200u, 32, 14, 5});
    } else {
        // Tree1 (BroadCanopy): asymmetric broader spreading shade tree (~6.8 m tall, ~6.6 m wide)
        bp.trunk = {
            {0.00f, 0.00f, 0.00f},
            {-0.05f, 0.75f,  0.04f},
            { 0.06f, 1.50f, -0.02f},
            { 0.09f, 2.22f,  0.03f},
            0.29f, 0.185f, 0.25f, bp.maxH, 0.10f, 1.55f, true, false
        };
        struct BoughDef { float azDeg, horizR, endY, midBow, r0, r1; };
        const std::array<BoughDef, 6> boughs = {{
            {   5.0f, 1.90f, 4.45f, 0.36f, 0.142f, 0.048f},
            {  68.0f, 1.75f, 4.75f, 0.32f, 0.136f, 0.046f},
            { 132.0f, 1.98f, 4.30f, 0.40f, 0.140f, 0.046f},
            { 198.0f, 1.65f, 4.85f, 0.28f, 0.134f, 0.045f},
            { 258.0f, 1.85f, 4.55f, 0.34f, 0.138f, 0.046f},
            { 318.0f, 1.48f, 5.15f, 0.24f, 0.130f, 0.044f},
        }};

        for (size_t i = 0; i < boughs.size(); ++i) {
            const auto& bd = boughs[i];
            const float az = bd.azDeg * kPi / 180.0f;
            const Vec3 rad{std::cos(az), 0.0f, std::sin(az)};
            const Vec3 p0 = EvalBezier(bp.trunk.p0, bp.trunk.p1, bp.trunk.p2, bp.trunk.p3, 0.84f + 0.03f * static_cast<float>(i % 5u));
            const Vec3 p3 = {rad.x * bd.horizR, bd.endY, rad.z * bd.horizR};
            const Vec3 p1 = Lerp(p0, p3, 0.34f) + Vec3{0.0f, 0.42f, 0.0f} + rad * (bd.midBow * 0.45f);
            const Vec3 p2 = Lerp(p0, p3, 0.72f) + Vec3{0.0f, 0.25f, 0.0f} + rad * bd.midBow;
            const float ph = Hash01(baseSeed, static_cast<uint32_t>(i * 17 + 3));
            bp.primaryBoughs.push_back({p0, p1, p2, p3, bd.r0, bd.r1, ph, bp.maxH, 0.24f, 1.08f, false, true});

            const int subCount = (i < 2u) ? 3 : 2;
            for (int k = 0; k < subCount; ++k) {
                const uint32_t ls = baseSeed + 500u + static_cast<uint32_t>(i * 41 + k * 23);
                const float tSplit = Lerp(0.38f, 0.78f, static_cast<float>(k) / static_cast<float>(std::max(1, subCount - 1)));
                const Vec3 s0 = EvalBezier(p0, p1, p2, p3, tSplit);
                const float side = (k % 2 == 0) ? 1.0f : -1.0f;
                const float sAz = az + side * Lerp(0.45f, 0.96f, Hash01(ls, 1u));
                const float sLen = Lerp(0.84f, 1.24f, Hash01(ls, 2u));
                const Vec3 sDir = Norm({std::cos(sAz), Lerp(0.20f, 0.56f, Hash01(ls, 3u)), std::sin(sAz)});
                const Vec3 s3 = s0 + sDir * sLen;
                const Vec3 s1 = Lerp(s0, s3, 0.36f) + Vec3{0.0f, 0.18f, 0.0f};
                const Vec3 s2 = Lerp(s0, s3, 0.72f) + Vec3{0.0f, 0.10f, 0.0f};
                bp.secondaryLimbs.push_back({s0, s1, s2, s3, bd.r1 * 1.12f, 0.019f, ph, bp.maxH, 0.36f, 1.05f, false, true});

                const Vec3 lobeCen = Lerp(s2, s3, 0.80f) + Vec3{0.0f, 0.22f, 0.0f};
                const Vec3 lobeRad{Lerp(0.76f, 1.04f, Hash01(ls, 4u)),
                                   Lerp(0.52f, 0.72f, Hash01(ls, 5u)),
                                   Lerp(0.75f, 1.02f, Hash01(ls, 6u))};
                bp.lobes.push_back({lobeCen, lobeRad, ph, ls, 28, 12, 5});
            }

            bp.lobes.push_back({
                p3 + Vec3{0.0f, 0.46f, 0.0f},
                {0.88f, 0.64f, 0.86f}, ph, baseSeed + 900u + static_cast<uint32_t>(i * 29), 20, 8, 3
            });
        }
        bp.lobes.push_back({{ 0.12f, 5.82f,  0.08f}, {1.25f, 0.70f, 1.15f}, 0.62f, baseSeed + 1200u, 34, 14, 5});
    }
    return bp;
}

FoliageSlices BuildStreetTreeImpl(SceneGeometry& scene, TreeVariant variant, Lod lod) {
    const TreeBlueprint bp = BuildTreeBlueprint(variant);
    const uint32_t varSeed = (variant == TreeVariant::BroadCanopy) ? 92001u : 82001u;
    FoliageSlices out{};

    // 1) Opaque wood skeleton (MakeNanGrid tubes)
    {
        SliceBuilder wood(scene, 3u);
        if (lod == Lod::Near) {
            EmitWoodTube(wood, bp.trunk, 6, 8, varSeed + 1u);
            for (size_t i = 0; i < bp.primaryBoughs.size(); ++i) {
                EmitWoodTube(wood, bp.primaryBoughs[i], 4, 6, varSeed + 100u + static_cast<uint32_t>(i) * 31u);
            }
            for (size_t i = 0; i < bp.secondaryLimbs.size(); ++i) {
                EmitWoodTube(wood, bp.secondaryLimbs[i], 2, 4, varSeed + 500u + static_cast<uint32_t>(i) * 19u);
            }
        } else if (lod == Lod::Medium) {
            EmitWoodTube(wood, bp.trunk, 4, 6, varSeed + 1u);
            for (size_t i = 0; i < bp.primaryBoughs.size(); ++i) {
                EmitWoodTube(wood, bp.primaryBoughs[i], 3, 4, varSeed + 100u + static_cast<uint32_t>(i) * 31u);
            }
            for (size_t i = 0; i < bp.secondaryLimbs.size(); i += 2u) {
                EmitWoodTube(wood, bp.secondaryLimbs[i], 1, 3, varSeed + 500u + static_cast<uint32_t>(i) * 19u);
            }
        } else {
            // Far LOD: simplified trunk + main boughs (still reads as a real branched street tree!)
            EmitWoodTube(wood, bp.trunk, 2, 5, varSeed + 1u);
            for (size_t i = 0; i < bp.primaryBoughs.size(); ++i) {
                if (i >= 5u) break;
                EmitWoodTube(wood, bp.primaryBoughs[i], 1, 3, varSeed + 100u + static_cast<uint32_t>(i) * 31u);
            }
        }
        out.wood = wood.Finish();
    }

    // 2) Alpha-cutout dappled leaf canopy (bottom half of shared atlas: tiles 4..7, v in [0.5, 1.0])
    {
        SliceBuilder leaves(scene, 3u);
        const float cardR = (lod == Lod::Near) ? bp.nearCardR : ((lod == Lod::Medium) ? bp.medCardR : bp.farCardR);
        const int innerCount = (lod == Lod::Near) ? bp.nearInnerCards : ((lod == Lod::Medium) ? bp.medInnerCards : bp.farInnerCards);

        auto treeBentNormal = [&](Vec3 p, const Vec3& lobeCen, Vec3 localN) -> Vec3 {
            const Vec3 crownOut = Norm((p - bp.crownCenter) + Vec3{0.0f, 0.45f, 0.0f});
            const Vec3 lobeOut  = Norm((p - lobeCen) + Vec3{0.0f, 0.25f, 0.0f});
            const Vec3 softCanopy = Norm(crownOut * 0.65f + lobeOut * 0.35f);
            return Norm(softCanopy * 0.72f + Norm(localN) * 0.28f);
        };

        // 2a) Deep dark shadowed interior cards (tile 7) — placed sparsely to preserve ~25-35% sky dappled apertures!
        for (int i = 0; i < innerCount; ++i) {
            const TreeCrownLobe& lb = bp.lobes[static_cast<size_t>(i) % bp.lobes.size()];
            const uint32_t s = varSeed + 3001u + static_cast<uint32_t>(i) * 149u;
            const float az = static_cast<float>(i) * kGoldenAngle + lb.phase01 * kTwoPi;
            const float elev = Lerp(-0.15f, 0.65f, Hash01(s, 1u));
            const float rH = std::sqrt(std::max(0.0f, 1.0f - elev * elev));
            const Vec3 dir = Norm({rH * std::cos(az), elev, rH * std::sin(az)});
            const Vec3 cen{
                lb.center.x + dir.x * lb.radii.x * 0.48f,
                lb.center.y + dir.y * lb.radii.y * 0.48f,
                lb.center.z + dir.z * lb.radii.z * 0.48f,
            };
            Vec3 tU{}, tV{};
            BuildOrthonormalBasis(dir, tU, tV);
            const float roll = Hash01(s, 2u) * kTwoPi;
            const Vec3 fwd = Norm(tU * std::cos(roll) + tV * std::sin(roll));
            const float sz = cardR * 1.15f;
            EmitCurvedAtlasCard(leaves, cen, fwd, dir, sz, sz, sz * 0.20f, 7u, (i & 1) != 0, 2.0f,
                                [&](Vec3 p, Vec3 ln) { return treeBentNormal(p, lb.center, ln); });
        }

        // 2b) Outer dappled deciduous branch-sprig cards across every limb-anchored lobe (tiles 4, 5, 6)
        //     Note: Far LOD still uses 85-100 cutout branch-sprig cards -> ZERO smooth dome!
        for (size_t li = 0; li < bp.lobes.size(); ++li) {
            const TreeCrownLobe& lb = bp.lobes[li];
            const int nCards = (lod == Lod::Near) ? lb.nearCards : ((lod == Lod::Medium) ? lb.medCards : lb.farCards);
            for (int i = 0; i < nCards; ++i) {
                const uint32_t s = lb.seed * 7331u + static_cast<uint32_t>(i) * 107u + 19u;
                const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(nCards);
                const float yDir = Lerp(0.92f, -0.58f, u);
                const float rRing = std::sqrt(std::max(0.0f, 1.0f - yDir * yDir));
                const float theta = static_cast<float>(i) * kGoldenAngle + lb.phase01 * kTwoPi + 0.24f * HashSigned(s, 1u);
                const Vec3 dir = Norm({rRing * std::cos(theta), yDir, rRing * std::sin(theta)});
                const float radFrac = Lerp(0.68f, 1.04f, Hash01(s, 2u));
                const Vec3 cen{
                    lb.center.x + dir.x * lb.radii.x * radFrac,
                    lb.center.y + dir.y * lb.radii.y * radFrac,
                    lb.center.z + dir.z * lb.radii.z * radFrac,
                };
                const Vec3 surfOut = Norm(Vec3{dir.x / lb.radii.x, dir.y / lb.radii.y, dir.z / lb.radii.z});
                Vec3 tU{}, tV{};
                BuildOrthonormalBasis(surfOut, tU, tV);
                const float spin = Hash01(s, 3u) * kTwoPi;
                const Vec3 tang = tU * std::cos(spin) + tV * std::sin(spin);
                // Mix tangential & crossed vertical angles so sunlit shadows & grazing views never flatten out
                const float tilt = Lerp(0.18f, 0.58f, Hash01(s, 4u));
                const Vec3 cardFwd = Norm(tang * (1.0f - tilt * 0.25f) + Vec3{0.0f, 0.24f, 0.0f} + surfOut * tilt);
                const Vec3 cardUp  = Norm(surfOut * 0.85f + Cross(cardFwd, surfOut) * (0.42f * HashSigned(s, 5u)));

                const float sz = cardR * Lerp(0.82f, 1.18f, Hash01(s, 6u));
                const uint32_t tile = 4u + static_cast<uint32_t>((i + li) % 3u); // tree tiles 4, 5, 6
                EmitCurvedAtlasCard(leaves, cen, cardFwd, cardUp, sz, sz * 1.05f, sz * 0.22f, tile,
                                    Hash01(s, 7u) > 0.5f, 2.0f,
                                    [&](Vec3 p, Vec3 ln) { return treeBentNormal(p, lb.center, ln); });
            }
        }
        out.leaves = leaves.Finish();
    }
    return out;
}

} // namespace

SharedFoliageAtlas BuildSharedFoliageAtlas(uint32_t width, uint32_t height) {
    return BuildSharedAtlasImpl(width, height);
}

FoliageSlices BuildShrub0(SceneGeometry& scene, Lod lod) {
    return BuildShrub0Impl(scene, lod);
}

std::vector<ShrubInstance> BuildScene1ShrubInstances(Float3 cameraPos) {
    return BuildScene1ShrubInstancesImpl(cameraPos);
}

FoliageSlices BuildStreetTree(SceneGeometry& scene, TreeVariant variant, Lod lod) {
    return BuildStreetTreeImpl(scene, variant, lod);
}

} // namespace nagi::foliage_r3
