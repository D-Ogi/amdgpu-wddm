// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// engine-ddi: WDDM2 batched markers and per-queue history buffer ring (BD-506).
#include "markers.h"
#include "replay.h"
#include <algorithm>
#include <cstring>
#include <vector>

namespace engine_ddi {

namespace {

constexpr uint32_t kDefaultChunkSlots = 256u;
constexpr uint32_t kMaxPooledChunksPerType = 64u;
constexpr uint32_t kHistoryRingSlots = 16u;
constexpr uint64_t kDefaultHistoryBytes = 64u * 1024u;
constexpr uint64_t kHistoryAlignBytes = 4096u;
constexpr DWORD kHistorySlotWaitMs = 2000u;

struct HistoryBufferHeader {
    uint32_t render_cb_sequence;
    uint32_t num_timestamps;
    uint32_t private_data_size;
    uint32_t reserved;
};
static_assert(sizeof(HistoryBufferHeader) == 16, "DXGK_HISTORY_BUFFER_HEADER layout");

struct MarkerQueryChunk {
    ID3D12QueryHeap* heap = nullptr;
    D3D12_QUERY_HEAP_TYPE type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    uint32_t capacity = 0;
    std::atomic<uint32_t> refs{1};
};

} // namespace

struct MarkerChunkPool {
    SRWLOCK lock = SRWLOCK_INIT;
    std::vector<MarkerQueryChunk*> timestamp_chunks;
    std::vector<MarkerQueryChunk*> copy_chunks;
};

struct CommandListMarkers {
    struct ChunkUse {
        MarkerQueryChunk* chunk = nullptr;
        uint32_t used = 0;
        uint32_t committed = 0;
    };
    std::vector<ChunkUse> chunks;
    std::vector<uint64_t> seq_numbers;
    bool pending_top = false;
    bool pending_bundle = false;
    std::atomic<bool> submitted{false};
    uint32_t pending_chunk = 0;
    uint32_t pending_slot = 0;
    uint32_t pending_bundle_markers = 0;
    // Bundle-only relative slot bookkeeping (read-only after bundle Close, safe for repeated ExecuteBundle).
    uint32_t bundle_marker_count = 0;
    uint32_t bundle_committed_slots = 0;
    uint32_t bundle_max_slots = 0;
};

struct QueueHistorySlot {
    HistoryBufferMemory memory{};
    ID3D12Heap* heap = nullptr;
    void* cpu_ptr = nullptr;
    ID3D12Resource* buffer = nullptr;
    ID3D12CommandAllocator* prologue_alloc = nullptr;
    ID3D12GraphicsCommandList* prologue_list = nullptr;
    ID3D12CommandAllocator* epilogue_alloc = nullptr;
    ID3D12GraphicsCommandList* epilogue_list = nullptr;
    ID3D12QueryHeap* sub_heap = nullptr;
    uint64_t fence_value = 0;
    std::vector<MarkerQueryChunk*> retained_chunks;
    std::vector<uint32_t> seq_low_storage;
    std::vector<BC250_VKD3D_BATCHED_MARKER> batched_markers;
};

struct QueueHistoryRing {
    QueueHistorySlot slots[kHistoryRingSlots]{};
    uint32_t next_slot = 0;
    HANDLE wait_event = nullptr;
};

namespace {

bool markers_runtime_ready(const DeviceContext* c) noexcept {
    return c && c->funcs.WriteTimestamp && c->funcs.ExecuteBundleWithTimestamps &&
           c->funcs.ExecuteCommandListsWithMarkers && c->history_alloc && c->history_free;
}

D3D12_QUERY_HEAP_TYPE query_heap_type_for(D3D12_COMMAND_LIST_TYPE type) noexcept {
    return type == D3D12_COMMAND_LIST_TYPE_COPY ? D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP
                                                : D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
}

void chunk_add_ref(MarkerQueryChunk* ch) noexcept {
    if (ch) ch->refs.fetch_add(1, std::memory_order_relaxed);
}

void chunk_release(DeviceContext* c, MarkerQueryChunk* ch) noexcept {
    if (!ch) return;
    if (ch->refs.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    if (c && c->marker_pool && ch->capacity == kDefaultChunkSlots) {
        AcquireSRWLockExclusive(&c->marker_pool->lock);
        auto& vec = (ch->type == D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP) ? c->marker_pool->copy_chunks
                                                                             : c->marker_pool->timestamp_chunks;
        if (vec.size() < kMaxPooledChunksPerType) {
            try {
                vec.push_back(ch);
                ReleaseSRWLockExclusive(&c->marker_pool->lock);
                return;
            } catch (...) {
            }
        }
        ReleaseSRWLockExclusive(&c->marker_pool->lock);
    }
    if (ch->heap) ch->heap->Release();
    delete ch;
}

MarkerQueryChunk* chunk_acquire(DeviceContext* c, D3D12_QUERY_HEAP_TYPE type, uint32_t min_slots) noexcept {
    const uint32_t wanted = std::max(min_slots, kDefaultChunkSlots);
    if (wanted == kDefaultChunkSlots && c->marker_pool) {
        AcquireSRWLockExclusive(&c->marker_pool->lock);
        auto& vec = (type == D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP) ? c->marker_pool->copy_chunks
                                                                         : c->marker_pool->timestamp_chunks;
        if (!vec.empty()) {
            MarkerQueryChunk* ch = vec.back();
            vec.pop_back();
            ReleaseSRWLockExclusive(&c->marker_pool->lock);
            ch->refs.store(1, std::memory_order_relaxed);
            return ch;
        }
        ReleaseSRWLockExclusive(&c->marker_pool->lock);
    }
    D3D12_QUERY_HEAP_DESC desc{};
    desc.Type = type;
    desc.Count = wanted;
    desc.NodeMask = 0;
    ID3D12QueryHeap* heap = nullptr;
    const HRESULT hr = c->device->CreateQueryHeap(&desc, __uuidof(ID3D12QueryHeap), reinterpret_cast<void**>(&heap));
    if (FAILED(hr) || !heap) return nullptr;
    auto* ch = make_new<MarkerQueryChunk>();
    if (!ch) {
        heap->Release();
        return nullptr;
    }
    ch->heap = heap;
    ch->type = type;
    ch->capacity = wanted;
    ch->refs.store(1, std::memory_order_relaxed);
    return ch;
}

CommandListMarkers* ensure_markers(CommandListRecord* l) noexcept {
    if (!l->markers) {
        l->markers = make_new<CommandListMarkers>();
        if (!l->markers) return nullptr;
    }
    return l->markers;
}

void drop_uncommitted(CommandListMarkers* m) noexcept {
    if (!m) return;
    if (m->pending_top || m->pending_bundle) {
        if (m->pending_chunk < m->chunks.size()) m->chunks[m->pending_chunk].used = m->chunks[m->pending_chunk].committed;
        m->pending_top = false;
        m->pending_bundle = false;
        m->pending_bundle_markers = 0;
    }
}

bool reserve_contiguous_slots(DeviceContext* c, CommandListRecord* l, CommandListMarkers* m, uint32_t count,
                              uint32_t* out_chunk, uint32_t* out_slot) noexcept {
    if (!count) return false;
    if (!m->chunks.empty()) {
        auto& back = m->chunks.back();
        if (back.used <= back.chunk->capacity && back.chunk->capacity - back.used >= count) {
            *out_chunk = static_cast<uint32_t>(m->chunks.size() - 1u);
            *out_slot = back.used;
            back.used += count;
            return true;
        }
    }
    MarkerQueryChunk* ch = chunk_acquire(c, query_heap_type_for(l->type), count);
    if (!ch) return false;
    try {
        m->chunks.push_back({ch, count, 0u});
    } catch (...) {
        chunk_release(c, ch);
        return false;
    }
    *out_chunk = static_cast<uint32_t>(m->chunks.size() - 1u);
    *out_slot = 0u;
    return true;
}

void release_slot_retained(DeviceContext* c, QueueHistorySlot& slot) noexcept {
    for (MarkerQueryChunk* ch : slot.retained_chunks) chunk_release(c, ch);
    slot.retained_chunks.clear();
}

void free_slot_buffer(DeviceContext* c, QueueHistorySlot& slot, bool retired) noexcept {
    if (retired) {
        if (slot.buffer) {
            slot.buffer->Release();
            slot.buffer = nullptr;
        }
        if (slot.heap) {
            if (slot.cpu_ptr && c->funcs.UnmapHeap) c->funcs.UnmapHeap(slot.heap);
            slot.cpu_ptr = nullptr;
            slot.heap->Release();
            slot.heap = nullptr;
        }
        if (slot.memory.memory && c->history_free) {
            c->history_free(c->history_ctx, slot.memory.memory);
        }
        slot.memory = {};
    } else {
        // Queue was not proven retired: keep GPU-visible memory unfreed for device teardown (V10).
        slot.buffer = nullptr;
        slot.heap = nullptr;
        slot.cpu_ptr = nullptr;
        slot.memory = {};
    }
}

void destroy_slot(DeviceContext* c, QueueHistorySlot& slot, bool retired) noexcept {
    if (retired) {
        release_slot_retained(c, slot);
        if (slot.prologue_list) slot.prologue_list->Release();
        if (slot.prologue_alloc) slot.prologue_alloc->Release();
        if (slot.epilogue_list) slot.epilogue_list->Release();
        if (slot.epilogue_alloc) slot.epilogue_alloc->Release();
        if (slot.sub_heap) slot.sub_heap->Release();
    } else {
        slot.retained_chunks.clear();
    }
    slot.prologue_list = nullptr;
    slot.prologue_alloc = nullptr;
    slot.epilogue_list = nullptr;
    slot.epilogue_alloc = nullptr;
    slot.sub_heap = nullptr;
    free_slot_buffer(c, slot, retired);
    slot.fence_value = 0;
}

HRESULT ensure_slot_resources(DeviceContext* c, EngineQueue* q, QueueHistorySlot& slot, uint64_t min_bytes) noexcept {
    if (!slot.sub_heap) {
        D3D12_QUERY_HEAP_DESC qdesc{};
        qdesc.Type = query_heap_type_for(q->type);
        qdesc.Count = 2;
        qdesc.NodeMask = 0;
        HRESULT hr = c->device->CreateQueryHeap(&qdesc, __uuidof(ID3D12QueryHeap),
                                                reinterpret_cast<void**>(&slot.sub_heap));
        if (FAILED(hr) || !slot.sub_heap) return FAILED(hr) ? hr : E_OUTOFMEMORY;
    }
    if (!slot.prologue_alloc) {
        HRESULT hr = c->device->CreateCommandAllocator(q->type, __uuidof(ID3D12CommandAllocator),
                                                       reinterpret_cast<void**>(&slot.prologue_alloc));
        if (FAILED(hr)) return hr;
    }
    if (!slot.prologue_list) {
        HRESULT hr = c->device4->CreateCommandList1(0, q->type, D3D12_COMMAND_LIST_FLAG_NONE,
                                                    __uuidof(ID3D12GraphicsCommandList),
                                                    reinterpret_cast<void**>(&slot.prologue_list));
        if (FAILED(hr)) return hr;
    }
    if (!slot.epilogue_alloc) {
        HRESULT hr = c->device->CreateCommandAllocator(q->type, __uuidof(ID3D12CommandAllocator),
                                                       reinterpret_cast<void**>(&slot.epilogue_alloc));
        if (FAILED(hr)) return hr;
    }
    if (!slot.epilogue_list) {
        HRESULT hr = c->device4->CreateCommandList1(0, q->type, D3D12_COMMAND_LIST_FLAG_NONE,
                                                    __uuidof(ID3D12GraphicsCommandList),
                                                    reinterpret_cast<void**>(&slot.epilogue_list));
        if (FAILED(hr)) return hr;
    }

    const uint64_t rounded = ((std::max(min_bytes, kDefaultHistoryBytes) + kHistoryAlignBytes - 1u) / kHistoryAlignBytes) *
                             kHistoryAlignBytes;
    if (slot.buffer && slot.memory.byte_size >= rounded) return S_OK;

    // Slot is proven retired before ensure_slot_resources is called, so growing frees old buffer in V10 order.
    free_slot_buffer(c, slot, true);

    HistoryBufferMemory mem{};
    HRESULT hr = c->history_alloc(c->history_ctx, rounded, &mem);
    if (FAILED(hr) || !mem.memory || mem.byte_size < rounded) {
        if (mem.memory) c->history_free(c->history_ctx, mem.memory);
        return FAILED(hr) ? hr : E_OUTOFMEMORY;
    }

    BC250_VKD3D_IMPORTED_MEMORY imported{};
    imported.Size = sizeof(imported);
    imported.Memory = mem.memory;
    imported.AllocationSize = mem.byte_size;
    imported.MemoryTypeIndex = mem.memory_type_index;
    imported.Flags = BC250_VKD3D_IMPORTED_MEMORY_FLAG_DEVICE_ADDRESS;

    D3D12_HEAP_DESC hdesc{};
    hdesc.SizeInBytes = mem.byte_size;
    hdesc.Properties.Type = D3D12_HEAP_TYPE_READBACK;
    hdesc.Properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    hdesc.Properties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    hdesc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    hdesc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;

    ID3D12Heap* heap = nullptr;
    hr = c->funcs.CreateHeapFromMemory(c->device, &imported, &hdesc, __uuidof(ID3D12Heap),
                                       reinterpret_cast<void**>(&heap));
    if (FAILED(hr) || !heap) {
        c->history_free(c->history_ctx, mem.memory);
        return FAILED(hr) ? hr : E_OUTOFMEMORY;
    }

    void* cpu_ptr = nullptr;
    hr = c->funcs.MapHeap(heap, &cpu_ptr);
    if (FAILED(hr) || !cpu_ptr) {
        heap->Release();
        c->history_free(c->history_ctx, mem.memory);
        return FAILED(hr) ? hr : E_FAIL;
    }

    D3D12_RESOURCE_DESC rdesc{};
    rdesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rdesc.Alignment = 0;
    rdesc.Width = mem.byte_size;
    rdesc.Height = 1;
    rdesc.DepthOrArraySize = 1;
    rdesc.MipLevels = 1;
    rdesc.Format = DXGI_FORMAT_UNKNOWN;
    rdesc.SampleDesc = {1, 0};
    rdesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rdesc.Flags = D3D12_RESOURCE_FLAG_NONE;

    ID3D12Resource* buffer = nullptr;
    hr = c->device->CreatePlacedResource(heap, 0, &rdesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                         __uuidof(ID3D12Resource), reinterpret_cast<void**>(&buffer));
    if (FAILED(hr) || !buffer) {
        c->funcs.UnmapHeap(heap);
        heap->Release();
        c->history_free(c->history_ctx, mem.memory);
        return FAILED(hr) ? hr : E_OUTOFMEMORY;
    }

    slot.memory = mem;
    slot.heap = heap;
    slot.cpu_ptr = cpu_ptr;
    slot.buffer = buffer;
    return S_OK;
}

QueueHistorySlot* acquire_retired_slot(DeviceContext* c, EngineQueue* q) noexcept {
    if (!q->history) {
        q->history = make_new<QueueHistoryRing>();
        if (!q->history) return nullptr;
    }
    QueueHistoryRing* ring = q->history;
    uint64_t done = observed_value(q);
    if (done == kFenceRemoved) return nullptr;

    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t offset = 0; offset < kHistoryRingSlots; ++offset) {
            const uint32_t idx = (ring->next_slot + offset) % kHistoryRingSlots;
            if (ring->slots[idx].fence_value <= done) {
                ring->next_slot = (idx + 1u) % kHistoryRingSlots;
                release_slot_retained(c, ring->slots[idx]);
                return &ring->slots[idx];
            }
        }
        if (pass == 1) break;
        // All 16 slots are in flight: wait boundedly for the oldest slot to retire.
        uint64_t min_fence = UINT64_MAX;
        for (const QueueHistorySlot& s : ring->slots) {
            if (s.fence_value < min_fence) min_fence = s.fence_value;
        }
        if (min_fence == UINT64_MAX || min_fence == UINT64_MAX - 1) return nullptr;
        if (q->vk_timeline != VK_NULL_HANDLE) {
            if (!c->timeline_vk_device || !c->timeline_wait) return nullptr;
            VkSemaphoreWaitInfo wait_info{};
            wait_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
            wait_info.semaphoreCount = 1;
            wait_info.pSemaphores = &q->vk_timeline;
            wait_info.pValues = &min_fence;
            const uint64_t timeout_ns = uint64_t{kHistorySlotWaitMs} * 1000000ull;
            const VkResult vr = c->timeline_wait(c->timeline_vk_device, &wait_info, timeout_ns);
            if (vr != VK_SUCCESS && vr != VK_TIMEOUT) return nullptr;
        } else {
            if (!q->fence) return nullptr;
            if (!ring->wait_event) ring->wait_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!ring->wait_event) return nullptr;
            if (FAILED(q->fence->SetEventOnCompletion(min_fence, ring->wait_event))) return nullptr;
            WaitForSingleObject(ring->wait_event, kHistorySlotWaitMs);
        }
        done = observed_value(q);
        if (done == kFenceRemoved) return nullptr;
    }
    return nullptr;
}

} // namespace

void markers_on_create_slow(CommandListRecord* l, uint32_t command_list_flags) noexcept {
    if (!l) return;
    DeviceContext* c = l->h.device;
    l->marker_flags = markers_runtime_ready(c) ? (command_list_flags & kMarkerAnyBit) : 0u;
}

void markers_on_reset_slow(CommandListRecord* l, uint32_t command_list_flags) noexcept {
    if (!l) return;
    DeviceContext* c = l->h.device;
    l->marker_flags = markers_runtime_ready(c) ? (command_list_flags & kMarkerAnyBit) : 0u;
    if (!l->markers) return;
    CommandListMarkers* m = l->markers;
    m->seq_numbers.clear();
    m->pending_top = false;
    m->pending_bundle = false;
    m->pending_chunk = 0;
    m->pending_slot = 0;
    m->pending_bundle_markers = 0;
    m->bundle_marker_count = 0;
    m->bundle_committed_slots = 0;
    m->bundle_max_slots = 0;
    if (m->submitted.load(std::memory_order_acquire)) {
        // Previously submitted chunks may still be read by GPU ResolveQueryData; release list's refs only.
        for (auto& ch : m->chunks) chunk_release(c, ch.chunk);
        m->chunks.clear();
        m->submitted.store(false, std::memory_order_relaxed);
    } else {
        // Never submitted: safe to reuse chunks in place without reallocating query heaps.
        for (auto& ch : m->chunks) {
            ch.used = 0;
            ch.committed = 0;
        }
    }
}

void markers_on_close_slow(CommandListRecord* l) noexcept {
    if (!l || !l->markers) return;
    drop_uncommitted(l->markers);
}

void markers_destroy_slow(CommandListRecord* l) noexcept {
    if (!l) return;
    l->marker_flags = 0;
    if (!l->markers) return;
    DeviceContext* c = l->h.device;
    for (auto& ch : l->markers->chunks) chunk_release(c, ch.chunk);
    delete l->markers;
    l->markers = nullptr;
}

void markers_before_gpu_op_slow(CommandListRecord* l) noexcept {
    if (!l || !l->recording || !(l->marker_flags & kMarkerFullPipelineBit)) return;
    DeviceContext* c = l->h.device;
    if (!markers_runtime_ready(c)) return;
    CommandListMarkers* m = ensure_markers(l);
    if (!m || m->pending_top || m->pending_bundle) return;

    const auto write_ts = c->funcs.WriteTimestamp;
    if (l->type == D3D12_COMMAND_LIST_TYPE_BUNDLE) {
        const uint32_t rel_top = m->bundle_committed_slots;
        m->pending_top = true;
        m->pending_slot = rel_top;
        m->bundle_max_slots = std::max(m->bundle_max_slots, rel_top + 1u);
        record(l, [write_ts, rel_top](ID3D12GraphicsCommandList* e) { write_ts(e, nullptr, rel_top, TRUE); });
        return;
    }

    uint32_t ci = 0;
    uint32_t slot = 0;
    if (!reserve_contiguous_slots(c, l, m, 2u, &ci, &slot)) return;
    ID3D12QueryHeap* heap = m->chunks[ci].chunk->heap;
    m->pending_top = true;
    m->pending_chunk = ci;
    m->pending_slot = slot;
    record(l, [write_ts, heap, slot](ID3D12GraphicsCommandList* e) { write_ts(e, heap, slot, TRUE); });
}

void markers_set_marker(CommandListRecord* l, UINT64 api_seq) noexcept {
    if (!l || !l->recording || !l->marker_flags) return;
    DeviceContext* c = l->h.device;
    if (!markers_runtime_ready(c)) return;
    CommandListMarkers* m = ensure_markers(l);
    if (!m) return;

    const bool full = (l->marker_flags & kMarkerFullPipelineBit) != 0;
    const uint32_t spm = full ? 2u : 1u;
    const auto write_ts = c->funcs.WriteTimestamp;

    if (l->type == D3D12_COMMAND_LIST_TYPE_BUNDLE) {
        if (full) {
            if (m->pending_top) {
                const uint32_t rel_eop = m->pending_slot + 1u;
                m->pending_top = false;
                m->bundle_committed_slots = m->pending_slot + 2u;
                m->bundle_max_slots = std::max(m->bundle_max_slots, m->bundle_committed_slots);
                ++m->bundle_marker_count;
                record(l, [write_ts, rel_eop](ID3D12GraphicsCommandList* e) { write_ts(e, nullptr, rel_eop, FALSE); });
            } else {
                const uint32_t rel_top = m->bundle_committed_slots;
                const uint32_t rel_eop = rel_top + 1u;
                m->bundle_committed_slots += 2u;
                m->bundle_max_slots = std::max(m->bundle_max_slots, m->bundle_committed_slots);
                ++m->bundle_marker_count;
                record(l, [write_ts, rel_top, rel_eop](ID3D12GraphicsCommandList* e) {
                    write_ts(e, nullptr, rel_top, TRUE);
                    write_ts(e, nullptr, rel_eop, FALSE);
                });
            }
        } else {
            const uint32_t rel_eop = m->bundle_committed_slots;
            m->bundle_committed_slots += 1u;
            m->bundle_max_slots = std::max(m->bundle_max_slots, m->bundle_committed_slots);
            ++m->bundle_marker_count;
            record(l, [write_ts, rel_eop](ID3D12GraphicsCommandList* e) { write_ts(e, nullptr, rel_eop, FALSE); });
        }
        return;
    }

    if (m->pending_bundle) {
        const uint32_t ci = m->pending_chunk;
        const uint32_t eb_slot = m->pending_slot;
        const uint32_t n_bundle = m->pending_bundle_markers;
        const uint32_t eop_slot = full ? (eb_slot + 1u) : eb_slot;
        const uint32_t end_slot = eb_slot + (1u + n_bundle) * spm;
        ID3D12QueryHeap* heap = m->chunks[ci].chunk->heap;
        m->pending_bundle = false;
        m->pending_bundle_markers = 0;

        try {
            m->seq_numbers.reserve(m->seq_numbers.size() + 1u + n_bundle);
            const uint64_t s_eb = api_seq >= n_bundle ? (api_seq - n_bundle) : 0u;
            for (uint32_t i = 0; i <= n_bundle; ++i) m->seq_numbers.push_back(s_eb + i);
        } catch (...) {
            m->chunks[ci].used = m->chunks[ci].committed;
            return;
        }
        m->chunks[ci].committed = end_slot;
        m->chunks[ci].used = end_slot;
        record(l, [write_ts, heap, eop_slot](ID3D12GraphicsCommandList* e) { write_ts(e, heap, eop_slot, FALSE); });
        return;
    }

    if (full && m->pending_top) {
        const uint32_t ci = m->pending_chunk;
        const uint32_t eop_slot = m->pending_slot + 1u;
        const uint32_t end_slot = m->pending_slot + 2u;
        ID3D12QueryHeap* heap = m->chunks[ci].chunk->heap;
        m->pending_top = false;
        try {
            m->seq_numbers.push_back(api_seq);
        } catch (...) {
            m->chunks[ci].used = m->chunks[ci].committed;
            return;
        }
        m->chunks[ci].committed = end_slot;
        m->chunks[ci].used = end_slot;
        record(l, [write_ts, heap, eop_slot](ID3D12GraphicsCommandList* e) { write_ts(e, heap, eop_slot, FALSE); });
        return;
    }

    // Standalone marker (BeginSubmission, EndSubmission, app SetMarker/BeginEvent/EndEvent) or legacy 0x1 mode.
    uint32_t ci = 0;
    uint32_t slot = 0;
    if (!reserve_contiguous_slots(c, l, m, spm, &ci, &slot)) return;
    ID3D12QueryHeap* heap = m->chunks[ci].chunk->heap;
    try {
        m->seq_numbers.push_back(api_seq);
    } catch (...) {
        m->chunks[ci].used = m->chunks[ci].committed;
        return;
    }
    m->chunks[ci].committed = slot + spm;
    m->chunks[ci].used = slot + spm;
    if (full) {
        record(l, [write_ts, heap, slot](ID3D12GraphicsCommandList* e) {
            write_ts(e, heap, slot, TRUE);
            write_ts(e, heap, slot + 1u, FALSE);
        });
    } else {
        record(l, [write_ts, heap, slot](ID3D12GraphicsCommandList* e) { write_ts(e, heap, slot, FALSE); });
    }
}

void markers_execute_bundle(CommandListRecord* parent, CommandListRecord* bundle) noexcept {
    DeviceContext* c = parent->h.device;
    const bool bundle_has_ops =
        bundle->marker_flags != 0 && bundle->markers &&
        (bundle->markers->bundle_marker_count > 0 || bundle->markers->bundle_max_slots > 0);

    if (!parent->marker_flags || !markers_runtime_ready(c)) {
        if (bundle_has_ops && c->funcs.ExecuteBundleWithTimestamps) {
            c->funcs.ExecuteBundleWithTimestamps(parent->list(), bundle->list(), nullptr, 0);
        } else {
            parent->list()->ExecuteBundle(bundle->list());
        }
        return;
    }

    CommandListMarkers* pm = ensure_markers(parent);
    if (!pm) {
        if (bundle_has_ops) c->funcs.ExecuteBundleWithTimestamps(parent->list(), bundle->list(), nullptr, 0);
        else parent->list()->ExecuteBundle(bundle->list());
        return;
    }

    drop_uncommitted(pm);
    const bool full = (parent->marker_flags & kMarkerFullPipelineBit) != 0;
    const uint32_t spm = full ? 2u : 1u;
    const uint32_t n_bundle = bundle_has_ops ? bundle->markers->bundle_marker_count : 0u;
    const uint32_t bundle_slots = bundle_has_ops ? bundle->markers->bundle_committed_slots : 0u;
    const bool expand_bundle = n_bundle > 0 && bundle_slots == n_bundle * spm;

    if (!expand_bundle) {
        // BundleMarkersDisabled or empty bundle: single ExecuteBundle marker on parent.
        if (full) {
            uint32_t ci = 0;
            uint32_t slot = 0;
            if (reserve_contiguous_slots(c, parent, pm, 2u, &ci, &slot)) {
                c->funcs.WriteTimestamp(parent->list(), pm->chunks[ci].chunk->heap, slot, TRUE);
                pm->pending_top = true;
                pm->pending_chunk = ci;
                pm->pending_slot = slot;
            }
        }
        if (bundle_has_ops) c->funcs.ExecuteBundleWithTimestamps(parent->list(), bundle->list(), nullptr, 0);
        else parent->list()->ExecuteBundle(bundle->list());
        return;
    }

    // Reserve [eb_top, eb_eop, bundle_slot_0 .. bundle_slot_(max_slots - 1)] contiguously in one chunk so the
    // entire parent list resolves strictly sequentially with one ResolveQueryData per chunk, and any dangling
    // uncommitted bundle ToP write before Close still lands strictly inside chunk->capacity.
    const uint32_t reserve_bundle_slots = std::max(bundle_slots, bundle->markers->bundle_max_slots);
    const uint32_t total_slots = spm + reserve_bundle_slots;
    uint32_t ci = 0;
    uint32_t eb_slot = 0;
    if (!reserve_contiguous_slots(c, parent, pm, total_slots, &ci, &eb_slot)) {
        c->funcs.ExecuteBundleWithTimestamps(parent->list(), bundle->list(), nullptr, 0);
        return;
    }
    ID3D12QueryHeap* heap = pm->chunks[ci].chunk->heap;
    if (full) c->funcs.WriteTimestamp(parent->list(), heap, eb_slot, TRUE);
    const uint32_t base_slot = eb_slot + spm;
    const HRESULT hr = c->funcs.ExecuteBundleWithTimestamps(parent->list(), bundle->list(), heap, base_slot);
    if (FAILED(hr)) {
        pm->chunks[ci].used = pm->chunks[ci].committed;
        c->report_list(parent->rt, hr);
        return;
    }
    pm->pending_bundle = true;
    pm->pending_chunk = ci;
    pm->pending_slot = eb_slot;
    pm->pending_bundle_markers = n_bundle;
}

bool lists_have_markers(DeviceContext* c, UINT count, const D3D12DDI_HCOMMANDLIST* lists) noexcept {
    if (!markers_runtime_ready(c) || !count || !lists) return false;
    for (UINT i = 0; i < count; ++i) {
        auto* l = record_of<CommandListRecord>(lists[i].pDrvPrivate, Tag::CommandList, c);
        if (l && l->markers && !l->markers->seq_numbers.empty()) return true;
    }
    return false;
}

HRESULT submit_with_markers_locked(EngineQueue* q, UINT count, const D3D12DDI_HCOMMANDLIST* ddi_lists,
                                   ID3D12CommandList* const* engine_lists) noexcept {
    DeviceContext* c = q->context;
    if (!markers_runtime_ready(c)) return submit_locked(q, count, engine_lists);

    uint64_t total_markers = 0;
    uint64_t total_stamps = 0;
    for (UINT i = 0; i < count; ++i) {
        auto* l = static_cast<CommandListRecord*>(ddi_lists[i].pDrvPrivate);
        if (!l->markers || l->markers->seq_numbers.empty()) continue;
        total_markers += l->markers->seq_numbers.size();
        for (const auto& ch : l->markers->chunks) total_stamps += ch.committed;
    }
    if (!total_markers || !total_stamps || total_stamps > (UINT32_MAX - 2u)) {
        return submit_locked(q, count, engine_lists);
    }

    const uint64_t needed_bytes = sizeof(HistoryBufferHeader) + (2u + total_stamps) * sizeof(uint64_t);
    QueueHistorySlot* slot = acquire_retired_slot(c, q);
    if (!slot) {
        log_refusal("markers: no retired history slot on queue %llu; submitting unannotated",
                    static_cast<unsigned long long>(q->id));
        return submit_locked(q, count, engine_lists);
    }
    HRESULT hr = ensure_slot_resources(c, q, *slot, needed_bytes);
    if (FAILED(hr)) {
        log_refusal("markers: history slot setup failed (hr %08lx); submitting unannotated",
                    static_cast<unsigned long>(hr));
        return submit_locked(q, count, engine_lists);
    }

    // Build batched marker metadata (splitting runs whenever the high 32 bits of api_seq change).
    slot->seq_low_storage.clear();
    slot->batched_markers.clear();
    try {
        slot->seq_low_storage.reserve(static_cast<size_t>(total_markers));
        for (UINT i = 0; i < count; ++i) {
            auto* l = static_cast<CommandListRecord*>(ddi_lists[i].pDrvPrivate);
            if (!l->markers || l->markers->seq_numbers.empty()) continue;
            const auto& seqs = l->markers->seq_numbers;
            size_t run_start = slot->seq_low_storage.size();
            uint32_t run_high = static_cast<uint32_t>(seqs[0] >> 32);
            for (size_t k = 0; k < seqs.size(); ++k) {
                const uint32_t high = static_cast<uint32_t>(seqs[k] >> 32);
                const uint32_t low = static_cast<uint32_t>(seqs[k] & 0xFFFFFFFFu);
                if (high != run_high) {
                    const size_t run_count = slot->seq_low_storage.size() - run_start;
                    BC250_VKD3D_BATCHED_MARKER entry{};
                    entry.RtCommandList = l->rt.handle;
                    entry.CompletedSeqLow = slot->seq_low_storage.data() + run_start;
                    entry.FirstApiSeqHigh = run_high;
                    entry.CompletedSeqLowSize = static_cast<UINT32>(run_count * sizeof(uint32_t));
                    slot->batched_markers.push_back(entry);
                    run_start = slot->seq_low_storage.size();
                    run_high = high;
                }
                slot->seq_low_storage.push_back(low);
            }
            const size_t run_count = slot->seq_low_storage.size() - run_start;
            BC250_VKD3D_BATCHED_MARKER entry{};
            entry.RtCommandList = l->rt.handle;
            entry.CompletedSeqLow = slot->seq_low_storage.data() + run_start;
            entry.FirstApiSeqHigh = run_high;
            entry.CompletedSeqLowSize = static_cast<UINT32>(run_count * sizeof(uint32_t));
            slot->batched_markers.push_back(entry);
        }
    } catch (...) {
        return submit_locked(q, count, engine_lists);
    }

    // Record prologue: sub_start (ToP) at sub_heap slot 0.
    hr = slot->prologue_alloc->Reset();
    if (SUCCEEDED(hr)) hr = slot->prologue_list->Reset(slot->prologue_alloc, nullptr);
    if (SUCCEEDED(hr)) hr = c->funcs.WriteTimestamp(slot->prologue_list, slot->sub_heap, 0, TRUE);
    if (SUCCEEDED(hr)) hr = slot->prologue_list->Close();
    if (FAILED(hr)) {
        log_refusal("markers: prologue record failed (hr %08lx); submitting unannotated",
                    static_cast<unsigned long>(hr));
        return submit_locked(q, count, engine_lists);
    }

    // Record epilogue: sub_end (EoP) at sub_heap slot 1, ResolveQueryData for [sub_start, sub_end] at offset 16,
    // followed by every marked list's committed chunks consecutively from offset 32.
    hr = slot->epilogue_alloc->Reset();
    if (SUCCEEDED(hr)) hr = slot->epilogue_list->Reset(slot->epilogue_alloc, nullptr);
    if (SUCCEEDED(hr)) hr = c->funcs.WriteTimestamp(slot->epilogue_list, slot->sub_heap, 1, FALSE);
    if (SUCCEEDED(hr)) {
        slot->epilogue_list->ResolveQueryData(slot->sub_heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, slot->buffer,
                                              sizeof(HistoryBufferHeader));
        uint64_t dst_offset = sizeof(HistoryBufferHeader) + 2u * sizeof(uint64_t);
        for (UINT i = 0; i < count; ++i) {
            auto* l = static_cast<CommandListRecord*>(ddi_lists[i].pDrvPrivate);
            if (!l->markers || l->markers->seq_numbers.empty()) continue;
            for (const auto& ch : l->markers->chunks) {
                if (!ch.committed) continue;
                slot->epilogue_list->ResolveQueryData(ch.chunk->heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, ch.committed,
                                                      slot->buffer, dst_offset);
                dst_offset += uint64_t{ch.committed} * sizeof(uint64_t);
                try {
                    slot->retained_chunks.push_back(ch.chunk);
                    chunk_add_ref(ch.chunk);
                } catch (...) {
                    release_slot_retained(c, *slot);
                    return submit_locked(q, count, engine_lists);
                }
            }
            l->markers->submitted.store(true, std::memory_order_release);
        }
        hr = slot->epilogue_list->Close();
    }
    if (FAILED(hr)) {
        release_slot_retained(c, *slot);
        log_refusal("markers: epilogue record failed (hr %08lx); submitting unannotated",
                    static_cast<unsigned long>(hr));
        return submit_locked(q, count, engine_lists);
    }

    InlineArray<void*, 66> submitted;
    if (!submitted.reserve(static_cast<size_t>(count) + 2u)) {
        release_slot_retained(c, *slot);
        return submit_locked(q, count, engine_lists);
    }
    submitted.data()[0] = slot->prologue_list;
    for (UINT i = 0; i < count; ++i) submitted.data()[i + 1u] = engine_lists[i];
    submitted.data()[count + 1u] = slot->epilogue_list;

    // Write DXGK_HISTORY_BUFFER_HEADER on CPU (RenderCbSequence stamped by shell right before kernel submit).
    auto* hdr = static_cast<HistoryBufferHeader*>(slot->cpu_ptr);
    hdr->render_cb_sequence = 0;
    hdr->num_timestamps = static_cast<uint32_t>(2u + total_stamps);
    hdr->private_data_size = 0;
    hdr->reserved = 0;

    BC250_VKD3D_SUBMIT_MARKERS submit_markers{};
    submit_markers.Size = sizeof(submit_markers);
    submit_markers.MarkerLogType = BC250_VKD3D_MARKER_LOG_TYPE_BATCHED;
    submit_markers.BatchedMarkerCount = static_cast<UINT32>(slot->batched_markers.size());
    submit_markers.Reserved = 0;
    submit_markers.BatchedMarkers = slot->batched_markers.data();
    submit_markers.HistoryMemory = slot->memory.memory;
    submit_markers.HistoryHeaderSeq = &hdr->render_cb_sequence;

    const uint64_t signalled = q->state.fetch_or(1) >> 1;
    hr = c->funcs.ExecuteCommandListsWithMarkers(q->queue, static_cast<UINT32>(count + 2u), submitted.data(),
                                                 &submit_markers);
    if (FAILED(hr)) {
        release_slot_retained(c, *slot);
        return hr;
    }

    uint64_t value = 0;
    hr = complete_submit_locked(q, signalled, &value);
    if (SUCCEEDED(hr)) {
        slot->fence_value = value;
    } else {
        slot->fence_value = UINT64_MAX - 1;
    }
    return hr;
}

void destroy_queue_history(EngineQueue* q, bool retired) noexcept {
    if (!q || !q->history) return;
    DeviceContext* c = q->context;
    QueueHistoryRing* ring = q->history;
    for (QueueHistorySlot& slot : ring->slots) destroy_slot(c, slot, retired);
    if (ring->wait_event) CloseHandle(ring->wait_event);
    delete ring;
    q->history = nullptr;
}

void destroy_device_marker_pool(DeviceContext* c) noexcept {
    if (!c || !c->marker_pool) return;
    for (MarkerQueryChunk* ch : c->marker_pool->timestamp_chunks) {
        if (ch->heap) ch->heap->Release();
        delete ch;
    }
    for (MarkerQueryChunk* ch : c->marker_pool->copy_chunks) {
        if (ch->heap) ch->heap->Release();
        delete ch;
    }
    delete c->marker_pool;
    c->marker_pool = nullptr;
}

HRESULT set_history_buffer_hooks(DeviceContext* context, AllocateHistoryMemoryHook alloc_hook,
                                 FreeHistoryMemoryHook free_hook, void* shell_ctx) noexcept {
    if (!context) {
        log_refusal("set_history_buffer_hooks: refused (no context)");
        return E_INVALIDARG;
    }
    if ((alloc_hook != nullptr) != (free_hook != nullptr)) {
        log_refusal("set_history_buffer_hooks: refused (incomplete hook pair)");
        return E_INVALIDARG;
    }
    if (alloc_hook && !context->marker_pool) {
        context->marker_pool = make_new<MarkerChunkPool>();
        if (!context->marker_pool) return E_OUTOFMEMORY;
    }
    context->history_alloc = alloc_hook;
    context->history_free = free_hook;
    context->history_ctx = alloc_hook ? shell_ctx : nullptr;
    log_line("history buffer hooks %s", alloc_hook ? "set" : "cleared");
    return S_OK;
}

} // namespace engine_ddi
