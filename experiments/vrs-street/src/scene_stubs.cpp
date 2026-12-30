/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "scene_desc.h"

namespace nagi {

namespace {

bool StubBuildAssets(const BenchConfig&, const StudioModel*, SceneAssets& outAssets, std::string& outError) {
    outAssets = SceneAssets{};
    outError = "Scene stub is not yet implemented";
    return false;
}

bool StubSeekAndWarmup(const BenchConfig&, const SceneAssets&, double, SceneRuntime&,
                       StreetStream::Batch& outBatch, std::string& outError) {
    outBatch = StreetStream::Batch{};
    outError = "Scene stub is not yet implemented";
    return false;
}

bool StubEvaluateFrame(const BenchConfig&, const SceneAssets&, double, uint32_t, bool,
                       SceneRuntime&, FrameInput& outInput, std::string& outError) {
    outInput = FrameInput{};
    outError = "Scene stub is not yet implemented";
    return false;
}

bool StubStreamTick(const BenchConfig&, const SceneAssets&, double, uint32_t, SceneRuntime&,
                    StreetStream::Batch& outBatch, std::string& outError) {
    outBatch = StreetStream::Batch{};
    outError = "Scene stub is not yet implemented";
    return false;
}

} // namespace

SceneDesc GetStubSceneDesc(SceneId id) {
    switch (id) {
    case SceneId::S2_Overpass:
        return {
            SceneId::S2_Overpass, "s2", "S2 Overpass", false, 4.5, 15.0,
            StubBuildAssets, StubSeekAndWarmup, StubEvaluateFrame, StubStreamTick
        };
    case SceneId::S3_City:
        return {
            SceneId::S3_City, "s3", "S3 City", false, 4.5, 15.0,
            StubBuildAssets, StubSeekAndWarmup, StubEvaluateFrame, StubStreamTick
        };
    case SceneId::S4_Highway:
        return {
            SceneId::S4_Highway, "s4", "S4 Highway", false, 4.5, 15.0,
            StubBuildAssets, StubSeekAndWarmup, StubEvaluateFrame, StubStreamTick
        };
    case SceneId::S5_Plaza:
        return {
            SceneId::S5_Plaza, "s5", "S5 Plaza", false, 4.5, 15.0,
            StubBuildAssets, StubSeekAndWarmup, StubEvaluateFrame, StubStreamTick
        };
    case SceneId::S6_Forest:
        return {
            SceneId::S6_Forest, "s6", "S6 Forest", false, 4.5, 15.0,
            StubBuildAssets, StubSeekAndWarmup, StubEvaluateFrame, StubStreamTick
        };
    default:
        return {
            id, "stub", "Stub Scene", false, 4.5, 15.0,
            StubBuildAssets, StubSeekAndWarmup, StubEvaluateFrame, StubStreamTick
        };
    }
}

} // namespace nagi
