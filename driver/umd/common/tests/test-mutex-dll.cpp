// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mutex>

namespace {
HANDLE g_ready = nullptr;
HANDLE g_block = nullptr;
HANDLE g_dtor_wait = nullptr;
volatile LONG* g_dtor_count = nullptr;

struct StaticMutexHolder {
    std::mutex mu;
    ~StaticMutexHolder() {
        std::lock_guard<std::mutex> lock(mu);
        if (g_dtor_wait)
            WaitForSingleObject(g_dtor_wait, INFINITE);
        if (g_dtor_count)
            InterlockedIncrement(g_dtor_count);
    }
};

StaticMutexHolder& get_holder() {
    static StaticMutexHolder holder;
    return holder;
}

DWORD WINAPI worker_proc(LPVOID) {
    auto& h = get_holder();
    std::lock_guard<std::mutex> lock(h.mu);
    if (g_ready)
        SetEvent(g_ready);
    if (g_block)
        WaitForSingleObject(g_block, INFINITE);
    return 0;
}
}

extern "C" __declspec(dllexport) int __cdecl test_mutex_arm_lock(HANDLE ready_ev) {
    g_ready = ready_ev;
    g_block = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_dtor_wait = nullptr;
    g_dtor_count = nullptr;
    (void)get_holder();
    HANDLE th = CreateThread(nullptr, 0, worker_proc, nullptr, 0, nullptr);
    if (!th)
        return 1;
    CloseHandle(th);
    return 0;
}

extern "C" __declspec(dllexport) int __cdecl test_mutex_arm_wait(HANDLE ready_ev) {
    g_ready = nullptr;
    g_block = nullptr;
    g_dtor_wait = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_dtor_count = nullptr;
    (void)get_holder();
    SetEvent(ready_ev);
    return 0;
}

extern "C" __declspec(dllexport) int __cdecl test_mutex_touch_only(volatile LONG* dtor_counter) {
    g_ready = nullptr;
    g_block = nullptr;
    g_dtor_wait = nullptr;
    g_dtor_count = dtor_counter;
    (void)get_holder();
    return 0;
}
