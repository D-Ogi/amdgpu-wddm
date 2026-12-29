// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "native-queue-ddi.h"
#include "fence-ddi.h"
#include "device-engine.h"
#include "queue-request.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
#include <atomic>

namespace {
struct Fixture;
void register_fixture(Fixture*);
void unregister_fixture(Fixture*);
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
    unsigned creates{}, closes{}, engine_creates{}, executes{}, executes_mode{}, engine_destroys{}, errors{};
    bool fail_create{}, fail_engine{}, fail_close{}, lose_destroy{}, fail_execute{}, engine_lost{}, fail_proof{};
    bool mode_defer{}, mode_fail_epending{};
    native12::QueueEngineSlot* reentrant_destroy{};
    TileArguments expected{};
    unsigned tile_updates{}, tile_copies{};
    void (*inside_tiles)(Fixture&, void* cookie){};
    explicit Fixture(bool with_mode = false) : registry(device, reinterpret_cast<engine_ddi::DeviceContext*>(this),
        {make_engine, execute_engine, close_engine, engine_health, this, update_engine, copy_engine,
         nullptr, with_mode ? execute_engine_mode : nullptr}) {
        register_fixture(this);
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
    ~Fixture() { unregister_fixture(this); }
    D3D12DDI_HRTCOMMANDQUEUE rt(unsigned index) { return {&runtime[index]}; }
};
Fixture* fixtures[4]{};
void register_fixture(Fixture* f) { for (auto& entry : fixtures) if (!entry) {entry=f; return;} assert(false); }
void unregister_fixture(Fixture* f) { for (auto& entry : fixtures) if (entry==f) {entry=nullptr; return;} assert(false); }
Fixture* lookup(native12::Device& device) {for(auto f:fixtures)if(f && &f->device==&device)return f;return nullptr;}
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
    assert(desc->Type == D3D12_COMMAND_LIST_TYPE_DIRECT);
    ++f->engine_creates;
    BindingProbe probe{f, native12::QueueEngineState::Creating};
    assert(f->registry.with_binding(cookie, f->device, check_binding, &probe) == S_OK);
    if (f->fail_engine) return E_OUTOFMEMORY;
    *output = reinterpret_cast<engine_ddi::EngineQueue*>(new FakeQueue{f, cookie, probe.runtime});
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
HRESULT execute_engine_mode(engine_ddi::EngineQueue* engine, UINT count, const D3D12DDI_HCOMMANDLIST* lists,
    bool allow_borrow_direct, bool* needs_exclusive) noexcept {
    if (needs_exclusive) *needs_exclusive = false;
    auto q = reinterpret_cast<FakeQueue*>(engine); auto f = q->fixture;
    assert(!allow_borrow_direct);
    assert(!count || lists); ++f->executes_mode;
    if (f->mode_defer) { if (needs_exclusive) *needs_exclusive = true; return E_PENDING; }
    if (f->mode_fail_epending) return E_PENDING;
    BindingProbe probe{f, native12::QueueEngineState::Executing};
    assert(f->registry.with_binding(q->cookie, f->device, check_binding, &probe) == S_OK);
    if (f->reentrant_destroy) assert(f->registry.destroy(*f->reentrant_destroy) == E_PENDING);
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
    // The runtime context still exists during engine unbinding/retirement.
    assert(q->runtime->live);
    BindingProbe probe{f, native12::QueueEngineState::Destroying};
    assert(f->registry.with_binding(q->cookie, f->device, check_binding, &probe) == S_OK);
    if (f->lose_destroy) f->engine_lost = true; // No shell callback: health hook must catch this.
    delete q; *engine = nullptr;
    return f->lose_destroy ? D3DDDIERR_DEVICEREMOVED : f->fail_proof ? E_FAIL : S_OK;
}
D3D12DDIARG_CREATECOMMANDQUEUE_0050 descriptor() {
    D3D12DDIARG_CREATECOMMANDQUEUE_0050 d{};
    d.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D | D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE | D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
    return d;
}
void test_native_execute_paths(const D3D12DDI_DEVICE_FUNCS_CORE_0088& core,
    const D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001& queue, const D3D12DDIARG_CREATECOMMANDQUEUE_0050& args) {
    // 1. Shared fast path -> needs_exclusive -> Exclusive fallback succeeds without removing device.
    {
        auto fp = std::make_unique<Fixture>(true);
        Fixture& f = *fp;
        alignas(native12::QueueEngineSlot) native12::QueueEngineSlot slot{};
        D3D12DDI_HDEVICE device{&f.device}; D3D12DDI_HCOMMANDQUEUE q{&slot};
        assert(core.pfnCreateCommandQueue(device, &args, q, f.rt(0)) == S_OK);
        f.mode_defer = true;
        queue.pfnExecuteCommandLists(q, 0, nullptr);
        assert(!f.device.lost && !f.errors && f.executes_mode == 1 && f.executes == 1);
        f.mode_defer = false;
        // 2. Nested inside Exclusive QueueDomainScope goes directly to execute without touching execute_mode.
        {
            native12::QueueDomainScope serial(&f.device);
            queue.pfnExecuteCommandLists(q, 0, nullptr);
            assert(!f.device.lost && f.executes_mode == 1 && f.executes == 2);
        }
        // 3. Nested inside Shared QueueDomainScope runs execute_concurrent only and refuses (removes device)
        //    if needs_exclusive, without silently upgrading to Exclusive.
        f.mode_defer = true;
        {
            native12::QueueDomainScope shared(&f.device, native12::QueueDomainMode::Shared);
            queue.pfnExecuteCommandLists(q, 0, nullptr);
            assert(f.device.lost && f.errors == 1 && f.executes_mode == 2 && f.executes == 2);
        }
        f.mode_defer = false;
        core.pfnDestroyCommandQueue(device, q);
        unsigned unresolved{}; assert(f.registry.discard_retired_metadata(unresolved) == S_FALSE && unresolved == 1);
    }
    // 4. Non-deferral E_PENDING from execute_mode removes device with zero Exclusive fallback (no double submit).
    {
        auto fp = std::make_unique<Fixture>(true);
        Fixture& f = *fp;
        alignas(native12::QueueEngineSlot) native12::QueueEngineSlot slot{};
        D3D12DDI_HDEVICE device{&f.device}; D3D12DDI_HCOMMANDQUEUE q{&slot};
        assert(core.pfnCreateCommandQueue(device, &args, q, f.rt(0)) == S_OK);
        f.mode_fail_epending = true;
        queue.pfnExecuteCommandLists(q, 0, nullptr);
        assert(f.device.lost && f.executes_mode == 1 && f.executes == 0);
        f.mode_fail_epending = false;
        core.pfnDestroyCommandQueue(device, q);
        unsigned unresolved{}; assert(f.registry.discard_retired_metadata(unresolved) == S_FALSE && unresolved == 1);
    }
}
} // namespace

// Test-only implementations of root-owned DeviceEngine accessors. The actual
// QueueEngineRegistry and native DDI implementation are linked unchanged.
namespace native12 {
engine_ddi::DeviceContext* engine_context(Device& device) noexcept {
    return reinterpret_cast<engine_ddi::DeviceContext*>(lookup(device));
}
QueueEngineRegistry* engine_queues(Device& device) noexcept {
    auto f=lookup(device); return f ? &f->registry : nullptr;
}
}
int main() {
    native12::test_experiments();
    D3D12DDI_DEVICE_FUNCS_CORE_0088 core{};
    native12::install_native_queue_entries(core); native12::install_fence_entries(core);
    D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue{};
    D3D12DDI_EXTENDED_FEATURES_FUNCS_0021 ext{};
    native12::ddi_lookup_count=0;
    assert(native12::fill_native_queue_table(&queue)==S_OK);
    assert(native12::ddi_lookup_count==1);
    native12::ddi_lookup_count=0;
    assert(native12::fill_native_extended_table(&ext)==S_OK);
    assert(!queue.pfnUnused && !queue.pfnUnused2 && queue.pfnExecuteCommandLists &&
        queue.pfnSignalFence && queue.pfnWaitForFence && queue.pfnUpdateTileMappings && queue.pfnCopyTileMappings);
    assert(ext.pfnGetSupportedExtendedFeatures && ext.pfnGetSupportedExtendedFeatureVersions &&
        ext.pfnEnableExtendedFeature && ext.pfnSetExtendedFeatureCallbacks);
    auto unchanged=queue;
    assert(native12::fill_native_queue_table(&queue,sizeof(queue)-8)==E_INVALIDARG && !std::memcmp(&queue,&unchanged,sizeof(queue)));
    auto ext_unchanged=ext;
    assert(native12::fill_native_extended_table(&ext,sizeof(ext)-8)==E_INVALIDARG && !std::memcmp(&ext,&ext_unchanged,sizeof(ext)));
#if defined(D3D12DDI_BUILD_VERSION_0119)
    D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 ext96{};
    assert(native12::fill_native_extended_table(&ext96)==S_OK);
    assert(ext96.pfnGetSupportedExtendedFeatures &&
        ext96.pfnGetSupportedExtendedFeatureVersions==ext.pfnGetSupportedExtendedFeatureVersions &&
        ext96.pfnEnableExtendedFeature==ext.pfnEnableExtendedFeature &&
        ext96.pfnSetExtendedFeatureCallbacks==ext.pfnSetExtendedFeatureCallbacks);
    const auto ext96_unchanged=ext96;
    for(SIZE_T bytes:{sizeof(ext96)-1,sizeof(ext96)+1})
        assert(native12::fill_native_extended_table(&ext96,bytes)==E_INVALIDARG &&
            !std::memcmp(&ext96,&ext96_unchanged,sizeof(ext96)));
    assert(native12::fill_native_extended_table(static_cast<D3D12DDI_EXTENDED_FEATURES_FUNCS_0096*>(nullptr))==E_INVALIDARG);
#endif
    const auto args=descriptor();
    {
        Fixture f;
        D3D12DDI_HDEVICE device{&f.device};
        assert(core.pfnCalcPrivateCommandQueueSize(device,&args)==sizeof(native12::QueueEngineSlot));
        alignas(native12::QueueEngineSlot) unsigned char storage[sizeof(native12::QueueEngineSlot)+16];
        std::memset(storage,0xcd,sizeof(storage));
        D3D12DDI_HCOMMANDQUEUE q{storage};
        {   // A refused request keeps its size, leaves storage untouched and reaches no engine.
            auto refused=args;refused.NodeMask=2;
            assert(core.pfnCalcPrivateCommandQueueSize(device,&refused)==sizeof(native12::QueueEngineSlot));
            assert(core.pfnCalcPrivateCommandQueueSize(device,nullptr)==sizeof(native12::QueueEngineSlot));
            assert(core.pfnCreateCommandQueue(device,&refused,q,f.rt(0))==E_NOTIMPL);
            for(unsigned char byte:storage)assert(byte==0xcd);
            assert(f.engine_creates==0 && !f.device.lost);
        }
        assert(core.pfnCreateCommandQueue(device,&args,q,f.rt(0))==S_OK);
        assert(native12::resolve_queue_device(q)==&f.device);
        auto slot=reinterpret_cast<native12::QueueEngineSlot*>(storage);
        assert(slot->owner==&f.device && f.registry.owns(*slot));
        for(size_t i=sizeof(*slot);i<sizeof(storage);++i)assert(storage[i]==0xcd);
        D3D12DDI_HCOMMANDLIST list{};queue.pfnExecuteCommandLists(q,1,&list);
        assert(f.executes==1 && !f.device.lost);
        D3D12DDI_FENCE placement{};placement.FenceValue.BaseAddress=0x100002000;
        placement.FenceMonitoredValue.BaseAddress=0x100003000;
        D3D12DDIARG_CREATE_FENCE create_fence{1,&placement};
        alignas(native12::FenceState) unsigned char fence_storage[sizeof(native12::FenceState)];
        D3D12DDI_HFENCE fence{fence_storage};
        assert(core.pfnCreateFence(device,fence,&create_fence)==S_OK);
        D3D12DDIARG_FENCE_OPERATION signal{fence,71,99};queue.pfnSignalFence(q,&signal);
        assert(signal.PhysicalAdapterMask==1 && signal.Value==71 && signal.Fence.pDrvPrivate==fence_storage);
        assert(f.executes==1 && f.engine_creates==1 && f.engine_destroys==0 && !f.device.lost);
        auto stale=*slot;++stale.serial;assert(!native12::resolve_queue_device({&stale}));
        core.pfnDestroyFence(device,fence);core.pfnDestroyCommandQueue(device,q);
        assert(f.engine_destroys==1 && f.closes==1 && !f.runtime[0].live && !f.device.lost);
        unsigned unresolved{};assert(f.registry.discard_retired_metadata(unresolved)==S_OK);
    }
    {
        Fixture f,other;native12::QueueEngineSlot slot{};
        D3D12DDI_HDEVICE device{&f.device};D3D12DDI_HCOMMANDQUEUE q{&slot};
        assert(core.pfnCreateCommandQueue(device,&args,q,f.rt(0))==S_OK);
        auto forged=slot;forged.owner=&other.device;assert(!native12::resolve_queue_device({&forged}));
        native12::FenceState foreign{&other.device,{}};
        D3D12DDIARG_FENCE_OPERATION signal{{&foreign},2,77};queue.pfnSignalFence(q,&signal);
        assert(signal.PhysicalAdapterMask==0 && f.device.lost && !other.device.lost && !f.executes);
        core.pfnDestroyCommandQueue(device,q);assert(!f.closes && f.engine_destroys==1);
        unsigned unresolved{};assert(f.registry.discard_retired_metadata(unresolved)==S_FALSE && unresolved==1);
    }
    {   // The tile slots hand the runtime's arguments to the engine queue; a failure removes the device.
        Fixture f,other;native12::QueueEngineSlot slot{};
        D3D12DDI_HDEVICE device{&f.device};D3D12DDI_HCOMMANDQUEUE q{&slot};
        assert(core.pfnCreateCommandQueue(device,&args,q,f.rt(0))==S_OK);
        int resource{},source{},heap{};
        const D3D12DDI_TILED_RESOURCE_COORDINATE start{1,2,3,4},source_start{};
        const D3D12DDI_TILE_REGION_SIZE size{4,FALSE,0,0,0};
        const D3D12DDI_TILE_RANGE_FLAGS range=D3D12DDI_TILE_RANGE_FLAG_NONE;const UINT heap_start=7,count=4;
        f.expected={{&resource},{&source},&start,&source_start,&size,{&heap},1,1,&range,&heap_start,&count,
            D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD};
        queue.pfnUpdateTileMappings(q,{&resource},1,&start,&size,{&heap},1,&range,&heap_start,&count,D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD);
        queue.pfnCopyTileMappings(q,{&resource},&start,{&source},&source_start,&size,D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD);
        assert(f.tile_updates==1 && f.tile_copies==1 && !f.device.lost && !f.executes);
        auto forged=slot;forged.owner=&other.device;
        queue.pfnUpdateTileMappings({&forged},{&resource},1,&start,&size,{&heap},1,&range,&heap_start,&count,D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD);
        assert(f.tile_updates==1 && !f.device.lost && other.device.lost);
        f.fail_execute=true;
        queue.pfnCopyTileMappings(q,{&resource},&start,{&source},&source_start,&size,D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD);
        assert(f.tile_copies==2 && f.device.lost);
        core.pfnDestroyCommandQueue(device,q);
        unsigned unresolved{};assert(f.registry.discard_retired_metadata(unresolved)==S_FALSE && unresolved==1);
    }
    {
        Fixture f;native12::QueueEngineSlot slot{};
        D3D12DDI_HDEVICE device{&f.device};D3D12DDI_HCOMMANDQUEUE q{&slot};
        assert(core.pfnCreateCommandQueue(device,&args,q,f.rt(0))==S_OK);
        // The wait is the signal's mirror: this node is selected, the runtime queues its own kernel wait, and
        // nothing is submitted. A wait with no fence, and a wait naming another device's fence, each refuse -
        // and a refusal of either slot must never be a device loss (BD-075 round 2).
        D3D12DDI_FENCE placement{};placement.FenceValue.BaseAddress=0x300010000ULL;
        D3D12DDIARG_CREATE_FENCE create_fence{1,&placement};
        alignas(native12::FenceState) unsigned char fence_storage[sizeof(native12::FenceState)];
        D3D12DDI_HFENCE fence{fence_storage};
        assert(core.pfnCreateFence(device,fence,&create_fence)==S_OK);
        D3D12DDIARG_FENCE_OPERATION wait{fence,17,88};queue.pfnWaitForFence(q,&wait);
        assert(wait.PhysicalAdapterMask==1 && wait.Value==17 && wait.Fence.pDrvPrivate==fence_storage);
        assert(!f.device.lost && !f.executes);
        D3D12DDIARG_FENCE_OPERATION headless{{},17,88};queue.pfnWaitForFence(q,&headless);
        assert(headless.PhysicalAdapterMask==0 && f.device.lost && !f.executes);
        core.pfnDestroyFence(device,fence);core.pfnDestroyCommandQueue(device,q);
        unsigned unresolved{};assert(f.registry.discard_retired_metadata(unresolved)==S_FALSE && unresolved==1);
    }
    {   // A wait naming a fence of another device removes this device and leaves the other alone.
        Fixture f,other;native12::QueueEngineSlot slot{};
        D3D12DDI_HDEVICE device{&f.device};D3D12DDI_HCOMMANDQUEUE q{&slot};
        assert(core.pfnCreateCommandQueue(device,&args,q,f.rt(0))==S_OK);
        native12::FenceState foreign{&other.device,{}};
        D3D12DDIARG_FENCE_OPERATION wait{{&foreign},3,88};queue.pfnWaitForFence(q,&wait);
        assert(wait.PhysicalAdapterMask==0 && f.device.lost && !other.device.lost && !f.executes);
        core.pfnDestroyCommandQueue(device,q);
        unsigned unresolved{};assert(f.registry.discard_retired_metadata(unresolved)==S_FALSE && unresolved==1);
    }
    {
        Fixture f;D3D12DDI_HDEVICE device{&f.device};
        UINT32 count=1;auto feature=D3D12DDI_FEATURE_0020_VIDEO;
        assert(ext.pfnGetSupportedExtendedFeatures(device,&count,&feature)==S_OK && !count);
        assert(feature==D3D12DDI_FEATURE_0020_VIDEO && !f.device.lost);
        count=1;UINT32 version=123;
        assert(ext.pfnGetSupportedExtendedFeatureVersions(device,feature,&count,&version)==E_NOTIMPL && !count && version==123);
        assert(ext.pfnEnableExtendedFeature(device,feature,version)==E_NOTIMPL);
        assert(ext.pfnSetExtendedFeatureCallbacks(device,D3D12DDI_TABLE_TYPE_DEVICE_CORE,&core,sizeof(core))==E_NOTIMPL);
        assert(!f.device.lost && !f.engine_creates && !f.creates);
    }
#if defined(D3D12DDI_BUILD_VERSION_0119)
    {
        Fixture f;D3D12DDI_HDEVICE device{&f.device};
        D3D12DDI_FEATURE_0020 features[]={D3D12DDI_FEATURE_0020_VIDEO,D3D12DDI_FEATURE_0021_SHADERCACHING};
        const auto unknown=static_cast<D3D12DDI_FEATURE_0020>(0x7fffffffu);
        for(auto highest:{static_cast<D3D12DDI_FEATURE_0020>(0),D3D12DDI_FEATURE_0020_VIDEO,unknown}) {
            UINT32 count=0;
            assert(ext96.pfnGetSupportedExtendedFeatures(device,highest,&count,nullptr)==S_OK && !count);
            count=2;
            assert(ext96.pfnGetSupportedExtendedFeatures(device,highest,&count,features)==S_OK && !count);
            assert(features[0]==D3D12DDI_FEATURE_0020_VIDEO && features[1]==D3D12DDI_FEATURE_0021_SHADERCACHING);
        }
        UINT32 count=2,versions[]={123,456};
        assert(ext96.pfnGetSupportedExtendedFeatureVersions(device,unknown,&count,versions)==E_NOTIMPL && !count);
        assert(versions[0]==123 && versions[1]==456);
        assert(ext96.pfnEnableExtendedFeature(device,unknown,123)==E_NOTIMPL);
        const auto unknown_table=static_cast<D3D12DDI_TABLE_TYPE>(0x7fffffffu);
        assert(ext96.pfnSetExtendedFeatureCallbacks(device,unknown_table,&core,sizeof(core))==E_NOTIMPL);
        count=2;
        assert(ext96.pfnGetSupportedExtendedFeatures({},unknown,&count,features)==E_INVALIDARG && count==2);
#pragma warning(suppress:6387) // Intentional invalid-count negative control.
        assert(ext96.pfnGetSupportedExtendedFeatures(device,unknown,nullptr,nullptr)==E_INVALIDARG);
        assert(!f.device.lost && !f.engine_creates && !f.creates);
        f.device.lost.store(true);
        assert(ext96.pfnGetSupportedExtendedFeatures(device,unknown,&count,features)==D3DDDIERR_DEVICEREMOVED && count==2);
        assert(ext96.pfnGetSupportedExtendedFeatureVersions(device,unknown,&count,versions)==D3DDDIERR_DEVICEREMOVED && count==2);
        assert(ext96.pfnEnableExtendedFeature(device,unknown,123)==D3DDDIERR_DEVICEREMOVED);
        assert(ext96.pfnSetExtendedFeatureCallbacks(device,unknown_table,&core,sizeof(core))==D3DDDIERR_DEVICEREMOVED);
        assert(features[0]==D3D12DDI_FEATURE_0020_VIDEO && features[1]==D3D12DDI_FEATURE_0021_SHADERCACHING);
        assert(versions[0]==123 && versions[1]==456);
    }
    std::puts("PASSED: 0096 extended features: zero count at every upper bound, untouched output buffers, unknown-feature refusals and invalid/lost devices");
#endif
    test_native_execute_paths(core, queue, args);
    assert(native12::ddi_lookup_count==0);
    std::puts("PASSED: native typed queue create/execute/Signal and Wait mask/close, actual registry ownership, foreign fence refusal, tile mappings to the engine queue, and empty extended features; host-only");
}
