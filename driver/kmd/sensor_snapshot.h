/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* One adapter, one power epoch. Times are interrupt time in 100 ns units.
 * Each data word has one validity bit, starting with GfxMHz at bit 0.
 * A clear bit means unavailable, including for fields where zero is valid.
 * TableStale is 1 on expiry or when a resumed table fails to advance
 * within one TTL. No old table values accompany this flag. */
#ifndef BC250_SENSOR_SNAPSHOT_H
#define BC250_SENSOR_SNAPSHOT_H

#if defined(_KERNEL_MODE) && defined(_MSC_VER) && !defined(__clang__)
typedef unsigned int uint32_t;
typedef unsigned long long uint64_t;
#else
#include <stdint.h>
#endif
#include <stddef.h>

#define BC250_SENSOR_VERSION 1u
#define BC250_SENSOR_CLOCKS(X) \
    X(uint32_t, GfxMHz) \
    X(uint32_t, FclkMHz)
#define BC250_SENSOR_TABLE(X) \
    X(uint32_t, TableGfxMHz) \
    X(uint32_t, AverageGfxMHz) \
    X(uint32_t, AverageFclkMHz) \
    X(uint32_t, SocMHz) \
    X(uint32_t, MemoryMHz) \
    X(uint32_t, ActivityCenti) \
    X(uint32_t, GfxTempCentiC) \
    X(uint32_t, SocTempCentiC) \
    X(uint32_t, SkinTempCentiC) \
    X(uint32_t, ThrottlerStatus) \
    X(uint32_t, SocketMilliwatts) \
    X(uint32_t, AverageSocketMilliwatts) \
    X(uint32_t, ApuMilliwatts) \
    X(uint32_t, StapmOpnWatts) \
    X(uint32_t, StapmCurrentWatts) \
    X(uint32_t, GfxLimitMHz) \
    X(uint32_t, CpuLimitMHz) \
    X(uint32_t, MetricsCounter)
#define BC250_SENSOR_FIELDS(X) \
    X(uint32_t, Magic) \
    X(uint32_t, Command) \
    X(uint32_t, Status) \
    X(uint32_t, NtStatus) \
    X(uint32_t, AbiVersion) \
    X(uint32_t, Size) \
    X(uint32_t, Valid) \
    X(uint32_t, TableStale) \
    X(uint64_t, AdapterLuid) \
    X(uint64_t, Epoch) \
    X(uint64_t, Sequence) \
    X(uint64_t, CopyTime) \
    X(uint64_t, ClockTime) \
    X(uint64_t, TableTime) \
    BC250_SENSOR_CLOCKS(X) \
    BC250_SENSOR_TABLE(X)

#define BC250_SENSOR_DECLARE(type, name) type name;
typedef struct _BC250_SENSOR_SNAPSHOT {
    BC250_SENSOR_FIELDS(BC250_SENSOR_DECLARE)
} BC250_SENSOR_SNAPSHOT;
#undef BC250_SENSOR_DECLARE

#define BC250_SENSOR_BIT(name) \
    (1u << ((offsetof(BC250_SENSOR_SNAPSHOT, name) - offsetof(BC250_SENSOR_SNAPSHOT, GfxMHz)) / sizeof(uint32_t)))
typedef char BC250_SENSOR_V1_LAYOUT[
    sizeof(BC250_SENSOR_SNAPSHOT) == 160 &&
    offsetof(BC250_SENSOR_SNAPSHOT, AdapterLuid) == 32 &&
    offsetof(BC250_SENSOR_SNAPSHOT, GfxMHz) == 80 &&
    BC250_SENSOR_BIT(MetricsCounter) == (1u << 19) ? 1 : -1];

#endif
