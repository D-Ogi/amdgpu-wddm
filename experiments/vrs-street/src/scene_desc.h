/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#include "bench_common.h"
#include "material_bank.h"
#include "street_stream.h"
#include "wheel_history.h"
#include "wheel_pose.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nagi {

static_assert(sizeof(nagi::vehicle::MotionPair) == 352u, "MotionPair size contract");
static_assert(nagi::vehicle::MotionCapacity == kMaxMotionVehicles, "MotionCapacity must match kMaxMotionVehicles");
static_assert(nagi::vehicle::MotionCodeCount == kMaxMotionIds, "MotionCodeCount must match kMaxMotionIds");
static_assert(nagi::vehicle::MotionCodeCount <= 2048u, "Motion IDs must fit exact FP16 integers");

// Immutable per-scene GPU staging data handed to IBenchBackend::LoadScene().
struct SceneAssets {
    SceneId            id = SceneId::Concert;
    SceneGeometry      geom;
    const StudioModel* studio = nullptr;
    MaterialBank       materials;
    bool               usesRoadFilter = false;
    bool               usesShadowPass = false;
    bool               usesStreetStream = false;
};

// Complete per-frame CPU evaluation output handed to IBenchBackend::WarmupProbeFrame() / RenderFrame().
struct FrameInput {
    FrameCB                                       cb{};
    HudCB                                         hud{};
    BoneCB                                        bones[kMaxNagiDraws]{};
    uint32_t                                      boneSetCount = 0;
    const std::vector<nagi::vehicle::MotionPair>* motionPairs = nullptr;
    const std::vector<InstanceData>*              solidInstancesOverride = nullptr; // dynamic instances for Street; nullptr for static Concert
    bool                                          isStreetWorld = false;
};

// Plain per-scene mutable runtime state owned by the driver loop (no global statics).
struct SceneRuntime {
    CameraHistory                          concertCamera{};
    std::vector<nagi::vehicle::MotionPair> motionPairs;
    std::vector<InstanceData>              dynamicInstances;
    uint32_t                               streetUploads = 0;
    uint32_t                               streetWaits = 0;
    uint32_t                               lastRoadStep = 0;
    bool                                   streamStarted = false;
    void*                                  state = nullptr;
    void                                 (*destroyState)(void*) = nullptr;

    SceneRuntime() = default;
    ~SceneRuntime() { ResetState(); }
    SceneRuntime(const SceneRuntime&) = delete;
    SceneRuntime& operator=(const SceneRuntime&) = delete;

    void ResetState() {
        if (state && destroyState) destroyState(state);
        state = nullptr;
        destroyState = nullptr;
        concertCamera.Reset();
        motionPairs.clear();
        dynamicInstances.clear();
        streetUploads = 0;
        streetWaits = 0;
        lastRoadStep = 0;
        streamStarted = false;
    }
};

using BuildAssetsFn = bool (*)(const BenchConfig& cfg,
                               const StudioModel* studio,
                               SceneAssets& outAssets,
                               std::string& outError);

using SeekAndWarmupFn = bool (*)(const BenchConfig& cfg,
                                 const SceneAssets& assets,
                                 double startTimeSec,
                                 SceneRuntime& runtime,
                                 StreetStream::Batch& outInitialBatch,
                                 std::string& outError);

using EvaluateFrameFn = bool (*)(const BenchConfig& cfg,
                                 const SceneAssets& assets,
                                 double timeSec,
                                 uint32_t frameIdx,
                                 bool meshletView,
                                 SceneRuntime& runtime,
                                 FrameInput& outInput,
                                 std::string& outError);

using StreamTickFn = bool (*)(const BenchConfig& cfg,
                              const SceneAssets& assets,
                              double timeSec,
                              uint32_t frameIdx,
                              SceneRuntime& runtime,
                              StreetStream::Batch& outBatch,
                              std::string& outError);

// Flat POD scene descriptor table entry (zero OOP hierarchy).
struct SceneDesc {
    SceneId         id;
    const char*     key;
    const char*     name;
    bool            implemented;
    double          shortSec;
    double          fullSec;
    BuildAssetsFn   buildAssets;
    SeekAndWarmupFn seekAndWarmup;
    EvaluateFrameFn evaluateFrame;
    StreamTickFn    streamTick;
};

// Scene registry (defined in bench_scene.cpp, populated from scene_concert.cpp, scene_s1_street.cpp, scene_stubs.cpp)
const SceneDesc* GetSceneTable(size_t& outCount);
const SceneDesc* FindSceneById(SceneId id);
const SceneDesc* FindSceneByKey(const std::string& key);

// Individual scene descriptors
SceneDesc GetConcertSceneDesc();
SceneDesc GetS1StreetSceneDesc();
SceneDesc GetStubSceneDesc(SceneId id);

// Direct Concert entry points (scene_concert.cpp - exact frozen Concert math)
void BuildConcertGeometry(Preset preset, bool hasStudioModel, uint64_t studioTris, SceneGeometry& out);
void BuildConcertFrameConstants(double timeSec, uint32_t width, uint32_t height, Preset preset,
                                const StudioModel* studio, CameraMode camMode,
                                CameraHistory& history, FrameCB& out);
void BuildConcertCubemapFaceConstants(const FrameCB& mainCb, uint32_t cubeSize, FrameCB outFaces[6]);

// Direct S1 Street entry points (scene_s1_street.cpp)
void BuildStreetCubemapFaceConstants(const FrameCB& mainCb, uint32_t cubeSize, FrameCB outFaces[6]);
void BuildDriveInstances(const SceneGeometry& scene, const FrameCB& frame,
                         const std::vector<nagi::vehicle::MotionPair>* motionPairs, void* dst);

} // namespace nagi
