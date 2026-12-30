/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Standalone host unit test for Unified Benchmark Base (D045 + P020 Parts 4-6).
// Zero GPU/window creation; runs completely headless on the host CPU.

#include "bench_common.h"
#include "d3d12_drain.h"
#include "gpu_passes.h"
#include "material_bank.h"
#include "scene_desc.h"
#include "vrs_evidence.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

int gPass = 0;
int gFail = 0;

void Check(bool cond, const char* expr, int line) {
    if (cond) {
        ++gPass;
    } else {
        ++gFail;
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
    }
}

#define EXPECT(expr) Check((expr), #expr, __LINE__)

// IEEE-754 float32 <-> binary16 (FP16) exact round-trip helper for motion ID verification.
uint16_t FloatToFp16(float f) {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, 4);
    const uint16_t sign = (uint16_t)((bits >> 16) & 0x8000u);
    int exp = (int)((bits >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x007FFFFFu;
    if (exp <= 0) return sign;
    if (exp >= 31) return (uint16_t)(sign | 0x7C00u);
    const uint32_t hm = (mant + 0x00001000u) >> 13;
    return (uint16_t)(sign | ((uint16_t)exp << 10) | (uint16_t)hm);
}

float Fp16ToFloat(uint16_t h) {
    const uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    const uint32_t exp  = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;
    if (exp == 0) bits = sign;
    else bits = sign | ((exp + 112u) << 23) | (mant << 13);
    float f = 0.0f;
    std::memcpy(&f, &bits, 4);
    return f;
}

// Build a valid in-memory DDS DX10 buffer for any supported 2D format and mip count.
std::vector<uint8_t> BuildSyntheticDdsDx10(uint32_t width, uint32_t height, uint32_t mips,
                                           uint32_t dxgiFormat, uint8_t fillByte) {
    std::vector<uint8_t> buf(4u + 124u + 20u, 0u);
    const uint32_t magic = 0x20534444u; // 'DDS '
    std::memcpy(buf.data(), &magic, 4u);

    auto writeU32 = [&](size_t off, uint32_t v) { std::memcpy(buf.data() + off, &v, 4u); };
    // DDS_HEADER starts at offset 4
    writeU32(4u + 0u, 124u);                          // dwSize
    writeU32(4u + 4u, 0x00021007u);                   // dwFlags (CAPS|HEIGHT|WIDTH|PIXELFORMAT|MIPMAPCOUNT)
    writeU32(4u + 8u, height);                        // dwHeight
    writeU32(4u + 12u, width);                        // dwWidth
    writeU32(4u + 24u, mips);                         // dwMipMapCount
    writeU32(4u + 72u, 32u);                          // ddspf.dwSize
    writeU32(4u + 76u, 0x4u);                         // ddspf.dwFlags = DDPF_FOURCC
    writeU32(4u + 80u, 0x30315844u);                  // ddspf.dwFourCC = 'DX10'
    writeU32(4u + 104u, 0x00401008u);                 // dwCaps
    // DDS_HEADER_DXT10 starts at offset 128
    writeU32(128u + 0u, dxgiFormat);                  // dxgiFormat
    writeU32(128u + 4u, 3u);                          // D3D10_RESOURCE_DIMENSION_TEXTURE2D
    writeU32(128u + 8u, 0u);                          // miscFlag
    writeU32(128u + 12u, 1u);                         // arraySize
    writeU32(128u + 16u, 0u);                         // miscFlags2

    size_t payload = 0;
    const uint32_t unit = nagi::FormatBytesPerUnit(dxgiFormat);
    const bool bc = nagi::IsBlockCompressedFormat(dxgiFormat);
    for (uint32_t m = 0; m < mips; ++m) {
        const uint32_t mw = std::max(1u, width >> m);
        const uint32_t mh = std::max(1u, height >> m);
        if (bc) {
            payload += (size_t)std::max(1u, (mw + 3u) / 4u) * std::max(1u, (mh + 3u) / 4u) * unit;
        } else {
            payload += (size_t)mw * mh * unit;
        }
    }
    const size_t base = buf.size();
    buf.resize(base + payload, fillByte);
    return buf;
}

void TestFrameCbAndCameraHistory() {
    using namespace nagi;
    EXPECT(sizeof(FrameCB) == 1024u);
    EXPECT(offsetof(FrameCB, viewProj) == 0u);
    EXPECT(offsetof(FrameCB, invViewProj) == 64u);
    EXPECT(offsetof(FrameCB, camPosTime) == 128u);
    EXPECT(offsetof(FrameCB, stageParams) == 368u);
    EXPECT(offsetof(FrameCB, heroChromeSphere) == 384u);
    EXPECT(offsetof(FrameCB, heroWaterSphere) == 512u);
    EXPECT(offsetof(FrameCB, cubePassParams) == 528u);
    EXPECT(offsetof(FrameCB, prevViewProj) == 544u);
    EXPECT(offsetof(FrameCB, postParams0) == 608u);
    EXPECT(offsetof(FrameCB, postParams1) == 624u);
    EXPECT(offsetof(FrameCB, trafficOptions) == 640u);
    EXPECT(offsetof(FrameCB, daylight) == 656u);
    EXPECT(sizeof(StreetLight) == 64u);
    EXPECT(offsetof(FrameCB, driveMaterials) == 720u);
    EXPECT(offsetof(FrameCB, displayParams) == 736u);
    EXPECT(offsetof(FrameCB, motionParams) == 752u);
    EXPECT(offsetof(FrameCB, shadowParams) == 768u);
    EXPECT(offsetof(FrameCB, worldExtra) == 832u);

    // Concert FrameCB preserves heroWaterSphere and resets cleanly via CameraHistory.
    CameraHistory histA{};
    FrameCB cb0a{}, cb1a{}, cb0b{};
    BuildConcertFrameConstants(2.4, 1280, 720, Preset::Ultra, nullptr, CameraMode::Orbit, histA, cb0a);
    BuildConcertFrameConstants(2.4 + (1.0 / 60.0), 1280, 720, Preset::Ultra, nullptr, CameraMode::Orbit, histA, cb1a);
    EXPECT(cb0a.heroWaterSphere.w > 0.99f && cb0a.heroWaterSphere.w < 1.01f);
    EXPECT(cb0a.displayParams.w == 0.0f);
    EXPECT(cb0a.postParams0.z == 0.0f); // first frame is cut -> mbStrength == 0
    EXPECT(cb1a.postParams0.z > 0.5f);  // continuous next frame -> mbStrength > 0

    // Resetting CameraHistory reproduces byte-identical frame 0 (no static state leak).
    histA.Reset();
    BuildConcertFrameConstants(2.4, 1280, 720, Preset::Ultra, nullptr, CameraMode::Orbit, histA, cb0b);
    EXPECT(std::memcmp(&cb0a, &cb0b, sizeof(FrameCB)) == 0);
}

void TestWorldCompositeSelection() {
    using namespace nagi;
    FrameCB cb{};
    EXPECT(!UseSimpleWorldComposite(false, cb)); // Concert
    EXPECT(UseSimpleWorldComposite(true, cb));

    // Simulate consecutive frames. Either effect alone needs the full path.
    cb.postParams0.w = 1.05f;
    EXPECT(!UseSimpleWorldComposite(true, cb));
    cb.bloomParams.w = 0.0012f;
    EXPECT(!UseSimpleWorldComposite(true, cb));
    cb.postParams0.w = 0.0f;
    EXPECT(!UseSimpleWorldComposite(true, cb));
    cb.bloomParams.w = -0.0f;
    EXPECT(UseSimpleWorldComposite(true, cb));

    // These are exact switches. Do not silently drop a weak effect.
    cb.postParams0.w = 1e-8f;
    EXPECT(!UseSimpleWorldComposite(true, cb));
    cb.postParams0.w = 0.0f;
    cb.bloomParams.w = -1e-8f;
    EXPECT(!UseSimpleWorldComposite(true, cb));
}

void TestMotionPairAndFp16Ids() {
    using namespace nagi;
    static_assert(sizeof(nagi::vehicle::MotionPair) == 352u, "MotionPair size");
    static_assert(kMaxMotionIds == 1284u && kMaxMotionIds <= 2048u, "FP16 exact integer bound");
    EXPECT(sizeof(nagi::vehicle::MotionPair) == 352u);
    EXPECT(kMaxMotionVehicles == 256u);
    EXPECT(kMaxMotionIds == 1284u);

    // Verify all 1284 negative motion IDs round-trip through binary16 with zero loss or collision.
    std::set<int32_t> seen;
    uint32_t exactCount = 0;
    for (uint32_t car = 0; car < kMaxMotionVehicles; ++car) {
        const uint32_t maxPart = (car == 0u) ? 8u : 4u;
        for (uint32_t part = 0; part <= maxPart; ++part) {
            const float alpha = nagi::vehicle::MotionAlpha(car, part);
            EXPECT(alpha < 0.0f);
            const uint16_t h = FloatToFp16(alpha);
            const float back = Fp16ToFloat(h);
            if (back == alpha) ++exactCount;
            const int32_t codeInt = (int32_t)(-back);
            seen.insert(codeInt);

            const uint32_t code0 = (uint32_t)(codeInt - 1);
            EXPECT(nagi::vehicle::MotionSlot(code0) == car);
            EXPECT(nagi::vehicle::MotionPart(code0) == part);
        }
    }
    EXPECT(exactCount == 1284u);
    EXPECT(seen.size() == 1284u);

    // Out-of-range guards return 0.0f
    EXPECT(nagi::vehicle::MotionAlpha(256u, 0u) == 0.0f);
    EXPECT(nagi::vehicle::MotionAlpha(1u, 5u) == 0.0f);
}

void TestS1StreetMotionAndSceneTable() {
    using namespace nagi;
    size_t count = 0;
    const SceneDesc* table = GetSceneTable(count);
    EXPECT(count == (size_t)SceneId::Count);
    EXPECT(count == 7u);
    EXPECT(table[0].id == SceneId::Concert && table[0].implemented);
    EXPECT(table[1].id == SceneId::S1_Street && table[1].implemented);
    for (size_t i = 2; i < count; ++i) {
        EXPECT(!table[i].implemented);
    }

    double totalShortWithSettle = 0.0;
    for (size_t i = 0; i < count; ++i) {
        totalShortWithSettle += kSettleSeconds + table[i].shortSec;
    }
    EXPECT(totalShortWithSettle >= 25.0 && totalShortWithSettle <= 40.0);

    // Build and evaluate S1 Street in daylight mode (simulated traffic + MotionPair packer).
    BenchConfig cfg{};
    cfg.mode = BenchMode::Short;
    cfg.preset = Preset::Low; // fast build in host unit test
    cfg.width = 1280;
    cfg.height = 720;
    cfg.texturesDir = "textures";

    const SceneDesc* s1 = FindSceneByKey("s1");
    EXPECT(s1 != nullptr && s1->implemented);

    SceneAssets assets{};
    std::string err;
    EXPECT(s1->buildAssets(cfg, nullptr, assets, err));
    EXPECT(assets.id == SceneId::S1_Street);
    EXPECT(assets.usesStreetStream);
    EXPECT(assets.materials.LayerCount() == 1u);
    EXPECT(assets.materials.materialInfo[0].uvScaleX == 0.8f);
    EXPECT(assets.materials.materialInfo[0].uvScaleY == 0.8f);
    EXPECT(assets.materials.skyCube.width == 256u && assets.materials.skyCube.arraySize == 6u);
    EXPECT(assets.materials.skyCube.dxgiFormat == DxgiFmt::R16G16B16A16Float);
    EXPECT(assets.materials.skyCube.mipLevels == 9u);

    SceneRuntime runtime{};
    StreetStream::Batch initBatch{};
    EXPECT(s1->seekAndWarmup(cfg, assets, 0.5, runtime, initBatch, err));
    EXPECT(initBatch.count == StreetTile::visible);

    FrameInput in{};
    EXPECT(s1->evaluateFrame(cfg, assets, 0.5, 0u, false, runtime, in, err));
    EXPECT(in.isStreetWorld);
    EXPECT(UseSimpleWorldComposite(in.isStreetWorld, in.cb));
    EXPECT(in.cb.displayParams.w == 1.0f);
    EXPECT(in.cb.heroWaterSphere.w == 0.0f);
    EXPECT(in.cb.driveMaterials.y == 1.0f);
    EXPECT(in.motionPairs != nullptr && !in.motionPairs->empty());
    EXPECT(in.motionPairs->size() <= kMaxMotionVehicles);
    EXPECT(in.cb.motionParams.x == (float)in.motionPairs->size());
    EXPECT(in.cb.motionParams.y == 0.0f);
    EXPECT(in.solidInstancesOverride != nullptr);
    EXPECT(in.solidInstancesOverride->size() == assets.geom.solidInstances.size());

    // Round-trip PartHistory on hero body and front-left wheel from packed MotionPair[0].
    const auto& heroPair = (*in.motionPairs)[0];
    const Float3 localPt{ 0.35f, 0.42f, -1.10f };
    const Float3 curBody = nagi::vehicle::BodyToWorld(localPt, heroPair.current, 1.0f);
    const Float3 expPrev = nagi::vehicle::BodyToWorld(localPt, heroPair.previous, 1.0f);
    const Float3 gotPrev = nagi::vehicle::PartHistory(curBody, heroPair, 0u);
    const float bodyErr = std::fabs(gotPrev.x - expPrev.x) + std::fabs(gotPrev.y - expPrev.y) + std::fabs(gotPrev.z - expPrev.z);
    EXPECT(bodyErr < 1e-4f);

    const Float3 wheelLocal{ 0.05f, 0.20f, 0.12f };
    const Float3 curWheel = nagi::vehicle::BodyToWorld(
        nagi::vehicle::WheelToBody(wheelLocal, heroPair.current.wheels[0], 1.0f), heroPair.current, 1.0f);
    const Float3 expWheelPrev = nagi::vehicle::BodyToWorld(
        nagi::vehicle::WheelToBody(wheelLocal, heroPair.previous.wheels[0], 1.0f), heroPair.previous, 1.0f);
    const Float3 gotWheelPrev = nagi::vehicle::PartHistory(curWheel, heroPair, 1u);
    const float wheelErr = std::fabs(gotWheelPrev.x - expWheelPrev.x) +
                           std::fabs(gotWheelPrev.y - expWheelPrev.y) +
                           std::fabs(gotWheelPrev.z - expWheelPrev.z);
    EXPECT(wheelErr < 1e-4f);
}

void TestMaterialBankLoadersAndGuards() {
    using namespace nagi;
    std::string err;

    // 1. DDS DX10 loader across all supported formats
    const uint32_t kFormats[] = {
        DxgiFmt::BC7UnormSrgb, DxgiFmt::BC7Unorm, DxgiFmt::BC5Unorm, DxgiFmt::BC4Unorm,
        DxgiFmt::R8G8B8A8UnormSrgb, DxgiFmt::R8G8B8A8Unorm, DxgiFmt::R16G16B16A16Float
    };
    for (uint32_t fmt : kFormats) {
        auto dds = BuildSyntheticDdsDx10(64u, 64u, 7u, fmt, 0x5Au);
        TextureImage img{};
        EXPECT(LoadDdsMemory(dds.data(), dds.size(), img, err));
        EXPECT(img.width == 64u && img.height == 64u && img.mipLevels == 7u && img.dxgiFormat == fmt);
        EXPECT(img.subresources.size() == 7u);
        EXPECT(img.subresources[6].width == 1u && img.subresources[6].height == 1u);
    }

    // Reject truncated DDS and unsupported format
    {
        auto truncDds = BuildSyntheticDdsDx10(64u, 64u, 7u, DxgiFmt::BC7UnormSrgb, 0x11u);
        truncDds.pop_back();
        TextureImage bad{};
        EXPECT(!LoadDdsMemory(truncDds.data(), truncDds.size(), bad, err));

        auto badFmt = BuildSyntheticDdsDx10(16u, 16u, 1u, 999u, 0x11u);
        EXPECT(!LoadDdsMemory(badFmt.data(), badFmt.size(), bad, err));
    }

    // 2. Real PNG loading via Win32 WIC + full box-filter mip chain on asphalt_dry
    {
        const std::string baseDir = "textures";
        TextureImage pngBase{}, pngNormal{}, pngRough{};
        EXPECT(LoadPngFile(baseDir + "\\asphalt_dry\\asphalt_dry_base.png", TextureSemantic::BaseColorSrgb, pngBase, err));
        EXPECT(pngBase.width == 2048u && pngBase.height == 2048u && pngBase.mipLevels == 12u);
        EXPECT(pngBase.dxgiFormat == DxgiFmt::R8G8B8A8UnormSrgb);
        EXPECT(pngBase.subresources[11].width == 1u && pngBase.subresources[11].height == 1u);

        EXPECT(LoadPngFile(baseDir + "\\asphalt_dry\\asphalt_dry_normal.png", TextureSemantic::Normal, pngNormal, err));
        EXPECT(pngNormal.width == 2048u && pngNormal.height == 2048u && pngNormal.mipLevels == 12u);
        EXPECT(pngNormal.dxgiFormat == DxgiFmt::R8G8B8A8Unorm);
        // Verify coarsest normal mip is renormalized to unit length
        const uint8_t* n11 = pngNormal.data.data() + pngNormal.subresources[11].dataOffset;
        const float nx = ((float)n11[0] / 255.0f) * 2.0f - 1.0f;
        const float ny = ((float)n11[1] / 255.0f) * 2.0f - 1.0f;
        const float nz = ((float)n11[2] / 255.0f) * 2.0f - 1.0f;
        const float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
        EXPECT(std::fabs(nLen - 1.0f) < 0.03f);

        EXPECT(LoadPngFile(baseDir + "\\asphalt_dry\\asphalt_dry_rough.png", TextureSemantic::Roughness, pngRough, err));
        EXPECT(pngRough.width == 2048u && pngRough.height == 2048u && pngRough.mipLevels == 12u);
        EXPECT(pngRough.dxgiFormat == DxgiFmt::R8G8B8A8Unorm);
    }

    // 3. Strict mismatch rejection (5hvcu #1): width, height, format, mipLevels
    {
        MaterialBank bank{};
        bank.InitializeDefaults();
        TextureImage b0{}, n0{}, r0{};
        auto dB0 = BuildSyntheticDdsDx10(64u, 64u, 7u, DxgiFmt::BC7UnormSrgb, 0x20u);
        auto dN0 = BuildSyntheticDdsDx10(64u, 64u, 7u, DxgiFmt::BC5Unorm,     0x80u);
        auto dR0 = BuildSyntheticDdsDx10(64u, 64u, 7u, DxgiFmt::BC4Unorm,     0xC0u);
        EXPECT(LoadDdsMemory(dB0.data(), dB0.size(), b0, err));
        EXPECT(LoadDdsMemory(dN0.data(), dN0.size(), n0, err));
        EXPECT(LoadDdsMemory(dR0.data(), dR0.size(), r0, err));
        EXPECT(bank.AddLayer("layer0", b0, n0, r0, { 0.8f, 0.8f, 0.0f, 0.0f }, err));
        EXPECT(bank.LayerCount() == 1u);

        // Wrong width
        TextureImage badW{};
        auto dBadW = BuildSyntheticDdsDx10(32u, 64u, 7u, DxgiFmt::BC7UnormSrgb, 0x20u);
        EXPECT(LoadDdsMemory(dBadW.data(), dBadW.size(), badW, err));
        EXPECT(!bank.AddLayer("bad_w", badW, n0, r0, { 1.0f, 1.0f, 0.0f, 0.0f }, err));
        EXPECT(bank.LayerCount() == 1u);

        // Wrong height
        TextureImage badH{};
        auto dBadH = BuildSyntheticDdsDx10(64u, 32u, 7u, DxgiFmt::BC7UnormSrgb, 0x20u);
        EXPECT(LoadDdsMemory(dBadH.data(), dBadH.size(), badH, err));
        EXPECT(!bank.AddLayer("bad_h", badH, n0, r0, { 1.0f, 1.0f, 0.0f, 0.0f }, err));
        EXPECT(bank.LayerCount() == 1u);

        // Wrong format (BC7_UNORM instead of BC7_UNORM_SRGB)
        TextureImage badFmt{};
        auto dBadFmt = BuildSyntheticDdsDx10(64u, 64u, 7u, DxgiFmt::BC7Unorm, 0x20u);
        EXPECT(LoadDdsMemory(dBadFmt.data(), dBadFmt.size(), badFmt, err));
        EXPECT(!bank.AddLayer("bad_fmt", badFmt, n0, r0, { 1.0f, 1.0f, 0.0f, 0.0f }, err));
        EXPECT(bank.LayerCount() == 1u);

        // Wrong mip count (1 instead of 7) on rough map -> atomic rollback of base/normal too
        TextureImage badMip{};
        auto dBadMip = BuildSyntheticDdsDx10(64u, 64u, 1u, DxgiFmt::BC4Unorm, 0xC0u);
        EXPECT(LoadDdsMemory(dBadMip.data(), dBadMip.size(), badMip, err));
        EXPECT(!bank.AddLayer("bad_mip", b0, n0, badMip, { 1.0f, 1.0f, 0.0f, 0.0f }, err));
        EXPECT(bank.LayerCount() == 1u);
        EXPECT(bank.matBase.LayerCount() == 1u && bank.matNormal.LayerCount() == 1u && bank.matRough.LayerCount() == 1u);

        // 4. Strict 256 MB VRAM cap (CheckBudget)
        const uint64_t texBytes = bank.TotalTextureBytes();
        EXPECT(texBytes < MaterialBank::kMaxSceneVramBytes);
        EXPECT(bank.CheckBudget(MaterialBank::kMaxSceneVramBytes - texBytes, err));
        EXPECT(!bank.CheckBudget(MaterialBank::kMaxSceneVramBytes - texBytes + 1ull, err));
        EXPECT(err.find("VRAM budget exceeded") != std::string::npos);
    }
}

void TestComputeStatsAndTimeWeightedLow() {
    using namespace nagi;

    // 1. Uniform frames: legacy == time-weighted == 100 FPS
    BenchResult u{};
    u.frameTimesMs.assign(100, 10.0);
    u.elapsedSeconds = 1.0;
    ComputeStats(u);
    EXPECT(std::fabs(u.avgFps - 100.0) < 1e-6);
    EXPECT(std::fabs(u.low1PctFps - 100.0) < 1e-6);
    EXPECT(std::fabs(u.low1PctTimeFps - 100.0) < 1e-6);

    // 2. Single 50 ms hitch among 100 x 5 ms frames (total = 550 ms)
    //    Legacy 1% low: ceil(101 * 0.01) = 2 frames -> (50 + 5)/2 = 27.5 ms -> 36.3636 FPS
    //    Time-weighted 1% low: 1% of 550 ms = 5.5 ms -> 1 frame (50 ms >= 5.5 ms) -> 20.0 FPS
    BenchResult spike{};
    spike.frameTimesMs.assign(100, 5.0);
    spike.frameTimesMs.push_back(50.0);
    spike.elapsedSeconds = 0.55;
    ComputeStats(spike);
    EXPECT(std::fabs(spike.low1PctFps - (1000.0 / 27.5)) < 1e-6);
    EXPECT(std::fabs(spike.low1PctTimeFps - 20.0) < 1e-6);

    // 3. Multi-frame tail: 199 x 10 ms + 1 x 20 ms = 2010 ms; 1% = 20.1 ms
    //    Needs 20 ms + 10 ms = 30 ms (2 frames) -> 1000 * 2 / 30 = 66.6667 FPS
    BenchResult tail{};
    tail.frameTimesMs.assign(199, 10.0);
    tail.frameTimesMs.push_back(20.0);
    tail.elapsedSeconds = 2.01;
    ComputeStats(tail);
    EXPECT(std::fabs(tail.low1PctTimeFps - (2000.0 / 30.0)) < 1e-6);
}

void TestFixed120HzClockAnd10FpsLimit() {
    using namespace nagi;
    FixedSimClock clk{};
    clk.Reset(0.0);

    // 60 FPS -> 2 steps per frame, never hits cap
    EXPECT(clk.Advance(1.0 / 60.0, true) == 2u);
    EXPECT(!clk.hitStepCap);
    EXPECT(std::fabs(clk.RenderTimeSec() - (1.0 / 60.0)) < 1e-9);

    // Exact 10 FPS boundary (100.0 ms) -> 12 steps, valid
    clk.Reset(0.0);
    EXPECT(clk.Advance(0.100, true) == 12u);
    EXPECT(!clk.hitStepCap);

    // Slow frame during 0.5 s settle (isMeasured = false) -> does NOT invalidate
    clk.Reset(0.0);
    EXPECT(clk.Advance(0.180, false) == 12u);
    EXPECT(!clk.hitStepCap);

    // Slow measured frame (101 ms < 10 FPS) -> invalidates!
    clk.Reset(0.0);
    EXPECT(clk.Advance(0.101, true) == 12u);
    EXPECT(clk.hitStepCap);
}

void TestValidateJsonNullAvgFpsAndSuiteHash() {
    using namespace nagi;

    BenchConfig cfg{};
    cfg.mode = BenchMode::Validate;
    cfg.width = 1280;
    cfg.height = 720;
    cfg.preset = Preset::Ultra;

    SceneResult sConcert{};
    sConcert.id = SceneId::Concert;
    sConcert.key = "concert";
    sConcert.status = "ok";
    sConcert.nullAvgFps = true;
    sConcert.measuredFrames = 60;
    sConcert.elapsedSeconds = 1.0;
    sConcert.frameTimesMs.assign(60, 16.6667);
    sConcert.materialManifestHash = 0x1122334455667788ull;
    ComputeSceneStats(sConcert);

    SceneResult sStub{};
    sStub.id = SceneId::S2_Overpass;
    sStub.key = "s2";
    sStub.status = "stub";
    sStub.nullAvgFps = true;
    sStub.valid = false;
    sStub.invalidReason = "stub_scene_not_implemented";

    BenchResult res{};
    res.api = ApiKind::D3D12;
    res.mode = BenchMode::Validate;
    res.ok = true;
    res.width = 1280;
    res.height = 720;
    res.preset = Preset::Ultra;
    res.shaderModel = "SM6.9-MS";
    res.nullAvgFps = true;
    res.frameTimesMs = sConcert.frameTimesMs;
    res.scenes = { sConcert, sStub };
    res.segment = "validate";
    FinalizeSuiteValidity(res);
    ComputeStats(res);

    EXPECT(!res.valid);
    EXPECT(res.invalidReason == "contains_stub_scenes");

    const std::string h1 = ComputeSuiteHash(res.mode, res.width, res.height, res.preset, res.shaderModel, res.scenes);
    const std::string h2 = ComputeSuiteHash(res.mode, res.width, res.height, res.preset, res.shaderModel, res.scenes);
    EXPECT(h1.size() == 64u);
    EXPECT(h1 == h2);

    // Changing mode, resolution, preset, or material manifest hash changes suite_hash
    const std::string hShort = ComputeSuiteHash(BenchMode::Short, res.width, res.height, res.preset, res.shaderModel, res.scenes);
    const std::string hRes   = ComputeSuiteHash(res.mode, 2560, 1600, res.preset, res.shaderModel, res.scenes);
    EXPECT(h1 != hShort);
    EXPECT(h1 != hRes);

    std::vector<SceneResult> modScenes = res.scenes;
    modScenes[0].materialManifestHash ^= 1ull;
    const std::string hMat = ComputeSuiteHash(res.mode, res.width, res.height, res.preset, res.shaderModel, modScenes);
    EXPECT(h1 != hMat);

    res.suiteHash = h1;
    std::ostringstream oss;
    WriteBenchResultsJson(oss, cfg, { res }, false);
    const std::string json = oss.str();

    EXPECT(json.find("\"mode\": \"validate\"") != std::string::npos);
    EXPECT(json.find("\"avg_fps\": null") != std::string::npos);
    EXPECT(json.find("\"status\": \"stub\"") != std::string::npos);
    EXPECT(json.find("\"valid\": false") != std::string::npos);
    EXPECT(json.find("\"invalid_reason\": \"contains_stub_scenes\"") != std::string::npos);
    EXPECT(json.find("\"invalid_reason\": \"stub_scene_not_implemented\"") != std::string::npos);
    EXPECT(json.find("\"low_1pct_time_fps\":") != std::string::npos);
    EXPECT(json.find("\"suite_hash\": \"" + h1 + "\"") != std::string::npos);
}

void TestVrsReport() {
    using namespace nagi;
    BenchConfig cfg{};
    cfg.vrsPair = true;
    BenchResult run{};
    run.ok = run.valid = true;
    run.api = ApiKind::D3D12;
    auto report = [&]() {
        std::ostringstream stream;
        WriteBenchResultsJson(stream, cfg, { run }, false);
        return stream.str();
    };

    // The configuration can be off after a reversed pair. Use the result's segment.
    run.segment = "vrs_map_1x1";
    const auto control = report();
    EXPECT(control.find("\"vrs_requested\": true") != std::string::npos);
    EXPECT(control.find("\"vrs_map_cost_included\": true") != std::string::npos);
    EXPECT(control.find("\"vrs_usage\": \"unverified\"") != std::string::npos);
    EXPECT(control.find("\"vrs_map_interval_us\": null") != std::string::npos);

    cfg.vrsDiagnostics = true;
    run.segment = "diagnostic_off";
    run.rateIntervalUs.assign(kRateCount, 1.25);
    EXPECT(report().find("\"vrs_map_interval_us\": [1.25, 1.25") != std::string::npos);
    run.rateIntervalUs.pop_back();
    EXPECT(report().find("\"vrs_map_interval_us\": null") != std::string::npos);

    cfg.vrsBloom = true;
    for (auto pass : {vrs::StreetPass::Off, vrs::StreetPass::Map1x1, vrs::StreetPass::On}) {
        cfg.streetPass = pass;
        EXPECT(!cfg.UseRateMap());
        EXPECT(cfg.UseBloomRate() == (pass != vrs::StreetPass::Off));
    }
    run.segment = "diagnostic_bloom_off";
    run.ratePsInvocations.assign(kRateCount, 1000);
    run.rateIntervalUs.assign(kRateCount, 1.25);
    const auto off = report();
    EXPECT(off.find("\"vrs_requested\": false") != std::string::npos);
    EXPECT(off.find("\"vrs_usage\": \"off\"") != std::string::npos);
    run.segment = "diagnostic_bloom_requested";
    const auto bloom = report();
    EXPECT(bloom.find("\"vrs_target\": \"bloom\"") != std::string::npos);
    EXPECT(bloom.find("\"vrs_bloom_interval_us\": [1.25, 1.25") != std::string::npos);
    EXPECT(bloom.find("\"vrs_bloom_ps_invocations\": [1000, 1000") != std::string::npos);
    EXPECT(bloom.find("\"vrs_opaque_ps_invocations\"") == std::string::npos);
    EXPECT(bloom.find("\"vrs_map_interval_us\"") == std::string::npos);
    EXPECT(bloom.find("\"vrs_usage_verified\": false") != std::string::npos);
    EXPECT(bloom.find("\"vrs_map_cost_included\": false") != std::string::npos);
    EXPECT(bloom.find("\"vrs_requested\": true") != std::string::npos);

    cfg.compactPair = true;
    cfg.streetPass = vrs::StreetPass::Off;
    for (bool reduced : {false, true}) {
        cfg.compactBloom = reduced;
        EXPECT(!cfg.UseRateMap() && !cfg.UseBloomRate());
        run.segment = reduced ? "diagnostic_compact_reduced_off" : "diagnostic_compact_full_off";
        const auto compact = report();
        EXPECT(compact.find(reduced ? "\"compact_bloom\": true" : "\"compact_bloom\": false") != std::string::npos);
        EXPECT(compact.find("\"vrs_requested\": false") != std::string::npos);
        EXPECT(compact.find("\"vrs_usage\": \"off\"") != std::string::npos);
        EXPECT(compact.find("\"vrs_map_cost_included\": false") != std::string::npos);
    }
    cfg.compactPair = cfg.compactBloom = false;
    run.segment = "diagnostic_bloom_1x1";
    EXPECT(report().find("\"vrs_requested\": true") != std::string::npos);
    run.valid = false;
    run.invalidReason = "vrs_1x1_rgb_mismatch";
    const uint8_t black[4]{}, changed[4]{1, 0, 0, 0};
    for (auto frame : kRateFrames)
        EXPECT(run.rateError.Add(frame, frame, black, 4, 4, frame == 120 ? changed : black, 4, 4, 1, 1));
    const auto mismatch = report();
    EXPECT(mismatch.find("\"max_channel_error_8bit\":1") != std::string::npos);
    EXPECT(mismatch.find("\"max_channel_frame\":120") != std::string::npos);
}

void TestVrsEvidence() {
    using namespace nagi::vrs;
    using P = StreetPass;
    EXPECT((ParseOrder("off,on") == PassOrder{P::Off, P::On}));
    EXPECT((ParseOrder("on,off") == PassOrder{P::On, P::Off}));
    EXPECT((ParseOrder("off,1x1") == PassOrder{P::Off, P::Map1x1}));
    EXPECT((ParseOrder("1x1,off") == PassOrder{P::Map1x1, P::Off}));
    EXPECT((ParseOrder("1x1,on") == PassOrder{P::Map1x1, P::On}));
    EXPECT((ParseOrder("on,1x1") == PassOrder{P::On, P::Map1x1}));
    for (auto bad : {"", "off", "off,on,1x1", "on,on", "off,off", "1x1,1x1", "off,2x2", ",on", "on,"})
        EXPECT(!ParseOrder(bad));

    Evidence e{};
    auto result = [&]() { return Compare(e, 80., 100.); };
    EXPECT(result().use == Use::Unsupported);
    e.supported = true;
    EXPECT(result().use == Use::NotBound);
    e.mapBound = true;
    EXPECT(result().use == Use::Unverified);
    e.complete = true;
    e.tiles = 20;
    EXPECT(result().use == Use::FullRateOnly);
    EXPECT(!result().fpsChangePercent);
    e.coarseTiles = 4;
    EXPECT(result().use == Use::Unverified);
    EXPECT(!result().fpsChangePercent);
    e.matchedCoarse = 12;
    EXPECT(result().use == Use::Active);
    EXPECT(result().execution == Execution::Unknown);
    EXPECT(result().fpsChangePercent == 25.);
    EXPECT(Compare(e, 80., 70.).fpsChangePercent == -12.5);
    // A one-code red difference in one BGRA pixel must survive averaging.
    {
        constexpr uint32_t width = 1280, height = 720, pitch = width * 4;
        constexpr size_t red = 503 * pitch + 1004 * 4 + 2;
        std::vector<uint8_t> a(pitch * height);
        a[red] = 75;
        auto b = a;
        b[red] = 76;
        ImageError single{};
        for (uint32_t frame : {60u, 120u, 179u}) {
            const auto& target = frame == 120 ? b : a;
            EXPECT(single.Add(frame, frame, a.data(), a.size(), pitch,
                              target.data(), target.size(), pitch, width, height));
        }
        EXPECT(single.worstFrame == 120);
        EXPECT(single.peak == 1 && single.peakFrame == 120);
        EXPECT(std::abs(single.worst * width * height * 3 - 1.) < 1e-12);
        EXPECT(std::abs(single.mean * width * height * 9 - 1.) < 1e-12);
    }
    ImageError images{};
    const uint8_t off[12] = {0,0,0,255, 99,99,99,99, 2,2,2,255};
    const uint8_t same[8] = {0,0,0,0, 2,2,2,0};
    const uint8_t changed[8] = {2,2,2,0, 4,4,4,0};
    EXPECT(!images.Add(60,61,off,12,8,same,8,4,1,2));
    EXPECT(!images.Add(60,60,off,11,8,same,8,4,1,2));
    EXPECT(images.Add(60,60,off,12,8,same,8,4,1,2));
    EXPECT(images.mean == 0. && images.worstFrame == 60);
    EXPECT(images.peak == 0 && images.peakFrame == 60);
    EXPECT(!images.Add(60,60,off,12,8,same,8,4,1,2));
    EXPECT(!images.Add(120,120,off,12,8,changed,8,4,1,1));
    EXPECT(images.Add(120,120,off,12,8,changed,8,4,1,2));
    EXPECT(images.count == 2 && images.mean == 1.);
    EXPECT(images.worst == 2. && images.worstFrame == 120);
    EXPECT(images.peak == 2 && images.peakFrame == 120);
    EXPECT(Compare(e, 100., 100.).fpsChangePercent == 0.);
    EXPECT(!Compare(e, 0., 100.).fpsChangePercent);
    for (auto path : {Execution::Software, Execution::Hardware}) {
        e.execution = path;
        EXPECT(result().execution == path);
    }
    e.unexpectedCoarse = 1;
    EXPECT(result().use == Use::Unverified);
    EXPECT(result().execution == Execution::Unknown);
    EXPECT(!result().fpsChangePercent);
    e.unexpectedCoarse = 0;
    e.cancelled = true;
    EXPECT(result().use == Use::Cancelled);
    EXPECT(!result().fpsChangePercent);
}

void TestStubSceneAndSuiteValidity() {
    using namespace nagi;

    auto makeImplScene = [](SceneId id, const char* key, double sec, bool valid, const char* reason) {
        SceneResult sr{};
        sr.id = id;
        sr.key = key;
        sr.status = valid ? "ok" : "invalid";
        sr.elapsedSeconds = sec;
        sr.valid = valid;
        sr.invalidReason = reason ? reason : "";
        return sr;
    };
    auto makeStubScene = [](SceneId id, const char* key) {
        SceneResult sr{};
        sr.id = id;
        sr.key = key;
        sr.status = "stub";
        sr.nullAvgFps = true;
        sr.elapsedSeconds = 999.0; // must be excluded from totalMeasuredElapsed
        sr.valid = false;
        sr.invalidReason = "stub_scene_not_implemented";
        return sr;
    };

    // Esc can end the first or the last scene. Neither run is a complete sample.
    for (bool prefix : {false, true}) {
        BenchResult res{};
        if (prefix) res.scenes.push_back(makeImplScene(SceneId::Concert, "concert", 4.5, true, ""));
        SceneResult scene = makeImplScene(SceneId::S1_Street, "s1", 0.1, true, "");
        FinalizeSceneStatus(scene, res.error, true);
        EXPECT(scene.status == "invalid");
        res.scenes.push_back(scene);
        FinalizeSuiteValidity(res);
        EXPECT(!res.valid);
        EXPECT(res.invalidReason == "user_cancelled");
    }
    for (const char* reason : {"s1 probe evaluateFrame: failed", "s1 WarmupProbeFrame: failed"}) {
        BenchResult res{};
        res.error = reason;
        SceneResult scene{};
        FinalizeSceneStatus(scene, res.error, false);
        EXPECT(scene.status == "failed");
        EXPECT(scene.invalidReason == res.error);
        res.scenes.push_back(scene);
        FinalizeSuiteValidity(res);
        EXPECT(!res.valid);
        EXPECT(res.invalidReason == res.error);
    }

    // (a) Stub scene contract
    const SceneResult stub = makeStubScene(SceneId::S2_Overpass, "s2");
    EXPECT(stub.status == "stub");
    EXPECT(stub.nullAvgFps);
    EXPECT(!stub.valid);
    EXPECT(stub.invalidReason == "stub_scene_not_implemented");

    // (b) Suite containing stubs reports valid: false + "contains_stub_scenes" and excludes stubs from elapsedSeconds
    {
        BenchResult res{};
        res.mode = BenchMode::Short;
        res.scenes = {
            makeImplScene(SceneId::Concert,   "concert", 4.5, true, ""),
            makeImplScene(SceneId::S1_Street, "s1",      4.5, true, ""),
            makeStubScene(SceneId::S2_Overpass, "s2"),
        };
        FinalizeSuiteValidity(res);
        res.ok = res.error.empty();
        EXPECT(res.ok);
        EXPECT(!res.valid);
        EXPECT(res.invalidReason == "contains_stub_scenes");
        EXPECT(std::fabs(res.elapsedSeconds - 9.0) < 1e-9);
    }

    // (c) Real-scene failure takes precedence over "contains_stub_scenes" (both orderings)
    {
        BenchResult res{};
        res.mode = BenchMode::Short;
        res.scenes = {
            makeStubScene(SceneId::S2_Overpass, "s2"),
            makeImplScene(SceneId::Concert,   "concert", 4.5, false, "frame_exceeded_10fps_limit"),
            makeImplScene(SceneId::S1_Street, "s1",      4.5, true,  ""),
        };
        FinalizeSuiteValidity(res);
        EXPECT(!res.valid);
        EXPECT(res.invalidReason == "frame_exceeded_10fps_limit");
        EXPECT(std::fabs(res.elapsedSeconds - 9.0) < 1e-9);
    }
    {
        BenchResult res{};
        res.mode = BenchMode::Short;
        res.scenes = {
            makeImplScene(SceneId::Concert,   "concert", 4.5, false, "frame_exceeded_10fps_limit"),
            makeStubScene(SceneId::S2_Overpass, "s2"),
        };
        FinalizeSuiteValidity(res);
        EXPECT(!res.valid);
        EXPECT(res.invalidReason == "frame_exceeded_10fps_limit");
        EXPECT(std::fabs(res.elapsedSeconds - 4.5) < 1e-9);
    }

    // (d) Suite with only implemented valid scenes reports valid: true
    {
        BenchResult res{};
        res.mode = BenchMode::Single;
        res.scenes = {
            makeImplScene(SceneId::Concert,   "concert", 4.5, true, ""),
            makeImplScene(SceneId::S1_Street, "s1",      4.5, true, ""),
        };
        FinalizeSuiteValidity(res);
        res.ok = res.error.empty();
        EXPECT(res.ok);
        EXPECT(res.valid);
        EXPECT(res.invalidReason.empty());
        EXPECT(std::fabs(res.elapsedSeconds - 9.0) < 1e-9);
    }
}

void TestGpuPassLogLegacyAndMultiScene() {
    using namespace nagi;
    char tmpDir[MAX_PATH]{};
    GetTempPathA(MAX_PATH, tmpDir);
    const std::string legacyPath = std::string(tmpDir) + "nagi_ut_passes_legacy.csv";
    const std::string multiPath  = std::string(tmpDir) + "nagi_ut_passes_multi.csv";

    double passUs[kGpuPassCount]{};
    passUs[(uint32_t)GpuPass::Shadow] = 0.0;
    passUs[(uint32_t)GpuPass::Opaque] = 1234.5;
    passUs[(uint32_t)GpuPass::Composite] = 200.0;
    const double totalUs = 1434.5;

    // Legacy single-segment: 20 passes + frame_total = 21 data lines + 1 header = 22 lines
    {
        GpuPassLog log(legacyPath, false);
        log.BeginApi("D3D12");
        log.AddFrame(0u, passUs, totalUs);
        std::string err;
        EXPECT(log.Write(err));

        std::ifstream ifs(legacyPath);
        std::string line;
        std::vector<std::string> lines;
        while (std::getline(ifs, line)) lines.push_back(line);
        EXPECT(lines.size() == 22u);
        EXPECT(lines[0] == "api,frame,pass,us");
        bool sawShadow = false;
        for (const auto& l : lines) {
            if (l.find(",shadow,") != std::string::npos) sawShadow = true;
        }
        EXPECT(!sawShadow);
        DeleteFileA(legacyPath.c_str());
    }

    // Multi-scene: 21 passes (including shadow = 0.000) + frame_total = 22 data lines + 1 header = 23 lines
    {
        GpuPassLog log(multiPath, true);
        log.BeginApi("D3D12");
        log.SetCurrentScene("concert");
        log.AddFrame(0u, passUs, totalUs);
        std::string err;
        EXPECT(log.Write(err));

        std::ifstream ifs(multiPath);
        std::string line;
        std::vector<std::string> lines;
        while (std::getline(ifs, line)) lines.push_back(line);
        EXPECT(lines.size() == 23u);
        EXPECT(lines[0] == "api,frame,scene,pass,us");
        EXPECT(lines[1] == "D3D12,0,concert,shadow,0.000");
        DeleteFileA(multiPath.c_str());
    }
}

// Minimal COM fakes for headless D3D12 queue drain and resource-retention tests (zero GPU/d3d12.dll calls).
struct FakeD3D12Resource final : public ID3D12Resource {
    ULONG refs = 1;
    ULONG releases = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ++releases;
        if (refs > 0) --refs;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Map(UINT, const D3D12_RANGE*, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE Unmap(UINT, const D3D12_RANGE*) override {}
    D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { return {}; }
    D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override { return 0; }
    HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D12_BOX*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS*) override { return E_NOTIMPL; }
};

struct FakeD3D12Device final : public ID3D12Device {
    HRESULT removedReason = S_OK;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    UINT STDMETHODCALLTYPE GetNodeCount() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE, ID3D12CommandAllocator*, ID3D12PipelineState*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE, void*, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override { return 0; }
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT, const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CopyDescriptors(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT, UINT, const D3D12_RESOURCE_DESC*) override { return {}; }
    D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE) override { return {}; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64, D3D12_FENCE_FLAGS, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return removedReason; }
    void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC*, UINT, UINT, UINT64, D3D12_PLACED_SUBRESOURCE_FOOTPRINT*, UINT*, UINT64*, UINT64*) override {}
    HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT*, D3D12_PACKED_MIP_INFO*, D3D12_TILE_SHAPE*, UINT*, UINT, D3D12_SUBRESOURCE_TILING*) override {}
    LUID STDMETHODCALLTYPE GetAdapterLuid() override { return {}; }
};

struct FakeD3D12Fence final : public ID3D12Fence {
    UINT64 completed = 0;
    HRESULT setEventHr = S_OK;
    bool signalEventOnSet = true;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return completed; }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64 value, HANDLE hEvent) override {
        if (FAILED(setEventHr)) return setEventHr;
        if (signalEventOnSet) {
            if (completed < value) completed = value;
            if (hEvent) SetEvent(hEvent);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Signal(UINT64 value) override {
        completed = value;
        return S_OK;
    }
};

struct FakeD3D12CommandQueue final : public ID3D12CommandQueue {
    HRESULT signalHr = S_OK;
    bool advanceFenceOnSignal = false;
    FakeD3D12Fence* targetFence = nullptr;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT, const D3D12_TILE_RANGE_FLAGS*, const UINT*, const UINT*, D3D12_TILE_MAPPING_FLAGS) override {}
    void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, D3D12_TILE_MAPPING_FLAGS) override {}
    void STDMETHODCALLTYPE ExecuteCommandLists(UINT, ID3D12CommandList* const*) override {}
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override {
        if (FAILED(signalHr)) return signalHr;
        if (advanceFenceOnSignal && targetFence && fence == targetFence) {
            targetFence->completed = value;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence*, UINT64) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64*, UINT64*) override { return E_NOTIMPL; }
    D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return {}; }
};

void TestD3D12QueueDrainRetention() {
    using namespace nagi;
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    EXPECT(ev != nullptr);

    // 1. Normal SignalFence OK + WaitForFence OK -> staging & scene resources released (0 leaks).
    {
        FakeD3D12Device dev;
        FakeD3D12Fence fence;
        FakeD3D12CommandQueue queue;
        queue.targetFence = &fence;
        uint64_t counter = 0;
        std::string err;

        FakeD3D12Resource stageA, stageB;
        std::vector<ID3D12Resource*> staging = { &stageA, &stageB };
        std::vector<ID3D12Resource*> retained;

        const DrainOutcome out = DrainD3D12QueueOutcome(&dev, &queue, &fence, ev, counter, err, 20);
        ReleaseOrRetainD3D12Resources(out, staging, retained);
        EXPECT(out == DrainOutcome::Idle);
        EXPECT(CanReleaseAfterDrain(out));
        EXPECT(counter == 1u);
        EXPECT(staging.empty());
        EXPECT(retained.empty());
        EXPECT(stageA.refs == 0u && stageA.releases == 1u);
        EXPECT(stageB.refs == 0u && stageB.releases == 1u);
    }

    // 2. SignalFence fails (E_OUTOFMEMORY) on a LIVE device (GetDeviceRemovedReason() == S_OK):
    //    staging and teardown resources MUST be retained (not released while GPU work may be pending),
    //    then released cleanly once a later drain succeeds.
    {
        FakeD3D12Device dev;
        dev.removedReason = S_OK;
        FakeD3D12Fence fence;
        FakeD3D12CommandQueue queue;
        queue.signalHr = E_OUTOFMEMORY;
        uint64_t counter = 3;
        std::string err;

        FakeD3D12Resource stageA, stageB;
        std::vector<ID3D12Resource*> staging = { &stageA, &stageB };
        std::vector<ID3D12Resource*> retained;

        const DrainOutcome out = DrainD3D12QueueOutcome(&dev, &queue, &fence, ev, counter, err, 20);
        ReleaseOrRetainD3D12Resources(out, staging, retained);
        EXPECT(out == DrainOutcome::LiveUnknown);
        EXPECT(!CanReleaseAfterDrain(out));
        EXPECT(counter == 3u);
        EXPECT(staging.empty());
        EXPECT(retained.size() == 2u);
        EXPECT(stageA.refs == 1u && stageA.releases == 0u);
        EXPECT(stageB.refs == 1u && stageB.releases == 0u);

        // Subsequent successful drain releases retained resources cleanly.
        queue.signalHr = S_OK;
        const DrainOutcome recover = DrainD3D12QueueOutcome(&dev, &queue, &fence, ev, counter, err, 20);
        EXPECT(recover == DrainOutcome::Idle);
        EXPECT(CanReleaseAfterDrain(recover));
        if (CanReleaseAfterDrain(recover)) ReleaseRetainedD3D12Resources(retained);
        EXPECT(retained.empty());
        EXPECT(stageA.refs == 0u && stageA.releases == 1u);
        EXPECT(stageB.refs == 0u && stageB.releases == 1u);
    }

    // 3. SignalFence fails on a REMOVED device (DXGI_ERROR_DEVICE_REMOVED):
    //    confirmed device removal permits releasing staging and teardown resources cleanly.
    {
        FakeD3D12Device dev;
        dev.removedReason = DXGI_ERROR_DEVICE_REMOVED;
        FakeD3D12Fence fence;
        FakeD3D12CommandQueue queue;
        queue.signalHr = DXGI_ERROR_DEVICE_REMOVED;
        uint64_t counter = 5;
        std::string err;

        FakeD3D12Resource stageA;
        std::vector<ID3D12Resource*> staging = { &stageA };
        std::vector<ID3D12Resource*> retained;

        const DrainOutcome out = DrainD3D12QueueOutcome(&dev, &queue, &fence, ev, counter, err, 20);
        ReleaseOrRetainD3D12Resources(out, staging, retained);
        EXPECT(out == DrainOutcome::DeviceRemoved);
        EXPECT(CanReleaseAfterDrain(out));
        EXPECT(retained.empty());
        EXPECT(stageA.refs == 0u && stageA.releases == 1u);
    }

    // 4. SignalFence succeeds, WaitForFence fails (SetEventOnCompletion fails or wait times out)
    //    on a LIVE device -> resources are retained safely without hanging or releasing early.
    {
        FakeD3D12Device dev;
        dev.removedReason = S_OK;
        FakeD3D12Fence fence;
        fence.setEventHr = E_OUTOFMEMORY;
        FakeD3D12CommandQueue queue;
        uint64_t counter = 0;
        std::string err;

        FakeD3D12Resource stageFailEvent;
        std::vector<ID3D12Resource*> staging1 = { &stageFailEvent };
        std::vector<ID3D12Resource*> retained;

        const DrainOutcome out1 = DrainD3D12QueueOutcome(&dev, &queue, &fence, ev, counter, err, 10);
        ReleaseOrRetainD3D12Resources(out1, staging1, retained);
        EXPECT(out1 == DrainOutcome::LiveUnknown);
        EXPECT(!CanReleaseAfterDrain(out1));
        EXPECT(stageFailEvent.refs == 1u && stageFailEvent.releases == 0u);
        EXPECT(retained.size() == 1u);

        // Wait timeout (SetEventOnCompletion succeeds, event never signaled on live device).
        fence.setEventHr = S_OK;
        fence.signalEventOnSet = false;
        ResetEvent(ev);
        FakeD3D12Resource stageTimeout;
        std::vector<ID3D12Resource*> staging2 = { &stageTimeout };

        const DrainOutcome out2 = DrainD3D12QueueOutcome(&dev, &queue, &fence, ev, counter, err, 10);
        ReleaseOrRetainD3D12Resources(out2, staging2, retained);
        EXPECT(out2 == DrainOutcome::LiveUnknown);
        EXPECT(!CanReleaseAfterDrain(out2));
        EXPECT(stageTimeout.refs == 1u && stageTimeout.releases == 0u);
        EXPECT(retained.size() == 2u);

        // Once device removal is later confirmed, retained resources release cleanly.
        dev.removedReason = DXGI_ERROR_DEVICE_REMOVED;
        queue.signalHr = DXGI_ERROR_DEVICE_REMOVED;
        const DrainOutcome out3 = DrainD3D12QueueOutcome(&dev, &queue, &fence, ev, counter, err, 10);
        EXPECT(out3 == DrainOutcome::DeviceRemoved && CanReleaseAfterDrain(out3));
        ReleaseRetainedD3D12Resources(retained);
        EXPECT(retained.empty());
        EXPECT(stageFailEvent.refs == 0u && stageFailEvent.releases == 1u);
        EXPECT(stageTimeout.refs == 0u && stageTimeout.releases == 1u);
    }

    CloseHandle(ev);
}

} // namespace

int main() {
    TestFrameCbAndCameraHistory();
    TestWorldCompositeSelection();
    TestMotionPairAndFp16Ids();
    TestS1StreetMotionAndSceneTable();
    TestMaterialBankLoadersAndGuards();
    TestComputeStatsAndTimeWeightedLow();
    TestFixed120HzClockAnd10FpsLimit();
    TestValidateJsonNullAvgFpsAndSuiteHash();
    TestVrsEvidence();
    TestVrsReport();
    TestStubSceneAndSuiteValidity();
    TestGpuPassLogLegacyAndMultiScene();
    TestD3D12QueueDrainRetention();

    std::printf("bench_unit_test: %d PASSED, %d FAILED\n", gPass, gFail);
    return (gFail == 0) ? 0 : 1;
}
