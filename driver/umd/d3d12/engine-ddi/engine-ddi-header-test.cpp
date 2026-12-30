// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Compile gate for engine-ddi.h: self-contained, /W4 /WX clean next to the shell headers, record tags unique,
// boundary revision and the layouts of the structs the shell fills.
#include "engine-ddi.h"
#include "cross-adapter.h"
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <type_traits>

namespace {
constexpr engine_ddi::Tag kTags[] = {
    engine_ddi::Tag::Heap, engine_ddi::Tag::Resource, engine_ddi::Tag::DescriptorHeap,
    engine_ddi::Tag::RootSignature, engine_ddi::Tag::Shader, engine_ddi::Tag::ElementLayout,
    engine_ddi::Tag::StateBlend, engine_ddi::Tag::StateDepth, engine_ddi::Tag::StateRaster,
    engine_ddi::Tag::PipelineState, engine_ddi::Tag::CommandPool, engine_ddi::Tag::CommandRecorder,
    engine_ddi::Tag::CommandList, engine_ddi::Tag::QueryHeap, engine_ddi::Tag::CommandSignature,
    engine_ddi::Tag::StateObject, engine_ddi::Tag::PipelineLibrary,
};
constexpr bool tags_unique() {
    for (size_t i = 0; i < std::size(kTags); ++i) {
        if (kTags[i] == engine_ddi::Tag::None || kTags[i] == engine_ddi::Tag::Poisoned) return false;
        for (size_t j = i + 1; j < std::size(kTags); ++j)
            if (kTags[i] == kTags[j]) return false;
    }
    return true;
}
static_assert(engine_ddi::kBoundaryRevision == 5, "boundary r5");
static_assert(tags_unique(), "record tags must be unique and distinct from None/Poisoned");
static_assert(sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0088) == 122 * sizeof(void*), "core table 0088 (976 bytes on x64)");
static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092) == 70 * sizeof(void*), "command list table 0092 (560 on x64)");
static_assert(alignof(engine_ddi::RecordHeader) == alignof(void*), "record header alignment");

// Structs that cross the boundary: no implicit padding in the parts the shell fills on x64, x64 and x86 sizes pinned.
// The x86 build (the WoW64 shell) has 4-byte pointers and handles, so MemoryRequest and AdoptRequest get 4 bytes of
// padding before their first uint64_t there; engine-ddi is linked into the shell, so both sides of these structs are
// always one compiler's view of them.
static_assert(std::is_standard_layout_v<engine_ddi::MemoryRequest>, "MemoryRequest layout");
static_assert(engine_ddi::kMemoryDedicated == 0x1u && engine_ddi::kMemoryPrimary == 0x2u &&
                  engine_ddi::kMemoryLinearSurface == 0x4u && engine_ddi::kMemoryShareable == 0x8u &&
                  engine_ddi::kMemoryEngineLayout == 0x10u && engine_ddi::kMemoryCpuVisible == 0x20u &&
                  engine_ddi::kMemoryCrossAdapter == 0x40u,
              "MemoryRequestFlags bits must be distinct");
static_assert(std::is_standard_layout_v<engine_ddi::ImportedMemory>, "ImportedMemory layout");
static_assert(std::is_standard_layout_v<engine_ddi::ShellHooks>, "ShellHooks layout");
#ifdef _WIN64
static_assert(sizeof(engine_ddi::MemoryRequest) == 88 &&
                  offsetof(engine_ddi::MemoryRequest, surface_row_pitch) == 56 &&
                  offsetof(engine_ddi::MemoryRequest, surface_layout_size) == 64 &&
                  offsetof(engine_ddi::MemoryRequest, engine_layout_record) == 72 &&
                  offsetof(engine_ddi::MemoryRequest, engine_layout_bytes) == 80 &&
                  offsetof(engine_ddi::MemoryRequest, reserved3) == 84,
              "MemoryRequest size (r5: linear surface + engine-layout record)");
#else
static_assert(sizeof(engine_ddi::MemoryRequest) == 80 &&
                  offsetof(engine_ddi::MemoryRequest, surface_row_pitch) == 48 &&
                  offsetof(engine_ddi::MemoryRequest, surface_layout_size) == 56 &&
                  offsetof(engine_ddi::MemoryRequest, engine_layout_record) == 64 &&
                  offsetof(engine_ddi::MemoryRequest, engine_layout_bytes) == 68 &&
                  offsetof(engine_ddi::MemoryRequest, reserved3) == 72,
              "MemoryRequest x86 size (r5: linear surface + engine-layout record)");
#endif
static_assert(offsetof(engine_ddi::ImportedMemory, gpu_va) == 32, "ImportedMemory.gpu_va offset");
static_assert(sizeof(engine_ddi::ImportedMemory) == 48, "ImportedMemory size");
static_assert(sizeof(engine_ddi::ShellHooks) == (sizeof(void*) == 8 ? 72 : 36),
              "ShellHooks size (r5: adopt_memory): a uint32_t and eight pointers");
// r5 (BD-075): the open half of a shared surface. AdoptRequest is the shell's side of pfnOpenHeapAndResource and
// carries the handle the runtime opened, never a size to allocate.
static_assert(std::is_standard_layout_v<engine_ddi::AdoptRequest>, "AdoptRequest layout");
static_assert(sizeof(engine_ddi::AdoptRequest) == 40 &&
                  offsetof(engine_ddi::AdoptRequest, allocation) == 8 + sizeof(void*) &&
                  offsetof(engine_ddi::AdoptRequest, byte_size) == 24 &&
                  offsetof(engine_ddi::AdoptRequest, alignment) == 32,
              "AdoptRequest size (r5: the shared open)");
static_assert(std::is_same_v<decltype(engine_ddi::ShellHooks::adopt_memory),
                             HRESULT (APIENTRY*)(void*, const engine_ddi::AdoptRequest*,
                                                 engine_ddi::ImportedMemory*)>, "adopt_memory");
static_assert(std::is_same_v<decltype(engine_ddi::AdoptRequest::allocation), D3DKMT_HANDLE>, "adopted handle");
// The refusal that asks the shell to retry a create as a shared surface never leaves the DDI as itself: the
// runtime admits only out of memory and device removal from a create or an open.
static_assert(engine_ddi::admitted_create_failure(engine_ddi::kShareRequired) == E_OUTOFMEMORY,
              "kShareRequired is clamped at the DDI");

// r2: free_memory returns HRESULT. r3: the adapter caps path takes the engine's function table (ABI 1.2) and the
// create info of the device to come; build_caps answers from what that query returned.
static_assert(std::is_same_v<decltype(engine_ddi::ShellHooks::free_memory),
                             HRESULT (APIENTRY*)(void*, const engine_ddi::ImportedMemory*)>, "free_memory");
static_assert(std::is_same_v<decltype(&engine_ddi::query_adapter_caps),
                             HRESULT (*)(const BC250_VKD3D_ENGINE_FUNCS*, const BC250_VKD3D_DEVICE_CREATE_INFO*,
                                         engine_ddi::AdapterCaps**) noexcept>,
              "query_adapter_caps");
static_assert(std::is_same_v<decltype(&engine_ddi::free_adapter_caps), void (*)(engine_ddi::AdapterCaps*) noexcept>,
              "free_adapter_caps");
static_assert(std::is_same_v<decltype(&engine_ddi::build_caps),
                             HRESULT (*)(const engine_ddi::AdapterCaps*, uint32_t, const D3D12DDIARG_GETCAPS*) noexcept>,
              "build_caps");
// Added within r3, additively: the shell's memory architecture policy of GetCaps 1002. A zero-initialized policy is
// all Default; the struct the shell fills has no implicit padding.
static_assert(std::is_same_v<decltype(&engine_ddi::set_memory_architecture_policy),
                             HRESULT (*)(engine_ddi::AdapterCaps*, const engine_ddi::MemoryArchitecturePolicy*) noexcept>,
              "set_memory_architecture_policy");
static_assert(std::is_same_v<std::underlying_type_t<engine_ddi::PolicyBool>, uint32_t> &&
                  static_cast<uint32_t>(engine_ddi::PolicyBool::Default) == 0 &&
                  static_cast<uint32_t>(engine_ddi::PolicyBool::False) == 1 &&
                  static_cast<uint32_t>(engine_ddi::PolicyBool::True) == 2,
              "PolicyBool values");
static_assert(std::is_standard_layout_v<engine_ddi::MemoryArchitecturePolicy> &&
                  std::is_trivially_copyable_v<engine_ddi::MemoryArchitecturePolicy>,
              "MemoryArchitecturePolicy layout");
static_assert(sizeof(engine_ddi::PolicyTier) == 8 && sizeof(engine_ddi::MemoryArchitecturePolicy) == 32 &&
                  offsetof(engine_ddi::MemoryArchitecturePolicy, heap_serialization_tier) == 16 &&
                  offsetof(engine_ddi::MemoryArchitecturePolicy, resource_serialization_tier) == 24,
              "MemoryArchitecturePolicy size and offsets");
static_assert(sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041) == 20 && D3D12DDI_HEAP_SERIALIZATION_TIER_0041_1 == 1 &&
                  D3D12DDI_RESOURCE_SERIALIZATION_TIER_0041_2 == 2,
              "GetCaps 1002 payload and the highest tiers at 0092");
// Added within r4, additively: the retire hand-off policy. Four uint32_t, no padding.
static_assert(std::is_same_v<decltype(&engine_ddi::set_retire_policy),
                             HRESULT (*)(engine_ddi::DeviceContext*, const engine_ddi::RetirePolicy*) noexcept>,
              "set_retire_policy");
static_assert(std::is_same_v<decltype(&engine_ddi::set_residency_evict_hook),
                             HRESULT (*)(engine_ddi::DeviceContext*, engine_ddi::ResidencyEvictHook, void*) noexcept>,
              "set_residency_evict_hook");
static_assert(std::is_standard_layout_v<engine_ddi::RetirePolicy> && sizeof(engine_ddi::RetirePolicy) == 16 &&
                  offsetof(engine_ddi::RetirePolicy, age_bound_ms) == 12,
              "RetirePolicy size and offsets");
// Added within r4, additively: the two-phase release policy. Two uint32_t, no padding.
static_assert(std::is_same_v<decltype(&engine_ddi::set_release_policy),
                             HRESULT (*)(engine_ddi::DeviceContext*, const engine_ddi::ReleasePolicy*) noexcept>,
              "set_release_policy");
static_assert(std::is_standard_layout_v<engine_ddi::ReleasePolicy> && sizeof(engine_ddi::ReleasePolicy) == 8 &&
                  offsetof(engine_ddi::ReleasePolicy, two_phase) == 4,
              "ReleasePolicy size and offsets");
// Added within r5, additively (BD-373): the device identity of the ENGINE LAYOUT open. A uint32_t and two 16-byte
// UUIDs, no padding.
static_assert(std::is_same_v<decltype(&engine_ddi::set_device_identity),
                             HRESULT (*)(engine_ddi::DeviceContext*, const engine_ddi::DeviceIdentity*) noexcept>,
              "set_device_identity");
static_assert(std::is_standard_layout_v<engine_ddi::DeviceIdentity> && sizeof(engine_ddi::DeviceIdentity) == 36 &&
                  offsetof(engine_ddi::DeviceIdentity, device_uuid) == 4 &&
                  offsetof(engine_ddi::DeviceIdentity, driver_uuid) == 20,
              "DeviceIdentity size and offsets");
// Added within r4, additively: deferred command-list replay. Four uint32_t, then four pointers (log: replay-hitch).
static_assert(std::is_same_v<decltype(&engine_ddi::set_replay_policy),
                             HRESULT (*)(engine_ddi::DeviceContext*, const engine_ddi::ReplayPolicy*) noexcept>,
              "set_replay_policy");
static_assert(std::is_same_v<decltype(&engine_ddi::set_replay_inline_threshold),
                             HRESULT (*)(engine_ddi::DeviceContext*, uint32_t) noexcept>,
              "set_replay_inline_threshold");
static_assert(engine_ddi::kDefaultAdaptiveReplayInlineOps == 384u &&
                  engine_ddi::kDefaultAdaptiveReplayInlineOps <= engine_ddi::kMaxAdaptiveReplayInlineOps,
              "adaptive replay inline threshold defaults");
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
static_assert(std::is_same_v<decltype(&engine_ddi::set_null_draw_ceiling),
                             HRESULT (*)(engine_ddi::DeviceContext*, bool) noexcept>,
              "set_null_draw_ceiling (lab only)");
#endif
static_assert(std::is_same_v<decltype(&engine_ddi::set_shadow_primary),
                             HRESULT (*)(engine_ddi::DeviceContext*, bool) noexcept>,
              "set_shadow_primary");
static_assert(std::is_standard_layout_v<engine_ddi::ShadowPrimaryDeviceRow> &&
                  sizeof(engine_ddi::ShadowPrimaryDeviceRow) == 4,
              "ShadowPrimaryDeviceRow layout");
static_assert(std::is_same_v<decltype(&engine_ddi::shadow_primary_default_lookup),
                             bool (*)(const engine_ddi::ShadowPrimaryDeviceRow*, size_t, uint32_t, uint32_t) noexcept>,
              "shadow_primary_default_lookup");
static_assert(std::is_same_v<decltype(&engine_ddi::shadow_primary_default_for_device),
                             bool (*)(uint32_t, uint32_t) noexcept>,
              "shadow_primary_default_for_device");
static_assert(std::is_same_v<engine_ddi::ReplayBody, void (APIENTRY*)(void*)>, "ReplayBody");
static_assert(std::is_standard_layout_v<engine_ddi::ReplayPolicy> &&
                  sizeof(engine_ddi::ReplayPolicy) == 16 + 4 * sizeof(void*) &&
                  offsetof(engine_ddi::ReplayPolicy, ring_bytes) == 12 && offsetof(engine_ddi::ReplayPolicy, shell) == 16 &&
                  offsetof(engine_ddi::ReplayPolicy, worker) == 16 + sizeof(void*) &&
                  offsetof(engine_ddi::ReplayPolicy, drained) == 16 + 2 * sizeof(void*) &&
                  offsetof(engine_ddi::ReplayPolicy, log) == 16 + 3 * sizeof(void*),
              "ReplayPolicy size and offsets (48 bytes on x64, 32 on x86)");
// Shell-facing calls added within r3: the owner of a command list, the queue close result, the residency lookup.
static_assert(std::is_same_v<decltype(&engine_ddi::command_list_shell), void* (*)(D3D12DDI_HCOMMANDLIST) noexcept>,
              "command_list_shell");
static_assert(std::is_same_v<decltype(&engine_ddi::state_object_shell),
                             void* (*)(D3D12DDI_HSTATEOBJECT_0054) noexcept>,
              "state_object_shell");
static_assert(std::is_same_v<decltype(&engine_ddi::destroy_engine_queue),
                             engine_ddi::QueueClose (*)(engine_ddi::EngineQueue*) noexcept>,
              "destroy_engine_queue");
static_assert(std::is_same_v<decltype(&engine_ddi::object_allocation),
                             HRESULT (*)(engine_ddi::DeviceContext*, D3D12DDI_HANDLE_AND_TYPE, D3DKMT_HANDLE*) noexcept>,
              "object_allocation");
static_assert(engine_ddi::kMaxCapturedAllocations == 4u, "kMaxCapturedAllocations");
static_assert(engine_ddi::kMaxDebugAllocations == 64u, "kMaxDebugAllocations");
static_assert(std::is_standard_layout_v<engine_ddi::DebugVaAllocation> &&
                  std::is_trivially_copyable_v<engine_ddi::DebugVaAllocation> &&
                  sizeof(engine_ddi::DebugVaAllocation) == 16,
              "DebugVaAllocation layout");
static_assert(std::is_standard_layout_v<engine_ddi::DebugKmtAllocation> &&
                  std::is_trivially_copyable_v<engine_ddi::DebugKmtAllocation> &&
                  sizeof(engine_ddi::DebugKmtAllocation) == 24,
              "DebugKmtAllocation layout");
static_assert(std::is_standard_layout_v<engine_ddi::InternalCapturedAllocation> &&
                  std::is_trivially_copyable_v<engine_ddi::InternalCapturedAllocation> &&
                  sizeof(engine_ddi::InternalCapturedAllocation) == 24,
              "InternalCapturedAllocation layout");
static_assert(std::is_standard_layout_v<engine_ddi::ObjectDebugAllocationInfo> &&
                  std::is_trivially_copyable_v<engine_ddi::ObjectDebugAllocationInfo> &&
                  sizeof(engine_ddi::ObjectDebugAllocationInfo) == 2568,
              "ObjectDebugAllocationInfo layout");
static_assert(std::is_same_v<decltype(&engine_ddi::object_debug_allocation_info),
                             HRESULT (*)(engine_ddi::DeviceContext*, D3D12DDI_HANDLE_AND_TYPE,
                                         engine_ddi::ObjectDebugAllocationInfo*) noexcept>,
              "object_debug_allocation_info");
static_assert(std::is_same_v<decltype(&engine_ddi::set_internal_allocation_capture_hook),
                             HRESULT (*)(engine_ddi::DeviceContext*, engine_ddi::InternalAllocationCaptureHook,
                                         void*) noexcept>,
              "set_internal_allocation_capture_hook");
static_assert(std::is_same_v<decltype(&engine_ddi::set_allocation_tag_tls_hooks),
                             HRESULT (*)(engine_ddi::DeviceContext*, engine_ddi::AllocationTagQueryHook,
                                         void*) noexcept>,
              "set_allocation_tag_tls_hooks");
static_assert(std::is_same_v<decltype(&engine_ddi::current_allocation_tag),
                             uint32_t (*)(const void*) noexcept>,
              "current_allocation_tag");
static_assert(std::is_same_v<decltype(&engine_ddi::set_direct_domain),
                             void (*)(engine_ddi::DeviceContext*, const bc250::umd::RuntimeDomain*) noexcept>,
              "set_direct_domain");
static_assert(std::is_same_v<decltype(static_cast<bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092*, uint32_t) noexcept>(
                                 &engine_ddi::install_direct_list_pure)),
                             bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092*, uint32_t) noexcept>,
              "install_direct_list_pure 0092");
static_assert(std::is_same_v<decltype(static_cast<bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0094*, uint32_t) noexcept>(
                                 &engine_ddi::install_direct_list_pure)),
                             bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0094*, uint32_t) noexcept>,
              "install_direct_list_pure 0094");
#if defined(D3D12DDI_BUILD_VERSION_0119)
static_assert(std::is_same_v<decltype(static_cast<bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0095*, uint32_t) noexcept>(
                                 &engine_ddi::install_direct_list_pure)),
                             bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0095*, uint32_t) noexcept>,
              "install_direct_list_pure 0095");
static_assert(std::is_same_v<decltype(static_cast<bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0099*, uint32_t) noexcept>(
                                 &engine_ddi::install_direct_list_pure)),
                             bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0099*, uint32_t) noexcept>,
              "install_direct_list_pure 0099");
static_assert(std::is_same_v<decltype(static_cast<bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108*, uint32_t) noexcept>(
                                 &engine_ddi::install_direct_list_pure)),
                             bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108*, uint32_t) noexcept>,
              "install_direct_list_pure 0108");
static_assert(std::is_same_v<decltype(static_cast<bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114*, uint32_t) noexcept>(
                                 &engine_ddi::install_direct_list_pure)),
                             bool (*)(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114*, uint32_t) noexcept>,
              "install_direct_list_pure 0114");
#endif
// Tiled resources, added within r3: the engine parts of the shell's queue slots Q3 and Q4 take the EngineQueue and
// then exactly the rest of the slot's arguments (PFND3D12DDI_UPDATETILEMAPPINGS, PFND3D12DDI_COPYTILEMAPPINGS).
static_assert(std::is_same_v<decltype(&engine_ddi::update_tile_mappings),
                             HRESULT (*)(engine_ddi::EngineQueue*, D3D12DDI_HRESOURCE, UINT,
                                         const D3D12DDI_TILED_RESOURCE_COORDINATE*, const D3D12DDI_TILE_REGION_SIZE*,
                                         D3D12DDI_HHEAP, UINT, const D3D12DDI_TILE_RANGE_FLAGS*, const UINT*,
                                         const UINT*, D3D12DDI_TILE_MAPPING_FLAGS) noexcept>,
              "update_tile_mappings");
static_assert(std::is_same_v<PFND3D12DDI_UPDATETILEMAPPINGS,
                             VOID (APIENTRY*)(D3D12DDI_HCOMMANDQUEUE, D3D12DDI_HRESOURCE, UINT,
                                              const D3D12DDI_TILED_RESOURCE_COORDINATE*,
                                              const D3D12DDI_TILE_REGION_SIZE*, D3D12DDI_HHEAP, UINT,
                                              const D3D12DDI_TILE_RANGE_FLAGS*, const UINT*, const UINT*,
                                              D3D12DDI_TILE_MAPPING_FLAGS)>,
              "Q3 slot the shell forwards");
static_assert(std::is_same_v<decltype(&engine_ddi::copy_tile_mappings),
                             HRESULT (*)(engine_ddi::EngineQueue*, D3D12DDI_HRESOURCE,
                                         const D3D12DDI_TILED_RESOURCE_COORDINATE*, D3D12DDI_HRESOURCE,
                                         const D3D12DDI_TILED_RESOURCE_COORDINATE*, const D3D12DDI_TILE_REGION_SIZE*,
                                         D3D12DDI_TILE_MAPPING_FLAGS) noexcept>,
              "copy_tile_mappings");
static_assert(std::is_same_v<PFND3D12DDI_COPYTILEMAPPINGS,
                             VOID (APIENTRY*)(D3D12DDI_HCOMMANDQUEUE, D3D12DDI_HRESOURCE,
                                              const D3D12DDI_TILED_RESOURCE_COORDINATE*, D3D12DDI_HRESOURCE,
                                              const D3D12DDI_TILED_RESOURCE_COORDINATE*,
                                              const D3D12DDI_TILE_REGION_SIZE*, D3D12DDI_TILE_MAPPING_FLAGS)>,
              "Q4 slot the shell forwards");
// Support compiling cleanly against both the ABI 1.16 engine header and the widened ABI 1.17 header
// (GetLinearAlgebraMatrixConversionDestinationInfo and ConvertLinearAlgebraMatrix appended after
// QueryQueueSubmissionState; all 1.16/1.15/1.14/1.13/1.11/1.10/1.3 prefixes are retained).
#if defined(BC250_VKD3D_ENGINE_FUNCS_SIZE_1_17)
static_assert(BC250_VKD3D_ENGINE_ABI_VERSION == ((1u << 16) | 17u), "engine ABI 1.17 linear algebra conversion");
#else
static_assert(BC250_VKD3D_ENGINE_ABI_VERSION == ((1u << 16) | 16u), "engine ABI 1.16 submission timeline fusion");
#endif
static_assert(std::is_same_v<decltype(&engine_ddi::set_submission_timeline_hooks),
                             HRESULT (*)(engine_ddi::DeviceContext*, VkDevice, PFN_vkGetSemaphoreCounterValue,
                                         PFN_vkWaitSemaphores) noexcept>,
              "set_submission_timeline_hooks");
static_assert(BC250_VKD3D_SURFACE_MAX_PLANES == 3u, "ABI 1.14 max planes");
static_assert(sizeof(BC250_VKD3D_VRS_CONTRACT) == 32 && offsetof(BC250_VKD3D_VRS_CONTRACT, EmulatedVrs) == 24,
              "ABI 1.13 V17 VRS contract layout");
#if BC250_VKD3D_VRS_CONTRACT_REVISION >= 2u
static_assert(offsetof(BC250_VKD3D_VRS_CONTRACT, ProvenanceFlags) == 28 &&
                  BC250_VKD3D_VRS_FLAG_SOFTWARE_TIER1 == (1u << 0) &&
                  BC250_VKD3D_VRS_FLAG_NOOP_STUB == (1u << 1),
              "VRS contract rev 2 ProvenanceFlags layout and flags");
#else
static_assert(offsetof(BC250_VKD3D_VRS_CONTRACT, Reserved) == 28,
              "VRS contract rev 1 offset-28 tail layout");
#endif
#ifdef BC250_VKD3D_VRS_FLAG_SOFTWARE_TIER2
static_assert(BC250_VKD3D_VRS_FLAG_SOFTWARE_TIER2 == (1u << 2),
              "VRS contract rev 2 software Tier 2 provenance flag");
#endif
static_assert(sizeof(BC250_VKD3D_SUBRESOURCE_LAYOUT) == 40 && sizeof(BC250_VKD3D_LINEAR_IMAGE_CREATE) == 16,
              "ABI 1.11 V15 structures");
static_assert(sizeof(BC250_VKD3D_SURFACE_EQUATION) == 408 && sizeof(BC250_VKD3D_IMAGE_SURFACE) == 88 + 17 * 48,
              "ABI 1.12 V16 structures");
static_assert(std::is_same_v<decltype(&engine_ddi::set_surface_layouts),
                             HRESULT (*)(engine_ddi::DeviceContext*, const engine_ddi::AdapterCaps*) noexcept>,
              "set_surface_layouts");
#ifdef _WIN64
#if defined(BC250_VKD3D_ENGINE_FUNCS_SIZE_1_17)
static_assert(sizeof(BC250_VKD3D_ENGINE_FUNCS) == 200 && BC250_VKD3D_ENGINE_FUNCS_SIZE_1_17 == 200 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_16 == 184 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, GetLinearAlgebraMatrixConversionDestinationInfo) == 184 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, ConvertLinearAlgebraMatrix) == 192,
              "ABI 1.17 x64 size and Linear Algebra entry point offsets");
#else
static_assert(sizeof(BC250_VKD3D_ENGINE_FUNCS) == 184, "ABI 1.16 x64 engine function table size");
#endif
static_assert(sizeof(BC250_VKD3D_FEATURE_QUERY) == 24 && engine_ddi::kEngineFuncsSize116 == 184 &&
                  engine_ddi::kEngineFuncsSize117 == 200 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, GetQueueSubmissionTimeline) == 168 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, QueryQueueSubmissionState) == 176 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_15 == 168 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, WriteTimestamp) == 144 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, ExecuteBundleWithTimestamps) == 152 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, ExecuteCommandListsWithMarkers) == 160 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_14 == 144 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, QueryImagePlanes) == 136 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_13 == 136 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_11 == 128 && BC250_VKD3D_ENGINE_FUNCS_SIZE_1_10 == 112 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_3 == 80 && sizeof(BC250_VKD3D_LINEAR_IMAGE_INFO) == 48,
              "ABI 1.16/1.17 x64 sizes, timeline/marker offsets, and 1.15/1.14/1.13/1.11/1.10/1.3 prefixes");
// r4 (V12): the create info carries InstanceMode, which engine-ddi's callers set to PRIVATE.
static_assert(sizeof(BC250_VKD3D_DEVICE_CREATE_INFO) == 48 &&
                  offsetof(BC250_VKD3D_DEVICE_CREATE_INFO, InstanceMode) == 40 && BC250_VKD3D_INSTANCE_MODE_PRIVATE == 1u,
              "ABI 1.2 r4 create info");
#else
// The x86 engine (WoW64) is built from the same header, which pins its sizes only for x64.
#if defined(BC250_VKD3D_ENGINE_FUNCS_SIZE_1_17)
static_assert(sizeof(BC250_VKD3D_ENGINE_FUNCS) == 104 && BC250_VKD3D_ENGINE_FUNCS_SIZE_1_17 == 104 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_16 == 96 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, GetLinearAlgebraMatrixConversionDestinationInfo) == 96 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, ConvertLinearAlgebraMatrix) == 100,
              "ABI 1.17 x86 size and Linear Algebra entry point offsets");
#else
static_assert(sizeof(BC250_VKD3D_ENGINE_FUNCS) == 96, "ABI 1.16 x86 engine function table size");
#endif
static_assert(sizeof(BC250_VKD3D_FEATURE_QUERY) == 20 && engine_ddi::kEngineFuncsSize116 == 96 &&
                  engine_ddi::kEngineFuncsSize117 == 104 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, GetQueueSubmissionTimeline) == 88 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, QueryQueueSubmissionState) == 92 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_15 == 88 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, WriteTimestamp) == 76 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, ExecuteBundleWithTimestamps) == 80 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, ExecuteCommandListsWithMarkers) == 84 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_14 == 76 &&
                  offsetof(BC250_VKD3D_ENGINE_FUNCS, QueryImagePlanes) == 72 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_13 == 72 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_11 == 68 && BC250_VKD3D_ENGINE_FUNCS_SIZE_1_10 == 60 &&
                  BC250_VKD3D_ENGINE_FUNCS_SIZE_1_3 == 44 && sizeof(BC250_VKD3D_LINEAR_IMAGE_INFO) == 48,
              "ABI 1.16/1.17 x86 sizes, timeline/marker offsets, and 1.15/1.14/1.13/1.11/1.10/1.3 prefixes");
static_assert(sizeof(BC250_VKD3D_DEVICE_CREATE_INFO) == 36 &&
                  offsetof(BC250_VKD3D_DEVICE_CREATE_INFO, InstanceMode) == 32 && BC250_VKD3D_INSTANCE_MODE_PRIVATE == 1u,
              "ABI 1.2 r4 create info, x86");
#endif
// The two GetCaps payloads of M768 (d3d12umddi.h 10.0.26100): 1074 is 8 bytes, 1007 is the 4-byte level itself.
static_assert(sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081) == 8 && sizeof(D3D12DDI_3DPIPELINELEVEL) == 4,
              "GetCaps 1074 and 1007 payloads");

// The fourth argument of CreateHeapAndResource 0088 is the runtime owner that MemoryRequest carries.
static_assert(std::is_same_v<PFND3D12DDI_CREATEHEAPANDRESOURCE_0088,
                             HRESULT (APIENTRY*)(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATEHEAP_0001*, D3D12DDI_HHEAP,
                                                 D3D12DDI_HRTRESOURCE, const D3D12DDIARG_CREATERESOURCE_0088*,
                                                 const D3D12DDI_CLEAR_VALUES*, D3D12DDI_HPROTECTEDRESOURCESESSION_0030,
                                                 D3D12DDI_HRESOURCE)>, "CreateHeapAndResource 0088");
static_assert(std::is_same_v<decltype(engine_ddi::MemoryRequest::rt_owner), D3D12DDI_HRTRESOURCE>, "rt_owner");

// Cross-adapter tier 1 (cross-adapter.h): the engine's create of a buffer never carries ALLOW_CROSS_ADAPTER, every other
// flag passes, and every other resource with the flag is a tier 2 texture, refused at the create.
namespace xa = engine_ddi::cross_adapter;
constexpr auto kXaBuffer = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
static_assert(xa::engine_create_flags(D3D12_RESOURCE_DIMENSION_BUFFER, kXaBuffer) ==
              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, "cross-adapter buffer: the flag is not the engine's");
static_assert(xa::engine_create_flags(D3D12_RESOURCE_DIMENSION_BUFFER, D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER) ==
              D3D12_RESOURCE_FLAG_NONE, "cross-adapter buffer alone");
static_assert(xa::engine_create_flags(D3D12_RESOURCE_DIMENSION_BUFFER, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) ==
              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, "ordinary buffer unchanged");
static_assert(xa::create_refused(D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER),
              "a cross-adapter texture is tier 2: refused");
static_assert(xa::create_refused(D3D12_RESOURCE_DIMENSION_TEXTURE1D, kXaBuffer), "a 1D texture too");
static_assert(!xa::create_refused(D3D12_RESOURCE_DIMENSION_BUFFER, kXaBuffer), "a cross-adapter buffer is tier 1");
static_assert(!xa::create_refused(D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),
              "an ordinary texture is not refused");
// BD-453: 3-arg cross-adapter admission (copy-only ROW_MAJOR 2D and 64KB_STANDARD_SWIZZLE 2D/3D) and exact WARP-verified
// standard-swizzle math.
static_assert(!xa::create_refused(D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                  D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER),
              "copy-only ROW_MAJOR 2D cross-adapter texture admitted");
static_assert(xa::create_refused(D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                 D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),
              "RT cross-adapter texture refused (tier 2)");
static_assert(xa::create_refused(D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                 D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
              "UAV cross-adapter texture refused (tier 2)");
static_assert(!xa::create_refused(D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE,
                                  D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER),
              "copy-only 64KB_STANDARD_SWIZZLE 2D cross-adapter texture admitted");
static_assert(!xa::create_refused(D3D12_RESOURCE_DIMENSION_TEXTURE3D, D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE,
                                  D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER),
              "copy-only 64KB_STANDARD_SWIZZLE 3D cross-adapter texture admitted");
static_assert(xa::create_refused(D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                 D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER),
              "UNKNOWN layout cross-adapter texture refused");
static_assert(xa::pdep16(0x5u, 0xAA0Fu) == 0x5u && xa::pdep16(0x1u, 0x55F0u) == 0x10u, "pdep16 basic bits");
constexpr bool check_std_swizzle_invariants() noexcept {
    const DXGI_FORMAT fmts[] = {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
                                DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC7_UNORM};
    const D3D12_RESOURCE_DIMENSION dims[] = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_RESOURCE_DIMENSION_TEXTURE3D};
    for (D3D12_RESOURCE_DIMENSION dim : dims) {
        for (DXGI_FORMAT f : fmts) {
            xa::SwizzleSpec s{};
            if (!xa::std_swizzle_spec(dim, f, &s)) return false;
            if ((s.x_mask & 0xFu) != 0xFu) return false;
            if ((s.x_mask & s.y_mask) || (s.x_mask & s.z_mask) || (s.y_mask & s.z_mask)) return false;
            if ((s.x_mask | s.y_mask | s.z_mask) != 0xFFFFu) return false;
            if (uint64_t(s.tile_w) * s.tile_h * s.tile_d * s.bpe != 65536ull) return false;
        }
    }
    D3D12_RESOURCE_DESC1 d2{};
    d2.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d2.Width = 256; d2.Height = 256; d2.DepthOrArraySize = 1; d2.MipLevels = 2;
    d2.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d2.SampleDesc = {1, 0};
    d2.Layout = D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE;
    d2.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
    xa::SwizzleSubresource sub0{}, sub1{};
    uint64_t total = 0;
    if (!xa::std_swizzle_layout(d2, 0, &sub0, &total)) return false;
    if (!xa::std_swizzle_layout(d2, 1, &sub1, nullptr)) return false;
    if (sub0.offset != 0 || sub0.byte_size != 262144 || sub1.offset != 262144 || sub1.byte_size != 65536 ||
        total != 327680)
        return false;
    // R32G32B32_* (12 bpp): admitted for ROW_MAJOR 2D (including 256B row pitch not divisible by 12), refused for
    // 64KB_STANDARD_SWIZZLE.
    {
        D3D12_RESOURCE_DESC1 d12{};
        d12.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d12.Width = 36; d12.Height = 20; d12.DepthOrArraySize = 1; d12.MipLevels = 1;
        d12.Format = DXGI_FORMAT_R32G32B32_FLOAT; d12.SampleDesc = {1, 0};
        d12.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        d12.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
        xa::RowMajorLayout rm{};
        if (!xa::compute_row_major_2d(d12, nullptr, &rm) || rm.row_pitch != 512 || rm.alloc_size != 65536)
            return false;
        D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT custom{512, 0};
        if (!xa::compute_row_major_2d(d12, &custom, &rm) || rm.row_pitch != 512)
            return false;
        xa::SwizzleSpec badSwz{};
        if (xa::std_swizzle_spec(D3D12_RESOURCE_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32G32B32_FLOAT, &badSwz))
            return false;
    }
    // D32_FLOAT, D16_UNORM, and 2x1 macropixel formats (R8G8_B8G8_UNORM / G8R8_G8B8_UNORM): match WARP 3D tile count.
    {
        xa::SwizzleSpec s{};
        if (!xa::std_swizzle_spec(D3D12_RESOURCE_DIMENSION_TEXTURE2D, DXGI_FORMAT_D32_FLOAT, &s) || s.bpe != 4)
            return false;
        if (!xa::std_swizzle_spec(D3D12_RESOURCE_DIMENSION_TEXTURE2D, DXGI_FORMAT_D16_UNORM, &s) || s.bpe != 2)
            return false;
        if (!xa::std_swizzle_spec(D3D12_RESOURCE_DIMENSION_TEXTURE2D, DXGI_FORMAT_A4B4G4R4_UNORM, &s) || s.bpe != 2)
            return false;
        D3D12_RESOURCE_DESC1 d3{};
        d3.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        d3.Width = 64; d3.Height = 64; d3.DepthOrArraySize = 8; d3.MipLevels = 1;
        d3.Format = DXGI_FORMAT_R8G8_B8G8_UNORM; d3.SampleDesc = {1, 0};
        d3.Layout = D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE;
        d3.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
        uint64_t t3 = 0;
        if (!xa::std_swizzle_layout(d3, 0, nullptr, &t3) || t3 != 131072)
            return false;
        d3.Format = DXGI_FORMAT_G8R8_G8B8_UNORM;
        if (!xa::std_swizzle_layout(d3, 0, nullptr, &t3) || t3 != 131072)
            return false;
    }
    return true;
}
static_assert(check_std_swizzle_invariants(), "64KB standard-swizzle tile partition and multi-mip layout invariants");
} // namespace

int main() {
    std::printf("engine-ddi header r%u: %zu record tags, header %zu bytes, MemoryRequest %zu, ImportedMemory %zu, "
                "engine ABI %u.%u\n",
                engine_ddi::kBoundaryRevision, std::size(kTags), sizeof(engine_ddi::RecordHeader),
                sizeof(engine_ddi::MemoryRequest), sizeof(engine_ddi::ImportedMemory), BC250_VKD3D_ENGINE_ABI_MAJOR,
                BC250_VKD3D_ENGINE_ABI_MINOR);
    return 0;
}
