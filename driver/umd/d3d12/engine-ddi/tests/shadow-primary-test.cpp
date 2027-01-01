// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host unit tests for shadow-primary backing (OPTIMAL committed shadow resource
// copied into the linear primary inside pfnPresent for Flip and redirected-Flip
// presents), including UMD-local device allow-list gating, all exclusion predicates,
// OOM fallback, mid-flight ResizeBuffers with pending Present, and device loss.
#include "internal.h"
#include "replay.h"
#include "../present-outputs.h"
#include "../../../contract/bc250_shared_surface.h"
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <unordered_map>
#include <vector>

using namespace engine_ddi;

namespace {

int g_failures = 0;

void check(bool ok, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", buf);
    if (!ok) ++g_failures;
}

struct CmdEvent {
    enum Kind { Barrier, CopyRes, CopyTex, Resolve, Discard } kind;
    ID3D12Resource* dst = nullptr;
    ID3D12Resource* src = nullptr;
    D3D12_RESOURCE_STATES before = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES after = D3D12_RESOURCE_STATE_COMMON;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

struct ViewEvent {
    enum Kind { Rtv, Srv, Uav } kind;
    ID3D12Resource* resource = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

class FakeFence final : public ID3D12Fence {
public:
    std::atomic<ULONG> refs{1};
    std::atomic<UINT64> completed{0};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = refs.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return completed.load(); }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Signal(UINT64 v) override {
        completed.store(v);
        return S_OK;
    }
};

class FakeHeap final : public ID3D12Heap {
public:
    std::atomic<ULONG> refs{1};
    D3D12_HEAP_DESC desc{};
    D3DKMT_HANDLE allocation = 0;
    std::atomic<uint32_t>* live = nullptr;
    FakeHeap(const D3D12_HEAP_DESC& d, std::atomic<uint32_t>* c) : desc(d), live(c) {
        if (live) live->fetch_add(1);
    }
    ~FakeHeap() {
        if (live) live->fetch_sub(1);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = refs.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    D3D12_HEAP_DESC STDMETHODCALLTYPE GetDesc() override { return desc; }
};

class FakeResource final : public ID3D12Resource {
public:
    std::atomic<ULONG> refs{1};
    D3D12_RESOURCE_DESC desc{};
    bool is_linear_primary = false;
    bool is_shadow_optimal = false;
    D3DKMT_HANDLE allocation = 0;
    uint32_t pixel_value = 0;
    std::vector<DXGI_FORMAT> castable;
    std::atomic<uint32_t>* live = nullptr;
    std::unordered_map<D3DKMT_HANDLE, FakeResource*>* alloc_map = nullptr;
    FakeResource(const D3D12_RESOURCE_DESC& d, bool lin, bool sh, std::atomic<uint32_t>* c)
        : desc(d), is_linear_primary(lin), is_shadow_optimal(sh), live(c) {
        if (live) live->fetch_add(1);
    }
    ~FakeResource() {
        if (alloc_map && allocation) {
            auto it = alloc_map->find(allocation);
            if (it != alloc_map->end() && it->second == this) alloc_map->erase(it);
        }
        if (live) live->fetch_sub(1);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) || riid == __uuidof(ID3D12DeviceChild) ||
            riid == __uuidof(ID3D12Pageable) || riid == __uuidof(ID3D12Resource)) {
            AddRef();
            *out = static_cast<ID3D12Resource*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = refs.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Map(UINT, const D3D12_RANGE*, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE Unmap(UINT, const D3D12_RANGE*) override {}
    D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { return desc; }
    D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override { return 0; }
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

class FakeAllocator final : public ID3D12CommandAllocator {
public:
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = refs.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Reset() override { return S_OK; }
};

class FakeCmdList final : public ID3D12GraphicsCommandList {
public:
    std::atomic<ULONG> refs{1};
    D3D12_COMMAND_LIST_TYPE type;
    std::vector<CmdEvent>* events;
    FakeCmdList(D3D12_COMMAND_LIST_TYPE t, std::vector<CmdEvent>* ev) : type(t), events(ev) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = refs.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() override { return type; }
    HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator*, ID3D12PipelineState*) override { return S_OK; }
    void STDMETHODCALLTYPE ClearState(ID3D12PipelineState*) override {}
    void STDMETHODCALLTYPE DrawInstanced(UINT, UINT, UINT, UINT) override {}
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT, UINT, UINT, INT, UINT) override {}
    void STDMETHODCALLTYPE Dispatch(UINT, UINT, UINT) override {}
    void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64) override {}
    void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION* dst, UINT, UINT, UINT,
                                             const D3D12_TEXTURE_COPY_LOCATION* src, const D3D12_BOX*) override {
        if (events) events->push_back({CmdEvent::CopyTex, dst ? dst->pResource : nullptr, src ? src->pResource : nullptr});
    }
    void STDMETHODCALLTYPE CopyResource(ID3D12Resource* dst, ID3D12Resource* src) override {
        if (events) events->push_back({CmdEvent::CopyRes, dst, src});
    }
    void STDMETHODCALLTYPE CopyTiles(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
                                     const D3D12_TILE_REGION_SIZE*, ID3D12Resource*, UINT64,
                                     D3D12_TILE_COPY_FLAGS) override {}
    void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource* dst, UINT, ID3D12Resource* src, UINT,
                                              DXGI_FORMAT fmt) override {
        if (events) events->push_back({CmdEvent::Resolve, dst, src, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON, fmt});
    }
    void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY) override {}
    void STDMETHODCALLTYPE RSSetViewports(UINT, const D3D12_VIEWPORT*) override {}
    void STDMETHODCALLTYPE RSSetScissorRects(UINT, const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT[4]) override {}
    void STDMETHODCALLTYPE OMSetStencilRef(UINT) override {}
    void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState*) override {}
    void STDMETHODCALLTYPE ResourceBarrier(UINT count, const D3D12_RESOURCE_BARRIER* barriers) override {
        if (!events || !barriers) return;
        for (UINT i = 0; i < count; ++i) {
            if (barriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
                events->push_back({CmdEvent::Barrier, barriers[i].Transition.pResource, nullptr,
                                   barriers[i].Transition.StateBefore, barriers[i].Transition.StateAfter});
            }
        }
    }
    void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList*) override {}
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
                                                        ID3D12Resource*, const UINT[4], UINT, const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                         ID3D12Resource*, const FLOAT[4], UINT, const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE DiscardResource(ID3D12Resource* res, const D3D12_DISCARD_REGION*) override {
        if (events) events->push_back({CmdEvent::Discard, res, nullptr});
    }
    void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT) override {}
    void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT) override {}
    void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT, UINT, ID3D12Resource*, UINT64) override {}
    void STDMETHODCALLTYPE SetPredication(ID3D12Resource*, UINT64, D3D12_PREDICATION_OP) override {}
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature*, UINT, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64) override {}
};

class FakeQueue final : public ID3D12CommandQueue {
public:
    std::atomic<ULONG> refs{1};
    bool auto_complete = true;
    HRESULT signal_hr = S_OK;
    std::vector<std::pair<ID3D12Fence*, UINT64>> pending_signals;
    void complete_pending() {
        auto list = std::move(pending_signals);
        pending_signals.clear();
        for (const auto& s : list)
            if (s.first) s.first->Signal(s.second);
    }
    void remove_pending() {
        auto list = std::move(pending_signals);
        pending_signals.clear();
        for (const auto& s : list)
            if (s.first) s.first->Signal(UINT64_MAX);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        complete_pending();
        const ULONG r = refs.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*,
                                              const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT,
                                              const D3D12_TILE_RANGE_FLAGS*, const UINT*, const UINT*,
                                              D3D12_TILE_MAPPING_FLAGS) override {}
    void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, ID3D12Resource*,
                                            const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*,
                                            D3D12_TILE_MAPPING_FLAGS) override {}
    void STDMETHODCALLTYPE ExecuteCommandLists(UINT, ID3D12CommandList* const*) override {}
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override {
        if (FAILED(signal_hr)) return signal_hr;
        if (auto_complete && fence) {
            fence->Signal(value);
        } else if (fence) {
            pending_signals.push_back({fence, value});
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence*, UINT64) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64* out) override {
        if (out) *out = 1000000;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64* g, UINT64* c) override {
        if (g) *g = 0;
        if (c) *c = 0;
        return S_OK;
    }
    D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return {}; }
};

class FakeDevice final : public ID3D12Device10 {
public:
    std::atomic<ULONG> refs{1};
    std::atomic<uint32_t> live_heaps{0};
    std::atomic<uint32_t> live_resources{0};
    std::atomic<uint32_t> committed2_calls{0};
    std::atomic<uint32_t> committed3_calls{0};
    HRESULT fail_committed_hr = S_OK;
    HRESULT removed_reason = S_OK;
    std::vector<CmdEvent> init_events;
    std::vector<ViewEvent> view_events;
    std::unordered_map<D3DKMT_HANDLE, FakeResource*> alloc_to_resource;
    std::vector<FakeQueue*> queues;
    std::vector<FakeFence*> fences;
    bool queue_auto_complete = true;

    FakeQueue* last_queue() const { return queues.empty() ? nullptr : queues.back(); }

    void set_all_queues_auto(bool auto_on) {
        queue_auto_complete = auto_on;
        for (auto* q : queues) q->auto_complete = auto_on;
    }
    void complete_all_queues() {
        for (auto* q : queues) q->complete_pending();
    }
    void trigger_device_removed() {
        removed_reason = DXGI_ERROR_DEVICE_REMOVED;
        for (auto* q : queues) {
            q->signal_hr = DXGI_ERROR_DEVICE_REMOVED;
            q->remove_pending();
        }
        for (auto* f : fences) f->Signal(UINT64_MAX);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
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
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override { return refs.fetch_sub(1) - 1; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    UINT STDMETHODCALLTYPE GetNodeCount() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC*, REFIID, void** out) override {
        auto* q = new FakeQueue();
        q->auto_complete = queue_auto_complete;
        q->signal_hr = removed_reason;
        queues.push_back(q);
        *out = q;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID, void** out) override {
        *out = new FakeAllocator();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE t, ID3D12CommandAllocator*,
                                                ID3D12PipelineState*, REFIID, void** out) override {
        *out = new FakeCmdList(t, &init_events);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE, void*, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override { return 32; }
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT, const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource* res, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc,
                                                    D3D12_CPU_DESCRIPTOR_HANDLE) override {
        view_events.push_back({ViewEvent::Srv, res, desc ? desc->Format : DXGI_FORMAT_UNKNOWN});
    }
    void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource* res, ID3D12Resource*,
                                                     const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc,
                                                     D3D12_CPU_DESCRIPTOR_HANDLE) override {
        view_events.push_back({ViewEvent::Uav, res, desc ? desc->Format : DXGI_FORMAT_UNKNOWN});
    }
    void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource* res, const D3D12_RENDER_TARGET_VIEW_DESC* desc,
                                                  D3D12_CPU_DESCRIPTOR_HANDLE) override {
        view_events.push_back({ViewEvent::Rtv, res, desc ? desc->Format : DXGI_FORMAT_UNKNOWN});
    }
    void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CopyDescriptors(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT,
                                           const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*,
                                           D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                 D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT, UINT, const D3D12_RESOURCE_DESC*) override {
        return {65536, 65536};
    }
    D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE t) override {
        return {t, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                      const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                      const D3D12_CLEAR_VALUE*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC* d, REFIID, void** out) override {
        *out = new FakeHeap(*d, &live_heaps);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*,
                                                   D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                     const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64 initial, D3D12_FENCE_FLAGS, REFIID, void** out) override {
        auto* f = new FakeFence();
        f->completed.store(FAILED(removed_reason) ? UINT64_MAX : initial);
        fences.push_back(f);
        *out = f;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return removed_reason; }
    void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC*, UINT, UINT n, UINT64,
                                                 D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layouts, UINT* rows,
                                                 UINT64* row_bytes, UINT64* total) override {
        if (layouts && n) std::memset(layouts, 0, sizeof(*layouts) * n);
        if (rows && n) std::memset(rows, 0, sizeof(*rows) * n);
        if (row_bytes && n) std::memset(row_bytes, 0, sizeof(*row_bytes) * n);
        if (total) *total = 0;
    }
    HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT* ntiles, D3D12_PACKED_MIP_INFO* packed,
                                             D3D12_TILE_SHAPE* shape, UINT* sub_count, UINT,
                                             D3D12_SUBRESOURCE_TILING* tilings) override {
        if (ntiles) *ntiles = 0;
        if (packed) *packed = {};
        if (shape) *shape = {};
        if (sub_count) *sub_count = 0;
        if (tilings) *tilings = {};
    }
    LUID STDMETHODCALLTYPE GetAdapterLuid() override { return {}; }
    HRESULT STDMETHODCALLTYPE CreatePipelineLibrary(const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetEventOnMultipleFenceCompletion(ID3D12Fence* const*, const UINT64*, UINT,
                                                                D3D12_MULTIPLE_FENCE_WAIT_FLAGS, HANDLE) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetResidencyPriority(UINT, ID3D12Pageable* const*, const D3D12_RESIDENCY_PRIORITY*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromAddress(const void*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromFileMapping(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnqueueMakeResident(D3D12_RESIDENCY_FLAGS, UINT, ID3D12Pageable* const*, ID3D12Fence*, UINT64) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT, D3D12_COMMAND_LIST_TYPE t, D3D12_COMMAND_LIST_FLAGS, REFIID, void** out) override {
        *out = new FakeCmdList(t, &init_events);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession(const D3D12_PROTECTED_RESOURCE_SESSION_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource1(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateHeap1(const D3D12_HEAP_DESC*, ID3D12ProtectedResourceSession*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateReservedResource1(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                      const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                      REFIID, void**) override { return E_NOTIMPL; }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo1(UINT, UINT n, const D3D12_RESOURCE_DESC*,
                                                                                D3D12_RESOURCE_ALLOCATION_INFO1* info1) override {
        if (info1 && n) std::memset(info1, 0, sizeof(*info1) * n);
        return {65536, 65536};
    }
    HRESULT STDMETHODCALLTYPE CreateLifetimeTracker(ID3D12LifetimeOwner*, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE RemoveDevice() override {}
    HRESULT STDMETHODCALLTYPE EnumerateMetaCommands(UINT*, D3D12_META_COMMAND_DESC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumerateMetaCommandParameters(REFGUID, D3D12_META_COMMAND_PARAMETER_STAGE, UINT*, UINT*,
                                                             D3D12_META_COMMAND_PARAMETER_DESC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateMetaCommand(REFGUID, UINT, const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateStateObject(const D3D12_STATE_OBJECT_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetRaytracingAccelerationStructurePrebuildInfo(
        const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS*,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO* info) override {
        if (info) *info = {};
    }
    D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS STDMETHODCALLTYPE CheckDriverMatchingIdentifier(
        D3D12_SERIALIZED_DATA_TYPE, const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER*) override {
        return D3D12_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE;
    }
    HRESULT STDMETHODCALLTYPE SetBackgroundProcessingMode(D3D12_BACKGROUND_PROCESSING_MODE, D3D12_MEASUREMENTS_ACTION,
                                                          HANDLE, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AddToStateObject(const D3D12_STATE_OBJECT_DESC*, ID3D12StateObject*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession1(const D3D12_PROTECTED_RESOURCE_SESSION_DESC1*, REFIID, void**) override { return E_NOTIMPL; }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo2(UINT, UINT n, const D3D12_RESOURCE_DESC1* descs,
                                                                                D3D12_RESOURCE_ALLOCATION_INFO1* info1) override {
        if (info1 && n) std::memset(info1, 0, sizeof(*info1) * n);
        if (!descs || !n) return {UINT64_MAX, 0};
        const uint64_t sz = std::max<uint64_t>(65536, descs[0].Width * descs[0].Height * 4ull);
        return {(sz + 65535ull) & ~65535ull, 65536};
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource2(const D3D12_HEAP_PROPERTIES* hp, D3D12_HEAP_FLAGS hf,
                                                       const D3D12_RESOURCE_DESC1* d, D3D12_RESOURCE_STATES,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       REFIID, void** out) override {
        committed2_calls.fetch_add(1);
        if (FAILED(fail_committed_hr)) return fail_committed_hr;
        if (!hp || hp->Type != D3D12_HEAP_TYPE_DEFAULT || hf != D3D12_HEAP_FLAG_NONE || !d || !out)
            return E_INVALIDARG;
        D3D12_RESOURCE_DESC d0{d->Dimension, d->Alignment, d->Width, d->Height, d->DepthOrArraySize, d->MipLevels,
                               d->Format, d->SampleDesc, d->Layout, d->Flags};
        *out = new FakeResource(d0, false, true, &live_resources);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource1(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1* d,
                                                    D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID,
                                                    void** out) override {
        if (!d || !out) return E_INVALIDARG;
        D3D12_RESOURCE_DESC d0{d->Dimension, d->Alignment, d->Width, d->Height, d->DepthOrArraySize, d->MipLevels,
                               d->Format, d->SampleDesc, d->Layout, d->Flags};
        *out = new FakeResource(d0, false, false, &live_resources);
        return S_OK;
    }
    void STDMETHODCALLTYPE CreateSamplerFeedbackUnorderedAccessView(ID3D12Resource*, ID3D12Resource*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE GetCopyableFootprints1(const D3D12_RESOURCE_DESC1*, UINT, UINT n, UINT64,
                                                  D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layouts, UINT* rows,
                                                  UINT64* row_bytes, UINT64* total) override {
        if (layouts && n) std::memset(layouts, 0, sizeof(*layouts) * n);
        if (rows && n) std::memset(rows, 0, sizeof(*rows) * n);
        if (row_bytes && n) std::memset(row_bytes, 0, sizeof(*row_bytes) * n);
        if (total) *total = 0;
    }
    HRESULT STDMETHODCALLTYPE CreateShaderCacheSession(const D3D12_SHADER_CACHE_SESSION_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAGS, D3D12_SHADER_CACHE_CONTROL_FLAGS) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue1(const D3D12_COMMAND_QUEUE_DESC*, REFIID, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource3(const D3D12_HEAP_PROPERTIES* hp, D3D12_HEAP_FLAGS hf,
                                                       const D3D12_RESOURCE_DESC1* d, D3D12_BARRIER_LAYOUT,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       UINT32 num_castable, const DXGI_FORMAT* castable, REFIID,
                                                       void** out) override {
        committed3_calls.fetch_add(1);
        if (FAILED(fail_committed_hr)) return fail_committed_hr;
        if (!hp || hp->Type != D3D12_HEAP_TYPE_DEFAULT || hf != D3D12_HEAP_FLAG_NONE || !d || !out)
            return E_INVALIDARG;
        D3D12_RESOURCE_DESC d0{d->Dimension, d->Alignment, d->Width, d->Height, d->DepthOrArraySize, d->MipLevels,
                               d->Format, d->SampleDesc, d->Layout, d->Flags};
        auto* r = new FakeResource(d0, false, true, &live_resources);
        if (num_castable && castable) r->castable.assign(castable, castable + num_castable);
        *out = r;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource2(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1* d,
                                                    D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, UINT32,
                                                    const DXGI_FORMAT*, REFIID, void** out) override {
        if (!d || !out) return E_INVALIDARG;
        D3D12_RESOURCE_DESC d0{d->Dimension, d->Alignment, d->Width, d->Height, d->DepthOrArraySize, d->MipLevels,
                               d->Format, d->SampleDesc, d->Layout, d->Flags};
        *out = new FakeResource(d0, false, false, &live_resources);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource2(const D3D12_RESOURCE_DESC*, D3D12_BARRIER_LAYOUT,
                                                      const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                      UINT32, const DXGI_FORMAT*, REFIID, void**) override {
        return E_NOTIMPL;
    }
};

struct ShellStub {
    std::atomic<uint32_t> alloc_calls{0};
    std::atomic<uint32_t> adopt_calls{0};
    std::atomic<uint32_t> free_calls{0};
    std::atomic<uint32_t> errors{0};
    std::atomic<uint32_t> next_handle{0x500};
    std::atomic<uint64_t> next_va{0x40000000ull};
    std::atomic<bool> device_lost{false};
    FakeDevice* dev = nullptr;
};

HRESULT APIENTRY stub_allocate(void* shell, const MemoryRequest* req, ImportedMemory* out) {
    auto* s = static_cast<ShellStub*>(shell);
    s->alloc_calls.fetch_add(1);
    const uint64_t a = req->alignment ? req->alignment : 65536;
    uint64_t va = s->next_va.fetch_add(req->byte_size + a);
    va = (va + a - 1) & ~(a - 1);
    const D3DKMT_HANDLE h = s->next_handle.fetch_add(1);
    *out = {};
    out->size = sizeof(ImportedMemory);
    out->memory_type_index = 0;
    out->memory = (VkDeviceMemory)static_cast<uintptr_t>(h);
    out->byte_size = req->byte_size;
    out->allocation = h;
    out->gpu_va = va;
    out->cookie = s;
    return S_OK;
}
HRESULT APIENTRY stub_adopt(void* shell, const AdoptRequest* req, ImportedMemory* out) {
    auto* s = static_cast<ShellStub*>(shell);
    s->adopt_calls.fetch_add(1);
    const uint64_t a = req->alignment ? req->alignment : 65536;
    uint64_t va = s->next_va.fetch_add(req->byte_size + a);
    va = (va + a - 1) & ~(a - 1);
    *out = {};
    out->size = sizeof(ImportedMemory);
    out->memory_type_index = 0;
    out->memory = (VkDeviceMemory)static_cast<uintptr_t>(req->allocation);
    out->byte_size = req->byte_size;
    out->allocation = req->allocation;
    out->gpu_va = va;
    out->cookie = s;
    return S_OK;
}
HRESULT APIENTRY stub_free(void* shell, const ImportedMemory*) {
    static_cast<ShellStub*>(shell)->free_calls.fetch_add(1);
    return S_OK;
}
void APIENTRY stub_device_error(void* shell, HRESULT) { static_cast<ShellStub*>(shell)->errors.fetch_add(1); }
void APIENTRY stub_list_error(void*, D3D12DDI_HRTCOMMANDLIST, HRESULT) {}
BOOL APIENTRY stub_device_lost(void* shell) {
    return static_cast<ShellStub*>(shell)->device_lost.load() ? TRUE : FALSE;
}

template <typename T>
D3DKMT_HANDLE vk_mem_to_alloc(T mem) noexcept {
    if constexpr (std::is_pointer_v<T>)
        return static_cast<D3DKMT_HANDLE>(reinterpret_cast<uintptr_t>(mem));
    else
        return static_cast<D3DKMT_HANDLE>(mem);
}

HRESULT APIENTRY stub_create_heap_from_memory(void* dev, const BC250_VKD3D_IMPORTED_MEMORY* m,
                                              const D3D12_HEAP_DESC* d, REFIID, void** out) {
    auto* fd = static_cast<FakeDevice*>(dev);
    auto* h = new FakeHeap(*d, &fd->live_heaps);
    if (m) h->allocation = vk_mem_to_alloc(m->Memory);
    *out = h;
    return S_OK;
}

HRESULT APIENTRY stub_query_linear_image(void*, const D3D12_RESOURCE_DESC1* d,
                                         BC250_VKD3D_LINEAR_IMAGE_INFO* out) {
    if (!d || !out) return E_INVALIDARG;
    const uint64_t bpp = (d->Format == DXGI_FORMAT_R16G16B16A16_FLOAT) ? 8 : 4;
    const uint64_t pitch = ((d->Width * bpp) + 255ull) & ~255ull;
    const uint64_t h4 = (static_cast<uint64_t>(d->Height) + 3ull) & ~3ull;
    const uint64_t size = ((pitch * h4) + 65535ull) & ~65535ull;
    out->Offset = 0;
    out->RowPitch = pitch;
    out->LayoutSize = size;
    out->MemorySize = size;
    out->MemoryAlignment = 65536;
    out->MemoryTypeBits = 1;
    return S_OK;
}

HRESULT APIENTRY stub_create_linear_placed(void* dev, void* heap, UINT64, const D3D12_RESOURCE_DESC1* d, UINT32,
                                           const D3D12_CLEAR_VALUE*, REFIID, void** out,
                                           BC250_VKD3D_LINEAR_IMAGE_INFO* bound) {
    auto* fd = static_cast<FakeDevice*>(dev);
    HRESULT hr = stub_query_linear_image(dev, d, bound);
    if (FAILED(hr)) return hr;
    D3D12_RESOURCE_DESC d0{d->Dimension, d->Alignment, d->Width, d->Height, d->DepthOrArraySize, d->MipLevels,
                           d->Format, d->SampleDesc, d->Layout, d->Flags};
    auto* r = new FakeResource(d0, true, false, &fd->live_resources);
    if (heap) {
        r->allocation = static_cast<FakeHeap*>(heap)->allocation;
        r->alloc_map = &fd->alloc_to_resource;
        if (r->allocation) fd->alloc_to_resource[r->allocation] = r;
    }
    *out = r;
    return S_OK;
}

HRESULT APIENTRY stub_create_queue(void* dev, const BC250_VKD3D_COMMAND_QUEUE_DESC* d, void*, REFIID riid,
                                   void** out) {
    D3D12_COMMAND_QUEUE_DESC qd{};
    if (d) {
        qd.Type = static_cast<D3D12_COMMAND_LIST_TYPE>(d->Type);
        qd.Priority = d->Priority;
        qd.Flags = static_cast<D3D12_COMMAND_QUEUE_FLAGS>(d->Flags);
        qd.NodeMask = d->NodeMask;
    }
    return static_cast<ID3D12Device*>(dev)->CreateCommandQueue(&qd, riid, out);
}
HRESULT APIENTRY stub_map_heap(void*, void**) { return E_NOTIMPL; }
HRESULT APIENTRY stub_unmap_heap(void*) { return E_NOTIMPL; }
HRESULT APIENTRY stub_query_surface(void*, const D3D12_RESOURCE_DESC1*, BC250_VKD3D_IMAGE_SURFACE*) {
    return E_NOTIMPL;
}
HRESULT APIENTRY stub_bind_table(void*, D3D12DDI_HRTCOMMANDLIST, uint32_t) { return S_OK; }

DeviceContext* g_active_ctx = nullptr;
DeviceContext* APIENTRY test_resolve(D3D12DDI_HDEVICE) { return g_active_ctx; }

D3D12DDI_DEVICE_FUNCS_CORE_0088 g_core{};
D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 g_list{};
bool g_tables_filled = false;

struct Harness {
    FakeDevice dev{};
    ShellStub shell{};
    BC250_VKD3D_ENGINE_FUNCS funcs{};
    DeviceContext* ctx = nullptr;
    D3D12DDI_HDEVICE hdev{};

    bool init(bool enable_shadow) {
        shell.dev = &dev;
        funcs.Size = sizeof(funcs);
        funcs.AbiVersion = (1u << 16) | 12u;
        funcs.CreateCommandQueue = &stub_create_queue;
        funcs.MapHeap = &stub_map_heap;
        funcs.UnmapHeap = &stub_unmap_heap;
        funcs.CreateHeapFromMemory = &stub_create_heap_from_memory;
        funcs.QueryLinearImage = &stub_query_linear_image;
        funcs.CreateLinearPlacedResource = &stub_create_linear_placed;
        funcs.QueryImageSurface = &stub_query_surface;
        ContextCreateInfo ci{};
        ci.size = sizeof(ci);
        ci.boundary_revision = kBoundaryRevision;
        ci.memory_mode = MemoryMode::RuntimeBacked;
        ci.ddi_interface = D3D12DDI_INTERFACE_VERSION_R8;
#if defined(D3D12DDI_BUILD_VERSION_0119)
        ci.ddi_version = (D3D12DDI_BUILD_VERSION_0119 << 16);
#else
        ci.ddi_version = (0x0077u << 16);
#endif
        ci.engine_device = &dev;
        ci.engine_funcs = &funcs;
        ci.hooks = {sizeof(ShellHooks), &shell, &stub_device_error, &stub_list_error, &stub_device_lost,
                    &stub_bind_table, &stub_allocate, &stub_free, &stub_adopt};
        if (create_device_context(&ci, &ctx) != S_OK || !ctx) return false;
        hdev = {ctx};
        g_active_ctx = ctx;
        if (!g_tables_filled) {
            FillInfo fi{sizeof(FillInfo), &test_resolve};
            if (fill_device_core(&g_core, sizeof(g_core), &fi) != S_OK) return false;
            if (fill_command_list(&g_list, sizeof(g_list), kGraphicsListTable, &fi) != S_OK) return false;
            g_tables_filled = true;
        }
        if (enable_shadow && set_shadow_primary(ctx, true) != S_OK) return false;
        return true;
    }

    struct PrimaryAlloc {
        HeapRecord heap_rec{};
        ResourceRecord res_rec{};
        D3D12DDI_HHEAP hheap() { return {&heap_rec}; }
        D3D12DDI_HRESOURCE hres() { return {&res_rec}; }
        ResourceRecord* record() { return &res_rec; }
    };

    HRESULT create_primary(PrimaryAlloc& a, uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                           UINT rflags,
                           UINT hflags = D3D12DDI_HEAP_FLAG_PRIMARY,
                           D3D12DDI_CPU_PAGE_PROPERTY cpu = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                           D3D12DDI_TEXTURE_LAYOUT layout = D3D12DDI_TL_UNDEFINED,
                           uint32_t mips = 1, uint32_t samples = 1,
                           D3D12DDI_BARRIER_LAYOUT init_layout = D3D12DDI_BARRIER_LAYOUT_COMMON,
                           uint32_t num_castable = 0, const DXGI_FORMAT* castable = nullptr,
                           D3D12DDI_MEMORY_POOL pool = D3D12DDI_MEMORY_POOL_L1) {
        D3D12DDIARG_CREATEHEAP_0001 hd{};
        hd.ByteSize = UINT64_MAX;
        hd.Alignment = 0;
        hd.MemoryPool = pool;
        hd.CPUPageProperty = cpu;
        hd.CreationNodeMask = 1;
        hd.VisibleNodeMask = 1;
        const bool is_rt_ds = (rflags & (D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                                         D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) != 0;
        hd.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(
            hflags | (is_rt_ds ? D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES : D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES));
        D3D12DDIARG_CREATERESOURCE_0088 rd{};
        rd.ResourceType = D3D12DDI_RT_TEXTURE2D;
        rd.Width = w;
        rd.Height = h;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = static_cast<UINT16>(mips);
        rd.Format = fmt;
        rd.SampleDesc = {samples, 0};
        rd.Layout = layout;
        rd.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(rflags);
        rd.InitialBarrierLayout = init_layout;
        rd.NumCastableFormats = num_castable;
        rd.pCastableFormats = castable;
        D3D12DDI_HRTRESOURCE rt{&a};
        return g_core.pfnCreateHeapAndResource(hdev, &hd, a.hheap(), rt, &rd, nullptr, {}, a.hres());
    }

    HRESULT open_linear_primary(PrimaryAlloc& a, uint32_t w, uint32_t h, DXGI_FORMAT fmt, D3DKMT_HANDLE handle) {
        D3D12_RESOURCE_DESC1 d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = w;
        d.Height = h;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.Format = fmt;
        d.SampleDesc = {1, 0};
        d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        BC250_VKD3D_LINEAR_IMAGE_INFO li{};
        li.Size = sizeof(li);
        if (FAILED(stub_query_linear_image(&dev, &d, &li))) return E_FAIL;
        const AMDGPU_WDDM_SURFACE_FORMAT* row = Bc250SharedSurfaceRecordFormat(static_cast<unsigned long>(fmt));
        if (!row) return E_FAIL;
        BC250_SHARED_SURFACE shared{};
        shared.Width = w;
        shared.Height = h;
        shared.Pitch = static_cast<unsigned long>(li.RowPitch);
        shared.DxgiFormat = static_cast<unsigned long>(fmt);
        shared.D3dDdiFormat = row->d3dddi;
        shared.BindFlags = BC250_SHARED_BIND_SHADER_RESOURCE | BC250_SHARED_BIND_RENDER_TARGET;
        shared.BytesPerPixel = row->bytes_per_pixel;
        shared.Size = li.MemorySize;
        shared.Shared = 1;
        BC250_WDDM_ALLOCATION_PRIVATE alloc_priv{};
        BC250_SURFACE_RESOURCE_PRIVATE res_priv{};
        if (Bc250SharedSurfaceEncode(&shared, &alloc_priv, &res_priv) != BC250_SHARED_SURFACE_OK) return E_FAIL;

        D3DDDI_OPENALLOCATIONINFO info{};
        info.hAllocation = handle;
        info.pPrivateDriverData = &alloc_priv;
        info.PrivateDriverDataSize = sizeof(alloc_priv);
        D3D12DDIARG_OPENHEAP_0003 args{};
        args.NumAllocations = 1;
        args.pOpenAllocationInfo = &info;
        args.pPrivateDriverData = &res_priv;
        args.PrivateDriverDataSize = sizeof(res_priv);
        args.InitialResourceState = D3D12DDI_RESOURCE_STATE_COMMON;
        D3D12DDI_HRTRESOURCE rt{&a};
        return g_core.pfnOpenHeapAndResource(hdev, &args, a.hheap(), rt, {}, a.hres());
    }

    void destroy_primary(PrimaryAlloc& a) {
        g_core.pfnDestroyHeapAndResource(hdev, a.hheap(), a.hres());
    }

    HRESULT teardown(uint32_t* live = nullptr) {
        uint32_t l = 0;
        HRESULT hr = destroy_device_context(ctx, &l);
        if (live) *live = l;
        ctx = nullptr;
        g_active_ctx = nullptr;
        return hr;
    }
};

struct TempCmdList {
    CommandListRecord rec{};
    FakeCmdList* engine = nullptr;
    std::vector<CmdEvent> events;
    void init(DeviceContext* ctx) {
        engine = new FakeCmdList(D3D12_COMMAND_LIST_TYPE_DIRECT, &events);
        rec.h = {Tag::CommandList, 0, engine, ctx};
        rec.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        rec.table = kGraphicsListTable;
        rec.recording = true;
        rec.inline_budget = UINT32_MAX;
    }
    D3D12DDI_HCOMMANDLIST handle() { return {&rec}; }
    void close() {
        if (engine) {
            engine->Release();
            engine = nullptr;
        }
    }
};

void replay_cmd_events(const std::vector<CmdEvent>& events) {
    for (const auto& ev : events) {
        if (ev.kind == CmdEvent::CopyRes && ev.dst && ev.src) {
            static_cast<FakeResource*>(ev.dst)->pixel_value = static_cast<FakeResource*>(ev.src)->pixel_value;
        }
    }
}

void test_chip_capability_gate() {
    check(shadow_primary_default_for_device(0x1002u, 0x15BFu),
          "device-table: Phoenix 1002:15BF enables shadow primary by default");
    check(!shadow_primary_default_for_device(0x1002u, 0x13FEu),
          "device-table: BC-250 1002:13FE keeps shadow primary OFF by default");
    const uint32_t other_ids[] = {0x13FCu, 0x13DBu, 0x13F9u, 0x13FAu, 0x13FBu, 0x13DAu, 0x13DCu, 0x73BFu, 0x0000u};
    for (uint32_t id : other_ids) {
        check(!shadow_primary_default_for_device(0x1002u, id),
              "device-table: device 1002:%04X keeps shadow primary OFF by default", id);
    }
    check(!shadow_primary_default_for_device(0x1414u, 0x15BFu),
          "device-table: non-AMD vendor with 15BF keeps shadow primary OFF by default");
    check(!shadow_primary_default_for_device(0x0000u, 0x0000u),
          "device-table: zero vendor/device keeps shadow primary OFF by default");
    check(!shadow_primary_default_for_device(0x11002u, 0x15BFu) &&
              !shadow_primary_default_for_device(0x1002u, 0x115BFu),
          "device-table: out-of-range 32-bit vendor/device IDs rejected without truncation");

    // Generic lookup helper: custom table match, miss, null pointer, and zero count.
    static constexpr ShadowPrimaryDeviceRow kCustom[] = {
        {0x1002u, 0x13FEu},
    };
    check(shadow_primary_default_lookup(kCustom, 1, 0x1002u, 0x13FEu),
          "device-table: custom lookup matches 1002:13FE");
    check(!shadow_primary_default_lookup(kCustom, 1, 0x1002u, 0x15BFu),
          "device-table: custom lookup rejects unlisted 1002:15BF");
    check(!shadow_primary_default_lookup(nullptr, 1, 0x1002u, 0x13FEu),
          "device-table: custom lookup rejects null table");
    check(!shadow_primary_default_lookup(kCustom, 0, 0x1002u, 0x13FEu),
          "device-table: custom lookup rejects zero count");
}

void test_creation_and_all_exclusions() {
    Harness H;
    check(H.init(true), "create: init harness");
    if (!H.ctx) return;
    check(set_shadow_primary(nullptr, true) == E_INVALIDARG, "create: set_shadow_primary(null) -> E_INVALIDARG");
    check(H.ctx->shadow_primary_enabled, "create: shadow_primary_enabled on");

    // 1. Eligible 2560x1600 BGRA8 primary
    Harness::PrimaryAlloc p;
    const UINT rt_uav = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                        D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
    HRESULT hr = H.create_primary(p, 2560, 1600, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav);
    check(hr == S_OK, "create: eligible 2560x1600 BGRA8 PRIMARY succeeds");
    ResourceRecord* r = p.record();
    if (!r->backing) return;
    auto* eng = static_cast<FakeResource*>(r->h.engine);
    check(r->linear_row_pitch == 2560 * 4 && r->linear_size > 0,
          "create: linear_row_pitch=%u and linear_size preserved", r->linear_row_pitch);
    D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info{};
    g_core.pfnCheckExistingResourceAllocationInfo(H.hdev, p.hres(), &info);
    check(info.ResourceDataSize == r->linear_size && info.ResourceDataAlignment == 65536,
          "create: CheckExistingResourceAllocationInfo preserves linear size/alignment");
    D3DKMT_HANDLE owner_alloc = 0;
    void* owner_cookie = nullptr;
    check(destroy_owner_allocation(H.ctx, p.hheap(), p.hres(), &owner_alloc, &owner_cookie) == S_OK &&
              owner_alloc == r->backing->memory.allocation,
          "create: destroy_owner_allocation preserves linear primary allocation");
    check(r->shadow_primary != nullptr && r->h.engine != r->shadow_primary,
          "create: h.engine is OPTIMAL shadow distinct from shadow_primary");
    auto* lin = static_cast<FakeResource*>(r->shadow_primary);
    check(eng && eng->is_shadow_optimal && lin && lin->is_linear_primary,
          "create: h.engine is shadow_optimal and shadow_primary is linear_primary");
    H.destroy_primary(p);

    // 2. All tightened exclusion predicates MUST stay on the old path (0 new shadow committed creates).
    const uint32_t before_c2 = H.dev.committed2_calls.load();
    const uint32_t before_c3 = H.dev.committed3_calls.load();
    {
        // (a) Non-PRIMARY heap
        Harness::PrimaryAlloc nonp;
        check(H.create_primary(nonp, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav, D3D12DDI_HEAP_FLAG_NONE) == S_OK &&
                  nonp.record()->shadow_primary == nullptr,
              "excl: non-PRIMARY heap excluded");
        H.destroy_primary(nonp);

        // (b) MEMORY_POOL_L0
        Harness::PrimaryAlloc l0;
        const HRESULT l0_hr = H.create_primary(l0, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav,
                                               D3D12DDI_HEAP_FLAG_PRIMARY, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                                               D3D12DDI_TL_UNDEFINED, 1, 1, D3D12DDI_BARRIER_LAYOUT_COMMON, 0, nullptr,
                                               D3D12DDI_MEMORY_POOL_L0);
        check(l0_hr == S_OK && l0.record()->shadow_primary == nullptr, "excl: MEMORY_POOL_L0 excluded");
        if (l0_hr == S_OK) H.destroy_primary(l0);

        // (c) Protected resource session (hardware protected)
        Harness::PrimaryAlloc prot;
        {
            D3D12DDIARG_CREATEHEAP_0001 phd{};
            phd.ByteSize = UINT64_MAX;
            phd.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
            phd.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
            phd.CreationNodeMask = 1;
            phd.VisibleNodeMask = 1;
            phd.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(D3D12DDI_HEAP_FLAG_PRIMARY | D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES);
            D3D12DDIARG_CREATERESOURCE_0088 prd{};
            prd.ResourceType = D3D12DDI_RT_TEXTURE2D;
            prd.Width = 1280;
            prd.Height = 720;
            prd.DepthOrArraySize = 1;
            prd.MipLevels = 1;
            prd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            prd.SampleDesc = {1, 0};
            prd.Layout = D3D12DDI_TL_UNDEFINED;
            prd.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(rt_uav);
            int dummy_session = 1;
            const HRESULT prot_hr = g_core.pfnCreateHeapAndResource(
                H.hdev, &phd, prot.hheap(), D3D12DDI_HRTRESOURCE{&prot}, &prd, nullptr,
                D3D12DDI_HPROTECTEDRESOURCESESSION_0030{&dummy_session}, prot.hres());
            check(FAILED(prot_hr), "excl: protected resource session excluded (hr=0x%08lx)",
                  static_cast<unsigned long>(prot_hr));
        }

        // (d) COHERENT_SYSTEMWIDE heap flag
        Harness::PrimaryAlloc coh;
        const HRESULT coh_hr = H.create_primary(coh, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav,
                                                D3D12DDI_HEAP_FLAG_PRIMARY | D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE);
        check(FAILED(coh_hr) || coh.record()->shadow_primary == nullptr, "excl: COHERENT_SYSTEMWIDE excluded");
        if (SUCCEEDED(coh_hr)) H.destroy_primary(coh);

        // (e) ALLOW_CROSS_ADAPTER resource flag
        Harness::PrimaryAlloc sxa;
        const HRESULT sxa_hr = H.create_primary(sxa, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM,
                                                rt_uav | D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER);
        check(FAILED(sxa_hr) || sxa.record()->shadow_primary == nullptr, "excl: ALLOW_CROSS_ADAPTER excluded");
        if (SUCCEEDED(sxa_hr)) H.destroy_primary(sxa);

        // (f) ALLOW_SIMULTANEOUS_ACCESS resource flag
        Harness::PrimaryAlloc sim;
        const HRESULT sim_hr = H.create_primary(sim, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM,
                                                rt_uav | D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS);
        check(sim_hr == S_OK && sim.record()->shadow_primary == nullptr, "excl: ALLOW_SIMULTANEOUS_ACCESS excluded");
        if (sim_hr == S_OK) H.destroy_primary(sim);

        // (g) DENY_SHADER_RESOURCE (depth-stencil without SHADER_RESOURCE sets DENY_SHADER_RESOURCE)
        Harness::PrimaryAlloc dsr;
        const HRESULT dsr_hr = H.create_primary(dsr, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM,
                                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                                                    D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
        check(FAILED(dsr_hr) || dsr.record()->shadow_primary == nullptr, "excl: DENY_SHADER_RESOURCE excluded");
        if (SUCCEEDED(dsr_hr)) H.destroy_primary(dsr);

        // (h) Missing ALLOW_RENDER_TARGET
        Harness::PrimaryAlloc copy_only;
        check(H.create_primary(copy_only, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM,
                               D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE) == S_OK &&
                  copy_only.record()->shadow_primary == nullptr,
              "excl: missing ALLOW_RENDER_TARGET excluded");
        H.destroy_primary(copy_only);

        // (i) D3D12_TEXTURE_LAYOUT_ROW_MAJOR
        Harness::PrimaryAlloc rm;
        const HRESULT rm_hr = H.create_primary(rm, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav,
                                               D3D12DDI_HEAP_FLAG_PRIMARY, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                                               D3D12DDI_TL_ROW_MAJOR);
        check(FAILED(rm_hr) || rm.record()->shadow_primary == nullptr, "excl: TEXTURE_LAYOUT_ROW_MAJOR excluded");
        if (SUCCEEDED(rm_hr)) H.destroy_primary(rm);

        // (j) MSAA samples > 1
        Harness::PrimaryAlloc msaa;
        check(H.create_primary(msaa, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM,
                               D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
                               D3D12DDI_HEAP_FLAG_PRIMARY, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
                               D3D12DDI_TL_UNDEFINED, 1, 4) == S_OK &&
                  msaa.record()->shadow_primary == nullptr,
              "excl: MSAA excluded");
        H.destroy_primary(msaa);

        // (k) Mips > 1
        Harness::PrimaryAlloc mip;
        check(H.create_primary(mip, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav, D3D12DDI_HEAP_FLAG_PRIMARY,
                               D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, D3D12DDI_TL_UNDEFINED, 2, 1) == S_OK &&
                  mip.record()->shadow_primary == nullptr,
              "excl: mips > 1 excluded");
        H.destroy_primary(mip);

        // (l) Opened primary (pfnOpenHeapAndResource)
        Harness::PrimaryAlloc opened;
        const HRESULT op_hr = H.open_linear_primary(opened, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM, 0x50000001u);
        check(op_hr == S_OK && opened.record()->shadow_primary == nullptr &&
                  static_cast<FakeResource*>(opened.record()->h.engine)->is_linear_primary,
              "excl: opened primary (open_heap_and_resource) excluded");
        if (op_hr == S_OK) H.destroy_primary(opened);
    }
    check(H.dev.committed2_calls.load() == before_c2 && H.dev.committed3_calls.load() == before_c3,
          "excl: 0 shadow committed creates across all excluded shapes and opened primary");

    // 3. shadow-primary-off disables shadow primary cleanly
    check(set_shadow_primary(H.ctx, false) == S_OK && !H.ctx->shadow_primary_enabled, "excl: disable shadow-primary");
    Harness::PrimaryAlloc offp;
    check(H.create_primary(offp, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav) == S_OK,
          "excl: shadow-primary-off creates cleanly");
    check(offp.record()->shadow_primary == nullptr &&
              static_cast<FakeResource*>(offp.record()->h.engine)->is_linear_primary,
          "excl: shadow-primary-off uses linear primary directly");
    TempCmdList tl;
    tl.init(H.ctx);
    D3DKMT_HANDLE alloc = 0;
    bool work = true;
    check(present_allocation(H.ctx, tl.handle(), offp.hres(), false, false, &alloc, &work) == S_OK &&
              alloc == offp.record()->backing->memory.allocation && !work && tl.events.empty(),
          "excl: shadow-primary-off Flip is zero-copy (added_gpu_work=false, 0 commands)");
    tl.close();
    H.destroy_primary(offp);

    uint32_t live = 99;
    const HRESULT thr = H.teardown(&live);
    check(thr == S_OK && live == 0 && H.dev.live_resources.load() == 0 && H.dev.live_heaps.load() == 0 &&
              (H.shell.alloc_calls.load() + H.shell.adopt_calls.load()) == H.shell.free_calls.load(),
          "create: clean teardown (live=%u res=%u heaps=%u alloc=%u adopt=%u free=%u)", live,
          H.dev.live_resources.load(), H.dev.live_heaps.load(), H.shell.alloc_calls.load(),
          H.shell.adopt_calls.load(), H.shell.free_calls.load());
}

void test_oom_fallback_and_resize_under_oom() {
    Harness H;
    check(H.init(true), "oom: init harness");
    if (!H.ctx) return;

    const UINT rt_uav = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                        D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;

    // 1. Direct OOM on CreateCommittedResource2/3 -> S_OK fallback to linear primary, direct draw + zero-copy Flip
    H.dev.fail_committed_hr = E_OUTOFMEMORY;
    for (int iter = 0; iter < 3; ++iter) {
        Harness::PrimaryAlloc p;
        check(H.create_primary(p, 2560, 1600, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav) == S_OK,
              "oom (%d): CreateHeapAndResource returns S_OK on E_OUTOFMEMORY", iter);
        ResourceRecord* r = p.record();
        if (!r->backing) return;
        auto* eng = static_cast<FakeResource*>(r->h.engine);
        check(eng && eng->is_linear_primary && r->shadow_primary == nullptr,
              "oom (%d): falls back cleanly to linear primary", iter);
        if (!eng) {
            H.destroy_primary(p);
            continue;
        }
        // Simulate direct draw into linear primary (h.engine) and present_allocation.
        eng->pixel_value = 0xCAFE0000u + static_cast<uint32_t>(iter);
        TempCmdList tl;
        tl.init(H.ctx);
        D3DKMT_HANDLE alloc = 0;
        bool work = true;
        check(present_allocation(H.ctx, tl.handle(), p.hres(), false, false, &alloc, &work) == S_OK &&
                  alloc == r->backing->memory.allocation && !work && tl.events.empty() &&
                  eng->pixel_value == (0xCAFE0000u + static_cast<uint32_t>(iter)),
              "oom (%d): fallback Flip is zero-copy and preserves drawn linear pixels", iter);
        tl.close();
        H.destroy_primary(p);
    }

    // 2. ResizeBuffers under OOM: old shadow primary active and in-flight -> destroyed -> new larger backbuffer
    //    hits E_OUTOFMEMORY -> falls back to linear primary with S_OK, renders & presents cleanly, 0 leaks.
    H.dev.fail_committed_hr = S_OK;
    BC250_VKD3D_COMMAND_QUEUE_DESC qd{};
    qd.Size = sizeof(qd);
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    EngineQueue* eq = nullptr;
    check(create_engine_queue(H.ctx, &qd, nullptr, &eq) == S_OK && eq != nullptr, "oom-resize: create DIRECT queue");

    Harness::PrimaryAlloc old_sh;
    check(H.create_primary(old_sh, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav) == S_OK &&
              old_sh.record()->shadow_primary != nullptr,
          "oom-resize: initial 1280x720 shadow primary active");
    uint64_t iv = 0;
    check(flush_initializations(H.ctx, &iv) == S_OK, "oom-resize: flush init");

    // Record Present copy and submit while GPU is stalled.
    TempCmdList pres;
    pres.init(H.ctx);
    D3DKMT_HANDLE pa = 0;
    bool pw = false;
    check(present_allocation(H.ctx, pres.handle(), old_sh.hres(), false, false, &pa, &pw) == S_OK && pw,
          "oom-resize: record pre-resize Present copy");
    H.dev.set_all_queues_auto(false);
    pres.rec.recording = false;
    D3D12DDI_HCOMMANDLIST cl_arr[1] = {pres.handle()};
    check(execute_command_lists(eq, 1, cl_arr) == S_OK, "oom-resize: submit pending Present on stalled queue");
    pres.close();

    H.ctx->in_ddi_bound_ms = 5;
    const uint32_t free_before = H.shell.free_calls.load();
    H.destroy_primary(old_sh);
    check(H.dev.live_resources.load() == 2 && H.shell.free_calls.load() == free_before,
          "oom-resize: old shadow+linear retained behind pending Present fence");

    // Inject OOM for the resized larger backbuffer while old one retires.
    H.dev.set_all_queues_auto(true);
    H.dev.complete_all_queues();
    H.dev.fail_committed_hr = E_OUTOFMEMORY;

    Harness::PrimaryAlloc new_lin;
    check(H.create_primary(new_lin, 2560, 1600, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav) == S_OK &&
              new_lin.record()->shadow_primary == nullptr &&
              static_cast<FakeResource*>(new_lin.record()->h.engine)->is_linear_primary,
          "oom-resize: resized 2560x1600 falls back to linear primary with S_OK");
    check(H.dev.live_resources.load() == 1 && H.shell.free_calls.load() == free_before + 1,
          "oom-resize: old shadow+linear released cleanly after retirement (live_res=%u)", H.dev.live_resources.load());

    TempCmdList pres2;
    pres2.init(H.ctx);
    pa = 0;
    pw = true;
    check(present_allocation(H.ctx, pres2.handle(), new_lin.hres(), false, false, &pa, &pw) == S_OK &&
              pa == new_lin.record()->backing->memory.allocation && !pw && pres2.events.empty(),
          "oom-resize: resized linear fallback presents cleanly with added_gpu_work=false");
    pres2.close();
    H.destroy_primary(new_lin);

    check(destroy_engine_queue(eq) == QueueClose::Retired, "oom-resize: destroy queue == Retired");
    uint32_t live = 99;
    check(H.teardown(&live) == S_OK && live == 0 && H.dev.live_resources.load() == 0 && H.dev.live_heaps.load() == 0 &&
              H.shell.alloc_calls.load() == H.shell.free_calls.load(),
          "oom: clean teardown with 0 leaks");
}

void test_seven_usage_cases() {
    Harness H;
    check(H.init(true), "cases: init harness");
    if (!H.ctx) return;

    const DXGI_FORMAT castables[2] = {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB};
    const UINT rt_uav = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                        D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
    Harness::PrimaryAlloc p;
    check(H.create_primary(p, 2560, 1600, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav, D3D12DDI_HEAP_FLAG_PRIMARY,
                           D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, D3D12DDI_TL_UNDEFINED, 1, 1,
                           D3D12DDI_BARRIER_LAYOUT_COMMON, 2, castables) == S_OK,
          "cases: create castable BGRA8_UNORM/SRGB shadow primary");
    ResourceRecord* pr = p.record();
    if (!pr->backing || !pr->h.engine) return;
    ID3D12Resource* target_res = static_cast<ID3D12Resource*>(pr->h.engine);
    auto* shadow_fake = static_cast<FakeResource*>(target_res);
    ID3D12Resource* linear_res = pr->shadow_primary;
    check(linear_res != nullptr && target_res != linear_res && shadow_fake->is_shadow_optimal &&
              shadow_fake->castable.size() == 2 && shadow_fake->castable[0] == DXGI_FORMAT_B8G8R8A8_UNORM &&
              shadow_fake->castable[1] == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
          "case 3 (sRGB castable): CreateCommittedResource3 received exact castable format list on shadow");

    Harness::PrimaryAlloc aux;
    check(H.create_primary(aux, 2560, 1600, DXGI_FORMAT_B8G8R8A8_UNORM,
                           D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
                           D3D12DDI_HEAP_FLAG_NONE, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, D3D12DDI_TL_UNDEFINED,
                           1, 4) == S_OK,
          "cases: create auxiliary MSAA texture");
    ID3D12Resource* aux_res = static_cast<ID3D12Resource*>(aux.record()->h.engine);

    BC250_VKD3D_COMMAND_QUEUE_DESC qd{};
    qd.Size = sizeof(qd);
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    EngineQueue* eq = nullptr;
    check(create_engine_queue(H.ctx, &qd, nullptr, &eq) == S_OK && eq != nullptr, "case 6: create DIRECT queue");
    uint64_t init_val = 0;
    check(flush_initializations(H.ctx, &init_val) == S_OK && init_val > 0, "case 6: flush_initializations succeeds");
    bool saw_discard_target = false;
    bool saw_discard_linear = false;
    bool saw_barrier_rt_to_common = false;
    for (const auto& ev : H.dev.init_events) {
        if (ev.kind == CmdEvent::Discard && ev.dst == target_res) saw_discard_target = true;
        if (ev.kind == CmdEvent::Discard && ev.dst == linear_res) saw_discard_linear = true;
        if (ev.kind == CmdEvent::Barrier && ev.dst == target_res && ev.before == D3D12_RESOURCE_STATE_RENDER_TARGET &&
            ev.after == D3D12_RESOURCE_STATE_COMMON)
            saw_barrier_rt_to_common = true;
    }
    check(saw_discard_target && saw_discard_linear && saw_barrier_rt_to_common,
          "case 6 (init batch): discards shadow + linear_primary AND transitions shadow RT->COMMON");

    H.dev.view_events.clear();
    D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav{};
    uav.hDrvResource = p.hres();
    uav.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    uav.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
    g_core.pfnCreateUnorderedAccessView(H.hdev, &uav, {0x1000});

    D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 rtv{};
    rtv.hDrvResource = p.hres();
    rtv.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    rtv.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
    g_core.pfnCreateRenderTargetView(H.hdev, &rtv, {0x2000});

    D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv{};
    srv.hDrvResource = p.hres();
    srv.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    srv.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    g_core.pfnCreateShaderResourceView(H.hdev, &srv, {0x3000});

    check(H.dev.view_events.size() == 3 &&
              H.dev.view_events[0].kind == ViewEvent::Uav && H.dev.view_events[0].resource == target_res &&
              H.dev.view_events[1].kind == ViewEvent::Rtv && H.dev.view_events[1].resource == target_res &&
              H.dev.view_events[1].format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
              H.dev.view_events[2].kind == ViewEvent::Srv && H.dev.view_events[2].resource == target_res &&
              H.dev.view_events[2].format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
          "cases 2 & 3 (UAV/RTV/SRV): all views bind shadow resource with sRGB format");

    TempCmdList cmd;
    cmd.init(H.ctx);
    g_list.pfnResourceCopy(cmd.handle(), aux.hres(), p.hres());
    D3D12DDIARG_BUFFER_PLACEMENT dst_bp{};
    dst_bp.BaseAddress.UMD.hResource = aux.hres();
    D3D12DDIARG_PLACED_RESOURCE dst_loc{};
    dst_loc.Layout = D3D12DDI_RL_SELECT_SUBRESOURCE;
    D3D12DDIARG_BUFFER_PLACEMENT src_bp{};
    src_bp.BaseAddress.UMD.hResource = p.hres();
    D3D12DDIARG_PLACED_RESOURCE src_loc{};
    src_loc.Layout = D3D12DDI_RL_SELECT_SUBRESOURCE;
    g_list.pfnCopyTextureRegion(cmd.handle(), &dst_bp, dst_loc, 0, 0, 0, &src_bp, src_loc, nullptr);
    g_list.pfnResourceResolveSubresource(cmd.handle(), p.hres(), 0, aux.hres(), 0, DXGI_FORMAT_B8G8R8A8_UNORM);
    check(cmd.events.size() == 3 &&
              cmd.events[0].kind == CmdEvent::CopyRes && cmd.events[0].dst == aux_res && cmd.events[0].src == target_res &&
              cmd.events[1].kind == CmdEvent::CopyTex && cmd.events[1].dst == aux_res && cmd.events[1].src == target_res &&
              cmd.events[2].kind == CmdEvent::Resolve && cmd.events[2].dst == target_res && cmd.events[2].src == aux_res,
          "cases 1 & 4 (CopyResource, CopyTextureRegion, ResolveSubresource): all operate on shadow resource");

    cmd.events.clear();
    D3DKMT_HANDLE alloc = 0;
    bool added_work = false;
    check(present_allocation(H.ctx, cmd.handle(), p.hres(), false, false, &alloc, &added_work) == S_OK &&
              alloc == pr->backing->memory.allocation && added_work && cmd.events.size() == 5 &&
              cmd.events[0].kind == CmdEvent::Barrier && cmd.events[0].dst == target_res &&
              cmd.events[0].before == D3D12_RESOURCE_STATE_COMMON && cmd.events[0].after == D3D12_RESOURCE_STATE_COPY_SOURCE &&
              cmd.events[1].kind == CmdEvent::Barrier && cmd.events[1].dst == linear_res &&
              cmd.events[1].before == D3D12_RESOURCE_STATE_COMMON && cmd.events[1].after == D3D12_RESOURCE_STATE_COPY_DEST &&
              cmd.events[2].kind == CmdEvent::CopyRes && cmd.events[2].dst == linear_res && cmd.events[2].src == target_res &&
              cmd.events[3].kind == CmdEvent::Barrier && cmd.events[3].dst == target_res &&
              cmd.events[3].before == D3D12_RESOURCE_STATE_COPY_SOURCE && cmd.events[3].after == D3D12_RESOURCE_STATE_COMMON &&
              cmd.events[4].kind == CmdEvent::Barrier && cmd.events[4].dst == linear_res &&
              cmd.events[4].before == D3D12_RESOURCE_STATE_COPY_DEST && cmd.events[4].after == D3D12_RESOURCE_STATE_COMMON,
          "case 7a (Flip): records Barrier(2)->CopyResource(linear,shadow)->Barrier(2) and added_gpu_work=true");

    cmd.events.clear();
    alloc = 0;
    added_work = false;
    check(present_allocation(H.ctx, cmd.handle(), p.hres(), true, false, &alloc, &added_work) == S_OK &&
              alloc == pr->backing->memory.allocation && added_work && cmd.events.size() == 5 &&
              cmd.events[2].kind == CmdEvent::CopyRes && cmd.events[2].dst == linear_res &&
              cmd.events[2].src == target_res,
          "case 7b (RedirectedFlip Blt+!Flip+!dst): copies shadow->linear directly with added_gpu_work=true");

    cmd.events.clear();
    alloc = 99;
    added_work = true;
    check(present_allocation(H.ctx, cmd.handle(), p.hres(), true, true, &alloc, &added_work) == E_INVALIDARG &&
              alloc == 0 && !added_work && cmd.events.empty(),
          "case 7c (Destination Blt): declines direct so present_source_copy copies shadow on present_context");
    cmd.close();
    H.destroy_primary(aux);
    H.destroy_primary(p);

    check(destroy_engine_queue(eq) == QueueClose::Retired, "cases: destroy DIRECT queue == Retired");
    uint32_t live = 99;
    const HRESULT thr = H.teardown(&live);
    check(thr == S_OK && live == 0 && H.dev.live_resources.load() == 0 && H.dev.live_heaps.load() == 0 &&
              H.shell.alloc_calls.load() == H.shell.free_calls.load(),
          "cases: clean teardown (live=%u res=%u heaps=%u alloc=%u free=%u)", live, H.dev.live_resources.load(),
          H.dev.live_heaps.load(), H.shell.alloc_calls.load(), H.shell.free_calls.load());
}

void test_present_pixel_content_and_pending_present_resize() {
    Harness H;
    check(H.init(true), "pixel: init harness");
    if (!H.ctx) return;

    const HANDLE kQueueCtx = reinterpret_cast<HANDLE>(uintptr_t{0x10000011});
    const HANDLE kPresentCtx = reinterpret_cast<HANDLE>(uintptr_t{0x30000033});
    const UINT rt_uav = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                        D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;

    struct ChainCall {
        DeviceContext* ctx;
        D3D12DDI_HCOMMANDLIST list;
        D3D12DDI_HRESOURCE surface;
        bool windowed_blt;
        bool has_destination;
        HANDLE present_context;
        uint32_t present_copies;
        UINT64 copy_fence_cpu;
        std::vector<native12::PresentCopySlot*> touched_slots;
    };
    auto direct_cb = [](void* st, D3DKMT_HANDLE* alloc, bool* added_work) noexcept -> HRESULT {
        auto& c = *static_cast<ChainCall*>(st);
        return present_allocation(c.ctx, c.list, c.surface, c.windowed_blt, c.has_destination, alloc, added_work);
    };
    auto copy_cb = [](void* st, D3DKMT_HANDLE* alloc) noexcept -> HRESULT {
        auto& c = *static_cast<ChainCall*>(st);
        native12::PresentCopyPick pick{};
        pick.present_cpu = 1;
        pick.state = &c;
        pick.prepare = [](void* pst, native12::PresentCopySlot& slot) noexcept -> HRESULT {
            auto& cc = *static_cast<ChainCall*>(pst);
            slot.fence = 0x901;
            slot.fence_cpu = &cc.copy_fence_cpu;
            slot.issued = 1;
            slot.reader = 1;
            cc.touched_slots.push_back(&slot);
            return S_OK;
        };
        native12::PresentCopySlot* slot = nullptr;
        const HRESULT hr = present_copy_allocation(c.ctx, c.list, c.surface, pick, &slot, alloc);
        if (hr == S_OK) {
            c.present_context = reinterpret_cast<HANDLE>(uintptr_t{0x30000033});
            ++c.present_copies;
        }
        return hr;
    };

    auto run_present = [&](D3D12DDI_HRESOURCE hres, bool blt, bool flip, bool has_dst, UINT dirty_count,
                           const RECT* dirty_rects, D3D12DDI_PRESENT_0051& out_res,
                           D3D12DDI_PRESENT_CONTEXTS_0051& out_ctx, uint32_t& out_copies,
                           std::vector<native12::PresentCopySlot*>& touched) -> HRESULT {
        TempCmdList cmd;
        cmd.init(H.ctx);
        D3D12DDI_ARG_PRESENTSURFACE surf{hres, 0};
        D3D12DDIARG_PRESENT_0001 args{};
        args.phSurfacesToPresent = &surf;
        args.SurfacesToPresent = 1;
        args.Flags.Blt = blt ? 1u : 0u;
        args.Flags.Flip = flip ? 1u : 0u;
        args.hDstResource = has_dst ? hres : D3D12DDI_HRESOURCE{};
        args.DirtyRects = dirty_count;
        args.pDirtyRects = dirty_rects;
        D3D12DDI_PRESENT_0051 check_res{};
        D3D12DDI_PRESENT_CONTEXTS_0051 check_ctx{};
        HRESULT hr = native12::check_present(&args, &check_res, &check_ctx);
        if (hr != S_OK) {
            cmd.close();
            return hr;
        }
        ChainCall call{H.ctx,
                       cmd.handle(),
                       hres,
                       native12::present_copy_flags_admitted(args.Flags),
                       args.hDstResource.pDrvPrivate != nullptr,
                       nullptr,
                       0,
                       1,
                       {}};
        native12::PresentSources from{};
        from.context = kQueueCtx;
        if (has_dst) from.destination = 0x7777;
        unsigned stage = 0;
        hr = native12::present_source({&call, direct_cb, copy_cb}, from, stage, args.Flags);
        if (hr == S_OK) {
            if (call.present_context) from.context = call.present_context;
            hr = native12::fill_present(from, &out_res, &out_ctx, nullptr);
        }
        if (hr == S_OK) replay_cmd_events(cmd.events);
        out_copies = call.present_copies;
        for (auto* s : call.touched_slots) touched.push_back(s);
        cmd.close();
        return hr;
    };

    // Case 1-3: RedirectedFlip, DirectFlip, Destination Blt
    Harness::PrimaryAlloc p;
    check(H.create_primary(p, 2560, 1600, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav) == S_OK, "pixel: create 2560x1600");
    ResourceRecord* pr = p.record();
    auto* shadow = static_cast<FakeResource*>(pr->h.engine);
    auto* linear = static_cast<FakeResource*>(pr->shadow_primary);
    if (!pr->backing || !shadow || !linear) return;
    const D3DKMT_HANDLE lin_alloc = pr->backing->memory.allocation;
    std::vector<native12::PresentCopySlot*> touched;

    shadow->pixel_value = 0x11223344u;
    linear->pixel_value = 0x00000000u;
    D3D12DDI_PRESENT_0051 res{};
    D3D12DDI_PRESENT_CONTEXTS_0051 ctxs{};
    uint32_t copies = 99;
    HRESULT hr = run_present(p.hres(), true, false, false, 0, nullptr, res, ctxs, copies, touched);
    check(hr == S_OK && res.BroadcastSrcAllocation[0] == lin_alloc && ctxs.hContext == kQueueCtx &&
              res.AddedGpuWork == TRUE && copies == 0 && linear->pixel_value == 0x11223344u,
          "pixel case 1 (RedirectedFlip): alloc=0x%x copies=%u linear_px=0x%08x",
          static_cast<unsigned>(res.BroadcastSrcAllocation[0]), copies, linear->pixel_value);

    shadow->pixel_value = 0x22334455u;
    linear->pixel_value = 0x00000000u;
    res = {};
    ctxs = {};
    copies = 99;
    hr = run_present(p.hres(), false, true, false, 0, nullptr, res, ctxs, copies, touched);
    check(hr == S_OK && res.BroadcastSrcAllocation[0] == lin_alloc && ctxs.hContext == kQueueCtx &&
              res.AddedGpuWork == TRUE && copies == 0 && linear->pixel_value == 0x22334455u,
          "pixel case 2 (DirectFlip): alloc=0x%x copies=%u linear_px=0x%08x",
          static_cast<unsigned>(res.BroadcastSrcAllocation[0]), copies, linear->pixel_value);

    shadow->pixel_value = 0x33445566u;
    linear->pixel_value = 0x00000000u;
    res = {};
    ctxs = {};
    copies = 99;
    hr = run_present(p.hres(), true, false, true, 0, nullptr, res, ctxs, copies, touched);
    FakeResource* copy_surf = H.dev.alloc_to_resource[res.BroadcastSrcAllocation[0]];
    check(hr == S_OK && res.BroadcastSrcAllocation[0] != 0 && res.BroadcastSrcAllocation[0] != lin_alloc &&
              ctxs.hContext == kPresentCtx && res.AddedGpuWork == TRUE && copies == 1 && copy_surf != nullptr &&
              copy_surf->pixel_value == 0x33445566u,
          "pixel case 3 (Destination Blt): alloc=0x%x copies=%u copy_px=0x%08x",
          static_cast<unsigned>(res.BroadcastSrcAllocation[0]), copies, copy_surf ? copy_surf->pixel_value : 0u);

    for (auto* s : touched) {
        s->fence = 0;
        s->retained.store(false);
    }
    touched.clear();
    H.destroy_primary(p);

    // Case 4: Windowed 1280x720 Flip (DirtyRects=0 and DirtyRects=1)
    Harness::PrimaryAlloc winp;
    check(H.create_primary(winp, 1280, 720, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav) == S_OK,
          "pixel case 4: create 1280x720 windowed primary");
    auto* win_shadow = static_cast<FakeResource*>(winp.record()->h.engine);
    auto* win_linear = static_cast<FakeResource*>(winp.record()->shadow_primary);
    if (!winp.record()->backing || !win_shadow || !win_linear) return;
    const D3DKMT_HANDLE win_alloc = winp.record()->backing->memory.allocation;
    win_shadow->pixel_value = 0x44556677u;
    win_linear->pixel_value = 0x00000000u;
    res = {};
    ctxs = {};
    copies = 99;
    hr = run_present(winp.hres(), true, false, false, 0, nullptr, res, ctxs, copies, touched);
    check(hr == S_OK && res.BroadcastSrcAllocation[0] == win_alloc && ctxs.hContext == kQueueCtx &&
              res.AddedGpuWork == TRUE && copies == 0 && win_linear->pixel_value == 0x44556677u,
          "pixel case 4a (1280x720 windowed Flip DirtyRects=0)");

    const RECT dirty_rect{10, 10, 200, 200};
    win_shadow->pixel_value = 0x55667788u;
    win_linear->pixel_value = 0x00000000u;
    res = {};
    ctxs = {};
    copies = 99;
    hr = run_present(winp.hres(), true, false, false, 1, &dirty_rect, res, ctxs, copies, touched);
    check(hr == S_OK && res.BroadcastSrcAllocation[0] == win_alloc && ctxs.hContext == kQueueCtx &&
              res.AddedGpuWork == TRUE && copies == 0 && win_linear->pixel_value == 0x55667788u,
          "pixel case 4b (1280x720 windowed Flip DirtyRects=1)");
    H.destroy_primary(winp);

    // Case 5: Mid-flight ResizeBuffers (1280x720 -> 2560x1600 -> 1920x1080) while BOTH init batch AND
    // Present CopyResource are pending on the queue (GPU fence not yet retired!).
    BC250_VKD3D_COMMAND_QUEUE_DESC qd{};
    qd.Size = sizeof(qd);
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    EngineQueue* eq = nullptr;
    check(create_engine_queue(H.ctx, &qd, nullptr, &eq) == S_OK && eq != nullptr, "resize: create DIRECT queue");

    const uint32_t sizes[3][2] = {{1280, 720}, {2560, 1600}, {1920, 1080}};
    const uint32_t pixels[3] = {0x66778899u, 0xAABBCCDDu, 0x13572468u};
    for (int step = 0; step < 3; ++step) {
        Harness::PrimaryAlloc cur;
        check(H.create_primary(cur, sizes[step][0], sizes[step][1], DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav) == S_OK &&
                  cur.record()->shadow_primary != nullptr,
              "resize step %d: create %ux%u shadow primary", step, sizes[step][0], sizes[step][1]);
        auto* cur_sh = static_cast<FakeResource*>(cur.record()->h.engine);
        auto* cur_lin = static_cast<FakeResource*>(cur.record()->shadow_primary);
        if (!cur.record()->backing || !cur_sh || !cur_lin) break;
        cur_sh->pixel_value = pixels[step];
        cur_lin->pixel_value = 0;

        // Stall GPU BEFORE flushing init & submitting Present so BOTH init and Present CopyResource are in-flight.
        H.dev.set_all_queues_auto(false);
        uint64_t iv = 0;
        check(flush_initializations(H.ctx, &iv) == S_OK, "resize step %d: flush init (pending)", step);

        TempCmdList pres_cl;
        pres_cl.init(H.ctx);
        D3DKMT_HANDLE pa = 0;
        bool pw = false;
        check(present_allocation(H.ctx, pres_cl.handle(), cur.hres(), true, false, &pa, &pw) == S_OK &&
                  pa == cur.record()->backing->memory.allocation && pw && pres_cl.events.size() == 5,
              "resize step %d: record pending Present CopyResource", step);
        pres_cl.rec.recording = false;
        D3D12DDI_HCOMMANDLIST cl_arr[1] = {pres_cl.handle()};
        check(execute_command_lists(eq, 1, cl_arr) == S_OK, "resize step %d: submit pending Present", step);

        // Destroy while Present fence is STILL pending (ResizeBuffers before GPU finishes Present!).
        H.ctx->in_ddi_bound_ms = 5;
        const uint32_t free_before = H.shell.free_calls.load();
        H.destroy_primary(cur);
        check(H.dev.live_resources.load() == 2 && H.shell.free_calls.load() == free_before,
              "resize step %d: BOTH shadow & linear retained while Present fence pending (live_res=%u)",
              step, H.dev.live_resources.load());

        // Now GPU executes the pending Present copy and retires its fence.
        replay_cmd_events(pres_cl.events);
        check(cur_lin->pixel_value == pixels[step],
              "resize step %d: retained linear primary receives shadow pixels 0x%08x while still alive",
              step, cur_lin->pixel_value);
        pres_cl.close();

        H.dev.set_all_queues_auto(true);
        H.dev.complete_all_queues();
        // Trigger retirement on next resource operation (or retire_at_resource).
        H.ctx->retire_at_resource();
        check(H.dev.live_resources.load() == 0 && H.shell.free_calls.load() == free_before + 1,
              "resize step %d: BOTH shadow & linear released after Present fence retired (live_res=%u)",
              step, H.dev.live_resources.load());
    }

    check(destroy_engine_queue(eq) == QueueClose::Retired, "pixel: destroy queue == Retired");
    uint32_t live = 99;
    const HRESULT thr = H.teardown(&live);
    check(thr == S_OK && live == 0 && H.dev.live_resources.load() == 0 && H.dev.live_heaps.load() == 0 &&
              H.shell.alloc_calls.load() == H.shell.free_calls.load(),
          "pixel: clean teardown (live=%u res=%u heaps=%u alloc=%u free=%u)", live, H.dev.live_resources.load(),
          H.dev.live_heaps.load(), H.shell.alloc_calls.load(), H.shell.free_calls.load());
}

void test_device_loss() {
    const UINT rt_uav = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                        D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;

    // 1. DXGI_ERROR_DEVICE_REMOVED during shadow creation -> falls back cleanly to linear primary, 0 leaks.
    {
        Harness H;
        check(H.init(true), "devloss-create: init harness");
        if (!H.ctx) return;
        H.dev.fail_committed_hr = DXGI_ERROR_DEVICE_REMOVED;
        Harness::PrimaryAlloc p;
        check(H.create_primary(p, 1920, 1080, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav) == S_OK &&
                  p.record()->shadow_primary == nullptr &&
                  static_cast<FakeResource*>(p.record()->h.engine)->is_linear_primary,
              "devloss-create: DXGI_ERROR_DEVICE_REMOVED falls back cleanly to linear primary");
        H.destroy_primary(p);
        uint32_t live = 99;
        check(H.teardown(&live) == S_OK && live == 0 && H.dev.live_resources.load() == 0 &&
                  H.dev.live_heaps.load() == 0 && H.shell.alloc_calls.load() == H.shell.free_calls.load(),
              "devloss-create: clean teardown with 0 leaks");
    }

    // 2. Mid-flight device loss (GPU TDR: fence returns UINT64_MAX / kFenceRemoved, device_lost() == TRUE)
    //    while a shadow primary has pending init + Present work -> clean teardown with 0 UAF, 0 hang, 0 leaks.
    {
        Harness H;
        check(H.init(true), "devloss-flight: init harness");
        if (!H.ctx) return;
        BC250_VKD3D_COMMAND_QUEUE_DESC qd{};
        qd.Size = sizeof(qd);
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        EngineQueue* eq = nullptr;
        check(create_engine_queue(H.ctx, &qd, nullptr, &eq) == S_OK && eq != nullptr, "devloss-flight: create queue");

        Harness::PrimaryAlloc p;
        check(H.create_primary(p, 2560, 1600, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav) == S_OK &&
                  p.record()->shadow_primary != nullptr,
              "devloss-flight: create shadow primary");

        // Stall queue so init + Present remain pending when device loss hits.
        H.dev.set_all_queues_auto(false);
        uint64_t iv = 0;
        check(flush_initializations(H.ctx, &iv) == S_OK, "devloss-flight: flush init");

        TempCmdList pres;
        pres.init(H.ctx);
        D3DKMT_HANDLE pa = 0;
        bool pw = false;
        check(present_allocation(H.ctx, pres.handle(), p.hres(), false, false, &pa, &pw) == S_OK && pw,
              "devloss-flight: record Present copy");
        pres.rec.recording = false;
        D3D12DDI_HCOMMANDLIST cl_arr[1] = {pres.handle()};
        check(execute_command_lists(eq, 1, cl_arr) == S_OK, "devloss-flight: submit pending Present");
        pres.close();

        // Simulate device removal (fence reads UINT64_MAX, shell reports device_lost == TRUE).
        H.shell.device_lost.store(true);
        H.dev.trigger_device_removed();

        // Further submit on removed device returns an error without hanging or crashing.
        TempCmdList post;
        post.init(H.ctx);
        post.rec.recording = false;
        D3D12DDI_HCOMMANDLIST cl_post[1] = {post.handle()};
        (void)execute_command_lists(eq, 1, cl_post);
        post.close();

        // Destroy shadow primary, queue, and device context cleanly under mid-flight device loss.
        // Engine-ddi's safety contract deliberately pins in-flight resources as stuck (never freeing
        // VRAM while a lost fence could still be read by the GPU) and reports S_FALSE without hanging.
        H.ctx->in_ddi_bound_ms = 5;
        H.destroy_primary(p);
        const QueueClose qc = destroy_engine_queue(eq);
        check(qc == QueueClose::NotRetired,
              "devloss-flight: destroy_engine_queue reports NotRetired without hanging (close=%u)",
              static_cast<unsigned>(qc));
        uint32_t live = 0;
        const HRESULT thr = H.teardown(&live);
        check(thr == S_FALSE && live > 0 && H.dev.live_resources.load() == 2 && H.dev.live_heaps.load() == 1 &&
                  H.shell.free_calls.load() == 0,
              "devloss-flight: teardown keeps BOTH shadow+linear pinned safely on lost fence (hr=0x%08lx live=%u res=%u heaps=%u free=%u)",
              static_cast<unsigned long>(thr), live, H.dev.live_resources.load(), H.dev.live_heaps.load(),
              H.shell.free_calls.load());
    }

    // 3. Post-retirement device loss (Present already completed on GPU, then device removed before destroy) ->
    //    tears down with S_OK and 0 leaks.
    {
        Harness H;
        check(H.init(true), "devloss-idle: init harness");
        if (!H.ctx) return;
        BC250_VKD3D_COMMAND_QUEUE_DESC qd{};
        qd.Size = sizeof(qd);
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        EngineQueue* eq = nullptr;
        check(create_engine_queue(H.ctx, &qd, nullptr, &eq) == S_OK && eq != nullptr, "devloss-idle: create queue");
        Harness::PrimaryAlloc p;
        check(H.create_primary(p, 1920, 1080, DXGI_FORMAT_B8G8R8A8_UNORM, rt_uav) == S_OK &&
                  p.record()->shadow_primary != nullptr,
              "devloss-idle: create shadow primary");
        uint64_t iv = 0;
        check(flush_initializations(H.ctx, &iv) == S_OK, "devloss-idle: flush init");
        TempCmdList pres;
        pres.init(H.ctx);
        D3DKMT_HANDLE pa = 0;
        bool pw = false;
        check(present_allocation(H.ctx, pres.handle(), p.hres(), false, false, &pa, &pw) == S_OK && pw,
              "devloss-idle: record Present copy");
        pres.rec.recording = false;
        D3D12DDI_HCOMMANDLIST cl_arr[1] = {pres.handle()};
        check(execute_command_lists(eq, 1, cl_arr) == S_OK, "devloss-idle: submit completed Present");
        pres.close();

        // Mark device lost after prior work completed, destroy primary while fences still report completed.
        H.shell.device_lost.store(true);
        H.destroy_primary(p);
        check(destroy_engine_queue(eq) == QueueClose::Retired, "devloss-idle: destroy queue == Retired");
        uint32_t live = 99;
        check(H.teardown(&live) == S_OK && live == 0 && H.dev.live_resources.load() == 0 &&
                  H.dev.live_heaps.load() == 0 && H.shell.alloc_calls.load() == H.shell.free_calls.load(),
              "devloss-idle: clean teardown with 0 leaks (live=%u res=%u heaps=%u)", live,
              H.dev.live_resources.load(), H.dev.live_heaps.load());
    }
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    test_chip_capability_gate();
    test_creation_and_all_exclusions();
    test_oom_fallback_and_resize_under_oom();
    test_seven_usage_cases();
    test_present_pixel_content_and_pending_present_resize();
    test_device_loss();
    std::printf("%s  shadow-primary-test (%d failures)\n", g_failures ? "FAILED" : "PASSED", g_failures);
    return g_failures ? 1 : 0;
}
