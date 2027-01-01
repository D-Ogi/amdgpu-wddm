// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The release gate of heap memory, linked against the native engine-ddi.lib (no harness macro), the way the
// shell's DLL links it. No engine, no GPU: the test builds a DeviceContext and one engine queue by hand and
// drives the state word the way submit_locked does (queue.cpp:17-32), so that the retirement decisions can be
// made at exact moments. What it proves:
//
//   1. set_release_policy's refusals and its two settings.
//   2. Two phases on (the driver's default, M15.8 F1): a submission made between the destroy and the release
//      keeps the memory until its own mark retires. This is trial 245's window: GFX job 604859 reached the
//      kernel 2.1 ms before the unmap of the memory it read.
//   3. Two phases off (release-two-phase-off, adapter106): the same sequence frees the memory while that
//      submission is still in flight.
//   4. A destroy with every queue idle: with two phases the release still waits for one second phase, so a
//      submission that races the destroy is covered; without them it runs inside the destroy.
//   5. A removed device stays stuck under both settings, and the memory is never released.
//   6. The memory of a linear primary (in_ddi) keeps its single bounded phase inside the destroy.
#include "internal.h"
#include <cstdarg>
#include <cstdio>
#include <io.h>

namespace {
int failures = 0;
void check(bool ok, const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", text);
    failures += ok ? 0 : 1;
}

// The stub retirement fence. engine-ddi reads GetCompletedValue only (completed_value, context.cpp).
class Fence final : public ID3D12Fence {
public:
    UINT64 value = 0;
    ULONG refs = 1;
    unsigned reads = 0;
    void (*on_read)(Fence*) = nullptr;
    void* user = nullptr;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override {
        ++reads;
        if (on_read) on_read(this);
        return value;
    }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Signal(UINT64) override { return E_NOTIMPL; }
};

struct Shell {
    unsigned freed = 0;
    unsigned errors = 0;
    HRESULT free_result = S_OK;
};
HRESULT APIENTRY free_memory(void* shell, const engine_ddi::ImportedMemory*) {
    ++static_cast<Shell*>(shell)->freed;
    return static_cast<Shell*>(shell)->free_result;
}
void APIENTRY device_error(void* shell, HRESULT) { ++static_cast<Shell*>(shell)->errors; }
void APIENTRY list_error(void*, D3D12DDI_HRTCOMMANDLIST, HRESULT) {}
BOOL APIENTRY device_lost(void*) { return FALSE; }
HRESULT APIENTRY bind_table(void*, D3D12DDI_HRTCOMMANDLIST, uint32_t) { return S_OK; }

// One device context with one DIRECT engine queue, as create_device_context and create_engine_queue leave
// them for the parts this test drives (no engine object is reachable from either).
struct Fixture {
    Shell shell;
    Fence fence;
    engine_ddi::DeviceContext context;
    engine_ddi::EngineQueue queue{};
    Fixture() {
        context.hooks = {sizeof(engine_ddi::ShellHooks), &shell, device_error, list_error, device_lost,
                         bind_table, nullptr, free_memory};
        queue.context = &context;
        queue.fence = &fence;
        queue.id = 1;
        queue.slot = 0;
        queue.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        InitializeSRWLock(&queue.submit_lock);
        context.queues[0] = &queue;
        context.queue_mask = 1;
    }
    // submit_locked's effect on the state word: the work becomes uncovered, then one signal covers it.
    uint64_t submit() {
        const uint64_t value = (queue.state.fetch_or(1) >> 1) + 1;
        queue.state.store(value << 1);
        return value;
    }
    bool policy(uint32_t two_phase) {
        engine_ddi::ReleasePolicy p{sizeof(p), two_phase};
        return engine_ddi::set_release_policy(&context, &p) == S_OK;
    }
    // A release of heap memory, as backing_release hands it over (resources.cpp:1128-1135).
    engine_ddi::PendingRelease* node(bool in_ddi = false) {
        auto* n = new engine_ddi::PendingRelease{};
        n->payload.has_memory = true;
        n->payload.id = ++ids;
        n->payload.in_ddi = in_ddi;
        n->payload.memory.size = sizeof(engine_ddi::ImportedMemory);
        return n;
    }
    uint64_t ids = 0;
};

struct TimelineStub {
    static inline uint64_t val = 0;
    static inline VkResult res = VK_SUCCESS;
    static inline unsigned reads = 0;
    static inline engine_ddi::EngineQueue* q = nullptr;
    static inline bool reuse_advance = false;
    static VkResult VKAPI_CALL get_val(VkDevice, VkSemaphore, uint64_t* pValue) {
        ++reads;
        if (q && reads == 3) {
            q->id = 99;
            if (reuse_advance) val = 42;
        }
        if (pValue) *pValue = val;
        return res;
    }
    static VkResult VKAPI_CALL wait_sem(VkDevice, const VkSemaphoreWaitInfo*, uint64_t) { return VK_SUCCESS; }
};
} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    _dup2(_fileno(stdout), _fileno(stderr));        // engine-ddi's log lines, in order with the results
    SetEnvironmentVariableA("AMDGPU_WDDM_LOG", "stderr"); // the sink is off by default (stdio-log.h)

    // 1. The policy's refusals.
    {
        engine_ddi::ReleasePolicy p{sizeof(p), 1};
        check(engine_ddi::set_release_policy(nullptr, &p) == E_INVALIDARG, "release policy: null context refused");
        engine_ddi::DeviceContext c;
        check(engine_ddi::set_release_policy(&c, nullptr) == E_INVALIDARG, "release policy: null policy refused");
        engine_ddi::ReleasePolicy bad_size{sizeof(p) + 4, 1};
        check(engine_ddi::set_release_policy(&c, &bad_size) == E_INVALIDARG, "release policy: wrong size refused");
        engine_ddi::ReleasePolicy bad_value{sizeof(p), 2};
        check(engine_ddi::set_release_policy(&c, &bad_value) == E_INVALIDARG &&
                  engine_ddi::set_release_policy(&c, &p) == S_OK,
              "release policy: two_phase 2 refused, 1 accepted");
    }

    // 2. Two phases: a submission between the destroy and the release holds the memory.
    {
        Fixture f;
        check(f.policy(1), "two phases: policy set");
        f.submit();                                             // value 1, in flight
        auto* n = f.node();
        f.context.release(n);
        const bool recorded = f.context.pending.load() == 1 && !f.shell.freed;
        const uint64_t later = f.submit();                      // value 2: after the destroy, still in flight
        f.fence.value = 1;                                      // the destroy's own phase retires
        f.context.process_retired();
        const bool held = f.context.pending.load() == 1 && !f.shell.freed;
        f.fence.value = later;                                  // the later submission retires
        f.context.process_retired();
        check(recorded && held && !f.context.pending.load() && f.shell.freed == 1 && !f.shell.errors,
              "two phases: a submit between the destroy and the release holds the memory until its mark "
              "retires (recorded %u, held %u, freed %u)",
              unsigned(recorded), unsigned(held), f.shell.freed);
    }

    // 3. One phase (release-two-phase-off): the same sequence frees it while that submission is in flight.
    {
        Fixture f;
        check(f.policy(0), "one phase: policy set");
        f.submit();
        auto* n = f.node();
        f.context.release(n);
        const bool recorded = f.context.pending.load() == 1 && !f.shell.freed;
        f.submit();                                             // value 2, in flight
        f.fence.value = 1;
        f.context.process_retired();
        check(recorded && !f.context.pending.load() && f.shell.freed == 1,
              "one phase: adapter106's behaviour, the memory goes back with a submission still in flight "
              "(recorded %u, freed %u)",
              unsigned(recorded), f.shell.freed);
    }

    // 4. A destroy with every queue idle.
    {
        Fixture f;
        check(f.policy(1), "idle destroy: policy set");
        f.fence.value = f.submit();                              // retired before the destroy
        auto* n = f.node();
        f.context.release(n);
        const bool recorded = f.context.pending.load() == 1 && !f.shell.freed;
        const uint64_t racing = f.submit();                      // the submission that races the destroy
        f.context.process_retired();
        const bool held = f.context.pending.load() == 1 && !f.shell.freed;
        f.fence.value = racing;
        f.context.process_retired();
        check(recorded && held && f.shell.freed == 1,
              "two phases: a destroy with idle queues still waits for one second phase (recorded %u, held %u, "
              "freed %u)",
              unsigned(recorded), unsigned(held), f.shell.freed);

        Fixture g;
        check(g.policy(0), "idle destroy, one phase: policy set");
        g.fence.value = g.submit();
        g.context.release(g.node());
        check(!g.context.pending.load() && g.shell.freed == 1,
              "one phase: a destroy with idle queues releases inside the destroy (freed %u)", g.shell.freed);
    }

    // 5. A removed device: stuck under both settings.
    for (uint32_t two_phase = 0; two_phase < 2; ++two_phase) {
        Fixture f;
        check(f.policy(two_phase), "removed device: policy %u set", two_phase);
        f.submit();
        f.fence.value = engine_ddi::kFenceRemoved;
        f.context.release(f.node());
        f.context.process_retired();
        check(f.context.pending.load() == 1 && !f.shell.freed,
              "removed device (two_phase %u): the release is stuck and the memory stays owned", two_phase);
    }

    // 6. The linear primary's bounded phase inside the destroy, with two phases on: the bound passes, the
    //    node is recorded at phase 0 without reporting an API error, so the next retirement releases it.
    {
        Fixture f;
        check(f.policy(1), "linear primary: policy set");
        f.context.in_ddi_bound_ms = 1;
        const uint64_t value = f.submit();
        auto* n = f.node(true);
        f.context.release(n);
        const bool late = !f.shell.errors && f.context.pending.load() == 1 && !f.shell.freed;
        f.fence.value = value;
        f.context.process_retired();
        check(late && !f.context.pending.load() && f.shell.freed == 1 && !f.shell.errors,
              "linear primary: timeout retains memory without an API error, then one retirement point (late %u, "
              "freed %u)",
              unsigned(late), f.shell.freed);
    }

    // BD-221: later work on the same queue must not move this destroy's original target.
    {
        Fixture f;
        f.context.in_ddi_bound_ms = 30;
        f.submit();
        f.fence.user = &f.queue;
        f.fence.on_read = [](Fence* fence) {
            auto* q = static_cast<engine_ddi::EngineQueue*>(fence->user);
            q->state.store(uint64_t{fence->reads + 1} << 1);
            fence->value = fence->reads - 1; // always behind new work, but original mark 1 retires
        };
        f.context.release(f.node(true));
        check(f.shell.freed == 1 && !f.shell.errors && !f.context.pending.load() && f.fence.refs == 1,
              "BD-221: destroy waits for its frozen mark, not continuing submissions (freed %u, pending %u)",
              f.shell.freed, f.context.pending.load());
    }
    // An uncovered mark cannot rely on a future application Signal. Retain safely, return promptly.
    {
        Fixture f;
        f.queue.state.store(1);
        const ULONGLONG began = GetTickCount64();
        f.context.release(f.node(true));
        check(GetTickCount64() - began < 500 && !f.shell.errors && !f.shell.freed &&
                  f.context.pending.load() == 1 && f.fence.refs == 1,
              "BD-221: unsignalled work without a future Signal retains memory without a 2 s wait or error");
        f.queue.state.store(2);
        f.fence.value = 1;
        f.context.process_retired();
        check(f.shell.freed == 1, "BD-221: subsequent proven engine signal can retire retained memory");
    }
    // Transient unsignalled window (submit_locked bit 0 clears as Signal completes): re-read queue state
    // inside the bounded in_ddi wait loop instead of bailing on iteration 0. Clear queue.state at reads == 3
    // while fence->value is still 0 so the state re-read clears unsignalled on a still-pending fence, then
    // complete fence->value at reads >= 5.
    {
        Fixture f;
        f.context.in_ddi_bound_ms = 500;
        f.queue.state.store(1);
        f.fence.user = &f.queue;
        f.fence.on_read = [](Fence* fence) {
            if (fence->reads == 3)
                static_cast<engine_ddi::EngineQueue*>(fence->user)->state.store(2);
            if (fence->reads >= 5)
                fence->value = 1;
        };
        f.context.release(f.node(true));
        check(f.shell.freed == 1 && !f.shell.errors && !f.context.pending.load() && f.fence.refs == 1 &&
                  f.fence.reads >= 5,
              "in_ddi wait retries transient unsignalled window and completes in-DDI (freed %u, pending %u, reads %u)",
              f.shell.freed, f.context.pending.load(), f.fence.reads);
    }
    // Suppression is specific to a deferred in-DDI owner expiration, not arbitrary free failures.
    for (unsigned arm = 0; arm < 4; ++arm) {
        Fixture f;
        f.context.in_ddi_bound_ms = 1;
        f.context.release_two_phase = false;
        f.shell.free_result = arm == 1 ? E_OUTOFMEMORY : HRESULT_FROM_WIN32(ERROR_INVALID_OWNER);
        const bool in_ddi = arm != 2;
        const bool deferred = arm != 3;
        if (deferred) f.submit();
        f.context.release(f.node(in_ddi));
        f.fence.value = 1;
        f.context.process_retired();
        check(f.shell.freed == 1 && f.shell.errors == (arm ? 1u : 0u) &&
                  f.context.releases_owner_expired.load() == (arm ? 0u : 1u),
              "BD-221: free-result arm %u preserves unrelated device errors (errors %u)", arm, f.shell.errors);
        f.context.process_retired();
        check(f.shell.freed == 1, "BD-221: free is never retried after owner expiration or failure");
    }
    // Slot reuse while the lock is released is not proof of the original queue's retirement.
    for (unsigned completed = 0; completed < 2; ++completed) {
        Fixture f;
        f.context.in_ddi_bound_ms = 5;
        f.submit();
        f.fence.user = &f.queue;
        f.fence.on_read = [](Fence* fence) {
            if (fence->reads >= 3) static_cast<engine_ddi::EngineQueue*>(fence->user)->id = 2;
        };
        if (completed) f.fence.on_read = [](Fence* fence) {
            if (fence->reads >= 3) {
                static_cast<engine_ddi::EngineQueue*>(fence->user)->id = 2;
                fence->value = 1;
            }
        };
        f.context.release(f.node(true));
        f.fence.value = 100; // a replacement queue's large fence cannot free unproven old work
        f.context.process_retired();
        check(f.shell.freed == completed && f.context.releases.stuck() == (completed ? 0u : 1u) &&
                  f.fence.refs == 1 && !f.shell.errors,
              "BD-221: slot reuse arm %u requires original fence proof (freed %u)", completed, f.shell.freed);
    }

    // ABI 1.16 fused submission timeline semaphore retirement (q->fence == nullptr, q->vk_timeline != VK_NULL_HANDLE):
    //   a) set_submission_timeline_hooks validation (null context, incomplete set, existing queues, valid clear/set);
    //   b) non-zero initial timeline value (reused VkQueue), two-phase retirement, in_ddi wait racing slot reuse,
    //      and VK_ERROR_DEVICE_LOST mapping to kFenceRemoved (stuck, never freed).
    {
        const PFN_vkGetSemaphoreCounterValue fake_get_val = &TimelineStub::get_val;
        const PFN_vkWaitSemaphores fake_wait_sem = &TimelineStub::wait_sem;
        const auto dummy_dev = reinterpret_cast<VkDevice>(uintptr_t(0x1234));
        const VkSemaphore dummy_sem = (VkSemaphore)(uintptr_t(0x5678));

        // Hook validation.
        {
            engine_ddi::DeviceContext c;
            check(engine_ddi::set_submission_timeline_hooks(nullptr, dummy_dev, fake_get_val, fake_wait_sem) ==
                      E_INVALIDARG,
                  "ABI 1.16 timeline hooks: null context refused");
            check(engine_ddi::set_submission_timeline_hooks(&c, dummy_dev, fake_get_val, nullptr) == E_INVALIDARG &&
                      engine_ddi::set_submission_timeline_hooks(&c, VK_NULL_HANDLE, fake_get_val, fake_wait_sem) ==
                          E_INVALIDARG,
                  "ABI 1.16 timeline hooks: incomplete hook set refused");
            check(engine_ddi::set_submission_timeline_hooks(&c, dummy_dev, fake_get_val, fake_wait_sem) == S_OK &&
                      c.timeline_vk_device == dummy_dev && c.timeline_get_value == fake_get_val &&
                      c.timeline_wait == fake_wait_sem,
                  "ABI 1.16 timeline hooks: complete hook set accepted");
            check(engine_ddi::set_submission_timeline_hooks(&c, VK_NULL_HANDLE, nullptr, nullptr) == S_OK &&
                      c.timeline_vk_device == VK_NULL_HANDLE && c.timeline_get_value == nullptr &&
                      c.timeline_wait == nullptr,
                  "ABI 1.16 timeline hooks: all-null clear accepted");
            c.queue_mask = 1;
            check(engine_ddi::set_submission_timeline_hooks(&c, dummy_dev, fake_get_val, fake_wait_sem) == E_INVALIDARG,
                  "ABI 1.16 timeline hooks: refused once queues exist");
            c.queue_mask = 0;
            engine_ddi::EngineQueue reserved{};
            c.queues[3] = &reserved;
            check(engine_ddi::set_submission_timeline_hooks(&c, dummy_dev, fake_get_val, fake_wait_sem) == E_INVALIDARG,
                  "ABI 1.16 timeline hooks: refused while any queue slot is reserved");
            c.queues[3] = nullptr;
        }

        // Non-zero initial timeline (reused VkQueue at initial_value=40) + two-phase retirement with q->fence == nullptr.
        {
            TimelineStub::val = 40;
            TimelineStub::res = VK_SUCCESS;
            TimelineStub::reads = 0;
            TimelineStub::q = nullptr;
            Shell shell{};
            engine_ddi::DeviceContext ctx;
            ctx.hooks = {sizeof(engine_ddi::ShellHooks), &shell, device_error, list_error, device_lost,
                         bind_table, nullptr, free_memory};
            check(engine_ddi::set_submission_timeline_hooks(&ctx, dummy_dev, fake_get_val, fake_wait_sem) == S_OK,
                  "ABI 1.16 two-phase: timeline hooks set");
            engine_ddi::ReleasePolicy rp{sizeof(rp), 1};
            check(engine_ddi::set_release_policy(&ctx, &rp) == S_OK, "ABI 1.16 two-phase: policy set");
            engine_ddi::EngineQueue q{};
            q.context = &ctx;
            q.fence = nullptr;
            q.vk_timeline = dummy_sem;
            q.id = 1;
            q.slot = 0;
            q.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            q.state.store(41ull << 1); // initial 40 + 1 submission (41) in flight
            InitializeSRWLock(&q.submit_lock);
            ctx.queues[0] = &q;
            ctx.queue_mask = 1;

            auto* n = new engine_ddi::PendingRelease{};
            n->payload.has_memory = true;
            n->payload.id = 101;
            n->payload.memory.size = sizeof(engine_ddi::ImportedMemory);
            ctx.release(n);
            const bool recorded = ctx.pending.load() == 1 && !shell.freed;
            q.state.store(42ull << 1); // second submission racing destroy
            TimelineStub::val = 41;    // phase 1 retires
            ctx.process_retired();
            const bool held = ctx.pending.load() == 1 && !shell.freed;
            TimelineStub::val = 42;    // phase 2 retires
            ctx.process_retired();
            check(recorded && held && !ctx.pending.load() && shell.freed == 1 && !shell.errors,
                  "ABI 1.16 two-phase (fence=null, initial=40): held across phase 2 then freed (recorded %u, held %u, freed %u)",
                  unsigned(recorded), unsigned(held), shell.freed);
        }

        // in_ddi wait racing slot reuse on ABI 1.16 timeline: completed=0 stays stuck, completed=1 retires cleanly.
        for (unsigned completed = 0; completed < 2; ++completed) {
            TimelineStub::val = 41;
            TimelineStub::res = VK_SUCCESS;
            TimelineStub::reads = 0;
            TimelineStub::reuse_advance = (completed != 0);
            Shell shell{};
            engine_ddi::DeviceContext ctx;
            ctx.hooks = {sizeof(engine_ddi::ShellHooks), &shell, device_error, list_error, device_lost,
                         bind_table, nullptr, free_memory};
            ctx.in_ddi_bound_ms = 5;
            engine_ddi::set_submission_timeline_hooks(&ctx, dummy_dev, fake_get_val, fake_wait_sem);
            engine_ddi::EngineQueue q{};
            q.context = &ctx;
            q.fence = nullptr;
            q.vk_timeline = dummy_sem;
            q.id = 1;
            q.slot = 0;
            q.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            q.state.store(42ull << 1);
            InitializeSRWLock(&q.submit_lock);
            ctx.queues[0] = &q;
            ctx.queue_mask = 1;
            TimelineStub::q = &q;

            auto* n = new engine_ddi::PendingRelease{};
            n->payload.has_memory = true;
            n->payload.in_ddi = true;
            n->payload.id = 200 + completed;
            n->payload.memory.size = sizeof(engine_ddi::ImportedMemory);
            ctx.release(n);
            TimelineStub::q = nullptr;
            TimelineStub::val = 1000; // replacement queue's later progress must not free unproven old work
            ctx.process_retired();
            check(shell.freed == completed && ctx.releases.stuck() == (completed ? 0u : 1u) && !shell.errors,
                  "ABI 1.16 in_ddi slot reuse arm %u (fence=null): freed %u, stuck %zu",
                  completed, shell.freed, ctx.releases.stuck());
        }

        // VK_ERROR_DEVICE_LOST on vkGetSemaphoreCounterValue maps to kFenceRemoved (node stuck, never freed).
        {
            TimelineStub::val = 999;
            TimelineStub::res = VK_ERROR_DEVICE_LOST;
            TimelineStub::reads = 0;
            TimelineStub::q = nullptr;
            Shell shell{};
            engine_ddi::DeviceContext ctx;
            ctx.hooks = {sizeof(engine_ddi::ShellHooks), &shell, device_error, list_error, device_lost,
                         bind_table, nullptr, free_memory};
            engine_ddi::set_submission_timeline_hooks(&ctx, dummy_dev, fake_get_val, fake_wait_sem);
            engine_ddi::EngineQueue q{};
            q.context = &ctx;
            q.fence = nullptr;
            q.vk_timeline = dummy_sem;
            q.id = 1;
            q.slot = 0;
            q.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            q.state.store(10ull << 1);
            InitializeSRWLock(&q.submit_lock);
            ctx.queues[0] = &q;
            ctx.queue_mask = 1;

            auto* n = new engine_ddi::PendingRelease{};
            n->payload.has_memory = true;
            n->payload.id = 301;
            n->payload.memory.size = sizeof(engine_ddi::ImportedMemory);
            ctx.release(n);
            ctx.process_retired();
            check(ctx.pending.load() == 1 && ctx.releases.stuck() == 1 && !shell.freed,
                  "ABI 1.16 device lost: VK_ERROR_DEVICE_LOST marks release stuck and keeps memory owned");
        }

        // Fail one in_ddi read: the snapshot (1), the pin (2) or the first poll (3). Zero is the control.
        // After the failure the stub reports completion. A lost device must still keep the memory.
        for (unsigned fail_at = 0; fail_at <= 3; ++fail_at) {
            static unsigned failed_read;
            failed_read = fail_at;
            TimelineStub::reads = 0;
            struct FailOnce {
                static VkResult VKAPI_CALL get(VkDevice, VkSemaphore, uint64_t* value) {
                    const unsigned read = ++TimelineStub::reads;
                    if (read == failed_read) return VK_ERROR_DEVICE_LOST;
                    *value = read >= 3 || (failed_read && read > failed_read) ? 1 : 0;
                    return VK_SUCCESS;
                }
            };
            Fixture f;
            auto& ctx = f.context;
            ctx.timeline_vk_device = dummy_dev;
            ctx.timeline_get_value = &FailOnce::get;
            ctx.timeline_wait = fake_wait_sem;
            ctx.in_ddi_bound_ms = 500;
            f.queue.fence = nullptr;
            f.queue.vk_timeline = dummy_sem;
            f.submit(); // mark 1
            auto* n = f.node(true);
            ctx.release(n);
            const unsigned held = fail_at ? 1u : 0u;
            const auto expected = [&] {
                return ctx.releases.stuck() == held && ctx.releases.pending() == held &&
                       ctx.pending.load() == held && ctx.live.load() == held && ctx.releases_recorded.load() == held &&
                       ctx.releases_run.load() == 1u - held && f.shell.freed == 1u - held && !f.shell.errors;
            };
            const bool at_return = expected() && TimelineStub::reads == (fail_at ? fail_at : 3u);
            ctx.process_retired();
            check(at_return && expected(),
                  "ABI 1.16 in_ddi: failed read %u (0 = success), reads %u, stuck %zu, pending %u, live %u, freed %u",
                  fail_at, TimelineStub::reads, ctx.releases.stuck(), ctx.pending.load(), ctx.live.load(), f.shell.freed);
            // Discard the fixture's only node if it is still linked. No shell allocation backs it.
            if (ctx.releases.pending()) {
                ctx.releases = {};
                delete n;
            }
        }

        // Multi-chunk race (BLOCKER #1): snapshot while state bit 0 is set records kMarkUnsettled; chunk 1
        // completing (done = 51) MUST NOT retire the release while chunk 2 (52) is still running. Once bit 0
        // clears with final value 52, process_retired resolves kMarkUnsettled -> 52 and frees only when done >= 52.
        {
            TimelineStub::val = 50;
            TimelineStub::res = VK_SUCCESS;
            TimelineStub::reads = 0;
            TimelineStub::q = nullptr;
            Shell shell{};
            engine_ddi::DeviceContext ctx;
            ctx.hooks = {sizeof(engine_ddi::ShellHooks), &shell, device_error, list_error, device_lost,
                         bind_table, nullptr, free_memory};
            engine_ddi::set_submission_timeline_hooks(&ctx, dummy_dev, fake_get_val, fake_wait_sem);
            engine_ddi::EngineQueue q{};
            q.context = &ctx;
            q.fence = nullptr;
            q.vk_timeline = dummy_sem;
            q.id = 1;
            q.slot = 0;
            q.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            q.state.store((50ull << 1) | 1u); // multi-chunk submit (51, 52) in flight
            InitializeSRWLock(&q.submit_lock);
            ctx.queues[0] = &q;
            ctx.queue_mask = 1;

            auto* n = new engine_ddi::PendingRelease{};
            n->payload.has_memory = true;
            n->payload.id = 401;
            n->payload.memory.size = sizeof(engine_ddi::ImportedMemory);
            ctx.release(n);
            const bool marked_unsettled = ctx.pending.load() == 1 && n->marks[0] == engine_ddi::kMarkUnsettled;
            // Chunk 1 finishes (51), but bit 0 is still set because chunk 2 (52) is still in flight.
            TimelineStub::val = 51;
            ctx.process_retired();
            const bool held_on_chunk1 = ctx.pending.load() == 1 && !shell.freed;
            // Multi-chunk submit completes and records final timeline value 52 (bit 0 cleared).
            q.state.store(52ull << 1);
            ctx.process_retired();
            const bool resolved_still_held =
                ctx.pending.load() == 1 && !shell.freed && n->marks[0] == 52ull;
            // Chunk 2 finishes (52) -> now safe to free.
            TimelineStub::val = 52;
            ctx.process_retired();
            check(marked_unsettled && held_on_chunk1 && resolved_still_held && !ctx.pending.load() &&
                      shell.freed == 1 && !shell.errors,
                  "ABI 1.16 multi-chunk race: kMarkUnsettled prevents premature retirement on chunk 1 (%u/%u/%u/%u)",
                  unsigned(marked_unsettled), unsigned(held_on_chunk1), unsigned(resolved_still_held), shell.freed);
        }

        // in_ddi wait with kMarkUnsettled: settles when bit 0 clears to 52, does NOT retire early at chunk 1 (51).
        {
            struct StepHelper {
                static uint32_t& step() {
                    static uint32_t v = 0;
                    return v;
                }
                static engine_ddi::EngineQueue*& sq() {
                    static engine_ddi::EngineQueue* q = nullptr;
                    return q;
                }
                static VkResult VKAPI_CALL get_step(VkDevice, VkSemaphore, uint64_t* out) {
                    const uint32_t n = ++step();
                    if (n == 2) TimelineStub::val = 51; // chunk 1 done while bit 0 still set
                    else if (n == 3 && sq()) sq()->state.store(52ull << 1); // submit settles at 52
                    else if (n >= 4) TimelineStub::val = 52; // chunk 2 done
                    *out = TimelineStub::val;
                    return VK_SUCCESS;
                }
            };
            StepHelper::step() = 0;
            StepHelper::sq() = nullptr;
            TimelineStub::val = 50;
            TimelineStub::res = VK_SUCCESS;
            Shell shell{};
            engine_ddi::DeviceContext ctx;
            ctx.hooks = {sizeof(engine_ddi::ShellHooks), &shell, device_error, list_error, device_lost,
                         bind_table, nullptr, free_memory};
            ctx.in_ddi_bound_ms = 50;
            engine_ddi::set_submission_timeline_hooks(&ctx, dummy_dev, &StepHelper::get_step, fake_wait_sem);
            engine_ddi::EngineQueue q{};
            q.context = &ctx;
            q.fence = nullptr;
            q.vk_timeline = dummy_sem;
            q.id = 1;
            q.slot = 0;
            q.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            q.state.store((50ull << 1) | 1u);
            InitializeSRWLock(&q.submit_lock);
            ctx.queues[0] = &q;
            ctx.queue_mask = 1;
            StepHelper::sq() = &q;

            auto* n = new engine_ddi::PendingRelease{};
            n->payload.has_memory = true;
            n->payload.in_ddi = true;
            n->payload.id = 402;
            n->payload.memory.size = sizeof(engine_ddi::ImportedMemory);
            ctx.release(n);
            StepHelper::sq() = nullptr;
            check(StepHelper::step() >= 4 && !ctx.pending.load() && shell.freed == 1 && !shell.errors,
                  "ABI 1.16 in_ddi kMarkUnsettled: waited past chunk 1 until settled mark 52 retired (step=%u, freed=%u)",
                  StepHelper::step(), shell.freed);
        }

        // ReleaseQueue::resolve_unsettled + queue_destroyed: settled queue retires cleanly; unsettled stays stuck.
        {
            engine_ddi::ReleaseQueue rq;
            engine_ddi::PendingRelease a{}, b{};
            a.mask = 1;
            a.marks[0] = engine_ddi::kMarkUnsettled;
            rq.add(&a);
            rq.resolve_unsettled(0, 52);
            rq.queue_destroyed(0, 52);
            check(!a.stuck && a.mask == 0, "ABI 1.16 queue_destroyed after resolve_unsettled(52): clean");

            b.mask = 1;
            b.marks[0] = engine_ddi::kMarkUnsettled;
            rq.add(&b);
            rq.queue_destroyed(0, 100); // bit 0 was still set -> resolve_unsettled not called -> must be stuck
            check(b.stuck && b.mask == 0, "ABI 1.16 queue_destroyed while still unsettled: marked stuck");
        }
    }

    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
