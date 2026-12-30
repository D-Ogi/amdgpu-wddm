/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#include <d3d12.h>
#include <cstdint>
#include <string>
#include <vector>

namespace nagi {

// Outcome of draining a D3D12 command queue:
// - Idle:          GPU completed all work submitted before the drain; readbacks and releases are safe.
// - DeviceRemoved: GetDeviceRemovedReason() != S_OK or fence completed == UINT64_MAX; GPU work is
//                  abandoned so readbacks are invalid, but releasing COM resources is safe.
// - LiveUnknown:   Queue signal or fence wait failed while the device is still live; submitted GPU
//                  work may still reference upload/scene resources, so callers must retain them.
enum class DrainOutcome : uint8_t {
    Idle = 0,
    DeviceRemoved = 1,
    LiveUnknown = 2,
};

inline bool IsD3D12DeviceRemoved(ID3D12Device* dev) {
    return dev != nullptr && dev->GetDeviceRemovedReason() != S_OK;
}

inline bool SignalD3D12Fence(ID3D12CommandQueue* queue, ID3D12Fence* fence,
                             uint64_t& fenceCounter, std::string& lastError) {
    if (SUCCEEDED(queue->Signal(fence, fenceCounter + 1))) {
        ++fenceCounter;
        return true;
    }
    lastError = "D3D12 queue signal failed";
    return false;
}

inline DrainOutcome WaitD3D12FenceOutcome(ID3D12Device* dev, ID3D12Fence* fence,
                                          HANDLE fenceEvent, uint64_t value,
                                          std::string& lastError, DWORD waitTimeoutMs = INFINITE) {
    UINT64 completed = fence->GetCompletedValue();
    if (completed == UINT64_MAX || IsD3D12DeviceRemoved(dev)) {
        lastError = "D3D12 device removed during fence wait";
        return DrainOutcome::DeviceRemoved;
    }
    if (completed < value) {
        if (FAILED(fence->SetEventOnCompletion(value, fenceEvent)) ||
            WaitForSingleObject(fenceEvent, waitTimeoutMs) != WAIT_OBJECT_0) {
            completed = fence->GetCompletedValue();
            if (completed == UINT64_MAX || IsD3D12DeviceRemoved(dev)) {
                lastError = "D3D12 device removed during fence wait";
                return DrainOutcome::DeviceRemoved;
            }
            if (completed >= value) return DrainOutcome::Idle;
            lastError = "D3D12 fence wait failed";
            return DrainOutcome::LiveUnknown;
        }
        completed = fence->GetCompletedValue();
    }
    // Device removal also wakes a fence event; readback contents are invalid.
    if (completed == UINT64_MAX || IsD3D12DeviceRemoved(dev)) {
        lastError = "D3D12 fence did not complete";
        return DrainOutcome::DeviceRemoved;
    }
    if (completed < value) {
        lastError = "D3D12 fence did not complete";
        return DrainOutcome::LiveUnknown;
    }
    return DrainOutcome::Idle;
}

inline DrainOutcome DrainD3D12QueueOutcome(ID3D12Device* dev, ID3D12CommandQueue* queue,
                                           ID3D12Fence* fence, HANDLE fenceEvent,
                                           uint64_t& fenceCounter, std::string& lastError,
                                           DWORD waitTimeoutMs = INFINITE) {
    if (!queue || !fence || !fenceEvent) return DrainOutcome::Idle;
    if (!SignalD3D12Fence(queue, fence, fenceCounter, lastError)) {
        return IsD3D12DeviceRemoved(dev) ? DrainOutcome::DeviceRemoved : DrainOutcome::LiveUnknown;
    }
    return WaitD3D12FenceOutcome(dev, fence, fenceEvent, fenceCounter, lastError, waitTimeoutMs);
}

inline bool CanReleaseAfterDrain(DrainOutcome outcome) {
    return outcome == DrainOutcome::Idle || outcome == DrainOutcome::DeviceRemoved;
}

inline void ReleaseRetainedD3D12Resources(std::vector<ID3D12Resource*>& retained) {
    for (ID3D12Resource*& r : retained) {
        if (r) {
            r->Release();
            r = nullptr;
        }
    }
    retained.clear();
}

inline void ReleaseOrRetainD3D12Resources(DrainOutcome outcome,
                                          std::vector<ID3D12Resource*>& batch,
                                          std::vector<ID3D12Resource*>& retained) {
    if (CanReleaseAfterDrain(outcome)) {
        for (ID3D12Resource*& r : batch) {
            if (r) {
                r->Release();
                r = nullptr;
            }
        }
        batch.clear();
        ReleaseRetainedD3D12Resources(retained);
        return;
    }
    for (ID3D12Resource*& r : batch) {
        if (r) {
            retained.push_back(r);
            r = nullptr;
        }
    }
    batch.clear();
}

} // namespace nagi
