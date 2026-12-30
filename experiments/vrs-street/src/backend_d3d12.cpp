/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bench_common.h"
#include "d3d12_drain.h"
#include "vrs_histogram.h"
#include "api_validation.h"
#include "crowd_d3d12.h"
#include "gpu_passes.h"
#include "material_bank.h"
#include "scene_desc.h"
#include "shaders_dxbc.h"
#include "shaders_mesh_dxil.h"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace nagi {

namespace {

template <typename T>
void SafeRel12(T*& p) {
    if (p) { p->Release(); p = nullptr; }
}

D3D12_RESOURCE_BARRIER MakeBarrier(ID3D12Resource* res,
                                   D3D12_RESOURCE_STATES before,
                                   D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    return b;
}

#include "vrs_d3d12.inl"

inline size_t AlignUp(size_t value, size_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

D3D12_RESOURCE_DESC MakeBufferDesc(UINT64 bytes) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = std::max<UINT64>(bytes, 256u);
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}

#include "vrs_observe.inl"

} // namespace

class D3D12Backend final : public IBenchBackend {
public:
    static constexpr uint32_t kFrames      = 2; // in-flight command allocators / fences / upload rings / queries
    static constexpr uint32_t kSwapBuffers = 3; // unified triple-buffered DXGI swapchain backbuffers
    static_assert(kFrames == 2u, "In-flight frame ring contract");
    static_assert(kSwapBuffers == 3u, "Unified triple-buffered swapchain contract");
    static_assert(kSwapBuffers >= kFrames, "Swapchain must provide at least kFrames backbuffers");
    static constexpr uint32_t kShadowSize = 1536;
    static constexpr uint32_t kShadowCascades = 2;
    static constexpr size_t   kCbStride = 7 * sizeof(FrameCB) + sizeof(HudCB) + kMaxNagiDraws * sizeof(BoneCB);
    static constexpr size_t   kMotionSlotBytes = (size_t)kMaxMotionVehicles * sizeof(nagi::vehicle::MotionPair);

    // Persistent RTV heap layout (17 slots: 0..2 backbuffers, 3..16 offscreen targets)
    static constexpr uint32_t kRtvBack0      = 0;                       // 0..2 (kSwapBuffers = 3)
    static constexpr uint32_t kRtvSceneHdr   = kRtvBack0 + kSwapBuffers; // 3
    static constexpr uint32_t kRtvBloomA     = kRtvSceneHdr + 1;        // 4
    static constexpr uint32_t kRtvBloomB     = kRtvSceneHdr + 2;        // 5
    static constexpr uint32_t kRtvEnvCube0   = kRtvSceneHdr + 3;        // 6..11 (6 cubemap faces)
    static constexpr uint32_t kRtvPostHdrA   = kRtvEnvCube0 + 6;        // 12
    static constexpr uint32_t kRtvPostHdrB   = kRtvEnvCube0 + 7;        // 13
    static constexpr uint32_t kRtvFlareA     = kRtvEnvCube0 + 8;        // 14
    static constexpr uint32_t kRtvFlareB     = kRtvEnvCube0 + 9;        // 15
    static constexpr uint32_t kRtvRoad       = kRtvEnvCube0 + 10;       // 16
    static constexpr uint32_t kRtvHeapCount  = kRtvRoad + 1;            // 17
    static_assert(kRtvBack0 + kSwapBuffers <= kRtvSceneHdr, "Backbuffer RTV slots must not overlap SceneHdr");
    static_assert(kRtvHeapCount == 17u, "RTV heap slot count");

    // Persistent DSV heap layout (5 slots)
    static constexpr uint32_t kDsvScene      = 0;
    static constexpr uint32_t kDsvCube       = 1;
    static constexpr uint32_t kDsvRoad       = 2;
    static constexpr uint32_t kDsvShadow0    = 3;
    static constexpr uint32_t kDsvShadow1    = 4;
    static constexpr uint32_t kDsvHeapCount  = 5;

    // Persistent shader-visible SRV heap layout (44 slots)
    static constexpr uint32_t kSrvPairPostBloom  = 0;  // 0..1:   t0=postHdrA,   t1=bloomA
    static constexpr uint32_t kSrvPairBloomA     = 2;  // 2..3:   t0=bloomA,     t1=sceneHdr
    static constexpr uint32_t kSrvPairBloomB     = 4;  // 4..5:   t0=bloomB,     t1=sceneHdr
    static constexpr uint32_t kSrvScenePair      = 6;  // 6..7:   t0=nagi/street, t1=bloomA
    static constexpr uint32_t kSrvMeshletBase    = 8;  // 8..11:  t2..t5 (mesh shader buffers)
    static constexpr uint32_t kSrvEnvCube        = 12; // 12:     t2=m_envCube (TextureCube)
    static constexpr uint32_t kSrvPairSceneDepth = 13; // 13..14: t0=sceneHdr,   t1=depth(R32F)
    static constexpr uint32_t kSrvPairPostADepth = 15; // 15..16: t0=postHdrA,   t1=depth(R32F)
    static constexpr uint32_t kSrvPairPostBDepth = 17; // 17..18: t0=postHdrB,   t1=depth(R32F)
    static constexpr uint32_t kSrvPairFlareA     = 19; // 19..20: t0=flareA,     t1=postHdrA
    static constexpr uint32_t kSrvPairFlareB     = 21; // 21..22: t0=flareB,     t1=postHdrA
    static constexpr uint32_t kSrvFlareA         = 23; // 23:     t3=flareA (Composite gTex2)
    static constexpr uint32_t kSrvRoadPair       = 24; // 24..25: t0=streetTex,  t1=m_road (R11G11B10F)
    static constexpr uint32_t kSrvMotion0        = 26; // 26..27: t4=gMotion[fi] (stride 352, 256 elems)
    static constexpr uint32_t kSrvShadowMap      = 28; // 28:     t5=gShadowMap (real or 1x1 dummy)
    static constexpr uint32_t kSrvMatTable       = 29; // 29..37: t6..t14 contiguous 9-slot MaterialBank table
    static constexpr uint32_t kSrvMatBase        = 29; // t6  gMatBase
    static constexpr uint32_t kSrvMatNormal      = 30; // t7  gMatNormal
    static constexpr uint32_t kSrvMatRough       = 31; // t8  gMatRough
    static constexpr uint32_t kSrvMatRoomWin     = 32; // t9  gRoomWindows
    static constexpr uint32_t kSrvMatSky         = 33; // t10 gSky (TextureCube)
    static constexpr uint32_t kSrvMatDepthAo     = 34; // t11 gDepthAo
    static constexpr uint32_t kSrvMatScreenRefl  = 35; // t12 gScreenRefl
    static constexpr uint32_t kSrvMatInfo        = 36; // t13 gMaterialInfo (StructuredBuffer<float4>)
    static constexpr uint32_t kSrvMatFoliage    = 37; // t14 gFoliageAtlas
    static constexpr uint32_t kSrvShadowDummy    = 40; // 40:     1x1 dummy shadow SRV (used during Pass S)
    static constexpr uint32_t kVrsUav = 38; // 38..39: candidate mask and rate image
    static constexpr uint32_t kSrvHeapCount      = 44;
    static_assert(kSrvMatFoliage < kVrsUav && kVrsUav + 2 <= kSrvShadowDummy && kSrvShadowDummy < kSrvHeapCount);
    StreetRateMap m_rates;
    ID3D12GraphicsCommandList5* m_bloomList = nullptr;
    RateObservation m_observation;
    ID3D12PipelineState* m_observePso = nullptr;
    ID3D12QueryHeap* m_rateStats = nullptr;
    ID3D12Resource* m_rateReadback = nullptr;
    UINT m_rateCount = 0;
    // Optional diagnostic timestamps follow the pipeline statistics in the same buffer.
    static constexpr size_t kRateTickOffset = sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS) * kRateCount;
    static constexpr size_t kDiagnosticBytes = kRateTickOffset + 2 * kRateCount * sizeof(UINT64);
    static_assert(kRateTickOffset % 8 == 0, "ResolveQueryData requires 8-byte alignment");
    ID3D12QueryHeap* m_rateTimers = nullptr;
    double m_rateTickUs = 0;
    ID3D12Resource* m_mapReadback = nullptr;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT m_mapLayout{};
    size_t m_mapStride = 0;
    UINT m_mapCount = 0;

    static constexpr D3D12_RESOURCE_STATES kStreetRead = static_cast<D3D12_RESOURCE_STATES>(
        unsigned(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) |
        unsigned(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));

    // With VRS, compute and post-processing can share the same read state.
    // Use it from creation through every frame, including the settle pass.
    D3D12_RESOURCE_STATES SceneReadState() const {
        return m_cfg.UseRateMap() ? kStreetRead : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }

    ~D3D12Backend() override { Shutdown(); }

    ApiKind GetApi() const override { return ApiKind::D3D12; }

    GpuInfo GetGpuInfo() const override {
        return { m_gpuName, m_vendorId, m_deviceId };
    }

    bool UsedMeshShaders() const override { return m_meshPipelineReady; }

    const char* ActiveShaderModel() const override {
        switch (m_smTier) {
        case SmTier::Sm69: return m_meshPipelineReady ? "SM6.9-MS" : "SM6.9";
        case SmTier::Sm68: return m_meshPipelineReady ? "SM6.8-MS" : "SM6.8";
        case SmTier::Sm50:
        default:           return "SM5.0";
        }
    }

    FrameTimes GetFrameTimes() const override { return m_times; }

    // Called after the last frame and WaitIdle, outside both timing passes.
    std::vector<RateImage> m_rateImages;
    void TakeRateImages(std::vector<RateImage>& images) override {
        images.swap(m_rateImages);
    }

    bool ReadRateMap(BenchResult& result) override {
        if (!m_mapReadback || m_mapCount != kRateCount ||
            result.coarsePositions.size() != kRateCount) return false;
        std::vector<uint64_t> counts;
        counts.reserve(kRateCount);
        const D3D12_RANGE bytes{0, m_mapStride * kRateCount};
        void* data = nullptr;
        if (FAILED(m_mapReadback->Map(0, &bytes, &data)) || !data) return false;
        for (UINT i = 0; i < kRateCount; ++i) {
            const auto tiles = vrs::CountTiles(static_cast<const uint8_t*>(data) + i * m_mapStride,
                m_mapStride, m_mapLayout.Footprint.RowPitch, m_rates.cols, m_rates.rows,
                static_cast<uint8_t>(D3D12_SHADING_RATE_2X2));
            if (!tiles) break;
            if (const auto packed = result.coarsePositions[i]) {
                const auto x = (packed - 1) & 0xffffu;
                const auto y = (packed - 1) >> 16;
                if (x >= m_width || y >= m_height) break;
                const size_t offset = size_t(y / m_rates.tile) * m_mapLayout.Footprint.RowPitch
                                    + x / m_rates.tile;
                const auto* map = static_cast<const uint8_t*>(data) + i * m_mapStride;
                if (map[offset] != D3D12_SHADING_RATE_2X2) break;
            }
            counts.push_back(tiles->coarse);
        }
        const D3D12_RANGE noWrites{};
        m_mapReadback->Unmap(0, &noWrites);
        if (counts.size() != kRateCount) return false;
        result.rateTileSize = m_rates.tile;
        result.coarseTiles.swap(counts);
        return true;
    }

    void ResolveRateCounts(UINT index) {
        m_cmd->EndQuery(m_rateStats, D3D12_QUERY_TYPE_PIPELINE_STATISTICS, index);
        m_cmd->ResolveQueryData(m_rateStats, D3D12_QUERY_TYPE_PIPELINE_STATISTICS,
            index, 1, m_rateReadback, sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS) * index);
        if (index == m_rateCount) ++m_rateCount;
    }

    void StartRateTimer(UINT index) {
        if (m_rateTimers) m_cmd->EndQuery(m_rateTimers, D3D12_QUERY_TYPE_TIMESTAMP, 2 * index);
    }

    void StopRateTimer(UINT index) {
        if (!m_rateTimers) return;
        const UINT first = 2 * index;
        m_cmd->EndQuery(m_rateTimers, D3D12_QUERY_TYPE_TIMESTAMP, first + 1);
        m_cmd->ResolveQueryData(m_rateTimers, D3D12_QUERY_TYPE_TIMESTAMP, first, 2,
                                m_rateReadback, kRateTickOffset + first * sizeof(UINT64));
    }

    bool ReadRateCounts(BenchResult& result) override {
        auto& out = result.ratePsInvocations;
        if (!m_rateReadback || m_rateCount != kRateCount) return false;
        using Stats = D3D12_QUERY_DATA_PIPELINE_STATISTICS;
        out.reserve(kRateCount);
        const D3D12_RANGE bytes{0, kDiagnosticBytes};
        void* data = nullptr;
        if (FAILED(m_rateReadback->Map(0, &bytes, &data)) || !data) return false;
        const auto* stats = static_cast<const Stats*>(data);
        for (UINT i = 0; i < kRateCount; ++i) out.push_back(stats[i].PSInvocations);
        if (m_rateTimers) {
            result.rateIntervalUs.reserve(kRateCount);
            const auto* ticks = reinterpret_cast<const UINT64*>(static_cast<const uint8_t*>(data) + kRateTickOffset);
            for (UINT i = 0; i < 2 * kRateCount; i += 2) {
                if (ticks[i + 1] < ticks[i]) {
                    result.rateIntervalUs.clear();
                    break;
                }
                result.rateIntervalUs.push_back(static_cast<double>(ticks[i + 1] - ticks[i]) * m_rateTickUs);
            }
        }
        const D3D12_RANGE noWrites{};
        m_rateReadback->Unmap(0, &noWrites);
        // Bloom uses the timed shaders unchanged. Only opaque draws write the UAV.
        return m_cfg.vrsBloom || m_observation.Read(result);
    }
    double GetInitLoadMs() const override { return m_initLoadMs; }
    double GetLastSwitchUploadMs() const override { return m_lastSwitchUploadMs; }
    const std::string& GetLastError() const override { return m_lastError; }

    void SetCrowd(CrowdSim* sim) override { m_crowd = sim; }
    void SetCrowdFrame(const CrowdFrame* frame) override { m_crowdFrame = frame; }
    void SetPassLog(GpuPassLog* log) override { m_passLog = log; }

    void FlushPassLog() override {
        if (m_tsHeap && DrainQueue()) {
            for (uint32_t i = 0; i < kFrames; ++i) CollectPassTimes(i);
        }
    }

    bool InitDevice(HWND hwnd, const BenchConfig& cfg, std::string& outError) override {
        const double initStart = CrowdNowMs();
        m_lastError.clear();
        m_cfg = cfg;
        m_width = cfg.width;
        m_height = cfg.height;
        m_halfW = std::max<uint32_t>(1, m_width / 2);
        m_halfH = std::max<uint32_t>(1, m_height / 2);
        m_cubeSize = GetCubemapSize(cfg.preset);

        auto fail = [&](const std::string& msg) -> bool {
            outError = msg;
            m_lastError = msg;
            return false;
        };

        IDXGIFactory6* factory = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory6), (void**)&factory)) || !factory) {
            return fail("CreateDXGIFactory1 failed");
        }
        BOOL tearing = FALSE;
        if (SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing)))) {
            m_allowTearing = (tearing != FALSE);
        }

        IDXGIAdapter1* chosen = nullptr;
        uint32_t hwIndex = 0;
        for (UINT i = 0; ; ++i) {
            IDXGIAdapter1* ad = nullptr;
            if (factory->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND) break;
            if (!ad) continue;
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(ad->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
                char mb[256]{};
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, mb, sizeof(mb) - 1, nullptr, nullptr);
                if (AdapterMatchesFilter(mb, hwIndex, cfg.adapterFilter)) {
                    chosen = ad;
                    m_gpuName = mb;
                    m_vendorId = desc.VendorId;
                    m_deviceId = desc.DeviceId;
                    break;
                }
                hwIndex++;
            }
            ad->Release();
        }
        if (!chosen) {
            factory->Release();
            return fail("No matching DXGI hardware adapter found");
        }

        if (cfg.validate) EnableD3D12Validation();
        HRESULT hr = D3D12CreateDevice(chosen, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), (void**)&m_dev);
        chosen->Release();
        if (FAILED(hr) || !m_dev) {
            factory->Release();
            return fail("D3D12CreateDevice failed");
        }

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(m_dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&m_queue))) {
            factory->Release();
            return fail("CreateCommandQueue failed");
        }

        if (!cfg.offscreen) {
            DXGI_SWAP_CHAIN_DESC1 scd{};
            scd.Width = m_width;
            scd.Height = m_height;
            scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            scd.SampleDesc.Count = 1;
            scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scd.BufferCount = kSwapBuffers;
            scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            scd.Flags = m_allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

            IDXGISwapChain1* sc1 = nullptr;
            hr = factory->CreateSwapChainForHwnd(m_queue, hwnd, &scd, nullptr, nullptr, &sc1);
            factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
            if (FAILED(hr) || !sc1) {
                factory->Release();
                return fail("CreateSwapChainForHwnd(D3D12) failed");
            }
            hr = sc1->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&m_swap);
            sc1->Release();
            if (FAILED(hr) || !m_swap) {
                factory->Release();
                return fail("QueryInterface(IDXGISwapChain3) failed");
            }
        }
        factory->Release();

        // Persistent descriptor heaps: RTV (17), DSV (5), shader-visible SRV (44)
        D3D12_DESCRIPTOR_HEAP_DESC rhd{};
        rhd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rhd.NumDescriptors = kRtvHeapCount;
        if (FAILED(m_dev->CreateDescriptorHeap(&rhd, __uuidof(ID3D12DescriptorHeap), (void**)&m_rtvHeap))) {
            return fail("CreateDescriptorHeap(RTV) failed");
        }
        m_rtvStride = m_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

        D3D12_DESCRIPTOR_HEAP_DESC dhd{};
        dhd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        dhd.NumDescriptors = kDsvHeapCount;
        if (FAILED(m_dev->CreateDescriptorHeap(&dhd, __uuidof(ID3D12DescriptorHeap), (void**)&m_dsvHeap))) {
            return fail("CreateDescriptorHeap(DSV) failed");
        }
        m_dsvStride = m_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);

        D3D12_DESCRIPTOR_HEAP_DESC shd{};
        shd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        shd.NumDescriptors = kSrvHeapCount;
        shd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(m_dev->CreateDescriptorHeap(&shd, __uuidof(ID3D12DescriptorHeap), (void**)&m_srvHeap))) {
            return fail("CreateDescriptorHeap(SRV) failed");
        }
        m_srvStride = m_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        D3D12_HEAP_PROPERTIES defaultHeap{};
        defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_HEAP_PROPERTIES uploadHeap{};
        uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;

        // Backbuffers (kSwapBuffers = 3)
        for (uint32_t i = 0; i < kSwapBuffers; ++i) {
            if (m_swap) {
                if (FAILED(m_swap->GetBuffer(i, __uuidof(ID3D12Resource), (void**)&m_back[i]))) {
                    return fail("GetBuffer(D3D12) failed");
                }
            } else {
                D3D12_RESOURCE_DESC rd{};
                rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                rd.Width = m_width;
                rd.Height = m_height;
                rd.DepthOrArraySize = 1;
                rd.MipLevels = 1;
                rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                rd.SampleDesc.Count = 1;
                rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
                if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &rd,
                                                          D3D12_RESOURCE_STATE_PRESENT, nullptr,
                                                          __uuidof(ID3D12Resource), (void**)&m_back[i]))) {
                    return fail("CreateCommittedResource(offscreen back) failed");
                }
            }
            m_dev->CreateRenderTargetView(m_back[i], nullptr, RtvCpu(kRtvBack0 + i));
        }

        // Shared full/half-res HDR, Post, Bloom, Flare, and Road reflection targets
        auto makeRt = [&](uint32_t w, uint32_t h, uint32_t rtvSlot, ID3D12Resource*& outRes,
                          DXGI_FORMAT fmt = DXGI_FORMAT_R16G16B16A16_FLOAT) -> bool {
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rd.Width = w;
            rd.Height = h;
            rd.DepthOrArraySize = 1;
            rd.MipLevels = 1;
            rd.Format = fmt;
            rd.SampleDesc.Count = 1;
            rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            const auto initial = rtvSlot == kRtvSceneHdr ? SceneReadState() : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &rd,
                                                      initial, nullptr, __uuidof(ID3D12Resource), (void**)&outRes))) {
                return false;
            }
            m_dev->CreateRenderTargetView(outRes, nullptr, RtvCpu(rtvSlot));
            return true;
        };

        if (!makeRt(m_width, m_height, kRtvSceneHdr, m_sceneHdr) ||
            !makeRt(m_halfW, m_halfH,  kRtvBloomA,   m_bloomA) ||
            !makeRt(m_halfW, m_halfH,  kRtvBloomB,   m_bloomB) ||
            !makeRt(m_width, m_height, kRtvPostHdrA, m_postHdrA) ||
            !makeRt(m_width, m_height, kRtvPostHdrB, m_postHdrB) ||
            !makeRt(m_halfW, m_halfH,  kRtvFlareA,   m_flareA) ||
            !makeRt(m_halfW, m_halfH,  kRtvFlareB,   m_flareB) ||
            !makeRt(m_halfW, m_halfH,  kRtvRoad,     m_road, DXGI_FORMAT_R11G11B10_FLOAT)) {
            return fail("Failed to create D3D12 HDR/Post/Bloom/Flare/Road targets");
        }

        // Depth targets (scene SRV-readable R32_TYPELESS, cubemap D32, half-res road D32, shadow 2x1536^2 R32_TYPELESS)
        {
            D3D12_CLEAR_VALUE cv{};
            cv.Format = DXGI_FORMAT_D32_FLOAT;
            cv.DepthStencil.Depth = 1.0f;

            D3D12_RESOURCE_DESC dd{};
            dd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            dd.Width = m_width;
            dd.Height = m_height;
            dd.DepthOrArraySize = 1;
            dd.MipLevels = 1;
            dd.Format = DXGI_FORMAT_R32_TYPELESS;
            dd.SampleDesc.Count = 1;
            dd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &dd,
                                                      D3D12_RESOURCE_STATE_DEPTH_WRITE, &cv,
                                                      __uuidof(ID3D12Resource), (void**)&m_depth))) {
                return fail("Failed to create D3D12 SRV-readable depth buffer");
            }
            D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
            dsvd.Format = DXGI_FORMAT_D32_FLOAT;
            dsvd.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
            m_dev->CreateDepthStencilView(m_depth, &dsvd, DsvCpu(kDsvScene));

            dd.Format = DXGI_FORMAT_D32_FLOAT;
            dd.Width = m_cubeSize;
            dd.Height = m_cubeSize;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &dd,
                                                      D3D12_RESOURCE_STATE_DEPTH_WRITE, &cv,
                                                      __uuidof(ID3D12Resource), (void**)&m_cubeDepth))) {
                return fail("Failed to create D3D12 cubemap depth buffer");
            }
            m_dev->CreateDepthStencilView(m_cubeDepth, nullptr, DsvCpu(kDsvCube));

            dd.Width = m_halfW;
            dd.Height = m_halfH;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &dd,
                                                      D3D12_RESOURCE_STATE_DEPTH_WRITE, &cv,
                                                      __uuidof(ID3D12Resource), (void**)&m_roadDepth))) {
                return fail("Failed to create D3D12 road reflection depth buffer");
            }
            m_dev->CreateDepthStencilView(m_roadDepth, nullptr, DsvCpu(kDsvRoad));

            // 2-cascade directional shadow map array (2 x 1536 x 1536, D32_FLOAT DSVs + R32_FLOAT Texture2DArray SRV)
            D3D12_RESOURCE_DESC smd{};
            smd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            smd.Width = kShadowSize;
            smd.Height = kShadowSize;
            smd.DepthOrArraySize = kShadowCascades;
            smd.MipLevels = 1;
            smd.Format = DXGI_FORMAT_R32_TYPELESS;
            smd.SampleDesc.Count = 1;
            smd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &smd,
                                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cv,
                                                      __uuidof(ID3D12Resource), (void**)&m_shadowMap))) {
                return fail("Failed to create D3D12 shadow map array");
            }
            for (uint32_t c = 0; c < kShadowCascades; ++c) {
                D3D12_DEPTH_STENCIL_VIEW_DESC sdsv{};
                sdsv.Format = DXGI_FORMAT_D32_FLOAT;
                sdsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
                sdsv.Texture2DArray.MipSlice = 0;
                sdsv.Texture2DArray.FirstArraySlice = c;
                sdsv.Texture2DArray.ArraySize = 1;
                m_dev->CreateDepthStencilView(m_shadowMap, &sdsv, DsvCpu(kDsvShadow0 + c));
            }

            // Dynamic 6-face HDR reflection cubemap
            D3D12_RESOURCE_DESC cd{};
            cd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            cd.Width = m_cubeSize;
            cd.Height = m_cubeSize;
            cd.DepthOrArraySize = 6;
            cd.MipLevels = 1;
            cd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            cd.SampleDesc.Count = 1;
            cd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &cd,
                                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&m_envCube))) {
                return fail("Failed to create D3D12 reflection cubemap");
            }
            for (uint32_t f = 0; f < 6; ++f) {
                D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
                rtvd.Format = cd.Format;
                rtvd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
                rtvd.Texture2DArray.MipSlice = 0;
                rtvd.Texture2DArray.FirstArraySlice = f;
                rtvd.Texture2DArray.ArraySize = 1;
                m_dev->CreateRenderTargetView(m_envCube, &rtvd, RtvCpu(kRtvEnvCube0 + f));
            }
            D3D12_SHADER_RESOURCE_VIEW_DESC csrv{};
            csrv.Format = cd.Format;
            csrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
            csrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            csrv.TextureCube.MipLevels = 1;
            m_dev->CreateShaderResourceView(m_envCube, &csrv, SrvCpu(kSrvEnvCube));
        }

        // Static SRVs for shared render targets
        CreateTex2DSrv(m_postHdrA, 0);
        CreateTex2DSrv(m_bloomA,   1);
        CreateTex2DSrv(m_bloomA,   2);
        CreateTex2DSrv(m_sceneHdr, 3);
        CreateTex2DSrv(m_bloomB,   4);
        CreateTex2DSrv(m_sceneHdr, 5);
        CreateTex2DSrv(m_bloomA,   6);
        CreateTex2DSrv(m_bloomA,   7);
        CreateTex2DSrv(m_sceneHdr, 13);
        CreateTex2DSrv(m_depth,    14, DXGI_FORMAT_R32_FLOAT);
        CreateTex2DSrv(m_postHdrA, 15);
        CreateTex2DSrv(m_depth,    16, DXGI_FORMAT_R32_FLOAT);
        CreateTex2DSrv(m_postHdrB, 17);
        CreateTex2DSrv(m_depth,    18, DXGI_FORMAT_R32_FLOAT);
        CreateTex2DSrv(m_flareA,   19);
        CreateTex2DSrv(m_postHdrA, 20);
        CreateTex2DSrv(m_flareB,   21);
        CreateTex2DSrv(m_postHdrA, 22);
        CreateTex2DSrv(m_flareA,   23);
        CreateTex2DSrv(m_bloomA,   24);
        CreateTex2DSrv(m_road,     25, DXGI_FORMAT_R11G11B10_FLOAT);

        D3D12_FEATURE_DATA_D3D12_OPTIONS6 rates{};
        if (cfg.UseRateMap() || cfg.UseBloomRate() || (cfg.vrsDiagnostics && !cfg.compactPair)) {
            if (FAILED(m_dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &rates, sizeof(rates))))
                return fail("vrs_capability_query_failed");
            if (rates.VariableShadingRateTier < D3D12_VARIABLE_SHADING_RATE_TIER_2)
                return fail("vrs_tier2_unsupported");
        }
        if (cfg.UseRateMap() || (cfg.vrsDiagnostics && !cfg.vrsBloom)) {
            // Only the opaque diagnostic PS reads SV_ShadingRate.
            const auto required = cfg.vrsDiagnostics ? D3D_SHADER_MODEL_6_4 : D3D_SHADER_MODEL_6_0;
            D3D12_FEATURE_DATA_SHADER_MODEL sm{required};
            if (FAILED(m_dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))) ||
                sm.HighestShaderModel < required)
                return fail(cfg.vrsDiagnostics ? "vrs_diagnostic_sm64_unavailable" : "vrs_map_sm60_unavailable");
        }
        // Only the opaque diagnostic pair extends the root signature with a pixel UAV.
        if (cfg.vrsDiagnostics && !cfg.vrsBloom) {
            if (!m_observation.Init(m_dev)) return fail("vrs_observation_allocation_failed");
        }
        if (!CreateMainRootSignature(outError)) {
            m_lastError = outError;
            return false;
        }

        // Probe SM 6.9 / SM 6.8 + Native 16-bit FP16 + Wave/Quad Ops
        ProbeShaderModel(cfg.smTarget);

        // Pre-compile ALL Concert, World, Shadow, Post, and Display PSOs upfront
        if (!BuildPsos(outError)) {
            m_lastError = outError;
            return false;
        }

        // Command allocators, list, fence
        for (uint32_t i = 0; i < kFrames; ++i) {
            if (FAILED(m_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                     __uuidof(ID3D12CommandAllocator), (void**)&m_alloc[i]))) {
                return fail("CreateCommandAllocator failed");
            }
        }
        if (FAILED(m_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_alloc[0], nullptr,
                                            __uuidof(ID3D12GraphicsCommandList), (void**)&m_cmd))) {
            return fail("CreateCommandList failed");
        }
        // Leave command list closed outside recording scopes.
        if (FAILED(m_cmd->Close())) return fail("D3D12 initial command list close failed");

        if (FAILED(m_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&m_fence))) {
            return fail("CreateFence failed");
        }
        m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!m_fenceEvent) {
            return fail("CreateEventW(fence) failed");
        }

        // Pre-compile optional SM 6.9 / SM 6.8 Mesh Shader pipeline (m_meshRootSig + m_psoNagiMesh) upfront
        if (!cfg.noModel && cfg.enableMeshShaders && m_smTier != SmTier::Sm50) {
            InitMeshShaderPipeline();
        }

        if (cfg.vrsDiagnostics) {
            D3D12_QUERY_HEAP_DESC desc{};
            desc.Type = D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS;
            desc.Count = kRateCount;
            if (FAILED(m_dev->CreateQueryHeap(&desc, IID_PPV_ARGS(&m_rateStats))))
                return fail("vrs_pipeline_statistics_unavailable");
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_READBACK;
            const auto buffer = MakeBufferDesc(kDiagnosticBytes);
            if (FAILED(m_dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_rateReadback))))
                return fail("vrs_statistics_readback_allocation_failed");
            desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
            desc.Count = 2 * kRateCount;
            UINT64 frequency = 0;
            if (SUCCEEDED(m_queue->GetTimestampFrequency(&frequency)) && frequency &&
                SUCCEEDED(m_dev->CreateQueryHeap(&desc, IID_PPV_ARGS(&m_rateTimers))))
                m_rateTickUs = 1e6 / static_cast<double>(frequency);
        }
        if (cfg.UseBloomRate() && FAILED(m_cmd->QueryInterface(IID_PPV_ARGS(&m_bloomList))))
            return fail("vrs_command_list_unavailable");
        if (cfg.UseRateMap() && !m_rates.Init(m_dev, m_cmd, m_width, m_height,
                rates.ShadingRateImageTileSize, SrvCpu(kVrsUav), m_srvStride, outError)) {
            m_lastError = outError;
            return false;
        }
        if (cfg.vrsDiagnostics && cfg.UseRateMap()) {
            const auto tex = m_rates.image->GetDesc();
            m_dev->GetCopyableFootprints(&tex, 0, 1, 0, &m_mapLayout, nullptr, nullptr, nullptr);
            m_mapStride = AlignUp(size_t(m_mapLayout.Footprint.RowPitch) * m_rates.rows,
                                  D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_READBACK;
            const auto buffer = MakeBufferDesc(m_mapStride * kRateCount);
            if (FAILED(m_dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_mapReadback))))
                return fail("vrs_map_readback_allocation_failed");
        }

        // Persistent CB upload ring (kFrames * kCbStride)
        const D3D12_RESOURCE_DESC cbd = MakeBufferDesc((UINT64)kCbStride * kFrames);
        if (FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &cbd,
                                                  D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                  __uuidof(ID3D12Resource), (void**)&m_cbUpload)) ||
            FAILED(m_cbUpload->Map(0, nullptr, (void**)&m_cbPtr)) || !m_cbPtr) {
            return fail("Failed to create/map D3D12 CB upload heap");
        }

        // Pre-allocate screenshot readback buffer when requested
        if (!cfg.screenshotPath.empty()) {
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
            EnsureReadback(fp);
            if (!m_readback) {
                return fail("Failed to pre-allocate D3D12 screenshot readback buffer");
            }
        }

        if (!CreatePassTimers(outError)) {
            m_lastError = outError;
            return false;
        }

        if (m_crowd && !m_crowdDraws.Initialize(m_dev, m_queue, *m_crowd, m_width, m_height, outError)) {
            m_lastError = outError;
            return false;
        }

        m_initLoadMs = CrowdNowMs() - initStart;
        return true;
    }

    bool LoadScene(const SceneAssets& assets, std::string& outError) override {
        const double loadStart = CrowdNowMs();
        m_lastError.clear();

        auto fail = [&](const std::string& msg) -> bool {
            outError = msg;
            m_lastError = msg;
            return false;
        };

        if (!m_dev || !m_queue || !m_cmd || !m_alloc[0]) {
            return fail("D3D12 device not initialized");
        }

        // Enforce 256 MB per-scene VRAM budget before allocating GPU resources
        const uint64_t geomBytes = EstimateGeometryBytes(assets.geom, assets.studio);
        if (!assets.materials.CheckBudget(geomBytes, outError)) {
            m_lastError = outError;
            return false;
        }

        // Ensure GPU is idle and drain any completed timestamps from the prior scene
        if (!DrainQueue()) return fail(m_lastError);
        if (m_tsHeap) {
            for (uint32_t i = 0; i < kFrames; ++i) CollectPassTimes(i);
        }

        ReleaseSceneResources();

        m_geom = assets.geom;
        m_usesRoadFilter = assets.usesRoadFilter;
        m_usesShadowPass = assets.usesShadowPass;
        m_usesStreetStream = assets.usesStreetStream;

        D3D12_HEAP_PROPERTIES defaultHeap{};
        defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_HEAP_PROPERTIES uploadHeap{};
        uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;

        if (FAILED(m_alloc[0]->Reset()) || FAILED(m_cmd->Reset(m_alloc[0], nullptr))) {
            return fail("Failed to reset D3D12 command list for LoadScene");
        }

        std::vector<ID3D12Resource*> staging;
        auto cleanupAndFail = [&](const std::string& msg) -> bool {
            m_cmd->Close();
            for (ID3D12Resource* r : staging) SafeRel12(r);
            ReleaseSceneResources();
            return fail(msg);
        };

        // 1. Upload static scene geometry (vertices, indices, solidInstances, particleInstances)
        {
            const size_t vbBytes = m_geom.vertices.size() * sizeof(Vertex);
            const size_t ibBytes = m_geom.indices.size() * sizeof(uint32_t);
            const size_t siBytes = m_geom.solidInstances.size() * sizeof(InstanceData);
            const size_t piBytes = m_geom.particleInstances.size() * sizeof(InstanceData);

            const size_t offIb = AlignUp(vbBytes, 16u);
            const size_t offSi = AlignUp(offIb + ibBytes, 16u);
            const size_t offPi = AlignUp(offSi + siBytes, 16u);
            const size_t totalBytes = std::max<size_t>(offPi + piBytes, 256u);

            const D3D12_RESOURCE_DESC bd = MakeBufferDesc((UINT64)totalBytes);
            ID3D12Resource* stageUpload = nullptr;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &bd,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&m_geomBuf)) ||
                FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bd,
                                                      D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&stageUpload))) {
                SafeRel12(stageUpload);
                return cleanupAndFail("Failed to allocate D3D12 scene geometry buffers");
            }
            staging.push_back(stageUpload);

            uint8_t* dst = nullptr;
            if (FAILED(stageUpload->Map(0, nullptr, (void**)&dst)) || !dst) {
                return cleanupAndFail("Failed to map D3D12 scene geometry upload buffer");
            }
            std::memset(dst, 0, totalBytes);
            if (vbBytes > 0) std::memcpy(dst,         m_geom.vertices.data(),          vbBytes);
            if (ibBytes > 0) std::memcpy(dst + offIb, m_geom.indices.data(),           ibBytes);
            if (siBytes > 0) std::memcpy(dst + offSi, m_geom.solidInstances.data(),    siBytes);
            if (piBytes > 0) std::memcpy(dst + offPi, m_geom.particleInstances.data(), piBytes);
            stageUpload->Unmap(0, nullptr);

            m_cmd->CopyResource(m_geomBuf, stageUpload);
            auto bGeom = MakeBarrier(m_geomBuf, D3D12_RESOURCE_STATE_COPY_DEST,
                                     D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER);
            m_cmd->ResourceBarrier(1, &bGeom);

            const D3D12_GPU_VIRTUAL_ADDRESS baseGpu = m_geomBuf->GetGPUVirtualAddress();
            m_vbv.BufferLocation = baseGpu;
            m_vbv.SizeInBytes = (UINT)vbBytes;
            m_vbv.StrideInBytes = sizeof(Vertex);

            m_ibv.BufferLocation = baseGpu + offIb;
            m_ibv.SizeInBytes = (UINT)ibBytes;
            m_ibv.Format = DXGI_FORMAT_R32_UINT;

            m_staticSolidInstVbv.BufferLocation = baseGpu + offSi;
            m_staticSolidInstVbv.SizeInBytes = (UINT)siBytes;
            m_staticSolidInstVbv.StrideInBytes = sizeof(InstanceData);

            m_partInstVbv.BufferLocation = baseGpu + offPi;
            m_partInstVbv.SizeInBytes = (UINT)piBytes;
            m_partInstVbv.StrideInBytes = sizeof(InstanceData);

            // Dynamic per-frame solid instance upload ring for World / Street scenes
            if ((m_usesStreetStream || m_geom.streetWorld) && siBytes > 0) {
                m_solidInstCap = m_geom.solidInstances.size();
                m_solidInstStride = AlignUp(siBytes, 256u);
                const D3D12_RESOURCE_DESC sid = MakeBufferDesc((UINT64)m_solidInstStride * kFrames);
                if (FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &sid,
                                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                          __uuidof(ID3D12Resource), (void**)&m_solidInstUpload)) ||
                    FAILED(m_solidInstUpload->Map(0, nullptr, (void**)&m_solidInstPtr)) || !m_solidInstPtr) {
                    return cleanupAndFail("Failed to create/map D3D12 dynamic solid instance buffer");
                }
                for (uint32_t f = 0; f < kFrames; ++f) {
                    std::memcpy(m_solidInstPtr + (size_t)f * m_solidInstStride, m_geom.solidInstances.data(), siBytes);
                }
            }
        }

        // 2. StreetStream scrolling surface texture (256 x 5130) + per-frame upload staging
        if (m_usesStreetStream) {
            D3D12_RESOURCE_DESC surf{};
            surf.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            surf.Width = StreetTile::width;
            surf.Height = StreetTile::slots * StreetTile::rows;
            surf.DepthOrArraySize = 1;
            surf.MipLevels = 1;
            surf.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            surf.SampleDesc.Count = 1;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &surf,
                                                      kStreetRead, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&m_streetTex))) {
                return cleanupAndFail("Failed to create D3D12 StreetStream texture");
            }
            const D3D12_RESOURCE_DESC sbd = MakeBufferDesc((UINT64)StreetStream::Batch::capacity * kFrames);
            if (FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &sbd,
                                                      D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&m_streetStageUpload)) ||
                FAILED(m_streetStageUpload->Map(0, nullptr, (void**)&m_streetStagePtr)) || !m_streetStagePtr) {
                return cleanupAndFail("Failed to create/map D3D12 StreetStream staging buffer");
            }
        }

        // 3. Per-frame MotionPair upload buffer (t4, kFrames * 256 * 352 B)
        {
            const D3D12_RESOURCE_DESC mbd = MakeBufferDesc((UINT64)kMotionSlotBytes * kFrames);
            if (FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &mbd,
                                                      D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&m_motionBuf)) ||
                FAILED(m_motionBuf->Map(0, nullptr, (void**)&m_motionPtr)) || !m_motionPtr) {
                return cleanupAndFail("Failed to create/map D3D12 gMotion upload buffer");
            }
            std::memset(m_motionPtr, 0, kMotionSlotBytes * kFrames);
            for (uint32_t f = 0; f < kFrames; ++f) {
                CreateStructBufferSrv(m_motionBuf, kSrvMotion0 + f,
                                      (UINT64)f * kMaxMotionVehicles,
                                      kMaxMotionVehicles,
                                      sizeof(nagi::vehicle::MotionPair));
            }
        }

        // 4. Optional Nagi Studio character mesh, atlas, and SM 6.9/6.8 meshlet buffers
        const StudioModel* studio = assets.studio;
        if (studio && studio->loaded && !studio->vertices.empty() && !studio->indices.empty() && studio->atlasSize > 0) {
            const size_t nagiVbBytes = studio->vertices.size() * sizeof(NagiVertex);
            const size_t nagiIbBytes = studio->indices.size() * sizeof(uint32_t);
            const D3D12_RESOURCE_DESC nbd = MakeBufferDesc((UINT64)(nagiVbBytes + nagiIbBytes));
            ID3D12Resource* nagiGeomStage = nullptr;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &nbd,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&m_nagiGeomBuf)) ||
                FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &nbd,
                                                      D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&nagiGeomStage))) {
                SafeRel12(nagiGeomStage);
                return cleanupAndFail("Failed to allocate D3D12 Nagi Studio geometry buffers");
            }
            staging.push_back(nagiGeomStage);

            uint8_t* nDst = nullptr;
            if (FAILED(nagiGeomStage->Map(0, nullptr, (void**)&nDst)) || !nDst) {
                return cleanupAndFail("Failed to map D3D12 Nagi Studio geometry upload buffer");
            }
            std::memcpy(nDst, studio->vertices.data(), nagiVbBytes);
            std::memcpy(nDst + nagiVbBytes, studio->indices.data(), nagiIbBytes);
            nagiGeomStage->Unmap(0, nullptr);

            m_cmd->CopyResource(m_nagiGeomBuf, nagiGeomStage);
            auto bNagiGeom = MakeBarrier(m_nagiGeomBuf, D3D12_RESOURCE_STATE_COPY_DEST,
                                         D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER);
            m_cmd->ResourceBarrier(1, &bNagiGeom);

            D3D12_RESOURCE_DESC td{};
            td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            td.Width = studio->atlasSize;
            td.Height = studio->atlasSize;
            td.DepthOrArraySize = 1;
            td.MipLevels = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &td,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&m_nagiAtlas))) {
                return cleanupAndFail("Failed to create D3D12 Nagi Studio atlas texture");
            }

            D3D12_PLACED_SUBRESOURCE_FOOTPRINT atlasFp{};
            UINT numRows = 0;
            UINT64 rowSizeInBytes = 0;
            UINT64 atlasTotalBytes = 0;
            m_dev->GetCopyableFootprints(&td, 0, 1, 0, &atlasFp, &numRows, &rowSizeInBytes, &atlasTotalBytes);

            const D3D12_RESOURCE_DESC tad = MakeBufferDesc(atlasTotalBytes);
            ID3D12Resource* nagiAtlasStage = nullptr;
            if (FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &tad,
                                                      D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&nagiAtlasStage))) {
                return cleanupAndFail("Failed to allocate D3D12 Nagi Studio atlas upload buffer");
            }
            staging.push_back(nagiAtlasStage);

            uint8_t* texDst = nullptr;
            if (FAILED(nagiAtlasStage->Map(0, nullptr, (void**)&texDst)) || !texDst) {
                return cleanupAndFail("Failed to map D3D12 Nagi Studio atlas upload buffer");
            }
            const size_t srcRowBytes = (size_t)studio->atlasSize * 4u;
            const size_t copyRowBytes = std::min<size_t>((size_t)rowSizeInBytes, srcRowBytes);
            const UINT copyRows = std::min<UINT>(numRows, studio->atlasSize);
            for (UINT row = 0; row < copyRows; ++row) {
                std::memcpy(texDst + atlasFp.Offset + (size_t)row * atlasFp.Footprint.RowPitch,
                            studio->atlasRgba.data() + (size_t)row * srcRowBytes,
                            copyRowBytes);
            }
            nagiAtlasStage->Unmap(0, nullptr);

            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource = m_nagiAtlas;
            dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = 0;

            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource = nagiAtlasStage;
            srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            srcLoc.PlacedFootprint = atlasFp;

            m_cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
            auto bAtlas = MakeBarrier(m_nagiAtlas, D3D12_RESOURCE_STATE_COPY_DEST, kStreetRead);
            m_cmd->ResourceBarrier(1, &bAtlas);

            const D3D12_GPU_VIRTUAL_ADDRESS nagiBaseGpu = m_nagiGeomBuf->GetGPUVirtualAddress();
            m_nagiVbv.BufferLocation = nagiBaseGpu;
            m_nagiVbv.SizeInBytes = (UINT)nagiVbBytes;
            m_nagiVbv.StrideInBytes = sizeof(NagiVertex);

            m_nagiIbv.BufferLocation = nagiBaseGpu + nagiVbBytes;
            m_nagiIbv.SizeInBytes = (UINT)nagiIbBytes;
            m_nagiIbv.Format = DXGI_FORMAT_R32_UINT;

            m_nagiIndexCount = (uint32_t)studio->indices.size();
            m_studioLoaded = true;

            // Upload meshlet structured buffers if mesh shader pipeline is active
            if (m_meshPipelineReady && !studio->meshlets.empty() &&
                !studio->meshletVerts.empty() && !studio->meshletPrims.empty()) {
                const size_t vertsBytes    = studio->vertices.size() * sizeof(NagiVertex);
                const size_t offMeshlets   = AlignUp(vertsBytes, 256u);
                const size_t meshletsBytes = studio->meshlets.size() * sizeof(StudioMeshlet);
                const size_t offMVerts     = AlignUp(offMeshlets + meshletsBytes, 256u);
                const size_t mVertsBytes   = studio->meshletVerts.size() * sizeof(uint32_t);
                const size_t offMPrims     = AlignUp(offMVerts + mVertsBytes, 256u);
                const size_t mPrimsBytes   = studio->meshletPrims.size() * sizeof(uint32_t);
                const size_t totalMeshBytes = offMPrims + mPrimsBytes;

                const D3D12_RESOURCE_DESC mlbd = MakeBufferDesc((UINT64)totalMeshBytes);
                ID3D12Resource* meshletStage = nullptr;
                if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &mlbd,
                                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                          __uuidof(ID3D12Resource), (void**)&m_meshletBuf)) ||
                    FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &mlbd,
                                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                          __uuidof(ID3D12Resource), (void**)&meshletStage))) {
                    SafeRel12(meshletStage);
                    return cleanupAndFail("Failed to allocate D3D12 Nagi meshlet buffers");
                }
                staging.push_back(meshletStage);

                uint8_t* mDst = nullptr;
                if (FAILED(meshletStage->Map(0, nullptr, (void**)&mDst)) || !mDst) {
                    return cleanupAndFail("Failed to map D3D12 Nagi meshlet upload buffer");
                }
                std::memset(mDst, 0, totalMeshBytes);
                std::memcpy(mDst,               studio->vertices.data(),     vertsBytes);
                std::memcpy(mDst + offMeshlets, studio->meshlets.data(),     meshletsBytes);
                std::memcpy(mDst + offMVerts,   studio->meshletVerts.data(), mVertsBytes);
                std::memcpy(mDst + offMPrims,   studio->meshletPrims.data(), mPrimsBytes);
                meshletStage->Unmap(0, nullptr);

                m_cmd->CopyResource(m_meshletBuf, meshletStage);
                auto bMesh = MakeBarrier(m_meshletBuf, D3D12_RESOURCE_STATE_COPY_DEST,
                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmd->ResourceBarrier(1, &bMesh);

                CreateStructBufferSrv(m_meshletBuf, kSrvMeshletBase + 0, 0u,
                                      (UINT)studio->vertices.size(), sizeof(NagiVertex));
                CreateStructBufferSrv(m_meshletBuf, kSrvMeshletBase + 1, (UINT64)(offMeshlets / sizeof(StudioMeshlet)),
                                      (UINT)studio->meshlets.size(), sizeof(StudioMeshlet));
                CreateStructBufferSrv(m_meshletBuf, kSrvMeshletBase + 2, (UINT64)(offMVerts / sizeof(uint32_t)),
                                      (UINT)studio->meshletVerts.size(), sizeof(uint32_t));
                CreateStructBufferSrv(m_meshletBuf, kSrvMeshletBase + 3, (UINT64)(offMPrims / sizeof(uint32_t)),
                                      (UINT)studio->meshletPrims.size(), sizeof(uint32_t));

                m_meshletGroups = (uint32_t)((studio->meshlets.size() + 31u) / 32u);
                m_meshletDataLoaded = true;
            }
        }

        // 5. Upload MaterialBank resources (t5..t14: every slot always bound to a valid non-null SRV)
        {
            const MaterialBank& mb = assets.materials;

            // t5 / shadow dummy (1x1 R32_FLOAT = 1.0f)
            const TextureImage fallbackShadow = MakeSolidTexture2DFloat32(1u, 1u, 1.0f);
            const TextureImage& shadowImg = mb.defaultShadowMap.Valid() ? mb.defaultShadowMap : fallbackShadow;
            if (!UploadTextureImage(shadowImg, m_defaultShadowTex, staging, outError)) {
                return cleanupAndFail("gShadowMap default upload: " + outError);
            }
            CreateTex2DArraySrv(m_defaultShadowTex, kSrvShadowDummy,
                                (DXGI_FORMAT)shadowImg.dxgiFormat, shadowImg.mipLevels, 1u);
            if (m_usesShadowPass && m_shadowMap) {
                CreateTex2DArraySrv(m_shadowMap, kSrvShadowMap,
                                    DXGI_FORMAT_R32_FLOAT, 1u, kShadowCascades);
            } else {
                CreateTex2DArraySrv(m_defaultShadowTex, kSrvShadowMap,
                                    (DXGI_FORMAT)shadowImg.dxgiFormat, shadowImg.mipLevels, 1u);
            }

            // t6 gMatBase, t7 gMatNormal, t8 gMatRough, t9 gRoomWindows (Texture2DArray)
            const TextureImage fallbackBase  = MakeSolidTexture2D(1u, 1u, 1u, DxgiFmt::R8G8B8A8UnormSrgb, 128u, 128u, 128u, 255u);
            const TextureImage fallbackNorm  = MakeSolidTexture2D(1u, 1u, 1u, DxgiFmt::R8G8B8A8Unorm,     128u, 128u, 255u, 255u);
            const TextureImage fallbackRough = MakeSolidTexture2D(1u, 1u, 1u, DxgiFmt::R8G8B8A8Unorm,     200u, 200u, 200u, 255u);
            const TextureImage fallbackWin   = MakeSolidTexture2D(1u, 1u, 1u, DxgiFmt::R8G8B8A8UnormSrgb,  24u,  28u,  36u, 255u);

            if (!UploadTextureArrayBank(mb.matBase, fallbackBase, kSrvMatBase, m_matBaseTex, staging, outError)) {
                return cleanupAndFail("gMatBase upload: " + outError);
            }
            if (!UploadTextureArrayBank(mb.matNormal, fallbackNorm, kSrvMatNormal, m_matNormalTex, staging, outError)) {
                return cleanupAndFail("gMatNormal upload: " + outError);
            }
            if (!UploadTextureArrayBank(mb.matRough, fallbackRough, kSrvMatRough, m_matRoughTex, staging, outError)) {
                return cleanupAndFail("gMatRough upload: " + outError);
            }
            if (!UploadTextureArrayBank(mb.roomWindows, fallbackWin, kSrvMatRoomWin, m_roomWindowsTex, staging, outError)) {
                return cleanupAndFail("gRoomWindows upload: " + outError);
            }

            // t10 gSky (TextureCube)
            MaterialBank fallbackBank;
            const TextureImage* skyPtr = &mb.skyCube;
            if (!skyPtr->Valid() || !skyPtr->isCubemap || skyPtr->arraySize != 6u) {
                fallbackBank.InitializeSkyCubemap(1u);
                skyPtr = &fallbackBank.skyCube;
            }
            if (!UploadTextureImage(*skyPtr, m_skyTex, staging, outError)) {
                return cleanupAndFail("gSky upload: " + outError);
            }
            {
                D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
                sd.Format = (DXGI_FORMAT)skyPtr->dxgiFormat;
                sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
                sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                sd.TextureCube.MostDetailedMip = 0;
                sd.TextureCube.MipLevels = skyPtr->mipLevels;
                m_dev->CreateShaderResourceView(m_skyTex, &sd, SrvCpu(kSrvMatSky));
            }

            // t11 gDepthAo (Texture2D<float>, R32_FLOAT)
            const TextureImage fallbackAo = MakeSolidTexture2DFloat32(1u, 1u, 1.0f);
            const TextureImage& aoImg = mb.defaultDepthAo.Valid() ? mb.defaultDepthAo : fallbackAo;
            if (!UploadTextureImage(aoImg, m_depthAoTex, staging, outError)) {
                return cleanupAndFail("gDepthAo upload: " + outError);
            }
            CreateTex2DSrv(m_depthAoTex, kSrvMatDepthAo, (DXGI_FORMAT)aoImg.dxgiFormat, aoImg.mipLevels);

            // t12 gScreenRefl (Texture2D<float4>, RGBA16F; kept in kStreetRead so it also serves as safe VS+PS dummy)
            const TextureImage fallbackRefl = MakeSolidTexture2DFloat16x4(1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);
            const TextureImage& reflImg = mb.defaultScreenRefl.Valid() ? mb.defaultScreenRefl : fallbackRefl;
            if (!UploadTextureImage(reflImg, m_screenReflTex, staging, outError, kStreetRead)) {
                return cleanupAndFail("gScreenRefl upload: " + outError);
            }
            CreateTex2DSrv(m_screenReflTex, kSrvMatScreenRefl, (DXGI_FORMAT)reflImg.dxgiFormat, reflImg.mipLevels);

            // Bind Pair 3 (slots 6..7) and Pair 9 (slots 24..25) with valid VS+PS-safe non-null SRVs
            if (m_studioLoaded && m_nagiAtlas) {
                CreateTex2DSrv(m_nagiAtlas, kSrvScenePair + 0, DXGI_FORMAT_R8G8B8A8_UNORM);
            } else if (m_usesStreetStream && m_streetTex) {
                CreateTex2DSrv(m_streetTex, kSrvScenePair + 0, DXGI_FORMAT_R8G8B8A8_UNORM);
            } else {
                CreateTex2DSrv(m_screenReflTex, kSrvScenePair + 0, (DXGI_FORMAT)reflImg.dxgiFormat, reflImg.mipLevels);
            }
            CreateTex2DSrv(m_screenReflTex, kSrvScenePair + 1, (DXGI_FORMAT)reflImg.dxgiFormat, reflImg.mipLevels);

            if (m_usesStreetStream && m_streetTex) {
                CreateTex2DSrv(m_streetTex, kSrvRoadPair + 0, DXGI_FORMAT_R8G8B8A8_UNORM);
            } else {
                CreateTex2DSrv(m_screenReflTex, kSrvRoadPair + 0, (DXGI_FORMAT)reflImg.dxgiFormat, reflImg.mipLevels);
            }
            CreateTex2DSrv(m_road, kSrvRoadPair + 1, DXGI_FORMAT_R11G11B10_FLOAT);

            const auto& foliage = mb.foliageAtlas;
            if (!UploadTextureImage(foliage, m_foliageTex, staging, outError, kStreetRead))
                return cleanupAndFail("gFoliageAtlas upload: " + outError);
            CreateTex2DSrv(m_foliageTex, kSrvMatFoliage, (DXGI_FORMAT)foliage.dxgiFormat, foliage.mipLevels);

            // t13 gMaterialInfo (StructuredBuffer<float4>, stride 16)
            std::vector<MaterialInfoEntry> infoData = mb.materialInfo;
            if (infoData.empty()) {
                infoData.push_back(MaterialInfoEntry{ 1.0f, 1.0f, 0.0f, 0.0f });
            }
            const size_t infoBytes = infoData.size() * sizeof(MaterialInfoEntry);
            const D3D12_RESOURCE_DESC ibd = MakeBufferDesc((UINT64)infoBytes);
            ID3D12Resource* infoStage = nullptr;
            if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &ibd,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&m_materialInfoBuf)) ||
                FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &ibd,
                                                      D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&infoStage))) {
                SafeRel12(infoStage);
                return cleanupAndFail("Failed to allocate D3D12 gMaterialInfo buffer");
            }
            staging.push_back(infoStage);

            uint8_t* iDst = nullptr;
            if (FAILED(infoStage->Map(0, nullptr, (void**)&iDst)) || !iDst) {
                return cleanupAndFail("Failed to map D3D12 gMaterialInfo upload buffer");
            }
            std::memcpy(iDst, infoData.data(), infoBytes);
            infoStage->Unmap(0, nullptr);

            m_cmd->CopyResource(m_materialInfoBuf, infoStage);
            auto bInfo = MakeBarrier(m_materialInfoBuf, D3D12_RESOURCE_STATE_COPY_DEST,
                                     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmd->ResourceBarrier(1, &bInfo);

            CreateStructBufferSrv(m_materialInfoBuf, kSrvMatInfo, 0u,
                                  (UINT)infoData.size(), sizeof(MaterialInfoEntry));
        }

        if (FAILED(m_cmd->Close())) {
            for (ID3D12Resource* r : staging) SafeRel12(r);
            ReleaseSceneResources();
            return fail("Failed to close D3D12 LoadScene command list");
        }
        ID3D12CommandList* lists[] = { m_cmd };
        m_queue->ExecuteCommandLists(1, lists);
        const DrainOutcome uploadOutcome = DrainQueueOutcome();
        ReleaseOrRetainD3D12Resources(uploadOutcome, staging, m_retainedOnFailedDrain);
        if (uploadOutcome != DrainOutcome::Idle) return fail(m_lastError);

        m_cubeReady = false;
        m_passFrame = 0;
        m_sceneLoaded = true;
        m_lastSwitchUploadMs = CrowdNowMs() - loadStart;
        return true;
    }

    bool WarmupProbeFrame(const FrameInput& input, const StreetStream::Batch& batch) override {
        m_lastError.clear();
        m_tsSuppress = true;
        m_cubeReady = false;

        const bool ok = RenderFrame(input, batch, 0u, false, std::string());
        const bool idle = DrainQueue();

        m_tsSuppress = false;
        m_passFrame = 0;
        m_cubeReady = false;
        return ok && idle;
    }

    bool RenderFrame(const FrameInput& input, const StreetStream::Batch& batch,
                     uint32_t frameIdx, bool captureBmp, const std::string& bmpPath) override {
        (void)frameIdx;
        m_lastError.clear();

        const double frameStart = CrowdNowMs();
        const uint32_t fi = m_frameCursor % kFrames;
        const uint32_t bbIdx = m_swap ? m_swap->GetCurrentBackBufferIndex() : (m_offscreenIdx % kSwapBuffers);
        if (bbIdx >= kSwapBuffers) {
            m_lastError = "D3D12 backbuffer index out of range";
            return false;
        }
        const uint64_t waitVal = std::max(m_frameFenceVal[fi], m_backFenceVal[bbIdx]);
        if (waitVal && !WaitForFence(waitVal)) return false;

        m_times = {};
        m_times.waitMs = CrowdNowMs() - frameStart;

        CollectPassTimes(fi);

        const FrameCB& frameCb = input.cb;
        const HudCB& hudCb = input.hud;
        const uint32_t drawCount = std::min(input.boneSetCount, kMaxNagiDraws);

        FrameCB cubeFaces[6];
        BuildCubemapFaceConstants(frameCb, m_cubeSize, cubeFaces);

        uint8_t* slotPtr = m_cbPtr + (size_t)fi * kCbStride;
        std::memcpy(slotPtr, &frameCb, sizeof(FrameCB));
        std::memcpy(slotPtr + sizeof(FrameCB), cubeFaces, 6 * sizeof(FrameCB));
        std::memcpy(slotPtr + 7 * sizeof(FrameCB), &hudCb, sizeof(HudCB));
        if (drawCount > 0) {
            std::memcpy(slotPtr + 7 * sizeof(FrameCB) + sizeof(HudCB), input.bones, (size_t)drawCount * sizeof(BoneCB));
        }

        const D3D12_GPU_VIRTUAL_ADDRESS frameCbGpu  = m_cbUpload->GetGPUVirtualAddress() + (UINT64)fi * kCbStride;
        const D3D12_GPU_VIRTUAL_ADDRESS hudCbGpu    = frameCbGpu + 7 * sizeof(FrameCB);
        const D3D12_GPU_VIRTUAL_ADDRESS boneBaseGpu = hudCbGpu + sizeof(HudCB);

        // Upload per-frame vehicle MotionPairs into slot fi of m_motionBuf (t4)
        if (m_motionPtr && input.motionPairs && !input.motionPairs->empty()) {
            const size_t n = std::min<size_t>(input.motionPairs->size(), kMaxMotionVehicles);
            std::memcpy(m_motionPtr + (size_t)fi * kMotionSlotBytes,
                        input.motionPairs->data(),
                        n * sizeof(nagi::vehicle::MotionPair));
        }

        // Solid instances: Concert stays statically in m_geomBuf; Street/World uses dynamic upload slot when provided
        const bool isWorld = input.isStreetWorld;
        const bool roadFilter = isWorld && m_usesRoadFilter;
        D3D12_VERTEX_BUFFER_VIEW solidInstVbv = m_staticSolidInstVbv;
        if (isWorld && input.solidInstancesOverride && !input.solidInstancesOverride->empty() &&
            m_solidInstPtr && m_solidInstCap > 0) {
            const size_t n = std::min(input.solidInstancesOverride->size(), m_solidInstCap);
            std::memcpy(m_solidInstPtr + (size_t)fi * m_solidInstStride,
                        input.solidInstancesOverride->data(),
                        n * sizeof(InstanceData));
            solidInstVbv.BufferLocation = m_solidInstUpload->GetGPUVirtualAddress() + (UINT64)fi * m_solidInstStride;
            solidInstVbv.SizeInBytes = (UINT)(n * sizeof(InstanceData));
            solidInstVbv.StrideInBytes = sizeof(InstanceData);
        }

        // Select scene PSO family (Concert and World Mirror PSOs are completely separate!)
        ID3D12PipelineState* psoSky        = isWorld ? m_psoWorldSky        : m_psoSky;
        ID3D12PipelineState* psoFloor      = isWorld ? m_psoWorldFloor      : m_psoFloor;
        ID3D12PipelineState* psoScene      = isWorld ? m_psoWorldScene      : m_psoScene;
        ID3D12PipelineState* psoMirror     = isWorld ? (roadFilter ? m_psoWorldMirrorRoad : m_psoWorldMirrorHdr)
                                                     : m_psoSceneMirror;
        ID3D12PipelineState* psoGlassBack  = isWorld ? m_psoWorldGlassBack  : m_psoGlassBack;
        ID3D12PipelineState* psoGlassFront = isWorld ? m_psoWorldGlassFront : m_psoGlassFront;
        ID3D12PipelineState* psoVolumetric = isWorld ? m_psoWorldVolumetric : m_psoVolumetric;
        ID3D12PipelineState* psoParticles  = isWorld ? m_psoWorldParticles  : m_psoParticles;

        const double recordStart = CrowdNowMs();
        if (FAILED(m_alloc[fi]->Reset()) || FAILED(m_cmd->Reset(m_alloc[fi], nullptr))) {
            m_lastError = "D3D12 frame command list reset failed";
            return false;
        }

        ID3D12DescriptorHeap* heaps[] = { m_srvHeap };
        m_cmd->SetDescriptorHeaps(1, heaps);
        m_cmd->SetGraphicsRootSignature(m_rootSig);
        m_cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        // Bind invariant World tables once per frame; Concert only binds b0 + t2 (+ t0 once for VS/PS Nagi fallback)
        // and b1 once at Pass 3 Composite, cutting Concert root-binding calls from 105 down to ~26/frame.
        auto bindWorldInvariants = [&](uint32_t shadowSlot) {
            m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvScenePair));
            m_cmd->SetGraphicsRootDescriptorTable(6, SrvGpu(kSrvMotion0 + fi));
            m_cmd->SetGraphicsRootDescriptorTable(7, SrvGpu(shadowSlot));
            m_cmd->SetGraphicsRootDescriptorTable(8, SrvGpu(kSrvMatTable));
        };
        auto bindViewCbAndCube = [&](D3D12_GPU_VIRTUAL_ADDRESS cbGpu, uint32_t envCubeSlot) {
            m_cmd->SetGraphicsRootConstantBufferView(0, cbGpu);
            m_cmd->SetGraphicsRootDescriptorTable(4, SrvGpu(envCubeSlot));
        };

        auto uploadStreetBatch = [&]() {
            if (!isWorld || !m_usesStreetStream || batch.count == 0 || !m_streetTex || !m_streetStagePtr) return;
            const size_t baseOff = (size_t)fi * StreetStream::Batch::capacity;
            batch.Stage(m_streetStagePtr + baseOff);
            auto bCopy = MakeBarrier(m_streetTex, kStreetRead, D3D12_RESOURCE_STATE_COPY_DEST);
            m_cmd->ResourceBarrier(1, &bCopy);
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource = m_streetTex;
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION src{};
            src.pResource = m_streetStageUpload;
            src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            src.PlacedFootprint.Footprint = {
                DXGI_FORMAT_R8G8B8A8_UNORM, StreetTile::width, StreetTile::rows, 1, StreetTile::pitch
            };
            for (unsigned j = 0; j < batch.count; ++j) {
                src.PlacedFootprint.Offset = (UINT64)(baseOff + (size_t)j * StreetTile::bytes);
                m_cmd->CopyTextureRegion(&dst, 0, batch.tiles[j]->top(), 0, &src, nullptr);
            }
            auto bRead = MakeBarrier(m_streetTex, D3D12_RESOURCE_STATE_COPY_DEST, kStreetRead);
            m_cmd->ResourceBarrier(1, &bRead);
        };

        Stamp(fi, 0u); // start of the frame

        const bool drawNagi = (!isWorld && m_studioLoaded && drawCount >= 2);
        const bool useMeshNagi = (drawNagi && m_meshPipelineReady && m_meshletDataLoaded && m_cmd6 && m_psoNagiMesh);
        const uint32_t half = drawCount / 2;
        const D3D12_RECT scEmpty{ 0, 0, 0, 0 };
        D3D12_VERTEX_BUFFER_VIEW vbvs[2] = { m_vbv, solidInstVbv };

        if (isWorld) {
            bindWorldInvariants((m_usesShadowPass && m_shadowMap && m_psoShadow) ? kSrvShadowDummy : kSrvShadowMap);
        } else if (drawNagi && !useMeshNagi) {
            m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvScenePair));
        }

        // ---- Pass S: Directional Shadow Map (World scenes with usesShadowPass; 0 us on Concert & S1) ----
        if (isWorld && m_usesShadowPass && m_shadowMap && m_psoShadow) {
            uploadStreetBatch();
            auto bShW = MakeBarrier(m_shadowMap, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            m_cmd->ResourceBarrier(1, &bShW);

            D3D12_CPU_DESCRIPTOR_HANDLE dsvSh0 = DsvCpu(kDsvShadow0);
            D3D12_CPU_DESCRIPTOR_HANDLE dsvSh1 = DsvCpu(kDsvShadow1);
            m_cmd->ClearDepthStencilView(dsvSh0, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
            m_cmd->ClearDepthStencilView(dsvSh1, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

            D3D12_VIEWPORT vpSh{ 0.0f, 0.0f, (float)kShadowSize, (float)kShadowSize, 0.0f, 1.0f };
            D3D12_RECT     scSh{ 0, 0, (LONG)kShadowSize, (LONG)kShadowSize };
            m_cmd->RSSetViewports(1, &vpSh);
            m_cmd->RSSetScissorRects(1, &scSh);
            m_cmd->OMSetRenderTargets(0, nullptr, FALSE, &dsvSh0);

            bindViewCbAndCube(frameCbGpu, kSrvMatSky);
            m_cmd->SetPipelineState(m_psoShadow);
            m_cmd->IASetVertexBuffers(0, 2, vbvs);
            m_cmd->IASetIndexBuffer(&m_ibv);
            for (const auto& sl : m_geom.solidSlices) {
                m_cmd->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
            }

            auto bShR = MakeBarrier(m_shadowMap, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmd->ResourceBarrier(1, &bShR);
            m_cmd->SetGraphicsRootDescriptorTable(7, SrvGpu(kSrvShadowMap));
            Stamp(fi, GpuPass::Shadow);
        } else {
            // Concert and S1: adjacent start==end shadow stamp (0 us), then StreetStream upload inside Cubemap slot
            Stamp(fi, GpuPass::Shadow);
            uploadStreetBatch();
        }

        // ---- Pass C: Dynamic Reflection Cubemap ----
        // Concert: all 6 faces/frame (except frozen crowd segment).
        // Street/World: DriveCubeRange (all 6 faces on first render, then 2 opposite faces/frame).
        const CubeRange faces = isWorld
            ? DriveCubeRange(frameCb, m_cubeReady, m_crowd != nullptr)
            : ((!m_crowd || !m_cubeReady) ? CubeRange{ 0u, 6u } : CubeRange{ 0u, 0u });

        if (faces.end > faces.first) {
            m_cubeReady = true;
            auto bCubeToRt = MakeBarrier(m_envCube, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmd->ResourceBarrier(1, &bCubeToRt);

            D3D12_VIEWPORT vpCube{ 0.0f, 0.0f, (float)m_cubeSize, (float)m_cubeSize, 0.0f, 1.0f };
            D3D12_RECT     scCube{ 0, 0, (LONG)m_cubeSize, (LONG)m_cubeSize };
            D3D12_CPU_DESCRIPTOR_HANDLE dsvCube = DsvCpu(kDsvCube);
            m_cmd->RSSetViewports(1, &vpCube);
            m_cmd->RSSetScissorRects(1, &scCube);
            m_cmd->SetGraphicsRootDescriptorTable(4, SrvGpu(kSrvMatSky));

            for (uint32_t f = faces.first; f < faces.end; ++f) {
                const D3D12_GPU_VIRTUAL_ADDRESS faceCbGpu = frameCbGpu + (UINT64)(1u + f) * sizeof(FrameCB);
                const D3D12_CPU_DESCRIPTOR_HANDLE rtvFace = RtvCpu(kRtvEnvCube0 + f);

                m_cmd->SetGraphicsRootConstantBufferView(0, faceCbGpu);

                m_cmd->ClearDepthStencilView(dsvCube, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
                m_cmd->OMSetRenderTargets(1, &rtvFace, FALSE, nullptr);
                m_cmd->SetPipelineState(psoSky);
                m_cmd->DrawInstanced(3, 1, 0, 0);

                // Floor + Opaque props
                m_cmd->OMSetRenderTargets(1, &rtvFace, FALSE, &dsvCube);
                vbvs[1] = solidInstVbv;
                m_cmd->IASetVertexBuffers(0, 2, vbvs);
                m_cmd->IASetIndexBuffer(&m_ibv);
                if (m_geom.floorSlice.indexCount > 0 && m_geom.floorSlice.instanceCount > 0) {
                    const auto& fl = m_geom.floorSlice;
                    m_cmd->SetPipelineState(psoFloor);
                    m_cmd->DrawIndexedInstanced(fl.indexCount, fl.instanceCount, fl.indexOffset, fl.vertexOffset, fl.instanceOffset);
                }
                m_cmd->SetPipelineState(psoScene);
                for (const auto& sl : m_geom.solidSlices) {
                    m_cmd->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }

                // Live-skinned Nagi Studio dancers (Concert only)
                if (drawNagi) {
                    if (m_cfg.geomOnly) m_cmd->RSSetScissorRects(1, &scEmpty);
                    if (useMeshNagi) {
                        m_cmd->SetGraphicsRootSignature(m_meshRootSig);
                        m_cmd->SetPipelineState(m_psoNagiMesh);
                        m_cmd->SetGraphicsRootConstantBufferView(0, faceCbGpu);
                        m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvScenePair));
                        m_cmd->SetGraphicsRootDescriptorTable(3, SrvGpu(kSrvMeshletBase));
                        for (uint32_t i = half; i < drawCount; ++i) {
                            m_cmd->SetGraphicsRootConstantBufferView(1, boneBaseGpu + (UINT64)i * sizeof(BoneCB));
                            m_cmd6->DispatchMesh(m_meshletGroups, 1, 1);
                        }
                        m_cmd->SetGraphicsRootSignature(m_rootSig);
                        bindViewCbAndCube(faceCbGpu, kSrvMatSky);
                    } else {
                        m_cmd->SetPipelineState(m_psoNagi);
                        m_cmd->IASetVertexBuffers(0, 1, &m_nagiVbv);
                        m_cmd->IASetIndexBuffer(&m_nagiIbv);
                        for (uint32_t i = half; i < drawCount; ++i) {
                            m_cmd->SetGraphicsRootConstantBufferView(3, boneBaseGpu + (UINT64)i * sizeof(BoneCB));
                            m_cmd->DrawIndexedInstanced(m_nagiIndexCount, 1, 0, 0, 0);
                        }
                    }
                    if (m_cfg.geomOnly) m_cmd->RSSetScissorRects(1, &scCube);
                }

                // Glass + Volumetrics
                vbvs[1] = solidInstVbv;
                m_cmd->IASetVertexBuffers(0, 2, vbvs);
                m_cmd->IASetIndexBuffer(&m_ibv);
                if (!m_geom.glassSlices.empty()) {
                    m_cmd->SetPipelineState(psoGlassBack);
                    for (const auto& sl : m_geom.glassSlices) {
                        m_cmd->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                    }
                    m_cmd->SetPipelineState(psoGlassFront);
                    for (const auto& sl : m_geom.glassSlices) {
                        m_cmd->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                    }
                }
                if (!m_geom.volumetricSlices.empty()) {
                    m_cmd->SetPipelineState(psoVolumetric);
                    for (const auto& sl : m_geom.volumetricSlices) {
                        m_cmd->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                    }
                }
            }

            auto bCubeToSrv = MakeBarrier(m_envCube, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmd->ResourceBarrier(1, &bCubeToSrv);
        }
        Stamp(fi, GpuPass::Cubemap);

        // Bind main-view FrameCB + reflection cubemap (World invariants remain bound from frame start)
        bindViewCbAndCube(frameCbGpu, kSrvEnvCube);

        D3D12_VIEWPORT vpFull{ 0.0f, 0.0f, (float)m_width, (float)m_height, 0.0f, 1.0f };
        D3D12_RECT     scFull{ 0, 0, (LONG)m_width, (LONG)m_height };
        D3D12_VIEWPORT vpHalf{ 0.0f, 0.0f, (float)m_halfW, (float)m_halfH, 0.0f, 1.0f };
        D3D12_RECT     scHalf{ 0, 0, (LONG)m_halfW, (LONG)m_halfH };

        // ---- Pass 0: Sky -> SceneHDR ----
        auto bSceneToRt = MakeBarrier(m_sceneHdr, SceneReadState(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmd->ResourceBarrier(1, &bSceneToRt);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvScene = RtvCpu(kRtvSceneHdr);
        D3D12_CPU_DESCRIPTOR_HANDLE dsv      = DsvCpu(kDsvScene);
        m_cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        m_cmd->OMSetRenderTargets(1, &rtvScene, FALSE, nullptr);
        m_cmd->RSSetViewports(1, &vpFull);
        m_cmd->RSSetScissorRects(1, &scFull);
        m_cmd->SetPipelineState(psoSky);
        m_cmd->DrawInstanced(3, 1, 0, 0);
        Stamp(fi, GpuPass::Sky);

        // ---- Pass 1a: Planar Mirror Reflections (Full-res HDR on Concert/unfiltered World; Half-res R11G11B10F on roadFilter World) ----
        if (drawNagi || !m_geom.mirrorSlices.empty() || roadFilter) {
            if (roadFilter) {
                auto writeRoad = MakeBarrier(m_road, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
                m_cmd->ResourceBarrier(1, &writeRoad);
                const D3D12_CPU_DESCRIPTOR_HANDLE rtvRoad = RtvCpu(kRtvRoad);
                const D3D12_CPU_DESCRIPTOR_HANDLE dsvRoad = DsvCpu(kDsvRoad);
                const float black[4]{};
                m_cmd->ClearRenderTargetView(rtvRoad, black, 0, nullptr);
                m_cmd->ClearDepthStencilView(dsvRoad, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
                m_cmd->OMSetRenderTargets(1, &rtvRoad, FALSE, &dsvRoad);
                m_cmd->RSSetViewports(1, &vpHalf);
                m_cmd->RSSetScissorRects(1, &scHalf);
            } else {
                m_cmd->OMSetRenderTargets(1, &rtvScene, FALSE, &dsv);
            }

            if (drawNagi) {
                if (m_cfg.geomOnly) m_cmd->RSSetScissorRects(1, &scEmpty);
                if (useMeshNagi) {
                    m_cmd->SetGraphicsRootSignature(m_meshRootSig);
                    m_cmd->SetPipelineState(m_psoNagiMesh);
                    m_cmd->SetGraphicsRootConstantBufferView(0, frameCbGpu);
                    m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvScenePair));
                    m_cmd->SetGraphicsRootDescriptorTable(3, SrvGpu(kSrvMeshletBase));
                    for (uint32_t i = 0; i < half; ++i) {
                        m_cmd->SetGraphicsRootConstantBufferView(1, boneBaseGpu + (UINT64)i * sizeof(BoneCB));
                        m_cmd6->DispatchMesh(m_meshletGroups, 1, 1);
                    }
                    m_cmd->SetGraphicsRootSignature(m_rootSig);
                    bindViewCbAndCube(frameCbGpu, kSrvEnvCube);
                } else {
                    m_cmd->SetPipelineState(m_psoNagi);
                    m_cmd->IASetVertexBuffers(0, 1, &m_nagiVbv);
                    m_cmd->IASetIndexBuffer(&m_nagiIbv);
                    for (uint32_t i = 0; i < half; ++i) {
                        m_cmd->SetGraphicsRootConstantBufferView(3, boneBaseGpu + (UINT64)i * sizeof(BoneCB));
                        m_cmd->DrawIndexedInstanced(m_nagiIndexCount, 1, 0, 0, 0);
                    }
                }
                if (m_cfg.geomOnly) m_cmd->RSSetScissorRects(1, &scFull);
            }

            if (!m_geom.mirrorSlices.empty()) {
                m_cmd->SetPipelineState(psoMirror);
                vbvs[1] = solidInstVbv;
                m_cmd->IASetVertexBuffers(0, 2, vbvs);
                m_cmd->IASetIndexBuffer(&m_ibv);
                for (const auto& sl : m_geom.mirrorSlices) {
                    m_cmd->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }
            }

            if (roadFilter) {
                auto readRoad = MakeBarrier(m_road, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmd->ResourceBarrier(1, &readRoad);
                m_cmd->RSSetViewports(1, &vpFull);
                m_cmd->RSSetScissorRects(1, &scFull);
            } else {
                m_cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
            }
        }
        Stamp(fi, GpuPass::Mirror);

        // ---- Pass 1b: Translucent Mirror Floor / Filtered Wet Road ----
        m_cmd->OMSetRenderTargets(1, &rtvScene, FALSE, &dsv);
        if (roadFilter) m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvRoadPair));
        m_cmd->SetPipelineState(roadFilter ? m_psoWorldRoad : psoFloor);
        vbvs[1] = solidInstVbv;
        m_cmd->IASetVertexBuffers(0, 2, vbvs);
        m_cmd->IASetIndexBuffer(&m_ibv);
        if (m_geom.floorSlice.indexCount > 0 && m_geom.floorSlice.instanceCount > 0) {
            const auto& fl = m_geom.floorSlice;
            m_cmd->DrawIndexedInstanced(fl.indexCount, fl.instanceCount, fl.indexOffset, fl.vertexOffset, fl.instanceOffset);
        }
        if (roadFilter) m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvScenePair));
        Stamp(fi, GpuPass::Floor);

        // ---- Pass 1c: Opaque Geometry ----
        const bool buildRates = isWorld && m_rates.list && !m_tsSuppress;
        const bool useRates = buildRates && m_rates.ready && frameIdx != 0;
        const bool measureRates = isWorld && m_rateStats && !m_tsSuppress &&
            frameIdx >= kRateStart && frameIdx < kRateStart + kRateCount;
        const bool measureOpaque = measureRates && !m_cfg.vrsBloom;
        if (measureOpaque) m_observation.Bind(m_cmd, frameIdx - kRateStart);
        if (useRates) m_rates.Bind(true);
        if (measureOpaque)
            m_cmd->BeginQuery(m_rateStats, D3D12_QUERY_TYPE_PIPELINE_STATISTICS, frameIdx - kRateStart);
        m_cmd->SetPipelineState(measureOpaque ? m_observePso : psoScene);
        for (const auto& sl : m_geom.solidSlices) {
            m_cmd->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
        }
        if (measureOpaque) {
            const UINT index = frameIdx - kRateStart;
            ResolveRateCounts(index);
            if (index + 1 == kRateCount) m_observation.Finish(m_cmd);
        }
        if (useRates) m_rates.Bind(false);
        // Save the map used for this frame before Build replaces it.
        if (measureOpaque && useRates && m_mapReadback && frameIdx - kRateStart == m_mapCount) {
            constexpr auto rate = D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
            constexpr auto copy = D3D12_RESOURCE_STATE_COPY_SOURCE;
            auto beforeCopy = MakeBarrier(m_rates.image, rate, copy);
            auto afterCopy = MakeBarrier(m_rates.image, copy, rate);
            D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
            src.pResource = m_rates.image;
            src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst.pResource = m_mapReadback;
            dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dst.PlacedFootprint = m_mapLayout;
            dst.PlacedFootprint.Offset = m_mapCount * m_mapStride;
            m_cmd->ResourceBarrier(1, &beforeCopy);
            m_cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            m_cmd->ResourceBarrier(1, &afterCopy);
            ++m_mapCount;
        }
        Stamp(fi, GpuPass::Opaque);

        // ---- Pass 1d: Hero Nagi Studio Characters (Concert only) ----
        if (drawNagi) {
            if (m_cfg.geomOnly) m_cmd->RSSetScissorRects(1, &scEmpty);
            if (useMeshNagi) {
                m_cmd->SetGraphicsRootSignature(m_meshRootSig);
                m_cmd->SetPipelineState(m_psoNagiMesh);
                m_cmd->SetGraphicsRootConstantBufferView(0, frameCbGpu);
                m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvScenePair));
                m_cmd->SetGraphicsRootDescriptorTable(3, SrvGpu(kSrvMeshletBase));
                for (uint32_t i = half; i < drawCount; ++i) {
                    m_cmd->SetGraphicsRootConstantBufferView(1, boneBaseGpu + (UINT64)i * sizeof(BoneCB));
                    m_cmd6->DispatchMesh(m_meshletGroups, 1, 1);
                }
                m_cmd->SetGraphicsRootSignature(m_rootSig);
                bindViewCbAndCube(frameCbGpu, kSrvEnvCube);
            } else {
                m_cmd->SetPipelineState(m_psoNagi);
                m_cmd->IASetVertexBuffers(0, 1, &m_nagiVbv);
                m_cmd->IASetIndexBuffer(&m_nagiIbv);
                for (uint32_t i = half; i < drawCount; ++i) {
                    m_cmd->SetGraphicsRootConstantBufferView(3, boneBaseGpu + (UINT64)i * sizeof(BoneCB));
                    m_cmd->DrawIndexedInstanced(m_nagiIndexCount, 1, 0, 0, 0);
                }
            }
            if (m_cfg.geomOnly) m_cmd->RSSetScissorRects(1, &scFull);
        }
        Stamp(fi, GpuPass::Character);

        // ---- CPU-limited Crowd segment ----
        if (m_crowd && m_crowdFrame) {
            if (FAILED(m_cmd->Close())) {
                m_lastError = "D3D12 scene command list close failed";
                return false;
            }
            ID3D12CommandList* sceneList[] = { m_cmd };
            const double t0 = CrowdNowMs();
            m_queue->ExecuteCommandLists(1, sceneList);
            m_times.submitMs += CrowdNowMs() - t0;
            std::string crowdErr;
            if (!m_crowdDraws.Render(fi, *m_crowdFrame, rtvScene, dsv, m_times.submitMs, crowdErr)) {
                m_lastError = crowdErr;
                return false;
            }
            if (FAILED(m_cmd->Reset(m_alloc[fi], nullptr))) {
                m_lastError = "D3D12 post-processing command list reset failed";
                return false;
            }
            m_cmd->SetDescriptorHeaps(1, heaps);
            m_cmd->SetGraphicsRootSignature(m_rootSig);
            bindViewCbAndCube(frameCbGpu, kSrvEnvCube);
            if (isWorld) bindWorldInvariants(kSrvShadowMap);
            m_cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_cmd->OMSetRenderTargets(1, &rtvScene, FALSE, &dsv);
            m_cmd->RSSetViewports(1, &vpFull);
            m_cmd->RSSetScissorRects(1, &scFull);
        }
        Stamp(fi, GpuPass::Crowd);

        // ---- Pass 1e: Refractive Glass + Volumetrics + Additive Particles ----
        vbvs[1] = solidInstVbv;
        m_cmd->IASetVertexBuffers(0, 2, vbvs);
        m_cmd->IASetIndexBuffer(&m_ibv);
        if (!m_geom.glassSlices.empty()) {
            m_cmd->SetPipelineState(psoGlassBack);
            for (const auto& sl : m_geom.glassSlices) {
                m_cmd->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
            }
            m_cmd->SetPipelineState(psoGlassFront);
            for (const auto& sl : m_geom.glassSlices) {
                m_cmd->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
            }
        }
        Stamp(fi, GpuPass::Glass);

        if (!m_geom.volumetricSlices.empty()) {
            m_cmd->SetPipelineState(psoVolumetric);
            for (const auto& sl : m_geom.volumetricSlices) {
                m_cmd->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
            }
        }
        Stamp(fi, GpuPass::Volumetrics);

        if (m_geom.particleQuad.indexCount > 0 && m_geom.particleQuad.instanceCount > 0) {
            m_cmd->SetPipelineState(psoParticles);
            vbvs[1] = m_partInstVbv;
            m_cmd->IASetVertexBuffers(0, 2, vbvs);
            m_cmd->IASetIndexBuffer(&m_ibv);
            m_cmd->DrawIndexedInstanced(m_geom.particleQuad.indexCount, m_geom.particleQuad.instanceCount,
                                        m_geom.particleQuad.indexOffset, m_geom.particleQuad.vertexOffset, 0);
        }
        Stamp(fi, GpuPass::Particles);

        // ---- Pass 2A: Next-frame VRS map, then post-processing ----
        D3D12_RESOURCE_BARRIER b2Start[2] = {
            MakeBarrier(m_sceneHdr, D3D12_RESOURCE_STATE_RENDER_TARGET, SceneReadState()),
            MakeBarrier(m_depth,    D3D12_RESOURCE_STATE_DEPTH_WRITE,   SceneReadState()),
        };
        // Both diagnostic runs include the transition to post-processing.
        // Only the requested run also builds the map for the following frame.
        if (measureOpaque) StartRateTimer(frameIdx - kRateStart);
        m_cmd->ResourceBarrier(2, b2Start);
        if (buildRates) {
            const auto coarse = m_cfg.streetPass == vrs::StreetPass::Map1x1
                ? D3D12_SHADING_RATE_1X1 : D3D12_SHADING_RATE_2X2;
            m_rates.Build(frameCbGpu, SrvGpu(kSrvPairSceneDepth), SrvGpu(kVrsUav), coarse);
        }
        if (measureOpaque) StopRateTimer(frameIdx - kRateStart);
        m_cmd->RSSetViewports(1, &vpFull);
        m_cmd->RSSetScissorRects(1, &scFull);

        D3D12_CPU_DESCRIPTOR_HANDLE rtvPostA = RtvCpu(kRtvPostHdrA);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvPostB = RtvCpu(kRtvPostHdrB);
        const bool ssssActive = (!isWorld && frameCb.postParams1.x > 0.001f);
        if (ssssActive) {
            auto bPA = MakeBarrier(m_postHdrA, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmd->ResourceBarrier(1, &bPA);
            m_cmd->OMSetRenderTargets(1, &rtvPostA, FALSE, nullptr);
            m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvPairSceneDepth));
            m_cmd->SetPipelineState(m_psoSsssH);
            m_cmd->DrawInstanced(3, 1, 0, 0);
            Stamp(fi, GpuPass::SsssH);

            D3D12_RESOURCE_BARRIER bSV[2] = {
                MakeBarrier(m_postHdrA, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
                MakeBarrier(m_postHdrB, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            };
            m_cmd->ResourceBarrier(2, bSV);
            m_cmd->OMSetRenderTargets(1, &rtvPostB, FALSE, nullptr);
            m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvPairPostADepth));
            m_cmd->SetPipelineState(m_psoSsssV);
            m_cmd->DrawInstanced(3, 1, 0, 0);

            auto bPB = MakeBarrier(m_postHdrB, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmd->ResourceBarrier(1, &bPB);
            Stamp(fi, GpuPass::SsssV);
        } else {
            Stamp(fi, GpuPass::SsssH);
            Stamp(fi, GpuPass::SsssV);
        }

        // ---- Pass 2B: Bokeh DoF + Camera/Vehicle Motion Blur -> postHdrA (split Concert vs World) ----
        {
            auto bDofIn = MakeBarrier(m_postHdrA, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmd->ResourceBarrier(1, &bDofIn);
            m_cmd->OMSetRenderTargets(1, &rtvPostA, FALSE, nullptr);
            m_cmd->SetGraphicsRootDescriptorTable(2, ssssActive ? SrvGpu(kSrvPairPostBDepth) : SrvGpu(kSrvPairSceneDepth));
            m_cmd->SetPipelineState(isWorld ? m_psoDofMotionWorld : m_psoDofMotionConcert);
            m_cmd->DrawInstanced(3, 1, 0, 0);

            D3D12_RESOURCE_BARRIER bDofOut[3] = {
                MakeBarrier(m_postHdrA, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
                MakeBarrier(m_depth,    SceneReadState(), D3D12_RESOURCE_STATE_DEPTH_WRITE),
                MakeBarrier(m_bloomA,   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            };
            m_cmd->ResourceBarrier(3, bDofOut);
            Stamp(fi, GpuPass::DofMotion);
        }

        // ---- Pass 2C: HDR Bloom Extract -> BlurH -> BlurV (x2) ----
        D3D12_CPU_DESCRIPTOR_HANDLE rtvA = RtvCpu(kRtvBloomA);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvB = RtvCpu(kRtvBloomB);
        m_cmd->RSSetViewports(1, &vpHalf);
        m_cmd->RSSetScissorRects(1, &scHalf);

        m_cmd->OMSetRenderTargets(1, &rtvA, FALSE, nullptr);
        m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvPairPostBloom));
        m_cmd->SetPipelineState(m_psoExtract);
        m_cmd->DrawInstanced(3, 1, 0, 0);
        Stamp(fi, GpuPass::BloomExtract);

        // The separate compact experiment uses the existing textures at 1x1.
        // Round up partial pairs, then restore both axes before the flare pass.
        const auto setBloomRect = [&](UINT w, UINT h) {
            const D3D12_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
            const D3D12_RECT sc{0, 0, LONG(w), LONG(h)};
            m_cmd->RSSetViewports(1, &vp);
            m_cmd->RSSetScissorRects(1, &sc);
        };
        const UINT pairW = (m_halfW + 1) / 2;
        const UINT pairH = (m_halfH + 1) / 2;

        // Each run uses the same PSOs for timing and diagnostics.
        const bool measureBloom = measureRates && m_cfg.vrsBloom;
        if (measureBloom) {
            m_cmd->BeginQuery(m_rateStats, D3D12_QUERY_TYPE_PIPELINE_STATISTICS, frameIdx - kRateStart);
            StartRateTimer(frameIdx - kRateStart);
        }
        const bool coarseBloom = m_cfg.streetPass == vrs::StreetPass::On;
        for (int pass = 0; pass < 2; ++pass) {
            const auto& blur = m_bloomBlur[m_cfg.compactBloom ? pass : 0];
            D3D12_RESOURCE_BARRIER bH[2] = {
                MakeBarrier(m_bloomA, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
                MakeBarrier(m_bloomB, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            };
            m_cmd->ResourceBarrier(2, bH);
            m_cmd->OMSetRenderTargets(1, &rtvB, FALSE, nullptr);
            m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvPairBloomA));
            if (m_cfg.compactBloom)
                setBloomRect(pass == 0 ? pairW : m_halfW, pass == 0 ? m_halfH : pairH);
            m_cmd->SetPipelineState(blur.horizontal);
            if (m_bloomList) {
                // First smooth along X. The second horizontal draw reads
                // row pairs already replicated by the first vertical draw.
                const auto rate = pass == 0 ? D3D12_SHADING_RATE_2X1 : D3D12_SHADING_RATE_1X2;
                m_bloomList->RSSetShadingRate(coarseBloom ? rate : D3D12_SHADING_RATE_1X1, nullptr);
            }
            m_cmd->DrawInstanced(3, 1, 0, 0);

            D3D12_RESOURCE_BARRIER bV[2] = {
                MakeBarrier(m_bloomB, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
                MakeBarrier(m_bloomA, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            };
            m_cmd->ResourceBarrier(2, bV);
            m_cmd->OMSetRenderTargets(1, &rtvA, FALSE, nullptr);
            m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvPairBloomB));
            if (m_cfg.compactBloom)
                setBloomRect(pass == 0 ? pairW : m_halfW, pass == 0 ? pairH : m_halfH);
            m_cmd->SetPipelineState(blur.vertical);
            if (m_bloomList) {
                // The first input has identical column pairs. Restore full
                // rate before the last filter and leave it set for later draws.
                const auto rate = coarseBloom && pass == 0 ? D3D12_SHADING_RATE_2X2 : D3D12_SHADING_RATE_1X1;
                m_bloomList->RSSetShadingRate(rate, nullptr);
            }
            m_cmd->DrawInstanced(3, 1, 0, 0);
        }
        if (measureBloom) {
            StopRateTimer(frameIdx - kRateStart);
            ResolveRateCounts(frameIdx - kRateStart);
        }
        Stamp(fi, GpuPass::BloomBlur);

        // ---- Pass 2D: Anamorphic Lens Flare + Ghosts + Halo + Starburst (half-res) ----
        const bool simpleWorld = m_psoCompositeWorldSimple && UseSimpleWorldComposite(isWorld, frameCb);
        if (simpleWorld) {
            Stamp(fi, GpuPass::FlareExtract);
            Stamp(fi, GpuPass::FlareBlur);
            Stamp(fi, GpuPass::FlareGhosts);
        } else {
            D3D12_CPU_DESCRIPTOR_HANDLE rtvFlareA = RtvCpu(kRtvFlareA);
            D3D12_CPU_DESCRIPTOR_HANDLE rtvFlareB = RtvCpu(kRtvFlareB);
            D3D12_RESOURCE_BARRIER bFl0[2] = {
                MakeBarrier(m_bloomA, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
                MakeBarrier(m_flareA, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            };
            m_cmd->ResourceBarrier(2, bFl0);
            m_cmd->OMSetRenderTargets(1, &rtvFlareA, FALSE, nullptr);
            m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvPairPostBloom));
            m_cmd->SetPipelineState(m_psoFlareExtract);
            m_cmd->DrawInstanced(3, 1, 0, 0);
            Stamp(fi, GpuPass::FlareExtract);

            D3D12_RESOURCE_BARRIER bFl1[2] = {
                MakeBarrier(m_flareA, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
                MakeBarrier(m_flareB, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            };
            m_cmd->ResourceBarrier(2, bFl1);
            m_cmd->OMSetRenderTargets(1, &rtvFlareB, FALSE, nullptr);
            m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvPairFlareA));
            m_cmd->SetPipelineState(m_psoAnamBlurH);
            m_cmd->DrawInstanced(3, 1, 0, 0);
            Stamp(fi, GpuPass::FlareBlur);

            D3D12_RESOURCE_BARRIER bFl2[2] = {
                MakeBarrier(m_flareB, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
                MakeBarrier(m_flareA, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            };
            m_cmd->ResourceBarrier(2, bFl2);
            m_cmd->OMSetRenderTargets(1, &rtvFlareA, FALSE, nullptr);
            m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvPairFlareB));
            m_cmd->SetPipelineState(m_psoAnamGhosts);
            m_cmd->DrawInstanced(3, 1, 0, 0);
            Stamp(fi, GpuPass::FlareGhosts);
        }

        // ---- Pass 3: Final Display Composite + GPU Glass HUD -> Backbuffer (split Concert vs World) ----
        // Without flare draws, Bloom A is still the render target. Transition it
        // with the back buffer and leave both flare textures in their read state.
        D3D12_RESOURCE_BARRIER bComp[2] = {
            MakeBarrier(simpleWorld ? m_bloomA : m_flareA,
                        D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
            MakeBarrier(m_back[bbIdx], D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET),
        };
        m_cmd->ResourceBarrier(2, bComp);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvBack = RtvCpu(kRtvBack0 + bbIdx);
        m_cmd->RSSetViewports(1, &vpFull);
        m_cmd->RSSetScissorRects(1, &scFull);
        m_cmd->OMSetRenderTargets(1, &rtvBack, FALSE, nullptr);
        m_cmd->SetGraphicsRootConstantBufferView(1, hudCbGpu);
        m_cmd->SetGraphicsRootDescriptorTable(2, SrvGpu(kSrvPairPostBloom));
        if (simpleWorld) {
            m_cmd->SetPipelineState(m_psoCompositeWorldSimple);
        } else {
            m_cmd->SetGraphicsRootDescriptorTable(5, SrvGpu(kSrvFlareA));
            m_cmd->SetPipelineState(isWorld ? m_psoCompositeWorld : m_psoCompositeConcert);
        }
        m_cmd->DrawInstanced(3, 1, 0, 0);
        Stamp(fi, GpuPass::Composite);

        const bool sampleImage = measureRates && m_rateImages.size() < std::size(kRateFrames) &&
                                 frameIdx == kRateFrames[m_rateImages.size()];
        const bool doCapture = sampleImage || (captureBmp && !bmpPath.empty());
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        if (doCapture) {
            EnsureReadback(fp);
            if (m_readback) {
                auto bCap = MakeBarrier(m_back[bbIdx], D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
                m_cmd->ResourceBarrier(1, &bCap);
                D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                srcLoc.pResource = m_back[bbIdx];
                srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                dstLoc.pResource = m_readback;
                dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                dstLoc.PlacedFootprint = fp;
                m_cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
                auto bPres = MakeBarrier(m_back[bbIdx], D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
                m_cmd->ResourceBarrier(1, &bPres);
            } else {
                auto bPres = MakeBarrier(m_back[bbIdx], D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
                m_cmd->ResourceBarrier(1, &bPres);
            }
        } else {
            auto bPres = MakeBarrier(m_back[bbIdx], D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
            m_cmd->ResourceBarrier(1, &bPres);
        }
        Stamp(fi, GpuPass::Capture);

        if (m_tsHeap && !m_tsSuppress) {
            m_cmd->ResolveQueryData(m_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, fi * kGpuStampCount, kGpuStampCount,
                                    m_tsReadback, (UINT64)fi * kGpuStampCount * sizeof(uint64_t));
        }
        // Close reports recording errors. Never submit that list or consume its queries.
        if (FAILED(m_cmd->Close())) {
            m_lastError = "D3D12 frame command list close failed";
            return false;
        }
        if (m_tsHeap && !m_tsSuppress) {
            m_tsPending[fi] = true;
            m_tsFrameIdx[fi] = m_passFrame++;
            m_tsScene[fi] = m_passLog ? m_passLog->CurrentScene() : "concert";
        }

        m_times.recordMs = CrowdNowMs() - recordStart;

        ID3D12CommandList* lists[] = { m_cmd };
        const double submitStart = CrowdNowMs();
        m_queue->ExecuteCommandLists(1, lists);
        m_times.submitMs += CrowdNowMs() - submitStart;

        if (doCapture && m_readback) {
            if (!DrainQueue()) return false;
            void* mapped = nullptr;
            if (SUCCEEDED(m_readback->Map(0, nullptr, &mapped)) && mapped) {
                if (sampleImage) {
                    const size_t row = size_t(m_width) * 4;
                    const auto* pixels = static_cast<const uint8_t*>(mapped) + fp.Offset;
                    RateImage sample{frameIdx, std::vector<uint8_t>(row * m_height)};
                    for (size_t y = 0; y < m_height; ++y)
                        std::memcpy(sample.bgra.data() + row * y, pixels + fp.Footprint.RowPitch * y, row);
                    m_rateImages.push_back(std::move(sample));
                } else {
                    SaveBmpBGRA(bmpPath, m_width, m_height, (const uint8_t*)mapped, fp.Footprint.RowPitch);
                }
                m_readback->Unmap(0, nullptr);
            }
        }

        if (m_swap) {
            const UINT sync = m_cfg.vsync ? 1u : 0u;
            const UINT flags = (!m_cfg.vsync && m_allowTearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
            const double presentStart = CrowdNowMs();
            const HRESULT hr = m_swap->Present(sync, flags);
            m_times.presentMs = CrowdNowMs() - presentStart;
            if (FAILED(hr)) {
                m_lastError = "IDXGISwapChain3::Present(D3D12) failed";
                return false;
            }
        }
        if (!SignalFence()) return false;
        m_frameFenceVal[fi] = m_fenceCounter;
        m_backFenceVal[bbIdx] = m_fenceCounter;
        m_frameCursor++;
        if (!m_swap) {
            m_offscreenIdx++;
            if (!m_crowd && !WaitForFence(m_fenceCounter)) return false;
        }
        return true;
    }

    bool SignalFence() {
        return SignalD3D12Fence(m_queue, m_fence, m_fenceCounter, m_lastError);
    }

    bool WaitForFence(uint64_t value) {
        return WaitD3D12FenceOutcome(m_dev, m_fence, m_fenceEvent, value, m_lastError) == DrainOutcome::Idle;
    }

    DrainOutcome DrainQueueOutcome() {
        const DrainOutcome outcome = DrainD3D12QueueOutcome(
            m_dev, m_queue, m_fence, m_fenceEvent, m_fenceCounter, m_lastError);
        if (CanReleaseAfterDrain(outcome)) {
            ReleaseRetainedD3D12Resources(m_retainedOnFailedDrain);
        }
        return outcome;
    }

    bool DrainQueue() {
        return DrainQueueOutcome() == DrainOutcome::Idle;
    }

    void WaitIdle() override { DrainQueue(); }

    void Shutdown() override {
        const DrainOutcome drain = DrainQueueOutcome();
        if (drain == DrainOutcome::Idle && m_tsHeap) {
            for (uint32_t i = 0; i < kFrames; ++i) CollectPassTimes(i);
        }
        if (m_cfg.validate && m_dev) PrintValidationMessages(m_dev, "D3D12");
        if (!CanReleaseAfterDrain(drain)) {
            // Queue signal or fence wait failed on a live device; submitted GPU work may still
            // reference scene, upload, or pipeline objects. Retain them until process exit
            // rather than triggering GPU use-after-free.
            m_crowdDraws.AbandonForUnsafeTeardown();
            m_rateImages.clear();
            m_mapCount = 0;
            m_rateCount = 0;
            m_sceneLoaded = false;
            m_studioLoaded = false;
            m_meshPipelineReady = false;
            m_meshletDataLoaded = false;
            m_sm6xPostActive = false;
            m_smTier = SmTier::Sm50;
            return;
        }
        ReleaseRetainedD3D12Resources(m_retainedOnFailedDrain);
        SafeRel12(m_tsReadback);
        SafeRel12(m_tsHeap);
        m_crowdDraws.Shutdown();

        ReleaseSceneResources();

        if (m_cbUpload && m_cbPtr) {
            m_cbUpload->Unmap(0, nullptr);
            m_cbPtr = nullptr;
        }
        if (m_fenceEvent) {
            CloseHandle(m_fenceEvent);
            m_fenceEvent = nullptr;
        }
        SafeRel12(m_readback);
        SafeRel12(m_cbUpload);
        SafeRel12(m_fence);
        m_rates.Release();
        SafeRel12(m_bloomList);
        SafeRel12(m_observePso);
        m_observation.Release();
        SafeRel12(m_rateStats);
        SafeRel12(m_rateTimers);
        SafeRel12(m_rateReadback);
        SafeRel12(m_mapReadback);
        m_mapCount = 0;
        m_rateImages.clear();
        m_rateCount = 0;
        SafeRel12(m_cmd6);
        SafeRel12(m_cmd);
        for (uint32_t i = 0; i < kFrames; ++i) SafeRel12(m_alloc[i]);

        // Release all PSOs and root signatures
        SafeRel12(m_psoNagiMesh);
        SafeRel12(m_meshRootSig);
        m_meshPipelineReady = false;

        SafeRel12(m_psoCompositeWorldSimple);
        SafeRel12(m_psoCompositeWorld);
        SafeRel12(m_psoCompositeConcert);
        SafeRel12(m_psoAnamGhosts);
        SafeRel12(m_psoAnamBlurH);
        SafeRel12(m_psoFlareExtract);
        SafeRel12(m_psoDofMotionWorld);
        SafeRel12(m_psoDofMotionConcert);
        SafeRel12(m_psoSsssV);
        SafeRel12(m_psoSsssH);
        for (auto& blur : m_bloomBlur) {
            SafeRel12(blur.vertical);
            SafeRel12(blur.horizontal);
        }
        SafeRel12(m_psoExtract);

        SafeRel12(m_psoShadow);
        SafeRel12(m_psoWorldParticles);
        SafeRel12(m_psoWorldVolumetric);
        SafeRel12(m_psoWorldGlassFront);
        SafeRel12(m_psoWorldGlassBack);
        SafeRel12(m_psoWorldMirrorRoad);
        SafeRel12(m_psoWorldMirrorHdr);
        SafeRel12(m_psoWorldScene);
        SafeRel12(m_psoWorldRoad);
        SafeRel12(m_psoWorldFloor);
        SafeRel12(m_psoWorldSky);

        SafeRel12(m_psoParticles);
        SafeRel12(m_psoVolumetric);
        SafeRel12(m_psoGlassFront);
        SafeRel12(m_psoGlassBack);
        SafeRel12(m_psoNagi);
        SafeRel12(m_psoSceneMirror);
        SafeRel12(m_psoScene);
        SafeRel12(m_psoFloor);
        SafeRel12(m_psoSky);
        SafeRel12(m_rootSig);

        // Release persistent targets and heaps
        SafeRel12(m_shadowMap);
        SafeRel12(m_roadDepth);
        SafeRel12(m_road);
        SafeRel12(m_cubeDepth);
        SafeRel12(m_envCube);
        SafeRel12(m_depth);
        SafeRel12(m_flareB);
        SafeRel12(m_flareA);
        SafeRel12(m_postHdrB);
        SafeRel12(m_postHdrA);
        SafeRel12(m_bloomB);
        SafeRel12(m_bloomA);
        SafeRel12(m_sceneHdr);
        for (uint32_t i = 0; i < kSwapBuffers; ++i) {
            SafeRel12(m_back[i]);
            m_backFenceVal[i] = 0;
        }
        for (uint32_t i = 0; i < kFrames; ++i) m_frameFenceVal[i] = 0;
        m_frameCursor = 0;
        m_offscreenIdx = 0;

        SafeRel12(m_srvHeap);
        SafeRel12(m_dsvHeap);
        SafeRel12(m_rtvHeap);
        SafeRel12(m_swap);
        SafeRel12(m_queue);
        SafeRel12(m_dev);

        m_sm6xPostActive = false;
        m_smTier = SmTier::Sm50;
    }

private:
    enum class SmTier : uint32_t {
        Sm50 = 0,
        Sm68 = 1,
        Sm69 = 2,
    };

    template <typename T, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type>
    struct alignas(void*) PsoSubobj {
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = Type;
        T value{};
    };

    D3D12_CPU_DESCRIPTOR_HANDLE RtvCpu(uint32_t slot) const {
        auto h = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += (SIZE_T)slot * m_rtvStride;
        return h;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE DsvCpu(uint32_t slot) const {
        auto h = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += (SIZE_T)slot * m_dsvStride;
        return h;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE SrvCpu(uint32_t slot) const {
        auto h = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += (SIZE_T)slot * m_srvStride;
        return h;
    }

    D3D12_GPU_DESCRIPTOR_HANDLE SrvGpu(uint32_t slot) const {
        auto h = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += (UINT64)slot * m_srvStride;
        return h;
    }

    void CreateTex2DSrv(ID3D12Resource* res, uint32_t slot,
                        DXGI_FORMAT fmt = DXGI_FORMAT_R16G16B16A16_FLOAT,
                        uint32_t mipLevels = 1u) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = fmt;
        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MostDetailedMip = 0;
        sd.Texture2D.MipLevels = mipLevels;
        m_dev->CreateShaderResourceView(res, &sd, SrvCpu(slot));
    }

    void CreateTex2DArraySrv(ID3D12Resource* res, uint32_t slot,
                             DXGI_FORMAT fmt, uint32_t mipLevels, uint32_t arraySize) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = fmt;
        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2DArray.MostDetailedMip = 0;
        sd.Texture2DArray.MipLevels = mipLevels;
        sd.Texture2DArray.FirstArraySlice = 0;
        sd.Texture2DArray.ArraySize = arraySize;
        m_dev->CreateShaderResourceView(res, &sd, SrvCpu(slot));
    }

    void CreateStructBufferSrv(ID3D12Resource* res, uint32_t slot,
                               UINT64 firstElem, UINT numElems, UINT stride) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_UNKNOWN;
        sd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Buffer.FirstElement = firstElem;
        sd.Buffer.NumElements = numElems;
        sd.Buffer.StructureByteStride = stride;
        sd.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
        m_dev->CreateShaderResourceView(res, &sd, SrvCpu(slot));
    }

    // Release ONLY scene-specific buffers and textures (never Device/Swapchain/PSOs/Heaps/shared targets)
    void ReleaseSceneResources() {
        if (m_solidInstUpload && m_solidInstPtr) {
            m_solidInstUpload->Unmap(0, nullptr);
            m_solidInstPtr = nullptr;
        }
        SafeRel12(m_solidInstUpload);
        m_solidInstCap = 0;
        m_solidInstStride = 0;

        if (m_streetStageUpload && m_streetStagePtr) {
            m_streetStageUpload->Unmap(0, nullptr);
            m_streetStagePtr = nullptr;
        }
        SafeRel12(m_streetStageUpload);
        SafeRel12(m_streetTex);

        if (m_motionBuf && m_motionPtr) {
            m_motionBuf->Unmap(0, nullptr);
            m_motionPtr = nullptr;
        }
        SafeRel12(m_motionBuf);

        SafeRel12(m_meshletBuf);
        m_meshletDataLoaded = false;
        m_meshletGroups = 0;

        SafeRel12(m_nagiAtlas);
        SafeRel12(m_nagiGeomBuf);
        m_studioLoaded = false;
        m_nagiIndexCount = 0;
        m_nagiVbv = {};
        m_nagiIbv = {};

        SafeRel12(m_materialInfoBuf);
        SafeRel12(m_foliageTex);
        SafeRel12(m_screenReflTex);
        SafeRel12(m_depthAoTex);
        SafeRel12(m_skyTex);
        SafeRel12(m_roomWindowsTex);
        SafeRel12(m_matRoughTex);
        SafeRel12(m_matNormalTex);
        SafeRel12(m_matBaseTex);
        SafeRel12(m_defaultShadowTex);

        SafeRel12(m_geomBuf);
        m_vbv = {};
        m_ibv = {};
        m_staticSolidInstVbv = {};
        m_partInstVbv = {};
        m_geom = SceneGeometry{};
        m_usesRoadFilter = false;
        m_usesShadowPass = false;
        m_usesStreetStream = false;
        m_sceneLoaded = false;
    }

    // Upload a single TextureImage (2D, 2DArray, or 6-face Cubemap, any mip count or BC format)
    bool UploadTextureImage(const TextureImage& img,
                            ID3D12Resource*& outRes,
                            std::vector<ID3D12Resource*>& staging,
                            std::string& outError,
                            D3D12_RESOURCE_STATES finalState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) {
        if (!img.Valid()) {
            outError = "Invalid TextureImage";
            return false;
        }

        D3D12_HEAP_PROPERTIES defaultHeap{};
        defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_HEAP_PROPERTIES uploadHeap{};
        uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;

        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = img.width;
        td.Height = img.height;
        td.DepthOrArraySize = (UINT16)img.arraySize;
        td.MipLevels = (UINT16)img.mipLevels;
        td.Format = (DXGI_FORMAT)img.dxgiFormat;
        td.SampleDesc.Count = 1;

        if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &td,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                  __uuidof(ID3D12Resource), (void**)&outRes))) {
            outError = "CreateCommittedResource(texture) failed";
            return false;
        }

        const UINT totalSubs = img.mipLevels * img.arraySize;
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(totalSubs);
        std::vector<UINT> numRows(totalSubs);
        std::vector<UINT64> rowSizes(totalSubs);
        UINT64 totalUploadBytes = 0;
        m_dev->GetCopyableFootprints(&td, 0, totalSubs, 0,
                                     footprints.data(), numRows.data(), rowSizes.data(), &totalUploadBytes);

        const D3D12_RESOURCE_DESC ubd = MakeBufferDesc(totalUploadBytes);
        ID3D12Resource* stageBuf = nullptr;
        if (FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &ubd,
                                                  D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                  __uuidof(ID3D12Resource), (void**)&stageBuf))) {
            outError = "CreateCommittedResource(texture staging) failed";
            return false;
        }
        staging.push_back(stageBuf);

        uint8_t* dstBase = nullptr;
        if (FAILED(stageBuf->Map(0, nullptr, (void**)&dstBase)) || !dstBase) {
            outError = "Map(texture staging) failed";
            return false;
        }

        for (uint32_t slice = 0; slice < img.arraySize; ++slice) {
            for (uint32_t mip = 0; mip < img.mipLevels; ++mip) {
                const UINT sub = slice * img.mipLevels + mip;
                const MipSlice& ms = img.subresources[img.SubresourceIndex(mip, slice)];
                const UINT srcRows = (ms.rowPitch > 0) ? (ms.slicePitch / ms.rowPitch) : 0u;
                const UINT copyRows = std::min<UINT>(numRows[sub], srcRows);
                const size_t copyBytes = std::min<size_t>((size_t)rowSizes[sub], (size_t)ms.rowPitch);
                const uint8_t* srcPtr = img.data.data() + ms.dataOffset;
                uint8_t* dstPtr = dstBase + footprints[sub].Offset;
                for (UINT r = 0; r < copyRows; ++r) {
                    std::memcpy(dstPtr + (size_t)r * footprints[sub].Footprint.RowPitch,
                                srcPtr + (size_t)r * ms.rowPitch,
                                copyBytes);
                }
            }
        }
        stageBuf->Unmap(0, nullptr);

        for (UINT sub = 0; sub < totalSubs; ++sub) {
            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource = outRes;
            dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = sub;

            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource = stageBuf;
            srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            srcLoc.PlacedFootprint = footprints[sub];

            m_cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
        }

        auto bRead = MakeBarrier(outRes, D3D12_RESOURCE_STATE_COPY_DEST, finalState);
        m_cmd->ResourceBarrier(1, &bRead);
        return true;
    }

    // Upload a TextureArrayBank (or fallback 1x1 layer when empty) and bind its Texture2DArray SRV
    bool UploadTextureArrayBank(const TextureArrayBank& bank,
                                const TextureImage& fallbackLayer,
                                uint32_t srvSlot,
                                ID3D12Resource*& outRes,
                                std::vector<ID3D12Resource*>& staging,
                                std::string& outError) {
        const bool useFallback = (bank.LayerCount() == 0);
        const uint32_t width      = useFallback ? fallbackLayer.width      : bank.Spec().width;
        const uint32_t height     = useFallback ? fallbackLayer.height     : bank.Spec().height;
        const uint32_t mipLevels  = useFallback ? fallbackLayer.mipLevels  : bank.Spec().mipLevels;
        const uint32_t dxgiFormat = useFallback ? fallbackLayer.dxgiFormat : bank.Spec().dxgiFormat;
        const uint32_t layerCount = useFallback ? 1u                       : bank.LayerCount();

        D3D12_HEAP_PROPERTIES defaultHeap{};
        defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_HEAP_PROPERTIES uploadHeap{};
        uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;

        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = width;
        td.Height = height;
        td.DepthOrArraySize = (UINT16)layerCount;
        td.MipLevels = (UINT16)mipLevels;
        td.Format = (DXGI_FORMAT)dxgiFormat;
        td.SampleDesc.Count = 1;

        if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &td,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                  __uuidof(ID3D12Resource), (void**)&outRes))) {
            outError = "CreateCommittedResource(Texture2DArray) failed";
            return false;
        }

        const UINT totalSubs = mipLevels * layerCount;
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(totalSubs);
        std::vector<UINT> numRows(totalSubs);
        std::vector<UINT64> rowSizes(totalSubs);
        UINT64 totalUploadBytes = 0;
        m_dev->GetCopyableFootprints(&td, 0, totalSubs, 0,
                                     footprints.data(), numRows.data(), rowSizes.data(), &totalUploadBytes);

        const D3D12_RESOURCE_DESC ubd = MakeBufferDesc(totalUploadBytes);
        ID3D12Resource* stageBuf = nullptr;
        if (FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &ubd,
                                                  D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                  __uuidof(ID3D12Resource), (void**)&stageBuf))) {
            outError = "CreateCommittedResource(Texture2DArray staging) failed";
            return false;
        }
        staging.push_back(stageBuf);

        uint8_t* dstBase = nullptr;
        if (FAILED(stageBuf->Map(0, nullptr, (void**)&dstBase)) || !dstBase) {
            outError = "Map(Texture2DArray staging) failed";
            return false;
        }

        for (uint32_t layer = 0; layer < layerCount; ++layer) {
            const TextureImage& img = useFallback ? fallbackLayer : bank.Layer(layer);
            for (uint32_t mip = 0; mip < mipLevels; ++mip) {
                const UINT sub = layer * mipLevels + mip;
                const MipSlice& ms = img.subresources[img.SubresourceIndex(mip, 0u)];
                const UINT srcRows = (ms.rowPitch > 0) ? (ms.slicePitch / ms.rowPitch) : 0u;
                const UINT copyRows = std::min<UINT>(numRows[sub], srcRows);
                const size_t copyBytes = std::min<size_t>((size_t)rowSizes[sub], (size_t)ms.rowPitch);
                const uint8_t* srcPtr = img.data.data() + ms.dataOffset;
                uint8_t* dstPtr = dstBase + footprints[sub].Offset;
                for (UINT r = 0; r < copyRows; ++r) {
                    std::memcpy(dstPtr + (size_t)r * footprints[sub].Footprint.RowPitch,
                                srcPtr + (size_t)r * ms.rowPitch,
                                copyBytes);
                }
            }
        }
        stageBuf->Unmap(0, nullptr);

        for (UINT sub = 0; sub < totalSubs; ++sub) {
            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource = outRes;
            dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = sub;

            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource = stageBuf;
            srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            srcLoc.PlacedFootprint = footprints[sub];

            m_cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
        }

        auto bRead = MakeBarrier(outRes, D3D12_RESOURCE_STATE_COPY_DEST,
                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmd->ResourceBarrier(1, &bRead);

        CreateTex2DArraySrv(outRes, srvSlot, (DXGI_FORMAT)dxgiFormat, mipLevels, layerCount);
        return true;
    }

    bool CreateMainRootSignature(std::string& outError) {
        // Param 0: Root CBV b0 (FrameCB, ALL)
        // Param 1: Root CBV b1 (HudCB, PIXEL)
        // Param 2: Table SRV[2] t0..t1 (ALL)
        // Param 3: Root CBV b2 (BoneCB, ALL)
        // Param 4: Table SRV[1] t2 (PIXEL, gEnvCube)
        // Param 5: Table SRV[1] t3 (PIXEL, gTex2)
        // Param 6: Table SRV[1] t4 (ALL, gMotion)
        // Param 7: Table SRV[1] t5 (PIXEL, gShadowMap)
        // Param 8: Table SRV[9] t6..t14 (PIXEL, MaterialBank + gMaterialInfo)
        D3D12_DESCRIPTOR_RANGE rangeT01{};
        rangeT01.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        rangeT01.NumDescriptors = 2;
        rangeT01.BaseShaderRegister = 0;

        D3D12_DESCRIPTOR_RANGE rangeT2{};
        rangeT2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        rangeT2.NumDescriptors = 1;
        rangeT2.BaseShaderRegister = 2;

        D3D12_DESCRIPTOR_RANGE rangeT3{};
        rangeT3.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        rangeT3.NumDescriptors = 1;
        rangeT3.BaseShaderRegister = 3;

        D3D12_DESCRIPTOR_RANGE rangeT4{};
        rangeT4.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        rangeT4.NumDescriptors = 1;
        rangeT4.BaseShaderRegister = 4;

        D3D12_DESCRIPTOR_RANGE rangeT5{};
        rangeT5.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        rangeT5.NumDescriptors = 1;
        rangeT5.BaseShaderRegister = 5;

        D3D12_DESCRIPTOR_RANGE rangeT6_14{};
        rangeT6_14.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        rangeT6_14.NumDescriptors = kSrvMatFoliage - kSrvMatTable + 1;
        rangeT6_14.BaseShaderRegister = 6;

        D3D12_ROOT_PARAMETER params[10]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1].Descriptor.ShaderRegister = 1;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable = { 1, &rangeT01 };
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[3].Descriptor.ShaderRegister = 2;
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[4].DescriptorTable = { 1, &rangeT2 };
        params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[5].DescriptorTable = { 1, &rangeT3 };
        params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[6].DescriptorTable = { 1, &rangeT4 };
        params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[7].DescriptorTable = { 1, &rangeT5 };
        params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[8].DescriptorTable = { 1, &rangeT6_14 };
        params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        // Static samplers s0 (gLinearClamp), s1 (gAnisoWrap), s2 (gShadowCmp)
        D3D12_STATIC_SAMPLER_DESC samps[3]{};
        samps[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samps[0].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samps[0].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samps[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samps[0].MaxLOD = D3D12_FLOAT32_MAX;
        samps[0].ShaderRegister = 0;
        samps[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        samps[1].Filter = D3D12_FILTER_ANISOTROPIC;
        samps[1].MaxAnisotropy = 8;
        samps[1].AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samps[1].AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samps[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samps[1].MaxLOD = D3D12_FLOAT32_MAX;
        samps[1].ShaderRegister = 1;
        samps[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        samps[2].Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        samps[2].AddressU = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        samps[2].AddressV = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        samps[2].AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        samps[2].BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
        samps[2].ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        samps[2].MaxLOD = D3D12_FLOAT32_MAX;
        samps[2].ShaderRegister = 2;
        samps[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[9].Descriptor = { 0, 1 };
        params[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rsd.NumParameters = m_observation.gpu ? 10 : 9;
        rsd.pParameters = params;
        rsd.NumStaticSamplers = 3;
        rsd.pStaticSamplers = samps;
        rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

        ID3DBlob* sigBlob = nullptr;
        ID3DBlob* errBlob = nullptr;
        HRESULT hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
        if (errBlob) errBlob->Release();
        if (FAILED(hr) || !sigBlob) {
            outError = "D3D12SerializeRootSignature failed";
            return false;
        }
        hr = m_dev->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                        __uuidof(ID3D12RootSignature), (void**)&m_rootSig);
        sigBlob->Release();
        if (FAILED(hr) || !m_rootSig) {
            outError = "CreateRootSignature failed";
            return false;
        }
        return true;
    }

    void ProbeShaderModel(ShaderModelTarget target) {
        D3D_SHADER_MODEL maxSm = D3D_SHADER_MODEL_5_1;
        const D3D_SHADER_MODEL smCandidates[] = {
            D3D_SHADER_MODEL_6_9,
            D3D_SHADER_MODEL_6_8,
        };
        for (D3D_SHADER_MODEL cand : smCandidates) {
            D3D12_FEATURE_DATA_SHADER_MODEL smData{};
            smData.HighestShaderModel = cand;
            if (SUCCEEDED(m_dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &smData, sizeof(smData)))) {
                maxSm = smData.HighestShaderModel;
                break;
            }
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS1 opts1{};
        D3D12_FEATURE_DATA_D3D12_OPTIONS4 opts4{};
        const bool hasWave = SUCCEEDED(m_dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &opts1, sizeof(opts1))) &&
                             (opts1.WaveOps != FALSE);
        const bool hasFp16 = SUCCEEDED(m_dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS4, &opts4, sizeof(opts4))) &&
                             (opts4.Native16BitShaderOpsSupported != FALSE);
        const bool hasSm69 = (maxSm >= D3D_SHADER_MODEL_6_9) && hasWave && hasFp16;
        const bool hasSm68 = (maxSm >= D3D_SHADER_MODEL_6_8) && hasWave && hasFp16;

        switch (target) {
        case ShaderModelTarget::Auto:
            if (hasSm69)      m_smTier = SmTier::Sm69;
            else if (hasSm68) m_smTier = SmTier::Sm68;
            else              m_smTier = SmTier::Sm50;
            break;
        case ShaderModelTarget::Sm69:
            if (hasSm69) {
                m_smTier = SmTier::Sm69;
            } else if (hasSm68) {
                std::fprintf(stderr, "  [D3D12] Warning: --sm 6.9 not supported by device/driver; falling back to SM 6.8\n");
                m_smTier = SmTier::Sm68;
            } else {
                std::fprintf(stderr, "  [D3D12] Warning: --sm 6.9 not supported by device/driver; falling back to SM 5.0\n");
                m_smTier = SmTier::Sm50;
            }
            break;
        case ShaderModelTarget::Sm68:
            if (hasSm68) {
                m_smTier = SmTier::Sm68;
            } else {
                std::fprintf(stderr, "  [D3D12] Warning: --sm 6.8 not supported by device/driver; falling back to SM 5.0\n");
                m_smTier = SmTier::Sm50;
            }
            break;
        case ShaderModelTarget::Sm50:
        default:
            m_smTier = SmTier::Sm50;
            break;
        }
    }

    // Pre-compile SM 6.9 / SM 6.8 Amplification + Mesh + FP16/QuadOps Pixel Shader PSO upfront in InitDevice
    void InitMeshShaderPipeline() {
        ID3D12Device2* dev2 = nullptr;
        D3D12_FEATURE_DATA_D3D12_OPTIONS7 opts7{};

        const bool hasDev2 = SUCCEEDED(m_dev->QueryInterface(__uuidof(ID3D12Device2), (void**)&dev2)) && dev2;
        const bool hasMeshTier = SUCCEEDED(m_dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &opts7, sizeof(opts7))) &&
                                 (opts7.MeshShaderTier >= D3D12_MESH_SHADER_TIER_1);
        const bool hasCmd6 = SUCCEEDED(m_cmd->QueryInterface(__uuidof(ID3D12GraphicsCommandList6), (void**)&m_cmd6)) && m_cmd6;

        if (hasDev2 && hasMeshTier && hasCmd6) {
            D3D12_DESCRIPTOR_RANGE atlasRange{};
            atlasRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            atlasRange.NumDescriptors = 1;
            atlasRange.BaseShaderRegister = 0; // t0

            D3D12_DESCRIPTOR_RANGE meshSrvRange{};
            meshSrvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            meshSrvRange.NumDescriptors = 4;
            meshSrvRange.BaseShaderRegister = 2; // t2..t5

            D3D12_ROOT_PARAMETER mParams[4]{};
            mParams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            mParams[0].Descriptor.ShaderRegister = 0; // b0 FrameCB
            mParams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

            mParams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            mParams[1].Descriptor.ShaderRegister = 2; // b2 BoneCB
            mParams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

            mParams[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            mParams[2].DescriptorTable = { 1, &atlasRange };
            mParams[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

            mParams[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            mParams[3].DescriptorTable = { 1, &meshSrvRange };
            mParams[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

            D3D12_STATIC_SAMPLER_DESC samp{};
            samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            samp.MaxLOD = D3D12_FLOAT32_MAX;
            samp.ShaderRegister = 0;
            samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_ROOT_SIGNATURE_DESC mRsd{};
            mRsd.NumParameters = 4;
            mRsd.pParameters = mParams;
            mRsd.NumStaticSamplers = 1;
            mRsd.pStaticSamplers = &samp;
            mRsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

            ID3DBlob* mSigBlob = nullptr;
            ID3DBlob* mErrBlob = nullptr;
            HRESULT mHr = D3D12SerializeRootSignature(&mRsd, D3D_ROOT_SIGNATURE_VERSION_1, &mSigBlob, &mErrBlob);
            if (mErrBlob) mErrBlob->Release();
            if (SUCCEEDED(mHr) && mSigBlob) {
                mHr = m_dev->CreateRootSignature(0, mSigBlob->GetBufferPointer(), mSigBlob->GetBufferSize(),
                                                 __uuidof(ID3D12RootSignature), (void**)&m_meshRootSig);
                mSigBlob->Release();
            }

            if (SUCCEEDED(mHr) && m_meshRootSig) {
                struct MeshPsoStream {
                    PsoSubobj<ID3D12RootSignature*,     D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE>        rootSig;
                    PsoSubobj<D3D12_SHADER_BYTECODE,    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS>                    as;
                    PsoSubobj<D3D12_SHADER_BYTECODE,    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS>                    ms;
                    PsoSubobj<D3D12_SHADER_BYTECODE,    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS>                    ps;
                    PsoSubobj<D3D12_RASTERIZER_DESC,    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER>            rast;
                    PsoSubobj<D3D12_BLEND_DESC,         D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND>                 blend;
                    PsoSubobj<UINT,                     D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK>           sampleMask;
                    PsoSubobj<D3D12_DEPTH_STENCIL_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL>         ds;
                    PsoSubobj<D3D12_RT_FORMAT_ARRAY,    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS> rtvFmts;
                    PsoSubobj<DXGI_FORMAT,              D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT>  dsvFmt;
                    PsoSubobj<DXGI_SAMPLE_DESC,         D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC>           sampleDesc;
                } stream{};

                const bool useSm69 = (m_smTier == SmTier::Sm69);
                stream.rootSig.value = m_meshRootSig;
                stream.as.value = useSm69 ? D3D12_SHADER_BYTECODE{ kDxil_AS_Nagi,           kDxil_AS_Nagi_Size }
                                          : D3D12_SHADER_BYTECODE{ kDxil_SM68_AS_Nagi,      kDxil_SM68_AS_Nagi_Size };
                stream.ms.value = useSm69 ? D3D12_SHADER_BYTECODE{ kDxil_MS_Nagi,           kDxil_MS_Nagi_Size }
                                          : D3D12_SHADER_BYTECODE{ kDxil_SM68_MS_Nagi,      kDxil_SM68_MS_Nagi_Size };
                stream.ps.value = useSm69 ? D3D12_SHADER_BYTECODE{ kDxil_PS_Nagi_SM69,      kDxil_PS_Nagi_SM69_Size }
                                          : D3D12_SHADER_BYTECODE{ kDxil_SM68_PS_Nagi_SM69, kDxil_SM68_PS_Nagi_SM69_Size };

                stream.rast.value.FillMode = D3D12_FILL_MODE_SOLID;
                stream.rast.value.CullMode = D3D12_CULL_MODE_NONE;
                stream.rast.value.FrontCounterClockwise = TRUE;
                stream.rast.value.DepthClipEnable = TRUE;

                stream.blend.value.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
                stream.sampleMask.value = 0xFFFFFFFFu;

                stream.ds.value.DepthEnable = TRUE;
                stream.ds.value.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
                stream.ds.value.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;

                stream.rtvFmts.value.NumRenderTargets = 1;
                stream.rtvFmts.value.RTFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
                stream.dsvFmt.value = DXGI_FORMAT_D32_FLOAT;
                stream.sampleDesc.value = { 1, 0 };

                D3D12_PIPELINE_STATE_STREAM_DESC streamDesc{};
                streamDesc.SizeInBytes = sizeof(stream);
                streamDesc.pPipelineStateSubobjectStream = &stream;

                if (SUCCEEDED(dev2->CreatePipelineState(&streamDesc, __uuidof(ID3D12PipelineState), (void**)&m_psoNagiMesh)) &&
                    m_psoNagiMesh) {
                    m_meshPipelineReady = true;
                }
            }
        }

        if (!m_meshPipelineReady) {
            SafeRel12(m_psoNagiMesh);
            SafeRel12(m_meshRootSig);
            SafeRel12(m_cmd6);
        }
        SafeRel12(dev2);
    }

    // Timestamp query heap plus one readback slot per in-flight frame (created only when --gpu-passes is set)
    bool CreatePassTimers(std::string& outError) {
        if (!m_passLog) return true;
        UINT64 freq = 0;
        if (FAILED(m_queue->GetTimestampFrequency(&freq)) || freq == 0) {
            outError = "ID3D12CommandQueue::GetTimestampFrequency failed (no GPU pass timers)";
            return false;
        }
        m_tsToUs = 1e6 / (double)freq;

        D3D12_QUERY_HEAP_DESC qhd{};
        qhd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        qhd.Count = kFrames * kGpuStampCount;
        if (FAILED(m_dev->CreateQueryHeap(&qhd, __uuidof(ID3D12QueryHeap), (void**)&m_tsHeap))) {
            outError = "CreateQueryHeap(TIMESTAMP) failed";
            return false;
        }
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        const D3D12_RESOURCE_DESC rd = MakeBufferDesc((UINT64)kFrames * kGpuStampCount * sizeof(uint64_t));
        if (FAILED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                  __uuidof(ID3D12Resource), (void**)&m_tsReadback))) {
            outError = "CreateCommittedResource(timestamp readback) failed";
            return false;
        }
        return true;
    }

    void Stamp(uint32_t fi, uint32_t stampIdx) {
        if (!m_tsHeap || m_tsSuppress) return;
        m_cmd->EndQuery(m_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, fi * kGpuStampCount + stampIdx);
    }

    void Stamp(uint32_t fi, GpuPass p) { Stamp(fi, GpuStampIndex(p)); }

    void CollectPassTimes(uint32_t fi) {
        if (!m_tsHeap || !m_tsPending[fi]) return;
        m_tsPending[fi] = false;
        const UINT64 base = (UINT64)fi * kGpuStampCount * sizeof(uint64_t);
        D3D12_RANGE readRange{ (SIZE_T)base, (SIZE_T)(base + kGpuStampCount * sizeof(uint64_t)) };
        void* mapped = nullptr;
        if (FAILED(m_tsReadback->Map(0, &readRange, &mapped)) || !mapped) {
            m_passLog->NoteDropped();
            return;
        }
        const uint64_t* ticks = (const uint64_t*)((const uint8_t*)mapped + base);
        double us[kGpuPassCount]{};
        bool ok = true;
        for (uint32_t i = 0; i < kGpuPassCount; ++i) {
            if (ticks[i + 1] < ticks[i]) { ok = false; break; }
            us[i] = (double)(ticks[i + 1] - ticks[i]) * m_tsToUs;
        }
        const double frameUs = ok ? (double)(ticks[kGpuStampCount - 1] - ticks[0]) * m_tsToUs : 0.0;
        D3D12_RANGE noWrite{ 0, 0 };
        m_tsReadback->Unmap(0, &noWrite);
        if (ok) m_passLog->AddFrame(m_tsFrameIdx[fi], m_tsScene[fi], us, frameUs);
        else    m_passLog->NoteDropped();
    }

    void EnsureReadback(D3D12_PLACED_SUBRESOURCE_FOOTPRINT& outFp) {
        D3D12_RESOURCE_DESC backDesc = m_back[0]->GetDesc();
        UINT64 totalBytes = 0;
        m_dev->GetCopyableFootprints(&backDesc, 0, 1, 0, &outFp, nullptr, nullptr, &totalBytes);
        if (m_readback) return;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        const D3D12_RESOURCE_DESC rd = MakeBufferDesc(totalBytes);
        m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST,
                                       nullptr, __uuidof(ID3D12Resource), (void**)&m_readback);
    }

    bool BuildPsos(std::string& outError) {
        enum class BlendKind { Opaque, Additive, AdditiveRgb, Alpha, AlphaRgb, FloorAlpha };

        const D3D12_INPUT_ELEMENT_DESC ied[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,   0 },
            { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,   0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,   0 },
            { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
        };

        const D3D12_INPUT_ELEMENT_DESC nagiIed[] = {
            { "POSITION",     0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "NORMAL",       0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD",     0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "COLOR",        0, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT,   0, 36, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "BLENDWEIGHT",  0, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 40, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD",     1, DXGI_FORMAT_R8G8B8A8_UINT,   0, 44, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        };

        auto makePso = [&](const uint8_t* vs, size_t vsSz, const uint8_t* ps, size_t psSz,
                           const D3D12_INPUT_ELEMENT_DESC* layout, UINT layoutCount,
                           D3D12_CULL_MODE cull, bool depthEnable, bool depthWrite,
                           BlendKind blend, DXGI_FORMAT rtvFmt, ID3D12PipelineState*& outPso) -> bool {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
            d.pRootSignature = m_rootSig;
            d.VS = { vs, vsSz };
            d.PS = { ps, psSz };
            if (layout && layoutCount > 0) {
                d.InputLayout = { layout, layoutCount };
            }
            d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            d.RasterizerState.CullMode = cull;
            d.RasterizerState.FrontCounterClockwise = TRUE;
            d.RasterizerState.DepthClipEnable = TRUE;

            const UINT8 kRgbOnly = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
            d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            if (blend == BlendKind::Additive || blend == BlendKind::AdditiveRgb) {
                d.BlendState.RenderTarget[0].BlendEnable = TRUE;
                d.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
                d.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ONE;
                d.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
                d.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
                d.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ONE;
                d.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
                if (blend == BlendKind::AdditiveRgb) d.BlendState.RenderTarget[0].RenderTargetWriteMask = kRgbOnly;
            } else if (blend == BlendKind::Alpha || blend == BlendKind::AlphaRgb || blend == BlendKind::FloorAlpha) {
                d.BlendState.RenderTarget[0].BlendEnable = TRUE;
                d.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
                d.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
                d.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
                d.BlendState.RenderTarget[0].SrcBlendAlpha = (blend == BlendKind::FloorAlpha) ? D3D12_BLEND_ZERO : D3D12_BLEND_ONE;
                d.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
                d.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
                if (blend == BlendKind::AlphaRgb) d.BlendState.RenderTarget[0].RenderTargetWriteMask = kRgbOnly;
            }
            d.DepthStencilState.DepthEnable = depthEnable ? TRUE : FALSE;
            d.DepthStencilState.DepthWriteMask = depthWrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
            d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            d.SampleMask = 0xFFFFFFFFu;
            d.NumRenderTargets = 1;
            d.RTVFormats[0] = rtvFmt;
            d.DSVFormat = depthEnable ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
            d.SampleDesc.Count = 1;
            return SUCCEEDED(m_dev->CreateGraphicsPipelineState(&d, __uuidof(ID3D12PipelineState), (void**)&outPso));
        };

        auto makeShadowPso = [&](const uint8_t* vs, size_t vsSz, const uint8_t* ps, size_t psSz,
                                 ID3D12PipelineState*& outPso) -> bool {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
            d.pRootSignature = m_rootSig;
            d.VS = { vs, vsSz };
            d.PS = { ps, psSz };
            d.InputLayout = { ied, 7 };
            d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            d.RasterizerState.FrontCounterClockwise = TRUE;
            d.RasterizerState.DepthClipEnable = TRUE;
            d.RasterizerState.SlopeScaledDepthBias = 1.5f;
            d.DepthStencilState.DepthEnable = TRUE;
            d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
            d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            d.SampleMask = 0xFFFFFFFFu;
            d.NumRenderTargets = 0;
            d.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
            d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
            d.SampleDesc.Count = 1;
            return SUCCEEDED(m_dev->CreateGraphicsPipelineState(&d, __uuidof(ID3D12PipelineState), (void**)&outPso));
        };

        // 1. Concert PSOs (m_psoSceneMirror strictly R16G16B16A16_FLOAT)
        if (!makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_Sky, kDxbc_PS_Sky_Size,
                     nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoSky) ||
            !makePso(kDxbc_VS_Scene, kDxbc_VS_Scene_Size, kDxbc_PS_Scene, kDxbc_PS_Scene_Size,
                     ied, 7, D3D12_CULL_MODE_BACK, true, true, BlendKind::FloorAlpha, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoFloor) ||
            !makePso(kDxbc_VS_Scene, kDxbc_VS_Scene_Size, kDxbc_PS_Scene, kDxbc_PS_Scene_Size,
                     ied, 7, D3D12_CULL_MODE_BACK, true, true, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoScene) ||
            !makePso(kDxbc_VS_Scene, kDxbc_VS_Scene_Size, kDxbc_PS_Scene, kDxbc_PS_Scene_Size,
                     ied, 7, D3D12_CULL_MODE_FRONT, true, true, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoSceneMirror) ||
            !makePso(kDxbc_VS_Scene, kDxbc_VS_Scene_Size, kDxbc_PS_Scene, kDxbc_PS_Scene_Size,
                     ied, 7, D3D12_CULL_MODE_FRONT, true, false, BlendKind::AlphaRgb, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoGlassBack) ||
            !makePso(kDxbc_VS_Scene, kDxbc_VS_Scene_Size, kDxbc_PS_Scene, kDxbc_PS_Scene_Size,
                     ied, 7, D3D12_CULL_MODE_BACK, true, false, BlendKind::AlphaRgb, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoGlassFront) ||
            !makePso(kDxbc_VS_Scene, kDxbc_VS_Scene_Size, kDxbc_PS_Scene, kDxbc_PS_Scene_Size,
                     ied, 7, D3D12_CULL_MODE_NONE, true, false, BlendKind::AdditiveRgb, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoVolumetric) ||
            !makePso(kDxbc_VS_Nagi, kDxbc_VS_Nagi_Size, kDxbc_PS_Nagi, kDxbc_PS_Nagi_Size,
                     nagiIed, 7, D3D12_CULL_MODE_NONE, true, true, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoNagi) ||
            !makePso(kDxbc_VS_Particles, kDxbc_VS_Particles_Size, kDxbc_PS_Particles, kDxbc_PS_Particles_Size,
                     ied, 7, D3D12_CULL_MODE_NONE, true, false, BlendKind::AdditiveRgb, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoParticles)) {
            outError = "CreateGraphicsPipelineState(Concert) failed";
            return false;
        }

        // 2. World (S1..S6) PSOs (separate HDR vs R11G11B10_FLOAT mirror PSOs + PS_WorldRoad)
        if (!makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_WorldSky, kDxbc_PS_WorldSky_Size,
                     nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoWorldSky) ||
            !makePso(kDxbc_VS_WorldScene, kDxbc_VS_WorldScene_Size, kDxbc_PS_WorldScene, kDxbc_PS_WorldScene_Size,
                     ied, 7, D3D12_CULL_MODE_BACK, true, true, BlendKind::FloorAlpha, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoWorldFloor) ||
            !makePso(kDxbc_VS_WorldScene, kDxbc_VS_WorldScene_Size, kDxbc_PS_WorldRoad, kDxbc_PS_WorldRoad_Size,
                     ied, 7, D3D12_CULL_MODE_BACK, true, true, BlendKind::FloorAlpha, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoWorldRoad) ||
            !makePso(kDxbc_VS_WorldScene, kDxbc_VS_WorldScene_Size, kDxbc_PS_WorldScene, kDxbc_PS_WorldScene_Size,
                     ied, 7, D3D12_CULL_MODE_BACK, true, true, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoWorldScene) ||
            (m_observation.gpu &&
             !makePso(kDxil_Vrs_VS_WorldScene, kDxil_Vrs_VS_WorldScene_Size,
                      kDxil_Vrs_PS_Observe, kDxil_Vrs_PS_Observe_Size,
                      ied, 7, D3D12_CULL_MODE_BACK, true, true, BlendKind::Opaque,
                      DXGI_FORMAT_R16G16B16A16_FLOAT, m_observePso)) ||
            !makePso(kDxbc_VS_WorldScene, kDxbc_VS_WorldScene_Size, kDxbc_PS_WorldScene, kDxbc_PS_WorldScene_Size,
                     ied, 7, D3D12_CULL_MODE_FRONT, true, true, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoWorldMirrorHdr) ||
            !makePso(kDxbc_VS_WorldScene, kDxbc_VS_WorldScene_Size, kDxbc_PS_WorldScene, kDxbc_PS_WorldScene_Size,
                     ied, 7, D3D12_CULL_MODE_FRONT, true, true, BlendKind::Opaque, DXGI_FORMAT_R11G11B10_FLOAT, m_psoWorldMirrorRoad) ||
            !makePso(kDxbc_VS_WorldScene, kDxbc_VS_WorldScene_Size, kDxbc_PS_WorldScene, kDxbc_PS_WorldScene_Size,
                     ied, 7, D3D12_CULL_MODE_FRONT, true, false, BlendKind::AlphaRgb, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoWorldGlassBack) ||
            !makePso(kDxbc_VS_WorldScene, kDxbc_VS_WorldScene_Size, kDxbc_PS_WorldScene, kDxbc_PS_WorldScene_Size,
                     ied, 7, D3D12_CULL_MODE_BACK, true, false, BlendKind::AlphaRgb, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoWorldGlassFront) ||
            !makePso(kDxbc_VS_WorldScene, kDxbc_VS_WorldScene_Size, kDxbc_PS_WorldScene, kDxbc_PS_WorldScene_Size,
                     ied, 7, D3D12_CULL_MODE_NONE, true, false, BlendKind::AdditiveRgb, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoWorldVolumetric) ||
            !makePso(kDxbc_VS_WorldParticles, kDxbc_VS_WorldParticles_Size, kDxbc_PS_WorldParticles, kDxbc_PS_WorldParticles_Size,
                     ied, 7, D3D12_CULL_MODE_NONE, true, false, BlendKind::AdditiveRgb, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoWorldParticles)) {
            outError = "CreateGraphicsPipelineState(World) failed";
            return false;
        }

        // 3. Base SM 5.0 Bloom / Flare Extract & Blur PSOs
        auto makeBloomBlur = [&]() {
            auto makeBlur = [&](const uint8_t* ps, size_t size, ID3D12PipelineState*& pso) {
                return makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, ps, size, nullptr, 0,
                               D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, pso);
            };
            if (m_cfg.compactBloom) {
                return makeBlur(kDxbc_PS_CompactH1, kDxbc_PS_CompactH1_Size, m_bloomBlur[0].horizontal) &&
                       makeBlur(kDxbc_PS_CompactV1, kDxbc_PS_CompactV1_Size, m_bloomBlur[0].vertical) &&
                       makeBlur(kDxbc_PS_CompactH2, kDxbc_PS_CompactH2_Size, m_bloomBlur[1].horizontal) &&
                       makeBlur(kDxbc_PS_CompactV2, kDxbc_PS_CompactV2_Size, m_bloomBlur[1].vertical);
            }
            return makeBlur(kDxbc_PS_BloomBlurH, kDxbc_PS_BloomBlurH_Size, m_bloomBlur[0].horizontal) &&
                   makeBlur(kDxbc_PS_BloomBlurV, kDxbc_PS_BloomBlurV_Size, m_bloomBlur[0].vertical);
        };
        if (!makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_BloomExtract, kDxbc_PS_BloomExtract_Size,
                     nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoExtract) ||
            !makeBloomBlur() ||
            !makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_FlareExtract, kDxbc_PS_FlareExtract_Size,
                     nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoFlareExtract) ||
            !makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_AnamorphicBlurH, kDxbc_PS_AnamorphicBlurH_Size,
                     nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoAnamBlurH)) {
            outError = "CreateGraphicsPipelineState(Bloom/Flare) failed";
            return false;
        }

        // 4. Optical Post + Display Composite + Shadow PSOs: SM 6.9 -> SM 6.8 -> SM 5.0 DXBC fallback
        auto tryModernTier = [&](bool useSm69) -> bool {
            const uint8_t* vs      = useSm69 ? kDxil_VS_Fullscreen_SM69                  : kDxil_SM68_VS_Fullscreen_SM69;
            const size_t   vsSz    = useSm69 ? kDxil_VS_Fullscreen_SM69_Size             : kDxil_SM68_VS_Fullscreen_SM69_Size;
            const uint8_t* sH      = useSm69 ? kDxil_PS_SSSS_H_SM69                      : kDxil_SM68_PS_SSSS_H_SM69;
            const size_t   sHSz    = useSm69 ? kDxil_PS_SSSS_H_SM69_Size                 : kDxil_SM68_PS_SSSS_H_SM69_Size;
            const uint8_t* sV      = useSm69 ? kDxil_PS_SSSS_V_SM69                      : kDxil_SM68_PS_SSSS_V_SM69;
            const size_t   sVSz    = useSm69 ? kDxil_PS_SSSS_V_SM69_Size                 : kDxil_SM68_PS_SSSS_V_SM69_Size;
            const uint8_t* dofC    = useSm69 ? kDxil_PS_OpticsDofMotion_Concert_SM69     : kDxil_SM68_PS_OpticsDofMotion_Concert_SM69;
            const size_t   dofCSz  = useSm69 ? kDxil_PS_OpticsDofMotion_Concert_SM69_Size: kDxil_SM68_PS_OpticsDofMotion_Concert_SM69_Size;
            const uint8_t* dofW    = useSm69 ? kDxil_PS_OpticsDofMotion_World_SM69       : kDxil_SM68_PS_OpticsDofMotion_World_SM69;
            const size_t   dofWSz  = useSm69 ? kDxil_PS_OpticsDofMotion_World_SM69_Size  : kDxil_SM68_PS_OpticsDofMotion_World_SM69_Size;
            const uint8_t* ana     = useSm69 ? kDxil_PS_AnamorphicGhosts_SM69            : kDxil_SM68_PS_AnamorphicGhosts_SM69;
            const size_t   anaSz   = useSm69 ? kDxil_PS_AnamorphicGhosts_SM69_Size       : kDxil_SM68_PS_AnamorphicGhosts_SM69_Size;
            const uint8_t* compC   = useSm69 ? kDxil_PS_Composite_Concert_SM69           : kDxil_SM68_PS_Composite_Concert_SM69;
            const size_t   compCSz = useSm69 ? kDxil_PS_Composite_Concert_SM69_Size      : kDxil_SM68_PS_Composite_Concert_SM69_Size;
            const uint8_t* compW   = useSm69 ? kDxil_PS_Composite_World_SM69             : kDxil_SM68_PS_Composite_World_SM69;
            const size_t   compWSz = useSm69 ? kDxil_PS_Composite_World_SM69_Size        : kDxil_SM68_PS_Composite_World_SM69_Size;
            const uint8_t* simpleW = useSm69 ? kDxil_PS_Composite_WorldSimple_SM69       : kDxil_SM68_PS_Composite_WorldSimple_SM69;
            const size_t   simpleWSz = useSm69 ? kDxil_PS_Composite_WorldSimple_SM69_Size  : kDxil_SM68_PS_Composite_WorldSimple_SM69_Size;
            const uint8_t* shVs    = useSm69 ? kDxil_VS_Shadow_SM69                      : kDxil_SM68_VS_Shadow_SM69;
            const size_t   shVsSz  = useSm69 ? kDxil_VS_Shadow_SM69_Size                 : kDxil_SM68_VS_Shadow_SM69_Size;
            const uint8_t* shPs    = useSm69 ? kDxil_PS_Shadow_SM69                      : kDxil_SM68_PS_Shadow_SM69;
            const size_t   shPsSz  = useSm69 ? kDxil_PS_Shadow_SM69_Size                 : kDxil_SM68_PS_Shadow_SM69_Size;

            if (makePso(vs, vsSz, sH, sHSz,
                        nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoSsssH) &&
                makePso(vs, vsSz, sV, sVSz,
                        nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoSsssV) &&
                makePso(vs, vsSz, dofC, dofCSz,
                        nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoDofMotionConcert) &&
                makePso(vs, vsSz, dofW, dofWSz,
                        nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoDofMotionWorld) &&
                makePso(vs, vsSz, ana, anaSz,
                        nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoAnamGhosts) &&
                makePso(vs, vsSz, compC, compCSz,
                        nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_B8G8R8A8_UNORM, m_psoCompositeConcert) &&
                makePso(vs, vsSz, compW, compWSz,
                        nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_B8G8R8A8_UNORM, m_psoCompositeWorld) &&
                makeShadowPso(shVs, shVsSz, shPs, shPsSz, m_psoShadow)) {
                // An optional composite must not downgrade the other post effects.
                makePso(vs, vsSz, simpleW, simpleWSz, nullptr, 0, D3D12_CULL_MODE_NONE, false, false,
                        BlendKind::Opaque, DXGI_FORMAT_B8G8R8A8_UNORM, m_psoCompositeWorldSimple);
                return true;
            }
            SafeRel12(m_psoSsssH);
            SafeRel12(m_psoSsssV);
            SafeRel12(m_psoDofMotionConcert);
            SafeRel12(m_psoDofMotionWorld);
            SafeRel12(m_psoAnamGhosts);
            SafeRel12(m_psoCompositeConcert);
            SafeRel12(m_psoCompositeWorld);
            SafeRel12(m_psoShadow);
            return false;
        };

        m_sm6xPostActive = false;
        if (m_smTier == SmTier::Sm69) {
            if (tryModernTier(true)) {
                m_sm6xPostActive = true;
            } else if (tryModernTier(false)) {
                m_smTier = SmTier::Sm68;
                m_sm6xPostActive = true;
            } else {
                m_smTier = SmTier::Sm50;
            }
        } else if (m_smTier == SmTier::Sm68) {
            if (tryModernTier(false)) {
                m_sm6xPostActive = true;
            } else {
                m_smTier = SmTier::Sm50;
            }
        }

        if (!m_sm6xPostActive) {
            if (!makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_SSSS_H, kDxbc_PS_SSSS_H_Size,
                         nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoSsssH) ||
                !makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_SSSS_V, kDxbc_PS_SSSS_V_Size,
                         nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoSsssV) ||
                !makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_OpticsDofMotion_Concert, kDxbc_PS_OpticsDofMotion_Concert_Size,
                         nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoDofMotionConcert) ||
                !makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_OpticsDofMotion_World, kDxbc_PS_OpticsDofMotion_World_Size,
                         nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoDofMotionWorld) ||
                !makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_AnamorphicGhosts, kDxbc_PS_AnamorphicGhosts_Size,
                         nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_R16G16B16A16_FLOAT, m_psoAnamGhosts) ||
                !makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_Composite_Concert, kDxbc_PS_Composite_Concert_Size,
                         nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_B8G8R8A8_UNORM, m_psoCompositeConcert) ||
                !makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_Composite_World, kDxbc_PS_Composite_World_Size,
                         nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_B8G8R8A8_UNORM, m_psoCompositeWorld) ||
                !makeShadowPso(kDxbc_VS_Shadow, kDxbc_VS_Shadow_Size, kDxbc_PS_Shadow, kDxbc_PS_Shadow_Size, m_psoShadow)) {
                outError = "CreateGraphicsPipelineState(optical post / shadow) failed";
                return false;
            }
            makePso(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, kDxbc_PS_Composite_WorldSimple, kDxbc_PS_Composite_WorldSimple_Size,
                    nullptr, 0, D3D12_CULL_MODE_NONE, false, false, BlendKind::Opaque, DXGI_FORMAT_B8G8R8A8_UNORM, m_psoCompositeWorldSimple);
        }
        if (!m_psoCompositeWorldSimple)
            std::fprintf(stderr, "  [D3D12] Using the full World composite because the simple pipeline failed to load.\n");
        return true;
    }

    // Config, GPU identity, and timings
    BenchConfig m_cfg{};
    std::string m_gpuName;
    uint32_t    m_vendorId = 0;
    uint32_t    m_deviceId = 0;
    std::string m_lastError;
    double      m_initLoadMs = 0.0;
    double      m_lastSwitchUploadMs = 0.0;
    FrameTimes  m_times{};

    // Crowd state
    CrowdSim*         m_crowd = nullptr;
    const CrowdFrame* m_crowdFrame = nullptr;
    CrowdD3D12        m_crowdDraws;

    // Dimensions & state flags
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    uint32_t m_halfW = 0;
    uint32_t m_halfH = 0;
    uint32_t m_cubeSize = 384;
    bool     m_allowTearing = false;
    bool     m_cubeReady = false;
    bool     m_sceneLoaded = false;
    bool     m_usesRoadFilter = false;
    bool     m_usesShadowPass = false;
    bool     m_usesStreetStream = false;
    bool     m_studioLoaded = false;
    uint32_t m_offscreenIdx = 0;

    // Persistent device, swapchain, and descriptor heaps
    ID3D12Device*         m_dev = nullptr;
    ID3D12CommandQueue*   m_queue = nullptr;
    IDXGISwapChain3*      m_swap = nullptr;
    ID3D12DescriptorHeap* m_rtvHeap = nullptr;
    ID3D12DescriptorHeap* m_dsvHeap = nullptr;
    ID3D12DescriptorHeap* m_srvHeap = nullptr;
    uint32_t              m_rtvStride = 0;
    uint32_t              m_dsvStride = 0;
    uint32_t              m_srvStride = 0;

    // Persistent shared render targets & depth targets
    ID3D12Resource* m_back[kSwapBuffers]{};
    ID3D12Resource* m_sceneHdr = nullptr;
    ID3D12Resource* m_postHdrA = nullptr;
    ID3D12Resource* m_postHdrB = nullptr;
    ID3D12Resource* m_bloomA = nullptr;
    ID3D12Resource* m_bloomB = nullptr;
    ID3D12Resource* m_flareA = nullptr;
    ID3D12Resource* m_flareB = nullptr;
    ID3D12Resource* m_depth = nullptr;
    ID3D12Resource* m_envCube = nullptr;
    ID3D12Resource* m_cubeDepth = nullptr;
    ID3D12Resource* m_road = nullptr;
    ID3D12Resource* m_roadDepth = nullptr;
    ID3D12Resource* m_shadowMap = nullptr;
    ID3D12Resource* m_readback = nullptr;

    // Persistent root signatures & pre-compiled PSOs
    ID3D12RootSignature* m_rootSig = nullptr;

    // Concert PSOs
    ID3D12PipelineState* m_psoSky = nullptr;
    ID3D12PipelineState* m_psoFloor = nullptr;
    ID3D12PipelineState* m_psoScene = nullptr;
    ID3D12PipelineState* m_psoSceneMirror = nullptr; // strictly R16G16B16A16_FLOAT
    ID3D12PipelineState* m_psoGlassBack = nullptr;
    ID3D12PipelineState* m_psoGlassFront = nullptr;
    ID3D12PipelineState* m_psoVolumetric = nullptr;
    ID3D12PipelineState* m_psoNagi = nullptr;
    ID3D12PipelineState* m_psoParticles = nullptr;

    // World (S1..S6) + Shadow PSOs
    ID3D12PipelineState* m_psoWorldSky = nullptr;
    ID3D12PipelineState* m_psoWorldFloor = nullptr;
    ID3D12PipelineState* m_psoWorldRoad = nullptr;
    ID3D12PipelineState* m_psoWorldScene = nullptr;
    ID3D12PipelineState* m_psoWorldMirrorHdr = nullptr;  // R16G16B16A16_FLOAT
    ID3D12PipelineState* m_psoWorldMirrorRoad = nullptr; // R11G11B10_FLOAT
    ID3D12PipelineState* m_psoWorldGlassBack = nullptr;
    ID3D12PipelineState* m_psoWorldGlassFront = nullptr;
    ID3D12PipelineState* m_psoWorldVolumetric = nullptr;
    ID3D12PipelineState* m_psoWorldParticles = nullptr;
    ID3D12PipelineState* m_psoShadow = nullptr;

    // Post-processing & display PSOs
    ID3D12PipelineState* m_psoExtract = nullptr;
    struct BloomBlurPsos {
        ID3D12PipelineState* horizontal = nullptr;
        ID3D12PipelineState* vertical = nullptr;
    };
    BloomBlurPsos m_bloomBlur[2]{}; // Normal and VRS draws reuse the first pair.
    ID3D12PipelineState* m_psoSsssH = nullptr;
    ID3D12PipelineState* m_psoSsssV = nullptr;
    ID3D12PipelineState* m_psoDofMotionConcert = nullptr;
    ID3D12PipelineState* m_psoDofMotionWorld = nullptr;
    ID3D12PipelineState* m_psoFlareExtract = nullptr;
    ID3D12PipelineState* m_psoAnamBlurH = nullptr;
    ID3D12PipelineState* m_psoAnamGhosts = nullptr;
    ID3D12PipelineState* m_psoCompositeConcert = nullptr;
    ID3D12PipelineState* m_psoCompositeWorld = nullptr;
    ID3D12PipelineState* m_psoCompositeWorldSimple = nullptr;

    // Command execution & sync
    ID3D12CommandAllocator*    m_alloc[kFrames]{};
    ID3D12GraphicsCommandList* m_cmd = nullptr;
    ID3D12Fence*               m_fence = nullptr;
    HANDLE                     m_fenceEvent = nullptr;
    uint64_t                   m_fenceCounter = 0;
    uint64_t                   m_frameFenceVal[kFrames]{};
    uint64_t                   m_backFenceVal[kSwapBuffers]{};
    uint32_t                   m_frameCursor = 0;
    std::vector<ID3D12Resource*> m_retainedOnFailedDrain;

    // GPU pass timestamp queries
    GpuPassLog*      m_passLog = nullptr;
    ID3D12QueryHeap* m_tsHeap = nullptr;
    ID3D12Resource*  m_tsReadback = nullptr;
    double           m_tsToUs = 0.0;
    bool             m_tsSuppress = false;
    bool             m_tsPending[kFrames]{};
    uint32_t         m_tsFrameIdx[kFrames]{};
    const char*      m_tsScene[kFrames]{};
    uint32_t         m_passFrame = 0;

    // Persistent CB upload ring
    ID3D12Resource* m_cbUpload = nullptr;
    uint8_t*        m_cbPtr = nullptr;

    // Scene-specific buffers and textures (released & rebuilt in LoadScene)
    SceneGeometry            m_geom{};
    ID3D12Resource*          m_geomBuf = nullptr;
    D3D12_VERTEX_BUFFER_VIEW m_vbv{};
    D3D12_INDEX_BUFFER_VIEW  m_ibv{};
    D3D12_VERTEX_BUFFER_VIEW m_staticSolidInstVbv{};
    D3D12_VERTEX_BUFFER_VIEW m_partInstVbv{};

    ID3D12Resource* m_solidInstUpload = nullptr;
    uint8_t*        m_solidInstPtr = nullptr;
    size_t          m_solidInstCap = 0;
    size_t          m_solidInstStride = 0;

    ID3D12Resource* m_streetTex = nullptr;
    ID3D12Resource* m_streetStageUpload = nullptr;
    uint8_t*        m_streetStagePtr = nullptr;

    ID3D12Resource* m_motionBuf = nullptr;
    uint8_t*        m_motionPtr = nullptr;

    ID3D12Resource*          m_nagiGeomBuf = nullptr;
    ID3D12Resource*          m_nagiAtlas = nullptr;
    D3D12_VERTEX_BUFFER_VIEW m_nagiVbv{};
    D3D12_INDEX_BUFFER_VIEW  m_nagiIbv{};
    uint32_t                 m_nagiIndexCount = 0;

    // Scene MaterialBank GPU resources (t5..t14)
    ID3D12Resource* m_defaultShadowTex = nullptr;
    ID3D12Resource* m_matBaseTex = nullptr;
    ID3D12Resource* m_matNormalTex = nullptr;
    ID3D12Resource* m_matRoughTex = nullptr;
    ID3D12Resource* m_roomWindowsTex = nullptr;
    ID3D12Resource* m_skyTex = nullptr;
    ID3D12Resource* m_depthAoTex = nullptr;
    ID3D12Resource* m_foliageTex = nullptr;
    ID3D12Resource* m_screenReflTex = nullptr;
    ID3D12Resource* m_materialInfoBuf = nullptr;

    // Shader model tier & Mesh shader state
    SmTier                      m_smTier = SmTier::Sm50;
    bool                        m_sm6xPostActive = false;
    bool                        m_meshPipelineReady = false;
    bool                        m_meshletDataLoaded = false;
    uint32_t                    m_meshletGroups = 0;
    ID3D12GraphicsCommandList6* m_cmd6 = nullptr;
    ID3D12RootSignature*        m_meshRootSig = nullptr;
    ID3D12PipelineState*        m_psoNagiMesh = nullptr;
    ID3D12Resource*             m_meshletBuf = nullptr;
};

IBenchBackend* CreateD3D12Backend() { return new D3D12Backend(); }

} // namespace nagi
