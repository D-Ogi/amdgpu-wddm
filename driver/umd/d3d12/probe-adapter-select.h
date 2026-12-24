// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Shared multi-GPU adapter selection helper for read-only D3D12 bring-up probes.
// Default matches supported AMD devices (0x13FE Cyan Skillfish, 0x15BF Phoenix) and fails closed
// when zero or multiple adapters match. Callers may disambiguate via --device-id <hex> or --luid <high:low>.
#pragma once
#include <windows.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstdio>
#include <cwchar>

namespace native12::probe {

constexpr UINT kAmdVendorId = 0x1002u;
constexpr UINT kSupportedDeviceIds[] = {
    0x13FEu, // Cyan Skillfish (BC-250)
    0x15BFu  // Phoenix (Ryzen 7040 / Z1 Extreme / Legion Go)
};

struct AdapterSelector {
    bool has_device_id = false;
    UINT device_id = 0u;
    bool has_luid = false;
    LUID luid{};
};

struct AdapterCandidate {
    UINT vendor_id = 0u;
    UINT device_id = 0u;
    LUID luid{};
};

enum class SelectStatus {
    Ok = 0,
    NotFound = 1,
    Ambiguous = 2,
    InvalidArg = 3
};

inline bool parse_hex_u32(const wchar_t* text, UINT& out) noexcept {
    if (!text || !text[0]) return false;
    if (text[0] == L'0' && (text[1] == L'x' || text[1] == L'X')) text += 2;
    if (!text[0]) return false;
    UINT val = 0u;
    for (; *text; ++text) {
        UINT digit = 0u;
        if (*text >= L'0' && *text <= L'9') digit = static_cast<UINT>(*text - L'0');
        else if (*text >= L'a' && *text <= L'f') digit = 10u + static_cast<UINT>(*text - L'a');
        else if (*text >= L'A' && *text <= L'F') digit = 10u + static_cast<UINT>(*text - L'A');
        else return false;
        if (val > (0xFFFFFFFFu - digit) / 16u) return false;
        val = (val * 16u) + digit;
    }
    out = val;
    return true;
}

inline bool parse_luid_arg(const wchar_t* text, LUID& out) noexcept {
    if (!text) return false;
    const wchar_t* colon = std::wcschr(text, L':');
    if (!colon || colon == text || !colon[1] || std::wcschr(colon + 1, L':')) return false;
    wchar_t high_buf[16]{};
    const size_t high_len = static_cast<size_t>(colon - text);
    if (high_len == 0u || high_len >= sizeof(high_buf) / sizeof(high_buf[0])) return false;
    for (size_t i = 0u; i < high_len; ++i) high_buf[i] = text[i];
    UINT hi = 0u, lo = 0u;
    if (!parse_hex_u32(high_buf, hi) || !parse_hex_u32(colon + 1, lo)) return false;
    out.HighPart = static_cast<LONG>(hi);
    out.LowPart = static_cast<DWORD>(lo);
    return true;
}

// Parse optional --device-id <hex> and --luid <high:low> flags out of argv[1..argc-1],
// copying remaining positional arguments into positional[0..max_positional-1].
// Rejects unknown --* options and invalid pointers fail-closed.
inline bool parse_selector_args(
    int argc,
    wchar_t** argv,
    AdapterSelector& selector,
    const wchar_t** positional,
    int max_positional,
    int& positional_count) noexcept
{
    selector = AdapterSelector{};
    positional_count = 0;
    if (argc < 0 || max_positional < 0) return false;
    if (argc > 1 && !argv) return false;
    if (max_positional > 0 && !positional) return false;

    for (int i = 1; i < argc; ++i) {
        if (!argv[i]) return false;
        if (!std::wcscmp(argv[i], L"--device-id")) {
            if (i + 1 >= argc || selector.has_device_id) return false;
            UINT id = 0u;
            if (!parse_hex_u32(argv[++i], id) || id == 0u || id > 0xFFFFu) return false;
            selector.has_device_id = true;
            selector.device_id = id;
        } else if (!std::wcscmp(argv[i], L"--luid")) {
            if (i + 1 >= argc || selector.has_luid) return false;
            LUID luid{};
            if (!parse_luid_arg(argv[++i], luid)) return false;
            selector.has_luid = true;
            selector.luid = luid;
        } else if (argv[i][0] == L'-' && argv[i][1] == L'-') {
            return false;
        } else {
            if (positional_count >= max_positional) return false;
            positional[positional_count++] = argv[i];
        }
    }
    return true;
}

inline bool is_default_supported_device(UINT device_id) noexcept {
    for (UINT id : kSupportedDeviceIds) {
        if (id == device_id) return true;
    }
    return false;
}

struct MatchAccumulator {
    bool found = false;
    bool ambiguous = false;
    LUID luid{};
    UINT device_id = 0u;

    void consider(const AdapterCandidate& c, const AdapterSelector& selector) noexcept {
        if (selector.has_luid) {
            if (c.luid.HighPart != selector.luid.HighPart || c.luid.LowPart != selector.luid.LowPart) return;
            if (selector.has_device_id && (c.vendor_id != kAmdVendorId || c.device_id != selector.device_id)) return;
        } else if (selector.has_device_id) {
            if (c.vendor_id != kAmdVendorId || c.device_id != selector.device_id) return;
        } else {
            if (c.vendor_id != kAmdVendorId || !is_default_supported_device(c.device_id)) return;
        }
        if (found) {
            ambiguous = true;
            return;
        }
        luid = c.luid;
        device_id = c.device_id;
        found = true;
    }

    SelectStatus finish(LUID& out_luid, UINT* out_device_id) const noexcept {
        if (ambiguous) return SelectStatus::Ambiguous;
        if (!found) return SelectStatus::NotFound;
        out_luid = luid;
        if (out_device_id) *out_device_id = device_id;
        return SelectStatus::Ok;
    }
};

inline SelectStatus select_adapter_from_candidates(
    const AdapterCandidate* candidates,
    size_t count,
    const AdapterSelector& selector,
    LUID& out_luid,
    UINT* out_device_id = nullptr) noexcept
{
    if (count > 0u && !candidates) return SelectStatus::InvalidArg;
    MatchAccumulator acc{};
    for (size_t i = 0u; i < count; ++i) {
        acc.consider(candidates[i], selector);
        if (acc.ambiguous) return SelectStatus::Ambiguous;
    }
    return acc.finish(out_luid, out_device_id);
}

// Stream all DXGI adapters without an arbitrary fixed buffer ceiling.
inline bool find_dxgi_adapter(
    const AdapterSelector& selector,
    LUID& out_luid,
    UINT* out_device_id = nullptr)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;

    MatchAccumulator acc{};
    for (UINT i = 0u;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT hr = factory->EnumAdapters1(i, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr)) return false;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) return false;
        acc.consider(AdapterCandidate{desc.VendorId, desc.DeviceId, desc.AdapterLuid}, selector);
    }

    const SelectStatus st = acc.finish(out_luid, out_device_id);
    if (st == SelectStatus::Ok) return true;
    if (st == SelectStatus::Ambiguous) {
        std::puts("multiple matching AMD adapters found; pass --device-id <hex> or --luid <high:low>");
    } else {
        std::puts("supported AMD adapter not found");
    }
    return false;
}

} // namespace native12::probe
