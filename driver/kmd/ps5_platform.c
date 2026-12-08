/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Per-device PlayStation 5 (AMD Oberon) external display bridge platform adapter.
 * Allocates all mutable state from non-paged NX pool (ExAllocatePool2), reads settings
 * strictly through GuardReadSetting() (no raw registry key opens), and contains zero
 * file-scope mutable variables. */
#ifndef BC250_HOST_TEST
#include "bc250kmd.h"
#include "regs.generated.h"
#endif
#include "ps5_platform.h"

typedef struct _BC250_PS5_PLATFORM_CONTEXT {
    struct _BC250_DEVICE* Device;
    KMUTEX                Lock;            /* PASSIVE_LEVEL serialization (keeps IRQL == 0) */
    KSPIN_LOCK            StatusLock;      /* Protects Connected / AudN snapshots */
    BC250_DISP_IO         DcnIo;           /* Read-only allow-listed BAR5 accessor */
    BC250_PS5_BRIDGE_CORE Core;            /* Pure-logic bridge core (EDID, mode, audio) */
    UCHAR                 UefiEdidBuf[BC250_EDID_MAX_BYTES];
    UCHAR                 ResumeEdidBuf[BC250_EDID_MAX_BYTES];
    ULONG                 ResumeEdidLen;
    volatile LONG         ConnectedAtomic; /* Lock-free snapshot for IsConnected */
    volatile LONG         AudNAtomic;      /* Lock-free snapshot for DpAudioN */
    unsigned char         DigInstance;     /* 0 (DIG0/Fat) or 1 (DIG1/Slim) */
    BOOLEAN               BusPresent;      /* TRUE if live bridge register bus attached */
    BOOLEAN               Started;
} BC250_PS5_PLATFORM_CONTEXT;

/* Read-only UEFI namespace GUID for firmware-provided PS5 bridge metadata. */
static const GUID g_Ps5UefiVendorGuid = {
    0x6F7E8D9Cul, 0x4A5Bu, 0x4C3Du,
    { 0x8Eu, 0x1Fu, 0x2Au, 0x3Bu, 0x4Cu, 0x5Du, 0x6Eu, 0x7Fu }
};

int Bc250Ps5DetectDigInstance(unsigned long Dp0VidStreamCntl, unsigned long Dp1VidStreamCntl,
                              unsigned long Dig0BeCntl, unsigned long Dig1BeCntl)
{
    int dp0 = (Dp0VidStreamCntl & 1ul) != 0ul;
    int dp1 = (Dp1VidStreamCntl & 1ul) != 0ul;
    int be0, be1;

    if (dp0 && !dp1) return 0;
    if (dp1 && !dp0) return 1;
    if (dp0 && dp1)  return -1;

    /* Fallback when both DP video streams are inactive: check DIG_BE_CNTL routing/mode bits. */
    be0 = (Dig0BeCntl & 0x00077F01ul) != 0ul;
    be1 = (Dig1BeCntl & 0x00077F01ul) != 0ul;
    if (be0 && !be1) return 0;
    if (be1 && !be0) return 1;
    return -1;
}

static void Ps5PlatformLock(BC250_PS5_PLATFORM_CONTEXT* Ctx)
{
    (void)KeWaitForSingleObject(&Ctx->Lock, Executive, KernelMode, FALSE, NULL);
}

static void Ps5PlatformUnlock(BC250_PS5_PLATFORM_CONTEXT* Ctx)
{
    (void)KeReleaseMutex(&Ctx->Lock, FALSE);
}

static long Ps5DcnReadCb(void* Context, unsigned long Offset, unsigned long* Value)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    if (Value) *Value = 0ul;
    if (!ctx || !ctx->Device || !Value) return BC250_DISP_STATUS_INVALID;
    if (!ctx->Device->Mmio) return STATUS_DEVICE_NOT_READY;
    if ((Offset & 3ul) != 0ul || !Bc250DispReadAllowed(Offset)) return STATUS_ACCESS_DENIED;
    *Value = (unsigned long)READ_REGISTER_ULONG(ctx->Device->Mmio + Offset / sizeof(ULONG));
    return BC250_DISP_STATUS_SUCCESS;
}

static long Ps5PlatformDelayMs(void* Context, unsigned long Milliseconds)
{
    LARGE_INTEGER interval;
    UNREFERENCED_PARAMETER(Context);
    if (Milliseconds == 0ul) return BC250_DISP_STATUS_SUCCESS;
    interval.QuadPart = -10000LL * (LONGLONG)Milliseconds;
    (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
    return BC250_DISP_STATUS_SUCCESS;
}

static long Ps5PlatformQueryCapsUefi(void* Context, BC250_PS5_BRIDGE_HW_INFO* OutInfo)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    UNICODE_STRING name;
    GUID guid = g_Ps5UefiVendorGuid;
    ULONG rawType = 0;
    ULONG len = sizeof(rawType);
    NTSTATUS st;

    if (!ctx || !OutInfo) return BC250_DISP_STATUS_INVALID;
    RtlInitUnicodeString(&name, L"Ps5BridgeType");
    st = ExGetFirmwareEnvironmentVariable(&name, &guid, &rawType, &len, NULL);
    if (!NT_SUCCESS(st) || len < sizeof(ULONG)) {
        return BC250_DISP_STATUS_DEVICE;
    }
    if (rawType != (ULONG)BC250_PS5_BRIDGE_TYPE_FLAVA3 &&
        rawType != (ULONG)BC250_PS5_BRIDGE_TYPE_VERDE) {
        return BC250_DISP_STATUS_MISMATCH;
    }

    RtlZeroMemory(OutInfo, sizeof(*OutInfo));
    OutInfo->BridgeType = (BC250_PS5_BRIDGE_TYPE)rawType;
    OutInfo->DpPolarity = 0xFFu;
    OutInfo->DpChSwap = 0xFFu;
    OutInfo->DigInstance = ctx->DigInstance;
    OutInfo->MaxFrlRate = (OutInfo->BridgeType == BC250_PS5_BRIDGE_TYPE_FLAVA3) ? 4u : 0u;
    return BC250_DISP_STATUS_SUCCESS;
}

static void Ps5TryIngestUefiEdid(BC250_PS5_PLATFORM_CONTEXT* Ctx)
{
    UNICODE_STRING name;
    GUID guid = g_Ps5UefiVendorGuid;
    ULONG len = sizeof(Ctx->UefiEdidBuf);
    NTSTATUS st;

    RtlInitUnicodeString(&name, L"Ps5Edid");
    st = ExGetFirmwareEnvironmentVariable(&name, &guid, Ctx->UefiEdidBuf, &len, NULL);
    if (NT_SUCCESS(st) && len >= BC250_EDID_BLOCK) {
        (void)Bc250Ps5BridgeIngestEdid(&Ctx->Core, Ctx->UefiEdidBuf, (unsigned long)len);
    }
}

static void Ps5PublishStatus(BC250_PS5_PLATFORM_CONTEXT* Ctx)
{
    KIRQL oldIrql;
    LONG conn = Ctx->Core.Connected ? 1 : 0;
    LONG audN = (LONG)Bc250Ps5BridgeDpAudioN(&Ctx->Core);

    KeAcquireSpinLock(&Ctx->StatusLock, &oldIrql);
    (void)InterlockedExchange(&Ctx->ConnectedAtomic, conn);
    (void)InterlockedExchange(&Ctx->AudNAtomic, audN);
    KeReleaseSpinLock(&Ctx->StatusLock, oldIrql);
}

static NTSTATUS Ps5BridgeStart(struct _BC250_DEVICE* Device, _Outptr_ PVOID* OutContext)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx;
    BC250_PS5_BRIDGE_POLICY policy;
    BC250_PS5_BRIDGE_IO io;
    unsigned long dp0 = 0, dp1 = 0, dig0 = 0, dig1 = 0;
    int dig;
    long st;

    if (!OutContext) return STATUS_INVALID_PARAMETER;
    *OutContext = NULL;
    if (!Device || !Device->Profile) return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (Device->Profile->PlatformKind != BC250_PLATFORM_PS5_OBERON ||
        Device->Profile->DisplayRoute != BC250_DISPLAY_EXTERNAL_BRIDGE) {
        return STATUS_NOT_SUPPORTED;
    }
    if (Device->Mmio == NULL) return STATUS_DEVICE_NOT_READY;

    /* Policy switches strictly via GuardReadSetting() (no raw registry key opens). */
    if (GuardReadSetting(L"EnablePs5Bridge", 1ul) == 0ul) {
        return STATUS_NOT_SUPPORTED;
    }
    RtlZeroMemory(&policy, sizeof(policy));
    policy.AllowFrl = GuardReadSetting(L"EnablePs5Frl", 0ul) != 0ul ? 1 : 0;
    policy.AllowVerdeModeset = GuardReadSetting(L"EnablePs5VerdeModeset", 0ul) != 0ul ? 1 : 0;
    policy.AllowExtendedModes = GuardReadSetting(L"EnablePs5ExtendedModes", 1ul) != 0ul ? 1 : 0;
    policy.HpdDebounceSamples = 2;
    policy.HpdDebounceMs = 10ul;

    ctx = (BC250_PS5_PLATFORM_CONTEXT*)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*ctx), BC250_PS5_BRIDGE_TAG);
    if (!ctx) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = Device;
    KeInitializeMutex(&ctx->Lock, 0);
    KeInitializeSpinLock(&ctx->StatusLock);

    /* Read-only allow-listed DCN BAR5 accessor (zero direct-DCN writes from bridge adapter). */
    ctx->DcnIo.Context = ctx;
    ctx->DcnIo.Read = Ps5DcnReadCb;
    ctx->DcnIo.Write = NULL;
    ctx->DcnIo.Stall = NULL;

    /* Step 1: Read-only active DIG detection (DIG0 Fat vs DIG1 Slim). */
    if (Ps5DcnReadCb(ctx, BC250_REG_DMU_DP0_DP_VID_STREAM_CNTL, &dp0) != BC250_DISP_STATUS_SUCCESS ||
        Ps5DcnReadCb(ctx, BC250_REG_DMU_DP1_DP_VID_STREAM_CNTL, &dp1) != BC250_DISP_STATUS_SUCCESS ||
        Ps5DcnReadCb(ctx, BC250_REG_DMU_DIG0_DIG_BE_CNTL, &dig0) != BC250_DISP_STATUS_SUCCESS ||
        Ps5DcnReadCb(ctx, BC250_REG_DMU_DIG1_DIG_BE_CNTL, &dig1) != BC250_DISP_STATUS_SUCCESS) {
        GuardLog("ps5-bridge: DIG probe read refused; keeping inherited");
        ExFreePoolWithTag(ctx, BC250_PS5_BRIDGE_TAG);
        return STATUS_ACCESS_DENIED;
    }
    dig = Bc250Ps5DetectDigInstance(dp0, dp1, dig0, dig1);
    if (dig < 0) {
        if (Device->DisplayStart == BC250_DISPLAY_START_NO_POST) {
            dig = 0;
        } else {
            GuardLog("ps5-bridge: ambiguous DIG dp=%lX/%lX dig=%lX/%lX; keeping inherited",
                     (ULONG)dp0, (ULONG)dp1, (ULONG)dig0, (ULONG)dig1);
            ExFreePoolWithTag(ctx, BC250_PS5_BRIDGE_TAG);
            return STATUS_NOT_SUPPORTED;
        }
    }
    ctx->DigInstance = (unsigned char)dig;

    /* Step 2: Non-destructive probe via injected bridge I/O or UEFI firmware metadata. */
    RtlZeroMemory(&io, sizeof(io));
    io.Context = ctx;
    io.QueryCaps = Ps5PlatformQueryCapsUefi;
    io.DelayMs = Ps5PlatformDelayMs;
    io.DcnIo = &ctx->DcnIo;
    io.BudgetMs = BC250_PS5_DEFAULT_BUDGET_MS;
#ifdef BC250_HOST_TEST
    if (Ps5HostOverrideIo(&io)) {
        if (!io.Context) io.Context = ctx;
        if (!io.DelayMs) io.DelayMs = Ps5PlatformDelayMs;
        if (!io.DcnIo) io.DcnIo = &ctx->DcnIo;
        if (!io.BudgetMs) io.BudgetMs = BC250_PS5_DEFAULT_BUDGET_MS;
    }
#endif
    ctx->BusPresent = (io.RegWrite != NULL) ? TRUE : FALSE;

    st = Bc250Ps5BridgeInit(&ctx->Core, &io, &policy);
    if (st < 0) {
        GuardLog("ps5-bridge: probe refused status %08lX; keeping inherited display", (ULONG)st);
        ExFreePoolWithTag(ctx, BC250_PS5_BRIDGE_TAG);
        return STATUS_NOT_SUPPORTED;
    }

    /* Step 3: Initial EDID, HPD, and DP_SEC_AUD_N publication. */
    if (ctx->Core.Io.I2cTransfer != NULL) {
        (void)Bc250Ps5BridgeReadEdid(&ctx->Core, NULL, 0ul, NULL);
    }
    if (!ctx->Core.EdidValid) {
        Ps5TryIngestUefiEdid(ctx);
    }
    if (ctx->Core.Io.QueryHpd != NULL) {
        int conn = 0;
        BC250_PS5_HPD_EVENT ev = BC250_PS5_HPD_UNCHANGED;
        (void)Bc250Ps5BridgeQueryHpd(&ctx->Core, &conn, &ev);
    } else {
        ctx->Core.Connected = (Device->DisplayStart == BC250_DISPLAY_START_INHERITED) ? 1 : 0;
    }

    Ps5PublishStatus(ctx);
    Device->DpAudio.AudN = (ULONG)InterlockedCompareExchange(&ctx->AudNAtomic, 0, 0);
    ctx->Started = TRUE;

    GuardLog("ps5-bridge: start dig %u type %u audN %05lX edid %lu bus %u",
             (ULONG)ctx->DigInstance, (ULONG)ctx->Core.Hw.BridgeType,
             Device->DpAudio.AudN, ctx->Core.EdidLength, (ULONG)ctx->BusPresent);
    *OutContext = ctx;
    return STATUS_SUCCESS;
}

static void Ps5BridgeStop(struct _BC250_DEVICE* Device, _In_opt_ PVOID Context)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    if (!ctx) return;

    Ps5PlatformLock(ctx);
    GuardLog("ps5-bridge: stop st %u bus %u err %lu rb %lu rty %lu prev %d acr %lu",
             (ULONG)ctx->Started, (ULONG)ctx->BusPresent, ctx->Core.BusErrors,
             ctx->Core.Rollbacks, ctx->Core.EdidRetries, ctx->Core.HasPreviousMode,
             ctx->Core.LastAudio.AcrN);
    Bc250Ps5BridgeCleanup(&ctx->Core);
    ctx->Started = FALSE;
    Ps5PlatformUnlock(ctx);

    if (Device && Device->DisplayBridgeContext == Context) {
        Device->DisplayBridgeContext = NULL;
    }
    ExFreePoolWithTag(ctx, BC250_PS5_BRIDGE_TAG);
}

static NTSTATUS Ps5BridgeSuspend(struct _BC250_DEVICE* Device, _In_ PVOID Context)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    UNREFERENCED_PARAMETER(Device);
    if (!ctx) return STATUS_INVALID_PARAMETER;

    Ps5PlatformLock(ctx);
    if (ctx->Core.State == BC250_PS5_BRIDGE_ACTIVE) {
        if (ctx->Core.AudioConfigured && !ctx->Core.AudioMuted) {
            BC250_PS5_AUDIO_CONFIG muteCfg;
            RtlZeroMemory(&muteCfg, sizeof(muteCfg));
            muteCfg.Muted = 1;
            (void)Bc250Ps5BridgeConfigureAudio(&ctx->Core, &muteCfg);
        }
        if (ctx->Core.ReprogrammedByDriver) {
            (void)Bc250Ps5BridgeBlankOutput(&ctx->Core, 1);
        }
    }
    ctx->Core.State = BC250_PS5_BRIDGE_SUSPENDED;
    Ps5PlatformUnlock(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS Ps5BridgeResume(struct _BC250_DEVICE* Device, _In_ PVOID Context)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    BC250_PS5_MODE_PLAN savedMode;
    int hadActive;
    int sameSink = 0;
    int probeOk = 1;
    UNREFERENCED_PARAMETER(Device);

    if (!ctx) return STATUS_INVALID_PARAMETER;

    Ps5PlatformLock(ctx);
    hadActive = ctx->Core.HasActiveMode;
    savedMode = ctx->Core.ActiveMode;

    if (ctx->Core.EdidValid && ctx->Core.EdidLength <= sizeof(ctx->ResumeEdidBuf)) {
        RtlCopyMemory(ctx->ResumeEdidBuf, ctx->Core.EdidRaw, ctx->Core.EdidLength);
        ctx->ResumeEdidLen = ctx->Core.EdidLength;
    } else {
        ctx->ResumeEdidLen = 0ul;
    }

    if (ctx->BusPresent) {
        if (Bc250Ps5BridgeReinit(&ctx->Core) < 0) {
            probeOk = 0;
        }
    } else {
        ctx->Core.State = BC250_PS5_BRIDGE_PROBED;
    }

    if (probeOk) {
        int conn = ctx->Core.Connected;
        if (ctx->Core.Io.QueryHpd != NULL) {
            BC250_PS5_HPD_EVENT ev = BC250_PS5_HPD_UNCHANGED;
            if (Bc250Ps5BridgeQueryHpd(&ctx->Core, &conn, &ev) < 0) {
                conn = 0;
            }
        }
        if (conn) {
            if (ctx->Core.Io.I2cTransfer != NULL) {
                (void)Bc250Ps5BridgeReadEdid(&ctx->Core, NULL, 0ul, NULL);
            } else {
                Ps5TryIngestUefiEdid(ctx);
            }
            if (ctx->ResumeEdidLen > 0ul && ctx->Core.EdidValid &&
                ctx->Core.EdidLength == ctx->ResumeEdidLen &&
                memcmp(ctx->Core.EdidRaw, ctx->ResumeEdidBuf, ctx->ResumeEdidLen) == 0) {
                sameSink = 1;
            } else if (ctx->ResumeEdidLen == 0ul && !ctx->Core.EdidValid) {
                sameSink = 1;
            }
            if (sameSink && hadActive && ctx->BusPresent) {
                /* PowerRestoreDisplay holds DCN blank via DcnSetVisibility(FALSE) until OS unblanks;
                 * leave the external bridge active so SetVidPnSourceVisibility(TRUE) lights the display. */
                if (Bc250Ps5BridgeApplyMode(&ctx->Core, &savedMode) != BC250_DISP_STATUS_SUCCESS) {
                    if (ctx->Core.Connected) {
                        ctx->Core.Connected = 0;
                        ctx->Core.Generation++;
                    }
                }
            } else if (!sameSink) {
                if (ctx->Core.Connected) {
                    ctx->Core.Connected = 0;
                    ctx->Core.Generation++;
                }
                ctx->Core.HasActiveMode = 0;
                ctx->Core.HasPreviousMode = 0;
                ctx->Core.RejectedCount = 0ul;
                ctx->Core.AudioConfigured = 0;
                if (ctx->BusPresent) (void)Bc250Ps5BridgeBlankOutput(&ctx->Core, 1);
            }
        } else {
            if (ctx->Core.Connected) {
                ctx->Core.Connected = 0;
                ctx->Core.Generation++;
            }
            if (ctx->BusPresent) (void)Bc250Ps5BridgeBlankOutput(&ctx->Core, 1);
        }
    }

    Ps5PublishStatus(ctx);
    Ps5PlatformUnlock(ctx);
    /* Always return STATUS_SUCCESS on resume so GPU engines still recover cleanly (BD-188). */
    return STATUS_SUCCESS;
}

static BOOLEAN Ps5BridgeIsConnected(struct _BC250_DEVICE* Device, _In_ PVOID Context)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    UNREFERENCED_PARAMETER(Device);
    if (!ctx) return FALSE;
    return InterlockedCompareExchange(&ctx->ConnectedAtomic, 0, 0) != 0 ? TRUE : FALSE;
}

static ULONG Ps5BridgeDpAudioN(struct _BC250_DEVICE* Device, _In_ PVOID Context)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    ULONG audN;
    UNREFERENCED_PARAMETER(Device);
    if (!ctx) return BC250_DPAUDIO_AUD_N_DEFAULT;
    audN = (ULONG)InterlockedCompareExchange(&ctx->AudNAtomic, 0, 0);
    return audN ? audN : BC250_DPAUDIO_AUD_N_DEFAULT;
}

static NTSTATUS Ps5BridgeGetEdid(struct _BC250_DEVICE* Device, _In_ PVOID Context,
                                 _Out_writes_bytes_(Capacity) UCHAR* Buffer, ULONG Capacity,
                                 _Out_ ULONG* BytesWritten)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    ULONG copyLen;
    UNREFERENCED_PARAMETER(Device);

    if (!BytesWritten) return STATUS_INVALID_PARAMETER;
    *BytesWritten = 0ul;
    if (!ctx || !Buffer || Capacity == 0ul) return STATUS_INVALID_PARAMETER;

    Ps5PlatformLock(ctx);
    if (!ctx->Core.EdidValid || ctx->Core.EdidLength == 0ul) {
        Ps5PlatformUnlock(ctx);
        return STATUS_DEVICE_NOT_READY;
    }
    copyLen = (Capacity < ctx->Core.EdidLength) ? Capacity : ctx->Core.EdidLength;
    RtlCopyMemory(Buffer, ctx->Core.EdidRaw, copyLen);
    *BytesWritten = copyLen;
    Ps5PlatformUnlock(ctx);
    return STATUS_SUCCESS;
}

static int Ps5TimingFromSignal(const BC250_PS5_BRIDGE_CORE* Core,
                               const D3DKMDT_VIDEO_SIGNAL_INFO* Signal,
                               BC250_TARGET_TIMING* OutTiming)
{
    ULONG pclkKhz, hActive, hTotal, vActive, vTotal, hBlank, vBlank, i;
    if (!Signal || !OutTiming) return 0;
    hActive = Signal->ActiveSize.cx;
    vActive = Signal->ActiveSize.cy;
    hTotal = Signal->TotalSize.cx;
    vTotal = Signal->TotalSize.cy;
    if (hActive == 0ul || vActive == 0ul || hTotal <= hActive || vTotal <= vActive) return 0;
    if (Signal->PixelRate == 0ULL ||
        Signal->PixelRate > (ULONGLONG)BC250_PS5_MAX_PIXEL_KHZ * 1000ULL + 500ULL) {
        return 0;
    }
    pclkKhz = (ULONG)((Signal->PixelRate + 500ULL) / 1000ULL);
    hBlank = hTotal - hActive;
    vBlank = vTotal - vActive;

    /* Prefer an exact EDID target entry so sync offsets/widths/polarity match the sink. */
    if (Core && Core->EdidValid) {
        for (i = 0ul; i < Core->EdidInfo.TargetCount && i < BC250_EDID_MAX_MODES; i++) {
            const BC250_TARGET_TIMING* t = &Core->EdidInfo.Targets[i];
            ULONG diff = (pclkKhz >= t->PixelClockKhz) ? (pclkKhz - t->PixelClockKhz)
                                                       : (t->PixelClockKhz - pclkKhz);
            if (t->HActive == hActive && t->VActive == vActive &&
                t->HBlank == hBlank && t->VBlank == vBlank && diff <= 10ul) {
                *OutTiming = *t;
                return 1;
            }
        }
    }

    /* Fallback progressive timing geometry when EDID had no matching target entry. */
    RtlZeroMemory(OutTiming, sizeof(*OutTiming));
    OutTiming->PixelClockKhz = pclkKhz;
    OutTiming->HActive = hActive;
    OutTiming->HBlank = hBlank;
    OutTiming->HSyncWidth = (hBlank >= 44ul) ? 44ul : (hBlank / 4ul ? hBlank / 4ul : 1ul);
    OutTiming->HSyncOffset = (hBlank > OutTiming->HSyncWidth + 2ul)
                                 ? ((hBlank - OutTiming->HSyncWidth) / 2ul)
                                 : 1ul;
    OutTiming->VActive = vActive;
    OutTiming->VBlank = vBlank;
    OutTiming->VSyncWidth = (vBlank >= 5ul) ? 5ul : 1ul;
    OutTiming->VSyncOffset = (vBlank > OutTiming->VSyncWidth + 1ul) ? 3ul : 1ul;
    OutTiming->Flags = 0x1Au; /* progressive digital separate PHSYNC | NVSYNC */
    return 1;
}

static NTSTATUS Ps5BridgeCommitMode(struct _BC250_DEVICE* Device, _In_ PVOID Context,
                                    _In_ const D3DKMDT_VIDEO_SIGNAL_INFO* Signal)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    BC250_TARGET_TIMING timing;
    BC250_PS5_MODE_PLAN plan;
    long st;
    UNREFERENCED_PARAMETER(Device);

    if (!ctx || !Signal) return STATUS_INVALID_PARAMETER;

    Ps5PlatformLock(ctx);
    if (!Ps5TimingFromSignal(&ctx->Core, Signal, &timing)) {
        Ps5PlatformUnlock(ctx);
        return STATUS_INVALID_PARAMETER;
    }
    st = Bc250Ps5BridgePrepareMode(&ctx->Core, &timing, &plan);
    if (st == BC250_DISP_STATUS_SUCCESS) {
        st = Bc250Ps5BridgeApplyMode(&ctx->Core, &plan);
    }
    Ps5PublishStatus(ctx);
    Ps5PlatformUnlock(ctx);
    return (NTSTATUS)st;
}

static NTSTATUS Ps5BridgeBlankOutput(struct _BC250_DEVICE* Device, _In_ PVOID Context, BOOLEAN Blank)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    long st;
    UNREFERENCED_PARAMETER(Device);
    if (!ctx) return STATUS_INVALID_PARAMETER;

    Ps5PlatformLock(ctx);
    if (!ctx->BusPresent) {
        Ps5PlatformUnlock(ctx);
        return STATUS_NOT_SUPPORTED;
    }
    st = Bc250Ps5BridgeBlankOutput(&ctx->Core, Blank ? 1 : 0);
    Ps5PlatformUnlock(ctx);
    return (NTSTATUS)st;
}

static NTSTATUS Ps5BridgeConfigureAudio(struct _BC250_DEVICE* Device, _In_ PVOID Context,
                                        _In_ const BC250_BRIDGE_AUDIO_CONFIG* Config)
{
    BC250_PS5_PLATFORM_CONTEXT* ctx = (BC250_PS5_PLATFORM_CONTEXT*)Context;
    BC250_PS5_AUDIO_CONFIG coreCfg;
    long st;
    UNREFERENCED_PARAMETER(Device);
    if (!ctx || !Config) return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&coreCfg, sizeof(coreCfg));
    coreCfg.Channels = Config->Channels;
    coreCfg.SampleRateHz = Config->SampleRateHz;
    coreCfg.BitsPerSample = Config->BitsPerSample;
    coreCfg.PixelClockKhz = Config->PixelClockKhz;
    coreCfg.Muted = Config->Muted ? 1 : 0;

    Ps5PlatformLock(ctx);
    if (!ctx->BusPresent) {
        Ps5PlatformUnlock(ctx);
        return STATUS_NOT_SUPPORTED;
    }
    st = Bc250Ps5BridgeConfigureAudio(&ctx->Core, &coreCfg);
    Ps5PlatformUnlock(ctx);
    return (NTSTATUS)st;
}

static const BC250_DISPLAY_BRIDGE_OPS g_Bc250Ps5BridgeOps = {
    Ps5BridgeStart,
    Ps5BridgeStop,
    Ps5BridgeSuspend,
    Ps5BridgeResume,
    Ps5BridgeIsConnected,
    Ps5BridgeGetEdid,
    Ps5BridgeCommitMode,
    Ps5BridgeDpAudioN,
    Ps5BridgeBlankOutput,
    Ps5BridgeConfigureAudio
};

BOOLEAN Ps5PlatformBind(struct _BC250_DEVICE* Device)
{
    if (!Device || !Device->Profile) return FALSE;
    if (Device->Profile->PlatformKind != BC250_PLATFORM_PS5_OBERON ||
        Device->Profile->DisplayRoute != BC250_DISPLAY_EXTERNAL_BRIDGE) {
        return FALSE;
    }
    Device->DisplayBridgeOps = &g_Bc250Ps5BridgeOps;
    return TRUE;
}
