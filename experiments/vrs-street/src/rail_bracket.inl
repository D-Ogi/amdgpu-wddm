/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The steel rail begins 120 mm above the concrete wall. The saddle
// and foot overlap their respective surfaces by 8 mm. Both stay inside
// the contact width even at the coarsest barrier spacing.
static MeshSlice BuildRailBracket(SceneGeometry& scene) {
    MeshSlice part{};
    part.meshType = 3;
    part.vertexOffset = int32_t(scene.vertices.size());
    part.indexOffset = uint32_t(scene.indices.size());
    auto piece = [&](float x, float z, float bottom, float top, float halfX,
                     float halfZ, float radius, float material = .20f) {
        AppendChamferedPrism(scene.vertices, scene.indices, part.vertexOffset,
                             {x,0,z}, bottom, top, halfX, halfZ, radius, material, material);
    };
    piece(0,0,.772f,.799f,.085f,.135f,.018f);
    piece(0,0,.796f,.884f,.034f,.070f,.012f);
    piece(0,0,.881f,.908f,.052f,.110f,.012f);
    for (float x : {-.055f,.055f})
        for (float z : {-.097f,.097f})
            piece(x,z,.797f,.810f,.012f,.012f,.005f);
    // Recess the amber strip into the road side of the web.
    piece(-.034f,0,.822f,.858f,.004f,.055f,.001f,.92f);
    part.indexCount = uint32_t(scene.indices.size()) - part.indexOffset;
    part.instanceOffset = uint32_t(scene.solidInstances.size());
    part.instanceCount = 75;
    for (unsigned i = 0; i < part.instanceCount; ++i) {
        const float z = -4.f * float(i);
        const Float3 p = RoadPos(z,10.905f);
        scene.solidInstances.push_back({
            {p.x,0,z,1}, {RoadYaw(z),0,0,1},
            {1.f,.55f,.09f,1}, {3,4,1.3f,0}
        });
    }
    return part;
}
