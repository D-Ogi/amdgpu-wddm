/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "crowd_d3d12.h"
#include "d3d12_drain.h"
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

constexpr D3D12_RESOURCE_STATES kShaderRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = { r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
    return b;
}

D3D12_RESOURCE_DESC BufferDesc(uint64_t bytes) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = bytes;
    d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}

D3D12_CPU_DESCRIPTOR_HANDLE Offset(D3D12_CPU_DESCRIPTOR_HANDLE h, uint64_t n) { h.ptr += (SIZE_T)n; return h; }
D3D12_GPU_DESCRIPTOR_HANDLE Offset(D3D12_GPU_DESCRIPTOR_HANDLE h, uint64_t n) { h.ptr += n; return h; }

} // namespace

bool CrowdD3D12::Initialize(ID3D12Device* dev, ID3D12CommandQueue* queue, CrowdSim& sim, uint32_t width, uint32_t height, std::string& outError) {
    m_dev = dev;
    m_queue = queue;
    m_sim = &sim;
    m_width = width;
    m_height = height;
    m_maxDraws = sim.MaxDraws();
    m_descriptorSize = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    const uint32_t workers = std::max(1u, sim.Config().recordThreads);
    for (uint32_t i = 0; i < kFrames * workers; ++i) {
        ID3D12CommandAllocator* a = nullptr;
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) { outError = "crowd: CreateCommandAllocator failed"; return false; }
        m_allocators.push_back(a);
    }
    for (uint32_t i = 0; i < std::max(1u, sim.Config().lists); ++i) {
        ID3D12GraphicsCommandList* l = nullptr;
        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocators[0], nullptr, IID_PPV_ARGS(&l)))) { outError = "crowd: CreateCommandList failed"; return false; }
        l->Close();
        m_lists.push_back(l);
    }
    return CreatePipelines(outError) && Upload(outError);
}

bool CrowdD3D12::CreatePipelines(std::string& outError) {
    D3D12_DESCRIPTOR_RANGE material{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0 };
    D3D12_DESCRIPTOR_RANGE shadow{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, 0 };
    D3D12_ROOT_PARAMETER params[4]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor.ShaderRegister = 1;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable = { 1, &material };
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[3].DescriptorTable = { 1, &shadow };
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rs{ 4, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
    ID3DBlob* blob = nullptr;
    ID3DBlob* errors = nullptr;
    HRESULT hr = D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors);
    Release(errors);
    if (SUCCEEDED(hr)) hr = m_dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSig));
    Release(blob);
    if (FAILED(hr)) { outError = "crowd: CreateRootSignature failed"; return false; }

    const D3D12_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };
    const D3D12_SHADER_BYTECODE pixel[kCrowdPipes] = {
        { kDxbc_PS_CrowdCloth, kDxbc_PS_CrowdCloth_Size }, { kDxbc_PS_CrowdSkin, kDxbc_PS_CrowdSkin_Size },
        { kDxbc_PS_CrowdStage, kDxbc_PS_CrowdStage_Size }, { kDxbc_PS_CrowdGlow, kDxbc_PS_CrowdGlow_Size }, { nullptr, 0 },
    };
    for (uint32_t p = 0; p < kCrowdPipes; ++p) {
        const bool isShadow = (p == kPipeShadow);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
        d.pRootSignature = m_rootSig;
        d.VS = isShadow ? D3D12_SHADER_BYTECODE{ kDxbc_VS_CrowdShadow, kDxbc_VS_CrowdShadow_Size } : D3D12_SHADER_BYTECODE{ kDxbc_VS_Crowd, kDxbc_VS_Crowd_Size };
        d.PS = pixel[p];
        d.InputLayout = { layout, 3 };
        d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        d.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
        d.RasterizerState.FrontCounterClockwise = TRUE;
        d.RasterizerState.DepthClipEnable = TRUE;
        d.RasterizerState.SlopeScaledDepthBias = isShadow ? 1.5f : 0.0f;
        d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        d.DepthStencilState.DepthEnable = TRUE;
        d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        d.SampleMask = 0xFFFFFFFFu;
        d.NumRenderTargets = isShadow ? 0u : 1u;
        d.RTVFormats[0] = isShadow ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R16G16B16A16_FLOAT;
        d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        d.SampleDesc.Count = 1;
        if (FAILED(m_dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&m_psos[p])))) { outError = "crowd: CreateGraphicsPipelineState failed"; return false; }
    }
    return true;
}

bool CrowdD3D12::Upload(std::string& outError) {
    const CrowdAssets& assets = m_sim->Assets();
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    auto fail = [&](const char* what) { outError = std::string("crowd: ") + what + " failed"; return false; };

    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = kCrowdMaterials * 2;
    if (FAILED(m_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_cpuHeap)))) return fail("CreateDescriptorHeap(CPU)");
    hd.NumDescriptors = 1 + kFrames * m_maxDraws * 2; // slot 0 = shadow map
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(m_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_gpuHeap)))) return fail("CreateDescriptorHeap(GPU)");
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    hd.NumDescriptors = 1;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(m_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_dsvHeap)))) return fail("CreateDescriptorHeap(DSV)");

    // Shadow map
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = kCrowdShadowSize; td.Height = kCrowdShadowSize; td.DepthOrArraySize = 1; td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R32_TYPELESS;
    td.SampleDesc.Count = 1;
    td.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = DXGI_FORMAT_D32_FLOAT;
    clear.DepthStencil.Depth = 1.0f;
    if (FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &td, kShaderRead, &clear, IID_PPV_ARGS(&m_shadow)))) return fail("shadow map");
    D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format = DXGI_FORMAT_D32_FLOAT;
    dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    m_dev->CreateDepthStencilView(m_shadow, &dsv, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    m_dev->CreateShaderResourceView(m_shadow, &srv, m_gpuHeap->GetCPUDescriptorHandleForHeapStart());

    // Constants of all frames
    const D3D12_RESOURCE_DESC cbd = BufferDesc((uint64_t)kFrames * (sizeof(CrowdViewCB) + (uint64_t)m_maxDraws * sizeof(CrowdDrawCB)));
    if (FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &cbd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_constants))) ||
        FAILED(m_constants->Map(0, nullptr, (void**)&m_constantsPtr))) return fail("constant buffer");

    // Geometry and textures through one staging buffer
    constexpr uint64_t kRowPitch = 256; // 32 texels * 4 bytes, aligned
    static_assert(kCrowdTexSize * 4 <= kRowPitch);
    const uint64_t texBytes = ((uint64_t)kRowPitch * kCrowdTexSize + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~(uint64_t)(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
    uint64_t geometryBytes = 0;
    for (const auto& m : assets.meshes) geometryBytes += ((m.vertices.size() * sizeof(Vertex) + 255) & ~255ull) + ((m.indices.size() * 2 + 255) & ~255ull);
    const uint64_t texBase = (geometryBytes + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~(uint64_t)(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);

    ID3D12Resource* staging = nullptr;
    const D3D12_RESOURCE_DESC sd = BufferDesc(texBase + texBytes * kCrowdMaterials * 2);
    const D3D12_RESOURCE_DESC gd = BufferDesc(geometryBytes);
    uint8_t* dst = nullptr;
    if (FAILED(m_dev->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &sd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging)))) return fail("staging buffer");
    if (FAILED(staging->Map(0, nullptr, (void**)&dst)) ||
        FAILED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &gd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&m_geometry)))) {
        Release(staging);
        return fail("geometry buffer");
    }
    uint64_t offset = 0;
    for (uint32_t i = 0; i < kCrowdMeshes; ++i) {
        const auto& m = assets.meshes[i];
        const UINT vb = (UINT)(m.vertices.size() * sizeof(Vertex)), ib = (UINT)(m.indices.size() * 2);
        std::memcpy(dst + offset, m.vertices.data(), vb);
        m_vbv[i] = { m_geometry->GetGPUVirtualAddress() + offset, vb, sizeof(Vertex) };
        offset += (vb + 255u) & ~255u;
        std::memcpy(dst + offset, m.indices.data(), ib);
        m_ibv[i] = { m_geometry->GetGPUVirtualAddress() + offset, ib, DXGI_FORMAT_R16_UINT };
        offset += (ib + 255u) & ~255u;
    }

    ID3D12GraphicsCommandList* cmd = m_lists[0];
    cmd->Reset(m_allocators[0], nullptr);
    cmd->CopyBufferRegion(m_geometry, 0, staging, 0, geometryBytes);
    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    barriers.push_back(Transition(m_geometry, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER));
    td.Width = kCrowdTexSize; td.Height = kCrowdTexSize;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.Flags = D3D12_RESOURCE_FLAG_NONE;
    srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    bool ok = true;
    for (uint32_t t = 0; t < kCrowdMaterials * 2 && ok; ++t) {
        ok = SUCCEEDED(m_dev->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_textures[t])));
        if (!ok) break;
        const uint64_t base = texBase + texBytes * t;
        for (uint32_t y = 0; y < kCrowdTexSize; ++y)
            std::memcpy(dst + base + y * kRowPitch, assets.texels.data() + ((size_t)t * kCrowdTexSize + y) * kCrowdTexSize, kCrowdTexSize * 4);
        D3D12_TEXTURE_COPY_LOCATION to{}, from{};
        to.pResource = m_textures[t];
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.pResource = staging;
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = { base, { DXGI_FORMAT_R8G8B8A8_UNORM, kCrowdTexSize, kCrowdTexSize, 1, (UINT)kRowPitch } };
        cmd->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        barriers.push_back(Transition(m_textures[t], D3D12_RESOURCE_STATE_COPY_DEST, kShaderRead));
        m_dev->CreateShaderResourceView(m_textures[t], &srv, Offset(m_cpuHeap->GetCPUDescriptorHandleForHeapStart(), (uint64_t)t * m_descriptorSize));
    }
    cmd->ResourceBarrier((UINT)barriers.size(), barriers.data());
    cmd->Close();
    ID3D12Fence* fence = nullptr;
    if (ok) ok = SUCCEEDED(m_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    bool safeToRelease = true;
    if (ok) {
        ID3D12CommandList* lists[] = { cmd };
        m_queue->ExecuteCommandLists(1, lists);
        const bool signaled = SUCCEEDED(m_queue->Signal(fence, 1));
        const bool waited = signaled && SUCCEEDED(fence->SetEventOnCompletion(1, nullptr));
        const UINT64 completed = fence->GetCompletedValue();
        if (!waited || completed == UINT64_MAX || completed < 1u) {
            ok = false;
            safeToRelease = (completed == UINT64_MAX) || IsD3D12DeviceRemoved(m_dev);
        }
    }
    if (safeToRelease) {
        Release(fence);
        Release(staging);
    }
    return ok ? true : fail("textures");
}

void CrowdD3D12::Record(uint32_t frameIndex, uint32_t worker, uint32_t list, const CrowdFrame& frame, D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_CPU_DESCRIPTOR_HANDLE dsv) {
    ID3D12GraphicsCommandList* cmd = m_lists[list];
    cmd->Reset(m_allocators[(size_t)frameIndex * (m_allocators.size() / kFrames) + worker], nullptr);

    uint32_t first = 0, count = 0;
    CrowdListRange(frame, (uint32_t)m_lists.size(), list, first, count);
    const uint64_t frameBytes = sizeof(CrowdViewCB) + (uint64_t)m_maxDraws * sizeof(CrowdDrawCB);
    const uint64_t viewOffset = frameIndex * frameBytes, drawOffset = viewOffset + sizeof(CrowdViewCB);
    const D3D12_GPU_VIRTUAL_ADDRESS constants = m_constants->GetGPUVirtualAddress();
    const D3D12_CPU_DESCRIPTOR_HANDLE srcHeap = m_cpuHeap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_CPU_DESCRIPTOR_HANDLE cpuHeap = m_gpuHeap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_GPU_DESCRIPTOR_HANDLE gpuHeap = m_gpuHeap->GetGPUDescriptorHandleForHeapStart();
    const D3D12_CPU_DESCRIPTOR_HANDLE shadowDsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();

    cmd->SetDescriptorHeaps(1, &m_gpuHeap);
    cmd->SetGraphicsRootSignature(m_rootSig);
    cmd->SetGraphicsRootConstantBufferView(0, constants + viewOffset);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (first == 0) {
        const auto b = Transition(m_shadow, kShaderRead, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        cmd->ResourceBarrier(1, &b);
        cmd->ClearDepthStencilView(shadowDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    }

    enum class Pass { None, Shadow, Main } pass = Pass::None;
    uint32_t mesh = UINT32_MAX, pipe = UINT32_MAX;
    for (uint32_t i = first; i < first + count; ++i) {
        const CrowdDraw& d = frame.draws[i];
        const Pass want = (i < frame.shadowCount) ? Pass::Shadow : Pass::Main;
        if (pass != want) {
            if (i == frame.shadowCount) {
                const auto b = Transition(m_shadow, D3D12_RESOURCE_STATE_DEPTH_WRITE, kShaderRead);
                cmd->ResourceBarrier(1, &b);
            }
            const float w = (want == Pass::Shadow) ? (float)kCrowdShadowSize : (float)m_width, h = (want == Pass::Shadow) ? (float)kCrowdShadowSize : (float)m_height;
            const D3D12_VIEWPORT vp{ 0.0f, 0.0f, w, h, 0.0f, 1.0f };
            const D3D12_RECT sc{ 0, 0, (LONG)w, (LONG)h };
            cmd->RSSetViewports(1, &vp);
            cmd->RSSetScissorRects(1, &sc);
            if (want == Pass::Shadow) {
                cmd->OMSetRenderTargets(0, nullptr, FALSE, &shadowDsv);
            } else {
                cmd->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
                cmd->SetGraphicsRootDescriptorTable(3, gpuHeap);
            }
            pass = want;
        }
        if (pipe != d.pipe) { pipe = d.pipe; cmd->SetPipelineState(m_psos[pipe]); }
        if (mesh != d.mesh) {
            mesh = d.mesh;
            cmd->IASetVertexBuffers(0, 1, &m_vbv[mesh]);
            cmd->IASetIndexBuffer(&m_ibv[mesh]);
        }
        const uint64_t cb = drawOffset + (uint64_t)i * sizeof(CrowdDrawCB);
        std::memcpy(m_constantsPtr + cb, &frame.objects[d.object], sizeof(CrowdDrawCB));
        cmd->SetGraphicsRootConstantBufferView(1, constants + cb);
        if (pass == Pass::Main) {
            const uint64_t slot = (1ull + ((uint64_t)frameIndex * m_maxDraws + i) * 2) * m_descriptorSize;
            m_dev->CopyDescriptorsSimple(2, Offset(cpuHeap, slot), Offset(srcHeap, (uint64_t)d.material * 2 * m_descriptorSize), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            cmd->SetGraphicsRootDescriptorTable(2, Offset(gpuHeap, slot));
        }
        cmd->DrawIndexedInstanced(m_ibv[mesh].SizeInBytes / 2, 1, 0, 0, 0);
    }
    cmd->Close();
}

bool CrowdD3D12::Render(uint32_t frameIndex, const CrowdFrame& frame, D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_CPU_DESCRIPTOR_HANDLE dsv, double& submitMs, std::string& outError) {
    if (frame.drawCount > m_maxDraws || frame.shadowCount >= frame.drawCount) { outError = "crowd: draw count out of range"; return false; }
    const size_t workers = m_allocators.size() / kFrames;
    for (size_t w = 0; w < workers; ++w) m_allocators[frameIndex * workers + w]->Reset();
    std::memcpy(m_constantsPtr + frameIndex * (sizeof(CrowdViewCB) + (uint64_t)m_maxDraws * sizeof(CrowdDrawCB)), &frame.view, sizeof(CrowdViewCB));

    const uint32_t lists = (uint32_t)m_lists.size(), submits = std::clamp(m_sim->Config().submits, 1u, lists);
    for (uint32_t s = 0; s < submits; ++s) {
        const uint32_t begin = lists * s / submits, end = lists * (s + 1) / submits;
        m_sim->Pool().Run(end - begin, (uint32_t)workers, [&](uint32_t job, uint32_t worker) { Record(frameIndex, worker, begin + job, frame, rtv, dsv); });
        const double t0 = CrowdNowMs();
        m_queue->ExecuteCommandLists(end - begin, (ID3D12CommandList* const*)&m_lists[begin]);
        submitMs += CrowdNowMs() - t0;
    }
    return true;
}

void CrowdD3D12::Shutdown() {
    if (m_constants && m_constantsPtr) m_constants->Unmap(0, nullptr);
    m_constantsPtr = nullptr;
    for (auto*& l : m_lists) Release(l);
    for (auto*& a : m_allocators) Release(a);
    m_lists.clear();
    m_allocators.clear();
    for (auto*& t : m_textures) Release(t);
    for (auto*& p : m_psos) Release(p);
    Release(m_constants); Release(m_shadow); Release(m_geometry); Release(m_rootSig);
    Release(m_cpuHeap); Release(m_gpuHeap); Release(m_dsvHeap);
}

void CrowdD3D12::AbandonForUnsafeTeardown() noexcept {
    m_constantsPtr = nullptr;
    m_lists.clear();
    m_allocators.clear();
    for (auto*& t : m_textures) t = nullptr;
    for (auto*& p : m_psos) p = nullptr;
    m_constants = nullptr;
    m_shadow = nullptr;
    m_geometry = nullptr;
    m_rootSig = nullptr;
    m_cpuHeap = nullptr;
    m_gpuHeap = nullptr;
    m_dsvHeap = nullptr;
    m_dev = nullptr;
    m_queue = nullptr;
}

} // namespace nagi
