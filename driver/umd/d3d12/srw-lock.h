/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <windows.h>

namespace native12 {
// An SRW lock for one scope. Every way out of the scope gives the lock back, an early return included.
// nodiscard: a guard without a name would give the lock back at its own semicolon.
class [[nodiscard]] SrwExclusive final {
    SRWLOCK& lock_;

public:
    explicit SrwExclusive(SRWLOCK& lock) noexcept : lock_(lock) { AcquireSRWLockExclusive(&lock_); }
    ~SrwExclusive() { ReleaseSRWLockExclusive(&lock_); }
    SrwExclusive(const SrwExclusive&) = delete;
    SrwExclusive& operator=(const SrwExclusive&) = delete;
};
class [[nodiscard]] SrwShared final {
    SRWLOCK& lock_;

public:
    explicit SrwShared(SRWLOCK& lock) noexcept : lock_(lock) { AcquireSRWLockShared(&lock_); }
    ~SrwShared() { ReleaseSRWLockShared(&lock_); }
    SrwShared(const SrwShared&) = delete;
    SrwShared& operator=(const SrwShared&) = delete;
};
// For an assert in a function whose caller holds the lock: true when a thread holds it, in either mode. An SRW lock is
// not recursive, so the try fails on the caller's own hold too.
inline bool srw_is_held(SRWLOCK& lock) noexcept {
    if (!TryAcquireSRWLockExclusive(&lock)) return true;
    ReleaseSRWLockExclusive(&lock);
    return false;
}
} // namespace native12
