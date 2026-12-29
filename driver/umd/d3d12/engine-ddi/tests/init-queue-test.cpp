// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host unit tests for the private internal DIRECT initialization queue and committed RT/DS
// temporary residency protection, using a deterministic fake GPU scheduler (no real GPU, no sleeps).
#include "internal.h"
#include "slab-pool.h"
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

using namespace engine_ddi;

namespace {

int g_failures = 0;

void check(bool ok, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", buf);
    std::fflush(stdout);
    if (!ok) ++g_failures;
}

class SchedFence final : public ID3D12Fence {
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
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return completed.load(std::memory_order_acquire); }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Signal(UINT64 v) override {
        UINT64 cur = completed.load(std::memory_order_relaxed);
        while (v > cur && !completed.compare_exchange_weak(cur, v, std::memory_order_acq_rel)) {}
        return S_OK;
    }
};

class SchedHeap final : public ID3D12Heap {
public:
    std::atomic<ULONG> refs{1};
    D3D12_HEAP_DESC desc{};
    std::atomic<uint32_t>* live_counter = nullptr;
    SchedHeap(const D3D12_HEAP_DESC& d, std::atomic<uint32_t>* counter) : desc(d), live_counter(counter) {
        if (live_counter) live_counter->fetch_add(1);
    }
    ~SchedHeap() {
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

class SchedResource final : public ID3D12Resource {
public:
    std::atomic<ULONG> refs{1};
    D3D12_RESOURCE_DESC desc{};
    ID3D12Heap* heap = nullptr;
    UINT64 offset = 0;
    std::atomic<uint32_t>* live_counter = nullptr;
    std::atomic<bool> initialized{false};
    std::atomic<uint32_t> discard_count{0};
    std::atomic<bool> used_before_init{false};
    std::atomic<uint32_t> use_count{0};
    SchedResource(const D3D12_RESOURCE_DESC& d, ID3D12Heap* h, UINT64 off, std::atomic<uint32_t>* counter)
        : desc(d), heap(h), offset(off), live_counter(counter) {
        if (live_counter) live_counter->fetch_add(1);
    }
    ~SchedResource() {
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
    D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override { return 0x200000000ull + offset; }
    HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT, UINT) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D12_BOX*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS*) override { return E_NOTIMPL; }
};

class SchedAllocator final : public ID3D12CommandAllocator {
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

struct CmdOp {
    enum Kind { Discard, CopyZero, Alias, UseRes, MarkDone } kind;
    SchedResource* res = nullptr;
    uint64_t offset = 0;
    uint64_t bytes = 0;
    std::atomic<bool>* done_flag = nullptr;
};

class SchedCmdList final : public ID3D12GraphicsCommandList {
public:
    std::atomic<ULONG> refs{1};
    D3D12_COMMAND_LIST_TYPE type;
    std::atomic<HRESULT>* fail_next_close = nullptr;
    std::vector<CmdOp> ops;
    SchedCmdList(D3D12_COMMAND_LIST_TYPE t, std::atomic<HRESULT>* fail_close = nullptr)
        : type(t), fail_next_close(fail_close) {}
    void record_use(SchedResource* r) { ops.push_back(CmdOp{CmdOp::UseRes, r, 0, 0, nullptr}); }
    void record_mark_done(std::atomic<bool>* flag) { ops.push_back(CmdOp{CmdOp::MarkDone, nullptr, 0, 0, flag}); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12CommandList) ||
            riid == __uuidof(ID3D12GraphicsCommandList)) {
            AddRef();
            *out = this;
            return S_OK;
        }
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
    HRESULT STDMETHODCALLTYPE Close() override {
        if (fail_next_close) {
            const HRESULT f = fail_next_close->exchange(S_OK, std::memory_order_acq_rel);
            if (FAILED(f)) return f;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator*, ID3D12PipelineState*) override {
        ops.clear();
        return S_OK;
    }
    void STDMETHODCALLTYPE ClearState(ID3D12PipelineState*) override {}
    void STDMETHODCALLTYPE DrawInstanced(UINT, UINT, UINT, UINT) override {}
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT, UINT, UINT, INT, UINT) override {}
    void STDMETHODCALLTYPE Dispatch(UINT, UINT, UINT) override {}
    void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource* dst, UINT64 dst_off, ID3D12Resource*, UINT64,
                                            UINT64 bytes) override {
        ops.push_back(CmdOp{CmdOp::CopyZero, static_cast<SchedResource*>(dst), dst_off, bytes, nullptr});
    }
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
    void STDMETHODCALLTYPE ResourceBarrier(UINT count, const D3D12_RESOURCE_BARRIER* barriers) override {
        for (UINT i = 0; i < count; ++i)
            if (barriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING)
                ops.push_back(CmdOp{CmdOp::Alias});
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
                                                        ID3D12Resource*, const UINT[4], UINT,
                                                        const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                         ID3D12Resource*, const FLOAT[4], UINT,
                                                         const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE DiscardResource(ID3D12Resource* res, const D3D12_DISCARD_REGION*) override {
        ops.push_back(CmdOp{CmdOp::Discard, static_cast<SchedResource*>(res), 0, 0, nullptr});
    }
    void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT) override {}
    void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT) override {}
    void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT, UINT, ID3D12Resource*,
                                            UINT64) override {}
    void STDMETHODCALLTYPE SetPredication(ID3D12Resource*, UINT64, D3D12_PREDICATION_OP) override {}
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature*, UINT, ID3D12Resource*, UINT64, ID3D12Resource*,
                                           UINT64) override {}
};

struct GpuOp {
    enum Kind { Wait, Exec, Signal } kind;
    SchedFence* fence = nullptr;
    uint64_t value = 0;
    std::vector<CmdOp> cmds;
};

struct FakeGpuScheduler;

class SchedQueue final : public ID3D12CommandQueue {
public:
    std::atomic<ULONG> refs{1};
    FakeGpuScheduler* sched = nullptr;
    D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    void* cookie = nullptr;
    std::deque<GpuOp> fifo;
    std::atomic<uint32_t> wait_calls{0};
    std::atomic<uint32_t> exec_calls{0};
    std::atomic<uint32_t> signal_calls{0};
    // Fault injection controls:
    //   fail_signal_nth: if > 0, the Nth Signal() call on this queue returns fail_signal_hr instead of queueing.
    //   drain_on_release: if false, final Release does not drain pending FIFO ops (simulates NotRetired / hung GPU).
    uint32_t fail_signal_nth = 0;
    HRESULT fail_signal_hr = E_FAIL;
    bool drain_on_release = true;
    bool released = false;

    SchedQueue(FakeGpuScheduler* s, D3D12_COMMAND_LIST_TYPE t, void* c) : sched(s), type(t), cookie(c) {}
    ~SchedQueue() {
        for (auto& op : fifo) {
            if (op.fence) op.fence->Release();
        }
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override;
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
    void STDMETHODCALLTYPE ExecuteCommandLists(UINT count, ID3D12CommandList* const* lists) override;
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override;
    HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence* fence, UINT64 value) override;
    HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64* out) override {
        if (out) *out = 1000000;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64* g, UINT64* c) override {
        if (g) *g = 0;
        if (c) *c = 0;
        return S_OK;
    }
    D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override {
        D3D12_COMMAND_QUEUE_DESC d{};
        d.Type = type;
        return d;
    }
};

struct FakeGpuScheduler {
    std::mutex mu;
    std::vector<SchedQueue*> queues;
    std::vector<CmdOp> trace;
    std::atomic<uint32_t> internal_queue_creates{0};
    std::atomic<uint32_t> total_discards_executed{0};
    std::atomic<HRESULT> fail_internal_queue_create{S_OK};
    uint32_t internal_queue_fail_signal_nth = 0;
    HRESULT internal_queue_fail_signal_hr = E_FAIL;
    bool internal_queue_drain_on_release = true;

    SchedQueue* create_queue(D3D12_COMMAND_LIST_TYPE type, void* cookie, HRESULT* out_hr) {
        std::lock_guard<std::mutex> lock(mu);
        if (cookie == nullptr) {
            const HRESULT f = fail_internal_queue_create.load(std::memory_order_acquire);
            if (FAILED(f)) {
                *out_hr = f;
                return nullptr;
            }
        }
        auto* q = new SchedQueue(this, type, cookie);
        q->AddRef();
        if (cookie == nullptr) {
            internal_queue_creates.fetch_add(1, std::memory_order_relaxed);
            q->fail_signal_nth = internal_queue_fail_signal_nth;
            q->fail_signal_hr = internal_queue_fail_signal_hr;
            q->drain_on_release = internal_queue_drain_on_release;
        }
        queues.push_back(q);
        *out_hr = S_OK;
        return q;
    }

    bool step_locked() {
        bool progress = false;
        for (SchedQueue* q : queues) {
            while (!q->fifo.empty()) {
                GpuOp& front = q->fifo.front();
                if (front.kind == GpuOp::Wait) {
                    if (front.fence->GetCompletedValue() < front.value) break;
                    front.fence->Release();
                    q->fifo.pop_front();
                    progress = true;
                } else if (front.kind == GpuOp::Exec) {
                    for (const CmdOp& cmd : front.cmds) {
                        trace.push_back(cmd);
                        if (cmd.kind == CmdOp::Discard && cmd.res) {
                            cmd.res->initialized.store(true, std::memory_order_release);
                            cmd.res->discard_count.fetch_add(1, std::memory_order_relaxed);
                            total_discards_executed.fetch_add(1, std::memory_order_relaxed);
                        } else if (cmd.kind == CmdOp::UseRes && cmd.res) {
                            cmd.res->use_count.fetch_add(1, std::memory_order_relaxed);
                            if (!cmd.res->initialized.load(std::memory_order_acquire))
                                cmd.res->used_before_init.store(true, std::memory_order_release);
                        } else if (cmd.kind == CmdOp::MarkDone && cmd.done_flag) {
                            cmd.done_flag->store(true, std::memory_order_release);
                        }
                    }
                    q->fifo.pop_front();
                    progress = true;
                } else {
                    front.fence->Signal(front.value);
                    front.fence->Release();
                    q->fifo.pop_front();
                    progress = true;
                }
            }
        }
        return progress;
    }

    void run_to_fixed_point() {
        std::lock_guard<std::mutex> lock(mu);
        while (step_locked()) {}
    }

    ~FakeGpuScheduler() {
        for (SchedQueue* q : queues) q->Release();
    }
};

ULONG STDMETHODCALLTYPE SchedQueue::Release() {
    const ULONG r = refs.fetch_sub(1) - 1;
    if (r == 1 && !released && sched) {
        released = true;
        if (drain_on_release) sched->run_to_fixed_point();
    }
    if (r == 0) delete this;
    return r;
}

void STDMETHODCALLTYPE SchedQueue::ExecuteCommandLists(UINT count, ID3D12CommandList* const* lists) {
    exec_calls.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(sched->mu);
    for (UINT i = 0; i < count; ++i) {
        auto* cl = static_cast<SchedCmdList*>(lists[i]);
        GpuOp op{};
        op.kind = GpuOp::Exec;
        op.cmds = cl->ops;
        fifo.push_back(std::move(op));
    }
}

HRESULT STDMETHODCALLTYPE SchedQueue::Signal(ID3D12Fence* fence, UINT64 value) {
    const uint32_t nth = signal_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    if (fail_signal_nth && nth == fail_signal_nth) return fail_signal_hr;
    auto* sf = static_cast<SchedFence*>(fence);
    sf->AddRef();
    std::lock_guard<std::mutex> lock(sched->mu);
    fifo.push_back(GpuOp{GpuOp::Signal, sf, value, {}});
    return S_OK;
}

HRESULT STDMETHODCALLTYPE SchedQueue::Wait(ID3D12Fence* fence, UINT64 value) {
    wait_calls.fetch_add(1, std::memory_order_relaxed);
    auto* sf = static_cast<SchedFence*>(fence);
    sf->AddRef();
    std::lock_guard<std::mutex> lock(sched->mu);
    fifo.push_back(GpuOp{GpuOp::Wait, sf, value, {}});
    return S_OK;
}

class SchedDevice final : public ID3D12Device10 {
public:
    std::atomic<ULONG> refs{1};
    std::atomic<uint32_t> live_heaps{0};
    std::atomic<uint32_t> live_resources{0};
    std::atomic<HRESULT> fail_next_close{S_OK};
    FakeGpuScheduler* sched = nullptr;
    uint64_t next_size = 65536;
    uint64_t next_align = 65536;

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
        *out = new SchedAllocator();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID,
                                                          void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID,
                                                         void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator*,
                                                ID3D12PipelineState*, REFIID, void** out) override {
        *out = new SchedCmdList(type, &fail_next_close);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE, void*, UINT) override { return E_NOTIMPL; }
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
                                                                               const D3D12_RESOURCE_DESC* descs) override {
        if (!descs) return {UINT64_MAX, 0};
        if (descs[0].Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
            return {(descs[0].Width + 65535ull) & ~65535ull, 65536};
        return {next_size, descs[0].Alignment ? descs[0].Alignment : next_align};
    }
    D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE) override { return {}; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                      const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                      const D3D12_CLEAR_VALUE*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC* d, REFIID, void** out) override {
        *out = new SchedHeap(*d, &live_heaps);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap* h, UINT64 off, const D3D12_RESOURCE_DESC* d,
                                                   D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID,
                                                   void** out) override {
        *out = new SchedResource(*d, h, off, &live_resources);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC* d, D3D12_RESOURCE_STATES,
                                                     const D3D12_CLEAR_VALUE*, REFIID, void** out) override {
        *out = new SchedResource(*d, nullptr, 0, &live_resources);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR,
                                                 HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64, D3D12_FENCE_FLAGS, REFIID, void** out) override {
        *out = new SchedFence();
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
    HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID,
                                                     void**) override { return E_NOTIMPL; }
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
                                                                D3D12_MULTIPLE_FENCE_WAIT_FLAGS, HANDLE) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetResidencyPriority(UINT, ID3D12Pageable* const*,
                                                   const D3D12_RESIDENCY_PRIORITY*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromAddress(const void*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromFileMapping(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnqueueMakeResident(D3D12_RESIDENCY_FLAGS, UINT, ID3D12Pageable* const*, ID3D12Fence*,
                                                  UINT64) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT, D3D12_COMMAND_LIST_TYPE, D3D12_COMMAND_LIST_FLAGS, REFIID,
                                                 void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession(const D3D12_PROTECTED_RESOURCE_SESSION_DESC*, REFIID,
                                                             void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource1(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateHeap1(const D3D12_HEAP_DESC*, ID3D12ProtectedResourceSession*, REFIID,
                                          void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateReservedResource1(const D3D12_RESOURCE_DESC* d, D3D12_RESOURCE_STATES,
                                                      const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                      REFIID, void** out) override {
        *out = new SchedResource(*d, nullptr, 0, &live_resources);
        return S_OK;
    }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo1(UINT, UINT n,
                                                                                const D3D12_RESOURCE_DESC*,
                                                                                D3D12_RESOURCE_ALLOCATION_INFO1* info1) override {
        if (info1 && n) std::memset(info1, 0, sizeof(*info1) * n);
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
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO* info) override {
        if (info) *info = {};
    }
    D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS STDMETHODCALLTYPE CheckDriverMatchingIdentifier(
        D3D12_SERIALIZED_DATA_TYPE, const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER*) override {
        return D3D12_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE;
    }
    HRESULT STDMETHODCALLTYPE SetBackgroundProcessingMode(D3D12_BACKGROUND_PROCESSING_MODE, D3D12_MEASUREMENTS_ACTION,
                                                          HANDLE, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AddToStateObject(const D3D12_STATE_OBJECT_DESC*, ID3D12StateObject*, REFIID,
                                               void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession1(const D3D12_PROTECTED_RESOURCE_SESSION_DESC1*, REFIID,
                                                              void**) override { return E_NOTIMPL; }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo2(UINT, UINT n,
                                                                                const D3D12_RESOURCE_DESC1* descs,
                                                                                D3D12_RESOURCE_ALLOCATION_INFO1* info1) override {
        if (info1 && n) std::memset(info1, 0, sizeof(*info1) * n);
        if (!descs || !n) return {UINT64_MAX, 0};
        if (descs[0].Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
            return {(descs[0].Width + 65535ull) & ~65535ull, 65536};
        return {next_size, descs[0].Alignment ? descs[0].Alignment : next_align};
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource2(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource1(ID3D12Heap* h, UINT64 off, const D3D12_RESOURCE_DESC1* d,
                                                    D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID,
                                                    void** out) override {
        D3D12_RESOURCE_DESC d0{d->Dimension, d->Alignment, d->Width, d->Height, d->DepthOrArraySize, d->MipLevels,
                               d->Format, d->SampleDesc, d->Layout, d->Flags};
        *out = new SchedResource(d0, h, off, &live_resources);
        return S_OK;
    }
    void STDMETHODCALLTYPE CreateSamplerFeedbackUnorderedAccessView(ID3D12Resource*, ID3D12Resource*,
                                                                    D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE GetCopyableFootprints1(const D3D12_RESOURCE_DESC1*, UINT, UINT n, UINT64,
                                                  D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layouts, UINT* rows,
                                                  UINT64* row_bytes, UINT64* total) override {
        if (layouts && n) std::memset(layouts, 0, sizeof(*layouts) * n);
        if (rows && n) std::memset(rows, 0, sizeof(*rows) * n);
        if (row_bytes && n) std::memset(row_bytes, 0, sizeof(*row_bytes) * n);
        if (total) *total = 0;
    }
    HRESULT STDMETHODCALLTYPE CreateShaderCacheSession(const D3D12_SHADER_CACHE_SESSION_DESC*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAGS,
                                                 D3D12_SHADER_CACHE_CONTROL_FLAGS) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue1(const D3D12_COMMAND_QUEUE_DESC*, REFIID, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource3(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC1*, D3D12_BARRIER_LAYOUT,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       UINT32, const DXGI_FORMAT*, REFIID, void**) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource2(ID3D12Heap* h, UINT64 off, const D3D12_RESOURCE_DESC1* d,
                                                    D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, UINT32,
                                                    const DXGI_FORMAT*, REFIID, void** out) override {
        D3D12_RESOURCE_DESC d0{d->Dimension, d->Alignment, d->Width, d->Height, d->DepthOrArraySize, d->MipLevels,
                               d->Format, d->SampleDesc, d->Layout, d->Flags};
        *out = new SchedResource(d0, h, off, &live_resources);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource2(const D3D12_RESOURCE_DESC* d, D3D12_BARRIER_LAYOUT,
                                                      const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                      UINT32, const DXGI_FORMAT*, REFIID, void** out) override {
        *out = new SchedResource(*d, nullptr, 0, &live_resources);
        return S_OK;
    }
};

struct ShellStub {
    std::mutex mu;
    std::vector<D3DKMT_HANDLE> live_allocs;
    std::atomic<uint32_t> alloc_calls{0};
    std::atomic<uint32_t> free_calls{0};
    std::atomic<uint32_t> evict_calls{0};
    std::atomic<uint32_t> evict_attempts{0};
    std::atomic<uint32_t> evict_on_freed_handle{0};
    std::atomic<D3DKMT_HANDLE> last_evict_alloc{0};
    // Fault injection for stub_evict: when >= 0, succeed this many single-step evicts then return E_FAIL.
    std::atomic<int32_t> evict_succeed_budget{-1};
    std::atomic<uint32_t> errors{0};
    std::atomic<bool> lost{false};
    std::atomic<uint32_t> next_handle{0x200};
    std::atomic<uint64_t> next_va{0x200000000ull};
};

HRESULT APIENTRY stub_evict(void* cookie, D3DKMT_HANDLE allocation, uint32_t count) {
    auto* s = static_cast<ShellStub*>(cookie);
    if (!s || !allocation || !count) return E_INVALIDARG;
    {
        std::lock_guard<std::mutex> lock(s->mu);
        if (std::find(s->live_allocs.begin(), s->live_allocs.end(), allocation) == s->live_allocs.end())
            s->evict_on_freed_handle.fetch_add(1);
    }
    for (uint32_t i = 0; i < count; ++i) {
        s->evict_attempts.fetch_add(1);
        int32_t budget = s->evict_succeed_budget.load(std::memory_order_acquire);
        if (budget >= 0) {
            if (budget == 0) return E_FAIL;
            s->evict_succeed_budget.fetch_sub(1, std::memory_order_acq_rel);
        }
        s->evict_calls.fetch_add(1);
        s->last_evict_alloc.store(allocation);
    }
    return S_OK;
}

HRESULT APIENTRY stub_allocate(void* shell, const MemoryRequest* req, ImportedMemory* out) {
    auto* s = static_cast<ShellStub*>(shell);
    s->alloc_calls.fetch_add(1);
    const uint64_t a = req->alignment ? req->alignment : 65536;
    uint64_t va = s->next_va.fetch_add(req->byte_size + a);
    va = (va + a - 1) & ~(a - 1);
    const D3DKMT_HANDLE h = s->next_handle.fetch_add(1);
    {
        std::lock_guard<std::mutex> lock(s->mu);
        s->live_allocs.push_back(h);
    }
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

HRESULT APIENTRY stub_free(void* shell, const ImportedMemory* mem) {
    auto* s = static_cast<ShellStub*>(shell);
    s->free_calls.fetch_add(1);
    if (mem) {
        std::lock_guard<std::mutex> lock(s->mu);
        auto it = std::find(s->live_allocs.begin(), s->live_allocs.end(), mem->allocation);
        if (it != s->live_allocs.end()) s->live_allocs.erase(it);
    }
    return S_OK;
}
void APIENTRY stub_device_error(void* shell, HRESULT) { static_cast<ShellStub*>(shell)->errors.fetch_add(1); }
void APIENTRY stub_list_error(void*, D3D12DDI_HRTCOMMANDLIST, HRESULT) {}
BOOL APIENTRY stub_device_lost(void* shell) { return static_cast<ShellStub*>(shell)->lost.load() ? TRUE : FALSE; }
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
HRESULT APIENTRY stub_create_queue(void* dev, const BC250_VKD3D_COMMAND_QUEUE_DESC* desc, void* cookie, REFIID,
                                   void** out) {
    auto* sd = static_cast<SchedDevice*>(dev);
    HRESULT hr = S_OK;
    SchedQueue* q = sd->sched->create_queue(static_cast<D3D12_COMMAND_LIST_TYPE>(desc->Type), cookie, &hr);
    if (FAILED(hr)) return hr;
    *out = q;
    return S_OK;
}

DeviceContext* g_active_ctx = nullptr;
DeviceContext* APIENTRY test_resolve(D3D12DDI_HDEVICE h) {
    return h.pDrvPrivate ? static_cast<DeviceContext*>(h.pDrvPrivate) : g_active_ctx;
}

D3D12DDI_DEVICE_FUNCS_CORE_0088 g_core{};
bool g_tables_filled = false;

struct TestEnv {
    FakeGpuScheduler sched;
    SchedDevice dev;
    ShellStub shell;
    BC250_VKD3D_ENGINE_FUNCS funcs{};
    DeviceContext* ctx = nullptr;

    void init(bool enable_slab, bool enable_evict_hook = true, bool two_phase = true) {
        dev.sched = &sched;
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
            check(fill_device_core(&g_core, sizeof(g_core), &fi) == S_OK, "fill_device_core S_OK");
            g_tables_filled = true;
        }
        g_active_ctx = ctx;

        ReleasePolicy rp{sizeof(ReleasePolicy), two_phase ? 1u : 0u};
        check(set_release_policy(ctx, &rp) == S_OK, "set_release_policy");

        if (enable_evict_hook)
            check(set_residency_evict_hook(ctx, stub_evict, &shell) == S_OK, "set_residency_evict_hook S_OK");

        if (enable_slab) {
            SlabPoolPolicy sp{sizeof(SlabPoolPolicy), 1, 256 * 1024, 65536, 0, 0,
                              enable_evict_hook ? &shell : nullptr, enable_evict_hook ? stub_evict : nullptr};
            check(set_slab_pool_policy(ctx, &sp) == S_OK, "set_slab_pool_policy S_OK");
        }
    }

    HRESULT create_tex(HeapRecord* h_mem, ResourceRecord* r_mem, bool is_rt, uint64_t byte_size = 65536) {
        dev.next_size = byte_size;
        dev.next_align = 65536;
        D3D12DDIARG_CREATEHEAP_0001 hd{};
        hd.ByteSize = byte_size;
        hd.Alignment = 0;
        hd.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
        hd.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
        UINT hflags = is_rt ? D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES : D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
#if defined(D3D12DDI_BUILD_VERSION_0119)
        hflags |= D3D12DDI_HEAP_FLAG_0115_IMPLICIT;
#endif
        hd.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(hflags);
        hd.CreationNodeMask = 1;
        hd.VisibleNodeMask = 1;

        D3D12DDIARG_CREATERESOURCE_0088 rd{};
        rd.ResourceType = D3D12DDI_RT_TEXTURE2D;
        rd.Width = 128;
        rd.Height = 128;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 2;
        rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rd.SampleDesc = {1, 0};
        rd.Layout = D3D12DDI_TL_UNDEFINED;
        rd.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(
            D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
            (is_rt ? D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET : 0));
        rd.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_COMMON;

        D3D12DDI_HHEAP hh{h_mem};
        D3D12DDI_HRESOURCE hr_h{r_mem};
        D3D12DDI_HRTRESOURCE rt{r_mem};
        return g_core.pfnCreateHeapAndResource({ctx}, &hd, hh, rt, &rd, nullptr, {nullptr}, hr_h);
    }

    HRESULT create_rt(HeapRecord* h_mem, ResourceRecord* r_mem, uint64_t byte_size = 65536) {
        return create_tex(h_mem, r_mem, true, byte_size);
    }

    void init_list(CommandListRecord* rec, D3D12_COMMAND_LIST_TYPE type, SchedCmdList** out_engine) {
        auto* cl = new SchedCmdList(type);
        *out_engine = cl;
        rec->h = {Tag::CommandList, 0, cl, ctx};
        rec->type = type;
        rec->table = type == D3D12_COMMAND_LIST_TYPE_COMPUTE ? kComputeListTable : kGraphicsListTable;
    }

    void teardown_list(CommandListRecord& rec) {
        if (rec.h.engine) {
            rec.h.engine->Release();
            rec.h.engine = nullptr;
        }
        rec.h.tag = Tag::Poisoned;
    }

    void check_clean_teardown(const char* tag) {
        uint32_t live = 99;
        const HRESULT hr = destroy_device_context(ctx, &live);
        check(hr == S_OK && live == 0, "%s: destroy_device_context S_OK && live==0 (hr=%08lx live=%u)",
              tag, static_cast<unsigned long>(hr), live);
        check(shell.alloc_calls.load() == shell.free_calls.load() &&
                  shell.evict_on_freed_handle.load() == 0 &&
                  dev.live_heaps.load() == 0 && dev.live_resources.load() == 0,
              "%s: memory/COM balance (alloc=%u free=%u bad_evict=%u heaps=%u res=%u)", tag,
              shell.alloc_calls.load(), shell.free_calls.load(), shell.evict_on_freed_handle.load(),
              dev.live_heaps.load(), dev.live_resources.load());
        ctx = nullptr;
    }
};

// ---- 1. Deterministic Fake GPU Scheduler Ordering & Anti-Deadlock ---------------------------------------------

void test_order_control() {
    TestEnv env;
    env.init(false);
    int c1 = 1, c2 = 2;
    EngineQueue *dq = nullptr, *cq = nullptr;
    BC250_VKD3D_COMMAND_QUEUE_DESC ddesc{sizeof(ddesc), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
    BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
    check(create_engine_queue(env.ctx, &ddesc, &c1, &dq) == S_OK && dq != nullptr, "control: create DIRECT");
    check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "control: create COMPUTE");
    if (!dq || !cq) return;

    auto* app_fence = new SchedFence();
    HeapRecord h{};
    ResourceRecord r{};
    check(env.create_rt(&h, &r, 131072) == S_OK, "control: create dedicated RT");
    auto* rt = static_cast<SchedResource*>(r.h.engine);
    if (!rt) { app_fence->Release(); return; }

    std::atomic<bool> comp_done{false}, dir_done{false};
    SchedCmdList *c_cl = nullptr, *d_cl = nullptr;
    CommandListRecord c_rec{}, d_rec{};
    env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
    env.init_list(&d_rec, D3D12_COMMAND_LIST_TYPE_DIRECT, &d_cl);
    c_cl->record_mark_done(&comp_done);
    d_cl->record_use(rt);
    d_cl->record_mark_done(&dir_done);

    D3D12DDI_HCOMMANDLIST clist{&c_rec};
    D3D12DDI_HCOMMANDLIST dlist{&d_rec};
    bool ne = false;
    check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK && !ne, "control: execute COMPUTE");
    cq->queue->Signal(app_fence, 1);
    dq->queue->Wait(app_fence, 1);
    check(execute_command_lists_mode(dq, 1, &dlist, false, &ne) == S_OK && !ne, "control: execute DIRECT");

    // Steady-state zero extra waits: a second execute with no new RTs adds 0 Wait calls.
    auto* dq_s = static_cast<SchedQueue*>(dq->queue);
    auto* cq_s = static_cast<SchedQueue*>(cq->queue);
    const uint32_t dw_before = dq_s->wait_calls.load();
    const uint32_t cw_before = cq_s->wait_calls.load();
    check(execute_command_lists_mode(dq, 1, &dlist, false, &ne) == S_OK && !ne, "control: steady-state DIRECT");
    check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK && !ne, "control: steady-state COMPUTE");
    check(dq_s->wait_calls.load() == dw_before && cq_s->wait_calls.load() == cw_before,
          "control: steady-state executes issue 0 init_fence waits");

    env.sched.run_to_fixed_point();
    check(comp_done.load() && dir_done.load() && rt->initialized.load() && !rt->used_before_init.load(),
          "control: both queues complete and RT initialized before use");
    check(env.sched.internal_queue_creates.load() == 1, "control: single private internal DIRECT queue created");

    env.teardown_list(c_rec);
    env.teardown_list(d_rec);
    app_fence->Release();
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
    check(destroy_engine_queue(cq) == QueueClose::Retired, "control: destroy COMPUTE");
    check(destroy_engine_queue(dq) == QueueClose::Retired, "control: destroy DIRECT");
    env.check_clean_teardown("control");
}

void test_order_target(bool use_slab) {
    const char* tag = use_slab ? "target-slab" : "target-dedicated";
    TestEnv env;
    env.init(use_slab);
    int c1 = 1, c2 = 2;
    EngineQueue *dq = nullptr, *cq = nullptr;
    BC250_VKD3D_COMMAND_QUEUE_DESC ddesc{sizeof(ddesc), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
    BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
    check(create_engine_queue(env.ctx, &ddesc, &c1, &dq) == S_OK && dq != nullptr, "%s: create DIRECT", tag);
    check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "%s: create COMPUTE", tag);
    if (!dq || !cq) return;

    auto* app_fence = new SchedFence();
    dq->queue->Wait(app_fence, 1);

    HeapRecord h{};
    ResourceRecord r{};
    check(env.create_rt(&h, &r, use_slab ? 65536 : 131072) == S_OK, "%s: create RT", tag);
    if (use_slab) check(r.slab_alloc != nullptr, "%s: RT is slab-suballocated", tag);
    else check(r.slab_alloc == nullptr, "%s: RT is dedicated", tag);
    auto* rt = static_cast<SchedResource*>(r.h.engine);
    if (!rt) { app_fence->Release(); return; }

    std::atomic<bool> comp_done{false}, dir_done{false};
    SchedCmdList *c_cl = nullptr, *d_cl = nullptr;
    CommandListRecord c_rec{}, d_rec{};
    env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
    env.init_list(&d_rec, D3D12_COMMAND_LIST_TYPE_DIRECT, &d_cl);
    c_cl->record_mark_done(&comp_done);
    d_cl->record_use(rt);
    d_cl->record_mark_done(&dir_done);

    D3D12DDI_HCOMMANDLIST clist{&c_rec};
    D3D12DDI_HCOMMANDLIST dlist{&d_rec};
    bool ne = false;
    check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK && !ne, "%s: execute COMPUTE (no borrow)", tag);
    cq->queue->Signal(app_fence, 1);
    check(execute_command_lists_mode(dq, 1, &dlist, false, &ne) == S_OK && !ne, "%s: execute DIRECT", tag);

    env.sched.run_to_fixed_point();
    check(comp_done.load() && dir_done.load() && rt->initialized.load() && !rt->used_before_init.load(),
          "%s: no deadlock; COMPUTE(%d) and DIRECT(%d) complete, RT initialized(%d) before use",
          tag, int(comp_done.load()), int(dir_done.load()), int(rt->initialized.load()));
    check(env.sched.internal_queue_creates.load() == 1, "%s: single private DIRECT init queue", tag);

    env.teardown_list(c_rec);
    env.teardown_list(d_rec);
    app_fence->Release();
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
    check(destroy_engine_queue(cq) == QueueClose::Retired, "%s: destroy COMPUTE", tag);
    check(destroy_engine_queue(dq) == QueueClose::Retired, "%s: destroy DIRECT", tag);
    env.check_clean_teardown(tag);
}

void test_direct_flushed_behind_wait_unrelated_compute() {
    TestEnv env;
    env.init(false);
    int c1 = 1, c2 = 2;
    EngineQueue *dq = nullptr, *cq = nullptr;
    BC250_VKD3D_COMMAND_QUEUE_DESC ddesc{sizeof(ddesc), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
    BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
    check(create_engine_queue(env.ctx, &ddesc, &c1, &dq) == S_OK && dq != nullptr, "direct-first: create DIRECT");
    check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "direct-first: create COMPUTE");
    if (!dq || !cq) return;

    auto* app_fence = new SchedFence();
    dq->queue->Wait(app_fence, 1);

    HeapRecord h{};
    ResourceRecord r{};
    check(env.create_rt(&h, &r, 131072) == S_OK, "direct-first: create dedicated RT");
    auto* rt = static_cast<SchedResource*>(r.h.engine);
    if (!rt) { app_fence->Release(); return; }

    std::atomic<bool> comp_done{false}, dir_done{false};
    SchedCmdList *c_cl = nullptr, *d_cl = nullptr;
    CommandListRecord c_rec{}, d_rec{};
    env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
    env.init_list(&d_rec, D3D12_COMMAND_LIST_TYPE_DIRECT, &d_cl);
    d_cl->record_use(rt);
    d_cl->record_mark_done(&dir_done);
    c_cl->record_mark_done(&comp_done);

    D3D12DDI_HCOMMANDLIST dlist{&d_rec};
    D3D12DDI_HCOMMANDLIST clist{&c_rec};
    bool ne = false;
    check(execute_command_lists_mode(dq, 1, &dlist, false, &ne) == S_OK && !ne, "direct-first: execute DIRECT");
    check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK && !ne, "direct-first: execute COMPUTE");
    cq->queue->Signal(app_fence, 1);

    env.sched.run_to_fixed_point();
    check(comp_done.load() && dir_done.load() && rt->initialized.load() && !rt->used_before_init.load(),
          "direct-first: unrelated COMPUTE(%d) unblocks DIRECT(%d) and RT initialized(%d)",
          int(comp_done.load()), int(dir_done.load()), int(rt->initialized.load()));

    env.teardown_list(c_rec);
    env.teardown_list(d_rec);
    app_fence->Release();
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
    check(destroy_engine_queue(cq) == QueueClose::Retired, "direct-first: destroy COMPUTE");
    check(destroy_engine_queue(dq) == QueueClose::Retired, "direct-first: destroy DIRECT");
    env.check_clean_teardown("direct-first");
}

void test_compute_uses_new_rt_while_direct_blocked() {
    TestEnv env;
    env.init(false);
    int c1 = 1, c2 = 2;
    EngineQueue *dq = nullptr, *cq = nullptr;
    BC250_VKD3D_COMMAND_QUEUE_DESC ddesc{sizeof(ddesc), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
    BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
    check(create_engine_queue(env.ctx, &ddesc, &c1, &dq) == S_OK && dq != nullptr, "compute-rt: create DIRECT");
    check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "compute-rt: create COMPUTE");
    if (!dq || !cq) return;

    auto* app_fence = new SchedFence();
    dq->queue->Wait(app_fence, 1);

    HeapRecord h{};
    ResourceRecord r{};
    check(env.create_rt(&h, &r, 131072) == S_OK, "compute-rt: create dedicated RT");
    auto* rt = static_cast<SchedResource*>(r.h.engine);
    if (!rt) { app_fence->Release(); return; }

    std::atomic<bool> comp_done{false};
    SchedCmdList* c_cl = nullptr;
    CommandListRecord c_rec{};
    env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
    c_cl->record_use(rt);
    c_cl->record_mark_done(&comp_done);

    D3D12DDI_HCOMMANDLIST clist{&c_rec};
    bool ne = false;
    check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK && !ne, "compute-rt: execute COMPUTE");
    cq->queue->Signal(app_fence, 1);

    env.sched.run_to_fixed_point();
    check(comp_done.load() && rt->initialized.load() && !rt->used_before_init.load() && rt->use_count.load() == 1,
          "compute-rt: COMPUTE(%d) uses initialized RT(%d, used_before_init=%d) while DIRECT blocked",
          int(comp_done.load()), int(rt->initialized.load()), int(rt->used_before_init.load()));

    env.teardown_list(c_rec);
    app_fence->Release();
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
    check(destroy_engine_queue(cq) == QueueClose::Retired, "compute-rt: destroy COMPUTE");
    check(destroy_engine_queue(dq) == QueueClose::Retired, "compute-rt: destroy DIRECT");
    env.check_clean_teardown("compute-rt");
}

void test_bindless_implicit_use_sees_initialized_rt(bool use_slab) {
    const char* tag = use_slab ? "bindless-slab" : "bindless-dedicated";
    TestEnv env;
    env.init(use_slab);
    int c2 = 2;
    EngineQueue* cq = nullptr;
    BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
    check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "%s: create COMPUTE-only", tag);
    if (!cq) return;

    HeapRecord h{};
    ResourceRecord r{};
    check(env.create_rt(&h, &r, use_slab ? 65536 : 131072) == S_OK, "%s: create RT", tag);
    if (use_slab) check(r.slab_alloc != nullptr, "%s: RT is slab-suballocated", tag);
    else check(r.slab_alloc == nullptr, "%s: RT is dedicated", tag);
    auto* rt = static_cast<SchedResource*>(r.h.engine);
    if (!rt) return;

    std::atomic<bool> comp_done{false};
    SchedCmdList* c_cl = nullptr;
    CommandListRecord c_rec{};
    env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
    c_cl->record_use(rt);
    c_cl->record_mark_done(&comp_done);

    D3D12DDI_HCOMMANDLIST clist{&c_rec};
    bool ne = false;
    check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK && !ne, "%s: execute COMPUTE", tag);

    env.sched.run_to_fixed_point();
    check(comp_done.load() && rt->initialized.load() && !rt->used_before_init.load() && rt->use_count.load() == 1,
          "%s: bindless COMPUTE(%d) sees initialized RT(%d, used_before_init=%d) with no app DIRECT queue",
          tag, int(comp_done.load()), int(rt->initialized.load()), int(rt->used_before_init.load()));

    env.teardown_list(c_rec);
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
    check(destroy_engine_queue(cq) == QueueClose::Retired, "%s: destroy COMPUTE", tag);
    env.check_clean_teardown(tag);
}

// ---- 2. Concurrent 2-Thread First-Flush -----------------------------------------------------------------------

void test_concurrent_two_thread_first_flush() {
    TestEnv env;
    env.init(false);
    int c1 = 1, c2 = 2;
    EngineQueue *dq = nullptr, *cq = nullptr;
    BC250_VKD3D_COMMAND_QUEUE_DESC ddesc{sizeof(ddesc), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
    BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
    check(create_engine_queue(env.ctx, &ddesc, &c1, &dq) == S_OK && dq != nullptr, "concurrent-flush: DIRECT");
    check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "concurrent-flush: COMPUTE");
    if (!dq || !cq) return;

    HeapRecord h{};
    ResourceRecord r{};
    check(env.create_rt(&h, &r, 131072) == S_OK, "concurrent-flush: create RT");
    auto* rt = static_cast<SchedResource*>(r.h.engine);
    if (!rt) return;

    std::atomic<bool> d_done{false}, c_done{false};
    SchedCmdList *d_cl = nullptr, *c_cl = nullptr;
    CommandListRecord d_rec{}, c_rec{};
    env.init_list(&d_rec, D3D12_COMMAND_LIST_TYPE_DIRECT, &d_cl);
    env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
    d_cl->record_use(rt);
    d_cl->record_mark_done(&d_done);
    c_cl->record_use(rt);
    c_cl->record_mark_done(&c_done);

    std::atomic<uint32_t> ready{0};
    std::atomic<bool> go{false};
    std::atomic<HRESULT> hr_d{E_FAIL}, hr_c{E_FAIL};
    std::thread t1([&] {
        ready.fetch_add(1, std::memory_order_acq_rel);
        while (!go.load(std::memory_order_acquire)) {}
        D3D12DDI_HCOMMANDLIST dl{&d_rec};
        bool ne = false;
        hr_d.store(execute_command_lists_mode(dq, 1, &dl, false, &ne));
    });
    std::thread t2([&] {
        ready.fetch_add(1, std::memory_order_acq_rel);
        while (!go.load(std::memory_order_acquire)) {}
        D3D12DDI_HCOMMANDLIST cl{&c_rec};
        bool ne = false;
        hr_c.store(execute_command_lists_mode(cq, 1, &cl, false, &ne));
    });
    while (ready.load(std::memory_order_acquire) < 2) {}
    go.store(true, std::memory_order_release);
    t1.join();
    t2.join();

    check(hr_d.load() == S_OK && hr_c.load() == S_OK, "concurrent-flush: both threads returned S_OK");
    check(env.sched.internal_queue_creates.load() == 1,
          "concurrent-flush: CreateCommandQueue(nullptr) called exactly once (got %u)",
          env.sched.internal_queue_creates.load());
    env.sched.run_to_fixed_point();
    check(d_done.load() && c_done.load() && rt->initialized.load() && !rt->used_before_init.load(),
          "concurrent-flush: both queues saw initialized RT");

    env.teardown_list(d_rec);
    env.teardown_list(c_rec);
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
    check(destroy_engine_queue(cq) == QueueClose::Retired, "concurrent-flush: destroy COMPUTE");
    check(destroy_engine_queue(dq) == QueueClose::Retired, "concurrent-flush: destroy DIRECT");
    env.check_clean_teardown("concurrent-flush");
}

// ---- 3. All 4 Destroy / Lifetime Cases ------------------------------------------------------------------------

void test_lifetime_cases() {
    // (a) Destroy before record (kInitQueued): cancels cleanly, never creates private init_queue.
    {
        TestEnv env;
        env.init(true);
        HeapRecord h_ded{}, h_sl{};
        ResourceRecord r_ded{}, r_sl{};
        check(env.create_rt(&h_ded, &r_ded, 131072) == S_OK && r_ded.slab_alloc == nullptr,
              "life-a: create dedicated RT");
        check(env.create_rt(&h_sl, &r_sl, 65536) == S_OK && r_sl.slab_alloc != nullptr, "life-a: create slab RT");
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_ded}, {&r_ded});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_sl}, {&r_sl});
        check(!env.ctx->init_pending.load() && env.ctx->init_head == nullptr &&
                  env.sched.internal_queue_creates.load() == 0,
              "life-a: cancelled before record; init_queue never created");
        env.check_clean_teardown("life-a");
    }

    // (b) Destroy after submit while c->init_queue is stalled (kInitRecorded): retained until init_queue retires.
    {
        TestEnv env;
        env.init(true);
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "life-b: create COMPUTE");
        if (!cq) return;

        HeapRecord h_ded{}, h_sl{};
        ResourceRecord r_ded{}, r_sl{};
        check(env.create_rt(&h_ded, &r_ded, 131072) == S_OK && r_ded.slab_alloc == nullptr,
              "life-b: create dedicated RT");
        check(env.create_rt(&h_sl, &r_sl, 65536) == S_OK && r_sl.slab_alloc != nullptr, "life-b: create slab RT");
        Slab* slab = r_sl.slab_alloc ? r_sl.slab_alloc->slab : nullptr;

        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "life-b: flush onto stalled init_queue");

        // Destroy both RTs while init_queue has NOT completed yet.
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_ded}, {&r_ded});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_sl}, {&r_sl});
        env.ctx->process_retired();
        check(env.shell.free_calls.load() == 0 && env.dev.live_resources.load() >= 2 &&
                  slab != nullptr && slab->live_children > 0,
              "life-b: stalled init_queue retains dedicated RT (free=%u res=%u) and slab child (live_children=%u)",
              env.shell.free_calls.load(), env.dev.live_resources.load(), slab ? slab->live_children : 0u);

        // Now complete init_queue and retire two-phase nodes.
        env.sched.run_to_fixed_point();
        env.ctx->process_retired();
        env.ctx->process_retired();
        check(env.shell.free_calls.load() == env.shell.alloc_calls.load(),
              "life-b: all backings freed after init_queue retirement (%u/%u)",
              env.shell.free_calls.load(), env.shell.alloc_calls.load());

        env.teardown_list(c_rec);
        check(destroy_engine_queue(cq) == QueueClose::Retired, "life-b: destroy COMPUTE");
        env.check_clean_teardown("life-b");
    }

    // (c) Destroy after Signal(init_fence) failure: batch submitted on init_queue, retained until retirement.
    {
        TestEnv env;
        env.init(false);
        env.sched.internal_queue_fail_signal_nth = 2; // 1st Signal = retirement fence, 2nd Signal = init_fence
        env.sched.internal_queue_fail_signal_hr = E_FAIL;
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "life-c: create COMPUTE");
        if (!cq) return;

        HeapRecord h{};
        ResourceRecord r{};
        check(env.create_rt(&h, &r, 131072) == S_OK, "life-c: create dedicated RT");
        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == E_FAIL, "life-c: Signal(init_fence) fails");
        auto* cq_s = static_cast<SchedQueue*>(cq->queue);
        check(env.ctx->init_value.load() == 0 && cq_s->wait_calls.load() == 0,
              "life-c: init_value stays 0 and COMPUTE issued 0 waits");

        // Destroy RT while init_queue is still stalled -> must be retained until init_queue retires.
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
        env.ctx->process_retired();
        check(env.shell.free_calls.load() == 0 && env.dev.live_resources.load() == 1,
              "life-c: RT retained across Signal(init_fence) failure until init_queue retires");

        env.sched.run_to_fixed_point();
        env.ctx->process_retired();
        env.ctx->process_retired();
        env.teardown_list(c_rec);
        check(destroy_engine_queue(cq) == QueueClose::Retired, "life-c: destroy COMPUTE");
        env.check_clean_teardown("life-c");
    }

    // (d1) Premature destroy_device_context leaves init_queue intact; after all app queues closed, init_queue stays
    //      in queue_mask until destroy_device_context tears it down cleanly.
    {
        TestEnv env;
        env.init(false);
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "life-d1: create COMPUTE");
        if (!cq) return;

        HeapRecord h1{}, h2{};
        ResourceRecord r1{}, r2{};
        check(env.create_rt(&h1, &r1, 131072) == S_OK, "life-d1: create RT1");
        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "life-d1: execute 1");
        env.sched.run_to_fixed_point();
        EngineQueue* iq_before = env.ctx->init_queue.load();
        check(iq_before != nullptr, "life-d1: init_queue created");

        // Premature destroy_device_context while COMPUTE queue and RT1 are live -> S_FALSE, init_queue untouched!
        uint32_t live = 0;
        const HRESULT hr_pre = destroy_device_context(env.ctx, &live);
        check(hr_pre == S_FALSE && live > 0 && env.ctx->init_queue.load() == iq_before,
              "life-d1: premature destroy_device_context returns S_FALSE (live=%u) and leaves init_queue intact", live);

        // Prove init_queue still works for a second RT after premature teardown refusal.
        check(env.create_rt(&h2, &r2, 131072) == S_OK, "life-d1: create RT2 after premature teardown");
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "life-d1: execute 2");
        env.sched.run_to_fixed_point();

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h1}, {&r1});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h2}, {&r2});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "life-d1: destroy COMPUTE");
        // All app queues are gone, but init_queue stays registered in queue_mask until destroy_device_context.
        AcquireSRWLockShared(&env.ctx->lock);
        const bool iq_in_mask = iq_before && ((env.ctx->queue_mask >> iq_before->slot) & 1u) != 0;
        ReleaseSRWLockShared(&env.ctx->lock);
        check(iq_in_mask && env.ctx->init_queue.load() == iq_before,
              "life-d1: init_queue remains in queue_mask after all app queues close");
        env.check_clean_teardown("life-d1");
    }

    // (d2) NotRetired fail-closed on c->init_queue: destroy_device_context returns S_FALSE && live >= 1 persistently.
    {
        TestEnv env;
        env.init(false);
        env.sched.internal_queue_drain_on_release = false; // init_queue fails to complete its fence on Release
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "life-d2: create COMPUTE");
        if (!cq) return;

        HeapRecord h{};
        ResourceRecord r{};
        check(env.create_rt(&h, &r, 131072) == S_OK, "life-d2: create RT");
        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "life-d2: execute COMPUTE");
        // Complete COMPUTE's fence manually (without draining init_queue's FIFO) so app queue closes Retired while
        // init_queue stays stalled and closes NotRetired.
        static_cast<SchedQueue*>(cq->queue)->drain_on_release = false;
        static_cast<SchedFence*>(cq->fence)->Signal(cq->state.load() >> 1);
        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "life-d2: app queue closes Retired");

        uint32_t live1 = 0, live2 = 0;
        const HRESULT hr1 = destroy_device_context(env.ctx, &live1);
        check(hr1 == S_FALSE && live1 >= 1 && env.ctx->init_queue_unretired,
              "life-d2: NotRetired init_queue fails closed with S_FALSE (live=%u)", live1);
        if (hr1 == S_FALSE) {
            const HRESULT hr2 = destroy_device_context(env.ctx, &live2);
            check(hr2 == S_FALSE && live2 >= 1,
                  "life-d2: repeated destroy_device_context remains fail-closed S_FALSE (live=%u)", live2);
            env.sched.run_to_fixed_point();
        }
    }
}

// ---- 4. All Dedicated RT Residency Cases Across All 3 Hook Regimes --------------------------------------------

void test_residency_regime(const char* tag, bool enable_slab, bool enable_evict_hook) {
    D3D12DDI_HRTPAGINGQUEUE pq{reinterpret_cast<HANDLE>(uintptr_t{0x6100})};
    D3DKMT_HANDLE out_kmt[8]{};
    ResidencyPlan plan{};

    // (a) Evict before flush -> elided; evicted once on retirement (or 0 when evict hook is null).
    {
        TestEnv env;
        env.init(enable_slab, enable_evict_hook);
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "%s-a: create COMPUTE", tag);
        if (!cq) return;

        HeapRecord h{};
        ResourceRecord r{};
        check(env.create_rt(&h, &r, 131072) == S_OK && r.slab_alloc == nullptr, "%s-a: dedicated RT", tag);
        check(r.backing && r.backing->refs.load() == 2 && r.backing->init_pin != nullptr,
              "%s-a: Backing::refs==2 unchanged and init_pin attached", tag);
        const D3DKMT_HANDLE rt_alloc = r.backing ? r.backing->memory.allocation : 0;

        D3D12DDI_HANDLE_AND_TYPE obj{&h, D3D12DDI_HT_HEAP};
        check(prepare_residency_make(env.ctx, 1, &obj, pq, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 1,
              "%s-a: initial MakeResident forwarded to kernel", tag);
        finish_residency_make(env.ctx, plan.token, S_OK, pq, 0);

        check(prepare_residency_evict(env.ctx, 1, &obj, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 0 &&
                  plan.token == nullptr,
              "%s-a: Evict before flush elided", tag);

        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "%s-a: flush init", tag);
        check(env.shell.evict_calls.load() == 0, "%s-a: 0 evicts while init in flight", tag);

        env.sched.run_to_fixed_point();
        env.ctx->process_retired();
        env.ctx->process_retired();
        const uint32_t want_evicts = enable_evict_hook ? 1u : 0u;
        check(env.shell.evict_calls.load() == want_evicts &&
                  (!enable_evict_hook || env.shell.last_evict_alloc.load() == rt_alloc),
              "%s-a: deferred evict fired after retirement (got=%u want=%u)", tag,
              env.shell.evict_calls.load(), want_evicts);
        check(r.backing && r.backing->init_pin && !r.backing->init_pin->active_or_deferred.load(),
              "%s-a: steady-state active_or_deferred==false", tag);

        // Steady-state Evict now passes straight through with token==nullptr (zero lock/alloc fast path).
        check(prepare_residency_evict(env.ctx, 1, &obj, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 1 &&
                  plan.token == nullptr,
              "%s-a: post-retirement Evict takes zero-tx fast path", tag);

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "%s-a: destroy COMPUTE", tag);
        env.check_clean_teardown(tag);
    }

    // (b) Evict -> MakeResident bounce before flush -> MakeResident elided (S_OK, 0 E_PENDING), 0 evicts on retire.
    {
        TestEnv env;
        env.init(enable_slab, enable_evict_hook);
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "%s-b: create COMPUTE", tag);
        if (!cq) return;

        HeapRecord h{};
        ResourceRecord r{};
        check(env.create_rt(&h, &r, 131072) == S_OK, "%s-b: dedicated RT", tag);
        D3D12DDI_HANDLE_AND_TYPE obj_h{&h, D3D12DDI_HT_HEAP};
        D3D12DDI_HANDLE_AND_TYPE obj_r{&r, D3D12DDI_HT_0012_RESOURCE};
        D3D12DDI_HANDLE_AND_TYPE dup[2]{obj_h, obj_r};

        // Deduplicated [heap, res] Evict increments deferred_evicts once; MakeResident cancels it and elides!
        check(prepare_residency_evict(env.ctx, 2, dup, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 0,
              "%s-b: Evict [h,r] elided once", tag);
        check(prepare_residency_make(env.ctx, 1, &obj_r, pq, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 0 &&
                  plan.token == nullptr,
              "%s-b: MakeResident cancels deferred evict and elides (S_OK, no E_PENDING)", tag);

        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "%s-b: flush init", tag);
        env.sched.run_to_fixed_point();
        env.ctx->process_retired();
        env.ctx->process_retired();
        check(env.shell.evict_calls.load() == 0, "%s-b: 0 deferred evicts after bounce", tag);

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "%s-b: destroy COMPUTE", tag);
        env.check_clean_teardown(tag);
    }

    // (c) Evict DURING c->init_queue flight -> elided, evicted once on retirement.
    {
        TestEnv env;
        env.init(enable_slab, enable_evict_hook);
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "%s-c: create COMPUTE", tag);
        if (!cq) return;

        HeapRecord h{};
        ResourceRecord r{};
        check(env.create_rt(&h, &r, 131072) == S_OK, "%s-c: dedicated RT", tag);
        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "%s-c: flush (stalled in flight)", tag);

        D3D12DDI_HANDLE_AND_TYPE obj{&h, D3D12DDI_HT_HEAP};
        check(prepare_residency_evict(env.ctx, 1, &obj, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 0,
              "%s-c: Evict during init flight elided", tag);
        check(env.shell.evict_calls.load() == 0, "%s-c: 0 evicts before retirement", tag);

        env.sched.run_to_fixed_point();
        env.ctx->process_retired();
        env.ctx->process_retired();
        const uint32_t want_evicts = enable_evict_hook ? 1u : 0u;
        check(env.shell.evict_calls.load() == want_evicts,
              "%s-c: deferred evict fired after flight retirement (got=%u want=%u)", tag,
              env.shell.evict_calls.load(), want_evicts);

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "%s-c: destroy COMPUTE", tag);
        env.check_clean_teardown(tag);
    }

    // (d) Evict + DestroyHeapAndResource during flight: b->refs drops to 0 (in_ddi preserved), NO evict_alloc on
    //     destroyed KMT handle! Also verify Evict + Destroy BEFORE flush runs evict on still-live handle.
    {
        TestEnv env;
        env.init(enable_slab, enable_evict_hook);
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "%s-d: create COMPUTE", tag);
        if (!cq) return;

        // Subcase d1: Evict + Destroy BEFORE flush -> evict runs on live handle before free_memory.
        HeapRecord h_pre{};
        ResourceRecord r_pre{};
        check(env.create_rt(&h_pre, &r_pre, 131072) == S_OK, "%s-d1: dedicated RT pre-flush", tag);
        D3D12DDI_HANDLE_AND_TYPE obj_pre{&h_pre, D3D12DDI_HT_HEAP};
        check(prepare_residency_evict(env.ctx, 1, &obj_pre, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 0,
              "%s-d1: Evict pre-flush elided", tag);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_pre}, {&r_pre});
        env.ctx->process_retired();
        env.ctx->process_retired();
        const uint32_t want_pre = enable_evict_hook ? 1u : 0u;
        check(env.shell.evict_calls.load() == want_pre && env.shell.evict_on_freed_handle.load() == 0,
              "%s-d1: cancel_initialization evicted live handle before free (evicts=%u bad=%u)", tag,
              env.shell.evict_calls.load(), env.shell.evict_on_freed_handle.load());

        // Subcase d2: Evict + Destroy DURING flight -> backing_alive=false suppresses evict_alloc on destroyed handle!
        const uint32_t evicts_before_d2 = env.shell.evict_calls.load();
        HeapRecord h_fly{};
        ResourceRecord r_fly{};
        check(env.create_rt(&h_fly, &r_fly, 131072) == S_OK, "%s-d2: dedicated RT in-flight", tag);
        check(r_fly.backing && r_fly.backing->refs.load() == 2, "%s-d2: Backing::refs==2 (in_ddi compatible)", tag);
        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "%s-d2: flush in-flight", tag);
        D3D12DDI_HANDLE_AND_TYPE obj_fly{&h_fly, D3D12DDI_HT_HEAP};
        check(prepare_residency_evict(env.ctx, 1, &obj_fly, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 0,
              "%s-d2: Evict in-flight elided", tag);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_fly}, {&r_fly});
        env.sched.run_to_fixed_point();
        env.ctx->process_retired();
        env.ctx->process_retired();
        check(env.shell.evict_calls.load() == evicts_before_d2 && env.shell.evict_on_freed_handle.load() == 0,
              "%s-d2: destroyed-in-flight backing never called evict_alloc on freed handle (delta=%u bad=%u)", tag,
              env.shell.evict_calls.load() - evicts_before_d2, env.shell.evict_on_freed_handle.load());

        env.teardown_list(c_rec);
        check(destroy_engine_queue(cq) == QueueClose::Retired, "%s-d: destroy COMPUTE", tag);
        env.check_clean_teardown(tag);
    }

    // (e) Mixed-batch kernel failure rollback (Evict rollback, MakeResident rollback, and slab+pin mixed batch).
    {
        TestEnv env;
        env.init(enable_slab, enable_evict_hook);
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "%s-e: create COMPUTE", tag);
        if (!cq) return;

        HeapRecord h_rt1{}, h_rt2{}, h_other{}, h_sl{};
        ResourceRecord r_rt1{}, r_rt2{}, r_other{}, r_sl{};
        check(env.create_rt(&h_rt1, &r_rt1, 131072) == S_OK && env.create_rt(&h_rt2, &r_rt2, 131072) == S_OK,
              "%s-e: create 2 dedicated RTs", tag);
        check(env.create_tex(&h_other, &r_other, false, 131072) == S_OK, "%s-e: create non-RT dedicated tex", tag);
        if (enable_slab)
            check(env.create_tex(&h_sl, &r_sl, false, 65536) == S_OK && r_sl.slab_alloc != nullptr,
                  "%s-e: create slab sibling", tag);

        // Mixed Evict [rt1, other] -> fails in kernel -> rt1 deferred_evicts rolls back 1 -> 0!
        D3D12DDI_HANDLE_AND_TYPE mix_ev[2]{{&h_rt1, D3D12DDI_HT_HEAP}, {&h_other, D3D12DDI_HT_HEAP}};
        check(prepare_residency_evict(env.ctx, 2, mix_ev, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 1 &&
                  plan.token != nullptr,
              "%s-e: mixed Evict elides rt1 and emits other", tag);
        finish_residency_evict(env.ctx, plan.token, E_OUTOFMEMORY);

        // Mixed MakeResident [bounced rt2, (optional slab), other] -> fails in kernel -> rt2 deferred_evicts rolls
        // back 0 -> 1!
        D3D12DDI_HANDLE_AND_TYPE obj_rt2{&h_rt2, D3D12DDI_HT_HEAP};
        check(prepare_residency_evict(env.ctx, 1, &obj_rt2, out_kmt, 8, &plan) == S_OK && plan.kernel_count == 0,
              "%s-e: prime rt2 deferred_evicts=1", tag);
        D3D12DDI_HANDLE_AND_TYPE mix_mk[3]{{&h_rt2, D3D12DDI_HT_HEAP}, {&h_other, D3D12DDI_HT_HEAP},
                                           {&h_sl, D3D12DDI_HT_HEAP}};
        const UINT mix_n = enable_slab ? 3u : 2u;
        check(prepare_residency_make(env.ctx, mix_n, mix_mk, pq, out_kmt, 8, &plan) == S_OK &&
                  plan.kernel_count == (enable_slab ? 2u : 1u) && plan.token != nullptr,
              "%s-e: mixed MakeResident elides rt2 and locks batch", tag);
        finish_residency_make(env.ctx, plan.token, E_OUTOFMEMORY, pq, 0);

        // Flush & retire: rt1 rolled back (0 evicts), rt2 MakeResident rolled back (still 1 deferred evict)!
        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "%s-e: flush", tag);
        env.sched.run_to_fixed_point();
        env.ctx->process_retired();
        env.ctx->process_retired();
        const uint32_t want_evicts = enable_evict_hook ? 1u : 0u;
        check(env.shell.evict_calls.load() == want_evicts &&
                  (!enable_evict_hook ||
                   (r_rt2.backing && env.shell.last_evict_alloc.load() == r_rt2.backing->memory.allocation)),
              "%s-e: rollback exact (evicts=%u want=%u)", tag, env.shell.evict_calls.load(), want_evicts);
        if (enable_slab)
            check(r_sl.slab_alloc != nullptr && r_sl.slab_alloc->residency_count == 0 &&
                      r_sl.slab_alloc->slab->residency_in_flight == 0,
                  "%s-e: slab child rolled back cleanly in mixed slab+pin batch", tag);

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_rt1}, {&r_rt1});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_rt2}, {&r_rt2});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_other}, {&r_other});
        if (enable_slab) g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_sl}, {&r_sl});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "%s-e: destroy COMPUTE", tag);
        env.check_clean_teardown(tag);
    }
}

// ---- 5. All 5 Failure-Injection Cases -------------------------------------------------------------------------

void test_failure_injection() {
    D3DKMT_HANDLE out_kmt[4]{};
    ResidencyPlan plan{};

    // (1) c->lost() true
    {
        TestEnv env;
        env.init(true);
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "fail-lost: create COMPUTE");
        if (!cq) return;

        HeapRecord h_ded{}, h_sl{};
        ResourceRecord r_ded{}, r_sl{};
        check(env.create_rt(&h_ded, &r_ded, 131072) == S_OK && env.create_rt(&h_sl, &r_sl, 65536) == S_OK,
              "fail-lost: create dedicated + slab RT");
        D3D12DDI_HANDLE_AND_TYPE obj_ded{&h_ded, D3D12DDI_HT_HEAP};
        check(prepare_residency_evict(env.ctx, 1, &obj_ded, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 0,
              "fail-lost: defer Evict on dedicated RT");

        env.shell.lost.store(true);
        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == DXGI_ERROR_DEVICE_REMOVED,
              "fail-lost: execute returns DXGI_ERROR_DEVICE_REMOVED");
        auto* cq_s = static_cast<SchedQueue*>(cq->queue);
        check(env.shell.errors.load() >= 1 && env.ctx->init_value.load() == 0 && cq_s->wait_calls.load() == 0 &&
                  env.sched.internal_queue_creates.load() == 0 && env.shell.evict_calls.load() == 1,
              "fail-lost: error reported, init_value==0, 0 COMPUTE waits, 0 init_queue, deferred evict drained");

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_ded}, {&r_ded});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_sl}, {&r_sl});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "fail-lost: destroy COMPUTE");
        env.check_clean_teardown("fail-lost");
    }

    // (2) create_engine_queue fails (E_OUTOFMEMORY)
    {
        TestEnv env;
        env.init(true);
        env.sched.fail_internal_queue_create.store(E_OUTOFMEMORY);
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "fail-createq: create COMPUTE");
        if (!cq) return;

        HeapRecord h_ded{}, h_sl{};
        ResourceRecord r_ded{}, r_sl{};
        check(env.create_rt(&h_ded, &r_ded, 131072) == S_OK && env.create_rt(&h_sl, &r_sl, 65536) == S_OK,
              "fail-createq: create dedicated + slab RT");
        D3D12DDI_HANDLE_AND_TYPE obj_ded{&h_ded, D3D12DDI_HT_HEAP};
        check(prepare_residency_evict(env.ctx, 1, &obj_ded, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 0,
              "fail-createq: defer Evict on dedicated RT");

        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == E_OUTOFMEMORY,
              "fail-createq: execute returns E_OUTOFMEMORY");
        auto* cq_s = static_cast<SchedQueue*>(cq->queue);
        check(env.shell.errors.load() >= 1 && env.ctx->init_value.load() == 0 && cq_s->wait_calls.load() == 0 &&
                  env.ctx->init_queue.load() == nullptr && env.shell.evict_calls.load() == 1 &&
                  r_sl.slab_alloc != nullptr && r_sl.slab_alloc->slab->pending_init_children == 0,
              "fail-createq: error reported, init_value==0, 0 COMPUTE waits, pins cleaned up");

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_ded}, {&r_ded});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_sl}, {&r_sl});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "fail-createq: destroy COMPUTE");
        env.check_clean_teardown("fail-createq");
    }

    // (3) record_batch / list->Close() fails (E_FAIL)
    {
        TestEnv env;
        env.init(true);
        env.dev.fail_next_close.store(E_FAIL);
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "fail-close: create COMPUTE");
        if (!cq) return;

        HeapRecord h_ded{}, h_sl{};
        ResourceRecord r_ded{}, r_sl{};
        check(env.create_rt(&h_ded, &r_ded, 131072) == S_OK && env.create_rt(&h_sl, &r_sl, 65536) == S_OK,
              "fail-close: create dedicated + slab RT");
        D3D12DDI_HANDLE_AND_TYPE obj_ded{&h_ded, D3D12DDI_HT_HEAP};
        check(prepare_residency_evict(env.ctx, 1, &obj_ded, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 0,
              "fail-close: defer Evict on dedicated RT");

        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == E_FAIL,
              "fail-close: execute returns E_FAIL");
        auto* cq_s = static_cast<SchedQueue*>(cq->queue);
        check(env.shell.errors.load() >= 1 && env.ctx->init_value.load() == 0 && cq_s->wait_calls.load() == 0 &&
                  r_ded.init_state == kInitNone && r_sl.init_state == kInitNone &&
                  env.shell.evict_calls.load() == 1 &&
                  r_sl.slab_alloc != nullptr && r_sl.slab_alloc->slab->pending_init_children == 0,
              "fail-close: Close failed before unlink; init_value==0, 0 COMPUTE waits, pins cleaned up");

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_ded}, {&r_ded});
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h_sl}, {&r_sl});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "fail-close: destroy COMPUTE");
        env.check_clean_teardown("fail-close");
    }

    // (4) submit_locked fails (1st Signal on init_queue = retirement fence fails)
    {
        TestEnv env;
        env.init(false);
        env.sched.internal_queue_fail_signal_nth = 1;
        env.sched.internal_queue_fail_signal_hr = E_FAIL;
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "fail-submit: create COMPUTE");
        if (!cq) return;

        HeapRecord h{};
        ResourceRecord r{};
        check(env.create_rt(&h, &r, 131072) == S_OK, "fail-submit: create RT");
        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == E_FAIL,
              "fail-submit: execute returns E_FAIL");
        auto* cq_s = static_cast<SchedQueue*>(cq->queue);
        check(env.shell.errors.load() >= 1 && env.ctx->init_value.load() == 0 && cq_s->wait_calls.load() == 0 &&
                  r.init_state == kInitRecorded,
              "fail-submit: error reported, init_value==0, 0 COMPUTE waits, RT recorded");

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "fail-submit: destroy COMPUTE");
        // init_queue has unsignalled work (state bit 0 set) -> NotRetired -> fail-closed S_FALSE!
        uint32_t live = 0;
        const HRESULT hr_dc = destroy_device_context(env.ctx, &live);
        check(hr_dc == S_FALSE && live >= 1 && env.ctx->init_queue_unretired,
              "fail-submit: unsignalled init_queue fails closed on destroy_device_context (live=%u)", live);
    }

    // (5) Signal(init_fence) fails (2nd Signal on init_queue) -> owner_id/value recorded before Signal, clean retire!
    {
        TestEnv env;
        env.init(false);
        env.sched.internal_queue_fail_signal_nth = 2;
        env.sched.internal_queue_fail_signal_hr = E_FAIL;
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "fail-siginit: create COMPUTE");
        if (!cq) return;

        HeapRecord h{};
        ResourceRecord r{};
        check(env.create_rt(&h, &r, 131072) == S_OK, "fail-siginit: create RT");
        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == E_FAIL,
              "fail-siginit: execute returns E_FAIL");
        auto* cq_s = static_cast<SchedQueue*>(cq->queue);
        EngineQueue* iq = env.ctx->init_queue.load();
        check(env.shell.errors.load() >= 1 && env.ctx->init_value.load() == 0 && cq_s->wait_calls.load() == 0 &&
                  iq != nullptr && iq->init_waited == 0 &&
                  env.ctx->init_lists.size() == 1 && env.ctx->init_lists[0].owner_id == iq->id &&
                  env.ctx->init_lists[0].value == 1,
              "fail-siginit: owner_id/value recorded before Signal(init_fence), init_value==0, 0 COMPUTE waits");

        env.sched.run_to_fixed_point();
        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "fail-siginit: destroy COMPUTE");
        env.check_clean_teardown("fail-siginit");
    }
}

// ---- 6. Deferred Evict Hook Failure Preservation & Recovery ---------------------------------------------------

void test_deferred_evict_failure_recovery() {
    D3D12DDI_HRTPAGINGQUEUE pq{reinterpret_cast<HANDLE>(uintptr_t{0x6200})};
    D3DKMT_HANDLE out_kmt[4]{};
    ResidencyPlan plan{};

    // Test A: 1 deferred evict + stub_evict fails on 1st call -> deferred_evicts==1 preserved,
    // active_or_deferred==true -> subsequent MakeResident cancels it (0 kernel MakeResident calls,
    // deferred_evicts==0, active_or_deferred==false) -> clean teardown.
    {
        TestEnv env;
        env.init(false, true);
        env.shell.evict_succeed_budget.store(0); // fail 1st evict call
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "evict-fail-A: create COMPUTE");
        if (!cq) return;

        HeapRecord h{};
        ResourceRecord r{};
        check(env.create_rt(&h, &r, 131072) == S_OK && r.backing && r.backing->init_pin,
              "evict-fail-A: create dedicated RT");
        D3D12DDI_HANDLE_AND_TYPE obj{&h, D3D12DDI_HT_HEAP};
        check(prepare_residency_evict(env.ctx, 1, &obj, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 0,
              "evict-fail-A: defer 1 Evict");

        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "evict-fail-A: flush init");
        env.sched.run_to_fixed_point();
        env.ctx->process_retired();
        env.ctx->process_retired();

        BackingInitPin* pin = r.backing ? r.backing->init_pin : nullptr;
        check(pin != nullptr && env.shell.evict_attempts.load() == 1 && env.shell.evict_calls.load() == 0 &&
                  !pin->init_active && pin->deferred_evicts == 1 && pin->active_or_deferred.load(),
              "evict-fail-A: failed evict preserved deferred_evicts==1 & active_or_deferred==true");

        // Subsequent MakeResident cancels the preserved deferred evict with 0 kernel MakeResident calls.
        check(prepare_residency_make(env.ctx, 1, &obj, pq, out_kmt, 4, &plan) == S_OK &&
                  plan.kernel_count == 0 && plan.token == nullptr,
              "evict-fail-A: MakeResident cancelled preserved deferred evict (0 kernel calls)");
        check(pin != nullptr && pin->deferred_evicts == 0 && !pin->active_or_deferred.load(),
              "evict-fail-A: deferred_evicts==0 and active_or_deferred==false after MakeResident");

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "evict-fail-A: destroy COMPUTE");
        env.check_clean_teardown("evict-fail-A");
    }

    // Test B: 2 deferred evicts + stub_evict succeeds on 1st call and fails on 2nd -> 1 confirmed,
    // deferred_evicts==1 preserved -> subsequent Evict retries and drains the remaining 1 (plus forwards the
    // new Evict) -> deferred_evicts==0, active_or_deferred==false -> clean teardown.
    {
        TestEnv env;
        env.init(false, true);
        env.shell.evict_succeed_budget.store(1); // 1st succeeds, 2nd fails
        int c2 = 2;
        EngineQueue* cq = nullptr;
        BC250_VKD3D_COMMAND_QUEUE_DESC cdesc{sizeof(cdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};
        check(create_engine_queue(env.ctx, &cdesc, &c2, &cq) == S_OK && cq != nullptr, "evict-fail-B: create COMPUTE");
        if (!cq) return;

        HeapRecord h{};
        ResourceRecord r{};
        check(env.create_rt(&h, &r, 131072) == S_OK && r.backing && r.backing->init_pin,
              "evict-fail-B: create dedicated RT");
        D3D12DDI_HANDLE_AND_TYPE obj{&h, D3D12DDI_HT_HEAP};
        check(prepare_residency_evict(env.ctx, 1, &obj, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 0,
              "evict-fail-B: defer Evict #1");
        check(prepare_residency_evict(env.ctx, 1, &obj, out_kmt, 4, &plan) == S_OK && plan.kernel_count == 0,
              "evict-fail-B: defer Evict #2");

        SchedCmdList* c_cl = nullptr;
        CommandListRecord c_rec{};
        env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
        D3D12DDI_HCOMMANDLIST clist{&c_rec};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &clist, false, &ne) == S_OK, "evict-fail-B: flush init");
        env.sched.run_to_fixed_point();
        env.ctx->process_retired();
        env.ctx->process_retired();

        BackingInitPin* pin = r.backing ? r.backing->init_pin : nullptr;
        check(pin != nullptr && env.shell.evict_attempts.load() == 2 && env.shell.evict_calls.load() == 1 &&
                  !pin->init_active && pin->deferred_evicts == 1 && pin->active_or_deferred.load(),
              "evict-fail-B: partial drain confirmed 1, preserved deferred_evicts==1 & active_or_deferred==true");

        // Re-enable evict hook, issue a new Evict -> forwards new Evict (kernel_count==1) AND drains remaining 1.
        env.shell.evict_succeed_budget.store(-1);
        check(prepare_residency_evict(env.ctx, 1, &obj, out_kmt, 4, &plan) == S_OK &&
                  plan.kernel_count == 1 && plan.token != nullptr,
              "evict-fail-B: subsequent Evict forwards incoming eviction with tx token");
        finish_residency_evict(env.ctx, plan.token, S_OK);
        check(pin != nullptr && env.shell.evict_calls.load() == 2 && pin->deferred_evicts == 0 &&
                  !pin->active_or_deferred.load(),
              "evict-fail-B: retry drained remaining 1 deferred evict (total=%u) and cleared active_or_deferred",
              env.shell.evict_calls.load());

        env.teardown_list(c_rec);
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
        check(destroy_engine_queue(cq) == QueueClose::Retired, "evict-fail-B: destroy COMPUTE");
        env.check_clean_teardown("evict-fail-B");
    }
}

// -----------------------------------------------------------------------------
// 8. Reserved init queue slot: full set of application queues (kMaxAppEngineQueues = 63),
//    64th app queue refused with E_OUTOFMEMORY (even with cookie == nullptr), then first RT
//    lazily creates c->init_queue on kInitQueueSlot (63) without starving into init_failure.
// -----------------------------------------------------------------------------
void test_full_app_queues_then_first_rt() {
    TestEnv env;
    env.init(false, true);

    EngineQueue* app_queues[kMaxAppEngineQueues]{};
    int cookies[kMaxAppEngineQueues]{};
    BC250_VKD3D_COMMAND_QUEUE_DESC qdesc{sizeof(qdesc), D3D12_COMMAND_LIST_TYPE_COMPUTE, 0, 0, 0};

    bool all_created = true;
    bool all_app_slots = true;
    for (uint32_t i = 0; i < kMaxAppEngineQueues; ++i) {
        cookies[i] = static_cast<int>(i + 1);
        const HRESULT hr = create_engine_queue(env.ctx, &qdesc, &cookies[i], &app_queues[i]);
        if (hr != S_OK || !app_queues[i]) {
            all_created = false;
            break;
        }
        if (app_queues[i]->slot >= kMaxAppEngineQueues) all_app_slots = false;
    }
    check(all_created, "full-app-queues: created all %u application queues", kMaxAppEngineQueues);
    check(all_app_slots, "full-app-queues: every application queue sits in [0, %u)", kMaxAppEngineQueues);
    check(env.ctx->init_queue.load(std::memory_order_acquire) == nullptr,
          "full-app-queues: init_queue still null before first RT");

    const size_t queues_before_overflow = env.sched.queues.size();
    int extra_cookie = 999;
    EngineQueue* overflow_q = nullptr;
    check(create_engine_queue(env.ctx, &qdesc, &extra_cookie, &overflow_q) == E_OUTOFMEMORY && overflow_q == nullptr,
          "full-app-queues: 64th app queue refused with E_OUTOFMEMORY");
    check(create_engine_queue(env.ctx, &qdesc, nullptr, &overflow_q) == E_OUTOFMEMORY && overflow_q == nullptr,
          "full-app-queues: public create_engine_queue(cookie=nullptr) cannot steal kInitQueueSlot");
    check(env.sched.queues.size() == queues_before_overflow,
          "full-app-queues: overflow created nothing in the engine");
    check(env.ctx->init_failure.load(std::memory_order_acquire) == S_OK,
          "full-app-queues: init_failure remains S_OK after app queue overflow");

    // Now create the first committed render target and execute on an application queue.
    HeapRecord h{};
    ResourceRecord r{};
    check(env.create_rt(&h, &r, 131072) == S_OK, "full-app-queues: create first RT");

    SchedCmdList* c_cl = nullptr;
    CommandListRecord c_rec{};
    env.init_list(&c_rec, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_cl);
    D3D12DDI_HCOMMANDLIST clist{&c_rec};
    bool ne = false;
    check(app_queues[0] && execute_command_lists_mode(app_queues[0], 1, &clist, false, &ne) == S_OK,
          "full-app-queues: first RT execute succeeds despite 63 live app queues");

    EngineQueue* iq = env.ctx->init_queue.load(std::memory_order_acquire);
    check(iq != nullptr && iq->slot == kInitQueueSlot,
          "full-app-queues: lazy init_queue created in reserved kInitQueueSlot (%u)", kInitQueueSlot);
    check(env.ctx->init_failure.load(std::memory_order_acquire) == S_OK,
          "full-app-queues: init_failure == S_OK after lazy init_queue creation");
    check(env.ctx->queue_mask == UINT64_MAX,
          "full-app-queues: all 64 slots active in queue_mask (0..62 app + 63 init)");

    env.sched.run_to_fixed_point();
    env.ctx->process_retired();
    env.ctx->process_retired();

    check(env.ctx->init_value.load(std::memory_order_acquire) == 1 &&
              env.ctx->init_fence && env.ctx->init_fence->GetCompletedValue() >= 1,
          "full-app-queues: init batch completed on kInitQueueSlot");
    check(app_queues[0] && app_queues[0]->init_waited == 1,
          "full-app-queues: app queue waited on init_fence");

    if (app_queues[0]) {
        const auto old_id = app_queues[0]->id;
        const auto old_slot = app_queues[0]->slot;
        check(destroy_engine_queue(app_queues[0]) == QueueClose::Retired, "replace: retire first");
        app_queues[0] = nullptr;
        check(create_engine_queue(env.ctx, &qdesc, &cookies[0], &app_queues[0]) == S_OK, "replace: create");
        auto* replacement = app_queues[0];
        if (replacement) {
            check(replacement->id != old_id && replacement->slot == old_slot &&
                  replacement->init_waited == 0 && env.ctx->queue_mask == UINT64_MAX,
                  "replace: fresh id and watermark, same slot, full mask");
            auto* simulated = static_cast<SchedQueue*>(replacement->queue);
            for (int n = 0; n < 2; ++n) {
                check(execute_command_lists_mode(replacement, 1, &clist, false, &ne) == S_OK &&
                      replacement->init_waited == 1 && simulated->wait_calls.load() == 1,
                      "replace: exactly one wait through submit %d", n + 1);
                env.sched.run_to_fixed_point();
            }
            check(env.ctx->init_queue.load() == iq && env.sched.internal_queue_creates.load() == 1,
                  "replace: private queue unchanged");
        }
    }
    env.teardown_list(c_rec);
    g_core.pfnDestroyHeapAndResource({env.ctx}, {&h}, {&r});
    bool all_destroyed = true;
    for (uint32_t i = 0; i < kMaxAppEngineQueues; ++i) {
        if (app_queues[i] && destroy_engine_queue(app_queues[i]) != QueueClose::Retired) all_destroyed = false;
    }
    check(all_destroyed, "full-app-queues: all %u app queues retired cleanly", kMaxAppEngineQueues);
    env.check_clean_teardown("full-app-queues");
}

// COPY is the first consumer, including after reuse of a dirty slab slot.
// This tests submission order. UseRes models a read, not a byte copy.
void test_copy_first(bool slab) {
    TestEnv env;
    env.init(slab);
    int dc = 1, cc = 2;
    EngineQueue *dq = nullptr, *cq = nullptr;
    BC250_VKD3D_COMMAND_QUEUE_DESC dd{sizeof(dd), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
    BC250_VKD3D_COMMAND_QUEUE_DESC cd{sizeof(cd), D3D12_COMMAND_LIST_TYPE_COPY, 0, 0, 0};
    check(create_engine_queue(env.ctx, &dd, &dc, &dq) == S_OK && dq, "copy-first: direct queue");
    check(create_engine_queue(env.ctx, &cd, &cc, &cq) == S_OK && cq, "copy-first: copy queue");
    if (!cq || !dq) return;

    HeapRecord h[5]{};
    ResourceRecord r[5]{};
    const int count = slab ? 4 : 1;
    for (int i = 0; i < count; ++i)
        check(env.create_rt(&h[i], &r[i], slab ? 65536 : 131072) == S_OK, "copy-first: create %d", i);
    auto* f = new SchedFence();
    for (int round = 0; round < (slab ? 2 : 1); ++round) {
        const int idx = round ? 4 : 0;
        const uint64_t value = static_cast<uint64_t>(round + 1);
        if (round) {
            const auto off = r[0].offset;
            g_core.pfnDestroyHeapAndResource({env.ctx}, {&h[0]}, {&r[0]});
            env.ctx->process_retired();
            env.ctx->process_retired();
            check(env.create_rt(&h[4], &r[4]) == S_OK && r[4].slab_alloc &&
                  r[4].offset == off && r[4].slab_needs_zero && r[4].init_needs_discard,
                  "copy-first: recycled dirty render target");
        }
        auto* rt = static_cast<SchedResource*>(r[idx].h.engine);
        if (!rt) return;
        env.sched.trace.clear();
        check(dq->queue->Wait(f, value) == S_OK, "copy-first: block DIRECT");
        SchedCmdList *cl = nullptr, *dl = nullptr;
        CommandListRecord cr{}, dr{};
        env.init_list(&cr, D3D12_COMMAND_LIST_TYPE_COPY, &cl);
        env.init_list(&dr, D3D12_COMMAND_LIST_TYPE_DIRECT, &dl);
        std::atomic<bool> done{false};
        cl->record_use(rt);
        dl->record_mark_done(&done);
        D3D12DDI_HCOMMANDLIST cp{&cr}, direct{&dr};
        bool ne = false;
        check(execute_command_lists_mode(cq, 1, &cp, false, &ne) == S_OK && !ne &&
              cq->init_waited == value, "copy-first: COPY starts batch and waits");
        check(cq->queue->Signal(f, value) == S_OK, "copy-first: unblock DIRECT after COPY");
        check(execute_command_lists_mode(dq, 1, &direct, false, &ne) == S_OK && !ne,
              "copy-first: submit DIRECT");
        env.sched.run_to_fixed_point();
        check(done.load() && rt->initialized.load() && !rt->used_before_init.load() &&
              rt->use_count.load() == 1 && env.sched.internal_queue_creates.load() == 1,
              "copy-first: progress with a single private queue and one initialized read");
        if (round) {
            const auto& t = env.sched.trace;
            check(t.size() == 5 && t[0].kind == CmdOp::CopyZero && t[0].offset == r[idx].offset &&
                  t[0].bytes == 65536 && t[1].kind == CmdOp::Alias &&
                  t[2].kind == CmdOp::Discard && t[2].res == rt &&
                  t[3].kind == CmdOp::UseRes && t[3].res == rt && t[4].kind == CmdOp::MarkDone,
                  "copy-first: zero range, alias, discard, COPY use, DIRECT completion (events %zu)", t.size());
        }
        env.teardown_list(cr);
        env.teardown_list(dr);
        env.ctx->process_retired();
        env.ctx->process_retired();
    }
    for (int i = slab ? 1 : 0; i < (slab ? 5 : 1); ++i)
        g_core.pfnDestroyHeapAndResource({env.ctx}, {&h[i]}, {&r[i]});
    f->Release();
    check(destroy_engine_queue(cq) == QueueClose::Retired, "copy-first: retire COPY");
    check(destroy_engine_queue(dq) == QueueClose::Retired, "copy-first: retire DIRECT");
    env.check_clean_teardown("copy-first");
}

} // namespace

int main() {
    test_order_control();
    test_order_target(false);
    test_order_target(true);
    test_direct_flushed_behind_wait_unrelated_compute();
    test_compute_uses_new_rt_while_direct_blocked();
    test_bindless_implicit_use_sees_initialized_rt(false);
    test_bindless_implicit_use_sees_initialized_rt(true);
    test_concurrent_two_thread_first_flush();
    test_lifetime_cases();
    test_residency_regime("res-slab-on", true, true);
    test_residency_regime("res-slab-off", false, true);
    test_residency_regime("res-no-hook", false, false);
    test_failure_injection();
    test_deferred_evict_failure_recovery();
    test_full_app_queues_then_first_rt();
    test_copy_first(false);
    test_copy_first(true);
    std::printf("%s  init-queue-test (%d failures)\n", g_failures ? "FAILED" : "PASSED", g_failures);
    return g_failures ? 1 : 0;
}
