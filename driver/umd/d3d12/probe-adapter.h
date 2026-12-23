// SPDX-License-Identifier: MIT
#pragma once
// Shared AMD adapter selection and --device-id CLI parsing for read-only D3D12 bring-up probes.
#include <windows.h>
#include <cstdio>
#include <cwchar>

namespace native12::probe {

constexpr UINT kAmdVendorId = 0x1002u;
// Admitted AMD Nagi PCI device IDs (driver/kmd/device_profile.h and driver/kmd/bc250kmd.inf):
// Cyan Skillfish BC-250 (0x13fe) and Oberon (0x13fc, 0x13db, 0x13f9, 0x13fa, 0x13fb).
// Unadmitted bring-up GPUs (such as Phoenix 0x15bf) fail closed by default and require --device-id.
constexpr UINT kAdmittedDeviceIds[] = {0x13feu, 0x13fcu, 0x13dbu, 0x13f9u, 0x13fau, 0x13fbu};
constexpr UINT kSoftwareAdapterFlag = 2u; // DXGI_ADAPTER_FLAG_SOFTWARE

struct DeviceFilter {
    bool has_device_id{};
    UINT device_id{};
};

inline bool parse_device_id(const wchar_t* text, UINT& out) noexcept {
    if (!text || !*text) return false;
    const wchar_t* p = text;
    if (p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) p += 2;
    if (!*p) return false;
    UINT value = 0;
    unsigned digits = 0;
    while (*p) {
        const wchar_t ch = *p++;
        UINT digit = 0;
        if (ch >= L'0' && ch <= L'9') digit = static_cast<UINT>(ch - L'0');
        else if (ch >= L'a' && ch <= L'f') digit = static_cast<UINT>(ch - L'a') + 10u;
        else if (ch >= L'A' && ch <= L'F') digit = static_cast<UINT>(ch - L'A') + 10u;
        else return false;
        if (++digits > 4u) return false;
        value = (value << 4) | digit;
    }
    if (digits == 0u || value == 0u || value == 0xFFFFu) return false;
    out = value;
    return true;
}

inline bool is_help_request(int argc, wchar_t** argv) noexcept {
    return argc == 2 && argv && argv[1] && std::wcscmp(argv[1], L"--help") == 0;
}

// Extracts optional --device-id <hex> or --device-id=<hex> and collects remaining positional arguments.
// Fails closed with filter, positional_count, and written positional slots reset on any error.
inline bool parse_args(int argc, wchar_t** argv, DeviceFilter& filter,
                       const wchar_t** positional, int max_positional, int& positional_count) noexcept {
    filter = {};
    positional_count = 0;
    auto fail = [&]() noexcept -> bool {
        if (positional) {
            for (int k = 0; k < positional_count; ++k) positional[k] = nullptr;
        }
        filter = {};
        positional_count = 0;
        return false;
    };
    if (argc < 1 || !argv || max_positional < 0) return fail();
    constexpr wchar_t kPrefix[] = L"--device-id=";
    constexpr size_t kPrefixLen = (sizeof(kPrefix) / sizeof(kPrefix[0])) - 1u;
    for (int i = 1; i < argc; ++i) {
        const wchar_t* arg = argv[i];
        if (!arg) return fail();
        if (std::wcscmp(arg, L"--device-id") == 0) {
            if (filter.has_device_id || i + 1 >= argc) return fail();
            UINT id = 0;
            if (!parse_device_id(argv[++i], id)) return fail();
            filter.has_device_id = true;
            filter.device_id = id;
            continue;
        }
        if (std::wcsncmp(arg, kPrefix, kPrefixLen) == 0) {
            if (filter.has_device_id) return fail();
            UINT id = 0;
            if (!parse_device_id(arg + kPrefixLen, id)) return fail();
            filter.has_device_id = true;
            filter.device_id = id;
            continue;
        }
        if (arg[0] == L'-' && arg[1] == L'-') return fail();
        if (!positional || positional_count >= max_positional) return fail();
        positional[positional_count++] = arg;
    }
    return true;
}

inline bool matches_adapter(UINT vendor_id, UINT device_id, UINT flags, const DeviceFilter& filter) noexcept {
    if ((flags & kSoftwareAdapterFlag) != 0 || vendor_id != kAmdVendorId) return false;
    if (filter.has_device_id) return device_id == filter.device_id;
    for (const UINT admitted : kAdmittedDeviceIds) {
        if (device_id == admitted) return true;
    }
    return false;
}

struct AdapterSelector {
    DeviceFilter filter{};
    LUID luid{};
    UINT device_id{};
    unsigned matches{};

    void consider(UINT vendor_id, UINT candidate_device_id, UINT flags, LUID candidate_luid) noexcept {
        if (!matches_adapter(vendor_id, candidate_device_id, flags, filter)) return;
        if (matches == 0) {
            luid = candidate_luid;
            device_id = candidate_device_id;
        }
        ++matches;
    }
};

#ifdef __IDXGIFactory1_INTERFACE_DEFINED__
inline bool select_dxgi_adapter(IDXGIFactory1* factory, const DeviceFilter& filter,
                                LUID& out_luid, UINT* out_device_id = nullptr) noexcept {
    if (!factory) return false;
    AdapterSelector selector{filter};
    for (UINT i = 0;; ++i) {
        IDXGIAdapter1* adapter = nullptr;
        const HRESULT hr = factory->EnumAdapters1(i, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) {
            if (adapter) adapter->Release();
            break;
        }
        if (FAILED(hr) || !adapter) {
            if (adapter) adapter->Release();
            return false;
        }
        DXGI_ADAPTER_DESC1 desc{};
        const HRESULT desc_hr = adapter->GetDesc1(&desc);
        adapter->Release();
        if (FAILED(desc_hr)) return false;
        selector.consider(desc.VendorId, desc.DeviceId, desc.Flags, desc.AdapterLuid);
    }
    if (selector.matches == 0) {
        if (filter.has_device_id) {
            std::printf("AMD adapter with device ID 0x%04x not found\n", filter.device_id);
        } else {
            std::puts("Admitted AMD adapter not found; pass --device-id <hex> to target an unadmitted bring-up GPU");
        }
        return false;
    }
    if (selector.matches > 1) {
        if (filter.has_device_id) {
            std::printf("Multiple AMD adapters matched device ID 0x%04x; failing closed\n", filter.device_id);
        } else {
            std::puts("Multiple admitted AMD adapters found; pass --device-id <hex> to select one");
        }
        return false;
    }
    out_luid = selector.luid;
    if (out_device_id) *out_device_id = selector.device_id;
    return true;
}
#endif

} // namespace native12::probe
