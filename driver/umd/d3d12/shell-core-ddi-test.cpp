// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "shell-core-ddi.h"
#include "fence-ddi.h"
#include <cassert>
#include <cstdio>
#include <cstring>

namespace {
struct Fixture {
    native12::Device device;
    unsigned errors{};
    Fixture() {
        device.runtime.handle = this;
        device.callbacks.pfnSetErrorCb = [](D3D10DDI_HRTDEVICE runtime, HRESULT hr) {
            auto f = static_cast<Fixture*>(runtime.handle);
            assert(f->device.lost.load()); // Sticky before a possibly reentrant callback.
            assert(hr == D3DDDIERR_DEVICEREMOVED);
            ++f->errors;
        };
    }
    D3D12DDI_HDEVICE handle() { return {&device}; }
};
template<class T> bool equal(const T& a, const T& b) { return !std::memcmp(&a, &b, sizeof(T)); }
// A slot of another installer, which install_shell_core_entries must leave alone.
HRESULT APIENTRY other_queue_create(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATECOMMANDQUEUE_0050*,
    D3D12DDI_HCOMMANDQUEUE, D3D12DDI_HRTCOMMANDQUEUE) { return E_NOTIMPL; }
} // namespace

int main() {
    D3D12DDI_DEVICE_FUNCS_CORE_0088 table{};
    table.pfnCreateCommandQueue = other_queue_create;
    native12::install_fence_entries(table);
    native12::install_shell_core_entries(table);
    assert(table.pfnGetImplicitPhysicalAdapterMask && table.pfnQueryNodeMap &&
        table.pfnCalcPrivateSchedulingGroupSize &&
        table.pfnCreateSchedulingGroup && table.pfnDestroySchedulingGroup &&
        table.pfnSetBackgroundProcessingMode);
    assert(table.pfnCreateCommandQueue == other_queue_create);
    assert(table.pfnCreateFence == native12::fence_create);
    // BD-312 and D91: offer, reclaim and debug allocation info belong to
    // install_native_residency_entries (native-residency-ddi-test.cpp).
    assert(!table.pfnMakeResident && !table.pfnEvict && !table.pfnGetPresentPrivateDriverDataSize);
    assert(!table.pfnOfferResources && !table.pfnReclaimResources && !table.pfnGetDebugAllocationInfo);
    assert(!table.pfnCreateHeapAndResource && !table.pfnCheckFormatSupport);

    {
        Fixture f;
        assert(table.pfnGetImplicitPhysicalAdapterMask(f.handle()) == 1);
        UINT map[] = {91, 92, 93};
        table.pfnQueryNodeMap(f.handle(), 1, &map[1]);
        assert(map[0] == 91 && map[1] == 0 && map[2] == 93);
        assert(!f.device.lost && f.errors == 0);
    }
    {
        Fixture f;
        UINT map[] = {11, 12, 13, 14};
        table.pfnQueryNodeMap(f.handle(), 2, &map[1]);
        assert(map[0] == 11 && map[1] == D3D12DDI_NODE_MAP_HIDE_NODE &&
            map[2] == D3D12DDI_NODE_MAP_HIDE_NODE && map[3] == 14);
        assert(f.device.lost && f.errors == 1);
        assert(table.pfnGetImplicitPhysicalAdapterMask(f.handle()) == 0);
        table.pfnQueryNodeMap(f.handle(), 1, &map[1]);
        assert(map[1] == D3D12DDI_NODE_MAP_HIDE_NODE);
    }
    {
        Fixture f;
        UINT guard = 99;
        table.pfnQueryNodeMap(f.handle(), 0, &guard);
        assert(guard == 99 && f.errors == 1);
        // Direct calls test defensive null handling without violating the WDK
        // non-null annotation on a valid runtime table call.
        native12::query_node_map(f.handle(), 1, nullptr);
        assert(f.errors == 2);
        assert(native12::implicit_physical_adapter_mask({}) == 0);
        native12::query_node_map({}, 1, &guard);
        assert(guard == D3D12DDI_NODE_MAP_HIDE_NODE);
    }
    {
        Fixture f;
        D3D12DDIARG_CREATESCHEDULINGGROUP_0050 args{};
        alignas(16) unsigned char storage[64];
        std::memset(storage, 0x5a, sizeof(storage));
        assert(table.pfnCreateSchedulingGroup(f.handle(), &args, {storage}, {}) == E_NOTIMPL);
        for (auto byte : storage) assert(byte == 0x5a);
        assert(!f.device.lost && !f.errors);
        assert(table.pfnCalcPrivateSchedulingGroupSize(f.handle(), &args) == 0);
        assert(f.device.lost && f.errors == 1);
        assert(table.pfnCreateSchedulingGroup(f.handle(), &args, {storage}, {}) == D3DDDIERR_DEVICEREMOVED);
        table.pfnDestroySchedulingGroup(f.handle(), {storage});
        assert(f.errors == 2);
        for (auto byte : storage) assert(byte == 0x5a);
    }
    // D114 is a void slot with no error channel: it answers its output and the
    // device survives. A removed device here was the defect, not the refusal: a
    // profiler calls this, and the application would see
    // DXGI_ERROR_DRIVER_INTERNAL_ERROR instead of an answer.
    {
        Fixture f;
        BOOL more = TRUE;
        table.pfnSetBackgroundProcessingMode(f.handle(),
            D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_DISABLE_BACKGROUND_WORK,
            D3D12DDI_MEASUREMENTS_ACTION_0062_COMMIT_RESULTS, &more);
        assert(more == FALSE && !f.device.lost && !f.errors);
        more = TRUE;
        table.pfnSetBackgroundProcessingMode(f.handle(), {}, {}, &more);
        assert(more == FALSE && !f.device.lost && !f.errors);
        native12::background_processing_mode({}, {}, {}, nullptr);
        assert(!f.device.lost && !f.errors);
    }
    std::puts("PASSED: six shell slots (offer/reclaim/debug-alloc left to the residency entries), single-node identity, typed refusals, guarded outputs, sticky device loss, and background processing mode without losing the device; no runtime/GPU");
}
