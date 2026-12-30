/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */

// Two thin sheets of spray per rear wheel. Heights and half widths
// increase downstream. A common tint makes overlapping sheets independent
// of their drawing order. The glass pass supplies depth testing and alpha.
static MeshSlice BuildTireSpray(SceneGeometry& scene) {
    MeshSlice part{};
    part.meshType = 13;
    part.vertexOffset = int32_t(scene.vertices.size());
    part.indexOffset = uint32_t(scene.indices.size());
    constexpr unsigned rows = 12;
    for (float wheel : {-.84f,.84f}) {
        for (float incline : {-.60f,.60f}) {
            const auto base = uint32_t(scene.vertices.size() - part.vertexOffset);
            for (unsigned j = 0; j <= rows; ++j) {
                const float v = float(j) / rows;
                const float half = .08f + .52f*v;
                const float high = .06f + v*(1.20f - .54f*v);
                const float z = 1.53f + v*4.8f;
                for (float side : {-1.f,1.f}) {
                    float x = wheel + half * side;
                    float y = .016f + high * (.5f + incline*side*.5f);
                    scene.vertices.push_back({{x,y,z},{0.f,1.f,0.f},{.5f+.5f*side,v}});
                }
                if (!j) continue;
                unsigned i = base + (j-1u)*2u;
                scene.indices.insert(scene.indices.end(), {i,i+2,i+1,i+1,i+2,i+3});
            }
        }
    }
    part.indexCount = uint32_t(scene.indices.size()) - part.indexOffset;
    part.instanceOffset = uint32_t(scene.solidInstances.size());
    unsigned count=scene.simulatedTraffic ? NAGI_TRAFFIC_LIMIT : unsigned(std::size(kTraffic));
    for (unsigned car=1; car<=count; ++car) {
        const auto pose = Pose(scene.simulatedTraffic ? 0u : car,0);
        scene.solidInstances.push_back({
            {pose.p.x,0,pose.p.z,1}, {pose.yaw,0,0,1},
            {.30f,.37f,.48f,.19f}, {13,0,float(car),0}
        });
    }
    part.instanceCount = count;
    return part;
}
