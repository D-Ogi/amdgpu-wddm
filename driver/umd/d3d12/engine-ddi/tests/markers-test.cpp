// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Native host unit test for BD-506 engine-ddi batched markers, ExecuteBundle expansion,
// COPY/COMPUTE queue timestamp heap types, 32-bit sequence high-word splitting, and V10 history cleanup.
#include "internal.h"
#include "markers.h"
#include "partial-library.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool ok, const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", buf);
    if (!ok) ++g_failures;
}

struct RecordedOp {
    enum Kind { Draw, Dispatch, CopyBuf, WriteTs, ExecBundle, ExecBundleTs, Resolve } kind;
    void* list = nullptr;
    void* heap = nullptr;
    uint32_t slot = 0;
    uint32_t count = 0;
    uint64_t offset = 0;
    bool top_of_pipe = false;
};

struct HistoryAlloc {
    VkDeviceMemory handle{};
    std::vector<uint8_t> bytes;
    bool mapped = false;
    bool freed = false;
};

struct FakeEngine;

struct FakeQueryHeap final : ID3D12QueryHeap {
    FakeEngine* eng = nullptr;
    D3D12_QUERY_HEAP_TYPE type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    UINT count = 0;
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
};

struct FakeHeap final : ID3D12Heap {
    FakeEngine* eng = nullptr;
    HistoryAlloc* alloc = nullptr;
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    D3D12_HEAP_DESC STDMETHODCALLTYPE GetDesc() override { return {}; }
};

struct FakeResource final : ID3D12Resource {
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Map(UINT, const D3D12_RANGE*, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE Unmap(UINT, const D3D12_RANGE*) override {}
    D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { return {}; }
    D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override { return 0x10000; }
    HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT, UINT) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D12_BOX*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS*) override {
        return E_NOTIMPL;
    }
};

struct FakeAllocator final : ID3D12CommandAllocator {
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    unsigned resets = 0;
    HRESULT STDMETHODCALLTYPE Reset() override { ++resets; return S_OK; }
};

struct FakeFence final : ID3D12Fence {
    std::atomic<UINT64> completed{0};
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return completed.load(); }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE h) override {
        if (h) SetEvent(h);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Signal(UINT64 v) override {
        completed.store(v);
        return S_OK;
    }
};

struct FakeCommandList final : ID3D12GraphicsCommandList {
    FakeEngine* eng = nullptr;
    D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(ID3D12GraphicsCommandList) || riid == __uuidof(ID3D12CommandList) ||
            riid == __uuidof(IUnknown)) {
            AddRef();
            *out = this;
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() override { return type; }
    HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator*, ID3D12PipelineState*) override { return S_OK; }
    void STDMETHODCALLTYPE ClearState(ID3D12PipelineState*) override {}
    void STDMETHODCALLTYPE DrawInstanced(UINT, UINT, UINT, UINT) override;
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT, UINT, UINT, INT, UINT) override {}
    void STDMETHODCALLTYPE Dispatch(UINT, UINT, UINT) override;
    void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64) override;
    void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT,
                                             const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*) override {}
    void STDMETHODCALLTYPE CopyResource(ID3D12Resource*, ID3D12Resource*) override {}
    void STDMETHODCALLTYPE CopyTiles(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
                                     const D3D12_TILE_REGION_SIZE*, ID3D12Resource*, UINT64,
                                     D3D12_TILE_COPY_FLAGS) override {}
    void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource*, UINT, ID3D12Resource*, UINT, DXGI_FORMAT) override {}
    void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY) override {}
    void STDMETHODCALLTYPE RSSetViewports(UINT, const D3D12_VIEWPORT*) override {}
    void STDMETHODCALLTYPE RSSetScissorRects(UINT, const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT[4]) override {}
    void STDMETHODCALLTYPE OMSetStencilRef(UINT) override {}
    void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState*) override {}
    void STDMETHODCALLTYPE ResourceBarrier(UINT, const D3D12_RESOURCE_BARRIER*) override {}
    void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList* b) override;
    void STDMETHODCALLTYPE SetDescriptorHeaps(UINT, ID3D12DescriptorHeap* const*) override {}
    void STDMETHODCALLTYPE SetComputeRootSignature(ID3D12RootSignature*) override {}
    void STDMETHODCALLTYPE SetGraphicsRootSignature(ID3D12RootSignature*) override {}
    void STDMETHODCALLTYPE SetComputeRootDescriptorTable(UINT, D3D12_GPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE SetGraphicsRootDescriptorTable(UINT, D3D12_GPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE SetComputeRoot32BitConstant(UINT, UINT, UINT) override {}
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstant(UINT, UINT, UINT) override {}
    void STDMETHODCALLTYPE SetComputeRoot32BitConstants(UINT, UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstants(UINT, UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE SetComputeRootConstantBufferView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetGraphicsRootConstantBufferView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetComputeRootShaderResourceView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetGraphicsRootShaderResourceView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetComputeRootUnorderedAccessView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetGraphicsRootUnorderedAccessView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW*) override {}
    void STDMETHODCALLTYPE IASetVertexBuffers(UINT, UINT, const D3D12_VERTEX_BUFFER_VIEW*) override {}
    void STDMETHODCALLTYPE SOSetTargets(UINT, UINT, const D3D12_STREAM_OUTPUT_BUFFER_VIEW*) override {}
    void STDMETHODCALLTYPE OMSetRenderTargets(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL,
                                              const D3D12_CPU_DESCRIPTOR_HANDLE*) override {}
    void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CLEAR_FLAGS, FLOAT, UINT8, UINT,
                                                 const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE, const FLOAT[4], UINT,
                                                 const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                        ID3D12Resource*, const UINT[4], UINT,
                                                        const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                         ID3D12Resource*, const FLOAT[4], UINT,
                                                         const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE DiscardResource(ID3D12Resource*, const D3D12_DISCARD_REGION*) override {}
    void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT) override {}
    void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT) override {}
    void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT, UINT, ID3D12Resource*,
                                            UINT64) override;
    void STDMETHODCALLTYPE SetPredication(ID3D12Resource*, UINT64, D3D12_PREDICATION_OP) override {}
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature*, UINT, ID3D12Resource*, UINT64, ID3D12Resource*,
                                           UINT64) override {}
};

struct FakeQueue final : ID3D12CommandQueue {
    FakeEngine* eng = nullptr;
    D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(ID3D12CommandQueue) || riid == __uuidof(IUnknown)) {
            AddRef();
            *out = this;
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*,
                                              const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT,
                                              const D3D12_TILE_RANGE_FLAGS*, const UINT*, const UINT*,
                                              D3D12_TILE_MAPPING_FLAGS) override;
    void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, ID3D12Resource*,
                                            const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*,
                                            D3D12_TILE_MAPPING_FLAGS) override;
    void STDMETHODCALLTYPE ExecuteCommandLists(UINT n, ID3D12CommandList* const* lists) override;
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 val) override { return fence->Signal(val); }
    unsigned wait_calls = 0;
    ID3D12Fence* last_wait_fence = nullptr;
    UINT64 last_wait_value = 0;
    HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence* fence, UINT64 val) override {
        ++wait_calls;
        last_wait_fence = fence;
        last_wait_value = val;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64* out) override {
        if (out) *out = 100000000ull;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64*, UINT64*) override { return S_OK; }
    D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return {type, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0}; }
};

struct CapturedMarker {
    void* rt_list = nullptr;
    uint32_t high = 0;
    std::vector<uint32_t> lows;
};

struct CapturedSubmit {
    bool with_markers = false;
    uint32_t list_count = 0;
    uint32_t header_num_timestamps = 0;
    uint32_t header_private_data_size = 0;
    uint32_t marker_log_type = 0;
    VkDeviceMemory history_memory{};
    std::vector<CapturedMarker> markers;
};

struct FakeDevice final : ID3D12Device10 {
    FakeEngine* eng = nullptr;
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) || riid == __uuidof(ID3D12Device) ||
            riid == __uuidof(ID3D12Device1) || riid == __uuidof(ID3D12Device2) || riid == __uuidof(ID3D12Device3) ||
            riid == __uuidof(ID3D12Device4) || riid == __uuidof(ID3D12Device5) || riid == __uuidof(ID3D12Device6) ||
            riid == __uuidof(ID3D12Device7) || riid == __uuidof(ID3D12Device8) || riid == __uuidof(ID3D12Device9) ||
            riid == __uuidof(ID3D12Device10)) {
            AddRef();
            *out = static_cast<ID3D12Device10*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    UINT STDMETHODCALLTYPE GetNodeCount() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID, void** out) override {
        *out = new FakeAllocator();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID,
                                                          void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID,
                                                         void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE t, ID3D12CommandAllocator*,
                                                ID3D12PipelineState*, REFIID, void** out) override {
        auto* l = new FakeCommandList();
        l->eng = eng;
        l->type = t;
        *out = l;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE, void* data, UINT size) override {
        if (data && size) std::memset(data, 0, size);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override { return 32; }
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT, const void*, SIZE_T, REFIID, void**) override {
        return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC*,
                                                    D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*,
                                                    D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource*, ID3D12Resource*,
                                                     const D3D12_UNORDERED_ACCESS_VIEW_DESC*,
                                                     D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*,
                                                  D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC*,
                                                  D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CopyDescriptors(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT,
                                           const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*,
                                           D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                 D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT, UINT,
                                                                               const D3D12_RESOURCE_DESC*) override {
        return {};
    }
    D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE) override { return {}; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                      const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                      const D3D12_CLEAR_VALUE*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*,
                                                   D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID,
                                                   void** out) override {
        *out = new FakeResource();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                     const D3D12_CLEAR_VALUE*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR,
                                                 HANDLE*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64 v, D3D12_FENCE_FLAGS, REFIID, void** out) override;
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return S_OK; }
    void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC*, UINT, UINT, UINT64,
                                                 D3D12_PLACED_SUBRESOURCE_FOOTPRINT*, UINT*, UINT64*,
                                                 UINT64*) override {}
    HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC* d, REFIID, void** out) override;
    HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID,
                                                     void**) override {
        return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT*, D3D12_PACKED_MIP_INFO*, D3D12_TILE_SHAPE*, UINT*,
                                             UINT, D3D12_SUBRESOURCE_TILING*) override {}
    LUID STDMETHODCALLTYPE GetAdapterLuid() override { return {1, 0}; }
    HRESULT STDMETHODCALLTYPE CreatePipelineLibrary(const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetEventOnMultipleFenceCompletion(ID3D12Fence* const*, const UINT64*, UINT,
                                                                D3D12_MULTIPLE_FENCE_WAIT_FLAGS, HANDLE) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetResidencyPriority(UINT, ID3D12Pageable* const*,
                                                   const D3D12_RESIDENCY_PRIORITY*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromAddress(const void*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromFileMapping(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnqueueMakeResident(D3D12_RESIDENCY_FLAGS, UINT, ID3D12Pageable* const*, ID3D12Fence*,
                                                  UINT64) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT, D3D12_COMMAND_LIST_TYPE t, D3D12_COMMAND_LIST_FLAGS, REFIID,
                                                 void** out) override {
        auto* l = new FakeCommandList();
        l->eng = eng;
        l->type = t;
        *out = l;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession(const D3D12_PROTECTED_RESOURCE_SESSION_DESC*, REFIID,
                                                             void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource1(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateHeap1(const D3D12_HEAP_DESC*, ID3D12ProtectedResourceSession*, REFIID,
                                          void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource1(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                      const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID,
                                                      void**) override {
        return E_NOTIMPL;
    }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo1(
        UINT, UINT, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_ALLOCATION_INFO1*) override {
        return {};
    }
    HRESULT STDMETHODCALLTYPE CreateLifetimeTracker(ID3D12LifetimeOwner*, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE RemoveDevice() override {}
    HRESULT STDMETHODCALLTYPE EnumerateMetaCommands(UINT*, D3D12_META_COMMAND_DESC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumerateMetaCommandParameters(REFGUID, D3D12_META_COMMAND_PARAMETER_STAGE, UINT*, UINT*,
                                                             D3D12_META_COMMAND_PARAMETER_DESC*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateMetaCommand(REFGUID, UINT, const void*, SIZE_T, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateStateObject(const D3D12_STATE_OBJECT_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE GetRaytracingAccelerationStructurePrebuildInfo(
        const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS*,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO*) override {}
    D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS STDMETHODCALLTYPE
    CheckDriverMatchingIdentifier(D3D12_SERIALIZED_DATA_TYPE, const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER*)
        override {
        return D3D12_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED;
    }
    HRESULT STDMETHODCALLTYPE SetBackgroundProcessingMode(D3D12_BACKGROUND_PROCESSING_MODE,
                                                          D3D12_MEASUREMENTS_ACTION, HANDLE, BOOL*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE AddToStateObject(const D3D12_STATE_OBJECT_DESC*, ID3D12StateObject*, REFIID,
                                               void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession1(const D3D12_PROTECTED_RESOURCE_SESSION_DESC1*, REFIID,
                                                              void**) override {
        return E_NOTIMPL;
    }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo2(
        UINT, UINT, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_ALLOCATION_INFO1*) override {
        return {};
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource2(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource1(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1*,
                                                    D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID,
                                                    void**) override {
        return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE CreateSamplerFeedbackUnorderedAccessView(ID3D12Resource*, ID3D12Resource*,
                                                                    D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE GetCopyableFootprints1(const D3D12_RESOURCE_DESC1*, UINT, UINT, UINT64,
                                                  D3D12_PLACED_SUBRESOURCE_FOOTPRINT*, UINT*, UINT64*,
                                                  UINT64*) override {}
    HRESULT STDMETHODCALLTYPE CreateShaderCacheSession(const D3D12_SHADER_CACHE_SESSION_DESC*, REFIID,
                                                       void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAGS, D3D12_SHADER_CACHE_CONTROL_FLAGS)
        override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue1(const D3D12_COMMAND_QUEUE_DESC*, REFIID, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource3(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC1*, D3D12_BARRIER_LAYOUT,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, UINT32,
                                                       const DXGI_FORMAT*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource2(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1*,
                                                    D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, UINT32,
                                                    const DXGI_FORMAT*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource2(const D3D12_RESOURCE_DESC*, D3D12_BARRIER_LAYOUT,
                                                      const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, UINT32,
                                                      const DXGI_FORMAT*, REFIID, void**) override {
        return E_NOTIMPL;
    }
};

struct FakeEngine {
    FakeDevice device;
    std::vector<RecordedOp> ops;
    std::vector<D3D12_QUERY_HEAP_TYPE> created_query_heaps;
    std::vector<std::unique_ptr<HistoryAlloc>> history_allocs;
    std::vector<CapturedSubmit> submits;
    unsigned device_errors = 0;
    unsigned list_errors = 0;
    bool enable_abi16 = false;
    VkSemaphore timeline_sem = (VkSemaphore)(uint64_t{0x1'0000'7001ull});
    uint64_t timeline_submitted = 0;
    uint64_t timeline_completed = 0;
    VkResult timeline_read_result = VK_SUCCESS;
    HRESULT timeline_query_hr = S_OK;
    bool timeline_query_override = false;
    uint64_t timeline_query_value = 0;
    bool timeline_auto_complete = true;
    unsigned timeline_wait_calls = 0;
    uint64_t timeline_last_wait_value = 0;
    bool timeline_wait_completes = false;
    unsigned create_fence_calls = 0;
    unsigned tile_update_calls = 0;
    unsigned tile_copy_calls = 0;

    FakeEngine() { device.eng = this; }
    HistoryAlloc* find_alloc(VkDeviceMemory mem) {
        for (auto& a : history_allocs)
            if (a->handle == mem) return a.get();
        return nullptr;
    }
};

FakeEngine* g_eng = nullptr;
engine_ddi::DeviceContext* g_ctx = nullptr;

HRESULT FakeDevice::CreateFence(UINT64 v, D3D12_FENCE_FLAGS, REFIID, void** out) {
    ++eng->create_fence_calls;
    auto* f = new FakeFence();
    f->completed.store(v);
    *out = f;
    return S_OK;
}

HRESULT FakeDevice::CreateQueryHeap(const D3D12_QUERY_HEAP_DESC* d, REFIID, void** out) {
    auto* h = new FakeQueryHeap();
    h->eng = eng;
    h->type = d->Type;
    h->count = d->Count;
    eng->created_query_heaps.push_back(d->Type);
    *out = h;
    return S_OK;
}

void FakeCommandList::DrawInstanced(UINT, UINT, UINT, UINT) { eng->ops.push_back({RecordedOp::Draw, this}); }
void FakeCommandList::Dispatch(UINT, UINT, UINT) { eng->ops.push_back({RecordedOp::Dispatch, this}); }
void FakeCommandList::CopyBufferRegion(ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64) {
    eng->ops.push_back({RecordedOp::CopyBuf, this});
}
void FakeCommandList::ExecuteBundle(ID3D12GraphicsCommandList* b) {
    eng->ops.push_back({RecordedOp::ExecBundle, this, b});
}
void FakeCommandList::ResolveQueryData(ID3D12QueryHeap* h, D3D12_QUERY_TYPE, UINT first, UINT count, ID3D12Resource*,
                                       UINT64 offset) {
    eng->ops.push_back({RecordedOp::Resolve, this, h, first, count, offset, false});
}
void FakeQueue::UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*,
                                     const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT,
                                     const D3D12_TILE_RANGE_FLAGS*, const UINT*, const UINT*,
                                     D3D12_TILE_MAPPING_FLAGS) {
    ++eng->tile_update_calls;
    if (eng->enable_abi16) {
        ++eng->timeline_submitted;
        if (eng->timeline_auto_complete) eng->timeline_completed = eng->timeline_submitted;
    }
}
void FakeQueue::CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, ID3D12Resource*,
                                   const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*,
                                   D3D12_TILE_MAPPING_FLAGS) {
    ++eng->tile_copy_calls;
    if (eng->enable_abi16) {
        ++eng->timeline_submitted;
        if (eng->timeline_auto_complete) eng->timeline_completed = eng->timeline_submitted;
    }
}
void FakeQueue::ExecuteCommandLists(UINT n, ID3D12CommandList* const*) {
    CapturedSubmit s{};
    s.with_markers = false;
    s.list_count = n;
    eng->submits.push_back(std::move(s));
    if (eng->enable_abi16 && n > 0) {
        ++eng->timeline_submitted;
        if (eng->timeline_auto_complete) eng->timeline_completed = eng->timeline_submitted;
    }
}

engine_ddi::DeviceContext* APIENTRY resolve_dev(D3D12DDI_HDEVICE h) {
    return h.pDrvPrivate ? static_cast<engine_ddi::DeviceContext*>(h.pDrvPrivate) : g_ctx;
}
void APIENTRY on_dev_err(void*, HRESULT) { ++g_eng->device_errors; }
void APIENTRY on_list_err(void*, D3D12DDI_HRTCOMMANDLIST, HRESULT) { ++g_eng->list_errors; }
BOOL APIENTRY on_dev_lost(void*) { return FALSE; }
HRESULT APIENTRY on_bind_list(void*, D3D12DDI_HRTCOMMANDLIST, uint32_t) { return S_OK; }
HRESULT APIENTRY on_alloc_mem(void*, const engine_ddi::MemoryRequest*, engine_ddi::ImportedMemory*) { return E_NOTIMPL; }
HRESULT APIENTRY on_free_mem(void*, const engine_ddi::ImportedMemory*) { return S_OK; }

HRESULT APIENTRY on_alloc_hist(void*, uint64_t bytes, engine_ddi::HistoryBufferMemory* out) {
    auto a = std::make_unique<HistoryAlloc>();
    a->handle = (VkDeviceMemory)(uintptr_t)(0x8000u + g_eng->history_allocs.size() + 1u);
    a->bytes.resize(static_cast<size_t>(bytes), 0);
    out->memory = a->handle;
    out->memory_type_index = 2u;
    out->reserved = 0;
    out->byte_size = bytes;
    g_eng->history_allocs.push_back(std::move(a));
    return S_OK;
}
void APIENTRY on_free_hist(void*, VkDeviceMemory mem) {
    if (HistoryAlloc* a = g_eng->find_alloc(mem)) a->freed = true;
}

HRESULT APIENTRY fake_create_queue(void*, const BC250_VKD3D_COMMAND_QUEUE_DESC* desc, void*, REFIID, void** out) {
    auto* q = new FakeQueue();
    q->eng = g_eng;
    q->type = static_cast<D3D12_COMMAND_LIST_TYPE>(desc->Type);
    *out = q;
    return S_OK;
}
HRESULT APIENTRY fake_create_heap_from_mem(void*, const BC250_VKD3D_IMPORTED_MEMORY* mem, const D3D12_HEAP_DESC*, REFIID,
                                           void** out) {
    HistoryAlloc* a = g_eng->find_alloc(mem->Memory);
    if (!a) return E_INVALIDARG;
    auto* h = new FakeHeap();
    h->eng = g_eng;
    h->alloc = a;
    *out = h;
    return S_OK;
}
HRESULT APIENTRY fake_map_heap(void* heap, void** out) {
    auto* h = static_cast<FakeHeap*>(heap);
    h->alloc->mapped = true;
    *out = h->alloc->bytes.data();
    return S_OK;
}
HRESULT APIENTRY fake_unmap_heap(void* heap) {
    auto* h = static_cast<FakeHeap*>(heap);
    h->alloc->mapped = false;
    return S_OK;
}
HRESULT APIENTRY fake_query_linear(void*, const D3D12_RESOURCE_DESC1*, BC250_VKD3D_LINEAR_IMAGE_INFO*) {
    return E_NOTIMPL;
}
HRESULT APIENTRY fake_create_linear(void*, void*, UINT64, const D3D12_RESOURCE_DESC1*, UINT32, const D3D12_CLEAR_VALUE*,
                                    REFIID, void**, BC250_VKD3D_LINEAR_IMAGE_INFO*) {
    return E_NOTIMPL;
}
HRESULT APIENTRY fake_query_surface(void*, const D3D12_RESOURCE_DESC1*, BC250_VKD3D_IMAGE_SURFACE*) {
    return E_NOTIMPL;
}
HRESULT APIENTRY fake_write_ts(void* list, void* heap, UINT32 index, BOOL top) {
    g_eng->ops.push_back({RecordedOp::WriteTs, list, heap, index, 0, 0, top != FALSE});
    return S_OK;
}
HRESULT APIENTRY fake_exec_bundle_ts(void* parent, void*, void* heap, UINT32 base_slot) {
    g_eng->ops.push_back({RecordedOp::ExecBundleTs, parent, heap, base_slot, 0, 0, false});
    return S_OK;
}
HRESULT APIENTRY fake_exec_lists_markers(void*, UINT32 count, void* const*, const BC250_VKD3D_SUBMIT_MARKERS* m) {
    CapturedSubmit s{};
    s.with_markers = (m != nullptr);
    s.list_count = count;
    if (m) {
        s.marker_log_type = m->MarkerLogType;
        s.history_memory = m->HistoryMemory;
        if (HistoryAlloc* a = g_eng->find_alloc(m->HistoryMemory)) {
            uint32_t hdr[4]{};
            std::memcpy(hdr, a->bytes.data(), sizeof(hdr));
            s.header_num_timestamps = hdr[1];
            s.header_private_data_size = hdr[2];
        }
        for (UINT32 i = 0; i < m->BatchedMarkerCount; ++i) {
            CapturedMarker cm{};
            cm.rt_list = m->BatchedMarkers[i].RtCommandList;
            cm.high = m->BatchedMarkers[i].FirstApiSeqHigh;
            const UINT32 n = m->BatchedMarkers[i].CompletedSeqLowSize / sizeof(UINT32);
            cm.lows.assign(m->BatchedMarkers[i].CompletedSeqLow, m->BatchedMarkers[i].CompletedSeqLow + n);
            s.markers.push_back(std::move(cm));
        }
    }
    g_eng->submits.push_back(std::move(s));
    if (g_eng->enable_abi16 && count > 0) {
        ++g_eng->timeline_submitted;
        if (g_eng->timeline_auto_complete) g_eng->timeline_completed = g_eng->timeline_submitted;
    }
    return S_OK;
}
HRESULT APIENTRY fake_get_queue_timeline(void*, VkSemaphore* out_sem, UINT64* out_val) {
    if (!g_eng || !g_eng->enable_abi16 || !out_sem || !out_val) return E_INVALIDARG;
    *out_sem = g_eng->timeline_sem;
    *out_val = g_eng->timeline_submitted;
    return S_OK;
}
HRESULT APIENTRY fake_query_queue_state(void*, UINT64* out_val) {
    if (!g_eng || !g_eng->enable_abi16 || !out_val) return E_INVALIDARG;
    *out_val = g_eng->timeline_query_override ? g_eng->timeline_query_value : g_eng->timeline_submitted;
    return g_eng->timeline_query_hr;
}
VkResult VKAPI_CALL fake_vk_get_sem_val(VkDevice, VkSemaphore sem, uint64_t* pValue) {
    if (!g_eng || sem != g_eng->timeline_sem || !pValue) return VK_ERROR_DEVICE_LOST;
    if (g_eng->timeline_read_result != VK_SUCCESS) return g_eng->timeline_read_result;
    *pValue = g_eng->timeline_completed;
    return VK_SUCCESS;
}
VkResult VKAPI_CALL fake_vk_wait_sems(VkDevice, const VkSemaphoreWaitInfo* info, uint64_t) {
    if (!g_eng || !info || info->semaphoreCount != 1 || info->pSemaphores[0] != g_eng->timeline_sem)
        return VK_ERROR_DEVICE_LOST;
    ++g_eng->timeline_wait_calls;
    g_eng->timeline_last_wait_value = info->pValues[0];
    if (g_eng->timeline_wait_completes && g_eng->timeline_completed < info->pValues[0])
        g_eng->timeline_completed = info->pValues[0];
    return VK_SUCCESS;
}

struct TestRig {
    FakeEngine eng;
    engine_ddi::DeviceContext* ctx = nullptr;
    D3D12DDI_DEVICE_FUNCS_CORE_0088 core{};
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 gfx{};
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 cmp{};
    D3D12DDI_HDEVICE hdev{};
    std::vector<uint8_t> pool_mem, rec_mem;
    D3D12DDI_HCOMMANDPOOL_0040 hpool{};
    D3D12DDI_HCOMMANDRECORDER_0040 hrec{};

    explicit TestRig(bool with_abi16 = false, uint64_t initial_timeline = 0,
                     uint32_t abi_version = ((1u << 16) | 16u)) {
        g_eng = &eng;
        eng.enable_abi16 = with_abi16;
        eng.timeline_submitted = initial_timeline;
        eng.timeline_completed = initial_timeline;
        BC250_VKD3D_ENGINE_FUNCS funcs{};
        funcs.Size = abi_version >= ((1u << 16) | 16u)
                         ? static_cast<UINT32>(engine_ddi::kEngineFuncsSize116)
                         : BC250_VKD3D_ENGINE_FUNCS_SIZE_1_15;
        funcs.AbiVersion = abi_version;
        funcs.CreateCommandQueue = fake_create_queue;
        funcs.CreateHeapFromMemory = fake_create_heap_from_mem;
        funcs.MapHeap = fake_map_heap;
        funcs.UnmapHeap = fake_unmap_heap;
        funcs.QueryLinearImage = fake_query_linear;
        funcs.CreateLinearPlacedResource = fake_create_linear;
        funcs.QueryImageSurface = fake_query_surface;
        funcs.WriteTimestamp = fake_write_ts;
        funcs.ExecuteBundleWithTimestamps = fake_exec_bundle_ts;
        funcs.ExecuteCommandListsWithMarkers = fake_exec_lists_markers;
        if (abi_version >= ((1u << 16) | 16u)) {
            funcs.GetQueueSubmissionTimeline = fake_get_queue_timeline;
            funcs.QueryQueueSubmissionState = fake_query_queue_state;
        }

        engine_ddi::ContextCreateInfo info{};
        info.size = sizeof(info);
        info.boundary_revision = engine_ddi::kBoundaryRevision;
        info.memory_mode = engine_ddi::MemoryMode::RuntimeBacked;
        info.ddi_interface = D3D12DDI_INTERFACE_VERSION_R8;
        info.ddi_version = (94u << 16);
        info.engine_device = &eng.device;
        info.engine_funcs = &funcs;
        info.hooks = {sizeof(info.hooks), &eng, on_dev_err, on_list_err, on_dev_lost, on_bind_list, on_alloc_mem,
                      on_free_mem, nullptr};
        const HRESULT hr = engine_ddi::create_device_context(&info, &ctx);
        check(hr == S_OK && ctx != nullptr, "create_device_context succeeded");
        g_ctx = ctx;
        hdev.pDrvPrivate = ctx;
        if (with_abi16) {
            check(engine_ddi::set_submission_timeline_hooks(
                      ctx, reinterpret_cast<VkDevice>(uintptr_t(0x2001)), fake_vk_get_sem_val, fake_vk_wait_sems) ==
                      S_OK,
                  "set_submission_timeline_hooks succeeded");
        }
        check(engine_ddi::set_history_buffer_hooks(ctx, on_alloc_hist, on_free_hist, &eng) == S_OK,
              "set_history_buffer_hooks succeeded");
        const engine_ddi::FillInfo fill{sizeof(engine_ddi::FillInfo), resolve_dev};
        check(engine_ddi::fill_device_core(&core, sizeof(core), &fill) == S_OK, "fill_device_core");
        check(engine_ddi::fill_command_list(&gfx, sizeof(gfx), engine_ddi::kGraphicsListTable, &fill) == S_OK,
              "fill_command_list gfx");
        check(engine_ddi::fill_command_list(&cmp, sizeof(cmp), engine_ddi::kComputeListTable, &fill) == S_OK,
              "fill_command_list cmp");

        D3D12DDIARG_CREATE_COMMAND_POOL_0040 pargs{};
        pool_mem.resize(core.pfnCalcPrivateCommandPoolSize(hdev, &pargs));
        hpool.pDrvPrivate = pool_mem.data();
        check(core.pfnCreateCommandPool(hdev, &pargs, hpool) == S_OK, "create command pool");

        D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 rargs{};
        rargs.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
        rec_mem.resize(core.pfnCalcPrivateCommandRecorderSize(hdev, &rargs));
        hrec.pDrvPrivate = rec_mem.data();
        check(core.pfnCreateCommandRecorder(hdev, &rargs, hrec) == S_OK, "create command recorder");
        core.pfnCommandRecorderSetCommandPoolAsTarget(hdev, hrec, hpool);
    }

    ~TestRig() {
        core.pfnDestroyCommandRecorder(hdev, hrec);
        core.pfnDestroyCommandPool(hdev, hpool);
        uint32_t live = 0;
        const HRESULT hr = engine_ddi::destroy_device_context(ctx, &live);
        check(hr == S_OK && live == 0, "destroy_device_context clean (hr=%08lx live=%u)", static_cast<unsigned long>(hr),
              live);
        g_ctx = nullptr;
        g_eng = nullptr;
    }

    struct ListBox {
        std::vector<uint8_t> mem;
        D3D12DDI_HCOMMANDLIST h{};
        D3D12DDI_HRTCOMMANDLIST rt{};
    };

    ListBox make_list(D3D12DDI_COMMAND_LIST_TYPE type, D3D12DDI_COMMAND_QUEUE_FLAGS qflags,
                      D3D12DDI_COMMAND_LIST_FLAGS mflags, uintptr_t rt_id) {
        D3D12DDIARG_CREATE_COMMAND_LIST_0040 args{};
        args.Type = type;
        args.QueueFlags = qflags;
        args.CommandListFlags = mflags;
        ListBox box;
        box.mem.resize(core.pfnCalcPrivateCommandListSize(hdev, &args));
        box.h.pDrvPrivate = box.mem.data();
        box.rt.handle = reinterpret_cast<void*>(rt_id);
        check(core.pfnCreateCommandList(hdev, &args, box.h, box.rt) == S_OK, "create_list type=%u flags=0x%x",
              static_cast<unsigned>(type), static_cast<unsigned>(mflags));
        return box;
    }

    void reset_list(ListBox& box, D3D12DDI_COMMAND_LIST_FLAGS mflags) {
        D3D12DDIARG_RESETCOMMANDLIST_0040 r{};
        r.hDrvCommandRecorder = hrec;
        r.CommandListFlags = mflags;
        gfx.pfnResetCommandList(box.h, &r);
    }

    engine_ddi::EngineQueue* make_queue(D3D12_COMMAND_LIST_TYPE type) {
        BC250_VKD3D_COMMAND_QUEUE_DESC desc{sizeof(desc), static_cast<UINT32>(type), 0, 0, 0};
        engine_ddi::EngineQueue* q = nullptr;
        check(engine_ddi::create_engine_queue(ctx, &desc, nullptr, &q) == S_OK && q != nullptr,
              "create_engine_queue type=%u", static_cast<unsigned>(type));
        return q;
    }
};

void test_full_pipeline_flags_0x2_alone() {
    TestRig rig;
    auto* q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_DIRECT);
    // CRITICAL: DDI >= 0010 passes 0x2 ALONE (bit 0 clear)!
    const auto flags = D3D12DDI_COMMAND_LIST_FLAG_0010_ENABLE_FULLPIPELINE_MARKERS;
    auto list = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_3D, flags, 0xA001u);
    rig.reset_list(list, flags);

    rig.gfx.pfnSetMarker(list.h, 100);                  // BeginSubmission (standalone -> ToP + EoP)
    rig.gfx.pfnDrawInstanced(list.h, 3, 1, 0, 0);       // ToP before Draw
    rig.gfx.pfnSetMarker(list.h, 101);                  // EoP after Draw
    rig.gfx.pfnSetMarker(list.h, 102);                  // EndSubmission (standalone -> ToP + EoP)
    rig.gfx.pfnCloseCommandList(list.h);

    // Check recorded op sequence on list before execute:
    // [WriteTs(0,T), WriteTs(1,F), WriteTs(2,T), Draw, WriteTs(3,F), WriteTs(4,T), WriteTs(5,F)]
    check(rig.eng.ops.size() == 7, "0x2 alone: 7 ops recorded (got %zu)", rig.eng.ops.size());
    if (rig.eng.ops.size() == 7) {
        check(rig.eng.ops[0].kind == RecordedOp::WriteTs && rig.eng.ops[0].slot == 0 && rig.eng.ops[0].top_of_pipe,
              "0x2: BeginSubmission ToP slot 0");
        check(rig.eng.ops[1].kind == RecordedOp::WriteTs && rig.eng.ops[1].slot == 1 && !rig.eng.ops[1].top_of_pipe,
              "0x2: BeginSubmission EoP slot 1");
        check(rig.eng.ops[2].kind == RecordedOp::WriteTs && rig.eng.ops[2].slot == 2 && rig.eng.ops[2].top_of_pipe,
              "0x2: Draw ToP slot 2 before Draw");
        check(rig.eng.ops[3].kind == RecordedOp::Draw, "0x2: Draw between ToP and EoP");
        check(rig.eng.ops[4].kind == RecordedOp::WriteTs && rig.eng.ops[4].slot == 3 && !rig.eng.ops[4].top_of_pipe,
              "0x2: Draw EoP slot 3 after Draw");
        check(rig.eng.ops[5].kind == RecordedOp::WriteTs && rig.eng.ops[5].slot == 4 && rig.eng.ops[5].top_of_pipe,
              "0x2: EndSubmission ToP slot 4");
        check(rig.eng.ops[6].kind == RecordedOp::WriteTs && rig.eng.ops[6].slot == 5 && !rig.eng.ops[6].top_of_pipe,
              "0x2: EndSubmission EoP slot 5");
    }

    rig.eng.ops.clear();
    check(engine_ddi::execute_command_lists(q, 1, &list.h) == S_OK, "0x2: execute_command_lists S_OK");
    check(rig.eng.submits.size() == 1, "0x2: 1 submit");
    if (!rig.eng.submits.empty()) {
        const auto& s = rig.eng.submits[0];
        check(s.with_markers && s.list_count == 3, "0x2: ExecuteCommandListsWithMarkers [prologue, list, epilogue]");
        check(s.marker_log_type == BC250_VKD3D_MARKER_LOG_TYPE_BATCHED, "0x2: MarkerLogType == BATCHED");
        check(s.header_num_timestamps == 8 && s.header_private_data_size == 0,
              "0x2: DXGK_HISTORY_BUFFER_HEADER NumTimestamps=8 (got %u), PrivateDataSize=0", s.header_num_timestamps);
        check(s.markers.size() == 1 && s.markers[0].rt_list == list.rt.handle && s.markers[0].high == 0 &&
                  s.markers[0].lows == std::vector<uint32_t>({100u, 101u, 102u}),
              "0x2: batched marker matches [100, 101, 102]");
    }
    // Verify prologue/epilogue ResolveQueryData offsets: offset 16 (count 2) and offset 32 (count 6).
    std::vector<RecordedOp> resolves;
    for (const auto& op : rig.eng.ops)
        if (op.kind == RecordedOp::Resolve) resolves.push_back(op);
    check(resolves.size() == 2 && resolves[0].slot == 0 && resolves[0].count == 2 && resolves[0].offset == 16 &&
              resolves[1].slot == 0 && resolves[1].count == 6 && resolves[1].offset == 32,
          "0x2: ResolveQueryData [0..2 -> off 16] and [0..6 -> off 32]");

    rig.core.pfnDestroyCommandList(rig.hdev, list.h);
    check(engine_ddi::destroy_engine_queue(q) == engine_ddi::QueueClose::Retired, "0x2: queue retired cleanly");
    check(rig.eng.history_allocs.size() == 1 && rig.eng.history_allocs[0]->freed && !rig.eng.history_allocs[0]->mapped,
          "0x2: history memory unmapped and freed in V10 order");
}

void test_legacy_0x1_and_disabled_0x0() {
    TestRig rig;
    auto* q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_DIRECT);

    // 0x0 disabled: zero query heaps, zero WriteTimestamp, ordinary ExecuteCommandLists.
    auto off = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                             D3D12DDI_COMMAND_LIST_FLAG_NONE, 0xB001u);
    rig.reset_list(off, D3D12DDI_COMMAND_LIST_FLAG_NONE);
    rig.gfx.pfnSetMarker(off.h, 1);
    rig.gfx.pfnDrawInstanced(off.h, 3, 1, 0, 0);
    rig.gfx.pfnSetMarker(off.h, 2);
    rig.gfx.pfnCloseCommandList(off.h);
    check(rig.eng.ops.size() == 1 && rig.eng.ops[0].kind == RecordedOp::Draw && rig.eng.created_query_heaps.empty(),
          "0x0: zero marker overhead (no WriteTimestamp, no query heaps)");
    check(engine_ddi::execute_command_lists(q, 1, &off.h) == S_OK, "0x0: execute S_OK");
    check(rig.eng.submits.size() == 1 && !rig.eng.submits[0].with_markers && rig.eng.submits[0].list_count == 1 &&
              rig.eng.history_allocs.empty(),
          "0x0: ordinary ExecuteCommandLists, zero history buffer allocations");

    // 0x1 legacy mode: single EoP per marker (no ToP before Draw).
    rig.eng.ops.clear();
    rig.eng.submits.clear();
    rig.reset_list(off, D3D12DDI_COMMAND_LIST_FLAG_ENABLE_MARKERS);
    rig.gfx.pfnSetMarker(off.h, 50);
    rig.gfx.pfnDrawInstanced(off.h, 3, 1, 0, 0);
    rig.gfx.pfnSetMarker(off.h, 51);
    rig.gfx.pfnSetMarker(off.h, 52);
    rig.gfx.pfnCloseCommandList(off.h);
    check(rig.eng.ops.size() == 4 && rig.eng.ops[0].kind == RecordedOp::WriteTs && !rig.eng.ops[0].top_of_pipe &&
              rig.eng.ops[0].slot == 0 && rig.eng.ops[1].kind == RecordedOp::Draw &&
              rig.eng.ops[2].kind == RecordedOp::WriteTs && !rig.eng.ops[2].top_of_pipe && rig.eng.ops[2].slot == 1 &&
              rig.eng.ops[3].kind == RecordedOp::WriteTs && !rig.eng.ops[3].top_of_pipe && rig.eng.ops[3].slot == 2,
          "0x1 legacy: single EoP per marker [0, Draw, 1, 2]");
    check(engine_ddi::execute_command_lists(q, 1, &off.h) == S_OK, "0x1 legacy: execute S_OK");
    check(rig.eng.submits.size() == 1 && rig.eng.submits[0].with_markers &&
              rig.eng.submits[0].header_num_timestamps == 5,
          "0x1 legacy: NumTimestamps == 2 + 3 = 5 (got %u)",
          rig.eng.submits.empty() ? 0u : rig.eng.submits[0].header_num_timestamps);

    rig.core.pfnDestroyCommandList(rig.hdev, off.h);
    check(engine_ddi::destroy_engine_queue(q) == engine_ddi::QueueClose::Retired, "0x1: queue retired");
}

void test_execute_bundle_enabled_repeated_and_disabled() {
    TestRig rig;
    auto* q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_DIRECT);
    const auto full = D3D12DDI_COMMAND_LIST_FLAG_0010_ENABLE_FULLPIPELINE_MARKERS;

    // Bundle with 2 marked draws (BundleMarkersEnabled).
    auto bundle = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_BUNDLE, D3D12DDI_COMMAND_QUEUE_FLAG_3D, full, 0xC001u);
    rig.reset_list(bundle, full);
    rig.gfx.pfnDrawInstanced(bundle.h, 3, 1, 0, 0);
    rig.gfx.pfnSetMarker(bundle.h, 1);
    rig.gfx.pfnDrawInstanced(bundle.h, 6, 1, 0, 0);
    rig.gfx.pfnSetMarker(bundle.h, 2);
    rig.gfx.pfnCloseCommandList(bundle.h);

    // Bundle relative timestamps must pass queryHeap == nullptr and slots 0,1,2,3.
    check(rig.eng.ops.size() == 6 && rig.eng.ops[0].kind == RecordedOp::WriteTs && rig.eng.ops[0].heap == nullptr &&
              rig.eng.ops[0].slot == 0 && rig.eng.ops[0].top_of_pipe && rig.eng.ops[2].slot == 1 &&
              !rig.eng.ops[2].top_of_pipe && rig.eng.ops[3].slot == 2 && rig.eng.ops[3].top_of_pipe &&
              rig.eng.ops[5].slot == 3 && !rig.eng.ops[5].top_of_pipe,
          "bundle: 2 draws recorded relative slots [0(T), 1(F), 2(T), 3(F)] with null heap");

    // Parent executes the SAME bundle TWICE.
    rig.eng.ops.clear();
    auto parent = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_3D, full, 0xC002u);
    rig.reset_list(parent, full);
    rig.gfx.pfnSetMarker(parent.h, 100);               // BeginSubmission -> slots 0,1
    rig.gfx.pfnExecuteBundle(parent.h, bundle.h);      // eb #1 ToP=2, bundle baseSlot=4 (slots 4..7)
    rig.gfx.pfnSetMarker(parent.h, 103);               // eb #1 EoP=3, seqs 101, 102, 103
    rig.gfx.pfnExecuteBundle(parent.h, bundle.h);      // eb #2 ToP=8, bundle baseSlot=10 (slots 10..13)
    rig.gfx.pfnSetMarker(parent.h, 106);               // eb #2 EoP=9, seqs 104, 105, 106
    rig.gfx.pfnSetMarker(parent.h, 107);               // EndSubmission -> slots 14,15
    rig.gfx.pfnCloseCommandList(parent.h);

    // Verify exact sequential slot layout on parent:
    // [0(T), 1(F), 2(T), ExecBundleTs(base=4), 3(F), 8(T), ExecBundleTs(base=10), 9(F), 14(T), 15(F)]
    check(rig.eng.ops.size() == 10, "bundle parent: 10 ops recorded (got %zu)", rig.eng.ops.size());
    if (rig.eng.ops.size() == 10) {
        check(rig.eng.ops[2].kind == RecordedOp::WriteTs && rig.eng.ops[2].slot == 2 && rig.eng.ops[2].top_of_pipe &&
                  rig.eng.ops[3].kind == RecordedOp::ExecBundleTs && rig.eng.ops[3].slot == 4 &&
                  rig.eng.ops[4].kind == RecordedOp::WriteTs && rig.eng.ops[4].slot == 3 && !rig.eng.ops[4].top_of_pipe,
              "bundle #1: eb ToP=2, bundle baseSlot=4, eb EoP=3");
        check(rig.eng.ops[5].kind == RecordedOp::WriteTs && rig.eng.ops[5].slot == 8 && rig.eng.ops[5].top_of_pipe &&
                  rig.eng.ops[6].kind == RecordedOp::ExecBundleTs && rig.eng.ops[6].slot == 10 &&
                  rig.eng.ops[7].kind == RecordedOp::WriteTs && rig.eng.ops[7].slot == 9 && !rig.eng.ops[7].top_of_pipe,
              "bundle #2 (repeated): eb ToP=8, bundle baseSlot=10, eb EoP=9");
        check(rig.eng.ops[8].slot == 14 && rig.eng.ops[9].slot == 15, "bundle parent: EndSubmission at slots 14,15");
    }

    check(engine_ddi::execute_command_lists(q, 1, &parent.h) == S_OK, "bundle enabled: execute S_OK");
    check(rig.eng.submits.size() == 1 && rig.eng.submits[0].header_num_timestamps == 18 &&
              rig.eng.submits[0].markers.size() == 1 &&
              rig.eng.submits[0].markers[0].lows ==
                  std::vector<uint32_t>({100u, 101u, 102u, 103u, 104u, 105u, 106u, 107u}),
          "bundle enabled: single BATCHEDMARKERDATA with 8 contiguous seqs [100..107] and 18 timestamps");

    // BundleMarkersDisabled: unmarked bundle executed on marked parent -> single ExecuteBundle marker.
    auto plain_bundle = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_BUNDLE, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                                      D3D12DDI_COMMAND_LIST_FLAG_NONE, 0xC003u);
    rig.reset_list(plain_bundle, D3D12DDI_COMMAND_LIST_FLAG_NONE);
    rig.gfx.pfnDrawInstanced(plain_bundle.h, 3, 1, 0, 0);
    rig.gfx.pfnCloseCommandList(plain_bundle.h);

    rig.eng.ops.clear();
    rig.eng.submits.clear();
    rig.reset_list(parent, full);
    rig.gfx.pfnExecuteBundle(parent.h, plain_bundle.h);
    rig.gfx.pfnSetMarker(parent.h, 201);
    rig.gfx.pfnCloseCommandList(parent.h);
    check(rig.eng.ops.size() == 3 && rig.eng.ops[0].kind == RecordedOp::WriteTs && rig.eng.ops[0].slot == 0 &&
              rig.eng.ops[0].top_of_pipe && rig.eng.ops[1].kind == RecordedOp::ExecBundle &&
              rig.eng.ops[2].kind == RecordedOp::WriteTs && rig.eng.ops[2].slot == 1 && !rig.eng.ops[2].top_of_pipe,
          "bundle disabled: single [ToP=0, ExecuteBundle, EoP=1]");
    check(engine_ddi::execute_command_lists(q, 1, &parent.h) == S_OK, "bundle disabled: execute S_OK");
    check(rig.eng.submits.size() == 1 && rig.eng.submits[0].header_num_timestamps == 4 &&
              rig.eng.submits[0].markers.size() == 1 &&
              rig.eng.submits[0].markers[0].lows == std::vector<uint32_t>({201u}),
          "bundle disabled: 1 marker [201] and 4 timestamps");

    rig.core.pfnDestroyCommandList(rig.hdev, plain_bundle.h);
    rig.core.pfnDestroyCommandList(rig.hdev, bundle.h);
    rig.core.pfnDestroyCommandList(rig.hdev, parent.h);
    check(engine_ddi::destroy_engine_queue(q) == engine_ddi::QueueClose::Retired, "bundle: queue retired");
}

void test_copy_compute_and_high_word_split() {
    TestRig rig;
    const auto full = D3D12DDI_COMMAND_LIST_FLAG_0010_ENABLE_FULLPIPELINE_MARKERS;

    // COPY queue uses D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP for both list chunks and queue sub_heap.
    auto* copy_q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_COPY);
    auto copy_l = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_COPY, full, 0xD001u);
    rig.reset_list(copy_l, full);
    rig.cmp.pfnSetMarker(copy_l.h, 0x00000000FFFFFFFEull);
    rig.cmp.pfnSetMarker(copy_l.h, 0x00000000FFFFFFFFull);
    rig.cmp.pfnSetMarker(copy_l.h, 0x0000000100000000ull);
    rig.cmp.pfnSetMarker(copy_l.h, 0x0000000100000001ull);
    rig.cmp.pfnCloseCommandList(copy_l.h);
    check(engine_ddi::execute_command_lists(copy_q, 1, &copy_l.h) == S_OK, "COPY: execute S_OK");
    bool all_copy_heaps = !rig.eng.created_query_heaps.empty();
    for (auto t : rig.eng.created_query_heaps)
        if (t != D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP) all_copy_heaps = false;
    check(all_copy_heaps && rig.eng.created_query_heaps.size() == 2,
          "COPY: both list chunk and submission heap use COPY_QUEUE_TIMESTAMP (count=%zu)",
          rig.eng.created_query_heaps.size());
    check(rig.eng.submits.size() == 1 && rig.eng.submits[0].markers.size() == 2 &&
              rig.eng.submits[0].markers[0].high == 0 &&
              rig.eng.submits[0].markers[0].lows == std::vector<uint32_t>({0xFFFFFFFEu, 0xFFFFFFFFu}) &&
              rig.eng.submits[0].markers[1].high == 1 &&
              rig.eng.submits[0].markers[1].lows == std::vector<uint32_t>({0u, 1u}) &&
              rig.eng.submits[0].header_num_timestamps == 10,
          "32-bit high-word wrap split into 2 BATCHEDMARKERDATA entries (high=0 and high=1) with 10 timestamps");

    // COMPUTE queue uses D3D12_QUERY_HEAP_TYPE_TIMESTAMP.
    rig.eng.created_query_heaps.clear();
    rig.eng.submits.clear();
    auto* comp_q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_COMPUTE);
    auto comp_l = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, full, 0xD002u);
    rig.reset_list(comp_l, full);
    rig.cmp.pfnDispatch(comp_l.h, 1, 1, 1);
    rig.cmp.pfnSetMarker(comp_l.h, 77);
    rig.cmp.pfnCloseCommandList(comp_l.h);
    check(engine_ddi::execute_command_lists(comp_q, 1, &comp_l.h) == S_OK, "COMPUTE: execute S_OK");
    bool all_ts_heaps = !rig.eng.created_query_heaps.empty();
    for (auto t : rig.eng.created_query_heaps)
        if (t != D3D12_QUERY_HEAP_TYPE_TIMESTAMP) all_ts_heaps = false;
    check(all_ts_heaps && rig.eng.created_query_heaps.size() == 2 && rig.eng.submits.size() == 1 &&
              rig.eng.submits[0].header_num_timestamps == 4 &&
              rig.eng.submits[0].markers[0].lows == std::vector<uint32_t>({77u}),
          "COMPUTE: TIMESTAMP heaps, Dispatch marked, 4 timestamps");

    rig.core.pfnDestroyCommandList(rig.hdev, copy_l.h);
    rig.core.pfnDestroyCommandList(rig.hdev, comp_l.h);
    check(engine_ddi::destroy_engine_queue(copy_q) == engine_ddi::QueueClose::Retired, "COPY: queue retired");
    check(engine_ddi::destroy_engine_queue(comp_q) == engine_ddi::QueueClose::Retired, "COMPUTE: queue retired");
}

void test_execute_command_lists_mode_init_paths() {
    // 1. Non-DIRECT queue with pending committed RT init and NO app DIRECT queue: creates the private internal
    //    DIRECT init queue, flushes the RT on it, and waits on init_fence without deferring.
    {
        TestRig rig;
        auto* comp_q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_COMPUTE);
        auto comp_l = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                                    D3D12DDI_COMMAND_LIST_FLAG_NONE, 0xE001u);
        rig.reset_list(comp_l, D3D12DDI_COMMAND_LIST_FLAG_NONE);
        rig.cmp.pfnCloseCommandList(comp_l.h);

        FakeResource fake_rt;
        engine_ddi::ResourceRecord rt{};
        rt.h.tag = engine_ddi::Tag::Resource;
        rt.h.device = rig.ctx;
        rt.h.engine = &fake_rt;
        rt.desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        engine_ddi::queue_initialization(rig.ctx, &rt);

        bool needs_excl = true;
        const HRESULT hr = engine_ddi::execute_command_lists_mode(comp_q, 1, &comp_l.h, false, &needs_excl);
        auto* comp_fq = static_cast<FakeQueue*>(comp_q->queue);
        check(hr == S_OK && !needs_excl && rig.eng.device_errors == 0 && rig.ctx->init_queue.load() != nullptr &&
                  !rig.ctx->init_pending.load() && rig.ctx->init_head == nullptr && rig.ctx->init_value.load() == 1 &&
                  comp_fq->wait_calls == 1 && comp_fq->last_wait_fence == rig.ctx->init_fence &&
                  comp_fq->last_wait_value == 1,
              "mode no-app-DIRECT: COMPUTE flushes on private DIRECT init queue without deferring");

        // 2. Add a live app DIRECT queue and queue a second RT: COMPUTE with allow_borrow_direct=false still
        //    succeeds directly without deferring or borrowing the app DIRECT queue.
        auto* dir_q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_DIRECT);
        auto* dir_fq = static_cast<FakeQueue*>(dir_q->queue);
        engine_ddi::ResourceRecord rt_mid{};
        rt_mid.h.tag = engine_ddi::Tag::Resource;
        rt_mid.h.device = rig.ctx;
        rt_mid.h.engine = &fake_rt;
        rt_mid.desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        engine_ddi::queue_initialization(rig.ctx, &rt_mid);
        needs_excl = true;
        const HRESULT hr_comp2 = engine_ddi::execute_command_lists_mode(comp_q, 1, &comp_l.h, false, &needs_excl);
        check(hr_comp2 == S_OK && !needs_excl && rig.eng.device_errors == 0 &&
                  !rig.ctx->init_pending.load() && rig.ctx->init_value.load() == 2 &&
                  dir_fq->wait_calls == 0 && comp_fq->wait_calls == 2 && comp_fq->last_wait_value == 2,
              "mode app-DIRECT-present: COMPUTE uses private init queue without borrowing or deferring");

        // 3. Another non-DIRECT (COPY) queue with init_pending==false and allow_borrow_direct=false succeeds
        //    and issues q->queue->Wait(c->init_fence, 2) when init > q->init_waited.
        auto* copy_q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_COPY);
        auto copy_l = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
                                    D3D12DDI_COMMAND_LIST_FLAG_NONE, 0xE002u);
        rig.reset_list(copy_l, D3D12DDI_COMMAND_LIST_FLAG_NONE);
        rig.cmp.pfnCloseCommandList(copy_l.h);
        needs_excl = true;
        const HRESULT hr_copy = engine_ddi::execute_command_lists_mode(copy_q, 1, &copy_l.h, false, &needs_excl);
        auto* copy_fq = static_cast<FakeQueue*>(copy_q->queue);
        check(hr_copy == S_OK && !needs_excl && rig.eng.device_errors == 0 && copy_fq->wait_calls == 1 &&
                  copy_fq->last_wait_fence == rig.ctx->init_fence && copy_fq->last_wait_value == 2,
              "mode init_pending=false: COPY succeeds under allow_borrow_direct=false and waits on init_fence");

        // 4. DIRECT queue with pending committed RT init and allow_borrow_direct=false flushes on private init
        //    queue and waits on init_fence.
        auto dir_l = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                                   D3D12DDI_COMMAND_LIST_FLAG_NONE, 0xE003u);
        rig.reset_list(dir_l, D3D12DDI_COMMAND_LIST_FLAG_NONE);
        rig.gfx.pfnCloseCommandList(dir_l.h);
        engine_ddi::ResourceRecord rt2{};
        rt2.h.tag = engine_ddi::Tag::Resource;
        rt2.h.device = rig.ctx;
        rt2.h.engine = &fake_rt;
        rt2.desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        engine_ddi::queue_initialization(rig.ctx, &rt2);
        needs_excl = true;
        const HRESULT hr_dir = engine_ddi::execute_command_lists_mode(dir_q, 1, &dir_l.h, false, &needs_excl);
        check(hr_dir == S_OK && !needs_excl && rig.eng.device_errors == 0 && !rig.ctx->init_pending.load() &&
                  rig.ctx->init_value.load() == 3 && dir_fq->wait_calls == 1 && dir_fq->last_wait_value == 3,
              "mode DIRECT: flushes pending init on private init queue and waits on init_fence");

        // 5. Prior init_failure propagates and reports on non-DIRECT without setting needs_exclusive.
        rig.ctx->init_failure.store(E_OUTOFMEMORY, std::memory_order_release);
        rig.ctx->init_pending.store(false, std::memory_order_release);
        needs_excl = true;
        const HRESULT hr_fail = engine_ddi::execute_command_lists_mode(comp_q, 1, &comp_l.h, false, &needs_excl);
        check(hr_fail == E_OUTOFMEMORY && !needs_excl && rig.eng.device_errors == 1,
              "mode init_failure: propagates E_OUTOFMEMORY and reports error without deferring");

        rig.core.pfnDestroyCommandList(rig.hdev, dir_l.h);
        rig.core.pfnDestroyCommandList(rig.hdev, copy_l.h);
        rig.core.pfnDestroyCommandList(rig.hdev, comp_l.h);
        check(engine_ddi::destroy_engine_queue(dir_q) == engine_ddi::QueueClose::Retired, "mode: DIRECT retired");
        check(engine_ddi::destroy_engine_queue(copy_q) == engine_ddi::QueueClose::Retired, "mode: COPY retired");
        check(engine_ddi::destroy_engine_queue(comp_q) == engine_ddi::QueueClose::Retired, "mode: COMPUTE retired");
    }
}

void test_abi16_init_retirement() {
    // Fail the timeline read at close or before reset on the private init queue. Also test a clean close and a short timeline.
    for (unsigned mode = 0; mode < 5; ++mode) {
        TestRig rig(true, 50);
        auto* q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_DIRECT);
        if (!q) continue;
        auto& lists = rig.ctx->init_lists;
        auto resets = [&](size_t i) { return static_cast<FakeAllocator*>(lists[i].allocator)->resets; };
        FakeResource resources[4];
        engine_ddi::ResourceRecord targets[4]{};
        auto submit = [&](unsigned i) {
            auto& rt = targets[i];
            rt.h.tag = engine_ddi::Tag::Resource;
            rt.h.device = rig.ctx;
            rt.h.engine = &resources[i];
            rt.desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            engine_ddi::queue_initialization(rig.ctx, &rt);
            return engine_ddi::execute_command_lists(q, 0, nullptr);
        };

        // The first batch ends at 53 on the private init queue. Its shared initialization fence already reads 1.
        rig.eng.timeline_auto_complete = false;
        rig.eng.timeline_query_override = true;
        rig.eng.timeline_query_value = 53;
        const HRESULT hr0 = submit(0);
        auto* iq = rig.ctx->init_queue.load();
        const uint64_t id = iq ? iq->id : 0;
        const uint32_t slot = iq ? iq->slot : 0;
        check(hr0 == S_OK && iq != nullptr && lists.size() == 1 && lists[0].owner_id == id && lists[0].value == 53 &&
                  rig.ctx->init_fence && rig.ctx->init_fence->GetCompletedValue() == 1,
              "init %u: record the final timeline value of the first batch", mode);
        if (!iq) continue;
        rig.eng.timeline_query_override = false;
        if (mode == 4) {
            // A wait-only submit can advance the engine timeline before the shell queries it again.
            rig.eng.timeline_submitted = rig.eng.timeline_completed = 54;
            check((iq->state.load() >> 1) == 53 && submit(1) == S_OK && lists.size() == 1 &&
                      lists[0].owner_id == id && lists[0].value == 55 && resets(0) == 1 &&
                      rig.ctx->init_failure == S_OK && !rig.eng.device_errors && !rig.eng.timeline_wait_calls,
                  "init: progress beyond the shell snapshot allows reuse without a device error");
            rig.eng.timeline_completed = rig.eng.timeline_submitted;
            engine_ddi::destroy_engine_queue(q);
            continue;
        }
        rig.eng.timeline_submitted = 53;
        rig.eng.timeline_completed = 52;
        check(submit(1) == S_OK && lists.size() == 2 && lists[0].value == 53 && lists[1].value == 54 && !resets(0),
              "init %u: at 52 leave the first allocator untouched", mode);
        rig.eng.timeline_completed = 53;
        check(submit(2) == S_OK && lists.size() == 2 && lists[0].value == 55 && lists[1].value == 54 &&
                  resets(0) == 1 && !rig.eng.timeline_wait_calls,
              "init %u: at 53 reuse the first allocator without waiting", mode);

        if (mode == 3) {
            rig.eng.timeline_completed = 55;
            rig.eng.timeline_read_result = VK_ERROR_DEVICE_LOST;
            check(submit(3) == DXGI_ERROR_DEVICE_REMOVED && rig.ctx->init_failure == DXGI_ERROR_DEVICE_REMOVED &&
                      rig.eng.device_errors == 1 && rig.eng.submits.size() == 3 && lists.size() == 2 &&
                      resets(0) == 1 && !resets(1) && !rig.ctx->init_pending && !rig.ctx->init_head,
                  "init: a failed timeline read prevents reset and submission");
            check(engine_ddi::destroy_engine_queue(q) == engine_ddi::QueueClose::NotRetired,
                  "init: the failed timeline read leaves retirement unproven");
            // Restore timeline read so TestRig::~TestRig can close iq cleanly (mode 3 checks failed read before reset).
            rig.eng.timeline_read_result = VK_SUCCESS;
            continue;
        }

        const bool clean = mode == 0;
        rig.eng.timeline_completed = mode == 1 ? 54 : 55;
        if (mode == 2) rig.eng.timeline_read_result = VK_ERROR_DEVICE_LOST;
        rig.ctx->init_queue.store(nullptr, std::memory_order_release);
        const auto closed = engine_ddi::destroy_engine_queue(iq);
        const uint64_t owner = clean ? 0 : id;
        check(closed == (clean ? engine_ddi::QueueClose::Retired : engine_ddi::QueueClose::NotRetired) &&
                  rig.ctx->retirement_lost != clean && lists.size() == 2 &&
                  lists[0].owner_id == owner && lists[1].owner_id == owner,
              "init %u: only a clean close clears the owner of both lists", mode);

        // A new private init queue can reuse the slot. Its progress cannot prove that the old work finished.
        rig.eng.timeline_read_result = VK_SUCCESS;
        rig.eng.timeline_auto_complete = true;
        rig.eng.timeline_submitted = rig.eng.timeline_completed = 100;
        const unsigned used = clean ? 0u : 2u;
        const HRESULT hr3 = submit(3);
        auto* iq2 = rig.ctx->init_queue.load();
        check(iq2 != nullptr && iq2->slot == slot && iq2->id != id, "init %u: new init queue in the old slot", mode);
        check(hr3 == S_OK && lists.size() == (clean ? 2u : 3u) &&
                  iq2 != nullptr && lists[used].owner_id == iq2->id && lists[used].value == 101 &&
                  resets(0) == (clean ? 2u : 1u) && !resets(1) && !rig.eng.timeline_wait_calls,
              "init %u: reuse an allocator from the previous queue only after a clean close", mode);
        rig.ctx->init_queue.store(nullptr, std::memory_order_release);
        check(engine_ddi::destroy_engine_queue(iq2) == engine_ddi::QueueClose::Retired &&
                  lists.size() >= 2 && lists[0].owner_id == owner && lists[1].owner_id == owner,
              "init %u: closing the new queue preserves any unproven owner", mode);
        check(engine_ddi::destroy_engine_queue(q) == engine_ddi::QueueClose::Retired,
              "init %u: app DIRECT queue retired cleanly", mode);
    }
}

void test_abi16_timeline_fusion_and_history_wait() {
    const auto full = D3D12DDI_COMMAND_LIST_FLAG_0010_ENABLE_FULLPIPELINE_MARKERS;

    // 1. ABI 1.16 fused queue: non-zero initial timeline (50), q->fence == nullptr, count==0 ECL, failed submit
    //    leaving bit 0 set, and 16-slot history ring full waiting via vkWaitSemaphores (never dereferencing q->fence).
    {
        TestRig rig(true, 50);
        auto* q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_DIRECT);
        check(q->fence == nullptr && rig.eng.create_fence_calls == 0 && q->vk_timeline == rig.eng.timeline_sem &&
                  q->state.load() == (50ull << 1),
              "ABI 1.16 queue: zero ID3D12Fence allocated, >32-bit VkSemaphore handle preserved, initial=50");

        // count == 0 ECL must succeed cleanly without advancing timeline or leaving bit 0 set.
        check(engine_ddi::execute_command_lists(q, 0, nullptr) == S_OK && q->state.load() == (50ull << 1) &&
                  rig.eng.timeline_submitted == 50,
              "ABI 1.16 count==0 ECL: S_OK, state stays 50<<1, zero submits");

        // Fill all 16 history ring slots without completing GPU work; 17th marked submit must call vkWaitSemaphores
        // on the oldest slot (value 51) instead of dereferencing null q->fence.
        rig.eng.timeline_auto_complete = false;
        rig.eng.timeline_wait_completes = true;
        auto l = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_3D, full, 0xF001u);
        for (unsigned i = 0; i < 17; ++i) {
            rig.reset_list(l, full);
            rig.gfx.pfnDrawInstanced(l.h, 3, 1, 0, 0);
            rig.gfx.pfnSetMarker(l.h, 1000u + i);
            rig.gfx.pfnCloseCommandList(l.h);
            check(engine_ddi::execute_command_lists(q, 1, &l.h) == S_OK,
                  "ABI 1.16 marked submit #%u succeeded", i + 1);
        }
        check(rig.eng.timeline_wait_calls == 1 && rig.eng.timeline_last_wait_value == 51 &&
                  rig.eng.timeline_submitted == 67 && q->state.load() == (67ull << 1),
              "ABI 1.16 history ring 17th submit: vkWaitSemaphores waited on oldest slot 51 (calls=%u, last=%llu)",
              rig.eng.timeline_wait_calls, static_cast<unsigned long long>(rig.eng.timeline_last_wait_value));

        // Failed QueryQueueSubmissionState keeps state bit 0 set and reports error; next healthy submit clears bit 0.
        rig.eng.timeline_query_hr = DXGI_ERROR_DEVICE_REMOVED;
        auto plain = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                                   D3D12DDI_COMMAND_LIST_FLAG_NONE, 0xF002u);
        rig.reset_list(plain, D3D12DDI_COMMAND_LIST_FLAG_NONE);
        rig.gfx.pfnCloseCommandList(plain.h);
        const HRESULT fail_hr = engine_ddi::execute_command_lists(q, 1, &plain.h);
        check(fail_hr == DXGI_ERROR_DEVICE_REMOVED && (q->state.load() & 1u) != 0 && rig.eng.device_errors == 1,
              "ABI 1.16 failed submit: returns DXGI_ERROR_DEVICE_REMOVED and leaves state bit 0 set");
        rig.eng.timeline_query_hr = S_OK;
        rig.eng.timeline_auto_complete = true;
        check(engine_ddi::execute_command_lists(q, 1, &plain.h) == S_OK && (q->state.load() & 1u) == 0 &&
                  (q->state.load() >> 1) == rig.eng.timeline_submitted,
              "ABI 1.16 recovery submit: clears bit 0 and advances covered value");

        // Partial failure advancing lower bound (BLOCKER #1) and regression/overflow rejection (MUST-FIX #4).
        rig.eng.timeline_auto_complete = false;
        rig.eng.timeline_query_hr = DXGI_ERROR_DEVICE_REMOVED;
        rig.eng.timeline_query_override = true;
        rig.eng.timeline_query_value = rig.eng.timeline_submitted + 2; // chunk 1+2 submitted before failure
        const HRESULT partial_hr = engine_ddi::execute_command_lists(q, 1, &plain.h);
        check(partial_hr == DXGI_ERROR_DEVICE_REMOVED &&
                  q->state.load() == ((rig.eng.timeline_query_value << 1) | 1u),
              "ABI 1.16 partial failure: advances state lower bound while keeping bit 0 set");
        rig.eng.timeline_query_hr = S_OK;
        // Counter regression (< signalled) must fail closed with E_UNEXPECTED and keep bit 0 set.
        rig.eng.timeline_query_value = 10;
        const HRESULT reg_hr = engine_ddi::execute_command_lists(q, 1, &plain.h);
        check(reg_hr == E_UNEXPECTED && (q->state.load() & 1u) != 0,
              "ABI 1.16 counter regression: fails closed with E_UNEXPECTED and keeps bit 0 set");
        // Bit-63 overflow (>= 1<<63 / UINT64_MAX) must fail closed with E_UNEXPECTED and keep bit 0 set.
        rig.eng.timeline_query_value = UINT64_MAX;
        const HRESULT ovf_hr = engine_ddi::execute_command_lists(q, 1, &plain.h);
        check(ovf_hr == E_UNEXPECTED && (q->state.load() & 1u) != 0,
              "ABI 1.16 counter overflow (UINT64_MAX): fails closed with E_UNEXPECTED and keeps bit 0 set");
        // Recover cleanly to valid value.
        rig.eng.timeline_query_override = false;
        rig.eng.timeline_submitted += 10;
        rig.eng.timeline_auto_complete = true;
        check(engine_ddi::execute_command_lists(q, 1, &plain.h) == S_OK && (q->state.load() & 1u) == 0 &&
                  (q->state.load() >> 1) == rig.eng.timeline_submitted,
              "ABI 1.16 recovery after regression/overflow: clears bit 0 and advances covered value");

        // UpdateTileMappings and CopyTileMappings on ABI 1.16 queue advance timeline with zero ID3D12Fence.
        {
            FakeResource res_a, res_b;
            engine_ddi::ResourceRecord rec_a{}, rec_b{};
            rec_a.h.tag = engine_ddi::Tag::Resource;
            rec_a.h.device = rig.ctx;
            rec_a.h.engine = &res_a;
            rec_a.kind = engine_ddi::ResourceKind::Reserved;
            rec_b.h.tag = engine_ddi::Tag::Resource;
            rec_b.h.device = rig.ctx;
            rec_b.h.engine = &res_b;
            rec_b.kind = engine_ddi::ResourceKind::Reserved;
            D3D12DDI_HRESOURCE ha{&rec_a}, hb{&rec_b};
            D3D12DDI_TILED_RESOURCE_COORDINATE coord{0, 0, 0, 0};
            D3D12DDI_TILE_REGION_SIZE rsize{1, FALSE, 1, 1, 1};
            D3D12DDI_TILE_RANGE_FLAGS rflag = D3D12DDI_TILE_RANGE_FLAG_NULL;
            const uint64_t before_tile = rig.eng.timeline_submitted;
            check(engine_ddi::update_tile_mappings(q, ha, 1, &coord, &rsize, {nullptr}, 1, &rflag, nullptr, nullptr,
                                                   D3D12DDI_TILE_MAPPING_FLAG_NONE) == S_OK &&
                      rig.eng.tile_update_calls == 1 && rig.eng.timeline_submitted == before_tile + 1 &&
                      q->state.load() == ((before_tile + 1) << 1),
                  "ABI 1.16 update_tile_mappings: advances fused timeline cleanly");
            check(engine_ddi::copy_tile_mappings(q, ha, &coord, hb, &coord, &rsize,
                                                 D3D12DDI_TILE_MAPPING_FLAG_NONE) == S_OK &&
                      rig.eng.tile_copy_calls == 1 && rig.eng.timeline_submitted == before_tile + 2 &&
                      q->state.load() == ((before_tile + 2) << 1) && rig.eng.create_fence_calls == 0,
                  "ABI 1.16 copy_tile_mappings: advances fused timeline cleanly with zero ID3D12Fence");
        }

        // COMPUTE and COPY queues also use ABI 1.16 timeline fusion without allocating ID3D12Fence.
        auto* comp_q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_COMPUTE);
        auto* copy_q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_COPY);
        check(comp_q->fence == nullptr && copy_q->fence == nullptr && rig.eng.create_fence_calls == 0,
              "ABI 1.16 COMPUTE/COPY queues: fused timeline active, zero ID3D12Fence");
        check(engine_ddi::destroy_engine_queue(copy_q) == engine_ddi::QueueClose::Retired &&
                  engine_ddi::destroy_engine_queue(comp_q) == engine_ddi::QueueClose::Retired,
              "ABI 1.16 COMPUTE/COPY queues: retired cleanly");

        rig.core.pfnDestroyCommandList(rig.hdev, l.h);
        rig.core.pfnDestroyCommandList(rig.hdev, plain.h);
        check(engine_ddi::destroy_engine_queue(q) == engine_ddi::QueueClose::Retired,
              "ABI 1.16 queue: destroys cleanly with q->fence == nullptr");
    }

    // 2. Boundary initial_value == 0 (accepted) and initial_value == (1<<63) (rejected with E_UNEXPECTED).
    {
        TestRig rig(true, 0);
        auto* q0 = rig.make_queue(D3D12_COMMAND_LIST_TYPE_DIRECT);
        check(q0->fence == nullptr && q0->state.load() == 0 && rig.eng.create_fence_calls == 0,
              "ABI 1.16 initial_value==0: accepted and state starts at 0");
        check(engine_ddi::destroy_engine_queue(q0) == engine_ddi::QueueClose::Retired,
              "ABI 1.16 initial_value==0: retired cleanly");
        rig.eng.timeline_submitted = uint64_t{1} << 63;
        BC250_VKD3D_COMMAND_QUEUE_DESC desc{sizeof(desc), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
        engine_ddi::EngineQueue* bad_q = nullptr;
        check(engine_ddi::create_engine_queue(rig.ctx, &desc, nullptr, &bad_q) == E_UNEXPECTED && bad_q == nullptr,
              "ABI 1.16 initial_value==(1<<63): rejected fail-closed with E_UNEXPECTED");
    }

    // 3. Corrupted ABI 1.16 table (null timeline callbacks) and bad major version fail closed;
    //    ABI 1.15 legacy fallback allocates ID3D12Fence and keeps partial::Library size check compatible.
    {
        FakeEngine bad_eng;
        BC250_VKD3D_ENGINE_FUNCS bad_funcs{};
        bad_funcs.Size = static_cast<UINT32>(engine_ddi::kEngineFuncsSize116);
        bad_funcs.AbiVersion = (1u << 16) | 16u;
        bad_funcs.CreateCommandQueue = fake_create_queue;
        bad_funcs.CreateHeapFromMemory = fake_create_heap_from_mem;
        bad_funcs.MapHeap = fake_map_heap;
        bad_funcs.UnmapHeap = fake_unmap_heap;
        bad_funcs.QueryLinearImage = fake_query_linear;
        bad_funcs.CreateLinearPlacedResource = fake_create_linear;
        bad_funcs.QueryImageSurface = fake_query_surface;
        // Missing GetQueueSubmissionTimeline / QueryQueueSubmissionState on ABI 1.16 -> E_INVALIDARG.
        engine_ddi::ContextCreateInfo cinfo{};
        cinfo.size = sizeof(cinfo);
        cinfo.boundary_revision = engine_ddi::kBoundaryRevision;
        cinfo.memory_mode = engine_ddi::MemoryMode::RuntimeBacked;
        cinfo.ddi_interface = D3D12DDI_INTERFACE_VERSION_R8;
        cinfo.ddi_version = (94u << 16);
        cinfo.engine_device = &bad_eng.device;
        cinfo.engine_funcs = &bad_funcs;
        cinfo.hooks = {sizeof(cinfo.hooks), &bad_eng, on_dev_err, on_list_err, on_dev_lost, on_bind_list,
                       on_alloc_mem, on_free_mem, nullptr};
        engine_ddi::DeviceContext* bad_ctx = nullptr;
        check(engine_ddi::create_device_context(&cinfo, &bad_ctx) == E_INVALIDARG && bad_ctx == nullptr,
              "corrupted ABI 1.16 table (null timeline hooks): create_device_context fails closed");
        bad_funcs.GetQueueSubmissionTimeline = fake_get_queue_timeline;
        bad_funcs.QueryQueueSubmissionState = fake_query_queue_state;
        bad_funcs.AbiVersion = (2u << 16) | 0u;
        check(engine_ddi::create_device_context(&cinfo, &bad_ctx) == E_INVALIDARG && bad_ctx == nullptr,
              "wrong major ABI 2.0: create_device_context fails closed");
        BC250_VKD3D_DEVICE_CREATE_INFO dci{};
        engine_ddi::AdapterCaps* bad_caps = nullptr;
        check(engine_ddi::query_adapter_caps(&bad_funcs, &dci, &bad_caps) == E_INVALIDARG && bad_caps == nullptr,
              "wrong major ABI 2.0: query_adapter_caps fails closed");
        bad_funcs.AbiVersion = (1u << 16) | 16u;
        bad_funcs.QueryQueueSubmissionState = nullptr;
        check(engine_ddi::query_adapter_caps(&bad_funcs, &dci, &bad_caps) == E_INVALIDARG && bad_caps == nullptr,
              "corrupted ABI 1.16 table: query_adapter_caps fails closed");

        // ABI 1.15 legacy fallback + partial::Library compatibility with BC250_VKD3D_ENGINE_FUNCS_SIZE_1_15.
        TestRig rig(false, 0, (1u << 16) | 15u);
        auto* q = rig.make_queue(D3D12_COMMAND_LIST_TYPE_DIRECT);
        check(q->fence != nullptr && rig.eng.create_fence_calls == 1 && q->vk_timeline == VK_NULL_HANDLE,
              "ABI 1.15 legacy fallback: allocates 1 private ID3D12Fence and leaves vk_timeline null");
        struct PgpStub {
            static HRESULT APIENTRY create(void*, const BC250_VKD3D_PARTIAL_GRAPHICS_DESC*, void** out) {
                *out = reinterpret_cast<void*>(uintptr_t(0x1));
                return S_OK;
            }
            static void APIENTRY release(void*) {}
        };
        BC250_VKD3D_ENGINE_FUNCS f15 = rig.ctx->funcs;
        f15.Size = BC250_VKD3D_ENGINE_FUNCS_SIZE_1_15;
        f15.CreatePartialGraphicsLibrary = &PgpStub::create;
        f15.ReleasePartialGraphicsLibrary = &PgpStub::release;
        engine_ddi::partial::Library pgp_lib;
        BC250_VKD3D_PARTIAL_GRAPHICS_DESC pdesc{};
        check(pgp_lib.create(&f15, &rig.eng.device, pdesc) == S_OK && pgp_lib.get() != nullptr,
              "ABI 1.15 partial::Library: succeeds with BC250_VKD3D_ENGINE_FUNCS_SIZE_1_15");
        check(engine_ddi::destroy_engine_queue(q) == engine_ddi::QueueClose::Retired,
              "ABI 1.15 legacy fallback: queue retired cleanly");
    }
}

void test_fast_guard_lifecycle_transitions() {
    // Null safety for all inline marker lifecycle guards.
    engine_ddi::markers_on_create(nullptr, 0u);
    engine_ddi::markers_on_reset(nullptr, 0u);
    engine_ddi::markers_on_close(nullptr);
    engine_ddi::markers_destroy(nullptr);

    TestRig rig;
    auto list = rig.make_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                              D3D12DDI_COMMAND_LIST_FLAG_NONE, 0xD001u);
    auto* rec = static_cast<engine_ddi::CommandListRecord*>(list.h.pDrvPrivate);
    check(rec->marker_flags == 0u && rec->markers == nullptr,
          "fast-guard: unmarked create leaves marker_flags==0 and markers==nullptr");

    // Reset unmarked -> close unmarked: stays unmarked with zero marker state allocated.
    rig.reset_list(list, D3D12DDI_COMMAND_LIST_FLAG_NONE);
    rig.gfx.pfnDrawInstanced(list.h, 3, 1, 0, 0);
    rig.gfx.pfnCloseCommandList(list.h);
    check(rec->marker_flags == 0u && rec->markers == nullptr,
          "fast-guard: unmarked reset/close allocates no CommandListMarkers");

    // Reset with full-pipeline markers (no markers emitted) -> reset back to unmarked clears stale marker_flags.
    rig.reset_list(list, D3D12DDI_COMMAND_LIST_FLAG_0010_ENABLE_FULLPIPELINE_MARKERS);
    const bool armed_empty = (rec->marker_flags == engine_ddi::kMarkerFullPipelineBit) && (rec->markers == nullptr);
    rig.gfx.pfnCloseCommandList(list.h);
    rig.reset_list(list, D3D12DDI_COMMAND_LIST_FLAG_NONE);
    check(armed_empty && rec->marker_flags == 0u && rec->markers == nullptr,
          "fast-guard: unmarked reset clears stale marker_flags when markers==nullptr");
    rig.gfx.pfnCloseCommandList(list.h);

    // Reset with markers -> emit marker (allocates rec->markers) -> reset unmarked frees/clears state -> destroy cleans up.
    rig.reset_list(list, D3D12DDI_COMMAND_LIST_FLAG_0010_ENABLE_FULLPIPELINE_MARKERS);
    rig.gfx.pfnDrawInstanced(list.h, 3, 1, 0, 0);       // leaves uncommitted ToP latched
    rig.gfx.pfnCloseCommandList(list.h);                // markers_on_close drops uncommitted ToP
    const bool allocated = (rec->markers != nullptr);
    rig.reset_list(list, D3D12DDI_COMMAND_LIST_FLAG_NONE);
    check(allocated && rec->marker_flags == 0u,
          "fast-guard: marked->unmarked transition with allocated markers clears marker_flags via slow path");
    rig.gfx.pfnCloseCommandList(list.h);

    rig.core.pfnDestroyCommandList(rig.hdev, list.h);
    check(rec->marker_flags == 0u && rec->markers == nullptr,
          "fast-guard: destroy releases CommandListMarkers and clears marker_flags");
}

} // namespace

int main() {
    test_full_pipeline_flags_0x2_alone();
    test_legacy_0x1_and_disabled_0x0();
    test_execute_bundle_enabled_repeated_and_disabled();
    test_copy_compute_and_high_word_split();
    test_execute_command_lists_mode_init_paths();
    test_abi16_init_retirement();
    test_abi16_timeline_fusion_and_history_wait();
    test_fast_guard_lifecycle_transitions();
    if (g_failures) {
        std::printf("FAIL markers-test: %d failures\n", g_failures);
        return 1;
    }
    std::puts("PASS markers-test: 0x2 full-pipeline, 0x1 legacy, 0x0 zero-overhead, ExecuteBundle enabled/repeated/disabled, COPY/COMPUTE heaps, 32-bit wrap split, V10 cleanup, fast-guard lifecycle");
    return 0;
}
