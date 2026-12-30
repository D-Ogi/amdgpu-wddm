/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "crowd_d3d11.h"
#include "job_pool.h"
#include "shaders_dxbc.h"

#include <algorithm>
#include <cstring>

namespace nagi {

namespace {

template <typename T>
void Release(T*& p) {
    if (p) { p->Release(); p = nullptr; }
}

} // namespace

bool CrowdD3D11::Initialize(ID3D11Device* dev, ID3D11DeviceContext* immediate, CrowdSim& sim, uint32_t width, uint32_t height, std::string& outError) {
    m_immediate = immediate;
    m_sim = &sim;
    m_width = width;
    m_height = height;
    const CrowdConfig& cfg = sim.Config();
    const CrowdAssets& assets = sim.Assets();
    HRESULT hr = S_OK;
    auto need = [&](HRESULT r) { if (SUCCEEDED(hr) && FAILED(r)) hr = r; };

    need(dev->CreateVertexShader(kDxbc_VS_Crowd, kDxbc_VS_Crowd_Size, nullptr, &m_vs));
    need(dev->CreateVertexShader(kDxbc_VS_CrowdShadow, kDxbc_VS_CrowdShadow_Size, nullptr, &m_vsShadow));
    need(dev->CreatePixelShader(kDxbc_PS_CrowdCloth, kDxbc_PS_CrowdCloth_Size, nullptr, &m_ps[kPipeCloth]));
    need(dev->CreatePixelShader(kDxbc_PS_CrowdSkin, kDxbc_PS_CrowdSkin_Size, nullptr, &m_ps[kPipeSkin]));
    need(dev->CreatePixelShader(kDxbc_PS_CrowdStage, kDxbc_PS_CrowdStage_Size, nullptr, &m_ps[kPipeStage]));
    need(dev->CreatePixelShader(kDxbc_PS_CrowdGlow, kDxbc_PS_CrowdGlow_Size, nullptr, &m_ps[kPipeGlow]));
    const D3D11_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    need(dev->CreateInputLayout(layout, 3, kDxbc_VS_Crowd, kDxbc_VS_Crowd_Size, &m_layout));

    for (uint32_t i = 0; i < kCrowdMeshes; ++i) {
        const auto& m = assets.meshes[i];
        m_indexCount[i] = (UINT)m.indices.size();
        D3D11_BUFFER_DESC bd{};
        bd.Usage = D3D11_USAGE_IMMUTABLE;
        bd.ByteWidth = (UINT)(m.vertices.size() * sizeof(Vertex));
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA data{ m.vertices.data(), 0, 0 };
        need(dev->CreateBuffer(&bd, &data, &m_vb[i]));
        bd.ByteWidth = m_indexCount[i] * 2;
        bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        data.pSysMem = m.indices.data();
        need(dev->CreateBuffer(&bd, &data, &m_ib[i]));
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = kCrowdTexSize;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    for (uint32_t t = 0; t < kCrowdMaterials * 2 && SUCCEEDED(hr); ++t) {
        const D3D11_SUBRESOURCE_DATA data{ assets.texels.data() + (size_t)t * kCrowdTexSize * kCrowdTexSize, kCrowdTexSize * 4, 0 };
        need(dev->CreateTexture2D(&td, &data, &m_textures[t]));
        if (m_textures[t]) need(dev->CreateShaderResourceView(m_textures[t], nullptr, &m_srvs[t]));
    }
    td.Width = td.Height = kCrowdShadowSize;
    td.Format = DXGI_FORMAT_R32_TYPELESS;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    need(dev->CreateTexture2D(&td, nullptr, &m_shadow));
    if (m_shadow) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = DXGI_FORMAT_D32_FLOAT;
        dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        need(dev->CreateDepthStencilView(m_shadow, &dv, &m_shadowDsv));
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R32_FLOAT;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
        need(dev->CreateShaderResourceView(m_shadow, &sv, &m_shadowSrv));
    }

    D3D11_BUFFER_DESC cb{};
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    cb.ByteWidth = sizeof(CrowdViewCB);
    need(dev->CreateBuffer(&cb, nullptr, &m_viewCb));
    const uint32_t workers = std::max(1u, cfg.recordThreads);
    cb.ByteWidth = sizeof(CrowdDrawCB);
    for (uint32_t w = 0; w < workers; ++w) {
        ID3D11Buffer* b = nullptr;
        need(dev->CreateBuffer(&cb, nullptr, &b));
        if (b) m_drawCbs.push_back(b);
    }
    if (workers > 1 || cfg.lists > 1) {
        for (uint32_t w = 0; w < workers; ++w) {
            ID3D11DeviceContext* c = nullptr;
            need(dev->CreateDeferredContext(0, &c));
            if (c) m_contexts.push_back(c);
        }
        m_lists.resize(cfg.lists, nullptr);
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    need(dev->CreateSamplerState(&sd, &m_sampler));
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_BACK;
    rd.FrontCounterClockwise = TRUE;
    rd.DepthClipEnable = TRUE;
    need(dev->CreateRasterizerState(&rd, &m_raster));
    rd.SlopeScaledDepthBias = 1.5f;
    need(dev->CreateRasterizerState(&rd, &m_rasterShadow));
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    need(dev->CreateDepthStencilState(&dd, &m_depth));
    const D3D11_QUERY_DESC qd{ D3D11_QUERY_EVENT, 0 };
    for (auto*& q : m_queries) need(dev->CreateQuery(&qd, &q));
    m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (FAILED(hr)) { outError = "crowd: creation of the D3D11 objects failed"; return false; }
    return true;
}

double CrowdD3D11::BeginFrame() {
    if (m_frame < kFrames) return 0.0;
    ID3D11Query* q = m_queries[m_frame % kFrames];
    const double t0 = CrowdNowMs();
    // D3D11 has no event for a query. A sleep of 0.1 ms costs less CPU time than a spin loop.
    while (m_immediate->GetData(q, nullptr, 0, 0) == S_FALSE) {
        LARGE_INTEGER due;
        due.QuadPart = -1000;
        if (m_timer && SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(m_timer, 5);
        else Sleep(1);
    }
    return CrowdNowMs() - t0;
}

void CrowdD3D11::EndFrame() {
    m_immediate->End(m_queries[m_frame % kFrames]);
    ++m_frame;
}

void CrowdD3D11::Record(ID3D11DeviceContext* ctx, ID3D11Buffer* drawCb, uint32_t list, uint32_t lists, const CrowdFrame& frame, ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv) {
    uint32_t first = 0, count = 0;
    CrowdListRange(frame, lists, list, first, count);
    ID3D11Buffer* cbs[2] = { m_viewCb, drawCb };
    ctx->VSSetConstantBuffers(0, 2, cbs);
    ctx->PSSetConstantBuffers(0, 2, cbs);
    ctx->PSSetSamplers(0, 1, &m_sampler);
    ctx->IASetInputLayout(m_layout);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->OMSetDepthStencilState(m_depth, 0);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    ID3D11ShaderResourceView* none[3] = {};
    if (first == 0) {
        ctx->PSSetShaderResources(0, 3, none);
        ctx->ClearDepthStencilView(m_shadowDsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
    }

    enum class Pass { None, Shadow, Main } pass = Pass::None;
    uint32_t mesh = UINT32_MAX, pipe = UINT32_MAX;
    const UINT stride = sizeof(Vertex), offset = 0;
    for (uint32_t i = first; i < first + count; ++i) {
        const CrowdDraw& d = frame.draws[i];
        const Pass want = (i < frame.shadowCount) ? Pass::Shadow : Pass::Main;
        if (pass != want) {
            const float w = (want == Pass::Shadow) ? (float)kCrowdShadowSize : (float)m_width, h = (want == Pass::Shadow) ? (float)kCrowdShadowSize : (float)m_height;
            const D3D11_VIEWPORT vp{ 0.0f, 0.0f, w, h, 0.0f, 1.0f };
            ctx->RSSetViewports(1, &vp);
            if (want == Pass::Shadow) {
                ctx->OMSetRenderTargets(0, nullptr, m_shadowDsv);
                ctx->RSSetState(m_rasterShadow);
                ctx->VSSetShader(m_vsShadow, nullptr, 0);
            } else {
                ctx->OMSetRenderTargets(1, &rtv, dsv);
                ctx->RSSetState(m_raster);
                ctx->VSSetShader(m_vs, nullptr, 0);
                ctx->PSSetShaderResources(2, 1, &m_shadowSrv);
            }
            pass = want;
        }
        if (pipe != d.pipe) { pipe = d.pipe; ctx->PSSetShader(m_ps[pipe], nullptr, 0); }
        if (mesh != d.mesh) {
            mesh = d.mesh;
            ctx->IASetVertexBuffers(0, 1, &m_vb[mesh], &stride, &offset);
            ctx->IASetIndexBuffer(m_ib[mesh], DXGI_FORMAT_R16_UINT, 0);
        }
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(ctx->Map(drawCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
            std::memcpy(map.pData, &frame.objects[d.object], sizeof(CrowdDrawCB));
            ctx->Unmap(drawCb, 0);
        }
        if (pass == Pass::Main) ctx->PSSetShaderResources(0, 2, &m_srvs[d.material * 2u]);
        ctx->DrawIndexed(m_indexCount[mesh], 0, 0);
    }
}

bool CrowdD3D11::Render(const CrowdFrame& frame, ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv, double& submitMs, std::string& outError) {
    if (frame.shadowCount >= frame.drawCount) { outError = "crowd: the main pass has no draws"; return false; }
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(m_immediate->Map(m_viewCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) { outError = "crowd: Map(view constants) failed"; return false; }
    std::memcpy(map.pData, &frame.view, sizeof(CrowdViewCB));
    m_immediate->Unmap(m_viewCb, 0);

    if (m_contexts.empty()) {
        Record(m_immediate, m_drawCbs[0], 0, 1, frame, rtv, dsv);
    } else {
        const uint32_t lists = (uint32_t)m_lists.size(), submits = std::clamp(m_sim->Config().submits, 1u, lists);
        for (uint32_t s = 0; s < submits; ++s) {
            const uint32_t begin = lists * s / submits, end = lists * (s + 1) / submits;
            m_sim->Pool().Run(end - begin, (uint32_t)m_contexts.size(), [&](uint32_t job, uint32_t worker) {
                Record(m_contexts[worker], m_drawCbs[worker], begin + job, lists, frame, rtv, dsv);
                m_contexts[worker]->FinishCommandList(FALSE, &m_lists[begin + job]);
            });
            const double t0 = CrowdNowMs();
            for (uint32_t l = begin; l < end; ++l) {
                if (!m_lists[l]) { outError = "crowd: FinishCommandList failed"; return false; }
                m_immediate->ExecuteCommandList(m_lists[l], FALSE);
                Release(m_lists[l]);
            }
            if (submits > 1) m_immediate->Flush();
            submitMs += CrowdNowMs() - t0;
        }
    }
    ID3D11ShaderResourceView* none[3] = {};
    m_immediate->PSSetShaderResources(0, 3, none);
    return true;
}

void CrowdD3D11::Shutdown() {
    for (auto*& l : m_lists) Release(l);
    for (auto*& c : m_contexts) Release(c);
    for (auto*& b : m_drawCbs) Release(b);
    m_lists.clear();
    m_contexts.clear();
    m_drawCbs.clear();
    for (auto*& q : m_queries) Release(q);
    for (auto*& s : m_srvs) Release(s);
    for (auto*& t : m_textures) Release(t);
    for (auto*& b : m_vb) Release(b);
    for (auto*& b : m_ib) Release(b);
    for (auto*& p : m_ps) Release(p);
    Release(m_vs); Release(m_vsShadow); Release(m_layout);
    Release(m_shadowSrv); Release(m_shadowDsv); Release(m_shadow);
    Release(m_viewCb); Release(m_sampler); Release(m_raster); Release(m_rasterShadow); Release(m_depth);
    if (m_timer) { CloseHandle(m_timer); m_timer = nullptr; }
    m_frame = 0;
}

} // namespace nagi
