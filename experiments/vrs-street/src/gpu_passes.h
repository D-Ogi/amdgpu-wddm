/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nagi {

// GPU passes of one frame. Identical names and order in D3D11, D3D12, and Vulkan.
// A pass that does not run in a frame gets two adjacent stamps (near-zero us).
// In legacy single-segment mode (multiScene = false), GpuPass::Shadow is omitted from
// CSV output to preserve exact 20-pass + frame_total compatibility with timing.py.
enum class GpuPass : uint32_t {
    Shadow = 0,   // Pass S: directional shadow map (0 us on Concert; emitted in multi-scene mode)
    Cubemap,      // Pass C: six faces of the reflection cubemap
    Sky,          // Pass 0: sky and aurora into the HDR scene target
    Mirror,       // Pass 1a: planar mirror reflections and depth clear after them
    Floor,        // Pass 1b: translucent mirror floor / road
    Opaque,       // Pass 1c: scene opaque geometry
    Character,    // Pass 1d: hero characters (mesh-shader path or vertex path)
    Crowd,        // CPU-limited segments: audience lists
    Glass,        // Pass 1e: refractive glass / transparent surfaces
    Volumetrics,  // Additive light shafts / cones
    Particles,    // Additive sparkle / rain particles
    SsssH,        // Pass 2A: horizontal subsurface scattering
    SsssV,        // Pass 2A: vertical subsurface scattering
    DofMotion,    // Pass 2B: bokeh depth of field and camera motion blur
    BloomExtract, // Pass 2C: bright pass, half resolution
    BloomBlur,    // Pass 2C: blur H and blur V, half resolution
    FlareExtract, // Pass 2D: flare bright pass, half resolution
    FlareBlur,    // Pass 2D: anamorphic horizontal blur, half resolution
    FlareGhosts,  // Pass 2D: ghosts, halo and starburst, half resolution
    Composite,    // Pass 3: display composite and HUD into the back buffer
    Capture,      // Screenshot copy
    Count
};

static constexpr uint32_t kGpuPassCount = (uint32_t)GpuPass::Count;
static constexpr uint32_t kLegacyGpuPassCount = kGpuPassCount - 1u; // 20 passes (excluding Shadow)

// One stamp at the start of the frame, then one at the end of each pass.
// Pass p lasts from stamp p to stamp p + 1. The frame lasts from the first to the last stamp.
static constexpr uint32_t kGpuStampCount = kGpuPassCount + 1u;

const char* GpuPassName(GpuPass p);

// Index of the stamp that closes pass p.
inline uint32_t GpuStampIndex(GpuPass p) { return 1u + (uint32_t)p; }

// Holds GPU pass times of every frame of the run and writes them as CSV when the run ends.
// AddFrame does no file I/O and no allocation: BeginApi reserves room for one API.
class GpuPassLog {
public:
    // 60000 frames per API supports 40 s runs at up to 1500 FPS without overflow.
    static constexpr uint32_t kMaxFramesPerApi = 60000;

    explicit GpuPassLog(std::string csvPath, bool multiScene = false)
        : m_path(std::move(csvPath)), m_multiScene(multiScene) {}

    const std::string& Path() const { return m_path; }
    void SetMultiScene(bool multiScene) { m_multiScene = multiScene; }
    bool IsMultiScene() const { return m_multiScene; }

    // Called before each scene in multi-scene mode. sceneKey must have static lifetime.
    void SetCurrentScene(const char* sceneKey) { m_scene = (sceneKey && sceneKey[0]) ? sceneKey : "concert"; }
    const char* CurrentScene() const { return m_scene; }

    // Called once before each API run. apiName must stay alive until Write (ApiName() is static).
    void BeginApi(const char* apiName);

    // Record one frame whose stamps are all read back. usPerPass holds kGpuPassCount values.
    void AddFrame(uint32_t frameIndex, const double* usPerPass, double frameUs);
    void AddFrame(uint32_t frameIndex, const char* sceneKey, const double* usPerPass, double frameUs);

    // Note a frame whose stamps were not ready or not usable.
    void NoteDropped() { ++m_dropped; }

    uint32_t FrameCount() const { return (uint32_t)m_frames.size(); }
    uint32_t DroppedCount() const { return m_dropped; }
    uint32_t OverflowCount() const { return m_overflow; }

    bool Write(std::string& outError) const;

private:
    struct FrameRow {
        const char* api;
        const char* scene;
        uint32_t    index;
        double      frameUs;
        double      us[kGpuPassCount];
    };

    std::string           m_path;
    bool                  m_multiScene = false;
    const char*           m_api = "UNKNOWN";
    const char*           m_scene = "concert";
    uint32_t              m_apiFrames = 0;
    uint32_t              m_dropped = 0;
    uint32_t              m_overflow = 0;
    std::vector<FrameRow> m_frames;
};

} // namespace nagi
