/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Pure policy helpers for per-adapter state keying and board-gated defaults (ADR 0022).
// Kept header-only and free of WDK/Win32 types so kernel and host tests share one source of truth.
#pragma once
#include <stddef.h>
#include <string.h>
#include "../state/state.h"

#if defined(_MSC_VER)
#define BC250_BOARD_POLICY_INLINE static __inline
#else
#define BC250_BOARD_POLICY_INLINE static inline
#endif

// Stock CU mode (no unlock) when positive board identification is absent.
#define BC250_BOARD_POLICY_CU_STOCK 24ul

// Length of "StateV2\\Adapters\\" (17) + 64 lowercase hex digits + NUL = 82 wide chars.
#define BC250_STATE_ADAPTER_SUBPATH_CHARS 88u

// Returns 1 when a catalog setting belongs strictly to the ASRock BC-250 board provider
// and must not apply its factory defaults on other AMD GPUs or boards.
BC250_BOARD_POLICY_INLINE int Bc250SettingRequiresBoard(unsigned int group, const char* name)
{
    if (group == AMDGPU_STATE_GROUP_CPU ||
        group == AMDGPU_STATE_GROUP_CU ||
        group == AMDGPU_STATE_GROUP_DPM ||
        group == AMDGPU_STATE_GROUP_FAN ||
        group == AMDGPU_STATE_GROUP_HWMON) {
        return 1;
    }
    if (name != NULL &&
        (strcmp(name, "EnableNativeSmu") == 0 ||
         strcmp(name, "EnableSmuMetrics") == 0 ||
         strcmp(name, "SmuMetricsLayout") == 0 ||
         strcmp(name, "OcTier") == 0 ||
         strcmp(name, "OcTierBoard") == 0 ||
         strcmp(name, "TelemetryIdleLogMs") == 0)) {
        return 1;
    }
    return 0;
}

// Masks board-specific setting values when positive board identification did not succeed.
// When boardAllowed is non-zero, returns value unchanged.
BC250_BOARD_POLICY_INLINE unsigned long Bc250BoardGatedSettingValue(
    int boardAllowed, unsigned int group, const char* name, unsigned long value)
{
    if (boardAllowed) return value;
    if (!Bc250SettingRequiresBoard(group, name)) return value;
    if (name != NULL && strcmp(name, "CuMode") == 0) return BC250_BOARD_POLICY_CU_STOCK;
    return 0ul;
}

// Formats "StateV2\\Adapters\\<64 lowercase hex>" for a non-zero 32-byte device identity hash.
// Returns 1 on success, 0 if hash is NULL, all-zero, or out is NULL.
BC250_BOARD_POLICY_INLINE int Bc250StateAdapterSubpath(
    const unsigned char hash[32], wchar_t out[BC250_STATE_ADAPTER_SUBPATH_CHARS])
{
    static const wchar_t prefix[] = L"StateV2\\Adapters\\";
    static const wchar_t digits[] = L"0123456789abcdef";
    unsigned int i, any = 0u;
    size_t pos = 0;

    if (hash == NULL || out == NULL) return 0;
    for (i = 0; i < 32u; ++i) any |= hash[i];
    if (any == 0u) {
        out[0] = L'\0';
        return 0;
    }
    while (prefix[pos] != L'\0') {
        out[pos] = prefix[pos];
        ++pos;
    }
    for (i = 0; i < 32u; ++i) {
        out[pos++] = digits[hash[i] >> 4];
        out[pos++] = digits[hash[i] & 15u];
    }
    out[pos] = L'\0';
    return 1;
}
