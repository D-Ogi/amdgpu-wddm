/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

// CPU-limited segments: a concert audience around the stage. Each body part of each person is one draw with its own constants
// and textures, as in a game with unique objects. The simulation is the same for each API: the frame count and the time step are
// fixed, so each API gets exactly the same draws (CrowdFrame::hash proves it).

#include "bench_common.h"

#include <memory>

namespace nagi {

class JobPool;

enum CrowdMesh : uint32_t { kMeshTorso, kMeshLegs, kMeshHead, kMeshHair, kMeshArm, kMeshStick, kMeshBox,
                            kMeshUpperArm, kMeshForearm, kMeshHand, kMeshThigh, kMeshShin, kMeshShoe, kMeshBand, kMeshBead, kCrowdMeshes }; // at most 16 (sort key)
enum CrowdPipe : uint32_t { kPipeCloth, kPipeSkin, kPipeStage, kPipeGlow, kPipeShadow, kCrowdPipes };

static constexpr uint32_t kCrowdMaterials = 64;    // each material has 2 textures
static constexpr uint32_t kCrowdTexSize = 32;      // texels, R8G8B8A8_UNORM, one mip level
static constexpr uint32_t kCrowdShadowSize = 2048; // D32_FLOAT

// Constant buffer b0, the same for all draws of a frame
struct alignas(256) CrowdViewCB {
    float  viewProj[16];
    float  lightViewProj[16];
    Float4 camPosTime;
    Float4 lightPos[4];   // xyz, w = range
    Float4 lightColor[4]; // rgb, w = intensity
    Float4 sunDir;        // xyz = direction to the shadow light, w = depth bias
};
static_assert(sizeof(CrowdViewCB) == 512, "CrowdViewCB must be 512 bytes");

// Constant buffer b1, one for each draw
struct alignas(256) CrowdDrawCB {
    Float4 world[3]; // row r: world[r] = dot(float4(pos, 1), row)
    Float4 color;    // rgb, w = glow
    Float4 params;   // x = uv scale, yzw = light of the person's own light stick
};
static_assert(sizeof(CrowdDrawCB) == 256, "CrowdDrawCB must be 256 bytes");

struct CrowdDraw {
    uint32_t object;   // index into CrowdFrame::objects
    uint16_t material; // textures 2 * material and 2 * material + 1
    uint8_t  mesh;     // CrowdMesh
    uint8_t  pipe;     // CrowdPipe
};

struct CrowdAssets {
    struct Mesh {
        std::vector<Vertex>   vertices;
        std::vector<uint16_t> indices;
        Float3                center{};
        float                 radius = 0.0f;
    };
    Mesh                  meshes[kCrowdMeshes];
    std::vector<uint32_t> texels; // kCrowdMaterials * 2 textures of kCrowdTexSize * kCrowdTexSize
};

struct CrowdFrame {
    CrowdViewCB        view{};
    const CrowdDrawCB* objects = nullptr;
    const CrowdDraw*   draws = nullptr; // [0, shadowCount) = shadow pass, [shadowCount, drawCount) = main pass (never empty)
    uint32_t           shadowCount = 0;
    uint32_t           drawCount = 0;
    uint64_t           triangles = 0;
    uint64_t           hash = 0;
};

class CrowdSim {
public:
    CrowdSim(const CrowdConfig& cfg, uint32_t width, uint32_t height);
    ~CrowdSim();

    // Moves the audience one step and builds the sorted draw list. Also puts the concert camera into frameCb.
    const CrowdFrame& Step(double timeSec, FrameCB& frameCb);

    const CrowdConfig& Config() const { return m_cfg; }
    const CrowdAssets& Assets() const { return m_assets; }
    JobPool&           Pool() { return *m_pool; }
    uint32_t           MaxDraws() const; // upper limit of drawCount for all frames

private:
    struct Fan;
    struct Prop;
    struct Chunk;
    struct ViewVolume;

    void BuildAudience();
    void BuildProps();
    void SimulateChunk(uint32_t chunk, float t, const ViewVolume& main, const ViewVolume& shadow);
    void EmitProps(float t, const ViewVolume& main, const ViewVolume& shadow);
    void Emit(Chunk& out, uint32_t mesh, uint32_t pipe, uint32_t material, bool castShadow, const CrowdDrawCB& cb,
              const ViewVolume& main, const ViewVolume& shadow);

    CrowdConfig              m_cfg;
    uint32_t                 m_width, m_height;
    uint32_t                 m_columns = 0;
    uint32_t                 m_partsPerFan = 0;
    CrowdAssets              m_assets;
    std::unique_ptr<JobPool> m_pool;
    std::vector<Fan>         m_fans;
    std::vector<Float3>      m_positions[2]; // the neighbours are read from the last step, so the thread order has no effect
    uint32_t                 m_current = 0;
    std::vector<Prop>        m_props;
    std::vector<Chunk>       m_chunks;       // the last chunk holds the props
    std::vector<CrowdDrawCB> m_objects;
    std::vector<uint64_t>    m_keys;
    std::vector<CrowdDraw>   m_draws;
    CrowdFrame               m_frame;
};

// The part [first, first + count) of the draws that command list `list` of `lists` records.
inline void CrowdListRange(const CrowdFrame& f, uint32_t lists, uint32_t list, uint32_t& first, uint32_t& count) {
    first = (uint32_t)((uint64_t)f.drawCount * list / lists);
    count = (uint32_t)((uint64_t)f.drawCount * (list + 1) / lists) - first;
}

// Puts the scene of the dance on the concert stage. Each object stays: the mirror floor gets the size of the stage, and the spires
// stand on the ground around the audience.
void FitShowcaseToConcert(SceneGeometry& geom);

double CrowdNowMs(); // QueryPerformanceCounter in ms

} // namespace nagi
