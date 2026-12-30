/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#include "crowd.h"

#include <d3d11.h>

namespace nagi {

// Records and submits the draws of a CrowdFrame with D3D11. One list on one thread uses the immediate context. Each other
// configuration uses one deferred context for each worker and ExecuteCommandList.
// One draw = one Map(WRITE_DISCARD) of a 256 B constant buffer + two shader resource views.
class CrowdD3D11 {
public:
    static constexpr uint32_t kFrames = 2;

    ~CrowdD3D11() { Shutdown(); }
    bool Initialize(ID3D11Device* dev, ID3D11DeviceContext* immediate, CrowdSim& sim, uint32_t width, uint32_t height, std::string& outError);
    // Waits until the GPU has completed the frame before the last one. Returns the wait time in ms.
    double BeginFrame();
    // Changes most of the state of the immediate context.
    bool Render(const CrowdFrame& frame, ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv, double& submitMs, std::string& outError);
    void EndFrame();
    void Shutdown();

private:
    void Record(ID3D11DeviceContext* ctx, ID3D11Buffer* drawCb, uint32_t list, uint32_t lists, const CrowdFrame& frame, ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv);

    ID3D11DeviceContext* m_immediate = nullptr; // not owned
    CrowdSim*            m_sim = nullptr;
    uint32_t             m_width = 0, m_height = 0;

    ID3D11VertexShader*       m_vs = nullptr;
    ID3D11VertexShader*       m_vsShadow = nullptr;
    ID3D11PixelShader*        m_ps[kCrowdPipes]{};
    ID3D11InputLayout*        m_layout = nullptr;
    ID3D11Buffer*             m_vb[kCrowdMeshes]{};
    ID3D11Buffer*             m_ib[kCrowdMeshes]{};
    UINT                      m_indexCount[kCrowdMeshes]{};
    ID3D11Texture2D*          m_textures[kCrowdMaterials * 2]{};
    ID3D11ShaderResourceView* m_srvs[kCrowdMaterials * 2]{};
    ID3D11Texture2D*          m_shadow = nullptr;
    ID3D11DepthStencilView*   m_shadowDsv = nullptr;
    ID3D11ShaderResourceView* m_shadowSrv = nullptr;
    ID3D11Buffer*             m_viewCb = nullptr;
    ID3D11SamplerState*       m_sampler = nullptr;
    ID3D11RasterizerState*    m_raster = nullptr;
    ID3D11RasterizerState*    m_rasterShadow = nullptr;
    ID3D11DepthStencilState*  m_depth = nullptr;
    ID3D11Query*              m_queries[kFrames]{};
    uint64_t                  m_frame = 0;
    HANDLE                    m_timer = nullptr;

    std::vector<ID3D11DeviceContext*> m_contexts; // one for each worker, empty = immediate context only
    std::vector<ID3D11Buffer*>        m_drawCbs;  // one for each worker
    std::vector<ID3D11CommandList*>   m_lists;
};

} // namespace nagi
