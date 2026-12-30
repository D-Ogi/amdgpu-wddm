/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

#include "street_stream.h"
#include "traffic_limits.h"
#include "vrs_evidence.h"

namespace nagi {

inline constexpr uint32_t kRateStart = 60;
inline constexpr uint32_t kRateCount = 120;
inline constexpr uint32_t kRateFrames[] = {kRateStart, kRateStart + kRateCount / 2,
                                            kRateStart + kRateCount - 1};
struct RateImage {
    uint32_t frame;
    std::vector<uint8_t> bgra;
};
static constexpr uint32_t kMaxBones = 192;
static constexpr uint32_t kMaxNagiDraws = 6; // up to 3 dancers + 3 planar mirror reflections (Ultra)
static constexpr uint32_t kMeshletMaxVerts = 64;
static constexpr uint32_t kMeshletMaxPrims = 126;

// Motion buffer capacity (StructuredBuffer<MotionPair> gMotion : register(t4)).
// Slots 0..255 carry body + 4 wheels; slot 0 (hero) also carries 4 calipers.
static constexpr uint32_t kMaxMotionVehicles = 256u;
static constexpr uint32_t kMaxMotionIds = kMaxMotionVehicles * 5u + 4u;
static_assert(kMaxMotionIds == 1284u, "Motion ID count contract");
static_assert(kMaxMotionIds <= 2048u, "Motion IDs must fit exact FP16 integers");

// Unified fixed simulation clock and settle window constants (P020 Part 3 & Part 4).
static constexpr double   kSimHz = 120.0;
static constexpr double   kSimDt = 1.0 / 120.0;
static constexpr uint32_t kMaxStepsPerFrame = 12u; // 12 * (1/120 s) = 100.0 ms -> >= 10 FPS floor
static constexpr double   kMaxFrameMs10Fps = 100.0;
static constexpr double   kSettleSeconds = 0.5;

enum class ApiKind : uint32_t {
    D3D11 = 0,
    D3D12 = 1,
    Vulkan = 2,
};

enum class Preset : uint32_t {
    Low = 0,
    Medium = 1,
    High = 2,
    Ultra = 3,
};

enum class CameraMode : uint32_t {
    Cinematic = 0, // Full 85-cut dance choreography camera (studio.dance)
    Follow    = 1, // Smooth dancer-tracking camera
    Orbit     = 2, // Sweeping hero showcase orbit
};

enum class ShaderModelTarget : uint32_t {
    Auto = 0,
    Sm69 = 1,
    Sm68 = 2,
    Sm50 = 3,
};

enum class BenchMode : uint32_t {
    Single   = 0, // Legacy single-segment run (Concert / CPU crowd / Drive)
    Short    = 1, // Unified short default suite (D045, 25-40 s across all 7 scenes)
    Full     = 2, // Full-duration technical showcase across all scenes
    Validate = 3, // Deterministic fixed 1/60 s validation run (avg_fps: null)
};

enum class DisplayMode : uint32_t {
    Sdr   = 0, // Standard sRGB / Rec.709 8-bit backbuffer
    Hdr10 = 1, // ST 2084 / BT.2020 10-bit backbuffer (Part 6)
};

enum class SceneId : uint32_t {
    Concert     = 0,
    S1_Street   = 1,
    S2_Overpass = 2,
    S3_City     = 3,
    S4_Highway  = 4,
    S5_Plaza    = 5,
    S6_Forest   = 6,
    Count       = 7,
};

inline const char* CameraModeName(CameraMode m) {
    switch (m) {
    case CameraMode::Cinematic: return "CINEMATIC";
    case CameraMode::Follow:    return "FOLLOW";
    case CameraMode::Orbit:     return "ORBIT";
    default:                    return "CINEMATIC";
    }
}

inline const char* ApiName(ApiKind api) {
    switch (api) {
    case ApiKind::D3D11:  return "D3D11";
    case ApiKind::D3D12:  return "D3D12";
    case ApiKind::Vulkan: return "VULKAN";
    default:              return "UNKNOWN";
    }
}

inline const char* PresetName(Preset p) {
    switch (p) {
    case Preset::Low:    return "LOW";
    case Preset::Medium: return "MEDIUM";
    case Preset::High:   return "HIGH";
    case Preset::Ultra:  return "ULTRA";
    default:             return "HIGH";
    }
}

inline const char* BenchModeName(BenchMode m) {
    switch (m) {
    case BenchMode::Single:   return "single";
    case BenchMode::Short:    return "short";
    case BenchMode::Full:     return "full";
    case BenchMode::Validate: return "validate";
    default:                  return "single";
    }
}

inline const char* DisplayModeName(DisplayMode d) {
    switch (d) {
    case DisplayMode::Sdr:   return "sdr";
    case DisplayMode::Hdr10: return "hdr10";
    default:                 return "sdr";
    }
}

inline const char* SceneIdKey(SceneId id) {
    switch (id) {
    case SceneId::Concert:     return "concert";
    case SceneId::S1_Street:   return "s1";
    case SceneId::S2_Overpass: return "s2";
    case SceneId::S3_City:     return "s3";
    case SceneId::S4_Highway:  return "s4";
    case SceneId::S5_Plaza:    return "s5";
    case SceneId::S6_Forest:   return "s6";
    default:                   return "unknown";
    }
}

struct Float2 { float x, y; };
struct Float3 { float x, y, z; };
struct Float4 { float x, y, z, w; };

struct Mat4 {
    float m[16]; // row-major row-vector storage
};

// Slot 0 procedural scene vertex layout (32 bytes)
struct Vertex {
    Float3 pos;
    Float3 normal;
    Float2 uv;
};
static_assert(sizeof(Vertex) == 32, "Vertex must be 32 bytes");

// Slot 0 skinned Nagi Studio character vertex layout (48 bytes)
struct NagiVertex {
    Float3   pos;
    Float3   normal;
    Float2   uv;
    uint32_t colorRgba; // R8G8B8A8_UNORM
    uint32_t joints;    // R8G8B8A8_UINT (0..191)
    uint32_t weights;   // R8G8B8A8_UNORM
    uint32_t matFlags;  // x=surfaceType, y=roughness, z=metallic, w=doubleSided (R8G8B8A8_UINT)
};
static_assert(sizeof(NagiVertex) == 48, "NagiVertex must be 48 bytes");

// GPU-aligned meshlet descriptor (32 bytes, matches StructuredBuffer<StudioMeshletGpu>)
struct StudioMeshlet {
    uint32_t vertOffset;   // into meshletVerts (uint32_t)
    uint32_t vertCount;    // <= 64
    uint32_t primOffset;   // into meshletPrims (uint32_t packed 3x8-bit local indices)
    uint32_t primCount;    // <= 126
    Float4   bounds;       // xyz = rest-pose center, w = radius (conservative for animation)
};
static_assert(sizeof(StudioMeshlet) == 32, "StudioMeshlet must be 32 bytes");

// Slot 1 per-instance layout (64 bytes)
struct InstanceData {
    Float4 posScale;
    Float4 rotPhase;
    Float4 colorEmissive;
    Float4 extra;
};
static_assert(sizeof(InstanceData) == 64, "InstanceData must be 64 bytes");

// Daylight / atmosphere parameters for world scenes (64 bytes exact).
// Zero keeps the original night lighting path.
struct StreetLight {
    Float4 sun;      // xyz = unit sun direction, w = sun strength
    Float4 skyLight; // xyz = sky tint, w = cloud cover
    Float4 haze;     // xyz = horizon colour, w = extinction per metre
    Float4 surface;  // x = exposure, y = neon gain, z = office gain, w = wet fraction
};
static_assert(sizeof(StreetLight) == 64, "StreetLight must be 64 bytes");

struct StreetTime {
    const char* name;
    StreetLight light;
};

inline constexpr StreetTime kStreetTimes[] = {
    { "night", {} },
    { "day", {
        { -0.48f, 0.8f, -0.36f, 0.34f },
        { 0.165f, 0.39f, 0.78f, 0.51f },
        { 0.61f, 0.79f, 1.04f, 0.00155f },
        { 0.92f, 0.0f, 0.22f, 0.78f }
    } },
};

inline const StreetTime* FindStreetTime(const std::string& value) {
    for (const auto& entry : kStreetTimes) {
        if (value == entry.name) return &entry;
    }
    return nullptr;
}

// Unified constant buffer b0 (256-byte aligned, 1024 bytes exact).
// Offsets 0..640 are byte-for-byte identical to frozen Concert bench_common.h.
// Must match src/shaders_cb.hlsli byte-for-byte.
struct alignas(256) FrameCB {
    float       viewProj[16];      //   0.. 63
    float       invViewProj[16];   //  64..127
    Float4      camPosTime;        // 128..143: xyz = camera world pos, w = time (seconds)
    Float4      resAspect;         // 144..159: x = width, y = height, z = 1/width, w = 1/height
    Float4      corePosPower;      // 160..175: xyz = golden arch world center, w = pulse energy
    Float4      lightPos[4];       // 176..239: xyz = stage/world light pos, w = radius
    Float4      lightColor[4];     // 240..303: rgb = HDR color, w = intensity
    Float4      bloomParams;       // 304..319: x = threshold, y = intensity, z = blurScale, w = chromatic
    Float4      dancerPos[3];      // 320..367: xyz = live dancer world pos (pelvis), w = active scale
    Float4      stageParams;       // 368..383: x = preset (0..3), y = studioActive, z = volIntensity, w = dancerCount / driveDist
    Float4      heroChromeSphere;  // 384..399: xyz = mirror-chrome sphere center, w = radius
    Float4      heroSatinSphere;   // 400..415: xyz = satin GI sphere center, w = radius
    Float4      heroGlassCube;     // 416..431: xyz = beveled glass cube center, w = halfSize
    Float4      heroGlassRot;      // 432..447: x = cos(yaw), y = sin(yaw), z = yawRad, w = bevelRatio
    Float4      heroRoseTorus;     // 448..463: xyz = standing rose-gold torus center, w = majorR
    Float4      heroTorusParams;   // 464..479: x = cos(yaw), y = sin(yaw), z = minorR, w = yawRad
    Float4      volLightDirPos;    // 480..495: xyz = upper-right volumetric light origin, w = beamStrength
    Float4      stageCenter;       // 496..511: xyz = stage neon ring / hero car pos, w = ringPulse / heroYaw
    Float4      heroWaterSphere;   // 512..527: xyz = floating glass water sphere center, w = radius (Concert untouched)
    Float4      cubePassParams;    // 528..543: x = isCubemapPass, y = cubemapActive, z = cubeFace, w = facePair
    float       prevViewProj[16];  // 544..607: previous frame viewProj for screen-space motion blur
    Float4      postParams0;       // 608..623: x = focusDist, y = dofAperture, z = motionBlurStrength, w = anamorphicStrength
    Float4      postParams1;       // 624..639: x = ssssWidth, y = nearZ, z = farZ, w = presetQuality (0..3)
    Float4      trafficOptions;    // 640..655: x = shadows, y = lamps, z = asphalt/roadFilter, w = nightLighting
    StreetLight daylight;          // 656..719: sun, skyLight, haze, surface (64 B)
    Float4      driveMaterials;    // 720..735: x = glass, y = carFinish, z = beads, w = streetSurfaces
    Float4      displayParams;     // 736..751: x = displayMode (0=SDR), y = paperWhiteNits, z = maxNits, w = sceneKind (0=Concert, 1..6=S1..S6)
    Float4      motionParams;      // 752..767: x = motionCount, y = heroCarIndex, z = flags, w = 0.0f
    Float4      shadowParams[4];   // 768..831: reserved for directional shadow cascade parameters (64 B)
    Float4      worldExtra[12];    // 832..1023: reserved zero-init padding (192 B)
};

static_assert(offsetof(FrameCB, viewProj)        ==    0u, "FrameCB.viewProj offset mismatch");
static_assert(offsetof(FrameCB, invViewProj)     ==   64u, "FrameCB.invViewProj offset mismatch");
static_assert(offsetof(FrameCB, camPosTime)      ==  128u, "FrameCB.camPosTime offset mismatch");
static_assert(offsetof(FrameCB, resAspect)       ==  144u, "FrameCB.resAspect offset mismatch");
static_assert(offsetof(FrameCB, corePosPower)    ==  160u, "FrameCB.corePosPower offset mismatch");
static_assert(offsetof(FrameCB, lightPos)        ==  176u, "FrameCB.lightPos offset mismatch");
static_assert(offsetof(FrameCB, lightColor)      ==  240u, "FrameCB.lightColor offset mismatch");
static_assert(offsetof(FrameCB, bloomParams)     ==  304u, "FrameCB.bloomParams offset mismatch");
static_assert(offsetof(FrameCB, dancerPos)       ==  320u, "FrameCB.dancerPos offset mismatch");
static_assert(offsetof(FrameCB, stageParams)     ==  368u, "FrameCB.stageParams offset mismatch");
static_assert(offsetof(FrameCB, heroChromeSphere)==  384u, "FrameCB.heroChromeSphere offset mismatch");
static_assert(offsetof(FrameCB, heroWaterSphere) ==  512u, "FrameCB.heroWaterSphere offset mismatch");
static_assert(offsetof(FrameCB, cubePassParams)  ==  528u, "FrameCB.cubePassParams offset mismatch");
static_assert(offsetof(FrameCB, prevViewProj)    ==  544u, "FrameCB.prevViewProj offset mismatch");
static_assert(offsetof(FrameCB, postParams0)     ==  608u, "FrameCB.postParams0 offset mismatch");
static_assert(offsetof(FrameCB, postParams1)     ==  624u, "FrameCB.postParams1 offset mismatch");
static_assert(offsetof(FrameCB, trafficOptions)  ==  640u, "FrameCB.trafficOptions offset mismatch");
static_assert(offsetof(FrameCB, daylight)        ==  656u, "FrameCB.daylight offset mismatch");
static_assert(offsetof(FrameCB, driveMaterials)  ==  720u, "FrameCB.driveMaterials offset mismatch");
static_assert(offsetof(FrameCB, displayParams)   ==  736u, "FrameCB.displayParams offset mismatch");
static_assert(offsetof(FrameCB, motionParams)    ==  752u, "FrameCB.motionParams offset mismatch");
static_assert(offsetof(FrameCB, shadowParams)    ==  768u, "FrameCB.shadowParams offset mismatch");
static_assert(offsetof(FrameCB, worldExtra)      ==  832u, "FrameCB.worldExtra offset mismatch");
static_assert(sizeof(FrameCB)                    == 1024u, "FrameCB must be 1024 bytes");

// Only the simplified world composite can run without a current flare texture.
// Use the actual frame constants so a change of scene or lighting takes effect immediately.
inline bool UseSimpleWorldComposite(bool isWorld, const FrameCB& cb) {
    return isWorld && cb.postParams0.w == 0.0f && cb.bloomParams.w == 0.0f;
}

// Constant buffer b1 (256-byte aligned) for GPU Glass HUD + Live Frametime Sparkline
struct alignas(256) HudCB {
    Float4   hudRect;
    Float4   hudFlags;
    Float4   accentColor;
    uint32_t chars[32];
    Float4   spark[16];
};
static_assert(sizeof(HudCB) == 512u, "HudCB must be 512 bytes");

// Constant buffer b2 (256-byte aligned, 9472 bytes) for GPU 4-bone Linear Blend Skinning & Mesh Shaders
struct alignas(256) BoneCB {
    Float4 boneCols[kMaxBones * 3]; // 3 columns (col0, col1, col2) per joint for row-vector dot skinning
    Float4 nagiTransform;           // xyz = world pos, w = uniform scale
    Float4 nagiParams;              // x = yaw rad, y = mirrorY (+1 normal, -1 floor reflection), z = rimBoost, w = tintMix
    Float4 meshParams;              // x = meshletCount, y = meshletView (0/1), z = cubeFace, w = facePair
    Float4 boundsOffset;            // xyz = pelvis delta (model space), w = extra culling radius
};
static_assert(sizeof(BoneCB) == 9472u, "BoneCB must be 9472 bytes");

struct StudioJoint {
    int32_t parent;
    Float3  restT;
    Float4  restR; // xyzw
    Float3  restS;
    Mat4    ibm;   // row-vector inverse bind matrix
};

struct StudioCameraFrame {
    Float3   eye;
    Float3   target;
    float    fovDeg;
    float    rollDeg;
    uint32_t shotId;
    Float3   anchor;
};
static_assert(sizeof(StudioCameraFrame) == 48u, "StudioCameraFrame must be 48 bytes");

struct StudioModel {
    bool                           loaded = false;
    uint32_t                       packVersion = 1;
    uint32_t                       atlasSize = 0;
    uint32_t                       numJoints = 0;
    uint32_t                       animFrames = 0;
    uint32_t                       animJointCount = 0;
    uint32_t                       transJointCount = 0;
    uint32_t                       pelvisJointIdx = 0;
    float                          animFps = 30.0f;
    float                          followLift = -0.512638f;
    float                          followDistance = 29.97f;
    float                          danceScale = 0.1711769f;
    float                          songDuration = 0.0f;
    std::vector<uint16_t>          topoOrder;
    std::vector<StudioJoint>       joints;
    std::vector<uint16_t>          animJointIds;
    std::vector<uint16_t>          transJointIds;
    std::vector<float>             animRootY;       // v1 legacy
    std::vector<float>             animRotations;   // v1 legacy (float32 xyzw)
    std::vector<float>             animTrans;       // v2: animFrames * transJointCount * 3
    std::vector<int16_t>           animRotQ16;      // v2: animFrames * animJointCount * 4 (xyzw * 32767)
    std::vector<StudioCameraFrame> camFrames;       // v2: full dance camera choreography & cuts
    std::vector<NagiVertex>        vertices;
    std::vector<uint32_t>          indices;
    std::vector<StudioMeshlet>     meshlets;
    std::vector<uint32_t>          meshletVerts;
    std::vector<uint32_t>          meshletPrims;
    std::vector<uint8_t>           atlasRgba;       // atlasSize * atlasSize * 4

    bool HasDanceCamera() const { return !camFrames.empty(); }
    double DanceDuration() const {
        return (animFrames > 1 && animFps > 0.0f) ? ((double)(animFrames - 1) / (double)animFps) : 0.0;
    }
    double LoopDuration() const {
        if (songDuration > 0.0f) return (double)songDuration;
        return DanceDuration();
    }
};

struct MeshSlice {
    uint32_t indexOffset;
    uint32_t indexCount;
    int32_t  vertexOffset;
    uint32_t instanceOffset;
    uint32_t instanceCount;
    uint32_t meshType;
};

struct SceneGeometry {
    bool                      streetWorld = false;
    bool                      simulatedTraffic = false;
    std::vector<Vertex>       vertices;
    std::vector<uint32_t>     indices;
    std::vector<InstanceData> solidInstances;
    std::vector<InstanceData> particleInstances;
    MeshSlice                 floorSlice{};
    std::vector<MeshSlice>    mirrorSlices;     // Pass 1a: mirrored stage/world geometry below Y=0
    std::vector<MeshSlice>    solidSlices;      // Pass 1c: opaque geometry
    std::vector<MeshSlice>    glassSlices;      // Pass 1e: refractive glass / transparent surfaces
    std::vector<MeshSlice>    volumetricSlices; // Pass 1e: additive volumetric light shafts/cones
    MeshSlice                 particleQuad{};
    uint64_t                  trianglesPerFrame = 0;
    uint32_t                  totalSolidInstances = 0;
    uint32_t                  totalParticles = 0;
};

// Resettable Concert camera history (replaces legacy function-local statics).
struct CameraHistory {
    bool       hasPrev = false;
    Mat4       prevVp{};
    Float3     prevEye{};
    Float3     prevFwd{};
    double     prevTime = -1e9;
    CameraMode prevMode = CameraMode::Cinematic;

    void Reset() {
        hasPrev = false;
        prevVp = Mat4{};
        prevEye = Float3{};
        prevFwd = Float3{};
        prevTime = -1e9;
        prevMode = CameraMode::Cinematic;
    }
};

// Fixed 120 Hz simulation clock with 12-step cap (>= 10 FPS floor -> 100.0 ms ceiling).
struct FixedSimClock {
    double   simTimeSec = 0.0;
    double   accumulatorSec = 0.0;
    uint64_t totalSteps = 0;
    bool     hitStepCap = false;

    void Reset(double startTimeSec = 0.0) {
        simTimeSec = startTimeSec;
        accumulatorSec = 0.0;
        totalSteps = 0;
        hitStepCap = false;
    }

    // Advance by wallDtSec. Returns fixed 120 Hz steps executed.
    // Flags hitStepCap when a measured frame exceeds 100.0 ms or overflows the 12-step cap.
    uint32_t Advance(double wallDtSec, bool isMeasured) {
        if (wallDtSec < 0.0) wallDtSec = 0.0;
        const double wallMs = wallDtSec * 1000.0;
        accumulatorSec += wallDtSec;
        uint32_t steps = 0;
        while (accumulatorSec >= kSimDt && steps < kMaxStepsPerFrame) {
            accumulatorSec -= kSimDt;
            simTimeSec += kSimDt;
            ++steps;
            ++totalSteps;
        }
        const bool exceeded = (wallMs > kMaxFrameMs10Fps) || (accumulatorSec >= kSimDt);
        if (exceeded) {
            if (accumulatorSec >= kSimDt) {
                accumulatorSec = std::fmod(accumulatorSec, kSimDt);
            }
            if (isMeasured) hitStepCap = true;
        }
        return steps;
    }

    double RenderTimeSec() const { return simTimeSec + accumulatorSec; }
};

// CPU-limited segments (concert audience, crowd.h). fans == 0: normal GPU benchmark.
struct CrowdConfig {
    const char* name = "";
    uint32_t    fans = 0;
    uint32_t    simThreads = 4;
    uint32_t    recordThreads = 1;
    uint32_t    lists = 1;             // command lists per frame
    uint32_t    submits = 1;           // submissions per frame for these lists
    uint32_t    backgroundThreads = 0; // game threads that use the other cores all the time
    uint32_t    frames = 600;          // measured frames: a fixed count gives each API the same work
    uint32_t    warmupFrames = 60;
    bool        detailed = false;       // each person has up to 30 objects instead of 8 (Ultra)
};

struct CrowdFrame;
class CrowdSim;
class GpuPassLog; // gpu_passes.h
struct SceneAssets; // scene_desc.h
struct FrameInput;  // scene_desc.h

// Host time inside RenderFrame. GPU timestamp queries are separate.
struct FrameTimes {
    double waitMs = 0.0;    // wait for the GPU and for a free back buffer
    double submitMs = 0.0;  // ExecuteCommandLists / ExecuteCommandList + Flush / vkQueueSubmit
    double presentMs = 0.0;
    double recordMs = 0.0;  // drive/multi-scene recording time (immediate context on D3D11)
};

struct DriveSample {
    uint32_t   frame = 0;
    uint32_t   step = 0;
    uint32_t   uploads = 0;
    bool       stalled = false;
    bool       capture = false;
    double     renderMs = 0.0;
    FrameTimes parts{};
};

struct GpuInfo {
    std::string name;
    uint32_t    vendorId = 0;
    uint32_t    deviceId = 0;
};

struct FrameStats {
    uint32_t measuredFrames = 0;
    double   avgFps = 0.0;
    double   avgMs = 0.0;
    double   minMs = 0.0;
    double   maxMs = 0.0;
    double   p50Ms = 0.0;
    double   p95Ms = 0.0;
    double   p99Ms = 0.0;
    double   low1PctFps = 0.0;     // legacy frame-count 1% low
    double   low1PctTimeFps = 0.0; // time-weighted 1% low
    double   low01PctFps = 0.0;    // legacy frame-count 0.1% low
};

struct SceneResult {
    SceneId             id = SceneId::Concert;
    std::string         key;
    std::string         status = "ok"; // "ok", "stub", "failed", "invalid"
    uint32_t            measuredFrames = 0;
    double              elapsedSeconds = 0.0;
    bool                nullAvgFps = false; // true in --mode validate and stubs
    double              avgFps = 0.0;
    double              avgMs = 0.0;
    double              minMs = 0.0;
    double              maxMs = 0.0;
    double              p50Ms = 0.0;
    double              p95Ms = 0.0;
    double              p99Ms = 0.0;
    double              low1PctFps = 0.0;
    double              low1PctTimeFps = 0.0;
    double              low01PctFps = 0.0;
    double              switchUploadMs = 0.0;
    double              settleMaxMs = 0.0;
    bool                valid = true;
    std::string         invalidReason;
    uint64_t            trianglesPerFrame = 0;
    uint32_t            streetUploads = 0;
    uint32_t            streetWaits = 0;
    bool                roadFilter = false;
    uint64_t            materialManifestHash = 0;
    std::vector<double> frameTimesMs;
};

enum class Hedge { Off, Cutout, Opaque };
struct BenchConfig {
    Hedge foliage = Hedge::Off;
    BenchMode         mode = BenchMode::Single;
    bool              modeExplicit = false;
    std::string       sceneFilter; // optional --scene <key>
    DisplayMode       displayMode = DisplayMode::Sdr;
    float             paperWhiteNits = 200.0f;
    float             maxNits = 1000.0f;

    uint32_t          width = 1280;
    uint32_t          height = 720;
    double            seconds = 12.0;
    bool              secondsExplicit = false;
    double            fromSeconds = 0.0;
    double            warmupSeconds = 2.0;
    bool              warmupExplicit = false;
    Preset            preset = Preset::Ultra;
    bool              fullscreen = false;
    bool              vsync = false;
    bool              offscreen = false;
    bool              showHud = true;
    bool              fixedStep = false;
    bool              noModel = false;
    bool              noAudio = false;
    bool              enableMeshShaders = true;
    bool              vrsPair = false;
    bool              vrsDiagnostics = false;
    bool              vrsBloom = false;
    bool              compactPair = false;  // Full and compact bloom, both with VRS off.
    bool              compactBloom = false; // Only the reduced-area arm.
    vrs::StreetPass   streetPass = vrs::StreetPass::Off;
    bool UseRateMap() const { return !vrsBloom && streetPass != vrs::StreetPass::Off; }
    bool UseBloomRate() const { return vrsBloom && streetPass != vrs::StreetPass::Off; }
    bool              meshletView = false;
    bool              geomOnly = false;
    ShaderModelTarget smTarget = ShaderModelTarget::Auto;
    CameraMode        cameraMode = CameraMode::Cinematic;

    // Street / Drive options (gated to Street/Drive scenes only)
    const StreetTime* streetTime = &kStreetTimes[0];
    bool              streetTimeExplicit = false;
    bool              noMotion = false;
    bool              noPaintReflection = false;
    bool              noCarBeads = false;
    bool              railBrackets = true;
    bool              trafficShadows = true;
    bool              trafficLights = true;
    bool              tireSpray = true;
    bool              wetAsphalt = true;
    bool              nightLight = true;
    bool              glassFacades = true;
    bool              carFinish = true;
    bool              previousBody = false;
    bool              roadFilter = true;
    bool              streetSurfaces = true;
    uint32_t          shotFrame = 24;
    uint32_t          driveFrames = 0;

    std::string       modelPath;
    std::string       audioPath;
    std::string       texturesDir;
    std::string       adapterFilter;
    std::string       screenshotPath;
    std::string       jsonPath;
    std::string       csvPath;
    std::string       gpuPassCsvPath; // --gpu-passes: GPU timestamps per pass. Empty = no query object.
    bool              validate = false; // API debug layer (--validate)
    CrowdConfig       crowd;
};

struct BenchResult {
    std::vector<uint64_t> ratePsInvocations;
    std::vector<double> rateIntervalUs; // GPU time for the selected diagnostic interval
    std::vector<uint32_t> observedRateMasks; // bit 0: 1x1, bit 1: 2x2, bit 2: other
    uint32_t rateTileSize = 0;
    std::vector<uint32_t> coarsePositions; // 1 + (y << 16 | x), 0 if no 2x2 lane
    bool coarseObserved = false;
    std::vector<uint64_t> coarseTiles;
    std::vector<RateImage> rateImages;
    vrs::ImageError rateError;
    ApiKind                  api = ApiKind::D3D11;
    BenchMode                mode = BenchMode::Single;
    bool                     ok = false;
    bool                     valid = true;
    std::string              invalidReason;
    std::string              error;
    std::string              gpuName;
    uint32_t                 vendorId = 0;
    uint32_t                 deviceId = 0;
    uint32_t                 width = 0;
    uint32_t                 height = 0;
    Preset                   preset = Preset::Ultra;
    bool                     usedMeshShaders = false;
    bool                     geomOnly = false;
    std::string              shaderModel;
    uint64_t                 trianglesPerFrame = 0;
    uint32_t                 measuredFrames = 0;
    double                   elapsedSeconds = 0.0;
    bool                     nullAvgFps = false; // true in --mode validate
    double                   avgFps = 0.0;
    double                   avgMs = 0.0;
    double                   minMs = 0.0;
    double                   maxMs = 0.0;
    double                   p50Ms = 0.0;
    double                   p95Ms = 0.0;
    double                   p99Ms = 0.0;
    double                   low1PctFps = 0.0;
    double                   low1PctTimeFps = 0.0;
    double                   low01PctFps = 0.0;
    double                   initLoadMs = 0.0;
    double                   switchUploadMs = 0.0;
    double                   settleMaxMs = 0.0;
    std::string              suiteHash;
    std::vector<double>      frameTimesMs;
    std::vector<std::string> frameScenes; // parallel to frameTimesMs in multi-scene mode
    std::vector<SceneResult> scenes;

    // Street / Drive legacy single-segment metrics
    uint32_t                 streetUploads = 0;
    uint32_t                 streetWaits = 0;
    bool                     roadFilter = false;
    std::vector<DriveSample> driveSamples;

    // Segment & CPU-limited metrics
    std::string              segment = "dance";
    double                   drawsPerFrame = 0.0;
    double                   simMs = 0.0;
    double                   recordMs = 0.0;
    double                   submitMs = 0.0;
    double                   waitMs = 0.0;
    double                   presentMs = 0.0;
    double                   processCpuMs = 0.0;    // all threads of the process, driver threads included
    double                   backgroundUnits = 0.0; // work units of background game threads per second
    uint64_t                 workHash = 0;          // equal for two APIs = both got identical draws
};

const char* RateUsage(const BenchResult& r);

struct AdapterInfo {
    uint32_t    index = 0;
    uint32_t    vendorId = 0;
    uint32_t    deviceId = 0;
    uint64_t    dedicatedVramMB = 0;
    std::string name;
};

// Populate every cubemap face before the first sample. Then refresh one opposite
// pair per simulation frame. Preserve the frozen CPU-test reflection.
struct CubeRange { uint32_t first, end; };
inline CubeRange DriveCubeRange(const FrameCB& frame, bool ready, bool frozen) {
    if (!ready) return { 0u, 6u };
    if (frozen) return { 0u, 0u };
    const uint32_t first = 2u * uint32_t(frame.cubePassParams.w);
    return { first, first + 2u };
}

// Shared math, Studio, HUD, BMP, Stats, Hashing, and DXGI helpers (bench_scene.cpp)
bool LoadStudioModel(const std::string& path, StudioModel& out, std::string& outErr);
uint32_t BuildStudioBoneDraws(const StudioModel& model, Preset preset, double timeSec,
                              BoneCB outDraws[kMaxNagiDraws], bool meshletView = false);
void BuildHudConstants(ApiKind api, Preset preset, uint32_t width, uint32_t height,
                       const char* gpuName, double liveFps, double liveMs, double low1Fps,
                       uint64_t trisPerFrame, double progress01, bool enabled,
                       const float* spark64, HudCB& out, const char* smTag = "SM5.0");
void SetHudLine(HudCB& cb, int line, const char* text);
Mat4 BuildViewMatrix(Float3 eye, Float3 target);
Mat4 BuildViewMatrixWithRoll(Float3 eye, Float3 target, float rollDeg);
Mat4 BuildPerspectiveMatrix(float fovYRad, float aspect, float zn, float zf);
Mat4 MultiplyMatrix(const Mat4& a, const Mat4& b);
bool InvertMatrix(const Mat4& in, Mat4& out);
void SetFrameCamera(FrameCB& cb, Float3 eye, Float3 target, float fovDeg, uint32_t width, uint32_t height);
uint32_t GetCubemapSize(Preset preset);
void BuildCubemapFaceConstants(const FrameCB& mainCb, uint32_t cubeSize, FrameCB outFaces[6]);
bool SaveBmpBGRA(const std::string& path, uint32_t width, uint32_t height, const uint8_t* bgra, uint32_t rowPitch);
bool SaveBmpRGBA(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgba, uint32_t rowPitch);
FrameStats ComputeFrameStats(const std::vector<double>& frameTimesMs, double elapsedSeconds);
void ComputeStats(BenchResult& res);
void ComputeSceneStats(SceneResult& res);
void FinalizeSceneStatus(SceneResult& scene, const std::string& error, bool cancelled);
void FinalizeSuiteValidity(BenchResult& res);
uint64_t EstimateGeometryBytes(const SceneGeometry& geom, const StudioModel* studio = nullptr);
std::string ComputeSha256Hex(const void* data, size_t size);
std::string ComputeSuiteHash(BenchMode mode, uint32_t width, uint32_t height, Preset preset,
                             const std::string& shaderModel,
                             const std::vector<SceneResult>& scenes);
void WriteBenchResultsJson(std::ostream& out, const BenchConfig& cfg,
                           const std::vector<BenchResult>& results, bool hasPassLog);
std::string ResolveSidecarPath(const char* relativePath);
std::vector<AdapterInfo> EnumerateDxgiAdapters();
bool AdapterMatchesFilter(const std::string& name, uint32_t index, const std::string& filter);

// Unified backend interface (D3D11, D3D12, Vulkan)
class IBenchBackend {
public:
    virtual ~IBenchBackend() = default;
    virtual ApiKind GetApi() const = 0;

    // Lifecycle: InitDevice ONCE per API, then LoadScene + WarmupProbeFrame per scene.
    virtual bool InitDevice(HWND hwnd, const BenchConfig& cfg, std::string& outError) = 0;
    virtual bool LoadScene(const SceneAssets& assets, std::string& outError) = 0;

    // Runs 1 untimed probe frame touching every active PSO + WaitIdle(), resets m_passFrame = 0,
    // and does NOT emit timestamps to GpuPassLog.
    virtual bool WarmupProbeFrame(const FrameInput& input, const StreetStream::Batch& batch) = 0;

    virtual bool RenderFrame(const FrameInput& input, const StreetStream::Batch& batch,
                             uint32_t frameIdx, bool captureBmp, const std::string& bmpPath) = 0;

    virtual void WaitIdle() = 0;
    virtual void TakeRateImages(std::vector<RateImage>&) {}
    virtual bool ReadRateMap(BenchResult&) { return false; }
    virtual bool ReadRateCounts(BenchResult&) { return false; }
    virtual void Shutdown() = 0;

    // Identity & capabilities
    virtual GpuInfo GetGpuInfo() const = 0;
    virtual bool UsedMeshShaders() const { return false; }
    virtual const char* ActiveShaderModel() const { return "SM5.0"; }
    bool IsMeshShaderActive() const { return UsedMeshShaders(); }
    const char* GetShaderModelTag() const { return ActiveShaderModel(); }

    // Timings & diagnostics
    virtual FrameTimes GetFrameTimes() const { return {}; }
    FrameTimes LastFrameTimes() const { return GetFrameTimes(); }
    virtual double GetInitLoadMs() const { return 0.0; }
    virtual double GetLastSwitchUploadMs() const { return 0.0; }
    virtual const std::string& GetLastError() const {
        static const std::string kEmpty;
        return kEmpty;
    }

    // CPU-limited segments: SetCrowd before InitDevice/LoadScene, SetCrowdFrame before RenderFrame.
    virtual void SetCrowd(CrowdSim*) {}
    virtual void SetCrowdFrame(const CrowdFrame*) {}

    // GPU pass timers: call SetPassLog before InitDevice. Without this call no query object is created.
    virtual void SetPassLog(GpuPassLog*) {}
    virtual void FlushPassLog() {}
};

IBenchBackend* CreateD3D11Backend();
IBenchBackend* CreateD3D12Backend();
IBenchBackend* CreateVulkanBackend();

} // namespace nagi
