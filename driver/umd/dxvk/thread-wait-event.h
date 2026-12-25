/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <windows.h>
#include <atomic>
namespace bc250::umd {
// Thread-local auto-reset Win32 Event cache backed by FLS.
// Avoids per-wait CreateEventW + CloseHandle syscalls in wait_present_value and wait_paging_fence.
// - Each thread owns at most one cached auto-reset Event, popped from its FLS slot while in use (re-entrancy safe)
//   and returned only after WaitForSingleObject returns WAIT_OBJECT_0 with confirmed completion (guarantees
//   non-signaled state and no pending kernel async signal). Timed-out or failed waits discard and close the handle
//   so a delayed signal cannot poison a subsequent wait.
// - An SRWLOCK serializes FLS slot reads/writes (shared) against ~ThreadWaitEventCache's FlsFree (exclusive), so
//   module unload cannot race FlsGetValue/FlsSetValue on another thread.
// - On thread exit, Windows invokes on_fls_free to close the cached handle.
// - On DLL unload or process exit, ~ThreadWaitEventCache acquires exclusive lock, marks unloading, and calls
//   FlsFree to close all cached handles and unregister the FLS callback before the module unmaps.
// - If FlsAlloc failed, FlsSetValue failed, or the module is unloading, falls back cleanly to a temporary
//   CreateEventW / CloseHandle pair.
class ThreadWaitEventCache {
public:
    static void WINAPI on_fls_free(void *value) noexcept {
        if (value) CloseHandle(static_cast<HANDLE>(value));
    }
    ThreadWaitEventCache() noexcept : fls_index_(FlsAlloc(on_fls_free)) {}
    ~ThreadWaitEventCache() noexcept {
        AcquireSRWLockExclusive(&lock_);
        unloading_.store(true, std::memory_order_release);
        const DWORD index = fls_index_.exchange(FLS_OUT_OF_INDEXES, std::memory_order_acq_rel);
        if (index != FLS_OUT_OF_INDEXES) FlsFree(index);
        ReleaseSRWLockExclusive(&lock_);
    }
    ThreadWaitEventCache(const ThreadWaitEventCache &) = delete;
    ThreadWaitEventCache &operator=(const ThreadWaitEventCache &) = delete;

    HANDLE acquire() noexcept {
        HANDLE event = nullptr;
        AcquireSRWLockShared(&lock_);
        if (!unloading_.load(std::memory_order_acquire)) {
            const DWORD index = fls_index_.load(std::memory_order_acquire);
            if (index != FLS_OUT_OF_INDEXES) {
                if (void *cached = FlsGetValue(index)) {
                    // Only take ownership if clearing the FLS slot succeeds; otherwise leave cached owned by FLS
                    // and allocate a fresh temporary event so double-CloseHandle is impossible.
                    if (FlsSetValue(index, nullptr)) event = static_cast<HANDLE>(cached);
                }
            }
        }
        ReleaseSRWLockShared(&lock_);
        return event ? event : CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }

    void release(HANDLE event, bool reusable) noexcept {
        if (!event) return;
        bool stored = false;
        if (reusable) {
            AcquireSRWLockShared(&lock_);
            if (!unloading_.load(std::memory_order_acquire)) {
                const DWORD index = fls_index_.load(std::memory_order_acquire);
                if (index != FLS_OUT_OF_INDEXES && !FlsGetValue(index) && FlsSetValue(index, event))
                    stored = true;
            }
            ReleaseSRWLockShared(&lock_);
        }
        if (!stored) CloseHandle(event);
    }

private:
    SRWLOCK lock_ = SRWLOCK_INIT;
    std::atomic<DWORD> fls_index_{FLS_OUT_OF_INDEXES};
    std::atomic<bool> unloading_{false};
};

inline ThreadWaitEventCache &thread_wait_event_cache() noexcept {
    static ThreadWaitEventCache cache;
    return cache;
}

class ScopedWaitEvent {
public:
    ScopedWaitEvent() noexcept : handle_(thread_wait_event_cache().acquire()) {}
    ~ScopedWaitEvent() noexcept { thread_wait_event_cache().release(handle_, reusable_); }
    ScopedWaitEvent(const ScopedWaitEvent &) = delete;
    ScopedWaitEvent &operator=(const ScopedWaitEvent &) = delete;

    HANDLE handle() const noexcept { return handle_; }
    void mark_reusable() noexcept { reusable_ = true; }

private:
    HANDLE handle_ = nullptr;
    bool reusable_ = false;
};
}
