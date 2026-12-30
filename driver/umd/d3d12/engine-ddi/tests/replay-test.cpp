// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Deferred command-list replay (replay.h, set_replay_policy), linked against the native engine-ddi.lib (no harness
// macro), the way the shell's DLL links it. No engine, no GPU: the engine list, device, descriptor heaps, allocators,
// queue and state object properties are fakes. The fake list logs every call with its arguments as they are when it
// runs: arrays by content, CPU descriptors by the descriptor they point to, engine objects by an id that is also
// checked to be alive. What it proves:
//
//   1. set_replay_policy's refusals; on, off and on again on one context.
//   2. Exactness: every converted recording slot (55 engine methods), called with the policy off and then on, reaches
//      the engine list with the same calls and arguments. With the policy on the worker is held until the whole
//      sequence is recorded, and every array and descriptor the slots were given is overwritten after its call: a
//      call that kept a pointer instead of a copy would see the overwrite.
//   3. Drains: Close, which waits for nothing and is the list's last entry, and whose engine failure reaches the
//      runtime from the list's next drain; Reset; ExecuteBundle; ExecuteCommandLists; the destroy of a list; a pool's
//      reset and destroy; a pool's reset and a Reset into it waiting for the pool's pending Close only;
//      SetPipelineStackSize.
//      The shell's drained hook runs once per drain a DDI call makes. Here and below, a drain that must wait is made
//      with the worker held at the list's gate until the drain waits (held, Opener): no check depends on timing.
//   4. Order across threads: a list recorded by a second thread (Switch) and by a thread without a ring (Direct).
//   5. Bounds: a 64 KiB ring that fills (Space); a call over the entry limit and calls without a snapshot heap, both
//      made directly and in order; snapshot slots reused (Slots).
//   6. Destroys: four recording threads hand objects to a destroyer thread, and no engine call names a released
//      object; a release that does not drain is seen by the same check.
//   7. Rings: the cap (a thread beyond it records directly), an exited thread's ring taken over, teardown with
//      entries pending, every worker joined and every snapshot heap released.
//   8. Cost on the calling thread, off and on (printed, not a gate), and no allocation while recording.
//      8b: no allocation in ResourceBarrier, Barrier and ExecuteCommandLists up to the inline size of their arrays.
//   9. Diagnostics and priority: a worker at its owner's level, lifted one level above a drain that waits for it and
//      back after; the long wait counted by kind with a line of its own, the held entry as the worker's stuck
//      stretch, the summary at close 64 and at teardown, all through the policy's log hook.
//  10. L68 pfnBarrier, with the policy off: the flat DDI array grouped by runs of one type, the values the
//      translation produces, a call with more runs than one engine Barrier takes, and the refusals.
//  11. Raytracing tier 1.2 in the command list slots: with it off the tier 1.2 calls are refused and the AABB and top
//      level builds reach the engine; with it on every build and copy reaches the engine the same with the policy
//      off and on (the deep copy of the build inputs, BuildInputs), and the refusals that stay.
//  12. Raytracing tier 1.2 on the device: set_raytracing_tier12_commands from the engine's OPTIONS5, and off and on
//      the prebuild information (D108), the driver matching identifier (D109) and ALLOW_OPACITY_MICROMAPS in a
//      state object's pipeline configuration (D106).
//  13. Work graphs (work-graphs.cpp): a WORK_GRAPH subobject in an EXECUTABLE (D106) reaches the engine as the API
//      description with every node explicit, its final properties as overrides and the DDI order of the entry
//      points; the program identifier and the memory requirements (CORE_0108) are the engine's; SetProgram and
//      DispatchGraph in the four modes (COMMAND_LIST_3D_0108) reach the engine list the same with the policy off and
//      on, with the CPU inputs copied at the call; the refusals.
//  14. The multiplane-overlay bit of CheckFormatSupport (set_overlay_format_hook, BD-223 R1): only from the shell's
//      rule, only that bit, only on an answer with support bits.
#include "internal.h"
#include "pso-async.h"
#include "replay.h"
#include "fixture-raylib.h"
#include "../../../contract/amdgpu_wddm_surface_format.h"
#include "../../../contract/bc250_shared_resource_alloc.h"
#include "../../../contract/bc250_shared_surface.h"
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <io.h>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Every operator new of the process, for the check that recording allocates nothing.
static std::atomic<uint64_t> g_allocations{0};
void* operator new(size_t size) {
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void* operator new(size_t size, const std::nothrow_t&) noexcept {
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    return std::malloc(size ? size : 1);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }

using namespace engine_ddi;

namespace {
int failures = 0;
void check(bool ok, const char* format, ...) {
    char text[640];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", text);
    failures += ok ? 0 : 1;
}

constexpr UINT kDescriptor = 8;                 // a fake CPU descriptor is one 64-bit word

// Put the worker to sleep after it has consumed a prefix. A real worker could time out or a drain
// could wake it and hide a missed wake. Use its sleep word and the actual producer operations here.
void publish_sleep_interleavings() {
    Replay replay{};
    ReplayRing ring{};
    CommandListRecord list{};
    replay.rings[0] = &ring;
    ring.replay = &replay;
    ring.tag = uint64_t{1} << 56;
    replay.wake_bytes = 2048;
    bool first = true, bounded = true, closed = true, in_order = true;
    for (unsigned trial = 0; trial < 128; ++trial) {
        const unsigned gap = trial / 2;
        list.replay_tail.store(0);
        const auto append = [&](uint64_t bytes) {
            ring.write += bytes;
            replay_detail::publish(&ring, &list, ring.write, static_cast<size_t>(bytes));
            in_order &= ring.published.load() == ring.write && list.replay_tail.load() == (ring.tag | ring.write);
        };
        ring.sleeping.store(1);
        append(64);
        first &= !ring.sleeping.load();
        for (unsigned i = 0; i < gap; ++i) append(32);
        ring.done.store(ring.write);
        ring.sleeping.store(1);
        const uint64_t start = ring.write;
        // Each gap gets both a short burst and a long one. With no gap, land exactly on the bound.
        if (trial & 1) {
            while (ring.write - start < replay.wake_bytes) append(gap == 0 ? 32 : 48);
            bounded &= !ring.sleeping.load();
        }
        append(32);
        wake_for(&replay, list.replay_tail.load());
        closed &= !ring.sleeping.load();
    }
    check(first && bounded && closed && in_order, "sleep between publishes: first entry, byte bound, Close and tail");
}

uint64_t qpc() {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<uint64_t>(now.QuadPart);
}
uint64_t qpf() {
    static const uint64_t frequency = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return static_cast<uint64_t>(f.QuadPart);
    }();
    return frequency;
}
void spin(uint32_t ns) {
    if (!ns) return;
    const uint64_t until = qpc() + qpf() * ns / 1000000000;
    while (qpc() < until) YieldProcessor();
}
double ns_per(uint64_t ticks, uint64_t count) { return count ? 1e9 * static_cast<double>(ticks) / qpf() / count : 0; }

// ---- Fakes ----------------------------------------------------------------------------------------------------------
#pragma warning(push)
#pragma warning(disable : 4100)                 // the fakes ignore most of their arguments

// An engine object the slots only pass through: an id for the logs, alive until its last Release.
struct Thing final : IUnknown {
    uint32_t id = 0;
    std::atomic<ULONG> refs{1};
    void (*on_zero)(int, void*) = nullptr;
    int order_code = 0;
    void* order_ctx = nullptr;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --refs;
        if (n == 0 && on_zero) on_zero(order_code, order_ctx);
        return n;
    }
};

template <class I> class Unknown : public I {
public:
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --refs;
        if (!n) final_release();
        return n;
    }
    virtual void final_release() {}
};
template <class I> class Object : public Unknown<I> {
public:
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
};
template <class I> class Child : public Object<I> {
public:
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
};

class FakeList;
// One engine call being logged. It enters the list (one call at a time, R2), waits at the list's gate on any thread
// but the caller's, spins the list's delay, counts, and formats the arguments unless the list is quiet.
class Call {
public:
    Call(FakeList* list, const char* name);
    ~Call();
    Call(const Call&) = delete;
    Call& operator=(const Call&) = delete;
    Call& u(uint64_t v);
    Call& i(int64_t v);
    Call& f(double v);
    Call& x(uint64_t v);
    Call& s(const char* text);
    Call& obj(const void* p);                               // an engine object: its id, and a check that it is alive
    Call& raw(const void* p, size_t bytes);                 // "null", or the bytes in hex
    Call& cpu(D3D12_CPU_DESCRIPTOR_HANDLE handle, UINT n);  // n descriptors from handle, by content

private:
    void put(const char* format, ...);
    FakeList* l_;
    bool text_;
};

class FakeList final : public Child<ID3D12GraphicsCommandList10> {
public:
    static constexpr UINT kLatchStencil = 0xBAD;            // OMSetStencilRef(kLatchStencil) makes the next Close fail
    static constexpr size_t kBarrierCalls = 8;              // Barrier calls whose group count is kept
    static constexpr size_t kBarrierGroups = 16;            // groups of the last Barrier call that are kept
    D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    uint32_t id = 0;
    std::string log;
    bool quiet = false;                                     // count and check only (the cost measurement)
    uint32_t delay_ns = 0;                                  // spun in every call, so that a worker falls behind
    HANDLE gate = nullptr;                                  // a manual-reset event the calls of other threads wait for
    std::atomic<DWORD> caller{0};                           // calls made on this thread count in caller_calls
    HRESULT close_result = S_OK;
    HRESULT after_reset_close = S_OK;                       // injected internal initialization Close result
    bool ordered = false;                                   // DrawInstanced's vertex counts must run 1, 2, 3, ...
    UINT next_vertex = 1;
    std::atomic<uint64_t> calls{0}, caller_calls{0}, crossed{0}, stale{0}, unexpected{0}, disorder{0};
    std::atomic<uint64_t> tagged_calls{0};                  // calls inside a PoolTagScope
    std::atomic<uint64_t> gate_timeouts{0};
    std::atomic<int> inside{0};
    std::atomic<uint64_t> calls_at_release{UINT64_MAX};
    // What the Barrier calls of ID3D12GraphicsCommandList7 carried (L68), decoded for the checks that read values
    // rather than the log: how many calls, the group count of each, the groups of the last call, and the last
    // barrier of each type.
    std::atomic<uint64_t> barrier_calls{0};
    UINT32 barrier_call_groups[kBarrierCalls]{};
    UINT32 barrier_types[kBarrierGroups]{}, barrier_counts[kBarrierGroups]{};
    unsigned barrier_layouts[2]{}, barrier_flags = 0;
    const void* barrier_texture = nullptr;
    unsigned barrier_global_sync = 0;
    unsigned barrier_global[4]{};                           // the last global barrier: syncs, then accesses
    const void* barrier_buffer = nullptr;
    UINT64 barrier_offset = 0, barrier_size = 0;

    // BD-455: optional test callback for CommandPool / CommandAllocator allocation-tag tracking checks.
    void (*on_alloc_event)(void* ctx, const char* what) = nullptr;
    void* on_alloc_event_ctx = nullptr;

    // BD-485: fixed-size capture of CopyTextureRegion calls (zero heap allocations).
    static constexpr size_t kCopyTexCap = 16;
    struct CopyTexCall {
        D3D12_TEXTURE_COPY_LOCATION dst{};
        D3D12_TEXTURE_COPY_LOCATION src{};
        UINT x = 0, y = 0, z = 0;
        bool has_box = false;
        D3D12_BOX box{};
    };
    CopyTexCall copy_tex[kCopyTexCap]{};
    size_t copy_tex_count = 0;
    bool capture_copy_tex = false;
    bool refuse_list1 = false;
    bool refuse_list7 = false;
    uint32_t discard_calls = 0;
    uint32_t legacy_transition_count = 0;
    D3D12_RESOURCE_TRANSITION_BARRIER last_transition{};

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if ((refuse_list1 && riid == __uuidof(ID3D12GraphicsCommandList1)) ||
            (refuse_list7 && riid == __uuidof(ID3D12GraphicsCommandList7))) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) || riid == __uuidof(ID3D12DeviceChild) ||
            riid == __uuidof(ID3D12CommandList) || riid == __uuidof(ID3D12GraphicsCommandList) ||
            riid == __uuidof(ID3D12GraphicsCommandList1) || riid == __uuidof(ID3D12GraphicsCommandList2) ||
            riid == __uuidof(ID3D12GraphicsCommandList3) || riid == __uuidof(ID3D12GraphicsCommandList4) ||
            riid == __uuidof(ID3D12GraphicsCommandList5) || riid == __uuidof(ID3D12GraphicsCommandList6) ||
            riid == __uuidof(ID3D12GraphicsCommandList7) || riid == __uuidof(ID3D12GraphicsCommandList8) ||
            riid == __uuidof(ID3D12GraphicsCommandList9) || riid == __uuidof(ID3D12GraphicsCommandList10)) {
            AddRef();
            *out = static_cast<ID3D12GraphicsCommandList10*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    void final_release() override { calls_at_release = calls.load(); }
    void odd(const char* name) {
        Call(this, name);
        ++unexpected;
    }
    // Work graphs (ID3D12GraphicsCommandList10). DispatchGraph logs each CPU record by content, with the record size
    // of its entry point from graph_record_sizes.
    UINT graph_record_sizes[2]{};
    void STDMETHODCALLTYPE OMSetFrontAndBackStencilRef(UINT, UINT) override { odd("OMSetFrontAndBackStencilRef"); }
    void STDMETHODCALLTYPE RSSetDepthBias(FLOAT, FLOAT, FLOAT) override { odd("RSSetDepthBias"); }
    void STDMETHODCALLTYPE IASetIndexBufferStripCutValue(D3D12_INDEX_BUFFER_STRIP_CUT_VALUE) override {
        odd("IASetIndexBufferStripCutValue");
    }
    void STDMETHODCALLTYPE SetProgram(const D3D12_SET_PROGRAM_DESC* d) override {
        Call c(this, "SetProgram");
        if (!d) {
            c.s("null");
            return;
        }
        c.u(d->Type);
        if (d->Type != D3D12_PROGRAM_TYPE_WORK_GRAPH) return;
        const D3D12_SET_WORK_GRAPH_DESC& w = d->WorkGraph;
        for (const UINT64 v : w.ProgramIdentifier.OpaqueData) c.x(v);
        c.u(w.Flags).x(w.BackingMemory.StartAddress).u(w.BackingMemory.SizeInBytes);
        c.x(w.NodeLocalRootArgumentsTable.StartAddress).u(w.NodeLocalRootArgumentsTable.SizeInBytes);
        c.u(w.NodeLocalRootArgumentsTable.StrideInBytes);
    }
    void graph_input(Call& c, const D3D12_NODE_CPU_INPUT& in) {
        c.u(in.EntrypointIndex).u(in.NumRecords).u(in.RecordStrideInBytes);
        const UINT size = in.EntrypointIndex < std::size(graph_record_sizes) ? graph_record_sizes[in.EntrypointIndex] : 0;
        for (UINT r = 0; r < in.NumRecords; ++r)
            c.raw(in.pRecords ? static_cast<const uint8_t*>(in.pRecords) + r * in.RecordStrideInBytes : nullptr, size);
    }
    void STDMETHODCALLTYPE DispatchGraph(const D3D12_DISPATCH_GRAPH_DESC* d) override {
        Call c(this, "DispatchGraph");
        if (!d) {
            c.s("null");
            return;
        }
        c.u(d->Mode);
        switch (d->Mode) {
        case D3D12_DISPATCH_MODE_NODE_CPU_INPUT: graph_input(c, d->NodeCPUInput); break;
        case D3D12_DISPATCH_MODE_NODE_GPU_INPUT: c.x(d->NodeGPUInput); break;
        case D3D12_DISPATCH_MODE_MULTI_NODE_CPU_INPUT: {
            const D3D12_MULTI_NODE_CPU_INPUT& m = d->MultiNodeCPUInput;
            c.u(m.NumNodeInputs);
            for (UINT k = 0; k < m.NumNodeInputs; ++k)
                graph_input(c, *reinterpret_cast<const D3D12_NODE_CPU_INPUT*>(
                                   reinterpret_cast<const uint8_t*>(m.pNodeInputs) + k * m.NodeInputStrideInBytes));
            break;
        }
        case D3D12_DISPATCH_MODE_MULTI_NODE_GPU_INPUT: c.x(d->MultiNodeGPUInput); break;
        default: c.s("unknown"); break;
        }
    }
    static void location(Call& c, const D3D12_TEXTURE_COPY_LOCATION* l) {
        if (!l) {
            c.s("null");
            return;
        }
        c.obj(l->pResource).u(l->Type);
        if (l->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) {
            c.u(l->SubresourceIndex);
            return;
        }
        const D3D12_SUBRESOURCE_FOOTPRINT& p = l->PlacedFootprint.Footprint;
        c.u(l->PlacedFootprint.Offset).u(p.Format).u(p.Width).u(p.Height).u(p.Depth).u(p.RowPitch);
    }
    static void geometry(Call& c, const D3D12_RAYTRACING_GEOMETRY_DESC* g) {
        if (!g) {
            c.s("null");
            return;
        }
        c.u(g->Type).u(g->Flags);
        if (static_cast<UINT>(g->Type) == rt12::kOmmTrianglesType) {
            const D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC* t = rt12::omm_triangles(*g).pTriangles;
            const rt12::Linkage* k = rt12::omm_triangles(*g).pOmmLinkage;
            if (!t || !k) {
                c.s("null");
                return;
            }
            c.x(t->Transform3x4).u(t->IndexFormat).u(t->VertexFormat).u(t->IndexCount).u(t->VertexCount)
                .x(t->IndexBuffer).x(t->VertexBuffer.StartAddress).u(t->VertexBuffer.StrideInBytes)
                .x(k->OpacityMicromapIndexBuffer.StartAddress).u(k->OpacityMicromapIndexBuffer.StrideInBytes)
                .u(k->OpacityMicromapIndexFormat).u(k->OpacityMicromapBaseLocation).x(k->OpacityMicromapArray);
            return;
        }
        if (g->Type == D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES) {
            const D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC& t = g->Triangles;
            c.x(t.Transform3x4).u(t.IndexFormat).u(t.VertexFormat).u(t.IndexCount).u(t.VertexCount).x(t.IndexBuffer)
                .x(t.VertexBuffer.StartAddress).u(t.VertexBuffer.StrideInBytes);
        } else {
            c.u(g->AABBs.AABBCount).x(g->AABBs.AABBs.StartAddress).u(g->AABBs.AABBs.StrideInBytes);
        }
    }

    // ID3D12CommandList, ID3D12GraphicsCommandList
    D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() override { return type; }
    HRESULT STDMETHODCALLTYPE Close() override {
        Call(this, "Close");
        return close_result;
    }
    HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator* allocator, ID3D12PipelineState* state) override {
        Call(this, "Reset").u(allocator != nullptr).obj(state);
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "Reset");
        close_result = after_reset_close;
        return S_OK;
    }
    void STDMETHODCALLTYPE ClearState(ID3D12PipelineState*) override { odd("ClearState"); }
    void STDMETHODCALLTYPE DrawInstanced(UINT vertices, UINT instances, UINT first_vertex,
                                         UINT first_instance) override {
        Call(this, "DrawInstanced").u(vertices).u(instances).u(first_vertex).u(first_instance);
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "DrawInstanced");
        if (ordered) {
            if (vertices != next_vertex) ++disorder;
            next_vertex = vertices + 1;
        }
    }
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT indices, UINT instances, UINT first_index, INT base_vertex,
                                                UINT first_instance) override {
        Call(this, "DrawIndexedInstanced").u(indices).u(instances).u(first_index).i(base_vertex).u(first_instance);
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "DrawIndexedInstanced");
    }
    void STDMETHODCALLTYPE Dispatch(UINT x, UINT y, UINT z) override {
        Call(this, "Dispatch").u(x).u(y).u(z);
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "Dispatch");
    }
    void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource* dst, UINT64 dst_offset, ID3D12Resource* src,
                                            UINT64 src_offset, UINT64 bytes) override {
        Call(this, "CopyBufferRegion").obj(dst).u(dst_offset).obj(src).u(src_offset).u(bytes);
    }
    void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION* dst, UINT x, UINT y, UINT z,
                                             const D3D12_TEXTURE_COPY_LOCATION* src, const D3D12_BOX* box) override {
        if (capture_copy_tex && copy_tex_count < kCopyTexCap && dst && src) {
            CopyTexCall& rec = copy_tex[copy_tex_count++];
            rec.dst = *dst;
            rec.src = *src;
            rec.x = x;
            rec.y = y;
            rec.z = z;
            rec.has_box = box != nullptr;
            rec.box = box ? *box : D3D12_BOX{};
        }
        Call c(this, "CopyTextureRegion");
        location(c, dst);
        c.u(x).u(y).u(z);
        location(c, src);
        c.raw(box, sizeof(*box));
    }
    void STDMETHODCALLTYPE CopyResource(ID3D12Resource* dst, ID3D12Resource* src) override {
        Call(this, "CopyResource").obj(dst).obj(src);
    }
    void STDMETHODCALLTYPE CopyTiles(ID3D12Resource* tiled, const D3D12_TILED_RESOURCE_COORDINATE* start,
                                     const D3D12_TILE_REGION_SIZE* size, ID3D12Resource* buffer, UINT64 offset,
                                     D3D12_TILE_COPY_FLAGS flags) override {
        Call(this, "CopyTiles").obj(tiled).raw(start, sizeof(*start)).raw(size, sizeof(*size)).obj(buffer).u(offset)
            .u(flags);
    }
    void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource* dst, UINT dst_subresource, ID3D12Resource* src,
                                              UINT src_subresource, DXGI_FORMAT format) override {
        Call(this, "ResolveSubresource").obj(dst).u(dst_subresource).obj(src).u(src_subresource).u(format);
    }
    void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY topology) override {
        Call(this, "IASetPrimitiveTopology").u(topology);
    }
    void STDMETHODCALLTYPE RSSetViewports(UINT n, const D3D12_VIEWPORT* v) override {
        Call(this, "RSSetViewports").u(n).raw(v, n * sizeof(*v));
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "RSSetViewports");
    }
    void STDMETHODCALLTYPE RSSetScissorRects(UINT n, const D3D12_RECT* r) override {
        Call(this, "RSSetScissorRects").u(n).raw(r, n * sizeof(*r));
    }
    void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT factor[4]) override {
        Call(this, "OMSetBlendFactor").raw(factor, 4 * sizeof(FLOAT));
    }
    void STDMETHODCALLTYPE OMSetStencilRef(UINT ref) override {
        Call(this, "OMSetStencilRef").u(ref);
        if (ref == kLatchStencil) close_result = E_OUTOFMEMORY;
    }
    void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState* state) override {
        Call(this, "SetPipelineState").obj(state);
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "SetPipelineState");
    }
    void STDMETHODCALLTYPE ResourceBarrier(UINT n, const D3D12_RESOURCE_BARRIER* barriers) override {
        Call c(this, "ResourceBarrier");
        c.u(n);
        for (UINT k = 0; k < n; ++k) {
            const D3D12_RESOURCE_BARRIER& b = barriers[k];
            c.u(b.Type).u(b.Flags);
            if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
                ++legacy_transition_count;
                last_transition = b.Transition;
                c.obj(b.Transition.pResource).u(b.Transition.Subresource).u(b.Transition.StateBefore)
                    .u(b.Transition.StateAfter);
            } else if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING)
                c.obj(b.Aliasing.pResourceBefore).obj(b.Aliasing.pResourceAfter);
            else
                c.obj(b.UAV.pResource);
        }
    }
    void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList* bundle) override {
        Call(this, "ExecuteBundle").u(static_cast<FakeList*>(bundle)->id);
    }
    void STDMETHODCALLTYPE SetDescriptorHeaps(UINT n, ID3D12DescriptorHeap* const* heaps) override {
        Call c(this, "SetDescriptorHeaps");
        c.u(n);
        for (UINT k = 0; k < n; ++k) c.obj(heaps[k]);
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "SetDescriptorHeaps");
    }
    void STDMETHODCALLTYPE SetComputeRootSignature(ID3D12RootSignature* s) override {
        Call(this, "SetComputeRootSignature").obj(s);
    }
    void STDMETHODCALLTYPE SetGraphicsRootSignature(ID3D12RootSignature* s) override {
        Call(this, "SetGraphicsRootSignature").obj(s);
    }
    void STDMETHODCALLTYPE SetComputeRootDescriptorTable(UINT index, D3D12_GPU_DESCRIPTOR_HANDLE base) override {
        Call(this, "SetComputeRootDescriptorTable").u(index).x(base.ptr);
    }
    void STDMETHODCALLTYPE SetGraphicsRootDescriptorTable(UINT index, D3D12_GPU_DESCRIPTOR_HANDLE base) override {
        Call(this, "SetGraphicsRootDescriptorTable").u(index).x(base.ptr);
    }
    void STDMETHODCALLTYPE SetComputeRoot32BitConstant(UINT index, UINT data, UINT offset) override {
        Call(this, "SetComputeRoot32BitConstant").u(index).u(data).u(offset);
    }
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstant(UINT index, UINT data, UINT offset) override {
        Call(this, "SetGraphicsRoot32BitConstant").u(index).u(data).u(offset);
    }
    void STDMETHODCALLTYPE SetComputeRoot32BitConstants(UINT index, UINT n, const void* data, UINT offset) override {
        Call(this, "SetComputeRoot32BitConstants").u(index).u(n).raw(data, n * sizeof(UINT)).u(offset);
    }
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstants(UINT index, UINT n, const void* data, UINT offset) override {
        Call(this, "SetGraphicsRoot32BitConstants").u(index).u(n).raw(data, n * sizeof(UINT)).u(offset);
    }
    void STDMETHODCALLTYPE SetComputeRootConstantBufferView(UINT index, D3D12_GPU_VIRTUAL_ADDRESS va) override {
        Call(this, "SetComputeRootConstantBufferView").u(index).x(va);
    }
    void STDMETHODCALLTYPE SetGraphicsRootConstantBufferView(UINT index, D3D12_GPU_VIRTUAL_ADDRESS va) override {
        Call(this, "SetGraphicsRootConstantBufferView").u(index).x(va);
    }
    void STDMETHODCALLTYPE SetComputeRootShaderResourceView(UINT index, D3D12_GPU_VIRTUAL_ADDRESS va) override {
        Call(this, "SetComputeRootShaderResourceView").u(index).x(va);
    }
    void STDMETHODCALLTYPE SetGraphicsRootShaderResourceView(UINT index, D3D12_GPU_VIRTUAL_ADDRESS va) override {
        Call(this, "SetGraphicsRootShaderResourceView").u(index).x(va);
    }
    void STDMETHODCALLTYPE SetComputeRootUnorderedAccessView(UINT index, D3D12_GPU_VIRTUAL_ADDRESS va) override {
        Call(this, "SetComputeRootUnorderedAccessView").u(index).x(va);
    }
    void STDMETHODCALLTYPE SetGraphicsRootUnorderedAccessView(UINT index, D3D12_GPU_VIRTUAL_ADDRESS va) override {
        Call(this, "SetGraphicsRootUnorderedAccessView").u(index).x(va);
    }
    void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW* view) override {
        Call(this, "IASetIndexBuffer").raw(view, sizeof(*view));
    }
    void STDMETHODCALLTYPE IASetVertexBuffers(UINT start, UINT n, const D3D12_VERTEX_BUFFER_VIEW* views) override {
        Call(this, "IASetVertexBuffers").u(start).u(n).raw(views, n * sizeof(*views));
    }
    void STDMETHODCALLTYPE SOSetTargets(UINT start, UINT n, const D3D12_STREAM_OUTPUT_BUFFER_VIEW* views) override {
        Call(this, "SOSetTargets").u(start).u(n).raw(views, n * sizeof(*views));
    }
    void STDMETHODCALLTYPE OMSetRenderTargets(UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rtvs, BOOL range,
                                              const D3D12_CPU_DESCRIPTOR_HANDLE* dsv) override {
        Call c(this, "OMSetRenderTargets");
        c.u(n).u(range);
        if (!rtvs) c.s("null");
        else if (range && n) c.cpu(rtvs[0], n);
        else if (!range) for (UINT k = 0; k < n; ++k) c.cpu(rtvs[k], 1);
        if (dsv) c.cpu(*dsv, 1);
        else c.s("null");
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "OMSetRenderTargets");
    }
    void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE view, D3D12_CLEAR_FLAGS flags, FLOAT depth,
                                                 UINT8 stencil, UINT n, const D3D12_RECT* rects) override {
        Call(this, "ClearDepthStencilView").cpu(view, 1).u(flags).f(depth).u(stencil).u(n)
            .raw(rects, n * sizeof(*rects));
    }
    void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE view, const FLOAT rgba[4], UINT n,
                                                 const D3D12_RECT* rects) override {
        Call(this, "ClearRenderTargetView").cpu(view, 1).raw(rgba, 4 * sizeof(FLOAT)).u(n)
            .raw(rects, n * sizeof(*rects));
    }
    void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE gpu,
                                                        D3D12_CPU_DESCRIPTOR_HANDLE view, ID3D12Resource* resource,
                                                        const UINT values[4], UINT n,
                                                        const D3D12_RECT* rects) override {
        Call(this, "ClearUnorderedAccessViewUint").x(gpu.ptr).cpu(view, 1).obj(resource).raw(values, 4 * sizeof(UINT))
            .u(n).raw(rects, n * sizeof(*rects));
    }
    void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE gpu,
                                                         D3D12_CPU_DESCRIPTOR_HANDLE view, ID3D12Resource* resource,
                                                         const FLOAT values[4], UINT n,
                                                         const D3D12_RECT* rects) override {
        Call(this, "ClearUnorderedAccessViewFloat").x(gpu.ptr).cpu(view, 1).obj(resource)
            .raw(values, 4 * sizeof(FLOAT))
            .u(n).raw(rects, n * sizeof(*rects));
    }
    void STDMETHODCALLTYPE DiscardResource(ID3D12Resource* resource, const D3D12_DISCARD_REGION* region) override {
        ++discard_calls;
        Call c(this, "DiscardResource");
        c.obj(resource);
        if (!region) c.s("whole");
        else c.u(region->NumRects).raw(region->pRects, region->NumRects * sizeof(D3D12_RECT))
                 .u(region->FirstSubresource).u(region->NumSubresources);
    }
    void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap* heap, D3D12_QUERY_TYPE kind, UINT index) override {
        Call(this, "BeginQuery").obj(heap).u(kind).u(index);
    }
    void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap* heap, D3D12_QUERY_TYPE kind, UINT index) override {
        Call(this, "EndQuery").obj(heap).u(kind).u(index);
    }
    void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap* heap, D3D12_QUERY_TYPE kind, UINT first, UINT n,
                                            ID3D12Resource* buffer, UINT64 offset) override {
        Call(this, "ResolveQueryData").obj(heap).u(kind).u(first).u(n).obj(buffer).u(offset);
    }
    void STDMETHODCALLTYPE SetPredication(ID3D12Resource* buffer, UINT64 offset, D3D12_PREDICATION_OP op) override {
        Call(this, "SetPredication").obj(buffer).u(offset).u(op);
    }
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override { odd("SetMarker"); }
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override { odd("BeginEvent"); }
    void STDMETHODCALLTYPE EndEvent() override { odd("EndEvent"); }
    void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature* signature, UINT max_count, ID3D12Resource* arguments,
                                           UINT64 argument_offset, ID3D12Resource* counts,
                                           UINT64 count_offset) override {
        Call(this, "ExecuteIndirect").obj(signature).u(max_count).obj(arguments).u(argument_offset).obj(counts)
            .u(count_offset);
    }
    // ID3D12GraphicsCommandList1
    void STDMETHODCALLTYPE AtomicCopyBufferUINT(ID3D12Resource* dst, UINT64 dst_offset, ID3D12Resource* src,
                                                UINT64 src_offset, UINT dependent_count,
                                                ID3D12Resource* const* dependent_resources,
                                                const D3D12_SUBRESOURCE_RANGE_UINT64* dependent_ranges) override {
        Call(this, "AtomicCopyBufferUINT").obj(dst).u(dst_offset).obj(src).u(src_offset).u(dependent_count)
            .u(dependent_resources != nullptr).u(dependent_ranges != nullptr);
    }
    void STDMETHODCALLTYPE AtomicCopyBufferUINT64(ID3D12Resource* dst, UINT64 dst_offset, ID3D12Resource* src,
                                                  UINT64 src_offset, UINT dependent_count,
                                                  ID3D12Resource* const* dependent_resources,
                                                  const D3D12_SUBRESOURCE_RANGE_UINT64* dependent_ranges) override {
        Call(this, "AtomicCopyBufferUINT64").obj(dst).u(dst_offset).obj(src).u(src_offset).u(dependent_count)
            .u(dependent_resources != nullptr).u(dependent_ranges != nullptr);
    }
    void STDMETHODCALLTYPE OMSetDepthBounds(FLOAT low, FLOAT high) override {
        Call(this, "OMSetDepthBounds").f(low).f(high);
    }
    void STDMETHODCALLTYPE SetSamplePositions(UINT per_pixel, UINT pixels, D3D12_SAMPLE_POSITION* positions) override {
        Call(this, "SetSamplePositions").u(per_pixel).u(pixels)
            .raw(positions, size_t{per_pixel} * pixels * sizeof(*positions));
    }
    void STDMETHODCALLTYPE ResolveSubresourceRegion(ID3D12Resource* dst, UINT dst_subresource, UINT x, UINT y,
                                                    ID3D12Resource* src, UINT src_subresource, D3D12_RECT* rect,
                                                    DXGI_FORMAT format, D3D12_RESOLVE_MODE mode) override {
        Call(this, "ResolveSubresourceRegion").obj(dst).u(dst_subresource).u(x).u(y).obj(src).u(src_subresource)
            .raw(rect, sizeof(*rect)).u(format).u(mode);
    }
    void STDMETHODCALLTYPE SetViewInstanceMask(UINT mask) override { Call(this, "SetViewInstanceMask").u(mask); }
    // ID3D12GraphicsCommandList2, 3
    void STDMETHODCALLTYPE WriteBufferImmediate(UINT count, const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER* params,
                                                const D3D12_WRITEBUFFERIMMEDIATE_MODE* modes) override {
        Call(this, "WriteBufferImmediate").u(count).raw(params, size_t{count} * sizeof(*params))
            .raw(modes, size_t{count} * sizeof(*modes));
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "WriteBufferImmediate");
    }
    void STDMETHODCALLTYPE SetProtectedResourceSession(ID3D12ProtectedResourceSession*) override {
        odd("SetProtectedResourceSession");
    }
    // One beginning or one ending access, by content: its type, its parameters, and a resolve's two resources,
    // its subresource count and the parameters it points at. A resolve's pSubresourceParameters is read here, so
    // an entry that kept the caller's pointer instead of a copy shows up as the garbled bytes.
    static void beginning(Call& c, const D3D12_RENDER_PASS_BEGINNING_ACCESS& a) {
        c.u(a.Type);
        if (a.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR) c.raw(&a.Clear, sizeof(a.Clear));
        else c.raw(&a.PreserveLocal, sizeof(a.PreserveLocal));
    }
    static void ending(Call& c, const D3D12_RENDER_PASS_ENDING_ACCESS& a) {
        c.u(a.Type);
        if (a.Type != D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_RESOLVE) {
            c.raw(&a.PreserveLocal, sizeof(a.PreserveLocal));
            return;
        }
        c.obj(a.Resolve.pSrcResource).obj(a.Resolve.pDstResource).u(a.Resolve.SubresourceCount)
            .u(a.Resolve.Format).u(a.Resolve.ResolveMode).u(a.Resolve.PreserveResolveSource != FALSE)
            .raw(a.Resolve.pSubresourceParameters,
                 size_t{a.Resolve.SubresourceCount} * sizeof(*a.Resolve.pSubresourceParameters));
    }
    // ID3D12GraphicsCommandList4
    void STDMETHODCALLTYPE BeginRenderPass(UINT count, const D3D12_RENDER_PASS_RENDER_TARGET_DESC* targets,
                                           const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* depth_stencil,
                                           D3D12_RENDER_PASS_FLAGS flags) override {
        Call c(this, "BeginRenderPass");
        c.u(count).u(flags);
        for (UINT i = 0; i < (targets ? count : 0u); ++i) {
            c.cpu(targets[i].cpuDescriptor, 1);
            beginning(c, targets[i].BeginningAccess);
            ending(c, targets[i].EndingAccess);
        }
        if (!depth_stencil) {
            c.s("no depth stencil");
            return;
        }
        c.cpu(depth_stencil->cpuDescriptor, 1);
        beginning(c, depth_stencil->DepthBeginningAccess);
        beginning(c, depth_stencil->StencilBeginningAccess);
        ending(c, depth_stencil->DepthEndingAccess);
        ending(c, depth_stencil->StencilEndingAccess);
    }
    void STDMETHODCALLTYPE EndRenderPass() override { Call(this, "EndRenderPass"); }
    void STDMETHODCALLTYPE InitializeMetaCommand(ID3D12MetaCommand*, const void*, SIZE_T) override {
        odd("InitializeMetaCommand");
    }
    void STDMETHODCALLTYPE ExecuteMetaCommand(ID3D12MetaCommand*, const void*, SIZE_T) override {
        odd("ExecuteMetaCommand");
    }
    void STDMETHODCALLTYPE BuildRaytracingAccelerationStructure(
        const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC* desc, UINT n,
        const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC* info) override {
        Call c(this, "BuildRaytracingAccelerationStructure");
        c.x(desc->DestAccelerationStructureData);
        build_inputs(c, desc->Inputs);
        c.x(desc->SourceAccelerationStructureData).x(desc->ScratchAccelerationStructureData).u(n);
        for (UINT k = 0; k < n; ++k) c.x(info[k].DestBuffer).u(info[k].InfoType);
    }
    // The inputs of a build or a prebuild query, with every CPU structure they point to.
    static void build_inputs(Call& c, const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs) {
        c.u(inputs.Type).u(inputs.Flags).u(inputs.NumDescs).u(inputs.DescsLayout);
        if (inputs.Type == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL) {
            for (UINT k = 0; k < inputs.NumDescs; ++k)
                geometry(c, inputs.DescsLayout == D3D12_ELEMENTS_LAYOUT_ARRAY ? &inputs.pGeometryDescs[k]
                                                                              : inputs.ppGeometryDescs[k]);
        } else if (static_cast<UINT>(inputs.Type) == rt12::kOmmArrayType) {
            const rt12::ArrayDesc* a = rt12::array_desc(inputs);
            if (!a) {
                c.s("null");
            } else {
                c.u(a->NumOmmHistogramEntries).x(a->InputBuffer).x(a->PerOmmDescs.StartAddress)
                    .u(a->PerOmmDescs.StrideInBytes);
                for (UINT k = 0; a->pOmmHistogram && k < a->NumOmmHistogramEntries; ++k)
                    c.u(a->pOmmHistogram[k].Count).u(a->pOmmHistogram[k].SubdivisionLevel)
                        .u(a->pOmmHistogram[k].Format);
            }
        } else {
            c.x(inputs.InstanceDescs);
        }
    }
    void STDMETHODCALLTYPE EmitRaytracingAccelerationStructurePostbuildInfo(
        const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC* desc, UINT n,
        const D3D12_GPU_VIRTUAL_ADDRESS* sources) override {
        Call(this, "EmitRaytracingAccelerationStructurePostbuildInfo").x(desc->DestBuffer).u(desc->InfoType).u(n)
            .raw(sources, n * sizeof(*sources));
    }
    void STDMETHODCALLTYPE CopyRaytracingAccelerationStructure(
        D3D12_GPU_VIRTUAL_ADDRESS dst, D3D12_GPU_VIRTUAL_ADDRESS src,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE mode) override {
        Call(this, "CopyRaytracingAccelerationStructure").x(dst).x(src).u(mode);
    }
    void STDMETHODCALLTYPE SetPipelineState1(ID3D12StateObject* state) override {
        Call(this, "SetPipelineState1").obj(state);
    }
    void STDMETHODCALLTYPE DispatchRays(const D3D12_DISPATCH_RAYS_DESC* d) override {
        Call(this, "DispatchRays").x(d->RayGenerationShaderRecord.StartAddress)
            .u(d->RayGenerationShaderRecord.SizeInBytes)
            .x(d->MissShaderTable.StartAddress).u(d->MissShaderTable.SizeInBytes).u(d->MissShaderTable.StrideInBytes)
            .x(d->HitGroupTable.StartAddress).u(d->HitGroupTable.SizeInBytes).u(d->HitGroupTable.StrideInBytes)
            .x(d->CallableShaderTable.StartAddress).u(d->CallableShaderTable.SizeInBytes)
            .u(d->CallableShaderTable.StrideInBytes).u(d->Width).u(d->Height).u(d->Depth);
    }
    // ID3D12GraphicsCommandList5
    void STDMETHODCALLTYPE RSSetShadingRate(D3D12_SHADING_RATE rate,
                                            const D3D12_SHADING_RATE_COMBINER* combiners) override {
        Call(this, "RSSetShadingRate").u(rate)
            .raw(combiners, D3D12_RS_SET_SHADING_RATE_COMBINER_COUNT * sizeof(*combiners));
    }
    void STDMETHODCALLTYPE RSSetShadingRateImage(ID3D12Resource* image) override {
        Call(this, "RSSetShadingRateImage").obj(image);
    }
    // ID3D12GraphicsCommandList6
    void STDMETHODCALLTYPE DispatchMesh(UINT x, UINT y, UINT z) override {
        Call(this, "DispatchMesh").u(x).u(y).u(z);
    }
    // ID3D12GraphicsCommandList7. Every group's own array is read here, so an entry that kept the caller's
    // pointer instead of a copy shows up as garbled values; the resources go through obj(), which also checks
    // that they are alive.
    void STDMETHODCALLTYPE Barrier(UINT32 count, const D3D12_BARRIER_GROUP* groups) override {
        Call c(this, "Barrier");
        c.u(count);
        const uint64_t call = barrier_calls.fetch_add(1);
        if (call < kBarrierCalls) barrier_call_groups[call] = groups ? count : 0u;
        for (UINT32 i = 0; i < (groups ? count : 0u); ++i) {
            const D3D12_BARRIER_GROUP& g = groups[i];
            c.u(g.Type).u(g.NumBarriers);
            if (i < kBarrierGroups) {
                barrier_types[i] = static_cast<UINT32>(g.Type);
                barrier_counts[i] = g.NumBarriers;
            }
            for (UINT32 k = 0; k < g.NumBarriers; ++k) {
                if (g.Type == D3D12_BARRIER_TYPE_GLOBAL) {
                    const D3D12_GLOBAL_BARRIER& b = g.pGlobalBarriers[k];
                    c.x(static_cast<unsigned>(b.SyncBefore)).x(static_cast<unsigned>(b.SyncAfter))
                        .x(static_cast<unsigned>(b.AccessBefore)).x(static_cast<unsigned>(b.AccessAfter));
                    barrier_global_sync = static_cast<unsigned>(b.SyncBefore);
                    barrier_global[0] = static_cast<unsigned>(b.SyncBefore);
                    barrier_global[1] = static_cast<unsigned>(b.SyncAfter);
                    barrier_global[2] = static_cast<unsigned>(b.AccessBefore);
                    barrier_global[3] = static_cast<unsigned>(b.AccessAfter);
                } else if (g.Type == D3D12_BARRIER_TYPE_TEXTURE) {
                    const D3D12_TEXTURE_BARRIER& b = g.pTextureBarriers[k];
                    c.x(static_cast<unsigned>(b.SyncBefore)).x(static_cast<unsigned>(b.SyncAfter))
                        .x(static_cast<unsigned>(b.AccessBefore)).x(static_cast<unsigned>(b.AccessAfter))
                        .x(static_cast<unsigned>(b.LayoutBefore)).x(static_cast<unsigned>(b.LayoutAfter)).obj(b.pResource)
                        .raw(&b.Subresources, sizeof(b.Subresources)).x(static_cast<unsigned>(b.Flags));
                    barrier_layouts[0] = static_cast<unsigned>(b.LayoutBefore);
                    barrier_layouts[1] = static_cast<unsigned>(b.LayoutAfter);
                    barrier_flags = static_cast<unsigned>(b.Flags);
                    barrier_texture = b.pResource;
                } else {
                    const D3D12_BUFFER_BARRIER& b = g.pBufferBarriers[k];
                    c.x(static_cast<unsigned>(b.SyncBefore)).x(static_cast<unsigned>(b.SyncAfter))
                        .x(static_cast<unsigned>(b.AccessBefore)).x(static_cast<unsigned>(b.AccessAfter))
                        .obj(b.pResource).u(b.Offset).u(b.Size);
                    barrier_buffer = b.pResource;
                    barrier_offset = b.Offset;
                    barrier_size = b.Size;
                }
            }
        }
    }
};

Call::Call(FakeList* list, const char* name) : l_(list), text_(!list->quiet) {
    if (l_->inside.fetch_add(1) != 0) ++l_->crossed;
    if (!l_->refs.load()) ++l_->stale;
    const bool own = GetCurrentThreadId() == l_->caller.load();
    if (l_->gate && !own && WaitForSingleObject(l_->gate, 5000) != WAIT_OBJECT_0) ++l_->gate_timeouts;
    spin(l_->delay_ns);
    ++l_->calls;
    if (own) ++l_->caller_calls;
    if (t_alloc_tag.tag) ++l_->tagged_calls;
    if (text_) {
        l_->log += name;
        l_->log += '(';
    }
}
Call::~Call() {
    if (text_) l_->log += ")\n";
    l_->inside.fetch_sub(1);
}
void Call::put(const char* format, ...) {
    char text[64];
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (n > 0) l_->log.append(text, static_cast<size_t>(n) < sizeof(text) ? static_cast<size_t>(n) : sizeof(text) - 1);
}
Call& Call::u(uint64_t v) {
    if (text_) put("%llu,", static_cast<unsigned long long>(v));
    return *this;
}
Call& Call::i(int64_t v) {
    if (text_) put("%lld,", static_cast<long long>(v));
    return *this;
}
Call& Call::f(double v) {
    if (text_) put("%.9g,", v);
    return *this;
}
Call& Call::x(uint64_t v) {
    if (text_) put("%llx,", static_cast<unsigned long long>(v));
    return *this;
}
Call& Call::s(const char* text) {
    if (text_) {
        l_->log += text;
        l_->log += ',';
    }
    return *this;
}
Call& Call::obj(const void* p) {
    const auto* t = static_cast<const Thing*>(p);
    if (t && !t->refs.load()) ++l_->stale;
    if (text_) {
        if (t) put("#%u,", t->id);
        else s("0");
    }
    return *this;
}
Call& Call::raw(const void* p, size_t bytes) {
    if (!text_) return *this;
    if (!p) return s("null");
    static const char hex[] = "0123456789abcdef";
    const auto* b = static_cast<const uint8_t*>(p);
    l_->log += '[';
    for (size_t k = 0; k < bytes; ++k) {
        l_->log += hex[b[k] >> 4];
        l_->log += hex[b[k] & 15];
    }
    l_->log += "],";
    return *this;
}
Call& Call::cpu(D3D12_CPU_DESCRIPTOR_HANDLE handle, UINT n) {
    if (!text_) return *this;
    if (!handle.ptr) return s("null");
    return raw(reinterpret_cast<const void*>(handle.ptr), size_t{n} * kDescriptor);
}

// Records the engine calls of the watched list at its Reset and at its final Release.
class FakeAllocator final : public Child<ID3D12CommandAllocator> {
public:
    FakeList* watched = nullptr;
    void (*on_alloc_event)(void* ctx, const char* what) = nullptr;
    void* on_alloc_event_ctx = nullptr;
    std::atomic<uint64_t> calls_at_reset{UINT64_MAX}, calls_at_release{UINT64_MAX};
    HRESULT STDMETHODCALLTYPE Reset() override {
        calls_at_reset = watched ? watched->calls.load() : 0;
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "AllocatorReset");
        return S_OK;
    }
    void final_release() override {
        calls_at_release = watched ? watched->calls.load() : 0;
        if (on_alloc_event) on_alloc_event(on_alloc_event_ctx, "AllocatorRelease");
    }
};

class FakeDevice;
// A replay ring's snapshot heap: kDescriptor bytes per descriptor, CPU addresses as handles.
class FakeHeap final : public Child<ID3D12DescriptorHeap> {
public:
    FakeHeap(FakeDevice* owner, const D3D12_DESCRIPTOR_HEAP_DESC& d)
        : device_(owner), desc_(d), words_(d.NumDescriptors) {}
    void final_release() override;
    D3D12_DESCRIPTOR_HEAP_DESC STDMETHODCALLTYPE GetDesc() override { return desc_; }
    D3D12_CPU_DESCRIPTOR_HANDLE STDMETHODCALLTYPE GetCPUDescriptorHandleForHeapStart() override {
        return {reinterpret_cast<SIZE_T>(words_.data())};
    }
    D3D12_GPU_DESCRIPTOR_HANDLE STDMETHODCALLTYPE GetGPUDescriptorHandleForHeapStart() override { return {0}; }

private:
    FakeDevice* device_;
    D3D12_DESCRIPTOR_HEAP_DESC desc_;
    std::vector<uint64_t> words_;
};

// The engine device: descriptor heaps, descriptor copies and command allocators, and for section 12 the OPTIONS5
// query and the three ID3D12Device5 entries of raytracing tier 1.2 (prebuild, driver matching identifier, state
// object). Anything else counts as unexpected.
class FakeWorkGraph;
class FakeDevice final : public Object<ID3D12Device10> {
public:
    // CreateSamplerFeedbackUnorderedAccessView (Profile F3)
    std::atomic<uint32_t> sf_uav_calls{0};
    ID3D12Resource* sf_uav_target = nullptr;
    ID3D12Resource* sf_uav_feedback = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE sf_uav_dest{};
    bool fail_heaps = false;
    // OPTIONS5: answered only with options5 set, with options5_hr and options5_tier; every query counted.
    bool options5 = false;
    HRESULT options5_hr = S_OK;
    D3D12_RAYTRACING_TIER options5_tier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    std::atomic<uint32_t> options5_queries{0};
    // FORMAT_SUPPORT: answered only with format_support set (section 14); every query counted.
    bool format_support = false;
    std::atomic<uint32_t> format_queries{0};
    // GetRaytracingAccelerationStructurePrebuildInfo: the inputs logged on prebuild_log's list, prebuild_answer given.
    FakeList* prebuild_log = nullptr;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild_answer{};
    std::atomic<uint32_t> prebuilds{0};
    // CheckDriverMatchingIdentifier: what it was given, identifier_answer returned.
    D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS identifier_answer = D3D12_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE;
    std::atomic<uint32_t> identifiers{0};
    D3D12_SERIALIZED_DATA_TYPE identifier_type{};
    D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER identifier{};
    // CreateStateObject / AddToStateObject capture (BD-496).
    struct CapturedAssoc {
        D3D12_STATE_SUBOBJECT_TYPE type{};
        const void* root = nullptr;
        std::vector<std::wstring> names;
    };
    struct CapturedImport {
        const void* collection = nullptr;
        std::vector<std::pair<std::wstring, std::wstring>> exports;
    };
    struct CapturedStateObject {
        D3D12_STATE_OBJECT_TYPE type{};
        const void* parent = nullptr;
        bool is_addition = false;
        UINT num_subobjects = 0;
        const D3D12_STATE_SUBOBJECT* raw_subobjects = nullptr;
        std::vector<const void*> globals;
        std::vector<const void*> locals;
        std::vector<UINT> configs;
        std::vector<CapturedImport> imports;
        std::vector<CapturedAssoc> associations;
        std::vector<D3D12_RAYTRACING_SHADER_CONFIG> shader_configs;
        std::vector<D3D12_RAYTRACING_PIPELINE_CONFIG1> pipeline_configs;
    };
    std::atomic<uint32_t> state_objects{0};
    std::vector<UINT> state_object_types;
    UINT pipeline_flags = 0;
    CapturedStateObject last_so;
    void record_state_object(const D3D12_STATE_OBJECT_DESC* desc, ID3D12StateObject* parent, bool is_addition);
    // CreateStateObject of an EXECUTABLE: the work graph description it was given (describe_graph) and the object it
    // handed out (FakeWorkGraph), and how many of those are alive.
    std::string graph_desc;
    FakeWorkGraph* last_graph = nullptr;
    std::atomic<uint32_t> graphs_live{0};
    std::atomic<uint32_t> heaps_made{0}, heaps_live{0};
    std::atomic<uint64_t> copies{0}, unexpected{0};
    FakeAllocator allocators[64];
    std::atomic<uint32_t> allocators_made{0};
    // BD-503: opt-in placed resource stubbing for OpenHeapAndResource + CreatePlacedResource tests.
    bool allow_placed = false;
    uint32_t placed_calls = 0;
    UINT64 last_placed_offset = 0;
    D3D12_RESOURCE_STATES last_placed_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_DESC1 last_placed_desc{};

    template <class T> T odd(T value) {
        ++unexpected;
        return value;
    }
    HRESULT none(void** out) {
        if (out) *out = nullptr;
        return odd(E_NOTIMPL);
    }
    UINT STDMETHODCALLTYPE GetNodeCount() override { return odd(1u); }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC*, REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID riid, void** out) override {
        const uint32_t n = allocators_made++;
        if (riid != __uuidof(ID3D12CommandAllocator) || n >= std::size(allocators)) {
            *out = nullptr;
            return E_OUTOFMEMORY;
        }
        *out = static_cast<ID3D12CommandAllocator*>(&allocators[n]);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID,
                                                          void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID,
                                                         void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE, ID3D12CommandAllocator*,
                                                ID3D12PipelineState*, REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE feature, void* data, UINT size) override {
        // FORMAT_SUPPORT (section 14): answered only with format_support set. The three scan-out formats are 2D
        // textures that sample and render; R10G10B10_XR_BIAS_A2_UNORM is no 2D texture; every other format fails.
        if (feature == D3D12_FEATURE_FORMAT_SUPPORT && format_support) {
            ++format_queries;
            if (!data || size != sizeof(D3D12_FEATURE_DATA_FORMAT_SUPPORT)) return E_INVALIDARG;
            auto* s = static_cast<D3D12_FEATURE_DATA_FORMAT_SUPPORT*>(data);
            s->Support1 = D3D12_FORMAT_SUPPORT1_NONE;
            s->Support2 = D3D12_FORMAT_SUPPORT2_NONE;
            switch (s->Format) {
            case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R10G10B10A2_UNORM:
                s->Support1 = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE |
                              D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
                return S_OK;
            case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM: return S_OK;
            default: return E_FAIL;
            }
        }
        if (feature != D3D12_FEATURE_D3D12_OPTIONS5 || !options5) return odd(E_NOTIMPL);
        ++options5_queries;
        if (FAILED(options5_hr)) return options5_hr;
        if (!data || size != sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS5)) return E_INVALIDARG;
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 o{};
        o.RaytracingTier = options5_tier;
        std::memcpy(data, &o, sizeof(o));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* d, REFIID riid,
                                                   void** out) override {
        *out = nullptr;
        if (fail_heaps || riid != __uuidof(ID3D12DescriptorHeap)) return E_OUTOFMEMORY;
        auto* heap = new FakeHeap(this, *d);
        ++heaps_made;
        ++heaps_live;
        *out = static_cast<ID3D12DescriptorHeap*>(heap);
        return S_OK;
    }
    UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override { return kDescriptor; }
    Thing root_signature;                                   // what CreateRootSignature hands out (BD-046)
    Thing* next_root_signature = nullptr;
    HRESULT root_signature_refusal = S_OK;                  // a failure here: the engine refuses the next one
    UINT root_signature_calls = 0;
    UINT last_root_node_mask = 0xDEADBEEFu;
    SIZE_T last_root_blob_bytes = 0;
    uint32_t last_root_rts0_version = 0;
    uint32_t last_root_param_count = 0;
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT node_mask, const void* blob, SIZE_T blob_bytes, REFIID,
                                                  void** out) override {
        if (!out) return E_INVALIDARG;
        ++root_signature_calls;
        last_root_node_mask = node_mask;
        last_root_blob_bytes = blob_bytes;
        last_root_rts0_version = 0;
        last_root_param_count = 0;
        if (blob && blob_bytes >= 52) {
            const auto* bytes = static_cast<const uint8_t*>(blob);
            std::memcpy(&last_root_rts0_version, bytes + 44, sizeof(uint32_t));
            std::memcpy(&last_root_param_count, bytes + 48, sizeof(uint32_t));
        }
        if (FAILED(root_signature_refusal)) {
            const HRESULT hr = root_signature_refusal;
            root_signature_refusal = S_OK;
            *out = nullptr;
            return hr;
        }
        Thing* rs = next_root_signature ? next_root_signature : &root_signature;
        next_root_signature = nullptr;
        if (rs == &root_signature) root_signature.id = 900;
        rs->AddRef();
        *out = rs;
        return S_OK;
    }
    void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC*,
                                                   D3D12_CPU_DESCRIPTOR_HANDLE) override {
        odd(0);
    }
    void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*,
                                                    D3D12_CPU_DESCRIPTOR_HANDLE) override {
        odd(0);
    }
    void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource*, ID3D12Resource*,
                                                     const D3D12_UNORDERED_ACCESS_VIEW_DESC*,
                                                     D3D12_CPU_DESCRIPTOR_HANDLE) override {
        odd(0);
    }
    void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*,
                                                  D3D12_CPU_DESCRIPTOR_HANDLE) override {
        odd(0);
    }
    void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC*,
                                                  D3D12_CPU_DESCRIPTOR_HANDLE) override {
        odd(0);
    }
    void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override { odd(0); }
    void STDMETHODCALLTYPE CopyDescriptors(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT,
                                           const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*,
                                           D3D12_DESCRIPTOR_HEAP_TYPE) override {
        odd(0);
    }
    void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT n, D3D12_CPU_DESCRIPTOR_HANDLE dst,
                                                 D3D12_CPU_DESCRIPTOR_HANDLE src, D3D12_DESCRIPTOR_HEAP_TYPE) override {
        std::memcpy(reinterpret_cast<void*>(dst.ptr), reinterpret_cast<const void*>(src.ptr), size_t{n} * kDescriptor);
        ++copies;
    }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT, UINT,
                                                                               const D3D12_RESOURCE_DESC*) override {
        if (allow_placed) return {65536, 65536};
        return odd(D3D12_RESOURCE_ALLOCATION_INFO{});
    }
    D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE) override {
        return odd(D3D12_HEAP_PROPERTIES{});
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                      const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                      const D3D12_CLEAR_VALUE*, REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC*, REFIID, void** out) override { return none(out); }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*,
                                                   D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID,
                                                   void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                     const D3D12_CLEAR_VALUE*, REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR,
                                                 HANDLE*) override {
        return odd(E_NOTIMPL);
    }
    HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void** out) override { return none(out); }
    HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) override { return odd(E_NOTIMPL); }
    HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return odd(E_NOTIMPL); }
    HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return odd(E_NOTIMPL); }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64, D3D12_FENCE_FLAGS, REFIID, void** out) override { return none(out); }
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return odd(S_OK); }
    void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC*, UINT, UINT, UINT64,
                                                 D3D12_PLACED_SUBRESOURCE_FOOTPRINT*, UINT*, UINT64*,
                                                 UINT64*) override {
        odd(0);
    }
    HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC*, REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) override { return odd(E_NOTIMPL); }
    HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID,
                                                     void** out) override {
        return none(out);
    }
    void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT*, D3D12_PACKED_MIP_INFO*, D3D12_TILE_SHAPE*, UINT*,
                                             UINT, D3D12_SUBRESOURCE_TILING*) override {
        odd(0);
    }
    LUID STDMETHODCALLTYPE GetAdapterLuid() override { return odd(LUID{}); }
    // ID3D12Device1
    HRESULT STDMETHODCALLTYPE CreatePipelineLibrary(const void*, SIZE_T, REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE SetEventOnMultipleFenceCompletion(ID3D12Fence* const*, const UINT64*, UINT,
                                                                D3D12_MULTIPLE_FENCE_WAIT_FLAGS, HANDLE) override {
        return odd(E_NOTIMPL);
    }
    HRESULT STDMETHODCALLTYPE SetResidencyPriority(UINT, ID3D12Pageable* const*,
                                                   const D3D12_RESIDENCY_PRIORITY*) override {
        return odd(E_NOTIMPL);
    }
    // ID3D12Device2
    HRESULT STDMETHODCALLTYPE CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID,
                                                  void** out) override {
        return none(out);
    }
    // ID3D12Device3
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromAddress(const void*, REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromFileMapping(HANDLE, REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE EnqueueMakeResident(D3D12_RESIDENCY_FLAGS, UINT, ID3D12Pageable* const*,
                                                  ID3D12Fence*, UINT64) override {
        return odd(E_NOTIMPL);
    }
    FakeList* created_lists = nullptr;
    uint32_t created_list_count = 0;
    uint32_t created_list_next = 0;
    // ID3D12Device4
    HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT, D3D12_COMMAND_LIST_TYPE type, D3D12_COMMAND_LIST_FLAGS, REFIID,
                                                 void** out) override {
        if (created_lists && out) {
            if (created_list_next >= created_list_count) return E_FAIL;
            FakeList& fl = created_lists[created_list_next++];
            fl.type = type;
            fl.AddRef();
            *out = static_cast<ID3D12GraphicsCommandList*>(&fl);
            return S_OK;
        }
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession(const D3D12_PROTECTED_RESOURCE_SESSION_DESC*, REFIID,
                                                             void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource1(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateHeap1(const D3D12_HEAP_DESC*, ID3D12ProtectedResourceSession*, REFIID,
                                          void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource1(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                      const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                      REFIID, void** out) override {
        return none(out);
    }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo1(
        UINT, UINT, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_ALLOCATION_INFO1*) override {
        return odd(D3D12_RESOURCE_ALLOCATION_INFO{});
    }
    // ID3D12Device5
    HRESULT STDMETHODCALLTYPE CreateLifetimeTracker(ID3D12LifetimeOwner*, REFIID, void** out) override {
        return none(out);
    }
    void STDMETHODCALLTYPE RemoveDevice() override { odd(0); }
    HRESULT STDMETHODCALLTYPE EnumerateMetaCommands(UINT*, D3D12_META_COMMAND_DESC*) override {
        return odd(E_NOTIMPL);
    }
    HRESULT STDMETHODCALLTYPE EnumerateMetaCommandParameters(REFGUID, D3D12_META_COMMAND_PARAMETER_STAGE, UINT*,
                                                             UINT*, D3D12_META_COMMAND_PARAMETER_DESC*) override {
        return odd(E_NOTIMPL);
    }
    HRESULT STDMETHODCALLTYPE CreateMetaCommand(REFGUID, UINT, const void*, SIZE_T, REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreateStateObject(const D3D12_STATE_OBJECT_DESC* desc, REFIID riid,
                                                void** out) override;
    void STDMETHODCALLTYPE GetRaytracingAccelerationStructurePrebuildInfo(
        const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS* inputs,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO* info) override {
        ++prebuilds;
        if (prebuild_log) {
            Call c(prebuild_log, "GetRaytracingAccelerationStructurePrebuildInfo");
            FakeList::build_inputs(c, *inputs);
        }
        *info = prebuild_answer;
    }
    D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS STDMETHODCALLTYPE CheckDriverMatchingIdentifier(
        D3D12_SERIALIZED_DATA_TYPE type, const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER* given) override {
        ++identifiers;
        identifier_type = type;
        identifier = *given;
        return identifier_answer;
    }
    // ID3D12Device6
    HRESULT STDMETHODCALLTYPE SetBackgroundProcessingMode(D3D12_BACKGROUND_PROCESSING_MODE, D3D12_MEASUREMENTS_ACTION,
                                                          HANDLE, BOOL*) override {
        return odd(E_NOTIMPL);
    }
    // ID3D12Device7
    HRESULT STDMETHODCALLTYPE AddToStateObject(const D3D12_STATE_OBJECT_DESC* desc, ID3D12StateObject* parent,
                                               REFIID riid, void** out) override;
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession1(const D3D12_PROTECTED_RESOURCE_SESSION_DESC1*, REFIID,
                                                              void** out) override {
        return none(out);
    }
    // ID3D12Device8
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo2(
        UINT, UINT, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_ALLOCATION_INFO1*) override {
        if (allow_placed) return {65536, 65536};
        return odd(D3D12_RESOURCE_ALLOCATION_INFO{});
    }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource2(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource1(ID3D12Heap*, UINT64 offset, const D3D12_RESOURCE_DESC1* desc,
                                                    D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE*, REFIID,
                                                    void** out) override {
        if (allow_placed && out && desc) {
            struct PlacedObj final : Child<ID3D12Resource> {
                D3D12_RESOURCE_DESC d{};
                D3D12_GPU_VIRTUAL_ADDRESS va = 0;
                HRESULT STDMETHODCALLTYPE Map(UINT, const D3D12_RANGE*, void**) override { return E_NOTIMPL; }
                void STDMETHODCALLTYPE Unmap(UINT, const D3D12_RANGE*) override {}
                D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { return d; }
                D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override { return va; }
                HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT, UINT) override {
                    return E_NOTIMPL;
                }
                HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D12_BOX*) override {
                    return E_NOTIMPL;
                }
                HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS*) override {
                    return E_NOTIMPL;
                }
                void final_release() override { delete this; }
            };
            ++placed_calls;
            last_placed_offset = offset;
            last_placed_state = state;
            last_placed_desc = *desc;
            auto* obj = new (std::nothrow) PlacedObj();
            if (!obj) return E_OUTOFMEMORY;
            obj->d.Dimension = desc->Dimension;
            obj->d.Alignment = desc->Alignment;
            obj->d.Width = desc->Width;
            obj->d.Height = desc->Height;
            obj->d.DepthOrArraySize = desc->DepthOrArraySize;
            obj->d.MipLevels = desc->MipLevels;
            obj->d.Format = desc->Format;
            obj->d.SampleDesc = desc->SampleDesc;
            obj->d.Layout = desc->Layout;
            obj->d.Flags = desc->Flags;
            obj->va = desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? (0x20000000ull + offset) : 0ull;
            *out = static_cast<ID3D12Resource*>(obj);
            return S_OK;
        }
        return none(out);
    }
    void STDMETHODCALLTYPE CreateSamplerFeedbackUnorderedAccessView(ID3D12Resource* targeted, ID3D12Resource* feedback,
                                                                    D3D12_CPU_DESCRIPTOR_HANDLE dest) override {
        ++sf_uav_calls;
        sf_uav_target = targeted;
        sf_uav_feedback = feedback;
        sf_uav_dest = dest;
    }
    void STDMETHODCALLTYPE GetCopyableFootprints1(const D3D12_RESOURCE_DESC1*, UINT, UINT, UINT64,
                                                  D3D12_PLACED_SUBRESOURCE_FOOTPRINT*, UINT*, UINT64*,
                                                  UINT64*) override {
        odd(0);
    }
    // ID3D12Device9
    HRESULT STDMETHODCALLTYPE CreateShaderCacheSession(const D3D12_SHADER_CACHE_SESSION_DESC*, REFIID,
                                                       void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAGS,
                                                 D3D12_SHADER_CACHE_CONTROL_FLAGS) override {
        return odd(E_NOTIMPL);
    }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue1(const D3D12_COMMAND_QUEUE_DESC*, REFIID, REFIID,
                                                  void** out) override {
        return none(out);
    }
    // ID3D12Device10
    HRESULT STDMETHODCALLTYPE CreateCommittedResource3(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                       const D3D12_RESOURCE_DESC1*, D3D12_BARRIER_LAYOUT,
                                                       const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                       UINT32, const DXGI_FORMAT*, REFIID, void** out) override {
        return none(out);
    }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource2(ID3D12Heap* heap, UINT64 offset, const D3D12_RESOURCE_DESC1* desc,
                                                    D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE* cv, UINT32,
                                                    const DXGI_FORMAT*, REFIID riid, void** out) override {
        return CreatePlacedResource1(heap, offset, desc, D3D12_RESOURCE_STATE_COMMON, cv, riid, out);
    }
    HRESULT STDMETHODCALLTYPE CreateReservedResource2(const D3D12_RESOURCE_DESC*, D3D12_BARRIER_LAYOUT,
                                                      const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*,
                                                      UINT32, const DXGI_FORMAT*, REFIID, void** out) override {
        return none(out);
    }
};

void FakeHeap::final_release() {
    --device_->heaps_live;
    delete this;
}

class FakeFence final : public Child<ID3D12Fence> {
public:
    std::atomic<UINT64> value{0};
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return value.load(); }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Signal(UINT64 v) override {
        value = v;
        return S_OK;
    }
};

// An engine queue whose work completes at once. It records the engine calls of the first list it is given.
class FakeQueue final : public Child<ID3D12CommandQueue> {
public:
    uint64_t calls_at_execute = UINT64_MAX;
    uint32_t execute_calls = 0, signal_calls = 0, fail_signal_at = 0, copy_tile_mappings_calls = 0;
    uint32_t update_tile_mappings_calls = 0;
    ID3D12Heap* last_tile_heap = nullptr;
    HRESULT signal_failure = E_FAIL;
    bool delay_signals = false;
    void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*,
                                              const D3D12_TILE_REGION_SIZE*, ID3D12Heap* heap, UINT,
                                              const D3D12_TILE_RANGE_FLAGS*, const UINT*, const UINT*,
                                              D3D12_TILE_MAPPING_FLAGS) override {
        ++update_tile_mappings_calls;
        last_tile_heap = heap;
    }
    void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, ID3D12Resource*,
                                            const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*,
                                            D3D12_TILE_MAPPING_FLAGS) override {
        ++copy_tile_mappings_calls;
    }
    void STDMETHODCALLTYPE ExecuteCommandLists(UINT n, ID3D12CommandList* const* lists) override {
        ++execute_calls;
        if (n) calls_at_execute = static_cast<FakeList*>(lists[0])->calls.load();
    }
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override {
        if (++signal_calls == fail_signal_at) return signal_failure;
        return delay_signals ? S_OK : fence->Signal(value);
    }
    uint32_t wait_calls = 0;
    HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence*, UINT64) override { ++wait_calls; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64* frequency) override {
        *frequency = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64* gpu, UINT64* cpu) override {
        *gpu = *cpu = 0;
        return S_OK;
    }
    D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return {}; }
};

// Records the engine calls of the watched list when the stack size is set.
class FakeProperties final : public Unknown<ID3D12StateObjectProperties> {
public:
    FakeList* watched = nullptr;
    UINT64 size = 0;
    uint64_t calls_at_set = UINT64_MAX;
    void* STDMETHODCALLTYPE GetShaderIdentifier(LPCWSTR) override { return nullptr; }
    UINT64 STDMETHODCALLTYPE GetShaderStackSize(LPCWSTR) override { return 0; }
    UINT64 STDMETHODCALLTYPE GetPipelineStackSize() override { return size; }
    void STDMETHODCALLTYPE SetPipelineStackSize(UINT64 bytes) override {
        size = bytes;
        calls_at_set = watched ? watched->calls.load() : 0;
    }
};

// What FakeDevice::CreateStateObject hands out: a state object whose properties are its own FakeProperties.
class FakeStateObject final : public Child<ID3D12StateObject> {
public:
    FakeProperties properties;
    // BD-455: optional test callback for CommandPool / CommandAllocator allocation-tag tracking checks.
    void (*on_alloc_event)(void* ctx, const char* what) = nullptr;
    void* on_alloc_event_ctx = nullptr;

    // BD-485: fixed-size capture of CopyTextureRegion calls (zero heap allocations).
    static constexpr size_t kCopyTexCap = 16;
    struct CopyTexCall {
        D3D12_TEXTURE_COPY_LOCATION dst{};
        D3D12_TEXTURE_COPY_LOCATION src{};
        UINT x = 0, y = 0, z = 0;
        bool has_box = false;
        D3D12_BOX box{};
    };
    CopyTexCall copy_tex[kCopyTexCap]{};
    size_t copy_tex_count = 0;
    bool capture_copy_tex = false;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid != __uuidof(ID3D12StateObjectProperties)) return E_NOINTERFACE;
        properties.AddRef();
        *out = static_cast<ID3D12StateObjectProperties*>(&properties);
        return S_OK;
    }
    void final_release() override { delete this; }
};

// A work graph description as text: the program, the flags, the entry points in order, then every explicitly defined
// node with its overrides.
std::string narrow(LPCWSTR w) {
    if (!w) return "-";
    std::string s;
    for (; *w; ++w) s += static_cast<char>(*w);
    return s;
}
std::string node_id(const D3D12_NODE_ID* id) {
    return id ? narrow(id->Name) + "[" + std::to_string(id->ArrayIndex) + "]" : "-";
}
std::string value(const UINT* p) { return p ? std::to_string(*p) : "-"; }
std::string grid(const UINT* p) {
    return p ? std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]) : "-";
}
template <class O> std::string common_overrides(const O& o) {
    return " table " + value(o.pLocalRootArgumentsTableIndex) + " entry " +
           (o.pProgramEntry ? std::to_string(*o.pProgramEntry) : "-") + " name " + node_id(o.pNewName) + " share " +
           node_id(o.pShareInputOf);
}
std::string output_overrides(UINT count, const D3D12_NODE_OUTPUT_OVERRIDES* o) {
    std::string s;
    for (UINT k = 0; k < count; ++k)
        s += " out " + std::to_string(o[k].OutputIndex) + " " + node_id(o[k].pNewName) + " sparse " +
             (o[k].pAllowSparseNodes ? std::to_string(*o[k].pAllowSparseNodes) : "-") + " max " +
             value(o[k].pMaxRecords) + " shared " + value(o[k].pMaxRecordsSharedWithOutputIndex);
    return s;
}
std::string describe_graph(const D3D12_WORK_GRAPH_DESC& g) {
    char flags[16];
    snprintf(flags, sizeof(flags), "%x", static_cast<unsigned>(g.Flags));
    std::string s = narrow(g.ProgramName) + " flags " + flags + " entries";
    for (UINT k = 0; k < g.NumEntrypoints; ++k) s += " " + node_id(&g.pEntrypoints[k]);
    for (UINT k = 0; k < g.NumExplicitlyDefinedNodes; ++k) {
        const D3D12_NODE& node = g.pExplicitlyDefinedNodes[k];
        const D3D12_SHADER_NODE& n = node.Shader;
        s += " | " + narrow(n.Shader) + " type " + std::to_string(n.OverridesType);
        if (n.OverridesType == D3D12_NODE_OVERRIDES_TYPE_BROADCASTING_LAUNCH && n.pBroadcastingLaunchOverrides) {
            const D3D12_BROADCASTING_LAUNCH_OVERRIDES& o = *n.pBroadcastingLaunchOverrides;
            s += common_overrides(o) + " grid " + grid(o.pDispatchGrid) + " maxgrid " + grid(o.pMaxDispatchGrid) +
                 output_overrides(o.NumOutputOverrides, o.pOutputOverrides);
        } else if ((n.OverridesType == D3D12_NODE_OVERRIDES_TYPE_COALESCING_LAUNCH ||
                    n.OverridesType == D3D12_NODE_OVERRIDES_TYPE_THREAD_LAUNCH) && n.pCoalescingLaunchOverrides) {
            const D3D12_COALESCING_LAUNCH_OVERRIDES& o = *n.pCoalescingLaunchOverrides;
            s += common_overrides(o) + output_overrides(o.NumOutputOverrides, o.pOutputOverrides);
        }
    }
    return s;
}

// What FakeDevice::CreateStateObject hands out for an EXECUTABLE: one work graph, program, with the entry points of
// its description; entry point e has records of 8 * (e + 1) bytes. Its program identifier is {7, this, 0, 0}.
class FakeWorkGraph final : public Child<ID3D12StateObject> {
public:
    static constexpr D3D12_WORK_GRAPH_MEMORY_REQUIREMENTS kMemory{0x10000, 0x40000, 0x100};
    FakeDevice* device = nullptr;
    std::wstring program;
    UINT entries = 0;
    struct Properties final : Unknown<ID3D12StateObjectProperties1> {
        FakeWorkGraph* o = nullptr;
        void* STDMETHODCALLTYPE GetShaderIdentifier(LPCWSTR) override { return nullptr; }
        UINT64 STDMETHODCALLTYPE GetShaderStackSize(LPCWSTR) override { return 0; }
        UINT64 STDMETHODCALLTYPE GetPipelineStackSize() override { return 0; }
        void STDMETHODCALLTYPE SetPipelineStackSize(UINT64) override {}
        D3D12_PROGRAM_IDENTIFIER STDMETHODCALLTYPE GetProgramIdentifier(LPCWSTR name) override {
            D3D12_PROGRAM_IDENTIFIER id{};
            if (name && o->program == name) {
                id.OpaqueData[0] = 7;
                id.OpaqueData[1] = reinterpret_cast<UINT64>(o);
            }
            return id;
        }
    } properties;
    struct Graphs final : Unknown<ID3D12WorkGraphProperties> {
        FakeWorkGraph* o = nullptr;
        UINT STDMETHODCALLTYPE GetNumWorkGraphs() override { return 1; }
        LPCWSTR STDMETHODCALLTYPE GetProgramName(UINT g) override { return g ? nullptr : o->program.c_str(); }
        UINT STDMETHODCALLTYPE GetWorkGraphIndex(LPCWSTR name) override {
            return name && o->program == name ? 0 : UINT_MAX;
        }
        UINT STDMETHODCALLTYPE GetNumNodes(UINT) override { return 0; }
        D3D12_NODE_ID STDMETHODCALLTYPE GetNodeID(UINT, UINT) override { return {}; }
        UINT STDMETHODCALLTYPE GetNodeIndex(UINT, D3D12_NODE_ID) override { return UINT_MAX; }
        UINT STDMETHODCALLTYPE GetNodeLocalRootArgumentsTableIndex(UINT, UINT) override { return UINT_MAX; }
        UINT STDMETHODCALLTYPE GetNumEntrypoints(UINT g) override { return g ? 0 : o->entries; }
        D3D12_NODE_ID STDMETHODCALLTYPE GetEntrypointID(UINT, UINT) override { return {}; }
        UINT STDMETHODCALLTYPE GetEntrypointIndex(UINT, D3D12_NODE_ID) override { return UINT_MAX; }
        UINT STDMETHODCALLTYPE GetEntrypointRecordSizeInBytes(UINT g, UINT e) override {
            return !g && e < o->entries ? 8 * (e + 1) : 0;
        }
        void STDMETHODCALLTYPE GetWorkGraphMemoryRequirements(UINT g, D3D12_WORK_GRAPH_MEMORY_REQUIREMENTS* out) override {
            *out = g ? D3D12_WORK_GRAPH_MEMORY_REQUIREMENTS{} : kMemory;
        }
        UINT STDMETHODCALLTYPE GetEntrypointRecordAlignmentInBytes(UINT, UINT) override { return 4; }
    } graphs;
    FakeWorkGraph() {
        properties.o = this;
        graphs.o = this;
    }
    // BD-455: optional test callback for CommandPool / CommandAllocator allocation-tag tracking checks.
    void (*on_alloc_event)(void* ctx, const char* what) = nullptr;
    void* on_alloc_event_ctx = nullptr;

    // BD-485: fixed-size capture of CopyTextureRegion calls (zero heap allocations).
    static constexpr size_t kCopyTexCap = 16;
    struct CopyTexCall {
        D3D12_TEXTURE_COPY_LOCATION dst{};
        D3D12_TEXTURE_COPY_LOCATION src{};
        UINT x = 0, y = 0, z = 0;
        bool has_box = false;
        D3D12_BOX box{};
    };
    CopyTexCall copy_tex[kCopyTexCap]{};
    size_t copy_tex_count = 0;
    bool capture_copy_tex = false;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid == __uuidof(ID3D12StateObjectProperties) || riid == __uuidof(ID3D12StateObjectProperties1)) {
            properties.AddRef();
            *out = static_cast<ID3D12StateObjectProperties1*>(&properties);
            return S_OK;
        }
        if (riid == __uuidof(ID3D12WorkGraphProperties)) {
            graphs.AddRef();
            *out = static_cast<ID3D12WorkGraphProperties*>(&graphs);
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    void final_release() override {
        --device->graphs_live;
        delete this;
    }
};

void FakeDevice::record_state_object(const D3D12_STATE_OBJECT_DESC* desc, ID3D12StateObject* parent, bool is_addition) {
    state_object_types.clear();
    last_so = CapturedStateObject{};
    last_so.type = desc->Type;
    last_so.parent = parent;
    last_so.is_addition = is_addition;
    last_so.num_subobjects = desc->NumSubobjects;
    last_so.raw_subobjects = desc->pSubobjects;
    auto root_of = [](const D3D12_STATE_SUBOBJECT& s) -> const void* {
        if (s.Type == D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE)
            return static_cast<const D3D12_GLOBAL_ROOT_SIGNATURE*>(s.pDesc)->pGlobalRootSignature;
        if (s.Type == D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE)
            return static_cast<const D3D12_LOCAL_ROOT_SIGNATURE*>(s.pDesc)->pLocalRootSignature;
        return nullptr;
    };
    for (UINT k = 0; k < desc->NumSubobjects; ++k) {
        const D3D12_STATE_SUBOBJECT& s = desc->pSubobjects[k];
        state_object_types.push_back(static_cast<UINT>(s.Type));
        if (s.Type == D3D12_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG) {
            last_so.configs.push_back(static_cast<UINT>(static_cast<const D3D12_STATE_OBJECT_CONFIG*>(s.pDesc)->Flags));
        } else if (s.Type == D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE) {
            last_so.globals.push_back(root_of(s));
        } else if (s.Type == D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE) {
            last_so.locals.push_back(root_of(s));
        } else if (s.Type == D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG) {
            last_so.shader_configs.push_back(*static_cast<const D3D12_RAYTRACING_SHADER_CONFIG*>(s.pDesc));
        } else if (s.Type == D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG1) {
            const auto& pc = *static_cast<const D3D12_RAYTRACING_PIPELINE_CONFIG1*>(s.pDesc);
            pipeline_flags = static_cast<UINT>(pc.Flags);
            last_so.pipeline_configs.push_back(pc);
        } else if (s.Type == D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION) {
            const auto& ec = *static_cast<const D3D12_EXISTING_COLLECTION_DESC*>(s.pDesc);
            CapturedImport imp{ec.pExistingCollection, {}};
            for (UINT e = 0; e < ec.NumExports; ++e) {
                imp.exports.emplace_back(ec.pExports[e].Name ? ec.pExports[e].Name : L"",
                                         ec.pExports[e].ExportToRename ? ec.pExports[e].ExportToRename : L"");
            }
            last_so.imports.push_back(std::move(imp));
        } else if (s.Type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION) {
            const auto& assoc = *static_cast<const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION*>(s.pDesc);
            CapturedAssoc copy{};
            if (assoc.pSubobjectToAssociate) {
                copy.type = assoc.pSubobjectToAssociate->Type;
                copy.root = root_of(*assoc.pSubobjectToAssociate);
            }
            for (UINT e = 0; e < assoc.NumExports; ++e)
                copy.names.emplace_back(assoc.pExports[e] ? assoc.pExports[e] : L"");
            last_so.associations.push_back(std::move(copy));
        }
    }
}

HRESULT FakeDevice::CreateStateObject(const D3D12_STATE_OBJECT_DESC* desc, REFIID riid, void** out) {
    ++state_objects;
    *out = nullptr;
    record_state_object(desc, nullptr, false);
    if (riid != __uuidof(ID3D12StateObject)) return E_NOINTERFACE;
    if (desc->Type == D3D12_STATE_OBJECT_TYPE_EXECUTABLE) {
        graph_desc.clear();
        auto* graph = new FakeWorkGraph;
        graph->device = this;
        for (UINT k = 0; k < desc->NumSubobjects; ++k) {
            const D3D12_STATE_SUBOBJECT& s = desc->pSubobjects[k];
            if (s.Type != D3D12_STATE_SUBOBJECT_TYPE_WORK_GRAPH) continue;
            const auto& g = *static_cast<const D3D12_WORK_GRAPH_DESC*>(s.pDesc);
            graph_desc = describe_graph(g);
            graph->program = g.ProgramName;
            graph->entries = g.NumEntrypoints;
        }
        last_graph = graph;
        ++graphs_live;
        *out = static_cast<ID3D12StateObject*>(graph);
        return S_OK;
    }
    *out = static_cast<ID3D12StateObject*>(new FakeStateObject);
    return S_OK;
}

HRESULT FakeDevice::AddToStateObject(const D3D12_STATE_OBJECT_DESC* desc, ID3D12StateObject* parent, REFIID riid,
                                     void** out) {
    ++state_objects;
    *out = nullptr;
    record_state_object(desc, parent, true);
    if (riid != __uuidof(ID3D12StateObject)) return E_NOINTERFACE;
    *out = static_cast<ID3D12StateObject*>(new FakeStateObject);
    return S_OK;
}
#pragma warning(pop)

// ---- Shell, tables and records ------------------------------------------------------------------------------------
struct Shell {
    std::atomic<uint32_t> device_errors{0}, list_errors{0}, started{0}, ended{0}, drained{0};
    std::atomic<HRESULT> list_error{S_OK};
    std::atomic<HRESULT> device_error{S_OK};
    std::atomic<DWORD> error_thread{0};
    D3D12DDI_HRTCOMMANDLIST error_list{};
    std::mutex lines_lock;
    std::vector<std::string> lines;                         // the log hook's (section 9)
};
void APIENTRY device_error(void* shell, HRESULT hr) {
    auto* s = static_cast<Shell*>(shell);
    s->device_error = hr;
    s->error_thread = GetCurrentThreadId();
    ++s->device_errors;
}
void APIENTRY list_error(void* shell, D3D12DDI_HRTCOMMANDLIST list, HRESULT hr) {
    auto* s = static_cast<Shell*>(shell);
    s->list_error = hr;
    s->error_thread = GetCurrentThreadId();
    s->error_list = list;
    ++s->list_errors;
}
BOOL APIENTRY device_lost(void*) { return FALSE; }
HRESULT APIENTRY bind_table(void*, D3D12DDI_HRTCOMMANDLIST, uint32_t) { return S_OK; }
void APIENTRY replay_worker(void* shell, ReplayBody body, void* ring) {
    auto* s = static_cast<Shell*>(shell);
    ++s->started;
    body(ring);
    ++s->ended;
}
void APIENTRY replay_drained(void* shell) { ++static_cast<Shell*>(shell)->drained; }
void APIENTRY replay_log(void* shell, const char* line) {
    auto* s = static_cast<Shell*>(shell);
    std::lock_guard<std::mutex> hold(s->lines_lock);
    s->lines.emplace_back(line);
}

D3D12DDI_DEVICE_FUNCS_CORE_0088 g_core{};
D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 g_compute_list{};     // the compute/copy table (kComputeListTable == 1)
D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 g_list{};             // the graphics table (kGraphicsListTable == 0)
PFND3D12DDI_BARRIER_0094 g_barrier94 = nullptr;            // L68 of the graphics table at 0094 (make_list_0094)
D3D12DDI_RENDER_PASS_FUNCS_0053 g_pass{};                 // the render pass table (fill_render_pass)
DeviceContext* APIENTRY resolve_device(D3D12DDI_HDEVICE device) {
    return static_cast<DeviceContext*>(device.pDrvPrivate);
}

// A list record over a fake engine list, as create_list leaves it: closed until its first Reset.
struct ListBox {
    FakeList engine;
    CommandListRecord record;
    D3D12DDI_HCOMMANDLIST h;
    ListBox(DeviceContext* c, D3D12_COMMAND_LIST_TYPE kind, uint32_t number)
        : record{{Tag::CommandList, 0, &engine, c}, {&engine}, kind, kGraphicsListTable, false}, h{&record} {
        engine.type = kind;
        engine.id = number;
    }
};
struct PoolBox {
    CommandPoolRecord pool{};
    CommandRecorderRecord recorder{};
};

// One device context over the fake device, with a pool and a recorder for DIRECT lists. The destructor turns the
// policy off (joins the workers) before the lists it owns go away.
struct Fixture {
    Shell shell;
    FakeDevice device;
    DeviceContext context;
    D3D12DDI_HDEVICE hdevice{};
    PoolBox pool;
    std::vector<std::unique_ptr<ListBox>> lists;
    Fixture() {
        context.hooks = {sizeof(ShellHooks), &shell, device_error, list_error, device_lost, bind_table, nullptr,
                         nullptr};
        context.device = &device;
        for (UINT& n : context.increments) n = kDescriptor;
        hdevice.pDrvPrivate = &context;
        make_pool(pool);
    }
    ~Fixture() { off(); }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    bool on(uint32_t rings = 8, uint32_t bytes = 4u << 20, bool logged = false) {
        const ReplayPolicy p{sizeof(ReplayPolicy), 1, rings, bytes, &shell, replay_worker, replay_drained,
                             logged ? replay_log : nullptr};
        return set_replay_policy(&context, &p) == S_OK;
    }
    // The first line of the log hook's that starts with prefix and contains every text in also; empty if none.
    std::string line(const char* prefix, std::initializer_list<const char*> also = {}) {
        std::lock_guard<std::mutex> hold(shell.lines_lock);
        for (const std::string& l : shell.lines) {
            if (l.rfind(prefix, 0) != 0) continue;
            bool all = true;
            for (const char* text : also) all = all && l.find(text) != std::string::npos;
            if (all) return l;
        }
        return {};
    }
    bool off() {
        ReplayPolicy p{};
        p.size = sizeof(p);
        return set_replay_policy(&context, &p) == S_OK;
    }
    Replay* replay() const { return context.replay; }
    uint64_t calls(Drain kind) const { return context.replay->drains[static_cast<size_t>(kind)].calls.load(); }
    uint64_t waits(Drain kind) const { return context.replay->drains[static_cast<size_t>(kind)].waits.load(); }
    // Priority lifts, less the waits of 1 ms or more. The engine lifts the worker only in such a wait. A busy PC can make
    // a wait that long, so a test cannot demand zero lifts. A lift in a shorter wait makes this number larger.
    int64_t early_lifts() const {
        int64_t n = static_cast<int64_t>(context.replay->boosts.load());
        for (const ReplayDrainCounter& d : context.replay->drains) n -= static_cast<int64_t>(d.over_1ms.load());
        return n;
    }
    void make_pool(PoolBox& p) {
        const D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args{D3D12DDI_COMMAND_POOL_FLAG_NONE};
        const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 recorder_args{D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                                                                     D3D12DDI_COMMAND_RECORDER_FLAG_NONE};
        const bool ok = g_core.pfnCreateCommandPool(hdevice, &pool_args, {&p.pool}) == S_OK &&
                        g_core.pfnCreateCommandRecorder(hdevice, &recorder_args, {&p.recorder}) == S_OK;
        g_core.pfnCommandRecorderSetCommandPoolAsTarget(hdevice, {&p.recorder}, {&p.pool});
        if (!ok) check(false, "fixture: pool and recorder created");
    }
    ListBox& list(D3D12_COMMAND_LIST_TYPE kind = D3D12_COMMAND_LIST_TYPE_DIRECT) {
        lists.push_back(std::make_unique<ListBox>(&context, kind, static_cast<uint32_t>(lists.size() + 1)));
        return *lists.back();
    }
    void reset(const ListBox& l, PoolBox* p = nullptr) {
        D3D12DDIARG_RESETCOMMANDLIST_0040 args{};
        args.hDrvCommandRecorder.pDrvPrivate = &(p ? p : &pool)->recorder;
        g_list.pfnResetCommandList(l.h, &args);
    }
    // Close, then the list's drain, so that the checks after it read a complete list: with the policy on, the engine
    // Close is the list's last entry, made by the worker (close_list). The drain is of a kind no DDI call makes, so
    // the drain counts the checks read stay those of the DDI calls. API consumers report any failed Close.
    void close(const ListBox& l) {
        g_list.pfnCloseCommandList(l.h);
        drain_list(const_cast<CommandListRecord*>(&l.record), Drain::Teardown);
    }
    void draws(const ListBox& l, UINT first, UINT count) {
        for (UINT k = 0; k < count; ++k) g_list.pfnDrawInstanced(l.h, first + k, 1, 0, 0);
    }
};

// Records of the objects the slots name, each over its own Thing, as the create slots leave them.
struct Objects {
    Thing things[24];
    uint32_t used = 0;
    ResourceRecord texture{}, texture2{}, buffer{}, buffer2{}, tiled{}, predicate{}, arguments{}, counts{};
    ResourceRecord rate_image{};
    QueryHeapRecord queries{};
    RootSignatureRecord signature{};
    PipelineRecord graphics{}, compute{};
    CommandSignatureRecord command_signature{};
    DescriptorHeapRecord view_heap{}, sampler_heap{};
    FakeProperties properties;
    StateObjectRecord state_object{};
    explicit Objects(DeviceContext* c) {
        resource(c, texture, D3D12_RESOURCE_DIMENSION_TEXTURE2D, ResourceKind::Placed);
        resource(c, texture2, D3D12_RESOURCE_DIMENSION_TEXTURE2D, ResourceKind::Placed);
        resource(c, buffer, D3D12_RESOURCE_DIMENSION_BUFFER, ResourceKind::Placed);
        resource(c, buffer2, D3D12_RESOURCE_DIMENSION_BUFFER, ResourceKind::Placed);
        resource(c, tiled, D3D12_RESOURCE_DIMENSION_TEXTURE2D, ResourceKind::Reserved);
        resource(c, predicate, D3D12_RESOURCE_DIMENSION_BUFFER, ResourceKind::Placed);
        resource(c, arguments, D3D12_RESOURCE_DIMENSION_BUFFER, ResourceKind::Placed);
        resource(c, counts, D3D12_RESOURCE_DIMENSION_BUFFER, ResourceKind::Placed);
        resource(c, rate_image, D3D12_RESOURCE_DIMENSION_TEXTURE2D, ResourceKind::Placed);
        queries.h = header(c, Tag::QueryHeap);
        queries.type = D3D12_QUERY_HEAP_TYPE_OCCLUSION;
        queries.count = 16;
        signature.h = header(c, Tag::RootSignature);
        graphics.h = header(c, Tag::PipelineState);
        compute.h = header(c, Tag::PipelineState);
        compute.compute = true;
        command_signature.h = header(c, Tag::CommandSignature);
        command_signature.stride = 16;
        view_heap.h = header(c, Tag::DescriptorHeap);
        view_heap.type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        sampler_heap.h = header(c, Tag::DescriptorHeap);
        sampler_heap.type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
        state_object.h = header(c, Tag::StateObject);
        state_object.properties = &properties;
        state_object.executable = true;
    }
    RecordHeader header(DeviceContext* c, Tag tag) {
        Thing& t = things[used++];
        t.id = used;
        return RecordHeader{tag, 0, &t, c};
    }
    void resource(DeviceContext* c, ResourceRecord& r, D3D12_RESOURCE_DIMENSION dimension, ResourceKind kind) {
        r.h = header(c, Tag::Resource);
        r.desc.Dimension = dimension;
        r.kind = kind;
    }
};

// What the slots read through pointers, in one block.
struct Data {
    uint64_t descriptors[8];
    D3D12DDI_CPU_DESCRIPTOR_HANDLE handles[8];          // handles[k] points to descriptors[k]
    D3D12DDI_VIEWPORT viewports[4];
    D3D12DDI_RECT rects[4];
    FLOAT floats[4];
    UINT uints[16];
    D3D12DDI_INDEX_BUFFER_VIEW index_view;
    D3D12DDI_VERTEX_BUFFER_VIEW vertex_views[3];
    D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW so_views[3];
    D3D12DDI_SAMPLE_POSITION positions[8];
    D3D12DDI_SHADING_RATE_COMBINER_0062 combiners[2];
    D3D12DDI_TILED_RESOURCE_COORDINATE coordinate;
    D3D12DDI_TILE_REGION_SIZE region;
    D3D12DDI_BOX box;
    D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT footprint;
    D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[3];
    D3D12DDIARG_BARRIER_0088 enhanced[6];
    D3D12DDIARG_BARRIER_0094 enhanced94[6];
    D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geometries[2];
    const D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054* geometry_pointers[2];
    D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054 postbuild[2];
    D3D12DDI_GPU_VIRTUAL_ADDRESS addresses[3];
    D3D12_DISPATCH_RAYS_DESC rays;
    D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 immediates[3];
    D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 immediate_modes[3];
    D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 pass_targets[2];
    D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 pass_depth;
    D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS_0053 pass_resolves[4];
};
// prepare(n) fills the block with bytes that depend on n, then makes valid what the slots validate; garble()
// overwrites all of it once the slot has returned.
struct Sources {
    Objects& o;
    Data d;
    explicit Sources(Objects& objects) : o(objects), d{} { prepare(0); }
    void prepare(uint32_t n) {
        auto* bytes = reinterpret_cast<uint8_t*>(&d);
        for (size_t k = 0; k < sizeof(d); ++k) bytes[k] = static_cast<uint8_t>(n * 151u + k * 13u + (k >> 5));
        for (size_t k = 0; k < std::size(d.handles); ++k) {
            d.descriptors[k] = 0xD000000000000000ull | (uint64_t{n} << 8) | k;    // unique to the call: the bytes
            d.handles[k].ptr = reinterpret_cast<SIZE_T>(&d.descriptors[k]);     // above repeat every 256 calls
        }
        d.box = {1, 2, 0, static_cast<LONG>(3 + n % 5), static_cast<LONG>(4 + n % 3), 1};
        d.footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.footprint.PhysicalDepth = 1;
        D3D12DDIARG_RESOURCE_BARRIER_0022& transition = d.barriers[0];
        transition.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
        transition.Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_NONE;
        transition.Transition.hResource.pDrvPrivate = &o.texture;
        transition.Transition.Subresource = n;
        transition.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_RENDER_TARGET;
        transition.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        d.barriers[1].Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV;
        d.barriers[1].Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_NONE;
        d.barriers[1].UAV.hResource.pDrvPrivate = &o.buffer;
        d.barriers[2].Type = D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING;
        d.barriers[2].Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_NONE;
        d.barriers[2].Ranged.hResource.pDrvPrivate = &o.texture2;
        // L68: texture, texture, global, buffer, texture, ranged. A ranged barrier becomes a global one, so the
        // six barriers fall into five runs and the third texture barrier starts the second texture run, at index
        // 2 of the texture array. Only what the slot validates is set here - the type, a texture's two layouts
        // and a resource handle - so every other field reaches the engine as the pattern bytes of this block, and
        // a copy that was not made shows up as a difference.
        d.enhanced[0].Type = D3D12DDI_BARRIER_TYPE_TEXTURE;
        d.enhanced[0].TextureBarrier.LayoutBefore = D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET;
        d.enhanced[0].TextureBarrier.LayoutAfter = D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE;
        d.enhanced[0].TextureBarrier.hResource.pDrvPrivate = &o.texture;
        d.enhanced[0].TextureBarrier.Flags = D3D12DDI_TEXTURE_BARRIER_FLAG_DISCARD;
        d.enhanced[1].Type = D3D12DDI_BARRIER_TYPE_TEXTURE;
        d.enhanced[1].TextureBarrier.LayoutBefore = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
        // A DDI-only layout, which has no API value and is mapped (resources.cpp, api_barrier_layout).
        d.enhanced[1].TextureBarrier.LayoutAfter = D3D12DDI_BARRIER_LAYOUT_LEGACY_PIXEL_SHADER_RESOURCE;
        d.enhanced[1].TextureBarrier.hResource.pDrvPrivate = &o.texture2;
        d.enhanced[1].TextureBarrier.Flags = D3D12DDI_TEXTURE_BARRIER_FLAG_NONE;
        d.enhanced[2].Type = D3D12DDI_BARRIER_TYPE_GLOBAL;
        d.enhanced[3].Type = D3D12DDI_BARRIER_TYPE_BUFFER;
        d.enhanced[3].BufferBarrier.hResource.pDrvPrivate = &o.buffer;
        d.enhanced[4].Type = D3D12DDI_BARRIER_TYPE_TEXTURE;
        d.enhanced[4].TextureBarrier.LayoutBefore = D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST;
        d.enhanced[4].TextureBarrier.LayoutAfter = D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE;
        d.enhanced[4].TextureBarrier.hResource.pDrvPrivate = &o.texture;
        d.enhanced[4].TextureBarrier.Flags = D3D12DDI_TEXTURE_BARRIER_FLAG_NONE;
        d.enhanced[5].Type = D3D12DDI_BARRIER_TYPE_RANGED;
        d.enhanced[5].RangedBarrier.hResource.pDrvPrivate = &o.buffer2;
        d.enhanced[5].RangedBarrier.Flags = D3D12DDI_RANGED_BARRIER_FLAG_ATOMIC_COPY;
        // The same six in the 0094 layout: the first five are the same members (pattern bytes included), the ranged
        // one is the 0094 member, which has no scopes.
        for (size_t k = 0; k < 5; ++k) {
            d.enhanced94[k].Type = d.enhanced[k].Type;
            if (d.enhanced[k].Type == D3D12DDI_BARRIER_TYPE_TEXTURE)
                d.enhanced94[k].TextureBarrier = d.enhanced[k].TextureBarrier;
            else if (d.enhanced[k].Type == D3D12DDI_BARRIER_TYPE_BUFFER)
                d.enhanced94[k].BufferBarrier = d.enhanced[k].BufferBarrier;
            else
                d.enhanced94[k].GlobalBarrier = d.enhanced[k].GlobalBarrier;
        }
        d.enhanced94[5].Type = D3D12DDI_BARRIER_TYPE_RANGED;
        d.enhanced94[5].RangedBarrier.hResource.pDrvPrivate = &o.buffer2;
        d.enhanced94[5].RangedBarrier.Flags = D3D12DDI_RANGED_BARRIER_FLAG_ACQUIRE_0094;
        d.geometries[0].Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        d.geometries[1].Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
        d.geometry_pointers[0] = &d.geometries[1];
        d.geometry_pointers[1] = &d.geometries[0];
        d.postbuild[0].InfoType = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
        d.postbuild[1].InfoType = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE;
        d.immediate_modes[0] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;
        d.immediate_modes[1] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN;
        d.immediate_modes[2] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;
        // A render pass with two render targets, one of them resolving two subresources of a texture into
        // another, and a depth stencil whose depth ending access resolves two more. The two resolve arrays are
        // one flat buffer in the entry, so the copy of the second one proves the offsets this slot records.
        D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053& first = d.pass_targets[0];
        first.cpuDescriptor = d.handles[0];
        first.BeginningAccess.Type = D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR;
        first.BeginningAccess.Clear.ClearValue.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        for (size_t k = 0; k < 4; ++k)
            first.BeginningAccess.Clear.ClearValue.Color[k] = static_cast<FLOAT>(n + k);
        first.EndingAccess.Type = D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_RESOLVE;
        first.EndingAccess.Resolve.hSrcResource.pDrvPrivate = &o.texture;
        first.EndingAccess.Resolve.hDstResource.pDrvPrivate = &o.texture2;
        first.EndingAccess.Resolve.SubresourceCount = 2;
        first.EndingAccess.Resolve.pSubresourceParameters = &d.pass_resolves[0];
        first.EndingAccess.Resolve.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        first.EndingAccess.Resolve.ResolveMode = D3D12DDI_RESOLVE_MODE_AVERAGE;
        first.EndingAccess.Resolve.PreserveResolveSource = TRUE;
        D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053& second = d.pass_targets[1];
        second.cpuDescriptor = d.handles[1];
        second.BeginningAccess.Type = D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0101_PRESERVE_LOCAL_RENDER;
        second.BeginningAccess.PreserveLocal.AdditionalWidth = n;
        second.BeginningAccess.PreserveLocal.AdditionalHeight = n + 1;
        second.EndingAccess.Type = D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE;
        d.pass_depth.cpuDescriptor = d.handles[7];
        d.pass_depth.DepthBeginningAccess.Type = D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_DISCARD;
        d.pass_depth.StencilBeginningAccess.Type = D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_NO_ACCESS;
        d.pass_depth.DepthEndingAccess.Type = D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_RESOLVE;
        d.pass_depth.DepthEndingAccess.Resolve.hSrcResource.pDrvPrivate = &o.texture2;
        d.pass_depth.DepthEndingAccess.Resolve.hDstResource.pDrvPrivate = &o.texture;
        d.pass_depth.DepthEndingAccess.Resolve.SubresourceCount = 2;
        d.pass_depth.DepthEndingAccess.Resolve.pSubresourceParameters = &d.pass_resolves[2];
        d.pass_depth.DepthEndingAccess.Resolve.Format = DXGI_FORMAT_R32_FLOAT;
        d.pass_depth.DepthEndingAccess.Resolve.ResolveMode = D3D12DDI_RESOLVE_MODE_MIN;
        d.pass_depth.DepthEndingAccess.Resolve.PreserveResolveSource = FALSE;
        d.pass_depth.StencilEndingAccess.Type = D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_DISCARD;
    }
    void garble() { std::memset(&d, 0xA5, sizeof(d)); }
};

// The engine methods the converted slots reach; the exactness sequence must reach each of them.
constexpr const char* kMethods[] = {
    "DrawInstanced", "DrawIndexedInstanced", "Dispatch", "ClearUnorderedAccessViewUint",
    "ClearUnorderedAccessViewFloat", "ClearRenderTargetView", "ClearDepthStencilView", "DiscardResource",
    "CopyTextureRegion", "CopyResource", "CopyTiles", "CopyBufferRegion", "AtomicCopyBufferUINT",
    "AtomicCopyBufferUINT64", "ResolveSubresource", "ExecuteIndirect",
    "ResourceBarrier", "BeginQuery", "EndQuery", "ResolveQueryData", "SetPredication", "IASetPrimitiveTopology",
    "RSSetViewports", "RSSetScissorRects", "OMSetBlendFactor", "OMSetStencilRef", "SetPipelineState",
    "SetDescriptorHeaps", "SetComputeRootSignature", "SetGraphicsRootSignature", "SetComputeRootDescriptorTable",
    "SetGraphicsRootDescriptorTable", "SetComputeRoot32BitConstant", "SetGraphicsRoot32BitConstant",
    "SetComputeRoot32BitConstants", "SetGraphicsRoot32BitConstants", "SetComputeRootConstantBufferView",
    "SetGraphicsRootConstantBufferView", "SetComputeRootShaderResourceView", "SetGraphicsRootShaderResourceView",
    "SetComputeRootUnorderedAccessView", "SetGraphicsRootUnorderedAccessView", "IASetIndexBuffer",
    "IASetVertexBuffers", "SOSetTargets", "OMSetRenderTargets", "OMSetDepthBounds", "SetSamplePositions",
    "ResolveSubresourceRegion", "SetViewInstanceMask", "BuildRaytracingAccelerationStructure",
    "EmitRaytracingAccelerationStructurePostbuildInfo", "CopyRaytracingAccelerationStructure", "SetPipelineState1",
    "DispatchRays", "RSSetShadingRate", "RSSetShadingRateImage", "DispatchMesh", "Barrier", "WriteBufferImmediate",
    "BeginRenderPass", "EndRenderPass",
};
static_assert(std::size(kMethods) == 62, "converted engine methods");

// Every converted recording slot, some twice (with and without the optional pointers), on one list. Each call gets
// fresh sources, garbled as soon as the slot returns.
void sequence(const ListBox& l, Objects& o, Sources& s) {
    const D3D12DDI_HCOMMANDLIST h = l.h;
    Data& d = s.d;
    UINT n = 0;
    auto step = [&](auto call) {
        s.prepare(++n);
        call();
        s.garble();
    };
    auto res = [](ResourceRecord& r) { return D3D12DDI_HRESOURCE{&r}; };
    auto at = [](ResourceRecord& r, UINT64 offset) {
        D3D12DDIARG_BUFFER_PLACEMENT p{};
        p.BaseAddress.UMD.hResource.pDrvPrivate = &r;
        p.BaseAddress.UMD.Offset = offset;
        return p;
    };
    auto cpu = [&](size_t k) { return D3D12DDI_CPU_DESCRIPTOR_HANDLE{reinterpret_cast<SIZE_T>(&d.descriptors[k])}; };
    const D3D12DDI_HCOMMANDSIGNATURE signature{&o.command_signature};
    const D3D12DDI_HQUERYHEAP queries{&o.queries};

    step([&] { g_list.pfnDrawInstanced(h, n, n + 1, n + 2, n + 3); });
    step([&] { g_list.pfnDrawIndexedInstanced(h, n, 2, 3, -4, 5); });
    step([&] { g_list.pfnDispatch(h, n, 2, 3); });
    step([&] {
        g_list.pfnClearUnorderedAccessViewUint(h, D3D12DDI_GPU_DESCRIPTOR_HANDLE{0x100000u + n}, cpu(3), res(o.texture),
                                               d.uints, 2, d.rects);
    });
    step([&] {
        g_list.pfnClearUnorderedAccessViewFloat(h, D3D12DDI_GPU_DESCRIPTOR_HANDLE{0x200000u + n}, cpu(4), res(o.buffer),
                                                d.floats, 0, nullptr);
    });
    step([&] { g_list.pfnClearRenderTargetView(h, cpu(5), d.floats, 3, d.rects); });
    step([&] { g_list.pfnClearDepthStencilView(h, cpu(6), 3u, 0.25f, 7, 1, d.rects); });
    step([&] { g_list.pfnDiscardResource(h, res(o.texture), nullptr); });
    step([&] {
        const D3D12DDIARG_DISCARD_RESOURCE_0003 region{2, d.rects, 1, 3};
        g_list.pfnDiscardResource(h, res(o.texture2), &region);
    });
    step([&] {
        const D3D12DDIARG_BUFFER_PLACEMENT dst = at(o.texture, 2), src = at(o.buffer, 256);
        const D3D12DDIARG_PLACED_RESOURCE dst_layout{D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr};
        const D3D12DDIARG_PLACED_RESOURCE src_layout{D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &d.footprint};
        g_list.pfnCopyTextureRegion(h, &dst, dst_layout, 1, 2, 3, &src, src_layout, &d.box);
    });
    step([&] {
        const D3D12DDIARG_BUFFER_PLACEMENT dst = at(o.texture2, 0), src = at(o.texture, 1);
        const D3D12DDIARG_PLACED_RESOURCE layout{D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr};
        g_list.pfnCopyTextureRegion(h, &dst, layout, 0, 0, 0, &src, layout, nullptr);
    });
    step([&] { g_list.pfnResourceCopy(h, res(o.texture2), res(o.texture)); });
    step([&] {
        g_list.pfnCopyTiles(h, res(o.tiled), &d.coordinate, &d.region, res(o.buffer), 4096,
                            D3D12DDI_TILE_COPY_FLAG_NONE);
    });
    step([&] { g_list.pfnCopyBufferRegion(h, at(o.buffer2, 16), at(o.buffer, 32), 64 + n); });
    step([&] { g_list.pfnAtomicCopyBufferRegion(h, at(o.buffer2, 12), at(o.buffer, 20), 4); });
    step([&] { g_list.pfnAtomicCopyBufferRegion(h, at(o.buffer2, 24), at(o.buffer, 40), 8); });
    step([&] {
        g_list.pfnResourceResolveSubresource(h, res(o.texture2), 0, res(o.texture), 1, DXGI_FORMAT_R8G8B8A8_UNORM);
    });
    step([&] { g_list.pfnExecuteIndirect(h, signature, 8, at(o.arguments, 64), at(o.counts, 4)); });
    step([&] { g_list.pfnExecuteIndirect(h, signature, 4, at(o.arguments, 0), D3D12DDIARG_BUFFER_PLACEMENT{}); });
    step([&] { g_list.pfnResourceBarrier(h, 3, d.barriers); });
    step([&] { g_list.pfnBeginQuery(h, queries, D3D12DDI_QUERY_TYPE_OCCLUSION, 3); });
    step([&] { g_list.pfnEndQuery(h, queries, D3D12DDI_QUERY_TYPE_OCCLUSION, 3); });
    step([&] { g_list.pfnResolveQueryData(h, queries, D3D12DDI_QUERY_TYPE_OCCLUSION, 2, 4, res(o.buffer), 128); });
    step([&] { g_list.pfnSetPredication(h, res(o.predicate), 8, D3D12DDI_PREDICATION_OP_EQUAL_ZERO); });
    step([&] { g_list.pfnSetPredication(h, D3D12DDI_HRESOURCE{}, 0, D3D12DDI_PREDICATION_OP_EQUAL_ZERO); });
    step([&] { g_list.pfnIaSetTopology(h, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST); });
    step([&] { g_list.pfnRsSetViewports(h, 3, d.viewports); });
    step([&] { g_list.pfnRsSetViewports(h, 0, nullptr); });
    step([&] { g_list.pfnRsSetScissorRects(h, 2, d.rects); });
    step([&] { g_list.pfnOmSetBlendFactor(h, d.floats); });
    step([&] { g_list.pfnOmSetBlendFactor(h, nullptr); });
    step([&] { g_list.pfnOmSetStencilRef(h, n); });
    step([&] { g_list.pfnSetPipelineState(h, D3D12DDI_HPIPELINESTATE{&o.graphics}); });
    step([&] { g_list.pfnSetPipelineState(h, D3D12DDI_HPIPELINESTATE{&o.compute}); });
    step([&] {
        D3D12DDI_HDESCRIPTORHEAP heaps[2] = {{&o.view_heap}, {&o.sampler_heap}};
        g_list.pfnSetDescriptorHeaps(h, 2, heaps);
    });
    step([&] { g_list.pfnSetComputeRootSignature(h, D3D12DDI_HROOTSIGNATURE{&o.signature}); });
    step([&] { g_list.pfnSetGraphicsRootSignature(h, D3D12DDI_HROOTSIGNATURE{&o.signature}); });
    step([&] { g_list.pfnSetGraphicsRootSignature(h, D3D12DDI_HROOTSIGNATURE{}); });
    step([&] { g_list.pfnSetComputeRootDescriptorTable(h, 1, D3D12DDI_GPU_DESCRIPTOR_HANDLE{0xABC000u + n}); });
    step([&] { g_list.pfnSetGraphicsRootDescriptorTable(h, 2, D3D12DDI_GPU_DESCRIPTOR_HANDLE{0xDEF000u + n}); });
    step([&] { g_list.pfnSetComputeRoot32BitConstant(h, 3, n, 4); });
    step([&] { g_list.pfnSetGraphicsRoot32BitConstant(h, 4, n, 5); });
    step([&] { g_list.pfnSetComputeRoot32BitConstants(h, 0, 13, d.uints, 1); });
    step([&] { g_list.pfnSetGraphicsRoot32BitConstants(h, 1, 16, d.uints, 0); });
    step([&] { g_list.pfnSetComputeRootConstantBufferView(h, 5, 0x10000u + n); });
    step([&] { g_list.pfnSetGraphicsRootConstantBufferView(h, 6, 0x20000u + n); });
    step([&] { g_list.pfnSetComputeRootShaderResourceView(h, 7, 0x30000u + n); });
    step([&] { g_list.pfnSetGraphicsRootShaderResourceView(h, 8, 0x40000u + n); });
    step([&] { g_list.pfnSetComputeRootUnorderedAccessView(h, 9, 0x50000u + n); });
    step([&] { g_list.pfnSetGraphicsRootUnorderedAccessView(h, 10, 0x60000u + n); });
    step([&] { g_list.pfnIASetIndexBuffer(h, &d.index_view); });
    step([&] { g_list.pfnIASetIndexBuffer(h, nullptr); });
    step([&] { g_list.pfnIASetVertexBuffers(h, 1, 3, d.vertex_views); });
    step([&] { g_list.pfnIASetVertexBuffers(h, 0, 2, nullptr); });
    step([&] { g_list.pfnSOSetTargets(h, 0, 3, d.so_views); });
    step([&] { g_list.pfnSOSetTargets(h, 1, 3, nullptr); });
    step([&] { g_list.pfnOMSetRenderTargets(h, 3, d.handles, FALSE, &d.handles[7]); });
    step([&] { g_list.pfnOMSetRenderTargets(h, 4, d.handles, TRUE, nullptr); });
    step([&] { g_list.pfnOMSetRenderTargets(h, 0, nullptr, FALSE, &d.handles[6]); });
    step([&] { g_list.pfnOMSetDepthBounds(h, 0.25f, 0.75f); });
    step([&] { g_list.pfnSetSamplePositions(h, 2, 4, d.positions); });
    step([&] {
        g_list.pfnResourceResolveSubresourceRegion(h, res(o.texture2), 0, 4, 5, res(o.texture), 1, &d.rects[1],
                                                   DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RESOLVE_MODE_AVERAGE);
    });
    step([&] {
        g_list.pfnResourceResolveSubresourceRegion(h, res(o.texture2), 1, 0, 0, res(o.texture), 0, nullptr,
                                                   DXGI_FORMAT_R16_FLOAT, D3D12DDI_RESOLVE_MODE_MIN);
    });
    step([&] { g_list.pfnSetViewInstanceMask(h, 5 + n); });
    step([&] {     // a bottom level from an array, with two postbuild descriptions
        D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{};
        a.DestAccelerationStructureData = 0x700000u + n;
        a.Inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        a.Inputs.Flags = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
        a.Inputs.NumDescs = 2;
        a.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
        a.Inputs.pGeometryDescs = d.geometries;
        a.ScratchAccelerationStructureData = 0x710000;
        a.NumPostbuildInfoDescs = 2;
        a.pPostbuildInfoDescs = d.postbuild;
        g_list.pfnBuildRaytracingAccelerationStructure(h, &a);
    });
    step([&] {     // a bottom level from an array of pointers, updating a source
        D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{};
        a.DestAccelerationStructureData = 0x720000u + n;
        a.Inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        a.Inputs.Flags = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE;
        a.Inputs.NumDescs = 2;
        a.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS;
        a.Inputs.ppGeometryDescs = d.geometry_pointers;
        a.SourceAccelerationStructureData = 0x730000;
        a.ScratchAccelerationStructureData = 0x740000;
        g_list.pfnBuildRaytracingAccelerationStructure(h, &a);
    });
    step([&] {     // a top level: its instances are a GPU address
        D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{};
        a.DestAccelerationStructureData = 0x750000u + n;
        a.Inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        a.Inputs.NumDescs = 7;
        a.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
        a.Inputs.InstanceDescs = 0x760000;
        a.ScratchAccelerationStructureData = 0x770000;
        a.NumPostbuildInfoDescs = 1;
        a.pPostbuildInfoDescs = &d.postbuild[1];
        g_list.pfnBuildRaytracingAccelerationStructure(h, &a);
    });
    step([&] {
        const D3D12DDIARG_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_0054 a{
            {0x780000u + n, D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE}, 3, d.addresses};
        g_list.pfnEmitRaytracingAccelerationStructurePostbuildInfo(h, &a);
    });
    step([&] {
        const D3D12DDIARG_COPY_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{
            0x790000u + n, 0x7A0000, D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE};
        g_list.pfnCopyRaytracingAccelerationStructure(h, &a);
    });
    step([&] { g_list.pfnSetPipelineState1(h, D3D12DDI_HSTATEOBJECT_0054{&o.state_object}); });
    step([&] { g_list.pfnDispatchRays(h, reinterpret_cast<const D3D12DDIARG_DISPATCH_RAYS_0054*>(&d.rays)); });
    step([&] { g_list.pfnRSSetShadingRate(h, D3D12DDI_SHADING_RATE_0062_2X2, d.combiners); });
    step([&] { g_list.pfnRSSetShadingRate(h, D3D12DDI_SHADING_RATE_0062_1X1, nullptr); });
    step([&] { g_list.pfnRSSetShadingRateImage(h, res(o.rate_image)); });
    step([&] { g_list.pfnRSSetShadingRateImage(h, D3D12DDI_HRESOURCE{}); });
    step([&] { g_list.pfnDispatchMesh(h, n, 2, 3); });
    // L68: the six mixed barriers in five groups, then two of one type in one group.
    step([&] { g_list.pfnBarrier(h, 6, d.enhanced); });
    step([&] { g_list.pfnBarrier(h, 2, d.enhanced); });
    // The same six in the 0094 layout, whose array stride differs and whose ranged barrier has no scopes.
    step([&] { g_barrier94(h, 6, d.enhanced94); });
    step([&] { g_list.pfnWriteBufferImmediate(h, 3, d.immediates, d.immediate_modes); });
    step([&] { g_list.pfnWriteBufferImmediate(h, 2, d.immediates, nullptr); });
    // The render pass table's two slots, which are a table of their own (fill_render_pass): two render targets
    // with a depth stencil and two resolve arrays, then render targets alone, then neither.
    step([&] {
        g_pass.pfnBeginRenderPass(h, 2, d.pass_targets, &d.pass_depth,
                                  static_cast<D3D12DDIARG_RENDER_PASS_FLAGS_0053>(
                                      D3D12DDI_RENDER_PASS_FLAG_0053_ALLOW_UAV_WRITES |
                                      D3D12DDI_RENDER_PASS_FLAG_0053_SUSPENDING_PASS));
    });
    step([&] { g_pass.pfnBeginRenderPass(h, 1, d.pass_targets, nullptr, D3D12DDI_RENDER_PASS_FLAG_0053_NONE); });
    step([&] {
        g_pass.pfnBeginRenderPass(h, 0, nullptr, nullptr, D3D12DDI_RENDER_PASS_FLAG_0053_RESUMING_PASS);
    });
    step([&] { g_pass.pfnEndRenderPass(h); });
}

// Opens a gate once a drain waits on one of the replay's rings: a drain that stops spinning lowers its ring's
// next_wake under the ring's lock. With the worker held at the gate until then, the drain provably had calls to wait
// for. If no drain waits within 5 s the gate opens anyway, and parked() says so. Made while no drain waits: it first
// clears a next_wake that an earlier drain left lowered when the worker passed its target between the drain's spin and
// its lock (the worker clears it after its next entry, which the gate would hold).
class Opener {
public:
    // parked: run on the opener's thread once the drain waits, before the gate opens.
    Opener(Replay* rp, HANDLE gate, std::function<void()> parked = {}) : action_(std::move(parked)) {
        for (uint32_t i = 0; i < rp->count.load(); ++i) rp->rings[i]->next_wake.store(UINT64_MAX);
        thread_ = std::thread([this, rp, gate] { run(rp, gate); });
    }
    ~Opener() {
        if (thread_.joinable()) thread_.join();
    }
    Opener(const Opener&) = delete;
    Opener& operator=(const Opener&) = delete;
    bool parked() {
        if (thread_.joinable()) thread_.join();
        return parked_;
    }

private:
    void run(const Replay* rp, HANDLE gate) {
        const uint64_t until = qpc() + 5 * qpf();
        for (; !parked_ && qpc() < until; Sleep(1))
            for (uint32_t i = 0; i < rp->count.load(); ++i)
                if (rp->rings[i]->next_wake.load() != UINT64_MAX) parked_ = true;
        if (parked_ && action_) action_();
        SetEvent(gate);                                 // the last access: the drain cannot end before it
    }
    std::function<void()> action_;
    bool parked_ = false;
    std::thread thread_;
};
// Makes call, which drains, while the worker is held at gate until the drain waits. True if the drain waited.
template <class F> bool held(Replay* rp, HANDLE gate, F&& call, std::function<void()> parked = {}) {
    Opener open(rp, gate, std::move(parked));
    call();
    return open.parked();
}

std::vector<std::string> lines_of(const std::string& log) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < log.size()) {
        size_t end = log.find('\n', start);
        if (end == std::string::npos) end = log.size();
        out.push_back(log.substr(start, end - start));
        start = end + 1;
    }
    return out;
}
// Empty when the logs are equal, else the first line where they differ.
std::string difference(const std::string& a, const std::string& b) {
    if (a == b) return {};
    const std::vector<std::string> x = lines_of(a), y = lines_of(b);
    size_t k = 0;
    while (k < x.size() && k < y.size() && x[k] == y[k]) ++k;
    return "line " + std::to_string(k + 1) + ": " + (k < x.size() ? x[k].substr(0, 160) : "(end)") + " | " +
           (k < y.size() ? y[k].substr(0, 160) : "(end)");
}
bool starts(const std::string& line, const char* prefix) { return line.rfind(prefix, 0) == 0; }
unsigned long long ull(uint64_t v) { return static_cast<unsigned long long>(v); }

// Time each burst separately. A faster producer can leave the worker more to do at Close, so also
// measure through the drain. Compute the total from each pair before taking the percentile.
void measure_replay_bursts(Fixture& f) {
    constexpr UINT warmup = 16, rounds = 512, draws = 1024;
    std::vector<uint64_t> record(rounds), drain(rounds), total(rounds);
    ListBox& l = f.list();
    l.engine.quiet = true;
    l.engine.ordered = true;
    for (UINT i = 0; i < warmup + rounds; ++i) {
        f.reset(l);
        const uint64_t start = qpc();
        f.draws(l, i * draws + 1, draws);
        const uint64_t recorded = qpc();
        f.close(l);
        const uint64_t finished = qpc();
        if (i < warmup) continue;
        record[i - warmup] = recorded - start;
        drain[i - warmup] = finished - recorded;
        total[i - warmup] = finished - start;
    }
    check(l.engine.calls == (warmup + rounds) * (draws + 2) && !l.engine.disorder && !l.engine.crossed &&
              !l.engine.unexpected,
          "cost: replay bursts delivered every Reset, draw and Close in order");
    auto p99_us = [](std::vector<uint64_t>& ticks) {
        std::sort(ticks.begin(), ticks.end());
        return ns_per(ticks[(ticks.size() * 99 - 1) / 100], 1) / 1000.0;
    };
    std::printf("measure  p99 over %u bursts of %u DrawInstanced: record %.1f us, Close + drain %.1f us, "
                "total %.1f us\n", rounds, draws, p99_us(record), p99_us(drain), p99_us(total));
}

// Tier 1.2 sources: geometry descriptions of the three types, the triangles and linkages of the two OMM_TRIANGLES
// geometries, an opacity micromap array with its histogram, and two AABB geometries. prepare(n) fills them with bytes
// that depend on n and then makes valid what the slots validate; garble() overwrites them once the slot has
// returned, so a pointer the copy did not follow shows up as a difference.
struct OmmData {
    D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geometries[3];
    D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 aabbs[2];
    const D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054* geometry_pointers[3];
    D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC triangles[2];
    rt12::Linkage linkages[2];
    rt12::ArrayDesc array;
    rt12::HistogramEntry histogram[3];
    D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054 postbuild[2];
};
struct OmmSources {
    OmmData d{};
    OmmSources() { prepare(0); }
    void prepare(uint32_t n) {
        auto* bytes = reinterpret_cast<uint8_t*>(&d);
        for (size_t k = 0; k < sizeof(d); ++k) bytes[k] = static_cast<uint8_t>(n * 97u + k * 29u + (k >> 4));
        constexpr auto omm = static_cast<D3D12DDI_RAYTRACING_GEOMETRY_TYPE>(rt12::kOmmTrianglesType);
        d.geometries[0].Type = omm;
        rt12::set_omm_triangles(d.geometries[0], {&d.triangles[0], &d.linkages[0]});
        d.geometries[1].Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        d.geometries[2].Type = omm;
        rt12::set_omm_triangles(d.geometries[2], {&d.triangles[1], &d.linkages[1]});
        d.geometry_pointers[0] = &d.geometries[2];
        d.geometry_pointers[1] = &d.geometries[1];
        d.geometry_pointers[2] = &d.geometries[0];
        for (D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054& g : d.aabbs)
            g.Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
        d.array.NumOmmHistogramEntries = 3;
        d.array.pOmmHistogram = d.histogram;
        for (UINT k = 0; k < 3; ++k) {
            d.histogram[k].SubdivisionLevel = (n + k * 5) % 13;
            d.histogram[k].Format = k % 2 ? rt12::kFormatOc1State4 : rt12::kFormatOc1State2;
        }
        d.postbuild[0].InfoType = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE;
        d.postbuild[1].InfoType = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION;
    }
    void garble() { std::memset(&d, 0xA5, sizeof(d)); }
};
constexpr auto kOmmBuildFlags = static_cast<D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS>(
    D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE | rt12::kBuildAllowOmmUpdate |
    rt12::kBuildAllowDisableOmms);
constexpr auto kOmmArrayType = static_cast<D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE>(rt12::kOmmArrayType);

// The tier 1.2 calls: bottom levels from an array and from an array of pointers with OMM_TRIANGLES geometry, two
// opacity micromap arrays (with a histogram, and with none), a serialize and a deserialize. Six engine calls.
// Then two builds that tier 1.1 has too, a bottom level of AABBs and a top level: with tier 1.2 in the slots every
// build goes through the deep copy of its inputs (BuildInputs), these two included. Eight engine calls in all.
constexpr UINT kOmmOnlyCalls = 6, kOmmCalls = 8;
void omm_sequence(D3D12DDI_HCOMMANDLIST h, OmmSources& s) {
    OmmData& d = s.d;
    UINT n = 0;
    auto step = [&](auto call) {
        s.prepare(++n);
        call();
        s.garble();
    };
    step([&] {
        D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{};
        a.DestAccelerationStructureData = 0x800000u + n;
        a.Inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        a.Inputs.Flags = kOmmBuildFlags;
        a.Inputs.NumDescs = 3;
        a.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
        a.Inputs.pGeometryDescs = d.geometries;
        a.ScratchAccelerationStructureData = 0x810000;
        a.NumPostbuildInfoDescs = 2;
        a.pPostbuildInfoDescs = d.postbuild;
        g_list.pfnBuildRaytracingAccelerationStructure(h, &a);
    });
    step([&] {
        D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{};
        a.DestAccelerationStructureData = 0x820000u + n;
        a.Inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        a.Inputs.Flags = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        a.Inputs.NumDescs = 3;
        a.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS;
        a.Inputs.ppGeometryDescs = d.geometry_pointers;
        a.SourceAccelerationStructureData = 0x830000;
        a.ScratchAccelerationStructureData = 0x840000;
        g_list.pfnBuildRaytracingAccelerationStructure(h, &a);
    });
    step([&] {
        D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{};
        a.DestAccelerationStructureData = 0x850000u + n;
        a.Inputs.Type = kOmmArrayType;
        a.Inputs.Flags = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        a.Inputs.NumDescs = 1;
        a.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
        rt12::set_array_desc(a.Inputs, &d.array);
        a.ScratchAccelerationStructureData = 0x860000;
        a.NumPostbuildInfoDescs = 1;
        a.pPostbuildInfoDescs = d.postbuild;
        g_list.pfnBuildRaytracingAccelerationStructure(h, &a);
    });
    step([&] {
        d.array.NumOmmHistogramEntries = 0;
        d.array.pOmmHistogram = nullptr;
        D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{};
        a.DestAccelerationStructureData = 0x870000u + n;
        a.Inputs.Type = kOmmArrayType;
        a.Inputs.NumDescs = 1;
        a.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
        rt12::set_array_desc(a.Inputs, &d.array);
        a.ScratchAccelerationStructureData = 0x880000;
        g_list.pfnBuildRaytracingAccelerationStructure(h, &a);
    });
    step([&] {
        const D3D12DDIARG_COPY_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{
            0x890000u + n, 0x8A0000, D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE};
        g_list.pfnCopyRaytracingAccelerationStructure(h, &a);
    });
    step([&] {
        const D3D12DDIARG_COPY_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{
            0x8B0000u + n, 0x8C0000, D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE};
        g_list.pfnCopyRaytracingAccelerationStructure(h, &a);
    });
    step([&] {
        D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{};
        a.DestAccelerationStructureData = 0x8D0000u + n;
        a.Inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        a.Inputs.Flags = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        a.Inputs.NumDescs = 2;
        a.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
        a.Inputs.pGeometryDescs = d.aabbs;
        a.ScratchAccelerationStructureData = 0x8E0000;
        a.NumPostbuildInfoDescs = 1;
        a.pPostbuildInfoDescs = d.postbuild;
        g_list.pfnBuildRaytracingAccelerationStructure(h, &a);
    });
    step([&] {
        D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 a{};
        a.DestAccelerationStructureData = 0x8F0000u + n;
        a.Inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        a.Inputs.Flags = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
        a.Inputs.NumDescs = 5;
        a.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
        a.Inputs.InstanceDescs = 0x8F8000u + n;
        a.ScratchAccelerationStructureData = 0x8FC000;
        a.NumPostbuildInfoDescs = 2;
        a.pPostbuildInfoDescs = d.postbuild;
        g_list.pfnBuildRaytracingAccelerationStructure(h, &a);
    });
}
} // namespace

// Section 14: the shell's overlay format rule as a test double. It says TRUE for B8G8R8A8_UNORM and
// R10G10B10A2_UNORM and FALSE for every other format, and records each call with the shell pointer it got.
struct OverlayCalls {
    std::atomic<uint32_t> calls{0};
    std::atomic<uint32_t> wrong_shell{0};
    void* shell = nullptr;
    DXGI_FORMAT last = DXGI_FORMAT_UNKNOWN;
};
OverlayCalls g_overlay;
BOOL APIENTRY overlay_rule(void* shell, DXGI_FORMAT format) {
    ++g_overlay.calls;
    if (shell != g_overlay.shell) ++g_overlay.wrong_shell;
    g_overlay.last = format;
    return format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_R10G10B10A2_UNORM;
}

struct DepthEngineLayoutHarness {
    struct OwnedThing final : IUnknown {
        std::atomic<ULONG> refs{1};
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
            if (out) *out = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
        ULONG STDMETHODCALLTYPE Release() override {
            const ULONG n = --refs;
            if (!n) delete this;
            return n;
        }
    };

    uint64_t next_va = 0x20000000ull;
    uint32_t alloc_calls = 0, adopt_calls = 0, free_calls = 0;
    uint32_t last_alloc_flags = 0, last_adopt_flags = 0, last_el_bytes = 0;
    D3D12_HEAP_DESC last_heap_desc{};
    BC250_SHARED_RESOURCE last_s26r{};
    DXGI_FORMAT last_query_fmt = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT last_place_fmt = DXGI_FORMAT_UNKNOWN;
    uint32_t query_calls = 0, place_calls = 0;

    static HRESULT APIENTRY query_linear(void* /*dev*/, const D3D12_RESOURCE_DESC1* desc,
                                         BC250_VKD3D_LINEAR_IMAGE_INFO* info,
                                         BC250_VKD3D_LINEAR_IMAGE_CREATE* create, UINT32 count,
                                         BC250_VKD3D_SUBRESOURCE_LAYOUT* layouts) noexcept {
        if (!s_active || !desc || !info || !create || !layouts) return E_INVALIDARG;
        ++s_active->query_calls;
        s_active->last_query_fmt = desc->Format;
        uint32_t vk_fmt = 0, bpp = 0;
        if (desc->Format == DXGI_FORMAT_R32_FLOAT) {
            vk_fmt = 100u; // VK_FORMAT_R32_SFLOAT
            bpp = 4u;
        } else if (desc->Format == DXGI_FORMAT_R16_UNORM) {
            vk_fmt = 70u; // VK_FORMAT_R16_UNORM
            bpp = 2u;
        } else {
            return E_NOTIMPL;
        }
        const uint32_t mips = desc->MipLevels ? desc->MipLevels : 1u;
        const uint32_t layers = desc->DepthOrArraySize ? desc->DepthOrArraySize : 1u;
        if (count != mips * layers) return E_INVALIDARG;
        uint64_t off = 0;
        for (uint32_t layer = 0; layer < layers; ++layer) {
            for (uint32_t mip = 0; mip < mips; ++mip) {
                const uint32_t w = static_cast<uint32_t>(std::max<UINT64>(1ull, desc->Width >> mip));
                const uint32_t h = std::max<uint32_t>(1u, desc->Height >> mip);
                const uint64_t row = (uint64_t{w} * bpp + 255ull) & ~255ull;
                const uint64_t sz = row * h;
                auto& l = layouts[layer * mips + mip];
                l.Offset = off;
                l.Size = sz;
                l.RowPitch = row;
                l.ArrayPitch = sz;
                l.DepthPitch = sz;
                off += sz;
            }
        }
        info->Offset = 0;
        info->RowPitch = layouts[0].RowPitch;
        info->LayoutSize = off;
        info->MemorySize = (off + 4095ull) & ~4095ull;
        info->MemoryAlignment = 4096ull;
        info->MemoryTypeBits = 0x1u;
        create->CreateFlags = 0;
        create->CreateUsage = 0x3u;
        create->VkFormat = vk_fmt;
        return S_OK;
    }
    static HRESULT APIENTRY place_linear(void* dev, void* /*heap*/, UINT64 /*offset*/,
                                         const D3D12_RESOURCE_DESC1* desc, UINT32 /*state*/,
                                         const D3D12_CLEAR_VALUE* /*clear*/, REFIID /*riid*/, void** out,
                                         BC250_VKD3D_LINEAR_IMAGE_INFO* info,
                                         BC250_VKD3D_LINEAR_IMAGE_CREATE* create, UINT32 count,
                                         BC250_VKD3D_SUBRESOURCE_LAYOUT* layouts) noexcept {
        if (!s_active || !desc || !out) return E_INVALIDARG;
        ++s_active->place_calls;
        s_active->last_place_fmt = desc->Format;
        const HRESULT hr = query_linear(dev, desc, info, create, count, layouts);
        if (FAILED(hr)) return hr;
        auto* obj = new (std::nothrow) OwnedThing();
        if (!obj) return E_OUTOFMEMORY;
        *out = obj;
        return S_OK;
    }
    static HRESULT APIENTRY heap_from_mem(void* /*dev*/, const BC250_VKD3D_IMPORTED_MEMORY* /*mem*/,
                                          const D3D12_HEAP_DESC* hd, REFIID /*riid*/, void** out) noexcept {
        if (!out) return E_INVALIDARG;
        if (s_active && hd) s_active->last_heap_desc = *hd;
        auto* obj = new (std::nothrow) OwnedThing();
        if (!obj) return E_OUTOFMEMORY;
        *out = obj;
        return S_OK;
    }
    static HRESULT APIENTRY alloc_mem(void* /*shell*/, const MemoryRequest* req, ImportedMemory* mem) noexcept {
        auto* h = s_active;
        if (!h) return E_UNEXPECTED;
        ++h->alloc_calls;
        h->last_alloc_flags = req->flags;
        h->last_el_bytes = req->engine_layout_bytes;
        h->last_s26r = BC250_SHARED_RESOURCE{};
        if (req->engine_layout_record && req->engine_layout_bytes == sizeof(BC250_SHARED_RESOURCE))
            std::memcpy(&h->last_s26r, req->engine_layout_record, sizeof(BC250_SHARED_RESOURCE));
        const uint64_t align = std::max<uint64_t>(4096ull, req->alignment);
        h->next_va = (h->next_va + align - 1ull) & ~(align - 1ull);
        *mem = ImportedMemory{};
        mem->size = sizeof(*mem);
        mem->byte_size = req->byte_size;
        mem->memory_type_index = 0;
        mem->gpu_va = h->next_va;
        mem->allocation = 0x100u + h->alloc_calls;
        // A non-dispatchable handle is a pointer in a 64-bit process and a uint64_t in a 32-bit one
        // (vulkan_core.h). The C cast converts the integer in both, reinterpret_cast only in the first.
        mem->memory = (VkDeviceMemory)(uintptr_t)(0x100u + h->alloc_calls);
        h->next_va += req->byte_size + 65536ull;
        return S_OK;
    }
    static HRESULT APIENTRY adopt_mem(void* /*shell*/, const AdoptRequest* req, ImportedMemory* mem) noexcept {
        auto* h = s_active;
        if (!h) return E_UNEXPECTED;
        ++h->adopt_calls;
        h->last_adopt_flags = req->flags;
        const uint64_t align = std::max<uint64_t>(4096ull, req->alignment);
        h->next_va = (h->next_va + align - 1ull) & ~(align - 1ull);
        *mem = ImportedMemory{};
        mem->size = sizeof(*mem);
        mem->byte_size = req->byte_size;
        mem->memory_type_index = 0;
        mem->gpu_va = h->next_va;
        mem->allocation = req->allocation;
        mem->memory = (VkDeviceMemory)(uintptr_t)(0x200u + h->adopt_calls);
        h->next_va += req->byte_size + 65536ull;
        return S_OK;
    }
    static HRESULT APIENTRY free_mem(void* /*shell*/, const ImportedMemory* /*mem*/) noexcept {
        if (s_active) ++s_active->free_calls;
        return S_OK;
    }
    static inline DepthEngineLayoutHarness* s_active = nullptr;
};

struct Fp1dSpy {
    inline static std::atomic<uint32_t> fallback_hits{0};
    static uint32_t APIENTRY query_tag(void*, uint32_t, InternalCapturedAllocation*, uint32_t) { return 0; }
    static void APIENTRY fb_topology(D3D12DDI_HCOMMANDLIST h, D3D12DDI_PRIMITIVE_TOPOLOGY t) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnIaSetTopology(h, t);
    }
    static void APIENTRY fb_scissors(D3D12DDI_HCOMMANDLIST h, UINT n, const D3D12DDI_RECT* r) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnRsSetScissorRects(h, n, r);
    }
    static void APIENTRY fb_blend(D3D12DDI_HCOMMANDLIST h, const FLOAT f[4]) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnOmSetBlendFactor(h, f);
    }
    static void APIENTRY fb_stencil(D3D12DDI_HCOMMANDLIST h, UINT ref) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnOmSetStencilRef(h, ref);
    }
    static void APIENTRY fb_grs(D3D12DDI_HCOMMANDLIST h, D3D12DDI_HROOTSIGNATURE rs) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetGraphicsRootSignature(h, rs);
    }
    static void APIENTRY fb_gtable(D3D12DDI_HCOMMANDLIST h, UINT i, D3D12DDI_GPU_DESCRIPTOR_HANDLE b) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetGraphicsRootDescriptorTable(h, i, b);
    }
    static void APIENTRY fb_gconst(D3D12DDI_HCOMMANDLIST h, UINT i, UINT d, UINT o) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetGraphicsRoot32BitConstant(h, i, d, o);
    }
    static void APIENTRY fb_gconsts(D3D12DDI_HCOMMANDLIST h, UINT i, UINT n, const void* d, UINT o) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetGraphicsRoot32BitConstants(h, i, n, d, o);
    }
    static void APIENTRY fb_gcbv(D3D12DDI_HCOMMANDLIST h, UINT i, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetGraphicsRootConstantBufferView(h, i, va);
    }
    static void APIENTRY fb_gsrv(D3D12DDI_HCOMMANDLIST h, UINT i, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetGraphicsRootShaderResourceView(h, i, va);
    }
    static void APIENTRY fb_guav(D3D12DDI_HCOMMANDLIST h, UINT i, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetGraphicsRootUnorderedAccessView(h, i, va);
    }
    static void APIENTRY fb_ib(D3D12DDI_HCOMMANDLIST h, const D3D12DDI_INDEX_BUFFER_VIEW* v) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnIASetIndexBuffer(h, v);
    }
    static void APIENTRY fb_vb(D3D12DDI_HCOMMANDLIST h, UINT s, UINT n, const D3D12DDI_VERTEX_BUFFER_VIEW* v) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnIASetVertexBuffers(h, s, n, v);
    }
    static void APIENTRY fb_crs(D3D12DDI_HCOMMANDLIST h, D3D12DDI_HROOTSIGNATURE rs) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetComputeRootSignature(h, rs);
    }
    static void APIENTRY fb_ctable(D3D12DDI_HCOMMANDLIST h, UINT i, D3D12DDI_GPU_DESCRIPTOR_HANDLE b) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetComputeRootDescriptorTable(h, i, b);
    }
    static void APIENTRY fb_cconst(D3D12DDI_HCOMMANDLIST h, UINT i, UINT d, UINT o) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetComputeRoot32BitConstant(h, i, d, o);
    }
    static void APIENTRY fb_cconsts(D3D12DDI_HCOMMANDLIST h, UINT i, UINT n, const void* d, UINT o) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetComputeRoot32BitConstants(h, i, n, d, o);
    }
    static void APIENTRY fb_ccbv(D3D12DDI_HCOMMANDLIST h, UINT i, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetComputeRootConstantBufferView(h, i, va);
    }
    static void APIENTRY fb_csrv(D3D12DDI_HCOMMANDLIST h, UINT i, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetComputeRootShaderResourceView(h, i, va);
    }
    static void APIENTRY fb_cuav(D3D12DDI_HCOMMANDLIST h, UINT i, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetComputeRootUnorderedAccessView(h, i, va);
    }
    static void APIENTRY fb_draw(D3D12DDI_HCOMMANDLIST h, UINT v, UINT i, UINT fv, UINT fi) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnDrawInstanced(h, v, i, fv, fi);
    }
    static void APIENTRY fb_draw_idx(D3D12DDI_HCOMMANDLIST h, UINT idx, UINT i, UINT fi, INT bv, UINT finst) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnDrawIndexedInstanced(h, idx, i, fi, bv, finst);
    }
    static void APIENTRY fb_dispatch(D3D12DDI_HCOMMANDLIST h, UINT x, UINT y, UINT z) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnDispatch(h, x, y, z);
    }
    static void APIENTRY fb_viewports(D3D12DDI_HCOMMANDLIST h, UINT n, const D3D12DDI_VIEWPORT* v) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnRsSetViewports(h, n, v);
    }
    static void APIENTRY fb_pso(D3D12DDI_HCOMMANDLIST h, D3D12DDI_HPIPELINESTATE p) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetPipelineState(h, p);
    }
    static void APIENTRY fb_heaps(D3D12DDI_HCOMMANDLIST h, UINT n, D3D12DDI_HDESCRIPTORHEAP* heaps) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnSetDescriptorHeaps(h, n, heaps);
    }
    static void APIENTRY fb_rtvs(D3D12DDI_HCOMMANDLIST h, UINT n, const D3D12DDI_CPU_DESCRIPTOR_HANDLE* r, BOOL sr,
                                 const D3D12DDI_CPU_DESCRIPTOR_HANDLE* d) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnOMSetRenderTargets(h, n, r, sr, d);
    }
    static void APIENTRY fb_mesh(D3D12DDI_HCOMMANDLIST h, UINT x, UINT y, UINT z) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnDispatchMesh(h, x, y, z);
    }
    static void APIENTRY fb_clear_rtv(D3D12DDI_HCOMMANDLIST h, D3D12DDI_CPU_DESCRIPTOR_HANDLE v, const FLOAT c[4],
                                      UINT n, const D3D12DDI_RECT* r) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnClearRenderTargetView(h, v, c, n, r);
    }
    static void APIENTRY fb_clear_dsv(D3D12DDI_HCOMMANDLIST h, D3D12DDI_CPU_DESCRIPTOR_HANDLE v, UINT f, FLOAT d,
                                      UINT8 s, UINT n, const D3D12DDI_RECT* r) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnClearDepthStencilView(h, v, f, d, s, n, r);
    }
    static void APIENTRY fb_exec_ind(D3D12DDI_HCOMMANDLIST h, D3D12DDI_HCOMMANDSIGNATURE sig, UINT max_c,
                                     D3D12DDIARG_BUFFER_PLACEMENT args, D3D12DDIARG_BUFFER_PLACEMENT cnt) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnExecuteIndirect(h, sig, max_c, args, cnt);
    }
    static void APIENTRY fb_res_barrier(D3D12DDI_HCOMMANDLIST h, UINT n,
                                        const D3D12DDIARG_RESOURCE_BARRIER_0022* b) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnResourceBarrier(h, n, b);
    }
    static void APIENTRY fb_barrier88(D3D12DDI_HCOMMANDLIST h, UINT32 n, const D3D12DDIARG_BARRIER_0088* b) {
        fallback_hits.fetch_add(1, std::memory_order_relaxed);
        g_list.pfnBarrier(h, n, b);
    }
    static D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 make_table() {
        D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 t = g_list;
        t.pfnIaSetTopology = fb_topology;
        t.pfnRsSetScissorRects = fb_scissors;
        t.pfnOmSetBlendFactor = fb_blend;
        t.pfnOmSetStencilRef = fb_stencil;
        t.pfnSetGraphicsRootSignature = fb_grs;
        t.pfnSetGraphicsRootDescriptorTable = fb_gtable;
        t.pfnSetGraphicsRoot32BitConstant = fb_gconst;
        t.pfnSetGraphicsRoot32BitConstants = fb_gconsts;
        t.pfnSetGraphicsRootConstantBufferView = fb_gcbv;
        t.pfnSetGraphicsRootShaderResourceView = fb_gsrv;
        t.pfnSetGraphicsRootUnorderedAccessView = fb_guav;
        t.pfnIASetIndexBuffer = fb_ib;
        t.pfnIASetVertexBuffers = fb_vb;
        t.pfnSetComputeRootSignature = fb_crs;
        t.pfnSetComputeRootDescriptorTable = fb_ctable;
        t.pfnSetComputeRoot32BitConstant = fb_cconst;
        t.pfnSetComputeRoot32BitConstants = fb_cconsts;
        t.pfnSetComputeRootConstantBufferView = fb_ccbv;
        t.pfnSetComputeRootShaderResourceView = fb_csrv;
        t.pfnSetComputeRootUnorderedAccessView = fb_cuav;
        t.pfnDrawInstanced = fb_draw;
        t.pfnDrawIndexedInstanced = fb_draw_idx;
        t.pfnDispatch = fb_dispatch;
        t.pfnRsSetViewports = fb_viewports;
        t.pfnSetPipelineState = fb_pso;
        t.pfnSetDescriptorHeaps = fb_heaps;
        t.pfnOMSetRenderTargets = fb_rtvs;
        t.pfnDispatchMesh = fb_mesh;
        t.pfnClearRenderTargetView = fb_clear_rtv;
        t.pfnClearDepthStencilView = fb_clear_dsv;
        t.pfnExecuteIndirect = fb_exec_ind;
        t.pfnResourceBarrier = fb_res_barrier;
        t.pfnBarrier = fb_barrier88;
        return t;
    }
};

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    publish_sleep_interleavings();
    _dup2(_fileno(stdout), _fileno(stderr));        // engine-ddi's log lines, in order with the results
    SetEnvironmentVariableA("AMDGPU_WDDM_LOG", "stderr"); // the sink is off by default (stdio-log.h)
    // Read by a lab build only, once per process (entry_knobs): before the first call that can read the knobs. Close
    // to the defaults (20 and 100 us), so the timing of the other checks stays as it was.
    SetEnvironmentVariableA("BC250_REPLAY_SPIN_US", "19");
    SetEnvironmentVariableA("BC250_REPLAY_YIELD_US", "99");
    // A drain that never ends would hang the build: give up after two minutes.
    std::thread([] {
        Sleep(120000);
        std::printf("FAIL  watchdog: the test has run for 120 s\n");
        std::fflush(stdout);
        _exit(3);
    }).detach();
    const DWORD self = GetCurrentThreadId();

    const FillInfo fill{sizeof(FillInfo), resolve_device};
    check(fill_device_core(&g_core, sizeof(g_core), &fill) == S_OK &&
              fill_command_list(&g_compute_list, sizeof(g_compute_list), kComputeListTable, &fill) == S_OK &&
              fill_command_list(&g_list, sizeof(g_list), kGraphicsListTable, &fill) == S_OK &&
              fill_render_pass(&g_pass, sizeof(g_pass), &fill) == S_OK && g_pass.pfnBeginRenderPass &&
              g_pass.pfnEndRenderPass,
          "tables filled, the render pass table among them");
    // L68 by DDI build: select_barrier keeps the 0088 entry fill_command_list put there for 92 and 93 and refuses
    // 94 (another layout), 91, 95 and a null table with the slot unchanged. make_list_0094 builds the 0094 layout,
    // in the compute table too: every other slot as filled, L68 an entry of the 0094 type.
    {
        using T94 = D3D12DDI_COMMAND_LIST_FUNCS_3D_0094;
        static_assert(std::is_same_v<decltype(T94{}.pfnBarrier), PFND3D12DDI_BARRIER_0094>);
        D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 t92 = g_list, t93 = g_list, other = g_list, compute{};
        const bool picked = select_barrier(&t92, 92) && select_barrier(&t93, 93);
        const bool refused = !select_barrier(&other, 94) && !select_barrier(&other, 91) &&
                             !select_barrier(&other, 95) && !select_barrier(nullptr, 92);
        T94 t94{}, compute94{};
        const bool made = make_list_0094(g_list, &t94) && !make_list_0094(g_list, nullptr);
        D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 rest{};
        std::memcpy(&rest, &t94, sizeof(rest));
        rest.pfnBarrier = g_list.pfnBarrier;
        const bool compute_made = fill_command_list(&compute, sizeof(compute), kComputeListTable, &fill) == S_OK &&
                                  make_list_0094(compute, &compute94) && compute94.pfnBarrier == t94.pfnBarrier;
        check(picked && refused && made && compute_made && t92.pfnBarrier == g_list.pfnBarrier &&
                  t93.pfnBarrier == g_list.pfnBarrier && t94.pfnBarrier &&
                  reinterpret_cast<void*>(t94.pfnBarrier) != reinterpret_cast<void*>(g_list.pfnBarrier) &&
                  other.pfnBarrier == g_list.pfnBarrier && std::memcmp(&rest, &g_list, sizeof(rest)) == 0,
              "L68 by DDI build: 92 and 93 the 0088 entry; the 0094 layout its own typed entry in both tables, every "
              "other slot unchanged; 94, 91, 95 and no table refused by the 0092 layout");
        g_barrier94 = t94.pfnBarrier;
    }

    // 1. The policy's refusals; on, off and on again.
    {
        Fixture f;
        const ReplayPolicy p{sizeof(ReplayPolicy), 1, 4, 1u << 20, &f.shell, replay_worker, replay_drained};
        auto refused = [&](ReplayPolicy q) {
            return set_replay_policy(&f.context, &q) == E_INVALIDARG && !f.context.replay;
        };
        ReplayPolicy q = p;
        check(set_replay_policy(nullptr, &p) == E_INVALIDARG && set_replay_policy(&f.context, nullptr) == E_INVALIDARG,
              "policy: null context and null policy refused");
        q.size += 4;
        const bool size = refused(q);
        q = p;
        q.enabled = 2;
        const bool enabled = refused(q);
        q = p;
        q.rings = 0;
        bool rings = refused(q);
        q.rings = kMaxReplayRings + 1;
        rings = rings && refused(q);
        q = p;
        q.ring_bytes = 32u << 10;
        bool bytes = refused(q);
        q.ring_bytes = 128u << 20;
        bytes = bytes && refused(q);
        q.ring_bytes = 96u << 10;
        bytes = bytes && refused(q);
        q = p;
        q.worker = nullptr;
        bool hooks = refused(q);
        q = p;
        q.drained = nullptr;
        hooks = hooks && refused(q);
        check(size && enabled && rings && bytes && hooks,
              "policy: wrong size, enabled 2, rings 0 or 17, ring bytes 32 KiB, 128 MiB or 96 KiB, and a null hook "
              "refused, nothing set");
        check(set_replay_policy(&f.context, &p) == S_OK && f.context.replay, "policy: on");
        Replay* first = f.context.replay;
        check(set_replay_policy(&f.context, &p) == E_INVALIDARG && f.context.replay == first,
              "policy: on while on refused, the policy held kept");
        ReplayPolicy junk{};
        junk.size = sizeof(junk);
        junk.rings = 99;
        check(set_replay_policy(&f.context, &junk) == S_OK && !f.context.replay && f.off(),
              "policy: off (enabled 0 ignores the other fields), and off again");
        check(f.on() && f.context.replay && f.off() && !f.context.replay && !f.shell.started,
              "policy: on again and off; no ring and no thread without a recording call");
    }
    // BD-225: the workers' windows. A lab build takes them from BC250_REPLAY_SPIN_US and BC250_REPLAY_YIELD_US (set at
    // the start of main); a release build reads neither and keeps 20 and 100 us.
    {
        Fixture f;
        const bool on = f.on(8, 4u << 20, true);
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        const uint64_t qpf = static_cast<uint64_t>(frequency.QuadPart);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        const uint64_t spin = 19, yield = 99;
        const char* text = "worker spin 19 us, yield 99 us (environment)";
#else
        const uint64_t spin = 20, yield = 100;
        const char* text = "worker spin 20 us, yield 100 us (default)";
#endif
        check(on && f.replay()->spin_ticks == qpf * spin / 1000000 && f.replay()->yield_ticks == qpf * yield / 1000000 &&
                  !f.line("replay policy: on", {text}).empty(),
              "policy: the workers' spin and yield windows (lab: the knobs, release: the defaults) set and named on the "
              "policy line");
    }

    // 2. Exactness: the same calls and arguments with the policy off and on.
    {
        Fixture f;
        Objects o(&f.context);
        Sources s(o);
        ListBox& a = f.list();
        ListBox& b = f.list();
        a.engine.caller = self;
        b.engine.caller = self;
        f.reset(a);
        sequence(a, o, s);
        f.close(a);
        check(f.on(), "exactness: policy on");
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        f.reset(b);
        b.engine.gate = gate;
        sequence(b, o, s);
        const uint64_t held = b.engine.calls.load();
        SetEvent(gate);
        f.close(b);
        const std::string where = difference(a.engine.log, b.engine.log);
        const size_t lines = lines_of(b.engine.log).size();
        check(where.empty() && lines > 70, "exactness: %zu engine calls, the same with the policy off and on%s%s",
              lines, where.empty() ? "" : "; first difference at ", where.c_str());
        size_t covered = 0;
        std::string missing;
        for (const char* name : kMethods) {
            if (b.engine.log.find(std::string("\n") + name + "(") != std::string::npos) ++covered;
            else missing += std::string(" ") + name;
        }
        check(covered == std::size(kMethods), "exactness: %zu of %zu converted engine methods reached%s", covered,
              std::size(kMethods), missing.c_str());
        check(held == 1 && b.engine.caller_calls == 1 && !b.engine.gate_timeouts,
              "exactness: every recorded call and the Close ran on the worker after the sequence (engine calls before "
              "the gate opened %llu: the Reset; on the recording thread %llu: the Reset)",
              ull(held), ull(b.engine.caller_calls));
        check(!a.engine.unexpected && !b.engine.unexpected && !b.engine.crossed && !b.engine.stale &&
                  !f.shell.list_errors && !f.shell.device_errors && !f.device.unexpected,
              "exactness: no slot refused, no unexpected engine method, one call at a time, no released object named");
        check(f.device.heaps_made == 3 && f.device.copies > 0,
              "exactness: snapshot heaps of three types (%u), %llu descriptor copies", f.device.heaps_made.load(),
              ull(f.device.copies));
        check(f.off() && !f.device.heaps_live && f.shell.started == 1 && f.shell.ended == 1,
              "exactness: policy off, one worker started and joined, snapshot heaps released");
        CloseHandle(gate);
    }

    // 3. Drains. Each list's worker calls are held at the list's gate until the drain waits (held, Opener), so every
    //    drain below had calls to wait for; each check reads when the engine call the drain guards ran.
    {
        Fixture f;
        Objects o(&f.context);
        check(f.on(), "drains: policy on");
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        auto hold = [&](ListBox& l) {                               // before the list's Reset, made on this thread
            drain_all(&f.context, Drain::Teardown);                 // nothing of an earlier list waits at the gate
            ResetEvent(gate);
            l.engine.caller = self;
            l.engine.gate = gate;
        };

        // Close: the list's last entry. It returns with the worker still held, the list closed; the engine Close runs
        // after the list's calls, and the E_OUTOFMEMORY a deferred call latched there reaches the runtime from the
        // list's next drain, here its Reset.
        ListBox& a = f.list();
        hold(a);
        f.reset(a);
        f.draws(a, 1, 20);
        g_list.pfnOmSetStencilRef(a.h, FakeList::kLatchStencil);
        f.draws(a, 21, 5);
        const uint32_t errors = f.shell.list_errors.load();
        g_list.pfnCloseCommandList(a.h);
        const bool at_once = a.engine.calls == 1 && !a.record.recording && f.shell.list_errors == errors;
        const bool reopened = held(f.replay(), gate, [&] { f.reset(a); });
        const std::vector<std::string> a_lines = lines_of(a.engine.log);
        check(at_once && reopened && a.engine.calls == 28 && a_lines.size() == 28 && starts(a_lines[27], "Close(") &&
                  f.shell.list_errors == errors + 1 && f.shell.list_error == E_OUTOFMEMORY &&
                  !a.record.recording && a.record.close_hr == E_OUTOFMEMORY,
              "drains: Close returns before the list's 26 calls run, the list closed; the engine Close runs on the "
              "worker after them; Reset reports E_OUTOFMEMORY and never resets the failed engine list");
        f.reset(a);
        check(a.engine.calls == 28 && f.shell.list_errors == errors + 2 &&
                  a.record.close_hr == E_OUTOFMEMORY && !a.record.recording,
              "drains: repeated Reset preserves and reports the first Close failure without engine calls");

        // Reset of a list that is still recording.
        ListBox& r = f.list();
        hold(r);
        f.reset(r);
        f.draws(r, 1, 20);
        const bool reset = held(f.replay(), gate, [&] { f.reset(r); });
        const std::vector<std::string> r_lines = lines_of(r.engine.log);
        check(reset && r_lines.size() == 22 && starts(r_lines.back(), "Reset("),
              "drains: Reset runs after the list's 20 calls");
        f.close(r);

        // ExecuteBundle: the bundle and the parent drained, the engine call made in between in order.
        ListBox& bundle = f.list(D3D12_COMMAND_LIST_TYPE_BUNDLE);
        f.reset(bundle);
        f.draws(bundle, 1, 5);
        f.close(bundle);
        ListBox& parent = f.list();
        hold(parent);
        f.reset(parent);
        parent.engine.ordered = true;
        f.draws(parent, 1, 20);
        const bool bundled = held(f.replay(), gate, [&] { g_list.pfnExecuteBundle(parent.h, bundle.h); });
        f.draws(parent, 21, 3);
        f.close(parent);
        const std::vector<std::string> p_lines = lines_of(parent.engine.log);
        check(bundled && p_lines.size() == 26 &&
                  p_lines[21] == "ExecuteBundle(" + std::to_string(bundle.engine.id) + ",)" &&
                  !parent.engine.disorder && f.calls(Drain::Bundle) == 2 && f.waits(Drain::Bundle) == 1,
              "drains: ExecuteBundle after the parent's 20 calls and before its next 3 (bundle drains %llu, waited "
              "%llu)",
              ull(f.calls(Drain::Bundle)), ull(f.waits(Drain::Bundle)));

        // ExecuteCommandLists of a closed list: the queue gets it after all its calls and its Close.
        FakeQueue queue;
        FakeFence fence;
        EngineQueue q{};
        q.context = &f.context;
        q.queue = &queue;
        q.fence = &fence;
        q.id = 1;
        q.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        InitializeSRWLock(&q.submit_lock);
        f.context.queues[0] = &q;
        f.context.queue_mask = 1;
        ListBox& e = f.list();
        hold(e);
        f.reset(e);
        f.draws(e, 1, 20);
        g_list.pfnCloseCommandList(e.h);
        HRESULT executed = E_FAIL;
        const bool submitted = held(f.replay(), gate, [&] { executed = execute_command_lists(&q, 1, &e.h); });
        check(submitted && executed == S_OK && queue.calls_at_execute == 22 && f.waits(Drain::Ecl) == 1 &&
                  queue.execute_calls == 1 && queue.signal_calls == 1,
              "drains: ExecuteCommandLists submits the closed list after its 20 calls (the queue saw %llu engine calls)",
              ull(queue.calls_at_execute));
        f.reset(e);
        check(e.record.recording && e.record.close_hr == S_OK && e.engine.calls == 23,
              "drains: a successful Close and execute still permit Reset");
        f.close(e);
        f.context.queues[0] = nullptr;
        f.context.queue_mask = 0;

        // The destroy of a list: its calls run before the engine list's final Release.
        ListBox& gone = f.list();
        hold(gone);
        f.reset(gone);
        f.draws(gone, 1, 20);
        const bool destroyed = held(f.replay(), gate, [&] { g_core.pfnDestroyCommandList(f.hdevice, gone.h); });
        check(destroyed && gone.engine.calls_at_release == 21 && !gone.engine.stale &&
                  gone.record.h.tag == Tag::Poisoned,
              "drains: DestroyCommandList releases the engine list after its 21 calls (%llu)",
              ull(gone.engine.calls_at_release));

        // A pool's reset and destroy: every ring, so the lists recording into its allocators are done with them.
        PoolBox pool;
        f.make_pool(pool);
        ListBox& user = f.list();
        hold(user);
        f.reset(user, &pool);
        auto* allocator = static_cast<FakeAllocator*>(pool.pool.allocators[D3D12_COMMAND_LIST_TYPE_DIRECT]);
        allocator->watched = &user.engine;
        f.draws(user, 1, 20);
        const bool pool_reset = held(f.replay(), gate, [&] { g_core.pfnResetCommandPool(f.hdevice, {&pool.pool}); });
        ResetEvent(gate);
        f.draws(user, 21, 20);
        const bool pool_destroyed =
            held(f.replay(), gate, [&] { g_core.pfnDestroyCommandPool(f.hdevice, {&pool.pool}); });
        check(pool_reset && pool_destroyed && allocator->calls_at_reset == 21 && allocator->calls_at_release == 41 &&
                  f.waits(Drain::Pool) == 2,
              "drains: ResetCommandPool and DestroyCommandPool reach the allocator after the calls before them (%llu, "
              "%llu)",
              ull(allocator->calls_at_reset), ull(allocator->calls_at_release));
        f.close(user);

        // With no list of the pool open, its reset and a Reset into it wait for the pool's pending Close only: the
        // engine Close reaches the allocator.
        PoolBox pool2;
        f.make_pool(pool2);
        ListBox& closer = f.list();
        hold(closer);
        f.reset(closer, &pool2);
        auto* allocator2 = static_cast<FakeAllocator*>(pool2.pool.allocators[D3D12_COMMAND_LIST_TYPE_DIRECT]);
        allocator2->watched = &closer.engine;
        f.draws(closer, 1, 20);
        g_list.pfnCloseCommandList(closer.h);
        const uint64_t pool_drains = f.calls(Drain::Pool), close_waits = f.waits(Drain::Closes);
        const bool closes_reset =
            held(f.replay(), gate, [&] { g_core.pfnResetCommandPool(f.hdevice, {&pool2.pool}); });
        const bool reset_after_close = allocator2->calls_at_reset == 22 && f.calls(Drain::Pool) == pool_drains &&
                                       f.waits(Drain::Closes) == close_waits + 1;
        hold(closer);
        f.reset(closer, &pool2);
        f.draws(closer, 1, 20);
        g_list.pfnCloseCommandList(closer.h);
        ListBox& next = f.list();
        next.engine.caller = self;
        const bool closes_list = held(f.replay(), gate, [&] { f.reset(next, &pool2); });
        const std::vector<std::string> c_lines = lines_of(closer.engine.log);
        check(closes_reset && reset_after_close && closes_list && starts(c_lines.back(), "Close(") &&
                  next.engine.calls == 1 && f.waits(Drain::Closes) == close_waits + 2,
              "drains: ResetCommandPool with no list of the pool open, and a Reset into the pool, wait for the pool's "
              "pending Close only (allocator reset after %llu calls, Close waits %llu)",
              ull(allocator2->calls_at_reset), ull(f.waits(Drain::Closes) - close_waits));
        f.close(next);
        g_core.pfnDestroyCommandPool(f.hdevice, {&pool2.pool});

        // SetPipelineStackSize: every ring, so the size lands after the calls recorded before it.
        ListBox& rt = f.list();
        hold(rt);
        f.reset(rt);
        f.draws(rt, 1, 20);
        o.properties.watched = &rt.engine;
        const bool sized = held(f.replay(), gate, [&] {
            g_core.pfnSetPipelineStackSize(D3D12DDI_HSTATEOBJECT_0054{&o.state_object}, 4096);
        });
        check(sized && o.properties.calls_at_set == 21 && o.properties.size == 4096 && f.waits(Drain::Stack) == 1,
              "drains: SetPipelineStackSize reaches the engine after the 21 calls before it (%llu)",
              ull(o.properties.calls_at_set));
        f.close(rt);

        uint64_t hooked = 0;
        for (Drain k :
             {Drain::Reset, Drain::Bundle, Drain::Ecl, Drain::Destroy, Drain::Pool, Drain::Closes, Drain::Stack})
            hooked += f.calls(k);
        check(hooked > 0 && f.shell.drained == hooked && !f.calls(Drain::Switch) && !f.calls(Drain::Direct),
              "drains: the drained hook ran once per drain of a DDI call (%llu), never for an encode-side drain",
              ull(hooked));
        uint64_t timeouts = 0;
        for (const auto& l : f.lists) timeouts += l->engine.gate_timeouts;
        check(f.off() && !f.device.heaps_live && !timeouts, "drains: policy off, no call waited out its gate");
        CloseHandle(gate);
    }

    // Failed Close containment, both inline and held on a worker until the queue drain. No GPU is involved.
    for (bool deferred : {false, true}) {
        Fixture f;
        if (deferred) check(f.on(), "failed Close: replay on");
        FakeQueue queue;
        FakeFence fence;
        EngineQueue q{};
        q.context = &f.context; q.queue = &queue; q.fence = &fence;
        q.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ListBox& good = f.list();
        f.reset(good); f.close(good);
        ListBox& bad = f.list();
        f.reset(bad);
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bad.engine.caller = self;
        bad.engine.gate = gate;
        g_list.pfnOmSetStencilRef(bad.h, FakeList::kLatchStencil);
        g_list.pfnCloseCommandList(bad.h);
        const D3D12DDI_HCOMMANDLIST batch[]{good.h, bad.h};
        HRESULT hr = S_OK;
        const auto execute = [&] { hr = execute_command_lists(&q, 2, batch); };
        bool waited = true;
        if (deferred) waited = held(f.replay(), gate, execute);
        else execute();
        check(waited && hr == E_OUTOFMEMORY && !queue.execute_calls && !queue.signal_calls &&
                  f.shell.device_errors == 1 && f.shell.device_error == hr && f.shell.error_thread == self,
              "failed Close (%s): entire batch refused before backend Execute/Signal; device callback on API thread",
              deferred ? "deferred" : "inline");
        const uint64_t calls = bad.engine.calls.load();
        const HRESULT again = execute_command_lists(&q, 2, batch);
        f.reset(bad);
        g_list.pfnCloseCommandList(bad.h);
        check(again == hr && bad.record.close_hr == hr && bad.engine.calls == calls &&
                  !queue.execute_calls && !queue.signal_calls && f.shell.list_error == hr &&
                  f.shell.error_thread == self && f.shell.error_list.handle == bad.record.rt.handle,
              "failed Close (%s): Execute, Reset and Close preserve the error and never re-enter the engine list",
              deferred ? "deferred" : "inline");
        g_core.pfnDestroyCommandList(f.hdevice, bad.h);
        check(bad.engine.refs == 0 && bad.record.h.tag == Tag::Poisoned,
              "failed Close (%s): the drained list can still be destroyed exactly once",
              deferred ? "deferred" : "inline");
        check(f.off() && !bad.engine.gate_timeouts, "failed Close: workers joined without a gate timeout");
        CloseHandle(gate);
    }
    for (bool deferred : {false, true}) {
        Fixture f;
        if (deferred) check(f.on(), "failed bundle: replay on");
        ListBox& parent = f.list();
        ListBox& bundle = f.list(D3D12_COMMAND_LIST_TYPE_BUNDLE);
        f.reset(parent); f.reset(bundle);
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bundle.engine.caller = self; bundle.engine.gate = gate;
        g_list.pfnOmSetStencilRef(bundle.h, FakeList::kLatchStencil);
        g_list.pfnCloseCommandList(bundle.h);
        const uint64_t parent_calls = parent.engine.calls.load();
        const uint32_t errors = f.shell.list_errors.load();
        const auto execute = [&] { g_list.pfnExecuteBundle(parent.h, bundle.h); };
        bool waited = true;
        if (deferred) waited = held(f.replay(), gate, execute);
        else execute();
        check(waited && parent.engine.calls == parent_calls && bundle.record.close_hr == E_OUTOFMEMORY &&
                  f.shell.list_errors == errors + 1 && f.shell.list_error == E_OUTOFMEMORY &&
                  f.shell.error_list.handle == parent.record.rt.handle && f.shell.error_thread == self,
              "failed bundle: no backend ExecuteBundle; the parent recording list receives the error on API thread");
        g_list.pfnExecuteBundle(parent.h, bundle.h);
        check(parent.engine.calls == parent_calls && f.shell.list_errors == errors + 2 &&
                  bundle.record.close_hr == E_OUTOFMEMORY,
              "failed bundle: repeated use remains refused");
        check(f.off() && !bundle.engine.gate_timeouts, "failed bundle: workers joined without a gate timeout");
        CloseHandle(gate);
    }

    // Initialization Close, retirement Signal and init-fence Signal failures all stop application submission.
    // A successful control uses the same fake lists, fences and private init queue, including the initialization batch.
    for (unsigned mode = 0; mode != 4; ++mode) {
        Fixture f;
        Objects objects(&f.context);
        FakeQueue queue, init_q_eng;
        FakeFence fence, init_retire_fence, init_fence;
        FakeAllocator allocator;
        FakeList init_list;
        init_list.caller = self;
        if (mode == 0) init_list.after_reset_close = E_OUTOFMEMORY;
        if (mode == 1 || mode == 2) init_q_eng.fail_signal_at = mode;
        init_q_eng.signal_failure = mode == 1 ? E_FAIL : E_INVALIDARG;
        EngineQueue q{}, iq{};
        q.context = iq.context = &f.context;
        q.queue = &queue; q.fence = &fence; q.type = D3D12_COMMAND_LIST_TYPE_DIRECT; q.id = 1; q.slot = 0;
        iq.queue = &init_q_eng; iq.fence = &init_retire_fence; iq.type = D3D12_COMMAND_LIST_TYPE_DIRECT; iq.id = 2; iq.slot = 1;
        f.context.queues[0] = &q; f.context.queues[1] = &iq; f.context.queue_mask = 3;
        f.context.init_queue.store(&iq);
        f.context.init_fence = &init_fence;
        f.context.init_lists.push_back({&allocator, &init_list, 0});
        ListBox& application = f.list();
        f.reset(application); f.close(application);
        queue_initialization(&f.context, &objects.texture);
        const HRESULT expected = mode == 0 ? E_OUTOFMEMORY : mode == 1 ? E_FAIL : mode == 2 ? E_INVALIDARG : S_OK;
        const HRESULT hr = execute_command_lists(&q, 1, &application.h);
        const uint32_t init_execs = mode == 0 ? 0 : 1;
        const uint32_t init_sigs = mode == 0 ? 0 : mode == 3 ? 2 : mode;
        const uint32_t app_execs = mode == 3 ? 1 : 0;
        const uint32_t app_sigs = mode == 3 ? 1 : 0;
        check(hr == expected && init_q_eng.execute_calls == init_execs && init_q_eng.signal_calls == init_sigs &&
                  queue.execute_calls == app_execs && queue.signal_calls == app_sigs &&
                  f.context.init_failure == expected &&
                  (mode == 3 || (f.shell.device_error == expected && f.shell.error_thread == self)),
              "initialization mode %u: HRESULT %08lx, init executes %u/signals %u, app executes %u/signals %u",
              mode, static_cast<unsigned long>(hr), init_q_eng.execute_calls, init_q_eng.signal_calls,
              queue.execute_calls, queue.signal_calls);
        if (FAILED(expected)) {
            const uint64_t state = iq.state.load(), init_calls = init_list.calls.load();
            init_q_eng.signal_failure = E_UNEXPECTED;
            queue_initialization(&f.context, &objects.texture2);
            const HRESULT later = execute_command_lists(&q, 1, &application.h);
            check(later == expected && f.shell.device_errors == 2 && f.shell.device_error == expected &&
                      init_q_eng.execute_calls == init_execs && init_q_eng.signal_calls == init_sigs &&
                      queue.execute_calls == 0 && queue.signal_calls == 0 &&
                      init_list.calls == init_calls && iq.state == state,
                  "initialization mode %u: later work preserves the first error, retirement state and backend counts", mode);
            cancel_initialization(&f.context, &objects.texture2);
        } else {
            f.reset(application); f.close(application);
            check(execute_command_lists(&q, 1, &application.h) == S_OK && queue.execute_calls == 2 &&
                      queue.signal_calls == 2 && queue.wait_calls == 1 && !f.shell.device_errors,
                  "initialization control: a later valid Reset/Close/Execute still succeeds");
        }
        release_initialization(&f.context);
        check(init_list.refs == 0 && allocator.refs == 0 && init_fence.refs == 0,
              "initialization mode %u: fixture-owned internal objects released once", mode);
        f.context.init_queue.store(nullptr);
        f.context.queues[0] = f.context.queues[1] = nullptr; f.context.queue_mask = 0;
    }

    // Back-to-back initialization batches on the private DIRECT init queue must never reset an allocator whose
    // previous batch has not completed, and neither application queue borrows the other.
    {
        Fixture f;
        Objects objects(&f.context), more(&f.context);
        FakeQueue a, b, iq_eng;
        FakeFence first, second, iq_fence, init;
        FakeAllocator alloc1, alloc2;
        FakeList list1, list2;
        list1.caller = list2.caller = self;
        EngineQueue q1{}, q2{}, iq{};
        q1.context = q2.context = iq.context = &f.context;
        q1.type = q2.type = iq.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        q1.id = 41; q1.queue = &a; q1.fence = &first; q1.slot = 0;
        q2.id = 42; q2.queue = &b; q2.fence = &second; q2.slot = 1;
        iq.id = 43; iq.queue = &iq_eng; iq.fence = &iq_fence; iq.slot = 2;
        f.context.queues[0] = &q1;
        f.context.queues[1] = &q2;
        f.context.queues[2] = &iq;
        f.context.queue_mask = 7;
        f.context.init_queue.store(&iq);
        f.context.init_fence = &init;
        f.context.init_lists.push_back({&alloc1, &list1, 0});
        f.context.init_lists.push_back({&alloc2, &list2, 0});
        iq_eng.delay_signals = true;
        queue_initialization(&f.context, &objects.texture);
        check(execute_command_lists(&q1, 0, nullptr) == S_OK && init.value == 0 && iq_fence.value == 0 &&
                  iq_eng.execute_calls == 1 && a.wait_calls == 1 &&
                  alloc1.calls_at_reset == 0 && alloc2.calls_at_reset == UINT64_MAX,
              "init-queue alloc reuse: batch 1 runs on private init_queue with pair 1");
        queue_initialization(&f.context, &objects.texture2);
        check(execute_command_lists(&q2, 0, nullptr) == S_OK && iq_eng.execute_calls == 2 && b.wait_calls == 1 &&
                  alloc2.calls_at_reset == 0 && f.context.init_lists.size() == 2,
              "init-queue alloc reuse: batch 2 takes pair 2 while pair 1 is still in flight");
        // Retire batch 1 (mark 1) while batch 2 (mark 2) stays in flight -> batch 3 reuses pair 1 without waiting.
        iq_fence.Signal(1);
        alloc1.calls_at_reset = alloc2.calls_at_reset = UINT64_MAX;
        queue_initialization(&f.context, &more.texture);
        const HRESULT hr = execute_command_lists(&q2, 0, nullptr);
        check(hr == S_OK && alloc1.calls_at_reset == 0 && alloc2.calls_at_reset == UINT64_MAX &&
                  iq_eng.execute_calls == 3 && !iq_eng.wait_calls && f.context.init_lists.size() == 2,
              "init-queue alloc reuse: batch 3 reuses completed pair 1 (pair1 reset %u, pair2 reset %u)",
              unsigned(alloc1.calls_at_reset != UINT64_MAX), unsigned(alloc2.calls_at_reset != UINT64_MAX));
        // Retire batch 2 (mark 2) while batch 3 (mark 3 on pair 1) stays in flight -> batch 4 reuses pair 2.
        iq_fence.Signal(2);
        init.Signal(2);
        iq_eng.delay_signals = false;
        alloc2.calls_at_reset = UINT64_MAX;
        queue_initialization(&f.context, &more.texture2);
        check(execute_command_lists(&q1, 0, nullptr) == S_OK && alloc2.calls_at_reset == 0 &&
                  f.context.init_lists.size() == 2 && !iq_eng.wait_calls,
              "init-queue alloc reuse: batch 4 reuses completed pair 2");
        release_initialization(&f.context);
        check(!alloc1.refs && !alloc2.refs && !list1.refs && !list2.refs && !init.refs,
              "init-queue alloc reuse: released both pairs and the shared fence");
        f.context.init_queue.store(nullptr);
        f.context.queues[0] = f.context.queues[1] = f.context.queues[2] = nullptr;
        f.context.queue_mask = 0;
    }

    // A removed device gives no proof that the previous batch has finished.
    {
        Fixture f;
        Objects objects(&f.context);
        FakeQueue queue, iq_eng;
        FakeFence fence, iq_fence, init_fence;
        FakeAllocator allocator;
        FakeList init_list;
        init_list.caller = self;
        EngineQueue q{}, iq{};
        q.context = iq.context = &f.context;
        q.queue = &queue; q.fence = &fence; q.type = D3D12_COMMAND_LIST_TYPE_DIRECT; q.id = 1; q.slot = 0;
        iq.queue = &iq_eng; iq.fence = &iq_fence; iq.type = D3D12_COMMAND_LIST_TYPE_DIRECT; iq.id = 2; iq.slot = 1;
        f.context.queues[0] = &q; f.context.queues[1] = &iq; f.context.queue_mask = 3;
        f.context.init_queue.store(&iq);
        f.context.init_fence = &init_fence;
        f.context.init_lists.push_back({&allocator, &init_list, 1});
        f.context.init_value = 1;
        init_fence.value = kFenceRemoved;
        ListBox& application = f.list();
        f.reset(application); f.close(application);
        queue_initialization(&f.context, &objects.texture);
        check(f.context.init_pending && f.context.init_head == &objects.texture,
              "removed device: a resource needs initialization");
        const HRESULT hr = execute_command_lists(&q, 1, &application.h);
        check(hr == DXGI_ERROR_DEVICE_REMOVED && f.context.init_failure == hr &&
                  f.shell.device_errors == 1 && f.shell.device_error == hr && f.shell.error_thread == self,
              "removed device: report the initialization error once on the calling thread");
        check(allocator.calls_at_reset == UINT64_MAX && !init_list.calls &&
                  !iq_eng.execute_calls && !iq_eng.signal_calls && !iq_eng.wait_calls &&
                  !queue.execute_calls && !queue.signal_calls && !queue.wait_calls,
              "removed device: leave the allocator, list and queues untouched");
        check(!f.context.init_pending && !f.context.init_head && objects.texture.init_state == kInitNone,
              "removed device: remove the resource from the pending batch");
        release_initialization(&f.context);
        check(init_list.refs == 0 && allocator.refs == 0 && init_fence.refs == 0,
              "removed device: release each internal object once");
        f.context.init_queue.store(nullptr);
        f.context.queues[0] = f.context.queues[1] = nullptr; f.context.queue_mask = 0;
    }

    // 4. Order across threads: a second thread records a list whose calls wait on the first thread's ring, held at
    //    the list's gate until the second thread waits for them.
    {
        Fixture f;
        check(f.on(), "switch: policy on");
        ListBox& w = f.list();
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        w.engine.caller = self;
        w.engine.gate = gate;
        f.reset(w);
        w.engine.ordered = true;
        const HANDLE recorded = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread first([&] {
            f.draws(w, 1, 30);
            SetEvent(recorded);
            WaitForSingleObject(release, INFINITE);
        });
        WaitForSingleObject(recorded, INFINITE);
        const bool parked = held(f.replay(), gate, [&] {           // first is alive: second gets a ring of its own
            std::thread([&] { f.draws(w, 31, 30); }).join();
        });
        // Read before this thread's Close, which is an entry too: it gets this thread a ring and a switch of its own.
        const bool switched = f.replay()->count == 2 && f.calls(Drain::Switch) == 1 && f.waits(Drain::Switch) == 1;
        SetEvent(release);
        first.join();
        f.close(w);
        check(parked && switched && !w.engine.disorder && w.engine.calls == 62 && !w.engine.gate_timeouts,
              "switch: a second thread waits for the list's calls on the first thread's ring, and the order holds "
              "(calls %llu, out of order %llu)",
              ull(w.engine.calls), ull(w.engine.disorder));
        check(f.off(), "switch: policy off");
        CloseHandle(gate);
        CloseHandle(recorded);
        CloseHandle(release);
    }
    {
        Fixture f;
        check(f.on(1), "direct: policy on with one ring");
        ListBox& w = f.list();
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        w.engine.caller = self;
        w.engine.gate = gate;
        f.reset(w);
        w.engine.ordered = true;
        w.engine.caller_calls = 0;
        const HANDLE recorded = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread first([&] {
            f.draws(w, 1, 30);
            SetEvent(recorded);
            WaitForSingleObject(release, INFINITE);
        });
        WaitForSingleObject(recorded, INFINITE);
        const bool parked = held(f.replay(), gate, [&] {           // no ring left: second records directly
            std::thread([&] {
                w.engine.caller = GetCurrentThreadId();
                f.draws(w, 31, 30);
            }).join();
        });
        SetEvent(release);
        first.join();
        f.close(w);
        check(parked && !w.engine.disorder && w.engine.calls == 62 && w.engine.caller_calls == 30 &&
                  !w.engine.gate_timeouts && f.replay()->count == 1 && f.replay()->direct_lookups == 1 &&
                  f.calls(Drain::Switch) == 1 && f.waits(Drain::Switch) == 1,
              "direct: a thread beyond the ring cap waits for the list's calls on the ring, then records directly "
              "(direct calls %llu, out of order %llu)",
              ull(w.engine.caller_calls), ull(w.engine.disorder));
        check(f.off(), "direct: policy off");
        CloseHandle(gate);
        CloseHandle(recorded);
        CloseHandle(release);
    }

    // 5. Bounds.
    {
        Fixture f;
        check(f.on(2, 64u << 10), "bounds: policy on with 64 KiB rings");
        ListBox& w = f.list();
        f.reset(w);
        w.engine.delay_ns = 1000;
        w.engine.ordered = true;
        f.draws(w, 1, 4000);                                        // 48 bytes each: the ring fills three times
        f.close(w);
        check(!w.engine.disorder && w.engine.calls == 4002 && f.waits(Drain::Space) > 0,
              "space: 4000 calls through a 64 KiB ring, in order, the producer waiting for room %llu times",
              ull(f.waits(Drain::Space)));

        ListBox& big = f.list();
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        big.engine.caller = self;
        big.engine.gate = gate;
        f.reset(big);
        big.engine.ordered = true;
        std::vector<UINT> constants(4096);
        for (size_t k = 0; k < constants.size(); ++k) constants[k] = static_cast<UINT>(k * 2654435761u);
        f.draws(big, 1, 10);
        const bool parked = held(f.replay(), gate, [&] {           // 16 KiB: over the 8 KiB entry limit
            g_list.pfnSetGraphicsRoot32BitConstants(big.h, 0, 4096, constants.data(), 0);
        });
        f.draws(big, 11, 10);
        f.close(big);
        const std::vector<std::string> lines = lines_of(big.engine.log);
        check(parked && lines.size() == 23 && starts(lines[11], "SetGraphicsRoot32BitConstants(0,4096,[") &&
                  !big.engine.disorder && big.engine.caller_calls == 2 && f.replay()->oversize == 1 &&
                  f.calls(Drain::Direct) == 1 && f.waits(Drain::Direct) == 1,
              "oversize: a call over the entry limit is made directly, after the list's calls on the ring");
        check(f.off(), "bounds: policy off");
        CloseHandle(gate);
    }
    {
        Fixture f;
        Objects o(&f.context);
        Sources s(o);
        f.device.fail_heaps = true;
        check(f.on(), "no snapshot heap: policy on, the device refuses descriptor heaps");
        ListBox& w = f.list();
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        w.engine.caller = self;
        w.engine.gate = gate;
        f.reset(w);
        w.engine.ordered = true;
        f.draws(w, 1, 5);
        bool parked = held(f.replay(), gate, [&] {
            g_list.pfnOMSetRenderTargets(w.h, 2, s.d.handles, FALSE, &s.d.handles[7]);
        });
        s.garble();
        ResetEvent(gate);
        f.draws(w, 6, 5);
        s.prepare(1);
        parked = held(f.replay(), gate, [&] {
            g_list.pfnClearRenderTargetView(w.h, s.d.handles[3], s.d.floats, 0, nullptr);
        }) && parked;
        f.draws(w, 11, 5);
        f.close(w);
        const std::vector<std::string> lines = lines_of(w.engine.log);
        check(parked && lines.size() == 19 && starts(lines[6], "OMSetRenderTargets(2,0,[") &&
                  starts(lines[12], "ClearRenderTargetView([") && !w.engine.disorder && w.engine.caller_calls == 3 &&
                  f.replay()->fallbacks == 2 && f.waits(Drain::Direct) == 2 && !f.device.heaps_made,
              "no snapshot heap: the calls that need one wait for the list's calls on the ring and are made directly "
              "(fallbacks %llu)",
              ull(f.replay()->fallbacks));
        check(f.off(), "no snapshot heap: policy off");
        CloseHandle(gate);
    }
    {
        Fixture f;
        Objects o(&f.context);
        Sources s(o);
        ListBox& a = f.list();
        ListBox& b = f.list();
        auto targets = [&](const ListBox& l) {
            for (uint32_t k = 0; k < 600; ++k) {
                s.prepare(k);
                g_list.pfnOMSetRenderTargets(l.h, 8, s.d.handles, FALSE, &s.d.handles[k % 8]);
                s.garble();
            }
        };
        f.reset(a);
        targets(a);
        f.close(a);
        check(f.on(), "slots: policy on");
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        b.engine.caller = self;
        b.engine.gate = gate;
        f.reset(b);
        const bool parked = held(f.replay(), gate, [&] { targets(b); });   // the worker held: no slot comes back
        f.close(b);
        const std::string where = difference(a.engine.log, b.engine.log);
        check(parked && where.empty() && f.waits(Drain::Slots) > 0,
              "slots: 600 calls with 8 render targets each (4800 RTV snapshots in 4096 slots), the same off and on, "
              "the producer waiting for slots %llu times%s%s",
              ull(f.waits(Drain::Slots)), where.empty() ? "" : "; first difference at ", where.c_str());
        check(f.off() && !f.device.heaps_live, "slots: policy off, snapshot heaps released");
        CloseHandle(gate);
    }

    // 6. Destroys while four threads record. Each recording thread hands an object to the destroyer once it has
    //    recorded its last call naming it; Wave 6B defers release of ordinary objects behind each active ring's
    //    published watermark instead of stalling on Drain::Destroy, so no pending call names a released object.
    //    The workers run live (gate signalled) spending 20 us per call; sub-tests below hold gate to test defer/reap.
    {
        Fixture f;
        check(f.on(), "destroys: policy on");
        constexpr int kThreads = 4;
        constexpr int kObjects = 120;
        struct Recorder {
            PoolBox pool;
            ListBox* list = nullptr;
            Thing things[kObjects * 4];
            ResourceRecord resources[kObjects]{};
            RootSignatureRecord signatures[kObjects]{};
            PipelineRecord pipelines[kObjects]{};
            QueryHeapRecord queries[kObjects]{};
        };
        const HANDLE gate = CreateEventW(nullptr, TRUE, TRUE, nullptr);
        auto recorders = std::make_unique<Recorder[]>(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            Recorder& r = recorders[t];
            f.make_pool(r.pool);
            r.list = &f.list();
            r.list->engine.delay_ns = 20000;
            r.list->engine.gate = gate;
            for (int k = 0; k < kObjects; ++k) {
                Thing* things = &r.things[k * 4];
                for (int j = 0; j < 4; ++j) things[j].id = static_cast<uint32_t>(1000 * (t + 1) + k * 4 + j);
                r.resources[k].h = RecordHeader{Tag::Resource, 0, &things[0], &f.context};
                r.resources[k].desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                r.resources[k].kind = ResourceKind::Placed;
                r.signatures[k].h = RecordHeader{Tag::RootSignature, 0, &things[1], &f.context};
                r.pipelines[k].h = RecordHeader{Tag::PipelineState, 0, &things[2], &f.context};
                r.queries[k].h = RecordHeader{Tag::QueryHeap, 0, &things[3], &f.context};
                r.queries[k].type = D3D12_QUERY_HEAP_TYPE_OCCLUSION;
                r.queries[k].count = 1;
            }
        }
        std::mutex lock;
        std::vector<std::pair<int, int>> handed;
        std::atomic<int> finished{0};
        uint64_t destroyed = 0;
        std::thread destroyer([&] {
            std::vector<std::pair<int, int>> batch;
            for (;;) {
                const bool last = finished.load() == kThreads;      // read before the swap: nothing is handed after
                {
                    std::lock_guard<std::mutex> hold(lock);
                    batch.swap(handed);
                }
                if (batch.empty()) {
                    if (last) return;
                    SwitchToThread();
                    continue;
                }
                for (const auto& [t, k] : batch) {
                    Recorder& r = recorders[t];
                    g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{&r.signatures[k]});
                    g_core.pfnDestroyPipelineState(f.hdevice, D3D12DDI_HPIPELINESTATE{&r.pipelines[k]});
                    g_core.pfnDestroyQueryHeap(f.hdevice, D3D12DDI_HQUERYHEAP{&r.queries[k]});
                    g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{},
                                                     D3D12DDI_HRESOURCE{&r.resources[k]});
                    ++destroyed;
                }
                batch.clear();
            }
        });
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back([&, t] {
                Recorder& r = recorders[t];
                ListBox& l = *r.list;
                l.engine.caller = GetCurrentThreadId();             // its Reset and Close pass the gate
                f.reset(l, &r.pool);
                for (int k = 0; k < kObjects; ++k) {
                    D3D12DDIARG_RESOURCE_BARRIER_0022 barrier{};
                    barrier.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
                    barrier.Transition.hResource.pDrvPrivate = &r.resources[k];
                    barrier.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_RENDER_TARGET;
                    barrier.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                    const D3D12DDI_HQUERYHEAP query{&r.queries[k]};
                    g_list.pfnSetGraphicsRootSignature(l.h, D3D12DDI_HROOTSIGNATURE{&r.signatures[k]});
                    g_list.pfnSetPipelineState(l.h, D3D12DDI_HPIPELINESTATE{&r.pipelines[k]});
                    g_list.pfnBeginQuery(l.h, query, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
                    g_list.pfnResourceBarrier(l.h, 1, &barrier);
                    g_list.pfnDrawInstanced(l.h, 3, 1, 0, 0);
                    g_list.pfnEndQuery(l.h, query, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
                    const D3D12DDI_HRESOURCE resource{&r.resources[k]};
                    g_list.pfnResourceCopy(l.h, resource, resource);
                    {
                        std::lock_guard<std::mutex> hold(lock);
                        handed.emplace_back(t, k);
                    }
                    if (k % 40 == 39) {
                        f.close(l);
                        f.reset(l, &r.pool);
                    }
                }
                f.close(l);
                ++finished;
            });
        for (std::thread& t : threads) t.join();
        destroyer.join();
        // Workers may still be finishing the final close bursts; drain + reap before checking final refcounts.
        drain_all(&f.context, Drain::Teardown);
        uint64_t stale = 0, crossed = 0, odd = 0, calls = 0, timeouts = 0;
        bool released = true;
        for (int t = 0; t < kThreads; ++t) {
            const FakeList& e = recorders[t].list->engine;
            stale += e.stale;
            crossed += e.crossed;
            odd += e.unexpected;
            calls += e.calls;
            timeouts += e.gate_timeouts;
            for (const Thing& x : recorders[t].things) released = released && !x.refs.load();
        }
        check(destroyed == kThreads * kObjects && released && !stale && !crossed && !odd && !timeouts &&
                  calls == kThreads * (7 * kObjects + 8) && !f.shell.list_errors && !f.shell.device_errors,
              "destroys: %llu objects destroyed while %d threads recorded %llu engine calls; none named a released "
              "object (stale %llu, crossed %llu)",
              ull(destroyed * 4), kThreads, ull(calls), ull(stale), ull(crossed));
        check(f.replay()->deferred_total.load() > 0 && f.waits(Drain::Destroy) <= f.replay()->deferred_fallbacks.load(),
              "destroys: Wave 6B watermark-deferred %llu releases (fallbacks %llu, Drain::Destroy waits %llu)",
              ull(f.replay()->deferred_total.load()), ull(f.replay()->deferred_fallbacks.load()),
              ull(f.waits(Drain::Destroy)));

        // Wave 6B (a): non-blocking watermark defer across all 6 deferred object kinds (all 6 genuinely referenced
        // on wl) + independent present_frame() reaping check before any list drain runs.
        {
            ListBox& wl = f.list();
            ResetEvent(gate);
            wl.engine.caller = self;
            wl.engine.gate = gate;
            f.reset(wl);
            Thing obj_rs, obj_pso, obj_qh, obj_dh, obj_cs, obj_res;
            obj_rs.id = 8001; obj_pso.id = 8002; obj_qh.id = 8003;
            obj_dh.id = 8004; obj_cs.id = 8005; obj_res.id = 8006;
            RootSignatureRecord rec_rs{{Tag::RootSignature, 0, &obj_rs, &f.context}};
            PipelineRecord rec_pso{{Tag::PipelineState, 0, &obj_pso, &f.context}};
            QueryHeapRecord rec_qh{{Tag::QueryHeap, 0, &obj_qh, &f.context}, D3D12_QUERY_HEAP_TYPE_OCCLUSION, 1};
            DescriptorHeapRecord rec_dh{{Tag::DescriptorHeap, 0, &obj_dh, &f.context}};
            CommandSignatureRecord rec_cs{{Tag::CommandSignature, 0, &obj_cs, &f.context}};
            ResourceRecord rec_res{{Tag::Resource, 0, &obj_res, &f.context}};
            rec_res.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rec_res.kind = ResourceKind::Placed;
            f.context.live.fetch_add(6);

            D3D12DDI_HDESCRIPTORHEAP dh_arr[1] = {D3D12DDI_HDESCRIPTORHEAP{&rec_dh}};
            D3D12DDIARG_BUFFER_PLACEMENT arg_buf{};
            arg_buf.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&rec_res};
            g_list.pfnSetGraphicsRootSignature(wl.h, D3D12DDI_HROOTSIGNATURE{&rec_rs});
            g_list.pfnSetPipelineState(wl.h, D3D12DDI_HPIPELINESTATE{&rec_pso});
            g_list.pfnBeginQuery(wl.h, D3D12DDI_HQUERYHEAP{&rec_qh}, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
            g_list.pfnSetDescriptorHeaps(wl.h, 1, dh_arr);
            g_list.pfnExecuteIndirect(wl.h, D3D12DDI_HCOMMANDSIGNATURE{&rec_cs}, 1, arg_buf,
                                      D3D12DDIARG_BUFFER_PLACEMENT{});
            g_list.pfnResourceCopy(wl.h, D3D12DDI_HRESOURCE{&rec_res}, D3D12DDI_HRESOURCE{&rec_res});
            const uint64_t waits_before = f.waits(Drain::Destroy);

            g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{&rec_rs});
            g_core.pfnDestroyPipelineState(f.hdevice, D3D12DDI_HPIPELINESTATE{&rec_pso});
            g_core.pfnDestroyQueryHeap(f.hdevice, D3D12DDI_HQUERYHEAP{&rec_qh});
            g_core.pfnDestroyDescriptorHeap(f.hdevice, D3D12DDI_HDESCRIPTORHEAP{&rec_dh});
            g_core.pfnDestroyCommandSignature(f.hdevice, D3D12DDI_HCOMMANDSIGNATURE{&rec_cs});
            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{}, D3D12DDI_HRESOURCE{&rec_res});

            const bool all_still_alive = obj_rs.refs.load() == 1 && obj_pso.refs.load() == 1 &&
                                         obj_qh.refs.load() == 1 && obj_dh.refs.load() == 1 &&
                                         obj_cs.refs.load() == 1 && obj_res.refs.load() == 1;
            check(f.waits(Drain::Destroy) == waits_before && all_still_alive &&
                      f.replay()->deferred_count.load() == 6,
                  "Wave 6B defer: 6 destroys returned non-blocking with refs alive (waits=%llu deferred=%u)",
                  ull(f.waits(Drain::Destroy) - waits_before), f.replay()->deferred_count.load());

            SetEvent(gate);
            g_list.pfnCloseCommandList(wl.h);
            // Wait for ring 0's worker to pass published WITHOUT calling replay_drain_list so present_frame() is
            // independently verified as the reap site.
            Replay* rp = f.replay();
            const uint32_t rc = rp->count.load(std::memory_order_acquire);
            for (uint32_t iter = 0; iter < 5000; ++iter) {
                bool caught_up = true;
                for (uint32_t i = 0; i < rc; ++i)
                    if (rp->rings[i]->done.load(std::memory_order_acquire) <
                        rp->rings[i]->published.load(std::memory_order_acquire))
                        caught_up = false;
                if (caught_up) break;
                Sleep(1);
            }
            const bool alive_before_present = obj_rs.refs.load() == 1 && obj_pso.refs.load() == 1 &&
                                              obj_qh.refs.load() == 1 && obj_dh.refs.load() == 1 &&
                                              obj_cs.refs.load() == 1 && obj_res.refs.load() == 1;
            present_frame(&f.context);
            const bool all_released = obj_rs.refs.load() == 0 && obj_pso.refs.load() == 0 &&
                                      obj_qh.refs.load() == 0 && obj_dh.refs.load() == 0 &&
                                      obj_cs.refs.load() == 0 && obj_res.refs.load() == 0;
            check(alive_before_present && all_released && wl.engine.stale == 0 &&
                      f.replay()->deferred_count.load() == 0,
                  "Wave 6B reap: worker replayed 6 referenced objects with 0 stale refs and present_frame reaped all "
                  "(before=%d released=%d stale=%llu left=%u)",
                  int(alive_before_present), int(all_released), ull(wl.engine.stale),
                  f.replay()->deferred_count.load());
        }

        // Wave 6B (b): committed Resource+Heap shared Backing (refs==2) release order (res -> heap -> free_memory)
        // and cancel_initialization b->retained defer ordering.
        {
            struct OrderLog {
                std::vector<int> events; // 1=res, 2=heap, 3=bheap, 4=free_memory
                std::atomic<uint32_t> freed{0};
            } olog;
            auto record_order = [](int code, void* ctx) {
                static_cast<OrderLog*>(ctx)->events.push_back(code);
            };
            static OrderLog* s_olog = nullptr;
            s_olog = &olog;
            const auto saved_free = f.context.hooks.free_memory;
            f.context.hooks.free_memory = [](void*, const ImportedMemory*) noexcept -> HRESULT {
                if (s_olog) {
                    s_olog->events.push_back(4);
                    s_olog->freed.fetch_add(1);
                }
                return S_OK;
            };

            ListBox& bl = f.list();
            ResetEvent(gate);
            bl.engine.caller = self;
            bl.engine.gate = gate;
            f.reset(bl);
            Thing o_res, o_heap, o_bheap;
            o_res.id = 8021; o_res.on_zero = record_order; o_res.order_code = 1; o_res.order_ctx = &olog;
            o_heap.id = 8022; o_heap.on_zero = record_order; o_heap.order_code = 2; o_heap.order_ctx = &olog;
            o_bheap.id = 8023; o_bheap.on_zero = record_order; o_bheap.order_code = 3; o_bheap.order_ctx = &olog;
            auto* b = new Backing{};
            b->device = &f.context;
            b->heap = reinterpret_cast<ID3D12Heap*>(&o_bheap);
            b->imported = true;
            b->memory.size = sizeof(ImportedMemory);
            b->memory.memory = (VkDeviceMemory)(uintptr_t)1;
            b->memory.byte_size = 65536;
            b->memory.allocation = 1;
            b->memory.gpu_va = 0x100000;
            b->release_node = new PendingRelease{};
            b->refs.store(2);
            ResourceRecord rec_cr{{Tag::Resource, 0, &o_res, &f.context}};
            rec_cr.backing = b;
            rec_cr.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rec_cr.kind = ResourceKind::Committed;
            HeapRecord rec_ch{{Tag::Heap, 0, &o_heap, &f.context}, b};
            f.context.live.fetch_add(2);

            g_list.pfnResourceCopy(bl.h, D3D12DDI_HRESOURCE{&rec_cr}, D3D12DDI_HRESOURCE{&rec_cr});
            const uint64_t waits_before = f.waits(Drain::Destroy);
            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&rec_ch}, D3D12DDI_HRESOURCE{&rec_cr});
            const bool deferred_ok = f.waits(Drain::Destroy) == waits_before && o_res.refs.load() == 1 &&
                                     o_heap.refs.load() == 1 && o_bheap.refs.load() == 1 && olog.freed.load() == 0;
            SetEvent(gate);
            f.close(bl);
            replay_drain_list(f.replay(), &bl.record, Drain::Ecl);
            const bool order_ok = olog.events.size() == 4 && olog.events[0] == 1 && olog.events[1] == 2 &&
                                  olog.events[2] == 3 && olog.events[3] == 4;
            check(deferred_ok && order_ok && olog.freed.load() == 1 && bl.engine.stale == 0,
                  "Wave 6B backing order: committed Resource+Heap deferred cleanly and released res->heap->bheap->free "
                  "(def=%d order=%d freed=%u stale=%llu)",
                  int(deferred_ok), int(order_ok), olog.freed.load(), ull(bl.engine.stale));

            // Sub-case: cancel_initialization retains r->h.engine in b->retained until backing retires.
            olog.events.clear();
            olog.freed.store(0);
            ResetEvent(gate);
            f.reset(bl);
            Thing r_ret, r_bheap;
            r_ret.id = 8024; r_ret.on_zero = record_order; r_ret.order_code = 1; r_ret.order_ctx = &olog;
            r_bheap.id = 8025; r_bheap.on_zero = record_order; r_bheap.order_code = 3; r_bheap.order_ctx = &olog;
            auto* b2 = new Backing{};
            b2->device = &f.context;
            b2->heap = reinterpret_cast<ID3D12Heap*>(&r_bheap);
            b2->imported = true;
            b2->memory.size = sizeof(ImportedMemory);
            b2->memory.memory = (VkDeviceMemory)(uintptr_t)2;
            b2->memory.byte_size = 65536;
            b2->memory.allocation = 2;
            b2->memory.gpu_va = 0x200000;
            b2->release_node = new PendingRelease{};
            b2->refs.store(2);
            ResourceRecord rec_init{{Tag::Resource, 0, &r_ret, &f.context}};
            rec_init.backing = b2;
            rec_init.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rec_init.kind = ResourceKind::Committed;
            rec_init.init_state = kInitRecorded;
            HeapRecord rec_inith{{Tag::Heap, 0, nullptr, &f.context}, b2};
            f.context.live.fetch_add(2);
            g_list.pfnResourceCopy(bl.h, D3D12DDI_HRESOURCE{&rec_init}, D3D12DDI_HRESOURCE{&rec_init});
            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&rec_inith}, D3D12DDI_HRESOURCE{&rec_init});
            const bool ret_alive = b2->retained == &r_ret && r_ret.refs.load() == 1 && olog.freed.load() == 0;
            SetEvent(gate);
            f.close(bl);
            replay_drain_list(f.replay(), &bl.record, Drain::Ecl);
            const bool ret_order = olog.events.size() == 3 && olog.events[0] == 1 && olog.events[1] == 3 &&
                                   olog.events[2] == 4;
            check(ret_alive && ret_order && olog.freed.load() == 1 && bl.engine.stale == 0,
                  "Wave 6B cancel_initialization: b->retained kept alive behind watermark and released before b->heap/free "
                  "(alive=%d order=%d freed=%u stale=%llu)",
                  int(ret_alive), int(ret_order), olog.freed.load(), ull(bl.engine.stale));

            f.context.hooks.free_memory = saved_free;
            s_olog = nullptr;
        }

        // Wave 6B (c): synchronous Drain::Destroy preserved for linear, adopted (resource & heap-only), and present_copy.
        {
            ListBox& al = f.list();
            al.engine.caller = self;
            al.engine.gate = gate;
            // 1. linear backing
            {
                ResetEvent(gate);
                f.reset(al);
                Thing obj_lin;
                obj_lin.id = 8010;
                auto* b = new Backing{};
                b->device = &f.context;
                b->release_node = new PendingRelease{};
                b->linear = true;
                b->refs.store(1);
                ResourceRecord rec_lin{{Tag::Resource, 0, &obj_lin, &f.context}};
                rec_lin.backing = b;
                rec_lin.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                rec_lin.kind = ResourceKind::Placed;
                f.context.live.fetch_add(1);
                g_list.pfnResourceCopy(al.h, D3D12DDI_HRESOURCE{&rec_lin}, D3D12DDI_HRESOURCE{&rec_lin});
                const uint64_t waits_before = f.waits(Drain::Destroy);
                const bool parked = held(f.replay(), gate, [&] {
                    g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{}, D3D12DDI_HRESOURCE{&rec_lin});
                });
                check(parked && f.waits(Drain::Destroy) > waits_before && obj_lin.refs.load() == 0 &&
                          al.engine.stale == 0,
                      "Wave 6B sync guard (linear): Drain::Destroy preserved (parked=%d waits=%llu refs=%u stale=%llu)",
                      int(parked), ull(f.waits(Drain::Destroy) - waits_before), obj_lin.refs.load(),
                      ull(al.engine.stale));
                f.close(al);
            }
            // 2. adopted resource backing
            {
                ResetEvent(gate);
                f.reset(al);
                Thing obj_ad;
                obj_ad.id = 8011;
                auto* b = new Backing{};
                b->device = &f.context;
                b->release_node = new PendingRelease{};
                b->adopted = true;
                b->refs.store(1);
                ResourceRecord rec_ad{{Tag::Resource, 0, &obj_ad, &f.context}};
                rec_ad.backing = b;
                rec_ad.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                rec_ad.kind = ResourceKind::Placed;
                f.context.live.fetch_add(1);
                g_list.pfnResourceCopy(al.h, D3D12DDI_HRESOURCE{&rec_ad}, D3D12DDI_HRESOURCE{&rec_ad});
                const uint64_t waits_before = f.waits(Drain::Destroy);
                const bool parked = held(f.replay(), gate, [&] {
                    g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{}, D3D12DDI_HRESOURCE{&rec_ad});
                });
                check(parked && f.waits(Drain::Destroy) > waits_before && obj_ad.refs.load() == 0 &&
                          al.engine.stale == 0,
                      "Wave 6B sync guard (adopted res): Drain::Destroy preserved (parked=%d waits=%llu refs=%u stale=%llu)",
                      int(parked), ull(f.waits(Drain::Destroy) - waits_before), obj_ad.refs.load(),
                      ull(al.engine.stale));
                f.close(al);
            }
            // 3. adopted heap-only backing
            {
                ResetEvent(gate);
                f.reset(al);
                Thing obj_ah;
                obj_ah.id = 8012;
                auto* b = new Backing{};
                b->device = &f.context;
                b->release_node = new PendingRelease{};
                b->adopted = true;
                b->refs.store(1);
                HeapRecord rec_ah{{Tag::Heap, 0, &obj_ah, &f.context}, b};
                f.context.live.fetch_add(1);
                f.draws(al, 1, 1);
                const uint64_t waits_before = f.waits(Drain::Destroy);
                const bool parked = held(f.replay(), gate, [&] {
                    g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&rec_ah}, D3D12DDI_HRESOURCE{});
                });
                check(parked && f.waits(Drain::Destroy) > waits_before && obj_ah.refs.load() == 0 &&
                          al.engine.stale == 0,
                      "Wave 6B sync guard (adopted heap): Drain::Destroy preserved (parked=%d waits=%llu refs=%u stale=%llu)",
                      int(parked), ull(f.waits(Drain::Destroy) - waits_before), obj_ah.refs.load(),
                      ull(al.engine.stale));
                f.close(al);
            }
            // 4. present_copy != nullptr
            {
                ResetEvent(gate);
                f.reset(al);
                Thing obj_pc, obj_pc_img;
                obj_pc.id = 8013; obj_pc_img.id = 8014;
                auto* pcs = new PresentCopySurface{};
                pcs->engine = reinterpret_cast<ID3D12Resource*>(&obj_pc_img);
                ResourceRecord rec_pc{{Tag::Resource, 0, &obj_pc, &f.context}};
                rec_pc.present_copy = pcs;
                rec_pc.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                rec_pc.kind = ResourceKind::Placed;
                f.context.live.fetch_add(1);
                g_list.pfnResourceCopy(al.h, D3D12DDI_HRESOURCE{&rec_pc}, D3D12DDI_HRESOURCE{&rec_pc});
                const uint64_t waits_before = f.waits(Drain::Destroy);
                const bool parked = held(f.replay(), gate, [&] {
                    g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{}, D3D12DDI_HRESOURCE{&rec_pc});
                });
                check(parked && f.waits(Drain::Destroy) > waits_before && obj_pc.refs.load() == 0 &&
                          obj_pc_img.refs.load() == 0 && al.engine.stale == 0,
                      "Wave 6B sync guard (present_copy): Drain::Destroy preserved (parked=%d waits=%llu refs=%u/%u stale=%llu)",
                      int(parked), ull(f.waits(Drain::Destroy) - waits_before), obj_pc.refs.load(),
                      obj_pc_img.refs.load(), ull(al.engine.stale));
                f.close(al);
            }
        }

        // Wave 6B (d): PsoJob deferred release (Done deferred vs Queued non-Done immediate cancel) + pso_off flush
        // while replay is still active.
        {
            struct PsoHookState {
                HANDLE entered = nullptr;
                HANDLE gate = nullptr;
            } pstate{CreateEventW(nullptr, TRUE, FALSE, nullptr), CreateEventW(nullptr, TRUE, FALSE, nullptr)};
            PsoPolicy pso_on_pol{};
            pso_on_pol.size = sizeof(PsoPolicy);
            pso_on_pol.enabled = 1;
            pso_on_pol.workers = 1;
            pso_on_pol.shell = &pstate;
            pso_on_pol.run = [](void* s, PsoBody body, void* arg) {
                auto* st = static_cast<PsoHookState*>(s);
                SetEvent(st->entered);
                WaitForSingleObject(st->gate, 5000);
                body(arg);
            };
            pso_on_pol.drained = [](void*) {};
            check(set_pso_policy(&f.context, &pso_on_pol) == S_OK, "Wave 6B pso: policy on");

            // Hold the single PSO pool worker inside a blocker job so a second submitted job stays Queued (non-Done).
            PsoPlan blk_plan{};
            blk_plan.compute = true;
            PsoJob* blk_job = pso_submit(&f.context, std::move(blk_plan));
            const bool worker_held = blk_job && WaitForSingleObject(pstate.entered, 5000) == WAIT_OBJECT_0;

            Thing obj_done_pso, obj_cancel_root;
            obj_done_pso.id = 8031; obj_cancel_root.id = 8032;
            PsoPlan cancel_plan{};
            cancel_plan.compute = true;
            cancel_plan.root = reinterpret_cast<ID3D12RootSignature*>(&obj_cancel_root);
            PsoJob* cancel_job = pso_submit(&f.context, std::move(cancel_plan)); // AddRefs obj_cancel_root -> refs == 2
            PipelineRecord rec_cancel{{Tag::PipelineState, 0, nullptr, &f.context}, {}, false, cancel_job};
            PipelineRecord rec_blk{{Tag::PipelineState, 0, nullptr, &f.context}, {}, false, blk_job};

            ListBox& pl = f.list();
            ResetEvent(gate);
            pl.engine.caller = self;
            pl.engine.gate = gate;
            f.reset(pl);

            auto* done_job = new PsoJob{};
            done_job->context = &f.context;
            done_job->id = 9999;
            done_job->state.store(static_cast<uint32_t>(PsoState::Done), std::memory_order_release);
            done_job->pso = reinterpret_cast<ID3D12PipelineState*>(&obj_done_pso);
            PipelineRecord rec_done{{Tag::PipelineState, 0, nullptr, &f.context}, {}, false, done_job};
            f.context.live.fetch_add(3);

            g_list.pfnSetPipelineState(pl.h, D3D12DDI_HPIPELINESTATE{&rec_done});
            const uint64_t waits_before = f.waits(Drain::Destroy);

            // 1. Non-Done (Queued) job cancels immediately via pso_destroy without deferring or stalling replay.
            g_core.pfnDestroyPipelineState(f.hdevice, D3D12DDI_HPIPELINESTATE{&rec_cancel});
            const bool non_done_cancelled = worker_held && cancel_job && f.waits(Drain::Destroy) == waits_before &&
                                            obj_cancel_root.refs.load() == 1 &&
                                            f.replay()->deferred_pso_count.load() == 0 &&
                                            f.context.pso->aborted.load() == 1;

            // 2. Done job defers behind replay watermark without stalling on Drain::Destroy.
            g_core.pfnDestroyPipelineState(f.hdevice, D3D12DDI_HPIPELINESTATE{&rec_done});
            const bool done_deferred = f.waits(Drain::Destroy) == waits_before && obj_done_pso.refs.load() == 1 &&
                                       f.replay()->deferred_pso_count.load() == 1;

            // Release the PSO worker so the blocker job completes, then destroy it too.
            SetEvent(pstate.gate);
            g_core.pfnDestroyPipelineState(f.hdevice, D3D12DDI_HPIPELINESTATE{&rec_blk});

            // 3. Turn PSO policy off WHILE replay is still active: pso_off must flush deferred PSO jobs via
            //    replay_flush_deferred_pso before tearing down PsoAsync.
            PsoPolicy pso_off_pol{};
            pso_off_pol.size = sizeof(PsoPolicy);
            pso_off_pol.enabled = 0;
            const bool off_parked = held(f.replay(), gate, [&] {
                check(set_pso_policy(&f.context, &pso_off_pol) == S_OK, "Wave 6B pso: policy off while replay on");
            });
            check(non_done_cancelled && done_deferred && off_parked && obj_done_pso.refs.load() == 0 &&
                      f.replay()->deferred_pso_count.load() == 0 && f.context.pso == nullptr && pl.engine.stale == 0,
                  "Wave 6B pso cancel+defer+pso_off flush: cancel=%d defer=%d parked=%d done_refs=%u left=%u stale=%llu",
                  int(non_done_cancelled), int(done_deferred), int(off_parked), obj_done_pso.refs.load(),
                  f.replay()->deferred_pso_count.load(), ull(pl.engine.stale));
            CloseHandle(pstate.entered);
            CloseHandle(pstate.gate);
            f.close(pl);
        }

        // Wave 6B (e): destroy_device_context flushes deferred replay backings before process_retired() and live
        // count check (Blocker #1 regression: two_phase==1 retires cleanly -> S_OK; retirement_lost==true -> S_FALSE).
        {
            auto run_ddc_case = [&](bool two_phase, bool ret_lost) {
                auto* dc = new DeviceContext{};
                Shell sh{};
                FakeDevice fdev{};
                std::atomic<uint32_t> freed{0};
                static std::atomic<uint32_t>* s_freed = nullptr;
                s_freed = &freed;
                dc->hooks = {sizeof(ShellHooks), &sh, device_error, list_error, device_lost, bind_table, nullptr,
                             [](void*, const ImportedMemory*) noexcept -> HRESULT {
                                 if (s_freed) s_freed->fetch_add(1);
                                 return S_OK;
                             }};
                dc->device = &fdev;
                for (UINT& n : dc->increments) n = kDescriptor;
                dc->retirement_lost = ret_lost;
                const D3D12DDI_HDEVICE hd{dc};
                if (two_phase) {
                    const ReleasePolicy rp_rel{sizeof(ReleasePolicy), 1};
                    set_release_policy(dc, &rp_rel);
                }
                const ReplayPolicy rp_on{sizeof(ReplayPolicy), 1, 2, 256u << 10, &sh,
                                         [](void*, ReplayBody b, void* r) { b(r); },
                                         [](void*) {}, nullptr};
                set_replay_policy(dc, &rp_on);

                PoolBox pb{};
                const D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args{D3D12DDI_COMMAND_POOL_FLAG_NONE};
                const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 rec_args{D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                                                                        D3D12DDI_COMMAND_RECORDER_FLAG_NONE};
                g_core.pfnCreateCommandPool(hd, &pool_args, {&pb.pool});
                g_core.pfnCreateCommandRecorder(hd, &rec_args, {&pb.recorder});
                g_core.pfnCommandRecorderSetCommandPoolAsTarget(hd, {&pb.recorder}, {&pb.pool});
                // Exclude test-harness pool from live count (CreateCommandPool adds 1; CreateCommandRecorder adds 0)
                // so dc->live reaches 0 before destroy_device_context.
                dc->live.fetch_sub(1);
                ListBox lb(dc, D3D12_COMMAND_LIST_TYPE_DIRECT, 1);
                lb.engine.caller = self;
                const HANDLE dg = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                lb.engine.gate = dg;
                D3D12DDIARG_RESETCOMMANDLIST_0040 rargs{};
                rargs.hDrvCommandRecorder.pDrvPrivate = &pb.recorder;
                g_list.pfnResetCommandList(lb.h, &rargs);

                Thing o_r, o_bh;
                o_r.id = 8041; o_bh.id = 8042;
                auto* b = new Backing{};
                b->device = dc;
                b->heap = reinterpret_cast<ID3D12Heap*>(&o_bh);
                b->imported = true;
                b->memory.size = sizeof(ImportedMemory);
                b->memory.memory = (VkDeviceMemory)(uintptr_t)10;
                b->memory.byte_size = 65536;
                b->memory.allocation = 10;
                b->memory.gpu_va = 0x300000;
                b->release_node = new PendingRelease{};
                b->refs.store(1);
                ResourceRecord rr{{Tag::Resource, 0, &o_r, dc}};
                rr.backing = b;
                rr.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                rr.kind = ResourceKind::Placed;
                dc->live.fetch_add(1);
                g_list.pfnResourceCopy(lb.h, D3D12DDI_HRESOURCE{&rr}, D3D12DDI_HRESOURCE{&rr});
                g_core.pfnDestroyHeapAndResource(hd, D3D12DDI_HHEAP{}, D3D12DDI_HRESOURCE{&rr});
                // Now dc->live == 0 && dc->pending == 0 while Backing sits in dc->replay->deferred_head!
                const bool pre_cond = dc->live.load() == 0 && dc->pending.load() == 0 &&
                                      dc->replay->deferred_count.load() == 1;
                g_list.pfnCloseCommandList(lb.h);
                HRESULT ddc_hr = E_FAIL;
                uint32_t live_out = 99;
                const bool parked = held(dc->replay, dg, [&] {
                    ddc_hr = destroy_device_context(dc, &live_out);
                });
                if (!ret_lost) {
                    check(pre_cond && parked && ddc_hr == S_OK && live_out == 0 && freed.load() == 1 &&
                              o_r.refs.load() == 0 && o_bh.refs.load() == 0 && lb.engine.stale == 0,
                          "Wave 6B destroy_device_context (two_phase): flushed & retired cleanly (pre=%d parked=%d "
                          "hr=%08lx live=%u freed=%u stale=%llu)",
                          int(pre_cond), int(parked), static_cast<unsigned long>(ddc_hr), live_out, freed.load(),
                          ull(lb.engine.stale));
                } else {
                    check(pre_cond && parked && ddc_hr == S_FALSE && live_out == 1 && freed.load() == 0 &&
                              o_r.refs.load() == 0 && o_bh.refs.load() == 1 && lb.engine.stale == 0,
                          "Wave 6B destroy_device_context (retirement_lost): flushed & reported S_FALSE live=1 "
                          "(pre=%d parked=%d hr=%08lx live=%u freed=%u stale=%llu)",
                          int(pre_cond), int(parked), static_cast<unsigned long>(ddc_hr), live_out, freed.load(),
                          ull(lb.engine.stale));
                    // Clean up the intentionally retained context after verifying S_FALSE.
                    const ReplayPolicy rp_off{sizeof(ReplayPolicy), 0};
                    set_replay_policy(dc, &rp_off);
                    // Release the stuck PendingRelease node cleanly for test hygiene.
                    AcquireSRWLockExclusive(&dc->lock);
                    PendingRelease* stuck_n = dc->releases.take_retired([](uint32_t) { return uint64_t{0}; });
                    ReleaseSRWLockExclusive(&dc->lock);
                    (void)stuck_n;
                    delete dc;
                }
                for (ID3D12CommandAllocator* a : pb.pool.allocators)
                    if (a) a->Release();
                CloseHandle(dg);
                s_freed = nullptr;
            };
            run_ddc_case(true, false);
            run_ddc_case(false, true);
        }

        // Wave 6B (f): backlog cap (512) falls back cleanly to Drain::Destroy without leaking or UAF.
        {
            ListBox& cl = f.list();
            ResetEvent(gate);
            cl.engine.caller = self;
            cl.engine.gate = gate;
            f.reset(cl);
            constexpr uint32_t kCapTest = 513;
            std::vector<Thing> objs(kCapTest);
            std::vector<RootSignatureRecord> recs(kCapTest);
            for (uint32_t i = 0; i < kCapTest; ++i) {
                objs[i].id = 9000 + i;
                recs[i].h = RecordHeader{Tag::RootSignature, 0, &objs[i], &f.context};
            }
            f.context.live.fetch_add(kCapTest);
            g_list.pfnSetGraphicsRootSignature(cl.h, D3D12DDI_HROOTSIGNATURE{&recs[0]});
            for (uint32_t i = 0; i < kCapTest - 1; ++i)
                g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{&recs[i]});
            const uint64_t fb_before = f.replay()->deferred_fallbacks.load();
            const bool cap_parked = held(f.replay(), gate, [&] {
                g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{&recs[kCapTest - 1]});
            });
            bool cap_all_released = true;
            for (uint32_t i = 0; i < kCapTest; ++i) cap_all_released = cap_all_released && objs[i].refs.load() == 0;
            check(cap_parked && f.replay()->deferred_fallbacks.load() == fb_before + 1 && cap_all_released &&
                      cl.engine.stale == 0 && f.replay()->deferred_count.load() == 0,
                  "Wave 6B backlog cap: 513th destroy fell back cleanly to Drain::Destroy (parked=%d fb=%llu stale=%llu left=%u)",
                  int(cap_parked), ull(f.replay()->deferred_fallbacks.load() - fb_before),
                  ull(cl.engine.stale), f.replay()->deferred_count.load());
            f.close(cl);
        }

        // Wave 7A (g): bounded replay_reap_deferred(rp, 8u) caps per-call reaping, preserves exact
        // deferred_count / deferred_pso_count, and replay_defer_release reaps unbounded when >= 512 matured
        // items sit in the queue so it never triggers a stop-the-world Drain::Destroy fallback unnecessarily.
        {
            ListBox& bl = f.list();
            ResetEvent(gate);
            bl.engine.caller = self;
            bl.engine.gate = gate;
            f.reset(bl);
            constexpr uint32_t kBurst = 20;
            std::vector<Thing> bobjs(kBurst);
            std::vector<RootSignatureRecord> brecs(kBurst);
            for (uint32_t i = 0; i < kBurst; ++i) {
                bobjs[i].id = 9600 + i;
                brecs[i].h = RecordHeader{Tag::RootSignature, 0, &bobjs[i], &f.context};
            }
            f.context.live.fetch_add(kBurst);
            g_list.pfnSetGraphicsRootSignature(bl.h, D3D12DDI_HROOTSIGNATURE{&brecs[0]});
            for (uint32_t i = 0; i < kBurst; ++i) {
                if (i < 4) {
                    auto* pj = new PsoJob{};
                    pj->context = &f.context;
                    pj->id = 9600 + i;
                    pj->state.store(static_cast<uint32_t>(PsoState::Done), std::memory_order_release);
                    pj->pso = reinterpret_cast<ID3D12PipelineState*>(&bobjs[i]);
                    replay_defer_release(&f.context, nullptr, nullptr, nullptr, nullptr, pj);
                    f.context.live.fetch_sub(1);
                } else {
                    g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{&brecs[i]});
                }
            }
            const bool pre_queued = (f.replay()->deferred_count.load() == kBurst &&
                                     f.replay()->deferred_pso_count.load() == 4);
            // Release gate and wait until all rings retire their published watermark without calling drain/reap.
            SetEvent(gate);
            for (int spin = 0; spin < 2000; ++spin) {
                bool all_done = true;
                const uint32_t rn = f.replay()->count.load(std::memory_order_acquire);
                for (uint32_t ri = 0; ri < rn; ++ri) {
                    ReplayRing* r = f.replay()->rings[ri];
                    if (r->done.load(std::memory_order_acquire) < r->published.load(std::memory_order_acquire))
                        all_done = false;
                }
                if (all_done) break;
                Sleep(1);
            }
            replay_reap_deferred(f.replay(), 8u);
            uint32_t released_after_8 = 0;
            for (uint32_t i = 0; i < kBurst; ++i)
                if (bobjs[i].refs.load() == 0) ++released_after_8;
            const uint32_t left_after_8 = f.replay()->deferred_count.load();
            const uint32_t pso_after_8 = f.replay()->deferred_pso_count.load();
            // Deferred list is LIFO: items 19..12 (non-PSO) are reaped first; all 4 PSO jobs (items 0..3) remain.
            const bool bounded_ok = pre_queued && released_after_8 == 8 && left_after_8 == kBurst - 8 &&
                                    pso_after_8 == 4;
            replay_reap_deferred(f.replay(), 0u);
            uint32_t released_all = 0;
            for (uint32_t i = 0; i < kBurst; ++i)
                if (bobjs[i].refs.load() == 0) ++released_all;
            const bool unbounded_ok = released_all == kBurst && f.replay()->deferred_count.load() == 0 &&
                                      f.replay()->deferred_pso_count.load() == 0;
            check(bounded_ok && unbounded_ok,
                  "Wave 7A bounded reap: budget=8 reaped 8/%u (left=%u pso=%u) and budget=0 reaped all %u/%u (left=%u pso=%u)",
                  kBurst, left_after_8, pso_after_8, released_all, kBurst,
                  f.replay()->deferred_count.load(), f.replay()->deferred_pso_count.load());

            // Over-cap matured backlog: when >= 512 matured items sit in the list and a new destroy arrives while
            // another ring call is pending, replay_defer_release reaps unbounded before fallback (0 Drain::Destroy).
            ResetEvent(gate);
            constexpr uint32_t kMatured = 520;
            std::vector<Thing> mobjs(kMatured + 1);
            std::vector<RootSignatureRecord> mrecs(kMatured + 1);
            for (uint32_t i = 0; i < kMatured + 1; ++i) {
                mobjs[i].id = 9700 + i;
                mrecs[i].h = RecordHeader{Tag::RootSignature, 0, &mobjs[i], &f.context};
            }
            f.context.live.fetch_add(kMatured + 1);
            g_list.pfnSetGraphicsRootSignature(bl.h, D3D12DDI_HROOTSIGNATURE{&mrecs[0]});
            // Defer 512 items behind the first watermark, then let that watermark retire while bumping deferred_count
            // to kMatured directly (simulating concurrent DDI threads near cap) before holding a second call.
            for (uint32_t i = 0; i < 512; ++i)
                g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{&mrecs[i]});
            SetEvent(gate);
            for (int spin = 0; spin < 2000; ++spin) {
                bool all_done = true;
                const uint32_t rn = f.replay()->count.load(std::memory_order_acquire);
                for (uint32_t ri = 0; ri < rn; ++ri) {
                    ReplayRing* r = f.replay()->rings[ri];
                    if (r->done.load(std::memory_order_acquire) < r->published.load(std::memory_order_acquire))
                        all_done = false;
                }
                if (all_done) break;
                Sleep(1);
            }
            // Manually append 8 more matured nodes (watermark 0 -> already matured) so count == 520 > 512 + 8.
            for (uint32_t i = 512; i < kMatured; ++i) {
                auto* extra = new ReplayDeferredRelease{};
                extra->objects[0] = &mobjs[i];
                AcquireSRWLockExclusive(&f.replay()->deferred_lock);
                extra->next = f.replay()->deferred_head;
                f.replay()->deferred_head = extra;
                f.replay()->deferred_count.fetch_add(1, std::memory_order_release);
                ReleaseSRWLockExclusive(&f.replay()->deferred_lock);
                f.context.live.fetch_sub(1);
            }
            ResetEvent(gate);
            g_list.pfnSetGraphicsRootSignature(bl.h, D3D12DDI_HROOTSIGNATURE{&mrecs[kMatured]});
            const uint64_t fb_matured_before = f.replay()->deferred_fallbacks.load();
            const uint64_t waits_matured_before = f.waits(Drain::Destroy);
            g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{&mrecs[kMatured]});
            const bool no_fallback = f.replay()->deferred_fallbacks.load() == fb_matured_before &&
                                     f.waits(Drain::Destroy) == waits_matured_before &&
                                     f.replay()->deferred_count.load() == 1 &&
                                     mobjs[kMatured].refs.load() == 1;
            SetEvent(gate);
            f.close(bl);
            replay_drain_all(f.replay(), Drain::Reset);
            bool matured_all_freed = true;
            for (uint32_t i = 0; i < kMatured + 1; ++i)
                matured_all_freed = matured_all_freed && mobjs[i].refs.load() == 0;
            check(no_fallback && matured_all_freed && f.replay()->deferred_count.load() == 0,
                  "Wave 7A over-cap matured reap: cleared 520 matured items with 0 Drain::Destroy fallbacks (no_fb=%d freed=%d left=%u)",
                  int(no_fallback), int(matured_all_freed), f.replay()->deferred_count.load());
        }

        // The same check sees a release that does not wait: the worker is held while the object goes away.
        ListBox& l = f.list();
        ResetEvent(gate);
        l.engine.caller = self;
        l.engine.gate = gate;
        f.reset(l);
        Thing x;
        x.id = 9999;
        RootSignatureRecord rs{};
        rs.h = RecordHeader{Tag::RootSignature, 0, &x, &f.context};
        for (int k = 0; k < 5; ++k) g_list.pfnSetGraphicsRootSignature(l.h, D3D12DDI_HROOTSIGNATURE{&rs});
        x.Release();                                                // a destroy without the drain
        SetEvent(gate);
        f.close(l);
        check(l.engine.stale == 5, "destroys: the check sees a release that does not drain (stale %llu)",
              ull(l.engine.stale));
        check(f.off(), "destroys: policy off");
        CloseHandle(gate);
    }

    // 7. Rings: the cap, an exited thread's ring, teardown with calls pending.
    {
        Fixture f;
        check(f.on(2), "rings: policy on with a cap of 2");
        ListBox& l1 = f.list();
        ListBox& l2 = f.list();
        ListBox& l3 = f.list();
        ListBox& l4 = f.list();
        for (ListBox* l : {&l1, &l2, &l3, &l4}) f.reset(*l);
        std::thread([&] {
            f.draws(l1, 1, 10);
            f.close(l1);
        }).join();                                                  // ring 0's owner has exited
        const HANDLE recorded = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        const HANDLE hold = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        auto holder = [&](const ListBox& l) {
            f.draws(l, 1, 10);
            SetEvent(recorded);
            WaitForSingleObject(hold, INFINITE);
            f.close(l);
        };
        std::thread t2(holder, std::cref(l2));                      // takes ring 0 over
        WaitForSingleObject(recorded, INFINITE);
        std::thread t3(holder, std::cref(l3));                      // creates ring 1
        WaitForSingleObject(recorded, INFINITE);
        std::thread([&] {                                           // both rings owned by live threads: direct
            l4.engine.caller = GetCurrentThreadId();
            f.draws(l4, 1, 10);
            f.close(l4);
        }).join();
        SetEvent(hold);
        t2.join();
        t3.join();
        const Replay* rp = f.replay();
        check(rp->count == 2 && rp->reclaimed == 1 && rp->direct_lookups == 1 && !rp->ring_failures &&
                  l4.engine.caller_calls == 11 && l2.engine.calls == 12 && l3.engine.calls == 12,
              "rings: an exited thread's ring is taken over, a new thread gets the second ring, a third live thread "
              "records directly (rings %u, taken over %llu, direct lookups %llu)",
              rp->count.load(), ull(rp->reclaimed), ull(rp->direct_lookups));

        // Teardown: a thread exits with its calls pending, held at the list's gate until the teardown waits for them.
        ListBox& late = f.list();
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        late.engine.caller = self;
        late.engine.gate = gate;
        f.reset(late);
        std::thread([&] { f.draws(late, 1, 50); }).join();
        const uint64_t before = late.engine.calls.load();
        bool off = false;
        const bool parked = held(f.replay(), gate, [&] { off = f.off(); });
        check(parked && off && !f.context.replay && before == 1 && late.engine.calls == 51 &&
                  !late.engine.gate_timeouts && f.shell.started == 2 && f.shell.ended == 2,
              "teardown: policy off with 50 calls pending runs them, joins both workers and frees the rings");
        f.close(late);                                              // direct now
        check(late.engine.calls == 52 && !late.engine.crossed, "teardown: the list records directly after it");
        CloseHandle(gate);
        CloseHandle(recorded);
        CloseHandle(hold);
    }

    // 8. Cost on the calling thread. The fake list's own cost is in the off figure; with the policy on it runs on
    //    the worker. A 64 MiB ring holds the whole measurement, so the producer never waits for room.
    {
        Fixture f;
        Objects o(&f.context);
        Sources s(o);
        auto pass = [&](const ListBox& l) {                         // 52 calls: a render pass of 16 draws
            g_list.pfnRsSetViewports(l.h, 1, s.d.viewports);
            g_list.pfnRsSetScissorRects(l.h, 1, s.d.rects);
            g_list.pfnOMSetRenderTargets(l.h, 1, s.d.handles, FALSE, &s.d.handles[7]);
            for (UINT k = 0; k < 16; ++k) {
                g_list.pfnSetGraphicsRoot32BitConstants(l.h, 0, 4, s.d.uints, 0);
                g_list.pfnIASetVertexBuffers(l.h, 0, 1, s.d.vertex_views);
                g_list.pfnDrawIndexedInstanced(l.h, 36, 1, 0, 0, 0);
            }
            g_list.pfnResourceBarrier(l.h, 1, s.d.barriers);
        };
        constexpr int kPasses = 4000;
        constexpr uint64_t kCalls = uint64_t{kPasses} * 52;
        constexpr UINT kDraws = 200000;
        double record[2]{}, with_close[2]{}, draws[2]{};
        uint64_t allocations[2]{}, space = 0, slots = 0;
        for (int on = 0; on < 2; ++on) {
            if (on) check(f.on(8, 64u << 20), "cost: policy on with 64 MiB rings");
            ListBox& l = f.list();
            l.engine.quiet = true;
            f.reset(l);
            pass(l);                                    // warm: the ring and the snapshot heaps exist after it
            const uint64_t a0 = g_allocations.load();
            const uint64_t t0 = qpc();
            for (int k = 0; k < kPasses; ++k) pass(l);
            const uint64_t t1 = qpc();
            allocations[on] = g_allocations.load() - a0;
            f.close(l);
            const uint64_t t2 = qpc();
            record[on] = ns_per(t1 - t0, kCalls);
            with_close[on] = ns_per(t2 - t0, kCalls);
            ListBox& d = f.list();
            d.engine.quiet = true;
            f.reset(d);
            const uint64_t t3 = qpc();
            f.draws(d, 0, kDraws);
            const uint64_t t4 = qpc();
            f.close(d);
            draws[on] = ns_per(t4 - t3, kDraws);
            if (on) {
                space = f.waits(Drain::Space);
                slots = f.waits(Drain::Slots);
            }
        }
        std::printf("measure  per call on the recording thread: off %.1f ns; on %.1f ns to record, %.1f ns with "
                    "the Close and the list's drain (%llu calls in render passes); DrawInstanced alone: off %.1f ns, "
                    "on %.1f ns; "
                    "waits for room %llu, for snapshot slots %llu\n",
                    record[0], record[1], with_close[1], ull(kCalls), draws[0], draws[1], ull(space), ull(slots));
        check(!allocations[0] && !allocations[1],
              "cost: no allocation while recording (off %llu, on %llu over %llu calls)", ull(allocations[0]),
              ull(allocations[1]), ull(kCalls));
        measure_replay_bursts(f);
        check(f.off(), "cost: policy off");
    }

    // 8b. The allocation budget of the calls that take an array. Up to the inline size of its arrays a call allocates
    //     nothing, for every count, with the policy off and on. One element more must allocate: that shows that the
    //     counter sees this call, so a zero is not the zero of a call that did not run.
    for (bool deferred : {false, true}) {
        constexpr UINT kLegacy = 64, kEnhanced = 32, kLists = 64;       // resource_barrier, barrier_of, submit
        const char* mode = deferred ? "on" : "off";
        Fixture f;
        if (deferred) check(f.on(8, 64u << 20), "allocation budget: policy on");
        Objects o(&f.context);
        Sources s(o);
        ListBox& l = f.list();
        l.engine.quiet = true;
        f.reset(l);
        // The first call may create a ring or take an interface, so it does not count. The worker's work does.
        const auto spent = [&](auto&& call, UINT count) {
            constexpr int kRepeats = 4;
            call(count);
            drain_list(&l.record, Drain::Teardown);
            const uint64_t before = g_allocations.load(), calls = l.engine.calls.load();
            for (int k = 0; k < kRepeats; ++k) call(count);
            drain_list(&l.record, Drain::Teardown);
            const uint64_t after = g_allocations.load();
            if (l.engine.calls.load() < calls + kRepeats) return UINT64_MAX;    // a refused call is not a cheap call
            return after - before;
        };
        const auto budget = [&](const char* name, UINT limit, auto&& call) {
            UINT count = 1;
            uint64_t seen = 0;
            for (; count <= limit && !seen; ++count) seen = spent(call, count);
            check(!seen, "allocation budget: %s, 1 to %u, policy %s: no allocation (%llu at %u)", name, limit, mode,
                  ull(seen), count - 1);
            const uint64_t over = spent(call, limit + 1);
            check(over && over != UINT64_MAX, "allocation budget: %s, %u, policy %s: the counter sees one more (%llu)",
                  name, limit + 1, mode, ull(over));
        };
        const uint32_t errors = f.shell.list_errors.load();

        static D3D12DDIARG_RESOURCE_BARRIER_0022 legacy[kLegacy + 1];
        const auto legacy_call = [&](UINT n) { g_list.pfnResourceBarrier(l.h, n, legacy); };
        for (UINT k = 0; k <= kLegacy; ++k) legacy[k] = s.d.barriers[k % 2];    // transition, UAV
        budget("ResourceBarrier with transitions and UAV barriers", kLegacy, legacy_call);
        for (UINT k = 0; k <= kLegacy; ++k) legacy[k] = s.d.barriers[k % 3];    // and aliasing, which takes list 7
        budget("ResourceBarrier with aliasing barriers", kLegacy, legacy_call);

        static D3D12DDIARG_BARRIER_0088 enhanced[kEnhanced + 1];
        const auto enhanced_call = [&](UINT n) { g_list.pfnBarrier(l.h, n, enhanced); };
        for (UINT k = 0; k <= kEnhanced; ++k) enhanced[k] = s.d.enhanced[0];
        budget("Barrier with textures in one run", kEnhanced, enhanced_call);
        for (UINT k = 0; k <= kEnhanced; ++k) enhanced[k] = s.d.enhanced[k % 2 ? 3 : 2];
        budget("Barrier with a new run at each element", kEnhanced, enhanced_call);
        check(f.shell.list_errors.load() == errors, "allocation budget: policy %s: no barrier was refused", mode);
        f.close(l);

        FakeQueue queue;
        FakeFence fence;
        EngineQueue q{};
        q.context = &f.context; q.queue = &queue; q.fence = &fence;
        q.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        D3D12DDI_HCOMMANDLIST batch[kLists + 1];
        for (D3D12DDI_HCOMMANDLIST& h : batch) {
            ListBox& closed = f.list();
            closed.engine.quiet = true;
            f.reset(closed);
            f.close(closed);
            h = closed.h;
        }
        HRESULT hr = S_OK;
        const auto submits = [&](UINT count) {
            const uint64_t before = g_allocations.load();
            const HRESULT one = execute_command_lists(&q, count, batch);
            if (FAILED(one)) hr = one;
            return g_allocations.load() - before;
        };
        submits(1);
        uint64_t seen = 0;
        UINT count = 1;
        for (; count <= kLists && !seen; ++count) seen = submits(count);
        const uint32_t submitted = queue.execute_calls;
        check(!seen && hr == S_OK && submitted == kLists + 1,
              "allocation budget: ExecuteCommandLists, 1 to %u lists, policy %s: no allocation (%llu at %u, %u submits)",
              kLists, mode, ull(seen), count - 1, submitted);
        const uint64_t over = submits(kLists + 1);
        check(over && hr == S_OK, "allocation budget: ExecuteCommandLists, %u lists, policy %s: the counter sees one more",
              kLists + 1, mode);
        check(f.off(), "allocation budget: policy %s: workers joined", mode);
    }

    // BD-046. ClearRootArguments mid-list (the API's ClearState): each bound signature keeps its binding and gets
    // every argument set to zero, in parameter order, compute before graphics; a signature unbound by a null set is
    // left alone, and on a just-reset list nothing is bound and nothing happens. The same calls with the replay
    // policy off and on.
    {
        std::string root_lines[2];
        for (int on = 0; on < 2; ++on) {
            Fixture f;
            if (on) check(f.on(), "clear root arguments: policy on");
            D3D12DDI_DESCRIPTOR_RANGE_0013 range{};
            range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
            range.NumDescriptors = 2;
            D3D12DDI_ROOT_PARAMETER_0013 params[5]{};
            params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            params[0].Constants.Num32BitValues = 4;
            params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
            params[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
            params[2].Descriptor.ShaderRegister = 1;
            params[3].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
            params[4].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[4].DescriptorTable.NumDescriptorRanges = 1;
            params[4].DescriptorTable.pDescriptorRanges = &range;
            D3D12DDI_ROOT_SIGNATURE_0013 desc{};
            desc.NumParameters = 5;
            desc.pRootParameters = params;
            D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 args{};
            args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1;
            args.pRootSignature_1_1 = &desc;
            const SIZE_T size = g_core.pfnCalcPrivateRootSignatureSize(f.hdevice, &args);
            std::vector<uint64_t> storage((size + 7) / 8);
            const D3D12DDI_HROOTSIGNATURE rs{storage.data()};
            check(size == sizeof(RootSignatureRecord) + 5 * sizeof(RootParameterShape) &&
                      g_core.pfnCreateRootSignature(f.hdevice, &args, rs) == S_OK,
                  "clear root arguments: a signature of five parameters, one of each type, its shapes sized");
            ListBox& l = f.list();
            f.reset(l);
            g_list.pfnClearRootArguments(l.h);                      // just reset: nothing bound
            const UINT values[4] = {1, 2, 3, 4};
            g_list.pfnSetComputeRootSignature(l.h, rs);
            g_list.pfnSetGraphicsRootSignature(l.h, rs);
            g_list.pfnSetGraphicsRoot32BitConstants(l.h, 0, 4, values, 0);
            g_list.pfnSetGraphicsRootConstantBufferView(l.h, 1, 0x10000);
            g_list.pfnSetComputeRootUnorderedAccessView(l.h, 3, 0x20000);
            g_list.pfnSetComputeRootDescriptorTable(l.h, 4, D3D12DDI_GPU_DESCRIPTOR_HANDLE{0x300});
            g_list.pfnClearRootArguments(l.h);                      // both bound: both cleared
            g_list.pfnSetGraphicsRootSignature(l.h, D3D12DDI_HROOTSIGNATURE{nullptr});
            g_list.pfnClearRootArguments(l.h);                      // graphics unbound: compute only
            f.close(l);
            f.reset(l);
            g_list.pfnClearRootArguments(l.h);                      // the Reset unbound both
            f.close(l);
            for (const std::string& line : lines_of(l.engine.log))
                if (line.find("Root") != std::string::npos) root_lines[on] += line + "\n";
            g_core.pfnDestroyRootSignature(f.hdevice, rs);
            if (on) check(f.off(), "clear root arguments: policy off");
        }
        auto cleared = [](const char* bind) {
            const std::string b = bind;
            return "Set" + b + "Root32BitConstants(0,4,[00000000000000000000000000000000],0,)\n" + "Set" + b +
                   "RootConstantBufferView(1,0,)\n" + "Set" + b + "RootShaderResourceView(2,0,)\n" + "Set" + b +
                   "RootUnorderedAccessView(3,0,)\n" + "Set" + b + "RootDescriptorTable(4,0,)\n";
        };
        const std::string expected = std::string("SetComputeRootSignature(#900,)\nSetGraphicsRootSignature(#900,)\n") +
                                     "SetGraphicsRoot32BitConstants(0,4,[01000000020000000300000004000000],0,)\n" +
                                     "SetGraphicsRootConstantBufferView(1,10000,)\n" +
                                     "SetComputeRootUnorderedAccessView(3,20000,)\n" +
                                     "SetComputeRootDescriptorTable(4,300,)\n" + cleared("Compute") + cleared("Graphics") +
                                     "SetGraphicsRootSignature(0,)\n" + cleared("Compute");
        check(root_lines[0] == expected, "clear root arguments: every argument zeroed in order, signatures kept%s%s",
              root_lines[0] == expected ? "" : "; got\n", root_lines[0] == expected ? "" : root_lines[0].c_str());
        check(root_lines[1] == root_lines[0], "clear root arguments: the same calls with the replay policy on");
    }

    // ClearRootArguments on a root signature above the API's cost: the runtime gives a driver root signatures of up
    // to D3D12DDI_MAX_ROOT_COST DWORDs, so one constants parameter can hold more than D3D12_MAX_ROOT_COST values.
    // Every value is set to zero, not only the first 64.
    {
        constexpr UINT kConstants = D3D12DDI_MAX_ROOT_COST - 28;
        static_assert(kConstants > D3D12_MAX_ROOT_COST, "a constants parameter above the API's cost");
        Fixture f;
        D3D12DDI_ROOT_PARAMETER_0013 param{};
        param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        param.Constants.Num32BitValues = kConstants;
        D3D12DDI_ROOT_SIGNATURE_0013 desc{};
        desc.NumParameters = 1;
        desc.pRootParameters = &param;
        D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 args{};
        args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1;
        args.pRootSignature_1_1 = &desc;
        const SIZE_T size = g_core.pfnCalcPrivateRootSignatureSize(f.hdevice, &args);
        std::vector<uint64_t> storage((size + 7) / 8);
        const D3D12DDI_HROOTSIGNATURE rs{storage.data()};
        check(g_core.pfnCreateRootSignature(f.hdevice, &args, rs) == S_OK,
              "clear root arguments above the API cost: a signature of %u root constants", kConstants);
        ListBox& l = f.list();
        f.reset(l);
        g_list.pfnSetComputeRootSignature(l.h, rs);
        g_list.pfnClearRootArguments(l.h);
        f.close(l);
        std::string root_lines;
        for (const std::string& line : lines_of(l.engine.log))
            if (line.find("Root") != std::string::npos) root_lines += line + "\n";
        g_core.pfnDestroyRootSignature(f.hdevice, rs);
        const std::string expected = "SetComputeRootSignature(#900,)\nSetComputeRoot32BitConstants(0," +
                                     std::to_string(kConstants) + ",[" + std::string(kConstants * 8, '0') +
                                     "],0,)\n";
        check(root_lines == expected, "clear root arguments above the API cost: all %u constants zeroed%s%s", kConstants,
              root_lines == expected ? "" : "; got\n", root_lines == expected ? "" : root_lines.c_str());
    }

    // A root signature that the engine refuses: the slot calls the engine and returns the engine's code, which this
    // case checks. engine-ddi-harness (test-log-lines.cpp) checks the refusal line of the slot through the lines of
    // log_refusal, and native-policy-test checks its text.
    {
        Fixture f;
        D3D12DDI_ROOT_PARAMETER_0013 param{};
        param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        param.Constants.Num32BitValues = D3D12DDI_MAX_ROOT_COST + 1;
        D3D12DDI_ROOT_SIGNATURE_0013 desc{};
        desc.NumParameters = 1;
        desc.pRootParameters = &param;
        D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 args{};
        args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1;
        args.pRootSignature_1_1 = &desc;
        const SIZE_T size = g_core.pfnCalcPrivateRootSignatureSize(f.hdevice, &args);
        std::vector<uint64_t> storage((size + 7) / 8);
        f.device.root_signature_refusal = E_INVALIDARG;
        const HRESULT hr = g_core.pfnCreateRootSignature(f.hdevice, &args, D3D12DDI_HROOTSIGNATURE{storage.data()});
        check(hr == E_INVALIDARG && f.device.root_signature_refusal == S_OK,
              "refused root signature: the engine's code %08lx comes back from the slot", static_cast<unsigned long>(hr));
    }

    // BD-584: single-node root signature NodeMask validation (0, 1, and all-nodes 0xFFFFFFFF / any bit-0 mask succeed;
    // non-zero masks excluding node 0 such as 2 or 0xFFFFFFFE fail with E_INVALIDARG) on RS 1.1, direct RS 1.2, and
    // bridged CORE 0119 (clamping E_INVALIDARG to E_OUTOFMEMORY), including the 64-root-descriptor 128-DWORD
    // reserved-space (0xFFFFFFF0..0xFFFFFFFF) payload of HLK 0e53132e.
    {
        Fixture f;
        const auto live0 = f.context.live.load();
        const auto refs0 = f.device.root_signature.refs.load();
        D3D12DDI_ROOT_PARAMETER_0013 params[64]{};
        for (UINT i = 0; i < 64; ++i) {
            params[i].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
            params[i].Descriptor.ShaderRegister = i < 32 ? i : (i - 32);
            params[i].Descriptor.RegisterSpace = i < 32 ? 0u : (0xFFFFFFF0u + ((i - 32) / 2));
            params[i].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
        }
        // DXBC container (44 B) + RTS0 header (24 B) + 64 param headers (768 B) + 64 root descriptors (768 B) = 1604 B.
        constexpr SIZE_T kExpectedBlobBytes = 1604;
        D3D12DDI_ROOT_SIGNATURE_0013 desc11{64, params, 0, nullptr, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE};
        const UINT valid_masks[] = {0u, 1u, 3u, 0xFFFFFFFFu};
        const UINT invalid_masks[] = {2u, 4u, 0x80000000u, 0xFFFFFFFEu};
        for (UINT mask : valid_masks) {
            const UINT calls0 = f.device.root_signature_calls;
            D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 args{};
            args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1;
            args.pRootSignature_1_1 = &desc11;
            args.NodeMask = mask;
            const SIZE_T size = g_core.pfnCalcPrivateRootSignatureSize(f.hdevice, &args);
            std::vector<uint64_t> storage((size + 7) / 8);
            const D3D12DDI_HROOTSIGNATURE rs{storage.data()};
            const HRESULT hr = g_core.pfnCreateRootSignature(f.hdevice, &args, rs);
            const bool ok = hr == S_OK && f.device.root_signature_calls == calls0 + 1 &&
                            f.device.last_root_node_mask == 0u &&
                            f.device.last_root_blob_bytes == kExpectedBlobBytes &&
                            f.device.last_root_rts0_version == D3D_ROOT_SIGNATURE_VERSION_1_1 &&
                            f.device.last_root_param_count == 64u && f.context.live.load() == live0 + 1;
            if (SUCCEEDED(hr)) g_core.pfnDestroyRootSignature(f.hdevice, rs);
            check(ok && f.context.live.load() == live0,
                  "BD-584 RS 1.1 NodeMask=0x%08x accepted and normalized to nodeMask=0 (hr=%08lx, calls=%u)", mask,
                  static_cast<unsigned long>(hr), f.device.root_signature_calls - calls0);
        }
        for (UINT mask : invalid_masks) {
            const UINT calls0 = f.device.root_signature_calls;
            D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 args{};
            args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1;
            args.pRootSignature_1_1 = &desc11;
            args.NodeMask = mask;
            const SIZE_T size = g_core.pfnCalcPrivateRootSignatureSize(f.hdevice, &args);
            std::vector<uint64_t> storage((size + 7) / 8);
            const HRESULT hr = g_core.pfnCreateRootSignature(f.hdevice, &args, D3D12DDI_HROOTSIGNATURE{storage.data()});
            check(hr == E_INVALIDARG && f.device.root_signature_calls == calls0 && f.context.live.load() == live0,
                  "BD-584 RS 1.1 NodeMask=0x%08x rejected before engine (hr=%08lx, calls=%u)", mask,
                  static_cast<unsigned long>(hr), f.device.root_signature_calls - calls0);
        }
#if defined(D3D12DDI_BUILD_VERSION_0119)
        const native12::ModernCoreEntries modern_entries = modern_core_entries();
        D3D12DDI_ROOT_SIGNATURE_0100 desc12{64, params, 0, nullptr, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE};
        for (UINT mask : valid_masks) {
            const UINT calls0 = f.device.root_signature_calls;
            D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args{};
            args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_2;
            args.pRootSignature_1_2 = &desc12;
            args.NodeMask = mask;
            const SIZE_T size = modern_entries.root_size(f.hdevice, &args);
            std::vector<uint64_t> storage((size + 7) / 8);
            const D3D12DDI_HROOTSIGNATURE rs{storage.data()};
            const HRESULT hr = modern_entries.root_create(f.hdevice, &args, rs);
            const bool ok = hr == S_OK && f.device.root_signature_calls == calls0 + 1 &&
                            f.device.last_root_node_mask == 0u &&
                            f.device.last_root_blob_bytes == kExpectedBlobBytes &&
                            f.device.last_root_rts0_version == D3D_ROOT_SIGNATURE_VERSION_1_2 &&
                            f.device.last_root_param_count == 64u && f.context.live.load() == live0 + 1;
            if (SUCCEEDED(hr)) g_core.pfnDestroyRootSignature(f.hdevice, rs);
            check(ok && f.context.live.load() == live0,
                  "BD-584 RS 1.2 direct NodeMask=0x%08x accepted and normalized to nodeMask=0 (hr=%08lx, calls=%u)",
                  mask, static_cast<unsigned long>(hr), f.device.root_signature_calls - calls0);
        }
        for (UINT mask : invalid_masks) {
            const UINT calls0 = f.device.root_signature_calls;
            D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args{};
            args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_2;
            args.pRootSignature_1_2 = &desc12;
            args.NodeMask = mask;
            const SIZE_T size = modern_entries.root_size(f.hdevice, &args);
            std::vector<uint64_t> storage((size + 7) / 8);
            const HRESULT hr = modern_entries.root_create(f.hdevice, &args, D3D12DDI_HROOTSIGNATURE{storage.data()});
            check(hr == E_INVALIDARG && f.device.root_signature_calls == calls0 && f.context.live.load() == live0,
                  "BD-584 RS 1.2 direct NodeMask=0x%08x rejected before engine (hr=%08lx, calls=%u)", mask,
                  static_cast<unsigned long>(hr), f.device.root_signature_calls - calls0);
        }
        // Production CORE 0119 bridge path (Bridge<Core>::root_create + creation_status clamping).
        {
            static int bridge_errors = 0;
            bridge_errors = 0;
            struct BridgeErr {
                static void APIENTRY on_err(D3D12DDI_HDEVICE, HRESULT) { ++bridge_errors; }
            };
            D3D12DDI_DEVICE_FUNCS_CORE_0119 core119{};
            const bool upgraded = native12::upgrade_core(g_core, &core119, BridgeErr::on_err, modern_entries);
            check(upgraded, "BD-584 CORE 0119 bridge upgraded with modern_core_entries()");
            if (upgraded) {
                const UINT calls0 = f.device.root_signature_calls;
                D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args{};
                args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_2;
                args.pRootSignature_1_2 = &desc12;
                args.NodeMask = 0xFFFFFFFFu;
                const SIZE_T size = core119.pfnCalcPrivateRootSignatureSize(f.hdevice, &args);
                std::vector<uint64_t> storage((size + 7) / 8);
                const D3D12DDI_HROOTSIGNATURE rs{storage.data()};
                const HRESULT hr_ok = core119.pfnCreateRootSignature(f.hdevice, &args, rs);
                const bool ok = hr_ok == S_OK && f.device.root_signature_calls == calls0 + 1 &&
                                f.device.last_root_node_mask == 0u &&
                                f.device.last_root_rts0_version == D3D_ROOT_SIGNATURE_VERSION_1_2 &&
                                f.device.last_root_param_count == 64u && f.context.live.load() == live0 + 1;
                if (SUCCEEDED(hr_ok)) core119.pfnDestroyRootSignature(f.hdevice, rs);
                check(ok && f.context.live.load() == live0 && bridge_errors == 0,
                      "BD-584 CORE 0119 bridge NodeMask=0xFFFFFFFF accepted (hr=%08lx, bridge_errors=%d)",
                      static_cast<unsigned long>(hr_ok), bridge_errors);

                for (UINT bad_mask : {2u, 0xFFFFFFFEu}) {
                    const UINT calls_bad = f.device.root_signature_calls;
                    args.NodeMask = bad_mask;
                    const HRESULT hr_bad =
                        core119.pfnCreateRootSignature(f.hdevice, &args, D3D12DDI_HROOTSIGNATURE{storage.data()});
                    check(hr_bad == E_OUTOFMEMORY && f.device.root_signature_calls == calls_bad &&
                              f.context.live.load() == live0,
                          "BD-584 CORE 0119 bridge NodeMask=0x%08x clamped to E_OUTOFMEMORY before engine (hr=%08lx)",
                          bad_mask, static_cast<unsigned long>(hr_bad));
                }
            }
        }
#endif
        check(!f.shell.device_errors.load() && !f.device.unexpected.load() &&
                  f.device.root_signature.refs.load() == refs0 && f.context.live.load() == live0,
              "BD-584 invariants clean (device_errors=%llu unexpected=%llu refs=%lu live=%u)",
              static_cast<unsigned long long>(f.shell.device_errors.load()),
              static_cast<unsigned long long>(f.device.unexpected.load()),
              static_cast<unsigned long>(f.device.root_signature.refs.load()), f.context.live.load());
    }

    // 9. Diagnostics and priority. A recording thread at ABOVE_NORMAL; the drain after its Close waits while the
    //    worker is held at the list's gate, and the opener keeps it there 30 ms after the drain parks. The engine
    //    Close is the list's last replay entry, so the wait is the fixture's own drain (teardown), not a Close.
    {
        Fixture f;
        check(f.on(8, 4u << 20, true), "diagnostics: policy on with the log hook");
        present_frame(&f.context);                  // the first Present: the mark, no line
        ListBox& l = f.list();
        ListBox& m = f.list();
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        int created = THREAD_PRIORITY_ERROR_RETURN, lifted = THREAD_PRIORITY_ERROR_RETURN;
        int after = THREAD_PRIORITY_ERROR_RETURN;
        bool parked = false;
        std::thread([&] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
            l.engine.caller = GetCurrentThreadId();
            l.engine.gate = gate;
            f.reset(l);
            f.draws(l, 1, 10);
            const HANDLE worker = f.replay()->rings[0]->thread;
            created = GetThreadPriority(worker);
            parked = held(f.replay(), gate, [&] { f.close(l); }, [&] {
                // Priority lift is deferred until a drain stalls past kBoostDelayMilliseconds (1 ms).
                Sleep(30);
                lifted = GetThreadPriority(worker);
            });
            after = GetThreadPriority(worker);
            const int64_t lifts_after_stall = f.early_lifts();
            // 64 ecl drains: the summary at ecl drain 64. Drains below 1 ms must not lift priority. Each engine call takes
            // 0.1 ms, so that each drain is longer than the spin and gets to the place that can lift.
            m.engine.caller = GetCurrentThreadId();
            m.engine.delay_ns = 100000;
            for (int k = 0; k < 64; ++k) {
                f.reset(m);
                f.draws(m, 1, 2);
                g_list.pfnCloseCommandList(m.h);
                drain_list(const_cast<CommandListRecord*>(&m.record), Drain::Ecl);
            }
            m.engine.delay_ns = 0;
            check(f.early_lifts() <= lifts_after_stall, "priority: 64 short ecl drains added no early lift (%lld, %lld)",
                  static_cast<long long>(lifts_after_stall), static_cast<long long>(f.early_lifts()));
        }).join();
        // The second Present, at least 100 ms after the first (the 30 ms hold and the 64 drains took part of it): one
        // frame-stall line with the held drain's wait as a teardown wait and the long wait's entry. A third Present
        // at once is a short frame: no line.
        Sleep(100);
        present_frame(&f.context);
        present_frame(&f.context);
        {
            const std::string stall = f.line("frame stall: n=1 ");
            double stall_ms = 0, last_ms = 0;
            size_t at = stall.find(" ms=");
            if (at != std::string::npos) stall_ms = std::atof(stall.c_str() + at + 4);
            at = stall.find(" last_long_ms=");
            if (at != std::string::npos) last_ms = std::atof(stall.c_str() + at + 14);
            check(!stall.empty() && stall_ms >= 100.0 && stall.find(" long_waits=") != std::string::npos &&
                      stall.find(" long_waits=0 ") == std::string::npos && last_ms >= 25.0 &&
                      stall.find(" last_long_rva=0x0 ") == std::string::npos && stall.find(" teardown=1/") != std::string::npos &&
                      stall.find(" pso_waits=0 ") != std::string::npos && f.line("frame stall: n=2 ").empty() &&
                      f.replay()->frame.frames == 3 && f.replay()->frame.stalls == 1,
                  "frame stall: one line for the long frame (%.1f ms) with the teardown wait, the long wait (%.1f ms) "
                  "and its entry, none for the short frame: %s", stall_ms, last_ms, stall.c_str());
        }
        const Replay* rp = f.replay();
        const ReplayDrainCounter& held_wait = rp->drains[static_cast<size_t>(Drain::Teardown)];
        const uint64_t ms = rp->qpf / 1000;
        check(parked && created == THREAD_PRIORITY_ABOVE_NORMAL && lifted == THREAD_PRIORITY_HIGHEST &&
                  after == THREAD_PRIORITY_ABOVE_NORMAL && rp->boosts >= 1,
              "priority: the worker starts at its owner's level (%d), runs one above it while the drain waits (%d) "
              "and returns after (%d); %llu lifts", created, lifted, after, ull(rp->boosts));
        check(held_wait.over_1ms >= 1 && held_wait.over_10ms >= 1 && held_wait.longest >= 25 * ms &&
                  rp->long_waits >= 1 && rp->rings[0]->stuck_longest >= 10 * ms && rp->rings[0]->stuck_run,
              "diagnostics: the drain's wait counted as 1 and 10 ms or more (%llu, %llu), longest %llu us, %llu long "
              "waits; the held entry seen as the worker's stuck stretch (%llu us)",
              ull(held_wait.over_1ms), ull(held_wait.over_10ms), ull(held_wait.longest * 1000000 / rp->qpf),
              ull(rp->long_waits), ull(rp->rings[0]->stuck_longest * 1000000 / rp->qpf));
        const std::string wait = f.line("replay long-wait: ", {"kind=teardown", " worker_priority=1/2 ", " asleep=0 "});
        double entry_ms = 0;
        const size_t at = wait.find(" stuck_ms=");
        if (at != std::string::npos) entry_ms = std::atof(wait.c_str() + at + 10);
        // The stretch is sampled between the waiter's slices (a timer tick each here): at least one tick of the
        // 30 ms hold.
        check(!wait.empty() && wait.find(" stuck_rva=0x0") == std::string::npos && entry_ms >= 10.0,
              "diagnostics: a long-wait line for the drain names the levels and the held entry (%.1f ms): %s", entry_ms,
              wait.substr(0, 200).c_str());
        check(!f.line("replay at ecl drain 64: ").empty() &&
                  !f.line("replay at ecl drain 64 long drains", {" teardown "}).empty() &&
                  !f.line("replay at ecl drain 64 workers: ", {"base levels 1"}).empty(),
              "diagnostics: the summary at ecl drain 64 through the hook, with the long drain and the worker's level");
        check(f.off() && !f.line("replay teardown drains").empty() && !f.line("replay policy: off").empty() &&
                  !f.line("replay policy: on").empty() && !f.line("replay: ring 0 of 8 for thread ").empty(),
              "diagnostics: policy off; the policy, ring and teardown lines reached the hook");
        CloseHandle(gate);
    }

    // 10. L68 pfnBarrier: the grouping of the flat DDI array, the values the translation produces, the split of
    //     more runs than one engine call takes, and the refusals. Made with the policy off, so every Barrier call
    //     has run by the time the check reads the fake list; the deferred copy of the same calls is section 2.
    {
        Fixture f;
        Objects o(&f.context);
        Sources s(o);
        ListBox& l = f.list();
        const D3D12DDI_HCOMMANDLIST h = l.h;
        f.reset(l);
        Data& d = s.d;
        s.prepare(1);
        g_list.pfnBarrier(h, 6, d.enhanced);
        check(l.engine.barrier_calls == 1 && l.engine.barrier_call_groups[0] == 5 &&
                  l.engine.barrier_types[0] == D3D12_BARRIER_TYPE_TEXTURE && l.engine.barrier_counts[0] == 2 &&
                  l.engine.barrier_types[1] == D3D12_BARRIER_TYPE_GLOBAL && l.engine.barrier_counts[1] == 1 &&
                  l.engine.barrier_types[2] == D3D12_BARRIER_TYPE_BUFFER && l.engine.barrier_counts[2] == 1 &&
                  l.engine.barrier_types[3] == D3D12_BARRIER_TYPE_TEXTURE && l.engine.barrier_counts[3] == 1 &&
                  l.engine.barrier_types[4] == D3D12_BARRIER_TYPE_GLOBAL && l.engine.barrier_counts[4] == 1,
              "L68: six barriers of four types become one Barrier call of five groups, in the order of the DDI "
              "array (%u calls, %u groups)", static_cast<unsigned>(l.engine.barrier_calls.load()),
              l.engine.barrier_call_groups[0]);
        // The last barrier of each type the fake saw: the third texture barrier (the second texture run, so the
        // group that names it points past the first two), the ranged barrier as a global one, and the buffer
        // barrier with the whole-buffer range the DDI cannot express.
        check(l.engine.barrier_layouts[0] == static_cast<unsigned>(D3D12_BARRIER_LAYOUT_COPY_DEST) &&
                  l.engine.barrier_layouts[1] ==
                      static_cast<unsigned>(D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE) &&
                  l.engine.barrier_texture == o.texture.h.engine && !l.engine.barrier_flags,
              "L68: the DDI-only LEGACY_COPY_DEST becomes COPY_DEST, a shared layout passes through, and the "
              "second texture run names the third texture barrier (layouts %u and %u)", l.engine.barrier_layouts[0],
              l.engine.barrier_layouts[1]);
        check(l.engine.barrier_buffer == o.buffer.h.engine && l.engine.barrier_offset == 0 &&
                  l.engine.barrier_size == UINT64_MAX,
              "L68: a buffer barrier names its resource with Offset 0 and Size UINT64_MAX, the only values the "
              "API admits (offset %llu, size %llx)", ull(l.engine.barrier_offset), ull(l.engine.barrier_size));
        // A discarding transition, and the DISCARD flag, on the first texture barrier of a call of its own.
        g_list.pfnBarrier(h, 1, d.enhanced);
        check(l.engine.barrier_calls == 2 && l.engine.barrier_call_groups[1] == 1 &&
                  l.engine.barrier_layouts[0] == static_cast<unsigned>(D3D12_BARRIER_LAYOUT_RENDER_TARGET) &&
                  l.engine.barrier_flags == static_cast<unsigned>(D3D12_TEXTURE_BARRIER_FLAG_DISCARD),
              "L68: one texture barrier is one group, and the DISCARD flag reaches the engine (flags %u)",
              l.engine.barrier_flags);
        // More runs than one engine call carries: 200 barriers of alternating type are 200 groups, split into
        // calls of at most 64 in order (64, 64, 64, 8).
        {
            static D3D12DDIARG_BARRIER_0088 many[200];
            for (size_t k = 0; k < std::size(many); ++k) {
                many[k] = D3D12DDIARG_BARRIER_0088{};
                many[k].Type = (k % 2) ? D3D12DDI_BARRIER_TYPE_BUFFER : D3D12DDI_BARRIER_TYPE_GLOBAL;
                many[k].BufferBarrier.hResource.pDrvPrivate = &o.buffer;
            }
            const uint64_t before = l.engine.barrier_calls.load();
            g_list.pfnBarrier(h, static_cast<UINT32>(std::size(many)), many);
            check(l.engine.barrier_calls == before + 4 && l.engine.barrier_call_groups[2] == 64 &&
                      l.engine.barrier_call_groups[3] == 64 && l.engine.barrier_call_groups[4] == 64 &&
                      l.engine.barrier_call_groups[5] == 8,
                  "L68: 200 runs are split into four Barrier calls of 64, 64, 64 and 8 groups (%llu calls)",
                  ull(l.engine.barrier_calls.load() - before));
        }
        // The refusals. Each is reported and makes no engine call; the type and the layout refusals are the two
        // the slot decides itself, the resource ones the two the reference requires of it.
        const uint64_t quiet = l.engine.calls.load();
        const auto refused = [&](const char* what, auto build) {
            D3D12DDIARG_BARRIER_0088 one{};
            build(one);
            f.shell.list_error = S_OK;
            const uint64_t errors = f.shell.list_errors.load();
            g_list.pfnBarrier(h, 1, &one);
            check(f.shell.list_error == E_INVALIDARG && f.shell.list_errors == errors + 1 &&
                      l.engine.calls.load() == quiet,
                  "L68: %s is refused with E_INVALIDARG and no engine call (%08lx)", what,
                  static_cast<unsigned long>(f.shell.list_error.load()));
        };
        refused("a barrier type the DDI does not define", [](D3D12DDIARG_BARRIER_0088& b) {
            b.Type = static_cast<D3D12DDI_BARRIER_TYPE>(7);
        });
        refused("a texture barrier with no resource", [](D3D12DDIARG_BARRIER_0088& b) {
            b.Type = D3D12DDI_BARRIER_TYPE_TEXTURE;
            b.TextureBarrier.LayoutBefore = D3D12DDI_BARRIER_LAYOUT_COMMON;
            b.TextureBarrier.LayoutAfter = D3D12DDI_BARRIER_LAYOUT_COMMON;
        });
        refused("a texture barrier with a layout the DDI does not define", [&](D3D12DDIARG_BARRIER_0088& b) {
            b.Type = D3D12DDI_BARRIER_TYPE_TEXTURE;
            b.TextureBarrier.LayoutBefore = D3D12DDI_BARRIER_LAYOUT_COMMON;
            b.TextureBarrier.LayoutAfter = static_cast<D3D12DDI_BARRIER_LAYOUT>(0x80000010u);
            b.TextureBarrier.hResource.pDrvPrivate = &o.texture;
        });
        refused("a buffer barrier with no resource", [](D3D12DDIARG_BARRIER_0088& b) {
            b.Type = D3D12DDI_BARRIER_TYPE_BUFFER;
        });
        {
            const uint64_t errors = f.shell.list_errors.load();
            f.shell.list_error = S_OK;
            g_list.pfnBarrier(h, 3, nullptr);
            check(f.shell.list_error == E_INVALIDARG && f.shell.list_errors == errors + 1 &&
                      l.engine.calls.load() == quiet,
                  "L68: a count without an array is refused with E_INVALIDARG and no engine call");
        }
        {
            const uint64_t errors = f.shell.list_errors.load();
            g_list.pfnBarrier(h, 0, nullptr);
            g_list.pfnBarrier(h, 0, d.enhanced);
            check(f.shell.list_errors == errors && l.engine.calls.load() == quiet,
                  "L68: no barriers at all is no engine call and no refusal");
        }
        // 0094. The same six barriers in the 0094 layout are the same five groups, in the same order.
        {
            s.prepare(1);
            const uint64_t before = l.engine.barrier_calls.load();
            const uint64_t errors = f.shell.list_errors.load();
            g_barrier94(h, 6, d.enhanced94);
            check(l.engine.barrier_calls == before + 1 && f.shell.list_errors == errors &&
                      l.engine.barrier_types[0] == D3D12_BARRIER_TYPE_TEXTURE && l.engine.barrier_counts[0] == 2 &&
                      l.engine.barrier_types[1] == D3D12_BARRIER_TYPE_GLOBAL && l.engine.barrier_counts[1] == 1 &&
                      l.engine.barrier_types[2] == D3D12_BARRIER_TYPE_BUFFER && l.engine.barrier_counts[2] == 1 &&
                      l.engine.barrier_types[3] == D3D12_BARRIER_TYPE_TEXTURE && l.engine.barrier_counts[3] == 1 &&
                      l.engine.barrier_types[4] == D3D12_BARRIER_TYPE_GLOBAL && l.engine.barrier_counts[4] == 1 &&
                      l.engine.barrier_layouts[0] == static_cast<unsigned>(D3D12_BARRIER_LAYOUT_COPY_DEST) &&
                      l.engine.barrier_texture == o.texture.h.engine && l.engine.barrier_buffer == o.buffer.h.engine,
                  "L68 at 0094: six barriers of four types become one Barrier call of five groups, as at 0088");
        }
        // A 0094 ranged barrier, whatever its flag and resource, is one global barrier SYNC_ALL to SYNC_ALL,
        // ACCESS_COMMON to ACCESS_COMMON.
        {
            const D3D12DDI_RANGED_BARRIER_FLAGS_0094 flags[] = {
                D3D12DDI_RANGED_BARRIER_FLAG_NONE_0094, D3D12DDI_RANGED_BARRIER_FLAG_ATOMIC_COPY_0094,
                D3D12DDI_RANGED_BARRIER_FLAG_ACQUIRE_0094, D3D12DDI_RANGED_BARRIER_FLAG_RELEASE_0094};
            void* resources[] = {nullptr, &o.buffer2};
            bool all = true;
            for (const auto flag : flags)
                for (void* resource : resources) {
                    D3D12DDIARG_BARRIER_0094 one;
                    std::memset(&one, 0x5A, sizeof(one));
                    one.Type = D3D12DDI_BARRIER_TYPE_RANGED;
                    one.RangedBarrier.Flags = flag;
                    one.RangedBarrier.hResource.pDrvPrivate = resource;
                    std::memset(l.engine.barrier_global, 0xCC, sizeof(l.engine.barrier_global));
                    const uint64_t before = l.engine.barrier_calls.load();
                    const uint64_t errors = f.shell.list_errors.load();
                    g_barrier94(h, 1, &one);
                    all = all && l.engine.barrier_calls == before + 1 && f.shell.list_errors == errors &&
                          l.engine.barrier_types[0] == D3D12_BARRIER_TYPE_GLOBAL &&
                          l.engine.barrier_counts[0] == 1 &&
                          l.engine.barrier_global[0] == static_cast<unsigned>(D3D12_BARRIER_SYNC_ALL) &&
                          l.engine.barrier_global[1] == static_cast<unsigned>(D3D12_BARRIER_SYNC_ALL) &&
                          l.engine.barrier_global[2] == static_cast<unsigned>(D3D12_BARRIER_ACCESS_COMMON) &&
                          l.engine.barrier_global[3] == static_cast<unsigned>(D3D12_BARRIER_ACCESS_COMMON);
                }
            check(all, "L68 at 0094: a ranged barrier with NONE, ATOMIC_COPY, ACQUIRE or RELEASE, with and without a "
                       "resource, is one global barrier SYNC_ALL, ACCESS_COMMON");
        }
        // The 0094 stride: 200 barriers of alternating ranged and buffer type are 200 groups in four calls, and
        // every buffer barrier still names its resource (a wrong stride reads a null handle and is refused).
        {
            static D3D12DDIARG_BARRIER_0094 many94[200];
            for (size_t k = 0; k < std::size(many94); ++k) {
                many94[k] = D3D12DDIARG_BARRIER_0094{};
                if (k % 2) {
                    many94[k].Type = D3D12DDI_BARRIER_TYPE_BUFFER;
                    many94[k].BufferBarrier.hResource.pDrvPrivate = &o.buffer;
                } else {
                    many94[k].Type = D3D12DDI_BARRIER_TYPE_RANGED;
                    many94[k].RangedBarrier.Flags = D3D12DDI_RANGED_BARRIER_FLAG_RELEASE_0094;
                }
            }
            const uint64_t before = l.engine.barrier_calls.load();
            const uint64_t errors = f.shell.list_errors.load();
            g_barrier94(h, static_cast<UINT32>(std::size(many94)), many94);
            bool alternating = true;
            for (size_t k = 0; k < 8; ++k)
                alternating = alternating && l.engine.barrier_counts[k] == 1 &&
                              l.engine.barrier_types[k] ==
                                  static_cast<UINT32>(k % 2 ? D3D12_BARRIER_TYPE_BUFFER : D3D12_BARRIER_TYPE_GLOBAL);
            check(l.engine.barrier_calls == before + 4 && f.shell.list_errors == errors && alternating &&
                      l.engine.barrier_buffer == o.buffer.h.engine,
                  "L68 at 0094: 200 alternating ranged and buffer barriers are four Barrier calls, the last of 8 "
                  "groups, and no refusal (%llu calls)", ull(l.engine.barrier_calls.load() - before));
        }
        // The 0094 refusals are those of 0088: an undefined type, and a buffer barrier with no resource.
        {
            const uint64_t quiet94 = l.engine.calls.load();
            D3D12DDIARG_BARRIER_0094 bad[2]{};
            bad[0].Type = static_cast<D3D12DDI_BARRIER_TYPE>(7);
            bad[1].Type = D3D12DDI_BARRIER_TYPE_BUFFER;
            const uint64_t errors = f.shell.list_errors.load();
            g_barrier94(h, 1, &bad[0]);
            g_barrier94(h, 1, &bad[1]);
            check(f.shell.list_errors == errors + 2 && f.shell.list_error == E_INVALIDARG &&
                      l.engine.calls.load() == quiet94,
                  "L68 at 0094: an undefined type and a buffer barrier with no resource are refused, no engine call");
        }
        f.close(l);
        check(!l.engine.unexpected && !l.engine.stale, "L68: no unexpected engine method, no released object named");
    }

    // 11. Raytracing tier 1.2 in the slots (DeviceContext::omm, which set_raytracing_tier12_commands sets from the
    //     engine's OPTIONS5; set here directly, section 12 tests the query). Off: every tier 1.2 call is refused and
    //     none reaches the engine, the AABB and top level builds do. On: the same calls with the policy off and on
    //     reach the engine with the same arguments, the nested structures of every deferred build copied; the
    //     refusals that stay.
    {
        Fixture f;
        OmmSources s;
        check(set_raytracing_tier12_commands(nullptr, true) == E_INVALIDARG && !f.context.omm,
              "tier 1.2: a null context refused, off by default");
        ListBox& off = f.list();
        off.engine.caller = self;
        f.reset(off);
        const uint32_t errors_off = f.shell.list_errors.load();
        const uint64_t calls_off = off.engine.calls.load();
        omm_sequence(off.h, s);
        const uint32_t refused_off = f.shell.list_errors.load() - errors_off;
        const uint64_t engine_off = off.engine.calls.load() - calls_off;
        check(refused_off == kOmmOnlyCalls && engine_off == kOmmCalls - kOmmOnlyCalls,
              "tier 1.2 off: the six tier 1.2 calls are refused (%u), only the AABB and top level builds reach the "
              "engine (%llu calls)", refused_off, ull(engine_off));
        f.close(off);

        f.context.raytracing = true;
        f.context.omm = true;
        ListBox& a = f.list();
        ListBox& b = f.list();
        a.engine.caller = self;
        b.engine.caller = self;
        f.reset(a);
        omm_sequence(a.h, s);
        f.close(a);
        check(f.on(), "tier 1.2: policy on");
        const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        f.reset(b);
        b.engine.gate = gate;
        const uint32_t errors_on = f.shell.list_errors.load();
        omm_sequence(b.h, s);
        const uint64_t held = b.engine.calls.load();
        SetEvent(gate);
        f.close(b);
        const std::string where = difference(a.engine.log, b.engine.log);
        const std::vector<std::string> lines = lines_of(b.engine.log);
        size_t builds = 0, copies = 0;
        for (const std::string& line : lines) {
            builds += starts(line, "BuildRaytracingAccelerationStructure(");
            copies += starts(line, "CopyRaytracingAccelerationStructure(");
        }
        check(where.empty() && builds == kOmmCalls - 2 && copies == 2 && held == 1 && f.shell.list_errors == errors_on,
              "tier 1.2 on: six builds (the AABB and top level ones too) and two copies, the same with the policy "
              "off and on, every call on the "
              "worker after the sources were garbled, no refusal%s%s", where.empty() ? "" : "; first difference at ",
              where.c_str());
        check(b.engine.log.find("null") == std::string::npos,
              "tier 1.2 on: every OMM_TRIANGLES geometry reached the engine with its triangles and its linkage");

        // SM 6.10: ALLOW_DATA_ACCESS (0x100) is admitted on BOTTOM_LEVEL (triangle position fetch) and refused on
        // TOP_LEVEL and OPACITY_MICROMAP_ARRAY.
        {
            ListBox& r = f.list();
            r.engine.caller = self;
            f.reset(r);
            const uint32_t errors = f.shell.list_errors.load();
            const uint64_t calls = r.engine.calls.load();
            s.prepare(1);
            D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 blas_da{};
            blas_da.DestAccelerationStructureData = 0x900000;
            blas_da.Inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
            blas_da.Inputs.Flags = static_cast<D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS>(
                rt12::kBuildAllowDataAccess);
            blas_da.Inputs.NumDescs = 1;
            blas_da.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
            blas_da.Inputs.pGeometryDescs = &s.d.geometries[1];
            blas_da.ScratchAccelerationStructureData = 0x910000;
            g_list.pfnBuildRaytracingAccelerationStructure(r.h, &blas_da);
            f.close(r);
            check(f.shell.list_errors == errors && r.engine.calls.load() == calls + 2 &&
                      r.engine.log.find("BuildRaytracingAccelerationStructure(") != std::string::npos,
                  "tier 1.2 + SM 6.10: ALLOW_DATA_ACCESS on BOTTOM_LEVEL reaches the engine cleanly");
        }

        // The refusals that stay with tier 1.2 on: ALLOW_DATA_ACCESS on TOP_LEVEL / OMM_ARRAY, an OMM_TRIANGLES
        // geometry without its linkage, a histogram entry of an unknown format or above subdivision level 12,
        // an array without its description, and an unknown copy mode.
        ListBox& r = f.list();
        r.engine.caller = self;
        f.reset(r);
        const uint32_t errors = f.shell.list_errors.load();
        const uint64_t calls = r.engine.calls.load();
        auto build = [&](auto change) {
            s.prepare(1);
            D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 x{};
            x.DestAccelerationStructureData = 0x900000;
            x.Inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
            x.Inputs.NumDescs = 3;
            x.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
            x.Inputs.pGeometryDescs = s.d.geometries;
            x.ScratchAccelerationStructureData = 0x910000;
            change(x);
            g_list.pfnBuildRaytracingAccelerationStructure(r.h, &x);
        };
        build([&](auto& x) {
            x.Inputs.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
            x.Inputs.Flags = static_cast<D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS>(
                rt12::kBuildAllowDataAccess);
        });
        auto drop = [](D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054& g, bool triangles) {
            rt12::OmmTriangles t = rt12::omm_triangles(g);
            if (triangles) t.pTriangles = nullptr;
            else t.pOmmLinkage = nullptr;
            rt12::set_omm_triangles(g, t);
        };
        build([&](auto&) { drop(s.d.geometries[2], false); });
        build([&](auto&) { drop(s.d.geometries[0], true); });
        auto omm_array = [&](auto& x) {
            x.Inputs.Type = kOmmArrayType;
            x.Inputs.NumDescs = 1;
            rt12::set_array_desc(x.Inputs, &s.d.array);
        };
        build([&](auto& x) {
            omm_array(x);
            x.Inputs.Flags = static_cast<D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS>(
                rt12::kBuildAllowDataAccess);
        });
        build([&](auto& x) {
            omm_array(x);
            s.d.histogram[1].Format = 3;
        });
        build([&](auto& x) {
            omm_array(x);
            s.d.histogram[2].SubdivisionLevel = 13;
        });
        build([&](auto& x) {
            omm_array(x);
            rt12::set_array_desc(x.Inputs, nullptr);
        });
        build([&](auto& x) {
            omm_array(x);
            s.d.array.pOmmHistogram = nullptr;
        });
        const D3D12DDIARG_COPY_RAYTRACING_ACCELERATION_STRUCTURE_0054 invalid_mode{
            0x920000, 0x930000, static_cast<D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE>(99)};
        g_list.pfnCopyRaytracingAccelerationStructure(r.h, &invalid_mode);
        check(f.shell.list_errors == errors + 9 && r.engine.calls.load() == calls,
              "tier 1.2 on: ALLOW_DATA_ACCESS on TLAS/OMM_ARRAY, a geometry without its linkage or its triangles, "
              "an unknown format, level 13, an array without a description or without its histogram, and an unknown "
              "copy mode are refused (%u), no engine call", f.shell.list_errors.load() - errors);

        // BD-488: TOOLS_VISUALIZATION postbuild info and VISUALIZATION_DECODE_FOR_TOOLS / SERIALIZE / DESERIALIZE
        // copies are gated on c->raytracing (independent of c->omm / Tier 1.2, so GFX12 Tier 1.1 works too).
        {
            const D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054 tv_desc{
                0x940000, D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_TOOLS_VISUALIZATION};
            const D3D12_GPU_VIRTUAL_ADDRESS tv_src = 0x950000;
            const D3D12DDIARG_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_0054 emit_tv{tv_desc, 1, &tv_src};
            const D3D12DDIARG_COPY_RAYTRACING_ACCELERATION_STRUCTURE_0054 copy_tv{
                0x960000, 0x950000, D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_VISUALIZATION_DECODE_FOR_TOOLS};
            const D3D12DDIARG_COPY_RAYTRACING_ACCELERATION_STRUCTURE_0054 copy_ser{
                0x970000, 0x950000, D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE};
            const D3D12DDIARG_COPY_RAYTRACING_ACCELERATION_STRUCTURE_0054 copy_deser{
                0x980000, 0x970000, D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE};

            // Tier 1.1 (raytracing = true, omm = false): all four admitted and forwarded to engine.
            f.context.raytracing = true;
            f.context.omm = false;
            const uint32_t err_t11 = f.shell.list_errors.load();
            const uint64_t call_t11 = r.engine.calls.load();
            g_list.pfnEmitRaytracingAccelerationStructurePostbuildInfo(r.h, &emit_tv);
            g_list.pfnCopyRaytracingAccelerationStructure(r.h, &copy_tv);
            g_list.pfnCopyRaytracingAccelerationStructure(r.h, &copy_ser);
            g_list.pfnCopyRaytracingAccelerationStructure(r.h, &copy_deser);
            drain_list(const_cast<CommandListRecord*>(&r.record), Drain::Teardown);
            check(f.shell.list_errors.load() == err_t11 && r.engine.calls.load() == call_t11 + 4,
                  "BD-488 tier 1.1 (raytracing=1, omm=0): TOOLS_VISUALIZATION + VISUALIZATION_DECODE_FOR_TOOLS + "
                  "SERIALIZE + DESERIALIZE admitted (%llu calls)", ull(r.engine.calls.load() - call_t11));

            // Tier 1.2 (raytracing = true, omm = true): also admitted.
            f.context.omm = true;
            const uint32_t err_t12 = f.shell.list_errors.load();
            const uint64_t call_t12 = r.engine.calls.load();
            g_list.pfnEmitRaytracingAccelerationStructurePostbuildInfo(r.h, &emit_tv);
            g_list.pfnCopyRaytracingAccelerationStructure(r.h, &copy_tv);
            drain_list(const_cast<CommandListRecord*>(&r.record), Drain::Teardown);
            check(f.shell.list_errors.load() == err_t12 && r.engine.calls.load() == call_t12 + 2,
                  "BD-488 tier 1.2 (raytracing=1, omm=1): TOOLS_VISUALIZATION + VISUALIZATION_DECODE_FOR_TOOLS admitted");

            // Negative control (raytracing = false, omm = false): all four refused with E_NOTIMPL.
            f.context.raytracing = false;
            f.context.omm = false;
            const uint32_t err_no_rt = f.shell.list_errors.load();
            const uint64_t call_no_rt = r.engine.calls.load();
            g_list.pfnEmitRaytracingAccelerationStructurePostbuildInfo(r.h, &emit_tv);
            g_list.pfnCopyRaytracingAccelerationStructure(r.h, &copy_tv);
            g_list.pfnCopyRaytracingAccelerationStructure(r.h, &copy_ser);
            g_list.pfnCopyRaytracingAccelerationStructure(r.h, &copy_deser);
            check(f.shell.list_errors.load() == err_no_rt + 4 && f.shell.list_error.load() == E_NOTIMPL &&
                      r.engine.calls.load() == call_no_rt,
                  "BD-488 negative control (raytracing=0): TOOLS_VISUALIZATION + tools/ser/deser copies refused "
                  "with E_NOTIMPL");
            f.context.raytracing = true;
            f.context.omm = true;
        }
        f.close(r);
        check(!off.engine.unexpected && !a.engine.unexpected && !b.engine.unexpected && !r.engine.unexpected &&
                  !b.engine.crossed && !b.engine.stale && !f.device.unexpected,
              "tier 1.2: no unexpected engine method, one call at a time, no released object named");
        check(f.off(), "tier 1.2: policy off");
        CloseHandle(gate);
    }

    // 12. Raytracing tier 1.2 on the device: set_raytracing_tier12_commands on a context with a device, from the
    //     engine's OPTIONS5; then, off and on, the three device slots it changes: D108 (prebuild information) refuses
    //     or forwards OMM inputs, D109 (driver matching identifier) answers UNRECOGNIZED or forwards, D106
    //     (CreateStateObject) refuses or admits ALLOW_OPACITY_MICROMAPS in a pipeline configuration.
    {
        Fixture f;
        OmmSources s;
        f.context.device5 = static_cast<ID3D12Device5*>(&f.device);
        f.device.options5 = true;
        auto tier12 = [&](bool on, D3D12_RAYTRACING_TIER tier, HRESULT hr, uint32_t queries) {
            f.context.omm = !f.context.omm;                 // the call must set it either way
            f.device.options5_tier = tier;
            f.device.options5_hr = hr;
            const uint32_t before = f.device.options5_queries.load();
            const bool set = set_raytracing_tier12_commands(&f.context, on) == S_OK;
            return set && f.device.options5_queries.load() == before + queries ? f.context.omm : !f.context.omm;
        };
        const bool admitted = tier12(true, D3D12_RAYTRACING_TIER_1_2, S_OK, 1);
        const bool tier11 = tier12(true, D3D12_RAYTRACING_TIER_1_1, S_OK, 1);
        const bool failed = tier12(true, D3D12_RAYTRACING_TIER_1_2, E_FAIL, 1);
        const bool switched_off = tier12(false, D3D12_RAYTRACING_TIER_1_2, S_OK, 0);
        check(admitted && !tier11 && !failed && !switched_off && !f.device.unexpected,
              "tier 1.2 from OPTIONS5: admitted at engine tier 1_2 (%d), not at 1_1 (%d), not after a failed query "
              "(%d), not when switched off, which queries nothing (%d)", admitted, tier11, failed, switched_off);

        // D108. The engine's answer, and a reference list that logs what the engine must be given: the same inputs.
        ListBox& p = f.list();
        ListBox& ref = f.list();
        p.engine.caller = self;
        ref.engine.caller = self;
        f.device.prebuild_log = &p.engine;
        f.device.prebuild_answer = {0x12345, 0x6789, 0xABC};
        auto prebuild = [&](const D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054& inputs) {
            D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO_0054 info{1, 2, 3};
            g_core.pfnGetRaytracingAccelerationStructurePrebuildInfo(f.hdevice, &inputs, &info);
            return info;
        };
        auto expect = [&](const D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054& inputs) {
            Call c(&ref.engine, "GetRaytracingAccelerationStructurePrebuildInfo");
            FakeList::build_inputs(c, *reinterpret_cast<const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS*>(
                                          &inputs));
        };
        auto same = [](const D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO_0054& info, UINT64 a, UINT64 b,
                       UINT64 c) {
            return info.ResultDataMaxSizeInBytes == a && info.ScratchDataSizeInBytes == b &&
                   info.UpdateScratchDataSizeInBytes == c;
        };
        auto bottom = [&](D3D12DDI_ELEMENTS_LAYOUT layout, UINT flags) {
            D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 in{};
            in.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
            in.Flags = static_cast<D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS>(flags);
            in.NumDescs = 3;
            in.DescsLayout = layout;
            if (layout == D3D12DDI_ELEMENTS_LAYOUT_ARRAY) in.pGeometryDescs = s.d.geometries;
            else in.ppGeometryDescs = s.d.geometry_pointers;
            return in;
        };
        auto omm_array = [&] {
            D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 in{};
            in.Type = kOmmArrayType;
            in.NumDescs = 1;
            in.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
            rt12::set_array_desc(in, &s.d.array);
            return in;
        };
        D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 plain = bottom(D3D12DDI_ELEMENTS_LAYOUT_ARRAY,
                                                                                    kOmmBuildFlags |
                                                                                        rt12::kBuildAllowDataAccess);
        plain.NumDescs = 1;
        plain.pGeometryDescs = &s.d.geometries[1];               // TRIANGLES

        f.context.omm = false;
        s.prepare(1);
        {
            const uint32_t errors = f.shell.device_errors.load();
            const uint32_t before = f.device.prebuilds.load();
            const auto a = prebuild(bottom(D3D12DDI_ELEMENTS_LAYOUT_ARRAY, kOmmBuildFlags));
            const auto b = prebuild(bottom(D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS, 0));
            const auto c = prebuild(omm_array());
            check(f.shell.device_errors == errors + 3 && f.shell.device_error == E_INVALIDARG &&
                      f.device.prebuilds == before && same(a, 0, 0, 0) && same(b, 0, 0, 0) && same(c, 0, 0, 0),
                  "D108 tier 1.2 off: OMM_TRIANGLES from an array and from pointers and an OMM array are refused "
                  "(%u), the answers zeroed, none reaches the engine", f.shell.device_errors.load() - errors);
            const auto d = prebuild(plain);
            expect(plain);
            check(f.shell.device_errors == errors + 3 && f.device.prebuilds == before + 1 &&
                      same(d, 0x12345, 0x6789, 0xABC) && p.engine.log == ref.engine.log,
                  "D108 tier 1.2 off: TRIANGLES with the OMM build flags and ALLOW_DATA_ACCESS reach the engine "
                  "unchecked, as before tier 1.2, with the engine's answer");
            // Tier 1.1 (c.omm == false) rejects ALLOW_DATA_ACCESS on TOP_LEVEL consistently with Tier 1.2.
            D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 tlas_da = plain;
            tlas_da.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
            const auto d_tlas_off = prebuild(tlas_da);
            check(f.shell.device_errors == errors + 4 && f.device.prebuilds == before + 1 &&
                      same(d_tlas_off, 0, 0, 0),
                  "D108 tier 1.2 off: ALLOW_DATA_ACCESS on TOP_LEVEL is refused, answer zeroed, no engine call");
            // BuildRaytracingAccelerationStructure with c.omm == false also refuses ALLOW_DATA_ACCESS on TOP_LEVEL.
            ListBox& tlas_list = f.list();
            tlas_list.engine.caller = self;
            f.reset(tlas_list);
            const uint32_t list_errs_before = f.shell.list_errors.load();
            const uint64_t list_calls_before = tlas_list.engine.calls.load();
            D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 build_tlas_da{};
            build_tlas_da.DestAccelerationStructureData = 0x900000;
            build_tlas_da.ScratchAccelerationStructureData = 0x910000;
            build_tlas_da.Inputs = tlas_da;
            g_list.pfnBuildRaytracingAccelerationStructure(tlas_list.h, &build_tlas_da);
            check(f.shell.list_errors == list_errs_before + 1 && tlas_list.engine.calls.load() == list_calls_before,
                  "L60 tier 1.2 off: ALLOW_DATA_ACCESS on TOP_LEVEL is refused before any engine call");
        }

        f.context.omm = true;
        p.engine.log.clear();
        ref.engine.log.clear();
        {
            const uint32_t errors = f.shell.device_errors.load();
            const uint32_t before = f.device.prebuilds.load();
            bool answers = true;
            for (UINT n = 2; n <= 4; ++n) {
                s.prepare(n);
                const D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 in =
                    n == 2 ? bottom(D3D12DDI_ELEMENTS_LAYOUT_ARRAY, kOmmBuildFlags)
                    : n == 3 ? bottom(D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS, 0) : omm_array();
                answers = answers && same(prebuild(in), 0x12345, 0x6789, 0xABC);
                expect(in);
            }
            check(answers && f.shell.device_errors == errors && f.device.prebuilds == before + 3 &&
                      p.engine.log == ref.engine.log && p.engine.log.find("null") == std::string::npos,
                  "D108 tier 1.2 on: OMM_TRIANGLES from an array and from pointers and an OMM array reach the engine "
                  "with every structure they point to, and the engine's answer comes back");
            const auto d_blas = prebuild(plain);
            check(f.shell.device_errors == errors && f.device.prebuilds == before + 4 &&
                      same(d_blas, 0x12345, 0x6789, 0xABC),
                  "D108 tier 1.2 + SM 6.10: ALLOW_DATA_ACCESS on BOTTOM_LEVEL reaches the engine");
            D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 tlas_da = plain;
            tlas_da.Type = D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
            const auto d_tlas = prebuild(tlas_da);
            D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 omm_da = omm_array();
            omm_da.Flags = static_cast<D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS>(
                rt12::kBuildAllowDataAccess);
            const auto d_omm = prebuild(omm_da);
            check(f.shell.device_errors == errors + 2 && f.device.prebuilds == before + 4 &&
                      same(d_tlas, 0, 0, 0) && same(d_omm, 0, 0, 0),
                  "D108 tier 1.2 on: ALLOW_DATA_ACCESS on TLAS and OMM_ARRAY is refused, answers zeroed, no engine call");
        }
        f.device.prebuild_log = nullptr;

        // D109: gated on c->raytracing (not c->omm) so Tier 1.1 (GFX12) and Tier 1.2 both forward to engine.
        D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054 id{};
        for (size_t k = 0; k < sizeof(id); ++k) reinterpret_cast<uint8_t*>(&id)[k] = static_cast<uint8_t>(k * 7 + 3);
        auto identify = [&](const D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054* given) {
            return g_core.pfnCheckDriverMatchingIdentifier(
                f.hdevice, D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE, given);
        };
        f.context.raytracing = false;
        f.context.omm = false;
        const D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS off_answer = identify(&id);
        check(off_answer == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED && f.device.identifiers == 0,
              "D109 raytracing off: UNRECOGNIZED (%d), no engine call", static_cast<int>(off_answer));
        f.context.raytracing = true;
        f.context.omm = false;
        f.device.identifier_answer = D3D12_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE;
        const D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS t11_compatible = identify(&id);
        f.context.omm = true;
        f.device.identifier_answer = D3D12_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE;
        const D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS compatible = identify(&id);
        f.device.identifier_answer = D3D12_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION;
        const D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS incompatible = identify(&id);
        const bool given = f.device.identifier_type == D3D12_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE &&
                           std::memcmp(&f.device.identifier, &id, sizeof(id)) == 0;
        const D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS none = identify(nullptr);
        check(t11_compatible == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE &&
                  compatible == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE &&
                  incompatible == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION && given &&
                  none == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED && f.device.identifiers == 3,
              "D109 raytracing on (Tier 1.1 & 1.2): the engine's answer (%d, %d, %d) for the type and identifier "
              "given, UNRECOGNIZED (%d) for no identifier without an engine call", static_cast<int>(t11_compatible),
              static_cast<int>(compatible), static_cast<int>(incompatible), static_cast<int>(none));

        // D106: a pipeline whose one subobject is its configuration (the _0075 layout), which reaches the engine as a
        // RAYTRACING_PIPELINE_CONFIG1.
        D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 config{1, {}};
        const D3D12DDI_STATE_SUBOBJECT_0054 subobject{D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG,
                                                      &config};
        const D3D12DDIARG_CREATE_STATE_OBJECT_0054 pipeline{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 1,
                                                            &subobject};
        const SIZE_T record_size = g_core.pfnCalcPrivateStateObjectSize(f.hdevice, &pipeline);
        std::vector<std::max_align_t> memory(record_size / sizeof(std::max_align_t) + 1);
        auto create = [&](bool omm, UINT flags) {
            f.context.omm = omm;
            config.Flags = static_cast<D3D12DDI_RAYTRACING_PIPELINE_FLAGS>(flags);
            f.device.pipeline_flags = 0;
            const uint32_t before = f.device.state_objects.load();
            const D3D12DDI_HSTATEOBJECT_0054 h{memory.data()};
            const HRESULT hr = g_core.pfnCreateStateObject(f.hdevice, &pipeline, h, D3D12DDI_HRTSTATEOBJECT_0054{});
            const bool reached = f.device.state_objects.load() == before + 1;
            const std::vector<UINT>& types = f.device.state_object_types;
            const bool config1 = reached && types.size() == 1 &&
                                 types[0] == D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG1 &&
                                 f.device.pipeline_flags == flags;
            g_core.pfnDestroyStateObject(f.hdevice, h);
            return hr == S_OK && config1 ? 1 : hr != S_OK && !reached ? 0 : -1;
        };
        constexpr UINT kSkip = D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
        const auto live = f.context.live.load();
        const int off_plain = create(false, kSkip);
        const int off_omm = create(false, kSkip | rt12::kPipelineAllowOmms);
        const int on_omm = create(true, kSkip | rt12::kPipelineAllowOmms);
        const int on_unknown = create(true, kSkip | rt12::kPipelineAllowOmms | 0x800);
        check(off_plain == 1 && off_omm == 0 && on_omm == 1 && on_unknown == 0 && f.context.live == live,
              "D106: a pipeline config with SKIP_PROCEDURAL_PRIMITIVES reaches the engine (%d); "
              "ALLOW_OPACITY_MICROMAPS is refused with tier 1.2 off (%d) and reaches the engine in a CONFIG1 with "
              "it on (%d); 0x800 "
              "is refused with tier 1.2 on (%d); every record destroyed", off_plain, off_omm, on_omm, on_unknown);
        check(!f.device.unexpected && !p.engine.unexpected && !ref.engine.unexpected && !p.engine.stale,
              "tier 1.2 on the device: no unexpected device or engine method");
    }

    // 14. BD-223 R1: the multiplane-overlay bit of CheckFormatSupport is the shell's (set_overlay_format_hook). Without
    //     a hook no answer has it; with one, an answer that has support bits gets D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_
    //     OVERLAY and nothing else where the hook says TRUE; a format the engine refuses (0) and the NOT_SUPPORTED
    //     answer never reach the hook; clearing the hook takes the bit away again.
    {
        Fixture f;
        f.device.format_support = true;
        g_overlay.shell = &f.shell;
        auto answer = [&](DXGI_FORMAT format) {
            UINT bits = 0xCDCDCDCDu;
            g_core.pfnCheckFormatSupport(f.hdevice, format, &bits);
            return bits;
        };
        constexpr UINT kMpo = D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY;
        const UINT bgra = answer(DXGI_FORMAT_B8G8R8A8_UNORM), rgba = answer(DXGI_FORMAT_R8G8B8A8_UNORM);
        const UINT ten = answer(DXGI_FORMAT_R10G10B10A2_UNORM);
        const bool plain = bgra && rgba && ten && !((bgra | rgba | ten) & kMpo) && !g_overlay.calls.load();
        const bool refused = set_overlay_format_hook(nullptr, overlay_rule) == E_INVALIDARG && !f.context.overlay_format;
        const bool set = set_overlay_format_hook(&f.context, overlay_rule) == S_OK &&
                         f.context.overlay_format == overlay_rule;
        const UINT bgra_mpo = answer(DXGI_FORMAT_B8G8R8A8_UNORM), rgba_mpo = answer(DXGI_FORMAT_R8G8B8A8_UNORM);
        const UINT ten_mpo = answer(DXGI_FORMAT_R10G10B10A2_UNORM);
        const uint32_t asked = g_overlay.calls.load();
        const UINT none = answer(DXGI_FORMAT_R32_FLOAT), xr = answer(DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM);
        const bool skipped = g_overlay.calls.load() == asked && none == 0 &&
                             xr == D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED;
        const bool cleared = set_overlay_format_hook(&f.context, nullptr) == S_OK && !f.context.overlay_format &&
                             answer(DXGI_FORMAT_B8G8R8A8_UNORM) == bgra && g_overlay.calls.load() == asked;
        check(plain && refused && set && bgra_mpo == (bgra | kMpo) && rgba_mpo == rgba && ten_mpo == (ten | kMpo) &&
                  asked == 3 && skipped && cleared && !g_overlay.wrong_shell && !f.device.unexpected &&
                  !f.shell.device_errors,
              "overlay format hook: no bit without a hook (%#x %#x %#x), null context refused (%d), the bit and only "
              "the bit where the rule says TRUE (%#x %#x %#x), the rule asked %u times with the shell, never for a "
              "refused format (%#x) or NOT_SUPPORTED (%#x), cleared (%d)",
              bgra, rgba, ten, refused, bgra_mpo, rgba_mpo, ten_mpo, asked, none, xr, cleared);
    }

#if defined(D3D12DDI_BUILD_VERSION_0119)
    // 13. Work graphs: D106 with a WORK_GRAPH subobject in an EXECUTABLE, the CORE_0108 entries, then SetProgram and
    //     DispatchGraph with the policy off and on against a reference list that is given what the engine must get.
    {
        Fixture f;
        f.context.device5 = static_cast<ID3D12Device5*>(&f.device);
        f.context.work_graphs = true;
        const native12::ModernCoreEntries core = modern_core_entries();
        const native12::ModernListEntries lists = modern_list_entries();
        // Three nodes: nodeA broadcasting, an entry point, grid 2,1,1, table index 3, one output to B with at most 4
        // records; nodeB coalescing, an entry point; nodeC thread launch, no entry point. pEntrypoints lists B
        // before A, the reverse of the node list: the engine must take them in that order.
        const UINT table = 3, max_records = 4, dispatch_grid[3]{2, 1, 1};
        D3D12DDI_NODE_OUTPUT_0108 output{};
        output.FinalName = {L"B", 0};
        output.RecordSizeInBytes = 8;
        output.pMaxRecords = &max_records;
        D3D12DDI_BROADCASTING_LAUNCH_NODE_PROPERTIES_0108 pa{};
        pa.FinalName = {L"A", 0};
        pa.bProgramEntry = TRUE;
        pa.InputRecordSizeInBytes = 16;
        pa.pLocalRootArgumentsTableIndex = &table;
        pa.pDispatchGrid = dispatch_grid;
        pa.NumOutputs = 1;
        pa.pOutputs = &output;
        D3D12DDI_COALESCING_LAUNCH_NODE_PROPERTIES_0108 pb{};
        pb.FinalName = {L"B", 0};
        pb.bProgramEntry = TRUE;
        pb.InputRecordSizeInBytes = 8;
        D3D12DDI_THREAD_LAUNCH_NODE_PROPERTIES_0108 pc{};
        pc.FinalName = {L"C", 0};
        D3D12DDI_NODE_0108 a{}, b{}, c{};
        a.NodeType = b.NodeType = c.NodeType = D3D12DDI_NODE_TYPE_SHADER_0108;
        a.Shader.Shader = L"nodeA";
        a.Shader.PropertiesType = D3D12DDI_NODE_PROPERTIES_TYPE_BROADCASTING_LAUNCH_0108;
        a.Shader.pBroadcastingLaunchNodeProperties = &pa;
        b.Shader.Shader = L"nodeB";
        b.Shader.PropertiesType = D3D12DDI_NODE_PROPERTIES_TYPE_COALESCING_LAUNCH_0108;
        b.Shader.pCoalescingLaunchNodeProperties = &pb;
        c.Shader.Shader = L"nodeC";
        c.Shader.PropertiesType = D3D12DDI_NODE_PROPERTIES_TYPE_THREAD_LAUNCH_0108;
        c.Shader.pThreadLaunchNodeProperties = &pc;
        const D3D12DDI_NODE_LIST_ENTRY_0108 nc{&c, nullptr}, nb{&b, &nc}, na{&a, &nb};
        const D3D12DDI_NODE_LIST_ENTRY_0108 ea{&a, nullptr}, eb{&b, &ea};
        D3D12DDI_WORK_GRAPH_DESC_0108 graph{L"graph", 0, D3D12DDI_WORK_GRAPH_FLAG_NONE, 3, &na, 2, &eb};
        const D3D12DDI_STATE_SUBOBJECT_0054 subobject{D3D12DDI_STATE_SUBOBJECT_TYPE_WORK_GRAPH, &graph};
        const D3D12DDIARG_CREATE_STATE_OBJECT_0054 executable{D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 1, &subobject};
        const SIZE_T record_size = g_core.pfnCalcPrivateStateObjectSize(f.hdevice, &executable);
        std::vector<std::max_align_t> memory(record_size / sizeof(std::max_align_t) + 1);
        const D3D12DDI_HSTATEOBJECT_0054 h{memory.data()};
        const auto live = f.context.live.load();

        // Refusals first: each leaves an inert record and reaches no engine.
        auto refused = [&](const char* what) {
            const uint32_t before = f.device.state_objects.load();
            const HRESULT hr = g_core.pfnCreateStateObject(f.hdevice, &executable, h, D3D12DDI_HRTSTATEOBJECT_0054{});
            const bool reached = f.device.state_objects.load() != before;
            g_core.pfnDestroyStateObject(f.hdevice, h);
            check(hr != S_OK && !reached && f.context.live == live, "D106 work graph refused: %s (hr %08lx)", what,
                  static_cast<unsigned long>(hr));
        };
        graph.Flags = D3D12DDI_WORK_GRAPH_FLAG_ADD_TO_EXISTING_WORK_GRAPH;
        refused("an addition to an existing work graph");
        graph.Flags = D3D12DDI_WORK_GRAPH_FLAG_NONE;
        graph.NumNodes = 2;
        refused("a node list longer than NumNodes");
        graph.NumNodes = 3;
        graph.NumEntrypoints = 3;
        refused("an entry point list shorter than NumEntrypoints");
        graph.NumEntrypoints = 2;
        f.context.work_graphs = false;
        refused("an engine device without work graphs");
        f.context.work_graphs = true;

        const uint32_t before = f.device.state_objects.load();
        const HRESULT created = g_core.pfnCreateStateObject(f.hdevice, &executable, h, D3D12DDI_HRTSTATEOBJECT_0054{});
        const std::string expected_desc =
            "graph flags 80000000 entries B[0] A[0]"
            " | nodeA type 1 table 3 entry 1 name A[0] share - grid 2,1,1 maxgrid - out 0 B[0] sparse 0 max 4 shared -"
            " | nodeB type 2 table - entry 1 name B[0] share -"
            " | nodeC type 3 table - entry 0 name C[0] share -";
        check(created == S_OK && f.device.state_objects == before + 1 && f.device.graph_desc == expected_desc &&
                  f.device.graphs_live == 1,
              "D106 work graph: the engine gets every node explicit with its final properties, the entry points in "
              "the DDI order and the DDI order flag (%s)", f.device.graph_desc.c_str());

        // CORE_0108.
        const D3D12DDI_PROGRAM_IDENTIFIER_0108 id = core.pfnGetProgramIdentifier(h, L"graph");
        const D3D12DDI_PROGRAM_IDENTIFIER_0108 unknown = core.pfnGetProgramIdentifier(h, L"other");
        check(id.OpaqueData[0] == 7 && id.OpaqueData[1] == reinterpret_cast<UINT64>(f.device.last_graph) &&
                  !id.OpaqueData[2] && !id.OpaqueData[3] && !unknown.OpaqueData[0] && !unknown.OpaqueData[1],
              "GetProgramIdentifier: the engine's identifier of the work graph, zero for an unknown program");
        D3D12DDI_WORK_GRAPH_MEMORY_REQUIREMENTS_0108 m{1, 2, 3}, none{1, 2, 3};
        core.pfnGetWorkGraphMemoryRequirements(h, L"graph", &m);
        core.pfnGetWorkGraphMemoryRequirements(h, L"other", &none);
        check(m.MinSizeInBytes == FakeWorkGraph::kMemory.MinSizeInBytes &&
                  m.MaxSizeInBytes == FakeWorkGraph::kMemory.MaxSizeInBytes &&
                  m.SizeGranularityInBytes == FakeWorkGraph::kMemory.SizeGranularityInBytes && !none.MinSizeInBytes &&
                  !none.MaxSizeInBytes && !none.SizeGranularityInBytes,
              "GetWorkGraphMemoryRequirements: the engine's answer, zero for an unknown program");

        // COMMAND_LIST_3D_0108. Entry point 0 (B) has records of 8 bytes, entry point 1 (A) of 16 (FakeWorkGraph).
        D3D12_SET_PROGRAM_DESC api_set{};
        api_set.Type = D3D12_PROGRAM_TYPE_WORK_GRAPH;
        std::memcpy(&api_set.WorkGraph.ProgramIdentifier, &id, sizeof(id));
        api_set.WorkGraph.Flags = D3D12_SET_WORK_GRAPH_FLAG_INITIALIZE;
        api_set.WorkGraph.BackingMemory = {0x100000, 0x40000};
        api_set.WorkGraph.NodeLocalRootArgumentsTable = {0x200000, 0x100, 0x20};
        uint8_t source[96];
        auto pattern = [&](uint8_t seed) {
            for (size_t k = 0; k < sizeof(source); ++k) source[k] = static_cast<uint8_t>(seed + k * 3);
        };
        ListBox& ref = f.list();
        ref.engine.graph_record_sizes[0] = 8;
        ref.engine.graph_record_sizes[1] = 16;
        {
            ref.engine.SetProgram(&api_set);
            D3D12_DISPATCH_GRAPH_DESC d{};
            pattern(1);
            d.Mode = D3D12_DISPATCH_MODE_NODE_CPU_INPUT;
            d.NodeCPUInput = {0, 3, source, 32};
            ref.engine.DispatchGraph(&d);
            pattern(2);
            const D3D12_NODE_CPU_INPUT inputs[2]{{1, 2, source, 16}, {0, 1, source + 64, 0}};
            d.Mode = D3D12_DISPATCH_MODE_MULTI_NODE_CPU_INPUT;
            d.MultiNodeCPUInput = {2, inputs, sizeof(inputs[0])};
            ref.engine.DispatchGraph(&d);
            d.Mode = D3D12_DISPATCH_MODE_NODE_GPU_INPUT;
            d.NodeGPUInput = 0x300000;
            ref.engine.DispatchGraph(&d);
            d.Mode = D3D12_DISPATCH_MODE_MULTI_NODE_GPU_INPUT;
            d.MultiNodeGPUInput = 0x400000;
            ref.engine.DispatchGraph(&d);
        }
        auto sequence = [&](ListBox& l) {
            l.engine.graph_record_sizes[0] = 8;
            l.engine.graph_record_sizes[1] = 16;
            f.reset(l);
            l.engine.log.clear();
            D3D12DDI_SET_PROGRAM_DESC_0108 set{};
            set.Type = D3D12DDI_PROGRAM_TYPE_WORK_GRAPH_0108;
            set.WorkGraph.ProgramIdentifier = id;
            set.WorkGraph.Flags = D3D12DDI_SET_WORK_GRAPH_FLAG_INITIALIZE_0108;
            set.WorkGraph.BackingMemory = {0x100000, 0x40000};
            set.WorkGraph.NodeLocalRootArgumentsTable = {0x200000, 0x100, 0x20};
            lists.pfnSetProgram(l.h, &set);
            D3D12DDI_DISPATCH_GRAPH_DESC_0108 d{};
            pattern(1);
            d.Mode = D3D12DDI_DISPATCH_MODE_NODE_CPU_INPUT_0108;
            d.NodeCPUInput = {0, 3, source, 32};
            lists.pfnDispatchGraph(l.h, &d);
            std::memset(source, 0xEE, sizeof(source));      // the slot copied the records at the call
            pattern(2);
            D3D12DDI_NODE_CPU_INPUT_0108 inputs[2]{{1, 2, source, 16}, {0, 1, source + 64, 0}};
            d.Mode = D3D12DDI_DISPATCH_MODE_MULTI_NODE_CPU_INPUT_0108;
            d.MultiNodeCPUInput = {2, inputs, sizeof(inputs[0])};
            lists.pfnDispatchGraph(l.h, &d);
            std::memset(source, 0xEE, sizeof(source));
            std::memset(inputs, 0xEE, sizeof(inputs));
            d.Mode = D3D12DDI_DISPATCH_MODE_NODE_GPU_INPUT_0108;
            d.NodeGPUInput = 0x300000;
            lists.pfnDispatchGraph(l.h, &d);
            d.Mode = D3D12DDI_DISPATCH_MODE_MULTI_NODE_GPU_INPUT_0108;
            d.MultiNodeGPUInput = 0x400000;
            lists.pfnDispatchGraph(l.h, &d);
            f.close(l);
            const std::string log = l.engine.log;
            const size_t close = log.rfind("Close(");
            return close == std::string::npos ? log : log.substr(0, close);
        };
        const uint32_t errors = f.shell.list_errors.load();
        ListBox& off = f.list();
        const std::string off_log = sequence(off);
        check(off_log == ref.engine.log && f.shell.list_errors == errors,
              "work graph slots, policy off: SetProgram and DispatchGraph in the four modes reach the engine as "
              "the reference list got them:\n%s", off_log.c_str());
        check(f.on(), "work graph slots: policy on");
        ListBox& on = f.list();
        const std::string on_log = sequence(on);
        check(on_log == ref.engine.log && f.shell.list_errors == errors,
              "work graph slots, policy on: the same calls, the CPU records and inputs as they were at the call");
        check(f.off(), "work graph slots: policy off again");

        // Refusals on a list: each reports to the runtime and makes no engine call.
        ListBox& r = f.list();
        r.engine.graph_record_sizes[0] = 8;
        r.engine.graph_record_sizes[1] = 16;
        f.reset(r);
        const uint64_t calls = r.engine.calls.load();
        D3D12DDI_DISPATCH_GRAPH_DESC_0108 d{};
        d.Mode = D3D12DDI_DISPATCH_MODE_NODE_CPU_INPUT_0108;
        d.NodeCPUInput = {0, 1, source, 8};
        lists.pfnDispatchGraph(r.h, &d);                     // no SetProgram on this list yet
        D3D12DDI_SET_PROGRAM_DESC_0108 set{};
        set.Type = D3D12DDI_PROGRAM_TYPE_WORK_GRAPH_0108;
        set.WorkGraph.ProgramIdentifier = id;
        set.WorkGraph.ProgramIdentifier.OpaqueData[1] += 8;
        lists.pfnSetProgram(r.h, &set);                     // an identifier the engine did not give
        set.WorkGraph.ProgramIdentifier = id;
        set.WorkGraph.Flags = static_cast<D3D12DDI_SET_WORK_GRAPH_FLAGS_0108>(2);
        lists.pfnSetProgram(r.h, &set);                     // an unknown flag
        const uint64_t refused_calls = r.engine.calls.load();
        set.WorkGraph.Flags = D3D12DDI_SET_WORK_GRAPH_FLAG_NONE_0108;
        lists.pfnSetProgram(r.h, &set);
        const uint64_t set_calls = r.engine.calls.load();
        d.NodeCPUInput = {2, 1, source, 8};
        lists.pfnDispatchGraph(r.h, &d);                     // entry point 2 of 2
        d.NodeCPUInput = {0, 1, nullptr, 8};
        lists.pfnDispatchGraph(r.h, &d);                     // no records
        d.Mode = static_cast<D3D12DDI_DISPATCH_MODE_0108>(7);
        lists.pfnDispatchGraph(r.h, &d);                     // an unknown mode
        check(f.shell.list_errors == errors + 6 && f.shell.list_error == E_INVALIDARG && refused_calls == calls &&
                  set_calls == calls + 1 && r.engine.calls.load() == set_calls,
              "work graph slots: DispatchGraph without SetProgram, SetProgram of an unknown identifier or with an "
              "unknown flag, an entry point out of range, records missing and an unknown mode are refused (%u), "
              "no engine call", f.shell.list_errors.load() - errors);
        f.close(r);

        g_core.pfnDestroyStateObject(f.hdevice, h);
        ListBox& after = f.list();
        f.reset(after);
        const uint64_t after_calls = after.engine.calls.load();
        set.WorkGraph.Flags = D3D12DDI_SET_WORK_GRAPH_FLAG_NONE_0108;
        lists.pfnSetProgram(after.h, &set);
        check(f.device.graphs_live == 0 && f.context.live == live && f.shell.list_errors == errors + 7 &&
                  after.engine.calls.load() == after_calls,
              "DestroyStateObject: the engine work graph released, its identifier refused by SetProgram");
        f.close(after);
        check(!f.device.unexpected && !ref.engine.unexpected && !off.engine.unexpected && !on.engine.unexpected &&
                  !r.engine.unexpected && !on.engine.stale,
              "work graphs: no unexpected device or engine method");
    }
#endif

    // ---- 15. Phase 3 Profiles F3 (D117) and F4 (L54 sampler feedback resolve modes) ----
    {
        Fixture f;
        f.context.device8 = static_cast<ID3D12Device8*>(&f.device);
        Objects o(&f.context);
        DeviceContext other_ctx{};
        ResourceRecord foreign{};
        foreign.h = {Tag::Resource, 0, o.texture.h.engine, &other_ctx};
        ResourceRecord poisoned{};
        poisoned.h = {Tag::Poisoned, 0, nullptr, nullptr};

        auto res = [](ResourceRecord& r) { return D3D12DDI_HRESOURCE{&r}; };
        const D3D12DDI_HRESOURCE null_res{};
        const D3D12DDI_CPU_DESCRIPTOR_HANDLE dest{0x12345600u};
        const D3D12DDI_CPU_DESCRIPTOR_HANDLE null_dest{0};

        // F3a: Valid (target, feedback, dest) forwards exact ID3D12Resource* and handle.
        const uint32_t err0 = f.shell.device_errors.load();
        f.device.sf_uav_calls = 0;
        g_core.pfnCreateSamplerFeedbackUnorderedAccessView(f.hdevice, res(o.texture), res(o.texture2), dest);
        check(f.device.sf_uav_calls == 1 && f.shell.device_errors == err0 &&
                  f.device.sf_uav_target == static_cast<ID3D12Resource*>(o.texture.h.engine) &&
                  f.device.sf_uav_feedback == static_cast<ID3D12Resource*>(o.texture2.h.engine) &&
                  f.device.sf_uav_dest.ptr == dest.ptr,
              "Profile F3a (D117): valid (target, feedback, dest) forwarded to ID3D12Device8");

        // F3b: NULL targeted_resource + valid feedback_resource forwards (nullptr, feedback, dest).
        g_core.pfnCreateSamplerFeedbackUnorderedAccessView(f.hdevice, null_res, res(o.texture2), dest);
        check(f.device.sf_uav_calls == 2 && f.shell.device_errors == err0 &&
                  f.device.sf_uav_target == nullptr &&
                  f.device.sf_uav_feedback == static_cast<ID3D12Resource*>(o.texture2.h.engine) &&
                  f.device.sf_uav_dest.ptr == dest.ptr,
              "Profile F3b (D117): NULL targeted_resource + valid feedback_resource forwarded cleanly");

        // F3c: Zero dest.ptr, poisoned handle, foreign handle -> E_INVALIDARG without calling engine.
        const uint32_t calls_before = f.device.sf_uav_calls.load();
        f.shell.device_error = S_OK;
        g_core.pfnCreateSamplerFeedbackUnorderedAccessView(f.hdevice, res(o.texture), res(o.texture2), null_dest);
        const HRESULT hr_zero_dest = f.shell.device_error;
        f.shell.device_error = S_OK;
        g_core.pfnCreateSamplerFeedbackUnorderedAccessView(f.hdevice, res(poisoned), res(o.texture2), dest);
        const HRESULT hr_poisoned_t = f.shell.device_error;
        f.shell.device_error = S_OK;
        g_core.pfnCreateSamplerFeedbackUnorderedAccessView(f.hdevice, res(o.texture), res(poisoned), dest);
        const HRESULT hr_poisoned_f = f.shell.device_error;
        f.shell.device_error = S_OK;
        g_core.pfnCreateSamplerFeedbackUnorderedAccessView(f.hdevice, res(foreign), res(o.texture2), dest);
        const HRESULT hr_foreign_t = f.shell.device_error;
        f.shell.device_error = S_OK;
        g_core.pfnCreateSamplerFeedbackUnorderedAccessView(f.hdevice, res(o.texture), res(foreign), dest);
        const HRESULT hr_foreign_f = f.shell.device_error;
        check(f.device.sf_uav_calls == calls_before && f.shell.device_errors == err0 + 5 &&
                  hr_zero_dest == E_INVALIDARG && hr_poisoned_t == E_INVALIDARG && hr_poisoned_f == E_INVALIDARG &&
                  hr_foreign_t == E_INVALIDARG && hr_foreign_f == E_INVALIDARG,
              "Profile F3c (D117): zero dest / poisoned / foreign handles report E_INVALIDARG, no engine call");

        // F4: L54 pfnResourceResolveSubresourceRegion encode/decode modes (4 and 5) and invalid mode 6.
        D3D12DDI_RECT rect{1, 2, 16, 16};
        // F4a: sampler_feedback_supported = false -> modes 4 and 5 report E_NOTIMPL, no engine call.
        f.context.sampler_feedback_supported = false;
        {
            ListBox& l = f.list();
            f.reset(l);
            const uint32_t lerr0 = f.shell.list_errors.load();
            const uint64_t lcalls0 = l.engine.calls.load();
            f.shell.list_error = S_OK;
            g_list.pfnResourceResolveSubresourceRegion(l.h, res(o.texture2), 0, 0, 0, res(o.texture), 0, &rect,
                                                       DXGI_FORMAT_R8_UINT,
                                                       D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073);
            const HRESULT hr4 = f.shell.list_error;
            f.shell.list_error = S_OK;
            g_list.pfnResourceResolveSubresourceRegion(l.h, res(o.texture2), 0, 0, 0, res(o.texture), 0, &rect,
                                                       DXGI_FORMAT_R8_UINT,
                                                       D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073);
            const HRESULT hr5 = f.shell.list_error;
            check(hr4 == E_NOTIMPL && hr5 == E_NOTIMPL && f.shell.list_errors == lerr0 + 2 &&
                      l.engine.calls.load() == lcalls0,
                  "Profile F4a (L54): encode/decode modes report E_NOTIMPL when sampler_feedback_supported is false");
            f.close(l);
        }
        // F4b: sampler_feedback_supported = true -> modes 4 and 5 forward on both direct and deferred-replay paths;
        // mode 6 always reports E_NOTIMPL.
        f.context.sampler_feedback_supported = true;
        auto record_sf_resolve = [&](ListBox& l) {
            f.reset(l);
            D3D12DDI_RECT r1{2, 3, 18, 20};
            g_list.pfnResourceResolveSubresourceRegion(l.h, res(o.texture2), 0, 4, 5, res(o.texture), 1, &r1,
                                                       DXGI_FORMAT_R8_UINT,
                                                       D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073);
            r1 = {99, 99, 99, 99};  // verify deferred replay deep-copied rect
            g_list.pfnResourceResolveSubresourceRegion(l.h, res(o.texture2), 1, 0, 0, res(o.texture), 0, nullptr,
                                                       DXGI_FORMAT_R8_UINT,
                                                       D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073);
            f.close(l);
            const std::string log = l.engine.log;
            const size_t pos = log.rfind("Close(");
            return pos == std::string::npos ? log : log.substr(0, pos);
        };
        const uint32_t lerr_before = f.shell.list_errors.load();
        ListBox& direct = f.list();
        const std::string direct_log = record_sf_resolve(direct);
        check(f.on(), "Profile F4b (L54): deferred replay policy on");
        ListBox& deferred = f.list();
        const std::string deferred_log = record_sf_resolve(deferred);
        check(f.off(), "Profile F4b (L54): deferred replay policy off");
        check(f.shell.list_errors == lerr_before &&
                  direct_log.find("ResolveSubresourceRegion(") != std::string::npos &&
                  direct_log == deferred_log && direct.engine.calls >= 3,
              "Profile F4b (L54): encode (4) & decode (5) forward identically on direct and deferred replay");

        // F4c: mode 6 always reports E_NOTIMPL even when sampler_feedback_supported is true.
        {
            ListBox& l = f.list();
            f.reset(l);
            const uint32_t lerr0 = f.shell.list_errors.load();
            const uint64_t lcalls0 = l.engine.calls.load();
            f.shell.list_error = S_OK;
            g_list.pfnResourceResolveSubresourceRegion(l.h, res(o.texture2), 0, 0, 0, res(o.texture), 0, nullptr,
                                                       DXGI_FORMAT_R8_UINT, static_cast<D3D12DDI_RESOLVE_MODE>(6));
            check(f.shell.list_error == E_NOTIMPL && f.shell.list_errors == lerr0 + 1 &&
                      l.engine.calls.load() == lcalls0,
                  "Profile F4c (L54): mode 6 always reports E_NOTIMPL without engine call");
            f.close(l);
        }
        check(!f.device.unexpected, "Profile F3/F4: no unexpected FakeDevice calls");
    }

    // 15. BD-455: CommandPool / CommandAllocator allocation-tag tracking across direct and deferred replay.
    {
        struct LiveBo {
            uint32_t tag;
            D3DKMT_HANDLE handle;
            uint64_t va;
            uint64_t bytes;
        };
        struct TagStore {
            std::mutex lock;
            std::vector<LiveBo> live;
            uint32_t next_handle = 0x50000001u;
            uint64_t next_va = 0x700000000ull;

            static uint32_t APIENTRY query_tag(void* ctx, uint32_t tag, InternalCapturedAllocation* out,
                                               uint32_t cap) {
                auto* st = static_cast<TagStore*>(ctx);
                if (!st || !tag) return 0u;
                std::lock_guard<std::mutex> hold(st->lock);
                uint32_t total = 0;
                for (const LiveBo& b : st->live) {
                    if (b.tag != tag) continue;
                    if (out && total < cap) out[total] = {b.handle, 0u, b.va, b.bytes};
                    ++total;
                }
                return total;
            }
            void allocate_chunk(uint64_t bytes = 81920ull) {
                std::lock_guard<std::mutex> hold(lock);
                const uint32_t tag = current_allocation_tag(this);
                if (!tag) return;
                live.push_back({tag, next_handle++, next_va, bytes});
                next_va += 0x40000ull;
            }
            void reset_keep_one(uint32_t tag) {
                std::lock_guard<std::mutex> hold(lock);
                bool kept = false;
                std::vector<LiveBo> next;
                for (const LiveBo& b : live) {
                    if (b.tag == tag) {
                        if (!kept) {
                            kept = true;
                            next.push_back(b);
                        }
                    } else {
                        next.push_back(b);
                    }
                }
                live.swap(next);
            }
            void destroy_all(uint32_t tag) {
                std::lock_guard<std::mutex> hold(lock);
                std::vector<LiveBo> next;
                for (const LiveBo& b : live) {
                    if (b.tag != tag) next.push_back(b);
                }
                live.swap(next);
            }
        } store{};

        struct PoolHookCtx {
            TagStore* store;
            uint32_t tag;
            static void on_list_event(void* ctx, const char* what) {
                auto* p = static_cast<PoolHookCtx*>(ctx);
                if (!std::strcmp(what, "Reset") || !std::strcmp(what, "WriteBufferImmediate"))
                    p->store->allocate_chunk(81920ull);
            }
            static void on_alloc_event(void* ctx, const char* what) {
                auto* p = static_cast<PoolHookCtx*>(ctx);
                if (!std::strcmp(what, "AllocatorReset")) p->store->reset_keep_one(p->tag);
                else if (!std::strcmp(what, "AllocatorRelease")) p->store->destroy_all(p->tag);
            }
        };

        Fixture f;
        check(set_allocation_tag_tls_hooks(&f.context, TagStore::query_tag, &store) == S_OK,
              "BD-455 replay: set_allocation_tag_tls_hooks installed before set_replay_policy");

        PoolBox poolA{}, poolB{};
        f.make_pool(poolA);
        f.make_pool(poolB);
        PoolHookCtx ctxA{&store, poolA.pool.alloc_tag};
        PoolHookCtx ctxB{&store, poolB.pool.alloc_tag};

        ListBox& listA = f.list();
        ListBox& listB = f.list();
        listA.engine.on_alloc_event = PoolHookCtx::on_list_event;
        listA.engine.on_alloc_event_ctx = &ctxA;
        listB.engine.on_alloc_event = PoolHookCtx::on_list_event;
        listB.engine.on_alloc_event_ctx = &ctxB;

        D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 wbi{0x100000ull, 0x42u};
        D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 wbi_mode = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;

        // Direct mode (replay OFF): Reset allocates 1 initial 80 KiB CS BO, 5x WBI grows to 6 BOs (480 KiB >= 64 KiB).
        f.reset(listA, &poolA);
        auto* allocA = static_cast<FakeAllocator*>(poolA.pool.allocators[D3D12_COMMAND_LIST_TYPE_DIRECT]);
        if (allocA) {
            allocA->on_alloc_event = PoolHookCtx::on_alloc_event;
            allocA->on_alloc_event_ctx = &ctxA;
        }
        for (int i = 0; i < 5; ++i) g_list.pfnWriteBufferImmediate(listA.h, 1, &wbi, &wbi_mode);
        f.close(listA);

        ObjectDebugAllocationInfo info{};
        HRESULT hr = object_debug_allocation_info(&f.context, {&poolA.pool, D3D12DDI_HT_0040_COMMAND_POOL}, &info);
        uint64_t total_bytes = 0;
        for (uint32_t i = 0; i < info.kmt_count; ++i) total_bytes += info.kmt[i].size;
        check(hr == S_OK && info.kmt_count == 6 && info.va_count == 6 && total_bytes == 6ull * 81920ull &&
                  total_bytes >= 65536ull,
              "BD-455 direct mode: Reset + 5x WBI grows 6 live CS BOs (480 KiB >= 64 KiB)");

        // ResetCommandPool compacts extra BOs down to 1 surviving primary BO (no stale destroyed handles).
        g_core.pfnResetCommandPool(f.hdevice, {&poolA.pool});
        hr = object_debug_allocation_info(&f.context, {&poolA.pool, D3D12DDI_HT_COMMAND_ALLOCATOR}, &info);
        check(hr == S_OK && info.kmt_count == 1 && info.va_count == 1 && info.kmt[0].size == 81920ull,
              "BD-455 ResetCommandPool: compacts destroyed BOs cleanly, 1 surviving BO reported");

        // Deferred replay ON: interleaved Pool A + Pool B recording on the SAME ring / worker thread.
        check(f.on(1, 1u << 20), "BD-455 replay: deferred replay policy on");
        const uint32_t errors_before = f.shell.device_errors.load();

        f.reset(listA, &poolA); // +1 BO for poolA (total 2)
        f.reset(listB, &poolB); // +1 BO for poolB (total 1)
        auto* allocB = static_cast<FakeAllocator*>(poolB.pool.allocators[D3D12_COMMAND_LIST_TYPE_DIRECT]);
        if (allocB) {
            allocB->on_alloc_event = PoolHookCtx::on_alloc_event;
            allocB->on_alloc_event_ctx = &ctxB;
        }
        for (int i = 0; i < 4; ++i) {
            g_list.pfnWriteBufferImmediate(listA.h, 1, &wbi, &wbi_mode); // +4 BOs on worker -> 6 total for A
            g_list.pfnWriteBufferImmediate(listB.h, 1, &wbi, &wbi_mode); // +4 BOs on worker -> 5 total for B
        }
        // Query while lists are STILL OPEN (open_lists > 0): quiet wait drains worker without invoking drained hook.
        const uint32_t drained_before_d91 = f.shell.drained.load();
        hr = object_debug_allocation_info(&f.context, {&poolA.pool, D3D12DDI_HT_0040_COMMAND_POOL}, &info);
        check(hr == S_OK && info.kmt_count == 6 && info.va_count == 6 &&
                  f.shell.drained.load() == drained_before_d91,
              "BD-455 replay ON (open list): worker-allocated CS BOs attributed to Pool A (6 BOs, 0 drained)");
        hr = object_debug_allocation_info(&f.context, {&poolB.pool, D3D12DDI_HT_0040_COMMAND_POOL}, &info);
        check(hr == S_OK && info.kmt_count == 5 && info.va_count == 5 &&
                  f.shell.drained.load() == drained_before_d91,
              "BD-455 replay ON (open list): interleaved Pool B isolated from Pool A (5 BOs, 0 drained)");

        // 2 more WBIs + CloseCommandList (NO manual drain), then immediate D91 query (closing[] quiet wait).
        g_list.pfnWriteBufferImmediate(listA.h, 1, &wbi, &wbi_mode);
        g_list.pfnWriteBufferImmediate(listA.h, 1, &wbi, &wbi_mode);
        g_list.pfnCloseCommandList(listA.h);
        g_list.pfnCloseCommandList(listB.h);
        hr = object_debug_allocation_info(&f.context, {&poolA.pool, D3D12DDI_HT_0040_COMMAND_POOL}, &info);
        check(hr == S_OK && info.kmt_count == 8 && info.va_count == 8 &&
                  f.shell.drained.load() == drained_before_d91 && f.shell.device_errors.load() == errors_before,
              "BD-455 replay ON (after Close): quiet closing wait sees all 8 BOs (got %u/%u, drained +%u)",
              info.kmt_count, info.va_count, f.shell.drained.load() - drained_before_d91);

        // Negative control: object_allocation never returns S_OK for CommandPool / CommandAllocator.
        D3DKMT_HANDLE res_h = 0x1234u;
        check(object_allocation(&f.context, {&poolA.pool, D3D12DDI_HT_0040_COMMAND_POOL}, &res_h) == E_INVALIDARG &&
                  res_h == 0,
              "BD-455 replay: object_allocation negative control leaves residency untouched");

        // Destroy pools: destroys remaining BOs and poisons records.
        g_core.pfnDestroyCommandPool(f.hdevice, {&poolA.pool});
        g_core.pfnDestroyCommandPool(f.hdevice, {&poolB.pool});
        check(object_debug_allocation_info(&f.context, {&poolA.pool, D3D12DDI_HT_0040_COMMAND_POOL}, &info) ==
                      E_INVALIDARG &&
                  store.live.empty(),
              "BD-455 DestroyCommandPool: frees all remaining tagged BOs and poisons record");

        check(f.off(), "BD-455 replay: deferred replay policy off");
        check(set_allocation_tag_tls_hooks(&f.context, nullptr, nullptr) == S_OK,
              "BD-455 replay: allocation tag hooks cleared");
    }

    // BD-485: 3D PLACED_FOOTPRINT -> PLACED_FOOTPRINT CopyTextureRegion (tight, explicit spitch/dpitch, and refusals).
    {
        Fixture f;
        Objects o(&f.context);
        ListBox& list = f.list();
        f.reset(list);
        list.engine.capture_copy_tex = true;

        auto at = [](ResourceRecord& r, UINT64 off) {
            D3D12DDIARG_BUFFER_PLACEMENT p{};
            p.BaseAddress.UMD = {D3D12DDI_HRESOURCE{&r}, off};
            return p;
        };
        auto reset_cap = [&] {
            list.engine.copy_tex_count = 0;
            f.shell.list_errors.store(0);
            f.shell.list_error.store(S_OK);
        };

        // Derived slice pitch for R32_UINT 8x4x3 with RowPitch=256 is 4 * 256 = 1024 bytes.
        constexpr UINT kW = 8, kH = 4, kD = 3, kRowPitch = 256, kDerived = 1024;
        constexpr UINT kSrcSlice = 1536; // padded (> 1024)
        constexpr UINT kDstSlice = 2048; // padded (> 1024)

        // 1. Tight 3D PLACED_FOOTPRINT -> PLACED_FOOTPRINT (spitch == 0, dpitch == 0): single engine CopyTextureRegion.
        reset_cap();
        {
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT tight{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                        kDerived};
            const D3D12DDIARG_PLACED_RESOURCE lr{D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &tight};
            const D3D12DDIARG_BUFFER_PLACEMENT dst = at(o.buffer2, 512), src = at(o.buffer, 256);
            const D3D12DDI_BOX box{1, 1, 1, 5, 3, 3};
            g_list.pfnCopyTextureRegion(list.h, &dst, lr, 2, 1, 1, &src, lr, &box);
            const bool ok = f.shell.list_errors.load() == 0 && list.engine.copy_tex_count == 1 &&
                            list.engine.copy_tex[0].dst.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
                            list.engine.copy_tex[0].src.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
                            list.engine.copy_tex[0].dst.PlacedFootprint.Offset == 512 &&
                            list.engine.copy_tex[0].src.PlacedFootprint.Offset == 256 &&
                            list.engine.copy_tex[0].dst.PlacedFootprint.Footprint.Depth == kD &&
                            list.engine.copy_tex[0].src.PlacedFootprint.Footprint.Depth == kD &&
                            list.engine.copy_tex[0].x == 2 && list.engine.copy_tex[0].y == 1 &&
                            list.engine.copy_tex[0].z == 1 && list.engine.copy_tex[0].has_box &&
                            list.engine.copy_tex[0].box.front == 1 && list.engine.copy_tex[0].box.back == 3;
            check(ok, "BD-485 copy_slices: tight 3D footprint->footprint forwards as single CopyTextureRegion");
        }

        // 2. Both explicit spitch and dpitch, full volume (no box): 3 per-slice calls with Depth=1, DstZ=0.
        reset_cap();
        {
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT src_l{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                        kSrcSlice};
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT dst_l{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                        kDstSlice};
            const D3D12DDIARG_BUFFER_PLACEMENT dst = at(o.buffer2, 1024), src = at(o.buffer, 512);
            g_list.pfnCopyTextureRegion(list.h, &dst, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &dst_l}, 0, 0, 0,
                                        &src, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &src_l}, nullptr);
            bool ok = f.shell.list_errors.load() == 0 && list.engine.copy_tex_count == kD;
            for (UINT i = 0; ok && i < kD; ++i) {
                const auto& c = list.engine.copy_tex[i];
                ok = c.dst.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
                     c.src.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
                     c.dst.PlacedFootprint.Offset == 1024ull + UINT64{i} * kDstSlice &&
                     c.src.PlacedFootprint.Offset == 512ull + UINT64{i} * kSrcSlice &&
                     c.dst.PlacedFootprint.Footprint.Depth == 1 && c.src.PlacedFootprint.Footprint.Depth == 1 &&
                     c.z == 0 && c.has_box && c.box.left == 0 && c.box.right == kW && c.box.top == 0 &&
                     c.box.bottom == kH && c.box.front == 0 && c.box.back == 1;
            }
            check(ok, "BD-485 copy_slices: explicit spitch+dpitch full 3D emits 3 per-slice calls");
        }

        // 3. Both explicit spitch and dpitch with sub-box Z=[1,3) and dst z=2.
        reset_cap();
        {
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT src_l{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                        kSrcSlice};
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT dst_l{DXGI_FORMAT_R32_UINT, kW, kH, 4, kRowPitch,
                                                                        kDstSlice};
            const D3D12DDIARG_BUFFER_PLACEMENT dst = at(o.buffer2, 0), src = at(o.buffer, 256);
            const D3D12DDI_BOX box{2, 1, 1, 6, 4, 3};
            g_list.pfnCopyTextureRegion(list.h, &dst, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &dst_l}, 1, 0, 2,
                                        &src, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &src_l}, &box);
            bool ok = f.shell.list_errors.load() == 0 && list.engine.copy_tex_count == 2;
            for (UINT k = 0; ok && k < 2; ++k) {
                const auto& c = list.engine.copy_tex[k];
                const UINT src_slice = 1 + k, dst_slice = 2 + k;
                ok = c.dst.PlacedFootprint.Offset == UINT64{dst_slice} * kDstSlice &&
                     c.src.PlacedFootprint.Offset == 256ull + UINT64{src_slice} * kSrcSlice &&
                     c.dst.PlacedFootprint.Footprint.Depth == 1 && c.src.PlacedFootprint.Footprint.Depth == 1 &&
                     c.x == 1 && c.y == 0 && c.z == 0 && c.has_box && c.box.left == 2 && c.box.right == 6 &&
                     c.box.top == 1 && c.box.bottom == 4 && c.box.front == 0 && c.box.back == 1;
            }
            check(ok, "BD-485 copy_slices: explicit spitch+dpitch with sub-box Z=[1,3) -> dst z=2");
        }

        // 4. Asymmetric: spitch padded + dpitch tight (uses derived dst slice pitch) and reverse.
        reset_cap();
        {
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT padded{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                         kSrcSlice};
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT tight{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                        kDerived};
            const D3D12DDIARG_BUFFER_PLACEMENT dst = at(o.buffer2, 0), src = at(o.buffer, 0);
            g_list.pfnCopyTextureRegion(list.h, &dst, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &tight}, 0, 0, 0,
                                        &src, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &padded}, nullptr);
            bool ok = f.shell.list_errors.load() == 0 && list.engine.copy_tex_count == kD;
            for (UINT i = 0; ok && i < kD; ++i) {
                const auto& c = list.engine.copy_tex[i];
                ok = c.dst.PlacedFootprint.Offset == UINT64{i} * kDerived &&
                     c.src.PlacedFootprint.Offset == UINT64{i} * kSrcSlice &&
                     c.dst.PlacedFootprint.Footprint.Depth == 1 && c.src.PlacedFootprint.Footprint.Depth == 1 &&
                     c.z == 0;
            }
            check(ok, "BD-485 copy_slices: padded src + tight dst advances dst by derived slice pitch");
        }
        reset_cap();
        {
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT padded{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                         kDstSlice};
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT tight{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                        kDerived};
            const D3D12DDIARG_BUFFER_PLACEMENT dst = at(o.buffer2, 0), src = at(o.buffer, 0);
            g_list.pfnCopyTextureRegion(list.h, &dst, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &padded}, 0, 0, 0,
                                        &src, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &tight}, nullptr);
            bool ok = f.shell.list_errors.load() == 0 && list.engine.copy_tex_count == kD;
            for (UINT i = 0; ok && i < kD; ++i) {
                const auto& c = list.engine.copy_tex[i];
                ok = c.dst.PlacedFootprint.Offset == UINT64{i} * kDstSlice &&
                     c.src.PlacedFootprint.Offset == UINT64{i} * kDerived &&
                     c.dst.PlacedFootprint.Footprint.Depth == 1 && c.src.PlacedFootprint.Footprint.Depth == 1 &&
                     c.z == 0;
            }
            check(ok, "BD-485 copy_slices: tight src + padded dst advances src by derived slice pitch");
        }

        // 5. Negative controls: UINT64 offset overflow, UINT32 z overflow, and undersized SlicePitch.
        reset_cap();
        {
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT padded{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                         kDstSlice};
            const D3D12DDIARG_BUFFER_PLACEMENT dst = at(o.buffer2, UINT64_MAX - 1024ull);
            const D3D12DDIARG_BUFFER_PLACEMENT src = at(o.buffer, 0);
            g_list.pfnCopyTextureRegion(list.h, &dst, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &padded}, 0, 0, 0,
                                        &src, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &padded}, nullptr);
            check(f.shell.list_errors.load() == 1 && f.shell.list_error.load() == E_INVALIDARG &&
                      list.engine.copy_tex_count == 0,
                  "BD-485 copy_slices negative control: UINT64 dst offset overflow refused with E_INVALIDARG");
        }
        reset_cap();
        {
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT padded{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                         kDstSlice};
            const D3D12DDIARG_BUFFER_PLACEMENT dst = at(o.buffer2, 0), src = at(o.buffer, 0);
            g_list.pfnCopyTextureRegion(list.h, &dst, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &padded}, 0, 0,
                                        UINT32_MAX, &src, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &padded},
                                        nullptr);
            check(f.shell.list_errors.load() == 1 && f.shell.list_error.load() == E_INVALIDARG &&
                      list.engine.copy_tex_count == 0,
                  "BD-485 copy_slices negative control: UINT32 dst z overflow refused with E_INVALIDARG");
        }
        reset_cap();
        {
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT bad_pitch{DXGI_FORMAT_R32_UINT, kW, kH, kD, kRowPitch,
                                                                            kDerived - 256};
            const D3D12DDIARG_BUFFER_PLACEMENT dst = at(o.buffer2, 0), src = at(o.buffer, 0);
            g_list.pfnCopyTextureRegion(list.h, &dst, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &bad_pitch}, 0,
                                        0, 0, &src, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &bad_pitch},
                                        nullptr);
            check(f.shell.list_errors.load() == 1 && f.shell.list_error.load() == E_NOTIMPL &&
                      list.engine.copy_tex_count == 0,
                  "BD-485 copy_slices negative control: SlicePitch < derived refused with E_NOTIMPL");
        }

        f.close(list);
    }

    // Cluster B (copy-only D32_FLOAT / D16_UNORM ENGINE LAYOUT): creator + opener S26R round-trip and
    // CopyTextureRegion PLACED_FOOTPRINT format rewrite (D32_FLOAT -> R32_FLOAT, D16_UNORM -> R16_UNORM).
    {
        struct Case {
            const char* name;
            DXGI_FORMAT api_fmt;
            DXGI_FORMAT storage_fmt;
            uint32_t vk_fmt;
            UINT w, h;
            UINT16 mips, slices;
            UINT row_pitch;
        };
        const Case cases[] = {
            {"D32_FLOAT array", DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT, 100u, 64, 32, 2, 3, 256},
            {"D16_UNORM single", DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_UNORM, 70u, 32, 16, 1, 1, 256},
        };

        Fixture f;
        DepthEngineLayoutHarness h{};
        DepthEngineLayoutHarness::s_active = &h;
        f.context.mode = MemoryMode::RuntimeBacked;
        f.context.identity.known = true;
        for (uint8_t i = 0; i < 16; ++i) {
            f.context.identity.device_uuid[i] = static_cast<uint8_t>(0x10u + i);
            f.context.identity.driver_uuid[i] = static_cast<uint8_t>(0xA0u + i);
        }
        f.context.funcs.CreateHeapFromMemory = DepthEngineLayoutHarness::heap_from_mem;
        f.context.funcs.QueryLinearImageLayouts = DepthEngineLayoutHarness::query_linear;
        f.context.funcs.CreateLinearPlacedResource2 = DepthEngineLayoutHarness::place_linear;
        f.context.hooks.allocate_memory = DepthEngineLayoutHarness::alloc_mem;
        f.context.hooks.adopt_memory = DepthEngineLayoutHarness::adopt_mem;
        f.context.hooks.free_memory = DepthEngineLayoutHarness::free_mem;

        Objects o(&f.context);
        ListBox& list = f.list();
        f.reset(list);
        list.engine.capture_copy_tex = true;

        for (const Case& tc : cases) {
            D3D12DDIARG_CREATEHEAP_0001 hd{};
            hd.ByteSize = 65536;
            hd.Alignment = 0;
            hd.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
            hd.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
            hd.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
            hd.CreationNodeMask = 1;
            hd.VisibleNodeMask = 1;

            D3D12DDIARG_CREATERESOURCE_0088 rd{};
            rd.ResourceType = D3D12DDI_RT_TEXTURE2D;
            rd.Width = tc.w;
            rd.Height = tc.h;
            rd.DepthOrArraySize = tc.slices;
            rd.MipLevels = tc.mips;
            rd.Format = tc.api_fmt;
            rd.SampleDesc = {1, 0};
            rd.Layout = D3D12DDI_TL_UNDEFINED;
            rd.Flags = D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS;
            rd.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_COMMON;

            HeapRecord creator_heap{};
            ResourceRecord creator_res{};
            const HRESULT chr = g_core.pfnCreateHeapAndResource(
                f.hdevice, &hd, D3D12DDI_HHEAP{&creator_heap}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x1111)},
                &rd, nullptr, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&creator_res});
            const bool creator_ok = chr == S_OK &&
                                    h.last_alloc_flags == (kMemoryDedicated | kMemoryEngineLayout) &&
                                    h.last_el_bytes == sizeof(BC250_SHARED_RESOURCE) &&
                                    h.last_s26r.Format == static_cast<uint32_t>(tc.api_fmt) &&
                                    h.last_s26r.VkFormat == tc.vk_fmt &&
                                    h.last_query_fmt == tc.storage_fmt && h.last_place_fmt == tc.storage_fmt &&
                                    creator_res.desc.Format == tc.api_fmt && creator_res.engine_layout_depth_as_color;
            check(creator_ok, "Cluster B engine_layout creator (%s): S26R.Format=%u VkFormat=%u storage_fmt=%u",
                  tc.name, h.last_s26r.Format, h.last_s26r.VkFormat, static_cast<unsigned>(h.last_place_fmt));

            // Opener round-trip using creator's S26R + BC2A allocation blob.
            struct bc250_umd_alloc_private bc2a{};
            const int bc2a_ok = Bc250SharedResourceAllocInit(&bc2a, &h.last_s26r);
            D3DDDI_OPENALLOCATIONINFO open_alloc{};
            open_alloc.hAllocation = 0x5555u;
            open_alloc.pPrivateDriverData = &bc2a;
            open_alloc.PrivateDriverDataSize = sizeof(bc2a);
            D3D12DDIARG_OPENHEAP_0003 oh{};
            oh.NumAllocations = 1;
            oh.pOpenAllocationInfo = &open_alloc;
            oh.pPrivateDriverData = &h.last_s26r;
            oh.PrivateDriverDataSize = sizeof(h.last_s26r);
            oh.InitialResourceState = D3D12DDI_RESOURCE_STATE_COMMON;

            h.last_query_fmt = DXGI_FORMAT_UNKNOWN;
            h.last_place_fmt = DXGI_FORMAT_UNKNOWN;
            HeapRecord opener_heap{};
            ResourceRecord opener_res{};
            const HRESULT ohr = g_core.pfnOpenHeapAndResource(
                f.hdevice, &oh, D3D12DDI_HHEAP{&opener_heap}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x2222)},
                D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&opener_res});
            const bool opener_ok = bc2a_ok == 1 && ohr == S_OK &&
                                   h.last_query_fmt == tc.storage_fmt && h.last_place_fmt == tc.storage_fmt &&
                                   opener_res.desc.Format == tc.api_fmt && opener_res.engine_layout_depth_as_color;
            check(opener_ok, "Cluster B engine_layout opener (%s): S26R match S_OK, storage_fmt=%u", tc.name,
                  static_cast<unsigned>(h.last_place_fmt));

            // CopyTextureRegion footprint format rewrite: upload (footprint -> creator) & readback (opener -> footprint).
            auto place_buf = [](ResourceRecord& r, UINT64 offset) {
                D3D12DDIARG_BUFFER_PLACEMENT p{};
                p.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&r};
                p.BaseAddress.UMD.Offset = offset;
                return p;
            };
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT fp_layout{tc.api_fmt, tc.w, tc.h, 1, tc.row_pitch,
                                                                            tc.row_pitch * tc.h};
            list.engine.copy_tex_count = 0;
            const D3D12DDIARG_BUFFER_PLACEMENT dst_sub = place_buf(creator_res, 0);
            const D3D12DDIARG_BUFFER_PLACEMENT src_fp = place_buf(o.buffer, 0);
            g_list.pfnCopyTextureRegion(list.h, &dst_sub, {D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr}, 0, 0, 0,
                                        &src_fp, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &fp_layout}, nullptr);
            const bool up_ok = list.engine.copy_tex_count == 1 &&
                               list.engine.copy_tex[0].src.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
                               list.engine.copy_tex[0].src.PlacedFootprint.Footprint.Format == tc.storage_fmt;
            check(up_ok, "Cluster B CopyTextureRegion upload (%s): footprint format rewritten to %u", tc.name,
                  static_cast<unsigned>(tc.storage_fmt));

            list.engine.copy_tex_count = 0;
            const D3D12DDIARG_BUFFER_PLACEMENT dst_fp = place_buf(o.buffer2, 0);
            const D3D12DDIARG_BUFFER_PLACEMENT src_sub = place_buf(opener_res, 0);
            g_list.pfnCopyTextureRegion(list.h, &dst_fp, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &fp_layout},
                                        0, 0, 0, &src_sub, {D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr}, nullptr);
            const bool down_ok = list.engine.copy_tex_count == 1 &&
                                 list.engine.copy_tex[0].dst.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
                                 list.engine.copy_tex[0].dst.PlacedFootprint.Footprint.Format == tc.storage_fmt;
            check(down_ok, "Cluster B CopyTextureRegion readback (%s): footprint format rewritten to %u", tc.name,
                  static_cast<unsigned>(tc.storage_fmt));

            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&opener_heap}, D3D12DDI_HRESOURCE{&opener_res});
            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&creator_heap}, D3D12DDI_HRESOURCE{&creator_res});
        }

        // Negative control: CopyTextureRegion to a normal (non-engine_layout_depth_as_color) D32_FLOAT texture
        // leaves the footprint format as DXGI_FORMAT_D32_FLOAT.
        {
            o.texture.desc.Format = DXGI_FORMAT_D32_FLOAT;
            o.texture.engine_layout_depth_as_color = false;
            list.engine.copy_tex_count = 0;
            D3D12DDIARG_BUFFER_PLACEMENT dst_sub{}, src_fp{};
            dst_sub.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&o.texture};
            src_fp.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&o.buffer};
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT fp_layout{DXGI_FORMAT_D32_FLOAT, 32, 16, 1, 256,
                                                                            4096};
            g_list.pfnCopyTextureRegion(list.h, &dst_sub, {D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr}, 0, 0, 0,
                                        &src_fp, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &fp_layout}, nullptr);
            const bool neg_ok = list.engine.copy_tex_count == 1 &&
                                list.engine.copy_tex[0].src.PlacedFootprint.Footprint.Format == DXGI_FORMAT_D32_FLOAT;
            check(neg_ok, "Cluster B negative control: normal D32_FLOAT resource keeps D32_FLOAT footprint format");
        }

        f.close(list);
        f.context.hooks.allocate_memory = nullptr;
        f.context.hooks.adopt_memory = nullptr;
        f.context.hooks.free_memory = nullptr;
        DepthEngineLayoutHarness::s_active = nullptr;
    }

    // 25. BD-496: state objects - EXISTING_COLLECTION with NumExports != 0, empty COLLECTION / RTPSO and
    //     AddToStateObject growth, inherited subobject materialization for local exports (surviving DDI root
    //     signature and parent destruction + empty_local_root_signature interaction), and NULL root signatures.
    {
        Fixture f;
        f.context.device5 = static_cast<ID3D12Device5*>(&f.device);
        f.context.device7 = static_cast<ID3D12Device7*>(&f.device);
        f.context.raytracing = true;

        auto alloc_so = [&]() {
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 dummy{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 0, nullptr};
            const SIZE_T sz = g_core.pfnCalcPrivateStateObjectSize(f.hdevice, &dummy);
            return std::vector<std::max_align_t>(sz / sizeof(std::max_align_t) + 1);
        };
        auto create_rs = [&](Thing& backing, std::vector<std::max_align_t>& mem, D3D12DDI_ROOT_SIGNATURE_FLAGS flags) {
            D3D12DDI_ROOT_SIGNATURE_0013 desc{0, nullptr, 0, nullptr, flags};
            D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 args{};
            args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1;
            args.pRootSignature_1_1 = &desc;
            const SIZE_T sz = g_core.pfnCalcPrivateRootSignatureSize(f.hdevice, &args);
            mem.assign(sz / sizeof(std::max_align_t) + 1, std::max_align_t{});
            f.device.next_root_signature = &backing;
            return g_core.pfnCreateRootSignature(f.hdevice, &args, D3D12DDI_HROOTSIGNATURE{mem.data()});
        };
        auto find_assoc = [&](D3D12_STATE_SUBOBJECT_TYPE type, const void* root) -> const FakeDevice::CapturedAssoc* {
            for (const auto& a : f.device.last_so.associations)
                if (a.type == type && (!root || a.root == root)) return &a;
            return nullptr;
        };

        const auto live0 = f.context.live.load();
        Thing g1_engine, l1_engine;
        g1_engine.id = 901;
        l1_engine.id = 902;
        std::vector<std::max_align_t> g1_mem, l1_mem;
        const HRESULT hr_g1 = create_rs(g1_engine, g1_mem, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE);
        const HRESULT hr_l1 = create_rs(l1_engine, l1_mem, D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE);
        check(hr_g1 == S_OK && hr_l1 == S_OK && g1_engine.refs.load() == 2 && l1_engine.refs.load() == 2,
              "BD-496 setup: two distinct root signatures created");

        // 25a. Empty COLLECTION and empty RAYTRACING_PIPELINE (0 subobjects, and with empty summary), plus
        //      AddToStateObject growing an empty ALLOW_STATE_OBJECT_ADDITIONS RTPSO.
        {
            auto mem_ec = alloc_so(), mem_ep = alloc_so(), mem_ep2 = alloc_so(), mem_grow = alloc_so();
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 empty_col{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 0, nullptr};
            const HRESULT hr_ec =
                g_core.pfnCreateStateObject(f.hdevice, &empty_col, D3D12DDI_HSTATEOBJECT_0054{mem_ec.data()}, {});
            const bool ec_ok = hr_ec == S_OK && f.device.last_so.type == D3D12_STATE_OBJECT_TYPE_COLLECTION &&
                               f.device.last_so.num_subobjects == 0 && f.device.last_so.raw_subobjects == nullptr;

            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 empty_pipe{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 0,
                                                                  nullptr};
            const HRESULT hr_ep =
                g_core.pfnCreateStateObject(f.hdevice, &empty_pipe, D3D12DDI_HSTATEOBJECT_0054{mem_ep.data()}, {});
            const bool ep_ok = hr_ep == S_OK && f.device.last_so.type == D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE &&
                               f.device.last_so.num_subobjects == 0 && f.device.last_so.raw_subobjects == nullptr;

            const D3D12DDI_STATE_OBJECT_CONFIG_0054 add_cfg{D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS};
            const D3D12DDI_FUNCTION_SUMMARY_0054 empty_sum{0, nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 ep2_subs[2] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &add_cfg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &empty_sum},
            };
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 empty_add_pipe{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 2,
                                                                      ep2_subs};
            const HRESULT hr_ep2 =
                g_core.pfnCreateStateObject(f.hdevice, &empty_add_pipe, D3D12DDI_HSTATEOBJECT_0054{mem_ep2.data()}, {});
            const bool ep2_ok = hr_ep2 == S_OK && f.device.last_so.num_subobjects == 1 &&
                                f.device.last_so.configs.size() == 1 &&
                                f.device.last_so.configs[0] == D3D12_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;

            // Grow the empty ALLOW_STATE_OBJECT_ADDITIONS RTPSO with a hit group and pipeline config (no config subobject
            // -> engine-ddi synthesizes ALLOW_STATE_OBJECT_ADDITIONS).
            const D3D12DDI_HIT_GROUP_DESC_0054 hg{L"HG_grown", D3D12DDI_HIT_GROUP_TYPE_TRIANGLES, nullptr, L"chs",
                                                  nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pcfg{1, D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 grow_subs[2] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &hg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pcfg},
            };
            const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 grow_args{
                D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 2, grow_subs,
                D3D12DDI_HSTATEOBJECT_0054{mem_ep2.data()}};
            const HRESULT hr_grow =
                g_core.pfnAddToStateObject(f.hdevice, &grow_args, D3D12DDI_HSTATEOBJECT_0054{mem_grow.data()}, {});
            const bool grow_ok = hr_grow == S_OK && f.device.last_so.is_addition && f.device.last_so.parent != nullptr &&
                                 f.device.last_so.configs.size() == 1 &&
                                 f.device.last_so.configs[0] == D3D12_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;

            check(ec_ok && ep_ok && ep2_ok && grow_ok,
                  "BD-496 25a: empty COLLECTION (%d), empty RTPSO (%d), empty ALLOW_ADDITIONS RTPSO (%d), and "
                  "AddToStateObject growth (%d)",
                  ec_ok, ep_ok, ep2_ok, grow_ok);
            // Agility 1.621 DebugBreak state object flags. 0x80 and 0x100 forward cleanly. The conflict
            // 0x80|0x100 is refused.
            {
                auto mem_db1 = alloc_so(), mem_db2 = alloc_so(), mem_db_bad = alloc_so();
                const D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg_brk{static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(
                    native12::sm610::kStateObjectFlagDebugBreakAlwaysBreak)};
                const D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg_nop{static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(
                    native12::sm610::kStateObjectFlagDebugBreakForceNop)};
                const D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg_both{static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(
                    native12::sm610::kStateObjectFlagDebugBreakMask)};
                const D3D12DDI_STATE_SUBOBJECT_0054 sub_brk{D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_brk};
                const D3D12DDI_STATE_SUBOBJECT_0054 sub_nop{D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_nop};
                const D3D12DDI_STATE_SUBOBJECT_0054 sub_both{D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_both};
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 a_brk{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 1, &sub_brk};
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 a_nop{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 1, &sub_nop};
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 a_both{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 1, &sub_both};
                const HRESULT hr1 = g_core.pfnCreateStateObject(f.hdevice, &a_brk, D3D12DDI_HSTATEOBJECT_0054{mem_db1.data()}, {});
                const bool ok1 = hr1 == S_OK && f.device.last_so.configs.size() == 1 &&
                                 f.device.last_so.configs[0] == native12::sm610::kStateObjectFlagDebugBreakAlwaysBreak;
                const HRESULT hr2 = g_core.pfnCreateStateObject(f.hdevice, &a_nop, D3D12DDI_HSTATEOBJECT_0054{mem_db2.data()}, {});
                const bool ok2 = hr2 == S_OK && f.device.last_so.configs.size() == 1 &&
                                 f.device.last_so.configs[0] == native12::sm610::kStateObjectFlagDebugBreakForceNop;
                const uint32_t before_bad = f.device.state_objects.load();
                const HRESULT hr_bad = g_core.pfnCreateStateObject(f.hdevice, &a_both, D3D12DDI_HSTATEOBJECT_0054{mem_db_bad.data()}, {});
                const bool ok_bad = FAILED(hr_bad) && f.device.state_objects.load() == before_bad;
                // Multi-config conflict: subobject 0 has ALWAYS_BREAK (0x80) and subobject 1 has FORCE_NOP (0x100).
                auto mem_db_multi = alloc_so();
                const D3D12DDI_STATE_SUBOBJECT_0054 multi_subs[2] = {sub_brk, sub_nop};
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 a_multi{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 2, multi_subs};
                const HRESULT hr_multi =
                    g_core.pfnCreateStateObject(f.hdevice, &a_multi, D3D12DDI_HSTATEOBJECT_0054{mem_db_multi.data()}, {});
                const bool ok_multi = FAILED(hr_multi) && f.device.state_objects.load() == before_bad;
                check(ok1 && ok2 && ok_bad && ok_multi,
                      "Agility 1.621 DebugBreak SO flags: ALWAYS_BREAK (0x80) %d, FORCE_NOP (0x100) %d, "
                      "single-config conflict refused %d, multi-config conflict refused %d",
                      ok1, ok2, ok_bad, ok_multi);
                if (hr2 == S_OK) g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_db2.data()});
                if (hr1 == S_OK) g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_db1.data()});
            }
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_grow.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_ep2.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_ep.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_ec.data()});
        }

        // 25b. NULL global & local root signatures admitted; non-null invalid/dead handles still refused.
        {
            auto mem_null = alloc_so(), mem_bad = alloc_so();
            const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 null_g{D3D12DDI_HROOTSIGNATURE{nullptr}};
            const D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 null_l{D3D12DDI_HROOTSIGNATURE{nullptr}};
            const D3D12DDI_STATE_SUBOBJECT_0054 subs[2] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &null_g},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &null_l},
            };
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 2, subs};
            const HRESULT hr_null =
                g_core.pfnCreateStateObject(f.hdevice, &args, D3D12DDI_HSTATEOBJECT_0054{mem_null.data()}, {});
            const bool null_ok = hr_null == S_OK && f.device.last_so.globals.size() == 1 &&
                                 f.device.last_so.globals[0] == nullptr && f.device.last_so.locals.size() == 1 &&
                                 f.device.last_so.locals[0] == nullptr;

            // Create and destroy a root signature, then pass its dead non-null handle -> refused before engine.
            Thing dead_engine;
            dead_engine.id = 903;
            std::vector<std::max_align_t> dead_mem;
            const HRESULT hr_dead_rs = create_rs(dead_engine, dead_mem, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE);
            g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{dead_mem.data()});
            const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 dead_g{D3D12DDI_HROOTSIGNATURE{dead_mem.data()}};
            const D3D12DDI_STATE_SUBOBJECT_0054 bad_g_sub{D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &dead_g};
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 bad_g_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 1, &bad_g_sub};
            const uint32_t before = f.device.state_objects.load();
            const HRESULT hr_bad_g =
                g_core.pfnCreateStateObject(f.hdevice, &bad_g_args, D3D12DDI_HSTATEOBJECT_0054{mem_bad.data()}, {});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_bad.data()});
            const D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 dead_l{D3D12DDI_HROOTSIGNATURE{dead_mem.data()}};
            const D3D12DDI_STATE_SUBOBJECT_0054 bad_l_sub{D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &dead_l};
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 bad_l_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 1, &bad_l_sub};
            const HRESULT hr_bad_l =
                g_core.pfnCreateStateObject(f.hdevice, &bad_l_args, D3D12DDI_HSTATEOBJECT_0054{mem_bad.data()}, {});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_bad.data()});
            const bool bad_refused = hr_dead_rs == S_OK && hr_bad_g == E_OUTOFMEMORY && hr_bad_l == E_OUTOFMEMORY &&
                                     f.device.state_objects.load() == before && dead_engine.refs.load() == 1;

            check(null_ok && bad_refused,
                  "BD-496 25b: NULL global/local root signatures forwarded as nullptr (%d); dead non-null handles "
                  "refused before engine (%d)",
                  null_ok, bad_refused);
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_null.data()});
        }

        // 25c. EXISTING_COLLECTION with NumExports > 0: filtering, renaming, hit-group import with component shader
        //      in summary, pure collection link materializing 0 subobjects/associations, and invalid list refusals.
        {
            auto mem_col = alloc_so(), mem_filt = alloc_so(), mem_ren = alloc_so(), mem_ren2 = alloc_so(),
                 mem_hg = alloc_so(), mem_bad = alloc_so();
            const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 g1{D3D12DDI_HROOTSIGNATURE{g1_mem.data()}};
            const D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 l1{D3D12DDI_HROOTSIGNATURE{l1_mem.data()}};
            const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 sc{16, 8};
            const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pc{2, D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE};
            const D3D12DDI_HIT_GROUP_DESC_0054 hg{L"HitGroupA", D3D12DDI_HIT_GROUP_TYPE_TRIANGLES, nullptr,
                                                  L"ClosestA", nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_HIT_GROUP_DESC_0054 dummy_rgs{L"RaygenA", D3D12DDI_HIT_GROUP_TYPE_TRIANGLES, nullptr,
                                                         nullptr, nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_HIT_GROUP_DESC_0054 dummy_chs{L"ClosestA", D3D12DDI_HIT_GROUP_TYPE_TRIANGLES, nullptr,
                                                         nullptr, nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 col_nodes[2]{};
            D3D12DDI_FUNCTION_SUMMARY_0054 col_sum{2, col_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 col_subs[8] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &g1},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &l1},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &sc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &hg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &dummy_rgs},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &dummy_chs},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &col_sum},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* rgs_assoc[3] = {&col_subs[0], &col_subs[2], &col_subs[3]};
            const D3D12DDI_STATE_SUBOBJECT_0054* chs_assoc[4] = {&col_subs[0], &col_subs[1], &col_subs[2], &col_subs[3]};
            col_nodes[0] = {L"RaygenA", L"\x01?RaygenA@@YAXXZ", 3, rgs_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            col_nodes[1] = {L"ClosestA", L"\x01?ClosestA@@YAXXZ", 4, chs_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 col_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 8, col_subs};
            const HRESULT hr_col =
                g_core.pfnCreateStateObject(f.hdevice, &col_args, D3D12DDI_HSTATEOBJECT_0054{mem_col.data()}, {});

            // Filtering: import only RaygenA.
            D3D12DDI_EXPORT_DESC_0054 filt_exp{L"RaygenA", nullptr, D3D12DDI_EXPORT_FLAG_NONE};
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 filt_ec{D3D12DDI_HSTATEOBJECT_0054{mem_col.data()}, 1,
                                                                 &filt_exp};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 filt_node = col_nodes[0];
            D3D12DDI_FUNCTION_SUMMARY_0054 filt_sum{1, &filt_node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 filt_subs[3] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &filt_ec},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &filt_sum},
            };
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 filt_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3,
                                                                 filt_subs};
            const HRESULT hr_filt =
                g_core.pfnCreateStateObject(f.hdevice, &filt_args, D3D12DDI_HSTATEOBJECT_0054{mem_filt.data()}, {});
            const bool filt_ok = hr_filt == S_OK && f.device.last_so.imports.size() == 1 &&
                                 f.device.last_so.imports[0].exports.size() == 1 &&
                                 f.device.last_so.imports[0].exports[0].first == L"RaygenA" &&
                                 f.device.last_so.imports[0].exports[0].second.empty() &&
                                 f.device.last_so.associations.empty() && f.device.last_so.locals.empty();

            // Renaming: import RaygenA as RaygenRenamed into a COLLECTION, then link that collection whole.
            D3D12DDI_EXPORT_DESC_0054 ren_exp{L"RaygenRenamed", L"RaygenA", D3D12DDI_EXPORT_FLAG_NONE};
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ren_ec{D3D12DDI_HSTATEOBJECT_0054{mem_col.data()}, 1,
                                                                &ren_exp};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 ren_node{L"RaygenRenamed", nullptr, 3, rgs_assoc,
                                                         D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            D3D12DDI_FUNCTION_SUMMARY_0054 ren_sum{1, &ren_node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 ren_subs[2] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ren_ec},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &ren_sum},
            };
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 ren_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 2, ren_subs};
            const HRESULT hr_ren =
                g_core.pfnCreateStateObject(f.hdevice, &ren_args, D3D12DDI_HSTATEOBJECT_0054{mem_ren.data()}, {});
            const bool ren_ok = hr_ren == S_OK && f.device.last_so.imports.size() == 1 &&
                                f.device.last_so.imports[0].exports.size() == 1 &&
                                f.device.last_so.imports[0].exports[0].first == L"RaygenRenamed" &&
                                f.device.last_so.imports[0].exports[0].second == L"RaygenA" &&
                                f.device.last_so.associations.empty();
            // Verify mem_ren exposes RaygenRenamed (not RaygenA) to a downstream importer.
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ren2_ec{D3D12DDI_HSTATEOBJECT_0054{mem_ren.data()}, 0, nullptr};
            const D3D12DDI_STATE_SUBOBJECT_0054 ren2_subs[2] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ren2_ec},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &ren_sum},
            };
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 ren2_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 2,
                                                                 ren2_subs};
            const HRESULT hr_ren2 =
                g_core.pfnCreateStateObject(f.hdevice, &ren2_args, D3D12DDI_HSTATEOBJECT_0054{mem_ren2.data()}, {});

            // Hit-group import with internal component shader ClosestA listed in SHADER_EXPORT_SUMMARY.
            D3D12DDI_EXPORT_DESC_0054 hg_exp{L"HitGroupA", nullptr, D3D12DDI_EXPORT_FLAG_NONE};
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 hg_ec{D3D12DDI_HSTATEOBJECT_0054{mem_col.data()}, 1, &hg_exp};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 hg_node = col_nodes[1]; // ClosestA (component shader of HitGroupA)
            D3D12DDI_FUNCTION_SUMMARY_0054 hg_sum{1, &hg_node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 hg_subs[3] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &hg_ec},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &hg_sum},
            };
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 hg_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3,
                                                               hg_subs};
            const HRESULT hr_hg =
                g_core.pfnCreateStateObject(f.hdevice, &hg_args, D3D12DDI_HSTATEOBJECT_0054{mem_hg.data()}, {});
            const bool hg_ok = hr_hg == S_OK && f.device.last_so.imports.size() == 1 &&
                               f.device.last_so.imports[0].exports.size() == 1 &&
                               f.device.last_so.imports[0].exports[0].first == L"HitGroupA" &&
                               f.device.last_so.associations.empty() && f.device.last_so.locals.empty();

            // Invalid EXISTING_COLLECTION export lists refused before the engine.
            const uint32_t before = f.device.state_objects.load();
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 bad_null_arr{D3D12DDI_HSTATEOBJECT_0054{mem_col.data()}, 1,
                                                                      nullptr};
            D3D12DDI_EXPORT_DESC_0054 bad_null_name_exp{nullptr, nullptr, D3D12DDI_EXPORT_FLAG_NONE};
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 bad_null_name{D3D12DDI_HSTATEOBJECT_0054{mem_col.data()}, 1,
                                                                       &bad_null_name_exp};
            const D3D12DDI_STATE_SUBOBJECT_0054 bad1{D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &bad_null_arr};
            const D3D12DDI_STATE_SUBOBJECT_0054 bad2{D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &bad_null_name};
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 bad1_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 1, &bad1};
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 bad2_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 1, &bad2};
            const HRESULT hr_b1 =
                g_core.pfnCreateStateObject(f.hdevice, &bad1_args, D3D12DDI_HSTATEOBJECT_0054{mem_bad.data()}, {});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_bad.data()});
            const HRESULT hr_b2 =
                g_core.pfnCreateStateObject(f.hdevice, &bad2_args, D3D12DDI_HSTATEOBJECT_0054{mem_bad.data()}, {});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_bad.data()});
            const bool bad_ec_ok = hr_b1 == E_OUTOFMEMORY && hr_b2 == E_OUTOFMEMORY &&
                                   f.device.state_objects.load() == before;

            check(hr_col == S_OK && filt_ok && ren_ok && hr_ren2 == S_OK && hg_ok && bad_ec_ok,
                  "BD-496 25c: EXISTING_COLLECTION NumExports > 0: filter (%d), rename (%d -> %d), hit-group + "
                  "component summary (%d), invalid lists refused (%d)",
                  filt_ok, ren_ok, hr_ren2 == S_OK, hg_ok, bad_ec_ok);

            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_hg.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_ren2.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_ren.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_filt.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_col.data()});
        }

        // 25d. Inherited subobject materialization for local exports: survives destroying original DDI root signatures
        //      and parent state object, deduplicates materialized subobjects, and triggers empty_local_root_signature
        //      when a materialized local root signature coexists with an unassociated local export.
        {
            auto mem_parent = alloc_so(), mem_add1 = alloc_so(), mem_add2 = alloc_so();
            const D3D12DDI_STATE_OBJECT_CONFIG_0054 add_cfg{D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS};
            const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 g1{D3D12DDI_HROOTSIGNATURE{g1_mem.data()}};
            const D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 l1{D3D12DDI_HROOTSIGNATURE{l1_mem.data()}};
            const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 sc{24, 12};
            const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pc{3, D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE};
            const D3D12DDI_HIT_GROUP_DESC_0054 base_hg{L"BaseHG", D3D12DDI_HIT_GROUP_TYPE_TRIANGLES, nullptr, nullptr,
                                                       nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 p_subs[6] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &add_cfg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &g1},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &l1},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &sc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &base_hg},
            };
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 p_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 6, p_subs};
            const HRESULT hr_p =
                g_core.pfnCreateStateObject(f.hdevice, &p_args, D3D12DDI_HSTATEOBJECT_0054{mem_parent.data()}, {});

            // Destroy the original DDI root signatures BEFORE AddToStateObject!
            g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{g1_mem.data()});
            g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{l1_mem.data()});
            const bool rs_still_held = g1_engine.refs.load() == 2 && l1_engine.refs.load() == 2;

            // AddToStateObject adds two local hit groups with NO root signatures or configs in its own DDI array:
            // LocalHG1 associates with parent's G1, L1, SC, PC; LocalHG2 associates with parent's G1, SC, PC only.
            const D3D12DDI_HIT_GROUP_DESC_0054 local_hg1{L"LocalHG1", D3D12DDI_HIT_GROUP_TYPE_TRIANGLES, nullptr,
                                                         nullptr, nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_HIT_GROUP_DESC_0054 local_hg2{L"LocalHG2", D3D12DDI_HIT_GROUP_TYPE_TRIANGLES, nullptr,
                                                         nullptr, nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054* hg1_assoc[4] = {&p_subs[1], &p_subs[2], &p_subs[3], &p_subs[4]};
            const D3D12DDI_STATE_SUBOBJECT_0054* hg2_assoc[3] = {&p_subs[1], &p_subs[3], &p_subs[4]};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 add1_nodes[2] = {
                {L"LocalHG1", nullptr, 4, hg1_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                {L"LocalHG2", nullptr, 3, hg2_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
            };
            D3D12DDI_FUNCTION_SUMMARY_0054 add1_sum{2, add1_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 add1_subs[3] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &local_hg1},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &local_hg2},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &add1_sum},
            };
            const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 add1_args{
                D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3, add1_subs,
                D3D12DDI_HSTATEOBJECT_0054{mem_parent.data()}};
            const HRESULT hr_add1 =
                g_core.pfnAddToStateObject(f.hdevice, &add1_args, D3D12DDI_HSTATEOBJECT_0054{mem_add1.data()}, {});

            const auto* assoc_g = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &g1_engine);
            const auto* assoc_l = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &l1_engine);
            const auto* assoc_sc = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, nullptr);
            const auto* assoc_pc = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG1, nullptr);
            const auto* assoc_empty =
                find_assoc(D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &f.device.root_signature);
            const bool mat1_ok =
                hr_p == S_OK && rs_still_held && hr_add1 == S_OK && f.device.last_so.globals.size() == 1 &&
                f.device.last_so.globals[0] == &g1_engine && f.device.last_so.locals.size() == 2 &&
                f.device.last_so.locals[0] == &l1_engine && f.device.last_so.locals[1] == &f.device.root_signature &&
                f.device.last_so.shader_configs.size() == 1 &&
                f.device.last_so.shader_configs[0].MaxPayloadSizeInBytes == 24 &&
                f.device.last_so.shader_configs[0].MaxAttributeSizeInBytes == 12 &&
                f.device.last_so.pipeline_configs.size() == 1 &&
                f.device.last_so.pipeline_configs[0].MaxTraceRecursionDepth == 3 && assoc_g &&
                assoc_g->names.size() == 2 && assoc_g->names[0] == L"LocalHG1" && assoc_g->names[1] == L"LocalHG2" &&
                assoc_l && assoc_l->names.size() == 1 && assoc_l->names[0] == L"LocalHG1" && assoc_sc &&
                assoc_sc->names.size() == 2 && assoc_pc && assoc_pc->names.size() == 2 && assoc_empty &&
                assoc_empty->names.empty();

            // Destroy the original parent BEFORE a second chained AddToStateObject from add1 referencing p_subs[1]!
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_parent.data()});
            const D3D12DDI_HIT_GROUP_DESC_0054 local_hg3{L"LocalHG3", D3D12DDI_HIT_GROUP_TYPE_TRIANGLES, nullptr,
                                                         nullptr, nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054* hg3_assoc[1] = {&p_subs[1]};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 add2_node{L"LocalHG3", nullptr, 1, hg3_assoc,
                                                          D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            D3D12DDI_FUNCTION_SUMMARY_0054 add2_sum{1, &add2_node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 add2_subs[2] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &local_hg3},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &add2_sum},
            };
            const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 add2_args{
                D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 2, add2_subs,
                D3D12DDI_HSTATEOBJECT_0054{mem_add1.data()}};
            const HRESULT hr_add2 =
                g_core.pfnAddToStateObject(f.hdevice, &add2_args, D3D12DDI_HSTATEOBJECT_0054{mem_add2.data()}, {});
            const auto* assoc_g2 = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &g1_engine);
            const bool mat2_ok = hr_add2 == S_OK && f.device.last_so.globals.size() == 1 &&
                                 f.device.last_so.globals[0] == &g1_engine && f.device.last_so.locals.empty() &&
                                 assoc_g2 && assoc_g2->names.size() == 1 && assoc_g2->names[0] == L"LocalHG3";

            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_add2.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_add1.data()});
            const bool refs_clean = g1_engine.refs.load() == 1 && l1_engine.refs.load() == 1 &&
                                    f.context.live.load() == live0 && !f.shell.device_errors && !f.device.unexpected;
            check(mat1_ok && mat2_ok && refs_clean,
                  "BD-496 25d: inherited subobject materialization after DDI RS destroy + empty_local guard (%d), "
                  "chained AddToStateObject after parent destroy (%d), refcounts & live clean (%d)",
                  mat1_ok, mat2_ok, refs_clean);
        }

        // 25e. Overloaded shader exports in listed DXIL libraries (HLK MakeSharedCollection / ComplexStateObject):
        //      (1) Two DXIL libraries listing unmangled L"Foo" (carriers[plain] == 2, distinct unique mangled names)
        //          disambiguate cleanly to their unique mangled names and preserve per-overload associations.
        //      (2) Mixed listing where Library A lists unmangled L"Foo" and Library B lists mangled L"\x01?Foo@@YAXM@Z"
        //          selects the strictly more specific mangled name (both for 2-overload and single-export summaries).
        //      (3) Truly un-disambiguatable duplicates (null mangled, or identical mangled) remain refused.
        {
            std::vector<UINT> lib_words((sizeof(g_fixture_raylib) + sizeof(UINT) - 1) / sizeof(UINT), 0);
            std::memcpy(lib_words.data(), g_fixture_raylib, sizeof(g_fixture_raylib));

            Thing og_engine, ol1_engine, ol2_engine;
            og_engine.id = 910;
            ol1_engine.id = 911;
            ol2_engine.id = 912;
            std::vector<std::max_align_t> og_mem, ol1_mem, ol2_mem;
            const HRESULT hr_og = create_rs(og_engine, og_mem, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE);
            const HRESULT hr_ol1 = create_rs(ol1_engine, ol1_mem, D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE);
            const HRESULT hr_ol2 = create_rs(ol2_engine, ol2_mem, D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE);
            const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 og{D3D12DDI_HROOTSIGNATURE{og_mem.data()}};
            const D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 ol1{D3D12DDI_HROOTSIGNATURE{ol1_mem.data()}};
            const D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 ol2{D3D12DDI_HROOTSIGNATURE{ol2_mem.data()}};
            const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 sc{16, 8};
            const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pc{1, D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE};

            constexpr LPCWSTR kFoo = L"Foo";
            constexpr LPCWSTR kFooInt = L"\x01?Foo@@YAXH@Z";
            constexpr LPCWSTR kFooFloat = L"\x01?Foo@@YAXM@Z";

            // (1) Two libraries listing unmangled L"Foo", distinct unique mangled names and distinct local RS.
            {
                auto mem_ov = alloc_so();
                D3D12DDI_EXPORT_DESC_0054 exp1{kFoo, nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                D3D12DDI_EXPORT_DESC_0054 exp2{kFoo, nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 lib1{lib_words.data(), 1, &exp1};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 lib2{lib_words.data(), 1, &exp2};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 nodes[2]{};
                D3D12DDI_FUNCTION_SUMMARY_0054 sum{2, nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 subs[8] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &lib1},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &lib2},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &og},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &ol1},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &ol2},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &sc},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &sum},
                };
                const D3D12DDI_STATE_SUBOBJECT_0054* a0[4] = {&subs[2], &subs[3], &subs[5], &subs[6]};
                const D3D12DDI_STATE_SUBOBJECT_0054* a1[4] = {&subs[2], &subs[4], &subs[5], &subs[6]};
                nodes[0] = {kFoo, kFooInt, 4, a0, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                nodes[1] = {kFoo, kFooFloat, 4, a1, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 8, subs};
                const HRESULT hr_ov =
                    g_core.pfnCreateStateObject(f.hdevice, &args, D3D12DDI_HSTATEOBJECT_0054{mem_ov.data()}, {});
                const auto* ag = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &og_engine);
                const auto* al1 = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &ol1_engine);
                const auto* al2 = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &ol2_engine);
                const bool ov_ok = hr_og == S_OK && hr_ol1 == S_OK && hr_ol2 == S_OK && hr_ov == S_OK && ag &&
                                   ag->names.size() == 2 && ag->names[0] == kFooInt && ag->names[1] == kFooFloat &&
                                   al1 && al1->names.size() == 1 && al1->names[0] == kFooInt && al2 &&
                                   al2->names.size() == 1 && al2->names[0] == kFooFloat;
                check(ov_ok,
                      "BD-496 25e(1): overloaded unmangled listed exports across two libraries disambiguate to "
                      "distinct mangled names and preserve per-overload associations (%d)",
                      ov_ok);
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_ov.data()});
            }

            // (2) Mixed listing: Library A lists unmangled L"Foo", Library B lists mangled L"\x01?Foo@@YAXM@Z".
            {
                auto mem_mix2 = alloc_so(), mem_mix1 = alloc_so();
                D3D12DDI_EXPORT_DESC_0054 exp_a{kFoo, nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                D3D12DDI_EXPORT_DESC_0054 exp_b{kFooFloat, nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 lib_a{lib_words.data(), 1, &exp_a};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 lib_b{lib_words.data(), 1, &exp_b};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 nodes[2]{};
                D3D12DDI_FUNCTION_SUMMARY_0054 sum{2, nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 subs[5] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &lib_a},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &lib_b},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &og},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &ol2},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &sum},
                };
                const D3D12DDI_STATE_SUBOBJECT_0054* a0[1] = {&subs[2]};
                const D3D12DDI_STATE_SUBOBJECT_0054* a1[2] = {&subs[2], &subs[3]};
                nodes[0] = {kFoo, kFooInt, 1, a0, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                nodes[1] = {kFoo, kFooFloat, 2, a1, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 args2{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 5, subs};
                const HRESULT hr_m2 =
                    g_core.pfnCreateStateObject(f.hdevice, &args2, D3D12DDI_HSTATEOBJECT_0054{mem_mix2.data()}, {});
                const auto* ag2 = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &og_engine);
                const auto* al2 = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &ol2_engine);
                const bool m2_ok = hr_m2 == S_OK && ag2 && ag2->names.size() == 2 && ag2->names[0] == kFooInt &&
                                   ag2->names[1] == kFooFloat && al2 && al2->names.size() == 1 &&
                                   al2->names[0] == kFooFloat;

                // Single node carrying both listed plain L"Foo" and listed mangled kFooFloat -> picks kFooFloat.
                D3D12DDI_FUNCTION_SUMMARY_0054 sum1{1, &nodes[1], D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                D3D12DDI_STATE_SUBOBJECT_0054 subs1[5];
                std::memcpy(subs1, subs, sizeof(subs1));
                subs1[4].pDesc = &sum1;
                const D3D12DDI_STATE_SUBOBJECT_0054* a1_single[2] = {&subs1[2], &subs1[3]};
                nodes[1].ppAssociatedSubobjects = a1_single;
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 args1{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 5, subs1};
                const HRESULT hr_m1 =
                    g_core.pfnCreateStateObject(f.hdevice, &args1, D3D12DDI_HSTATEOBJECT_0054{mem_mix1.data()}, {});
                const auto* al1_single = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &ol2_engine);
                const bool m1_ok = hr_m1 == S_OK && al1_single && al1_single->names.size() == 1 &&
                                   al1_single->names[0] == kFooFloat;

                check(m2_ok && m1_ok,
                      "BD-496 25e(2): mixed unmangled + mangled listing selects mangled cleanly (2-node %d, 1-node %d)",
                      m2_ok, m1_ok);
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_mix1.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_mix2.data()});
            }

            // (3) Negative controls: truly un-disambiguatable duplicates (null mangled, or identical mangled) refused.
            {
                auto mem_bad1 = alloc_so(), mem_bad2 = alloc_so();
                D3D12DDI_EXPORT_DESC_0054 exp_a{kFoo, nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 lib_a{lib_words.data(), 1, &exp_a};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 nodes[2]{};
                D3D12DDI_FUNCTION_SUMMARY_0054 sum{2, nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &lib_a},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &og},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &sum},
                };
                const D3D12DDI_STATE_SUBOBJECT_0054* a0[1] = {&subs[1]};
                const uint32_t before = f.device.state_objects.load();
                nodes[0] = {kFoo, kFooInt, 1, a0, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                nodes[1] = {kFoo, nullptr, 1, a0, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 3, subs};
                const HRESULT hr_null_m =
                    g_core.pfnCreateStateObject(f.hdevice, &args, D3D12DDI_HSTATEOBJECT_0054{mem_bad1.data()}, {});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_bad1.data()});

                nodes[1] = {kFoo, kFooInt, 1, a0, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const HRESULT hr_same_m =
                    g_core.pfnCreateStateObject(f.hdevice, &args, D3D12DDI_HSTATEOBJECT_0054{mem_bad2.data()}, {});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_bad2.data()});

                const bool neg_ok = hr_null_m == E_OUTOFMEMORY && hr_same_m == E_OUTOFMEMORY &&
                                    f.device.state_objects.load() == before;
                check(neg_ok,
                      "BD-496 25e(3): un-disambiguatable duplicates (null mangled, identical mangled) still refused "
                      "before engine (%d)",
                      neg_ok);
            }

            // (4) Export-all local library overload sharing unmangled L"Foo" with an imported collection still
            //     materializes inherited subobjects from that collection.
            {
                auto mem_col = alloc_so(), mem_pipe = alloc_so();
                D3D12DDI_EXPORT_DESC_0054 col_exp{kFoo, nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 col_lib{lib_words.data(), 1, &col_exp};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 col_node{};
                D3D12DDI_FUNCTION_SUMMARY_0054 col_sum{1, &col_node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 col_subs[4] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &col_lib},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &og},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &ol1},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &col_sum},
                };
                const D3D12DDI_STATE_SUBOBJECT_0054* col_assoc[2] = {&col_subs[1], &col_subs[2]};
                col_node = {kFoo, kFooInt, 2, col_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 col_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 4, col_subs};
                const HRESULT hr_col =
                    g_core.pfnCreateStateObject(f.hdevice, &col_args, D3D12DDI_HSTATEOBJECT_0054{mem_col.data()}, {});

                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec{D3D12DDI_HSTATEOBJECT_0054{mem_col.data()}, 0, nullptr};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 local_all{lib_words.data(), 0, nullptr};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 pipe_nodes[2] = {
                    {kFoo, kFooInt, 2, col_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kFoo, kFooFloat, 2, col_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                };
                D3D12DDI_FUNCTION_SUMMARY_0054 pipe_sum{2, pipe_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 pipe_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &local_all},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &pipe_sum},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 pipe_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3,
                                                                     pipe_subs};
                const HRESULT hr_pipe =
                    g_core.pfnCreateStateObject(f.hdevice, &pipe_args, D3D12DDI_HSTATEOBJECT_0054{mem_pipe.data()}, {});
                const auto* ag = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &og_engine);
                const auto* al = find_assoc(D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &ol1_engine);
                const auto has_name = [](const FakeDevice::CapturedAssoc* a, LPCWSTR name) {
                    if (!a) return false;
                    for (const std::wstring& n : a->names)
                        if (n == name) return true;
                    return false;
                };
                const bool mat_ov_ok = hr_col == S_OK && hr_pipe == S_OK && f.device.last_so.globals.size() == 1 &&
                                       f.device.last_so.globals[0] == &og_engine &&
                                       f.device.last_so.locals.size() == 1 &&
                                       f.device.last_so.locals[0] == &ol1_engine && has_name(ag, kFooFloat) &&
                                       has_name(al, kFooFloat);
                check(mat_ov_ok,
                      "BD-496 25e(4): export_all local overload colliding with imported unmangled name materializes "
                      "inherited root signatures for kFooFloat (%d)",
                      mat_ov_ok);
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_pipe.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_col.data()});
            }

            g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{ol2_mem.data()});
            g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{ol1_mem.data()});
            g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{og_mem.data()});
            check(og_engine.refs.load() == 1 && ol1_engine.refs.load() == 1 && ol2_engine.refs.load() == 1 &&
                      f.context.live.load() == live0 && !f.shell.device_errors && !f.device.unexpected,
                  "BD-496 25e cleanup: root signature refcounts and live count clean");
        }

        // 25f. BD-497 AddToStateObject re-importing an identical EXISTING_COLLECTION already present in parent
        //      (HLK 15dfd5f4 StateObjectCreation::AddToStateObject):
        //      (1) Unfiltered (NumExports == 0) re-import of SharedCol + ColB onto Parent(SharedCol + ColA), plus
        //          chained AddToStateObject after parent destruction -> S_OK, both collections forwarded.
        //      (2) Filtered (NumExports > 0) re-import with identical rename (ComputeRayOrigin0 -> AliasedRayOrigin)
        //          and filtered hit-group re-import (with internal component shader) -> S_OK; mismatched rename
        //          from the same collection (ComputeCubeHit0 -> AliasedRayOrigin) -> refused before engine.
        //      (3) Collisions from a different EXISTING_COLLECTION, SharedCol + colliding DifferentCol, a local
        //          DXIL_LIBRARY (alone or alongside SharedCol), or a local HIT_GROUP -> refused before engine.
        //      (4) Lifetime safety: destroying an imported collection's DDI handle and the parent's DDI handle before
        //          further AddToStateObject calls never dereferences a dead StateObjectRecord* and prevents ABA reuse.
        {
            std::vector<UINT> lib_words((sizeof(g_fixture_raylib) + sizeof(UINT) - 1) / sizeof(UINT), 0);
            std::memcpy(lib_words.data(), g_fixture_raylib, sizeof(g_fixture_raylib));

            Thing sg_engine, sl_engine;
            sg_engine.id = 920;
            sl_engine.id = 921;
            std::vector<std::max_align_t> sg_mem, sl_mem;
            const HRESULT hr_sg = create_rs(sg_engine, sg_mem, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE);
            const HRESULT hr_sl = create_rs(sl_engine, sl_mem, D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE);
            const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 sg{D3D12DDI_HROOTSIGNATURE{sg_mem.data()}};
            const D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 sl{D3D12DDI_HROOTSIGNATURE{sl_mem.data()}};
            const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 sc{16, 8};
            const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 pc{2, D3D12DDI_RAYTRACING_PIPELINE_FLAG_NONE};
            const D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg_ext{
                D3D12DDI_STATE_OBJECT_FLAG_ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS};
            const D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg_loc{
                D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS};
            const D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg_add{D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS};

            constexpr LPCWSTR kOrigin = L"ComputeRayOrigin0";
            constexpr LPCWSTR kOriginM = L"\x01?ComputeRayOrigin0@@YAXXZ";
            constexpr LPCWSTR kHit = L"ComputeCubeHit0";
            constexpr LPCWSTR kHitM = L"\x01?ComputeCubeHit0@@YAXXZ";
            constexpr LPCWSTR kRayA = L"RayGenA";
            constexpr LPCWSTR kRayAM = L"\x01?RayGenA@@YAXXZ";
            constexpr LPCWSTR kRayB = L"RayGenB";
            constexpr LPCWSTR kRayBM = L"\x01?RayGenB@@YAXXZ";
            constexpr LPCWSTR kRayC = L"RayGenC";
            constexpr LPCWSTR kRayCM = L"\x01?RayGenC@@YAXXZ";

            // SharedCol: exports ComputeRayOrigin0 and ComputeCubeHit0.
            auto mem_shared = alloc_so();
            D3D12DDI_EXPORT_DESC_0054 shared_exps[2] = {
                {kOrigin, nullptr, D3D12DDI_EXPORT_FLAG_NONE},
                {kHit, nullptr, D3D12DDI_EXPORT_FLAG_NONE},
            };
            const D3D12DDI_DXIL_LIBRARY_DESC_0054 shared_lib{lib_words.data(), 2, shared_exps};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 shared_nodes[2]{};
            D3D12DDI_FUNCTION_SUMMARY_0054 shared_sum{2, shared_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 shared_subs[6] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &shared_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_ext},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &sg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &sc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &shared_sum},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* shared_assoc[3] = {&shared_subs[2], &shared_subs[3], &shared_subs[4]};
            shared_nodes[0] = {kOrigin, kOriginM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            shared_nodes[1] = {kHit, kHitM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 shared_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 6,
                                                                   shared_subs};
            const HRESULT hr_shared =
                g_core.pfnCreateStateObject(f.hdevice, &shared_args, D3D12DDI_HSTATEOBJECT_0054{mem_shared.data()}, {});
            auto* const shared_engine =
                static_cast<ID3D12StateObject*>(reinterpret_cast<StateObjectRecord*>(mem_shared.data())->h.engine);

            // Helper to build a single-export collection.
            struct SingleCol {
                std::vector<std::max_align_t> mem;
                D3D12DDI_EXPORT_DESC_0054 exp{};
                D3D12DDI_DXIL_LIBRARY_DESC_0054 lib{};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 node{};
                D3D12DDI_FUNCTION_SUMMARY_0054 sum{};
                const D3D12DDI_STATE_SUBOBJECT_0054* assoc[4]{};
                D3D12DDI_STATE_SUBOBJECT_0054 subs[7]{};
            };
            const auto make_single_col = [&](SingleCol& c, LPCWSTR name, LPCWSTR mangled) -> HRESULT {
                c.mem = alloc_so();
                c.exp = {name, nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                c.lib = {lib_words.data(), 1, &c.exp};
                c.sum = {1, &c.node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                c.subs[0] = {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &c.lib};
                c.subs[1] = {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_loc};
                c.subs[2] = {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &sg};
                c.subs[3] = {D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &sl};
                c.subs[4] = {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &sc};
                c.subs[5] = {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc};
                c.subs[6] = {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &c.sum};
                c.assoc[0] = &c.subs[2];
                c.assoc[1] = &c.subs[3];
                c.assoc[2] = &c.subs[4];
                c.assoc[3] = &c.subs[5];
                c.node = {name, mangled, 4, c.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 7, c.subs};
                return g_core.pfnCreateStateObject(f.hdevice, &args, D3D12DDI_HSTATEOBJECT_0054{c.mem.data()}, {});
            };

            SingleCol col_a, col_b, col_c, col_dup;
            const HRESULT hr_ca = make_single_col(col_a, kRayA, kRayAM);
            const HRESULT hr_cb = make_single_col(col_b, kRayB, kRayBM);
            const HRESULT hr_cc = make_single_col(col_c, kRayC, kRayCM);
            const HRESULT hr_cdup = make_single_col(col_dup, kOrigin, kOriginM);
            auto* const col_b_engine =
                static_cast<ID3D12StateObject*>(reinterpret_cast<StateObjectRecord*>(col_b.mem.data())->h.engine);

            // (1) Unfiltered re-import: Parent(SharedCol + ColA), then AddToStateObject(Parent, SharedCol + ColB),
            //     matching the 10-subobject shape (0x6 0x6 0xa 0x9 0x0 0x0 0x1 0x2 0x0 0x100000) from 11940.log.
            auto mem_parent = alloc_so(), mem_grown = alloc_so(), mem_grown2 = alloc_so();
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_shared{D3D12DDI_HSTATEOBJECT_0054{mem_shared.data()}, 0,
                                                                   nullptr};
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_a{D3D12DDI_HSTATEOBJECT_0054{col_a.mem.data()}, 0, nullptr};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 p_nodes[3]{};
            D3D12DDI_FUNCTION_SUMMARY_0054 p_sum{3, p_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 p_subs[10] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shared},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_a},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &sc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_ext},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_loc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &sg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &sl},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &p_sum},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* p_origin_assoc[3] = {&p_subs[6], &p_subs[3], &p_subs[2]};
            const D3D12DDI_STATE_SUBOBJECT_0054* p_a_assoc[4] = {&p_subs[6], &p_subs[7], &p_subs[3], &p_subs[2]};
            p_nodes[0] = {kOrigin, kOriginM, 3, p_origin_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            p_nodes[1] = {kHit, kHitM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            p_nodes[2] = {kRayA, kRayAM, 4, p_a_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 p_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 10,
                                                              p_subs};
            const HRESULT hr_p =
                g_core.pfnCreateStateObject(f.hdevice, &p_args, D3D12DDI_HSTATEOBJECT_0054{mem_parent.data()}, {});

            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_b{D3D12DDI_HSTATEOBJECT_0054{col_b.mem.data()}, 0, nullptr};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 g_nodes[3]{};
            D3D12DDI_FUNCTION_SUMMARY_0054 g_sum{3, g_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 g_subs[10] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shared},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_b},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &sc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_ext},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_loc},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &sg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, &sl},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &g_sum},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* g_origin_assoc[3] = {&g_subs[6], &g_subs[3], &g_subs[2]};
            const D3D12DDI_STATE_SUBOBJECT_0054* g_b_assoc[4] = {&g_subs[6], &g_subs[7], &g_subs[3], &g_subs[2]};
            g_nodes[0] = {kOrigin, kOriginM, 3, g_origin_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            g_nodes[1] = {kHit, kHitM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            g_nodes[2] = {kRayB, kRayBM, 4, g_b_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 g_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 10,
                                                              g_subs, D3D12DDI_HSTATEOBJECT_0054{mem_parent.data()}};
            const HRESULT hr_grown =
                g_core.pfnAddToStateObject(f.hdevice, &g_args, D3D12DDI_HSTATEOBJECT_0054{mem_grown.data()}, {});
            const bool grown_ok = hr_sg == S_OK && hr_sl == S_OK && hr_shared == S_OK && hr_ca == S_OK &&
                                  hr_cb == S_OK && hr_cc == S_OK && hr_cdup == S_OK && hr_p == S_OK &&
                                  hr_grown == S_OK && f.device.last_so.is_addition &&
                                  f.device.last_so.imports.size() == 2 &&
                                  f.device.last_so.imports[0].collection == shared_engine &&
                                  f.device.last_so.imports[1].collection == col_b_engine &&
                                  f.device.last_so.configs.size() == 3;

            // (3) Negative controls against ParentRTPSO: different collection, SharedCol + different collection,
            //     local DXIL library (alone and alongside SharedCol), and local HIT_GROUP -> all refused before engine.
            const uint32_t before_neg = f.device.state_objects.load();
            bool neg_all_ok = true;
            const auto expect_refused_add = [&](const D3D12DDI_STATE_SUBOBJECT_0054* subs, UINT count,
                                                void* parent_mem) {
                auto mem_bad = alloc_so();
                const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 bad_args{
                    D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, count, subs,
                    D3D12DDI_HSTATEOBJECT_0054{parent_mem}};
                const HRESULT hr_bad =
                    g_core.pfnAddToStateObject(f.hdevice, &bad_args, D3D12DDI_HSTATEOBJECT_0054{mem_bad.data()}, {});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_bad.data()});
                return hr_bad == E_OUTOFMEMORY;
            };
            {
                // 3a: Different EXISTING_COLLECTION exporting ComputeRayOrigin0.
                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_dup{D3D12DDI_HSTATEOBJECT_0054{col_dup.mem.data()}, 0,
                                                                    nullptr};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 n0{kOrigin, kOriginM, 3, shared_assoc,
                                                       D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                D3D12DDI_FUNCTION_SUMMARY_0054 s0{1, &n0, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_dup},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &s0},
                };
                neg_all_ok = neg_all_ok && expect_refused_add(subs, 3, mem_parent.data());

                // 3b: Both SharedCol (re-imported) AND DifferentCol (colliding) exporting ComputeRayOrigin0.
                const D3D12DDI_STATE_SUBOBJECT_0054 subs_both[4] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shared},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_dup},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &s0},
                };
                neg_all_ok = neg_all_ok && expect_refused_add(subs_both, 4, mem_parent.data());

                // 3c: Local DXIL_LIBRARY exporting ComputeRayOrigin0 (alone and alongside SharedCol).
                D3D12DDI_EXPORT_DESC_0054 local_exp{kOrigin, nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 local_lib{lib_words.data(), 1, &local_exp};
                const D3D12DDI_STATE_SUBOBJECT_0054 subs_lib[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &local_lib},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &s0},
                };
                neg_all_ok = neg_all_ok && expect_refused_add(subs_lib, 3, mem_parent.data());
                const D3D12DDI_STATE_SUBOBJECT_0054 subs_lib_shared[4] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shared},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &local_lib},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &s0},
                };
                neg_all_ok = neg_all_ok && expect_refused_add(subs_lib_shared, 4, mem_parent.data());

                // 3d: Local HIT_GROUP colliding with parent export ComputeRayOrigin0.
                const D3D12DDI_HIT_GROUP_DESC_0054 bad_hg{kOrigin, D3D12DDI_HIT_GROUP_TYPE_TRIANGLES, nullptr, nullptr,
                                                          nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 subs_hg[2] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &bad_hg},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                };
                neg_all_ok = neg_all_ok && expect_refused_add(subs_hg, 2, mem_parent.data());
            }
            neg_all_ok = neg_all_ok && f.device.state_objects.load() == before_neg;

            // (2) Filtered re-import with rename (ComputeRayOrigin0 -> AliasedOrigin) + mismatched rename refusal,
            //     and filtered hit-group re-import carrying internal component shader ClosestShared in summary.
            bool filt_reimport_ok = false;
            {
                auto mem_fp = alloc_so(), mem_fg = alloc_so(), mem_hg_col = alloc_so(), mem_hg_p = alloc_so(),
                     mem_hg_g = alloc_so();
                constexpr LPCWSTR kAliased = L"AliasedOrigin";
                D3D12DDI_EXPORT_DESC_0054 fexp{kAliased, kOrigin, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_f{D3D12DDI_HSTATEOBJECT_0054{mem_shared.data()}, 1,
                                                                  &fexp};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 fn{kAliased, nullptr, 3, shared_assoc,
                                                       D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                D3D12DDI_FUNCTION_SUMMARY_0054 fsum{1, &fn, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 fp_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_f},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &fsum},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 fp_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3,
                                                                   fp_subs};
                const HRESULT hr_fp =
                    g_core.pfnCreateStateObject(f.hdevice, &fp_args, D3D12DDI_HSTATEOBJECT_0054{mem_fp.data()}, {});

                // Same collection + same (ComputeRayOrigin0 -> AliasedOrigin) mapping + ColB -> S_OK.
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 fg_nodes[2] = {
                    {kAliased, nullptr, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kRayB, kRayBM, 4, col_b.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                };
                D3D12DDI_FUNCTION_SUMMARY_0054 fg_sum{2, fg_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 fg_subs[4] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_f},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_b},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &fg_sum},
                };
                const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 fg_args{
                    D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 4, fg_subs,
                    D3D12DDI_HSTATEOBJECT_0054{mem_fp.data()}};
                const HRESULT hr_fg =
                    g_core.pfnAddToStateObject(f.hdevice, &fg_args, D3D12DDI_HSTATEOBJECT_0054{mem_fg.data()}, {});

                // Same collection but DIFFERENT source (ComputeCubeHit0 -> AliasedOrigin) -> refused before engine.
                const uint32_t before_mismatch = f.device.state_objects.load();
                D3D12DDI_EXPORT_DESC_0054 fexp_bad{kAliased, kHit, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_fbad{D3D12DDI_HSTATEOBJECT_0054{mem_shared.data()}, 1,
                                                                     &fexp_bad};
                const D3D12DDI_STATE_SUBOBJECT_0054 fbad_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_fbad},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &fsum},
                };
                const bool mismatch_refused =
                    expect_refused_add(fbad_subs, 3, mem_fp.data()) &&
                    f.device.state_objects.load() == before_mismatch;

                // Filtered hit-group re-import whose summary names internal component shader ClosestShared.
                const D3D12DDI_HIT_GROUP_DESC_0054 shg{L"SharedHG", D3D12DDI_HIT_GROUP_TYPE_TRIANGLES, nullptr,
                                                       L"ClosestShared", nullptr, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                D3D12DDI_EXPORT_DESC_0054 chs_exp{L"ClosestShared", nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 chs_lib{lib_words.data(), 1, &chs_exp};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 chs_node{};
                D3D12DDI_FUNCTION_SUMMARY_0054 chs_sum{1, &chs_node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 shg_col_subs[7] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &chs_lib},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP, &shg},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &sg},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &sc},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &chs_sum},
                };
                const D3D12DDI_STATE_SUBOBJECT_0054* chs_assoc[3] = {&shg_col_subs[2], &shg_col_subs[3],
                                                                     &shg_col_subs[4]};
                chs_node = {L"ClosestShared", L"\x01?ClosestShared@@YAXXZ", 3, chs_assoc,
                            D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 shg_col_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 7,
                                                                        shg_col_subs};
                const HRESULT hr_shg_col = g_core.pfnCreateStateObject(
                    f.hdevice, &shg_col_args, D3D12DDI_HSTATEOBJECT_0054{mem_hg_col.data()}, {});
                D3D12DDI_EXPORT_DESC_0054 shg_imp_exp{L"SharedHG", nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_shg{D3D12DDI_HSTATEOBJECT_0054{mem_hg_col.data()}, 1,
                                                                    &shg_imp_exp};
                const D3D12DDI_STATE_SUBOBJECT_0054 shg_p_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shg},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &chs_sum},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 shg_p_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3,
                                                                      shg_p_subs};
                const HRESULT hr_shg_p = g_core.pfnCreateStateObject(
                    f.hdevice, &shg_p_args, D3D12DDI_HSTATEOBJECT_0054{mem_hg_p.data()}, {});
                const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 shg_g_args{
                    D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3, shg_p_subs,
                    D3D12DDI_HSTATEOBJECT_0054{mem_hg_p.data()}};
                const HRESULT hr_shg_g = g_core.pfnAddToStateObject(
                    f.hdevice, &shg_g_args, D3D12DDI_HSTATEOBJECT_0054{mem_hg_g.data()}, {});

                filt_reimport_ok = hr_fp == S_OK && hr_fg == S_OK && mismatch_refused && hr_shg_col == S_OK &&
                                   hr_shg_p == S_OK && hr_shg_g == S_OK;
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_hg_g.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_hg_p.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_hg_col.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_fg.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_fp.data()});
            }

            // (5) ALLOW_STATE_OBJECT_ADDITIONS synthesis when configs > 0 on AddToStateObject (runtime forwarded
            //     collection STATE_OBJECT_CONFIGs with Flags=0 / ALLOW_LOCAL_DEPENDENCIES without ALLOW_ADDITIONS).
            bool synth_cfg_ok = false;
            {
                auto mem_sc = alloc_so();
                const D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg_none{D3D12DDI_STATE_OBJECT_FLAG_NONE};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 sc_nodes[3] = {
                    {kOrigin, kOriginM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kHit, kHitM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kRayB, kRayBM, 4, col_b.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                };
                D3D12DDI_FUNCTION_SUMMARY_0054 sc_sum{3, sc_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 sc_subs[5] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shared},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_b},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_none},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_loc},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &sc_sum},
                };
                const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 sc_args{
                    D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 5, sc_subs,
                    D3D12DDI_HSTATEOBJECT_0054{mem_parent.data()}};
                const HRESULT hr_sc =
                    g_core.pfnAddToStateObject(f.hdevice, &sc_args, D3D12DDI_HSTATEOBJECT_0054{mem_sc.data()}, {});
                synth_cfg_ok =
                    hr_sc == S_OK && f.device.last_so.configs.size() == 3 &&
                    f.device.last_so.configs[0] == D3D12_STATE_OBJECT_FLAG_NONE &&
                    f.device.last_so.configs[1] ==
                        D3D12_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS &&
                    f.device.last_so.configs[2] == D3D12_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_sc.data()});
            }

            // (6) Nested transitive collection imports (unfiltered and renamed):
            //     Wrapper1(SharedCol) -> ParentNested(Wrapper1), then AddToStateObject re-importing SharedCol directly,
            //     Wrapper1 directly, or diamond Wrapper2(SharedCol); plus WrapperRen(SharedCol[Origin->NestedOrigin])
            //     -> ParentRen -> AddToStateObject(SharedCol[Origin->NestedOrigin]) S_OK and mismatched rename refused.
            bool nested_ok = false;
            {
                auto mem_w1 = alloc_so(), mem_w2 = alloc_so(), mem_pn = alloc_so(), mem_gn1 = alloc_so(),
                     mem_gn2 = alloc_so(), mem_gn3 = alloc_so(), mem_wren = alloc_so(), mem_pren = alloc_so(),
                     mem_gren = alloc_so();
                D3D12DDI_EXPORT_DESC_0054 w1_exp{L"WrapA", nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 w1_lib{lib_words.data(), 1, &w1_exp};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 w1_nodes[3] = {
                    {kOrigin, kOriginM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kHit, kHitM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {L"WrapA", L"\x01?WrapA@@YAXXZ", 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                };
                D3D12DDI_FUNCTION_SUMMARY_0054 w1_sum{3, w1_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 w1_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shared},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &w1_lib},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &w1_sum},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 w1_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 3, w1_subs};
                const HRESULT hr_w1 =
                    g_core.pfnCreateStateObject(f.hdevice, &w1_args, D3D12DDI_HSTATEOBJECT_0054{mem_w1.data()}, {});

                D3D12DDI_EXPORT_DESC_0054 w2_exp{L"WrapB", nullptr, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_DXIL_LIBRARY_DESC_0054 w2_lib{lib_words.data(), 1, &w2_exp};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 w2_nodes[3] = {
                    {kOrigin, kOriginM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kHit, kHitM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {L"WrapB", L"\x01?WrapB@@YAXXZ", 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                };
                D3D12DDI_FUNCTION_SUMMARY_0054 w2_sum{3, w2_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 w2_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shared},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &w2_lib},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &w2_sum},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 w2_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 3, w2_subs};
                const HRESULT hr_w2 =
                    g_core.pfnCreateStateObject(f.hdevice, &w2_args, D3D12DDI_HSTATEOBJECT_0054{mem_w2.data()}, {});

                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_w1{D3D12DDI_HSTATEOBJECT_0054{mem_w1.data()}, 0,
                                                                   nullptr};
                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_w2{D3D12DDI_HSTATEOBJECT_0054{mem_w2.data()}, 0,
                                                                   nullptr};
                const D3D12DDI_STATE_SUBOBJECT_0054 pn_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_w1},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &w1_sum},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 pn_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3,
                                                                   pn_subs};
                const HRESULT hr_pn =
                    g_core.pfnCreateStateObject(f.hdevice, &pn_args, D3D12DDI_HSTATEOBJECT_0054{mem_pn.data()}, {});

                // 6a: Re-import inner SharedCol directly + ColB.
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 gn1_nodes[3] = {
                    {kOrigin, kOriginM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kHit, kHitM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kRayB, kRayBM, 4, col_b.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                };
                D3D12DDI_FUNCTION_SUMMARY_0054 gn1_sum{3, gn1_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 gn1_subs[4] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shared},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_b},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &gn1_sum},
                };
                const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 gn1_args{
                    D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 4, gn1_subs,
                    D3D12DDI_HSTATEOBJECT_0054{mem_pn.data()}};
                const HRESULT hr_gn1 =
                    g_core.pfnAddToStateObject(f.hdevice, &gn1_args, D3D12DDI_HSTATEOBJECT_0054{mem_gn1.data()}, {});

                // 6b: Re-import outer Wrapper1 + ColB.
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 gn2_nodes[4] = {
                    w1_nodes[0], w1_nodes[1], w1_nodes[2],
                    {kRayB, kRayBM, 4, col_b.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                };
                D3D12DDI_FUNCTION_SUMMARY_0054 gn2_sum{4, gn2_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 gn2_subs[4] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_w1},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_b},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &gn2_sum},
                };
                const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 gn2_args{
                    D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 4, gn2_subs,
                    D3D12DDI_HSTATEOBJECT_0054{mem_pn.data()}};
                const HRESULT hr_gn2 =
                    g_core.pfnAddToStateObject(f.hdevice, &gn2_args, D3D12DDI_HSTATEOBJECT_0054{mem_gn2.data()}, {});

                // 6c: Diamond Wrapper2 (which also imported SharedCol) onto ParentNested -> S_OK.
                const D3D12DDI_STATE_SUBOBJECT_0054 gn3_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_w2},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &w2_sum},
                };
                const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 gn3_args{
                    D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3, gn3_subs,
                    D3D12DDI_HSTATEOBJECT_0054{mem_pn.data()}};
                const HRESULT hr_gn3 =
                    g_core.pfnAddToStateObject(f.hdevice, &gn3_args, D3D12DDI_HSTATEOBJECT_0054{mem_gn3.data()}, {});

                // 6d: Renamed nested collection (SharedCol[ComputeRayOrigin0 -> NestedOrigin] inside WrapperRen).
                constexpr LPCWSTR kNestedOrig = L"NestedOrigin";
                D3D12DDI_EXPORT_DESC_0054 ren_in{kNestedOrig, kOrigin, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_sren{D3D12DDI_HSTATEOBJECT_0054{mem_shared.data()}, 1,
                                                                     &ren_in};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 nren_node{kNestedOrig, nullptr, 3, shared_assoc,
                                                              D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                D3D12DDI_FUNCTION_SUMMARY_0054 nren_sum{1, &nren_node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 wren_subs[2] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_sren},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &nren_sum},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 wren_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 2,
                                                                     wren_subs};
                const HRESULT hr_wren = g_core.pfnCreateStateObject(
                    f.hdevice, &wren_args, D3D12DDI_HSTATEOBJECT_0054{mem_wren.data()}, {});

                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_wren{D3D12DDI_HSTATEOBJECT_0054{mem_wren.data()}, 0,
                                                                     nullptr};
                const D3D12DDI_STATE_SUBOBJECT_0054 pren_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_wren},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &nren_sum},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 pren_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3,
                                                                     pren_subs};
                const HRESULT hr_pren = g_core.pfnCreateStateObject(
                    f.hdevice, &pren_args, D3D12DDI_HSTATEOBJECT_0054{mem_pren.data()}, {});

                const D3D12DDI_STATE_SUBOBJECT_0054 gren_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_sren},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &nren_sum},
                };
                const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 gren_args{
                    D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3, gren_subs,
                    D3D12DDI_HSTATEOBJECT_0054{mem_pren.data()}};
                const HRESULT hr_gren = g_core.pfnAddToStateObject(
                    f.hdevice, &gren_args, D3D12DDI_HSTATEOBJECT_0054{mem_gren.data()}, {});

                const uint32_t before_nren_bad = f.device.state_objects.load();
                D3D12DDI_EXPORT_DESC_0054 ren_bad{kNestedOrig, kHit, D3D12DDI_EXPORT_FLAG_NONE};
                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_sren_bad{D3D12DDI_HSTATEOBJECT_0054{mem_shared.data()},
                                                                         1, &ren_bad};
                const D3D12DDI_STATE_SUBOBJECT_0054 gren_bad_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_sren_bad},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &nren_sum},
                };
                const bool nren_bad_refused = expect_refused_add(gren_bad_subs, 3, mem_pren.data()) &&
                                              f.device.state_objects.load() == before_nren_bad;

                nested_ok = hr_w1 == S_OK && hr_w2 == S_OK && hr_pn == S_OK && hr_gn1 == S_OK && hr_gn2 == S_OK &&
                            hr_gn3 == S_OK && hr_wren == S_OK && hr_pren == S_OK && hr_gren == S_OK &&
                            nren_bad_refused;

                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_gren.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_pren.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_wren.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_gn3.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_gn2.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_gn1.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_pn.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_w2.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_w1.data()});
            }

            // (7) Overloaded plain + mangled re-import (both plain L"OvFunc" and mangled kOvInt in parent->exposed):
            //     OvCol1 lists plain L"OvFunc", OvCol2 lists mangled kOvFloat; Parent imports OvCol1 + OvCol2
            //     (exposing kOvInt, kOvFloat and L"OvFunc"). Re-importing OvCol1 alone or OvCol1 + OvCol2 succeeds;
            //     importing a different collection OvCol3 listing L"OvFunc" is refused before the engine.
            bool overload_reimport_ok = false;
            {
                constexpr LPCWSTR kOvPlain = L"OvFunc";
                constexpr LPCWSTR kOvInt = L"\x01?OvFunc@@YAXH@Z";
                constexpr LPCWSTR kOvFloat = L"\x01?OvFunc@@YAXM@Z";
                constexpr LPCWSTR kOvDouble = L"\x01?OvFunc@@YAXN@Z";

                SingleCol ov1, ov2, ov3;
                const HRESULT hr_ov1 = make_single_col(ov1, kOvPlain, kOvInt);
                const HRESULT hr_ov2 = make_single_col(ov2, kOvFloat, kOvFloat);
                const HRESULT hr_ov3 = make_single_col(ov3, kOvPlain, kOvDouble);
                auto mem_ovp = alloc_so(), mem_ovg1 = alloc_so(), mem_ovg2 = alloc_so();

                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_ov1{D3D12DDI_HSTATEOBJECT_0054{ov1.mem.data()}, 0,
                                                                    nullptr};
                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_ov2{D3D12DDI_HSTATEOBJECT_0054{ov2.mem.data()}, 0,
                                                                    nullptr};
                const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_ov3{D3D12DDI_HSTATEOBJECT_0054{ov3.mem.data()}, 0,
                                                                    nullptr};
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 ovp_nodes[2] = {
                    {kOvPlain, kOvInt, 4, ov1.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kOvPlain, kOvFloat, 4, ov2.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                };
                D3D12DDI_FUNCTION_SUMMARY_0054 ovp_sum{2, ovp_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 ovp_subs[4] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_ov1},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_ov2},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &ovp_sum},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 ovp_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 4,
                                                                    ovp_subs};
                const HRESULT hr_ovp =
                    g_core.pfnCreateStateObject(f.hdevice, &ovp_args, D3D12DDI_HSTATEOBJECT_0054{mem_ovp.data()}, {});

                // 7a: Re-import OvCol1 alone + ColB (node carries both plain kOvPlain and mangled kOvInt in parent).
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 ovg1_nodes[2] = {
                    {kOvPlain, kOvInt, 4, ov1.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kRayB, kRayBM, 4, col_b.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                };
                D3D12DDI_FUNCTION_SUMMARY_0054 ovg1_sum{2, ovg1_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 ovg1_subs[4] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_ov1},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_b},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &ovg1_sum},
                };
                const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 ovg1_args{
                    D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 4, ovg1_subs,
                    D3D12DDI_HSTATEOBJECT_0054{mem_ovp.data()}};
                const HRESULT hr_ovg1 =
                    g_core.pfnAddToStateObject(f.hdevice, &ovg1_args, D3D12DDI_HSTATEOBJECT_0054{mem_ovg1.data()}, {});

                // 7b: Re-import BOTH OvCol1 + OvCol2 + ColB (disambiguates OvCol1 to kMangled kOvInt via plain_listed).
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 ovg2_nodes[3] = {
                    {kOvPlain, kOvInt, 4, ov1.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kOvPlain, kOvFloat, 4, ov2.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                    {kRayB, kRayBM, 4, col_b.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                };
                D3D12DDI_FUNCTION_SUMMARY_0054 ovg2_sum{3, ovg2_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 ovg2_subs[5] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_ov1},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_ov2},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_b},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &ovg2_sum},
                };
                const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 ovg2_args{
                    D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 5, ovg2_subs,
                    D3D12DDI_HSTATEOBJECT_0054{mem_ovp.data()}};
                const HRESULT hr_ovg2 =
                    g_core.pfnAddToStateObject(f.hdevice, &ovg2_args, D3D12DDI_HSTATEOBJECT_0054{mem_ovg2.data()}, {});

                // 7c: Negative control - different collection OvCol3 exporting L"OvFunc" refused before engine.
                const uint32_t before_ov_bad = f.device.state_objects.load();
                D3D12DDI_FUNCTION_SUMMARY_NODE_0054 ov_bad_node{kOvPlain, kOvDouble, 4, ov3.assoc,
                                                                D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                D3D12DDI_FUNCTION_SUMMARY_0054 ov_bad_sum{1, &ov_bad_node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
                const D3D12DDI_STATE_SUBOBJECT_0054 ov_bad_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_ov3},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &ov_bad_sum},
                };
                const bool ov_bad_refused = expect_refused_add(ov_bad_subs, 3, mem_ovp.data()) &&
                                            f.device.state_objects.load() == before_ov_bad;

                overload_reimport_ok = hr_ov1 == S_OK && hr_ov2 == S_OK && hr_ov3 == S_OK && hr_ovp == S_OK &&
                                       hr_ovg1 == S_OK && hr_ovg2 == S_OK && ov_bad_refused;

                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_ovg2.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_ovg1.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_ovp.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{ov3.mem.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{ov2.mem.data()});
                g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{ov1.mem.data()});
            }

            // (4) Lifetime safety: destroy parent and ColA before chained AddToStateObject(mem_grown, SharedCol + ColC),
            //     then destroy SharedCol's DDI handle and verify a subsequent AddToStateObject onto mem_grown2 with
            //     a different collection exporting ComputeRayOrigin0 is still refused (no dangling StateObjectRecord*,
            //     no ABA pointer reuse because mem_grown2 holds SharedCol's engine ID3D12StateObject*).
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_parent.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{col_a.mem.data()});
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_c{D3D12DDI_HSTATEOBJECT_0054{col_c.mem.data()}, 0, nullptr};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 g2_nodes[3] = {
                {kOrigin, kOriginM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                {kHit, kHitM, 3, shared_assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
                {kRayC, kRayCM, 4, col_c.assoc, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE},
            };
            D3D12DDI_FUNCTION_SUMMARY_0054 g2_sum{3, g2_nodes, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 g2_subs[4] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shared},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_c},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &g2_sum},
            };
            const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 g2_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 4,
                                                               g2_subs, D3D12DDI_HSTATEOBJECT_0054{mem_grown.data()}};
            const HRESULT hr_grown2 =
                g_core.pfnAddToStateObject(f.hdevice, &g2_args, D3D12DDI_HSTATEOBJECT_0054{mem_grown2.data()}, {});

            // Destroy SharedCol's DDI handle; mem_grown and mem_grown2 still hold SharedCol's engine ref safely.
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_shared.data()});
            const uint32_t before_post_destroy = f.device.state_objects.load();
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_dup_late{D3D12DDI_HSTATEOBJECT_0054{col_dup.mem.data()}, 0,
                                                                     nullptr};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 dup_late_node{kOrigin, kOriginM, 3, shared_assoc,
                                                              D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            D3D12DDI_FUNCTION_SUMMARY_0054 dup_late_sum{1, &dup_late_node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 dup_late_subs[3] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_dup_late},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &dup_late_sum},
            };
            // Passing the destroyed SharedCol DDI handle itself is also refused cleanly before the engine.
            const D3D12DDI_STATE_SUBOBJECT_0054 dead_shared_subs[3] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_shared},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &dup_late_sum},
            };
            const bool post_destroy_refused =
                expect_refused_add(dup_late_subs, 3, mem_grown2.data()) &&
                expect_refused_add(dead_shared_subs, 3, mem_grown2.data()) &&
                f.device.state_objects.load() == before_post_destroy;

            // A further AddToStateObject onto mem_grown2 with a fresh collection succeeds after parent, ColA and
            // SharedCol were all destroyed (proving imported_exports never dereferences any dead StateObjectRecord*).
            SingleCol col_d;
            const HRESULT hr_cd = make_single_col(col_d, L"RayGenD", L"\x01?RayGenD@@YAXXZ");
            auto mem_grown3 = alloc_so();
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 ec_d{D3D12DDI_HSTATEOBJECT_0054{col_d.mem.data()}, 0, nullptr};
            D3D12DDI_FUNCTION_SUMMARY_NODE_0054 g3_node{L"RayGenD", L"\x01?RayGenD@@YAXXZ", 4, col_d.assoc,
                                                        D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            D3D12DDI_FUNCTION_SUMMARY_0054 g3_sum{1, &g3_node, D3D12DDI_EXPORT_SUMMARY_FLAG_NONE};
            const D3D12DDI_STATE_SUBOBJECT_0054 g3_subs[3] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &ec_d},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg_add},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY, &g3_sum},
            };
            const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 g3_args{D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 3,
                                                               g3_subs, D3D12DDI_HSTATEOBJECT_0054{mem_grown2.data()}};
            const HRESULT hr_grown3 =
                g_core.pfnAddToStateObject(f.hdevice, &g3_args, D3D12DDI_HSTATEOBJECT_0054{mem_grown3.data()}, {});

            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_grown3.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{col_d.mem.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_grown2.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{mem_grown.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{col_dup.mem.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{col_c.mem.data()});
            g_core.pfnDestroyStateObject(f.hdevice, D3D12DDI_HSTATEOBJECT_0054{col_b.mem.data()});
            g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{sl_mem.data()});
            g_core.pfnDestroyRootSignature(f.hdevice, D3D12DDI_HROOTSIGNATURE{sg_mem.data()});

            const bool life_clean = hr_grown2 == S_OK && hr_cd == S_OK && hr_grown3 == S_OK && post_destroy_refused &&
                                    sg_engine.refs.load() == 1 && sl_engine.refs.load() == 1 &&
                                    f.context.live.load() == live0 && !f.shell.device_errors && !f.device.unexpected;
            check(grown_ok && filt_reimport_ok && neg_all_ok && synth_cfg_ok && nested_ok && overload_reimport_ok &&
                      life_clean,
                  "BD-497 25f: AddToStateObject identical EXISTING_COLLECTION re-import: unfiltered (%d), "
                  "filtered/renamed/hit-group (%d), collision refusals (%d), synth config (%d), nested transitive (%d), "
                  "overloaded plain+mangled (%d), post-destroy lifetime & cleanup (%d)",
                  grown_ok, filt_reimport_ok, neg_all_ok, synth_cfg_ok, nested_ok, overload_reimport_ok, life_clean);
        }
    }

    // 26. BD-500: L51 pfnAtomicCopyBufferRegion and legacy D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED.
    {
        Fixture f;
        Objects o(&f.context);
        auto make_placement = [](ResourceRecord* r, UINT64 offset) {
            D3D12DDIARG_BUFFER_PLACEMENT p{};
            p.BaseAddress.UMD.hResource.pDrvPrivate = r;
            p.BaseAddress.UMD.Offset = offset;
            return p;
        };

        // 26a. 4-byte and 8-byte AtomicCopyBufferRegion across Direct (table 0), Compute (table 1), and Copy (table 1),
        // verified both with deferred replay off and on.
        const struct QueueCase {
            const char* name;
            D3D12_COMMAND_LIST_TYPE type;
            const D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table;
        } queue_cases[] = {
            {"direct", D3D12_COMMAND_LIST_TYPE_DIRECT, &g_list},
            {"compute", D3D12_COMMAND_LIST_TYPE_COMPUTE, &g_compute_list},
            {"copy", D3D12_COMMAND_LIST_TYPE_COPY, &g_compute_list},
        };
        for (const QueueCase& qc : queue_cases) {
            std::string logs[2];
            bool ok = true;
            for (int mode = 0; mode < 2; ++mode) {
                if (mode == 1 && !f.on()) ok = false;
                ListBox& l = f.list(qc.type);
                l.record.table = qc.table == &g_list ? kGraphicsListTable : kComputeListTable;
                f.reset(l);
                qc.table->pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 12), make_placement(&o.buffer, 20), 4);
                qc.table->pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 24), make_placement(&o.buffer, 40), 8);
                f.close(l);
                const std::vector<std::string> lines = lines_of(l.engine.log);
                const std::string want4 =
                    "AtomicCopyBufferUINT(#" +
                    std::to_string(o.buffer2.h.engine ? static_cast<Thing*>(o.buffer2.h.engine)->id : 0) + ",12,#" +
                    std::to_string(o.buffer.h.engine ? static_cast<Thing*>(o.buffer.h.engine)->id : 0) + ",20,0,0,0,)";
                const std::string want8 =
                    "AtomicCopyBufferUINT64(#" +
                    std::to_string(o.buffer2.h.engine ? static_cast<Thing*>(o.buffer2.h.engine)->id : 0) + ",24,#" +
                    std::to_string(o.buffer.h.engine ? static_cast<Thing*>(o.buffer.h.engine)->id : 0) + ",40,0,0,0,)";
                const bool has4 = lines.size() >= 4 && lines[1] == want4;
                const bool has8 = lines.size() >= 4 && lines[2] == want8;
                ok = ok && has4 && has8 && !l.engine.unexpected && l.engine.refs.load() == 1;
                logs[mode] = l.engine.log;
                if (mode == 1 && !f.off()) ok = false;
            }
            check(ok && logs[0] == logs[1] && !f.shell.list_errors,
                  "BD-500 26a (%s): L51 pfnAtomicCopyBufferRegion dispatches UINT(4) and UINT64(8) with exact offsets "
                  "and matches under replay",
                  qc.name);
        }

        // 26b. Negative controls for L51: invalid byte counts, misaligned offsets, missing resources, missing List1.
        {
            ListBox& l = f.list(D3D12_COMMAND_LIST_TYPE_COPY);
            l.record.table = kComputeListTable;
            f.reset(l);
            const uint64_t quiet = l.engine.calls.load();
            const auto expect_err = [&](const char* what, HRESULT want_hr, auto call) {
                f.shell.list_error = S_OK;
                const uint64_t before = f.shell.list_errors.load();
                call();
                check(f.shell.list_error == want_hr && f.shell.list_errors == before + 1 &&
                          l.engine.calls.load() == quiet && l.engine.refs.load() == 1,
                      "BD-500 26b: L51 %s refused with %08lx and no engine call", what,
                      static_cast<unsigned long>(f.shell.list_error.load()));
            };
            expect_err("bytes=0", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 0), make_placement(&o.buffer, 0), 0);
            });
            expect_err("bytes=16", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 0), make_placement(&o.buffer, 0), 16);
            });
            expect_err("4-byte misaligned dst offset", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 2), make_placement(&o.buffer, 8), 4);
            });
            expect_err("4-byte misaligned src offset", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 8), make_placement(&o.buffer, 6), 4);
            });
            expect_err("8-byte misaligned dst offset", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 4), make_placement(&o.buffer, 16), 8);
            });
            expect_err("8-byte misaligned src offset", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 16), make_placement(&o.buffer, 12), 8);
            });
            expect_err("4-byte dst offset wrap", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, UINT64_MAX - 3),
                                                         make_placement(&o.buffer, 8), 4);
            });
            expect_err("4-byte src offset wrap", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 8),
                                                         make_placement(&o.buffer, UINT64_MAX - 3), 4);
            });
            expect_err("8-byte dst offset wrap", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, UINT64_MAX - 7),
                                                         make_placement(&o.buffer, 16), 8);
            });
            expect_err("8-byte src offset wrap", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 16),
                                                         make_placement(&o.buffer, UINT64_MAX - 7), 8);
            });
            expect_err("null dst resource", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(nullptr, 0), make_placement(&o.buffer, 0), 4);
            });
            expect_err("null src resource", E_INVALIDARG, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 0), make_placement(nullptr, 0), 8);
            });
            l.engine.refuse_list1 = true;
            expect_err("missing ID3D12GraphicsCommandList1", E_NOINTERFACE, [&] {
                g_compute_list.pfnAtomicCopyBufferRegion(l.h, make_placement(&o.buffer2, 8), make_placement(&o.buffer, 8), 8);
            });
            l.engine.refuse_list1 = false;
            f.close(l);
        }

        // 26c. Legacy D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED: standalone ATOMIC_COPY / BEGIN_ONLY / END_ONLY / NONE,
        // RANGED|ALIASING kept as aliasing, mixed ordering with adjacent transitions (direct + replay), and refusals.
        {
            const auto make_ranged = [&](ResourceRecord* r, UINT flags) {
                D3D12DDIARG_RESOURCE_BARRIER_0022 b{};
                b.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED;
                b.Flags = static_cast<D3D12DDI_RESOURCE_BARRIER_FLAGS>(flags);
                b.Ranged.hResource.pDrvPrivate = r;
                return b;
            };
            const auto make_transition = [&](ResourceRecord* r, D3D12DDI_RESOURCE_STATES before,
                                             D3D12DDI_RESOURCE_STATES after) {
                D3D12DDIARG_RESOURCE_BARRIER_0022 b{};
                b.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_NONE;
                b.Transition.hResource.pDrvPrivate = r;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b.Transition.StateBefore = before;
                b.Transition.StateAfter = after;
                return b;
            };

            const UINT ranged_flags[] = {
                D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY | D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY,
                D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY | D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY,
                D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY,
                D3D12DDI_RESOURCE_BARRIER_FLAG_NONE,
            };
            bool standalone_ok = true;
            for (const UINT flags : ranged_flags) {
                ListBox& l = f.list(D3D12_COMMAND_LIST_TYPE_COPY);
                l.record.table = kComputeListTable;
                f.reset(l);
                const D3D12DDIARG_RESOURCE_BARRIER_0022 rb = make_ranged(&o.buffer, flags);
                g_compute_list.pfnResourceBarrier(l.h, 1, &rb);
                f.close(l);
                const std::vector<std::string> lines = lines_of(l.engine.log);
                const bool one_global = lines.size() == 3 && lines[1] == "Barrier(1,0,1,1,1,0,0,)" &&
                                        l.engine.barrier_calls.load() == 1 &&
                                        l.engine.barrier_global[0] == static_cast<unsigned>(D3D12_BARRIER_SYNC_ALL) &&
                                        l.engine.barrier_global[1] == static_cast<unsigned>(D3D12_BARRIER_SYNC_ALL) &&
                                        l.engine.barrier_global[2] == static_cast<unsigned>(D3D12_BARRIER_ACCESS_COMMON) &&
                                        l.engine.barrier_global[3] == static_cast<unsigned>(D3D12_BARRIER_ACCESS_COMMON) &&
                                        l.engine.refs.load() == 1;
                standalone_ok = standalone_ok && one_global;
            }
            check(standalone_ok,
                  "BD-500 26c: legacy RANGED (ATOMIC_COPY, BEGIN_ONLY, END_ONLY, NONE) emits enhanced global barrier "
                  "SYNC_ALL/ACCESS_COMMON on Copy lists");

            // BD-574: RANGED|ALIASING and legacy TYPE_ALIASING (with resource, NULL, or BEGIN_ONLY/END_ONLY) stay
            // batched in legacy ResourceBarrier as D3D12_RESOURCE_BARRIER_TYPE_ALIASING without escalating to
            // enhanced GLOBAL SYNC_ALL/HOST_BIT (direct + deferred replay).
            {
                struct AliasCase {
                    D3D12DDIARG_RESOURCE_BARRIER_0022 barrier;
                    const char* expected_prefix;
                };
                const AliasCase cases[3] = {
                    {make_ranged(&o.buffer, D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ALIASING |
                                                D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY),
                     "ResourceBarrier(1,1,1,0,"},
                    {[&]() {
                         D3D12DDIARG_RESOURCE_BARRIER_0022 b{};
                         b.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING;
                         b.Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_NONE;
                         b.Ranged.hResource.pDrvPrivate = &o.texture;
                         return b;
                     }(),
                     "ResourceBarrier(1,1,0,0,"},
                    {[&]() {
                         D3D12DDIARG_RESOURCE_BARRIER_0022 b{};
                         b.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING;
                         b.Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_NONE;
                         return b;
                     }(),
                     "ResourceBarrier(1,1,0,0,0,)"},
                };
                bool alias_ok = true;
                for (const auto& tc : cases) {
                    std::string logs[2];
                    for (int mode = 0; mode < 2; ++mode) {
                        if (mode == 1 && !f.on()) alias_ok = false;
                        ListBox& l = f.list(D3D12_COMMAND_LIST_TYPE_DIRECT);
                        f.reset(l);
                        g_list.pfnResourceBarrier(l.h, 1, &tc.barrier);
                        f.close(l);
                        const std::vector<std::string> lines = lines_of(l.engine.log);
                        alias_ok = alias_ok && lines.size() == 3 && starts(lines[1], tc.expected_prefix) &&
                                   l.engine.barrier_calls.load() == 0 && l.engine.refs.load() == 1;
                        logs[mode] = l.engine.log;
                        if (mode == 1 && !f.off()) alias_ok = false;
                    }
                    alias_ok = alias_ok && logs[0] == logs[1];
                }
                check(alias_ok,
                      "BD-574 26c: legacy RANGED|ALIASING and TYPE_ALIASING emit legacy ALIASING ResourceBarrier "
                      "without enhanced Barrier escalation (direct and deferred replay)");

                // Verify ALIASING and RANGED|ALIASING stay batched with adjacent TRANSITION and UAV barriers in
                // one ResourceBarrier(4,...) call (zero enhanced Barrier splits).
                D3D12DDIARG_RESOURCE_BARRIER_0022 uav{};
                uav.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV;
                uav.UAV.hResource.pDrvPrivate = &o.buffer;
                const D3D12DDIARG_RESOURCE_BARRIER_0022 batched[4] = {
                    make_transition(&o.buffer, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_SOURCE),
                    cases[1].barrier,
                    cases[0].barrier,
                    uav,
                };
                bool batch_ok = true;
                std::string batch_logs[2];
                for (int mode = 0; mode < 2; ++mode) {
                    if (mode == 1 && !f.on()) batch_ok = false;
                    ListBox& l = f.list(D3D12_COMMAND_LIST_TYPE_DIRECT);
                    f.reset(l);
                    g_list.pfnResourceBarrier(l.h, 4, batched);
                    f.close(l);
                    const std::vector<std::string> lines = lines_of(l.engine.log);
                    batch_ok = batch_ok && lines.size() == 3 && starts(lines[1], "ResourceBarrier(4,0,0,") &&
                               l.engine.barrier_calls.load() == 0 && l.engine.refs.load() == 1;
                    batch_logs[mode] = l.engine.log;
                    if (mode == 1 && !f.off()) batch_ok = false;
                }
                batch_ok = batch_ok && batch_logs[0] == batch_logs[1];
                check(batch_ok,
                      "BD-574 26c: TRANSITION + TYPE_ALIASING + RANGED|ALIASING + UAV stay batched in one "
                      "ResourceBarrier(4,...) call (direct and deferred replay)");
            }

            // Interleaved legacy transitions and non-aliasing RANGED barriers preserve exact call order (direct + replay).
            {
                const D3D12DDIARG_RESOURCE_BARRIER_0022 mixed[7] = {
                    make_transition(&o.buffer, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_SOURCE),
                    make_transition(&o.buffer2, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_DEST),
                    make_ranged(&o.buffer, D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY |
                                               D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY),
                    make_ranged(&o.buffer2, D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY |
                                                D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY),
                    make_transition(&o.texture, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_DEST),
                    make_ranged(&o.buffer2, D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY |
                                                D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY),
                    make_transition(&o.buffer2, D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COMMON),
                };
                std::string logs[2];
                bool order_ok = true;
                for (int mode = 0; mode < 2; ++mode) {
                    if (mode == 1 && !f.on()) order_ok = false;
                    ListBox& l = f.list(D3D12_COMMAND_LIST_TYPE_DIRECT);
                    f.reset(l);
                    g_list.pfnResourceBarrier(l.h, 7, mixed);
                    f.close(l);
                    const std::vector<std::string> lines = lines_of(l.engine.log);
                    // Expect: Reset, ResourceBarrier(2), Barrier(global), ResourceBarrier(1), Barrier(global),
                    // ResourceBarrier(1), Close.
                    const bool seq_ok = lines.size() == 7 && starts(lines[1], "ResourceBarrier(2,") &&
                                        lines[2] == "Barrier(1,0,1,1,1,0,0,)" &&
                                        starts(lines[3], "ResourceBarrier(1,") &&
                                        lines[4] == "Barrier(1,0,1,1,1,0,0,)" &&
                                        starts(lines[5], "ResourceBarrier(1,") &&
                                        l.engine.barrier_calls.load() == 2 && l.engine.refs.load() == 1;
                    order_ok = order_ok && seq_ok;
                    logs[mode] = l.engine.log;
                    if (mode == 1 && !f.off()) order_ok = false;
                }
                check(order_ok && logs[0] == logs[1],
                      "BD-500 26c: interleaved transitions and legacy RANGED barriers preserve exact ordering "
                      "(direct and deferred replay)");
            }

            // Refusals: invalid barrier after a valid RANGED barrier, invalid RANGED resource, and missing List7 must
            // all report an error and emit zero engine calls.
            {
                ListBox& l = f.list(D3D12_COMMAND_LIST_TYPE_DIRECT);
                f.reset(l);
                const uint64_t quiet = l.engine.calls.load();

                const D3D12DDIARG_RESOURCE_BARRIER_0022 trailing_bad[3] = {
                    make_transition(&o.buffer, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_DEST),
                    make_ranged(&o.buffer, D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY),
                    make_transition(nullptr, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_SOURCE),
                };
                f.shell.list_error = S_OK;
                uint64_t errs = f.shell.list_errors.load();
                g_list.pfnResourceBarrier(l.h, 3, trailing_bad);
                check(f.shell.list_error == E_INVALIDARG && f.shell.list_errors == errs + 1 &&
                          l.engine.calls.load() == quiet && l.engine.refs.load() == 1,
                      "BD-500 26c: invalid barrier after RANGED reports E_INVALIDARG with zero engine calls");

                D3D12DDIARG_RESOURCE_BARRIER_0022 bad_ranged =
                    make_ranged(nullptr, D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY);
                bad_ranged.Ranged.hResource.pDrvPrivate = &o.graphics;   // wrong record tag
                f.shell.list_error = S_OK;
                errs = f.shell.list_errors.load();
                g_list.pfnResourceBarrier(l.h, 1, &bad_ranged);
                check(f.shell.list_error == E_INVALIDARG && f.shell.list_errors == errs + 1 &&
                          l.engine.calls.load() == quiet && l.engine.refs.load() == 1,
                      "BD-500 26c: RANGED with invalid resource reports E_INVALIDARG with zero engine calls");

                l.engine.refuse_list7 = true;
                const D3D12DDIARG_RESOURCE_BARRIER_0022 mixed_no7[2] = {
                    make_transition(&o.buffer, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_DEST),
                    make_ranged(&o.buffer, D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY),
                };
                f.shell.list_error = S_OK;
                errs = f.shell.list_errors.load();
                g_list.pfnResourceBarrier(l.h, 2, mixed_no7);
                l.engine.refuse_list7 = false;
                check(f.shell.list_error == E_NOINTERFACE && f.shell.list_errors == errs + 1 &&
                          l.engine.calls.load() == quiet && l.engine.refs.load() == 1,
                      "BD-500 26c: RANGED without ID3D12GraphicsCommandList7 reports E_NOINTERFACE with zero engine calls");
                f.close(l);
            }
        }
    }

    // 27. BD-503: explicit shared ID3D12Heap (S26R BC250_SHARED_RESOURCE_HEAP) open + CreatePlacedResource for both
    //     buffers and textures, heap-only open (hres == nullptr), category enforcement, and negative control keeping
    //     committed shared buffers (BC250_SHARED_RESOURCE_BUFFER) non-placeable.
    {
        Fixture f;
        DepthEngineLayoutHarness h{};
        DepthEngineLayoutHarness::s_active = &h;
        f.context.mode = MemoryMode::RuntimeBacked;
        f.context.device8 = static_cast<ID3D12Device8*>(&f.device);
        f.context.device10 = static_cast<ID3D12Device10*>(&f.device);
        f.device.allow_placed = true;
        f.context.identity.known = true;
        for (uint8_t i = 0; i < 16; ++i) {
            f.context.identity.device_uuid[i] = static_cast<uint8_t>(0x30u + i);
            f.context.identity.driver_uuid[i] = static_cast<uint8_t>(0xB0u + i);
        }
        f.context.funcs.CreateHeapFromMemory = DepthEngineLayoutHarness::heap_from_mem;
        f.context.hooks.adopt_memory = DepthEngineLayoutHarness::adopt_mem;
        f.context.hooks.free_memory = DepthEngineLayoutHarness::free_mem;

        auto make_open = [&](const BC250_SHARED_RESOURCE& rec, bc250_umd_alloc_private& bc2a,
                             D3DDDI_OPENALLOCATIONINFO& oa, D3D12DDIARG_OPENHEAP_0003& oh) {
            const int ok = Bc250SharedResourceAllocInit(&bc2a, &rec);
            check(ok == 1, "BD-503 fixture: Bc250SharedResourceAllocInit");
            oa = {};
            oa.hAllocation = 0x7777u;
            oa.pPrivateDriverData = &bc2a;
            oa.PrivateDriverDataSize = sizeof(bc2a);
            oh = {};
            oh.NumAllocations = 1;
            oh.pOpenAllocationInfo = &oa;
            oh.pPrivateDriverData = const_cast<BC250_SHARED_RESOURCE*>(&rec);
            oh.PrivateDriverDataSize = sizeof(rec);
            oh.InitialResourceState = D3D12DDI_RESOURCE_STATE_COMMON;
        };

        // 27a. Tier 2 explicit shared heap: BUFFERS | NON_RT_DS_TEXTURES | RT_DS_TEXTURES.
        {
            BC250_SHARED_RESOURCE rec{};
            rec.Magic = BC250_SHARED_RESOURCE_MAGIC;
            rec.Version = BC250_SHARED_RESOURCE_VERSION;
            rec.Bytes = BC250_SHARED_RESOURCE_BYTES;
            rec.Dimension = BC250_SHARED_RESOURCE_HEAP;
            rec.Width = 0;
            rec.Height = rec.MipLevels = rec.ArraySize = rec.SampleCount = 1;
            rec.Usage = BC250_SR_USAGE_DEFAULT;
            rec.MiscFlags = BC250_SR_HEAP_CATEGORY_MASK;
            rec.CreateUsage = kOpenerBufferUsage;
            rec.SharingMode = BC250_SR_VK_SHARING_EXCLUSIVE;
            rec.BufferSize = 131072;
            rec.MemorySize = 131072;
            rec.MemoryAlignment = 65536;
            rec.MemoryTypeBits = 0x7;
            rec.CreatorApi = BC250_SR_CREATOR_D3D12;
            std::memcpy(rec.DeviceUuid, f.context.identity.device_uuid, 16);
            std::memcpy(rec.DriverUuid, f.context.identity.driver_uuid, 16);

            bc250_umd_alloc_private bc2a{};
            D3DDDI_OPENALLOCATIONINFO oa{};
            D3D12DDIARG_OPENHEAP_0003 oh{};
            make_open(rec, bc2a, oa, oh);

            HeapRecord opened_heap{};
            ResourceRecord opened_base{};
            const HRESULT ohr = g_core.pfnOpenHeapAndResource(
                f.hdevice, &oh, D3D12DDI_HHEAP{&opened_heap}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4001)},
                D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&opened_base});
            check(ohr == S_OK && h.last_adopt_flags == kMemoryShareable &&
                      h.last_heap_desc.Flags == D3D12_HEAP_FLAG_NONE &&
                      opened_heap.backing != nullptr && opened_heap.backing->adopted &&
                      opened_heap.backing->placeable && !opened_heap.backing->dedicated &&
                      opened_heap.backing->desc.Flags ==
                          static_cast<D3D12DDI_HEAP_FLAGS>(BC250_SR_HEAP_CATEGORY_MASK),
                  "BD-503 27a: Tier 2 shared heap opens as placeable with full category mask (D3D12_HEAP_FLAG_NONE)");

            // Place a buffer (offset 0, UAV/SRV) on the opened shared heap.
            D3D12DDIARG_CREATERESOURCE_0088 buf_desc{};
            buf_desc.ResourceType = D3D12DDI_RT_BUFFER;
            buf_desc.Width = 4096;
            buf_desc.Height = 1;
            buf_desc.DepthOrArraySize = 1;
            buf_desc.MipLevels = 1;
            buf_desc.SampleDesc = {1, 0};
            buf_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
            buf_desc.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(
                D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE | D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
            buf_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
            buf_desc.ReuseBufferGPUVA.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&opened_base};
            buf_desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0;
            ResourceRecord placed_buf{};
            const HRESULT bhr = g_core.pfnCreateHeapAndResource(
                f.hdevice, nullptr, D3D12DDI_HHEAP{}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4002)},
                &buf_desc, nullptr, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&placed_buf});
            check(bhr == S_OK && placed_buf.kind == ResourceKind::Placed && placed_buf.backing == opened_heap.backing &&
                      f.device.last_placed_desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
                      f.device.last_placed_offset == 0,
                  "BD-503 27a: placed buffer on opened shared heap succeeds");

            // Place a 2D RTV/SRV texture (offset 0, aliasing) on the opened shared heap.
            D3D12DDIARG_CREATERESOURCE_0088 rt_desc{};
            rt_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
            rt_desc.Width = 64;
            rt_desc.Height = 64;
            rt_desc.DepthOrArraySize = 1;
            rt_desc.MipLevels = 1;
            rt_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            rt_desc.SampleDesc = {1, 0};
            rt_desc.Layout = D3D12DDI_TL_UNDEFINED;
            rt_desc.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(
                D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE | D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
            rt_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST;
            rt_desc.ReuseBufferGPUVA.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&opened_base};
            rt_desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0;
            ResourceRecord placed_rt{};
            const HRESULT rhr = g_core.pfnCreateHeapAndResource(
                f.hdevice, nullptr, D3D12DDI_HHEAP{}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4003)},
                &rt_desc, nullptr, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&placed_rt});
            check(rhr == S_OK && placed_rt.kind == ResourceKind::Placed && placed_rt.backing == opened_heap.backing &&
                      f.device.last_placed_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                      (f.device.last_placed_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0,
                  "BD-503 27a: placed RTV/SRV 2D texture on opened shared heap succeeds");

            // Place a 2D DSV texture (offset 65536) on the opened shared heap.
            D3D12DDIARG_CREATERESOURCE_0088 ds_desc = rt_desc;
            ds_desc.Format = DXGI_FORMAT_D32_FLOAT;
            ds_desc.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
            ds_desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 65536;
            ResourceRecord placed_ds{};
            const HRESULT dhr = g_core.pfnCreateHeapAndResource(
                f.hdevice, nullptr, D3D12DDI_HHEAP{}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4004)},
                &ds_desc, nullptr, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&placed_ds});
            check(dhr == S_OK && placed_ds.kind == ResourceKind::Placed && f.device.last_placed_offset == 65536,
                  "BD-503 27a: placed DSV 2D texture at offset 64 KiB on opened shared heap succeeds");

            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{}, D3D12DDI_HRESOURCE{&placed_ds});
            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{}, D3D12DDI_HRESOURCE{&placed_rt});
            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{}, D3D12DDI_HRESOURCE{&placed_buf});
            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&opened_heap}, D3D12DDI_HRESOURCE{&opened_base});

            // Heap-only open (hres.pDrvPrivate == nullptr) succeeds too.
            HeapRecord heap_only{};
            const HRESULT ho_hr = g_core.pfnOpenHeapAndResource(
                f.hdevice, &oh, D3D12DDI_HHEAP{&heap_only}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4005)},
                D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{});
            check(ho_hr == S_OK && heap_only.backing && heap_only.backing->placeable && !heap_only.backing->dedicated,
                  "BD-503 27a: heap-only open (hres == nullptr) succeeds");
            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&heap_only}, D3D12DDI_HRESOURCE{});
        }

        // 27b. Negative control: committed shared buffer (BC250_SHARED_RESOURCE_BUFFER) stays non-placeable.
        {
            BC250_SHARED_RESOURCE brec{};
            brec.Magic = BC250_SHARED_RESOURCE_MAGIC;
            brec.Version = BC250_SHARED_RESOURCE_VERSION;
            brec.Bytes = BC250_SHARED_RESOURCE_BYTES;
            brec.Dimension = BC250_SHARED_RESOURCE_BUFFER;
            brec.Width = 65536;
            brec.Height = brec.MipLevels = brec.ArraySize = brec.SampleCount = 1;
            brec.Usage = BC250_SR_USAGE_DEFAULT;
            brec.BindFlags = BC250_SR_BIND_SHADER_RESOURCE | BC250_SR_BIND_UNORDERED_ACCESS;
            brec.CreateUsage = kOpenerBufferUsage;
            brec.SharingMode = BC250_SR_VK_SHARING_EXCLUSIVE;
            brec.BufferSize = 65536;
            brec.MemorySize = 65536;
            brec.MemoryAlignment = 65536;
            brec.MemoryTypeBits = 0x7;
            brec.CreatorApi = BC250_SR_CREATOR_D3D12;
            std::memcpy(brec.DeviceUuid, f.context.identity.device_uuid, 16);
            std::memcpy(brec.DriverUuid, f.context.identity.driver_uuid, 16);

            bc250_umd_alloc_private bc2a{};
            D3DDDI_OPENALLOCATIONINFO oa{};
            D3D12DDIARG_OPENHEAP_0003 oh{};
            make_open(brec, bc2a, oa, oh);

            HeapRecord opened_heap{};
            ResourceRecord opened_buf{};
            const HRESULT ohr = g_core.pfnOpenHeapAndResource(
                f.hdevice, &oh, D3D12DDI_HHEAP{&opened_heap}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4010)},
                D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&opened_buf});
            check(ohr == S_OK && h.last_heap_desc.Flags == D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS &&
                      opened_heap.backing && opened_heap.backing->adopted &&
                      !opened_heap.backing->placeable && opened_heap.backing->dedicated,
                  "BD-503 27b: committed shared buffer opens as non-placeable dedicated ALLOW_ONLY_BUFFERS");

            D3D12DDIARG_CREATERESOURCE_0088 placed_try{};
            placed_try.ResourceType = D3D12DDI_RT_BUFFER;
            placed_try.Width = 4096;
            placed_try.Height = 1;
            placed_try.DepthOrArraySize = 1;
            placed_try.MipLevels = 1;
            placed_try.SampleDesc = {1, 0};
            placed_try.Layout = D3D12DDI_TL_ROW_MAJOR;
            placed_try.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
            placed_try.ReuseBufferGPUVA.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&opened_buf};
            placed_try.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0;
            ResourceRecord refused_res{};
            const HRESULT phr = g_core.pfnCreateHeapAndResource(
                f.hdevice, nullptr, D3D12DDI_HHEAP{}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4011)},
                &placed_try, nullptr, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&refused_res});
            check(phr == E_OUTOFMEMORY,
                  "BD-503 27b negative control: CreatePlacedResource on opened committed buffer refused");
            g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&opened_heap}, D3D12DDI_HRESOURCE{&opened_buf});
        }

        // 27c. Restricted-category shared heaps: buffers-only refuses textures, and texture-only with non-null hres
        //      carries null engine buffer, returns 0 from CheckResourceVirtualAddress, admits non-RT/DS textures, and
        //      refuses placed buffers.
        {
            auto make_heap_rec = [&](uint32_t categories) {
                BC250_SHARED_RESOURCE rec{};
                rec.Magic = BC250_SHARED_RESOURCE_MAGIC;
                rec.Version = BC250_SHARED_RESOURCE_VERSION;
                rec.Bytes = BC250_SHARED_RESOURCE_BYTES;
                rec.Dimension = BC250_SHARED_RESOURCE_HEAP;
                rec.Width = 0;
                rec.Height = rec.MipLevels = rec.ArraySize = rec.SampleCount = 1;
                rec.Usage = BC250_SR_USAGE_DEFAULT;
                rec.MiscFlags = categories;
                rec.CreateUsage = kOpenerBufferUsage;
                rec.SharingMode = BC250_SR_VK_SHARING_EXCLUSIVE;
                rec.BufferSize = 131072;
                rec.MemorySize = 131072;
                rec.MemoryAlignment = 65536;
                rec.MemoryTypeBits = 0x7;
                rec.CreatorApi = BC250_SR_CREATOR_D3D12;
                std::memcpy(rec.DeviceUuid, f.context.identity.device_uuid, 16);
                std::memcpy(rec.DriverUuid, f.context.identity.driver_uuid, 16);
                return rec;
            };

            // Buffers-only shared heap (BC250_SR_HEAP_BUFFERS).
            {
                const BC250_SHARED_RESOURCE rec = make_heap_rec(BC250_SR_HEAP_BUFFERS);
                bc250_umd_alloc_private bc2a{};
                D3DDDI_OPENALLOCATIONINFO oa{};
                D3D12DDIARG_OPENHEAP_0003 oh{};
                make_open(rec, bc2a, oa, oh);
                oh.InitialResourceState = D3D12DDI_RESOURCE_STATE_RENDER_TARGET;   // ignored for heap base buffer

                HeapRecord opened_heap{};
                ResourceRecord opened_base{};
                const HRESULT ohr = g_core.pfnOpenHeapAndResource(
                    f.hdevice, &oh, D3D12DDI_HHEAP{&opened_heap},
                    D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4020)}, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{},
                    D3D12DDI_HRESOURCE{&opened_base});
                check(ohr == S_OK && h.last_heap_desc.Flags == D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS &&
                          f.device.last_placed_state == D3D12_RESOURCE_STATE_COMMON &&
                          opened_heap.backing && opened_heap.backing->placeable && opened_base.h.engine != nullptr,
                      "BD-503 27c: buffers-only shared heap opens with ALLOW_ONLY_BUFFERS and COMMON state");

                D3D12DDIARG_CREATERESOURCE_0088 buf_desc{};
                buf_desc.ResourceType = D3D12DDI_RT_BUFFER;
                buf_desc.Width = 4096;
                buf_desc.Height = 1;
                buf_desc.DepthOrArraySize = 1;
                buf_desc.MipLevels = 1;
                buf_desc.SampleDesc = {1, 0};
                buf_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
                buf_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
                buf_desc.ReuseBufferGPUVA.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&opened_base};
                ResourceRecord placed_buf{};
                const HRESULT bhr = g_core.pfnCreateHeapAndResource(
                    f.hdevice, nullptr, D3D12DDI_HHEAP{}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4021)},
                    &buf_desc, nullptr, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&placed_buf});
                check(bhr == S_OK, "BD-503 27c: buffers-only shared heap admits placed buffer");

                D3D12DDIARG_CREATERESOURCE_0088 tex_desc{};
                tex_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
                tex_desc.Width = 64;
                tex_desc.Height = 64;
                tex_desc.DepthOrArraySize = 1;
                tex_desc.MipLevels = 1;
                tex_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                tex_desc.SampleDesc = {1, 0};
                tex_desc.Layout = D3D12DDI_TL_UNDEFINED;
                tex_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST;
                tex_desc.ReuseBufferGPUVA.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&opened_base};
                ResourceRecord refused_tex{};
                const HRESULT thr = g_core.pfnCreateHeapAndResource(
                    f.hdevice, nullptr, D3D12DDI_HHEAP{}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4022)},
                    &tex_desc, nullptr, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&refused_tex});
                check(thr == E_OUTOFMEMORY, "BD-503 27c: buffers-only shared heap refuses placed texture");

                g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{}, D3D12DDI_HRESOURCE{&placed_buf});
                g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&opened_heap},
                                                 D3D12DDI_HRESOURCE{&opened_base});
            }

            // Texture-only shared heap (BC250_SR_HEAP_NON_RT_DS_TEXTURES) opened with non-null hres.
            {
                const BC250_SHARED_RESOURCE rec = make_heap_rec(BC250_SR_HEAP_NON_RT_DS_TEXTURES);
                bc250_umd_alloc_private bc2a{};
                D3DDDI_OPENALLOCATIONINFO oa{};
                D3D12DDIARG_OPENHEAP_0003 oh{};
                make_open(rec, bc2a, oa, oh);

                HeapRecord opened_heap{};
                ResourceRecord opened_base{};
                const HRESULT ohr = g_core.pfnOpenHeapAndResource(
                    f.hdevice, &oh, D3D12DDI_HHEAP{&opened_heap},
                    D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4030)}, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{},
                    D3D12DDI_HRESOURCE{&opened_base});
                const uint32_t errs_before = f.shell.device_errors.load();
                const D3D12DDI_GPU_VIRTUAL_ADDRESS base_va =
                    g_core.pfnCheckResourceVirtualAddress(f.hdevice, D3D12DDI_HRESOURCE{&opened_base});
                check(ohr == S_OK && h.last_heap_desc.Flags == D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES &&
                          opened_heap.backing && opened_heap.backing->placeable && opened_base.h.engine == nullptr &&
                          base_va == 0 && f.shell.device_errors.load() == errs_before,
                      "BD-503 27c: texture-only shared heap with non-null hres has null engine buffer and "
                      "CheckResourceVirtualAddress returns 0 without error");

                D3D12DDIARG_CREATERESOURCE_0088 tex_desc{};
                tex_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
                tex_desc.Width = 64;
                tex_desc.Height = 64;
                tex_desc.DepthOrArraySize = 1;
                tex_desc.MipLevels = 1;
                tex_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                tex_desc.SampleDesc = {1, 0};
                tex_desc.Layout = D3D12DDI_TL_UNDEFINED;
                tex_desc.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
                tex_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST;
                tex_desc.ReuseBufferGPUVA.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&opened_base};
                ResourceRecord placed_tex{};
                const HRESULT thr = g_core.pfnCreateHeapAndResource(
                    f.hdevice, nullptr, D3D12DDI_HHEAP{}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4031)},
                    &tex_desc, nullptr, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&placed_tex});
                check(thr == S_OK && placed_tex.kind == ResourceKind::Placed,
                      "BD-503 27c: texture-only shared heap admits placed non-RT/DS texture");

                D3D12DDIARG_CREATERESOURCE_0088 buf_desc{};
                buf_desc.ResourceType = D3D12DDI_RT_BUFFER;
                buf_desc.Width = 4096;
                buf_desc.Height = 1;
                buf_desc.DepthOrArraySize = 1;
                buf_desc.MipLevels = 1;
                buf_desc.SampleDesc = {1, 0};
                buf_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
                buf_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
                buf_desc.ReuseBufferGPUVA.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&opened_base};
                ResourceRecord refused_buf{};
                const HRESULT bhr = g_core.pfnCreateHeapAndResource(
                    f.hdevice, nullptr, D3D12DDI_HHEAP{}, D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4032)},
                    &buf_desc, nullptr, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&refused_buf});
                check(bhr == E_OUTOFMEMORY, "BD-503 27c: texture-only shared heap refuses placed buffer");

                g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{}, D3D12DDI_HRESOURCE{&placed_tex});
                g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&opened_heap},
                                                 D3D12DDI_HRESOURCE{&opened_base});
            }
        }

        // 27d. BD-576: UpdateTileMappings accepts opened placeable shared heaps and refuses non-placeable
        //      opened dedicated shared buffers.
        {
            Objects objects(&f.context);
            ResourceRecord reserved_buf{};
            reserved_buf.h = objects.header(&f.context, Tag::Resource);
            reserved_buf.desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            reserved_buf.desc.Width = 65536;
            reserved_buf.kind = ResourceKind::Reserved;
            FakeQueue queue;
            FakeFence fence;
            EngineQueue q{};
            q.context = &f.context; q.queue = &queue; q.fence = &fence;
            q.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            const D3D12DDI_TILED_RESOURCE_COORDINATE start{0, 0, 0, 0};
            const D3D12DDI_TILE_REGION_SIZE size{1, FALSE, 0, 0, 0};
            const D3D12DDI_TILE_RANGE_FLAGS range_flag = D3D12DDI_TILE_RANGE_FLAG_NONE;
            const UINT heap_offset = 0;
            const UINT tile_count = 1;

            // Placeable opened shared heap -> UpdateTileMappings succeeds and forwards the engine heap.
            {
                BC250_SHARED_RESOURCE hrec{};
                hrec.Magic = BC250_SHARED_RESOURCE_MAGIC;
                hrec.Version = BC250_SHARED_RESOURCE_VERSION;
                hrec.Bytes = BC250_SHARED_RESOURCE_BYTES;
                hrec.Dimension = BC250_SHARED_RESOURCE_HEAP;
                hrec.Width = 0;
                hrec.Height = hrec.MipLevels = hrec.ArraySize = hrec.SampleCount = 1;
                hrec.Usage = BC250_SR_USAGE_DEFAULT;
                hrec.MiscFlags = BC250_SR_HEAP_CATEGORY_MASK;
                hrec.CreateUsage = kOpenerBufferUsage;
                hrec.SharingMode = BC250_SR_VK_SHARING_EXCLUSIVE;
                hrec.BufferSize = 131072;
                hrec.MemorySize = 131072;
                hrec.MemoryAlignment = 65536;
                hrec.MemoryTypeBits = 0x7;
                hrec.CreatorApi = BC250_SR_CREATOR_D3D12;
                std::memcpy(hrec.DeviceUuid, f.context.identity.device_uuid, 16);
                std::memcpy(hrec.DriverUuid, f.context.identity.driver_uuid, 16);
                bc250_umd_alloc_private bc2a{};
                D3DDDI_OPENALLOCATIONINFO oa{};
                D3D12DDIARG_OPENHEAP_0003 oh{};
                make_open(hrec, bc2a, oa, oh);
                HeapRecord opened_heap{};
                const HRESULT ohr = g_core.pfnOpenHeapAndResource(
                    f.hdevice, &oh, D3D12DDI_HHEAP{&opened_heap},
                    D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4040)},
                    D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{});
                check(ohr == S_OK && h.last_adopt_flags == kMemoryShareable && opened_heap.backing &&
                          opened_heap.backing->adopted && opened_heap.backing->placeable,
                      "BD-576 27d: placeable shared heap opens cleanly");
                const uint32_t errs_before = f.shell.device_errors.load();
                const HRESULT uhr = update_tile_mappings(
                    &q, D3D12DDI_HRESOURCE{&reserved_buf}, 1, &start, &size, D3D12DDI_HHEAP{&opened_heap}, 1,
                    &range_flag, &heap_offset, &tile_count, D3D12DDI_TILE_MAPPING_FLAG_NONE);
                check(uhr == S_OK && queue.update_tile_mappings_calls == 1 &&
                          queue.last_tile_heap == opened_heap.backing->heap &&
                          f.shell.device_errors.load() == errs_before,
                      "BD-576 27d: UpdateTileMappings accepts opened placeable shared heap");
                g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&opened_heap}, D3D12DDI_HRESOURCE{});
            }

            // Non-placeable opened dedicated shared buffer -> UpdateTileMappings still refused.
            {
                BC250_SHARED_RESOURCE brec{};
                brec.Magic = BC250_SHARED_RESOURCE_MAGIC;
                brec.Version = BC250_SHARED_RESOURCE_VERSION;
                brec.Bytes = BC250_SHARED_RESOURCE_BYTES;
                brec.Dimension = BC250_SHARED_RESOURCE_BUFFER;
                brec.Width = 65536;
                brec.Height = brec.MipLevels = brec.ArraySize = brec.SampleCount = 1;
                brec.Usage = BC250_SR_USAGE_DEFAULT;
                brec.BindFlags = BC250_SR_BIND_SHADER_RESOURCE | BC250_SR_BIND_UNORDERED_ACCESS;
                brec.CreateUsage = kOpenerBufferUsage;
                brec.SharingMode = BC250_SR_VK_SHARING_EXCLUSIVE;
                brec.BufferSize = 65536;
                brec.MemorySize = 65536;
                brec.MemoryAlignment = 65536;
                brec.MemoryTypeBits = 0x7;
                brec.CreatorApi = BC250_SR_CREATOR_D3D12;
                std::memcpy(brec.DeviceUuid, f.context.identity.device_uuid, 16);
                std::memcpy(brec.DriverUuid, f.context.identity.driver_uuid, 16);
                bc250_umd_alloc_private bc2a{};
                D3DDDI_OPENALLOCATIONINFO oa{};
                D3D12DDIARG_OPENHEAP_0003 oh{};
                make_open(brec, bc2a, oa, oh);
                HeapRecord opened_heap{};
                ResourceRecord opened_buf{};
                const HRESULT ohr = g_core.pfnOpenHeapAndResource(
                    f.hdevice, &oh, D3D12DDI_HHEAP{&opened_heap},
                    D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(0x4041)},
                    D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&opened_buf});
                check(ohr == S_OK && h.last_adopt_flags == (kMemoryDedicated | kMemoryShareable) &&
                          opened_heap.backing && opened_heap.backing->adopted && !opened_heap.backing->placeable,
                      "BD-576 27d: dedicated shared buffer opens non-placeable");
                const uint32_t errs_before = f.shell.device_errors.load();
                const HRESULT uhr = update_tile_mappings(
                    &q, D3D12DDI_HRESOURCE{&reserved_buf}, 1, &start, &size, D3D12DDI_HHEAP{&opened_heap}, 1,
                    &range_flag, &heap_offset, &tile_count, D3D12DDI_TILE_MAPPING_FLAG_NONE);
                check(uhr == E_INVALIDARG && queue.update_tile_mappings_calls == 1 &&
                          f.shell.device_errors.load() == errs_before + 1,
                      "BD-576 27d negative control: UpdateTileMappings refuses non-placeable opened buffer");
                g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&opened_heap},
                                                 D3D12DDI_HRESOURCE{&opened_buf});
            }

            // Dedicated cross-adapter 2D row-major textures (CPU-visible and non-CPU-visible) pass kMemoryDedicated,
            // open non-placeable, and are refused by UpdateTileMappings.
            for (const bool cpu_vis : {true, false}) {
                BC250_GDI_PRIVATE gdi{};
                gdi.Surface.Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC;
                gdi.Surface.Version = 1;
                gdi.Surface.Width = 64;
                gdi.Surface.Height = 64;
                gdi.Surface.Pitch = 256;
                gdi.Surface.Format = AMDGPU_WDDM_D3DDDI_A8B8G8R8;
                gdi.Surface.Size = 65536;
                gdi.Magic = BC250_GDI_PRIVATE_MAGIC;
                gdi.Type = cpu_vis ? BC250_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER
                                   : BC250_GDISURFACE_TEXTURE_CROSSADAPTER;
                D3DDDI_OPENALLOCATIONINFO oa{};
                oa.hAllocation = cpu_vis ? 0x9003u : 0x9004u;
                oa.pPrivateDriverData = &gdi;
                oa.PrivateDriverDataSize = sizeof(gdi);
                D3D12DDIARG_OPENHEAP_0003 oh{};
                oh.NumAllocations = 1;
                oh.pOpenAllocationInfo = &oa;
                oh.pPrivateDriverData = nullptr;
                oh.PrivateDriverDataSize = 0;
                h.last_adopt_flags = 0;
                HeapRecord opened_heap{};
                ResourceRecord opened_tex{};
                const HRESULT ohr = g_core.pfnOpenHeapAndResource(
                    f.hdevice, &oh, D3D12DDI_HHEAP{&opened_heap},
                    D3D12DDI_HRTRESOURCE{reinterpret_cast<void*>(static_cast<uintptr_t>(cpu_vis ? 0x4042u : 0x4043u))},
                    D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, D3D12DDI_HRESOURCE{&opened_tex});
                const uint32_t want_flags = cpu_vis ? (kMemoryDedicated | kMemoryShareable | kMemoryCpuVisible)
                                                    : (kMemoryDedicated | kMemoryShareable);
                check(ohr == S_OK && h.last_adopt_flags == want_flags && opened_heap.backing &&
                          opened_heap.backing->adopted && !opened_heap.backing->placeable,
                      "BD-576 27d: cross-adapter 2D texture (cpu_vis=%u) adopts with kMemoryDedicated and non-placeable",
                      cpu_vis ? 1u : 0u);
                const uint32_t errs_before = f.shell.device_errors.load();
                const HRESULT uhr = update_tile_mappings(
                    &q, D3D12DDI_HRESOURCE{&reserved_buf}, 1, &start, &size, D3D12DDI_HHEAP{&opened_heap}, 1,
                    &range_flag, &heap_offset, &tile_count, D3D12DDI_TILE_MAPPING_FLAG_NONE);
                check(uhr == E_INVALIDARG && queue.update_tile_mappings_calls == 1 &&
                          f.shell.device_errors.load() == errs_before + 1,
                      "BD-576 27d negative control: UpdateTileMappings refuses cross-adapter 2D texture (cpu_vis=%u)",
                      cpu_vis ? 1u : 0u);
                g_core.pfnDestroyHeapAndResource(f.hdevice, D3D12DDI_HHEAP{&opened_heap},
                                                 D3D12DDI_HRESOURCE{&opened_tex});
            }
        }

        f.context.hooks.adopt_memory = nullptr;
        f.context.hooks.free_memory = nullptr;
        DepthEngineLayoutHarness::s_active = nullptr;
    }

    // 28. Batch 17 G5: committed RT/DS initial layout post-discard transitions and UMH tile hardening.
    {
        // 28a: Committed RT/DS post-discard transitions match initial state and skip redundant barriers.
        struct InitCase {
            const char* name;
            D3D12_RESOURCE_FLAGS flags;
            uint32_t linear_pitch;
            D3D12DDI_BARRIER_LAYOUT layout;
            bool expect_barrier;
            D3D12_RESOURCE_STATES expect_before;
            D3D12_RESOURCE_STATES expect_after;
        };
        const InitCase cases[] = {
            {"RT COMMON", D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, 0, D3D12DDI_BARRIER_LAYOUT_COMMON, true,
             D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON},
            {"RT LEGACY_COPY_DEST", D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, 0, D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST,
             true, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST},
            {"RT UNORDERED_ACCESS", D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
             0, D3D12DDI_BARRIER_LAYOUT_UNORDERED_ACCESS, true, D3D12_RESOURCE_STATE_RENDER_TARGET,
             D3D12_RESOURCE_STATE_UNORDERED_ACCESS},
            {"RT LEGACY_SHADER_RESOURCE", D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, 0,
             D3D12DDI_BARRIER_LAYOUT_LEGACY_SHADER_RESOURCE, true, D3D12_RESOURCE_STATE_RENDER_TARGET,
             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE},
            {"RT LEGACY_PIXEL_SHADER_RESOURCE", D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, 0,
             D3D12DDI_BARRIER_LAYOUT_LEGACY_PIXEL_SHADER_RESOURCE, true, D3D12_RESOURCE_STATE_RENDER_TARGET,
             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE},
            {"RT RENDER_TARGET (zero barrier)", D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, 0,
             D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET, false, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON},
            {"RT SIMULTANEOUS COMMON (zero barrier)",
             D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS, 0,
             D3D12DDI_BARRIER_LAYOUT_COMMON, false, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON},
            {"RT linear COMMON (zero barrier)", D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, 256,
             D3D12DDI_BARRIER_LAYOUT_COMMON, false, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON},
            {"RT UNDEFINED (zero barrier)", D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, 0,
             D3D12DDI_BARRIER_LAYOUT_UNDEFINED, false, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON},
            {"DS COMMON", D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, 0, D3D12DDI_BARRIER_LAYOUT_COMMON, true,
             D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON},
            {"DS DEPTH_STENCIL_WRITE (zero barrier)", D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, 0,
             D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE, false, D3D12_RESOURCE_STATE_COMMON,
             D3D12_RESOURCE_STATE_COMMON},
            {"DS DEPTH_STENCIL_READ", D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, 0,
             D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_READ, true, D3D12_RESOURCE_STATE_DEPTH_WRITE,
             D3D12_RESOURCE_STATE_DEPTH_READ},
            {"DS LEGACY_COPY_DEST", D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, 0, D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST,
             true, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_DEST},
        };
        for (const InitCase& tc : cases) {
            Fixture f;
            Objects objects(&f.context);
            objects.texture.kind = ResourceKind::Committed;
            objects.texture.desc.Flags = tc.flags;
            objects.texture.linear_row_pitch = tc.linear_pitch;
            FakeQueue queue, iq_eng;
            FakeFence fence, iq_fence, init_fence;
            FakeAllocator allocator;
            FakeList init_list;
            init_list.caller = self;
            EngineQueue q{}, iq{};
            q.context = iq.context = &f.context;
            q.queue = &queue; q.fence = &fence; q.type = D3D12_COMMAND_LIST_TYPE_DIRECT; q.id = 1; q.slot = 0;
            iq.queue = &iq_eng; iq.fence = &iq_fence; iq.type = D3D12_COMMAND_LIST_TYPE_DIRECT; iq.id = 2; iq.slot = 1;
            f.context.queues[0] = &q; f.context.queues[1] = &iq; f.context.queue_mask = 3;
            f.context.init_queue.store(&iq);
            f.context.init_fence = &init_fence;
            f.context.init_lists.push_back({&allocator, &init_list, 0});
            ListBox& application = f.list();
            f.reset(application); f.close(application);
            queue_initialization(&f.context, &objects.texture, tc.layout);
            const HRESULT hr = execute_command_lists(&q, 1, &application.h);
            const bool barrier_ok =
                tc.expect_barrier
                    ? (init_list.legacy_transition_count == 1 &&
                       init_list.last_transition.pResource == static_cast<ID3D12Resource*>(objects.texture.h.engine) &&
                       init_list.last_transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES &&
                       init_list.last_transition.StateBefore == tc.expect_before &&
                       init_list.last_transition.StateAfter == tc.expect_after)
                    : (init_list.legacy_transition_count == 0);
            check(hr == S_OK && init_list.discard_calls == 1 && barrier_ok,
                  "28a init layout (%s): hr=%08lx discards=%u transitions=%u (before=%#x after=%#x)",
                  tc.name, static_cast<unsigned long>(hr), init_list.discard_calls, init_list.legacy_transition_count,
                  static_cast<unsigned>(init_list.last_transition.StateBefore),
                  static_cast<unsigned>(init_list.last_transition.StateAfter));
            release_initialization(&f.context);
            f.context.init_queue.store(nullptr);
            f.context.queues[0] = f.context.queues[1] = nullptr; f.context.queue_mask = 0;
        }
        // Pure mapping edge cases.
        {
            D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_COMMON;
            check(!initial_layout_to_resource_state(D3D12DDI_BARRIER_LAYOUT_UNDEFINED, &st) &&
                      !initial_layout_to_resource_state(static_cast<D3D12DDI_BARRIER_LAYOUT>(0x800000ffu), &st) &&
                      initial_layout_to_resource_state(D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_SOURCE, &st) &&
                      st == D3D12_RESOURCE_STATE_COPY_SOURCE &&
                      initial_layout_to_resource_state(D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE, &st) &&
                      st == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE &&
                      initial_layout_to_resource_state(D3D12DDI_BARRIER_LAYOUT_RESOLVE_DEST, &st) &&
                      st == D3D12_RESOURCE_STATE_RESOLVE_DEST &&
                      initial_layout_to_resource_state(D3D12DDI_BARRIER_LAYOUT_SHADING_RATE_SOURCE, &st) &&
                      st == D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE,
                  "28a initial_layout_to_resource_state covers queue-specific, resolve, shading rate, and invalid");
        }

        // 28b: CopyTileMappings zero-tile no-op and CopyTiles refusal diagnostics.
        {
            Fixture f;
            Objects objects(&f.context);
            ResourceRecord tiled2{};
            tiled2.h = objects.header(&f.context, Tag::Resource);
            tiled2.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            tiled2.kind = ResourceKind::Reserved;
            FakeQueue queue;
            FakeFence fence;
            EngineQueue q{};
            q.context = &f.context; q.queue = &queue; q.fence = &fence;
            q.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            const D3D12DDI_TILED_RESOURCE_COORDINATE origin{0, 0, 0, 0};
            const D3D12DDI_TILE_REGION_SIZE zero_tiles{0, FALSE, 0, 0, 0};
            const D3D12DDI_TILE_REGION_SIZE two_tiles{2, FALSE, 0, 0, 0};

            auto hres = [](ResourceRecord& r) { return D3D12DDI_HRESOURCE{&r}; };

            // Zero-tile CopyTileMappings on valid reserved resources is a valid no-op.
            const HRESULT hr_noop = copy_tile_mappings(&q, hres(tiled2), &origin, hres(objects.tiled), &origin,
                                                       &zero_tiles, D3D12DDI_TILE_MAPPING_FLAG_NONE);
            check(hr_noop == S_OK && queue.copy_tile_mappings_calls == 0 && queue.signal_calls == 0 &&
                      f.shell.device_errors == 0,
                  "28b CopyTileMappings NumTiles==0 is a S_OK no-op (hr=%08lx, calls=%u, signals=%u, errs=%u)",
                  static_cast<unsigned long>(hr_noop), queue.copy_tile_mappings_calls, queue.signal_calls,
                  f.shell.device_errors.load());

            // Validation still fires before the zero-tile early return.
            const HRESULT hr_bad_src = copy_tile_mappings(&q, hres(tiled2), &origin, hres(objects.texture), &origin,
                                                          &zero_tiles, D3D12DDI_TILE_MAPPING_FLAG_NONE);
            const HRESULT hr_bad_flag = copy_tile_mappings(
                &q, hres(tiled2), &origin, hres(objects.tiled), &origin, &zero_tiles,
                static_cast<D3D12DDI_TILE_MAPPING_FLAGS>(0x80));
            check(hr_bad_src == E_INVALIDARG && hr_bad_flag == E_INVALIDARG && queue.copy_tile_mappings_calls == 0 &&
                      f.shell.device_errors == 2,
                  "28b CopyTileMappings validates handles and flags even when NumTiles==0");

            // Non-zero CopyTileMappings forwards and signals the queue.
            const HRESULT hr_copy = copy_tile_mappings(&q, hres(tiled2), &origin, hres(objects.tiled), &origin,
                                                       &two_tiles, D3D12DDI_TILE_MAPPING_FLAG_NONE);
            check(hr_copy == S_OK && queue.copy_tile_mappings_calls == 1 && queue.signal_calls == 1 &&
                      f.shell.device_errors == 2,
                  "28b CopyTileMappings NumTiles==2 forwards to queue and signals");

            // CopyTiles refusals report list error E_INVALIDARG without forwarding to backend.
            ListBox& l = f.list();
            f.reset(l);
            const uint64_t calls_before = l.engine.calls.load();
            const uint32_t list_errs_before = f.shell.list_errors.load();
            g_list.pfnCopyTiles(l.h, hres(objects.texture), &origin, &two_tiles, hres(objects.buffer), 0,
                                D3D12DDI_TILE_COPY_FLAG_NONE);
            g_list.pfnCopyTiles(l.h, hres(objects.tiled), &origin, &two_tiles, hres(objects.texture), 0,
                                D3D12DDI_TILE_COPY_FLAG_NONE);
            g_list.pfnCopyTiles(l.h, hres(objects.tiled), nullptr, &two_tiles, hres(objects.buffer), 0,
                                D3D12DDI_TILE_COPY_FLAG_NONE);
            g_list.pfnCopyTiles(l.h, hres(objects.tiled), &origin, nullptr, hres(objects.buffer), 0,
                                D3D12DDI_TILE_COPY_FLAG_NONE);
            g_list.pfnCopyTiles(l.h, hres(objects.tiled), &origin, &two_tiles, hres(objects.buffer), 0,
                                static_cast<D3D12DDI_TILE_COPY_FLAGS>(0x80));
            g_list.pfnCopyTiles(
                l.h, hres(objects.tiled), &origin, &two_tiles, hres(objects.buffer), 0,
                static_cast<D3D12DDI_TILE_COPY_FLAGS>(
                    D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE |
                    D3D12DDI_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER));
            check(l.engine.calls.load() == calls_before && f.shell.list_errors.load() == list_errs_before + 6 &&
                      f.shell.list_error == E_INVALIDARG,
                  "28b CopyTiles refuses all 6 invalid argument combinations with E_INVALIDARG and zero backend calls");

            // BD-558: CopyTiles admits Reserved, Placed/Committed buffers, and Placed/Committed 64KB-swizzled
            // textures (with xa_emulation == 0), while refusing UNKNOWN/ROW_MAJOR textures, xa_emulation, and Opened.
            auto make_target = [&](ResourceKind kind, D3D12_RESOURCE_DIMENSION dim, D3D12_TEXTURE_LAYOUT layout,
                                   uint32_t xa = 0) {
                ResourceRecord r{};
                r.h = objects.header(&f.context, Tag::Resource);
                r.kind = kind;
                r.desc.Dimension = dim;
                r.desc.Layout = layout;
                r.xa_emulation = xa;
                return r;
            };
            ResourceRecord admitted[5] = {
                make_target(ResourceKind::Placed, D3D12_RESOURCE_DIMENSION_BUFFER, D3D12_TEXTURE_LAYOUT_ROW_MAJOR),
                make_target(ResourceKind::Placed, D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                            D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE),
                make_target(ResourceKind::Placed, D3D12_RESOURCE_DIMENSION_TEXTURE3D,
                            D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE),
                make_target(ResourceKind::Committed, D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                            D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE),
                make_target(ResourceKind::Committed, D3D12_RESOURCE_DIMENSION_BUFFER, D3D12_TEXTURE_LAYOUT_ROW_MAJOR),
            };
            const uint64_t ok_calls_before = l.engine.calls.load();
            const uint32_t ok_errs_before = f.shell.list_errors.load();
            for (ResourceRecord& target : admitted) {
                g_list.pfnCopyTiles(l.h, hres(target), &origin, &two_tiles, hres(objects.buffer), 0,
                                    D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE);
            }
            check(l.engine.calls.load() == ok_calls_before + 5 && f.shell.list_errors.load() == ok_errs_before,
                  "BD-558 CopyTiles admits Placed/Committed buffers and 64KB-swizzled 2D/3D textures (calls=%llu, errs=%u)",
                  static_cast<unsigned long long>(l.engine.calls.load() - ok_calls_before),
                  f.shell.list_errors.load() - ok_errs_before);

            ResourceRecord refused[5] = {
                make_target(ResourceKind::Placed, D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_TEXTURE_LAYOUT_UNKNOWN),
                make_target(ResourceKind::Committed, D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_TEXTURE_LAYOUT_UNKNOWN),
                make_target(ResourceKind::Placed, D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_TEXTURE_LAYOUT_ROW_MAJOR),
                make_target(ResourceKind::Placed, D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                            D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE, 1u),
                make_target(ResourceKind::Opened, D3D12_RESOURCE_DIMENSION_BUFFER, D3D12_TEXTURE_LAYOUT_ROW_MAJOR),
            };
            const uint64_t bad_calls_before = l.engine.calls.load();
            const uint32_t bad_errs_before = f.shell.list_errors.load();
            for (ResourceRecord& target : refused) {
                g_list.pfnCopyTiles(l.h, hres(target), &origin, &two_tiles, hres(objects.buffer), 0,
                                    D3D12DDI_TILE_COPY_FLAG_NONE);
            }
            check(l.engine.calls.load() == bad_calls_before && f.shell.list_errors.load() == bad_errs_before + 5 &&
                      f.shell.list_error == E_INVALIDARG,
                  "BD-558 CopyTiles still refuses UNKNOWN/ROW_MAJOR textures, xa_emulation and Opened (calls=%llu, errs=%u)",
                  static_cast<unsigned long long>(l.engine.calls.load() - bad_calls_before),
                  f.shell.list_errors.load() - bad_errs_before);
        }

        // BD-585: graphics (DIRECT/BUNDLE) command lists MUST bind to D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D table 0
        // (kGraphicsListTable == 0) so HLK GetDDITable(COMMAND_LIST_3D, 0) hooks intercept DIRECT lists, while
        // COMPUTE/COPY bind to table 1 (kComputeListTable == 1) and reject graphics-only slots.
        {
            check(kGraphicsListTable == 0u && kComputeListTable == 1u,
                  "BD-585 list table constants: graphics=0 compute=1 (got %u/%u)", kGraphicsListTable,
                  kComputeListTable);
            struct BindCapture {
                Shell* shell;
                uint32_t last_table{UINT32_MAX};
                uint32_t bind_calls{0};
                static void APIENTRY on_device_error(void* p, HRESULT hr) {
                    device_error(static_cast<BindCapture*>(p)->shell, hr);
                }
                static void APIENTRY on_list_error(void* p, D3D12DDI_HRTCOMMANDLIST list, HRESULT hr) {
                    list_error(static_cast<BindCapture*>(p)->shell, list, hr);
                }
                static BOOL APIENTRY on_device_lost(void* p) {
                    return device_lost(static_cast<BindCapture*>(p)->shell);
                }
                static HRESULT APIENTRY bind(void* p, D3D12DDI_HRTCOMMANDLIST, uint32_t table_index) {
                    auto* self = static_cast<BindCapture*>(p);
                    self->last_table = table_index;
                    ++self->bind_calls;
                    return S_OK;
                }
            };
            FakeList fake_lists[4];
            Fixture f;
            f.device.created_lists = fake_lists;
            f.device.created_list_count = 4;
            BindCapture cap{&f.shell};
            const ShellHooks saved_hooks = f.context.hooks;
            f.context.device4 = &f.device;
            f.context.hooks.shell = &cap;
            f.context.hooks.report_device_error = BindCapture::on_device_error;
            f.context.hooks.report_list_error = BindCapture::on_list_error;
            f.context.hooks.is_device_lost = BindCapture::on_device_lost;
            f.context.hooks.bind_list_table = BindCapture::bind;
            const struct {
                const char* name;
                D3D12DDI_COMMAND_LIST_TYPE type;
                D3D12DDI_COMMAND_QUEUE_FLAGS flags;
                uint32_t expected_table;
            } list_cases[4] = {
                {"DIRECT", D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_3D, kGraphicsListTable},
                {"BUNDLE", D3D12DDI_COMMAND_LIST_TYPE_BUNDLE, D3D12DDI_COMMAND_QUEUE_FLAG_3D, kGraphicsListTable},
                {"COMPUTE", D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, kComputeListTable},
                {"COPY", D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_COPY, kComputeListTable},
            };
            const uint32_t live_before = f.context.live.load();
            bool refs_clean = true;
            for (uint32_t i = 0; i < 4; ++i) {
                CommandListRecord rec{};
                D3D12DDIARG_CREATE_COMMAND_LIST_0040 args{};
                args.Type = list_cases[i].type;
                args.QueueFlags = list_cases[i].flags;
                args.NodeMask = 0;
                cap.last_table = UINT32_MAX;
                const HRESULT hr = g_core.pfnCreateCommandList(f.hdevice, &args, {&rec}, {&rec});
                check(hr == S_OK && cap.last_table == list_cases[i].expected_table &&
                          rec.table == list_cases[i].expected_table,
                      "BD-585 CreateCommandList(%s) binds TableNum=%u (hr=%08lx bound=%u rec=%u)", list_cases[i].name,
                      list_cases[i].expected_table, static_cast<unsigned long>(hr), cap.last_table, rec.table);
                if (hr == S_OK) g_core.pfnDestroyCommandList(f.hdevice, {&rec});
                if (fake_lists[i].refs.load() != 1) refs_clean = false;
            }
            f.context.hooks = saved_hooks;
            check(cap.bind_calls == 4 && f.context.live.load() == live_before && refs_clean,
                  "BD-585 CreateCommandList/DestroyCommandList balanced with zero COM ref leaks (binds=%u live_delta=%u)",
                  cap.bind_calls, f.context.live.load() - live_before);

            // Verify TableNum 0 (g_list) forwards reserved root UAV indices 32..63 cleanly, while TableNum 1
            // (g_compute_list) rejects graphics-only slots with E_INVALIDARG and zero backend calls.
            Fixture f2;
            ListBox& direct = f2.list(D3D12_COMMAND_LIST_TYPE_DIRECT);
            f2.reset(direct);
            const uint32_t errs_before = f2.shell.list_errors.load();
            const uint64_t direct_calls_before = direct.engine.calls.load();
            for (UINT idx = 32; idx < 64; ++idx) {
                const D3D12_GPU_VIRTUAL_ADDRESS va = 0x10000000ULL + static_cast<uint64_t>(idx) * 256ULL;
                g_list.pfnSetGraphicsRootUnorderedAccessView(direct.h, idx, va);
                g_list.pfnSetComputeRootUnorderedAccessView(direct.h, idx, va);
            }
            check(f2.shell.list_errors.load() == errs_before &&
                      direct.engine.calls.load() == direct_calls_before + 64 &&
                      direct.engine.log.find("SetGraphicsRootUnorderedAccessView(32,") != std::string::npos &&
                      direct.engine.log.find("SetComputeRootUnorderedAccessView(32,") != std::string::npos &&
                      direct.engine.log.find("SetGraphicsRootUnorderedAccessView(63,") != std::string::npos &&
                      direct.engine.log.find("SetComputeRootUnorderedAccessView(63,") != std::string::npos,
                  "BD-585 TableNum 0 forwards all 64 reserved root UAV calls 32..63 (calls=%llu errs=%u)",
                  static_cast<unsigned long long>(direct.engine.calls.load() - direct_calls_before),
                  f2.shell.list_errors.load() - errs_before);

            ListBox& comp = f2.list(D3D12_COMMAND_LIST_TYPE_COMPUTE);
            comp.record.table = kComputeListTable;
            f2.reset(comp);
            const uint64_t comp_calls_before = comp.engine.calls.load();
            const FLOAT rgba[4]{};
            bool all_rejected = true;
            const auto expect_compute_reject = [&](auto&& fn) {
                const uint32_t before = f2.shell.list_errors.load();
                f2.shell.list_error = S_OK;
                fn();
                if (f2.shell.list_errors.load() != before + 1 || f2.shell.list_error.load() != E_INVALIDARG)
                    all_rejected = false;
            };
            expect_compute_reject([&] { g_compute_list.pfnDrawInstanced(comp.h, 3, 1, 0, 0); });
            expect_compute_reject([&] { g_compute_list.pfnSetGraphicsRootUnorderedAccessView(comp.h, 32, 0x10000000ULL); });
            expect_compute_reject(
                [&] { g_compute_list.pfnClearRenderTargetView(comp.h, D3D12DDI_CPU_DESCRIPTOR_HANDLE{1}, rgba, 0, nullptr); });
            check(all_rejected && comp.engine.calls.load() == comp_calls_before,
                  "BD-585 TableNum 1 (compute) rejects each graphics-only slot with E_INVALIDARG and zero backend calls "
                  "(calls=%llu)",
                  static_cast<unsigned long long>(comp.engine.calls.load() - comp_calls_before));
        }

        // Wave 4A: lockless producer publish() Dekker fast-path + typed DDI 0114 install_direct_list (22 graphics +
        // 7 compute slots across kGraphicsListTable and kComputeListTable).
        {
            Fixture f;
            check(f.on(2, 1u << 16), "Wave 4A Dekker fixture replay on");
            ListBox& l = f.list(D3D12_COMMAND_LIST_TYPE_DIRECT);
            l.engine.quiet = true;
            // 200 cycles of sub-wake_bytes bursts followed by CloseCommandList (wake_for()) and Reset (drain).
            bool all_ok = true;
            for (uint32_t round = 0; round < 200; ++round) {
                f.reset(l);
                const uint64_t calls_before = l.engine.calls.load();
                const uint32_t n = 1u + (round % 19u); // small bursts strictly below wake_bytes
                for (uint32_t k = 0; k < n; ++k) {
                    g_list.pfnDrawInstanced(l.h, 3, 1, k, 0);
                }
                g_list.pfnCloseCommandList(l.h);
                // Drain via replay_drain_list (emulates ExecuteCommandLists / Reset waiting on worker).
                replay_drain_list(f.replay(), &l.record, Drain::Reset);
                if (l.engine.calls.load() != calls_before + n + 1) {
                    all_ok = false;
                    break;
                }
                if (round % 25 == 0) Sleep(1); // let worker enter sleeping WaitOnAddress between bursts
            }
            check(all_ok, "Wave 4A publish() fast-path Dekker stress: 200 sub-wake_bytes cycles drained with 0 lost wakes");
            f.off();

#if defined(D3D12DDI_BUILD_VERSION_0119)
            // Build typed 0114 graphics (table 0) and compute (table 1) tables with countable fallbacks and verify
            // install_direct_list installs all 33 slots on table 0 and 13 compute slots on table 1 without touching
            // table 1's graphics rejection slots.
            static std::atomic<uint32_t> fb_gfx{0}, fb_comp{0};
            fb_gfx = 0;
            fb_comp = 0;
            struct Fb0114 {
                static void APIENTRY draw(D3D12DDI_API_HCOMMANDLIST, UINT, UINT, UINT, UINT) { ++fb_gfx; }
                static void APIENTRY draw_idx(D3D12DDI_API_HCOMMANDLIST, UINT, UINT, UINT, INT, UINT) { ++fb_gfx; }
                static void APIENTRY mesh(D3D12DDI_API_HCOMMANDLIST, UINT, UINT, UINT) { ++fb_gfx; }
                static void APIENTRY topo(D3D12DDI_API_HCOMMANDLIST, D3D12DDI_PRIMITIVE_TOPOLOGY) { ++fb_gfx; }
                static void APIENTRY vp(D3D12DDI_API_HCOMMANDLIST, UINT, const D3D12DDI_VIEWPORT*) { ++fb_gfx; }
                static void APIENTRY sc(D3D12DDI_API_HCOMMANDLIST, UINT, const D3D12DDI_RECT*) { ++fb_gfx; }
                static void APIENTRY bf(D3D12DDI_API_HCOMMANDLIST, const FLOAT[4]) { ++fb_gfx; }
                static void APIENTRY sr(D3D12DDI_API_HCOMMANDLIST, UINT) { ++fb_gfx; }
                static void APIENTRY grs(D3D12DDI_API_HCOMMANDLIST, D3D12DDI_API_HROOTSIGNATURE) { ++fb_gfx; }
                static void APIENTRY grt(D3D12DDI_API_HCOMMANDLIST, UINT, D3D12DDI_GPU_DESCRIPTOR_HANDLE) { ++fb_gfx; }
                static void APIENTRY grc(D3D12DDI_API_HCOMMANDLIST, UINT, UINT, UINT) { ++fb_gfx; }
                static void APIENTRY grcs(D3D12DDI_API_HCOMMANDLIST, UINT, UINT, const void*, UINT) { ++fb_gfx; }
                static void APIENTRY grcbv(D3D12DDI_API_HCOMMANDLIST, UINT, D3D12DDI_GPU_VIRTUAL_ADDRESS) { ++fb_gfx; }
                static void APIENTRY grsrv(D3D12DDI_API_HCOMMANDLIST, UINT, D3D12DDI_GPU_VIRTUAL_ADDRESS) { ++fb_gfx; }
                static void APIENTRY gruav(D3D12DDI_API_HCOMMANDLIST, UINT, D3D12DDI_GPU_VIRTUAL_ADDRESS) { ++fb_gfx; }
                static void APIENTRY ib(D3D12DDI_API_HCOMMANDLIST, const D3D12DDI_INDEX_BUFFER_VIEW*) { ++fb_gfx; }
                static void APIENTRY vb(D3D12DDI_API_HCOMMANDLIST, UINT, UINT, const D3D12DDI_VERTEX_BUFFER_VIEW*) {
                    ++fb_gfx;
                }
                static void APIENTRY rtvs(D3D12DDI_API_HCOMMANDLIST, UINT, const D3D12DDI_CPU_DESCRIPTOR_HANDLE*, BOOL,
                                          const D3D12DDI_CPU_DESCRIPTOR_HANDLE*) {
                    ++fb_gfx;
                }
                static void APIENTRY crtv(D3D12DDI_HCOMMANDLIST, D3D12DDI_CPU_DESCRIPTOR_HANDLE, const FLOAT[4], UINT,
                                          const D3D12DDI_RECT*) {
                    ++fb_gfx;
                }
                static void APIENTRY cdsv(D3D12DDI_HCOMMANDLIST, D3D12DDI_CPU_DESCRIPTOR_HANDLE, UINT, FLOAT, UINT8,
                                          UINT, const D3D12DDI_RECT*) {
                    ++fb_gfx;
                }
                static void APIENTRY disp(D3D12DDI_API_HCOMMANDLIST, UINT, UINT, UINT) { ++fb_comp; }
                static void APIENTRY exec_ind(D3D12DDI_HCOMMANDLIST, D3D12DDI_HCOMMANDSIGNATURE, UINT,
                                              D3D12DDIARG_BUFFER_PLACEMENT, D3D12DDIARG_BUFFER_PLACEMENT) {
                    ++fb_comp;
                }
                static void APIENTRY rbar(D3D12DDI_HCOMMANDLIST, UINT, const D3D12DDIARG_RESOURCE_BARRIER_0022*) {
                    ++fb_comp;
                }
                static void APIENTRY bar94(D3D12DDI_HCOMMANDLIST, UINT32, const D3D12DDIARG_BARRIER_0094*) {
                    ++fb_comp;
                }
                static void APIENTRY pso(D3D12DDI_API_HCOMMANDLIST, D3D12DDI_API_HPIPELINESTATE) { ++fb_comp; }
                static void APIENTRY heaps(D3D12DDI_HCOMMANDLIST, UINT, D3D12DDI_HDESCRIPTORHEAP*) { ++fb_comp; }
                static void APIENTRY crs(D3D12DDI_API_HCOMMANDLIST, D3D12DDI_API_HROOTSIGNATURE) { ++fb_comp; }
                static void APIENTRY crt(D3D12DDI_API_HCOMMANDLIST, UINT, D3D12DDI_GPU_DESCRIPTOR_HANDLE) { ++fb_comp; }
                static void APIENTRY crc(D3D12DDI_API_HCOMMANDLIST, UINT, UINT, UINT) { ++fb_comp; }
                static void APIENTRY crcs(D3D12DDI_API_HCOMMANDLIST, UINT, UINT, const void*, UINT) { ++fb_comp; }
                static void APIENTRY crcbv(D3D12DDI_API_HCOMMANDLIST, UINT, D3D12DDI_GPU_VIRTUAL_ADDRESS) { ++fb_comp; }
                static void APIENTRY crsrv(D3D12DDI_API_HCOMMANDLIST, UINT, D3D12DDI_GPU_VIRTUAL_ADDRESS) { ++fb_comp; }
                static void APIENTRY cruav(D3D12DDI_API_HCOMMANDLIST, UINT, D3D12DDI_GPU_VIRTUAL_ADDRESS) { ++fb_comp; }
                static void APIENTRY c_draw_reject(D3D12DDI_API_HCOMMANDLIST, UINT, UINT, UINT, UINT) { ++fb_comp; }
            };
            D3D12DDI_COMMAND_LIST_FUNCS_3D_0114 t0{}, t1{};
            t0.pfnDrawInstanced = Fb0114::draw;
            t0.pfnDrawIndexedInstanced = Fb0114::draw_idx;
            t0.pfnDispatchMesh = Fb0114::mesh;
            t0.pfnIaSetTopology = Fb0114::topo;
            t0.pfnRsSetViewports = Fb0114::vp;
            t0.pfnRsSetScissorRects = Fb0114::sc;
            t0.pfnOmSetBlendFactor = Fb0114::bf;
            t0.pfnOmSetStencilRef = Fb0114::sr;
            t0.pfnSetGraphicsRootSignature = Fb0114::grs;
            t0.pfnSetGraphicsRootDescriptorTable = Fb0114::grt;
            t0.pfnSetGraphicsRoot32BitConstant = Fb0114::grc;
            t0.pfnSetGraphicsRoot32BitConstants = Fb0114::grcs;
            t0.pfnSetGraphicsRootConstantBufferView = Fb0114::grcbv;
            t0.pfnSetGraphicsRootShaderResourceView = Fb0114::grsrv;
            t0.pfnSetGraphicsRootUnorderedAccessView = Fb0114::gruav;
            t0.pfnIASetIndexBuffer = Fb0114::ib;
            t0.pfnIASetVertexBuffers = Fb0114::vb;
            t0.pfnOMSetRenderTargets = Fb0114::rtvs;
            t0.pfnClearRenderTargetView = Fb0114::crtv;
            t0.pfnClearDepthStencilView = Fb0114::cdsv;
            t0.pfnDispatch = Fb0114::disp;
            t0.pfnExecuteIndirect = Fb0114::exec_ind;
            t0.pfnResourceBarrier = Fb0114::rbar;
            t0.pfnBarrier = Fb0114::bar94;
            t0.pfnSetPipelineState = Fb0114::pso;
            t0.pfnSetDescriptorHeaps = Fb0114::heaps;
            t0.pfnSetComputeRootSignature = Fb0114::crs;
            t0.pfnSetComputeRootDescriptorTable = Fb0114::crt;
            t0.pfnSetComputeRoot32BitConstant = Fb0114::crc;
            t0.pfnSetComputeRoot32BitConstants = Fb0114::crcs;
            t0.pfnSetComputeRootConstantBufferView = Fb0114::crcbv;
            t0.pfnSetComputeRootShaderResourceView = Fb0114::crsrv;
            t0.pfnSetComputeRootUnorderedAccessView = Fb0114::cruav;
            t1.pfnDrawInstanced = Fb0114::c_draw_reject;
            t1.pfnDispatch = Fb0114::disp;
            t1.pfnExecuteIndirect = Fb0114::exec_ind;
            t1.pfnResourceBarrier = Fb0114::rbar;
            t1.pfnBarrier = Fb0114::bar94;
            t1.pfnSetPipelineState = Fb0114::pso;
            t1.pfnSetDescriptorHeaps = Fb0114::heaps;
            t1.pfnSetComputeRootSignature = Fb0114::crs;
            t1.pfnSetComputeRootDescriptorTable = Fb0114::crt;
            t1.pfnSetComputeRoot32BitConstant = Fb0114::crc;
            t1.pfnSetComputeRoot32BitConstants = Fb0114::crcs;
            t1.pfnSetComputeRootConstantBufferView = Fb0114::crcbv;
            t1.pfnSetComputeRootShaderResourceView = Fb0114::crsrv;
            t1.pfnSetComputeRootUnorderedAccessView = Fb0114::cruav;
            check(install_direct_list(&t0, kGraphicsListTable) && install_direct_list(&t1, kComputeListTable) &&
                      t1.pfnDrawInstanced == Fb0114::c_draw_reject && !install_direct_list(&t0, 2u),
                  "Wave 4A install_direct_list(0114): table 0 (33 slots) and table 1 (13 compute slots, graphics untouched)");

            Fixture df;
            Objects df_o(&df.context);
            Sources df_s(df_o);
            check(df.on(2, 1u << 16), "Wave 4A direct-0114 fixture replay on");
            set_direct_entry(&df.context, true);
            ListBox& dl = df.list(D3D12_COMMAND_LIST_TYPE_DIRECT);
            df.reset(dl);
            // Prime thread-local replay ring and its RTV/DSV snapshot heaps via normal recorded calls and drain.
            g_list.pfnOmSetStencilRef(dl.h, 1);
            g_list.pfnOMSetRenderTargets(dl.h, 1, df_s.d.handles, FALSE, &df_s.d.handles[1]);
            replay_drain_list(df.replay(), &dl.record, Drain::Reset);
            D3D12DDI_RUNTIME_BYPASS_HEADER bypass_dl{nullptr, &dl.record};
            const D3D12DDI_API_HCOMMANDLIST api_dl{&bypass_dl};
            D3D12DDI_RUNTIME_BYPASS_HEADER bypass_rs{nullptr, &df_o.signature};
            const D3D12DDI_API_HROOTSIGNATURE api_rs{&bypass_rs};
            D3D12DDI_RUNTIME_BYPASS_HEADER bypass_pso{nullptr, &df_o.graphics};
            const D3D12DDI_API_HPIPELINESTATE api_pso{&bypass_pso};
            D3D12DDI_HDESCRIPTORHEAP d_heaps[2] = {D3D12DDI_HDESCRIPTORHEAP{&df_o.view_heap},
                                                   D3D12DDI_HDESCRIPTORHEAP{&df_o.sampler_heap}};
            const uint64_t dl_calls_before = dl.engine.calls.load();
            const D3D12DDI_VIEWPORT vp0{0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f};
            const D3D12DDI_RECT sc0{0, 0, 16, 16};
            const FLOAT blend0[4]{0.25f, 0.5f, 0.75f, 1.0f};
            const UINT consts[2]{11u, 22u};
            const D3D12DDI_INDEX_BUFFER_VIEW ibv{0x1000ull, 64, DXGI_FORMAT_R16_UINT};
            const D3D12DDI_VERTEX_BUFFER_VIEW vbv{0x2000ull, 128, 16};
            // Invoke all 27 direct slots on table 0 through D3D12DDI_API_HCOMMANDLIST.
            t0.pfnDrawInstanced(api_dl, 3, 1, 0, 0);
            t0.pfnDrawIndexedInstanced(api_dl, 6, 1, 0, 0, 0);
            t0.pfnIaSetTopology(api_dl, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            t0.pfnRsSetViewports(api_dl, 1, &vp0);
            t0.pfnRsSetScissorRects(api_dl, 1, &sc0);
            t0.pfnOmSetBlendFactor(api_dl, blend0);
            t0.pfnOmSetStencilRef(api_dl, 7);
            t0.pfnSetGraphicsRootSignature(api_dl, api_rs);
            t0.pfnSetGraphicsRootDescriptorTable(api_dl, 0, {0x3000ull});
            t0.pfnSetGraphicsRoot32BitConstant(api_dl, 1, 42u, 0);
            t0.pfnSetGraphicsRoot32BitConstants(api_dl, 1, 2, consts, 0);
            t0.pfnSetGraphicsRootConstantBufferView(api_dl, 2, 0x4000ull);
            t0.pfnSetGraphicsRootShaderResourceView(api_dl, 3, 0x5000ull);
            t0.pfnSetGraphicsRootUnorderedAccessView(api_dl, 4, 0x6000ull);
            t0.pfnIASetIndexBuffer(api_dl, &ibv);
            t0.pfnIASetVertexBuffers(api_dl, 0, 1, &vbv);
            t0.pfnOMSetRenderTargets(api_dl, 1, df_s.d.handles, FALSE, &df_s.d.handles[1]);
            t0.pfnDispatch(api_dl, 2, 3, 4);
            t0.pfnSetPipelineState(api_dl, api_pso);
            t0.pfnSetDescriptorHeaps(dl.h, 2, d_heaps);
            t0.pfnSetComputeRootSignature(api_dl, api_rs);
            t0.pfnSetComputeRootDescriptorTable(api_dl, 0, {0x7000ull});
            t0.pfnSetComputeRoot32BitConstant(api_dl, 1, 99u, 0);
            t0.pfnSetComputeRoot32BitConstants(api_dl, 1, 2, consts, 0);
            t0.pfnSetComputeRootConstantBufferView(api_dl, 2, 0x8000ull);
            t0.pfnSetComputeRootShaderResourceView(api_dl, 3, 0x9000ull);
            t0.pfnSetComputeRootUnorderedAccessView(api_dl, 4, 0xA000ull);
            g_list.pfnCloseCommandList(dl.h);
            replay_drain_list(df.replay(), &dl.record, Drain::Reset);
            check(fb_gfx.load() == 0 && fb_comp.load() == 0 &&
                      dl.engine.calls.load() == dl_calls_before + 28 &&
                      dl.engine.log.find("Dispatch(2,3,4,)") != std::string::npos &&
                      dl.engine.log.find("SetPipelineState(") != std::string::npos &&
                      dl.engine.log.find("SetDescriptorHeaps(2,") != std::string::npos &&
                      dl.engine.log.find("OMSetRenderTargets(1,") != std::string::npos &&
                      dl.engine.log.find("SetComputeRootUnorderedAccessView(4,a000,)") != std::string::npos,
                  "Wave 4A direct-0114 table 0: all 27 slots ran direct with 0 fallbacks (fb=%u/%u calls=%llu)",
                  fb_gfx.load(), fb_comp.load(),
                  static_cast<unsigned long long>(dl.engine.calls.load() - dl_calls_before));

            // Table 1 compute list: all 10 compute slots run direct; invalid null API handle and null-data constants
            // fall back cleanly; marker_flags forces fallback on Dispatch.
            ListBox& cl = df.list(D3D12_COMMAND_LIST_TYPE_COMPUTE);
            cl.record.table = kComputeListTable;
            df.reset(cl);
            D3D12DDI_RUNTIME_BYPASS_HEADER bypass_cl{nullptr, &cl.record};
            const D3D12DDI_API_HCOMMANDLIST api_cl{&bypass_cl};
            D3D12DDI_RUNTIME_BYPASS_HEADER bypass_cpso{nullptr, &df_o.compute};
            const D3D12DDI_API_HPIPELINESTATE api_cpso{&bypass_cpso};
            const uint64_t cl_calls_before = cl.engine.calls.load();
            t1.pfnDispatch(api_cl, 4, 5, 6);
            t1.pfnSetPipelineState(api_cl, api_cpso);
            t1.pfnSetDescriptorHeaps(cl.h, 1, d_heaps);
            t1.pfnSetComputeRootSignature(api_cl, api_rs);
            t1.pfnSetComputeRootDescriptorTable(api_cl, 0, {0xB000ull});
            t1.pfnSetComputeRoot32BitConstant(api_cl, 1, 77u, 0);
            t1.pfnSetComputeRoot32BitConstants(api_cl, 1, 2, consts, 0);
            t1.pfnSetComputeRootConstantBufferView(api_cl, 2, 0xC000ull);
            t1.pfnSetComputeRootShaderResourceView(api_cl, 3, 0xD000ull);
            t1.pfnSetComputeRootUnorderedAccessView(api_cl, 4, 0xE000ull);
            // Fallbacks: null data with non-zero count, marker_flags active, null API handle.
            t1.pfnSetComputeRoot32BitConstants(api_cl, 1, 2, nullptr, 0);
            cl.record.marker_flags = 1u;
            t1.pfnDispatch(api_cl, 1, 1, 1);
            cl.record.marker_flags = 0u;
            t1.pfnDispatch(D3D12DDI_API_HCOMMANDLIST{nullptr}, 1, 1, 1);
            t1.pfnDrawInstanced(api_cl, 3, 1, 0, 0); // graphics slot untouched on table 1 -> hits c_draw_reject
            g_compute_list.pfnCloseCommandList(cl.h);
            replay_drain_list(df.replay(), &cl.record, Drain::Reset);
            check(fb_comp.load() == 4 && cl.engine.calls.load() == cl_calls_before + 11 &&
                      cl.engine.log.find("Dispatch(4,5,6,)") != std::string::npos,
                  "Wave 4A direct-0114 table 1: 10 compute direct slots + 4 fallbacks (fb_comp=%u calls=%llu)",
                  fb_comp.load(), static_cast<unsigned long long>(cl.engine.calls.load() - cl_calls_before));
            set_direct_entry(&df.context, false);
            df.off();
#endif
        }
    }

    // 29. Wave 1 shared UMD perf: early worker wake on first list entry, zero priority-boost storm on lightweight
    //     single-threaded lists (< 8 KiB), deferred boost still active on genuine >= 1 ms stalls, and multi-threaded
    //     recording correctness.
    {
        Fixture f;
        check(f.on(2, 256u << 10), "Wave 1 replay: policy on (2 rings, 256 KiB)");
        ListBox& l = f.list();
        l.engine.quiet = true;
        l.engine.ordered = true;
        // Prime the ring so ring 0 exists and let the worker enter WaitOnAddress (sleeping == 1).
        f.reset(l);
        f.draws(l, 1, 1);
        f.close(l);
        ReplayRing* r0 = f.replay()->rings[0];
        const uint64_t sleep_deadline = qpc() + 2 * qpf();
        // The flag alone can still be undone by the worker's last look at published. It counts a sleep only after that
        // look, so a new count proves that only a wake or the timeout can end this sleep.
        const uint64_t sleeps_before = r0->sleeps.load();
        while ((r0->sleeps.load() == sleeps_before || !r0->sleeping.load(std::memory_order_acquire)) &&
               qpc() < sleep_deadline)
            YieldProcessor();
        check(r0->sleeping.load(std::memory_order_acquire) != 0 && r0->sleeps.load() > sleeps_before,
              "Wave 1 replay: worker entered sleep while idle (sleeps=%llu)", ull(r0->sleeps.load()));

        // A single small command list (< 2 KiB) must wake the sleeping worker on its FIRST entry, before Close.
        const uint64_t wakes_before = r0->wakes.load();
        const uint64_t entries_before = r0->worker_entries.load();
        f.reset(l);
        f.draws(l, 2, 1); // 1 entry (~48 bytes, far below 8 KiB)
        const uint64_t wake_deadline = qpc() + 2 * qpf();
        while (r0->worker_entries.load(std::memory_order_acquire) == entries_before && qpc() < wake_deadline)
            YieldProcessor();
        check(r0->wakes.load() > wakes_before && r0->worker_entries.load() > entries_before,
              "Wave 1 replay: first entry of a list woke sleeping worker before Close (wakes=%llu->%llu entries=%llu->%llu)",
              ull(wakes_before), ull(r0->wakes.load()), ull(entries_before), ull(r0->worker_entries.load()));
        f.close(l);

        // 32 lightweight single-threaded frames (~40 draws each, < 6 KiB/frame, the scale of a small game scene) with
        // realistic inter-frame idle gaps so the worker sleeps between frames: no early priority lift and 0 asleep waits.
        const int64_t lifts_before = f.early_lifts();
        const uint64_t asleep_before = f.replay()->asleep_waits.load();
        const uint64_t ecl_qpc_before = f.replay()->drains[static_cast<size_t>(Drain::Ecl)].qpc.load();
        UINT next_v = 3;
        for (int frame = 0; frame < 32; ++frame) {
            f.reset(l);
            f.draws(l, next_v, 40);
            next_v += 40;
            g_list.pfnCloseCommandList(l.h);
            drain_list(&l.record, Drain::Ecl);
            if ((frame & 3) == 3) Sleep(1); // let worker sleep periodically between frames
        }
        const uint64_t ecl_qpc = f.replay()->drains[static_cast<size_t>(Drain::Ecl)].qpc.load() - ecl_qpc_before;
        const double ecl_avg_us = 1e6 * static_cast<double>(ecl_qpc) / static_cast<double>(qpf()) / 32.0;
        check(f.early_lifts() <= lifts_before && f.replay()->asleep_waits.load() == asleep_before &&
                  l.engine.disorder.load() == 0 && l.engine.crossed.load() == 0 && l.engine.unexpected.load() == 0,
              "Wave 1 replay: 32 lightweight frames had no early lift (%lld), 0 asleep waits (%llu), avg ECL wait %.1f us, "
              "0 disorder/crossed",
              static_cast<long long>(f.early_lifts() - lifts_before),
              ull(f.replay()->asleep_waits.load() - asleep_before), ecl_avg_us);

        // Multi-threaded recording across 2 threads remains exact and race-free with no early priority lift.
        ListBox& l2 = f.list();
        l2.engine.quiet = true;
        l2.engine.ordered = true;
        PoolBox pool2{};
        f.make_pool(pool2);
        const int64_t mt_lifts_before = f.early_lifts();
        std::thread t2([&] {
            UINT v = 1;
            for (int iter = 0; iter < 8; ++iter) {
                f.reset(l2, &pool2);
                f.draws(l2, v, 100);
                v += 100;
                g_list.pfnCloseCommandList(l2.h);
                drain_list(&l2.record, Drain::Ecl);
            }
        });
        for (int iter = 0; iter < 8; ++iter) {
            f.reset(l);
            f.draws(l, next_v, 100);
            next_v += 100;
            g_list.pfnCloseCommandList(l.h);
            drain_list(&l.record, Drain::Ecl);
        }
        t2.join();
        check(f.replay()->count.load() == 2 && f.early_lifts() <= mt_lifts_before &&
                  l.engine.disorder.load() == 0 && l2.engine.disorder.load() == 0 &&
                  l.engine.crossed.load() == 0 && l2.engine.crossed.load() == 0 &&
                  l2.engine.next_vertex == 801,
              "Wave 1 replay: multi-threaded 2-ring recording intact (rings=%u early lifts=%lld l2_next=%u)",
              f.replay()->count.load(), static_cast<long long>(f.early_lifts() - mt_lifts_before), l2.engine.next_vertex);

        // Adaptive yield_window decay + 64-sleep full-yield re-probe: drive ring 0 through > 64 sleep cycles
        // cleanly, then verify a follow-up burst completes with no early lift, 0 disorder, and 0 crossed calls.
        const uint64_t sleeps_start = r0->sleeps.load();
        const int64_t probe_lifts = f.early_lifts();
        for (int s = 0; s < 66; ++s) {
            const uint64_t target_sleeps = r0->sleeps.load() + 1;
            f.reset(l);
            f.draws(l, next_v++, 1);
            g_list.pfnCloseCommandList(l.h);
            drain_list(&l.record, Drain::Ecl);
            const uint64_t deadline = qpc() + 2 * qpf();
            while (r0->sleeps.load(std::memory_order_acquire) < target_sleeps && qpc() < deadline)
                YieldProcessor();
        }
        const uint64_t sleeps_delta = r0->sleeps.load() - sleeps_start;
        // Follow-up burst after the 64-sleep probe.
        f.reset(l);
        f.draws(l, next_v, 16);
        next_v += 16;
        g_list.pfnCloseCommandList(l.h);
        drain_list(&l.record, Drain::Ecl);
        check(sleeps_delta >= 66 && f.early_lifts() <= probe_lifts &&
                  l.engine.disorder.load() == 0 && l.engine.crossed.load() == 0,
              "Wave 1 replay: adaptive yield decay + 64-sleep full re-probe clean (sleeps_delta=%llu early lifts=%lld)",
              ull(sleeps_delta), static_cast<long long>(f.early_lifts() - probe_lifts));
        f.off();
    }

    // 30. Wave 1 audit M1: long-wait worker_cpu_ms captures cycles from slow-wait entry (including pre-boost window)
    //     for CPU-bound worker entries, whether or not priority boost engaged.
    {
        Fixture f;
        check(f.on(1, 256u << 10, true), "Wave 1 M1: policy on with log hook");
        ListBox& l = f.list();
        l.engine.quiet = true;
        l.engine.delay_ns = 15000000; // 15 ms x 2 calls (Draw + Close) = 30 ms of worker CPU burn -> >= 20 ms long wait
        f.reset(l);
        f.draws(l, 1, 1);
        g_list.pfnCloseCommandList(l.h);
        drain_list(&l.record, Drain::Ecl);
        l.engine.delay_ns = 0;
        const std::string lw = f.line("replay long-wait: ", {"kind=ecl"});
        double cpu_ms = -1.0;
        const size_t at = lw.find(" worker_cpu_ms=");
        if (at != std::string::npos) cpu_ms = std::atof(lw.c_str() + at + 15);
        check(!lw.empty() && cpu_ms >= 10.0,
              "Wave 1 M1: long-wait line reports pre-boost + post-boost worker_cpu_ms (%.1f ms): %s",
              cpu_ms, lw.substr(0, 200).c_str());
        f.off();
    }

    // 31. P010 Phase 1 Fast-Path 1C (Adaptive Short-List Inline Replay) + Stage 0b Lab-Only Null-Draw Ceiling.
    {
        Fixture f;
        Objects o(&f.context);
        Sources s(o);
        // Validation: null context and above-max threshold refused; valid threshold before set_replay_policy propagates.
        check(set_replay_inline_threshold(nullptr, 64) == E_INVALIDARG &&
                  set_replay_inline_threshold(&f.context, kMaxAdaptiveReplayInlineOps + 1) == E_INVALIDARG &&
                  set_replay_inline_threshold(&f.context, kDefaultAdaptiveReplayInlineOps) == S_OK &&
                  f.context.replay_inline_ops == kDefaultAdaptiveReplayInlineOps,
              "adaptive replay: threshold validation and pre-policy setup (default %u ops)",
              kDefaultAdaptiveReplayInlineOps);
        check(f.on(2, 256u << 10, true) && f.replay()->inline_threshold == kDefaultAdaptiveReplayInlineOps &&
                  !f.line("replay policy: on", {"adaptive inline 384 ops"}).empty(),
              "adaptive replay: policy on inherits threshold and logs adaptive inline 384 ops");

        // 31a. Short lists (0 ops, 16 ops, exact boundary K=384 ops) replay 100% inline on the calling thread through
        //      Close() with ZERO rings created, ZERO worker wakes, ZERO Drain::Ecl waits, exact order, and exact Close
        //      error propagation.
        {
            ListBox& empty = f.list();
            empty.engine.caller = self;
            f.reset(empty);
            g_list.pfnCloseCommandList(empty.h);
            const HRESULT ecl_empty = drain_list(&empty.record, Drain::Ecl);
            check(ecl_empty == S_OK && !empty.record.recording && empty.record.replay_tail.load() == 0 &&
                      empty.engine.calls == 2 && empty.engine.caller_calls == 2 &&
                      f.replay()->count.load() == 0 && f.waits(Drain::Ecl) == 0,
                  "adaptive replay: empty list (0 ops + Close) runs inline with 0 rings and 0 ECL waits");

            ListBox& short_l = f.list();
            short_l.engine.caller = self;
            short_l.engine.ordered = true;
            f.reset(short_l);
            f.draws(short_l, 1, kDefaultAdaptiveReplayInlineOps); // exact boundary K=384
            g_list.pfnCloseCommandList(short_l.h);
            const HRESULT ecl_short = drain_list(&short_l.record, Drain::Ecl);
            check(ecl_short == S_OK && !short_l.record.recording && short_l.record.replay_tail.load() == 0 &&
                      short_l.engine.calls == kDefaultAdaptiveReplayInlineOps + 2 &&
                      short_l.engine.caller_calls == kDefaultAdaptiveReplayInlineOps + 2 &&
                      short_l.engine.disorder == 0 && f.replay()->count.load() == 0 &&
                      f.waits(Drain::Ecl) == 0 && f.replay()->inline_lists.load() == 2 &&
                      f.replay()->inline_ops.load() == kDefaultAdaptiveReplayInlineOps &&
                      f.replay()->inline_promotions.load() == 0,
                  "adaptive replay: exact boundary K=%u short list runs 100%% inline through Close (0 rings, 0 wakes, 0 waits)",
                  kDefaultAdaptiveReplayInlineOps);

            // Failed Close on a short inline list reports immediately on Close, stays latched across Reset, and does
            // not increment inline_lists or inline_ops.
            ListBox& fail_l = f.list();
            fail_l.engine.caller = self;
            f.reset(fail_l);
            f.draws(fail_l, 1, 5);
            g_list.pfnOmSetStencilRef(fail_l.h, FakeList::kLatchStencil);
            const uint32_t err_before = f.shell.list_errors.load();
            const uint64_t il_before_fail = f.replay()->inline_lists.load();
            const uint64_t io_before_fail = f.replay()->inline_ops.load();
            g_list.pfnCloseCommandList(fail_l.h);
            const bool reported_at_close = f.shell.list_errors.load() == err_before + 1 &&
                                           f.shell.list_error.load() == E_OUTOFMEMORY &&
                                           fail_l.record.close_hr.load() == E_OUTOFMEMORY &&
                                           fail_l.record.recording;
            const uint64_t calls_after_fail = fail_l.engine.calls.load();
            f.reset(fail_l);
            check(reported_at_close && f.shell.list_errors.load() == err_before + 2 &&
                      fail_l.engine.calls.load() == calls_after_fail && f.replay()->count.load() == 0 &&
                      f.replay()->inline_lists.load() == il_before_fail &&
                      f.replay()->inline_ops.load() == io_before_fail,
                  "adaptive replay: short-list failed Close reports E_OUTOFMEMORY inline, blocks later Reset, and "
                  "does not count as an inline list");

            // Reset and Destroy mid-short-list (before Close) cleanly discard without leaks, hangs or wakes.
            ListBox& mid_reset = f.list();
            mid_reset.engine.caller = self;
            mid_reset.engine.ordered = true;
            f.reset(mid_reset);
            f.draws(mid_reset, 1, 10);
            f.reset(mid_reset); // Reset without Close
            f.draws(mid_reset, 11, 5);
            g_list.pfnCloseCommandList(mid_reset.h);
            ListBox& mid_destroy = f.list();
            mid_destroy.engine.caller = self;
            f.reset(mid_destroy);
            f.draws(mid_destroy, 1, 8);
            g_core.pfnDestroyCommandList(f.hdevice, mid_destroy.h);
            check(mid_reset.engine.disorder == 0 && mid_reset.engine.calls == 18 &&
                      mid_destroy.engine.calls_at_release == 9 && mid_destroy.engine.refs == 0 &&
                      mid_destroy.record.h.tag == Tag::Poisoned && f.replay()->count.load() == 0,
                  "adaptive replay: mid-short-list Reset and Destroy clean with 0 rings and 0 leaks");

            // Bundles, Compute, and Copy short lists + synchronous ExecuteBundle mid-short-list stay inline (0 wakes).
            ListBox& bundle = f.list(D3D12_COMMAND_LIST_TYPE_BUNDLE);
            bundle.engine.caller = self;
            f.reset(bundle);
            f.draws(bundle, 1, 6);
            g_list.pfnCloseCommandList(bundle.h);
            ListBox& parent = f.list();
            parent.engine.caller = self;
            parent.engine.ordered = true;
            f.reset(parent);
            f.draws(parent, 1, 10);
            g_list.pfnExecuteBundle(parent.h, bundle.h);
            f.draws(parent, 11, 4);
            g_list.pfnCloseCommandList(parent.h);
            ListBox& comp = f.list(D3D12_COMMAND_LIST_TYPE_COMPUTE);
            comp.record.table = kComputeListTable;
            comp.engine.caller = self;
            f.reset(comp);
            g_compute_list.pfnDispatch(comp.h, 1, 2, 3);
            g_compute_list.pfnCloseCommandList(comp.h);
            ListBox& copy = f.list(D3D12_COMMAND_LIST_TYPE_COPY);
            copy.record.table = kComputeListTable;
            copy.engine.caller = self;
            f.reset(copy);
            g_compute_list.pfnResourceCopy(copy.h, D3D12DDI_HRESOURCE{&o.buffer}, D3D12DDI_HRESOURCE{&o.buffer2});
            g_compute_list.pfnCloseCommandList(copy.h);
            check(parent.engine.disorder == 0 && parent.engine.calls == 17 &&
                      parent.engine.caller_calls == 17 && bundle.engine.caller_calls == 8 &&
                      comp.engine.caller_calls == 3 && copy.engine.caller_calls == 3 &&
                      f.waits(Drain::Bundle) == 0 && f.replay()->count.load() == 0,
                  "adaptive replay: bundle, compute, copy and mid-short-list ExecuteBundle all run inline (0 rings, 0 waits)");
        }

        // 31b. Long list (> K ops) promotes cleanly to worker thread at op K + 1 with zero dropped/reordered ops,
        //      and subsequent short lists still incur ZERO worker wakes even after ring 0 exists and is sleeping!
        {
            ListBox& heavy = f.list();
            heavy.engine.caller = self;
            heavy.engine.ordered = true;
            const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            heavy.engine.gate = gate;
            f.reset(heavy);
            f.draws(heavy, 1, kDefaultAdaptiveReplayInlineOps); // ops 1..K inline immediately
            const uint64_t after_k = heavy.engine.calls.load();
            const uint64_t after_k_caller = heavy.engine.caller_calls.load();
            const uint32_t rings_at_k = f.replay()->count.load();
            // Op K + 1 .. K + 36 promote to worker ring!
            f.draws(heavy, kDefaultAdaptiveReplayInlineOps + 1, 36);
            const uint64_t promoted_tail = heavy.record.replay_tail.load();
            const uint32_t rings_after_promote = f.replay()->count.load();
            const bool promoted_held = (heavy.engine.calls.load() == after_k); // worker held at gate for ops K+1..K+36
            g_list.pfnCloseCommandList(heavy.h);
            const bool waited_on_ecl = held(f.replay(), gate, [&] { drain_list(&heavy.record, Drain::Ecl); });
            check(after_k == kDefaultAdaptiveReplayInlineOps + 1 && after_k_caller == kDefaultAdaptiveReplayInlineOps + 1 &&
                      rings_at_k == 0 && promoted_tail != 0 && rings_after_promote == 1 && promoted_held &&
                      waited_on_ecl && heavy.engine.calls.load() == kDefaultAdaptiveReplayInlineOps + 38 &&
                      heavy.engine.caller_calls.load() == kDefaultAdaptiveReplayInlineOps + 1 &&
                      heavy.engine.disorder == 0 && heavy.engine.crossed == 0 &&
                      f.replay()->inline_promotions.load() == 1,
                  "adaptive replay: long list promotes at op K+1 to worker ring (inline=%llu, worker=%llu, disorder=%llu, promotions=%llu)",
                  ull(heavy.engine.caller_calls.load()),
                  ull(heavy.engine.calls.load() - heavy.engine.caller_calls.load()),
                  ull(heavy.engine.disorder.load()), ull(f.replay()->inline_promotions.load()));
            CloseHandle(gate);

            // Let ring 0's worker enter sleep, then run 16 short lists and verify worker wakes == 0!
            ReplayRing* r0 = f.replay()->rings[0];
            const uint64_t deadline = qpc() + 2 * qpf();
            while (!r0->sleeping.load(std::memory_order_acquire) && qpc() < deadline) Sleep(1);
            const uint64_t wakes_before = r0->wakes.load();
            const uint64_t worker_entries_before = r0->worker_entries.load();
            const uint64_t ecl_waits_before = f.waits(Drain::Ecl);
            ListBox& post_short = f.list();
            post_short.engine.caller = self;
            post_short.engine.quiet = true;
            post_short.engine.ordered = true;
            UINT v = 1;
            for (int i = 0; i < 16; ++i) {
                f.reset(post_short);
                f.draws(post_short, v, 32);
                v += 32;
                g_list.pfnCloseCommandList(post_short.h);
                drain_list(&post_short.record, Drain::Ecl);
            }
            check(r0->wakes.load() == wakes_before && r0->worker_entries.load() == worker_entries_before &&
                      f.waits(Drain::Ecl) == ecl_waits_before && post_short.engine.disorder == 0 &&
                      post_short.engine.caller_calls.load() == 16 * 34,
                  "adaptive replay: 16 short lists with sleeping ring 0 caused 0 worker wakes (%llu->%llu) and 0 ECL waits",
                  ull(wakes_before), ull(r0->wakes.load()));

            // Promoted list drained mid-list by ExecuteBundle stays promoted (no ping-pong or double-count).
            ListBox& b2 = f.list(D3D12_COMMAND_LIST_TYPE_BUNDLE);
            f.reset(b2);
            f.draws(b2, 1, 2);
            g_list.pfnCloseCommandList(b2.h);
            ListBox& mid_drain = f.list();
            mid_drain.engine.caller = self;
            mid_drain.engine.ordered = true;
            const uint64_t promos_before = f.replay()->inline_promotions.load();
            f.reset(mid_drain);
            f.draws(mid_drain, 1, kDefaultAdaptiveReplayInlineOps + 5); // promoted
            g_list.pfnExecuteBundle(mid_drain.h, b2.h);                 // drains replay_tail -> 0
            f.draws(mid_drain, kDefaultAdaptiveReplayInlineOps + 6, 5); // stays on worker, does not re-count
            const uint64_t tail_after_bundle = mid_drain.record.replay_tail.load();
            f.close(mid_drain);
            check(tail_after_bundle != 0 && mid_drain.engine.disorder == 0 &&
                      f.replay()->inline_promotions.load() == promos_before + 1 &&
                      mid_drain.engine.caller_calls.load() == kDefaultAdaptiveReplayInlineOps + 2, // Reset + K inline + ExecuteBundle
                  "adaptive replay: promoted list drained mid-list stays on worker without ping-pong or double-count");

            // Promoted list drained right before Close (replay_tail == 0, replay_inline_ops == UINT32_MAX): Close runs
            // inline without double-counting into inline_lists.
            ListBox& promo_close = f.list();
            promo_close.engine.caller = self;
            const uint64_t il_before_pc = f.replay()->inline_lists.load();
            const uint64_t promos_before_pc = f.replay()->inline_promotions.load();
            f.reset(promo_close);
            f.draws(promo_close, 1, kDefaultAdaptiveReplayInlineOps + 2);
            g_list.pfnExecuteBundle(promo_close.h, b2.h); // drains replay_tail -> 0 while replay_inline_ops == UINT32_MAX
            g_list.pfnCloseCommandList(promo_close.h);
            check(!promo_close.record.recording && promo_close.record.replay_tail.load() == 0 &&
                      f.replay()->inline_promotions.load() == promos_before_pc + 1 &&
                      f.replay()->inline_lists.load() == il_before_pc,
                  "adaptive replay: promoted list drained before Close does not double-count into inline_lists");
        }

        // 31c. DirectTable (0092) + adaptive replay: first K calls execute inline directly via record_direct_scoped,
        //      then op K+1..N promote and encode straight into the replay ring!
        {
            D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 dt0 = Fp1dSpy::make_table();
            check(install_direct_list(&dt0, kGraphicsListTable), "adaptive replay: install_direct_list(0092)");
            set_direct_entry(&f.context, true);
            ListBox& dl = f.list();
            dl.engine.caller = self;
            dl.engine.ordered = true;
            f.reset(dl);
            for (UINT k = 1; k <= kDefaultAdaptiveReplayInlineOps; ++k) dt0.pfnDrawInstanced(dl.h, k, 1, 0, 0);
            const bool inline_ok = dl.record.replay_tail.load() == 0 && dl.record.inline_budget == 0 &&
                                   dl.engine.caller_calls.load() == kDefaultAdaptiveReplayInlineOps + 1;
            for (UINT k = kDefaultAdaptiveReplayInlineOps + 1; k <= kDefaultAdaptiveReplayInlineOps + 20; ++k)
                dt0.pfnDrawInstanced(dl.h, k, 1, 0, 0);
            const bool promoted_ok = dl.record.replay_tail.load() != 0;
            f.close(dl);
            check(inline_ok && promoted_ok && dl.engine.disorder == 0 &&
                      dl.engine.calls.load() == kDefaultAdaptiveReplayInlineOps + 22 &&
                      dl.engine.caller_calls.load() == kDefaultAdaptiveReplayInlineOps + 1,
                  "adaptive replay: DirectTable(0092) runs 1..K direct inline and promotes K+1..N to worker "
                  "(calls=%llu caller=%llu disorder=%llu)",
                  ull(dl.engine.calls.load()), ull(dl.engine.caller_calls.load()), ull(dl.engine.disorder.load()));
            set_direct_entry(&f.context, false);
        }

        // 31d. Threshold 0 restores legacy always-wake behavior; f.off() (deferred-replay-off) still bypasses ring.
        {
            check(set_replay_inline_threshold(&f.context, 0) == S_OK && f.replay()->inline_threshold == 0,
                  "adaptive replay: threshold 0 disables inline fast path");
            ListBox& leg = f.list();
            leg.engine.caller = self;
            f.reset(leg);
            f.draws(leg, 1, 3);
            const uint64_t tail_leg = leg.record.replay_tail.load();
            f.close(leg);
            check(tail_leg != 0 && leg.engine.caller_calls.load() == 1 && leg.engine.calls.load() == 5,
                  "adaptive replay off (threshold 0): 3-op list queues to worker ring immediately");
            check(f.off() && !f.context.replay, "adaptive replay: policy off");
            ListBox& off_l = f.list();
            off_l.engine.caller = self;
            f.reset(off_l);
            f.draws(off_l, 1, 100);
            g_list.pfnCloseCommandList(off_l.h);
            check(off_l.engine.calls.load() == 102 && off_l.engine.caller_calls.load() == 102,
                  "deferred-replay-off: 100-op list executes 100%% inline with no ring");
        }
    }

    // 31d. Stage 0b Lab-Only Null-Draw Ceiling: drops DrawInstanced, DrawIndexedInstanced, Dispatch, DispatchMesh,
    //      ExecuteIndirect while preserving barriers, state binds, clears, copies, Reset and Close.
    {
        Fixture f;
        Objects o(&f.context);
        Sources s(o);
        check(set_replay_inline_threshold(&f.context, kDefaultAdaptiveReplayInlineOps) == S_OK &&
                  f.on(2, 256u << 10),
              "null-draw-ceiling fixture: adaptive replay on");
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        check(set_null_draw_ceiling(nullptr, true) == E_INVALIDARG &&
                  set_null_draw_ceiling(&f.context, true) == S_OK && f.context.null_draw_ceiling,
              "null-draw-ceiling (lab): setter validation and enable");
        ListBox& l = f.list();
        l.engine.caller = self;
        f.reset(l);
        D3D12DDIARG_BUFFER_PLACEMENT args_p{};
        args_p.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&o.arguments};
        D3D12DDIARG_BUFFER_PLACEMENT cnt_p{};
        cnt_p.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&o.counts};
        g_list.pfnResourceBarrier(l.h, 1, s.d.barriers);
        g_list.pfnSetPipelineState(l.h, D3D12DDI_HPIPELINESTATE{&o.graphics});
        g_list.pfnClearRenderTargetView(l.h, s.d.handles[0], s.d.floats, 0, nullptr);
        g_list.pfnDrawInstanced(l.h, 3, 1, 0, 0);
        g_list.pfnDrawIndexedInstanced(l.h, 6, 1, 0, 0, 0);
        g_list.pfnDispatch(l.h, 1, 2, 3);
        g_list.pfnDispatchMesh(l.h, 4, 5, 6);
        g_list.pfnExecuteIndirect(l.h, D3D12DDI_HCOMMANDSIGNATURE{&o.command_signature}, 2, args_p, cnt_p);
        g_list.pfnResourceCopy(l.h, D3D12DDI_HRESOURCE{&o.buffer}, D3D12DDI_HRESOURCE{&o.buffer2});
        // Invalid ExecuteIndirect still reports E_INVALIDARG even with null-draw-ceiling active.
        const uint32_t bad_before = f.shell.list_errors.load();
        g_list.pfnExecuteIndirect(l.h, D3D12DDI_HCOMMANDSIGNATURE{nullptr}, 1, args_p, cnt_p);
        g_list.pfnCloseCommandList(l.h);
        const bool has_non_draws = l.engine.log.find("Reset(") != std::string::npos &&
                                   l.engine.log.find("ResourceBarrier(") != std::string::npos &&
                                   l.engine.log.find("SetPipelineState(") != std::string::npos &&
                                   l.engine.log.find("ClearRenderTargetView(") != std::string::npos &&
                                   l.engine.log.find("CopyResource(") != std::string::npos &&
                                   l.engine.log.find("Close(") != std::string::npos;
        const bool dropped_draws = l.engine.log.find("DrawInstanced(") == std::string::npos &&
                                   l.engine.log.find("DrawIndexedInstanced(") == std::string::npos &&
                                   l.engine.log.find("Dispatch(") == std::string::npos &&
                                   l.engine.log.find("DispatchMesh(") == std::string::npos &&
                                   l.engine.log.find("ExecuteIndirect(") == std::string::npos;
        check(has_non_draws && dropped_draws && l.engine.calls.load() == 6 &&
                  f.shell.list_errors.load() == bad_before + 1 && f.shell.list_error.load() == E_INVALIDARG,
              "null-draw-ceiling (lab): all 5 draw/dispatch ops dropped, 6 lifecycle/state/barrier/copy/Close ops intact, "
              "invalid ExecuteIndirect still refused");
        // DirectTable(0092) direct entries also drop DrawInstanced, DrawIndexedInstanced and Dispatch cleanly.
        {
            D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 dt0 = Fp1dSpy::make_table();
            check(install_direct_list(&dt0, kGraphicsListTable), "null-draw-ceiling (lab): DirectTable(0092) reuse");
            set_direct_entry(&f.context, true);
            ListBox& dl = f.list();
            dl.engine.caller = self;
            f.reset(dl);
            dt0.pfnOmSetStencilRef(dl.h, 9);
            dt0.pfnDrawInstanced(dl.h, 3, 1, 0, 0);
            dt0.pfnDrawIndexedInstanced(dl.h, 6, 1, 0, 0, 0);
            dt0.pfnDispatch(dl.h, 2, 2, 1);
            g_list.pfnCloseCommandList(dl.h);
            set_direct_entry(&f.context, false);
            check(dl.engine.calls.load() == 3 &&
                      dl.engine.log.find("OMSetStencilRef(9,)") != std::string::npos &&
                      dl.engine.log.find("DrawInstanced(") == std::string::npos &&
                      dl.engine.log.find("DrawIndexedInstanced(") == std::string::npos &&
                      dl.engine.log.find("Dispatch(") == std::string::npos,
                  "null-draw-ceiling (lab): DirectTable drops DrawInstanced/DrawIndexedInstanced/Dispatch while keeping state");
        }
        // Verify disabling null-draw-ceiling restores all 5 draw/dispatch ops immediately.
        check(set_null_draw_ceiling(&f.context, false) == S_OK && !f.context.null_draw_ceiling,
              "null-draw-ceiling (lab): disable");
        ListBox& l2 = f.list();
        l2.engine.caller = self;
        f.reset(l2);
        g_list.pfnDrawInstanced(l2.h, 3, 1, 0, 0);
        g_list.pfnDrawIndexedInstanced(l2.h, 6, 1, 0, 0, 0);
        g_list.pfnDispatch(l2.h, 1, 2, 3);
        g_list.pfnDispatchMesh(l2.h, 4, 5, 6);
        g_list.pfnExecuteIndirect(l2.h, D3D12DDI_HCOMMANDSIGNATURE{&o.command_signature}, 2, args_p, cnt_p);
        g_list.pfnCloseCommandList(l2.h);
        check(l2.engine.calls.load() == 7 &&
                  l2.engine.log.find("DrawInstanced(") != std::string::npos &&
                  l2.engine.log.find("DrawIndexedInstanced(") != std::string::npos &&
                  l2.engine.log.find("Dispatch(") != std::string::npos &&
                  l2.engine.log.find("DispatchMesh(") != std::string::npos &&
                  l2.engine.log.find("ExecuteIndirect(") != std::string::npos,
              "null-draw-ceiling (lab): off restores all 5 draw/dispatch ops (%llu calls)", ull(l2.engine.calls.load()));
#else
        // Release build: null-draw-ceiling is completely compiled out; all 5 draw/dispatch ops always execute.
        ListBox& l = f.list();
        l.engine.caller = self;
        f.reset(l);
        D3D12DDIARG_BUFFER_PLACEMENT args_p{};
        args_p.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&o.arguments};
        D3D12DDIARG_BUFFER_PLACEMENT cnt_p{};
        cnt_p.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&o.counts};
        g_list.pfnDrawInstanced(l.h, 3, 1, 0, 0);
        g_list.pfnDrawIndexedInstanced(l.h, 6, 1, 0, 0, 0);
        g_list.pfnDispatch(l.h, 1, 2, 3);
        g_list.pfnDispatchMesh(l.h, 4, 5, 6);
        g_list.pfnExecuteIndirect(l.h, D3D12DDI_HCOMMANDSIGNATURE{&o.command_signature}, 2, args_p, cnt_p);
        g_list.pfnCloseCommandList(l.h);
        check(l.engine.calls.load() == 7,
              "null-draw-ceiling (release): compiled out, all 5 draw/dispatch ops execute (%llu calls)",
              ull(l.engine.calls.load()));
#endif
        f.off();
    }

    // 31e. Fast-Path 1D: pure-CPU state setters skip PoolTagScope and EntryThunk/fallback when untraced, healthy,
    //      and inline (both deferred-replay-off and adaptive inline < inline_threshold), preserve strict replay
    //      ordering across inline -> ring promotion at inline_threshold, fall back on traced/lost/invalid inputs,
    //      and zero-call TLS PoolTagScope tags allocating ops.
    {
        auto make_spy_table = [] { return Fp1dSpy::make_table(); };

        // 31e-1: deferred-replay-off + install_direct_list(0092): all 20 pure-CPU state setters bypass fallback
        //        and skip PoolTagScope completely; DrawInstanced runs inline via record_direct_scoped (0 fallback,
        //        still tags); RsSetViewports runs inline via record_direct_scoped<false, false> (0 fallback, 0 tags,
        //        still protected by RuntimeDomain::DirectScope MXCSR masking).
        {
            Fixture f;
            Objects o(&f.context);
            Sources s(o);
            int cookie = 1;
            check(set_allocation_tag_tls_hooks(&f.context, Fp1dSpy::query_tag, &cookie) == S_OK,
                  "FP1D: tag query hook installed to verify pure setters skip PoolTagScope");
            D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 dt_pure = make_spy_table();
            const auto vp_before = dt_pure.pfnRsSetViewports;
            check(install_direct_list(&dt_pure, kGraphicsListTable) && dt_pure.pfnRsSetViewports != vp_before,
                  "FP1D/1G: install_direct_list installs all pure+scoped slots including RsSetViewports");
            set_direct_entry(&f.context, true);
            ListBox& l = f.list();
            l.engine.caller = self;
            f.reset(l);
            Fp1dSpy::fallback_hits = 0;
            const uint64_t tagged_before = l.engine.tagged_calls.load();
            const UINT cvals[2] = {0x11u, 0x22u};
            dt_pure.pfnIaSetTopology(l.h, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            dt_pure.pfnRsSetScissorRects(l.h, 1, s.d.rects);
            dt_pure.pfnOmSetBlendFactor(l.h, s.d.floats);
            dt_pure.pfnOmSetStencilRef(l.h, 42);
            dt_pure.pfnSetGraphicsRootSignature(l.h, D3D12DDI_HROOTSIGNATURE{&o.signature});
            dt_pure.pfnSetGraphicsRootDescriptorTable(l.h, 0, {0x1000});
            dt_pure.pfnSetGraphicsRoot32BitConstant(l.h, 1, 7, 0);
            dt_pure.pfnSetGraphicsRoot32BitConstants(l.h, 1, 2, cvals, 0);
            dt_pure.pfnSetGraphicsRootConstantBufferView(l.h, 2, 0x2000);
            dt_pure.pfnSetGraphicsRootShaderResourceView(l.h, 3, 0x3000);
            dt_pure.pfnSetGraphicsRootUnorderedAccessView(l.h, 4, 0x4000);
            dt_pure.pfnIASetIndexBuffer(l.h, &s.d.index_view);
            dt_pure.pfnIASetVertexBuffers(l.h, 0, 1, s.d.vertex_views);
            dt_pure.pfnSetComputeRootSignature(l.h, D3D12DDI_HROOTSIGNATURE{&o.signature});
            dt_pure.pfnSetComputeRootDescriptorTable(l.h, 0, {0x5000});
            dt_pure.pfnSetComputeRoot32BitConstant(l.h, 1, 8, 0);
            dt_pure.pfnSetComputeRoot32BitConstants(l.h, 1, 2, cvals, 0);
            dt_pure.pfnSetComputeRootConstantBufferView(l.h, 2, 0x6000);
            dt_pure.pfnSetComputeRootShaderResourceView(l.h, 3, 0x7000);
            dt_pure.pfnSetComputeRootUnorderedAccessView(l.h, 4, 0x8000);
            const uint32_t fb_after_pure = Fp1dSpy::fallback_hits.load();
            const uint64_t tagged_pure = l.engine.tagged_calls.load() - tagged_before;
            const bool roots_tracked = l.record.root_signatures[0] == &o.signature &&
                                       l.record.root_signatures[1] == &o.signature;
            // DrawInstanced runs inline via record_direct_scoped (0 fallback!) inside a PoolTagScope, which restores 0.
            dt_pure.pfnDrawInstanced(l.h, 3, 1, 0, 0);
            const uint32_t fb_after_draw = Fp1dSpy::fallback_hits.load();
            const uint64_t tagged_draw = l.engine.tagged_calls.load() - tagged_before;
            const bool no_tag_after_draw = !t_alloc_tag.ctx && t_alloc_tag.tag == 0;
            // RsSetViewports runs inline via record_direct_scoped<false, false>: 0 fallback and 0 PoolTagScope.
            dt_pure.pfnRsSetViewports(l.h, 1, s.d.viewports);
            const uint32_t fb_after_vp = Fp1dSpy::fallback_hits.load();
            check(fb_after_pure == 0 && tagged_pure == 0 && roots_tracked && fb_after_draw == 0 && tagged_draw == 1 &&
                      no_tag_after_draw && l.engine.tagged_calls.load() == tagged_before + 1 && fb_after_vp == 0 &&
                      l.engine.calls.load() == 23 && l.engine.caller_calls.load() == 23,
                  "FP1D/1G: 20 pure setters (0 fb, 0 tags) + direct DrawInstanced (fb=%u tagged=%llu) + direct RsSetViewports (fb=%u)",
                  fb_after_draw, ull(tagged_draw), fb_after_vp);

            // Traced/lost (direct=false) MUST route through fallback (still 0 PoolTagScope because record<false>).
            set_direct_entry(&f.context, false);
            Fp1dSpy::fallback_hits = 0;
            dt_pure.pfnOmSetStencilRef(l.h, 43);
            dt_pure.pfnSetGraphicsRootConstantBufferView(l.h, 2, 0x2040);
            dt_pure.pfnSetGraphicsRootSignature(l.h, D3D12DDI_HROOTSIGNATURE{&o.signature});
            check(Fp1dSpy::fallback_hits.load() == 3 && l.engine.tagged_calls.load() == tagged_before + 1,
                  "FP1D: direct=false (traced/lost) routes pure setters through fallback with 0 PoolTagScope");

            // Invalid arguments & invalid handles route through fallback and report E_INVALIDARG even with direct=true.
            set_direct_entry(&f.context, true);
            Fp1dSpy::fallback_hits = 0;
            const uint32_t err_before = f.shell.list_errors.load();
            dt_pure.pfnRsSetScissorRects(l.h, D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE + 1, s.d.rects);
            dt_pure.pfnIASetVertexBuffers(l.h, D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, 1, s.d.vertex_views);
            dt_pure.pfnSetGraphicsRoot32BitConstants(l.h, 1, 2, nullptr, 0);
            RootSignatureRecord bad_rs{};
            bad_rs.h.tag = Tag::Poisoned;
            dt_pure.pfnSetGraphicsRootSignature(l.h, D3D12DDI_HROOTSIGNATURE{&bad_rs});
            dt_pure.pfnOmSetStencilRef(D3D12DDI_HCOMMANDLIST{nullptr}, 1);
            check(Fp1dSpy::fallback_hits.load() == 5 && f.shell.list_errors.load() == err_before + 4 &&
                      f.shell.list_error.load() == E_INVALIDARG,
                  "FP1D: invalid args and null list handle fall back and report E_INVALIDARG");
            g_list.pfnCloseCommandList(l.h);
            set_direct_entry(&f.context, false);
            set_allocation_tag_tls_hooks(&f.context, nullptr, nullptr);
        }

        // 31e-2: Adaptive replay + DirectTable(0094) with mixed pure-CPU state setters and draws across the
        //        inline -> replay ring boundary (K=8): verifies strict program ordering and zero fallback for pure
        //        setters both inline and after promotion.
        {
            Fixture f;
            Objects o(&f.context);
            check(set_replay_inline_threshold(&f.context, 8) == S_OK && f.on(2, 256u << 10, true),
                  "FP1D adaptive ordering: replay on with K=8");
            D3D12DDI_COMMAND_LIST_FUNCS_3D_0094 dt94{};
            check(make_list_0094(make_spy_table(), &dt94) && install_direct_list(&dt94, kGraphicsListTable),
                  "FP1D adaptive ordering: install_direct_list(0094) with spy fallback");
            set_direct_entry(&f.context, true);
            ListBox& l = f.list();
            l.engine.caller = self;
            l.engine.ordered = true;
            f.reset(l);
            Fp1dSpy::fallback_hits = 0;
            // Ops 1..8 (exact K=8): 6 pure setters + 2 DrawInstanced ALL run direct inline (0 fallbacks!).
            dt94.pfnOmSetStencilRef(l.h, 101);
            dt94.pfnSetGraphicsRootSignature(l.h, D3D12DDI_HROOTSIGNATURE{&o.signature});
            dt94.pfnSetGraphicsRootConstantBufferView(l.h, 0, 0x1100);
            dt94.pfnDrawInstanced(l.h, 1, 1, 0, 0);
            dt94.pfnOmSetStencilRef(l.h, 102);
            dt94.pfnSetComputeRootSignature(l.h, D3D12DDI_HROOTSIGNATURE{&o.signature});
            dt94.pfnSetComputeRootConstantBufferView(l.h, 0, 0x2200);
            dt94.pfnDrawInstanced(l.h, 2, 1, 0, 0);
            const bool inline_phase_ok = l.record.replay_tail.load() == 0 && l.record.replay_inline_ops == 8 &&
                                         l.record.inline_budget == 0 && Fp1dSpy::fallback_hits.load() == 0 &&
                                         l.engine.caller_calls.load() == 9;
            // Op 9 promotes to ring (first ring lookup on this thread may miss Ring once -> fallback creates ring);
            // Ops 10..14 hit ring directly with 0 fallback and preserve exact order behind op 9.
            dt94.pfnOmSetStencilRef(l.h, 103); // op 9: promotes!
            const uint32_t fb_after_promo = Fp1dSpy::fallback_hits.load();
            dt94.pfnDrawInstanced(l.h, 3, 1, 0, 0);
            dt94.pfnOmSetStencilRef(l.h, 104);
            dt94.pfnSetGraphicsRootConstantBufferView(l.h, 0, 0x3300);
            dt94.pfnDrawInstanced(l.h, 4, 1, 0, 0);
            dt94.pfnOmSetStencilRef(l.h, 105);
            const bool ring_phase_ok = l.record.replay_tail.load() != 0 &&
                                       Fp1dSpy::fallback_hits.load() == fb_after_promo;
            f.close(l);
            const size_t p1 = l.engine.log.find("OMSetStencilRef(101,)");
            const size_t p2 = l.engine.log.find("DrawInstanced(1,1,0,0,)");
            const size_t p3 = l.engine.log.find("OMSetStencilRef(102,)");
            const size_t p4 = l.engine.log.find("DrawInstanced(2,1,0,0,)");
            const size_t p5 = l.engine.log.find("OMSetStencilRef(103,)");
            const size_t p6 = l.engine.log.find("DrawInstanced(3,1,0,0,)");
            const size_t p7 = l.engine.log.find("OMSetStencilRef(104,)");
            const size_t p8 = l.engine.log.find("DrawInstanced(4,1,0,0,)");
            const size_t p9 = l.engine.log.find("OMSetStencilRef(105,)");
            const bool order_ok = p1 != std::string::npos && p1 < p2 && p2 < p3 && p3 < p4 && p4 < p5 && p5 < p6 &&
                                  p6 < p7 && p7 < p8 && p8 < p9;
            check(inline_phase_ok && ring_phase_ok && order_ok && l.engine.disorder == 0 &&
                      l.engine.calls.load() == 16 && l.engine.caller_calls.load() == 9,
                  "FP1D adaptive ordering: 1..8 inline (0 pure fallback) -> 9..14 ring in strict order "
                  "(calls=%llu caller=%llu fb_promo=%u)",
                  ull(l.engine.calls.load()), ull(l.engine.caller_calls.load()), fb_after_promo);
            set_direct_entry(&f.context, false);
            f.off();
        }

        // 31e-3: Zero-call TLS PoolTagScope (set_allocation_tag_tls_hooks + current_allocation_tag):
        //        validates error checks, tags Reset & WriteBufferImmediate both inline and on replay worker,
        //        and returns 0 outside allocating scopes.
        {
            Fixture f;
            int shell_cookie = 7, other_cookie = 9;
            check(set_allocation_tag_tls_hooks(nullptr, Fp1dSpy::query_tag, &shell_cookie) == E_INVALIDARG &&
                      set_allocation_tag_tls_hooks(&f.context, Fp1dSpy::query_tag, nullptr) == E_INVALIDARG &&
                      set_allocation_tag_tls_hooks(&f.context, Fp1dSpy::query_tag, &shell_cookie) == S_OK &&
                      f.context.alloc_tag_ctx == &shell_cookie,
                  "FP1D TLS PoolTagScope: setter validation and install");
            check(current_allocation_tag(&shell_cookie) == 0 && current_allocation_tag(nullptr) == 0,
                  "FP1D TLS PoolTagScope: 0 outside allocating scope");
            {
                // A scope that ends gives back the tag of the scope around it, of the same device or of another one.
                // A scope without a device, a tag or a hook leaves the tag as it is, at its start and at its end.
                Fixture g, unhooked;
                check(set_allocation_tag_tls_hooks(&g.context, Fp1dSpy::query_tag, &other_cookie) == S_OK,
                      "FP1D TLS PoolTagScope: the second device has its own hook");
                auto tags = [&](uint32_t first, uint32_t second) {
                    return current_allocation_tag(&shell_cookie) == first && current_allocation_tag(&other_cookie) == second;
                };
                {
                    PoolTagScope outer(&f.context, 11);
                    check(tags(11, 0), "FP1D TLS PoolTagScope: outer tag");
                    {
                        PoolTagScope inner(&f.context, 12);
                        check(tags(12, 0), "FP1D TLS PoolTagScope: inner tag of the same device");
                    }
                    check(tags(11, 0), "FP1D TLS PoolTagScope: outer tag after a scope of the same device");
                    {
                        PoolTagScope inner(&g.context, 13);
                        check(tags(0, 13), "FP1D TLS PoolTagScope: inner tag of the second device");
                    }
                    check(tags(11, 0), "FP1D TLS PoolTagScope: outer tag after a scope of the second device");
                    const struct { DeviceContext* context; uint32_t tag; const char* what; } empty[] = {
                        {nullptr, 1, "no device"}, {&f.context, 0, "no tag"}, {&unhooked.context, 1, "no hook"}};
                    for (const auto& e : empty) {
                        bool inside;
                        {
                            PoolTagScope inner(e.context, e.tag);
                            inside = tags(11, 0);
                        }
                        check(inside && tags(11, 0), "FP1D TLS PoolTagScope: a scope with %s keeps the outer tag", e.what);
                    }
                }
                check(tags(0, 0) && !t_alloc_tag.ctx && t_alloc_tag.tag == 0, "FP1D TLS PoolTagScope: no tag after the outer scope");
                check(set_allocation_tag_tls_hooks(&g.context, nullptr, nullptr) == S_OK,
                      "FP1D TLS PoolTagScope: the hook of the second device clears");
            }
            struct TlsProbe {
                void* cookie;
                void* other;
                std::atomic<uint32_t> reset_tag{0};
                std::atomic<uint32_t> wbi_tag{0};
                std::atomic<uint32_t> wrong_cookie_tag{999};
                static void on_event(void* ctx, const char* what) {
                    auto* p = static_cast<TlsProbe*>(ctx);
                    const uint32_t t = current_allocation_tag(p->cookie);
                    p->wrong_cookie_tag.store(current_allocation_tag(p->other), std::memory_order_relaxed);
                    if (!std::strcmp(what, "Reset")) p->reset_tag.store(t, std::memory_order_relaxed);
                    else if (!std::strcmp(what, "WriteBufferImmediate")) p->wbi_tag.store(t, std::memory_order_relaxed);
                }
            } probe{&shell_cookie, &other_cookie};

            ListBox& l = f.list();
            l.engine.caller = self;
            l.engine.on_alloc_event = TlsProbe::on_event;
            l.engine.on_alloc_event_ctx = &probe;
            f.reset(l);
            const uint32_t expected_tag = f.pool.pool.alloc_tag;
            D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 wbi{0x9000, 123u};
            g_list.pfnWriteBufferImmediate(l.h, 1, &wbi, nullptr);
            g_list.pfnCloseCommandList(l.h);
            check(expected_tag != 0 && probe.reset_tag.load() == expected_tag &&
                      probe.wbi_tag.load() == expected_tag && probe.wrong_cookie_tag.load() == 0 &&
                      current_allocation_tag(&shell_cookie) == 0,
                  "FP1D TLS PoolTagScope (inline): tags Reset=%u & WriteBufferImmediate=%u (want %u) and restores 0",
                  probe.reset_tag.load(), probe.wbi_tag.load(), expected_tag);

            // Replay worker thread also publishes TLS tag for deferred allocating ops and resets to 0 after batch.
            check(set_replay_inline_threshold(&f.context, 0) == S_OK && f.on(1, 256u << 10, true),
                  "FP1D TLS PoolTagScope: replay on (threshold 0)");
            probe.reset_tag = 0;
            probe.wbi_tag = 0;
            probe.wrong_cookie_tag = 999;
            f.reset(l);
            g_list.pfnWriteBufferImmediate(l.h, 1, &wbi, nullptr);
            f.close(l);
            check(probe.reset_tag.load() == expected_tag && probe.wbi_tag.load() == expected_tag &&
                      probe.wrong_cookie_tag.load() == 0 && current_allocation_tag(&shell_cookie) == 0,
                  "FP1D TLS PoolTagScope (worker): worker tags WriteBufferImmediate=%u (want %u) cleanly",
                  probe.wbi_tag.load(), expected_tag);
            f.off();
            check(set_allocation_tag_tls_hooks(&f.context, nullptr, nullptr) == S_OK && !f.context.alloc_tag_ctx,
                  "FP1D TLS PoolTagScope: clears cleanly");
        }

        // 31f. Fast-Path 1F / 1O: zero-EntryThunk record_direct_scoped using destructor-free DirectGuard + PoolTagGuard
        //      for DrawIndexedInstanced / DrawInstanced / Dispatch (both deferred-replay-off and adaptive K=384,
        //      verifying valid RuntimeDomain + TLS PoolTagGuard during draw-triggered CS grow, foreign-domain and
        //      unmasked-FP fallback, marker fallback, device-removed fallback, and inline_budget -> replay ring
        //      promotion), plus direct SetPipelineState (sync + async PsoJob cache), SetDescriptorHeaps, and
        //      OMSetRenderTargets.
        {
            static_assert(std::is_trivially_destructible_v<bc250::umd::RuntimeDomain::DirectGuard>,
                          "DirectGuard must stay trivially destructible (zero /EHsc unwind frames)");
            static_assert(std::is_trivially_destructible_v<PoolTagGuard>,
                          "PoolTagGuard must stay trivially destructible (zero /EHsc unwind frames)");
#ifndef AMDGPU_WDDM_LAB_FLAVOUR
            static_assert(std::is_trivially_destructible_v<EntryTimer> && std::is_empty_v<EntryTimer>,
                          "Release EntryTimer must be empty and trivially destructible");
            static_assert(entry_direct_arm() && !entry_stats_on() && entry_poll_tsc() == 0,
                          "Release entry path helpers must fold to constants");
#endif
            // 31f-1: Draw* / Dispatch under deferred-replay-off AND adaptive K=8 with real RuntimeDomain + TLS tag.
            Fixture f;
            Objects o(&f.context);
            Sources s(o);
            int shell_cookie = 42;
            bc250::umd::RuntimeDomain dom, foreign_dom;
            check(set_allocation_tag_tls_hooks(&f.context, Fp1dSpy::query_tag, &shell_cookie) == S_OK,
                  "FP1F: TLS tag hook installed");
            set_direct_domain(&f.context, &dom);
            set_direct_entry(&f.context, true);
            D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 dt_pure = make_spy_table();
            check(install_direct_list(&dt_pure, kGraphicsListTable),
                  "FP1F: install_direct_list(0092) reuse");

            struct DomainTagProbe {
                bc250::umd::RuntimeDomain* dom;
                void* cookie;
                uint32_t expected_tag;
                std::atomic<uint32_t> hits{0};
                std::atomic<uint32_t> ok_hits{0};
                std::atomic<uint32_t> fp_masked_hits{0};
                static void on_event(void* ctx, const char* what) {
                    auto* p = static_cast<DomainTagProbe*>(ctx);
                    if (!std::strcmp(what, "Reset")) return;
                    p->hits.fetch_add(1, std::memory_order_relaxed);
                    if (p->dom->entered() && current_allocation_tag(p->cookie) == p->expected_tag)
                        p->ok_hits.fetch_add(1, std::memory_order_relaxed);
#if defined(_M_IX86) || defined(_M_X64) || defined(__x86_64__) || defined(__i386__)
                    if ((_mm_getcsr() & 0x1F80u) == 0x1F80u) {
                        volatile float frac = 0.5f;
                        volatile int trunc = static_cast<int>(frac);
                        (void)trunc;
                        p->fp_masked_hits.fetch_add(1, std::memory_order_relaxed);
                    }
#else
                    p->fp_masked_hits.fetch_add(1, std::memory_order_relaxed);
#endif
                }
            } probe{&dom, &shell_cookie, 0};

            ListBox& l = f.list();
            l.engine.caller = self;
            l.engine.on_alloc_event = DomainTagProbe::on_event;
            l.engine.on_alloc_event_ctx = &probe;
            f.reset(l);
            probe.expected_tag = f.pool.pool.alloc_tag;
            Fp1dSpy::fallback_hits = 0;

            // Deferred replay OFF: DrawInstanced, DrawIndexedInstanced, Dispatch run direct inline with 0 fallback,
            // entered RuntimeDomain, and valid TLS pool_tag during CS-grow allocation events.
            dt_pure.pfnDrawInstanced(l.h, 3, 1, 0, 0);
            dt_pure.pfnDrawIndexedInstanced(l.h, 6, 1, 0, 0, 0);
            dt_pure.pfnDispatch(l.h, 2, 3, 4);
            check(Fp1dSpy::fallback_hits.load() == 0 && probe.hits.load() == 3 && probe.ok_hits.load() == 3 &&
                      probe.fp_masked_hits.load() == 3 && !dom.entered() &&
                      current_allocation_tag(&shell_cookie) == 0 && l.record.inline_budget == UINT32_MAX,
                  "FP1F (replay off): Draw/DrawIndexed/Dispatch run direct with 0 fallback, entered RuntimeDomain & TLS tag");

#if BC250_UMD_SSE_CONTROL
            // BD-592 / Fast-Path 1O regression: unmasked MXCSR (_MM_MASK_INEXACT cleared) MUST cause DirectGuard
            // to refuse direct inline entry and fall back cleanly (to EntryThunk/RuntimeDomain::Scope in the shell),
            // leaving caller MXCSR intact, domain unentered, and TLS pool tag cleared.
            {
                const unsigned int saved_csr = _mm_getcsr();
                const unsigned int unmasked_pe = (saved_csr & ~0x003Fu) & ~static_cast<unsigned int>(_MM_MASK_INEXACT);
                probe.hits = 0;
                probe.fp_masked_hits = 0;
                Fp1dSpy::fallback_hits = 0;
                _mm_setcsr(unmasked_pe);
                dt_pure.pfnDrawInstanced(l.h, 3, 1, 0, 0);
                dt_pure.pfnDrawIndexedInstanced(l.h, 6, 1, 0, 0, 0);
                const unsigned int after_csr = _mm_getcsr();
                _mm_setcsr(saved_csr);
                check(Fp1dSpy::fallback_hits.load() == 2 && probe.hits.load() == 2 &&
                          !dom.entered() && current_allocation_tag(&shell_cookie) == 0 &&
                          (after_csr & static_cast<unsigned int>(_MM_MASK_INEXACT)) == 0,
                      "FP1O BD-592: DirectGuard declines unmasked MXCSR PE and falls back cleanly (fb=%u)",
                      Fp1dSpy::fallback_hits.load());
            }
#endif

            // Marker flags active -> MUST fall back so markers_before_gpu_op runs.
            Fp1dSpy::fallback_hits = 0;
            l.record.marker_flags = 1u;
            dt_pure.pfnDrawIndexedInstanced(l.h, 6, 1, 0, 0, 0);
            l.record.marker_flags = 0u;
            // Foreign RuntimeDomain entered on this thread -> DirectGuard refuses and falls back.
            {
                bc250::umd::RuntimeDomain::DirectGuard foreign_guard;
                check(foreign_guard.enter(foreign_dom), "FP1O: foreign DirectGuard enters cleanly");
                dt_pure.pfnDrawIndexedInstanced(l.h, 6, 1, 0, 0, 0);
                foreign_guard.leave();
            }
            // Device removed (direct=false) -> MUST fall back.
            set_direct_entry(&f.context, false);
            dt_pure.pfnDrawInstanced(l.h, 3, 1, 0, 0);
            set_direct_entry(&f.context, true);
            // PoolTagGuard nested enter/leave save/restore semantics.
            {
                PoolTagGuard outer, inner;
                outer.enter(&f.context, 77u);
                const bool outer_ok = current_allocation_tag(&shell_cookie) == 77u;
                inner.enter(&f.context, 88u);
                const bool inner_ok = current_allocation_tag(&shell_cookie) == 88u;
                inner.leave();
                const bool restored_ok = current_allocation_tag(&shell_cookie) == 77u;
                outer.leave();
                check(outer_ok && inner_ok && restored_ok && current_allocation_tag(&shell_cookie) == 0u,
                      "FP1O: PoolTagGuard nested enter/leave saves and restores TLS allocation tag");
            }
            check(Fp1dSpy::fallback_hits.load() == 3 && !dom.entered() && !foreign_dom.entered(),
                  "FP1F: markers, foreign RuntimeDomain, and direct=false all fall back cleanly (fb=%u)",
                  Fp1dSpy::fallback_hits.load());

            // 31f-2: SetPipelineState (sync + null unbind + async PsoJob cache + invalid), SetDescriptorHeaps,
            //        and OMSetRenderTargets direct inline + fallback checks.
            Fp1dSpy::fallback_hits = 0;
            probe.hits = 0;
            probe.ok_hits = 0;
            // Sync PSO + null unbind: 0 fallback, tracks l.record.current_pso, enters RuntimeDomain & TLS tag.
            dt_pure.pfnSetPipelineState(l.h, D3D12DDI_HPIPELINESTATE{&o.graphics});
            const bool pso_tracked = l.record.current_pso == static_cast<ID3D12PipelineState*>(o.graphics.h.engine);
            dt_pure.pfnSetPipelineState(l.h, D3D12DDI_HPIPELINESTATE{nullptr});
            const bool pso_cleared = l.record.current_pso == nullptr;
            // SetDescriptorHeaps (2 valid heaps) + OMSetRenderTargets (1 RTV + 1 DSV): 0 fallback, domain & tag valid.
            D3D12DDI_HDESCRIPTORHEAP d_heaps[2] = {D3D12DDI_HDESCRIPTORHEAP{&o.view_heap},
                                                   D3D12DDI_HDESCRIPTORHEAP{&o.sampler_heap}};
            dt_pure.pfnSetDescriptorHeaps(l.h, 2, d_heaps);
            dt_pure.pfnOMSetRenderTargets(l.h, 1, s.d.handles, FALSE, &s.d.handles[1]);
            check(Fp1dSpy::fallback_hits.load() == 0 && pso_tracked && pso_cleared && probe.hits.load() == 4 &&
                      probe.ok_hits.load() == 4 && !dom.entered() && current_allocation_tag(&shell_cookie) == 0,
                  "FP1F: SetPipelineState (sync+null), SetDescriptorHeaps, OMSetRenderTargets run direct inline (fb=%u ok=%u/4)",
                  Fp1dSpy::fallback_hits.load(), probe.ok_hits.load());

            // Async PsoJob: first bind falls back through pso_resolve (which caches resolved_pso); second bind hits direct!
            PsoJob async_job{};
            async_job.context = &f.context;
            async_job.state.store(static_cast<uint32_t>(PsoState::Done), std::memory_order_release);
            async_job.pso = static_cast<ID3D12PipelineState*>(o.compute.h.engine);
            async_job.hr = S_OK;
            PipelineRecord async_pso{};
            async_pso.h = RecordHeader{Tag::PipelineState, 0, nullptr, &f.context};
            async_pso.job = &async_job;
            Fp1dSpy::fallback_hits = 0;
            dt_pure.pfnSetPipelineState(l.h, D3D12DDI_HPIPELINESTATE{&async_pso});
            const uint32_t fb_first = Fp1dSpy::fallback_hits.load();
            const bool cached = async_pso.resolved_pso.load(std::memory_order_acquire) == async_job.pso;
            dt_pure.pfnSetPipelineState(l.h, D3D12DDI_HPIPELINESTATE{&async_pso});
            const uint32_t fb_second = Fp1dSpy::fallback_hits.load();
            check(fb_first == 1 && cached && fb_second == 1 && l.record.current_pso == async_job.pso,
                  "FP1F: async PsoJob falls back once to pso_resolve (fb=%u), caches resolved_pso, then runs direct (fb=%u)",
                  fb_first, fb_second);

            // Invalid arguments on SetPipelineState, SetDescriptorHeaps, OMSetRenderTargets all fall back & report E_INVALIDARG.
            Fp1dSpy::fallback_hits = 0;
            const uint32_t err_before = f.shell.list_errors.load();
            PipelineRecord bad_pso{};
            bad_pso.h.tag = Tag::Poisoned;
            dt_pure.pfnSetPipelineState(l.h, D3D12DDI_HPIPELINESTATE{&bad_pso});
            dt_pure.pfnSetDescriptorHeaps(l.h, 3, d_heaps);
            dt_pure.pfnSetDescriptorHeaps(l.h, 1, nullptr);
            DescriptorHeapRecord bad_heap{};
            bad_heap.h.tag = Tag::Poisoned;
            D3D12DDI_HDESCRIPTORHEAP bad_heaps[1] = {D3D12DDI_HDESCRIPTORHEAP{&bad_heap}};
            dt_pure.pfnSetDescriptorHeaps(l.h, 1, bad_heaps);
            dt_pure.pfnOMSetRenderTargets(l.h, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT + 1, s.d.handles, FALSE, nullptr);
            dt_pure.pfnOMSetRenderTargets(l.h, 1, nullptr, FALSE, nullptr);
            check(Fp1dSpy::fallback_hits.load() == 6 && f.shell.list_errors.load() == err_before + 6 &&
                      f.shell.list_error.load() == E_INVALIDARG,
                  "FP1F: invalid args on SetPipelineState/SetDescriptorHeaps/OMSetRenderTargets fall back & report E_INVALIDARG");
            g_list.pfnCloseCommandList(l.h);
            // Closed list (recording=false, inline_budget=0) must not execute inline directly.
            Fp1dSpy::fallback_hits = 0;
            dt_pure.pfnDrawIndexedInstanced(l.h, 3, 1, 0, 0, 0);
            check(Fp1dSpy::fallback_hits.load() == 1 && l.record.inline_budget == 0,
                  "FP1F: closed list declines direct inline and falls back cleanly");

            // Adaptive K=4 + DirectTable(0094): DrawIndexedInstanced / SetPipelineState / SetDescriptorHeaps /
            // OMSetRenderTargets run 1..4 inline with 0 fallback, then promote cleanly to replay ring on op 5+!
            check(set_replay_inline_threshold(&f.context, 4) == S_OK && f.on(2, 256u << 10, true),
                  "FP1F adaptive: replay on with K=4");
            D3D12DDI_COMMAND_LIST_FUNCS_3D_0094 dt94{};
            check(make_list_0094(make_spy_table(), &dt94) && install_direct_list(&dt94, kGraphicsListTable),
                  "FP1F adaptive: install_direct_list(0094) reuse");
            ListBox& al = f.list();
            al.engine.caller = self;
            f.reset(al);
            check(al.record.inline_budget == 4, "FP1F adaptive: Reset initializes inline_budget=4");
            Fp1dSpy::fallback_hits = 0;
            dt94.pfnSetPipelineState(al.h, D3D12DDI_HPIPELINESTATE{&o.graphics});
            dt94.pfnSetDescriptorHeaps(al.h, 2, d_heaps);
            dt94.pfnOMSetRenderTargets(al.h, 1, s.d.handles, FALSE, &s.d.handles[1]);
            dt94.pfnDrawIndexedInstanced(al.h, 12, 1, 0, 0, 0);
            const bool k4_inline = al.record.inline_budget == 0 && al.record.replay_inline_ops == 4 &&
                                   al.record.replay_tail.load() == 0 && Fp1dSpy::fallback_hits.load() == 0 &&
                                   al.engine.caller_calls.load() == 5;
            // Op 5 promotes to replay ring; op 6 (first promoted OMSetRenderTargets) falls back once to lazily create
            // the ring's RTV snapshot heap inside RecordingScope, then op 7 (second OMSetRenderTargets) & op 8
            // (DrawIndexedInstanced) run straight onto the ring with 0 fallback!
            dt94.pfnDrawIndexedInstanced(al.h, 18, 1, 0, 0, 0);
            dt94.pfnOMSetRenderTargets(al.h, 1, s.d.handles, FALSE, nullptr);
            const uint32_t fb_after_snap_init = Fp1dSpy::fallback_hits.load();
            dt94.pfnOMSetRenderTargets(al.h, 1, s.d.handles, FALSE, nullptr);
            dt94.pfnDrawIndexedInstanced(al.h, 24, 1, 0, 0, 0);
            const bool k4_ring = al.record.replay_tail.load() != 0 &&
                                 Fp1dSpy::fallback_hits.load() == fb_after_snap_init;
            f.close(al);
            check(k4_inline && k4_ring && al.engine.calls.load() == 10 && al.engine.caller_calls.load() == 5 &&
                      al.record.inline_budget == 0,
                  "FP1F adaptive K=4: 1..4 direct inline (0 fb) -> 5..8 promoted to replay ring (calls=%llu caller=%llu)",
                  ull(al.engine.calls.load()), ull(al.engine.caller_calls.load()));

            set_direct_entry(&f.context, false);
            set_direct_domain(&f.context, nullptr);
            f.off();
            set_allocation_tag_tls_hooks(&f.context, nullptr, nullptr);
        }

        // 31g. Fast-Path 1G: cached list6/list7 on CommandListRecord, DirectTable for RsSetViewports (BD-592 FP guard),
        //      DispatchMesh, ClearRenderTargetView, ClearDepthStencilView, ExecuteIndirect, ResourceBarrier, Barrier
        //      (0088 & 0094), plus inline drain_list fast-path and CommandPoolRecord::closing_mask.
        {
            Fixture f;
            Objects o(&f.context);
            Sources s(o);
            bc250::umd::RuntimeDomain dom;
            set_direct_domain(&f.context, &dom);
            set_direct_entry(&f.context, true);
            D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 dt_pure = make_spy_table();
            check(install_direct_list(&dt_pure, kGraphicsListTable),
                  "FP1G: install_direct_list(0092) reuse");

            // 31g-1: Cached list6/list7 via ListBox (qi_cached=false fallback vs qi_cached=true zero-QI direct).
            ListBox& l = f.list();
            l.engine.caller = self;
            f.reset(l);
            // Simulate create_list QI cache population cleanly (non-owning pointers into FakeList).
            l.record.list6 = &l.engine;
            l.record.list7 = &l.engine;
            l.record.qi_cached = true;
            Fp1dSpy::fallback_hits = 0;

            D3D12DDIARG_BUFFER_PLACEMENT args_p{};
            args_p.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&o.arguments};
            args_p.BaseAddress.UMD.Offset = 16;
            D3D12DDIARG_BUFFER_PLACEMENT cnt_p{};
            cnt_p.BaseAddress.UMD.hResource = D3D12DDI_HRESOURCE{&o.counts};
            cnt_p.BaseAddress.UMD.Offset = 8;

            D3D12DDIARG_BARRIER_0088 enh88[2]{};
            enh88[0].Type = D3D12DDI_BARRIER_TYPE_GLOBAL;
            enh88[0].GlobalBarrier.SyncBefore = D3D12DDI_BARRIER_SYNC_ALL;
            enh88[0].GlobalBarrier.SyncAfter = D3D12DDI_BARRIER_SYNC_ALL;
            enh88[0].GlobalBarrier.AccessBefore = D3D12DDI_BARRIER_ACCESS_COMMON;
            enh88[0].GlobalBarrier.AccessAfter = D3D12DDI_BARRIER_ACCESS_COMMON;
            enh88[1].Type = D3D12DDI_BARRIER_TYPE_BUFFER;
            enh88[1].BufferBarrier.SyncBefore = D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING;
            enh88[1].BufferBarrier.SyncAfter = D3D12DDI_BARRIER_SYNC_DRAW;
            enh88[1].BufferBarrier.AccessBefore = D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS;
            enh88[1].BufferBarrier.AccessAfter = D3D12DDI_BARRIER_ACCESS_VERTEX_BUFFER;
            enh88[1].BufferBarrier.hResource = D3D12DDI_HRESOURCE{&o.buffer};

            // Verify BD-592 with DirectGuard on RsSetViewports: normal masked MXCSR runs direct inline with
            // 0 fallbacks and masked MXCSR inside RSSetViewports; unmasked MXCSR invalid-op (0x80) declines
            // direct entry and falls back cleanly (to RuntimeDomain::Scope in the shell) with caller MXCSR intact.
            struct VpMxcsrProbe {
                unsigned inside_mxcsr = 0;
                uint32_t vp_hits = 0;
                static void on_event(void* ctx, const char* what) {
                    if (std::strcmp(what, "RSSetViewports") != 0) return;
                    auto* p = static_cast<VpMxcsrProbe*>(ctx);
#if BC250_UMD_SSE_CONTROL
                    p->inside_mxcsr = _mm_getcsr();
#else
                    p->inside_mxcsr = 0x1F80u;
#endif
                    ++p->vp_hits;
                }
            } vp_probe{};
            l.engine.on_alloc_event = VpMxcsrProbe::on_event;
            l.engine.on_alloc_event_ctx = &vp_probe;
            dt_pure.pfnRsSetViewports(l.h, 1, s.d.viewports);
            l.engine.on_alloc_event = nullptr;
            l.engine.on_alloc_event_ctx = nullptr;

            dt_pure.pfnDispatchMesh(l.h, 3, 2, 1);
            dt_pure.pfnClearRenderTargetView(l.h, s.d.handles[0], s.d.floats, 0, nullptr);
            dt_pure.pfnClearDepthStencilView(l.h, s.d.handles[1], D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
            dt_pure.pfnExecuteIndirect(l.h, D3D12DDI_HCOMMANDSIGNATURE{&o.command_signature}, 4, args_p, cnt_p);
            dt_pure.pfnResourceBarrier(l.h, 1, s.d.barriers);
            dt_pure.pfnBarrier(l.h, 2, enh88);
            // Zero-count barriers short-circuit directly with 0 fallbacks and 0 engine calls.
            dt_pure.pfnResourceBarrier(l.h, 0, nullptr);
            dt_pure.pfnBarrier(l.h, 0, nullptr);
            check(Fp1dSpy::fallback_hits.load() == 0 && vp_probe.vp_hits == 1 &&
                      (vp_probe.inside_mxcsr & 0x1F80u) == 0x1F80u &&
                      l.engine.calls.load() == 8 && l.engine.caller_calls.load() == 8 &&
                      l.engine.log.find("DispatchMesh(3,2,1,)") != std::string::npos &&
                      l.engine.log.find("ClearRenderTargetView(") != std::string::npos &&
                      l.engine.log.find("ClearDepthStencilView(") != std::string::npos &&
                      l.engine.log.find("ExecuteIndirect(") != std::string::npos &&
                      l.engine.log.find("ResourceBarrier(1,") != std::string::npos &&
                      l.engine.log.find("Barrier(2,") != std::string::npos,
                  "FP1G direct 0092: all 7 new/upgraded slots ran inline with 0 fallbacks and masked MXCSR inside RSSetViewports (fb=%u calls=%llu vp=%u in=0x%x)",
                  Fp1dSpy::fallback_hits.load(), ull(l.engine.calls.load()), vp_probe.vp_hits, vp_probe.inside_mxcsr);

#if BC250_UMD_SSE_CONTROL
            {
                Fp1dSpy::fallback_hits = 0;
                const unsigned saved_mxcsr = _mm_getcsr();
                _mm_setcsr(saved_mxcsr & ~0x80u);
                dt_pure.pfnRsSetViewports(l.h, 1, s.d.viewports);
                const unsigned after_vp_mxcsr = _mm_getcsr();
                _mm_setcsr(saved_mxcsr);
                check(Fp1dSpy::fallback_hits.load() == 1 && (after_vp_mxcsr & 0x80u) == 0 && !dom.entered(),
                      "FP1O BD-592: DirectGuard declines unmasked MXCSR invalid-op on RsSetViewports and falls back (fb=%u out=0x%x)",
                      Fp1dSpy::fallback_hits.load(), after_vp_mxcsr);
            }
#endif

            // Fallback checks: invalid args, marker_flags, !qi_cached, and misrouted compute-table ClearRTV/ClearDSV.
            Fp1dSpy::fallback_hits = 0;
            const uint32_t errs_before = f.shell.list_errors.load();
            dt_pure.pfnClearRenderTargetView(l.h, D3D12DDI_CPU_DESCRIPTOR_HANDLE{0}, s.d.floats, 0, nullptr);
            dt_pure.pfnClearDepthStencilView(l.h, s.d.handles[1], 0, 1.0f, 0, 0, nullptr);
            dt_pure.pfnExecuteIndirect(l.h, D3D12DDI_HCOMMANDSIGNATURE{nullptr}, 1, args_p, cnt_p);
            dt_pure.pfnResourceBarrier(l.h, 1, nullptr);
            dt_pure.pfnBarrier(l.h, 1, nullptr);
            l.record.marker_flags = 1u;
            dt_pure.pfnDispatchMesh(l.h, 1, 1, 1);
            l.record.marker_flags = 0u;
            l.record.qi_cached = false;
            l.record.list6 = nullptr;
            l.record.list7 = nullptr;
            dt_pure.pfnDispatchMesh(l.h, 2, 1, 1);
            dt_pure.pfnBarrier(l.h, 1, enh88);
            l.record.table = kComputeListTable;
            dt_pure.pfnClearRenderTargetView(l.h, s.d.handles[0], s.d.floats, 0, nullptr);
            dt_pure.pfnClearDepthStencilView(l.h, s.d.handles[1], D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
            l.record.table = kGraphicsListTable;
            check(Fp1dSpy::fallback_hits.load() == 10 && f.shell.list_errors.load() == errs_before + 7 &&
                      f.shell.list_error.load() == E_INVALIDARG,
                  "FP1G fallbacks: invalid args (5), marker_flags (1), !qi_cached (2), and compute-table clear (2) fall back cleanly (fb=%u errs=%u)",
                  Fp1dSpy::fallback_hits.load(), f.shell.list_errors.load() - errs_before);
            g_list.pfnCloseCommandList(l.h);

            // 31g-2: Inline drain_list fast-path + CommandPoolRecord::closing_mask under adaptive replay K=4.
            check(set_replay_inline_threshold(&f.context, 4) == S_OK && f.on(2, 256u << 10, true),
                  "FP1G inline/closing_mask: adaptive replay on (K=4)");
            ListBox& il = f.list();
            il.engine.caller = self;
            const uint32_t drained_before = f.shell.drained.load();
            const uint64_t ecl_before = f.calls(Drain::Ecl);
            f.reset(il);
            dt_pure.pfnDrawInstanced(il.h, 3, 1, 0, 0);
            g_list.pfnCloseCommandList(il.h);
            // Inline shortlist never touched a ring: closing_mask stays 0 and drain_list(Ecl) skips replay_drain_list.
            const bool inline_clean = f.pool.pool.closing_mask.load() == 0 &&
                                      drain_list(&il.record, Drain::Ecl) == S_OK &&
                                      f.shell.drained.load() == drained_before && f.calls(Drain::Ecl) == ecl_before;
            // Now promote a list past K=4 so Close goes through a ring: closing_mask becomes non-zero, and
            // ResetCommandPool drains and clears closing_mask back to 0.
            f.reset(il);
            f.draws(il, 1, 6);
            g_list.pfnCloseCommandList(il.h);
            const uint32_t mask_after_ring_close = f.pool.pool.closing_mask.load();
            g_core.pfnResetCommandPool(f.hdevice, D3D12DDI_HCOMMANDPOOL_0040{&f.pool.pool});
            const uint32_t mask_after_pool_reset = f.pool.pool.closing_mask.load();
            check(inline_clean && mask_after_ring_close != 0 && mask_after_pool_reset == 0,
                  "FP1G inline drain_list & closing_mask: inline=%d mask_close=0x%x mask_reset=0x%x",
                  inline_clean ? 1 : 0, mask_after_ring_close, mask_after_pool_reset);

            // 31g-3: Encode-side drain (replay_drained_pending) MUST still invoke policy.drained on the next ECL/Reset.
            il.record.replay_drained_pending.store(true, std::memory_order_release);
            const uint32_t drained_before_pending = f.shell.drained.load();
            drain_list(&il.record, Drain::Ecl);
            check(f.shell.drained.load() == drained_before_pending + 1 &&
                      !il.record.replay_drained_pending.load(std::memory_order_acquire),
                  "FP1G replay_drained_pending: ECL drain invokes policy.drained and clears latch (drained=%u)",
                  f.shell.drained.load() - drained_before_pending);

            // 31g-4: ExecuteCommandLists deferred reap budget is 0 on empty batch and exactly 8 on inline, single-ring,
            //        two-ring, and mixed batches (Wave 7A cap enforced once per non-empty submitted batch).
            {
                FakeQueue fq;
                FakeFence ff;
                EngineQueue eq{};
                eq.context = &f.context;
                eq.queue = &fq;
                eq.fence = &ff;
                eq.id = 9;
                eq.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
                InitializeSRWLock(&eq.submit_lock);
                f.context.queues[0] = &eq;
                f.context.queue_mask = 1;

                constexpr uint32_t kSeed = 24;
                std::vector<Thing> objs(kSeed);
                auto seed_matured = [&] {
                    replay_reap_deferred(f.replay(), 0u);
                    for (uint32_t i = 0; i < kSeed; ++i) {
                        objs[i].refs.store(1);
                        objs[i].id = 9800 + i;
                        auto* node = new ReplayDeferredRelease{};
                        node->objects[0] = &objs[i];
                        AcquireSRWLockExclusive(&f.replay()->deferred_lock);
                        node->next = f.replay()->deferred_head;
                        f.replay()->deferred_head = node;
                        f.replay()->deferred_count.fetch_add(1, std::memory_order_release);
                        ReleaseSRWLockExclusive(&f.replay()->deferred_lock);
                    }
                };
                ListBox& rl1 = f.list();
                ListBox& rl2 = f.list();
                ListBox& inl = f.list();
                rl1.engine.caller = self;
                rl2.engine.caller = self;
                inl.engine.caller = self;

                // Empty batch: 0 reaped (24 -> 24).
                seed_matured();
                check(execute_command_lists(&eq, 0, nullptr) == S_OK && f.replay()->deferred_count.load() == kSeed,
                      "FP1G ECL reap budget (empty): left=%u (want %u)", f.replay()->deferred_count.load(), kSeed);

                // Inline batch: 8 reaped (24 -> 16).
                f.reset(inl);
                dt_pure.pfnDrawInstanced(inl.h, 3, 1, 0, 0);
                g_list.pfnCloseCommandList(inl.h);
                seed_matured();
                check(execute_command_lists(&eq, 1, &inl.h) == S_OK && f.replay()->deferred_count.load() == kSeed - 8,
                      "FP1G ECL reap budget (inline): left=%u (want %u)", f.replay()->deferred_count.load(),
                      kSeed - 8);

                // Single ring list: 8 reaped (24 -> 16).
                f.reset(rl1);
                f.draws(rl1, 1, 6);
                g_list.pfnCloseCommandList(rl1.h);
                seed_matured();
                check(execute_command_lists(&eq, 1, &rl1.h) == S_OK && f.replay()->deferred_count.load() == kSeed - 8,
                      "FP1G ECL reap budget (1 ring): left=%u (want %u)", f.replay()->deferred_count.load(),
                      kSeed - 8);

                // Two ring lists: still 8 reaped total (24 -> 16).
                f.reset(rl1);
                f.draws(rl1, 1, 6);
                g_list.pfnCloseCommandList(rl1.h);
                f.reset(rl2);
                f.draws(rl2, 1, 6);
                g_list.pfnCloseCommandList(rl2.h);
                D3D12DDI_HCOMMANDLIST two_rings[2] = {rl1.h, rl2.h};
                seed_matured();
                check(execute_command_lists(&eq, 2, two_rings) == S_OK &&
                          f.replay()->deferred_count.load() == kSeed - 8,
                      "FP1G ECL reap budget (2 rings): left=%u (want %u)", f.replay()->deferred_count.load(),
                      kSeed - 8);

                // Mixed (inline + ring): still 8 reaped total (24 -> 16).
                f.reset(inl);
                dt_pure.pfnDrawInstanced(inl.h, 3, 1, 0, 0);
                g_list.pfnCloseCommandList(inl.h);
                f.reset(rl1);
                f.draws(rl1, 1, 6);
                g_list.pfnCloseCommandList(rl1.h);
                D3D12DDI_HCOMMANDLIST mixed[2] = {inl.h, rl1.h};
                seed_matured();
                check(execute_command_lists(&eq, 2, mixed) == S_OK && f.replay()->deferred_count.load() == kSeed - 8,
                      "FP1G ECL reap budget (mixed): left=%u (want %u)", f.replay()->deferred_count.load(), kSeed - 8);

                replay_reap_deferred(f.replay(), 0u);
                f.context.queues[0] = nullptr;
                f.context.queue_mask = 0;
            }

            set_direct_entry(&f.context, false);
            set_direct_domain(&f.context, nullptr);
            f.off();
        }
    }

    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
