/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// engine-ddi: WDDM2 batched markers and per-queue history buffer ring (BD-506).
#pragma once
#include "internal.h"

namespace engine_ddi {

inline constexpr uint32_t kMarkerEnableBit = static_cast<uint32_t>(D3D12DDI_COMMAND_LIST_FLAG_ENABLE_MARKERS);
inline constexpr uint32_t kMarkerFullPipelineBit =
    static_cast<uint32_t>(D3D12DDI_COMMAND_LIST_FLAG_0010_ENABLE_FULLPIPELINE_MARKERS);
inline constexpr uint32_t kMarkerAnyBit = kMarkerEnableBit | kMarkerFullPipelineBit;

// Command list marker lifecycle (commands.cpp): inline fast guards skip cross-TU calls on unmarked lists.
void markers_on_create_slow(CommandListRecord* list, uint32_t command_list_flags) noexcept;
inline void markers_on_create(CommandListRecord* list, uint32_t command_list_flags) noexcept {
    if (!list) return;
    if (!(command_list_flags & kMarkerAnyBit)) {
        list->marker_flags = 0u;
        return;
    }
    markers_on_create_slow(list, command_list_flags);
}

void markers_on_reset_slow(CommandListRecord* list, uint32_t command_list_flags) noexcept;
inline void markers_on_reset(CommandListRecord* list, uint32_t command_list_flags) noexcept {
    if (!list) return;
    if (!list->markers && !(command_list_flags & kMarkerAnyBit)) {
        list->marker_flags = 0u;
        return;
    }
    markers_on_reset_slow(list, command_list_flags);
}

void markers_on_close_slow(CommandListRecord* list) noexcept;
inline void markers_on_close(CommandListRecord* list) noexcept {
    if (list && list->markers) markers_on_close_slow(list);
}

void markers_destroy_slow(CommandListRecord* list) noexcept;
inline void markers_destroy(CommandListRecord* list) noexcept {
    if (!list) return;
    list->marker_flags = 0u;
    if (list->markers) markers_destroy_slow(list);
}

// Per-GPU-op ToP latch: zero overhead when marker_flags == 0 (single branch on hot cache line).
void markers_before_gpu_op_slow(CommandListRecord* list) noexcept;
inline void markers_before_gpu_op(CommandListRecord* list) noexcept {
    if (list->marker_flags) markers_before_gpu_op_slow(list);
}

// pfnSetMarker and pfnExecuteBundle marker handling (commands.cpp).
void markers_set_marker(CommandListRecord* list, UINT64 api_seq) noexcept;
void markers_execute_bundle(CommandListRecord* parent, CommandListRecord* bundle) noexcept;

// Queue submission and teardown (queue.cpp).
bool lists_have_markers(DeviceContext* context, UINT count, const D3D12DDI_HCOMMANDLIST* lists) noexcept;
HRESULT submit_with_markers_locked(EngineQueue* queue, UINT count, const D3D12DDI_HCOMMANDLIST* ddi_lists,
                                   ID3D12CommandList* const* engine_lists) noexcept;
void destroy_queue_history(EngineQueue* queue, bool retired) noexcept;

// Device teardown: frees pooled marker query heaps (context.cpp).
void destroy_device_marker_pool(DeviceContext* context) noexcept;

} // namespace engine_ddi
