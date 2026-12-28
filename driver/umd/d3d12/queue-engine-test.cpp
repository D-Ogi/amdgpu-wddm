// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "queue-engine.h"
#include "present-copy-sync.h"
#include "queue-request.h"
#include "srw-lock.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
#include <atomic>

namespace {
struct Fixture;
struct RuntimeQueue {
    Fixture* fixture{};
    HANDLE context{};
    bool live{};
};
struct FakeQueue {
    Fixture* fixture;
    void* cookie;
    RuntimeQueue* runtime;
};
HRESULT make_engine(engine_ddi::DeviceContext*, const BC250_VKD3D_COMMAND_QUEUE_DESC*, void*,
    engine_ddi::EngineQueue**) noexcept;
HRESULT execute_engine(engine_ddi::EngineQueue*, UINT, const D3D12DDI_HCOMMANDLIST*) noexcept;
HRESULT execute_engine_mode(engine_ddi::EngineQueue*, UINT, const D3D12DDI_HCOMMANDLIST*, bool, bool*) noexcept;
HRESULT present_copy_mark(engine_ddi::DeviceContext*, D3D12DDI_HCOMMANDLIST, native12::PresentCopyListMark**) noexcept;
HRESULT close_engine(engine_ddi::EngineQueue**) noexcept;
HRESULT engine_health(void*) noexcept;
HRESULT update_engine(engine_ddi::EngineQueue*, D3D12DDI_HRESOURCE, UINT, const D3D12DDI_TILED_RESOURCE_COORDINATE*,
    const D3D12DDI_TILE_REGION_SIZE*, D3D12DDI_HHEAP, UINT, const D3D12DDI_TILE_RANGE_FLAGS*, const UINT*, const UINT*,
    D3D12DDI_TILE_MAPPING_FLAGS) noexcept;
HRESULT copy_engine(engine_ddi::EngineQueue*, D3D12DDI_HRESOURCE, const D3D12DDI_TILED_RESOURCE_COORDINATE*,
    D3D12DDI_HRESOURCE, const D3D12DDI_TILED_RESOURCE_COORDINATE*, const D3D12DDI_TILE_REGION_SIZE*,
    D3D12DDI_TILE_MAPPING_FLAGS) noexcept;
// What a tile call must carry to the engine: the slot's own arguments, null arrays included.
struct TileArguments {
    D3D12DDI_HRESOURCE resource{}, source{};
    const D3D12DDI_TILED_RESOURCE_COORDINATE* starts{}; const D3D12DDI_TILED_RESOURCE_COORDINATE* source_start{};
    const D3D12DDI_TILE_REGION_SIZE* sizes{};
    D3D12DDI_HHEAP heap{}; UINT regions{}, ranges{};
    const D3D12DDI_TILE_RANGE_FLAGS* range_flags{}; const UINT* heap_starts{}; const UINT* counts{};
    D3D12DDI_TILE_MAPPING_FLAGS flags{};
};
struct Fixture {
    native12::Device device;
    native12::QueueEngineRegistry registry;
    RuntimeQueue runtime[2];
    std::atomic<unsigned> creates{0}, closes{0}, engine_creates{0}, executes{0}, engine_destroys{0}, errors{0};
    std::atomic<unsigned> executes_mode{0};
    bool fail_create{}, fail_engine{}, fail_engine_malformed{}, fail_close{}, lose_destroy{}, fail_execute{}, engine_lost{}, fail_proof{};
    bool lose_on_create{}, skip_create_binding{};
    void* last_create_cookie{};
    bool pending_mode{}, fail_epending{};
    native12::PresentCopyListMark* marked_ticket{};
    std::atomic<unsigned> concurrent_in_flight{0};
    std::atomic<unsigned> concurrent_peak{0};
    bool rendezvous_two{false};
    std::atomic<bool>* pause_exec_entered{};
    std::atomic<bool>* pause_exec_release{};
    native12::QueueEngineSlot* reentrant_destroy{};
    TileArguments expected{};
    unsigned tile_updates{}, tile_copies{};
    void (*inside_tiles)(Fixture&, void* cookie){};
    native12::QueueEngineSlot* tile_slot{};
    Fixture() : registry(device, reinterpret_cast<engine_ddi::DeviceContext*>(this),
        {make_engine, execute_engine, close_engine, engine_health, this, update_engine, copy_engine,
         present_copy_mark, execute_engine_mode}) {
        runtime[0] = {this, reinterpret_cast<HANDLE>(UINT_PTR{0x10000011}), false};
        runtime[1] = {this, reinterpret_cast<HANDLE>(UINT_PTR{0x20000022}), false};
        device.runtime.handle = this;
        device.callbacks.pfnSetErrorCb = [](D3D10DDI_HRTDEVICE h, HRESULT hr) {
            auto f = static_cast<Fixture*>(h.handle);
            assert(f->device.lost.load() && hr == D3DDDIERR_DEVICEREMOVED); ++f->errors;
        };
        device.callbacks.pfnCreateContextVirtualCb = [](D3D12DDI_HRTCOMMANDQUEUE h, D3DDDICB_CREATECONTEXTVIRTUAL* a) -> HRESULT {
            auto r = static_cast<RuntimeQueue*>(h.handle); auto f = r->fixture;
            ++f->creates; assert(!r->live && !a->hContext && a->NodeOrdinal == 0 && a->EngineAffinity == 1);
            assert(a->PrivateDriverDataSize == sizeof(bc250_umd_context_private));
            const auto blob = static_cast<const bc250_umd_context_private*>(a->pPrivateDriverData);
            assert(blob->magic == BC250_UMD_CONTEXT_MAGIC && blob->ip_type == AMDGPU_HW_IP_GFX);
            if (f->fail_create) return E_OUTOFMEMORY;
            r->live = true; a->hContext = r->context; return S_OK;
        };
        device.callbacks.pfnDestroyContextCb = [](D3D12DDI_HRTCOMMANDQUEUE h, const D3DDDICB_DESTROYCONTEXT* a) -> HRESULT {
            auto r = static_cast<RuntimeQueue*>(h.handle); auto f = r->fixture;
            ++f->closes; assert(r->live && a->hContext == r->context);
            if (f->fail_close) return E_FAIL;
            r->live = false; return S_OK;
        };
    }
    D3D12DDI_HRTCOMMANDQUEUE rt(unsigned index) { return {&runtime[index]}; }
};
HRESULT engine_health(void* user) noexcept {
    return static_cast<Fixture*>(user)->engine_lost ? D3DDDIERR_DEVICEREMOVED : S_OK;
}
struct BindingProbe {
    Fixture* fixture;
    native12::QueueEngineState state;
    RuntimeQueue* runtime{};
};
HRESULT APIENTRY check_binding(void* user, const native12::QueueBindingView* view) {
    auto p = static_cast<BindingProbe*>(user);
    p->runtime = static_cast<RuntimeQueue*>(view->runtime_queue.handle);
    assert(p->runtime->fixture == p->fixture && p->runtime->live);
    assert(view->context == p->runtime->context && view->state == p->state);
    return S_OK;
}
HRESULT make_engine(engine_ddi::DeviceContext* context, const BC250_VKD3D_COMMAND_QUEUE_DESC* desc,
    void* cookie, engine_ddi::EngineQueue** output) noexcept {
    auto f = reinterpret_cast<Fixture*>(context);
    assert(!*output && desc->Size == sizeof(*desc) && !desc->Flags && !desc->Priority);
    ++f->engine_creates;
    f->last_create_cookie = cookie;
    RuntimeQueue* rt = nullptr;
    if (!f->skip_create_binding) {
        assert(desc->Type == D3D12_COMMAND_LIST_TYPE_DIRECT);
        BindingProbe probe{f, native12::QueueEngineState::Creating};
        assert(f->registry.with_binding(cookie, f->device, check_binding, &probe) == S_OK);
        rt = probe.runtime;
    } else {
        assert(desc->Type == D3D12_COMMAND_LIST_TYPE_COMPUTE);
        BindingProbe probe{f, native12::QueueEngineState::Creating};
        assert(f->registry.with_binding(cookie, f->device, check_binding, &probe) == E_INVALIDARG);
    }
    if (f->fail_engine_malformed) {
        *output = reinterpret_cast<engine_ddi::EngineQueue*>(UINT_PTR{0xDEAD0001});
        return E_FAIL;
    }
    if (f->fail_engine) return E_OUTOFMEMORY;
    if (f->lose_on_create) f->engine_lost = true;
    *output = reinterpret_cast<engine_ddi::EngineQueue*>(new FakeQueue{f, cookie, rt});
    return S_OK;
}
HRESULT execute_engine(engine_ddi::EngineQueue* engine, UINT count, const D3D12DDI_HCOMMANDLIST* lists) noexcept {
    auto q = reinterpret_cast<FakeQueue*>(engine); auto f = q->fixture;
    assert(!count || lists); ++f->executes;
    BindingProbe probe{f, native12::QueueEngineState::Executing};
    assert(f->registry.with_binding(q->cookie, f->device, check_binding, &probe) == S_OK);
    if (f->reentrant_destroy) assert(f->registry.destroy(*f->reentrant_destroy) == E_PENDING);
    return f->fail_execute ? E_FAIL : S_OK;
}
HRESULT present_copy_mark(engine_ddi::DeviceContext* ctx, D3D12DDI_HCOMMANDLIST,
    native12::PresentCopyListMark** out) noexcept {
    auto f = reinterpret_cast<Fixture*>(ctx);
    *out = f->marked_ticket;
    return f->marked_ticket ? S_OK : E_INVALIDARG;
}
HRESULT execute_engine_mode(engine_ddi::EngineQueue* engine, UINT count, const D3D12DDI_HCOMMANDLIST* lists,
    bool allow_borrow_direct, bool* needs_exclusive) noexcept {
    if (needs_exclusive) *needs_exclusive = false;
    auto q = reinterpret_cast<FakeQueue*>(engine); auto f = q->fixture;
    assert(!allow_borrow_direct);
    assert(!count || lists);
    f->executes_mode.fetch_add(1, std::memory_order_relaxed);
    if (f->pending_mode) {
        if (needs_exclusive) *needs_exclusive = true;
        return E_PENDING;
    }
    if (f->fail_epending) return E_PENDING;
    const unsigned now = f->concurrent_in_flight.fetch_add(1) + 1;
    unsigned peak = f->concurrent_peak.load();
    while (now > peak && !f->concurrent_peak.compare_exchange_weak(peak, now)) {}
    if (f->rendezvous_two) {
        const ULONGLONG deadline = GetTickCount64() + 5000ull;
        while (f->concurrent_peak.load() < 2 && GetTickCount64() < deadline) std::this_thread::yield();
        assert(f->concurrent_peak.load() == 2);
    }
    if (f->pause_exec_entered && f->pause_exec_release) {
        f->pause_exec_entered->store(true, std::memory_order_release);
        while (!f->pause_exec_release->load(std::memory_order_acquire)) std::this_thread::yield();
    }
    BindingProbe probe{f, native12::QueueEngineState::Executing};
    assert(f->registry.with_binding(q->cookie, f->device, check_binding, &probe) == S_OK);
    f->concurrent_in_flight.fetch_sub(1);
    return f->fail_execute ? E_FAIL : S_OK;
}
HRESULT update_engine(engine_ddi::EngineQueue* engine, D3D12DDI_HRESOURCE resource, UINT regions,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* starts, const D3D12DDI_TILE_REGION_SIZE* sizes, D3D12DDI_HHEAP heap,
    UINT ranges, const D3D12DDI_TILE_RANGE_FLAGS* range_flags, const UINT* heap_starts, const UINT* counts,
    D3D12DDI_TILE_MAPPING_FLAGS flags) noexcept {
    auto q = reinterpret_cast<FakeQueue*>(engine); auto f = q->fixture; const auto& e = f->expected;
    assert(resource.pDrvPrivate == e.resource.pDrvPrivate && regions == e.regions && starts == e.starts &&
        sizes == e.sizes && heap.pDrvPrivate == e.heap.pDrvPrivate && ranges == e.ranges &&
        range_flags == e.range_flags && heap_starts == e.heap_starts && counts == e.counts && flags == e.flags);
    ++f->tile_updates;
    if (f->inside_tiles) f->inside_tiles(*f, q->cookie);
    return f->fail_execute ? E_FAIL : S_OK;
}
HRESULT copy_engine(engine_ddi::EngineQueue* engine, D3D12DDI_HRESOURCE dst,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* dst_start, D3D12DDI_HRESOURCE src,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* src_start, const D3D12DDI_TILE_REGION_SIZE* size,
    D3D12DDI_TILE_MAPPING_FLAGS flags) noexcept {
    auto q = reinterpret_cast<FakeQueue*>(engine); auto f = q->fixture; const auto& e = f->expected;
    assert(dst.pDrvPrivate == e.resource.pDrvPrivate && dst_start == e.starts && src.pDrvPrivate == e.source.pDrvPrivate &&
        src_start == e.source_start && size == e.sizes && flags == e.flags);
    ++f->tile_copies;
    return f->fail_execute ? E_FAIL : S_OK;
}
HRESULT close_engine(engine_ddi::EngineQueue** engine) noexcept {
    auto q = reinterpret_cast<FakeQueue*>(*engine); auto f = q->fixture;
    ++f->engine_destroys;
    if (q->runtime) {
        // The runtime context still exists during engine unbinding/retirement.
        assert(q->runtime->live);
        BindingProbe probe{f, native12::QueueEngineState::Destroying};
        assert(f->registry.with_binding(q->cookie, f->device, check_binding, &probe) == S_OK);
    } else {
        BindingProbe probe{f, native12::QueueEngineState::Destroying};
        assert(f->registry.with_binding(q->cookie, f->device, check_binding, &probe) == E_INVALIDARG);
    }
    if (f->lose_destroy) f->engine_lost = true; // No shell callback: health hook must catch this.
    delete q; *engine = nullptr;
    return f->lose_destroy ? D3DDDIERR_DEVICEREMOVED : f->fail_proof ? E_FAIL : S_OK;
}
D3D12DDIARG_CREATECOMMANDQUEUE_0050 descriptor() {
    D3D12DDIARG_CREATECOMMANDQUEUE_0050 d{};
    d.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D | D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE | D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
    return d;
}
void test_concurrent_execute(const D3D12DDIARG_CREATECOMMANDQUEUE_0050& args) {
    // Concurrent multi-queue execute under Shared QueueDomainScope + E_PENDING fallbacks.
    {
        auto fp = std::make_unique<Fixture>();
        Fixture& f = *fp;
        native12::QueueEngineSlot a{}, b{};
        assert(f.registry.create(args, f.rt(0), a) == S_OK);
        assert(f.registry.create(args, f.rt(1), b) == S_OK);
        // 1. Two distinct queues genuinely run in parallel under Shared QueueDomainScope.
        f.rendezvous_two = true;
        std::atomic<HRESULT> hr_a{E_FAIL}, hr_b{E_FAIL};
        std::thread ta([&] {
            native12::QueueDomainScope shared(&f.device, native12::QueueDomainMode::Shared);
            assert(shared.ok() && native12::QueueDomainScope::held_any(&f.device) &&
                   !native12::QueueDomainScope::held_exclusive(&f.device));
            // Same-thread Shared -> Exclusive upgrade is refused (ok() == false), never silently accepted.
            native12::QueueDomainScope bad_upgrade(&f.device, native12::QueueDomainMode::Exclusive);
            assert(!bad_upgrade.ok() && !native12::QueueDomainScope::held_exclusive(&f.device));
            bool needs_excl = true;
            hr_a.store(f.registry.execute_concurrent(a, 0, nullptr, &needs_excl));
            assert(!needs_excl);
        });
        std::thread tb([&] {
            native12::QueueDomainScope shared(&f.device, native12::QueueDomainMode::Shared);
            bool needs_excl = true;
            hr_b.store(f.registry.execute_concurrent(b, 0, nullptr, &needs_excl));
            assert(!needs_excl);
        });
        ta.join(); tb.join();
        assert(hr_a.load() == S_OK && hr_b.load() == S_OK);
        assert(f.concurrent_peak.load() == 2 && f.executes_mode.load() == 2 && !f.device.lost);
        f.rendezvous_two = false;

        // 2. Non-DIRECT borrow request (execute_mode sets needs_exclusive): restores Live, no device removal,
        //    Exclusive fallback succeeds cleanly.
        f.pending_mode = true;
        bool needs_excl = false;
        {
            native12::QueueDomainScope shared(&f.device, native12::QueueDomainMode::Shared);
            assert(f.registry.execute_concurrent(a, 0, nullptr, &needs_excl) == E_PENDING && needs_excl);
        }
        assert(!f.device.lost && !f.errors && f.executes_mode.load() == 3);
        {
            native12::QueueDomainScope serial(&f.device);
            assert(serial.ok() && native12::QueueDomainScope::held_exclusive(&f.device));
            native12::QueueDomainScope nested_shared(&f.device, native12::QueueDomainMode::Shared);
            assert(nested_shared.ok() && native12::QueueDomainScope::held_exclusive(&f.device));
            assert(f.registry.execute(a, 0, nullptr) == S_OK && f.executes == 1 && !f.device.lost);
        }
        f.pending_mode = false;

        // 3. Command list carrying a Present copy ticket (both Pending and Executed) sets needs_exclusive
        //    without invoking execute_mode.
        native12::PresentCopySlot slot_mark{};
        native12::PresentCopyListMark list_mark{};
        auto noop_cancel = [](void*, const native12::PresentCopyTicket&) noexcept {};
        assert(list_mark.mark(native12::PresentCopyTicket{&slot_mark, 1}, noop_cancel, nullptr));
        f.marked_ticket = &list_mark;
        D3D12DDI_HCOMMANDLIST fake_list{&list_mark};
        const unsigned before_mode = f.executes_mode.load();
        needs_excl = false;
        assert(f.registry.execute_concurrent(a, 1, &fake_list, &needs_excl) == E_PENDING && needs_excl);
        assert(f.executes_mode.load() == before_mode && !f.device.lost && !f.errors);
        native12::PresentCopyTicket taken{};
        assert(list_mark.take(&taken) && list_mark.state() == native12::PresentCopyListMark::Executed);
        needs_excl = false;
        assert(f.registry.execute_concurrent(a, 1, &fake_list, &needs_excl) == E_PENDING && needs_excl);
        assert(f.executes_mode.load() == before_mode && !f.device.lost && !f.errors);
        f.marked_ticket = nullptr;
        assert(f.registry.execute(a, 0, nullptr) == S_OK && f.executes == 2);

        // 4. Non-deferral E_PENDING from execute_mode (needs_exclusive == false) removes device and
        //    never requests a retry (prevents post-submit double submission).
        f.fail_epending = true;
        needs_excl = true;
        assert(f.registry.execute_concurrent(a, 0, nullptr, &needs_excl) == E_PENDING && !needs_excl);
        assert(f.device.lost && f.errors == 1);
        f.fail_epending = false;
        assert(f.registry.destroy(a) == D3DDDIERR_DEVICEREMOVED && f.registry.destroy(b) == D3DDDIERR_DEVICEREMOVED);
        unsigned unresolved{};
        assert(f.registry.discard_retired_metadata(unresolved) == S_FALSE && unresolved == 2);
    }
    // 5. Bare registry without execute_mode sets needs_exclusive = true without removing the device.
    {
        auto bare_dev = std::make_unique<native12::Device>();
        native12::QueueEngineSlot bare_slot{bare_dev.get(), 1, bare_dev.get()};
        native12::QueueEngineRegistry bare(*bare_dev, nullptr,
            {make_engine, execute_engine, close_engine, engine_health, nullptr});
        bool needs_excl = false;
        assert(bare.execute_concurrent(bare_slot, 0, nullptr, &needs_excl) == E_PENDING && needs_excl && !bare_dev->lost);
    }
    // 6. Per-queue state_lock stress: four threads synchronize at a start barrier and hammer distinct queues
    //    (execute_concurrent + with_binding), same-queue contention + owns/present_context under Shared lock_,
    //    and concurrent Exclusive lock_ list edits (create/destroy/erase on a third queue).
    {
        auto fp = std::make_unique<Fixture>();
        Fixture& f = *fp;
        native12::QueueEngineSlot a{}, b{};
        assert(f.registry.create(args, f.rt(0), a) == S_OK);
        assert(f.registry.create(args, f.rt(1), b) == S_OK);
        std::atomic<unsigned> ready{0};
        auto wait_start = [&] {
            ready.fetch_add(1, std::memory_order_acq_rel);
            while (ready.load(std::memory_order_acquire) < 4) std::this_thread::yield();
        };
        std::atomic<bool> stop{false};
        std::atomic<unsigned> a_ok{0}, b_ok{0}, a_busy{0}, binds_ok{0}, queries_ok{0}, c_cycles{0};
        auto bind_cb = [](void*, const native12::QueueBindingView* view) -> HRESULT {
            return view && view->context ? S_OK : E_UNEXPECTED;
        };
        std::thread t1([&] {
            wait_start();
            for (unsigned i = 0; i < 400; ++i) {
                bool needs_excl = false;
                const HRESULT hr = f.registry.execute_concurrent(a, 0, nullptr, &needs_excl);
                assert(hr == S_OK || (hr == E_PENDING && needs_excl));
                if (hr == S_OK) ++a_ok; else ++a_busy;
                const HRESULT bh = f.registry.with_binding(a.cookie, f.device, bind_cb, nullptr);
                assert(bh == S_OK || bh == E_PENDING);
                if (bh == S_OK) ++binds_ok;
            }
        });
        std::thread t2([&] {
            wait_start();
            for (unsigned i = 0; i < 400; ++i) {
                bool needs_excl = false;
                const HRESULT hr = f.registry.execute_concurrent(b, 0, nullptr, &needs_excl);
                assert(hr == S_OK && !needs_excl);
                ++b_ok;
                const HRESULT bh = f.registry.with_binding(b.cookie, f.device, bind_cb, nullptr);
                assert(bh == S_OK);
                ++binds_ok;
            }
        });
        std::thread t3([&] {
            wait_start();
            do {
                assert(f.registry.owns(a) && f.registry.owns(b));
                HANDLE ctx = nullptr;
                const HRESULT ph = f.registry.present_context(a, &ctx);
                assert((ph == S_OK && ctx == f.runtime[0].context) || (ph == E_PENDING && !ctx));
                bool needs_excl = false;
                const HRESULT eh = f.registry.execute_concurrent(a, 0, nullptr, &needs_excl);
                assert(eh == S_OK || (eh == E_PENDING && needs_excl));
                if (eh == S_OK) ++a_ok; else ++a_busy;
                ++queries_ok;
            } while (!stop.load(std::memory_order_acquire));
        });
        RuntimeQueue rt_c{&f, reinterpret_cast<HANDLE>(UINT_PTR{0x30000033}), false};
        std::thread t4([&] {
            wait_start();
            for (unsigned i = 0; i < 200; ++i) {
                native12::QueueEngineSlot c{};
                assert(f.registry.create(args, D3D12DDI_HRTCOMMANDQUEUE{&rt_c}, c) == S_OK);
                bool needs_excl = true;
                assert(f.registry.execute_concurrent(c, 0, nullptr, &needs_excl) == S_OK && !needs_excl);
                assert(f.registry.destroy(c) == S_OK && !c.cookie);
                ++c_cycles;
            }
        });
        t1.join(); t2.join(); t4.join();
        stop.store(true, std::memory_order_release);
        t3.join();
        assert(!f.device.lost && !f.errors && b_ok.load() == 400 && c_cycles.load() == 200 &&
               (a_ok.load() + a_busy.load()) >= 400 && a_ok.load() >= 1 &&
               binds_ok.load() >= 400 && queries_ok.load() >= 1 &&
               f.creates.load() == 202 && f.closes.load() == 200);
        assert(f.registry.destroy(a) == S_OK && f.registry.destroy(b) == S_OK);
        unsigned unresolved{};
        assert(f.registry.discard_retired_metadata(unresolved) == S_OK && !unresolved);
    }
    // 7. Concurrent destroy against live execute_concurrent returns E_PENDING without clearing slot or losing device.
    {
        auto fp = std::make_unique<Fixture>();
        Fixture& f = *fp;
        native12::QueueEngineSlot a{};
        assert(f.registry.create(args, f.rt(0), a) == S_OK);
        std::atomic<bool> entered{false}, release{false};
        f.pause_exec_entered = &entered;
        f.pause_exec_release = &release;
        std::atomic<HRESULT> exec_hr{E_FAIL};
        std::thread runner([&] {
            bool needs_excl = true;
            exec_hr.store(f.registry.execute_concurrent(a, 0, nullptr, &needs_excl), std::memory_order_release);
            assert(!needs_excl);
        });
        while (!entered.load(std::memory_order_acquire)) std::this_thread::yield();
        assert(f.registry.destroy(a) == E_PENDING && a.cookie && !f.engine_destroys.load() && !f.device.lost);
        release.store(true, std::memory_order_release);
        runner.join();
        f.pause_exec_entered = nullptr;
        f.pause_exec_release = nullptr;
        assert(exec_hr.load(std::memory_order_acquire) == S_OK && !f.device.lost);
        assert(f.registry.destroy(a) == S_OK && !a.cookie && f.engine_destroys.load() == 1 && f.closes.load() == 1);
        unsigned unresolved{};
        assert(f.registry.discard_retired_metadata(unresolved) == S_OK && !unresolved);
    }
}

#ifdef _MSC_VER
__declspec(noinline)
#endif
void test_failed_create_teardown(const D3D12DDIARG_CREATECOMMANDQUEUE_0050& args) {
    // Failed post-create teardown: unbound COMPUTE queue (close OK vs close fail) and
    // device/engine loss observed right after ops_.create (close OK vs close fail).
    D3D12DDIARG_CREATECOMMANDQUEUE_0050 compute_args{};
    compute_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;
    for (bool fail_close_proof : {false, true}) {
        Fixture f;
        native12::QueueEngineSlot slot{};
        f.skip_create_binding = true;
        f.fail_proof = fail_close_proof;
        assert(f.registry.create(compute_args, f.rt(0), slot) == E_UNEXPECTED && !slot.cookie);
        assert(f.engine_creates == 1 && f.engine_destroys == 1 && f.creates == 0 && f.closes == 0);
        if (fail_close_proof) {
            assert(f.device.lost && f.errors == 1);
        } else {
            assert(!f.device.lost && f.errors == 0);
        }
        unsigned unresolved = 99;
        // Must be Retired (never left in Destroying, which would return E_PENDING).
        assert(f.registry.discard_retired_metadata(unresolved) == S_OK && unresolved == 0);
    }
    for (bool fail_close_proof : {false, true}) {
        Fixture f;
        native12::QueueEngineSlot slot{};
        f.lose_on_create = true;
        f.fail_proof = fail_close_proof;
        assert(f.registry.create(args, f.rt(0), slot) == D3DDDIERR_DEVICEREMOVED && !slot.cookie);
        assert(f.engine_creates == 1 && f.engine_destroys == 1 && f.creates == 1 && f.closes == 0);
        assert(f.device.lost && f.runtime[0].live);
        // On failed close, device removal is reported once (in create before teardown). On clean close,
        // create reports once and release_context reports twice (unhealthy engine, then failed close).
        assert(f.errors == (fail_close_proof ? 1u : 3u));
        unsigned unresolved = 99;
        // Must be Retired (never left in Destroying, which would return E_PENDING).
        assert(f.registry.discard_retired_metadata(unresolved) == S_FALSE && unresolved == 1);
    }
}

#ifdef _MSC_VER
__declspec(noinline)
#endif
void test_malformed_engine_create(const D3D12DDIARG_CREATECOMMANDQUEUE_0050& args) {
    // Malformed engine ownership result: failed create returns a non-null engine pointer.
    // Must not close or dereference the engine, must retire the detached entry, and must remove the device.
    Fixture f;
    native12::QueueEngineSlot slot{};
    f.fail_engine_malformed = true;
    assert(f.registry.create(args, f.rt(0), slot) == E_FAIL && !slot.cookie);
    assert(f.engine_creates == 1 && f.engine_destroys == 0 && f.creates == 1 && f.closes == 0);
    assert(f.device.lost && f.errors == 1 && f.runtime[0].live && f.last_create_cookie != nullptr);
    BindingProbe probe{&f, native12::QueueEngineState::Creating};
    assert(f.registry.with_binding(f.last_create_cookie, f.device, check_binding, &probe) == E_INVALIDARG);
    unsigned unresolved = 99;
    // Entry stays retained (q->engine is non-null and intentionally never closed or dereferenced).
    assert(f.registry.discard_retired_metadata(unresolved) == E_PENDING && unresolved == 0);
}
#ifdef _MSC_VER
__declspec(noinline)
#endif
void test_destroy_while_pinned(const D3D12DDIARG_CREATECOMMANDQUEUE_0050& args) {
    Fixture f;
    native12::QueueEngineSlot slot{};
    assert(f.registry.create(args, f.rt(0), slot) == S_OK);
    std::atomic<bool> entered{false}, leave{false};
    struct Pin { std::atomic<bool>* entered; std::atomic<bool>* leave; } pin{&entered, &leave};
    std::thread binder([&] {
        assert(f.registry.with_binding(slot.cookie, f.device,
            [](void* user, const native12::QueueBindingView*) -> HRESULT {
                auto p = static_cast<Pin*>(user); p->entered->store(true);
                while (!p->leave->load()) std::this_thread::yield();
                return S_OK;
            }, &pin) == S_OK);
    });
    while (!entered.load()) std::this_thread::yield();
    assert(f.registry.destroy(slot) == E_PENDING && slot.cookie && !f.engine_destroys);
    leave.store(true); binder.join();
    assert(f.registry.destroy(slot) == S_OK && f.engine_destroys == 1 && f.closes == 1);
}
} // namespace

// The asserts of the registry rest on this predicate, so a predicate that always says yes must fail here.
static void lock_predicate_sees_both_modes() {
    SRWLOCK lock = SRWLOCK_INIT;
    assert(!native12::srw_is_held(lock));
    { const native12::SrwShared held(lock); assert(native12::srw_is_held(lock)); }
    assert(!native12::srw_is_held(lock));
    { const native12::SrwExclusive held(lock); assert(native12::srw_is_held(lock)); }
    assert(!native12::srw_is_held(lock));
}
int main() {
    lock_predicate_sees_both_modes();
    const auto args = descriptor();
    {
        Fixture f;
        native12::QueueEngineSlot a{}, b{};
        assert(f.registry.create(args, f.rt(0), a) == S_OK);
        assert(f.registry.create(args, f.rt(1), b) == S_OK);
        assert(a.cookie != b.cookie && a.serial != b.serial && f.creates == 2 && f.engine_creates == 2);
        assert(a.owner == &f.device && b.owner == &f.device && f.registry.owns(a) && f.registry.owns(b));
        BindingProbe probe{&f, native12::QueueEngineState::Live};
        native12::Device foreign;
        assert(f.registry.with_binding(reinterpret_cast<void*>(UINT_PTR{1}), f.device, check_binding, &probe) == E_INVALIDARG);
        assert(f.registry.with_binding(a.cookie, foreign, check_binding, &probe) == E_INVALIDARG);
        assert(f.registry.with_binding(nullptr, f.device, check_binding, &probe) == E_INVALIDARG);
        HANDLE context = nullptr;
        assert(f.registry.present_context(a, &context) == S_OK && context == f.runtime[0].context);
        assert(f.registry.present_context(b, &context) == S_OK && context == f.runtime[1].context);
        assert(f.registry.present_context(a, nullptr) == E_INVALIDARG);
        auto other = a; other.owner = &foreign;
        assert(f.registry.present_context(other, &context) == E_INVALIDARG && !context);
        other = a; ++other.serial;
        assert(f.registry.present_context(other, &context) == E_INVALIDARG && !context);
        f.reentrant_destroy = &a;
        assert(f.registry.execute(a, 0, nullptr) == S_OK && a.cookie);
        f.reentrant_destroy = nullptr;
        assert(f.registry.execute(b, 0, nullptr) == S_OK && f.executes == 2);
        auto stale = a; ++stale.serial;
        assert(f.registry.execute(stale, 0, nullptr) == E_INVALIDARG);
        unsigned unresolved = 99;
        assert(f.registry.discard_retired_metadata(unresolved) == E_PENDING && !unresolved);
        native12::QueueEngineSlot no_serial{a.cookie, 0, &f.device};   // a live queue, but not a slot that create() filled
        assert(f.registry.destroy(no_serial) == E_INVALIDARG && no_serial.cookie && !f.closes);
        const auto gone = a;
        assert(f.registry.destroy(a) == S_OK && !a.cookie && !a.serial && f.closes == 1);
        context = f.runtime[1].context;
        assert(f.registry.present_context(gone, &context) == E_INVALIDARG && !context);
        assert(f.registry.present_context(a, &context) == E_INVALIDARG && !context);
        assert(f.registry.destroy(b) == S_OK && f.closes == 2 && f.engine_destroys == 2);
        assert(f.registry.destroy(b) == S_OK && f.closes == 2);
        assert(f.registry.discard_retired_metadata(unresolved) == S_OK && !unresolved);
    }
    {   // The tile mappings: one operation of the queue, admitted as an execute is.
        Fixture f; native12::Device foreign;
        native12::QueueEngineSlot slot{};
        assert(f.registry.create(args, f.rt(0), slot) == S_OK);
        int resource{}, source{}, heap{};
        const D3D12DDI_TILED_RESOURCE_COORDINATE start{1, 2, 3, 4}, source_start{};
        const D3D12DDI_TILE_REGION_SIZE size{4, FALSE, 0, 0, 0};
        const D3D12DDI_TILE_RANGE_FLAGS range = D3D12DDI_TILE_RANGE_FLAG_NONE; const UINT heap_start = 7, count = 4;
        f.expected = {{&resource}, {&source}, &start, &source_start, &size, {&heap}, 1, 1, &range, &heap_start, &count,
            D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD};
        auto update = [&](const native12::QueueEngineSlot& s) {
            const auto& e = f.expected;
            return f.registry.update_tiles(s, e.resource, e.regions, e.starts, e.sizes, e.heap, e.ranges, e.range_flags,
                e.heap_starts, e.counts, e.flags);
        };
        auto copy = [&](const native12::QueueEngineSlot& s) {
            const auto& e = f.expected;
            return f.registry.copy_tiles(s, e.resource, e.starts, e.source, e.source_start, e.sizes, e.flags);
        };
        assert(update(slot) == S_OK && copy(slot) == S_OK && f.tile_updates == 1 && f.tile_copies == 1);
        // Null pointers are handed on as null. The substitute accepts anything: whether the engine takes
        // this mapping is not shown here.
        const auto full = f.expected;
        f.expected = {{&resource}, {}, nullptr, nullptr, nullptr, {}, 1, 1, &range, nullptr, nullptr, D3D12DDI_TILE_MAPPING_FLAG_NONE};
        assert(update(slot) == S_OK && f.tile_updates == 2);
        f.expected = full;
        auto stale = slot; ++stale.serial; assert(update(stale) == E_INVALIDARG && copy(stale) == E_INVALIDARG);
        auto other = slot; other.owner = &foreign; assert(update(other) == E_INVALIDARG && copy(other) == E_INVALIDARG);
        assert(f.tile_updates == 2 && f.tile_copies == 1 && !f.device.lost);
        // A pinned queue admits no operation.
        struct Pinned { decltype(update)* update; decltype(copy)* copy; native12::QueueEngineSlot* slot; } pinned{&update, &copy, &slot};
        assert(f.registry.with_binding(slot.cookie, f.device, [](void* user, const native12::QueueBindingView*) -> HRESULT {
            auto p = static_cast<Pinned*>(user);
            return (*p->update)(*p->slot) == E_PENDING && (*p->copy)(*p->slot) == E_PENDING ? S_OK : E_FAIL;
        }, &pinned) == S_OK && f.tile_updates == 2 && f.tile_copies == 1 && !f.device.lost);
        // Inside the operation: a second one and the destroy wait, an ordinary hosted binding passes.
        f.tile_slot = &slot;
        f.inside_tiles = [](Fixture& g, void* cookie) {
            const auto& e = g.expected; const unsigned before = g.tile_updates;
            assert(g.registry.update_tiles(*g.tile_slot, e.resource, e.regions, e.starts, e.sizes, e.heap, e.ranges,
                e.range_flags, e.heap_starts, e.counts, e.flags) == E_PENDING && g.tile_updates == before);
            assert(g.registry.execute(*g.tile_slot, 0, nullptr) == E_PENDING && !g.executes);
            assert(g.registry.destroy(*g.tile_slot) == E_PENDING && g.tile_slot->cookie);
            BindingProbe probe{&g, native12::QueueEngineState::Executing};
            assert(g.registry.with_binding(cookie, g.device, check_binding, &probe) == S_OK);
        };
        assert(update(slot) == S_OK && f.tile_updates == 3 && !f.device.lost);
        f.inside_tiles = nullptr;
        assert(f.registry.execute(slot, 0, nullptr) == S_OK && f.executes == 1);
        // The engine's health after the call counts, as after an execute.
        f.engine_lost = true;
        assert(update(slot) == D3DDDIERR_DEVICEREMOVED && f.tile_updates == 4 && f.device.lost && f.errors == 1);
        assert(copy(slot) == D3DDDIERR_DEVICEREMOVED && f.tile_copies == 1);
    }
    for (bool copies : {false, true}) {   // a failed engine call removes the device
        Fixture f; native12::QueueEngineSlot slot{};
        assert(f.registry.create(args, f.rt(0), slot) == S_OK);
        f.fail_execute = true;
        const HRESULT hr = copies ? f.registry.copy_tiles(slot, {}, nullptr, {}, nullptr, nullptr, D3D12DDI_TILE_MAPPING_FLAG_NONE)
            : f.registry.update_tiles(slot, {}, 0, nullptr, nullptr, {}, 0, nullptr, nullptr, nullptr, D3D12DDI_TILE_MAPPING_FLAG_NONE);
        assert(hr == E_FAIL && f.device.lost && f.errors == 1 && f.tile_updates + f.tile_copies == 1);
    }
    {   // an engine without tile mappings refuses before admission
        native12::Device device; native12::QueueEngineSlot slot{&device, 1, &device};
        native12::QueueEngineRegistry bare(device, nullptr, {make_engine, execute_engine, close_engine, engine_health, nullptr});
        assert(bare.update_tiles(slot, {}, 0, nullptr, nullptr, {}, 0, nullptr, nullptr, nullptr, D3D12DDI_TILE_MAPPING_FLAG_NONE) == E_NOTIMPL);
        assert(bare.copy_tiles(slot, {}, nullptr, {}, nullptr, nullptr, D3D12DDI_TILE_MAPPING_FLAG_NONE) == E_NOTIMPL && !device.lost);
    }
    {
        Fixture f;
        native12::QueueEngineSlot slot{};
        f.fail_create = true;
        assert(f.registry.create(args, f.rt(0), slot) == E_OUTOFMEMORY && !slot.cookie && !f.engine_creates);
        f.fail_create = false; f.fail_engine = true;
        assert(f.registry.create(args, f.rt(0), slot) == E_OUTOFMEMORY && !slot.cookie && f.closes == 1);
        unsigned unresolved{};
        assert(f.registry.discard_retired_metadata(unresolved) == S_OK && !f.device.lost);
    }
    {
        Fixture f;
        native12::QueueEngineSlot slot{};
        f.fail_engine = true; f.fail_close = true;
        assert(f.registry.create(args, f.rt(0), slot) == E_OUTOFMEMORY && !slot.cookie);
        assert(f.device.lost && f.closes == 1 && f.runtime[0].live);
        unsigned unresolved{};
        assert(f.registry.discard_retired_metadata(unresolved) == S_FALSE && unresolved == 1 && f.closes == 1);
    }
    {
        Fixture f;
        native12::QueueEngineSlot slot{};
        assert(f.registry.create(args, f.rt(0), slot) == S_OK);
        f.fail_proof = true; // Engine remains healthy; missing close proof still forbids native close.
        assert(f.registry.destroy(slot) == E_FAIL && !slot.cookie && f.device.lost);
        assert(!f.engine_lost && !f.closes && f.engine_destroys == 1);
        unsigned unresolved{};
        assert(f.registry.discard_retired_metadata(unresolved) == S_FALSE && unresolved == 1);
    }
    {
        Fixture f;
        native12::QueueEngineSlot slot{};
        assert(f.registry.create(args, f.rt(0), slot) == S_OK);
        f.fail_close = true;
        assert(f.registry.destroy(slot) == E_FAIL && !slot.cookie && f.device.lost);
        assert(f.closes == 1 && f.engine_destroys == 1);
        unsigned unresolved{};
        assert(f.registry.discard_retired_metadata(unresolved) == S_FALSE && unresolved == 1 && f.closes == 1);
    }
    for (bool execute_loss : {false, true}) {
        Fixture f;
        native12::QueueEngineSlot slot{};
        assert(f.registry.create(args, f.rt(0), slot) == S_OK);
        if (execute_loss) {
            f.fail_execute = true;
            assert(f.registry.execute(slot, 0, nullptr) == E_FAIL && f.device.lost);
        } else f.lose_destroy = true;
        void* cookie = slot.cookie;
        assert(f.registry.destroy(slot) == D3DDDIERR_DEVICEREMOVED && !slot.cookie);
        assert(f.engine_destroys == 1 && f.closes == 0 && f.runtime[0].live);
        BindingProbe probe{&f, native12::QueueEngineState::Live};
        assert(f.registry.with_binding(cookie, f.device, check_binding, &probe) == E_INVALIDARG);
        unsigned unresolved{};
        assert(f.registry.discard_retired_metadata(unresolved) == S_FALSE && unresolved == 1 && !f.closes);
    }
    test_destroy_while_pinned(args);
    test_failed_create_teardown(args);
    test_malformed_engine_create(args);
    test_concurrent_execute(args);
    std::puts("PASSED: two bound engine queues, execution, retirement before context close, retained loss, validated cookie pins; native fence transport unimplemented");
}
