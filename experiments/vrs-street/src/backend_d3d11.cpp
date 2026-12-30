/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bench_common.h"
#include "scene_desc.h"
#include "material_bank.h"
#include "api_validation.h"
#include "crowd_d3d11.h"
#include "gpu_passes.h"
#include "shaders_dxbc.h"

#include <d3d11.h>
#include <dxgi1_6.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace nagi {

template <typename T>
static void SafeRel(T*& p) {
    if (p) { p->Release(); p = nullptr; }
}

class D3D11Backend final : public IBenchBackend {
public:
    ~D3D11Backend() override { Shutdown(); }

    ApiKind GetApi() const override { return ApiKind::D3D11; }
    GpuInfo GetGpuInfo() const override { return m_gpuInfo; }
    bool UsedMeshShaders() const override { return false; }
    const char* ActiveShaderModel() const override { return "SM5.0"; }
    FrameTimes GetFrameTimes() const override { return m_times; }
    double GetInitLoadMs() const override { return m_initLoadMs; }
    double GetLastSwitchUploadMs() const override { return m_lastSwitchUploadMs; }
    const std::string& GetLastError() const override { return m_lastError; }

    void SetCrowd(CrowdSim* sim) override { m_crowd = sim; }
    void SetCrowdFrame(const CrowdFrame* frame) override { m_crowdFrame = frame; }
    void SetPassLog(GpuPassLog* log) override { m_passLog = log; }

    void FlushPassLog() override {
        DrainPendingPassTimes();
    }

    bool InitDevice(HWND hwnd, const BenchConfig& cfg, std::string& outError) override {
        const double initStart = CrowdNowMs();
        m_lastError.clear();
        m_gpuInfo = {};
        m_times = {};
        m_initLoadMs = 0.0;
        m_lastSwitchUploadMs = 0.0;

        m_cfg = cfg;
        m_width = cfg.width;
        m_height = cfg.height;
        m_halfW = std::max<uint32_t>(1u, m_width / 2u);
        m_halfH = std::max<uint32_t>(1u, m_height / 2u);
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

        // Check tearing support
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
                    m_gpuInfo.name = mb;
                    m_gpuInfo.vendorId = desc.VendorId;
                    m_gpuInfo.deviceId = desc.DeviceId;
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

        const D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        D3D_FEATURE_LEVEL flOut{};
        const UINT createFlags = cfg.validate ? D3D11_CREATE_DEVICE_DEBUG : 0u;
        HRESULT hr = D3D11CreateDevice(chosen, D3D_DRIVER_TYPE_UNKNOWN, nullptr, createFlags,
                                       fls, 2, D3D11_SDK_VERSION, &m_dev, &flOut, &m_ctx);
        chosen->Release();
        if (FAILED(hr) || !m_dev || !m_ctx) {
            factory->Release();
            return fail("D3D11CreateDevice failed");
        }

        // Backbuffer / swapchain
        if (!cfg.offscreen) {
            DXGI_SWAP_CHAIN_DESC1 scd{};
            scd.Width = m_width;
            scd.Height = m_height;
            scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            scd.SampleDesc.Count = 1;
            scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scd.BufferCount = 3;
            scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            scd.Flags = m_allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;

            IDXGISwapChain1* sc1 = nullptr;
            hr = factory->CreateSwapChainForHwnd(m_dev, hwnd, &scd, nullptr, nullptr, &sc1);
            factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
            if (FAILED(hr) || !sc1) {
                factory->Release();
                return fail("CreateSwapChainForHwnd failed");
            }
            m_swap = sc1;
            hr = m_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&m_backTex);
        } else {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = m_width;
            td.Height = m_height;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET;
            hr = m_dev->CreateTexture2D(&td, nullptr, &m_backTex);
        }
        factory->Release();
        if (FAILED(hr) || !m_backTex) {
            return fail("Failed to acquire D3D11 backbuffer");
        }
        if (FAILED(m_dev->CreateRenderTargetView(m_backTex, nullptr, &m_backRtv))) {
            return fail("CreateRenderTargetView(backbuffer) failed");
        }

        // Shared HDR, Post, Bloom, Flare, and Half-Res Road reflection render targets
        auto makeTarget = [&](uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                              ID3D11Texture2D*& tex, ID3D11RenderTargetView*& rtv,
                              ID3D11ShaderResourceView*& srv) -> bool {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w;
            td.Height = h;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = fmt;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &tex))) return false;
            if (FAILED(m_dev->CreateRenderTargetView(tex, nullptr, &rtv))) return false;
            if (FAILED(m_dev->CreateShaderResourceView(tex, nullptr, &srv))) return false;
            return true;
        };
        if (!makeTarget(m_width, m_height, DXGI_FORMAT_R16G16B16A16_FLOAT, m_sceneHdrTex, m_sceneHdrRtv, m_sceneHdrSrv) ||
            !makeTarget(m_width, m_height, DXGI_FORMAT_R16G16B16A16_FLOAT, m_postHdrATex, m_postHdrARtv, m_postHdrASrv) ||
            !makeTarget(m_width, m_height, DXGI_FORMAT_R16G16B16A16_FLOAT, m_postHdrBTex, m_postHdrBRtv, m_postHdrBSrv) ||
            !makeTarget(m_halfW, m_halfH,  DXGI_FORMAT_R16G16B16A16_FLOAT, m_bloomATex,   m_bloomARtv,   m_bloomASrv)   ||
            !makeTarget(m_halfW, m_halfH,  DXGI_FORMAT_R16G16B16A16_FLOAT, m_bloomBTex,   m_bloomBRtv,   m_bloomBSrv)   ||
            !makeTarget(m_halfW, m_halfH,  DXGI_FORMAT_R16G16B16A16_FLOAT, m_flareATex,   m_flareARtv,   m_flareASrv)   ||
            !makeTarget(m_halfW, m_halfH,  DXGI_FORMAT_R16G16B16A16_FLOAT, m_flareBTex,   m_flareBRtv,   m_flareBSrv)) {
            return fail("Failed to create shared HDR/Post/Bloom/Flare render targets");
        }

        // Main SRV-readable D32_FLOAT depth buffer
        {
            D3D11_TEXTURE2D_DESC dd{};
            dd.Width = m_width;
            dd.Height = m_height;
            dd.MipLevels = 1;
            dd.ArraySize = 1;
            dd.Format = DXGI_FORMAT_R32_TYPELESS;
            dd.SampleDesc.Count = 1;
            dd.Usage = D3D11_USAGE_DEFAULT;
            dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;

            D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{};
            dsvd.Format = DXGI_FORMAT_D32_FLOAT;
            dsvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;

            D3D11_SHADER_RESOURCE_VIEW_DESC dsrvd{};
            dsrvd.Format = DXGI_FORMAT_R32_FLOAT;
            dsrvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            dsrvd.Texture2D.MipLevels = 1;

            if (FAILED(m_dev->CreateTexture2D(&dd, nullptr, &m_depthTex)) ||
                FAILED(m_dev->CreateDepthStencilView(m_depthTex, &dsvd, &m_dsv)) ||
                FAILED(m_dev->CreateShaderResourceView(m_depthTex, &dsrvd, &m_depthSrv))) {
                return fail("Failed to create SRV-readable D32_FLOAT depth buffer");
            }
        }

        // Half-res road reflection target (R11G11B10_FLOAT + D32_FLOAT) shared across world scenes
        {
            D3D11_TEXTURE2D_DESC rdd{};
            rdd.Width = m_halfW;
            rdd.Height = m_halfH;
            rdd.MipLevels = 1;
            rdd.ArraySize = 1;
            rdd.Format = DXGI_FORMAT_D32_FLOAT;
            rdd.SampleDesc.Count = 1;
            rdd.Usage = D3D11_USAGE_DEFAULT;
            rdd.BindFlags = D3D11_BIND_DEPTH_STENCIL;

            if (!makeTarget(m_halfW, m_halfH, DXGI_FORMAT_R11G11B10_FLOAT, m_roadTex, m_roadRtv, m_roadSrv) ||
                FAILED(m_dev->CreateTexture2D(&rdd, nullptr, &m_roadDepthTex)) ||
                FAILED(m_dev->CreateDepthStencilView(m_roadDepthTex, nullptr, &m_roadDsv))) {
                return fail("Failed to create shared half-res road reflection targets");
            }
        }

        // Dynamic 6-face HDR reflection cubemap
        {
            D3D11_TEXTURE2D_DESC ctd{};
            ctd.Width = m_cubeSize;
            ctd.Height = m_cubeSize;
            ctd.MipLevels = 1;
            ctd.ArraySize = 6;
            ctd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            ctd.SampleDesc.Count = 1;
            ctd.Usage = D3D11_USAGE_DEFAULT;
            ctd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            ctd.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
            if (FAILED(m_dev->CreateTexture2D(&ctd, nullptr, &m_envCubeTex))) {
                return fail("Failed to create D3D11 reflection cubemap");
            }
            for (uint32_t f = 0; f < 6; ++f) {
                D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
                rtvd.Format = ctd.Format;
                rtvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
                rtvd.Texture2DArray.MipSlice = 0;
                rtvd.Texture2DArray.FirstArraySlice = f;
                rtvd.Texture2DArray.ArraySize = 1;
                if (FAILED(m_dev->CreateRenderTargetView(m_envCubeTex, &rtvd, &m_envCubeRtv[f]))) {
                    return fail("Failed to create D3D11 cubemap face RTV");
                }
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
            srvd.Format = ctd.Format;
            srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
            srvd.TextureCube.MipLevels = 1;
            if (FAILED(m_dev->CreateShaderResourceView(m_envCubeTex, &srvd, &m_envCubeSrv))) {
                return fail("Failed to create D3D11 cubemap SRV");
            }

            D3D11_TEXTURE2D_DESC cdd{};
            cdd.Width = m_cubeSize;
            cdd.Height = m_cubeSize;
            cdd.MipLevels = 1;
            cdd.ArraySize = 1;
            cdd.Format = DXGI_FORMAT_D32_FLOAT;
            cdd.SampleDesc.Count = 1;
            cdd.Usage = D3D11_USAGE_DEFAULT;
            cdd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
            if (FAILED(m_dev->CreateTexture2D(&cdd, nullptr, &m_cubeDepthTex)) ||
                FAILED(m_dev->CreateDepthStencilView(m_cubeDepthTex, nullptr, &m_cubeDsv))) {
                return fail("Failed to create D3D11 cubemap depth buffer");
            }
        }

        // Pre-allocate screenshot readback texture if requested
        if (!cfg.screenshotPath.empty()) {
            if (!CreateReadbackTexture(outError)) {
                m_lastError = outError;
                return false;
            }
        }

        // Pre-create ALL Concert, World, and Post/Display DXBC shaders upfront (0 lazy shader creation)
        if (FAILED(m_dev->CreateVertexShader(kDxbc_VS_Fullscreen, kDxbc_VS_Fullscreen_Size, nullptr, &m_vsFull)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_Sky, kDxbc_PS_Sky_Size, nullptr, &m_psSky)) ||
            FAILED(m_dev->CreateVertexShader(kDxbc_VS_Scene, kDxbc_VS_Scene_Size, nullptr, &m_vsScene)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_Scene, kDxbc_PS_Scene_Size, nullptr, &m_psScene)) ||
            FAILED(m_dev->CreateVertexShader(kDxbc_VS_Nagi, kDxbc_VS_Nagi_Size, nullptr, &m_vsNagi)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_Nagi, kDxbc_PS_Nagi_Size, nullptr, &m_psNagi)) ||
            FAILED(m_dev->CreateVertexShader(kDxbc_VS_Particles, kDxbc_VS_Particles_Size, nullptr, &m_vsPart)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_Particles, kDxbc_PS_Particles_Size, nullptr, &m_psPart)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_WorldSky, kDxbc_PS_WorldSky_Size, nullptr, &m_psWorldSky)) ||
            FAILED(m_dev->CreateVertexShader(kDxbc_VS_WorldScene, kDxbc_VS_WorldScene_Size, nullptr, &m_vsWorldScene)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_WorldRoad, kDxbc_PS_WorldRoad_Size, nullptr, &m_psWorldRoad)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_WorldScene, kDxbc_PS_WorldScene_Size, nullptr, &m_psWorldScene)) ||
            FAILED(m_dev->CreateVertexShader(kDxbc_VS_WorldParticles, kDxbc_VS_WorldParticles_Size, nullptr, &m_vsWorldPart)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_WorldParticles, kDxbc_PS_WorldParticles_Size, nullptr, &m_psWorldPart)) ||
            FAILED(m_dev->CreateVertexShader(kDxbc_VS_Shadow, kDxbc_VS_Shadow_Size, nullptr, &m_vsShadow)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_Shadow, kDxbc_PS_Shadow_Size, nullptr, &m_psShadow)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_BloomExtract, kDxbc_PS_BloomExtract_Size, nullptr, &m_psExtract)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_BloomBlurH, kDxbc_PS_BloomBlurH_Size, nullptr, &m_psBlurH)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_BloomBlurV, kDxbc_PS_BloomBlurV_Size, nullptr, &m_psBlurV)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_SSSS_H, kDxbc_PS_SSSS_H_Size, nullptr, &m_psSsssH)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_SSSS_V, kDxbc_PS_SSSS_V_Size, nullptr, &m_psSsssV)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_OpticsDofMotion_Concert, kDxbc_PS_OpticsDofMotion_Concert_Size, nullptr, &m_psDofMotionConcert)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_OpticsDofMotion_World, kDxbc_PS_OpticsDofMotion_World_Size, nullptr, &m_psDofMotionWorld)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_FlareExtract, kDxbc_PS_FlareExtract_Size, nullptr, &m_psFlareExtract)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_AnamorphicBlurH, kDxbc_PS_AnamorphicBlurH_Size, nullptr, &m_psAnamBlurH)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_AnamorphicGhosts, kDxbc_PS_AnamorphicGhosts_Size, nullptr, &m_psAnamGhosts)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_Composite_Concert, kDxbc_PS_Composite_Concert_Size, nullptr, &m_psCompConcert)) ||
            FAILED(m_dev->CreatePixelShader(kDxbc_PS_Composite_World, kDxbc_PS_Composite_World_Size, nullptr, &m_psCompWorld))) {
            return fail("Create*Shader failed");
        }
        if (FAILED(m_dev->CreatePixelShader(kDxbc_PS_Composite_WorldSimple, kDxbc_PS_Composite_WorldSimple_Size,
                                            nullptr, &m_psCompWorldSimple))) {
            std::fprintf(stderr, "  [D3D11] Using the full World composite because the simple shader failed to load.\n");
        }

        // Input layout shared by VS_Scene, VS_Particles, VS_WorldScene, VS_WorldParticles, VS_Shadow
        const D3D11_INPUT_ELEMENT_DESC ied[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 24, D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        };
        if (FAILED(m_dev->CreateInputLayout(ied, 7, kDxbc_VS_Scene, kDxbc_VS_Scene_Size, &m_ilScene))) {
            return fail("CreateInputLayout(Scene) failed");
        }

        // Input layout for skinned Nagi Studio character (48-byte NagiVertex)
        const D3D11_INPUT_ELEMENT_DESC iedNagi[] = {
            { "POSITION",     0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "NORMAL",       0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD",     0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",        0, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT,   0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "BLENDWEIGHT",  0, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD",     1, DXGI_FORMAT_R8G8B8A8_UINT,   0, 44, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };
        if (FAILED(m_dev->CreateInputLayout(iedNagi, 7, kDxbc_VS_Nagi, kDxbc_VS_Nagi_Size, &m_ilNagi))) {
            return fail("CreateInputLayout(Nagi) failed");
        }

        // Shared constant buffers (b0=FrameCB 1024 B, b1=HudCB 512 B, b2=BoneCB 9472 B)
        if (!MakeBuffer(nullptr, sizeof(FrameCB), D3D11_BIND_CONSTANT_BUFFER,
                        D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, m_frameCb) ||
            !MakeBuffer(nullptr, sizeof(HudCB), D3D11_BIND_CONSTANT_BUFFER,
                        D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, m_hudCb) ||
            !MakeBuffer(nullptr, sizeof(BoneCB), D3D11_BIND_CONSTANT_BUFFER,
                        D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, m_boneCb)) {
            return fail("CreateBuffer(constant buffers) failed");
        }

        // Dynamic StructuredBuffer<MotionPair> gMotion : register(t4) (256 * 352 B = 90112 B)
        {
            static_assert(sizeof(nagi::vehicle::MotionPair) == 352u, "MotionPair stride must be 352 B");
            std::vector<nagi::vehicle::MotionPair> zeroMotion(kMaxMotionVehicles);
            D3D11_BUFFER_DESC mbd{};
            mbd.ByteWidth = (UINT)(kMaxMotionVehicles * sizeof(nagi::vehicle::MotionPair));
            mbd.Usage = D3D11_USAGE_DYNAMIC;
            mbd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            mbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            mbd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            mbd.StructureByteStride = (UINT)sizeof(nagi::vehicle::MotionPair);
            D3D11_SUBRESOURCE_DATA msd{};
            msd.pSysMem = zeroMotion.data();
            D3D11_SHADER_RESOURCE_VIEW_DESC msrvd{};
            msrvd.Format = DXGI_FORMAT_UNKNOWN;
            msrvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            msrvd.Buffer.FirstElement = 0;
            msrvd.Buffer.NumElements = kMaxMotionVehicles;
            if (FAILED(m_dev->CreateBuffer(&mbd, &msd, &m_motionBuf)) ||
                FAILED(m_dev->CreateShaderResourceView(m_motionBuf, &msrvd, &m_motionSrv))) {
                return fail("Failed to create dynamic MotionPair structured buffer");
            }
        }

        // Rasterizer states
        {
            D3D11_RASTERIZER_DESC rd{};
            rd.FillMode = D3D11_FILL_SOLID;
            rd.CullMode = D3D11_CULL_BACK;
            rd.FrontCounterClockwise = TRUE;
            rd.DepthClipEnable = TRUE;
            if (FAILED(m_dev->CreateRasterizerState(&rd, &m_rsCullBack))) {
                return fail("CreateRasterizerState(CullBack) failed");
            }
            rd.CullMode = D3D11_CULL_FRONT;
            if (FAILED(m_dev->CreateRasterizerState(&rd, &m_rsCullFront))) {
                return fail("CreateRasterizerState(CullFront) failed");
            }
            rd.CullMode = D3D11_CULL_NONE;
            if (FAILED(m_dev->CreateRasterizerState(&rd, &m_rsCullNone))) {
                return fail("CreateRasterizerState(CullNone) failed");
            }
            rd.CullMode = D3D11_CULL_BACK;
            rd.DepthBias = 100;
            rd.SlopeScaledDepthBias = 1.5f;
            if (FAILED(m_dev->CreateRasterizerState(&rd, &m_rsShadow))) {
                return fail("CreateRasterizerState(Shadow) failed");
            }
        }

        // Depth-stencil states
        {
            D3D11_DEPTH_STENCIL_DESC dsd{};
            dsd.DepthEnable = TRUE;
            dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
            dsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
            if (FAILED(m_dev->CreateDepthStencilState(&dsd, &m_dsLessWrite))) {
                return fail("CreateDepthStencilState(LessWrite) failed");
            }
            dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
            if (FAILED(m_dev->CreateDepthStencilState(&dsd, &m_dsLessRead))) {
                return fail("CreateDepthStencilState(LessRead) failed");
            }
            dsd.DepthEnable = FALSE;
            if (FAILED(m_dev->CreateDepthStencilState(&dsd, &m_dsDisabled))) {
                return fail("CreateDepthStencilState(Disabled) failed");
            }
        }

        // Blend states
        {
            D3D11_BLEND_DESC bd{};
            bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            if (FAILED(m_dev->CreateBlendState(&bd, &m_bsOpaque))) {
                return fail("CreateBlendState(Opaque) failed");
            }
            bd.RenderTarget[0].BlendEnable = TRUE;
            bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
            bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
            bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
            bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
            bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
            bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
            if (FAILED(m_dev->CreateBlendState(&bd, &m_bsAlpha))) {
                return fail("CreateBlendState(Alpha) failed");
            }
            bd.RenderTarget[0].RenderTargetWriteMask =
                D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
            if (FAILED(m_dev->CreateBlendState(&bd, &m_bsAlphaRgb))) {
                return fail("CreateBlendState(AlphaRgb) failed");
            }
            bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
            bd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
            bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
            bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
            bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
            bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
            if (FAILED(m_dev->CreateBlendState(&bd, &m_bsAdditive))) {
                return fail("CreateBlendState(Additive) failed");
            }
            bd.RenderTarget[0].RenderTargetWriteMask =
                D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
            if (FAILED(m_dev->CreateBlendState(&bd, &m_bsAdditiveRgb))) {
                return fail("CreateBlendState(AdditiveRgb) failed");
            }
        }

        // Frozen samplers: s0=linearClamp, s1=anisoWrap (8x), s2=shadowCmp (LESS_EQUAL border 1.0)
        {
            D3D11_SAMPLER_DESC s0{};
            s0.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            s0.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
            s0.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
            s0.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            s0.MaxAnisotropy = 1;
            s0.ComparisonFunc = D3D11_COMPARISON_NEVER;
            s0.MinLOD = 0.0f;
            s0.MaxLOD = D3D11_FLOAT32_MAX;
            if (FAILED(m_dev->CreateSamplerState(&s0, &m_linearClamp))) {
                return fail("CreateSamplerState(s0 linearClamp) failed");
            }

            D3D11_SAMPLER_DESC s1{};
            s1.Filter = D3D11_FILTER_ANISOTROPIC;
            s1.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
            s1.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
            s1.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
            s1.MaxAnisotropy = 8;
            s1.ComparisonFunc = D3D11_COMPARISON_NEVER;
            s1.MinLOD = 0.0f;
            s1.MaxLOD = D3D11_FLOAT32_MAX;
            if (FAILED(m_dev->CreateSamplerState(&s1, &m_anisoWrap))) {
                return fail("CreateSamplerState(s1 anisoWrap) failed");
            }

            D3D11_SAMPLER_DESC s2{};
            s2.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
            s2.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
            s2.AddressV = D3D11_TEXTURE_ADDRESS_BORDER;
            s2.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
            s2.MaxAnisotropy = 1;
            s2.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
            s2.BorderColor[0] = 1.0f;
            s2.BorderColor[1] = 1.0f;
            s2.BorderColor[2] = 1.0f;
            s2.BorderColor[3] = 1.0f;
            s2.MinLOD = 0.0f;
            s2.MaxLOD = D3D11_FLOAT32_MAX;
            if (FAILED(m_dev->CreateSamplerState(&s2, &m_shadowCmp))) {
                return fail("CreateSamplerState(s2 shadowCmp) failed");
            }
        }

        // GPU completion event query
        {
            D3D11_QUERY_DESC qd{};
            qd.Query = D3D11_QUERY_EVENT;
            if (FAILED(m_dev->CreateQuery(&qd, &m_eventQuery))) {
                return fail("CreateQuery(EVENT) failed");
            }
        }

        if (!CreatePassTimers(outError)) {
            m_lastError = outError;
            return false;
        }

        if (m_crowd && !m_crowdDraws.Initialize(m_dev, m_ctx, *m_crowd, m_width, m_height, outError)) {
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
            ReleaseSceneResources();
            outError = msg;
            m_lastError = msg;
            return false;
        };

        if (!m_dev || !m_ctx) {
            return fail("D3D11 device not initialized before LoadScene");
        }

        // Flush previous scene work and drain any pending pass timestamps cleanly
        WaitIdle();
        DrainPendingPassTimes();
        ReleaseSceneResources();

        // Fail closed on scene VRAM budget (<= 256 MB)
        const uint64_t geomBytes = EstimateGeometryBytes(assets.geom, assets.studio);
        if (!assets.materials.CheckBudget(geomBytes, outError)) {
            m_lastError = outError;
            return false;
        }

        if (assets.geom.vertices.empty() || assets.geom.indices.empty()) {
            return fail("Scene geometry has empty vertex or index buffer");
        }

        m_sceneId = assets.id;
        m_geom = assets.geom;
        m_usesRoadFilter = assets.usesRoadFilter;
        m_usesShadowPass = assets.usesShadowPass;
        m_usesStreetStream = assets.usesStreetStream;

        const bool isWorldScene = (assets.id != SceneId::Concert) || assets.geom.streetWorld;
        m_solidInstDynamic = isWorldScene;
        m_solidInstCapacity = (uint32_t)assets.geom.solidInstances.size();

        // Static vertex/index buffers + solid/particle instance buffers
        if (!MakeBuffer(assets.geom.vertices.data(), assets.geom.vertices.size() * sizeof(Vertex),
                        D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_IMMUTABLE, 0u, m_geomVb) ||
            !MakeBuffer(assets.geom.indices.data(), assets.geom.indices.size() * sizeof(uint32_t),
                        D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_IMMUTABLE, 0u, m_geomIb)) {
            return fail("CreateBuffer(scene geometry VB/IB) failed");
        }

        if (!assets.geom.solidInstances.empty()) {
            const D3D11_USAGE instUsage = m_solidInstDynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_IMMUTABLE;
            const UINT instCpu = m_solidInstDynamic ? D3D11_CPU_ACCESS_WRITE : 0u;
            if (!MakeBuffer(assets.geom.solidInstances.data(),
                            assets.geom.solidInstances.size() * sizeof(InstanceData),
                            D3D11_BIND_VERTEX_BUFFER, instUsage, instCpu, m_solidInstVb)) {
                return fail("CreateBuffer(solidInstances) failed");
            }
        }

        if (!assets.geom.particleInstances.empty()) {
            if (!MakeBuffer(assets.geom.particleInstances.data(),
                            assets.geom.particleInstances.size() * sizeof(InstanceData),
                            D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_IMMUTABLE, 0u, m_partInstVb)) {
                return fail("CreateBuffer(particleInstances) failed");
            }
        }

        // Optional skinned Nagi Studio model
        const StudioModel* studio = assets.studio;
        if (studio && studio->loaded && !studio->vertices.empty() && !studio->indices.empty() &&
            studio->atlasSize > 0 && !studio->atlasRgba.empty()) {
            if (!MakeBuffer(studio->vertices.data(), studio->vertices.size() * sizeof(NagiVertex),
                            D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_IMMUTABLE, 0u, m_nagiVb) ||
                !MakeBuffer(studio->indices.data(), studio->indices.size() * sizeof(uint32_t),
                            D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_IMMUTABLE, 0u, m_nagiIb)) {
                return fail("CreateBuffer(StudioModel VB/IB) failed");
            }
            m_nagiIndexCount = (uint32_t)studio->indices.size();

            D3D11_TEXTURE2D_DESC atd{};
            atd.Width = studio->atlasSize;
            atd.Height = studio->atlasSize;
            atd.MipLevels = 1;
            atd.ArraySize = 1;
            atd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            atd.SampleDesc.Count = 1;
            atd.Usage = D3D11_USAGE_IMMUTABLE;
            atd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA asd{};
            asd.pSysMem = studio->atlasRgba.data();
            asd.SysMemPitch = studio->atlasSize * 4u;
            if (FAILED(m_dev->CreateTexture2D(&atd, &asd, &m_nagiAtlasTex)) ||
                FAILED(m_dev->CreateShaderResourceView(m_nagiAtlasTex, nullptr, &m_nagiAtlasSrv))) {
                return fail("Failed to create StudioModel atlas texture");
            }
            m_studioLoaded = true;
        }

        // Street streaming surface texture (256 x 5130 RGBA8) when scene uses StreetStream
        if (assets.usesStreetStream) {
            D3D11_TEXTURE2D_DESC surface{};
            surface.Width = StreetTile::width;
            surface.Height = StreetTile::slots * StreetTile::rows;
            surface.MipLevels = 1;
            surface.ArraySize = 1;
            surface.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            surface.SampleDesc.Count = 1;
            surface.Usage = D3D11_USAGE_DEFAULT;
            surface.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(m_dev->CreateTexture2D(&surface, nullptr, &m_streetTex)) ||
                FAILED(m_dev->CreateShaderResourceView(m_streetTex, nullptr, &m_streetSrv))) {
                return fail("Failed to create StreetStream texture (256x5130 RGBA8)");
            }
        }

        // MaterialBank GPU resources for frozen slots t5..t14
        std::string matErr;
        if (!CreateShadowMapResource(assets.materials, assets.usesShadowPass, matErr) ||
            !CreateTexture2DArrayFromBank(assets.materials.matBase, DxgiFmt::R8G8B8A8UnormSrgb,
                                          255u, 255u, 255u, 255u, m_matBaseTex, m_matBaseSrv, matErr, "gMatBase") ||
            !CreateTexture2DArrayFromBank(assets.materials.matNormal, DxgiFmt::R8G8B8A8Unorm,
                                          128u, 128u, 255u, 255u, m_matNormalTex, m_matNormalSrv, matErr, "gMatNormal") ||
            !CreateTexture2DArrayFromBank(assets.materials.matRough, DxgiFmt::R8G8B8A8Unorm,
                                          210u, 210u, 210u, 255u, m_matRoughTex, m_matRoughSrv, matErr, "gMatRough") ||
            !CreateTexture2DArrayFromBank(assets.materials.roomWindows, DxgiFmt::R8G8B8A8UnormSrgb,
                                          24u, 28u, 36u, 255u, m_roomWindowsTex, m_roomWindowsSrv, matErr, "gRoomWindows") ||
            !CreateTextureCubeFromImage(assets.materials.skyCube, m_skyCubeTex, m_skyCubeSrv, matErr) ||
            !CreateTexture2DFromImage(assets.materials.defaultDepthAo, true, m_depthAoTex, m_depthAoSrv, matErr, "gDepthAo") ||
            !CreateTexture2DFromImage(assets.materials.foliageAtlas, false, m_foliageTex, m_foliageSrv, matErr, "gFoliageAtlas") ||
            !CreateTexture2DFromImage(assets.materials.defaultScreenRefl, false, m_screenReflTex, m_screenReflSrv, matErr, "gScreenRefl") ||
            !CreateMaterialInfoBuffer(assets.materials.materialInfo, matErr)) {
            return fail(matErr);
        }

        m_cubeReady = false;
        m_passFrame = 0;
        m_sceneLoaded = true;
        m_lastSwitchUploadMs = CrowdNowMs() - loadStart;
        return true;
    }

    bool WarmupProbeFrame(const FrameInput& input, const StreetStream::Batch& batch) override {
        m_tsSuppress = true;
        m_cubeReady = false;
        const bool ok = RenderFrameImpl(input, batch, 0u, false, std::string(), true);
        WaitIdle();
        m_tsSuppress = false;
        m_passFrame = 0;
        m_cubeReady = false;
        m_times = {};
        return ok;
    }

    bool RenderFrame(const FrameInput& input, const StreetStream::Batch& batch,
                     uint32_t frameIdx, bool captureBmp, const std::string& bmpPath) override {
        return RenderFrameImpl(input, batch, frameIdx, captureBmp, bmpPath, false);
    }

    void WaitIdle() override {
        if (!m_ctx || !m_eventQuery) return;
        m_ctx->End(m_eventQuery);
        m_ctx->Flush();
        while (m_ctx->GetData(m_eventQuery, nullptr, 0, 0) == S_FALSE) {
            SwitchToThread();
        }
    }

    void Shutdown() override {
        if (m_tsReady) {
            DrainPendingPassTimes();
            m_tsReady = false;
        }
        for (uint32_t s = 0; s < kTsSlots; ++s) {
            SafeRel(m_tsDisjoint[s]);
            m_tsPending[s] = false;
            m_tsFrameIdx[s] = 0;
            m_tsScene[s] = "concert";
            for (uint32_t i = 0; i < kGpuStampCount; ++i) SafeRel(m_ts[s][i]);
        }
        if (m_cfg.validate && m_dev) PrintValidationMessages(m_dev, "D3D11");
        m_crowdDraws.Shutdown();
        ReleaseSceneResources();
        if (m_ctx) m_ctx->ClearState();

        SafeRel(m_eventQuery);
        SafeRel(m_readback);
        SafeRel(m_shadowCmp);
        SafeRel(m_anisoWrap);
        SafeRel(m_linearClamp);
        SafeRel(m_bsAdditiveRgb);
        SafeRel(m_bsAdditive);
        SafeRel(m_bsAlphaRgb);
        SafeRel(m_bsAlpha);
        SafeRel(m_bsOpaque);
        SafeRel(m_dsDisabled);
        SafeRel(m_dsLessRead);
        SafeRel(m_dsLessWrite);
        SafeRel(m_rsShadow);
        SafeRel(m_rsCullNone);
        SafeRel(m_rsCullFront);
        SafeRel(m_rsCullBack);
        SafeRel(m_motionSrv);
        SafeRel(m_motionBuf);
        SafeRel(m_boneCb);
        SafeRel(m_hudCb);
        SafeRel(m_frameCb);
        SafeRel(m_ilNagi);
        SafeRel(m_ilScene);

        SafeRel(m_psCompWorldSimple);
        SafeRel(m_psCompWorld);
        SafeRel(m_psCompConcert);
        SafeRel(m_psAnamGhosts);
        SafeRel(m_psAnamBlurH);
        SafeRel(m_psFlareExtract);
        SafeRel(m_psDofMotionWorld);
        SafeRel(m_psDofMotionConcert);
        SafeRel(m_psSsssV);
        SafeRel(m_psSsssH);
        SafeRel(m_psBlurV);
        SafeRel(m_psBlurH);
        SafeRel(m_psExtract);
        SafeRel(m_psShadow);
        SafeRel(m_vsShadow);
        SafeRel(m_psWorldPart);
        SafeRel(m_vsWorldPart);
        SafeRel(m_psWorldScene);
        SafeRel(m_psWorldRoad);
        SafeRel(m_vsWorldScene);
        SafeRel(m_psWorldSky);
        SafeRel(m_psPart);
        SafeRel(m_vsPart);
        SafeRel(m_psNagi);
        SafeRel(m_vsNagi);
        SafeRel(m_psScene);
        SafeRel(m_vsScene);
        SafeRel(m_psSky);
        SafeRel(m_vsFull);

        SafeRel(m_cubeDsv);
        SafeRel(m_cubeDepthTex);
        SafeRel(m_envCubeSrv);
        for (uint32_t f = 0; f < 6; ++f) SafeRel(m_envCubeRtv[f]);
        SafeRel(m_envCubeTex);
        SafeRel(m_roadDsv);
        SafeRel(m_roadDepthTex);
        SafeRel(m_roadSrv);
        SafeRel(m_roadRtv);
        SafeRel(m_roadTex);
        SafeRel(m_depthSrv);
        SafeRel(m_dsv);
        SafeRel(m_depthTex);
        SafeRel(m_flareBSrv);
        SafeRel(m_flareBRtv);
        SafeRel(m_flareBTex);
        SafeRel(m_flareASrv);
        SafeRel(m_flareARtv);
        SafeRel(m_flareATex);
        SafeRel(m_bloomBSrv);
        SafeRel(m_bloomBRtv);
        SafeRel(m_bloomBTex);
        SafeRel(m_bloomASrv);
        SafeRel(m_bloomARtv);
        SafeRel(m_bloomATex);
        SafeRel(m_postHdrBSrv);
        SafeRel(m_postHdrBRtv);
        SafeRel(m_postHdrBTex);
        SafeRel(m_postHdrASrv);
        SafeRel(m_postHdrARtv);
        SafeRel(m_postHdrATex);
        SafeRel(m_sceneHdrSrv);
        SafeRel(m_sceneHdrRtv);
        SafeRel(m_sceneHdrTex);
        SafeRel(m_backRtv);
        SafeRel(m_backTex);
        SafeRel(m_swap);
        SafeRel(m_ctx);
        SafeRel(m_dev);
        m_cubeReady = false;
        m_passFrame = 0;
        m_tsSuppress = false;
    }

private:
    bool MakeBuffer(const void* data, size_t bytes, UINT bind, D3D11_USAGE usage,
                    UINT cpuAccess, ID3D11Buffer*& out) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = (UINT)bytes;
        bd.Usage = usage;
        bd.BindFlags = bind;
        bd.CPUAccessFlags = cpuAccess;
        D3D11_SUBRESOURCE_DATA sd{};
        sd.pSysMem = data;
        return SUCCEEDED(m_dev->CreateBuffer(&bd, data ? &sd : nullptr, &out));
    }

    bool CreateReadbackTexture(std::string& outError) {
        if (m_readback) return true;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = m_width;
        td.Height = m_height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &m_readback))) {
            outError = "Failed to create D3D11 readback staging texture";
            return false;
        }
        return true;
    }

    void ReleaseSceneResources() {
        if (m_ctx) {
            ID3D11ShaderResourceView* null15[15]{};
            m_ctx->PSSetShaderResources(0, 15, null15);
            m_ctx->VSSetShaderResources(0, 15, null15);
            m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ID3D11Buffer* nullVbs[2]{ nullptr, nullptr };
            UINT zeroStrides[2]{ 0, 0 };
            UINT zeroOffsets[2]{ 0, 0 };
            m_ctx->IASetVertexBuffers(0, 2, nullVbs, zeroStrides, zeroOffsets);
            m_ctx->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0);
        }

        SafeRel(m_materialInfoSrv);
        SafeRel(m_materialInfoBuf);
        SafeRel(m_foliageSrv);
        SafeRel(m_foliageTex);
        SafeRel(m_screenReflSrv);
        SafeRel(m_screenReflTex);
        SafeRel(m_depthAoSrv);
        SafeRel(m_depthAoTex);
        SafeRel(m_skyCubeSrv);
        SafeRel(m_skyCubeTex);
        SafeRel(m_roomWindowsSrv);
        SafeRel(m_roomWindowsTex);
        SafeRel(m_matRoughSrv);
        SafeRel(m_matRoughTex);
        SafeRel(m_matNormalSrv);
        SafeRel(m_matNormalTex);
        SafeRel(m_matBaseSrv);
        SafeRel(m_matBaseTex);
        SafeRel(m_shadowMapDsv);
        SafeRel(m_shadowMapSrv);
        SafeRel(m_shadowMapTex);
        SafeRel(m_streetSrv);
        SafeRel(m_streetTex);
        SafeRel(m_nagiAtlasSrv);
        SafeRel(m_nagiAtlasTex);
        SafeRel(m_nagiIb);
        SafeRel(m_nagiVb);
        SafeRel(m_partInstVb);
        SafeRel(m_solidInstVb);
        SafeRel(m_geomIb);
        SafeRel(m_geomVb);

        m_geom = SceneGeometry{};
        m_nagiIndexCount = 0;
        m_solidInstCapacity = 0;
        m_shadowMapSize = 0;
        m_solidInstDynamic = false;
        m_studioLoaded = false;
        m_usesRoadFilter = false;
        m_usesShadowPass = false;
        m_usesStreetStream = false;
        m_sceneLoaded = false;
    }

    bool CreateShadowMapResource(const MaterialBank& bank, bool activeShadowPass, std::string& outError) {
        if (activeShadowPass) {
            m_shadowMapSize = (m_cfg.preset == Preset::Ultra) ? 2048u
                            : ((m_cfg.preset == Preset::High) ? 1536u : 1024u);
            D3D11_TEXTURE2D_DESC td{};
            td.Width = m_shadowMapSize;
            td.Height = m_shadowMapSize;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32_TYPELESS;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;

            D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{};
            dsvd.Format = DXGI_FORMAT_D32_FLOAT;
            dsvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
            dsvd.Texture2DArray.MipSlice = 0;
            dsvd.Texture2DArray.FirstArraySlice = 0;
            dsvd.Texture2DArray.ArraySize = 1;

            D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
            srvd.Format = DXGI_FORMAT_R32_FLOAT;
            srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            srvd.Texture2DArray.MostDetailedMip = 0;
            srvd.Texture2DArray.MipLevels = 1;
            srvd.Texture2DArray.FirstArraySlice = 0;
            srvd.Texture2DArray.ArraySize = 1;

            if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &m_shadowMapTex)) ||
                FAILED(m_dev->CreateDepthStencilView(m_shadowMapTex, &dsvd, &m_shadowMapDsv)) ||
                FAILED(m_dev->CreateShaderResourceView(m_shadowMapTex, &srvd, &m_shadowMapSrv))) {
                outError = "Failed to create active D3D11 shadow map Texture2DArray";
                return false;
            }
            return true;
        }

        TextureImage fallback;
        const TextureImage* img = &bank.defaultShadowMap;
        if (!img->Valid()) {
            fallback = MakeSolidTexture2DFloat32(1u, 1u, 1.0f);
            img = &fallback;
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = img->width;
        td.Height = img->height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = (DXGI_FORMAT)img->dxgiFormat;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        const MipSlice& ms = img->subresources[0];
        D3D11_SUBRESOURCE_DATA sd{};
        sd.pSysMem = img->data.data() + ms.dataOffset;
        sd.SysMemPitch = ms.rowPitch;
        sd.SysMemSlicePitch = ms.slicePitch;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = td.Format;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srvd.Texture2DArray.MostDetailedMip = 0;
        srvd.Texture2DArray.MipLevels = 1;
        srvd.Texture2DArray.FirstArraySlice = 0;
        srvd.Texture2DArray.ArraySize = 1;

        if (FAILED(m_dev->CreateTexture2D(&td, &sd, &m_shadowMapTex)) ||
            FAILED(m_dev->CreateShaderResourceView(m_shadowMapTex, &srvd, &m_shadowMapSrv))) {
            outError = "Failed to create default gShadowMap Texture2DArray";
            return false;
        }
        return true;
    }

    bool CreateTexture2DArrayFromBank(const TextureArrayBank& bank,
                                      uint32_t fallbackFmt,
                                      uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                                      ID3D11Texture2D*& outTex,
                                      ID3D11ShaderResourceView*& outSrv,
                                      std::string& outError,
                                      const char* label) {
        if (bank.LayerCount() == 0u) {
            const uint8_t px[4] = { r, g, b, a };
            D3D11_TEXTURE2D_DESC td{};
            td.Width = 1;
            td.Height = 1;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = (DXGI_FORMAT)fallbackFmt;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            D3D11_SUBRESOURCE_DATA sd{};
            sd.pSysMem = px;
            sd.SysMemPitch = 4u;
            sd.SysMemSlicePitch = 4u;

            D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
            srvd.Format = td.Format;
            srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            srvd.Texture2DArray.MostDetailedMip = 0;
            srvd.Texture2DArray.MipLevels = 1;
            srvd.Texture2DArray.FirstArraySlice = 0;
            srvd.Texture2DArray.ArraySize = 1;

            if (FAILED(m_dev->CreateTexture2D(&td, &sd, &outTex)) ||
                FAILED(m_dev->CreateShaderResourceView(outTex, &srvd, &outSrv))) {
                outError = std::string("Failed to create fallback Texture2DArray for ") + label;
                return false;
            }
            return true;
        }

        const MaterialArraySpec& spec = bank.Spec();
        const uint32_t layers = bank.LayerCount();
        const uint32_t mips = spec.mipLevels;
        if (spec.width == 0 || spec.height == 0 || mips == 0 || !IsSupportedMaterialFormat(spec.dxgiFormat)) {
            outError = std::string("Invalid MaterialArraySpec for ") + label;
            return false;
        }

        std::vector<D3D11_SUBRESOURCE_DATA> initData((size_t)layers * mips);
        for (uint32_t slice = 0; slice < layers; ++slice) {
            const TextureImage& img = bank.Layer(slice);
            if (!img.Valid() || img.width != spec.width || img.height != spec.height ||
                img.mipLevels != mips || img.dxgiFormat != spec.dxgiFormat) {
                outError = std::string("MaterialBank layer mismatch while uploading ") + label;
                return false;
            }
            for (uint32_t mip = 0; mip < mips; ++mip) {
                const MipSlice& ms = img.subresources[img.SubresourceIndex(mip, 0u)];
                const UINT sub = D3D11CalcSubresource(mip, slice, mips);
                initData[sub].pSysMem = img.data.data() + ms.dataOffset;
                initData[sub].SysMemPitch = ms.rowPitch;
                initData[sub].SysMemSlicePitch = ms.slicePitch;
            }
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = spec.width;
        td.Height = spec.height;
        td.MipLevels = mips;
        td.ArraySize = layers;
        td.Format = (DXGI_FORMAT)spec.dxgiFormat;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = td.Format;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srvd.Texture2DArray.MostDetailedMip = 0;
        srvd.Texture2DArray.MipLevels = mips;
        srvd.Texture2DArray.FirstArraySlice = 0;
        srvd.Texture2DArray.ArraySize = layers;

        if (FAILED(m_dev->CreateTexture2D(&td, initData.data(), &outTex)) ||
            FAILED(m_dev->CreateShaderResourceView(outTex, &srvd, &outSrv))) {
            outError = std::string("Failed to upload Texture2DArray for ") + label;
            return false;
        }
        return true;
    }

    bool CreateTextureCubeFromImage(const TextureImage& srcImg,
                                    ID3D11Texture2D*& outTex,
                                    ID3D11ShaderResourceView*& outSrv,
                                    std::string& outError) {
        if (!srcImg.Valid() || !srcImg.isCubemap || srcImg.arraySize != 6u) {
            const uint16_t zeroPx[4] = { 0u, 0u, 0u, 0x3C00u };
            D3D11_SUBRESOURCE_DATA initData[6]{};
            for (int f = 0; f < 6; ++f) {
                initData[f].pSysMem = zeroPx;
                initData[f].SysMemPitch = 8u;
                initData[f].SysMemSlicePitch = 8u;
            }
            D3D11_TEXTURE2D_DESC td{};
            td.Width = 1;
            td.Height = 1;
            td.MipLevels = 1;
            td.ArraySize = 6;
            td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;

            D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
            srvd.Format = td.Format;
            srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
            srvd.TextureCube.MostDetailedMip = 0;
            srvd.TextureCube.MipLevels = 1;

            if (FAILED(m_dev->CreateTexture2D(&td, initData, &outTex)) ||
                FAILED(m_dev->CreateShaderResourceView(outTex, &srvd, &outSrv))) {
                outError = "Failed to create fallback gSky TextureCube";
                return false;
            }
            return true;
        }

        const uint32_t mips = srcImg.mipLevels;
        std::vector<D3D11_SUBRESOURCE_DATA> initData((size_t)mips * 6u);
        for (uint32_t face = 0; face < 6u; ++face) {
            for (uint32_t mip = 0; mip < mips; ++mip) {
                const MipSlice& ms = srcImg.subresources[srcImg.SubresourceIndex(mip, face)];
                const UINT sub = D3D11CalcSubresource(mip, face, mips);
                initData[sub].pSysMem = srcImg.data.data() + ms.dataOffset;
                initData[sub].SysMemPitch = ms.rowPitch;
                initData[sub].SysMemSlicePitch = ms.slicePitch;
            }
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = srcImg.width;
        td.Height = srcImg.height;
        td.MipLevels = mips;
        td.ArraySize = 6;
        td.Format = (DXGI_FORMAT)srcImg.dxgiFormat;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = td.Format;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        srvd.TextureCube.MostDetailedMip = 0;
        srvd.TextureCube.MipLevels = mips;

        if (FAILED(m_dev->CreateTexture2D(&td, initData.data(), &outTex)) ||
            FAILED(m_dev->CreateShaderResourceView(outTex, &srvd, &outSrv))) {
            outError = "Failed to upload gSky TextureCube";
            return false;
        }
        return true;
    }

    bool CreateTexture2DFromImage(const TextureImage& srcImg, bool isR32FloatFallback,
                                  ID3D11Texture2D*& outTex,
                                  ID3D11ShaderResourceView*& outSrv,
                                  std::string& outError,
                                  const char* label) {
        TextureImage fallback;
        const TextureImage* img = &srcImg;
        if (!img->Valid()) {
            fallback = isR32FloatFallback
                ? MakeSolidTexture2DFloat32(1u, 1u, 1.0f)
                : MakeSolidTexture2DFloat16x4(1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);
            img = &fallback;
        }

        const uint32_t mips = img->mipLevels;
        std::vector<D3D11_SUBRESOURCE_DATA> initData(mips);
        for (uint32_t mip = 0; mip < mips; ++mip) {
            const MipSlice& ms = img->subresources[img->SubresourceIndex(mip, 0u)];
            initData[mip].pSysMem = img->data.data() + ms.dataOffset;
            initData[mip].SysMemPitch = ms.rowPitch;
            initData[mip].SysMemSlicePitch = ms.slicePitch;
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = img->width;
        td.Height = img->height;
        td.MipLevels = mips;
        td.ArraySize = 1;
        td.Format = (DXGI_FORMAT)img->dxgiFormat;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = td.Format;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MostDetailedMip = 0;
        srvd.Texture2D.MipLevels = mips;

        if (FAILED(m_dev->CreateTexture2D(&td, initData.data(), &outTex)) ||
            FAILED(m_dev->CreateShaderResourceView(outTex, &srvd, &outSrv))) {
            outError = std::string("Failed to upload Texture2D for ") + label;
            return false;
        }
        return true;
    }

    bool CreateMaterialInfoBuffer(const std::vector<MaterialInfoEntry>& entries, std::string& outError) {
        static_assert(sizeof(MaterialInfoEntry) == 16u, "MaterialInfoEntry must be 16 B");
        const MaterialInfoEntry dummy{ 1.0f, 1.0f, 0.0f, 0.0f };
        const MaterialInfoEntry* ptr = entries.empty() ? &dummy : entries.data();
        const UINT count = entries.empty() ? 1u : (UINT)entries.size();

        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = count * (UINT)sizeof(MaterialInfoEntry);
        bd.Usage = D3D11_USAGE_IMMUTABLE;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        bd.StructureByteStride = (UINT)sizeof(MaterialInfoEntry);

        D3D11_SUBRESOURCE_DATA sd{};
        sd.pSysMem = ptr;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = DXGI_FORMAT_UNKNOWN;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srvd.Buffer.FirstElement = 0;
        srvd.Buffer.NumElements = count;

        if (FAILED(m_dev->CreateBuffer(&bd, &sd, &m_materialInfoBuf)) ||
            FAILED(m_dev->CreateShaderResourceView(m_materialInfoBuf, &srvd, &m_materialInfoSrv))) {
            outError = "Failed to create gMaterialInfo structured buffer";
            return false;
        }
        return true;
    }

    // One disjoint query and one timestamp query per stamp, for each of kTsSlots frames.
    // Nothing is created when --gpu-passes is absent.
    bool CreatePassTimers(std::string& outError) {
        if (!m_passLog) return true;
        D3D11_QUERY_DESC dqd{};
        dqd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        D3D11_QUERY_DESC tqd{};
        tqd.Query = D3D11_QUERY_TIMESTAMP;
        for (uint32_t s = 0; s < kTsSlots; ++s) {
            if (FAILED(m_dev->CreateQuery(&dqd, &m_tsDisjoint[s]))) {
                outError = "CreateQuery(TIMESTAMP_DISJOINT) failed";
                return false;
            }
            m_tsPending[s] = false;
            m_tsFrameIdx[s] = 0;
            m_tsScene[s] = "concert";
            for (uint32_t i = 0; i < kGpuStampCount; ++i) {
                if (FAILED(m_dev->CreateQuery(&tqd, &m_ts[s][i]))) {
                    outError = "CreateQuery(TIMESTAMP) failed";
                    return false;
                }
            }
        }
        m_tsReady = true;
        return true;
    }

    void Stamp(uint32_t stampIdx) {
        if (!m_tsReady || m_tsSuppress) return;
        m_ctx->End(m_ts[m_tsSlot][stampIdx]);
    }
    void Stamp(GpuPass p) { Stamp(GpuStampIndex(p)); }

    // Reads slot s without ever blocking.
    void CollectPassTimes(uint32_t s) {
        if (!m_tsReady || !m_tsPending[s]) return;
        m_tsPending[s] = false;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (m_ctx->GetData(m_tsDisjoint[s], &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
            m_passLog->NoteDropped();
            return;
        }
        if (dj.Disjoint || dj.Frequency == 0) {
            m_passLog->NoteDropped();
            return;
        }
        uint64_t ticks[kGpuStampCount]{};
        for (uint32_t i = 0; i < kGpuStampCount; ++i) {
            if (m_ctx->GetData(m_ts[s][i], &ticks[i], sizeof(uint64_t), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
                m_passLog->NoteDropped();
                return;
            }
        }
        const double toUs = 1e6 / (double)dj.Frequency;
        double us[kGpuPassCount]{};
        for (uint32_t i = 0; i < kGpuPassCount; ++i) {
            if (ticks[i + 1] < ticks[i]) {
                m_passLog->NoteDropped();
                return;
            }
            us[i] = (double)(ticks[i + 1] - ticks[i]) * toUs;
        }
        const double frameUs = (double)(ticks[kGpuStampCount - 1] - ticks[0]) * toUs;
        m_passLog->AddFrame(m_tsFrameIdx[s], m_tsScene[s], us, frameUs);
    }

    void DrainPendingPassTimes() {
        if (!m_tsReady) return;
        WaitIdle();
        uint32_t order[kTsSlots]{};
        uint32_t count = 0;
        for (uint32_t s = 0; s < kTsSlots; ++s) {
            if (m_tsPending[s]) order[count++] = s;
        }
        std::sort(order, order + count, [&](uint32_t a, uint32_t b) {
            return m_tsFrameIdx[a] < m_tsFrameIdx[b];
        });
        for (uint32_t i = 0; i < count; ++i) {
            CollectPassTimes(order[i]);
        }
    }

    bool RenderFrameImpl(const FrameInput& input, const StreetStream::Batch& batch,
                         uint32_t frameIdx, bool captureBmp, const std::string& bmpPath,
                         bool skipPresent) {
        (void)frameIdx;
        m_times = {};
        m_lastError.clear();

        if (!m_sceneLoaded) {
            m_lastError = "LoadScene must succeed before RenderFrame";
            return false;
        }

        if (m_crowd) {
            m_times.waitMs = m_crowdDraws.BeginFrame();
        }

        const double recordStart = CrowdNowMs();
        const bool isWorld = input.isStreetWorld;
        const bool useRoadFilter = isWorld && m_usesRoadFilter;

        // Dynamic solid instance upload for Street/World scenes (Concert keeps static IMMUTABLE VB untouched)
        if (isWorld && input.solidInstancesOverride && !input.solidInstancesOverride->empty()) {
            if (!m_solidInstDynamic || !m_solidInstVb) {
                m_lastError = "Dynamic solid instance buffer unavailable for world scene";
                return false;
            }
            const size_t count = std::min<size_t>(input.solidInstancesOverride->size(), (size_t)m_solidInstCapacity);
            D3D11_MAPPED_SUBRESOURCE instMap{};
            if (FAILED(m_ctx->Map(m_solidInstVb, 0, D3D11_MAP_WRITE_DISCARD, 0, &instMap))) {
                m_lastError = "Dynamic instance buffer upload failed";
                return false;
            }
            std::memcpy(instMap.pData, input.solidInstancesOverride->data(), count * sizeof(InstanceData));
            m_ctx->Unmap(m_solidInstVb, 0);
        }

        // Dynamic MotionPair buffer update (t4: visible to VS_WorldScene and PS_OpticsDofMotion)
        if (input.motionPairs && !input.motionPairs->empty()) {
            const size_t count = std::min<size_t>(input.motionPairs->size(), (size_t)kMaxMotionVehicles);
            D3D11_MAPPED_SUBRESOURCE mMap{};
            if (FAILED(m_ctx->Map(m_motionBuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mMap))) {
                m_lastError = "MotionPair buffer upload failed";
                return false;
            }
            std::memcpy(mMap.pData, input.motionPairs->data(), count * sizeof(nagi::vehicle::MotionPair));
            m_ctx->Unmap(m_motionBuf, 0);
        }

        const bool recordTs = (m_tsReady && !m_tsSuppress);
        if (recordTs) {
            m_tsSlot = m_passFrame % kTsSlots;
            CollectPassTimes(m_tsSlot);
            m_tsScene[m_tsSlot] = m_passLog->CurrentScene();
            m_ctx->Begin(m_tsDisjoint[m_tsSlot]);
            Stamp(0u);
        }

        // Upload HudCB once
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(m_ctx->Map(m_hudCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
            std::memcpy(map.pData, &input.hud, sizeof(HudCB));
            m_ctx->Unmap(m_hudCb, 0);
        }

        ID3D11ShaderResourceView* nullSrvs4[4] = { nullptr, nullptr, nullptr, nullptr };
        ID3D11ShaderResourceView* nullSrvs2[2] = { nullptr, nullptr };
        m_ctx->PSSetShaderResources(0, 4, nullSrvs4);
        m_ctx->VSSetShaderResources(0, 1, nullSrvs2);

        // Streamed street surface tile uploads (256 x 5130 RGBA8)
        if (m_usesStreetStream && m_streetTex) {
            for (unsigned j = 0; j < batch.count; ++j) {
                const StreetTile& tile = *batch.tiles[j];
                D3D11_BOX box{ 0u, tile.top(), 0u, StreetTile::width, tile.top() + StreetTile::rows, 1u };
                m_ctx->UpdateSubresource(m_streetTex, 0u, &box, tile.pixels.data(), StreetTile::pitch, 0u);
            }
        }

        // Frozen binding table:
        //   b0..b1: FrameCB, HudCB (VS + PS)
        //   s0: linearClamp (VS + PS), s1: anisoWrap (PS), s2: shadowCmp (PS)
        //   t0: street surface when world (VS + PS)
        //   t4: gMotion (VS + PS) -- kept undisturbed across post-passes!
        //   t5..t14: MaterialBank + shadow + sky + AO/SSR (PS) -- kept undisturbed across post-passes!
        ID3D11Buffer* cbs[2] = { m_frameCb, m_hudCb };
        m_ctx->VSSetConstantBuffers(0, 2, cbs);
        m_ctx->PSSetConstantBuffers(0, 2, cbs);

        ID3D11SamplerState* psSamplers[3] = { m_linearClamp, m_anisoWrap, m_shadowCmp };
        m_ctx->VSSetSamplers(0, 1, &m_linearClamp);
        m_ctx->PSSetSamplers(0, 3, psSamplers);

        ID3D11ShaderResourceView* worldT0 = (isWorld && m_streetSrv) ? m_streetSrv : nullptr;
        m_ctx->VSSetShaderResources(0, 1, &worldT0);
        m_ctx->PSSetShaderResources(0, 1, &worldT0);

        m_ctx->VSSetShaderResources(4, 1, &m_motionSrv);
        m_ctx->PSSetShaderResources(4, 1, &m_motionSrv);

        ID3D11ShaderResourceView* matSrvs[10] = {
            m_shadowMapSrv,    // t5: gShadowMap
            m_matBaseSrv,      // t6: gMatBase
            m_matNormalSrv,    // t7: gMatNormal
            m_matRoughSrv,     // t8: gMatRough
            m_roomWindowsSrv,  // t9: gRoomWindows
            m_skyCubeSrv,      // t10: gSky
            m_depthAoSrv,      // t11: gDepthAo
            m_screenReflSrv,   // t12: gScreenRefl
            m_materialInfoSrv, // t13: gMaterialInfo
            m_foliageSrv, // t14: gFoliageAtlas
        };
        m_ctx->PSSetShaderResources(5, 10, matSrvs);

        // Select Concert vs World shader set
        ID3D11PixelShader*  psSky   = isWorld ? m_psWorldSky   : m_psSky;
        ID3D11VertexShader* vsScene = isWorld ? m_vsWorldScene : m_vsScene;
        ID3D11PixelShader*  psScene = isWorld ? m_psWorldScene : m_psScene;
        ID3D11PixelShader*  psFloor = useRoadFilter ? m_psWorldRoad : psScene;
        ID3D11VertexShader* vsPart  = isWorld ? m_vsWorldPart  : m_vsPart;
        ID3D11PixelShader*  psPart  = isWorld ? m_psWorldPart  : m_psPart;

        const uint32_t nagiDrawCount = std::min<uint32_t>(input.boneSetCount, kMaxNagiDraws);
        const bool drawNagi = (m_studioLoaded && nagiDrawCount >= 2u);
        const uint32_t half = drawNagi ? (nagiDrawCount / 2u) : 0u;

        ID3D11Buffer* vbs[2] = { m_geomVb, m_solidInstVb };
        UINT strides[2] = { sizeof(Vertex), sizeof(InstanceData) };
        UINT offsets[2] = { 0u, 0u };

        // ---- Pass S: Directional Shadow Map (0 us when inactive, e.g. Concert and S1 Street) ----
        if (isWorld && m_usesShadowPass && m_shadowMapDsv && m_shadowMapSize > 0u) {
            if (SUCCEEDED(m_ctx->Map(m_frameCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
                std::memcpy(map.pData, &input.cb, sizeof(FrameCB));
                m_ctx->Unmap(m_frameCb, 0);
            }
            ID3D11ShaderResourceView* nullOne = nullptr;
            m_ctx->PSSetShaderResources(5, 1, &nullOne);
            m_ctx->ClearDepthStencilView(m_shadowMapDsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
            m_ctx->OMSetRenderTargets(0, nullptr, m_shadowMapDsv);
            D3D11_VIEWPORT vpShadow{ 0.0f, 0.0f, (float)m_shadowMapSize, (float)m_shadowMapSize, 0.0f, 1.0f };
            m_ctx->RSSetViewports(1, &vpShadow);
            m_ctx->RSSetState(m_rsShadow);
            m_ctx->OMSetDepthStencilState(m_dsLessWrite, 0);
            m_ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFFu);
            m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_ctx->IASetInputLayout(m_ilScene);
            vbs[1] = m_solidInstVb;
            m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
            m_ctx->IASetIndexBuffer(m_geomIb, DXGI_FORMAT_R32_UINT, 0);
            m_ctx->VSSetShader(m_vsShadow, nullptr, 0);
            m_ctx->PSSetShader(m_psShadow, nullptr, 0);
            for (const auto& sl : m_geom.solidSlices) {
                m_ctx->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
            }
            m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
            m_ctx->PSSetShaderResources(5, 1, &m_shadowMapSrv);
        }
        Stamp(GpuPass::Shadow);

        // ---- Pass C: Dynamic Reflection Cubemap ----
        // Concert: all 6 faces/frame (unless crowd freezes reflection after frame 0).
        // Street/World: DriveCubeRange (all 6 faces on first frame, then 2 opposite faces/frame).
        CubeRange faces{ 0u, 0u };
        if (isWorld) {
            faces = DriveCubeRange(input.cb, m_cubeReady, m_crowd != nullptr);
            if (faces.end > 6u) faces.end = 6u;
        } else if (!m_crowd || !m_cubeReady) {
            faces = { 0u, 6u };
        }

        if (faces.first < faces.end) {
            m_cubeReady = true;
            FrameCB cubeFaces[6];
            if (isWorld) {
                BuildStreetCubemapFaceConstants(input.cb, m_cubeSize, cubeFaces);
            } else {
                BuildConcertCubemapFaceConstants(input.cb, m_cubeSize, cubeFaces);
            }
            D3D11_VIEWPORT vpCube{ 0.0f, 0.0f, (float)m_cubeSize, (float)m_cubeSize, 0.0f, 1.0f };
            m_ctx->RSSetViewports(1, &vpCube);
            m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            for (uint32_t f = faces.first; f < faces.end; ++f) {
                if (SUCCEEDED(m_ctx->Map(m_frameCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
                    std::memcpy(map.pData, &cubeFaces[f], sizeof(FrameCB));
                    m_ctx->Unmap(m_frameCb, 0);
                }

                // Sky into cubemap face f
                m_ctx->ClearDepthStencilView(m_cubeDsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
                m_ctx->OMSetRenderTargets(1, &m_envCubeRtv[f], nullptr);
                m_ctx->RSSetState(m_rsCullNone);
                m_ctx->OMSetDepthStencilState(m_dsDisabled, 0);
                m_ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFFu);
                m_ctx->IASetInputLayout(nullptr);
                m_ctx->VSSetShader(m_vsFull, nullptr, 0);
                m_ctx->PSSetShader(psSky, nullptr, 0);
                m_ctx->Draw(3, 0);

                // Floor + Opaque Geometry
                m_ctx->OMSetRenderTargets(1, &m_envCubeRtv[f], m_cubeDsv);
                m_ctx->RSSetState(m_rsCullBack);
                m_ctx->OMSetDepthStencilState(m_dsLessWrite, 0);
                m_ctx->OMSetBlendState(m_bsAlpha, nullptr, 0xFFFFFFFFu);
                m_ctx->IASetInputLayout(m_ilScene);
                vbs[1] = m_solidInstVb;
                m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
                m_ctx->IASetIndexBuffer(m_geomIb, DXGI_FORMAT_R32_UINT, 0);
                m_ctx->VSSetShader(vsScene, nullptr, 0);
                m_ctx->PSSetShader(psScene, nullptr, 0);
                if (m_geom.floorSlice.indexCount > 0 && m_geom.floorSlice.instanceCount > 0) {
                    m_ctx->DrawIndexedInstanced(m_geom.floorSlice.indexCount, m_geom.floorSlice.instanceCount,
                                                m_geom.floorSlice.indexOffset, m_geom.floorSlice.vertexOffset,
                                                m_geom.floorSlice.instanceOffset);
                }
                m_ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFFu);
                for (const auto& sl : m_geom.solidSlices) {
                    m_ctx->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }

                // Skinned Nagi Studio Dancers inside reflection cubemap
                if (drawNagi) {
                    m_ctx->RSSetState(m_rsCullNone);
                    m_ctx->OMSetDepthStencilState(m_dsLessWrite, 0);
                    m_ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFFu);
                    m_ctx->IASetInputLayout(m_ilNagi);
                    UINT nagiStride = (UINT)sizeof(NagiVertex);
                    UINT nagiOffset = 0u;
                    m_ctx->IASetVertexBuffers(0, 1, &m_nagiVb, &nagiStride, &nagiOffset);
                    m_ctx->IASetIndexBuffer(m_nagiIb, DXGI_FORMAT_R32_UINT, 0);
                    m_ctx->VSSetShader(m_vsNagi, nullptr, 0);
                    m_ctx->PSSetShader(m_psNagi, nullptr, 0);
                    m_ctx->PSSetShaderResources(0, 1, &m_nagiAtlasSrv);
                    for (uint32_t i = half; i < nagiDrawCount; ++i) {
                        if (SUCCEEDED(m_ctx->Map(m_boneCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
                            std::memcpy(map.pData, &input.bones[i], sizeof(BoneCB));
                            m_ctx->Unmap(m_boneCb, 0);
                        }
                        m_ctx->VSSetConstantBuffers(2, 1, &m_boneCb);
                        m_ctx->PSSetConstantBuffers(2, 1, &m_boneCb);
                        m_ctx->DrawIndexed(m_nagiIndexCount, 0, 0);
                    }
                    ID3D11ShaderResourceView* restore01[2] = { worldT0, nullptr };
                    m_ctx->PSSetShaderResources(0, 2, restore01);
                }

                // Transparent glass + volumetrics
                m_ctx->IASetInputLayout(m_ilScene);
                vbs[1] = m_solidInstVb;
                m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
                m_ctx->IASetIndexBuffer(m_geomIb, DXGI_FORMAT_R32_UINT, 0);
                m_ctx->OMSetDepthStencilState(m_dsLessRead, 0);
                if (!m_geom.glassSlices.empty()) {
                    m_ctx->OMSetBlendState(m_bsAlpha, nullptr, 0xFFFFFFFFu);
                    m_ctx->VSSetShader(vsScene, nullptr, 0);
                    m_ctx->PSSetShader(psScene, nullptr, 0);
                    m_ctx->RSSetState(m_rsCullFront);
                    for (const auto& sl : m_geom.glassSlices) {
                        m_ctx->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                    }
                    m_ctx->RSSetState(m_rsCullBack);
                    for (const auto& sl : m_geom.glassSlices) {
                        m_ctx->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                    }
                }
                if (!m_geom.volumetricSlices.empty()) {
                    m_ctx->RSSetState(m_rsCullNone);
                    m_ctx->OMSetBlendState(m_bsAdditive, nullptr, 0xFFFFFFFFu);
                    m_ctx->VSSetShader(vsScene, nullptr, 0);
                    m_ctx->PSSetShader(psScene, nullptr, 0);
                    for (const auto& sl : m_geom.volumetricSlices) {
                        m_ctx->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                    }
                }
            }
        }
        Stamp(GpuPass::Cubemap);

        // Upload main camera FrameCB and bind reflection cubemap at t2
        if (SUCCEEDED(m_ctx->Map(m_frameCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
            std::memcpy(map.pData, &input.cb, sizeof(FrameCB));
            m_ctx->Unmap(m_frameCb, 0);
        }

        D3D11_VIEWPORT vpFull{ 0.0f, 0.0f, (float)m_width, (float)m_height, 0.0f, 1.0f };
        D3D11_VIEWPORT vpHalf{ 0.0f, 0.0f, (float)m_halfW, (float)m_halfH, 0.0f, 1.0f };

        // ---- Pass 0: Sky into HDR Scene ----
        m_ctx->ClearDepthStencilView(m_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        m_ctx->OMSetRenderTargets(1, &m_sceneHdrRtv, nullptr);
        m_ctx->PSSetShaderResources(2, 1, &m_envCubeSrv);
        m_ctx->RSSetViewports(1, &vpFull);
        m_ctx->RSSetState(m_rsCullNone);
        m_ctx->OMSetDepthStencilState(m_dsDisabled, 0);
        m_ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFFu);
        m_ctx->IASetInputLayout(nullptr);
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_ctx->VSSetShader(m_vsFull, nullptr, 0);
        m_ctx->PSSetShader(psSky, nullptr, 0);
        m_ctx->Draw(3, 0);
        Stamp(GpuPass::Sky);

        // ---- Pass 1a: Planar Mirror Reflections (or half-res Road Reflection when useRoadFilter) ----
        if (drawNagi || !m_geom.mirrorSlices.empty() || useRoadFilter) {
            if (useRoadFilter) {
                const float black[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
                m_ctx->ClearRenderTargetView(m_roadRtv, black);
                m_ctx->ClearDepthStencilView(m_roadDsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
                m_ctx->OMSetRenderTargets(1, &m_roadRtv, m_roadDsv);
                m_ctx->RSSetViewports(1, &vpHalf);
            } else {
                m_ctx->OMSetRenderTargets(1, &m_sceneHdrRtv, m_dsv);
            }
            m_ctx->OMSetDepthStencilState(m_dsLessWrite, 0);
            m_ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFFu);

            if (drawNagi) {
                m_ctx->RSSetState(m_rsCullNone);
                m_ctx->IASetInputLayout(m_ilNagi);
                UINT nagiStride = (UINT)sizeof(NagiVertex);
                UINT nagiOffset = 0u;
                m_ctx->IASetVertexBuffers(0, 1, &m_nagiVb, &nagiStride, &nagiOffset);
                m_ctx->IASetIndexBuffer(m_nagiIb, DXGI_FORMAT_R32_UINT, 0);
                m_ctx->VSSetShader(m_vsNagi, nullptr, 0);
                m_ctx->PSSetShader(m_psNagi, nullptr, 0);
                m_ctx->PSSetShaderResources(0, 1, &m_nagiAtlasSrv);
                for (uint32_t i = 0; i < half; ++i) {
                    if (SUCCEEDED(m_ctx->Map(m_boneCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
                        std::memcpy(map.pData, &input.bones[i], sizeof(BoneCB));
                        m_ctx->Unmap(m_boneCb, 0);
                    }
                    m_ctx->VSSetConstantBuffers(2, 1, &m_boneCb);
                    m_ctx->PSSetConstantBuffers(2, 1, &m_boneCb);
                    m_ctx->DrawIndexed(m_nagiIndexCount, 0, 0);
                }
                ID3D11ShaderResourceView* restore01[2] = { worldT0, nullptr };
                m_ctx->PSSetShaderResources(0, 2, restore01);
            }

            if (!m_geom.mirrorSlices.empty()) {
                m_ctx->RSSetState(m_rsCullFront);
                m_ctx->IASetInputLayout(m_ilScene);
                vbs[1] = m_solidInstVb;
                m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
                m_ctx->IASetIndexBuffer(m_geomIb, DXGI_FORMAT_R32_UINT, 0);
                m_ctx->VSSetShader(vsScene, nullptr, 0);
                m_ctx->PSSetShader(psScene, nullptr, 0);
                for (const auto& sl : m_geom.mirrorSlices) {
                    m_ctx->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
                }
            }

            if (useRoadFilter) {
                m_ctx->RSSetViewports(1, &vpFull);
            } else {
                m_ctx->ClearDepthStencilView(m_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
            }
        }
        Stamp(GpuPass::Mirror);

        // ---- Pass 1b: Mirror Floor / Wet Filtered Road ----
        m_ctx->OMSetRenderTargets(1, &m_sceneHdrRtv, m_dsv);
        m_ctx->RSSetState(m_rsCullBack);
        m_ctx->OMSetDepthStencilState(m_dsLessWrite, 0);
        m_ctx->OMSetBlendState(m_bsAlpha, nullptr, 0xFFFFFFFFu);
        m_ctx->IASetInputLayout(m_ilScene);
        vbs[1] = m_solidInstVb;
        m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
        m_ctx->IASetIndexBuffer(m_geomIb, DXGI_FORMAT_R32_UINT, 0);
        m_ctx->VSSetShader(vsScene, nullptr, 0);
        if (useRoadFilter) m_ctx->PSSetShaderResources(1, 1, &m_roadSrv);
        m_ctx->PSSetShader(psFloor, nullptr, 0);
        if (m_geom.floorSlice.indexCount > 0 && m_geom.floorSlice.instanceCount > 0) {
            m_ctx->DrawIndexedInstanced(m_geom.floorSlice.indexCount, m_geom.floorSlice.instanceCount,
                                        m_geom.floorSlice.indexOffset, m_geom.floorSlice.vertexOffset,
                                        m_geom.floorSlice.instanceOffset);
        }
        if (useRoadFilter) {
            m_ctx->PSSetShaderResources(1, 1, nullSrvs2);
            m_ctx->PSSetShader(psScene, nullptr, 0);
        }
        Stamp(GpuPass::Floor);

        // ---- Pass 1c: Opaque Geometry ----
        m_ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFFu);
        for (const auto& sl : m_geom.solidSlices) {
            m_ctx->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
        }
        Stamp(GpuPass::Opaque);

        // ---- Pass 1d: Hero Characters (Nagi Studio) ----
        if (drawNagi) {
            m_ctx->RSSetState(m_rsCullNone);
            m_ctx->OMSetDepthStencilState(m_dsLessWrite, 0);
            m_ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFFu);
            m_ctx->IASetInputLayout(m_ilNagi);
            UINT nagiStride = (UINT)sizeof(NagiVertex);
            UINT nagiOffset = 0u;
            m_ctx->IASetVertexBuffers(0, 1, &m_nagiVb, &nagiStride, &nagiOffset);
            m_ctx->IASetIndexBuffer(m_nagiIb, DXGI_FORMAT_R32_UINT, 0);
            m_ctx->VSSetShader(m_vsNagi, nullptr, 0);
            m_ctx->PSSetShader(m_psNagi, nullptr, 0);
            m_ctx->PSSetShaderResources(0, 1, &m_nagiAtlasSrv);
            for (uint32_t i = half; i < nagiDrawCount; ++i) {
                if (SUCCEEDED(m_ctx->Map(m_boneCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
                    std::memcpy(map.pData, &input.bones[i], sizeof(BoneCB));
                    m_ctx->Unmap(m_boneCb, 0);
                }
                m_ctx->VSSetConstantBuffers(2, 1, &m_boneCb);
                m_ctx->PSSetConstantBuffers(2, 1, &m_boneCb);
                m_ctx->DrawIndexed(m_nagiIndexCount, 0, 0);
            }
            ID3D11ShaderResourceView* restore01[2] = { worldT0, nullptr };
            m_ctx->PSSetShaderResources(0, 2, restore01);
        }
        Stamp(GpuPass::Character);

        // ---- CPU-limited segments: concert audience ----
        if (m_crowd && m_crowdFrame) {
            if (!m_crowdDraws.Render(*m_crowdFrame, m_sceneHdrRtv, m_dsv, m_times.submitMs, m_lastError)) {
                return false;
            }
            m_ctx->VSSetConstantBuffers(0, 2, cbs);
            m_ctx->PSSetConstantBuffers(0, 2, cbs);
            m_ctx->VSSetSamplers(0, 1, &m_linearClamp);
            m_ctx->PSSetSamplers(0, 3, psSamplers);
            m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11ShaderResourceView* restore01[2] = { worldT0, nullptr };
            m_ctx->VSSetShaderResources(0, 1, &worldT0);
            m_ctx->PSSetShaderResources(0, 2, restore01);
            m_ctx->PSSetShaderResources(2, 1, &m_envCubeSrv);
            m_ctx->VSSetShaderResources(4, 1, &m_motionSrv);
            m_ctx->PSSetShaderResources(4, 1, &m_motionSrv);
            m_ctx->PSSetShaderResources(5, 10, matSrvs);
            m_ctx->OMSetRenderTargets(1, &m_sceneHdrRtv, m_dsv);
            m_ctx->RSSetViewports(1, &vpFull);
        }
        Stamp(GpuPass::Crowd);

        // ---- Pass 1e: Glass, Volumetrics, Particles ----
        m_ctx->IASetInputLayout(m_ilScene);
        vbs[1] = m_solidInstVb;
        m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
        m_ctx->IASetIndexBuffer(m_geomIb, DXGI_FORMAT_R32_UINT, 0);
        m_ctx->OMSetDepthStencilState(m_dsLessRead, 0);
        if (!m_geom.glassSlices.empty()) {
            m_ctx->OMSetBlendState(m_bsAlphaRgb, nullptr, 0xFFFFFFFFu);
            m_ctx->VSSetShader(vsScene, nullptr, 0);
            m_ctx->PSSetShader(psScene, nullptr, 0);
            m_ctx->RSSetState(m_rsCullFront);
            for (const auto& sl : m_geom.glassSlices) {
                m_ctx->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
            }
            m_ctx->RSSetState(m_rsCullBack);
            for (const auto& sl : m_geom.glassSlices) {
                m_ctx->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
            }
        }
        Stamp(GpuPass::Glass);

        if (!m_geom.volumetricSlices.empty()) {
            m_ctx->RSSetState(m_rsCullNone);
            m_ctx->OMSetBlendState(m_bsAdditiveRgb, nullptr, 0xFFFFFFFFu);
            m_ctx->VSSetShader(vsScene, nullptr, 0);
            m_ctx->PSSetShader(psScene, nullptr, 0);
            for (const auto& sl : m_geom.volumetricSlices) {
                m_ctx->DrawIndexedInstanced(sl.indexCount, sl.instanceCount, sl.indexOffset, sl.vertexOffset, sl.instanceOffset);
            }
        }
        Stamp(GpuPass::Volumetrics);

        if (m_partInstVb && m_geom.particleQuad.indexCount > 0 && m_geom.particleQuad.instanceCount > 0) {
            vbs[1] = m_partInstVb;
            m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
            m_ctx->IASetIndexBuffer(m_geomIb, DXGI_FORMAT_R32_UINT, 0);
            m_ctx->RSSetState(m_rsCullNone);
            m_ctx->OMSetDepthStencilState(m_dsLessRead, 0);
            m_ctx->OMSetBlendState(m_bsAdditiveRgb, nullptr, 0xFFFFFFFFu);
            m_ctx->VSSetShader(vsPart, nullptr, 0);
            m_ctx->PSSetShader(psPart, nullptr, 0);
            m_ctx->DrawIndexedInstanced(m_geom.particleQuad.indexCount, m_geom.particleQuad.instanceCount,
                                        m_geom.particleQuad.indexOffset, m_geom.particleQuad.vertexOffset, 0);
        }
        Stamp(GpuPass::Particles);

        // Unbind DSV and t0..t3 ONLY before post-processing (keep t4 gMotion and t5..t14 undisturbed!)
        m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
        m_ctx->PSSetShaderResources(0, 4, nullSrvs4);
        m_ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFFu);
        m_ctx->OMSetDepthStencilState(m_dsDisabled, 0);
        m_ctx->RSSetState(m_rsCullNone);
        m_ctx->IASetInputLayout(nullptr);
        m_ctx->VSSetShader(m_vsFull, nullptr, 0);
        m_ctx->RSSetViewports(1, &vpFull);

        // ---- Pass 2A: Depth-Aware Separable Subsurface Scattering (SSSS_H -> SSSS_V, Concert only) ----
        ID3D11ShaderResourceView* skinnedSrv = m_sceneHdrSrv;
        if (!isWorld && input.cb.postParams1.x > 0.001f) {
            ID3D11ShaderResourceView* ssssHIn[2] = { m_sceneHdrSrv, m_depthSrv };
            m_ctx->OMSetRenderTargets(1, &m_postHdrARtv, nullptr);
            m_ctx->PSSetShaderResources(0, 2, ssssHIn);
            m_ctx->PSSetShader(m_psSsssH, nullptr, 0);
            m_ctx->Draw(3, 0);
            Stamp(GpuPass::SsssH);

            m_ctx->PSSetShaderResources(0, 2, nullSrvs2);
            ID3D11ShaderResourceView* ssssVIn[2] = { m_postHdrASrv, m_depthSrv };
            m_ctx->OMSetRenderTargets(1, &m_postHdrBRtv, nullptr);
            m_ctx->PSSetShaderResources(0, 2, ssssVIn);
            m_ctx->PSSetShader(m_psSsssV, nullptr, 0);
            m_ctx->Draw(3, 0);
            Stamp(GpuPass::SsssV);
            skinnedSrv = m_postHdrBSrv;
        } else {
            Stamp(GpuPass::SsssH);
            Stamp(GpuPass::SsssV);
        }

        // ---- Pass 2B: Bokeh DoF + Camera/Vehicle Motion Blur (split Concert vs World) ----
        m_ctx->PSSetShaderResources(0, 2, nullSrvs2);
        ID3D11ShaderResourceView* dofIn[2] = { skinnedSrv, m_depthSrv };
        m_ctx->OMSetRenderTargets(1, &m_postHdrARtv, nullptr);
        m_ctx->PSSetShaderResources(0, 2, dofIn);
        m_ctx->PSSetShader(isWorld ? m_psDofMotionWorld : m_psDofMotionConcert, nullptr, 0);
        m_ctx->Draw(3, 0);
        Stamp(GpuPass::DofMotion);

        // ---- Pass 2C: HDR Bloom Extract -> BlurH -> BlurV (x2) ----
        m_ctx->PSSetShaderResources(0, 2, nullSrvs2);
        m_ctx->RSSetViewports(1, &vpHalf);
        m_ctx->OMSetRenderTargets(1, &m_bloomARtv, nullptr);
        m_ctx->PSSetShaderResources(0, 1, &m_postHdrASrv);
        m_ctx->PSSetShader(m_psExtract, nullptr, 0);
        m_ctx->Draw(3, 0);
        Stamp(GpuPass::BloomExtract);

        for (int bPass = 0; bPass < 2; ++bPass) {
            m_ctx->PSSetShaderResources(0, 2, nullSrvs2);
            m_ctx->OMSetRenderTargets(1, &m_bloomBRtv, nullptr);
            m_ctx->PSSetShaderResources(0, 1, &m_bloomASrv);
            m_ctx->PSSetShader(m_psBlurH, nullptr, 0);
            m_ctx->Draw(3, 0);

            m_ctx->PSSetShaderResources(0, 2, nullSrvs2);
            m_ctx->OMSetRenderTargets(1, &m_bloomARtv, nullptr);
            m_ctx->PSSetShaderResources(0, 1, &m_bloomBSrv);
            m_ctx->PSSetShader(m_psBlurV, nullptr, 0);
            m_ctx->Draw(3, 0);
        }
        Stamp(GpuPass::BloomBlur);

        // ---- Pass 2D: Anamorphic Lens Flare + Ghosts + Halo + Starburst ----
        const bool simpleWorld = m_psCompWorldSimple && UseSimpleWorldComposite(isWorld, input.cb);
        auto runFlarePass = [&](ID3D11RenderTargetView* target, ID3D11ShaderResourceView* source,
                                ID3D11PixelShader* shader, GpuPass pass) {
            if (!simpleWorld) {
                m_ctx->PSSetShaderResources(0, 2, nullSrvs2);
                m_ctx->OMSetRenderTargets(1, &target, nullptr);
                m_ctx->PSSetShaderResources(0, 1, &source);
                m_ctx->PSSetShader(shader, nullptr, 0);
                m_ctx->Draw(3, 0);
            }
            Stamp(pass);
        };
        runFlarePass(m_flareARtv, m_postHdrASrv, m_psFlareExtract, GpuPass::FlareExtract);
        runFlarePass(m_flareBRtv, m_flareASrv,   m_psAnamBlurH,    GpuPass::FlareBlur);
        runFlarePass(m_flareARtv, m_flareBSrv,   m_psAnamGhosts,   GpuPass::FlareGhosts);

        // ---- Pass 3: Final ACES Filmic Composite + GPU Glass HUD ----
        m_ctx->PSSetShaderResources(0, 4, nullSrvs4);
        m_ctx->RSSetViewports(1, &vpFull);
        m_ctx->OMSetRenderTargets(1, &m_backRtv, nullptr);
        ID3D11ShaderResourceView* compSrvs[4] = { m_postHdrASrv, m_bloomASrv, nullptr, simpleWorld ? nullptr : m_flareASrv };
        m_ctx->PSSetShaderResources(0, 4, compSrvs);
        m_ctx->PSSetShader(simpleWorld ? m_psCompWorldSimple : (isWorld ? m_psCompWorld : m_psCompConcert), nullptr, 0);
        m_ctx->Draw(3, 0);
        m_ctx->PSSetShaderResources(0, 4, nullSrvs4);
        Stamp(GpuPass::Composite);
        m_times.recordMs = CrowdNowMs() - recordStart;

        if (captureBmp && !bmpPath.empty()) {
            CaptureBackbuffer(bmpPath);
        }
        if (recordTs) {
            Stamp(GpuPass::Capture);
            m_ctx->End(m_tsDisjoint[m_tsSlot]);
            m_tsPending[m_tsSlot] = true;
            m_tsFrameIdx[m_tsSlot] = m_passFrame++;
        }

        if (skipPresent) {
            if (m_crowd) m_crowdDraws.EndFrame();
            const double submitStart = CrowdNowMs();
            m_ctx->Flush();
            m_times.submitMs += CrowdNowMs() - submitStart;
        } else if (m_swap) {
            const UINT sync = m_cfg.vsync ? 1u : 0u;
            const UINT flags = (!m_cfg.vsync && m_allowTearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
            if (m_crowd) m_crowdDraws.EndFrame();
            const double presentStart = CrowdNowMs();
            const HRESULT hr = m_swap->Present(sync, flags);
            m_times.presentMs = CrowdNowMs() - presentStart;
            if (FAILED(hr)) {
                m_lastError = "IDXGISwapChain::Present failed";
                return false;
            }
        } else if (m_crowd) {
            m_crowdDraws.EndFrame();
            const double submitStart = CrowdNowMs();
            m_ctx->Flush();
            m_times.submitMs += CrowdNowMs() - submitStart;
        } else {
            // Offscreen mode: flush and synchronize GPU completion
            const double submitStart = CrowdNowMs();
            m_ctx->Flush();
            const double waitStart = CrowdNowMs();
            m_times.submitMs += waitStart - submitStart;
            WaitIdle();
            m_times.waitMs += CrowdNowMs() - waitStart;
        }
        return true;
    }

    void CaptureBackbuffer(const std::string& path) {
        std::string ignoreErr;
        if (!m_readback && !CreateReadbackTexture(ignoreErr)) return;
        m_ctx->CopyResource(m_readback, m_backTex);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(m_ctx->Map(m_readback, 0, D3D11_MAP_READ, 0, &map))) {
            SaveBmpBGRA(path, m_width, m_height, (const uint8_t*)map.pData, map.RowPitch);
            m_ctx->Unmap(m_readback, 0);
        }
    }

    // Persistent device configuration & diagnostics
    BenchConfig       m_cfg{};
    GpuInfo           m_gpuInfo{};
    FrameTimes        m_times{};
    double            m_initLoadMs = 0.0;
    double            m_lastSwitchUploadMs = 0.0;
    std::string       m_lastError;

    // Crowd subsystem (CPU-limited segments)
    CrowdSim*         m_crowd = nullptr;
    const CrowdFrame* m_crowdFrame = nullptr;
    CrowdD3D11        m_crowdDraws;

    // Active scene state
    SceneId           m_sceneId = SceneId::Concert;
    SceneGeometry     m_geom{};
    uint32_t          m_width = 0, m_height = 0, m_halfW = 0, m_halfH = 0, m_cubeSize = 384;
    uint32_t          m_nagiIndexCount = 0;
    uint32_t          m_solidInstCapacity = 0;
    uint32_t          m_shadowMapSize = 0;
    bool              m_allowTearing = false;
    bool              m_cubeReady = false;
    bool              m_solidInstDynamic = false;
    bool              m_studioLoaded = false;
    bool              m_usesRoadFilter = false;
    bool              m_usesShadowPass = false;
    bool              m_usesStreetStream = false;
    bool              m_sceneLoaded = false;

    // Persistent device & shared render targets
    ID3D11Device*             m_dev = nullptr;
    ID3D11DeviceContext*      m_ctx = nullptr;
    IDXGISwapChain1*          m_swap = nullptr;
    ID3D11Texture2D*          m_backTex = nullptr;
    ID3D11RenderTargetView*   m_backRtv = nullptr;
    ID3D11Texture2D*          m_sceneHdrTex = nullptr;
    ID3D11RenderTargetView*   m_sceneHdrRtv = nullptr;
    ID3D11ShaderResourceView* m_sceneHdrSrv = nullptr;
    ID3D11Texture2D*          m_postHdrATex = nullptr;
    ID3D11RenderTargetView*   m_postHdrARtv = nullptr;
    ID3D11ShaderResourceView* m_postHdrASrv = nullptr;
    ID3D11Texture2D*          m_postHdrBTex = nullptr;
    ID3D11RenderTargetView*   m_postHdrBRtv = nullptr;
    ID3D11ShaderResourceView* m_postHdrBSrv = nullptr;
    ID3D11Texture2D*          m_bloomATex = nullptr;
    ID3D11RenderTargetView*   m_bloomARtv = nullptr;
    ID3D11ShaderResourceView* m_bloomASrv = nullptr;
    ID3D11Texture2D*          m_bloomBTex = nullptr;
    ID3D11RenderTargetView*   m_bloomBRtv = nullptr;
    ID3D11ShaderResourceView* m_bloomBSrv = nullptr;
    ID3D11Texture2D*          m_flareATex = nullptr;
    ID3D11RenderTargetView*   m_flareARtv = nullptr;
    ID3D11ShaderResourceView* m_flareASrv = nullptr;
    ID3D11Texture2D*          m_flareBTex = nullptr;
    ID3D11RenderTargetView*   m_flareBRtv = nullptr;
    ID3D11ShaderResourceView* m_flareBSrv = nullptr;
    ID3D11Texture2D*          m_depthTex = nullptr;
    ID3D11DepthStencilView*   m_dsv = nullptr;
    ID3D11ShaderResourceView* m_depthSrv = nullptr;
    ID3D11Texture2D*          m_roadTex = nullptr;
    ID3D11RenderTargetView*   m_roadRtv = nullptr;
    ID3D11ShaderResourceView* m_roadSrv = nullptr;
    ID3D11Texture2D*          m_roadDepthTex = nullptr;
    ID3D11DepthStencilView*   m_roadDsv = nullptr;
    ID3D11Texture2D*          m_envCubeTex = nullptr;
    ID3D11RenderTargetView*   m_envCubeRtv[6]{};
    ID3D11ShaderResourceView* m_envCubeSrv = nullptr;
    ID3D11Texture2D*          m_cubeDepthTex = nullptr;
    ID3D11DepthStencilView*   m_cubeDsv = nullptr;
    ID3D11Texture2D*          m_readback = nullptr;

    // Persistent pre-compiled DXBC shaders (Concert + World + Post/Display)
    ID3D11VertexShader*       m_vsFull = nullptr;
    ID3D11PixelShader*        m_psSky = nullptr;
    ID3D11VertexShader*       m_vsScene = nullptr;
    ID3D11PixelShader*        m_psScene = nullptr;
    ID3D11VertexShader*       m_vsNagi = nullptr;
    ID3D11PixelShader*        m_psNagi = nullptr;
    ID3D11VertexShader*       m_vsPart = nullptr;
    ID3D11PixelShader*        m_psPart = nullptr;
    ID3D11PixelShader*        m_psWorldSky = nullptr;
    ID3D11VertexShader*       m_vsWorldScene = nullptr;
    ID3D11PixelShader*        m_psWorldRoad = nullptr;
    ID3D11PixelShader*        m_psWorldScene = nullptr;
    ID3D11VertexShader*       m_vsWorldPart = nullptr;
    ID3D11PixelShader*        m_psWorldPart = nullptr;
    ID3D11VertexShader*       m_vsShadow = nullptr;
    ID3D11PixelShader*        m_psShadow = nullptr;
    ID3D11PixelShader*        m_psExtract = nullptr;
    ID3D11PixelShader*        m_psBlurH = nullptr;
    ID3D11PixelShader*        m_psBlurV = nullptr;
    ID3D11PixelShader*        m_psSsssH = nullptr;
    ID3D11PixelShader*        m_psSsssV = nullptr;
    ID3D11PixelShader*        m_psDofMotionConcert = nullptr;
    ID3D11PixelShader*        m_psDofMotionWorld = nullptr;
    ID3D11PixelShader*        m_psFlareExtract = nullptr;
    ID3D11PixelShader*        m_psAnamBlurH = nullptr;
    ID3D11PixelShader*        m_psAnamGhosts = nullptr;
    ID3D11PixelShader*        m_psCompConcert = nullptr;
    ID3D11PixelShader*        m_psCompWorld = nullptr;
    ID3D11PixelShader*        m_psCompWorldSimple = nullptr;
    ID3D11InputLayout*        m_ilScene = nullptr;
    ID3D11InputLayout*        m_ilNagi = nullptr;

    // Persistent constant & motion buffers
    ID3D11Buffer*             m_frameCb = nullptr;
    ID3D11Buffer*             m_hudCb = nullptr;
    ID3D11Buffer*             m_boneCb = nullptr;
    ID3D11Buffer*             m_motionBuf = nullptr;
    ID3D11ShaderResourceView* m_motionSrv = nullptr;

    // Persistent pipeline states & samplers
    ID3D11RasterizerState*    m_rsCullBack = nullptr;
    ID3D11RasterizerState*    m_rsCullFront = nullptr;
    ID3D11RasterizerState*    m_rsCullNone = nullptr;
    ID3D11RasterizerState*    m_rsShadow = nullptr;
    ID3D11DepthStencilState*  m_dsLessWrite = nullptr;
    ID3D11DepthStencilState*  m_dsLessRead = nullptr;
    ID3D11DepthStencilState*  m_dsDisabled = nullptr;
    ID3D11BlendState*         m_bsOpaque = nullptr;
    ID3D11BlendState*         m_bsAlpha = nullptr;
    ID3D11BlendState*         m_bsAlphaRgb = nullptr;
    ID3D11BlendState*         m_bsAdditive = nullptr;
    ID3D11BlendState*         m_bsAdditiveRgb = nullptr;
    ID3D11SamplerState*       m_linearClamp = nullptr;
    ID3D11SamplerState*       m_anisoWrap = nullptr;
    ID3D11SamplerState*       m_shadowCmp = nullptr;
    ID3D11Query*              m_eventQuery = nullptr;

    // Scene-owned GPU resources (released & rebuilt on every LoadScene)
    ID3D11Buffer*             m_geomVb = nullptr;
    ID3D11Buffer*             m_geomIb = nullptr;
    ID3D11Buffer*             m_solidInstVb = nullptr;
    ID3D11Buffer*             m_partInstVb = nullptr;
    ID3D11Buffer*             m_nagiVb = nullptr;
    ID3D11Buffer*             m_nagiIb = nullptr;
    ID3D11Texture2D*          m_nagiAtlasTex = nullptr;
    ID3D11ShaderResourceView* m_nagiAtlasSrv = nullptr;
    ID3D11Texture2D*          m_streetTex = nullptr;
    ID3D11ShaderResourceView* m_streetSrv = nullptr;
    ID3D11Texture2D*          m_shadowMapTex = nullptr;
    ID3D11ShaderResourceView* m_shadowMapSrv = nullptr;
    ID3D11DepthStencilView*   m_shadowMapDsv = nullptr;
    ID3D11Texture2D*          m_matBaseTex = nullptr;
    ID3D11ShaderResourceView* m_matBaseSrv = nullptr;
    ID3D11Texture2D*          m_matNormalTex = nullptr;
    ID3D11ShaderResourceView* m_matNormalSrv = nullptr;
    ID3D11Texture2D*          m_matRoughTex = nullptr;
    ID3D11ShaderResourceView* m_matRoughSrv = nullptr;
    ID3D11Texture2D*          m_roomWindowsTex = nullptr;
    ID3D11ShaderResourceView* m_roomWindowsSrv = nullptr;
    ID3D11Texture2D*          m_skyCubeTex = nullptr;
    ID3D11ShaderResourceView* m_skyCubeSrv = nullptr;
    ID3D11Texture2D*          m_depthAoTex = nullptr;
    ID3D11ShaderResourceView* m_depthAoSrv = nullptr;
    ID3D11Texture2D* m_foliageTex = nullptr;
    ID3D11ShaderResourceView* m_foliageSrv = nullptr;
    ID3D11Texture2D*          m_screenReflTex = nullptr;
    ID3D11ShaderResourceView* m_screenReflSrv = nullptr;
    ID3D11Buffer*             m_materialInfoBuf = nullptr;
    ID3D11ShaderResourceView* m_materialInfoSrv = nullptr;

    // GPU pass timers (kTsSlots frames in flight, kGpuStampCount = 22 stamps/frame)
    static constexpr uint32_t kTsSlots = 4;
    GpuPassLog*               m_passLog = nullptr;
    bool                      m_tsReady = false;
    bool                      m_tsSuppress = false;
    ID3D11Query*              m_tsDisjoint[kTsSlots]{};
    ID3D11Query*              m_ts[kTsSlots][kGpuStampCount]{};
    bool                      m_tsPending[kTsSlots]{};
    uint32_t                  m_tsFrameIdx[kTsSlots]{};
    const char*               m_tsScene[kTsSlots]{ "concert", "concert", "concert", "concert" };
    uint32_t                  m_tsSlot = 0;
    uint32_t                  m_passFrame = 0;
};

IBenchBackend* CreateD3D11Backend() { return new D3D11Backend(); }

} // namespace nagi
