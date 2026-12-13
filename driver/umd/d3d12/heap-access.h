// SPDX-License-Identifier: MIT
#pragma once
// The memory of a runtime-backed heap, from the two words of its description that say where it lives and how the CPU
// sees it: the memory pool and the CPU page property (BD-405, BD-502).
//
// DirectX-Specs D3D12GPUUploadHeaps.md: a GPU upload / BAR1 heap is CUSTOM, MEMORY_POOL_L1, WRITE_COMBINE on a
// non-UMA adapter. L1 with WRITE_BACK is not supported by D3D12 ("Currently we don't plan to support WRITE_BACK with
// L1"); this driver refuses it under its own name so a runtime that admits it does not get a silent answer.
//
// Local memory is the kernel driver's VRAM segment, mapped write-combined when CPU-visible (VidMm maps CpuVisible
// allocations write-combined unless Cached, and the KMD sets Cached only for cached GTT blobs).
#include <d3d12umddi.h>
#include <vulkan/vulkan_core.h>
#include "allocation-request.h"

namespace native12 {
struct HeapAccess {
    AllocationAccess access;
    VkMemoryPropertyFlags want;   // the property flags the Vulkan memory type of the import must have
    // The property flags that type must not have if the adapter offers a type without them. The import takes the
    // first admitted type that has `want` and none of `avoid`, and only if there is none, the first that has `want`
    // (heap-import.cpp). Thus the order in which the ICD reports its types does not decide the memory of a heap.
    VkMemoryPropertyFlags avoid;
    const char* refusal;          // non-null: the heap is refused under this name, and the other fields mean nothing
};

constexpr bool gpu_upload_heap(D3D12DDI_MEMORY_POOL pool, D3D12DDI_CPU_PAGE_PROPERTY page) noexcept {
    return pool == D3D12DDI_MEMORY_POOL_L1 && page != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
}

constexpr HeapAccess heap_access(D3D12DDI_MEMORY_POOL pool, D3D12DDI_CPU_PAGE_PROPERTY page,
                                 bool coherent_systemwide) noexcept {
    // Pool L0 is system memory on a non-UMA adapter, and its CPU heaps are GTT blobs (allocation-request.h).
    // Avoid a device-local Vulkan type where the adapter offers a non-local one.
    constexpr VkMemoryPropertyFlags avoid_local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    // A write-combined heap is not cached memory. Its GTT blob carries AMDGPU_GEM_CREATE_CPU_GTT_USWC, and VidMm
    // maps a CPU-visible local allocation write-combined. Avoid a HOST_CACHED Vulkan type where a non-cached one exists.
    constexpr VkMemoryPropertyFlags avoid_cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    HeapAccess a{AllocationAccess::GpuOnly, 0, 0, nullptr};
    switch (page) {
    case D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE:
        a = {AllocationAccess::GpuOnly, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, nullptr};
        break;
    case D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE:
        a = pool == D3D12DDI_MEMORY_POOL_L1
                ? HeapAccess{AllocationAccess::CpuWriteCombinedLocal,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                 VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                             avoid_cached, nullptr}
                : HeapAccess{AllocationAccess::CpuWriteCombined,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                             avoid_local | avoid_cached, nullptr};
        break;
    case D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK:
        a = {AllocationAccess::CpuCached, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
             avoid_local, nullptr};
        break;
    default:
        return {AllocationAccess::GpuOnly, 0, 0, "cpu page property"};
    }
    // L1 with WRITE_BACK is refused under its own name, with or without the coherency flag.
    if (pool == D3D12DDI_MEMORY_POOL_L1 && page == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK)
        return {AllocationAccess::GpuOnly, 0, 0, "L1 write-back"};
    if (coherent_systemwide) {
        // Pool L0 supplies coherent GTT aperture mappings for CPU-visible heaps and cross-adapter GPU-only heaps
        // (BD-453). Pool L1 supplies coherent write-combined BAR1 mappings for GPU upload heaps (BD-405, BD-502).
        // Pool L1 without a CPU view and unknown pools are refused.
        const bool admitted = (pool == D3D12DDI_MEMORY_POOL_L0) ||
                              (pool == D3D12DDI_MEMORY_POOL_L1 && a.access != AllocationAccess::GpuOnly);
        if (!admitted) return {AllocationAccess::GpuOnly, 0, 0, "systemwide coherency"};
        if (a.access != AllocationAccess::GpuOnly) a.want |= VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    }
    return a;
}
} // namespace native12
