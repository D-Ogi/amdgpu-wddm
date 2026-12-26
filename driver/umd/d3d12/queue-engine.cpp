// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "queue-engine.h"
#include "present-copy-sync.h"
#include "queue-request.h"
#include <d3dkmthk.h>
#include <limits>
#include <new>

namespace native12 {
struct QueueEngineOwner {
    QueueContext context;
    D3D12DDI_HRTCOMMANDQUEUE runtime;
    // The request the context was, or for a COMPUTE or COPY queue will be, opened with (bind_context).
    D3D12DDIARG_CREATECOMMANDQUEUE_0050 desc{};
    ContextRequest request;
    bool opened_at_bind{};
    engine_ddi::EngineQueue* engine{};
    QueueEngineOwner* next{};
    // Per-queue lock protecting state, pins, operation_thread, and binding_context so distinct queues
    // execute admit/with_binding/leave under Shared lock_ without device-wide exclusive contention.
    // Universal lock order: lock_ (Shared or Exclusive) -> q->state_lock (Exclusive). Never reversed.
    SRWLOCK state_lock = SRWLOCK_INIT;
    QueueEngineState state{QueueEngineState::Creating};
    unsigned pins{};
    UINT64 serial{};
    HANDLE binding_context{};
    DWORD operation_thread{};
    QueueEngineOwner(D3D12DDI_HRTCOMMANDQUEUE q,
        const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062& cb) : context(q, cb), runtime(q) {}
};
QueueEngineOps QueueEngineOps::native() noexcept {
    QueueEngineOps ops{engine_ddi::create_engine_queue, engine_ddi::execute_command_lists};
    ops.update_tiles = engine_ddi::update_tile_mappings; ops.copy_tiles = engine_ddi::copy_tile_mappings;
    ops.present_copy = engine_ddi::present_copy_list_mark;
    ops.execute_mode = engine_ddi::execute_command_lists_mode;
    return ops;
}
QueueEngineRegistry::QueueEngineRegistry(Device& device, engine_ddi::DeviceContext* engine,
    QueueEngineOps ops) noexcept : device_(device), engine_(engine), ops_(ops) {}

// Caller holds lock_. Comparing the opaque cookie does not dereference it.
QueueEngineOwner* QueueEngineRegistry::find(void* cookie, UINT64 serial) noexcept {
    for (auto q = head_; q; q = q->next)
        if (q == cookie && (!serial || q->serial == serial)) return q;
    return nullptr;
}
void QueueEngineRegistry::erase(QueueEngineOwner* q) noexcept {
    AcquireSRWLockExclusive(&lock_);
    auto link = &head_;
    while (*link && *link != q) link = &(*link)->next;
    if (*link) *link = q->next;
    ReleaseSRWLockExclusive(&lock_);
    delete q;
}
HRESULT QueueEngineRegistry::release_context(QueueEngineOwner* q) noexcept {
    // Engine destruction may report a timeout through ShellHooks. In that case
    // its return alone is not retirement proof: retain the runtime context.
    AcquireSRWLockShared(&lock_);
    AcquireSRWLockExclusive(&q->state_lock);
    q->state = QueueEngineState::Retired;
    const bool pinned = q->pins != 0;
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    const HRESULT engine_health = ops_.check_health(ops_.health_cookie);
    if (engine_health != S_OK) device_.remove();
    HRESULT hr = pinned ? E_PENDING :
        device_.lost.load() ? D3DDDIERR_DEVICEREMOVED : q->context.close();
    if (hr != S_OK) {
        q->context.invalidate_runtime();
        AcquireSRWLockShared(&lock_);
        AcquireSRWLockExclusive(&q->state_lock);
        q->state = QueueEngineState::Retired;
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        device_.remove();
    } else {
        erase(q);
    }
    return hr;
}
HRESULT QueueEngineRegistry::create(const D3D12DDIARG_CREATECOMMANDQUEUE_0050& args,
    D3D12DDI_HRTCOMMANDQUEUE runtime, QueueEngineSlot& slot) noexcept {
    if (slot.cookie || slot.serial || slot.owner || !engine_ || !ops_.create || !ops_.execute || !ops_.close || !ops_.check_health)
        return E_INVALIDARG;
    if (device_.lost.load()) return D3DDDIERR_DEVICEREMOVED;
    HRESULT health = ops_.check_health(ops_.health_cookie);
    if (health != S_OK) { device_.remove(); return FAILED(health) ? health : E_UNEXPECTED; }
    ContextRequest request;
    HRESULT hr = request.prepare(args);
    if (hr != S_OK) return hr;
    auto q = new(std::nothrow) QueueEngineOwner(runtime, device_.callbacks);
    if (!q) return E_OUTOFMEMORY;
    AcquireSRWLockExclusive(&lock_);
    if (serial_ == std::numeric_limits<UINT64>::max()) {
        ReleaseSRWLockExclusive(&lock_); delete q; return E_OUTOFMEMORY;
    }
    q->desc = args; q->opened_at_bind = ContextRequest::opened_at_bind(args);
    (void)q->request.prepare(args);   // the same arguments that request.prepare admitted
    q->serial = ++serial_; q->operation_thread = GetCurrentThreadId();
    q->next = head_; head_ = q;
    ReleaseSRWLockExclusive(&lock_);
    // A DIRECT queue runs on GFX, node 0, and opens its context now. A COMPUTE or COPY queue opens its
    // context at the engine's bind of its VkQueue below, on the node of the family the engine took for it.
    if (!q->opened_at_bind) {
        hr = q->context.open(q->request.args);
        if (hr != S_OK) {
            if (q->context.handle()) release_context(q); else erase(q);
            return FAILED(hr) ? hr : E_UNEXPECTED;
        }
        AcquireSRWLockShared(&lock_);
        AcquireSRWLockExclusive(&q->state_lock);
        q->binding_context = q->context.handle();
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
    }
    BC250_VKD3D_COMMAND_QUEUE_DESC desc{};
    desc.Size = sizeof(desc);
    desc.Type = (args.QueueFlags & D3D12DDI_COMMAND_QUEUE_FLAG_3D) ? D3D12_COMMAND_LIST_TYPE_DIRECT :
        (args.QueueFlags & D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) ? D3D12_COMMAND_LIST_TYPE_COMPUTE :
        D3D12_COMMAND_LIST_TYPE_COPY;
    desc.NodeMask = args.NodeMask;
    // Create has no priority parameter in DDI0050. Zero priority/flags are the
    // default engine policy; ContextRequest already rejects creation flags.
    hr = ops_.create(engine_, &desc, q, &q->engine);
    if (hr != S_OK || !q->engine) {
        const HRESULT failure = FAILED(hr) ? hr : E_UNEXPECTED;
        if (q->engine) {
            // Malformed engine ownership result: do not dereference an object
            // that the failed create never transferred. Keep its context.
            q->context.invalidate_runtime();
            AcquireSRWLockShared(&lock_);
            AcquireSRWLockExclusive(&q->state_lock);
            q->state = QueueEngineState::Retired;
            ReleaseSRWLockExclusive(&q->state_lock);
            ReleaseSRWLockShared(&lock_);
            device_.remove();
        } else {
            release_context(q);
        }
        return failure;
    }
    // An engine queue that never bound its VkQueue has no context to submit on: refuse the queue, as a
    // failed engine create is refused.
    if (!q->context.handle()) {
        ddi_chain_failure("queue-unbound", E_UNEXPECTED);
        AcquireSRWLockShared(&lock_);
        AcquireSRWLockExclusive(&q->state_lock);
        q->state = QueueEngineState::Destroying;
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        const HRESULT close_hr = ops_.close(&q->engine);
        if (close_hr == S_OK && !q->engine) release_context(q);
        else {
            q->context.invalidate_runtime();
            AcquireSRWLockShared(&lock_);
            AcquireSRWLockExclusive(&q->state_lock);
            q->state = QueueEngineState::Retired;
            ReleaseSRWLockExclusive(&q->state_lock);
            ReleaseSRWLockShared(&lock_);
            device_.remove();
        }
        return E_UNEXPECTED;
    }
    if (device_.lost.load() || ops_.check_health(ops_.health_cookie) != S_OK) {
        device_.remove();
        AcquireSRWLockShared(&lock_);
        AcquireSRWLockExclusive(&q->state_lock);
        q->state = QueueEngineState::Destroying;
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        const HRESULT close_hr = ops_.close(&q->engine);
        if (close_hr == S_OK && !q->engine) release_context(q);
        else {
            q->context.invalidate_runtime();
            AcquireSRWLockShared(&lock_);
            AcquireSRWLockExclusive(&q->state_lock);
            q->state = QueueEngineState::Retired;
            ReleaseSRWLockExclusive(&q->state_lock);
            ReleaseSRWLockShared(&lock_);
        }
        return D3DDDIERR_DEVICEREMOVED;
    }
    AcquireSRWLockShared(&lock_);
    AcquireSRWLockExclusive(&q->state_lock);
    q->state = QueueEngineState::Live; q->operation_thread = 0;
    slot = {q, q->serial, &device_};
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    return S_OK;
}
HRESULT QueueEngineRegistry::admit(const QueueEngineSlot& slot, QueueEngineOwner*& queue) noexcept {
    queue = nullptr;
    if (slot.owner != &device_ || !slot.cookie || !slot.serial) return E_INVALIDARG;
    if (device_.lost.load()) return D3DDDIERR_DEVICEREMOVED;
    AcquireSRWLockShared(&lock_);
    auto q = find(slot.cookie, slot.serial);
    if (!q) { ReleaseSRWLockShared(&lock_); return E_INVALIDARG; }
    AcquireSRWLockExclusive(&q->state_lock);
    if (q->state != QueueEngineState::Live || q->pins) {
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        return E_PENDING;
    }
    q->state = QueueEngineState::Executing; q->operation_thread = GetCurrentThreadId();
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    queue = q; return S_OK;
}
HRESULT QueueEngineRegistry::leave(QueueEngineOwner* q, HRESULT hr) noexcept {
    if (hr == S_OK) {
        hr = ops_.check_health(ops_.health_cookie);
        if (hr != S_OK) ddi_chain_failure("queue-health",hr);
    } else ddi_chain_failure("queue-operation",hr);
    AcquireSRWLockShared(&lock_);
    AcquireSRWLockExclusive(&q->state_lock);
    q->state = QueueEngineState::Live; q->operation_thread = 0;
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    if (hr != S_OK) { device_.remove(); if (SUCCEEDED(hr)) hr = E_UNEXPECTED; }
    return hr == S_OK && device_.lost.load() ? D3DDDIERR_DEVICEREMOVED : hr;
}
HRESULT QueueEngineRegistry::execute(const QueueEngineSlot& slot, UINT count,
    const D3D12DDI_HCOMMANDLIST* lists) noexcept {
    if (count && !lists) return E_INVALIDARG;
    QueueEngineOwner* q; const HRESULT hr = admit(slot, q);
    if (hr != S_OK) return hr;
    return leave(q, execute_lists(q, count, lists));
}
HRESULT QueueEngineRegistry::execute_concurrent(const QueueEngineSlot& slot, UINT count,
    const D3D12DDI_HCOMMANDLIST* lists, bool* needs_exclusive) noexcept {
    if (needs_exclusive) *needs_exclusive = false;
    if (count && !lists) return E_INVALIDARG;
    if (!ops_.execute_mode) {
        if (needs_exclusive) *needs_exclusive = true;
        return E_PENDING;
    }
    QueueEngineOwner* q; const HRESULT admit_hr = admit(slot, q);
    if (admit_hr != S_OK) {
        if (admit_hr == E_PENDING && needs_exclusive) *needs_exclusive = true;
        return admit_hr;
    }
    bool defer = false;
    if (ops_.present_copy && count) {
        for (UINT i = 0; i < count; ++i) {
            PresentCopyListMark* mark = nullptr;
            if (ops_.present_copy(engine_, lists[i], &mark) == S_OK && mark &&
                mark->state() != PresentCopyListMark::Empty) {
                defer = true;
                break;
            }
        }
    }
    HRESULT hr = E_PENDING;
    if (!defer) hr = ops_.execute_mode(q->engine, count, lists, false, &defer);
    if (defer) {
        AcquireSRWLockShared(&lock_);
        AcquireSRWLockExclusive(&q->state_lock);
        q->state = QueueEngineState::Live;
        q->operation_thread = 0;
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        if (needs_exclusive) *needs_exclusive = true;
        return E_PENDING;
    }
    return leave(q, hr);
}
// BD-133 (present-copy-sync.h): a list that a present recorded a copy on carries a ticket, its surface's completion
// fence C_S and the value k the present context waits for before that present's kernel present. Its execute submits
// the work up to and including that list and then signals C_S = k on this queue's own context, so the signal follows
// the copy on the context that executed it: the engine submits everything to the queue's bound context before it
// returns (engine-ddi.h, execute_command_lists, INLINE mode), and a software signal needs the work before it flushed
// (nc-d3dumddi-pfnd3dddi_signalsynchronizationobjectfromgpu2cb.md). The batch is split after each list with a
// ticket; unmarked lists keep their order, and an execute with none is the engine call alone, as before. No wait is
// queued here at all, for anything: a copy surface is taken only when its last reader retired (present_copy_reuse).
// Refused before anything is submitted, with one line and a removed device (leave): a list that carries a ticket
// already executed, or the same ticket twice in one call, because a ticket is signaled once and never reused. A
// failed signal is returned and removes the device too: its present waits for that value and nothing else signals it.
HRESULT QueueEngineRegistry::execute_lists(QueueEngineOwner* q, UINT count,
    const D3D12DDI_HCOMMANDLIST* lists) noexcept {
    if (!ops_.present_copy || !count) return ops_.execute(q->engine, count, lists);
    UINT tickets = 0;
    for (UINT i = 0; i < count; ++i) {
        PresentCopyListMark* mark = nullptr;
        // A handle that is no list of this device is the engine's to refuse, as before.
        if (ops_.present_copy(engine_, lists[i], &mark) != S_OK || !mark) continue;
        const PresentCopyListMark::State state = mark->state();
        if (state == PresentCopyListMark::Empty) continue;
        bool again = state == PresentCopyListMark::Executed;
        for (UINT j = 0; !again && j < i; ++j) {
            PresentCopyListMark* earlier = nullptr;
            again = ops_.present_copy(engine_, lists[j], &earlier) == S_OK && earlier == mark;
        }
        if (again) {
            ddi_refusal("present copy: a command list that carried a Present copy was executed again before its "
                        "Reset: its copy would write a surface that a later present may read, and its ticket is "
                        "signaled once; nothing of this execute is submitted and the device is removed");
            return D3DDDIERR_DEVICEREMOVED;
        }
        ++tickets;
    }
    if (!tickets) return ops_.execute(q->engine, count, lists);
    UINT from = 0;
    for (UINT i = 0; i < count; ++i) {
        PresentCopyListMark* mark = nullptr;
        if (ops_.present_copy(engine_, lists[i], &mark) != S_OK || !mark ||
            mark->state() != PresentCopyListMark::Pending)
            continue;
        HRESULT hr = ops_.execute(q->engine, i + 1 - from, lists + from);
        if (hr != S_OK) return hr;
        from = i + 1;
        PresentCopyTicket ticket{};
        if (!mark->take(&ticket)) return E_UNEXPECTED;    // checked above under the queue domain
        hr = device_.present.copy_signal(q->context.handle(), ticket);
        if (hr != S_OK) return FAILED(hr) ? hr : E_UNEXPECTED;
    }
    return from < count ? ops_.execute(q->engine, count - from, lists + from) : S_OK;
}
HRESULT QueueEngineRegistry::update_tiles(const QueueEngineSlot& slot, D3D12DDI_HRESOURCE resource, UINT region_count,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* region_starts, const D3D12DDI_TILE_REGION_SIZE* region_sizes,
    D3D12DDI_HHEAP heap, UINT range_count, const D3D12DDI_TILE_RANGE_FLAGS* range_flags,
    const UINT* heap_range_starts, const UINT* range_tile_counts, D3D12DDI_TILE_MAPPING_FLAGS flags) noexcept {
    if (!ops_.update_tiles) return E_NOTIMPL;
    QueueEngineOwner* q; const HRESULT hr = admit(slot, q);
    return hr != S_OK ? hr : leave(q, ops_.update_tiles(q->engine, resource, region_count, region_starts,
        region_sizes, heap, range_count, range_flags, heap_range_starts, range_tile_counts, flags));
}
HRESULT QueueEngineRegistry::copy_tiles(const QueueEngineSlot& slot, D3D12DDI_HRESOURCE dst,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* dst_start, D3D12DDI_HRESOURCE src,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* src_start, const D3D12DDI_TILE_REGION_SIZE* size,
    D3D12DDI_TILE_MAPPING_FLAGS flags) noexcept {
    if (!ops_.copy_tiles) return E_NOTIMPL;
    QueueEngineOwner* q; const HRESULT hr = admit(slot, q);
    return hr != S_OK ? hr : leave(q, ops_.copy_tiles(q->engine, dst, dst_start, src, src_start, size, flags));
}
HRESULT QueueEngineRegistry::destroy(QueueEngineSlot& slot) noexcept {
    if (!slot.cookie && !slot.serial && !slot.owner) return S_OK;
    if (slot.owner != &device_) return E_INVALIDARG;
    AcquireSRWLockShared(&lock_);
    auto q = slot.serial ? find(slot.cookie, slot.serial) : nullptr;
    if (!q) { ReleaseSRWLockShared(&lock_); return E_INVALIDARG; }
    AcquireSRWLockExclusive(&q->state_lock);
    if (q->state != QueueEngineState::Live || q->pins) {
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        return E_PENDING;
    }
    q->state = QueueEngineState::Destroying; q->operation_thread = GetCurrentThreadId();
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    HRESULT close_hr = ops_.close(&q->engine);
    if (close_hr == S_OK && q->engine) close_hr = E_UNEXPECTED;
    // All engine callbacks have finished. Prevent a new binding pin between
    // this check and context release; existing pins require retaining ownership.
    AcquireSRWLockShared(&lock_);
    AcquireSRWLockExclusive(&q->state_lock);
    const bool pinned = q->pins != 0;
    q->state = QueueEngineState::Retired;
    slot = {};
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    if (pinned || close_hr != S_OK) {
        q->context.invalidate_runtime(); device_.remove();
        return pinned ? E_PENDING : FAILED(close_hr) ? close_hr : E_UNEXPECTED;
    }
    return release_context(q);
}
HRESULT QueueEngineRegistry::present_context(const QueueEngineSlot& slot, HANDLE* context) noexcept {
    if (!context) return E_INVALIDARG;
    *context = nullptr;
    if (slot.owner != &device_ || !slot.cookie || !slot.serial) return E_INVALIDARG;
    if (device_.lost.load()) return D3DDDIERR_DEVICEREMOVED;
    AcquireSRWLockShared(&lock_);
    auto q = find(slot.cookie, slot.serial);
    if (!q) { ReleaseSRWLockShared(&lock_); return E_INVALIDARG; }
    AcquireSRWLockExclusive(&q->state_lock);
    HRESULT hr = (q->state != QueueEngineState::Live || q->pins) ? E_PENDING : S_OK;
    if (hr == S_OK) {
        *context = q->context.handle();
        if (!*context) hr = E_UNEXPECTED;
    }
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    return hr;
}
bool QueueEngineRegistry::owns(const QueueEngineSlot& slot) noexcept {
    if (slot.owner != &device_ || !slot.cookie || !slot.serial) return false;
    AcquireSRWLockShared(&lock_);
    auto q = find(slot.cookie, slot.serial);
    if (!q) { ReleaseSRWLockShared(&lock_); return false; }
    AcquireSRWLockExclusive(&q->state_lock);
    const bool owned = q->state != QueueEngineState::Retired;
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    return owned;
}
HRESULT QueueEngineRegistry::with_binding(void* cookie, Device& expected_device,
    QueueBindingCallback callback, void* user) noexcept {
    if (!cookie || &expected_device != &device_ || !callback) return E_INVALIDARG;
    AcquireSRWLockShared(&lock_);
    auto q = find(cookie, 0);
    if (!q) { ReleaseSRWLockShared(&lock_); return E_INVALIDARG; }
    AcquireSRWLockExclusive(&q->state_lock);
    if (q->state == QueueEngineState::Retired || !q->binding_context) {
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        return E_INVALIDARG;
    }
    if (q->state != QueueEngineState::Live && q->operation_thread != GetCurrentThreadId()) {
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        return E_PENDING;
    }
    if (q->pins == std::numeric_limits<unsigned>::max()) {
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        return E_OUTOFMEMORY;
    }
    ++q->pins;
    const QueueBindingView view{q->runtime, q->binding_context, q->state};
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    HRESULT hr = callback(user, &view);
    AcquireSRWLockShared(&lock_);
    AcquireSRWLockExclusive(&q->state_lock);
    --q->pins;
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    return hr;
}
HRESULT QueueEngineRegistry::bind_context(void* cookie, Device& expected_device,
    const ::_D3DKMT_CREATECONTEXTVIRTUAL& request) noexcept {
    if (!cookie || &expected_device != &device_) return E_INVALIDARG;
    AcquireSRWLockShared(&lock_);
    auto q = find(cookie, 0);
    if (!q) { ReleaseSRWLockShared(&lock_); return E_INVALIDARG; }
    AcquireSRWLockExclusive(&q->state_lock);
    if (q->state == QueueEngineState::Retired) {
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        return E_INVALIDARG;
    }
    if (q->binding_context) {
        const bool same = q->request.matches(request);
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        return same ? S_OK : E_NOTIMPL;
    }
    if (!q->opened_at_bind || q->state != QueueEngineState::Creating || q->operation_thread != GetCurrentThreadId()) {
        ReleaseSRWLockExclusive(&q->state_lock);
        ReleaseSRWLockShared(&lock_);
        return E_INVALIDARG;
    }
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    // Only this thread runs the queue's create (state Creating), so the request and the context change
    // here alone, and the owner stays: create alone erases it, after this bind has returned.
    ContextRequest& own = q->request;
    if (!own.matches(request) && (own.prepare(q->desc, true) != S_OK || !own.matches(request))) {
        (void)own.prepare(q->desc);
        return E_NOTIMPL;
    }
    const HRESULT hr = q->context.open(own.args);
    if (hr != S_OK) return FAILED(hr) ? hr : E_UNEXPECTED;
    if (ddi_trace_enabled())
        amdgpu_wddm_log::print("d3d12-ddi queue context at bind: node %u ip %u\n", own.args.NodeOrdinal,
            own.blob.ip_type);
    AcquireSRWLockShared(&lock_);
    AcquireSRWLockExclusive(&q->state_lock);
    q->binding_context = q->context.handle();
    ReleaseSRWLockExclusive(&q->state_lock);
    ReleaseSRWLockShared(&lock_);
    return S_OK;
}
HRESULT QueueEngineRegistry::discard_retired_metadata(unsigned& unresolved_contexts) noexcept {
    unresolved_contexts = 0;
    AcquireSRWLockExclusive(&lock_);
    for (auto q = head_; q; q = q->next) {
        AcquireSRWLockExclusive(&q->state_lock);
        const bool busy = (q->state != QueueEngineState::Retired || q->pins || q->engine);
        ReleaseSRWLockExclusive(&q->state_lock);
        if (busy) {
            ReleaseSRWLockExclusive(&lock_); return E_PENDING;
        }
    }
    auto list = head_; head_ = nullptr;
    ReleaseSRWLockExclusive(&lock_);
    while (list) {
        auto q = list; list = q->next;
        if (q->context.handle()) ++unresolved_contexts;
        q->context.invalidate_runtime(); delete q;
    }
    return unresolved_contexts ? S_FALSE : S_OK;
}
} // namespace native12
