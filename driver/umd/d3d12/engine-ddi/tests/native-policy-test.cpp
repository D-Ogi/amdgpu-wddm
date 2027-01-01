// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Linked against the native engine-ddi.lib (no harness macro), the way the shell's DLL links it. Checks what the
// native build must refuse, and that both tables come out with every slot filled. No engine is loaded: the refusals
// happen before engine-ddi touches the engine device, which is a dummy pointer here.
#include "engine-ddi.h"
#include "internal.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <io.h>

namespace {
int failures = 0;
void check(bool ok, const char* format, ...) {
    char what[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(what, sizeof(what), format, args);
    va_end(args);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += ok ? 0 : 1;
}

// The last HRESULT a void slot reported, for the fail-safe checks below. S_OK means nothing was reported.
HRESULT g_reported = S_OK;
void APIENTRY device_error(void*, HRESULT hr) { g_reported = hr; }
void APIENTRY list_error(void*, D3D12DDI_HRTCOMMANDLIST, HRESULT) {}
BOOL APIENTRY device_lost(void*) { return FALSE; }
HRESULT APIENTRY bind_table(void*, D3D12DDI_HRTCOMMANDLIST, uint32_t) { return S_OK; }
HRESULT APIENTRY create_queue(void*, const BC250_VKD3D_COMMAND_QUEUE_DESC*, void*, REFIID, void**) { return E_FAIL; }
HRESULT g_stub_surface_hr = S_OK;
UINT32 g_stub_tile_swizzle = 0;
HRESULT APIENTRY stub_query_image_surface(void*, const D3D12_RESOURCE_DESC1*, BC250_VKD3D_IMAGE_SURFACE* out) {
    if (FAILED(g_stub_surface_hr)) return g_stub_surface_hr;
    out->SwizzleMode = 27;
    out->ResourceType = 1;
    out->ElementBytes = 4;
    out->EquationIndex = 0;
    out->TileSwizzle = g_stub_tile_swizzle;
    out->BlockWidth = 128;
    out->BlockHeight = 128;
    out->BlockSlices = 1;
    out->FirstMipInTail = 1;
    out->LevelCount = 2;
    out->SliceCount = 3;
    out->SliceSize = 0x50000;
    out->Levels[0].MacroBlockOffset = 0;
    out->Levels[0].Pitch = 256;
    out->Levels[0].Height = 256;
    out->Levels[0].Depth = 1;
    out->Levels[1].MacroBlockOffset = 0x40000;
    out->Levels[1].Pitch = 128;
    out->Levels[1].Height = 128;
    out->Levels[1].Depth = 1;
    out->Levels[1].MipTailOffset = 0x1000;
    out->Levels[1].MipTailX = 16;
    out->Levels[1].MipTailY = 8;
    out->Levels[1].MipTailZ = 0;
    return S_OK;
}

// A context the fail-safe checks can report through. The checks that want an unresolvable device pass a handle
// with a null pDrvPrivate, which engine_ddi::resolve answers without asking the resolver at all; everything else
// resolves here. No engine call is made on it: the slots below refuse before they reach the engine device.
engine_ddi::DeviceContext g_context;
engine_ddi::DeviceContext* APIENTRY resolve(D3D12DDI_HDEVICE) { return &g_context; }

template <class T> bool all_filled(const T& table) {
    void* slots[sizeof(T) / sizeof(void*)];
    std::memcpy(slots, &table, sizeof(T));
    for (void* s : slots)
        if (!s) return false;
    return true;
}
HRESULT APIENTRY stub_query_image_planes(void*, const D3D12_RESOURCE_DESC1* desc, UINT32 capacity,
                                         UINT32* plane_count, BC250_VKD3D_IMAGE_SURFACE* planes) {
    if (!desc || !plane_count || !planes || capacity == 0) return E_INVALIDARG;
    for (UINT32 i = 0; i < capacity; ++i) {
        if (planes[i].Size < sizeof(BC250_VKD3D_IMAGE_SURFACE) || planes[i].Revision != BC250_VKD3D_SURFACE_REVISION)
            return E_INVALIDARG;
    }
    if (FAILED(g_stub_surface_hr)) return g_stub_surface_hr;
    const bool planar = desc->Format == DXGI_FORMAT_NV12 || desc->Format == DXGI_FORMAT_P010 ||
                        desc->Format == DXGI_FORMAT_P016;
    if (!planar) {
        *plane_count = 1u;
        return stub_query_image_surface(nullptr, desc, &planes[0]);
    }
    *plane_count = 2u;
    if (capacity < 2u) return S_FALSE;
    const UINT32 y_bpe = desc->Format == DXGI_FORMAT_NV12 ? 1u : 2u;
    const UINT32 uv_bpe = desc->Format == DXGI_FORMAT_NV12 ? 2u : 4u;
    for (UINT32 p = 0; p < 2u; ++p) {
        BC250_VKD3D_IMAGE_SURFACE& s = planes[p];
        s.SwizzleMode = 25;
        s.ResourceType = 1;
        s.ElementBytes = p == 0 ? y_bpe : uv_bpe;
        s.ElementWidth = 1;
        s.ElementHeight = 1;
        s.EquationIndex = p; // distinct 2D patterns 0 (luma) and 1 (chroma)
        s.TileSwizzle = g_stub_tile_swizzle;
        s.BlockWidth = 128;
        s.BlockHeight = p == 0 ? 128u : 64u;
        s.BlockSlices = 1;
        s.FirstMipInTail = 1;
        s.LevelCount = desc->MipLevels;
        s.SliceCount = desc->DepthOrArraySize;
        s.SliceSize = 0x50000;
        s.SurfaceOffset = p == 0 ? 0ull : 0x100000ull;
        s.Levels[0].MacroBlockOffset = 0;
        s.Levels[0].Pitch = 256;
        s.Levels[0].Height = p == 0 ? 256u : 128u;
        s.Levels[0].Depth = 1;
        if (desc->MipLevels > 1) {
            s.Levels[1].MacroBlockOffset = 0x40000;
            s.Levels[1].Pitch = 128;
            s.Levels[1].Height = p == 0 ? 128u : 64u;
            s.Levels[1].Depth = 1;
            s.Levels[1].MipTailOffset = 0x100;
            s.Levels[1].MipTailX = 16;
            s.Levels[1].MipTailY = 8;
            s.Levels[1].MipTailZ = 0;
        }
    }
    return S_OK;
}
} // namespace

int main() {
    // The refusals below log through engine-ddi's stderr sink by design: expected output, sent to stdout in order.
    setvbuf(stdout, nullptr, _IONBF, 0);
    _dup2(_fileno(stdout), _fileno(stderr));
    SetEnvironmentVariableA("AMDGPU_WDDM_LOG", "stderr"); // the sink is off by default (stdio-log.h)
    BC250_VKD3D_ENGINE_FUNCS funcs{};
    funcs.Size = sizeof(funcs);
    funcs.AbiVersion = BC250_VKD3D_ENGINE_ABI_VERSION;
    funcs.CreateCommandQueue = create_queue;
    engine_ddi::ContextCreateInfo info{};
    info.size = sizeof(info);
    info.boundary_revision = engine_ddi::kBoundaryRevision;
    info.memory_mode = engine_ddi::MemoryMode::EnginePrivateTest;
    info.engine_device = reinterpret_cast<ID3D12Device*>(uintptr_t{0x1000});   // never dereferenced
    info.engine_funcs = &funcs;
    info.hooks.size = sizeof(info.hooks);
    info.hooks.report_device_error = device_error;
    info.hooks.report_list_error = list_error;
    info.hooks.is_device_lost = device_lost;
    info.hooks.bind_list_table = bind_table;
    engine_ddi::DeviceContext* context = reinterpret_cast<engine_ddi::DeviceContext*>(uintptr_t{1});
    check(engine_ddi::create_device_context(&info, &context) == E_INVALIDARG && !context,
          "native build refuses MemoryMode::EnginePrivateTest");

    engine_ddi::FillInfo fill{sizeof(fill), resolve};
    D3D12DDI_DEVICE_FUNCS_CORE_0088 core{};
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 lists[2]{};
    check(engine_ddi::fill_device_core(&core, sizeof(core) - 8, &fill) == E_INVALIDARG, "core table: wrong size refused");
    check(engine_ddi::fill_command_list(&lists[0], sizeof(lists[0]), 2, &fill) == E_INVALIDARG,
          "list table: index 2 refused");
    check(engine_ddi::fill_device_core(&core, sizeof(core), &fill) == S_OK, "core table filled");
    check(engine_ddi::fill_command_list(&lists[0], sizeof(lists[0]), engine_ddi::kGraphicsListTable, &fill) == S_OK &&
              engine_ddi::fill_command_list(&lists[1], sizeof(lists[1]), engine_ddi::kComputeListTable, &fill) == S_OK,
          "graphics and compute list tables filled");
    // The shell fills its own slots over these; engine-ddi leaves them null.
    D3D12DDI_DEVICE_FUNCS_CORE_0088 shell_view = core;
    shell_view.pfnCalcPrivateCommandQueueSize = reinterpret_cast<decltype(shell_view.pfnCalcPrivateCommandQueueSize)>(1);
    shell_view.pfnCreateCommandQueue = reinterpret_cast<decltype(shell_view.pfnCreateCommandQueue)>(1);
    shell_view.pfnDestroyCommandQueue = reinterpret_cast<decltype(shell_view.pfnDestroyCommandQueue)>(1);
    shell_view.pfnCalcPrivateFenceSize = reinterpret_cast<decltype(shell_view.pfnCalcPrivateFenceSize)>(1);
    shell_view.pfnCreateFence = reinterpret_cast<decltype(shell_view.pfnCreateFence)>(1);
    shell_view.pfnDestroyFence = reinterpret_cast<decltype(shell_view.pfnDestroyFence)>(1);
    shell_view.pfnMakeResident = reinterpret_cast<decltype(shell_view.pfnMakeResident)>(1);
    shell_view.pfnEvict = reinterpret_cast<decltype(shell_view.pfnEvict)>(1);
    shell_view.pfnOfferResources = reinterpret_cast<decltype(shell_view.pfnOfferResources)>(1);
    shell_view.pfnReclaimResources = reinterpret_cast<decltype(shell_view.pfnReclaimResources)>(1);
    shell_view.pfnGetImplicitPhysicalAdapterMask = reinterpret_cast<decltype(shell_view.pfnGetImplicitPhysicalAdapterMask)>(1);
    shell_view.pfnGetPresentPrivateDriverDataSize = reinterpret_cast<decltype(shell_view.pfnGetPresentPrivateDriverDataSize)>(1);
    shell_view.pfnQueryNodeMap = reinterpret_cast<decltype(shell_view.pfnQueryNodeMap)>(1);
    shell_view.pfnGetDebugAllocationInfo = reinterpret_cast<decltype(shell_view.pfnGetDebugAllocationInfo)>(1);
    shell_view.pfnCalcPrivateSchedulingGroupSize = reinterpret_cast<decltype(shell_view.pfnCalcPrivateSchedulingGroupSize)>(1);
    shell_view.pfnCreateSchedulingGroup = reinterpret_cast<decltype(shell_view.pfnCreateSchedulingGroup)>(1);
    shell_view.pfnDestroySchedulingGroup = reinterpret_cast<decltype(shell_view.pfnDestroySchedulingGroup)>(1);
    shell_view.pfnSetBackgroundProcessingMode = reinterpret_cast<decltype(shell_view.pfnSetBackgroundProcessingMode)>(1);
    check(all_filled(shell_view), "core table: every engine-ddi slot non-null (the 18 shell slots aside)");
    check(!core.pfnCreateCommandQueue && !core.pfnCreateFence && !core.pfnMakeResident,
          "core table: shell slots left untouched");
    check(all_filled(lists[0]) && all_filled(lists[1]), "list tables: all 70 slots non-null");
    // The render pass table has two slots and no fail-safe form: both are filled or the table is not published.
    D3D12DDI_RENDER_PASS_FUNCS_0053 pass{};
    check(engine_ddi::fill_render_pass(nullptr, sizeof(pass), &fill) == E_INVALIDARG &&
              engine_ddi::fill_render_pass(&pass, sizeof(pass) - 8, &fill) == E_INVALIDARG && !all_filled(pass),
          "render pass table: a null table and a wrong size are refused with nothing written");
    check(engine_ddi::fill_render_pass(&pass, sizeof(pass), &fill) == S_OK && all_filled(pass),
          "render pass table: both slots non-null");

    // BD-075: the create and the open of a heap and resource may only report E_OUTOFMEMORY, so that a refusal
    // costs the application its object and not its device.
    using engine_ddi::admitted_create_failure;
    check(admitted_create_failure(S_OK) == S_OK && admitted_create_failure(S_FALSE) == S_FALSE,
          "admitted failure: a success is passed through");
    check(admitted_create_failure(E_OUTOFMEMORY) == E_OUTOFMEMORY &&
              admitted_create_failure(engine_ddi::kDriverDeviceRemoved) == engine_ddi::kDriverDeviceRemoved,
          "admitted failure: out of memory and D3DDDIERR_DEVICEREMOVED are passed through");
    // The two names of a lost device are not interchangeable here. DXGI_ERROR_DEVICE_REMOVED is what the API
    // shows the application and what create_heap_and_resource answers for a lost context (and heap-import for
    // VK_ERROR_DEVICE_LOST), but it is not in the AllowOutOfMemory list, so reporting it from a create slot is
    // the BD-075 signature over again, with DRIVER_INTERNAL_ERROR hiding the real reason.
    check(admitted_create_failure(DXGI_ERROR_DEVICE_REMOVED) == engine_ddi::kDriverDeviceRemoved &&
              admitted_create_failure(DXGI_ERROR_DEVICE_RESET) == engine_ddi::kDriverDeviceRemoved &&
              admitted_create_failure(DXGI_ERROR_DEVICE_HUNG) == engine_ddi::kDriverDeviceRemoved,
          "admitted failure: the DXGI device codes become D3DDDIERR_DEVICEREMOVED");
    check(admitted_create_failure(E_NOTIMPL) == E_OUTOFMEMORY &&
              admitted_create_failure(E_INVALIDARG) == E_OUTOFMEMORY &&
              admitted_create_failure(E_UNEXPECTED) == E_OUTOFMEMORY &&
              admitted_create_failure(E_FAIL) == E_OUTOFMEMORY,
          "admitted failure: every other failure becomes E_OUTOFMEMORY");

    // BD-430: the line of a refused memory request prints the request as the shell received it, so that it agrees
    // with the shell's "heap import refused" line of the same call. The measured request of BD-430: a committed
    // texture with DDI heap flags 0xae, 65536 bytes, alignment 65536. The engine form of 0xae is 0x0 (no DENY
    // flag), and the line printed that before.
    {
        D3D12DDIARG_CREATEHEAP_0001 heap{};
        heap.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(0xae);
        heap.ByteSize = 65536;
        engine_ddi::MemoryRequest request{};
        request.size = sizeof(request);
        request.flags = engine_ddi::kMemoryDedicated;
        request.heap = &heap;
        request.byte_size = 65536;
        request.alignment = 65536;
        char text[512] = {};
        engine_ddi::memory_refusal_text(text, sizeof(text), E_NOTIMPL, request);
        check(std::strstr(text, "80004001 - an argument refusal") && std::strstr(text, "reported as 8007000e") &&
                  std::strstr(text, "65536 bytes, alignment 65536, request flags 0x1, DDI heap flags 0xae"),
              "memory refusal line: the request's size, alignment, request flags and DDI heap flags (%s)", text);
    }

    // A refused root signature reaches the runtime as an admitted code, so its line gives the real code and the
    // description: the flags, the parameters of each type and the root cost (a table 1 DWORD, a root CBV, SRV or UAV
    // 2, root constants 1 for each value). The shape costs more than the API's 64 DWORDs: 2 tables, 3 root descriptors
    // and 100 values, 108. The same shape as a local root signature gets no root cost, and a null description is not
    // an empty one.
    {
        D3D12DDI_ROOT_PARAMETER_0013 parameters[7]{};
        parameters[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[1].Constants.Num32BitValues = 60;
        parameters[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
        parameters[3].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
        parameters[4].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
        parameters[5].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[5].Constants.Num32BitValues = 40;
        parameters[6].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        const char* shape = "7 parameters (2 descriptor tables, 1 root CBVs, 1 root SRVs, 1 root UAVs, 2 root constant "
                            "parameters with 100 values, 0 of an unknown type)";
        char text[512] = {}, want[512] = {};
        const D3D12DDI_ROOT_SIGNATURE_0013 global{7, parameters, 3, nullptr,
                                                  D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        engine_ddi::root_signature_refusal_text(text, sizeof(text), E_INVALIDARG, &global);
        std::snprintf(want, sizeof(want), "CreateRootSignature: version 1.1 refused with hr 80070057: flags 0x1, %s, "
                      "root cost 108 DWORDs (the driver limit is 128), 3 static samplers", shape);
        check(!std::strcmp(text, want),
              "root signature refusal line: the real code, the flags, the parameters of each type and the root cost "
              "(%s)", text);
        static_assert(D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE == 0x80, "d3d12umddi.h");
        const D3D12DDI_ROOT_SIGNATURE_0013 local{7, parameters, 3, nullptr,
                                                 D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE};
        engine_ddi::root_signature_refusal_text(text, sizeof(text), E_INVALIDARG, &local);
        std::snprintf(want, sizeof(want), "CreateRootSignature: version 1.1 refused with hr 80070057: flags 0x80, %s, "
                      "a local root signature (the root cost limit does not apply), 3 static samplers", shape);
        check(!std::strcmp(text, want), "root signature refusal line: a local root signature, with no root cost (%s)",
              text);
        engine_ddi::root_signature_refusal_text(text, sizeof(text), E_INVALIDARG,
                                                static_cast<const D3D12DDI_ROOT_SIGNATURE_0013*>(nullptr));
        check(!std::strcmp(text, "CreateRootSignature: version 1.1 refused with hr 80070057: no description"),
              "root signature refusal line: no description, not an empty root signature (%s)", text);
#if defined(D3D12DDI_BUILD_VERSION_0119)
        const D3D12DDI_ROOT_SIGNATURE_0100 unlisted{7, nullptr, 0, nullptr, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE};
        engine_ddi::root_signature_refusal_text(text, sizeof(text), E_INVALIDARG, &unlisted);
        check(!std::strcmp(text, "CreateRootSignature: version 1.2 refused with hr 80070057: flags 0x0, 7 parameters, "
                                 "no parameter array, 0 static samplers"),
              "root signature refusal line: a 1.2 description without its parameter array (%s)", text);
#endif
    }

    // D64 and D65 are this module's slots now, not fail-safes. The device handle resolves to nothing here, so
    // the open refuses at its first argument check; a fail-safe would answer E_NOTIMPL and remove the device.
    const D3D12DDI_HDEVICE no_device{};
    const D3D12DDI_HHEAP no_heap{};
    const D3D12DDI_HRTRESOURCE no_rt{};
    const D3D12DDI_HRESOURCE no_resource{};
    const D3D12DDI_HPROTECTEDRESOURCESESSION_0030 no_session{};
    D3DDDI_OPENALLOCATIONINFO allocation{};
    D3D12DDIARG_OPENHEAP_0003 open{};
    open.NumAllocations = 1;
    open.pOpenAllocationInfo = &allocation;
    const D3D12DDI_HEAP_AND_RESOURCE_SIZES created =
        core.pfnCalcPrivateHeapAndResourceSizes(no_device, nullptr, nullptr, no_session);
    const D3D12DDI_HEAP_AND_RESOURCE_SIZES opened =
        core.pfnCalcPrivateOpenedHeapAndResourceSizes(no_device, &open, no_session);
    check(opened.Heap == created.Heap && opened.Resource == created.Resource && opened.Resource > 64,
          "opened private sizes: the records a create builds, not a fail-safe's 64 bytes");
    check(core.pfnOpenHeapAndResource(no_device, &open, no_heap, no_rt, no_session, no_resource) == E_OUTOFMEMORY,
          "OpenHeapAndResource: refused with E_OUTOFMEMORY, the device survives");
    check(core.pfnOpenHeapAndResource(no_device, nullptr, no_heap, no_rt, no_session, no_resource) == E_OUTOFMEMORY,
          "OpenHeapAndResource: a missing argument is refused the same way");
    check(core.pfnCreateHeapAndResource(no_device, nullptr, no_heap, no_rt, nullptr, nullptr, no_session,
                                        no_resource) == E_OUTOFMEMORY,
          "CreateHeapAndResource: an unresolvable device is refused with E_OUTOFMEMORY");

    // BD-075 again, for the creation slots of the pipeline library (D86, D88, D90) and for the two that are still
    // fail-safes, D102 CreateMetaCommand and D117 CreateSamplerFeedbackUnorderedAccessView. Each must refuse the
    // way a creation that ran out of memory refuses, in its return value and, for the void one, in what it
    // reports. An E_NOTIMPL there is outside the runtime's AllowOutOfMemory category and costs the device. The
    // three library slots are implemented now (pipelines.cpp); every refusal they decide is clamped the same way,
    // and here they refuse a handle that names no live library of this device.
    g_context.hooks.size = sizeof(g_context.hooks);
    g_context.hooks.report_device_error = device_error;
    const D3D12DDI_HDEVICE device{&g_context};
    const D3D12DDI_HPIPELINELIBRARY no_library{};
    const D3D12DDI_HPIPELINESTATE no_pipeline{};
    check(core.pfnCreatePipelineLibrary(device, nullptr, no_library) == E_OUTOFMEMORY,
          "D86 CreatePipelineLibrary: a refused create answers E_OUTOFMEMORY, not E_NOTIMPL");
    check(core.pfnAddPipelineStateToLibrary(device, no_library, no_pipeline, 0) == E_OUTOFMEMORY,
          "D88 AddPipelineStateToLibrary: E_OUTOFMEMORY");
    check(core.pfnSerializeLibrary(device, no_library, nullptr) == E_OUTOFMEMORY, "D90 SerializeLibrary: E_OUTOFMEMORY");
    // D85 answers the size of the library record itself, not the header's worth of the fail-safe's calc, and D89
    // is a size query with no error channel: an unknown library is 0 and reports nothing at all.
    const D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 empty_library{};
    g_reported = S_OK;
    const SIZE_T library_size = core.pfnCalcPrivatePipelineLibrarySize(device, &empty_library);
    const SIZE_T serialized = core.pfnCalcSerializedLibrarySize(device, no_library);
    check(library_size == sizeof(engine_ddi::PipelineLibraryRecord) && serialized == 0 && g_reported == S_OK,
          "D85/D89 pipeline library sizes: the library record of %zu bytes, and an unknown library serializes to "
          "0 with nothing reported (reported %08lx)", static_cast<size_t>(library_size),
          static_cast<unsigned long>(g_reported));
    const GUID no_command{};
    check(core.pfnCreateMetaCommand(device, no_command, 0, nullptr, 0, D3D12DDI_HMETACOMMAND_0052{},
                                    D3D12DDI_HRTMETACOMMAND_0052{}) == E_OUTOFMEMORY,
          "D102 CreateMetaCommand: E_OUTOFMEMORY");
    g_reported = S_OK;
    core.pfnCreateSamplerFeedbackUnorderedAccessView(device, no_resource, no_resource,
                                                     D3D12DDI_CPU_DESCRIPTOR_HANDLE{});
    check(g_reported == E_INVALIDARG,
          "D117 CreateSamplerFeedbackUnorderedAccessView: implemented slot refuses zero dest with E_INVALIDARG (reported %08lx)",
          static_cast<unsigned long>(g_reported));

    // D83 RetrieveShaderComment (BD-582): engine-ddi carries no pipeline comment and returns DXGI_ERROR_NOT_FOUND
    // with count 0 across all paths (size query, filled buffer, zero capacity, and invalid handles), leaving the
    // caller buffer untouched and reporting no device error so D3D12Core's HRESULT filter never removes the device.
    g_reported = S_OK;
    engine_ddi::PipelineRecord pipeline{};
    pipeline.h = engine_ddi::RecordHeader{engine_ddi::Tag::PipelineState, 0, nullptr, &g_context};
    const D3D12DDI_HPIPELINESTATE live_pipeline{&pipeline};
    WCHAR comment[4] = {L'x', L'x', L'x', L'x'};
    SIZE_T comment_chars = 4;
    const HRESULT wrote = core.pfnRetrieveShaderComment(device, live_pipeline, comment, &comment_chars);
    check(wrote == DXGI_ERROR_NOT_FOUND && comment_chars == 0 && comment[0] == L'x' && comment[1] == L'x' &&
              g_reported == S_OK,
          "D83 RetrieveShaderComment: no comment returns DXGI_ERROR_NOT_FOUND with count 0 and leaves buffer untouched "
          "(hr %08lx, count %zu, reported %08lx)", static_cast<unsigned long>(wrote),
          static_cast<size_t>(comment_chars), static_cast<unsigned long>(g_reported));
    comment_chars = 4;
    const HRESULT queried = core.pfnRetrieveShaderComment(device, live_pipeline, nullptr, &comment_chars);
    const SIZE_T queried_chars = comment_chars;
    comment_chars = 0;
    const HRESULT no_room = core.pfnRetrieveShaderComment(device, live_pipeline, comment, &comment_chars);
    check(queried == DXGI_ERROR_NOT_FOUND && queried_chars == 0 && no_room == DXGI_ERROR_NOT_FOUND &&
              comment_chars == 0 && g_reported == S_OK,
          "D83: null buffer and zero-capacity buffer both return DXGI_ERROR_NOT_FOUND with count 0 (hr %08lx and %08lx)",
          static_cast<unsigned long>(queried), static_cast<unsigned long>(no_room));
    comment_chars = 4;
    check(core.pfnRetrieveShaderComment(device, no_pipeline, comment, &comment_chars) == DXGI_ERROR_NOT_FOUND &&
              comment_chars == 0 &&
              core.pfnRetrieveShaderComment(device, live_pipeline, comment, nullptr) == DXGI_ERROR_NOT_FOUND &&
              core.pfnRetrieveShaderComment(D3D12DDI_HDEVICE{}, live_pipeline, comment, &comment_chars) ==
                  DXGI_ERROR_NOT_FOUND &&
              comment_chars == 0 && g_reported == S_OK,
          "D83: invalid device, invalid pipeline handle, and null count all return DXGI_ERROR_NOT_FOUND without device "
          "error (reported %08lx)", static_cast<unsigned long>(g_reported));

    // D76 CheckSubresourceInfo (resources.cpp): the two shapes whose memory layout is known here, and the third
    // shape, which is answered with zeros and no error code at all. An E_NOTIMPL from this slot would be the
    // BD-075 signature again: the reference allows this void query no error code, so the runtime would take one
    // as critical and remove the device.
    using engine_ddi::RecordHeader;
    using engine_ddi::ResourceRecord;
    using engine_ddi::Tag;
    ResourceRecord buffer{}, primary{}, image{};
    buffer.h = RecordHeader{Tag::Resource, 0, nullptr, &g_context};
    buffer.desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.desc.Width = 4096;
    primary.h = buffer.h;
    primary.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    primary.desc.Width = 1920;
    primary.desc.Height = 1080;
    primary.desc.DepthOrArraySize = 1;
    primary.desc.MipLevels = 1;
    primary.desc.SampleDesc.Count = 1;
    primary.desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    primary.linear_row_pitch = 7936;                    // what the shell's linear surface query answered
    image = primary;
    image.linear_row_pitch = 0;                         // an ordinary image: no layout of its own is known
    image.desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    const auto subresource_info = [&](ResourceRecord* r, UINT index) {
        D3D12DDI_SUBRESOURCE_INFO out;
        std::memset(&out, 0xEE, sizeof(out));
        g_reported = S_OK;
        core.pfnCheckSubresourceInfo(device, D3D12DDI_HRESOURCE{r}, index, &out);
        return out;
    };
    {
        const D3D12DDI_SUBRESOURCE_INFO out = subresource_info(&buffer, 0);
        check(g_reported == S_OK && out.Offset == 0 && out.RowStride == 4096 && out.DepthStride == 4096 &&
                  !out.RowBytePreSwizzleOffset && !out.ColumnPreSwizzleOffset && !out.DepthPreSwizzleOffset,
              "D76 CheckSubresourceInfo: a buffer is one row of its width from its first byte, nothing swizzled "
              "(strides %llu and %llu, reported %08lx)", static_cast<unsigned long long>(out.RowStride),
              static_cast<unsigned long long>(out.DepthStride), static_cast<unsigned long>(g_reported));
    }
    {
        const D3D12DDI_SUBRESOURCE_INFO out = subresource_info(&primary, 0);
        check(g_reported == S_OK && out.Offset == 0 && out.RowStride == 7936 &&
                  out.DepthStride == uint64_t{7936} * 1080 && !out.RowBytePreSwizzleOffset &&
                  !out.ColumnPreSwizzleOffset && !out.DepthPreSwizzleOffset,
              "D76: the linear primary is its surface's row pitch and a plane of Height rows (strides %llu and "
              "%llu, reported %08lx)", static_cast<unsigned long long>(out.RowStride),
              static_cast<unsigned long long>(out.DepthStride), static_cast<unsigned long>(g_reported));
    }
    {
        const D3D12DDI_SUBRESOURCE_INFO out = subresource_info(&image, 0);
        check(g_reported == S_OK && out.Offset == 0 && out.RowStride == 0 && out.DepthStride == 0 &&
                  !out.RowBytePreSwizzleOffset && !out.ColumnPreSwizzleOffset && !out.DepthPreSwizzleOffset,
              "D76: an image with no known layout is answered with zeros and no error code (reported %08lx)",
              static_cast<unsigned long>(g_reported));
    }
    {
        const D3D12DDI_SUBRESOURCE_INFO out = subresource_info(&buffer, 1);
        check(g_reported == E_INVALIDARG && out.RowStride == 0 && out.DepthStride == 0,
              "D76: a subresource index the resource does not have is E_INVALIDARG with the answer zeroed "
              "(reported %08lx)", static_cast<unsigned long>(g_reported));
    }
    {
        const D3D12DDI_SUBRESOURCE_INFO out = subresource_info(nullptr, 0);
        check(g_reported == E_INVALIDARG && out.RowStride == 0,
              "D76: an unknown resource handle is E_INVALIDARG (reported %08lx)",
              static_cast<unsigned long>(g_reported));
    }
    g_reported = S_OK;
    core.pfnCheckSubresourceInfo(device, D3D12DDI_HRESOURCE{&buffer}, 0, nullptr);
    check(g_reported == E_INVALIDARG, "D76: no out structure is E_INVALIDARG (reported %08lx)",
          static_cast<unsigned long>(g_reported));

    // The initial barrier layout of a create (internal.h, legacy_initial_state; resources.cpp, initial_layout).
    // The five DDI-only layouts name a legacy state, every value the API has as well is passed to the engine as
    // it is (S_FALSE, and the create's cast to D3D12_BARRIER_LAYOUT is then an identity), and a value the DDI does
    // not define is refused. The DDI-only GENERIC_READ layout is the one that is not a 0x80000000 special, and
    // before this check it was taken for an API value and cast into the engine's create as 31.
    {
        using engine_ddi::legacy_initial_state;
        struct Classified {
            HRESULT first;
            D3D12_RESOURCE_STATES second;
        };
        const auto classify = [](D3D12DDI_BARRIER_LAYOUT layout) {
            D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
            const HRESULT hr = legacy_initial_state(layout, &state);
            return Classified{hr, state};
        };
        const auto generic = classify(D3D12DDI_BARRIER_LAYOUT_LEGACY_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE);
        check(generic.first == S_OK && generic.second == D3D12_RESOURCE_STATE_GENERIC_READ,
              "initial layout: the DDI's own GENERIC_READ layout is the legacy state GENERIC_READ, not an API "
              "layout (hr %08lx, state %08x)", static_cast<unsigned long>(generic.first),
              static_cast<unsigned>(generic.second));
        const auto copy_source = classify(D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_SOURCE);
        const auto copy_dest = classify(D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST);
        const auto shader = classify(D3D12DDI_BARRIER_LAYOUT_LEGACY_SHADER_RESOURCE);
        const auto pixel = classify(D3D12DDI_BARRIER_LAYOUT_LEGACY_PIXEL_SHADER_RESOURCE);
        check(copy_source.first == S_OK && copy_source.second == D3D12_RESOURCE_STATE_COPY_SOURCE &&
                  copy_dest.first == S_OK && copy_dest.second == D3D12_RESOURCE_STATE_COPY_DEST &&
                  shader.first == S_OK &&
                  shader.second == (D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) &&
                  pixel.first == S_OK && pixel.second == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
              "initial layout: the four special layouts keep their legacy states");
        const auto undefined = classify(D3D12DDI_BARRIER_LAYOUT_UNDEFINED);
        const auto common = classify(D3D12DDI_BARRIER_LAYOUT_COMMON);
        const auto video = classify(D3D12DDI_BARRIER_LAYOUT_VIDEO_QUEUE_COMMON);
        check(undefined.first == S_FALSE && common.first == S_FALSE && video.first == S_FALSE,
              "initial layout: UNDEFINED, COMMON and the last shared layout are the engine's to take as they are "
              "(hr %08lx, %08lx, %08lx)", static_cast<unsigned long>(undefined.first),
              static_cast<unsigned long>(common.first), static_cast<unsigned long>(video.first));
        const auto past = classify(static_cast<D3D12DDI_BARRIER_LAYOUT>(
            static_cast<unsigned>(D3D12DDI_BARRIER_LAYOUT_LEGACY_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE) + 1));
        const auto beyond = classify(static_cast<D3D12DDI_BARRIER_LAYOUT>(
            static_cast<unsigned>(D3D12DDI_BARRIER_LAYOUT_LEGACY_PIXEL_SHADER_RESOURCE) + 1));
        check(past.first == E_INVALIDARG && beyond.first == E_INVALIDARG,
              "initial layout: a value the DDI does not define is E_INVALIDARG on either side of the boundary "
              "(hr %08lx and %08lx)", static_cast<unsigned long>(past.first),
              static_cast<unsigned long>(beyond.first));
    }

    // Retire hand-off (set_retire_policy): the refusals that need no context, and the decision itself.
    engine_ddi::RetirePolicy policy{sizeof(policy), 1, 256, 250};
    check(engine_ddi::set_retire_policy(nullptr, &policy) == E_INVALIDARG, "retire policy: null context refused");
    using engine_ddi::retire_defers;
    check(!retire_defers(false, 5, 256, 1000, 990, 250), "retire policy: off never defers");
    check(!retire_defers(true, 0, 256, 1000, 990, 250), "retire policy: nothing pending, nothing to defer");
    check(retire_defers(true, 5, 256, 1000, 990, 250) && retire_defers(true, 255, 256, 1000, 751, 250),
          "retire policy: under both bounds a submission defers");
    check(!retire_defers(true, 256, 256, 1000, 990, 250) && !retire_defers(true, 4000, 256, 1000, 990, 250),
          "retire policy: the backlog bound makes a submission run the sequence");
    check(!retire_defers(true, 5, 256, 1000, 750, 250) && !retire_defers(true, 5, 256, 100000, 990, 250),
          "retire policy: the age bound makes a submission run the sequence");
    check(!retire_defers(true, 5, 256, 1000, 0, 250), "retire policy: before any resource DDI's pass it never defers");
    check(!retire_defers(true, 5, 256, 990, 1000, 250), "retire policy: a tick ahead of now does not defer");

    // V16 (BD-430): CheckResourceAllocationInfo and CheckSubresourceInfo with a populated SurfaceLayoutTable
    // and QueryImageSurface.
    {
        check(engine_ddi::set_surface_layouts(nullptr, nullptr) == E_INVALIDARG,
              "V16 set_surface_layouts: null context and caps refused");

        // Build a 2-equation + LINEAR layout table in g_context (3 patterns: 0, 1, LINEAR 2; 9 layouts: 3 single + 6 pairs).
        BC250_VKD3D_SURFACE_EQUATION eqs[2]{};
        for (UINT32 e = 0; e < 2; ++e) {
            eqs[e].NumBits = 16;
            for (UINT32 b = 0; b < 16; ++b)
                eqs[e].Terms[0][b] = {1, static_cast<UINT8>(b < 8 ? 0 : 1), static_cast<UINT8>(b < 8 ? b : b - 8), 0};
            if (e == 1) eqs[e].Terms[1][15] = {1, 2, 0, 0};
        }
        check(g_context.surface_layouts.build(eqs, 2) && g_context.surface_layouts.swizzle_count() == 3 &&
                  g_context.surface_layouts.layout_count() == 9,
              "V16 surface layouts: test table built (9 layouts, 3 patterns: eq0 + eq1 + LINEAR)");

        struct StubAllocDevice final : ID3D12Device8 {
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
            ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
            ULONG STDMETHODCALLTYPE Release() override { return 1; }
            HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
            UINT STDMETHODCALLTYPE GetNodeCount() override { return 1; }
            HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE, ID3D12CommandAllocator*, ID3D12PipelineState*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE, void*, UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
            UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override { return 0; }
            HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT, const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
            void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
            void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
            void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
            void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
            void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
            void STDMETHODCALLTYPE CopyDescriptors(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
            void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
            D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT, UINT, const D3D12_RESOURCE_DESC*) override {
                return {65536, 65536};
            }
            D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE) override { return {}; }
            HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR, HANDLE*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateFence(UINT64, D3D12_FENCE_FLAGS, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return S_OK; }
            void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC*, UINT, UINT, UINT64, D3D12_PLACED_SUBRESOURCE_FOOTPRINT*, UINT*, UINT64*, UINT64*) override {}
            HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID, void**) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT*, D3D12_PACKED_MIP_INFO*, D3D12_TILE_SHAPE*, UINT*, UINT, D3D12_SUBRESOURCE_TILING*) override {}
            LUID STDMETHODCALLTYPE GetAdapterLuid() override { return {}; }
            HRESULT STDMETHODCALLTYPE CreatePipelineLibrary(const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetEventOnMultipleFenceCompletion(ID3D12Fence* const*, const UINT64*, UINT, D3D12_MULTIPLE_FENCE_WAIT_FLAGS, HANDLE) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetResidencyPriority(UINT, ID3D12Pageable* const*, const D3D12_RESIDENCY_PRIORITY*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE OpenExistingHeapFromAddress(const void*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE OpenExistingHeapFromFileMapping(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE EnqueueMakeResident(D3D12_RESIDENCY_FLAGS, UINT, ID3D12Pageable* const*, ID3D12Fence*, UINT64) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT, D3D12_COMMAND_LIST_TYPE, D3D12_COMMAND_LIST_FLAGS, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession(const D3D12_PROTECTED_RESOURCE_SESSION_DESC*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateCommittedResource1(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateHeap1(const D3D12_HEAP_DESC*, ID3D12ProtectedResourceSession*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateReservedResource1(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void**) override { return E_NOTIMPL; }
            D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo1(UINT, UINT, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_ALLOCATION_INFO1*) override { return {}; }
            HRESULT STDMETHODCALLTYPE CreateLifetimeTracker(ID3D12LifetimeOwner*, REFIID, void**) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE RemoveDevice() override {}
            HRESULT STDMETHODCALLTYPE EnumerateMetaCommands(UINT*, D3D12_META_COMMAND_DESC*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE EnumerateMetaCommandParameters(REFGUID, D3D12_META_COMMAND_PARAMETER_STAGE, UINT*, UINT*, D3D12_META_COMMAND_PARAMETER_DESC*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateMetaCommand(REFGUID, UINT, const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateStateObject(const D3D12_STATE_OBJECT_DESC*, REFIID, void**) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE GetRaytracingAccelerationStructurePrebuildInfo(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS*, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO*) override {}
            D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS STDMETHODCALLTYPE CheckDriverMatchingIdentifier(D3D12_SERIALIZED_DATA_TYPE, const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER*) override { return D3D12_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE; }
            HRESULT STDMETHODCALLTYPE SetBackgroundProcessingMode(D3D12_BACKGROUND_PROCESSING_MODE, D3D12_MEASUREMENTS_ACTION, HANDLE, BOOL*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE AddToStateObject(const D3D12_STATE_OBJECT_DESC*, ID3D12StateObject*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession1(const D3D12_PROTECTED_RESOURCE_SESSION_DESC1*, REFIID, void**) override { return E_NOTIMPL; }
            D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo2(UINT, UINT, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_ALLOCATION_INFO1*) override {
                return {65536, 65536};
            }
            HRESULT STDMETHODCALLTYPE CreateCommittedResource2(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void**) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreatePlacedResource1(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE CreateSamplerFeedbackUnorderedAccessView(ID3D12Resource*, ID3D12Resource*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
            void STDMETHODCALLTYPE GetCopyableFootprints1(const D3D12_RESOURCE_DESC1*, UINT, UINT, UINT64, D3D12_PLACED_SUBRESOURCE_FOOTPRINT*, UINT*, UINT64*, UINT64*) override {}
        } stub_dev;

        auto& s_query_hr = g_stub_surface_hr;
        auto& s_tile_swizzle = g_stub_tile_swizzle;

        g_context.device = &stub_dev;
        g_context.device8 = &stub_dev;
        g_context.funcs.QueryImageSurface = stub_query_image_surface;

        D3D12DDIARG_CREATERESOURCE_0088 res{};
        res.ResourceType = D3D12DDI_RT_TEXTURE2D;
        res.Width = 256;
        res.Height = 256;
        res.DepthOrArraySize = 3;
        res.MipLevels = 2;
        res.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        res.SampleDesc = {1, 0};
        res.Layout = D3D12DDI_TL_UNDEFINED;
        D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 alloc{};
        s_query_hr = S_OK;
        s_tile_swizzle = 0;
        core.pfnCheckResourceAllocationInfo(device, &res, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &alloc);
        bool transitions_max = true;
        for (UINT8 t : alloc.MipLevelSwizzleTransition)
            if (t != UINT8_MAX) transitions_max = false;
        for (UINT8 t : alloc.PlaneSliceSwizzleTransition)
            if (t != UINT8_MAX) transitions_max = false;
        check(alloc.ResourceDataSize == 65536 && alloc.Layout == D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 &&
                  transitions_max,
              "V16 CheckResourceAllocationInfo: resolves UNDEFINED to 0x100 with UINT8_MAX transitions (layout 0x%x)",
              static_cast<unsigned>(alloc.Layout));

        // Passing the resolved device-dependent layout back is accepted.
        res.Layout = D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0;
        D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 alloc2{};
        core.pfnCheckResourceAllocationInfo(device, &res, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &alloc2);
        check(alloc2.ResourceDataSize == 65536 && alloc2.Layout == D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0,
              "V16 CheckResourceAllocationInfo: device-dependent layout 0x100 accepted (size %llu, layout 0x%x)",
              static_cast<unsigned long long>(alloc2.ResourceDataSize), static_cast<unsigned>(alloc2.Layout));

        // Unknown device-dependent layout is refused (UINT64_MAX).
        res.Layout = static_cast<D3D12DDI_TEXTURE_LAYOUT>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 + 99);
        D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 alloc_bad{};
        core.pfnCheckResourceAllocationInfo(device, &res, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &alloc_bad);
        check(alloc_bad.ResourceDataSize == UINT64_MAX,
              "V16 CheckResourceAllocationInfo: unknown device-dependent layout refused");

        // Non-zero TileSwizzle falls back to UNDEFINED.
        res.Layout = D3D12DDI_TL_UNDEFINED;
        s_tile_swizzle = 3;
        D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 alloc_xor{};
        core.pfnCheckResourceAllocationInfo(device, &res, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &alloc_xor);
        check(alloc_xor.ResourceDataSize == 65536 && alloc_xor.Layout == D3D12DDI_TL_UNDEFINED,
              "V16 CheckResourceAllocationInfo: non-zero TileSwizzle keeps UNDEFINED (layout 0x%x)",
              static_cast<unsigned>(alloc_xor.Layout));

        // CheckSubresourceInfo: tiled 2D array layer 2 mip 1 (subresource 5)
        s_tile_swizzle = 0;
        ResourceRecord tiled{};
        tiled.h = buffer.h;
        tiled.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tiled.desc.Width = 256;
        tiled.desc.Height = 256;
        tiled.desc.DepthOrArraySize = 3;
        tiled.desc.MipLevels = 2;
        tiled.desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        tiled.desc.SampleDesc = {1, 0};
        tiled.desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        const D3D12DDI_SUBRESOURCE_INFO sub5 = subresource_info(&tiled, 5);
        check(g_reported == S_OK && sub5.Offset == 2ull * 0x50000ull + 0x40000ull &&
                  sub5.RowStride == 65536ull && sub5.DepthStride == 0 &&
                  sub5.RowBytePreSwizzleOffset == 64 && sub5.ColumnPreSwizzleOffset == 8 &&
                  sub5.DepthPreSwizzleOffset == 2,
              "V16 CheckSubresourceInfo: tiled 2D array mip tail returns real offset/strides/pre-swizzle "
              "(off %llx, row %llu, pre %u/%u/%u, hr %08lx)",
              static_cast<unsigned long long>(sub5.Offset), static_cast<unsigned long long>(sub5.RowStride),
              sub5.RowBytePreSwizzleOffset, sub5.ColumnPreSwizzleOffset, sub5.DepthPreSwizzleOffset,
              static_cast<unsigned long>(g_reported));
        const D3D12DDI_SUBRESOURCE_INFO sub_oob = subresource_info(&tiled, 6);
        check(g_reported == E_INVALIDARG && sub_oob.Offset == 0 && sub_oob.RowStride == 0,
              "V16 CheckSubresourceInfo: out-of-range subresource 6 reports E_INVALIDARG (hr %08lx)",
              static_cast<unsigned long>(g_reported));
        s_query_hr = E_NOTIMPL;
        const D3D12DDI_SUBRESOURCE_INFO sub_none = subresource_info(&tiled, 0);
        check(g_reported == S_OK && sub_none.Offset == 0 && sub_none.RowStride == 0,
              "V16 CheckSubresourceInfo: E_NOTIMPL from QueryImageSurface falls back to zeros with no error");

        // kStored[] formats (XR_BIAS, AYUV, Y410, Y416, YUY2, Y210, Y216) also resolve
        // device-dependent layouts and exact subresource info via QueryImageSurface.
        s_query_hr = S_OK;
        s_tile_swizzle = 0;
        const DXGI_FORMAT stored_formats[] = {
            DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM, DXGI_FORMAT_AYUV, DXGI_FORMAT_Y410, DXGI_FORMAT_Y416,
            DXGI_FORMAT_YUY2, DXGI_FORMAT_Y210, DXGI_FORMAT_Y216,
        };
        for (DXGI_FORMAT fmt : stored_formats) {
            const engine_ddi::StoredFormat* sf = engine_ddi::stored_format(fmt);
            D3D12DDIARG_CREATERESOURCE_0088 sres{};
            sres.ResourceType = D3D12DDI_RT_TEXTURE2D;
            sres.Width = 256;
            sres.Height = 256;
            sres.DepthOrArraySize = 1;
            sres.MipLevels = 1;
            sres.Format = fmt;
            sres.SampleDesc = {1, 0};
            sres.Layout = D3D12DDI_TL_UNDEFINED;
            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 salloc{};
            core.pfnCheckResourceAllocationInfo(device, &sres, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &salloc);
            check(salloc.ResourceDataSize == 65536 && salloc.Layout == D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0,
                  "V16 CheckResourceAllocationInfo: kStored format %u resolves to 0x100 (layout 0x%x)",
                  static_cast<unsigned>(fmt), static_cast<unsigned>(salloc.Layout));

            ResourceRecord stored_rec{};
            stored_rec.h = buffer.h;
            stored_rec.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            stored_rec.desc.Width = sf ? (256u / sf->pixels) : 256u;
            stored_rec.desc.Height = 256;
            stored_rec.desc.DepthOrArraySize = 1;
            stored_rec.desc.MipLevels = 1;
            stored_rec.desc.Format = sf ? sf->storage : fmt;
            stored_rec.desc.SampleDesc = {1, 0};
            stored_rec.desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            stored_rec.stored_from = fmt;

            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 existing{};
            g_reported = S_OK;
            core.pfnCheckExistingResourceAllocationInfo(device, D3D12DDI_HRESOURCE{&stored_rec}, &existing);
            check(g_reported == S_OK && existing.ResourceDataSize == 65536 &&
                      existing.Layout == D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0,
                  "V16 CheckExistingResourceAllocationInfo: kStored format %u resolves to 0x100 (layout 0x%x)",
                  static_cast<unsigned>(fmt), static_cast<unsigned>(existing.Layout));

            const D3D12DDI_SUBRESOURCE_INFO ssub = subresource_info(&stored_rec, 0);
            check(g_reported == S_OK && ssub.Offset == 0 && ssub.RowStride == 131072ull && ssub.DepthStride == 0,
                  "V16 CheckSubresourceInfo: kStored format %u returns exact stride (row %llu, hr %08lx)",
                  static_cast<unsigned>(fmt), static_cast<unsigned long long>(ssub.RowStride),
                  static_cast<unsigned long>(g_reported));
        }

        // Unsupported odd width for 4:2:2 kStored format (YUY2) is still safely refused.
        {
            D3D12DDIARG_CREATERESOURCE_0088 bad_yuy2{};
            bad_yuy2.ResourceType = D3D12DDI_RT_TEXTURE2D;
            bad_yuy2.Width = 255;
            bad_yuy2.Height = 256;
            bad_yuy2.DepthOrArraySize = 1;
            bad_yuy2.MipLevels = 1;
            bad_yuy2.Format = DXGI_FORMAT_YUY2;
            bad_yuy2.SampleDesc = {1, 0};
            bad_yuy2.Layout = D3D12DDI_TL_UNDEFINED;
            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 bad_alloc{};
            core.pfnCheckResourceAllocationInfo(device, &bad_yuy2, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
                                                &bad_alloc);
            check(bad_alloc.ResourceDataSize == UINT64_MAX,
                  "V16 CheckResourceAllocationInfo: odd-width YUY2 safely refused (UINT64_MAX)");
        }

        // ABI 1.14 QueryImagePlanes: planar YUV (NV12, P010, P016) resolves pair layout with
        // PlaneSliceSwizzleTransition[0] = 1 and returns exact per-plane subresource info with SurfaceOffset.
        g_context.funcs.QueryImagePlanes = stub_query_image_planes;
        s_query_hr = S_OK;
        s_tile_swizzle = 0;
        const DXGI_FORMAT planar_formats[] = {DXGI_FORMAT_NV12, DXGI_FORMAT_P010, DXGI_FORMAT_P016};
        for (DXGI_FORMAT pfmt : planar_formats) {
            D3D12DDIARG_CREATERESOURCE_0088 pres{};
            pres.ResourceType = D3D12DDI_RT_TEXTURE2D;
            pres.Width = 256;
            pres.Height = 256;
            pres.DepthOrArraySize = 2;
            pres.MipLevels = 1;
            pres.Format = pfmt;
            pres.SampleDesc = {1, 0};
            pres.Layout = D3D12DDI_TL_UNDEFINED;
            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 palloc{};
            core.pfnCheckResourceAllocationInfo(device, &pres, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &palloc);
            const D3D12DDI_TEXTURE_LAYOUT expected_pair =
                static_cast<D3D12DDI_TEXTURE_LAYOUT>(D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 + 3);
            check(palloc.ResourceDataSize == 65536 && palloc.Layout == expected_pair &&
                      palloc.PlaneSliceSwizzleTransition[0] == 1 &&
                      palloc.PlaneSliceSwizzleTransition[1] == UINT8_MAX &&
                      palloc.MipLevelSwizzleTransition[0] == UINT8_MAX,
                  "V16 ABI 1.14 CheckResourceAllocationInfo: planar format %u resolves pair layout 0x%x "
                  "with PlaneSliceSwizzleTransition={%u,%u}",
                  static_cast<unsigned>(pfmt), static_cast<unsigned>(palloc.Layout),
                  palloc.PlaneSliceSwizzleTransition[0], palloc.PlaneSliceSwizzleTransition[1]);

            // Passing the resolved planar layout back is accepted.
            pres.Layout = expected_pair;
            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 palloc2{};
            core.pfnCheckResourceAllocationInfo(device, &pres, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
                                                &palloc2);
            check(palloc2.ResourceDataSize == 65536 && palloc2.Layout == expected_pair,
                  "V16 ABI 1.14 CheckResourceAllocationInfo: planar layout 0x%x accepted on create query (fmt %u)",
                  static_cast<unsigned>(palloc2.Layout), static_cast<unsigned>(pfmt));

            ResourceRecord prec{};
            prec.h = buffer.h;
            prec.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            prec.desc.Width = 256;
            prec.desc.Height = 256;
            prec.desc.DepthOrArraySize = 2;
            prec.desc.MipLevels = 1;
            prec.desc.Format = pfmt;
            prec.desc.SampleDesc = {1, 0};
            prec.desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 pexisting{};
            g_reported = S_OK;
            core.pfnCheckExistingResourceAllocationInfo(device, D3D12DDI_HRESOURCE{&prec}, &pexisting);
            check(g_reported == S_OK && pexisting.Layout == expected_pair &&
                      pexisting.PlaneSliceSwizzleTransition[0] == 1 &&
                      pexisting.PlaneSliceSwizzleTransition[1] == UINT8_MAX,
                  "V16 ABI 1.14 CheckExistingResourceAllocationInfo: planar format %u returns 0x%x",
                  static_cast<unsigned>(pfmt), static_cast<unsigned>(pexisting.Layout));

            // per_plane = 1 mip * 2 slices = 2:
            // sub 0 = plane 0 slice 0 (Offset 0); sub 2 = plane 1 slice 0 (Offset 0x100000);
            // sub 3 = plane 1 slice 1 (Offset 0x150000, preZ 1); sub 4 = out of range (E_INVALIDARG).
            const D3D12DDI_SUBRESOURCE_INFO psub0 = subresource_info(&prec, 0);
            const D3D12DDI_SUBRESOURCE_INFO psub2 = subresource_info(&prec, 2);
            const D3D12DDI_SUBRESOURCE_INFO psub3 = subresource_info(&prec, 3);
            check(g_reported == S_OK && psub0.Offset == 0 && psub0.RowStride == 131072ull &&
                      psub2.Offset == 0x100000ull && psub2.RowStride == 131072ull &&
                      psub3.Offset == 0x150000ull && psub3.DepthPreSwizzleOffset == 1,
                  "V16 ABI 1.14 CheckSubresourceInfo: planar format %u plane 0/1 offsets (0x%llx / 0x%llx / 0x%llx)",
                  static_cast<unsigned>(pfmt), static_cast<unsigned long long>(psub0.Offset),
                  static_cast<unsigned long long>(psub2.Offset), static_cast<unsigned long long>(psub3.Offset));
            const D3D12DDI_SUBRESOURCE_INFO psub_oob = subresource_info(&prec, 4);
            check(g_reported == E_INVALIDARG && psub_oob.Offset == 0 && psub_oob.RowStride == 0,
                  "V16 ABI 1.14 CheckSubresourceInfo: planar format %u out-of-range subresource 4 reports E_INVALIDARG",
                  static_cast<unsigned>(pfmt));
        }

        // ABI 1.12/1.13 fallback: when QueryImagePlanes is NULL, single-plane QueryImageSurface still resolves.
        g_context.funcs.QueryImagePlanes = nullptr;
        {
            D3D12DDIARG_CREATERESOURCE_0088 fb{};
            fb.ResourceType = D3D12DDI_RT_TEXTURE2D;
            fb.Width = 256;
            fb.Height = 256;
            fb.DepthOrArraySize = 1;
            fb.MipLevels = 1;
            fb.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            fb.SampleDesc = {1, 0};
            fb.Layout = D3D12DDI_TL_UNDEFINED;
            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 fballoc{};
            core.pfnCheckResourceAllocationInfo(device, &fb, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &fballoc);
            check(fballoc.Layout == D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 &&
                      fballoc.PlaneSliceSwizzleTransition[0] == UINT8_MAX,
                  "V16 ABI 1.12/1.13 fallback: NULL QueryImagePlanes uses QueryImageSurface (layout 0x%x)",
                  static_cast<unsigned>(fballoc.Layout));
        }

        g_context.device = nullptr;
        g_context.device8 = nullptr;
        g_context.funcs.QueryImageSurface = nullptr;
        g_context.funcs.QueryImagePlanes = nullptr;
        g_context.surface_layouts.clear();
    }

    // D91: engine_ddi::object_debug_allocation_info across Heap, Committed, Opened, Placed, Reserved, and other types.
    {
        struct FakeReservedResource final : ID3D12Resource {
            D3D12_GPU_VIRTUAL_ADDRESS va = 0;
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
            ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
            ULONG STDMETHODCALLTYPE Release() override { return 1; }
            HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOINTERFACE; }
            HRESULT STDMETHODCALLTYPE Map(UINT, const D3D12_RANGE*, void**) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE Unmap(UINT, const D3D12_RANGE*) override {}
            D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { return {}; }
            D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override { return va; }
            HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT, UINT) override {
                return E_NOTIMPL;
            }
            HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D12_BOX*) override {
                return E_NOTIMPL;
            }
            HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS*) override {
                return E_NOTIMPL;
            }
        };

        using engine_ddi::Backing;
        using engine_ddi::DescriptorHeapRecord;
        using engine_ddi::DeviceContext;
        using engine_ddi::HeapRecord;
        using engine_ddi::InternalCapturedAllocation;
        using engine_ddi::ObjectDebugAllocationInfo;
        using engine_ddi::QueryHeapRecord;
        using engine_ddi::ResourceKind;
        using engine_ddi::ResourceRecord;
        using engine_ddi::Tag;

        g_reported = S_OK;
        DeviceContext other_context{};
        const auto init_backing = [&](Backing& b, bool is_imported, D3DKMT_HANDLE alloc, uint64_t bytes,
                                      D3DGPU_VIRTUAL_ADDRESS va) {
            b.device = &g_context;
            b.imported = is_imported;
            b.memory.allocation = alloc;
            b.memory.byte_size = bytes;
            b.memory.gpu_va = va;
        };
        Backing imported{};
        init_backing(imported, true, 0x40001234u, 0x80000ull, 0x100000000ull);

        Backing unimported{};
        init_backing(unimported, false, 0, 0, 0);

        Backing zero_alloc{};
        init_backing(zero_alloc, true, 0, 0x80000ull, 0x100000000ull);

        Backing no_va{};
        init_backing(no_va, true, 0x40001234u, 0x80000ull, 0);

        Backing overflow_va{};
        init_backing(overflow_va, true, 0x40001234u, 0x20000ull, UINT64_MAX - 0x1000ull);

        // Heap: imported, no-VA, overflow-VA, unimported, zero-allocation, null backing, invalid/wrong-device.
        HeapRecord heap{{Tag::Heap, 0, nullptr, &g_context}, &imported};
        ObjectDebugAllocationInfo out{};
        HRESULT hr = engine_ddi::object_debug_allocation_info(&g_context, {&heap, D3D12DDI_HT_HEAP}, &out);
        check(hr == S_OK && out.va_count == 1 && out.va[0].start == 0x100000000ull && out.va[0].end == 0x100080000ull &&
                  out.kmt_count == 1 && out.kmt[0].allocation == 0x40001234u && out.kmt[0].offset == 0 &&
                  out.kmt[0].size == 0x80000ull,
              "D91 heap: imported backing reports VA [gpu_va, gpu_va+size) and KMT allocation");

        HeapRecord heap_no_va{{Tag::Heap, 0, nullptr, &g_context}, &no_va};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&heap_no_va, D3D12DDI_HT_HEAP}, &out);
        check(hr == S_OK && out.va_count == 0 && out.kmt_count == 1 && out.kmt[0].allocation == 0x40001234u &&
                  out.kmt[0].size == 0x80000ull,
              "D91 heap: gpu_va == 0 reports KMT only");

        HeapRecord heap_ovf{{Tag::Heap, 0, nullptr, &g_context}, &overflow_va};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&heap_ovf, D3D12DDI_HT_HEAP}, &out);
        check(hr == S_OK && out.va_count == 0 && out.kmt_count == 1 && out.kmt[0].allocation == 0x40001234u,
              "D91 heap: gpu_va + byte_size overflow guards VA and still reports KMT");

        HeapRecord heap_priv{{Tag::Heap, 0, nullptr, &g_context}, &unimported};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&heap_priv, D3D12DDI_HT_HEAP}, &out);
        check(hr == S_FALSE && out.va_count == 0 && out.kmt_count == 0, "D91 heap: unimported backing returns S_FALSE");

        HeapRecord heap_zalloc{{Tag::Heap, 0, nullptr, &g_context}, &zero_alloc};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&heap_zalloc, D3D12DDI_HT_HEAP}, &out);
        check(hr == S_FALSE && out.va_count == 0 && out.kmt_count == 0, "D91 heap: allocation == 0 returns S_FALSE");

        HeapRecord heap_null_b{{Tag::Heap, 0, nullptr, &g_context}, nullptr};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&heap_null_b, D3D12DDI_HT_HEAP}, &out);
        check(hr == E_INVALIDARG && out.va_count == 0 && out.kmt_count == 0, "D91 heap: null backing returns E_INVALIDARG");

        HeapRecord heap_other{{Tag::Heap, 0, nullptr, &other_context}, &imported};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&heap_other, D3D12DDI_HT_HEAP}, &out);
        check(hr == E_INVALIDARG && out.va_count == 0 && out.kmt_count == 0, "D91 heap: wrong device returns E_INVALIDARG");

        HeapRecord heap_poison{{Tag::Poisoned, 0, nullptr, &g_context}, &imported};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&heap_poison, D3D12DDI_HT_HEAP}, &out);
        check(hr == E_INVALIDARG && out.va_count == 0 && out.kmt_count == 0, "D91 heap: poisoned record returns E_INVALIDARG");

        // Committed and Opened resources: report both VA and KMT.
        ResourceRecord committed{};
        committed.h = {Tag::Resource, 0, nullptr, &g_context};
        committed.backing = &imported;
        committed.kind = ResourceKind::Committed;
        committed.alloc_size = imported.memory.byte_size;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&committed, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_OK && out.va_count == 1 && out.va[0].start == 0x100000000ull && out.va[0].end == 0x100080000ull &&
                  out.kmt_count == 1 && out.kmt[0].allocation == 0x40001234u && out.kmt[0].offset == 0 &&
                  out.kmt[0].size == 0x80000ull,
              "D91 committed resource: reports VA and KMT");

        ResourceRecord opened_res = committed;
        opened_res.kind = ResourceKind::Opened;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&opened_res, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_OK && out.va_count == 1 && out.va[0].start == 0x100000000ull && out.va[0].end == 0x100080000ull &&
                  out.kmt_count == 1 && out.kmt[0].allocation == 0x40001234u && out.kmt[0].offset == 0 &&
                  out.kmt[0].size == 0x80000ull,
              "D91 opened resource: reports VA and KMT");

        // Placed resource: VA subrange only (no KMT), with offset, clamping, and overflow guards.
        ResourceRecord placed{};
        placed.h = {Tag::Resource, 0, nullptr, &g_context};
        placed.backing = &imported;
        placed.kind = ResourceKind::Placed;
        placed.offset = 0x20000ull;
        placed.alloc_size = 0x30000ull;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&placed, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_OK && out.va_count == 1 && out.va[0].start == 0x100020000ull && out.va[0].end == 0x100050000ull &&
                  out.kmt_count == 0,
              "D91 placed resource: reports VA subrange [gpu_va+offset, +size) and kmt_count == 0");

        ResourceRecord placed_clamped = placed;
        placed_clamped.offset = 0x60000ull;
        placed_clamped.alloc_size = 0x50000ull; // exceeds remaining 0x20000
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&placed_clamped, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_OK && out.va_count == 1 && out.va[0].start == 0x100060000ull && out.va[0].end == 0x100080000ull &&
                  out.kmt_count == 0,
              "D91 placed resource: clamps alloc_size to backing byte_size - offset");

        ResourceRecord placed_oob = placed;
        placed_oob.offset = imported.memory.byte_size;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&placed_oob, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_FALSE && out.va_count == 0 && out.kmt_count == 0,
              "D91 placed resource: offset >= byte_size returns S_FALSE");

        ResourceRecord placed_ovf = placed;
        placed_ovf.backing = &overflow_va;
        placed_ovf.offset = 0x2000ull;
        placed_ovf.alloc_size = 0x1000ull;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&placed_ovf, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_FALSE && out.va_count == 0 && out.kmt_count == 0,
              "D91 placed resource: gpu_va + offset overflow returns S_FALSE");

        // Reserved buffer vs reserved texture.
        FakeReservedResource fake_res{};
        fake_res.va = 0x200000000ull;
        ResourceRecord reserved_buf{};
        reserved_buf.h = {Tag::Resource, 0, &fake_res, &g_context};
        reserved_buf.kind = ResourceKind::Reserved;
        reserved_buf.desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        reserved_buf.alloc_size = 0x40000ull;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&reserved_buf, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_OK && out.va_count == 1 && out.va[0].start == 0x200000000ull && out.va[0].end == 0x200040000ull &&
                  out.kmt_count == 0,
              "D91 reserved buffer: reports VA [va, va+alloc_size) and kmt_count == 0");

        fake_res.va = 0;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&reserved_buf, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_FALSE && out.va_count == 0 && out.kmt_count == 0, "D91 reserved buffer: zero VA returns S_FALSE");

        fake_res.va = UINT64_MAX - 0x100ull;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&reserved_buf, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_FALSE && out.va_count == 0 && out.kmt_count == 0,
              "D91 reserved buffer: va + alloc_size overflow returns S_FALSE");

        fake_res.va = 0x200000000ull;
        ResourceRecord reserved_tex = reserved_buf;
        reserved_tex.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&reserved_tex, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_FALSE && out.va_count == 0 && out.kmt_count == 0,
              "D91 reserved texture (no captured VA): returns S_FALSE (no VA/KMT)");

        // BD-455: Reserved texture with captured VA reservation(s) reports VA ranges with kmt_count == 0,
        // skipping lazily-created device-global internal BOs (e.g. RADV null_prt.bo) when reservations exist.
        ResourceRecord reserved_tex_va = reserved_tex;
        reserved_tex_va.reserved_alloc_count = 3;
        reserved_tex_va.reserved_allocs[0] = {0u, 0u, 0x210000000ull, 0x100000ull};          // low sparse VA
        reserved_tex_va.reserved_allocs[1] = {0x40009999u, 0u, 0x290000000ull, 0x800000ull}; // device-global null_prt.bo
        reserved_tex_va.reserved_allocs[2] = {0u, 0u, 0x8210000000ull, 0x100000ull};         // high PRT alias VA
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&reserved_tex_va, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_OK && out.va_count == 2 && out.kmt_count == 0 &&
                  out.va[0].start == 0x210000000ull && out.va[0].end == 0x210100000ull &&
                  out.va[1].start == 0x8210000000ull && out.va[1].end == 0x8210100000ull,
              "D91 reserved texture (captured VA + null_prt.bo): reports 2 reserved VA ranges, skips global BO, kmt_count == 0");

        // BD-455: Reserved texture committed fallback (non-sparse format, no ReserveGpuVirtualAddress) reports mapped VA only.
        ResourceRecord reserved_tex_fb = reserved_tex;
        reserved_tex_fb.reserved_alloc_count = 1;
        reserved_tex_fb.reserved_allocs[0] = {0x40009998u, 0u, 0x220000000ull, 0x40000ull};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&reserved_tex_fb, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_OK && out.va_count == 1 && out.kmt_count == 0 &&
                  out.va[0].start == 0x220000000ull && out.va[0].end == 0x220040000ull,
              "D91 reserved texture (committed fallback): reports mapped VA range with kmt_count == 0");

        // BD-455: Reserved texture overflowing VA reservation is guarded cleanly.
        ResourceRecord reserved_tex_ovf = reserved_tex;
        reserved_tex_ovf.reserved_alloc_count = 1;
        reserved_tex_ovf.reserved_allocs[0] = {0u, 0u, UINT64_MAX - 0x1000ull, 0x20000ull};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&reserved_tex_ovf, D3D12DDI_HT_0012_RESOURCE}, &out);
        check(hr == S_FALSE && out.va_count == 0 && out.kmt_count == 0,
              "D91 reserved texture: overflowing VA reservation returns S_FALSE");

        // BD-455 negative control: object_allocation MUST still return S_FALSE for Reserved resources.
        D3DKMT_HANDLE rsv_handle = 0xDEADBEEFu;
        check(engine_ddi::object_allocation(&g_context, {&reserved_tex_va, D3D12DDI_HT_0012_RESOURCE}, &rsv_handle) ==
                      S_FALSE &&
                  rsv_handle == 0,
              "BD-455 residency isolation: object_allocation returns S_FALSE for Reserved texture with captured VA");

        // BD-455: DescriptorHeap and QueryHeap debug allocation info (1 BO, 2 BOs, CPU-only 0 BOs, overflow guard,
        // invalid/poisoned/wrong-device, and negative control that object_allocation still returns S_FALSE).
        DescriptorHeapRecord dh_one{};
        dh_one.h = {Tag::DescriptorHeap, 0, nullptr, &g_context};
        dh_one.alloc_count = 1;
        dh_one.allocs[0] = {0x40005001u, 0u, 0x300000000ull, 0x10000ull};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&dh_one, D3D12DDI_HT_DESCRIPTOR_HEAP}, &out);
        check(hr == S_OK && out.kmt_count == 1 && out.kmt[0].allocation == 0x40005001u && out.kmt[0].offset == 0 &&
                  out.kmt[0].size == 0x10000ull && out.va_count == 1 && out.va[0].start == 0x300000000ull &&
                  out.va[0].end == 0x300010000ull,
              "D91 descriptor heap (1 BO): reports KMT and VA");

        DescriptorHeapRecord dh_two{};
        dh_two.h = {Tag::DescriptorHeap, 0, nullptr, &g_context};
        dh_two.alloc_count = 2;
        dh_two.allocs[0] = {0x40005011u, 0u, 0x310000000ull, 0x20000ull};
        dh_two.allocs[1] = {0x40005012u, 0u, 0x310040000ull, 0x40000ull};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&dh_two, D3D12DDI_HT_DESCRIPTOR_HEAP}, &out);
        check(hr == S_OK && out.kmt_count == 2 && out.va_count == 2 &&
                  out.kmt[0].allocation == 0x40005011u && out.kmt[0].size == 0x20000ull &&
                  out.kmt[1].allocation == 0x40005012u && out.kmt[1].size == 0x40000ull &&
                  out.va[0].start == 0x310000000ull && out.va[0].end == 0x310020000ull &&
                  out.va[1].start == 0x310040000ull && out.va[1].end == 0x310080000ull,
              "D91 descriptor heap (2 BOs): reports both KMT and VA entries in order");

        DescriptorHeapRecord dh_cpu{};
        dh_cpu.h = {Tag::DescriptorHeap, 0, nullptr, &g_context};
        dh_cpu.alloc_count = 0;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&dh_cpu, D3D12DDI_HT_DESCRIPTOR_HEAP}, &out);
        check(hr == S_FALSE && out.kmt_count == 0 && out.va_count == 0,
              "D91 descriptor heap (CPU-only, 0 BOs): returns S_FALSE");

        DescriptorHeapRecord dh_ovf{};
        dh_ovf.h = {Tag::DescriptorHeap, 0, nullptr, &g_context};
        dh_ovf.alloc_count = 2;
        dh_ovf.allocs[0] = {0x40005021u, 0u, UINT64_MAX - 0x1000ull, 0x20000ull}; // VA overflows
        dh_ovf.allocs[1] = {0u, 0u, 0x320000000ull, 0x10000ull};                  // zero KMT handle, valid VA
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&dh_ovf, D3D12DDI_HT_DESCRIPTOR_HEAP}, &out);
        check(hr == S_OK && out.kmt_count == 1 && out.kmt[0].allocation == 0x40005021u &&
                  out.va_count == 1 && out.va[0].start == 0x320000000ull && out.va[0].end == 0x320010000ull,
              "D91 descriptor heap: va + bytes overflow skips overflowing VA while keeping KMT");

        QueryHeapRecord qh_one{};
        qh_one.h = {Tag::QueryHeap, 0, nullptr, &g_context};
        qh_one.alloc_count = 1;
        qh_one.allocs[0] = {0x40006001u, 0u, 0x330000000ull, 0x10000ull};
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&qh_one, D3D12DDI_HT_QUERY_HEAP}, &out);
        check(hr == S_OK && out.kmt_count == 1 && out.kmt[0].allocation == 0x40006001u && out.kmt[0].offset == 0 &&
                  out.kmt[0].size == 0x10000ull && out.va_count == 1 && out.va[0].start == 0x330000000ull &&
                  out.va[0].end == 0x330010000ull,
              "D91 query heap (1 BO): reports KMT and VA");

        QueryHeapRecord qh_empty{};
        qh_empty.h = {Tag::QueryHeap, 0, nullptr, &g_context};
        qh_empty.alloc_count = 0;
        hr = engine_ddi::object_debug_allocation_info(&g_context, {&qh_empty, D3D12DDI_HT_QUERY_HEAP}, &out);
        check(hr == S_FALSE && out.kmt_count == 0 && out.va_count == 0,
              "D91 query heap (0 BOs): returns S_FALSE");

        // Negative control: object_allocation MUST still return S_FALSE for both DescriptorHeap and QueryHeap
        // even when captured internal allocations are present, so MakeResident/Evict never touch RADV BOs.
        D3DKMT_HANDLE res_handle = 0xDEADBEEFu;
        const HRESULT hr_oa_dh =
            engine_ddi::object_allocation(&g_context, {&dh_two, D3D12DDI_HT_DESCRIPTOR_HEAP}, &res_handle);
        const D3DKMT_HANDLE dh_res_handle = res_handle;
        res_handle = 0xDEADBEEFu;
        const HRESULT hr_oa_qh =
            engine_ddi::object_allocation(&g_context, {&qh_one, D3D12DDI_HT_QUERY_HEAP}, &res_handle);
        check(hr_oa_dh == S_FALSE && dh_res_handle == 0 && hr_oa_qh == S_FALSE && res_handle == 0,
              "BD-455 residency isolation: object_allocation returns S_FALSE for DescriptorHeap and QueryHeap");

        // Invalid / poisoned / wrong-device / mismatched-tag DescriptorHeap and QueryHeap handles -> E_INVALIDARG.
        DescriptorHeapRecord dh_other = dh_one;
        dh_other.h.device = &other_context;
        DescriptorHeapRecord dh_poison = dh_one;
        dh_poison.h.tag = Tag::Poisoned;
        QueryHeapRecord qh_other = qh_one;
        qh_other.h.device = &other_context;
        QueryHeapRecord qh_poison = qh_one;
        qh_poison.h.tag = Tag::Poisoned;
        check(engine_ddi::object_debug_allocation_info(&g_context, {nullptr, D3D12DDI_HT_DESCRIPTOR_HEAP}, &out) ==
                      E_INVALIDARG &&
                  engine_ddi::object_debug_allocation_info(&g_context, {&dh_other, D3D12DDI_HT_DESCRIPTOR_HEAP}, &out) ==
                      E_INVALIDARG &&
                  engine_ddi::object_debug_allocation_info(&g_context, {&dh_poison, D3D12DDI_HT_DESCRIPTOR_HEAP}, &out) ==
                      E_INVALIDARG &&
                  engine_ddi::object_debug_allocation_info(&g_context, {&qh_one, D3D12DDI_HT_DESCRIPTOR_HEAP}, &out) ==
                      E_INVALIDARG &&
                  engine_ddi::object_debug_allocation_info(&g_context, {nullptr, D3D12DDI_HT_QUERY_HEAP}, &out) ==
                      E_INVALIDARG &&
                  engine_ddi::object_debug_allocation_info(&g_context, {&qh_other, D3D12DDI_HT_QUERY_HEAP}, &out) ==
                      E_INVALIDARG &&
                  engine_ddi::object_debug_allocation_info(&g_context, {&qh_poison, D3D12DDI_HT_QUERY_HEAP}, &out) ==
                      E_INVALIDARG &&
                  engine_ddi::object_debug_allocation_info(&g_context, {&dh_one, D3D12DDI_HT_QUERY_HEAP}, &out) ==
                      E_INVALIDARG,
              "D91 DescriptorHeap/QueryHeap invalid, wrong-device, poisoned, mismatched-tag: E_INVALIDARG");

        // End-to-end capture hook test through pfnCreateDescriptorHeap / pfnCreateQueryHeap / pfnDestroy*.
        {
            struct FakeDescriptorHeap final : ID3D12DescriptorHeap {
                ULONG refs = 1;
                HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
                ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
                ULONG STDMETHODCALLTYPE Release() override { return --refs; }
                HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
                HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOINTERFACE; }
                D3D12_DESCRIPTOR_HEAP_DESC STDMETHODCALLTYPE GetDesc() override { return {}; }
                D3D12_CPU_DESCRIPTOR_HANDLE STDMETHODCALLTYPE GetCPUDescriptorHandleForHeapStart() override {
                    return {0x1000};
                }
                D3D12_GPU_DESCRIPTOR_HANDLE STDMETHODCALLTYPE GetGPUDescriptorHandleForHeapStart() override {
                    return {0x2000};
                }
            };
            struct FakeQueryHeap final : ID3D12QueryHeap {
                ULONG refs = 1;
                HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
                ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
                ULONG STDMETHODCALLTYPE Release() override { return --refs; }
                HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
                HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOINTERFACE; }
            };
            struct CaptureFakeDevice final : ID3D12Device4 {
                FakeDescriptorHeap dh_sv{};
                FakeDescriptorHeap dh_cpu{};
                FakeQueryHeap qh{};
                FakeReservedResource rsv_tex{};
                HRESULT dh_hr = S_OK;
                HRESULT qh_hr = S_OK;
                HRESULT rsv_hr = S_OK;
                HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
                ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
                ULONG STDMETHODCALLTYPE Release() override { return 1; }
                HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
                UINT STDMETHODCALLTYPE GetNodeCount() override { return 1; }
                HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE, ID3D12CommandAllocator*, ID3D12PipelineState*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE, void*, UINT) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* d, REFIID, void** p) override {
                    if (FAILED(dh_hr)) return dh_hr;
                    *p = (d->Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) ? &dh_sv : &dh_cpu;
                    return S_OK;
                }
                UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override { return 32; }
                HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT, const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
                void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
                void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
                void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
                void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
                void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
                void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
                void STDMETHODCALLTYPE CopyDescriptors(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
                void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE) override {}
                D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT, UINT, const D3D12_RESOURCE_DESC*) override { return {}; }
                D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE) override { return {}; }
                HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR, HANDLE*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateFence(UINT64, D3D12_FENCE_FLAGS, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return S_OK; }
                void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC*, UINT, UINT, UINT64, D3D12_PLACED_SUBRESOURCE_FOOTPRINT*, UINT*, UINT64*, UINT64*) override {}
                HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC*, REFIID, void** p) override {
                    if (FAILED(qh_hr)) return qh_hr;
                    *p = &qh;
                    return S_OK;
                }
                HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID, void**) override { return E_NOTIMPL; }
                void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT*, D3D12_PACKED_MIP_INFO*, D3D12_TILE_SHAPE*, UINT*, UINT, D3D12_SUBRESOURCE_TILING*) override {}
                LUID STDMETHODCALLTYPE GetAdapterLuid() override { return {}; }
                HRESULT STDMETHODCALLTYPE CreatePipelineLibrary(const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetEventOnMultipleFenceCompletion(ID3D12Fence* const*, const UINT64*, UINT, D3D12_MULTIPLE_FENCE_WAIT_FLAGS, HANDLE) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE SetResidencyPriority(UINT, ID3D12Pageable* const*, const D3D12_RESIDENCY_PRIORITY*) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE OpenExistingHeapFromAddress(const void*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE OpenExistingHeapFromFileMapping(HANDLE, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE EnqueueMakeResident(D3D12_RESIDENCY_FLAGS, UINT, ID3D12Pageable* const*, ID3D12Fence*, UINT64) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT, D3D12_COMMAND_LIST_TYPE, D3D12_COMMAND_LIST_FLAGS, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession(const D3D12_PROTECTED_RESOURCE_SESSION_DESC*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateCommittedResource1(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateHeap1(const D3D12_HEAP_DESC*, ID3D12ProtectedResourceSession*, REFIID, void**) override { return E_NOTIMPL; }
                HRESULT STDMETHODCALLTYPE CreateReservedResource1(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void** p) override {
                    if (FAILED(rsv_hr)) return rsv_hr;
                    *p = &rsv_tex;
                    return S_OK;
                }
                D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo1(UINT, UINT, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_ALLOCATION_INFO1*) override { return {}; }
            } fake_dev;

            struct FakeCaptureState {
                uint32_t calls = 0;
                uint32_t yield_count = 0;
                InternalCapturedAllocation yield[engine_ddi::kMaxDebugAllocations]{};
                static HRESULT APIENTRY hook(void* ctx, engine_ddi::InternalAllocationCaptureBody body, void* body_ctx,
                                             InternalCapturedAllocation* out_arr, uint32_t cap, uint32_t* out_n) {
                    auto* st = static_cast<FakeCaptureState*>(ctx);
                    ++st->calls;
                    const HRESULT r = body(body_ctx);
                    if (SUCCEEDED(r) && out_arr && out_n) {
                        const uint32_t n = st->yield_count < cap ? st->yield_count : cap;
                        for (uint32_t i = 0; i < n; ++i) out_arr[i] = st->yield[i];
                        *out_n = n;
                    }
                    return r;
                }
            } cap_state{};

            check(engine_ddi::set_internal_allocation_capture_hook(nullptr, FakeCaptureState::hook, &cap_state) ==
                      E_INVALIDARG,
                  "BD-455 set_internal_allocation_capture_hook: null context refused");
            check(engine_ddi::set_internal_allocation_capture_hook(&g_context, FakeCaptureState::hook, &cap_state) ==
                      S_OK,
                  "BD-455 set_internal_allocation_capture_hook: installs on DeviceContext");

            g_context.device = &fake_dev;
            g_context.device4 = &fake_dev;

            // Shader-visible CBV/SRV/UAV descriptor heap captures 2 BOs.
            cap_state.yield_count = 2;
            cap_state.yield[0] = {0x40007001u, 0u, 0x340000000ull, 0x20000ull};
            cap_state.yield[1] = {0x40007002u, 0u, 0x340080000ull, 0x40000ull};
            alignas(DescriptorHeapRecord) unsigned char dh_sv_mem[sizeof(DescriptorHeapRecord)]{};
            D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 dh_sv_args{
                D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 64, D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
            check(core.pfnCreateDescriptorHeap(device, &dh_sv_args, {dh_sv_mem}) == S_OK && cap_state.calls == 1,
                  "BD-455 CreateDescriptorHeap (SHADER_VISIBLE): invokes capture hook");
            hr = engine_ddi::object_debug_allocation_info(&g_context, {dh_sv_mem, D3D12DDI_HT_DESCRIPTOR_HEAP}, &out);
            check(hr == S_OK && out.kmt_count == 2 && out.va_count == 2 &&
                      out.kmt[0].allocation == 0x40007001u && out.kmt[1].allocation == 0x40007002u &&
                      out.va[0].start == 0x340000000ull && out.va[1].end == 0x3400C0000ull,
                  "BD-455 CreateDescriptorHeap (SHADER_VISIBLE): captured allocations reported by D91");

            // CPU-only descriptor heap (non-shader-visible) does NOT capture and reports 0 allocations.
            alignas(DescriptorHeapRecord) unsigned char dh_cpu_mem[sizeof(DescriptorHeapRecord)]{};
            D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 dh_cpu_args{
                D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 64, D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE, 0};
            check(core.pfnCreateDescriptorHeap(device, &dh_cpu_args, {dh_cpu_mem}) == S_OK && cap_state.calls == 1,
                  "BD-455 CreateDescriptorHeap (CPU-only): skips capture hook");
            hr = engine_ddi::object_debug_allocation_info(&g_context, {dh_cpu_mem, D3D12DDI_HT_DESCRIPTOR_HEAP}, &out);
            check(hr == S_FALSE && out.kmt_count == 0 && out.va_count == 0,
                  "BD-455 CreateDescriptorHeap (CPU-only): reports 0 KMT and 0 VA");

            // Failed CreateDescriptorHeap leaves record uncommitted.
            fake_dev.dh_hr = E_OUTOFMEMORY;
            alignas(DescriptorHeapRecord) unsigned char dh_fail_mem[sizeof(DescriptorHeapRecord)]{};
            check(core.pfnCreateDescriptorHeap(device, &dh_sv_args, {dh_fail_mem}) == E_OUTOFMEMORY &&
                      engine_ddi::object_debug_allocation_info(&g_context, {dh_fail_mem, D3D12DDI_HT_DESCRIPTOR_HEAP},
                                                               &out) == E_INVALIDARG,
                  "BD-455 failed CreateDescriptorHeap: returns error and leaves record uncommitted");
            fake_dev.dh_hr = S_OK;

            // QueryHeap always captures internal allocation.
            cap_state.yield_count = 1;
            cap_state.yield[0] = {0x40008001u, 0u, 0x350000000ull, 0x10000ull};
            alignas(QueryHeapRecord) unsigned char qh_mem[sizeof(QueryHeapRecord)]{};
            D3D12DDIARG_CREATE_QUERY_HEAP_0001 qh_args{D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 16, 0};
            check(core.pfnCreateQueryHeap(device, &qh_args, {qh_mem}) == S_OK && cap_state.calls == 3,
                  "BD-455 CreateQueryHeap: invokes capture hook");
            hr = engine_ddi::object_debug_allocation_info(&g_context, {qh_mem, D3D12DDI_HT_QUERY_HEAP}, &out);
            check(hr == S_OK && out.kmt_count == 1 && out.kmt[0].allocation == 0x40008001u && out.va_count == 1 &&
                      out.va[0].start == 0x350000000ull && out.va[0].end == 0x350010000ull,
                  "BD-455 CreateQueryHeap: captured allocation reported by D91");

            // Failed CreateQueryHeap leaves record uncommitted.
            fake_dev.qh_hr = E_OUTOFMEMORY;
            alignas(QueryHeapRecord) unsigned char qh_fail_mem[sizeof(QueryHeapRecord)]{};
            check(core.pfnCreateQueryHeap(device, &qh_args, {qh_fail_mem}) == E_OUTOFMEMORY &&
                      engine_ddi::object_debug_allocation_info(&g_context, {qh_fail_mem, D3D12DDI_HT_QUERY_HEAP},
                                                               &out) == E_INVALIDARG,
                  "BD-455 failed CreateQueryHeap: returns error and leaves record uncommitted");
            // BD-501: CreateQueryHeap is AllowOutOfMemory; raw engine E_INVALIDARG / E_FAIL / unsupported type /
            // invalid arguments clamp to E_OUTOFMEMORY and device-removed maps to kDriverDeviceRemoved.
            fake_dev.qh_hr = E_INVALIDARG;
            check(core.pfnCreateQueryHeap(device, &qh_args, {qh_fail_mem}) == E_OUTOFMEMORY &&
                      engine_ddi::object_debug_allocation_info(&g_context, {qh_fail_mem, D3D12DDI_HT_QUERY_HEAP},
                                                               &out) == E_INVALIDARG,
                  "BD-501 CreateQueryHeap: engine E_INVALIDARG clamps to E_OUTOFMEMORY");
            fake_dev.qh_hr = DXGI_ERROR_DEVICE_REMOVED;
            check(core.pfnCreateQueryHeap(device, &qh_args, {qh_fail_mem}) == engine_ddi::kDriverDeviceRemoved,
                  "BD-501 CreateQueryHeap: engine DXGI_ERROR_DEVICE_REMOVED maps to kDriverDeviceRemoved");
            fake_dev.qh_hr = S_OK;
            D3D12DDIARG_CREATE_QUERY_HEAP_0001 qh_bad_count{D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 0, 0};
            check(core.pfnCreateQueryHeap(device, &qh_bad_count, {qh_fail_mem}) == E_OUTOFMEMORY,
                  "BD-501 CreateQueryHeap: Count == 0 clamps to E_OUTOFMEMORY");
            D3D12DDIARG_CREATE_QUERY_HEAP_0001 qh_bad_type{static_cast<D3D12DDI_QUERY_HEAP_TYPE>(99), 4, 0};
            check(core.pfnCreateQueryHeap(device, &qh_bad_type, {qh_fail_mem}) == E_OUTOFMEMORY,
                  "BD-501 CreateQueryHeap: unsupported type clamps to E_OUTOFMEMORY");

            // Reserved Texture2D via CreateHeapAndResource captures VA reservations and reports kmt_count == 0.
            cap_state.yield_count = 2;
            cap_state.yield[0] = {0u, 0u, 0x360000000ull, 0x100000ull};
            cap_state.yield[1] = {0u, 0u, 0x8360000000ull, 0x100000ull};
            alignas(ResourceRecord) unsigned char rsv_mem[sizeof(ResourceRecord)]{};
            D3D12DDIARG_CREATERESOURCE_0088 rsv_args{};
            rsv_args.ResourceType = D3D12DDI_RT_TEXTURE2D;
            rsv_args.Width = 256;
            rsv_args.Height = 256;
            rsv_args.DepthOrArraySize = 1;
            rsv_args.MipLevels = 1;
            rsv_args.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            rsv_args.SampleDesc = {1, 0};
            rsv_args.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
            rsv_args.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_SOURCE;
            const uint32_t calls_before_rsv = cap_state.calls;
            check(core.pfnCreateHeapAndResource(device, nullptr, {}, {}, &rsv_args, nullptr, {}, {rsv_mem}) == S_OK &&
                      cap_state.calls == calls_before_rsv + 1,
                  "BD-455 CreateHeapAndResource (Reserved Texture2D): invokes capture hook");
            hr = engine_ddi::object_debug_allocation_info(&g_context, {rsv_mem, D3D12DDI_HT_0012_RESOURCE}, &out);
            check(hr == S_OK && out.va_count == 2 && out.kmt_count == 0 &&
                      out.va[0].start == 0x360000000ull && out.va[0].end == 0x360100000ull &&
                      out.va[1].start == 0x8360000000ull && out.va[1].end == 0x8360100000ull,
                  "BD-455 CreateHeapAndResource (Reserved Texture2D): captured VA reservations reported by D91");

            // Destroy poisons records and D91 subsequently returns E_INVALIDARG.
            core.pfnDestroyHeapAndResource(device, {}, {rsv_mem});
            core.pfnDestroyDescriptorHeap(device, {dh_sv_mem});
            core.pfnDestroyDescriptorHeap(device, {dh_cpu_mem});
            core.pfnDestroyQueryHeap(device, {qh_mem});
            check(engine_ddi::object_debug_allocation_info(&g_context, {rsv_mem, D3D12DDI_HT_0012_RESOURCE}, &out) ==
                          E_INVALIDARG &&
                      engine_ddi::object_debug_allocation_info(&g_context, {dh_sv_mem, D3D12DDI_HT_DESCRIPTOR_HEAP},
                                                               &out) == E_INVALIDARG &&
                      engine_ddi::object_debug_allocation_info(&g_context, {qh_mem, D3D12DDI_HT_QUERY_HEAP}, &out) ==
                          E_INVALIDARG,
                  "BD-455 Destroy*: poisons Reserved/DescriptorHeap/QueryHeap records so D91 returns E_INVALIDARG");

            check(engine_ddi::set_internal_allocation_capture_hook(&g_context, nullptr, nullptr) == S_OK,
                  "BD-455 set_internal_allocation_capture_hook: clears cleanly");
            g_context.device = nullptr;
            g_context.device4 = nullptr;
        }

        // BD-455: CommandPool / CommandAllocator allocation tag hooks and D91 reporting (0, 1, 6 entries >= 64 KiB,
        // Reset/Destroy poisoning, wrong-device/null handle E_INVALIDARG, and object_allocation residency isolation).
        {
            struct FakeTagQueryState {
                uint32_t expect_tag = 0;
                uint32_t count = 0;
                InternalCapturedAllocation entries[engine_ddi::kMaxDebugAllocations]{};
                static uint32_t APIENTRY query_tag(void* ctx, uint32_t tag, InternalCapturedAllocation* dst,
                                                   uint32_t cap) {
                    auto* st = static_cast<FakeTagQueryState*>(ctx);
                    if (!st || !tag || tag != st->expect_tag) return 0u;
                    const uint32_t n = st->count < cap ? st->count : cap;
                    if (dst) {
                        for (uint32_t i = 0; i < n; ++i) dst[i] = st->entries[i];
                    }
                    return st->count;
                }
            } tag_st{};

            check(engine_ddi::set_allocation_tag_tls_hooks(nullptr, FakeTagQueryState::query_tag, &tag_st) ==
                          E_INVALIDARG &&
                      engine_ddi::set_allocation_tag_tls_hooks(&g_context, FakeTagQueryState::query_tag, nullptr) ==
                          E_INVALIDARG &&
                      engine_ddi::set_allocation_tag_tls_hooks(&g_context, FakeTagQueryState::query_tag, &tag_st) ==
                          S_OK,
                  "BD-455 set_allocation_tag_tls_hooks: validates both contexts, installs cleanly");

            alignas(engine_ddi::CommandPoolRecord) unsigned char cp_mem[sizeof(engine_ddi::CommandPoolRecord)]{};
            const D3D12DDIARG_CREATE_COMMAND_POOL_0040 cp_args{D3D12DDI_COMMAND_POOL_FLAG_NONE};
            check(core.pfnCreateCommandPool(device, &cp_args, {cp_mem}) == S_OK,
                  "BD-455 CreateCommandPool: creates CommandPoolRecord with nonzero alloc_tag");
            auto* cp = reinterpret_cast<engine_ddi::CommandPoolRecord*>(cp_mem);
            check(cp->alloc_tag != 0u, "BD-455 CommandPoolRecord::alloc_tag is nonzero");

            // 0 live BOs -> S_FALSE for both HT_0040_COMMAND_POOL and HT_COMMAND_ALLOCATOR.
            tag_st.expect_tag = cp->alloc_tag;
            tag_st.count = 0;
            check(engine_ddi::object_debug_allocation_info(&g_context, {cp_mem, D3D12DDI_HT_0040_COMMAND_POOL}, &out) ==
                          S_FALSE &&
                      out.kmt_count == 0 && out.va_count == 0 &&
                      engine_ddi::object_debug_allocation_info(&g_context, {cp_mem, D3D12DDI_HT_COMMAND_ALLOCATOR},
                                                               &out) == S_FALSE &&
                      out.kmt_count == 0 && out.va_count == 0,
                  "BD-455 CommandPool with 0 live BOs: D91 returns S_FALSE");

            // 6 live CS IB BOs (>4, 80 KiB each = 480 KiB >= 65536).
            tag_st.count = 6;
            for (uint32_t i = 0; i < 6; ++i) {
                tag_st.entries[i] = {0x40009000u + i, 0u, 0x380000000ull + uint64_t{i} * 0x20000ull, 0x14000ull};
            }
            hr = engine_ddi::object_debug_allocation_info(&g_context, {cp_mem, D3D12DDI_HT_0040_COMMAND_POOL}, &out);
            uint64_t sum_kmt = 0, sum_va = 0;
            for (uint32_t i = 0; i < out.kmt_count; ++i) sum_kmt += out.kmt[i].size;
            for (uint32_t i = 0; i < out.va_count; ++i) sum_va += out.va[i].end - out.va[i].start;
            check(hr == S_OK && out.kmt_count == 6 && out.va_count == 6 && sum_kmt == 6ull * 0x14000ull &&
                      sum_va == 6ull * 0x14000ull && sum_kmt >= 65536ull && out.kmt[5].allocation == 0x40009005u,
                  "BD-455 CommandPool (HT_0040_COMMAND_POOL): D91 reports >4 live BOs summing >= 64 KiB");

            hr = engine_ddi::object_debug_allocation_info(&g_context, {cp_mem, D3D12DDI_HT_COMMAND_ALLOCATOR}, &out);
            check(hr == S_OK && out.kmt_count == 6 && out.va_count == 6 && out.kmt[0].allocation == 0x40009000u,
                  "BD-455 CommandPool (HT_COMMAND_ALLOCATOR): D91 reports same 6 live BOs");

            // Negative control: object_allocation MUST NOT return S_OK or expose internal CS KMT handles.
            D3DKMT_HANDLE cp_res_handle = 0xCAFEu;
            const HRESULT hr_alloc_cp =
                engine_ddi::object_allocation(&g_context, {cp_mem, D3D12DDI_HT_0040_COMMAND_POOL}, &cp_res_handle);
            D3DKMT_HANDLE ca_res_handle = 0xCAFEu;
            const HRESULT hr_alloc_ca =
                engine_ddi::object_allocation(&g_context, {cp_mem, D3D12DDI_HT_COMMAND_ALLOCATOR}, &ca_res_handle);
            check(hr_alloc_cp == E_INVALIDARG && cp_res_handle == 0 && hr_alloc_ca == E_INVALIDARG &&
                      ca_res_handle == 0,
                  "BD-455 residency isolation: object_allocation never returns S_OK for CommandPool/CommandAllocator");

            // Wrong-device and null handle -> E_INVALIDARG.
            check(engine_ddi::object_debug_allocation_info(&other_context, {cp_mem, D3D12DDI_HT_0040_COMMAND_POOL},
                                                           &out) == E_INVALIDARG &&
                      engine_ddi::object_debug_allocation_info(&g_context, {nullptr, D3D12DDI_HT_0040_COMMAND_POOL},
                                                               &out) == E_INVALIDARG &&
                      engine_ddi::object_debug_allocation_info(&g_context, {nullptr, D3D12DDI_HT_COMMAND_ALLOCATOR},
                                                               &out) == E_INVALIDARG,
                  "BD-455 CommandPool wrong-device/null handle: E_INVALIDARG");

            // Destroy poisons record -> E_INVALIDARG.
            core.pfnDestroyCommandPool(device, {cp_mem});
            check(engine_ddi::object_debug_allocation_info(&g_context, {cp_mem, D3D12DDI_HT_0040_COMMAND_POOL}, &out) ==
                          E_INVALIDARG &&
                      engine_ddi::object_debug_allocation_info(&g_context, {cp_mem, D3D12DDI_HT_COMMAND_ALLOCATOR},
                                                               &out) == E_INVALIDARG,
                  "BD-455 DestroyCommandPool: poisons record so D91 returns E_INVALIDARG");

            check(engine_ddi::set_allocation_tag_tls_hooks(&g_context, nullptr, nullptr) == S_OK,
                  "BD-455 set_allocation_tag_tls_hooks: clears cleanly");
        }

        // Other handle types and null/unknown handles return S_FALSE without touching device error state.
        const D3D12DDI_HANDLETYPE other_types[] = {
            D3D12DDI_HT_COMMAND_QUEUE,
            D3D12DDI_HT_PIPELINE_STATE,
            D3D12DDI_HT_0054_STATE_OBJECT,
            static_cast<D3D12DDI_HANDLETYPE>(9999),
        };
        bool others_ok = true;
        for (D3D12DDI_HANDLETYPE type : other_types) {
            out = {};
            out.va_count = 1;
            out.kmt_count = 1;
            out.va[0] = {1, 2};
            out.kmt[0] = {3, 0, 4, 5};
            if (engine_ddi::object_debug_allocation_info(&g_context, {nullptr, type}, &out) != S_FALSE ||
                out.va_count || out.kmt_count || out.va[0].start || out.va[0].end || out.kmt[0].allocation ||
                out.kmt[0].offset || out.kmt[0].size) {
                others_ok = false;
            }
        }
        check(others_ok, "D91 other/unknown handle types: zeroed output and S_FALSE");

        // Null context, null out, null resource handle, wrong-device resource.
        check(engine_ddi::object_debug_allocation_info(nullptr, {&heap, D3D12DDI_HT_HEAP}, &out) == E_INVALIDARG &&
                  engine_ddi::object_debug_allocation_info(&g_context, {&heap, D3D12DDI_HT_HEAP}, nullptr) ==
                      E_INVALIDARG &&
                  engine_ddi::object_debug_allocation_info(&g_context, {nullptr, D3D12DDI_HT_0012_RESOURCE}, &out) ==
                      E_INVALIDARG &&
                  engine_ddi::object_debug_allocation_info(&other_context, {&committed, D3D12DDI_HT_0012_RESOURCE},
                                                           &out) == E_INVALIDARG,
              "D91 invalid context/out/handle/device: E_INVALIDARG");
        check(g_reported == S_OK, "D91 object_debug_allocation_info never reports a device error");
    }

    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
