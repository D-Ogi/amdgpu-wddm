/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// engine-ddi: deferred command-list replay (set_replay_policy, engine-ddi.h). Off (the default), every recording
// slot calls the engine list itself, as before the policy existed. On, a slot still validates, translates and
// reports on the calling thread, and then, instead of the engine call, writes an entry into the ring of the calling
// thread: the engine list, a copy of the call (a lambda that captures values only) and a copy of every array and
// descriptor the engine reads through a pointer. The ring's worker thread makes the engine calls in order.
//
// Topology: one ring per (device, recording thread), each with one worker thread, up to the policy's ring cap; a
// thread beyond the cap records directly. A list's entries are a subsequence of its thread's ring, so the order
// within a list is the thread's program order; a list recorded by another thread later first waits for its entries
// on the old ring (Drain::Switch). A ring is one fixed region: no allocation per call, at most rings x ring_bytes
// per device, the space recycled as the worker advances.
//
// Close is itself an entry, the list's last (close_list). Drains make published entries replay before the caller
// continues: a list's entries (drain_list) before its Reset, ExecuteBundle, ExecuteCommandLists and destroy, a direct
// call, or a move to another ring; a pool's last Close entry on each ring (drain_closes) before the pool's reset and a
// Reset into it, since the engine Close reaches the allocator; every ring's (drain_all) before the destroy of
// adopted/linear backings, presented sources, state objects, a command pool's destroy (or its reset while a list of it
// is open), and SetPipelineStackSize, whose value the engine reads at record time. Destroys of ordinary non-adopted
// resources/heaps and pure COM objects (pipelines, root signatures, descriptor/query heaps, command signatures) defer
// release behind each ring's published watermark (replay_defer_release) instead of blocking on Drain::Destroy. A drain
// waits as long as it takes (a line every second names what it waits for), and gives up only when the worker thread no
// longer exists.
//
// Priority: a worker runs at its owner thread's level. A drain that waits past its spin and boost delay lifts the
// worker one level above the waiting thread until the last such wait ends: the waiter is blocked on the worker's
// calls, which would otherwise compete at the waiter's own level (or below) with every other thread of the process.
//
// Ownership, the rules the code keeps:
//   R1 Published entries are immutable; the producer writes only free space.
//   R2 An engine list is touched by one thread at a time; the hand-overs are a publish (to the worker) and a drain
//      (back to the caller). The one exception is QueryInterface for List1 and later at encode, which only
//      increments the list's reference count atomically (vkd3d-proton, d3d12_command_list_QueryInterface).
//   R3 An engine object named by a pending entry is alive: destroys either wait for every ring (drain_all, for
//      adopted/linear backings, present copies, and state objects) or defer COM release and backing_release behind
//      every ring's published watermark (replay_defer_release), reaped on DDI threads only (never on workers).
//   R4 The worker makes no context (HCONTEXT) operation and no error, table or removal callback: the shell's worker
//      hook runs it in a scope that admits only the runtime callbacks recording needs (hosted-dispatch.h).
//   R5 A lambda calls engine methods only: no hook, no engine-ddi lock, no record write. The one exception is the
//      Close entry, which stores a failure into its list's close_hr (atomic; a drain of the list reads it).
//   R6 No engine-ddi lock is held while a drain waits; the worker takes no lock but its ring's (a leaf).
// Fields, writer -> readers:
//   DeviceContext::replay: set_replay_policy, before the device is used on another thread and at teardown -> every
//     slot. Replay::rings and count: the thread lookup under Replay::lock (count stored with release) -> drains.
//   ReplayRing producer fields (write, cached_done, snapshots, tag, owner): the owner thread; a ring passes to
//     another thread only under Replay::lock, after its owner thread has exited.
//   Ring bytes in [done, published): immutable, read by the worker. published: the producer (release). done: the
//     worker (seq_cst, after the entry's engine call returned). sleeping: the worker; wakers clear it by exchange.
//     next_wake: waiters under the ring's lock, the worker reads it lock-free. base_priority, applied_priority,
//     boosters, stuck_longest, stuck_run: under the ring's lock (the owner at creation and take-over, waiters
//     around and during a slow wait).
//   Replay::deferred_head (under Replay::deferred_lock, a leaf lock): replay_defer_release pushes, DDI-thread reaps
//     unlink; deferred_count / deferred_pso_count (release/acquire) gate the lock-free empty fast path and pso_off
//     flush; deferred_total / deferred_fallbacks are diagnostic counters read by summary().
//   CommandListRecord::replay_tail: the thread recording the list, or a drain of the list; other threads read it
//     after the application's own ordering (a list is not free-threaded). CommandListRecord::close_hr: the worker
//     (a failed Close), retained until list destruction and read after each drain. CommandPoolRecord::closing:
//     close_list, read by the pool's reset and by Reset after the application's ordering (an allocator is not
//     free-threaded either).
#pragma once
#include "entry.h"
#include "internal.h"
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

namespace engine_ddi {

// CommandListRecord::replay_tail: ((ring index + 1) << 56) | the ring position where the list's last entry ended.
inline constexpr uint64_t kReplayPositionMask = (uint64_t{1} << 56) - 1;

enum class Drain : uint32_t {
    Reset, Bundle, Ecl, Switch, Direct, Destroy, Pool, Closes, Stack, Space, Slots, Teardown, Count
};

// The start of every entry. run null: a skip to the end of the ring. size: the entry's bytes, a multiple of 16.
// pool_tag: BD-455 owner tag of the CommandPoolRecord the list is recording into (0 if none).
struct EntryHeader {
    void (*run)(const EntryHeader* entry) noexcept;
    uint32_t size;
    uint32_t pool_tag;
};
// 16 bytes on x64, 12 on x86 (the WoW64 shell); every offset below is computed from sizeof(EntryHeader), and an
// entry's size stays a multiple of 16 on both.
static_assert(sizeof(EntryHeader) == sizeof(void*) + 8, "entry header");

// The argument kinds of record(). Each is copied into the entry at encode and passed to the lambda as a pointer to
// the copy; a null source stays null, a non-null source with count 0 stays non-null.
template <class T> struct In {                  // count elements; the lambda gets const T*
    const T* data;
    size_t count;
};
template <class T> In<T> in(const T* data, size_t count) noexcept { return {data, count}; }
template <class T> struct Gather {              // count pointers to elements (ARRAY_OF_POINTERS); const T* const*
    const T* const* data;
    size_t count;
};
// CPU descriptors the engine reads at record time (OMSetRenderTargets, the clears): copied, on the calling thread,
// into slots of the ring's own non-shader-visible heap of that type; the lambda gets handles of the copies, with the
// call's shape kept (one handle for a range, else one per descriptor). An entry holds at most one Snap of each heap
// type (OMSetRenderTargets: one RTV and one DSV): replay_snapshot_ready makes room for each Snap's count alone.
struct Snap {
    const D3D12_CPU_DESCRIPTOR_HANDLE* handles;
    UINT count;
    D3D12_DESCRIPTOR_HEAP_TYPE type;
    BOOL range;
};
// The inputs of an acceleration structure build with every CPU structure they point to (raytracing tier 1.2): a
// bottom level's geometry descriptions (an array, or an array of pointers), the triangles and the linkage of each
// OMM_TRIANGLES geometry, an opacity micromap array's description and its histogram. The lambda gets the copied
// inputs, every pointer in them pointing into the same copy; a null source pointer stays null. A top level's
// instances are GPU memory, so its copy is the inputs alone. The slot validates the inputs before it records them.
struct BuildInputs {
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS* data;
};

// A ring's copies of CPU descriptors of one type: FIFO slots, each free again once the worker has passed the entry
// that named it (free_after). Producer-owned.
struct SnapshotHeap {
    ID3D12DescriptorHeap* heap;                 // engine heap, one reference; null until first use
    D3D12_CPU_DESCRIPTOR_HANDLE base;
    UINT increment;
    uint32_t capacity;
    uint32_t next;
    bool failed;                                // its creation failed: calls that need it are made directly
    uint64_t* free_after;                       // per slot: the ring position the worker must pass first
};

struct Replay;

// C4324: the shared fields sit on cache lines of their own on purpose.
#pragma warning(push)
#pragma warning(disable : 4324)
struct ReplayRing {
    // Fixed at creation.
    Replay* replay;
    uint8_t* bytes;
    uint64_t size;                              // a power of two
    uint64_t mask;
    uint64_t max_entry;                         // size / 8; a larger entry is made directly
    uint64_t tag;                               // (index + 1) << 56
    uint32_t index;
    HANDLE thread;
    WorkerStats* stats;                         // the worker's times (entry.h), null with the statistics off
    // The worker's priority (ring lock): the owner's level, the level set now, and the waits that lifted it.
    int base_priority;
    int applied_priority;
    uint32_t boosters;
    // The longest stretch a slow wait saw without the worker finishing an entry (QPC ticks), and the entry it was
    // running then (ring lock). The waiters measure it between their 2 ms slices, so it is a lower bound, short by up
    // to one slice as the timer rounds it (a 15.6 ms tick unless the process raised the timer resolution); the
    // worker pays nothing for it.
    uint64_t stuck_longest;
    void (*stuck_run)(const EntryHeader*) noexcept;
    // The producer: the owner thread, or under Replay::lock the thread that takes the ring over.
    uint64_t write;                             // the end of the last reserved entry
    uint64_t cached_done;                       // a value of done read earlier: done is at least this
    HANDLE owner;                               // SYNCHRONIZE handle of the owner thread, signalled once it exits
    DWORD owner_id;
    SnapshotHeap snapshots[4];                  // by D3D12_DESCRIPTOR_HEAP_TYPE; none for samplers
    std::atomic<uint64_t> entries{0};           // single writer, read by the summary lines
    std::atomic<uint64_t> entry_bytes{0};
    // The producer publishes, the worker reads.
    alignas(64) std::atomic<uint64_t> published{0};
    // The worker.
    alignas(64) std::atomic<uint64_t> done{0};
    std::atomic<void (*)(const EntryHeader*) noexcept> running{nullptr};   // the last entry started: stall lines
    std::atomic<uint64_t> worker_entries{0};
    std::atomic<uint64_t> sleeps{0};
    std::atomic<uint64_t> notifies{0};
    std::atomic<bool> stop{false};
    // The worker's futex word: 1 while it sleeps or is about to; a waker exchanges it to 0 and wakes it.
    alignas(64) std::atomic<uint32_t> sleeping{0};
    std::atomic<uint64_t> wakes{0};
    // Waiters (drains): the smallest target among them, and where they sleep.
    alignas(64) std::atomic<uint64_t> next_wake{UINT64_MAX};
    SRWLOCK lock = SRWLOCK_INIT;
    CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
};
#pragma warning(pop)

struct ReplayDrainCounter {
    std::atomic<uint64_t> calls{0};
    std::atomic<uint64_t> waits{0};
    std::atomic<uint64_t> qpc{0};               // QueryPerformanceCounter ticks spent waiting
    std::atomic<uint64_t> over_1ms{0};          // waits of 1 ms or more (a drain_all: its rings' waits together)
    std::atomic<uint64_t> over_10ms{0};
    std::atomic<uint64_t> over_50ms{0};
    std::atomic<uint64_t> longest{0};           // QPC ticks
};

// What the shell's last Present saw of the device's counters: the next Present's deltas are one frame's waits
// (present_frame, the "frame stall:" line). One device's presents come one at a time from the queue domain; the lock
// keeps a second presenter (another swap chain on another thread) from folding two frames into one line: it skips.
struct FrameMark {
    SRWLOCK lock = SRWLOCK_INIT;
    uint64_t qpc = 0;                           // the last Present; 0 before the first
    uint64_t frames = 0;                        // presents seen
    uint64_t stalls = 0;                        // frames of kFrameStallMilliseconds or more
    uint64_t long_waits = 0;
    uint64_t pso_waits = 0, pso_wait_qpc = 0, pso_consumer = 0, pso_consumer_qpc = 0;
    uint64_t waits[static_cast<size_t>(Drain::Count)]{};
    uint64_t wait_qpc[static_cast<size_t>(Drain::Count)]{};
};

struct ReplayDeferredRelease {
    ReplayDeferredRelease* next = nullptr;
    IUnknown* objects[2]{};
    Backing* backings[2]{};
    PsoJob* pso_job = nullptr;
    SlabSuballoc* slab_suballoc = nullptr;
    uint32_t mask = 0;                          // bit i: ring i must reach marks[i]
    uint64_t marks[kMaxReplayRings]{};
};
static_assert(kMaxReplayRings <= 32, "ReplayDeferredRelease::mask");

struct Replay {
    DeviceContext* context = nullptr;
    ReplayPolicy policy{};
    uint64_t serial = 0;                        // identity for the thread caches, never reused
    uint64_t qpf = 1;                           // QueryPerformanceFrequency
    uint64_t spin_ticks = 0;                    // the worker's spin before it yields
    uint64_t yield_ticks = 0;                   // then its yielding before it sleeps
    uint64_t wake_bytes = 0;                    // a publish wakes a sleeping worker once this much is pending
    uint32_t inline_threshold = 0;              // adaptive inline op threshold (0: always queue to worker)
    uint64_t qpc0 = 0, tsc0 = 0;                // QPC and TSC when the policy went on: thread cycles to time
    SRWLOCK lock = SRWLOCK_INIT;                // the thread lookup: rings, count, ring owners
    ReplayRing* rings[kMaxReplayRings]{};
    std::atomic<uint32_t> count{0};
    ReplayDrainCounter drains[static_cast<size_t>(Drain::Count)];
    std::atomic<uint64_t> oversize{0};          // entries over max_entry, made directly
    std::atomic<uint64_t> fallbacks{0};         // calls made directly because a snapshot heap was missing
    std::atomic<uint64_t> direct_lookups{0};    // thread lookups that found no ring: that thread records directly
    std::atomic<uint64_t> reclaimed{0};         // rings taken over from an exited thread
    std::atomic<uint64_t> stalls{0};            // stall lines
    std::atomic<uint64_t> ring_failures{0};     // rings that could not be created
    std::atomic<uint64_t> asleep_waits{0};      // slow waits that found the worker asleep with work behind it
    std::atomic<uint64_t> boosts{0};            // worker priority lifts by a waiting drain
    std::atomic<uint64_t> long_waits{0};        // ring waits of kLongWaitMilliseconds or more
    std::atomic<uint64_t> last_long_ticks{0};   // the latest long wait: its length and the entry the worker was in
    std::atomic<void (*)(const EntryHeader*) noexcept> last_long_run{nullptr};
    std::atomic<uint64_t> next_summary{UINT64_MAX};   // QPC of the next timed summary, after the one at close 64
    // Watermark-deferred object releases: avoids stop-the-world Drain::Destroy stalls on unrelated recording rings.
    SRWLOCK deferred_lock = SRWLOCK_INIT;
    ReplayDeferredRelease* deferred_head = nullptr;
    std::atomic<uint32_t> deferred_count{0};
    std::atomic<uint32_t> deferred_pso_count{0};
    std::atomic<uint64_t> deferred_total{0};
    std::atomic<uint64_t> deferred_fallbacks{0};
    // Adaptive short-list inline replay counters (updated once per list close/reset/promotion, never per draw).
    std::atomic<uint64_t> inline_lists{0};
    std::atomic<uint64_t> inline_ops{0};
    std::atomic<uint64_t> inline_promotions{0};
    FrameMark frame{};                          // the shell's Present: the frame-stall line (present_frame)
};

// The calling thread's ring for one Replay: serial names the Replay (0: none), ring is null for a direct thread.
struct ReplayThreadCache {
    uint64_t serial;
    ReplayRing* ring;
};
inline thread_local ReplayThreadCache t_replay{};

// replay.cpp.
ReplayRing* replay_thread_ring(Replay* replay) noexcept;               // the slow path of replay_ring
void replay_switch(Replay* replay, CommandListRecord* list) noexcept;  // Drain::Switch of the list's old ring
void replay_make_room(ReplayRing* ring, uint64_t until) noexcept;      // Drain::Space: waits until done >= until
void replay_wake(ReplayRing* ring) noexcept;
bool replay_fallback(ReplayRing* ring, CommandListRecord* list, bool oversize) noexcept;   // drains; false
bool replay_snapshot_ready(ReplayRing* ring, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count) noexcept;
void replay_snapshot(ReplayRing* ring, const Snap& snap, D3D12_CPU_DESCRIPTOR_HANDLE* out, uint64_t end) noexcept;
void replay_drain_list(Replay* replay, CommandListRecord* list, Drain kind) noexcept;
void replay_drain_closes(Replay* replay, const std::atomic<uint64_t>* closing) noexcept;
void replay_drain_all(Replay* replay, Drain kind) noexcept;
// Watermark-deferred release of COM objects, backings, and completed PSO jobs: snapshots each active ring's
// published watermark instead of stalling on Drain::Destroy, releasing synchronously when all rings are caught up
// or falling back to Drain::Destroy on OOM or backlog cap.
void replay_defer_release(DeviceContext* context, IUnknown* obj0, IUnknown* obj1,
                          Backing* b0, Backing* b1, PsoJob* pso_job = nullptr,
                          SlabSuballoc* slab_suballoc = nullptr) noexcept;
// Reaps up to budget deferred releases whose ring watermarks have all been passed (0 = unbounded; always on a DDI
// thread, never on a worker).
void replay_reap_deferred(Replay* replay, uint32_t budget = 0) noexcept;
// Drains rings if any deferred PSO jobs are pending, so pso_off never tears down PsoAsync under a live job.
void replay_flush_deferred_pso(DeviceContext* context) noexcept;
// BD-455: read-only wait for pending replay entries targeting a CommandPoolRecord without invoking policy.drained
// (used by object_debug_allocation_info, which never reports device errors or removes the device).
void replay_wait_pool_quiet(Replay* replay, const CommandPoolRecord* pool) noexcept;
// Teardown: drains every ring, stops and joins every worker, frees everything; the context's replay is null after.
void replay_off(DeviceContext* context) noexcept;

inline ReplayRing* replay_ring(Replay* replay) noexcept {
    const ReplayThreadCache& cache = t_replay;
    return cache.serial == replay->serial ? cache.ring : replay_thread_ring(replay);
}

// The list's entries replay before the caller goes on (a no-op with the policy off).
// A drain never consumes an engine Close failure. Its caller must refuse the operation and report on the
// appropriate runtime target: the recording list for Reset/Bundle, the device for ExecuteCommandLists.
inline HRESULT drain_list(CommandListRecord* list, Drain kind) noexcept {
    if (Replay* replay = list->h.device->replay) replay_drain_list(replay, list, kind);
    return list->close_hr.load(std::memory_order_relaxed);
}
// A pool's last Close entry on each ring (CommandPoolRecord::closing) has replayed.
inline void drain_closes(DeviceContext* context, const std::atomic<uint64_t>* closing) noexcept {
    if (Replay* replay = context->replay) replay_drain_closes(replay, closing);
}
// Every entry published so far, on every ring of the device.
inline void drain_all(DeviceContext* context, Drain kind) noexcept {
    if (Replay* replay = context->replay) replay_drain_all(replay, kind);
}
// Defers a single engine COM object behind active replay ring watermarks (or releases immediately when caught up).
inline void defer_release(DeviceContext* context, IUnknown* obj) noexcept {
    replay_defer_release(context, obj, nullptr, nullptr, nullptr, nullptr);
}
// Wakes the worker of the ring that holds an entry ending at tail (a list's replay_tail), if it sleeps.
inline void wake_for(Replay* replay, uint64_t tail) noexcept {
    ReplayRing* r = replay->rings[(tail >> 56) - 1];
    // Establish C++11 Dekker ordering between a prior release publish and the sleeping load so a worker
    // entering WaitOnAddress cannot miss a CloseCommandList burst that was below wake_bytes.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (r->sleeping.load(std::memory_order_seq_cst)) replay_wake(r);
}

namespace replay_detail {
constexpr size_t align_up(size_t value, size_t alignment) noexcept { return (value + alignment - 1) & ~(alignment - 1); }

// Entry layout: header, engine list, the lambda, one offset per argument (from the entry's start, 0 for null), then
// the arguments' copies.
template <class F, size_t N> struct Layout {
    static constexpr size_t kList = sizeof(EntryHeader);
    static constexpr size_t kF = align_up(kList + sizeof(void*), alignof(F));
    static constexpr size_t kOffsets = align_up(kF + sizeof(F), alignof(uint32_t));
    static constexpr size_t kFixed = kOffsets + sizeof(uint32_t) * N;
};

template <class A> struct Arg;
template <class T> struct Arg<In<T>> {
    using type = const T*;
    static constexpr size_t kAlign = alignof(T) > 8 ? alignof(T) : 8;
    static bool bytes(const In<T>& a, size_t limit, size_t* out) noexcept {
        if (a.count > limit / sizeof(T)) return false;
        *out = a.count * sizeof(T);
        return true;
    }
    static bool ready(ReplayRing*, const In<T>&) noexcept { return true; }
    static bool present(const In<T>& a) noexcept { return a.data != nullptr; }
    static type source(const In<T>& a) noexcept { return a.data; }
    static void put(ReplayRing*, uint8_t* dst, const In<T>& a, uint64_t) noexcept {
        if (a.count) std::memcpy(dst, a.data, a.count * sizeof(T));
    }
    static type at(const uint8_t* entry, uint32_t offset) noexcept {
        return offset ? reinterpret_cast<const T*>(entry + offset) : nullptr;
    }
};
// The pointers first (into this entry, so valid while it is pending), then the elements they point to.
template <class T> struct Arg<Gather<T>> {
    using type = const T* const*;
    static constexpr size_t kAlign = alignof(T) > 8 ? alignof(T) : 8;
    static size_t items(size_t count) noexcept { return align_up(count * sizeof(const T*), kAlign); }
    static bool bytes(const Gather<T>& a, size_t limit, size_t* out) noexcept {
        if (a.count > limit / (sizeof(const T*) + sizeof(T) + kAlign)) return false;
        *out = items(a.count) + a.count * sizeof(T);
        return true;
    }
    static bool ready(ReplayRing*, const Gather<T>&) noexcept { return true; }
    static bool present(const Gather<T>& a) noexcept { return a.data != nullptr; }
    static type source(const Gather<T>& a) noexcept { return a.data; }
    static void put(ReplayRing*, uint8_t* dst, const Gather<T>& a, uint64_t) noexcept {
        uint8_t* item = dst + items(a.count);
        for (size_t i = 0; i < a.count; ++i, item += sizeof(T)) {
            const T* p = nullptr;
            if (a.data[i]) {
                std::memcpy(item, a.data[i], sizeof(T));
                p = reinterpret_cast<const T*>(item);
            }
            std::memcpy(dst + i * sizeof(p), &p, sizeof(p));
        }
    }
    static type at(const uint8_t* entry, uint32_t offset) noexcept {
        return offset ? reinterpret_cast<const T* const*>(entry + offset) : nullptr;
    }
};
template <> struct Arg<Snap> {
    using type = const D3D12_CPU_DESCRIPTOR_HANDLE*;
    static constexpr size_t kAlign = 8;
    static size_t handles(const Snap& s) noexcept { return s.range ? (s.count ? 1u : 0u) : s.count; }
    static bool bytes(const Snap& s, size_t limit, size_t* out) noexcept {
        if (handles(s) > limit / sizeof(D3D12_CPU_DESCRIPTOR_HANDLE)) return false;
        *out = handles(s) * sizeof(D3D12_CPU_DESCRIPTOR_HANDLE);
        return true;
    }
    static bool ready(ReplayRing* r, const Snap& s) noexcept {
        return !s.handles || !s.count || replay_snapshot_ready(r, s.type, s.count);
    }
    // Direct entry never lazily creates a snapshot heap (which calls CreateDescriptorHeap / WDDM): it admits
    // Snap only when the ring's snapshot heap for s.type is already live; otherwise it declines to EntryThunk.
    static bool ready_direct(ReplayRing* r, const Snap& s) noexcept {
        if (!s.handles || !s.count) return true;
        if (s.type < 0 || s.type >= 4) return false;
        const SnapshotHeap& sh = r->snapshots[s.type];
        return s.count <= sh.capacity && sh.heap != nullptr;
    }
    static bool present(const Snap& s) noexcept { return s.handles != nullptr; }
    static type source(const Snap& s) noexcept { return s.handles; }
    static void put(ReplayRing* r, uint8_t* dst, const Snap& s, uint64_t end) noexcept {
        if (s.count) replay_snapshot(r, s, reinterpret_cast<D3D12_CPU_DESCRIPTOR_HANDLE*>(dst), end);
    }
    static type at(const uint8_t* entry, uint32_t offset) noexcept {
        return offset ? reinterpret_cast<const D3D12_CPU_DESCRIPTOR_HANDLE*>(entry + offset) : nullptr;
    }
};
// The inputs, then for an opacity micromap array its description and histogram, or for a bottom level the pointer
// table (ARRAY_OF_POINTERS only), the geometry descriptions, and the triangles and linkage of each OMM_TRIANGLES
// geometry in geometry order. Every piece starts on 8 bytes. bytes and put walk the source the same way. The new
// union members are read and written through raytracing-tier12.h.
template <> struct Arg<BuildInputs> {
    using Inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS;
    using Geometry = D3D12_RAYTRACING_GEOMETRY_DESC;
    using Triangles = D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC;
    using Linkage = rt12::Linkage;
    using OmmArray = rt12::ArrayDesc;
    using Histogram = rt12::HistogramEntry;
    using type = const Inputs*;
    static constexpr size_t kAlign = 8;
    static size_t piece(size_t bytes) noexcept { return align_up(bytes, 8); }
    static bool omm_array(const Inputs& in) noexcept {
        return static_cast<UINT>(in.Type) == rt12::kOmmArrayType && rt12::array_desc(in);
    }
    static bool pointers(const Inputs& in) noexcept {
        return in.DescsLayout == D3D12_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS;
    }
    static bool geometries(const Inputs& in) noexcept {
        return in.Type == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL &&
               (pointers(in) ? in.ppGeometryDescs != nullptr : in.pGeometryDescs != nullptr);
    }
    static const Geometry* geometry(const Inputs& in, size_t i) noexcept {
        return pointers(in) ? in.ppGeometryDescs[i] : &in.pGeometryDescs[i];
    }
    static bool omm(const Geometry* g) noexcept { return g && static_cast<UINT>(g->Type) == rt12::kOmmTrianglesType; }
    static bool bytes(const BuildInputs& a, size_t limit, size_t* out) noexcept {
        *out = 0;
        if (!a.data) return true;
        const Inputs& in = *a.data;
        size_t total = piece(sizeof(Inputs));
        if (omm_array(in)) {
            const OmmArray& d = *rt12::array_desc(in);
            if (d.NumOmmHistogramEntries > limit / sizeof(Histogram)) return false;
            total += piece(sizeof(OmmArray));
            if (d.pOmmHistogram) total += piece(d.NumOmmHistogramEntries * sizeof(Histogram));
        } else if (geometries(in)) {
            if (in.NumDescs > limit / (sizeof(Geometry) + sizeof(const Geometry*))) return false;
            if (pointers(in)) total += piece(in.NumDescs * sizeof(const Geometry*));
            total += piece(in.NumDescs * sizeof(Geometry));
            for (UINT i = 0; i < in.NumDescs && total <= limit; ++i) {
                const Geometry* g = geometry(in, i);
                if (!omm(g)) continue;
                const rt12::OmmTriangles t = rt12::omm_triangles(*g);
                if (t.pTriangles) total += piece(sizeof(Triangles));
                if (t.pOmmLinkage) total += piece(sizeof(Linkage));
            }
        }
        if (total > limit) return false;
        *out = total;
        return true;
    }
    static bool ready(ReplayRing*, const BuildInputs&) noexcept { return true; }
    static bool present(const BuildInputs& a) noexcept { return a.data != nullptr; }
    static type source(const BuildInputs& a) noexcept { return a.data; }
    template <class T> static const T* copy(uint8_t*& cursor, const T* src) noexcept {
        if (!src) return nullptr;
        std::memcpy(cursor, src, sizeof(T));
        const T* p = reinterpret_cast<const T*>(cursor);
        cursor += piece(sizeof(T));
        return p;
    }
    static void put(ReplayRing*, uint8_t* dst, const BuildInputs& a, uint64_t) noexcept {
        const Inputs& src = *a.data;
        Inputs in = src;
        uint8_t* cursor = dst + piece(sizeof(Inputs));
        if (omm_array(src)) {
            OmmArray d = *rt12::array_desc(src);
            uint8_t* desc = cursor;
            cursor += piece(sizeof(OmmArray));
            if (d.pOmmHistogram) {
                const size_t n = d.NumOmmHistogramEntries * sizeof(Histogram);
                if (n) std::memcpy(cursor, d.pOmmHistogram, n);
                d.pOmmHistogram = reinterpret_cast<const Histogram*>(cursor);
                cursor += piece(n);
            }
            std::memcpy(desc, &d, sizeof(d));
            rt12::set_array_desc(in, reinterpret_cast<const OmmArray*>(desc));
        } else if (geometries(src)) {
            const size_t n = src.NumDescs;
            uint8_t* table = nullptr;
            if (pointers(src)) {
                table = cursor;
                cursor += piece(n * sizeof(const Geometry*));
            }
            uint8_t* items = cursor;
            cursor += piece(n * sizeof(Geometry));
            for (size_t i = 0; i < n; ++i) {
                const Geometry* g = geometry(src, i);
                const Geometry* p = nullptr;
                if (g) {
                    Geometry copied = *g;
                    if (omm(g)) {
                        const rt12::OmmTriangles t = rt12::omm_triangles(*g);
                        rt12::set_omm_triangles(copied, {copy(cursor, t.pTriangles), copy(cursor, t.pOmmLinkage)});
                    }
                    std::memcpy(items + i * sizeof(Geometry), &copied, sizeof(copied));
                    p = reinterpret_cast<const Geometry*>(items + i * sizeof(Geometry));
                }
                if (table) std::memcpy(table + i * sizeof(p), &p, sizeof(p));
            }
            if (table) in.ppGeometryDescs = reinterpret_cast<const Geometry* const*>(table);
            else in.pGeometryDescs = reinterpret_cast<const Geometry*>(items);
        }
        std::memcpy(dst, &in, sizeof(in));
    }
    static type at(const uint8_t* entry, uint32_t offset) noexcept {
        return offset ? reinterpret_cast<const Inputs*>(entry + offset) : nullptr;
    }
};

template <size_t N> struct Plan {
    size_t total;
    uint32_t offsets[N + 1];
    bool oversize;                              // over max_entry
    bool unready;                               // a snapshot heap is missing
};
template <bool Direct = false, class A, size_t N> void plan(Plan<N>& p, size_t i, ReplayRing* r, const A& a) noexcept {
    size_t bytes = 0;
    if (p.oversize || p.unready) return;
    // max_entry is a ring size / 8, at most 8 MiB (set_replay_policy), so it fits a 32-bit size_t.
    if (!Arg<A>::bytes(a, static_cast<size_t>(r->max_entry), &bytes)) {
        p.oversize = true;
        return;
    }
    bool arg_ready = true;
    if constexpr (Direct && requires { Arg<A>::ready_direct(r, a); })
        arg_ready = Arg<A>::ready_direct(r, a);
    else
        arg_ready = Arg<A>::ready(r, a);
    if (!arg_ready) {
        p.unready = true;
        return;
    }
    if (!Arg<A>::present(a)) return;
    p.total = align_up(p.total, Arg<A>::kAlign);
    p.offsets[i] = static_cast<uint32_t>(p.total);
    p.total += bytes;
    if (p.total > r->max_entry) p.oversize = true;
}

template <class F, class... A, size_t... I> void run(const uint8_t* entry, std::index_sequence<I...>) noexcept {
    using L = Layout<F, sizeof...(A)>;
    ID3D12GraphicsCommandList* list = nullptr;
    std::memcpy(&list, entry + L::kList, sizeof(list));
    [[maybe_unused]] uint32_t offsets[sizeof...(A) + 1]{};
    std::memcpy(offsets, entry + L::kOffsets, sizeof(uint32_t) * sizeof...(A));
    const F& f = *std::launder(reinterpret_cast<const F*>(entry + L::kF));
    f(list, Arg<A>::at(entry, offsets[I])...);
}
template <class F, class... A> void run_entry(const EntryHeader* entry) noexcept {
    run<F, A...>(reinterpret_cast<const uint8_t*>(entry), std::index_sequence_for<A...>{});
}

// The calling thread owns r. Room for the entry (and a skip to the ring's end before it, when it would straddle
// the end), waiting for the worker when the ring is full; returns where the entry starts, write is its end.
inline uint8_t* reserve(ReplayRing* r, size_t size) noexcept {
    uint64_t pos = r->write;
    const uint64_t index = pos & r->mask;
    const uint64_t skip = index + size > r->size ? r->size - index : 0;
    const uint64_t end = pos + skip + size;
    if (end - r->cached_done > r->size) {
        r->cached_done = r->done.load(std::memory_order_acquire);
        if (end - r->cached_done > r->size) replay_make_room(r, end - r->size);
    }
    if (skip) {
        const EntryHeader h{nullptr, static_cast<uint32_t>(skip), 0};
        std::memcpy(r->bytes + index, &h, sizeof(h));
        pos += skip;
    }
    r->write = end;
    return r->bytes + (pos & r->mask);
}

inline void publish(ReplayRing* r, CommandListRecord* l, uint64_t end, size_t size) noexcept {
    // Fast path: cached_done is producer-owned and monotonically <= done, so after the first entry of a list,
    // end - cached_done < wake_bytes guarantees end - done < wake_bytes without an expensive locked RMW (seq_cst
    // store) or cross-core read of done/sleeping. On a list's first entry (replay_tail == 0), wake a sleeping worker
    // immediately so lightweight command lists (< wake_bytes) overlap worker replay with recording instead of waiting
    // until CloseCommandList. Once end - cached_done reaches wake_bytes, refresh cached_done once; if the worker has
    // kept up, stay on the plain release store. Only on a list's first entry or when at least wake_bytes are genuinely
    // pending beyond done do we emit the full Dekker seq_cst store + sleeping load so a worker going to sleep cannot
    // miss the burst.
    const uint64_t wake_bytes = r->replay->wake_bytes;
    bool check_wake = (l->replay_tail.load(std::memory_order_relaxed) == 0);
    if (!check_wake && end - r->cached_done >= wake_bytes) {
        r->cached_done = r->done.load(std::memory_order_acquire);
        check_wake = (end - r->cached_done >= wake_bytes);
    }
    if (check_wake) {
        r->published.store(end, std::memory_order_seq_cst);
    } else {
        r->published.store(end, std::memory_order_release);
    }
    if (l->replay_inline_ops && l->replay_inline_ops != UINT32_MAX) {
        r->replay->inline_promotions.fetch_add(1, std::memory_order_relaxed);
        r->replay->inline_ops.fetch_add(l->replay_inline_ops, std::memory_order_relaxed);
        l->replay_inline_ops = UINT32_MAX;
    }
    l->inline_budget = 0;
    l->replay_tail.store(r->tag | end, std::memory_order_relaxed);
    r->entries.store(r->entries.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    r->entry_bytes.store(r->entry_bytes.load(std::memory_order_relaxed) + size, std::memory_order_relaxed);
    if (check_wake && r->sleeping.load(std::memory_order_seq_cst))
        replay_wake(r);
}

// Direct: the direct entry's encode, which leaves an entry it cannot write to the slot (no fallback drain here; the
// slot's own record makes it).
template <bool Direct = false, class F, class... A, size_t... I>
bool encode(ReplayRing* r, CommandListRecord* l, const F& f, std::index_sequence<I...>, const A&... args) noexcept {
    using L = Layout<F, sizeof...(A)>;
    Plan<sizeof...(A)> p{L::kFixed, {}, false, false};
    (plan<Direct>(p, I, r, args), ...);
    if (p.oversize || p.unready) return Direct ? false : replay_fallback(r, l, p.oversize);
    const size_t size = align_up(p.total, 16);
    uint8_t* e = reserve(r, size);
    const uint64_t end = r->write;
    const EntryHeader h{&run_entry<F, A...>, static_cast<uint32_t>(size), l->pool_tag};
    std::memcpy(e, &h, sizeof(h));
    ID3D12GraphicsCommandList* list = l->list();
    std::memcpy(e + L::kList, &list, sizeof(list));
    new (e + L::kF) F(f);
    std::memcpy(e + L::kOffsets, p.offsets, sizeof(uint32_t) * sizeof...(A));
    ((p.offsets[I] ? Arg<A>::put(r, e + p.offsets[I], args, end) : void()), ...);
    publish(r, l, end, size);
    return true;
}
} // namespace replay_detail

// A recording slot's engine call. f(list, args...) receives the engine list and, for each argument, a pointer to
// its data: the caller's own with the policy off or on a thread without a ring, the entry's copy on the worker.
// f captures values only (scalars, engine pointers resolved on the calling thread, translated structures).
// NeedsPoolTag=false is reserved for verified pure-CPU state setters that never allocate WDDM/Vulkan BOs.
template <bool NeedsPoolTag = true, class F, class... A>
void record(CommandListRecord* l, const F& f, const A&... args) noexcept {
    static_assert(std::is_trivially_copyable_v<F> && std::is_trivially_destructible_v<F> && alignof(F) <= 16,
                  "a replay lambda captures plain values only");
    if (Replay* replay = l->h.device->replay) {
        const uint32_t threshold = replay->inline_threshold;
        const uint64_t tail = l->replay_tail.load(std::memory_order_relaxed);
        if (threshold && !tail && l->replay_inline_ops < threshold) {
            ++l->replay_inline_ops;
            if (l->inline_budget - 1u < UINT32_MAX - 1u) --l->inline_budget;
            if constexpr (NeedsPoolTag) {
                PoolTagScope tag_scope(l->h.device, l->pool_tag);
                f(l->list(), replay_detail::Arg<A>::source(args)...);
            } else {
                f(l->list(), replay_detail::Arg<A>::source(args)...);
            }
            return;
        }
        ReplayRing* r = replay_ring(replay);
        if (tail && (tail & ~kReplayPositionMask) != (r ? r->tag : 0)) replay_switch(replay, l);
        if (r && replay_detail::encode(r, l, f, std::index_sequence_for<A...>{}, args...)) return;
    }
    if constexpr (NeedsPoolTag) {
        PoolTagScope tag_scope(l->h.device, l->pool_tag);
        f(l->list(), replay_detail::Arg<A>::source(args)...);
    } else {
        f(l->list(), replay_detail::Arg<A>::source(args)...);
    }
}

// Fast-Path 1D / 1F direct entry for verified pure-CPU, zero-FP state setters (never call WDDM/Vulkan, never allocate
// BOs, never do floating-point arithmetic): when untraced and admitted (c->direct) and either deferred replay is
// off or this list still has inline_budget > 0, calls the engine list directly with zero EntryThunk, zero
// RecordingScope, zero ApiThunk and zero PoolTagScope. When replay is active and inline_budget == 0 (promoted or
// threshold == 0), encodes directly into this thread's replay ring in exact order.
template <class F, class... A>
__forceinline bool record_direct_pure(EntryTimer& timer, D3D12DDI_HCOMMANDLIST h, const F& f,
                                      const A&... args) noexcept {
    static_assert(std::is_trivially_copyable_v<F> && std::is_trivially_destructible_v<F> && alignof(F) <= 16,
                  "a replay lambda captures plain values only");
    auto* l = record_of<CommandListRecord>(h.pDrvPrivate, Tag::CommandList);
    if (!l || !l->recording) {
        timer.miss(DirectMiss::Record);
        return false;
    }
    DeviceContext* c = l->h.device;
    if (!c->direct.load(std::memory_order_acquire)) {
        timer.miss(DirectMiss::Admission);
        return false;
    }
    Replay* replay = c->replay;
    if (!replay) {
        f(l->list(), replay_detail::Arg<A>::source(args)...);
        timer.direct();
        return true;
    }
    if (l->inline_budget - 1u < UINT32_MAX - 1u) {
        --l->inline_budget;
        ++l->replay_inline_ops;
        f(l->list(), replay_detail::Arg<A>::source(args)...);
        timer.direct();
        return true;
    }
    const ReplayThreadCache& cache = t_replay;
    if (cache.serial != replay->serial || !cache.ring) {
        timer.miss(DirectMiss::Ring);
        return false;
    }
    ReplayRing* r = cache.ring;
    const uint64_t tail = l->replay_tail.load(std::memory_order_relaxed);
    if (tail && (tail & ~kReplayPositionMask) != r->tag) {
        timer.miss(DirectMiss::Switch);
        return false;
    }
    if (!replay_detail::encode<true>(r, l, f, std::index_sequence_for<A...>{}, args...)) {
        timer.miss(DirectMiss::Encode);
        return false;
    }
    timer.direct();
    return true;
}

// Fast-Path 1F direct entry for command-list ops that may emit Vulkan/PM4 commands, grow CS BOs via WDDM callbacks,
// or run lazy FP dynamic-state flushes (DrawInstanced, DrawIndexedInstanced, Dispatch, SetPipelineState,
// SetDescriptorHeaps, OMSetRenderTargets): executes inline under lightweight RuntimeDomain::DirectScope (inline
// domain + MXCSR/x87 FP-exception masking, zero EntryThunk/ApiThunk/HostedInstanceBootstrap/DeviceEngineScope/
// try-catch, zero double-bounce under K=384/K=65536) + zero-call TLS PoolTagScope, and switches seamlessly to
// direct replay-ring encoding once inline_budget reaches 0.
template <bool CheckMarkers = true, class F, class... A>
__forceinline bool record_direct_scoped(EntryTimer& timer, D3D12DDI_HCOMMANDLIST h, const F& f,
                                        const A&... args) noexcept {
    static_assert(std::is_trivially_copyable_v<F> && std::is_trivially_destructible_v<F> && alignof(F) <= 16,
                  "a replay lambda captures plain values only");
    auto* l = record_of<CommandListRecord>(h.pDrvPrivate, Tag::CommandList);
    if (!l || !l->recording) {
        timer.miss(DirectMiss::Record);
        return false;
    }
    if constexpr (CheckMarkers) {
        if (l->marker_flags) {
            timer.miss(DirectMiss::Admission);
            return false;
        }
    }
    DeviceContext* c = l->h.device;
    if (!c->direct.load(std::memory_order_acquire)) {
        timer.miss(DirectMiss::Admission);
        return false;
    }
    Replay* replay = c->replay;
    const bool inline_now = !replay || (l->inline_budget - 1u < UINT32_MAX - 1u);
    if (inline_now) {
        const bc250::umd::RuntimeDomain* domain = c->direct_domain.load(std::memory_order_acquire);
        if (domain) {
            bc250::umd::RuntimeDomain::DirectScope dom(*domain);
            if (!dom.entered()) {
                timer.miss(DirectMiss::Admission);
                return false;
            }
            if (replay) {
                --l->inline_budget;
                ++l->replay_inline_ops;
            }
            PoolTagScope tag_scope(c, l->pool_tag);
            f(l->list(), replay_detail::Arg<A>::source(args)...);
        } else {
            if (replay) {
                --l->inline_budget;
                ++l->replay_inline_ops;
            }
            PoolTagScope tag_scope(c, l->pool_tag);
            f(l->list(), replay_detail::Arg<A>::source(args)...);
        }
        timer.direct();
        return true;
    }
    const ReplayThreadCache& cache = t_replay;
    if (cache.serial != replay->serial || !cache.ring) {
        timer.miss(DirectMiss::Ring);
        return false;
    }
    ReplayRing* r = cache.ring;
    const uint64_t tail = l->replay_tail.load(std::memory_order_relaxed);
    if (tail && (tail & ~kReplayPositionMask) != r->tag) {
        timer.miss(DirectMiss::Switch);
        return false;
    }
    if (!replay_detail::encode<true>(r, l, f, std::index_sequence_for<A...>{}, args...)) {
        timer.miss(DirectMiss::Encode);
        return false;
    }
    timer.direct();
    return true;
}

// The direct entry (engine-ddi.h, "Entry path"): record()'s deferred half for a call that comes straight from the
// runtime's table, without the shell's entry. Used for FP-bearing ops (RsSetViewports) that must stay inside
// RecordingScope (MXCSR masking) when executing inline, and encode directly into the ring once promoted.
template <class F, class... A>
__forceinline bool record_direct(EntryTimer& timer, D3D12DDI_HCOMMANDLIST h, const F& f, const A&... args) noexcept {
    static_assert(std::is_trivially_copyable_v<F> && std::is_trivially_destructible_v<F> && alignof(F) <= 16,
                  "a replay lambda captures plain values only");
    auto* l = record_of<CommandListRecord>(h.pDrvPrivate, Tag::CommandList);
    if (!l || !l->recording) {
        timer.miss(DirectMiss::Record);
        return false;
    }
    if (l->marker_flags) {
        timer.miss(DirectMiss::Admission);
        return false;
    }
    DeviceContext* c = l->h.device;
    if (!c->direct.load(std::memory_order_acquire)) {
        timer.miss(DirectMiss::Admission);
        return false;
    }
    Replay* replay = c->replay;
    if (!replay) {
        timer.miss(DirectMiss::Replay);
        return false;
    }
    if (l->inline_budget - 1u < UINT32_MAX - 1u) {
        timer.miss(DirectMiss::Replay);
        return false;
    }
    const ReplayThreadCache& cache = t_replay;
    if (cache.serial != replay->serial || !cache.ring) {
        timer.miss(DirectMiss::Ring);
        return false;
    }
    ReplayRing* r = cache.ring;
    const uint64_t tail = l->replay_tail.load(std::memory_order_relaxed);
    if (tail && (tail & ~kReplayPositionMask) != r->tag) {
        timer.miss(DirectMiss::Switch);
        return false;
    }
    if (!replay_detail::encode<true>(r, l, f, std::index_sequence_for<A...>{}, args...)) {
        timer.miss(DirectMiss::Encode);
        return false;
    }
    timer.direct();
    return true;
}

} // namespace engine_ddi
