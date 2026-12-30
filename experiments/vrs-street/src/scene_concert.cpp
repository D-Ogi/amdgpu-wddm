/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "scene_desc.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace nagi {

namespace concert_detail {

static constexpr float kPi = 3.14159265358979323846f;

static inline Float3 Add3(Float3 a, Float3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
static inline Float3 Sub3(Float3 a, Float3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static inline Float3 Mul3(Float3 a, float s)  { return { a.x * s, a.y * s, a.z * s }; }
static inline Float3 Lerp3(Float3 a, Float3 b, float t) {
    return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t };
}
static inline float  Dot3(Float3 a, Float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline Float3 Cross3(Float3 a, Float3 b) {
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
static inline Float3 Norm3(Float3 v) {
    float l = std::sqrt(Dot3(v, v));
    return (l > 1e-6f) ? Mul3(v, 1.0f / l) : Float3{ 0.0f, 1.0f, 0.0f };
}

static inline uint32_t HashU32(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static inline float Rand01(uint32_t& state) {
    state = HashU32(state + 0x9e3779b9u);
    return (float)(state & 0x00FFFFFFu) / (float)0x01000000u;
}

static constexpr float  kHeroScale       = 1.48f;
static constexpr Float3 kStageCenter     = { -2.00f, 0.00f, -2.50f };
static constexpr Float4 kHeroChrome      = { -6.45f, 1.40f, -1.35f, 1.40f };
static constexpr Float4 kHeroSatin       = { -4.60f, 0.86f, -3.75f, 0.86f };
static constexpr Float4 kHeroWaterSphere = { -5.32f, 3.55f, -3.05f, 1.00f };
static constexpr Float4 kHeroGlassCube   = { -5.05f, 0.62f, -0.35f, 0.62f };
static constexpr float  kHeroGlassYaw    = 0.52f;
static constexpr Float4 kHeroRoseTorus   = {  0.95f, 1.44f, -3.15f, 1.12f };
static constexpr float  kHeroTorusYaw    = -0.58f;
static constexpr float  kHeroTorusMinor  = 0.32f;
static constexpr Float3 kGoldenArchPos   = {  3.85f, 5.15f, -11.80f };
static constexpr float  kGoldenArchRad   = 7.95f;
static constexpr float  kGoldenArchYaw   = -0.24f;
static constexpr Float3 kNeonOvalPos     = {  4.45f, 5.10f, -12.90f };
static constexpr float  kNeonOvalYaw     = -0.22f;
static constexpr float  kNeonOvalTilt    = -0.26f;
static constexpr Float3 kVolLightOrigin  = { 11.20f, 14.50f, -13.80f };

static constexpr Float3 kUltraDancerOff[3] = {
    {  0.00f, 0.0f,  0.00f },
    { -2.05f, 0.0f, -2.55f },
    {  5.35f, 0.0f, -0.35f },
};

static double WrapDanceTime(const StudioModel& model, double timeSec) {
    double loopDur = model.LoopDuration();
    if (loopDur <= 0.0) return 0.0;
    double t = std::fmod(timeSec, loopDur);
    if (t < 0.0) t += loopDur;
    return t;
}

static void AppendTri(std::vector<Vertex>& verts, std::vector<uint32_t>& idx,
                      Float3 a, Float3 b, Float3 c, Float2 uva, Float2 uvb, Float2 uvc) {
    Float3 n = Norm3(Cross3(Sub3(b, a), Sub3(c, a)));
    uint32_t base = (uint32_t)verts.size();
    verts.push_back({ a, n, uva });
    verts.push_back({ b, n, uvb });
    verts.push_back({ c, n, uvc });
    idx.push_back(base + 0); idx.push_back(base + 1); idx.push_back(base + 2);
}

static MeshSlice BuildFloorGrid(SceneGeometry& g, uint32_t gridN, float halfSize) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();
    uint32_t vertsPerRow = gridN + 1;
    for (uint32_t z = 0; z <= gridN; ++z) {
        for (uint32_t x = 0; x <= gridN; ++x) {
            float u = (float)x / (float)gridN;
            float v = (float)z / (float)gridN;
            g.vertices.push_back({ { (u * 2.0f - 1.0f) * halfSize, 0.0f, (v * 2.0f - 1.0f) * halfSize }, { 0.0f, 1.0f, 0.0f }, { u, v } });
        }
    }
    for (uint32_t z = 0; z < gridN; ++z) {
        for (uint32_t x = 0; x < gridN; ++x) {
            uint32_t i0 = z * vertsPerRow + x;
            uint32_t i1 = i0 + 1;
            uint32_t i2 = i0 + vertsPerRow;
            uint32_t i3 = i2 + 1;
            g.indices.push_back(i0); g.indices.push_back(i2); g.indices.push_back(i3);
            g.indices.push_back(i0); g.indices.push_back(i3); g.indices.push_back(i1);
        }
    }
    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 0;
    return s;
}

static MeshSlice BuildCrystalSpire(SceneGeometry& g, uint32_t sides) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();
    const uint32_t rings = 6;
    const float slopeY = 0.52f;
    for (uint32_t r = 0; r <= rings; ++r) {
        float y = (float)r / (float)rings;
        float rad = 0.56f * std::pow(1.0f - y * 0.965f, 0.92f);
        for (uint32_t i = 0; i <= sides; ++i) {
            float u = (float)i / (float)sides;
            float a = u * 2.0f * kPi;
            float ca = std::cos(a), sa = std::sin(a);
            Float3 pos = { ca * rad, y, sa * rad };
            Float3 nrm = Norm3({ ca, slopeY, sa });
            g.vertices.push_back({ pos, nrm, { u, y } });
        }
    }
    uint32_t stride = sides + 1;
    for (uint32_t r = 0; r < rings; ++r) {
        for (uint32_t i = 0; i < sides; ++i) {
            uint32_t a = r * stride + i;
            uint32_t b = a + 1;
            uint32_t c = a + stride;
            uint32_t d = c + 1;
            g.indices.push_back(a); g.indices.push_back(c); g.indices.push_back(d);
            g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(b);
        }
    }
    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 1;
    return s;
}

static MeshSlice BuildBeveledCube(SceneGeometry& g, float bevelRadius) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    const float kSteps[9] = { -1.00f, -0.955f, -0.90f, -0.45f, 0.0f, 0.45f, 0.90f, 0.955f, 1.00f };
    const uint32_t N = 8;
    const float inner = std::max(0.1f, 1.0f - bevelRadius);

    struct FaceBasis { Float3 n, r, u; };
    const FaceBasis faces[6] = {
        { {  1,  0,  0 }, {  0,  0, -1 }, { 0,  1,  0 } },
        { { -1,  0,  0 }, {  0,  0,  1 }, { 0,  1,  0 } },
        { {  0,  1,  0 }, {  1,  0,  0 }, { 0,  0, -1 } },
        { {  0, -1,  0 }, {  1,  0,  0 }, { 0,  0,  1 } },
        { {  0,  0,  1 }, {  1,  0,  0 }, { 0,  1,  0 } },
        { {  0,  0, -1 }, { -1,  0,  0 }, { 0,  1,  0 } },
    };

    for (uint32_t f = 0; f < 6; ++f) {
        uint32_t base = (uint32_t)g.vertices.size() - (uint32_t)s.vertexOffset;
        const FaceBasis& fb = faces[f];
        for (uint32_t iv = 0; iv <= N; ++iv) {
            float v = kSteps[iv];
            for (uint32_t iu = 0; iu <= N; ++iu) {
                float u = kSteps[iu];
                Float3 p = Add3(Add3(fb.n, Mul3(fb.r, u)), Mul3(fb.u, v));
                Float3 clamped{
                    std::clamp(p.x, -inner, inner),
                    std::clamp(p.y, -inner, inner),
                    std::clamp(p.z, -inner, inner)
                };
                Float3 diff = Sub3(p, clamped);
                float dl = std::sqrt(Dot3(diff, diff));
                Float3 nrm = (dl > 1e-5f) ? Mul3(diff, 1.0f / dl) : fb.n;
                Float3 pos = Add3(clamped, Mul3(nrm, bevelRadius));
                g.vertices.push_back({ pos, nrm, { u * 0.5f + 0.5f, v * 0.5f + 0.5f } });
            }
        }
        uint32_t row = N + 1;
        for (uint32_t iv = 0; iv < N; ++iv) {
            for (uint32_t iu = 0; iu < N; ++iu) {
                uint32_t a = base + iv * row + iu;
                uint32_t b = a + 1;
                uint32_t c = a + row;
                uint32_t d = c + 1;
                g.indices.push_back(a); g.indices.push_back(b); g.indices.push_back(d);
                g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(c);
            }
        }
    }
    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 11;
    return s;
}

static MeshSlice BuildOvalRing(SceneGeometry& g, uint32_t majorSegs, uint32_t minorSegs,
                               float radiusX, float radiusY, float tubeR) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();
    for (uint32_t i = 0; i <= majorSegs; ++i) {
        float u = (float)i / (float)majorSegs;
        float theta = u * 2.0f * kPi;
        float ct = std::cos(theta), st = std::sin(theta);
        Float3 center{ radiusX * ct, radiusY * st, 0.0f };
        Float3 tang = Norm3({ -radiusX * st, radiusY * ct, 0.0f });
        Float3 outXY = Norm3({ tang.y, -tang.x, 0.0f });
        Float3 zAxis{ 0.0f, 0.0f, 1.0f };
        for (uint32_t j = 0; j <= minorSegs; ++j) {
            float v = (float)j / (float)minorSegs;
            float phi = v * 2.0f * kPi;
            float cp = std::cos(phi), sp = std::sin(phi);
            Float3 nrm = Norm3(Add3(Mul3(outXY, cp), Mul3(zAxis, sp)));
            Float3 pos = Add3(center, Mul3(nrm, tubeR));
            g.vertices.push_back({ pos, nrm, { u, v } });
        }
    }
    uint32_t stride = minorSegs + 1;
    for (uint32_t i = 0; i < majorSegs; ++i) {
        for (uint32_t j = 0; j < minorSegs; ++j) {
            uint32_t a = i * stride + j, b = a + 1, c = a + stride, d = c + 1;
            g.indices.push_back(a); g.indices.push_back(c); g.indices.push_back(d);
            g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(b);
        }
    }
    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 10;
    return s;
}

static MeshSlice BuildWaterLiquidMesh(SceneGeometry& g, uint32_t radialSegs, uint32_t angleSegs) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();
    const float rBowl = 0.945f;
    const uint32_t bowlStacks = std::max(12u, radialSegs);
    const uint32_t stride = angleSegs + 1;

    for (uint32_t i = 0; i <= bowlStacks; ++i) {
        float t = (float)i / (float)bowlStacks;
        float phi = kPi * 0.5f + t * (kPi * 0.5f);
        float sp = std::sin(phi), cp = std::cos(phi);
        float uvY = (1.0f - t) * 0.48f;
        for (uint32_t j = 0; j <= angleSegs; ++j) {
            float u = (float)j / (float)angleSegs;
            float theta = u * 2.0f * kPi;
            Float3 n = { sp * std::cos(theta), cp, sp * std::sin(theta) };
            Float3 p = Mul3(n, rBowl);
            g.vertices.push_back({ p, n, { u, uvY } });
        }
    }
    for (uint32_t i = 0; i < bowlStacks; ++i) {
        for (uint32_t j = 0; j < angleSegs; ++j) {
            uint32_t a = i * stride + j, b = a + 1, c = a + stride, d = c + 1;
            g.indices.push_back(a); g.indices.push_back(b); g.indices.push_back(d);
            g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(c);
        }
    }

    uint32_t capBase = (uint32_t)g.vertices.size() - (uint32_t)s.vertexOffset;
    for (uint32_t i = 0; i <= radialSegs; ++i) {
        float rf = (float)i / (float)radialSegs;
        float rad = rf * rBowl;
        float uvY = 0.52f + rf * 0.48f;
        for (uint32_t j = 0; j <= angleSegs; ++j) {
            float u = (float)j / (float)angleSegs;
            float theta = u * 2.0f * kPi;
            Float3 p = { std::cos(theta) * rad, 0.0f, std::sin(theta) * rad };
            g.vertices.push_back({ p, { 0.0f, 1.0f, 0.0f }, { u, uvY } });
        }
    }
    for (uint32_t i = 0; i < radialSegs; ++i) {
        for (uint32_t j = 0; j < angleSegs; ++j) {
            uint32_t a = capBase + i * stride + j;
            uint32_t b = a + 1;
            uint32_t c = a + stride;
            uint32_t d = c + 1;
            g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(b);
            g.indices.push_back(a); g.indices.push_back(c); g.indices.push_back(d);
        }
    }

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 13;
    return s;
}

static MeshSlice BuildVolumetricShaft(SceneGeometry& g) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();
    const float wTop = 0.14f;
    const float wBot = 1.00f;
    for (int plane = 0; plane < 2; ++plane) {
        uint32_t base = (uint32_t)g.vertices.size() - (uint32_t)s.vertexOffset;
        if (plane == 0) {
            g.vertices.push_back({ { -wTop,  0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } });
            g.vertices.push_back({ {  wTop,  0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } });
            g.vertices.push_back({ {  wBot, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f } });
            g.vertices.push_back({ { -wBot, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f } });
        } else {
            g.vertices.push_back({ { 0.0f,  0.0f, -wTop }, { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f } });
            g.vertices.push_back({ { 0.0f,  0.0f,  wTop }, { 1.0f, 0.0f, 0.0f }, { 1.0f, 0.0f } });
            g.vertices.push_back({ { 0.0f, -1.0f,  wBot }, { 1.0f, 0.0f, 0.0f }, { 1.0f, 1.0f } });
            g.vertices.push_back({ { 0.0f, -1.0f, -wBot }, { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f } });
        }
        g.indices.push_back(base + 0); g.indices.push_back(base + 2); g.indices.push_back(base + 1);
        g.indices.push_back(base + 0); g.indices.push_back(base + 3); g.indices.push_back(base + 2);
    }
    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 12;
    return s;
}

static MeshSlice BuildSphere(SceneGeometry& g, uint32_t stacks, uint32_t slices) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();
    for (uint32_t i = 0; i <= stacks; ++i) {
        float v = (float)i / (float)stacks;
        float phi = v * kPi;
        float sp = std::sin(phi), cp = std::cos(phi);
        for (uint32_t j = 0; j <= slices; ++j) {
            float u = (float)j / (float)slices;
            float theta = u * 2.0f * kPi;
            Float3 n = { sp * std::cos(theta), cp, sp * std::sin(theta) };
            g.vertices.push_back({ n, n, { u, v } });
        }
    }
    uint32_t ring = slices + 1;
    for (uint32_t i = 0; i < stacks; ++i) {
        for (uint32_t j = 0; j < slices; ++j) {
            uint32_t a = i * ring + j, b = a + 1, c = a + ring, d = c + 1;
            g.indices.push_back(a); g.indices.push_back(b); g.indices.push_back(d);
            g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(c);
        }
    }
    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 2;
    return s;
}

static MeshSlice BuildTorus(SceneGeometry& g, uint32_t majorSegs, uint32_t minorSegs, float majorR, float minorR) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();
    for (uint32_t i = 0; i <= majorSegs; ++i) {
        float u = (float)i / (float)majorSegs;
        float theta = u * 2.0f * kPi;
        float ct = std::cos(theta), st = std::sin(theta);
        for (uint32_t j = 0; j <= minorSegs; ++j) {
            float v = (float)j / (float)minorSegs;
            float phi = v * 2.0f * kPi;
            float cp = std::cos(phi), sp = std::sin(phi);
            float r = majorR + minorR * cp;
            Float3 pos = { r * ct, minorR * sp, r * st };
            Float3 nrm = Norm3({ cp * ct, sp, cp * st });
            g.vertices.push_back({ pos, nrm, { u, v } });
        }
    }
    uint32_t stride = minorSegs + 1;
    for (uint32_t i = 0; i < majorSegs; ++i) {
        for (uint32_t j = 0; j < minorSegs; ++j) {
            uint32_t a = i * stride + j, b = a + 1, c = a + stride, d = c + 1;
            g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(c);
            g.indices.push_back(a); g.indices.push_back(b); g.indices.push_back(d);
        }
    }
    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 3;
    return s;
}

static MeshSlice BuildCrystalShard(SceneGeometry& g) {
    MeshSlice s{};
    s.vertexOffset = 0;
    s.indexOffset  = (uint32_t)g.indices.size();
    const uint32_t sides = 6;
    Float3 top = { 0.0f, 1.0f, 0.0f }, bot = { 0.0f, -1.0f, 0.0f };
    for (uint32_t i = 0; i < sides; ++i) {
        float a0 = (float)i / (float)sides * 2.0f * kPi;
        float a1 = (float)(i + 1) / (float)sides * 2.0f * kPi;
        Float3 p0 = { std::cos(a0) * 0.34f, 0.0f, std::sin(a0) * 0.34f };
        Float3 p1 = { std::cos(a1) * 0.34f, 0.0f, std::sin(a1) * 0.34f };
        float u0 = (float)i / (float)sides, u1 = (float)(i + 1) / (float)sides;
        AppendTri(g.vertices, g.indices, p0, top, p1, { u0, 0.5f }, { 0.5f, 1.0f }, { u1, 0.5f });
        AppendTri(g.vertices, g.indices, p1, bot, p0, { u1, 0.5f }, { 0.5f, 0.0f }, { u0, 0.5f });
    }
    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 5;
    return s;
}

static MeshSlice BuildQuad(SceneGeometry& g) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();
    g.vertices.push_back({ { -1.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f } });
    g.vertices.push_back({ { -1.0f,  1.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }, { 0.0f, 0.0f } });
    g.vertices.push_back({ {  1.0f,  1.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }, { 1.0f, 0.0f } });
    g.vertices.push_back({ {  1.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }, { 1.0f, 1.0f } });
    g.indices.push_back(0); g.indices.push_back(1); g.indices.push_back(2);
    g.indices.push_back(0); g.indices.push_back(2); g.indices.push_back(3);
    s.indexCount = 6;
    s.meshType = 6;
    return s;
}

static bool ConcertBuildAssets(const BenchConfig& cfg, const StudioModel* studio,
                               SceneAssets& outAssets, std::string& outError) {
    outAssets = SceneAssets{};
    outAssets.id = SceneId::Concert;
    const bool hasStudio = (studio && studio->loaded);
    outAssets.studio = hasStudio ? studio : nullptr;
    const uint64_t studioTris = hasStudio ? (uint64_t)(studio->indices.size() / 3) : 0ULL;

    BuildConcertGeometry(cfg.preset, hasStudio, studioTris, outAssets.geom);
    outAssets.materials.InitializeDefaults();
    outAssets.usesRoadFilter = false;
    outAssets.usesShadowPass = false;
    outAssets.usesStreetStream = false;

    const uint64_t geomBytes = EstimateGeometryBytes(outAssets.geom, outAssets.studio);
    return outAssets.materials.CheckBudget(geomBytes, outError);
}

static bool ConcertSeekAndWarmup(const BenchConfig&, const SceneAssets&, double,
                                 SceneRuntime& runtime, StreetStream::Batch& outBatch, std::string&) {
    runtime.concertCamera.Reset();
    runtime.motionPairs.clear();
    runtime.dynamicInstances.clear();
    outBatch = StreetStream::Batch{};
    return true;
}

static bool ConcertEvaluateFrame(const BenchConfig& cfg, const SceneAssets& assets,
                                 double timeSec, uint32_t, bool meshletView,
                                 SceneRuntime& runtime, FrameInput& outInput, std::string&) {
    outInput.cb = FrameCB{};
    outInput.hud = HudCB{};
    outInput.boneSetCount = 0;
    BuildConcertFrameConstants(timeSec, cfg.width, cfg.height, cfg.preset,
                               assets.studio, cfg.cameraMode, runtime.concertCamera, outInput.cb);
    outInput.cb.displayParams = {
        (float)(uint32_t)cfg.displayMode,
        cfg.paperWhiteNits,
        cfg.maxNits,
        0.0f // sceneKind = 0 (Concert)
    };
    if (assets.studio && assets.studio->loaded) {
        outInput.boneSetCount = BuildStudioBoneDraws(*assets.studio, cfg.preset, timeSec,
                                                     outInput.bones, meshletView);
    }
    outInput.motionPairs = nullptr;
    outInput.solidInstancesOverride = nullptr;
    outInput.isStreetWorld = false;
    return true;
}

static bool ConcertStreamTick(const BenchConfig&, const SceneAssets&, double, uint32_t,
                              SceneRuntime&, StreetStream::Batch& outBatch, std::string&) {
    outBatch = StreetStream::Batch{};
    return true;
}

} // namespace concert_detail

void BuildConcertGeometry(Preset preset, bool hasStudioModel, uint64_t studioTris, SceneGeometry& out) {
    using namespace concert_detail;
    out = SceneGeometry{};
    out.streetWorld = false;
    out.simulatedTraffic = false;

    uint32_t floorGrid = 64, spireSides = 12, spireRings = 8, spiresPerRing = 42;
    uint32_t shardCount = 160, sphereStacks = 44, sphereSlices = 64;
    uint32_t roseMajor = 72, roseMinor = 32;
    uint32_t archMajor = 96, archMinor = 20;
    uint32_t volBeamCount = 14, particleCount = 4096;

    switch (preset) {
    case Preset::Low:
        floorGrid = 32; spireSides = 10; spireRings = 4; spiresPerRing = 28;
        shardCount = 64; sphereStacks = 24; sphereSlices = 36;
        roseMajor = 40; roseMinor = 18; archMajor = 56; archMinor = 14;
        volBeamCount = 8; particleCount = 1536;
        break;
    case Preset::Medium:
        floorGrid = 48; spireSides = 10; spireRings = 6; spiresPerRing = 34;
        shardCount = 110; sphereStacks = 34; sphereSlices = 48;
        roseMajor = 56; roseMinor = 24; archMajor = 72; archMinor = 16;
        volBeamCount = 10; particleCount = 2800;
        break;
    case Preset::High:
        floorGrid = 72; spireSides = 12; spireRings = 8; spiresPerRing = 44;
        shardCount = 180; sphereStacks = 48; sphereSlices = 72;
        roseMajor = 72; roseMinor = 32; archMajor = 96; archMinor = 20;
        volBeamCount = 14; particleCount = 5120;
        break;
    case Preset::Ultra:
        floorGrid = 96; spireSides = 16; spireRings = 11; spiresPerRing = 56;
        shardCount = 320; sphereStacks = 64; sphereSlices = 96;
        roseMajor = 96; roseMinor = 40; archMajor = 128; archMinor = 24;
        volBeamCount = 18; particleCount = 10240;
        break;
    }

    const Float3 kPalette[3] = {
        { 0.04f, 0.92f, 1.00f },
        { 1.00f, 0.16f, 0.62f },
        { 1.00f, 0.78f, 0.28f },
    };

    uint32_t rng = 0x4E414749u;

    out.floorSlice = BuildFloorGrid(out, floorGrid, 140.0f);
    out.floorSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    out.floorSlice.instanceCount  = 1;
    out.solidInstances.push_back({
        { 0.0f, 0.0f, 0.0f, 1.0f },
        { 0.0f, 0.0f, 0.0f, 1.0f },
        { 0.06f, 0.90f, 1.0f, 1.0f },
        { 0.0f, 0.96f, 0.8f, 0.0f }
    });

    auto addMirroredSlice = [&](const MeshSlice& src, uint32_t maxInstances) {
        if (src.instanceCount == 0 || maxInstances == 0) return;
        uint32_t cnt = std::min(src.instanceCount, maxInstances);
        MeshSlice m = src;
        m.instanceOffset = (uint32_t)out.solidInstances.size();
        m.instanceCount  = cnt;
        for (uint32_t i = 0; i < cnt; ++i) {
            InstanceData id = out.solidInstances[src.instanceOffset + i];
            id.extra.x = -(id.extra.x + 100.0f);
            out.solidInstances.push_back(id);
        }
        out.mirrorSlices.push_back(m);
    };

    MeshSlice spireSlice = BuildCrystalSpire(out, spireSides);
    spireSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    uint32_t innerMirrorSpireCount = 0;
    for (uint32_t r = 0; r < spireRings; ++r) {
        float rf = (spireRings > 1) ? ((float)r / (float)(spireRings - 1)) : 0.0f;
        float radius = 20.0f + rf * 44.0f;
        uint32_t count = spiresPerRing + r * 4;
        for (uint32_t k = 0; k < count; ++k) {
            float angle = ((float)k + 0.5f * (float)(r & 1u)) / (float)count * 2.0f * kPi;
            float frontSin = std::sin(angle);
            if (frontSin > 0.42f && radius < 40.0f) continue;
            if (frontSin > 0.68f) continue;

            float jitterR = (Rand01(rng) - 0.5f) * 2.4f;
            float jitterA = (Rand01(rng) - 0.5f) * 0.028f;
            float rad = radius + jitterR;
            float px = kStageCenter.x + std::cos(angle + jitterA) * rad;
            float pz = kStageCenter.z + std::sin(angle + jitterA) * rad;

            float height = 8.5f + 22.0f * std::pow(rf, 0.48f) * (0.48f + 0.92f * Rand01(rng));
            float width  = 0.72f + 0.80f * (0.45f + 0.55f * Rand01(rng)) * (1.0f + 0.25f * rf);
            uint32_t palIdx = ((r * 3u + k) % 5u == 4u) ? 2u : ((r + k) % 2u);
            const Float3& col = kPalette[palIdx];
            float seed = Rand01(rng);

            out.solidInstances.push_back({
                { px, 0.0f, pz, height },
                { angle, 0.0f, seed * 6.283185f, width },
                { col.x, col.y, col.z, 1.0f },
                { 1.0f, 0.92f, 0.82f + 0.36f * seed, seed }
            });
            if (r < 2) innerMirrorSpireCount++;
        }
    }
    spireSlice.instanceCount = (uint32_t)out.solidInstances.size() - spireSlice.instanceOffset;
    out.solidSlices.push_back(spireSlice);
    addMirroredSlice(spireSlice, innerMirrorSpireCount);

    MeshSlice sphereSlice = BuildSphere(out, sphereStacks, sphereSlices);
    sphereSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    out.solidInstances.push_back({
        kHeroChrome,
        { 0.0f, 0.0f, 0.0f, 1.0f },
        { 0.96f, 0.97f, 1.00f, 1.0f },
        { 7.0f, 1.0f, 0.03f, 0.0f }
    });
    out.solidInstances.push_back({
        kHeroSatin,
        { 0.0f, 0.0f, 0.0f, 1.0f },
        { 0.88f, 0.85f, 0.82f, 1.0f },
        { 8.0f, 0.04f, 0.34f, 0.0f }
    });
    if (!hasStudioModel) {
        out.solidInstances.push_back({
            { kStageCenter.x, 3.0f, kStageCenter.z, 1.25f },
            { 0.0f, 0.0f, 0.0f, 1.0f },
            { 0.15f, 0.95f, 1.00f, 1.0f },
            { 2.0f, 0.2f, 3.2f, 0.0f }
        });
    }
    sphereSlice.instanceCount = (uint32_t)out.solidInstances.size() - sphereSlice.instanceOffset;
    out.solidSlices.push_back(sphereSlice);
    addMirroredSlice(sphereSlice, sphereSlice.instanceCount);

    MeshSlice roseTorusSlice = BuildTorus(out, roseMajor, roseMinor, 1.0f, kHeroTorusMinor / kHeroRoseTorus.w);
    roseTorusSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    out.solidInstances.push_back({
        kHeroRoseTorus,
        { kHeroTorusYaw, 0.0f, 0.0f, 1.0f },
        { 0.96f, 0.72f, 0.60f, 1.0f },
        { 9.0f, 1.0f, 0.09f, 0.0f }
    });
    roseTorusSlice.instanceCount = 1;
    out.solidSlices.push_back(roseTorusSlice);
    addMirroredSlice(roseTorusSlice, 1);

    MeshSlice goldArchSlice = BuildTorus(out, archMajor, archMinor, 1.0f, 0.019f);
    goldArchSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    out.solidInstances.push_back({
        { kGoldenArchPos.x, kGoldenArchPos.y, kGoldenArchPos.z, kGoldenArchRad },
        { kGoldenArchYaw, 0.0f, 0.0f, 1.0f },
        { 1.00f, 0.80f, 0.36f, 1.0f },
        { 3.0f, 0.95f, 3.4f, 0.0f }
    });
    goldArchSlice.instanceCount = 1;
    out.solidSlices.push_back(goldArchSlice);
    addMirroredSlice(goldArchSlice, 1);

    MeshSlice ovalSlice = BuildOvalRing(out, archMajor, archMinor, 1.38f, 5.25f, 0.20f);
    ovalSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    out.solidInstances.push_back({
        { kNeonOvalPos.x, kNeonOvalPos.y, kNeonOvalPos.z, 1.0f },
        { kNeonOvalYaw, kNeonOvalTilt, 0.0f, 1.0f },
        { 1.00f, 0.20f, 0.68f, 1.0f },
        { 10.0f, 0.90f, 3.2f, 0.0f }
    });
    ovalSlice.instanceCount = 1;
    out.solidSlices.push_back(ovalSlice);
    addMirroredSlice(ovalSlice, 1);

    MeshSlice shardSlice = BuildCrystalShard(out);
    shardSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    uint32_t mirrorShardCount = 0;
    for (uint32_t i = 0; i < shardCount; ++i) {
        float ang = -kPi * 0.95f + Rand01(rng) * (kPi * 1.15f);
        if (i % 4 == 0) ang = Rand01(rng) * 2.0f * kPi;
        float rad = 9.5f + std::pow(Rand01(rng), 0.78f) * 28.0f;
        float h   = 2.6f + Rand01(rng) * 11.5f;
        float sc  = 0.24f + Rand01(rng) * 0.62f;
        const Float3& col = kPalette[i % 3];
        float seed = Rand01(rng);
        out.solidInstances.push_back({
            { kStageCenter.x + std::cos(ang) * rad, h, kStageCenter.z + std::sin(ang) * rad, sc },
            { ang, 0.25f + 0.75f * seed, seed * 6.283185f, rad },
            { col.x, col.y, col.z, 1.0f },
            { 5.0f, 0.95f, 1.85f + 0.85f * seed, seed }
        });
        if (i < 40) mirrorShardCount++;
    }
    shardSlice.instanceCount = (uint32_t)out.solidInstances.size() - shardSlice.instanceOffset;
    out.solidSlices.push_back(shardSlice);
    addMirroredSlice(shardSlice, mirrorShardCount);

    MeshSlice cubeSlice = BuildBeveledCube(out, 0.085f);
    cubeSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    out.solidInstances.push_back({
        kHeroGlassCube,
        { kHeroGlassYaw, 0.0f, 0.0f, 0.085f },
        { 0.92f, 0.97f, 1.00f, 1.0f },
        { 11.0f, 1.52f, 1.0f, 0.0f }
    });
    cubeSlice.instanceCount = 1;
    out.glassSlices.push_back(cubeSlice);
    addMirroredSlice(cubeSlice, 1);

    uint32_t waterRadSegs = (preset == Preset::Low) ? 18u : ((preset == Preset::Medium) ? 24u : 32u);
    uint32_t waterAngSegs = (preset == Preset::Low) ? 36u : ((preset == Preset::Medium) ? 48u : 64u);
    MeshSlice waterLiquidSlice = BuildWaterLiquidMesh(out, waterRadSegs, waterAngSegs);
    waterLiquidSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    out.solidInstances.push_back({
        kHeroWaterSphere,
        { 0.0f, 0.0f, 0.0f, 1.0f },
        { 0.06f, 0.88f, 0.98f, 1.0f },
        { 13.0f, 1.33f, 1.0f, 0.0f }
    });
    waterLiquidSlice.instanceCount = 1;
    out.glassSlices.push_back(waterLiquidSlice);
    addMirroredSlice(waterLiquidSlice, 1);

    MeshSlice bubbleSlice = sphereSlice;
    bubbleSlice.meshType = 14;
    bubbleSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    uint32_t underwaterBubbles = (preset == Preset::Low) ? 14u : 24u;
    uint32_t crestDroplets     = (preset == Preset::Low) ? 10u : 16u;
    for (uint32_t b = 0; b < underwaterBubbles; ++b) {
        float ang = Rand01(rng) * 2.0f * kPi;
        float rad = (0.12f + 0.68f * std::sqrt(Rand01(rng))) * kHeroWaterSphere.w;
        float yOff = -0.82f + Rand01(rng) * 0.72f;
        float bRad = (0.016f + 0.036f * std::pow(Rand01(rng), 1.8f)) * kHeroWaterSphere.w;
        float speed = 0.22f + 0.36f * Rand01(rng);
        float phase = Rand01(rng) * 6.283185f;
        out.solidInstances.push_back({
            { std::cos(ang) * rad, yOff * kHeroWaterSphere.w, std::sin(ang) * rad, bRad },
            { speed, 0.0f, phase, 0.0f },
            { 0.55f, 0.96f, 1.00f, 0.88f },
            { 14.0f, 0.0f, 1.0f, (float)b / (float)underwaterBubbles }
        });
    }
    for (uint32_t d = 0; d < crestDroplets; ++d) {
        float u = (float)d / (float)std::max(1u, crestDroplets - 1u);
        float lx = (0.58f - 0.72f * u + (Rand01(rng) - 0.5f) * 0.16f) * kHeroWaterSphere.w;
        float ly = (0.28f + 0.42f * std::sin(u * kPi) + (Rand01(rng) - 0.5f) * 0.14f) * kHeroWaterSphere.w;
        float lz = ((Rand01(rng) - 0.5f) * 0.55f) * kHeroWaterSphere.w;
        float dRad = (0.014f + 0.030f * std::pow(Rand01(rng), 1.6f)) * kHeroWaterSphere.w;
        float phase = Rand01(rng) * 6.283185f;
        out.solidInstances.push_back({
            { lx, ly, lz, dRad },
            { 1.4f + 0.8f * Rand01(rng), 0.0f, phase, 1.0f },
            { 0.82f, 0.98f, 1.00f, 0.95f },
            { 14.0f, 1.0f, 1.0f, u }
        });
    }
    bubbleSlice.instanceCount = (uint32_t)out.solidInstances.size() - bubbleSlice.instanceOffset;
    out.glassSlices.push_back(bubbleSlice);

    MeshSlice waterGlassSlice = sphereSlice;
    waterGlassSlice.meshType = 15;
    waterGlassSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    out.solidInstances.push_back({
        kHeroWaterSphere,
        { 0.0f, 0.0f, 0.0f, 1.0f },
        { 0.90f, 0.98f, 1.00f, 1.0f },
        { 15.0f, 1.50f, 1.0f, 0.0f }
    });
    waterGlassSlice.instanceCount = 1;
    out.glassSlices.push_back(waterGlassSlice);
    addMirroredSlice(waterGlassSlice, 1);

    MeshSlice volSlice = BuildVolumetricShaft(out);
    volSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    for (uint32_t b = 0; b < volBeamCount; ++b) {
        float u = (volBeamCount > 1) ? ((float)b / (float)(volBeamCount - 1)) : 0.5f;
        float spreadZ = -0.32f - 0.54f * u + (Rand01(rng) - 0.5f) * 0.06f;
        float spreadX =  0.12f + 0.26f * (Rand01(rng) - 0.40f);
        float len     = 19.5f + 8.5f * Rand01(rng);
        float width   = 0.78f + 1.15f * Rand01(rng);
        float phase   = Rand01(rng) * 6.283185f;
        float warmMix = 0.60f + 0.40f * (1.0f - u);
        Float3 col = Lerp3({ 0.48f, 0.86f, 1.00f }, { 1.00f, 0.88f, 0.62f }, warmMix);
        Float3 apex{
            kVolLightOrigin.x + (Rand01(rng) - 0.5f) * 1.8f,
            kVolLightOrigin.y + (Rand01(rng) - 0.5f) * 1.1f,
            kVolLightOrigin.z + (Rand01(rng) - 0.5f) * 2.0f
        };
        out.solidInstances.push_back({
            { apex.x, apex.y, apex.z, len },
            { spreadZ, spreadX, phase, width },
            { col.x, col.y, col.z, 0.135f + 0.065f * Rand01(rng) },
            { 12.0f, 0.0f, 1.0f, (float)b / (float)std::max(1u, volBeamCount) }
        });
    }
    volSlice.instanceCount = (uint32_t)out.solidInstances.size() - volSlice.instanceOffset;
    out.volumetricSlices.push_back(volSlice);

    out.particleQuad = BuildQuad(out);
    out.particleQuad.instanceOffset = 0;
    out.particleQuad.instanceCount  = particleCount;
    out.particleInstances.reserve(particleCount);
    for (uint32_t i = 0; i < particleCount; ++i) {
        float u = Rand01(rng);
        float rad = 4.2f + std::pow(u, 1.15f) * 28.0f;
        float ang = Rand01(rng) * 2.0f * kPi;
        float y0  = 0.25f + Rand01(rng) * 13.5f;
        float sz  = 0.015f + 0.040f * std::pow(Rand01(rng), 2.3f);
        Float3 col = (i % 5 == 0) ? Float3{ 1.0f, 0.96f, 0.88f } : kPalette[i % 3];
        float seed = Rand01(rng);
        out.particleInstances.push_back({
            { rad, y0, ang, sz },
            { 0.12f + 0.45f * (1.0f - u), 0.30f + 0.9f * seed, seed * 6.283185f, u },
            { col.x, col.y, col.z, 1.0f + 1.35f * seed },
            { 6.0f, 0.0f, 1.0f, seed }
        });
    }

    uint64_t tris = (uint64_t)(out.floorSlice.indexCount / 3);
    for (const auto& sl : out.mirrorSlices)     tris += (uint64_t)(sl.indexCount / 3) * (uint64_t)sl.instanceCount;
    for (const auto& sl : out.solidSlices)      tris += (uint64_t)(sl.indexCount / 3) * (uint64_t)sl.instanceCount;
    for (const auto& sl : out.glassSlices)      tris += (uint64_t)(sl.indexCount / 3) * (uint64_t)sl.instanceCount * 2ULL;
    for (const auto& sl : out.volumetricSlices) tris += (uint64_t)(sl.indexCount / 3) * (uint64_t)sl.instanceCount;
    tris += (uint64_t)(out.particleQuad.indexCount / 3) * (uint64_t)out.particleQuad.instanceCount;
    if (hasStudioModel) {
        uint64_t nagiCopies = (preset == Preset::Ultra) ? 6ULL : 2ULL;
        tris += studioTris * nagiCopies;
    }
    out.trianglesPerFrame   = tris;
    out.totalSolidInstances = (uint32_t)out.solidInstances.size();
    out.totalParticles      = (uint32_t)out.particleInstances.size();
}

void BuildConcertFrameConstants(double timeSec, uint32_t width, uint32_t height, Preset preset,
                                const StudioModel* studio, CameraMode camMode,
                                CameraHistory& history, FrameCB& out) {
    using namespace concert_detail;
    std::memset(&out, 0, sizeof(out));
    float t = (float)timeSec;
    const bool hasStudioModel = (studio && studio->loaded);

    Float3 eye, target;
    Float3 dancerAnchorWorld{ kStageCenter.x, 2.35f, kStageCenter.z };
    float fovDeg = 46.0f;
    float rollDeg = 0.0f;

    if (hasStudioModel && studio->HasDanceCamera()) {
        double tLoop = WrapDanceTime(*studio, timeSec);
        double fpos  = std::clamp(tLoop * (double)studio->animFps, 0.0, (double)(studio->camFrames.size() - 1));
        size_t i0    = (size_t)fpos;
        size_t i1    = std::min(i0 + 1, studio->camFrames.size() - 1);
        float weight = (float)(fpos - (double)i0);

        const StudioCameraFrame& c0 = studio->camFrames[i0];
        const StudioCameraFrame& c1 = studio->camFrames[i1];
        Float3 anchor = Lerp3(c0.anchor, c1.anchor, weight);
        dancerAnchorWorld = Mul3(anchor, kHeroScale);

        if (camMode == CameraMode::Follow) {
            Float3 tgtModel = Add3(anchor, { 0.0f, studio->followLift * studio->danceScale, 0.0f });
            Float3 eyeModel = Add3(tgtModel, { 0.0f, 1.85f * studio->danceScale, studio->followDistance * 1.22f * studio->danceScale });
            target  = Mul3(tgtModel, kHeroScale);
            eye     = Mul3(eyeModel, kHeroScale);
            fovDeg  = 46.0f;
            rollDeg = 0.0f;
        } else if (camMode == CameraMode::Cinematic) {
            float u = (c0.shotId == c1.shotId) ? weight : 0.0f;
            eye     = Mul3(Lerp3(c0.eye, c1.eye, u), kHeroScale);
            target  = Mul3(Lerp3(c0.target, c1.target, u), kHeroScale);
            fovDeg  = std::clamp(c0.fovDeg + (c1.fovDeg - c0.fovDeg) * u, 3.0f, 90.0f);
            rollDeg = c0.rollDeg + std::remainder(c1.rollDeg - c0.rollDeg, 360.0f) * u;
        } else {
            float sweep = 0.5f * kPi + 0.58f * std::sin(t * 0.28f - 0.35f);
            float dist  = (preset == Preset::Ultra) ? (10.6f + 1.1f * std::sin(t * 0.24f))
                                                    : (9.8f + 1.0f * std::sin(t * 0.26f));
            float camY  = 2.35f + 0.72f * std::sin(t * 0.36f + 0.2f);
            Float3 focus = Lerp3(dancerAnchorWorld, { kStageCenter.x - 0.4f, 2.25f, kStageCenter.z }, 0.45f);
            eye    = { focus.x + std::cos(sweep) * dist, camY, focus.z + std::sin(sweep) * dist };
            target = { focus.x, 2.20f + 0.10f * std::cos(t * 0.50f), focus.z };
            fovDeg = 47.0f;
            rollDeg = std::sin(t * 0.22f) * 1.1f;
        }
        if (eye.y < 0.25f) eye.y = 0.25f;
    } else if (hasStudioModel) {
        float sweep = 0.5f * kPi + 0.58f * std::sin(t * 0.28f - 0.35f);
        float dist  = 10.2f + 1.1f * std::sin(t * 0.25f);
        float camY  = 2.35f + 0.75f * std::sin(t * 0.35f);
        eye    = { kStageCenter.x + std::cos(sweep) * dist, camY, kStageCenter.z + std::sin(sweep) * dist };
        target = { kStageCenter.x, 2.25f, kStageCenter.z };
        fovDeg = 47.0f;
    } else {
        float sweep = 0.5f * kPi + 0.52f * std::sin(t * 0.24f - 0.25f);
        float dist  = 11.2f + 1.4f * std::sin(t * 0.20f);
        float camY  = 2.65f + 0.85f * std::sin(t * 0.31f);
        eye    = { kStageCenter.x + std::cos(sweep) * dist, camY, kStageCenter.z + std::sin(sweep) * dist };
        target = { kStageCenter.x, 2.20f, kStageCenter.z };
        fovDeg = 47.0f;
    }

    float aspect = (height > 0) ? ((float)width / (float)height) : (16.0f / 9.0f);
    Mat4 view = BuildViewMatrixWithRoll(eye, target, rollDeg);
    Mat4 proj = BuildPerspectiveMatrix(fovDeg * kPi / 180.0f, aspect, 0.15f, 320.0f);
    Mat4 vp   = MultiplyMatrix(view, proj);
    Mat4 ivp{};
    InvertMatrix(vp, ivp);

    std::memcpy(out.viewProj, vp.m, sizeof(float) * 16);
    std::memcpy(out.invViewProj, ivp.m, sizeof(float) * 16);
    out.camPosTime   = { eye.x, eye.y, eye.z, t };
    out.resAspect    = { (float)width, (float)height, 1.0f / (float)width, 1.0f / (float)height };
    out.corePosPower = { kGoldenArchPos.x, kGoldenArchPos.y, kGoldenArchPos.z, 1.0f + 0.12f * std::sin(t * 2.1f) };

    out.lightPos[0]   = { kVolLightOrigin.x, kVolLightOrigin.y, kVolLightOrigin.z, 45.0f };
    out.lightColor[0] = { 1.00f, 0.86f, 0.62f, 68.0f };

    out.lightPos[1]   = { kStageCenter.x - 5.5f, 2.4f, kStageCenter.z + 3.2f, 28.0f };
    out.lightColor[1] = { 1.00f, 0.20f, 0.64f, 20.0f };

    out.lightPos[2]   = { kStageCenter.x + 1.5f, 2.2f, kStageCenter.z + 4.0f, 28.0f };
    out.lightColor[2] = { 0.08f, 0.90f, 1.00f, 20.0f };

    out.lightPos[3]   = { kNeonOvalPos.x, kNeonOvalPos.y + 1.0f, kNeonOvalPos.z + 2.0f, 36.0f };
    out.lightColor[3] = { 0.85f, 0.30f, 0.95f, 24.0f };

    const uint32_t dancerCount = hasStudioModel ? ((preset == Preset::Ultra) ? 3u : 1u) : 0u;
    for (uint32_t d = 0; d < 3; ++d) {
        if (d < dancerCount) {
            float sc = (d == 0) ? 1.0f : ((d == 1) ? 0.92f : 0.95f);
            out.dancerPos[d] = {
                dancerAnchorWorld.x + kUltraDancerOff[d].x,
                dancerAnchorWorld.y,
                dancerAnchorWorld.z + kUltraDancerOff[d].z,
                sc
            };
        } else {
            out.dancerPos[d] = { 0.0f, -100.0f, 0.0f, 0.0f };
        }
    }

    float volStrength = (preset == Preset::Low) ? 0.72f : ((preset == Preset::Medium) ? 0.85f : 1.0f);
    out.stageParams      = { (float)(uint32_t)preset, hasStudioModel ? 1.0f : 0.0f, volStrength, (float)dancerCount };
    out.heroChromeSphere = kHeroChrome;
    out.heroSatinSphere  = kHeroSatin;
    out.heroGlassCube    = kHeroGlassCube;
    out.heroGlassRot     = { std::cos(kHeroGlassYaw), std::sin(kHeroGlassYaw), kHeroGlassYaw, 0.085f };
    out.heroRoseTorus    = kHeroRoseTorus;
    out.heroTorusParams  = { std::cos(kHeroTorusYaw), std::sin(kHeroTorusYaw), kHeroTorusMinor, kHeroTorusYaw };
    out.volLightDirPos   = { kVolLightOrigin.x, kVolLightOrigin.y, kVolLightOrigin.z, volStrength };
    out.stageCenter      = { kStageCenter.x, kStageCenter.y, kStageCenter.z, 1.0f + 0.08f * std::sin(t * 2.4f) };
    out.heroWaterSphere  = kHeroWaterSphere;
    out.cubePassParams   = { 0.0f, 1.0f, 0.0f, 0.0f };

    const Float3 camFwd = Norm3(Sub3(target, eye));
    Float3 focusPt = hasStudioModel
        ? Float3{ dancerAnchorWorld.x, dancerAnchorWorld.y + 0.95f, dancerAnchorWorld.z }
        : Float3{ kStageCenter.x, 2.20f, kStageCenter.z };
    const float focusDist = std::clamp(Dot3(Sub3(focusPt, eye), camFwd), 1.2f, 35.0f);

    const float teleBoost   = std::clamp(44.0f / std::max(fovDeg, 10.0f), 1.0f, 3.0f);
    const float closeBoost  = std::clamp((8.5f - focusDist) * 0.22f, 0.0f, 1.2f);
    const float presetDof   = (preset == Preset::Low) ? 0.10f : ((preset == Preset::Medium) ? 0.16f : ((preset == Preset::High) ? 0.22f : 0.26f));
    const float dofAperture = presetDof * (0.75f + 0.55f * (teleBoost - 1.0f) + 0.45f * closeBoost);

    const Float3 eyeDelta = Sub3(eye, history.prevEye);
    const float  eyeJump  = std::sqrt(Dot3(eyeDelta, eyeDelta));
    const bool   isCut    = !history.hasPrev || (camMode != history.prevMode) || (timeSec <= history.prevTime) ||
                            ((timeSec - history.prevTime) > 0.25) || (eyeJump > 1.25f) || (Dot3(camFwd, history.prevFwd) < 0.92f);

    if (isCut) {
        std::memcpy(out.prevViewProj, vp.m, sizeof(float) * 16);
    } else {
        std::memcpy(out.prevViewProj, history.prevVp.m, sizeof(float) * 16);
    }
    history.prevVp   = vp;
    history.prevEye  = eye;
    history.prevFwd  = camFwd;
    history.prevTime = timeSec;
    history.prevMode = camMode;
    history.hasPrev  = true;

    const float baseMb     = (preset == Preset::Low) ? 0.22f : ((preset == Preset::Medium) ? 0.45f : ((preset == Preset::High) ? 0.65f : 0.78f));
    const float mbStrength = isCut ? 0.0f : baseMb;
    const float anamStr    = (preset == Preset::Low) ? 0.28f : ((preset == Preset::Medium) ? 0.52f : ((preset == Preset::High) ? 0.78f : 1.00f));
    const float ssssWidth  = (preset == Preset::Low) ? 0.00f : ((preset == Preset::Medium) ? 0.65f : ((preset == Preset::High) ? 0.90f : 1.15f));

    out.postParams0 = { focusDist, dofAperture, mbStrength, anamStr };
    out.postParams1 = { ssssWidth, 0.15f, 320.0f, (float)(uint32_t)preset };

    float blurScale = (preset == Preset::Low) ? 1.15f : 1.42f;
    out.bloomParams = { 1.25f, 0.36f, blurScale, 0.0012f };
    out.displayParams = { 0.0f, 200.0f, 1000.0f, 0.0f };
}

void BuildConcertCubemapFaceConstants(const FrameCB& mainCb, uint32_t cubeSize, FrameCB outFaces[6]) {
    using namespace concert_detail;
    struct FaceBasis { Float3 fwd, right, up; };
    const FaceBasis faces[6] = {
        { {  1,  0,  0 }, {  0,  0,  1 }, { 0,  1,  0 } },
        { { -1,  0,  0 }, {  0,  0, -1 }, { 0,  1,  0 } },
        { {  0,  1,  0 }, {  1,  0,  0 }, { 0,  0,  1 } },
        { {  0, -1,  0 }, {  1,  0,  0 }, { 0,  0, -1 } },
        { {  0,  0, -1 }, {  1,  0,  0 }, { 0,  1,  0 } },
        { {  0,  0,  1 }, { -1,  0,  0 }, { 0,  1,  0 } },
    };

    const Float3 eye = { mainCb.heroChromeSphere.x, mainCb.heroChromeSphere.y + 0.35f, mainCb.heroChromeSphere.z + 1.55f };
    const Mat4 proj = BuildPerspectiveMatrix(kPi * 0.5f, 1.0f, 0.20f, 220.0f);
    const float invSz = (cubeSize > 0) ? (1.0f / (float)cubeSize) : (1.0f / 256.0f);

    for (int f = 0; f < 6; ++f) {
        outFaces[f] = mainCb;
        const FaceBasis& fb = faces[f];
        Mat4 view{};
        view.m[0]  = fb.right.x; view.m[1]  = fb.up.x; view.m[2]  = fb.fwd.x; view.m[3]  = 0.0f;
        view.m[4]  = fb.right.y; view.m[5]  = fb.up.y; view.m[6]  = fb.fwd.y; view.m[7]  = 0.0f;
        view.m[8]  = fb.right.z; view.m[9]  = fb.up.z; view.m[10] = fb.fwd.z; view.m[11] = 0.0f;
        view.m[12] = -Dot3(fb.right, eye);
        view.m[13] = -Dot3(fb.up,    eye);
        view.m[14] = -Dot3(fb.fwd,   eye);
        view.m[15] = 1.0f;

        Mat4 vp = MultiplyMatrix(view, proj);
        Mat4 ivp{};
        InvertMatrix(vp, ivp);

        std::memcpy(outFaces[f].viewProj, vp.m, sizeof(float) * 16);
        std::memcpy(outFaces[f].invViewProj, ivp.m, sizeof(float) * 16);
        outFaces[f].camPosTime     = { eye.x, eye.y, eye.z, mainCb.camPosTime.w };
        outFaces[f].resAspect      = { (float)cubeSize, (float)cubeSize, invSz, invSz };
        outFaces[f].cubePassParams = { 1.0f, 0.0f, (float)f, 0.0f };
    }
}

SceneDesc GetConcertSceneDesc() {
    return {
        SceneId::Concert,
        "concert",
        "Concert Stage",
        true,
        4.5,
        15.0,
        concert_detail::ConcertBuildAssets,
        concert_detail::ConcertSeekAndWarmup,
        concert_detail::ConcertEvaluateFrame,
        concert_detail::ConcertStreamTick
    };
}

} // namespace nagi
