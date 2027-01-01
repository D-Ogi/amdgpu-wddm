// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host unit tests for Agility SDK 1.621 Linear Algebra DDI plumbing:
//   - ABI 1.16 fail-closed Tier 0 vs ABI 1.17 Tier 1.0 capability validation
//   - GetCaps 0x456, 0x45b (valid and invalid bitmasks), 0x45a (two-pass enumeration
//     across all 6 operation types, short buffer, pass-2 mismatch, overflow guards),
//     and 0x457 (40 B v5 pass-through, 48 B v3/v4 reject, WaveSize==0, shape multiples)
//   - Table 29 (0x1d) fill and slot dispatch (GetLinearAlgebraMatrixConversionDestinationInfo
//     and ConvertLinearAlgebraMatrix), DIRECT/COMPUTE admission, COPY/BUNDLE refusal,
//     error propagation, and deferred-replay drain ordering
//   - LinearAlgebraEmulation per-app setting default (0/off), toggle (1), invalid value
//     rejection, and dwm.exe bypass.
#include "internal.h"
#include "replay.h"
#include "../../app-settings/app-settings.h"
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace engine_ddi;
namespace sm = native12::sm610;

namespace {

int g_failures = 0;

void check(bool ok, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", buf);
    if (!ok) ++g_failures;
}

// ---- Minimal fake COM engine device & command list for Table 29 tests ------------------------------------------
struct OrderLog {
    std::atomic<uint32_t> seq{0};
    std::atomic<uint32_t> draw_seq{0};
    std::atomic<uint32_t> convert_seq{0};
};

class FakeCommandList final : public ID3D12GraphicsCommandList {
public:
    std::atomic<ULONG> refs{1};
    OrderLog* order = nullptr;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) || riid == __uuidof(ID3D12DeviceChild) ||
            riid == __uuidof(ID3D12CommandList) || riid == __uuidof(ID3D12GraphicsCommandList)) {
            AddRef();
            *out = static_cast<ID3D12GraphicsCommandList*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = refs.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() override { return D3D12_COMMAND_LIST_TYPE_DIRECT; }
    HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator*, ID3D12PipelineState*) override { return S_OK; }
    void STDMETHODCALLTYPE ClearState(ID3D12PipelineState*) override {}
    void STDMETHODCALLTYPE DrawInstanced(UINT, UINT, UINT, UINT) override {
        if (order) order->draw_seq.store(order->seq.fetch_add(1) + 1);
    }
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT, UINT, UINT, INT, UINT) override {}
    void STDMETHODCALLTYPE Dispatch(UINT, UINT, UINT) override {
        if (order) order->draw_seq.store(order->seq.fetch_add(1) + 1);
    }
    void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64) override {}
    void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT,
                                             const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*) override {}
    void STDMETHODCALLTYPE CopyResource(ID3D12Resource*, ID3D12Resource*) override {}
    void STDMETHODCALLTYPE CopyTiles(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
                                     const D3D12_TILE_REGION_SIZE*, ID3D12Resource*, UINT64,
                                     D3D12_TILE_COPY_FLAGS) override {}
    void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource*, UINT, ID3D12Resource*, UINT, DXGI_FORMAT) override {}
    void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY) override {}
    void STDMETHODCALLTYPE RSSetViewports(UINT, const D3D12_VIEWPORT*) override {}
    void STDMETHODCALLTYPE RSSetScissorRects(UINT, const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT[4]) override {}
    void STDMETHODCALLTYPE OMSetStencilRef(UINT) override {}
    void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState*) override {}
    void STDMETHODCALLTYPE ResourceBarrier(UINT, const D3D12_RESOURCE_BARRIER*) override {}
    void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList*) override {}
    void STDMETHODCALLTYPE SetDescriptorHeaps(UINT, ID3D12DescriptorHeap* const*) override {}
    void STDMETHODCALLTYPE SetComputeRootSignature(ID3D12RootSignature*) override {}
    void STDMETHODCALLTYPE SetGraphicsRootSignature(ID3D12RootSignature*) override {}
    void STDMETHODCALLTYPE SetComputeRootDescriptorTable(UINT, D3D12_GPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE SetGraphicsRootDescriptorTable(UINT, D3D12_GPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE SetComputeRoot32BitConstant(UINT, UINT, UINT) override {}
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstant(UINT, UINT, UINT) override {}
    void STDMETHODCALLTYPE SetComputeRoot32BitConstants(UINT, UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstants(UINT, UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE SetComputeRootConstantBufferView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetGraphicsRootConstantBufferView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetComputeRootShaderResourceView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetGraphicsRootShaderResourceView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetComputeRootUnorderedAccessView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE SetGraphicsRootUnorderedAccessView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW*) override {}
    void STDMETHODCALLTYPE IASetVertexBuffers(UINT, UINT, const D3D12_VERTEX_BUFFER_VIEW*) override {}
    void STDMETHODCALLTYPE SOSetTargets(UINT, UINT, const D3D12_STREAM_OUTPUT_BUFFER_VIEW*) override {}
    void STDMETHODCALLTYPE OMSetRenderTargets(UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL,
                                              const D3D12_CPU_DESCRIPTOR_HANDLE*) override {}
    void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CLEAR_FLAGS, FLOAT, UINT8, UINT,
                                                 const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE, const FLOAT[4], UINT,
                                                 const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                        ID3D12Resource*, const UINT[4], UINT,
                                                        const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                         ID3D12Resource*, const FLOAT[4], UINT,
                                                         const D3D12_RECT*) override {}
    void STDMETHODCALLTYPE DiscardResource(ID3D12Resource*, const D3D12_DISCARD_REGION*) override {}
    void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT) override {}
    void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT) override {}
    void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT, UINT, ID3D12Resource*,
                                            UINT64) override {}
    void STDMETHODCALLTYPE SetPredication(ID3D12Resource*, UINT64, D3D12_PREDICATION_OP) override {}
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature*, UINT, ID3D12Resource*, UINT64, ID3D12Resource*,
                                           UINT64) override {}
};

class FakeDevice final : public ID3D12Device10 {
public:
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) || riid == __uuidof(ID3D12Device) ||
            riid == __uuidof(ID3D12Device1) || riid == __uuidof(ID3D12Device2) || riid == __uuidof(ID3D12Device3) ||
            riid == __uuidof(ID3D12Device4) || riid == __uuidof(ID3D12Device5) || riid == __uuidof(ID3D12Device6) ||
            riid == __uuidof(ID3D12Device8) || riid == __uuidof(ID3D12Device9) || riid == __uuidof(ID3D12Device10)) {
            AddRef();
            *out = static_cast<ID3D12Device10*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = refs.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return r;
    }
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
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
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
    HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64, D3D12_FENCE_FLAGS, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return S_OK; }
    void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC*, UINT, UINT n, UINT64, D3D12_PLACED_SUBRESOURCE_FOOTPRINT* f, UINT* r, UINT64* b, UINT64* t) override {
        if (f && n) std::memset(f, 0, sizeof(*f) * n);
        if (r && n) std::memset(r, 0, sizeof(*r) * n);
        if (b && n) std::memset(b, 0, sizeof(*b) * n);
        if (t) *t = 0;
    }
    HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT* n, D3D12_PACKED_MIP_INFO* p, D3D12_TILE_SHAPE* s, UINT* c, UINT, D3D12_SUBRESOURCE_TILING* st) override {
        if (n) *n = 0; if (p) *p = {}; if (s) *s = {}; if (c) *c = 0; if (st) *st = {};
    }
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
    void STDMETHODCALLTYPE GetRaytracingAccelerationStructurePrebuildInfo(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS*, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO* info) override {
        if (info) *info = {};
    }
    D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS STDMETHODCALLTYPE CheckDriverMatchingIdentifier(D3D12_SERIALIZED_DATA_TYPE, const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER*) override { return D3D12_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED; }
    HRESULT STDMETHODCALLTYPE SetBackgroundProcessingMode(D3D12_BACKGROUND_PROCESSING_MODE, D3D12_MEASUREMENTS_ACTION, HANDLE, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AddToStateObject(const D3D12_STATE_OBJECT_DESC*, ID3D12StateObject*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession1(const D3D12_PROTECTED_RESOURCE_SESSION_DESC1*, REFIID, void**) override { return E_NOTIMPL; }
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo2(UINT, UINT, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_ALLOCATION_INFO1*) override { return {}; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource2(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource1(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE CreateSamplerFeedbackUnorderedAccessView(ID3D12Resource*, ID3D12Resource*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}
    void STDMETHODCALLTYPE GetCopyableFootprints1(const D3D12_RESOURCE_DESC1*, UINT, UINT n, UINT64, D3D12_PLACED_SUBRESOURCE_FOOTPRINT* f, UINT* r, UINT64* b, UINT64* t) override {
        if (f && n) std::memset(f, 0, sizeof(*f) * n);
        if (r && n) std::memset(r, 0, sizeof(*r) * n);
        if (b && n) std::memset(b, 0, sizeof(*b) * n);
        if (t) *t = 0;
    }
    HRESULT STDMETHODCALLTYPE CreateShaderCacheSession(const D3D12_SHADER_CACHE_SESSION_DESC*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAGS, D3D12_SHADER_CACHE_CONTROL_FLAGS) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue1(const D3D12_COMMAND_QUEUE_DESC*, REFIID, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource3(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC1*, D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, UINT32, const DXGI_FORMAT*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePlacedResource2(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1*, D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, UINT32, const DXGI_FORMAT*, REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateReservedResource2(const D3D12_RESOURCE_DESC*, D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, UINT32, const DXGI_FORMAT*, REFIID, void**) override { return E_NOTIMPL; }
};

// ---- Mock QueryAdapterCaps engine ------------------------------------------------------------------------------
struct MockCaps {
    UINT tier = sm::kLinearAlgebraTier1_0;
    bool provide_explicit_query_forms = false;
    sm::LinearAlgebraQueryFormsData query_forms{};
    bool corrupt_pass2_count = false;
    bool overflow_pass1_count = false;
    bool empty_mandatory_op = false;
    bool fail_op4_enum = false;

    std::vector<sm::LinearAlgebraMatrixConstructionEnumEntry> op0;
    std::vector<sm::LinearAlgebraWaveMatrixMultiplyEnumEntry> op1;
    std::vector<sm::LinearAlgebraThreadGroupMatrixMultiplyEnumEntry> op2;
    std::vector<sm::LinearAlgebraThreadVectorMatrixMultiplyEnumEntry> op3;
    std::vector<sm::LinearAlgebraThreadOuterProductEnumEntry> op4;
    std::vector<sm::LinearAlgebraAtomicAccumulateStoreEnumEntry> op5;
};

const MockCaps* g_mock = nullptr;

MockCaps make_valid_mock_caps() {
    MockCaps m{};
    m.tier = sm::kLinearAlgebraTier1_0;
    // Op 0: MatrixConstruction (36 B): SINT8 (18), USE_A (0), WAVE (1), Wave 32..64, TG 0..0, 16x16.
    m.op0.push_back({18u, 0u, 1u, 32u, 64u, 0u, 0u, {16u, 16u}});
    // Op 1: WaveMatrixMultiply (36 B): Wave 32..64, SINT8xSINT8->SINT32 (18,18,4), SUPPORTED (1), 16x16x16.
    m.op1.push_back({32u, 64u, 18u, 18u, 4u, 1u, {16u, 16u, 16u}});
    // Op 2: ThreadGroupMatrixMultiply (48 B): Wave 32..64, F16xF16->F16 (7,7,7), SUPPORTED (1), 16x16x16, TG 64..256.
    m.op2.push_back({32u, 64u, 7u, 7u, 7u, 1u, {16u, 16u, 16u}, 64u, 256u, 128u});
    // Op 3: ThreadVectorMatrixMultiply (20 B): F16, FP8_E4M3(20), NONE(0), F16, SUPPORTED|EMULATED_INPUTS (3).
    m.op3.push_back({7u, 20u, 0u, 7u, 3u});
    // Op 4: ThreadOuterProduct (8 B): F16 -> F32 (7, 8).
    m.op4.push_back({7u, 8u});
    // Op 5: AtomicAccumulateStore (12 B): F32 (8), RWBuffer=TRUE, GroupShared=TRUE.
    m.op5.push_back({8u, TRUE, TRUE});
    return m;
}

template <class T> void fill_enum(BC250_VKD3D_FEATURE_QUERY& q, sm::LinearAlgebraOperationEnumerationHeader* h,
                                  const std::vector<T>& vec, bool corrupt_pass2, bool overflow_pass1) {
    if (overflow_pass1 && !h->pEntries) {
        h->NumEntries = 50000u;
        q.Result = S_OK;
        return;
    }
    const UINT total = static_cast<UINT>(vec.size());
    if (!h->pEntries) {
        h->NumEntries = total;
        q.Result = S_OK;
        return;
    }
    if (h->NumEntries < total) {
        h->NumEntries = total;
        q.Result = E_INVALIDARG;
        return;
    }
    if (total > 0u) std::memcpy(h->pEntries, vec.data(), static_cast<size_t>(total) * sizeof(T));
    h->NumEntries = corrupt_pass2 ? (total + 1u) : total;
    q.Result = S_OK;
}

HRESULT APIENTRY mock_query_adapter_caps(const BC250_VKD3D_DEVICE_CREATE_INFO*, UINT32 count,
                                         BC250_VKD3D_FEATURE_QUERY* queries) {
    const MockCaps& m = *g_mock;
    for (UINT32 i = 0; i < count; ++i) {
        auto& q = queries[i];
        q.Result = DXGI_ERROR_UNSUPPORTED;
        switch (q.Feature) {
        case D3D12_FEATURE_FEATURE_LEVELS: {
            auto* d = static_cast<D3D12_FEATURE_DATA_FEATURE_LEVELS*>(q.pData);
            d->MaxSupportedFeatureLevel = D3D_FEATURE_LEVEL_12_1;
            q.Result = S_OK;
            break;
        }
        case D3D12_FEATURE_SHADER_MODEL: {
            auto* d = static_cast<D3D12_FEATURE_DATA_SHADER_MODEL*>(q.pData);
            d->HighestShaderModel = static_cast<D3D_SHADER_MODEL>(sm::kApiShaderModel);
            q.Result = S_OK;
            break;
        }
        case D3D12_FEATURE_ARCHITECTURE1:
        case D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT:
        case D3D12_FEATURE_D3D12_OPTIONS:
            std::memset(q.pData, 0, q.DataSize);
            q.Result = S_OK;
            break;
        case D3D12_FEATURE_D3D12_OPTIONS1: {
            auto* d = static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS1*>(q.pData);
            *d = {};
            d->WaveOps = TRUE;
            d->Int64ShaderOps = TRUE;
            q.Result = S_OK;
            break;
        }
        case D3D12_FEATURE_D3D12_OPTIONS4: {
            auto* d = static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS4*>(q.pData);
            *d = {};
            d->Native16BitShaderOpsSupported = TRUE;
            q.Result = S_OK;
            break;
        }
        case sm::kFeatureLinearAlgebraSupport: {
            auto* d = static_cast<sm::LinearAlgebraSupportData*>(q.pData);
            d->LinearAlgebraTier = m.tier;
            q.Result = S_OK;
            break;
        }
        case sm::kCapsLinearAlgebraQueryForms: {
            if (m.provide_explicit_query_forms && q.DataSize == sizeof(sm::LinearAlgebraQueryFormsData)) {
                std::memcpy(q.pData, &m.query_forms, sizeof(m.query_forms));
                q.Result = S_OK;
            }
            break;
        }
        case sm::kFeatureLinearAlgebraOperationEnumeration: {
            if (q.DataSize != sizeof(sm::LinearAlgebraOperationEnumerationHeader) || !q.pData) {
                q.Result = E_INVALIDARG;
                break;
            }
            auto* h = static_cast<sm::LinearAlgebraOperationEnumerationHeader*>(q.pData);
            switch (h->OperationType) {
            case sm::kLinearAlgebraOpMatrixConstruction:
                fill_enum(q, h, m.op0, m.corrupt_pass2_count, m.overflow_pass1_count);
                break;
            case sm::kLinearAlgebraOpWaveMatrixMultiply:
                if (m.empty_mandatory_op) {
                    h->NumEntries = 0u;
                    q.Result = S_OK;
                } else {
                    fill_enum(q, h, m.op1, false, false);
                }
                break;
            case sm::kLinearAlgebraOpThreadGroupMatrixMultiply:
                fill_enum(q, h, m.op2, false, false);
                break;
            case sm::kLinearAlgebraOpThreadVectorMatrixMultiply:
                fill_enum(q, h, m.op3, false, false);
                break;
            case sm::kLinearAlgebraOpThreadOuterProduct:
                if (m.fail_op4_enum) {
                    q.Result = DXGI_ERROR_UNSUPPORTED;
                } else {
                    fill_enum(q, h, m.op4, false, false);
                }
                break;
            case sm::kLinearAlgebraOpAtomicAccumulateStore:
                fill_enum(q, h, m.op5, false, false);
                break;
            default:
                q.Result = E_INVALIDARG;
                break;
            }
            break;
        }
        default:
            break;
        }
    }
    return S_OK;
}

// ---- Mock ABI 1.17 Table 29 callbacks --------------------------------------------------------------------------
struct MockTable29State {
    uint32_t dest_calls = 0;
    void* last_device = nullptr;
    sm::LinearAlgebraMatrixConversionDestInfo last_dest{};
    UINT dest_size_to_return = 4096u;

    uint32_t convert_calls = 0;
    void* last_list = nullptr;
    UINT32 last_count = 0;
    sm::LinearAlgebraMatrixConversionInfo last_descs[4]{};
    HRESULT convert_hr = S_OK;
    OrderLog* order = nullptr;
} g_t29;

void APIENTRY mock_get_dest_info(void* device, void* raw_desc) {
    ++g_t29.dest_calls;
    g_t29.last_device = device;
    auto* d = static_cast<sm::LinearAlgebraMatrixConversionDestInfo*>(raw_desc);
    g_t29.last_dest = *d;
    d->DestSize = g_t29.dest_size_to_return;
}

HRESULT APIENTRY mock_convert_matrix(void* command_list, const void* raw_descs, UINT32 count) {
    ++g_t29.convert_calls;
    g_t29.last_list = command_list;
    g_t29.last_count = count;
    if (g_t29.order) g_t29.order->convert_seq.store(g_t29.order->seq.fetch_add(1) + 1);
    const auto* descs = static_cast<const sm::LinearAlgebraMatrixConversionInfo*>(raw_descs);
    const UINT32 n = count < 4u ? count : 4u;
    for (UINT32 i = 0; i < n; ++i) g_t29.last_descs[i] = descs[i];
    return g_t29.convert_hr;
}

HRESULT APIENTRY dummy_create_queue(void*, const BC250_VKD3D_COMMAND_QUEUE_DESC*, void*, REFIID, void**) { return E_NOTIMPL; }
HRESULT APIENTRY dummy_create_heap(void*, const BC250_VKD3D_IMPORTED_MEMORY*, const D3D12_HEAP_DESC*, REFIID, void**) { return E_NOTIMPL; }
HRESULT APIENTRY dummy_map_heap(void*, void**) { return E_NOTIMPL; }
HRESULT APIENTRY dummy_unmap_heap(void*) { return S_OK; }
HRESULT APIENTRY dummy_query_linear(void*, const D3D12_RESOURCE_DESC1*, BC250_VKD3D_LINEAR_IMAGE_INFO*) { return E_NOTIMPL; }
HRESULT APIENTRY dummy_create_linear(void*, void*, UINT64, const D3D12_RESOURCE_DESC1*, UINT32, const D3D12_CLEAR_VALUE*, REFIID, void**, BC250_VKD3D_LINEAR_IMAGE_INFO*) { return E_NOTIMPL; }
HRESULT APIENTRY dummy_query_surface(void*, const D3D12_RESOURCE_DESC1*, BC250_VKD3D_IMAGE_SURFACE*) { return E_NOTIMPL; }
HRESULT APIENTRY dummy_get_timeline(void*, VkSemaphore*, UINT64*) { return E_NOTIMPL; }
HRESULT APIENTRY dummy_query_state(void*, UINT64*) { return E_NOTIMPL; }

EngineFuncs117 make_engine_funcs(bool abi117) {
    EngineFuncs117 f{};
    auto* b = engine_funcs_ptr(&f);
    b->Size = static_cast<UINT32>(abi117 ? kEngineFuncsSize117 : kEngineFuncsSize116);
    b->AbiVersion = abi117 ? kEngineAbi117 : ((1u << 16) | 16u);
    b->CreateCommandQueue = dummy_create_queue;
    b->CreateHeapFromMemory = dummy_create_heap;
    b->MapHeap = dummy_map_heap;
    b->UnmapHeap = dummy_unmap_heap;
    b->QueryAdapterCaps = mock_query_adapter_caps;
    b->QueryLinearImage = dummy_query_linear;
    b->CreateLinearPlacedResource = dummy_create_linear;
    b->QueryImageSurface = dummy_query_surface;
    b->GetQueueSubmissionTimeline = dummy_get_timeline;
    b->QueryQueueSubmissionState = dummy_query_state;
    if (abi117) {
        f.GetLinearAlgebraMatrixConversionDestinationInfo = mock_get_dest_info;
        f.ConvertLinearAlgebraMatrix = mock_convert_matrix;
    }
    return f;
}

// ---- Test 1: ABI 1.16 vs ABI 1.17 function table validation ----------------------------------------------------
void test_abi_validation() {
    constexpr uint32_t kAbi116 = (1u << 16) | 16u;
    static_assert(kEngineFuncsSize116 < kEngineFuncsSize117,
                  "ABI 1.16 minimum size stays strictly smaller than widened ABI 1.17 table");
    check(min_engine_funcs_size(kAbi116) == kEngineFuncsSize116 &&
              min_engine_funcs_size(kEngineAbi117) == kEngineFuncsSize117,
          "min_engine_funcs_size returns kEngineFuncsSize116 for ABI 1.16 and kEngineFuncsSize117 for ABI 1.17");

    // ABI 1.16 engine sized strictly to kEngineFuncsSize116 (< sizeof(EngineFuncs117)) must still pass validation
    // and expose no ABI 1.17 Linear Algebra conversion entry points.
    const EngineFuncs117 f116 = make_engine_funcs(false);
    check(engine_funcs_ptr(&f116)->Size == kEngineFuncsSize116 &&
              engine_funcs_abi_valid(engine_funcs_ptr(&f116), (1u << 16) | 12u) &&
              !linear_algebra_engine_funcs(engine_funcs_ptr(&f116)).valid(),
          "ABI 1.16 narrow table (kEngineFuncsSize116) is valid and fails closed for Linear Algebra");

    EngineFuncs117 short_116 = f116;
    engine_funcs_ptr(&short_116)->Size = static_cast<UINT32>(kEngineFuncsSize116 - 1u);
    check(!engine_funcs_abi_valid(engine_funcs_ptr(&short_116), (1u << 16) | 12u),
          "ABI 1.16 table smaller than kEngineFuncsSize116 fails closed");

    const EngineFuncs117 f117 = make_engine_funcs(true);
    check(engine_funcs_abi_valid(engine_funcs_ptr(&f117), (1u << 16) | 12u) &&
              linear_algebra_engine_funcs(engine_funcs_ptr(&f117)).valid(),
          "ABI 1.17 table with both conversion entry points is valid");

    EngineFuncs117 bad_size = f117;
    engine_funcs_ptr(&bad_size)->Size = static_cast<UINT32>(kEngineFuncsSize116);
    check(!engine_funcs_abi_valid(engine_funcs_ptr(&bad_size), (1u << 16) | 12u),
          "ABI 1.17 table with truncated Size fails closed");

    EngineFuncs117 missing_slot0 = f117;
    missing_slot0.GetLinearAlgebraMatrixConversionDestinationInfo = nullptr;
    check(!engine_funcs_abi_valid(engine_funcs_ptr(&missing_slot0), (1u << 16) | 12u),
          "ABI 1.17 table missing GetLinearAlgebraMatrixConversionDestinationInfo fails closed");

    EngineFuncs117 missing_slot1 = f117;
    missing_slot1.ConvertLinearAlgebraMatrix = nullptr;
    check(!engine_funcs_abi_valid(engine_funcs_ptr(&missing_slot1), (1u << 16) | 12u),
          "ABI 1.17 table missing ConvertLinearAlgebraMatrix fails closed");
}

// ---- Test 2: GetCaps 0x456 / 0x45b / 0x45a / 0x457 ------------------------------------------------------------
void test_caps() {
    BC250_VKD3D_DEVICE_CREATE_INFO info{};
    info.Size = sizeof(info);
    info.AbiVersion = kEngineAbi117;
    info.MinimumFeatureLevel = D3D_FEATURE_LEVEL_11_0;
    info.QueueMode = BC250_VKD3D_QUEUE_MODE_INLINE;
    info.InstanceMode = BC250_VKD3D_INSTANCE_MODE_PRIVATE;

    // 2a. ABI 1.16 engine reporting Tier 1.0 -> fail closed to Tier 0 across 0x456/0x45b/0x45a/0x457.
    {
        const MockCaps m = make_valid_mock_caps();
        g_mock = &m;
        const EngineFuncs117 f116 = make_engine_funcs(false);
        AdapterCaps* caps = nullptr;
        check(query_adapter_caps(engine_funcs_ptr(&f116), &info, &caps) == S_OK && caps != nullptr,
              "ABI 1.16 query_adapter_caps succeeds");
        if (caps) {
            check(set_raytracing_tier12_reporting(caps, true) == S_OK &&
                      set_linear_algebra_reporting(caps, true) == S_OK,
                  "ABI 1.16: reporting switches enabled");
            sm::LinearAlgebraSupportData la{0xFFu};
            D3D12DDIARG_GETCAPS r{static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraSupport), nullptr, &la, sizeof(la)};
            check(build_caps(caps, 122u, &r) == S_OK && la.LinearAlgebraTier == sm::kLinearAlgebraTierNotSupported &&
                      !linear_algebra_supported(caps, 122u),
                  "ABI 1.16 fails closed: 0x456 == 0 and linear_algebra_supported == false");

            sm::LinearAlgebraQueryFormsData qf{1u, 1u, 1u, 1u, 1u, 1u};
            r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraQueryForms), nullptr, &qf, sizeof(qf)};
            check(build_caps(caps, 122u, &r) == S_OK &&
                      qf.MatrixConstruction == 0u && qf.WaveMatrixMultiply == 0u &&
                      qf.ThreadGroupMatrixMultiply == 0u && qf.ThreadVectorMatrixMultiply == 0u &&
                      qf.ThreadOuterProduct == 0u && qf.AtomicAccumulateStore == 0u,
                  "ABI 1.16 fails closed: 0x45b returns all zeros");

            sm::LinearAlgebraOperationEnumerationHeader eh{sm::kLinearAlgebraOpWaveMatrixMultiply, 99u, nullptr};
            r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraOperationEnumeration), nullptr, &eh, sizeof(eh)};
            check(build_caps(caps, 122u, &r) == S_OK && eh.NumEntries == 0u,
                  "ABI 1.16 fails closed: 0x45a returns NumEntries == 0");

            sm::LinearAlgebraMatrixOperationSupportData op{};
            op.OperationType = sm::kLinearAlgebraOpWaveMatrixMultiply;
            op.WaveMatrixMultiply.Inputs = {32u, 18u, 18u, 4u};
            op.WaveMatrixMultiply.Shape = {16u, 16u, 16u};
            op.WaveMatrixMultiply.SupportFlags = 0xFFu;
            r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraMatrixOperationSupport), nullptr, &op, sizeof(op)};
            check(build_caps(caps, 122u, &r) == S_OK && op.WaveMatrixMultiply.SupportFlags == 0u,
                  "ABI 1.16 fails closed: 0x457 returns SupportFlags == 0");
            free_adapter_caps(caps);
        }
    }

    // 2b. ABI 1.17 engine reporting valid Tier 1.0 across all 6 ops.
    {
        const MockCaps m = make_valid_mock_caps();
        g_mock = &m;
        const EngineFuncs117 f117 = make_engine_funcs(true);
        AdapterCaps* caps = nullptr;
        check(query_adapter_caps(engine_funcs_ptr(&f117), &info, &caps) == S_OK && caps != nullptr,
              "ABI 1.17 valid Tier 1.0 query_adapter_caps succeeds");
        if (caps) {
            check(set_raytracing_tier12_reporting(caps, true) == S_OK &&
                      set_linear_algebra_reporting(caps, true) == S_OK,
                  "ABI 1.17: reporting switches enabled");
            sm::LinearAlgebraSupportData la{};
            D3D12DDIARG_GETCAPS r{static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraSupport), nullptr, &la, sizeof(la)};
            check(build_caps(caps, 122u, &r) == S_OK && la.LinearAlgebraTier == sm::kLinearAlgebraTier1_0 &&
                      linear_algebra_supported(caps, 122u),
                  "ABI 1.17 Tier 1.0: 0x456 == 0x10 and linear_algebra_supported == true at DDI 0122");
            check(build_caps(caps, 114u, &r) == E_INVALIDARG && !linear_algebra_supported(caps, 114u),
                  "ABI 1.17 Tier 1.0: DDI < 115 rejects 0x456 with E_INVALIDARG");
            check(build_caps(caps, 119u, &r) == S_OK && la.LinearAlgebraTier == 0u &&
                      !linear_algebra_supported(caps, 119u),
                  "ABI 1.17 Tier 1.0: DDI 0119 clamps to Tier 0 (below SM 6.10 floor 0120)");

            // 0x45b derived query forms (2 = enumeration on all 6 populated ops).
            sm::LinearAlgebraQueryFormsData qf{};
            r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraQueryForms), nullptr, &qf, sizeof(qf)};
            check(build_caps(caps, 122u, &r) == S_OK &&
                      sm::linear_algebra_query_forms_valid_for_tier1(qf) &&
                      qf.MatrixConstruction == sm::kLinearAlgebraQueryFormEnumeration &&
                      qf.WaveMatrixMultiply == sm::kLinearAlgebraQueryFormEnumeration &&
                      qf.ThreadGroupMatrixMultiply == sm::kLinearAlgebraQueryFormEnumeration &&
                      qf.ThreadVectorMatrixMultiply == sm::kLinearAlgebraQueryFormEnumeration &&
                      qf.ThreadOuterProduct == sm::kLinearAlgebraQueryFormEnumeration &&
                      qf.AtomicAccumulateStore == sm::kLinearAlgebraQueryFormEnumeration,
                  "ABI 1.17 Tier 1.0: 0x45b derived query forms are valid (2 on all 6 populated ops)");

            // 0x45a two-pass enumeration across all 6 operation types + short-buffer zero-overflow guard.
            for (UINT op = 0; op < sm::kLinearAlgebraOperationTypeCount; ++op) {
                sm::LinearAlgebraOperationEnumerationHeader eh{op, 0u, nullptr};
                r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraOperationEnumeration), nullptr, &eh, sizeof(eh)};
                const HRESULT hr1 = build_caps(caps, 122u, &r);
                const size_t stride = sm::kLinearAlgebraOperationEntryStrides[op];
                // Short buffer (capacity 0 with non-null pEntries) must return E_INVALIDARG without touching canary.
                uint8_t short_buf[64];
                std::memset(short_buf, 0xCC, sizeof(short_buf));
                sm::LinearAlgebraOperationEnumerationHeader short_h{op, 0u, short_buf};
                r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraOperationEnumeration), nullptr, &short_h, sizeof(short_h)};
                const HRESULT hr_short = build_caps(caps, 122u, &r);
                bool short_clean = true;
                for (uint8_t b : short_buf) if (b != 0xCC) short_clean = false;

                // Full pass 2 with trailing canary.
                std::vector<uint8_t> buf(stride + 8u, 0xAAu);
                sm::LinearAlgebraOperationEnumerationHeader h2{op, eh.NumEntries, buf.data()};
                r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraOperationEnumeration), nullptr, &h2, sizeof(h2)};
                const HRESULT hr2 = build_caps(caps, 122u, &r);
                bool canary_ok = true;
                for (size_t k = stride; k < buf.size(); ++k) if (buf[k] != 0xAAu) canary_ok = false;
                check(hr1 == S_OK && eh.NumEntries == 1u &&
                          hr_short == E_INVALIDARG && short_h.NumEntries == 1u && short_clean &&
                          hr2 == S_OK && h2.NumEntries == 1u && canary_ok,
                      "0x45a op %u (stride %zu B): pass 1, short-buffer guard, and pass 2 canary pass", op, stride);
            }
            // Invalid op type on 0x45a.
            {
                sm::LinearAlgebraOperationEnumerationHeader bad{6u, 0u, nullptr};
                r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraOperationEnumeration), nullptr, &bad, sizeof(bad)};
                check(build_caps(caps, 122u, &r) == E_INVALIDARG, "0x45a rejects OperationType >= 6");
            }

            // 0x457: 40 B v5 queries across all 6 ops, WaveSize==0, shape multiples, sub-16 reject, and 48 B v3/v4 reject.
            {
                // Op 0: WaveSize == 0 matches Wave 32..64, 32x32 matches multiple of 16x16.
                sm::LinearAlgebraMatrixOperationSupportData q{};
                q.OperationType = sm::kLinearAlgebraOpMatrixConstruction;
                q.MatrixConstruction = {18u, 0u, 1u, 0u, 0u, {32u, 32u}, FALSE};
                r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraMatrixOperationSupport), nullptr, &q, sizeof(q)};
                check(build_caps(caps, 122u, &r) == S_OK && q.MatrixConstruction.Supported == TRUE,
                      "0x457 op 0: WaveSize==0 and 32x32 multiple of 16x16 supported");

                // Op 1: 32x32x32 I8xI8->I32 supported; 8x32x16 sub-16 rejected while preserving inputs.
                q = {};
                q.OperationType = sm::kLinearAlgebraOpWaveMatrixMultiply;
                q.WaveMatrixMultiply = {{0u, 18u, 18u, 4u}, {32u, 32u, 32u}, 0u};
                check(build_caps(caps, 122u, &r) == S_OK && q.WaveMatrixMultiply.SupportFlags == 1u,
                      "0x457 op 1: 32x32x32 WaveSize==0 SINT8xSINT8->SINT32 supported");

                q.WaveMatrixMultiply = {{32u, 18u, 18u, 4u}, {8u, 32u, 16u}, 0xFFu};
                check(build_caps(caps, 122u, &r) == S_OK && q.WaveMatrixMultiply.SupportFlags == 0u &&
                          q.WaveMatrixMultiply.Shape.M == 8u,
                      "0x457 op 1: sub-16 shape 8x32x16 returns SupportFlags == 0 and preserves input");

                // Op 3: FP8_E4M3 MatVec returns SUPPORTED | EMULATED_INPUTS (3).
                q = {};
                q.OperationType = sm::kLinearAlgebraOpThreadVectorMatrixMultiply;
                q.ThreadVectorMatrixMultiply = {7u, 20u, 0u, 7u, 0u};
                check(build_caps(caps, 122u, &r) == S_OK && q.ThreadVectorMatrixMultiply.SupportFlags == 3u,
                      "0x457 op 3: FP8_E4M3 MatVec returns SUPPORTED|EMULATED_INPUTS");

                // Op 4 & Op 5.
                q = {};
                q.OperationType = sm::kLinearAlgebraOpThreadOuterProduct;
                q.ThreadOuterProductSupport = {7u, 8u, FALSE};
                check(build_caps(caps, 122u, &r) == S_OK && q.ThreadOuterProductSupport.Supported == TRUE,
                      "0x457 op 4: F16->F32 outer product supported");

                q = {};
                q.OperationType = sm::kLinearAlgebraOpAtomicAccumulateStore;
                q.AccumulateStore = {8u, FALSE, FALSE};
                check(build_caps(caps, 122u, &r) == S_OK &&
                          q.AccumulateStore.RWByteAddressBufferSupported == TRUE &&
                          q.AccumulateStore.GroupSharedSupported == TRUE,
                      "0x457 op 5: F32 atomic accumulate buffer+groupshared supported");

                // Reject 48 B v3/v4 payload with E_INVALIDARG and zero writes.
                uint8_t v3_buf[sm::kLinearAlgebraMatrixOpSizeV3];
                std::memset(v3_buf, 0xDD, sizeof(v3_buf));
                r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraMatrixOperationSupport), nullptr, v3_buf,
                     sizeof(v3_buf)};
                bool v3_untouched = true;
                const HRESULT hr_v3 = build_caps(caps, 122u, &r);
                for (uint8_t b : v3_buf) if (b != 0xDD) v3_untouched = false;
                check(hr_v3 == E_INVALIDARG && v3_untouched,
                      "0x457 rejects 48 B v3/v4 payload with E_INVALIDARG and no writes");

                // Reject non-null pInfo.
                UINT dummy_info = 0;
                r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraMatrixOperationSupport), &dummy_info, &q,
                     sizeof(q)};
                check(build_caps(caps, 122u, &r) == E_INVALIDARG, "0x457 rejects non-null pInfo");
            }
            free_adapter_caps(caps);
        }
    }

    // 2c. Negative caps guards: invalid 0x45b (>=4), missing mandatory op (0/1/3), pass-2 mismatch, pass-1 overflow.
    {
        const EngineFuncs117 f117 = make_engine_funcs(true);
        auto check_fails_closed = [&](const MockCaps& m, const char* label) {
            g_mock = &m;
            AdapterCaps* caps = nullptr;
            check(query_adapter_caps(engine_funcs_ptr(&f117), &info, &caps) == S_OK && caps != nullptr,
                  "%s: query_adapter_caps succeeds", label);
            if (caps) {
                (void)set_raytracing_tier12_reporting(caps, true);
                (void)set_linear_algebra_reporting(caps, true);
                sm::LinearAlgebraSupportData la{0xFFu};
                D3D12DDIARG_GETCAPS r{static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraSupport), nullptr, &la,
                                      sizeof(la)};
                check(build_caps(caps, 122u, &r) == S_OK && la.LinearAlgebraTier == 0u &&
                          !linear_algebra_supported(caps, 122u),
                      "%s: fails closed to Tier 0", label);
                free_adapter_caps(caps);
            }
        };

        MockCaps bad_mask = make_valid_mock_caps();
        bad_mask.provide_explicit_query_forms = true;
        bad_mask.query_forms = {2u, 2u, 4u, 2u, 0u, 0u};
        check_fails_closed(bad_mask, "0x45b entry >= 4");

        MockCaps missing_bit3 = make_valid_mock_caps();
        missing_bit3.provide_explicit_query_forms = true;
        missing_bit3.query_forms = {2u, 2u, 2u, 0u, 2u, 2u};
        check_fails_closed(missing_bit3, "0x45b missing mandatory op 3");

        MockCaps empty_op1 = make_valid_mock_caps();
        empty_op1.empty_mandatory_op = true;
        check_fails_closed(empty_op1, "0x45a empty mandatory op 1");
        empty_op1.provide_explicit_query_forms = true;
        empty_op1.query_forms = {2u, 2u, 2u, 2u, 2u, 2u};
        check_fails_closed(empty_op1, "0x45b enumeration with empty mandatory op 1");
        empty_op1.query_forms.WaveMatrixMultiply = sm::kLinearAlgebraQueryFormBoth;
        check_fails_closed(empty_op1, "0x45b both forms with empty mandatory op 1");

        MockCaps mismatch = make_valid_mock_caps();
        mismatch.corrupt_pass2_count = true;
        check_fails_closed(mismatch, "0x45a pass-2 count mismatch");

        MockCaps overflow = make_valid_mock_caps();
        overflow.overflow_pass1_count = true;
        check_fails_closed(overflow, "0x45a pass-1 excessive count");

        MockCaps single_op_no_enum = make_valid_mock_caps();
        single_op_no_enum.provide_explicit_query_forms = true;
        single_op_no_enum.query_forms = {2u, 2u, 2u, 2u, 1u, 2u};
        single_op_no_enum.fail_op4_enum = true;
        check_fails_closed(single_op_no_enum, "0x45b non-zero form (1) with failed 0x45a enum");
    }
}

// ---- Test 3: Table 29 fill & dispatch (ABI 1.16 fail-closed, ABI 1.17 DIRECT/COMPUTE/COPY/BUNDLE, replay) -----
struct FakeShell {
    DeviceContext* ctx = nullptr;
    HRESULT last_device_err = S_OK;
    uint32_t device_err_count = 0;
    HRESULT last_list_err = S_OK;
    D3D12DDI_HRTCOMMANDLIST last_err_list{};
    uint32_t list_err_count = 0;
};

DeviceContext* APIENTRY resolve_fake(D3D12DDI_HDEVICE h) {
    auto* s = static_cast<FakeShell*>(h.pDrvPrivate);
    return s ? s->ctx : nullptr;
}
void APIENTRY on_dev_err(void* shell, HRESULT hr) {
    auto* s = static_cast<FakeShell*>(shell);
    s->last_device_err = hr;
    ++s->device_err_count;
}
void APIENTRY on_list_err(void* shell, D3D12DDI_HRTCOMMANDLIST list, HRESULT hr) {
    auto* s = static_cast<FakeShell*>(shell);
    s->last_list_err = hr;
    s->last_err_list = list;
    ++s->list_err_count;
}
BOOL APIENTRY on_is_lost(void*) { return FALSE; }
HRESULT APIENTRY on_bind_list(void*, D3D12DDI_HRTCOMMANDLIST, uint32_t) { return S_OK; }
HRESULT APIENTRY on_alloc(void*, const MemoryRequest*, ImportedMemory*) { return E_NOTIMPL; }
HRESULT APIENTRY on_free(void*, const ImportedMemory*) { return S_OK; }
void APIENTRY run_replay_worker(void*, ReplayBody body, void* ring) { body(ring); }
void APIENTRY on_replay_drained(void*) {}

void test_table29() {
    const FillInfo fill{sizeof(fill), resolve_fake};
    sm::LinearAlgebraDdiTable t29{};
    check(fill_linear_algebra(nullptr, sizeof(t29), &fill) == E_INVALIDARG &&
              fill_linear_algebra(&t29, sizeof(t29) - 1u, &fill) == E_INVALIDARG &&
              fill_linear_algebra(&t29, sizeof(t29), nullptr) == E_INVALIDARG &&
              fill_linear_algebra(&t29, sizeof(t29), &fill) == S_OK &&
              t29.pfnGetLinearAlgebraMatrixConversionDestinationInfo != nullptr &&
              t29.pfnConvertLinearAlgebraMatrix != nullptr,
          "fill_linear_algebra validates arguments and fills both Table 29 slots");

    D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 list_tbl{};
    check(fill_command_list(&list_tbl, sizeof(list_tbl), kGraphicsListTable, &fill) == S_OK &&
              list_tbl.pfnDispatch != nullptr,
          "fill_command_list succeeds for deferred-replay ordering test");
    if (!t29.pfnGetLinearAlgebraMatrixConversionDestinationInfo ||
        !t29.pfnConvertLinearAlgebraMatrix || !list_tbl.pfnDispatch)
        return;

    // 3a. ABI 1.16 context: both Table 29 slots fail closed with E_NOTIMPL.
    {
        auto* dev = new FakeDevice();
        FakeShell shell{};
        const EngineFuncs117 f116 = make_engine_funcs(false);
        ContextCreateInfo ci{};
        ci.size = sizeof(ci);
        ci.boundary_revision = kBoundaryRevision;
        ci.memory_mode = MemoryMode::RuntimeBacked;
        ci.ddi_interface = D3D12DDI_INTERFACE_VERSION_R8;
        ci.ddi_version = 122u << 16;
        ci.engine_device = dev;
        ci.engine_funcs = engine_funcs_ptr(&f116);
        ci.hooks = {sizeof(ci.hooks), &shell, on_dev_err, on_list_err, on_is_lost, on_bind_list, on_alloc, on_free,
                    nullptr};
        check(create_device_context(&ci, &shell.ctx) == S_OK && shell.ctx != nullptr,
              "ABI 1.16 DeviceContext created");
        if (shell.ctx) {
            sm::LinearAlgebraMatrixConversionDestInfo dest{0x1234u, 2u, 0u, 16u, 16u, 7u};
            t29.pfnGetLinearAlgebraMatrixConversionDestinationInfo({&shell}, &dest);
            check(dest.DestSize == 0u && shell.device_err_count == 1u && shell.last_device_err == E_NOTIMPL,
                  "ABI 1.16 Table 29 slot 0 zeroes DestSize and reports E_NOTIMPL");

            auto* eng_list = new FakeCommandList();
            CommandListRecord rec{};
            rec.h = {Tag::CommandList, 0u, eng_list, shell.ctx};
            rec.rt = {reinterpret_cast<HANDLE>(uintptr_t{0x101})};
            rec.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            rec.recording = true;
            sm::LinearAlgebraMatrixConversionInfo conv{};
            t29.pfnConvertLinearAlgebraMatrix({&rec}, &conv, 1u);
            check(shell.list_err_count == 1u && shell.last_list_err == E_NOTIMPL &&
                      shell.last_err_list.handle == rec.rt.handle,
                  "ABI 1.16 Table 29 slot 1 reports E_NOTIMPL on command list");
            eng_list->Release();
            uint32_t live = 0;
            check(destroy_device_context(shell.ctx, &live) == S_OK && live == 0u, "ABI 1.16 DeviceContext destroyed");
        }
        dev->Release();
    }

    // 3b. ABI 1.17 context: slot 0, slot 1 DIRECT/COMPUTE/COPY/BUNDLE, error propagation, deferred replay drain order.
    {
        auto* dev = new FakeDevice();
        FakeShell shell{};
        const EngineFuncs117 f117 = make_engine_funcs(true);
        ContextCreateInfo ci{};
        ci.size = sizeof(ci);
        ci.boundary_revision = kBoundaryRevision;
        ci.memory_mode = MemoryMode::RuntimeBacked;
        ci.ddi_interface = D3D12DDI_INTERFACE_VERSION_R8;
        ci.ddi_version = 122u << 16;
        ci.engine_device = dev;
        ci.engine_funcs = engine_funcs_ptr(&f117);
        ci.hooks = {sizeof(ci.hooks), &shell, on_dev_err, on_list_err, on_is_lost, on_bind_list, on_alloc, on_free,
                    nullptr};
        check(create_device_context(&ci, &shell.ctx) == S_OK && shell.ctx != nullptr,
              "ABI 1.17 DeviceContext created");
        if (shell.ctx) {
            g_t29 = {};
            sm::LinearAlgebraMatrixConversionDestInfo dest{0u, 2u, 64u, 16u, 32u, 7u};
            t29.pfnGetLinearAlgebraMatrixConversionDestinationInfo({&shell}, &dest);
            check(g_t29.dest_calls == 1u && g_t29.last_device == dev && dest.DestSize == 4096u &&
                      g_t29.last_dest.NumRows == 16u && g_t29.last_dest.NumColumns == 32u &&
                      shell.device_err_count == 0u,
                  "ABI 1.17 Table 29 slot 0 forwards device + desc and returns DestSize");

            t29.pfnGetLinearAlgebraMatrixConversionDestinationInfo({&shell}, nullptr);
            check(shell.device_err_count == 1u && shell.last_device_err == E_INVALIDARG && g_t29.dest_calls == 1u,
                  "ABI 1.17 Table 29 slot 0 rejects null desc with E_INVALIDARG");

            // DIRECT & COMPUTE succeed; DescCount==0 is no-op; DescCount>0 with null descs is E_INVALIDARG.
            auto* eng_list = new FakeCommandList();
            CommandListRecord rec{};
            rec.h = {Tag::CommandList, 0u, eng_list, shell.ctx};
            rec.rt = {reinterpret_cast<HANDLE>(uintptr_t{0x202})};
            rec.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            rec.recording = true;

            sm::LinearAlgebraMatrixConversionInfo conv[2]{};
            conv[0].DestInfo = {4096u, 2u, 64u, 16u, 32u, 7u};
            conv[0].SrcInfo = {1024u, 7u, 0u, 64u};
            conv[0].DataDesc = {0x10000000ull, 0x20000000ull};
            conv[1].DestInfo = {2048u, 2u, 32u, 16u, 16u, 18u};
            conv[1].SrcInfo = {256u, 18u, 1u, 16u};
            conv[1].DataDesc = {0x30000000ull, 0x40000000ull};

            t29.pfnConvertLinearAlgebraMatrix({&rec}, conv, 2u);
            check(g_t29.convert_calls == 1u && g_t29.last_list == eng_list && g_t29.last_count == 2u &&
                      g_t29.last_descs[0].DataDesc.DestVA == 0x10000000ull &&
                      g_t29.last_descs[1].SrcInfo.SrcDataType == 18u &&
                      g_t29.last_descs[1].SrcInfo.SrcLayout == 1u &&
                      shell.list_err_count == 0u,
                  "ABI 1.17 Table 29 slot 1 DIRECT list forwards multi-desc batch verbatim");

            rec.type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
            t29.pfnConvertLinearAlgebraMatrix({&rec}, conv, 1u);
            check(g_t29.convert_calls == 2u && g_t29.last_count == 1u && shell.list_err_count == 0u,
                  "ABI 1.17 Table 29 slot 1 COMPUTE list succeeds");

            t29.pfnConvertLinearAlgebraMatrix({&rec}, nullptr, 0u);
            check(g_t29.convert_calls == 2u && shell.list_err_count == 0u,
                  "ABI 1.17 Table 29 slot 1 DescCount==0 is a clean no-op");

            t29.pfnConvertLinearAlgebraMatrix({&rec}, nullptr, 1u);
            check(g_t29.convert_calls == 2u && shell.list_err_count == 1u && shell.last_list_err == E_INVALIDARG,
                  "ABI 1.17 Table 29 slot 1 DescCount>0 with null descs reports E_INVALIDARG");

            // COPY and BUNDLE lists must be rejected before calling engine.
            rec.type = D3D12_COMMAND_LIST_TYPE_COPY;
            t29.pfnConvertLinearAlgebraMatrix({&rec}, conv, 1u);
            check(g_t29.convert_calls == 2u && shell.list_err_count == 2u && shell.last_list_err == E_INVALIDARG,
                  "ABI 1.17 Table 29 slot 1 rejects COPY command list");

            rec.type = D3D12_COMMAND_LIST_TYPE_BUNDLE;
            t29.pfnConvertLinearAlgebraMatrix({&rec}, conv, 1u);
            check(g_t29.convert_calls == 2u && shell.list_err_count == 3u && shell.last_list_err == E_INVALIDARG,
                  "ABI 1.17 Table 29 slot 1 rejects BUNDLE command list");

            // Closed (non-recording) list must be rejected locally before calling engine.
            rec.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            rec.recording = false;
            t29.pfnConvertLinearAlgebraMatrix({&rec}, conv, 1u);
            check(g_t29.convert_calls == 2u && shell.list_err_count == 4u && shell.last_list_err == E_INVALIDARG,
                  "ABI 1.17 Table 29 slot 1 rejects closed (non-recording) command list");
            rec.recording = true;

            // Engine failure propagates via report_list_error.
            g_t29.convert_hr = E_OUTOFMEMORY;
            t29.pfnConvertLinearAlgebraMatrix({&rec}, conv, 1u);
            check(g_t29.convert_calls == 3u && shell.list_err_count == 5u && shell.last_list_err == E_OUTOFMEMORY,
                  "ABI 1.17 Table 29 slot 1 propagates engine FAILED(hr) to report_list_error");
            g_t29.convert_hr = S_OK;

            // Deferred replay ordering: prior Dispatch on ring MUST drain before ConvertLinearAlgebraMatrix runs.
            ReplayPolicy rp{};
            rp.size = sizeof(rp);
            rp.enabled = 1u;
            rp.rings = 1u;
            rp.ring_bytes = 64u * 1024u;
            rp.shell = &shell;
            rp.worker = run_replay_worker;
            rp.drained = on_replay_drained;
            check(set_replay_policy(shell.ctx, &rp) == S_OK, "deferred replay enabled for ordering test");
            OrderLog order{};
            eng_list->order = &order;
            g_t29.order = &order;
            list_tbl.pfnDispatch({&rec}, 1u, 1u, 1u);
            t29.pfnConvertLinearAlgebraMatrix({&rec}, conv, 1u);
            const uint32_t d_seq = order.draw_seq.load();
            const uint32_t c_seq = order.convert_seq.load();
            check(d_seq == 1u && c_seq == 2u,
                  "deferred replay drain preserves program order (dispatch seq=%u < convert seq=%u)", d_seq, c_seq);
            g_t29.order = nullptr;
            eng_list->order = nullptr;
            ReplayPolicy rp_off{};
            rp_off.size = sizeof(rp_off);
            check(set_replay_policy(shell.ctx, &rp_off) == S_OK, "deferred replay disabled cleanly");

            eng_list->Release();
            uint32_t live = 0;
            check(destroy_device_context(shell.ctx, &live) == S_OK && live == 0u, "ABI 1.17 DeviceContext destroyed");
        }
        dev->Release();
    }
}

// ---- Test 4: Expert LinearAlgebraEmulation setting (default 0/OFF, toggle 1, invalid 2, dwm.exe bypass) -------
struct FakeSettingSource {
    bool has_global = false;
    uint32_t global_val = 0;
    const char* env_val = nullptr;
};

amdgpu_wddm::app_settings::Read fake_reg(void* ctx, const wchar_t* app, const wchar_t* val, uint32_t* out) {
    const auto* s = static_cast<const FakeSettingSource*>(ctx);
    if (!app && s->has_global && std::wcscmp(val, L"LinearAlgebraEmulation") == 0) {
        *out = s->global_val;
        return amdgpu_wddm::app_settings::Read::Value;
    }
    return amdgpu_wddm::app_settings::Read::Absent;
}

bool fake_env(void* ctx, const char* name, char* text, size_t size) {
    const auto* s = static_cast<const FakeSettingSource*>(ctx);
    if (s->env_val && std::strcmp(name, "AMDGPU_WDDM_LINEAR_ALGEBRA_EMULATION") == 0) {
        std::snprintf(text, size, "%s", s->env_val);
        return true;
    }
    return false;
}

void test_linear_algebra_emulation_setting() {
    namespace as = amdgpu_wddm::app_settings;
    // Default unset -> OFF (empty string -> BC250_LINEAR_ALGEBRA_EMU not set).
    {
        FakeSettingSource src{};
        as::Sources sources{&src, fake_reg, fake_env, nullptr};
        as::Settings s{};
        as::resolve(L"game.exe", sources, s);
        check(!s[as::Setting::LinearAlgebraEmulation].set() && as::vkd3d_linear_algebra_emu(s).empty(),
              "LinearAlgebraEmulation default is unset/0 (off)");
    }
    // Global registry 0 -> OFF; global registry 1 -> "1"; out-of-range 2 rejected.
    {
        FakeSettingSource src{true, 0u, nullptr};
        as::Sources sources{&src, fake_reg, fake_env, nullptr};
        as::Settings s{};
        as::resolve(L"game.exe", sources, s);
        check(s[as::Setting::LinearAlgebraEmulation].set() && s[as::Setting::LinearAlgebraEmulation].value == 0u &&
                  as::vkd3d_linear_algebra_emu(s).empty(),
              "LinearAlgebraEmulation=0 produces empty BC250_LINEAR_ALGEBRA_EMU");

        src.global_val = 1u;
        as::resolve(L"game.exe", sources, s);
        check(s[as::Setting::LinearAlgebraEmulation].set() && s[as::Setting::LinearAlgebraEmulation].value == 1u &&
                  as::vkd3d_linear_algebra_emu(s) == "1",
              "LinearAlgebraEmulation=1 maps cleanly to BC250_LINEAR_ALGEBRA_EMU=1");

        src.global_val = 2u;
        as::resolve(L"game.exe", sources, s);
        check(!s[as::Setting::LinearAlgebraEmulation].set() && s.rejection_count == 1u &&
                  as::vkd3d_linear_algebra_emu(s).empty(),
              "LinearAlgebraEmulation=2 is rejected as out of range");

        // dwm.exe compositor bypasses LinearAlgebraEmulation=1.
        src.global_val = 1u;
        src.env_val = "1";
        as::resolve(L"dwm.exe", sources, s);
        check(!s[as::Setting::LinearAlgebraEmulation].set() && as::vkd3d_linear_algebra_emu(s).empty(),
              "dwm.exe bypasses LinearAlgebraEmulation=1");
    }
}

} // namespace

int main() {
    test_abi_validation();
    test_caps();
    test_table29();
    test_linear_algebra_emulation_setting();
    if (g_failures) {
        std::printf("FAILED (%d failures)\n", g_failures);
        return 1;
    }
    std::printf("PASSED: linear-algebra-ddi-test (%u-bit)\n", static_cast<unsigned>(sizeof(void*) * 8u));
    return 0;
}
