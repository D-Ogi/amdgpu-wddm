/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host TDD tests for driver/kmd/ps5_platform.c:
 * 1. DIG instance detection (DIG0 / DIG1 / fallback / ambiguous)
 * 2. Platform bind isolation (BC-250, Viola, 5 Oberon PCI IDs, NULL/unknown)
 * 3. Lifecycle Start -> Suspend -> Resume -> Stop, probe NACK unwind (0 leaks, 0 DCN writes),
 *    DpAudio.AudN update, IsConnected transitions, idempotent Stop. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>

#define BC250_HOST_TEST 1
#define _NTDDK_ 1

/* Minimal WDK type shims for host testing the exact production ps5_platform.c */
typedef unsigned long ULONG, *PULONG;
typedef long LONG, *PLONG, NTSTATUS;
typedef unsigned int UINT;
typedef unsigned short USHORT, WCHAR;
typedef const WCHAR* PCWSTR;
typedef unsigned char UCHAR, *PUCHAR, BOOLEAN, KIRQL;
typedef unsigned long long ULONGLONG;
typedef long long LONGLONG;
typedef size_t SIZE_T;
typedef void* PVOID;
typedef struct { ULONG Data1; USHORT Data2; USHORT Data3; UCHAR Data4[8]; } GUID, *LPGUID;
typedef struct { USHORT Length; USHORT MaximumLength; WCHAR* Buffer; } UNICODE_STRING, *PUNICODE_STRING;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef unsigned long KMUTEX;
typedef unsigned long KSPIN_LOCK;
typedef struct {
    ULONGLONG PixelRate;
    struct { UINT Numerator, Denominator; } HSyncFreq, VSyncFreq;
    struct { ULONG cx, cy; } ActiveSize, TotalSize;
    unsigned VideoStandard, ScanLineOrdering;
} D3DKMDT_VIDEO_SIGNAL_INFO;

#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define Executive 0
#define KernelMode 0
#define POOL_FLAG_NON_PAGED 0x40ULL
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS                   ((NTSTATUS)0x00000000L)
#define STATUS_INVALID_PARAMETER         ((NTSTATUS)0xC000000DL)
#define STATUS_ACCESS_DENIED             ((NTSTATUS)0xC0000022L)
#define STATUS_INSUFFICIENT_RESOURCES    ((NTSTATUS)0xC000009AL)
#define STATUS_DEVICE_DATA_ERROR         ((NTSTATUS)0xC000009CL)
#define STATUS_DEVICE_NOT_READY          ((NTSTATUS)0xC00000A3L)
#define STATUS_NOT_SUPPORTED             ((NTSTATUS)0xC00000BBL)
#define STATUS_INVALID_DEVICE_STATE      ((NTSTATUS)0xC0000184L)
#define STATUS_IO_DEVICE_ERROR           ((NTSTATUS)0xC0000185L)
#define STATUS_VARIABLE_NOT_FOUND        ((NTSTATUS)0xC0000100L)
#define UNREFERENCED_PARAMETER(x) ((void)(x))

#define BC250_DISPLAY_START_NO_POST   0ul
#define BC250_DISPLAY_START_INHERITED 1ul

#define BC250_REG_DMU_DP0_DP_VID_STREAM_CNTL 0x15730ul
#define BC250_REG_DMU_DP1_DP_VID_STREAM_CNTL 0x15B30ul
#define BC250_REG_DMU_DIG0_DIG_BE_CNTL       0x155BCul
#define BC250_REG_DMU_DIG1_DIG_BE_CNTL       0x159BCul

#include "device_profile.h"
#include "display_bridge.h"
#include "ps5_bridge.h"

typedef struct _BC250_DEVICE {
    const BC250_DEVICE_PROFILE*     Profile;
    const BC250_DISPLAY_BRIDGE_OPS* DisplayBridgeOps;
    PVOID                           DisplayBridgeContext;
    volatile ULONG*                 Mmio;
    ULONG                           DisplayStart;
    struct {
        ULONG AudN;
    } DpAudio;
} BC250_DEVICE;

/* Host mock state for kernel services */
static struct {
    unsigned long PoolAllocs;
    unsigned long PoolFrees;
    unsigned long ActiveAllocs;
    unsigned long DcnWrites;
    unsigned long DcnReads;
    unsigned long MutexAcquires;
    unsigned long MutexReleases;
    unsigned long UefiIrqlViolations;
    KIRQL         CurrentIrql;
    uintptr_t     MmioBase;
    ULONG RegDp0;
    ULONG RegDp1;
    ULONG RegDig0;
    ULONG RegDig1;
    ULONG SettingEnablePs5Bridge;
    ULONG SettingEnablePs5Frl;
    ULONG SettingEnablePs5VerdeModeset;
    ULONG SettingEnablePs5ExtendedModes;
    int   UefiBridgeType;     /* 0 = variable not found, 2 = FLAVA3, 3 = VERDE */
    unsigned char UefiEdid[BC250_EDID_MAX_BYTES];
    unsigned long UefiEdidLen;
    int   HasMockIo;
    BC250_PS5_BRIDGE_IO MockIo;
    unsigned long MockRegWrites;
    unsigned long MockBlankCalls;
    unsigned char MockLastBlankVal;
    int   MockHpdConnected;
    long  MockProbeStatus;
    BC250_PS5_BRIDGE_TYPE MockBridgeType;
} g_host;

static PVOID ExAllocatePool2(ULONGLONG Flags, SIZE_T Bytes, ULONG Tag)
{
    PVOID p;
    (void)Flags; (void)Tag;
    p = calloc(1, Bytes);
    if (p) {
        g_host.PoolAllocs++;
        g_host.ActiveAllocs++;
    }
    return p;
}

static void ExFreePoolWithTag(PVOID P, ULONG Tag)
{
    (void)Tag;
    if (P) {
        g_host.PoolFrees++;
        if (g_host.ActiveAllocs > 0) g_host.ActiveAllocs--;
        free(P);
    }
}

static void RtlZeroMemory(PVOID Dst, SIZE_T Len) { memset(Dst, 0, Len); }
static void RtlCopyMemory(PVOID Dst, const void* Src, SIZE_T Len) { memcpy(Dst, Src, Len); }
static void RtlInitUnicodeString(PUNICODE_STRING Dst, PCWSTR Src)
{
    size_t len = 0;
    while (Src && Src[len]) len++;
    Dst->Length = (USHORT)(len * sizeof(WCHAR));
    Dst->MaximumLength = (USHORT)((len + 1) * sizeof(WCHAR));
    Dst->Buffer = (WCHAR*)Src;
}
static void KeInitializeMutex(KMUTEX* M, ULONG Level) { (void)Level; *M = 0; }
static NTSTATUS KeWaitForSingleObject(KMUTEX* M, int Reason, int Mode, BOOLEAN Alertable, LARGE_INTEGER* Timeout)
{
    (void)Reason; (void)Mode; (void)Alertable; (void)Timeout;
    *M = 1;
    g_host.MutexAcquires++;
    /* KMUTEX keeps IRQL at PASSIVE_LEVEL (0). */
    return STATUS_SUCCESS;
}
static LONG KeReleaseMutex(KMUTEX* M, BOOLEAN Wait)
{
    (void)Wait;
    *M = 0;
    g_host.MutexReleases++;
    return 0;
}
static void KeInitializeSpinLock(KSPIN_LOCK* L) { *L = 0; }
static void KeAcquireSpinLock(KSPIN_LOCK* L, KIRQL* Old) { *L = 1; *Old = g_host.CurrentIrql; }
static void KeReleaseSpinLock(KSPIN_LOCK* L, KIRQL Old) { g_host.CurrentIrql = Old; *L = 0; }
static KIRQL KeGetCurrentIrql(void) { return g_host.CurrentIrql; }
static LONG InterlockedExchange(volatile LONG* Target, LONG Val)
{
    LONG prev = *Target;
    *Target = Val;
    return prev;
}
static LONG InterlockedCompareExchange(volatile LONG* Target, LONG Exch, LONG Comp)
{
    LONG prev = *Target;
    if (prev == Comp) *Target = Exch;
    return prev;
}
static NTSTATUS KeDelayExecutionThread(int Mode, BOOLEAN Alertable, LARGE_INTEGER* Interval)
{
    (void)Mode; (void)Alertable; (void)Interval;
    return STATUS_SUCCESS;
}

static ULONG GuardReadSetting(PCWSTR Name, ULONG Default)
{
    if (!Name) return Default;
    if (Name[0] == L'E' && Name[9] == L'B') return g_host.SettingEnablePs5Bridge;
    if (Name[0] == L'E' && Name[9] == L'F') return g_host.SettingEnablePs5Frl;
    if (Name[0] == L'E' && Name[9] == L'V') return g_host.SettingEnablePs5VerdeModeset;
    if (Name[0] == L'E' && Name[9] == L'E') return g_host.SettingEnablePs5ExtendedModes;
    return Default;
}

static void GuardLog(const char* Fmt, ...)
{
    (void)Fmt;
}

static ULONG READ_REGISTER_ULONG(volatile ULONG* Reg)
{
    ULONG offset = (ULONG)((uintptr_t)Reg - g_host.MmioBase);
    g_host.DcnReads++;
    switch (offset) {
    case BC250_REG_DMU_DP0_DP_VID_STREAM_CNTL: return g_host.RegDp0;
    case BC250_REG_DMU_DP1_DP_VID_STREAM_CNTL: return g_host.RegDp1;
    case BC250_REG_DMU_DIG0_DIG_BE_CNTL:       return g_host.RegDig0;
    case BC250_REG_DMU_DIG1_DIG_BE_CNTL:       return g_host.RegDig1;
    default: return 0ul;
    }
}

static NTSTATUS ExGetFirmwareEnvironmentVariable(
    PUNICODE_STRING VariableName, LPGUID VendorGuid, PVOID Value, PULONG ValueLength, PULONG Attributes)
{
    (void)VendorGuid;
    if (Attributes) *Attributes = 0;
    if (g_host.CurrentIrql != PASSIVE_LEVEL) {
        g_host.UefiIrqlViolations++;
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!VariableName || !VariableName->Buffer || !ValueLength) return STATUS_INVALID_PARAMETER;
    /* BridgeType variable */
    if (VariableName->Buffer[0] == L'P' && VariableName->Buffer[3] == L'B') {
        if (g_host.UefiBridgeType == 0) return STATUS_VARIABLE_NOT_FOUND;
        if (!Value || *ValueLength < sizeof(ULONG)) {
            *ValueLength = sizeof(ULONG);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        *(ULONG*)Value = (ULONG)g_host.UefiBridgeType;
        *ValueLength = sizeof(ULONG);
        return STATUS_SUCCESS;
    }
    /* BootEdid variable */
    if (VariableName->Buffer[0] == L'P' && VariableName->Buffer[3] == L'E') {
        if (g_host.UefiEdidLen == 0) return STATUS_VARIABLE_NOT_FOUND;
        if (!Value || *ValueLength < g_host.UefiEdidLen) {
            *ValueLength = g_host.UefiEdidLen;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        memcpy(Value, g_host.UefiEdid, g_host.UefiEdidLen);
        *ValueLength = g_host.UefiEdidLen;
        return STATUS_SUCCESS;
    }
    return STATUS_VARIABLE_NOT_FOUND;
}

static int Ps5HostOverrideIo(BC250_PS5_BRIDGE_IO* Io)
{
    if (!g_host.HasMockIo) return 0;
    *Io = g_host.MockIo;
    return 1;
}

/* Compile production ps5_platform.c directly into this host test binary. */
#include "../ps5_platform.c"

/* ---- Test assertions & fixtures ----------------------------------------------------------- */

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL line %d: %s\n", __LINE__, #cond); \
    } \
} while (0)

static void build_valid_edid(unsigned char* block)
{
    static const unsigned char hdr[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    unsigned long i;
    unsigned char sum = 0;
    memset(block, 0, 128);
    memcpy(block, hdr, 8);
    block[8] = 0x4D; block[9] = 0xD9;
    block[18] = 1; block[19] = 4;
    /* 1920x1080@60 DTD */
    block[54] = (unsigned char)(14850u & 0xFFu);
    block[55] = (unsigned char)((14850u >> 8) & 0xFFu);
    block[56] = (unsigned char)(1920u & 0xFFu);
    block[57] = (unsigned char)(280u & 0xFFu);
    block[58] = (unsigned char)(((1920u >> 8) << 4) | ((280u >> 8) & 0x0Fu));
    block[59] = (unsigned char)(1080u & 0xFFu);
    block[60] = (unsigned char)(45u & 0xFFu);
    block[61] = (unsigned char)(((1080u >> 8) << 4) | ((45u >> 8) & 0x0Fu));
    block[62] = 88u; block[63] = 44u; block[64] = (4u << 4) | 5u; block[71] = 0x1Eu;
    for (i = 0; i < 127; i++) sum = (unsigned char)(sum + block[i]);
    block[127] = (unsigned char)(0u - sum);
}

static long mock_plat_query_caps(void* ctx, BC250_PS5_BRIDGE_HW_INFO* out)
{
    (void)ctx;
    if (g_host.MockProbeStatus < 0) return g_host.MockProbeStatus;
    memset(out, 0, sizeof(*out));
    out->BridgeType = g_host.MockBridgeType;
    out->DpPolarity = 0xFFu;
    out->DpChSwap = 0xFFu;
    out->DigInstance = 0u;
    out->MaxFrlRate = (g_host.MockBridgeType == BC250_PS5_BRIDGE_TYPE_FLAVA3) ? 4u : 0u;
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_plat_reg_write(void* ctx, unsigned short reg, const unsigned char* data, unsigned long len)
{
    (void)ctx; (void)len;
    g_host.MockRegWrites++;
    if (reg == 0x705Fu && data) {
        g_host.MockLastBlankVal = data[0];
        if (data[0] == 0x80u) g_host.MockBlankCalls++;
    }
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_plat_reg_mask(void* ctx, unsigned short reg, unsigned char val, unsigned char mask)
{
    (void)ctx; (void)reg; (void)val; (void)mask;
    g_host.MockRegWrites++;
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_plat_reg_wait(void* ctx, unsigned short reg, unsigned char mask, int expectSet, unsigned long ms)
{
    (void)ctx; (void)reg; (void)mask; (void)expectSet; (void)ms;
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_plat_ctrl_cmd(void* ctx, unsigned char op, unsigned char val)
{
    (void)ctx; (void)op; (void)val;
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_plat_query_hpd(void* ctx, int* outConnected)
{
    (void)ctx;
    *outConnected = g_host.MockHpdConnected;
    return BC250_DISP_STATUS_SUCCESS;
}

static void reset_host(void)
{
    memset(&g_host, 0, sizeof(g_host));
    g_host.CurrentIrql = PASSIVE_LEVEL;
    g_host.MmioBase = (uintptr_t)0x10000000u;
    g_host.SettingEnablePs5Bridge = 1ul;
    g_host.SettingEnablePs5Frl = 0ul;
    g_host.SettingEnablePs5VerdeModeset = 0ul;
    g_host.SettingEnablePs5ExtendedModes = 1ul;
    g_host.RegDp0 = 1ul;
    g_host.RegDp1 = 0ul;
    g_host.MockProbeStatus = BC250_DISP_STATUS_SUCCESS;
    g_host.MockBridgeType = BC250_PS5_BRIDGE_TYPE_FLAVA3;
    g_host.MockHpdConnected = 1;
}

static void test_dcn_read_cb_allowlist(void)
{
    BC250_DEVICE dev;
    BC250_PS5_PLATFORM_CONTEXT ctx;
    unsigned long val = 0xDEADBEEFul;

    reset_host();
    memset(&dev, 0, sizeof(dev));
    memset(&ctx, 0, sizeof(ctx));
    dev.Mmio = (volatile ULONG*)g_host.MmioBase;
    ctx.Device = &dev;
    g_host.RegDp0 = 0x11ul;
    g_host.RegDp1 = 0x22ul;
    g_host.RegDig0 = 0x33ul;
    g_host.RegDig1 = 0x44ul;

    /* All 4 DIG/DP probe offsets must be in g_MmioDisplayAllow and read cleanly. */
    CHECK(Bc250DispReadAllowed(BC250_REG_DMU_DP0_DP_VID_STREAM_CNTL) == 1);
    CHECK(Bc250DispReadAllowed(BC250_REG_DMU_DP1_DP_VID_STREAM_CNTL) == 1);
    CHECK(Bc250DispReadAllowed(BC250_REG_DMU_DIG0_DIG_BE_CNTL) == 1);
    CHECK(Bc250DispReadAllowed(BC250_REG_DMU_DIG1_DIG_BE_CNTL) == 1);
    CHECK(Ps5DcnReadCb(&ctx, BC250_REG_DMU_DP0_DP_VID_STREAM_CNTL, &val) == BC250_DISP_STATUS_SUCCESS && val == 0x11ul);
    CHECK(Ps5DcnReadCb(&ctx, BC250_REG_DMU_DP1_DP_VID_STREAM_CNTL, &val) == BC250_DISP_STATUS_SUCCESS && val == 0x22ul);
    CHECK(Ps5DcnReadCb(&ctx, BC250_REG_DMU_DIG0_DIG_BE_CNTL, &val) == BC250_DISP_STATUS_SUCCESS && val == 0x33ul);
    CHECK(Ps5DcnReadCb(&ctx, BC250_REG_DMU_DIG1_DIG_BE_CNTL, &val) == BC250_DISP_STATUS_SUCCESS && val == 0x44ul);
    CHECK(g_host.DcnReads == 4ul);

    /* Unallowed / unaligned offsets must fail with STATUS_ACCESS_DENIED without touching BAR5. */
    CHECK(Bc250DispReadAllowed(0x00000ul) == 0);
    CHECK(Bc250DispReadAllowed(0x12340ul) == 0);
    CHECK(Bc250DispReadAllowed(0x28000ul) == 0);
    CHECK(Ps5DcnReadCb(&ctx, 0x00000ul, &val) == STATUS_ACCESS_DENIED && val == 0ul);
    CHECK(Ps5DcnReadCb(&ctx, 0x12340ul, &val) == STATUS_ACCESS_DENIED && val == 0ul);
    CHECK(Ps5DcnReadCb(&ctx, 0x28000ul, &val) == STATUS_ACCESS_DENIED && val == 0ul);
    CHECK(Ps5DcnReadCb(&ctx, BC250_REG_DMU_DP0_DP_VID_STREAM_CNTL + 1ul, &val) == STATUS_ACCESS_DENIED);
    CHECK(g_host.DcnReads == 4ul);
}

static void test_dig_instance_detection(void)
{
    CHECK(Bc250Ps5DetectDigInstance(1ul, 0ul, 0ul, 0ul) == 0);
    CHECK(Bc250Ps5DetectDigInstance(0ul, 1ul, 0ul, 0ul) == 1);
    /* Fallback to DIG_BE_CNTL when both DP_VID_STREAM_ENABLE == 0 */
    CHECK(Bc250Ps5DetectDigInstance(0ul, 0ul, 0x00000100ul, 0ul) == 0);
    CHECK(Bc250Ps5DetectDigInstance(0ul, 0ul, 0ul, 0x00000200ul) == 1);
    /* Ambiguous: both active or neither active -> -1 */
    CHECK(Bc250Ps5DetectDigInstance(1ul, 1ul, 0ul, 0ul) == -1);
    CHECK(Bc250Ps5DetectDigInstance(0ul, 0ul, 0x00000100ul, 0x00000100ul) == -1);
    CHECK(Bc250Ps5DetectDigInstance(0ul, 0ul, 0ul, 0ul) == -1);
}

static void test_platform_bind_isolation(void)
{
    static const unsigned short oberonIds[5] = { 0x13FCu, 0x13DBu, 0x13F9u, 0x13FAu, 0x13FBu };
    static const unsigned short violaIds[2]  = { 0x13DAu, 0x13DCu };
    BC250_DEVICE dev;
    unsigned i;

    /* BC-250 (1002:13FE): must NOT bind */
    memset(&dev, 0, sizeof(dev));
    dev.Profile = Bc250DeviceProfileFor(0x1002u, 0x13FEu);
    CHECK(Ps5PlatformBind(&dev) == FALSE);
    CHECK(dev.DisplayBridgeOps == NULL);
    CHECK(dev.DisplayBridgeContext == NULL);

    /* Viola (1002:13DA, 13DC): must NOT bind */
    for (i = 0; i < 2; i++) {
        memset(&dev, 0, sizeof(dev));
        dev.Profile = Bc250DeviceProfileFor(0x1002u, violaIds[i]);
        CHECK(Ps5PlatformBind(&dev) == FALSE);
        CHECK(dev.DisplayBridgeOps == NULL);
        CHECK(dev.DisplayBridgeContext == NULL);
    }

    /* All 5 Oberon PCI IDs: MUST bind */
    for (i = 0; i < 5; i++) {
        memset(&dev, 0, sizeof(dev));
        dev.Profile = Bc250DeviceProfileFor(0x1002u, oberonIds[i]);
        CHECK(Ps5PlatformBind(&dev) == TRUE);
        CHECK(dev.DisplayBridgeOps != NULL);
        if (dev.DisplayBridgeOps) {
            CHECK(dev.DisplayBridgeOps->Start != NULL);
            CHECK(dev.DisplayBridgeOps->Stop != NULL);
            CHECK(dev.DisplayBridgeOps->Suspend != NULL);
            CHECK(dev.DisplayBridgeOps->Resume != NULL);
            CHECK(dev.DisplayBridgeOps->IsConnected != NULL);
            CHECK(dev.DisplayBridgeOps->GetEdid != NULL);
            CHECK(dev.DisplayBridgeOps->CommitMode != NULL);
            CHECK(dev.DisplayBridgeOps->DpAudioN != NULL);
            CHECK(dev.DisplayBridgeOps->BlankOutput != NULL);
            CHECK(dev.DisplayBridgeOps->ConfigureAudio != NULL);
        }
    }

    /* NULL profile / unknown device: must NOT bind */
    memset(&dev, 0, sizeof(dev));
    CHECK(Ps5PlatformBind(&dev) == FALSE);
    CHECK(dev.DisplayBridgeOps == NULL);
    CHECK(Ps5PlatformBind(NULL) == FALSE);
}

static void test_lifecycle_start_suspend_resume_stop_and_probe_unwind(void)
{
    BC250_DEVICE dev;
    PVOID ctx = NULL;
    BC250_PS5_PLATFORM_CONTEXT* pctx = NULL;
    UCHAR edidOut[BC250_EDID_MAX_BYTES];
    ULONG edidWritten = 0;
    D3DKMDT_VIDEO_SIGNAL_INFO sig;
    BC250_BRIDGE_AUDIO_CONFIG acfg;
    NTSTATUS st;

    /* 1. Probe NACK unwind: returns error, 0 pool leaks, DisplayBridgeContext == NULL, 0 DCN writes */
    reset_host();
    g_host.HasMockIo = 1;
    g_host.MockIo.QueryCaps = mock_plat_query_caps;
    g_host.MockProbeStatus = BC250_DISP_STATUS_DEVICE;
    memset(&dev, 0, sizeof(dev));
    dev.Profile = Bc250DeviceProfileFor(0x1002u, 0x13FCu);
    dev.Mmio = (volatile ULONG*)g_host.MmioBase;
    dev.DisplayStart = BC250_DISPLAY_START_INHERITED;
    CHECK(Ps5PlatformBind(&dev) == TRUE);
    if (!dev.DisplayBridgeOps) return;

    st = dev.DisplayBridgeOps->Start(&dev, &ctx);
    CHECK(!NT_SUCCESS(st));
    CHECK(ctx == NULL);
    CHECK(dev.DisplayBridgeContext == NULL);
    CHECK(g_host.ActiveAllocs == 0ul);
    CHECK(g_host.DcnWrites == 0ul);

    /* 2. Successful Start -> GetEdid -> CommitMode -> ConfigureAudio -> Suspend -> Resume -> Stop */
    reset_host();
    g_host.HasMockIo = 1;
    g_host.MockIo.QueryCaps = mock_plat_query_caps;
    g_host.MockIo.RegWrite = mock_plat_reg_write;
    g_host.MockIo.RegMask = mock_plat_reg_mask;
    g_host.MockIo.RegWait = mock_plat_reg_wait;
    g_host.MockIo.CtrlCmd = mock_plat_ctrl_cmd;
    g_host.MockIo.QueryHpd = mock_plat_query_hpd;
    g_host.MockBridgeType = BC250_PS5_BRIDGE_TYPE_FLAVA3;
    g_host.MockHpdConnected = 1;
    build_valid_edid(g_host.UefiEdid);
    g_host.UefiEdidLen = 128ul;

    memset(&dev, 0, sizeof(dev));
    dev.Profile = Bc250DeviceProfileFor(0x1002u, 0x13FCu);
    dev.Mmio = (volatile ULONG*)g_host.MmioBase;
    dev.DisplayStart = BC250_DISPLAY_START_INHERITED;
    CHECK(Ps5PlatformBind(&dev) == TRUE);
    if (!dev.DisplayBridgeOps) return;

    st = dev.DisplayBridgeOps->Start(&dev, &ctx);
    CHECK(st == STATUS_SUCCESS);
    CHECK(ctx != NULL);
    pctx = (BC250_PS5_PLATFORM_CONTEXT*)ctx;
    dev.DisplayBridgeContext = ctx;
    CHECK(g_host.ActiveAllocs == 1ul);
    CHECK(dev.DpAudio.AudN == BC250_DPAUDIO_AUD_N_FLAVA3);
    CHECK(dev.DisplayBridgeOps->DpAudioN(&dev, ctx) == BC250_DPAUDIO_AUD_N_FLAVA3);
    CHECK(dev.DisplayBridgeOps->IsConnected(&dev, ctx) == TRUE);

    /* GetEdid returns validated UEFI boot EDID */
    st = dev.DisplayBridgeOps->GetEdid(&dev, ctx, edidOut, sizeof(edidOut), &edidWritten);
    CHECK(st == STATUS_SUCCESS && edidWritten == 128ul);

    /* Overflowing PixelRate must be rejected cleanly before narrowing to ULONG */
    memset(&sig, 0, sizeof(sig));
    sig.PixelRate = (ULONGLONG)BC250_PS5_MAX_PIXEL_KHZ * 1000ULL + 501ULL;
    sig.ActiveSize.cx = 1920; sig.ActiveSize.cy = 1080;
    sig.TotalSize.cx = 2200;  sig.TotalSize.cy = 1125;
    CHECK(dev.DisplayBridgeOps->CommitMode(&dev, ctx, &sig) == STATUS_INVALID_PARAMETER);

    /* CommitMode 1080p60 */
    memset(&sig, 0, sizeof(sig));
    sig.PixelRate = 148500000ULL;
    sig.ActiveSize.cx = 1920; sig.ActiveSize.cy = 1080;
    sig.TotalSize.cx = 2200;  sig.TotalSize.cy = 1125;
    st = dev.DisplayBridgeOps->CommitMode(&dev, ctx, &sig);
    CHECK(st == STATUS_SUCCESS);
    CHECK(g_host.MockLastBlankVal == 0x00u);

    /* ConfigureAudio unmute then mute */
    memset(&acfg, 0, sizeof(acfg));
    acfg.Channels = 2; acfg.SampleRateHz = 48000; acfg.BitsPerSample = 16; acfg.PixelClockKhz = 148500;
    CHECK(dev.DisplayBridgeOps->ConfigureAudio(&dev, ctx, &acfg) == STATUS_SUCCESS);

    /* Seed monotonic Generation & telemetry counters before Suspend -> Resume */
    pctx->Core.Generation = 5ul;
    pctx->Core.BusErrors = 2ul;
    pctx->Core.Rollbacks = 1ul;
    pctx->Core.EdidRetries = 3ul;

    /* Suspend blanks bridge cleanly; same-sink Resume restores active unblanked bridge,
     * preserves monotonic Generation and counters, and keeps IRQL == PASSIVE_LEVEL for UEFI reads. */
    CHECK(dev.DisplayBridgeOps->Suspend(&dev, ctx) == STATUS_SUCCESS);
    CHECK(g_host.MockLastBlankVal == 0x80u);
    CHECK(dev.DisplayBridgeOps->Resume(&dev, ctx) == STATUS_SUCCESS);
    CHECK(dev.DisplayBridgeOps->IsConnected(&dev, ctx) == TRUE);
    CHECK(pctx->Core.State == BC250_PS5_BRIDGE_ACTIVE);
    CHECK(g_host.MockLastBlankVal == 0x00u);
    CHECK(pctx->Core.Generation == 5ul);
    CHECK(pctx->Core.BusErrors == 2ul);
    CHECK(pctx->Core.Rollbacks == 1ul);
    CHECK(pctx->Core.EdidRetries == 3ul);
    CHECK(g_host.UefiIrqlViolations == 0ul);

    /* Same-sink Resume when QueryHpd == NULL preserves prior Connected == 1 and stays unblanked */
    pctx->Core.Io.QueryHpd = NULL;
    CHECK(dev.DisplayBridgeOps->Suspend(&dev, ctx) == STATUS_SUCCESS);
    CHECK(dev.DisplayBridgeOps->Resume(&dev, ctx) == STATUS_SUCCESS);
    CHECK(dev.DisplayBridgeOps->IsConnected(&dev, ctx) == TRUE);
    CHECK(pctx->Core.State == BC250_PS5_BRIDGE_ACTIVE);
    CHECK(g_host.MockLastBlankVal == 0x00u);
    CHECK(pctx->Core.Generation == 5ul);
    CHECK(pctx->Core.BusErrors == 2ul);
    pctx->Core.Io.QueryHpd = mock_plat_query_hpd;

    /* Suspend -> Resume with disconnected sink -> IsConnected becomes FALSE, Generation increments */
    g_host.MockHpdConnected = 0;
    CHECK(dev.DisplayBridgeOps->Suspend(&dev, ctx) == STATUS_SUCCESS);
    CHECK(dev.DisplayBridgeOps->Resume(&dev, ctx) == STATUS_SUCCESS);
    CHECK(dev.DisplayBridgeOps->IsConnected(&dev, ctx) == FALSE);
    CHECK(pctx->Core.Generation == 6ul);
    CHECK(g_host.MockLastBlankVal == 0x80u);

    /* Stop frees context cleanly; idempotent second Stop is safe no-op */
    dev.DisplayBridgeOps->Stop(&dev, dev.DisplayBridgeContext);
    CHECK(dev.DisplayBridgeContext == NULL);
    CHECK(g_host.ActiveAllocs == 0ul);
    dev.DisplayBridgeOps->Stop(&dev, dev.DisplayBridgeContext);
    CHECK(g_host.ActiveAllocs == 0ul);
    CHECK(g_host.DcnWrites == 0ul);
    CHECK(g_host.MutexAcquires == g_host.MutexReleases);
    CHECK(g_host.UefiIrqlViolations == 0ul);

    /* 3. UEFI-only mode (!BusPresent): BlankOutput and ConfigureAudio short-circuit without BusErrors */
    reset_host();
    g_host.UefiBridgeType = (int)BC250_PS5_BRIDGE_TYPE_FLAVA3;
    build_valid_edid(g_host.UefiEdid);
    g_host.UefiEdidLen = 128ul;
    memset(&dev, 0, sizeof(dev));
    dev.Profile = Bc250DeviceProfileFor(0x1002u, 0x13FCu);
    dev.Mmio = (volatile ULONG*)g_host.MmioBase;
    dev.DisplayStart = BC250_DISPLAY_START_INHERITED;
    CHECK(Ps5PlatformBind(&dev) == TRUE);
    ctx = NULL;
    CHECK(dev.DisplayBridgeOps->Start(&dev, &ctx) == STATUS_SUCCESS && ctx != NULL);
    pctx = (BC250_PS5_PLATFORM_CONTEXT*)ctx;
    dev.DisplayBridgeContext = ctx;
    CHECK(pctx->BusPresent == FALSE);
    CHECK(dev.DisplayBridgeOps->BlankOutput(&dev, ctx, TRUE) == STATUS_NOT_SUPPORTED);
    memset(&acfg, 0, sizeof(acfg));
    acfg.Muted = TRUE;
    CHECK(dev.DisplayBridgeOps->ConfigureAudio(&dev, ctx, &acfg) == STATUS_NOT_SUPPORTED);
    acfg.Muted = FALSE;
    acfg.Channels = 2; acfg.SampleRateHz = 48000; acfg.BitsPerSample = 16; acfg.PixelClockKhz = 148500;
    CHECK(dev.DisplayBridgeOps->ConfigureAudio(&dev, ctx, &acfg) == STATUS_NOT_SUPPORTED);
    CHECK(pctx->Core.BusErrors == 0ul);
    dev.DisplayBridgeOps->Stop(&dev, dev.DisplayBridgeContext);
    CHECK(g_host.ActiveAllocs == 0ul);
    CHECK(g_host.MutexAcquires == g_host.MutexReleases);
    CHECK(g_host.UefiIrqlViolations == 0ul);
}

int main(void)
{
    test_dig_instance_detection();
    test_dcn_read_cb_allowlist();
    test_platform_bind_isolation();
    test_lifecycle_start_suspend_resume_stop_and_probe_unwind();
    printf("ps5_platform_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
