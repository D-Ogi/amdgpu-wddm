/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "device-state.h"
#include "engine-ddi/engine-ddi.h"

struct _D3DKMT_CREATECONTEXTVIRTUAL;   // d3dkmthk.h, which this header does not include

namespace native12 {
enum class QueueEngineState { Creating, Live, Executing, Destroying, Retired };
struct QueueBindingView {
    D3D12DDI_HRTCOMMANDQUEUE runtime_queue;
    HANDLE context; // Full-width native callback handle, never a KMT bridge token.
    // Borrowed context: hosted op6 creates only its32-bit alias token; op7 retires
    // that alias, never this physical context. Registry closes it after the
    // engine queue is released and an explicit close result proves GPU retirement.
    QueueEngineState state;
};
using QueueBindingCallback = HRESULT (APIENTRY*)(void*, const QueueBindingView*);

// Exactly the production engine-ddi boundary; explicit dependencies let host
// tests prove ordering with an engine substitute without loading a GPU driver.
struct QueueEngineOps {
    decltype(&engine_ddi::create_engine_queue) create{};
    decltype(&engine_ddi::execute_command_lists) execute{};
    // Required retirement proof, unlike engine-ddi's old VOID destroy API.
    // Only S_OK with *queue == nullptr means GPU retirement and engine ownership
    // release are both proven. A failure may retain *queue; the registry keeps
    // that engine ownership and its native context, without an expired callback.
    HRESULT (*close)(engine_ddi::EngineQueue**) noexcept{};
    // Required integration hook: query the actual engine ID3D12Device removed
    // reason, not merely Device::lost. The engine's bounded retirement failure
    // can set its own removed reason without invoking a shell callback.
    HRESULT (*check_health)(void*) noexcept{};
    void* health_cookie{};
    // The queue's tile mappings. Absent in an engine substitute that has none: the call is then
    // refused before admission.
    decltype(&engine_ddi::update_tile_mappings) update_tiles{};
    decltype(&engine_ddi::copy_tile_mappings) copy_tiles{};
    // BD-133: the ticket record of a command list (engine-ddi present_copy_list_mark, present-copy-sync.h). Execute
    // asks it for every list: a list that carries a Present copy is submitted and then its copy fence is signaled on
    // this queue's context (execute_lists). Absent in a substitute that records no copy.
    decltype(&engine_ddi::present_copy_list_mark) present_copy{};
    // Optional concurrent-queue execute entry (allow_borrow_direct=false). When absent, execute_concurrent
    // returns E_PENDING so the caller falls back to Exclusive QueueDomainScope and ops_.execute.
    decltype(&engine_ddi::execute_command_lists_mode) execute_mode{};
    // Native create/execute/tile mappings and the ticket records. Caller must supply close and check_health/cookie.
    static QueueEngineOps native() noexcept;
};
struct QueueEngineSlot { void* cookie{}; UINT64 serial{}; Device* owner{}; };
struct QueueEngineOwner;

// One per live engine DeviceContext. Device and engine context outlive this
// registry. No worker threads: all engine/runtime callbacks run synchronously
// in the caller's valid DDI scope. Runtime serializes each queue's lifetime;
// different queues may run concurrently. Explicit operations own all cleanup.
class QueueEngineRegistry final {
    Device& device_;
    engine_ddi::DeviceContext* engine_;
    QueueEngineOps ops_;
    SRWLOCK lock_ = SRWLOCK_INIT;
    QueueEngineOwner* head_{};
    UINT64 serial_{};
    class Held;
    QueueEngineOwner* find(void* cookie, UINT64 serial) noexcept;
    void erase(QueueEngineOwner*) noexcept;
    void retire_detached(QueueEngineOwner*) noexcept;
    HRESULT release_context(QueueEngineOwner*) noexcept;
    void teardown_failed_create(QueueEngineOwner* q, bool remove_on_close_failure) noexcept;
    // One operation of a queue at a time: execute and the tile mappings share this admission.
    // admit: owner, cookie, serial and device health, then Live without pins becomes Executing on
    // this thread. leave: the engine's health after the call, Live again, a failure removes the device.
    HRESULT admit(const QueueEngineSlot& slot, QueueEngineOwner*& queue) noexcept;
    HRESULT leave(QueueEngineOwner* queue, HRESULT result) noexcept;
    // BD-133: the engine's execute of lists, split after each list that carries a Present copy ticket, whose copy
    // fence is signaled on the queue's own context right after its submission (present-copy-sync.h).
    HRESULT execute_lists(QueueEngineOwner* queue, UINT count, const D3D12DDI_HCOMMANDLIST* lists) noexcept;
public:
    QueueEngineRegistry(Device& device, engine_ddi::DeviceContext* engine,
        QueueEngineOps ops = QueueEngineOps::native()) noexcept;
    QueueEngineRegistry(const QueueEngineRegistry&) = delete;
    QueueEngineRegistry& operator=(const QueueEngineRegistry&) = delete;
    HRESULT create(const D3D12DDIARG_CREATECOMMANDQUEUE_0050& args,
        D3D12DDI_HRTCOMMANDQUEUE runtime, QueueEngineSlot& slot) noexcept;
    HRESULT execute(const QueueEngineSlot& slot, UINT count,
        const D3D12DDI_HCOMMANDLIST* lists) noexcept;
    // Concurrent-queue execute path for Shared QueueDomainScope: sets *needs_exclusive = true (without removing
    // the device) only when a pre-submission deferral (missing execute_mode, busy/pinned queue, Present-copy
    // ticket, or cross-queue initialization borrow) requires Exclusive serialization. Any post-admission failure
    // leaves *needs_exclusive = false and removes the device via leave() so the caller never double-submits.
    HRESULT execute_concurrent(const QueueEngineSlot& slot, UINT count,
        const D3D12DDI_HCOMMANDLIST* lists, bool* needs_exclusive = nullptr) noexcept;
    // Every argument after the slot is the DDI slot's, unchanged, null arrays included.
    HRESULT update_tiles(const QueueEngineSlot& slot, D3D12DDI_HRESOURCE resource, UINT region_count,
        const D3D12DDI_TILED_RESOURCE_COORDINATE* region_starts, const D3D12DDI_TILE_REGION_SIZE* region_sizes,
        D3D12DDI_HHEAP heap, UINT range_count, const D3D12DDI_TILE_RANGE_FLAGS* range_flags,
        const UINT* heap_range_starts, const UINT* range_tile_counts, D3D12DDI_TILE_MAPPING_FLAGS flags) noexcept;
    HRESULT copy_tiles(const QueueEngineSlot& slot, D3D12DDI_HRESOURCE dst,
        const D3D12DDI_TILED_RESOURCE_COORDINATE* dst_start, D3D12DDI_HRESOURCE src,
        const D3D12DDI_TILED_RESOURCE_COORDINATE* src_start, const D3D12DDI_TILE_REGION_SIZE* size,
        D3D12DDI_TILE_MAPPING_FLAGS flags) noexcept;
    HRESULT destroy(QueueEngineSlot& slot) noexcept;
    // Present: the native context of a live queue, by the slot's cookie and serial as execute takes it.
    // Borrowed for the synchronous DDI call that asked; E_PENDING while the queue executes or is pinned.
    HRESULT present_context(const QueueEngineSlot& slot, HANDLE* context) noexcept;
    // Membership/serial check for an already-live runtime private slot. The
    // runtime still owns storage lifetime; this does not pin arbitrary memory.
    bool owns(const QueueEngineSlot& slot) noexcept;

    // Validates an opaque engine cookie by membership before any dereference.
    // Pins the owner across the callback, which runs outside the registry lock.
    // A concurrent/reentrant destroy returns E_PENDING without consuming slot.
    // The view is borrowed for this synchronous call only; never retain it or
    // use the runtime handle from a worker. Internal engine cookie NULL is not
    // an application queue and is deliberately refused here.
    HRESULT with_binding(void* cookie, Device& expected_device,
        QueueBindingCallback callback, void* user) noexcept;
    // The hosted ICD's CREATE_QUEUE_CONTEXT for the queue that cookie names (HostedQueue), before its alias.
    // A queue with an open context admits only the request it was opened with (E_NOTIMPL otherwise). A
    // COMPUTE or COPY queue has none before the engine's bind inside create (ContextRequest::opened_at_bind):
    // in state Creating, on the creating thread, the GFX/node 0 or the COMPUTE/node 2 request opens it here
    // with pfnCreateContextVirtualCb, outside the registry lock. Nothing else can open it.
    HRESULT bind_context(void* cookie, Device& expected_device, const ::_D3DKMT_CREATECONTEXTVIRTUAL& request) noexcept;

    // Terminal cleanup of failed, detached queue metadata only. Never calls an
    // expired runtime queue handle or claims that OS context storage was freed.
    // Active engine queues/pins prevent cleanup; destroy them first. Caller must
    // ensure no future callback can refer to these retired cookies.
    HRESULT discard_retired_metadata(unsigned& unresolved_contexts) noexcept;
};
} // namespace native12
