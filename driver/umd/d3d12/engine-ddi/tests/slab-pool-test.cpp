// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Wave 9B: PrivateCommittedSlabPool host unit tests, linked against native engine-ddi.lib (no GPU required).
// Covers:
//   1. set_slab_pool_policy validation, bounds, and idempotent off.
//   2. slab_pool_eligible positive and negative admission rules (textures, RTAS buffers, non-RTAS buffers,
//      shareable/linear/engine_layout/xa/SIMULTANEOUS_ACCESS/CROSS_ADAPTER/PRIMARY/COHERENT/L0/CPU-visible/
//      non-IMPLICIT/oversize/over-aligned).
//   3. slab_freelist_alloc / slab_freelist_free: best-fit clean-before-dirty selection, alignment padding preservation,
//      left/right/both coalescing, conservative dirty propagation, overlap rejection, full capacity recovery.
//   4. End-to-end committed create/destroy on 16 MiB 2 MiB-aligned slabs:
//      - multiple textures share one kernel allocation (16 MiB, 2 MiB align);
//      - clean first-use suballocations enqueue zero GPU copies;
//      - split destroy orders (both together, resource-then-heap, heap-then-resource) wait for two-phase GPU
//        retirement before releasing the subrange back to the slab;
//      - dirty reuse lazily creates the 2 MiB zero buffer and queues CopyBufferRegion + ALIASING barrier on
//        DIRECT, COMPUTE-only, and COPY-only queues (plus DiscardResource for RT/DS);
//      - transactional MakeResident / Evict: 0->1 kernel MakeResident, 1->2 elision with pending-fence inheritance,
//        E_OUTOFMEMORY rollback, 2->1 Evict elision protecting siblings, 1->0 kernel Evict, and destroy-without-Evict
//        decrementing resident_children cleanly;
//      - OfferResources (object_offer_allocation) returns S_FALSE for slab children and S_OK for dedicated;
//      - D91 object_debug_allocation_info returns exact {allocation, offset, size} and VA subrange for both Heap
//        and Resource;
//      - CreatePlacedResource and UpdateTileMappings refuse slab-suballocated committed heaps/resources;
//      - fallback to dedicated allocation when 16 MiB slab allocate_memory returns E_OUTOFMEMORY;
//      - destroy_device_context drains cached empty slabs and zero buffer cleanly to live_objects == 0;
//      - 4-thread concurrent stress over shared slabs (create/MakeResident/Evict/destroy) with zero leaks or races.
#include "slab-pool.h"
#include "replay.h"
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <thread>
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

// ---- Minimal COM fakes for Device/Heap/Resource/Fence/Queue/Allocator/CommandList -------------------------------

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
    std::atomic<uint32_t>* live_counter = nullptr;
    FakeHeap(const D3D12_HEAP_DESC& d, std::atomic<uint32_t>* counter) : desc(d), live_counter(counter) {
        if (live_counter) live_counter->fetch_add(1);
    }
    ~FakeHeap() {
        if (live_counter) live_counter->fetch_sub(1);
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
    ID3D12Heap* heap = nullptr;
    UINT64 offset = 0;
    std::atomic<uint32_t>* live_counter = nullptr;
    FakeResource(const D3D12_RESOURCE_DESC& d, ID3D12Heap* h, UINT64 off, std::atomic<uint32_t>* counter)
        : desc(d), heap(h), offset(off), live_counter(counter) {
        if (live_counter) live_counter->fetch_add(1);
    }
    ~FakeResource() {
        if (live_counter) live_counter->fetch_sub(1);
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
    HRESULT STDMETHODCALLTYPE Map(UINT, const D3D12_RANGE*, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE Unmap(UINT, const D3D12_RANGE*) override {}
    D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { return desc; }
    D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override { return 0x100000000ull + offset; }
    HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT, UINT) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D12_BOX*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS*) override { return E_NOTIMPL; }
};

struct RecordedCmds {
    std::atomic<uint32_t> copy_buffer_regions{0};
    std::atomic<uint32_t> alias_barriers{0};
    std::atomic<uint32_t> transition_barriers{0};
    std::atomic<uint32_t> discards{0};
    std::atomic<uint64_t> last_copy_dst_offset{0};
    std::atomic<uint64_t> last_copy_bytes{0};
    std::atomic<D3D12_COMMAND_LIST_TYPE> last_list_type{D3D12_COMMAND_LIST_TYPE_DIRECT};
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
    RecordedCmds* log;
    FakeCmdList(D3D12_COMMAND_LIST_TYPE t, RecordedCmds* l) : type(t), log(l) {}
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
    void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource*, UINT64 dst_off, ID3D12Resource*, UINT64, UINT64 bytes) override {
        if (log) {
            log->copy_buffer_regions.fetch_add(1);
            log->last_copy_dst_offset.store(dst_off);
            log->last_copy_bytes.store(bytes);
            log->last_list_type.store(type);
        }
    }
    void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT,
                                             const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*) override {}
    void STDMETHODCALLTYPE CopyResource(ID3D12Resource*, ID3D12Resource*) override {}
    void STDMETHODCALLTYPE CopyTiles(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
                                     const D3D12_TILE_REGION_SIZE*, ID3D12Resource*, UINT64, D3D12_TILE_COPY_FLAGS) override {}
    void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource*, UINT, ID3D12Resource*, UINT, DXGI_FORMAT) override {}
    void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY) override {}
    void STDMETHODCALLTYPE RSSetViewports(UINT, const D3D12_VIEWPORT*) override {}
    void STDMETHODCALLTYPE RSSetScissorRects(UINT, const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT[4]) override {}
    void STDMETHODCALLTYPE OMSetStencilRef(UINT) override {}
    void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState*) override {}
    void STDMETHODCALLTYPE ResourceBarrier(UINT count, const D3D12_RESOURCE_BARRIER* barriers) override {
        if (!log || !barriers) return;
        for (UINT i = 0; i < count; ++i) {
            if (barriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) log->alias_barriers.fetch_add(1);
            if (barriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) log->transition_barriers.fetch_add(1);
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
    void STDMETHODCALLTYPE DiscardResource(ID3D12Resource*, const D3D12_DISCARD_REGION*) override {
        if (log) log->discards.fetch_add(1);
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
        if (auto_complete && fence) fence->Signal(value);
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
    RecordedCmds cmd_log{};
    uint64_t next_size = 65536;
    uint64_t next_align = 65536;
    uint32_t alloc_info_calls = 0;
    uint32_t alloc_info2_calls = 0;
    uint64_t override_size_after_first = 0;
    D3D12_RESOURCE_STATES last_buffer_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_MIP_REGION last_sf_region{};
    static bool is_sf_format(DXGI_FORMAT fmt) noexcept {
        return fmt == DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE ||
               fmt == DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE;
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
    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID, void** out) override {
        *out = new FakeAllocator();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator*,
                                                ID3D12PipelineState*, REFIID, void** out) override {
        *out = new FakeCmdList(type, &cmd_log);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE, void*, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override { return 32; }
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT, const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE CopyDescriptors(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT,
                                           const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                 D3D12_DESCRIPTOR_HEAP_TYPE) override {}
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT, UINT, const D3D12_RESOURCE_DESC* descs) override {
        if (!descs) return {UINT64_MAX, 0};
        if (is_sf_format(descs[0].Format)) return {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
        if (descs[0].Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
            const uint64_t sz = (descs[0].Width + 65535ull) & ~65535ull;
            return {sz, 65536};
        }
        const uint64_t a = descs[0].Alignment ? descs[0].Alignment : next_align;
        const uint32_t call = ++alloc_info_calls;
        const uint64_t sz = (override_size_after_first && call > 1) ? override_size_after_first : next_size;
        return {sz, a};
    }
    D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE) override { return {}; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                      const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                      const D3D12_CLEAR_VALUE*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC* d, REFIID, void** out) override {
        *out = new FakeHeap(*d, &live_heaps);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap* h, UINT64 off, const D3D12_RESOURCE_DESC* d,
                                                   D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID,
                                                   void** out) override {
        *out = new FakeResource(*d, h, off, &live_resources);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC* d, D3D12_RESOURCE_STATES,
                                                     const D3D12_CLEAR_VALUE*, REFIID, void** out) override {
        *out = new FakeResource(*d, nullptr, 0, &live_resources);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64, D3D12_FENCE_FLAGS, REFIID, void** out) override {
        *out = new FakeFence();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return S_OK; }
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
    void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT* total_tiles, D3D12_PACKED_MIP_INFO* packed,
                                             D3D12_TILE_SHAPE* shape, UINT* num_sub, UINT,
                                             D3D12_SUBRESOURCE_TILING* sub) override {
        if (total_tiles) *total_tiles = 0;
        if (packed) *packed = {};
        if (shape) *shape = {};
        if (sub && num_sub && *num_sub) std::memset(sub, 0, sizeof(*sub) * (*num_sub));
        if (num_sub) *num_sub = 0;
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
    HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT, D3D12_COMMAND_LIST_TYPE, D3D12_COMMAND_LIST_FLAGS, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession(const D3D12_PROTECTED_RESOURCE_SESSION_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource1(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateHeap1(const D3D12_HEAP_DESC*, ID3D12ProtectedResourceSession*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateReservedResource1(const D3D12_RESOURCE_DESC* d, D3D12_RESOURCE_STATES,
                                                      const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                      REFIID, void** out) override {
        *out = new FakeResource(*d, nullptr, 0, &live_resources);
        return S_OK;
    }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo1(UINT, UINT n, const D3D12_RESOURCE_DESC*,
                                                                                D3D12_RESOURCE_ALLOCATION_INFO1* info1) override {
        if (info1 && n) std::memset(info1, 0, sizeof(*info1) * n);
        return {};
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
        ++alloc_info2_calls;
        const D3D12_RESOURCE_DESC1& d = descs[0];
        const bool has_sf_region =
            d.SamplerFeedbackMipRegion.Width != 0 || d.SamplerFeedbackMipRegion.Height != 0 ||
            d.SamplerFeedbackMipRegion.Depth != 0;
        if (is_sf_format(d.Format)) {
            if (d.SamplerFeedbackMipRegion.Width >= 4 && d.SamplerFeedbackMipRegion.Height >= 4 &&
                d.SamplerFeedbackMipRegion.Depth <= 1) {
                return {65536, 65536};
            }
            return {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
        }
        if (has_sf_region) return {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
        if (d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
            const uint64_t sz = (d.Width + 65535ull) & ~65535ull;
            return {sz, 65536};
        }
        const uint64_t a = d.Alignment ? d.Alignment : next_align;
        const uint32_t call = ++alloc_info_calls;
        const uint64_t sz = (override_size_after_first && call > 1) ? override_size_after_first : next_size;
        return {sz, a};
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource2(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       REFIID, void**) override { return E_NOTIMPL; }
    HRESULT validate_placed_desc1(const D3D12_RESOURCE_DESC1* d) noexcept {
        if (!d) return E_INVALIDARG;
        last_sf_region = d->SamplerFeedbackMipRegion;
        const bool has_sf_region =
            d->SamplerFeedbackMipRegion.Width != 0 || d->SamplerFeedbackMipRegion.Height != 0 ||
            d->SamplerFeedbackMipRegion.Depth != 0;
        if (is_sf_format(d->Format)) {
            if (d->SamplerFeedbackMipRegion.Width < 4 || d->SamplerFeedbackMipRegion.Height < 4 ||
                d->SamplerFeedbackMipRegion.Depth > 1)
                return E_INVALIDARG;
        } else if (has_sf_region) {
            return E_INVALIDARG;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource1(ID3D12Heap* h, UINT64 off, const D3D12_RESOURCE_DESC1* d,
                                                    D3D12_RESOURCE_STATES st, const D3D12_CLEAR_VALUE*, REFIID,
                                                    void** out) override {
        if (!d || !out) return E_INVALIDARG;
        const HRESULT vhr = validate_placed_desc1(d);
        if (FAILED(vhr)) return vhr;
        if (d->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) last_buffer_state = st;
        D3D12_RESOURCE_DESC d0{d->Dimension, d->Alignment, d->Width, d->Height, d->DepthOrArraySize, d->MipLevels,
                               d->Format, d->SampleDesc, d->Layout, d->Flags};
        *out = new FakeResource(d0, h, off, &live_resources);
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
    HRESULT STDMETHODCALLTYPE CreateCommittedResource3(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC1*, D3D12_BARRIER_LAYOUT,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       UINT32, const DXGI_FORMAT*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource2(ID3D12Heap* h, UINT64 off, const D3D12_RESOURCE_DESC1* d,
                                                    D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, UINT32,
                                                    const DXGI_FORMAT*, REFIID, void** out) override {
        if (!d || !out) return E_INVALIDARG;
        const HRESULT vhr = validate_placed_desc1(d);
        if (FAILED(vhr)) return vhr;
        D3D12_RESOURCE_DESC d0{d->Dimension, d->Alignment, d->Width, d->Height, d->DepthOrArraySize, d->MipLevels,
                               d->Format, d->SampleDesc, d->Layout, d->Flags};
        *out = new FakeResource(d0, h, off, &live_resources);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource2(const D3D12_RESOURCE_DESC* d, D3D12_BARRIER_LAYOUT,
                                                      const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                      UINT32, const DXGI_FORMAT*, REFIID, void** out) override {
        *out = new FakeResource(*d, nullptr, 0, &live_resources);
        return S_OK;
    }
};

struct ShellStub {
    std::atomic<uint32_t> alloc_calls{0};
    std::atomic<uint32_t> free_calls{0};
    std::atomic<uint32_t> evict_slab_calls{0};
    std::atomic<D3DKMT_HANDLE> last_evict_slab_alloc{0};
    std::atomic<uint32_t> errors{0};
    std::atomic<uint64_t> last_alloc_bytes{0};
    std::atomic<uint64_t> last_alloc_align{0};
    std::atomic<uint32_t> next_handle{0x100};
    std::atomic<uint64_t> next_va{0x100000000ull};
    std::atomic<uint64_t> fail_alloc_ge_bytes{0};
};

HRESULT APIENTRY stub_evict_slab(void* cookie, D3DKMT_HANDLE allocation, uint32_t count) {
    auto* s = static_cast<ShellStub*>(cookie);
    if (!s || !allocation || !count) return E_INVALIDARG;
    s->evict_slab_calls.fetch_add(count);
    s->last_evict_slab_alloc.store(allocation);
    return S_OK;
}

HRESULT APIENTRY stub_allocate(void* shell, const MemoryRequest* req, ImportedMemory* out) {
    auto* s = static_cast<ShellStub*>(shell);
    const uint64_t fail_ge = s->fail_alloc_ge_bytes.load();
    if (fail_ge && req->byte_size >= fail_ge) return E_OUTOFMEMORY;
    s->alloc_calls.fetch_add(1);
    s->last_alloc_bytes.store(req->byte_size);
    s->last_alloc_align.store(req->alignment);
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
    out->reserved = 0;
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
BOOL APIENTRY stub_device_lost(void*) { return FALSE; }
HRESULT APIENTRY stub_bind_table(void*, D3D12DDI_HRTCOMMANDLIST, uint32_t) { return S_OK; }

HRESULT APIENTRY stub_create_heap_from_mem(void* dev, const BC250_VKD3D_IMPORTED_MEMORY*,
                                           const D3D12_HEAP_DESC* desc, REFIID, void** out) {
    return static_cast<ID3D12Device*>(dev)->CreateHeap(desc, __uuidof(ID3D12Heap), out);
}
HRESULT APIENTRY stub_map_heap(void*, void**) { return E_NOTIMPL; }
HRESULT APIENTRY stub_unmap_heap(void*) { return E_NOTIMPL; }
HRESULT APIENTRY stub_query_linear(void*, const D3D12_RESOURCE_DESC1*, BC250_VKD3D_LINEAR_IMAGE_INFO*) {
    return E_NOTIMPL;
}
HRESULT APIENTRY stub_create_linear(void*, void*, UINT64, const D3D12_RESOURCE_DESC1*, UINT32,
                                    const D3D12_CLEAR_VALUE*, REFIID, void**, BC250_VKD3D_LINEAR_IMAGE_INFO*) {
    return E_NOTIMPL;
}
HRESULT APIENTRY stub_query_surface(void*, const D3D12_RESOURCE_DESC1*, BC250_VKD3D_IMAGE_SURFACE*) {
    return E_NOTIMPL;
}
HRESULT APIENTRY stub_create_queue(void*, const BC250_VKD3D_COMMAND_QUEUE_DESC*, void*, REFIID, void** out) {
    *out = new FakeQueue();
    return S_OK;
}

DeviceContext* g_active_ctx = nullptr;
DeviceContext* APIENTRY test_resolve(D3D12DDI_HDEVICE h) {
    return h.pDrvPrivate ? static_cast<DeviceContext*>(h.pDrvPrivate) : g_active_ctx;
}

D3D12DDI_DEVICE_FUNCS_CORE_0088 g_core{};
bool g_tables_filled = false;

struct TestEnv {
    FakeDevice dev;
    ShellStub shell;
    BC250_VKD3D_ENGINE_FUNCS funcs{};
    DeviceContext* ctx = nullptr;

    void init(uint64_t slab_bytes = uint64_t{16} << 20, uint64_t max_item = uint64_t{2} << 20,
              uint32_t max_cached_empty = 1, bool two_phase = true) {
        funcs.Size = sizeof(funcs);
        funcs.AbiVersion = (1u << 16) | 12u;
        funcs.CreateCommandQueue = stub_create_queue;
        funcs.MapHeap = stub_map_heap;
        funcs.UnmapHeap = stub_unmap_heap;
        funcs.CreateHeapFromMemory = stub_create_heap_from_mem;
        funcs.QueryLinearImage = stub_query_linear;
        funcs.CreateLinearPlacedResource = stub_create_linear;
        funcs.QueryImageSurface = stub_query_surface;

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
        ci.hooks = {sizeof(ShellHooks), &shell, stub_device_error, stub_list_error, stub_device_lost,
                    stub_bind_table, stub_allocate, stub_free, nullptr};
        const HRESULT hr = create_device_context(&ci, &ctx);
        check(hr == S_OK && ctx != nullptr, "create_device_context S_OK");
        if (!g_tables_filled) {
            FillInfo fi{sizeof(FillInfo), test_resolve};
            const HRESULT fhr = fill_device_core(&g_core, sizeof(g_core), &fi);
            check(fhr == S_OK, "fill_device_core S_OK");
            g_tables_filled = true;
        }
        g_active_ctx = ctx;

        ReleasePolicy rp{sizeof(ReleasePolicy), two_phase ? 1u : 0u};
        check(set_release_policy(ctx, &rp) == S_OK, "set_release_policy");

        SlabPoolPolicy sp{sizeof(SlabPoolPolicy), 1, slab_bytes, max_item, max_cached_empty, 0,
                          &shell, stub_evict_slab};
        check(set_slab_pool_policy(ctx, &sp) == S_OK, "set_slab_pool_policy");
    }

    HRESULT create_tex(HeapRecord* h_mem, ResourceRecord* r_mem, DXGI_FORMAT fmt = DXGI_FORMAT_BC7_UNORM,
                       UINT mips = 4, UINT res_flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
                       UINT heap_extra_flags = 0, uint64_t byte_size = 65536, uint64_t align = 65536) {
        dev.next_size = byte_size;
        dev.next_align = align;
        D3D12DDIARG_CREATEHEAP_0001 hd{};
        hd.ByteSize = byte_size;
        hd.Alignment = align == 65536 ? 0 : align;
        hd.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
        hd.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
        const bool is_rt_ds = (res_flags & (D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                                            D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) != 0;
        UINT flags = is_rt_ds ? D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES : D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
#if defined(D3D12DDI_BUILD_VERSION_0119)
        flags |= D3D12DDI_HEAP_FLAG_0115_IMPLICIT;
#endif
        flags |= heap_extra_flags;
        hd.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(flags);
        hd.CreationNodeMask = 1;
        hd.VisibleNodeMask = 1;

        D3D12DDIARG_CREATERESOURCE_0088 rd{};
        rd.ResourceType = D3D12DDI_RT_TEXTURE2D;
        rd.Width = 256;
        rd.Height = 256;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = static_cast<UINT16>(mips);
        rd.Format = fmt;
        rd.SampleDesc = {1, 0};
        rd.Layout = D3D12DDI_TL_UNDEFINED;
        rd.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(res_flags);
        rd.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_COMMON;

        return g_core.pfnCreateHeapAndResource({ctx}, &hd, {h_mem}, {r_mem}, &rd, nullptr, {nullptr}, {r_mem});
    }
};

}  // namespace

#include <cstdlib>
#include <new>
#include <random>

// Heap allocations of this program. The residency cases count the blocks that one MakeResident or Evict takes, and
// make one of them fail: a failure in the middle of a transaction must leave every residency count as it was.
namespace alloc_probe {
std::atomic<bool> counting{false};
std::atomic<unsigned long long> news{0};
std::atomic<long> fail_after{-1};          // not negative: the allocation after this many more throws, once
}
_Ret_notnull_ _Post_writable_byte_size_(size) void* operator new(std::size_t size) {
    if (alloc_probe::counting.load(std::memory_order_relaxed)) alloc_probe::news.fetch_add(1);
    const long left = alloc_probe::fail_after.load();
    if (left == 0) {
        alloc_probe::fail_after.store(-1);
        throw std::bad_alloc();
    }
    if (left > 0) alloc_probe::fail_after.store(left - 1);
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
_Ret_notnull_ _Post_writable_byte_size_(size) void* operator new[](std::size_t size) { return operator new(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {

void test_freelist() {
    std::vector<SlabFreeRange> ranges{{0, uint64_t{16} << 20, false}};
    uint64_t off0 = 0, off1 = 0, off2 = 0, off3 = 0;
    bool d0 = true, d1 = true, d2 = true, d3 = true;

    // Allocate 16 KiB at 4 KiB align, then 64 KiB at 64 KiB align -> leaves clean 48 KiB padding at [16 KiB, 64 KiB).
    check(slab_freelist_alloc(ranges, 16384, 4096, &off0, &d0) && off0 == 0 && !d0, "freelist alloc 0 clean @0");
    check(slab_freelist_alloc(ranges, 65536, 65536, &off1, &d1) && off1 == 65536 && !d1, "freelist alloc 1 aligned @64K");
    // A 32 KiB 4 KiB-aligned alloc should pick the clean 48 KiB padding gap (best-fit clean!).
    check(slab_freelist_alloc(ranges, 32768, 4096, &off2, &d2) && off2 == 16384 && !d2, "freelist reuses clean padding @16K");
    // Free off0 and off1 as dirty, verify coalescing and clean-before-dirty preference.
    check(slab_freelist_free(ranges, off0, 16384, true), "freelist free 0");
    check(slab_freelist_free(ranges, off1, 65536, true), "freelist free 1");
    // Overlap rejection.
    check(!slab_freelist_free(ranges, off1, 4096, true), "freelist rejects overlapping free");
    // Next 64 KiB alloc prefers clean tail over dirty [64K, 128K).
    check(slab_freelist_alloc(ranges, 65536, 65536, &off3, &d3) && off3 == 131072 && !d3, "freelist prefers clean over dirty");

    // Fill remaining clean tail (1 MiB then 64 KiB chunks), then verify dirty ranges get reused.
    std::vector<std::pair<uint64_t, uint64_t>> live{{off2, 32768}, {off3, 65536}};
    for (uint64_t chunk : {uint64_t{1} << 20, uint64_t{65536}}) {
        for (;;) {
            uint64_t o = 0;
            bool d = false;
            if (!slab_freelist_alloc(ranges, chunk, 65536, &o, &d)) break;
            live.push_back({o, chunk});
            if (d) {
                // Stop as soon as a dirty range was picked; push it back to verify below.
                check(slab_freelist_free(ranges, o, chunk, true), "freelist push back dirty probe");
                live.pop_back();
                break;
            }
        }
    }
    uint64_t dirty_o = 0;
    bool dirty_flag = false;
    check(slab_freelist_alloc(ranges, 65536, 65536, &dirty_o, &dirty_flag) && dirty_o == 65536 && dirty_flag,
          "freelist reuses dirty range once clean exhausted (got off=%llu dirty=%d)",
          static_cast<unsigned long long>(dirty_o), int(dirty_flag));
    live.push_back({dirty_o, 65536});

    // Free everything back -> clean [48 KiB, 64 KiB) gap stays clean until an on-demand straddle request coalesces it.
    for (const auto& kv : live)
        check(slab_freelist_free(ranges, kv.first, kv.second, true), "freelist free live");
    uint64_t full_o = 99;
    bool full_dirty = false;
    check(slab_freelist_alloc(ranges, uint64_t{16} << 20, 65536, &full_o, &full_dirty) &&
              full_o == 0 && full_dirty && ranges.empty(),
          "freelist straddle pass coalesces clean+dirty seams to recover full 16 MiB");
    const bool freed_all = slab_freelist_free(ranges, 0, uint64_t{16} << 20, true);
    check(freed_all && ranges.size() == 1 && ranges[0].offset == 0 &&
              ranges[0].size == (uint64_t{16} << 20) && ranges[0].dirty,
          "freelist full coalescing back to [0, 16 MiB) dirty (got count=%zu size=%llu)",
          ranges.size(), ranges.empty() ? 0ull : static_cast<unsigned long long>(ranges[0].size));
}

void test_policy_and_eligibility() {
    TestEnv env;
    env.init();
    // Already on -> E_INVALIDARG.
    SlabPoolPolicy dup{sizeof(SlabPoolPolicy), 1, 0, 0, 1, 0, nullptr, nullptr};
    check(set_slab_pool_policy(env.ctx, &dup) == E_INVALIDARG, "policy already on rejected");
    SlabPoolPolicy bad_sz{4, 1, 0, 0, 1, 0, nullptr, nullptr};
    check(set_slab_pool_policy(env.ctx, &bad_sz) == E_INVALIDARG, "policy bad size rejected");

    D3D12DDIARG_CREATEHEAP_0001 h{};
    h.ByteSize = 65536;
    h.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
    h.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
#if defined(D3D12DDI_BUILD_VERSION_0119)
    h.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_0115_IMPLICIT);
#else
    h.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
#endif
    h.CreationNodeMask = 1;
    h.VisibleNodeMask = 1;

    D3D12_RESOURCE_DESC1 d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = 256;
    d.Height = 256;
    d.DepthOrArraySize = 1;
    d.MipLevels = 4;
    d.Format = DXGI_FORMAT_BC7_UNORM;
    d.SampleDesc = {1, 0};

    check(slab_pool_eligible(env.ctx, h, d, false, false, false, false, 65536, 65536), "eligible: private BC7 mipped texture");
    check(!slab_pool_eligible(env.ctx, h, d, true, false, false, false, 65536, 65536), "ineligible: linear");
    check(!slab_pool_eligible(env.ctx, h, d, false, true, false, false, 65536, 65536), "ineligible: shareable");
    check(!slab_pool_eligible(env.ctx, h, d, false, false, true, false, 65536, 65536), "ineligible: engine_layout");
    check(!slab_pool_eligible(env.ctx, h, d, false, false, false, true, 65536, 65536), "ineligible: xa_emulated");
    check(!slab_pool_eligible(env.ctx, h, d, false, false, false, false, (uint64_t{2} << 20) + 4096, 65536), "ineligible: > 2 MiB");
    check(!slab_pool_eligible(env.ctx, h, d, false, false, false, false, 65536, uint64_t{4} << 20), "ineligible: 4 MiB MSAA align");

    D3D12_RESOURCE_DESC1 sim = d;
    sim.Flags = D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    check(!slab_pool_eligible(env.ctx, h, sim, false, false, false, false, 65536, 65536), "ineligible: SIMULTANEOUS_ACCESS");

    D3D12_RESOURCE_DESC1 buf = d;
    buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf.Flags = D3D12_RESOURCE_FLAG_NONE;
    check(!slab_pool_eligible(env.ctx, h, buf, false, false, false, false, 65536, 65536), "ineligible: plain committed buffer");
    buf.Flags = D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE;
    check(slab_pool_eligible(env.ctx, h, buf, false, false, false, false, 65536, 65536), "eligible: RTAS committed buffer");

    D3D12DDIARG_CREATEHEAP_0001 no_imp = h;
    no_imp.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
    check(!slab_pool_eligible(env.ctx, no_imp, d, false, false, false, false, 65536, 65536), "ineligible: missing IMPLICIT flag");

    // M3: reject unknown/protected heap flags and MSAA SampleDesc.
    D3D12DDIARG_CREATEHEAP_0001 bad_hf = h;
    bad_hf.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(static_cast<uint32_t>(h.Flags) | 0x400u);
    check(!slab_pool_eligible(env.ctx, bad_hf, d, false, false, false, false, 65536, 65536), "ineligible: unknown heap flag");
    D3D12_RESOURCE_DESC1 msaa = d;
    msaa.SampleDesc = {4, 0};
    check(!slab_pool_eligible(env.ctx, h, msaa, false, false, false, false, 65536, 65536), "ineligible: MSAA Count>1");
    D3D12_RESOURCE_DESC1 msaa_q = d;
    msaa_q.SampleDesc = {1, 1};
    check(!slab_pool_eligible(env.ctx, h, msaa_q, false, false, false, false, 65536, 65536), "ineligible: SampleDesc.Quality!=0");

    uint32_t live = 99;
    check(destroy_device_context(env.ctx, &live) == S_OK && live == 0, "teardown clean");
}

void test_end_to_end_and_residency() {
    TestEnv env;
    // Use 256 KiB slab with 64 KiB max item so 4 textures fill a slab and dirty recycling triggers deterministically.
    env.init(256 * 1024, 65536, 1, true);

    EngineQueue* direct_q = nullptr;
    BC250_VKD3D_COMMAND_QUEUE_DESC qd{sizeof(qd), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
    check(create_engine_queue(env.ctx, &qd, nullptr, &direct_q) == S_OK && direct_q != nullptr, "create DIRECT queue");

    HeapRecord h1{}, h2{}, h3{}, h4{};
    ResourceRecord r1{}, r2{}, r3{}, r4{};
    check(env.create_tex(&h1, &r1) == S_OK, "create tex 1");
    check(env.create_tex(&h2, &r2) == S_OK, "create tex 2");
    check(env.create_tex(&h3, &r3) == S_OK, "create tex 3");
    check(env.create_tex(&h4, &r4) == S_OK, "create tex 4");

    check(env.shell.alloc_calls.load() == 1, "4 textures share 1 kernel slab allocation (got %u)",
          env.shell.alloc_calls.load());
    check(env.shell.last_alloc_bytes.load() == 256 * 1024 && env.shell.last_alloc_align.load() == 256 * 1024,
          "slab size & alignment exact");
    check(r1.slab_alloc != nullptr && r2.slab_alloc != nullptr && r3.slab_alloc != nullptr && r1.offset == 0 &&
              r2.offset == 65536 && r3.offset == 131072 && r4.offset == 196608,
          "distinct non-overlapping slab offsets");
    if (!r1.slab_alloc || !r2.slab_alloc || !r3.slab_alloc) return;
    check(env.dev.cmd_log.copy_buffer_regions.load() == 0, "clean virgin slab allocations issue 0 GPU zero-clears");

    // Verify D91 debug allocation info.
    ObjectDebugAllocationInfo dbg_h{}, dbg_r{};
    check(object_debug_allocation_info(env.ctx, {&h2, D3D12DDI_HT_HEAP}, &dbg_h) == S_OK &&
              dbg_h.kmt_count == 1 && dbg_h.kmt[0].offset == 65536 && dbg_h.kmt[0].size == 65536 &&
              dbg_h.va_count == 1 && dbg_h.va[0].start == r2.backing->memory.gpu_va + 65536 &&
              dbg_h.va[0].end == dbg_h.va[0].start + 65536,
          "D91 debug info on suballocated HeapRecord exact");
    check(object_debug_allocation_info(env.ctx, {&r2, D3D12DDI_HT_0012_RESOURCE}, &dbg_r) == S_OK &&
              dbg_r.kmt_count == 1 && dbg_r.kmt[0].offset == 65536 && dbg_r.kmt[0].size == 65536 &&
              dbg_r.va_count == 1 && dbg_r.va[0].start == r2.backing->memory.gpu_va + 65536,
          "D91 debug info on suballocated ResourceRecord exact");

    // OfferResources resolver must return S_FALSE for slab children.
    D3DKMT_HANDLE offer_alloc = 99;
    check(object_offer_allocation(env.ctx, {&r1, D3D12DDI_HT_0012_RESOURCE}, &offer_alloc) == S_FALSE && offer_alloc == 0,
          "object_offer_allocation returns S_FALSE for slab resource");
    check(object_offer_allocation(env.ctx, {&h1, D3D12DDI_HT_HEAP}, &offer_alloc) == S_FALSE && offer_alloc == 0,
          "object_offer_allocation returns S_FALSE for slab heap");

    // Placed resource on top of a slab committed resource must be refused.
    D3D12DDIARG_CREATERESOURCE_0088 placed_rd{};
    placed_rd.ResourceType = D3D12DDI_RT_TEXTURE2D;
    placed_rd.Width = 64;
    placed_rd.Height = 64;
    placed_rd.DepthOrArraySize = 1;
    placed_rd.MipLevels = 1;
    placed_rd.Format = DXGI_FORMAT_BC7_UNORM;
    placed_rd.SampleDesc = {1, 0};
    placed_rd.ReuseBufferGPUVA.BaseAddress.UMD.hResource = {&r1};
    ResourceRecord bad_placed{};
    check(FAILED(g_core.pfnCreateHeapAndResource({env.ctx}, nullptr, {nullptr}, {&bad_placed}, &placed_rd, nullptr,
                                                 {nullptr}, {&bad_placed})),
          "CreatePlacedResource on slab-suballocated committed base refused");

    // MapHeap on a slab-suballocated heap must be refused (S3).
    void* mapped_ptr = nullptr;
    check(g_core.pfnMapHeap({env.ctx}, {&h1}, &mapped_ptr) == E_INVALIDARG && mapped_ptr == nullptr,
          "MapHeap on slab-suballocated heap refused with E_INVALIDARG");

    // Transactional MakeResident / Evict:
    D3D12DDI_HRTPAGINGQUEUE pq1{reinterpret_cast<HANDLE>(uintptr_t{0x1234})};
    D3D12DDI_HRTPAGINGQUEUE pq2{reinterpret_cast<HANDLE>(uintptr_t{0x5678})};
    D3DKMT_HANDLE out_kmt[4]{};
    ResidencyPlan plan{};
    D3D12DDI_HANDLE_AND_TYPE obj1{&h1, D3D12DDI_HT_HEAP};
    D3D12DDI_HANDLE_AND_TYPE obj2{&h2, D3D12DDI_HT_HEAP};

    // 0 -> 1 fails with E_OUTOFMEMORY -> rollback!
    check(prepare_residency_make(env.ctx, 1, &obj1, pq1, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 1 && plan.token,
          "MakeResident 0->1 forwards slab allocation");
    finish_residency_make(env.ctx, plan.token, E_OUTOFMEMORY, pq1, 0);
    check(r1.slab_alloc->slab->kernel_residency_refs == 0 && r1.slab_alloc->slab->resident_children == 0 &&
              r1.slab_alloc->residency_count == 0,
          "MakeResident E_OUTOFMEMORY rolled back cleanly");

    // 0 -> 1 succeeds with E_PENDING on a never-evicted slab: pending_sync = true (so later MakeResident calls still
    // forward to kernel until S_OK), while acquire_ready stays 1 so sibling creates pack into the same slab.
    check(prepare_residency_make(env.ctx, 1, &obj1, pq1, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 1,
          "MakeResident 0->1 retry forwards slab allocation");
    finish_residency_make(env.ctx, plan.token, E_PENDING, pq1, 42);
    check(r1.slab_alloc->slab->kernel_residency_refs == 1 && r1.slab_alloc->slab->pending_sync &&
              !r1.slab_alloc->slab->ever_evicted && r1.slab_alloc->slab->acquire_ready.load() == 1,
          "MakeResident E_PENDING on never-evicted slab sets pending_sync=true while keeping acquire_ready=1");

    // B4: 1 -> 2 on a DIFFERENT paging queue pq2 while pending_sync==true MUST forward to kernel (never elide!)
    // so pq2 gets its own valid paging fence; S_OK clears pending_sync and bumps kernel_residency_refs to 2.
    check(prepare_residency_make(env.ctx, 1, &obj2, pq2, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 1,
          "MakeResident 1->2 on pq2 while pending_sync forwards to kernel");
    finish_residency_make(env.ctx, plan.token, S_OK, pq2, 0);
    check(r1.slab_alloc->slab->kernel_residency_refs == 2 && !r1.slab_alloc->slab->pending_sync &&
              r1.slab_alloc->slab->acquire_ready.load() == 1,
          "MakeResident S_OK clears pending_sync and restores acquire_ready=1 (refs=2)");

    // Now that !pending_sync and kernel_residency_refs > 0, MakeResident on h4 MUST elide atomically (token == nullptr).
    D3D12DDI_HANDLE_AND_TYPE obj4{&h4, D3D12DDI_HT_HEAP};
    check(prepare_residency_make(env.ctx, 1, &obj4, pq1, out_kmt, 4, &plan) == S_OK &&
              plan.kernel_count == 0 && plan.token == nullptr,
          "MakeResident while synchronously resident elides atomically");

    // M4: Duplicate handles [h4, r4] in one Evict batch decrement residency_count only once (1 -> 0).
    D3D12DDI_HANDLE_AND_TYPE dup_evict[2]{{&h4, D3D12DDI_HT_HEAP}, {&r4, D3D12DDI_HT_0012_RESOURCE}};
    check(prepare_residency_evict(env.ctx, 2, dup_evict, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 0,
          "Evict [h4, r4] deduplicated and elided while siblings resident");
    check(r4.slab_alloc->residency_count == 0 && r4.slab_alloc->slab->resident_children == 2,
          "duplicate Evict decremented child once (res_children=%u)", r4.slab_alloc->slab->resident_children);

    // Evict obj1 (2 -> 1) must elide kernel Evict to protect obj2!
    check(prepare_residency_evict(env.ctx, 1, &obj1, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 0,
          "Evict 2->1 elides kernel Evict protecting live sibling");
    finish_residency_evict(env.ctx, plan.token, S_OK);

    // Destroy h1/r1 in split order (resource first, then heap) while a GPU submit is in flight on direct_q.
    // Verify two-phase GPU retirement holds the subrange through BOTH phase 1 (original submit) and phase 2
    // (a submit landing between phase 1 and phase 2) before returning the slot to the slab!
    auto* fake_fence = static_cast<FakeFence*>(direct_q->fence);
    direct_q->state.store(1ull << 1);
    g_core.pfnDestroyHeapAndResource({env.ctx}, {nullptr}, {&r1});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h1}, {nullptr});
    env.ctx->process_retired();
    check(r2.slab_alloc->slab->live_children == 4, "two-phase holds suballoc in phase 1 while GPU busy (live_children=%u)",
          r2.slab_alloc->slab->live_children);
    // Complete phase 1 submit (1) while a new submit (2) is already in flight -> phase 2 must still hold!
    fake_fence->completed.store(1);
    direct_q->state.store(2ull << 1);
    env.ctx->process_retired();
    check(r2.slab_alloc->slab->live_children == 4, "two-phase holds suballoc in phase 2 until second mark retires (live_children=%u)",
          r2.slab_alloc->slab->live_children);
    // Complete submit 2 -> phase 2 retires and returns slot @0 to the slab as dirty.
    fake_fence->completed.store(2);
    env.ctx->process_retired();
    check(r2.slab_alloc->slab->live_children == 3, "after two-phase retirement slot returned to slab");

    // Reallocate into the dirty freed slot @0 -> must lazily create zero buffer and queue CopyBufferRegion!
    HeapRecord h5{};
    ResourceRecord r5{};
    check(env.create_tex(&h5, &r5, DXGI_FORMAT_BC7_UNORM, 4,
                         D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE | D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) == S_OK,
          "create tex 5 reusing dirty slot @0");
    check(r5.slab_alloc && r5.offset == 0 && r5.slab_needs_zero && r5.init_needs_discard,
          "reused dirty RT slot @0 marked needs_zero + needs_discard");
    check(env.shell.alloc_calls.load() == 2, "only 1 slab + 1 lazy zero buffer allocated (got %u)",
          env.shell.alloc_calls.load());

    // Flush initializations on DIRECT queue -> CopyBufferRegion + ALIASING + DiscardResource!
    // Verify pending_init_children pinned the slab until two-phase GPU retirement of the init batch completes!
    check(r5.slab_alloc->slab->pending_init_children == 1, "dirty RT reuse pinned pending_init_children=1");
    uint64_t init_val = 0;
    const HRESULT fhr = flush_initializations(env.ctx, direct_q, &init_val);
    check(fhr == S_OK && init_val == 1,
          "flush_initializations S_OK (val=%llu)", static_cast<unsigned long long>(init_val));
    check(env.dev.cmd_log.copy_buffer_regions.load() == 1 &&
              env.dev.cmd_log.last_copy_dst_offset.load() == 0 &&
              env.dev.cmd_log.last_copy_bytes.load() == 65536 &&
              env.dev.cmd_log.alias_barriers.load() == 1 &&
              env.dev.cmd_log.discards.load() == 1,
          "dirty RT reuse emitted CopyBufferRegion + ALIASING + DiscardResource");
    // Advance fence to retire the two-phase GPU init pin on direct_q.
    fake_fence->completed.store(direct_q->state.load() >> 1);
    env.ctx->process_retired();
    env.ctx->process_retired();
    check(r5.slab_alloc->slab->pending_init_children == 0, "GPU init pin released after retirement");

    // Destroy r2/h2 WITHOUT Evict, verify resident_children drops 1 -> 0 on retirement; test Evict 1 -> 0 on h3!
    D3D12DDI_HANDLE_AND_TYPE obj3{&h3, D3D12DDI_HT_HEAP};
    check(prepare_residency_make(env.ctx, 1, &obj3, pq1, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 0,
          "MakeResident h3 elided while h2 resident");
    finish_residency_make(env.ctx, plan.token, S_OK, pq1, 0);
    // Destroy h2 first, then r2 (reverse split order!).
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h2}, {nullptr});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {nullptr}, {&r2});
    env.ctx->process_retired();
    env.ctx->process_retired();
    // Now only h3 is resident (and kernel_residency_refs == 2 from pq1+pq2 above) -> Evict(h3) must emit
    // 1 kernel Evict in out_kmt AND drop the 1 extra ref via evict_slab!
    const uint32_t evict_before = env.shell.evict_slab_calls.load();
    check(prepare_residency_evict(env.ctx, 1, &obj3, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 1,
          "Evict h3 (1->0 after h2 destroyed without Evict) forwards kernel Evict");
    finish_residency_evict(env.ctx, plan.token, S_OK);
    check(r3.slab_alloc->slab->kernel_residency_refs == 0 && r3.slab_alloc->slab->resident_children == 0 &&
              env.shell.evict_slab_calls.load() == evict_before + 1,
          "slab cleanly evicted to refs=0 (extra ref dropped via evict_slab, calls=%u)",
          env.shell.evict_slab_calls.load() - evict_before);

    // B1: Slot @65536 is free on the EVICTED slab, so a new texture MUST NOT reuse the evicted slab (must allocate
    // a fresh synchronously resident slab, or fall back to dedicated if slab alloc OOMs!).
    const uint32_t allocs_before_evicted_reuse = env.shell.alloc_calls.load();
    HeapRecord h6{};
    ResourceRecord r6{};
    check(env.create_tex(&h6, &r6) == S_OK && r6.slab_alloc != nullptr &&
              r6.slab_alloc->slab != r3.slab_alloc->slab &&
              env.shell.alloc_calls.load() == allocs_before_evicted_reuse + 1,
          "B1: new texture skips evicted slab and allocates a fresh resident slab");

    // Fallback when new 256 KiB slab allocate_memory returns E_OUTOFMEMORY (fill remaining 3 slots on slab 2 first).
    HeapRecord h7{}, h8{}, h9{}, h_fb{};
    ResourceRecord r7{}, r8{}, r9{}, r_fb{};
    check(env.create_tex(&h7, &r7) == S_OK && env.create_tex(&h8, &r8) == S_OK && env.create_tex(&h9, &r9) == S_OK,
          "fill slab 2");
    env.shell.fail_alloc_ge_bytes.store(256 * 1024);
    check(env.create_tex(&h_fb, &r_fb) == S_OK && r_fb.slab_alloc == nullptr,
          "OOM on 256 KiB slab cleanly falls back to dedicated 64 KiB allocation");
    env.shell.fail_alloc_ge_bytes.store(0);

    // Destroy all remaining resources + queue + device context -> 0 leaks!
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_fb}, {&r_fb});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h3}, {&r3});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h4}, {&r4});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h5}, {&r5});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h6}, {&r6});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h7}, {&r7});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h8}, {&r8});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h9}, {&r9});
    check(destroy_engine_queue(direct_q) == QueueClose::Retired, "destroy DIRECT queue");
    uint32_t live = 99;
    const HRESULT dhr = destroy_device_context(env.ctx, &live);
    check(dhr == S_OK && live == 0,
          "destroy_device_context drains cached empty slab + zero buffer to live==0 (got %u)", live);
    check(env.shell.free_calls.load() == env.shell.alloc_calls.load(),
          "all kernel allocations freed (%u/%u)", env.shell.free_calls.load(), env.shell.alloc_calls.load());
    check(env.dev.live_heaps.load() == 0 && env.dev.live_resources.load() == 0,
          "0 leaked fake COM heaps/resources (%u/%u)", env.dev.live_heaps.load(), env.dev.live_resources.load());
}

// What prepare_residency_* gives for a whole batch: which objects count, how often, and what a refusal leaves behind.
void test_residency_batches() {
    TestEnv env;
    env.init(256 * 1024, 65536, 0, false);
    HeapRecord h1{}, h2{}, hd1{}, hd2{};
    ResourceRecord r1{}, r2{}, rd1{}, rd2{};
    const auto dedicated = [&](HeapRecord* h, ResourceRecord* r) {
        return env.create_tex(h, r, DXGI_FORMAT_BC7_UNORM, 1, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE, 0, 131072,
                              65536) == S_OK && r->slab_alloc == nullptr;
    };
    check(env.create_tex(&h1, &r1) == S_OK && env.create_tex(&h2, &r2) == S_OK && r1.slab_alloc && r2.slab_alloc &&
              r1.slab_alloc->slab == r2.slab_alloc->slab && dedicated(&hd1, &rd1) && dedicated(&hd2, &rd2),
          "batch: two slab children and two dedicated textures");
    if (!r1.slab_alloc || !r2.slab_alloc || !rd1.backing || !rd2.backing) return;
    Slab* const slab = r1.slab_alloc->slab;
    const D3DKMT_HANDLE slab_kmt = slab->backing->memory.allocation;
    const D3DKMT_HANDLE kmt1 = rd1.backing->memory.allocation, kmt2 = rd2.backing->memory.allocation;
    DescriptorHeapRecord descriptors{};
    descriptors.h.tag = Tag::DescriptorHeap;
    descriptors.h.device = env.ctx;

    const D3D12DDI_HANDLE_AND_TYPE o1{&h1, D3D12DDI_HT_HEAP}, o1r{&r1, D3D12DDI_HT_0012_RESOURCE};
    const D3D12DDI_HANDLE_AND_TYPE o2{&h2, D3D12DDI_HT_HEAP}, od1{&hd1, D3D12DDI_HT_HEAP};
    const D3D12DDI_HANDLE_AND_TYPE od2{&hd2, D3D12DDI_HT_HEAP}, od2r{&rd2, D3D12DDI_HT_0012_RESOURCE};
    const D3D12DDI_HANDLE_AND_TYPE odh{&descriptors, D3D12DDI_HT_DESCRIPTOR_HEAP};
    const D3D12DDI_HANDLE_AND_TYPE unknown{&r1, D3D12DDI_HT_HEAP};      // the record of a resource, named as a heap
    const D3D12DDI_HRTPAGINGQUEUE pq{reinterpret_cast<HANDLE>(uintptr_t{0x9010})};
    std::vector<D3DKMT_HANDLE> out(8);
    ResidencyPlan plan{};
    const auto make = [&](const std::vector<D3D12DDI_HANDLE_AND_TYPE>& objects) {
        return prepare_residency_make(env.ctx, static_cast<UINT>(objects.size()), objects.data(), pq, out.data(),
                                      static_cast<UINT>(out.size()), &plan);
    };
    const auto evict = [&](const std::vector<D3D12DDI_HANDLE_AND_TYPE>& objects) {
        return prepare_residency_evict(env.ctx, static_cast<UINT>(objects.size()), objects.data(), out.data(),
                                       static_cast<UINT>(out.size()), &plan);
    };
    const auto untouched = [&] {
        return !plan.kernel_count && !plan.token && !plan.shared_slab && !slab->residency_in_flight &&
            !slab->resident_children && !slab->kernel_residency_refs && !r1.slab_alloc->residency_count;
    };

    // No slab child in the batch: each allocation once, in order, no memory for a transaction.
    check(make({od2, od1, od2r, odh, od2}) == S_OK && plan.kernel_count == 2 && out[0] == std::min(kmt1, kmt2) &&
              out[1] == std::max(kmt1, kmt2) && !plan.token && !plan.shared_slab,
          "batch: dedicated objects are sorted and unique, a descriptor heap has no allocation");
    check(evict({od2, od1, od2r, odh, od2}) == S_OK && plan.kernel_count == 2 && !plan.token && !plan.shared_slab,
          "batch: Evict of dedicated objects gives the same list");
    check(make({odh}) == S_OK && !plan.kernel_count && make({}) == S_OK && untouched(),
          "batch: nothing to make resident");

    // A refusal comes before any state change, also when a slab child stands before the refused object.
    check(make({o1, unknown}) == E_INVALIDARG && untouched() && evict({o1, unknown}) == E_INVALIDARG && untouched(),
          "batch: an unknown object refuses the whole batch");
    const D3D12DDI_HANDLE_AND_TYPE two[2]{o1, od1};
    check(prepare_residency_make(env.ctx, 2, two, pq, out.data(), 1, &plan) == E_INVALIDARG && untouched() &&
              prepare_residency_evict(env.ctx, 2, two, out.data(), 1, &plan) == E_INVALIDARG && untouched(),
          "batch: a list with room for fewer handles than objects is refused");
    check(prepare_residency_make(env.ctx, 2, nullptr, pq, out.data(), 8, &plan) == E_INVALIDARG &&
              prepare_residency_evict(env.ctx, 2, two, nullptr, 8, &plan) == E_INVALIDARG &&
              prepare_residency_make(nullptr, 0, nullptr, pq, nullptr, 0, &plan) == E_INVALIDARG && untouched(),
          "batch: missing lists and a missing context are refused");

    // One large batch that names the same objects again and again counts each of them once.
    std::vector<D3D12DDI_HANDLE_AND_TYPE> many;
    for (int i = 0; i < 4096; ++i) {
        const D3D12DDI_HANDLE_AND_TYPE each[]{o1, od1, o1r, odh, o2, od2r};
        many.insert(many.end(), std::begin(each), std::end(each));
    }
    out.resize(many.size());
    check(make(many) == S_OK && plan.kernel_count == 3 && plan.token && plan.shared_slab &&
              std::is_sorted(out.begin(), out.begin() + 3) &&
              std::binary_search(out.begin(), out.begin() + 3, slab_kmt) && r1.slab_alloc->residency_count == 1 &&
              r2.slab_alloc->residency_count == 1 && slab->resident_children == 2 && slab->residency_in_flight == 1,
          "batch: %zu objects are 2 slab children and 2 dedicated allocations", many.size());
    finish_residency_make(env.ctx, plan.token, S_OK, pq, 0);
    check(slab->kernel_residency_refs == 1 && !slab->residency_in_flight, "batch: one kernel reference of the slab");

    // The kernel refuses a list that holds only the dedicated allocation. The slab was elided, so its child gets its
    // residency back too, and the same Evict works again.
    check(evict({o1, od1}) == S_OK && plan.kernel_count == 1 && plan.token && !r1.slab_alloc->residency_count &&
              slab->resident_children == 1,
          "batch: an Evict with an elided slab");
    finish_residency_evict(env.ctx, plan.token, E_FAIL);
    check(r1.slab_alloc->residency_count == 1 && slab->resident_children == 2 && slab->kernel_residency_refs == 1 &&
              !slab->residency_in_flight && slab->acquire_ready.load() == 1,
          "batch: a kernel failure gives the child of the elided slab its residency back");

    // shared_slab says whether a slab is in the kernel list. The Evict of the first child is elided: its content must
    // survive the Evict of the second one, whatever that call says about its own object (NotWrittenTo).
    check(evict({o1, od1}) == S_OK && plan.kernel_count == 1 && out[0] == kmt1 && plan.token && !plan.shared_slab &&
              slab->residency_in_flight == 1,
          "batch: an elided slab beside a dedicated allocation is locked, but not in the list");
    finish_residency_evict(env.ctx, plan.token, S_OK);
    check(evict({o2}) == S_OK && plan.kernel_count == 1 && out[0] == slab_kmt && plan.token && plan.shared_slab,
          "batch: the Evict of the last resident child names the slab as shared");
    finish_residency_evict(env.ctx, plan.token, E_FAIL);
    check(slab->kernel_residency_refs == 1 && slab->resident_children == 1 && r2.slab_alloc->residency_count == 1 &&
              !r1.slab_alloc->residency_count && slab->acquire_ready.load() == 1,
          "batch: a kernel failure gives the last child its residency back");
    check(evict(many) == S_OK && plan.kernel_count == 3 && plan.shared_slab && !slab->resident_children,
          "batch: the large list evicts the slab and both dedicated allocations");
    finish_residency_evict(env.ctx, plan.token, S_OK);
    check(!slab->kernel_residency_refs && slab->ever_evicted && !r1.slab_alloc->residency_count,
          "batch: the slab is evicted");

    g_core.pfnDestroyHeapAndResource({env.ctx}, {&hd1}, {&rd1});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&hd2}, {&rd2});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h1}, {&r1});
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h2}, {&r2});
    uint32_t live = 99;
    check(destroy_device_context(env.ctx, &live) == S_OK && live == 0, "batch: teardown live==0");
}

void test_compute_only_dirty_zero() {
    TestEnv env;
    env.init(65536, 65536, 1, false);
    EngineQueue* comp_q = nullptr;
    BC250_VKD3D_COMMAND_QUEUE_DESC qd{sizeof(qd), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
    check(create_engine_queue(env.ctx, &qd, nullptr, &comp_q) == S_OK && comp_q != nullptr, "create COMPUTE-only queue");

    HeapRecord h1{}, h2{};
    ResourceRecord r1{}, r2{};
    check(env.create_tex(&h1, &r1) == S_OK, "compute-only create 1");
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h1}, {&r1});
    check(env.create_tex(&h2, &r2) == S_OK && r2.slab_needs_zero && !r2.init_needs_discard,
          "compute-only dirty reuse 2");

    uint64_t val = 0;
    check(flush_initializations(env.ctx, comp_q, &val) == S_OK && val == 1,
          "compute-only queue flushes dirty zero-clear without any DIRECT queue");
    check(env.dev.cmd_log.copy_buffer_regions.load() == 1 &&
              env.dev.cmd_log.alias_barriers.load() == 1 &&
              env.dev.cmd_log.last_list_type.load() == D3D12_COMMAND_LIST_TYPE_COMPUTE,
          "compute-only zero-clear recorded on COMPUTE list with ALIASING barrier");

    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h2}, {&r2});
    check(destroy_engine_queue(comp_q) == QueueClose::Retired, "destroy COMPUTE queue");
    uint32_t live = 99;
    check(destroy_device_context(env.ctx, &live) == S_OK && live == 0, "compute-only teardown clean");
}

void test_concurrent_stress() {
    TestEnv env;
    env.init(512 * 1024, 65536, 1, true);
    D3D12DDI_HRTPAGINGQUEUE pq{reinterpret_cast<HANDLE>(uintptr_t{0x5555})};

    std::atomic<uint32_t> errs{0};
    auto worker = [&](int tid) {
        (void)tid;
        for (int iter = 0; iter < 60; ++iter) {
            HeapRecord h{};
            ResourceRecord r{};
            if (env.create_tex(&h, &r, DXGI_FORMAT_BC7_UNORM, 3, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
                               0, 32768, 4096) != S_OK) {
                errs.fetch_add(1);
                continue;
            }
            D3D12DDI_HANDLE_AND_TYPE obj{&h, D3D12DDI_HT_HEAP};
            D3DKMT_HANDLE out[2]{};
            ResidencyPlan plan{};
            if (prepare_residency_make(env.ctx, 1, &obj, pq, out, 2, &plan) == S_OK)
                finish_residency_make(env.ctx, plan.token, S_OK, pq, 0);
            else
                errs.fetch_add(1);
            if ((iter & 1) == 0) {
                if (prepare_residency_evict(env.ctx, 1, &obj, out, 2, &plan) == S_OK)
                    finish_residency_evict(env.ctx, plan.token, S_OK);
                else
                    errs.fetch_add(1);
            }
            g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
        }
    };

    std::thread t0(worker, 0), t1(worker, 1), t2(worker, 2), t3(worker, 3);
    t0.join();
    t1.join();
    t2.join();
    t3.join();

    check(errs.load() == 0, "4-thread concurrent stress had 0 errors (got %u)", errs.load());
    uint32_t live = 99;
    const HRESULT dhr = destroy_device_context(env.ctx, &live);
    check(dhr == S_OK && live == 0,
          "4-thread stress teardown live==0 (got %u)", live);
    check(env.shell.free_calls.load() == env.shell.alloc_calls.load(),
          "4-thread stress freed all kernel slabs (%u/%u)",
          env.shell.free_calls.load(), env.shell.alloc_calls.load());
    check(env.dev.live_heaps.load() == 0 && env.dev.live_resources.load() == 0,
          "4-thread stress leaked 0 fake COM objects");
}

void test_audit_regressions() {
    // 1. S2: failed straddle allocation MUST NOT mutate or coalesce unrelated clean/dirty ranges.
    {
        std::vector<SlabFreeRange> ranges{{0, 65536, true}, {65536, 65536, false}, {262144, 65536, false}};
        uint64_t off = 0;
        bool dirty = false;
        check(!slab_freelist_alloc(ranges, 262144, 65536, &off, &dirty) &&
                  ranges.size() == 3 && !ranges[1].dirty && !ranges[2].dirty,
              "S2: failed straddle leaves clean/dirty ranges completely intact");
    }

    // 2. B1 + B3: Evict(sibling) while dirty/RT init is queued or in-flight MUST elide until init retires,
    //    and destroy-without-Evict MUST drop kernel_residency_refs via evict_slab before slab teardown.
    {
        TestEnv env;
        env.init(256 * 1024, 65536, 0, true);
        EngineQueue* dq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC qd{sizeof(qd), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
        check(create_engine_queue(env.ctx, &qd, nullptr, &dq) == S_OK && dq != nullptr, "reg: create DIRECT queue");
        if (!dq) return;
        auto* fence = static_cast<FakeFence*>(dq->fence);

        HeapRecord h1{}, h2{};
        ResourceRecord r1{}, r2{};
        check(env.create_tex(&h1, &r1) == S_OK && r1.slab_alloc != nullptr, "reg: create tex1");
        if (!r1.slab_alloc) return;
        D3D12DDI_HRTPAGINGQUEUE pq{reinterpret_cast<HANDLE>(uintptr_t{0x9001})};
        D3DKMT_HANDLE out_kmt[4]{};
        ResidencyPlan plan{};
        D3D12DDI_HANDLE_AND_TYPE o1{&h1, D3D12DDI_HT_HEAP};
        check(prepare_residency_make(env.ctx, 1, &o1, pq, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 1,
              "reg: MakeResident tex1");
        finish_residency_make(env.ctx, plan.token, S_OK, pq, 0);

        // Create RT tex2 on same slab -> queues DiscardResource and pins pending_init_children = 1.
        check(env.create_tex(&h2, &r2, DXGI_FORMAT_BC7_UNORM, 1,
                             D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE | D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) == S_OK,
              "reg: create RT tex2 on same slab");
        if (!r2.slab_alloc) {
            check(false, "reg: RT tex2 suballocated");
            return;
        }
        check(r2.slab_alloc->slab == r1.slab_alloc->slab &&
                  r1.slab_alloc->slab->pending_init_children == 1,
              "reg: RT tex2 pinned slab pending_init_children=1");

        // Evict tex1 while tex2 init is queued -> MUST elide kernel Evict to protect queued GPU discard!
        check(prepare_residency_evict(env.ctx, 1, &o1, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 0,
              "B1: Evict(tex1) elided while RT tex2 init is queued");

        // Flush init batch while GPU has not completed yet -> still pinned!
        dq->state.store(1ull << 1);
        uint64_t val = 0;
        check(flush_initializations(env.ctx, dq, &val) == S_OK, "reg: flush RT init");
        const uint32_t evict_before = env.shell.evict_slab_calls.load();
        check(r1.slab_alloc->slab->pending_init_children == 1 && r1.slab_alloc->slab->kernel_residency_refs == 1,
              "B1: slab stays resident while GPU init batch is in flight");

        // Complete GPU init batch (2 phases) -> slab_init_unpin_retired drops pending_init_children -> 0 and
        // immediately evicts the idle slab via evict_slab (B3)!
        fence->completed.store(dq->state.load() >> 1);
        env.ctx->process_retired();
        env.ctx->process_retired();
        check(r1.slab_alloc->slab->pending_init_children == 0 &&
                  r1.slab_alloc->slab->kernel_residency_refs == 0 &&
                  env.shell.evict_slab_calls.load() == evict_before + 1,
              "B3: init retirement automatically evicted idle slab (calls=%u)",
              env.shell.evict_slab_calls.load() - evict_before);

        // MakeResident tex2 then destroy tex2 WITHOUT Evict -> retirement must drop VidMm ref via evict_slab!
        D3D12DDI_HANDLE_AND_TYPE o2{&h2, D3D12DDI_HT_HEAP};
        check(prepare_residency_make(env.ctx, 1, &o2, pq, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 1,
              "reg: MakeResident tex2");
        finish_residency_make(env.ctx, plan.token, S_OK, pq, 0);
        const uint32_t evict_before_destroy = env.shell.evict_slab_calls.load();
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h2}, {&r2});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h1}, {&r1});
        env.ctx->process_retired();
        env.ctx->process_retired();
        check(env.shell.evict_slab_calls.load() == evict_before_destroy + 1,
              "B3: destroy-without-Evict dropped slab VidMm residency via evict_slab");

        check(destroy_engine_queue(dq) == QueueClose::Retired, "reg: destroy queue");
        uint32_t live = 99;
        check(destroy_device_context(env.ctx, &live) == S_OK && live == 0, "reg: teardown live==0");
    }

    // 3. B2: Mixed-batch MakeResident with an elided slab + a failing dedicated resource rolls back cleanly
    //    while locking the elided slab so concurrent Evict waits instead of racing.
    {
        TestEnv env;
        env.init(256 * 1024, 65536, 0, false);
        HeapRecord h1{}, h2{}, h_ded{};
        ResourceRecord r1{}, r2{}, r_ded{};
        check(env.create_tex(&h1, &r1) == S_OK && env.create_tex(&h2, &r2) == S_OK &&
                  r1.slab_alloc != nullptr && r2.slab_alloc != nullptr,
              "B2: create slab siblings");
        if (!r1.slab_alloc || !r2.slab_alloc) return;
        // Dedicated oversize texture (> 64 KiB max item).
        check(env.create_tex(&h_ded, &r_ded, DXGI_FORMAT_BC7_UNORM, 1, D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
                             0, 131072, 65536) == S_OK && r_ded.slab_alloc == nullptr,
              "B2: create dedicated resource");
        D3D12DDI_HRTPAGINGQUEUE pq{reinterpret_cast<HANDLE>(uintptr_t{0x9002})};
        D3DKMT_HANDLE out_kmt[4]{};
        ResidencyPlan plan{};
        D3D12DDI_HANDLE_AND_TYPE o1{&h1, D3D12DDI_HT_HEAP};
        check(prepare_residency_make(env.ctx, 1, &o1, pq, out_kmt, 4, &plan) == S_OK, "B2: prime slab resident");
        finish_residency_make(env.ctx, plan.token, S_OK, pq, 0);

        // Mixed batch: h2 (elided on resident slab) + h_ded (kernel allocation).
        D3D12DDI_HANDLE_AND_TYPE mixed[2]{{&h2, D3D12DDI_HT_HEAP}, {&h_ded, D3D12DDI_HT_HEAP}};
        check(prepare_residency_make(env.ctx, 2, mixed, pq, out_kmt, 4, &plan) == S_OK &&
                  plan.kernel_count == 1 && plan.token != nullptr &&
                  r1.slab_alloc->slab->residency_in_flight == 1,
              "B2: mixed batch locks even elided slab during in-flight kernel MakeResident");

        // Concurrent Evict(h1) MUST block until finish_residency_make fails and rolls back h2!
        std::atomic<bool> evict_done{false};
        std::thread waiter([&] {
            D3DKMT_HANDLE ev_out[4]{};
            ResidencyPlan ev_plan{};
            if (prepare_residency_evict(env.ctx, 1, &o1, ev_out, 4, &ev_plan) == S_OK) {
                finish_residency_evict(env.ctx, ev_plan.token, S_OK);
                evict_done.store(true);
            }
        });
        Sleep(20);
        check(!evict_done.load(), "B2: concurrent Evict blocked while mixed batch in flight");
        finish_residency_make(env.ctx, plan.token, E_OUTOFMEMORY, pq, 0);
        waiter.join();
        check(evict_done.load() && r2.slab_alloc->residency_count == 0 &&
                  r1.slab_alloc->slab->resident_children == 0 &&
                  r1.slab_alloc->slab->kernel_residency_refs == 0,
              "B2: after mixed-batch E_OUTOFMEMORY rollback, waiter cleanly evicted slab to 0");

        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_ded}, {&r_ded});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h2}, {&r2});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h1}, {&r1});
        uint32_t live = 99;
        check(destroy_device_context(env.ctx, &live) == S_OK && live == 0, "B2: teardown live==0");
    }

    // 4. M3: placed_size > sa->size falls back cleanly to dedicated without overrunning adjacent slab slots,
    //    and S3: zero_buf is created in D3D12_RESOURCE_STATE_COMMON; cancel_initialization unpins cleanly.
    {
        TestEnv env;
        env.init(256 * 1024, 65536, 0, false);
        // Simulate place() choosing a larger alignment/size (131072 > sa->size 65536) after initial sizing (65536).
        env.dev.alloc_info_calls = 0;
        env.dev.override_size_after_first = 131072;
        HeapRecord h_ov{};
        ResourceRecord r_ov{};
        // Note: on fallback, dedicated path also calls place() which checks against b->desc.ByteSize (65536), so
        // create fails cleanly with E_OUTOFMEMORY rather than corrupting the slab; reset override to verify normal RT.
        if (!env.ctx || !env.ctx->slab_pool) return;
        const HRESULT ov_hr = env.create_tex(&h_ov, &r_ov, DXGI_FORMAT_BC7_UNORM, 1,
                                             D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE, 0, 65536, 65536);
        check(FAILED(ov_hr) && env.ctx->slab_pool->fallback_creates.load() >= 1 && env.ctx->slab_pool->slabs.empty(),
              "M3: placed_size > sa->size aborted slab suballoc cleanly and retired empty slab");
        env.dev.override_size_after_first = 0;

        HeapRecord h1{};
        ResourceRecord r1{};
        check(env.create_tex(&h1, &r1, DXGI_FORMAT_BC7_UNORM, 1,
                             D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE | D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) == S_OK &&
                  r1.slab_alloc && r1.slab_alloc->slab->pending_init_children == 1,
              "cancel_init: RT pinned pending_init_children=1");
        check(env.dev.last_buffer_state == D3D12_RESOURCE_STATE_COMMON,
              "S3: internal slab buffer created in D3D12_RESOURCE_STATE_COMMON");
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h1}, {&r1});
        uint32_t live = 99;
        check(destroy_device_context(env.ctx, &live) == S_OK && live == 0,
              "cancel_init: destroy before flush unpinned and retired slab cleanly");
    }

    // 5. Async streaming E_PENDING storm (CP2077 regression):
    //    (a) Never-evicted slab returning E_PENDING on first MakeResident MUST keep acquire_ready=1 so subsequent
    //        committed textures pack into the same slab (1 slab, NOT N slabs) and clear pending_sync on first S_OK.
    //    (b) Once a slab has genuinely been evicted (ever_evicted=true), a subsequent E_PENDING re-MakeResident MUST
    //        keep acquire_ready=0 until an S_OK confirms page-in, preventing GPU init on non-resident memory.
    {
        TestEnv env;
        env.init(512 * 1024, 65536, 0, false);
        D3D12DDI_HRTPAGINGQUEUE pq{reinterpret_cast<HANDLE>(uintptr_t{0x9005})};
        D3DKMT_HANDLE out_kmt[8]{};
        ResidencyPlan plan{};
        HeapRecord h[8]{};
        ResourceRecord r[8]{};
        for (int i = 0; i < 8; ++i) {
            // Make tex 1 a RenderTarget while slab 1 is never-evicted + E_PENDING so slab_suballoc_pin_init is exercised.
            const uint32_t flags = (i == 1)
                ? (D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE | D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)
                : D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
            check(env.create_tex(&h[i], &r[i], DXGI_FORMAT_BC7_UNORM, 1, flags, 0, 65536, 65536) == S_OK &&
                      r[i].slab_alloc != nullptr,
                  "epending-storm: create tex %d", i);
            if (i == 1) {
                check(r[1].slab_alloc && r[1].slab_alloc->slab == r[0].slab_alloc->slab &&
                          r[1].slab_alloc->in_init_queue && r[1].slab_alloc->slab->pending_init_children == 1,
                      "epending-storm: RT tex on never-evicted E_PENDING slab pinned pending_init_children=1");
            }
            D3D12DDI_HANDLE_AND_TYPE obj{&h[i], D3D12DDI_HT_HEAP};
            check(prepare_residency_make(env.ctx, 1, &obj, pq, out_kmt, 4, &plan) == S_OK,
                  "epending-storm: prepare MakeResident %d", i);
            if (i < 3) {
                check(plan.kernel_count == 1, "epending-storm: tex %d forwards while pending_sync", i);
                finish_residency_make(env.ctx, plan.token, (i < 2) ? E_PENDING : S_OK, pq, 100 + i);
            } else {
                check(plan.kernel_count == 0 && plan.token == nullptr,
                      "epending-storm: tex %d elided after S_OK cleared pending_sync", i);
            }
        }
        if (!env.ctx || !env.ctx->slab_pool) return;
        check(env.ctx->slab_pool->slab_creates.load() == 1 && env.shell.alloc_calls.load() == 1,
              "epending-storm: all 8 textures packed into 1 slab despite E_PENDING (slabs=%llu)",
              static_cast<unsigned long long>(env.ctx->slab_pool->slab_creates.load()));
        Slab* s1 = r[0].slab_alloc ? r[0].slab_alloc->slab : nullptr;
        check(s1 && !s1->ever_evicted && s1->kernel_residency_refs == 3 && !s1->pending_sync,
              "epending-storm: slab 1 state clean before eviction");

        // Destroy RT tex 1 first to unpin pending_init_children (1 -> 0) and release its residency, then evict the
        // remaining 7 children -> slab 1 drops to 0 refs (1 batch + 2 extra_evicts) and sets ever_evicted=true.
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h[1]}, {&r[1]});
        D3D12DDI_HANDLE_AND_TYPE all_objs[7]{};
        int idx = 0;
        for (int i = 0; i < 8; ++i) {
            if (i == 1) continue;
            all_objs[idx++] = {&h[i], D3D12DDI_HT_HEAP};
        }
        const uint32_t ev_before = env.shell.evict_slab_calls.load();
        check(prepare_residency_evict(env.ctx, 7, all_objs, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 1,
              "epending-storm: evict remaining 7 forwards single slab");
        finish_residency_evict(env.ctx, plan.token, S_OK);
        check(s1 && s1->ever_evicted && s1->kernel_residency_refs == 0 && s1->acquire_ready.load() == 0 &&
                  env.shell.evict_slab_calls.load() == ev_before + 2,
              "epending-storm: slab 1 evicted to 0 refs with ever_evicted=true (extra=%u)",
              env.shell.evict_slab_calls.load() - ev_before);

        // Re-MakeResident h[2] returning E_PENDING:
        // because ever_evicted==true, acquire_ready MUST remain 0 AND slab_suballoc_pin_init MUST return false!
        D3D12DDI_HANDLE_AND_TYPE o2{&h[2], D3D12DDI_HT_HEAP};
        check(prepare_residency_make(env.ctx, 1, &o2, pq, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 1,
              "epending-storm: re-MakeResident after eviction forwards");
        finish_residency_make(env.ctx, plan.token, E_PENDING, pq, 200);
        check(s1 && s1->ever_evicted && s1->pending_sync && s1->acquire_ready.load() == 0,
              "epending-storm: post-eviction E_PENDING keeps acquire_ready=0");
        check(r[2].slab_alloc && !slab_suballoc_pin_init(r[2].slab_alloc),
              "epending-storm: slab_suballoc_pin_init refuses post-eviction E_PENDING slab");

        // Creating a new texture while post-eviction E_PENDING is in flight MUST skip slab 1 (new slab 2).
        HeapRecord h_extra{};
        ResourceRecord r_extra{};
        check(env.create_tex(&h_extra, &r_extra, DXGI_FORMAT_BC7_UNORM, 1,
                             D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE, 0, 65536, 65536) == S_OK &&
                  r_extra.slab_alloc && r_extra.slab_alloc->slab != s1,
              "epending-storm: new create skips post-eviction E_PENDING slab 1");

        // Now S_OK on h[3] confirms page-in and restores acquire_ready=1 on slab 1.
        D3D12DDI_HANDLE_AND_TYPE o3{&h[3], D3D12DDI_HT_HEAP};
        check(prepare_residency_make(env.ctx, 1, &o3, pq, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 1,
              "epending-storm: second re-MakeResident forwards while pending_sync");
        finish_residency_make(env.ctx, plan.token, S_OK, pq, 0);
        check(s1 && !s1->pending_sync && s1->acquire_ready.load() == 1,
              "epending-storm: post-eviction S_OK clears pending_sync and restores acquire_ready=1");

        // Also test maybe_evict_idle_slab_locked setting ever_evicted=true when the last resident child on slab 2
        // is destroyed WITHOUT Evict while a non-resident sibling keeps slab 2 alive.
        HeapRecord h_s2_nr{};
        ResourceRecord r_s2_nr{};
        check(env.create_tex(&h_s2_nr, &r_s2_nr, DXGI_FORMAT_BC7_UNORM, 1,
                             D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE, 0, 65536, 65536) == S_OK &&
                  r_s2_nr.slab_alloc != nullptr,
              "epending-storm: create non-resident sibling");
        Slab* s2 = r_extra.slab_alloc ? r_extra.slab_alloc->slab : nullptr;
        // Ensure h_s2_nr landed on s2 or test directly on s2 by making h_extra resident then destroying it without Evict.
        if (s2) {
            HeapRecord h_s2_b{};
            ResourceRecord r_s2_b{};
            // Fill s1 so next alloc definitely goes to s2 if needed, or just use h_extra + h_s2_nr if on same slab.
            if (r_s2_nr.slab_alloc->slab != s2) {
                // Evict s1 temporarily so h_s2_b lands on s2.
                D3D12DDI_HANDLE_AND_TYPE ev1[2]{{&h[2], D3D12DDI_HT_HEAP}, {&h[3], D3D12DDI_HT_HEAP}};
                check(prepare_residency_evict(env.ctx, 2, ev1, out_kmt, 4, &plan) == S_OK, "epending-storm: evict s1");
                finish_residency_evict(env.ctx, plan.token, S_OK);
                check(env.create_tex(&h_s2_b, &r_s2_b, DXGI_FORMAT_BC7_UNORM, 1,
                                     D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE, 0, 65536, 65536) == S_OK &&
                          r_s2_b.slab_alloc && r_s2_b.slab_alloc->slab == s2,
                      "epending-storm: create non-resident sibling on slab 2");
            }
            D3D12DDI_HANDLE_AND_TYPE o_ex{&h_extra, D3D12DDI_HT_HEAP};
            check(prepare_residency_make(env.ctx, 1, &o_ex, pq, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 1,
                  "epending-storm: MakeResident h_extra on slab 2");
            finish_residency_make(env.ctx, plan.token, S_OK, pq, 0);
            const uint32_t ev2_before = env.shell.evict_slab_calls.load();
            g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_extra}, {&r_extra});
            check(!s2->virgin_hold && s2->kernel_residency_refs == 0 && s2->ever_evicted &&
                      s2->acquire_ready.load() == 0 && env.shell.evict_slab_calls.load() == ev2_before + 1,
                  "epending-storm: destroy-without-Evict on slab 2 triggered maybe_evict_idle_slab_locked -> ever_evicted=true");
            if (r_s2_b.slab_alloc) g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_s2_b}, {&r_s2_b});
        } else {
            g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_extra}, {&r_extra});
        }
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_s2_nr}, {&r_s2_nr});
        for (int i = 0; i < 8; ++i) {
            if (i == 1) continue;
            g_core.pfnDestroyHeapAndResource({env.ctx}, {&h[i]}, {&r[i]});
        }
        uint32_t live = 99;
        check(destroy_device_context(env.ctx, &live) == S_OK && live == 0,
              "epending-storm: teardown live==0");
        check(env.shell.free_calls.load() == env.shell.alloc_calls.load(),
              "epending-storm: all slabs freed (%u/%u)",
              env.shell.free_calls.load(), env.shell.alloc_calls.load());
    }
}

// ---- residency transactions: heap blocks, allocation failures, and a model of the counts ------------------------
// One environment with slab children and dedicated textures, for the three cases below. A 256 KiB slab with a 64 KiB
// item holds four children, so a batch can span several slabs.
struct ResidencyEnv {
    static constexpr unsigned kChildren = 12;
    static constexpr unsigned kDedicated = 2;
    TestEnv env;
    HeapRecord h[kChildren + kDedicated]{};
    ResourceRecord r[kChildren + kDedicated]{};
    D3D12DDI_HANDLE_AND_TYPE object[kChildren + kDedicated]{};
    const D3D12DDI_HRTPAGINGQUEUE pq{reinterpret_cast<HANDLE>(uintptr_t{0x9030})};
    bool ok = false;

    explicit ResidencyEnv(const char* who) {
        env.init(256 * 1024, 65536, 1, true);
        ok = true;
        for (unsigned i = 0; i < kChildren + kDedicated; ++i) {
            const bool child = i < kChildren;
            const uint64_t bytes = child ? 65536u : 131072u;
            if (env.create_tex(&h[i], &r[i], DXGI_FORMAT_BC7_UNORM, 1,
                               D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE, 0, bytes, 65536) != S_OK ||
                child != (r[i].slab_alloc != nullptr)) {
                check(false, "%s: object %u is not the wanted kind", who, i);
                ok = false;
                return;
            }
            object[i] = {&h[i], D3D12DDI_HT_HEAP};
        }
    }
    ~ResidencyEnv() {
        for (unsigned i = 0; i < kChildren + kDedicated; ++i)
            g_core.pfnDestroyHeapAndResource({env.ctx}, {&h[i]}, {&r[i]});
        uint32_t live = 99;
        destroy_device_context(env.ctx, &live);
    }
    ResidencyEnv(const ResidencyEnv&) = delete;
    ResidencyEnv& operator=(const ResidencyEnv&) = delete;

    HRESULT make(const D3D12DDI_HANDLE_AND_TYPE* objects, UINT n, D3DKMT_HANDLE* out, UINT cap, ResidencyPlan* plan) {
        return prepare_residency_make(env.ctx, n, objects, pq, out, cap, plan);
    }
    HRESULT evict(const D3D12DDI_HANDLE_AND_TYPE* objects, UINT n, D3DKMT_HANDLE* out, UINT cap, ResidencyPlan* plan) {
        return prepare_residency_evict(env.ctx, n, objects, out, cap, plan);
    }
};

// MakeResident and Evict run many times a second: a transaction takes no heap block of its own once the pool is warm.
void test_residency_allocations() {
    ResidencyEnv e("allocations");
    if (!e.ok) return;
    D3DKMT_HANDLE out[ResidencyEnv::kChildren + ResidencyEnv::kDedicated]{};
    ResidencyPlan plan{};
    const UINT cap = static_cast<UINT>(std::size(out));
    const auto round = [&](const D3D12DDI_HANDLE_AND_TYPE* objects, UINT n, unsigned long long* mk,
                           unsigned long long* ev) {
        alloc_probe::news.store(0);
        alloc_probe::counting.store(true);
        const HRESULT hm = e.make(objects, n, out, cap, &plan);
        finish_residency_make(e.env.ctx, plan.token, S_OK, e.pq, 0);
        *mk = alloc_probe::news.exchange(0);
        const HRESULT he = e.evict(objects, n, out, cap, &plan);
        finish_residency_evict(e.env.ctx, plan.token, S_OK);
        *ev = alloc_probe::news.exchange(0);
        alloc_probe::counting.store(false);
        return hm == S_OK && he == S_OK;
    };
    // The first round of a batch length lets the lists of the transaction grow to it; the second takes nothing. Each
    // round runs before its check, because an argument of check() may be read before the round that fills it.
    const auto measured = [&](const D3D12DDI_HANDLE_AND_TYPE* objects, UINT n, const char* what) {
        unsigned long long mk = 0, ev = 0;
        if (!round(objects, n, &mk, &ev)) {
            check(false, "allocations: %s does not prepare", what);
            return;
        }
        const bool done = round(objects, n, &mk, &ev);
        check(done && mk == 0 && ev == 0, "allocations: %s takes no heap block (make %llu, evict %llu)", what, mk, ev);
    };
    measured(&e.object[ResidencyEnv::kChildren], ResidencyEnv::kDedicated, "a batch without a slab child");
    measured(e.object, 4, "four slab children of one slab");
    measured(e.object, ResidencyEnv::kChildren + ResidencyEnv::kDedicated, "a mixed batch over three slabs");
}

// Whichever allocation of a transaction fails, the call fails before any residency count has changed. Each round runs
// on a pool of its own, so the first transaction of that pool meets the fault.
void test_residency_allocation_faults() {
    for (int make = 1; make >= 0; --make) {
        for (long k = 0; k < 10; ++k) {
            ResidencyEnv e("faults");
            if (!e.ok) return;
            D3DKMT_HANDLE out[ResidencyEnv::kChildren + ResidencyEnv::kDedicated]{};
            ResidencyPlan plan{};
            const UINT n = ResidencyEnv::kChildren + ResidencyEnv::kDedicated;
            const UINT cap = n;
            if (!make) {                                     // an Evict needs something to give back
                check(e.make(e.object, n, out, cap, &plan) == S_OK, "faults: priming MakeResident");
                finish_residency_make(e.env.ctx, plan.token, S_OK, e.pq, 0);
            }
            uint32_t before[ResidencyEnv::kChildren]{};
            for (unsigned i = 0; i < ResidencyEnv::kChildren; ++i) before[i] = e.r[i].slab_alloc->residency_count;
            plan = {};
            alloc_probe::fail_after.store(k);
            const HRESULT hr = make ? e.make(e.object, n, out, cap, &plan) : e.evict(e.object, n, out, cap, &plan);
            alloc_probe::fail_after.store(-1);
            if (hr == S_OK) {
                if (make) finish_residency_make(e.env.ctx, plan.token, S_OK, e.pq, 0);
                else finish_residency_evict(e.env.ctx, plan.token, S_OK);
                continue;                                    // the transaction had fewer allocations than k
            }
            bool kept = hr == E_OUTOFMEMORY && !plan.kernel_count && !plan.token && !plan.shared_slab;
            for (unsigned i = 0; i < ResidencyEnv::kChildren; ++i) {
                if (e.r[i].slab_alloc->residency_count != before[i]) kept = false;
                if (e.r[i].slab_alloc->slab->residency_in_flight) kept = false;
            }
            check(kept, "faults: %s out of memory at allocation %ld changes nothing",
                  make ? "MakeResident" : "Evict", k);
        }
    }
}

// A random sequence of MakeResident and Evict against a plain model of the counts: one count per slab child, and a
// slab's resident children are the children of that slab whose count is not zero. Injected kernel answers decide
// whether a transaction holds or rolls back.
void test_residency_model(uint32_t seed) {
    std::printf("ok    model: seed %u (pass it as the first argument to repeat this run)\n", seed);
    ResidencyEnv e("model");
    if (!e.ok) return;
    constexpr unsigned kAll = ResidencyEnv::kChildren + ResidencyEnv::kDedicated;
    uint32_t model[ResidencyEnv::kChildren]{};
    D3DKMT_HANDLE out[kAll]{};
    ResidencyPlan plan{};
    std::mt19937 rng(seed);
    const HRESULT codes[6]{S_OK, S_OK, S_OK, E_PENDING, E_OUTOFMEMORY, E_FAIL};
    unsigned mismatches = 0, tokens = 0, elided = 0;

    const auto verify = [&](int step) {
        for (unsigned i = 0; i < ResidencyEnv::kChildren && mismatches < 4; ++i) {
            if (e.r[i].slab_alloc->residency_count != model[i]) {
                check(false, "model: step %d, child %u has count %u, the model says %u", step, i,
                      e.r[i].slab_alloc->residency_count, model[i]);
                ++mismatches;
            }
        }
        for (unsigned i = 0; i < ResidencyEnv::kChildren && mismatches < 4; ++i) {
            Slab* const s = e.r[i].slab_alloc->slab;
            uint32_t want = 0;
            for (unsigned j = 0; j < ResidencyEnv::kChildren; ++j)
                if (e.r[j].slab_alloc->slab == s && model[j]) ++want;
            if (s->resident_children != want) {
                check(false, "model: step %d, a slab holds %u resident children, the model says %u", step,
                      s->resident_children, want);
                ++mismatches;
            }
        }
    };

    for (int step = 0; step < 3000 && mismatches < 4; ++step) {
        const unsigned n = 1 + rng() % 6;
        D3D12DDI_HANDLE_AND_TYPE objects[6]{};
        unsigned pick[6]{};
        for (unsigned i = 0; i < n; ++i) {
            pick[i] = rng() % kAll;
            objects[i] = e.object[pick[i]];
        }
        const bool make = (rng() & 1u) != 0;
        const HRESULT answer = codes[rng() % 6];
        const HRESULT hr = make ? e.make(objects, n, out, kAll, &plan) : e.evict(objects, n, out, kAll, &plan);
        if (hr != S_OK) {
            check(false, "model: step %d, prepare returned %08lx", step, static_cast<unsigned long>(hr));
            ++mismatches;
            break;
        }
        bool held = true;
        if (plan.token) {
            ++tokens;
            held = make ? (answer == S_OK || answer == E_PENDING) : (answer == S_OK);
            if (make) finish_residency_make(e.env.ctx, plan.token, answer, e.pq, answer == E_PENDING ? 7 : 0);
            else finish_residency_evict(e.env.ctx, plan.token, answer);
        } else {
            ++elided;                                        // no kernel call: the transaction is complete already
        }
        if (held) {
            bool seen[kAll]{};
            for (unsigned i = 0; i < n; ++i) {
                if (seen[pick[i]] || pick[i] >= ResidencyEnv::kChildren) continue;
                seen[pick[i]] = true;
                if (make) ++model[pick[i]];
                else if (model[pick[i]]) --model[pick[i]];
            }
        }
        verify(step);
    }
    check(mismatches == 0, "model: 3000 steps hold the counts (%u with a kernel call, %u elided)", tokens, elided);

    // Give everything back: no slab may keep a reference of the kernel.
    D3D12DDI_HANDLE_AND_TYPE all[kAll]{};
    for (unsigned i = 0; i < kAll; ++i) all[i] = e.object[i];
    uint32_t most = 0;
    for (unsigned i = 0; i < ResidencyEnv::kChildren; ++i) most = std::max(most, model[i]);
    for (uint32_t round = 0; round <= most; ++round) {
        if (e.evict(all, kAll, out, kAll, &plan) != S_OK) break;
        finish_residency_evict(e.env.ctx, plan.token, S_OK);
    }
    bool clean = true;
    for (unsigned i = 0; i < ResidencyEnv::kChildren; ++i) {
        if (e.r[i].slab_alloc->residency_count) clean = false;
        if (e.r[i].slab_alloc->slab->kernel_residency_refs || e.r[i].slab_alloc->slab->resident_children) clean = false;
    }
    check(clean, "model: every count and kernel reference is back at zero");
}

// Two threads whose batches share slabs: the transactions serialise and lose no residency count. Each thread makes and
// evicts its objects the same number of times, and a thread's own MakeResident stands before its Evict, so every count
// must be back at zero.
void test_residency_threads() {
    ResidencyEnv e("threads");
    if (!e.ok) return;
    constexpr unsigned kAll = ResidencyEnv::kChildren + ResidencyEnv::kDedicated;
    std::atomic<uint32_t> errs{0};
    const auto worker = [&](unsigned first) {
        D3DKMT_HANDLE out[kAll]{};
        ResidencyPlan plan{};
        for (int iter = 0; iter < 400; ++iter) {
            D3D12DDI_HANDLE_AND_TYPE objects[5]{};
            for (unsigned i = 0; i < 5; ++i) objects[i] = e.object[(first + i) % kAll];
            if (e.make(objects, 5, out, kAll, &plan) != S_OK) {
                errs.fetch_add(1);
                continue;
            }
            finish_residency_make(e.env.ctx, plan.token, S_OK, e.pq, 0);
            if (e.evict(objects, 5, out, kAll, &plan) != S_OK) {
                errs.fetch_add(1);
                continue;
            }
            finish_residency_evict(e.env.ctx, plan.token, S_OK);
        }
    };
    std::thread a(worker, 0u), b(worker, 3u);
    a.join();
    b.join();
    bool zero = true;
    for (unsigned i = 0; i < ResidencyEnv::kChildren; ++i)
        if (e.r[i].slab_alloc->residency_count || e.r[i].slab_alloc->slab->resident_children) zero = false;
    check(errs.load() == 0 && zero, "threads: two threads over shared slabs lose no count (%u refusals)", errs.load());
}

uint32_t g_sf_query_planes_calls = 0;
HRESULT APIENTRY stub_sf_query_image_planes(void*, const D3D12_RESOURCE_DESC1* desc, UINT32 capacity,
                                            UINT32* plane_count, BC250_VKD3D_IMAGE_SURFACE* planes) {
    if (!desc || !plane_count || !planes || capacity == 0) return E_INVALIDARG;
    ++g_sf_query_planes_calls;
    *plane_count = 1u;
    BC250_VKD3D_IMAGE_SURFACE& s = planes[0];
    s.SwizzleMode = 27;
    s.ResourceType = 1;
    s.ElementBytes = 4;
    s.ElementWidth = 1;
    s.ElementHeight = 1;
    s.EquationIndex = 0;
    s.TileSwizzle = 0;
    s.BlockWidth = 128;
    s.BlockHeight = 128;
    s.BlockSlices = 1;
    s.FirstMipInTail = 1;
    s.LevelCount = 1;
    s.SliceCount = 1;
    s.SliceSize = 0x10000;
    s.Levels[0].MacroBlockOffset = 0;
    s.Levels[0].Pitch = 256;
    s.Levels[0].Height = 256;
    s.Levels[0].Depth = 1;
    return S_OK;
}

// BD-639: Sampler Feedback Tier 0.9 sizing, committed creation, existing-resource sizing, and opaque layout guard.
// Exercises only the real DDI entry points: CheckResourceAllocationInfo, CreateHeapAndResource, and
// CheckExistingResourceAllocationInfo.
void test_sampler_feedback_allocation_info() {
    TestEnv env;
    env.init();
    if (!env.ctx) return;

    BC250_VKD3D_SURFACE_EQUATION eq{};
    eq.NumBits = 16;
    for (UINT32 b = 0; b < 16; ++b)
        eq.Terms[0][b] = {1, static_cast<UINT8>(b < 8 ? 0 : 1), static_cast<UINT8>(b < 8 ? b : b - 8), 0};
    check(env.ctx->surface_layouts.build(&eq, 1), "sf: surface_layouts table built for layout-guard test");
    env.ctx->funcs.AbiVersion = (1u << 16) | 14u;
    env.ctx->funcs.QueryImagePlanes = stub_sf_query_image_planes;
    g_sf_query_planes_calls = 0;

    auto make_desc = [](DXGI_FORMAT fmt, UINT w, UINT h, UINT d) {
        D3D12DDIARG_CREATERESOURCE_0088 rd{};
        rd.ResourceType = D3D12DDI_RT_TEXTURE2D;
        rd.Width = 256;
        rd.Height = 256;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = fmt;
        rd.SampleDesc = {1, 0};
        rd.Layout = D3D12DDI_TL_UNDEFINED;
        rd.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(
            D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE | D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
        rd.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_COMMON;
        rd.SamplerFeedbackMipRegion = {w, h, d};
        return rd;
    };
    auto make_committed_heap = []() {
        D3D12DDIARG_CREATEHEAP_0001 hd{};
        hd.ByteSize = UINT64_MAX;
        hd.Alignment = 0;
        hd.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
        hd.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
        hd.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
        hd.CreationNodeMask = 1;
        hd.VisibleNodeMask = 1;
        return hd;
    };

    // Active-hook control: ordinary RGBA8 texture resolves a device-dependent swizzle via QueryImagePlanes.
    {
        const D3D12DDIARG_CREATERESOURCE_0088 rgba = make_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0, 0);
        D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info{};
        const uint32_t planes_before = g_sf_query_planes_calls;
        const uint32_t info2_before = env.dev.alloc_info2_calls;
        g_core.pfnCheckResourceAllocationInfo({env.ctx}, &rgba, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &info);
        check(info.ResourceDataSize == 65536 && info.ResourceDataAlignment == 65536 &&
                  info.Layout == D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 &&
                  g_sf_query_planes_calls == planes_before + 1 && env.dev.alloc_info2_calls > info2_before,
              "sf control: RGBA8 uses GetResourceAllocationInfo2 (%u) and resolves swizzle layout 0x%x (planes %u)",
              env.dev.alloc_info2_calls - info2_before, static_cast<unsigned>(info.Layout),
              g_sf_query_planes_calls - planes_before);
    }

    const DXGI_FORMAT sf_formats[] = {
        DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE,
        DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE,
    };
    for (DXGI_FORMAT fmt : sf_formats) {
        const D3D12DDIARG_CREATERESOURCE_0088 valid = make_desc(fmt, 16, 16, 1);

        // 1. CheckResourceAllocationInfo: preserves SamplerFeedbackMipRegion and skips QueryImagePlanes.
        D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info{};
        const uint32_t info2_before = env.dev.alloc_info2_calls;
        const uint32_t planes_before = g_sf_query_planes_calls;
        g_core.pfnCheckResourceAllocationInfo({env.ctx}, &valid, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &info);
        check(info.ResourceDataSize == 65536 && info.ResourceDataAlignment == 65536 &&
                  info.Layout == D3D12DDI_TL_UNDEFINED && env.dev.alloc_info2_calls > info2_before &&
                  g_sf_query_planes_calls == planes_before,
              "sf fmt %u CheckResourceAllocationInfo: size=%llu align=%u layout=0x%x info2=%u planes=%u",
              static_cast<unsigned>(fmt), static_cast<unsigned long long>(info.ResourceDataSize),
              info.ResourceDataAlignment, static_cast<unsigned>(info.Layout),
              env.dev.alloc_info2_calls - info2_before, g_sf_query_planes_calls - planes_before);

        // 2. CreateHeapAndResource (committed NON_RT_DS_TEXTURES): sizes via Info2 and places with {16, 16, 1}.
        D3D12DDIARG_CREATEHEAP_0001 hd = make_committed_heap();
        HeapRecord h_sf{};
        ResourceRecord r_sf{};
        env.dev.last_sf_region = {};
        const uint32_t info2_create = env.dev.alloc_info2_calls;
        const HRESULT hr = g_core.pfnCreateHeapAndResource({env.ctx}, &hd, {&h_sf}, {&r_sf}, &valid, nullptr,
                                                           {nullptr}, {&r_sf});
        check(hr == S_OK && env.dev.alloc_info2_calls > info2_create &&
                  env.dev.last_sf_region.Width == 16 && env.dev.last_sf_region.Height == 16 &&
                  env.dev.last_sf_region.Depth == 1,
              "sf fmt %u CreateHeapAndResource: hr=%08lx info2=%u region={%u,%u,%u}",
              static_cast<unsigned>(fmt), static_cast<unsigned long>(hr),
              env.dev.alloc_info2_calls - info2_create, env.dev.last_sf_region.Width,
              env.dev.last_sf_region.Height, env.dev.last_sf_region.Depth);

        // 2b. Legacy initial state (CreatePlacedResource1): also forwards SamplerFeedbackMipRegion {16, 16, 1}.
        D3D12DDIARG_CREATERESOURCE_0088 valid_legacy = valid;
        valid_legacy.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_LEGACY_SHADER_RESOURCE;
        HeapRecord h_sf_leg{};
        ResourceRecord r_sf_leg{};
        env.dev.last_sf_region = {};
        const HRESULT hr_leg = g_core.pfnCreateHeapAndResource({env.ctx}, &hd, {&h_sf_leg}, {&r_sf_leg}, &valid_legacy,
                                                               nullptr, {nullptr}, {&r_sf_leg});
        check(hr_leg == S_OK && env.dev.last_sf_region.Width == 16 && env.dev.last_sf_region.Height == 16 &&
                  env.dev.last_sf_region.Depth == 1,
              "sf fmt %u CreateHeapAndResource (legacy CreatePlacedResource1): hr=%08lx region={%u,%u,%u}",
              static_cast<unsigned>(fmt), static_cast<unsigned long>(hr_leg), env.dev.last_sf_region.Width,
              env.dev.last_sf_region.Height, env.dev.last_sf_region.Depth);
        if (hr_leg == S_OK) g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_sf_leg}, {&r_sf_leg});

        // 3. CheckExistingResourceAllocationInfo: preserves region and keeps D3D12DDI_TL_UNDEFINED.
        if (hr == S_OK) {
            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 existing{};
            const uint32_t info2_ex = env.dev.alloc_info2_calls;
            const uint32_t planes_ex = g_sf_query_planes_calls;
            g_core.pfnCheckExistingResourceAllocationInfo({env.ctx}, {&r_sf}, &existing);
            check(existing.ResourceDataSize == 65536 && existing.ResourceDataAlignment == 65536 &&
                      existing.Layout == D3D12DDI_TL_UNDEFINED && env.dev.alloc_info2_calls > info2_ex &&
                      g_sf_query_planes_calls == planes_ex,
                  "sf fmt %u CheckExistingResourceAllocationInfo: size=%llu align=%u layout=0x%x info2=%u planes=%u",
                  static_cast<unsigned>(fmt), static_cast<unsigned long long>(existing.ResourceDataSize),
                  existing.ResourceDataAlignment, static_cast<unsigned>(existing.Layout),
                  env.dev.alloc_info2_calls - info2_ex, g_sf_query_planes_calls - planes_ex);

            // 3b. CheckSubresourceInfo: opaque SF texture skips QueryImagePlanes and returns zeroed info cleanly.
            D3D12DDI_SUBRESOURCE_INFO sub_info{};
            const uint32_t planes_sub = g_sf_query_planes_calls;
            const uint32_t errs_sub = env.shell.errors.load();
            g_core.pfnCheckSubresourceInfo({env.ctx}, {&r_sf}, 0, &sub_info);
            check(g_sf_query_planes_calls == planes_sub && sub_info.Offset == 0 && sub_info.RowStride == 0 &&
                      sub_info.DepthStride == 0 && env.shell.errors.load() == errs_sub,
                  "sf fmt %u CheckSubresourceInfo: skips QueryImagePlanes (planes=%u, row_stride=%llu, errs=%u)",
                  static_cast<unsigned>(fmt), g_sf_query_planes_calls - planes_sub,
                  static_cast<unsigned long long>(sub_info.RowStride), env.shell.errors.load() - errs_sub);

            g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_sf}, {&r_sf});
        }

        // 4. Negative control: zero SamplerFeedbackMipRegion {0, 0, 0} -> UINT64_MAX and E_OUTOFMEMORY (0x8007000E).
        const D3D12DDIARG_CREATERESOURCE_0088 zero_region = make_desc(fmt, 0, 0, 0);
        D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 bad_info{};
        const uint32_t info2_bad = env.dev.alloc_info2_calls;
        g_core.pfnCheckResourceAllocationInfo({env.ctx}, &zero_region, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
                                              &bad_info);
        check(bad_info.ResourceDataSize == UINT64_MAX && env.dev.alloc_info2_calls > info2_bad,
              "sf fmt %u zero-region CheckResourceAllocationInfo: UINT64_MAX (%llu) via Info2 (%u)",
              static_cast<unsigned>(fmt), static_cast<unsigned long long>(bad_info.ResourceDataSize),
              env.dev.alloc_info2_calls - info2_bad);

        HeapRecord h_bad{};
        ResourceRecord r_bad{};
        const HRESULT bad_hr = g_core.pfnCreateHeapAndResource({env.ctx}, &hd, {&h_bad}, {&r_bad}, &zero_region,
                                                               nullptr, {nullptr}, {&r_bad});
        check(bad_hr == E_OUTOFMEMORY,
              "sf fmt %u zero-region CreateHeapAndResource: fails E_OUTOFMEMORY (hr=%08lx)",
              static_cast<unsigned>(fmt), static_cast<unsigned long>(bad_hr));
        if (bad_hr == S_OK) g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_bad}, {&r_bad});
    }

    // 5. Negative control: non-SF format with non-zero SamplerFeedbackMipRegion routes through Info2 and fails cleanly
    //    (does not silently drop SamplerFeedbackMipRegion via to_desc0).
    {
        const D3D12DDIARG_CREATERESOURCE_0088 bogus = make_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 16, 16, 1);
        D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info{};
        const uint32_t info2_before = env.dev.alloc_info2_calls;
        const uint32_t planes_before = g_sf_query_planes_calls;
        g_core.pfnCheckResourceAllocationInfo({env.ctx}, &bogus, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &info);
        check(info.ResourceDataSize == UINT64_MAX && env.dev.alloc_info2_calls > info2_before &&
                  g_sf_query_planes_calls == planes_before,
              "sf negative: RGBA8 with non-zero region fails UINT64_MAX (%llu) via Info2 (%u) without planes (%u)",
              static_cast<unsigned long long>(info.ResourceDataSize), env.dev.alloc_info2_calls - info2_before,
              g_sf_query_planes_calls - planes_before);

        D3D12DDIARG_CREATEHEAP_0001 hd = make_committed_heap();
        HeapRecord h_bad{};
        ResourceRecord r_bad{};
        const HRESULT hr = g_core.pfnCreateHeapAndResource({env.ctx}, &hd, {&h_bad}, {&r_bad}, &bogus, nullptr,
                                                           {nullptr}, {&r_bad});
        check(hr == E_OUTOFMEMORY,
              "sf negative: RGBA8 with non-zero region CreateHeapAndResource fails E_OUTOFMEMORY (hr=%08lx)",
              static_cast<unsigned long>(hr));
        if (hr == S_OK) g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_bad}, {&r_bad});
    }

    uint32_t live = 99;
    check(destroy_device_context(env.ctx, &live) == S_OK && live == 0, "sf: teardown live==0");
}

} // namespace

int main(int argc, char** argv) {
    test_freelist();
    test_policy_and_eligibility();
    test_end_to_end_and_residency();
    test_residency_batches();
    test_residency_allocations();
    test_residency_allocation_faults();
    test_residency_model(argc > 1 ? static_cast<uint32_t>(std::strtoul(argv[1], nullptr, 10))
                                  : static_cast<uint32_t>(GetTickCount64()));
    test_residency_threads();
    test_compute_only_dirty_zero();
    test_concurrent_stress();
    test_audit_regressions();
    test_sampler_feedback_allocation_info();
    if (g_failures) {
        std::printf("FAIL slab-pool-test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("PASS slab-pool-test: 0 failures\n");
    return 0;
}
