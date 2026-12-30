/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#include "crowd.h"

#include <d3d12.h>

namespace nagi {

// Records and submits the draws of a CrowdFrame on a D3D12 direct queue.
// One draw = one 256 B constant block (root CBV) + two descriptors copied into the shader-visible heap (table).
class CrowdD3D12 {
public:
    static constexpr uint32_t kFrames = 2;

    ~CrowdD3D12() { Shutdown(); }
    // Uploads the assets with `queue` and waits until the copy is complete.
    bool Initialize(ID3D12Device* dev, ID3D12CommandQueue* queue, CrowdSim& sim, uint32_t width, uint32_t height, std::string& outError);
    // The scene target must be in RENDER_TARGET state and the depth buffer in DEPTH_WRITE state. Adds the time of the
    // ExecuteCommandLists calls to submitMs. The GPU must be done with the last use of `frameIndex`.
    bool Render(uint32_t frameIndex, const CrowdFrame& frame, D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                double& submitMs, std::string& outError);
    void Shutdown();
    // Detaches all COM pointers without releasing them when queue drain fails on a live device.
    void AbandonForUnsafeTeardown() noexcept;

private:
    bool CreatePipelines(std::string& outError);
    bool Upload(std::string& outError);
    void Record(uint32_t frameIndex, uint32_t worker, uint32_t list, const CrowdFrame& frame, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                D3D12_CPU_DESCRIPTOR_HANDLE dsv);

    ID3D12Device*       m_dev = nullptr;   // not owned
    ID3D12CommandQueue* m_queue = nullptr; // not owned
    CrowdSim*           m_sim = nullptr;
    uint32_t            m_width = 0, m_height = 0, m_maxDraws = 0, m_descriptorSize = 0;

    ID3D12RootSignature*   m_rootSig = nullptr;
    ID3D12PipelineState*   m_psos[kCrowdPipes]{};
    ID3D12Resource*        m_geometry = nullptr;
    ID3D12Resource*        m_textures[kCrowdMaterials * 2]{};
    ID3D12Resource*        m_shadow = nullptr;
    ID3D12Resource*        m_constants = nullptr;
    uint8_t*               m_constantsPtr = nullptr;
    ID3D12DescriptorHeap*  m_cpuHeap = nullptr;
    ID3D12DescriptorHeap*  m_gpuHeap = nullptr;
    ID3D12DescriptorHeap*  m_dsvHeap = nullptr;
    D3D12_VERTEX_BUFFER_VIEW m_vbv[kCrowdMeshes]{};
    D3D12_INDEX_BUFFER_VIEW  m_ibv[kCrowdMeshes]{};

    std::vector<ID3D12CommandAllocator*>    m_allocators; // [frame * workers + worker]
    std::vector<ID3D12GraphicsCommandList*> m_lists;      // [list]
};

} // namespace nagi
