// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Focused offline host test for Agility SDK 1.621 DebugBreak flags in generic-programs.cpp, linked against the
// native engine-ddi.lib (no GPU, fake ID3D12Device10 + fake partial-graphics engine functions):
//   1. SO-to-PSO mapping (0x80 -> 0x20 ALWAYS_BREAK, 0x100 -> 0x40 FORCE_NOP) for generic graphics and compute.
//   2. Conflict rejection: STATE_OBJECT_CONFIG (0x80) vs subobject FLAGS (0x40), conflicting subobject FLAGS
//      (0x20|0x40), and conflicting STATE_OBJECT_CONFIGs (0x80|0x100 single or dual).
//   3. Linked partial graphics programs (compile_linked_exports) forwarding debug_break_flags to
//      CreateLinkedGraphicsPipeline and refusing conflicts with subobject FLAGS.
//   4. Background specialization snapshot (schedule_specialization) forwarding debug_break_flags to the
//      background CreatePipelineState stream.
//   5. AddToStateObject inheritance of parent->debug_break_flags and conflict rejection when child config
//      contradicts parent's inherited DebugBreak mode.
//   6. A compute generic program keeps the DebugBreak bits and refuses each graphics-only flag
//      (kGraphicsOnlyPipelineFlags), the way create_pipeline_impl refuses them on a compute create.
#include "internal.h"
#include "generic-programs.h"
#include "partial-programs.h"
#include "partial-specialization.h"
#include "fixture-generic-vs.h"
#include "fixture-generic-ps.h"
#include "fixture-cs.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#if !defined(D3D12DDI_BUILD_VERSION_0119)
int main() {
    std::printf("PASSED (skipped: DDI 0119 not defined)\n");
    return 0;
}
#else

using namespace engine_ddi;
namespace sm = native12::sm610;

namespace {

int failures = 0;
void check(bool ok, const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", text);
    failures += ok ? 0 : 1;
}

template <class T> size_t subobject_stride() noexcept {
    struct Pair { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type; T data; };
    constexpr size_t kAlign = sizeof(void*);
    return (sizeof(Pair) + kAlign - 1) / kAlign * kAlign;
}

// Walks a D3D12 pipeline subobject stream and extracts D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS.
bool extract_stream_flags(const D3D12_PIPELINE_STATE_STREAM_DESC* desc, UINT* out_flags) noexcept {
    if (!desc || !desc->pPipelineStateSubobjectStream || !out_flags) return false;
    *out_flags = 0;
    const auto* p = static_cast<const uint8_t*>(desc->pPipelineStateSubobjectStream);
    const auto* end = p + desc->SizeInBytes;
    bool found = false;
    while (p < end) {
        if (static_cast<size_t>(end - p) < sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE)) return false;
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type{};
        std::memcpy(&type, p, sizeof(type));
        size_t stride = 0;
        switch (type) {
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE: stride = subobject_stride<ID3D12RootSignature*>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS: stride = subobject_stride<D3D12_SHADER_BYTECODE>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT: stride = subobject_stride<D3D12_STREAM_OUTPUT_DESC>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND: stride = subobject_stride<D3D12_BLEND_DESC>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK: stride = subobject_stride<UINT>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER: stride = subobject_stride<D3D12_RASTERIZER_DESC>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2: stride = subobject_stride<D3D12_RASTERIZER_DESC2>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL: stride = subobject_stride<D3D12_DEPTH_STENCIL_DESC>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1: stride = subobject_stride<D3D12_DEPTH_STENCIL_DESC1>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2: stride = subobject_stride<D3D12_DEPTH_STENCIL_DESC2>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT: stride = subobject_stride<D3D12_INPUT_LAYOUT_DESC>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE: stride = subobject_stride<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY: stride = subobject_stride<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: stride = subobject_stride<D3D12_RT_FORMAT_ARRAY>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT: stride = subobject_stride<DXGI_FORMAT>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC: stride = subobject_stride<DXGI_SAMPLE_DESC>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK: stride = subobject_stride<UINT>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING: stride = subobject_stride<D3D12_VIEW_INSTANCING_DESC>(); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS: {
            struct Pair { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t; D3D12_PIPELINE_STATE_FLAGS f; };
            stride = subobject_stride<D3D12_PIPELINE_STATE_FLAGS>();
            if (static_cast<size_t>(end - p) < stride) return false;
            D3D12_PIPELINE_STATE_FLAGS f{};
            std::memcpy(&f, p + offsetof(Pair, f), sizeof(f));
            *out_flags = static_cast<UINT>(f);
            found = true;
            break;
        }
        default: return false;
        }
        if (static_cast<size_t>(end - p) < stride) return false;
        p += stride;
    }
    return found && p == end;
}

// Extracts bare DXIL chunk payload words or wraps whole container words matching test-generic-programs.cpp.
std::vector<UINT> container_words(const BYTE* bytes, size_t size) {
    std::vector<UINT> words((size + 3) / 4, 0u);
    std::memcpy(words.data(), bytes, size);
    return words;
}

template <class Iface> class FakeCom : public Iface {
public:
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(Iface)) {
            AddRef();
            *out = static_cast<Iface*>(this);
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override { return refs.fetch_sub(1) - 1; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
};

template <class Iface> class FakeChild : public FakeCom<Iface> {
public:
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override { if (out) *out = nullptr; return E_NOTIMPL; }
};

class FakeRoot : public FakeChild<ID3D12RootSignature> {};
class FakePso : public FakeChild<ID3D12PipelineState> {
public:
    HRESULT STDMETHODCALLTYPE GetCachedBlob(ID3DBlob** out) override { if (out) *out = nullptr; return E_NOTIMPL; }
};

class FakeDevice : public FakeCom<ID3D12Device10> {
public:
    FakeRoot root;
    FakePso pso;
    std::mutex mutex;
    std::condition_variable cv;
    struct LinkCall { UINT flags; BOOL optimize; };
    std::vector<UINT> stream_flags;
    std::vector<UINT> compute_flags;
    std::vector<LinkCall> linked_calls;
    std::vector<UINT> partial_lib_flags;
    unsigned partial_libs = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) || riid == __uuidof(ID3D12Device) ||
            riid == __uuidof(ID3D12Device1) || riid == __uuidof(ID3D12Device2) || riid == __uuidof(ID3D12Device3) ||
            riid == __uuidof(ID3D12Device4) || riid == __uuidof(ID3D12Device5) || riid == __uuidof(ID3D12Device7) ||
            riid == __uuidof(ID3D12Device8) || riid == __uuidof(ID3D12Device10)) {
            AddRef();
            *out = static_cast<ID3D12Device10*>(this);
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC* desc, REFIID riid,
                                                  void** out) override {
        UINT fl = 0xFFFFFFFFu;
        const bool ok = extract_stream_flags(desc, &fl);
        {
            std::lock_guard lock(mutex);
            stream_flags.push_back(ok ? fl : 0xDEAD0001u);
        }
        cv.notify_all();
        return pso.QueryInterface(riid, out);
    }
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, REFIID riid,
                                                         void** out) override {
        {
            std::lock_guard lock(mutex);
            compute_flags.push_back(desc ? static_cast<UINT>(desc->Flags) : 0xDEAD0002u);
        }
        cv.notify_all();
        return pso.QueryInterface(riid, out);
    }
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT, const void*, SIZE_T, REFIID riid, void** out) override {
        return root.QueryInterface(riid, out);
    }
    UINT STDMETHODCALLTYPE GetNodeCount() override { return 1; }
    UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override { return 32; }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE, ID3D12CommandAllocator*, ID3D12PipelineState*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE, void*, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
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
    HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT*, D3D12_PACKED_MIP_INFO*, D3D12_TILE_SHAPE*, UINT*, UINT, D3D12_SUBRESOURCE_TILING*) override {}
    LUID STDMETHODCALLTYPE GetAdapterLuid() override { return {}; }
    HRESULT STDMETHODCALLTYPE CreatePipelineLibrary(const void*, SIZE_T, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetEventOnMultipleFenceCompletion(ID3D12Fence* const*, const UINT64*, UINT, D3D12_MULTIPLE_FENCE_WAIT_FLAGS, HANDLE) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetResidencyPriority(UINT, ID3D12Pageable* const*, const D3D12_RESIDENCY_PRIORITY*) override { return E_NOTIMPL; }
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
    D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS STDMETHODCALLTYPE CheckDriverMatchingIdentifier(D3D12_SERIALIZED_DATA_TYPE, const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER*) override { return D3D12_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED; }
    HRESULT STDMETHODCALLTYPE SetBackgroundProcessingMode(D3D12_BACKGROUND_PROCESSING_MODE, D3D12_MEASUREMENTS_ACTION, HANDLE, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AddToStateObject(const D3D12_STATE_OBJECT_DESC*, ID3D12StateObject*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession1(const D3D12_PROTECTED_RESOURCE_SESSION_DESC1*, REFIID, void**) override { return E_NOTIMPL; }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo2(UINT, UINT, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_ALLOCATION_INFO1*) override { return {}; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource2(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource1(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE CreateSamplerFeedbackUnorderedAccessView(ID3D12Resource*, ID3D12Resource*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE GetCopyableFootprints1(const D3D12_RESOURCE_DESC1*, UINT, UINT, UINT64, D3D12_PLACED_SUBRESOURCE_FOOTPRINT*, UINT*, UINT64*, UINT64*) override {}
    HRESULT STDMETHODCALLTYPE CreateShaderCacheSession(const D3D12_SHADER_CACHE_SESSION_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAGS, D3D12_SHADER_CACHE_CONTROL_FLAGS) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue1(const D3D12_COMMAND_QUEUE_DESC*, REFIID, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource3(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC1*, D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, UINT32, const DXGI_FORMAT*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource2(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1*, D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, UINT32, const DXGI_FORMAT*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateReservedResource2(const D3D12_RESOURCE_DESC*, D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, UINT32, const DXGI_FORMAT*, REFIID, void**) override { return E_NOTIMPL; }
};

HRESULT APIENTRY fake_create_partial(void* dev, const BC250_VKD3D_PARTIAL_GRAPHICS_DESC* desc, void** out) {
    auto* d = static_cast<FakeDevice*>(dev);
    if (!d || !desc || !out) return E_INVALIDARG;
    UINT fl = 0xFFFFFFFFu;
    const bool ok = extract_stream_flags(desc->Stream, &fl);
    {
        std::lock_guard lock(d->mutex);
        d->partial_lib_flags.push_back(ok ? fl : 0xDEAD0003u);
        ++d->partial_libs;
    }
    *out = reinterpret_cast<void*>(static_cast<uintptr_t>(0x1000u + d->partial_libs));
    return S_OK;
}
void APIENTRY fake_addref_partial(void*) {}
void APIENTRY fake_release_partial(void*) {}
HRESULT APIENTRY fake_link_partial(void* dev, const D3D12_PIPELINE_STATE_STREAM_DESC* desc, void* const*, UINT32,
                                   BOOL optimize, REFIID riid, void** out) {
    auto* d = static_cast<FakeDevice*>(dev);
    if (!d || !desc || !out) return E_INVALIDARG;
    UINT fl = 0xFFFFFFFFu;
    const bool ok = extract_stream_flags(desc, &fl);
    {
        std::lock_guard lock(d->mutex);
        d->linked_calls.push_back({ok ? fl : 0xDEAD0004u, optimize});
    }
    d->cv.notify_all();
    return d->pso.QueryInterface(riid, out);
}

D3D12DDI_DEVICE_FUNCS_CORE_0088 g_core{};
DeviceContext* APIENTRY resolve_ctx(D3D12DDI_HDEVICE h) { return static_cast<DeviceContext*>(h.pDrvPrivate); }

struct Env {
    FakeDevice device;
    DeviceContext ctx;
    D3D12DDI_HDEVICE h{};
    std::vector<std::max_align_t> rs_mem;
    D3D12DDI_HROOTSIGNATURE rs{};

    Env() {
        ctx.device = &device;
        ctx.device4 = &device;
        ctx.device5 = &device;
        ctx.device7 = &device;
        ctx.device8 = &device;
        ctx.device10 = &device;
        ctx.ddi_version = 122u;
        ctx.funcs.Size = sizeof(ctx.funcs);
        ctx.funcs.AbiVersion = (1u << 16) | 14u;
        ctx.funcs.CreatePartialGraphicsLibrary = fake_create_partial;
        ctx.funcs.AddRefPartialGraphicsLibrary = fake_addref_partial;
        ctx.funcs.ReleasePartialGraphicsLibrary = fake_release_partial;
        ctx.funcs.CreateLinkedGraphicsPipeline = fake_link_partial;
        h = {&ctx};

        D3D12DDI_ROOT_PARAMETER_0013 param{};
        param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
        param.Descriptor = {0, 0, D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE};
        param.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
        const D3D12DDI_ROOT_SIGNATURE_0013 rs_desc{1, &param, 0, nullptr, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE};
        D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 args{};
        args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1;
        args.pRootSignature_1_1 = &rs_desc;
        const SIZE_T bytes = g_core.pfnCalcPrivateRootSignatureSize(h, &args);
        rs_mem.resize((bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
        rs = {rs_mem.data()};
        (void)g_core.pfnCreateRootSignature(h, &args, rs);
    }
    ~Env() {
        if (rs.pDrvPrivate) g_core.pfnDestroyRootSignature(h, rs);
    }

    struct StateHolder {
        Env* env = nullptr;
        std::vector<std::max_align_t> mem;
        D3D12DDI_HSTATEOBJECT_0054 handle{};
        HRESULT hr = E_FAIL;
        ~StateHolder() {
            if (SUCCEEDED(hr) && handle.pDrvPrivate) g_core.pfnDestroyStateObject(env->h, handle);
        }
    };

    std::unique_ptr<StateHolder> create_so(const D3D12DDIARG_CREATE_STATE_OBJECT_0054& d) {
        auto s = std::make_unique<StateHolder>();
        s->env = this;
        const SIZE_T bytes = g_core.pfnCalcPrivateStateObjectSize(h, &d);
        s->mem.resize((bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
        s->handle = {s->mem.data()};
        s->hr = g_core.pfnCreateStateObject(h, &d, s->handle, {});
        return s;
    }
    std::unique_ptr<StateHolder> add_so(const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072& d) {
        auto s = std::make_unique<StateHolder>();
        s->env = this;
        const SIZE_T bytes = g_core.pfnCalcPrivateAddToStateObjectSize(h, &d);
        s->mem.resize((bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
        s->handle = {s->mem.data()};
        s->hr = g_core.pfnAddToStateObject(h, &d, s->handle, {});
        return s;
    }
};

} // namespace

int main() {
    const FillInfo fi{sizeof(fi), resolve_ctx};
    check(fill_device_core(&g_core, sizeof(g_core), &fi) == S_OK, "fill_device_core succeeds");

    const std::vector<UINT> vs_words = container_words(g_generic_vs, sizeof(g_generic_vs));
    const std::vector<UINT> ps_words = container_words(g_generic_ps, sizeof(g_generic_ps));
    const std::vector<UINT> cs_words = container_words(g_engine_test_cs, sizeof(g_engine_test_cs));

    D3D12DDI_EXPORT_DESC_0054 vs_exp{L"vs_main", L"*", D3D12DDI_EXPORT_FLAG_NONE};
    D3D12DDI_EXPORT_DESC_0054 ps_exp{L"ps_main", L"*", D3D12DDI_EXPORT_FLAG_NONE};
    D3D12DDI_EXPORT_DESC_0054 cs_exp{L"cs_main", L"*", D3D12DDI_EXPORT_FLAG_NONE};
    const D3D12DDI_DXIL_LIBRARY_DESC_0054 vs_lib{vs_words.data(), 1, &vs_exp};
    const D3D12DDI_DXIL_LIBRARY_DESC_0054 ps_lib{ps_words.data(), 1, &ps_exp};
    const D3D12DDI_DXIL_LIBRARY_DESC_0054 cs_lib{cs_words.data(), 1, &cs_exp};
    const D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE topo = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    D3D12DDI_RT_FORMAT_ARRAY rtv{};
    rtv.NumRenderTargets = 1;
    rtv.RTFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;

    // 1. Generic graphics and compute SO-to-PSO DebugBreak mapping (0x80 -> 0x20, 0x100 -> 0x40).
    {
        Env env;
        const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 grs{env.rs};
        auto run_gfx_cs = [&](UINT so_flags, UINT want_pso) {
            D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg{static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(so_flags)};
            LPCWSTR gfx_exports[] = {L"vs_main", L"ps_main"};
            LPCWSTR cs_exports[] = {L"cs_main"};
            D3D12DDI_STATE_SUBOBJECT_0054 subs[8] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &grs},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &vs_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &ps_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &cs_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, &topo},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, nullptr},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, nullptr},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* gfx_states[] = {&subs[5]};
            D3D12DDI_GENERIC_PROGRAM_DESC_0108 gp_gfx{L"gfx_prog", 2, gfx_exports, 1, gfx_states};
            D3D12DDI_GENERIC_PROGRAM_DESC_0108 gp_cs{L"cs_prog", 1, cs_exports, 0, nullptr};
            subs[6].pDesc = &gp_gfx;
            subs[7].pDesc = &gp_cs;
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 d{D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 8, subs};
            const size_t gfx_before = env.device.stream_flags.size();
            const size_t cs_before = env.device.compute_flags.size();
            auto so = env.create_so(d);
            check(so->hr == S_OK && env.device.stream_flags.size() == gfx_before + 1 &&
                      env.device.compute_flags.size() == cs_before + 1 &&
                      env.device.stream_flags.back() == want_pso && env.device.compute_flags.back() == want_pso,
                  "generic SO flags 0x%x -> graphics stream 0x%x and compute desc 0x%x (want 0x%x, hr %08lx)",
                  so_flags, env.device.stream_flags.empty() ? 0u : env.device.stream_flags.back(),
                  env.device.compute_flags.empty() ? 0u : env.device.compute_flags.back(), want_pso,
                  static_cast<unsigned long>(so->hr));
        };
        run_gfx_cs(sm::kStateObjectFlagDebugBreakAlwaysBreak, sm::kPipelineFlagDebugBreakAlwaysBreak);
        run_gfx_cs(sm::kStateObjectFlagDebugBreakForceNop, sm::kPipelineFlagDebugBreakForceNop);
    }

    // 2. Conflict rejection: SO 0x80 vs subobject FLAGS 0x40, subobject FLAGS 0x60, dual SO configs 0x80 + 0x100.
    {
        Env env;
        const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 grs{env.rs};
        LPCWSTR gfx_exports[] = {L"vs_main", L"ps_main"};
        // 2a. SO ALWAYS_BREAK (0x80) vs subobject FLAGS FORCE_NOP (0x40).
        {
            D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg{
                static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(sm::kStateObjectFlagDebugBreakAlwaysBreak)};
            D3D12DDI_PIPELINE_STATE_FLAGS pso_nop =
                static_cast<D3D12DDI_PIPELINE_STATE_FLAGS>(sm::kPipelineFlagDebugBreakForceNop);
            D3D12DDI_STATE_SUBOBJECT_0054 subs[7] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &grs},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &vs_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &ps_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, &topo},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_FLAGS, &pso_nop},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, nullptr},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* states[] = {&subs[4], &subs[5]};
            D3D12DDI_GENERIC_PROGRAM_DESC_0108 gp{L"conflict_so_subobj", 2, gfx_exports, 2, states};
            subs[6].pDesc = &gp;
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 d{D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 7, subs};
            auto so = env.create_so(d);
            check(FAILED(so->hr) && env.device.stream_flags.empty(),
                  "generic conflict: SO 0x80 vs subobject FLAGS 0x40 refused with zero engine creates (hr %08lx)",
                  static_cast<unsigned long>(so->hr));
        }
        // 2b. Subobject FLAGS 0x20|0x40 refused directly.
        {
            D3D12DDI_PIPELINE_STATE_FLAGS pso_both =
                static_cast<D3D12DDI_PIPELINE_STATE_FLAGS>(sm::kPipelineFlagDebugBreakMask);
            D3D12DDI_STATE_SUBOBJECT_0054 subs[6] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &grs},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &vs_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &ps_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, &topo},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_FLAGS, &pso_both},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, nullptr},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* states[] = {&subs[3], &subs[4]};
            D3D12DDI_GENERIC_PROGRAM_DESC_0108 gp{L"conflict_subobj_both", 2, gfx_exports, 2, states};
            subs[5].pDesc = &gp;
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 d{D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 6, subs};
            auto so = env.create_so(d);
            check(FAILED(so->hr) && env.device.stream_flags.empty(),
                  "generic conflict: subobject FLAGS 0x60 refused with zero engine creates (hr %08lx)",
                  static_cast<unsigned long>(so->hr));
        }
        // 2c. Dual STATE_OBJECT_CONFIG (0x80 + 0x100) refused.
        {
            D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg1{
                static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(sm::kStateObjectFlagDebugBreakAlwaysBreak)};
            D3D12DDI_STATE_OBJECT_CONFIG_0054 cfg2{
                static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(sm::kStateObjectFlagDebugBreakForceNop)};
            D3D12DDI_STATE_SUBOBJECT_0054 subs[7] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg1},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &cfg2},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &grs},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &vs_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &ps_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, &topo},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, nullptr},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* states[] = {&subs[5]};
            D3D12DDI_GENERIC_PROGRAM_DESC_0108 gp{L"conflict_dual_cfg", 2, gfx_exports, 1, states};
            subs[6].pDesc = &gp;
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 d{D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 7, subs};
            auto so = env.create_so(d);
            check(FAILED(so->hr) && env.device.stream_flags.empty(),
                  "generic conflict: dual STATE_OBJECT_CONFIG (0x80 + 0x100) refused with zero engine creates (hr %08lx)",
                  static_cast<unsigned long>(so->hr));
        }
    }

    // 3 & 4. Linked partial graphics programs (compile_linked_exports) AND background specialization snapshot
    //        (schedule_specialization) preserve debug_break_flags.
    {
        Env env;
        const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 grs{env.rs};
        // Build a COLLECTION exporting a preraster partial ("part_pre") and a pixel partial ("part_ps").
        D3D12DDI_STATE_OBJECT_CONFIG_0054 col_cfg{D3D12DDI_STATE_OBJECT_FLAG_NONE};
        LPCWSTR pre_exp[] = {L"vs_main"};
        LPCWSTR pix_exp[] = {L"ps_main"};
        D3D12DDI_STATE_SUBOBJECT_0054 col_subs[8] = {
            {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &col_cfg},
            {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &grs},
            {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &vs_lib},
            {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &ps_lib},
            {D3D12DDI_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, &topo},
            {D3D12DDI_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, &rtv},
            {static_cast<D3D12DDI_STATE_SUBOBJECT_TYPE>(37), nullptr},
            {static_cast<D3D12DDI_STATE_SUBOBJECT_TYPE>(37), nullptr},
        };
        const D3D12DDI_STATE_SUBOBJECT_0054* pre_states[] = {&col_subs[4]};
        const D3D12DDI_STATE_SUBOBJECT_0054* pix_states[] = {&col_subs[5]};
        partial::Description pre_desc{L"part_pre", 1, pre_exp, 1, pre_states, partial::ProgramType::Prerasterization};
        partial::Description pix_desc{L"part_ps", 1, pix_exp, 1, pix_states, partial::ProgramType::Pixel};
        col_subs[6].pDesc = &pre_desc;
        col_subs[7].pDesc = &pix_desc;
        const D3D12DDIARG_CREATE_STATE_OBJECT_0054 col_args{D3D12DDI_STATE_OBJECT_TYPE_COLLECTION, 8, col_subs};
        auto col = env.create_so(col_args);
        check(col->hr == S_OK && env.device.partial_libs == 2u,
              "partial collection setup: 2 partial libraries compiled (hr %08lx, libs %u)",
              static_cast<unsigned long>(col->hr), env.device.partial_libs);

        if (col->hr == S_OK) {
            const D3D12DDI_EXISTING_COLLECTION_DESC_0054 imp{col->handle, 0, nullptr};
            LPCWSTR link_names[] = {L"part_pre", L"part_ps"};

            // 3a. Linked partial executable with ALWAYS_BREAK (0x80) -> CreateLinkedGraphicsPipeline receives 0x20.
            {
                D3D12DDI_STATE_OBJECT_CONFIG_0054 exe_cfg{static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(
                    sm::kStateObjectFlagDebugBreakAlwaysBreak | gp::minimal_flag)};
                D3D12DDI_GENERIC_PROGRAM_DESC_0108 link_gp{L"linked_brk", 2, link_names, 0, nullptr};
                D3D12DDI_STATE_SUBOBJECT_0054 exe_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &exe_cfg},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &imp},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, &link_gp},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 exe_args{D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 3, exe_subs};
                const size_t before = env.device.linked_calls.size();
                auto exe = env.create_so(exe_args);
                check(exe->hr == S_OK && env.device.linked_calls.size() == before + 1 &&
                          env.device.linked_calls.back().flags == sm::kPipelineFlagDebugBreakAlwaysBreak &&
                          !env.device.linked_calls.back().optimize,
                      "compile_linked_exports: SO 0x80 -> CreateLinkedGraphicsPipeline stream FLAGS 0x%x (hr %08lx)",
                      env.device.linked_calls.empty() ? 0u : env.device.linked_calls.back().flags,
                      static_cast<unsigned long>(exe->hr));
            }

            // 3b. Linked partial executable with SO ALWAYS_BREAK (0x80) vs subobject FLAGS FORCE_NOP (0x40) -> refused.
            {
                D3D12DDI_STATE_OBJECT_CONFIG_0054 exe_cfg{static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(
                    sm::kStateObjectFlagDebugBreakAlwaysBreak | gp::minimal_flag)};
                D3D12DDI_PIPELINE_STATE_FLAGS pso_nop =
                    static_cast<D3D12DDI_PIPELINE_STATE_FLAGS>(sm::kPipelineFlagDebugBreakForceNop);
                D3D12DDI_STATE_SUBOBJECT_0054 exe_subs[4] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &exe_cfg},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &imp},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_FLAGS, &pso_nop},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, nullptr},
                };
                const D3D12DDI_STATE_SUBOBJECT_0054* states[] = {&exe_subs[2]};
                D3D12DDI_GENERIC_PROGRAM_DESC_0108 link_gp{L"linked_conflict", 2, link_names, 1, states};
                exe_subs[3].pDesc = &link_gp;
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 exe_args{D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 4, exe_subs};
                const size_t before = env.device.linked_calls.size();
                auto exe = env.create_so(exe_args);
                check(FAILED(exe->hr) && env.device.linked_calls.size() == before,
                      "compile_linked_exports: SO 0x80 vs subobject FLAGS 0x40 refused before link (hr %08lx)",
                      static_cast<unsigned long>(exe->hr));
            }

            // 4. Background specialization snapshot (PREFER_MINIMAL_LINK_BACKGROUND_SPECIALIZE + FORCE_NOP 0x100):
            //    both initial CreateLinkedGraphicsPipeline(optimize=FALSE) AND background specialization
            //    CreateLinkedGraphicsPipeline(optimize=TRUE) receive 0x40.
            {
                D3D12DDI_STATE_OBJECT_CONFIG_0054 bg_cfg{static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(
                    sm::kStateObjectFlagDebugBreakForceNop | gp::background_flag)};
                D3D12DDI_GENERIC_PROGRAM_DESC_0108 bg_gp{L"linked_bg", 2, link_names, 0, nullptr};
                D3D12DDI_STATE_SUBOBJECT_0054 bg_subs[3] = {
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &bg_cfg},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &imp},
                    {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, &bg_gp},
                };
                const D3D12DDIARG_CREATE_STATE_OBJECT_0054 bg_args{D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 3, bg_subs};
                const size_t linked_before = env.device.linked_calls.size();
                auto bg = env.create_so(bg_args);
                bool bg_done = false;
                FakeDevice::LinkCall init_call{}, bg_call{};
                if (bg->hr == S_OK) {
                    std::unique_lock lock(env.device.mutex);
                    bg_done = env.device.cv.wait_for(lock, std::chrono::seconds(5),
                        [&] { return env.device.linked_calls.size() >= linked_before + 2; });
                    if (env.device.linked_calls.size() >= linked_before + 1)
                        init_call = env.device.linked_calls[linked_before];
                    if (bg_done) bg_call = env.device.linked_calls[linked_before + 1];
                }
                check(bg->hr == S_OK && init_call.flags == sm::kPipelineFlagDebugBreakForceNop && !init_call.optimize &&
                          bg_done && bg_call.flags == sm::kPipelineFlagDebugBreakForceNop && bg_call.optimize,
                      "schedule_specialization: SO 0x100 -> initial link(opt=%d) 0x%x and background snapshot "
                      "link(opt=%d) 0x%x (hr %08lx, bg_done %d)",
                      init_call.optimize ? 1 : 0, init_call.flags, bg_call.optimize ? 1 : 0, bg_call.flags,
                      static_cast<unsigned long>(bg->hr), bg_done ? 1 : 0);
            }
        }
    }

    // 5. AddToStateObject inheritance of parent->debug_break_flags + conflict rejection.
    {
        Env env;
        const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 grs{env.rs};
        LPCWSTR gfx_exports[] = {L"vs_main", L"ps_main"};
        D3D12DDI_STATE_OBJECT_CONFIG_0054 parent_cfg{static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(
            D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS | sm::kStateObjectFlagDebugBreakAlwaysBreak)};
        D3D12DDI_STATE_SUBOBJECT_0054 p_subs[6] = {
            {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &parent_cfg},
            {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &grs},
            {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &vs_lib},
            {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &ps_lib},
            {D3D12DDI_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, &topo},
            {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, nullptr},
        };
        const D3D12DDI_STATE_SUBOBJECT_0054* p_states[] = {&p_subs[4]};
        D3D12DDI_GENERIC_PROGRAM_DESC_0108 p_gp{L"parent_gp", 2, gfx_exports, 1, p_states};
        p_subs[5].pDesc = &p_gp;
        const D3D12DDIARG_CREATE_STATE_OBJECT_0054 p_args{D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 6, p_subs};
        auto parent = env.create_so(p_args);
        check(parent->hr == S_OK && env.device.stream_flags.size() == 1 &&
                  env.device.stream_flags.back() == sm::kPipelineFlagDebugBreakAlwaysBreak,
              "AddToStateObject parent: SO 0x80 -> 0x20 (hr %08lx)", static_cast<unsigned long>(parent->hr));

        if (parent->hr == S_OK) {
            // 5a. Child with ALLOW_STATE_OBJECT_ADDITIONS alone inherits parent's 0x80 -> child program gets 0x20.
            D3D12DDI_STATE_OBJECT_CONFIG_0054 child_cfg{D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS};
            D3D12DDI_STATE_SUBOBJECT_0054 c_subs[3] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &child_cfg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, &topo},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, nullptr},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* c_states[] = {&c_subs[1]};
            D3D12DDI_GENERIC_PROGRAM_DESC_0108 c_gp{L"child_inherit_gp", 2, gfx_exports, 1, c_states};
            c_subs[2].pDesc = &c_gp;
            const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 add_args{
                D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 3, c_subs, parent->handle};
            const size_t before = env.device.stream_flags.size();
            auto child = env.add_so(add_args);
            check(child->hr == S_OK && env.device.stream_flags.size() == before + 1 &&
                      env.device.stream_flags.back() == sm::kPipelineFlagDebugBreakAlwaysBreak,
                  "AddToStateObject inheritance: child inherits parent 0x80 -> stream FLAGS 0x%x (hr %08lx)",
                  env.device.stream_flags.back(), static_cast<unsigned long>(child->hr));

            // 5b. Child with FORCE_NOP (0x100) conflicts with inherited parent 0x80 -> refused before engine.
            D3D12DDI_STATE_OBJECT_CONFIG_0054 bad_cfg{static_cast<D3D12DDI_STATE_OBJECT_FLAGS>(
                D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS | sm::kStateObjectFlagDebugBreakForceNop)};
            D3D12DDI_STATE_SUBOBJECT_0054 b_subs[3] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &bad_cfg},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, &topo},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, nullptr},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* b_states[] = {&b_subs[1]};
            D3D12DDI_GENERIC_PROGRAM_DESC_0108 b_gp{L"child_conflict_gp", 2, gfx_exports, 1, b_states};
            b_subs[2].pDesc = &b_gp;
            const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 bad_add{
                D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 3, b_subs, parent->handle};
            const size_t before_bad = env.device.stream_flags.size();
            auto bad_child = env.add_so(bad_add);
            check(FAILED(bad_child->hr) && env.device.stream_flags.size() == before_bad,
                  "AddToStateObject conflict: child 0x100 vs inherited parent 0x80 refused (hr %08lx)",
                  static_cast<unsigned long>(bad_child->hr));
        }
    }

    // 6. A compute generic program takes the DebugBreak bits, and no graphics-only flag. Both dynamic bits are
    //    tried one at a time, so a rule that covers only one of them fails here.
    {
        Env env;
        const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 grs{env.rs};
        LPCWSTR cs_exports[] = {L"cs_main"};
        auto run_cs_flags = [&](UINT pso_bits, bool want_ok, const char* what) {
            D3D12DDI_PIPELINE_STATE_FLAGS pso = static_cast<D3D12DDI_PIPELINE_STATE_FLAGS>(pso_bits);
            D3D12DDI_STATE_SUBOBJECT_0054 subs[4] = {
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &grs},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &cs_lib},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_FLAGS, &pso},
                {D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, nullptr},
            };
            const D3D12DDI_STATE_SUBOBJECT_0054* states[] = {&subs[2]};
            D3D12DDI_GENERIC_PROGRAM_DESC_0108 gp{L"cs_flags_prog", 1, cs_exports, 1, states};
            subs[3].pDesc = &gp;
            const D3D12DDIARG_CREATE_STATE_OBJECT_0054 d{D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE, 4, subs};
            const size_t before = env.device.compute_flags.size();
            auto so = env.create_so(d);
            const bool created = env.device.compute_flags.size() == before + 1;
            if (want_ok)
                check(so->hr == S_OK && created && env.device.compute_flags.back() == pso_bits,
                      "compute generic program keeps %s: desc Flags 0x%x (hr %08lx)", what,
                      env.device.compute_flags.empty() ? 0u : env.device.compute_flags.back(),
                      static_cast<unsigned long>(so->hr));
            else
                // The create reports a refusal of this path as E_OUTOFMEMORY, as the conflict cases above show,
                // so the check reads the refusal and the absence of an engine create, not one failure code.
                check(FAILED(so->hr) && !created,
                      "compute generic program refuses %s (0x%x) with zero compute creates (hr %08lx)", what,
                      pso_bits, static_cast<unsigned long>(so->hr));
        };
        run_cs_flags(sm::kPipelineFlagDebugBreakAlwaysBreak, true, "the DebugBreak bit 0x20");
        run_cs_flags(D3D12_PIPELINE_STATE_FLAG_DYNAMIC_DEPTH_BIAS, false, "DYNAMIC_DEPTH_BIAS");
        run_cs_flags(D3D12_PIPELINE_STATE_FLAG_DYNAMIC_INDEX_BUFFER_STRIP_CUT, false,
                     "DYNAMIC_INDEX_BUFFER_STRIP_CUT");
        run_cs_flags(sm::kPipelineFlagDebugBreakForceNop | D3D12_PIPELINE_STATE_FLAG_DYNAMIC_DEPTH_BIAS, false,
                     "DYNAMIC_DEPTH_BIAS next to the DebugBreak bit 0x40");
    }

    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
#endif
