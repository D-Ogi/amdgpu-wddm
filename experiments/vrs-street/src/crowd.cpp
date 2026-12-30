/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "crowd.h"
#include "job_pool.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace nagi {

namespace {

constexpr float    kPi = 3.14159265358979323846f;
constexpr uint32_t kFansPerChunk = 32;
constexpr uint32_t kPartsPerFan = 8; // torso, legs, head, hair, 2 arms, up to 2 light sticks
constexpr uint32_t kDetailedPartsPerFan = 30;
constexpr float    kFanScale = 2.55f; // the dancer on the stage is 4.6 m high, so the audience has the same scale
constexpr float    kFloorY = -2.2f;   // the audience stands below the stage (stage top = 0)
constexpr float    kStageHalfX = 18.0f, kStageFrontZ = 6.0f, kStageBackZ = -18.0f;
constexpr float    kFrontRowZ = 11.0f;
constexpr float    kSeatX = 2.15f;
constexpr float    kSeatZ = 2.35f;
constexpr float    kDetailedSeats = 0.8f; // Ultra: the seats are closer together, so more people are in the picture

struct Quat { float x, y, z, w; };

Float3 operator+(Float3 a, Float3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
Float3 operator-(Float3 a, Float3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
Float3 operator*(Float3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
float  Dot(Float3 a, Float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Float3 Cross(Float3 a, Float3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
Float3 Normalize(Float3 a) {
    const float l = std::sqrt(Dot(a, a));
    return (l > 1e-6f) ? a * (1.0f / l) : Float3{ 0.0f, 1.0f, 0.0f };
}

Quat Mul(Quat a, Quat b) {
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
             a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
             a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
Float3 Rotate(Quat q, Float3 v) {
    const Float3 u{ q.x, q.y, q.z };
    const Float3 t = Cross(u, v) * 2.0f;
    return v + t * q.w + Cross(u, t);
}
Quat FromEuler(float x, float y, float z) {
    const float cx = std::cos(x * 0.5f), sx = std::sin(x * 0.5f);
    const float cy = std::cos(y * 0.5f), sy = std::sin(y * 0.5f);
    const float cz = std::cos(z * 0.5f), sz = std::sin(z * 0.5f);
    return Mul(Mul({ 0.0f, sy, 0.0f, cy }, { sx, 0.0f, 0.0f, cx }), { 0.0f, 0.0f, sz, cz });
}
Quat Blend(Quat a, float wa, Quat b, float wb) {
    const float s = (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0.0f) ? -wb : wb;
    Quat r{ a.x * wa + b.x * s, a.y * wa + b.y * s, a.z * wa + b.z * s, a.w * wa + b.w * s };
    const float l = 1.0f / std::sqrt(std::max(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w, 1e-12f));
    return { r.x * l, r.y * l, r.z * l, r.w * l };
}

void SetWorld(CrowdDrawCB& cb, Quat q, Float3 s, Float3 t) {
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    cb.world[0] = { (1.0f - 2.0f * (yy + zz)) * s.x, 2.0f * (xy - wz) * s.y, 2.0f * (xz + wy) * s.z, t.x };
    cb.world[1] = { 2.0f * (xy + wz) * s.x, (1.0f - 2.0f * (xx + zz)) * s.y, 2.0f * (yz - wx) * s.z, t.y };
    cb.world[2] = { 2.0f * (xz - wy) * s.x, 2.0f * (yz + wx) * s.y, (1.0f - 2.0f * (xx + yy)) * s.z, t.z };
}

uint32_t Hash(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
float Rand(uint32_t& state) {
    state = Hash(state + 0x9e3779b9u);
    return (float)(state & 0xFFFFFFu) / (float)0x1000000u;
}
float Saturate(float v) { return std::clamp(v, 0.0f, 1.0f); }

// ---- Meshes ----

void Finish(CrowdAssets::Mesh& m) {
    Float3 lo{ 1e9f, 1e9f, 1e9f }, hi{ -1e9f, -1e9f, -1e9f };
    for (const Vertex& v : m.vertices) {
        lo = { std::min(lo.x, v.pos.x), std::min(lo.y, v.pos.y), std::min(lo.z, v.pos.z) };
        hi = { std::max(hi.x, v.pos.x), std::max(hi.y, v.pos.y), std::max(hi.z, v.pos.z) };
    }
    m.center = (lo + hi) * 0.5f;
    m.radius = 0.0f;
    for (const Vertex& v : m.vertices) {
        const Float3 d = v.pos - m.center;
        m.radius = std::max(m.radius, std::sqrt(Dot(d, d)));
    }
}

// Closed solid of revolution around +Y. ring = { y, radius in x, radius in z }. Triangles are counter-clockwise from outside.
void Lathe(CrowdAssets::Mesh& m, const std::vector<Float3>& rings, uint32_t sides, Float3 offset = {}) {
    const uint32_t base = (uint32_t)m.vertices.size();
    const uint32_t n = (uint32_t)rings.size();
    for (uint32_t r = 0; r < n; ++r) {
        const Float3 a = rings[r ? r - 1 : 0], b = rings[std::min(r + 1, n - 1)];
        const float slope = ((a.y + a.z) - (b.y + b.z)) * 0.5f;
        const float rise = std::max(b.x - a.x, 1e-4f);
        for (uint32_t s = 0; s <= sides; ++s) {
            const float u = (float)s / (float)sides;
            const float c = std::cos(u * 2.0f * kPi), k = std::sin(u * 2.0f * kPi);
            Vertex v{};
            v.pos = Float3{ c * rings[r].y, rings[r].x, k * rings[r].z } + offset;
            v.normal = Normalize({ c * rise, slope, k * rise });
            v.uv = { u, (float)r / (float)(n - 1) };
            m.vertices.push_back(v);
        }
    }
    for (uint32_t r = 0; r + 1 < n; ++r) {
        for (uint32_t s = 0; s < sides; ++s) {
            const uint16_t i0 = (uint16_t)(base + r * (sides + 1) + s), i1 = (uint16_t)(i0 + 1);
            const uint16_t i2 = (uint16_t)(i0 + sides + 1), i3 = (uint16_t)(i2 + 1);
            for (uint16_t i : { i0, i2, i1, i1, i2, i3 }) m.indices.push_back(i);
        }
    }
}

void Ellipsoid(CrowdAssets::Mesh& m, Float3 c, Float3 r, uint32_t rings, uint32_t sides) {
    std::vector<Float3> p;
    for (uint32_t i = 0; i <= rings; ++i) {
        const float a = kPi * (float)i / (float)rings;
        p.push_back({ -std::cos(a) * r.y, std::sin(a) * r.x, std::sin(a) * r.z });
    }
    Lathe(m, p, sides, c);
}

void Box(CrowdAssets::Mesh& m) {
    const Float3 axes[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (const Float3& n : axes) {
        const Float3 up = (std::fabs(n.y) > 0.5f) ? Float3{ 0, 0, 1 } : Float3{ 0, 1, 0 };
        const Float3 right = Cross(up, n);
        const uint16_t b = (uint16_t)m.vertices.size();
        for (int i = 0; i < 4; ++i) {
            const float x = (i & 1) ? 0.5f : -0.5f, y = (i & 2) ? 0.5f : -0.5f;
            m.vertices.push_back({ n * 0.5f + right * x + up * y, n, { x + 0.5f, 0.5f - y } });
        }
        for (uint16_t i : { 0, 1, 2, 2, 1, 3 }) m.indices.push_back((uint16_t)(b + i));
    }
}

void BuildAssets(CrowdAssets& a) {
    // One person: 1.7 units high, feet at y = 0. The parts are around their joint.
    Lathe(a.meshes[kMeshTorso], { { -0.10f, 0.02f, 0.02f }, { -0.08f, 0.155f, 0.105f }, { 0.10f, 0.135f, 0.095f }, { 0.30f, 0.175f, 0.115f },
                                  { 0.42f, 0.185f, 0.105f }, { 0.49f, 0.10f, 0.075f }, { 0.55f, 0.05f, 0.05f } }, 14);
    Lathe(a.meshes[kMeshLegs], { { 0.00f, 0.02f, 0.05f }, { 0.01f, 0.060f, 0.075f }, { 0.12f, 0.045f, 0.045f }, { 0.45f, 0.060f, 0.062f }, { 0.82f, 0.085f, 0.090f } },
          10, { 0.085f, 0.0f, 0.0f });
    Lathe(a.meshes[kMeshLegs], { { 0.00f, 0.02f, 0.05f }, { 0.01f, 0.060f, 0.075f }, { 0.12f, 0.045f, 0.045f }, { 0.45f, 0.060f, 0.062f }, { 0.82f, 0.085f, 0.090f } },
          10, { -0.085f, 0.0f, 0.0f });
    Ellipsoid(a.meshes[kMeshHead], { 0.0f, 0.115f, -0.010f }, { 0.085f, 0.115f, 0.100f }, 8, 14);
    Ellipsoid(a.meshes[kMeshHair], { 0.0f, 0.140f, 0.022f }, { 0.108f, 0.120f, 0.112f }, 8, 14);
    Lathe(a.meshes[kMeshHair], { { -0.20f, 0.050f, 0.028f }, { -0.05f, 0.092f, 0.050f }, { 0.12f, 0.100f, 0.080f } }, 12, { 0.0f, 0.0f, 0.045f });
    Lathe(a.meshes[kMeshArm], { { -0.03f, 0.020f, 0.020f }, { 0.00f, 0.050f, 0.050f }, { 0.26f, 0.038f, 0.038f }, { 0.50f, 0.028f, 0.028f },
                                { 0.54f, 0.036f, 0.026f }, { 0.60f, 0.030f, 0.022f }, { 0.63f, 0.005f, 0.005f } }, 8);
    Lathe(a.meshes[kMeshStick], { { -0.02f, 0.004f, 0.004f }, { 0.00f, 0.020f, 0.020f }, { 0.30f, 0.018f, 0.018f }, { 0.32f, 0.004f, 0.004f } }, 8);
    Box(a.meshes[kMeshBox]);
    // Parts of a detailed person. The legs go down from the joint, the arms go up. Band and bead have the radius 1.
    Lathe(a.meshes[kMeshUpperArm], { { -0.03f, 0.020f, 0.020f }, { 0.00f, 0.054f, 0.054f }, { 0.25f, 0.043f, 0.043f }, { 0.29f, 0.010f, 0.010f } }, 8);
    Lathe(a.meshes[kMeshForearm], { { -0.03f, 0.010f, 0.010f }, { 0.00f, 0.037f, 0.037f }, { 0.08f, 0.040f, 0.038f }, { 0.26f, 0.026f, 0.026f }, { 0.28f, 0.010f, 0.010f } }, 8);
    Lathe(a.meshes[kMeshHand], { { -0.01f, 0.010f, 0.008f }, { 0.00f, 0.027f, 0.019f }, { 0.05f, 0.037f, 0.023f }, { 0.10f, 0.029f, 0.018f }, { 0.115f, 0.005f, 0.005f } }, 7);
    Lathe(a.meshes[kMeshThigh], { { -0.45f, 0.015f, 0.015f }, { -0.42f, 0.056f, 0.058f }, { -0.20f, 0.074f, 0.080f }, { 0.00f, 0.086f, 0.092f }, { 0.04f, 0.030f, 0.030f } }, 9);
    Lathe(a.meshes[kMeshShin], { { -0.42f, 0.020f, 0.020f }, { -0.40f, 0.048f, 0.050f }, { -0.26f, 0.056f, 0.060f }, { 0.00f, 0.056f, 0.058f }, { 0.03f, 0.015f, 0.015f } }, 9);
    Ellipsoid(a.meshes[kMeshShoe], { 0.0f, -0.010f, -0.045f }, { 0.050f, 0.045f, 0.110f }, 6, 9);
    Lathe(a.meshes[kMeshBand], { { -0.5f, 0.88f, 0.88f }, { -0.38f, 1.0f, 1.0f }, { 0.38f, 1.0f, 1.0f }, { 0.5f, 0.88f, 0.88f } }, 10);
    Ellipsoid(a.meshes[kMeshBead], {}, { 1.0f, 1.0f, 1.0f }, 5, 8);
    for (auto& m : a.meshes) Finish(m);

    a.texels.resize((size_t)kCrowdMaterials * 2 * kCrowdTexSize * kCrowdTexSize);
    for (uint32_t tex = 0; tex < kCrowdMaterials * 2; ++tex) {
        uint32_t rng = Hash(tex * 977u + 13u);
        const float fx = 1.0f + std::floor(Rand(rng) * 3.0f), fy = 1.0f + std::floor(Rand(rng) * 3.0f);
        const float base = 0.55f + 0.35f * Rand(rng), kind = Rand(rng);
        const float tint[3] = { 0.75f + 0.25f * Rand(rng), 0.75f + 0.25f * Rand(rng), 0.75f + 0.25f * Rand(rng) };
        for (uint32_t y = 0; y < kCrowdTexSize; ++y) {
            for (uint32_t x = 0; x < kCrowdTexSize; ++x) {
                const float u = (float)x / (float)kCrowdTexSize, v = (float)y / (float)kCrowdTexSize;
                const float sx = std::sin(u * fx * 2.0f * kPi), sy = std::sin(v * fy * 2.0f * kPi);
                const float wave = (kind < 0.35f) ? sy : (kind < 0.6f) ? sx : (kind < 0.8f) ? sx * sy : 0.0f;
                const float value = base + (1.0f - base) * 0.8f * wave + 0.04f * (Rand(rng) - 0.5f);
                uint32_t rgba = 0xFF000000u;
                for (uint32_t c = 0; c < 3; ++c) rgba |= (uint32_t)(Saturate(value * tint[c]) * 255.0f + 0.5f) << (8 * c);
                a.texels[((size_t)tex * kCrowdTexSize + y) * kCrowdTexSize + x] = rgba;
            }
        }
    }
}

// ---- Skeleton of one person ----

enum Joint : uint32_t { kHips, kSpine, kChest, kNeck, kHead, kShoulderR, kUpperR, kForeR, kHandR, kShoulderL, kUpperL, kForeL, kHandL, kJoints };
constexpr int    kParent[kJoints] = { -1, kHips, kSpine, kChest, kNeck, kChest, kShoulderR, kUpperR, kForeR, kChest, kShoulderL, kUpperL, kForeL };
constexpr Float3 kBind[kJoints] = {
    { 0.0f, 0.86f, 0.0f }, { 0.0f, 0.08f, 0.0f }, { 0.0f, 0.12f, 0.0f }, { 0.0f, 0.30f, 0.0f }, { 0.0f, 0.06f, 0.0f },
    { 0.13f, 0.20f, 0.0f }, { 0.05f, 0.0f, 0.0f }, { 0.0f, 0.27f, 0.0f }, { 0.0f, 0.27f, 0.0f },
    { -0.13f, 0.20f, 0.0f }, { -0.05f, 0.0f, 0.0f }, { 0.0f, 0.27f, 0.0f }, { 0.0f, 0.27f, 0.0f },
};

struct Pose { Quat rot[kJoints]; Float3 pos[kJoints]; };

// Three clips (wave of the light stick, jump, slow sway) evaluated and blended for each joint, as an animation graph does.
void EvaluatePose(float beat, float phase, float energy, Float3 root, float yaw, float scale, bool bothArms, Pose& out) {
    const float a = beat * kPi + phase, wj = energy * energy, ww = energy * (1.0f - energy) * 2.0f + 0.15f, ws = 1.0f - 0.8f * energy;
    const float total = 1.0f / (wj + ww + ws);
    const float s1 = std::sin(a), c1 = std::cos(a), s2 = std::sin(a * 2.0f), h = std::sin(a * 0.5f);
    for (uint32_t j = 0; j < kJoints; ++j) {
        const float side = (j >= kShoulderL) ? -1.0f : 1.0f;
        const float lift = (side > 0.0f || bothArms) ? 1.0f : 0.0f;
        Quat wave{ 0, 0, 0, 1 }, jump{ 0, 0, 0, 1 }, sway{ 0, 0, 0, 1 };
        switch (j) {
        case kHips:    wave = FromEuler(0.02f * s2, 0.06f * s1, 0.04f * s1); jump = FromEuler(0.10f * s2, 0.0f, 0.02f * s1); sway = FromEuler(0.0f, 0.04f * h, 0.05f * h); break;
        case kSpine:   wave = FromEuler(0.03f, 0.08f * s1, 0.05f * s1);      jump = FromEuler(-0.08f * s2, 0.05f * s1, 0.0f); sway = FromEuler(0.02f, 0.05f * h, 0.04f * h); break;
        case kChest:   wave = FromEuler(0.02f, 0.06f * c1, 0.05f * s1);      jump = FromEuler(-0.05f * s2, 0.0f, 0.03f * c1); sway = FromEuler(0.0f, 0.04f * h, 0.03f * h); break;
        case kNeck:    wave = FromEuler(-0.08f, 0.0f, -0.05f * s1);          jump = FromEuler(-0.12f, 0.0f, 0.0f);            sway = FromEuler(-0.05f, 0.05f * h, 0.0f); break;
        case kHead:    wave = FromEuler(-0.05f + 0.04f * s2, 0.10f * h, 0.0f); jump = FromEuler(-0.08f + 0.08f * s2, 0.0f, 0.0f); sway = FromEuler(-0.04f, 0.12f * h, 0.04f * h); break;
        case kUpperR:
        case kUpperL:  // 0 = arm straight up, pi = arm down
            wave = FromEuler(-0.35f, 0.0f, side * -(0.14f + 0.26f * s1 * side) * lift + side * -2.75f * (1.0f - lift));
            jump = FromEuler(-0.25f - 0.35f * s2, 0.0f, side * -0.10f * lift + side * -2.45f * (1.0f - lift));
            sway = FromEuler(-0.55f, 0.0f, side * -(1.05f + 0.10f * h) * lift + side * -2.85f * (1.0f - lift));
            break;
        case kForeR:
        case kForeL:
            wave = FromEuler(-0.35f - 0.20f * s1, 0.0f, side * 0.20f);
            jump = FromEuler(-0.45f - 0.40f * s2, 0.0f, side * 0.10f);
            sway = FromEuler(-1.10f + 0.10f * h, 0.0f, side * 0.55f);
            break;
        case kHandR:
        case kHandL:   wave = FromEuler(-0.25f * s1, 0.0f, 0.25f * s1); jump = FromEuler(-0.30f * s2, 0.0f, 0.0f); sway = FromEuler(0.0f, 0.0f, 0.20f * h); break;
        default: break;
        }
        const Quat local = Blend(Blend(wave, ww * total, jump, wj * total), 1.0f - ws * total, sway, ws * total);
        if (kParent[j] < 0) {
            out.rot[j] = Mul(FromEuler(0.0f, yaw, 0.0f), local);
            out.pos[j] = root + Float3{ 0.0f, kBind[j].y * scale, 0.0f };
        } else {
            out.rot[j] = Mul(out.rot[kParent[j]], local);
            out.pos[j] = out.pos[kParent[j]] + Rotate(out.rot[kParent[j]], kBind[j] * scale);
        }
    }
}

// The light sticks change colour in waves that run through the audience.
Float3 StickColor(float t, Float3 p, float seed) {
    static constexpr Float3 kPalette[6] = {
        { 1.00f, 0.10f, 0.45f }, { 0.10f, 0.55f, 1.00f }, { 0.20f, 1.00f, 0.45f }, { 1.00f, 0.42f, 0.05f }, { 0.60f, 0.18f, 1.00f }, { 0.10f, 0.95f, 0.95f },
    };
    const float w = t * 0.35f + p.z * 0.018f + std::fabs(p.x) * 0.012f + ((seed > 0.88f) ? 2.0f : 0.0f);
    const float k = w - std::floor(w / 6.0f) * 6.0f;
    const uint32_t i = std::min((uint32_t)k, 5u);
    const float f = Saturate((k - (float)i - 0.7f) / 0.3f);
    return kPalette[i] * (1.0f - f) + kPalette[(i + 1) % 6] * f;
}

} // namespace

// ---- Audience and stage ----

struct CrowdSim::Fan {
    Float3   home;
    Float3   shirt, trousers, hair, skin;
    float    scale, phase, seed, energy;
    uint16_t material;
    bool     bothArms, secondStick;
};

struct CrowdSim::Prop {
    Float3   center, size;
    Float3   color;
    float    glow, yaw, phase;
    uint16_t material;
    bool     screen, shadow;
};

struct CrowdSim::Chunk {
    uint32_t firstObject = 0;
    uint32_t objectCount = 0;
    std::vector<uint64_t> keys;
};

struct CrowdSim::ViewVolume {
    Float4 planes[6];
    Float3 eye;

    ViewVolume(const float* m, Float3 eyePos) : eye(eyePos) {
        auto column = [m](int j) { return Float4{ m[j], m[4 + j], m[8 + j], m[12 + j] }; };
        auto sum = [](Float4 a, Float4 b, float s) { return Float4{ a.x + b.x * s, a.y + b.y * s, a.z + b.z * s, a.w + b.w * s }; };
        const Float4 x = column(0), y = column(1), z = column(2), w = column(3);
        const Float4 p[6] = { sum(w, x, 1.0f), sum(w, x, -1.0f), sum(w, y, 1.0f), sum(w, y, -1.0f), z, sum(w, z, -1.0f) };
        for (int i = 0; i < 6; ++i) {
            const float l = 1.0f / std::sqrt(p[i].x * p[i].x + p[i].y * p[i].y + p[i].z * p[i].z);
            planes[i] = { p[i].x * l, p[i].y * l, p[i].z * l, p[i].w * l };
        }
    }
    bool Visible(Float3 c, float r) const {
        for (const Float4& p : planes)
            if (p.x * c.x + p.y * c.y + p.z * c.z + p.w < -r) return false;
        return true;
    }
};

CrowdSim::CrowdSim(const CrowdConfig& cfg, uint32_t width, uint32_t height) : m_cfg(cfg), m_width(width), m_height(height),
    m_partsPerFan(cfg.detailed ? kDetailedPartsPerFan : kPartsPerFan) {
    BuildAssets(m_assets);
    BuildAudience();
    BuildProps();
    const uint32_t fanChunks = ((uint32_t)m_fans.size() + kFansPerChunk - 1) / kFansPerChunk;
    m_chunks.resize(fanChunks + 1);
    for (uint32_t c = 0; c <= fanChunks; ++c) m_chunks[c].firstObject = c * kFansPerChunk * m_partsPerFan;
    m_objects.resize((size_t)m_chunks.back().firstObject + m_props.size());
    m_keys.reserve(MaxDraws());
    m_draws.reserve(MaxDraws());
    m_pool = std::make_unique<JobPool>(std::max(cfg.simThreads, cfg.recordThreads));
}

CrowdSim::~CrowdSim() = default;

uint32_t CrowdSim::MaxDraws() const {
    return 2u * ((uint32_t)m_fans.size() * m_partsPerFan + (uint32_t)m_props.size());
}

void CrowdSim::BuildAudience() {
    m_columns = std::max(8u, (uint32_t)std::lround(std::sqrt((float)m_cfg.fans * 1.5f)));
    m_fans.resize(m_cfg.fans);
    const float seats = m_cfg.detailed ? kDetailedSeats : 1.0f;
    for (uint32_t i = 0; i < m_cfg.fans; ++i) {
        uint32_t rng = Hash(i * 2654435761u + 7u);
        Fan& f = m_fans[i];
        const uint32_t row = i / m_columns, col = i % m_columns;
        const float x = ((float)col - 0.5f * (float)(m_columns - 1) + ((row & 1) ? 0.5f : 0.0f)) * kSeatX * seats;
        f.home = { x + (Rand(rng) - 0.5f) * 0.7f * seats, kFloorY, kFrontRowZ + (float)row * kSeatZ * seats + 0.006f * x * x + (Rand(rng) - 0.5f) * 0.7f * seats };
        f.scale = kFanScale * (0.90f + 0.20f * Rand(rng));
        f.phase = (Rand(rng) - 0.5f) * 0.9f;
        f.seed = Rand(rng);
        f.energy = 0.25f + 0.75f * Rand(rng);
        static constexpr Float3 kShirt[8] = { { 0.86f, 0.86f, 0.90f }, { 0.10f, 0.11f, 0.14f }, { 0.75f, 0.14f, 0.24f }, { 0.16f, 0.30f, 0.66f },
                                              { 0.90f, 0.62f, 0.22f }, { 0.22f, 0.52f, 0.36f }, { 0.55f, 0.34f, 0.66f }, { 0.92f, 0.62f, 0.72f } };
        static constexpr Float3 kHairs[6] = { { 0.035f, 0.028f, 0.030f }, { 0.10f, 0.055f, 0.035f }, { 0.24f, 0.13f, 0.06f }, { 0.60f, 0.45f, 0.20f }, { 0.55f, 0.14f, 0.28f }, { 0.16f, 0.28f, 0.52f } };
        static constexpr Float3 kSkins[4] = { { 0.86f, 0.64f, 0.52f }, { 0.74f, 0.50f, 0.38f }, { 0.52f, 0.33f, 0.24f }, { 0.34f, 0.21f, 0.15f } };
        f.shirt = kShirt[(uint32_t)(Rand(rng) * 8.0f)];
        f.trousers = Float3{ 0.09f, 0.11f, 0.18f } * (0.6f + 1.2f * Rand(rng));
        f.hair = kHairs[(uint32_t)(Rand(rng) * 6.0f)];
        f.skin = kSkins[(uint32_t)(Rand(rng) * 4.0f)];
        f.material = (uint16_t)(Rand(rng) * (float)(kCrowdMaterials - 8));
        f.bothArms = Rand(rng) > 0.55f;
        f.secondStick = f.bothArms && Rand(rng) > 0.35f;
    }
    for (auto& p : m_positions) {
        p.resize(m_cfg.fans);
        for (uint32_t i = 0; i < m_cfg.fans; ++i) p[i] = m_fans[i].home;
    }
}

void FitShowcaseToConcert(SceneGeometry& geom) {
    const MeshSlice& floor = geom.floorSlice;
    uint32_t last = 0;
    for (uint32_t i = 0; i < floor.indexCount; ++i) last = std::max(last, geom.indices[floor.indexOffset + i]);
    float half = 0.0f;
    for (uint32_t i = 0; i <= last; ++i) half = std::max(half, geom.vertices[(size_t)floor.vertexOffset + i].pos.x);
    for (uint32_t i = 0; i <= last; ++i) {
        Float3& p = geom.vertices[(size_t)floor.vertexOffset + i].pos;
        p.x *= kStageHalfX / half;
        p.z = 0.5f * (kStageFrontZ + kStageBackZ) + p.z * 0.5f * (kStageFrontZ - kStageBackZ) / half;
    }
    for (InstanceData& id : geom.solidInstances) {
        const float type = (id.extra.x < -0.5f) ? -id.extra.x - 100.0f : id.extra.x; // a mirrored copy has the type -(type + 100)
        if (type < 0.5f || type > 1.5f) continue;                                   // 1 = spire
        const float dx = id.posScale.x + 2.0f, dz = id.posScale.z + 2.5f, r = std::sqrt(dx * dx + dz * dz); // center of the ring of spires
        const float k = (28.0f + 0.8f * (r - 18.8f)) / r;                           // clear of the stage and the towers
        id.posScale.x = dx * k - 2.0f;
        id.posScale.z = dz * k - 2.5f;
        id.posScale.y = kFloorY;
    }
}

void CrowdSim::BuildProps() {
    auto add = [this](Float3 c, Float3 s, Float3 color, float glow, uint32_t mat, bool screen = false, bool shadow = true, float yaw = 0.0f, float phase = 0.0f) {
        m_props.push_back({ c, s, color, glow, yaw, phase, (uint16_t)(kCrowdMaterials - 1 - (mat & 7u)), screen, shadow });
    };
    const Float3 dark{ 0.10f, 0.11f, 0.14f }, steel{ 0.34f, 0.36f, 0.42f };
    for (int z = 0; z < 14; ++z)
        for (int x = -9; x <= 9; ++x) add({ (float)x * 9.0f, kFloorY - 0.25f, (float)z * 9.0f - 12.0f }, { 8.94f, 0.5f, 8.94f }, dark, 0.0f, 0, false, false);
    // Ground up to the horizon, behind and beside the tiles
    add({ 0.0f, kFloorY - 0.25f, -118.25f }, { 600.0f, 0.5f, 203.5f }, dark, 0.0f, 0, false, false);
    for (int side = -1; side <= 1; side += 2) add({ (float)side * 192.75f, kFloorY - 0.25f, 46.5f }, { 214.5f, 0.5f, 126.0f }, dark, 0.0f, 0, false, false);
    // Stage: platform tiles below the mirror floor, front lip with light strip, stairs
    for (int z = 0; z < 6; ++z)
        for (int x = -4; x <= 4; ++x) add({ (float)x * 4.0f, -0.58f, (float)z * 4.0f - 16.0f }, { 3.96f, 1.1f, 3.96f }, { 0.16f, 0.16f, 0.20f }, 0.0f, 1);
    for (int x = -9; x <= 9; ++x) add({ (float)x * 2.0f - 0.0f, -0.12f, 6.06f }, { 1.90f, 0.10f, 0.12f }, { 0.25f, 0.75f, 1.0f }, 3.2f, 2, true, false, 0.0f, (float)x * 0.35f);
    for (int s = 0; s < 4; ++s) add({ 0.0f, -0.55f - 0.42f * (float)s, 6.6f + 0.7f * (float)s }, { 6.0f, 0.40f, 0.7f }, { 0.20f, 0.20f, 0.25f }, 0.0f, 1);
    // Screen wall behind the dancer
    for (int y = 0; y < 7; ++y)
        for (int x = -11; x <= 11; ++x)
            add({ (float)x * 2.0f, 2.4f + (float)y * 2.0f, -16.2f - 0.030f * (float)(x * x) }, { 1.92f, 1.92f, 0.2f }, { 1.0f, 1.0f, 1.0f }, 1.0f, (uint32_t)(x + y), true, false,
                (float)x * -0.055f, (float)x * 0.28f + (float)y * 0.45f);
    // Towers, cross beams and lamps
    for (int side = -1; side <= 1; side += 2) {
        for (int k = 0; k < 16; ++k) {
            for (int c = 0; c < 4; ++c)
                add({ (float)side * 21.0f + ((c & 1) ? 0.55f : -0.55f), kFloorY + 0.6f + (float)k * 1.2f, -5.0f + ((c & 2) ? 0.55f : -0.55f) }, { 0.14f, 1.2f, 0.14f }, steel, 0.0f, 3);
            add({ (float)side * 21.0f, kFloorY + 1.2f + (float)k * 1.2f, -5.0f }, { 1.24f, 0.10f, 1.24f }, steel, 0.0f, 3);
        }
        for (int k = 0; k < 6; ++k) add({ (float)side * 17.6f, 0.6f + (float)k * 1.45f, 2.0f }, { 2.4f, 1.38f, 1.6f }, { 0.05f, 0.05f, 0.06f }, 0.0f, 4, false, true, (float)side * -0.25f);
    }
    for (int x = -10; x <= 10; ++x) {
        add({ (float)x * 2.0f, 17.0f, -5.0f }, { 2.0f, 0.16f, 0.16f }, steel, 0.0f, 3);
        add({ (float)x * 2.0f, 16.0f, -5.0f }, { 2.0f, 0.16f, 0.16f }, steel, 0.0f, 3);
        add({ (float)x * 2.0f, 16.5f, -5.0f }, { 0.12f, 1.0f, 0.12f }, steel, 0.0f, 3);
        add({ (float)x * 2.0f, 15.55f, -4.8f }, { 0.55f, 0.55f, 0.35f }, { 1.0f, 0.92f, 0.80f }, 5.0f, 5, true, false, 0.0f, (float)x * 0.6f);
    }
    // Barrier between the stage and the first row
    for (int x = -14; x <= 14; ++x) {
        add({ (float)x * 2.0f, kFloorY + 1.05f, 9.2f }, { 1.96f, 0.14f, 0.14f }, steel, 0.0f, 3);
        add({ (float)x * 2.0f + 0.95f, kFloorY + 0.5f, 9.2f }, { 0.10f, 1.1f, 0.10f }, steel, 0.0f, 3);
    }
}

// Sort key: pass, pipeline, depth (front to back), material, mesh, object. The object index makes each key unique, so the order
// does not depend on the thread that made it.
void CrowdSim::Emit(Chunk& out, uint32_t mesh, uint32_t pipe, uint32_t material, bool castShadow, const CrowdDrawCB& cb,
                    const ViewVolume& main, const ViewVolume& shadow) {
    const CrowdAssets::Mesh& m = m_assets.meshes[mesh];
    auto dot = [&](int r) { return cb.world[r].x * m.center.x + cb.world[r].y * m.center.y + cb.world[r].z * m.center.z + cb.world[r].w; };
    const Float3 c{ dot(0), dot(1), dot(2) };
    float scale2 = 0.0f;
    for (int a = 0; a < 3; ++a) {
        const Float3 axis = (a == 0) ? Float3{ cb.world[0].x, cb.world[1].x, cb.world[2].x }
                          : (a == 1) ? Float3{ cb.world[0].y, cb.world[1].y, cb.world[2].y }
                                     : Float3{ cb.world[0].z, cb.world[1].z, cb.world[2].z };
        scale2 = std::max(scale2, Dot(axis, axis));
    }
    const float r = m.radius * std::sqrt(scale2);
    const bool inMain = main.Visible(c, r);
    const bool inShadow = castShadow && shadow.Visible(c, r);
    if (!inMain && !inShadow) return;

    const uint32_t object = out.firstObject + out.objectCount++;
    m_objects[object] = cb;
    const Float3 d = c - main.eye;
    const uint64_t depth = std::min<uint64_t>((uint64_t)(std::sqrt(Dot(d, d)) * 0.5f), 127u);
    const uint64_t low = ((uint64_t)material << 36) | ((uint64_t)mesh << 32) | object;
    if (inShadow) out.keys.push_back(((uint64_t)kPipeShadow << 52) | low);
    if (inMain) out.keys.push_back((1ull << 60) | ((uint64_t)pipe << 52) | (depth << 44) | low);
}

namespace {

// Ultra: one person of up to 30 objects. The pixels stay almost the same, but the CPU gets several times more draws.
// emit(mesh, pipe, material, rotation, position, scale, color, glow, uvScale, castShadow)
template <class FanT, class EmitPart>
void BuildDetailedPerson(const FanT& f, const Pose& pose, Float3 root, float yaw, float jump, Float3 glow, float bright, const EmitPart& emit) {
    static constexpr Float3 kExtra[6] = { { 0.80f, 0.16f, 0.22f }, { 0.12f, 0.42f, 0.70f }, { 0.88f, 0.68f, 0.18f },
                                          { 0.18f, 0.55f, 0.42f }, { 0.52f, 0.28f, 0.68f }, { 0.78f, 0.78f, 0.82f } };
    const Float3 extra = kExtra[std::min((uint32_t)(f.seed * 6.0f), 5u)], dark{ 0.05f, 0.05f, 0.06f };
    const float k = f.scale;
    const Float3 s{ k, k, k };
    auto at = [&](uint32_t joint, Float3 local) { return pose.pos[joint] + Rotate(pose.rot[joint], local * k); };
    auto material = [&](uint32_t a, uint32_t b) { return (f.material * a + b) % (kCrowdMaterials - 8); };

    emit(kMeshTorso, kPipeCloth, f.material, pose.rot[kSpine], pose.pos[kSpine], s, f.shirt, 0.0f, 1.0f, true);
    emit(kMeshBand, kPipeCloth, material(9, 4), pose.rot[kSpine], at(kSpine, { 0.0f, -0.06f, 0.0f }), Float3{ 0.164f, 0.045f, 0.114f } * k, dark, 0.0f, 2.0f, true);
    emit(kMeshBand, kPipeCloth, material(11, 5), pose.rot[kSpine], at(kSpine, { 0.0f, 0.50f, 0.0f }), Float3{ 0.090f, 0.040f, 0.070f } * k, extra, 0.0f, 2.0f, true);
    emit(kMeshBox, kPipeCloth, material(13, 6), pose.rot[kSpine], at(kSpine, { 0.0f, 0.25f, 0.160f }), Float3{ 0.24f, 0.32f, 0.12f } * k, extra, 0.0f, 1.0f, true);
    emit(kMeshBox, kPipeCloth, material(17, 7), pose.rot[kSpine], at(kSpine, { 0.0f, 0.17f, 0.232f }), Float3{ 0.18f, 0.14f, 0.04f } * k, extra * 0.7f, 0.0f, 1.0f, true);
    emit(kMeshHead, kPipeSkin, material(3, 1), pose.rot[kHead], pose.pos[kHead], s, f.skin, 0.0f, 1.0f, true);
    emit(kMeshHair, kPipeCloth, material(5, 2), pose.rot[kHead], pose.pos[kHead], s, f.hair, 0.0f, 1.0f, true);
    emit(kMeshBand, kPipeCloth, material(19, 8), pose.rot[kHead], at(kHead, { 0.0f, 0.170f, 0.018f }), Float3{ 0.110f, 0.022f, 0.114f } * k, extra, 0.0f, 3.0f, true);

    const Quat   turn = FromEuler(0.0f, yaw, 0.0f);
    const Float3 forward = Rotate(turn, { 0.0f, 0.0f, -1.0f });
    for (uint32_t i = 0; i < 2; ++i) {
        const float    side = i ? -1.0f : 1.0f;
        const uint32_t upper = i ? kUpperL : kUpperR, fore = i ? kForeL : kForeR, hand = i ? kHandL : kHandR;
        emit(kMeshBead, kPipeCloth, material(23, 9), pose.rot[kHead], at(kHead, { side * 0.108f, 0.115f, 0.010f }), Float3{ 0.022f, 0.036f, 0.036f } * k, dark, 0.0f, 1.0f, true);
        emit(kMeshBox, kPipeCloth, material(13, 6), pose.rot[kSpine], at(kSpine, { side * 0.090f, 0.34f, -0.112f }), Float3{ 0.035f, 0.26f, 0.020f } * k, extra * 0.7f, 0.0f, 1.0f, true);

        emit(kMeshUpperArm, kPipeCloth, f.material, pose.rot[upper], pose.pos[upper], s, f.shirt, 0.0f, 1.0f, true);
        emit(kMeshForearm, kPipeSkin, material(3, 1), pose.rot[fore], pose.pos[fore], s, f.skin, 0.0f, 1.0f, true);
        emit(kMeshBand, kPipeCloth, material(29, 10), pose.rot[fore], at(fore, { 0.0f, 0.225f, 0.0f }), Float3{ 0.034f, 0.030f, 0.034f } * k, extra, 0.0f, 2.0f, true);
        emit(kMeshHand, kPipeSkin, material(3, 1), pose.rot[hand], pose.pos[hand], s, f.skin, 0.0f, 1.0f, true);
        if (i == 0 || f.secondStick) {
            const Quat   grip = Mul(pose.rot[hand], FromEuler(-0.35f, 0.0f, 0.0f));
            const Float3 palm = at(hand, { 0.0f, 0.06f, 0.0f });
            emit(kMeshBand, kPipeCloth, material(31, 11), grip, palm, Float3{ 0.027f, 0.080f, 0.027f } * k, dark, 0.0f, 1.0f, true);
            emit(kMeshStick, kPipeGlow, f.material, grip, palm, s * 1.25f, glow, bright, 1.0f, false);
        }

        // Leg: the foot follows the ground, the knee comes from the two lengths (inverse kinematics)
        constexpr float kThigh = 0.42f, kShin = 0.40f;
        const Float3 hip = at(kHips, { side * 0.085f, 0.0f, 0.0f });
        const Float3 ankle = root + Rotate(turn, Float3{ side * 0.10f, 0.055f, 0.0f } * k) + Float3{ 0.0f, 0.12f * jump, 0.0f };
        const Float3 toAnkle = ankle - hip, dir = Normalize(toAnkle);
        const float  dist = std::clamp(std::sqrt(Dot(toAnkle, toAnkle)) / k, 0.10f, (kThigh + kShin) * 0.999f);
        const float  along = (kThigh * kThigh - kShin * kShin + dist * dist) / (2.0f * dist);
        const float  out = std::sqrt(std::max(kThigh * kThigh - along * along, 0.0f));
        const Float3 bend = Normalize(forward - dir * Dot(forward, dir));
        const Float3 knee = hip + (dir * along + bend * out) * k;
        auto down = [&](Float3 d) { // turns -Y to the direction d
            const float w = 1.0f - d.y, l = 1.0f / std::sqrt(d.x * d.x + d.z * d.z + w * w);
            return Mul({ -d.z * l, 0.0f, d.x * l, w * l }, turn);
        };
        emit(kMeshThigh, kPipeCloth, material(7, 3), down(Normalize(knee - hip)), hip, s, f.trousers, 0.0f, 2.0f, true);
        emit(kMeshShin, kPipeCloth, material(7, 3), down(Normalize(ankle - knee)), knee, s, f.trousers, 0.0f, 2.0f, true);
        emit(kMeshShoe, kPipeCloth, material(37, 12), turn, ankle, s, extra * 0.5f + dark, 0.0f, 1.0f, true);
    }
}

} // namespace

void CrowdSim::SimulateChunk(uint32_t chunk, float t, const ViewVolume& main, const ViewVolume& shadow) {    Chunk& out = m_chunks[chunk];
    out.objectCount = 0;
    out.keys.clear();
    const std::vector<Float3>& last = m_positions[m_current];
    std::vector<Float3>& next = m_positions[m_current ^ 1u];
    const uint32_t count = (uint32_t)m_fans.size();
    const uint32_t begin = chunk * kFansPerChunk, end = std::min(begin + kFansPerChunk, count);
    const float beat = t * 2.2f;
    for (uint32_t i = begin; i < end; ++i) {
        const Fan& f = m_fans[i];

        // Movement: back to the own place, away from the neighbours, small steps with the music
        Float3 push{ 0.0f, 0.0f, 0.0f };
        const int col = (int)(i % m_columns), row = (int)(i / m_columns);
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int c = col + dx, r = row + dz;
                if ((dx == 0 && dz == 0) || c < 0 || c >= (int)m_columns || r < 0) continue;
                const uint32_t n = (uint32_t)r * m_columns + (uint32_t)c;
                if (n >= count) continue;
                const Float3 d{ last[i].x - last[n].x, 0.0f, last[i].z - last[n].z };
                const float dist = std::sqrt(std::max(Dot(d, d), 1e-4f));
                if (dist < 1.55f) push = push + d * ((1.55f - dist) / dist * 0.35f);
            }
        }
        const float swell = 0.5f + 0.5f * std::sin(t * 0.7f - f.home.z * 0.10f + f.home.x * 0.03f);
        const float energy = Saturate(f.energy * (0.35f + 0.85f * swell));
        const float step = std::sin(beat * kPi * 0.5f + f.phase * 3.0f);
        const Float3 goal = f.home + Float3{ 0.22f * step, 0.0f, 0.12f * std::cos(beat * kPi * 0.5f + f.phase * 5.0f) };
        Float3 p = last[i] + (goal - last[i]) * 0.10f + push;
        p.y = kFloorY;
        next[i] = p;

        const float jump = energy * energy * 0.85f * std::max(0.0f, std::sin(beat * kPi * 2.0f + f.phase));
        const float yaw = std::atan2(p.x, p.z) * 0.8f; // the person looks at the stage (-Z)
        Pose pose;
        const Float3 root{ p.x, p.y + jump, p.z };
        EvaluatePose(beat, f.phase, energy, root, yaw, f.scale, f.bothArms, pose);

        const Float3 glow = StickColor(t, p, f.seed);
        const Float3 own = glow * (0.16f + 0.10f * energy);
        const Float3 s{ f.scale, f.scale, f.scale };
        CrowdDrawCB cb{};
        auto part = [&](uint32_t mesh, uint32_t pipe, uint32_t material, uint32_t joint, Float3 scale, Float3 color, float glowPower, float uvScale, bool cast) {
            SetWorld(cb, pose.rot[joint], scale, pose.pos[joint]);
            cb.color = { color.x, color.y, color.z, glowPower };
            cb.params = { uvScale, own.x, own.y, own.z };
            Emit(out, mesh, pipe, material, cast, cb, main, shadow);
        };
        const float bright = 3.4f + 1.6f * energy;
        if (m_cfg.detailed) {
            BuildDetailedPerson(f, pose, root, yaw, jump, glow, bright,
                [&](uint32_t mesh, uint32_t pipe, uint32_t material, Quat q, Float3 pos, Float3 scale, Float3 color, float glowPower, float uvScale, bool cast) {
                    SetWorld(cb, q, scale, pos);
                    cb.color = { color.x, color.y, color.z, glowPower };
                    cb.params = { uvScale, own.x, own.y, own.z };
                    Emit(out, mesh, pipe, material, cast, cb, main, shadow);
                });
            continue;
        }
        part(kMeshTorso, kPipeCloth, f.material, kSpine, s, f.shirt, 0.0f, 1.0f, true);
        SetWorld(cb, FromEuler(0.0f, yaw, 0.0f), s, root);
        cb.color = { f.trousers.x, f.trousers.y, f.trousers.z, 0.0f };
        cb.params = { 2.0f, own.x * 0.3f, own.y * 0.3f, own.z * 0.3f };
        Emit(out, kMeshLegs, kPipeCloth, (f.material * 7u + 3u) % (kCrowdMaterials - 8), true, cb, main, shadow);
        part(kMeshHead, kPipeSkin, (f.material * 3u + 1u) % (kCrowdMaterials - 8), kHead, s, f.skin, 0.0f, 1.0f, true);
        part(kMeshHair, kPipeCloth, (f.material * 5u + 2u) % (kCrowdMaterials - 8), kHead, s, f.hair, 0.0f, 1.0f, true);
        part(kMeshArm, kPipeSkin, (f.material * 3u + 1u) % (kCrowdMaterials - 8), kUpperR, s, f.skin, 0.0f, 1.0f, true);
        part(kMeshArm, kPipeSkin, (f.material * 3u + 1u) % (kCrowdMaterials - 8), kUpperL, s, f.skin, 0.0f, 1.0f, true);
        // The arm is one mesh, so the light stick follows the upper arm to its end.
        for (uint32_t hand = 0; hand < (f.secondStick ? 2u : 1u); ++hand) {
            const uint32_t upper = hand ? kUpperL : kUpperR;
            pose.pos[kHandR] = pose.pos[upper] + Rotate(pose.rot[upper], Float3{ 0.0f, 0.56f * f.scale, 0.0f });
            pose.rot[kHandR] = Mul(pose.rot[upper], FromEuler(-0.35f, 0.0f, 0.0f));
            part(kMeshStick, kPipeGlow, f.material, kHandR, { s.x * 1.25f, s.y * 1.25f, s.z * 1.25f }, glow, bright, 1.0f, false);
        }
    }
}

void CrowdSim::EmitProps(float t, const ViewVolume& main, const ViewVolume& shadow) {
    Chunk& out = m_chunks.back();
    out.objectCount = 0;
    out.keys.clear();
    for (const Prop& p : m_props) {
        CrowdDrawCB cb{};
        SetWorld(cb, FromEuler(0.0f, p.yaw, 0.0f), p.size, p.center);
        Float3 color = p.color;
        float glow = p.glow;
        if (p.screen && p.glow > 0.0f) {
            const float w = std::sin(t * 2.4f + p.phase);
            const float beat = std::pow(0.5f + 0.5f * std::sin(t * 2.2f * kPi - p.phase * 0.5f), 4.0f);
            if (p.glow == 1.0f) {
                const Float3 cold{ 0.05f, 0.25f, 0.85f }, warm{ 0.95f, 0.10f, 0.50f };
                color = cold * (0.5f - 0.5f * w) + warm * (0.5f + 0.5f * w);
                glow = 0.25f + 0.75f * beat;
            } else {
                glow = p.glow * (0.45f + 0.55f * beat);
            }
        }
        cb.color = { color.x, color.y, color.z, glow };
        cb.params = { 1.0f, 0.0f, 0.0f, 0.0f };
        Emit(out, kMeshBox, (p.glow > 0.0f) ? kPipeGlow : kPipeStage, p.material, p.shadow, cb, main, shadow);
    }
}

const CrowdFrame& CrowdSim::Step(double timeSec, FrameCB& frameCb) {
    const float t = (float)timeSec;

    // Camera crane from the back rows to the stage and back
    const float a = t * 0.42f;
    const Float3 eye{ 30.0f * std::sin(a * 0.9f + 0.4f), 10.5f + 4.0f * std::sin(a * 0.7f + 1.1f), 44.0f + 17.0f * std::cos(a) };
    const Float3 target{ eye.x * 0.12f, 3.2f, 2.0f };
    SetFrameCamera(frameCb, eye, target, 48.0f, m_width, m_height);
    std::memcpy(frameCb.prevViewProj, frameCb.viewProj, sizeof(frameCb.prevViewProj)); // no motion blur, also at the first frame
    const Float3 toStage = target - eye;
    frameCb.postParams0 = { std::sqrt(Dot(toStage, toStage)), 0.02f, 0.0f, 0.35f };
    frameCb.postParams1.x = 0.0f; // no skin scattering: these segments keep the GPU work small

    CrowdViewCB& view = m_frame.view;
    std::memcpy(view.viewProj, frameCb.viewProj, sizeof(view.viewProj));
    view.camPosTime = { eye.x, eye.y, eye.z, t };
    const Float3 sun = Normalize({ 0.38f, 0.80f, -0.46f }); // high above the stage: the shadows point at the audience
    const Float3 focus{ 0.0f, 0.0f, 24.0f };
    Mat4 ortho{};
    ortho.m[0] = 1.0f / 46.0f; ortho.m[5] = 1.0f / 46.0f; ortho.m[10] = 1.0f / 160.0f; ortho.m[15] = 1.0f;
    const Mat4 light = MultiplyMatrix(BuildViewMatrix(focus + sun * 80.0f, focus), ortho);
    std::memcpy(view.lightViewProj, light.m, sizeof(view.lightViewProj));
    view.sunDir = { sun.x, sun.y, sun.z, 0.0012f };
    static constexpr Float3 kStage[4] = { { 1.0f, 0.22f, 0.55f }, { 0.20f, 0.55f, 1.0f }, { 0.55f, 0.25f, 1.0f }, { 1.0f, 0.70f, 0.35f } };
    for (int i = 0; i < 4; ++i) {
        const float s = std::sin(t * 0.9f + (float)i * 1.7f);
        view.lightPos[i] = { -18.0f + 12.0f * (float)i + 5.0f * s, 12.0f + 2.0f * s, (i == 3) ? 2.0f : 8.0f + 9.0f * s, 46.0f };
        view.lightColor[i] = { kStage[i].x, kStage[i].y, kStage[i].z, 1.5f + 0.6f * std::sin(t * 2.2f * kPi * 0.5f + (float)i) };
    }

    const ViewVolume mainVolume(view.viewProj, eye), shadowVolume(view.lightViewProj, focus + sun * 80.0f);
    const uint32_t chunks = (uint32_t)m_chunks.size();
    m_pool->Run(chunks, m_cfg.simThreads, [&](uint32_t c, uint32_t) {
        if (c + 1 == chunks) EmitProps(t, mainVolume, shadowVolume);
        else SimulateChunk(c, t, mainVolume, shadowVolume);
    });
    m_current ^= 1u;

    m_keys.clear();
    for (const Chunk& c : m_chunks) m_keys.insert(m_keys.end(), c.keys.begin(), c.keys.end());
    std::sort(m_keys.begin(), m_keys.end());

    m_draws.resize(m_keys.size());
    m_frame.shadowCount = 0;
    m_frame.triangles = 0;
    uint64_t hash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < m_keys.size(); ++i) {
        const uint64_t k = m_keys[i];
        m_draws[i] = { (uint32_t)k, (uint16_t)((k >> 36) & 0xFFu), (uint8_t)((k >> 32) & 0xFu), (uint8_t)((k >> 52) & 0xFu) };
        m_frame.shadowCount += ((k >> 60) == 0) ? 1u : 0u;
        m_frame.triangles += m_assets.meshes[m_draws[i].mesh].indices.size() / 3;
        hash = (hash ^ k) * 0x100000001b3ull;
    }
    m_frame.objects = m_objects.data();
    m_frame.draws = m_draws.data();
    m_frame.drawCount = (uint32_t)m_draws.size();
    m_frame.hash = hash;
    return m_frame;
}

double CrowdNowMs() {
    static const double scale = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0 / (double)f.QuadPart; }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * scale;
}

} // namespace nagi
