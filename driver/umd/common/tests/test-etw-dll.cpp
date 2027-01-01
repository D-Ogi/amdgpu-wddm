// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "umd-etw.h"
#include <windows.h>
#include <evntrace.h>

namespace {
HANDLE g_ready = nullptr;
HANDLE g_block = nullptr;
HANDLE g_unreg_block = nullptr;
volatile LONG* g_unreg_count = nullptr;
bc250::umd::etw::AllocationLog* g_log = nullptr;

ULONG NTAPI fake_reg(LPCGUID, PENABLECALLBACK cb, PVOID ctx, PREGHANDLE out) {
    *out = 0x1234;
    if (cb)
        cb(nullptr, EVENT_CONTROL_CODE_ENABLE_PROVIDER, 0, 0, 0, nullptr, ctx);
    return ERROR_SUCCESS;
}

ULONG NTAPI fake_unreg(REGHANDLE) {
    if (g_unreg_count)
        InterlockedIncrement(g_unreg_count);
    if (g_unreg_block)
        WaitForSingleObject(g_unreg_block, INFINITE);
    return ERROR_SUCCESS;
}

ULONG NTAPI fake_write(REGHANDLE, PCEVENT_DESCRIPTOR, ULONG, PEVENT_DATA_DESCRIPTOR) {
    if (g_ready)
        SetEvent(g_ready);
    if (g_block)
        WaitForSingleObject(g_block, INFINITE);
    return ERROR_SUCCESS;
}

bc250::umd::etw::AllocationLog& get_log() {
    static const bc250::umd::etw::ProviderApi api{&fake_reg, &fake_unreg, &fake_write};
    static bc250::umd::etw::AllocationLog log(api);
    return log;
}

DWORD WINAPI worker_proc(LPVOID) {
    bc250::umd::etw::AllocationMapping m{};
    m.d3d_allocation = 0x1000;
    m.dxg_allocation = 0x2000;
    m.size = 4096;
    (void)g_log->map(m);
    return 0;
}
}

extern "C" __declspec(dllexport) int __cdecl test_etw_arm_srwlock(HANDLE ready_ev) {
    g_ready = ready_ev;
    g_block = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_unreg_block = nullptr;
    g_unreg_count = nullptr;
    g_log = &get_log();
    if (FAILED(g_log->register_provider()))
        return 1;
    HANDLE th = CreateThread(nullptr, 0, worker_proc, nullptr, 0, nullptr);
    if (!th)
        return 2;
    CloseHandle(th);
    return 0;
}

extern "C" __declspec(dllexport) int __cdecl test_etw_arm_unreg_wait(HANDLE ready_ev) {
    g_ready = nullptr;
    g_block = nullptr;
    g_unreg_block = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_unreg_count = nullptr;
    g_log = &get_log();
    if (FAILED(g_log->register_provider()))
        return 1;
    SetEvent(ready_ev);
    return 0;
}

extern "C" __declspec(dllexport) int __cdecl test_etw_register_only(volatile LONG* unreg_counter) {
    g_ready = nullptr;
    g_block = nullptr;
    g_unreg_block = nullptr;
    g_unreg_count = unreg_counter;
    g_log = &get_log();
    return SUCCEEDED(g_log->register_provider()) ? 0 : 1;
}
