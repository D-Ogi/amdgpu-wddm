// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

#include "traffic_sim.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace nagi::traffic {

namespace {

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kHalfPi = 0.5 * kPi;
inline constexpr double kTwoPi = 2.0 * kPi;
inline constexpr double kPreSignalSec = 0.75;
inline constexpr double kIndicatorPeriodSec = 1.0 / 1.5; // 1.5 Hz blink rate
inline constexpr double kHeroStartZ = -2.20;

inline double Clamp(double v, double lo, double hi) noexcept {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline double WrapPeriodFast(double x, double period, double invPeriod) noexcept {
    return x - period * std::floor(x * invPeriod + 0.5);
}

inline double WrapAnglePi(double a) noexcept {
    return a - kTwoPi * std::floor(a * (1.0 / kTwoPi) + 0.5);
}

// Deterministic range-reduced minimax/Taylor sin+cos accurate to < 2e-10 across all real x.
inline void FastSinCos(double x, double& outSin, double& outCos) noexcept {
    const double qd = std::floor(x * (2.0 / kPi) + 0.5);
    const double r = x - qd * kHalfPi;
    const double r2 = r * r;
    const double s0 = r * (1.0 + r2 * (-1.0 / 6.0 + r2 * (1.0 / 120.0 + r2 * (-1.0 / 5040.0 +
                      r2 * (1.0 / 362880.0 - r2 * (1.0 / 39916800.0))))));
    const double c0 = 1.0 + r2 * (-0.5 + r2 * (1.0 / 24.0 + r2 * (-1.0 / 720.0 +
                      r2 * (1.0 / 40320.0 - r2 * (1.0 / 3628800.0)))));
    const auto quad = static_cast<int>(static_cast<std::int64_t>(qd) & 3);
    switch (quad) {
        case 0:  outSin =  s0; outCos =  c0; break;
        case 1:  outSin =  c0; outCos = -s0; break;
        case 2:  outSin = -s0; outCos = -c0; break;
        default: outSin = -c0; outCos =  s0; break;
    }
}

inline double FastAtanSmall(double t) noexcept {
    const double t2 = t * t;
    return t * (1.0 + t2 * (-1.0 / 3.0 + t2 * (1.0 / 5.0 + t2 * (-1.0 / 7.0 +
           t2 * (1.0 / 9.0 + t2 * (-1.0 / 11.0 + t2 * (1.0 / 13.0 - t2 * (1.0 / 15.0))))))));
}

inline double FastAtan(double x) noexcept {
    const double ax = std::abs(x);
    double r = 0.0;
    if (ax <= 0.41421356237309505) {
        r = FastAtanSmall(ax);
    } else if (ax <= 2.41421356237309505) {
        r = (0.25 * kPi) + FastAtanSmall((ax - 1.0) / (ax + 1.0));
    } else {
        r = kHalfPi - FastAtanSmall(1.0 / ax);
    }
    return (x < 0.0) ? -r : r;
}

inline double FastAtan2(double y, double x) noexcept {
    if (x > 0.0) {
        return FastAtan(y / x);
    }
    if (x < 0.0) {
        return (y >= 0.0) ? (FastAtan(y / x) + kPi) : (FastAtan(y / x) - kPi);
    }
    return (y > 0.0) ? kHalfPi : ((y < 0.0) ? -kHalfPi : 0.0);
}

inline std::uint64_t SplitMix64(std::uint64_t& x) noexcept {
    std::uint64_t z = (x += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

inline std::uint64_t RotL64(std::uint64_t x, int k) noexcept {
    return (x << k) | (x >> (64 - k));
}

// Physical specifications for all 11 vehicle models.
// Order strictly matches enum class Model in traffic_state.h.
inline constexpr std::array<VehicleSpec, 11> kVehicleSpecs = {{
    // GT (Hero): wheelbase 2.72 m, wheelRadius 0.345 m, halfTrack 0.86 m,
    // front -2.29 m, rear +2.28 m (length 4.57 m), width incl. mirrors 2.45 m.
    { 4.57, 2.29, 2.28, 2.45, 2.72, 0.86, 0.345, 4.8, 3.8, 9.5, 2.10, 0.34, 0.0045, 0.0055, 0.11, 0.11 },
    // SilverCoupe
    { 4.52, 2.26, 2.26, 2.12, 2.69, 0.80, 0.335, 3.8, 3.4, 8.8, 1.90, 0.34, 0.0055, 0.0065, 0.11, 0.11 },
    // OrangeSUV
    { 4.82, 2.42, 2.40, 2.22, 2.86, 0.84, 0.385, 2.9, 3.0, 8.0, 1.50, 0.32, 0.0085, 0.0085, 0.14, 0.14 },
    // Classic
    { 4.64, 2.34, 2.30, 2.06, 2.74, 0.77, 0.330, 2.6, 2.8, 7.5, 1.35, 0.28, 0.0100, 0.0095, 0.13, 0.13 },
    // YellowCoupe (high-performance twin-turbo coupe with carbon-ceramic brakes)
    { 4.46, 2.24, 2.22, 2.14, 2.65, 0.81, 0.340, 9.5, 8.0, 10.5, 2.00, 0.35, 0.0050, 0.0060, 0.11, 0.11 },
    // DarkSUV
    { 4.90, 2.46, 2.44, 2.24, 2.92, 0.85, 0.390, 2.8, 3.0, 8.0, 1.45, 0.32, 0.0088, 0.0088, 0.14, 0.14 },
    // Sedan
    { 4.74, 2.38, 2.36, 2.10, 2.80, 0.79, 0.335, 3.0, 3.1, 8.4, 1.60, 0.33, 0.0070, 0.0075, 0.12, 0.12 },
    // Van
    { 5.25, 2.58, 2.67, 2.30, 3.20, 0.86, 0.370, 2.1, 2.6, 7.2, 1.35, 0.34, 0.0105, 0.0095, 0.14, 0.14 },
    // Hatchback
    { 4.22, 2.12, 2.10, 2.04, 2.60, 0.76, 0.315, 2.8, 3.2, 8.5, 1.65, 0.33, 0.0072, 0.0078, 0.12, 0.12 },
    // Estate
    { 4.86, 2.40, 2.46, 2.12, 2.85, 0.80, 0.340, 2.9, 3.1, 8.3, 1.55, 0.33, 0.0075, 0.0078, 0.12, 0.12 },
    // Pickup
    { 5.42, 2.68, 2.74, 2.34, 3.34, 0.88, 0.405, 2.5, 2.7, 7.4, 1.40, 0.30, 0.0095, 0.0090, 0.15, 0.15 },
}};

struct SpecDerived {
    double invWheelRadius;
    double invTwoSqrtAB;
    double omegaS2;
    double cS;
};

const std::array<SpecDerived, 11>& GetSpecDerivedTable() noexcept {
    static const std::array<SpecDerived, 11> kDerived = []() {
        std::array<SpecDerived, 11> t{};
        for (std::size_t i = 0; i < 11; ++i) {
            const auto& s = kVehicleSpecs[i];
            const double wS = kTwoPi * s.suspFreqHz;
            t[i].invWheelRadius = 1.0 / s.wheelRadius;
            t[i].invTwoSqrtAB = 1.0 / (2.0 * std::sqrt(s.maxAccel * s.comfDecel));
            t[i].omegaS2 = wS * wS;
            t[i].cS = 2.0 * s.suspDamp * wS;
        }
        return t;
    }();
    return kDerived;
}

inline const SpecDerived& GetSpecDerived(Model model) noexcept {
    const auto idx = static_cast<std::size_t>(model);
    const auto& table = GetSpecDerivedTable();
    return table[(idx < table.size()) ? idx : 0];
}

inline double RoadCenterXOnly(const RoadProfile& road, double z) noexcept {
    if (road.periodMeters <= 0.0 || (road.bendAmp1 == 0.0 && road.bendAmp2 == 0.0)) {
        return 0.0;
    }
    const double invP = 1.0 / road.periodMeters;
    const double zp = WrapPeriodFast(z, road.periodMeters, invP);
    double x = 0.0;
    if (road.bendAmp1 != 0.0) {
        const double k1 = (kTwoPi * road.bendCycles1) * invP;
        const double a1 = (road.bendPhase1 == 0.0) ? (zp * k1) : (zp * k1 + road.bendPhase1);
        x += road.bendAmp1 * std::sin(a1);
    }
    if (road.bendAmp2 != 0.0) {
        const double k2 = (kTwoPi * road.bendCycles2) * invP;
        x += road.bendAmp2 * std::sin(zp * k2);
    }
    return x;
}

inline double RoadHeightAt(const RoadProfile& road, double z, double lat, double* outMacroGrade = nullptr) noexcept {
    double h = road.gradeSlope * (-z);
    double grade = road.gradeSlope;

    if (road.hillWavelength > 0.0 && road.hillAmp != 0.0) {
        const double invW = 1.0 / road.hillWavelength;
        const double kh = kTwoPi * invW;
        const double negZ = WrapPeriodFast(-z, road.hillWavelength, invW);
        const double arg = negZ * kh + road.hillPhase;
        h += road.hillAmp * std::cos(arg);
        grade += -road.hillAmp * kh * std::sin(arg);
    }
    if (road.undulationWavelength1 > 0.0 && road.undulationAmp1 != 0.0) {
        const double invW = 1.0 / road.undulationWavelength1;
        const double kw1 = kTwoPi * invW;
        const double zp1 = WrapPeriodFast(z, road.undulationWavelength1, invW);
        h += road.undulationAmp1 * std::sin(zp1 * kw1);
        grade -= road.undulationAmp1 * kw1 * std::cos(zp1 * kw1);
    }
    if (road.undulationWavelength2 > 0.0 && road.undulationAmp2 != 0.0) {
        const double invW = 1.0 / road.undulationWavelength2;
        const double kw2 = kTwoPi * invW;
        const double zp2 = WrapPeriodFast(z, road.undulationWavelength2, invW);
        h += road.undulationAmp2 * std::cos(zp2 * kw2 + 0.7);
        grade += road.undulationAmp2 * kw2 * std::sin(zp2 * kw2 + 0.7);
    }
    if (road.microTextureAmp != 0.0) {
        const double zp3 = WrapPeriodFast(z, 27.0, 1.0 / 27.0);
        h += road.microTextureAmp * std::sin(zp3 * (kTwoPi / 27.0) + lat * 0.45);
    }
    if (road.jointSpacing > 0.0 && road.jointHalfWidth > 0.0 && road.jointDepth != 0.0) {
        const double s = z - road.jointOffset;
        const double d = WrapPeriodFast(s, road.jointSpacing, 1.0 / road.jointSpacing);
        const double u = d / road.jointHalfWidth;
        if (std::abs(u) < 1.0) {
            h += road.jointDepth * 0.5 * (1.0 + std::cos(kPi * u));
        }
    }
    if (outMacroGrade != nullptr) {
        *outMacroGrade = grade;
    }
    return h;
}

} // namespace

const VehicleSpec& GetVehicleSpec(Model model) noexcept {
    const auto idx = static_cast<std::size_t>(model);
    if (idx < kVehicleSpecs.size()) {
        return kVehicleSpecs[idx];
    }
    return kVehicleSpecs[0];
}

RoadProfile RoadProfile::Scene1NightDrive() {
    RoadProfile rp{};
    rp.periodMeters = 1600.0;
    rp.bendAmp1 = 16.0;
    rp.bendCycles1 = 3.0;
    rp.bendPhase1 = 0.0;
    rp.bendAmp2 = 4.5;
    rp.bendCycles2 = 7.0;
    rp.gradeSlope = 0.0;
    rp.hillAmp = 0.0;
    rp.hillWavelength = 0.0;
    rp.hillPhase = 0.0;
    rp.undulationAmp1 = 0.011;
    rp.undulationWavelength1 = 96.0;
    rp.undulationAmp2 = 0.004;
    rp.undulationWavelength2 = 41.0;
    rp.microTextureAmp = 0.0015;
    rp.jointSpacing = 32.0;
    rp.jointOffset = -18.0;
    rp.jointHalfWidth = 0.175;
    rp.jointDepth = -0.022;
    rp.lanes = {
        {  3.35, 3.70, -1, 32.0, false, false },
        {  7.05, 3.70, -1, 34.0, false, false },
        { -3.35, 3.70, +1, 29.0, false, false },
        { -7.05, 3.70, +1, 25.0, false, false },
    };
    return rp;
}

RoadProfile RoadProfile::Scene2Overpass() {
    RoadProfile rp{};
    rp.periodMeters = 1800.0;
    rp.bendAmp1 = 10.0;
    rp.bendCycles1 = 2.0;
    rp.bendPhase1 = 0.0;
    rp.bendAmp2 = 2.0;
    rp.bendCycles2 = 5.0;
    rp.undulationAmp1 = 0.008;
    rp.undulationWavelength1 = 80.0;
    rp.undulationAmp2 = 0.003;
    rp.undulationWavelength2 = 36.0;
    rp.microTextureAmp = 0.0012;
    rp.jointSpacing = 24.0;
    rp.jointOffset = -12.0;
    rp.jointHalfWidth = 0.16;
    rp.jointDepth = -0.018;
    rp.lanes = {
        {  1.85, 3.60, -1, 23.0, false, false },
        {  5.45, 3.60, -1, 21.5, false, false },
        { -1.85, 3.60, +1, 21.0, false, false },
        { -5.45, 3.60, +1, 19.0, false, false },
    };
    return rp;
}

RoadProfile RoadProfile::Scene3BayCoast() {
    RoadProfile rp{};
    rp.periodMeters = 1200.0;
    rp.bendAmp1 = 165.0;
    rp.bendCycles1 = 1.0;
    rp.bendPhase1 = 2.05;
    rp.bendAmp2 = 0.0;
    rp.bendCycles2 = 1.0;
    rp.hillAmp = 2.4;
    rp.hillWavelength = 700.0;
    rp.hillPhase = 0.30;
    rp.undulationAmp1 = 0.009;
    rp.undulationWavelength1 = 88.0;
    rp.undulationAmp2 = 0.003;
    rp.undulationWavelength2 = 42.0;
    rp.microTextureAmp = 0.0012;
    rp.jointSpacing = 30.0;
    rp.jointOffset = -15.0;
    rp.jointHalfWidth = 0.17;
    rp.jointDepth = -0.020;
    rp.lanes = {
        { -4.00, 4.00, -1, 29.0, false, false },
        {  0.00, 4.00, -1, 26.5, false, false },
        {  4.00, 4.00, -1, 23.0, false, false },
    };
    return rp;
}

RoadProfile RoadProfile::Scene4PanningBoulevard() {
    RoadProfile rp{};
    rp.periodMeters = 0.0;
    rp.bendAmp1 = 0.0;
    rp.bendAmp2 = 0.0;
    rp.undulationAmp1 = 0.007;
    rp.undulationWavelength1 = 72.0;
    rp.undulationAmp2 = 0.003;
    rp.undulationWavelength2 = 31.0;
    rp.microTextureAmp = 0.0015;
    rp.jointSpacing = 28.0;
    rp.jointOffset = -14.0;
    rp.jointHalfWidth = 0.16;
    rp.jointDepth = -0.015;
    rp.lanes = {
        {  1.85, 3.70, -1, 24.5, false, false },
        {  5.55, 3.70, -1, 22.0, false, false },
        { -1.85, 3.70, +1, 24.0, false, false },
        { -5.55, 3.70, +1, 21.0, false, false },
    };
    return rp;
}

RoadProfile RoadProfile::Scene5SfHill() {
    RoadProfile rp{};
    rp.periodMeters = 0.0;
    rp.bendAmp1 = 0.0;
    rp.bendAmp2 = 0.0;
    rp.hillAmp = 6.0;
    rp.hillWavelength = 340.0;
    rp.hillPhase = 0.90;
    rp.undulationAmp1 = 0.006;
    rp.undulationWavelength1 = 64.0;
    rp.undulationAmp2 = 0.002;
    rp.undulationWavelength2 = 29.0;
    rp.microTextureAmp = 0.0018;
    rp.jointSpacing = 22.0;
    rp.jointOffset = -11.0;
    rp.jointHalfWidth = 0.15;
    rp.jointDepth = -0.014;
    rp.lanes = {
        {  1.85, 3.70, -1, 18.5, false, false },
        {  5.55, 3.70, -1, 17.5, false, false },
        { -1.85, 3.70, +1, 18.0, false, false },
        { -5.55, 3.70, +1, 16.5, false, false },
        {  8.85, 2.60, -1,  0.0, false, true  },
        { -8.85, 2.60, +1,  0.0, false, true  },
    };
    return rp;
}

RoadProfile RoadProfile::Scene6Intersection() {
    RoadProfile rp{};
    rp.periodMeters = 0.0;
    rp.bendAmp1 = 0.0;
    rp.bendAmp2 = 0.0;
    rp.undulationAmp1 = 0.004;
    rp.undulationWavelength1 = 60.0;
    rp.undulationAmp2 = 0.002;
    rp.undulationWavelength2 = 27.0;
    rp.microTextureAmp = 0.0010;
    rp.jointSpacing = 26.0;
    rp.jointOffset = -13.0;
    rp.jointHalfWidth = 0.15;
    rp.jointDepth = -0.012;
    rp.hasIntersection = true;
    rp.stopBarDist = 12.0;
    rp.greenDurationSec = 9.0;
    rp.amberDurationSec = 2.5;
    rp.allRedDurationSec = 2.0;
    rp.lanes = {
        {  1.85, 3.70, -1, 14.5, false, false },
        {  5.55, 3.70, -1, 14.5, false, false },
        { -1.85, 3.70, +1, 14.5, false, false },
        { -5.55, 3.70, +1, 14.5, false, false },
        {  1.85, 3.70, +1, 14.5, true,  false },
        {  5.55, 3.70, +1, 14.5, true,  false },
        { -1.85, 3.70, -1, 14.5, true,  false },
        { -5.55, 3.70, -1, 14.5, true,  false },
    };
    return rp;
}

RoadProfile RoadProfile::ForScene(SceneId scene) {
    switch (scene) {
        case SceneId::Scene1Bridge:           return Scene1NightDrive();
        case SceneId::Scene2Overpass:         return Scene2Overpass();
        case SceneId::Scene3BayCoast:         return Scene3BayCoast();
        case SceneId::Scene4PanningBoulevard: return Scene4PanningBoulevard();
        case SceneId::Scene5SfHill:           return Scene5SfHill();
        case SceneId::Scene6Intersection:     return Scene6Intersection();
    }
    return Scene1NightDrive();
}

Config Config::ForScene(SceneId scene, std::uint64_t seed) {
    Config cfg{};
    cfg.scene = scene;
    cfg.seed = seed;
    cfg.road = RoadProfile::ForScene(scene);
    cfg.enableRecycling = true;
    switch (scene) {
        case SceneId::Scene1Bridge:
            cfg.warmupSec = 3.0;
            cfg.nightLights = true;
            break;
        case SceneId::Scene2Overpass:
        case SceneId::Scene3BayCoast:
        case SceneId::Scene4PanningBoulevard:
        case SceneId::Scene5SfHill:
            cfg.warmupSec = 2.0;
            cfg.nightLights = false;
            break;
        case SceneId::Scene6Intersection:
            cfg.warmupSec = 0.0;
            cfg.nightLights = false;
            break;
    }
    return cfg;
}

RoadSample SampleRoad(const RoadProfile& road, double z, double lat) noexcept {
    RoadSample out{};
    if (road.periodMeters > 0.0 && (road.bendAmp1 != 0.0 || road.bendAmp2 != 0.0)) {
        const double invP = 1.0 / road.periodMeters;
        const double zp = WrapPeriodFast(z, road.periodMeters, invP);
        double d2x = 0.0;
        if (road.bendAmp1 != 0.0) {
            const double k1 = (kTwoPi * road.bendCycles1) * invP;
            const double a1 = (road.bendPhase1 == 0.0) ? (zp * k1) : (zp * k1 + road.bendPhase1);
            const double s1 = std::sin(a1);
            const double c1 = std::cos(a1);
            out.centerX += road.bendAmp1 * s1;
            out.slope += road.bendAmp1 * k1 * c1;
            d2x -= road.bendAmp1 * k1 * k1 * s1;
        }
        if (road.bendAmp2 != 0.0) {
            const double k2 = (kTwoPi * road.bendCycles2) * invP;
            const double s2 = std::sin(zp * k2);
            const double c2 = std::cos(zp * k2);
            out.centerX += road.bendAmp2 * s2;
            out.slope += road.bendAmp2 * k2 * c2;
            d2x -= road.bendAmp2 * k2 * k2 * s2;
        }
        out.yaw = -std::atan(out.slope);
        const double denom = 1.0 + out.slope * out.slope;
        out.curvature = d2x / (denom * std::sqrt(denom));
    }
    out.worldX = out.centerX + lat;
    out.height = RoadHeightAt(road, z, lat, &out.grade);
    return out;
}

IntersectionSignalState SampleIntersectionSignals(const RoadProfile& road, double t_seconds) noexcept {
    IntersectionSignalState out{};
    std::memset(&out, 0, sizeof(out));
    if (!road.hasIntersection) {
        return out;
    }
    const double g = std::max(1.0, road.greenDurationSec);
    const double amb = std::max(0.5, road.amberDurationSec);
    const double ar = std::max(0.5, road.allRedDurationSec);
    const double halfCycle = g + amb + ar;
    const double period = 2.0 * halfCycle;
    const double t = std::fmod(std::max(0.0, t_seconds), period);
    const double pedFlashLead = std::min(3.0, g * 0.4);

    out.has_signals = true;
    out.cycle_time_s = static_cast<float>(t);

    if (t < g) {
        const double rem = g - t;
        out.ns_vehicle = SignalColor::Green;
        out.ew_vehicle = SignalColor::Red;
        out.ns_ped = (rem > pedFlashLead) ? PedSignalState::Walk : PedSignalState::FlashingDontWalk;
        out.ew_ped = PedSignalState::DontWalk;
        out.phase_remaining_s = static_cast<float>(rem);
    } else if (t < g + amb) {
        out.ns_vehicle = SignalColor::Amber;
        out.ew_vehicle = SignalColor::Red;
        out.ns_ped = PedSignalState::DontWalk;
        out.ew_ped = PedSignalState::DontWalk;
        out.phase_remaining_s = static_cast<float>((g + amb) - t);
    } else if (t < halfCycle) {
        out.ns_vehicle = SignalColor::Red;
        out.ew_vehicle = SignalColor::Red;
        out.ns_ped = PedSignalState::DontWalk;
        out.ew_ped = PedSignalState::DontWalk;
        out.phase_remaining_s = static_cast<float>(halfCycle - t);
    } else if (t < halfCycle + g) {
        const double rem = (halfCycle + g) - t;
        out.ns_vehicle = SignalColor::Red;
        out.ew_vehicle = SignalColor::Green;
        out.ns_ped = PedSignalState::DontWalk;
        out.ew_ped = (rem > pedFlashLead) ? PedSignalState::Walk : PedSignalState::FlashingDontWalk;
        out.phase_remaining_s = static_cast<float>(rem);
    } else if (t < halfCycle + g + amb) {
        out.ns_vehicle = SignalColor::Red;
        out.ew_vehicle = SignalColor::Amber;
        out.ns_ped = PedSignalState::DontWalk;
        out.ew_ped = PedSignalState::DontWalk;
        out.phase_remaining_s = static_cast<float>((halfCycle + g + amb) - t);
    } else {
        out.ns_vehicle = SignalColor::Red;
        out.ew_vehicle = SignalColor::Red;
        out.ns_ped = PedSignalState::DontWalk;
        out.ew_ped = PedSignalState::DontWalk;
        out.phase_remaining_s = static_cast<float>(period - t);
    }
    return out;
}

IntersectionSignalState SampleIntersectionSignals(SceneId scene, double t_seconds) noexcept {
    if (scene != SceneId::Scene6Intersection) {
        IntersectionSignalState out{};
        std::memset(&out, 0, sizeof(out));
        return out;
    }
    return SampleIntersectionSignals(RoadProfile::Scene6Intersection(), t_seconds);
}

void TrafficSim::Rng::Seed(std::uint64_t seed) noexcept {
    std::uint64_t x = seed ^ 0xA5A55A5AF00DBABEU;
    for (auto& v : s) {
        v = SplitMix64(x);
    }
}

std::uint64_t TrafficSim::Rng::NextU64() noexcept {
    const std::uint64_t result = RotL64(s[1] * 5ULL, 7) * 9ULL;
    const std::uint64_t t = s[1] << 17;
    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = RotL64(s[3], 45);
    return result;
}

std::uint32_t TrafficSim::Rng::NextU32() noexcept {
    return static_cast<std::uint32_t>(NextU64() >> 32);
}

double TrafficSim::Rng::NextUnit() noexcept {
    return static_cast<double>(NextU64() >> 11) * (1.0 / 9007199254740992.0);
}

double TrafficSim::Rng::NextRange(double lo, double hi) noexcept {
    return lo + (hi - lo) * NextUnit();
}

void TrafficSim::BuildRoadCache() noexcept {
    const RoadProfile& r = config_.road;
    RoadCache c{};
    c.hasBend1 = (r.periodMeters > 0.0 && r.bendAmp1 != 0.0);
    c.hasBend2 = (r.periodMeters > 0.0 && r.bendAmp2 != 0.0);
    c.hasBend = c.hasBend1 || c.hasBend2;
    if (r.periodMeters > 0.0) {
        c.invPeriod = 1.0 / r.periodMeters;
        c.k1 = (kTwoPi * r.bendCycles1) * c.invPeriod;
        c.k2 = (kTwoPi * r.bendCycles2) * c.invPeriod;
        c.k1Sq = c.k1 * c.k1;
        c.k2Sq = c.k2 * c.k2;
    }
    c.hasHill = (r.hillWavelength > 0.0 && r.hillAmp != 0.0);
    if (c.hasHill) {
        c.invHillW = 1.0 / r.hillWavelength;
        c.kh = kTwoPi * c.invHillW;
    }
    c.hasUndul1 = (r.undulationWavelength1 > 0.0 && r.undulationAmp1 != 0.0);
    if (c.hasUndul1) {
        c.invUndul1 = 1.0 / r.undulationWavelength1;
        c.kw1 = kTwoPi * c.invUndul1;
    }
    c.hasUndul2 = (r.undulationWavelength2 > 0.0 && r.undulationAmp2 != 0.0);
    if (c.hasUndul2) {
        c.invUndul2 = 1.0 / r.undulationWavelength2;
        c.kw2 = kTwoPi * c.invUndul2;
    }
    c.hasMicro = (r.microTextureAmp != 0.0);
    c.invMicro27 = 1.0 / 27.0;
    c.kwMicro = kTwoPi * c.invMicro27;
    c.hasJoints = (r.jointSpacing > 0.0 && r.jointHalfWidth > 0.0 && r.jointDepth != 0.0);
    if (c.hasJoints) {
        c.invJointSpacing = 1.0 / r.jointSpacing;
        c.invJointHalfW = 1.0 / r.jointHalfWidth;
    }
    roadCache_ = c;
}

double TrafficSim::EvalMacroHeightFast(double z, double* outMacroGrade, double* outMacroCurvZ) const noexcept {
    const RoadProfile& r = config_.road;
    const RoadCache& c = roadCache_;
    double h = r.gradeSlope * (-z);
    double grade = r.gradeSlope;
    double curvZ = 0.0;

    if (c.hasHill) {
        const double negZ = WrapPeriodFast(-z, r.hillWavelength, c.invHillW);
        const double arg = negZ * c.kh + r.hillPhase;
        double sh = 0.0, ch = 0.0;
        FastSinCos(arg, sh, ch);
        const double hHill = r.hillAmp * ch;
        h += hHill;
        grade += -r.hillAmp * c.kh * sh;
        curvZ = -(c.kh * c.kh) * hHill;
    }
    if (c.hasUndul1) {
        const double zp1 = WrapPeriodFast(z, r.undulationWavelength1, c.invUndul1);
        double s1 = 0.0, c1 = 0.0;
        FastSinCos(zp1 * c.kw1, s1, c1);
        h += r.undulationAmp1 * s1;
        grade -= r.undulationAmp1 * c.kw1 * c1;
    }
    if (c.hasUndul2) {
        const double zp2 = WrapPeriodFast(z, r.undulationWavelength2, c.invUndul2);
        double s2 = 0.0, c2 = 0.0;
        FastSinCos(zp2 * c.kw2 + 0.7, s2, c2);
        h += r.undulationAmp2 * c2;
        grade += r.undulationAmp2 * c.kw2 * s2;
    }
    if (outMacroGrade != nullptr) {
        *outMacroGrade = grade;
    }
    if (outMacroCurvZ != nullptr) {
        *outMacroCurvZ = curvZ;
    }
    return h;
}

double TrafficSim::EvalJointFast(double z) const noexcept {
    if (!roadCache_.hasJoints) {
        return 0.0;
    }
    const RoadProfile& r = config_.road;
    const double s = z - r.jointOffset;
    const double d = WrapPeriodFast(s, r.jointSpacing, roadCache_.invJointSpacing);
    const double u = d * roadCache_.invJointHalfW;
    if (std::abs(u) < 1.0) {
        double su = 0.0, cu = 0.0;
        FastSinCos(kPi * u, su, cu);
        return r.jointDepth * 0.5 * (1.0 + cu);
    }
    return 0.0;
}

RoadSample TrafficSim::SampleRoadFast(double z, double lat, double* outMacroCurvZ) const noexcept {
    const RoadProfile& r = config_.road;
    const RoadCache& c = roadCache_;
    RoadSample out{};
    if (c.hasBend) {
        const double zp = WrapPeriodFast(z, r.periodMeters, c.invPeriod);
        double d2x = 0.0;
        if (c.hasBend1) {
            const double a1 = (r.bendPhase1 == 0.0) ? (zp * c.k1) : (zp * c.k1 + r.bendPhase1);
            double s1 = 0.0, c1 = 0.0;
            FastSinCos(a1, s1, c1);
            out.centerX += r.bendAmp1 * s1;
            out.slope += r.bendAmp1 * c.k1 * c1;
            d2x -= r.bendAmp1 * c.k1Sq * s1;
        }
        if (c.hasBend2) {
            double s2 = 0.0, c2 = 0.0;
            FastSinCos(zp * c.k2, s2, c2);
            out.centerX += r.bendAmp2 * s2;
            out.slope += r.bendAmp2 * c.k2 * c2;
            d2x -= r.bendAmp2 * c.k2Sq * s2;
        }
        out.yaw = -FastAtan(out.slope);
        const double denom = 1.0 + out.slope * out.slope;
        out.curvature = d2x / (denom * std::sqrt(denom));
    }
    out.worldX = out.centerX + lat;
    out.height = EvalMacroHeightFast(z, &out.grade, outMacroCurvZ);
    return out;
}

void TrafficSim::InitScratchBuffers() {
    const std::size_t n = agents_.size();
    const std::size_t laneCount = config_.road.lanes.size();

    published_.resize(n);
    for (auto& snap : history_) {
        snap.valid = false;
        snap.tick = 0;
        snap.entries.resize(n);
    }
    scratchAccels_.assign(n, 0.0);
    scratchLeaderGaps_.assign(n, std::numeric_limits<double>::infinity());
    scratchLeaderSpeeds_.assign(n, 0.0);
    scratchStopBarGaps_.assign(n, std::numeric_limits<double>::infinity());

    laneBuckets_.resize(laneCount);
    parkedBuckets_.resize(laneCount);
    for (std::size_t l = 0; l < laneCount; ++l) {
        laneBuckets_[l].clear();
        laneBuckets_[l].reserve(n);
        parkedBuckets_[l].clear();
        parkedBuckets_[l].reserve(n);
    }

    heroIdx_ = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (agents_[i].id == kHeroId || agents_[i].isHero) {
            heroIdx_ = i;
            break;
        }
    }
}

void TrafficSim::BuildLaneBuckets() noexcept {
    for (auto& b : laneBuckets_) {
        b.clear();
    }
    for (auto& b : parkedBuckets_) {
        b.clear();
    }
    const std::size_t n = agents_.size();
    for (std::size_t i = 0; i < n; ++i) {
        const AgentState& a = agents_[i];
        const auto cur = static_cast<std::size_t>(a.currentLane);
        if (a.isParked) {
            parkedBuckets_[cur].push_back(i);
            continue;
        }
        laneBuckets_[cur].push_back(i);
        if (a.lcState != LaneChangeState::None && a.targetLane != a.currentLane) {
            laneBuckets_[static_cast<std::size_t>(a.targetLane)].push_back(i);
        }
    }
}

TrafficSim::TrafficSim() {
    Reset(Config{});
}

TrafficSim::TrafficSim(const Config& config) {
    Reset(config);
}

void TrafficSim::Reset() {
    Reset(Config{});
}

void TrafficSim::Reset(const Config& config) {
    config_ = config;
    if (config_.road.lanes.empty()) {
        config_.road = RoadProfile::ForScene(config_.scene);
    }
    BuildRoadCache();
    rng_.Seed(config_.seed);
    agents_.clear();
    tick_ = 0;
    simClock_ = 0.0;
    nextVehicleId_ = 1;

    if (!config_.customVehicles.empty()) {
        InitCustom();
    } else {
        switch (config_.scene) {
            case SceneId::Scene1Bridge:           InitScene1(); break;
            case SceneId::Scene2Overpass:         InitScene2(); break;
            case SceneId::Scene3BayCoast:         InitScene3(); break;
            case SceneId::Scene4PanningBoulevard: InitScene4(); break;
            case SceneId::Scene5SfHill:           InitScene5(); break;
            case SceneId::Scene6Intersection:     InitScene6(); break;
        }
    }

    InitScratchBuffers();

    const int warmupTicks = (config_.warmupSec > 0.0)
        ? static_cast<int>(std::llround(config_.warmupSec * static_cast<double>(kFixedHz)))
        : 0;

    if (warmupTicks > 0) {
        simClock_ = -static_cast<double>(warmupTicks) * kFixedDt;
        for (int i = 0; i < warmupTicks; ++i) {
            StepInternal(true);
        }
    }

    // Establish clean t = 0.0 s state with previous == current (reset contract).
    tick_ = 0;
    simClock_ = 0.0;
    for (auto& a : agents_) {
        a.prevPose = a.currentPose;
        a.discontinuity = true;
    }
    RebuildPublished();
    RecordSnapshot();
}

double TrafficSim::ComputeWarmupStartZ(double targetZ, double speed, double durationSec) const noexcept {
    if (durationSec <= 0.0 || speed == 0.0) {
        return targetZ;
    }
    const int steps = static_cast<int>(std::llround(durationSec * static_cast<double>(kFixedHz)));
    if (!roadCache_.hasBend) {
        return targetZ + speed * static_cast<double>(steps) * kFixedDt;
    }
    double z = targetZ;
    for (int i = 0; i < steps; ++i) {
        double zPrev = z;
        for (int it = 0; it < 2; ++it) {
            const RoadSample rs = SampleRoadFast(zPrev, 0.0);
            const double invArc = 1.0 / std::sqrt(1.0 + rs.slope * rs.slope);
            zPrev = z + speed * kFixedDt * invArc;
        }
        z = zPrev;
    }
    return z;
}

void TrafficSim::InitScene1() {
    const double warmup = std::max(0.0, config_.warmupSec);
    const double jitterZ = rng_.NextRange(-1.2, 1.2);
    const double jitterV = rng_.NextRange(-0.25, 0.25);

    auto addVehicle = [&](std::uint32_t id, Model model, int lane, double targetZAtT0,
                          double speed, double desiredSpeed, bool isHero,
                          bool allowLC, bool allowRecycle, double wanderAmp,
                          double headway) {
        AgentState a{};
        a.id = id;
        a.model = model;
        a.appearanceSeed = rng_.NextU32();
        a.isHero = isHero;
        a.allowLaneChange = allowLC;
        a.allowRecycle = allowRecycle;
        a.currentLane = lane;
        a.targetLane = lane;
        const LaneSpec& ls = config_.road.lanes[static_cast<std::size_t>(lane)];
        a.direction = ls.direction;
        a.isCrossAxis = ls.isCrossAxis;
        a.isParked = ls.isParked;
        const double signedSpeed = (a.direction < 0) ? speed : -speed;
        a.z = ComputeWarmupStartZ(targetZAtT0, signedSpeed, warmup);
        a.speed = speed;
        a.desiredSpeed = desiredSpeed;
        a.timeHeadway = headway;
        a.wanderAmp = wanderAmp;
        a.wanderPhase1 = isHero ? 0.35 : rng_.NextRange(0.0, kTwoPi);
        a.wanderPhase2 = isHero ? 1.85 : rng_.NextRange(0.0, kTwoPi);
        a.wanderFreq1 = isHero ? 0.83 : rng_.NextRange(0.55, 0.95);
        a.wanderFreq2 = isHero ? 1.57 : rng_.NextRange(1.15, 1.75);
        a.lcCooldown = isHero ? 0.0 : rng_.NextRange(1.0, 3.0);
        double wVel = 0.0;
        double wAcc = 0.0;
        a.lat = ls.lateralCenter + ComputeWander(a, -warmup, wVel, wAcc);
        InitAgentPoseAndSuspension(a);
        agents_.push_back(a);
        if (id >= nextVehicleId_) {
            nextVehicleId_ = id + 1;
        }
    };

    const double heroSpeed = 31.0;
    addVehicle(kHeroId, Model::GT, 0, kHeroStartZ, heroSpeed, heroSpeed,
               true, true, false, 0.135, 0.55);

    addVehicle(nextVehicleId_, Model::OrangeSUV, 0, -182.0 + jitterZ, 13.5 + jitterV, 13.5 + jitterV,
               false, false, true, 0.05, 0.35);
    addVehicle(nextVehicleId_, Model::Sedan, 0, -194.5 + jitterZ, 13.5 + jitterV, 13.5 + jitterV,
               false, false, true, 0.04, 0.35);
    addVehicle(nextVehicleId_, Model::Estate, 0, -430.0 + jitterZ, 22.0 + jitterV, 22.0 + jitterV,
               false, true, true, 0.05, 1.35);
    addVehicle(nextVehicleId_, Model::Hatchback, 0, -515.0 + jitterZ, 24.0 + jitterV, 24.0 + jitterV,
               false, true, true, 0.05, 1.30);
    addVehicle(nextVehicleId_, Model::Classic, 0, 56.0 + jitterZ, 24.0 + jitterV, 24.0 + jitterV,
               false, true, true, 0.06, 1.35);
    addVehicle(nextVehicleId_, Model::Pickup, 0, 118.0 + jitterZ, 23.0 + jitterV, 23.0 + jitterV,
               false, true, true, 0.05, 1.40);

    addVehicle(nextVehicleId_, Model::YellowCoupe, 1, 266.0 + jitterZ, 50.5, 50.5,
               false, false, true, 0.04, 0.20);
    addVehicle(nextVehicleId_, Model::DarkSUV, 1, -360.0 + jitterZ, 25.0 + jitterV, 25.0 + jitterV,
               false, true, true, 0.05, 1.35);
    addVehicle(nextVehicleId_, Model::Van, 1, -450.0 + jitterZ, 22.5 + jitterV, 22.5 + jitterV,
               false, true, true, 0.05, 1.45);

    const std::array<Model, 8> oncomingModels = {
        Model::SilverCoupe, Model::Sedan, Model::DarkSUV, Model::Hatchback,
        Model::Estate, Model::Pickup, Model::Classic, Model::Van
    };
    for (int i = 0; i < 6; ++i) {
        const double z0 = -28.0 - 78.0 * static_cast<double>(i) + rng_.NextRange(-6.0, 6.0);
        const double v = 27.5 + rng_.NextRange(-2.0, 2.5);
        addVehicle(nextVehicleId_, oncomingModels[static_cast<std::size_t>(i) % oncomingModels.size()],
                   2, z0, v, v, false, true, true, 0.05, 1.30);
    }
    for (int i = 0; i < 6; ++i) {
        const double z0 = -58.0 - 82.0 * static_cast<double>(i) + rng_.NextRange(-6.0, 6.0);
        const double v = 23.0 + rng_.NextRange(-2.0, 2.0);
        addVehicle(nextVehicleId_, oncomingModels[static_cast<std::size_t>(i + 3) % oncomingModels.size()],
                   3, z0, v, v, false, true, true, 0.05, 1.40);
    }
}

void TrafficSim::InitScene2() {
    const double warmup = std::max(0.0, config_.warmupSec);
    auto add = [&](std::uint32_t id, Model model, int lane, double z0, double v,
                   bool isHero, bool allowLC, double wander, double headway) {
        AgentState a{};
        a.id = id;
        a.model = model;
        a.appearanceSeed = rng_.NextU32();
        a.isHero = isHero;
        a.allowLaneChange = allowLC;
        a.allowRecycle = !isHero;
        a.currentLane = lane;
        a.targetLane = lane;
        const LaneSpec& ls = config_.road.lanes[static_cast<std::size_t>(lane)];
        a.direction = ls.direction;
        const double signedSpeed = (a.direction < 0) ? v : -v;
        a.z = ComputeWarmupStartZ(z0, signedSpeed, warmup);
        a.speed = v;
        a.desiredSpeed = v;
        a.timeHeadway = headway;
        a.wanderAmp = wander;
        a.wanderPhase1 = rng_.NextRange(0.0, kTwoPi);
        a.wanderPhase2 = rng_.NextRange(0.0, kTwoPi);
        a.wanderFreq1 = rng_.NextRange(0.55, 0.90);
        a.wanderFreq2 = rng_.NextRange(1.10, 1.65);
        a.lcCooldown = isHero ? 1.5 : rng_.NextRange(1.5, 4.0);
        double wv = 0.0, wa = 0.0;
        a.lat = ls.lateralCenter + ComputeWander(a, -warmup, wv, wa);
        InitAgentPoseAndSuspension(a);
        agents_.push_back(a);
        if (id >= nextVehicleId_) nextVehicleId_ = id + 1;
    };

    add(kHeroId, Model::SilverCoupe, 1, -2.0, 22.0, true, true, 0.11, 1.05);
    add(nextVehicleId_, Model::DarkSUV, 0, -14.0, 21.8, false, true, 0.06, 1.25);

    add(nextVehicleId_, Model::Sedan,     1, -78.0 + rng_.NextRange(-3.0, 3.0), 17.5, false, true, 0.05, 1.30);
    add(nextVehicleId_, Model::Hatchback, 0, -64.0 + rng_.NextRange(-3.0, 3.0), 21.0, false, true, 0.05, 1.25);
    add(nextVehicleId_, Model::Estate,    1, -155.0 + rng_.NextRange(-4.0, 4.0), 19.5, false, true, 0.05, 1.30);
    add(nextVehicleId_, Model::Van,       0, -138.0 + rng_.NextRange(-4.0, 4.0), 18.0, false, true, 0.05, 1.40);
    add(nextVehicleId_, Model::Pickup,    1, -235.0 + rng_.NextRange(-5.0, 5.0), 19.0, false, true, 0.05, 1.35);
    add(nextVehicleId_, Model::OrangeSUV, 0, -215.0 + rng_.NextRange(-5.0, 5.0), 20.5, false, true, 0.05, 1.30);
    add(nextVehicleId_, Model::Classic,   1,  48.0 + rng_.NextRange(-4.0, 4.0), 21.0, false, true, 0.05, 1.30);
    add(nextVehicleId_, Model::Sedan,     0,  42.0 + rng_.NextRange(-4.0, 4.0), 23.5, false, true, 0.05, 1.25);

    const std::array<Model, 6> models = {
        Model::Sedan, Model::Hatchback, Model::DarkSUV, Model::Estate, Model::Van, Model::Pickup
    };
    for (int i = 0; i < 6; ++i) {
        add(nextVehicleId_, models[static_cast<std::size_t>(i)], 2,
            -25.0 - 62.0 * i + rng_.NextRange(-4.0, 4.0),
            20.5 + rng_.NextRange(-1.5, 1.5), false, true, 0.05, 1.30);
        add(nextVehicleId_, models[static_cast<std::size_t>((i + 2) % 6)], 3,
            -48.0 - 64.0 * i + rng_.NextRange(-4.0, 4.0),
            18.5 + rng_.NextRange(-1.5, 1.5), false, true, 0.05, 1.35);
    }
}

void TrafficSim::InitScene3() {
    const double warmup = std::max(0.0, config_.warmupSec);
    auto add = [&](std::uint32_t id, Model model, int lane, double z0, double v,
                   bool isHero, bool allowLC, double wander, double headway) {
        AgentState a{};
        a.id = id;
        a.model = model;
        a.appearanceSeed = rng_.NextU32();
        a.isHero = isHero;
        a.allowLaneChange = allowLC;
        a.allowRecycle = !isHero;
        a.currentLane = lane;
        a.targetLane = lane;
        const LaneSpec& ls = config_.road.lanes[static_cast<std::size_t>(lane)];
        a.direction = ls.direction;
        a.z = ComputeWarmupStartZ(z0, v, warmup);
        a.speed = v;
        a.desiredSpeed = v;
        a.timeHeadway = headway;
        a.wanderAmp = wander;
        a.wanderPhase1 = rng_.NextRange(0.0, kTwoPi);
        a.wanderPhase2 = rng_.NextRange(0.0, kTwoPi);
        a.wanderFreq1 = rng_.NextRange(0.55, 0.90);
        a.wanderFreq2 = rng_.NextRange(1.10, 1.65);
        a.lcCooldown = isHero ? 0.8 : rng_.NextRange(1.0, 3.0);
        double wv = 0.0, wa = 0.0;
        a.lat = ls.lateralCenter + ComputeWander(a, -warmup, wv, wa);
        InitAgentPoseAndSuspension(a);
        agents_.push_back(a);
        if (id >= nextVehicleId_) nextVehicleId_ = id + 1;
    };

    add(kHeroId, Model::OrangeSUV, 1, -2.0, 27.0, true, true, 0.12, 1.00);
    add(nextVehicleId_, Model::Sedan,       1, -56.0 + rng_.NextRange(-3.0, 3.0), 21.0, false, true, 0.05, 1.25);
    add(nextVehicleId_, Model::Hatchback,   2, -32.0 + rng_.NextRange(-3.0, 3.0), 20.5, false, true, 0.05, 1.30);
    add(nextVehicleId_, Model::DarkSUV,     0, -88.0 + rng_.NextRange(-3.0, 3.0), 24.5, false, true, 0.05, 1.25);
    add(nextVehicleId_, Model::SilverCoupe, 0,  52.0 + rng_.NextRange(-3.0, 3.0), 33.0, false, true, 0.05, 0.95);

    const std::array<Model, 8> models = {
        Model::Sedan, Model::Estate, Model::Hatchback, Model::DarkSUV,
        Model::Van, Model::Pickup, Model::Classic, Model::GT
    };
    for (int i = 0; i < 4; ++i) {
        const double zBase = -130.0 - 72.0 * i;
        add(nextVehicleId_, models[static_cast<std::size_t>(i * 2) % 8], 0,
            zBase - 25.0 + rng_.NextRange(-5.0, 5.0), 26.0 + rng_.NextRange(-2.0, 3.0), false, true, 0.05, 1.25);
        add(nextVehicleId_, models[static_cast<std::size_t>(i * 2 + 1) % 8], 1,
            zBase + rng_.NextRange(-5.0, 5.0), 22.5 + rng_.NextRange(-2.0, 2.0), false, true, 0.05, 1.30);
        add(nextVehicleId_, models[static_cast<std::size_t>(i + 3) % 8], 2,
            zBase + 22.0 + rng_.NextRange(-5.0, 5.0), 20.0 + rng_.NextRange(-1.5, 1.5), false, true, 0.05, 1.35);
    }
    add(nextVehicleId_, Model::Estate, 2, 42.0, 22.0, false, true, 0.05, 1.30);
    add(nextVehicleId_, Model::Sedan,  1, 68.0, 25.5, false, true, 0.05, 1.25);
}

void TrafficSim::InitScene4() {
    const double warmup = std::max(0.0, config_.warmupSec);
    auto add = [&](std::uint32_t id, Model model, int lane, double z0, double v,
                   bool isHero, bool allowLC, double wander, double headway) {
        AgentState a{};
        a.id = id;
        a.model = model;
        a.appearanceSeed = rng_.NextU32();
        a.isHero = isHero;
        a.allowLaneChange = allowLC;
        a.allowRecycle = !isHero;
        a.currentLane = lane;
        a.targetLane = lane;
        const LaneSpec& ls = config_.road.lanes[static_cast<std::size_t>(lane)];
        a.direction = ls.direction;
        const double signedSpeed = (a.direction < 0) ? v : -v;
        a.z = ComputeWarmupStartZ(z0, signedSpeed, warmup);
        a.speed = v;
        a.desiredSpeed = v;
        a.timeHeadway = headway;
        a.wanderAmp = wander;
        a.wanderPhase1 = rng_.NextRange(0.0, kTwoPi);
        a.wanderPhase2 = rng_.NextRange(0.0, kTwoPi);
        a.wanderFreq1 = rng_.NextRange(0.55, 0.90);
        a.wanderFreq2 = rng_.NextRange(1.10, 1.65);
        a.lcCooldown = isHero ? 2.0 : rng_.NextRange(2.0, 5.0);
        double wv = 0.0, wa = 0.0;
        a.lat = ls.lateralCenter + ComputeWander(a, -warmup, wv, wa);
        InitAgentPoseAndSuspension(a);
        agents_.push_back(a);
        if (id >= nextVehicleId_) nextVehicleId_ = id + 1;
    };

    add(kHeroId, Model::Classic, 0, -2.0, 24.5, true, true, 0.11, 1.05);

    add(nextVehicleId_, Model::Van,         1, -28.0 + rng_.NextRange(-3.0, 3.0), 14.0, false, false, 0.05, 1.35);
    add(nextVehicleId_, Model::Hatchback,   1, -92.0 + rng_.NextRange(-3.0, 3.0), 14.5, false, false, 0.05, 1.30);
    add(nextVehicleId_, Model::Pickup,      1, -162.0 + rng_.NextRange(-4.0, 4.0), 15.0, false, false, 0.05, 1.35);
    add(nextVehicleId_, Model::Estate,      1, -238.0 + rng_.NextRange(-4.0, 4.0), 15.5, false, false, 0.05, 1.30);
    add(nextVehicleId_, Model::YellowCoupe, 1,  78.0 + rng_.NextRange(-4.0, 4.0), 34.0, false, true,  0.04, 0.90);

    add(nextVehicleId_, Model::Sedan,       0, -145.0 + rng_.NextRange(-4.0, 4.0), 21.0, false, true, 0.05, 1.25);
    add(nextVehicleId_, Model::DarkSUV,     0, -245.0 + rng_.NextRange(-5.0, 5.0), 22.0, false, true, 0.05, 1.30);
    add(nextVehicleId_, Model::SilverCoupe, 0,   58.0 + rng_.NextRange(-4.0, 4.0), 23.5, false, true, 0.05, 1.25);

    const std::array<Model, 7> oppModels = {
        Model::Sedan, Model::OrangeSUV, Model::Hatchback, Model::DarkSUV,
        Model::Estate, Model::Pickup, Model::Van
    };
    for (int i = 0; i < 7; ++i) {
        add(nextVehicleId_, oppModels[static_cast<std::size_t>(i)], 2,
            -18.0 - 54.0 * i + rng_.NextRange(-4.0, 4.0),
            24.5 + rng_.NextRange(-1.5, 2.0), false, false, 0.05, 1.25);
        add(nextVehicleId_, oppModels[static_cast<std::size_t>((i + 3) % 7)], 3,
            -44.0 - 58.0 * i + rng_.NextRange(-4.0, 4.0),
            21.5 + rng_.NextRange(-1.5, 1.5), false, false, 0.05, 1.30);
    }
}

void TrafficSim::InitScene5() {
    const double warmup = std::max(0.0, config_.warmupSec);
    const std::array<Model, 10> cityModels = {
        Model::Sedan, Model::Hatchback, Model::Estate, Model::DarkSUV, Model::OrangeSUV,
        Model::Van, Model::Pickup, Model::Classic, Model::SilverCoupe, Model::YellowCoupe
    };

    auto add = [&](std::uint32_t id, Model model, int lane, double z0, double v,
                   bool isHero, bool allowLC, double wander, double headway) {
        AgentState a{};
        a.id = id;
        a.model = model;
        a.appearanceSeed = rng_.NextU32();
        a.isHero = isHero;
        a.allowLaneChange = allowLC;
        a.allowRecycle = !isHero;
        a.currentLane = lane;
        a.targetLane = lane;
        const LaneSpec& ls = config_.road.lanes[static_cast<std::size_t>(lane)];
        a.direction = ls.direction;
        a.isCrossAxis = ls.isCrossAxis;
        a.isParked = ls.isParked;
        const double signedSpeed = ls.isParked ? 0.0 : ((a.direction < 0) ? v : -v);
        a.z = ls.isParked ? z0 : ComputeWarmupStartZ(z0, signedSpeed, warmup);
        a.speed = ls.isParked ? 0.0 : v;
        a.desiredSpeed = ls.isParked ? 0.0 : v;
        a.timeHeadway = headway;
        a.wanderAmp = ls.isParked ? 0.0 : wander;
        a.wanderPhase1 = rng_.NextRange(0.0, kTwoPi);
        a.wanderPhase2 = rng_.NextRange(0.0, kTwoPi);
        a.wanderFreq1 = rng_.NextRange(0.55, 0.90);
        a.wanderFreq2 = rng_.NextRange(1.10, 1.65);
        a.lcCooldown = isHero ? 2.5 : rng_.NextRange(2.5, 6.0);
        double wv = 0.0, wa = 0.0;
        a.lat = ls.lateralCenter + ComputeWander(a, -warmup, wv, wa);
        InitAgentPoseAndSuspension(a);
        agents_.push_back(a);
        if (id >= nextVehicleId_) nextVehicleId_ = id + 1;
    };

    add(kHeroId, Model::Sedan, 0, -2.0, 18.5, true, true, 0.10, 1.05);

    int modelCursor = 0;
    for (int lane = 0; lane < 4; ++lane) {
        const bool forward = (lane < 2);
        const double baseV = (lane == 0) ? 18.5 : ((lane == 1) ? 17.5 : ((lane == 2) ? 18.0 : 16.5));
        for (int k = 0; k < 18; ++k) {
            const double z0 = 104.0 - 26.5 * static_cast<double>(k) + rng_.NextRange(-1.5, 1.5);
            if (lane == 0 && std::abs(z0 - (-2.0)) < 18.0) {
                continue;
            }
            const Model m = cityModels[static_cast<std::size_t>(modelCursor++) % cityModels.size()];
            const double v = baseV + rng_.NextRange(-0.8, 0.8);
            add(nextVehicleId_, m, lane, z0, v, false, forward, 0.04, 1.15);
        }
    }
    add(nextVehicleId_, Model::Hatchback, 0, -372.0, 18.0, false, true, 0.04, 1.15);

    for (int k = 0; k < 8; ++k) {
        const double zRight = 60.0 - 52.0 * static_cast<double>(k) + rng_.NextRange(-3.0, 3.0);
        const double zLeft  = 42.0 - 52.0 * static_cast<double>(k) + rng_.NextRange(-3.0, 3.0);
        add(nextVehicleId_, cityModels[static_cast<std::size_t>(modelCursor++) % cityModels.size()],
            4, zRight, 0.0, false, false, 0.0, 1.25);
        add(nextVehicleId_, cityModels[static_cast<std::size_t>(modelCursor++) % cityModels.size()],
            5, zLeft, 0.0, false, false, 0.0, 1.25);
    }
}

void TrafficSim::InitScene6() {
    const std::array<Model, 9> urbanModels = {
        Model::Sedan, Model::Hatchback, Model::DarkSUV, Model::OrangeSUV,
        Model::Estate, Model::Van, Model::Pickup, Model::Classic, Model::SilverCoupe
    };

    auto add = [&](std::uint32_t id, Model model, int lane, double axisPos, double v,
                   bool isHero, double headway) {
        AgentState a{};
        a.id = id;
        a.model = model;
        a.appearanceSeed = rng_.NextU32();
        a.isHero = isHero;
        a.allowLaneChange = false;
        a.allowRecycle = !isHero;
        a.currentLane = lane;
        a.targetLane = lane;
        const LaneSpec& ls = config_.road.lanes[static_cast<std::size_t>(lane)];
        a.direction = ls.direction;
        a.isCrossAxis = ls.isCrossAxis;
        a.isParked = false;
        a.z = axisPos;
        a.lat = ls.lateralCenter;
        a.speed = v;
        a.desiredSpeed = ls.speedLimit;
        a.timeHeadway = headway;
        a.wanderAmp = isHero ? 0.06 : 0.03;
        a.wanderPhase1 = rng_.NextRange(0.0, kTwoPi);
        a.wanderPhase2 = rng_.NextRange(0.0, kTwoPi);
        a.wanderFreq1 = 0.70;
        a.wanderFreq2 = 1.30;
        if (isHero) {
            a.desiredSpeed = 14.5;
            a.turnState = TurnState::PlannedRight;
            a.turnTargetLane = 5;
            a.turnCenterX = config_.road.stopBarDist;
            a.turnCenterZ = config_.road.stopBarDist;
            a.turnRadius = config_.road.stopBarDist - ls.lateralCenter;
            a.turnAngle = 0.0;
        }
        InitAgentPoseAndSuspension(a);
        agents_.push_back(a);
        if (id >= nextVehicleId_) nextVehicleId_ = id + 1;
    };

    add(kHeroId, Model::YellowCoupe, 1, 46.0, 13.5, true, 1.00);

    int mc = 0;
    for (int k = 0; k < 4; ++k) {
        add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()],
            0, 26.0 + 36.0 * k + rng_.NextRange(-2.0, 2.0), 13.5, false, 1.25);
    }
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 1, -48.0, 14.0, false, 1.25);
    for (int k = 0; k < 3; ++k) {
        add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()],
            1, 86.0 + 34.0 * k + rng_.NextRange(-2.0, 2.0), 13.5, false, 1.25);
    }
    for (int k = 0; k < 4; ++k) {
        add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()],
            2, -24.0 - 36.0 * k + rng_.NextRange(-2.0, 2.0), 13.5, false, 1.25);
        add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()],
            3, -34.0 - 36.0 * k + rng_.NextRange(-2.0, 2.0), 13.0, false, 1.25);
    }

    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 4, -15.2, 0.0, false, 1.20);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 4, -24.5, 0.0, false, 1.20);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 4, -58.0, 12.0, false, 1.25);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 4, -98.0, 13.5, false, 1.25);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 5, -15.5, 0.0, false, 1.20);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 5, -25.5, 0.0, false, 1.20);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 5, -62.0, 12.0, false, 1.25);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 5, -104.0, 13.5, false, 1.25);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 6,  15.2, 0.0, false, 1.20);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 6,  24.8, 0.0, false, 1.20);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 6,  60.0, 12.0, false, 1.25);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 6, 102.0, 13.5, false, 1.25);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 7,  15.6, 0.0, false, 1.20);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 7,  25.6, 0.0, false, 1.20);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 7,  64.0, 12.0, false, 1.25);
    add(nextVehicleId_, urbanModels[static_cast<std::size_t>(mc++) % urbanModels.size()], 7, 108.0, 13.5, false, 1.25);
}

void TrafficSim::InitCustom() {
    const double warmup = std::max(0.0, config_.warmupSec);
    for (const auto& vi : config_.customVehicles) {
        AgentState a{};
        a.id = vi.id;
        a.model = vi.model;
        a.appearanceSeed = (vi.appearanceSeed != 0) ? vi.appearanceSeed : rng_.NextU32();
        a.isHero = vi.isHero;
        a.allowLaneChange = vi.allowLaneChange;
        a.allowRecycle = vi.allowRecycle;
        const int laneCount = static_cast<int>(config_.road.lanes.size());
        a.currentLane = std::clamp(vi.laneIndex, 0, laneCount - 1);
        a.targetLane = a.currentLane;
        const LaneSpec& ls = config_.road.lanes[static_cast<std::size_t>(a.currentLane)];
        a.direction = ls.direction;
        a.isCrossAxis = ls.isCrossAxis;
        a.isParked = ls.isParked;
        const double signedSpeed = (a.direction < 0) ? vi.speed : -vi.speed;
        a.z = (warmup > 0.0 && !a.isCrossAxis) ? ComputeWarmupStartZ(vi.z, signedSpeed, warmup) : vi.z;
        a.speed = std::max(0.0, vi.speed);
        a.desiredSpeed = std::max(0.0, vi.desiredSpeed);
        a.timeHeadway = std::max(0.4, vi.timeHeadway);
        a.wanderAmp = vi.wanderAmplitude;
        a.wanderPhase1 = a.isHero ? 0.35 : rng_.NextRange(0.0, kTwoPi);
        a.wanderPhase2 = a.isHero ? 1.85 : rng_.NextRange(0.0, kTwoPi);
        double wVel = 0.0;
        double wAcc = 0.0;
        a.lat = ls.lateralCenter + ComputeWander(a, -warmup, wVel, wAcc);
        InitAgentPoseAndSuspension(a);
        agents_.push_back(a);
        if (vi.id >= nextVehicleId_) {
            nextVehicleId_ = vi.id + 1;
        }
    }
}

void TrafficSim::InitAgentPoseAndSuspension(AgentState& a) {
    const VehicleSpec& spec = GetVehicleSpec(a.model);
    double worldX = 0.0;
    double worldZ = 0.0;
    double yaw = 0.0;
    double roadPitch = 0.0;
    double steerFL = 0.0;
    double steerFR = 0.0;
    double vGradeInit = 0.0;
    a.lastInvArc = 1.0;

    if (!a.isCrossAxis) {
        const RoadSample rs = SampleRoadFast(a.z, a.lat);
        worldX = rs.worldX;
        worldZ = a.z;
        a.lastInvArc = roadCache_.hasBend ? (1.0 / std::sqrt(1.0 + rs.slope * rs.slope)) : 1.0;
        yaw = (a.direction < 0) ? rs.yaw : (kPi + rs.yaw);
        const double dirSign = (a.direction < 0) ? 1.0 : -1.0;
        roadPitch = std::atan(rs.grade * dirSign);
        vGradeInit = a.speed * rs.grade * dirSign;
        const double kappaRoad = dirSign * rs.curvature;
        steerFL = Clamp(std::atan2(spec.wheelbase * kappaRoad, 1.0 + spec.halfTrack * kappaRoad), -0.55, 0.55);
        steerFR = Clamp(std::atan2(spec.wheelbase * kappaRoad, 1.0 - spec.halfTrack * kappaRoad), -0.55, 0.55);
    } else {
        worldX = a.z;
        worldZ = a.lat;
        yaw = (a.direction > 0) ? kHalfPi : -kHalfPi;
    }

    const double cy = std::cos(yaw);
    const double sy = std::sin(yaw);
    const double halfL = 0.5 * spec.wheelbase;
    const std::array<std::pair<double, double>, 4> wheelLocal = {{
        { -spec.halfTrack, -halfL },
        {  spec.halfTrack, -halfL },
        { -spec.halfTrack,  halfL },
        {  spec.halfTrack,  halfL },
    }};

    double avgY = 0.0;
    for (std::size_t w = 0; w < 4; ++w) {
        const double lx = wheelLocal[w].first;
        const double lz = wheelLocal[w].second;
        const double wx = worldX + lx * cy - lz * sy;
        const double wz = worldZ + lx * sy + lz * cy;
        const double hw = a.isCrossAxis
            ? RoadHeightAt(config_.road, wx, wz)
            : RoadHeightAt(config_.road, wz, wx - RoadCenterXOnly(config_.road, wz));
        a.corners[w].ySprung = hw;
        a.corners[w].vSprung = vGradeInit;
        a.corners[w].yUnsprung = hw;
        a.corners[w].vUnsprung = vGradeInit;
        a.corners[w].compression = 0.0;
        avgY += hw;
    }
    avgY *= 0.25;

    a.lastWorldX = worldX;
    a.lastWorldY = avgY;
    a.lastWorldZ = worldZ;
    a.dynPitch = 0.0;
    a.dynPitchVel = 0.0;
    a.dynRoll = 0.0;
    a.dynRollVel = 0.0;
    a.longAccel = 0.0;
    a.latVel = 0.0;
    a.latAccel = 0.0;
    a.brakeLightOn = (config_.road.hasIntersection && a.speed < 0.3 && !a.isParked);
    a.lcState = LaneChangeState::None;
    a.lcTimer = 0.0;
    a.indicatorTimer = 0.0;
    a.indicatorDir = 0;
    a.discontinuity = true;

    std::uint32_t lights = (!a.isParked && config_.nightLights) ? (Light::Head | Light::Tail) : 0u;
    if (a.brakeLightOn) {
        lights |= Light::Brake;
    }

    Pose p{};
    p.x = static_cast<float>(worldX);
    p.y = static_cast<float>(avgY);
    p.z = static_cast<float>(worldZ);
    p.yaw = static_cast<float>(yaw);
    p.pitch = static_cast<float>(roadPitch);
    p.roll = 0.0f;
    p.speed = static_cast<float>(a.speed);
    p.wheels[0] = { static_cast<float>(steerFL), static_cast<float>(a.wheelSpin), 0.0f };
    p.wheels[1] = { static_cast<float>(steerFR), static_cast<float>(a.wheelSpin), 0.0f };
    p.wheels[2] = { 0.0f, static_cast<float>(a.wheelSpin), 0.0f };
    p.wheels[3] = { 0.0f, static_cast<float>(a.wheelSpin), 0.0f };
    p.lights = lights;

    a.currentPose = p;
    a.prevPose = p;
}

void TrafficSim::EvalSignalPhase(double tSec, SignalPhase& outPhase, double& outRemainingSec) const noexcept {
    const double g = std::max(1.0, config_.road.greenDurationSec);
    const double amb = std::max(0.5, config_.road.amberDurationSec);
    const double ar = std::max(0.5, config_.road.allRedDurationSec);
    const double halfCycle = g + amb + ar;
    const double period = 2.0 * halfCycle;
    const double t = std::fmod(std::max(0.0, tSec), period);

    if (t < g) {
        outPhase = SignalPhase::NS_Green;
        outRemainingSec = g - t;
    } else if (t < g + amb) {
        outPhase = SignalPhase::NS_Amber;
        outRemainingSec = (g + amb) - t;
    } else if (t < halfCycle) {
        outPhase = SignalPhase::AllRed_NS;
        outRemainingSec = halfCycle - t;
    } else if (t < halfCycle + g) {
        outPhase = SignalPhase::EW_Green;
        outRemainingSec = (halfCycle + g) - t;
    } else if (t < halfCycle + g + amb) {
        outPhase = SignalPhase::EW_Amber;
        outRemainingSec = (halfCycle + g + amb) - t;
    } else {
        outPhase = SignalPhase::AllRed_EW;
        outRemainingSec = period - t;
    }
}

SignalPhase TrafficSim::CurrentSignalPhase() const noexcept {
    SignalPhase ph = SignalPhase::NS_Green;
    double rem = 0.0;
    EvalSignalPhase(static_cast<double>(tick_) * kFixedDt, ph, rem);
    return ph;
}

IntersectionSignalState TrafficSim::Signals() const noexcept {
    return SampleIntersectionSignals(config_.road, static_cast<double>(tick_) * kFixedDt);
}

void TrafficSim::RefreshIntersectionBoxClear() noexcept {
    boxClearNS_ = true;
    boxClearEW_ = true;
    if (!config_.road.hasIntersection) {
        return;
    }
    const double boxHalf = config_.road.stopBarDist - 0.4;
    for (const auto& other : agents_) {
        if (other.isParked) {
            continue;
        }
        const VehicleSpec& sp = GetVehicleSpec(other.model);
        const double halfSpan = std::max(sp.frontOverhang, sp.rearOverhang);
        if ((std::abs(other.lastWorldX) - halfSpan) < boxHalf &&
            (std::abs(other.lastWorldZ) - halfSpan) < boxHalf) {
            if (other.turnState == TurnState::TurningRight) {
                boxClearNS_ = false;
                boxClearEW_ = false;
            } else if (other.isCrossAxis) {
                boxClearNS_ = false;
            } else {
                boxClearEW_ = false;
            }
            if (!boxClearNS_ && !boxClearEW_) {
                return;
            }
        }
    }
}

double TrafficSim::ComputeStopBarAccel(const AgentState& a, SignalPhase ph, double remSec, double& outVirtualGap) const noexcept {
    outVirtualGap = std::numeric_limits<double>::infinity();
    if (!config_.road.hasIntersection || a.isParked || a.turnState == TurnState::TurningRight) {
        return std::numeric_limits<double>::infinity();
    }
    const VehicleSpec& spec = GetVehicleSpec(a.model);
    const double bar = config_.road.stopBarDist;
    const double distToBar = (a.direction < 0)
        ? ((a.z - spec.frontOverhang) - bar)
        : ((-bar) - (a.z + spec.frontOverhang));

    if (distToBar <= 0.0 || distToBar > 75.0) {
        return std::numeric_limits<double>::infinity();
    }

    const bool myGreen = (!a.isCrossAxis && ph == SignalPhase::NS_Green) ||
                         ( a.isCrossAxis && ph == SignalPhase::EW_Green);
    const bool myAmber = (!a.isCrossAxis && ph == SignalPhase::NS_Amber) ||
                         ( a.isCrossAxis && ph == SignalPhase::EW_Amber);
    const bool boxClear = a.isCrossAxis ? boxClearEW_ : boxClearNS_;

    bool mustStop = true;
    if (myGreen && boxClear) {
        mustStop = false;
    } else if (myAmber && boxClear) {
        const double vEff = std::max(a.speed, 1.0);
        const double timeToEnter = distToBar / vEff;
        const double timeToClear = (distToBar + 2.0 * bar + spec.length + 2.0) / vEff;
        if (timeToEnter <= remSec * 0.85 && timeToClear <= remSec + config_.road.allRedDurationSec - 0.25) {
            mustStop = false;
        }
    }

    if (!mustStop) {
        return std::numeric_limits<double>::infinity();
    }

    const double effGap = std::max(0.15, distToBar + 2.4);
    outVirtualGap = distToBar;
    double accel = ComputeIdmAccel(a, effGap, 0.0, true);
    if (distToBar < 1.2 && a.speed > 0.0) {
        accel = std::min(accel, -spec.maxDecel);
    }
    return accel;
}

double TrafficSim::ComputeWander(const AgentState& a, double t, double& outVel, double& outAccel) const noexcept {
    if (a.wanderAmp <= 0.0 || a.isParked) {
        outVel = 0.0;
        outAccel = 0.0;
        return 0.0;
    }
    const double a1 = 0.64 * a.wanderAmp;
    const double a2 = 0.36 * a.wanderAmp;
    double s1 = 0.0, c1 = 0.0;
    double s2 = 0.0, c2 = 0.0;
    FastSinCos(a.wanderFreq1 * t + a.wanderPhase1, s1, c1);
    FastSinCos(a.wanderFreq2 * t + a.wanderPhase2, s2, c2);
    outVel = a1 * a.wanderFreq1 * c1 + a2 * a.wanderFreq2 * c2;
    outAccel = -a1 * a.wanderFreq1 * a.wanderFreq1 * s1 - a2 * a.wanderFreq2 * a.wanderFreq2 * s2;
    return a1 * s1 + a2 * s2;
}

int TrafficSim::FindLeaderInLane(std::size_t selfIdx, int lane, double& outGap, double& outLeaderSpeed) const noexcept {
    const AgentState& self = agents_[selfIdx];
    const VehicleSpec& selfSpec = GetVehicleSpec(self.model);
    const auto& bucket = laneBuckets_[static_cast<std::size_t>(lane)];
    double bestGap = std::numeric_limits<double>::infinity();
    int bestIdx = -1;

    for (std::size_t j : bucket) {
        if (j == selfIdx) {
            continue;
        }
        const AgentState& other = agents_[j];
        const double distAhead = (self.direction < 0) ? (self.z - other.z) : (other.z - self.z);
        if (distAhead <= 0.0) {
            continue;
        }
        const VehicleSpec& otherSpec = GetVehicleSpec(other.model);
        const double netGap = distAhead - selfSpec.frontOverhang - otherSpec.rearOverhang;
        if (other.lcState == LaneChangeState::Moving && other.currentLane == lane && other.targetLane != lane) {
            const double lcFrac = other.lcTimer / std::max(0.1, other.lcDuration);
            if (lcFrac >= 0.65 || (lcFrac >= 0.35 && netGap > 10.0)) {
                continue;
            }
        }
        if (netGap < bestGap) {
            bestGap = netGap;
            bestIdx = static_cast<int>(j);
        }
    }
    if (bestIdx >= 0) {
        outGap = bestGap;
        outLeaderSpeed = agents_[static_cast<std::size_t>(bestIdx)].speed;
    } else {
        outGap = std::numeric_limits<double>::infinity();
        outLeaderSpeed = self.desiredSpeed;
    }
    return bestIdx;
}

bool TrafficSim::IsTargetLaneGapSafe(std::size_t selfIdx, int targetLane) const noexcept {
    const AgentState& self = agents_[selfIdx];
    const VehicleSpec& selfSpec = GetVehicleSpec(self.model);
    const auto& bucket = laneBuckets_[static_cast<std::size_t>(targetLane)];

    for (std::size_t j : bucket) {
        if (j == selfIdx) {
            continue;
        }
        const AgentState& other = agents_[j];
        const VehicleSpec& otherSpec = GetVehicleSpec(other.model);
        const double distAhead = (self.direction < 0) ? (self.z - other.z) : (other.z - self.z);
        const double overlapFront = selfSpec.frontOverhang + otherSpec.rearOverhang;
        const double overlapRear = otherSpec.frontOverhang + selfSpec.rearOverhang;

        if (distAhead >= 0.0) {
            const double gapFront = distAhead - overlapFront;
            const double dvClose = std::max(0.0, self.speed - other.speed);
            const double reqFront = 5.5 + self.speed * 0.45 + (dvClose * dvClose) * (1.0 / 6.4);
            if (gapFront < reqFront) {
                return false;
            }
        } else {
            const double gapRear = (-distAhead) - overlapRear;
            const double dvClose = std::max(0.0, other.speed - self.speed);
            const double dvOpen = std::max(0.0, self.speed - other.speed);
            const double reqRear = std::max(
                5.5,
                6.5 + other.speed * 0.45 - dvOpen * 0.45 + (dvClose * dvClose) * (1.0 / 5.6));
            if (gapRear < reqRear) {
                return false;
            }
        }
    }
    return true;
}

double TrafficSim::ComputeIdmAccel(const AgentState& a, double gap, double leaderSpeed, bool hasLeader) const noexcept {
    const VehicleSpec& spec = GetVehicleSpec(a.model);
    const SpecDerived& dSpec = GetSpecDerived(a.model);
    const double v = std::max(0.0, a.speed);
    const double v0 = std::max(0.1, a.desiredSpeed);

    double aFree = 0.0;
    if (a.desiredSpeed <= 0.01) {
        aFree = (v > 0.0) ? -spec.comfDecel : 0.0;
    } else if (v <= v0) {
        const double ratio = v / v0;
        const double r2 = ratio * ratio;
        aFree = spec.maxAccel * (1.0 - r2 * r2);
    } else {
        aFree = -spec.comfDecel * Clamp((v - v0) / std::max(4.0, 0.25 * v0), 0.0, 1.5);
    }

    if (!hasLeader || !std::isfinite(gap)) {
        return Clamp(aFree, -spec.maxDecel, spec.maxAccel);
    }

    const double s0 = 3.5;
    const double dv = v - leaderSpeed;
    const double brakeTerm = (dv > 0.0)
        ? ((dv * dv) * dSpec.invTwoSqrtAB)
        : ((v * dv) * dSpec.invTwoSqrtAB);
    const double sStar = s0 + std::max(0.0, v * a.timeHeadway + brakeTerm);
    const double sEff = std::max(gap, 0.20);
    const double ratioS = sStar / sEff;
    const double gapRatio = sEff / std::max(sStar, 1.0);
    double intWeight = 1.0;
    if (gapRatio > 1.0) {
        if (gapRatio >= 1.35) {
            intWeight = 0.0;
        } else {
            const double u = (gapRatio - 1.0) * (1.0 / 0.35);
            intWeight = 1.0 - (3.0 * u * u - 2.0 * u * u * u);
        }
    }
    double accel = aFree - intWeight * spec.maxAccel * ratioS * ratioS;

    constexpr double kHardMinGap = 2.0;
    if (dv > 0.0 && gap < kHardMinGap + v * 0.65) {
        const double avail = std::max(gap - kHardMinGap, 0.15);
        const double bReq = (dv * dv) / (2.0 * avail) + 1.0;
        if (bReq > -accel) {
            accel = -bReq;
        }
    }
    if (gap < kHardMinGap) {
        accel = -spec.maxDecel;
    }
    return Clamp(accel, -spec.maxDecel, spec.maxAccel);
}

void TrafficSim::UpdateLaneChangeDecisions(bool warmup) {
    if (warmup) {
        return;
    }
    const int laneCount = static_cast<int>(config_.road.lanes.size());
    for (std::size_t i = 0; i < agents_.size(); ++i) {
        AgentState& a = agents_[i];
        if (a.isParked || a.turnState == TurnState::TurningRight || a.turnState == TurnState::PlannedRight) {
            continue;
        }
        if (a.lcCooldown > 0.0) {
            a.lcCooldown = std::max(0.0, a.lcCooldown - kFixedDt);
        }

        if (a.lcState == LaneChangeState::PreSignal) {
            if (!IsTargetLaneGapSafe(i, a.targetLane)) {
                // Remove reservation from target lane bucket immediately.
                auto& tgtB = laneBuckets_[static_cast<std::size_t>(a.targetLane)];
                tgtB.erase(std::remove(tgtB.begin(), tgtB.end(), i), tgtB.end());
                a.lcState = LaneChangeState::None;
                a.targetLane = a.currentLane;
                a.lcTimer = 0.0;
                a.indicatorTimer = 0.0;
                a.indicatorDir = 0;
                a.lcCooldown = 0.5;
                continue;
            }
            a.lcTimer += kFixedDt;
            a.indicatorTimer += kFixedDt;
            if (a.lcTimer >= kPreSignalSec) {
                a.lcState = LaneChangeState::Moving;
                a.lcTimer = 0.0;
                a.lcStartLat = config_.road.lanes[static_cast<std::size_t>(a.currentLane)].lateralCenter;
                a.lcTargetLat = config_.road.lanes[static_cast<std::size_t>(a.targetLane)].lateralCenter;
                a.lcDuration = a.isHero
                    ? ((config_.scene == SceneId::Scene1Bridge && a.targetLane == 0) ? 1.15 : 2.2)
                    : 2.3;
            }
            continue;
        }

        if (a.lcState == LaneChangeState::Moving) {
            a.lcTimer += kFixedDt;
            a.indicatorTimer += kFixedDt;
            if (a.lcTimer >= a.lcDuration) {
                auto& oldB = laneBuckets_[static_cast<std::size_t>(a.currentLane)];
                oldB.erase(std::remove(oldB.begin(), oldB.end(), i), oldB.end());
                a.currentLane = a.targetLane;
                a.lcState = LaneChangeState::None;
                a.lcTimer = 0.0;
                a.indicatorTimer = 0.0;
                a.indicatorDir = 0;
                a.lcCooldown = a.isHero ? ((config_.scene == SceneId::Scene1Bridge) ? 0.10 : 1.5) : 3.5;
            }
            continue;
        }

        if (!a.allowLaneChange || a.lcCooldown > 0.0 || a.speed < 6.0) {
            continue;
        }
        if (config_.road.hasIntersection && std::abs(a.z) < 35.0) {
            continue;
        }

        double curGap = 0.0;
        double curLeaderV = 0.0;
        const int curLeader = FindLeaderInLane(i, a.currentLane, curGap, curLeaderV);
        const double triggerDist = (a.isHero && config_.scene == SceneId::Scene1Bridge)
            ? 52.0
            : std::max(38.0, a.speed * 1.9);
        const bool blockedAhead = (curLeader >= 0) && (curGap < triggerDist) && (curLeaderV < a.desiredSpeed - 2.0);

        const bool heroWantsReturn = a.isHero &&
            (config_.scene == SceneId::Scene1Bridge) &&
            (a.currentLane != 0) &&
            (config_.road.lanes[0].direction == a.direction);

        if (!blockedAhead && !heroWantsReturn) {
            continue;
        }

        int bestTarget = -1;
        double bestScore = 0.0;
        for (int cand = 0; cand < laneCount; ++cand) {
            if (cand == a.currentLane) {
                continue;
            }
            const LaneSpec& candLs = config_.road.lanes[static_cast<std::size_t>(cand)];
            if (candLs.isParked || candLs.isCrossAxis != a.isCrossAxis || candLs.direction != a.direction) {
                continue;
            }
            const double dLat = std::abs(
                candLs.lateralCenter -
                config_.road.lanes[static_cast<std::size_t>(a.currentLane)].lateralCenter);
            if (dLat > 4.5) {
                continue;
            }
            if (!IsTargetLaneGapSafe(i, cand)) {
                continue;
            }
            double candGap = 0.0;
            double candLeaderV = 0.0;
            const int candLeader = FindLeaderInLane(i, cand, candGap, candLeaderV);
            if (blockedAhead) {
                const bool muchClearer = (candLeader < 0) || (candGap > curGap + 22.0) ||
                                         (candLeaderV > curLeaderV + 2.5 && candGap > 24.0);
                if (muchClearer) {
                    const double score = (candLeader < 0) ? 1000.0 : (candGap + (candLeaderV - curLeaderV) * 5.0);
                    if (score > bestScore) {
                        bestScore = score;
                        bestTarget = cand;
                    }
                }
            } else if (heroWantsReturn && cand == 0) {
                const bool innerOpen = (candLeader < 0) || (candGap > 70.0);
                if (innerOpen) {
                    bestTarget = cand;
                    bestScore = 500.0;
                }
            }
        }

        if (bestTarget >= 0) {
            a.targetLane = bestTarget;
            a.lcState = LaneChangeState::PreSignal;
            a.lcTimer = 0.0;
            a.indicatorTimer = 0.0;
            // Reserve target lane immediately for subsequent agents on the same tick.
            laneBuckets_[static_cast<std::size_t>(bestTarget)].push_back(i);
            const double startLat = config_.road.lanes[static_cast<std::size_t>(a.currentLane)].lateralCenter;
            const double endLat = config_.road.lanes[static_cast<std::size_t>(a.targetLane)].lateralCenter;
            const double latDelta = endLat - startLat;
            const double rightDelta = a.isCrossAxis
                ? ((a.direction > 0) ? latDelta : -latDelta)
                : ((a.direction < 0) ? latDelta : -latDelta);
            a.indicatorDir = (rightDelta >= 0.0) ? +1 : -1;
        }
    }
}

void TrafficSim::UpdateLongitudinalAndLateral(bool warmup) {
    const std::size_t n = agents_.size();

    SignalPhase sigPhase = SignalPhase::NS_Green;
    double sigRem = 0.0;
    if (config_.road.hasIntersection) {
        EvalSignalPhase(simClock_, sigPhase, sigRem);
        RefreshIntersectionBoxClear();
    }

    // 1. Evaluate longitudinal IDM accelerations (zero heap allocations).
    for (std::size_t i = 0; i < n; ++i) {
        const AgentState& a = agents_[i];
        if (a.isParked) {
            continue;
        }
        double gapCur = std::numeric_limits<double>::infinity();
        double vCur = a.desiredSpeed;
        const int idxCur = FindLeaderInLane(i, a.currentLane, gapCur, vCur);

        double accel = ComputeIdmAccel(a, gapCur, vCur, idxCur >= 0);
        if (warmup && a.isHero && gapCur > 45.0) {
            accel = 0.0;
        }
        double minGap = gapCur;
        double minLeaderV = vCur;

        if (a.lcState == LaneChangeState::PreSignal) {
            double gapTgt = std::numeric_limits<double>::infinity();
            double vTgt = a.desiredSpeed;
            const int idxTgt = FindLeaderInLane(i, a.targetLane, gapTgt, vTgt);
            if (gapCur > std::max(26.0, a.speed * 0.90)) {
                accel = ComputeIdmAccel(a, gapTgt, vTgt, idxTgt >= 0);
            }
        } else if (a.lcState == LaneChangeState::Moving) {
            double gapTgt = std::numeric_limits<double>::infinity();
            double vTgt = a.desiredSpeed;
            const int idxTgt = FindLeaderInLane(i, a.targetLane, gapTgt, vTgt);
            const double accelTgt = ComputeIdmAccel(a, gapTgt, vTgt, idxTgt >= 0);
            const double u = Clamp(a.lcTimer / std::max(0.1, a.lcDuration), 0.0, 1.0);
            if (u >= 0.45 || gapCur > std::max(24.0, a.speed * 0.85)) {
                accel = accelTgt;
                minGap = gapTgt;
                minLeaderV = vTgt;
            } else {
                if (accelTgt < accel) {
                    accel = accelTgt;
                }
                if (gapTgt < minGap) {
                    minGap = gapTgt;
                    minLeaderV = vTgt;
                }
            }
        }

        if (a.turnState == TurnState::PlannedRight) {
            const double distToCorner = a.z - a.turnCenterZ;
            if (distToCorner > 0.0 && distToCorner < 28.0) {
                const double targetV = 7.2 + 6.5 * Clamp(distToCorner * (1.0 / 28.0), 0.0, 1.0);
                const double cornerAccel = Clamp((targetV - a.speed) * 2.2, -4.5, 2.5);
                accel = std::min(accel, cornerAccel);
            }
        } else if (a.turnState == TurnState::TurningRight) {
            const double turnV = 7.4;
            accel = Clamp((turnV - a.speed) * 2.5, -3.5, 3.0);
        }

        double barGap = std::numeric_limits<double>::infinity();
        if (config_.road.hasIntersection) {
            const double barAccel = ComputeStopBarAccel(a, sigPhase, sigRem, barGap);
            if (barAccel < accel) {
                accel = barAccel;
            }
        }

        scratchAccels_[i] = accel;
        scratchLeaderGaps_[i] = minGap;
        scratchLeaderSpeeds_[i] = minLeaderV;
        scratchStopBarGaps_[i] = barGap;
    }

    simClock_ += kFixedDt;

    const RoadProfile& road = config_.road;
    const RoadCache& rc = roadCache_;

    // 2. Integrate kinematics, suspension, steering, roll, pitch, spin, and lights.
    for (std::size_t i = 0; i < n; ++i) {
        AgentState& a = agents_[i];
        a.prevPose = a.currentPose;
        a.discontinuity = false;

        if (a.isParked) {
            a.currentPose.speed = 0.0f;
            if (warmup) {
                a.prevPose = a.currentPose;
            }
            continue;
        }

        const VehicleSpec& spec = GetVehicleSpec(a.model);
        const SpecDerived& dSpec = GetSpecDerived(a.model);

        a.longAccel = scratchAccels_[i];
        const double oldSpeed = a.speed;
        double newSpeed = std::max(0.0, oldSpeed + a.longAccel * kFixedDt);
        if (scratchLeaderGaps_[i] < 2.2 && newSpeed > scratchLeaderSpeeds_[i]) {
            newSpeed = std::max(0.0, scratchLeaderSpeeds_[i]);
            a.longAccel = (newSpeed - oldSpeed) * static_cast<double>(kFixedHz);
        }
        if (scratchStopBarGaps_[i] < 0.55) {
            newSpeed = 0.0;
            a.longAccel = (newSpeed - oldSpeed) * static_cast<double>(kFixedHz);
        }
        a.speed = newSpeed;
        const double avgSpeed = 0.5 * (oldSpeed + newSpeed);

        double worldX = a.lastWorldX;
        double worldZ = a.lastWorldZ;
        double yaw = static_cast<double>(a.currentPose.yaw);
        double cy = 1.0;
        double sy = 0.0;
        bool haveTrigYaw = false;
        double kappaRoad = 0.0;
        double aLatManeuver = 0.0;
        double roadGradeAlong = 0.0;
        double macroHeightCenter = 0.0;
        double macroGradeNegZ = 0.0;
        double macroCurvZ = 0.0; // d2h/dz2 for steep hills
        double groundSpeed = a.speed;

        if (a.turnState == TurnState::PlannedRight) {
            if (a.z - a.turnCenterZ < 30.0) {
                a.indicatorDir = +1;
                a.indicatorTimer += kFixedDt;
            }
        }

        if (a.turnState == TurnState::TurningRight) {
            a.indicatorDir = +1;
            a.indicatorTimer += kFixedDt;
            const double ds = avgSpeed * kFixedDt;
            a.turnAngle += ds / a.turnRadius;
            if (a.turnAngle >= kHalfPi) {
                const double extraS = (a.turnAngle - kHalfPi) * a.turnRadius;
                a.turnState = TurnState::Completed;
                a.isCrossAxis = true;
                a.currentLane = a.turnTargetLane;
                a.targetLane = a.turnTargetLane;
                a.direction = +1;
                a.z = a.turnCenterX + extraS;
                a.lat = road.lanes[static_cast<std::size_t>(a.turnTargetLane)].lateralCenter;
                a.latVel = 0.0;
                a.latAccel = 0.0;
                a.indicatorDir = 0;
                a.indicatorTimer = 0.0;
                worldX = a.z;
                worldZ = a.lat;
                yaw = kHalfPi;
                kappaRoad = 0.0;
            } else {
                worldX = a.turnCenterX - a.turnRadius * std::cos(a.turnAngle);
                worldZ = a.turnCenterZ - a.turnRadius * std::sin(a.turnAngle);
                yaw = a.turnAngle;
                kappaRoad = 1.0 / a.turnRadius;
            }
            macroHeightCenter = EvalMacroHeightFast(a.isCrossAxis ? worldX : worldZ, &macroGradeNegZ);
        } else if (!a.isCrossAxis) {
            const double dz = static_cast<double>(a.direction) * avgSpeed * kFixedDt * a.lastInvArc;
            a.z += dz;

            if (a.turnState == TurnState::PlannedRight && a.z <= a.turnCenterZ) {
                const double overshoot = a.turnCenterZ - a.z;
                a.turnState = TurnState::TurningRight;
                a.turnAngle = overshoot / a.turnRadius;
                worldX = a.turnCenterX - a.turnRadius * std::cos(a.turnAngle);
                worldZ = a.turnCenterZ - a.turnRadius * std::sin(a.turnAngle);
                yaw = a.turnAngle;
                kappaRoad = 1.0 / a.turnRadius;
                macroHeightCenter = EvalMacroHeightFast(worldZ, &macroGradeNegZ);
            } else {
                double wVel = 0.0;
                double wAcc = 0.0;
                const double wander = ComputeWander(a, simClock_, wVel, wAcc);
                double laneBaseLat = road.lanes[static_cast<std::size_t>(a.currentLane)].lateralCenter;
                double lcVel = 0.0;
                double lcAcc = 0.0;
                if (a.lcState == LaneChangeState::Moving) {
                    const double T = std::max(0.1, a.lcDuration);
                    const double invT = 1.0 / T;
                    const double u = Clamp(a.lcTimer * invT, 0.0, 1.0);
                    const double u2 = u * u;
                    const double u3 = u2 * u;
                    const double u4 = u3 * u;
                    const double u5 = u4 * u;
                    const double s = 10.0 * u3 - 15.0 * u4 + 6.0 * u5;
                    const double ds = (30.0 * u2 - 60.0 * u3 + 30.0 * u4) * invT;
                    const double d2s = (60.0 * u - 180.0 * u2 + 120.0 * u3) * (invT * invT);
                    const double span = a.lcTargetLat - a.lcStartLat;
                    laneBaseLat = a.lcStartLat + span * s;
                    lcVel = span * ds;
                    lcAcc = span * d2s;
                }
                a.lat = laneBaseLat + wander;
                a.latVel = lcVel + wVel;
                a.latAccel = lcAcc + wAcc;

                const RoadSample rs = SampleRoadFast(a.z, a.lat, &macroCurvZ);
                worldX = rs.worldX;
                worldZ = a.z;
                macroHeightCenter = rs.height;
                macroGradeNegZ = rs.grade;

                const double invArc = rc.hasBend ? (1.0 / std::sqrt(1.0 + rs.slope * rs.slope)) : 1.0;
                a.lastInvArc = invArc;
                const double vzRoad = static_cast<double>(a.direction) * a.speed * invArc;
                const double vxRoad = rs.slope * vzRoad;
                const double vx = vxRoad + a.latVel;
                const double vz = vzRoad;
                groundSpeed = std::sqrt(vx * vx + vz * vz);
                yaw = (a.direction < 0) ? rs.yaw : (kPi + rs.yaw);
                if (a.speed > 0.25 && groundSpeed > 1e-6) {
                    const double invGS = 1.0 / groundSpeed;
                    sy = vx * invGS;
                    cy = -vz * invGS;
                    haveTrigYaw = true;
                    if (a.direction < 0) {
                        yaw = FastAtan2(vx, -vz);
                    } else {
                        yaw = kPi + FastAtan2(-vx, vz);
                    }
                }
                const double dirSign = (a.direction < 0) ? 1.0 : -1.0;
                kappaRoad = dirSign * rs.curvature;
                aLatManeuver = dirSign * a.latAccel;
                roadGradeAlong = rs.grade * dirSign;
            }
        } else {
            a.z += static_cast<double>(a.direction) * avgSpeed * kFixedDt;
            double wVel = 0.0;
            double wAcc = 0.0;
            const double wander = (a.speed > 0.5) ? ComputeWander(a, simClock_, wVel, wAcc) : 0.0;
            const double laneBaseLat = road.lanes[static_cast<std::size_t>(a.currentLane)].lateralCenter;
            a.lat = laneBaseLat + wander;
            a.latVel = wVel;
            a.latAccel = wAcc;
            worldX = a.z;
            worldZ = a.lat;
            macroHeightCenter = EvalMacroHeightFast(worldX, &macroGradeNegZ);
            const double dirSign = (a.direction > 0) ? 1.0 : -1.0;
            if (a.speed > 0.25) {
                yaw = (a.direction > 0)
                    ? (kHalfPi + std::atan2(a.latVel, a.speed))
                    : (-kHalfPi + std::atan2(-a.latVel, a.speed));
            } else {
                yaw = (a.direction > 0) ? kHalfPi : -kHalfPi;
            }
            kappaRoad = 0.0;
            aLatManeuver = dirSign * a.latAccel;
            roadGradeAlong = 0.0;
            groundSpeed = std::sqrt(a.speed * a.speed + a.latVel * a.latVel);
        }

        const double kappaManeuver = (a.speed > 2.0) ? (aLatManeuver / (a.speed * a.speed)) : 0.0;
        const double kappaTotal = kappaRoad + kappaManeuver;
        double steerFL = 0.0;
        double steerFR = 0.0;
        if (std::abs(kappaTotal) > 1e-9) {
            steerFL = Clamp(
                FastAtan2(spec.wheelbase * kappaTotal, 1.0 + spec.halfTrack * kappaTotal), -0.55, 0.55);
            steerFR = Clamp(
                FastAtan2(spec.wheelbase * kappaTotal, 1.0 - spec.halfTrack * kappaTotal), -0.55, 0.55);
        }

        const double aLatTotal = a.speed * a.speed * kappaRoad + aLatManeuver;
        const double targetRoll = Clamp(aLatTotal * spec.rollGain, -0.10, 0.10);
        constexpr double kOmegaRoll = 10.5;
        constexpr double kZetaRoll = 0.60;
        const double rollAcc = (kOmegaRoll * kOmegaRoll) * (targetRoll - a.dynRoll) -
                               (2.0 * kZetaRoll * kOmegaRoll) * a.dynRollVel;
        a.dynRollVel += rollAcc * kFixedDt;
        a.dynRoll += a.dynRollVel * kFixedDt;

        const double targetPitch = Clamp(a.longAccel * spec.pitchGain, -0.08, 0.06);
        constexpr double kOmegaPitch = 11.5;
        constexpr double kZetaPitch = 0.62;
        const double pitchAcc = (kOmegaPitch * kOmegaPitch) * (targetPitch - a.dynPitch) -
                                (2.0 * kZetaPitch * kOmegaPitch) * a.dynPitchVel;
        a.dynPitchVel += pitchAcc * kFixedDt;
        a.dynPitch += a.dynPitchVel * kFixedDt;

        // Four-wheel independent 2-DOF quarter-car suspension (4 substeps per 120 Hz tick).
        // Smooth macro elevation (grade + hill + long-wave undulations) uses local quadratic
        // Taylor expansion around the tick's road sample (accurate to < 0.02 mm with zero extra trig),
        // while narrow bridge expansion joints are sampled at each wheel's exact substep world coordinate.
        if (!haveTrigYaw) {
            FastSinCos(yaw, sy, cy);
        }
        const double halfL = 0.5 * spec.wheelbase;
        const double ht = spec.halfTrack;
        const double wLx[4] = { -ht,  ht, -ht,  ht };
        const double wLz[4] = { -halfL, -halfL,  halfL,  halfL };

        const double omegaS2 = dSpec.omegaS2;
        const double cS = dSpec.cS;
        constexpr double kOmegaU = 112.0;
        constexpr double kOmegaU2 = kOmegaU * kOmegaU;
        constexpr double kZetaT = 0.12;
        constexpr double kCT = 2.0 * kZetaT * kOmegaU;
        constexpr double kInvMassRatio = 1.0 / 0.10;
        constexpr int kSubsteps = 4;
        constexpr double kSubDt = kFixedDt / static_cast<double>(kSubsteps);
        const double vGrade = a.speed * roadGradeAlong;

        // Subtle left/right micro-texture evaluated once per axle (0 trig inside substep loop).
        double microBase[4] = { 0.0, 0.0, 0.0, 0.0 };
        if (rc.hasMicro) {
            const double axisCenter = a.isCrossAxis ? worldX : worldZ;
            const double zWrapped = WrapPeriodFast(axisCenter, 27.0, rc.invMicro27) * rc.kwMicro;
            const double latBase = a.isCrossAxis ? worldZ : a.lat;
            double sL = 0.0, cL = 0.0, sR = 0.0, cR = 0.0;
            FastSinCos(zWrapped + (latBase - ht) * 0.45, sL, cL);
            FastSinCos(zWrapped + (latBase + ht) * 0.45, sR, cR);
            microBase[0] = microBase[2] = road.microTextureAmp * sL;
            microBase[1] = microBase[3] = road.microTextureAmp * sR;
        }

        const double axisRef = a.isCrossAxis ? worldX : worldZ;
        const double dxStep = (worldX - a.lastWorldX) * (1.0 / static_cast<double>(kSubsteps));
        const double dzStep = (worldZ - a.lastWorldZ) * (1.0 / static_cast<double>(kSubsteps));

        double wOffAxis[4];
        for (int w = 0; w < 4; ++w) {
            wOffAxis[w] = a.isCrossAxis
                ? (wLx[w] * cy - wLz[w] * sy)
                : (wLx[w] * sy + wLz[w] * cy);
        }

        for (int sub = 1; sub <= kSubsteps; ++sub) {
            const double baseAxis = a.isCrossAxis
                ? (a.lastWorldX + dxStep * static_cast<double>(sub))
                : (a.lastWorldZ + dzStep * static_cast<double>(sub));

            for (int w = 0; w < 4; ++w) {
                const double wAxis = baseAxis + wOffAxis[w];
                const double dAxis = wAxis - axisRef;
                const double hw = macroHeightCenter - macroGradeNegZ * dAxis +
                                  0.5 * macroCurvZ * dAxis * dAxis +
                                  microBase[w] + EvalJointFast(wAxis);

                CornerSusp& c = a.corners[static_cast<std::size_t>(w)];
                const double aS = omegaS2 * (c.yUnsprung - c.ySprung) + cS * (c.vUnsprung - c.vSprung);
                const double aU = -kInvMassRatio * aS + kOmegaU2 * (hw - c.yUnsprung) +
                                  kCT * (vGrade - c.vUnsprung);
                c.vSprung += aS * kSubDt;
                c.ySprung += c.vSprung * kSubDt;
                c.vUnsprung += aU * kSubDt;
                c.yUnsprung += c.vUnsprung * kSubDt;
            }
        }

        const double worldY = 0.25 * (
            a.corners[0].ySprung + a.corners[1].ySprung +
            a.corners[2].ySprung + a.corners[3].ySprung);

        for (int w = 0; w < 4; ++w) {
            auto& c = a.corners[static_cast<std::size_t>(w)];
            const double rawComp = (c.yUnsprung - c.ySprung) + wLz[w] * a.dynPitch - wLx[w] * a.dynRoll;
            c.compression = Clamp(rawComp, -spec.maxDroop, spec.maxCompression);
        }

        const double dxW = worldX - a.lastWorldX;
        const double dyW = worldY - a.lastWorldY;
        const double dzW = worldZ - a.lastWorldZ;
        const double arcLen = std::sqrt(dxW * dxW + dyW * dyW + dzW * dzW);
        a.wheelSpin += arcLen * dSpec.invWheelRadius;
        a.lastWorldX = worldX;
        a.lastWorldY = worldY;
        a.lastWorldZ = worldZ;

        const bool stoppedAtObstacle = (a.speed < 0.3) &&
            (scratchLeaderGaps_[i] < 12.0 || scratchStopBarGaps_[i] < 8.0);
        if (a.longAccel < -1.1 || stoppedAtObstacle) {
            a.brakeLightOn = true;
        } else if (a.longAccel > -0.5 && a.speed >= 0.3) {
            a.brakeLightOn = false;
        }
        std::uint32_t lights = config_.nightLights ? (Light::Head | Light::Tail) : 0u;
        if (a.brakeLightOn) {
            lights |= Light::Brake;
        }
        const bool blinkerActive = (a.lcState != LaneChangeState::None ||
                                    a.turnState == TurnState::TurningRight ||
                                    (a.turnState == TurnState::PlannedRight && a.indicatorDir != 0));
        if (blinkerActive && a.indicatorDir != 0) {
            const double phase = std::fmod(a.indicatorTimer, kIndicatorPeriodSec);
            if (phase < 0.5 * kIndicatorPeriodSec) {
                lights |= (a.indicatorDir < 0) ? Light::Left : Light::Right;
            }
        }

        const double roadPitch = (roadGradeAlong == 0.0) ? 0.0 : FastAtan(roadGradeAlong);

        Pose& p = a.currentPose;
        p.x = static_cast<float>(worldX);
        p.y = static_cast<float>(worldY);
        p.z = static_cast<float>(worldZ);
        p.yaw = static_cast<float>(yaw);
        p.pitch = static_cast<float>(roadPitch + a.dynPitch);
        p.roll = static_cast<float>(a.dynRoll);
        p.speed = static_cast<float>(groundSpeed);
        const float spinF = static_cast<float>(a.wheelSpin);
        p.wheels[0] = { static_cast<float>(steerFL), spinF, static_cast<float>(a.corners[0].compression) };
        p.wheels[1] = { static_cast<float>(steerFR), spinF, static_cast<float>(a.corners[1].compression) };
        p.wheels[2] = { 0.0f, spinF, static_cast<float>(a.corners[2].compression) };
        p.wheels[3] = { 0.0f, spinF, static_cast<float>(a.corners[3].compression) };
        p.lights = lights;
        if (warmup) {
            a.prevPose = p;
        }
    }
}

bool TrafficSim::IsSpawnSlotClear(std::size_t selfIdx, int lane, double z, double speed) const noexcept {
    const AgentState& self = agents_[selfIdx];
    const VehicleSpec& selfSpec = GetVehicleSpec(self.model);
    const LaneSpec& ls = config_.road.lanes[static_cast<std::size_t>(lane)];
    const double baseMargin = (config_.scene == SceneId::Scene5SfHill)
        ? 18.0
        : (config_.road.hasIntersection ? 24.0 : 38.0);

    const auto& bucket = ls.isParked
        ? parkedBuckets_[static_cast<std::size_t>(lane)]
        : laneBuckets_[static_cast<std::size_t>(lane)];

    for (std::size_t j : bucket) {
        if (j == selfIdx) {
            continue;
        }
        const AgentState& other = agents_[j];
        const VehicleSpec& otherSpec = GetVehicleSpec(other.model);
        const double dz = std::abs(z - other.z);
        const double minGap = selfSpec.frontOverhang + otherSpec.rearOverhang +
                              otherSpec.frontOverhang + selfSpec.rearOverhang +
                              baseMargin + std::abs(speed - other.speed) * 2.0;
        if (dz < minGap) {
            return false;
        }
    }
    return true;
}

void TrafficSim::RecycleOutOfWindow(bool warmup) {
    if (warmup || !config_.enableRecycling || agents_.empty()) {
        return;
    }

    if (config_.road.hasIntersection) {
        for (std::size_t i = 0; i < agents_.size(); ++i) {
            AgentState& a = agents_[i];
            if (a.isHero || !a.allowRecycle || a.isParked) {
                continue;
            }
            const bool exited = (a.direction < 0) ? (a.z < -170.0) : (a.z > 170.0);
            if (!exited) {
                continue;
            }
            const int lane = a.currentLane;
            const double laneLimit = config_.road.lanes[static_cast<std::size_t>(lane)].speedLimit;
            const double newSpeed = rng_.NextRange(std::max(10.0, laneLimit - 2.5), laneLimit + 0.5);
            bool placed = false;
            double candPos = 0.0;
            for (int attempt = 0; attempt < 8; ++attempt) {
                const double dist = 130.0 + 18.0 * static_cast<double>(attempt) + rng_.NextRange(0.0, 12.0);
                candPos = (a.direction < 0) ? dist : -dist;
                if (IsSpawnSlotClear(i, lane, candPos, newSpeed)) {
                    placed = true;
                    break;
                }
            }
            if (!placed) {
                continue;
            }
            a.id = nextVehicleId_++;
            a.appearanceSeed = rng_.NextU32();
            a.z = candPos;
            a.speed = newSpeed;
            a.desiredSpeed = laneLimit;
            a.wheelSpin = 0.0;
            a.lat = config_.road.lanes[static_cast<std::size_t>(lane)].lateralCenter;
            InitAgentPoseAndSuspension(a);
        }
        return;
    }

    const double heroZ = agents_[heroIdx_].z;
    const bool denseHill = (config_.scene == SceneId::Scene5SfHill);

    for (std::size_t i = 0; i < agents_.size(); ++i) {
        AgentState& a = agents_[i];
        if (a.isHero || !a.allowRecycle) {
            continue;
        }
        const double relZ = a.z - heroZ;
        bool needsRecycle = false;
        bool spawnAhead = true;

        if (a.isParked) {
            if (relZ > 125.0) {
                needsRecycle = true;
                spawnAhead = true;
            }
        } else if (a.direction < 0) {
            const double rearLimit = denseHill
                ? 145.0
                : ((config_.scene == SceneId::Scene1Bridge && simClock_ < 16.0) ? 320.0 : 185.0);
            const double frontLimit = denseHill ? -410.0 : -480.0;
            if (relZ > rearLimit) {
                needsRecycle = true;
                spawnAhead = true;
            } else if (relZ < frontLimit) {
                needsRecycle = true;
                spawnAhead = false;
            }
        } else {
            if (relZ > (denseHill ? 140.0 : 120.0)) {
                needsRecycle = true;
                spawnAhead = true;
            }
        }

        if (!needsRecycle) {
            continue;
        }

        const int lane = a.currentLane;
        const double laneLimit = config_.road.lanes[static_cast<std::size_t>(lane)].speedLimit;
        double newSpeed = 0.0;
        if (!a.isParked) {
            if (denseHill) {
                newSpeed = rng_.NextRange(std::max(14.0, laneLimit - 1.5), laneLimit + 1.0);
            } else {
                newSpeed = (a.direction < 0)
                    ? rng_.NextRange(std::max(16.0, laneLimit - 12.0), laneLimit + 4.0)
                    : rng_.NextRange(std::max(16.0, laneLimit - 6.0), laneLimit + 2.0);
            }
        }

        bool placed = false;
        double candidateZ = 0.0;
        for (int attempt = 0; attempt < 8; ++attempt) {
            if (a.isParked) {
                candidateZ = heroZ - 300.0 - 15.0 * static_cast<double>(attempt) - rng_.NextRange(0.0, 12.0);
            } else if (a.direction < 0) {
                if (denseHill) {
                    candidateZ = spawnAhead
                        ? (heroZ - 315.0 - 12.0 * static_cast<double>(attempt) - rng_.NextRange(0.0, 10.0))
                        : (heroZ + 95.0 + 7.0 * static_cast<double>(attempt) + rng_.NextRange(0.0, 6.0));
                } else {
                    candidateZ = spawnAhead
                        ? (heroZ - 260.0 - 20.0 * static_cast<double>(attempt) - rng_.NextRange(0.0, 15.0))
                        : (heroZ + 85.0 + 10.0 * static_cast<double>(attempt) + rng_.NextRange(0.0, 8.0));
                }
            } else {
                candidateZ = heroZ - 320.0 - 25.0 * static_cast<double>(attempt) - rng_.NextRange(0.0, 20.0);
            }
            if (IsSpawnSlotClear(i, lane, candidateZ, newSpeed)) {
                placed = true;
                break;
            }
        }
        if (!placed) {
            continue;
        }

        a.id = nextVehicleId_++;
        a.appearanceSeed = rng_.NextU32();
        a.targetLane = lane;
        a.z = candidateZ;
        a.speed = newSpeed;
        a.desiredSpeed = newSpeed;
        a.allowLaneChange = !a.isParked && (config_.scene != SceneId::Scene4PanningBoulevard || a.direction < 0);
        a.lcCooldown = rng_.NextRange(1.5, 4.0);
        a.wheelSpin = 0.0;
        double wVel = 0.0;
        double wAcc = 0.0;
        a.lat = config_.road.lanes[static_cast<std::size_t>(lane)].lateralCenter +
                ComputeWander(a, simClock_, wVel, wAcc);
        InitAgentPoseAndSuspension(a);
    }
}

void TrafficSim::StepInternal(bool warmup) {
    BuildLaneBuckets();
    UpdateLaneChangeDecisions(warmup);
    UpdateLongitudinalAndLateral(warmup);
    RecycleOutOfWindow(warmup);
}

void TrafficSim::RebuildPublished() noexcept {
    const std::size_t n = agents_.size();
    for (std::size_t i = 0; i < n; ++i) {
        const AgentState& a = agents_[i];
        Vehicle& dst = published_[i];
        dst.id = a.id;
        dst.model = a.model;
        dst.appearanceSeed = a.appearanceSeed;
        dst.previous = a.discontinuity ? a.currentPose : a.prevPose;
        dst.current = a.currentPose;
    }
}

void TrafficSim::RecordSnapshot() noexcept {
    Snapshot& snap = history_[tick_ % history_.size()];
    snap.tick = tick_;
    snap.valid = true;
    const std::size_t n = agents_.size();
    for (std::size_t i = 0; i < n; ++i) {
        const AgentState& a = agents_[i];
        SnapEntry& e = snap.entries[i];
        e.id = a.id;
        e.model = a.model;
        e.appearanceSeed = a.appearanceSeed;
        e.pose = a.currentPose;
        e.discontinuity = a.discontinuity;
    }
}

void TrafficSim::Step() {
    StepInternal(false);
    ++tick_;
    RebuildPublished();
    RecordSnapshot();
}

void TrafficSim::Step(std::uint64_t ticks) {
    for (std::uint64_t i = 0; i < ticks; ++i) {
        Step();
    }
}

const TrafficSim::Snapshot* TrafficSim::FindSnapshot(std::uint64_t tick) const noexcept {
    const Snapshot& s = history_[tick % history_.size()];
    if (s.valid && s.tick == tick) {
        return &s;
    }
    return nullptr;
}

Pose TrafficSim::LerpPose(const Pose& a, const Pose& b, float alpha) noexcept {
    const float t = static_cast<float>(Clamp(static_cast<double>(alpha), 0.0, 1.0));
    const float u = 1.0f - t;
    Pose out{};
    out.x = a.x * u + b.x * t;
    out.y = a.y * u + b.y * t;
    out.z = a.z * u + b.z * t;
    const double dYaw = WrapAnglePi(static_cast<double>(b.yaw) - static_cast<double>(a.yaw));
    out.yaw = static_cast<float>(static_cast<double>(a.yaw) + dYaw * static_cast<double>(t));
    out.pitch = a.pitch * u + b.pitch * t;
    out.roll = a.roll * u + b.roll * t;
    out.speed = a.speed * u + b.speed * t;
    for (int w = 0; w < 4; ++w) {
        out.wheels[w].steer = a.wheels[w].steer * u + b.wheels[w].steer * t;
        out.wheels[w].spin = a.wheels[w].spin * u + b.wheels[w].spin * t;
        out.wheels[w].compression = a.wheels[w].compression * u + b.wheels[w].compression * t;
    }
    out.lights = (t < 0.5f) ? a.lights : b.lights;
    return out;
}

void TrafficSim::SampleAt(double timeSec, std::vector<Vehicle>& out) {
    const double clampedTime = std::max(0.0, timeSec);
    const double exactTick = clampedTime * static_cast<double>(kFixedHz);
    const double roundedTick = std::round(exactTick);
    std::uint64_t k = 0;
    double alpha = 0.0;
    if (std::abs(exactTick - roundedTick) < 1e-7) {
        k = static_cast<std::uint64_t>(std::max(0.0, roundedTick));
        alpha = 0.0;
    } else {
        k = static_cast<std::uint64_t>(std::floor(exactTick));
        alpha = exactTick - static_cast<double>(k);
    }

    const std::uint64_t neededMaxTick = (alpha > 0.0) ? (k + 1) : k;
    const std::uint64_t neededMinTick = (k > 0) ? (k - 1) : 0;

    if (tick_ > neededMaxTick && FindSnapshot(neededMinTick) == nullptr) {
        const Config saved = config_;
        Reset(saved);
    }
    if (FindSnapshot(neededMinTick) == nullptr && neededMinTick < tick_) {
        const Config saved = config_;
        Reset(saved);
    }
    while (tick_ < neededMaxTick) {
        Step();
    }

    const Snapshot* snapK = FindSnapshot(k);
    const Snapshot* snapPrev = (k > 0) ? FindSnapshot(k - 1) : snapK;
    const Snapshot* snapNext = (alpha > 0.0) ? FindSnapshot(k + 1) : snapK;

    if (snapK == nullptr || snapNext == nullptr) {
        out = published_;
        return;
    }

    const std::size_t count = snapNext->entries.size();
    out.resize(count);
    const float fAlpha = static_cast<float>(alpha);

    for (std::size_t i = 0; i < count; ++i) {
        const SnapEntry& eNext = snapNext->entries[i];
        const SnapEntry& eK = snapK->entries[i];
        const SnapEntry& ePrev = (snapPrev != nullptr) ? snapPrev->entries[i] : eK;

        Vehicle& v = out[i];
        if (alpha == 0.0) {
            v.id = eK.id;
            v.model = eK.model;
            v.appearanceSeed = eK.appearanceSeed;
            v.current = eK.pose;
            if (k == 0 || eK.discontinuity || ePrev.id != eK.id) {
                v.previous = eK.pose;
            } else {
                v.previous = ePrev.pose;
            }
        } else {
            const bool nextDiscont = eNext.discontinuity || (eNext.id != eK.id);
            if (nextDiscont) {
                v.id = eNext.id;
                v.model = eNext.model;
                v.appearanceSeed = eNext.appearanceSeed;
                v.current = eNext.pose;
                v.previous = eNext.pose;
            } else {
                v.id = eK.id;
                v.model = eK.model;
                v.appearanceSeed = eK.appearanceSeed;
                v.current = LerpPose(eK.pose, eNext.pose, fAlpha);
                if (k == 0) {
                    v.previous = eK.pose;
                } else if (eK.discontinuity || ePrev.id != eK.id) {
                    v.previous = v.current;
                } else {
                    v.previous = LerpPose(ePrev.pose, eK.pose, fAlpha);
                }
            }
        }
    }
}

void TrafficSim::SampleAt(double timeSec, TrafficSample& out) {
    out.timeSec = std::max(0.0, timeSec);
    SampleAt(out.timeSec, out.vehicles);
    out.signals = SampleIntersectionSignals(config_.road, out.timeSec);
}

TrafficSample TrafficSim::SampleAt(double timeSec) {
    TrafficSample sample{};
    SampleAt(timeSec, sample);
    return sample;
}

RoadSample TrafficSim::SampleRoad(double z, double lat) const noexcept {
    return ::nagi::traffic::SampleRoad(config_.road, z, lat);
}

const Vehicle& TrafficSim::Hero() const noexcept {
    return published_[heroIdx_];
}

} // namespace nagi::traffic
