/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// engine-ddi: D3D12 DDI 0092 slots translated onto the vkd3d-proton engine (amdgpu_wddm_vkd3d.dll).
//
// Boundary r3 (2026-09-28): r2 plus the adapter caps path (query_adapter_caps, build_caps answering GetCaps) on
// engine ABI 1.2 QueryAdapterCaps, after the lab run M768 showed the runtime's first two GetCaps calls. Added within
// r3, additively: set_memory_architecture_policy, the shell's policy for GetCaps 1002. The engine
// side owns this directory; INTEGRATION.md lists what the shell calls and when.
// Boundary r4 (2026-09-29): the linear primary. MemoryRequest grows by the surface fields and
// kMemoryLinearSurface, and memory_type_bits is filled for such a request; engine ABI 1.3. Added within r4,
// additively: set_retire_policy, the retire hand-off of submissions to resource DDIs (off unless set),
// set_release_policy, the two-phase retirement of heap memory, and set_replay_policy, deferred command-list replay
// on worker threads (both also off unless set).
// Boundary r5 (2026-10-05): shared resources (BD-075). MemoryRequestFlags grows by kMemoryShareable, allocate_memory
// may answer the shell-internal kShareRequired for a request that carried it, and ShellHooks grows by the optional
// adopt_memory, which takes an allocation the runtime opened instead of allocating one. The engine ABI does not
// change: a shared surface is the same linear image the linear primary already is (1.3 V13). Added within r5,
// additively: set_pso_policy, asynchronous pipeline-state compilation on a worker pool (off unless set), and
// set_device_identity, the device UUID that the open of an ENGINE LAYOUT shared resource compares (BD-373).
// The ENGINE LAYOUT open of a buffer adopts with kMemoryDedicated|kMemoryShareable alone, the open of a texture
// with kMemoryLinearSurface as well (AdoptRequest). The texture open needs engine ABI 1.11 (V15).
// The shell (namespace native12) owns everything else:
//   - the adapter, device state and FillDDITable composition;
//   - queues and their WDDM contexts, fences and queue Signal/Wait;
//   - allocation and residency callbacks, the DXGI table, present and registration.
// engine-ddi never reads native12::Device. The shell hands over what it needs through ShellHooks and finds the
// DeviceContext of a D3D12DDI_HDEVICE through the ResolveDevice hook.
//
// Engine ABI: bc250_vkd3d_engine.h r5-draft (ABI 1.3), included by path from the vkd3d-proton fork checkout
// pinned in engine-abi.json. engine-ddi uses:
//   - 1.1: CreateDevice in the INLINE queue mode and CreateCommandQueue (queue.cpp);
//   - 1.2 V10 CreateHeapFromMemory, MapHeap and UnmapHeap: RuntimeBacked heaps over the shell's VkDeviceMemory,
//     and MapHeap/UnmapHeap in both memory modes (resources.cpp);
//   - 1.2 V11 QueryAdapterCaps: the adapter caps of GetCaps (caps.cpp);
//   - 1.2 r4 V12 InstanceMode: the create info of CreateDevice and QueryAdapterCaps says PRIVATE, so that every
//     engine device has a VkInstance of its own (INTEGRATION.md, "Adapter: GetCaps");
//   - 1.3 V13 QueryLinearImage and CreateLinearPlacedResource: the linear primary (resources.cpp).
// So the engine must be asked for 1.3; create_device_context refuses a function table without these entries.
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <d3d12umddi.h>
#include <vulkan/vulkan_core.h>
#include "bc250_vkd3d_engine.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#if defined(D3D12DDI_BUILD_VERSION_0119)
#include "ddi-modern-core.h"
#include "ddi-modern-list.h"
#endif

// Raytracing tier 1.2 (opacity micromaps) and shader model 6.9: the values and layouts that the 26100 headers lack.
#include "raytracing-tier12.h"
// Agility SDK 1.621 and shader model 6.10: the DDI constants and POD capability structs, each with its source.
#include "../sm610-agility621.h"

// BD-133: the shell's synchronization records of a Present copy (present-copy-sync.h), named here by reference only.
namespace native12 {
class PresentCopyListMark;
struct PresentCopySlot;
struct PresentCopyPick;
}
namespace bc250::umd {
class RuntimeDomain;
}

namespace engine_ddi {

#if defined(D3D12DDI_BUILD_VERSION_0119)
void fill_modern_graphics(native12::ModernCoreEntries*) noexcept;
void fill_modern_pipelines(native12::ModernCoreEntries*) noexcept;
void fill_modern_descriptors(native12::ModernCoreEntries*) noexcept;
void fill_modern_roots(native12::ModernCoreEntries*) noexcept;
void fill_modern_state_object_entries(native12::ModernCoreEntries*, native12::ModernListEntries*) noexcept;
native12::ModernListEntries modern_list_entries() noexcept;
inline native12::ModernCoreEntries modern_core_entries() noexcept {
    native12::ModernCoreEntries entries{};
    fill_modern_graphics(&entries); fill_modern_pipelines(&entries);
    fill_modern_descriptors(&entries); fill_modern_roots(&entries);
    fill_modern_state_object_entries(&entries, nullptr);
    return entries;
}
#endif

inline constexpr uint32_t kBoundaryRevision = 5;
inline constexpr uint32_t kEngineAbi117 = (BC250_VKD3D_ENGINE_ABI_MAJOR << 16) | 17u;

// Engine ABI 1.17 Linear Algebra conversion entry points appended strictly after QueryQueueSubmissionState.
using PfnEngineGetLinearAlgebraMatrixConversionDestinationInfo =
    void (APIENTRY*)(void* device, void* desc);
using PfnEngineConvertLinearAlgebraMatrix =
    HRESULT (APIENTRY*)(void* commandList, const void* descs, UINT32 descCount);

struct LinearAlgebraEngineFuncs {
    PfnEngineGetLinearAlgebraMatrixConversionDestinationInfo get_dest_info = nullptr;
    PfnEngineConvertLinearAlgebraMatrix convert_matrix = nullptr;
    bool valid() const noexcept { return get_dest_info != nullptr && convert_matrix != nullptr; }
};

#if defined(BC250_VKD3D_ENGINE_FUNCS_SIZE_1_17)
using EngineFuncs117 = BC250_VKD3D_ENGINE_FUNCS;
inline constexpr size_t kEngineFuncsSize116 = BC250_VKD3D_ENGINE_FUNCS_SIZE_1_16;
inline constexpr size_t kEngineFuncsSize117 = BC250_VKD3D_ENGINE_FUNCS_SIZE_1_17;
static_assert(kEngineFuncsSize117 == kEngineFuncsSize116 + 2 * sizeof(void*),
              "ABI 1.17 adds exactly two pointer slots after ABI 1.16");
inline BC250_VKD3D_ENGINE_FUNCS* engine_funcs_ptr(EngineFuncs117* f) noexcept { return f; }
inline const BC250_VKD3D_ENGINE_FUNCS* engine_funcs_ptr(const EngineFuncs117* f) noexcept { return f; }
inline LinearAlgebraEngineFuncs linear_algebra_engine_funcs(const BC250_VKD3D_ENGINE_FUNCS* funcs) noexcept {
    LinearAlgebraEngineFuncs out{};
    if (!funcs || funcs->AbiVersion < kEngineAbi117 || funcs->Size < kEngineFuncsSize117) return out;
    out.get_dest_info = funcs->GetLinearAlgebraMatrixConversionDestinationInfo;
    out.convert_matrix = funcs->ConvertLinearAlgebraMatrix;
    return out;
}
#else
struct EngineFuncs117 {
    BC250_VKD3D_ENGINE_FUNCS base;
    PfnEngineGetLinearAlgebraMatrixConversionDestinationInfo GetLinearAlgebraMatrixConversionDestinationInfo;
    PfnEngineConvertLinearAlgebraMatrix ConvertLinearAlgebraMatrix;
};
inline constexpr size_t kEngineFuncsSize116 = sizeof(BC250_VKD3D_ENGINE_FUNCS);
inline constexpr size_t kEngineFuncsSize117 = sizeof(EngineFuncs117);
static_assert(offsetof(EngineFuncs117, base) == 0u, "ABI 1.17 table begins with ABI 1.16 prefix");
static_assert(offsetof(EngineFuncs117, GetLinearAlgebraMatrixConversionDestinationInfo) ==
                  sizeof(BC250_VKD3D_ENGINE_FUNCS),
              "ABI 1.17 appends GetLinearAlgebraMatrixConversionDestinationInfo right after ABI 1.16");
static_assert(offsetof(EngineFuncs117, ConvertLinearAlgebraMatrix) ==
                  sizeof(BC250_VKD3D_ENGINE_FUNCS) + sizeof(void*),
              "ABI 1.17 appends ConvertLinearAlgebraMatrix right after GetLinearAlgebraMatrixConversionDestinationInfo");
static_assert(sizeof(EngineFuncs117) == sizeof(BC250_VKD3D_ENGINE_FUNCS) + 2 * sizeof(void*),
              "ABI 1.17 adds exactly two pointer slots");
inline BC250_VKD3D_ENGINE_FUNCS* engine_funcs_ptr(EngineFuncs117* f) noexcept { return f ? &f->base : nullptr; }
inline const BC250_VKD3D_ENGINE_FUNCS* engine_funcs_ptr(const EngineFuncs117* f) noexcept {
    return f ? &f->base : nullptr;
}
inline LinearAlgebraEngineFuncs linear_algebra_engine_funcs(const BC250_VKD3D_ENGINE_FUNCS* funcs) noexcept {
    LinearAlgebraEngineFuncs out{};
    if (!funcs || funcs->AbiVersion < kEngineAbi117 || funcs->Size < kEngineFuncsSize117) return out;
    const auto* raw = reinterpret_cast<const uint8_t*>(funcs);
    std::memcpy(&out.get_dest_info, raw + sizeof(BC250_VKD3D_ENGINE_FUNCS), sizeof(out.get_dest_info));
    std::memcpy(&out.convert_matrix, raw + sizeof(BC250_VKD3D_ENGINE_FUNCS) + sizeof(void*), sizeof(out.convert_matrix));
    return out;
}
#endif

// Minimum BC250_VKD3D_ENGINE_FUNCS::Size required for an engine ABI 1.x version.
inline size_t min_engine_funcs_size(uint32_t abi_version) noexcept {
    if (abi_version >= kEngineAbi117) return kEngineFuncsSize117;
    if (abi_version >= ((BC250_VKD3D_ENGINE_ABI_MAJOR << 16) | 16u)) return kEngineFuncsSize116;
    if (abi_version >= ((BC250_VKD3D_ENGINE_ABI_MAJOR << 16) | 15u)) return BC250_VKD3D_ENGINE_FUNCS_SIZE_1_15;
    if (abi_version >= ((BC250_VKD3D_ENGINE_ABI_MAJOR << 16) | 14u)) return BC250_VKD3D_ENGINE_FUNCS_SIZE_1_14;
    return BC250_VKD3D_ENGINE_FUNCS_SIZE_1_13;
}

// Validates major version, minimum minor, structure size, and mandatory ABI 1.16/1.17 hooks (fail closed).
inline bool engine_funcs_abi_valid(const BC250_VKD3D_ENGINE_FUNCS* funcs, uint32_t min_abi) noexcept {
    if (!funcs) return false;
    if ((funcs->AbiVersion >> 16) != BC250_VKD3D_ENGINE_ABI_MAJOR) return false;
    if (funcs->AbiVersion < min_abi) return false;
    if (funcs->Size < min_engine_funcs_size(funcs->AbiVersion)) return false;
    if (funcs->AbiVersion >= ((BC250_VKD3D_ENGINE_ABI_MAJOR << 16) | 16u) &&
        (!funcs->GetQueueSubmissionTimeline || !funcs->QueryQueueSubmissionState))
        return false;
    if (funcs->AbiVersion >= kEngineAbi117 && !linear_algebra_engine_funcs(funcs).valid())
        return false;
    return true;
}

// ---- Memory policy -----------------------------------------------------------------------------------------
// RuntimeBacked is the only mode of the native driver. The memory of every heap, and of every committed
// resource, comes from ShellHooks::allocate_memory: a runtime allocation (pfnAllocateCb_0022) that hosted RADV
// has imported into the engine's VkDevice. If allocation fails, the create fails. There is no fallback to engine
// allocations.
// EnginePrivateTest lets the engine allocate heaps through its own Vulkan device. It exists for the offline
// harness only: create_device_context refuses it unless the translation unit that defines the implementation is
// built with AMDGPU_WDDM_ENGINE_DDI_HARNESS, and the shell's DLL build never defines that macro.
//
// Two memory domains, never mixed:
//   1. Heap memory: one ImportedMemory record per heap (a committed resource has a dedicated heap). It is owned
//      by the shell from the moment allocate_memory succeeds, and engine-ddi hands it back through free_memory.
//   2. Internal memory: what the engine's VkDevice allocates for itself, with no heap or resource behind it
//      (descriptor heap backing, upload rings, scratch, query pools, the fences engine-ddi creates). Its lifetime
//      and residency belong to the device and go through the device's callbacks on the hosted RADV side. No
//      standalone KMT allocation escapes it, and it never becomes an ImportedMemory record. engine-ddi never
//      allocates internal memory itself; it only states this rule.
//
// Heaps, placed and committed resources (pfnCreateHeapAndResource, PFND3D12DDI_CREATEHEAPANDRESOURCE_0088,
// d3d12umddi.h:10894-10897; its fourth argument is the D3D12DDI_HRTRESOURCE the driver uses when it calls back
// into the runtime):
//   - Heap only (heap description, no resource description): one allocate_memory call for the heap.
//   - Committed (both descriptions): a dedicated allocation, a heap made from that memory and a resource placed
//     at offset 0. Exactly one allocate_memory call.
//   - Placed (resource description only, ReuseBufferGPUVA.BaseAddress.UMD.hResource names a resource of the
//     same device): the resource lives in that resource's heap at the base resource's offset plus
//     ReuseBufferGPUVA.BaseAddress.UMD.Offset. It holds a reference on the heap's memory and never calls
//     allocate_memory. Which of these shapes the runtime uses for which API call is unlogged (INFERENCE).
//   - Placement rules, all E_INVALIDARG on violation, checked before the engine is called:
//       * D3D12: the offset is a multiple of the resource's placement alignment from the engine's
//         GetResourceAllocationInfo, and offset + size fits in the heap; the heap's allowed resource categories
//         (D3D12DDI_HEAP_FLAG_BUFFERS, _NON_RT_DS_TEXTURES, _RT_DS_TEXTURES) include the resource's.
//       * Vulkan (RuntimeBacked): byte_size covers the request, and gpu_va is non-zero and a multiple of
//         MemoryRequest::alignment. A mismatch hands the memory straight back through free_memory and fails the
//         create. The memory type is checked by the engine's CreateHeapFromMemory (V10), which refuses a type it
//         would not pick for the heap; the memory is then handed back the same way and the create fails with the
//         engine's E_INVALIDARG.
//   - Aliasing follows D3D12: overlapping placed resources are allowed, only one is active at a time, and
//     activation is the application's aliasing barrier, discard or clear. engine-ddi passes aliasing barriers to
//     the engine unchanged and tracks nothing itself.
//   - RuntimeBacked heaps are engine heaps made by CreateHeapFromMemory over the ImportedMemory, for all three
//     shapes. Whether hosted RADV's import of a runtime allocation is the same storage at the same GPU virtual
//     address as the runtime's view is a lab question (not yet measured); the development PC harness allocates the
//     VkDeviceMemory itself.
//   - Reserved (tiled; resource description only, with neither a heap nor a base resource in ReuseBufferGPUVA): the
//     engine's CreateReservedResource1 (a LEGACY_* initial layout) or CreateReservedResource2. No allocate_memory
//     call and no heap reference: the resource has no memory until update_tile_mappings binds tiles of heaps into
//     it, and those heaps keep their own release sequence. That this is the runtime's shape for
//     CreateReservedResource is an INFERENCE from the DDI (no runtime call logged). The engine creates one only at
//     tiled resources tier 1 or above.
//
// Release sequence of heap memory, run once when the last user of a heap is destroyed (the heap record and
// every resource placed in it):
//   1. Retirement. A final COM Release does not prove that the GPU has finished. engine-ddi keeps ownership in a
//      deferred-release record until every engine queue of the device has completed all work submitted before
//      the destroy. It learns that from its own fence on each engine queue, signalled after every
//      execute_command_lists. A queue destroyed before retirement is observed resolves its part only if the
//      queue's fence reached the recorded value by the queue's final Release; otherwise the record stays
//      pending for the device's lifetime and counts as live in destroy_device_context.
//   2. The engine's final Release of its heap (V10 step 2; the resources placed in it were released at their own
//      destroy, except a committed resource that an initialization batch still named at its destroy, released
//      here just before the heap: INTEGRATION.md, "Committed render targets"). The engine never frees borrowed
//      memory and makes no Vulkan call on it after this Release.
//   3. free_memory: the shell releases its Vulkan import. engine-ddi calls it exactly once per ImportedMemory and
//      never retries, whatever it returns. A failure goes to report_device_error, and the shell keeps its record
//      (with the allocation handle and cookie).
//   4. The runtime deallocation, by the shell, on the same thread, within free_memory or after it.
//   Steps 2 and 3 run only on the thread of a DDI call into the device that owns the memory, while that runtime
//   device exists: the DDI call that makes the last destroy if the work has already retired, otherwise the first
//   later DDI call that observes retirement or reaps a watermark-deferred replay release (execute_command_lists,
//   update_tile_mappings, copy_tile_mappings, pfnCreateHeapAndResource, pfnDestroyHeapAndResource, present_frame,
//   command-list drains, object destroys, destroy_engine_queue, destroy_device_context). Never from
//   an engine thread or an engine callback: the engine has no threads in INLINE mode, and the only threads
//   engine-ddi creates, the workers of set_replay_policy, make engine command-list calls and nothing else.
//   With a retire policy (set_retire_policy) the three submission calls observe retirement only past its bounds,
//   and the resource DDIs and the queue and device calls take the rest; which thread runs steps 2 and 3 changes,
//   not what proves retirement, and not the order of the steps.
//   A tile mapping is queue work like a submission: its call signals the queue's retirement fence after the bind, so
//   heap memory destroyed after the mapping waits for it.
//   The memory of a linear primary (kMemoryLinearSurface) is the exception to "the first later DDI call": the
//   shell may release it to the runtime only inside the pfnDestroyHeapAndResource that ends it. That destroy
//   therefore waits for retirement, at most 2000 ms and without engine-ddi's lock held. When the bound passes,
//   ERROR_TIMEOUT (as an HRESULT) goes to report_device_error and the release is recorded like any other: its
//   free_memory then comes from a later DDI call, where the shell frees its import and keeps the allocation.
enum class MemoryMode : uint32_t { RuntimeBacked = 1, EnginePrivateTest = 2 };

enum MemoryRequestFlags : uint32_t {
    kMemoryDedicated = 0x1,                     // committed resource: the memory backs exactly this resource
    kMemoryPrimary = 0x2,                       // D3D12DDI_HEAP_FLAG_PRIMARY was set
    // The memory backs one linear image at offset 0 (engine ABI 1.3 V13), which a consumer outside the engine
    // reads by row pitch: the surface fields are filled, memory_type_bits is the image's and alignment is the
    // image's alone. Set only together with kMemoryDedicated and kMemoryPrimary. A primary without it is a
    // description engine-ddi cannot make linear; the shell decides what becomes of it.
    kMemoryLinearSurface = 0x4,
    // BD-075, BD-217: permission to select the shared-capable linear representation
    // for this dedicated resource, through kShareRequired and a measured layout.
    // The D3D12 DDI has no sharing field and no sharing flag anywhere (d3d12umddi.h: D3D12DDIARG_CREATEHEAP_0001,
    // ..._CREATERESOURCE_0088, D3D12DDICB_ALLOCATE_0022, D3D12DDI_ALLOCATION_INFO_0022), and the heap flags a
    // shared committed texture arrives with are an ordinary committed texture's (0x26, all three categories), so
    // no description tells the two apart. The runtime may accept an ordinary BC2A
    // allocation even for a shared texture. The shell therefore requests LB7A
    // before allocation for this envelope; ordinary textures inside it use the
    // same representation. The retry adds kMemoryLinearSurface and its layout.
    // Set only together with kMemoryDedicated, and never with kMemoryPrimary: a primary is not shared by handle.
    kMemoryShareable = 0x8,
    // BD-435: dedicated linear texture of the ENGINE LAYOUT form (S26R + BC2A, bc250_shared_resource.h).
    // Selected for a simultaneous-access 2D texture outside the LB7A shared surface envelope when the engine has a
    // linear image for it (ABI 1.11 V15) and the device identity is known. Set only together with kMemoryDedicated,
    // never with kMemoryPrimary, kMemoryLinearSurface or kMemoryShareable: engine_layout_record holds the validated
    // 240-byte S26R record for the call's duration, memory_type_bits and alignment are the linear image's, and
    // byte_size is page-rounded to at least MemorySize.
    kMemoryEngineLayout = 0x10,
    // BD-454, BD-453, BD-576: CPU-visible adopted memory (OpenExistingHeapFrom*, CPU-visible cross-adapter heap,
    // or dedicated CPU-visible cross-adapter 2D row-major texture).
    kMemoryCpuVisible = 0x20,
    // BD-453: committed cross-adapter resource backed by an aperture allocation (LB7A+E26R or shared GTT BC2A).
    kMemoryCrossAdapter = 0x40,
};

// The shell's answer to an allocate_memory that carried kMemoryShareable:
// nothing was allocated, and the shell requests the shared-capable representation.
// The engine obtains the linear image layout and retries with it. This is not a
// classification of an HRESULT returned by the runtime. It stays internal to the
// driver and never reaches the runtime; admitted_create_failure
// clamps it like any other refusal, so a path that forgets to handle it reports E_OUTOFMEMORY and not a code
// that would cost the application its device. The customer bit is set, so it can never collide with an HRESULT
// of the platform's.
inline constexpr HRESULT kShareRequired = static_cast<HRESULT>(0xA0BC2075);

struct MemoryRequest {
    uint32_t size;                              // sizeof(MemoryRequest)
    uint32_t flags;                             // MemoryRequestFlags
    // The runtime owner as the DDI supplied it: the fourth argument of pfnCreateHeapAndResource, the heap's
    // handle for a heap-only call and the pair's for a committed call. engine-ddi passes it on unchanged and
    // never invents one.
    D3D12DDI_HRTRESOURCE rt_owner;
    const D3D12DDIARG_CREATEHEAP_0001* heap;            // never null; valid only during the call
    const D3D12DDIARG_CREATERESOURCE_0088* resource;    // committed: the resource; heap only: null
    uint64_t byte_size;                         // from the engine's allocation info for the resource or heap
    uint64_t alignment;
    // Vulkan memory types the engine accepts for this heap, 0 for "not narrowed": CreateHeapFromMemory checks
    // the type then (INTEGRATION.md says how the shell picks it). With kMemoryLinearSurface it is the
    // memoryTypeBits of the image, and the shell picks one of them.
    uint32_t memory_type_bits;
    uint32_t reserved;                          // 0
    // kMemoryLinearSurface only, otherwise 0. The image's width, height and format are the resource's;
    // byte_size is at least surface_row_pitch * (height rounded up to 4) and at least the image's memory size,
    // rounded up to 4 KiB.
    uint32_t surface_row_pitch;                 // bytes, VkSubresourceLayout::rowPitch; a multiple of 16
    uint32_t reserved2;                         // 0
    uint64_t surface_layout_size;               // VkSubresourceLayout::size
    // kMemoryEngineLayout only, otherwise null and 0. Points to a validated BC250_SHARED_RESOURCE ("S26R", 240 bytes)
    // record for the call's duration.
    const void* engine_layout_record;
    uint32_t engine_layout_bytes;
    uint32_t reserved3;                         // 0
};

// BD-075, the open half: an allocation the runtime opened for us (D3D12DDIARG_OPENHEAP_0003), which the shell
// must map, make resident and import into the engine's VkDevice without allocating anything. The record it
// builds is borrowed: the shell never deallocates it on rollback or teardown, and pfnDestroyHeapAndResource
// releases it synchronously via pfnDeallocateCb(rt_owner). Three groups / five AdoptRequest::flags masks
// (BD-373, BD-454, BD-503, BD-576):
//   - a linear surface (the LINEAR SURFACE form) or a LINEAR texture of the ENGINE LAYOUT form (engine ABI 1.11):
//     flags kMemoryDedicated|kMemoryShareable|kMemoryLinearSurface; memory_type_bits and alignment are the engine
//     image's; non-placeable (never admitted as sparse tile backing).
//   - a dedicated buffer (the ENGINE LAYOUT buffer form) or dedicated cross-adapter 2D row-major texture:
//     flags kMemoryDedicated|kMemoryShareable (with kMemoryCpuVisible when CPU-visible); memory_type_bits is 0,
//     byte_size is the whole kernel allocation, alignment is 64 KiB; non-placeable (never admitted as sparse backing).
//   - a placeable shared heap, ExistingHeap, or cross-adapter heap: flags kMemoryShareable (with kMemoryCpuVisible
//     when CPU-visible) without kMemoryDedicated; memory_type_bits is 0; admits placed resources and sparse tile
//     backing (UpdateTileMappings / BC250_HOST_UpdateGpuVirtualAddress).
struct AdoptRequest {
    uint32_t size;                              // sizeof(AdoptRequest)
    uint32_t flags;                             // MemoryRequestFlags
    // The runtime owner as the open DDI supplied it: the fourth argument of pfnOpenHeapAndResource. The shell
    // records it on the adopted allocation so pfnDestroyHeapAndResource can call pfnDeallocateCb with it
    // (d3cc07b7, ResourceHeaps.md "DestroyHeap"), while failed-open rollbacks and device teardown forget the
    // handle without calling pfnDeallocateCb.
    D3D12DDI_HRTRESOURCE rt_owner;
    D3DKMT_HANDLE allocation;                   // pOpenAllocationInfo[0].hAllocation; never ours to destroy
    uint32_t memory_type_bits;                  // the image's memoryTypeBits, or 0 for a buffer (above)
    uint64_t byte_size;                         // the backing the image needs, page rounded; a buffer: the allocation
    uint64_t alignment;                         // the image's memory alignment; a buffer: the heap's address alignment
};

// One runtime allocation that the shell has made and imported. The shell owns it (see the release sequence).
// The VkDeviceMemory is what engine ABI 1.2 V10 takes: a whole allocation on the engine's VkDevice, allocated with
// VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT (always, whatever the heap allows), not a dedicated allocation
// (no VkMemoryDedicatedAllocateInfo, even for a committed resource), and not mapped by the shell while engine-ddi
// holds it (the engine maps a CPU-visible heap's memory itself, once).
struct ImportedMemory {
    uint32_t size;                              // sizeof(ImportedMemory)
    uint32_t memory_type_index;                 // index on the engine's physical device
    VkDeviceMemory memory;                      // valid on the engine's VkDevice until free_memory
    uint64_t byte_size;                         // its VkMemoryAllocateInfo::allocationSize
    D3DKMT_HANDLE allocation;                   // the kernel allocation from pfnAllocateCb_0022
    uint32_t reserved;                          // 0
    // The GPU virtual address of a completed, validated mapping: filled only after MapGpuVirtualAddress has
    // completed. The address AllocateCb reports may be 0 until then. Residency is not required, and the shell must
    // not make the allocation resident here: a driver with the MakeResident and Evict DDIs creates no allocation
    // resident (DirectX-Specs d3d/ResourceHeaps.md, "must no longer create allocations ... as resident during
    // creation"); the runtime makes it resident through pfnMakeResident, which the shell resolves with
    // object_allocation. 0 means "no VA": every use that needs a VA fails with E_INVALIDARG. Every heap needs
    // one, so allocate_memory output with gpu_va 0 is handed straight back through free_memory and the create
    // fails with E_INVALIDARG.
    D3DGPU_VIRTUAL_ADDRESS gpu_va;
    void* cookie;                               // shell-private, passed back unchanged
};

// ---- Hooks the shell provides --------------------------------------------------------------------------------
// Hooks are called only on the thread of a DDI call into the device, during that call, and never re-enter
// engine-ddi. Two DDI threads of one device may call hooks at the same time (the runtime calls heap and resource
// creation and destruction concurrently). engine-ddi never holds a lock of its own while it calls a hook. A replay
// worker (set_replay_policy) calls none of them.
struct ShellHooks {
    uint32_t size;                              // sizeof(ShellHooks)
    void* shell;                                // passed back unchanged
    // Error reporting. A void slot reports through these. An HRESULT slot returns its code and reports only what
    // the shell's policy asks for (report_device_error decides about sticky device loss).
    void (APIENTRY* report_device_error)(void* shell, HRESULT hr);
    void (APIENTRY* report_list_error)(void* shell, D3D12DDI_HRTCOMMANDLIST list, HRESULT hr);
    BOOL (APIENTRY* is_device_lost)(void* shell);
    // Binds a new runtime command list to the table the shell filled for table_index. The shell resolves the
    // matching hRTTable and calls pfnSetCommandListDDITableCb itself.
    HRESULT (APIENTRY* bind_list_table)(void* shell, D3D12DDI_HRTCOMMANDLIST list, uint32_t table_index);
    // RuntimeBacked heap memory. Both must be set in RuntimeBacked mode and both must be null in
    // EnginePrivateTest. allocate_memory fills *memory only when it succeeds; on failure engine-ddi owns nothing.
    HRESULT (APIENTRY* allocate_memory)(void* shell, const MemoryRequest* request, ImportedMemory* memory);
    HRESULT (APIENTRY* free_memory)(void* shell, const ImportedMemory* memory);
    // BD-075: the borrowed memory of an opened shared resource. Optional, and null means no shared open is
    // served: pfnOpenHeapAndResource then refuses, as it did before r5. It fills *memory only when it
    // succeeds, and the memory it fills comes back through free_memory like any other, where the shell's own
    // record knows that it must not deallocate what it never allocated.
    HRESULT (APIENTRY* adopt_memory)(void* shell, const AdoptRequest* request, ImportedMemory* memory);
};

// ---- Device context ------------------------------------------------------------------------------------------
// One per D3D12 device. The shell creates it in CreateDevice after the engine device exists, and keeps the
// pointer in its own state. It destroys it in DestroyDevice.
class DeviceContext;

struct ContextCreateInfo {
    uint32_t size;                              // sizeof(ContextCreateInfo)
    uint32_t boundary_revision;                 // kBoundaryRevision the shell was built against
    MemoryMode memory_mode;
    uint32_t ddi_interface;                     // negotiated D3D12DDI interface and version, used to bound
    uint32_t ddi_version;                       //   struct versions and caps payloads
    ID3D12Device* engine_device;                // the context takes its own reference; the caller keeps its own
    const BC250_VKD3D_ENGINE_FUNCS* engine_funcs; // copied
    ShellHooks hooks;                           // copied
};

// Validates everything before it touches the engine. On failure *out is null and nothing is retained.
HRESULT create_device_context(const ContextCreateInfo* info, DeviceContext** out) noexcept;
// First runs the release sequence for heap memory whose work has retired (this may call free_memory and
// report_device_error). Then, if no live object remains, it releases the context's engine reference, frees the
// context and returns S_OK. A live object is a record that holds an engine reference or a heap reference and has
// not been destroyed, or a deferred release still pending. With live objects it returns S_FALSE and their count
// in *live_objects, and changes nothing else: the context and its engine reference stay intact, because those
// records still point to it. The shell may call again later. There is no abandon operation in r2; if terminal
// device loss needs one, it will be a separate reviewed addition that states how every record stops using the
// context.
HRESULT destroy_device_context(DeviceContext* context, uint32_t* live_objects) noexcept;

// Retire hand-off. Without a policy (and with handoff 0) every retirement point runs the release sequence for what
// has retired, the submission calls included: execute_command_lists, update_tile_mappings and copy_tile_mappings
// then pay steps 2 to 4 (the runtime's DestroyAllocation2 and FreeGpuVirtualAddress among them) on the submitting
// thread, which a game keeps on its critical path (trial 217: 0.40 ms/frame on-CPU and 0.31 ms/frame waiting in
// the kernel on the main thread, the only submitter). With handoff 1 a submission call runs the sequence only when
// at least backlog_bound releases are pending, or when no pfnCreateHeapAndResource or pfnDestroyHeapAndResource
// of the device has run it for age_bound_ms (by GetTickCount64, whose step is about 16 ms); otherwise it leaves
// the releases to the next resource DDI, on whichever thread the application makes it. Retirement is proven as
// before (the fences, the marks, stuck releases), each release still runs once and on a DDI thread of its device,
// and destroy_engine_queue and destroy_device_context still run the sequence unconditionally. A
// pfnCreateHeapAndResource still runs it before it allocates. Bounds: backlog_bound 1 or more; age_bound_ms 1 to
// 10000. Call it after create_device_context and before the context is used on another thread or by any DDI; it
// writes the context. E_INVALIDARG, with the policy held before kept, for a null argument, a size other than
// sizeof(RetirePolicy), handoff other than 0 or 1, or handoff 1 with a bound out of range.
struct RetirePolicy {
    uint32_t size;                              // sizeof(RetirePolicy)
    uint32_t handoff;                           // 0: every retirement point runs the sequence; 1: hand-off
    uint32_t backlog_bound;                     // handoff 1: a submission runs it at this many pending releases
    uint32_t age_bound_ms;                      // handoff 1: ... or after this long without a resource DDI's pass
};
HRESULT set_retire_policy(DeviceContext* context, const RetirePolicy* policy) noexcept;

// Two-phase retirement of heap memory (M15.8, fix F1 of the trial 245 report). Without a policy (and with
// two_phase 0) a release waits for the marks of one snapshot: the work every engine queue had submitted when
// the destroy reached engine-ddi. That is what the application's own ordering promises, and nothing more: a
// submission the engine makes after the destroy, on any queue, still naming the memory (a batch recorded
// before it, or an engine-internal path ordered on a queue's timeline) is outside those marks. Trial 245
// faulted on exactly that window: the GFX job was in the ring 2.1 ms before the unmap of the memory it read.
// With two_phase 1, when a release's first-phase marks are reached, every engine queue's current mark is
// recorded once more and the release waits for those too; a release that had no mark at all waits for one
// such second phase as well, so a destroy that races a submission on another thread is covered by it. An
// idle queue's mark is already retired, so the second phase adds nothing to wait for and the hold ends at
// the next retirement point; a busy queue holds the memory about one more frame. Nothing waits on the CPU:
// both phases are reads of the queues' state words and retirement fences, taken at the retirement points
// engine-ddi already has. The memory of a linear primary (in_ddi) keeps its single bounded phase inside the
// destroy that ends it. Call it like set_retire_policy: after create_device_context, before the context is
// used on another thread. E_INVALIDARG, with the policy held before kept, for a null argument, a size other
// than sizeof(ReleasePolicy), or two_phase other than 0 or 1.
struct ReleasePolicy {
    uint32_t size;                              // sizeof(ReleasePolicy)
    uint32_t two_phase;                         // 0: one snapshot per release; 1: the second phase above
};
HRESULT set_release_policy(DeviceContext* context, const ReleasePolicy* policy) noexcept;

// Private committed slab suballocation policy (Wave 9B). Off in the library by default; the 64-bit shell turns it on
// unless private-slab-off is set. Suballocates eligible private GPU-only (L1, NOT_AVAILABLE) committed non-shareable
// textures and raytracing acceleration structure buffers <= max_item_bytes inside 2 MiB-aligned slabs so games avoid
// per-resource kernel allocations, VidMm zero-fills, and 4 KiB PTE churn. Call after create_device_context and before
// the context is used on another thread. E_INVALIDARG for null arguments, wrong size, or out-of-range bounds.
struct SlabPoolPolicy {
    uint32_t size;                              // sizeof(SlabPoolPolicy)
    uint32_t enabled;                           // 0: off; 1: on
    uint64_t slab_bytes;                        // 0: default 16 MiB (power of two, 64 KiB..64 MiB)
    uint64_t max_item_bytes;                    // 0: default 2 MiB (4 KiB-aligned, <= slab_bytes)
    uint32_t max_cached_empty;                  // empty slabs kept cached (0..4; 0 recommended so empty slabs return VRAM)
    uint32_t reserved;                          // 0
    void* evict_cookie;                         // passed unchanged to evict_slab (may be null)
    // Optional shell callback to drop `count` VidMm residency references on `allocation` after GPU retirement
    // (destroy-without-Evict or extra cross-queue E_PENDING residency refs). Called outside every engine-ddi lock.
    HRESULT (APIENTRY* evict_slab)(void* cookie, D3DKMT_HANDLE allocation, uint32_t count);
};
HRESULT set_slab_pool_policy(DeviceContext* context, const SlabPoolPolicy* policy) noexcept;

// Shell callback to drop `count` VidMm residency references on `allocation` after GPU retirement
// (used for dedicated committed RT/DS temporary init residency pins even when the slab pool is off).
// Called outside every engine-ddi lock. E_INVALIDARG for a null context.
using ResidencyEvictHook = HRESULT (APIENTRY*)(void* cookie, D3DKMT_HANDLE allocation, uint32_t count);
HRESULT set_residency_evict_hook(DeviceContext* context, ResidencyEvictHook hook, void* cookie) noexcept;

// BD-373: the identity of the engine's Vulkan device, as VkPhysicalDeviceIDProperties of the engine's physical device
// gives it (GetVulkanHandles). The open of a shared resource in the ENGINE LAYOUT form (shared-resource.h) compares
// device_uuid with the creator's record and refuses a record of another adapter; driver_uuid goes into the opener's
// record for diagnostics only. Without this call every such open is refused ("engine layout device identity"); the
// LINEAR SURFACE open does not use it. Call it like set_retire_policy: after create_device_context, before the context
// is used on another thread. E_INVALIDARG, with the identity held before kept, for a null argument, a size other than
// sizeof(DeviceIdentity), or a device_uuid of 16 zero bytes (no identity).
struct DeviceIdentity {
    uint32_t size;                              // sizeof(DeviceIdentity)
    uint8_t device_uuid[16];                    // VkPhysicalDeviceIDProperties::deviceUUID
    uint8_t driver_uuid[16];                    // VkPhysicalDeviceIDProperties::driverUUID
};
HRESULT set_device_identity(DeviceContext* context, const DeviceIdentity* identity) noexcept;

// Raytracing tier 1.2 in the command and state object slots, OFF in the library (the device half of
// set_raytracing_tier12_reporting; the shell turns it on, and only a lab-flavour shell has an off switch, the
// experiment raytracing-tier12-off). With `on` true and the engine device at tier 1_2 (OPTIONS5), the acceleration
// structure slots take opacity micromap arrays, OMM_TRIANGLES geometry and the build flags ALLOW_OMM_UPDATE and
// ALLOW_DISABLE_OMMS and refuse ALLOW_DATA_ACCESS, the copy slot takes SERIALIZE and DESERIALIZE, D109 forwards to
// the engine, and a ray tracing pipeline may carry ALLOW_OPACITY_MICROMAPS. With `on` false, or an engine below 1_2,
// the slots are as at tier 1.1: they refuse the opacity micromap array and OMM_TRIANGLES geometry, SERIALIZE and
// DESERIALIZE and ALLOW_OPACITY_MICROMAPS, D109 answers UNRECOGNIZED, and the build flags are not checked, so
// ALLOW_OMM_UPDATE, ALLOW_DISABLE_OMMS and ALLOW_DATA_ACCESS (0x40, 0x80, 0x100) reach the engine as before.
// E_INVALIDARG for a null context. Call it like set_retire_policy: after create_device_context, before the context
// is used on another thread or by any DDI.
HRESULT set_raytracing_tier12_commands(DeviceContext* context, bool on) noexcept;

// BD-223 (docs/design/mpo.md, step R1): the multiplane-overlay bit of CheckFormatSupport. The engine's
// FORMAT_SUPPORT does not decide it, and the format list does not allow it (format-list.py), because only the kernel
// driver knows whether a plane scans the format out. The shell decides it: hook(shell, format) returns TRUE for a
// format that plane 0 scans out while the kernel driver admits an overlay plane, and the answer then gets
// D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY and no other bit. The hook is asked only for a format the engine answers
// with some support bit, and never for an answer of NOT_SUPPORTED. A null hook (the default) adds nothing. The hook
// runs on the thread of the CheckFormatSupport call, like the ShellHooks. E_INVALIDARG for a null context. Call it
// like set_retire_policy: after create_device_context, before the context is used on another thread or by any DDI.
using OverlayFormatHook = BOOL (APIENTRY*)(void* shell, DXGI_FORMAT format);
HRESULT set_overlay_format_hook(DeviceContext* context, OverlayFormatHook hook) noexcept;

// BD-455: synchronous capture of internal WDDM allocations and VA reservations created on the calling thread
// during an engine object create (shader-visible descriptor heap, query heap, or reserved resource), plus
// thread-scoped owner tagging for objects whose internal allocations grow and shrink across calls (command pools /
// command allocators), so D91 GetDebugAllocationInfo can report real live KMT handles and GPU VA ranges without
// exposing HostedDispatch to engine-ddi or changing residency ownership. Plain data, zero heap allocation. When the
// hooks are null (default, e.g. offline tests), creates/recording run directly with zero captured/tagged entries.
// Call like set_overlay_format_hook: after create_device_context, before the context is used on another thread or
// by any DDI (and before set_replay_policy). E_INVALIDARG for a null context.
inline constexpr uint32_t kMaxCapturedAllocations = 4;
inline constexpr uint32_t kMaxDebugAllocations = 64;

struct InternalCapturedAllocation {
    D3DKMT_HANDLE allocation = 0;
    uint32_t reserved = 0;
    D3DGPU_VIRTUAL_ADDRESS gpu_va = 0;
    uint64_t byte_size = 0;
};
using InternalAllocationCaptureBody = HRESULT (APIENTRY*)(void* body_ctx);
using InternalAllocationCaptureHook = HRESULT (APIENTRY*)(void* shell_ctx,
                                                          InternalAllocationCaptureBody body, void* body_ctx,
                                                          InternalCapturedAllocation* out, uint32_t capacity,
                                                          uint32_t* out_count);
HRESULT set_internal_allocation_capture_hook(DeviceContext* context, InternalAllocationCaptureHook hook,
                                             void* shell_ctx) noexcept;

// Queries currently live internal allocations carrying tag, writing up to capacity entries to out and returning
// the total live count.
using AllocationTagQueryHook = uint32_t (APIENTRY*)(void* shell_ctx, uint32_t tag,
                                                    InternalCapturedAllocation* out, uint32_t capacity);
// Fast-Path 1D: zero-call TLS allocation tagging. PoolTagScope writes engine-ddi's thread-local tag directly
// with zero indirect calls, and HostedDispatch reads current_allocation_tag(shell_ctx) only on rare WDDM
// CreateAllocation2 / RETAG syscalls. Call with query_hook == nullptr to clear.
HRESULT set_allocation_tag_tls_hooks(DeviceContext* context, AllocationTagQueryHook query_hook,
                                     void* shell_ctx) noexcept;
uint32_t current_allocation_tag(const void* shell_ctx) noexcept;

// BD-506: Shell-provided allocator for WDDM2 history-buffer VkDeviceMemory (cache-coherent GTT with KMD
// HistoryBuffer flag). engine-ddi stays decoupled from Mesa headers; the shell queries
// bc250QueryHistoryBufferSupport on the engine's VkDevice and supplies allocate/free callbacks.
struct HistoryBufferMemory {
    VkDeviceMemory memory;
    uint32_t memory_type_index;
    uint32_t reserved;
    uint64_t byte_size;
};
using AllocateHistoryMemoryHook = HRESULT (APIENTRY*)(void* shell_ctx, uint64_t byte_size, HistoryBufferMemory* out);
using FreeHistoryMemoryHook = void (APIENTRY*)(void* shell_ctx, VkDeviceMemory memory);
HRESULT set_history_buffer_hooks(DeviceContext* context, AllocateHistoryMemoryHook alloc_hook,
                                 FreeHistoryMemoryHook free_hook, void* shell_ctx) noexcept;

// Engine ABI 1.16: shell-supplied Vulkan timeline semaphore read/wait entry points for the engine's VkDevice,
// allowing each inline EngineQueue to retire directly against the engine's submission timeline semaphore without
// allocating a private ID3D12Fence or issuing a trailing queue->Signal() on every submission. All three Vulkan
// handles/pointers must be non-null together (or all three cleared together to disable). Call after
// create_device_context, before any queue is created.
HRESULT set_submission_timeline_hooks(DeviceContext* context, VkDevice vk_device,
                                      PFN_vkGetSemaphoreCounterValue get_counter_value,
                                      PFN_vkWaitSemaphores wait_semaphores) noexcept;

// Deferred command-list replay. Off (enabled 0, the default) every recording slot calls the engine list on the
// calling thread, as before this policy existed: no ring, no thread. On, a recording slot still validates,
// translates and reports on the calling thread, then writes the engine call, with a copy of every array and
// descriptor the engine reads through a pointer, into the calling thread's ring; each ring's worker thread makes
// the engine calls in order (replay.h: topology, drains, ownership rules). Close is the list's last entry, made by
// the worker; Reset, ExecuteBundle, ExecuteCommandLists and the destroy of a list wait for that list's pending calls,
// and the first of them reports a failed engine Close to the runtime (the destroy drops it). A command pool's reset
// and a Reset into the pool wait for the pool's pending Closes; the destroy of adopted or linear backings, presented
// sources, state objects, a command pool's destroy, and SetPipelineStackSize wait for every ring. Destroys of ordinary
// non-adopted resources/heaps and pure COM objects defer release behind each ring's published watermark and are reaped
// on DDI threads. Up to rings recording threads (1 to 16)
// get a ring of ring_bytes each (a power of two, 64 KiB to 64 MiB); a thread beyond them records directly.
//   worker(shell, body, ring): the start of each worker thread, called once on it; it must call body(ring), which
//     returns at teardown. The worker makes engine command-list calls only, and the engine's recording may call
//     runtime callbacks through the hosted Vulkan driver (descriptor and memory work), so the shell sets up what
//     those need on the thread and keeps out what a recording call must not do there.
//   drained(shell): on a DDI thread, after each drain that a DDI call makes, with no engine-ddi lock held; the shell
//     reports there what a worker could not (a device removal it saw).
//   log(shell, line): optional (null: none). Every replay line (the policy, rings, the summaries, long waits and
//     stalls), one call per line without its newline, on whichever thread writes it, with no engine-ddi lock held;
//     the same lines also go where engine-ddi's other lines go. For a process whose stderr nobody reads.
// A worker starts at the priority of the thread whose ring it serves (and of a thread that takes the ring over); while
// a drain stalls waiting for it past the boost delay (1 ms, rounded up to the active OS timer tick, up to 15.6 ms at
// default resolution), the worker runs one level above the waiting thread (at most HIGHEST, unless the waiter is above
// that), and returns to its own level when the last such wait ends.
// enabled 0 on a context with the policy on drains every ring, stops and joins the workers and frees the rings;
// destroy_device_context does the same before it frees the context. Call it with enabled 1 like set_retire_policy:
// after create_device_context, before the context is used on another thread. E_INVALIDARG, with the policy held
// before kept, for a null argument, a size other than sizeof(ReplayPolicy), enabled other than 0 or 1, enabled 1
// while on, rings or ring_bytes out of range, or a null hook.
using ReplayBody = void (APIENTRY*)(void* ring);
struct ReplayPolicy {
    uint32_t size;                              // sizeof(ReplayPolicy)
    uint32_t enabled;                           // 0: direct recording (turns it off if on); 1: deferred replay
    uint32_t rings;                             // enabled 1: recording threads with a ring, 1 to 16
    uint32_t ring_bytes;                        // enabled 1: bytes per ring
    void* shell;                                // passed back unchanged
    void (APIENTRY* worker)(void* shell, ReplayBody body, void* ring);
    void (APIENTRY* drained)(void* shell);
    void (APIENTRY* log)(void* shell, const char* line);
};
HRESULT set_replay_policy(DeviceContext* context, const ReplayPolicy* policy) noexcept;

// Adaptive short-list inline replay (Fast-Path 1C). Off (0) in the library by default; the shell turns it on
// with kDefaultAdaptiveReplayInlineOps unless adaptive-replay-off or deferred-replay-off is set. When non-zero,
// the first inline_ops recording calls of a command list and its CloseCommandList (when still <= inline_ops with
// no entries published to a worker) execute directly inline on the calling thread with zero ring copy, zero
// worker wake and zero wait_until. Once a list reaches inline_ops + 1 recording calls, it promotes seamlessly
// to the deferred replay ring so heavy lists retain full producer/worker parallelism. Call after
// create_device_context (before or after set_replay_policy), before the context is used on another thread.
// E_INVALIDARG for a null context or inline_ops above kMaxAdaptiveReplayInlineOps.
inline constexpr uint32_t kDefaultAdaptiveReplayInlineOps = 384;
inline constexpr uint32_t kMaxAdaptiveReplayInlineOps = 4096;
HRESULT set_replay_inline_threshold(DeviceContext* context, uint32_t inline_ops) noexcept;

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
// Stage 0b lab-only diagnostic ceiling switch (null-draw-ceiling): drops pure draw and dispatch calls
// (DrawInstanced, DrawIndexedInstanced, Dispatch, DispatchMesh, ExecuteIndirect) after DDI handle validation
// before invoking the engine, while keeping barriers, state binds, clears, copies, Reset and Close intact.
// Compiled out completely in release builds. Call after create_device_context, before other threads use it.
HRESULT set_null_draw_ceiling(DeviceContext* context, bool on) noexcept;
#endif

// Shadow primary backing: pairs eligible linear render-target primary swap-chain textures with a private OPTIMAL
// committed shadow resource and copies it into the linear primary on Flip / redirected-Flip presents. Call after
// create_device_context, before other threads use it.
HRESULT set_shadow_primary(DeviceContext* context, bool on) noexcept;

// UMD-local (vendor, device) allow-list for enabling shadow primary by default on 64-bit processes without touching
// kernel-mode capability tables.
struct ShadowPrimaryDeviceRow {
    uint16_t vendor;
    uint16_t device;
};
bool shadow_primary_default_lookup(const ShadowPrimaryDeviceRow* rows, size_t count,
                                   uint32_t vendor, uint32_t device) noexcept;
bool shadow_primary_default_for_device(uint32_t vendor, uint32_t device) noexcept;

// Asynchronous pipeline-state compilation (BD-158). Off (enabled 0, the default) pfnCreatePipelineState translates
// the description and calls the engine's create on the calling thread, as before this policy existed. On, the slot
// still validates every argument and reports every refusal on the calling thread, takes a deep copy of everything
// the engine create reads (shader bytecode, the input layout's and stream output's semantic names, a reference on
// the root signature, every scalar), and returns S_OK; the engine's CreateGraphicsPipelineState or
// CreateComputePipelineState then runs on a pool thread. An application that creates its pipelines from one thread
// therefore compiles them on all cores: Death Stranding Director's Cut spent 9 to 12 minutes on its cold first load
// with 2.9 of 12 processors busy, one of them inside our create (BD-158).
//
// The pool is one per process, shared by every device that turns the policy on, because a game has one D3D12 device
// and the cores are the process's: workers logical processors - 1, at least 1, at the process's normal priority.
// The last device to turn it off (or to be destroyed) drains the queue and joins the threads; nothing is joined in
// DllMain, where a join would deadlock on the loader lock.
//   run(shell, body, job): a pool thread runs one job. The shell must call body(job) in the scope a pipeline create
//     needs: the engine's create allocates device memory and uploads shader code through the runtime callbacks of
//     the hosted Vulkan driver, exactly as a recording call on a replay worker does, so the scope is the one the
//     replay worker hook sets up (hosted-dispatch.h, WorkerScope: device-level memory and CPU-side synchronization,
//     no context, submission or queue operation).
//   drained(shell): on a DDI thread, after a consumer waited for a job or ran one itself, with no engine-ddi lock
//     held; the shell reports there what a pool thread could not (a device removal it saw), as the replay drain
//     hook does.
//   log(shell, line): optional (null: none). The policy line and every counter line, one call per line without its
//     newline; the same lines also go where engine-ddi's other lines go.
//   summary_period_ms: the periodic counter line, 0 for none. One line at most that often, on a DDI thread that
//     passes anyway (a create or a consumer), and only while something happened since the last one: an idle device
//     writes nothing. It exists because the counters at the device's destruction are not enough - Death Stranding
//     exits without destroying its D3D12 device at all (lab trials 598-600), and the detach line below is refused
//     while the process is terminating - so a game that never tears down still leaves its numbers in the log.
// Who waits: the consumers of a pipeline, all of them on a DDI thread. pfnSetPipelineState waits for the job before
// it records the bind (it runs the job on its own thread when no worker has started it, so nothing waits behind a
// long queue), and pfnDestroyPipelineState waits for a job it cannot take over. The wait is on the recording thread
// and not in the deferred replay on purpose: a replay ring is in order, so a worker held inside a compile would hold
// back every later call of that thread, including the calls of other lists.
// A failure of the engine's create after the S_OK: the job keeps its HRESULT, and the first consumer logs a refusal
// that names the pipeline and the code and reports it to the runtime (report_list_error for a bind, which the shell
// turns into a command-list error or a device error by its own policy). The bind is not recorded, so no draw ever
// runs with a pipeline that was not created. The price of the policy is that an engine create failure an application
// could expect from its own CreatePipelineState call (a description the engine refuses) reaches it later and as a
// list or device error instead; every refusal engine-ddi makes itself still comes back from the create itself.
// enabled 0 on a context with the policy on finishes its pending jobs and leaves the pool (the last leave stops it);
// destroy_device_context does the same before it frees the context. Call it with enabled 1 like set_retire_policy:
// after create_device_context, before the context is used on another thread. E_INVALIDARG, with the policy held
// before kept, for a null argument, a size other than sizeof(PsoPolicy), enabled other than 0 or 1, enabled 1 while
// on, workers out of range (0 asks for the default capped count, up to 4; 1 to 64 sets the count), or a null hook.
using PsoBody = void (APIENTRY*)(void* job);
struct PsoPolicy {
    uint32_t size;                              // sizeof(PsoPolicy)
    uint32_t enabled;                           // 0: the engine create on the calling thread; 1: on the pool
    uint32_t workers;                           // enabled 1: pool threads, or 0 for default (min(4, max(2, cpus/2)))
    uint32_t summary_period_ms;                 // the periodic counter line, 0 for none (the shell: 30000)
    void* shell;                                // passed back unchanged
    void (APIENTRY* run)(void* shell, PsoBody body, void* job);
    void (APIENTRY* drained)(void* shell);
    void (APIENTRY* log)(void* shell, const char* line);
};
HRESULT set_pso_policy(DeviceContext* context, const PsoPolicy* policy) noexcept;

// The counters of every device that still has the policy on, written to the log and to each device's log hook.
// For the one site that must not block: the shell's DllMain at DLL_PROCESS_DETACH, and only when the process is
// not terminating (lpReserved null, a FreeLibrary), because a terminating process may have killed the thread that
// holds the log. It formats and writes what the counters already hold: it joins nothing, waits for nothing and
// allocates nothing. The pool's lock is tried and never waited for - a lock that is busy means no line at all -
// and the only lock it can hold is the log sink's own, taken for the write by running threads. Returns the
// number of lines written. A device that is destroyed normally writes its summary at that destruction, and a
// device that lives on writes one every summary_period_ms while it works, so this is the last resort of the three.
uint32_t pso_detach_summary() noexcept;

// ---- Direct entry and the entry path experiment ------------------------------------------------------------------
// The direct recording entry is the default wherever the shell installs it (native-tables.cpp: unless the experiment
// direct-entry-off, recording-bind-off or deferred-replay-off, or the full trace); trial 327 measured it against the
// shell's entry at Witcher 3 LOW in one process: main thread 0.51 ms/frame less, frames 0.50 ms shorter (+3.8 %).
// Knobs, for measurements only, read once per process from the environment, else from the file BC250_ENTRY_CFG names
// (KEY=VALUE lines; a '#' line is a comment). With that variable unset no file is read: there is no machine-wide knob
// file, for the reasons the ICD removed its own (entry.cpp, mesa 0bb2d1ea). A knob therefore reaches a game that Steam
// starts through BC250_ENTRY_CFG in the environment of the process that starts it. All of them are a lab build's
// (BD-167, build-umd-d3d12.ps1 -Lab): a release engine reads none and runs the default below.
//   BC250_ENTRY_PATH   one letter per arm, rotated every BC250_ENTRY_PHASE_MS (default 2000) at the shell's Present;
//                      a single letter fixes the arm; without it, b. a: the shell's entry; b: the direct entry;
//                      c: the direct entry, with spinning replay workers looking for work every BC250_ENTRY_POLL_US
//                      (default 1) instead of after every pause; d: the shell's entry and a busy wait of
//                      BC250_ENTRY_PAD_US (default 300) in each Present.
//   BC250_ENTRY_STATS  1: a row per phase in the file BC250_ENTRY_LOG names ("%p" becomes the process id), else in
//                      amdgpu_wddm_radv-deferred-<pid>-shell.log in %TEMP%: frame times, calls and sampled times per
//                      timed entry and thread, the direct entry's misses, the replay workers' busy, spin, yield and
//                      sleep times.
//   BC250_REPLAY_SPIN_US, BC250_REPLAY_YIELD_US   the replay workers' spin (0 to 1000, default 20) and yield (0 to
//                      10000, default 100) windows in microseconds, before a worker that has caught up sleeps (BD-225);
//                      the "replay policy: on" line gives the values and where they came from. They do not turn the
//                      entry path experiment on.
// The direct entry is the graphics table's slot for the value-only recording calls (draws, input assembler,
// viewports and scissors, blend factor and stencil reference, graphics root arguments): with deferred replay on, it
// writes the slot's own ring entry from the table entry itself, without the shell's entry thunk; anything else, and
// every call of an arm without it, goes to the slot as filled before.
// Command-list 3D table indices (D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D): graphics (DIRECT/BUNDLE) is table 0,
// matching the WDK single-table convention and HLK DDI hooks on TableNum 0; compute/copy is table 1 (BD-585).
inline constexpr uint32_t kGraphicsListTable = 0u;
inline constexpr uint32_t kComputeListTable = 1u;

// install_direct_list: writes the typed direct entries over a command-list table's hot slots (33 graphics +
// compute slots on kGraphicsListTable = 0, and 13 compute/barrier/indirect slots on kComputeListTable = 1), keeping
// each table layout's previous entries as its typed fallback. On DDI 0114+, translates D3D12DDI_API_HCOMMANDLIST,
// D3D12DDI_API_HROOTSIGNATURE and D3D12DDI_API_HPIPELINESTATE via the WDK GetDriver*Handle helpers (never
// reinterpreting a handle). A later call for the same layout and table index must find the same fallback slots
// (else false: that table keeps them).
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t table_index) noexcept;
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0094* table, uint32_t table_index) noexcept;
// Fast-Path 1D / 1F / 1G / 1O: installs direct entries for the 20 verified pure-CPU zero-FP state setters plus the 13
// DirectGuard-guarded direct slots (DrawInstanced, DrawIndexedInstanced, Dispatch, DispatchMesh, RsSetViewports,
// ClearRenderTargetView, ClearDepthStencilView, ExecuteIndirect, ResourceBarrier, Barrier, SetPipelineState,
// SetDescriptorHeaps, OMSetRenderTargets: 33 slots on table 0, 13 compute/barrier/indirect slots on table 1).
// RsSetViewports enters RuntimeDomain::DirectGuard (BD-592 MXCSR/x87 check) without PoolTagGuard.
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t table_index) noexcept;
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0094* table, uint32_t table_index) noexcept;
#if defined(D3D12DDI_BUILD_VERSION_0119)
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0095* table, uint32_t table_index) noexcept;
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0099* table, uint32_t table_index) noexcept;
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108* table, uint32_t table_index) noexcept;
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114* table, uint32_t table_index) noexcept;
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0095* table, uint32_t table_index) noexcept;
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0099* table, uint32_t table_index) noexcept;
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108* table, uint32_t table_index) noexcept;
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114* table, uint32_t table_index) noexcept;
#endif
// The direct entry records only for a context the shell admits as it admits its own fast entry (the recording
// binding published): on after that is published, off before it is cleared.
void set_direct_entry(DeviceContext* context, bool on) noexcept;
// Fast-Path 1F / 1O: binds the shell's RuntimeDomain for scoped direct entries (Draw*, Dispatch, SetPipelineState,
// SetDescriptorHeaps, OMSetRenderTargets) so WDDM callbacks and lazy FP dynamic-state flushes run under
// RuntimeDomain::DirectGuard (domain_.entered() == true + BD-592 MXCSR/x87 mask check, falling back to full scope
// on foreign domain or unmasked FP) without EntryThunk/ApiThunk/try-catch overhead. Published before
// set_direct_entry(true) and cleared after set_direct_entry(false).
void set_direct_domain(DeviceContext* context, const bc250::umd::RuntimeDomain* domain) noexcept;
// The shell's Present, first thing: the frame clock, the arm rotation, the rows and arm d's wait. Only the first
// thread that calls it counts frames; for the others it returns at once. Compiled out in release builds.
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
void entry_frame() noexcept;
#else
inline void entry_frame() noexcept {}
#endif
// The shell's Present, once the frame is handed over: counts the device's frame and, when kFrameStallMilliseconds
// (100) or more passed since the device's previous Present, writes one "frame stall:" line with that frame's ring
// waits by drain kind, the latest long wait's entry and the pipeline waits (replay.cpp). Nothing with the replay
// policy off; a context of null is nothing.
void present_frame(DeviceContext* context) noexcept;
// Whether the statistics are on (the shell then times its own entries). Always false in release builds.
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
bool entry_stats_on() noexcept;
#else
inline constexpr bool entry_stats_on() noexcept { return false; }
#endif

// ---- Failures a create or open DDI may report -------------------------------------------------------------------
// windows-driver-docs display handling-errors.md: a creation function of a user-mode display driver is in the
// AllowOutOfMemory category. The runtime admits E_OUTOFMEMORY and D3DDDIERR_DEVICEREMOVED from it and treats
// every other failure as critical: it logs the driver, removes the device and sets the removed reason to
// DXGI_ERROR_DRIVER_INTERNAL_ERROR. Measured on this stack for E_NOTIMPL out of pfnCreateCommandSignature
// (INTEGRATION.md) and for pfnCreateHeapAndResource and pfnOpenHeapAndResource of a shared resource
// (BD-075: hr 0x887A0005, removed reason 0x887A0020, in all 13 shared-resource cells of capture-share).
// A refusal must therefore leave the create and open slots as E_OUTOFMEMORY, however the refusal was decided
// inside the driver: the application then sees a creation that failed, not a device it has to recreate. The real
// HRESULT is in the log_refusal line of the same call, so the diagnosis is not lost.
// That the D3D12 runtime applies the same rule as D3D10/11 is an INFERENCE from that document plus the two
// measurements above; it is what the lab script of BD-075 checks.
// Two codes are admitted and no third: E_OUTOFMEMORY and D3DDDIERR_DEVICEREMOVED. A lost device is therefore
// reported under the name the runtime admits, not under the name the API shows the application:
// DXGI_ERROR_DEVICE_REMOVED (0x887A0005) is not in the AllowOutOfMemory list, so a create slot that reports it
// loses the device a second time, with DRIVER_INTERNAL_ERROR over the real reason - the BD-075 signature itself.
// Both are live paths: create_heap_and_resource answers DXGI_ERROR_DEVICE_REMOVED for a context already lost, and
// heap-import maps VK_ERROR_DEVICE_LOST to it. The clamp translates the three DXGI device codes instead.
// native12::ddi_admitted_create_failure (ddi-entry.h) is the same rule for the refusals the DDI thunk itself
// decides, above this module; native-tables.cpp static_asserts that the two agree.
inline constexpr HRESULT kDriverDeviceRemoved = static_cast<HRESULT>(0x88760870);  // D3DDDIERR_DEVICEREMOVED
constexpr HRESULT admitted_create_failure(HRESULT hr) noexcept {
    if (SUCCEEDED(hr) || hr == E_OUTOFMEMORY || hr == kDriverDeviceRemoved) return hr;
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG)
        return kDriverDeviceRemoved;
    return E_OUTOFMEMORY;
}
// The shell-internal retry sentinel is a refusal like any other as far as the runtime is concerned: a create path
// that let it escape would still report a code the AllowOutOfMemory category admits (BD-075).
static_assert(admitted_create_failure(kShareRequired) == E_OUTOFMEMORY);

// ---- Table filling ---------------------------------------------------------------------------------------------
using ResolveDevice = DeviceContext* (APIENTRY*)(D3D12DDI_HDEVICE device);

struct FillInfo {
    uint32_t size;                              // sizeof(FillInfo)
    ResolveDevice resolve;                      // one per process; a second, different resolver is refused
};

// Fills the ENGINE slots and the engine-owned MIXED slots of the core table: heap and resource, command list
// creation, CheckResourceAllocationHandle. The slot list is engine-ddi/SLOTS.md. Every slot this revision does
// not implement gets a fail-safe entry: HRESULT slots return E_NOTIMPL, and void slots report E_NOTIMPL through
// report_device_error; void query slots zero their _Out_ arguments first (INTEGRATION.md, "Query slots around
// CreateDevice"). It never touches RUNTIME slots or shell-owned MIXED slots. It fails with E_INVALIDARG if
// table_size is not sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0088).
HRESULT fill_device_core(D3D12DDI_DEVICE_FUNCS_CORE_0088* table, SIZE_T table_size, const FillInfo* info) noexcept;
// Fills all 70 command-list slots for one uTableNum: 0 (kGraphicsListTable) is the graphics table, 1
// (kComputeListTable) the compute table. Graphics-only slots in the compute table report E_INVALIDARG through
// report_list_error. pfnPresent gets a fail-safe entry; the shell overrides it with its own Present, which calls
// present_allocation, present_destination_allocation and present_copy_allocation.
HRESULT fill_command_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, SIZE_T table_size, uint32_t table_index,
                          const FillInfo* info) noexcept;
// Sets L68 pfnBarrier of a table fill_command_list filled to the 0088 entry, the one of DDI builds 92 and 93
// (build, not Version), which take D3D12DDIARG_BARRIER_0088. false, with the slot unchanged, for any other build
// (0094 has its own table layout: make_list_0094) or a null table.
bool select_barrier(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* table, uint32_t ddi_build) noexcept;
// The 0094 layout of a table fill_command_list filled: every other slot as in from, L68 the entry that takes
// D3D12DDIARG_BARRIER_0094, under its own type. false for a null output.
bool make_list_0094(const D3D12DDI_COMMAND_LIST_FUNCS_3D_0092& from, D3D12DDI_COMMAND_LIST_FUNCS_3D_0094* to) noexcept;
// Fills both slots of the render pass table (D3D12DDI_TABLE_TYPE_0043_RENDER_PASS, H:2507) at 0053,
// D3D12DDI_RENDER_PASS_FUNCS_0053 (H:18254-18259): pfnBeginRenderPass and pfnEndRenderPass onto the engine's
// ID3D12GraphicsCommandList4. There is no fail-safe form of this table. The shell publishes it only while
// render_pass_supported says so; without that the runtime emulates render passes and never calls either slot. The
// render pass table is also an extended feature (D3D12DDI_FEATURE_0043_RENDER_PASS, H:4069, versions 1 at 0043 and
// 2 at 0053, H:17978 and H:18119), which the shell does not advertise yet (SLOTS.md). It fails with E_INVALIDARG if
// table_size is not sizeof(D3D12DDI_RENDER_PASS_FUNCS_0053).
HRESULT fill_render_pass(D3D12DDI_RENDER_PASS_FUNCS_0053* table, SIZE_T table_size, const FillInfo* info) noexcept;

// Fills both slots of the Linear Algebra table (table type 29 / 0x1d, Feature 15 v5):
// pfnGetLinearAlgebraMatrixConversionDestinationInfo and pfnConvertLinearAlgebraMatrix.
// Fails with E_INVALIDARG if table is null or table_size is not sizeof(LinearAlgebraDdiTable).
HRESULT fill_linear_algebra(native12::sm610::LinearAlgebraDdiTable* table, SIZE_T table_size,
                            const FillInfo* info) noexcept;

// The owner of a command list, for the shell's own command-list slots (whose first argument is the list, not the
// device): ShellHooks::shell of the device context that created the list. Null for storage that holds no live
// engine-ddi command list: not yet constructed by CreateCommandList, or already destroyed by DestroyCommandList
// (CloseCommandList and ResetCommandList do not end a list). Read-only: it reads the list's record, takes no lock
// and calls nothing, and the shell needs no knowledge of the record's layout. Lifetime: the runtime serializes the
// calls of one command list, so a call made from a slot of that list, or while the shell otherwise knows the list
// is not being created or destroyed, reads a stable record.
void* command_list_shell(D3D12DDI_HCOMMANDLIST list) noexcept;
void report_command_list_error(D3D12DDI_HCOMMANDLIST list,HRESULT hr) noexcept;

// The owner of a ray tracing state object, for the slots whose only handle is the state object (GetShaderIdentifier,
// GetShaderStackSize, GetPipelineStackSize, SetPipelineStackSize): ShellHooks::shell of the device context that
// created it. Null for storage that holds no engine-ddi state object record: not yet constructed by
// CreateStateObject, or already destroyed by DestroyStateObject. A record left inert by a failed create still names
// its device; the slots themselves refuse it. Read-only, as command_list_shell. Lifetime: the caller of those slots
// holds the state object, so its record is neither being created nor destroyed during the call.
void* state_object_shell(D3D12DDI_HSTATEOBJECT_0054 state_object) noexcept;

// ---- Shaders ---------------------------------------------------------------------------------------------------
// Native intake (every create-shader slot): the payload is the bare program with its length in DWORD 1, and
// register-only signature entries. That the buffer holds exactly pShaderCode[1] DWORDs is an INFERENCE from the
// SAL annotation _In_reads_(pShaderCode[1]) on D3D12DDIARG_CREATE_SHADER_0026; no runtime payload has been
// measured. engine-ddi rebuilds the container the engine consumes with shader-container's BuildContainer
// (shader-container/README.md), which reads no further than that length; hull and domain programs take the
// Tessellation signatures, the others Standard. The container lives in engine-ddi's own allocation until
// DestroyShader; the record holds no engine object. A failure is logged and reported through
// report_device_error (E_NOTIMPL for an unsupported program, E_INVALIDARG for a malformed one, E_OUTOFMEMORY).
// CreatePipelineState passes the container bytes to the engine,
// names input elements from the vertex program's input signature and stream-output entries from the last stage
// before rasterization. A gap in a stream-output declaration goes to the engine as an entry with a NULL
// SemanticName, which the pinned r4 engine takes (INTEGRATION.md, "Shaders and pipelines").
// A mesh and an amplification program take the same route through their own slots (DXIL program kinds 13 and 14),
// with their signature entries named from the program's own metadata, because the engine links a mesh pipeline's
// stages by semantic name; CreatePipelineState then builds a subobject stream for the engine's
// ID3D12Device2::CreatePipelineState, the only entry that takes those two stages. 1006 reports a mesh shader tier
// only when the engine's own OPTIONS7 answer does (caps.cpp), so on a Vulkan device without VK_EXT_mesh_shader
// nothing of this is reachable from an application.

// ---- Engine parts of shell-owned MIXED slots ---------------------------------------------------------------------
// Queue (CreateCommandQueue/DestroyCommandQueue are the shell's). The shell creates the WDDM context first. The
// engine queue then binds its VkQueue to that context through the engine's BindQueue service; the cookie is
// the value the shell's BindQueue receives. engine-ddi also creates one engine fence per queue (internal memory)
// for the retirement of step 1 of the release sequence.
struct EngineQueue;
HRESULT create_engine_queue(DeviceContext* context, const BC250_VKD3D_COMMAND_QUEUE_DESC* desc, void* queue_cookie,
                            EngineQueue** out) noexcept;
// Releases the engine queue (its final Release waits for the queue's last submission, engine rule V7), records
// how far the queue's fence got, and then runs the release sequence for work that has retired. The result says
// whether every engine use of the queue has retired:
//   - Retired: the device was not removed, every submission is covered by a successful signal of the queue's
//     retirement fence, and the fence had reached the last signal when the final Release returned.
//   - NotRetired: anything else. engine-ddi then records retirement_lost for the device: heap memory released
//     after this point stays owned for the device's life (the release sequence, step 1). NotRetired depends only
//     on the queue's own fence and state, never on the engine's GetDeviceRemovedReason, which can read healthy.
// Ownership, the same for both results: the EngineQueue is freed before the call returns, and the pointer must
// not be used again. engine-ddi keeps no queue record, only the device's retirement bookkeeping (the queue slot's
// marks and retirement_lost); the engine queue and its fence have been released. Everything the shell owns (its
// WDDM context, its tokens) stays the shell's: after NotRetired the GPU may still be using that context. A null
// queue returns Retired and does nothing.
enum class QueueClose : uint32_t { Retired = 1, NotRetired = 2 };
QueueClose destroy_engine_queue(EngineQueue* queue) noexcept;
// ExecuteCommandLists (the queue table is the shell's). Everything is submitted to the queue's bound context
// before this returns (engine INLINE mode), followed by the signal of the queue's retirement fence. A failure is
// reported through report_device_error and returned. First, when committed render targets, depth-stencil
// resources, or dirty recycled slab suballocations were created since the last call, it submits their
// initialization on the device's private internal DIRECT engine queue and signals init_fence, and this queue
// waits for it on the GPU before executing its own lists (INTEGRATION.md, "Committed render targets").
HRESULT execute_command_lists(EngineQueue* queue, UINT count, const D3D12DDI_HCOMMANDLIST* lists) noexcept;
// Concurrent-queue variant: retains the mode signature for the shell's QueueEngineOps; initializations run on
// the private internal DIRECT queue so no application DIRECT queue is ever borrowed and *needs_exclusive stays
// false.
HRESULT execute_command_lists_mode(EngineQueue* queue, UINT count, const D3D12DDI_HCOMMANDLIST* lists,
                                   bool allow_borrow_direct, bool* needs_exclusive) noexcept;
// Tile mappings. pfnUpdateTileMappings and pfnCopyTileMappings (Q3, Q4) are slots of the shell's queue table, whose
// first argument is the shell's D3D12DDI_HCOMMANDQUEUE: the shell resolves it to the queue's EngineQueue, as for
// ExecuteCommandLists, and passes every other argument of the slot unchanged (INTEGRATION.md, "Tiled resources").
// Each call takes the queue's submission lock, calls the engine queue's UpdateTileMappings or CopyTileMappings (in
// INLINE mode the engine submits the sparse bind on the queue before it returns), then signals the queue's
// retirement fence like execute_command_lists does, and is a retirement point. The resources must be reserved
// resources of the queue's device (resources.cpp); heap is a heap record of that device, and may be null only when
// every range is NULL or SKIP. The heap's memory is what CreateHeapFromMemory imported (RuntimeBacked), so the tiles
// are bound to the runtime allocation. What engine-ddi can check it checks first: a malformed call binds nothing,
// is reported through report_device_error and returns E_INVALIDARG. A failed retirement signal is reported and
// returned. The engine reports nothing: a tile it cannot map (out of the resource's bounds) is logged and dropped,
// as in vkd3d-proton.
HRESULT update_tile_mappings(EngineQueue* queue, D3D12DDI_HRESOURCE resource, UINT region_count,
                             const D3D12DDI_TILED_RESOURCE_COORDINATE* region_starts,
                             const D3D12DDI_TILE_REGION_SIZE* region_sizes, D3D12DDI_HHEAP heap, UINT range_count,
                             const D3D12DDI_TILE_RANGE_FLAGS* range_flags, const UINT* heap_range_starts,
                             const UINT* range_tile_counts, D3D12DDI_TILE_MAPPING_FLAGS flags) noexcept;
HRESULT copy_tile_mappings(EngineQueue* queue, D3D12DDI_HRESOURCE dst, const D3D12DDI_TILED_RESOURCE_COORDINATE* dst_start,
                           D3D12DDI_HRESOURCE src, const D3D12DDI_TILED_RESOURCE_COORDINATE* src_start,
                           const D3D12DDI_TILE_REGION_SIZE* size, D3D12DDI_TILE_MAPPING_FLAGS flags) noexcept;
// A direct source must be a linear surface created here. For a windowed Blt it must also be a primary.
// A shared create needs the copy's present context for that Blt. Other present forms retain
// their direct answer. When a shadow primary is active and the present has no destination resource
// (DirectFlip or DWM redirected/composed Flip), records the shadow-to-linear copy onto list and sets
// *added_gpu_work true; a destination Blt (windowed_blt && has_destination) declines to present_copy.
// On refusal *allocation is zero.
HRESULT present_allocation(DeviceContext* context, D3D12DDI_HCOMMANDLIST list, D3D12DDI_HRESOURCE resource,
                           bool windowed_blt, bool has_destination, D3DKMT_HANDLE* allocation,
                           bool* added_gpu_work) noexcept;
// A Blt destination can be a primary, a shared create or a surface this device opened
// (ResourceKind::Opened). The runtime named it and owns it for the call; nothing of its lifetime is ours, so this
// form must never be used for the destroy's owner scope. Before BD-075 no opened resource could exist and the two
// questions had one answer; giving the destination the stricter answer turned a legal Present into a removed
// device at stage 4 (BD-075 review, 2026-10-06).
HRESULT present_destination_allocation(DeviceContext* context, D3D12DDI_HRESOURCE resource,
                                       D3DKMT_HANDLE* allocation) noexcept;
// Owner scope target for pfnDestroyHeapAndResource (d3cc07b7): resolves the allocation handle and shell cookie
// for either a created linear surface (Committed + linear) or an adopted opened heap/resource (Backing::adopted).
// Inspects both heap and resource handles so heap-only opens (OpenExistingHeapFromAddress) and placed resources
// on adopted heaps authorize the exact shell record (by cookie) on the destroy call that releases the backing.
// Returns S_OK when an owner-scoped allocation is resolved, S_FALSE when neither handle names one, and
// E_INVALIDARG when context or an output pointer is null.
HRESULT destroy_owner_allocation(DeviceContext* context, D3D12DDI_HHEAP heap, D3D12DDI_HRESOURCE resource,
                                 D3DKMT_HANDLE* allocation, void** cookie) noexcept;
// BD-133: the Present source that present_allocation refuses - an ordinary texture of this device, which is what
// a D3D9On12 back buffer is. The DDI "copies content from source allocations to a primary surface"
// (ref\ddi-display\d3d12umddi.md:14693) and the runtime hands pfnPresent a command list that it closes and
// executes immediately afterwards, so this records that copy on that list and answers with the allocation of its
// destination: a linear surface of the admitted kind from this source resource's pool (internal.h,
// PresentCopySurface), released with the resource.
//   The surface: the first of the pool that present_copy_choose finds reusable with pick.present_cpu (its last copy
// completed and its last reader retired, present-copy-sync.h); else a new one, while the source has fewer than
// kPresentCopySurfacesPerSource and the device's copy surfaces stay within kPresentCopyDeviceBytes. pick.prepare then
// gives it its completion fence, and only after that is anything recorded.
//   What it records on the list, in this order: a barrier pair that moves the source from COMMON to COPY_SOURCE
// and the destination from COMMON to COPY_DEST, one CopyResource of the whole surface, and the opposite barrier
// pair, so the state of both resources is what it was when the list ends. A presented back buffer is in
// D3D12_RESOURCE_STATE_PRESENT, which is COMMON (value 0), by the runtime's own rule.
//   S_OK, *slot and *allocation set: the copy is recorded and the caller must take the ticket on *slot and report
// AddedGpuWork. E_INVALIDARG with *allocation 0: the source is a shape no linear surface exists for (present-copy.h,
// PresentCopy), and one line names which. E_OUTOFMEMORY: no surface is reusable and the pool or the device budget
// is full, or the memory request failed; DXGI_ERROR_DEVICE_REMOVED: a fence read UINT64_MAX. In every failure
// nothing is recorded and no surface is named, and one line says which.
//   list must be a command list of this device, open for recording. Only RuntimeBacked mode has LB7A surface
// memory at all; the engine-private test mode answers E_INVALIDARG.
HRESULT present_copy_allocation(DeviceContext* context, D3D12DDI_HCOMMANDLIST list, D3D12DDI_HRESOURCE resource,
                                const native12::PresentCopyPick& pick, native12::PresentCopySlot** slot,
                                D3DKMT_HANDLE* allocation) noexcept;
// BD-133: the ticket record of list (CommandListRecord::present_copy, present-copy-sync.h), for pfnPresent, which
// sets it, and ExecuteCommandLists, which takes it. S_OK, or E_INVALIDARG for a handle that is no command list of
// this device (the execute itself refuses such a handle as well).
HRESULT present_copy_list_mark(DeviceContext* context, D3D12DDI_HCOMMANDLIST list,
                               native12::PresentCopyListMark** mark) noexcept;
// BD-133: the synchronization records of the copy surfaces of a source resource, for its destroy (the shell proves
// them idle before the engine releases them). S_OK with *count of them, at most capacity; S_FALSE and 0 when it has
// none; E_INVALIDARG for a handle that is no resource of this device.
HRESULT present_copy_slots(DeviceContext* context, D3D12DDI_HRESOURCE resource, native12::PresentCopySlot** slots,
                           unsigned capacity, unsigned* count) noexcept;
// BD-133: the LB7A format of the copy surfaces of a source resource (PresentCopySurface::d3dddi). S_OK and *lb7a set
// when present_copy_allocation made one for it, S_FALSE and 0 when it has none, E_INVALIDARG for a handle that is no
// resource of this device. The shell reads it for the format line of a copied present.
HRESULT present_copy_surface_format(DeviceContext* context, D3D12DDI_HRESOURCE resource, uint32_t* lb7a) noexcept;
// BD-133: the formats of a Present destination as far as this device knows them: its DXGI format and the LB7A format
// of the row of that format (present-copy.h, present_copy_format), 0 when no row has it. An opened destination's
// allocation was described by its creator, so the LB7A value is the row's, not a read of the allocation. S_OK, or
// E_INVALIDARG for a handle that is no resource of this device.
HRESULT present_destination_format(DeviceContext* context, D3D12DDI_HRESOURCE resource, uint32_t* dxgi,
                                   uint32_t* lb7a) noexcept;
// BD-133: how many presents this process has served by copying the source, how many copy surfaces it has created,
// and how many presents reused a surface. Read for a report, never for a decision.
uint64_t present_copies() noexcept;
uint64_t present_copy_surfaces() noexcept;
uint64_t present_copy_reuses() noexcept;
// BD-075: how many creates this process has turned into a shared linear surface after the runtime refused the
// ordinary allocation shape. The named risk of that retry is that it fires on an ordinary committed texture, so
// the count is kept whatever the trace switches say and every retry also names itself through log_refusal.
uint64_t shared_surface_retries() noexcept;
// MakeResident and Evict (the slots are the shell's): the kernel allocation behind one object of the
// D3D12DDI_HANDLE_AND_TYPE list, whose Handle is the object's pDrvPrivate (INFERENCE: no runtime list has been
// logged). *allocation is 0 unless S_OK.
//   - D3D12DDI_HT_HEAP, D3D12DDI_HT_0012_RESOURCE (committed or placed) of this device: S_OK and the allocation of
//     the heap memory the object lives in; a placed resource gives its heap's allocation, so a placed resource and
//     its heap give the same handle, which the shell drops as a duplicate. S_FALSE for such an object without a
//     runtime allocation (EnginePrivateTest memory, harness only), and for a reserved resource: it has no memory of
//     its own, and the heaps its tiles are mapped from are made resident as heaps.
//   - D3D12DDI_HT_DESCRIPTOR_HEAP, D3D12DDI_HT_QUERY_HEAP of this device: S_FALSE. Their memory is engine-internal
//     and always resident; there is nothing to make resident or evict.
//   - Any other type, a record of another type or of another device, a destroyed object, a resource without heap
//     memory: E_INVALIDARG. Nothing is reported through report_device_error; the shell decides.
// Lifetime: it takes no lock and reads only what is fixed at creation (the record's tag and device, the heap
// memory it holds a reference to). The caller must keep the object alive for the call, as the runtime does for
// the objects of a MakeResident or Evict call. The handle stays valid while the object lives; the allocation
// itself is freed only through free_memory, after the last user of the heap memory has gone and retired.
HRESULT object_allocation(DeviceContext* context, D3D12DDI_HANDLE_AND_TYPE object, D3DKMT_HANDLE* allocation) noexcept;

// OfferResources / ReclaimResources resolver: behaves like object_allocation except that suballocated slab children
// return S_FALSE (allocation 0) so offering one child can never discard live siblings sharing the same slab.
HRESULT object_offer_allocation(DeviceContext* context, D3D12DDI_HANDLE_AND_TYPE object,
                                D3DKMT_HANDLE* allocation) noexcept;

// Transactional residency resolution for MakeResident / Evict: resolves both regular objects (deduplicated KMT
// handles) and slab-suballocated children (forwarding MakeResident when a slab is not yet synchronously resident,
// eliding synchronously resident slabs, forwarding Evict on 1->0 transitions, and rolling back cleanly on failure).
// out_allocations has room for one handle per object (out_capacity >= count, or E_INVALIDARG): the kernel list is never
// longer than that. A prepare_* that fails has changed nothing, and it has no finish_*.
struct ResidencyPlan {
    uint32_t kernel_count;                      // unique D3DKMT_HANDLE entries written to out_allocations
    void* token;                                // opaque transaction token (null if no kernel call needed); pass to finish_*
    bool shared_slab;                           // a slab is among the entries: it also holds content of objects that the
                                                // batch does not name, so NotWrittenTo must not reach the kernel
};
HRESULT prepare_residency_make(DeviceContext* context, UINT count, const D3D12DDI_HANDLE_AND_TYPE* objects,
                               D3D12DDI_HRTPAGINGQUEUE queue, D3DKMT_HANDLE* out_allocations,
                               UINT out_capacity, ResidencyPlan* out_plan) noexcept;
void finish_residency_make(DeviceContext* context, void* token, HRESULT hr,
                           D3D12DDI_HRTPAGINGQUEUE queue, uint64_t paging_fence) noexcept;
HRESULT prepare_residency_evict(DeviceContext* context, UINT count, const D3D12DDI_HANDLE_AND_TYPE* objects,
                                D3DKMT_HANDLE* out_allocations, UINT out_capacity,
                                ResidencyPlan* out_plan) noexcept;
void finish_residency_evict(DeviceContext* context, void* token, HRESULT hr) noexcept;

// Debug allocation info (D91, pfnGetDebugAllocationInfo, the slot is the shell's): the GPU VA ranges and kernel
// allocations behind one object of D3D12DDI_HANDLE_AND_TYPE. Read-only, with the same lifetime contract as
// object_allocation (for command pools with deferred replay enabled, waits quietly for pending replay entries of
// that pool before querying live tagged allocations):
//   - D3D12DDI_HT_HEAP: KMT allocation and full backing GPU VA range [gpu_va, gpu_va + byte_size) when imported.
//   - D3D12DDI_HT_0012_RESOURCE:
//       * Committed / Opened: KMT allocation and full backing GPU VA range when imported.
//       * Placed: VA subrange [gpu_va + offset, gpu_va + offset + clamped_size) only (kmt_count = 0; the backing
//         heap owns and reports the KM allocation).
//       * Reserved: captured GPU VA reservations (or GetGPUVirtualAddress() fallback for reserved buffers when
//         no capture hook is installed, or mapped fallback VA for non-sparse reserved texture formats); always
//         kmt_count = 0. Returns S_FALSE if no VA range was captured or queried.
//   - D3D12DDI_HT_DESCRIPTOR_HEAP: captured internal KMT allocations and VA ranges for shader-visible descriptor
//     heaps (up to kMaxCapturedAllocations entries); CPU-only heaps capture none and return S_FALSE.
//   - D3D12DDI_HT_QUERY_HEAP: captured internal KMT allocations and VA ranges (up to kMaxCapturedAllocations
//     entries); returns S_FALSE when none were captured (e.g. offline tests with no capture hook).
//   - D3D12DDI_HT_0040_COMMAND_POOL / D3D12DDI_HT_COMMAND_ALLOCATOR: live internal KMT allocations and VA ranges
//     tagged to the command pool (up to kMaxDebugAllocations entries); returns S_FALSE when none are live or no
//     allocation tag hook is installed.
//   - Any other handle type: leaves *out zeroed and returns S_FALSE.
//   - Invalid/null/poisoned/mismatched-device heap, resource, descriptor heap, query heap, or command pool record,
//     or null context/out: returns E_INVALIDARG.
// Never mutates object state, never calls report_device_error, and never removes the device.
struct DebugVaAllocation {
    D3DGPU_VIRTUAL_ADDRESS start = 0;
    D3DGPU_VIRTUAL_ADDRESS end = 0;
};
struct DebugKmtAllocation {
    D3DKMT_HANDLE allocation = 0;
    uint32_t reserved = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
};
struct ObjectDebugAllocationInfo {
    uint32_t va_count = 0;
    uint32_t kmt_count = 0;
    DebugVaAllocation va[kMaxDebugAllocations]{};
    DebugKmtAllocation kmt[kMaxDebugAllocations]{};
};
HRESULT object_debug_allocation_info(DeviceContext* context, D3D12DDI_HANDLE_AND_TYPE object,
                                     ObjectDebugAllocationInfo* out) noexcept;

// ---- Capabilities --------------------------------------------------------------------------------------------------
// GetCaps arrives before any device (M768: OpenAdapter12, GetCaps 1074, GetCaps 1007, GetSupportedVersions), so
// its answers come from engine ABI 1.2 QueryAdapterCaps (V11): the engine's CheckFeatureSupport answers for the
// device CreateDevice(info) would make, under the same policy, with no VkDevice. There is no temporary engine
// device and no caps structure of engine-ddi's own: AdapterCaps holds the engine's answers of one batch.
class AdapterCaps;
// Asks the engine once, one QueryAdapterCaps batch (one VkInstance), for the D3D12_FEATURE_* answers build_caps
// maps. info must be the create info the shell will pass to CreateDevice (INLINE queue mode, its Services and
// MinimumFeatureLevel), because admission and policy depend on it. Needs funcs from GetFuncs(1.2) with
// QueryAdapterCaps set, otherwise E_INVALIDARG. Returns the engine's failure when the engine refuses info or a
// required feature is unanswered (INTEGRATION.md lists which); *out is null then.
HRESULT query_adapter_caps(const BC250_VKD3D_ENGINE_FUNCS* funcs, const BC250_VKD3D_DEVICE_CREATE_INFO* info,
                           AdapterCaps** out) noexcept;
void free_adapter_caps(AdapterCaps* caps) noexcept;
// Answers one GetCaps call from the engine's answers or a documented constant (INTEGRATION.md, "GetCaps").
// ddi_version is the build version whose payload layouts the caller expects; this revision knows 92 to 94
// (D3D12DDI_BUILD_VERSION_0092 to _0094); type 1079 needs 93 or later. It writes only when DataSize is the exact
// payload size of the type, never a prefix; a wrong size or a bad pInfo is E_INVALIDARG with nothing written, and a type it does not
// answer is E_NOTIMPL. Both are logged with the type and the size. Thread-safe: it only reads caps.
// caps may be null for a type that caps_type_reads_engine does not name: that answer is a constant of the shell.
// A type that reads the engine gets E_INVALIDARG with null caps.
HRESULT build_caps(const AdapterCaps* caps, uint32_t ddi_version, const D3D12DDIARG_GETCAPS* request) noexcept;
// Whether build_caps answers the type from the engine's answers (AdapterCaps). The other types, the unknown ones
// included, do not depend on the engine, so a caller need not query the engine for them and a failed engine query
// must not decide their answer (BD-331).
bool caps_type_reads_engine(UINT type) noexcept;

// Whether this adapter's render pass table may be published: the same answer 1006 RenderPassTier reports, which is
// the engine's own OPTIONS5 answer (the pinned engine says tier 0, "Currently not supported", although it
// implements both calls). The shell asks before it advertises D3D12DDI_FEATURE_0043_RENDER_PASS and before it
// fills D3D12DDI_TABLE_TYPE_0043_RENDER_PASS, so the cap and the table can never disagree. False for null caps.
// Thread-safe: it only reads caps.
bool render_pass_supported(const AdapterCaps* caps) noexcept;

// Whether this adapter advertises Linear Algebra Tier 1.0 (Feature 15 v5 and table 29) at ddi_version.
// True only when report_linear_algebra is enabled, the engine provides ABI 1.17 conversion entry points,
// SM 6.10 is listed at ddi_version, the engine reports Tier 1.0, and its 0x45b/0x45a capabilities pass
// validation. False for null caps. Thread-safe: it only reads caps.
bool linear_algebra_supported(const AdapterCaps* caps, uint32_t ddi_version) noexcept;

// Memory architecture policy of GetCaps 1002 (INTEGRATION.md, "Memory architecture policy"). Whether the GPU's
// accesses to system memory are I/O coherent is host and kernel-driver policy the engine cannot see; so may be UMA,
// CacheCoherent and the serialization tiers. The shell states that policy per adapter, field by field: Default
// keeps the answer build_caps gives without a policy, anything else is the explicit answer. A policy with `size`
// set and every other byte zero is all Default.
enum class PolicyBool : uint32_t { Default = 0, False = 1, True = 2 };
struct PolicyTier {
    uint32_t set;                               // 0: Default, and value must be 0; 1: value is the answer
    uint32_t value;                             // a value of the field's DDI enum at 0092 (H:6793-6804)
};
struct MemoryArchitecturePolicy {
    uint32_t size;                              // sizeof(MemoryArchitecturePolicy)
    PolicyBool uma;                             // D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041::UMA
    PolicyBool cache_coherent;                  // ::CacheCoherent
    PolicyBool io_coherent;                     // ::IOCoherent
    PolicyTier heap_serialization_tier;         // ::HeapSerializationTier, D3D12DDI_HEAP_SERIALIZATION_TIER_0041
    PolicyTier resource_serialization_tier;     // ::ResourceSerializationTier, D3D12DDI_RESOURCE_SERIALIZATION_TIER_0041
};
// Replaces caps's memory architecture policy; build_caps applies it to type 1002 and to nothing else. Call it after
// query_adapter_caps and before the first GetCaps: it writes caps, so it must not run concurrently with build_caps.
// E_INVALIDARG, with the policy held before kept, for a null argument, a size other than
// sizeof(MemoryArchitecturePolicy), a PolicyBool or PolicyTier::set out of range, a Default tier with a non-zero
// value, a tier the 0092 header does not define, or a resulting 1002 answer (every Default resolved against the
// engine's answers) that the specification calls contradictory: CacheCoherent without UMA, heap serialization
// tier 1 without resource serialization tier 2. Logged like build_caps's refusals.
HRESULT set_memory_architecture_policy(AdapterCaps* caps, const MemoryArchitecturePolicy* policy) noexcept;

// Reporting is ON by default: type 1006 answers RaytracingTier 1_1 when the engine's own answer is 1_1 or
// higher, and NOT_SUPPORTED otherwise; the engine's answer is never raised. Call this with `report` false to
// take the whole answer back to NOT_SUPPORTED, which the shell does for the experiment raytracing-tier-off.
// Two known gaps the tier promises and engine-ddi does not yet keep: an existing collection imported with an
// export list is refused (E_NOTIMPL, until an engine with the fix of its deferred import loop is pinned;
// importing a whole collection works), and the runtime's own state object description is unmeasured. Indirect
// ray dispatch traces every record up to the count only on an engine with the fork's fix, which is the pinned
// one (vkd3d-proton upstream traces the first record alone and nothing with a count buffer).
// Same calling rule as set_memory_architecture_policy. E_INVALIDARG for a null caps.
HRESULT set_raytracing_tier_reporting(AdapterCaps* caps, bool report) noexcept;

// Raytracing tier 1.2, shader model 6.9, and shader model 6.10, off in the library. The shell turns them on, and
// only a lab-flavour shell has an off switch, the experiment raytracing-tier12-off. With `report` true, 1012 lists
// 6_9 at DDI 0094+ and 6_10 release (0x000600A5) at DDI 0120+ when the engine answers them and its WaveOps,
// Int64ShaderOps and Native16BitShaderOpsSupported are all TRUE, and 1006 answers 1_2 when, in addition, the
// engine's tier is 1_2 and raytracing reporting is on. Below DDI 0120, 6_10 clamps to 6_9. At 92 and 93 the answers
// are 6_8 and 1_1 at most. With `report` false the answers are 6_8 and 1_1 at most.
// E_INVALIDARG for a null caps. Same calling rule as set_memory_architecture_policy.
HRESULT set_raytracing_tier12_reporting(AdapterCaps* caps, bool report) noexcept;

// The shader model build_caps reports (1012, and 1091 for 6_8 and higher) is the engine's answer to SHADER_MODEL
// asked with 6_10 (0x6a), clamped to a ceiling that is 6_10 by default. 6_9 and 6_10 are reported only under
// set_raytracing_tier12_reporting; else the answer is 6_8 at most. This lowers the ceiling, for the setting
// ShaderModelLimit (shader-model-limit.h); the engine's answer is never raised. A feature whose programs need a newer
// model than the reported one is then not reported either: INTEGRATION.md has the list. E_INVALIDARG for a null caps or
// a ceiling that is not a release model from 5_1 to 6_10. Same calling rule as set_memory_architecture_policy.
HRESULT set_shader_model_ceiling(AdapterCaps* caps, D3D_SHADER_MODEL ceiling) noexcept;

// Linear Algebra tier reporting for GetCaps 0x456 (1110), off until the shell publishes extended feature 15
// (_0115_2+) and table 29 (0x1d). When `report` is false, 0x456 always reports NOT_SUPPORTED (0). When
// `report` is true, 0x456 forwards TIER_1_0 (0x10) only when SM 6.10 is listed at the negotiated build version and
// the engine reports TIER_1_0 for the GPU. A GPU whose engine answer is NOT_SUPPORTED keeps the tier at 0.
// No production code calls this switch yet. It is the staged switch of the reporting: the shell turns it on in the
// work that publishes the feature and the table, and the host tests drive it with both answers until then.
// Same calling rule as set_memory_architecture_policy. E_INVALIDARG for a null caps.
HRESULT set_linear_algebra_reporting(AdapterCaps* caps, bool report) noexcept;

// Subtractive DX12 Ultimate bisect controls (all default ON; reporting still requires genuine engine/hardware support).
// Same calling rule as set_memory_architecture_policy. E_INVALIDARG for a null caps.
HRESULT set_vrs_reporting(AdapterCaps* caps, bool report) noexcept;
HRESULT set_sampler_feedback_reporting(AdapterCaps* caps, bool report) noexcept;
HRESULT set_feature_level_12_2_reporting(AdapterCaps* caps, bool report) noexcept;
// BD-506: enables GetCaps 1071 (D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS) when the engine serves ABI 1.15
// and hosted RADV reports calibrated history buffer support for the adapter's IP. Default false.
HRESULT set_batched_markers_supported(AdapterCaps* caps, bool supported) noexcept;

// Copies the adapter's device-dependent surface layout table (built by query_adapter_caps from
// BC250_VKD3D_FEATURE_SURFACE_EQUATIONS, engine ABI 1.12, V16, BD-430) into context so that
// CheckResourceAllocationInfo and CheckSubresourceInfo answer with the layouts and swizzle patterns reported by
// GetCaps 1060 and 1061. Call after create_device_context and before the first resource DDI. S_OK when caps has
// no equations (the table stays empty); E_INVALIDARG for a null context or caps; E_OUTOFMEMORY on allocation failure.
HRESULT set_surface_layouts(DeviceContext* context, const AdapterCaps* caps) noexcept;

// ---- Private storage records ------------------------------------------------------------------------------------
// Every engine-ddi object starts with this header, constructed in the runtime-owned storage. Destroy releases
// what the record holds (or hands heap memory to the release sequence) and sets `tag` to Poisoned. The storage
// itself is never freed, because the runtime owns it.
enum class Tag : uint32_t {
    None = 0, Poisoned = 0xDEADDEADu,
    Heap = 0x31504845u, Resource = 0x31534552u, DescriptorHeap = 0x31484344u, RootSignature = 0x31475352u,
    Shader = 0x31524853u, ElementLayout = 0x31594C45u, StateBlend = 0x31444C42u, StateDepth = 0x31505444u,
    StateRaster = 0x31535352u, PipelineState = 0x314F5350u, CommandPool = 0x314C4F50u,
    CommandRecorder = 0x31434552u, CommandList = 0x3154534Cu, QueryHeap = 0x31485951u,
    CommandSignature = 0x31474953u, StateObject = 0x314A4253u, PipelineLibrary = 0x31424C50u,
};
struct RecordHeader {
    Tag tag;
    uint32_t flags;
    IUnknown* engine;                           // one reference, or null for records without an engine object
    DeviceContext* device;                      // creating device; use through another device is refused
};
static_assert(sizeof(RecordHeader) == 8 + 2 * sizeof(void*), "RecordHeader layout (24 bytes on x64, 16 on x86)");

} // namespace engine_ddi
