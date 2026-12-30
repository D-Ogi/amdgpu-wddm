/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_dcn314.h - internal KMD header for the M6a Phoenix
 * DCN 3.1.4 native display path (internal eDP panel, GOP-inherited mode).
 *
 * Active only in lab builds with AMDGPU_WDDM_PHOENIX_KMD enabled.
 * Zero file-scope mutable globals: all per-adapter state lives in
 * PHOENIX_DCN314_STATE embedded inside PHOENIX_KMD_STATE.
 */
#ifndef BC250_PHOENIX_DCN314_H
#define BC250_PHOENIX_DCN314_H

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)

#include "bc250kmd.h"
#include "phoenix_dcn314_regs.h"
#include "display_io.h"
#include "edid.h"
#include "phoenix_ports.h"
#include "phoenix_dcn314_ext.h"
#include "phoenix_dcn314_dual.h"

#if defined(__cplusplus)
extern "C" {
#endif

#define PHOENIX_DCN314_EDID_MAX_BYTES    384u
#define PHOENIX_DCN314_MAX_REFRESH_MODES 4u

typedef struct _PHOENIX_DCN314_REFRESH_MODE {
    ULONG HActive;
    ULONG VActive;
    ULONG HTotal;
    ULONG VTotal;
    ULONG HBlank;
    ULONG VBlank;
    ULONG HSyncOffset;
    ULONG HSyncWidth;
    ULONG VSyncOffset;
    ULONG VSyncWidth;
    ULONG PixelClockKhz;
    ULONGLONG PixelRateHz;
} PHOENIX_DCN314_REFRESH_MODE;

/* The profile is fixed after EDID validation. Only the wake state
 * changes under BacklightLock during normal display operations. */
typedef enum _PHX_DCN_PWM_PROFILE {
    PhxPwmUnavailable,
    PhxPwmGeneric,
    PhxPwmLen0001
} PHX_DCN_PWM_PROFILE;

typedef enum _PHX_DCN_PWM_WAKE {
    PhxPwmIdle,
    PhxPwmFirmwareBlank,
    PhxPwmApplyTarget,
    PhxPwmSuspendedBlank,
    PhxPwmSuspendedTarget
} PHX_DCN_PWM_WAKE;

/* A failed write can change the hardware. A failed read cannot.
 * Both invalidate the cache on the generic path. */
typedef enum _PHX_DCN_PWM_SOURCE {
    PhxPwmOriginal,
    PhxPwmOriginalStale,
    PhxPwmUnverified,
    PhxPwmVerified
} PHX_DCN_PWM_SOURCE;

typedef enum _PHX_HPD_WORK_STATE {
    PhxHpdWorkClosed = 0,
    PhxHpdWorkIdle = 1,
    PhxHpdWorkRunning = 2,
    PhxHpdWorkClosing = 3
} PHX_HPD_WORK_STATE;

typedef enum _PHX_EXT_D0_RETRY_STEP {
    PhxExtD0StepIdle = 0,
    PhxExtD0StepNotActive = 1,
    PhxExtD0StepFault = 2,
    PhxExtD0StepRecovered = 3,
    PhxExtD0StepFailed = 4
} PHX_EXT_D0_RETRY_STEP;

typedef struct _PHOENIX_DCN314_STATE {
    BOOLEAN Initialized;
    BOOLEAN Admitted;
    BOOLEAN HwAccessLost;
    BOOLEAN FatalStartMutation;
    BOOLEAN InitialResumePending;
    BOOLEAN Blanked;
    BOOLEAN Unwound;
    NTSTATUS GopRestoreStatus;  /* Closing flip admission does not prove a successful handoff. */
    BOOLEAN OsVsyncWanted;      /* Explicit OS ControlInterrupt(TRUE/FALSE) intent under lock L. */

    volatile LONG Generation;
    volatile LONG VsyncArmed;

    ULONG DmuSeg1Dw;
    ULONG DmuSeg2Dw;
    ULONG DmuSeg3Dw;
    ULONG Mp1Seg0Dw;

    /* Saved GOP handoff state (GPU MC addresses in 0x80_xxxx_xxxx space). */
    ULONGLONG GopPrimaryAddr;
    ULONG GopPitchBytes;
    ULONG GopWidth;
    ULONG GopHeight;
    ULONG GopSurfaceConfig;
    ULONG GopSwMode;
    ULONG GopDpgControl;
    ULONG GopDpgDimensions;
    ULONG GopDpgR;
    ULONG GopDpgG;
    ULONG GopDpgB;
    ULONG GopOtgVTotal;
    ULONG GopOtgVTotalMin;
    ULONG GopOtgVTotalMax;
    ULONG GopOtgVTotalControl;
    ULONG GopOtgVBlankStartEnd;
    ULONG GopOtgVSyncA;
    ULONG GopOtgGlobalCtrl0;
    ULONG GopOtgGlobalCtrl1;
    ULONG GopOtgGlobalCtrl2;
    ULONG GopOtgVupdateKeepout;
    BOOLEAN OtgTimingModified;
    BOOLEAN OtgLockCtlModified;
    BC250_PHX_DCN314_OTG_TIMING OtgTiming;

    /* DMUB hardware state telemetry captured at start. */
    ULONG DmubCntl;
    ULONG DmubScratch0;
    ULONG DmubState;
    BOOLEAN DmubReady;

    /* eDP PWRSEQ0 backlight PWM state (DXGK_BRIGHTNESS_INTERFACE_2). */
    FAST_MUTEX BacklightLock;
    /* Serializes MP1 VBIOSSMC mailbox transactions at PASSIVE_LEVEL. */
    FAST_MUTEX SmuLock;
    BOOLEAN SmuLockInitialized;
    ULONG GopBlPwmCntl;
    ULONG GopBlPwmCntl2;
    ULONG GopBlPwmPeriodCntl;
    ULONG BacklightOptimization;
    UCHAR CurrentBrightness;
    UCHAR SavedBrightness;
    PHX_DCN_PWM_PROFILE PwmProfile;
    PHX_DCN_PWM_WAKE PwmWake;
    PHX_DCN_PWM_SOURCE PwmSource;
    BOOLEAN SmoothBrightness;
    ULONG PanelScaleCount;          /* Last effective count for enumeration in D3. */
    BOOLEAN BacklightRestorePending; /* Retry a partial PWM period and CNTL2 restore. */
    volatile LONG MonitorD0RetryState; /* 0 = idle, 1 = pending, 2 = exhausted */
    volatile LONG ExtD0RetryState;     /* 0 = idle, 1 = pending, 2 = exhausted */
    ULONG MonitorD0LastError;
    ULONG ExtD0LastError;

    /* Admitted VTotal-only refresh timings (index 0 = inherited GOP timing). */
    PHOENIX_DCN314_REFRESH_MODE RefreshTimings[PHOENIX_DCN314_MAX_REFRESH_MODES];
    ULONG RefreshModeCount;
    ULONG ActiveRefreshIndex;
    ULONG SavedRefreshIndex;

    /* Captured DMU seg1 clock registers for pixel-rate computation. */
    ULONG ClockDispclkCntl;
    ULONG ClockPixelRateCntl;
    ULONG ClockDpDtoPhase;
    ULONG ClockDpDtoModulo;
    ULONG DprefclkKhz;
    ULONGLONG BasePixelHz;
    BOOLEAN BasePixelUsedDto;
    BOOLEAN BasePixelFromEdid;

    /* Active scanout state. */
    ULONGLONG CurrentAddr;
    ULONG CurrentPitchBytes;
    ULONG CurrentFormat;
    volatile LONG FlipCount;
    volatile LONG VsyncCount;
    ULONG SmuZstateResult;
    ULONG SmuZstateParam;
    ULONG PreflightReason;

    BC250_AUX_PATH AuxPaths[PHX_DDC_ENGINES];
    /* Optional cached EDID buffer (populated by AUX0 read). */
    UCHAR Edid[PHOENIX_DCN314_EDID_MAX_BYTES];
    ULONG EdidBytes;
    BOOLEAN EdidValid;

    /* Passive read-only external-port hardware snapshot (post AllowZstates(0)). */
    PHX_EXT_SNAPSHOT ExtSnapshot;

    /* External DisplayPort / USB-C Pipe 1 state & PASSIVE HPD queue.
     * ExtPipeLock is a KMUTEX (keeps PASSIVE_LEVEL so synchronized WDDM OTG
     * detach/run/vsync helpers and DMUB VRAM mapping are legal under it).
     * Lock order: StartHealth.Lifecycle -> ExtPipeLock -> Wddm->Lock / ISR sync;
     * HpdQueueLock is a leaf KSPIN_LOCK (DISPATCH_LEVEL max) guarding
     * HpdWorkState and work-item queueing. HpdClosing is an atomic volatile LONG
     * so DIRQL MarkAccessLost never acquires HpdQueueLock. */
    PHX_EXT_PIPE ExtPipe;
    BC250_EDID_INFO ExtEdidInfo;
    BOOLEAN ExtEdidParsed;
    KMUTEX ExtPipeLock;
    KSPIN_LOCK HpdQueueLock;
    PIO_WORKITEM HpdWorkItem;
    KEVENT HpdIdleEvent;
    volatile LONG HpdWorkState; /* 0 = closed, 1 = idle, 2 = running, 3 = closing */
    volatile LONG HpdClosing;
    BOOLEAN HpdIrqEnabled;
    volatile LONG ExtRouteGen;
    volatile LONG PendingHpdLongMask;
    volatile LONG PendingHpdRxMask;
} PHOENIX_DCN314_STATE;

BOOLEAN PhoenixDcn314InitialPostCovered(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314Start(_Inout_ BC250_DEVICE *Device);
BOOLEAN PhoenixDcn314HasFatalMutation(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314PrepareInheritedTiming(_Inout_ BC250_DEVICE *Device);
BOOLEAN PhoenixDcn314IsActive(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314QueryEdid(_In_ const BC250_DEVICE *Device,
                                ULONG ChildUid,
                                ULONG Offset,
                                _Out_writes_bytes_(Length) PUCHAR Buffer,
                                ULONG Length);
BOOLEAN PhoenixDcn314ExternalConnected(_In_ const BC250_DEVICE *Device);
ULONG PhoenixDcn314QueryExternalModeCount(_In_ const BC250_DEVICE *Device);
BOOLEAN PhoenixDcn314QueryExternalMode(_In_ const BC250_DEVICE *Device,
                                       ULONG Index,
                                       _Out_ D3DKMDT_VIDEO_SIGNAL_INFO *OutSignal,
                                       _Out_opt_ ULONG *OutWidth,
                                       _Out_opt_ ULONG *OutHeight);
void PhoenixDcn314LogNoCableProbe(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314HpdOpen(_Inout_ BC250_DEVICE *Device);
void PhoenixDcn314HpdClose(_Inout_ BC250_DEVICE *Device);
void PhoenixDcn314SetExternalHpdIrq(_Inout_ BC250_DEVICE *Device,
                                    BOOLEAN Enable);
void PhoenixDcn314QueueHpdWork(_Inout_ BC250_DEVICE *Device,
                               ULONG LongMask,
                               ULONG RxMask);
BOOLEAN PhoenixDcn314MatchExternalMode(_In_ const BC250_DEVICE *Device,
                                       _In_opt_ const D3DKMDT_VIDEO_SIGNAL_INFO *Signal,
                                       ULONG Width,
                                       ULONG Height,
                                       _Out_ PHX_EXT_LINK_TIMING *OutTiming);
NTSTATUS PhoenixDcn314CommitExternalPath(_Inout_ BC250_DEVICE *Device,
                                         ULONG SourceId,
                                         D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                         _In_ const D3DKMDT_VIDEO_SIGNAL_INFO *Signal,
                                         _In_opt_ const PHX_EXT_LINK_TIMING *ValidatedTiming,
                                         ULONG Width,
                                         ULONG Height,
                                         _Out_opt_ BOOLEAN *Changed);
NTSTATUS PhoenixDcn314RevalidateExternalForPanelRefresh(_Inout_ BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314TeardownExternalPath(_Inout_ BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314DrainPipe1ForDestroy(_Inout_ BC250_DEVICE *Device,
                                           _Out_opt_ BOOLEAN *DrainArmed);
void PhoenixDcn314EndPipe1DrainLocked(_Inout_ BC250_DEVICE *Device);
void PhoenixDcn314AbortPipe1Drain(_Inout_ BC250_DEVICE *Device);
BOOLEAN PhoenixDcn314Pipe1CanAcceptFlip(_In_ const BC250_DEVICE *Device,
                                        _In_ const BC250_FLIP_REQ *Req);
NTSTATUS PhoenixDcn314FlipPipe1Ex(_Inout_ BC250_DEVICE *Device,
                                  _In_ const BC250_FLIP_REQ *Req,
                                  _Out_opt_ ULONGLONG *PhysicalOut,
                                  _Out_ BOOLEAN *Wrote);
NTSTATUS PhoenixDcn314ReadScanoutAddressPipe1(_In_ const BC250_DEVICE *Device,
                                              _Out_ ULONGLONG *CardAddress);
BOOLEAN PhoenixDcn314FlipPendingPipe1(_In_ const BC250_DEVICE *Device,
                                      ULONGLONG RequestedAddress);
int PhoenixDcn314PlaneBlankedPipe1(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314ReadScanLinePipe1(_In_ const BC250_DEVICE *Device,
                                        _Out_ BOOLEAN *InBlank,
                                        _Out_ UINT *ScanLine);
NTSTATUS PhoenixDcn314SetPipe1Blank(_Inout_ BC250_DEVICE *Device,
                                    BOOLEAN Blank);
NTSTATUS PhoenixDcn314ApplyExternalPowerState(_Inout_ BC250_DEVICE *Device,
                                              BOOLEAN PowerOn,
                                              BOOLEAN WantBlank,
                                              _Out_ BOOLEAN *OutQueuedRetry);
PHX_EXT_D0_RETRY_STEP PhoenixDcn314ExternalD0RetryStep(_Inout_ BC250_DEVICE *Device,
                                                       BOOLEAN IsLastAttempt,
                                                       _Out_ NTSTATUS *OutStatus);
NTSTATUS PhoenixDcn314SetSourceVisibilityForSource(_Inout_ BC250_DEVICE *Device,
                                                   ULONG SourceId,
                                                   BOOLEAN Visible);

NTSTATUS PhoenixDcn314BeginStartVisibility(_Inout_ BC250_DEVICE *Device,
                                           _Out_ BOOLEAN *Touched);
NTSTATUS PhoenixDcn314SetVisibility(_Inout_ BC250_DEVICE *Device,
                                    BOOLEAN Visible);
NTSTATUS PhoenixDcn314SetSourceVisibility(_Inout_ BC250_DEVICE *Device,
                                          BOOLEAN Visible);
void PhoenixDcn314NotifySourceVisible(_Inout_ BC250_DEVICE *Device,
                                      ULONG SourceId);

BOOLEAN PhoenixDcn314FlipIsAddressOnly(_In_ const BC250_DEVICE *Device,
                                       _In_opt_ const BC250_SCALER_PLAN *Shape,
                                       ULONG Pitch,
                                       ULONG PlaneFormat);
NTSTATUS PhoenixDcn314FlipSourceAddressShaped(_Inout_ BC250_DEVICE *Device,
                                              ULONGLONG CardAddress,
                                              ULONG Pitch,
                                              ULONG PlaneFormat,
                                              ULONGLONG AllocationBytes,
                                              BOOLEAN Immediate,
                                              _In_opt_ const BC250_SCALER_PLAN *Shape,
                                              _Out_opt_ ULONGLONG *PhysicalOut,
                                              _Out_ BOOLEAN *Wrote);

NTSTATUS PhoenixDcn314ReadScanoutAddress(_In_ const BC250_DEVICE *Device,
                                         _Out_ ULONGLONG *CardAddress);
BOOLEAN PhoenixDcn314FlipPending(_In_ const BC250_DEVICE *Device,
                                 ULONGLONG RequestedAddress);
ULONG PhoenixDcn314ImmediateObserve(_Inout_ BC250_DEVICE *Device,
                                    ULONGLONG CardAddress,
                                    ULONGLONG Physical,
                                    LONGLONG ProgramStartQpc,
                                    LONGLONG ProgramEndQpc,
                                    _In_ volatile LONG *Generation,
                                    ULONG ExpectedGeneration,
                                    ULONG Flags);

int PhoenixDcn314PlaneBlanked(_In_ const BC250_DEVICE *Device);
int PhoenixDcn314HubpDrained(_In_ const BC250_DEVICE *Device);
int PhoenixDcn314OtgRunning(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314FaultBlank(_Inout_ BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314WriterBridge(_Inout_ BC250_DEVICE *Device,
                                   _In_ volatile LONG *Generation,
                                   ULONG ExpectedGeneration,
                                   _Out_ BOOLEAN *Wrote,
                                   _Out_ BC250_DCN_WRITER_BRIDGE *Bridge);
NTSTATUS PhoenixDcn314WriterBridgeRetire(_Inout_ BC250_DEVICE *Device,
                                         _In_ volatile LONG *Generation,
                                         ULONG ExpectedGeneration,
                                         _In_ const BC250_DCN_WRITER_BRIDGE *Bridge);
NTSTATUS PhoenixDcn314ReadScanLine(_In_ const BC250_DEVICE *Device,
                                   _Out_ BOOLEAN *InBlank,
                                   _Out_ UINT *ScanLine);

NTSTATUS PhoenixDcn314VsyncEnable(_Inout_ BC250_DEVICE *Device,
                                  BOOLEAN On);
NTSTATUS PhoenixDcn314VsyncReconcile(_Inout_ BC250_DEVICE *Device);
BOOLEAN PhoenixDcn314VsyncInterrupt(_Inout_ BC250_DEVICE *Device);
void PhoenixDcn314CommitBlankLift(_Inout_ BC250_DEVICE *Device);
void PhoenixDcn314PanelWake(_Inout_ BC250_DEVICE *Device);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS PhoenixDcn314Stop(_Inout_ BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314RestorePostDisplaySerialized(_Inout_ BC250_DEVICE *Device);
void PhoenixDcn314MarkAccessLost(_Inout_ BC250_DEVICE *Device);

/* M6b: eDP backlight (DXGK_BRIGHTNESS_INTERFACE_2), multi-refresh VTotal modeset,
 * and S0ix/D3/Hibernate power lifecycle. */
NTSTATUS PhoenixDcn314QueryBrightnessInterface(_Inout_ BC250_DEVICE *Device,
                                               _Inout_ PQUERY_INTERFACE QueryInterface);
BOOLEAN PhoenixDcn314PanelTimingUnknown(_In_ const BC250_DEVICE *Device);
ULONG PhoenixDcn314RefreshModeCount(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314GetRefreshSignal(_In_ const BC250_DEVICE *Device,
                                       ULONG Index,
                                       _Out_ D3DKMDT_VIDEO_SIGNAL_INFO *Signal);
BOOLEAN PhoenixDcn314MatchRefreshSignal(_In_ const BC250_DEVICE *Device,
                                        _In_ const D3DKMDT_VIDEO_SIGNAL_INFO *Signal);
NTSTATUS PhoenixDcn314CommitRefreshMode(_Inout_ BC250_DEVICE *Device,
                                        _In_ const D3DKMDT_VIDEO_SIGNAL_INFO *TargetSignal,
                                        _Out_opt_ BOOLEAN *TimingWritten);
NTSTATUS PhoenixDcn314SetPowerState(_Inout_ BC250_DEVICE *Device,
                                    ULONG DeviceUid,
                                    DEVICE_POWER_STATE DevicePowerState,
                                    POWER_ACTION ActionType);

/* MP1 VBIOSSMC display clock & idle helpers (PASSIVE_LEVEL, serialized via SmuLock). */
NTSTATUS PhoenixDcn314SmuSetDispclkKhz(_In_ const BC250_DEVICE *Device,
                                       ULONG RequestedKhz,
                                       _Out_opt_ ULONG *ActualKhz);
NTSTATUS PhoenixDcn314SmuSetDppclkKhz(_In_ const BC250_DEVICE *Device,
                                      ULONG RequestedKhz,
                                      _Out_opt_ ULONG *ActualKhz);
NTSTATUS PhoenixDcn314SmuSetHardMinDcfclkKhz(_In_ const BC250_DEVICE *Device,
                                             ULONG RequestedKhz,
                                             _Out_opt_ ULONG *ActualKhz);
NTSTATUS PhoenixDcn314SmuSetDisplayIdleOpt(_In_ const BC250_DEVICE *Device,
                                           ULONG IdleInfo);
NTSTATUS PhoenixDcn314SmuDisallowZstates(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314SmuSetDtbClk(_In_ const BC250_DEVICE *Device,
                                   BOOLEAN Enable);

#if defined(__cplusplus)
}
#endif

#endif /* defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD) */

#endif /* BC250_PHOENIX_DCN314_H */
