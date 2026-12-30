// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

#include "traffic_state.h"

#include <array>
#include <cstdint>
#include <vector>

namespace nagi::traffic {

inline constexpr int kFixedHz = 120;
inline constexpr double kFixedDt = 1.0 / 120.0;
inline constexpr std::uint32_t kHeroId = 0;

enum class SceneId : std::uint32_t {
    Scene1Bridge = 1,
    Scene2Overpass = 2,
    Scene3BayCoast = 3,
    Scene4PanningBoulevard = 4,
    Scene5SfHill = 5,
    Scene6Intersection = 6
};

enum class SignalPhase : std::uint8_t {
    NS_Green = 0,
    NS_Amber = 1,
    AllRed_NS = 2,
    EW_Green = 3,
    EW_Amber = 4,
    AllRed_EW = 5
};

enum class SignalColor : std::uint8_t {
    Red = 0,
    Amber = 1,
    Green = 2
};

enum class PedSignalState : std::uint8_t {
    DontWalk = 0,
    Walk = 1,
    FlashingDontWalk = 2
};

struct IntersectionSignalState {
    bool has_signals = false;
    SignalColor ns_vehicle = SignalColor::Red;
    SignalColor ew_vehicle = SignalColor::Red;
    PedSignalState ns_ped = PedSignalState::DontWalk;
    PedSignalState ew_ped = PedSignalState::DontWalk;
    float cycle_time_s = 0.0f;
    float phase_remaining_s = 0.0f;
};

struct TrafficSample {
    double timeSec = 0.0;
    std::vector<Vehicle> vehicles;
    IntersectionSignalState signals{};
};

struct VehicleSpec {
    double length = 4.57;         // total bumper-to-bumper length (m)
    double frontOverhang = 2.29;  // distance from body origin to front bumper (-Z, m)
    double rearOverhang = 2.28;   // distance from body origin to rear bumper (+Z, m)
    double width = 2.45;          // total width including mirrors (m)
    double wheelbase = 2.72;      // axle-to-axle spacing (m)
    double halfTrack = 0.86;      // half of track width (m)
    double wheelRadius = 0.345;   // nominal tire radius (m)
    double maxAccel = 4.8;        // comfortable max longitudinal acceleration (m/s^2)
    double comfDecel = 3.8;       // comfortable braking deceleration (m/s^2)
    double maxDecel = 9.5;        // emergency braking deceleration (m/s^2)
    double suspFreqHz = 2.1;      // sprung corner natural frequency (Hz)
    double suspDamp = 0.34;       // sprung damping ratio
    double rollGain = 0.0045;     // steady-state roll angle per m/s^2 lateral accel (rad)
    double pitchGain = 0.0055;    // steady-state pitch angle per m/s^2 long accel (rad)
    double maxCompression = 0.11; // max upward wheel travel (m)
    double maxDroop = 0.11;       // max downward wheel travel (m)
};

const VehicleSpec& GetVehicleSpec(Model model) noexcept;

struct LaneSpec {
    double lateralCenter = 0.0; // offset from axis centerline (m)
    double width = 3.70;        // lane width (m)
    int direction = -1;         // N-S: -1 (-Z) / +1 (+Z); E-W cross-axis: +1 (+X) / -1 (-X)
    double speedLimit = 30.0;   // nominal lane speed (m/s)
    bool isCrossAxis = false;   // false = N-S along Z, true = E-W along X (Scene 6)
    bool isParked = false;      // true = static parked curb lane (Scene 5)
};

struct RoadProfile {
    double periodMeters = 1600.0;
    double bendAmp1 = 16.0;
    double bendCycles1 = 3.0;
    double bendPhase1 = 0.0;
    double bendAmp2 = 4.5;
    double bendCycles2 = 7.0;

    // Vertical profile: linear grade, macro hill wave, subtle undulations, and expansion joints.
    double gradeSlope = 0.0;           // d(y)/d(-z), positive uphill in -Z
    double hillAmp = 0.0;              // macro hill/valley vertical amplitude (m)
    double hillWavelength = 0.0;       // macro hill wavelength (m)
    double hillPhase = 0.0;            // macro hill phase at z = 0 (rad)
    double undulationAmp1 = 0.011;     // m
    double undulationWavelength1 = 96.0;
    double undulationAmp2 = 0.004;     // m
    double undulationWavelength2 = 41.0;
    double microTextureAmp = 0.0015;   // m, subtle left/right wheel variation
    double jointSpacing = 32.0;        // m between expansion joints (<= 0 disables)
    double jointOffset = -18.0;        // z phase of expansion joints (m)
    double jointHalfWidth = 0.175;     // half of 0.35 m seam width (m)
    double jointDepth = -0.022;        // seam dip amplitude (m)

    // 4-way downtown intersection control (Scene 6).
    bool hasIntersection = false;
    double stopBarDist = 12.0;         // distance from (0, 0) to approach stop bar (m)
    double greenDurationSec = 9.0;
    double amberDurationSec = 2.5;
    double allRedDurationSec = 2.0;

    std::vector<LaneSpec> lanes;

    static RoadProfile Scene1NightDrive();
    static RoadProfile Scene2Overpass();
    static RoadProfile Scene3BayCoast();
    static RoadProfile Scene4PanningBoulevard();
    static RoadProfile Scene5SfHill();
    static RoadProfile Scene6Intersection();
    static RoadProfile ForScene(SceneId scene);
};

struct RoadSample {
    double centerX = 0.0;   // RoadCenterX(z)
    double worldX = 0.0;    // centerX + lat
    double height = 0.0;    // deterministic road surface elevation at (z, lat)
    double slope = 0.0;     // d(centerX)/dz
    double yaw = 0.0;       // RoadYaw(z) = -atan(slope)
    double curvature = 0.0; // signed road curvature in -Z travel (positive turns right)
    double grade = 0.0;     // d(height)/d(-z) (positive uphill in -Z travel)
};

RoadSample SampleRoad(const RoadProfile& road, double z, double lat) noexcept;
IntersectionSignalState SampleIntersectionSignals(const RoadProfile& road, double t_seconds) noexcept;
IntersectionSignalState SampleIntersectionSignals(SceneId scene, double t_seconds) noexcept;

struct VehicleInit {
    std::uint32_t id = 0;
    Model model = Model::Sedan;
    std::uint32_t appearanceSeed = 0;
    int laneIndex = 0;
    double z = 0.0;
    double speed = 25.0;
    double desiredSpeed = 25.0;
    bool isHero = false;
    bool allowLaneChange = true;
    bool allowRecycle = true;
    double wanderAmplitude = 0.0;
    double timeHeadway = 1.25;
};

struct Config {
    SceneId scene = SceneId::Scene1Bridge;
    std::uint64_t seed = 1ULL;
    RoadProfile road = RoadProfile::Scene1NightDrive();
    double warmupSec = 3.0;
    bool nightLights = true;
    bool enableRecycling = true;
    // Empty = default preset traffic for `scene`. Non-empty = explicit scenario.
    std::vector<VehicleInit> customVehicles;

    static Config ForScene(SceneId scene, std::uint64_t seed = 1ULL);
};

class TrafficSim {
public:
    TrafficSim();
    explicit TrafficSim(const Config& config);

    void Reset();
    void Reset(const Config& config);

    // Advance simulation by one fixed 1/120 s step (zero heap allocations).
    void Step();
    void Step(std::uint64_t ticks);

    // Sample all vehicles (and intersection signal state) at continuous simulation time >= 0.
    // Pose.previous is always the pose at (timeSec - 1/120 s), clamped to 0,
    // except on reset/spawn/teleport where previous == current.
    // Zero heap allocations when `out` has capacity >= vehicle count.
    void SampleAt(double timeSec, std::vector<Vehicle>& out);
    void SampleAt(double timeSec, TrafficSample& out);
    TrafficSample SampleAt(double timeSec);

    RoadSample SampleRoad(double z, double lat) const noexcept;
    SignalPhase CurrentSignalPhase() const noexcept;
    IntersectionSignalState Signals() const noexcept;

    const Vehicle& Hero() const noexcept;
    const std::vector<Vehicle>& Vehicles() const noexcept { return published_; }
    const Config& GetConfig() const noexcept { return config_; }
    double TimeSec() const noexcept { return static_cast<double>(tick_) * kFixedDt; }
    std::uint64_t Tick() const noexcept { return tick_; }

private:
    enum class LaneChangeState : std::uint8_t {
        None = 0,
        PreSignal = 1,
        Moving = 2
    };

    enum class TurnState : std::uint8_t {
        None = 0,
        PlannedRight = 1,
        TurningRight = 2,
        Completed = 3
    };

    struct RoadCache {
        bool hasBend = false;
        bool hasBend1 = false;
        bool hasBend2 = false;
        bool hasHill = false;
        bool hasUndul1 = false;
        bool hasUndul2 = false;
        bool hasMicro = false;
        bool hasJoints = false;

        double invPeriod = 0.0;
        double k1 = 0.0;
        double k2 = 0.0;
        double k1Sq = 0.0;
        double k2Sq = 0.0;

        double invHillW = 0.0;
        double kh = 0.0;
        double invUndul1 = 0.0;
        double kw1 = 0.0;
        double invUndul2 = 0.0;
        double kw2 = 0.0;
        double invMicro27 = 1.0 / 27.0;
        double kwMicro = 0.0;
        double invJointSpacing = 0.0;
        double invJointHalfW = 0.0;
    };

    struct CornerSusp {
        double ySprung = 0.0;
        double vSprung = 0.0;
        double yUnsprung = 0.0;
        double vUnsprung = 0.0;
        double compression = 0.0;
    };

    struct AgentState {
        std::uint32_t id = 0;
        Model model = Model::Sedan;
        std::uint32_t appearanceSeed = 0;
        bool isHero = false;
        bool allowLaneChange = true;
        bool allowRecycle = true;
        bool isCrossAxis = false;
        bool isParked = false;

        int currentLane = 0;
        int targetLane = 0;
        int direction = -1;

        double z = 0.0;
        double lat = 0.0;
        double latVel = 0.0;
        double latAccel = 0.0;
        double speed = 0.0;
        double desiredSpeed = 0.0;
        double longAccel = 0.0;
        double timeHeadway = 1.25;

        double wanderAmp = 0.0;
        double wanderPhase1 = 0.0;
        double wanderPhase2 = 0.0;
        double wanderFreq1 = 0.83;
        double wanderFreq2 = 1.57;

        LaneChangeState lcState = LaneChangeState::None;
        double lcTimer = 0.0;
        double lcDuration = 2.2;
        double lcStartLat = 0.0;
        double lcTargetLat = 0.0;
        double lcCooldown = 0.0;
        double indicatorTimer = 0.0;
        int indicatorDir = 0;

        TurnState turnState = TurnState::None;
        int turnTargetLane = 0;
        double turnCenterX = 0.0;
        double turnCenterZ = 0.0;
        double turnRadius = 6.45;
        double turnAngle = 0.0;

        bool brakeLightOn = false;
        double dynPitch = 0.0;
        double dynPitchVel = 0.0;
        double dynRoll = 0.0;
        double dynRollVel = 0.0;
        double wheelSpin = 0.0;
        double lastWorldX = 0.0;
        double lastWorldZ = 0.0;
        double lastWorldY = 0.0;
        double lastInvArc = 1.0;
        bool discontinuity = true;

        std::array<CornerSusp, 4> corners{};
        Pose currentPose{};
        Pose prevPose{};
    };

    struct SnapEntry {
        std::uint32_t id = 0;
        Model model = Model::Sedan;
        std::uint32_t appearanceSeed = 0;
        Pose pose{};
        bool discontinuity = false;
    };

    struct Snapshot {
        std::uint64_t tick = 0;
        bool valid = false;
        std::vector<SnapEntry> entries;
    };

    struct Rng {
        std::array<std::uint64_t, 4> s{};
        void Seed(std::uint64_t seed) noexcept;
        std::uint64_t NextU64() noexcept;
        std::uint32_t NextU32() noexcept;
        double NextUnit() noexcept;
        double NextRange(double lo, double hi) noexcept;
    };

    void BuildRoadCache() noexcept;
    void InitScratchBuffers();
    void BuildLaneBuckets() noexcept;

    void InitScene1();
    void InitScene2();
    void InitScene3();
    void InitScene4();
    void InitScene5();
    void InitScene6();
    void InitCustom();
    void InitAgentPoseAndSuspension(AgentState& a);
    void StepInternal(bool warmup);
    void UpdateLaneChangeDecisions(bool warmup);
    void UpdateLongitudinalAndLateral(bool warmup);
    void RecycleOutOfWindow(bool warmup);
    void RecordSnapshot() noexcept;
    void RebuildPublished() noexcept;

    void EvalSignalPhase(double tSec, SignalPhase& outPhase, double& outRemainingSec) const noexcept;
    void RefreshIntersectionBoxClear() noexcept;
    double ComputeStopBarAccel(const AgentState& a, SignalPhase ph, double remSec, double& outVirtualGap) const noexcept;

    double EvalMacroHeightFast(double z, double* outMacroGrade = nullptr, double* outMacroCurvZ = nullptr) const noexcept;
    double EvalJointFast(double z) const noexcept;
    RoadSample SampleRoadFast(double z, double lat, double* outMacroCurvZ = nullptr) const noexcept;

    int FindLeaderInLane(std::size_t selfIdx, int lane, double& outGap, double& outLeaderSpeed) const noexcept;
    bool IsTargetLaneGapSafe(std::size_t selfIdx, int targetLane) const noexcept;
    bool IsSpawnSlotClear(std::size_t selfIdx, int lane, double z, double speed) const noexcept;
    double ComputeIdmAccel(const AgentState& a, double gap, double leaderSpeed, bool hasLeader) const noexcept;
    double ComputeWander(const AgentState& a, double t, double& outVel, double& outAccel) const noexcept;
    double ComputeWarmupStartZ(double targetZ, double speed, double durationSec) const noexcept;

    const Snapshot* FindSnapshot(std::uint64_t tick) const noexcept;
    static Pose LerpPose(const Pose& a, const Pose& b, float alpha) noexcept;

    Config config_{};
    RoadCache roadCache_{};
    Rng rng_{};
    std::vector<AgentState> agents_;
    std::vector<Vehicle> published_;
    std::array<Snapshot, 3> history_{};

    // Pre-allocated per-tick scratch buffers (zero heap allocations during Step/SampleAt).
    std::vector<double> scratchAccels_;
    std::vector<double> scratchLeaderGaps_;
    std::vector<double> scratchLeaderSpeeds_;
    std::vector<double> scratchStopBarGaps_;
    std::vector<std::vector<std::size_t>> laneBuckets_;
    std::vector<std::vector<std::size_t>> parkedBuckets_;

    bool boxClearNS_ = true;
    bool boxClearEW_ = true;
    std::size_t heroIdx_ = 0;
    std::uint64_t tick_ = 0;
    double simClock_ = 0.0;
    std::uint32_t nextVehicleId_ = 1;
};

} // namespace nagi::traffic
