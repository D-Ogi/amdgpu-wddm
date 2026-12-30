// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// engine-ddi: device context, resolver, table filling with fail-safes and the release sequence.
#include "internal.h"
#include "markers.h"
#include "pso-async.h"
#include "replay.h"
#include "slab-pool.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <tuple>
#include <type_traits>
#include "../stdio-log.h"

namespace engine_ddi {

namespace {
// AMDGPU_WDDM_DDI_TRACE=2 is the shell's failures-only debugger mode (ddi-trace.h, same parse). The lab's game runs
// capture the debugger's log and not stderr (game-runtime.ps1), so without this copy the lines below (a release
// that cannot prove retirement, a release past its bound, a queue destroyed unretired, a fence anomaly) never reach
// any record of a game run. Bounded like the shell's failure notes; the sink line (stdio-log.h) is unchanged.
// BD-167: a lab build's switch, as in ddi-trace.h; a release engine behaves as with it unset.
bool debugger_lines() noexcept {
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    static const bool on = []() noexcept {
        char value[2]{};
        return GetEnvironmentVariableA("AMDGPU_WDDM_DDI_TRACE", value, sizeof(value)) == 1 && value[0] == '2';
    }();
    return on;
#else
    return false;
#endif
}
std::atomic<int> debugger_budget{1024};
// log_refusal writes its debugger line whatever the switches say, so that capture-share and any attached
// debugger record a declined object without a trace build. A refused create is survivable since BD-075, so an
// application may now probe by creating and tolerating the failure in a loop; each line costs a
// raised-and-swallowed exception and the DBWIN mutex, so the lines are bounded like log_line's.
std::atomic<int> refusal_budget{4096};
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
std::atomic<LogObserver> log_observer{nullptr};
std::atomic<void*> log_observer_user{nullptr};
#endif
} // namespace

bool log_line_active() noexcept { return amdgpu_wddm_log::enabled() || debugger_lines(); }

void log_line(const char* format, ...) noexcept {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    amdgpu_wddm_log::print("engine-ddi: %s\n", text);
    if (!debugger_lines() || debugger_budget.fetch_sub(1, std::memory_order_relaxed) <= 0) return;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    char line[600];
    std::snprintf(line, sizeof(line), "amdgpu_wddm_d3d12 engine-ddi: %s qpc=%lld thread=%lu\n", text,
                  static_cast<long long>(now.QuadPart), static_cast<unsigned long>(GetCurrentThreadId()));
    OutputDebugStringA(line);
}

void log_refusal(const char* format, ...) noexcept {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    amdgpu_wddm_log::print("engine-ddi: %s\n", text);
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
    if (const LogObserver observer = log_observer.load()) observer(text, log_observer_user.load());
#endif
    if (refusal_budget.fetch_sub(1, std::memory_order_relaxed) <= 0) return;
    char line[540];
    std::snprintf(line, sizeof(line), "amdgpu_wddm_d3d12 engine-ddi: %s\n", text);
    OutputDebugStringA(line);
}

// ---- Release sequence ------------------------------------------------------------------------------------------
void ReleaseQueue::add(PendingRelease* node) noexcept {
    node->next = head_;
    head_ = node;
    ++count_;
}

void ReleaseQueue::resolve_unsettled(uint32_t slot, uint64_t mark) noexcept {
    const uint64_t bit = uint64_t{1} << slot;
    for (PendingRelease* n = head_; n; n = n->next) {
        if ((n->mask & bit) && n->marks[slot] == kMarkUnsettled) n->marks[slot] = mark;
    }
}

void ReleaseQueue::queue_destroyed(uint32_t slot, uint64_t final_completed) noexcept {
    const uint64_t bit = uint64_t{1} << slot;
    for (PendingRelease* n = head_; n; n = n->next) {
        if (!(n->mask & bit)) continue;
        if (final_completed == kFenceRemoved || final_completed < n->marks[slot]) n->stuck = true;
        n->mask &= ~bit;
        n->marks[slot] = 0;
    }
}

size_t ReleaseQueue::stuck() const noexcept {
    size_t count = 0;
    for (const PendingRelease* n = head_; n; n = n->next) count += n->stuck ? 1 : 0;
    return count;
}

uint64_t completed_value(EngineQueue* q) noexcept {
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
    if (const uint64_t forced = q->harness_completed.load()) return forced;
#endif
    if (q->vk_timeline != VK_NULL_HANDLE) {
        DeviceContext* c = q->context;
        if (!c || !c->timeline_vk_device || !c->timeline_get_value) return kFenceRemoved;
        uint64_t value = 0;
        const VkResult vr = c->timeline_get_value(c->timeline_vk_device, q->vk_timeline, &value);
        return vr == VK_SUCCESS ? value : kFenceRemoved;
    }
    return q->fence ? q->fence->GetCompletedValue() : kFenceRemoved;
}

// completed_value() with the two invariants every release decision rests on checked on the way (fence-lifetime
// review): a retirement fence never goes back, and it never passes what its queue signalled. submit_locked sets bit 0
// of state before the Signal of value v+1 is issued, so a state word read after the fence covers any value the fence
// can hold: (state >> 1) + (state & 1). On ABI 1.16 fused submission timelines, a multi-chunk inline submit while bit 0
// is set or a teardown waiter flush during q->queue->Release() (!q->queue) can legitimately advance the timeline beyond
// (state >> 1) + 1. A violation is logged (and reaches the debugger in trace mode 2), never acted on.
uint64_t observed_value(EngineQueue* q) noexcept {
    const uint64_t done = completed_value(q);
    if (done == kFenceRemoved) return done;
    const uint64_t state = q->state.load();
    const uint64_t signalled = (state >> 1) + (state & 1);
    uint64_t seen = q->last_done.load(std::memory_order_relaxed);
    if (done < seen)
        log_line("invariant: retirement fence of queue %llu went back from %llu to %llu",
                 static_cast<unsigned long long>(q->id), static_cast<unsigned long long>(seen),
                 static_cast<unsigned long long>(done));
    while (done > seen && !q->last_done.compare_exchange_weak(seen, done, std::memory_order_relaxed)) {
    }
    const bool allow_timeline_ahead =
        q->vk_timeline != VK_NULL_HANDLE && ((state & 1) || q->closing.load(std::memory_order_acquire));
    if (done > signalled && !allow_timeline_ahead)
        log_line("invariant: retirement fence of queue %llu reads %llu beyond its last signal %llu (state %llx)",
                 static_cast<unsigned long long>(q->id), static_cast<unsigned long long>(done),
                 static_cast<unsigned long long>(signalled), static_cast<unsigned long long>(state));
    return done;
}

HRESULT run_release(const ShellHooks& hooks, const ReleasePayload& payload, bool deferred) noexcept {
    for (IUnknown* object : payload.objects)
        if (object) object->Release();
    HRESULT hr = S_OK;
    if (payload.has_memory) {
        // Exactly once, never retried: the shell keeps its record on failure.
        hr = hooks.free_memory ? hooks.free_memory(hooks.shell, &payload.memory) : E_UNEXPECTED;
        // A deferred linear owner cannot be returned through a DDI that has already ended. The importer
        // retains its record on this specific outcome (kOwnerExpired); it is not device loss (BD-221).
        const bool expired = deferred && payload.in_ddi && hr == HRESULT_FROM_WIN32(ERROR_INVALID_OWNER);
        if (FAILED(hr) && !expired && hooks.report_device_error) hooks.report_device_error(hooks.shell, hr);
    }
    if (payload.on_retired) payload.on_retired(payload.on_retired_ctx);
    return hr;
}

void DeviceContext::notify(const ReleasePayload& payload, bool deferred, HRESULT free_result) const noexcept {
    if (!observer) return;
    ReleaseEvent event{payload.id, GetCurrentThreadId(), payload.has_memory, deferred, free_result};
    observer(observer_user, &event);
}

// The snapshot. It covers every ExecuteCommandLists call that returned before this call began (the application
// orders a destroy after the submissions that use the memory): each such call either stored its signal value in
// the queue's state word, or left bit 0 set because its signal failed, in which case only the queue's next
// successful signal covers it. Queues are added and removed only under the lock held here, and a removed queue's
// marks are resolved under the same lock (destroy_engine_queue), so no queue is missed or counted twice. Engine
// calls (GetCompletedValue) happen under the lock; hooks never do.
// The caller holds lock. It writes mask, marks and stuck, and leaves the node's phase alone.
uint32_t DeviceContext::snapshot_marks(PendingRelease* node) noexcept {
    node->mask = 0;
    for (uint64_t& mark : node->marks) mark = 0;
    node->stuck = retirement_lost;
    uint32_t marked = 0;
    for (uint32_t s = 0; s < kMaxEngineQueues; ++s) {
        if (!((queue_mask >> s) & 1)) continue;
        EngineQueue* q = queues[s];
        const uint64_t state = q->state.load();
        const bool unsettled_timeline = q->vk_timeline != VK_NULL_HANDLE && (state & 1u) != 0;
        const uint64_t mark = unsettled_timeline ? kMarkUnsettled : ((state >> 1) + (state & 1));
        if (!mark) continue;                                // nothing was ever submitted
        const uint64_t done = observed_value(q);
        if (done == kFenceRemoved) {
            node->stuck = true;                             // a removed device proves nothing
            continue;
        }
        if (!unsettled_timeline && done >= mark) continue;
        node->marks[s] = mark;
        node->mask |= uint64_t{1} << s;
        ++marked;
    }
    return marked;
}

namespace {
bool power_of_two(uint64_t n) noexcept { return n && !(n & (n - 1)); }
uint64_t now_qpc() noexcept {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<uint64_t>(now.QuadPart);
}

// The release of borrowed memory (ReleasePayload::borrowed, an allocation that the runtime opened). The runtime
// destroys that allocation as soon as the destroy DDI returns, and the application may then free the memory under it
// (OpenExistingHeapFromAddress: VirtualFree, which fails while a kernel allocation over the range exists). So a reader
// of a recording must see what each such release did: it ran inside its destroy, it left its destroy with its work
// pending or unproven, or a later call ran it; with the shell's status (HLK batch 22, d3cc07b7 #3). One line for each
// of these, in both flavours. The lines of releases inside their destroy with status 0 are the common case and have
// a budget of their own, so that an application that opens and closes shared memory in every frame does not fill
// the file with them. The other outcomes are rare and each one is a finding, so their budget is larger. A budget is
// spent only while a line has somewhere to go, so a recording that starts late still gets its lines.
enum class BorrowedOutcome { InDestroy, LeftPending, LeftUnproven, Later };
constexpr int kBorrowedRoutineLines = 256;
constexpr int kBorrowedOtherLines = 4096;
std::atomic<int> borrowed_routine_budget{kBorrowedRoutineLines};
std::atomic<int> borrowed_other_budget{kBorrowedOtherLines};

uint64_t elapsed_us(uint64_t from_qpc, uint64_t to_qpc) noexcept {
    static const uint64_t frequency = []() noexcept {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return static_cast<uint64_t>(f.QuadPart);
    }();
    if (!frequency || to_qpc < from_qpc) return 0;
    const uint64_t ticks = to_qpc - from_qpc;
    return ticks / frequency * 1000000 + ticks % frequency * 1000000 / frequency;
}

void borrowed_release_line(uint64_t id, const ImportedMemory& memory, BorrowedOutcome outcome, uint64_t destroy_qpc,
                           HRESULT hr) noexcept {
    if (!log_line_active()) return;
    const bool routine = outcome == BorrowedOutcome::InDestroy && hr == S_OK;
    std::atomic<int>& budget = routine ? borrowed_routine_budget : borrowed_other_budget;
    if (budget.load(std::memory_order_relaxed) < 0) return;
    const int left = budget.fetch_sub(1, std::memory_order_relaxed);
    if (left <= 0) {
        if (left == 0)
            log_line(routine ? "borrowed releases: %d lines of releases inside their destroy with status 0 are "
                               "written; later ones are not"
                             : "borrowed releases: %d lines of the other outcomes are written; later ones are not",
                     routine ? kBorrowedRoutineLines : kBorrowedOtherLines);
        return;
    }
    const unsigned long long us = elapsed_us(destroy_qpc, now_qpc());
    SYSTEMTIME t{};
    GetSystemTime(&t);
    char utc[16];
    std::snprintf(utc, sizeof(utc), "%02u:%02u:%02u.%03u", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    const auto rid = static_cast<unsigned long long>(id);
    const auto va = static_cast<unsigned long long>(memory.gpu_va);
    const auto bytes = static_cast<unsigned long long>(memory.byte_size);
    const auto status = static_cast<unsigned long>(hr);
    switch (outcome) {
    case BorrowedOutcome::InDestroy:
        log_line("borrowed release %llu: va 0x%llx, %llu bytes, released inside its destroy in %llu us, status %08lx, "
                 "utc %s", rid, va, bytes, us, status, utc);
        break;
    case BorrowedOutcome::LeftPending:
        log_line("borrowed release %llu: va 0x%llx, %llu bytes, left its destroy after %llu us with its work pending; "
                 "the import stays until a later call releases it, utc %s", rid, va, bytes, us, utc);
        break;
    case BorrowedOutcome::LeftUnproven:
        log_line("borrowed release %llu: va 0x%llx, %llu bytes, left its destroy after %llu us with its retirement "
                 "unproven (removed device or lost queue); the import stays for the life of the device, utc %s",
                 rid, va, bytes, us, utc);
        break;
    case BorrowedOutcome::Later:
        log_line("borrowed release %llu: va 0x%llx, %llu bytes, released at a later call %llu us after its destroy, "
                 "status %08lx, utc %s", rid, va, bytes, us, status, utc);
        break;
    }
}
} // namespace

void DeviceContext::release(PendingRelease* node) noexcept {
    node->next = nullptr;
    bool recorded = false;
    bool late = false;
    const ULONGLONG began = GetTickCount64();
    // For the line of a borrowed release only, at this destroy and at a later call (borrowed_release_line).
    const bool borrowed = node->payload.borrowed;
    const uint64_t borrowed_qpc = borrowed ? now_qpc() : 0;
    node->destroy_qpc = borrowed_qpc;
    const ImportedMemory borrowed_memory = node->payload.memory;
    // The two-phase gate (set_release_policy) takes the destroy's snapshot as phase 1 and records the node
    // even with no mark, so that the second phase covers a submission that races this destroy. The memory
    // of a linear primary keeps its single bounded phase inside this DDI.
    const bool two_phase =
        release_two_phase && (node->payload.has_memory || node->payload.two_phase_retire) && !node->payload.in_ddi;
    // Pin the fences (or device-lifetime ABI 1.16 timeline semaphores) while the context lock is released.
    // Queue destruction or slot reuse must not turn an observation of a new queue into proof that the original work retired.
    struct WaitFences {
        ID3D12Fence* fences[kMaxEngineQueues]{};
        VkSemaphore timelines[kMaxEngineQueues]{};
        uint64_t ids[kMaxEngineQueues]{}, states[kMaxEngineQueues]{}, done[kMaxEngineQueues]{};
        ~WaitFences() { for (auto* fence : fences) if (fence) fence->Release(); }
    } wait;
    bool unsignalled = false;
    AcquireSRWLockExclusive(&lock);
    const uint32_t marked = snapshot_marks(node);
    const uint64_t id = node->payload.id;
    if (node->payload.in_ddi && node->payload.has_memory && !node->stuck && node->mask) {
        for (uint32_t s = 0; s < kMaxEngineQueues; ++s) {
            if (!(node->mask & (uint64_t{1} << s))) continue;
            auto* q = queues[s];
            if (q->vk_timeline != VK_NULL_HANDLE) {
                wait.timelines[s] = q->vk_timeline;
            } else {
                wait.fences[s] = q->fence;
                if (wait.fences[s]) wait.fences[s]->AddRef();
            }
            wait.ids[s] = q->id;
            wait.states[s] = q->state.load();
            wait.done[s] = observed_value(q);
            // A later poll must not clear a failed observation while we pin the fence.
            if (wait.done[s] == kFenceRemoved) node->stuck = true;
            // Every successful submit already signals our private fence (or fused submission timeline). An uncovered mark
            // means an in-flight or failed engine Signal/submit, not a future application Signal. Do not spend
            // the whole DDI bound waiting for a signal that may never be issued successfully.
            unsignalled |= (wait.states[s] & 1) &&
                           (node->marks[s] == kMarkUnsettled || (wait.states[s] >> 1) < node->marks[s]);
        }
        // Freeze the destroy's targets. Resnapshotting here chases unrelated new submissions and
        // can exhaust the bound even though all work preceding this destroy has finished.
        // Re-read each queue's state inside the loop so a transient submit window (bit 0 set while
        // another thread is issuing its private Signal) clears without bailing on iteration 0,
        // while a permanently failed Signal still returns promptly under unsignalled_bound_ms.
        const uint32_t unsignalled_bound_ms = in_ddi_bound_ms < 50 ? in_ddi_bound_ms : 50;
        while (!node->stuck && node->mask) {
            const ULONGLONG elapsed = GetTickCount64() - began;
            if (elapsed >= (unsignalled ? unsignalled_bound_ms : in_ddi_bound_ms)) break;
            ReleaseSRWLockExclusive(&lock);
            Sleep(1);
            AcquireSRWLockExclusive(&lock);
            unsignalled = false;
            for (uint32_t s = 0; s < kMaxEngineQueues; ++s) {
                const uint64_t bit = uint64_t{1} << s;
                if (!(node->mask & bit)) continue;
                if ((queue_mask & bit) && queues[s]->id == wait.ids[s]) {
                    wait.states[s] = queues[s]->state.load();
                    if (node->marks[s] == kMarkUnsettled && !(wait.states[s] & 1u))
                        node->marks[s] = wait.states[s] >> 1;
                }
                uint64_t done = kFenceRemoved;
                if (wait.timelines[s] != VK_NULL_HANDLE) {
                    if (timeline_vk_device && timeline_get_value) {
                        uint64_t val = 0;
                        if (timeline_get_value(timeline_vk_device, wait.timelines[s], &val) == VK_SUCCESS) done = val;
                    }
                } else if (wait.fences[s]) {
                    done = wait.fences[s]->GetCompletedValue();
                }
                wait.done[s] = done;
                if (done == kFenceRemoved) {
                    node->stuck = true;
                    continue;
                }
                if (node->marks[s] != kMarkUnsettled && done >= node->marks[s]) {
                    node->mask &= ~bit;
                    continue;
                }
                unsignalled |= (wait.states[s] & 1) &&
                               (node->marks[s] == kMarkUnsettled || (wait.states[s] >> 1) < node->marks[s]);
            }
        }
        late = node->mask != 0;
        // A surviving pending node is indexed by queue slot. If its original queue disappeared,
        // retain the allocation as unproven instead of transferring its mark to the replacement.
        for (uint32_t s = 0; s < kMaxEngineQueues; ++s)
            if ((node->mask & (uint64_t{1} << s)) &&
                (!(queue_mask & (uint64_t{1} << s)) || queues[s]->id != wait.ids[s])) node->stuck = true;
    }
    const bool stuck = node->stuck;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    if (late)
        for (uint32_t s = 0; s < kMaxEngineQueues; ++s)
            if (node->mask & (uint64_t{1} << s))
                log_line("release %llu pending: slot %u queue %llu mark %llu observed %llu state %llx unsignalled %u",
                         static_cast<unsigned long long>(id), s, static_cast<unsigned long long>(wait.ids[s]),
                         static_cast<unsigned long long>(node->marks[s]), static_cast<unsigned long long>(wait.done[s]),
                         static_cast<unsigned long long>(wait.states[s]), unsigned(unsignalled));
#endif
    uint32_t phase = 0;
    uint64_t destroy_qpc = 0;
    if (stuck || node->mask || (two_phase && !stuck)) {
        if (two_phase && !stuck) {
            node->phase = 1;
            node->queues[0] = marked;
            node->snapshot_qpc[0] = now_qpc();
        }
        phase = node->phase;
        destroy_qpc = node->snapshot_qpc[0];
        releases.add(node);                                 // from here on another thread may retire the node
        live.fetch_add(1);
        pending.fetch_add(1);
        recorded = true;
    }
    ReleaseSRWLockExclusive(&lock);
    if (stuck)
        log_line("release %llu: retirement cannot be proven (removed device or lost queue); memory stays owned",
                 static_cast<unsigned long long>(id));
    if (late) {
        log_line("release %llu: the work before this destroy is pending after %llu ms (bound %u, unsignalled %u); the memory's release "
                 "leaves its DDI and the memory stays owned",
                 static_cast<unsigned long long>(id), static_cast<unsigned long long>(GetTickCount64() - began),
                 in_ddi_bound_ms, unsigned(unsignalled));
        // BD-180: this bound schedules a later retirement check; it does not prove device loss or
        // invalidate the current API operation. The queued node retains the allocation until its
        // marks retire. ERROR_TIMEOUT is not an admitted runtime error callback code.
    }
    // A borrowed release is in_ddi, so it is recorded only when it is stuck or late (never by the two-phase gate).
    // The node may already be retired by another thread: only the copies above are read.
    if (recorded && borrowed)
        borrowed_release_line(id, borrowed_memory, stuck ? BorrowedOutcome::LeftUnproven : BorrowedOutcome::LeftPending,
                              borrowed_qpc, S_OK);
    if (recorded) {
        // Instrumentation item 5 of the trial 245 report: the release's identity and the first phase's
        // marks, at powers of two of the recorded count, so a game adds a line per doubling and no more.
        const uint64_t count = releases_recorded.fetch_add(1) + 1;
        if (power_of_two(count))
            log_line("release %llu recorded (%llu so far): phase %u, %u queues marked, destroy qpc %llu",
                     static_cast<unsigned long long>(id), static_cast<unsigned long long>(count), phase, marked,
                     static_cast<unsigned long long>(destroy_qpc));
        return;
    }
    const ReleasePayload payload = node->payload;
    delete node;
    HRESULT hr = run_release(hooks, payload);
    releases_run.fetch_add(1);
    if (borrowed) borrowed_release_line(id, borrowed_memory, BorrowedOutcome::InDestroy, borrowed_qpc, hr);
    notify(payload, false, hr);
}

void DeviceContext::process_retired() noexcept {
    if (!pending.load()) return;
    AcquireSRWLockExclusive(&lock);
    for (uint32_t s = 0; s < kMaxEngineQueues; ++s) {
        if (!((queue_mask >> s) & 1)) continue;
        const uint64_t state = queues[s]->state.load();
        if (!(state & 1u)) releases.resolve_unsettled(s, state >> 1);
    }
    PendingRelease* ready = releases.take_retired([this](uint32_t slot) {
        return ((queue_mask >> slot) & 1) ? observed_value(queues[slot]) : kFenceRemoved;
    });
    // Second phase: a node whose first-phase marks are reached records every queue's current mark once more
    // and goes back into the queue; only a node past its second phase runs now. A node the policy never
    // took (phase 0) is unchanged.
    PendingRelease* run = nullptr;
    // What the last held node would log, copied out: once the lock is released another thread may retire
    // and delete it.
    bool any_held = false;
    uint64_t held_id = 0, held_first_qpc = 0, held_second_qpc = 0;
    uint32_t held_marks = 0;
    while (PendingRelease* n = ready) {
        ready = n->next;
        if (n->phase == 1 && !n->stuck) {
            n->phase = 2;
            n->queues[1] = snapshot_marks(n);
            n->snapshot_qpc[1] = now_qpc();
            if (n->mask || n->stuck) {
                any_held = true;
                held_id = n->payload.id;
                held_marks = n->queues[1];
                held_first_qpc = n->snapshot_qpc[0];
                held_second_qpc = n->snapshot_qpc[1];
                releases.add(n);                            // still waiting: the second phase holds it
                continue;
            }
        }
        n->next = run;
        run = n;
    }
    ReleaseSRWLockExclusive(&lock);
    if (any_held) {
        const uint64_t count = releases_second.fetch_add(1) + 1;
        if (power_of_two(count))
            log_line("release %llu second phase (%llu so far): %u queues marked, phase 1 qpc %llu, phase 2 qpc %llu",
                     static_cast<unsigned long long>(held_id), static_cast<unsigned long long>(count), held_marks,
                     static_cast<unsigned long long>(held_first_qpc),
                     static_cast<unsigned long long>(held_second_qpc));
    }
    while (PendingRelease* n = run) {
        run = n->next;
        const ReleasePayload payload = n->payload;
        const uint32_t phase = n->phase;
        const uint32_t first = n->queues[0];
        const uint32_t second = n->queues[1];
        const uint64_t destroy_qpc = n->snapshot_qpc[0];
        const uint64_t borrowed_qpc = n->destroy_qpc;
        delete n;
        HRESULT hr = run_release(hooks, payload, true);
        if (payload.borrowed)
            borrowed_release_line(payload.id, payload.memory, BorrowedOutcome::Later, borrowed_qpc, hr);
        if (payload.in_ddi && hr == HRESULT_FROM_WIN32(ERROR_INVALID_OWNER)) {
            const uint64_t expired = releases_owner_expired.fetch_add(1) + 1;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
            if (expired == 1)
                log_line("release %llu: linear owner expired after its DDI; import record retained, no device error",
                         static_cast<unsigned long long>(payload.id));
#else
            (void)expired;
#endif
        }
        pending.fetch_sub(1);
        live.fetch_sub(1);
        const uint64_t count = releases_run.fetch_add(1) + 1;
        if (power_of_two(count))
            log_line("release %llu run (%llu so far): phase %u, marks %u/%u, destroy qpc %llu, release qpc %llu, "
                     "status %08lx",
                     static_cast<unsigned long long>(payload.id), static_cast<unsigned long long>(count), phase,
                     first, second, static_cast<unsigned long long>(destroy_qpc),
                     static_cast<unsigned long long>(now_qpc()), static_cast<unsigned long>(hr));
        notify(payload, true, hr);
    }
}

void DeviceContext::retire_after_submit_slow(uint32_t waiting) noexcept {
    if (retire_handoff && retire_defers(true, waiting, retire_backlog_bound, GetTickCount64(),
                                        retire_resource_tick.load(std::memory_order_relaxed), retire_age_bound_ms)) {
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
        retire_deferred.fetch_add(1);
#endif
        return;
    }
    process_retired();
}

void DeviceContext::retire_at_resource(bool reap_replay) noexcept {
    if (reap_replay && replay) replay_reap_deferred(replay);
    if (retire_handoff) {
        const uint64_t now = GetTickCount64();
        if (retire_resource_tick.load(std::memory_order_relaxed) != now)
            retire_resource_tick.store(now, std::memory_order_relaxed);
    }
    process_retired();
}

HRESULT set_retire_policy(DeviceContext* context, const RetirePolicy* policy) noexcept {
    if (!context || !policy || policy->size != sizeof(RetirePolicy) || policy->handoff > 1 ||
        (policy->handoff &&
         (!policy->backlog_bound || !policy->age_bound_ms || policy->age_bound_ms > 10000))) {
        log_refusal("set_retire_policy: refused (%s)", !context ? "no context" : !policy ? "no policy" :
                    policy->size != sizeof(RetirePolicy) ? "size" : policy->handoff > 1 ? "handoff" : "bounds");
        return E_INVALIDARG;
    }
    context->retire_handoff = policy->handoff != 0;
    context->retire_backlog_bound = policy->handoff ? policy->backlog_bound : 0;
    context->retire_age_bound_ms = policy->handoff ? policy->age_bound_ms : 0;
    log_line("retire policy: handoff %u, backlog bound %u, age bound %u ms", policy->handoff,
             context->retire_backlog_bound, context->retire_age_bound_ms);
    return S_OK;
}

// Asynchronous pipeline compilation (pso-async.h). enabled 1 only before the context is used on another thread,
// and only once: a second one would leave the first pool membership behind. enabled 0 ends the jobs and leaves the
// pool, which the context's destroy does anyway, so the shell may call either.
HRESULT set_pso_policy(DeviceContext* context, const PsoPolicy* policy) noexcept {
    if (!context || !policy || policy->size != sizeof(PsoPolicy) || policy->enabled > 1 ||
        policy->workers > kMaxPsoWorkers || (policy->enabled && (context->pso || !policy->run || !policy->drained))) {
        log_refusal("set_pso_policy: refused (%s)", !context ? "no context" : !policy ? "no policy" :
                    policy->size != sizeof(PsoPolicy) ? "size" : policy->enabled > 1 ? "enabled" :
                    policy->workers > kMaxPsoWorkers ? "workers" : context->pso ? "already on" : "hook");
        return E_INVALIDARG;
    }
    if (!policy->enabled) {
        pso_off(context);
        return S_OK;
    }
    return pso_on(context, policy);
}

HRESULT set_release_policy(DeviceContext* context, const ReleasePolicy* policy) noexcept {
    if (!context || !policy || policy->size != sizeof(ReleasePolicy) || policy->two_phase > 1) {
        log_refusal("set_release_policy: refused (%s)", !context ? "no context" : !policy ? "no policy" :
                    policy->size != sizeof(ReleasePolicy) ? "size" : "two_phase");
        return E_INVALIDARG;
    }
    context->release_two_phase = policy->two_phase != 0;
    log_line("release policy: two-phase retirement %u", policy->two_phase);
    return S_OK;
}

HRESULT set_device_identity(DeviceContext* context, const DeviceIdentity* identity) noexcept {
    bool any = false;
    if (identity && identity->size == sizeof(DeviceIdentity))
        for (const uint8_t byte : identity->device_uuid) any = any || byte != 0;
    if (!context || !identity || identity->size != sizeof(DeviceIdentity) || !any) {
        log_refusal("set_device_identity: refused (%s)", !context ? "no context" : !identity ? "no identity" :
                    identity->size != sizeof(DeviceIdentity) ? "size" : "no device UUID");
        return E_INVALIDARG;
    }
    context->identity.known = true;
    std::memcpy(context->identity.device_uuid, identity->device_uuid, sizeof(context->identity.device_uuid));
    std::memcpy(context->identity.driver_uuid, identity->driver_uuid, sizeof(context->identity.driver_uuid));
    return S_OK;
}

HRESULT set_raytracing_tier12_commands(DeviceContext* context, bool on) noexcept {
    if (!context) {
        log_refusal("set_raytracing_tier12_commands: refused (no context)");
        return E_INVALIDARG;
    }
    // The engine reports 1_2 only with VK_EXT_opacity_micromap and SER on its Vulkan device (vkd3d-proton device.c,
    // d3d12_device_determine_ray_tracing_tier). A failed query keeps the slots at tier 1.1.
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5{};
    const bool engine = on && SUCCEEDED(context->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5,
                                                                            sizeof(options5)));
    context->omm = engine && static_cast<UINT>(options5.RaytracingTier) >= rt12::kTier;
    log_line("raytracing tier 1.2 commands %s (engine tier %d): opacity micromaps %s", on ? "on" : "off",
             engine ? static_cast<int>(options5.RaytracingTier) : -1, context->omm ? "admitted" : "refused");
    return S_OK;
}

HRESULT set_overlay_format_hook(DeviceContext* context, OverlayFormatHook hook) noexcept {
    if (!context) {
        log_refusal("set_overlay_format_hook: refused (no context)");
        return E_INVALIDARG;
    }
    context->overlay_format = hook;
    log_line("overlay format hook %s", hook ? "set" : "cleared");
    return S_OK;
}

HRESULT set_residency_evict_hook(DeviceContext* context, ResidencyEvictHook hook, void* cookie) noexcept {
    if (!context) {
        log_refusal("set_residency_evict_hook: refused (no context)");
        return E_INVALIDARG;
    }
    context->residency_evict = hook;
    context->residency_evict_cookie = hook ? cookie : nullptr;
    log_line("residency evict hook %s", hook ? "set" : "cleared");
    return S_OK;
}

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
HRESULT set_null_draw_ceiling(DeviceContext* context, bool on) noexcept {
    if (!context) {
        log_refusal("set_null_draw_ceiling: refused (no context)");
        return E_INVALIDARG;
    }
    context->null_draw_ceiling = on;
    log_line("null draw ceiling %s (lab only)", on ? "on" : "off");
    return S_OK;
}
#endif

HRESULT set_shadow_primary(DeviceContext* context, bool on) noexcept {
    if (!context) {
        log_refusal("set_shadow_primary: refused (no context)");
        return E_INVALIDARG;
    }
    context->shadow_primary_enabled = on;
    log_line("shadow primary %s", on ? "on" : "off");
    return S_OK;
}

bool shadow_primary_default_lookup(const ShadowPrimaryDeviceRow* rows, size_t count,
                                   uint32_t vendor, uint32_t device) noexcept {
    if (!rows || !count || vendor > 0xFFFFu || device > 0xFFFFu) return false;
    for (size_t i = 0; i < count; ++i) {
        if (rows[i].vendor == vendor && rows[i].device == device) return true;
    }
    return false;
}

bool shadow_primary_default_for_device(uint32_t vendor, uint32_t device) noexcept {
    // Devices where shadow-primary backing has been measured on hardware for the 64-bit default:
    // - 1002:15BF (Phoenix): +2.3% at 2560x1600, +1.4% at 1280x720 windowed, byte-identical output (enabled).
    // - 1002:13FE (Cyan Skillfish / BC-250): no measurable frame-time change at 1920x1080 (kept off); others off.
    static constexpr ShadowPrimaryDeviceRow kDefaultDevices[] = {
        {0x1002u, 0x15BFu},
    };
    return shadow_primary_default_lookup(kDefaultDevices, std::size(kDefaultDevices), vendor, device);
}

HRESULT set_internal_allocation_capture_hook(DeviceContext* context, InternalAllocationCaptureHook hook,
                                             void* shell_ctx) noexcept {
    if (!context) {
        log_refusal("set_internal_allocation_capture_hook: refused (no context)");
        return E_INVALIDARG;
    }
    context->internal_alloc_capture = hook;
    context->internal_alloc_capture_ctx = hook ? shell_ctx : nullptr;
    log_line("internal allocation capture hook %s", hook ? "set" : "cleared");
    return S_OK;
}

HRESULT set_allocation_tag_tls_hooks(DeviceContext* context, AllocationTagQueryHook query_hook,
                                     void* shell_ctx) noexcept {
    if (!context) {
        log_refusal("set_allocation_tag_tls_hooks: refused (no context)");
        return E_INVALIDARG;
    }
    if (query_hook && !shell_ctx) {
        log_refusal("set_allocation_tag_tls_hooks: refused (no shell_ctx)");
        return E_INVALIDARG;
    }
    context->alloc_tag_query = query_hook;
    context->alloc_tag_ctx = query_hook ? shell_ctx : nullptr;
    log_line("allocation tag tls hooks %s", query_hook ? "set" : "cleared");
    return S_OK;
}

uint32_t current_allocation_tag(const void* shell_ctx) noexcept {
    return (shell_ctx && t_alloc_tag.ctx == shell_ctx) ? t_alloc_tag.tag : 0u;
}

HRESULT set_submission_timeline_hooks(DeviceContext* context, VkDevice vk_device,
                                      PFN_vkGetSemaphoreCounterValue get_counter_value,
                                      PFN_vkWaitSemaphores wait_semaphores) noexcept {
    if (!context) {
        log_refusal("set_submission_timeline_hooks: refused (no context)");
        return E_INVALIDARG;
    }
    const bool any = (vk_device != VK_NULL_HANDLE) || (get_counter_value != nullptr) || (wait_semaphores != nullptr);
    const bool all = (vk_device != VK_NULL_HANDLE) && (get_counter_value != nullptr) && (wait_semaphores != nullptr);
    if (any && !all) {
        log_refusal("set_submission_timeline_hooks: refused (incomplete hook set)");
        return E_INVALIDARG;
    }
    AcquireSRWLockExclusive(&context->lock);
    bool has_queues = context->queue_mask != 0;
    for (uint32_t s = 0; !has_queues && s < kMaxEngineQueues; ++s)
        if (context->queues[s] != nullptr) has_queues = true;
    if (!has_queues) {
        context->timeline_vk_device = vk_device;
        context->timeline_get_value = get_counter_value;
        context->timeline_wait = wait_semaphores;
    }
    ReleaseSRWLockExclusive(&context->lock);
    if (has_queues) {
        log_refusal("set_submission_timeline_hooks: refused (queues already exist)");
        return E_INVALIDARG;
    }
    log_line("submission timeline hooks %s", all ? "set" : "cleared");
    return S_OK;
}

HRESULT set_surface_layouts(DeviceContext* context, const AdapterCaps* caps) noexcept {
    const SurfaceLayoutTable* table = adapter_surface_layouts(caps);
    if (!context || !table) {
        log_refusal("set_surface_layouts: refused (%s)", !context ? "no context" : "no caps");
        return E_INVALIDARG;
    }
    if (!context->surface_layouts.copy_from(*table)) return E_OUTOFMEMORY;
    log_line("surface layouts: %u layouts (%u patterns)", context->surface_layouts.layout_count(),
             context->surface_layouts.swizzle_count());
    return S_OK;
}

// ---- Context --------------------------------------------------------------------------------------------------
namespace {
template <class T> void release_ref(T*& p) noexcept {
    if (p) p->Release();
    p = nullptr;
}

void destroy(DeviceContext* c) noexcept {
    replay_off(c);                              // the workers first: their pending calls name the engine device
    pso_off(c);                                 // then the compile pool: every pipeline of this device is gone
    slab_pool_destroy(c);                       // release pool bookkeeping after empty slabs have retired
    destroy_device_marker_pool(c);
    release_initialization(c);
    release_ref(c->xa_swizzle_pso);
    release_ref(c->xa_swizzle_rs);
    release_ref(c->empty_local);
    release_ref(c->device12);
    release_ref(c->device10);
    release_ref(c->device8);
    release_ref(c->device7);
    release_ref(c->device5);
    release_ref(c->device4);
    release_ref(c->device);
    delete c;
}

bool hooks_valid(const ShellHooks& h, MemoryMode mode) noexcept {
    if (h.size != sizeof(ShellHooks) || !h.report_device_error || !h.report_list_error || !h.is_device_lost ||
        !h.bind_list_table)
        return false;
    // adopt_memory is optional even in RuntimeBacked: without it no shared open is served (BD-075).
    if (mode == MemoryMode::RuntimeBacked) return h.allocate_memory && h.free_memory;
    return !h.allocate_memory && !h.free_memory && !h.adopt_memory;
}
} // namespace

HRESULT create_device_context(const ContextCreateInfo* info, DeviceContext** out) noexcept {
    if (!out) return E_INVALIDARG;
    *out = nullptr;
    constexpr uint32_t kAbiMin = (1u << 16) | 12u;
    if (!info || info->size != sizeof(ContextCreateInfo) || info->boundary_revision != kBoundaryRevision ||
        !info->engine_device || !engine_funcs_abi_valid(info->engine_funcs, kAbiMin) ||
        !info->engine_funcs->CreateCommandQueue)
        return E_INVALIDARG;
    if (info->memory_mode != MemoryMode::RuntimeBacked && info->memory_mode != MemoryMode::EnginePrivateTest)
        return E_INVALIDARG;
#ifndef AMDGPU_WDDM_ENGINE_DDI_HARNESS
    if (info->memory_mode == MemoryMode::EnginePrivateTest) return E_INVALIDARG;
#endif
    // Engine ABI 1.2 V10: MapHeap and UnmapHeap in both modes, CreateHeapFromMemory for runtime memory.
    // 1.3 V13: the linear image entries, which only runtime memory uses.
    // 1.12 V16: QueryImageSurface for device-dependent surface layouts.
    // 1.13 V17 adds optional QueryAdapterCaps VRS provenance only (unchanged function table), so 1.12 stays valid.
    // 1.14 V16 planar adds optional QueryImagePlanes; when absent (ABI 1.12/1.13), resources.cpp falls back to
    // QueryImageSurface.
    const BC250_VKD3D_ENGINE_FUNCS& f = *info->engine_funcs;
    if (!f.MapHeap || !f.UnmapHeap ||
        (info->memory_mode == MemoryMode::RuntimeBacked &&
         (!f.CreateHeapFromMemory || !f.QueryLinearImage || !f.CreateLinearPlacedResource ||
          !f.QueryImageSurface)))
        return E_INVALIDARG;
    if (!hooks_valid(info->hooks, info->memory_mode)) return E_INVALIDARG;

    auto* c = make_new<DeviceContext>();
    if (!c) return E_OUTOFMEMORY;
    c->device = info->engine_device;
    c->device->AddRef();
    HRESULT hr = c->device->QueryInterface(__uuidof(ID3D12Device4), reinterpret_cast<void**>(&c->device4));
    if (SUCCEEDED(hr)) hr = c->device->QueryInterface(__uuidof(ID3D12Device5), reinterpret_cast<void**>(&c->device5));
    if (SUCCEEDED(hr)) hr = c->device->QueryInterface(__uuidof(ID3D12Device8), reinterpret_cast<void**>(&c->device8));
    if (SUCCEEDED(hr)) hr = c->device->QueryInterface(__uuidof(ID3D12Device10), reinterpret_cast<void**>(&c->device10));
    if (FAILED(hr)) {
        destroy(c);
        return E_NOINTERFACE;
    }
    // Optional: only AddToStateObject needs it.
    if (FAILED(c->device->QueryInterface(__uuidof(ID3D12Device7), reinterpret_cast<void**>(&c->device7))))
        c->device7 = nullptr;
    // Optional: without it a size with castable formats is refused (engine_allocation_info).
    if (FAILED(c->device->QueryInterface(__uuidof(ID3D12Device12), reinterpret_cast<void**>(&c->device12))))
        c->device12 = nullptr;
    c->mode = info->memory_mode;
    c->hooks = info->hooks;
    c->funcs = BC250_VKD3D_ENGINE_FUNCS{};
    const size_t copy_bytes =
        info->engine_funcs->Size < sizeof(c->funcs) ? info->engine_funcs->Size : sizeof(c->funcs);
    std::memcpy(&c->funcs, info->engine_funcs, copy_bytes);
    if (c->funcs.AbiVersion < ((1u << 16) | 14u)) c->funcs.QueryImagePlanes = nullptr;
    if (c->funcs.AbiVersion < ((1u << 16) | 15u)) {
        c->funcs.WriteTimestamp = nullptr;
        c->funcs.ExecuteBundleWithTimestamps = nullptr;
        c->funcs.ExecuteCommandListsWithMarkers = nullptr;
    }
    if (c->funcs.AbiVersion < ((1u << 16) | 16u)) {
        c->funcs.GetQueueSubmissionTimeline = nullptr;
        c->funcs.QueryQueueSubmissionState = nullptr;
    }
    c->linear_algebra_funcs = linear_algebra_engine_funcs(info->engine_funcs);
    c->ddi_interface = info->ddi_interface;
    c->ddi_version = info->ddi_version;
    // The engine device's own work graph tier. The engine reports tier 1.0 only in a process where work graphs are
    // on (vkd3d-proton device.c, d3d12_device_supports_workgraphs: the descriptor heap path and the work graph
    // switch), so a device of any other process keeps the state object slot and the caps answer as before.
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5{};
    c->raytracing = SUCCEEDED(c->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5,
                                                             sizeof(options5))) &&
                    options5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_0;
    D3D12_FEATURE_DATA_D3D12_OPTIONS21 options21{};
    c->work_graphs = SUCCEEDED(c->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS21, &options21,
                                                              sizeof(options21))) &&
                     options21.WorkGraphsTier >= D3D12_WORK_GRAPHS_TIER_1_0;
    if (c->work_graphs) log_line("work graphs: engine tier %d", static_cast<int>(options21.WorkGraphsTier));
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7{};
    c->sampler_feedback_supported = SUCCEEDED(c->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7,
                                                                             sizeof(options7))) &&
                                    options7.SamplerFeedbackTier >= D3D12_SAMPLER_FEEDBACK_TIER_0_9;
    for (UINT t = 0; t < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; ++t)
        c->increments[t] = c->device->GetDescriptorHandleIncrementSize(static_cast<D3D12_DESCRIPTOR_HEAP_TYPE>(t));
    *out = c;
    return S_OK;
}

HRESULT destroy_device_context(DeviceContext* context, uint32_t* live_objects) noexcept {
    if (live_objects) *live_objects = 0;
    if (!context) return E_INVALIDARG;
    // Flush any watermark-deferred engine object or backing releases before process_retired() and the live count
    // check so two-phase PendingRelease nodes retire here and genuinely stuck backings properly report S_FALSE.
    if (Replay* rp = context->replay) {
        replay_reap_deferred(rp);
        if (rp->deferred_count.load(std::memory_order_acquire) != 0)
            replay_drain_all(rp, Drain::Teardown);
    }
    // Two passes advance two-phase nodes from phase 1 -> phase 2 -> retired once all queues have closed.
    context->process_retired();
    context->process_retired();
    // Tear down the private internal init queue only once every application queue and application object is gone
    // (app_queues == 0 && live == pending), honoring "changes nothing on S_FALSE" for premature teardown calls.
    uint32_t app_queues = 0;
    uint32_t live_now = 0;
    uint32_t pending_now = 0;
    AcquireSRWLockShared(&context->lock);
    EngineQueue* cur_iq = context->init_queue.load(std::memory_order_acquire);
    const uint64_t iq_bit = (cur_iq && cur_iq->slot < kMaxEngineQueues && context->queues[cur_iq->slot] == cur_iq)
                                ? (uint64_t{1} << cur_iq->slot)
                                : 0;
    const uint64_t app_mask = context->queue_mask & ~iq_bit;
    for (uint32_t s = 0; s < kMaxEngineQueues; ++s) app_queues += static_cast<uint32_t>((app_mask >> s) & 1);
    live_now = context->live.load(std::memory_order_acquire);
    pending_now = context->pending.load(std::memory_order_acquire);
    ReleaseSRWLockShared(&context->lock);
    if (app_queues == 0 && live_now == pending_now) {
        AcquireSRWLockExclusive(&context->init_queue_lock);
        EngineQueue* iq = context->init_queue.exchange(nullptr, std::memory_order_acq_rel);
        ReleaseSRWLockExclusive(&context->init_queue_lock);
        if (iq) {
            if (destroy_engine_queue(iq) == QueueClose::NotRetired) context->init_queue_unretired = true;
            context->process_retired();
            context->process_retired();
        }
        slab_pool_drain_empty(context);
        context->process_retired();
        context->process_retired();
    }
    uint32_t live = context->live.load() + (context->init_queue_unretired ? 1u : 0u);
    AcquireSRWLockShared(&context->lock);
    for (uint32_t s = 0; s < kMaxEngineQueues; ++s) live += (context->queue_mask >> s) & 1;
    ReleaseSRWLockShared(&context->lock);
    if (live) {
        if (live_objects) *live_objects = live;
        return S_FALSE;
    }
    destroy(context);
    return S_OK;
}

// ---- Resolver ----------------------------------------------------------------------------------------------------
namespace {
std::atomic<ResolveDevice> g_resolve{nullptr};

HRESULT install_resolver(const FillInfo* info) noexcept {
    if (!info || info->size != sizeof(FillInfo) || !info->resolve) return E_INVALIDARG;
    ResolveDevice expected = nullptr;
    if (g_resolve.compare_exchange_strong(expected, info->resolve) || expected == info->resolve) return S_OK;
    return E_INVALIDARG;
}
} // namespace

DeviceContext* resolve(D3D12DDI_HDEVICE device) noexcept {
    ResolveDevice r = g_resolve.load();
    return (r && device.pDrvPrivate) ? r(device) : nullptr;
}

CommandListRecord* list_of(D3D12DDI_HCOMMANDLIST list, const char* slot) noexcept {
    auto* r = record_of<CommandListRecord>(list.pDrvPrivate, Tag::CommandList);
    if (!r && slot) log_line("%s: not a live command list record", slot);
    return r;
}

void* command_list_shell(D3D12DDI_HCOMMANDLIST list) noexcept {
    const auto* r = record_of<CommandListRecord>(list.pDrvPrivate, Tag::CommandList);
    return (r && r->h.device) ? r->h.device->hooks.shell : nullptr;
}

void report_command_list_error(D3D12DDI_HCOMMANDLIST list,HRESULT hr) noexcept {
    const auto* r=list_of(list,"modern DDI refusal");
    if(r && r->h.device)r->h.device->report_list(r->rt,hr);
}

bool reject_in_compute_table(const CommandListRecord* list, const char* slot) noexcept {
    if (list->table != kComputeListTable) return false;
    static std::atomic<int> budget{32};
    if (budget.load(std::memory_order_relaxed) > 0 && budget.fetch_sub(1, std::memory_order_relaxed) > 0)
        log_refusal("%s: rejected on compute table (list type=%u table=%u): hr=%08lx",
                    slot ? slot : "graphics-only slot", static_cast<unsigned>(list->type), list->table,
                    static_cast<unsigned long>(E_INVALIDARG));
    list->h.device->report_list(list->rt, E_INVALIDARG);
    return true;
}

// ---- Fail-safes ----------------------------------------------------------------------------------------------------
namespace {
template <class... A> struct FirstOf { using type = void; };
template <class T, class... A> struct FirstOf<T, A...> { using type = T; };

template <class F, char Table, size_t Offset> struct FailSafe;
template <class R, class... A, char Table, size_t Offset> struct FailSafe<R(APIENTRY*)(A...), Table, Offset> {
    using First = typename FirstOf<A...>::type;
    static void note() noexcept {
        static std::atomic<bool> once{false};
        if (!once.exchange(true)) log_line("fail-safe slot %c+0x%03zx called", Table, Offset);
    }
    static void report(HRESULT hr, A... args) noexcept {
        if constexpr (std::is_same_v<First, D3D12DDI_HDEVICE>) {
            if (DeviceContext* c = resolve(std::get<0>(std::tuple<A...>(args...)))) c->report(hr);
        } else if constexpr (std::is_same_v<First, D3D12DDI_HCOMMANDLIST>) {
            if (CommandListRecord* l = list_of(std::get<0>(std::tuple<A...>(args...)), nullptr))
                l->h.device->report_list(l->rt, hr);
        } else {
            ((void)args, ...);
            (void)hr;
        }
    }
    // HRESULT slots return E_NOTIMPL; every other slot reports it and returns a zero value.
    static R APIENTRY slot(A... args) noexcept {
        note();
        if constexpr (std::is_same_v<R, HRESULT>) {
            ((void)args, ...);
            return E_NOTIMPL;
        } else {
            report(E_NOTIMPL, args...);
            if constexpr (!std::is_void_v<R>) return R{};
        }
    }
    // A creation slot's fail-safe. A creation function of a user-mode display driver is in the runtime's
    // AllowOutOfMemory category: any status other than E_OUTOFMEMORY or D3DDDIERR_DEVICEREMOVED is a critical
    // driver failure, so the runtime removes the device and reports DXGI_ERROR_DRIVER_INTERNAL_ERROR over the
    // real reason (engine-ddi.h, admitted_create_failure; measured on pfnOpenHeapAndResource in BD-075, where
    // E_NOTIMPL cost the device in all 13 shared-resource cells of capture-share). An unfilled creation slot
    // must therefore refuse like a creation that ran out of memory, in its return value and in what it reports,
    // and the note() line above keeps the real reason in the log.
    static R APIENTRY create(A... args) noexcept {
        note();
        constexpr HRESULT hr = admitted_create_failure(E_NOTIMPL);
        static_assert(hr == E_OUTOFMEMORY, "a refused create answers a code the AllowOutOfMemory category admits");
        if constexpr (std::is_same_v<R, HRESULT>) {
            ((void)args, ...);
            return hr;
        } else {
            report(hr, args...);
            if constexpr (!std::is_void_v<R>) return R{};
        }
    }
    // A void query slot whose non-const pointer arguments are all _Out_ (checked per slot against the WDK header):
    // each is zeroed, so the caller never reads what was in its memory before, then E_NOTIMPL is reported.
    template <class P> static void zero_out(P p) noexcept {
        if constexpr (std::is_pointer_v<P>) {
            using T = std::remove_pointer_t<P>;
            if constexpr (!std::is_const_v<T> && !std::is_void_v<T>) {
                if (p) *p = T{};
            }
        }
    }
    static R APIENTRY zeroing(A... args) noexcept {
        static_assert(std::is_void_v<R>, "zeroing fail-safes are void query slots");
        note();
        (zero_out(args), ...);
        report(E_NOTIMPL, args...);
    }
    // Graphics-only command-list slot in the compute table.
    static R APIENTRY graphics_only(A... args) noexcept {
        static_assert(std::is_void_v<R>, "command-list slots return void");
        static std::atomic<int> budget{8};
        if (budget.load(std::memory_order_relaxed) > 0 && budget.fetch_sub(1, std::memory_order_relaxed) > 0) {
            unsigned list_type = ~0u, list_table = ~0u;
            if constexpr (std::is_same_v<First, D3D12DDI_HCOMMANDLIST>) {
                if (const CommandListRecord* l = list_of(std::get<0>(std::tuple<A...>(args...)), nullptr)) {
                    list_type = static_cast<unsigned>(l->type);
                    list_table = l->table;
                }
            }
            log_refusal("graphics-only slot %c+0x%03zx called on compute table (list type=%u table=%u): hr=%08lx",
                        Table, Offset, list_type, list_table, static_cast<unsigned long>(E_INVALIDARG));
        }
        report(E_INVALIDARG, args...);
    }
    // Private-storage size of a fail-safe create: a header's worth, never used.
    static R APIENTRY calc(A... args) noexcept {
        ((void)args, ...);
        note();
        if constexpr (std::is_same_v<R, D3D12DDI_HEAP_AND_RESOURCE_SIZES>) return R{64, 64};
        else return R{64};
    }
};

// D109. Without tier 1.2 in the slots engine-ddi serializes nothing (CopyRaytracingAccelerationStructure refuses
// SERIALIZE and DESERIALIZE), so no identifier is its own. With it, the engine owns the serialized format and its
// identifier (vkd3d-proton device.c, d3d12_device_CheckDriverMatchingIdentifier: the Vulkan driver UUID and
// vkGetDeviceAccelerationStructureCompatibilityKHR). The DDI identifier and status have the API's layout and values.
static_assert(sizeof(D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054) ==
                  sizeof(D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER) &&
                  offsetof(D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054, DriverOpaqueVersioningData) ==
                      offsetof(D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER, DriverOpaqueVersioningData),
              "driver matching identifier");
static_assert(D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE ==
                      static_cast<int>(D3D12_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE) &&
                  D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE ==
                      static_cast<int>(D3D12_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE) &&
                  D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE ==
                      static_cast<int>(D3D12_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE) &&
                  D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED ==
                      static_cast<int>(D3D12_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED) &&
                  D3D12DDI_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION ==
                      static_cast<int>(D3D12_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION) &&
                  D3D12DDI_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_TYPE ==
                      static_cast<int>(D3D12_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_TYPE),
              "serialized data type and identifier status");
D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS APIENTRY unrecognized_identifier(
    D3D12DDI_HDEVICE device, D3D12DDI_SERIALIZED_DATA_TYPE type,
    const D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054* identifier) {
    DeviceContext* c = identifier ? resolve(device) : nullptr;
    if (!c || !c->raytracing) return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED;
    return static_cast<D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS>(c->device5->CheckDriverMatchingIdentifier(
        static_cast<D3D12_SERIALIZED_DATA_TYPE>(type),
        reinterpret_cast<const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER*>(identifier)));
}

// No meta commands: an empty enumeration is the exact answer, not a failure.
HRESULT APIENTRY enumerate_no_meta_commands(D3D12DDI_HDEVICE, UINT* count, D3D12DDIARG_META_COMMAND_DESC*) {
    if (!count) return E_INVALIDARG;
    *count = 0;
    return S_OK;
}

// The driver-managed shader cache is the engine's per-user disk cache (1006 D3D12_OPTIONS
// DriverManagedShaderCachePresent, caps.cpp; INTEGRATION.md). The runtime calls this slot in developer mode only, and
// its flags are hints (d3d12umddi.h PFND3D12DDI_IMPLICITSHADERCACHECONTROL_0080): the engine takes them through
// ID3D12Device9::ShaderCacheControl with the kind IMPLICIT_DRIVER_MANAGED, which the DDI flags match bit for bit
// (DISABLE 1, ENABLE 2, CLEAR 4). DISABLE stops lookups and stores until ENABLE; CLEAR deletes the archive files of
// the program and stops both for the rest of the process. Hosted RADV's own cache of binaries is shared by all
// processes and is not cleared: a pipeline is translated again and may still find its binary there. The slot returns
// nothing, so a refusal is logged once. The pipeline libraries of D85-D90 are the application's own caches; this
// control never touches them (pipelines.cpp, "Pipeline libraries").
static_assert(static_cast<int>(D3D12DDI_IMPLICIT_SHADER_CACHE_CONTROL_FLAG_0080_DISABLE) ==
                      static_cast<int>(D3D12_SHADER_CACHE_CONTROL_FLAG_DISABLE) &&
                  static_cast<int>(D3D12DDI_IMPLICIT_SHADER_CACHE_CONTROL_FLAG_0080_ENABLE) ==
                      static_cast<int>(D3D12_SHADER_CACHE_CONTROL_FLAG_ENABLE) &&
                  static_cast<int>(D3D12DDI_IMPLICIT_SHADER_CACHE_CONTROL_FLAG_0080_CLEAR) ==
                      static_cast<int>(D3D12_SHADER_CACHE_CONTROL_FLAG_CLEAR),
              "shader cache control flags");
void APIENTRY implicit_shader_cache_control(D3D12DDI_HDEVICE device,
                                            D3D12DDI_IMPLICIT_SHADER_CACHE_CONTROL_FLAGS_0080 flags) {
    DeviceContext* c = resolve(device);
    if (!c || !c->device10) return;
    const HRESULT hr = c->device10->ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAG_IMPLICIT_DRIVER_MANAGED,
                                                       static_cast<D3D12_SHADER_CACHE_CONTROL_FLAGS>(flags));
    static std::atomic<bool> once{false};
    if (FAILED(hr) && !once.exchange(true))
        log_line("ImplicitShaderCacheControl %#x: the engine answered %08lx", static_cast<unsigned>(flags),
                 static_cast<unsigned long>(hr));
}
} // namespace

#define ENGINE_DDI_FS(t, T, m) (t)->m = FailSafe<decltype((t)->m), 'D', offsetof(T, m)>::slot
#define ENGINE_DDI_CALC(t, T, m) (t)->m = FailSafe<decltype((t)->m), 'D', offsetof(T, m)>::calc
#define ENGINE_DDI_ZERO(t, T, m) (t)->m = FailSafe<decltype((t)->m), 'D', offsetof(T, m)>::zeroing
#define ENGINE_DDI_CREATE(t, T, m) (t)->m = FailSafe<decltype((t)->m), 'D', offsetof(T, m)>::create

void fill_core_failsafe(D3D12DDI_DEVICE_FUNCS_CORE_0088* t) noexcept {
    using T = D3D12DDI_DEVICE_FUNCS_CORE_0088;
#define FS(m) ENGINE_DDI_FS(t, T, m)
#define CALC(m) ENGINE_DDI_CALC(t, T, m)
#define ZERO(m) ENGINE_DDI_ZERO(t, T, m)
#define CREATE(m) ENGINE_DDI_CREATE(t, T, m)
    FS(pfnCheckFormatSupport); ZERO(pfnCheckMultisampleQualityLevels); ZERO(pfnGetMipPacking);
    CALC(pfnCalcPrivateElementLayoutSize); FS(pfnCreateElementLayout); FS(pfnDestroyElementLayout);
    CALC(pfnCalcPrivateBlendStateSize); FS(pfnCreateBlendState); FS(pfnDestroyBlendState);
    CALC(pfnCalcPrivateDepthStencilStateSize); FS(pfnCreateDepthStencilState); FS(pfnDestroyDepthStencilState);
    CALC(pfnCalcPrivateRasterizerStateSize); FS(pfnCreateRasterizerState); FS(pfnDestroyRasterizerState);
    CALC(pfnCalcPrivateShaderSize); FS(pfnCreateVertexShader); FS(pfnCreatePixelShader);
    FS(pfnCreateGeometryShader); FS(pfnCreateComputeShader);
    CALC(pfnCalcPrivateGeometryShaderWithStreamOutput); FS(pfnCreateGeometryShaderWithStreamOutput);
    CALC(pfnCalcPrivateTessellationShaderSize); FS(pfnCreateHullShader); FS(pfnCreateDomainShader);
    FS(pfnDestroyShader);
    CALC(pfnCalcPrivateCommandPoolSize); FS(pfnCreateCommandPool); FS(pfnDestroyCommandPool); FS(pfnResetCommandPool);
    CALC(pfnCalcPrivatePipelineStateSize); FS(pfnCreatePipelineState); FS(pfnDestroyPipelineState);
    CALC(pfnCalcPrivateCommandListSize); FS(pfnCreateCommandList); FS(pfnDestroyCommandList);
    CALC(pfnCalcPrivateDescriptorHeapSize); FS(pfnCreateDescriptorHeap); FS(pfnDestroyDescriptorHeap);
    FS(pfnGetDescriptorSizeInBytes); FS(pfnGetCPUDescriptorHandleForHeapStart);
    FS(pfnGetGPUDescriptorHandleForHeapStart);
    FS(pfnCreateShaderResourceView); FS(pfnCreateConstantBufferView); FS(pfnCreateSampler);
    FS(pfnCreateUnorderedAccessView); FS(pfnCreateRenderTargetView); FS(pfnCreateDepthStencilView);
    CALC(pfnCalcPrivateRootSignatureSize); FS(pfnCreateRootSignature); FS(pfnDestroyRootSignature);
    FS(pfnMapHeap); FS(pfnUnmapHeap);
    CALC(pfnCalcPrivateHeapAndResourceSizes); FS(pfnCreateHeapAndResource); FS(pfnDestroyHeapAndResource);
    CALC(pfnCalcPrivateOpenedHeapAndResourceSizes); FS(pfnOpenHeapAndResource);
    FS(pfnCopyDescriptors); FS(pfnCopyDescriptorsSimple);
    CALC(pfnCalcPrivateQueryHeapSize); FS(pfnCreateQueryHeap); FS(pfnDestroyQueryHeap);
    CALC(pfnCalcPrivateCommandSignatureSize); FS(pfnCreateCommandSignature); FS(pfnDestroyCommandSignature);
    FS(pfnCheckResourceVirtualAddress); ZERO(pfnCheckResourceAllocationInfo); ZERO(pfnCheckSubresourceInfo);
    ZERO(pfnCheckExistingResourceAllocationInfo);
    FS(pfnRetrieveShaderComment); FS(pfnCheckResourceAllocationHandle);
    // D85-D90, the pipeline library, are filled by fill_core_pipelines below; these entries are the net that
    // leaves no slot NULL before it runs. D86, D88 and D90 are creation slots (CREATE, not FS): see
    // FailSafe::create.
    CALC(pfnCalcPrivatePipelineLibrarySize); CREATE(pfnCreatePipelineLibrary); FS(pfnDestroyPipelineLibrary);
    CREATE(pfnAddPipelineStateToLibrary); FS(pfnCalcSerializedLibrarySize); CREATE(pfnSerializeLibrary);
    CALC(pfnCalcPrivateCommandRecorderSize); FS(pfnCreateCommandRecorder); FS(pfnDestroyCommandRecorder);
    FS(pfnCommandRecorderSetCommandPoolAsTarget);
    t->pfnEnumerateMetaCommands = enumerate_no_meta_commands;
    FS(pfnEnumerateMetaCommandParameters); CALC(pfnCalcPrivateMetaCommandSize); CREATE(pfnCreateMetaCommand);
    FS(pfnDestroyMetaCommand); ZERO(pfnGetMetaCommandRequiredParameterInfo);
    CALC(pfnCalcPrivateStateObjectSize); FS(pfnCreateStateObject); FS(pfnDestroyStateObject);
    ZERO(pfnGetRaytracingAccelerationStructurePrebuildInfo);
    t->pfnCheckDriverMatchingIdentifier = unrecognized_identifier;
    FS(pfnGetShaderIdentifier); FS(pfnGetShaderStackSize); FS(pfnGetPipelineStackSize); FS(pfnSetPipelineStackSize);
    CALC(pfnCalcPrivateAddToStateObjectSize); FS(pfnAddToStateObject);
    CREATE(pfnCreateSamplerFeedbackUnorderedAccessView);   // D117, a view create: void, so it reports the code
    FS(pfnCreateAmplificationShader); FS(pfnCreateMeshShader);
    CALC(pfnCalcPrivateMeshShaderSize);
    t->pfnImplicitShaderCacheControl = implicit_shader_cache_control;
#undef FS
#undef CALC
#undef ZERO
#undef CREATE
}

void fill_list_failsafe(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* t, uint32_t table_index) noexcept {
    using T = D3D12DDI_COMMAND_LIST_FUNCS_3D_0092;
    const bool compute = table_index == kComputeListTable;
#define FS(m) (t)->m = FailSafe<decltype((t)->m), 'L', offsetof(T, m)>::slot
#define GFX(m) (t)->m = compute ? FailSafe<decltype((t)->m), 'L', offsetof(T, m)>::graphics_only \
                                : FailSafe<decltype((t)->m), 'L', offsetof(T, m)>::slot
    FS(pfnCloseCommandList); FS(pfnResetCommandList); GFX(pfnDrawInstanced); GFX(pfnDrawIndexedInstanced);
    FS(pfnDispatch); FS(pfnClearUnorderedAccessViewUint); FS(pfnClearUnorderedAccessViewFloat);
    GFX(pfnClearRenderTargetView); GFX(pfnClearDepthStencilView); FS(pfnDiscardResource); FS(pfnCopyTextureRegion);
    FS(pfnResourceCopy); FS(pfnCopyTiles); FS(pfnCopyBufferRegion); GFX(pfnResourceResolveSubresource);
    GFX(pfnExecuteBundle); FS(pfnExecuteIndirect); FS(pfnResourceBarrier); FS(pfnBlt); FS(pfnPresent);
    FS(pfnBeginQuery); FS(pfnEndQuery); FS(pfnResolveQueryData); FS(pfnSetPredication);
    GFX(pfnIaSetTopology); GFX(pfnRsSetViewports); GFX(pfnRsSetScissorRects); GFX(pfnOmSetBlendFactor);
    GFX(pfnOmSetStencilRef); FS(pfnSetPipelineState); FS(pfnSetDescriptorHeaps);
    FS(pfnSetComputeRootSignature); GFX(pfnSetGraphicsRootSignature);
    FS(pfnSetComputeRootDescriptorTable); GFX(pfnSetGraphicsRootDescriptorTable);
    FS(pfnSetComputeRoot32BitConstant); GFX(pfnSetGraphicsRoot32BitConstant);
    FS(pfnSetComputeRoot32BitConstants); GFX(pfnSetGraphicsRoot32BitConstants);
    FS(pfnSetComputeRootConstantBufferView); GFX(pfnSetGraphicsRootConstantBufferView);
    FS(pfnSetComputeRootShaderResourceView); GFX(pfnSetGraphicsRootShaderResourceView);
    FS(pfnSetComputeRootUnorderedAccessView); GFX(pfnSetGraphicsRootUnorderedAccessView);
    GFX(pfnIASetIndexBuffer); GFX(pfnIASetVertexBuffers); GFX(pfnSOSetTargets); GFX(pfnOMSetRenderTargets);
    FS(pfnSetMarker); FS(pfnClearRootArguments); FS(pfnAtomicCopyBufferRegion); GFX(pfnOMSetDepthBounds);
    GFX(pfnSetSamplePositions); GFX(pfnResourceResolveSubresourceRegion); FS(pfnSetProtectedResourceSession);
    FS(pfnWriteBufferImmediate); GFX(pfnSetViewInstanceMask); FS(pfnInitializeMetaCommand);
    FS(pfnExecuteMetaCommand); FS(pfnBuildRaytracingAccelerationStructure);
    FS(pfnEmitRaytracingAccelerationStructurePostbuildInfo); FS(pfnCopyRaytracingAccelerationStructure);
    FS(pfnSetPipelineState1); FS(pfnDispatchRays); GFX(pfnRSSetShadingRate); GFX(pfnRSSetShadingRateImage);
    GFX(pfnDispatchMesh); FS(pfnBarrier); GFX(pfnOmSetAlphaBlendFactor);
#undef FS
#undef GFX
}

// ---- Table filling -------------------------------------------------------------------------------------------
HRESULT fill_device_core(D3D12DDI_DEVICE_FUNCS_CORE_0088* table, SIZE_T table_size, const FillInfo* info) noexcept {
    if (!table || table_size != sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0088)) return E_INVALIDARG;
    HRESULT hr = install_resolver(info);
    if (FAILED(hr)) return hr;
    fill_core_failsafe(table);
    fill_core_resources(table);
    fill_core_descriptors(table);
    fill_core_root_signatures(table);
    fill_core_pipelines(table);
    fill_core_graphics(table);
    fill_core_commands(table);
    fill_core_queries(table);
    fill_core_tiles(table);
    fill_core_state_objects(table);
    return S_OK;
}

HRESULT fill_command_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, SIZE_T table_size, uint32_t table_index,
                          const FillInfo* info) noexcept {
    if (!table || table_size != sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092) || table_index > 1) return E_INVALIDARG;
    HRESULT hr = install_resolver(info);
    if (FAILED(hr)) return hr;
    fill_list_failsafe(table, table_index);
    fill_list_resources(table, table_index);
    fill_list_descriptors(table, table_index);
    fill_list_pipelines(table, table_index);
    fill_list_graphics(table, table_index);
    fill_list_commands(table, table_index);
    fill_list_queries(table, table_index);
    fill_list_tiles(table, table_index);
    return S_OK;
}

// The render pass table (D3D12DDI_TABLE_TYPE_0043_RENDER_PASS, H:2507) has two slots and no fail-safe: both are
// filled or the table is not published at all. The shell publishes it only while 1006 reports a render pass tier
// (caps.cpp, render_pass_supported).
HRESULT fill_render_pass(D3D12DDI_RENDER_PASS_FUNCS_0053* table, SIZE_T table_size, const FillInfo* info) noexcept {
    if (!table || table_size != sizeof(D3D12DDI_RENDER_PASS_FUNCS_0053)) return E_INVALIDARG;
    HRESULT hr = install_resolver(info);
    if (FAILED(hr)) return hr;
    *table = D3D12DDI_RENDER_PASS_FUNCS_0053{};
    fill_render_pass_commands(table);
    return S_OK;
}

HRESULT fill_linear_algebra(native12::sm610::LinearAlgebraDdiTable* table, SIZE_T table_size,
                            const FillInfo* info) noexcept {
    if (!table || table_size != sizeof(native12::sm610::LinearAlgebraDdiTable)) return E_INVALIDARG;
    HRESULT hr = install_resolver(info);
    if (FAILED(hr)) return hr;
    *table = native12::sm610::LinearAlgebraDdiTable{};
    fill_linear_algebra_commands(table);
    return S_OK;
}

#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
void harness_set_release_observer(DeviceContext* c, ReleaseObserver observer, void* user) noexcept {
    c->observer = observer;
    c->observer_user = user;
}
uint32_t harness_pending_releases(DeviceContext* c) noexcept { return c->pending.load(); }
void harness_set_in_ddi_bound(DeviceContext* c, uint32_t milliseconds) noexcept { c->in_ddi_bound_ms = milliseconds; }
uint32_t harness_stuck_releases(DeviceContext* c) noexcept {
    AcquireSRWLockShared(&c->lock);
    const auto n = static_cast<uint32_t>(c->releases.stuck());
    ReleaseSRWLockShared(&c->lock);
    return n;
}
bool harness_retirement_lost(DeviceContext* c) noexcept {
    AcquireSRWLockShared(&c->lock);
    const bool lost = c->retirement_lost;
    ReleaseSRWLockShared(&c->lock);
    return lost;
}
uint32_t harness_live_objects(DeviceContext* c) noexcept { return c->live.load(); }
uint64_t harness_deferred_retire_points(DeviceContext* c) noexcept { return c->retire_deferred.load(); }
IUnknown* harness_engine_object(const void* storage) noexcept {
    return storage ? static_cast<const RecordHeader*>(storage)->engine : nullptr;
}
void harness_set_log_observer(LogObserver observer, void* user) noexcept {
    log_observer_user.store(user);
    log_observer.store(observer);
}
#endif

} // namespace engine_ddi
