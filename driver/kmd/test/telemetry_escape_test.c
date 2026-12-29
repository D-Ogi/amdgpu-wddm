/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host tests for Escape 41 BC-250 telemetry producer:
 *   - Pure-C serializer (driver/kmd/nagi_telemetry_bc250.h): 6-core stock, 8-core patched,
 *     live Unit A 8-core stock captures from raw-smu-1/table.txt, per-source TTL expiry/stale,
 *     and buffer boundary guard-canary proofs.
 *   - Production KMD dispatch (spliced driver/kmd/telemetry.c): NoAdapterSynchronization flag
 *     enforcement, stopped/D3/rundown refusal with zero-filled entries, Phoenix STATUS_NOT_SUPPORTED,
 *     malformed buffer rejection, adapter LUID / epoch / monotonic sequence / zero hardware I/O.
 *
 *   pwsh -NoProfile -File driver\kmd\test\run_telemetry_escape.ps1 -Root P:\BC-250 -Out <dir>
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- Minimal WDK-compatible mock environment for splicing driver/kmd/telemetry.c ---- */
typedef uint8_t UCHAR;
typedef uint16_t USHORT;
typedef uint32_t UINT;
typedef unsigned long ULONG;
typedef long LONG;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
typedef int64_t LONG64;
typedef int32_t NTSTATUS;
typedef UCHAR BOOLEAN;
typedef void* PVOID;

#define TRUE ((BOOLEAN)1)
#define FALSE ((BOOLEAN)0)
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3L)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_DELETE_PENDING ((NTSTATUS)0xC0000056L)

#ifndef _In_
#define _In_
#define _Out_
#endif
#if defined(__clang__)
#define C_ASSERT(e) _Static_assert((e), #e)
#else
#define C_ASSERT(e) typedef char __C_ASSERT__[(e) ? 1 : -1]
#endif
#define RtlZeroMemory(d, n) memset((d), 0, (n))

typedef union _D3DDDI_ESCAPEFLAGS {
    struct {
        UINT HardwareAccess : 1;
        UINT DeviceStatusQuery : 1;
        UINT ChangeFrameLatency : 1;
        UINT NoAdapterSynchronization : 1;
        UINT Reserved : 28;
    };
    UINT Value;
} D3DDDI_ESCAPEFLAGS;

typedef struct _DXGKARG_ESCAPE {
    PVOID hDevice;
    D3DDDI_ESCAPEFLAGS Flags;
    PVOID pPrivateDriverData;
    UINT PrivateDriverDataSize;
    PVOID hContext;
} DXGKARG_ESCAPE;

typedef struct _LUID {
    ULONG LowPart;
    LONG HighPart;
} LUID;

typedef struct _DXGK_START_INFO {
    LUID AdapterLuid;
} DXGK_START_INFO;

#include "bc250kmd_escape.h"
#include "device_profile.h"
#include "../shim/include/bc250_smu_metrics.h"
#include "../shim/include/bc250_hwmon.h"
#include "nagi_telemetry_phoenix.h"
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
#include "phoenix_sensors.h"
#endif

typedef UCHAR KIRQL;
typedef ULONG KSPIN_LOCK;

#define BC250_HWMON_FRESH_MS 3000u

typedef struct _BC250_SMU_METRICS_SNAP {
    ULONG State;
    ULONG Layout;
    ULONG Reads, Failures;
    LONG LastStatus;
    ULONG LastParse;
    ULONG RejectedTables, LastReject, MarkerMask;
    ULONG SpareBytes;
    BOOLEAN HasTable;
    ULONGLONG TableAt;
    struct bc250_smu_metrics Table;
} BC250_SMU_METRICS_SNAP;

typedef struct _BC250_DPM_SNAP {
    ULONG Flags;
    ULONG ObservedMHz;
    LONG TemperatureMc;
    ULONG BusyAvgPermille;
    ULONG SdmaBusyPermille;
    ULONG SubmitBusyPermille;
    ULONGLONG SnapAt;
} BC250_DPM_SNAP;

typedef struct _BC250_HWMON_SNAP {
    ULONG Flags;
    ULONG FanPresentMask, DutyPresentMask;
    ULONG RpmValidMask, DutyValidMask;
    ULONG Rpm[BC250_HWMON_FAN_MAX];
    ULONG DutyPermille[BC250_HWMON_FAN_MAX];
    LONG TemperatureMc[BC250_HWMON_TEMP_MAX];
    ULONG TemperatureSource[BC250_HWMON_TEMP_MAX];
    ULONGLONG SampleAt;
} BC250_HWMON_SNAP;

typedef struct _BC250_START_HEALTH_STATE {
    ULONGLONG Generation;
    LONG Readers;
} BC250_START_HEALTH_STATE;

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
typedef struct _PHOENIX_KMD_STATE {
    volatile LONG64 SmuLastSampleTicks;
} PHOENIX_KMD_STATE;
#endif

typedef struct _BC250_DEVICE {
    const BC250_DEVICE_PROFILE* Profile;
    DXGK_START_INFO StartInfo;
    BC250_START_HEALTH_STATE StartHealth;
    BOOLEAN Started;
    volatile LONG RetainedPowerPhase;
    BOOLEAN VramEnabled;
    ULONGLONG VramLength;
    volatile LONG64 TelemetrySequence;
    BC250_SMU_METRICS_SNAP MockSmuSnap;
    BC250_DPM_SNAP MockDpmSnap;
    BC250_HWMON_SNAP MockHwmonSnap;
    ULONGLONG MockClockAdvanceOnDpmCollect;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    KSPIN_LOCK SensorLock;
    BC250_PHX_SENSOR_SESSION Sensors;
    LONG PhoenixKmdRundown;
    PVOID PhoenixKmd;
    ULONGLONG MockClockAdvanceOnSensorLock;
#endif
} BC250_DEVICE;

static ULONGLONG g_MockNow100Ns = 100000000ull; /* 10 s */
static int g_MockRundownBalance = 0;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
static int g_MockPhxRundownBalance = 0;
static int g_MockSensorLockBalance = 0;
static int g_MockPhoenixQueueAsyncCalls = 0;
static int g_MockSyncSmuCalls = 0;
static BC250_DEVICE* g_MockLockOwnerDevice = NULL;
#endif

static ULONGLONG KeQueryInterruptTime(void) { return g_MockNow100Ns; }
static LONG InterlockedCompareExchange(volatile LONG* Target, LONG Exch, LONG Comp)
{
    LONG old = *Target;
    if (old == Comp) *Target = Exch;
    return old;
}
static LONGLONG InterlockedCompareExchange64(volatile LONG64* Target, LONGLONG Exch, LONGLONG Comp)
{
    LONGLONG old = *Target;
    if (old == Comp) *Target = Exch;
    return old;
}
static LONG64 InterlockedIncrement64(volatile LONG64* Addend) { return ++(*Addend); }
static BOOLEAN ExAcquireRundownProtection(LONG* Rundown)
{
    if (*Rundown <= 0) return FALSE;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (g_MockLockOwnerDevice != NULL && Rundown == &g_MockLockOwnerDevice->PhoenixKmdRundown) {
        g_MockPhxRundownBalance++;
        return TRUE;
    }
#endif
    g_MockRundownBalance++;
    return TRUE;
}
static void ExReleaseRundownProtection(LONG* Rundown)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (g_MockLockOwnerDevice != NULL && Rundown == &g_MockLockOwnerDevice->PhoenixKmdRundown) {
        g_MockPhxRundownBalance--;
        return;
    }
#else
    (void)Rundown;
#endif
    g_MockRundownBalance--;
}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
static void KeAcquireSpinLock(KSPIN_LOCK* Lock, KIRQL* OldIrql)
{
    (void)Lock;
    *OldIrql = 0;
    g_MockSensorLockBalance++;
    if (g_MockLockOwnerDevice != NULL && g_MockLockOwnerDevice->MockClockAdvanceOnSensorLock != 0ull) {
        ULONGLONG adv = g_MockLockOwnerDevice->MockClockAdvanceOnSensorLock;
        g_MockNow100Ns += adv;
        if (g_MockLockOwnerDevice->Sensors.Cache.Last.ClockTime != 0ull)
            g_MockLockOwnerDevice->Sensors.Cache.Last.ClockTime = g_MockNow100Ns;
        if (g_MockLockOwnerDevice->Sensors.Cache.Last.TableTime != 0ull)
            g_MockLockOwnerDevice->Sensors.Cache.Last.TableTime = g_MockNow100Ns;
    }
}
static void KeReleaseSpinLock(KSPIN_LOCK* Lock, KIRQL NewIrql)
{
    (void)Lock;
    (void)NewIrql;
    g_MockSensorLockBalance--;
}
static void PhoenixKmdQueueSmuSampleAsync(PHOENIX_KMD_STATE* State)
{
    (void)State;
    g_MockPhoenixQueueAsyncCalls++;
}
#endif
static void SmuMetricsReadSnap(BC250_DEVICE* Device, BC250_SMU_METRICS_SNAP* Out)
{
    *Out = Device->MockSmuSnap;
}
static void DpmReadSnapshot(BC250_DEVICE* Device, BC250_DPM_SNAP* Out)
{
    if (Device->MockClockAdvanceOnDpmCollect != 0ull) {
        g_MockNow100Ns += Device->MockClockAdvanceOnDpmCollect;
        Device->MockDpmSnap.SnapAt = g_MockNow100Ns;
    }
    *Out = Device->MockDpmSnap;
}
static BOOLEAN HwmonReadFresh(BC250_DEVICE* Device, BC250_HWMON_SNAP* Out)
{
    *Out = Device->MockHwmonSnap;
    return (Out->Flags & BC250_HWMON_FLAG_VALID) != 0 && Out->SampleAt != 0 &&
           g_MockNow100Ns >= Out->SampleAt &&
           (g_MockNow100Ns - Out->SampleAt) / 10000ull <= BC250_HWMON_FRESH_MS;
}

/* Splice production driver/kmd/telemetry.c generated by run_telemetry_escape.ps1. */
#include "telemetry-prod.inc"

/* ---- Test framework & helpers ---- */
static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL line %d: %s\n", __LINE__, #cond); \
    } \
} while (0)

static const struct nagi_telemetry_entry* find_entry(const unsigned char* buf,
                                                     nagi_telemetry_u16 id,
                                                     nagi_telemetry_u16 index)
{
    const struct nagi_telemetry_header* h = (const struct nagi_telemetry_header*)buf;
    const struct nagi_telemetry_entry* e = (const struct nagi_telemetry_entry*)(buf + NAGI_TELEMETRY_HEADER_BYTES);
    nagi_telemetry_u32 i;
    for (i = 0u; i < h->count; i++) {
        if (e[i].id == id && e[i].index == index)
            return &e[i];
    }
    return NULL;
}

static int all_bytes_eq(const unsigned char* p, size_t n, unsigned char v)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != v) return 0;
    return 1;
}

static void unpack_words(unsigned char* dst, const unsigned int* words, unsigned int nwords)
{
    unsigned int i, j;
    for (i = 0; i < nwords; i++)
        for (j = 0; j < 4u; j++)
            dst[i * 4u + j] = (unsigned char)(words[i] >> (8u * j));
}

static void init_common_dpm_hwmon(struct nagi_bc250_telemetry_input* in)
{
    in->escape_magic = BC250_ESCAPE_MAGIC;
    in->adapter_luid = 0x0000000100012345ull;
    in->epoch = 77ull;
    in->sequence = 12ull;
    in->now_100ns = 100000000ull; /* 10,000 ms */
    in->vram_enabled = 1;
    in->vram_length = 0x200000000ull; /* 8 GiB */

    in->dpm_flags = BC250_DPM_FLAG_RUNNING | BC250_DPM_FLAG_CLOCK |
                    BC250_DPM_FLAG_TEMPERATURE | BC250_DPM_FLAG_HW_BUSY;
    in->dpm_observed_mhz = 1750u;
    in->dpm_temperature_mc = 64250;
    in->dpm_busy_avg_permille = 832u;
    in->dpm_sdma_busy_permille = 125u;
    in->dpm_submit_busy_permille = 910u;
    in->dpm_snap_at_100ns = in->now_100ns - 250000ull; /* 25 ms ago */

    in->hwmon_flags = BC250_HWMON_FLAG_VALID | BC250_HWMON_FLAG_DUTY_PROVEN;
    in->hwmon_fan_present_mask = 0x3u;
    in->hwmon_duty_present_mask = 0x3u;
    in->hwmon_rpm_valid_mask = 0x1u;  /* fan 0 valid, fan 1 invalid */
    in->hwmon_duty_valid_mask = 0x3u;
    in->hwmon_rpm[0] = 2150u;
    in->hwmon_rpm[1] = 9999u; /* invalid mask bit => must emit 0 */
    in->hwmon_duty_permille[0] = 450u;
    in->hwmon_duty_permille[1] = 600u;
    in->hwmon_temp_source[0] = 1u; in->hwmon_temp_mc[0] = 41500;
    in->hwmon_temp_source[1] = 2u; in->hwmon_temp_mc[1] = -2500; /* negative signed check */
    in->hwmon_temp_source[2] = 0u; in->hwmon_temp_mc[2] = 99999; /* absent -> omitted */
    in->hwmon_sample_at_100ns = in->now_100ns - 5000000ull; /* 500 ms ago */
}

static void put16(unsigned char* p, unsigned off, unsigned v)
{
    p[off] = (unsigned char)v;
    p[off + 1u] = (unsigned char)(v >> 8);
}

static void put32(unsigned char* p, unsigned off, unsigned v)
{
    put16(p, off, v & 0xFFFFu);
    put16(p, off + 2u, v >> 16);
}

/* ---- Test 1: 6-core stock full emission ---- */
static void test_6core_stock_emission(void)
{
    unsigned char raw_smu[BC250_SMU_METRICS_COPY_BYTES];
    unsigned char out[NAGI_TELEMETRY_DEFAULT_BYTES];
    struct nagi_bc250_telemetry_input in;
    const struct nagi_telemetry_header* h;
    const struct nagi_telemetry_entry* e;
    unsigned int i;

    memset(raw_smu, BC250_SMU_METRICS_POISON, sizeof(raw_smu));
    memset(raw_smu, 0, BC250_SMU_METRICS_BYTES);
    for (i = 0; i < 6u; i++) {
        put16(raw_smu, BC250_SMU_METRICS_OFF_CORE_CLK + i * 2u, 1500u + i * 400u);
        put32(raw_smu, BC250_SMU_METRICS_OFF_CORE_POWER + i * 4u, 1000u + i * 100u);
        put16(raw_smu, BC250_SMU_METRICS_OFF_CORE_TEMP + i * 2u, 5500u + i * 100u);
        put16(raw_smu, BC250_SMU_METRICS_OFF_C0 + i * 2u, 20u + i * 10u);
    }
    put16(raw_smu, BC250_SMU_METRICS_OFF_L3_CLK, 3400u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_L3_CLK + 2u, 3500u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_L3_TEMP, 6100u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_L3_TEMP + 2u, 5950u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_GFXCLK, 1750u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_GFX_TEMP, 6300u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_SOCCLK, 1254u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_VCLK, 0u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_DCLK, 1111u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_MEMCLK, 450u);
    put32(raw_smu, BC250_SMU_METRICS_OFF_VOLTAGE, 1050u);
    put32(raw_smu, BC250_SMU_METRICS_OFF_VOLTAGE + 4u, 925u);
    put32(raw_smu, BC250_SMU_METRICS_OFF_CURRENT, 12000u);
    put32(raw_smu, BC250_SMU_METRICS_OFF_CURRENT + 4u, 44000u);
    put32(raw_smu, BC250_SMU_METRICS_OFF_POWER, 15000u);
    put32(raw_smu, BC250_SMU_METRICS_OFF_POWER + 4u, 45000u);
    put32(raw_smu, BC250_SMU_METRICS_OFF_SOCKET, 72000u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_SOC_TEMP, 6050u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_EDGE_TEMP, 5800u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_THROTTLER, 0x0004u);
    put32(raw_smu, BC250_SMU_METRICS_HALF + BC250_SMU_METRICS_OFF_SOCKET, 71500u);
    put32(raw_smu, BC250_SMU_METRICS_OFF_ACCNT, 4242u);

    memset(&in, 0, sizeof(in));
    init_common_dpm_hwmon(&in);
    in.smu_state = BC250_SMU_METRICS_STATE_OK;
    in.smu_layout = BC250_SMU_METRICS_LAYOUT_STOCK;
    in.smu_has_table = 1;
    in.smu_table_at_100ns = in.now_100ns - 2000000ull; /* 200 ms ago */
    CHECK(bc250_smu_metrics_parse_ex(raw_smu, sizeof(raw_smu), BC250_SMU_METRICS_LAYOUT_STOCK, 6u, &in.smu) ==
          BC250_SMU_METRICS_PARSE_OK);

    CHECK(nagi_bc250_telemetry_serialize(&in, out, sizeof(out)));
    h = (const struct nagi_telemetry_header*)out;
    CHECK(h->magic == BC250_ESCAPE_MAGIC && h->command == NAGI_ESCAPE_GET_TELEMETRY);
    CHECK(h->status == BC250_ESCAPE_STATUS_DONE && h->nt_status == 0u);
    CHECK(h->flags == 0u && h->count == h->total_count && h->count <= NAGI_TELEMETRY_DEFAULT_CAPACITY);
    CHECK(h->adapter_luid == in.adapter_luid && h->epoch == 77ull && h->sequence == 12ull);

    /* Derived CPU summaries. */
    e = find_entry(out, NAGI_TELEMETRY_CPU_TEMP, 0u);
    CHECK(e != NULL && (e->flags & (NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_DERIVED)) == (NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_DERIVED));
    CHECK(e->value == 6100 && e->age_ms == 200u);
    e = find_entry(out, NAGI_TELEMETRY_CPU_CLK, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 3500);
    e = find_entry(out, NAGI_TELEMETRY_CPU_C0_AVG, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 4500); /* mean(20..70)=45% -> 4500 centi-% */

    /* 6 cores present, cores 6..7 absent. */
    for (i = 0; i < 6u; i++) {
        e = find_entry(out, NAGI_TELEMETRY_CORE_TEMP, (nagi_telemetry_u16)i);
        CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == (nagi_telemetry_i64)(5500u + i * 100u));
        e = find_entry(out, NAGI_TELEMETRY_CORE_C0, (nagi_telemetry_u16)i);
        CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == (nagi_telemetry_i64)(20u + i * 10u) * 100);
    }
    CHECK(find_entry(out, NAGI_TELEMETRY_CORE_TEMP, 6u) == NULL);

    /* Clocks, power, DPM, hwmon, VRAM, counter. */
    e = find_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 1750 && e->age_ms == 25u);
    e = find_entry(out, NAGI_TELEMETRY_GFX_CLK_TABLE, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 1750 && e->age_ms == 200u);
    e = find_entry(out, NAGI_TELEMETRY_TCTL_TEMP, 0u);
    CHECK(e != NULL && (e->flags & (NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_SIGNED)) == (NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_SIGNED));
    CHECK(e->value == 64250 && e->age_ms == 25u);
    e = find_entry(out, NAGI_TELEMETRY_GFX_ACTIVITY, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 8320);
    e = find_entry(out, NAGI_TELEMETRY_SDMA_ACTIVITY, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 1250);
    e = find_entry(out, NAGI_TELEMETRY_SUBMIT_ACTIVITY, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 9100);
    e = find_entry(out, NAGI_TELEMETRY_BOARD_TEMP, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 41500 && e->age_ms == 500u);
    e = find_entry(out, NAGI_TELEMETRY_BOARD_TEMP, 1u);
    CHECK(e != NULL && (e->flags & (NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_SIGNED)) && e->value == -2500);
    CHECK(find_entry(out, NAGI_TELEMETRY_BOARD_TEMP, 2u) == NULL);
    e = find_entry(out, NAGI_TELEMETRY_FAN_RPM, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 2150 && e->age_ms == 500u);
    e = find_entry(out, NAGI_TELEMETRY_FAN_RPM, 1u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);
    e = find_entry(out, NAGI_TELEMETRY_FAN_DUTY, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 4500);
    e = find_entry(out, NAGI_TELEMETRY_VRAM_TOTAL, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == (nagi_telemetry_i64)0x200000000ull && e->age_ms == 0u);
    e = find_entry(out, NAGI_TELEMETRY_METRICS_COUNTER, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 4242);
}

/* ---- Test 2: 8-core patched layout full emission ---- */
static void test_8core_patched_emission(void)
{
    unsigned char raw_smu[BC250_SMU_METRICS_COPY_BYTES];
    unsigned char out[NAGI_TELEMETRY_DEFAULT_BYTES];
    struct nagi_bc250_telemetry_input in;
    const struct nagi_telemetry_entry* e;
    unsigned int i;

    memset(raw_smu, 0, sizeof(raw_smu));
    for (i = 0; i < 8u; i++) {
        put16(raw_smu, BC250_SMU_METRICS_8C_OFF_CORE_CLK + i * 2u, 3200u + i * 50u);
        put32(raw_smu, BC250_SMU_METRICS_8C_OFF_CORE_POWER + i * 4u, 2000u + i * 100u);
        put16(raw_smu, BC250_SMU_METRICS_8C_OFF_CORE_TEMP + i * 2u, 5700u + i * 50u);
        put16(raw_smu, BC250_SMU_METRICS_8C_OFF_C0 + i * 2u, 80u);
    }
    put16(raw_smu, BC250_SMU_METRICS_8C_OFF_L3_CLK, 3500u);
    put16(raw_smu, BC250_SMU_METRICS_8C_OFF_L3_CLK + 2u, 3500u);
    put16(raw_smu, BC250_SMU_METRICS_8C_OFF_L3_TEMP, 6000u);
    put16(raw_smu, BC250_SMU_METRICS_8C_OFF_L3_TEMP + 2u, 5900u);
    put16(raw_smu, BC250_SMU_METRICS_8C_OFF_GFXCLK, 1900u);
    put16(raw_smu, BC250_SMU_METRICS_8C_OFF_GFX_TEMP, 6600u);
    put32(raw_smu, BC250_SMU_METRICS_8C_OFF_VOLTAGE, 1100u);
    put32(raw_smu, BC250_SMU_METRICS_8C_OFF_VOLTAGE + 4u, 960u);
    put32(raw_smu, BC250_SMU_METRICS_8C_OFF_POWER, 30000u);
    put32(raw_smu, BC250_SMU_METRICS_8C_OFF_POWER + 4u, 65000u);
    put32(raw_smu, BC250_SMU_METRICS_8C_OFF_SOCKET, 110000u);
    put16(raw_smu, BC250_SMU_METRICS_8C_OFF_SOC_TEMP, 6500u);
    put16(raw_smu, BC250_SMU_METRICS_8C_OFF_EDGE_TEMP, 6400u);
    put32(raw_smu, BC250_SMU_METRICS_8C_HALF + BC250_SMU_METRICS_8C_OFF_SOCKET, 108000u);
    put32(raw_smu, BC250_SMU_METRICS_8C_OFF_ACCNT, 777u);

    memset(&in, 0, sizeof(in));
    init_common_dpm_hwmon(&in);
    in.smu_state = BC250_SMU_METRICS_STATE_OK;
    in.smu_layout = BC250_SMU_METRICS_LAYOUT_8CORE;
    in.smu_has_table = 1;
    in.smu_table_at_100ns = in.now_100ns - 1000000ull;
    CHECK(bc250_smu_metrics_parse_ex(raw_smu, sizeof(raw_smu), BC250_SMU_METRICS_LAYOUT_8CORE, 8u, &in.smu) ==
          BC250_SMU_METRICS_PARSE_OK);

    CHECK(nagi_bc250_telemetry_serialize(&in, out, sizeof(out)));
    for (i = 0; i < 8u; i++) {
        e = find_entry(out, NAGI_TELEMETRY_CORE_TEMP, (nagi_telemetry_u16)i);
        CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == (nagi_telemetry_i64)(5700u + i * 50u));
        e = find_entry(out, NAGI_TELEMETRY_CORE_POWER, (nagi_telemetry_u16)i);
        CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == (nagi_telemetry_i64)(2000u + i * 100u));
        e = find_entry(out, NAGI_TELEMETRY_CORE_C0, (nagi_telemetry_u16)i);
        CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 8000);
    }
    e = find_entry(out, NAGI_TELEMETRY_CPU_TEMP, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 6050); /* Core[7] = 6050 > L3[0] = 6000 */
    e = find_entry(out, NAGI_TELEMETRY_GFX_CLK_TABLE, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 1900);
}

/* ---- Test 3: Live Unit A 8-core stock SMU capture from table.txt ---- */
static void test_unita_8core_stock_table_txt(void)
{
    /* PHASE all from P:\BC-250\scratch\t39\unita-takeover\raw-smu-1\table.txt */
    static const unsigned int p_all[71] = {
        0x0DAC0DAC,0x0DAC0DAC,0x0DAC0DAC,0x0DAC0DAC,0x00000774,0x00000733,0x00000734,0x00000702,
        0x00000750,0x00000723,0x0000074C,0x1FA41F40,0x0DAC0DAC,0x1EAA1F40,0x00640064,0x00640064,
        0x00640064,0x1CE80064,0x000004E6,0x01C20457,0x000004C8,0x00000332,0x00003675,0x0000522F,
        0x000042B5,0x00004349,0x0000ED74,0x156316A8,0x00000000,0x0DAC0DAC,0x0DAC0DAC,0x0DAC0DAC,
        0x0026C0FB,0x000006F3,0x000006A9,0x000006F0,0x000006A8,0x000006DF,0x0025CB15,0x001E88DE,
        0x1FA11EDC,0x15CB151A,0x1E781EEE,0x00640064,0x00640064,0x00640064,0x0D6A0064,0x000004E6,
        0x01C20457,0x000004C2,0x00000332,0x000036C1,0x0000522E,0x000042F4,0x00004348,0x0000EE4E,
        0x152F167E,0x00000000,0x232AEF80,0x24AF1A72,0x000003F9,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,
        0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF };
    unsigned char raw_smu[BC250_SMU_METRICS_COPY_BYTES];
    unsigned char out[NAGI_TELEMETRY_DEFAULT_BYTES];
    struct nagi_bc250_telemetry_input in;
    const struct nagi_telemetry_entry* e;
    unsigned int i;

    unpack_words(raw_smu, p_all, 71u);
    memset(&in, 0, sizeof(in));
    init_common_dpm_hwmon(&in);
    in.smu_state = BC250_SMU_METRICS_STATE_OK;
    in.smu_layout = BC250_SMU_METRICS_LAYOUT_STOCK;
    in.smu_has_table = 1;
    in.smu_table_at_100ns = in.now_100ns - 3000000ull; /* 300 ms ago */
    CHECK(bc250_smu_metrics_parse_ex(raw_smu, sizeof(raw_smu), BC250_SMU_METRICS_LAYOUT_STOCK, 8u, &in.smu) ==
          BC250_SMU_METRICS_PARSE_OK);

    CHECK(nagi_bc250_telemetry_serialize(&in, out, sizeof(out)));

    /* GFX_CLK_DIRECT works from DPM while GFX_CLK_TABLE is lost (VALID=0, value=0). */
    e = find_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 1750);
    e = find_entry(out, NAGI_TELEMETRY_GFX_CLK_TABLE, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);

    /* CorePower[0] lost, CorePower[1..7] valid; CoreTemp[0..3,6..7] lost, CoreTemp[4..5] valid; CoreC0[7] lost. */
    e = find_entry(out, NAGI_TELEMETRY_CORE_POWER, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);
    for (i = 1u; i < 8u; i++) {
        e = find_entry(out, NAGI_TELEMETRY_CORE_POWER, (nagi_telemetry_u16)i);
        CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value > 1700);
    }
    for (i = 0u; i < 8u; i++) {
        e = find_entry(out, NAGI_TELEMETRY_CORE_TEMP, (nagi_telemetry_u16)i);
        CHECK(e != NULL);
        if (i == 4u || i == 5u) {
            CHECK((e->flags & NAGI_TELEMETRY_VALID) && e->value >= 8000);
        } else {
            CHECK((e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);
        }
        e = find_entry(out, NAGI_TELEMETRY_CORE_CLK, (nagi_telemetry_u16)i);
        CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 3500);
        e = find_entry(out, NAGI_TELEMETRY_CORE_C0, (nagi_telemetry_u16)i);
        CHECK(e != NULL);
        if (i < 7u) {
            CHECK((e->flags & NAGI_TELEMETRY_VALID) && e->value == 10000);
        } else {
            CHECK((e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);
        }
    }
    e = find_entry(out, NAGI_TELEMETRY_L3_CLK, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 3500);
    e = find_entry(out, NAGI_TELEMETRY_L3_TEMP, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 8000);
    e = find_entry(out, NAGI_TELEMETRY_CPU_TEMP, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == 8100);
    e = find_entry(out, NAGI_TELEMETRY_VRAM_TOTAL, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) && e->value == (nagi_telemetry_i64)0x200000000ull);
}

/* ---- Test 4: TTL expiry / stale handling per source ---- */
static void test_ttl_expiry_and_stale(void)
{
    unsigned char raw_smu[BC250_SMU_METRICS_COPY_BYTES];
    unsigned char out[NAGI_TELEMETRY_DEFAULT_BYTES];
    struct nagi_bc250_telemetry_input in;
    const struct nagi_telemetry_header* h;
    const struct nagi_telemetry_entry* e;

    memset(raw_smu, BC250_SMU_METRICS_POISON, sizeof(raw_smu));
    memset(raw_smu, 0, BC250_SMU_METRICS_BYTES);
    put16(raw_smu, BC250_SMU_METRICS_OFF_GFXCLK, 1500u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_GFX_TEMP, 6200u);
    put16(raw_smu, BC250_SMU_METRICS_OFF_SOC_TEMP, 6000u);
    put32(raw_smu, BC250_SMU_METRICS_OFF_SOCKET, 75000u);
    put32(raw_smu, BC250_SMU_METRICS_HALF + BC250_SMU_METRICS_OFF_SOCKET, 74000u);

    memset(&in, 0, sizeof(in));
    init_common_dpm_hwmon(&in);
    in.smu_state = BC250_SMU_METRICS_STATE_OK;
    in.smu_layout = BC250_SMU_METRICS_LAYOUT_STOCK;
    in.smu_has_table = 1;
    CHECK(bc250_smu_metrics_parse_ex(raw_smu, sizeof(raw_smu), BC250_SMU_METRICS_LAYOUT_STOCK, 6u, &in.smu) ==
          BC250_SMU_METRICS_PARSE_OK);

    /* Expire SMU (3500 ms > 3000 ms) while DPM (25 ms) and Hwmon (500 ms) remain fresh. */
    in.smu_table_at_100ns = in.now_100ns - 35000000ull; /* 3500 ms */
    CHECK(nagi_bc250_telemetry_serialize(&in, out, sizeof(out)));
    h = (const struct nagi_telemetry_header*)out;
    CHECK((h->flags & NAGI_TELEMETRY_HDR_TABLE_STALE) != 0u);
    e = find_entry(out, NAGI_TELEMETRY_SOCKET_POWER, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) != 0u);
    CHECK(e->value == 0 && e->age_ms == 3500u);
    /* DPM and Hwmon are still fresh! */
    e = find_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) != 0u && (e->flags & NAGI_TELEMETRY_STALE) == 0u && e->value == 1750);
    e = find_entry(out, NAGI_TELEMETRY_FAN_RPM, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) != 0u && e->value == 2150);

    /* Now expire DPM (4200 ms) and Hwmon (5100 ms) too. */
    in.dpm_snap_at_100ns = in.now_100ns - 42000000ull;
    in.hwmon_sample_at_100ns = in.now_100ns - 51000000ull;
    CHECK(nagi_bc250_telemetry_serialize(&in, out, sizeof(out)));
    e = find_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) != 0u);
    CHECK(e->value == 0 && e->age_ms == 4200u);
    e = find_entry(out, NAGI_TELEMETRY_FAN_RPM, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) != 0u);
    CHECK(e->value == 0 && e->age_ms == 5100u);
    /* VRAM_TOTAL unavailable: both vram_enabled == 0 (with non-zero length) and vram_length == 0
     * (with vram_enabled == 1) MUST emit VALID = 0, value = 0, age_ms = AGE_UNKNOWN. */
    in.vram_enabled = 0;
    in.vram_length = 0x200000000ull;
    CHECK(nagi_bc250_telemetry_serialize(&in, out, sizeof(out)));
    e = find_entry(out, NAGI_TELEMETRY_VRAM_TOTAL, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);
    CHECK(e->age_ms == NAGI_TELEMETRY_AGE_UNKNOWN);

    in.vram_enabled = 1;
    in.vram_length = 0ull;
    CHECK(nagi_bc250_telemetry_serialize(&in, out, sizeof(out)));
    e = find_entry(out, NAGI_TELEMETRY_VRAM_TOTAL, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);
    CHECK(e->age_ms == NAGI_TELEMETRY_AGE_UNKNOWN);
}

/* ---- Test 5: Buffer boundary canaries ---- */
static void test_buffer_boundaries(void)
{
    struct nagi_bc250_telemetry_input in;
    unsigned char raw[NAGI_TELEMETRY_HEADER_BYTES + 100u * NAGI_TELEMETRY_ENTRY_BYTES + 32u];
    const struct nagi_telemetry_header* h;
    nagi_telemetry_u32 full_total;

    memset(&in, 0, sizeof(in));
    init_common_dpm_hwmon(&in);

    /* < 80 bytes and misaligned sizes rejected. */
    CHECK(!nagi_bc250_telemetry_serialize(&in, raw, 79u));
    CHECK(!nagi_bc250_telemetry_serialize(&in, raw, 80u + 12u));

    /* Capacity = 0: header written, total_count > 0, count == 0, canary untouched. */
    memset(raw, 0xCC, sizeof(raw));
    CHECK(nagi_bc250_telemetry_serialize(&in, raw, NAGI_TELEMETRY_HEADER_BYTES));
    h = (const struct nagi_telemetry_header*)raw;
    CHECK(h->capacity == 0u && h->count == 0u && h->total_count > 0u);
    full_total = h->total_count;
    CHECK(all_bytes_eq(raw + NAGI_TELEMETRY_HEADER_BYTES, 32u, 0xCCu));

    /* Capacity = 1: count == 1, total_count == full_total, canary untouched. */
    memset(raw, 0xA5, sizeof(raw));
    CHECK(nagi_bc250_telemetry_serialize(&in, raw, NAGI_TELEMETRY_HEADER_BYTES + NAGI_TELEMETRY_ENTRY_BYTES));
    CHECK(h->capacity == 1u && h->count == 1u && h->total_count == full_total);
    CHECK(all_bytes_eq(raw + NAGI_TELEMETRY_HEADER_BYTES + NAGI_TELEMETRY_ENTRY_BYTES, 32u, 0xA5u));

    /* Exact fit: capacity == full_total. */
    memset(raw, 0x5A, sizeof(raw));
    CHECK(nagi_bc250_telemetry_serialize(&in, raw,
                                         NAGI_TELEMETRY_HEADER_BYTES + full_total * NAGI_TELEMETRY_ENTRY_BYTES));
    CHECK(h->capacity == full_total && h->count == full_total && h->total_count == full_total);
    CHECK(all_bytes_eq(raw + NAGI_TELEMETRY_HEADER_BYTES + full_total * NAGI_TELEMETRY_ENTRY_BYTES, 32u, 0x5Au));

    /* Oversized: capacity == 96 > full_total -> unused tail + guard canary untouched. */
    memset(raw, 0x3C, sizeof(raw));
    CHECK(nagi_bc250_telemetry_serialize(&in, raw, NAGI_TELEMETRY_DEFAULT_BYTES));
    CHECK(h->capacity == 96u && h->count == full_total && h->total_count == full_total);
    CHECK(all_bytes_eq(raw + NAGI_TELEMETRY_HEADER_BYTES + full_total * NAGI_TELEMETRY_ENTRY_BYTES,
                       (96u - full_total) * NAGI_TELEMETRY_ENTRY_BYTES + 32u, 0x3Cu));
}

/* ---- Test 6: Spliced production KMD TelemetryEscapeDispatch gates ---- */
static void test_kmd_dispatch_gates(void)
{
    static const BC250_DEVICE_PROFILE phx_profile = {
        BC250_PCI_VENDOR_AMD, 0x15BFu, "Phoenix", NULL,
        BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_3_1_4,
        1u, 2u, 3u, 12u, 12u,
        BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_DIRECT_DCN,
        BC250_BUDGET_DISCRETE_SPLIT, BC250_CU_UNLOCK_NONE, 0u, 0x8000ul
    };
    BC250_DEVICE dev;
    DXGKARG_ESCAPE esc;
    unsigned char buf[NAGI_TELEMETRY_DEFAULT_BYTES];
    struct nagi_telemetry_header* h = (struct nagi_telemetry_header*)buf;

    memset(&dev, 0, sizeof(dev));
    dev.Profile = &g_Bc250DeviceProfiles[0]; /* BC-250 1002:13FE */
    dev.StartInfo.AdapterLuid.LowPart = 0x11223344u;
    dev.StartInfo.AdapterLuid.HighPart = 0x00000002;
    dev.StartHealth.Generation = 99ull;
    dev.StartHealth.Readers = 1;
    dev.Started = TRUE;
    dev.RetainedPowerPhase = 0;
    dev.VramEnabled = TRUE;
    dev.VramLength = 0x200000000ull;
    dev.MockDpmSnap.Flags = BC250_DPM_FLAG_RUNNING | BC250_DPM_FLAG_CLOCK;
    dev.MockDpmSnap.ObservedMHz = 1600u;
    dev.MockDpmSnap.SnapAt = g_MockNow100Ns - 100000ull;

    memset(&esc, 0, sizeof(esc));
    esc.pPrivateDriverData = buf;
    esc.PrivateDriverDataSize = sizeof(buf);
    esc.Flags.NoAdapterSynchronization = 1;

    /* 1. Malformed sizes rejected with STATUS_INVALID_PARAMETER. */
    esc.PrivateDriverDataSize = 79u;
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_INVALID_PARAMETER);
    esc.PrivateDriverDataSize = NAGI_TELEMETRY_HEADER_BYTES + 12u;
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_INVALID_PARAMETER);
    esc.PrivateDriverDataSize = sizeof(buf);

    /* 2. Missing or wrong NoAdapterSynchronization refused, entries zeroed. */
    memset(buf, 0xEE, sizeof(buf));
    esc.Flags.Value = 0u;
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_REFUSED && h->nt_status == (ULONG)STATUS_INVALID_PARAMETER);
    CHECK(all_bytes_eq(buf + NAGI_TELEMETRY_HEADER_BYTES, sizeof(buf) - NAGI_TELEMETRY_HEADER_BYTES, 0u));

    memset(buf, 0xEE, sizeof(buf));
    esc.Flags.Value = 0u; esc.Flags.HardwareAccess = 1;
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_REFUSED && h->nt_status == (ULONG)STATUS_INVALID_PARAMETER);

    esc.Flags.Value = 0u; esc.Flags.HardwareAccess = 1; esc.Flags.NoAdapterSynchronization = 1;
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_REFUSED && h->nt_status == (ULONG)STATUS_INVALID_PARAMETER);

    /* 3. Stopped or D3-suspended adapter refused with STATUS_DEVICE_NOT_READY & entries zeroed. */
    esc.Flags.Value = 0u; esc.Flags.NoAdapterSynchronization = 1;
    dev.Started = FALSE;
    memset(buf, 0xEE, sizeof(buf));
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_REFUSED && h->nt_status == (ULONG)STATUS_DEVICE_NOT_READY);
    CHECK(all_bytes_eq(buf + NAGI_TELEMETRY_HEADER_BYTES, sizeof(buf) - NAGI_TELEMETRY_HEADER_BYTES, 0u));
    dev.Started = TRUE;

    dev.RetainedPowerPhase = 2; /* SUSPENDED */
    memset(buf, 0xEE, sizeof(buf));
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_REFUSED && h->nt_status == (ULONG)STATUS_DEVICE_NOT_READY);
    CHECK(all_bytes_eq(buf + NAGI_TELEMETRY_HEADER_BYTES, sizeof(buf) - NAGI_TELEMETRY_HEADER_BYTES, 0u));
    dev.RetainedPowerPhase = 0;

    /* 4. Rundown closed refused with STATUS_DELETE_PENDING. */
    dev.StartHealth.Readers = 0;
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_REFUSED && h->nt_status == (ULONG)STATUS_DELETE_PENDING);
    dev.StartHealth.Readers = 1;

    /* 5. Phoenix adapter returns STATUS_NOT_SUPPORTED when Phoenix KMD is not compiled in. */
#if !(defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD))
    dev.Profile = &phx_profile;
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_NOT_SUPPORTED);
    CHECK(h->status == BC250_ESCAPE_STATUS_REFUSED && h->nt_status == (ULONG)STATUS_NOT_SUPPORTED);
    dev.Profile = &g_Bc250DeviceProfiles[0];
#else
    (void)phx_profile;
#endif

    /* 6. Valid BC-250 calls succeed with monotonic sequence, LUID, epoch, and balanced rundown. */
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_DONE && h->nt_status == 0u);
    CHECK(h->adapter_luid == 0x0000000211223344ull && h->epoch == 99ull && h->sequence == 1ull);
    CHECK(h->copy_time_100ns == g_MockNow100Ns && g_MockRundownBalance == 0);
    CHECK(find_entry(buf, NAGI_TELEMETRY_GFX_CLK_DIRECT, 0u)->value == 1600);

    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->sequence == 2ull && g_MockRundownBalance == 0);

    /* 7. Concurrent governor tick advancing interrupt time during snapshot collection MUST NOT
     *    produce sample_at_100ns > copy_time_100ns (which would drop a healthy source to AGE_UNKNOWN). */
    {
        const ULONGLONG before = g_MockNow100Ns;
        const struct nagi_telemetry_entry* clk;
        dev.MockDpmSnap.ObservedMHz = 1850u;
        dev.MockClockAdvanceOnDpmCollect = 250000ull; /* +25 ms during DpmReadSnapshot */
        CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
        dev.MockClockAdvanceOnDpmCollect = 0ull;
        CHECK(h->status == BC250_ESCAPE_STATUS_DONE && h->sequence == 3ull && g_MockRundownBalance == 0);
        CHECK(h->copy_time_100ns == before + 250000ull && h->copy_time_100ns == dev.MockDpmSnap.SnapAt);
        clk = find_entry(buf, NAGI_TELEMETRY_GFX_CLK_DIRECT, 0u);
        CHECK(clk != NULL && (clk->flags & NAGI_TELEMETRY_VALID) != 0u && (clk->flags & NAGI_TELEMETRY_STALE) == 0u);
        CHECK(clk->value == 1850 && clk->age_ms == 0u);
    }
}

/* ---- Test 7: Phoenix pkg154-vcn1-stop.log T1 fixture (23 entries, 0 T2, rail polarity, STAPM W->mW) ---- */
static void init_phoenix_pkg154_boot(struct nagi_phx_telemetry_input* in)
{
    unsigned int i;
    memset(in, 0, sizeof(*in));
    in->escape_magic = BC250_ESCAPE_MAGIC;
    in->adapter_luid = 0x0000000300015BF0ull;
    in->epoch = 14ull;
    in->sequence = 5ull;
    in->now_100ns = 200000000ull; /* 20,000 ms */
    in->vram_enabled = 1;
    in->vram_length = 0xC0000000ull; /* 3 GiB Legion Go UMA */
    in->verified_features = NAGI_PHX_FEAT_LEGION_GO_PHASE1;

    /* Real Legion Go pkg154-vcn1-stop.log boot sample (#1, t=1.414 s). */
    in->clock_valid_mask = NAGI_PHX_TELEM_CLK_GFX_VALID | NAGI_PHX_TELEM_CLK_FCLK_VALID;
    in->gfxclk_direct_mhz = 800u;
    in->fclk_direct_mhz = 1200u;
    in->clock_time_100ns = in->now_100ns - 1200000ull; /* 120 ms ago */

    in->has_table = 1;
    in->table_stale = 0;
    in->table_time_100ns = in->now_100ns - 3400000ull; /* 340 ms ago */
    in->table.gfxclk_mhz = 800u;
    in->table.socclk_mhz = 400u;
    in->table.vclk_mhz = 800u;
    in->table.dclk_mhz = 800u;
    in->table.memclk_mhz = 800u;
    in->table.gfx_activity_centi = 45u;
    in->table.uvd_activity_centi = 0u;
    /* Reversed rail polarity vs BC-250: [0]=VDDCR_VDD (GFX), [1]=VDDCR_SOC (SOC). */
    in->table.power_mw[0] = 6041u;
    in->table.power_mw[1] = 1199u;
    in->table.gfx_temp_centi_c = 5312u;
    in->table.throttler_status = 0x0600u;
    in->table.current_socket_power_mw = 10961u;
    in->table.stapm_opn_limit_w = 30u;     /* W -> 30000 mW */
    in->table.stapm_current_limit_w = 20u; /* W -> 20000 mW */
    in->table.apu_power_mw = 18541u;
    in->table.infra_gfx_max_freq_mhz = 2700u;
    in->table.avg_gfxclk_mhz = 800u;
    in->table.avg_fclk_mhz = 754u;
    in->table.avg_socket_power_mw = 18541u;
    in->table.metrics_counter = 0x1D7u;

    /* Populate non-zero T2 fields to prove Phase 1 emits 0 unverified T2 entries. */
    in->table.voltage_mv[0] = 910u;
    in->table.voltage_mv[1] = 850u;
    in->table.current_ma[0] = 7000u;
    in->table.current_ma[1] = 1500u;
    for (i = 0; i < 8u; i++) {
        in->table.core_frequency_mhz[i] = 3300u;
        in->table.core_power_mw[i] = 1200u;
        in->table.core_temperature_centi_c[i] = 5600u;
        in->table.avg_core_c0_residency[i] = 50u;
    }
    in->table.l3_frequency_mhz = 3300u;
    in->table.l3_temperature_centi_c = 5500u;
    in->table.soc_temp_centi_c = 5100u;
    in->table.skin_temp_centi_c = 4200u;
    in->table.cur_temp_centi_c = 5400u;
    in->table.vdd_tdc_value_ma = 25000u;
    in->table.soc_tdc_value_ma = 12000u;
    in->table.vdd_edc_value_ma = 40000u;
    in->table.soc_edc_value_ma = 18000u;
    in->table.infra_cpu_max_freq_mhz = 5100u;
    in->table.avg_socclk_mhz = 400u;
    in->table.avg_vclk_mhz = 800u;
    in->table.avg_gfx_activity_centi = 50u;
    in->table.avg_vcn_activity_centi = 10u;
    in->table.avg_core_power_mw = 9000u;
}

static void check_phx_entry(const unsigned char* buf,
                            nagi_telemetry_u16 id,
                            nagi_telemetry_u16 unit,
                            nagi_telemetry_i64 value,
                            nagi_telemetry_u32 age_ms)
{
    const struct nagi_telemetry_entry* e = find_entry(buf, id, 0u);
    CHECK(e != NULL);
    if (e != NULL) {
        CHECK(e->unit == unit);
        CHECK((e->flags & NAGI_TELEMETRY_VALID) != 0u);
        CHECK((e->flags & NAGI_TELEMETRY_STALE) == 0u);
        CHECK(e->value == value);
        CHECK(e->age_ms == age_ms);
    }
}

static void test_phoenix_pkg154_t1_fixture(void)
{
    static const nagi_telemetry_u16 t2_ids[] = {
        NAGI_TELEMETRY_GFX_RAIL_VOLTAGE, NAGI_TELEMETRY_GFX_RAIL_CURRENT,
        NAGI_TELEMETRY_SOC_RAIL_VOLTAGE, NAGI_TELEMETRY_SOC_RAIL_CURRENT,
        NAGI_TELEMETRY_SOC_TEMP, NAGI_TELEMETRY_SKIN_TEMP, NAGI_TELEMETRY_EDGE_TEMP,
        NAGI_TELEMETRY_TCTL_TEMP, NAGI_TELEMETRY_CPU_TEMP, NAGI_TELEMETRY_CORE_TEMP,
        NAGI_TELEMETRY_L3_TEMP, NAGI_TELEMETRY_CPU_CLK, NAGI_TELEMETRY_CPU_CLK_LIMIT,
        NAGI_TELEMETRY_CORE_CLK, NAGI_TELEMETRY_L3_CLK, NAGI_TELEMETRY_SOC_CLK_AVG,
        NAGI_TELEMETRY_VCLK_AVG, NAGI_TELEMETRY_CORE_POWER, NAGI_TELEMETRY_CPU_POWER_AVG,
        NAGI_TELEMETRY_VDD_TDC_CURRENT, NAGI_TELEMETRY_SOC_TDC_CURRENT,
        NAGI_TELEMETRY_VDD_EDC_CURRENT, NAGI_TELEMETRY_SOC_EDC_CURRENT,
        NAGI_TELEMETRY_CPU_C0_AVG, NAGI_TELEMETRY_CORE_C0,
        NAGI_TELEMETRY_GFX_ACTIVITY_AVG, NAGI_TELEMETRY_VCN_ACTIVITY_AVG
    };
    struct nagi_phx_telemetry_input in;
    unsigned char out[NAGI_TELEMETRY_DEFAULT_BYTES];
    const struct nagi_telemetry_header* h;
    size_t i;

    init_phoenix_pkg154_boot(&in);
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    h = (const struct nagi_telemetry_header*)out;
    CHECK(h->magic == BC250_ESCAPE_MAGIC && h->command == NAGI_ESCAPE_GET_TELEMETRY);
    CHECK(h->status == BC250_ESCAPE_STATUS_DONE && h->nt_status == 0u);
    CHECK(h->flags == 0u && h->count == 23u && h->total_count == 23u);
    CHECK(h->adapter_luid == in.adapter_luid && h->epoch == 14ull && h->sequence == 5ull);

    /* All 23 Phase 1 T1 silicon-verified entries. */
    check_phx_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 800, 120u);
    check_phx_entry(out, NAGI_TELEMETRY_FCLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 1200, 120u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_CLK_TABLE, NAGI_TELEMETRY_UNIT_MHZ, 800, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_SOC_CLK, NAGI_TELEMETRY_UNIT_MHZ, 400, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_VCLK, NAGI_TELEMETRY_UNIT_MHZ, 800, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_DCLK, NAGI_TELEMETRY_UNIT_MHZ, 800, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_MEM_CLK, NAGI_TELEMETRY_UNIT_MHZ, 800, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_ACTIVITY, NAGI_TELEMETRY_UNIT_CENTI_PCT, 45, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_VCN_ACTIVITY, NAGI_TELEMETRY_UNIT_CENTI_PCT, 0, 340u);
    /* Phoenix rail polarity: Power[0] -> GFX_RAIL_POWER, Power[1] -> SOC_RAIL_POWER. */
    check_phx_entry(out, NAGI_TELEMETRY_GFX_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 6041, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_SOC_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 1199, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_TEMP, NAGI_TELEMETRY_UNIT_CENTI_C, 5312, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_THROTTLER_STATUS, NAGI_TELEMETRY_UNIT_BITMASK, 0x0600, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_SOCKET_POWER, NAGI_TELEMETRY_UNIT_MW, 10961, 340u);
    /* STAPM limits converted from W to mW (* 1000). */
    check_phx_entry(out, NAGI_TELEMETRY_STAPM_OPN_LIMIT, NAGI_TELEMETRY_UNIT_MW, 30000, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_STAPM_CURRENT_LIMIT, NAGI_TELEMETRY_UNIT_MW, 20000, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_APU_POWER, NAGI_TELEMETRY_UNIT_MW, 18541, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_CLK_LIMIT, NAGI_TELEMETRY_UNIT_MHZ, 2700, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_CLK_AVG, NAGI_TELEMETRY_UNIT_MHZ, 800, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_FCLK_AVG, NAGI_TELEMETRY_UNIT_MHZ, 754, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_SOCKET_POWER_AVG, NAGI_TELEMETRY_UNIT_MW, 18541, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_METRICS_COUNTER, NAGI_TELEMETRY_UNIT_COUNT, 0x1D7, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_VRAM_TOTAL, NAGI_TELEMETRY_UNIT_BYTES, (nagi_telemetry_i64)0xC0000000ull, 0u);

    /* Zero T2 entries emitted in Phase 1. */
    for (i = 0; i < sizeof(t2_ids) / sizeof(t2_ids[0]); i++) {
        CHECK(find_entry(out, t2_ids[i], 0u) == NULL);
    }

    /* Real Legion Go pkg154-vcn1-stop.log peak-load sample (#7, t=16.280 s). */
    in.gfxclk_direct_mhz = 2371u;
    in.fclk_direct_mhz = 937u;
    in.table.gfxclk_mhz = 2371u;
    in.table.avg_gfxclk_mhz = 2236u;
    in.table.avg_fclk_mhz = 953u;
    in.table.memclk_mhz = 937u;
    in.table.socclk_mhz = 800u;
    in.table.gfx_activity_centi = 8518u;
    in.table.gfx_temp_centi_c = 6250u;
    in.table.infra_gfx_max_freq_mhz = 2371u;
    in.table.throttler_status = 0x0602u;
    in.table.current_socket_power_mw = 18465u;
    in.table.apu_power_mw = 33397u;
    in.table.avg_socket_power_mw = 33397u;
    in.table.metrics_counter = 0x101u; /* lower than 0x1D7: non-monotonic counter accepted */
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    check_phx_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 2371, 120u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_ACTIVITY, NAGI_TELEMETRY_UNIT_CENTI_PCT, 8518, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_TEMP, NAGI_TELEMETRY_UNIT_CENTI_C, 6250, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_APU_POWER, NAGI_TELEMETRY_UNIT_MW, 33397, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_METRICS_COUNTER, NAGI_TELEMETRY_UNIT_COUNT, 0x101, 340u);
}

/* ---- Test 8: Phoenix fail-closed range bounds & feature-mask gating ---- */
static void test_phoenix_range_fail_closed(void)
{
    struct nagi_phx_telemetry_input in;
    unsigned char out[NAGI_TELEMETRY_DEFAULT_BYTES];
    const struct nagi_telemetry_header* h;
    const struct nagi_telemetry_entry* e;

    init_phoenix_pkg154_boot(&in);
    /* Boundary values that MUST remain valid. */
    in.table.gfx_activity_centi = 10000u;
    in.table.uvd_activity_centi = 10000u;
    in.table.gfx_temp_centi_c = 15000u;
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    check_phx_entry(out, NAGI_TELEMETRY_GFX_ACTIVITY, NAGI_TELEMETRY_UNIT_CENTI_PCT, 10000, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_VCN_ACTIVITY, NAGI_TELEMETRY_UNIT_CENTI_PCT, 10000, 340u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_TEMP, NAGI_TELEMETRY_UNIT_CENTI_C, 15000, 340u);

    /* Out-of-range values MUST fail closed (VALID=0, value=0). */
    in.table.gfx_activity_centi = 10001u;
    in.table.uvd_activity_centi = 10001u;
    in.table.gfx_temp_centi_c = 0u;
    in.gfxclk_direct_mhz = 0xFFFFFFFFu;
    in.fclk_direct_mhz = 0xFFFFFFFFu;
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    e = find_entry(out, NAGI_TELEMETRY_GFX_ACTIVITY, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);
    e = find_entry(out, NAGI_TELEMETRY_VCN_ACTIVITY, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);
    e = find_entry(out, NAGI_TELEMETRY_GFX_TEMP, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);
    e = find_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);
    e = find_entry(out, NAGI_TELEMETRY_FCLK_DIRECT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);

    in.table.gfx_temp_centi_c = 15001u;
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    e = find_entry(out, NAGI_TELEMETRY_GFX_TEMP, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0);

    /* VRAM fail-closed on either vram_enabled==0 or vram_length==0. */
    in.vram_enabled = 0;
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    e = find_entry(out, NAGI_TELEMETRY_VRAM_TOTAL, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0 && e->age_ms == NAGI_TELEMETRY_AGE_UNKNOWN);
    in.vram_enabled = 1;
    in.vram_length = 0ull;
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    e = find_entry(out, NAGI_TELEMETRY_VRAM_TOTAL, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && e->value == 0 && e->age_ms == NAGI_TELEMETRY_AGE_UNKNOWN);

    /* Feature mask == 0 emits only VRAM_TOTAL (1 entry). */
    in.verified_features = 0u;
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    h = (const struct nagi_telemetry_header*)out;
    CHECK(h->count == 1u && h->total_count == 1u);
}

/* ---- Test 9: Independent 4000 ms clock vs table TTL and TableStale / AwaitingChange ---- */
static void test_phoenix_independent_ttl_and_stale(void)
{
    struct nagi_phx_telemetry_input in;
    unsigned char out[NAGI_TELEMETRY_DEFAULT_BYTES];
    const struct nagi_telemetry_header* h;
    const struct nagi_telemetry_entry* e;

    /* At 3999.9999 ms (39,999,999 100ns): both fresh. */
    init_phoenix_pkg154_boot(&in);
    in.clock_time_100ns = in.now_100ns - 39999999ull;
    in.table_time_100ns = in.now_100ns - 39999999ull;
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    h = (const struct nagi_telemetry_header*)out;
    CHECK((h->flags & NAGI_TELEMETRY_HDR_TABLE_STALE) == 0u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 800, 3999u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 6041, 3999u);

    /* Clock expired (4000 ms) while table stays fresh (200 ms): HDR_TABLE_STALE stays 0! */
    in.clock_time_100ns = in.now_100ns - 40000000ull;
    in.table_time_100ns = in.now_100ns - 2000000ull;
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    CHECK((h->flags & NAGI_TELEMETRY_HDR_TABLE_STALE) == 0u);
    e = find_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) != 0u && e->value == 0 && e->age_ms == 4000u);
    e = find_entry(out, NAGI_TELEMETRY_FCLK_DIRECT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) != 0u && e->value == 0 && e->age_ms == 4000u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 6041, 200u);

    /* Table expired (4000 ms) while clock stays fresh (150 ms): HDR_TABLE_STALE set, clocks stay valid! */
    in.clock_time_100ns = in.now_100ns - 1500000ull;
    in.table_time_100ns = in.now_100ns - 40000000ull;
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    CHECK((h->flags & NAGI_TELEMETRY_HDR_TABLE_STALE) != 0u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 800, 150u);
    check_phx_entry(out, NAGI_TELEMETRY_FCLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 1200, 150u);
    e = find_entry(out, NAGI_TELEMETRY_GFX_RAIL_POWER, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) != 0u && e->value == 0 && e->age_ms == 4000u);
    e = find_entry(out, NAGI_TELEMETRY_STAPM_OPN_LIMIT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) != 0u && e->value == 0);

    /* AwaitingChange post-sleep timeout (table_stale=1, has_table=0, table_time=0) while clocks fresh. */
    in.has_table = 0;
    in.table_stale = 1;
    in.table_time_100ns = 0ull;
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    CHECK((h->flags & NAGI_TELEMETRY_HDR_TABLE_STALE) != 0u);
    check_phx_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 800, 150u);
    e = find_entry(out, NAGI_TELEMETRY_SOCKET_POWER, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) != 0u &&
          e->value == 0 && e->age_ms == NAGI_TELEMETRY_AGE_UNKNOWN);

    /* Negative clock-skew guard: now_100ns < clock_time_100ns and now_100ns < table_time_100ns
     * MUST NOT underflow unsigned subtraction; must emit AGE_UNKNOWN, VALID=0, STALE=0, value=0. */
    init_phoenix_pkg154_boot(&in);
    in.clock_time_100ns = in.now_100ns + 500000ull; /* +50 ms in the future */
    in.table_time_100ns = in.now_100ns + 900000ull; /* +90 ms in the future */
    CHECK(nagi_phx_telemetry_serialize(&in, out, sizeof(out)));
    CHECK((h->flags & NAGI_TELEMETRY_HDR_TABLE_STALE) == 0u);
    e = find_entry(out, NAGI_TELEMETRY_GFX_CLK_DIRECT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) == 0u &&
          e->value == 0 && e->age_ms == NAGI_TELEMETRY_AGE_UNKNOWN);
    e = find_entry(out, NAGI_TELEMETRY_FCLK_DIRECT, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) == 0u &&
          e->value == 0 && e->age_ms == NAGI_TELEMETRY_AGE_UNKNOWN);
    e = find_entry(out, NAGI_TELEMETRY_GFX_RAIL_POWER, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) == 0u &&
          e->value == 0 && e->age_ms == NAGI_TELEMETRY_AGE_UNKNOWN);
    e = find_entry(out, NAGI_TELEMETRY_SOCKET_POWER, 0u);
    CHECK(e != NULL && (e->flags & NAGI_TELEMETRY_VALID) == 0u && (e->flags & NAGI_TELEMETRY_STALE) == 0u &&
          e->value == 0 && e->age_ms == NAGI_TELEMETRY_AGE_UNKNOWN);
}

/* ---- Test 10: Phoenix buffer boundary canaries (0 / 1 / 22 / 23 / 96) ---- */
static void test_phoenix_buffer_boundaries(void)
{
    static const unsigned int caps[] = { 0u, 1u, 22u, 23u, 96u };
    struct nagi_phx_telemetry_input in;
    unsigned char raw[NAGI_TELEMETRY_DEFAULT_BYTES + 32u];
    const struct nagi_telemetry_header* h = (const struct nagi_telemetry_header*)raw;
    size_t i;

    init_phoenix_pkg154_boot(&in);
    CHECK(!nagi_phx_telemetry_serialize(&in, raw, 79u));
    CHECK(!nagi_phx_telemetry_serialize(&in, raw, NAGI_TELEMETRY_HEADER_BYTES + 12u));

    for (i = 0; i < sizeof(caps) / sizeof(caps[0]); i++) {
        unsigned int cap = caps[i];
        unsigned int bytes = NAGI_TELEMETRY_HEADER_BYTES + cap * NAGI_TELEMETRY_ENTRY_BYTES;
        unsigned int expect_written = (cap < 23u) ? cap : 23u;
        unsigned int written_end = NAGI_TELEMETRY_HEADER_BYTES + expect_written * NAGI_TELEMETRY_ENTRY_BYTES;
        memset(raw, 0xA5, sizeof(raw));
        CHECK(nagi_phx_telemetry_serialize(&in, raw, bytes));
        CHECK(h->capacity == cap && h->count == expect_written && h->total_count == 23u);
        CHECK(all_bytes_eq(raw + written_end, sizeof(raw) - written_end, 0xA5u));
    }
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
/* ---- Test 11: Spliced KMD TelemetryEscapeDispatch Phoenix path (Lab + Phoenix KMD) ---- */
static void test_kmd_phoenix_dispatch(void)
{
    static const BC250_DEVICE_PROFILE phx_profile = {
        BC250_PCI_VENDOR_AMD, 0x15BFu, "Phoenix", NULL,
        BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_3_1_4,
        1u, 2u, 3u, 12u, 12u,
        BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_DIRECT_DCN,
        BC250_BUDGET_DISCRETE_SPLIT, BC250_CU_UNLOCK_NONE, 0u, 0x8000ul,
        BC250_MATCH_SUBSYSTEM | BC250_MATCH_REVISION, 0x381217AAu, 0x04u,
        BC250_INVENTORY_TABLE, 44u, 1u, 0u
    };
    BC250_DEVICE dev;
    PHOENIX_KMD_STATE phxState;
    DXGKARG_ESCAPE esc;
    unsigned char buf[NAGI_TELEMETRY_DEFAULT_BYTES];
    struct nagi_telemetry_header* h = (struct nagi_telemetry_header*)buf;
    NagiPhxSmuClocks clk;
    NagiPhxSmuMetrics basic;
    NagiPhxSmuMetricsFull full;
    BC250_SENSOR_SNAPSHOT sample;
    uint64_t luid = 0x0000000412345678ull;
    uint64_t epoch;
    uint64_t pauseTok;

    memset(&dev, 0, sizeof(dev));
    memset(&phxState, 0, sizeof(phxState));
    dev.Profile = &phx_profile;
    dev.StartInfo.AdapterLuid.LowPart = 0x12345678u;
    dev.StartInfo.AdapterLuid.HighPart = 0x00000004;
    dev.StartHealth.Generation = 55ull;
    dev.StartHealth.Readers = 1;
    dev.Started = TRUE;
    dev.RetainedPowerPhase = 0;
    dev.VramEnabled = TRUE;
    dev.VramLength = 0xC0000000ull;
    dev.PhoenixKmdRundown = 1;
    dev.PhoenixKmd = &phxState;

    memset(&esc, 0, sizeof(esc));
    esc.pPrivateDriverData = buf;
    esc.PrivateDriverDataSize = sizeof(buf);
    esc.Flags.NoAdapterSynchronization = 1;

    g_MockNow100Ns = 500000000ull; /* 50 s */
    g_MockPhxRundownBalance = 0;
    g_MockSensorLockBalance = 0;
    g_MockPhoenixQueueAsyncCalls = 0;
    g_MockSyncSmuCalls = 0;
    g_MockLockOwnerDevice = &dev;

    /* Before SensorsOpen: inactive -> STATUS_DEVICE_NOT_READY, entries zeroed, 0 refresh queues, balanced rundowns. */
    memset(buf, 0xEE, sizeof(buf));
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_REFUSED && h->nt_status == (ULONG)STATUS_DEVICE_NOT_READY);
    CHECK(all_bytes_eq(buf + NAGI_TELEMETRY_HEADER_BYTES, sizeof(buf) - NAGI_TELEMETRY_HEADER_BYTES, 0u));
    CHECK(g_MockPhxRundownBalance == 0 && g_MockSensorLockBalance == 0 && g_MockRundownBalance == 0 && g_MockPhoenixQueueAsyncCalls == 0);

    /* Open sensor session and publish real pkg154 boot sample. */
    Bc250PhxSensorsOpen(&dev.Sensors, luid, g_MockNow100Ns - 5000000ull);
    epoch = dev.Sensors.Cache.Last.Epoch;
    memset(&clk, 0, sizeof(clk));
    memset(&basic, 0, sizeof(basic));
    memset(&full, 0, sizeof(full));
    clk.valid_mask = NAGI_PHX_SMU_CLK_GFXCLK_VALID | NAGI_PHX_SMU_CLK_FCLK_VALID;
    clk.gfxclk_mhz = 800u;
    clk.fclk_mhz = 1200u;
    basic.metrics_counter = 0x1D7u;
    full.gfxclk_mhz = 800u;
    full.socclk_mhz = 400u;
    full.vclk_mhz = 800u;
    full.dclk_mhz = 800u;
    full.memclk_mhz = 800u;
    full.gfx_activity_centi = 45u;
    full.uvd_activity_centi = 0u;
    full.power_mw[0] = 6041u;
    full.power_mw[1] = 1199u;
    full.gfx_temp_centi_c = 5312u;
    full.throttler_status = 0x0600u;
    full.current_socket_power_mw = 10961u;
    full.stapm_opn_limit_w = 30u;
    full.stapm_current_limit_w = 20u;
    full.apu_power_mw = 18541u;
    full.infra_gfx_max_freq_mhz = 2700u;
    full.avg_gfxclk_mhz = 800u;
    full.avg_fclk_mhz = 754u;
    full.avg_socket_power_mw = 18541u;
    full.metrics_counter = 0x1D7u;

    Bc250PhxSensorSample(&sample, luid, epoch,
                         BC250_SENSOR_CLOCK_BITS | BC250_SENSOR_BIT(MetricsCounter),
                         &clk, &basic);
    CHECK(Bc250PhxSensorsPublish(&dev.Sensors, &sample, &full,
                                 g_MockNow100Ns - 1000000ull, g_MockNow100Ns - 2000000ull));

    /* Last sample was 500 ms ago (< 2000 ms) -> active succeeds, 23 entries, 0 async queues. */
    phxState.SmuLastSampleTicks = (LONG64)(g_MockNow100Ns - 5000000ull);
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_DONE && h->nt_status == 0u);
    CHECK(h->count == 23u && h->total_count == 23u && h->flags == 0u);
    CHECK(h->adapter_luid == luid && h->epoch == 55ull && h->sequence == 1ull);
    CHECK(g_MockPhxRundownBalance == 0 && g_MockSensorLockBalance == 0 && g_MockRundownBalance == 0);
    CHECK(g_MockPhoenixQueueAsyncCalls == 0 && g_MockSyncSmuCalls == 0);
    check_phx_entry(buf, NAGI_TELEMETRY_GFX_CLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 800, 100u);
    check_phx_entry(buf, NAGI_TELEMETRY_GFX_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 6041, 200u);
    check_phx_entry(buf, NAGI_TELEMETRY_SOC_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 1199, 200u);
    check_phx_entry(buf, NAGI_TELEMETRY_STAPM_OPN_LIMIT, NAGI_TELEMETRY_UNIT_MW, 30000, 200u);
    check_phx_entry(buf, NAGI_TELEMETRY_STAPM_CURRENT_LIMIT, NAGI_TELEMETRY_UNIT_MW, 20000, 200u);

    /* Idle refresh due (>= 2000 ms since SmuLastSampleTicks) -> queues PhoenixKmdQueueSmuSampleAsync ONCE. */
    phxState.SmuLastSampleTicks = (LONG64)(g_MockNow100Ns - 25000000ull);
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_DONE && h->sequence == 2ull);
    CHECK(g_MockPhoenixQueueAsyncCalls == 1 && g_MockSyncSmuCalls == 0);
    CHECK(g_MockPhxRundownBalance == 0 && g_MockSensorLockBalance == 0 && g_MockRundownBalance == 0);

    /* PhoenixKmdRundown closed (simulates PhoenixKmdRemove during Stop->Start replacement):
     * MUST NOT dereference Device->PhoenixKmd (poisoned sentinel pointer would fault if read!),
     * MUST NOT call PhoenixKmdQueueSmuSampleAsync, and MUST refuse with STATUS_DEVICE_NOT_READY. */
    {
        PVOID savedState = dev.PhoenixKmd;
        dev.PhoenixKmdRundown = 0;
        dev.PhoenixKmd = (PVOID)(uintptr_t)0xDEADBEEFull;
        memset(buf, 0xEE, sizeof(buf));
        CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
        CHECK(h->status == BC250_ESCAPE_STATUS_REFUSED && h->nt_status == (ULONG)STATUS_DEVICE_NOT_READY);
        CHECK(all_bytes_eq(buf + NAGI_TELEMETRY_HEADER_BYTES, sizeof(buf) - NAGI_TELEMETRY_HEADER_BYTES, 0u));
        CHECK(g_MockPhoenixQueueAsyncCalls == 1 && g_MockPhxRundownBalance == 0 &&
              g_MockSensorLockBalance == 0 && g_MockRundownBalance == 0);
        dev.PhoenixKmd = savedState;
        dev.PhoenixKmdRundown = 1;
    }

    /* Clock-race +25 ms inside SensorLock MUST NOT drop healthy source to AGE_UNKNOWN. */
    {
        const ULONGLONG before = g_MockNow100Ns;
        phxState.SmuLastSampleTicks = (LONG64)g_MockNow100Ns;
        dev.MockClockAdvanceOnSensorLock = 250000ull;
        CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
        dev.MockClockAdvanceOnSensorLock = 0ull;
        CHECK(h->status == BC250_ESCAPE_STATUS_DONE && h->sequence == 3ull);
        CHECK(h->copy_time_100ns == before + 250000ull);
        CHECK(g_MockPhxRundownBalance == 0 && g_MockSensorLockBalance == 0 && g_MockRundownBalance == 0);
        check_phx_entry(buf, NAGI_TELEMETRY_GFX_CLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 800, 0u);
        check_phx_entry(buf, NAGI_TELEMETRY_GFX_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 6041, 0u);
    }

    /* Paused for engine reset -> STATUS_DEVICE_NOT_READY, entries zeroed, no async queue! */
    pauseTok = Bc250PhxSensorsPause(&dev.Sensors);
    CHECK(pauseTok != 0ull);
    phxState.SmuLastSampleTicks = (LONG64)(g_MockNow100Ns - 50000000ull);
    memset(buf, 0xEE, sizeof(buf));
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_REFUSED && h->nt_status == (ULONG)STATUS_DEVICE_NOT_READY);
    CHECK(all_bytes_eq(buf + NAGI_TELEMETRY_HEADER_BYTES, sizeof(buf) - NAGI_TELEMETRY_HEADER_BYTES, 0u));
    CHECK(g_MockPhoenixQueueAsyncCalls == 1 && g_MockPhxRundownBalance == 0 &&
          g_MockSensorLockBalance == 0 && g_MockRundownBalance == 0);

    /* Resume after engine reset: AwaitingChange for >= 4000 ms sets HDR_TABLE_STALE without leaking old FullTable. */
    Bc250PhxSensorsResume(&dev.Sensors, luid, pauseTok, g_MockNow100Ns);
    g_MockNow100Ns += 45000000ull; /* +4500 ms without counter advancing */
    phxState.SmuLastSampleTicks = (LONG64)g_MockNow100Ns;
    CHECK(TelemetryEscapeDispatch(&dev, &esc) == STATUS_SUCCESS);
    CHECK(h->status == BC250_ESCAPE_STATUS_DONE && (h->flags & NAGI_TELEMETRY_HDR_TABLE_STALE) != 0u);
    CHECK(find_entry(buf, NAGI_TELEMETRY_GFX_RAIL_POWER, 0u)->value == 0);
    CHECK((find_entry(buf, NAGI_TELEMETRY_GFX_RAIL_POWER, 0u)->flags & NAGI_TELEMETRY_VALID) == 0u);
    CHECK((find_entry(buf, NAGI_TELEMETRY_GFX_RAIL_POWER, 0u)->flags & NAGI_TELEMETRY_STALE) != 0u);
    CHECK(g_MockPhxRundownBalance == 0 && g_MockSensorLockBalance == 0 && g_MockRundownBalance == 0 && g_MockSyncSmuCalls == 0);

    g_MockLockOwnerDevice = NULL;
}
#endif

int main(void)
{
    test_6core_stock_emission();
    test_8core_patched_emission();
    test_unita_8core_stock_table_txt();
    test_ttl_expiry_and_stale();
    test_buffer_boundaries();
    test_kmd_dispatch_gates();
    test_phoenix_pkg154_t1_fixture();
    test_phoenix_range_fail_closed();
    test_phoenix_independent_ttl_and_stale();
    test_phoenix_buffer_boundaries();
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    test_kmd_phoenix_dispatch();
#endif
    printf("telemetry_escape: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
