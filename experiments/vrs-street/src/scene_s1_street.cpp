/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "scene_desc.h"
#include "drive_timing.h"
#include "traffic_sim.h"
#include "hedge.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace nagi {

namespace s1_detail {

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

static constexpr float kStreetMeters = 1600.0f;
static constexpr unsigned kLapFrames = StreetTile::lap * StreetTile::ticks;
static_assert(kLapFrames == 2640u && kStreetMeters == StreetTile::lap * 80.f, "Street loop contract");
static constexpr float kStreetStep = kStreetMeters / kLapFrames;
static constexpr float kBend1 = (2.0f * kPi * 3.0f) / kStreetMeters;
static constexpr float kBend2 = (2.0f * kPi * 7.0f) / kStreetMeters;

static inline float RoadCenterX(float z) {
    return 16.0f * std::sin(z * kBend1) + 4.5f * std::sin(z * kBend2);
}

static inline float RoadSlope(float z) {
    return 16.0f * kBend1 * std::cos(z * kBend1) + 4.5f * kBend2 * std::cos(z * kBend2);
}

static inline float RoadYaw(float z) {
    return -std::atan(RoadSlope(z));
}

static inline Float3 RoadPos(float z, float lat, float y = 0.0f) {
    return { RoadCenterX(z) + lat, y, z };
}

static inline Float3 RotateYLocal(Float3 p, float yaw) {
    float c = std::cos(yaw), s = std::sin(yaw);
    return { p.x * c - p.z * s, p.y, p.x * s + p.z * c };
}

static constexpr float kHeroCarZ        = -2.20f;
static constexpr float kHeroCarLat      =  3.35f;
static constexpr float kHeroCarDriftYaw =  0.075f;

static inline Float3 GetHeroCarWorldPos() {
    return RoadPos(kHeroCarZ, kHeroCarLat, 0.0f);
}

static inline float GetHeroCarYaw() {
    return RoadYaw(kHeroCarZ) + kHeroCarDriftYaw;
}

struct TrafficSpec { float z, lat; bool oncoming; Float3 paint; };
static constexpr TrafficSpec kTraffic[] = {
    {  -24.0f,  7.05f, false, { 0.05f, 0.06f, 0.10f } },
    {  -44.0f,  3.15f, false, { 0.12f, 0.03f, 0.06f } },
    {  -66.0f,  7.10f, false, { 0.04f, 0.08f, 0.12f } },
    {  -92.0f,  3.20f, false, { 0.08f, 0.08f, 0.10f } },
    { -128.0f,  6.85f, false, { 0.05f, 0.07f, 0.11f } },
    { -166.0f,  3.15f, false, { 0.10f, 0.05f, 0.08f } },
    {  -14.5f, -3.35f, true,  { 0.07f, 0.08f, 0.12f } },
    {  -23.5f, -6.95f, true,  { 0.11f, 0.11f, 0.14f } },
    {  -38.0f, -3.20f, true,  { 0.10f, 0.10f, 0.13f } },
    {  -54.0f, -7.05f, true,  { 0.04f, 0.07f, 0.11f } },
    {  -74.0f, -3.35f, true,  { 0.09f, 0.06f, 0.08f } },
    { -104.0f, -6.95f, true,  { 0.06f, 0.08f, 0.11f } },
    { -136.0f, -3.25f, true,  { 0.08f, 0.08f, 0.10f } },
    { -170.0f, -7.00f, true,  { 0.05f, 0.07f, 0.10f } },
};

static float StreetZ(float z, float travel, float span) {
    const float v = z + travel;
    return v - span * std::floor((v + span - 16.0f) / span);
}

static Float3 DrivePos(float distance, float z, float lateral, float y) {
    return { RoadCenterX(z - distance) + lateral, y, z };
}

struct DriveView { Float3 eye, target; };

#include "chase_camera.inl"

static DriveView DriveCamera(float distance) {
    const float z = kHeroCarZ - distance;
    const Float3 anchor = DrivePos(distance, kHeroCarZ, kHeroCarLat, 0.f);
    const float yaw = RoadYaw(z);
    const Float3 eye = Add3(anchor, RotateYLocal({ 2.54f, 1.24f, 7.15f }, yaw));
    const float bend = RoadCenterX(z - 44.f) - RoadCenterX(z) + 44.f * RoadSlope(z);
    const Float3 aim = RotateYLocal({ -3.55f + 0.12f * bend, 3.91f, -51.f }, yaw);
    return { eye, Add3(eye, aim) };
}

static float TrafficZ(float z, float lateral, float distance) {
    float speed = lateral < 0.f ? 1.875f : lateral > 5.f ? 0.125f : 0.f;
    return StreetZ(z, distance * speed, 200.f);
}

struct CarPose { Float3 p; float yaw; };
static CarPose Pose(unsigned car, float d) {
    if (!car) return { DrivePos(d, kHeroCarZ, kHeroCarLat, 0), RoadYaw(kHeroCarZ - d) + kHeroCarDriftYaw };
    const auto& spec = kTraffic[car - 1];
    const float z = TrafficZ(spec.z, spec.lat, d);
    return { DrivePos(d, z, spec.lat, 0), RoadYaw(z - d) + (spec.oncoming ? kPi : 0.f) };
}

static inline nagi::vehicle::WheelLayout WheelLayoutFromSpec(traffic::Model model) {
    const auto& sp = traffic::GetVehicleSpec(model);
    return { (float)sp.halfTrack, (float)sp.wheelRadius, (float)sp.wheelbase, 0.26f };
}

struct Spring {
    float offset = 0.0f;
    float rate = 0.0f;
    void Step(const traffic::Vehicle& car) {
        const float acceleration = (car.current.speed - car.previous.speed) * 120.f;
        rate += (acceleration - 3.6f * rate - 3.24f * offset) / 120.f;
        offset += rate / 120.f;
    }
};

struct LagTrack {
    static constexpr int ticks = 15 * 120;
    float samples[ticks + 1]{};

    template <class VehicleAtTick>
    void Build(VehicleAtTick vehicleAt) {
        Spring spring{};
        for (int i = 1; i <= ticks; ++i) {
            spring.Step(vehicleAt(i));
            samples[i] = spring.offset;
        }
    }

    float At(double seconds) const {
        const double tick = std::clamp(seconds * 120.0, 0.0, (double)ticks);
        const int i = (int)tick;
        if (i == ticks) return samples[i];
        return samples[i] + (float)(tick - i) * (samples[i + 1] - samples[i]);
    }
};

struct DriveShot {
    traffic::Vehicle hero{};
    float origin = 0.0f;
    float lag = 0.0f;
    float previousLag = 0.0f;
    uint32_t RoadStep() const { return (uint32_t)(origin * StreetTile::ticks / 80.0f); }
};

struct DrivePlayback {
    traffic::TrafficSim sim;
    LagTrack track{};
    std::vector<traffic::Vehicle> cars;
    DriveShot shot{};

    explicit DrivePlayback(const traffic::Config& cfg) : sim(cfg) {
        cars.reserve(sim.Vehicles().size());
        track.Build([&](int) { sim.Step(); return sim.Hero(); });
        sim.Reset();
    }

    bool Sample(double time, std::string& error) {
        sim.SampleAt(time, cars);
        auto hero = std::find_if(cars.begin(), cars.end(),
                                 [](const auto& v) { return v.id == traffic::kHeroId; });
        if (hero == cars.end()) {
            error = "Traffic has no hero vehicle.";
            return false;
        }
        shot = {
            *hero,
            std::max(0.0f, -2.20f - hero->current.z),
            track.At(time),
            track.At(time - traffic::kFixedDt)
        };
        return true;
    }
};

struct S1State {
    std::unique_ptr<DrivePlayback> playback;
    StreetStream                   stream;
    bool                           useSimulatedTraffic = false;
};

static void DestroyS1State(void* ptr) {
    delete static_cast<S1State*>(ptr);
}

static const StreetTime* EffectiveStreetTime(const BenchConfig& cfg) {
    if (cfg.streetTimeExplicit && cfg.streetTime) return cfg.streetTime;
    // Legacy single-segment drive preserves night default; unified suite runs daylight S1.
    return (cfg.mode == BenchMode::Single) ? &kStreetTimes[0] : &kStreetTimes[1];
}

static bool PackTrafficMotionPairs(const std::vector<traffic::Vehicle>& cars, float origin,
                                   std::vector<nagi::vehicle::MotionPair>& outPairs,
                                   FrameCB& frame, std::string& outError) {
    if (cars.size() > kMaxMotionVehicles) {
        outError = "Traffic exceeds MotionPair buffer limit of " + std::to_string(kMaxMotionVehicles) +
                   " vehicles (got " + std::to_string(cars.size()) + ").";
        return false;
    }
    uint32_t heroes = 0;
    for (const auto& car : cars) heroes += (car.id == traffic::kHeroId) ? 1u : 0u;
    if (heroes != 1u) {
        outError = "Traffic needs exactly one hero vehicle.";
        return false;
    }

    outPairs.clear();
    outPairs.resize(cars.size());
    uint32_t nextBg = 1u;
    for (const auto& car : cars) {
        const bool isHero = (car.id == traffic::kHeroId);
        const uint32_t slot = isHero ? 0u : nextBg++;
        const nagi::vehicle::WheelLayout layout = WheelLayoutFromSpec(car.model);
        outPairs[slot] = {
            nagi::vehicle::PackBody(layout, car.current, origin),
            nagi::vehicle::PackBody(layout, car.previous, origin)
        };
        if (isHero) {
            frame.stageCenter = { car.current.x, car.current.y, car.current.z + origin, car.current.yaw };
        }
    }
    frame.motionParams = { (float)outPairs.size(), 0.0f, 1.0f, 0.0f };
    return true;
}

static void PackLegacyNightMotionPairs(float distance,
                                       std::vector<nagi::vehicle::MotionPair>& outPairs,
                                       FrameCB& frame) {
    const uint32_t count = 1u + (uint32_t)std::size(kTraffic);
    outPairs.clear();
    outPairs.resize(count);
    const nagi::vehicle::WheelLayout gtLayout = WheelLayoutFromSpec(traffic::Model::GT);
    const nagi::vehicle::WheelLayout sedanLayout = WheelLayoutFromSpec(traffic::Model::Sedan);

    for (uint32_t j = 0; j < count; ++j) {
        const CarPose now = Pose(j, distance);
        const CarPose prev = Pose(j, distance - kStreetStep);
        const bool wrapped = std::fabs(now.p.z - prev.p.z) > 100.0f;

        traffic::Pose curPose{};
        curPose.x = now.p.x;
        curPose.y = now.p.y;
        curPose.z = now.p.z;
        curPose.yaw = now.yaw;

        traffic::Pose prevPose{};
        if (wrapped) {
            prevPose = curPose;
        } else {
            prevPose.x = prev.p.x;
            prevPose.y = prev.p.y;
            prevPose.z = prev.p.z + kStreetStep;
            prevPose.yaw = prev.yaw;
        }

        const auto& layout = (j == 0u) ? gtLayout : sedanLayout;
        outPairs[j] = {
            nagi::vehicle::PackBody(layout, curPose, 0.0f),
            nagi::vehicle::PackBody(layout, prevPose, 0.0f)
        };
    }
    frame.motionParams = { (float)outPairs.size(), 0.0f, 0.0f, 0.0f };
}

static void AppendQuadFlat(std::vector<Vertex>& verts, std::vector<uint32_t>& idx, int32_t vBase,
                           Float3 p00, Float3 p10, Float3 p11, Float3 p01,
                           Float2 uv00, Float2 uv10, Float2 uv11, Float2 uv01) {
    Float3 n = Norm3(Cross3(Sub3(p10, p00), Sub3(p11, p00)));
    uint32_t base = (uint32_t)((int32_t)verts.size() - vBase);
    verts.push_back({ p00, n, uv00 });
    verts.push_back({ p10, n, uv10 });
    verts.push_back({ p11, n, uv11 });
    verts.push_back({ p01, n, uv01 });
    idx.push_back(base + 0); idx.push_back(base + 1); idx.push_back(base + 2);
    idx.push_back(base + 0); idx.push_back(base + 2); idx.push_back(base + 3);
}

static void AppendSweptTube(std::vector<Vertex>& verts, std::vector<uint32_t>& idx, int32_t vBase,
                            const std::vector<Float3>& pts, const std::vector<float>& radii,
                            uint32_t sides, float uvMatV) {
    if (pts.size() < 2 || radii.size() != pts.size()) return;
    uint32_t base = (uint32_t)((int32_t)verts.size() - vBase);
    const size_t nPts = pts.size();
    const uint32_t stride = sides + 1;

    Float3 previous{}, sideA{};
    for (size_t i = 0; i < nPts; ++i) {
        Float3 tang;
        if (i == 0) tang = Norm3(Sub3(pts[1], pts[0]));
        else if (i + 1 == nPts) tang = Norm3(Sub3(pts[i], pts[i - 1]));
        else tang = Norm3(Sub3(pts[i + 1], pts[i - 1]));

        if (i == 0) {
            const Float3 up = std::fabs(tang.y) < 0.92f ? Float3{ 0, 1, 0 } : Float3{ 1, 0, 0 };
            sideA = Norm3(Cross3(up, tang));
        } else {
            const float denom = 1.0f + Dot3(previous, tang);
            if (denom > 1e-5f) {
                sideA = Sub3(sideA, Mul3(Add3(previous, tang), Dot3(sideA, tang) / denom));
            }
            sideA = Norm3(Sub3(sideA, Mul3(tang, Dot3(sideA, tang))));
        }
        previous = tang;
        const Float3 sideB = Cross3(tang, sideA);
        float r = radii[i];
        float uAlong = (float)i / (float)(nPts - 1);

        for (uint32_t j = 0; j <= sides; ++j) {
            float ang = (float)j / (float)sides * 2.0f * kPi;
            float ca = std::cos(ang), sa = std::sin(ang);
            Float3 n = Norm3(Add3(Mul3(sideA, ca), Mul3(sideB, sa)));
            Float3 p = Add3(pts[i], Mul3(n, r));
            verts.push_back({ p, n, { uAlong, uvMatV } });
        }
    }

    for (size_t i = 0; i + 1 < nPts; ++i) {
        for (uint32_t j = 0; j < sides; ++j) {
            uint32_t a = base + (uint32_t)i * stride + j;
            uint32_t b = a + 1;
            uint32_t c = a + stride;
            uint32_t d = c + 1;
            idx.push_back(a); idx.push_back(b); idx.push_back(d);
            idx.push_back(a); idx.push_back(d); idx.push_back(c);
        }
    }
}

static void AppendChamferedPrism(std::vector<Vertex>& verts, std::vector<uint32_t>& idx, int32_t vBase,
                                 Float3 centerXZ, float y0, float y1, float hx, float hz, float bevel,
                                 float uvY0, float uvY1, float roofTiltZ = 0.0f) {
    float b = std::min(bevel, std::min(hx, hz) * 0.42f);
    const Float2 ring[8] = {
        {  hx - b,  hz     },
        {  hx,      hz - b },
        {  hx,     -hz + b },
        {  hx - b, -hz     },
        { -hx + b, -hz     },
        { -hx,     -hz + b },
        { -hx,      hz - b },
        { -hx + b,  hz     },
    };
    float perim = 0.0f;
    float uCum[9];
    uCum[0] = 0.0f;
    for (int i = 0; i < 8; ++i) {
        Float2 a = ring[i], c = ring[(i + 1) & 7];
        float dx = c.x - a.x, dz = c.y - a.y;
        perim += std::sqrt(dx * dx + dz * dz);
        uCum[i + 1] = perim;
    }

    for (int i = 0; i < 8; ++i) {
        Float2 a = ring[i];
        Float2 c = ring[(i + 1) & 7];
        float u0 = uCum[i] / std::max(perim, 1e-4f);
        float u1 = uCum[i + 1] / std::max(perim, 1e-4f);
        bool isChamfer = ((i & 1) == 0);
        float yTopA = y1 + (a.y / std::max(hz, 0.1f)) * roofTiltZ;
        float yTopC = y1 + (c.y / std::max(hz, 0.1f)) * roofTiltZ;
        Float3 p00{ centerXZ.x + a.x, y0,    centerXZ.z + a.y };
        Float3 p10{ centerXZ.x + c.x, y0,    centerXZ.z + c.y };
        Float3 p11{ centerXZ.x + c.x, yTopC, centerXZ.z + c.y };
        Float3 p01{ centerXZ.x + a.x, yTopA, centerXZ.z + a.y };
        float sU0 = isChamfer ? (2.0f + u0) : u0;
        float sU1 = isChamfer ? (2.0f + u1) : u1;
        AppendQuadFlat(verts, idx, vBase, p00, p10, p11, p01,
                       { sU0, uvY0 }, { sU1, uvY0 }, { sU1, uvY1 }, { sU0, uvY1 });
    }

    Float3 capCenter{ centerXZ.x, y1, centerXZ.z };
    Float3 capN = Norm3({ 0.0f, 1.0f, -roofTiltZ / std::max(hz, 0.1f) });
    uint32_t cIdx = (uint32_t)((int32_t)verts.size() - vBase);
    verts.push_back({ capCenter, capN, { 4.5f, uvY1 } });
    for (int i = 0; i < 8; ++i) {
        Float2 a = ring[i];
        float yTopA = y1 + (a.y / std::max(hz, 0.1f)) * roofTiltZ;
        verts.push_back({ { centerXZ.x + a.x, yTopA, centerXZ.z + a.y }, capN, { 4.5f, uvY1 } });
    }
    for (int i = 0; i < 8; ++i) {
        uint32_t i0 = cIdx + 1 + (uint32_t)i;
        uint32_t i1 = cIdx + 1 + (uint32_t)((i + 1) & 7);
        idx.push_back(cIdx); idx.push_back(i0); idx.push_back(i1);
    }
}

static MeshSlice BuildHighwayAndBayFloor(SceneGeometry& g, uint32_t zSegs) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    const float kLats[] = {
        -125.0f, -75.0f, -42.0f, -24.0f, -15.0f, -11.8f, -10.8f,
        -9.6f, -8.2f, -6.8f, -5.4f, -4.0f, -2.6f, -1.2f, 0.0f,
         1.2f,  2.6f,  4.0f,  5.4f,  6.8f,  8.2f,  9.6f,
        10.8f, 11.8f, 13.5f, 18.0f, 26.0f, 38.0f, 54.0f, 76.0f, 108.0f, 152.0f, 215.0f, 300.0f
    };
    const uint32_t xCount = (uint32_t)(sizeof(kLats) / sizeof(kLats[0]));
    const float zNear = 28.0f;
    const float zFar  = -340.0f;

    for (uint32_t iz = 0; iz <= zSegs; ++iz) {
        float vz = (float)iz / (float)zSegs;
        float z = zNear + (zFar - zNear) * vz;
        float cx = RoadCenterX(z);
        for (uint32_t ix = 0; ix < xCount; ++ix) {
            float lat = kLats[ix];
            g.vertices.push_back({ { cx + lat, 0.0f, z }, { 0.0f, 1.0f, 0.0f }, { lat, z } });
        }
    }

    for (uint32_t iz = 0; iz < zSegs; ++iz) {
        for (uint32_t ix = 0; ix + 1 < xCount; ++ix) {
            uint32_t i0 = iz * xCount + ix;
            uint32_t i1 = i0 + 1;
            uint32_t i2 = i0 + xCount;
            uint32_t i3 = i2 + 1;
            g.indices.push_back(i0); g.indices.push_back(i1); g.indices.push_back(i3);
            g.indices.push_back(i0); g.indices.push_back(i3); g.indices.push_back(i2);
        }
    }

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 0;
    return s;
}

static MeshSlice BuildHighwayBarriers(SceneGeometry& g, uint32_t zSegs) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    const float zNear = 24.0f;
    const float zFar  = -285.0f;

    auto extrudeProfile = [&](const Float2* prof, uint32_t pCount, float latCenter, float matTagU) {
        for (uint32_t iz = 0; iz < zSegs; ++iz) {
            float z0 = zNear + (zFar - zNear) * ((float)iz / (float)zSegs);
            float z1 = zNear + (zFar - zNear) * ((float)(iz + 1) / (float)zSegs);
            float cx0 = RoadCenterX(z0) + latCenter;
            float cx1 = RoadCenterX(z1) + latCenter;
            for (uint32_t p = 0; p + 1 < pCount; ++p) {
                Float3 a0{ cx0 + prof[p].x,     prof[p].y,     z0 };
                Float3 b0{ cx0 + prof[p + 1].x, prof[p + 1].y, z0 };
                Float3 b1{ cx1 + prof[p + 1].x, prof[p + 1].y, z1 };
                Float3 a1{ cx1 + prof[p].x,     prof[p].y,     z1 };
                float v0 = (float)p / (float)(pCount - 1);
                float v1 = (float)(p + 1) / (float)(pCount - 1);
                AppendQuadFlat(g.vertices, g.indices, s.vertexOffset,
                               a0, b0, b1, a1,
                               { matTagU, v0 }, { matTagU, v1 }, { matTagU, v1 }, { matTagU, v0 });
            }
        }
    };

    const Float2 kMedianProf[] = {
        { -0.58f, 0.00f }, { -0.50f, 0.22f }, { -0.26f, 0.44f }, { -0.22f, 0.62f },
        { -0.20f, 0.72f }, { -0.18f, 0.84f }, {  0.18f, 0.84f }, {  0.20f, 0.72f },
        {  0.22f, 0.62f }, {  0.26f, 0.44f }, {  0.50f, 0.22f }, {  0.58f, 0.00f }
    };
    extrudeProfile(kMedianProf, (uint32_t)(sizeof(kMedianProf) / sizeof(kMedianProf[0])), 0.0f, 0.15f);

    const Float2 kSeaWallProf[] = {
        { -0.38f, 0.00f }, { -0.30f, 0.26f }, { -0.20f, 0.66f }, { -0.16f, 0.78f },
        {  0.24f, 0.78f }, {  0.34f, 0.64f }, {  0.66f, 0.42f }, {  0.88f, 0.00f }
    };
    extrudeProfile(kSeaWallProf, (uint32_t)(sizeof(kSeaWallProf) / sizeof(kSeaWallProf[0])), 10.95f, 0.48f);

    const Float2 kRailProf[] = {
        { -0.10f, 0.90f }, { -0.11f, 1.02f }, {  0.11f, 1.02f }, {  0.10f, 0.90f }, { -0.10f, 0.90f }
    };
    extrudeProfile(kRailProf, (uint32_t)(sizeof(kRailProf) / sizeof(kRailProf[0])), 10.88f, 0.82f);

    const Float2 kLandWallProf[] = {
        { -0.62f, 0.00f }, { -0.44f, 0.94f }, {  0.18f, 0.94f }, {  0.24f, 0.68f },
        {  0.30f, 0.42f }, {  0.46f, 0.20f }, {  0.54f, 0.00f }
    };
    extrudeProfile(kLandWallProf, (uint32_t)(sizeof(kLandWallProf) / sizeof(kLandWallProf[0])), -10.95f, 0.65f);

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 2;
    return s;
}

static MeshSlice BuildSkyscraperArchetype(SceneGeometry& g, uint32_t style) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    if (style == 0) {
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, 0.0f }, 0.00f, 0.30f, 0.50f, 0.50f, 0.09f, 0.00f, 0.30f);
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, 0.0f }, 0.30f, 0.74f, 0.41f, 0.41f, 0.08f, 0.30f, 0.74f);
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, 0.0f }, 0.74f, 0.90f, 0.30f, 0.30f, 0.07f, 0.74f, 0.90f);
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, 0.0f }, 0.90f, 0.96f, 0.16f, 0.16f, 0.04f, 0.90f, 0.96f);
        std::vector<Float3> spire = { { 0.0f, 0.95f, 0.0f }, { 0.0f, 1.14f, 0.0f } };
        std::vector<float>  sRad  = { 0.028f, 0.004f };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, spire, sRad, 8, 0.99f);
    } else if (style == 1) {
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, 0.0f }, 0.00f, 0.88f, 0.43f, 0.45f, 0.10f, 0.00f, 0.88f, 0.12f);
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { -0.43f, 0.0f, 0.0f }, 0.00f, 0.78f, 0.10f, 0.29f, 0.03f, 0.00f, 0.78f);
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, {  0.43f, 0.0f, 0.0f }, 0.00f, 0.84f, 0.10f, 0.29f, 0.03f, 0.00f, 0.84f);
    } else {
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, 0.0f }, 0.00f, 0.22f, 0.55f, 0.45f, 0.08f, 0.00f, 0.22f);
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { -0.14f, 0.0f, 0.0f }, 0.22f, 0.92f, 0.33f, 0.37f, 0.07f, 0.22f, 0.92f);
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, {  0.24f, 0.0f, 0.06f }, 0.22f, 0.68f, 0.23f, 0.29f, 0.05f, 0.22f, 0.68f);
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { -0.14f, 0.0f, 0.0f }, 0.92f, 0.98f, 0.22f, 0.24f, 0.05f, 0.92f, 0.98f);
    }

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 1;
    return s;
}

static constexpr float kTrimGap = 0.010f;
static MeshSlice BuildOverheadHighwayArch(SceneGeometry& g, uint32_t segs = 34) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    std::vector<Float3> archCenter(segs + 1);
    std::vector<float>  archThick(segs + 1);
    for (uint32_t i = 0; i <= segs; ++i) {
        float u = (float)i / (float)segs;
        float sgn = -std::cos(kPi * u);
        float a = std::fabs(sgn);
        float x = sgn * 11.45f;
        float y = 8.45f * std::pow(std::max(0.0f, 1.0f - std::pow(a, 3.2f)), 0.42f);
        archCenter[i] = { x, y, 0.0f };
        archThick[i]  = 0.46f + 0.20f * std::pow(a, 2.0f);
    }

    AppendSweptTube(g.vertices, g.indices, s.vertexOffset, archCenter, archThick, 8, 0.25f);

    std::vector<Float3> rib2(segs + 1);
    std::vector<float>  rad2(segs + 1);
    for (uint32_t i = 0; i <= segs; ++i) {
        rib2[i] = { archCenter[i].x, archCenter[i].y + 0.14f, -1.00f };
        rad2[i] = archThick[i] * 0.52f;
    }
    AppendSweptTube(g.vertices, g.indices, s.vertexOffset, rib2, rad2, 6, 0.25f);

    std::vector<Float3> ledPts(segs + 1);
    std::vector<float>  ledRad(segs + 1);
    for (uint32_t i = 0; i <= segs; ++i) {
        ledRad[i] = 0.105f;
        ledPts[i] = archCenter[i];
        // Use the entire arch envelope, including the feet at z = 0.65.
        ledPts[i].z = 0.66f + ledRad[i] + kTrimGap;
    }
    AppendSweptTube(g.vertices, g.indices, s.vertexOffset, ledPts, ledRad, 8, 0.92f);

    AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { -11.45f, 0.0f, -0.45f }, 0.0f, 2.1f, 0.80f, 1.10f, 0.16f, 0.10f, 0.20f);
    AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, {  11.45f, 0.0f, -0.45f }, 0.0f, 2.1f, 0.80f, 1.10f, 0.16f, 0.10f, 0.20f);

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 3;
    return s;
}

static MeshSlice BuildExpresswayGantry(SceneGeometry& g) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { -11.2f, 0.0f, 0.0f }, 0.0f, 8.2f, 0.30f, 0.34f, 0.06f, 0.15f, 0.25f);
    AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, {  11.2f, 0.0f, 0.0f }, 0.0f, 8.2f, 0.30f, 0.34f, 0.06f, 0.15f, 0.25f);
    std::vector<Float3> topChord = { { -11.3f, 7.9f, 0.0f }, { 11.3f, 7.9f, 0.0f } };
    std::vector<Float3> botChord = { { -11.3f, 6.8f, 0.0f }, { 11.3f, 6.8f, 0.0f } };
    std::vector<float>  cRad = { 0.16f, 0.16f };
    AppendSweptTube(g.vertices, g.indices, s.vertexOffset, topChord, cRad, 6, 0.22f);
    AppendSweptTube(g.vertices, g.indices, s.vertexOffset, botChord, cRad, 6, 0.22f);

    for (int k = -5; k < 5; ++k) {
        float x0 = (float)k * 2.1f;
        float x1 = (float)(k + 1) * 2.1f;
        std::vector<Float3> diag = { { x0, (k & 1) ? 6.8f : 7.9f, 0.0f }, { x1, (k & 1) ? 7.9f : 6.8f, 0.0f } };
        std::vector<float>  dRad = { 0.075f, 0.075f };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, diag, dRad, 5, 0.22f);
    }

    auto addSignPanel = [&](float cx, float halfW) {
        const float back = cRad.front() + kTrimGap;
        constexpr float depth = 0.03f;
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { cx, 0.0f, back + depth }, 6.18f, 8.18f, halfW + 0.10f, depth, 0.01f, 0.15f, 0.22f);
        const float zF = back + 2.f * depth + kTrimGap;
        AppendQuadFlat(g.vertices, g.indices, s.vertexOffset,
                       { cx - halfW, 6.30f, zF }, { cx + halfW, 6.30f, zF },
                       { cx + halfW, 8.06f, zF }, { cx - halfW, 8.06f, zF },
                       { 0.0f, 0.56f }, { 1.0f, 0.56f }, { 1.0f, 0.74f }, { 0.0f, 0.74f });
        std::vector<Float3> bar = { { cx - halfW, 8.26f, 0.28f }, { cx + halfW, 8.26f, 0.28f } };
        std::vector<float>  bR  = { 0.045f, 0.045f };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, bar, bR, 6, 0.94f);
    };
    addSignPanel( 5.0f, 2.75f);
    addSignPanel(-5.0f, 2.55f);

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 3;
    return s;
}

static MeshSlice BuildMedianStreetlight(SceneGeometry& g) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    std::vector<Float3> mast = {
        { 0.0f, 0.78f, 0.0f }, { 0.0f, 3.2f, 0.0f }, { 0.0f, 5.4f, 0.0f }, { 0.0f, 6.45f, 0.0f }
    };
    std::vector<float> mastR = { 0.10f, 0.088f, 0.075f, 0.060f };
    AppendSweptTube(g.vertices, g.indices, s.vertexOffset, mast, mastR, 8, 0.22f);

    for (int side = -1; side <= 1; side += 2) {
        float sx = (float)side;
        std::vector<Float3> arm;
        std::vector<float>  armR;
        const uint32_t segs = 10;
        for (uint32_t i = 0; i <= segs; ++i) {
            float u = (float)i / (float)segs;
            float ax = sx * (0.05f + 2.85f * u);
            float ay = 6.30f + 0.95f * std::sin(u * kPi * 0.72f);
            arm.push_back({ ax, ay, 0.0f });
            armR.push_back(0.058f * (1.0f - 0.35f * u));
        }
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, arm, armR, 7, 0.22f);

        Float3 tip = arm.back();
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset,
                             { tip.x + sx * 0.22f, 0.0f, 0.0f }, tip.y - 0.05f, tip.y + 0.11f,
                             0.40f, 0.18f, 0.05f, 0.18f, 0.25f);
        float lx = tip.x + sx * 0.22f;
        float ly = tip.y - 0.06f;
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset,
                             { lx, 0.0f, 0.0f }, ly - 0.05f, ly + 0.02f,
                             0.34f, 0.14f, 0.03f, 0.95f, 0.98f);
    }

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 3;
    return s;
}

struct CoupeSection {
    float wBelt, wSill, wRoof;
    float yBot, yBelt, yDeck, yRoof;
    float hasCabin;
};

static CoupeSection EvalHeroCoupeProfile(float z) {
    CoupeSection s{};
    float noseT = std::clamp((-z - 1.50f) / 0.80f, 0.0f, 1.0f);
    float tailT = std::clamp(( z - 1.72f) / 0.58f, 0.0f, 1.0f);

    float frontFlare = 0.115f * std::exp(-std::pow((z + 1.36f) / 0.44f, 2.0f));
    float waistPinch = 0.072f * std::exp(-std::pow((z - 0.02f) / 0.62f, 2.0f));
    float rearFlare  = 0.165f * std::exp(-std::pow((z - 1.36f) / 0.52f, 2.0f));

    s.wBelt = 0.92f + frontFlare - waistPinch + rearFlare
            - 0.28f * noseT * noseT
            - 0.11f * tailT * tailT;
    s.wSill = s.wBelt * (0.93f - 0.04f * rearFlare) - 0.05f * noseT;
    s.yBot  = 0.15f + 0.055f * tailT * tailT + 0.02f * noseT * noseT;

    float hoodDrop = 0.34f * std::pow(std::clamp((-z - 0.85f) / 1.45f, 0.0f, 1.0f), 1.35f);
    float rearRise = 0.11f * std::clamp((z + 0.40f) / 2.20f, 0.0f, 1.0f);
    float fenderArchBump = 0.050f * std::exp(-std::pow((z + 1.36f) / 0.38f, 2.0f))
                         + 0.062f * std::exp(-std::pow((z - 1.36f) / 0.46f, 2.0f));
    s.yBelt = 0.77f - hoodDrop + rearRise + fenderArchBump - 0.03f * tailT;
    s.yDeck = s.yBelt + 0.045f - 0.065f * noseT * noseT;

    float cabStart = -0.92f, cabPeak = 0.06f, cabEnd = 1.92f;
    if (z > cabStart && z < cabEnd) {
        float c;
        if (z < cabPeak) {
            float u = (z - cabStart) / (cabPeak - cabStart);
            c = std::pow(std::sin(u * kPi * 0.5f), 0.82f);
        } else {
            float u = (z - cabPeak) / (cabEnd - cabPeak);
            c = std::pow(std::max(0.0f, std::cos(u * kPi * 0.5f)), 0.78f);
        }
        s.hasCabin = c;
        s.yRoof = s.yDeck + 0.415f * c;
        s.wRoof = 0.61f * (1.0f - 0.15f * std::pow(std::fabs((z - 0.10f) / 1.85f), 1.6f));
    } else {
        s.hasCabin = 0.0f;
        s.yRoof = s.yDeck;
        s.wRoof = s.wBelt * 0.55f;
    }
    return s;
}

static inline float WheelArchTuck(float z, float y) {
    auto innerFactor = [&](float axZ, float rad) -> float {
        float dz = z - axZ;
        float dy = y - 0.345f;
        float r = std::sqrt(dz * dz + dy * dy);
        float t = std::clamp((rad - r) / 0.14f, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    return std::max(innerFactor(-1.36f, 0.365f), innerFactor(1.36f, 0.375f));
}

static inline float WheelArchLipFlare(float z, float y) {
    auto lip = [&](float axZ, float rad) -> float {
        float dz = z - axZ;
        float dy = y - 0.345f;
        float r = std::sqrt(dz * dz + dy * dy);
        float ring = std::exp(-std::pow((r - rad) / 0.095f, 2.0f));
        float upper = std::clamp((dy + 0.12f) / 0.25f, 0.0f, 1.0f);
        return ring * upper;
    };
    return std::max(lip(-1.36f, 0.435f), lip(1.36f, 0.445f));
}

static constexpr uint32_t kBumperColumns = 64;
static constexpr uint32_t kBumperRows = 10;
static void AppendRearBumper(SceneGeometry& g, int32_t base) {
    constexpr float halfWidth = 0.86f;
    constexpr float halfHeight = 0.16f;
    constexpr uint32_t pitch = kBumperColumns + 1;
    const uint32_t first = uint32_t(g.vertices.size() - base);
    for (uint32_t j = 0; j <= kBumperRows; ++j) {
        const float v = float(j) * (2.f / kBumperRows) - 1.f;
        for (uint32_t i = 0; i <= kBumperColumns; ++i) {
            const float u = float(i) * (2.f / kBumperColumns) - 1.f;
            const float u2 = u * u, u4 = u2 * u2, u8 = u4 * u4;
            const float z = 2.275f - 0.038f * u2 - 0.105f * u8 * u4 - 0.012f * v * v;
            const float slopeX = (0.076f * u + 1.26f * u8 * u2 * u) / halfWidth;
            const float slopeY = 0.024f * v / halfHeight;
            const Float3 normal = Norm3({ slopeX, slopeY, 1.f });
            g.vertices.push_back({ { halfWidth * u, 0.50f + halfHeight * v, z }, normal,
                                   { 0.5f * (u + 1.f), 0.20f } });
            if (i == 0 || j == 0) continue;
            const uint32_t d = first + j * pitch + i;
            const uint32_t a = d - pitch - 1;
            g.indices.insert(g.indices.end(), { a, a + 1, d, a, d, d - 1 });
        }
    }
}

#include "coupe_trim.inl"
#include "vehicle.inl"

static MeshSlice BuildHeroCoupeBody(SceneGeometry& g, bool carFinish = true) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    const uint32_t zSegs = 72;
    const uint32_t pSegs = 44;

    auto evalRingPt = [&](float z, float v, float& outMatV) -> Float3 {
        CoupeSection cs = EvalHeroCoupeProfile(z);
        float side = (v <= 0.5f) ? 1.0f : -1.0f;
        float t = (v <= 0.5f) ? (v * 2.0f) : ((1.0f - v) * 2.0f);

        float x = 0.0f, y = cs.yBot;
        outMatV = 0.20f;

        if (t < 0.16f) {
            float u = t / 0.16f;
            x = cs.wSill * u;
            y = cs.yBot;
            outMatV = 0.48f;
        } else if (t < 0.24f) {
            float u = (t - 0.16f) / 0.08f;
            x = cs.wSill + (cs.wBelt - cs.wSill) * 0.45f * u;
            y = cs.yBot + 0.11f * u;
            outMatV = 0.48f;
        } else if (t < 0.56f) {
            float u = (t - 0.24f) / 0.32f;
            float bulge = std::sin(u * kPi) * 0.052f;
            float doorZone = std::exp(-std::pow((z - 0.08f) / 0.52f, 2.0f));
            float scoop = doorZone * std::sin(u * kPi) * 0.080f;
            x = cs.wSill + (cs.wBelt - cs.wSill) * (0.45f + 0.55f * u) + bulge - scoop;
            y = cs.yBot + 0.11f + (cs.yBelt - (cs.yBot + 0.11f)) * u;
            x += WheelArchLipFlare(z, y) * 0.028f;
            x -= WheelArchTuck(z, y) * 0.15f;
            outMatV = 0.20f;
        } else if (t < 0.72f) {
            float u = (t - 0.56f) / 0.16f;
            float ang = u * kPi * 0.5f;
            float targetW = (cs.hasCabin > 0.02f) ? (cs.wRoof + (cs.wBelt - cs.wRoof) * 0.55f) : (cs.wBelt * 0.78f);
            x = cs.wBelt + (targetW - cs.wBelt) * (1.0f - std::cos(ang));
            y = cs.yBelt + (cs.yDeck - cs.yBelt) * std::sin(ang);
            outMatV = 0.20f;
        } else if (t < 0.90f) {
            float u = (t - 0.72f) / 0.18f;
            float baseW = (cs.hasCabin > 0.02f) ? (cs.wRoof + (cs.wBelt - cs.wRoof) * 0.55f) : (cs.wBelt * 0.78f);
            float topW  = (cs.hasCabin > 0.02f) ? (cs.wRoof * 0.88f) : (cs.wBelt * 0.38f);
            x = baseW + (topW - baseW) * u;
            y = cs.yDeck + (cs.yRoof - cs.yDeck) * std::pow(u, 0.90f);
            outMatV = (cs.hasCabin > 0.12f) ? 0.46f : 0.20f;
        } else {
            float u = (t - 0.90f) / 0.10f;
            float topW = (cs.hasCabin > 0.02f) ? (cs.wRoof * 0.88f) : (cs.wBelt * 0.38f);
            x = topW * (1.0f - u);
            float crown = std::sin((1.0f - u) * kPi * 0.5f);
            y = cs.yRoof + 0.024f * (1.0f - crown * crown);
            outMatV = 0.20f;
        }

        float endCap = 1.0f;
        if (z < -2.22f) endCap = std::sqrt(std::max(0.01f, 1.0f - std::pow((-z - 2.22f) / 0.085f, 2.0f)));
        if (z >  2.20f) endCap = std::sqrt(std::max(0.02f, 1.0f - std::pow(( z - 2.20f) / 0.105f, 2.0f)));
        x *= endCap;
        if (z > 2.10f) z = 2.10f + (z - 2.10f) * 0.60f;

        return { side * x, y, z };
    };

    const uint32_t loftBase = (uint32_t)((int32_t)g.vertices.size() - s.vertexOffset);
    const uint32_t stride = pSegs + 1;
    std::vector<Float3> gridPos((zSegs + 1) * stride);
    std::vector<float>  gridMat((zSegs + 1) * stride);

    for (uint32_t iz = 0; iz <= zSegs; ++iz) {
        float u = (float)iz / (float)zSegs;
        float z = -2.30f + 4.60f * u;
        for (uint32_t ip = 0; ip <= pSegs; ++ip) {
            float v = (float)ip / (float)pSegs;
            float mv = 0.20f;
            gridPos[iz * stride + ip] = evalRingPt(z, v, mv);
            gridMat[iz * stride + ip] = mv;
        }
    }

    for (uint32_t iz = 0; iz <= zSegs; ++iz) {
        uint32_t iz0 = (iz > 0) ? (iz - 1) : 0;
        uint32_t iz1 = (iz < zSegs) ? (iz + 1) : zSegs;
        for (uint32_t ip = 0; ip <= pSegs; ++ip) {
            uint32_t ip0 = (ip > 0) ? (ip - 1) : (pSegs - 1);
            uint32_t ip1 = (ip < pSegs) ? (ip + 1) : 1;
            Float3 dz = Sub3(gridPos[iz1 * stride + ip], gridPos[iz0 * stride + ip]);
            Float3 dp = Sub3(gridPos[iz * stride + ip1], gridPos[iz * stride + ip0]);
            Float3 n = Norm3(Cross3(dp, dz));
            g.vertices.push_back({ gridPos[iz * stride + ip], n, { (float)iz / (float)zSegs, gridMat[iz * stride + ip] } });
        }
    }

    for (uint32_t iz = 0; iz < zSegs; ++iz) {
        for (uint32_t ip = 0; ip < pSegs; ++ip) {
            uint32_t a = loftBase + iz * stride + ip;
            uint32_t b = a + 1;
            uint32_t c = a + stride;
            uint32_t d = c + 1;
            g.indices.push_back(a); g.indices.push_back(b); g.indices.push_back(d);
            g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(c);
        }
    }

    AppendRearBumper(g, s.vertexOffset);
    AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, 2.21f }, 0.66f, 0.82f, 0.84f, 0.06f, 0.03f, 0.47f, 0.51f);
    AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, 2.27f }, 0.40f, 0.56f, 0.21f, 0.018f, 0.01f, 0.47f, 0.51f);

    AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, 2.18f }, 0.16f, 0.34f, 0.80f, 0.14f, 0.04f, 0.46f, 0.52f);
    for (int f = -2; f <= 2; ++f) {
        float fx = (float)f * 0.22f;
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { fx, 0.0f, 2.24f }, 0.13f, 0.34f, 0.016f, 0.12f, 0.005f, 0.46f, 0.52f);
    }

    const float kExX[4] = { -0.66f, -0.52f, 0.52f, 0.66f };
    for (int e = 0; e < 4; ++e) {
        if (carFinish) {
            AppendTailpipe(g, s.vertexOffset, kExX[e]);
            continue;
        }
        std::vector<Float3> pipe = { { kExX[e], 0.24f, 2.16f }, { kExX[e], 0.24f, 2.35f } };
        std::vector<float>  pRad = { 0.048f, 0.050f };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, pipe, pRad, 14, 0.66f);
    }

    {
        std::vector<Float3> tailBar;
        std::vector<float>  tailRad;
        const uint32_t tSegs = 28;
        for (uint32_t i = 0; i <= tSegs; ++i) {
            float u = (float)i / (float)tSegs * 2.0f - 1.0f;
            float x = u * 0.86f;
            float z = 2.31f - 0.18f * std::pow(std::fabs(u), 3.4f);
            float y = 0.74f + 0.025f * std::cos(u * kPi * 0.5f);
            tailBar.push_back({ x, y, z });
            tailRad.push_back(0.028f + 0.015f * std::pow(std::fabs(u), 2.2f));
        }
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, tailBar, tailRad, 10, 0.82f);

        const float kRingX[4] = { -0.68f, -0.46f, 0.46f, 0.68f };
        for (int r = 0; r < 4; ++r) {
            std::vector<Float3> ringPts;
            std::vector<float>  ringR;
            float rad = (r == 0 || r == 3) ? 0.062f : 0.050f;
            float rz  = 2.315f - 0.04f * std::fabs(kRingX[r]);
            for (int k = 0; k <= 16; ++k) {
                float a = (float)k / 16.0f * 2.0f * kPi;
                ringPts.push_back({ kRingX[r] + std::cos(a) * rad, 0.74f + std::sin(a) * rad, rz });
                ringR.push_back(0.014f);
            }
            AppendSweptTube(g.vertices, g.indices, s.vertexOffset, ringPts, ringR, 6, 0.82f);
        }
    }

    {
        std::vector<Float3> uGlow = { { -0.48f, 0.145f, 2.28f }, { 0.48f, 0.145f, 2.28f } };
        std::vector<float>  uRad  = { 0.010f, 0.010f };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, uGlow, uRad, 6, 0.94f);
    }

    for (int side = -1; side <= 1; side += 2) {
        float sx = (float)side;
        std::vector<Float3> hl = {
            { sx * 0.52f, 0.46f, -2.22f }, { sx * 0.72f, 0.52f, -2.06f }, { sx * 0.84f, 0.58f, -1.86f }
        };
        std::vector<float> hR = { 0.032f, 0.038f, 0.022f };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, hl, hR, 8, 0.95f);
    }
    AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, -2.14f }, 0.125f, 0.165f, 0.90f, 0.24f, 0.06f, 0.46f, 0.52f);

    {
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { 0.0f, 0.0f, 2.06f }, 1.06f, 1.105f, 0.89f, 0.15f, 0.025f, 0.46f, 0.52f, 0.03f);
        for (int side = -1; side <= 1; side += 2) {
            float sx = (float)side;
            AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { sx * 0.90f, 0.0f, 2.06f }, 0.99f, 1.17f, 0.018f, 0.21f, 0.008f, 0.46f, 0.52f);
            std::vector<Float3> pylon = {
                { sx * 0.40f, 0.85f, 1.92f }, { sx * 0.40f, 1.00f, 2.02f }, { sx * 0.40f, 1.08f, 2.06f }
            };
            std::vector<float> pR = { 0.024f, 0.022f, 0.018f };
            AppendSweptTube(g.vertices, g.indices, s.vertexOffset, pylon, pR, 6, 0.48f);
        }
    }

    for (int side = -1; side <= 1; side += 2) {
        float sx = (float)side;
        std::vector<Float3> stalk = { { sx * 0.86f, 0.81f, -0.54f }, { sx * 1.04f, 0.87f, -0.50f } };
        std::vector<float> stR = { 0.020f, 0.016f };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, stalk, stR, 6, 0.48f);
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset, { sx * 1.07f, 0.0f, -0.49f }, 0.84f, 0.92f, 0.085f, 0.058f, 0.024f, 0.48f, 0.48f);
    }

    {
        struct ArchSpec { float x, y, z, rad; };
        const ArchSpec kArches[4] = {
            { -0.96f, 0.34f, -1.36f, 0.405f },
            {  0.96f, 0.34f, -1.36f, 0.405f },
            { -1.01f, 0.35f,  1.36f, 0.420f },
            {  1.01f, 0.35f,  1.36f, 0.420f },
        };
        for (const auto& ar : kArches) {
            std::vector<Float3> pts;
            std::vector<float>  rads;
            const uint32_t segs = 24;
            for (uint32_t i = 0; i <= segs; ++i) {
                float a = -0.18f + (kPi + 0.36f) * ((float)i / (float)segs);
                float cy = ar.y + ar.rad * std::sin(a);
                float cz = ar.z - ar.rad * std::cos(a);
                if (cy < 0.17f) cy = 0.17f;
                pts.push_back({ ar.x, cy, cz });
                rads.push_back(0.032f);
            }
            AppendSweptTube(g.vertices, g.indices, s.vertexOffset, pts, rads, 10, 0.20f);
        }
    }

    struct WheelSpec { float x, y, z, rad, width; bool isRight; };
    const WheelSpec kWheels[4] = {
        { -0.87f, 0.34f, -1.36f, 0.34f, 0.26f, false },
        {  0.87f, 0.34f, -1.36f, 0.34f, 0.26f, true  },
        { -0.92f, 0.35f,  1.36f, 0.35f, 0.31f, false },
        {  0.92f, 0.35f,  1.36f, 0.35f, 0.31f, true  },
    };

    for (const auto& w : kWheels) {
        const float outSign = w.isRight ? 1.0f : -1.0f;
        const uint32_t maj = 36, min = 12;
        const float rimR = w.rad * 0.72f;
        const float halfW = w.width * 0.5f;
        uint32_t wBase = (uint32_t)((int32_t)g.vertices.size() - s.vertexOffset);
        uint32_t wStride = min + 1;

        for (uint32_t i = 0; i <= maj; ++i) {
            float theta = (float)i / (float)maj * 2.0f * kPi;
            float ct = std::cos(theta), st = std::sin(theta);
            for (uint32_t j = 0; j <= min; ++j) {
                float phi = (float)j / (float)min * 2.0f * kPi;
                float cp = std::cos(phi), sp = std::sin(phi);
                float rOff = (w.rad - rimR) * 0.5f;
                float rad = (rimR + rOff) + rOff * cp;
                float lx = halfW * sp;
                Float3 pos{ w.x + lx, w.y + rad * st, w.z + rad * ct };
                Float3 nrm = Norm3({ sp * (rOff / halfW), cp * st, cp * ct });
                g.vertices.push_back({ pos, nrm, { (float)i / (float)maj, 0.44f } });
            }
        }
        for (uint32_t i = 0; i < maj; ++i) {
            for (uint32_t j = 0; j < min; ++j) {
                uint32_t a = wBase + i * wStride + j, b = a + 1, c = a + wStride, d = c + 1;
                g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(c);
                g.indices.push_back(a); g.indices.push_back(b); g.indices.push_back(d);
            }
        }

        std::vector<Float3> lipPts;
        std::vector<float>  lipRad;
        for (uint32_t i = 0; i <= 24; ++i) {
            float a = (float)i / 24.0f * 2.0f * kPi;
            lipPts.push_back({ w.x + outSign * (halfW - 0.012f), w.y + rimR * 0.96f * std::sin(a), w.z + rimR * 0.96f * std::cos(a) });
            lipRad.push_back(0.020f);
        }
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, lipPts, lipRad, 6, 0.66f);

        Float3 hubOut{ w.x + outSign * (halfW - 0.065f), w.y, w.z };
        Float3 hubIn { w.x + outSign * (halfW - 0.12f),  w.y, w.z };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, { hubIn, hubOut }, { 0.072f, 0.052f }, 10, 0.66f);
        for (uint32_t sp = 0; sp < 10; ++sp) {
            float a = (float)sp / 10.0f * 2.0f * kPi + 0.15f;
            float a2 = a + ((sp & 1u) ? 0.16f : -0.16f);
            Float3 pMid{ w.x + outSign * (halfW - 0.042f), w.y + rimR * 0.54f * std::sin(a),  w.z + rimR * 0.54f * std::cos(a) };
            Float3 pRim{ w.x + outSign * (halfW - 0.018f), w.y + rimR * 0.95f * std::sin(a2), w.z + rimR * 0.95f * std::cos(a2) };
            AppendSweptTube(g.vertices, g.indices, s.vertexOffset, { hubOut, pMid, pRim }, { 0.018f, 0.016f, 0.014f }, 6, 0.66f);
        }

        if (carFinish) {
            const Float3 centre{ w.x + outSign * (halfW - 0.102f), w.y, w.z };
            AppendMetalRing(g, s.vertexOffset, centre, { 0, 1, 0 }, { 0, 0, outSign },
                            0.062f, rimR * 0.82f, 32, 0.605f);
        }
        float calZ = (w.z < 0.0f) ? (w.z + rimR * 0.52f) : (w.z - rimR * 0.52f);
        AppendChamferedPrism(g.vertices, g.indices, s.vertexOffset,
                             { w.x + outSign * (halfW - 0.075f), 0.0f, calZ },
                             w.y - 0.095f, w.y + 0.095f, 0.036f, 0.060f, 0.014f, 0.71f, 0.73f);
    }

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 4;
    return s;
}

static MeshSlice BuildHeroGlassCanopy(SceneGeometry& g) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    const uint32_t zSegs = 28, pSegs = 20, stride = pSegs + 1;
    const uint32_t base = (uint32_t)((int32_t)g.vertices.size() - s.vertexOffset);

    std::vector<Float3> pts((zSegs + 1) * stride);
    for (uint32_t iz = 0; iz <= zSegs; ++iz) {
        float u = (float)iz / (float)zSegs;
        float z = -0.88f + (1.84f - (-0.88f)) * u;
        CoupeSection cs = EvalHeroCoupeProfile(z);
        float wBot = cs.wRoof + (cs.wBelt - cs.wRoof) * 0.52f;
        float wTop = cs.wRoof * 0.86f;
        for (uint32_t ip = 0; ip <= pSegs; ++ip) {
            float v = (float)ip / (float)pSegs * 2.0f - 1.0f;
            float av = std::fabs(v);
            float side = (v >= 0.0f) ? 1.0f : -1.0f;
            float archT = 1.0f - av;
            float x = side * (wBot + (wTop - wBot) * std::pow(archT, 0.72f)) * (av > 0.25f ? 1.0f : (av / 0.25f));
            float y = cs.yDeck + (cs.yRoof - cs.yDeck) * std::pow(std::sin(archT * kPi * 0.5f), 0.70f) + 0.018f;
            pts[iz * stride + ip] = { x, y, z };
        }
    }

    for (uint32_t iz = 0; iz <= zSegs; ++iz) {
        uint32_t iz0 = (iz > 0) ? (iz - 1) : 0;
        uint32_t iz1 = (iz < zSegs) ? (iz + 1) : zSegs;
        for (uint32_t ip = 0; ip <= pSegs; ++ip) {
            uint32_t ip0 = (ip > 0) ? (ip - 1) : 0;
            uint32_t ip1 = (ip < pSegs) ? (ip + 1) : pSegs;
            Float3 dz = Sub3(pts[iz1 * stride + ip], pts[iz0 * stride + ip]);
            Float3 dp = Sub3(pts[iz * stride + ip1], pts[iz * stride + ip0]);
            Float3 n = Norm3(Cross3(dz, dp));
            g.vertices.push_back({ pts[iz * stride + ip], n, { (float)iz / (float)zSegs, (float)ip / (float)pSegs } });
        }
    }
    for (uint32_t iz = 0; iz < zSegs; ++iz) {
        for (uint32_t ip = 0; ip < pSegs; ++ip) {
            uint32_t a = base + iz * stride + ip, b = a + 1, c = a + stride, d = c + 1;
            g.indices.push_back(a); g.indices.push_back(c); g.indices.push_back(d);
            g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(b);
        }
    }

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 11;
    return s;
}

static MeshSlice BuildTrafficCoupe(SceneGeometry& g) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    const uint32_t zSegs = 20, pSegs = 16, stride = pSegs + 1;
    const uint32_t base = (uint32_t)((int32_t)g.vertices.size() - s.vertexOffset);

    std::vector<Float3> pts((zSegs + 1) * stride);
    std::vector<float>  matV((zSegs + 1) * stride);
    for (uint32_t iz = 0; iz <= zSegs; ++iz) {
        float u = (float)iz / (float)zSegs;
        float z = -2.15f + 4.30f * u;
        float nose = std::clamp((-z - 1.35f) / 0.80f, 0.0f, 1.0f);
        float tail = std::clamp(( z - 1.55f) / 0.60f, 0.0f, 1.0f);
        float wBelt = 0.88f - 0.16f * nose * nose - 0.06f * tail * tail;
        float yBot  = 0.18f;
        float yBelt = 0.78f - 0.22f * nose;
        float cab = (z > -0.85f && z < 1.55f) ? std::sin(((z + 0.85f) / 2.40f) * kPi) : 0.0f;
        float yRoof = yBelt + 0.44f * std::pow(std::max(0.0f, cab), 0.72f);
        float wRoof = 0.64f;

        for (uint32_t ip = 0; ip <= pSegs; ++ip) {
            float v = (float)ip / (float)pSegs;
            float side = (v <= 0.5f) ? 1.0f : -1.0f;
            float t = (v <= 0.5f) ? (v * 2.0f) : ((1.0f - v) * 2.0f);
            float x, y, mv = 0.20f;
            if (t < 0.20f) {
                x = wBelt * 0.92f * (t / 0.20f); y = yBot; mv = 0.45f;
            } else if (t < 0.62f) {
                float f = (t - 0.20f) / 0.42f;
                x = wBelt * (0.92f + 0.08f * std::sin(f * kPi * 0.7f));
                y = yBot + (yBelt - yBot) * f;
            } else if (t < 0.88f) {
                float f = (t - 0.62f) / 0.26f;
                x = wBelt + (wRoof - wBelt) * f;
                y = yBelt + (yRoof - yBelt) * f;
                mv = (cab > 0.18f) ? 0.55f : 0.20f;
            } else {
                float f = (t - 0.88f) / 0.12f;
                x = wRoof * (1.0f - f);
                y = yRoof + 0.015f * std::sin(f * kPi * 0.5f);
            }
            pts[iz * stride + ip] = { side * x, y, z };
            matV[iz * stride + ip] = mv;
        }
    }

    for (uint32_t iz = 0; iz <= zSegs; ++iz) {
        uint32_t iz0 = (iz > 0) ? (iz - 1) : 0;
        uint32_t iz1 = (iz < zSegs) ? (iz + 1) : zSegs;
        for (uint32_t ip = 0; ip <= pSegs; ++ip) {
            uint32_t ip0 = (ip > 0) ? (ip - 1) : (pSegs - 1);
            uint32_t ip1 = (ip < pSegs) ? (ip + 1) : 1;
            Float3 dz = Sub3(pts[iz1 * stride + ip], pts[iz0 * stride + ip]);
            Float3 dp = Sub3(pts[iz * stride + ip1], pts[iz * stride + ip0]);
            Float3 n = Norm3(Cross3(dp, dz));
            g.vertices.push_back({ pts[iz * stride + ip], n, { (float)iz / (float)zSegs, matV[iz * stride + ip] } });
        }
    }
    for (uint32_t iz = 0; iz < zSegs; ++iz) {
        for (uint32_t ip = 0; ip < pSegs; ++ip) {
            uint32_t a = base + iz * stride + ip, b = a + 1, c = a + stride, d = c + 1;
            g.indices.push_back(a); g.indices.push_back(b); g.indices.push_back(d);
            g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(c);
        }
    }

    const Float2 kWPos[4] = { { -0.84f, -1.28f }, { 0.84f, -1.28f }, { -0.84f, 1.28f }, { 0.84f, 1.28f } };
    for (const auto& wp : kWPos) {
        std::vector<Float3> ax = { { wp.x - 0.11f, 0.32f, wp.y }, { wp.x + 0.11f, 0.32f, wp.y } };
        std::vector<float>  aR = { 0.32f, 0.32f };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, ax, aR, 12, 0.45f);
    }

    for (int side = -1; side <= 1; side += 2) {
        float sx = (float)side;
        std::vector<Float3> hl = { { sx * 0.46f, 0.56f, -2.18f }, { sx * 0.78f, 0.60f, -2.12f } };
        std::vector<float>  hR = { 0.082f, 0.072f };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, hl, hR, 8, 0.94f);
        std::vector<Float3> tl = { { sx * 0.38f, 0.68f, 2.18f }, { sx * 0.78f, 0.70f, 2.14f } };
        std::vector<float>  tR = { 0.056f, 0.052f };
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, tl, tR, 8, 0.82f);
    }

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 5;
    return s;
}

static MeshSlice BuildSuspensionBridge(SceneGeometry& g) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    const Float3 pStart{ -10.0f, 0.0f,  -86.0f };
    const Float3 pEnd  {  56.0f, 0.0f, -182.0f };
    const Float3 spanDir = Norm3(Sub3(pEnd, pStart));
    const Float3 spanPerp{ -spanDir.z, 0.0f, spanDir.x };

    auto bridgePt = [&](float u, float y, float sideOff) -> Float3 {
        Float3 c = Lerp3(pStart, pEnd, u);
        return { c.x + spanPerp.x * sideOff, y, c.z + spanPerp.z * sideOff };
    };

    const float uT1 = 0.28f;
    const float uT2 = 0.64f;
    const float towerH = 44.0f;
    const float deckY  = 11.5f;
    const float halfDeckW = 4.6f;

    const float uTowers[2] = { uT1, uT2 };
    for (int ti = 0; ti < 2; ++ti) {
        float uT = uTowers[ti];
        for (int leg = -1; leg <= 1; leg += 2) {
            float ls = (float)leg;
            std::vector<Float3> pts, ledPts;
            std::vector<float>  rads, ledR(9, 0.14f);
            for (int k = 0; k <= 8; ++k) {
                float f = (float)k / 8.0f;
                float lat = ls * (6.2f * (1.0f - f * 0.78f));
                Float3 p = bridgePt(uT, f * towerH, lat);
                pts.push_back(p);
                rads.push_back(1.25f * (1.0f - f * 0.58f));
                Float3 lp = bridgePt(uT, 1.5f + f * (towerH - 2.0f), lat);
                lp.z += 0.68f;
                ledPts.push_back(lp);
            }
            AppendSweptTube(g.vertices, g.indices, s.vertexOffset, pts, rads, 8, 0.30f);
            AppendSweptTube(g.vertices, g.indices, s.vertexOffset, ledPts, ledR, 6, 0.72f);
        }

        const float kCrossH[3] = { 11.0f, 26.5f, 39.0f };
        for (int ci = 0; ci < 3; ++ci) {
            float f = kCrossH[ci] / towerH;
            float lat = 6.2f * (1.0f - f * 0.78f);
            std::vector<Float3> beam = { bridgePt(uT, kCrossH[ci], -lat), bridgePt(uT, kCrossH[ci], lat) };
            std::vector<float>  bR   = { 0.72f - 0.18f * f, 0.72f - 0.18f * f };
            AppendSweptTube(g.vertices, g.indices, s.vertexOffset, beam, bR, 6, (ci == 2) ? 0.72f : 0.30f);
        }
        Float3 apexL = bridgePt(uT, towerH + 1.0f, -1.35f);
        Float3 apexR = bridgePt(uT, towerH + 1.0f,  1.35f);
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, { apexL, apexR }, { 0.32f, 0.32f }, 6, 0.82f);
    }

    auto evalCableY = [&](float u) -> float {
        if (u < uT1) {
            float t = u / uT1;
            return deckY + 1.8f + (towerH - 2.8f - deckY) * t * t;
        } else if (u <= uT2) {
            float t = (u - uT1) / (uT2 - uT1) * 2.0f - 1.0f;
            return (deckY + 5.2f) + (towerH - 2.8f - (deckY + 5.2f)) * t * t;
        } else {
            float t = (1.0f - u) / (1.0f - uT2);
            return deckY + 1.8f + (towerH - 2.8f - deckY) * t * t;
        }
    };

    for (int side = -1; side <= 1; side += 2) {
        float lat = (float)side * (halfDeckW - 0.35f);
        std::vector<Float3> cable;
        std::vector<float>  cRad;
        const uint32_t cSegs = 48;
        for (uint32_t i = 0; i <= cSegs; ++i) {
            float u = (float)i / (float)cSegs;
            cable.push_back(bridgePt(u, evalCableY(u), lat));
            cRad.push_back(0.20f);
        }
        AppendSweptTube(g.vertices, g.indices, s.vertexOffset, cable, cRad, 6, 0.74f);

        const uint32_t suspCount = 28;
        for (uint32_t k = 1; k < suspCount; ++k) {
            float u = (float)k / (float)suspCount;
            if (std::fabs(u - uT1) < 0.025f || std::fabs(u - uT2) < 0.025f) continue;
            float topY = evalCableY(u);
            std::vector<Float3> sp = { bridgePt(u, deckY + 0.6f, lat), bridgePt(u, topY, lat) };
            std::vector<float>  sR = { 0.075f, 0.075f };
            AppendSweptTube(g.vertices, g.indices, s.vertexOffset, sp, sR, 5, 0.70f);
        }
    }

    const uint32_t dSegs = 36;
    std::vector<Float3> deckL(dSegs + 1), deckR(dSegs + 1), deckMid(dSegs + 1);
    std::vector<float>  dRadMid(dSegs + 1, 1.15f), dRadEdge(dSegs + 1, 0.24f);
    for (uint32_t i = 0; i <= dSegs; ++i) {
        float u = (float)i / (float)dSegs;
        float archDeckY = deckY + 2.0f * std::sin(u * kPi);
        deckMid[i] = bridgePt(u, archDeckY, 0.0f);
        deckL[i]   = bridgePt(u, archDeckY + 0.95f, -halfDeckW);
        deckR[i]   = bridgePt(u, archDeckY + 0.95f,  halfDeckW);
    }
    AppendSweptTube(g.vertices, g.indices, s.vertexOffset, deckMid, dRadMid, 6, 0.30f);
    AppendSweptTube(g.vertices, g.indices, s.vertexOffset, deckL,   dRadEdge, 6, 0.94f);
    AppendSweptTube(g.vertices, g.indices, s.vertexOffset, deckR,   dRadEdge, 6, 0.94f);

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 5;
    return s;
}

static MeshSlice BuildVolumetricCone(SceneGeometry& g) {
    MeshSlice s{};
    s.vertexOffset = (int32_t)g.vertices.size();
    s.indexOffset  = (uint32_t)g.indices.size();

    const uint32_t sides = 14;
    const float rTop = 0.14f, rBot = 1.00f;
    const uint32_t base = (uint32_t)((int32_t)g.vertices.size() - s.vertexOffset);
    for (uint32_t i = 0; i <= sides; ++i) {
        float u = (float)i / (float)sides;
        float a = u * 2.0f * kPi;
        float ca = std::cos(a), sa = std::sin(a);
        Float3 n = Norm3({ ca, 0.35f, sa });
        g.vertices.push_back({ { ca * rTop,  0.0f, sa * rTop }, n, { u, 0.0f } });
        g.vertices.push_back({ { ca * rBot, -1.0f, sa * rBot }, n, { u, 1.0f } });
    }
    for (uint32_t i = 0; i < sides; ++i) {
        uint32_t a = base + i * 2, b = a + 1, c = a + 2, d = a + 3;
        g.indices.push_back(a); g.indices.push_back(b); g.indices.push_back(d);
        g.indices.push_back(a); g.indices.push_back(d); g.indices.push_back(c);
    }

    s.indexCount = (uint32_t)g.indices.size() - s.indexOffset;
    s.meshType = 12;
    return s;
}

static MeshSlice BuildRainQuad(SceneGeometry& g) {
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

#include "rail_bracket.inl"
#include "tire_spray.inl"

static void BuildS1Geometry(Preset preset, SceneGeometry& out, bool railBrackets, bool tireSpray,
                            bool carFinish, bool previousBody, bool simulatedTraffic, Hedge foliage) {
    out = SceneGeometry{};
    out.streetWorld = true;
    out.simulatedTraffic = simulatedTraffic;

    uint32_t roadZSegs = 220, barrierZSegs = 160, towerCount = 86, rainCount = 6144;
    switch (preset) {
    case Preset::Low:    roadZSegs = 110; barrierZSegs = 80;  towerCount = 44; rainCount = 1536; break;
    case Preset::Medium: roadZSegs = 150; barrierZSegs = 110; towerCount = 60; rainCount = 3072; break;
    case Preset::High:   roadZSegs = 190; barrierZSegs = 140; towerCount = 74; rainCount = 4608; break;
    case Preset::Ultra:  roadZSegs = 240; barrierZSegs = 180; towerCount = 92; rainCount = 6144; break;
    }

    const Float3 kPalette[3] = {
        { 0.04f, 0.92f, 1.00f },
        { 1.00f, 0.16f, 0.62f },
        { 1.00f, 0.78f, 0.28f },
    };
    uint32_t rng = 0x4E474452u;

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

    out.floorSlice = BuildHighwayAndBayFloor(out, roadZSegs);
    out.floorSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    out.floorSlice.instanceCount  = 1;
    out.solidInstances.push_back({
        { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f, 1.0f },
        { 0.04f, 0.92f, 1.00f, 1.0f }, { 0.0f, 1.0f, 1.0f, 0.0f }
    });

    MeshSlice barrierSlice = BuildHighwayBarriers(out, barrierZSegs);
    barrierSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    barrierSlice.instanceCount  = 1;
    out.solidInstances.push_back({
        { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f, 1.0f },
        { 1.00f, 0.78f, 0.28f, 1.0f }, { 2.0f, 0.5f, 1.0f, 0.0f }
    });
    out.solidSlices.push_back(barrierSlice);
    addMirroredSlice(barrierSlice, 1);

    MeshSlice towerMeshes[3] = {
        BuildSkyscraperArchetype(out, 0),
        BuildSkyscraperArchetype(out, 1),
        BuildSkyscraperArchetype(out, 2)
    };
    struct TowerInst { uint32_t style; InstanceData inst; };
    std::vector<TowerInst> allTowers;
    allTowers.reserve(towerCount);

    uint32_t landwardCount = (towerCount * 74u) / 100u;
    for (uint32_t i = 0; i < landwardCount; ++i) {
        uint32_t row = i % 3u;
        float u = (float)(i / 3u) / (float)std::max(1u, landwardCount / 3u);
        float z = -12.0f - u * 255.0f + (Rand01(rng) - 0.5f) * 8.5f;
        float latBase = (row == 0u) ? -25.0f : ((row == 1u) ? -48.0f : -76.0f);
        float lat = latBase - Rand01(rng) * (row == 0u ? 10.0f : 20.0f);
        Float3 p = RoadPos(z, lat, 0.0f);

        float width  = (row == 0u ? 11.0f : 14.5f) + Rand01(rng) * 7.5f;
        float height = (row == 0u ? 22.0f : (row == 1u ? 38.0f : 56.0f)) + Rand01(rng) * 34.0f;
        if (z < -65.0f && z > -185.0f && (i % 6u == 0u)) height *= 1.32f;

        float yaw = RoadYaw(z) + (Rand01(rng) - 0.5f) * 0.22f;
        uint32_t pal = (i % 5u == 0u) ? 2u : (i % 2u);
        const Float3& col = kPalette[pal];
        float seed = Rand01(rng);

        InstanceData id{};
        id.posScale      = { p.x, 0.0f, p.z, height };
        id.rotPhase      = { yaw, 0.0f, seed * 6.283185f, width };
        id.colorEmissive = { col.x, col.y, col.z, 1.0f };
        id.extra         = { 1.0f, (float)row, 0.75f + 0.45f * seed, seed };
        allTowers.push_back({ i % 3u, id });
    }

    uint32_t horizonCount = towerCount - landwardCount;
    for (uint32_t i = 0; i < horizonCount; ++i) {
        float u = (horizonCount > 1u) ? ((float)i / (float)(horizonCount - 1u)) : 0.5f;
        float x = -98.0f + u * 120.0f + (Rand01(rng) - 0.5f) * 8.0f;
        float z = -235.0f - Rand01(rng) * 48.0f;
        float rightTaper = std::clamp(1.0f - (x + 20.0f) / 60.0f, 0.22f, 1.0f);
        float width  = 12.5f + Rand01(rng) * 9.0f;
        float height = (22.0f + Rand01(rng) * 52.0f) * rightTaper;
        float yaw = (Rand01(rng) - 0.5f) * 0.30f;
        const Float3& col = kPalette[(i + 1u) % 3u];
        float seed = Rand01(rng);

        InstanceData id{};
        id.posScale      = { x, 0.0f, z, height };
        id.rotPhase      = { yaw, 0.0f, seed * 6.283185f, width };
        id.colorEmissive = { col.x, col.y, col.z, 1.0f };
        id.extra         = { 1.0f, 3.0f, 0.72f + 0.40f * seed, seed };
        allTowers.push_back({ (i + 1u) % 3u, id });
    }

    for (uint32_t st = 0; st < 3u; ++st) {
        MeshSlice sl = towerMeshes[st];
        sl.instanceOffset = (uint32_t)out.solidInstances.size();
        for (const auto& tw : allTowers) if (tw.style == st) out.solidInstances.push_back(tw.inst);
        sl.instanceCount = (uint32_t)out.solidInstances.size() - sl.instanceOffset;
        if (sl.instanceCount > 0) {
            out.solidSlices.push_back(sl);
            addMirroredSlice(sl, sl.instanceCount);
        }
    }

    const float kArchZ[] = { -18.f, -50.f, -82.f, -114.f, -146.f, -178.f, -210.f, -242.f, -274.f, -306.f };
    for (unsigned group = 0; group < 2; ++group) {
        MeshSlice archSlice = BuildOverheadHighwayArch(out, group ? 34u : 96u);
        archSlice.instanceOffset = (uint32_t)out.solidInstances.size();
        for (uint32_t i = group ? 3u : 0u; i < (group ? 10u : 3u); ++i) {
            float z = kArchZ[i];
            Float3 p = RoadPos(z, 0.0f, 0.0f);
            const Float3& col = (i % 2u == 0u) ? kPalette[0] : kPalette[2];
            out.solidInstances.push_back({
                { p.x, 0.0f, p.z, 1.0f }, { RoadYaw(z), float(i), (float)i * 0.7f, 1.0f },
                { col.x, col.y, col.z, 1.0f }, { 3.0f, 0.0f, 2.6f, (float)(i % 2u) }
            });
        }
        archSlice.instanceCount = (uint32_t)out.solidInstances.size() - archSlice.instanceOffset;
        out.solidSlices.push_back(archSlice);
        addMirroredSlice(archSlice, archSlice.instanceCount);
    }

    MeshSlice gantrySlice = BuildExpresswayGantry(out);
    gantrySlice.instanceOffset = (uint32_t)out.solidInstances.size();
    const float kGantryZ[] = { -34.0f, -194.0f };
    for (uint32_t i = 0; i < 2u; ++i) {
        float z = kGantryZ[i];
        Float3 p = RoadPos(z, 0.0f, 0.0f);
        out.solidInstances.push_back({
            { p.x, 0.0f, p.z, 1.0f }, { RoadYaw(z), 0.0f, (float)i, 1.0f },
            { 0.06f, 0.94f, 1.00f, 1.0f }, { 3.0f, 1.0f, 2.4f, (float)i }
        });
    }
    gantrySlice.instanceCount = 2u;
    out.solidSlices.push_back(gantrySlice);
    addMirroredSlice(gantrySlice, 2u);

    MeshSlice lampSlice = BuildMedianStreetlight(out);
    lampSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    std::vector<float> lampAnchors;
    for (float z = 0.0f; z > -320.0f; z -= 32.0f) {
        bool tooClose = false;
        for (float az : kArchZ)   if (std::fabs(z - az) < 4.5f) tooClose = true;
        for (float gz : kGantryZ) if (std::fabs(z - gz) < 4.5f) tooClose = true;
        if (tooClose) continue;

        Float3 p = RoadPos(z, 0.0f, 0.0f);
        float yaw = RoadYaw(z);
        out.solidInstances.push_back({
            { p.x, 0.0f, p.z, 1.0f }, { yaw, 0.0f, z * 0.1f, 1.0f },
            { 1.00f, 0.78f, 0.30f, 1.0f }, { 3.0f, 2.0f, 3.0f, 0.0f }
        });
        lampAnchors.push_back(z);
    }
    lampSlice.instanceCount = (uint32_t)out.solidInstances.size() - lampSlice.instanceOffset;
    out.solidSlices.push_back(lampSlice);
    addMirroredSlice(lampSlice, lampSlice.instanceCount);

    if (railBrackets) {
        const auto brackets = BuildRailBracket(out);
        out.solidSlices.push_back(brackets);
        addMirroredSlice(brackets, brackets.instanceCount);
    }

    const Float3 heroPos = GetHeroCarWorldPos();
    const float  heroYaw = GetHeroCarYaw();

    MeshSlice heroGlassSlice{};
    const bool useGT = carFinish && !previousBody;
    MeshSlice heroBodySlice = useGT ? vehicle::BuildHero(out, heroGlassSlice)
                                    : BuildHeroCoupeBody(out, carFinish);
    heroBodySlice.instanceOffset = (uint32_t)out.solidInstances.size();
    heroBodySlice.instanceCount  = 1;
    out.solidInstances.push_back({
        { heroPos.x, 0.0f, heroPos.z, 1.0f }, { heroYaw, 0.0f, 0.0f, 1.0f },
        { 0.015f, 0.038f, 0.105f, 1.0f }, { 4.0f, 1.0f, 1.0f, 0.0f }
    });
    out.solidSlices.push_back(heroBodySlice);
    addMirroredSlice(heroBodySlice, 1);

    if (!useGT) heroGlassSlice = BuildHeroGlassCanopy(out);
    heroGlassSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    heroGlassSlice.instanceCount  = 1;
    out.solidInstances.push_back({
        { heroPos.x, 0.0f, heroPos.z, 1.0f }, { heroYaw, 0.0f, 0.0f, 1.0f },
        { 0.03f, 0.06f, 0.12f, 1.0f }, { 11.0f, 1.52f, 1.0f, 0.0f }
    });
    out.glassSlices.push_back(heroGlassSlice);
    addMirroredSlice(heroGlassSlice, 1);

    MeshSlice trafficSlice = BuildTrafficCoupe(out);
    trafficSlice.instanceOffset = (uint32_t)out.solidInstances.size();

    std::vector<TrafficSpec> oncomingCars;
    unsigned tag = 2;
    const unsigned countCars = simulatedTraffic ? NAGI_TRAFFIC_LIMIT : (unsigned)std::size(kTraffic);
    for (unsigned index = 0; index < countCars; ++index) {
        const auto& tc = kTraffic[index % std::size(kTraffic)];
        Float3 p = RoadPos(tc.z, tc.lat, 0.0f);
        float yaw = RoadYaw(tc.z) + (tc.oncoming ? kPi : 0.0f);
        out.solidInstances.push_back({
            { p.x, 0.0f, p.z, 1.0f }, { yaw, 0.0f, tc.oncoming ? 1.0f : 0.0f, 1.0f },
            { tc.paint.x, tc.paint.y, tc.paint.z, 1.0f }, { 5.0f, 0.0f, float(tag++), tc.oncoming ? 1.0f : 0.0f }
        });
        if (!simulatedTraffic && tc.oncoming) oncomingCars.push_back(tc);
    }
    trafficSlice.instanceCount = (uint32_t)out.solidInstances.size() - trafficSlice.instanceOffset;
    out.solidSlices.push_back(trafficSlice);
    addMirroredSlice(trafficSlice, trafficSlice.instanceCount);
    if (tireSpray) {
        const auto spray = BuildTireSpray(out);
        out.glassSlices.push_back(spray);
    }

    MeshSlice bridgeSlice = BuildSuspensionBridge(out);
    bridgeSlice.instanceOffset = (uint32_t)out.solidInstances.size();
    bridgeSlice.instanceCount  = 1;
    out.solidInstances.push_back({
        { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f, 1.0f },
        { 0.08f, 0.90f, 1.00f, 1.0f }, { 5.0f, 2.0f, 1.0f, 0.0f }
    });
    out.solidSlices.push_back(bridgeSlice);
    addMirroredSlice(bridgeSlice, 1);

    MeshSlice volSlice = BuildVolumetricCone(out);
    volSlice.instanceOffset = (uint32_t)out.solidInstances.size();

    for (float anchor : lampAnchors) {
        for (float side : { -1.f, 1.f }) {
            Float3 lp = RoadPos(anchor, side * 3.12f, 6.82f);
            out.solidInstances.push_back({
                { lp.x, lp.y, lp.z, 7.2f },
                { 0.0f, 0.0f, 0.0f, 3.2f },
                { 1.00f, 0.78f, 0.34f, 0.22f },
                { 12.0f, 0.0f, anchor, side }
            });
        }
    }
    for (const auto& tc : oncomingCars) {
        for (float side : { -1.f, 1.f }) {
            Float3 hp = RoadPos(tc.z, tc.lat, 0.56f);
            float yaw = RoadYaw(tc.z) + kPi;
            out.solidInstances.push_back({
                { hp.x, hp.y, hp.z, 12.5f },
                { yaw, 1.48f, tc.lat, 1.35f },
                { 1.00f, 0.90f, 0.68f, 0.19f },
                { 12.0f, 1.0f, tc.z, side }
            });
        }
    }
    for (int side = -1; side <= 1; side += 2) {
        Float3 hp = Add3(heroPos, RotateYLocal({ (float)side * 0.68f, 0.50f, -2.16f }, heroYaw));
        out.solidInstances.push_back({
            { hp.x, hp.y, hp.z, 15.0f },
            { heroYaw, 1.50f, 0.0f, 1.50f },
            { 0.48f, 0.90f, 1.00f, 0.18f },
            { 12.0f, 2.0f, 0.0f, (float)side }
        });
    }
    volSlice.instanceCount = (uint32_t)out.solidInstances.size() - volSlice.instanceOffset;
    out.volumetricSlices.push_back(volSlice);

    out.particleQuad = BuildRainQuad(out);
    out.particleQuad.instanceOffset = 0;
    out.particleQuad.instanceCount  = rainCount;
    out.particleInstances.reserve(rainCount);
    for (uint32_t i = 0; i < rainCount; ++i) {
        float uz = std::pow(Rand01(rng), 1.25f);
        float z  = 1.5f - uz * 88.0f;
        float lat = -16.0f + Rand01(rng) * 38.0f;
        Float3 p = RoadPos(z, lat, 0.25f + Rand01(rng) * 14.5f);

        float length = 0.22f + 0.34f * Rand01(rng);
        float speed  = 11.0f + 8.0f * Rand01(rng);
        float phase  = Rand01(rng) * 6.283185f;
        Float3 col;
        if (z > -7.5f && z < 1.5f && lat > 0.0f && lat < 7.0f && (i % 3u == 0u)) {
            col = { 1.00f, 0.20f, 0.44f };
        } else if (i % 5u == 0u) {
            col = { 1.00f, 0.82f, 0.44f };
        } else {
            col = { 0.42f, 0.88f, 1.00f };
        }
        float alpha = (0.09f + 0.18f * Rand01(rng)) * (1.0f - 0.50f * uz);
        out.particleInstances.push_back({
            { p.x, p.y, p.z, length },
            { speed, 0.0028f + 0.0020f * Rand01(rng), phase, 0.0f },
            { col.x, col.y, col.z, alpha },
            { 6.0f, 0.0f, 1.0f, Rand01(rng) }
        });
    }

    AppendHedge(out, foliage, {5.89f, 1.24f, 4.95f});
    uint64_t tris = (uint64_t)(out.floorSlice.indexCount / 3);
    for (const auto& sl : out.mirrorSlices)     tris += (uint64_t)(sl.indexCount / 3) * (uint64_t)sl.instanceCount;
    for (const auto& sl : out.solidSlices)      tris += (uint64_t)(sl.indexCount / 3) * (uint64_t)sl.instanceCount;
    for (const auto& sl : out.glassSlices)      tris += (uint64_t)(sl.indexCount / 3) * (uint64_t)sl.instanceCount * 2ULL;
    for (const auto& sl : out.volumetricSlices) tris += (uint64_t)(sl.indexCount / 3) * (uint64_t)sl.instanceCount;
    tris += (uint64_t)(out.particleQuad.indexCount / 3) * (uint64_t)out.particleQuad.instanceCount;
    out.trianglesPerFrame   = tris;
    out.totalSolidInstances = (uint32_t)out.solidInstances.size();
    out.totalParticles      = (uint32_t)out.particleInstances.size();
}

static bool S1BuildAssets(const BenchConfig& cfg, const StudioModel*,
                          SceneAssets& outAssets, std::string& outError) {
    outAssets = SceneAssets{};
    outAssets.id = SceneId::S1_Street;
    outAssets.studio = nullptr;

    const StreetTime* st = EffectiveStreetTime(cfg);
    const bool useSim = (st && st->light.sun.w > 0.0f);

    BuildS1Geometry(cfg.preset, outAssets.geom, cfg.railBrackets, cfg.tireSpray,
                    cfg.carFinish, cfg.previousBody, useSim, cfg.foliage);

    outAssets.materials.InitializeDefaults();
    if (cfg.foliage == Hedge::Cutout &&
        !outAssets.materials.SetFoliageAtlas(foliage_r3::BuildSharedFoliageAtlas())) {
        outError = "Invalid foliage atlas mip chain";
        return false;
    }
    outAssets.materials.InitializeSkyCubemap(256u);

    // Layer 0: asphalt_dry (1 / 1.25 m = 0.8f UV scale)
    const MaterialInfoEntry asphaltInfo{ 0.8f, 0.8f, 0.0f, 0.0f };
    if (!outAssets.materials.LoadMaterialLayer("asphalt_dry", cfg.texturesDir, asphaltInfo, true, outError)) {
        return false;
    }

    outAssets.usesRoadFilter = cfg.roadFilter && cfg.wetAsphalt;
    outAssets.usesShadowPass = false;
    outAssets.usesStreetStream = true;

    const uint64_t geomBytes = EstimateGeometryBytes(outAssets.geom, nullptr);
    return outAssets.materials.CheckBudget(geomBytes, outError);
}

static bool S1SeekAndWarmup(const BenchConfig& cfg, const SceneAssets& assets, double startTimeSec,
                            SceneRuntime& runtime, StreetStream::Batch& outBatch, std::string& outError) {
    runtime.ResetState();
    auto* st = new S1State();
    runtime.state = st;
    runtime.destroyState = DestroyS1State;

    const StreetTime* streetTime = EffectiveStreetTime(cfg);
    st->useSimulatedTraffic = (streetTime && streetTime->light.sun.w > 0.0f);

    uint32_t initialRoadStep = DriveStep(std::max(0.0, startTimeSec));
    if (st->useSimulatedTraffic) {
        traffic::Config tcfg{};
        tcfg.nightLights = false;
        st->playback = std::make_unique<DrivePlayback>(tcfg);
        if (!st->playback->Sample(std::max(0.0, startTimeSec), outError)) {
            return false;
        }
        initialRoadStep = st->playback->shot.RoadStep();
    }

    outBatch = st->stream.Advance(initialRoadStep);
    runtime.lastRoadStep = initialRoadStep;
    runtime.streamStarted = true;
    runtime.dynamicInstances.resize(assets.geom.solidInstances.size());
    return true;
}

static bool S1EvaluateFrame(const BenchConfig& cfg, const SceneAssets& assets,
                            double timeSec, uint32_t, bool,
                            SceneRuntime& runtime, FrameInput& outInput, std::string& outError) {
    outInput = FrameInput{};
    auto* st = static_cast<S1State*>(runtime.state);
    if (!st) {
        outError = "S1 Street runtime state not initialized";
        return false;
    }

    const double clampedTime = std::max(0.0, timeSec);
    const DriveShot* shot = nullptr;
    if (st->playback) {
        if (!st->playback->Sample(clampedTime, outError)) return false;
        shot = &st->playback->shot;
    }

    FrameCB& out = outInput.cb;
    std::memset(&out, 0, sizeof(out));
    const float t = (float)clampedTime;

    const unsigned frame = static_cast<unsigned>(std::llround(clampedTime * 60.0));
    const float distance = shot ? shot->origin : (frame % kLapFrames) * kStreetStep;
    const Float3 heroPos = shot
        ? Float3{ shot->hero.current.x, shot->hero.current.y, shot->hero.current.z + distance }
        : DrivePos(distance, kHeroCarZ, kHeroCarLat, 0.f);
    const float heroYaw = shot ? shot->hero.current.yaw : (RoadYaw(kHeroCarZ - distance) + kHeroCarDriftYaw);

    auto localView = [&](const traffic::Pose& pose, float timeVal, float lagVal) {
        auto result = chase::View(pose, timeVal, lagVal);
        result.eye.z += distance;
        result.target.z += distance;
        return result;
    };

    const DriveView camera = shot ? localView(shot->hero.current, t, shot->lag) : DriveCamera(distance);
    const Float3 eye = camera.eye;
    const Float3 target = camera.target;
    const float fovDeg = 44.0f;
    const float rollDeg = -1.8f;

    const float aspect = (cfg.height > 0) ? ((float)cfg.width / (float)cfg.height) : (16.0f / 9.0f);
    const Mat4 view = BuildViewMatrixWithRoll(eye, target, rollDeg);
    const Mat4 proj = BuildPerspectiveMatrix(fovDeg * kPi / 180.0f, aspect, 0.15f, 520.0f);
    const Mat4 vp = MultiplyMatrix(view, proj);
    Mat4 ivp{};
    InvertMatrix(vp, ivp);

    std::memcpy(out.viewProj, vp.m, sizeof(float) * 16);
    std::memcpy(out.invViewProj, ivp.m, sizeof(float) * 16);

    DriveView prev{};
    if (shot) {
        prev = localView(shot->hero.previous, (float)std::max(0.0, clampedTime - traffic::kFixedDt), shot->previousLag);
    } else {
        prev = DriveCamera(distance - kStreetStep);
        prev.eye.z += kStreetStep;
        prev.target.z += kStreetStep;
    }
    const Mat4 prevView = BuildViewMatrixWithRoll(prev.eye, prev.target, rollDeg);
    const Mat4 prevVp = MultiplyMatrix(prevView, proj);
    std::memcpy(out.prevViewProj, prevVp.m, sizeof(float) * 16);

    out.camPosTime   = { eye.x, eye.y, eye.z, t };
    out.resAspect    = { (float)cfg.width, (float)cfg.height, 1.0f / (float)cfg.width, 1.0f / (float)cfg.height };
    out.corePosPower = { heroPos.x, 0.72f, heroPos.z, 1.0f };

    const Float3 arch0 = DrivePos(distance, StreetZ(-18.f, distance, 32.f), 1.5f, 8.2f);
    out.lightPos[0]   = { arch0.x, arch0.y, arch0.z, 48.0f };
    out.lightColor[0] = { 0.08f, 0.92f, 1.00f, 42.0f };

    const Float3 tailRoad = Add3(heroPos, RotateYLocal({ 0.0f, 0.55f, 4.20f }, heroYaw));
    out.lightPos[1]   = { tailRoad.x, tailRoad.y, tailRoad.z, 14.0f };
    out.lightColor[1] = { 1.00f, 0.12f, 0.38f, 14.0f };

    float lampZ = StreetZ(0.f, distance, 32.f);
    if (std::fabs(std::remainder(lampZ - distance + 32.f, 160.f)) < 1.f) lampZ -= 32.f;
    const Float3 lamp0 = DrivePos(distance, lampZ, 3.1f, 6.8f);
    out.lightPos[2]   = { lamp0.x, lamp0.y, lamp0.z, 32.0f };
    out.lightColor[2] = { 1.00f, 0.80f, 0.34f, 34.0f };

    const Float3 onc0 = DrivePos(distance, TrafficZ(-14.5f, -3.35f, distance), -3.35f, 1.2f);
    out.lightPos[3]   = { onc0.x, onc0.y, onc0.z, 30.0f };
    out.lightColor[3] = { 1.00f, 0.88f, 0.62f, 30.0f };

    out.dancerPos[0] = { heroPos.x, heroPos.y, heroPos.z, 1.0f };
    out.dancerPos[1] = { 0.0f, -100.0f, 0.0f, 0.0f };
    out.dancerPos[2] = { 0.0f, -100.0f, 0.0f, 0.0f };

    const float volStrength = (cfg.preset == Preset::Low) ? 0.75f : ((cfg.preset == Preset::Medium) ? 0.88f : 1.0f);
    out.stageParams      = { (float)(uint32_t)cfg.preset, cfg.noPaintReflection ? -1.0f : 0.0f, volStrength, distance };
    out.heroChromeSphere = { heroPos.x, 1.45f, heroPos.z - 1.55f, 1.0f };
    out.heroSatinSphere  = { 0.0f, -100.0f, 0.0f, 0.0f };
    out.heroGlassCube    = { 0.0f, -100.0f, 0.0f, 0.0f };
    out.heroGlassRot     = { 1.0f, 0.0f, 0.0f, 0.0f };
    out.heroRoseTorus    = { 0.0f, -100.0f, 0.0f, 0.0f };
    out.heroTorusParams  = { 1.0f, 0.0f, 0.0f, 0.0f };
    out.volLightDirPos   = { 34.0f, 36.0f, -185.0f, volStrength };
    out.stageCenter      = { heroPos.x, heroPos.y, heroPos.z, heroYaw };
    out.heroWaterSphere  = { 0.0f, 0.0f, 0.0f, 0.0f };
    out.cubePassParams   = { 0.0f, 1.0f, 0.0f, (float)(frame % 3u) };

    const Float3 camFwd = Norm3(Sub3(target, eye));
    const Float3 focusPt = { heroPos.x, 0.72f, heroPos.z };
    const float focusDist = std::clamp(Dot3(Sub3(focusPt, eye), camFwd), 2.0f, 30.0f);
    const float dofAperture = (cfg.preset == Preset::Low) ? 0.02f : ((cfg.preset == Preset::Medium) ? 0.03f : 0.045f);
    const float mbStrength = cfg.noMotion ? 0.0f : ((cfg.preset == Preset::Low) ? 0.16f : ((cfg.preset == Preset::Medium) ? 0.24f : 0.30f));
    const float anamStr = (cfg.preset == Preset::Low) ? 0.45f : ((cfg.preset == Preset::Medium) ? 0.72f : 1.05f);

    out.postParams0 = { focusDist, dofAperture, mbStrength, anamStr };
    out.postParams1 = { 0.0f, 0.15f, 520.0f, (float)(uint32_t)cfg.preset };

    const float blurScale = (cfg.preset == Preset::Low) ? 1.15f : 1.45f;
    out.bloomParams = { 1.24f, 0.34f, blurScale, 0.0012f };

    // Populate unified tail (offsets 640..1024)
    out.trafficOptions.x = cfg.trafficShadows ? 1.0f : 0.0f;
    out.trafficOptions.y = cfg.trafficLights ? 1.0f : 0.0f;
    out.trafficOptions.z = assets.usesRoadFilter ? 2.0f : (cfg.wetAsphalt ? 1.0f : 0.0f);
    out.trafficOptions.w = cfg.nightLight ? 1.0f : 0.0f;
    if (out.trafficOptions.w > 0.0f) {
        out.postParams0.w = 0.0f;
        out.bloomParams = { 1.38f, 0.235f, 0.81f, 0.0f };
    }

    out.driveMaterials.x = cfg.glassFacades ? 1.0f : 0.0f;
    out.driveMaterials.y = cfg.carFinish ? 1.0f : 0.0f;
    out.driveMaterials.z = (cfg.carFinish && !cfg.noCarBeads) ? 1.0f : 0.0f;
    out.driveMaterials.w = cfg.streetSurfaces ? 1.0f : 0.0f;

    const StreetTime* streetTime = EffectiveStreetTime(cfg);
    out.daylight = streetTime ? streetTime->light : StreetLight{};
    if (out.daylight.sun.w > 0.0f) {
        out.postParams0.w = 0.0f;
        out.bloomParams = { 1.65f, 0.045f, 0.76f, 0.0f };
        for (auto& light : out.lightColor) light.w *= out.daylight.surface.y;
    }

    out.displayParams = {
        (float)(uint32_t)cfg.displayMode,
        cfg.paperWhiteNits,
        cfg.maxNits,
        1.0f // sceneKind = 1 (S1 Street)
    };

    // Pack MotionPair structured buffer (t4)
    if (st->playback) {
        if (!PackTrafficMotionPairs(st->playback->cars, st->playback->shot.origin, runtime.motionPairs, out, outError)) {
            return false;
        }
    } else {
        PackLegacyNightMotionPairs(distance, runtime.motionPairs, out);
    }

    // Build per-frame dynamic instances
    runtime.dynamicInstances.resize(assets.geom.solidInstances.size());
    if (!runtime.dynamicInstances.empty()) {
        BuildDriveInstances(assets.geom, out, &runtime.motionPairs, runtime.dynamicInstances.data());
    }

    outInput.boneSetCount = 0;
    outInput.motionPairs = &runtime.motionPairs;
    outInput.solidInstancesOverride = &runtime.dynamicInstances;
    outInput.isStreetWorld = true;
    return true;
}

static bool S1StreamTick(const BenchConfig&, const SceneAssets&, double timeSec, uint32_t,
                         SceneRuntime& runtime, StreetStream::Batch& outBatch, std::string& outError) {
    outBatch = StreetStream::Batch{};
    auto* st = static_cast<S1State*>(runtime.state);
    if (!st) {
        outError = "S1 Street stream state not initialized";
        return false;
    }
    const uint32_t roadStep = st->playback ? st->playback->shot.RoadStep() : DriveStep(std::max(0.0, timeSec));
    if (roadStep / StreetTile::ticks > runtime.lastRoadStep / StreetTile::ticks + 1u) {
        outError = "The drive missed a complete road tile";
        return false;
    }
    outBatch = st->stream.Advance(roadStep);
    runtime.lastRoadStep = roadStep;
    runtime.streetUploads += outBatch.count;
    if (outBatch.stalled) runtime.streetWaits += 1u;
    return true;
}

} // namespace s1_detail

void BuildStreetCubemapFaceConstants(const FrameCB& mainCb, uint32_t cubeSize, FrameCB outFaces[6]) {
    using namespace s1_detail;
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
    const Mat4 proj = BuildPerspectiveMatrix(kPi * 0.5f, 1.0f, 0.25f, 380.0f);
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

void BuildDriveInstances(const SceneGeometry& scene, const FrameCB& frame,
                         const std::vector<nagi::vehicle::MotionPair>* motionPairs, void* dst) {
    using namespace s1_detail;
    const float distance = frame.stageParams.w;
    const Float3 hero{ frame.stageCenter.x, frame.stageCenter.y, frame.stageCenter.z };
    const float yaw = frame.stageCenter.w;
    auto* out = static_cast<unsigned char*>(dst);

    for (InstanceData id : scene.solidInstances) {
        const int mesh = (int)(id.extra.x < -0.5f ? -id.extra.x - 100.0f : id.extra.x);
        const float z0 = id.posScale.z;
        const float lat = id.posScale.x - RoadCenterX(z0);
        auto place = [&](Float3 p, float angle) {
            id.posScale = { p.x, p.y, p.z, id.posScale.w };
            id.rotPhase.x = angle;
        };

        if (mesh == 4 || mesh == 11) {
            place(hero, yaw);
        } else if (scene.simulatedTraffic && (mesh == 13 || (mesh == 5 && id.extra.y < 1.5f))) {
            const unsigned slot = (unsigned)id.extra.z - (mesh == 13 ? 1u : 2u);
            const size_t motionIdx = 1u + (size_t)slot;
            if (!motionPairs || motionIdx >= motionPairs->size()) {
                place({ 0.0f, -10000.0f, 0.0f }, 0.0f);
            } else {
                const nagi::vehicle::BodyPose& bp = (*motionPairs)[motionIdx].current;
                const float carYaw = std::atan2(-bp.xRow.z, bp.zRow.z);
                place({ bp.xRow.w, bp.yRow.w, bp.zRow.w }, carYaw);
                if (mesh == 5) {
                    id.extra.w = id.rotPhase.z = (bp.zRow.z < 0.0f) ? 1.0f : 0.0f;
                }
            }
        } else if (mesh == 13) {
            const auto pose = Pose((unsigned)id.extra.z, distance);
            place(pose.p, pose.yaw);
        } else if (mesh == 5 && id.extra.y < 1.5f) {
            const auto pose = Pose((unsigned)id.extra.z - 1u, distance);
            place(pose.p, pose.yaw);
        } else if (mesh == 1 && id.extra.y == 3.f && scene.streetWorld) {
            id.posScale.x = -118.f + 0.52f * (id.posScale.x + 102.f);
            id.posScale.z = z0 + (distance > 0.5f * kStreetMeters ? distance - kStreetMeters : distance);
        } else if (mesh == 5 && id.extra.y == 2.f) {
            const float origin = distance > 0.5f * kStreetMeters ? distance - kStreetMeters : distance;
            id.posScale.z = scene.streetWorld ? z0 + origin : 0.f;
        } else if (mesh == 3 && id.extra.y == 0.f) {
            const int rank = (int)id.rotPhase.y;
            const int base = (int)std::floor((distance - 2.f) / 32.f);
            const float z = StreetZ(-18.f, distance, 32.f) - 32.f * (float)rank;
            place(DrivePos(distance, z, 0.f, 0.f), RoadYaw(z - distance));
            id.extra.w = (float)((base + rank + 50) % 50);
            id.colorEmissive = ((base + rank) % 2 == 0) ? Float4{ 0.04f, 0.92f, 1.f, 1.f }
                                                        : Float4{ 1.f, 0.78f, 0.28f, 1.f };
        } else if (mesh == 3 && id.extra.y == 4.f) {
            const float z = StreetZ(z0, distance, 300.f);
            place(DrivePos(distance, z, 10.905f, 0.f), RoadYaw(z - distance));
        } else if (mesh == 3 || (mesh == 1 && id.extra.y < 2.5f)) {
            const float z = StreetZ(z0, distance, 320.0f);
            place(DrivePos(distance, z, lat, id.posScale.y), RoadYaw(z - distance) + id.rotPhase.x - RoadYaw(z0));
        } else if (mesh == 12) {
            const float baseZ = id.extra.z;
            const float side = id.extra.w;
            if (id.extra.y == 0.f) {
                const float z = StreetZ(baseZ, distance, 320.0f);
                place(Add3(DrivePos(distance, z, 0.f, 0.f), RotateYLocal({ side * 3.12f, 6.82f, 0.f }, RoadYaw(z - distance))), 0.f);
            } else if (id.extra.y == 1.f) {
                const float z = TrafficZ(baseZ, -1.f, distance);
                const float angle = RoadYaw(z - distance) + kPi;
                place(Add3(DrivePos(distance, z, id.rotPhase.z, 0.f), RotateYLocal({ side * 0.62f, 0.56f, -2.18f }, angle)), angle);
            } else {
                place(Add3(hero, RotateYLocal({ side * 0.68f, 0.50f, -2.16f }, yaw)), yaw);
            }
        }
        std::memcpy(out, &id, sizeof(id));
        out += sizeof(id);
    }
}

SceneDesc GetS1StreetSceneDesc() {
    return {
        SceneId::S1_Street,
        "s1",
        "S1 Street",
        true,
        4.5,
        15.0,
        s1_detail::S1BuildAssets,
        s1_detail::S1SeekAndWarmup,
        s1_detail::S1EvaluateFrame,
        s1_detail::S1StreamTick
    };
}

} // namespace nagi
