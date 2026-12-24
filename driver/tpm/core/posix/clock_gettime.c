/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* POSIX clock_gettime64 stand-in for libtpms Clock.c without linking libwinpthread (which imports _assert). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>
#include <stdint.h>
#include <time.h>

#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#endif
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif

/* 100-nanosecond intervals between 1601-01-01 and 1970-01-01. */
#define UNIX_EPOCH_IN_FILETIME_TICKS 116444736000000000ULL
#define TICKS_PER_SECOND 10000000ULL

int __cdecl clock_gettime64(clockid_t clk_id, struct _timespec64 *tp)
{
    if (tp == NULL) {
        errno = EFAULT;
        return -1;
    }

    if (clk_id == CLOCK_MONOTONIC) {
        LARGE_INTEGER freq;
        LARGE_INTEGER now;
        if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0 ||
            !QueryPerformanceCounter(&now)) {
            errno = EINVAL;
            return -1;
        }
        uint64_t ticks = (uint64_t)now.QuadPart;
        uint64_t rate = (uint64_t)freq.QuadPart;
        uint64_t sec = ticks / rate;
        uint64_t rem = ticks % rate;
        tp->tv_sec = (__time64_t)sec;
        tp->tv_nsec = (long)((rem * 1000000000ULL) / rate);
        return 0;
    }

    if (clk_id == CLOCK_REALTIME) {
        FILETIME ft;
        ULARGE_INTEGER ui;
        GetSystemTimePreciseAsFileTime(&ft);
        ui.LowPart = ft.dwLowDateTime;
        ui.HighPart = ft.dwHighDateTime;
        if (ui.QuadPart < UNIX_EPOCH_IN_FILETIME_TICKS) {
            tp->tv_sec = 0;
            tp->tv_nsec = 0;
            return 0;
        }
        uint64_t unix_ticks = ui.QuadPart - UNIX_EPOCH_IN_FILETIME_TICKS;
        tp->tv_sec = (__time64_t)(unix_ticks / TICKS_PER_SECOND);
        tp->tv_nsec = (long)((unix_ticks % TICKS_PER_SECOND) * 100ULL);
        return 0;
    }

    errno = EINVAL;
    return -1;
}
