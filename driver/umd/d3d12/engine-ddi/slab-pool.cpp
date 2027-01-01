// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// engine-ddi: PrivateCommittedSlabPool implementation (Wave 9B).
#include "slab-pool.h"
#include "replay.h"
#include "tight-alignment.h"
#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <utility>

#pragma comment(lib, "synchronization.lib")     // WaitOnAddress, WakeByAddressAll

namespace engine_ddi {

namespace {

inline uint64_t align_up_u64(uint64_t value, uint64_t align) noexcept {
    if (!align || align == 1) return value;
    const uint64_t mask = align - 1;
    if (value > UINT64_MAX - mask) return UINT64_MAX;
    return (value + mask) & ~mask;
}

inline bool is_power_of_two(uint64_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

// True when a slab is safe for new suballocations and queued internal GPU init. Caller MUST hold pool->residency_lock.
// A never-evicted slab (!ever_evicted) stays ready even while its initial runtime MakeResident is E_PENDING:
// import_memory's residency hold overlapped with the runtime's MakeResident (VidMm residency count stayed >= 1) and
// order_internal_submission() orders all internal GPU init work behind the slab's import paging fence. Keeping
// acquire_ready = 1 lets sibling committed resources pack into the same slab (preventing 1-resource-per-16-MiB-slab
// OOM storms under async streaming) while pending_sync still forwards runtime MakeResident calls until S_OK clears it.
inline bool slab_sync_resident_locked(const Slab* s) noexcept {
    return s->virgin_hold || (s->kernel_residency_refs > 0 && (!s->pending_sync || !s->ever_evicted));
}

// Updates the lock-free acquire_ready hint. Caller MUST hold pool->residency_lock.
inline void update_acquire_ready_locked(Slab* s) noexcept {
    s->acquire_ready.store(slab_sync_resident_locked(s) ? 1u : 0u, std::memory_order_release);
}

// Waits until slab->residency_in_flight == 0 using the pool-level epoch (UAF-proof across Slab frees).
// Caller MUST hold pool->residency_lock on entry and holds it on return.
inline void wait_slab_idle_locked(SlabPool* pool, Slab* slab) noexcept {
    while (slab->residency_in_flight != 0) {
        uint32_t epoch = pool->residency_epoch;
        ReleaseSRWLockExclusive(&pool->residency_lock);
        WaitOnAddress(&pool->residency_epoch, &epoch, sizeof(epoch), INFINITE);
        AcquireSRWLockExclusive(&pool->residency_lock);
    }
}

// Drops remaining kernel residency refs on an idle slab (resident_children == 0 && pending_init_children == 0 &&
// kernel_residency_refs > 0) outside residency_lock. Caller MUST hold pool->residency_lock on entry, MUST guarantee
// slab->live_children >= 1 for the entire call, and holds pool->residency_lock on return.
void maybe_evict_idle_slab_locked(SlabPool* pool, Slab* slab) noexcept {
    if (!pool || !slab || !pool->evict_slab) return;
    if (slab->resident_children != 0 || slab->pending_init_children != 0 || slab->kernel_residency_refs == 0) return;
    const D3DKMT_HANDLE alloc = slab->backing ? slab->backing->memory.allocation : 0;
    if (!alloc) return;

    const uint32_t to_drop = slab->kernel_residency_refs;
    slab->residency_in_flight = 1;
    slab->acquire_ready.store(0, std::memory_order_release);
    ReleaseSRWLockExclusive(&pool->residency_lock);

    uint32_t dropped = 0;
    for (uint32_t i = 0; i < to_drop; ++i) {
        if (pool->evict_slab(pool->evict_cookie, alloc, 1) == S_OK)
            ++dropped;
        else
            break;
    }

    AcquireSRWLockExclusive(&pool->residency_lock);
    if (dropped > 0) {
        slab->virgin_hold = false;
        if (slab->kernel_residency_refs >= dropped)
            slab->kernel_residency_refs -= dropped;
        else
            slab->kernel_residency_refs = 0;
        if (slab->kernel_residency_refs == 0) {
            slab->pending_sync = false;
            slab->ever_evicted = true;
        }
    }
    update_acquire_ready_locked(slab);
    slab->residency_in_flight = 0;
    ++pool->residency_epoch;
    WakeByAddressAll(&pool->residency_epoch);
}

// Creates an internal L1 GPU-only Backing + placed BUFFER resource (used for both 16 MiB slabs and the lazy 2 MiB
// zero-source buffer). Always called outside every SlabPool lock because import_memory invokes shell hooks.
HRESULT create_internal_l1_slab_backing(DeviceContext* c, uint64_t byte_size, uint64_t alignment,
                                        uint32_t heap_flags, D3D12_RESOURCE_STATES buf_state,
                                        bool is_slab, Backing** out_backing,
                                        ID3D12Resource** out_buffer) noexcept {
    *out_backing = nullptr;
    *out_buffer = nullptr;
    if (!c || c->mode != MemoryMode::RuntimeBacked || c->lost()) return DXGI_ERROR_DEVICE_REMOVED;

    D3D12DDIARG_CREATEHEAP_0001 ddi_heap{};
    ddi_heap.ByteSize = byte_size;
    ddi_heap.Alignment = alignment;
    ddi_heap.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
    ddi_heap.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    ddi_heap.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(heap_flags);
    ddi_heap.CreationNodeMask = 1;
    ddi_heap.VisibleNodeMask = 1;

    MemoryRequest req{};
    req.size = sizeof(req);
    req.flags = 0;                              // non-dedicated, non-shareable, non-primary, driver-internal L1 pool
    req.rt_owner = {nullptr};
    req.heap = &ddi_heap;
    req.resource = nullptr;
    req.byte_size = byte_size;
    req.alignment = alignment;

    ImportedMemory memory{};
    HRESULT hr = import_memory(c, req, &memory);
    if (FAILED(hr)) return hr;

    D3D12_HEAP_DESC hd{};
    hd.SizeInBytes = byte_size;
    hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    hd.Properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    hd.Properties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    hd.Properties.CreationNodeMask = 1;
    hd.Properties.VisibleNodeMask = 1;
    hd.Alignment = 0;
    hd.Flags = (heap_flags == D3D12DDI_HEAP_FLAG_BUFFERS) ? D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS : D3D12_HEAP_FLAG_NONE;

    ID3D12Heap* heap = nullptr;
    hr = engine_heap_from_memory(c, hd, memory, &heap);
    if (FAILED(hr)) {
        ReleasePayload payload{{nullptr, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return hr;
    }

    Backing* b = new_backing(c, ddi_heap, heap);
    if (!b) {
        ReleasePayload payload{{heap, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return E_OUTOFMEMORY;
    }
    b->imported = true;
    b->memory = memory;
    b->dedicated = false;
    b->linear = false;
    b->engine_layout = false;
    b->slab = is_slab;

    D3D12_RESOURCE_DESC1 buf{};
    buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf.Alignment = 0;
    buf.Width = byte_size;
    buf.Height = 1;
    buf.DepthOrArraySize = 1;
    buf.MipLevels = 1;
    buf.Format = DXGI_FORMAT_UNKNOWN;
    buf.SampleDesc = {1, 0};
    buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buf.Flags = D3D12_RESOURCE_FLAG_NONE;

    ID3D12Resource* res = nullptr;
    hr = c->device8->CreatePlacedResource1(heap, 0, &buf, buf_state, nullptr, __uuidof(ID3D12Resource),
                                           reinterpret_cast<void**>(&res));
    if (FAILED(hr) || !res) {
        if (res) res->Release();
        backing_release(b);
        return FAILED(hr) ? hr : E_UNEXPECTED;
    }

    *out_backing = b;
    *out_buffer = res;
    return S_OK;
}

void retire_slab_backing(Slab* slab) noexcept {
    if (!slab) return;
    if (slab->backing) {
        slab->backing->retained = slab->clear_buf;
        slab->clear_buf = nullptr;
        backing_release(slab->backing);
        slab->backing = nullptr;
    } else if (slab->clear_buf) {
        slab->clear_buf->Release();
        slab->clear_buf = nullptr;
    }
    delete slab;
}

// Decrements slab->live_children under pool->alloc_lock and retires the slab if it became empty and uncached.
// Optionally returns [offset, offset + size) to the slab's free list first.
void decrement_slab_child_and_maybe_retire(SlabPool* pool, Slab* slab, bool free_range,
                                           uint64_t offset, uint64_t size, bool dirty) noexcept {
    if (!pool || !slab) return;
    Slab* retire_slab = nullptr;
    AcquireSRWLockExclusive(&pool->alloc_lock);
    if (free_range) {
        if (!slab_freelist_free(slab->free_ranges, offset, size, dirty))
            slab->freelist_damaged = true;
    }
    if (slab->live_children > 0) --slab->live_children;
    if (slab->live_children == 0) {
        if (!pool->draining && !slab->freelist_damaged && pool->cached_empty_count < pool->max_cached_empty) {
            if (!slab->empty_cached) {
                slab->empty_cached = true;
                ++pool->cached_empty_count;
            }
        } else {
            if (slab->empty_cached) {
                slab->empty_cached = false;
                if (pool->cached_empty_count > 0) --pool->cached_empty_count;
            }
            auto it = std::find(pool->slabs.begin(), pool->slabs.end(), slab);
            if (it != pool->slabs.end()) pool->slabs.erase(it);
            retire_slab = slab;
        }
    }
    ReleaseSRWLockExclusive(&pool->alloc_lock);

    if (retire_slab) {
        pool->slab_destroys.fetch_add(1, std::memory_order_relaxed);
        retire_slab_backing(retire_slab);
    }
}

HRESULT ensure_zero_buffer(SlabPool* pool) noexcept {
    if (!pool || !pool->context) return E_INVALIDARG;
    AcquireSRWLockShared(&pool->zero_lock);
    const bool have = pool->zero_buf != nullptr;
    ReleaseSRWLockShared(&pool->zero_lock);
    if (have) return S_OK;

    Backing* b = nullptr;
    ID3D12Resource* res = nullptr;
    const uint64_t zero_bytes = std::max<uint64_t>(pool->max_item_bytes, 65536);
    // COMMON allows implicit promotion to COPY_SOURCE on DIRECT, COMPUTE, and COPY queues (no layout mismatch).
    const HRESULT hr = create_internal_l1_slab_backing(
        pool->context, zero_bytes, 65536, D3D12DDI_HEAP_FLAG_BUFFERS,
        D3D12_RESOURCE_STATE_COMMON, false, &b, &res);
    if (FAILED(hr)) return hr;

    AcquireSRWLockExclusive(&pool->zero_lock);
    if (!pool->zero_buf) {
        pool->zero_backing = b;
        pool->zero_buf = res;
        b = nullptr;
        res = nullptr;
    }
    ReleaseSRWLockExclusive(&pool->zero_lock);

    if (b) {
        b->retained = res;
        backing_release(b);
    } else if (res) {
        res->Release();
    }
    return S_OK;
}

} // namespace

static void slab_suballoc_retired_impl(void* ctx) noexcept {
    auto* sa = static_cast<SlabSuballoc*>(ctx);
    if (!sa) return;
    SlabPool* pool = sa->pool;
    Slab* slab = sa->slab;
    const uint64_t offset = sa->offset;
    const uint64_t size = sa->size;

    // slab->live_children is still >= 1 here, so slab stays alive throughout residency accounting and eviction.
    if (pool && slab) {
        AcquireSRWLockExclusive(&pool->residency_lock);
        wait_slab_idle_locked(pool, slab);
        if (sa->residency_count > 0) {
            sa->residency_count = 0;
            if (slab->resident_children > 0) --slab->resident_children;
        }
        maybe_evict_idle_slab_locked(pool, slab);
        ReleaseSRWLockExclusive(&pool->residency_lock);
    }

    delete sa->init_node;
    delete sa->release_node;
    delete sa;
    decrement_slab_child_and_maybe_retire(pool, slab, true, offset, size, true);
}

static void slab_init_unpin_retired(void* ctx) noexcept {
    auto* slab = static_cast<Slab*>(ctx);
    if (!slab) return;
    SlabPool* pool = slab->pool;
    // slab->live_children holds the GPU-init pin (>= 1) until decrement_slab_child_and_maybe_retire below.
    if (pool) {
        AcquireSRWLockExclusive(&pool->residency_lock);
        wait_slab_idle_locked(pool, slab);
        if (slab->pending_init_children > 0) --slab->pending_init_children;
        maybe_evict_idle_slab_locked(pool, slab);
        ReleaseSRWLockExclusive(&pool->residency_lock);
    }
    decrement_slab_child_and_maybe_retire(pool, slab, false, 0, 0, false);
}

bool slab_freelist_alloc(std::vector<SlabFreeRange>& ranges, uint64_t size, uint64_t align,
                         uint64_t* out_offset, bool* out_dirty) noexcept {
    if (!out_offset || !out_dirty || !size || !is_power_of_two(align)) return false;
    *out_offset = 0;
    *out_dirty = false;

    // Two-pass best-fit: pass 0 prefers clean (virgin) ranges to avoid GPU zero-clears; pass 1 reuses dirty ranges.
    size_t best_idx = ranges.size();
    uint64_t best_aligned = 0;
    uint64_t best_slack = UINT64_MAX;
    auto find_best = [&](bool want_dirty) noexcept {
        for (size_t i = 0; i < ranges.size(); ++i) {
            const SlabFreeRange& r = ranges[i];
            if (r.dirty != want_dirty) continue;
            if (r.size < size) continue;
            const uint64_t aligned = align_up_u64(r.offset, align);
            if (aligned == UINT64_MAX || aligned < r.offset) continue;
            const uint64_t prefix = aligned - r.offset;
            if (prefix > r.size || r.size - prefix < size) continue;
            const uint64_t slack = r.size - size;
            if (slack < best_slack) {
                best_slack = slack;
                best_idx = i;
                best_aligned = aligned;
                if (slack == 0) break;
            }
        }
    };
    find_best(false);
    if (best_idx == ranges.size()) find_best(true);
    if (best_idx == ranges.size() && ranges.size() > 1) {
        // Read-only straddle check: find a contiguous run across clean/dirty seams that actually satisfies the
        // request BEFORE coalescing anything, so failed searches leave clean ranges intact.
        size_t best_run_start = ranges.size();
        size_t best_run_end = ranges.size();
        uint64_t run_best_aligned = 0;
        uint64_t run_best_slack = UINT64_MAX;
        for (size_t start = 0; start < ranges.size();) {
            size_t end = start;
            uint64_t total_size = ranges[start].size;
            while (end + 1 < ranges.size() &&
                   ranges[end].offset + ranges[end].size == ranges[end + 1].offset) {
                ++end;
                total_size += ranges[end].size;
            }
            if (end > start && total_size >= size) {
                const uint64_t run_off = ranges[start].offset;
                const uint64_t aligned = align_up_u64(run_off, align);
                if (aligned != UINT64_MAX && aligned >= run_off) {
                    const uint64_t prefix = aligned - run_off;
                    if (prefix <= total_size && total_size - prefix >= size) {
                        const uint64_t slack = total_size - size;
                        if (slack < run_best_slack) {
                            run_best_slack = slack;
                            best_run_start = start;
                            best_run_end = end;
                            run_best_aligned = aligned;
                        }
                    }
                }
            }
            start = end + 1;
        }
        if (best_run_start < ranges.size()) {
            uint64_t merged_size = 0;
            bool merged_dirty = false;
            for (size_t i = best_run_start; i <= best_run_end; ++i) {
                merged_size += ranges[i].size;
                merged_dirty = merged_dirty || ranges[i].dirty;
            }
            ranges[best_run_start].size = merged_size;
            ranges[best_run_start].dirty = merged_dirty;
            ranges.erase(ranges.begin() + static_cast<ptrdiff_t>(best_run_start + 1),
                         ranges.begin() + static_cast<ptrdiff_t>(best_run_end + 1));
            best_idx = best_run_start;
            best_aligned = run_best_aligned;
        }
    }
    if (best_idx == ranges.size()) return false;

    const SlabFreeRange orig = ranges[best_idx];
    const uint64_t prefix = best_aligned - orig.offset;
    const uint64_t suffix_off = best_aligned + size;
    const uint64_t suffix = (orig.offset + orig.size) - suffix_off;

    if (prefix == 0 && suffix == 0) {
        ranges.erase(ranges.begin() + static_cast<ptrdiff_t>(best_idx));
    } else if (prefix > 0 && suffix == 0) {
        ranges[best_idx].size = prefix;
    } else if (prefix == 0 && suffix > 0) {
        ranges[best_idx].offset = suffix_off;
        ranges[best_idx].size = suffix;
    } else {
        try {
            ranges.insert(ranges.begin() + static_cast<ptrdiff_t>(best_idx + 1),
                          SlabFreeRange{suffix_off, suffix, orig.dirty});
        } catch (...) {
            return false;
        }
        ranges[best_idx].size = prefix;
    }

    *out_offset = best_aligned;
    *out_dirty = orig.dirty;
    return true;
}

bool slab_freelist_free(std::vector<SlabFreeRange>& ranges, uint64_t offset, uint64_t size,
                        bool dirty) noexcept {
    if (!size || offset > UINT64_MAX - size) return false;
    const uint64_t end = offset + size;

    auto it = std::lower_bound(ranges.begin(), ranges.end(), offset,
                               [](const SlabFreeRange& r, uint64_t off) noexcept { return r.offset < off; });
    // Reject overlapping frees rather than corrupting the sorted invariant.
    if (it != ranges.end() && end > it->offset) return false;
    if (it != ranges.begin()) {
        auto prev = it - 1;
        if (prev->offset + prev->size > offset) return false;
    }

    // Preserve virgin clean ranges by only eagerly coalescing neighbours with the same cleanliness flag;
    // slab_freelist_alloc coalesces across clean/dirty seams on demand only when a request actually fits.
    const bool merge_prev = (it != ranges.begin()) &&
                            ((it - 1)->offset + (it - 1)->size == offset) &&
                            ((it - 1)->dirty == dirty);
    const bool merge_next = (it != ranges.end()) &&
                            (end == it->offset) &&
                            (it->dirty == dirty);

    if (merge_prev && merge_next) {
        auto prev = it - 1;
        prev->size += size + it->size;
        ranges.erase(it);
    } else if (merge_prev) {
        auto prev = it - 1;
        prev->size += size;
    } else if (merge_next) {
        it->offset = offset;
        it->size += size;
    } else {
        try {
            ranges.insert(it, SlabFreeRange{offset, size, dirty});
        } catch (...) {
            return false;
        }
    }
    return true;
}

bool slab_pool_eligible(const DeviceContext* c, const D3D12DDIARG_CREATEHEAP_0001& sized,
                        const D3D12_RESOURCE_DESC1& desc, bool linear, bool shareable,
                        bool engine_layout, bool xa_emulated, uint64_t need, uint64_t align) noexcept {
    if (!c || !c->slab_pool || c->mode != MemoryMode::RuntimeBacked) return false;
    if (linear || shareable || engine_layout || xa_emulated) return false;
    if (sized.MemoryPool != D3D12DDI_MEMORY_POOL_L1 ||
        sized.CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE)
        return false;
    if (sized.CreationNodeMask > 1 || sized.VisibleNodeMask > 1) return false;
#if defined(D3D12DDI_BUILD_VERSION_0119)
    // Require DDI 0115+ IMPLICIT flag and whitelist only standard category + IMPLICIT heap flags, rejecting
    // PRIMARY, COHERENT_SYSTEMWIDE, hardware-protected, or future unknown heap flags.
    if ((c->ddi_version >> 16) < D3D12DDI_BUILD_VERSION_0115) return false;
    constexpr uint32_t kAllowedHeapFlags =
        D3D12DDI_HEAP_FLAG_BUFFERS | D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES |
        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_0115_IMPLICIT;
    if (!(sized.Flags & D3D12DDI_HEAP_FLAG_0115_IMPLICIT)) return false;
    if ((static_cast<uint32_t>(sized.Flags) & ~kAllowedHeapFlags) != 0) return false;
#else
    return false;
#endif
    if (desc.SampleDesc.Count > 1 || desc.SampleDesc.Quality != 0) return false;
    if (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS |
                      D3D12_RESOURCE_FLAG_VIDEO_DECODE_REFERENCE_ONLY |
                      D3D12_RESOURCE_FLAG_VIDEO_ENCODE_REFERENCE_ONLY))
        return false;
    // Admit only shapes outside all shareable envelopes supported by amdgpu-wddm:
    //   - LB7A shared linear 2D surfaces (excluded above by `shareable` / `linear`);
    //   - S26R ENGINE LAYOUT shared textures (excluded above by `engine_layout` and `ALLOW_SIMULTANEOUS_ACCESS`);
    //   - Cross-adapter resources (excluded above by `xa_emulated` and `ALLOW_CROSS_ADAPTER`);
    //   - S26R/BC2A shared committed buffers (ordinary non-RTAS buffers stay dedicated below; D3D12 forbids
    //     sharing raytracing acceleration structure buffers).
    const bool is_rtas_buffer = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
                                (desc.Flags & D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE) != 0;
    if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && !is_rtas_buffer) return false;
    if (!need || !is_power_of_two(align) || align > kSlabMaxItemAlign) return false;
    if (sized.Alignment && (!is_power_of_two(sized.Alignment) || sized.Alignment > kSlabMaxItemAlign)) return false;
    const uint64_t effective_need = std::max(need, sized.ByteSize);
    const uint64_t rounded = align_up_u64(effective_need, kSlabGranularity);
    if (rounded == UINT64_MAX || rounded > c->slab_pool->max_item_bytes) return false;
    return true;
}

HRESULT slab_pool_acquire(DeviceContext* c, uint64_t size, uint64_t align,
                          SlabSuballoc** out, bool* out_dirty) noexcept {
    if (out) *out = nullptr;
    if (out_dirty) *out_dirty = false;
    if (!c || !c->slab_pool || !out || !out_dirty || !size || !is_power_of_two(align) || align > kSlabMaxItemAlign)
        return E_INVALIDARG;
    SlabPool* pool = c->slab_pool;
    const uint64_t rounded_size = align_up_u64(size, kSlabGranularity);
    const uint64_t eff_align = std::max<uint64_t>(kSlabGranularity, align);
    if (rounded_size == UINT64_MAX || rounded_size > pool->max_item_bytes || rounded_size > pool->slab_bytes)
        return E_INVALIDARG;

    auto* sa = make_new<SlabSuballoc>();
    if (!sa) return E_OUTOFMEMORY;
    auto* node = make_new<PendingRelease>();
    if (!node) {
        delete sa;
        return E_OUTOFMEMORY;
    }
    sa->pool = pool;
    sa->release_node = node;

    Slab* picked = nullptr;
    uint64_t offset = 0;
    bool dirty = false;

    // Pass 1: try existing ready slabs (acquire_ready != 0), skipping evicted or post-eviction E_PENDING slabs
    // so new suballocations never queue GPU clears/discards onto non-resident memory.
    AcquireSRWLockExclusive(&pool->alloc_lock);
    for (int allow_empty = 0; allow_empty < 2 && !picked; ++allow_empty) {
        for (Slab* s : pool->slabs) {
            if (!allow_empty && s->empty_cached) continue;
            if (s->freelist_damaged) continue;
            if (s->acquire_ready.load(std::memory_order_acquire) == 0) continue;
            if (slab_freelist_alloc(s->free_ranges, rounded_size, eff_align, &offset, &dirty)) {
                picked = s;
                if (s->empty_cached) {
                    s->empty_cached = false;
                    if (pool->cached_empty_count > 0) --pool->cached_empty_count;
                }
                ++s->live_children;
                break;
            }
        }
    }
    ReleaseSRWLockExclusive(&pool->alloc_lock);

    if (!picked) {
        // Allocate a new 16 MiB (2 MiB-aligned) slab outside all locks.
        auto* fresh = new (std::nothrow) Slab();
        if (!fresh) {
            delete node;
            delete sa;
            return E_OUTOFMEMORY;
        }
        try {
            fresh->free_ranges.reserve(64);
            fresh->free_ranges.push_back(SlabFreeRange{0, pool->slab_bytes, false});
        } catch (...) {
            delete fresh;
            delete node;
            delete sa;
            return E_OUTOFMEMORY;
        }
        const uint64_t slab_align = std::min<uint64_t>(kSlabPreferredAlign, pool->slab_bytes);
        const uint32_t tier2_flags =
            D3D12DDI_HEAP_FLAG_BUFFERS | D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
        Backing* backing = nullptr;
        ID3D12Resource* clear_buf = nullptr;
        const HRESULT hr = create_internal_l1_slab_backing(
            c, pool->slab_bytes, slab_align, tier2_flags, D3D12_RESOURCE_STATE_COMMON, true, &backing, &clear_buf);
        if (FAILED(hr)) {
            pool->fallback_creates.fetch_add(1, std::memory_order_relaxed);
            delete fresh;
            delete node;
            delete sa;
            return hr;
        }
        fresh->pool = pool;
        fresh->backing = backing;
        fresh->clear_buf = clear_buf;
        fresh->byte_size = pool->slab_bytes;

        if (!slab_freelist_alloc(fresh->free_ranges, rounded_size, eff_align, &offset, &dirty)) {
            retire_slab_backing(fresh);
            delete node;
            delete sa;
            return E_OUTOFMEMORY;
        }
        fresh->live_children = 1;

        AcquireSRWLockExclusive(&pool->alloc_lock);
        bool pushed = true;
        try {
            pool->slabs.push_back(fresh);
        } catch (...) {
            pushed = false;
        }
        ReleaseSRWLockExclusive(&pool->alloc_lock);
        if (!pushed) {
            retire_slab_backing(fresh);
            delete node;
            delete sa;
            return E_OUTOFMEMORY;
        }
        pool->slab_creates.fetch_add(1, std::memory_order_relaxed);
        picked = fresh;
    }

    sa->slab = picked;
    sa->offset = offset;
    sa->size = rounded_size;
    sa->was_dirty = dirty;

    if (dirty) {
        const HRESULT zero_hr = ensure_zero_buffer(pool);
        if (FAILED(zero_hr)) {
            slab_suballoc_abort(sa);
            pool->fallback_creates.fetch_add(1, std::memory_order_relaxed);
            return zero_hr;
        }
        pool->dirty_reuses.fetch_add(1, std::memory_order_relaxed);
    }

    pool->suballoc_hits.fetch_add(1, std::memory_order_relaxed);
    *out = sa;
    *out_dirty = dirty;
    return S_OK;
}

bool slab_suballoc_pin_init(SlabSuballoc* sa) noexcept {
    if (!sa || !sa->pool || !sa->slab || sa->in_init_queue) return false;
    auto* init_node = make_new<PendingRelease>();
    if (!init_node) return false;

    SlabPool* pool = sa->pool;
    Slab* slab = sa->slab;
    bool ok = false;
    AcquireSRWLockExclusive(&pool->residency_lock);
    wait_slab_idle_locked(pool, slab);
    const bool sync_resident = slab_sync_resident_locked(slab);
    if (sync_resident) {
        ++slab->pending_init_children;
        sa->in_init_queue = true;
        sa->init_node = init_node;
        ok = true;
    }
    ReleaseSRWLockExclusive(&pool->residency_lock);
    if (!ok) delete init_node;
    return ok;
}

void slab_suballoc_unpin_init(SlabSuballoc* sa) noexcept {
    if (!sa || !sa->pool || !sa->slab || !sa->in_init_queue) return;
    SlabPool* pool = sa->pool;
    Slab* slab = sa->slab;
    PendingRelease* node = sa->init_node;
    sa->init_node = nullptr;
    sa->in_init_queue = false;
    delete node;

    // sa still holds a live_children reference on slab, so slab cannot be freed during eviction.
    AcquireSRWLockExclusive(&pool->residency_lock);
    wait_slab_idle_locked(pool, slab);
    if (slab->pending_init_children > 0) --slab->pending_init_children;
    maybe_evict_idle_slab_locked(pool, slab);
    ReleaseSRWLockExclusive(&pool->residency_lock);
}

PendingRelease* slab_take_init_gpu_pin(SlabSuballoc* sa, Slab** out_slab) noexcept {
    if (out_slab) *out_slab = nullptr;
    if (!sa || !sa->pool || !sa->slab || !sa->in_init_queue) return nullptr;
    SlabPool* pool = sa->pool;
    Slab* slab = sa->slab;
    PendingRelease* node = sa->init_node;
    sa->init_node = nullptr;
    sa->in_init_queue = false;
    if (!node) return nullptr;

    // Transfer pending_init_children ownership from sa to the in-flight GPU batch by pinning live_children on slab.
    // Lock order: caller may hold DeviceContext::init_lock; alloc_lock never acquires init_lock or residency_lock.
    AcquireSRWLockExclusive(&pool->alloc_lock);
    ++slab->live_children;
    ReleaseSRWLockExclusive(&pool->alloc_lock);

    node->payload = {};
    node->payload.on_retired_ctx = slab;
    node->next = nullptr;
    if (out_slab) *out_slab = slab;
    return node;
}

void slab_release_init_gpu_pin(DeviceContext* c, Slab* slab, PendingRelease* node, bool submitted) noexcept {
    if (!slab) {
        delete node;
        return;
    }
    if (!submitted || !c || !node) {
        delete node;
        slab_init_unpin_retired(slab);
        return;
    }
    ReleasePayload payload{{nullptr, nullptr}, false, {}, c->next_id.fetch_add(1), false, false};
    payload.two_phase_retire = true;
    payload.on_retired = &slab_init_unpin_retired;
    payload.on_retired_ctx = slab;
    node->payload = payload;
    c->release(node);
}

void slab_suballoc_abort(SlabSuballoc* sa) noexcept {
    if (!sa) return;
    if (sa->in_init_queue) slab_suballoc_unpin_init(sa);
    SlabPool* pool = sa->pool;
    Slab* slab = sa->slab;
    const uint64_t offset = sa->offset;
    const uint64_t size = sa->size;
    const bool was_dirty = sa->was_dirty;
    delete sa->init_node;
    delete sa->release_node;
    delete sa;
    decrement_slab_child_and_maybe_retire(pool, slab, true, offset, size, was_dirty);
}

void slab_suballoc_begin_gpu_retire(SlabSuballoc* sa, IUnknown* obj0, IUnknown* obj1) noexcept {
    if (!sa) {
        if (obj0) obj0->Release();
        if (obj1) obj1->Release();
        return;
    }
    DeviceContext* c = sa->pool ? sa->pool->context : nullptr;
    PendingRelease* node = sa->release_node;
    sa->release_node = nullptr;
    if (!c || !node) {
        if (obj0) obj0->Release();
        if (obj1) obj1->Release();
        slab_suballoc_retired_impl(sa);
        return;
    }
    ReleasePayload payload{{obj0, obj1}, false, {}, c->next_id.fetch_add(1), false, false};
    payload.two_phase_retire = true;
    payload.on_retired = &slab_suballoc_retired_impl;
    payload.on_retired_ctx = sa;
    node->payload = payload;
    c->release(node);
}

bool slab_suballoc_release_owner(DeviceContext* c, SlabSuballoc* sa, IUnknown* res_engine,
                                 IUnknown* heap_engine, bool sync_drain) noexcept {
    if (!sa) return false;
    if (res_engine) sa->deferred_res = res_engine;
    if (heap_engine) sa->deferred_heap = heap_engine;
    const uint32_t prev = sa->owner_refs.fetch_sub(1, std::memory_order_acq_rel);
    if (prev != 1) return false;

    IUnknown* obj0 = sa->deferred_res;
    IUnknown* obj1 = sa->deferred_heap;
    sa->deferred_res = nullptr;
    sa->deferred_heap = nullptr;

    if (sync_drain || !c || !c->replay) {
        slab_suballoc_begin_gpu_retire(sa, obj0, obj1);
        return false;
    }
    replay_defer_release(c, obj0, obj1, nullptr, nullptr, nullptr, sa);
    return true;
}

ID3D12Resource* slab_pool_zero_buffer(DeviceContext* c) noexcept {
    if (!c || !c->slab_pool) return nullptr;
    SlabPool* pool = c->slab_pool;
    AcquireSRWLockShared(&pool->zero_lock);
    ID3D12Resource* buf = pool->zero_buf;
    ReleaseSRWLockShared(&pool->zero_lock);
    return buf;
}

void slab_pool_drain_empty(DeviceContext* c) noexcept {
    if (!c || !c->slab_pool) return;
    SlabPool* pool = c->slab_pool;

    // Pop one empty slab per lock acquisition (zero heap allocation, OOM-proof).
    bool all_empty = false;
    for (;;) {
        Slab* victim = nullptr;
        AcquireSRWLockExclusive(&pool->alloc_lock);
        pool->draining = true;
        for (auto it = pool->slabs.begin(); it != pool->slabs.end(); ++it) {
            if ((*it)->live_children == 0) {
                victim = *it;
                if (victim->empty_cached && pool->cached_empty_count > 0) --pool->cached_empty_count;
                victim->empty_cached = false;
                pool->slabs.erase(it);
                break;
            }
        }
        if (!victim) {
            all_empty = pool->slabs.empty();
            pool->draining = false;
        }
        ReleaseSRWLockExclusive(&pool->alloc_lock);

        if (!victim) break;
        pool->slab_destroys.fetch_add(1, std::memory_order_relaxed);
        retire_slab_backing(victim);
    }

    // Release the lazy 2 MiB zero-source buffer once no live slabs remain.
    if (all_empty) {
        Backing* zb = nullptr;
        ID3D12Resource* zr = nullptr;
        AcquireSRWLockExclusive(&pool->zero_lock);
        zb = pool->zero_backing;
        zr = pool->zero_buf;
        pool->zero_backing = nullptr;
        pool->zero_buf = nullptr;
        ReleaseSRWLockExclusive(&pool->zero_lock);
        if (zb) {
            zb->retained = zr;
            backing_release(zb);
        } else if (zr) {
            zr->Release();
        }
    }
}

namespace {
void free_residency_tx(SlabPool* pool) noexcept;        // defined with the residency transaction below
}

void slab_pool_destroy(DeviceContext* c) noexcept {
    if (!c || !c->slab_pool) return;
    slab_pool_drain_empty(c);
    SlabPool* pool = c->slab_pool;
    c->slab_pool = nullptr;
    log_line("slab pool summary: hits=%llu dirty_reuses=%llu slabs=%llu/%llu fallbacks=%llu make_elided=%llu evict_elided=%llu",
             static_cast<unsigned long long>(pool->suballoc_hits.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(pool->dirty_reuses.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(pool->slab_creates.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(pool->slab_destroys.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(pool->fallback_creates.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(pool->make_resident_elided.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(pool->evict_elided.load(std::memory_order_relaxed)));
    free_residency_tx(pool);
    delete pool;
}

SlabSuballoc* slab_suballoc_of(DeviceContext* c, D3D12DDI_HANDLE_AND_TYPE object) noexcept {
    if (!c || !object.Handle) return nullptr;
    switch (object.Type) {
    case D3D12DDI_HT_HEAP:
        if (auto* h = record_of<HeapRecord>(object.Handle, Tag::Heap, c)) return h->slab_alloc;
        return nullptr;
    case D3D12DDI_HT_0012_RESOURCE:
        if (auto* r = record_of<ResourceRecord>(object.Handle, Tag::Resource, c)) return r->slab_alloc;
        return nullptr;
    default:
        return nullptr;
    }
}

// ---- Public policy & transactional residency API ---------------------------------------------------------------
HRESULT set_slab_pool_policy(DeviceContext* context, const SlabPoolPolicy* policy) noexcept {
    if (!context || !policy || policy->size != sizeof(SlabPoolPolicy) || policy->enabled > 1 || policy->reserved != 0) {
        log_refusal("set_slab_pool_policy: refused (%s)", !context ? "no context" : !policy ? "no policy" :
                    policy->size != sizeof(SlabPoolPolicy) ? "size" : policy->enabled > 1 ? "enabled" : "reserved");
        return E_INVALIDARG;
    }
    if (!policy->enabled) {
        if (context->slab_pool) {
            SlabPool* pool = context->slab_pool;
            AcquireSRWLockShared(&pool->alloc_lock);
            const bool has_slabs = !pool->slabs.empty();
            ReleaseSRWLockShared(&pool->alloc_lock);
            if (has_slabs) {
                log_refusal("set_slab_pool_policy: refused (slabs still live)");
                return E_INVALIDARG;
            }
            slab_pool_destroy(context);
        }
        return S_OK;
    }
    if (context->slab_pool) {
        log_refusal("set_slab_pool_policy: refused (already on)");
        return E_INVALIDARG;
    }
    const uint64_t slab_bytes = policy->slab_bytes ? policy->slab_bytes : kSlabDefaultBytes;
    const uint64_t max_item = policy->max_item_bytes ? policy->max_item_bytes : kSlabDefaultMaxItem;
    if (!is_power_of_two(slab_bytes) || slab_bytes < 65536 || slab_bytes > (uint64_t{64} << 20) ||
        !max_item || (max_item & (kSlabGranularity - 1)) != 0 || max_item > slab_bytes ||
        policy->max_cached_empty > 4) {
        log_refusal("set_slab_pool_policy: refused (bounds: slab %llu, max_item %llu, cached %u)",
                    static_cast<unsigned long long>(slab_bytes), static_cast<unsigned long long>(max_item),
                    policy->max_cached_empty);
        return E_INVALIDARG;
    }
    auto* pool = new (std::nothrow) SlabPool();
    if (!pool) return E_OUTOFMEMORY;
    pool->context = context;
    pool->slab_bytes = slab_bytes;
    pool->max_item_bytes = max_item;
    pool->max_cached_empty = policy->max_cached_empty;
    pool->evict_cookie = policy->evict_cookie;
    pool->evict_slab = policy->evict_slab;
    context->slab_pool = pool;
    log_line("slab pool policy: enabled, slab %llu KiB, max item %llu KiB, cached empty %u",
             static_cast<unsigned long long>(slab_bytes >> 10),
             static_cast<unsigned long long>(max_item >> 10), pool->max_cached_empty);
    return S_OK;
}

void backing_init_pin_release(BackingInitPin* pin) noexcept {
    if (!pin) return;
    if (pin->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete pin->gpu_node;
        delete pin;
    }
}

void backing_init_unpin_retired(void* ctx) noexcept {
    auto* pin = static_cast<BackingInitPin*>(ctx);
    if (!pin) return;
    DeviceContext* c = pin->context;
    if (c) {
        ResidencyEvictHook evict_fn = c->residency_evict;
        void* evict_cookie = c->residency_evict_cookie;
        if (!evict_fn && c->slab_pool && c->slab_pool->evict_slab) {
            evict_fn = c->slab_pool->evict_slab;
            evict_cookie = c->slab_pool->evict_cookie;
        }
        bool woke = false;
        AcquireSRWLockExclusive(&c->residency_pin_lock);
        while (pin->residency_in_flight != 0) {
            uint32_t epoch = c->residency_pin_epoch;
            ReleaseSRWLockExclusive(&c->residency_pin_lock);
            WaitOnAddress(&c->residency_pin_epoch, &epoch, sizeof(epoch), INFINITE);
            AcquireSRWLockExclusive(&c->residency_pin_lock);
        }
        pin->init_active = false;
        const uint32_t to_evict = pin->deferred_evicts;
        pin->deferred_evicts = 0;
        const D3DKMT_HANDLE alloc = pin->allocation;
        if (pin->backing_alive && to_evict > 0 && alloc && evict_fn) {
            pin->residency_in_flight = 1;
            ReleaseSRWLockExclusive(&c->residency_pin_lock);
            uint32_t succeeded = 0;
            for (uint32_t i = 0; i < to_evict; ++i) {
                if (evict_fn(evict_cookie, alloc, 1) == S_OK)
                    ++succeeded;
                else
                    break;
            }
            AcquireSRWLockExclusive(&c->residency_pin_lock);
            const uint32_t remaining = to_evict - succeeded;
            if (pin->backing_alive && remaining > 0) pin->deferred_evicts += remaining;
            pin->residency_in_flight = 0;
            ++c->residency_pin_epoch;
            woke = true;
        }
        const bool keep_active = pin->backing_alive && (pin->init_active || pin->deferred_evicts > 0);
        pin->active_or_deferred.store(keep_active, std::memory_order_release);
        ReleaseSRWLockExclusive(&c->residency_pin_lock);
        if (woke) WakeByAddressAll(&c->residency_pin_epoch);
    }
    backing_init_pin_release(pin);
}

void backing_release_init_gpu_pin(DeviceContext* c, BackingInitPin* pin, PendingRelease* node,
                                  bool submitted) noexcept {
    if (!pin) {
        delete node;
        return;
    }
    if (!submitted || !c || !node) {
        delete node;
        backing_init_unpin_retired(pin);
        return;
    }
    ReleasePayload payload{{nullptr, nullptr}, false, {}, c->next_id.fetch_add(1), false, false};
    payload.two_phase_retire = true;
    payload.on_retired = &backing_init_unpin_retired;
    payload.on_retired_ctx = pin;
    node->payload = payload;
    c->release(node);
}

struct ResidencyTx {
    struct Item {
        SlabSuballoc* sa;
        bool changed_child;
        bool active;                            // false: an Evict of a child that was not resident
    };
    struct PinItem {
        BackingInitPin* pin;
        bool elided;                            // Evict: incremented deferred_evicts; Make: decremented deferred_evicts
    };
    struct ExtraEvict {
        Slab* slab;
        D3DKMT_HANDLE alloc;
        uint32_t count;
        uint32_t dropped;
    };
    struct PinExtraEvict {
        BackingInitPin* pin;
        D3DKMT_HANDLE alloc;
        uint32_t count;
        uint32_t dropped;
    };
    // The lists keep the room they grew to while the pool holds the transaction for the next call, so the two lists
    // that are reserved to their exact length below cost nothing on a warm pool.
    std::vector<Item> items;                    // each suballocation of the batch once
    std::vector<Slab*> locked_slabs;            // ALL touched slabs locked for mixed-batch rollback safety
    std::vector<Slab*> kernel_slabs;            // subset forwarded to kernel MakeResidentCb / EvictCb
    std::vector<ExtraEvict> extra_evicts;       // pre-reserved for extra cross-queue E_PENDING refs on 1->0 Evict
    std::vector<PinItem> pins;                  // dedicated committed RT/DS pins still active_or_deferred
    std::vector<PinExtraEvict> pin_extra_evicts; // pre-reserved for retrying preserved deferred_evicts on Evict
};

namespace {

// Above this many entries a transaction is let go instead of kept: one long batch must not hold its room for the life
// of the device.
constexpr size_t kResidencyTxKeep = 256;

// The pool keeps the last transaction with the room its lists grew to, so a warm call takes no heap block. Two calls
// at once are no problem: the second makes its own transaction, and the pool keeps whichever is given back last.
// When pool is null (32-bit or private-slab-off), allocates directly for active dedicated RT init pins only.
ResidencyTx* take_residency_tx(SlabPool* pool) noexcept {
    if (pool) {
        if (ResidencyTx* tx = pool->residency_tx.exchange(nullptr, std::memory_order_acquire)) {
            tx->items.clear();
            tx->locked_slabs.clear();
            tx->kernel_slabs.clear();
            tx->extra_evicts.clear();
            tx->pins.clear();
            tx->pin_extra_evicts.clear();
            return tx;
        }
    }
    return new (std::nothrow) ResidencyTx();
}

void free_residency_tx(SlabPool* pool) noexcept {
    delete pool->residency_tx.exchange(nullptr, std::memory_order_acquire);
}

void give_residency_tx(SlabPool* pool, ResidencyTx* tx) noexcept {
    if (!tx) return;
    if (!pool || tx->items.capacity() > kResidencyTxKeep || tx->locked_slabs.capacity() > kResidencyTxKeep ||
        tx->pins.capacity() > kResidencyTxKeep) {
        delete tx;
        return;
    }
    // Release for the transaction that goes in, acquire for the one that comes out and is freed here.
    delete pool->residency_tx.exchange(tx, std::memory_order_acq_rel);
}

struct ResidencyTxReturn {
    SlabPool* pool;
    void operator()(ResidencyTx* tx) const noexcept { give_residency_tx(pool, tx); }
};
using ResidencyTxPtr = std::unique_ptr<ResidencyTx, ResidencyTxReturn>;

void wait_slabs_idle_locked(SlabPool* pool, const std::vector<Slab*>& slabs) noexcept {
    for (;;) {
        bool any_busy = false;
        for (Slab* s : slabs) {
            if (s->residency_in_flight != 0) {
                any_busy = true;
                break;
            }
        }
        if (!any_busy) break;
        uint32_t epoch = pool->residency_epoch;
        ReleaseSRWLockExclusive(&pool->residency_lock);
        WaitOnAddress(&pool->residency_epoch, &epoch, sizeof(epoch), INFINITE);
        AcquireSRWLockExclusive(&pool->residency_lock);
    }
}

void wait_pins_idle_locked(DeviceContext* c, const std::vector<ResidencyTx::PinItem>& pins) noexcept {
    for (;;) {
        bool any_busy = false;
        for (const auto& item : pins) {
            if (item.pin->residency_in_flight != 0) {
                any_busy = true;
                break;
            }
        }
        if (!any_busy) break;
        uint32_t epoch = c->residency_pin_epoch;
        ReleaseSRWLockExclusive(&c->residency_pin_lock);
        WaitOnAddress(&c->residency_pin_epoch, &epoch, sizeof(epoch), INFINITE);
        AcquireSRWLockExclusive(&c->residency_pin_lock);
    }
}

// Lock-free fast-check for an active dedicated committed RT/DS init residency pin.
// Returns null with zero locks or allocations for all steady-state and non-RT objects.
BackingInitPin* backing_init_pin_of(DeviceContext* c, D3D12DDI_HANDLE_AND_TYPE object) noexcept {
    if (!c || !object.Handle) return nullptr;
    const Backing* b = nullptr;
    switch (object.Type) {
    case D3D12DDI_HT_HEAP:
        if (auto* h = record_of<HeapRecord>(object.Handle, Tag::Heap, c)) b = h->backing;
        break;
    case D3D12DDI_HT_0012_RESOURCE:
        if (auto* r = record_of<ResourceRecord>(object.Handle, Tag::Resource, c)) b = r->backing;
        break;
    default:
        return nullptr;
    }
    if (!b || !b->init_pin || !b->imported || !b->memory.allocation) return nullptr;
    if (!b->init_pin->active_or_deferred.load(std::memory_order_acquire)) return nullptr;
    return b->init_pin;
}

// The part of a transaction that MakeResident and Evict share. It takes no lock and changes no residency state, so
// every refusal is here, before there is anything to roll back. It writes the kernel allocation of each object with
// one of its own to out_allocations (publish_residency_plan removes the duplicates), and it gathers slab children
// and active dedicated RT init pins in *out_tx. *out_tx stays null for steady-state batches without slabs or active
// init pins, which need no transaction at all.
HRESULT resolve_residency_batch(DeviceContext* c, UINT count, const D3D12DDI_HANDLE_AND_TYPE* objects,
                                D3DKMT_HANDLE* out_allocations, UINT out_capacity, uint32_t* out_n,
                                ResidencyTxPtr* out_tx) noexcept {
    if (!c || (count && (!objects || !out_allocations)) || out_capacity < count) return E_INVALIDARG;
    ResidencyTxPtr tx{nullptr, ResidencyTxReturn{c->slab_pool}};
    uint32_t n = 0;
    try {
        for (UINT i = 0; i < count; ++i) {
            if (SlabSuballoc* sa = c->slab_pool ? slab_suballoc_of(c, objects[i]) : nullptr) {
                if (!tx) {
                    tx.reset(take_residency_tx(c->slab_pool));
                    if (!tx) return E_OUTOFMEMORY;
                    tx->items.reserve(count - i);
                }
                tx->items.push_back({sa, false, true});
                continue;
            }
            if (BackingInitPin* pin = backing_init_pin_of(c, objects[i])) {
                if (!tx) {
                    tx.reset(take_residency_tx(c->slab_pool));
                    if (!tx) return E_OUTOFMEMORY;
                }
                tx->pins.push_back({pin, false});
                continue;
            }
            D3DKMT_HANDLE alloc = 0;
            const HRESULT hr = object_allocation(c, objects[i], &alloc);
            if (hr == S_FALSE && !alloc) continue;
            if (hr != S_OK || !alloc) return FAILED(hr) ? hr : E_UNEXPECTED;
            out_allocations[n++] = alloc;
        }
        if (tx) {
            if (!tx->items.empty()) {
                auto& items = tx->items;
                std::sort(items.begin(), items.end(), [](const ResidencyTx::Item& a, const ResidencyTx::Item& b) {
                    return std::less<>{}(a.sa, b.sa);
                });
                items.erase(std::unique(items.begin(), items.end(),
                                        [](const ResidencyTx::Item& a, const ResidencyTx::Item& b) {
                                            return a.sa == b.sa;
                                        }),
                            items.end());
                auto& slabs = tx->locked_slabs;
                slabs.reserve(items.size());
                for (const auto& item : items) {
                    Slab* s = item.sa->slab;
                    if (!s->backing || !s->backing->memory.allocation) return E_UNEXPECTED;
                    slabs.push_back(s);
                }
                std::sort(slabs.begin(), slabs.end(), std::less<>{});
                slabs.erase(std::unique(slabs.begin(), slabs.end()), slabs.end());
                tx->kernel_slabs.reserve(slabs.size());
            }
            if (!tx->pins.empty()) {
                auto& pins = tx->pins;
                std::sort(pins.begin(), pins.end(),
                          [](const ResidencyTx::PinItem& a, const ResidencyTx::PinItem& b) {
                              return std::less<>{}(a.pin, b.pin);
                          });
                pins.erase(std::unique(pins.begin(), pins.end(),
                                       [](const ResidencyTx::PinItem& a, const ResidencyTx::PinItem& b) {
                                           return a.pin == b.pin;
                                       }),
                           pins.end());
            }
        }
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    *out_n = n;
    *out_tx = std::move(tx);
    return S_OK;
}

// The end of both preparations, after the residency state changed. Each allocation goes to the kernel once. A batch
// without a kernel call is complete already, so it gives no token.
void publish_residency_plan(D3DKMT_HANDLE* allocations, uint32_t n, ResidencyTxPtr tx,
                            ResidencyPlan* out_plan) noexcept {
    std::sort(allocations, allocations + n);
    out_plan->kernel_count = static_cast<uint32_t>(std::unique(allocations, allocations + n) - allocations);
    out_plan->shared_slab = tx && !tx->kernel_slabs.empty();
    out_plan->token = n ? tx.release() : nullptr;
}

} // namespace

HRESULT prepare_residency_make(DeviceContext* c, UINT count, const D3D12DDI_HANDLE_AND_TYPE* objects,
                               D3D12DDI_HRTPAGINGQUEUE queue, D3DKMT_HANDLE* out_allocations,
                               UINT out_capacity, ResidencyPlan* out_plan) noexcept {
    (void)queue;
    if (!out_plan) return E_INVALIDARG;
    *out_plan = {};
    uint32_t n = 0;
    ResidencyTxPtr tx{nullptr, ResidencyTxReturn{nullptr}};   // resolve brings the pool with the transaction
    const HRESULT hr = resolve_residency_batch(c, count, objects, out_allocations, out_capacity, &n, &tx);
    if (hr != S_OK) return hr;
    if (tx) {
        SlabPool* pool = c->slab_pool;
        bool slabs_pinned = false;
        // Strict non-nested lock order: pool->residency_lock (release) -> c->residency_pin_lock (release).
        if (pool && !tx->locked_slabs.empty()) {
            AcquireSRWLockExclusive(&pool->residency_lock);
            wait_slabs_idle_locked(pool, tx->locked_slabs);

            // Determine which slabs must go to kernel MakeResidentCb BEFORE mutating any child/slab state:
            //   - kernel_residency_refs == 0 (first runtime MakeResident or previously evicted), OR
            //   - pending_sync == true (prior MakeResident returned E_PENDING and no S_OK has confirmed completion yet,
            //     so every subsequent MakeResident on any paging queue gets a valid fence on its own paging queue).
            for (Slab* s : tx->locked_slabs) {
                if (s->kernel_residency_refs == 0 || s->pending_sync) {
                    out_allocations[n++] = s->backing->memory.allocation;
                    tx->kernel_slabs.push_back(s);
                } else {
                    pool->make_resident_elided.fetch_add(1, std::memory_order_relaxed);
                }
            }
            for (auto& item : tx->items) {
                ++item.sa->residency_count;
                if (item.sa->residency_count == 1) {
                    item.changed_child = true;
                    ++item.sa->slab->resident_children;
                }
            }
            // Hold slabs in-flight while a kernel call is pending or while pins below may still add a kernel call.
            if (n || !tx->pins.empty()) {
                for (Slab* s : tx->locked_slabs) s->residency_in_flight = 1;
                slabs_pinned = true;
            }
            ReleaseSRWLockExclusive(&pool->residency_lock);
        }
        if (!tx->pins.empty()) {
            AcquireSRWLockExclusive(&c->residency_pin_lock);
            wait_pins_idle_locked(c, tx->pins);
            for (auto& item : tx->pins) {
                if (item.pin->deferred_evicts > 0) {
                    --item.pin->deferred_evicts;
                    item.elided = true;
                } else {
                    item.elided = false;
                    out_allocations[n++] = item.pin->allocation;
                }
            }
            if (n) {
                for (auto& item : tx->pins) item.pin->residency_in_flight = 1;
            } else {
                // Batch completes immediately without a kernel call: clear active_or_deferred on pins now idle.
                for (auto& item : tx->pins) {
                    const bool keep =
                        item.pin->backing_alive && (item.pin->init_active || item.pin->deferred_evicts > 0);
                    item.pin->active_or_deferred.store(keep, std::memory_order_release);
                }
            }
            ReleaseSRWLockExclusive(&c->residency_pin_lock);
        }
        if (slabs_pinned && !n) {
            AcquireSRWLockExclusive(&pool->residency_lock);
            for (Slab* s : tx->locked_slabs) s->residency_in_flight = 0;
            ++pool->residency_epoch;
            ReleaseSRWLockExclusive(&pool->residency_lock);
            WakeByAddressAll(&pool->residency_epoch);
        }
    }
    publish_residency_plan(out_allocations, n, std::move(tx), out_plan);
    return S_OK;
}

void finish_residency_make(DeviceContext* c, void* token, HRESULT hr,
                           D3D12DDI_HRTPAGINGQUEUE queue, uint64_t paging_fence) noexcept {
    (void)queue;
    (void)paging_fence;
    auto* tx = static_cast<ResidencyTx*>(token);
    if (!tx) return;
    SlabPool* pool = c ? c->slab_pool : nullptr;
    const bool accepted = (hr == S_OK || hr == E_PENDING);
    if (pool && !tx->locked_slabs.empty()) {
        AcquireSRWLockExclusive(&pool->residency_lock);
        if (accepted) {
            for (Slab* s : tx->kernel_slabs) {
                s->virgin_hold = false;
                ++s->kernel_residency_refs;
                s->pending_sync = (hr == E_PENDING);
                update_acquire_ready_locked(s);
            }
        } else {
            for (auto& item : tx->items) {
                if (item.sa->residency_count > 0) --item.sa->residency_count;
                if (item.changed_child && item.sa->slab->resident_children > 0) --item.sa->slab->resident_children;
            }
        }
        for (Slab* s : tx->locked_slabs) s->residency_in_flight = 0;
        ++pool->residency_epoch;
        ReleaseSRWLockExclusive(&pool->residency_lock);
        WakeByAddressAll(&pool->residency_epoch);
    }
    if (c && !tx->pins.empty()) {
        AcquireSRWLockExclusive(&c->residency_pin_lock);
        if (!accepted) {
            for (auto& item : tx->pins) {
                if (item.elided) ++item.pin->deferred_evicts;
            }
        }
        for (auto& item : tx->pins) {
            item.pin->residency_in_flight = 0;
            const bool keep = item.pin->backing_alive && (item.pin->init_active || item.pin->deferred_evicts > 0);
            item.pin->active_or_deferred.store(keep, std::memory_order_release);
        }
        ++c->residency_pin_epoch;
        ReleaseSRWLockExclusive(&c->residency_pin_lock);
        WakeByAddressAll(&c->residency_pin_epoch);
    }
    give_residency_tx(pool, tx);
}

HRESULT prepare_residency_evict(DeviceContext* c, UINT count, const D3D12DDI_HANDLE_AND_TYPE* objects,
                                D3DKMT_HANDLE* out_allocations, UINT out_capacity,
                                ResidencyPlan* out_plan) noexcept {
    if (!out_plan) return E_INVALIDARG;
    *out_plan = {};
    uint32_t n = 0;
    ResidencyTxPtr tx{nullptr, ResidencyTxReturn{nullptr}};   // resolve brings the pool with the transaction
    const HRESULT hr = resolve_residency_batch(c, count, objects, out_allocations, out_capacity, &n, &tx);
    if (hr != S_OK) return hr;
    if (tx) {
        // The last room this transaction needs, before the lock: no step after the first change of the residency state
        // may fail. On a warm pool the list already holds it.
        if (!tx->locked_slabs.empty()) {
            try {
                tx->extra_evicts.reserve(tx->locked_slabs.size());
            } catch (...) {
                return E_OUTOFMEMORY;
            }
        }
        if (!tx->pins.empty()) {
            try {
                tx->pin_extra_evicts.reserve(tx->pins.size());
            } catch (...) {
                return E_OUTOFMEMORY;
            }
        }
        SlabPool* pool = c->slab_pool;
        bool slabs_pinned = false;
        // Strict non-nested lock order: pool->residency_lock (release) -> c->residency_pin_lock (release).
        if (pool && !tx->locked_slabs.empty()) {
            AcquireSRWLockExclusive(&pool->residency_lock);
            wait_slabs_idle_locked(pool, tx->locked_slabs);

            for (auto& item : tx->items) {
                if (item.sa->residency_count > 0) {
                    --item.sa->residency_count;
                    if (item.sa->residency_count == 0) {
                        item.changed_child = true;
                        if (item.sa->slab->resident_children > 0) --item.sa->slab->resident_children;
                    }
                } else {
                    item.active = false;
                }
            }
            for (Slab* s : tx->locked_slabs) {
                if (s->resident_children == 0 && s->pending_init_children == 0 && s->kernel_residency_refs > 0) {
                    out_allocations[n++] = s->backing->memory.allocation;
                    tx->kernel_slabs.push_back(s);
                    s->acquire_ready.store(0, std::memory_order_release);
                } else {
                    pool->evict_elided.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (n || !tx->pins.empty()) {
                for (Slab* s : tx->locked_slabs) s->residency_in_flight = 1;
                slabs_pinned = true;
            }
            ReleaseSRWLockExclusive(&pool->residency_lock);
        }
        if (!tx->pins.empty()) {
            AcquireSRWLockExclusive(&c->residency_pin_lock);
            wait_pins_idle_locked(c, tx->pins);
            for (auto& item : tx->pins) {
                if (item.pin->init_active) {
                    ++item.pin->deferred_evicts;
                    item.elided = true;
                } else {
                    item.elided = false;
                    out_allocations[n++] = item.pin->allocation;
                }
            }
            if (n) {
                for (auto& item : tx->pins) item.pin->residency_in_flight = 1;
            }
            ReleaseSRWLockExclusive(&c->residency_pin_lock);
        }
        if (slabs_pinned && !n) {
            AcquireSRWLockExclusive(&pool->residency_lock);
            for (Slab* s : tx->locked_slabs) s->residency_in_flight = 0;
            ++pool->residency_epoch;
            ReleaseSRWLockExclusive(&pool->residency_lock);
            WakeByAddressAll(&pool->residency_epoch);
        }
    }
    publish_residency_plan(out_allocations, n, std::move(tx), out_plan);
    return S_OK;
}

void finish_residency_evict(DeviceContext* c, void* token, HRESULT hr) noexcept {
    auto* tx = static_cast<ResidencyTx*>(token);
    if (!tx) return;
    SlabPool* pool = c ? c->slab_pool : nullptr;
    if (pool && !tx->locked_slabs.empty()) {
        AcquireSRWLockExclusive(&pool->residency_lock);
        if (hr == S_OK) {
            for (Slab* s : tx->kernel_slabs) {
                s->virgin_hold = false;
                if (s->kernel_residency_refs > 0) --s->kernel_residency_refs;
                if (s->kernel_residency_refs == 0) {
                    s->pending_sync = false;
                    s->ever_evicted = true;
                    update_acquire_ready_locked(s);
                } else if (pool->evict_slab && s->backing && s->backing->memory.allocation) {
                    tx->extra_evicts.push_back({s, s->backing->memory.allocation, s->kernel_residency_refs, 0});
                    s->acquire_ready.store(0, std::memory_order_release);
                } else {
                    update_acquire_ready_locked(s);
                }
            }
            if (!tx->extra_evicts.empty()) {
                // All tx->locked_slabs stay pinned with residency_in_flight = 1 while extra refs are dropped.
                ReleaseSRWLockExclusive(&pool->residency_lock);
                for (auto& ex : tx->extra_evicts) {
                    for (uint32_t i = 0; i < ex.count; ++i) {
                        if (pool->evict_slab(pool->evict_cookie, ex.alloc, 1) == S_OK)
                            ++ex.dropped;
                        else
                            break;
                    }
                }
                AcquireSRWLockExclusive(&pool->residency_lock);
                for (const auto& ex : tx->extra_evicts) {
                    if (ex.slab->kernel_residency_refs >= ex.dropped)
                        ex.slab->kernel_residency_refs -= ex.dropped;
                    else
                        ex.slab->kernel_residency_refs = 0;
                    if (ex.slab->kernel_residency_refs == 0) {
                        ex.slab->pending_sync = false;
                        ex.slab->ever_evicted = true;
                    }
                    update_acquire_ready_locked(ex.slab);
                }
            }
        } else {
            for (auto& item : tx->items) {
                if (!item.active) continue;
                if (item.changed_child) ++item.sa->slab->resident_children;
                ++item.sa->residency_count;
            }
            for (Slab* s : tx->kernel_slabs) update_acquire_ready_locked(s);
        }
        for (Slab* s : tx->locked_slabs) s->residency_in_flight = 0;
        ++pool->residency_epoch;
        ReleaseSRWLockExclusive(&pool->residency_lock);
        WakeByAddressAll(&pool->residency_epoch);
    }
    if (c && !tx->pins.empty()) {
        ResidencyEvictHook evict_fn = c->residency_evict;
        void* evict_cookie = c->residency_evict_cookie;
        if (!evict_fn && pool && pool->evict_slab) {
            evict_fn = pool->evict_slab;
            evict_cookie = pool->evict_cookie;
        }
        AcquireSRWLockExclusive(&c->residency_pin_lock);
        if (hr == S_OK) {
            if (evict_fn) {
                for (auto& item : tx->pins) {
                    BackingInitPin* pin = item.pin;
                    if (!pin->init_active && pin->backing_alive && pin->deferred_evicts > 0 && pin->allocation) {
                        tx->pin_extra_evicts.push_back({pin, pin->allocation, pin->deferred_evicts, 0});
                        pin->deferred_evicts = 0;
                    }
                }
            }
            if (!tx->pin_extra_evicts.empty()) {
                // All tx->pins keep residency_in_flight == 1 while retrying preserved deferred_evicts outside the lock.
                ReleaseSRWLockExclusive(&c->residency_pin_lock);
                for (auto& ex : tx->pin_extra_evicts) {
                    for (uint32_t i = 0; i < ex.count; ++i) {
                        if (evict_fn(evict_cookie, ex.alloc, 1) == S_OK)
                            ++ex.dropped;
                        else
                            break;
                    }
                }
                AcquireSRWLockExclusive(&c->residency_pin_lock);
                for (const auto& ex : tx->pin_extra_evicts) {
                    const uint32_t remaining = ex.count - ex.dropped;
                    if (ex.pin->backing_alive && remaining > 0) ex.pin->deferred_evicts += remaining;
                }
            }
        } else {
            for (auto& item : tx->pins) {
                if (item.elided && item.pin->deferred_evicts > 0) --item.pin->deferred_evicts;
            }
        }
        for (auto& item : tx->pins) {
            item.pin->residency_in_flight = 0;
            const bool keep = item.pin->backing_alive && (item.pin->init_active || item.pin->deferred_evicts > 0);
            item.pin->active_or_deferred.store(keep, std::memory_order_release);
        }
        ++c->residency_pin_epoch;
        ReleaseSRWLockExclusive(&c->residency_pin_lock);
        WakeByAddressAll(&c->residency_pin_epoch);
    }
    give_residency_tx(pool, tx);
}

} // namespace engine_ddi
