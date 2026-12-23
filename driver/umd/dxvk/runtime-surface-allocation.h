/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include "runtime-bridge.h"
#include "../../kmd/gdi_private.h"
#include "../../kmd/surface_resource_private.h"
#include "../../contract/bc250_shared_resource.h"
namespace bc250::umd {
struct RuntimeSurfaceAllocation {
    HANDLE runtime_resource=nullptr;
    D3DKMT_HANDLE allocation=0,kernel_resource=0;
};
struct RuntimeSurfaceRequest {
    BC250_WDDM_ALLOCATION_PRIVATE surface{};
    BC250_WDDM_NV12_PRIVATE nv12{}; // LB7A v2, filled from the retained Vulkan image before AllocateCb
    BC250_SURFACE_RESOURCE_PRIVATE texture{}; // Zero means legacy E26R v2.
    HANDLE runtime_resource=nullptr;
    UINT vidpn_source=0;
    // Displayable uses the same linear LB7A layout; only pPrimaryDesc sets
    // allocation Flags.Primary and a VidPnSourceId. scanout (M15.14): the v3
    // record carries SCANOUT, which only a primary without cpu_read may ask.
    bool primary=false,shared=false,cpu_read=false,displayable=false,scanout=false;
    // BD-210: device-owned Present shadow only, never an application or displayable surface.
    bool no_cpu_access=false;
    // BD-453: WDDM 1.3 cross-adapter row-major 2D texture (128-byte pitch, aperture-only, E26R CROSS_ADAPTER).
    bool cross_adapter=false;
};
HRESULT allocate_runtime_surface(RuntimeDevice &,const RuntimeSurfaceRequest &,RuntimeSurfaceAllocation &);
// BD-373: the one allocation of a shared resource in the ENGINE LAYOUT form, for the runtime resource: the BC2A blob
// that Bc250SharedResourceAllocInit writes for the record, and the S26R record as the resource's private data
// (driver/contract/bc250_shared_resource.h). *bytes is the allocation's size.
HRESULT allocate_engine_surface(RuntimeDevice &,HANDLE runtime_resource,const BC250_SHARED_RESOURCE &,
    RuntimeSurfaceAllocation &,UINT64 &bytes);
// The opener's check of a received BC2A blob: the contract's field check (Bc250SharedResourceAllocWhy), which admits
// what allocate_engine_surface and any other writer of this form write. *bytes is the allocation's size; *why names a
// refusal (BC250_SR_WHY_*).
HRESULT engine_surface_blob(const void *blob,UINT blobBytes,const BC250_SHARED_RESOURCE &,UINT64 &bytes,const char **why);
// Caller must retire engine/Present use and destroy image wrappers first.
// Deallocate2 flags zero retires all allocation VAs, including pending mappings.
HRESULT deallocate_runtime_surface(RuntimeDevice &,RuntimeSurfaceAllocation &);
struct SurfacePagingQueue {
    D3DKMT_HANDLE queue=0,sync=0;
    const volatile UINT64 *cpu=nullptr;
};
struct SurfaceGpuMapping {
    UINT64 address=0,bytes=0,fence=0;  // bytes: the mapped range, whole pages (runtime_surface_mapped_bytes)
    bool resident=false;
};
// The GPU VA range that map_runtime_surface maps for an allocation of this many bytes: whole 4 KiB pages. A shared
// record may give a size that is not whole pages (Bc250SharedSurfaceGeometry leaves the rounding to the consumer).
// The caller keeps bytes <= UINT64_MAX-4095.
inline UINT64 runtime_surface_mapped_bytes(UINT64 bytes) { return (bytes+4095)&~UINT64(4095); }
HRESULT create_surface_paging_queue(RuntimeDevice &,SurfacePagingQueue &);
// All mappings and pending paging work must be retired before queue destruction.
HRESULT destroy_surface_paging_queue(RuntimeDevice &,SurfacePagingQueue &);
HRESULT map_runtime_surface(RuntimeDevice &,const SurfacePagingQueue &,D3DKMT_HANDLE allocation,UINT64 bytes,SurfaceGpuMapping &);
// Paging completion only; import additionally requires mapping.resident=true.
HRESULT surface_paging_status(const SurfacePagingQueue &,const SurfaceGpuMapping &);
HRESULT wait_surface_paging(RuntimeDevice &,const SurfacePagingQueue &,const SurfaceGpuMapping &,DWORD timeoutMs=10000);
// A paging fence of this queue that is not a mapping's: S_OK done, S_FALSE pending, removal when the queue reads
// the lost value. The wait is bounded like wait_surface_paging (BD-283: the fence of ReclaimAllocations2Cb).
HRESULT paging_fence_status(const SurfacePagingQueue &,UINT64 fence);
HRESULT wait_paging_fence(RuntimeDevice &,const SurfacePagingQueue &,UINT64 fence,DWORD timeoutMs=10000);
// Only after engine/Present use and paging have retired. E_PENDING preserves VA.
HRESULT unmap_runtime_surface(RuntimeDevice &,const SurfacePagingQueue &,SurfaceGpuMapping &);}
