/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// engine-ddi internals shared by its translation units. Not part of the boundary (engine-ddi.h is).
#pragma once
#include "engine-ddi.h"
#include "../../dxvk/runtime-domain.h"
#include "shared-resource.h"
#include "surface-layout.h"
#include "../present-copy-sync.h"
#include "../srw-lock.h"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace engine_ddi {

// One line on the AMDGPU_WDDM_LOG sink (stdio-log.h: nothing, stderr or a file), prefixed "engine-ddi: ".
void log_line(const char* format, ...) noexcept;
// True when log_line has an active sink (the recording file or lab trace mode 2), so budgets are spent only when read.
bool log_line_active() noexcept;
// A refusal: the same line, also on the debugger's output. A game's stderr goes nowhere, and refusals are rare.
void log_refusal(const char* format, ...) noexcept;
// The refusal line of create_heap_and_resource when the shell refused its memory request with hr (BD-101). It prints
// the request as the shell received it (byte size, alignment, request flags and the DDI heap flags), so that it
// agrees with the shell's "heap import refused" line of the same call (BD-430). Returns what snprintf returns.
int memory_refusal_text(char* out, size_t size, HRESULT hr, const MemoryRequest& request) noexcept;
// The refusal line of a root signature that its serialization or the engine refused with hr (root-signature.cpp).
// The runtime sees only an admitted code (admitted_create_failure), so the line gives the real code and the
// description as the runtime passed it: the version (1.1 for D3D12DDI_ROOT_SIGNATURE_0013, 1.2 for
// D3D12DDI_ROOT_SIGNATURE_0100), the flags, the number of parameters of each type, the root cost in DWORDs and the
// number of static samplers. A local root signature gets no root cost, because its limit is the size of a shader
// record. A null description gives "no description". The longest line is shorter than 400 characters. Returns what
// snprintf returns.
int root_signature_refusal_text(char* out, size_t size, HRESULT hr, const D3D12DDI_ROOT_SIGNATURE_0013* desc) noexcept;
#if defined(D3D12DDI_BUILD_VERSION_0119)
int root_signature_refusal_text(char* out, size_t size, HRESULT hr, const D3D12DDI_ROOT_SIGNATURE_0100* desc) noexcept;
#endif
// The adapter's device-dependent surface layout table (caps.cpp, engine ABI 1.12, V16).
const SurfaceLayoutTable* adapter_surface_layouts(const AdapterCaps* caps) noexcept;

// Diagnostic lines written once a process, through log_refusal. first() is true for its first caller only; once
// it was, done() and first() cost one relaxed load. Constant-initialized: a namespace-scope instance needs no guard.
class LogOnce {
public:
    constexpr LogOnce() noexcept = default;
    bool done() const noexcept { return done_.load(std::memory_order_relaxed); }
    bool first() noexcept { return !done() && !done_.exchange(true, std::memory_order_relaxed); }

private:
    std::atomic<bool> done_{false};
};

// A set of DXGI_FORMAT values, lock-free: each value below 256 on its own, every larger one as a single member.
// For lines written once per format and for engine answers kept per format. Constant-initialized, as LogOnce.
class FormatSet {
public:
    constexpr FormatSet() noexcept = default;
    bool contains(uint32_t value) const noexcept {
        return (words_[word(value)].load(std::memory_order_relaxed) & bit(value)) != 0;
    }
    // True when value was not a member yet: for each value, its first caller.
    bool insert(uint32_t value) noexcept {
        return !contains(value) &&
               !(words_[word(value)].fetch_or(bit(value), std::memory_order_relaxed) & bit(value));
    }

private:
    static constexpr uint32_t word(uint32_t value) noexcept { return value < 256 ? value / 64 : 4; }
    static constexpr uint64_t bit(uint32_t value) noexcept { return uint64_t{1} << (value < 256 ? value % 64 : 0); }
    std::atomic<uint64_t> words_[5]{};
};

// A value-initialized T on the heap, or null. Written out rather than new (std::nothrow) T{}, whose value
// initialization /analyze models before the null check (C28182).
template <class T, class... A> T* make_new(A&&... args) noexcept {
    void* p = ::operator new(sizeof(T), std::nothrow);
    return p ? new (p) T{std::forward<A>(args)...} : nullptr;
}

// Room for count trivial T: N inline (no allocation), more on the heap. For the arrays the hot slots translate on
// every call (resource_barrier, execute_command_lists); a std::vector there cost an operator new and a delete per
// call (session 246: ~0.26 ms per frame of ResourceBarrier at preset LOW). The elements start uninitialized.
template <class T, size_t N> class InlineArray {
    static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>);
    T inline_[N];
    T* heap_ = nullptr;

public:
    InlineArray() noexcept {}
    InlineArray(const InlineArray&) = delete;
    InlineArray& operator=(const InlineArray&) = delete;
    ~InlineArray() { ::operator delete(heap_); }
    // Room for count elements, once, before data(): false when count needs the heap and the heap has none.
    bool reserve(size_t count) noexcept {
        if (count <= N) return true;
        if (count > SIZE_MAX / sizeof(T)) return false;
        heap_ = static_cast<T*>(::operator new(count * sizeof(T), std::nothrow));
        return heap_ != nullptr;
    }
    T* data() noexcept { return heap_ ? heap_ : inline_; }
};

// ---- Release sequence (engine-ddi.h, "Release sequence of heap memory") -----------------------------------------
// Engine queues of one device, at most (63 application queues + 1 reserved slot for the
// private internal initialization queue). Public create_engine_queue refuses more than
// kMaxAppEngineQueues with E_OUTOFMEMORY so a device full of application queues always keeps
// kInitQueueSlot free for lazy initialization; the engine's own limit is below this
// (16 VkQueues per family, three families).
inline constexpr uint32_t kMaxEngineQueues = 64;
inline constexpr uint32_t kInitQueueSlot = kMaxEngineQueues - 1;
inline constexpr uint32_t kMaxAppEngineQueues = kMaxEngineQueues - 1;
// GetCompletedValue of a fence whose device is removed. It never proves that work has retired.
inline constexpr uint64_t kFenceRemoved = UINT64_MAX;
// Sentinel mark for an ABI 1.16 fused submission timeline whose submit has bit 0 set (in-flight multi-chunk
// submit or failed query): the final timeline value is unknown until bit 0 clears, so no partial chunk completion
// may retire the release prematurely.
inline constexpr uint64_t kMarkUnsettled = UINT64_MAX - 1;
// Maximum timeline counter value representable in EngineQueue::state bits 63..1 without losing bit 63.
inline constexpr uint64_t kMaxTimelineValue = (uint64_t{1} << 63) - 1;

// What one heap's final release hands back: engine objects in release order (step 2), then the shell's memory
// (step 3). id is diagnostic.
struct ReleasePayload {
    IUnknown* objects[3];
    bool has_memory;
    ImportedMemory memory;
    uint64_t id;
    // The memory of a linear primary: the shell may release it only inside the destroy that ends it, so
    // that destroy waits for retirement, within in_ddi_bound_ms, instead of recording the release at once.
    bool in_ddi = false;
    // Borrowed memory (Backing::adopted, BD-075): an allocation that the runtime opened. Its release is in_ddi too,
    // and each one writes a log line (borrowed_release_line, context.cpp).
    bool borrowed = false;
    // Slab suballocations require the same two-phase GPU retirement as Backing memory before their range is reused.
    bool two_phase_retire = false;
    // Optional post-retirement callback run after objects->Release() and free_memory (outside all context locks).
    void (*on_retired)(void* ctx) noexcept = nullptr;
    void* on_retired_ctx = nullptr;
};

// One pending release. It is allocated together with the heap it belongs to, while creation can still fail, so
// that recording a release needs no allocation: tracking can never fail and turn into permission to free.
struct PendingRelease {
    ReleasePayload payload;
    uint64_t mask;                              // queue slots that hold a mark
    uint64_t marks[kMaxEngineQueues];           // the value each slot's retirement fence must reach
    bool stuck;                                 // retirement can never be proven: pending for the device's life
    PendingRelease* next;
    // Two-phase retirement (set_release_policy). phase 1: the marks of the destroy's own snapshot; phase 2:
    // the marks re-recorded once those were reached. Without the policy a release stays at phase 0 and its
    // one snapshot decides, as before. The two counts and the times are for the log line only.
    uint32_t phase;
    uint32_t queues[2];                         // slots that held a mark in each phase
    uint64_t snapshot_qpc[2];
    uint64_t destroy_qpc;                       // the destroy of a borrowed release, for its log line only
};

// Pending releases of one device, an intrusive list: no call allocates. Not thread-safe: the owner holds its lock
// around every call. Steps 2 and 3 run outside the lock, through run_release.
class ReleaseQueue {
public:
    void add(PendingRelease* node) noexcept;
    // Unlinks and returns (through next) every entry whose marks are all reached. completed(slot) is the slot's
    // retirement fence value. kFenceRemoved, from a removed device or for a slot without a queue, makes the entry
    // stuck instead: the sentinel is never compared as a number.
    template <class Completed> PendingRelease* take_retired(Completed completed) noexcept {
        PendingRelease* ready = nullptr;
        PendingRelease** link = &head_;
        while (PendingRelease* n = *link) {
            bool done = !n->stuck;
            for (uint32_t s = 0; done && s < kMaxEngineQueues; ++s) {
                if (!((n->mask >> s) & 1)) continue;
                const uint64_t value = completed(s);
                if (value == kFenceRemoved) {
                    n->stuck = true;
                    done = false;
                } else if (n->marks[s] == kMarkUnsettled || value < n->marks[s]) {
                    done = false;
                }
            }
            if (done) {
                *link = n->next;
                n->next = ready;
                ready = n;
                --count_;
            } else {
                link = &n->next;
            }
        }
        return ready;
    }
    // Replaces kMarkUnsettled marks on slot once the queue's state bit 0 has cleared and its settled mark is known.
    void resolve_unsettled(uint32_t slot, uint64_t mark) noexcept;
    // A queue is gone after its final Release. Marks on its slot are satisfied if final_completed reaches them;
    // otherwise, or if final_completed is kFenceRemoved, their entries are stuck for good. The slot is then free.
    void queue_destroyed(uint32_t slot, uint64_t final_completed) noexcept;
    size_t pending() const noexcept { return count_; }
    size_t stuck() const noexcept;

private:
    PendingRelease* head_ = nullptr;
    size_t count_ = 0;
};

// Steps 2 and 3 for one payload, on the calling DDI thread: releases the engine objects, then calls free_memory
// once if there is memory, and reports a failure through report_device_error. Returns free_memory's result
// (S_OK when there is no memory).
HRESULT run_release(const ShellHooks& hooks, const ReleasePayload& payload, bool deferred = false) noexcept;

// Harness observation of the release sequence. Null in the native build.
struct ReleaseEvent {
    uint64_t id;
    DWORD thread;
    bool had_memory;
    bool deferred;                              // false: ran inside the destroy; true: at a later DDI call
    HRESULT free_result;
};
using ReleaseObserver = void (*)(void* user, const ReleaseEvent* event);

// ---- Device context and queues ----------------------------------------------------------------------------------
struct QueueHistoryRing;                        // markers.cpp: per-queue WDDM2 history buffer ring (BD-506)
struct CommandListMarkers;                      // markers.cpp: per-list timestamp query chunks and sequence list
struct MarkerChunkPool;                         // markers.cpp: device-wide pool of retired timestamp query chunks
struct EngineQueue {
    DeviceContext* context;
    ID3D12CommandQueue* queue;
    ID3D12Fence* fence;                         // legacy retirement fence (null when vk_timeline is active)
    VkSemaphore vk_timeline = VK_NULL_HANDLE;   // ABI 1.16 borrowed engine submission timeline semaphore
    uint64_t id;
    uint32_t slot;                              // index in DeviceContext::queues
    D3D12_COMMAND_LIST_TYPE type;
    // Submission state in one word, so that a snapshot reads it coherently: bits 63..1 hold the last value
    // signalled on fence, bit 0 is set while work has been submitted that no successful signal covers yet.
    std::atomic<uint64_t> state;
    std::atomic<uint64_t> last_done;            // the largest retirement fence value read so far (observed_value)
    SRWLOCK submit_lock;                        // keeps ExecuteCommandLists and its Signal together
    uint64_t init_waited;                       // the init_fence value this queue last waited for; submit_lock
    std::atomic<bool> closing{false};           // destroy has begun: marks teardown for ABI timeline queries; release/acquire
    QueueHistoryRing* history = nullptr;        // BD-506: lazily created on first marked submission; submit_lock
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
    std::atomic<uint64_t> harness_completed;    // nonzero: returned instead of the fence value
    std::atomic<bool> harness_fail_signal;      // the next retirement Signal is skipped and fails
#endif
};
// The retirement fence value of a queue (a retirement point of the engine, V8).
uint64_t completed_value(EngineQueue* queue) noexcept;
// completed_value() plus a logged check that the value neither goes back nor passes the queue's last signal.
uint64_t observed_value(EngineQueue* queue) noexcept;
// Completes retirement tracking after an engine queue submission (ExecuteCommandLists,
// ExecuteCommandListsWithMarkers, UpdateTileMappings, or CopyTileMappings). On ABI 1.16 queues
// (q->vk_timeline != VK_NULL_HANDLE), queries the fused submission timeline state without issuing
// a second Vulkan submit; on legacy queues, signals q->fence with signalled + 1.
// The caller holds submit_lock and has already set state bit 0 before invoking the engine submission.
HRESULT complete_submit_locked(EngineQueue* queue, uint64_t signalled, uint64_t* out_value = nullptr) noexcept;
// Submits lists on the queue followed by retirement tracking (queue.cpp). The caller holds submit_lock.
HRESULT submit_locked(EngineQueue* queue, UINT count, ID3D12CommandList* const* lists,
                      uint64_t* out_value = nullptr) noexcept;

struct ResourceRecord;
struct Replay;                                  // replay.h: deferred command-list replay
struct PsoAsync;                                // pso-async.h: the pipeline compile pool's per-device state
struct PsoJob;
struct SlabPool;                                // slab-pool.h: private committed slab suballocator
struct SlabSuballoc;
inline constexpr uint32_t kMaxReplayRings = 16;

// The retire policy's decision at a submission's retirement point (set_retire_policy): true leaves the pending
// releases to the resource DDIs. Never with the hand-off off, nothing pending, the backlog bound reached, or the
// age bound passed since the last resource DDI's pass (resource_tick 0: none yet). Ticks are GetTickCount64.
inline bool retire_defers(bool handoff, uint32_t pending, uint32_t backlog_bound, uint64_t now, uint64_t resource_tick,
                          uint32_t age_bound_ms) noexcept {
    if (!handoff || !pending || pending >= backlog_bound || !resource_tick) return false;
    return now >= resource_tick && now - resource_tick < age_bound_ms;
}

// The legacy initial resource state a barrier layout of a create names (resources.cpp, initial_layout). The DDI
// has five layouts the API does not, all of them above VIDEO_QUEUE_COMMON, the last layout the two share
// (H:10629-10635), and each of the five names the legacy state the runtime created the resource with:
//   - S_OK and *state for one of those five;
//   - S_FALSE for a layout the API has as well, which the create hands to the engine as an API layout of the same
//     value (the range resources.cpp sweeps pair by pair in kBarrierLayouts);
//   - E_INVALIDARG for a value the DDI does not define at all.
// UNDEFINED is 0xffffffff and is a value both sides have, so it belongs to S_FALSE and not to the range test.
// This is a pure rule with no device in it, so native-policy-test holds it value by value.
inline HRESULT legacy_initial_state(D3D12DDI_BARRIER_LAYOUT layout, D3D12_RESOURCE_STATES* state) noexcept {
    if (layout == D3D12DDI_BARRIER_LAYOUT_UNDEFINED ||
        static_cast<uint32_t>(layout) <= static_cast<uint32_t>(D3D12DDI_BARRIER_LAYOUT_VIDEO_QUEUE_COMMON))
        return S_FALSE;
    switch (layout) {
    // One past the last shared layout, and the only DDI-only layout that is not a 0x80000000 special: a legacy
    // create with D3D12_RESOURCE_STATE_GENERIC_READ. The barrier path maps the same value to the API's
    // queue-agnostic GENERIC_READ layout (resources.cpp, api_barrier_layout), which the engine turns back into
    // this state (vkd3d-1.3-src libs/vkd3d/device.c, vkd3d_barrier_layout_to_resource_state).
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE:
        *state = D3D12_RESOURCE_STATE_GENERIC_READ;
        return S_OK;
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_SOURCE:
        *state = D3D12_RESOURCE_STATE_COPY_SOURCE;
        return S_OK;
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST:
        *state = D3D12_RESOURCE_STATE_COPY_DEST;
        return S_OK;
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_SHADER_RESOURCE:
        *state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        return S_OK;
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_PIXEL_SHADER_RESOURCE:
        *state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        return S_OK;
    default:
        return E_INVALIDARG;
    }
}

// Maps a create's D3D12DDI_BARRIER_LAYOUT (legacy DDI-only or 0088 shared layout) to the D3D12_RESOURCE_STATES
// the committed resource starts in. Returns false for D3D12DDI_BARRIER_LAYOUT_UNDEFINED (no defined initial
// layout; caller must transition from UNDEFINED) or an unrecognised value.
inline bool initial_layout_to_resource_state(D3D12DDI_BARRIER_LAYOUT layout, D3D12_RESOURCE_STATES* out) noexcept {
    if (!out) return false;
    D3D12_RESOURCE_STATES legacy = D3D12_RESOURCE_STATE_COMMON;
    const HRESULT hr = legacy_initial_state(layout, &legacy);
    if (hr == S_OK) {
        *out = legacy;
        return true;
    }
    if (FAILED(hr) || layout == D3D12DDI_BARRIER_LAYOUT_UNDEFINED) return false;
    switch (layout) {
    case D3D12DDI_BARRIER_LAYOUT_COMMON:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON:
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COMMON:
    case D3D12DDI_BARRIER_LAYOUT_VIDEO_QUEUE_COMMON:
        *out = D3D12_RESOURCE_STATE_COMMON;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_GENERIC_READ:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ:
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_GENERIC_READ:
        *out = D3D12_RESOURCE_STATE_GENERIC_READ;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET:
        *out = D3D12_RESOURCE_STATE_RENDER_TARGET;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_UNORDERED_ACCESS:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_UNORDERED_ACCESS:
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_UNORDERED_ACCESS:
        *out = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE:
        *out = D3D12_RESOURCE_STATE_DEPTH_WRITE;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_READ:
        *out = D3D12_RESOURCE_STATE_DEPTH_READ;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE:
        *out = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE:
        *out = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_COPY_SOURCE:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_SOURCE:
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_SOURCE:
        *out = D3D12_RESOURCE_STATE_COPY_SOURCE;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_COPY_DEST:
    case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST:
    case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_DEST:
        *out = D3D12_RESOURCE_STATE_COPY_DEST;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_RESOLVE_SOURCE:
        *out = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_RESOLVE_DEST:
        *out = D3D12_RESOURCE_STATE_RESOLVE_DEST;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_SHADING_RATE_SOURCE:
        *out = D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
        return true;
    default:
        *out = D3D12_RESOURCE_STATE_COMMON;
        return true;
    }
}

class DeviceContext {
public:
    ID3D12Device* device = nullptr;             // one reference each
    ID3D12Device4* device4 = nullptr;
    ID3D12Device5* device5 = nullptr;
    ID3D12Device7* device7 = nullptr;           // null if the engine has none: AddToStateObject answers E_NOTIMPL
    ID3D12Device8* device8 = nullptr;
    ID3D12Device10* device10 = nullptr;
    ID3D12Device12* device12 = nullptr;         // null if the engine has none: a size with castable formats is refused
    MemoryMode mode = MemoryMode::RuntimeBacked;
    ShellHooks hooks{};
    BC250_VKD3D_ENGINE_FUNCS funcs{};
    LinearAlgebraEngineFuncs linear_algebra_funcs{};
    uint32_t ddi_interface = 0;
    uint32_t ddi_version = 0;
    // Engine device reports D3D12_FEATURE_D3D12_OPTIONS5::RaytracingTier >= D3D12_RAYTRACING_TIER_1_0 at
    // create_device_context: admits SERIALIZE, DESERIALIZE, TOOLS_VISUALIZATION postbuild info,
    // VISUALIZATION_DECODE_FOR_TOOLS copy, and CheckDriverMatchingIdentifier independently of Tier 1.2 OMMs.
    bool raytracing = false;
    // set_raytracing_tier12_commands turned tier 1.2 on and the engine device's own raytracing tier is 1_2: the
    // acceleration structure slots read opacity micromap inputs and the state object slot admits
    // ALLOW_OPACITY_MICROMAPS. False until set_raytracing_tier12_commands.
    bool omm = false;
    // BD-223 R1: the shell's multiplane-overlay format rule (set_overlay_format_hook); null adds nothing.
    OverlayFormatHook overlay_format = nullptr;
    // BD-455: the shell's synchronous internal allocation capture hook (set_internal_allocation_capture_hook);
    // null invokes the body directly with zero captured allocations.
    InternalAllocationCaptureHook internal_alloc_capture = nullptr;
    void* internal_alloc_capture_ctx = nullptr;
    // BD-455: the shell's query for the allocations of an owner tag (command pools), and the context of the tag.
    AllocationTagQueryHook alloc_tag_query = nullptr;
    void* alloc_tag_ctx = nullptr;
    // BD-506: shell-provided history buffer VkDeviceMemory hooks and device-wide marker query heap pool.
    AllocateHistoryMemoryHook history_alloc = nullptr;
    FreeHistoryMemoryHook history_free = nullptr;
    void* history_ctx = nullptr;
    MarkerChunkPool* marker_pool = nullptr;
    // Engine ABI 1.16: Vulkan timeline semaphore read/wait entry points for fused queue submission retirement.
    VkDevice timeline_vk_device = VK_NULL_HANDLE;
    PFN_vkGetSemaphoreCounterValue timeline_get_value = nullptr;
    PFN_vkWaitSemaphores timeline_wait = nullptr;
    std::atomic<uint32_t> next_pool_tag{1};
    uint32_t next_alloc_tag() noexcept {
        for (;;) {
            const uint32_t t = next_pool_tag.fetch_add(1, std::memory_order_relaxed);
            if (t != 0) return t;
        }
    }
    // The engine device reports work graphs tier 1.0 (OPTIONS21; vkd3d-proton device.c,
    // d3d12_device_supports_workgraphs): the caps answer forwards it and the state object slot admits a work graph
    // (work-graphs.cpp). Set at the context's creation.
    bool work_graphs = false;
    // The engine device reports sampler feedback tier 0.9 or higher (OPTIONS7): gates L54 encode/decode resolve modes.
    bool sampler_feedback_supported = false;
    UINT increments[D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES]{};
    std::atomic<uint32_t> live{0};              // records holding references, plus pending releases
    std::atomic<uint32_t> pending{0};           // pending releases only
    std::atomic<uint64_t> next_id{1};

    SRWLOCK lock = SRWLOCK_INIT;                // guards queues, queue_mask, retirement_lost and releases
    EngineQueue* queues[kMaxEngineQueues]{};
    uint64_t queue_mask = 0;
    // A queue went away with work it could not prove retired (removed device, failed signal, fence short of its
    // last signal). Its work may still use memory released later, so every later release is stuck.
    bool retirement_lost = false;
    ReleaseQueue releases;

    // Initialization of committed render targets, depth-stencil resources, and dirty slab suballocations
    // (queue.cpp). All batches run on a single private internal DIRECT EngineQueue (init_queue), created lazily
    // under init_queue_lock outside init_lock (never nested with init_lock, lock, or any submit_lock).
    // init_head, init_lists, and init_fence are guarded by init_lock, taken before lock and before init_queue's
    // submit_lock.
    SRWLOCK init_queue_lock = SRWLOCK_INIT;
    std::atomic<EngineQueue*> init_queue{nullptr};
    bool init_queue_unretired = false;
    SRWLOCK init_lock = SRWLOCK_INIT;
    ResourceRecord* init_head = nullptr;        // waiting for their discard/zero; intrusive through ResourceRecord
    struct InitList {
        ID3D12CommandAllocator* allocator;
        ID3D12GraphicsCommandList* list;
        uint64_t value;                         // retirement mark of the last batch on owner_id
        uint64_t owner_id = 0;                  // zero until first use or after the sender retires at close
    };
    std::vector<InitList> init_lists;           // protected by init_lock
    ID3D12Fence* init_fence = nullptr;          // signalled after each batch, on init_queue
    std::atomic<bool> init_pending{false};      // lock-free fast-check: true while init_head is non-empty or flushing
    std::atomic<uint64_t> init_value{0};        // the last value signalled on init_fence
    std::atomic<HRESULT> init_failure{S_OK};    // first batch failure; no later batch or application submission

    // Shell callback for deferred VidMm eviction of retired dedicated RT/DS temporary init pins
    // (set_residency_evict_hook), plus device-level lock and epoch for BackingInitPin state.
    ResidencyEvictHook residency_evict = nullptr;
    void* residency_evict_cookie = nullptr;
    SRWLOCK residency_pin_lock = SRWLOCK_INIT;
    uint32_t residency_pin_epoch = 0;

    // The empty local root signature of ray tracing pipelines (state-objects.cpp): created by the first create that
    // needs it, one reference, released with the context. Guarded by empty_local_lock, which is taken alone.
    SRWLOCK empty_local_lock = SRWLOCK_INIT;
    ID3D12RootSignature* empty_local = nullptr;

    // Cross-adapter 64KB standard-swizzle internal compute pipeline (resources.cpp): lazily compiled on first
    // StdSwizzle64KB copy on DIRECT/COMPUTE lists, released with the context. Guarded by xa_lock.
    SRWLOCK xa_lock = SRWLOCK_INIT;
    ID3D12RootSignature* xa_swizzle_rs = nullptr;
    ID3D12PipelineState* xa_swizzle_pso = nullptr;

    uint32_t in_ddi_bound_ms = 2000;            // ReleasePayload::in_ddi; changed by the harness only
    ReleaseObserver observer = nullptr;         // harness only
    void* observer_user = nullptr;

    // The device identity (set_device_identity, BD-373): written before the context is used on another thread,
    // read only after, by the ENGINE LAYOUT open (shared-resource.h). Not known until the shell sets it.
    OpenerIdentity identity{};
    // The release policy (set_release_policy): written before the context is used on another thread, read
    // only after. The counters are diagnostic (the log line at powers of two).
    bool release_two_phase = false;
    std::atomic<uint64_t> releases_recorded{0};  // releases that took a first-phase snapshot
    std::atomic<uint64_t> releases_second{0};    // releases that reached a second phase
    std::atomic<uint64_t> releases_run{0};       // releases whose memory went back to the shell
    std::atomic<uint64_t> releases_owner_expired{0}; // retained linear owners after their DDI ended
    // The retire policy (set_retire_policy): written before the context is used on another thread, read only after.
    bool retire_handoff = false;
    uint32_t retire_backlog_bound = 0;
    uint32_t retire_age_bound_ms = 0;
    // GetTickCount64 at the last resource DDI's pass; stored only when it changes, so that resource DDIs on many
    // threads do not write one cache line on every call.
    std::atomic<uint64_t> retire_resource_tick{0};
    // BD-133: the bytes of every Present copy surface of this device, live or kept, against
    // native12::kPresentCopyDeviceBytes (resources.cpp, make_present_copy).
    std::atomic<uint64_t> present_copy_bytes{0};
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
    std::atomic<uint64_t> retire_deferred{0};   // submission passes left to the resource DDIs
#endif
    // Deferred command-list replay (set_replay_policy, replay.h), null when off: written before the context is used
    // on another thread, and at teardown; read by every recording slot.
    Replay* replay = nullptr;
    // Adaptive short-list inline replay threshold (set_replay_inline_threshold): 0 disables inline fast path.
    uint32_t replay_inline_ops = 0;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    // Stage 0b lab-only null-draw ceiling (set_null_draw_ceiling): drops pure draw/dispatch ops before engine call.
    bool null_draw_ceiling = false;
#endif
    // Shadow primary backing (set_shadow_primary): OPTIMAL shadow + CopyResource on Flip / redirected-Flip present.
    bool shadow_primary_enabled = false;
    // Asynchronous pipeline compilation (set_pso_policy, pso-async.h), null when off: written by the policy call,
    // before the context is used on another thread, and at teardown; read by the pipeline slots and by the pool.
    PsoAsync* pso = nullptr;
    // Private committed slab suballocator (set_slab_pool_policy, slab-pool.h), null when off.
    SlabPool* slab_pool = nullptr;
    // The library stores that wait for their compile (BD-158, pipelines.cpp): every library's list of pipelines and
    // every pipeline's library pointer are under this one lock of the device, not under a lock of the library. A
    // pipeline's destroy reaches its library through that pointer, and a library's destroy clears the pointers of
    // its list, so a lock inside the library record would be read by a thread whose library another thread is
    // destroying at that moment. Taken alone, never with another lock of this context held.
    SRWLOCK pending_stores = SRWLOCK_INIT;
    // The direct entry (set_direct_entry): the shell admits this context; read by every direct entry.
    std::atomic<bool> direct{false};
    // Fast-Path 1F: shell RuntimeDomain for zero-FP scoped direct entries (set_direct_domain).
    std::atomic<const bc250::umd::RuntimeDomain*> direct_domain{nullptr};
    // Device-dependent surface layouts copied from AdapterCaps (set_surface_layouts, engine ABI 1.12, V16).
    // Written once before any resource DDI runs; read only after.
    SurfaceLayoutTable surface_layouts;

    // Every report is logged with thread and time, so it can be placed between the begin and end records
    // of the entry that made it. A reported error can surface to the application at a later call.
    static long long report_time() noexcept {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        return now.QuadPart;
    }
    void report(HRESULT hr) const noexcept {
        log_line("device error reported: %08lx (thread %lu, qpc %lld)", static_cast<unsigned long>(hr),
                 GetCurrentThreadId(), report_time());
        if (hooks.report_device_error) hooks.report_device_error(hooks.shell, hr);
    }
    void report_list(D3D12DDI_HRTCOMMANDLIST list, HRESULT hr) const noexcept {
        log_line("list error reported: %08lx (thread %lu, qpc %lld)", static_cast<unsigned long>(hr),
                 GetCurrentThreadId(), report_time());
        if (hooks.report_list_error) hooks.report_list_error(hooks.shell, list, hr);
    }
    bool lost() const noexcept { return hooks.is_device_lost && hooks.is_device_lost(hooks.shell); }

    // Hands a release to the release sequence. Under the lock it takes one snapshot of every queue: a queue whose
    // retirement fence has not reached the work submitted before the call gets a mark. With no mark it runs the
    // release now, outside the lock; otherwise it records the node. Never allocates. A payload with in_ddi
    // takes the snapshot again, with the lock released in between, until no mark is left or in_ddi_bound_ms
    // have passed; after the bound the device error is reported and the node is recorded like any other.
    void release(PendingRelease* node) noexcept;
    // Runs the release sequence for everything that has retired (a retirement point). With the release
    // policy's two_phase, a node whose first-phase marks are reached has its second phase recorded here
    // instead and stays pending until those marks are reached too (set_release_policy).
    void process_retired() noexcept;
    // Records the marks of every engine queue in the node, under lock. Returns the number of slots that
    // hold one; node->stuck is set when a queue proves nothing (removed device, lost retirement).
    uint32_t snapshot_marks(PendingRelease* node) noexcept;
    // The retirement point of a submission call (execute_command_lists, update_tile_mappings, copy_tile_mappings):
    // process_retired, unless the retire policy hands it to the resource DDIs (retire_defers). Fast-checked inline
    // so steady-state submissions with zero pending releases avoid a cross-TU call.
    void retire_after_submit_slow(uint32_t waiting) noexcept;
    void retire_after_submit() noexcept {
        const uint32_t waiting = pending.load(std::memory_order_acquire);
        if (waiting) retire_after_submit_slow(waiting);
    }
    // The retirement point of pfnCreateHeapAndResource and pfnDestroyHeapAndResource: optionally reaps matured
    // replay-deferred releases, notes the time for the policy's age bound, then runs process_retired.
    void retire_at_resource(bool reap_replay = true) noexcept;
    void notify(const ReleasePayload& payload, bool deferred, HRESULT free_result) const noexcept;
};

// The resolver installed by fill_device_core / fill_command_list.
DeviceContext* resolve(D3D12DDI_HDEVICE device) noexcept;

// ---- Records ------------------------------------------------------------------------------------------------------
template <class R> R* record_of(void* storage, Tag tag) noexcept {
    auto* r = static_cast<R*>(storage);
    return (r && r->h.tag == tag) ? r : nullptr;
}
template <class R> R* record_of(void* storage, Tag tag, const DeviceContext* device) noexcept {
    R* r = record_of<R>(storage, tag);
    return (r && r->h.device == device) ? r : nullptr;
}
inline void poison(RecordHeader& h) noexcept {
    h.tag = Tag::Poisoned;
    h.engine = nullptr;
    h.device = nullptr;
}
inline void release_engine(RecordHeader& h) noexcept {
    if (h.engine) h.engine->Release();
    h.engine = nullptr;
}

// Temporary residency protection for a dedicated committed RT/DS backing while its initial DiscardResource
// batch is queued or in flight on DeviceContext::init_queue. Never modifies Backing::refs (preserving in_ddi
// linear primary destroy). Zero steady-state lock or allocation once active_or_deferred becomes false.
struct BackingInitPin {
    std::atomic<uint32_t> refs{2};              // 1 for Backing::init_pin + 1 for the init lifecycle
    std::atomic<bool> active_or_deferred{true}; // lock-free fast-check in resolve_residency_batch
    DeviceContext* context = nullptr;
    D3DKMT_HANDLE allocation = 0;
    // Guarded by context->residency_pin_lock (never nested with pool->residency_lock, init_lock, or c->lock):
    bool backing_alive = true;
    bool init_active = true;
    uint32_t deferred_evicts = 0;
    uint32_t residency_in_flight = 0;
    // Pre-allocated at committed RT/DS creation so flush_initializations never allocates.
    PendingRelease* gpu_node = nullptr;
};
void backing_init_pin_release(BackingInitPin* pin) noexcept;
void backing_init_unpin_retired(void* ctx) noexcept;
void backing_release_init_gpu_pin(DeviceContext* c, BackingInitPin* pin, PendingRelease* node,
                                  bool submitted) noexcept;

// Heap memory shared by a heap record and the resources placed in it. engine-ddi's own allocation, not runtime
// storage, because resources can outlive the heap record that created it.
struct Backing {
    std::atomic<uint32_t> refs;
    DeviceContext* device;
    ID3D12Heap* heap;                           // one reference; MapHeap and UnmapHeap go to the engine (V10)
    D3D12DDIARG_CREATEHEAP_0001 desc;
    bool imported;
    bool dedicated;
    bool linear;                                // the memory of one linear surface: nothing else is placed on it
    bool engine_layout;                         // BD-435: ENGINE LAYOUT linear texture (BC2A + S26R): holds that image alone
    bool adopted;                               // BD-075: the allocation was opened by the runtime, not allocated
                                                //   here. The release frees the import and the address mapping and
                                                //   makes no deallocation callback (heap-import.h).
    bool placeable = false;                     // BD-454/BD-453/BD-503/BD-576: adopted heap admitting placed resources and sparse tile backing.
    bool slab = false;                          // PrivateCommittedSlabPool backing: never admits external Placed/Tile calls
    ImportedMemory memory;
    uint64_t id;
    PendingRelease* release_node;               // allocated with the backing, handed to the release sequence
    IUnknown* retained;                         // a destroyed committed resource still named by an initialization
                                                // batch: released with the heap, before it, after retirement
    IUnknown* retained_secondary = nullptr;     // linear primary paired with retained shadow behind retirement fence
    BackingInitPin* init_pin = nullptr;         // dedicated committed RT/DS temporary residency pin; null otherwise
};
Backing* new_backing(DeviceContext* c, const D3D12DDIARG_CREATEHEAP_0001& desc, ID3D12Heap* heap) noexcept;
HRESULT engine_heap_from_memory(DeviceContext* c, const D3D12_HEAP_DESC& desc, const ImportedMemory& m,
                                ID3D12Heap** heap) noexcept;
void backing_acquire(Backing* backing) noexcept;
// Drops one reference and returns the post-subtraction reference count (0 when release() was triggered).
uint32_t backing_release(Backing* backing) noexcept;

// RuntimeBacked import (engine-ddi.h, placement rules, Vulkan part). import_memory calls allocate_memory once and
// validates the result; on a validation failure it hands the memory straight back through run_release and returns
// the validation error. validate_import is the check alone.
HRESULT validate_import(const MemoryRequest& request, const ImportedMemory& memory) noexcept;
HRESULT import_memory(DeviceContext* context, const MemoryRequest& request, ImportedMemory* out) noexcept;
// BD-075: the same for an allocation the runtime opened (ShellHooks::adopt_memory). The validation is the import's,
// against the request's byte size, alignment and memory types; a validation failure hands the memory straight back
// through run_release. E_NOTIMPL when the shell serves no shared open.
HRESULT adopt_memory(DeviceContext* context, const AdoptRequest& request, ImportedMemory* out) noexcept;

struct HeapRecord {
    RecordHeader h;                             // engine: the ID3D12Heap, own reference
    Backing* backing;
    SlabSuballoc* slab_alloc = nullptr;         // non-null for PrivateCommittedSlabPool suballocated implicit heaps
};

// BD-133: a destination of a Present copy, owned by the source resource it belongs to. The surface is a linear
// image over an LB7A surface allocation this driver made for itself, which is the one kind of allocation the
// kernel present reads (present-copy.h names the kernel's checks with their file and line). A source has a pool of
// them, made at its copied presents and released in its pfnDestroyHeapAndResource, so a resize - which destroys the
// chain's resources and creates new ones - releases them all.
//   Why per source resource and not per device or per queue: a staging surface shared by two sources could be
// overwritten between the copy and the kernel present that reads it, and two sources are two different back buffers
// of the chain. Keyed to the source, a surface is written only by a present of that source.
//   Why a pool and not one: a blt-model swap chain may present the SAME back buffer again before the kernel present
// of its last copy finished. A present takes a surface of its source only when the surface's last copy completed and
// its last reader retired, both read on the CPU (present-copy-sync.h, present_copy_reuse); otherwise it makes another
// one, up to kPresentCopySurfacesPerSource a source and kPresentCopyDeviceBytes a device, and beyond that it is
// refused before anything is recorded. No copy ever waits for a present on the GPU, and nothing here rests on the
// runtime leaving a back buffer alone until its earlier present retired.
//   What orders the copy into a surface and the kernel present that reads it is slot: the surface's completion
// fence, which the present context waits for before that present and the executing queue signals after the copy
// (present-copy-sync.h, present-context.h, queue-engine.cpp). The shell writes slot; the surface is released only
// when the shell proved it idle and destroyed its fence (PresentContext::retire), and kept otherwise.
struct PresentCopySurface {
    Backing* backing;                           // one reference; the surface's memory, released with it
    ID3D12Resource* engine;                     // one reference; the linear image at offset 0 of that memory
    D3DKMT_HANDLE allocation;                   // what pfnPresent returns as BroadcastSrcAllocation
    uint32_t width, height, row_pitch;
    DXGI_FORMAT format;
    uint32_t d3dddi;                            // LB7A.Format the allocation carries
    bool kernel_blt_format;                     // the kernel's GPU present can blit that format
    uint64_t presents;                          // presents copied through it, for the log line
    uint64_t bytes;                             // its memory, counted in DeviceContext::present_copy_bytes
    PresentCopySurface* next;                   // the next surface of the same source
    native12::PresentCopySlot slot;             // its completion fence and tickets (present-copy-sync.h)
};

// Reserved: a tiled resource with no heap memory of its own (tiles.cpp maps heaps into it); backing is null.
// Opened (BD-075): a shared surface another process or another API created, over an allocation the runtime opened.
// It behaves as Committed everywhere except that it is never queued for render-target initialisation - the surface
// already holds its creator's content - and that it is never a Present source of this device.
enum class ResourceKind : uint32_t { Committed = 1, Placed = 2, Reserved = 3, Opened = 4 };
struct ResourceRecord {
    RecordHeader h;                             // engine: the ID3D12Resource
    Backing* backing;                           // one reference; null for a reserved resource
    uint64_t offset;                            // in the backing
    D3D12_RESOURCE_DESC1 desc;
    D3D12DDI_HRTRESOURCE rt;
    ResourceKind kind;
    uint32_t init_state;                        // kInitNone, kInitQueued or kInitRecorded; init_lock
    ResourceRecord* init_prev;                  // DeviceContext's initialization list while kInitQueued
    ResourceRecord* init_next;
    uint32_t linear_row_pitch;                  // bytes; 0 unless the image is the linear primary
    uint64_t linear_size;                       // the size of its backing as asked of the shell
    DXGI_FORMAT stored_from;                    // the video format desc stores (stored_format), else UNKNOWN
    // BD-133: the first surface of this resource's copy pool, null until it is presented by copying it; see
    // PresentCopySurface above. Written and read inside pfnPresent under the device's queue domain
    // (native-tables.cpp, QueueDomainScope) and in this resource's own destroy, which the runtime does not run
    // concurrently with a present of the same resource.
    PresentCopySurface* present_copy;
    // The castable formats of the create, for CheckExistingResourceAllocationInfo: the engine sizes a compressed
    // image with unordered access only with its uncompressed castable formats (RelaxedFormatCasting). The record owns
    // a copy of the whole list (copy_castable, before the create is committed); destroy_heap_and_resource frees it
    // with free_castable. Null and 0 for a resource without castable formats.
    uint32_t castable_count;
    DXGI_FORMAT* castable;
    // BD-453: cross-adapter texture emulation (cross-adapter.h). When xa_emulation != 0, h.engine is a backing
    // ID3D12Resource buffer while desc holds the API TEXTURE2D/TEXTURE3D description.
    uint32_t xa_emulation = 0;                  // static_cast<uint32_t>(cross_adapter::Emulation)
    uint32_t xa_row_pitch = 0;                  // RowMajor2D byte pitch per row of elements/blocks
    uint64_t xa_alloc_size = 0;                 // total backing buffer size in bytes
    uint64_t alloc_size = 0;                    // resource byte size in its backing or reserved VA range
    bool engine_layout_depth_as_color = false;  // copy-only D32_FLOAT/D16_UNORM linear image backed by R32_FLOAT/R16_UNORM
    // Target D3D12 initial state for committed RT/DS post-discard layout transition (queue.cpp).
    D3D12_RESOURCE_STATES init_target_state = D3D12_RESOURCE_STATE_COMMON;
    bool init_has_target_state = false;
    // BD-455: GPU VA reservations captured synchronously during CreateReservedResource for D91 GetDebugAllocationInfo.
    uint32_t reserved_alloc_count = 0;
    InternalCapturedAllocation reserved_allocs[kMaxCapturedAllocations]{};
    // Wave 9B: non-null when this committed resource is suballocated from DeviceContext::slab_pool.
    SlabSuballoc* slab_alloc = nullptr;
    ID3D12Resource* slab_clear_buf = nullptr;   // slab's placed 16 MiB BUFFER for GPU zero-clear on dirty block reuse
    bool slab_needs_zero = false;               // dirty recycled block: queue CopyBufferRegion(0) before first GPU use
    bool init_needs_discard = false;            // committed RT/DS: queue DiscardResource (+ layout transition)
    ID3D12Resource* shadow_primary = nullptr;   // linear primary backing copied from OPTIMAL h.engine on Flip present
};

// The record's copy of a create's castable formats: S_OK with *out null for none, E_INVALIDARG for a count without a
// list, E_OUTOFMEMORY when the copy cannot be made. free_castable takes null.
HRESULT copy_castable(UINT count, const DXGI_FORMAT* formats, DXGI_FORMAT** out) noexcept;
void free_castable(DXGI_FORMAT* formats) noexcept;

// BD-133: releases a resource's Present copy surfaces and clears the pointer. A surface goes only when the shell
// proved it idle (its slot has no fence and is not retained, PresentContext::retire); every other one is kept for
// the OS teardown of the device, with its memory, its image and its fence, because a kernel present may still read
// it. For a surface that goes, the engine image's reference goes first, then the memory's backing reference, which
// hands the memory to the release sequence (the deferred form: the copies that named it must retire first).
void release_present_copy(DeviceContext* context, ResourceRecord* resource) noexcept;

// A packed video format the engine has no image of, stored as the typeless format of its element (INTEGRATION.md,
// "Packed video formats"). The DXGI_FORMAT reference names the view formats of each: the storage's family, which a
// typeless image allows, and R32_UINT for a UAV of a 4-byte element, which the engine adds to a typeless image with
// ALLOW_UNORDERED_ACCESS. A 4:2:2 element holds two pixels: the resource's width and every x the application gives
// are in pixels, the engine's in elements, and "one view provides a straightforward mapping of the entire surface".
struct StoredFormat {
    DXGI_FORMAT format;                         // as the application names it
    DXGI_FORMAT storage;                        // the engine's resource format
    DXGI_FORMAT view;                           // what a view naming the video format (or no format) gets
    UINT pixels;                                // pixels per element
};
inline const StoredFormat* stored_format(DXGI_FORMAT f) noexcept {
    static constexpr StoredFormat kStored[] = {
        {DXGI_FORMAT_AYUV, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM, 1},
        {DXGI_FORMAT_Y410, DXGI_FORMAT_R10G10B10A2_TYPELESS, DXGI_FORMAT_R10G10B10A2_UNORM, 1},
        {DXGI_FORMAT_Y416, DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UNORM, 1},
        {DXGI_FORMAT_YUY2, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM, 2},
        {DXGI_FORMAT_Y210, DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UNORM, 2},
        {DXGI_FORMAT_Y216, DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UNORM, 2},
        {DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM, DXGI_FORMAT_R10G10B10A2_TYPELESS, DXGI_FORMAT_R10G10B10A2_UNORM, 1},
    };
    for (const StoredFormat& s : kStored)
        if (s.format == f) return &s;
    return nullptr;
}

// Formats backed by bit-compatible storage solely for mandatory FL11+ copy/staging textures without altering their
// CheckFormatSupport advertisement (XR_BIAS stays NOT_SUPPORTED).
inline constexpr bool is_copy_stored_format(DXGI_FORMAT f) noexcept {
    return f == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM;
}

// The format a view of r is created with: the view format of a stored video format named by the view, or by the
// resource when the view names none; any other format as given.
inline DXGI_FORMAT view_format(const ResourceRecord* r, DXGI_FORMAT format) noexcept {
    const StoredFormat* s = stored_format(format == DXGI_FORMAT_UNKNOWN && r ? r->stored_from : format);
    return s ? s->view : format;
}
inline constexpr uint32_t kInitNone = 0;
inline constexpr uint32_t kInitQueued = 1;
inline constexpr uint32_t kInitRecorded = 2;    // named by a batch that may still run

// Initialization of committed render targets and depth-stencil resources (queue.cpp). queue_initialization at
// the create; cancel_initialization at the destroy, before the engine resource is released: it returns true when a
// batch names the resource, which must then outlive the batch's retirement. flush_initializations runs at the start
// of execute_command_lists: it submits the pending discards and writes the init_fence value the executing queue
// must wait for (0: none). A failed batch returns its first HRESULT on every later execute, before application work.
void queue_initialization(DeviceContext* context, ResourceRecord* resource,
                          D3D12DDI_BARRIER_LAYOUT initial_layout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED,
                          bool needs_discard = true, bool needs_zero = false) noexcept;
bool cancel_initialization(DeviceContext* context, ResourceRecord* resource) noexcept;
HRESULT flush_initializations(DeviceContext* context, uint64_t* value) noexcept;
void release_initialization(DeviceContext* context) noexcept;       // context destroy: the internal objects

// Runs body(body_ctx), wrapped in the device context's optional internal allocation capture hook (BD-455).
// When no hook is installed, invokes body directly with *out_count = 0.
inline HRESULT capture_internal_allocations(DeviceContext* c, InternalAllocationCaptureBody body, void* body_ctx,
                                            InternalCapturedAllocation* out, uint32_t capacity,
                                            uint32_t* out_count) noexcept {
    if (out_count) *out_count = 0;
    if (!c || !body) return E_INVALIDARG;
    if (!c->internal_alloc_capture) return body(body_ctx);
    uint32_t count = 0;
    const uint32_t cap = out ? capacity : 0u;
    const HRESULT hr = c->internal_alloc_capture(c->internal_alloc_capture_ctx, body, body_ctx, out, cap, &count);
    if (SUCCEEDED(hr) && out_count) *out_count = count > cap ? cap : count;
    return hr;
}

// RAII thread-local owner tag scope for CommandPool internal allocations (BD-455). No-op when no query hook is set
// or tag is 0; saves and restores the previous tag cleanly on nested scopes.
struct ThreadAllocTag {
    const void* ctx = nullptr;
    uint32_t tag = 0;
};
inline thread_local ThreadAllocTag t_alloc_tag{};

struct PoolTagScope final {
    ThreadAllocTag previous{};
    bool active = false;
    __forceinline PoolTagScope(DeviceContext* c, uint32_t tag) noexcept {
        if (!c || !tag || !c->alloc_tag_ctx) return;
        previous = t_alloc_tag;
        t_alloc_tag = {c->alloc_tag_ctx, tag};
        active = true;
    }
    __forceinline ~PoolTagScope() {
        if (active) t_alloc_tag = previous;
    }
    PoolTagScope(const PoolTagScope&) = delete;
    PoolTagScope& operator=(const PoolTagScope&) = delete;
};

// Destructor-free variant of PoolTagScope for guaranteed-non-throwing hot DDI wrappers (e.g.
// record_direct_scoped): preserves identical TLS save/restore with zero /EHsc unwind frames.
struct PoolTagGuard final {
    ThreadAllocTag previous{};
    bool active = false;
    __forceinline void enter(DeviceContext* c, uint32_t tag) noexcept {
        if (!c || !tag || !c->alloc_tag_ctx) return;
        previous = t_alloc_tag;
        t_alloc_tag = {c->alloc_tag_ctx, tag};
        active = true;
    }
    __forceinline void leave() noexcept {
        if (active) t_alloc_tag = previous;
    }
};

struct DescriptorHeapRecord {
    RecordHeader h;                             // engine: ID3D12DescriptorHeap
    D3D12_DESCRIPTOR_HEAP_TYPE type;
    UINT count;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    uint32_t alloc_count;
    InternalCapturedAllocation allocs[kMaxCapturedAllocations];
};

// One root parameter as ClearRootArguments needs it (BD-046): its type, and for 32-bit constants their count.
struct RootParameterShape {
    D3D12DDI_ROOT_PARAMETER_TYPE type;
    UINT constants;
};
struct RootSignatureRecord {
    RecordHeader h;                             // engine: ID3D12RootSignature
    UINT parameters;
    UINT shapes;                                // RootParameterShape entries that follow the record (CalcPrivate-
                                                // RootSignatureSize sized them): parameters, or 0 without them
    const RootParameterShape* shape() const noexcept { return reinterpret_cast<const RootParameterShape*>(this + 1); }
    RootParameterShape* shape() noexcept { return reinterpret_cast<RootParameterShape*>(this + 1); }
};

// ---- Shaders and graphics state (pipelines.cpp, graphics.cpp). None of these records holds an engine object. ----
// RecordHeader::flags of a state record whose create reported a failure: pipelines that name it are refused.
inline constexpr uint32_t kRecordInvalid = 0x1;

// The pipeline state flags that only a graphics pipeline accepts. A compute pipeline that carries one of them is
// refused in create_pipeline_impl (pipelines.cpp) and in the generic program path (generic-programs.cpp): both
// paths refuse it. The HRESULT is not the same on the two paths, because the state object path maps the refusal
// to E_OUTOFMEMORY and create_pipeline returns E_INVALIDARG.
inline constexpr UINT kGraphicsOnlyPipelineFlags =
    D3D12_PIPELINE_STATE_FLAG_DYNAMIC_DEPTH_BIAS | D3D12_PIPELINE_STATE_FLAG_DYNAMIC_INDEX_BUFFER_STRIP_CUT;

struct ShaderObject;                            // pipelines.cpp: the rebuilt container and what pipelines read
struct ShaderRecord {
    RecordHeader h;
    ShaderObject* object;                       // engine-ddi's own allocation, freed by DestroyShader; null when the
                                                // intake failed
};

struct ElementLayoutRecord {
    RecordHeader h;
    UINT count;
    UINT reserved;
    // count D3D12DDIARG_INPUT_ELEMENT_DESC follow (CalcPrivateElementLayoutSize sized them)
    D3D12DDIARG_INPUT_ELEMENT_DESC* elements() noexcept { return reinterpret_cast<D3D12DDIARG_INPUT_ELEMENT_DESC*>(this + 1); }
    const D3D12DDIARG_INPUT_ELEMENT_DESC* elements() const noexcept {
        return reinterpret_cast<const D3D12DDIARG_INPUT_ELEMENT_DESC*>(this + 1);
    }
};
struct BlendStateRecord {
    RecordHeader h;
    D3D12_BLEND_DESC desc;
};
struct DepthStencilStateRecord {
    RecordHeader h;
    D3D12_DEPTH_STENCIL_DESC desc;
    BOOL depth_bounds;                          // DepthBoundsTestEnable (0025): the pipeline's DEPTH_STENCIL1 (L52)
    D3D12_DEPTH_STENCIL_DESC2 modern{};
    bool use_modern = false;
};
struct RasterizerStateRecord {
    RecordHeader h;
    D3D12_RASTERIZER_DESC desc;
    D3D12_RASTERIZER_DESC2 modern{};
    bool use_modern = false;
};

// With the compile pool off (set_pso_policy), h.engine holds the pipeline and job is null, as before the policy
// existed. On, the pipeline belongs to the job until the job is done, h.engine stays null, and every consumer goes
// through pipeline_engine() (pipelines.cpp), which waits for the job or runs it on its own thread.
struct PipelineLibraryRecord;
struct PipelineRecord {
    RecordHeader h;                             // engine: ID3D12PipelineState, null while a job holds it
    D3D12DDI_HRTPIPELINESTATE rt;
    bool compute;
    PsoJob* job;                                // pso-async.h; null: h.engine is final
    // A store into a pipeline library (D88) that the compile has not caught up with: the library remembers the
    // pipeline and stores it when the blob is collected, so that a game which stores every pipeline right after
    // creating it does not wait for each compile in turn (BD-158, pipelines.cpp). The library's list runs through
    // pending_next; the library pointer is read without the lock first, so it is atomic. Null: nothing is owed.
    std::atomic<PipelineLibraryRecord*> pending_library{nullptr};
    UINT pending_index{0};                      // under DeviceContext::pending_stores, or owned by its taker
    PipelineRecord* pending_next{nullptr};      // under DeviceContext::pending_stores
    // A collector removed the store from the list but still uses this record outside the lock.
    std::atomic<uint32_t> pending_users{0};
    // Fast-Path 1F: cached non-null engine PSO published after async pso_resolve succeeds so repeat
    // SetPipelineState binds can take the direct entry without re-entering EntryThunk.
    std::atomic<ID3D12PipelineState*> resolved_pso{nullptr};
};

inline ID3D12PipelineState* direct_pipeline_engine(const PipelineRecord* p) noexcept {
    if (!p->job) return static_cast<ID3D12PipelineState*>(p->h.engine);
    return p->resolved_pso.load(std::memory_order_acquire);
}

// What pfnCalcSerializedLibrarySize last answered to one thread, and therefore the number of bytes that thread's
// runtime call allocated for the blob. pfnSerializeLibrary carries no size of its own (H:3343-3348), so this is
// the only knowledge of the buffer's extent, and the engine's Serialize is given this many bytes and no more.
// The size belongs to the calling thread and not to the library, because ID3D12PipelineLibrary is free-threaded:
// one value per library would let one thread's serialize read a size another thread's query had made larger
// (pipelines.cpp, remember_serialized_size). thread 0 is a free slot; bytes 0 means no size was asked, or that
// the library grew since, and that serialize is refused rather than guessed.
struct SerializedSize {
    std::atomic<uint32_t> thread{0};            // GetCurrentThreadId of the thread the size was answered to
    std::atomic<uint64_t> bytes{0};
};
// Threads that may hold a size of one library at the same time. One per thread that serializes the same library
// at the same moment; a serialize with no slot of its own is refused, never guessed.
inline constexpr uint32_t kSerializedSizeSlots = 8;

// A pipeline library (D85-D90, pipelines.cpp). The engine object is its ID3D12PipelineLibrary1, which holds the
// pipelines the runtime added and writes the serialized blob.
struct PipelineLibraryRecord {
    RecordHeader h;                             // engine: ID3D12PipelineLibrary1
    SerializedSize sizes[kSerializedSizeSlots];
    std::atomic<uint32_t> stored{0};            // pipelines stored in the engine's library, for the log line only
    // The stores that wait for their compile (PipelineRecord::pending_library). A deferred cache-store failure
    // is logged once, not returned from a later Serialize of the valid remaining entries (BD-219). The list
    // is under DeviceContext::pending_stores, not under a lock of this record, which says why.
    PipelineRecord* pending_head{nullptr};
    std::atomic<uint32_t> pending_users{0};      // collectors that still use this library record
    std::atomic<long> first_deferred_failure{S_OK}; // diagnostic only, retained for the library lifetime
};

struct CommandPoolRecord {
    RecordHeader h;                             // no engine object; allocators below, one reference each
    ID3D12CommandAllocator* allocators[4];      // by D3D12_COMMAND_LIST_TYPE: DIRECT, BUNDLE, COMPUTE, COPY
    std::atomic<uint32_t> open_lists{0};        // lists between a Reset into this pool and their Close
    // Replay on, by ring: where the last Close entry of a list of this pool ends. The engine Close reaches the
    // allocator, so a reset of the pool and a Reset of a list into it wait until the worker has passed it.
    // Fast-Path 1G: bitmask of rings with a recorded Close entry since the last ResetCommandPool (0 for inline pools).
    std::atomic<uint32_t> closing_mask{0};
    std::atomic<uint64_t> closing[kMaxReplayRings]{};
    // BD-453: pool-owned scratch buffers for cross-adapter 64KB standard-swizzle copies. Owned by the pool rather
    // than the command list so GPU-referenced scratch buffers stay alive across ResetCommandList / DestroyCommandList
    // and are reclaimed only on ResetCommandPool / DestroyCommandPool (when D3D12 guarantees GPU work has finished).
    struct XaScratchNode {
        ID3D12Resource* resource;
        XaScratchNode* next;
    };
    ID3D12Resource* xa_scratch = nullptr;
    uint64_t xa_scratch_size = 0;
    XaScratchNode* xa_scratch_retired = nullptr;
    // BD-455: unique nonzero device-local tag attached to live internal BOs owned by this command pool.
    uint32_t alloc_tag = 0;
};

struct CommandRecorderRecord {
    RecordHeader h;
    CommandPoolRecord* pool;                    // runtime storage of the target pool
    UINT queue_flags;
};

struct CommandListRecord {
    RecordHeader h;                             // engine: ID3D12GraphicsCommandList
    D3D12DDI_HRTCOMMANDLIST rt;
    D3D12_COMMAND_LIST_TYPE type;
    uint32_t table;                             // kGraphicsListTable (0) graphics, kComputeListTable (1) compute
    bool recording;                             // between a Reset and a Close that both succeeded
    void* pool;                                 // while recording: the pool record it was reset into (counted there)
    uint32_t pool_tag = 0;                      // BD-455: alloc_tag of pool while recording (copied into replay entries)
    // Deferred replay (replay.h): the ring and the position where the list's last pending entry ends, 0 if none.
    std::atomic<uint64_t> replay_tail{0};
    // Set when an encode-side drain (Drain::Direct / Drain::Switch) cleared replay_tail without invoking
    // policy.drained; cleared by the next ddi_drain so deferred device removals from worker replay are never missed.
    std::atomic<bool> replay_drained_pending{false};
    // Adaptive short-list inline replay (replay.h): recording ops executed inline since the last Reset, or
    // UINT32_MAX once promoted to a replay ring for this recording session. Recording thread only.
    uint32_t replay_inline_ops = 0;
    // Fast-Path 1F: remaining inline ops before replay promotion (UINT32_MAX when replay is off at Reset,
    // replay->inline_threshold on Reset when replay is on, 0 when promoted/closed/threshold==0). Recording thread only.
    uint32_t inline_budget = 0;
    // The root signatures the Set*RootSignature slots bound since the last Reset, [0] compute and [1] graphics: the
    // runtime's handles, validated again where used. What ClearRootArguments clears (BD-046). Recording thread only.
    void* root_signatures[2]{};
    // A failed engine Close is permanent, including across Reset; drains observe it without consuming it.
    std::atomic<HRESULT> close_hr{S_OK};
    // BD-133: the ticket of the Present copy recorded on this list (present-copy-sync.h). Set by pfnPresent, taken by
    // the ExecuteCommandLists that submits the list (queue-engine.cpp, through present_copy_list_mark), released by
    // the list's next successful Reset and by its destroy, which remove the device when it was never executed (rule
    // D). The list's own record, so no other list or device can push it out.
    native12::PresentCopyListMark present_copy;
    // The program identifier of the last work graph SetProgram on this list (work-graphs.cpp): DispatchGraph reads
    // the record sizes of its entry points from it. Recording thread only.
    UINT64 work_graph[4]{};
    // BD-453: last bound graphics/compute PSO for state restore after internal cross-adapter swizzle dispatch.
    // Cleared on Reset, Destroy, SetPipelineState1, and SetProgram so a state object is never clobbered.
    ID3D12PipelineState* current_pso = nullptr;
    // BD-506: WDDM2 batched marker flags (0 when tracing is off: zero heap allocation, single branch).
    uint32_t marker_flags = 0;
    CommandListMarkers* markers = nullptr;
    // Fast-Path 1G: interfaces queried once at create_list (after bind_list_table) and released at destroy_list
    // (after drain_list(Destroy)). qi_cached stays false for aggregate-init harness records (ListBox), which fall
    // back to per-call list_as<I>() with an owned reference.
    ID3D12GraphicsCommandList6* list6 = nullptr;
    ID3D12GraphicsCommandList7* list7 = nullptr;
    bool qi_cached = false;
    ID3D12GraphicsCommandList* list() const noexcept { return static_cast<ID3D12GraphicsCommandList*>(h.engine); }
};

struct QueryHeapRecord {
    RecordHeader h;                             // engine: ID3D12QueryHeap
    D3D12_QUERY_HEAP_TYPE type;
    UINT count;
    uint32_t alloc_count;
    InternalCapturedAllocation allocs[kMaxCapturedAllocations];
};

struct CommandSignatureRecord {
    RecordHeader h;                             // engine: ID3D12CommandSignature
    UINT stride;
};

// Ray tracing state objects (state-objects.cpp). A create that fails leaves an inert record (no engine object,
// kRecordInvalid), which DestroyStateObject accepts.
struct StateObjectTranslation;                  // state-objects.cpp: the API description rebuilt for the engine
struct GenericStateObject;                      // generic-programs.cpp: owned named graphics pipelines and definitions
struct StateObjectRecord {
    RecordHeader h;                             // engine: ID3D12StateObject
    ID3D12StateObjectProperties* properties;    // one reference; null for an inert record
    StateObjectTranslation* translation;        // engine-ddi's own allocation, freed by DestroyStateObject
    D3D12DDI_HRTSTATEOBJECT_0054 rt;
    bool executable;                            // a RAYTRACING_PIPELINE, which SetPipelineState1 takes; not a COLLECTION
    GenericStateObject* generic = nullptr;
    bool work_graph = false;                    // an EXECUTABLE with work graphs (work-graphs.cpp)
};

// ---- Slot groups: each fills its part of the tables -------------------------------------------------------------
void fill_core_failsafe(D3D12DDI_DEVICE_FUNCS_CORE_0088* table) noexcept;
void fill_list_failsafe(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t table_index) noexcept;
void fill_core_resources(D3D12DDI_DEVICE_FUNCS_CORE_0088* table) noexcept;
void fill_list_resources(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t table_index) noexcept;
void fill_core_descriptors(D3D12DDI_DEVICE_FUNCS_CORE_0088* table) noexcept;
void fill_list_descriptors(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t table_index) noexcept;
void fill_core_root_signatures(D3D12DDI_DEVICE_FUNCS_CORE_0088* table) noexcept;
void fill_core_pipelines(D3D12DDI_DEVICE_FUNCS_CORE_0088* table) noexcept;
void fill_list_pipelines(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t table_index) noexcept;
void fill_core_graphics(D3D12DDI_DEVICE_FUNCS_CORE_0088* table) noexcept;
void fill_list_graphics(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t table_index) noexcept;
void fill_core_commands(D3D12DDI_DEVICE_FUNCS_CORE_0088* table) noexcept;
void fill_list_commands(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t table_index) noexcept;
void fill_render_pass_commands(D3D12DDI_RENDER_PASS_FUNCS_0053* table) noexcept;
void fill_linear_algebra_commands(native12::sm610::LinearAlgebraDdiTable* table) noexcept;
void fill_core_queries(D3D12DDI_DEVICE_FUNCS_CORE_0088* table) noexcept;
void fill_list_queries(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t table_index) noexcept;
void fill_core_tiles(D3D12DDI_DEVICE_FUNCS_CORE_0088* table) noexcept;
void fill_core_state_objects(D3D12DDI_DEVICE_FUNCS_CORE_0088* table) noexcept;
void fill_list_tiles(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t table_index) noexcept;

// Graphics-only slot in the compute table: logs the refusal and reports E_INVALIDARG through report_list_error.
bool reject_in_compute_table(const CommandListRecord* list, const char* slot = nullptr) noexcept;
// Resolves a command list handle; logs and returns null for a record that is not a live command list.
CommandListRecord* list_of(D3D12DDI_HCOMMANDLIST list, const char* slot) noexcept;

// One DDI value and the API value it is passed as. A sweep over a whole enumeration is a table of these plus one
// static_assert, so a build against a header that renumbers either side fails there instead of translating in
// silence. The values are kept as long long: the enumerations are int-backed, and a value with the sign bit set
// (UNDEFINED, SPLIT, NO_ACCESS) must compare as the same number on both sides without a signedness conversion.
struct EnumPair { long long ddi; long long api; };
template <size_t N> constexpr bool agree(const EnumPair (&pairs)[N]) noexcept {
    for (size_t i = 0; i < N; ++i)
        if (pairs[i].ddi != pairs[i].api) return false;
    return true;
}

// A later interface of the engine's command list, for a slot whose engine method is not on
// ID3D12GraphicsCommandList. One reference is taken here, on the calling thread; the slot's call releases it,
// which with deferred replay on happens on the worker (replay.h, R2). Null, with E_NOINTERFACE reported, for an
// engine list that does not have the interface.
template <class I> I* list_as(CommandListRecord* l) noexcept {
    I* out = nullptr;
    if (FAILED(l->list()->QueryInterface(__uuidof(I), reinterpret_cast<void**>(&out)))) {
        l->h.device->report_list(l->rt, E_NOINTERFACE);
        return nullptr;
    }
    return out;
}

template <class I> struct ListInterface {
    I* ptr = nullptr;
    bool owned = false;
    void release() const noexcept {
        if (owned && ptr) ptr->Release();
    }
};

inline ListInterface<ID3D12GraphicsCommandList6> list_as6(CommandListRecord* l) noexcept {
    if (l->qi_cached) {
        if (!l->list6) l->h.device->report_list(l->rt, E_NOINTERFACE);
        return {l->list6, false};
    }
    auto* p = list_as<ID3D12GraphicsCommandList6>(l);
    return {p, p != nullptr};
}

inline ListInterface<ID3D12GraphicsCommandList7> list_as7(CommandListRecord* l) noexcept {
    if (l->qi_cached) {
        if (!l->list7) l->h.device->report_list(l->rt, E_NOINTERFACE);
        return {l->list7, false};
    }
    auto* p = list_as<ID3D12GraphicsCommandList7>(l);
    return {p, p != nullptr};
}

// Shared barrier translation helpers (inlined here so DirectTable in graphics.cpp and resources.cpp
// share one implementation with zero per-barrier cross-TU call overhead).
struct BarrierRun {
    D3D12_BARRIER_TYPE type;
    UINT32 first;
    UINT32 count;
};
inline constexpr UINT32 kBarrierGroups = 64;
inline constexpr UINT32 kDirectSmallBarriers = 16;
struct SmallEnhancedBarriers {
    D3D12_GLOBAL_BARRIER globals[kDirectSmallBarriers];
    D3D12_TEXTURE_BARRIER textures[kDirectSmallBarriers];
    D3D12_BUFFER_BARRIER buffers[kDirectSmallBarriers];
    BarrierRun runs[kDirectSmallBarriers];
    UINT32 global_count = 0;
    UINT32 texture_count = 0;
    UINT32 buffer_count = 0;
    UINT32 groups = 0;
};

inline ID3D12Resource* engine_resource(CommandListRecord* l, D3D12DDI_HRESOURCE h) noexcept {
    auto* r = record_of<ResourceRecord>(h.pDrvPrivate, Tag::Resource, l->h.device);
    return r ? static_cast<ID3D12Resource*>(r->h.engine) : nullptr;
}

constexpr D3D12_RESOURCE_STATES sanitize_xa_buffer_state(D3D12_RESOURCE_STATES s) noexcept {
    constexpr UINT buffer_valid = static_cast<UINT>(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_INDEX_BUFFER) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_UNORDERED_ACCESS) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_STREAM_OUT) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_COPY_DEST) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_COPY_SOURCE) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    return static_cast<D3D12_RESOURCE_STATES>(static_cast<UINT>(s) & buffer_valid);
}

constexpr D3D12_BARRIER_ACCESS sanitize_xa_barrier_access(D3D12_BARRIER_ACCESS a) noexcept {
    if (a == D3D12_BARRIER_ACCESS_NO_ACCESS) return a;
    constexpr UINT texture_only = static_cast<UINT>(D3D12_BARRIER_ACCESS_RENDER_TARGET) |
                                  static_cast<UINT>(D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE) |
                                  static_cast<UINT>(D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ) |
                                  static_cast<UINT>(D3D12_BARRIER_ACCESS_RESOLVE_DEST) |
                                  static_cast<UINT>(D3D12_BARRIER_ACCESS_RESOLVE_SOURCE) |
                                  static_cast<UINT>(D3D12_BARRIER_ACCESS_SHADING_RATE_SOURCE);
    return static_cast<D3D12_BARRIER_ACCESS>(static_cast<UINT>(a) & ~texture_only);
}

inline bool api_barrier_layout(D3D12DDI_BARRIER_LAYOUT in, D3D12_BARRIER_LAYOUT* out) noexcept {
    if (in == D3D12DDI_BARRIER_LAYOUT_UNDEFINED ||
        static_cast<unsigned>(in) <= static_cast<unsigned>(D3D12DDI_BARRIER_LAYOUT_VIDEO_QUEUE_COMMON)) {
        *out = static_cast<D3D12_BARRIER_LAYOUT>(in);
        return true;
    }
    switch (in) {
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE:
        *out = D3D12_BARRIER_LAYOUT_GENERIC_READ;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_SOURCE:
        *out = D3D12_BARRIER_LAYOUT_COPY_SOURCE;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST:
        *out = D3D12_BARRIER_LAYOUT_COPY_DEST;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_SHADER_RESOURCE:
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_PIXEL_SHADER_RESOURCE:
        *out = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
        return true;
    default:
        return false;
    }
}

inline bool api_barrier_type(D3D12DDI_BARRIER_TYPE in, D3D12_BARRIER_TYPE* out) noexcept {
    switch (in) {
    case D3D12DDI_BARRIER_TYPE_GLOBAL:
    case D3D12DDI_BARRIER_TYPE_RANGED:
        *out = D3D12_BARRIER_TYPE_GLOBAL;
        return true;
    case D3D12DDI_BARRIER_TYPE_TEXTURE:
        *out = D3D12_BARRIER_TYPE_TEXTURE;
        return true;
    case D3D12DDI_BARRIER_TYPE_BUFFER:
        *out = D3D12_BARRIER_TYPE_BUFFER;
        return true;
    default:
        return false;
    }
}

// Translates one legacy DDI barrier. Returns false on invalid arguments (caller reports E_INVALIDARG).
// Routes D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING and RANGED with FLAG_0022_ALIASING to batched legacy
// D3D12_RESOURCE_BARRIER_TYPE_ALIASING (BD-574). Sets is_ranged_global for non-aliasing RANGED barriers
// (ATOMIC_COPY or plain ranged, across BEGIN_ONLY/END_ONLY/NONE, BD-500). Sets skip for a no-op cross-adapter
// emulation transition.
inline bool translate_legacy_barrier(CommandListRecord* l, const D3D12DDIARG_RESOURCE_BARRIER_0022& b,
                                     D3D12_RESOURCE_BARRIER& a, bool& skip, bool& is_ranged_global,
                                     const char** why = nullptr) noexcept {
    auto fail = [why](const char* reason) noexcept {
        if (why) *why = reason;
        return false;
    };
    skip = false;
    is_ranged_global = false;
    a = D3D12_RESOURCE_BARRIER{};
    a.Flags = static_cast<D3D12_RESOURCE_BARRIER_FLAGS>(
        b.Flags & (D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY | D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY));
    switch (b.Type) {
    case D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION: {
        auto* rec = record_of<ResourceRecord>(b.Transition.hResource.pDrvPrivate, Tag::Resource, l->h.device);
        a.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        a.Transition.pResource = rec ? static_cast<ID3D12Resource*>(rec->h.engine) : nullptr;
        a.Transition.Subresource = b.Transition.Subresource;
        a.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(b.Transition.StateBefore);
        a.Transition.StateAfter = static_cast<D3D12_RESOURCE_STATES>(b.Transition.StateAfter);
        if (!a.Transition.pResource) return fail("transition invalid resource");
        if (rec->xa_emulation) {
            a.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            a.Transition.StateBefore = sanitize_xa_buffer_state(a.Transition.StateBefore);
            a.Transition.StateAfter = sanitize_xa_buffer_state(a.Transition.StateAfter);
            if (a.Transition.StateBefore == a.Transition.StateAfter) skip = true;
        }
        return true;
    }
    case D3D12DDI_RESOURCE_BARRIER_TYPE_UAV:
        a.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        a.UAV.pResource = b.UAV.hResource.pDrvPrivate ? engine_resource(l, b.UAV.hResource) : nullptr;
        return (!b.UAV.hResource.pDrvPrivate || a.UAV.pResource != nullptr) ? true : fail("uav invalid resource");
    case D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING:
    case D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED: {
        // RANGED with the aliasing flag, or the legacy aliasing type: translate to a batched
        // D3D12_RESOURCE_BARRIER_TYPE_ALIASING (preserving BEGIN_ONLY/END_ONLY Flags) so aliasing stays
        // batched with adjacent transitions and UAV barriers without escalating to enhanced GLOBAL
        // SYNC_ALL/ACCESS_COMMON (which triggers HOST_BIT in RADV, BD-574). Non-aliasing RANGED barriers
        // (ATOMIC_COPY or plain ranged, across BEGIN_ONLY/END_ONLY/NONE) stay routed to enhanced
        // D3D12_GLOBAL_BARRIER(SYNC_ALL, ACCESS_COMMON) so BD-500 remains intact.
        ID3D12Resource* r = b.Ranged.hResource.pDrvPrivate ? engine_resource(l, b.Ranged.hResource) : nullptr;
        if (b.Ranged.hResource.pDrvPrivate && !r) return fail("ranged/aliasing invalid resource");
        if (b.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING ||
            (b.Flags & D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ALIASING)) {
            a.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
            a.Aliasing.pResourceBefore = nullptr;
            a.Aliasing.pResourceAfter = r;
        } else {
            is_ranged_global = true;
        }
        return true;
    }
    default:
        return fail("unknown barrier type");
    }
}

template <class Arg>
inline bool translate_enhanced_barriers_small(CommandListRecord* l, UINT32 count, const Arg* ddi,
                                              SmallEnhancedBarriers& out) noexcept {
    if (!count || count > kDirectSmallBarriers || !ddi) return false;
    out.global_count = 0;
    out.texture_count = 0;
    out.buffer_count = 0;
    out.groups = 0;
    for (UINT32 i = 0; i < count; ++i) {
        const Arg& b = ddi[i];
        if (b.Type == D3D12DDI_BARRIER_TYPE_RANGED) return false;
        D3D12_BARRIER_TYPE type{};
        if (!api_barrier_type(b.Type, &type)) return false;
        bool xa_tex_as_buf = false;
        ID3D12Resource* tex_res = nullptr;
        if (type == D3D12_BARRIER_TYPE_TEXTURE) {
            auto* rec = record_of<ResourceRecord>(b.TextureBarrier.hResource.pDrvPrivate, Tag::Resource, l->h.device);
            if (!rec) return false;
            tex_res = static_cast<ID3D12Resource*>(rec->h.engine);
            if (!tex_res) return false;
            if (rec->xa_emulation) {
                type = D3D12_BARRIER_TYPE_BUFFER;
                xa_tex_as_buf = true;
            }
        }
        UINT32 first = 0;
        switch (type) {
        case D3D12_BARRIER_TYPE_GLOBAL: {
            first = out.global_count++;
            D3D12_GLOBAL_BARRIER& dst = out.globals[first];
            dst.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(b.GlobalBarrier.SyncBefore);
            dst.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(b.GlobalBarrier.SyncAfter);
            dst.AccessBefore = static_cast<D3D12_BARRIER_ACCESS>(b.GlobalBarrier.AccessBefore);
            dst.AccessAfter = static_cast<D3D12_BARRIER_ACCESS>(b.GlobalBarrier.AccessAfter);
            break;
        }
        case D3D12_BARRIER_TYPE_TEXTURE: {
            const D3D12DDI_TEXTURE_BARRIER_0088& t = b.TextureBarrier;
            first = out.texture_count++;
            D3D12_TEXTURE_BARRIER& dst = out.textures[first];
            dst.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(t.SyncBefore);
            dst.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(t.SyncAfter);
            dst.AccessBefore = static_cast<D3D12_BARRIER_ACCESS>(t.AccessBefore);
            dst.AccessAfter = static_cast<D3D12_BARRIER_ACCESS>(t.AccessAfter);
            dst.pResource = tex_res;
            std::memcpy(&dst.Subresources, &t.Subresources, sizeof(dst.Subresources));
            dst.Flags = static_cast<D3D12_TEXTURE_BARRIER_FLAGS>(t.Flags);
            if (!api_barrier_layout(t.LayoutBefore, &dst.LayoutBefore) ||
                !api_barrier_layout(t.LayoutAfter, &dst.LayoutAfter))
                return false;
            break;
        }
        default: {
            first = out.buffer_count++;
            D3D12_BUFFER_BARRIER& dst = out.buffers[first];
            if (xa_tex_as_buf) {
                const D3D12DDI_TEXTURE_BARRIER_0088& t = b.TextureBarrier;
                dst.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(t.SyncBefore);
                dst.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(t.SyncAfter);
                dst.AccessBefore = sanitize_xa_barrier_access(static_cast<D3D12_BARRIER_ACCESS>(t.AccessBefore));
                dst.AccessAfter = sanitize_xa_barrier_access(static_cast<D3D12_BARRIER_ACCESS>(t.AccessAfter));
                dst.pResource = tex_res;
                dst.Offset = 0;
                dst.Size = UINT64_MAX;
            } else {
                const D3D12DDI_BUFFER_BARRIER_0088& f = b.BufferBarrier;
                dst.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(f.SyncBefore);
                dst.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(f.SyncAfter);
                dst.AccessBefore = static_cast<D3D12_BARRIER_ACCESS>(f.AccessBefore);
                dst.AccessAfter = static_cast<D3D12_BARRIER_ACCESS>(f.AccessAfter);
                dst.pResource = engine_resource(l, f.hResource);
                dst.Offset = 0;
                dst.Size = UINT64_MAX;
                if (!dst.pResource) return false;
            }
            break;
        }
        }
        if (!out.groups || out.runs[out.groups - 1].type != type) {
            out.runs[out.groups++] = BarrierRun{type, first, 1};
        } else {
            ++out.runs[out.groups - 1].count;
        }
    }
    return true;
}

// Root signature serialization (root-signature.cpp): a DXBC container with one RTS0 part, version 1.1.
// Single-node adapter (node 0 = bit 0): accept 0 (single-GPU default), 1 (node 0), and multi-node or all-nodes
// masks that include node 0 (for example 0xFFFFFFFF passed by the D3D12 runtime or HLK 0e53132e, BD-584). Still
// reject non-zero masks that exclude node 0 (for example 2 or 0xFFFFFFFE).
constexpr bool root_node_mask_valid(UINT mask) noexcept { return mask == 0 || (mask & 1u) != 0; }
HRESULT serialize_root_signature(const D3D12DDI_ROOT_SIGNATURE_0013* desc, std::vector<uint8_t>& out) noexcept;
#if defined(D3D12DDI_BUILD_VERSION_0119)
HRESULT serialize_root_signature_modern(const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100* desc,
                                        std::vector<uint8_t>& out) noexcept;
#endif

#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
// Harness-only entry points. The shell's DLL build never defines the macro, so none of these exist there.
ID3D12CommandQueue* harness_engine_queue(EngineQueue* queue) noexcept;   // no reference added
IUnknown* harness_engine_object(const void* storage) noexcept;           // the record's engine pointer
void harness_set_release_observer(DeviceContext* context, ReleaseObserver observer, void* user) noexcept;
uint32_t harness_pending_releases(DeviceContext* context) noexcept;
uint32_t harness_stuck_releases(DeviceContext* context) noexcept;
uint32_t harness_live_objects(DeviceContext* context) noexcept;
uint32_t harness_pending_initializations(DeviceContext* context) noexcept;
bool harness_retirement_lost(DeviceContext* context) noexcept;
// Castable formats: when set, the next copy_castable with a list fails with E_OUTOFMEMORY. The counts are the
// engine sizing queries since the process started (GetResourceAllocationInfo2, GetResourceAllocationInfo3)
// and the record copies not freed yet.
void harness_fail_next_castable_copy() noexcept;
uint64_t harness_legacy_sizing_calls() noexcept;
uint64_t harness_castable_sizing_calls() noexcept;
int64_t harness_live_castable_copies() noexcept;
// Submission retirement points that the retire policy left to the resource DDIs (set_retire_policy).
uint64_t harness_deferred_retire_points(DeviceContext* context) noexcept;
// Fault injection: completed_value returns value instead of the fence's (0 turns it off); the next retirement
// Signal of execute_command_lists is skipped and fails with E_FAIL after the engine's ExecuteCommandLists ran.
void harness_force_completed(EngineQueue* queue, uint64_t value) noexcept;
void harness_fail_next_signal(EngineQueue* queue) noexcept;
void harness_set_in_ddi_bound(DeviceContext* context, uint32_t milliseconds) noexcept;
// Called by CreateStateObject and AddToStateObject with the API description immediately before the engine's
// CreateStateObject or AddToStateObject (parent: the engine object grown from, null for a create), on the calling
// thread; null (the default) calls nothing. The description lives only for the call. Set it before the creates it
// watches, from the thread that makes them.
using StateObjectObserver = void (*)(const D3D12_STATE_OBJECT_DESC& desc, ID3D12StateObject* parent, void* user);
void harness_set_state_object_observer(StateObjectObserver observer, void* user) noexcept;
// Called by log_refusal with each line's text (without the "engine-ddi: " prefix) after the line was written, on the
// calling thread; null (the default) calls nothing. Process-wide, like the once-only lines it lets a test count.
using LogObserver = void (*)(const char* text, void* user);
void harness_set_log_observer(LogObserver observer, void* user) noexcept;
#endif

} // namespace engine_ddi
