// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// engine-ddi: the engine parts of the shell's queue slots (create_engine_queue, destroy_engine_queue,
// execute_command_lists), the retirement fence of each engine queue, and the initialization of committed render
// targets and depth-stencil resources.
#include "internal.h"
#include "markers.h"
#include "replay.h"
#include "slab-pool.h"

namespace engine_ddi {

namespace {
bool valid_queue_type(UINT32 type) noexcept {
    return type == D3D12_COMMAND_LIST_TYPE_DIRECT || type == D3D12_COMMAND_LIST_TYPE_COMPUTE ||
           type == D3D12_COMMAND_LIST_TYPE_COPY;
}
} // namespace

// Completes retirement tracking after an engine submission on q. On ABI 1.16 fused submission timelines
// (q->vk_timeline != VK_NULL_HANDLE), queries the engine's last submitted timeline value without issuing a trailing
// queue->Signal(). On legacy queues, signals q->fence with signalled + 1. The caller holds q->submit_lock and has
// already set state bit 0 before invoking the engine submission.
HRESULT complete_submit_locked(EngineQueue* q, uint64_t signalled, uint64_t* out_value) noexcept {
    if (out_value) *out_value = 0;
    if (q->vk_timeline != VK_NULL_HANDLE) {
        DeviceContext* c = q->context;
        UINT64 last_submitted = signalled;
        HRESULT hr;
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
        if (q->harness_fail_signal.exchange(false))
            hr = E_FAIL;
        else
#endif
            hr = c->funcs.QueryQueueSubmissionState(q->queue, &last_submitted);
        if (SUCCEEDED(hr)) {
            if (last_submitted < signalled || last_submitted > kMaxTimelineValue) {
                // Counter regression or bit-63 overflow: fail closed and keep bit 0 set.
                return E_UNEXPECTED;
            }
            q->state.store(last_submitted << 1);
            if (out_value) *out_value = last_submitted;
        } else if (last_submitted > signalled && last_submitted <= kMaxTimelineValue) {
            // Partial multi-chunk failure: record the highest known submitted value while keeping bit 0 set.
            q->state.store((last_submitted << 1) | 1u);
        }
        // On failure bit 0 stays set: releases wait for the queue's next healthy submission, never an older one.
        return hr;
    }
    const uint64_t value = signalled + 1;
    HRESULT hr;
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
    if (q->harness_fail_signal.exchange(false))
        hr = E_FAIL;
    else
#endif
        hr = q->queue->Signal(q->fence, value);
    if (SUCCEEDED(hr)) {
        q->state.store(value << 1);          // the signal covers everything submitted before it
        if (out_value) *out_value = value;
    }
    // On failure bit 0 stays set: releases wait for the queue's next successful signal, never for an older one.
    return hr;
}

// Submits lists on q followed by retirement tracking. The caller holds q->submit_lock.
HRESULT submit_locked(EngineQueue* q, UINT count, ID3D12CommandList* const* lists, uint64_t* out_value) noexcept {
    // From here until retirement tracking succeeds, the queue has work that no signal covers (state bit 0).
    const uint64_t signalled = q->state.fetch_or(1) >> 1;
    if (count) q->queue->ExecuteCommandLists(count, lists);
    return complete_submit_locked(q, signalled, out_value);
}

// ---- Initialization of committed render targets and depth-stencil resources ------------------------------------
// engine-ddi makes a committed resource as a heap and a resource placed at 0 (resources.cpp). vkd3d-proton gives a
// placed render target or depth-stencil resource no initial layout transition, because D3D12 makes the application
// initialize a placed one; a committed one the application does not initialize. Each such committed resource is
// therefore queued at its create, and discarded as a whole (DiscardResource with no region) on engine-ddi's internal
// DIRECT list at the next execute_command_lists of the device, before that call's lists: nothing of the device
// reaches the resource on the GPU before an ExecuteCommandLists. One batch covers everything queued since the last.
// It runs on the executing queue when that is DIRECT, otherwise on a live DIRECT queue of the device; init_fence is
// signalled after it, and every queue waits for the last signalled value before its next lists. With no DIRECT queue
// the resources stay queued. vkd3d-proton does not check the D3D12 state for DiscardResource: every subresource goes
// from VK_IMAGE_LAYOUT_UNDEFINED to the resource's layout, and the content is undefined afterwards. A batch submits
// like any other work (submit_locked), so the release sequence covers it: a resource destroyed while a batch names
// it hands its engine resource to its backing, which releases it after retirement (resources.cpp).
namespace {
void unlink(DeviceContext* c, ResourceRecord* r, uint32_t state) noexcept {
    if (r->init_prev)
        r->init_prev->init_next = r->init_next;
    else
        c->init_head = r->init_next;
    if (r->init_next) r->init_next->init_prev = r->init_prev;
    r->init_prev = r->init_next = nullptr;
    r->init_state = state;
}

// Records pending GPU zero-clears (for recycled dirty slab suballocations) and/or RT/DS discards on an idle internal
// list matching target_type and closes it; *index names the list.
// The caller holds init_lock and the submit_lock of the queue that will run the list. A list whose last batch has
// not completed is never reset and never waited for on the CPU: a batch can sit behind a queue Wait that only the
// application's later work satisfies. Another list is made instead.
HRESULT record_batch(DeviceContext* c, EngineQueue* target, size_t* index, PendingRelease** init_pins) noexcept {
    const auto target_type = target->type;
    if (init_pins) *init_pins = nullptr;
    HRESULT hr = S_OK;
    if (!c->init_fence) {
        hr = c->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence),
                                    reinterpret_cast<void**>(&c->init_fence));
        if (FAILED(hr)) return hr;
    }
    // The shared fence orders readers. A signal on a different queue cannot retire this allocator.
    if (c->init_fence->GetCompletedValue() == kFenceRemoved) return DXGI_ERROR_DEVICE_REMOVED;
    const uint64_t completed = observed_value(target);
    if (completed == kFenceRemoved) return DXGI_ERROR_DEVICE_REMOVED;
    size_t i = 0;
    for (; i < c->init_lists.size(); ++i) {
        const auto& pair = c->init_lists[i];
        if (pair.type != target_type) continue;
        if (!pair.owner_id || (pair.owner_id == target->id && pair.value <= completed)) break;
    }
    if (i < c->init_lists.size()) {
        DeviceContext::InitList& idle = c->init_lists[i];
        hr = idle.allocator->Reset();
        if (SUCCEEDED(hr)) hr = idle.list->Reset(idle.allocator, nullptr);
        if (FAILED(hr)) return hr;
    } else {
        DeviceContext::InitList made{};
        made.type = target_type;
        hr = c->device->CreateCommandAllocator(target_type, __uuidof(ID3D12CommandAllocator),
                                               reinterpret_cast<void**>(&made.allocator));
        if (SUCCEEDED(hr))
            hr = c->device->CreateCommandList(0, target_type, made.allocator, nullptr,
                                              __uuidof(ID3D12GraphicsCommandList),
                                              reinterpret_cast<void**>(&made.list));
        if (SUCCEEDED(hr)) {
            try {
                c->init_lists.push_back(made);
            } catch (...) {
                hr = E_OUTOFMEMORY;
            }
        }
        if (FAILED(hr)) {
            if (made.list) made.list->Release();
            if (made.allocator) made.allocator->Release();
            return hr;
        }
    }
    ID3D12GraphicsCommandList* list = c->init_lists[i].list;
    const bool is_direct = target_type == D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12Resource* zero_src = slab_pool_zero_buffer(c);
    bool any_zeroed = false;

    // Pass 1: zero-clear any dirty recycled slab suballocations using CopyBufferRegion from the device's zero buffer.
    // On non-DIRECT queues (when no DIRECT queue exists on the device), process only zero-only resources so RT/DS
    // discards wait until a DIRECT queue exists.
    for (ResourceRecord* r = c->init_head; r; r = r->init_next) {
        if (!is_direct && r->init_needs_discard) continue;
        if (r->slab_needs_zero && r->slab_clear_buf && zero_src && r->alloc_size) {
            list->CopyBufferRegion(r->slab_clear_buf, r->offset, zero_src, 0, r->alloc_size);
            any_zeroed = true;
        }
    }
    if (any_zeroed && target_type != D3D12_COMMAND_LIST_TYPE_COPY) {
        D3D12_RESOURCE_BARRIER alias{};
        alias.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
        alias.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        alias.Aliasing.pResourceBefore = nullptr;
        alias.Aliasing.pResourceAfter = nullptr;
        list->ResourceBarrier(1, &alias);
    }

    // Pass 2: committed RT/DS discards + initial layout transitions (DIRECT only) and unlink all processed records.
    ResourceRecord* r = c->init_head;
    while (r) {
        ResourceRecord* next = r->init_next;
        if (!is_direct && r->init_needs_discard) {
            r = next;
            continue;
        }
        if (r->init_needs_discard) {
            auto* engine_res = static_cast<ID3D12Resource*>(r->h.engine);
            list->DiscardResource(engine_res, nullptr);
            // vkd3d-proton DiscardResource transitions non-GENERAL RT/DS images from UNDEFINED to the attachment
            // layout (COLOR_ATTACHMENT_OPTIMAL or the depth-stencil layout). Transition to the resource's actual
            // D3D12 initial state when it differs, so non-unified-layout GPUs start in the layout the engine expects.
            if (r->init_has_target_state && !(r->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) &&
                !r->linear_row_pitch && r->desc.Layout != D3D12_TEXTURE_LAYOUT_ROW_MAJOR) {
                D3D12_RESOURCE_STATES discard_state = D3D12_RESOURCE_STATE_COMMON;
                bool has_discard_state = false;
                if (r->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) {
                    discard_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    has_discard_state = true;
                } else if (r->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) {
                    discard_state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
                    has_discard_state = true;
                }
                if (has_discard_state && r->init_target_state != discard_state) {
                    D3D12_RESOURCE_BARRIER barrier{};
                    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
                    barrier.Transition.pResource = engine_res;
                    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    barrier.Transition.StateBefore = discard_state;
                    barrier.Transition.StateAfter = r->init_target_state;
                    list->ResourceBarrier(1, &barrier);
                }
            }
        }
        if (r->slab_alloc && init_pins) {
            Slab* pin_slab = nullptr;
            if (PendingRelease* pin_node = slab_take_init_gpu_pin(r->slab_alloc, &pin_slab)) {
                pin_node->next = *init_pins;
                *init_pins = pin_node;
            }
        }
        unlink(c, r, kInitRecorded);
        r = next;
    }
    *index = i;
    return list->Close();
}
} // namespace

void queue_initialization(DeviceContext* c, ResourceRecord* r, D3D12DDI_BARRIER_LAYOUT initial_layout,
                          bool needs_discard, bool needs_zero) noexcept {
    D3D12_RESOURCE_STATES target = D3D12_RESOURCE_STATE_COMMON;
    const bool has_target = needs_discard && initial_layout_to_resource_state(initial_layout, &target);
    AcquireSRWLockExclusive(&c->init_lock);
    r->init_needs_discard = needs_discard;
    r->slab_needs_zero = needs_zero;
    r->init_target_state = target;
    r->init_has_target_state = has_target;
    r->init_state = kInitQueued;
    r->init_prev = nullptr;
    r->init_next = c->init_head;
    if (c->init_head) c->init_head->init_prev = r;
    c->init_head = r;
    if (SUCCEEDED(c->init_failure.load(std::memory_order_relaxed)))
        c->init_pending.store(true, std::memory_order_release);
    ReleaseSRWLockExclusive(&c->init_lock);
}

bool cancel_initialization(DeviceContext* c, ResourceRecord* r) noexcept {
    SlabSuballoc* unpin_sa = nullptr;
    AcquireSRWLockExclusive(&c->init_lock);
    if (r->init_state == kInitQueued) {
        unpin_sa = r->slab_alloc;
        unlink(c, r, kInitNone);
        if (!c->init_head) c->init_pending.store(false, std::memory_order_release);
    }
    const bool recorded = r->init_state == kInitRecorded;
    ReleaseSRWLockExclusive(&c->init_lock);
    if (unpin_sa) slab_suballoc_unpin_init(unpin_sa);
    return recorded;
}

HRESULT flush_initializations(DeviceContext* c, EngineQueue* q, uint64_t* value,
                              bool allow_borrow_direct, bool* needs_exclusive) noexcept {
    if (needs_exclusive) *needs_exclusive = false;
    if (!c->init_pending.load(std::memory_order_acquire)) {
        *value = c->init_value.load(std::memory_order_acquire);
        return c->init_failure.load(std::memory_order_acquire);
    }
    HRESULT failed = S_OK;
    PendingRelease* batch_pins = nullptr;
    PendingRelease* failed_pins = nullptr;
    bool batch_submitted = false;
    AcquireSRWLockExclusive(&c->init_lock);
    HRESULT current_failure = c->init_failure.load(std::memory_order_relaxed);
    uint64_t current_value = c->init_value.load(std::memory_order_relaxed);
    if (c->init_head && SUCCEEDED(current_failure)) {
        EngineQueue* target = nullptr;
        if (q->type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            target = q;
            AcquireSRWLockExclusive(&target->submit_lock);
        } else {
            // Check for a live non-closing DIRECT queue to borrow. When allow_borrow_direct is false,
            // only defer to Exclusive if a DIRECT queue actually exists to borrow (avoids Shared->Exclusive
            // thrashing on compute/copy-only workloads with no DIRECT queue).
            AcquireSRWLockShared(&c->lock);
            for (uint32_t s = 0; s < kMaxEngineQueues && !target; ++s) {
                EngineQueue* e = ((c->queue_mask >> s) & 1) ? c->queues[s] : nullptr;
                if (e && e->type == D3D12_COMMAND_LIST_TYPE_DIRECT && !e->closing.load(std::memory_order_acquire))
                    target = e;
            }
            if (target && !allow_borrow_direct) {
                ReleaseSRWLockShared(&c->lock);
                ReleaseSRWLockExclusive(&c->init_lock);
                *value = current_value;
                if (needs_exclusive) *needs_exclusive = true;
                return E_PENDING;
            }
            if (target) AcquireSRWLockExclusive(&target->submit_lock);
            ReleaseSRWLockShared(&c->lock);
            // If no DIRECT queue exists on this device, a COMPUTE or COPY queue can still execute zero-only
            // CopyBufferRegion clears for dirty recycled slab suballocations.
            if (!target) {
                bool any_zero_only = false;
                for (ResourceRecord* r = c->init_head; r; r = r->init_next) {
                    if (r->slab_needs_zero && !r->init_needs_discard) {
                        any_zero_only = true;
                        break;
                    }
                }
                if (any_zero_only) {
                    target = q;
                    AcquireSRWLockExclusive(&target->submit_lock);
                }
            }
        }
        if (target) {
            size_t index = 0;
            uint64_t retirement = 0;
            HRESULT hr = record_batch(c, target, &index, &batch_pins);
            if (SUCCEEDED(hr)) {
                ID3D12CommandList* list = c->init_lists[index].list;
                batch_submitted = true;
                hr = submit_locked(target, 1, &list, &retirement);
            }
            if (SUCCEEDED(hr)) hr = target->queue->Signal(c->init_fence, current_value + 1);
            if (SUCCEEDED(hr)) {
                ++current_value;
                c->init_lists[index].owner_id = target->id;
                c->init_lists[index].value = retirement;
                c->init_value.store(current_value, std::memory_order_release);
                target->init_waited = current_value;
            } else {
                // The resources stay uninitialized, and no further batch is made.
                current_failure = hr;
                c->init_failure.store(hr, std::memory_order_release);
                failed = hr;
                while (ResourceRecord* r = c->init_head) {
                    if (r->slab_alloc) {
                        Slab* pin_slab = nullptr;
                        if (PendingRelease* pin_node = slab_take_init_gpu_pin(r->slab_alloc, &pin_slab)) {
                            pin_node->next = failed_pins;
                            failed_pins = pin_node;
                        }
                    }
                    unlink(c, r, kInitNone);
                }
            }
            ReleaseSRWLockExclusive(&target->submit_lock);
        }
    }
    *value = current_value;
    const HRESULT result = current_failure;
    c->init_pending.store(c->init_head != nullptr && SUCCEEDED(current_failure), std::memory_order_release);
    ReleaseSRWLockExclusive(&c->init_lock);
    // Release slab GPU-init pins outside init_lock and submit_lock (c->release takes c->lock; unsubmitted drops
    // may call evict_slab outside every engine-ddi lock).
    while (batch_pins) {
        PendingRelease* pin = batch_pins;
        batch_pins = pin->next;
        pin->next = nullptr;
        auto* slab = static_cast<Slab*>(pin->payload.on_retired_ctx);
        slab_release_init_gpu_pin(c, slab, pin, batch_submitted);
    }
    while (failed_pins) {
        PendingRelease* pin = failed_pins;
        failed_pins = pin->next;
        pin->next = nullptr;
        auto* slab = static_cast<Slab*>(pin->payload.on_retired_ctx);
        slab_release_init_gpu_pin(c, slab, pin, false);
    }
    if (FAILED(failed)) {                               // hooks are never called under a lock of engine-ddi
        log_line("initialization of committed render targets failed (hr %08lx): later ones are not initialized",
                 static_cast<unsigned long>(failed));
    }
    return result;
}

void release_initialization(DeviceContext* c) noexcept {
    for (DeviceContext::InitList& l : c->init_lists) {
        l.list->Release();
        l.allocator->Release();
    }
    c->init_lists.clear();
    if (c->init_fence) c->init_fence->Release();
    c->init_fence = nullptr;
}

#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
uint32_t harness_pending_initializations(DeviceContext* c) noexcept {
    uint32_t n = 0;
    AcquireSRWLockShared(&c->init_lock);
    for (ResourceRecord* r = c->init_head; r; r = r->init_next) ++n;
    ReleaseSRWLockShared(&c->init_lock);
    return n;
}
#endif

HRESULT create_engine_queue(DeviceContext* c, const BC250_VKD3D_COMMAND_QUEUE_DESC* desc, void* cookie,
                            EngineQueue** out) noexcept {
    if (!out) return E_INVALIDARG;
    *out = nullptr;
    if (!c || !desc || desc->Size != sizeof(BC250_VKD3D_COMMAND_QUEUE_DESC) || !valid_queue_type(desc->Type) ||
        desc->NodeMask > 1)
        return E_INVALIDARG;
    c->process_retired();

    auto* q = make_new<EngineQueue>();
    if (!q) return E_OUTOFMEMORY;
    // Reserve a slot first, so that a device at kMaxEngineQueues creates nothing in the engine.
    // Snapshot the device's submission timeline hooks under c->lock in the same critical section so
    // set_submission_timeline_hooks() (which rejects calls while any slot is reserved) cannot race.
    uint32_t slot = kMaxEngineQueues;
    VkDevice timeline_vk_device = VK_NULL_HANDLE;
    PFN_vkGetSemaphoreCounterValue timeline_get_value = nullptr;
    PFN_vkWaitSemaphores timeline_wait = nullptr;
    AcquireSRWLockExclusive(&c->lock);
    for (uint32_t s = 0; s < kMaxEngineQueues; ++s) {
        if (!((c->queue_mask >> s) & 1) && !c->queues[s]) {
            slot = s;
            c->queues[s] = q;                           // reserved: not in queue_mask until the queue exists
            timeline_vk_device = c->timeline_vk_device;
            timeline_get_value = c->timeline_get_value;
            timeline_wait = c->timeline_wait;
            break;
        }
    }
    ReleaseSRWLockExclusive(&c->lock);
    if (slot == kMaxEngineQueues) {
        delete q;
        return E_OUTOFMEMORY;
    }
    auto unreserve = [&]() noexcept {
        AcquireSRWLockExclusive(&c->lock);
        c->queues[slot] = nullptr;
        ReleaseSRWLockExclusive(&c->lock);
        delete q;
    };

    q->id = c->next_id.fetch_add(1);
    if (!q->id) {
        unreserve();
        return E_UNEXPECTED;
    }
    ID3D12CommandQueue* queue = nullptr;
    HRESULT hr = c->funcs.CreateCommandQueue(c->device, desc, cookie, __uuidof(ID3D12CommandQueue),
                                             reinterpret_cast<void**>(&queue));
    if (FAILED(hr)) {
        unreserve();
        return hr;
    }
    ID3D12Fence* fence = nullptr;
    VkSemaphore vk_timeline = VK_NULL_HANDLE;
    UINT64 initial_value = 0;
    const bool try_timeline = c->funcs.AbiVersion >= ((1u << 16) | 16u) && c->funcs.GetQueueSubmissionTimeline &&
                              c->funcs.QueryQueueSubmissionState && timeline_vk_device != VK_NULL_HANDLE &&
                              timeline_get_value && timeline_wait;
    if (try_timeline) {
        if (FAILED(c->funcs.GetQueueSubmissionTimeline(queue, &vk_timeline, &initial_value)) ||
            vk_timeline == VK_NULL_HANDLE) {
            vk_timeline = VK_NULL_HANDLE;
            initial_value = 0;
        } else if (initial_value > kMaxTimelineValue) {
            queue->Release();
            unreserve();
            return E_UNEXPECTED;
        }
    }
    if (vk_timeline == VK_NULL_HANDLE) {
        hr = c->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&fence));
        if (FAILED(hr)) {
            queue->Release();
            unreserve();
            return hr;
        }
    }
    q->context = c;
    q->queue = queue;
    q->fence = fence;
    q->vk_timeline = vk_timeline;
    q->slot = slot;
    q->type = static_cast<D3D12_COMMAND_LIST_TYPE>(desc->Type);
    q->state.store(initial_value << 1);
    q->last_done.store(0);
    InitializeSRWLock(&q->submit_lock);
    q->init_waited = 0;
    q->closing.store(false, std::memory_order_relaxed);
    AcquireSRWLockExclusive(&c->lock);
    c->queue_mask |= uint64_t{1} << slot;
    ReleaseSRWLockExclusive(&c->lock);
    *out = q;
    return S_OK;
}

QueueClose destroy_engine_queue(EngineQueue* q) noexcept {
    if (!q) return QueueClose::Retired;
    DeviceContext* c = q->context;
    // No initialization batch may borrow the queue from here on, and one that has borrowed it has finished once
    // its submit_lock is free (flush_initializations).
    AcquireSRWLockExclusive(&c->lock);
    q->closing.store(true, std::memory_order_release);
    ReleaseSRWLockExclusive(&c->lock);
    AcquireSRWLockExclusive(&q->submit_lock);
    ReleaseSRWLockExclusive(&q->submit_lock);
    // The final Release waits for the queue's last submission, the retirement signal included (engine V7).
    q->queue->Release();
    AcquireSRWLockExclusive(&c->lock);
    q->queue = nullptr;
    const uint64_t state = q->state.load();
    const uint64_t done = observed_value(q);
    // Clean: the device is not removed, no submission lacks its signal, and the fence reached the last signal.
    const bool clean = done != kFenceRemoved && !(state & 1) && done >= (state >> 1);
    if (!(state & 1u)) c->releases.resolve_unsettled(q->slot, state >> 1);
    c->releases.queue_destroyed(q->slot, done);
    if (!clean) c->retirement_lost = true;
    c->queue_mask &= ~(uint64_t{1} << q->slot);
    c->queues[q->slot] = nullptr;
    ReleaseSRWLockExclusive(&c->lock);
    // Drop the context lock before taking init_lock. A replacement can already own this slot.
    if (clean) {
        AcquireSRWLockExclusive(&c->init_lock);
        for (auto& pair : c->init_lists) {
            if (pair.owner_id == q->id && pair.value <= done) {
                pair.owner_id = 0;
                pair.value = 0;
            }
        }
        ReleaseSRWLockExclusive(&c->init_lock);
    } else
        log_line("queue %llu destroyed without proven retirement (fence %llu, signalled %llu, unsignalled work %d): "
                 "later releases stay pending",
                 static_cast<unsigned long long>(q->id), static_cast<unsigned long long>(done),
                 static_cast<unsigned long long>(state >> 1), static_cast<int>(state & 1));
    destroy_queue_history(q, clean);
    if (q->fence) q->fence->Release();
    delete q;
    c->process_retired();
    return clean ? QueueClose::Retired : QueueClose::NotRetired;
}

HRESULT execute_command_lists_mode(EngineQueue* q, UINT count, const D3D12DDI_HCOMMANDLIST* lists,
                                   bool allow_borrow_direct, bool* needs_exclusive) noexcept {
    if (needs_exclusive) *needs_exclusive = false;
    if (!q || (count && !lists)) return E_INVALIDARG;
    DeviceContext* c = q->context;
    InlineArray<ID3D12CommandList*, 64> engine;
    if (!engine.reserve(count)) {
        c->report(E_OUTOFMEMORY);
        return E_OUTOFMEMORY;
    }
    bool any_markers = false;
    for (UINT i = 0; i < count; ++i) {
        auto* l = record_of<CommandListRecord>(lists[i].pDrvPrivate, Tag::CommandList, c);
        if (!l) {
            log_line("ExecuteCommandLists: list %u is not a live command list of this device", i);
            c->report(E_INVALIDARG);
            return E_INVALIDARG;
        }
        const HRESULT closed = drain_list(l, Drain::Ecl); // its calls and its Close have replayed after this
        if (FAILED(closed)) {
            c->report(closed);
            return closed;
        }
        if (l->markers) any_markers = true;
        engine.data()[i] = l->list();
    }
    // Committed render targets created since the last call are initialized first; this queue then waits for them.
    uint64_t init = 0;
    bool defer_exclusive = false;
    HRESULT hr = flush_initializations(c, q, &init, allow_borrow_direct, &defer_exclusive);
    if (defer_exclusive) {
        if (needs_exclusive) *needs_exclusive = true;
        return E_PENDING;
    }
    if (FAILED(hr)) {
        c->report(hr);
        return hr;
    }
    // Wave 7A / Fast-Path 1G: reap up to 8 matured deferred releases once per non-empty submitted batch (after
    // defer_exclusive/E_PENDING and FAILED(hr), right before submit_lock).
    if (count) {
        if (Replay* rp = c->replay) {
            if (rp->deferred_count.load(std::memory_order_acquire) != 0) replay_reap_deferred(rp, 8u);
        }
    }
    const bool has_markers = any_markers && lists_have_markers(c, count, lists);
    AcquireSRWLockExclusive(&q->submit_lock);
    if (init > q->init_waited) {
        hr = q->queue->Wait(c->init_fence, init);
        if (SUCCEEDED(hr)) q->init_waited = init;
    }
    if (SUCCEEDED(hr))
        hr = has_markers ? submit_with_markers_locked(q, count, lists, engine.data())
                         : submit_locked(q, count, engine.data());
    ReleaseSRWLockExclusive(&q->submit_lock);
    if (FAILED(hr)) {
        c->report(hr);
        return hr;
    }
    c->retire_after_submit();
    return S_OK;
}

HRESULT execute_command_lists(EngineQueue* q, UINT count, const D3D12DDI_HCOMMANDLIST* lists) noexcept {
    return execute_command_lists_mode(q, count, lists, true, nullptr);
}

#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
ID3D12CommandQueue* harness_engine_queue(EngineQueue* q) noexcept { return q ? q->queue : nullptr; }
void harness_force_completed(EngineQueue* q, uint64_t value) noexcept { q->harness_completed.store(value); }
void harness_fail_next_signal(EngineQueue* q) noexcept { q->harness_fail_signal.store(true); }
#endif

} // namespace engine_ddi
