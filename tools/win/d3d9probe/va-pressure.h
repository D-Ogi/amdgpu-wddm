// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Issue #62. Measure the address space of the process that owns the window. Working set misses
// reserved views. A separate D3D12 device could miss the 9On12 device's allocation policy.
#pragma once
#include <initializer_list>
#include <wrl/client.h>

namespace {
void Say(const char *fmt, ...);
constexpr UINT kVaWidth = 384, kVaHeight = 261;

bool VaSample(UINT cycle, UINT count, const char *phase) {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    // The exclusive end of an x86 region can wrap a 32-bit pointer. Only narrow the query address.
    const UINT64 end = UINT64(reinterpret_cast<UINT_PTR>(info.lpMaximumApplicationAddress)) + 1;
    UINT64 available = 0, largest = 0;
    for (UINT64 pos = reinterpret_cast<UINT_PTR>(info.lpMinimumApplicationAddress); pos < end;) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<const void *>(static_cast<UINT_PTR>(pos)), &region, sizeof(region))) {
            Say("VirtualQuery failed (%lu)\n", GetLastError());
            return false;
        }
        const UINT64 next = UINT64(reinterpret_cast<UINT_PTR>(region.BaseAddress)) + region.RegionSize;
        if (next <= pos) return false;
        if (region.State == MEM_FREE) {
            const UINT64 bytes = (next < end ? next : end) - pos;
            available += bytes;
            if (bytes > largest) largest = bytes;
        }
        pos = next;
    }
    Say("VA cycle=%u count=%u phase=%s free=%llu largest=%llu\n", cycle, count, phase, available, largest);
    return fflush(stdout) == 0;
}

// Use an event on the queue doing the presents. A fence signalled by an unrelated, idle D3D12
// queue would tell us nothing. ResetEx recreates the discard chain on the same device.
HRESULT VaFrame(IDirect3DDevice9Ex *dev, D3DPRESENT_PARAMETERS pp, bool recreate, D3DCOLOR color) {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) return E_ABORT;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    HRESULT hr = recreate ? dev->ResetEx(&pp, nullptr) : S_OK;
    if (hr == S_OK) hr = dev->Clear(0, nullptr, D3DCLEAR_TARGET, color, 1.0f, 0);
    if (hr == S_OK) hr = dev->PresentEx(nullptr, nullptr, nullptr, nullptr, 0);
    Microsoft::WRL::ComPtr<IDirect3DQuery9> event;
    if (hr == S_OK) hr = dev->CreateQuery(D3DQUERYTYPE_EVENT, event.GetAddressOf());
    if (hr == S_OK) hr = event->Issue(D3DISSUE_END);
    if (hr != S_OK) return hr;  // Includes occluded and mode-changed presents.
    const ULONGLONG start = GetTickCount64();
    while ((hr = event->GetData(nullptr, 0, D3DGETDATA_FLUSH)) == S_FALSE) {
        if (GetTickCount64() - start >= 10000) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        Sleep(1);
    }
    return hr;
}

// The DDI has no shared-create bit. Check an actual application-shared texture on this runtime
// after sampling, so the extra shared import cannot affect the VA measurements.
HRESULT VaSharedOpen(ID3D12Device *device, const D3D12_HEAP_PROPERTIES &heap, D3D12_RESOURCE_DESC desc) {
    using Microsoft::WRL::ComPtr;
    desc.Width = kVaWidth;
    desc.Height = kVaHeight;
    desc.Format = DXGI_FORMAT_B8G8R8X8_UNORM;
    ComPtr<ID3D12Resource> source, opened;
    HRESULT hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(source.GetAddressOf()));
    if (FAILED(hr)) return hr;
    HANDLE handle = nullptr;
    hr = device->CreateSharedHandle(source.Get(), nullptr, GENERIC_ALL, nullptr, &handle);
    if (FAILED(hr)) return hr;
    hr = device->OpenSharedHandle(handle, IID_PPV_ARGS(opened.GetAddressOf()));
    CloseHandle(handle);
    if (FAILED(hr)) return hr;
    const auto actual = opened->GetDesc();
    return actual.Format == desc.Format && actual.Width == desc.Width && actual.Height == desc.Height ? S_OK : E_FAIL;
}

// Exit 4 = wrong route, 5 = allocation failure, 6 = present, drain or device failure, 7 = sample error.
int VaPressure(IDirect3D9Ex *d3d, IDirect3DDevice9Ex *dev, IDirect3DDevice9On12 *on12,
               const D3DPRESENT_PARAMETERS &pp) {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D12Device> gpu;
    LUID adapter{};
    if (!on12 || FAILED(on12->GetD3D12Device(IID_PPV_ARGS(gpu.GetAddressOf()))) ||
        FAILED(d3d->GetAdapterLUID(D3DADAPTER_DEFAULT, &adapter)) ||
        !GetModuleHandleW(L"amdgpu_wddm_d3d1232.dll")) {
        Say("VA needs D3D9On12 on the installed x86 D3D12 driver\n");
        return 4;
    }
    const LUID actual = gpu->GetAdapterLuid();
    if (actual.HighPart != adapter.HighPart || actual.LowPart != adapter.LowPart) {
        Say("VA adapter LUID mismatch\n");
        return 4;
    }
    Say("VA_ROUTE bits=32 on12=1 umd=amdgpu_wddm_d3d1232.dll\n");
    fflush(stdout);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC rt{};
    rt.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rt.Width = rt.Height = 1024;
    rt.DepthOrArraySize = rt.MipLevels = 1;
    rt.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rt.SampleDesc.Count = 1;
    rt.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    auto frame = [&](bool recreate, D3DCOLOR color) {
        const HRESULT hr = VaFrame(dev, pp, recreate, color);
        const HRESULT removed = gpu->GetDeviceRemovedReason();
        if (hr == S_OK && removed == S_OK) return true;
        Say("VA frame failed hr=0x%08lX removed=0x%08lX\n", (unsigned long)hr, (unsigned long)removed);
        return false;
    };
    // Warm up both paths before measuring. Never Map any target. The peak is the sample with
    // all count targets alive, not a reconstruction from heap sizes or a process high-water mark.
    if (!frame(false, 0xff224466) || !frame(true, 0xff664422)) return 6;
    for (UINT cycle = 1; cycle <= 3; ++cycle) {
        for (UINT count : {16u, 32u, 64u}) {
            if (!VaSample(cycle, count, "before")) return 7;
            {
                ComPtr<ID3D12Resource> targets[64];
                for (UINT i = 0; i < count; ++i) {
                    HRESULT hr = gpu->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rt,
                        D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(targets[i].GetAddressOf()));
                    if (FAILED(hr)) {
                        Say("VA create failed cycle=%u count=%u index=%u hr=0x%08lX removed=0x%08lX\n",
                            cycle, count, i, (unsigned long)hr, (unsigned long)gpu->GetDeviceRemovedReason());
                        return 5;
                    }
                }
                if (!frame(false, 0xff224466) || !frame(true, 0xff664422)) return 6;
                if (!VaSample(cycle, count, "peak")) return 7;
            }
            if (!frame(false, 0xff337744)) return 6;
            if (!VaSample(cycle, count, "after")) return 7;
        }
    }
    const HRESULT shared = VaSharedOpen(gpu.Get(), heap, rt);
    Say("VA_SHARED hr=0x%08lX\n", (unsigned long)shared);
    return shared == S_OK ? 0 : 8;
}
}  // namespace
