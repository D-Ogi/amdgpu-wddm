/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host checks of the DCN 3.1.4 handover, scan state and brightness transactions.
 * The runner copies the functions under test from phoenix_dcn314.c. Model
 * the register file, OTG lock acknowledgement and frame count only. This
 * checks order, failure propagation and cleanup, not real display timing.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>
#include "flip_state.h"
#include "phoenix_dcn314_regs.h"
#include "nagi_phx_dcn314_api.h"
typedef struct {
    unsigned VideoStandard, ScanLineOrdering;
    struct { unsigned cx, cy; } TotalSize, ActiveSize;
    struct { unsigned Numerator, Denominator; } HSyncFreq, VSyncFreq;
    size_t PixelRate;
} D3DKMDT_VIDEO_SIGNAL_INFO;
#define D3DKMDT_VSS_OTHER 0u
#define D3DDDI_VSSLO_PROGRESSIVE 1u
#define STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED (-13)
#define STATUS_INSUFFICIENT_RESOURCES (-14)

#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_BUSY -1
#define STATUS_DEVICE_NOT_READY -2
#define STATUS_INVALID_PARAMETER -3
#define STATUS_INVALID_DEVICE_STATE -4
#define STATUS_IO_TIMEOUT -5
#define STATUS_DEVICE_DATA_ERROR -6
#define FAULT -7
#define STATUS_ACCESS_DENIED -8
#define STATUS_BUFFER_TOO_SMALL -9
#define STATUS_NOT_SUPPORTED -10
#define STATUS_RETRY -11
#define TRUE 1
#define FALSE 0
#define InterlockedIncrement(x) (++*(x))
#define RtlZeroMemory(o, n) memset(o, 0, n)
#define FIELD_OFFSET(type, member) offsetof(type, member)
#define RtlCopyMemory(dst, src, n) memcpy(dst, src, n)
#define DCN(ID) BC250_PHX_DCN314_##ID
#define VALUE(ID) registers[DCN(ID)]
#define PWM_CNTL DCN(PWRSEQ0_BL_PWM_CNTL)
#define PWM_CNTL2 DCN(PWRSEQ0_BL_PWM_CNTL2)
#define PWM_PERIOD DCN(PWRSEQ0_BL_PWM_PERIOD_CNTL)
#define PWM_GROUP DCN(PWRSEQ0_BL_PWM_GRP1_REG_LOCK)
#define SURFACE DCN(HUBPREQ0_SURFACE_CONTROL)
#define OTG_MASTER DCN(OTG0_MASTER_UPDATE_LOCK)
#define PITCH_REG DCN(HUBPREQ0_SURFACE_PITCH)
#define OTG_LOCK DCN(OTG_MASTER_LOCK_MASK)
#define PWM_LOCK DCN(BL_PWM_GRP1_REG_LOCK_MASK)
#define PWM_PENDING DCN(BL_PWM_GRP1_REG_UPDATE_PENDING)
typedef int32_t NTSTATUS;
/* The scan formats use %u and %X. Match their argument type and the width of a register. */
typedef unsigned int ULONG;
_Static_assert(UINT_MAX == UINT32_MAX, "scan words need a 32-bit unsigned int");
typedef unsigned long long ULONGLONG;
typedef unsigned char BOOLEAN, UCHAR;
typedef long LONG;
typedef struct { long long QuadPart; } LARGE_INTEGER;
typedef unsigned D3DDDI_VIDEO_PRESENT_TARGET_ID;
static long mock_compare(volatile long *word, long value, long expected)
{
    long old = *word;
    if (old == expected) *word = value;
    return old;
}
#define InterlockedCompareExchange(p, v, c) mock_compare((volatile long *)(p), (v), (c))
static long mock_exchange(volatile long *word, long value)
{
    long old = *word;
    *word = value;
    return old;
}
#define InterlockedExchange(p, v) mock_exchange((volatile long *)(p), (v))
#include "otg_vsync.h"
#include "display_lifecycle.h"
typedef struct {
    D3DKMDT_VIDEO_SIGNAL_INFO InheritedSignal;
    unsigned DcnLockTimeouts;
    struct display_info { unsigned Width, Height, Pitch, ColorFormat; } Post, RuntimePost;
    void *Framebuffer, *RuntimeFramebuffer;
    size_t FramebufferLength, RuntimeFramebufferLength;
    unsigned RuntimePostValid, RuntimeDisplayChanged, SystemDisplayReady, Rotation, FramebufferCacheProtect;
    BOOLEAN DcnDiverged, VidPnFlipEnabled;
    ULONG DcnVsyncArmed, DcnCurrentPitch;
    volatile LONG OtgActiveMask;
    BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
    ULONGLONG DcnCurrentAddress;
    BOOLEAN DcnWriteEnabled, TargetProfile;
    BOOLEAN SourceVisible, DcnBlanked;
    ULONG DisplayStart, DisplayBackend, StartVisibilityPending;
    const BC250_DCN_CAPS *DcnCaps;
    struct {
        NTSTATUS (*DxgkCbSynchronizeExecution)(void *, BOOLEAN (*)(void *), void *, ULONG, BOOLEAN *);
        void *DeviceHandle;
    } Dxgk;
    long long DcnQpcFrequency;
    ULONG CommitBlankPending;
    void *PhysicalDeviceObject;
    volatile LONG RetainedPowerPhase;
    BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
} BC250_DEVICE;
#include "phoenix_dcn314_refresh_actual.inc"
typedef struct {
    volatile long PendingSerializedPwmError;
} PHOENIX_KMD_STATE;
#include "phoenix_dcn314_pwm_actual.inc"
typedef struct {
    PHX_DCN_PWM_PROFILE PwmProfile;
    PHX_DCN_PWM_WAKE PwmWake;
    PHX_DCN_PWM_SOURCE PwmSource;
    BOOLEAN HwAccessLost, BacklightRestorePending, FatalStartMutation;
    UCHAR CurrentBrightness, SavedBrightness;
    BOOLEAN Initialized, Admitted, Unwound;
    unsigned BacklightLock;
    BOOLEAN SmoothBrightness;
    ULONG PanelScaleCount;
    BOOLEAN Blanked, MonitorSavedVsyncArmed;
    ULONG VsyncArmed;
    BOOLEAN EdidValid;
    ULONG EdidBytes;
    UCHAR Edid[128];
    ULONG BacklightOptimization;
    ULONG GopBlPwmPeriodCntl, GopBlPwmCntl2, GopBlPwmCntl;
    ULONG DmuSeg2Dw;
    ULONG GopWidth, GopHeight;
    BOOLEAN OtgTimingModified, OtgLockCtlModified;
    ULONG Generation, FlipCount, VsyncCount, ActiveRefreshIndex, SavedRefreshIndex, RefreshModeCount;
    ULONG CurrentPitchBytes, GopPitchBytes;
    ULONG GopOtgVTotal, GopOtgVTotalMin, GopOtgVTotalMax, GopOtgVBlankStartEnd, GopOtgVSyncA;
    ULONG GopOtgGlobalCtrl0, GopOtgGlobalCtrl1, GopOtgGlobalCtrl2, GopOtgVupdateKeepout;
    ULONGLONG CurrentAddr, GopPrimaryAddr;
    PHOENIX_DCN314_REFRESH_MODE RefreshTimings[PHOENIX_DCN314_MAX_REFRESH_MODES];
    NTSTATUS GopRestoreStatus;
} PHOENIX_DCN314_STATE;
static PHOENIX_DCN314_STATE display;
static PHOENIX_KMD_STATE testKmd;
static BC250_DEVICE dev;
/* DMU segment 1 and 2 offsets here are dword indices below 0x3000. */
#define NREG 0x3000u
static ULONG registers[NREG], reads[NREG], attempts[NREG], first[NREG], last[NREG];
static ULONG readCount, lastRead;
/* Faults apply to one numbered access. A dropped write reports success,
 * but the next read returns the old value. */
static ULONG failRead, failWrite, readNumber, writeNumber, dropWrite, nthDrop, corruptRead, nthCorrupt,
    corruptMask;
static unsigned verifyPanelLock;
/* One-shot interleavings at the final latch sample or on mutex acquisition.
 * Model just the reset's 2 -> 1 transition. Use the real access-loss path. */
static struct {
    ULONG resetAtStatus, resetAtLock, lossAtStatus, locks;
} planeMock;
void PhoenixDcn314MarkAccessLost(BC250_DEVICE *d);
static unsigned writes, stalls, unlockedPwm, unlockedOtg, lockPending, priorPending, stuckOtg, freezeFrame,
    logs;

/* A count alone would miss a read from the wrong segment or a repeated register.
 * Check the two timing pairs in order and the registers between them as a set. */
#define SCAN_REG(Segment, Id, Sample) {Segment, DCN(Id), #Id, Sample}
static const struct {
    unsigned segment;
    ULONG offset;
    const char *name;
    ULONG sample;
} scanRegs[] = {
    SCAN_REG(2, OTG0_H_TOTAL, 0x80000000u | 1819u),
    SCAN_REG(2, OTG0_V_TOTAL, 0x40000000u | 2689u),
    SCAN_REG(2, HUBP0_DCHUBP_CNTL, 0x00000400u),
    SCAN_REG(2, HUBPREQ0_BLANK_OFFSET_0, 0x0123ABCDu),
    SCAN_REG(2, HUBPREQ0_BLANK_OFFSET_1, 0xCDEF4567u),
    SCAN_REG(2, HUBPREQ0_DCN_GLOBAL_TTU_CNTL, 0x11112222u),
    SCAN_REG(2, DCHUBBUB_GLOBAL_TIMER_CNTL, 0x33334444u),
    SCAN_REG(2, DCHUBBUB_ARB_DRAM_STATE_CNTL, 0x55556666u),
    SCAN_REG(2, DCHUBBUB_ARB_HOSTVM_CNTL, 0x77778888u),
    SCAN_REG(2, DCHUBBUB_CTRL_STATUS, 0x9999AAAAu),
    SCAN_REG(2, DCFCLK_CNTL, 0xBBBBCCCCu),
    SCAN_REG(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A, 0xA00000A1u),
    SCAN_REG(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_B, 0xB00000B2u),
    SCAN_REG(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_C, 0xC00000C3u),
    SCAN_REG(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_D, 0xD00000D4u),
    SCAN_REG(2, DCHUBBUB_DET0_CTRL, 0xD3000000u),
    SCAN_REG(2, DCHUBBUB_DET1_CTRL, 0xD3000001u),
    SCAN_REG(2, DCHUBBUB_DET2_CTRL, 0xD3000002u),
    SCAN_REG(2, DCHUBBUB_DET3_CTRL, 0xD3000003u),
    SCAN_REG(2, DCHUBBUB_COMPBUF_CTRL, 0xCAFEBABEu),
    SCAN_REG(1, DENTIST_DISPCLK_CNTL, 0x0A0B0C0Du),
    SCAN_REG(1, DP_DTO0_PHASE, 0x10203040u),
    SCAN_REG(1, DP_DTO0_MODULO, 0x50607080u),
    SCAN_REG(1, DCCG_GATE_DISABLE_CNTL, 0x1234ABCDu),
    SCAN_REG(1, DCCG_GATE_DISABLE_CNTL2, 0xFEDCBA98u)
};
#undef SCAN_REG
_Static_assert(sizeof(scanRegs) / sizeof(scanRegs[0]) == 25u, "full scan register count");
static struct {
    const char *phase, *failedReg;
    unsigned irql, limit, count, errorAt, onesAt, changeAt, invalid;
    unsigned seen[sizeof(scanRegs) / sizeof(scanRegs[0])];
    unsigned capturePanelLog;
    char panelLog[160];
    char lines[5][160]; /* BC250_LOG_TEXT includes the terminator. */
} scanMock;

static void GuardLog(const char *format, ...)
{
    int length;
    va_list args;
    ++logs;
    if (scanMock.capturePanelLog) {
        va_start(args, format);
        length = vsnprintf(scanMock.panelLog, sizeof(scanMock.panelLog), format, args);
        va_end(args);
        if (length < 0 || (size_t)length >= sizeof(scanMock.panelLog)) scanMock.panelLog[0] = '\0';
    }
    if (!scanMock.phase) return;
    if (logs > sizeof(scanMock.lines) / sizeof(scanMock.lines[0])) {
        ++scanMock.invalid;
        return;
    }
    va_start(args, format);
    length = vsnprintf(scanMock.lines[logs - 1u], sizeof(scanMock.lines[0]), format, args);
    va_end(args);
    if (length < 0 || (size_t)length >= sizeof(scanMock.lines[0])) {
        scanMock.lines[logs - 1u][0] = '\0';
        ++scanMock.invalid;
    }
}

static NTSTATUS scan_read(unsigned segment, ULONG offset, ULONG *out)
{
    unsigned i, pos = scanMock.count++, unique = scanMock.limit - 2u;
    *out = 0u;
    for (i = 0; i < unique; ++i) {
        if (segment == scanRegs[i].segment && offset == scanRegs[i].offset) break;
    }
    if (logs || i == unique || pos >= scanMock.limit || (pos < 2u && i != pos) ||
        (pos >= unique && i != pos - unique) || (pos < unique && scanMock.seen[i])) {
        ++scanMock.invalid;
        return FAULT;
    }
    scanMock.seen[i] = 1u;
    if (scanMock.count == scanMock.errorAt || scanMock.count == scanMock.onesAt)
        scanMock.failedReg = scanRegs[i].name;
    if (scanMock.count == scanMock.errorAt) return FAULT;
    *out = scanMock.count == scanMock.onesAt ? 0xffffffffu : registers[offset];
    if (scanMock.count == scanMock.changeAt) *out ^= 1u;
    return STATUS_SUCCESS;
}

static NTSTATUS PhxDcnReadSeg1(const PHOENIX_KMD_STATE *state, const PHOENIX_DCN314_STATE *dcn,
                               ULONG offset, ULONG *out)
{
    if (!scanMock.phase || state != &testKmd || dcn != &display || offset >= NREG || !out) abort();
    return scan_read(1u, offset, out);
}

static void KeStallExecutionProcessor(ULONG usec)
{
    if (scanMock.phase) ++scanMock.invalid;
    stalls += usec;
    if (stalls > 500000u) {
        abort();
    }
}

static NTSTATUS PhxDcnReadSeg2(const PHOENIX_KMD_STATE *state, const PHOENIX_DCN314_STATE *dcn, ULONG offset,
                               ULONG *out)
{
    if (state != &testKmd || dcn != &display || offset >= NREG || !out) {
        abort();
    }
    if (scanMock.phase) return scan_read(2u, offset, out);
    ++readCount;
    lastRead = offset;
    ++reads[offset];
    if (offset == failRead && readNumber == reads[offset]) {
        return FAULT;
    }
    if (offset == DCN(OTG0_STATUS_FRAME_COUNT) && !freezeFrame) {
        ++registers[offset];
    }
    *out = registers[offset];
    if (offset == OTG_MASTER && (*out & OTG_LOCK) && !stuckOtg) {
        *out |= DCN(OTG_MASTER_LOCK_STATUS_MASK);
    }
    if (offset == PWM_GROUP && attempts[PWM_GROUP] == 0u && priorPending) {
        *out |= PWM_PENDING;
        --priorPending;
    }
    if (offset == PWM_GROUP && attempts[PWM_GROUP] >= 2u && lockPending) {
        *out |= PWM_PENDING;
        --lockPending;
    }
    if (offset == corruptRead && nthCorrupt == reads[offset]) {
        *out ^= corruptMask;
    }
    if (offset == DCN(DPG0_STATUS)) {
        if (reads[offset] == planeMock.resetAtStatus && dev.CommitBlankPending == 2u)
            dev.CommitBlankPending = 1u;
        if (reads[offset] == planeMock.lossAtStatus) PhoenixDcn314MarkAccessLost(&dev);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhxDcnReadSeg2U32(const PHOENIX_KMD_STATE *state, const PHOENIX_DCN314_STATE *dcn,
                                  ULONG offset, uint32_t *out)
{
    ULONG value = 0u;
    NTSTATUS status = PhxDcnReadSeg2(state, dcn, offset, &value);
    if (NT_SUCCESS(status)) {
        *out = (uint32_t)value;
    }
    return status;
}

static NTSTATUS PhxDcnWriteSeg2(const PHOENIX_KMD_STATE *state, const PHOENIX_DCN314_STATE *dcn, ULONG offset,
                                ULONG value)
{
    if (state != &testKmd || dcn != &display || offset >= NREG) {
        abort();
    }
    if (verifyPanelLock && offset == PWM_CNTL && dcn->BacklightLock != 1u) abort();
    if (++attempts[offset] == 1u) {
        first[offset] = writes + 1u;
    }
    last[offset] = ++writes;
    if (offset == failWrite && writeNumber == attempts[offset]) {
        return FAULT;
    }
    if (offset == dropWrite && nthDrop == attempts[offset]) {
        return STATUS_SUCCESS;
    }
    if ((offset == PWM_CNTL || offset == PWM_CNTL2 || offset == PWM_PERIOD) &&
        !(registers[PWM_GROUP] & PWM_LOCK)) {
        ++unlockedPwm;
    }
    if ((offset == SURFACE || offset == PITCH_REG || offset == DCN(DSCL0_SCL_MODE) ||
         offset == DCN(HUBPREQ0_PRI_ADDR)) &&
        !(registers[OTG_MASTER] & OTG_LOCK)) {
        ++unlockedOtg;
    }
    if (offset == DCN(HUBP0_DCHUBP_CNTL)) {
        value &= ~DCN(DCHUBP_CNTL_UNDERFLOW_CLEAR_MASK);
    }
    if (offset == DCN(ODM0_OPTC_INPUT_GLOBAL_CONTROL)) {
        value &= ~DCN(OPTC_UNDERFLOW_CLEAR);
    }
    registers[offset] = value;
    return STATUS_SUCCESS;
}

/* Model context validation and serialization for the brightness callbacks. */
typedef void *PVOID;
typedef UCHAR *PUCHAR;

#define AdapterOwnerIs(p) ((p) == &dev)

#define APC_LEVEL 1
static void ExAcquireFastMutex(unsigned *lock)
{
    if (scanMock.irql > APC_LEVEL || (*lock)++ != 0u) {
        abort();
    }
    if (lock == &display.BacklightLock) {
        ++planeMock.locks;
        if (planeMock.locks == planeMock.resetAtLock && dev.CommitBlankPending == 2u)
            dev.CommitBlankPending = 1u;
    }
}

static void ExReleaseFastMutex(unsigned *lock)
{
    if ((*lock)-- != 1u) {
        abort();
    }
}

#define PASSIVE_LEVEL 0
#define NT_ASSERT(condition) do { if (!(condition)) abort(); } while (0)
#define KeGetCurrentIrql() scanMock.irql

/* Production pipe and OTG readers use a nonzero segment base. Mirror the
 * sole simulated DMU segment after the first NREG words of the mock BAR. */
static ULONG PhxDcnBar5Dwords(const PHOENIX_KMD_STATE *state)
{
    if (state != &testKmd) abort();
    return 2u * NREG;
}

static NTSTATUS PhxDcnReadRaw32(const PHOENIX_KMD_STATE *state, const PHOENIX_DCN314_STATE *dcn,
                               ULONG offset, ULONG *out)
{
    if (offset < NREG || offset >= 2u * NREG) abort();
    return PhxDcnReadSeg2(state, dcn, offset - NREG, out);
}

/* Exercise both production QueryInterface branches. These host declarations
 * model the callback wiring only. The kernel build checks the WDK layout. */
typedef unsigned short USHORT;
typedef struct { ULONG SmoothBrightness; } DXGK_BRIGHTNESS_CAPS, DXGK_BRIGHTNESS_STATE;
typedef ULONG DXGK_BACKLIGHT_OPTIMIZATION_LEVEL;
typedef struct {
    USHORT BacklightUsersetting, BacklightEffective;
    struct { USHORT Red[256], Green[256], Blue[256]; } GammaRamp;
} DXGK_BACKLIGHT_INFO;
typedef NTSTATUS (*PANEL_POSSIBLE)(PVOID, ULONG, PUCHAR, PUCHAR);
#define PANEL_COMMON_FIELDS \
    ULONG Size, Version; \
    PVOID Context; \
    void (*InterfaceReference)(PVOID); \
    void (*InterfaceDereference)(PVOID); \
    PANEL_POSSIBLE GetPossibleBrightness; \
    NTSTATUS (*SetBrightness)(PVOID, UCHAR); \
    NTSTATUS (*GetBrightness)(PVOID, PUCHAR)
typedef struct { PANEL_COMMON_FIELDS; } DXGK_BRIGHTNESS_INTERFACE;
typedef struct {
    PANEL_COMMON_FIELDS;
    NTSTATUS (*GetBrightnessCaps)(PVOID, DXGK_BRIGHTNESS_CAPS *);
    NTSTATUS (*SetBrightnessState)(PVOID, DXGK_BRIGHTNESS_STATE *);
    NTSTATUS (*SetBacklightOptimization)(PVOID, DXGK_BACKLIGHT_OPTIMIZATION_LEVEL);
    NTSTATUS (*GetBacklightReduction)(PVOID, DXGK_BACKLIGHT_INFO *);
} DXGK_BRIGHTNESS_INTERFACE_2;
#undef PANEL_COMMON_FIELDS
typedef struct {
    const unsigned *InterfaceType;
    ULONG Version, Size;
    PVOID Interface;
} QUERY_INTERFACE, *PQUERY_INTERFACE;
#define DXGK_BRIGHTNESS_INTERFACE_VERSION_1 1u
#define DXGK_BRIGHTNESS_INTERFACE_VERSION_2 2u
static const unsigned GUID_DEVINTERFACE_BRIGHTNESS = 1u, GUID_DEVINTERFACE_BRIGHTNESS_2 = 2u;
static BOOLEAN OpmGuidEqual(const unsigned *a, const unsigned *b) { return a == b; }
BOOLEAN PhoenixDcn314IsActive(const BC250_DEVICE *d);
static PHOENIX_DCN314_STATE *PhxDcnState(const BC250_DEVICE *d) { return d == &dev ? &display : NULL; }
static void PhxDcnBrightnessRef(PVOID context) { if (context != &dev) abort(); }
static void PhxDcnBrightnessDeref(PVOID context) { if (context != &dev) abort(); }

#define BC250_EDID_BLOCK 128u
static BOOLEAN PhoenixKmdIsTargetProfile(const BC250_DEVICE *d) { return d == &dev && d->TargetProfile; }

/* Use the production context validator, DPG transaction, visibility,
 * commit lift and power callbacks with a host owner and immediate latch. */
typedef unsigned DEVICE_POWER_STATE, POWER_ACTION;
enum {
    PowerDeviceD0 = 1, PowerDeviceD3 = 4, DISPATCH_LEVEL = 2,
    BC250_CHILD_UID = BC250_DISPLAY_FIRST_UID, DISPLAY_ADAPTER_HW_ID = 2,
    BC250_DISPLAY_START_NO_POST = 2
};
#define WddmCommitBlankClear(d) ((void)((d)->CommitBlankPending = 0u))
static unsigned testRecoverSyncCalls = 0u, testRecoverSyncFail = 0u, testReadyBlockLogs = 0u;
static BOOLEAN WddmRecoverTransientSync(BC250_DEVICE *d)
{
    testRecoverSyncCalls++;
    if (d == NULL || d->DisplayLifecycle.AccessLostFence != BC250_DISPLAY_FENCE_NONE || testRecoverSyncFail)
        return FALSE;
    Bc250WriterGateClearSyncUncertain(&d->DisplayLifecycle.WriterGate);
    d->DisplayLifecycle.ReadyGateBlockedState = 0L;
    return TRUE;
}
static void WddmLogReadyPictureBlockedOnce(BC250_DEVICE *d, const char *where)
{
    ULONG f, u;
    LONG s;
    if (d == NULL) return;
    f = (ULONG)d->DisplayLifecycle.AccessLostFence;
    u = (ULONG)d->DisplayLifecycle.WriterGate.ScanoutSyncUncertain;
    s = (LONG)(((f & 0xFFul) << 8) | (u & 0xFFul));
    if (s == 0L) { d->DisplayLifecycle.ReadyGateBlockedState = 0L; return; }
    if (d->DisplayLifecycle.ReadyGateBlockedState != s) {
        d->DisplayLifecycle.ReadyGateBlockedState = s;
        testReadyBlockLogs++;
        GuardLog("ready-picture gate held blank (%s): fence=%lu uncertain=0x%lx", where, f, u);
    }
}
typedef struct _TEST_WDDM_OTG_EPOCH {
    BC250_DEVICE *Device;
    ULONG OtgIndex;
} TEST_WDDM_OTG_EPOCH;

static BOOLEAN TestWddmOtgInvalidateEpochLocked(PVOID Context)
{
    const TEST_WDDM_OTG_EPOCH *req = (const TEST_WDDM_OTG_EPOCH *)Context;
    Bc250OtgInvalidateEpoch(req->Device->Otg, req->OtgIndex);
    return TRUE;
}

static BOOLEAN WddmOtgInvalidateEpoch(BC250_DEVICE *Device, ULONG OtgIndex)
{
    TEST_WDDM_OTG_EPOCH req;
    BOOLEAN returned = FALSE;

    if (Device == NULL || OtgIndex >= BC250_OTG_COUNT) return FALSE;
    Bc250OtgMarkInvalidationPending(Device->Otg, OtgIndex);
    if (KeGetCurrentIrql() > DISPATCH_LEVEL || Device->Dxgk.DxgkCbSynchronizeExecution == NULL)
        return FALSE;
    req.Device = Device;
    req.OtgIndex = OtgIndex;
    return (NT_SUCCESS(Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle,
                                                              TestWddmOtgInvalidateEpochLocked, &req, 0u, &returned)) &&
            returned) ? TRUE : FALSE;
}
static void WddmOtgInvalidateAllEpochs(BC250_DEVICE *Device)
{
    ULONG k;
    for (k = 0u; k < BC250_OTG_COUNT; ++k)
        (void)WddmOtgInvalidateEpoch(Device, k);
}
NTSTATUS PhoenixDcn314VsyncEnable(BC250_DEVICE *d, BOOLEAN enable);
static void timing_pair(ULONG irql, ULONG position);

static PHOENIX_KMD_STATE *PhxDcnKmdState(const BC250_DEVICE *d)
{
    return d == &dev ? &testKmd : NULL;
}

#include "display_rotation.h"
#ifndef UNREFERENCED_PARAMETER
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#endif
#define DcnCursorOffQuiet(d) ((void)(d))
static unsigned tests, failed;
static NTSTATUS DcnRestorePostDisplaySerialized(BC250_DEVICE *d)
{
    if (d == &dev) ++failed;
    return FAULT;
}
#define ModesetRestoreQuiet(d) ((void)(d), (void)++failed)
#define Bc250DisplayBackendHasDisplay(id) ((id)==BC250_DISPLAY_BACKEND_DCN_3_1_4)
#define MmUnmapIoSpace(p,n) ((void)(p), (void)(n))
typedef unsigned UINT, D3DDDIFORMAT;
typedef void *PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS;
typedef size_t SIZE_T;
typedef struct display_info DXGK_DISPLAY_INFORMATION;
#define D3DDDIFMT_UNKNOWN 0u
#define D3DDDIFMT_A8R8G8B8 21u
#define D3DDDIFMT_X8R8G8B8 22u
#define D3DDDI_ID_UNINITIALIZED 0xffffffffu
#define KeFlushQueuedDpcs() ((void)0)
#define PhxDcnMcToPhysical(d, a) (a)
/* Keep the real mode selection, register transaction and confirmation.
 * The memory allocator and DML verdict are local test inputs. */
static unsigned rejectMode;
typedef unsigned XSTATE_SAVE;
#define KeSaveExtendedProcessorState(mask, state) ((void)(state), STATUS_SUCCESS)
#define KeRestoreExtendedProcessorState(state) ((void)(state))
#define ExAllocatePool2(flags, bytes, tag) malloc(bytes)
#define ExFreePoolWithTag(block, tag) free(block)
#define nagi_phx_dml314_workspace_size() 16u
#define nagi_phx_dml314_validate_mode(ws, size, mode, verdict) \
    ((void)(ws), (void)(size), (void)(mode), (verdict)->supported = !rejectMode, 0)
static LARGE_INTEGER KeQueryPerformanceCounter(void *p)
{
    LARGE_INTEGER i = {0};
    (void)p;
    return i;
}
#define STATUS_UNSUCCESSFUL (-12)
#define KernelMode 0
#define KeDelayExecutionThread(mode,flag,delay) ((void)(delay), KeStallExecutionProcessor(1000u))
#define PhxDcnQpcUs(ticks,freq) ((long)((ticks) / (freq)))
/* Exercise the actual Phoenix branch of the system display callbacks. */
#define AMDGPU_WDDM_LAB_FLAVOUR 1
#define AMDGPU_WDDM_PHOENIX_KMD 1
static unsigned panelPending, panelRequests, panelLock;
static unsigned panelBusy, panelClosed;
#define PhoenixPanelQueueClose(s) ((void)(s), panelClosed = 1u, !panelBusy)
#define PhoenixPanelQueueDrain(s) ((void)(s), panelClosed = 1u, panelPending = 0u)
#define StartHealthEnter(d) ((void)(d), ++panelLock)
#define StartHealthLeave(d) ((void)(d), --panelLock)
#define PhoenixPanelQueueRequest(s) ((void)(s), ++panelRequests, panelPending = 1u)
#include "phoenix_dcn314_handover_actual.inc"

static void check(int ok, const char *name);
static void run_panel(void)
{
    if (!panelPending) return;
    panelPending = 0u;
    PhoenixDcn314PanelWake(&dev);
    check(!panelLock && !display.BacklightLock, "release both panel locks");
}

static PHX_DCN_HOTSWAP_SNAPSHOT snap;
static DCN(BYPASS_PLAN) plan;
static DCN(RQ_DLG_TTU_REGS) req;

static void check(int ok, const char *name)
{
    ++tests;
    if (!ok) {
        printf("FAIL handover: %s\n", name);
        ++failed;
    }
}
/* Both stock handovers had 0x808 in control and a nonzero meta address.
 * Add unrelated high bits to make a whole-register clear fail the test. */
static void reset(void)
{
    memset(&planeMock, 0, sizeof(planeMock));
    memset(&scanMock, 0, sizeof(scanMock));
    memset(registers, 0, sizeof(registers));
    memset(reads, 0, sizeof(reads));
    memset(attempts, 0, sizeof(attempts));
    memset(first, 0, sizeof(first));
    memset(last, 0, sizeof(last));
    memset(&testKmd, 0, sizeof(testKmd));
    memset(&dev, 0, sizeof(dev));
    memset(&display, 0, sizeof(display));
    verifyPanelLock = 0u;
    display.DmuSeg2Dw = NREG;
    readCount = lastRead = 0u;
    memset(&plan, 0, sizeof(plan));
    memset(&req, 0, sizeof(req));
    memset(&snap, 0, sizeof(snap));
    failRead = failWrite = dropWrite = corruptRead = NREG;
    readNumber = writeNumber = nthDrop = nthCorrupt = 1;
    writes = stalls = unlockedPwm = unlockedOtg = lockPending = stuckOtg = freezeFrame = logs = 0u;
    corruptMask = 0u;
    VALUE(OTG0_CONTROL) = DCN(OTG_CONTROL_MASTER_EN_MASK);
    registers[SURFACE] = 0xa0000808u;
    registers[PITCH_REG] = 0x100004bfu;
    VALUE(HUBPREQ0_META_ADDR) = 0x8076d000u;
    VALUE(HUBPREQ0_META_ADDR_HI) = 0xfeu;
    VALUE(DSCL0_SCL_MODE) = 1u;
    VALUE(HUBP0_PRI_VIEWPORT_DIMENSION) = (1920u << 16) | 1200u;
    VALUE(OTG0_GLOBAL_CONTROL0) = DCN(OTG_LOCK_DB_EN_MASK) | 2u;
    VALUE(OTG0_GLOBAL_CONTROL1) = 3u;
    VALUE(OTG0_GLOBAL_CONTROL2) = DCN(OTG_GLOBAL_UPDATE_LOCK_EN_MASK);
    priorPending = 0u;
    dev.PhysicalDeviceObject = &dev;
    display.GopWidth = 1600;
    display.GopHeight = 2560;
    display.Initialized = display.Admitted = dev.DcnWriteEnabled = TRUE;
    display.PwmProfile = PhxPwmGeneric;
    registers[PWM_CNTL] = display.GopBlPwmCntl = 0x80007896u;
    registers[PWM_PERIOD] = display.GopBlPwmPeriodCntl = 0x000c0fa0u;
    registers[PWM_CNTL2] = display.GopBlPwmCntl2 = 0u;
    display.CurrentBrightness = display.SavedBrightness = 48u;
    plan.Needed = 1u;
    plan.SurfacePitchVal = 1599u;
    plan.ViewportDimReg = (2560u << 16) | 1600u;
}

static void prepare_scan(const char *phase, BOOLEAN timing)
{
    size_t i;
    reset();
    display.Initialized = TRUE;
    scanMock.phase = phase;
    scanMock.limit = timing ? 9u : 27u;
    for (i = 0; i < sizeof(scanRegs) / sizeof(scanRegs[0]); ++i)
        registers[scanRegs[i].offset] = scanRegs[i].sample;
    if (timing) VALUE(OTG0_V_TOTAL) = 0x40000000u | 6455u;
}

/* Compare every byte, including the phase, field order, padding and letter case.
 * Keep the expected data independent of the production format strings. */
static void check_scan_line(unsigned index, const char *body)
{
    char expected[sizeof(scanMock.lines[0])];
    int length = snprintf(expected, sizeof(expected), "phx-dcn314: scan %s %s", scanMock.phase, body);
    int match;
    if (length < 0 || (size_t)length >= sizeof(expected) ||
        index >= sizeof(scanMock.lines) / sizeof(scanMock.lines[0])) {
        check(0, "valid scan line expectation");
        return;
    }
    match = index < logs && strcmp(scanMock.lines[index], expected) == 0;
    if (!match) printf("scan line %u: expected [%s], got [%s]\n", index, expected, scanMock.lines[index]);
    check(match, "complete scan line");
}

static void check_scan(BOOLEAN timing, unsigned expected, const char *name)
{
    unsigned v = timing ? 6456u : 2690u;
    int skipped = scanMock.errorAt || scanMock.onesAt || scanMock.changeAt;
    PhxDcnLogScanState(&testKmd, &display, scanMock.phase, 1820u, v, timing);
    check(scanMock.count == expected && !scanMock.invalid && !writes && !stalls &&
              logs == (skipped || timing ? 1u : 5u), name);

    if (skipped) {
        char body[sizeof(scanMock.lines[0])];
        int length;
        if (scanMock.changeAt) {
            /* The fault toggles bit zero of one odd, zero-based total. */
            int hChanged = scanMock.changeAt == 1u || scanMock.changeAt == scanMock.limit - 1u;
            unsigned hBad = hChanged ? 1819u : 1820u;
            unsigned vBad = hChanged ? v : v - 1u;
            if (scanMock.changeAt <= 2u)
                length = snprintf(body, sizeof(body), "skip total=%ux%u expected=1820x%u", hBad, vBad, v);
            else
                length = snprintf(body, sizeof(body), "skip total=1820x%u end=%ux%u", v, hBad, vBad);
        } else {
            length = snprintf(body, sizeof(body), "skip %s status=0x%08X ones=%u",
                              scanMock.failedReg ? scanMock.failedReg : "(no fault)",
                              scanMock.errorAt ? (ULONG)FAULT : 0u, scanMock.onesAt ? 1u : 0u);
        }
        if (length < 0 || (size_t)length >= sizeof(body)) {
            check(0, "expected skip text fits");
            return;
        }
        check_scan_line(0u, body);
        return;
    }

    check_scan_line(0u, timing
        ? "timing total=1820x6456 hubp=00000400 blank=0123ABCD/CDEF4567 ttu=11112222 timer=33334444"
        : "timing total=1820x2690 hubp=00000400 blank=0123ABCD/CDEF4567 ttu=11112222 timer=33334444");
    if (timing) return;
    check_scan_line(1u, "hub dram=55556666 hostvm=77778888 ctrl=9999AAAA dcf=BBBBCCCC");
    check_scan_line(2u, "wm abcd=A00000A1/B00000B2/C00000C3/D00000D4");
    check_scan_line(3u, "buf det=D3000000/D3000001/D3000002/D3000003 comp=CAFEBABE");
    check_scan_line(4u, "clk dentist=0A0B0C0D dto=10203040/50607080 gates=1234ABCD/FEDCBA98");
}

static void scan_state(void)
{
    unsigned i;
    BOOLEAN timing;
    prepare_scan("start", FALSE);
    check_scan(FALSE, 27u, "full scan at start");
    prepare_scan("start", FALSE);
    for (i = 2u; i < sizeof(scanRegs) / sizeof(scanRegs[0]); ++i)
        registers[scanRegs[i].offset] = 0u;
    PhxDcnLogScanState(&testKmd, &display, "start", 1820u, 2690u, FALSE);
    check(scanMock.count == 27u && !scanMock.invalid && !writes && !stalls && logs == 5u,
          "zero data are valid register values");
    check_scan_line(0u, "timing total=1820x2690 hubp=00000000 blank=00000000/00000000 ttu=00000000 timer=00000000");
    check_scan_line(2u, "wm abcd=00000000/00000000/00000000/00000000");
    for (timing = FALSE; timing <= TRUE; ++timing) {
        const char *phase = timing ? "mode" : "stop";
        const unsigned limit = timing ? 9u : 27u;
        prepare_scan(phase, timing);
        check_scan(timing, limit, "scan groups and read set");
        for (i = 1u; i <= limit; ++i) {
            prepare_scan(phase, timing);
            scanMock.errorAt = i;
            check_scan(timing, i, "end scan at first read error");
            prepare_scan(phase, timing);
            scanMock.onesAt = i;
            check_scan(timing, i, "reject all ones before decoding");
            if (i <= 2u || i > limit - 2u) {
                prepare_scan(phase, timing);
                scanMock.changeAt = i;
                check_scan(timing, i <= 2u ? 2u : limit, "reject wrong or changed totals");
            }
        }
    }

    prepare_scan("start", FALSE);
    PhxDcnLogScanState(NULL, &display, "start", 1820u, 2690u, FALSE);
    PhxDcnLogScanState(&testKmd, NULL, "start", 1820u, 2690u, FALSE);
    PhxDcnLogScanState(&testKmd, &display, "start", 0u, 2690u, FALSE);
    PhxDcnLogScanState(&testKmd, &display, "start", 1820u, 0u, FALSE);
    scanMock.irql = APC_LEVEL;
    PhxDcnLogScanState(&testKmd, &display, "start", 1820u, 2690u, FALSE);
    scanMock.irql = PASSIVE_LEVEL;
    {
        BOOLEAN *flags[] = {&display.Initialized, &display.Admitted, &display.HwAccessLost,
                            &display.Unwound};
        for (i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
            BOOLEAN saved = *flags[i];
            *flags[i] = (BOOLEAN)!saved;
            PhxDcnLogScanState(&testKmd, &display, "start", 1820u, 2690u, FALSE);
            *flags[i] = saved;
        }
        display.PwmWake = PhxPwmSuspendedTarget;
        PhxDcnLogScanState(&testKmd, &display, "start", 1820u, 2690u, FALSE);
        display.PwmWake = PhxPwmIdle;
    }
    check(!scanMock.count && !writes && !stalls && logs == 0u && !scanMock.invalid,
          "invalid scan context cannot access or report registers");
}

static NTSTATUS run_reset(BOOLEAN *modified)
{
    return PhxDcnResetScalerToNativeBypass(&dev, &testKmd, &display, &plan, &req, &snap, modified);
}
static NTSTATUS take(void)
{
    return PhxDcnCaptureHotswapSnapshot(&testKmd, &display, registers[SURFACE], &snap);
}
static NTSTATUS rollback(void)
{
    return PhxDcnRollbackHotswapSnapshot(&dev, &testKmd, &display, &snap);
}
static void capture(void)
{
    reset();
    if (take() != STATUS_SUCCESS) {
        abort();
    }
}
static NTSTATUS level(UCHAR v)
{
    return PhxDcnSetBacklightLevelHw(&testKmd, &display, v, TRUE);
}

static void panel(void)
{
    NTSTATUS status;

    reset();
    check(level(72) == 0 && display.CurrentBrightness == 72 && display.SavedBrightness == 72 &&
              PhxDcnPwmModified(&display) && !unlockedPwm && !(registers[PWM_GROUP] & PWM_LOCK),
          "set full transaction");

    reset();
    check(PhxDcnBrightnessSet(&dev, 0) == 0 && display.CurrentBrightness == 0 && display.SavedBrightness == 0,
          "keep deliberate logical zero");

    reset();
    check(PhxDcnSetBacklightLevelHw(&testKmd, &display, 0, FALSE) == 0 && display.SavedBrightness == 48 &&
              display.CurrentBrightness == 48 && PhxDcnPwmModified(&display),
          "standby keeps logical brightness");
    check(PhxDcnSetBacklightLevelHw(&testKmd, &display, display.SavedBrightness, FALSE) == 0 &&
              (registers[PWM_CNTL] & 0xffffu) != 0,
          "resume with saved brightness");

    reset();
    check(level(101) == STATUS_INVALID_PARAMETER && !writes, "reject 101 percent");

    reset();
    display.HwAccessLost = TRUE;
    check(level(10) == STATUS_DEVICE_NOT_READY && !writes, "no access");

    reset();
    registers[PWM_GROUP] = PWM_LOCK;
    check(level(70) == STATUS_DEVICE_BUSY && !writes, "do not steal PWM lock");

    reset();
    registers[PWM_GROUP] = PWM_PENDING;
    check(!NT_SUCCESS(level(70)) && !writes, "do not write on top of pending update");

    reset();
    dropWrite = PWM_GROUP;
    nthDrop = 2u;
    check(level(70) == STATUS_DEVICE_BUSY && display.SavedBrightness == 48 && PhxDcnPwmModified(&display),
          "dropped unlock does not commit brightness");

    reset();
    failRead = PWM_GROUP;
    check(level(70) == FAULT && !writes, "lock read fault");

    reset();
    failWrite = PWM_GROUP;
    check(level(70) == FAULT && attempts[PWM_CNTL] == 0u, "lock write fault");

    reset();
    failWrite = PWM_CNTL;
    check(level(70) == FAULT && !(registers[PWM_GROUP] & PWM_LOCK) && display.SavedBrightness == 48,
          "write fault unlock");

    reset();
    failWrite = PWM_GROUP;
    writeNumber = 2u;
    check(level(70) == FAULT && PhxDcnPwmModified(&display) && display.SavedBrightness == 48,
          "unlock fault preserves cache and tracks a write");

    reset();
    failRead = PWM_GROUP;
    readNumber = 2u;
    check(level(70) == FAULT && display.SavedBrightness == 48 && !attempts[PWM_CNTL] &&
              !(registers[PWM_GROUP] & PWM_LOCK),
          "read after lock fails");

    reset();
    failRead = PWM_GROUP;
    readNumber = 3u;
    check(level(70) == FAULT && display.SavedBrightness == 48 && PhxDcnPwmModified(&display) &&
              !(registers[PWM_GROUP] & PWM_LOCK),
          "pending read fails");

    reset();
    lockPending = 3u;
    check(level(70) == 0 && stalls == 3u * PHX_DCN_POLL_STEP_US, "short pending");

    reset();
    lockPending = 2000u;
    check(level(70) == STATUS_IO_TIMEOUT && stalls == PHX_DCN_BL_LOCK_POLL_MAX_US &&
              display.SavedBrightness == 48 && PhxDcnPwmModified(&display),
          "stuck pending");

    reset();
    corruptRead = PWM_CNTL;
    nthCorrupt = 2u;
    corruptMask = DCN(BL_PWM_EN_MASK);
    check(level(70) == STATUS_DEVICE_DATA_ERROR && display.SavedBrightness == 48, "lost PWM enable");

    reset();
    corruptRead = PWM_CNTL;
    nthCorrupt = 2u;
    corruptMask = DCN(BL_PWM_FRACTIONAL_EN_MASK);
    check(level(70) == STATUS_DEVICE_DATA_ERROR && display.SavedBrightness == 48, "changed fractional mode");

    reset();
    dropWrite = PWM_CNTL;
    check(level(70) == STATUS_DEVICE_DATA_ERROR && display.SavedBrightness == 48, "lost duty");

    reset();
    failRead = PWM_CNTL;
    readNumber = 2u;
    check(level(70) == FAULT && PhxDcnPwmModified(&display) && display.SavedBrightness == 48,
          "duty read fault");

    reset();
    registers[PWM_PERIOD] = 0;
    display.GopBlPwmPeriodCntl = 0;
    check(level(70) == STATUS_DEVICE_NOT_READY && !writes, "no saved period");

    reset();
    registers[PWM_PERIOD] = 0;
    registers[PWM_CNTL] = 0;
    registers[PWM_CNTL2] = 0x10u;
    status = level(70);
    check(status == 0 && !unlockedPwm && registers[PWM_PERIOD] == display.GopBlPwmPeriodCntl &&
              registers[PWM_CNTL2] == display.GopBlPwmCntl2 && (registers[PWM_CNTL] & DCN(BL_PWM_EN_MASK)),
          "restore after power loss in one lock");

    reset();
    registers[PWM_PERIOD] = 0;
    failWrite = PWM_PERIOD;
    check(level(70) == FAULT && attempts[PWM_CNTL] == 0 && !(registers[PWM_GROUP] & PWM_LOCK),
          "failed period stops duty and unlocks");

    reset();
    registers[PWM_PERIOD] = 0;
    dropWrite = PWM_PERIOD;
    check(level(70) == STATUS_DEVICE_DATA_ERROR && display.SavedBrightness == 48, "verify restored period");

    reset();
    registers[PWM_PERIOD] = 0;
    registers[PWM_CNTL2] = 0x10u;
    failWrite = PWM_CNTL2;
    check(level(70) == FAULT && attempts[PWM_CNTL] == 0 && !(registers[PWM_GROUP] & PWM_LOCK),
          "failed auxiliary restore unlocks");
    failWrite = NREG;
    check(level(70) == 0 && registers[PWM_CNTL2] == display.GopBlPwmCntl2,
          "retry restores missed auxiliary value");

    reset();
    registers[PWM_PERIOD] = 0;
    dropWrite = PWM_GROUP;
    check(!NT_SUCCESS(level(70)) && !unlockedPwm && display.SavedBrightness == 48,
          "dropped lock cannot leak an unguarded write");

    reset();
    registers[PWM_PERIOD] = 0;
    registers[PWM_CNTL2] = 0x10u;
    dropWrite = PWM_CNTL2;
    check(!NT_SUCCESS(level(70)) && display.SavedBrightness == 48,
          "missing auxiliary restoration is detected");
    check(level(70) == 0 && registers[PWM_CNTL2] == display.GopBlPwmCntl2,
          "retry detects valid period with stale auxiliary value");

    reset();
    registers[PWM_PERIOD] = 0;
    failRead = PWM_CNTL2;
    check(level(70) == FAULT && display.SavedBrightness == 48 && PhxDcnPwmModified(&display) &&
              !(registers[PWM_GROUP] & PWM_LOCK),
          "missing auxiliary readback");

    reset();
    registers[PWM_PERIOD] = 0;
    corruptRead = PWM_CNTL2;
    corruptMask = 0x20000000u;
    check(level(70) == 0 && display.SavedBrightness == 70, "ignore reserved auxiliary bits");

    reset();
    registers[PWM_PERIOD] = 0;
    corruptRead = PWM_PERIOD;
    nthCorrupt = 2u;
    corruptMask = DCN(BL_PWM_PERIOD_BITCNT_MASK);
    check(level(70) == STATUS_DEVICE_DATA_ERROR && display.SavedBrightness == 48,
          "verify restored bit count");

    reset();
    registers[PWM_CNTL2] = 0x20u;
    check(level(70) == 0 && !attempts[PWM_CNTL2] && !attempts[PWM_PERIOD],
          "normal update does not touch the period or CNTL2");

    reset();
    registers[PWM_CNTL] = 0;
    check(level(48) == 0 && (registers[PWM_CNTL] & DCN(BL_PWM_EN_MASK)) && !attempts[PWM_CNTL2] &&
              !attempts[PWM_PERIOD],
          "recover disabled PWM from saved control");

    reset();
    failRead = PWM_PERIOD;
    check(level(70) == FAULT && !writes, "lost period read");

    reset();
    failRead = PWM_CNTL;
    check(level(70) == FAULT && !writes, "lost current duty read");

    reset();
    registers[PWM_PERIOD] = 0;
    failRead = PWM_CNTL;
    check(level(70) == FAULT && !writes, "no partial restore before current duty read");

    reset();
    PhxDcnLogPanelState(&testKmd, &display);
    check(logs == 1u && !writes && reads[DCN(PWRSEQ0_PANEL_PWRSEQ_CNTL)] &&
              reads[DCN(PWRSEQ0_PANEL_PWRSEQ_STATE)],
          "panel telemetry read-only");

    reset();
    failRead = DCN(PWRSEQ0_PANEL_PWRSEQ_CNTL);
    PhxDcnLogPanelState(&testKmd, &display);
    check(logs == 1u && !writes && !reads[DCN(PWRSEQ0_PANEL_PWRSEQ_STATE)],
          "panel telemetry stops at read failure");
}

/* Keep the 101 logical levels used by the Windows stack on this panel.
 * Logical zero on an active panel and a temporary D3 blank are distinct. */
enum { LEVEL_BYTES = 101 };
static UCHAR expected_level(ULONG index) { return (UCHAR)index; }

static void possible(PANEL_POSSIBLE get, PVOID context, ULONG capacity)
{
    UCHAR bytes[258], count = 0xffu;
    const ULONG beforeReads = readCount, beforeWrites = writes;
    const UCHAR current = display.CurrentBrightness, saved = display.SavedBrightness;
    NTSTATUS status;
    unsigned i;

    memset(bytes, 0xa5, sizeof(bytes));
    status = get(context, capacity, &count, bytes + 1);
    check(status == STATUS_SUCCESS && count == LEVEL_BYTES, "whole brightness package length");
    if (NT_SUCCESS(status)) {
        for (i = 0; i < LEVEL_BYTES && bytes[i + 1] == expected_level(i); ++i) {}
        check(i == LEVEL_BYTES, "all logical levels in order");
    }
    for (i = 1u + (NT_SUCCESS(status) ? count : 0u); i < sizeof(bytes) && bytes[i] == 0xa5u; ++i) {}
    check(bytes[0] == 0xa5u && count <= capacity && i == sizeof(bytes), "no write outside the returned count");
    check(readCount == beforeReads + (display.PwmProfile == PhxPwmLen0001 && !PhxDcnMonitorOff(&display) ? 2u : 0u) &&
              writes == beforeWrites && !display.BacklightLock &&
              display.CurrentBrightness == current && display.SavedBrightness == saved,
          "enumeration preserves hardware and logical brightness");
}

static void short_levels(PANEL_POSSIBLE get, PVOID context)
{
    UCHAR bytes[258], before[sizeof(bytes)], count;
    ULONG size;
    memset(before, 0xa5, sizeof(before));
    for (size = 0; size < LEVEL_BYTES; ++size) {
        memcpy(bytes, before, sizeof(bytes));
        count = 0xffu;
        check(get(context, size, &count, bytes + 1) == STATUS_BUFFER_TOO_SMALL &&
                  count == 0 && !memcmp(bytes, before, sizeof(bytes)),
              "short buffer leaves no partial level data");
    }
    check(get(context, LEVEL_BYTES, NULL, bytes + 1) == STATUS_INVALID_PARAMETER &&
              get(context, LEVEL_BYTES, &count, NULL) == STATUS_INVALID_PARAMETER,
          "enumeration requires both output pointers");
}

static ULONG active_duty(void)
{
    return registers[PWM_CNTL] & DCN(BL_ACTIVE_INT_FRAC_CNT_MASK);
}

static void target_panel(void)
{
    display.Initialized = dev.TargetProfile = dev.SourceVisible = TRUE;
    dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
    VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = DCN(PANEL_PWRSEQ_DONE_MASK) | DCN(PANEL_PWRSEQ_BLON_MASK);
    display.EdidValid = TRUE;
    display.EdidBytes = BC250_EDID_BLOCK;
    display.Edid[8] = 0x30u;
    display.Edid[9] = 0xaeu;
    display.Edid[10] = 1u;
    display.Edid[11] = 0u;
    verifyPanelLock = 1u;
}

static NTSTATUS power(unsigned state)
{
    NTSTATUS status = PhoenixDcn314SetPowerState(&dev, BC250_CHILD_UID, state, 0);
    check(!display.BacklightLock && !unlockedPwm, "monitor power leaves balanced PWM locks");
    return status;
}

static NTSTATUS visible(BOOLEAN on)
{
    NTSTATUS status = PhoenixDcn314SetSourceVisibility(&dev, on);
    if (NT_SUCCESS(status)) dev.SourceVisible = on; /* display.c publishes after the callback */
    check(!display.BacklightLock && !unlockedPwm, "visibility leaves balanced PWM locks");
    return status;
}

static void setup_panel(ULONG period, ULONG pwm)
{
    reset();
    target_panel();
    dev.VidPnFlipEnabled = TRUE;
    panelBusy = panelClosed = panelRequests = panelPending = 0u;
    registers[PWM_PERIOD] = display.GopBlPwmPeriodCntl = period;
    registers[PWM_CNTL] = display.GopBlPwmCntl = DCN(BL_PWM_EN_MASK) | pwm;
    display.SavedBrightness = display.CurrentBrightness =
        (UCHAR)Bc250PhxDcn314PwmDutyToLevel(registers[PWM_CNTL], period);
    PhxDcnSelectPanelBrightness(&dev, &display);
    check(display.PwmProfile == PhxPwmLen0001 && !writes, "valid selection leaves hardware alone");
}

static void dark_start(void)
{
    UCHAR value = 99u;
    ULONG i, before;
    const ULONG normal = 0x000c0fa0u;
    const ULONG ready = DCN(PANEL_PWRSEQ_DONE_MASK) | DCN(PANEL_PWRSEQ_BLON_MASK);

    for (i = 0; i < 13u; ++i) {
        setup_panel(normal, 15u); /* ignored low bits are not an active duty */
        dev.SourceVisible = FALSE;
        dev.StartVisibilityPending = 1;
        dev.DcnBlanked = display.Blanked = TRUE;
        check(PhxDcnBrightnessGet(&dev, &value) == STATUS_DEVICE_NOT_READY && !attempts[PWM_CNTL] &&
                  !value && !PhxDcnPwmModified(&display), "Get cannot wake an inherited blank");
        if (i == 0) failWrite = DCN(DPG0_CONTROL);
        if (i == 1) display.PwmWake = PhxPwmSuspendedBlank;
        if (i == 2) display.Unwound = TRUE;
        if (i == 3) display.HwAccessLost = TRUE;
        if (i == 4) dev.DisplayStart = BC250_DISPLAY_START_NO_POST;
        if (i == 5) VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = DCN(PANEL_PWRSEQ_BLON_MASK);
        if (i == 6) VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = DCN(PANEL_PWRSEQ_DONE_MASK);
        if (i == 7) VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = UINT32_MAX;
        if (i == 8) VALUE(PWRSEQ0_PANEL_PWRSEQ_CNTL) = DCN(PANEL_BLON_OVERRIDE_MASK);
        if (i == 9) registers[PWM_CNTL] = 0u;
        if (i == 10) registers[PWM_PERIOD] = 0u;
        if (i == 11) failRead = DCN(PWRSEQ0_PANEL_PWRSEQ_CNTL);
        if (i == 12) display.Initialized = FALSE;
        (void)visible(TRUE);
        check(!attempts[PWM_CNTL] &&
              display.PwmWake == (i == 1 ? PhxPwmSuspendedBlank : PhxPwmFirmwareBlank),
              "no implicit light without a verified active and visible panel");
    }
    setup_panel(normal, 0u);
    dev.SourceVisible = FALSE;
    dev.StartVisibilityPending = 1;
    check(!power(PowerDeviceD0) && !attempts[PWM_CNTL] && display.PwmWake != PhxPwmIdle,
          "D0 before OS visibility leaves the inherited blank alone");
    check(!visible(FALSE) && !attempts[PWM_CNTL], "no wake on hide");
    failWrite = PWM_CNTL;
    check(!visible(TRUE) && display.PwmWake != PhxPwmIdle && !active_duty() &&
              PhxDcnBrightnessGet(&dev, &value) == STATUS_DEVICE_NOT_READY,
          "a failed initial wake remains pending");
    check(!visible(TRUE) && display.PwmWake == PhxPwmIdle &&
              active_duty() == 1280u && !PhxDcnBrightnessGet(&dev, &value) && value == 0,
          "retry after a visible grant can wake a confirmed active panel");
    before = attempts[PWM_CNTL];
    check(!visible(TRUE) && attempts[PWM_CNTL] == before, "the first operation is not repeated");
    PhxDcnRestoreGopBacklight(&testKmd, &display, FALSE);
    check(registers[PWM_CNTL] == DCN(BL_PWM_EN_MASK) && !PhxDcnPwmModified(&display),
          "GOP handoff still restores the original blank");

    setup_panel(normal, 0u);
    VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = 0;
    check(!power(PowerDeviceD0) && !attempts[PWM_CNTL] && display.PwmWake != PhxPwmIdle,
          "missing sequence confirmation keeps the inherited blank");
    VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = ready;
    check(!power(PowerDeviceD0) && active_duty() == 1280u, "visible D0 retries the inherited blank");
    setup_panel(normal, 0u);
    registers[PWM_CNTL] |= 24320u;
    check(!visible(TRUE) && !attempts[PWM_CNTL] && display.CurrentBrightness == 38 && display.PwmWake == PhxPwmIdle,
          "firmware already restored a positive duty");
    setup_panel(normal, 0u);
    VALUE(PWRSEQ0_PANEL_PWRSEQ_CNTL) = DCN(PANEL_BLON_OVERRIDE_MASK) | DCN(PANEL_BLON_MASK);
    VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = DCN(PANEL_PWRSEQ_DONE_MASK);
    failRead = PWM_CNTL;
    readNumber = 2;
    check(!visible(TRUE) && display.PwmWake != PhxPwmIdle && active_duty() == 1280u &&
              PhxDcnBrightnessGet(&dev, &value) == STATUS_DEVICE_NOT_READY,
          "an unverified wake write cannot establish the active level");
    check(!visible(TRUE) && display.PwmWake == PhxPwmIdle && attempts[PWM_CNTL] == 2 &&
              !PhxDcnBrightnessGet(&dev, &value) && value == 0,
          "positive duty after a failed verification needs a complete retry");
    setup_panel(normal, 0u);
    dev.SourceVisible = FALSE;
    dev.StartVisibilityPending = 1u;
    check(!PhxDcnBrightnessSet(&dev, 38) && !attempts[PWM_CNTL] && display.PwmWake == PhxPwmApplyTarget &&
              !visible(TRUE) && active_duty() == 24320u,
          "a deferred explicit request wins over the inherited blank");
}

static void panel_controls(void)
{
    DXGK_BRIGHTNESS_CAPS caps;
    DXGK_BRIGHTNESS_STATE state = {1};
    DXGK_BACKLIGHT_INFO info;
    ULONG i, before, gop;
    UCHAR value = 0xffu;
    const ULONG normal = 0x000c0fa0u;

    for (i = 0; i < 7; ++i) {
        reset();
        target_panel();
        if (i == 0) dev.TargetProfile = FALSE;
        if (i == 1) display.EdidValid = FALSE;
        if (i == 2) --display.EdidBytes;
        if (i >= 3) display.Edid[8u + i - 3u] ^= 1u;
        PhxDcnSelectPanelBrightness(&dev, &display);
        check(display.PwmProfile == PhxPwmGeneric && !writes && !PhxDcnBrightnessSet(&dev, 0) && !active_duty() &&
                  !PhxDcnBrightnessGet(&dev, &value) && !value &&
                  !PhxDcnBrightnessGetCaps(&dev, &caps) && caps.SmoothBrightness &&
                  !PhxDcnBrightnessSetState(&dev, &state) && display.SmoothBrightness,
              "unmatched identity retains native conversion and capabilities");
    }
    for (i = 0; i < 5; ++i) {
        reset();
        target_panel();
        if (i == 0) display.GopBlPwmCntl = UINT32_MAX;
        if (i == 1) display.GopBlPwmCntl2 = UINT32_MAX;
        if (i == 2) display.GopBlPwmPeriodCntl = UINT32_MAX;
        if (i == 3) display.GopBlPwmPeriodCntl = 0x00031000u;
        if (i == 4) display.GopBlPwmCntl = 0;
        PhxDcnSelectPanelBrightness(&dev, &display);
        check(display.PwmProfile == PhxPwmUnavailable && !writes,
              "an unusable snapshot cannot enable the new policy");
    }
    setup_panel(normal, 1920u);
    gop = display.GopBlPwmCntl;
    check(display.CurrentBrightness == 2 && display.SavedBrightness == 2 && !writes,
          "decode an inherited positive duty in the low range");
    check(!PhxDcnBrightnessSet(&dev, 38) && active_duty() == 24320u, "native duty at 38");
    PhxDcnRestoreGopBacklight(&testKmd, &display, FALSE);
    check(registers[PWM_CNTL] == gop && !PhxDcnPwmModified(&display), "exact low raw handover");

    for (i = 0; i < 8; ++i) {
        setup_panel(normal, 24320u);
        if (i == 0 || i == 1) failRead = i ? PWM_CNTL : PWM_PERIOD;
        if (i == 2) registers[PWM_PERIOD] = UINT32_MAX;
        if (i == 3) registers[PWM_CNTL] = UINT32_MAX;
        if (i == 4) registers[PWM_CNTL] = 0u;
        if (i == 5) registers[PWM_CNTL] = DCN(BL_PWM_EN_MASK) | 15u;
        if (i == 6) registers[PWM_PERIOD] = 0x00031000u;
        if (i == 7) registers[PWM_CNTL] = DCN(BL_PWM_EN_MASK) | 65000u;
        value = 99u;
        check(!NT_SUCCESS(PhxDcnBrightnessGet(&dev, &value)) && !value && !writes &&
                  display.CurrentBrightness == 38 && display.SavedBrightness == 38,
              "failed, invalid or physically blank readings cannot replace the target");
        if (i == 2 || i == 3) {
            check(!NT_SUCCESS(PhxDcnBrightnessSet(&dev, 38)) && !writes,
                  "all-ones samples cannot become write templates");
        }
    }
    /* A second standby request must not overwrite the saved interrupt state. */
    for (i = 0; i < 2; ++i) {
        setup_panel(normal, 24320u);
        ULONG irq = DCN(OTG0_GLOBAL_SYNC_STATUS);
        timing_pair(PASSIVE_LEVEL, 12u);
        check(!PhoenixDcn314VsyncEnable(&dev, TRUE), "arm the real VSync callback");
        check(!power(PowerDeviceD3) && !display.VsyncArmed && display.MonitorSavedVsyncArmed,
              "save the armed interrupt before standby");
        check(!power(PowerDeviceD3) && display.MonitorSavedVsyncArmed, "keep the first saved request");
        display.HwAccessLost = (BOOLEAN)i;
        before = attempts[irq];
        check(!power(PowerDeviceD0) && !display.MonitorSavedVsyncArmed &&
                  display.VsyncArmed == 1u - i && attempts[irq] == before + 1u - i,
              "resume consumes the interrupt request exactly once unless hardware was lost");
        check(!power(PowerDeviceD0) && attempts[irq] == before + 1u - i,
              "no second interrupt request on repeated D0");
    }
    for (i = 0; i < 5; ++i) {
        setup_panel(normal, 24320u);
        check(!power(PowerDeviceD3) && !active_duty() && dev.DcnBlanked, "blank before failed wake");
        if (i == 0 || i == 1) {
            failRead = i ? PWM_CNTL : PWM_PERIOD;
            readNumber = reads[failRead] + 1u;
        }
        if (i == 2) {
            failWrite = DCN(DPG0_CONTROL);
            writeNumber = attempts[failWrite] + 1u;
        }
        if (i == 3) {
            dropWrite = PWM_CNTL;
            nthDrop = attempts[PWM_CNTL] + 1u;
        }
        if (i == 4) {
            corruptRead = PWM_CNTL;
            nthCorrupt = reads[PWM_CNTL] + 2u;
            corruptMask = UINT32_MAX ^ (DCN(BL_PWM_EN_MASK) | 24320u);
        }
        check(!power(PowerDeviceD0) && display.PwmWake != PhxPwmIdle && (i == 4 || !active_duty()),
              "power callback completion does not prove a successful PWM write");
        before = writes;
        check(PhxDcnBrightnessGet(&dev, &value) == STATUS_DEVICE_NOT_READY &&
                  PhxDcnBrightnessGetReduction(&dev, &info) == STATUS_DEVICE_NOT_READY &&
                  writes == before && display.SavedBrightness == 38,
              "do not claim a cached target after a failed resume");
        check(!(i % 2 ? visible(TRUE) : power(PowerDeviceD0)) && active_duty() == 24320u &&
                  display.PwmWake == PhxPwmIdle && !PhxDcnPwmStale(&display) &&
                  !PhxDcnBrightnessGet(&dev, &value) && value == 38,
              "retry on either visibility or D0 uses the original target");
    }
    setup_panel(normal, 24320u);
    failRead = PWM_CNTL;
    before = writes;
    {
        UCHAR bytes[101] = {0}, count = 0xffu;
        check(PhxDcnBrightnessGetPossible(&dev, sizeof(bytes), &count, bytes) == FAULT &&
                  !count && writes == before && display.SavedBrightness == 38,
              "unknown hardware capacity cannot publish a successful level list");
    }
    for (i = APC_LEVEL; i <= DISPATCH_LEVEL; ++i) {
        scanMock.irql = i;
        check(power(PowerDeviceD3) == STATUS_INVALID_DEVICE_STATE && !writes && !attempts[DCN(DPG0_CONTROL)] &&
                  !PhxDcnMonitorOff(&display), "no monitor operation above PASSIVE");
    }
    scanMock.irql = PASSIVE_LEVEL;
    dark_start();
}

static void firmware_resume(void)
{
    const ULONG normal = 0x000c0fa0u;
    const ULONG lit = DCN(BL_PWM_EN_MASK) | 24320u;
    ULONG i, before;
    UCHAR level;

    setup_panel(normal, 0u);
    check(!power(PowerDeviceD3) && display.PwmWake == PhxPwmSuspendedBlank &&
              display.PwmSource == PhxPwmVerified && !active_duty(), "confirmed standby zero");
    registers[PWM_CNTL] = lit;
    before = attempts[PWM_GROUP];
    check(!power(PowerDeviceD0) && registers[PWM_CNTL] == lit && attempts[PWM_GROUP] == before &&
              display.CurrentBrightness == 38 && display.SavedBrightness == 38 &&
              display.PwmWake == PhxPwmIdle && PhxDcnPwmModified(&display) &&
              !PhxDcnBrightnessGet(&dev, &level) && level == 38,
          "keep the confirmed firmware level after standby and retain the GOP obligation");
    check(!power(PowerDeviceD3) && !active_duty() && !power(PowerDeviceD0) && registers[PWM_CNTL] == lit,
          "the next resume uses the confirmed target");

    setup_panel(normal, 0u);
    dev.StartVisibilityPending = 1u;
    dev.SourceVisible = FALSE;
    check(!power(PowerDeviceD3), "standby during start");
    registers[PWM_CNTL] = lit;
    before = attempts[PWM_GROUP];
    check(!power(PowerDeviceD0) && display.PwmWake == PhxPwmFirmwareBlank &&
              !display.CurrentBrightness && !visible(TRUE) && display.CurrentBrightness == 38 &&
              registers[PWM_CNTL] == lit && attempts[PWM_GROUP] == before,
          "only a visible source may adopt a restored level");

    setup_panel(normal, 0u);
    check(!power(PowerDeviceD3) && !PhxDcnBrightnessSet(&dev, 0), "explicit standby request");
    registers[PWM_CNTL] = lit;
    check(!power(PowerDeviceD0) && active_duty() == 1280u && display.CurrentBrightness == 0,
          "an explicit request wins over firmware");

    setup_panel(normal, 0u);
    failRead = PWM_CNTL;
    readNumber = 2u;
    check(!power(PowerDeviceD3) && PhxDcnPwmStale(&display), "standby verification failed");
    registers[PWM_CNTL] = lit;
    check(!power(PowerDeviceD0) && active_duty() == 1280u && !PhxDcnPwmStale(&display),
          "unverified standby still requires a complete write");

    for (i = 0; i < 7u; ++i) {
        setup_panel(normal, 0u);
        check(!power(PowerDeviceD3), "standby before a bad firmware sample");
        registers[PWM_CNTL] = lit;
        before = attempts[PWM_GROUP];
        if (i == 0) VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = DCN(PANEL_PWRSEQ_DONE_MASK);
        if (i == 1) registers[PWM_GROUP] |= PWM_LOCK;
        if (i == 2) registers[PWM_GROUP] |= PWM_PENDING;
        if (i == 3) { failRead = PWM_CNTL; readNumber = reads[PWM_CNTL] + 2u; }
        if (i >= 4) {
            corruptRead = i == 4 ? PWM_PERIOD : PWM_CNTL;
            nthCorrupt = reads[corruptRead] + (i == 6 ? 1u : 2u);
            corruptMask = i == 4 ? 1u : 24320u;
        }
        check(!power(PowerDeviceD0) && display.PwmWake == PhxPwmFirmwareBlank &&
                  registers[PWM_CNTL] == lit && attempts[PWM_GROUP] == before &&
                  !display.SavedBrightness && PhxDcnBrightnessGet(&dev, &level) == STATUS_DEVICE_NOT_READY,
              "ambiguous firmware data cannot select or overwrite a target");
        VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = DCN(PANEL_PWRSEQ_DONE_MASK) | DCN(PANEL_PWRSEQ_BLON_MASK);
        registers[PWM_GROUP] &= ~(PWM_PENDING | PWM_LOCK);
        check(!visible(TRUE) && display.CurrentBrightness == 38 && attempts[PWM_GROUP] == before,
              "a later visible grant can confirm the firmware target");
    }

    reset();
    target_panel();
    display.Edid[10] ^= 1u;
    registers[PWM_CNTL] = display.GopBlPwmCntl = DCN(BL_PWM_EN_MASK);
    display.CurrentBrightness = display.SavedBrightness = 0u;
    PhxDcnSelectPanelBrightness(&dev, &display);
    check(display.PwmProfile == PhxPwmGeneric && !power(PowerDeviceD3), "other panel standby");
    registers[PWM_CNTL] = lit;
    check(!power(PowerDeviceD0) && !active_duty() && !display.CurrentBrightness,
          "the generic path still restores its own zero");
}

static void suspended_panel(void)
{
    ULONG before;
    setup_panel(0x000c0fa0u, 0u);
    VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = 0u;
    check(!power(PowerDeviceD3) && !power(PowerDeviceD3) && display.PwmWake == PhxPwmSuspendedBlank,
          "repeated standby preserves the firmware blank");
    before = writes;
    dev.CommitBlankPending = 1;
    scanMock.irql = DISPATCH_LEVEL;
    PhoenixDcn314CommitBlankLift(&dev);
    scanMock.irql = PASSIVE_LEVEL;
    run_panel();
    check(writes == before && dev.DcnBlanked && display.Blanked,
          "a commit during standby cannot unblank the monitor");
    check(!power(PowerDeviceD0) && display.PwmWake == PhxPwmFirmwareBlank && !active_duty(),
          "D0 still needs panel confirmation after repeated standby");

    setup_panel(0x000c0fa0u, 24320u);
    display.HwAccessLost = TRUE;
    check(!power(PowerDeviceD3) && !readCount && !writes,
          "standby with lost hardware must not attempt DPG or PWM access");
}

static void restore_panel(BOOLEAN serialized)
{
    display.Admitted = FALSE; /* RestoreCore closes flip admission before handoff. */
    verifyPanelLock = !serialized;
    scanMock.irql = serialized ? DISPATCH_LEVEL : PASSIVE_LEVEL;
    PhxDcnRestoreGopBacklight(&testKmd, &display, serialized);
    scanMock.irql = PASSIVE_LEVEL;
    verifyPanelLock = 1u;
    check(!display.BacklightLock && !unlockedPwm && !(registers[PWM_GROUP] & PWM_LOCK),
          "handoff balances both locks");
}

static void restore_panel_timing(void)
{
    ULONG i;
    UCHAR count, values[101];

    setup_panel(4000u, 1520u);
    check(!power(PowerDeviceD3), "suspend with the firmware period");
    registers[PWM_PERIOD] = 100u;
    check(!power(PowerDeviceD0) && active_duty() == 38u, "resume on a shorter live period");
    check(!power(PowerDeviceD3) && !PhxDcnBrightnessGetPossible(&dev, 101, &count, values) &&
              count == 99 && !power(PowerDeviceD0) && active_duty() == 38u,
          "the next standby keeps the new scale");
    restore_panel(FALSE);
    check(registers[PWM_PERIOD] == 4000u && active_duty() == 1520u && display.PwmSource == PhxPwmOriginal,
          "restore the original period before its duty after a shorter live period");

    for (i = 0; i < 5u; ++i) {
        setup_panel(4000u, 1520u);
        check(!PhxDcnBrightnessSet(&dev, 70), "change brightness before handoff");
        if (i == 0) registers[PWM_PERIOD] = 6400u;
        if (i == 1) registers[PWM_PERIOD] |= 12u << DCN(BL_PWM_PERIOD_BITCNT_SHIFT);
        if (i == 2) registers[PWM_CNTL2] ^= 1u;
        if (i == 3) registers[PWM_PERIOD] = 0u;
        if (i == 4) {
            registers[PWM_PERIOD] |= ~(DCN(BL_PWM_PERIOD_MASK) | DCN(BL_PWM_PERIOD_BITCNT_MASK));
            registers[PWM_CNTL2] |= ~DCN(BL_PWM_CNTL2_FIELDS_MASK);
        }
        restore_panel((BOOLEAN)(i & 1u));
        check(display.PwmSource == PhxPwmOriginal && registers[PWM_CNTL] == display.GopBlPwmCntl &&
                  !display.BacklightRestorePending, "restore the original duty");
        if (i == 4) {
            check(!attempts[PWM_CNTL2] && !attempts[PWM_PERIOD],
                  "differences outside the timing masks need no timing writes");
        } else {
            check(registers[PWM_PERIOD] == display.GopBlPwmPeriodCntl &&
                      registers[PWM_CNTL2] == display.GopBlPwmCntl2 && attempts[PWM_CNTL2] == 1u &&
                      attempts[PWM_PERIOD] == 1u && last[PWM_CNTL2] < last[PWM_PERIOD] &&
                      last[PWM_PERIOD] < last[PWM_CNTL], "restore timing before replaying the GOP duty");
        }
    }
}

static void restore_panel_errors(void)
{
    ULONG i, before, periodReads, controlReads;
    for (i = 0; i < 4u; ++i) {
        ULONG reg = (i & 1u) ? PWM_PERIOD : PWM_CNTL2;
        setup_panel(4000u, 1520u);
        check(!PhxDcnBrightnessSet(&dev, 70), "change brightness before a timing fault");
        before = writes;
        if (i < 2u) {
            failRead = reg;
            readNumber = reads[reg] + 1u;
        } else {
            registers[reg] = UINT32_MAX;
        }
        restore_panel((BOOLEAN)(i & 1u));
        check(writes == before && PhxDcnPwmModified(&display) && display.CurrentBrightness == 70,
              "unknown timing prevents any handoff write and keeps the restore request");
        registers[reg] = reg == PWM_PERIOD ? display.GopBlPwmPeriodCntl : display.GopBlPwmCntl2;
        restore_panel(FALSE);
        check(display.PwmSource == PhxPwmOriginal && active_duty() == 1520u,
              "a fresh timing sample permits a retry");
    }

    setup_panel(4000u, 1520u);
    check(!PhxDcnBrightnessSet(&dev, 70), "change brightness before a partial restore");
    registers[PWM_PERIOD] = 100u;
    failWrite = PWM_CNTL;
    writeNumber = attempts[PWM_CNTL] + 1u;
    restore_panel(FALSE);
    check(display.BacklightRestorePending && PhxDcnPwmModified(&display) &&
              registers[PWM_PERIOD] == 4000u, "failed duty leaves the timing transaction pending");
    periodReads = reads[PWM_PERIOD];
    controlReads = reads[PWM_CNTL2];
    restore_panel(TRUE);
    check(attempts[PWM_CNTL2] == 2u && attempts[PWM_PERIOD] == 2u &&
              reads[PWM_CNTL2] == controlReads + 1u && reads[PWM_PERIOD] == periodReads + 1u &&
              display.PwmSource == PhxPwmOriginal && !display.BacklightRestorePending && active_duty() == 1520u,
          "retry the complete pending transaction with verification only");
}

static void short_periods(void)
{
    static const ULONG counts[] = {1, 2, 7, 37, 99, 100, 101, 102, 128, 162, 175, 187, 188, 4000};
    ULONG n, j, i, prev, distinct, expected, before;
    UCHAR values[103], count, v;
    for (j = 0; j < sizeof(counts) / sizeof(counts[0]); ++j) {
        n = counts[j];
        setup_panel(n, Bc250PhxDcn314PwmLevelToDuty(38u, n, 0u));
        check(!PhxDcnBrightnessSet(&dev, 38), "a short period cannot reject an active setting");
        expected = active_duty();
        if (n == 100 || n == 128) {
            check(expected == (n == 100 ? 38u : 49u), "retain the native 38 duty at 100 and 128");
        }
        check(!power(PowerDeviceD3) && !active_duty() &&
                  !power(PowerDeviceD0) && !dev.DcnBlanked && active_duty() == expected &&
                  !PhxDcnBrightnessGet(&dev, &v) && v == 38, "complete D3/D0 restores a real 38 duty");
        prev = distinct = 0u;
        for (i = 0u; i <= 100u; ++i) {
            check(!PhxDcnBrightnessSet(&dev, (UCHAR)i) && active_duty() > 0u && active_duty() <= n &&
                      active_duty() >= prev && !PhxDcnBrightnessGet(&dev, &v) && v == i,
                  "all requests remain available and a matching sample keeps the requested level");
            if (active_duty() != prev) ++distinct;
            prev = active_duty();
        }
        check((n < 102u || distinct == 101u) && (n != 100u || distinct == 99u) && prev == n,
              "compute the number of real, distinct settings");
        memset(values, 0xa5, sizeof(values));
        check(PhxDcnBrightnessGetPossible(&dev, distinct - 1u, &count, values + 1) == STATUS_BUFFER_TOO_SMALL &&
                  !count, "short table refuses partial copies");
        for (i = 0; i < sizeof(values) && values[i] == 0xa5u; ++i) {}
        check(i == sizeof(values), "short table error preserves every byte");
        check(!PhxDcnBrightnessGetPossible(&dev, distinct, &count, values + 1) && count == distinct &&
                  values[0] == 0xa5u && values[count + 1u] == 0xa5u && values[count] == 100u &&
                  (count == 1 || values[1] == 0), "advertise only real steps");
        prev = 0u;
        for (i = 1; i <= count; ++i) {
            check((i == 1 || values[i] > values[i-1]) && !PhxDcnBrightnessSet(&dev, values[i]) &&
                      active_duty() > prev && !PhxDcnBrightnessGet(&dev, &v) && v == values[i],
                  "each enumerated level adds a distinct positive duty");
            prev = active_duty();
        }
        check(!power(PowerDeviceD3) && !active_duty(), "short-period standby");
        before = readCount;
        check(!PhxDcnBrightnessGetPossible(&dev, distinct, &count, values + 1) &&
                  count == distinct && readCount == before, "standby enumeration uses the last known scale");
        check(!PhxDcnBrightnessSet(&dev, 0) && !active_duty() && !power(PowerDeviceD0) &&
                  active_duty() > 0 && !PhxDcnBrightnessGet(&dev, &v) && !v, "standby zero restores above blank");
    }
    setup_panel(4000u, 1520u);
    check(!power(PowerDeviceD3) && !active_duty(), "period change while asleep");
    registers[PWM_PERIOD] = 100u;
    check(!power(PowerDeviceD0) && active_duty() == 38u &&
              !PhxDcnBrightnessGetPossible(&dev, 101, &count, values) && count == 99,
          "D0 rechecks the shorter live period");
    registers[PWM_PERIOD] = 128u;
    check(!PhxDcnBrightnessGetPossible(&dev, 101, &count, values) && count == 101 &&
              !PhxDcnBrightnessGet(&dev, &v) && v == 30, "changed live scale invalidates a mismatched request");
    registers[PWM_PERIOD] = 0x00031000u;
    check(!NT_SUCCESS(PhxDcnBrightnessGetPossible(&dev, 101, &count, values)) && !count,
          "a masked-out period has no usable table");
    setup_panel(100u, 38u);
    check(!PhxDcnBrightnessSet(&dev, 1) && active_duty() == 2 &&
              !PhxDcnBrightnessGet(&dev, &v) && v == 1, "preserve a quantized request");
    registers[PWM_CNTL] = DCN(BL_PWM_EN_MASK) | 17u;
    check(!PhxDcnBrightnessGet(&dev, &v) && v == 17, "a different measured duty wins over a logical alias");
    registers[PWM_PERIOD] = 0u;
    check(!PhxDcnBrightnessSet(&dev, 0) && active_duty() == 2 && registers[PWM_PERIOD] == 100u,
          "validated saved period restores after timing loss");
}

/* Exercise commit blank lift at a level at which a fast mutex is illegal.
 * SourceVisible is published by the display caller after the OS grant. */
static void lift_first_plane(void)
{
    ULONG dutyWrites = attempts[PWM_CNTL];
    scanMock.irql = DISPATCH_LEVEL;
    PhoenixDcn314CommitBlankLift(&dev);
    scanMock.irql = PASSIVE_LEVEL;
    check(dev.CommitBlankPending && dev.DcnBlanked && display.Blanked && panelPending &&
              attempts[PWM_CNTL] == dutyWrites && !display.BacklightLock,
          "first plane only posts a passive confirmation");
    run_panel();
    check(!dev.CommitBlankPending && !dev.DcnBlanked && !display.Blanked,
          "the passive confirmation releases the hold");
}

static void panel_transitions(void)
{
    const ULONG normal = 0x000c0fa0u;
    UCHAR level = 0xffu;
    ULONG i, before;
    NTSTATUS status;

    setup_panel(normal, 24320u);
    check(!PhoenixDcn314SetVisibility(&dev, FALSE) && dev.SourceVisible &&
              dev.DcnBlanked && display.Blanked, "internal DPG blank keeps OS visibility");
    dev.CommitBlankPending = 1u;
    status = PhxDcnBrightnessSet(&dev, 70);
    check(status == STATUS_DEVICE_NOT_READY && display.SavedBrightness == 38 &&
              display.PwmWake == PhxPwmIdle && !attempts[PWM_CNTL], "refuse Set during internal blank");
    lift_first_plane();
    check(!PhxDcnBrightnessGet(&dev, &level) && level == 38 && active_duty() == 24320u &&
              !attempts[PWM_CNTL], "no second grant needed to read the old level after first plane");
    check(!PhxDcnBrightnessSet(&dev, 70) && !PhxDcnBrightnessGet(&dev, &level) && level == 70 &&
              active_duty() == 44800u, "a Set after the first plane writes immediately");

    setup_panel(normal, 24320u);
    check(!visible(FALSE) && !PhoenixDcn314SetSourceVisibility(&dev, TRUE) &&
              !dev.SourceVisible && !dev.DcnBlanked, "OS grant before visibility publication");
    status = PhxDcnBrightnessSet(&dev, 70);
    dev.SourceVisible = TRUE;
    check(status == STATUS_DEVICE_NOT_READY && display.PwmWake == PhxPwmIdle &&
              !attempts[PWM_CNTL] && !PhxDcnBrightnessGet(&dev, &level) && level == 38,
          "a Set between grant and publication cannot get stranded");
    check(!PhxDcnBrightnessSet(&dev, 70) && active_duty() == 44800u,
          "a Set after publication succeeds without another grant");

    for (i = 0u; i < 5u; ++i) {
        setup_panel(normal, 24320u);
        if (i == 0) dev.DcnBlanked = TRUE;
        if (i == 1) display.Blanked = TRUE;
        if (i == 2) dev.CommitBlankPending = 1;
        if (i == 3) check(!visible(FALSE), "OS source hidden during D0");
        if (i == 4) {
            dev.DisplayStart = BC250_DISPLAY_START_NO_POST;
            dev.StartVisibilityPending = 1u;
        }
        check(PhxDcnBrightnessSet(&dev, 70) == STATUS_DEVICE_NOT_READY && !attempts[PWM_CNTL] &&
                  display.CurrentBrightness == 38 && display.SavedBrightness == 38 &&
                  display.PwmWake == PhxPwmIdle && !PhxDcnPwmStale(&display),
              "an incomplete transition cannot accept a deferred D0 request");
    }

    setup_panel(normal, 24320u);
    dev.SourceVisible = FALSE;
    dev.StartVisibilityPending = 1u;
    check(!PhxDcnBrightnessSet(&dev, 27) && !PhxDcnBrightnessSet(&dev, 70) &&
              !attempts[PWM_CNTL] && display.PwmWake != PhxPwmIdle && display.SavedBrightness == 70,
          "the startup hold retains the most recent request");
    check(!visible(TRUE) && attempts[PWM_CNTL] == 1 && active_duty() == 44800u &&
              display.PwmWake == PhxPwmIdle, "first OS grant consumes the startup request");
    check(!power(PowerDeviceD3) && !PhxDcnBrightnessSet(&dev, 0) && !PhxDcnBrightnessSet(&dev, 38) &&
              !active_duty() && !power(PowerDeviceD0) && active_duty() == 24320u,
          "deferred D3 requests still survive the D0 transition");

    for (i = 0; i < 9u; ++i) {
        setup_panel(normal, 24320u);
        if (i == 0) failRead = PWM_PERIOD;
        if (i == 1) failRead = PWM_CNTL;
        if (i == 2) failRead = PWM_GROUP;
        if (i == 3) failWrite = PWM_GROUP;
        if (i == 4) {
            failRead = PWM_GROUP;
            readNumber = 2u;
        }
        if (i == 5) failWrite = PWM_CNTL;
        if (i == 6) {
            corruptRead = PWM_CNTL;
            corruptMask = UINT32_MAX ^ registers[PWM_CNTL];
        }
        if (i == 7) registers[PWM_GROUP] = PWM_LOCK;
        if (i == 8) priorPending = 2000u;
        status = PhxDcnBrightnessSet(&dev, 70);
        check(!NT_SUCCESS(status) && active_duty() == 24320u && !PhxDcnPwmModified(&display) &&
                  !PhxDcnPwmStale(&display) && display.PwmWake == PhxPwmIdle &&
                  display.SavedBrightness == 38 && !display.BacklightLock,
              "failure before a PWM change keeps a trusted measurement readable");
        before = reads[PWM_PERIOD];
        registers[PWM_GROUP] = 0;
        priorPending = 0;
        check(!PhxDcnBrightnessGet(&dev, &level) && level == 38 && reads[PWM_PERIOD] == before + 1 &&
                  !visible(TRUE) && !PhxDcnBrightnessGet(&dev, &level) && level == 38 &&
                  reads[PWM_PERIOD] == before + 2 && !PhxDcnPwmModified(&display),
              "fresh Get reaches hardware immediately after preflight failure");
    }

    for (i = 0; i < 5u; ++i) {
        setup_panel(normal, 24320u);
        if (i == 0) {
            failRead = PWM_CNTL;
            readNumber = 2u;
        }
        if (i == 1) dropWrite = PWM_CNTL;
        if (i == 2) {
            registers[PWM_PERIOD] = 0u;
            failWrite = PWM_PERIOD;
        }
        if (i == 3) {
            failRead = PWM_GROUP;
            readNumber = 3u;
        }
        if (i == 4) {
            corruptRead = PWM_CNTL;
            nthCorrupt = 2u;
            corruptMask = 1u;
        }
        check(!NT_SUCCESS(PhxDcnBrightnessSet(&dev, 70)) && PhxDcnPwmModified(&display) &&
                  PhxDcnPwmStale(&display) && display.PwmWake != PhxPwmIdle &&
                  display.CurrentBrightness == 38 && display.SavedBrightness == 38,
              "unverified writes mark the prior target for retry");
        before = reads[PWM_PERIOD];
        check(PhxDcnBrightnessGet(&dev, &level) == STATUS_DEVICE_NOT_READY && reads[PWM_PERIOD] == before,
              "do not trust a failed hardware update");
        failRead = PWM_PERIOD;
        readNumber = reads[PWM_PERIOD] + 1u;
        check(!NT_SUCCESS(PhxDcnBrightnessSet(&dev, 65)) && PhxDcnPwmStale(&display) &&
                  display.PwmWake != PhxPwmIdle && display.SavedBrightness == 38,
              "a failed preflight cannot clear earlier uncertainty");
        check(!visible(TRUE) && active_duty() == 24320u && !PhxDcnPwmStale(&display) &&
                  display.PwmWake == PhxPwmIdle && !PhxDcnBrightnessGet(&dev, &level) && level == 38,
              "visibility retries the last verified request after an unverified Set");
    }

    setup_panel(normal, 24320u);
    check(!power(PowerDeviceD3), "successful D3 before failed restore preflight");
    failRead = PWM_PERIOD;
    readNumber = reads[PWM_PERIOD] + 1u;
    check(!power(PowerDeviceD0) && display.PwmWake != PhxPwmIdle && !PhxDcnPwmStale(&display) &&
              PhxDcnBrightnessGet(&dev, &level) == STATUS_DEVICE_NOT_READY && !active_duty(),
          "D0 remains pending independently of write uncertainty");
    check(!visible(TRUE) && display.PwmWake == PhxPwmIdle && active_duty() == 24320u,
          "visible retry after failed D0 preflight");

    /* Readiness is an extra guard on implicit recovery. An explicit user
     * request selects a duty without changing panel power or the sequencer. */
    setup_panel(normal, 0u);
    VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = 0;
    check(!visible(TRUE) && display.PwmWake == PhxPwmFirmwareBlank && !attempts[PWM_CNTL] &&
              !PhxDcnBrightnessSet(&dev, 70) && active_duty() == 44800u &&
              !attempts[DCN(PWRSEQ0_PANEL_PWRSEQ_CNTL)], "explicit request after guarded inherited zero");
    setup_panel(normal, 0u);
    VALUE(PWRSEQ0_PANEL_PWRSEQ_STATE) = 0;
    dev.StartVisibilityPending = 1;
    dev.SourceVisible = FALSE;
    check(!PhxDcnBrightnessSet(&dev, 70) && !attempts[PWM_CNTL] && !visible(TRUE) &&
              active_duty() == 44800u && !attempts[DCN(PWRSEQ0_PANEL_PWRSEQ_CNTL)],
          "deferred explicit request supersedes implicit recovery");
    setup_panel(normal, 24320u);
    dev.PhysicalDeviceObject = NULL;
    check(PhxDcnBrightnessSet(&dev, 70) == STATUS_DEVICE_NOT_READY && !writes, "invalid brightness owner");
    dev.PhysicalDeviceObject = &dev;
    scanMock.irql = APC_LEVEL;
    check(PhxDcnBrightnessSet(&dev, 70) == STATUS_INVALID_DEVICE_STATE && !writes,
          "brightness callback above PASSIVE");
    scanMock.irql = PASSIVE_LEVEL;
}

static void brightness_contract(UCHAR initial, ULONG period, ULONG mode, ULONG fullScale)
{
    DXGK_BRIGHTNESS_INTERFACE a;
    DXGK_BRIGHTNESS_INTERFACE_2 b;
    DXGK_BRIGHTNESS_CAPS caps;
    DXGK_BRIGHTNESS_STATE state = {0};
    QUERY_INTERFACE qa = {&GUID_DEVINTERFACE_BRIGHTNESS, 1u, sizeof(a), &a};
    QUERY_INTERFACE qb = {&GUID_DEVINTERFACE_BRIGHTNESS_2, 2u, sizeof(b), &b};
    UCHAR value = 0xffu;
    ULONG i, before, duty[101];
    NTSTATUS sa, sb;

    reset();
    display.GopBlPwmPeriodCntl = registers[PWM_PERIOD] = period;
    display.GopBlPwmCntl = registers[PWM_CNTL] = DCN(BL_PWM_EN_MASK) | mode |
        Bc250PhxDcn314PwmLevelToDuty(initial, period, mode);
    display.CurrentBrightness = display.SavedBrightness = initial;
    target_panel();
    PhxDcnSelectPanelBrightness(&dev, &display);
    check(display.PwmProfile == PhxPwmLen0001 && display.CurrentBrightness == initial && !writes,
          "select minimum from the target identity without altering the GOP");
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    sa = PhoenixDcn314QueryBrightnessInterface(&dev, &qa);
    sb = PhoenixDcn314QueryBrightnessInterface(&dev, &qb);
    if (sa || sb || !a.GetPossibleBrightness || !b.GetPossibleBrightness ||
        !a.GetBrightness || !b.GetBrightness || !a.SetBrightness || !b.SetBrightness ||
        !b.GetBrightnessCaps || !b.SetBrightnessState || !a.InterfaceDereference || !b.InterfaceDereference) {
        check(0, "both brightness interfaces are usable");
        return;
    }
    check(a.Version == 1u && b.Version == 2u && a.Context == &dev && b.Context == &dev,
          "query binds each interface to this adapter");
    short_levels(a.GetPossibleBrightness, a.Context);
    short_levels(b.GetPossibleBrightness, b.Context);
    possible(a.GetPossibleBrightness, a.Context, LEVEL_BYTES);
    possible(b.GetPossibleBrightness, b.Context, 255u);
    check(b.GetBrightnessCaps(b.Context, &caps) == 0 && !caps.SmoothBrightness,
          "direct PWM does not advertise an unimplemented ramp");
    check(b.SetBrightnessState(b.Context, &state) == 0,
          "smooth transitions disabled");
    state.SmoothBrightness = 1;
    check(b.SetBrightnessState(b.Context, &state) == STATUS_NOT_SUPPORTED && !writes,
          "explicit smoothing request is unsupported");
    for (i = 0; i <= 100; ++i) {
        check(a.SetBrightness(a.Context, (UCHAR)i) == 0, "set logical level on v1");
        duty[i] = active_duty();
        check((registers[PWM_CNTL] & DCN(BL_PWM_EN_MASK)) && duty[i] > 0 && duty[i] <= fullScale &&
                  (!i || duty[i] > duty[i - 1]), "D0 duties are positive and strictly increasing");
        before = writes;
        check(b.GetBrightness(b.Context, &value) == 0 && value == i &&
                  a.GetBrightness(a.Context, &value) == 0 && value == i &&
                  display.CurrentBrightness == i && display.SavedBrightness == i &&
                  writes == before && active_duty() == duty[i], "repeated Get has no drift");
    }
    check(duty[100] == fullScale, "maximum uses the full period");
    check(duty[0] == Bc250PhxDcn314PwmLevelToDuty(2u, period, mode), "logical zero uses the panel minimum");
    for (i = 4; i <= 100; ++i) {
        check(duty[i] == Bc250PhxDcn314PwmLevelToDuty(i, period, mode), "native duty from level 4 up");
    }
    for (i = 101; i-- > 0;) {
        check(b.SetBrightness(b.Context, (UCHAR)i) == 0 && active_duty() == duty[i] &&
                  a.GetBrightness(a.Context, &value) == 0 && value == i, "v2 reverse sweep matches v1");
    }
    before = writes;
    check(a.SetBrightness(a.Context, 101) == STATUS_INVALID_PARAMETER &&
              b.SetBrightness(b.Context, 255) == STATUS_INVALID_PARAMETER &&
              writes == before && active_duty() == duty[0], "reject out-of-range levels");
    registers[PWM_CNTL] = DCN(BL_PWM_EN_MASK) | mode | duty[38];
    check(b.GetBrightness(b.Context, &value) == 0 && value == 38 && display.SavedBrightness == 38,
          "Get samples a real duty change after logical zero");
    possible(a.GetPossibleBrightness, a.Context, 255u);

    for (i = 0; i < 2; ++i) {
        UCHAR target = i ? 38u : 0u;
        UCHAR prior = i ? 0u : 38u;
        check(!power(PowerDeviceD3) && display.SavedBrightness == prior &&
                  PhxDcnMonitorOff(&display) && active_duty() == 0, "D3 always blanks the panel");
        before = writes;
        check(b.SetBrightness(b.Context, target) == 0 && a.GetBrightness(a.Context, &value) == 0 &&
                  value == target && writes == before && active_duty() == 0, "defer a request during D3");
        possible(b.GetPossibleBrightness, b.Context, LEVEL_BYTES);
        check(!power(PowerDeviceD0) && display.SavedBrightness == target &&
                  !PhxDcnMonitorOff(&display) && !PhxDcnPwmStale(&display) && !display.BacklightLock,
              "D0 finishes the restore");
        check(active_duty() != 0 && active_duty() == duty[target], "D0 relights even at logical zero");
        check(b.GetBrightness(b.Context, &value) == 0 && value == target &&
                  display.CurrentBrightness == target && display.SavedBrightness == target,
              "Get preserves the restored logical request");
    }
    possible(b.GetPossibleBrightness, b.Context, 255u);
    a.InterfaceDereference(a.Context);
    b.InterfaceDereference(b.Context);
}

static void resume(void)
{
    UCHAR value = 0;
    reset();
    priorPending = 3u;
    check(level(48) == 0 && stalls == 3u * PHX_DCN_POLL_STEP_US && !unlockedPwm,
          "pending standby update completes before resume");
    reset();
    priorPending = 3u;
    lockPending = 2000u;
    check(level(48) == STATUS_IO_TIMEOUT && stalls == PHX_DCN_BL_LOCK_POLL_MAX_US,
          "one timeout budget for a previous update and the new one");

    reset();
    check(PhxDcnMonitorBacklight(&dev, &testKmd, &display, TRUE) == 48 &&
              PhxDcnMonitorOff(&display) && !(registers[PWM_CNTL] & DCN(BL_ACTIVE_INT_FRAC_CNT_MASK)),
          "blank before resume");
    check(PhxDcnBrightnessSet(&dev, 63) == 0 && attempts[PWM_CNTL] == 1u &&
              PhxDcnBrightnessGet(&dev, &value) == 0 && value == 63,
          "save new level while off");
    failRead = PWM_PERIOD;
    readNumber = reads[PWM_PERIOD] + 1u;
    check(PhxDcnMonitorBacklight(&dev, &testKmd, &display, FALSE) == 63 &&
              PhxDcnPwmStale(&display) && !PhxDcnMonitorOff(&display),
          "resume read fails");
    check(PhxDcnBrightnessGet(&dev, &value) == 0 && value == 63 && display.SavedBrightness == 63,
          "a failed resume cannot replace the saved level with the blank duty");
    check(PhxDcnMonitorBacklight(&dev, &testKmd, &display, FALSE) == 63 &&
              (registers[PWM_CNTL] & DCN(BL_ACTIVE_INT_FRAC_CNT_MASK)) != 0,
          "resume retries the saved level");
    registers[PWM_CNTL] = display.GopBlPwmCntl;
    check(PhxDcnBrightnessGet(&dev, &value) == 0 && value == 48 && !display.BacklightLock,
          "successful resume enables hardware readings again");

    reset();
    check(level(72) == 0 && PhxDcnPwmModified(&display), "duty differs before stop");
    failWrite = PWM_CNTL;
    writeNumber = attempts[PWM_CNTL] + 1u;
    {
        unsigned before = logs;
        scanMock.capturePanelLog = 1u;
        check(PhxDcnRestoreGopBacklight(&testKmd, &display, FALSE) == FAULT &&
                  logs == before + 1u && !testKmd.PendingSerializedPwmError &&
                  !strcmp(scanMock.panelLog, "phx-dcn314: GOP PWM restore failed 0xFFFFFFF9"),
              "normal stop logs the exact PWM failure once");
        scanMock.capturePanelLog = 0u;
    }
    check(PhxDcnPwmModified(&display) && !display.BacklightLock, "failed stop keeps the restore request");
    PhxDcnRestoreGopBacklight(&testKmd, &display, TRUE);
    check(!PhxDcnPwmModified(&display) && registers[PWM_CNTL] == display.GopBlPwmCntl &&
              display.CurrentBrightness == 48, "serialized stop restores GOP brightness");
}

static void rollback_setup(void)
{
    BOOLEAN changed = FALSE;
    capture();
    if (run_reset(&changed) || !changed) abort();
}

/* Collect the actual payload written during a complete restore. The master
 * request and the three global control words have separate lock tests. */
static void rollback_fields(void)
{
    ULONG regs[64];
    ULONG n = 0u, reg, i;

    rollback_setup();
    memset(attempts, 0, sizeof(attempts));
    if (rollback()) abort();
    for (reg = 0u; reg < NREG; ++reg) {
        if (!attempts[reg] || reg == OTG_MASTER || reg == DCN(OTG0_GLOBAL_CONTROL0) ||
            reg == DCN(OTG0_GLOBAL_CONTROL1) || reg == DCN(OTG0_GLOBAL_CONTROL2)) continue;
        if (n == sizeof(regs) / sizeof(regs[0])) abort();
        regs[n++] = reg;
    }
    check(n == 60u, "cover each register restored by a scaled handover");
    for (i = 0u; i < n; ++i) {
        BOOLEAN modified = FALSE;
        ULONG saved, bit = 1u;
        reg = regs[i];
        if (reg == DCN(HUBPRET0_HUBPRET_CONTROL)) bit = 0x10u;
        if (reg == DCN(HUBP0_HUBPREQ_DEBUG_DB)) bit = DCN(HUBPREQ_DEBUG_DB_DISABLE_DV);
        if (reg == DCN(HUBP0_DCHUBP_CNTL)) bit = DCN(DCHUBP_CNTL_VREADY_AFTER_VSYNC);
        if (reg == SURFACE) bit = 8u;

        capture();
        saved = registers[reg];
        freezeFrame = 1u;
        check(run_reset(&modified) == STATUS_IO_TIMEOUT && modified, "rolled back after a frame timeout");
        freezeFrame = 0u;
        /* The mock generally starts at zero. Force a difference even when
         * the real write happened to have the same value as the snapshot. */
        if (reg != PITCH_REG && reg != DCN(HUBP0_PRI_VIEWPORT_DIMENSION) && reg != DCN(DSCL0_SCL_MODE))
            registers[reg] = saved ^ bit;
        dropWrite = reg;
        nthDrop = attempts[reg] + 1u;
        check(rollback() == STATUS_DEVICE_DATA_ERROR && attempts[reg] == nthDrop &&
                  registers[reg] != saved && !registers[OTG_MASTER] && !unlockedOtg,
              "reject a dropped payload restore after releasing the master");

        rollback_setup();
        failRead = reg;
        readNumber = reads[reg] + 1u;
        check(rollback() == FAULT && !registers[OTG_MASTER], "propagate each failed payload read");

        rollback_setup();
        failWrite = reg;
        writeNumber = attempts[reg] + 1u;
        check(rollback() == FAULT && !registers[OTG_MASTER], "release the master after each write error");

        rollback_setup();
        corruptRead = reg;
        nthCorrupt = reads[reg] + 1u;
        corruptMask = UINT32_MAX ^ saved;
        check(rollback() == STATUS_DEVICE_DATA_ERROR, "do not accept an absent register aperture");

        /* Most fields have the same default value. Change just one saved
         * field so a verifier bound to its neighbour cannot pass silently. */
        reset();
        registers[reg] ^= bit;
        saved = registers[reg];
        if (take() || run_reset(&modified)) abort();
        check(!rollback() && registers[reg] == saved, "match the correct snapshot member");
    }
}

static void rollback_latch(void)
{
    static const struct { ULONG reg, bits; } invalid[] = {
        {DCN(OTG0_CONTROL), DCN(OTG_CONTROL_MASTER_EN_MASK)},
        {DCN(OTG0_DOUBLE_BUFFER_CONTROL), DCN(OTG_DBUF_UPDATE_PENDING_MASK)},
        {DCN(DSCL0_DSCL_UPDATE), DCN(DSCL_UPDATE_PENDING_MASK)},
        {DCN(HUBPREQ0_FLIP_CONTROL), DCN(FLIP_CONTROL_FLIP_PENDING)},
        {DCN(HUBPREQ0_FLIP_CONTROL), DCN(FLIP_CONTROL_UPDATE_LOCK)},
        {DCN(ODM0_OPTC_INPUT_GLOBAL_CONTROL), DCN(OPTC_UNDERFLOW_OCCURRED_CURRENT)},
        {DCN(ODM0_OPTC_INPUT_GLOBAL_CONTROL), DCN(OPTC_UNDERFLOW_OCCURRED_STATUS)},
        {DCN(HUBP0_DCHUBP_CNTL), DCN(DCHUBP_CNTL_UNDERFLOW_STATUS_MASK)},
        {DCN(HUBP0_DCHUBP_CNTL), DCN(DCHUBP_CNTL_SEG_ALLOC_ERR_STATUS)},
        {OTG_MASTER, DCN(OTG_MASTER_LOCK_STATUS_MASK)}
    };
    static const struct { ULONG reg, bits; } ignored[] = {
        {PITCH_REG, 0x80008000u}, {SURFACE, 0xa0000080u},
        {DCN(HUBP0_PRI_VIEWPORT_DIMENSION), 0x80008000u},
        {DCN(DSCL0_SCL_MODE), 0x00001000u}, {DCN(DSCL0_LB_MEMORY_CTRL), 0x7f7f0000u},
        {DCN(HUBP0_DCHUBP_CNTL), 0x800f0002u}, {DCN(HUBPREQ0_DCN_DMDATA_VM_CNTL), 0x800f0000u},
        {DCN(HUBPRET0_HUBPRET_CONTROL), 0xff000000u}, {DCN(HUBPREQ0_BLANK_OFFSET_0), 0x80008000u}
    };
    const ULONG frame = DCN(OTG0_STATUS_FRAME_COUNT);
    unsigned i;
    ULONG lateMaster;

    rollback_setup();
    registers[frame] = DCN(OTG_FRAME_COUNT_MASK) - 1u;
    check(!rollback(), "a 24-bit frame wrap is progress");
    lateMaster = reads[OTG_MASTER];

    rollback_setup();
    freezeFrame = 1u;
    corruptRead = frame;
    nthCorrupt = reads[frame] + 2u;
    corruptMask = ~DCN(OTG_FRAME_COUNT_MASK);
    check(rollback() == STATUS_IO_TIMEOUT && stalls == PHX_DCN_RESTORE_POLL_MAX_US,
          "changing reserved bits cannot simulate frame progress");
    for (i = 1u; i <= 2u; ++i) {
        rollback_setup();
        failRead = frame;
        readNumber = reads[frame] + i;
        check(rollback() == FAULT, "propagate both frame counter read errors");
        rollback_setup();
        registers[frame] = UINT32_MAX - i;
        check(rollback() == STATUS_DEVICE_DATA_ERROR, "all ones cannot certify a frame boundary");
    }
    rollback_setup();
    VALUE(DSCL0_DSCL_UPDATE) = DCN(DSCL_UPDATE_PENDING_MASK);
    check(rollback() == STATUS_IO_TIMEOUT && !registers[OTG_MASTER], "reject a stuck scaler latch");
    for (i = 0u; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        ULONG finalRead;
        rollback_setup();
        corruptRead = invalid[i].reg;
        finalRead = reads[corruptRead] + 1u;
        if (corruptRead == DCN(DSCL0_DSCL_UPDATE) || corruptRead == DCN(HUBP0_DCHUBP_CNTL)) ++finalRead;
        if (corruptRead == OTG_MASTER) finalRead = lateMaster;
        nthCorrupt = finalRead;
        corruptMask = invalid[i].bits;
        check(rollback() == STATUS_DEVICE_DATA_ERROR, "reject a bad post-latch scanout");

        rollback_setup();
        failRead = invalid[i].reg;
        readNumber = finalRead;
        check(rollback() == FAULT, "do not accept an unreadable post-latch status");
    }
    for (i = 0u; i < sizeof(ignored) / sizeof(ignored[0]); ++i) {
        rollback_setup();
        corruptRead = ignored[i].reg;
        nthCorrupt = reads[corruptRead] + 1u;
        corruptMask = ignored[i].bits;
        check(!rollback() && reads[corruptRead] >= nthCorrupt, "ignore volatile or reserved bits on readback");
    }
}

static void rollback_recovery(void)
{
    ULONG count;
    rollback_setup();
    check(PhxDcnRecoverHotswap(&dev, &testKmd, &display, &snap, TRUE, FAULT) == FAULT &&
              !display.FatalStartMutation && !display.HwAccessLost && registers[PITCH_REG] == snap.SurfacePitch,
          "verified recovery preserves the initiating error");

    rollback_setup();
    dropWrite = PITCH_REG;
    nthDrop = attempts[PITCH_REG] + 1u;
    check(PhxDcnRecoverHotswap(&dev, &testKmd, &display, &snap, TRUE, FAULT) == FAULT &&
              display.FatalStartMutation && display.HwAccessLost,
          "unverified recovery retains the first error and prohibits fallback");
    count = readCount + writes;
    check(PhxDcnRecoverHotswap(&dev, &testKmd, &display, &snap, TRUE, FAULT) == FAULT &&
              readCount + writes == count, "do not touch a lost device");

    capture();
    count = readCount + writes;
    check(PhxDcnRecoverHotswap(&dev, &testKmd, &display, &snap, FALSE, FAULT) == FAULT &&
              readCount + writes == count && !display.FatalStartMutation && !display.HwAccessLost,
          "no recovery is needed until a register changed");
}

static void handover(void)
{
    BOOLEAN modified = FALSE;
    NTSTATUS status;

    DCN(PREFLIGHT_PIPE) plane = {0};

    reset();
    check(PhxDcnCaptureHotswapSnapshot(&testKmd, &display, 0u, &snap) == STATUS_DEVICE_DATA_ERROR &&
              !writes, "surface changed between admission and snapshot");
    reset();
    failRead = SURFACE;
    check(take() == FAULT && !writes, "critical snapshot read fails before mutation");

    capture();
    status = run_reset(&modified);
    check(status == 0 && modified && !unlockedOtg && registers[OTG_MASTER] == 0, "scaled reset transaction");
    check(registers[SURFACE] == 0xa0000000u && first[SURFACE] > first[OTG_MASTER] &&
              first[SURFACE] < first[DCN(DSCL0_SCL_MODE)] && first[SURFACE] < first[PITCH_REG] &&
              first[PITCH_REG] < last[OTG_MASTER],
          "clear stale selectors before geometry");
    check(!attempts[DCN(HUBPREQ0_META_ADDR)] && !attempts[DCN(HUBPREQ0_META_ADDR_HI)] &&
              !attempts[DCN(HUBPREQ0_PRI_ADDR)] && !attempts[DCN(HUBPREQ0_PRI_ADDR_HI)],
          "no address changes in scaled handover");
    check((registers[PITCH_REG] & DCN(SURFACE_PITCH_MASK)) == 1599u && VALUE(DSCL0_SCL_MODE) == 0 &&
              VALUE(HUBP0_PRI_VIEWPORT_DIMENSION) == plan.ViewportDimReg,
          "new geometry");
    check(PhxDcnReadNativePlane(&testKmd, &display, snap.SurfaceControl, &plane) == 0 &&
              plane.SurfaceControl == registers[SURFACE] && plane.SurfacePitch == registers[PITCH_REG],
          "post-latch plane readback");
    status = rollback();
    check(status == 0 && !unlockedOtg && !registers[OTG_MASTER] && registers[SURFACE] == 0xa0000808u &&
              attempts[SURFACE] == 2u && registers[PITCH_REG] == 0x100004bfu && VALUE(DSCL0_SCL_MODE) == 1 &&
              VALUE(HUBP0_PRI_VIEWPORT_DIMENSION) == ((1920u << 16) | 1200u) &&
              VALUE(OTG0_GLOBAL_CONTROL0) == (DCN(OTG_LOCK_DB_EN_MASK) | 2u) &&
              VALUE(OTG0_GLOBAL_CONTROL1) == 3u &&
              VALUE(OTG0_GLOBAL_CONTROL2) == DCN(OTG_GLOBAL_UPDATE_LOCK_EN_MASK),
          "exact rollback of surface and geometry");

    reset();
    registers[SURFACE] = 0;
    if (take()) {
        abort();
    }
    check(run_reset(&modified) == 0 && !attempts[SURFACE] && rollback() == 0 && !attempts[SURFACE],
          "clean surface needs no writes");

    capture();
    dropWrite = SURFACE;
    check(run_reset(&modified) == 0 &&
              PhxDcnReadNativePlane(&testKmd, &display, snap.SurfaceControl, &plane) == STATUS_DEVICE_DATA_ERROR,
          "post-latch readback detects dropped selector write");
    check(rollback() == 0 && registers[SURFACE] == snap.SurfaceControl, "recover from dropped selector write");

    capture();
    registers[SURFACE] |= DCN(SURFACE_CONTROL_PRIMARY_DCC_EN);
    check(run_reset(&modified) == STATUS_DEVICE_DATA_ERROR && !attempts[SURFACE] && !attempts[PITCH_REG] &&
              !registers[OTG_MASTER],
          "changed control after snapshot");
    check(rollback() == 0 && !attempts[SURFACE], "do not roll back a control the driver did not touch");

    capture();
    failRead = SURFACE;
    readNumber = 2;
    check(run_reset(&modified) == FAULT && !attempts[SURFACE] && !attempts[PITCH_REG] &&
              !registers[OTG_MASTER],
          "control reread failed");

    capture();
    failWrite = SURFACE;
    check(run_reset(&modified) == FAULT && !attempts[PITCH_REG] && !registers[OTG_MASTER],
          "control write failed");

    capture();
    failWrite = PITCH_REG;
    check(run_reset(&modified) == FAULT && modified && !registers[OTG_MASTER] &&
              registers[SURFACE] == 0xa0000000u,
          "failure after new control");
    check(rollback() == 0 && registers[SURFACE] == 0xa0000808u && !registers[OTG_MASTER],
          "later error rolls back new control");

    capture();
    failWrite = OTG_MASTER;
    writeNumber = 2;
    check(run_reset(&modified) == FAULT && reads[DCN(DSCL0_DSCL_UPDATE)] == 0, "reset unlock fault not lost");

    capture();
    if (run_reset(&modified)) {
        abort();
    }
    failWrite = OTG_MASTER;
    writeNumber = 4;
    check(rollback() == FAULT && reads[DCN(DSCL0_DSCL_UPDATE)] == 1, "rollback unlock fault not lost");

    capture();
    if (run_reset(&modified)) {
        abort();
    }
    dropWrite = SURFACE;
    nthDrop = 2u;
    check(rollback() == STATUS_DEVICE_DATA_ERROR, "detect dropped surface restore");
    check(VALUE(OTG0_GLOBAL_CONTROL0) == (DCN(OTG_LOCK_DB_EN_MASK) | 2u) &&
              VALUE(OTG0_GLOBAL_CONTROL1) == 3u &&
              VALUE(OTG0_GLOBAL_CONTROL2) == DCN(OTG_GLOBAL_UPDATE_LOCK_EN_MASK),
          "restore global lock controls even on a surface readback mismatch");

    capture();
    stuckOtg = 1;
    check(run_reset(&modified) == STATUS_IO_TIMEOUT && dev.DcnLockTimeouts == 1u && !registers[OTG_MASTER] &&
              !attempts[SURFACE],
          "timeout acquiring OTG");

    capture();
    VALUE(DSCL0_DSCL_UPDATE) = DCN(DSCL_UPDATE_PENDING_MASK);
    check(run_reset(&modified) == STATUS_IO_TIMEOUT && !registers[OTG_MASTER], "stuck geometry latch");

    capture();
    freezeFrame = 1;
    check(run_reset(&modified) == STATUS_IO_TIMEOUT && !registers[OTG_MASTER], "stopped frame counter");

    reset();
    VALUE(DSCL0_SCL_MODE) = 0;
    status =
        PhxDcnFlipWriteSequence(&dev, &testKmd, &display, 0x000000fe81234000ull, 6400u, 4u, FALSE, &modified);
    check(status == 0 && modified && !unlockedOtg && registers[OTG_MASTER] == 0 &&
              registers[SURFACE] == 0xa0000000u && first[SURFACE] > first[OTG_MASTER] &&
              first[SURFACE] < first[PITCH_REG] && first[PITCH_REG] < first[DCN(HUBPREQ0_PRI_ADDR_HI)] &&
              first[DCN(HUBPREQ0_PRI_ADDR_HI)] < first[DCN(HUBPREQ0_PRI_ADDR)] &&
              first[DCN(HUBPREQ0_PRI_ADDR)] < last[OTG_MASTER],
          "native first flip ordering and selectors");
    check(VALUE(HUBPREQ0_META_ADDR) == 0x8076d000u && VALUE(HUBPREQ0_META_ADDR_HI) == 0xfeu &&
              !attempts[DCN(HUBPREQ0_META_ADDR)] && !attempts[DCN(HUBPREQ0_META_ADDR_HI)] &&
              !attempts[DCN(DSCL0_SCL_MODE)],
          "native flip preserves metadata, no scaler rewrite");

    reset();
    failRead = SURFACE;
    check(PhxDcnFlipWriteSequence(&dev, &testKmd, &display, 0x000000fe81234000ull, 6400u, 4u, FALSE,
                                  &modified) == FAULT &&
              !attempts[DCN(HUBPREQ0_PRI_ADDR)] && !registers[OTG_MASTER],
          "native control read failure skips address");
}

/* The initial capture precedes changes to the inherited plane. Four OTG
 * controls, eleven timing words and saved keepout must all be readable.
 * Check the position of each required read, including the five optional
 * samples before keepout, to catch a skipped read or a late failure. */
static const struct {
    ULONG offset;
    unsigned order;
} initialRequired[] = {
    {DCN(OTG0_CONTROL), 20u},
    {DCN(OTG0_CONTROL) + DCN(OTG_STRIDE), 40u},
    {DCN(OTG0_CONTROL) + 2u * DCN(OTG_STRIDE), 60u},
    {DCN(OTG0_CONTROL) + 3u * DCN(OTG_STRIDE), 80u},
    {DCN(OTG0_H_TOTAL), 81u},
    {DCN(OTG0_H_BLANK_START_END), 82u},
    {DCN(OTG0_H_SYNC_A), 83u},
    {DCN(OTG0_H_SYNC_A_CNTL), 84u},
    {DCN(OTG0_V_TOTAL), 85u},
    {DCN(OTG0_V_TOTAL_MIN), 86u},
    {DCN(OTG0_V_TOTAL_MAX), 87u},
    {DCN(OTG0_V_TOTAL_CONTROL), 88u},
    {DCN(OTG0_V_BLANK_START_END), 89u},
    {DCN(OTG0_V_SYNC_A), 90u},
    {DCN(OTG0_V_SYNC_A_CNTL), 91u},
    {DCN(OTG0_GLOBAL_CONTROL0), 92u},
    {DCN(OTG0_GLOBAL_CONTROL1), 93u},
    {DCN(OTG0_GLOBAL_CONTROL2), 94u},
    {DCN(OTG0_VUPDATE_KEEPOUT), 100u}
};
static const ULONG initialOptional[] = {
    DCN(OTG0_STATUS_POSITION), DCN(OTG0_STATUS_FRAME_COUNT), DCN(OTG0_DOUBLE_BUFFER_CONTROL),
    DCN(OTG0_GLOBAL_SYNC_STATUS), DCN(OTG0_MASTER_UPDATE_LOCK)
};

static void initial_reset(void)
{
    reset();
    /* 1600 x 2560 inherited timing. Both polarity fields and the disabled
     * variable total limits really can be zero. */
    VALUE(OTG0_CONTROL) = 0x00011301u;
    VALUE(OTG0_H_TOTAL) = 1819u;
    VALUE(OTG0_H_BLANK_START_END) = (160u << 16) | 1760u;
    VALUE(OTG0_H_SYNC_A) = 30u << 16;
    VALUE(OTG0_V_TOTAL) = 2689u;
    VALUE(OTG0_V_BLANK_START_END) = (100u << 16) | 2660u;
    VALUE(OTG0_V_SYNC_A) = 4u << 16;
}

static void initial_success(unsigned h, unsigned v)
{
    BC250_PHX_DCN314_PREFLIGHT_IN input = {0};
    PHX_DCN_INITIAL_OTG otg = {0};
    BC250_PHX_DCN314_OTG_TIMING timing = {0};
    unsigned i;
    NTSTATUS status;

    status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
    check(status == STATUS_SUCCESS && writes == 0u && stalls == 0u, "initial capture reads only");
    check(readCount == 100u && lastRead == DCN(OTG0_VUPDATE_KEEPOUT), "complete initial capture");
    for (i = 0u; i < sizeof(initialRequired) / sizeof(initialRequired[0]); ++i) {
        check(reads[initialRequired[i].offset] == 1u, "one read per required word");
    }
    for (i = 0u; i < DCN(OTG_COUNT); ++i) {
        check(input.Pipes[i].OtgControl == registers[initialRequired[i].offset], "initial OTG routing");
    }
    check(otg.Regs.OtgControl == VALUE(OTG0_CONTROL), "initial timing uses pipe zero");
    check(Bc250PhxDcn314DecodeOtgTiming(&otg.Regs, &timing), "decode initial timing");
    check(timing.HActive == 1600u && timing.VActive == 2560u &&
          timing.HTotal == 1820u && timing.VTotal == 2690u, "initial geometry");
    check(timing.HSyncPos == h && timing.VSyncPos == v &&
          timing.HSyncWidth == 30u && timing.VSyncWidth == 4u, "initial sync");
    check(otg.VTotalMin == VALUE(OTG0_V_TOTAL_MIN) && otg.VTotalMax == VALUE(OTG0_V_TOTAL_MAX) &&
          otg.VTotalControl == VALUE(OTG0_V_TOTAL_CONTROL) &&
          otg.GlobalCtrl0 == VALUE(OTG0_GLOBAL_CONTROL0) && otg.GlobalCtrl1 == VALUE(OTG0_GLOBAL_CONTROL1) &&
          otg.GlobalCtrl2 == VALUE(OTG0_GLOBAL_CONTROL2) && otg.Keepout == VALUE(OTG0_VUPDATE_KEEPOUT), "initial restore inputs");
}

/* A failed read must not supply a valid zero to the preflight checks. */
static void initial_planes(void)
{
    static const struct {
        ULONG offset;
        unsigned sample;
    } words[] = {
        {DCN(HUBP0_DCSURF_SURFACE_CONFIG), 1u},
        {DCN(HUBP0_DCSURF_TILING_CONFIG), 1u},
        {DCN(HUBP0_PRI_VIEWPORT_START), 1u},
        {DCN(HUBP0_PRI_VIEWPORT_DIMENSION), 1u},
        {DCN(HUBPREQ0_SURFACE_PITCH), 1u},
        {DCN(HUBPREQ0_VMID_SETTINGS_0), 1u},
        {DCN(HUBPREQ0_PRI_ADDR), 1u},
        {DCN(HUBPREQ0_PRI_ADDR_HI), 1u},
        {DCN(HUBPREQ0_SURFACE_CONTROL), 1u},
        {DCN(HUBPREQ0_FLIP_CONTROL), 1u},
        {DCN(HUBPREQ0_EARLIEST_INUSE_HI), 1u},
        {DCN(HUBPREQ0_EARLIEST_INUSE), 1u},
        {DCN(HUBPREQ0_EARLIEST_INUSE_HI), 2u}
    };
    BC250_PHX_DCN314_PREFLIGHT_IN input = {0};
    PHX_DCN_INITIAL_OTG otg = {0};
    unsigned i, fault, pipe;
    NTSTATUS status;

    for (i = 0u; i < sizeof(words) / sizeof(words[0]); ++i) {
        ULONG offset = words[i].offset;
        for (fault = 0u; fault < 2u; ++fault) {
            initial_reset();
            if (fault == 0u) {
                failRead = offset;
                readNumber = words[i].sample;
            } else {
                corruptRead = offset;
                nthCorrupt = words[i].sample;
                corruptMask = ~registers[offset];
            }
            status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
            check(status == (fault == 0u ? FAULT : STATUS_DEVICE_DATA_ERROR), "initial plane read refused");
            check(lastRead == offset && reads[offset] == words[i].sample && !writes && !stalls,
                  "stop at the invalid plane word");
        }
    }
    for (pipe = 0u; pipe < DCN(HUBP_COUNT); ++pipe) {
        for (i = 0u; i < 2u; ++i) {
            ULONG offset = (i ? DCN(CURSOR0_0_CURSOR_CONTROL) : DCN(HUBP0_DCHUBP_CNTL)) + pipe * DCN(PIPE_STRIDE);
            initial_reset();
            failRead = offset;
            status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
            check(status == FAULT && lastRead == offset && !writes, "plane controls required on all pipes");
            initial_reset();
            registers[offset] = UINT32_MAX;
            status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
            check(status == STATUS_DEVICE_DATA_ERROR && lastRead == offset && !writes, "invalid plane controls");
        }
    }
    initial_reset();
    failRead = DCN(HUBP0_DCSURF_TILING_CONFIG) + DCN(PIPE_STRIDE);
    initial_success(1u, 1u);
    initial_reset();
    failRead = DCN(HUBPREQ0_SURFACE_FLIP_INTERRUPT);
    initial_success(1u, 1u);
}

static void initial_display(void)
{
    unsigned i, fault;
    BC250_PHX_DCN314_PREFLIGHT_IN input;
    PHX_DCN_INITIAL_OTG otg;
    NTSTATUS status;

    initial_reset();
    initial_success(1u, 1u);
    initial_reset();
    VALUE(OTG0_H_SYNC_A_CNTL) = DCN(OTG_H_SYNC_A_POL_MASK);
    VALUE(OTG0_V_TOTAL_MIN) = 2689u;
    VALUE(OTG0_V_TOTAL_MAX) = 2823u;
    VALUE(OTG0_V_TOTAL_CONTROL) = 1u;
    VALUE(OTG0_VUPDATE_KEEPOUT) = 7u;
    for (i = 1u; i < DCN(OTG_COUNT); ++i) registers[initialRequired[i].offset] = i << 4;
    initial_success(0u, 1u);
    initial_reset();
    VALUE(OTG0_V_SYNC_A_CNTL) = DCN(OTG_V_SYNC_A_POL_MASK);
    initial_success(1u, 0u);

    for (i = 0u; i < sizeof(initialOptional) / sizeof(initialOptional[0]); ++i) {
        initial_reset();
        failRead = initialOptional[i];
        initial_success(1u, 1u);
        check(reads[failRead] == 1u, "status sample remains diagnostic");
    }
    for (i = 0u; i < sizeof(initialRequired) / sizeof(initialRequired[0]); ++i) {
        const ULONG offset = initialRequired[i].offset;
        for (fault = 0u; fault < 2u; ++fault) {
            initial_reset();
            memset(&input, 0, sizeof(input));
            memset(&otg, 0, sizeof(otg));
            if (fault == 0u) failRead = offset;
            else registers[offset] = UINT32_MAX;
            status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
            check(status == (fault == 0u ? FAULT : STATUS_DEVICE_DATA_ERROR), "initial read refusal");
            check(reads[offset] == 1u && readCount == initialRequired[i].order &&
                  lastRead == offset && writes == 0u && stalls == 0u, "stop on first invalid OTG sample");
        }
    }
    initial_reset();
    failRead = SURFACE;
    status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
    check(status == FAULT && lastRead == SURFACE && !writes, "preserve pipe zero control failure");
    initial_reset();
    display.DmuSeg2Dw = 0u;
    status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
    check(status == STATUS_DEVICE_NOT_READY && !readCount && !writes, "missing DMU segment");
    otg.Keepout = UINT32_MAX;
    status = PhxDcnReadInitialOtgWord(&testKmd, &display, 0u, DCN(OTG0_VUPDATE_KEEPOUT), &otg.Keepout);
    check(status == STATUS_DEVICE_NOT_READY && !otg.Keepout && !readCount && !writes, "missing OTG base");
    display.DmuSeg2Dw = PhxDcnBar5Dwords(&testKmd) - DCN(OTG0_VUPDATE_KEEPOUT);
    otg.Keepout = UINT32_MAX;
    status = PhxDcnReadInitialOtgWord(&testKmd, &display, 0u, DCN(OTG0_VUPDATE_KEEPOUT), &otg.Keepout);
    check(status == STATUS_ACCESS_DENIED && !otg.Keepout && !readCount && !writes, "OTG beyond BAR");
}

static unsigned postPixels[1600u * 2560u];

static NTSTATUS syncResult;
static ULONG syncCalls;

static NTSTATUS timing_sync(PVOID handle, BOOLEAN (*callback)(PVOID), PVOID context,
                            ULONG message, BOOLEAN *result)
{
    if (handle != &dev || callback == NULL || context == NULL || message || !result) abort();
    ++syncCalls;
    *result = callback(context);
    return syncResult;
}

static void timing_pair(ULONG irql, ULONG position)
{
    ULONG v, b, s;
    if (!Bc250PhxDcn314EncodeOtgVTiming(2560u, 6456u, 3799u, 4u, &v, &b, &s)) abort();
    VALUE(OTG0_V_TOTAL) = v;
    VALUE(OTG0_V_BLANK_START_END) = b;
    VALUE(OTG0_V_SYNC_A) = s;
    if (!Bc250PhxDcn314EncodeOtgVTiming(2560u, 2690u, 30u, 4u, &v, &b, &s)) abort();
    display.GopOtgVTotal = display.GopOtgVTotalMin = display.GopOtgVTotalMax = v;
    display.GopOtgVBlankStartEnd = b;
    display.GopOtgVSyncA = s;
    VALUE(OTG0_STATUS_POSITION) = position;
    scanMock.irql = irql;
    dev.Dxgk.DxgkCbSynchronizeExecution = timing_sync;
    dev.Dxgk.DeviceHandle = &dev;
    syncResult = STATUS_SUCCESS;
    syncCalls = 0u;
}

static void otg_lock_controls(void)
{
    static const ULONG words[] = {
        DCN(OTG0_GLOBAL_CONTROL0), DCN(OTG0_GLOBAL_CONTROL1),
        DCN(OTG0_GLOBAL_CONTROL2), DCN(OTG0_VUPDATE_KEEPOUT)
    };
    PHX_DCN_INITIAL_OTG otg;
    BOOLEAN modified;
    NTSTATUS status;
    unsigned i, fault, before;

    reset();
    for (i = 0u; i < 4u; ++i) registers[words[i]] = 0u;
    status = PhxDcnClearOtgLockControls(&testKmd, &display, &display.OtgLockCtlModified);
    check(!status && !writes && !display.OtgLockCtlModified, "do not claim a clean lock state");
    check(PhxDcnAbortOtgStart(&testKmd, &display, FAULT) == FAULT && !writes,
          "no cleanup writes without a changed control");
    check(!take() && !run_reset(&modified) && modified && !snap.LockControlsWritten,
          "a plane-only change does not own the OTG controls");
    check(!rollback() && !attempts[words[0]] && !attempts[words[1]] && !attempts[words[2]],
          "no lock restore for a plane-only change");

    capture();
    dropWrite = words[0];
    check(run_reset(&modified) == STATUS_DEVICE_DATA_ERROR && modified && snap.LockControlsWritten &&
          !attempts[OTG_MASTER], "verify a lock change before attempting the master lock");
    check(!rollback(), "a failed lock verification can still roll back");

    capture();
    check(!run_reset(&modified), "set up a failed lock rollback");
    dropWrite = words[0];
    nthDrop = 2u;
    check(rollback() == STATUS_DEVICE_DATA_ERROR && VALUE(OTG0_GLOBAL_CONTROL1) == snap.GlobalCtrl1 &&
          VALUE(OTG0_GLOBAL_CONTROL2) == snap.GlobalCtrl2, "detect a dropped global restore and attempt both remaining words");

    capture();
    check(!run_reset(&modified) && modified && snap.LockControlsWritten, "native reset changed the inherited locks");
    display.OtgLockCtlModified = snap.LockControlsWritten;
    display.GopOtgGlobalCtrl0 = snap.GlobalCtrl0;
    display.GopOtgGlobalCtrl1 = snap.GlobalCtrl1;
    display.GopOtgGlobalCtrl2 = snap.GlobalCtrl2;
    before = writes;
    status = PhxDcnClearOtgLockControls(&testKmd, &display, &display.OtgLockCtlModified);
    check(!status && writes == before && display.OtgLockCtlModified, "a second clear keeps the prior mutation");
    check(PhxDcnAbortOtgStart(&testKmd, &display, FAULT) == FAULT && !display.OtgLockCtlModified &&
          VALUE(OTG0_GLOBAL_CONTROL0) == snap.GlobalCtrl0 && VALUE(OTG0_GLOBAL_CONTROL1) == snap.GlobalCtrl1 &&
          VALUE(OTG0_GLOBAL_CONTROL2) == snap.GlobalCtrl2, "undo a lock change before admission");

    for (i = 0u; i < 4u; ++i) {
        for (fault = 0u; fault < 4u; ++fault) {
            reset();
            VALUE(OTG0_VUPDATE_KEEPOUT) = DCN(OTG_VUPDATE_KEEPOUT_EN_MASK) | 7u;
            check(!PhxDcnReadInitialTiming(&testKmd, &display, &otg), "checked snapshot before a lock change");
            display.GopOtgGlobalCtrl0 = otg.GlobalCtrl0;
            display.GopOtgGlobalCtrl1 = otg.GlobalCtrl1;
            display.GopOtgGlobalCtrl2 = otg.GlobalCtrl2;
            display.GopOtgVupdateKeepout = otg.Keepout;
            if (fault == 0u) failWrite = words[i];
            if (fault == 1u) dropWrite = words[i];
            if (fault == 2u) { failRead = words[i]; readNumber = 3u; }
            if (fault == 3u) { corruptRead = words[i]; nthCorrupt = 2u; corruptMask = UINT32_MAX ^ registers[words[i]]; }
            status = PhxDcnClearOtgLockControls(&testKmd, &display, &display.OtgLockCtlModified);
            check(status == ((fault & 1u) ? STATUS_DEVICE_DATA_ERROR : FAULT), "reject an incomplete lock clear");
            check(display.OtgLockCtlModified == (fault != 3u && (i || fault)), "track only issued writes");
            check(PhxDcnAbortOtgStart(&testKmd, &display, status) == status && !display.OtgLockCtlModified &&
                  !display.FatalStartMutation && !display.HwAccessLost && VALUE(OTG0_GLOBAL_CONTROL0) == otg.GlobalCtrl0 &&
                  VALUE(OTG0_GLOBAL_CONTROL1) == otg.GlobalCtrl1 && VALUE(OTG0_GLOBAL_CONTROL2) == otg.GlobalCtrl2 &&
                  VALUE(OTG0_VUPDATE_KEEPOUT) == otg.Keepout, "undo a partial clear before returning the original error");
        }
        reset();
        VALUE(OTG0_VUPDATE_KEEPOUT) = DCN(OTG_VUPDATE_KEEPOUT_EN_MASK);
        display.OtgLockCtlModified = TRUE;
        dropWrite = words[i];
        check(PhxDcnRestoreOtgLockControls(&testKmd, &display) == STATUS_DEVICE_DATA_ERROR &&
              display.OtgLockCtlModified && writes == 4u, "retain a dropped restore for retry");
        check(!PhxDcnRestoreOtgLockControls(&testKmd, &display) && !display.OtgLockCtlModified,
              "retry an incomplete restore");
        before = writes;
        check(!PhxDcnRestoreOtgLockControls(&testKmd, &display) && writes == before, "no repeat after verification");
    }

    reset();
    display.GopOtgGlobalCtrl0 = VALUE(OTG0_GLOBAL_CONTROL0);
    failWrite = words[1];
    dropWrite = words[0];
    nthDrop = 2u;
    status = PhxDcnClearOtgLockControls(&testKmd, &display, &display.OtgLockCtlModified);
    check(status == FAULT && PhxDcnAbortOtgStart(&testKmd, &display, status) == FAULT &&
          display.OtgLockCtlModified && display.FatalStartMutation && display.HwAccessLost,
          "a failed start rollback forbids fallback and keeps the first error");
}

static void setup_post(void)
{
    setup_panel(0x000c0fa0u, 24320u);
    display.GopPrimaryAddr = display.CurrentAddr = 0x100000u;
    display.GopPitchBytes = display.CurrentPitchBytes = 6400u;
    VALUE(HUBPREQ0_PRI_ADDR) = VALUE(HUBPREQ0_EARLIEST_INUSE) = 0x100000u;
    dev.Framebuffer = postPixels;
    dev.FramebufferLength = sizeof(postPixels);
    dev.Post.Width = 1600;
    dev.Post.Height = 2560;
    dev.Post.Pitch = display.GopPitchBytes;
    registers[PITCH_REG] = 0x1000063fu;
    dev.Post.ColorFormat = D3DDDIFMT_X8R8G8B8;
    dev.VidPnFlipEnabled = TRUE;
    timing_pair(PASSIVE_LEVEL, 12u);
    check(power(PowerDeviceD3) == STATUS_SUCCESS && active_duty() == 0u,
          "begin display handoff with the panel in standby");
}

static void enable_post(NTSTATUS expected)
{
    UINT w = 88u, h = 88u, pixel = 0xff00000fu;
    D3DDDIFORMAT format = 88u;
    NTSTATUS status;
    scanMock.irql = DISPATCH_LEVEL;
    verifyPanelLock = 0;
    postPixels[0] = 0;
    status = Bc250SystemDisplayEnable(&dev, BC250_CHILD_UID, NULL, &w, &h, &format);
    Bc250SystemDisplayWrite(&dev, &pixel, 1, 1, 4, 0, 0);
    check(status == expected, "propagate handoff status to SystemDisplayEnable");
    if (NT_SUCCESS(expected)) {
        check(w == 1600u && h == 2560u && format == D3DDDIFMT_X8R8G8B8 && dev.SystemDisplayReady &&
                  postPixels[0] == pixel, "a confirmed handoff admits system display writes");
    } else {
        check(!w && !h && !format && !dev.SystemDisplayReady && !postPixels[0],
              "no system display writes after a failed handoff");
    }
}

static void flip_control_reads(void)
{
    const ULONG hubp = DCN(HUBP0_DCHUBP_CNTL), otg = DCN(OTG0_CONTROL);
    const ULONG blank = DCN(DCHUBP_CNTL_BLANK_EN), disable = DCN(DCHUBP_CNTL_TTU_DISABLE);
    const ULONG drained = blank | disable | DCN(DCHUBP_CNTL_NO_OUTSTANDING_REQ);
    unsigned i, bits, before;

    for (i = 0; i < 4; ++i) {
        reset();
        dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
        scanMock.irql = i == 3 ? 15 : i;
        /* Vary each field independently. Only the last combination is drained. */
        for (bits = 0; bits < 8; ++bits) {
            registers[hubp] = ((bits & 1u) ? blank : 0u) |
                              ((bits & 2u) ? disable : 0u) |
                              ((bits & 4u) ? DCN(DCHUBP_CNTL_NO_OUTSTANDING_REQ) : 0u);
            check(PhoenixDcn314PlaneBlanked(&dev) == ((bits & 1u) != 0u),
                  "only BLANK_EN decides whether a plane is blanked");
            check(PhoenixDcn314HubpDrained(&dev) == (bits == 7u),
                  "drain needs blank, disabled TTU and no outstanding request");
        }
        dev.DcnWriteEnabled = FALSE;
        registers[hubp] = 0;
        before = readCount;
        check(PhoenixDcn314FaultBlank(&dev) == STATUS_DEVICE_NOT_READY &&
              readCount == before && writes == 0, "no register access without write permission");
        dev.DcnWriteEnabled = TRUE;
        registers[hubp] = registers[otg] = UINT32_MAX;
        check(PhoenixDcn314PlaneBlanked(&dev) == -1, "unknown blank cannot retire an owed flip");
        check(PhoenixDcn314HubpDrained(&dev) == -1, "unknown drain");
        check(PhoenixDcn314OtgRunning(&dev) == -1, "unknown timing");
        check(Bc250WriterEnd(1u, 0u, PhoenixDcn314OtgRunning(&dev)) == BC250_WRITER_END_FAULT,
              "unknown timing sends the writer to recovery");
        check(PhoenixDcn314FaultBlank(&dev) == STATUS_DEVICE_DATA_ERROR && writes == 0,
              "no control write after an all-ones read");
        registers[hubp] = 0xFFFF0000u | drained;
        registers[otg] = 0xFFFF0000u | DCN(OTG_CONTROL_MASTER_EN_MASK);
        check(PhoenixDcn314PlaneBlanked(&dev) == 1, "blank with a high word of ones");
        check(PhoenixDcn314HubpDrained(&dev) == 1, "drained with a high word of ones");
        check(PhoenixDcn314OtgRunning(&dev) == 1, "running with a high word of ones");
        check(PhoenixDcn314FaultBlank(&dev) == STATUS_SUCCESS && writes == 1,
              "fault blank with a high word of ones");
        registers[hubp] = registers[otg] = 0;
        check(PhoenixDcn314PlaneBlanked(&dev) == 0 && PhoenixDcn314HubpDrained(&dev) == 0 &&
              PhoenixDcn314OtgRunning(&dev) == 0, "zero is a valid control value");
        check(PhoenixDcn314FaultBlank(&dev) == STATUS_SUCCESS && writes == 2 &&
              registers[hubp] == (blank | disable), "ordinary fault blank");
        failRead = hubp;
        readNumber = reads[hubp] + 1u;
        check(PhoenixDcn314FaultBlank(&dev) == FAULT && writes == 2, "keep read failure");
        display.HwAccessLost = TRUE;
        before = readCount;
        check(PhoenixDcn314PlaneBlanked(&dev) == -1 && PhoenixDcn314HubpDrained(&dev) == -1 &&
              PhoenixDcn314OtgRunning(&dev) == -1 && !NT_SUCCESS(PhoenixDcn314FaultBlank(&dev)) &&
              readCount == before && writes == 2, "no register access after loss");
    }
    reset();
}

static void serialized_pwm_errors(void)
{
    static const unsigned levels[] = { PASSIVE_LEVEL, DISPATCH_LEVEL, 3u, 15u };
    unsigned i, before, savedReads, savedWrites;

    for (i = 0; i < sizeof(levels) / sizeof(levels[0]); ++i) {
        setup_post();
        scanMock.irql = levels[i];
        verifyPanelLock = 0;
        before = logs;
        failRead = PWM_CNTL2;
        readNumber = reads[PWM_CNTL2] + 1u;
        check(PhoenixDcn314RestorePostDisplaySerialized(&dev) == FAULT &&
                  testKmd.PendingSerializedPwmError == FAULT && logs == before,
              "serialized restore keeps the first PWM error without logging");
        registers[PWM_CNTL2] = UINT32_MAX;
        check(PhoenixDcn314RestorePostDisplaySerialized(&dev) == STATUS_DEVICE_DATA_ERROR &&
                  testKmd.PendingSerializedPwmError == STATUS_DEVICE_DATA_ERROR && logs == before,
              "serialized restore replaces the pending error");
        registers[PWM_CNTL2] = 0u;
        check(PhoenixDcn314RestorePostDisplaySerialized(&dev) == STATUS_SUCCESS &&
                  testKmd.PendingSerializedPwmError == STATUS_DEVICE_DATA_ERROR && logs == before,
              "successful retry preserves the pending error");
        savedReads = readCount;
        savedWrites = writes;
        scanMock.irql = DISPATCH_LEVEL;
        PhxDcnReportPwmError(&testKmd);
        check(logs == before && testKmd.PendingSerializedPwmError == STATUS_DEVICE_DATA_ERROR,
              "only a passive caller can take the error");
        scanMock.irql = PASSIVE_LEVEL;
        scanMock.capturePanelLog = 1u;
        if (i == 0u) {
            PhoenixDcn314PanelWake(&dev);
        } else if (i == 1u) {
            (void)PhoenixDcn314SetPowerState(&dev, BC250_CHILD_UID, PowerDeviceD0, 0);
        } else {
            display.Unwound = TRUE;
            display.HwAccessLost = TRUE;
            (void)PhoenixDcn314Stop(&dev);
        }
        check(logs == before + 1u && !testKmd.PendingSerializedPwmError,
              "passive panel entry consumes the error before early return");
        PhxDcnReportPwmError(&testKmd);
        check(logs == before + 1u && !testKmd.PendingSerializedPwmError &&
                  !strcmp(scanMock.panelLog, "phx-dcn314: serialized GOP PWM restore failed 0xFFFFFFFA") &&
                  savedReads == readCount && savedWrites == writes,
              "one passive PWM record after handoff without register access");
    }
    reset();
}

static void panel_stop(void)
{
    unsigned before, i, savedWrites;
    static const NTSTATUS errors[] = { FAULT, STATUS_DEVICE_DATA_ERROR, STATUS_DEVICE_BUSY,
                                       STATUS_DEVICE_DATA_ERROR };
    for (i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
        setup_post();
        if (i == 0) {
            failRead = PWM_CNTL2;
            readNumber = reads[PWM_CNTL2] + 1u;
        } else if (i == 1) {
            dropWrite = PWM_CNTL;
            nthDrop = attempts[PWM_CNTL] + 1u;
        } else if (i == 2) {
            registers[PWM_GROUP] = PWM_LOCK;
        } else {
            registers[PWM_CNTL2] = UINT32_MAX;
        }
        check(PhoenixDcn314Stop(&dev) == errors[i] && display.Unwound && !display.BacklightLock &&
                  !dev.DcnWriteEnabled && !active_duty() && PhxDcnPwmModified(&display),
              "failed handoff completes teardown but preserves the error");
        before = readCount;
        savedWrites = writes;
        registers[PWM_GROUP] = registers[PWM_CNTL2] = 0;
        check(PhoenixDcn314RestorePostDisplaySerialized(&dev) == errors[i],
              "an unwound panel cannot turn a failed restore into success");
        enable_post(errors[i]);
        check(readCount == before && writes == savedWrites, "no register access after teardown");
    }
    DisplayUnmapFramebuffer(&dev);
    enable_post(STATUS_DEVICE_NOT_READY);
    setup_post();
    registers[PWM_CNTL2] = UINT32_MAX;
    enable_post(STATUS_DEVICE_DATA_ERROR);
    enable_post(STATUS_DEVICE_DATA_ERROR);
    check(!active_duty() && PhxDcnPwmModified(&display) && !display.Unwound, "keep a failed restore pending");
    registers[PWM_CNTL2] = 0;
    enable_post(STATUS_SUCCESS);
    check(active_duty() == 24320u && !PhxDcnPwmModified(&display), "a successful retry restores firmware duty");
    before = readCount;
    savedWrites = writes;
    enable_post(STATUS_SUCCESS);
    check(readCount == before && writes == savedWrites, "no repeated writes after a successful handoff");

    setup_post();
    PhoenixDcn314MarkAccessLost(&dev);
    before = readCount;
    savedWrites = writes;
    enable_post(STATUS_DEVICE_NOT_READY);
    check(readCount == before && writes == savedWrites, "no register access after loss of hardware");
    setup_post();
    display.Admitted = display.Initialized = dev.VidPnFlipEnabled = FALSE;
    before = readCount;
    savedWrites = writes;
    enable_post(STATUS_SUCCESS);
    check(readCount == before && writes == savedWrites, "phase one leaves the inherited scanout alone");
    dev.VidPnFlipEnabled = TRUE;
    enable_post(STATUS_NOT_SUPPORTED);
    setup_post();
    display.OtgTimingModified = TRUE;
    stuckOtg = 1u;
    enable_post(STATUS_IO_TIMEOUT);
    check(display.OtgTimingModified && active_duty() == 24320u, "a timing error does not skip PWM cleanup");
    stuckOtg = 0u;
    enable_post(STATUS_SUCCESS);
    check(!display.OtgTimingModified, "repeat a failed timing restore before admitting writes");
    setup_post();
    display.OtgLockCtlModified = TRUE;
    failWrite = DCN(OTG0_GLOBAL_CONTROL1);
    enable_post(FAULT);
    check(display.OtgLockCtlModified && attempts[DCN(OTG0_GLOBAL_CONTROL2)] &&
              attempts[DCN(OTG0_VUPDATE_KEEPOUT)], "attempt all lock controls and keep the first failure");
    enable_post(STATUS_SUCCESS);
    check(!display.OtgLockCtlModified, "clear the lock request after success");
    setup_post();
    VALUE(HUBP0_DCHUBP_CNTL) = UINT32_MAX;
    enable_post(STATUS_DEVICE_DATA_ERROR);
    check(!attempts[DCN(HUBP0_DCHUBP_CNTL)], "reject an unavailable pipe before writing its control");
    setup_post();
    failRead = DCN(HUBP0_DCHUBP_CNTL);
    enable_post(FAULT);
    check(active_duty() == 24320u, "an unreadable pipe does not skip PWM cleanup");
    enable_post(STATUS_SUCCESS);
    setup_post();
    VALUE(HUBP0_DCHUBP_CNTL) = DCN(DCHUBP_CNTL_BLANK_EN);
    failWrite = DCN(HUBP0_DCHUBP_CNTL);
    enable_post(FAULT);
    check((VALUE(HUBP0_DCHUBP_CNTL) & DCN(DCHUBP_CNTL_BLANK_EN)) != 0u,
          "a failed resume keeps the pipe blank");
    enable_post(STATUS_SUCCESS);
    check(!(VALUE(HUBP0_DCHUBP_CNTL) & DCN(DCHUBP_CNTL_BLANK_EN)), "resume the pipe on retry");
    setup_post();
    display.OtgTimingModified = TRUE;
    stuckOtg = 1u;
    registers[PWM_GROUP] = PWM_LOCK;
    enable_post(STATUS_IO_TIMEOUT);
    stuckOtg = 0u;
    enable_post(STATUS_DEVICE_BUSY);
    registers[PWM_GROUP] = 0u;
    enable_post(STATUS_SUCCESS);
    setup_post();
    check(PhoenixDcn314Stop(&dev) == STATUS_SUCCESS && display.Unwound && active_duty() == 24320u,
          "normal stop restores the panel before teardown");
    before = readCount;
    savedWrites = writes;
    enable_post(STATUS_SUCCESS);
    PhoenixDcn314MarkAccessLost(&dev);
    enable_post(STATUS_DEVICE_NOT_READY);
    check(readCount == before && writes == savedWrites, "no register access after a clean stop");
    setup_post();
    dev.DcnDiverged = TRUE;
    failWrite = DCN(HUBPREQ0_PRI_ADDR);
    enable_post(FAULT);
    check(dev.DcnDiverged && active_duty() == 24320u, "keep a failed primary flip pending");
    enable_post(STATUS_SUCCESS);
    check(!dev.DcnDiverged, "confirm the new primary address before handoff");
}

static void require_unchanged_post(void)
{
    static const ULONG locks[] = { DCN(OTG0_GLOBAL_CONTROL0), DCN(OTG0_GLOBAL_CONTROL1),
                                   DCN(OTG0_GLOBAL_CONTROL2), DCN(OTG0_VUPDATE_KEEPOUT) };
    const ULONG blank = DCN(DCHUBP_CNTL_BLANK_EN) | DCN(DCHUBP_CNTL_TTU_DISABLE);
    unsigned i, writesAfterStop, readsAfterStop, locksBeforeStop;
    for (i = 0u; i < 2u; ++i) {
        setup_post();
        VALUE(HUBP0_DCHUBP_CNTL) = blank;
        dev.DcnDiverged = (BOOLEAN)i;
        dropWrite = DCN(HUBP0_DCHUBP_CNTL);
        enable_post(STATUS_DEVICE_DATA_ERROR);
        check((VALUE(HUBP0_DCHUBP_CNTL) & blank) == blank, "a lost unblank cannot publish a framebuffer");
        enable_post(STATUS_SUCCESS);
        check(!(VALUE(HUBP0_DCHUBP_CNTL) & blank), "retry the unconfirmed HUBP resume");
    }
    for (i = 0u; i < 4u; ++i) {
        setup_post();
        dev.DcnDiverged = (BOOLEAN)(i & 1u);
        VALUE(HUBP0_DCHUBP_CNTL) = blank;
        if (i < 2u) {
            VALUE(HUBPREQ0_PRI_ADDR) = 0x200000u;
            dropWrite = DCN(HUBPREQ0_PRI_ADDR);
        } else {
            registers[PITCH_REG] = 123u;
            dropWrite = PITCH_REG;
        }
        enable_post(STATUS_DEVICE_DATA_ERROR);
        check(!attempts[DCN(HUBP0_DCHUBP_CNTL)] && VALUE(HUBP0_DCHUBP_CNTL) == blank,
              "do not resume DMA after a lost primary address or pitch");
        enable_post(STATUS_SUCCESS);
        check(VALUE(HUBPREQ0_PRI_ADDR) == 0x100000u && (registers[PITCH_REG] & DCN(SURFACE_PITCH_MASK)) == 1599u &&
                  !(VALUE(HUBP0_DCHUBP_CNTL) & blank), "verify address and pitch before resume on retry");
    }
    for (i = 0u; i < sizeof(locks) / sizeof(locks[0]); ++i) {
        setup_post();
        display.OtgLockCtlModified = TRUE;
        display.GopOtgGlobalCtrl0 = DCN(OTG_LOCK_DB_EN_MASK);
        display.GopOtgGlobalCtrl1 = 1u;
        display.GopOtgGlobalCtrl2 = DCN(OTG_GLOBAL_UPDATE_LOCK_EN_MASK);
        display.GopOtgVupdateKeepout = DCN(OTG_VUPDATE_KEEPOUT_EN_MASK);
        dropWrite = locks[i];
        registers[dropWrite] = 0u;
        enable_post(STATUS_DEVICE_DATA_ERROR);
        check(display.OtgLockCtlModified, "a lost lock control write needs another restore");
        enable_post(STATUS_SUCCESS);
        check(!display.OtgLockCtlModified && registers[dropWrite] != 0u,
              "do not clear lock control state before readback");
    }
    setup_post();
    PhoenixDcn314MarkAccessLost(&dev);
    readsAfterStop = readCount;
    writesAfterStop = writes;
    locksBeforeStop = planeMock.locks;
    check(PhoenixDcn314Stop(&dev) == STATUS_DEVICE_NOT_READY && display.Unwound &&
              PhoenixDcn314Stop(&dev) == STATUS_DEVICE_NOT_READY && readCount == readsAfterStop &&
              writes == writesAfterStop, "the display reports access loss without MMIO on either stop");
    check(planeMock.locks == locksBeforeStop + 1u && !display.BacklightLock && !dev.DcnWriteEnabled,
          "stop still joins brightness callbacks after hardware access loss");
    setup_post();
    display.OtgTimingModified = TRUE;
    stuckOtg = 1u;
    check(PhoenixDcn314Stop(&dev) == STATUS_IO_TIMEOUT && display.Unwound, "stop preserves a timing failure");
    readsAfterStop = readCount;
    writesAfterStop = writes;
    check(PhoenixDcn314Stop(&dev) == STATUS_IO_TIMEOUT && readCount == readsAfterStop &&
              writes == writesAfterStop, "repeated display stop returns the original failure without MMIO");
}

static NTSTATUS program_shorter(BOOLEAN serialized)
{
    return PhxDcnProgramOtgVTiming(&dev, &testKmd, &display,
                                   display.GopOtgVTotal, display.GopOtgVTotalMin, display.GopOtgVTotalMax,
                                   display.GopOtgVBlankStartEnd, display.GopOtgVSyncA, serialized);
}

static void timing_paths(void)
{
    static const ULONG samples[] = { DCN(OTG0_V_TOTAL), DCN(OTG0_V_BLANK_START_END),
                                     DCN(OTG0_V_SYNC_A), DCN(OTG0_STATUS_POSITION) };
    const ULONG total = DCN(OTG0_V_TOTAL);
    ULONG route;
    for (route = 0u; route != 3u; ++route) {
        ULONG irql = route == 2u ? DISPATCH_LEVEL : PASSIVE_LEVEL;
        BOOLEAN direct = route != 0u;
        ULONG i;
        reset();
        timing_pair(irql, 12u);
        check(program_shorter(direct) == STATUS_SUCCESS && registers[total] == 2689u &&
                  attempts[total] == 1u && syncCalls == (direct ? 0u : 1u),
              "write a shorter period only in the safe window");
        for (i = 0u; i != 2u; ++i) {
            reset();
            timing_pair(irql, i ? 2682u : 5000u);
            check(!NT_SUCCESS(program_shorter(direct)) && registers[total] == 6455u &&
                      !writes && stalls <= 150000u, "do not write after a beam timeout");
        }
        for (i = 0u; i < sizeof(samples) / sizeof(samples[0]); ++i) {
            reset();
            timing_pair(irql, 12u);
            failRead = samples[i];
            check(program_shorter(direct) == FAULT && !writes, "propagate a missing beam or timing sample");
        }
        reset();
        timing_pair(irql, 12u);
        failRead = DCN(OTG0_STATUS_POSITION);
        readNumber = 2u;
        check(program_shorter(direct) == FAULT && !attempts[total],
              "verify the beam again before programming the timing");
        reset();
        timing_pair(irql, 12u);
        registers[total] = 0u;
        check(!NT_SUCCESS(program_shorter(direct)) && !writes, "reject a malformed current timing");
        reset();
        timing_pair(irql, 12u);
        display.GopOtgVTotal = 0u;
        check(!NT_SUCCESS(program_shorter(direct)) && !writes, "reject a malformed target timing");
        reset();
        timing_pair(irql, 12u);
        failWrite = DCN(OTG0_V_TOTAL_MAX);
        check(program_shorter(direct) == FAULT && registers[total] == 2689u &&
                  display.ActiveRefreshIndex >= PHOENIX_DCN314_MAX_REFRESH_MODES &&
                  display.OtgTimingModified && display.OtgLockCtlModified,
              "leave a partial commit pending for recovery");
        reset();
        timing_pair(irql, 12u);
        failWrite = DCN(OTG0_GLOBAL_CONTROL2);
        check(program_shorter(direct) == FAULT && !attempts[total] &&
                  !display.OtgTimingModified && display.OtgLockCtlModified,
              "track a partial lock update without a timing write");
    }
    reset();
    timing_pair(PASSIVE_LEVEL, 12u);
    syncResult = FAULT;
    check(program_shorter(FALSE) == FAULT && attempts[total] == 1u &&
              display.OtgTimingModified && display.ActiveRefreshIndex >= PHOENIX_DCN314_MAX_REFRESH_MODES,
          "preserve a hardware change when synchronization reports failure after the callback");
}

static void prepare_modes(D3DKMDT_VIDEO_SIGNAL_INFO *original, D3DKMDT_VIDEO_SIGNAL_INFO *target)
{
    PHOENIX_DCN314_REFRESH_MODE m = {
        1600u, 2560u, 1820u, 2690u, 220u, 130u, 40u, 40u, 30u, 4u, 705000u, 705000000ULL
    };
    setup_post();
    scanMock.irql = PASSIVE_LEVEL;
    display.RefreshModeCount = 2u;
    display.RefreshTimings[0] = m;
    m.VTotal = 6456u;
    m.VBlank = 3896u;
    m.VSyncOffset = 3799u;
    display.RefreshTimings[1] = m;
    VALUE(OTG0_V_TOTAL) = VALUE(OTG0_V_TOTAL_MIN) = VALUE(OTG0_V_TOTAL_MAX) = display.GopOtgVTotal;
    VALUE(OTG0_V_BLANK_START_END) = display.GopOtgVBlankStartEnd;
    VALUE(OTG0_V_SYNC_A) = display.GopOtgVSyncA;
    PhxDcnFillRefreshSignal(&display.RefreshTimings[0], original);
    PhxDcnFillRefreshSignal(&display.RefreshTimings[1], target);
    dev.InheritedSignal = *original;
    rejectMode = 0u;
}

static void refresh_retry(void)
{
    D3DKMDT_VIDEO_SIGNAL_INFO prior, request;
    ULONG i;
    const ULONG total = DCN(OTG0_V_TOTAL);
    static const ULONG fields[] = {
        DCN(OTG0_V_TOTAL_MAX), DCN(OTG0_V_TOTAL_MIN), DCN(OTG0_V_BLANK_START_END),
        DCN(OTG0_V_SYNC_A), DCN(HUBPREQ0_BLANK_OFFSET_0)
    };

    prepare_modes(&prior, &request);
    rejectMode = 1u;
    check(PhoenixDcn314CommitRefreshMode(&dev, &request) == STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED &&
              display.ActiveRefreshIndex == 0u && !attempts[total] && !display.OtgTimingModified,
          "DML rejection keeps the confirmed mode");
    for (i = 0u; i != 10u; ++i) {
        ULONG written;
        NTSTATUS status;
        prepare_modes(&prior, &request);
        if (i == 1u) {
            failWrite = OTG_MASTER;
            writeNumber = 2u;
        } else if (i == 2u) {
            failRead = total;
            readNumber = 2u;
        } else if (i == 3u) {
            syncResult = FAULT;
        } else if (i == 4u) {
            dropWrite = total;
        } else if (i >= 5u) {
            failWrite = fields[i - 5u];
        }
        status = PhoenixDcn314CommitRefreshMode(&dev, &request);
        if (!i) {
            check(status == STATUS_SUCCESS && display.ActiveRefreshIndex == 1u &&
                      display.SavedRefreshIndex == 1u && display.OtgTimingModified &&
                      registers[total] == 6455u, "publish only a confirmed refresh mode");
        } else {
            check(!NT_SUCCESS(status) && display.OtgTimingModified && display.SavedRefreshIndex == 0u &&
                      display.ActiveRefreshIndex >= PHOENIX_DCN314_MAX_REFRESH_MODES &&
                      dev.InheritedSignal.TotalSize.cy == 2690u,
                  "a partial update invalidates the active index and keeps the saved request");
        }
        written = attempts[total];
        syncResult = STATUS_SUCCESS;
        check(written == 1u && PhoenixDcn314CommitRefreshMode(&dev, &prior) == STATUS_SUCCESS &&
                  attempts[total] == written + 1u && registers[total] == 2689u &&
                  VALUE(OTG0_V_TOTAL_MIN) == 2689u && VALUE(OTG0_V_TOTAL_MAX) == 2689u &&
                  VALUE(OTG0_V_BLANK_START_END) == display.GopOtgVBlankStartEnd &&
                  VALUE(OTG0_V_SYNC_A) == display.GopOtgVSyncA && !display.OtgTimingModified &&
                  !display.ActiveRefreshIndex && !display.SavedRefreshIndex,
              "retry the previous mode through hardware after an interrupted commit");
        check(PhoenixDcn314CommitRefreshMode(&dev, &prior) == STATUS_SUCCESS &&
                  attempts[total] == written + 1u, "skip a confirmed unchanged mode");
    }
}

static NTSTATUS set_vertical_timing(BOOLEAN window)
{
    PHX_DCN_OTG_VTIMING_CTX ctx = {0};
    ctx.Device = &dev;
    ctx.Kmd = &testKmd;
    ctx.Dcn = &display;
    ctx.VTotalReg = ctx.VTotalMinReg = ctx.VTotalMaxReg = 2689u;
    ctx.VBlankStartEndReg = 0x0a120012u;
    ctx.VSyncAReg = 0x00040000u;
    ctx.HardMaxLine = window ? 9u : 2682u;
    return PhxDcnProgramOtgVTimingCore(&ctx);
}

static void vertical_timing(void)
{
    static const ULONG targets[] = { DCN(OTG0_V_TOTAL), DCN(OTG0_V_TOTAL_MAX), DCN(OTG0_V_TOTAL_MIN),
                                     DCN(OTG0_V_BLANK_START_END), DCN(OTG0_V_SYNC_A) };
    ULONG i;

    reset();
    check(set_vertical_timing(FALSE) == STATUS_SUCCESS && attempts[OTG_MASTER] == 2u &&
              registers[OTG_MASTER] == 0u && reads[DCN(OTG0_V_TOTAL)] == 1u,
          "verify vertical timing after the master lock is released");
    reset();
    failWrite = OTG_MASTER;
    writeNumber = 2;
    check(set_vertical_timing(FALSE) == FAULT && attempts[OTG_MASTER] == 3u &&
              !registers[OTG_MASTER] && !reads[DCN(OTG0_V_TOTAL)],
          "recover a failed unlock without accepting the timing change");
    reset();
    failWrite = OTG_MASTER;
    writeNumber = 2;
    corruptRead = DCN(OTG0_V_TOTAL);
    corruptMask = 1u;
    check(set_vertical_timing(TRUE) == FAULT && !reads[DCN(OTG0_V_TOTAL)],
          "a failed unlock takes precedence over a stale readback");
    reset();
    stuckOtg = 1;
    failWrite = OTG_MASTER;
    writeNumber = 2;
    check(set_vertical_timing(FALSE) == STATUS_IO_TIMEOUT && attempts[OTG_MASTER] == 3u &&
              !registers[OTG_MASTER] && !attempts[DCN(OTG0_V_TOTAL)] && !reads[DCN(OTG0_V_TOTAL)],
          "keep the lock timeout if the cleanup also fails");
    reset();
    failRead = DCN(OTG0_V_TOTAL);
    check(set_vertical_timing(FALSE) == FAULT && !registers[OTG_MASTER],
          "keep a read error after a successful unlock");
    reset();
    corruptRead = DCN(OTG0_V_TOTAL);
    corruptMask = 1u;
    check(set_vertical_timing(FALSE) == STATUS_DEVICE_DATA_ERROR && !registers[OTG_MASTER],
          "reject a mismatched vertical total after a successful unlock");
    for (i = 0u; i < sizeof(targets) / sizeof(targets[0]); ++i) {
        reset();
        failWrite = targets[i];
        check(set_vertical_timing(FALSE) == FAULT && attempts[OTG_MASTER] == 2u &&
                  !registers[OTG_MASTER] && !reads[DCN(OTG0_V_TOTAL)],
              "release the master lock after each vertical timing failure");
    }
    reset();
    for (i = 0u; i < sizeof(targets) / sizeof(targets[0]); ++i) {
        reset();
        dropWrite = targets[i];
        check(set_vertical_timing(FALSE) == STATUS_DEVICE_DATA_ERROR && !registers[OTG_MASTER],
              "reject a lost vertical timing write");
    }
    reset();
    dropWrite = OTG_MASTER;
    nthDrop = 2;
    check(set_vertical_timing(FALSE) == STATUS_DEVICE_DATA_ERROR, "reject a lost master unlock");
    reset();
    VALUE(OTG0_STATUS_POSITION) = 9u;
    check(set_vertical_timing(TRUE) == STATUS_RETRY && !writes, "retry outside the safe timing window");
}

static void clean_master_snapshot(void)
{
    reset();
    VALUE(OTG0_GLOBAL_CONTROL0) = VALUE(OTG0_GLOBAL_CONTROL1) = VALUE(OTG0_GLOBAL_CONTROL2) = 0u;
    if (take()) abort();
}

static NTSTATUS locked_flip(BOOLEAN *modified)
{
    return PhxDcnFlipWriteSequence(&dev, &testKmd, &display, 0x000000fe81234000ull, 6400u, 4u, FALSE, modified);
}

static NTSTATUS request_master(unsigned path)
{
    BOOLEAN changed = FALSE;
    if (path == 0u) return locked_flip(&changed);
    if (path == 1u) return set_vertical_timing(FALSE);
    return run_reset(&changed);
}

static void master_ownership(void)
{
    unsigned path;
    for (path = 0u; path < 3u; ++path) {
        capture();
        registers[OTG_MASTER] = OTG_LOCK;
        check(request_master(path) == STATUS_DEVICE_BUSY && !writes && registers[OTG_MASTER] == OTG_LOCK,
              "do not change an existing request or its global controls");
        capture();
        stuckOtg = 1u;
        registers[OTG_MASTER] = OTG_LOCK;
        check(request_master(path) == STATUS_DEVICE_BUSY && !writes && !stalls,
              "a request without acknowledgement also belongs to an unknown owner");
        capture();
        registers[OTG_MASTER] = DCN(OTG_MASTER_LOCK_STATUS_MASK);
        check(!request_master(path) && !registers[OTG_MASTER],
              "a trailing acknowledgement does not own the request bit");
        capture();
        registers[OTG_MASTER] = UINT32_MAX;
        check(request_master(path) == STATUS_DEVICE_DATA_ERROR && !writes,
              "an absent register cannot grant ownership");
        capture();
        failRead = OTG_MASTER;
        check(request_master(path) == FAULT && !writes, "a failed ownership check prevents writes");
        capture();
        failWrite = OTG_MASTER;
        check(request_master(path) == FAULT && attempts[OTG_MASTER] == 1u && !attempts[SURFACE] &&
                  !attempts[DCN(OTG0_V_TOTAL)], "never release a refused request");
    }
    for (path = 0u; path < 2u; ++path) {
        reset();
        check(!request_master(path) && attempts[OTG_MASTER] == 2u && reads[OTG_MASTER] == 3u && !stalls,
              "normal operation reads idle, acknowledgement and release once");
        reset();
        dropWrite = OTG_MASTER;
        nthDrop = 2u;
        check(request_master(path) == STATUS_DEVICE_DATA_ERROR && attempts[OTG_MASTER] == 3u &&
                  reads[OTG_MASTER] == 5u && !registers[OTG_MASTER] && !stalls,
              "confirm an owned release retry and report the dropped write");
        reset();
        failRead = OTG_MASTER;
        readNumber = 3u;
        check(request_master(path) == FAULT && attempts[OTG_MASTER] == 2u && reads[OTG_MASTER] == 4u &&
                  !registers[OTG_MASTER], "a confirmed idle request must not be released twice");
        reset();
        failRead = dropWrite = OTG_MASTER;
        readNumber = 3u;
        nthDrop = 2u;
        check(request_master(path) == FAULT && attempts[OTG_MASTER] == 3u && !registers[OTG_MASTER],
              "an independent held sample permits one retry after a failed release read");
        reset();
        failWrite = corruptRead = OTG_MASTER;
        writeNumber = 2u;
        nthCorrupt = 3u;
        corruptMask = UINT32_MAX ^ OTG_LOCK ^ DCN(OTG_MASTER_LOCK_STATUS_MASK);
        check(request_master(path) == FAULT && attempts[OTG_MASTER] == 2u && registers[OTG_MASTER] == OTG_LOCK,
              "no retry on an unreadable request");
        check(request_master(path) == STATUS_DEVICE_BUSY && attempts[OTG_MASTER] == 2u,
              "a later call does not inherit ownership");
        reset();
        failWrite = path ? DCN(OTG0_V_TOTAL_MAX) : PITCH_REG;
        dropWrite = OTG_MASTER;
        nthDrop = 2u;
        check(request_master(path) == FAULT && !registers[OTG_MASTER] && attempts[OTG_MASTER] == 3u,
              "a failed payload still verifies release and preserves the first error");
        reset();
        stuckOtg = 1u;
        dropWrite = OTG_MASTER;
        nthDrop = 2u;
        check(request_master(path) == STATUS_IO_TIMEOUT && stalls == PHX_DCN_LOCK_STALL_MAX_US &&
                  !registers[OTG_MASTER] && attempts[OTG_MASTER] == 3u,
              "a release retry does not repeat the acknowledgement poll");
    }
}

static void master_handoff(void)
{
    D3DKMDT_VIDEO_SIGNAL_INFO original, target;
    unsigned i;
    setup_post();
    VALUE(HUBPREQ0_PRI_ADDR) = 0x200000u;
    dropWrite = OTG_MASTER;
    nthDrop = 2u;
    enable_post(STATUS_DEVICE_DATA_ERROR);
    check(!registers[OTG_MASTER] && attempts[OTG_MASTER] == 3u,
          "recover a dropped GOP flip release on the first attempt");
    enable_post(STATUS_SUCCESS);
    check(!registers[OTG_MASTER] && attempts[OTG_MASTER] == 3u,
          "accept a matching surface only after confirming release");

    setup_post();
    VALUE(HUBPREQ0_PRI_ADDR) = 0x200000u;
    failWrite = dropWrite = OTG_MASTER;
    writeNumber = 2u;
    nthDrop = 3u;
    enable_post(FAULT);
    check(registers[OTG_MASTER] == OTG_LOCK && attempts[OTG_MASTER] == 3u,
          "stop after a second failed release");
    for (i = 0u; i < 2u; ++i) enable_post(STATUS_DEVICE_BUSY);
    check(attempts[OTG_MASTER] == 3u && registers[OTG_MASTER] == OTG_LOCK,
          "a matching in-use address cannot authorize a later unlock");
    registers[OTG_MASTER] = 0u;
    enable_post(STATUS_SUCCESS);

    setup_post();
    VALUE(HUBPREQ0_PRI_ADDR) = 0x200000u;
    failRead = corruptRead = dropWrite = OTG_MASTER;
    nthDrop = 2u;
    readNumber = reads[OTG_MASTER] + 3u;
    nthCorrupt = readNumber + 1u;
    corruptMask = UINT32_MAX ^ OTG_LOCK ^ DCN(OTG_MASTER_LOCK_STATUS_MASK);
    enable_post(FAULT);
    enable_post(STATUS_DEVICE_BUSY);
    check(attempts[OTG_MASTER] == 2u && registers[OTG_MASTER] == OTG_LOCK,
          "two unknown reads cannot authorize a recovery write");
    registers[OTG_MASTER] = 0u;
    enable_post(STATUS_SUCCESS);

    setup_post();
    registers[OTG_MASTER] = OTG_LOCK;
    display.OtgLockCtlModified = TRUE;
    enable_post(STATUS_DEVICE_BUSY);
    check(!attempts[OTG_MASTER] && !attempts[DCN(OTG0_GLOBAL_CONTROL0)] && display.OtgLockCtlModified,
          "leave unknown controls intact on the fast path");
    registers[OTG_MASTER] = 0u;
    enable_post(STATUS_SUCCESS);

    setup_post();
    failRead = OTG_MASTER;
    readNumber = reads[OTG_MASTER] + 1u;
    enable_post(FAULT);
    check(!attempts[OTG_MASTER], "never clear an unknown request when the GOP address matches");
    enable_post(STATUS_SUCCESS);

    prepare_modes(&original, &target);
    stuckOtg = 1u;
    dropWrite = OTG_MASTER;
    nthDrop = 2u;
    check(PhoenixDcn314CommitRefreshMode(&dev, &target) == STATUS_IO_TIMEOUT &&
              !display.OtgTimingModified && !registers[OTG_MASTER],
          "an interrupted acquisition must release even before a timing write");
    stuckOtg = 0u;
    enable_post(STATUS_SUCCESS);
    check(!registers[OTG_MASTER], "do not hand off an outstanding timing request");
}

static void timing_blank_offset(void)
{
    D3DKMDT_VIDEO_SIGNAL_INFO original, target;
    const ULONG reg = DCN(HUBPREQ0_BLANK_OFFSET_0);
    prepare_modes(&original, &target);
    registers[reg] = 0x1234u;
    corruptRead = reg;
    corruptMask = UINT32_MAX ^ registers[reg];
    check(PhoenixDcn314CommitRefreshMode(&dev, &target) == STATUS_DEVICE_DATA_ERROR &&
              !attempts[reg] && registers[reg] == 0x1234u && !registers[OTG_MASTER] &&
              display.OtgTimingModified && display.ActiveRefreshIndex >= PHOENIX_DCN314_MAX_REFRESH_MODES,
          "never use all ones for a blank-offset read-modify-write");
    check(!PhoenixDcn314CommitRefreshMode(&dev, &original) &&
              (registers[reg] & DCN(BLANK_OFF0_H_BLANK_END_MASK)) == 0x1234u && !display.OtgTimingModified,
          "the prior mode keeps its original horizontal offset");
    prepare_modes(&original, &target);
    registers[reg] = 0x80001234u;
    failRead = reg;
    check(PhoenixDcn314CommitRefreshMode(&dev, &target) == FAULT && !attempts[reg] &&
              registers[reg] == 0x80001234u && !registers[OTG_MASTER],
          "do not consume a failing blank-offset read");
    check(!PhoenixDcn314CommitRefreshMode(&dev, &target) &&
              (registers[reg] & ~DCN(BLANK_OFF0_V_BLANK_END_MASK)) == 0x80001234u,
          "update only the vertical field after a valid retry");
}

static void master_lock(void)
{
    BOOLEAN changed;
    unsigned i, before, previous;
    static const ULONG words[] = { DCN(OTG0_GLOBAL_CONTROL0), DCN(OTG0_GLOBAL_CONTROL1),
                                   DCN(OTG0_GLOBAL_CONTROL2), DCN(OTG0_VUPDATE_KEEPOUT) };
    static const ULONG unrelated[] = { 0x8000u, 0x80000000u, 0x00010000u, 0x00000001u };
    static const ULONG owned[] = { 1u, 1u, DCN(OTG_GLOBAL_UPDATE_LOCK_EN_MASK), DCN(OTG_VUPDATE_KEEPOUT_EN_MASK) };

    master_ownership();
    master_handoff();
    timing_blank_offset();
    clean_master_snapshot();
    scanMock.irql = DISPATCH_LEVEL;
    check(run_reset(&changed) == STATUS_INVALID_DEVICE_STATE && !changed && !writes,
          "never enter the long passive poll at raised IRQL");
    clean_master_snapshot();
    failWrite = OTG_MASTER;
    check(run_reset(&changed) == FAULT && !changed && attempts[OTG_MASTER] == 1u && reads[OTG_MASTER] == 1u,
          "no cleanup after a refused passive master request");
    clean_master_snapshot();
    failRead = failWrite = OTG_MASTER;
    readNumber = writeNumber = 2u;
    check(run_reset(&changed) == FAULT && !changed && !display.HwAccessLost && !registers[OTG_MASTER] &&
          !attempts[SURFACE] && attempts[OTG_MASTER] == 3u, "recover one failed passive release without a payload");
    clean_master_snapshot();
    stuckOtg = 1u;
    failWrite = OTG_MASTER;
    writeNumber = 2u;
    check(run_reset(&changed) == STATUS_IO_TIMEOUT && !changed && !registers[OTG_MASTER] &&
          stalls == PHX_DCN_PASSIVE_LOCK_MAX_US && dev.DcnLockTimeouts == 1u,
          "preserve the first timeout and cap the final passive step");
    clean_master_snapshot();
    failRead = failWrite = dropWrite = OTG_MASTER;
    readNumber = writeNumber = 2u;
    nthDrop = 3u;
    check(run_reset(&changed) == FAULT && !changed && display.FatalStartMutation && display.HwAccessLost &&
          registers[OTG_MASTER] && !snap.LockControlsWritten && attempts[OTG_MASTER] == 3u,
          "refuse fallback on an unresolved master without a changed control");
    before = writes;
    previous = readCount;
    check(rollback() == STATUS_DEVICE_NOT_READY && writes == before && readCount == previous,
          "do not submit a rollback payload through a lost master");
    capture();
    failWrite = dropWrite = OTG_MASTER;
    writeNumber = 2u;
    nthDrop = 3u;
    check(run_reset(&changed) == FAULT && changed && display.FatalStartMutation &&
          display.HwAccessLost && registers[OTG_MASTER] && !reads[DCN(DSCL0_DSCL_UPDATE)],
          "an unresolved release after a plane update blocks further access");
    clean_master_snapshot();
    failWrite = corruptRead = OTG_MASTER;
    writeNumber = 2u;
    nthCorrupt = 3u;
    corruptMask = UINT32_MAX ^ OTG_LOCK ^ DCN(OTG_MASTER_LOCK_STATUS_MASK);
    check(run_reset(&changed) == FAULT && display.FatalStartMutation &&
          attempts[OTG_MASTER] == 2u, "an unreadable master cannot authorize a recovery write");
    clean_master_snapshot();
    plan.NeedsDsclMemPowerOn = 1u;
    registers[OTG_MASTER] = DCN(OTG_MASTER_LOCK_MASK);
    check(run_reset(&changed) == STATUS_DEVICE_BUSY && !changed &&
          !attempts[DCN(DSCL0_DSCL_MEM_PWR_CTRL)] && !attempts[OTG_MASTER],
          "leave scaler power alone while another master owns the lock");
    clean_master_snapshot();
    plan.NeedsDsclMemPowerOn = 1u;
    registers[OTG_MASTER] = 0xffffffffu;
    check(run_reset(&changed) == STATUS_DEVICE_DATA_ERROR && !changed &&
          !attempts[DCN(DSCL0_DSCL_MEM_PWR_CTRL)] && !attempts[OTG_MASTER],
          "no scaler power write on an unreadable master");
    clean_master_snapshot();
    plan.NeedsDsclMemPowerOn = 1u;
    check(run_reset(&changed) == STATUS_SUCCESS && changed &&
          attempts[DCN(DSCL0_DSCL_MEM_PWR_CTRL)] == 1u && attempts[OTG_MASTER] == 2u,
          "an idle master permits scaler power and lock acquisition");
    clean_master_snapshot();
    for (unsigned index = 0u; index < 2u; ++index) {
        ULONG reg = index ? DCN(HUBP0_DCHUBP_CNTL) : DCN(ODM0_OPTC_INPUT_GLOBAL_CONTROL);
        clean_master_snapshot();
        /* RQ programs HUBP once before the clear. Inject the error on the clear itself. */
        const ULONG beforeClear = index;
        corruptRead = reg;
        nthCorrupt = reads[reg] + 1u;
        corruptMask = 0xffffffffu ^ (index ? Bc250PhxDcn314PreserveHubpCntlForBypass(snap.DchubpCntl) : registers[reg]);
        check(run_reset(&changed) == STATUS_DEVICE_DATA_ERROR && attempts[reg] == beforeClear && !registers[OTG_MASTER],
              "an absent underflow register cannot supply a write value");
        clean_master_snapshot();
        failWrite = reg;
        writeNumber = beforeClear + 1u;
        check(run_reset(&changed) == FAULT && !registers[OTG_MASTER],
              "a failed underflow clear releases the master and keeps the error");
        clean_master_snapshot();
        failRead = reg;
        readNumber = reads[reg] + 1u;
        check(run_reset(&changed) == FAULT && attempts[reg] == beforeClear && !registers[OTG_MASTER],
              "a failed underflow read stops the clear and releases the master");
        clean_master_snapshot();
        registers[DCN(OTG0_STATUS_FRAME_COUNT)] = 0xfffffffeu - index;
        check(run_reset(&changed) == STATUS_DEVICE_DATA_ERROR && !registers[OTG_MASTER],
              "an absent frame counter cannot confirm the active plane");
    }
    clean_master_snapshot();
    failWrite = SURFACE;
    dropWrite = OTG_MASTER;
    nthDrop = 2u;
    check(run_reset(&changed) == FAULT && !registers[OTG_MASTER] && !display.HwAccessLost,
          "preserve a payload error after a dropped release and successful recovery");
    clean_master_snapshot();
    dropWrite = OTG_MASTER;
    nthDrop = 2u;
    check(run_reset(&changed) == STATUS_DEVICE_DATA_ERROR && changed && !registers[OTG_MASTER] &&
          !reads[DCN(DSCL0_DSCL_UPDATE)] && !display.HwAccessLost,
          "reject a dropped release before polling the latch");
    check(!rollback(), "a confirmed release permits rollback");
    clean_master_snapshot();
    failRead = OTG_MASTER;
    readNumber = 3u;
    check(run_reset(&changed) == FAULT && changed && attempts[OTG_MASTER] == 2u &&
          !display.HwAccessLost, "a confirmed zero request needs no second release");
    clean_master_snapshot();
    corruptRead = OTG_MASTER;
    nthCorrupt = 3u;
    corruptMask = DCN(OTG_MASTER_LOCK_STATUS_MASK);
    check(!run_reset(&changed), "the status bit can lag a cleared request");
    clean_master_snapshot();
    corruptRead = OTG_MASTER;
    nthCorrupt = 3u;
    corruptMask = UINT32_MAX;
    check(run_reset(&changed) == STATUS_DEVICE_DATA_ERROR && attempts[OTG_MASTER] == 2u &&
          !display.HwAccessLost, "reject all ones even after the master was released");

    for (i = 0; i < 3u; ++i) {
        clean_master_snapshot();
        stuckOtg = 1u;
        corruptRead = OTG_MASTER;
        nthCorrupt = 2u;
        corruptMask = UINT32_MAX ^ OTG_LOCK;
        if (i == 0) check(run_reset(&changed) == STATUS_DEVICE_DATA_ERROR && !changed, "invalid passive ACK");
        if (i == 1) check(locked_flip(&changed) == STATUS_DEVICE_DATA_ERROR && !changed, "invalid flip ACK");
        if (i == 2) check(set_vertical_timing(FALSE) == STATUS_DEVICE_DATA_ERROR, "invalid timing ACK");
        check(!attempts[SURFACE] && !attempts[DCN(OTG0_V_TOTAL)] && !registers[OTG_MASTER] && !stalls,
              "an absent register cannot acknowledge a request");
        clean_master_snapshot();
        dropWrite = corruptRead = OTG_MASTER;
        nthCorrupt = 2u;
        corruptMask = DCN(OTG_MASTER_LOCK_STATUS_MASK);
        if (i == 0) check(run_reset(&changed) == STATUS_IO_TIMEOUT && !changed, "stale passive ACK");
        if (i == 1) check(locked_flip(&changed) == STATUS_IO_TIMEOUT && !changed, "stale flip ACK");
        if (i == 2) check(set_vertical_timing(FALSE) == STATUS_IO_TIMEOUT, "stale timing ACK");
        check(stalls == (i ? PHX_DCN_LOCK_STALL_MAX_US : PHX_DCN_PASSIVE_LOCK_MAX_US) &&
              dev.DcnLockTimeouts == 1u && !attempts[SURFACE] && !attempts[DCN(OTG0_V_TOTAL)],
              "a stale ACK alone cannot authorize a payload");
    }
    reset();
    dropWrite = OTG_MASTER;
    nthDrop = 2u;
    check(locked_flip(&changed) == STATUS_DEVICE_DATA_ERROR && changed, "detect a dropped flip release");
    reset();
    stuckOtg = 1u;
    failWrite = OTG_MASTER;
    writeNumber = 2u;
    check(locked_flip(&changed) == STATUS_IO_TIMEOUT && stalls == PHX_DCN_LOCK_STALL_MAX_US && !changed,
          "the flip timeout takes priority over an unlock failure");

    for (i = 0u; i < 4u; ++i) {
        reset();
        VALUE(OTG0_VUPDATE_KEEPOUT) = DCN(OTG_VUPDATE_KEEPOUT_EN_MASK);
        corruptRead = words[i];
        nthCorrupt = 2u;
        corruptMask = unrelated[i];
        check(!PhxDcnClearOtgLockControls(&testKmd, &display, &display.OtgLockCtlModified),
              "ignore unrelated bits in a lock readback");
        reset();
        VALUE(OTG0_VUPDATE_KEEPOUT) = DCN(OTG_VUPDATE_KEEPOUT_EN_MASK);
        corruptRead = words[i];
        nthCorrupt = 2u;
        corruptMask = owned[i];
        check(PhxDcnClearOtgLockControls(&testKmd, &display, &display.OtgLockCtlModified) == STATUS_DEVICE_DATA_ERROR,
              "compare every owned lock field");
        reset();
        display.OtgLockCtlModified = TRUE;
        registers[words[i]] = unrelated[i] | owned[i];
        check(!PhxDcnRestoreOtgLockControls(&testKmd, &display) && registers[words[i]] == unrelated[i],
              "preserve current unrelated values across a restore");
        reset();
        display.OtgLockCtlModified = TRUE;
        registers[words[i]] = UINT32_MAX;
        check(PhxDcnRestoreOtgLockControls(&testKmd, &display) == STATUS_DEVICE_DATA_ERROR &&
              display.OtgLockCtlModified && !attempts[words[i]], "never merge an unavailable control");
    }
    reset();
    display.OtgLockCtlModified = TRUE;
    display.GopOtgVupdateKeepout = DCN(OTG_VUPDATE_KEEPOUT_EN_MASK);
    corruptRead = words[3];
    nthCorrupt = 2u;
    corruptMask = UINT32_MAX ^ DCN(OTG_VUPDATE_KEEPOUT_EN_MASK);
    check(PhxDcnRestoreOtgLockControls(&testKmd, &display) == STATUS_DEVICE_DATA_ERROR &&
          display.OtgLockCtlModified, "all ones cannot confirm even an expected enabled field");
}

static void accept_plane(void)
{
    ULONG before = writes, delay = stalls, readsBefore = readCount;
    scanMock.irql = 15u;
    PhoenixDcn314CommitBlankLift(&dev);
    scanMock.irql = PASSIVE_LEVEL;
    check(writes == before && stalls == delay && readCount == readsBefore &&
              !display.BacklightLock && !panelLock, "no MMIO, waits or locks at DIRQL");
}

static void prepare_plane(void)
{
    setup_panel(0x000c0fa0u, 24320u);
    check(!power(PowerDeviceD3), "suspend before first-plane test");
    dev.CommitBlankPending = 1u;
    check(!power(PowerDeviceD0) && !active_duty(), "dark until the next hardware plane");
    accept_plane();
    check(panelPending && dev.DcnBlanked && display.Blanked && dev.CommitBlankPending,
          "the accepted plane still needs confirmation");
}

/* Keep the plane ready so that the level check alone stops a wake. */
static void backlight_irql(void)
{
    static const unsigned levels[] = { PASSIVE_LEVEL, APC_LEVEL, DISPATCH_LEVEL, 15u };
    unsigned i;
    for (i = 0; i < sizeof(levels) / sizeof(levels[0]); ++i) {
        unsigned locks, before, readsBefore, writesBefore, delays;
        reset();
        check(level(72) == 0 && PhxDcnPwmModified(&display), "change duty before the restore");
        locks = planeMock.locks;
        scanMock.irql = levels[i];
        check(PhxDcnRestoreGopBacklight(&testKmd, &display, FALSE) == STATUS_SUCCESS &&
                  !PhxDcnPwmModified(&display) && !display.BacklightLock &&
                  planeMock.locks == locks + (levels[i] <= APC_LEVEL ? 1u : 0u),
              "only a restore at or below APC level takes the backlight mutex");
        scanMock.irql = PASSIVE_LEVEL;

        if (levels[i] == PASSIVE_LEVEL) continue;
        prepare_plane();
        check(PhxDcnPlaneReady(&dev, &display), "a ready plane permits the passive wake path");
        locks = planeMock.locks;
        before = logs;
        readsBefore = readCount;
        writesBefore = writes;
        delays = stalls;
        scanMock.irql = levels[i];
        PhoenixDcn314PanelWake(&dev);
        scanMock.irql = PASSIVE_LEVEL;
        check(logs == before && readCount == readsBefore && writes == writesBefore &&
                  stalls == delays && planeMock.locks == locks && !panelLock && panelPending &&
                  PhxDcnPlaneReady(&dev, &display),
              "above passive level leave a ready plane and its wake request untouched");
    }
}

/* Check one confirmation, independently of the worker's retry policy. */
static void first_plane_samples(void)
{
    const ULONG control = DCN(DPG0_CONTROL), status = DCN(DPG0_STATUS);
    ULONG pass, sample;
    for (pass = 1u; pass <= 2u; ++pass) {
        for (sample = 0u; sample < 3u; ++sample) {
            ULONG controls, latches, before;
            NTSTATUS result;
            prepare_plane();
            controls = reads[control];
            latches = reads[status];
            before = writes;
            corruptRead = sample ? status : control;
            nthCorrupt = reads[corruptRead] + pass;
            /* The first write clears CONTROL. STATUS starts and stays clear. */
            corruptMask = sample == 2u ? DCN(DPG_STATUS_DBUF_PENDING_MASK) : UINT32_MAX;
            if (pass == 1u && !sample) corruptMask ^= registers[control];
            result = PhxDcnConfirmPlane(&testKmd, &display);
            check(result == (sample == 2u ? STATUS_IO_TIMEOUT : STATUS_DEVICE_DATA_ERROR),
                  "distinguish an absent DPG register from a pending latch");
            check(reads[control] == controls + pass && reads[status] == latches + pass &&
                      writes == before + pass - 1u && !active_duty(),
                  "stop confirmation at the invalid pair without another DPG write");
        }
    }
}

static void first_plane_interleavings(void)
{
    const ULONG control = DCN(DPG0_CONTROL), status = DCN(DPG0_STATUS);
    ULONG atLock, controls, latches, locks, before, duty, messages;
    for (atLock = 0u; atLock < 2u; ++atLock) {
        prepare_plane();
        controls = reads[control];
        latches = reads[status];
        locks = planeMock.locks;
        before = writes;
        duty = attempts[PWM_CNTL];
        messages = logs;
        scanMock.capturePanelLog = 1u;
        if (atLock) planeMock.resetAtLock = locks + 1u;
        else planeMock.resetAtStatus = latches + 2u;
        run_panel();
        check(reads[control] == controls + 2u && reads[status] == latches + 2u &&
                  !registers[control] && planeMock.locks == locks + atLock,
              "cancelled DPG readback stops before the backlight mutex");
        check(dev.CommitBlankPending == 1u && dev.DcnBlanked && display.Blanked &&
                  writes == before + 1u && attempts[PWM_CNTL] == duty && !active_duty() &&
                  display.PwmWake != PhxPwmIdle,
              "a reset before the locked recheck must not touch PWM or release the hold");
        check(logs == messages + 1u && !strcmp(scanMock.panelLog, atLock ?
                  "phx-dcn314: panel wake skipped at backlight recheck" :
                  "phx-dcn314: panel wake skipped after plane check status=0x00000000"),
              "one wake record identifies the cancelled check");
        scanMock.capturePanelLog = 0u;
        accept_plane();
        run_panel();
        check(!dev.CommitBlankPending && !dev.DcnBlanked && !display.Blanked &&
                  active_duty() == 24320u && attempts[PWM_CNTL] == duty + 1u,
              "only the next accepted plane restores the saved level");
    }

    /* A reset also disarms PlaneFailed's own compare-exchange. Access loss
     * leaves the accepted hold intact, exposing a stale exhaustion attempt. */
    prepare_plane();
    registers[status] = DCN(DPG_STATUS_DBUF_PENDING_MASK);
    scanMock.capturePanelLog = 1u;
    planeMock.lossAtStatus = reads[status] + 3u;
    before = writes;
    messages = logs;
    locks = planeMock.locks;
    run_panel();
    check(display.HwAccessLost && panelClosed && reads[status] == planeMock.lossAtStatus &&
              dev.CommitBlankPending == 2u && dev.DcnBlanked && display.Blanked &&
              writes == before && planeMock.locks == locks,
          "access loss at the final sample cancels exhaustion without a PWM-off attempt");
    check(logs == messages + 1u && !strcmp(scanMock.panelLog,
              "phx-dcn314: panel wake skipped after plane check status=0xFFFFFFFB"),
          "one wake record reports the timeout at access loss");
    scanMock.capturePanelLog = 0u;
}

static void first_plane_confirmation(void)
{
    const ULONG control = DCN(DPG0_CONTROL);
    const ULONG status = DCN(DPG0_STATUS);
    ULONG i, before, pwm, count;
    prepare_plane();
    before = writes;
    panelBusy = 1u;
    scanMock.irql = 15u;
    check(PhoenixDcn314RestorePostDisplaySerialized(&dev) == STATUS_DEVICE_BUSY &&
              panelClosed && writes == before, "no concurrent GOP restore during panel work");
    panelBusy = 0u;
    scanMock.irql = PASSIVE_LEVEL;
    prepare_plane();
    (void)PhoenixDcn314Stop(&dev);
    check(panelClosed && !panelPending, "stop drains accepted work before restore");

    setup_panel(0x000c0fa0u, 24320u);
    dev.CommitBlankPending = 1u;
    dev.VidPnFlipEnabled = FALSE;
    accept_plane();
    check(!panelPending && dev.CommitBlankPending == 1u, "software-only flip cannot release a hold");

    for (i = 0; i < 12; ++i) {
        prepare_plane();
        before = attempts[control];
        pwm = attempts[PWM_CNTL];
        if (i == 0) { dropWrite = control; nthDrop = before + 1u; }
        if (i == 1) { failWrite = control; writeNumber = before + 1u; }
        if (i == 2) registers[status] = DCN(DPG_STATUS_DBUF_PENDING_MASK);
        if (i == 3) registers[status] = 0xffffffffu;
        if (i >= 4 && i <= 7) {
            failRead = (i & 1u) ? status : control;
            readNumber = reads[failRead] + (i >= 6 ? 2u : 1u);
        }
        if (i == 8 || i == 9) {
            corruptRead = control;
            nthCorrupt = reads[control] + (i == 8 ? 1u : 2u);
            corruptMask = 0xffffffffu ^ (i == 8 ? registers[control] : 0u);
        }
        if (i == 10 || i == 11) {
            corruptRead = status;
            nthCorrupt = reads[status] + (i == 10 ? 1u : 2u);
            corruptMask = DCN(DPG_STATUS_DBUF_PENDING_MASK);
        }
        count = logs;
        run_panel();
        if (i == 2 || i == 3) {
            check(dev.CommitBlankPending && dev.DcnBlanked && display.Blanked &&
                      !active_duty() && attempts[PWM_CNTL] == pwm && attempts[control] == before &&
                      logs > count, "exhaustion stays dark and explains why");
            count = panelRequests;
            registers[status] = 0u;
            accept_plane();
            check(!panelPending && panelRequests == count, "do not retry forever on flips");
        } else {
            if (i >= 10) check(attempts[control] == before + 1u,
                               "wait for a pending latch without programming it twice");
            check(!dev.CommitBlankPending && !dev.DcnBlanked && !display.Blanked &&
                      !registers[control] && active_duty() == 24320u &&
                      attempts[control] <= before + 2u, "retry a transient fault without another flip");
        }
    }

    for (i = 0u; i < 2u; ++i) {
        setup_panel(0x000c0fa0u, 24320u);
        check(!PhoenixDcn314SetVisibility(&dev, FALSE), "hold an already lit panel");
        dev.CommitBlankPending = 1u;
        if (i) check(!power(PowerDeviceD0), "a redundant D0 does not imply zero PWM");
        accept_plane();
        registers[status] = DCN(DPG_STATUS_DBUF_PENDING_MASK);
        run_panel();
        check(dev.CommitBlankPending && !active_duty() && display.CurrentBrightness == 38u,
              "failed DPG needs hardware zero, not the slider minimum");
        registers[status] = 0u;
        check(!visible(TRUE) && active_duty() == 24320u, "a new OS grant restores the original level");
    }

    prepare_plane();
    failWrite = PWM_CNTL;
    writeNumber = attempts[PWM_CNTL] + 1u;
    run_panel();
    check(!dev.CommitBlankPending && active_duty() == 24320u,
          "retry an interrupted brightness restore without another D0");

    for (i = 0; i < 7; ++i) {
        prepare_plane();
        if (i == 0) dev.CommitBlankPending = 1u;
        if (i == 1) check(!visible(FALSE), "OS hide cancels the plane");
        if (i == 2) check(!power(PowerDeviceD3), "power off before passive confirmation");
        if (i == 3) display.HwAccessLost = TRUE;
        if (i == 4) dev.StartVisibilityPending = 1u;
        if (i == 5) display.Unwound = TRUE;
        if (i == 6) dev.DcnWriteEnabled = FALSE;
        before = writes;
        run_panel();
        check(writes == before && !active_duty(), "a stale request cannot wake a panel");
        if (i == 2) {
            check(!power(PowerDeviceD0), "later D0 after accepted plane");
            run_panel();
            check(!dev.CommitBlankPending && active_duty() == 24320u, "resume the accepted plane");
        }
        if (i == 0) {
            accept_plane();
            run_panel();
            check(!dev.CommitBlankPending && active_duty() == 24320u, "only the new plane can wake");
        }
    }
}

static void monitor_commit_hold(void)
{
    ULONG i, before, pwm;

    for (i = 0u; i < 5u; ++i) {
        setup_panel(0x000c0fa0u, 24320u);
        if (i && i != 3) check(!power(PowerDeviceD3), "suspend before commit");
        check(!PhoenixDcn314SetVisibility(&dev, FALSE), "internal commit blank");
        dev.CommitBlankPending = 1u;
        if (i == 2) check(!power(PowerDeviceD3), "a repeated standby is not a new commit");
        if (i == 4) check(!power(PowerDeviceD0) && dev.CommitBlankPending, "power on before the next cycle");
        if (i >= 3) check(!power(PowerDeviceD3) && dev.CommitBlankPending, "standby precedes the first plane");
        before = attempts[DCN(DPG0_CONTROL)];
        pwm = attempts[PWM_CNTL];
        check(!power(PowerDeviceD0) && !power(PowerDeviceD0) && dev.CommitBlankPending &&
                  dev.SourceVisible && display.Blanked && dev.DcnBlanked &&
                  (VALUE(DPG0_CONTROL) & DCN(DPG_CONTROL_EN_MASK)) &&
                  attempts[DCN(DPG0_CONTROL)] == before && attempts[PWM_CNTL] == pwm,
              "D0 cannot release a pending plane or issue a PWM write");
        lift_first_plane();
        check(!VALUE(DPG0_CONTROL) && active_duty() == 24320u,
              "restore brightness after the first plane without another D0");
        check(!power(PowerDeviceD0) && !VALUE(DPG0_CONTROL) && active_duty() == 24320u,
              "a passive D0 can wake the confirmed plane");
    }
}

static void monitor_dpg_faults(void)
{
    ULONG i;
    const ULONG control = DCN(DPG0_CONTROL);

    for (i = 0u; i < 2u; ++i) {
        setup_panel(0x000c0fa0u, 24320u);
        if (i) failWrite = control;
        else dropWrite = control;
        check(visible(FALSE) == (i ? FAULT : STATUS_DEVICE_DATA_ERROR) && dev.SourceVisible &&
                  !dev.DcnBlanked && !display.Blanked && !registers[control],
              "an ineffective hide leaves a visible source in video mode");
        check(!PhxDcnBrightnessSet(&dev, 70) && active_duty() == 44800u,
              "an ineffective hide cannot strand brightness control");

        setup_panel(0x000c0fa0u, 24320u);
        if (i) failWrite = control;
        else dropWrite = control;
        check(!power(PowerDeviceD3) && dev.SourceVisible && !dev.DcnBlanked &&
                  !display.Blanked && !registers[control] && !active_duty() && PhxDcnMonitorOff(&display),
              "D3 can turn off PWM without claiming a failed blank");
        check(!power(PowerDeviceD0) && active_duty() == 24320u, "recover after ineffective standby blank");
    }
    setup_panel(0x000c0fa0u, 24320u);
    failRead = control;
    check(visible(FALSE) == FAULT && dev.SourceVisible && display.Blanked && dev.DcnBlanked &&
              (registers[control] & DCN(DPG_CONTROL_EN_MASK)) &&
              PhxDcnBrightnessSet(&dev, 70) == STATUS_DEVICE_NOT_READY,
          "an unreadable blank after an accepted write still blocks brightness");
    check(!visible(TRUE) && !dev.DcnBlanked && !display.Blanked &&
              !PhxDcnBrightnessSet(&dev, 70), "a verified visibility grant resolves an uncertain blank");
}

/* Deliver a newer WDDM request before the queued monitor callback takes
 * the interrupt lock. Neither invocation enters a nested callback. */
static NTSTATUS override_before_monitor(PVOID handle, BOOLEAN (*callback)(PVOID), PVOID context,
                                       ULONG message, BOOLEAN *result)
{
    const PHX_DCN_VSYNC_CHANGE *queued = (const PHX_DCN_VSYNC_CHANGE *)context;
    dev.Dxgk.DxgkCbSynchronizeExecution = timing_sync;
    check(!PhoenixDcn314VsyncEnable(&dev, queued->On ? FALSE : TRUE), "accept a newer interrupt request");
    return timing_sync(handle, callback, context, message, result);
}

static NTSTATUS refuse_monitor_sync(PVOID handle, BOOLEAN (*callback)(PVOID), PVOID context,
                                    ULONG message, BOOLEAN *result)
{
    if (handle != &dev || callback == NULL || context == NULL || message || !result) abort();
    *result = FALSE;
    return FAULT;
}

/* Inject a caller outside the DDI contract. No retry by Windows is assumed. */
static void refuse_monitor_power(ULONG irql, DEVICE_POWER_STATE state)
{
    unsigned char adapter[sizeof(dev)], panel[sizeof(display)];
    ULONG before = writes, samples = readCount, calls = syncCalls, requests = panelRequests;

    memcpy(adapter, &dev, sizeof(dev));
    memcpy(panel, &display, sizeof(display));
    scanMock.irql = irql;
    check(power(state) == STATUS_INVALID_DEVICE_STATE && writes == before && readCount == samples &&
              syncCalls == calls && panelRequests == requests && !panelLock &&
              !memcmp(adapter, &dev, sizeof(dev)) && !memcmp(panel, &display, sizeof(display)),
          "an invalid LEN0001 power call leaves all monitor and interrupt state intact");
    scanMock.irql = PASSIVE_LEVEL;
}

static void monitor_passive_retry(void)
{
    const ULONG irq = DCN(OTG0_GLOBAL_SYNC_STATUS), enabled = DCN(GSS_VUPDATE_NO_LOCK_INT_EN);
    ULONG irql;

    for (irql = APC_LEVEL; irql <= DISPATCH_LEVEL; ++irql) {
        setup_panel(0x000c0fa0u, 24320u);
        timing_pair(PASSIVE_LEVEL, 12u);
        check(!PhoenixDcn314VsyncEnable(&dev, TRUE) && (registers[irq] & enabled),
              "arm VSync before the invalid D3 call");
        refuse_monitor_power(irql, PowerDeviceD3);
        check(!power(PowerDeviceD3) && display.PwmWake == PhxPwmSuspendedTarget &&
                  display.SavedBrightness == 38u && !active_duty() && dev.DcnBlanked && display.Blanked &&
                  (VALUE(DPG0_CONTROL) & DCN(DPG_CONTROL_EN_MASK)) && display.MonitorSavedVsyncArmed &&
                  !display.VsyncArmed && !dev.DcnVsyncArmed && !(registers[irq] & enabled),
              "passive D3 saves brightness and VSync after refusal");
        refuse_monitor_power(irql, PowerDeviceD0);
        check(!power(PowerDeviceD0) && display.PwmWake == PhxPwmIdle && active_duty() == 24320u &&
                  !dev.DcnBlanked && !display.Blanked && !VALUE(DPG0_CONTROL) &&
                  !display.MonitorSavedVsyncArmed && display.VsyncArmed && dev.DcnVsyncArmed &&
                  (registers[irq] & enabled), "passive D0 restores the complete monitor state after refusal");

        /* The defensive refusal is specific to LEN0001. */
        reset();
        dev.SourceVisible = TRUE;
        scanMock.irql = irql;
        check(display.PwmProfile == PhxPwmGeneric && !power(PowerDeviceD3) && PhxDcnMonitorOff(&display) &&
                  !power(PowerDeviceD0) && !PhxDcnMonitorOff(&display),
              "preserve generic monitor power handling");
        scanMock.irql = PASSIVE_LEVEL;
    }
}

static void monitor_vsync_retry(void)
{
    const ULONG irq = DCN(OTG0_GLOBAL_SYNC_STATUS);
    const ULONG enabled = DCN(GSS_VUPDATE_NO_LOCK_INT_EN);
    ULONG i, before;

    for (i = 0u; i < 10u; ++i) {
        ULONG callbackApplied = i == 9 ? 1u : 0u;
        ULONG restore = i == 7 ? 0u : 1u;
        setup_panel(0x000c0fa0u, 24320u);
        timing_pair(PASSIVE_LEVEL, 12u);
        check(!PhoenixDcn314VsyncEnable(&dev, TRUE) && !power(PowerDeviceD3) &&
                  display.MonitorSavedVsyncArmed && !display.VsyncArmed && !dev.DcnVsyncArmed &&
                  !(registers[irq] & enabled), "standby records and disarms a verified VSync");
        before = attempts[irq];
        if (i == 0 || i == 1 || i == 6 || i == 7) {
            failRead = irq;
            readNumber = reads[irq] + (i == 1 ? 2u : 1u);
        } else if (i == 2) {
            failWrite = irq;
            writeNumber = before + 1u;
        } else if (i == 3) {
            dropWrite = irq;
            nthDrop = before + 1u;
        } else if (i == 4 || i == 5) {
            corruptRead = irq;
            nthCorrupt = reads[irq] + (i == 4 ? 1u : 2u);
            corruptMask = UINT32_MAX ^ registers[irq] ^ (i == 5 ? enabled : 0u);
        } else if (i == 8) {
            dev.Dxgk.DxgkCbSynchronizeExecution = NULL;
        } else {
            syncResult = FAULT;
        }
        check(!power(PowerDeviceD0) && display.MonitorSavedVsyncArmed &&
                  display.VsyncArmed == callbackApplied && dev.DcnVsyncArmed == callbackApplied,
              "an unconfirmed D0 retains the pending interrupt request");
        if (i == 4) check(attempts[irq] == before, "all ones cannot supply a VSync write template");
        if (i == 6) check(!power(PowerDeviceD3) && display.MonitorSavedVsyncArmed,
                          "a second standby preserves a failed resume");
        if (i == 7) check(!PhoenixDcn314VsyncEnable(&dev, FALSE) && !display.MonitorSavedVsyncArmed,
                          "an explicit disable supersedes a pending enable");
        dev.Dxgk.DxgkCbSynchronizeExecution = timing_sync;
        syncResult = STATUS_SUCCESS;
        before = attempts[irq];
        check(!power(PowerDeviceD0) && !display.MonitorSavedVsyncArmed &&
                  attempts[irq] == before + restore && display.VsyncArmed == restore &&
                  dev.DcnVsyncArmed == restore && (registers[irq] & enabled) == (restore ? enabled : 0u),
              "D0 retries the outstanding VSync intent once");
        before = attempts[irq];
        check(!power(PowerDeviceD0) && attempts[irq] == before, "D0 after recovery is idempotent");
    }

    setup_panel(0x000c0fa0u, 24320u);
    timing_pair(PASSIVE_LEVEL, 12u);
    check(!PhoenixDcn314VsyncEnable(&dev, TRUE) && !power(PowerDeviceD3),
          "prepare pending resume before an interrupt override");
    dev.Dxgk.DxgkCbSynchronizeExecution = override_before_monitor;
    before = attempts[irq];
    check(!power(PowerDeviceD0) && !power(PowerDeviceD0) && !display.MonitorSavedVsyncArmed &&
              !display.VsyncArmed && !dev.DcnVsyncArmed && !(registers[irq] & enabled) &&
              attempts[irq] == before + 1u, "a queued D0 cannot override a newer disable");

    setup_panel(0x000c0fa0u, 24320u);
    timing_pair(PASSIVE_LEVEL, 12u);
    dev.Dxgk.DxgkCbSynchronizeExecution = override_before_monitor;
    check(!power(PowerDeviceD3) && display.MonitorSavedVsyncArmed && !(registers[irq] & enabled),
          "standby must save an enable delivered before the interrupt lock");
    check(!power(PowerDeviceD0) && display.VsyncArmed && dev.DcnVsyncArmed && (registers[irq] & enabled),
          "restore the last enable on wake");

    for (i = 0u; i < 2u; ++i) {
        setup_panel(0x000c0fa0u, 24320u);
        timing_pair(PASSIVE_LEVEL, 12u);
        check(!PhoenixDcn314VsyncEnable(&dev, TRUE), "prepare standby fallback");
        dev.Dxgk.DxgkCbSynchronizeExecution = i ? refuse_monitor_sync : NULL;
        check(!power(PowerDeviceD3) && display.MonitorSavedVsyncArmed && display.VsyncArmed == i,
              "both direct disable and synchronization refusal retain the interrupt request");
        dev.Dxgk.DxgkCbSynchronizeExecution = timing_sync;
        before = attempts[irq];
        check(!power(PowerDeviceD0) && attempts[irq] == before + 1u && display.VsyncArmed &&
                  !display.MonitorSavedVsyncArmed, "verify a single enable after fallback");
    }

    setup_panel(0x000c0fa0u, 24320u);
    registers[irq] = UINT32_MAX;
    check(!power(PowerDeviceD3) && !attempts[irq], "direct standby rejects an absent VSync register");
}

static void otg_invalidation_fail_closed_and_recovery(void)
{
    const ULONG irqReg = DCN(OTG0_GLOBAL_SYNC_STATUS);
    const ULONG enabled = DCN(GSS_VUPDATE_NO_LOCK_INT_EN);
    unsigned caller;

    /* Callers 2, 3, and 4:
     *   0 = PhxDcnRestoreCore with HwAccessLost=TRUE, !Serialized
     *   1 = PhxDcnRestoreCore with !HwAccessLost, !Serialized
     *   2 = PhoenixDcn314MarkAccessLost */
    for (caller = 0u; caller < 3u; ++caller) {
        LONG oldGen;
        ULONG token = 5u + (caller * 2u);

        setup_post();
        scanMock.irql = PASSIVE_LEVEL;
        Bc250OtgBind(dev.Otg, &dev.OtgActiveMask, 0u, 0x250001u, 0u);
        oldGen = dev.Otg[0].RouteGen;
        dev.Otg[0].PendingAckGen = oldGen;
        dev.Otg[0].LatchedGenToken = token;
        dev.Dxgk.DxgkCbSynchronizeExecution = refuse_monitor_sync;
        registers[irqReg] = 0u;

        if (caller == 0u) {
            display.HwAccessLost = TRUE;
            check(PhxDcnRestoreCore(&dev, FALSE) == STATUS_DEVICE_NOT_READY,
                  "caller 2 (HwAccessLost restore) reports device not ready");
        } else if (caller == 1u) {
            check(PhxDcnRestoreCore(&dev, FALSE) == FAULT,
                  "caller 3 (normal restore) propagates failed sync on VSync disable");
        } else {
            PhoenixDcn314MarkAccessLost(&dev);
        }

        /* Failed sync marks EpochInvalidationPending == 1 with zero other OTG mutation, and ISR rejects ACKs. */
        check(dev.Otg[0].EpochInvalidationPending == 1 &&
                  dev.Otg[0].RouteGen == oldGen &&
                  dev.Otg[0].PendingAckGen == oldGen &&
                  dev.Otg[0].LatchedGenToken == token &&
                  !Bc250OtgAckIsr(&dev.Otg[0]),
              "failed sync latches EpochInvalidationPending with zero other OTG mutation");

        /* While !Admitted (or HwAccessLost), PhoenixDcn314VsyncEnable(TRUE) fails closed before arming. */
        dev.Dxgk.DxgkCbSynchronizeExecution = timing_sync;
        syncResult = STATUS_SUCCESS;
        check(PhoenixDcn314VsyncEnable(&dev, TRUE) == STATUS_DEVICE_NOT_READY &&
                  !display.VsyncArmed && !dev.DcnVsyncArmed &&
                  dev.Otg[0].EpochInvalidationPending == 1 && dev.Otg[0].RouteGen == oldGen,
              "revoked or HwAccessLost display stays closed before flush");

        /* Simulate display re-admission with failing sync: PhoenixDcn314VsyncEnable(TRUE) stays disarmed. */
        display.HwAccessLost = FALSE;
        display.Admitted = TRUE;
        dev.VidPnFlipEnabled = TRUE;
        dev.Dxgk.DxgkCbSynchronizeExecution = refuse_monitor_sync;
        check(PhoenixDcn314VsyncEnable(&dev, TRUE) == FAULT &&
                  !display.VsyncArmed && !dev.DcnVsyncArmed && !(registers[irqReg] & enabled) &&
                  dev.Otg[0].EpochInvalidationPending == 1 && dev.Otg[0].RouteGen == oldGen &&
                  dev.Otg[0].PendingAckGen == oldGen && dev.Otg[0].LatchedGenToken == token,
              "failing PhoenixDcn314VsyncEnable(TRUE) stays disarmed and fail-closed");

        /* Prove flush runs under L BEFORE MMIO enable: if MMIO write fails, flush already cleared stale state
         * while VsyncArmed stays 0. */
        dev.Dxgk.DxgkCbSynchronizeExecution = timing_sync;
        syncResult = STATUS_SUCCESS;
        failWrite = irqReg;
        writeNumber = attempts[irqReg] + 1u;
        check(PhoenixDcn314VsyncEnable(&dev, TRUE) == FAULT &&
                  !display.VsyncArmed && !dev.DcnVsyncArmed &&
                  dev.Otg[0].EpochInvalidationPending == 0 && dev.Otg[0].RouteGen != oldGen &&
                  dev.Otg[0].PendingAckGen == 0 && dev.Otg[0].LatchedGenToken == 0u,
              "PhxDcnVsyncEnableSynchronized flushes under L before MMIO enable");

        /* Full recovery: re-latch stale pending state, then PhoenixDcn314VsyncEnable(TRUE) flushes FIRST,
         * THEN arms VsyncArmed == 1 and DcnVsyncArmed == 1. */
        failWrite = 0u;
        writeNumber = 0u;
        oldGen = dev.Otg[0].RouteGen;
        dev.Otg[0].PendingAckGen = oldGen;
        dev.Otg[0].LatchedGenToken = token;
        Bc250OtgMarkInvalidationPending(dev.Otg, 0u);
        check(PhoenixDcn314VsyncEnable(&dev, TRUE) == STATUS_SUCCESS &&
                  dev.Otg[0].EpochInvalidationPending == 0 && dev.Otg[0].RouteGen != oldGen &&
                  dev.Otg[0].PendingAckGen == 0 && dev.Otg[0].LatchedGenToken == 0u &&
                  display.VsyncArmed == 1u && dev.DcnVsyncArmed == 1u &&
                  (registers[irqReg] & enabled) == enabled,
              "recovery PhoenixDcn314VsyncEnable(TRUE) flushes under L then arms VSync");
    }
    /* PhxDcnRestoreCore (normal & HwAccessLost, serialized & non-serialized) and
     * PhoenixDcn314MarkAccessLost invalidate BOTH OTG 0 and OTG 1, and MarkAccessLost raises
     * BC250_DISPLAY_FENCE_ACCESS_LOST so Bc250SystemDisplayEnable fails with zero MMIO. */
    {
        unsigned mode;
        for (mode = 0u; mode < 4u; ++mode) {
            LONG g0, g1;
            setup_post();
            verifyPanelLock = 0u;
            scanMock.irql = PASSIVE_LEVEL;
            dev.Dxgk.DxgkCbSynchronizeExecution = timing_sync;
            syncResult = STATUS_SUCCESS;
            Bc250OtgBind(dev.Otg, &dev.OtgActiveMask, 0u, 0x250001u, 0u);
            Bc250OtgBind(dev.Otg, &dev.OtgActiveMask, 1u, 0x250002u, 1u);
            g0 = dev.Otg[0].RouteGen;
            g1 = dev.Otg[1].RouteGen;
            dev.Otg[0].PendingAckGen = g0;
            dev.Otg[0].LatchedGenToken = 5u;
            dev.Otg[1].PendingAckGen = g1;
            dev.Otg[1].LatchedGenToken = 7u;
            if (mode == 0u) {
                (void)PhxDcnRestoreCore(&dev, FALSE);
            } else if (mode == 1u) {
                (void)PhxDcnRestoreCore(&dev, TRUE);
            } else if (mode == 2u) {
                display.HwAccessLost = TRUE;
                check(PhxDcnRestoreCore(&dev, TRUE) == STATUS_DEVICE_NOT_READY,
                      "serialized HwAccessLost restore fails closed");
            } else {
                UINT w = 1u, h = 1u;
                D3DDDIFORMAT fmt = 1u;
                PhoenixDcn314MarkAccessLost(&dev);
                check((dev.DisplayLifecycle.AccessLostFence & BC250_DISPLAY_FENCE_ACCESS_LOST) != 0ul,
                      "PhoenixDcn314MarkAccessLost sets BC250_DISPLAY_FENCE_ACCESS_LOST");
                memset(attempts, 0, sizeof(attempts));
                memset(reads, 0, sizeof(reads));
                check(Bc250SystemDisplayEnable(&dev, BC250_CHILD_UID, NULL, &w, &h, &fmt) == STATUS_DEVICE_NOT_READY &&
                          w == 0u && h == 0u && fmt == 0u && !attempts[SURFACE] && !reads[SURFACE],
                      "Bc250SystemDisplayEnable refuses access-lost Phoenix with zero MMIO");
            }
            check(dev.Otg[0].RouteGen != g0 && dev.Otg[0].PendingAckGen == 0 && dev.Otg[0].LatchedGenToken == 0u &&
                      dev.Otg[1].RouteGen != g1 && dev.Otg[1].PendingAckGen == 0 && dev.Otg[1].LatchedGenToken == 0u,
                  "multi-OTG restore / access-lost invalidates both OTG 0 and OTG 1");
        }
    }
    /* Per-target DPMS vs sibling VSync preservation, invalid child UID rejection, and pre-existing
     * unsupported active adapter D3 limitation (STATUS_DEVICE_BUSY leaves routing/DPMS/VSync unchanged). */
    {
        LONG g0, g1;
        setup_panel(0x000c0fa0u, 0x00040000u);
        timing_pair(PASSIVE_LEVEL, 12u);
        dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
        dev.DcnWriteEnabled = TRUE;
        display.Admitted = TRUE;
        Bc250DisplayLifecycleReset(&dev.DisplayLifecycle);
        Bc250OtgBind(dev.Otg, &dev.OtgActiveMask, 0u, BC250_CHILD_UID, 0u);
        Bc250OtgBind(dev.Otg, &dev.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
        g0 = dev.Otg[0].RouteGen;
        g1 = dev.Otg[1].RouteGen;
        dev.DisplayLifecycle.VsyncArmedMask = 0x3ul;
        display.VsyncArmed = 1L;
        dev.DcnVsyncArmed = 1u;
        VALUE(OTG0_GLOBAL_SYNC_STATUS) = BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN;

        check(PhoenixDcn314SetPowerState(&dev, 0x250099u, PowerDeviceD3, 0) == STATUS_NOT_SUPPORTED &&
                  dev.DcnVsyncArmed == 1u && dev.DisplayLifecycle.TargetDpmsOffMask == 0ul,
              "unknown child UID rejected cleanly");

        check(PhoenixDcn314SetPowerState(&dev, BC250_CHILD_UID, PowerDeviceD3, 0) == STATUS_SUCCESS,
              "target 0 DPMS off succeeds");
        check(display.VsyncArmed == 0L && dev.DcnVsyncArmed == 1u &&
                  dev.DisplayLifecycle.VsyncArmedMask == 0x2ul &&
                  dev.DisplayLifecycle.TargetDpmsOffMask == 0x1ul &&
                  display.MonitorSavedVsyncArmed,
              "target 0 DPMS off keeps sibling running target VSync armed");

        check(PhoenixDcn314SetPowerState(&dev, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, 0) == STATUS_DEVICE_BUSY,
              "unsupported active adapter D3 returns STATUS_DEVICE_BUSY");
        check(dev.OtgActiveMask == 0x3 && dev.Otg[0].RouteGen == g0 && dev.Otg[1].RouteGen == g1 &&
                  dev.DisplayLifecycle.TargetDpmsOffMask == 0x1ul &&
                  dev.DisplayLifecycle.VsyncArmedMask == 0x2ul &&
                  dev.DcnVsyncArmed == 1u && display.Admitted,
              "unsupported adapter D3 return leaves routing, DPMS, and VSync state unchanged");

        check(PhoenixDcn314SetPowerState(&dev, BC250_CHILD_UID, PowerDeviceD0, 0) == STATUS_SUCCESS &&
                  display.VsyncArmed == 1L && dev.DcnVsyncArmed == 1u &&
                  dev.DisplayLifecycle.VsyncArmedMask == 0x3ul &&
                  dev.DisplayLifecycle.TargetDpmsOffMask == 0ul,
              "target 0 DPMS on restores target 0 VSync cleanly");

        Bc250OtgUnbind(dev.Otg, &dev.OtgActiveMask, 1u);
        dev.DisplayLifecycle.VsyncArmedMask = 0x1ul;
        check(PhoenixDcn314SetPowerState(&dev, BC250_CHILD_UID, PowerDeviceD3, 0) == STATUS_SUCCESS &&
                  display.VsyncArmed == 0L && dev.DcnVsyncArmed == 0u &&
                  dev.DisplayLifecycle.VsyncArmedMask == 0ul &&
                  dev.DisplayLifecycle.TargetDpmsOffMask == 0x1ul,
              "single-target DPMS off clears adapter DcnVsyncArmed when no sibling runs");

        /* Non-identity OTG-to-target mapping: Target 1 alone on OTG 0 -> slot mask 0x2;
         * Target 0 alone on OTG 1 (OtgIndex=1 != TargetSlot=0) -> Target 0 DPMS off disarms VSync cleanly. */
        Bc250DisplayLifecycleReset(&dev.DisplayLifecycle);
        Bc250OtgUnbind(dev.Otg, &dev.OtgActiveMask, 0u);
        Bc250OtgUnbind(dev.Otg, &dev.OtgActiveMask, 1u);
        Bc250OtgBind(dev.Otg, &dev.OtgActiveMask, 0u, BC250_CHILD_UID + 1u, 1u);
        check(Bc250OtgRunningTargetSlotMask(dev.Otg, BC250_DISPLAY_FIRST_UID, BC250_DISPLAY_MAX_TARGETS) == 0x2u &&
                  Bc250DisplayHasSiblingRunningTarget(
                      (unsigned long)Bc250OtgRunningTargetSlotMask(dev.Otg, BC250_DISPLAY_FIRST_UID,
                                                                   BC250_DISPLAY_MAX_TARGETS),
                      0x2ul, 1ul) == 0,
              "target 1 alone on OTG 0 maps to child slot 1 with zero siblings");
        Bc250OtgUnbind(dev.Otg, &dev.OtgActiveMask, 0u);
        Bc250OtgBind(dev.Otg, &dev.OtgActiveMask, 1u, BC250_CHILD_UID, 0u);
        dev.DisplayLifecycle.VsyncArmedMask = 0x1ul;
        display.VsyncArmed = 1L;
        dev.DcnVsyncArmed = 1u;
        VALUE(OTG0_GLOBAL_SYNC_STATUS) = BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN;
        check(PhoenixDcn314SetPowerState(&dev, BC250_CHILD_UID, PowerDeviceD3, 0) == STATUS_SUCCESS &&
                  display.VsyncArmed == 0L && dev.DcnVsyncArmed == 0u &&
                  dev.DisplayLifecycle.VsyncArmedMask == 0ul &&
                  dev.DisplayLifecycle.TargetDpmsOffMask == 0x1ul,
              "target 0 alone on OTG 1 disarms adapter DcnVsyncArmed on DPMS off");

        /* Ready-picture gate: CommitBlankPending stays closed (never promotes 1->2, PhxDcnPlaneReady stays FALSE)
         * whenever ScanoutSyncUncertain is set (BEFORE_CB or AFTER_CB), and lifts cleanly once cleared. */
        {
            const unsigned long bits[2] = { BC250_SYNC_UNCERTAIN_BEFORE_CB, BC250_SYNC_UNCERTAIN_AFTER_CB };
            unsigned k;
            for (k = 0u; k < 2u; ++k) {
                setup_panel(0x000c0fa0u, 24320u);
                dev.CommitBlankPending = 1L;
                panelPending = 0u;
                Bc250WriterGateSetSyncUncertain(&dev.DisplayLifecycle.WriterGate, bits[k]);
                PhoenixDcn314CommitBlankLift(&dev);
                check(dev.CommitBlankPending == 1L && !panelPending && !PhxDcnPlaneReady(&dev, &display),
                      "PhoenixDcn314CommitBlankLift refuses promotion to 2 while scanout sync is uncertain");
                dev.CommitBlankPending = 2L;
                check(!PhxDcnPlaneReady(&dev, &display),
                      "PhxDcnPlaneReady refuses ready picture while scanout sync is uncertain");
                dev.CommitBlankPending = 1L;
                Bc250WriterGateClearSyncUncertain(&dev.DisplayLifecycle.WriterGate);
                PhoenixDcn314CommitBlankLift(&dev);
                check(dev.CommitBlankPending == 2L && panelPending && PhxDcnPlaneReady(&dev, &display),
                      "clearing scanout sync uncertainty allows CommitBlankPending promotion cleanly");
            }
        }

        /* No-SetMode auto-restore on Phoenix:
         * (a) PhoenixDcn314SetSourceVisibility(TRUE) while barrier + uncertain holds blank + arms CommitBlankPending=1
         *     with one-shot log; after recovery, next flip lifts blank & queues panel wake without SetMode.
         * (a2) PhoenixDcn314SetSourceVisibility(TRUE) at Adapter D0 with no barrier self-recovers transient
         *      uncertainty via WddmRecoverTransientSync and unblanks directly without SetMode.
         * (b) PhxDcnResumeMonitor alone with transient uncertainty calls WddmRecoverTransientSync and returns
         *     picture without SetMode.
         * (c) Unrecoverable AccessLostFence keeps blank held and records ReadyGateBlockedState != 0 (1 log). */
        {
            setup_panel(0x000c0fa0u, 24320u);
            display.Blanked = TRUE;
            dev.SourceVisible = FALSE;
            dev.StartVisibilityPending = 1u;
            dev.CommitBlankPending = 0u;
            dev.RetainedPowerPhase = BC250_POWER_ACTIVE;
            dev.DisplayLifecycle.ReadyGateBlockedState = 0L;
            panelPending = 0u;
            testReadyBlockLogs = 0u; testRecoverSyncCalls = 0u; testRecoverSyncFail = 0u;
            Bc250WriterGateClose(&dev.DisplayLifecycle.WriterGate, BC250_WRITER_BARRIER_TDR, 0ul);
            Bc250WriterGateSetSyncUncertain(&dev.DisplayLifecycle.WriterGate, BC250_SYNC_UNCERTAIN_BEFORE_CB);
            check(PhoenixDcn314SetSourceVisibility(&dev, TRUE) == STATUS_SUCCESS &&
                      dev.SourceVisible && display.Blanked && dev.StartVisibilityPending == 0u &&
                      dev.CommitBlankPending == 1u && !panelPending && testRecoverSyncCalls == 0u &&
                      dev.DisplayLifecycle.ReadyGateBlockedState != 0L && testReadyBlockLogs == 1u,
                  "PhoenixDcn314SetSourceVisibility(TRUE) while blocked holds blank and arms CommitBlankPending=1");
            check(PhoenixDcn314SetSourceVisibility(&dev, TRUE) == STATUS_SUCCESS && testReadyBlockLogs == 1u,
                  "repeated blocked visibility does not duplicate ready-picture gate log");
            Bc250WriterGateOpen(&dev.DisplayLifecycle.WriterGate, BC250_WRITER_BARRIER_TDR);
            check(WddmRecoverTransientSync(&dev) && dev.DisplayLifecycle.ReadyGateBlockedState == 0L,
                  "transient sync recovery clears uncertainty and resets ReadyGateBlockedState");
            PhoenixDcn314CommitBlankLift(&dev);
            check(dev.CommitBlankPending == 2u && panelPending && PhxDcnPlaneReady(&dev, &display),
                  "next flip after recovery lifts blank and queues panel wake with zero SetMode");

            /* (a2) Monitor wake via SetSourceVisibility(TRUE) at Adapter D0 with no barrier self-recovers;
             * non-active power phase skips recovery and holds blank. */
            setup_panel(0x000c0fa0u, 24320u);
            display.Blanked = TRUE;
            dev.DcnBlanked = TRUE;
            dev.SourceVisible = FALSE;
            dev.StartVisibilityPending = 1u;
            dev.CommitBlankPending = 0u;
            dev.RetainedPowerPhase = BC250_POWER_ACTIVE;
            dev.DisplayLifecycle.ReadyGateBlockedState = 0L;
            panelPending = 0u;
            testReadyBlockLogs = 0u; testRecoverSyncCalls = 0u; testRecoverSyncFail = 0u;
            Bc250WriterGateSetSyncUncertain(&dev.DisplayLifecycle.WriterGate, BC250_SYNC_UNCERTAIN_BEFORE_CB);
            check(PhoenixDcn314SetSourceVisibility(&dev, TRUE) == STATUS_SUCCESS &&
                      testRecoverSyncCalls == 1u &&
                      !Bc250WriterGateIsSyncUncertain(&dev.DisplayLifecycle.WriterGate) &&
                      !display.Blanked && !dev.DcnBlanked && dev.StartVisibilityPending == 0u &&
                      dev.CommitBlankPending == 0u && testReadyBlockLogs == 0u,
                  "PhoenixDcn314SetSourceVisibility(TRUE) at D0 self-recovers transient uncertainty and unblanks");
            display.Blanked = TRUE;
            dev.DcnBlanked = TRUE;
            dev.CommitBlankPending = 0u;
            dev.RetainedPowerPhase = BC250_POWER_SUSPENDED;
            testReadyBlockLogs = 0u; testRecoverSyncCalls = 0u;
            Bc250WriterGateSetSyncUncertain(&dev.DisplayLifecycle.WriterGate, BC250_SYNC_UNCERTAIN_BEFORE_CB);
            check(PhoenixDcn314SetSourceVisibility(&dev, TRUE) == STATUS_SUCCESS &&
                      testRecoverSyncCalls == 0u && display.Blanked && dev.CommitBlankPending == 1u &&
                      testReadyBlockLogs == 1u,
                  "PhoenixDcn314SetSourceVisibility(TRUE) in D3 skips transient recovery and holds blank");
            dev.RetainedPowerPhase = BC250_POWER_ACTIVE;

            /* (b) PhxDcnResumeMonitor alone recovers transient uncertainty and unblanks without SetMode. */
            setup_panel(0x000c0fa0u, 24320u);
            display.Blanked = TRUE;
            dev.SourceVisible = TRUE;
            dev.StartVisibilityPending = 0u;
            dev.CommitBlankPending = 0u;
            dev.DisplayLifecycle.ReadyGateBlockedState = 0L;
            testRecoverSyncCalls = 0u; testRecoverSyncFail = 0u; testReadyBlockLogs = 0u;
            Bc250WriterGateSetSyncUncertain(&dev.DisplayLifecycle.WriterGate, BC250_SYNC_UNCERTAIN_AFTER_CB);
            check(PhoenixDcn314SetPowerState(&dev, BC250_CHILD_UID, PowerDeviceD0, 0) == STATUS_SUCCESS &&
                      testRecoverSyncCalls == 1u &&
                      !Bc250WriterGateIsSyncUncertain(&dev.DisplayLifecycle.WriterGate) &&
                      !display.Blanked && dev.CommitBlankPending == 0u && testReadyBlockLogs == 0u,
                  "PhxDcnResumeMonitor recovers transient uncertainty and unblanks cleanly without SetMode");

            /* (c) Unrecoverable AccessLostFence keeps blank held on monitor D0 and logs once. */
            setup_panel(0x000c0fa0u, 24320u);
            display.Blanked = TRUE;
            dev.SourceVisible = TRUE;
            dev.StartVisibilityPending = 0u;
            dev.CommitBlankPending = 0u;
            dev.DisplayLifecycle.ReadyGateBlockedState = 0L;
            testRecoverSyncCalls = 0u; testReadyBlockLogs = 0u;
            Bc250DisplayLifecycleSetFence(&dev.DisplayLifecycle, BC250_DISPLAY_FENCE_ACCESS_LOST);
            check(PhoenixDcn314SetPowerState(&dev, BC250_CHILD_UID, PowerDeviceD0, 0) == STATUS_SUCCESS &&
                      testRecoverSyncCalls == 0u && display.Blanked && dev.CommitBlankPending == 1u &&
                      dev.DisplayLifecycle.ReadyGateBlockedState != 0L && testReadyBlockLogs == 1u,
                  "PhxDcnResumeMonitor with AccessLostFence holds blank, arms CommitBlankPending=1, and logs once");
            Bc250DisplayLifecycleReset(&dev.DisplayLifecycle);
        }
    }
    reset();
}

void PhoenixDcn314TestHandover(unsigned *checks, unsigned *failures)
{
    flip_control_reads();
    serialized_pwm_errors();
    panel_stop();
    require_unchanged_post();
    vertical_timing();
    timing_paths();
    refresh_retry();
    initial_display();
    initial_planes();
    otg_lock_controls();
    master_lock();
    scan_state();
    handover();
    rollback_fields();
    rollback_latch();
    rollback_recovery();
    panel();
    panel_controls();
    suspended_panel();
    firmware_resume();
    restore_panel_timing();
    restore_panel_errors();
    short_periods();
    panel_transitions();
    backlight_irql();
    first_plane_samples();
    first_plane_interleavings();
    first_plane_confirmation();
    monitor_commit_hold();
    monitor_dpg_faults();
    monitor_passive_retry();
    monitor_vsync_retry();
    otg_invalidation_fail_closed_and_recovery();
    brightness_contract(20u, 0x000c0fa0u, 0u, 64000u);
    brightness_contract(62u, 0x000a03ffu, DCN(BL_PWM_FRACTIONAL_EN_MASK), 65472u);
    brightness_contract(86u, 0x000003e8u, 0u, 1000u);
    resume();
    *checks += tests;
    *failures += failed;
}
