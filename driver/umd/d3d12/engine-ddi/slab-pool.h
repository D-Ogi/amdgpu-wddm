/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// engine-ddi: PrivateCommittedSlabPool - suballocates eligible private GPU-only (L1, NOT_AVAILABLE)
// committed resources <= 2 MiB inside 16 MiB 2 MiB-aligned slabs so games avoid thousands of per-resource
// kernel allocations, VidMm zero-fills, and 4 KiB PTE churn.
#pragma once
#include "internal.h"
#include <vector>

namespace engine_ddi {

inline constexpr uint64_t kSlabDefaultBytes = uint64_t{16} << 20;      // 16 MiB per slab (8 x 2 MiB large-page PTEs)
inline constexpr uint64_t kSlabDefaultMaxItem = uint64_t{2} << 20;     // 2 MiB max suballocated committed item
inline constexpr uint64_t kSlabPreferredAlign = uint64_t{2} << 20;     // 2 MiB VA alignment for Level-1 large pages
inline constexpr uint64_t kSlabGranularity = 4096;                     // 4 KiB minimum suballocation granularity
inline constexpr uint64_t kSlabMaxItemAlign = 65536;                   // 64 KiB max item alignment (4 MiB MSAA stays dedicated)
inline constexpr uint32_t kSlabDefaultCachedEmpty = 0;                 // retire empty slabs cleanly to return VRAM

struct SlabFreeRange {
    uint64_t offset;
    uint64_t size;
    bool dirty;
};

struct Slab {
    SlabPool* pool = nullptr;
    Backing* backing = nullptr;
    ID3D12Resource* clear_buf = nullptr;                // 16 MiB placed BUFFER at offset 0 for GPU zero-clear on dirty reuse
    uint64_t byte_size = 0;
    std::vector<SlabFreeRange> free_ranges;             // sorted by offset; guarded by pool->alloc_lock
    uint32_t live_children = 0;                         // guarded by pool->alloc_lock (includes active GPU init pins)
    bool empty_cached = false;                          // guarded by pool->alloc_lock
    bool freelist_damaged = false;                      // set if freelist_free OOM'd; forces retirement at live_children==0

    // Fast read-only hint for slab_pool_acquire (updated under pool->residency_lock; never nests alloc_lock/residency_lock).
    // 1 while slab backing has never been evicted (import_memory's paging fence orders internal GPU work via
    // order_internal_submission) or has completed a synchronous S_OK MakeResident since its last eviction.
    std::atomic<uint32_t> acquire_ready{1};

    // Residency state guarded by pool->residency_lock (never nested with pool->alloc_lock).
    bool virgin_hold = true;                            // true from import_memory until first runtime MakeResident/Evict
    bool ever_evicted = false;                          // true once kernel_residency_refs has ever dropped back to 0
    uint32_t resident_children = 0;                     // live children with residency_count > 0
    uint32_t pending_init_children = 0;                 // children with queued or in-flight GPU init on this slab
    uint32_t kernel_residency_refs = 0;                 // VidMm residency refs held via runtime MakeResidentCb
    bool pending_sync = false;                          // true while a kernel MakeResidentCb returned E_PENDING and no S_OK followed
    uint32_t residency_in_flight = 0;                   // non-zero while a kernel MakeResident/Evict touching this slab is active
};

struct SlabSuballoc {
    SlabPool* pool = nullptr;
    Slab* slab = nullptr;
    uint64_t offset = 0;
    uint64_t size = 0;
    bool was_dirty = false;
    std::atomic<uint32_t> owner_refs{2};                // 1 for HeapRecord + 1 for ResourceRecord
    uint32_t residency_count = 0;                       // guarded by pool->residency_lock
    bool in_init_queue = false;                         // true while holding a pending_init_children pin; init_lock/residency_lock
    IUnknown* deferred_res = nullptr;                   // held until both HeapRecord and ResourceRecord are destroyed
    IUnknown* deferred_heap = nullptr;
    PendingRelease* release_node = nullptr;             // pre-allocated at acquire so destroy never allocates
    PendingRelease* init_node = nullptr;                // pre-allocated at pin_init so flush_initializations never allocates
};

// The transaction of one MakeResident or Evict (slab-pool.cpp): the suballocations and slabs of the batch, and what
// each step of the transaction learned about them.
struct ResidencyTx;

struct SlabPool {
    DeviceContext* context = nullptr;
    uint64_t slab_bytes = kSlabDefaultBytes;
    uint64_t max_item_bytes = kSlabDefaultMaxItem;
    uint32_t max_cached_empty = kSlabDefaultCachedEmpty;
    void* evict_cookie = nullptr;
    HRESULT (APIENTRY* evict_slab)(void* cookie, D3DKMT_HANDLE allocation, uint32_t count) = nullptr;

    SRWLOCK alloc_lock = SRWLOCK_INIT;                  // guards slabs, cached_empty_count, draining, Slab::free_ranges/live_children
    std::vector<Slab*> slabs;
    uint32_t cached_empty_count = 0;
    bool draining = false;

    SRWLOCK residency_lock = SRWLOCK_INIT;              // guards SlabSuballoc::residency_count and Slab residency fields
    uint32_t residency_epoch = 0;                       // pool-level WaitOnAddress target (UAF-proof across Slab frees)
    // One finished transaction kept for the next MakeResident or Evict, with the room its lists grew to, so a call on
    // a warm pool takes no heap block. A call that finds the place empty makes its own transaction.
    std::atomic<ResidencyTx*> residency_tx{nullptr};

    SRWLOCK zero_lock = SRWLOCK_INIT;                   // guards lazy 2 MiB VRAM zero-source buffer
    Backing* zero_backing = nullptr;
    ID3D12Resource* zero_buf = nullptr;

    std::atomic<uint64_t> suballoc_hits{0};
    std::atomic<uint64_t> dirty_reuses{0};
    std::atomic<uint64_t> slab_creates{0};
    std::atomic<uint64_t> slab_destroys{0};
    std::atomic<uint64_t> fallback_creates{0};
    std::atomic<uint64_t> make_resident_elided{0};
    std::atomic<uint64_t> evict_elided{0};
};

// Pure free-list allocator helpers (also exercised directly by slab-pool-test).
bool slab_freelist_alloc(std::vector<SlabFreeRange>& ranges, uint64_t size, uint64_t align,
                         uint64_t* out_offset, bool* out_dirty) noexcept;
bool slab_freelist_free(std::vector<SlabFreeRange>& ranges, uint64_t offset, uint64_t size,
                        bool dirty) noexcept;

// Eligibility check for private GPU-only committed resources <= max_item_bytes.
bool slab_pool_eligible(const DeviceContext* c, const D3D12DDIARG_CREATEHEAP_0001& sized,
                        const D3D12_RESOURCE_DESC1& desc, bool linear, bool shareable,
                        bool engine_layout, bool xa_emulated, uint64_t need, uint64_t align) noexcept;

// Acquires a suballocation from a synchronously resident slab (creating a new 16 MiB slab and/or lazy zero_buf outside
// locks if needed). On dirty reuse, guarantees slab_pool_zero_buffer(c) is ready before returning S_OK.
HRESULT slab_pool_acquire(DeviceContext* c, uint64_t size, uint64_t align,
                          SlabSuballoc** out, bool* out_dirty) noexcept;

// Pins a slab against eviction while `sa` has queued/in-flight GPU init work (dirty zero-clear or RT/DS discard).
// Pre-allocates sa->init_node and verifies the slab is still synchronously resident; returns false on eviction race
// or OOM so the caller can abort and fall back to a dedicated allocation.
bool slab_suballoc_pin_init(SlabSuballoc* sa) noexcept;

// Releases a queued (unsubmitted) init pin when cancel_initialization or a failed flush unlinks a record before submit.
void slab_suballoc_unpin_init(SlabSuballoc* sa) noexcept;

// Transfers a queued init pin from `sa` into a GPU-flight pin on `sa->slab` (incrementing live_children under alloc_lock)
// and returns the pre-allocated PendingRelease node to hand to slab_release_init_gpu_pin after submit.
PendingRelease* slab_take_init_gpu_pin(SlabSuballoc* sa, Slab** out_slab) noexcept;

// Schedules two-phase GPU retirement for an in-flight slab init pin (called outside init_lock after submit_locked).
void slab_release_init_gpu_pin(DeviceContext* c, Slab* slab, PendingRelease* node, bool submitted) noexcept;

// Rolls back an unpublished suballocation (e.g. if CreatePlacedResource fails before records are constructed).
void slab_suballoc_abort(SlabSuballoc* sa) noexcept;

// Releases one owner (HeapRecord or ResourceRecord) of a published suballocation.
// Returns true if this call released the final owner and submitted/reaped deferred release work.
bool slab_suballoc_release_owner(DeviceContext* c, SlabSuballoc* sa, IUnknown* res_engine,
                                 IUnknown* heap_engine, bool sync_drain) noexcept;

// Hands a replay-retired suballocation to DeviceContext::release for two-phase GPU retirement.
void slab_suballoc_begin_gpu_retire(SlabSuballoc* sa, IUnknown* obj0, IUnknown* obj1) noexcept;

// Returns the lazily created zero-source buffer (COMMON, >= max_item_bytes) for dirty-block GPU clears.
ID3D12Resource* slab_pool_zero_buffer(DeviceContext* c) noexcept;

// Releases cached empty slabs and the lazy zero-source buffer during device teardown (before live_objects check).
void slab_pool_drain_empty(DeviceContext* c) noexcept;

// Final pool destruction inside destroy(DeviceContext*).
void slab_pool_destroy(DeviceContext* c) noexcept;

// Resolves a heap or resource handle to its SlabSuballoc (null if not suballocated or invalid).
SlabSuballoc* slab_suballoc_of(DeviceContext* c, D3D12DDI_HANDLE_AND_TYPE object) noexcept;

} // namespace engine_ddi
