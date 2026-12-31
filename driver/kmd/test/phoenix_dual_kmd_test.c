/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Real-code host unit test for driver/kmd/phoenix_dcn314_dual_kmd.c.
 *
 * Compiles the actual phoenix_dcn314_dual_kmd.c translation unit on the host
 * (under both MSVC cl.exe and clang-cl /W4 /WX) and links it against real
 * phoenix_dcn314_dual.c, phoenix_dcn314_dp.c, dpaux.c, display_io.c, edid.c,
 * dcn_translate.c, otg_vsync.h, display_lifecycle.h, and nagi_phoenix.lib
 * (AMD Linux v7.3 DML 3.1.4 + DMUB Inbox1) over a simulated BAR5/AUX/DPCD/SMU
 * hardware model with deterministic DIRQL interleaving and fault hooks.
 *
 * Scenarios covered:
 *   C1: Multi-interleaving DIRQL flip injection across Pipe 1 drain and blank.
 *   H1: KMD-layer PHX_EXT_STATE_FAULT teardown lockout (direct & HPD unplug).
 *   H2: Static desktop restoration on in-place recommit + single blank
 *       predicate for DPMS-off / hidden source + recommit failure fallback.
 *   H4: USB-C/HDMI hub and dock hot-plug state machine (a through g).
 *   M3: Unlocked AUX probe TOCTOU race guard (FAULT/ACTIVE/AccessLost/Closing).
 *   M4: PhxDualKmdReadRaw 0xFFFFFFFFu reachability + HPD_INT_CONTROL guard.
 */
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Minimal WDK / SAL Shims for Compiling Real phoenix_dcn314_dual_kmd.c
 * ========================================================================== */

#ifndef _In_
#define _In_
#endif
#ifndef _Out_
#define _Out_
#endif
#ifndef _Inout_
#define _Inout_
#endif
#ifndef _In_opt_
#define _In_opt_
#endif
#ifndef _Out_opt_
#define _Out_opt_
#endif
#ifndef _Inout_opt_
#define _Inout_opt_
#endif
#ifndef _In_z_
#define _In_z_
#endif
#ifndef _Out_writes_bytes_
#define _Out_writes_bytes_(x)
#endif
#ifndef _Out_writes_
#define _Out_writes_(x)
#endif
#ifndef _In_reads_
#define _In_reads_(x)
#endif
#ifndef _IRQL_requires_
#define _IRQL_requires_(x)
#endif
#ifndef UNREFERENCED_PARAMETER
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#endif
#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#endif

typedef int32_t NTSTATUS;
typedef long LONG;
typedef unsigned long ULONG;
typedef unsigned int UINT;
typedef unsigned char BOOLEAN;
typedef unsigned char UCHAR;
typedef UCHAR *PUCHAR;
typedef long long LONGLONG;
typedef unsigned long long ULONGLONG;
typedef size_t SIZE_T;
typedef void *PVOID;
typedef void *HANDLE;
typedef ULONG KIRQL;
typedef UINT D3DDDI_VIDEO_PRESENT_TARGET_ID;

typedef union _TEST_LARGE_INTEGER {
    LONGLONG QuadPart;
} LARGE_INTEGER;

typedef LARGE_INTEGER PHYSICAL_ADDRESS;

#ifndef TRUE
#define TRUE ((BOOLEAN)1u)
#endif
#ifndef FALSE
#define FALSE ((BOOLEAN)0u)
#endif

#define PASSIVE_LEVEL  0ul
#define APC_LEVEL      1ul
#define DISPATCH_LEVEL 2ul
#define TEST_DIRQL     5ul

#define Executive        0
#define KernelMode       0
#define IO_NO_INCREMENT  0
#define DelayedWorkQueue 1

#define POOL_FLAG_NON_PAGED 0x40ULL
#define PAGE_READWRITE      0x04ul
#define PAGE_NOCACHE        0x200ul
#define XSTATE_MASK_LEGACY_SSE 0x02ULL
#define PHOENIX_KMD_TAG     0x58485042ul

#define MAXUINT      0xFFFFFFFFu
#define MAXULONG     0xFFFFFFFFul
#define MAXULONGLONG 0xFFFFFFFFFFFFFFFFULL

#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS                               ((NTSTATUS)0x00000000u)
#define STATUS_DEVICE_BUSY                           ((NTSTATUS)0x80000011u)
#define STATUS_UNSUCCESSFUL                          ((NTSTATUS)0xC0000001u)
#define STATUS_INVALID_PARAMETER                     ((NTSTATUS)0xC000000Du)
#define STATUS_ACCESS_DENIED                         ((NTSTATUS)0xC0000022u)
#define STATUS_INSUFFICIENT_RESOURCES                ((NTSTATUS)0xC000009Au)
#define STATUS_DEVICE_DATA_ERROR                     ((NTSTATUS)0xC000009Cu)
#define STATUS_DEVICE_NOT_READY                      ((NTSTATUS)0xC00000A3u)
#define STATUS_IO_TIMEOUT                            ((NTSTATUS)0xC00000B5u)
#define STATUS_NOT_SUPPORTED                         ((NTSTATUS)0xC00000BBu)
#define STATUS_INVALID_DEVICE_STATE                  ((NTSTATUS)0xC0000184u)
#define STATUS_DEVICE_HARDWARE_ERROR                 ((NTSTATUS)0xC0000483u)
#define STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED ((NTSTATUS)0xC01E0306u)
#define STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE ((NTSTATUS)0xC01E0304u)
#define STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE ((NTSTATUS)0xC01E0305u)
#define STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET      ((NTSTATUS)0xC01E0314u)
#define STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET  ((NTSTATUS)0x401E034Au)

#define RtlZeroMemory(dst, n)      memset((dst), 0, (n))
#define RtlCopyMemory(dst, src, n) memcpy((dst), (src), (n))

static SIZE_T
RtlCompareMemory(const void *Source1, const void *Source2, SIZE_T Length)
{
    const unsigned char *a = (const unsigned char *)Source1;
    const unsigned char *b = (const unsigned char *)Source2;
    SIZE_T i;
    for (i = 0u; i < Length; i++) {
        if (a[i] != b[i]) {
            return i;
        }
    }
    return Length;
}

#define D3DKMDT_VSS_OTHER                0u
#define D3DDDI_VSSLO_PROGRESSIVE         1u
#define D3DKMDT_VOT_DISPLAYPORT_EXTERNAL 10u
#define D3DKMDT_RMT_GRAPHICS             1u
#define D3DDDIFMT_A8R8G8B8               21u
#define D3DDDIFMT_X8R8G8B8               22u
#define D3DKMDT_CB_SCRGB                 2u
#define D3DKMDT_PVAM_DIRECT              1u
#define D3DKMDT_MP_PREFERRED             1u
#define D3DKMDT_MP_NOTPREFERRED          2u
#define D3DKMDT_BITS_PER_COMPONENT_08    1u
#define D3DKMDT_VPPS_UNINITIALIZED       0u
#define D3DKMDT_VPPS_IDENTITY            1u
#define D3DKMDT_VPPS_CUSTOM              5u
#define D3DKMDT_VPPS_UNPINNED            254u
#define D3DKMDT_VPPR_UNINITIALIZED       0u
#define D3DKMDT_VPPR_IDENTITY            1u
#define D3DKMDT_EPT_VIDPNSOURCE          1u
#define D3DKMDT_EPT_VIDPNTARGET          2u
#define D3DKMDT_EPT_SCALING              3u
#define D3DKMDT_EPT_ROTATION             4u
#define DXGK_VIDPN_INTERFACE_VERSION_V1  1u

typedef UINT D3DDDI_VIDEO_PRESENT_SOURCE_ID;
typedef UINT D3DKMDT_VIDPN_PRESENT_PATH_SCALING;
typedef PVOID D3DKMDT_HVIDPN;
typedef PVOID D3DKMDT_HVIDPNTOPOLOGY;
typedef PVOID D3DKMDT_HVIDPNSOURCEMODESET;
typedef PVOID D3DKMDT_HVIDPNTARGETMODESET;

typedef struct _D3DKMDT_2DREGION {
    UINT cx;
    UINT cy;
} D3DKMDT_2DREGION;

typedef struct _D3DKMDT_VIDEO_SIGNAL_INFO {
    UINT VideoStandard;
    D3DKMDT_2DREGION TotalSize;
    D3DKMDT_2DREGION ActiveSize;
    struct { UINT Numerator; UINT Denominator; } VSyncFreq;
    struct { UINT Numerator; UINT Denominator; } HSyncFreq;
    SIZE_T PixelRate;
    UINT ScanLineOrdering;
} D3DKMDT_VIDEO_SIGNAL_INFO;

typedef struct _D3DKMDT_VIDPN_SOURCE_MODE {
    UINT Type;
    struct {
        struct {
            D3DKMDT_2DREGION PrimSurfSize;
            D3DKMDT_2DREGION VisibleRegionSize;
            ULONG Stride;
            ULONG PixelFormat;
            UINT ColorBasis;
            UINT PixelValueAccessMode;
        } Graphics;
    } Format;
} D3DKMDT_VIDPN_SOURCE_MODE;

typedef struct _D3DKMDT_VIDPN_TARGET_MODE {
    D3DKMDT_VIDEO_SIGNAL_INFO VideoSignalInfo;
    union {
        ULONG Value;
        struct {
            ULONG Preference : 2;
            ULONG Rgb : 6;
        };
    } WireFormatAndPreference;
} D3DKMDT_VIDPN_TARGET_MODE;

typedef struct _D3DKMDT_VIDPN_PRESENT_PATH {
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    D3DDDI_VIDEO_PRESENT_TARGET_ID VidPnTargetId;
    struct {
        D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling;
        UINT Rotation;
        struct {
            UINT Identity : 1;
            UINT Centered : 1;
            UINT Stretched : 1;
            UINT AspectRatioCenteredMax : 1;
            UINT Custom : 1;
        } ScalingSupport;
        struct {
            UINT Identity : 1;
            UINT Rotate90 : 1;
            UINT Rotate180 : 1;
            UINT Rotate270 : 1;
            UINT Offset0 : 1;
            UINT Offset90 : 1;
            UINT Offset180 : 1;
            UINT Offset270 : 1;
        } RotationSupport;
    } ContentTransformation;
    struct { LONG cx; LONG cy; } VisibleFromActiveTLOffset;
    struct { LONG cx; LONG cy; } VisibleFromActiveBROffset;
} D3DKMDT_VIDPN_PRESENT_PATH;

typedef struct _DXGKARG_ENUMVIDPNCOFUNCMODALITY {
    UINT EnumPivotType;
    struct {
        D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
        D3DDDI_VIDEO_PRESENT_TARGET_ID VidPnTargetId;
    } EnumPivot;
} DXGKARG_ENUMVIDPNCOFUNCMODALITY;

typedef struct _DXGK_VIDPNSOURCEMODESET_INTERFACE {
    NTSTATUS (*pfnCreateNewModeInfo)(D3DKMDT_HVIDPNSOURCEMODESET, D3DKMDT_VIDPN_SOURCE_MODE **);
    NTSTATUS (*pfnAddMode)(D3DKMDT_HVIDPNSOURCEMODESET, D3DKMDT_VIDPN_SOURCE_MODE *);
    NTSTATUS (*pfnReleaseModeInfo)(D3DKMDT_HVIDPNSOURCEMODESET, const D3DKMDT_VIDPN_SOURCE_MODE *);
} DXGK_VIDPNSOURCEMODESET_INTERFACE;

typedef struct _DXGK_VIDPNTARGETMODESET_INTERFACE {
    NTSTATUS (*pfnCreateNewModeInfo)(D3DKMDT_HVIDPNTARGETMODESET, D3DKMDT_VIDPN_TARGET_MODE **);
    NTSTATUS (*pfnAddMode)(D3DKMDT_HVIDPNTARGETMODESET, D3DKMDT_VIDPN_TARGET_MODE *);
    NTSTATUS (*pfnReleaseModeInfo)(D3DKMDT_HVIDPNTARGETMODESET, const D3DKMDT_VIDPN_TARGET_MODE *);
} DXGK_VIDPNTARGETMODESET_INTERFACE;

typedef struct _DXGK_VIDPNTOPOLOGY_INTERFACE {
    NTSTATUS (*pfnGetNumPaths)(D3DKMDT_HVIDPNTOPOLOGY, SIZE_T *);
    NTSTATUS (*pfnAcquireFirstPathInfo)(D3DKMDT_HVIDPNTOPOLOGY, const D3DKMDT_VIDPN_PRESENT_PATH **);
    NTSTATUS (*pfnAcquireNextPathInfo)(D3DKMDT_HVIDPNTOPOLOGY, const D3DKMDT_VIDPN_PRESENT_PATH *, const D3DKMDT_VIDPN_PRESENT_PATH **);
    NTSTATUS (*pfnReleasePathInfo)(D3DKMDT_HVIDPNTOPOLOGY, const D3DKMDT_VIDPN_PRESENT_PATH *);
    NTSTATUS (*pfnUpdatePathSupportInfo)(D3DKMDT_HVIDPNTOPOLOGY, const D3DKMDT_VIDPN_PRESENT_PATH *);
} DXGK_VIDPNTOPOLOGY_INTERFACE;

typedef struct _DXGK_VIDPN_INTERFACE {
    NTSTATUS (*pfnGetTopology)(D3DKMDT_HVIDPN, D3DKMDT_HVIDPNTOPOLOGY *, const DXGK_VIDPNTOPOLOGY_INTERFACE **);
    NTSTATUS (*pfnCreateNewSourceModeSet)(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_SOURCE_ID, D3DKMDT_HVIDPNSOURCEMODESET *, const DXGK_VIDPNSOURCEMODESET_INTERFACE **);
    NTSTATUS (*pfnAssignSourceModeSet)(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_SOURCE_ID, D3DKMDT_HVIDPNSOURCEMODESET);
    NTSTATUS (*pfnReleaseSourceModeSet)(D3DKMDT_HVIDPN, D3DKMDT_HVIDPNSOURCEMODESET);
    NTSTATUS (*pfnCreateNewTargetModeSet)(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_TARGET_ID, D3DKMDT_HVIDPNTARGETMODESET *, const DXGK_VIDPNTARGETMODESET_INTERFACE **);
    NTSTATUS (*pfnAssignTargetModeSet)(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_TARGET_ID, D3DKMDT_HVIDPNTARGETMODESET);
    NTSTATUS (*pfnReleaseTargetModeSet)(D3DKMDT_HVIDPN, D3DKMDT_HVIDPNTARGETMODESET);
} DXGK_VIDPN_INTERFACE;

typedef enum _DXGK_CHILD_STATUS_TYPE {
    StatusUninitialized = 0,
    StatusConnection = 1
} DXGK_CHILD_STATUS_TYPE;

typedef struct _DXGK_CHILD_STATUS {
    DXGK_CHILD_STATUS_TYPE Type;
    ULONG ChildUid;
    union {
        struct {
            BOOLEAN Connected;
        } HotPlug;
    };
} DXGK_CHILD_STATUS;

typedef struct _DEVICE_OBJECT {
    ULONG Dummy;
} DEVICE_OBJECT, *PDEVICE_OBJECT;

typedef void IO_WORKITEM_ROUTINE(PDEVICE_OBJECT DeviceObject, PVOID Context);
typedef IO_WORKITEM_ROUTINE *PIO_WORKITEM_ROUTINE;

typedef struct _IO_WORKITEM {
    PDEVICE_OBJECT DeviceObject;
    PIO_WORKITEM_ROUTINE Routine;
    PVOID Context;
    BOOLEAN Queued;
    BOOLEAN Allocated;
} IO_WORKITEM, *PIO_WORKITEM;

typedef struct _KMUTEX {
    ULONG Depth;
} KMUTEX;

typedef struct _KSPIN_LOCK {
    ULONG Held;
} KSPIN_LOCK;

typedef struct _KEVENT {
    BOOLEAN Signaled;
} KEVENT;

typedef struct _XSTATE_SAVE {
    ULONG Active;
} XSTATE_SAVE;

typedef BOOLEAN (*PKSYNCHRONIZE_ROUTINE)(PVOID Context);

static LONG InterlockedIncrement(volatile LONG *Target)
{
    return ++(*Target);
}

static LONG InterlockedExchange(volatile LONG *Target, LONG Value)
{
    LONG oldVal = *Target;
    *Target = Value;
    return oldVal;
}

/* The interrupt time stamps of the VSync ISR. The clock only has to move forward. */
typedef long long LONG64;

static LONG64 g_interrupt_time = 1000000LL;

static LONG64 KeQueryInterruptTime(void)
{
    g_interrupt_time += 10000LL;
    return g_interrupt_time;
}

static LONG64 InterlockedExchange64(volatile LONG64 *Target, LONG64 Value)
{
    LONG64 oldVal = *Target;
    *Target = Value;
    return oldVal;
}

static LONG InterlockedCompareExchange(volatile LONG *Dest, LONG Exchange, LONG Comperand)
{
    LONG oldVal = *Dest;
    if (oldVal == Comperand) {
        *Dest = Exchange;
    }
    return oldVal;
}

static LONG InterlockedOr(volatile LONG *Dest, LONG Value)
{
    LONG oldVal = *Dest;
    *Dest = (LONG)((ULONG)oldVal | (ULONG)Value);
    return oldVal;
}

static LONG InterlockedAnd(volatile LONG *Dest, LONG Value)
{
    LONG oldVal = *Dest;
    *Dest = (LONG)((ULONG)oldVal & (ULONG)Value);
    return oldVal;
}

/* ============================================================================
 * Real Pure-C Driver Headers (WDK-Free)
 * ========================================================================== */

#include "nagi_phx_dcn314_api.h"
#include "phoenix_dcn314_regs.h"
#include "phoenix_dcn314_routes.h"
#include "phoenix_dcn314_ext.h"
#include "phoenix_dcn314_ext_link.h"
#include "phoenix_dcn314_dp.h"
#include "phoenix_dcn314_dual.h"
#include "phoenix_route_alloc.h"
#include "display_backend.h"
#include "display_path.h"
#include "display_rotation.h"
#include "dcn_scale.h"
#include "display_io.h"
#include "dpaux.h"
#include "edid.h"
#include "plane_format.h"
#include "dcn_translate.h"
#include "dcn_2_0_1_sh_mask.h"
#include "otg_vsync.h"
#include "display_lifecycle.h"
#include "log_rate.h"

#define BC250_CHILD_UID BC250_DISPLAY_FIRST_UID

/* Exact inline BAR5 dword bounds check matching phoenix_host_ops_bridge.h. */
static __inline int Bc250PhxHostMmioBoundsValid(uint64_t Bar5Len, uint32_t DwordOffset)
{
    uint64_t byteOff;
    if (Bar5Len < 4ULL) {
        return 0;
    }
    byteOff = (uint64_t)DwordOffset << 2;
    return (byteOff <= (Bar5Len - 4ULL)) ? 1 : 0;
}

/* ============================================================================
 * Host-Shimmed KMD Types Matching phoenix_dcn314_dual_kmd.c & wddm.c
 * ========================================================================== */

typedef struct _BC250_FLIP_REQ {
    ULONGLONG CardAddress;
    ULONGLONG AllocationBytes;
    const BC250_SCALER_PLAN *Shape;
    ULONG Pitch;
    ULONG PlaneFormat;
    BOOLEAN Immediate;
} BC250_FLIP_REQ;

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
    BOOLEAN Unwound;
    BOOLEAN OsVsyncWanted;
    BOOLEAN DmubReady;
#ifdef PHX_TEST_EXPECT_RED
    BOOLEAN MonitorSavedVsyncArmed;
#endif
    volatile LONG VsyncArmed;
    volatile LONG VsyncCount;
    ULONG DmuSeg1Dw;
    ULONG DmuSeg2Dw;
    ULONG DmuSeg3Dw;
    ULONG Mp1Seg0Dw;
    ULONG DprefclkKhz;
    ULONGLONG BasePixelHz;
    ULONG CurrentPitchBytes;
    ULONG GopPitchBytes;
    BC250_PHX_DCN314_OTG_TIMING OtgTiming;
    PHOENIX_DCN314_REFRESH_MODE RefreshTimings[PHOENIX_DCN314_MAX_REFRESH_MODES];
    ULONG RefreshModeCount;
    ULONG ActiveRefreshIndex;
    ULONG SavedRefreshIndex;
    volatile LONG MonitorD0RetryState;
    volatile LONG ExtD0RetryState;
    ULONG MonitorD0LastError;
    ULONG ExtD0LastError;
#ifdef PHX_TEST_EXPECT_RED
    BOOLEAN ExtDpmsRolledBackByDriver;
#endif
    BC250_AUX_PATH AuxPaths[PHX_DDC_ENGINES];
    PHX_EXT_SNAPSHOT ExtSnapshot;
    PHX_EXT_PIPE ExtPipe;
    BC250_EDID_INFO ExtEdidInfo;
    BOOLEAN ExtEdidParsed;
    KMUTEX ExtPipeLock;
    KSPIN_LOCK HpdQueueLock;
    PIO_WORKITEM HpdWorkItem;
    KEVENT HpdIdleEvent;
    volatile LONG HpdWorkState;
    volatile LONG HpdClosing;
    BOOLEAN HpdIrqEnabled;
    volatile LONG ExtRouteGen;
    volatile LONG PendingHpdLongMask;
    volatile LONG PendingHpdRxMask;
} PHOENIX_DCN314_STATE;

typedef struct _PHOENIX_KMD_STATE {
    volatile ULONG *Bar5Regs;
    ULONGLONG Bar5Len;
    PHX_PORTS DisplayPorts;
    BC250_ATOM_STATUS DisplayPortsStatus;
    PHOENIX_DCN314_STATE Dcn314;
} PHOENIX_KMD_STATE;

typedef struct _TEST_WDDM_SOURCE {
    PHYSICAL_ADDRESS PrimaryAddress;
    ULONGLONG PrimaryBytes;
    ULONG PrimaryPitch;
    ULONG PrimaryPlaneFormat;
    BOOLEAN PrimaryNeedsRestore;
} TEST_WDDM_SOURCE;

typedef struct _TEST_WDDM_STATE {
    ULONG SourceCount;
    TEST_WDDM_SOURCE Source[BC250_SCANOUT_SOURCES];
} TEST_WDDM_STATE;

typedef struct _BC250_DEVICE {
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DCN_CAPS *DcnCaps;
    PVOID PhoenixKmd;
    PVOID Wddm;
    PDEVICE_OBJECT PhysicalDeviceObject;
    BOOLEAN FullWddm;
    BOOLEAN ModeActive;
    BOOLEAN VramEnabled;
    ULONGLONG VramMcBase;
    ULONGLONG VramLength;
    PHYSICAL_ADDRESS VramPhysical;
    BOOLEAN VidPnFlipEnabled;
    BOOLEAN DcnWriteEnabled;
    volatile LONG CommitBlankPending;
    volatile LONG DcnVsyncArmed;
    /* Witnesses of the real PhoenixDcn314VsyncInterrupt, in the order that function touches them. */
    volatile LONGLONG DcnVsyncEntryTime, DcnVsyncAckTime;
    volatile LONG DcnVsyncNoMmio, DcnVsyncFlipDisabled, DcnVsyncUnarmed, DcnVsyncNoEvent;
    volatile LONG DcnVsyncReadFailed, DcnVsyncAckFailed, DcnVsyncRefused, DcnVsyncLastStatus;
    volatile LONG DcnVsyncAckNoToken, DcnVsyncTicks;
    volatile LONG OtgActiveMask;
    BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
    volatile LONG DcnFlipsHardware;
    volatile LONG DcnFlipRefused;
    volatile LONG RetainedPowerPhase;
    BOOLEAN SourceVisible;
    BOOLEAN DcnBlanked;
    struct {
        ULONG Width;
        ULONG Height;
        ULONG Pitch;
    } Post;
    D3DKMDT_VIDEO_SIGNAL_INFO InheritedSignal;
    ULONG CommittedSourceWidth;
    ULONG CommittedSourceHeight;
    ULONG CommittedSourceFormat;
    struct {
        ULONG InheritedSupport;
        volatile LONG InheritedCommitCalls;
        volatile LONG InheritedCofuncCalls;
        volatile LONG InheritedSupportCalls;
    } Modeset;
    BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
    volatile LONG PhxExtFaultTeardownLogged;
    struct {
        HANDLE DeviceHandle;
        NTSTATUS (*DxgkCbSynchronizeExecution)(HANDLE, PKSYNCHRONIZE_ROUTINE, PVOID, ULONG, BOOLEAN *);
        NTSTATUS (*DxgkCbIndicateChildStatus)(HANDLE, DXGK_CHILD_STATUS *);
        NTSTATUS (*DxgkCbQueryVidPnInterface)(D3DKMDT_HVIDPN, ULONG, const DXGK_VIDPN_INTERFACE **);
        void (*DxgkCbQueueDpc)(HANDLE);
    } Dxgk;
} BC250_DEVICE;

/* ============================================================================
 * Test Check Infrastructure & Simulated DCN 3.1.4 BAR5 / AUX / SMU / DMUB HW
 * ========================================================================== */

static unsigned g_checks = 0u;
static unsigned g_failures = 0u;

#define CHECK(cond, name) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL: %s (line %u)\n", (name), (unsigned)__LINE__); \
    } \
} while (0)

#define KMD_BAR5_DWORDS         0x10000u
#define KMD_SEG1_BASE_DW        0x04000u
#define KMD_SEG2_BASE_DW        0x08000u
#define KMD_SEG3_BASE_DW        0x0C000u
#define KMD_VRAM_MC_BASE        0x800000000ULL
#define KMD_VRAM_LENGTH         0x100000000ULL
#define KMD_VRAM_PA_BASE        0x100000000ULL
#define KMD_STATIC_PRIMARY_ADDR 0x800100000ULL
#define KMD_INITIAL_COMPBUF     22u
#define KMD_LIVE_DET0           5u
#define KMD_AUX_CTRL5_SEED      0xAABB5000u
#define KMD_AUX_RX_CTRL1_SEED   0x00000123u

#ifndef BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A
#define BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A 0x04FDu
#define BC250_PHX_DCN314_DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL    0x0522u
#endif

typedef struct _TEST_AUX_MODEL {
    uint8_t tx_buf[32];
    uint32_t tx_len;
    uint8_t rx_buf[32];
    uint32_t rx_len;
    uint32_t sw_index;
    uint32_t i2c_seg;
    uint32_t i2c_offset;
} TEST_AUX_MODEL;

typedef struct _TEST_NOTIFY_EV {
    ULONG TargetId;
    BOOLEAN Connected;
    ULONG LinkTargetType;
} TEST_NOTIFY_EV;

typedef void (*TEST_HOOK_FN)(void *Ctx);

typedef struct _TEST_HW {
    ULONG bar5[KMD_BAR5_DWORDS];
    uint32_t mp1[0x400];
    uint8_t dmub_ring[NAGI_PHX_DMUB_RB_MAX_SIZE];
    TEST_AUX_MODEL aux[BC250_PHX_DCN314_AUX_COUNT];
    uint8_t dpcd[0x1000];
    uint8_t dpcd_esi[16];
    uint8_t dpcd_lttpr[8];
    uint8_t edid[BC250_EDID_MAX_BYTES];
    uint32_t edid_len;
    uint32_t aux_tx_count[BC250_PHX_DCN314_AUX_COUNT];

    /* Runtime HW simulation flags & delays. */
    uint32_t dp_dto1_enabled;
    uint32_t dp_eq_locked;
    uint32_t dmub_poll_counter;
    uint32_t otg1_stop_reads_left;
    uint32_t hubp1_drain_delay_reads;
    uint32_t hubp1_drain_reads_left;
    uint32_t vid_stream_clear_reads;
    int dmub_alt_is_usb;
    int dmub_alt_is_dp4;
    int fail_dp_train_cr;
    int fail_dp_train_eq;
    int fail_otg1_enable;
    int fail_otg1_stop_stuck;
    int fail_hubp1_drain;
    int force_short_hpd_lane_loss;

    /* MMIO & write counters. */
    uint32_t total_hw_writes;
    uint32_t non_hpd_ack_hw_writes;
    uint32_t hpd_ctl_writes[BC250_PHX_DCN314_HPD_COUNT];
    uint32_t pipe0_writes;
    uint32_t smu_calls;
    uint32_t dmub_tx_cmds;
    uint32_t dmub_alt_cmds;
    uint32_t dmub_clk_cmds;
    uint32_t hdcp_dpcd_touches;
    uint32_t mmio_oob_errors;

    /* VSync MMIO read/write counters & fault injection for real phoenix_dcn314.c VSync code. */
    uint32_t otg0_gss_reads;
    uint32_t otg0_gss_writes;
    uint32_t otg1_gss_reads;
    uint32_t otg1_gss_writes;
    uint32_t vsync_fail_read_reg;
    uint32_t vsync_fail_read_nth;
    uint32_t vsync_fail_write_reg;
    uint32_t vsync_fail_write_nth;
    int vsync_fail_write_mutate;
    uint32_t vsync_corrupt_read_reg;
    uint32_t vsync_corrupt_read_nth;
} TEST_HW;

typedef struct _TEST_CTX {
    KIRQL irql;
    ULONG in_wddm_section;
    ULONG ext_lock_depth;
    ULONG hpd_spinlock_depth;
    ULONG pool_live_allocs;
    ULONG mm_live_maps;
    ULONG xstate_depth;
    ULONG nt_assert_failures;
    ULONG log_count;
    ULONG log_in_section_errors;
    char prev_log[256];
    char last_log[256];
    uint32_t pipe0_writes_before;
    ULONG stall_calls;
    ULONG delay_calls;
    ULONG delay_in_section_errors;
    ULONG wddm_run_section_calls;
    ULONG vsync_enable_calls;
    ULONG vsync_reconcile_calls;
    BOOLEAN last_vsync_on;
    NTSTATUS fail_vsync_enable;
    ULONG pipe0_vis_calls;
    ULONG pipe0_set_vis_calls;
    BOOLEAN last_pipe0_vis;
    BOOLEAN pipe0_set_vis_saw_otg1_running;
    BOOLEAN pipe0_set_vis_saw_ext_active;
    ULONG pipe0_refresh_calls;
    ULONG pipe0_writer_bridge_calls;
    ULONG pipe0_flip_calls;
    ULONG source_mode_w[BC250_SCANOUT_SOURCES];
    ULONG source_mode_h[BC250_SCANOUT_SOURCES];
    BOOLEAN inject_teardown_override;
    NTSTATUS inject_teardown_status;
    ULONG teardown_spy_calls;
    ULONG queue_dpc_calls;
    ULONG otg_bind_stopped_calls;
    ULONG otg_set_running_calls;
    ULONG otg_detach_calls;
    ULONG otg_pause_recommit_calls;
    ULONG otg_resume_recommit_calls;
    NTSTATUS fail_resume_recommit;
    /* A synchronization refusal of the OTG bind, as a commit path sees it. */
    NTSTATUS fail_otg_bind_stopped;
    BOOLEAN fail_otg_bind_after_callback;
    ULONG link_probe_calls;
    ULONG link_enable_calls;
    ULONG link_disable_calls;
    ULONG link_hpd_calls;
    BOOLEAN conn_model_active;
    ULONG notify_count;
    TEST_NOTIFY_EV notify_events[16];
    IO_WORKITEM hpd_work_storage;
    BOOLEAN fail_hpd_alloc;

    /* HUBP1_DCHUBP_CNTL section-lock audit counters. */
    int track_hubp1_cntl_section;
    ULONG hubp1_cntl_writes_inside_section;
    ULONG hubp1_cntl_writes_outside_section;

    /* Interleaving hooks for section, probe, and ExtPipeLock race tests. */
    ULONG ext_lock_acquires;
    TEST_HOOK_FN on_hubp1_cntl_write;
    void *on_hubp1_cntl_write_ctx;
    TEST_HOOK_FN on_hubp1_cntl_read;
    void *on_hubp1_cntl_read_ctx;
    TEST_HOOK_FN on_delay_hook;
    void *on_delay_ctx;
    TEST_HOOK_FN on_before_vsync_sync;
    void *on_before_vsync_sync_ctx;
    TEST_HOOK_FN on_after_section;
    void *on_after_section_ctx;
    TEST_HOOK_FN on_ext_lock_release;
    void *on_ext_lock_release_ctx;
    TEST_HOOK_FN post_probe_hook;
    void *post_probe_ctx;
    ULONG post_probe_fired;
    ULONG post_probe_unlocked_ok;
    /* The refusal the refresh step of a commit returns, for the inherited commit cases. */
    BOOLEAN inject_refresh_override;
    BOOLEAN reject_before_refresh_write;
    NTSTATUS inject_refresh_status;
} TEST_CTX;

static TEST_HW g_hw;
static TEST_CTX g_test;
static BC250_DEVICE g_dev;
static PHOENIX_KMD_STATE g_kmd;
static TEST_WDDM_STATE g_wddm;
static DEVICE_OBJECT g_pdo;

/* Forward declarations of real functions defined later in phoenix_dcn314_dual_kmd.c. */
NTSTATUS PhoenixDcn314FlipPipe1Ex(BC250_DEVICE *Device,
                                  const BC250_FLIP_REQ *Req,
                                  ULONGLONG *PhysicalOut,
                                  BOOLEAN *Wrote);

/* ============================================================================
 * WDK Kernel Runtime Shims (Synchronization, Memory, Delays, Work Items)
 * ========================================================================== */

static KIRQL KeGetCurrentIrql(void)
{
    return g_test.irql;
}

#define NT_ASSERT(cond) do { \
    if (!(cond)) { \
        g_test.nt_assert_failures++; \
    } \
} while (0)

static NTSTATUS KeWaitForSingleObject(PVOID Object,
                                      int WaitReason,
                                      int WaitMode,
                                      BOOLEAN Alertable,
                                      LARGE_INTEGER *Timeout)
{
    UNREFERENCED_PARAMETER(WaitReason);
    UNREFERENCED_PARAMETER(WaitMode);
    UNREFERENCED_PARAMETER(Alertable);
    UNREFERENCED_PARAMETER(Timeout);
    if (g_test.irql > APC_LEVEL || g_test.in_wddm_section != 0u) {
        g_test.nt_assert_failures++;
    }
    if (Object == (PVOID)&g_kmd.Dcn314.ExtPipeLock) {
        if (g_test.ext_lock_depth != 0u) {
            g_test.nt_assert_failures++;
        }
        g_kmd.Dcn314.ExtPipeLock.Depth++;
        g_test.ext_lock_depth++;
        g_test.ext_lock_acquires++;
    } else if (Object == (PVOID)&g_kmd.Dcn314.HpdIdleEvent) {
        if (!g_kmd.Dcn314.HpdIdleEvent.Signaled && g_test.hpd_work_storage.Queued &&
            g_test.hpd_work_storage.Routine != NULL) {
            PIO_WORKITEM_ROUTINE fn = g_test.hpd_work_storage.Routine;
            PVOID ctx = g_test.hpd_work_storage.Context;
            PDEVICE_OBJECT pdo = g_test.hpd_work_storage.DeviceObject;
            g_test.hpd_work_storage.Queued = FALSE;
            fn(pdo, ctx);
        }
    }
    return STATUS_SUCCESS;
}

static LONG KeReleaseMutex(KMUTEX *Mutex, BOOLEAN Wait)
{
    UNREFERENCED_PARAMETER(Wait);
    if (Mutex->Depth == 0u || g_test.ext_lock_depth == 0u) {
        g_test.nt_assert_failures++;
        return 0L;
    }
    Mutex->Depth--;
    g_test.ext_lock_depth--;
    if (Mutex == &g_kmd.Dcn314.ExtPipeLock && g_test.on_ext_lock_release != NULL) {
        TEST_HOOK_FN fn = g_test.on_ext_lock_release;
        void *ctx = g_test.on_ext_lock_release_ctx;
        g_test.on_ext_lock_release = NULL;
        g_test.on_ext_lock_release_ctx = NULL;
        fn(ctx);
    }
    return 1L;
}

static void KeAcquireSpinLock(KSPIN_LOCK *Lock, KIRQL *OldIrql)
{
    *OldIrql = g_test.irql;
    if (g_test.irql < DISPATCH_LEVEL) {
        g_test.irql = DISPATCH_LEVEL;
    }
    Lock->Held++;
    g_test.hpd_spinlock_depth++;
}

static void KeReleaseSpinLock(KSPIN_LOCK *Lock, KIRQL OldIrql)
{
    if (Lock->Held == 0u || g_test.hpd_spinlock_depth == 0u) {
        g_test.nt_assert_failures++;
    } else {
        Lock->Held--;
        g_test.hpd_spinlock_depth--;
    }
    g_test.irql = OldIrql;
}

static LONG KeSetEvent(KEVENT *Event, LONG Increment, BOOLEAN Wait)
{
    LONG prev = Event->Signaled ? 1L : 0L;
    UNREFERENCED_PARAMETER(Increment);
    UNREFERENCED_PARAMETER(Wait);
    Event->Signaled = TRUE;
    return prev;
}

static void KeClearEvent(KEVENT *Event)
{
    Event->Signaled = FALSE;
}

static PIO_WORKITEM IoAllocateWorkItem(PDEVICE_OBJECT DeviceObject)
{
    if (g_test.fail_hpd_alloc) return NULL;
    memset(&g_test.hpd_work_storage, 0, sizeof(g_test.hpd_work_storage));
    g_test.hpd_work_storage.DeviceObject = DeviceObject;
    g_test.hpd_work_storage.Allocated = TRUE;
    return &g_test.hpd_work_storage;
}

static void IoFreeWorkItem(PIO_WORKITEM WorkItem)
{
    if (WorkItem != NULL) {
        WorkItem->Allocated = FALSE;
        WorkItem->Queued = FALSE;
    }
}

static void IoQueueWorkItem(PIO_WORKITEM WorkItem,
                            PIO_WORKITEM_ROUTINE WorkerRoutine,
                            int QueueType,
                            PVOID Context)
{
    UNREFERENCED_PARAMETER(QueueType);
    if (WorkItem != NULL) {
        WorkItem->Routine = WorkerRoutine;
        WorkItem->Context = Context;
        WorkItem->Queued = TRUE;
    }
}

static PVOID ExAllocatePool2(ULONGLONG Flags, SIZE_T NumberOfBytes, ULONG Tag)
{
    PVOID p;
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(Tag);
    if (NumberOfBytes == 0u) {
        return NULL;
    }
    p = calloc(1u, NumberOfBytes);
    if (p != NULL) {
        g_test.pool_live_allocs++;
    }
    return p;
}

static void ExFreePoolWithTag(PVOID P, ULONG Tag)
{
    UNREFERENCED_PARAMETER(Tag);
    if (P != NULL) {
        if (g_test.pool_live_allocs > 0u) {
            g_test.pool_live_allocs--;
        }
        free(P);
    }
}

static PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, ULONG Protect)
{
    UNREFERENCED_PARAMETER(Protect);
    if (PhysicalAddress.QuadPart < (LONGLONG)KMD_VRAM_PA_BASE ||
        (ULONGLONG)(PhysicalAddress.QuadPart - (LONGLONG)KMD_VRAM_PA_BASE) >= KMD_VRAM_LENGTH ||
        NumberOfBytes == 0u || NumberOfBytes > sizeof(g_hw.dmub_ring)) {
        return NULL;
    }
    g_test.mm_live_maps++;
    return (PVOID)g_hw.dmub_ring;
}

static void MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes)
{
    UNREFERENCED_PARAMETER(BaseAddress);
    UNREFERENCED_PARAMETER(NumberOfBytes);
    if (g_test.mm_live_maps > 0u) {
        g_test.mm_live_maps--;
    }
}

static NTSTATUS KeSaveExtendedProcessorState(ULONGLONG Mask, XSTATE_SAVE *Save)
{
    UNREFERENCED_PARAMETER(Mask);
    if (Save != NULL) {
        Save->Active = 1u;
    }
    g_test.xstate_depth++;
    return STATUS_SUCCESS;
}

static void KeRestoreExtendedProcessorState(XSTATE_SAVE *Save)
{
    if (Save != NULL && Save->Active != 0u) {
        Save->Active = 0u;
    }
    if (g_test.xstate_depth > 0u) {
        g_test.xstate_depth--;
    }
}

static void KeStallExecutionProcessor(ULONG Microseconds)
{
    UNREFERENCED_PARAMETER(Microseconds);
    g_test.stall_calls++;
}

static NTSTATUS KeDelayExecutionThread(int WaitMode, BOOLEAN Alertable, const LARGE_INTEGER *Interval)
{
    UNREFERENCED_PARAMETER(WaitMode);
    UNREFERENCED_PARAMETER(Alertable);
    UNREFERENCED_PARAMETER(Interval);
    if (g_test.in_wddm_section != 0u || g_test.irql > APC_LEVEL) {
        g_test.delay_in_section_errors++;
    }
    g_test.delay_calls++;
    if (g_test.on_delay_hook != NULL) {
        g_test.on_delay_hook(g_test.on_delay_ctx);
    }
    return STATUS_SUCCESS;
}

static void GuardLog(const char *Format, ...)
{
    va_list args;
    if (g_test.in_wddm_section != 0u || g_test.irql > DISPATCH_LEVEL) {
        g_test.log_in_section_errors++;
    }
    g_test.log_count++;
    memcpy(g_test.prev_log, g_test.last_log, sizeof(g_test.prev_log));
    va_start(args, Format);
    (void)vsnprintf(g_test.last_log, sizeof(g_test.last_log), Format, args);
    va_end(args);
}

/* ============================================================================
 * Simulated DCN 3.1.4 BAR5 / AUX / DPCD / DMUB / MP1 Hardware Model
 * ========================================================================== */

static int hw_is_pipe0_seg2(uint32_t off)
{
    if (off == BC250_PHX_DCN314_PHYASYMCLK_CLOCK_CNTL ||
        off == BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DOMAIN0_PG_CONFIG &&
        off < (BC250_PHX_DCN314_DOMAIN0_PG_CONFIG + BC250_PHX_DCN314_DOMAIN_PG_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_HUBP0_DCSURF_SURFACE_CONFIG &&
        off < (BC250_PHX_DCN314_HUBP0_DCSURF_SURFACE_CONFIG + BC250_PHX_DCN314_HUBP_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DPP_TOP0_DPP_CONTROL &&
        off < (BC250_PHX_DCN314_DPP_TOP0_DPP_CONTROL + BC250_PHX_DCN314_DPP_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_FMT0_FMT_BIT_DEPTH_CONTROL &&
        off < (BC250_PHX_DCN314_FMT0_FMT_BIT_DEPTH_CONTROL + BC250_PHX_DCN314_OPP_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL &&
        off < (BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL + BC250_PHX_DCN314_ODM_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_OTG0_H_TOTAL &&
        off < (BC250_PHX_DCN314_OTG0_H_TOTAL + BC250_PHX_DCN314_OTG_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS &&
        off < (BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS + BC250_PHX_DCN314_HPD_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL &&
        off < (BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + BC250_PHX_DCN314_AUX_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DIG0_DIG_FE_CNTL &&
        off < (BC250_PHX_DCN314_DIG0_DIG_FE_CNTL + BC250_PHX_DCN314_DIG_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DC_GPIO_DDC1_MASK &&
        off < (BC250_PHX_DCN314_DC_GPIO_DDC1_MASK + BC250_PHX_DCN314_DDC_GPIO_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_PWRSEQ0_PANEL_PWRSEQ_CNTL &&
        off <= (BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK + 3u)) {
        return 1;
    }
    return 0;
}

static void hw_dpcd_update_training_status(TEST_HW *hw, uint8_t out6[6])
{
    uint8_t lanes = hw->dpcd[PHX_DPCD_LANE_COUNT_SET] & 0x1Fu;
    uint8_t pat = hw->dpcd[PHX_DPCD_TRAINING_PATTERN_SET] & 0x0Fu;
    uint8_t curVs = hw->dpcd[PHX_DPCD_TRAINING_LANE0_SET] & 0x03u;
    uint8_t i;

    memset(out6, 0, 6u);
    if (lanes > 4u) {
        lanes = 4u;
    }
    if (pat == 1u) {
        hw->dp_eq_locked = 0u;
        if (hw->fail_dp_train_cr != 0) {
            uint8_t reqVs = (curVs < 3u) ? (uint8_t)(curVs + 1u) : 3u;
            uint8_t adj = (uint8_t)(reqVs | (reqVs << 4u));
            out6[4] = adj;
            out6[5] = adj;
        } else {
            for (i = 0u; i < lanes; i++) {
                out6[i >> 1u] |= (uint8_t)(0x01u << ((i & 1u) * 4u));
            }
        }
    } else if (pat == 2u || pat == 3u || pat == 7u) {
        for (i = 0u; i < lanes; i++) {
            out6[i >> 1u] |= (uint8_t)(0x01u << ((i & 1u) * 4u));
        }
        if (hw->fail_dp_train_eq == 0) {
            for (i = 0u; i < lanes; i++) {
                out6[i >> 1u] |= (uint8_t)(0x07u << ((i & 1u) * 4u));
            }
            out6[2] = 0x01u;
            hw->dp_eq_locked = 1u;
        } else {
            hw->dp_eq_locked = 0u;
        }
    } else {
        if (hw->dp_eq_locked != 0u && hw->force_short_hpd_lane_loss == 0) {
            for (i = 0u; i < lanes; i++) {
                out6[i >> 1u] |= (uint8_t)(0x07u << ((i & 1u) * 4u));
            }
            out6[2] = 0x01u;
        }
    }
    hw->dpcd[0x202] = out6[0];
    hw->dpcd[0x203] = out6[1];
    hw->dpcd[0x204] = out6[2];
    hw->dpcd[0x205] = out6[3];
    hw->dpcd[0x206] = out6[4];
    hw->dpcd[0x207] = out6[5];
    hw->dpcd_esi[10] = out6[0];
    hw->dpcd_esi[11] = out6[1];
    hw->dpcd_esi[12] = out6[2];
}

static void hw_aux_execute(TEST_HW *hw, uint32_t eng)
{
    TEST_AUX_MODEL *a = &hw->aux[eng];
    uint32_t base = KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL +
                    eng * BC250_PHX_DCN314_AUX_STRIDE;
    uint32_t hdr, cmd, addr, len, i;

    hw->aux_tx_count[eng]++;
    a->rx_len = 0u;
    if (a->tx_len < 3u) {
        hw->bar5[base + 4u] = DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK;
        return;
    }
    hdr = ((uint32_t)a->tx_buf[0] << 16u) | ((uint32_t)a->tx_buf[1] << 8u) | (uint32_t)a->tx_buf[2];
    cmd = (hdr >> 20u) & 0x0Fu;
    addr = hdr & 0xFFFFFu;
    len = (a->tx_len >= 4u) ? ((uint32_t)a->tx_buf[3] + 1u) : 0u;

    if ((cmd == 0x8u || cmd == 0x9u) &&
        addr <= PHX_DPCD_HDCP_RANGE_END &&
        (len == 0u || (addr + len - 1u) >= PHX_DPCD_HDCP_RANGE_START)) {
        hw->hdcp_dpcd_touches++;
        a->rx_buf[0] = 0x10u;
        a->rx_len = 1u;
        hw->bar5[base + 4u] = DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK |
                              Bc250DispField(DP_AUX0_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT_MASK, a->rx_len);
        return;
    }

    a->rx_buf[0] = 0x00u;
    a->rx_len = 1u;

    if (cmd == 0x9u) {
        if (addr >= PHX_DPCD_LTTPR_REV && addr < (PHX_DPCD_LTTPR_REV + 8u)) {
            if (hw->dpcd_lttpr[0] == 0u) {
                a->rx_buf[0] = 0x10u;
                a->rx_len = 1u;
            } else {
                for (i = 0u; i < len && (1u + i) < sizeof(a->rx_buf); i++) {
                    uint32_t idx = (addr - PHX_DPCD_LTTPR_REV) + i;
                    a->rx_buf[a->rx_len++] = (idx < sizeof(hw->dpcd_lttpr)) ? hw->dpcd_lttpr[idx] : 0u;
                }
            }
        } else if (addr == PHX_DPCD_LANE0_1_STATUS && len == 6u) {
            uint8_t st[6];
            hw_dpcd_update_training_status(hw, st);
            for (i = 0u; i < 6u; i++) {
                a->rx_buf[a->rx_len++] = st[i];
            }
        } else if (addr >= PHX_DPCD_SINK_COUNT_ESI && addr < (PHX_DPCD_SINK_COUNT_ESI + 16u)) {
            for (i = 0u; i < len && (1u + i) < sizeof(a->rx_buf); i++) {
                uint32_t idx = (addr - PHX_DPCD_SINK_COUNT_ESI) + i;
                uint8_t b = (idx < sizeof(hw->dpcd_esi)) ? hw->dpcd_esi[idx] : 0u;
                if (hw->force_short_hpd_lane_loss != 0 && (idx == 10u || idx == 11u || idx == 12u)) {
                    b = 0x00u;
                }
                a->rx_buf[a->rx_len++] = b;
            }
        } else {
            for (i = 0u; i < len && (1u + i) < sizeof(a->rx_buf); i++) {
                uint32_t ra = addr + i;
                a->rx_buf[a->rx_len++] = (ra < sizeof(hw->dpcd)) ? hw->dpcd[ra] : 0u;
            }
        }
    } else if (cmd == 0x8u) {
        for (i = 0u; i < len && (4u + i) < a->tx_len; i++) {
            uint32_t wa = addr + i;
            uint8_t b = a->tx_buf[4u + i];
            if (wa == PHX_DPCD_DEVICE_SERVICE_IRQ_VECTOR) {
                hw->dpcd[wa] &= (uint8_t)(~b);
            } else if (wa == PHX_DPCD_DEVICE_SERVICE_IRQ_ESI0) {
                hw->dpcd_esi[1] &= (uint8_t)(~b);
            } else if (wa < sizeof(hw->dpcd)) {
                hw->dpcd[wa] = b;
            }
            /* Re-training starts when pattern is written: clear simulated lane loss. */
            if (wa == PHX_DPCD_TRAINING_PATTERN_SET && (b & 0x0Fu) != 0u) {
                hw->force_short_hpd_lane_loss = 0;
            }
        }
    } else if ((cmd & 0x8u) == 0u) {
        uint32_t isRead = (cmd & 0x1u);
        if (!isRead && addr == 0x30u && a->tx_len >= 5u) {
            a->i2c_seg = a->tx_buf[4];
        } else if (!isRead && addr == 0x50u && a->tx_len >= 5u) {
            a->i2c_offset = a->tx_buf[4];
        } else if (isRead && addr == 0x50u) {
            for (i = 0u; i < len && (1u + i) < sizeof(a->rx_buf); i++) {
                uint32_t pos = (a->i2c_seg * 256u) + a->i2c_offset + i;
                a->rx_buf[a->rx_len++] = (pos < hw->edid_len) ? hw->edid[pos] : 0u;
            }
            a->i2c_offset += len;
        }
    }

    hw->bar5[base + 4u] = DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK |
                          Bc250DispField(DP_AUX0_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT_MASK, a->rx_len);
}

static ULONG hw_bar5_read_seg2(uint32_t off)
{
    const uint32_t dw = KMD_SEG2_BASE_DW + off;
    uint32_t k;

    if (off == BC250_PHX_DCN314_DMCUB_INBOX1_RPTR) {
        uint32_t rptr = g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_RPTR];
        uint32_t wptr = g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_WPTR];
        if (rptr != wptr) {
            if (g_hw.dmub_poll_counter == 0u) {
                g_hw.dmub_poll_counter = 1u;
            } else {
                uint8_t *slot = &g_hw.dmub_ring[rptr];
                if (slot[0] == NAGI_PHX_DMUB_CMD_VBIOS) {
                    if (slot[1] == NAGI_PHX_DMUB_VBIOS_DIG1_TRANSMITTER_CONTROL) {
                        g_hw.dmub_tx_cmds++;
                        if (slot[4] == 0u) {
                            g_hw.pipe0_writes++;
                        }
                    } else if (slot[1] == NAGI_PHX_DMUB_VBIOS_TRANSMITTER_QUERY_DP_ALT) {
                        g_hw.dmub_alt_cmds++;
                        slot[5] = (uint8_t)(g_hw.dmub_alt_is_usb ? 1u : 0u);
                        slot[6] = 0u;
                        slot[7] = (uint8_t)(g_hw.dmub_alt_is_dp4 ? 1u : 0u);
                    }
                } else if (slot[0] == NAGI_PHX_DMUB_CMD_CLK_MGR &&
                           slot[1] == NAGI_PHX_DMUB_CLK_MGR_NOTIFY_CLOCKS) {
                    g_hw.dmub_clk_cmds++;
                }
                g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_RPTR] = wptr;
                g_hw.dmub_poll_counter = 0u;
            }
        }
        return g_hw.bar5[dw];
    }

    if (off == (BC250_PHX_DCN314_OTG0_CONTROL + BC250_PHX_DCN314_OTG_STRIDE)) {
        uint32_t cur = g_hw.bar5[dw];
        if ((cur & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) == 0u &&
            (cur & BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK) != 0u &&
            g_hw.dp_dto1_enabled != 0u &&
            g_hw.fail_otg1_stop_stuck == 0) {
            if (g_hw.otg1_stop_reads_left > 0u) {
                g_hw.otg1_stop_reads_left--;
            } else {
                cur &= ~BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
                g_hw.bar5[dw] = cur;
            }
        }
        return cur;
    }

    if (off == (BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + BC250_PHX_DCN314_HUBP_STRIDE)) {
        const uint32_t drainMask = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                                   BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
        uint32_t cur;
        if (g_test.on_hubp1_cntl_read != NULL) {
            g_test.on_hubp1_cntl_read(g_test.on_hubp1_cntl_read_ctx);
        }
        cur = g_hw.bar5[dw];
        if ((cur & drainMask) == drainMask &&
            (cur & BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) == 0u &&
            g_hw.fail_hubp1_drain == 0) {
            if (g_hw.hubp1_drain_reads_left > 0u) {
                g_hw.hubp1_drain_reads_left--;
            } else {
                cur |= BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ;
                g_hw.bar5[dw] = cur;
            }
        }
        return cur;
    }

    for (k = 0u; k < BC250_PHX_DCN314_DIG_COUNT; k++) {
        uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + k * BC250_PHX_DCN314_DIG_STRIDE;
        uint32_t fifoReg = BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + k * BC250_PHX_DCN314_DIG_STRIDE;
        if (off == vidReg &&
            (g_hw.bar5[dw] & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) == 0u &&
            (g_hw.bar5[dw] & BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK) != 0u) {
            if (g_hw.vid_stream_clear_reads > 0u) {
                g_hw.vid_stream_clear_reads--;
            } else {
                g_hw.bar5[dw] &= ~BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
            }
        }
        if (off == fifoReg) {
            if ((g_hw.bar5[dw] & BC250_PHX_DCN314_DIG_FIFO_RESET_MASK) != 0u) {
                g_hw.bar5[dw] |= BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            } else {
                g_hw.bar5[dw] &= ~BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            }
        }
    }

    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        uint32_t base = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE;
        if (off == (base + 6u)) {
            TEST_AUX_MODEL *a = &g_hw.aux[k];
            uint32_t cur = g_hw.bar5[dw];
            if ((cur & DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_RW_MASK) != 0u) {
                uint8_t b = (a->sw_index < a->rx_len) ? a->rx_buf[a->sw_index++] : 0u;
                return (ULONG)((cur & ~DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK) |
                               Bc250DispField(DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK, b));
            }
            return cur;
        }
    }

    return g_hw.bar5[dw];
}

static void hw_bar5_write_seg1(uint32_t off, ULONG val)
{
    const uint32_t dw = KMD_SEG1_BASE_DW + off;
    uint32_t k;

    g_hw.total_hw_writes++;
    g_hw.non_hpd_ack_hw_writes++;
    if ((off >= BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL &&
         off < (BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + BC250_PHX_DCN314_DCCG_OTG_STRIDE)) ||
        off == BC250_PHX_DCN314_DPPCLK0_DTO_PARAM) {
        g_hw.pipe0_writes++;
    }
    if (off == BC250_PHX_DCN314_DPPCLK_DTO_CTRL && ((val ^ g_hw.bar5[dw]) & 0x0Fu) != 0u) {
        g_hw.pipe0_writes++;
    }
    if (off == BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV && ((val ^ g_hw.bar5[dw]) & 0x07u) != 0u) {
        g_hw.pipe0_writes++;
    }
    for (k = 1u; k < BC250_PHX_DCN314_OTG_COUNT; k++) {
        uint32_t pixCntl = BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + k * BC250_PHX_DCN314_DCCG_OTG_STRIDE;
        if (off == pixCntl) {
            if ((val & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u) {
                val |= BC250_PHX_DCN314_PIXRATE_DPDTO0_EN_STATUS;
                if (k == 1u) {
                    g_hw.dp_dto1_enabled = 1u;
                }
            } else {
                val &= ~BC250_PHX_DCN314_PIXRATE_DPDTO0_EN_STATUS;
                if (k == 1u) {
                    g_hw.dp_dto1_enabled = 0u;
                }
            }
        }
    }
    g_hw.bar5[dw] = val;
}

static void hw_bar5_write_seg2(uint32_t off, ULONG val)
{
    const uint32_t dw = KMD_SEG2_BASE_DW + off;
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    const uint32_t oOff = BC250_PHX_DCN314_OTG_STRIDE;
    int isHpdAckReg = 0;
    uint32_t k;

    for (k = 0u; k < BC250_PHX_DCN314_HPD_COUNT; k++) {
        uint32_t ctlReg = BC250_PHX_DCN314_HPD0_DC_HPD_INT_CONTROL + k * BC250_PHX_DCN314_HPD_STRIDE;
        if (off == ctlReg) {
            g_hw.hpd_ctl_writes[k]++;
            isHpdAckReg = 1;
        }
    }
    g_hw.total_hw_writes++;
    if (!isHpdAckReg) {
        g_hw.non_hpd_ack_hw_writes++;
    }
    if (hw_is_pipe0_seg2(off)) {
        g_hw.pipe0_writes++;
    }
    if (off == BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5 && ((val ^ g_hw.bar5[dw]) & (1u << 12u)) != 0u) {
        g_hw.pipe0_writes++;
    }

    if (off == BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL) {
        uint32_t reqSize = (uint32_t)val & BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_MASK;
        g_hw.bar5[dw] = ((uint32_t)val & ~BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) |
                        (reqSize << BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT);
        return;
    }

    if (off == (BC250_PHX_DCN314_OTG0_CONTROL + oOff)) {
        uint32_t prevCur = g_hw.bar5[dw] & BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
        uint32_t nextVal = (uint32_t)val & ~BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
        if ((val & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0u) {
            g_hw.otg1_stop_reads_left = 0u;
            if (g_hw.fail_otg1_enable == 0 && g_hw.dp_dto1_enabled != 0u) {
                nextVal |= BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
            } else {
                nextVal |= prevCur;
            }
        } else {
            if (prevCur != 0u && (g_hw.dp_dto1_enabled == 0u || g_hw.fail_otg1_stop_stuck != 0)) {
                nextVal |= BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
            }
        }
        g_hw.bar5[dw] = nextVal;
        return;
    }

    if (off == (BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff)) {
        const uint32_t drainMask = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                                   BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
        uint32_t nextVal = (uint32_t)val & ~BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ;
        if (g_test.track_hubp1_cntl_section != 0) {
            if (g_test.in_wddm_section != 0u) {
                g_test.hubp1_cntl_writes_inside_section++;
            } else {
                g_test.hubp1_cntl_writes_outside_section++;
            }
        }
        if (((uint32_t)val & drainMask) == drainMask) {
            if (g_hw.fail_hubp1_drain == 0) {
                if (g_hw.hubp1_drain_delay_reads == 0u) {
                    nextVal |= BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ;
                    g_hw.hubp1_drain_reads_left = 0u;
                } else {
                    g_hw.hubp1_drain_reads_left = g_hw.hubp1_drain_delay_reads;
                }
            }
        } else {
            g_hw.hubp1_drain_reads_left = 0u;
        }
        g_hw.bar5[dw] = nextVal;
        if (g_test.on_hubp1_cntl_write != NULL) {
            g_test.on_hubp1_cntl_write(g_test.on_hubp1_cntl_write_ctx);
        }
        return;
    }

    if (off == (BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL + hOff)) {
        uint32_t prev = g_hw.bar5[dw];
        g_hw.bar5[dw] = (uint32_t)val & ~BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING;
        if ((prev & BC250_PHX_DCN314_FLIP_CONTROL_UPDATE_LOCK) != 0u &&
            (val & BC250_PHX_DCN314_FLIP_CONTROL_UPDATE_LOCK) == 0u) {
            g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE + hOff] =
                g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR + hOff];
            g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI + hOff] =
                g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI + hOff];
        }
        return;
    }

    g_hw.bar5[dw] = val;

    if (off == (BC250_PHX_DCN314_DOMAIN0_PG_CONFIG + BC250_PHX_DCN314_DOMAIN_PG_STRIDE)) {
        uint32_t stDw = KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DOMAIN0_PG_STATUS +
                        BC250_PHX_DCN314_DOMAIN_PG_STRIDE;
        if ((val & BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) != 0u) {
            uint32_t hBase = KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBP0_DCSURF_SURFACE_CONFIG +
                             BC250_PHX_DCN314_HUBP_STRIDE;
            uint32_t r;
            g_hw.bar5[stDw] = (2u << BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT);
            /* Power-gating DOMAIN1 clears volatile HUBP1 scanout/control registers. */
            for (r = 0u; r < BC250_PHX_DCN314_HUBP_STRIDE; r++) {
                g_hw.bar5[hBase + r] = 0u;
            }
            g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL +
                      BC250_PHX_DCN314_HUBP_STRIDE] = 0u;
            g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE +
                      BC250_PHX_DCN314_HUBP_STRIDE] = 0u;
            g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI +
                      BC250_PHX_DCN314_HUBP_STRIDE] = 0u;
        } else {
            g_hw.bar5[stDw] = 0u;
        }
    }

    if (off == BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL) {
        uint32_t reqDet = (uint32_t)val & BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_MASK;
        g_hw.bar5[dw] = reqDet | (reqDet << BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT);
    }

    for (k = 0u; k < BC250_PHX_DCN314_DIG_COUNT; k++) {
        uint32_t fifoReg = BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + k * BC250_PHX_DCN314_DIG_STRIDE;
        uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + k * BC250_PHX_DCN314_DIG_STRIDE;
        if (off == fifoReg) {
            if ((val & BC250_PHX_DCN314_DIG_FIFO_RESET_MASK) != 0u) {
                g_hw.bar5[dw] |= BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            } else {
                g_hw.bar5[dw] &= ~BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            }
        }
        if (off == vidReg && (val & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) != 0u) {
            g_hw.bar5[dw] |= BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
        }
    }

    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        uint32_t base = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE;
        if (off == (base + 2u)) {
            if ((val & DP_AUX0_AUX_ARB_CONTROL__AUX_SW_USE_AUX_REG_REQ_MASK) != 0u) {
                g_hw.bar5[dw] = ((uint32_t)val & ~DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK) |
                                Bc250DispField(DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK, 1ul);
            } else if ((val & DP_AUX0_AUX_ARB_CONTROL__AUX_SW_DONE_USING_AUX_REG_MASK) != 0u) {
                g_hw.bar5[dw] = 0u;
            }
        } else if (off == (base + 3u) &&
                   (val & DP_AUX0_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK_MASK) != 0u) {
            g_hw.bar5[KMD_SEG2_BASE_DW + base + 4u] &= ~DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK;
        } else if (off == (base + 6u)) {
            TEST_AUX_MODEL *a = &g_hw.aux[k];
            if ((val & DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_RW_MASK) != 0u) {
                a->sw_index = (uint32_t)Bc250DispGet(val, DP_AUX0_AUX_SW_DATA__AUX_SW_INDEX_MASK);
            } else {
                if ((val & DP_AUX0_AUX_SW_DATA__AUX_SW_AUTOINCREMENT_DISABLE_MASK) != 0u) {
                    a->tx_len = 0u;
                    a->sw_index = 0u;
                }
                if (a->tx_len < sizeof(a->tx_buf)) {
                    a->tx_buf[a->tx_len++] = (uint8_t)Bc250DispGet(val, DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK);
                }
            }
        } else if (off == (base + 1u) && (val & DP_AUX0_AUX_SW_CONTROL__AUX_SW_GO_MASK) != 0u) {
            hw_aux_execute(&g_hw, k);
        }
    }
}

static void hw_bar5_write_seg3(uint32_t off, ULONG val)
{
    const uint32_t dw = KMD_SEG3_BASE_DW + off;
    g_hw.total_hw_writes++;
    g_hw.non_hpd_ack_hw_writes++;
    if (off < BC250_PHX_DCN314_MPCC_STRIDE ||
        (off >= BC250_PHX_DCN314_MPC_OUT0_MUX &&
         off < (BC250_PHX_DCN314_MPC_OUT0_MUX + BC250_PHX_DCN314_MPC_OUT_STRIDE))) {
        g_hw.pipe0_writes++;
    }
    g_hw.bar5[dw] = val;
}

static ULONG READ_REGISTER_ULONG(volatile ULONG *Register)
{
    uintptr_t p = (uintptr_t)Register;
    uintptr_t barStart = (uintptr_t)g_hw.bar5;
    uintptr_t barEnd = barStart + sizeof(g_hw.bar5);
    uintptr_t ringStart = (uintptr_t)g_hw.dmub_ring;
    uintptr_t ringEnd = ringStart + sizeof(g_hw.dmub_ring);

    if (p >= ringStart && (p + sizeof(ULONG)) <= ringEnd) {
        ULONG word = 0u;
        memcpy(&word, (const void *)p, sizeof(word));
        return word;
    }
    if (p >= barStart && (p + sizeof(ULONG)) <= barEnd && ((p - barStart) & 3u) == 0u) {
        uint32_t dw = (uint32_t)((p - barStart) / sizeof(ULONG));
        if (dw >= KMD_SEG2_BASE_DW && dw < (KMD_SEG2_BASE_DW + 0x3000u)) {
            return hw_bar5_read_seg2(dw - KMD_SEG2_BASE_DW);
        }
        return g_hw.bar5[dw];
    }
    g_hw.mmio_oob_errors++;
    return 0xFFFFFFFFu;
}

static void WRITE_REGISTER_ULONG(volatile ULONG *Register, ULONG Value)
{
    uintptr_t p = (uintptr_t)Register;
    uintptr_t barStart = (uintptr_t)g_hw.bar5;
    uintptr_t barEnd = barStart + sizeof(g_hw.bar5);
    uintptr_t ringStart = (uintptr_t)g_hw.dmub_ring;
    uintptr_t ringEnd = ringStart + sizeof(g_hw.dmub_ring);

    if (p >= ringStart && (p + sizeof(ULONG)) <= ringEnd) {
        memcpy((void *)p, &Value, sizeof(Value));
        return;
    }
    if (p >= barStart && (p + sizeof(ULONG)) <= barEnd && ((p - barStart) & 3u) == 0u) {
        uint32_t dw = (uint32_t)((p - barStart) / sizeof(ULONG));
        if (dw >= KMD_SEG1_BASE_DW && dw < (KMD_SEG1_BASE_DW + 0x200u)) {
            hw_bar5_write_seg1(dw - KMD_SEG1_BASE_DW, Value);
            return;
        }
        if (dw >= KMD_SEG2_BASE_DW && dw < (KMD_SEG2_BASE_DW + 0x3000u)) {
            hw_bar5_write_seg2(dw - KMD_SEG2_BASE_DW, Value);
            return;
        }
        if (dw >= KMD_SEG3_BASE_DW && dw < (KMD_SEG3_BASE_DW + 0x600u)) {
            hw_bar5_write_seg3(dw - KMD_SEG3_BASE_DW, Value);
            return;
        }
        g_hw.bar5[dw] = Value;
        return;
    }
    g_hw.mmio_oob_errors++;
}

/* ============================================================================
 * Sibling KMD Stubs (SMU, VSync, WDDM Section/OTG/Recommit, ConnectionChange)
 * ========================================================================== */

static int hw_mp1_read(void *ctx, uint32_t off, uint32_t *out)
{
    TEST_HW *hw = (TEST_HW *)ctx;
    if (off >= 0x400u) return -1;
    *out = hw->mp1[off];
    return 0;
}

static int hw_mp1_write(void *ctx, uint32_t off, uint32_t val)
{
    TEST_HW *hw = (TEST_HW *)ctx;
    if (off >= 0x400u) return -1;
    hw->total_hw_writes++;
    hw->non_hpd_ack_hw_writes++;
    hw->mp1[off] = val;
    if (off == BC250_PHX_MP1_SMN_C2PMSG_67) {
        uint32_t param = hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_83];
        if (val == BC250_PHX_VBIOSSMC_MSG_SetHardMinDcfclkByFreq ||
            val == BC250_PHX_VBIOSSMC_MSG_SetDispclkFreq ||
            val == BC250_PHX_VBIOSSMC_MSG_SetDppclkFreq) {
            hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_83] = param;
            hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_91] = BC250_PHX_VBIOSSMC_RESULT_OK;
        } else {
            hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_91] = BC250_PHX_VBIOSSMC_RESULT_UNKNOWN_CMD;
        }
    }
    return 0;
}

static void hw_smu_stall(void *ctx, uint32_t usec)
{
    UNREFERENCED_PARAMETER(ctx);
    KeStallExecutionProcessor((ULONG)usec);
}

NTSTATUS PhoenixDcn314SmuSetHardMinDcfclkKhz(const BC250_DEVICE *Device, ULONG RequestedKhz, ULONG *ActualKhz);
NTSTATUS PhoenixDcn314SmuSetDispclkKhz(const BC250_DEVICE *Device, ULONG RequestedKhz, ULONG *ActualKhz);
NTSTATUS PhoenixDcn314SmuSetDppclkKhz(const BC250_DEVICE *Device, ULONG RequestedKhz, ULONG *ActualKhz);
NTSTATUS PhoenixDcn314VsyncEnable(BC250_DEVICE *Device, BOOLEAN On);
NTSTATUS PhoenixDcn314VsyncReconcile(BC250_DEVICE *Device);
NTSTATUS PhoenixDcn314SetSourceVisibility(BC250_DEVICE *Device, BOOLEAN Visible);
NTSTATUS PhoenixDcn314SetVisibility(BC250_DEVICE *Device, BOOLEAN Visible);
BOOLEAN PhoenixDcn314IsActive(const BC250_DEVICE *Device);
ULONG PhoenixDcn314RefreshModeCount(const BC250_DEVICE *Device);
void PhoenixDcn314QueueHpdWork(BC250_DEVICE *Device, ULONG LongMask, ULONG RxMask);
NTSTATUS PhoenixDcn314CommitRefreshMode(BC250_DEVICE *Device, const D3DKMDT_VIDEO_SIGNAL_INFO *TargetSignal,
                                        BOOLEAN *TimingWritten);
NTSTATUS PhoenixDcn314WriterBridge(BC250_DEVICE *Device, volatile LONG *Generation, ULONG ExpectedGeneration, BOOLEAN *Wrote, void *Bridge);
NTSTATUS DcnFlipSourceAddress(BC250_DEVICE *Device, ULONGLONG CardAddress, ULONG Pitch, ULONGLONG AllocationBytes, BOOLEAN Immediate, ULONGLONG *PhysicalOut, BOOLEAN *Wrote);
void WddmSourceSetMode(BC250_DEVICE *Device, ULONG SourceId, ULONG Width, ULONG Height);
NTSTATUS WddmRunSection(BC250_DEVICE *Device, PKSYNCHRONIZE_ROUTINE Routine, PVOID Context);
NTSTATUS WddmOtgBindStoppedChecked(BC250_DEVICE *Device, ULONG OtgIndex, D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId, ULONG SourceId, BOOLEAN *CallbackRan);
NTSTATUS WddmOtgSetRunningChecked(BC250_DEVICE *Device, ULONG OtgIndex, BOOLEAN Running, BOOLEAN *CallbackRan);
NTSTATUS WddmDetachOtgChecked(BC250_DEVICE *Device, ULONG OtgIndex, BOOLEAN *CallbackRan, BOOLEAN *SourceRetired);
NTSTATUS WddmOtgPauseForRecommitChecked(BC250_DEVICE *Device, ULONG OtgIndex, BOOLEAN *CallbackRan);
NTSTATUS WddmOtgResumeAfterRecommitChecked(BC250_DEVICE *Device, ULONG OtgIndex, BOOLEAN *CallbackRan);
BOOLEAN ConnectionChangeModelActive(const BC250_DEVICE *Device);
NTSTATUS ConnectionChangeReportMonitor(BC250_DEVICE *Device, ULONG TargetId, BOOLEAN Connected, ULONG LinkTargetType);

NTSTATUS PhoenixDcn314SmuSetHardMinDcfclkKhz(const BC250_DEVICE *Device, ULONG RequestedKhz, ULONG *ActualKhz)
{
    BC250_PHX_SMU_IO io = { &g_hw, hw_mp1_read, hw_mp1_write, hw_smu_stall, 10u, 100u };
    BC250_PHX_SMU_REPLY rep;
    uint32_t act = 0u;
    UNREFERENCED_PARAMETER(Device);
    g_hw.smu_calls++;
    if (Bc250PhxDcn314SmuSetHardMinDcfclkKhz(&io, (uint32_t)RequestedKhz, &act, &rep) != BC250_PHX_SMU_TX_OK) {
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    if (ActualKhz != NULL) *ActualKhz = (ULONG)act;
    return STATUS_SUCCESS;
}

NTSTATUS PhoenixDcn314SmuSetDispclkKhz(const BC250_DEVICE *Device, ULONG RequestedKhz, ULONG *ActualKhz)
{
    BC250_PHX_SMU_IO io = { &g_hw, hw_mp1_read, hw_mp1_write, hw_smu_stall, 10u, 100u };
    BC250_PHX_SMU_REPLY rep;
    uint32_t act = 0u;
    UNREFERENCED_PARAMETER(Device);
    g_hw.smu_calls++;
    if (Bc250PhxDcn314SmuSetDispclkKhz(&io, (uint32_t)RequestedKhz, &act, &rep) != BC250_PHX_SMU_TX_OK) {
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    if (ActualKhz != NULL) *ActualKhz = (ULONG)act;
    return STATUS_SUCCESS;
}

NTSTATUS PhoenixDcn314SmuSetDppclkKhz(const BC250_DEVICE *Device, ULONG RequestedKhz, ULONG *ActualKhz)
{
    BC250_PHX_SMU_IO io = { &g_hw, hw_mp1_read, hw_mp1_write, hw_smu_stall, 10u, 100u };
    BC250_PHX_SMU_REPLY rep;
    uint32_t act = 0u;
    UNREFERENCED_PARAMETER(Device);
    g_hw.smu_calls++;
    if (Bc250PhxDcn314SmuSetDppclkKhz(&io, (uint32_t)RequestedKhz, &act, &rep) != BC250_PHX_SMU_TX_OK) {
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    if (ActualKhz != NULL) *ActualKhz = (ULONG)act;
    return STATUS_SUCCESS;
}

static PHOENIX_KMD_STATE *PhxDcnKmdState(const BC250_DEVICE *Device)
{
    return (Device != NULL) ? (PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
}

static PHOENIX_DCN314_STATE *PhxDcnState(const BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd = PhxDcnKmdState(Device);
    return (kmd != NULL) ? &kmd->Dcn314 : NULL;
}

static NTSTATUS PhxDcnReadSeg2(const PHOENIX_KMD_STATE *Kmd,
                               const PHOENIX_DCN314_STATE *Dcn,
                               ULONG Offset,
                               ULONG *OutVal)
{
    const ULONG otg0Gss = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS;
    const ULONG otg1Gss = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS + BC250_PHX_DCN314_OTG_STRIDE;
    uint32_t cnt = 0u;
    UNREFERENCED_PARAMETER(Kmd);
    UNREFERENCED_PARAMETER(Dcn);
    if (OutVal == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Offset == otg0Gss) {
        cnt = ++g_hw.otg0_gss_reads;
    } else if (Offset == otg1Gss) {
        cnt = ++g_hw.otg1_gss_reads;
    }
    if (g_hw.vsync_fail_read_reg != 0u && Offset == g_hw.vsync_fail_read_reg &&
        cnt == g_hw.vsync_fail_read_nth) {
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    *OutVal = hw_bar5_read_seg2((uint32_t)Offset);
    if (g_hw.vsync_corrupt_read_reg != 0u && Offset == g_hw.vsync_corrupt_read_reg &&
        cnt == g_hw.vsync_corrupt_read_nth) {
        *OutVal = 0xFFFFFFFFu;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhxDcnWriteSeg2(const PHOENIX_KMD_STATE *Kmd,
                                const PHOENIX_DCN314_STATE *Dcn,
                                ULONG Offset,
                                ULONG Value)
{
    const ULONG otg0Gss = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS;
    const ULONG otg1Gss = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS + BC250_PHX_DCN314_OTG_STRIDE;
    uint32_t cnt = 0u;
    UNREFERENCED_PARAMETER(Kmd);
    UNREFERENCED_PARAMETER(Dcn);
    if (Offset == otg0Gss) {
        cnt = ++g_hw.otg0_gss_writes;
    } else if (Offset == otg1Gss) {
        cnt = ++g_hw.otg1_gss_writes;
    }
    if (g_hw.vsync_fail_write_reg != 0u && Offset == g_hw.vsync_fail_write_reg &&
        cnt == g_hw.vsync_fail_write_nth) {
        if (g_hw.vsync_fail_write_mutate) {
            hw_bar5_write_seg2((uint32_t)Offset, Value);
        }
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    hw_bar5_write_seg2((uint32_t)Offset, Value);
    return STATUS_SUCCESS;
}

#define PhoenixDcn314VsyncEnable    phx_real_vsync_enable
#define PhoenixDcn314VsyncReconcile phx_real_vsync_reconcile
#include "phoenix_dcn314_vsync_actual.inc"
#undef PhoenixDcn314VsyncEnable
#undef PhoenixDcn314VsyncReconcile

NTSTATUS PhoenixDcn314VsyncEnable(BC250_DEVICE *Device, BOOLEAN On)
{
    g_test.vsync_enable_calls++;
    g_test.last_vsync_on = On;
    if (!NT_SUCCESS(g_test.fail_vsync_enable)) {
        return g_test.fail_vsync_enable;
    }
    return phx_real_vsync_enable(Device, On);
}

NTSTATUS PhoenixDcn314VsyncReconcile(BC250_DEVICE *Device)
{
    g_test.vsync_reconcile_calls++;
    g_test.vsync_enable_calls++;
    if (!NT_SUCCESS(g_test.fail_vsync_enable)) {
        return g_test.fail_vsync_enable;
    }
#ifdef PHX_TEST_HAS_VSYNC_RECONCILE
    return phx_real_vsync_reconcile(Device);
#else
    return phx_real_vsync_enable(Device,
                                 (Device != NULL && InterlockedCompareExchange(&Device->OtgActiveMask, 0, 0) != 0)
                                     ? TRUE
                                     : FALSE);
#endif
}

NTSTATUS PhoenixDcn314SetSourceVisibility(BC250_DEVICE *Device, BOOLEAN Visible)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Visible);
    g_test.pipe0_vis_calls++;
    g_hw.pipe0_writes++;
    return STATUS_SUCCESS;
}

NTSTATUS PhoenixDcn314SetVisibility(BC250_DEVICE *Device, BOOLEAN Visible)
{
    g_test.pipe0_set_vis_calls++;
    g_test.last_pipe0_vis = Visible;
    g_test.pipe0_set_vis_saw_otg1_running =
        (Device != NULL && Bc250OtgIsRunning(&Device->Otg[1])) ? TRUE : FALSE;
    g_test.pipe0_set_vis_saw_ext_active =
        (g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_ACTIVE) ? TRUE : FALSE;
    g_hw.pipe0_writes++;
    return STATUS_SUCCESS;
}

BOOLEAN PhoenixDcn314IsActive(const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (const PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    return (kmd != NULL && kmd->Dcn314.Initialized && kmd->Dcn314.Admitted && !kmd->Dcn314.HwAccessLost)
               ? TRUE
               : FALSE;
}

BOOLEAN PhoenixDcn314PanelTimingUnknown(const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *kmd = (const PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    return kmd->Dcn314.ActiveRefreshIndex == PHOENIX_DCN314_MAX_REFRESH_MODES;
}

ULONG PhoenixDcn314RefreshModeCount(const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (const PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    return (kmd != NULL) ? kmd->Dcn314.RefreshModeCount : 0u;
}

NTSTATUS PhoenixDcn314CommitRefreshMode(BC250_DEVICE *Device, const D3DKMDT_VIDEO_SIGNAL_INFO *TargetSignal,
                                        BOOLEAN *TimingWritten)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(TargetSignal);
    g_test.pipe0_refresh_calls++;
    *TimingWritten = !g_test.reject_before_refresh_write;
    if (*TimingWritten) {
        g_hw.pipe0_writes++;
        g_kmd.Dcn314.ActiveRefreshIndex =
            (g_test.inject_refresh_override && !NT_SUCCESS(g_test.inject_refresh_status))
                ? PHOENIX_DCN314_MAX_REFRESH_MODES : 0u;
    }
    if (g_test.inject_refresh_override) {
        return g_test.inject_refresh_status;
    }
    return STATUS_SUCCESS;
}

NTSTATUS PhoenixDcn314WriterBridge(BC250_DEVICE *Device,
                                   volatile LONG *Generation,
                                   ULONG ExpectedGeneration,
                                   BOOLEAN *Wrote,
                                   void *Bridge)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Generation);
    UNREFERENCED_PARAMETER(ExpectedGeneration);
    UNREFERENCED_PARAMETER(Bridge);
    if (Wrote != NULL) {
        *Wrote = TRUE;
    }
    g_test.pipe0_writer_bridge_calls++;
    g_hw.pipe0_writes++;
    return STATUS_SUCCESS;
}

NTSTATUS DcnFlipSourceAddress(BC250_DEVICE *Device,
                              ULONGLONG CardAddress,
                              ULONG Pitch,
                              ULONGLONG AllocationBytes,
                              BOOLEAN Immediate,
                              ULONGLONG *PhysicalOut,
                              BOOLEAN *Wrote)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Pitch);
    UNREFERENCED_PARAMETER(AllocationBytes);
    UNREFERENCED_PARAMETER(Immediate);
    if (PhysicalOut != NULL) {
        *PhysicalOut = CardAddress;
    }
    if (Wrote != NULL) {
        *Wrote = TRUE;
    }
    g_test.pipe0_flip_calls++;
    g_hw.pipe0_writes++;
    return STATUS_SUCCESS;
}

void WddmSourceSetMode(BC250_DEVICE *Device, ULONG SourceId, ULONG Width, ULONG Height)
{
    UNREFERENCED_PARAMETER(Device);
    if (SourceId < BC250_SCANOUT_SOURCES) {
        g_test.source_mode_w[SourceId] = Width;
        g_test.source_mode_h[SourceId] = Height;
    }
}

static NTSTATUS test_sync_exec(HANDLE Handle,
                               PKSYNCHRONIZE_ROUTINE Routine,
                               PVOID Context,
                               ULONG MessageNumber,
                               BOOLEAN *ReturnValue)
{
    const KIRQL savedIrql = g_test.irql;
    BOOLEAN ret;
    UNREFERENCED_PARAMETER(Handle);
    if (MessageNumber != 0u || g_test.in_wddm_section != 0u || g_test.irql > DISPATCH_LEVEL) {
        g_test.nt_assert_failures++;
        if (ReturnValue != NULL) *ReturnValue = FALSE;
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (g_test.on_before_vsync_sync != NULL && Routine == PhxDcnVsyncEnableSynchronized) {
        TEST_HOOK_FN pre = g_test.on_before_vsync_sync;
        void *preCtx = g_test.on_before_vsync_sync_ctx;
        g_test.on_before_vsync_sync = NULL;
        g_test.on_before_vsync_sync_ctx = NULL;
        pre(preCtx);
    }
    g_test.in_wddm_section = 1u;
    g_test.irql = TEST_DIRQL;
    ret = Routine(Context);
    g_test.in_wddm_section = 0u;
    g_test.irql = savedIrql;
    if (ReturnValue != NULL) {
        *ReturnValue = ret;
    }
    if (g_test.on_after_section != NULL) {
        TEST_HOOK_FN fn = g_test.on_after_section;
        void *ctx = g_test.on_after_section_ctx;
        g_test.on_after_section = NULL;
        g_test.on_after_section_ctx = NULL;
        fn(ctx);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS test_indicate_child_status(HANDLE Handle, DXGK_CHILD_STATUS *ChildStatus)
{
    UNREFERENCED_PARAMETER(Handle);
    if (ChildStatus != NULL && g_test.notify_count < 16u) {
        g_test.notify_events[g_test.notify_count].TargetId = ChildStatus->ChildUid;
        g_test.notify_events[g_test.notify_count].Connected = ChildStatus->HotPlug.Connected;
        g_test.notify_events[g_test.notify_count].LinkTargetType = 0u;
        g_test.notify_count++;
    }
    return STATUS_SUCCESS;
}

/* The DPC request of the VSync ISR. Only the count matters: whether the ISR asked for a report at all. */
static void test_queue_dpc(HANDLE Handle)
{
    UNREFERENCED_PARAMETER(Handle);
    g_test.queue_dpc_calls++;
}

NTSTATUS WddmRunSection(BC250_DEVICE *Device, PKSYNCHRONIZE_ROUTINE Routine, PVOID Context)
{
    BOOLEAN returned = FALSE;
    NTSTATUS status;
    g_test.wddm_run_section_calls++;
    if (Device == NULL || Routine == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Device->Dxgk.DxgkCbSynchronizeExecution == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    status = Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle, Routine, Context, 0u, &returned);
    return (NT_SUCCESS(status) && !returned) ? STATUS_UNSUCCESSFUL : status;
}

typedef struct _TEST_OTG_REQ {
    BC250_DEVICE *Device;
    ULONG OtgIndex;
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId;
    ULONG SourceId;
    BOOLEAN Running;
    BOOLEAN PauseForRecommit;
    BOOLEAN ResumeRecommit;
    NTSTATUS Status;
} TEST_OTG_REQ;

static BOOLEAN test_otg_bind_locked(PVOID Ctx)
{
    TEST_OTG_REQ *r = (TEST_OTG_REQ *)Ctx;
    Bc250OtgBindWithState(r->Device->Otg, &r->Device->OtgActiveMask,
                          r->OtgIndex, r->TargetId, r->SourceId, r->Running);
    return TRUE;
}

NTSTATUS WddmOtgBindStoppedChecked(BC250_DEVICE *Device, ULONG OtgIndex,
                                   D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId, ULONG SourceId,
                                   BOOLEAN *CallbackRan)
{
    TEST_OTG_REQ req;
    NTSTATUS status;
    if (CallbackRan != NULL) {
        *CallbackRan = FALSE;
    }
    g_test.otg_bind_stopped_calls++;
    if (!NT_SUCCESS(g_test.fail_otg_bind_stopped) && !g_test.fail_otg_bind_after_callback) {
        return g_test.fail_otg_bind_stopped;
    }
    memset(&req, 0, sizeof(req));
    req.Device = Device;
    req.OtgIndex = OtgIndex;
    req.TargetId = TargetId;
    req.SourceId = SourceId;
    req.Running = FALSE;
    status = WddmRunSection(Device, test_otg_bind_locked, &req);
    if (CallbackRan != NULL) {
        *CallbackRan = (BOOLEAN)(NT_SUCCESS(status) ? TRUE : FALSE);
    }
    return NT_SUCCESS(status) ? g_test.fail_otg_bind_stopped : status;
}

static BOOLEAN test_otg_set_running_locked(PVOID Ctx)
{
    TEST_OTG_REQ *r = (TEST_OTG_REQ *)Ctx;
    BC250_DEVICE *dev = r->Device;
    TEST_WDDM_STATE *wddm = (TEST_WDDM_STATE *)dev->Wddm;
    BC250_OTG_VSYNC *otg = &dev->Otg[r->OtgIndex];
    r->Status = STATUS_SUCCESS;

    if (!r->Running) {
        Bc250OtgSetRunning(dev->Otg, r->OtgIndex, FALSE);
        if (r->PauseForRecommit && wddm != NULL && Bc250OtgIsBound(otg) && otg->SourceId < wddm->SourceCount) {
            wddm->Source[otg->SourceId].PrimaryNeedsRestore = TRUE;
        }
        return TRUE;
    }

    if (wddm != NULL && Bc250OtgIsBound(otg) && otg->SourceId < wddm->SourceCount) {
        TEST_WDDM_SOURCE *src = &wddm->Source[otg->SourceId];
        if (src->PrimaryNeedsRestore && src->PrimaryAddress.QuadPart != 0) {
            BC250_FLIP_REQ flipReq;
            BOOLEAN wrote = FALSE;
            memset(&flipReq, 0, sizeof(flipReq));
            flipReq.CardAddress = (ULONGLONG)src->PrimaryAddress.QuadPart;
            flipReq.AllocationBytes = src->PrimaryBytes;
            flipReq.Pitch = src->PrimaryPitch;
            flipReq.PlaneFormat = src->PrimaryPlaneFormat;
            flipReq.Immediate = FALSE;
            if (r->OtgIndex == 1u) {
                r->Status = PhoenixDcn314FlipPipe1Ex(dev, &flipReq, NULL, &wrote);
                if (!NT_SUCCESS(r->Status)) {
                    return TRUE;
                }
            } else if (r->OtgIndex == 0u) {
                r->Status = DcnFlipSourceAddress(dev, flipReq.CardAddress, flipReq.Pitch,
                                                 flipReq.AllocationBytes, flipReq.Immediate,
                                                 NULL, &wrote);
                if (!NT_SUCCESS(r->Status)) {
                    return TRUE;
                }
            }
            src->PrimaryNeedsRestore = FALSE;
        }
    }
    Bc250OtgSetRunning(dev->Otg, r->OtgIndex, TRUE);
    return TRUE;
}

NTSTATUS WddmOtgSetRunningChecked(BC250_DEVICE *Device, ULONG OtgIndex,
                                  BOOLEAN Running, BOOLEAN *CallbackRan)
{
    TEST_OTG_REQ req;
    NTSTATUS st;
    g_test.otg_set_running_calls++;
    memset(&req, 0, sizeof(req));
    req.Device = Device;
    req.OtgIndex = OtgIndex;
    req.Running = Running;
    st = WddmRunSection(Device, test_otg_set_running_locked, &req);
    if (CallbackRan != NULL) *CallbackRan = NT_SUCCESS(st) ? TRUE : FALSE;
    return NT_SUCCESS(st) ? req.Status : st;
}

static BOOLEAN test_otg_detach_locked(PVOID Ctx)
{
    TEST_OTG_REQ *r = (TEST_OTG_REQ *)Ctx;
    BC250_DEVICE *dev = r->Device;
    TEST_WDDM_STATE *wddm = (TEST_WDDM_STATE *)dev->Wddm;
    BC250_OTG_VSYNC *otg = &dev->Otg[r->OtgIndex];
    BOOLEAN wasBound = Bc250OtgIsBound(otg);
    ULONG srcId = otg->SourceId;

    Bc250OtgUnbind(dev->Otg, &dev->OtgActiveMask, r->OtgIndex);
    if (wasBound && wddm != NULL && srcId < wddm->SourceCount &&
        Bc250OtgBoundCloneCount(dev->Otg, srcId) == 0u) {
        wddm->Source[srcId].PrimaryAddress.QuadPart = 0;
        wddm->Source[srcId].PrimaryNeedsRestore = FALSE;
    }
    return TRUE;
}

NTSTATUS WddmDetachOtgChecked(BC250_DEVICE *Device, ULONG OtgIndex,
                              BOOLEAN *CallbackRan, BOOLEAN *SourceRetired)
{
    TEST_OTG_REQ req;
    NTSTATUS st;
    g_test.otg_detach_calls++;
    memset(&req, 0, sizeof(req));
    req.Device = Device;
    req.OtgIndex = OtgIndex;
    st = WddmRunSection(Device, test_otg_detach_locked, &req);
    if (CallbackRan != NULL) *CallbackRan = NT_SUCCESS(st) ? TRUE : FALSE;
    if (SourceRetired != NULL) *SourceRetired = NT_SUCCESS(st) ? TRUE : FALSE;
    return st;
}

NTSTATUS WddmOtgPauseForRecommitChecked(BC250_DEVICE *Device, ULONG OtgIndex, BOOLEAN *CallbackRan)
{
    TEST_OTG_REQ req;
    NTSTATUS st;
    g_test.otg_pause_recommit_calls++;
    memset(&req, 0, sizeof(req));
    req.Device = Device;
    req.OtgIndex = OtgIndex;
    req.Running = FALSE;
    req.PauseForRecommit = TRUE;
    st = WddmRunSection(Device, test_otg_set_running_locked, &req);
    if (CallbackRan != NULL) *CallbackRan = NT_SUCCESS(st) ? TRUE : FALSE;
    return NT_SUCCESS(st) ? req.Status : st;
}

NTSTATUS WddmOtgResumeAfterRecommitChecked(BC250_DEVICE *Device, ULONG OtgIndex, BOOLEAN *CallbackRan)
{
    TEST_OTG_REQ req;
    NTSTATUS st;
    g_test.otg_resume_recommit_calls++;
    if (!NT_SUCCESS(g_test.fail_resume_recommit)) {
        if (CallbackRan != NULL) *CallbackRan = FALSE;
        return g_test.fail_resume_recommit;
    }
    memset(&req, 0, sizeof(req));
    req.Device = Device;
    req.OtgIndex = OtgIndex;
    req.Running = TRUE;
    req.ResumeRecommit = TRUE;
    st = WddmRunSection(Device, test_otg_set_running_locked, &req);
    if (CallbackRan != NULL) *CallbackRan = NT_SUCCESS(st) ? TRUE : FALSE;
    return NT_SUCCESS(st) ? req.Status : st;
}

BOOLEAN ConnectionChangeModelActive(const BC250_DEVICE *Device)
{
    UNREFERENCED_PARAMETER(Device);
    return g_test.conn_model_active;
}

NTSTATUS ConnectionChangeReportMonitor(BC250_DEVICE *Device, ULONG TargetId,
                                       BOOLEAN Connected, ULONG LinkTargetType)
{
    UNREFERENCED_PARAMETER(Device);
    if (g_test.notify_count < 16u) {
        g_test.notify_events[g_test.notify_count].TargetId = TargetId;
        g_test.notify_events[g_test.notify_count].Connected = Connected;
        g_test.notify_events[g_test.notify_count].LinkTargetType = LinkTargetType;
        g_test.notify_count++;
    }
    return STATUS_SUCCESS;
}

/* ============================================================================
 * Spy Wrappers Around Real phoenix_dcn314_dp.c Four-Call Link Boundary
 * ========================================================================== */

static PHX_EXT_LINK_RESULT test_spy_link_probe(const PHX_EXT_LINK_OPS *Ops,
                                               const PHX_EXT_LINK_PORT *Port,
                                               PHX_EXT_LINK_SINK *OutSink,
                                               BC250_EDID_INFO *OutEdidInfo)
{
    PHX_EXT_LINK_RESULT res;
    g_test.link_probe_calls++;
    res = PhxExtLinkProbe(Ops, Port, OutSink, OutEdidInfo);
    if (g_test.post_probe_hook != NULL) {
        TEST_HOOK_FN fn = g_test.post_probe_hook;
        void *ctx = g_test.post_probe_ctx;
        g_test.post_probe_hook = NULL;
        g_test.post_probe_ctx = NULL;
        g_test.post_probe_fired++;
        if (g_test.ext_lock_depth == 0u) {
            g_test.post_probe_unlocked_ok++;
        }
        fn(ctx);
    }
    return res;
}

static PHX_EXT_LINK_RESULT test_spy_link_enable(const PHX_EXT_LINK_OPS *Ops,
                                                const PHX_EXT_LINK_PORT *Port,
                                                const PHX_EXT_LINK_SINK *Sink,
                                                const PHX_EXT_LINK_TIMING *Timing,
                                                PHX_EXT_LINK_OTG_READY_FN OnOtgReady,
                                                PHX_EXT_LINK_OTG_STOP_FN OnOtgStop,
                                                void *OtgCtx,
                                                PHX_EXT_LINK_ACTIVE *OutActive)
{
    g_test.link_enable_calls++;
    return PhxExtLinkEnable(Ops, Port, Sink, Timing, OnOtgReady, OnOtgStop, OtgCtx, OutActive);
}

static PHX_EXT_LINK_RESULT test_spy_link_disable(const PHX_EXT_LINK_OPS *Ops,
                                                 const PHX_EXT_LINK_PORT *Port,
                                                 PHX_EXT_LINK_OTG_STOP_FN OnOtgStop,
                                                 void *OtgStopCtx)
{
    g_test.link_disable_calls++;
    return PhxExtLinkDisable(Ops, Port, OnOtgStop, OtgStopCtx);
}

static PHX_EXT_LINK_RESULT test_spy_link_handle_hpd(const PHX_EXT_LINK_OPS *Ops,
                                                    const PHX_EXT_LINK_PORT *Port,
                                                    const PHX_EXT_LINK_SINK *Sink,
                                                    const PHX_EXT_LINK_ACTIVE *Active,
                                                    PHX_EXT_LINK_HPD_EVENT *OutEvent)
{
    g_test.link_hpd_calls++;
    return PhxExtLinkHandleHpd(Ops, Port, Sink, Active, OutEvent);
}

/* ============================================================================
 * Compile the Actual Unmodified phoenix_dcn314_dual_kmd.c Source Under Test
 * ========================================================================== */

#define PhxExtLinkProbe     test_spy_link_probe
#define PhxExtLinkEnable    test_spy_link_enable
#define PhxExtLinkDisable   test_spy_link_disable
#define PhxExtLinkHandleHpd test_spy_link_handle_hpd

#include "phoenix_dcn314_dual_kmd.c"

#undef PhxExtLinkProbe
#undef PhxExtLinkEnable
#undef PhxExtLinkDisable
#undef PhxExtLinkHandleHpd

/* ============================================================================
 * Host Helpers & Spy Wrapper for Compiling Real display_phoenix_multipath.h
 * ========================================================================== */

/* One inherited single-path topology for the case that drives the inherited commit itself. While
 * g_ivpn.On is FALSE every answer below is the one the multi-path cases have always received. */
static struct {
    BOOLEAN On;
    BOOLEAN SourcePinned;
    BOOLEAN TargetPinned;
    SIZE_T Paths;
    D3DKMDT_VIDPN_PRESENT_PATH Path;
    D3DKMDT_VIDPN_SOURCE_MODE Source;
    D3DKMDT_VIDEO_SIGNAL_INFO Target;
    ULONG Released;
    NTSTATUS TargetStatus; /* what the target query answers: a read of the VidPN that can fail */
} g_ivpn;

static NTSTATUS test_ivpn_get_num_paths(D3DKMDT_HVIDPNTOPOLOGY hTopology, SIZE_T *OutPaths)
{
    UNREFERENCED_PARAMETER(hTopology);
    *OutPaths = g_ivpn.Paths;
    return STATUS_SUCCESS;
}

static NTSTATUS test_ivpn_acquire_first_path(D3DKMDT_HVIDPNTOPOLOGY hTopology,
                                             const D3DKMDT_VIDPN_PRESENT_PATH **OutPath)
{
    UNREFERENCED_PARAMETER(hTopology);
    *OutPath = &g_ivpn.Path;
    return STATUS_SUCCESS;
}

static NTSTATUS test_ivpn_release_path(D3DKMDT_HVIDPNTOPOLOGY hTopology,
                                       const D3DKMDT_VIDPN_PRESENT_PATH *Path)
{
    UNREFERENCED_PARAMETER(hTopology);
    UNREFERENCED_PARAMETER(Path);
    g_ivpn.Released++;
    return STATUS_SUCCESS;
}

static NTSTATUS test_ivpn_get_topology(D3DKMDT_HVIDPN hVidPn,
                                       D3DKMDT_HVIDPNTOPOLOGY *OutTopology,
                                       const DXGK_VIDPNTOPOLOGY_INTERFACE **OutIface)
{
    static const DXGK_VIDPNTOPOLOGY_INTERFACE topology = {
        test_ivpn_get_num_paths, test_ivpn_acquire_first_path, NULL, test_ivpn_release_path, NULL
    };
    UNREFERENCED_PARAMETER(hVidPn);
    *OutTopology = (D3DKMDT_HVIDPNTOPOLOGY)&g_ivpn;
    *OutIface = &topology;
    return STATUS_SUCCESS;
}

static NTSTATUS test_query_vidpn_iface_stub(D3DKMDT_HVIDPN hVidPn,
                                            ULONG Version,
                                            const DXGK_VIDPN_INTERFACE **OutIface)
{
    static const DXGK_VIDPN_INTERFACE vidpn = {
        test_ivpn_get_topology, NULL, NULL, NULL, NULL, NULL, NULL
    };
    UNREFERENCED_PARAMETER(hVidPn);
    UNREFERENCED_PARAMETER(Version);
    if (OutIface != NULL) {
        *OutIface = g_ivpn.On ? &vidpn : NULL;
    }
    return g_ivpn.On ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

static NTSTATUS SourceModeIsPinned(const DXGK_VIDPN_INTERFACE *VidPn,
                                   D3DKMDT_HVIDPN Handle,
                                   D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
                                   BOOLEAN *Pinned,
                                   D3DKMDT_VIDPN_SOURCE_MODE *Mode)
{
    UNREFERENCED_PARAMETER(VidPn);
    UNREFERENCED_PARAMETER(Handle);
    UNREFERENCED_PARAMETER(SourceId);
    if (Pinned != NULL) *Pinned = g_ivpn.On ? g_ivpn.SourcePinned : FALSE;
    if (Mode != NULL) {
        if (g_ivpn.On && g_ivpn.SourcePinned) *Mode = g_ivpn.Source;
        else RtlZeroMemory(Mode, sizeof(*Mode));
    }
    return STATUS_SUCCESS;
}

static NTSTATUS TargetModeIsPinned(const DXGK_VIDPN_INTERFACE *VidPn,
                                   D3DKMDT_HVIDPN Handle,
                                   D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                   BOOLEAN *Pinned,
                                   D3DKMDT_VIDEO_SIGNAL_INFO *Signal)
{
    UNREFERENCED_PARAMETER(VidPn);
    UNREFERENCED_PARAMETER(Handle);
    UNREFERENCED_PARAMETER(TargetId);
    if (g_ivpn.On && !NT_SUCCESS(g_ivpn.TargetStatus)) return g_ivpn.TargetStatus;
    if (Pinned != NULL) *Pinned = g_ivpn.On ? g_ivpn.TargetPinned : FALSE;
    if (Signal != NULL) {
        if (g_ivpn.On && g_ivpn.TargetPinned) *Signal = g_ivpn.Target;
        else RtlZeroMemory(Signal, sizeof(*Signal));
    }
    return STATUS_SUCCESS;
}

static const char *DisplayInheritedModeRefusal(const BC250_DEVICE *Device,
                                               const D3DKMDT_VIDPN_SOURCE_MODE *Source,
                                               const D3DKMDT_VIDPN_PRESENT_PATH *Path,
                                               const D3DKMDT_VIDEO_SIGNAL_INFO *Target)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Source);
    UNREFERENCED_PARAMETER(Path);
    UNREFERENCED_PARAMETER(Target);
    return NULL;
}

static BOOLEAN ScalingPinned(D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling)
{
    return (Scaling != 0u && Scaling != D3DKMDT_VPPS_UNPINNED && Scaling != 255u) ? TRUE : FALSE;
}

static ULONG ScalingFromPath(D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling)
{
    return (Scaling == D3DKMDT_VPPS_IDENTITY) ? BC250_SCALING_IDENTITY : BC250_SCALING_CUSTOM;
}

static NTSTATUS OfferSourceMode(const BC250_DEVICE *Device,
                                const DXGK_VIDPN_INTERFACE *VidPn,
                                D3DKMDT_HVIDPN Handle,
                                D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
                                D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(VidPn);
    UNREFERENCED_PARAMETER(Handle);
    UNREFERENCED_PARAMETER(SourceId);
    UNREFERENCED_PARAMETER(Scaling);
    return STATUS_SUCCESS;
}

static NTSTATUS OfferTargetMode(const BC250_DEVICE *Device,
                                const DXGK_VIDPN_INTERFACE *VidPn,
                                D3DKMDT_HVIDPN Handle,
                                D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(VidPn);
    UNREFERENCED_PARAMETER(Handle);
    UNREFERENCED_PARAMETER(TargetId);
    return STATUS_SUCCESS;
}

static NTSTATUS ModesetCommitResult(BC250_DEVICE *Device,
                                    ULONG Width,
                                    ULONG Height,
                                    ULONG Scaling,
                                    BC250_PATH_RESULT *Result)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Width);
    UNREFERENCED_PARAMETER(Height);
    UNREFERENCED_PARAMETER(Scaling);
    if (Result != NULL) {
        Result->Outcome = BC250_PATH_UNCHANGED;
        Result->Picture = BC250_PATH_PICTURE_DRIVER;
        Result->PrimaryPipes = 1u;
        Result->Status = STATUS_SUCCESS;
    }
    return STATUS_SUCCESS;
}

static void DisplayRecordRotation(BC250_DEVICE *Device, ULONG Angle, const char *Why)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Angle);
    UNREFERENCED_PARAMETER(Why);
}

static NTSTATUS test_spy_teardown_external_path(BC250_DEVICE *Device)
{
    g_test.teardown_spy_calls++;
    if (g_test.inject_teardown_override) {
        return g_test.inject_teardown_status;
    }
    return PhoenixDcn314TeardownExternalPath(Device);
}

/* The inherited commit brings its own refresh step and the multi-path header with it, so this suite drives the
 * refresh step the way the driver reaches it instead of holding a copy of the result helper. */
#define PhoenixDcn314TeardownExternalPath test_spy_teardown_external_path
#include "display_inherited_vidpn.h"
#undef PhoenixDcn314TeardownExternalPath

/* ============================================================================
 * C11 Signature Adapter for 1-arg (r2) vs 2-arg (r3) Drain Entrypoint
 * ========================================================================== */

typedef NTSTATUS (*phx_drain_1arg_fn)(BC250_DEVICE *);
typedef NTSTATUS (*phx_drain_2arg_bool_fn)(BC250_DEVICE *, BOOLEAN);
typedef NTSTATUS (*phx_drain_2arg_pbool_fn)(BC250_DEVICE *, BOOLEAN *);

static NTSTATUS call_drain_1arg(phx_drain_1arg_fn fn, BC250_DEVICE *dev, BOOLEAN *outArmed)
{
    if (outArmed != NULL) *outArmed = FALSE;
    return fn(dev);
}

static NTSTATUS call_drain_2arg_bool(phx_drain_2arg_bool_fn fn, BC250_DEVICE *dev, BOOLEAN *outArmed)
{
    NTSTATUS st = fn(dev, TRUE);
    if (outArmed != NULL) *outArmed = NT_SUCCESS(st) ? TRUE : FALSE;
    return st;
}

static NTSTATUS call_drain_2arg_pbool(phx_drain_2arg_pbool_fn fn, BC250_DEVICE *dev, BOOLEAN *outArmed)
{
    BOOLEAN armed = FALSE;
    NTSTATUS st = fn(dev, &armed);
    if (outArmed != NULL) *outArmed = armed;
    return st;
}

#define CALL_DRAIN_PIPE1_FOR_DESTROY(dev, armedPtr) \
    _Generic((&PhoenixDcn314DrainPipe1ForDestroy), \
        phx_drain_1arg_fn: call_drain_1arg, \
        phx_drain_2arg_bool_fn: call_drain_2arg_bool, \
        phx_drain_2arg_pbool_fn: call_drain_2arg_pbool \
    )((&PhoenixDcn314DrainPipe1ForDestroy), (dev), (armedPtr))

static BOOLEAN test_end_pipe1_drain_locked_cb(PVOID Ctx)
{
    BC250_DEVICE *dev = (BC250_DEVICE *)Ctx;
#ifdef PHX_DUAL_ERR_BUSY
    PhoenixDcn314EndPipe1DrainLocked(dev);
#else
    UNREFERENCED_PARAMETER(dev);
#endif
    return TRUE;
}

/* ============================================================================
 * EDID, VFCT, DML Pipe 0 Seeding, and Fixture Helpers
 * ========================================================================== */

static void edid_fix_checksum(uint8_t block[128])
{
    uint32_t i, sum = 0u;
    for (i = 0u; i < 127u; i++) {
        sum += block[i];
    }
    block[127] = (uint8_t)((0x100u - (sum & 0xFFu)) & 0xFFu);
}

static void edid_write_dtd(uint8_t dst[18],
                           uint32_t pclk10khz,
                           uint32_t hActive, uint32_t hBlank,
                           uint32_t vActive, uint32_t vBlank,
                           uint32_t hSyncOff, uint32_t hSyncW,
                           uint32_t vSyncOff, uint32_t vSyncW,
                           uint8_t flags)
{
    memset(dst, 0, 18u);
    dst[0] = (uint8_t)(pclk10khz & 0xFFu);
    dst[1] = (uint8_t)((pclk10khz >> 8u) & 0xFFu);
    dst[2] = (uint8_t)(hActive & 0xFFu);
    dst[3] = (uint8_t)(hBlank & 0xFFu);
    dst[4] = (uint8_t)(((hActive >> 4u) & 0xF0u) | ((hBlank >> 8u) & 0x0Fu));
    dst[5] = (uint8_t)(vActive & 0xFFu);
    dst[6] = (uint8_t)(vBlank & 0xFFu);
    dst[7] = (uint8_t)(((vActive >> 4u) & 0xF0u) | ((vBlank >> 8u) & 0x0Fu));
    dst[8] = (uint8_t)(hSyncOff & 0xFFu);
    dst[9] = (uint8_t)(hSyncW & 0xFFu);
    dst[10] = (uint8_t)(((vSyncOff & 0x0Fu) << 4u) | (vSyncW & 0x0Fu));
    dst[11] = (uint8_t)((((hSyncOff >> 8u) & 0x03u) << 6u) |
                        (((hSyncW >> 8u) & 0x03u) << 4u) |
                        (((vSyncOff >> 4u) & 0x03u) << 2u) |
                        ((vSyncW >> 4u) & 0x03u));
    dst[17] = flags;
}

static void build_edid_2560x1440(uint8_t out[128])
{
    static const uint8_t kHdr[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u };
    memset(out, 0, 128u);
    memcpy(out, kHdr, 8u);
    out[8] = 0x10u;
    out[9] = 0xACu;
    out[18] = 1u;
    out[19] = 4u;
    out[20] = 0xA5u;
    out[21] = 60u;
    out[22] = 34u;
    out[23] = 0x78u;
    out[24] = 0x06u;
    edid_write_dtd(out + 54u, 24150u, 2560u, 160u, 1440u, 41u, 48u, 32u, 3u, 5u, 0x1Eu);
    edid_fix_checksum(out);
}

static void build_edid_dual_1080p(uint8_t out[128])
{
    static const uint8_t kHdr[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u };
    memset(out, 0, 128u);
    memcpy(out, kHdr, 8u);
    out[8] = 0x22u;
    out[9] = 0xF0u;
    out[18] = 1u;
    out[19] = 4u;
    out[20] = 0xA5u;
    out[21] = 53u;
    out[22] = 30u;
    out[23] = 0x78u;
    out[24] = 0x06u;
    edid_write_dtd(out + 54u, 14850u, 1920u, 280u, 1080u, 45u, 88u, 44u, 4u, 5u, 0x1Eu);
    edid_write_dtd(out + 72u, 29700u, 1920u, 280u, 1080u, 45u, 88u, 44u, 4u, 5u, 0x1Eu);
    edid_fix_checksum(out);
}

static void copy_dml_to_enc_in(const NagiPhxDmlRqDlgTtu *src, BC250_PHX_DCN314_RQ_DLG_TTU_IN *dst)
{
    memset(dst, 0, sizeof(*dst));
    dst->Plane1BaseAddress = src->plane1_base_address;
    dst->DrqExpansionMode = src->drq_expansion_mode;
    dst->PrqExpansionMode = src->prq_expansion_mode;
    dst->MrqExpansionMode = src->mrq_expansion_mode;
    dst->CrqExpansionMode = src->crq_expansion_mode;
    dst->RqLChunkSize = src->rq_l_chunk_size;
    dst->RqLMinChunkSize = src->rq_l_min_chunk_size;
    dst->RqLMetaChunkSize = src->rq_l_meta_chunk_size;
    dst->RqLMinMetaChunkSize = src->rq_l_min_meta_chunk_size;
    dst->RqLDpteGroupSize = src->rq_l_dpte_group_size;
    dst->RqLMpteGroupSize = src->rq_l_mpte_group_size;
    dst->RqLSwathHeight = src->rq_l_swath_height;
    dst->RqLPteRowHeightLinear = src->rq_l_pte_row_height_linear;
    dst->RqCChunkSize = src->rq_c_chunk_size;
    dst->RqCMinChunkSize = src->rq_c_min_chunk_size;
    dst->RqCMetaChunkSize = src->rq_c_meta_chunk_size;
    dst->RqCMinMetaChunkSize = src->rq_c_min_meta_chunk_size;
    dst->RqCDpteGroupSize = src->rq_c_dpte_group_size;
    dst->RqCSwathHeight = src->rq_c_swath_height;
    dst->RqCPteRowHeightLinear = src->rq_c_pte_row_height_linear;
    dst->RefcycHBlankEnd = src->refcyc_h_blank_end;
    dst->DlgVblankEnd = src->dlg_vblank_end;
    dst->MinDstYNextStart = src->min_dst_y_next_start;
    dst->RefcycPerHtotal = src->refcyc_per_htotal;
    dst->RefcycXAfterScaler = src->refcyc_x_after_scaler;
    dst->DstYAfterScaler = src->dst_y_after_scaler;
    dst->RefFreqToPixFreq = src->ref_freq_to_pix_freq;
    dst->DstYPrefetch = src->dst_y_prefetch;
    dst->VratioPrefetch = src->vratio_prefetch;
    dst->VratioPrefetchC = src->vratio_prefetch_c;
    dst->DstYPerVmVblank = src->dst_y_per_vm_vblank;
    dst->DstYPerRowVblank = src->dst_y_per_row_vblank;
    dst->RefcycPerPteGroupVblankL = src->refcyc_per_pte_group_vblank_l;
    dst->RefcycPerPteGroupVblankC = src->refcyc_per_pte_group_vblank_c;
    dst->RefcycPerMetaChunkVblankL = src->refcyc_per_meta_chunk_vblank_l;
    dst->RefcycPerMetaChunkVblankC = src->refcyc_per_meta_chunk_vblank_c;
    dst->DstYPerVmFlip = src->dst_y_per_vm_flip;
    dst->DstYPerRowFlip = src->dst_y_per_row_flip;
    dst->RefcycPerPteGroupFlipL = src->refcyc_per_pte_group_flip_l;
    dst->RefcycPerMetaChunkFlipL = src->refcyc_per_meta_chunk_flip_l;
    dst->DstYPerPteRowNomL = src->dst_y_per_pte_row_nom_l;
    dst->RefcycPerPteGroupNomL = src->refcyc_per_pte_group_nom_l;
    dst->DstYPerPteRowNomC = src->dst_y_per_pte_row_nom_c;
    dst->RefcycPerPteGroupNomC = src->refcyc_per_pte_group_nom_c;
    dst->DstYPerMetaRowNomL = src->dst_y_per_meta_row_nom_l;
    dst->RefcycPerMetaChunkNomL = src->refcyc_per_meta_chunk_nom_l;
    dst->DstYPerMetaRowNomC = src->dst_y_per_meta_row_nom_c;
    dst->RefcycPerMetaChunkNomC = src->refcyc_per_meta_chunk_nom_c;
    dst->RefcycPerLineDeliveryPreL = src->refcyc_per_line_delivery_pre_l;
    dst->RefcycPerLineDeliveryPreC = src->refcyc_per_line_delivery_pre_c;
    dst->RefcycPerLineDeliveryL = src->refcyc_per_line_delivery_l;
    dst->RefcycPerLineDeliveryC = src->refcyc_per_line_delivery_c;
    dst->RefcycPerVmDmdata = src->refcyc_per_vm_dmdata;
    dst->VreadyAtOrAfterVsync = src->vready_at_or_after_vsync;
    dst->QosLevelLowWm = src->qos_level_low_wm;
    dst->QosLevelHighWm = src->qos_level_high_wm;
    dst->MinTtuVblank = src->min_ttu_vblank;
    dst->QosLevelFlip = src->qos_level_flip;
    dst->RefcycPerReqDeliveryL = src->refcyc_per_req_delivery_l;
    dst->RefcycPerReqDeliveryPreL = src->refcyc_per_req_delivery_pre_l;
    dst->QosLevelFixedL = src->qos_level_fixed_l;
    dst->QosRampDisableL = src->qos_ramp_disable_l;
    dst->RefcycPerReqDeliveryC = src->refcyc_per_req_delivery_c;
    dst->RefcycPerReqDeliveryPreC = src->refcyc_per_req_delivery_pre_c;
    dst->QosLevelFixedC = src->qos_level_fixed_c;
    dst->QosRampDisableC = src->qos_ramp_disable_c;
    dst->RefcycPerReqDeliveryCur0 = src->refcyc_per_req_delivery_cur0;
    dst->RefcycPerReqDeliveryPreCur0 = src->refcyc_per_req_delivery_pre_cur0;
    dst->QosLevelFixedCur0 = src->qos_level_fixed_cur0;
    dst->QosRampDisableCur0 = src->qos_ramp_disable_cur0;
    dst->RefcycPerReqDeliveryPreCur1 = src->refcyc_per_req_delivery_pre_cur1;
}

static void fixture_init(void)
{
    NagiPhxDmlPipesIn dmlIn;
    NagiPhxDmlPipesOut dmlOut;
    NagiPhxDmlRqDlgTtu dmlRegs[NAGI_PHX_DML_MAX_PIPES];
    BC250_PHX_DCN314_RQ_DLG_TTU_IN encIn;
    BC250_PHX_DCN314_RQ_DLG_TTU_REGS encRegs;
    size_t wsSize;
    void *ws;
    uint32_t cw4Base29, k;

    memset(&g_hw, 0, sizeof(g_hw));
    memset(&g_test, 0, sizeof(g_test));
    memset(&g_dev, 0, sizeof(g_dev));
    memset(&g_kmd, 0, sizeof(g_kmd));
    memset(&g_wddm, 0, sizeof(g_wddm));
    memset(&g_pdo, 0, sizeof(g_pdo));

    g_test.irql = PASSIVE_LEVEL;
    g_test.conn_model_active = TRUE;
    g_test.fail_vsync_enable = STATUS_SUCCESS;
    g_test.fail_resume_recommit = STATUS_SUCCESS;
    g_test.fail_otg_bind_stopped = STATUS_SUCCESS;

    /* Device and WDDM state. */
    g_dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
    g_dev.PhoenixKmd = &g_kmd;
    g_dev.Wddm = &g_wddm;
    g_dev.PhysicalDeviceObject = &g_pdo;
    g_dev.VramEnabled = TRUE;
    g_dev.VramMcBase = KMD_VRAM_MC_BASE;
    g_dev.VramLength = KMD_VRAM_LENGTH;
    g_dev.VramPhysical.QuadPart = (LONGLONG)KMD_VRAM_PA_BASE;
    g_dev.VidPnFlipEnabled = TRUE;
    g_dev.DcnWriteEnabled = TRUE;
    g_dev.DcnVsyncArmed = 1L;
    g_dev.RetainedPowerPhase = BC250_POWER_ACTIVE;
    g_dev.SourceVisible = TRUE;
    g_dev.FullWddm = TRUE;
    g_dev.ModeActive = TRUE;
    g_dev.Post.Width = 1600u;
    g_dev.Post.Height = 2560u;
    g_dev.Post.Pitch = 1600u * 4u;
    g_dev.Modeset.InheritedSupport = BC250_SCALING_BIT(BC250_SCALING_IDENTITY);
    g_dev.InheritedSignal.ActiveSize.cx = 1600u;
    g_dev.InheritedSignal.ActiveSize.cy = 2560u;
    g_dev.InheritedSignal.TotalSize.cx = 1820u;
    g_dev.InheritedSignal.TotalSize.cy = 6456u;
    g_dev.InheritedSignal.PixelRate = 704990000u;
    g_dev.Dxgk.DeviceHandle = &g_dev;
    g_dev.Dxgk.DxgkCbSynchronizeExecution = test_sync_exec;
    g_dev.Dxgk.DxgkCbIndicateChildStatus = test_indicate_child_status;
    g_dev.Dxgk.DxgkCbQueryVidPnInterface = test_query_vidpn_iface_stub;
    g_dev.Dxgk.DxgkCbQueueDpc = test_queue_dpc;
    Bc250DisplayLifecycleReset(&g_dev.DisplayLifecycle);
    Bc250DisplaySetSourceVisible(&g_dev.DisplayLifecycle, 0ul, 1);
    Bc250DisplaySetSourceVisible(&g_dev.DisplayLifecycle, 1ul, 1);
    g_dev.DisplayLifecycle.VsyncArmedMask = 1ul;
    g_kmd.Dcn314.VsyncArmed = 1L;
    g_kmd.Dcn314.OsVsyncWanted = TRUE;
    g_kmd.Dcn314.DmubReady = TRUE;

    g_wddm.SourceCount = 2u;
    Bc250OtgBind(&g_dev.Otg[0], &g_dev.OtgActiveMask, 0u, BC250_DISPLAY_FIRST_UID, 0u);

    /* KMD BAR5 & VFCT DisplayPorts (0: eDP, 1: HPD2/AUX2/UNIPHY_C, 2: HPD3/AUX3/UNIPHY_D). */
    g_kmd.Bar5Regs = g_hw.bar5;
    g_kmd.Bar5Len = (ULONGLONG)KMD_BAR5_DWORDS * sizeof(ULONG);
    g_kmd.DisplayPortsStatus = BC250_ATOM_OK;
    g_kmd.DisplayPorts.Count = 3u;

    /* Port 0: eDP on HPD0 / AUX0 / UNIPHY_A */
    g_kmd.DisplayPorts.Items[0].Connector = 0x3114u;
    g_kmd.DisplayPorts.Items[0].Encoder = 0x211Eu;
    g_kmd.DisplayPorts.Items[0].Hpd.DataIndex = 0x5db5u;
    g_kmd.DisplayPorts.Items[0].Hpd.Id = 1u;
    g_kmd.DisplayPorts.Items[0].Hpd.Shift = 0u;
    g_kmd.DisplayPorts.Items[0].Hpd.MaskShift = 0u;
    g_kmd.DisplayPorts.Items[0].Aux.DataIndex = 0x5d91u;
    g_kmd.DisplayPorts.Items[0].Aux.Id = 0x90u;
    g_kmd.DisplayPorts.Items[0].Aux.Shift = 8u;
    g_kmd.DisplayPorts.Items[0].Aux.MaskShift = 8u;

    /* Port 1: USB-C external on HPD2 / AUX2 / UNIPHY_C */
    g_kmd.DisplayPorts.Items[1].Connector = 0x3113u;
    g_kmd.DisplayPorts.Items[1].Encoder = 0x2120u;
    g_kmd.DisplayPorts.Items[1].HasCaps = 1u;
    g_kmd.DisplayPorts.Items[1].EncoderCaps = PHX_PORT_USB_C;
    g_kmd.DisplayPorts.Items[1].Hpd.DataIndex = 0x5db5u;
    g_kmd.DisplayPorts.Items[1].Hpd.Id = 3u;
    g_kmd.DisplayPorts.Items[1].Hpd.Shift = 16u;
    g_kmd.DisplayPorts.Items[1].Hpd.MaskShift = 16u;
    g_kmd.DisplayPorts.Items[1].Aux.DataIndex = 0x5d99u;
    g_kmd.DisplayPorts.Items[1].Aux.Id = 0x92u;
    g_kmd.DisplayPorts.Items[1].Aux.Shift = 8u;
    g_kmd.DisplayPorts.Items[1].Aux.MaskShift = 8u;

    /* Port 2: USB-C external on HPD3 / AUX3 / UNIPHY_D */
    g_kmd.DisplayPorts.Items[2].Connector = 0x3213u;
    g_kmd.DisplayPorts.Items[2].Encoder = 0x2220u;
    g_kmd.DisplayPorts.Items[2].HasCaps = 1u;
    g_kmd.DisplayPorts.Items[2].EncoderCaps = PHX_PORT_USB_C;
    g_kmd.DisplayPorts.Items[2].Hpd.DataIndex = 0x5db5u;
    g_kmd.DisplayPorts.Items[2].Hpd.Id = 4u;
    g_kmd.DisplayPorts.Items[2].Hpd.Shift = 24u;
    g_kmd.DisplayPorts.Items[2].Hpd.MaskShift = 20u;
    g_kmd.DisplayPorts.Items[2].Aux.DataIndex = 0x5d9du;
    g_kmd.DisplayPorts.Items[2].Aux.Id = 0x93u;
    g_kmd.DisplayPorts.Items[2].Aux.Shift = 8u;
    g_kmd.DisplayPorts.Items[2].Aux.MaskShift = 8u;

    /* DCN 3.1.4 state (Pipe 0 eDP 1600x2560 @ 60 Hz + 120 Hz VTotal-extended modes;
     * both have vblank >= 259 lines so live Pipe 0 DML RQ/DLG/vstartup stay compatible
     * across refresh switches while PanelVTotal changes). */
    g_kmd.Dcn314.Initialized = TRUE;
    g_kmd.Dcn314.Admitted = TRUE;
    g_kmd.Dcn314.HwAccessLost = FALSE;
    g_kmd.Dcn314.DmuSeg1Dw = KMD_SEG1_BASE_DW;
    g_kmd.Dcn314.DmuSeg2Dw = KMD_SEG2_BASE_DW;
    g_kmd.Dcn314.DmuSeg3Dw = KMD_SEG3_BASE_DW;
    g_kmd.Dcn314.DprefclkKhz = BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ;
    g_kmd.Dcn314.BasePixelHz = 704990000ULL;
    g_kmd.Dcn314.CurrentPitchBytes = 1600u * 4u;
    g_kmd.Dcn314.GopPitchBytes = 1600u * 4u;
    g_kmd.Dcn314.RefreshModeCount = 2u;
    g_kmd.Dcn314.ActiveRefreshIndex = 0u;
    g_kmd.Dcn314.RefreshTimings[0].HActive = 1600u;
    g_kmd.Dcn314.RefreshTimings[0].VActive = 2560u;
    g_kmd.Dcn314.RefreshTimings[0].HTotal = 1820u;
    g_kmd.Dcn314.RefreshTimings[0].VTotal = 6456u;
    g_kmd.Dcn314.RefreshTimings[0].HBlank = 220u;
    g_kmd.Dcn314.RefreshTimings[0].VBlank = 3896u;
    g_kmd.Dcn314.RefreshTimings[0].HSyncOffset = 60u;
    g_kmd.Dcn314.RefreshTimings[0].HSyncWidth = 32u;
    g_kmd.Dcn314.RefreshTimings[0].VSyncOffset = 3786u;
    g_kmd.Dcn314.RefreshTimings[0].VSyncWidth = 8u;
    g_kmd.Dcn314.RefreshTimings[0].PixelClockKhz = 704990u;
    g_kmd.Dcn314.RefreshTimings[0].PixelRateHz = 704990000ULL;

    g_kmd.Dcn314.RefreshTimings[1] = g_kmd.Dcn314.RefreshTimings[0];
    g_kmd.Dcn314.RefreshTimings[1].VTotal = 3228u;
    g_kmd.Dcn314.RefreshTimings[1].VBlank = 668u;
    g_kmd.Dcn314.RefreshTimings[1].VSyncOffset = 558u;

    PhxDualPipeInit(&g_kmd.Dcn314.ExtPipe);
    g_kmd.Dcn314.HpdIdleEvent.Signaled = TRUE;
    g_kmd.Dcn314.HpdWorkState = (LONG)PhxHpdWorkClosed;

    /* Run REAL 1-pipe DML 3.1.4 to seed valid live Pipe 0 BAR5 registers. */
    wsSize = nagi_phx_dml314_workspace_size();
    ws = calloc(1u, wsSize);
    memset(&dmlIn, 0, sizeof(dmlIn));
    dmlIn.pipe_count = 1u;
    dmlIn.det_size_kb = KMD_LIVE_DET0 * NAGI_PHX_DML_DET_SEG_KB;
    dmlIn.modes[0].h_active = 1600u;
    dmlIn.modes[0].v_active = 2560u;
    dmlIn.modes[0].h_total = 1820u;
    dmlIn.modes[0].v_total = 6456u;
    dmlIn.modes[0].h_blank_end = 160u;
    dmlIn.modes[0].h_blank_start = 1760u;
    dmlIn.modes[0].v_blank_end = 110u;
    dmlIn.modes[0].v_blank_start = 2670u;
    dmlIn.modes[0].h_sync_width = 32u;
    dmlIn.modes[0].v_sync_width = 8u;
    dmlIn.modes[0].pixel_clock_khz = 704990u;
    dmlIn.modes[0].pitch_pixels = 1600u;
    dmlIn.modes[0].bpp = 32u;
    dmlIn.modes[0].dram_channels = 4u;
    dmlIn.modes[0].dram_width_bits = 32u;
    dmlIn.modes[0].output_type = NAGI_PHX_DML_OUT_EDP;
    memset(&dmlOut, 0, sizeof(dmlOut));
    memset(dmlRegs, 0, sizeof(dmlRegs));
    (void)nagi_phx_dml314_calc_rq_dlg_ttu_pipes(ws, wsSize, &dmlIn, 24000u, &dmlOut, dmlRegs);
    copy_dml_to_enc_in(&dmlRegs[0], &encIn);
    (void)Bc250PhxDcn314EncodeRqDlgTtu(&encIn, &encRegs);
    free(ws);

    /* Populate Seg 1, Seg 2, Seg 3, MP1, DMUB CW4, and DPCD defaults. */
    g_hw.bar5[KMD_SEG1_BASE_DW + BC250_PHX_DCN314_DPPCLK_DTO_CTRL] = 0x00000003u;
    g_hw.bar5[KMD_SEG1_BASE_DW + BC250_PHX_DCN314_DPPCLK0_DTO_PARAM] = (0xFFu << 16u) | 0xFFu;
    g_hw.bar5[KMD_SEG1_BASE_DW + BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV] = 0x00000006u;

    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL] = 0x00000001u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DOMAIN0_PG_STATUS] = 0u;
    for (k = 1u; k < 4u; k++) {
        g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DOMAIN0_PG_STATUS +
                  k * BC250_PHX_DCN314_DOMAIN_PG_STRIDE] =
            (2u << BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT);
    }
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL] =
        (KMD_LIVE_DET0 & 0x7u) |
        ((KMD_LIVE_DET0 & 0x7u) << BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT);
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] =
        KMD_INITIAL_COMPBUF |
        (KMD_INITIAL_COMPBUF << BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT);

    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBP0_DCSURF_ADDR_CONFIG] = 0x00010042u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL] =
        (encRegs.VreadyAtOrAfterVsync != 0u) ? BC250_PHX_DCN314_DCHUBP_CNTL_VREADY_AFTER_VSYNC : 0u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG] = encRegs.ReqSizeConfig;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_REF_FREQ_TO_PIX_FREQ] = encRegs.RefFreqToPixFreq;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_DCN_GLOBAL_TTU_CNTL] = encRegs.GlobalTtuCntl;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL0] = encRegs.Surf0TtuCntl0;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM] = dmlRegs[0].vstartup_start;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_H_BLANK_START_END] = 1760u | (160u << 16u);
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_V_BLANK_START_END] = 2670u | (110u << 16u);
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_CONTROL] =
        BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK |
        BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS] =
        BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL] = 0u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A] = 0x0240u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A] = 0x0500u;

    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE] = 1u;
        g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DP_AUX0_AUX_DPHY_RX_CONTROL1 + k * BC250_PHX_DCN314_AUX_STRIDE] =
            KMD_AUX_RX_CTRL1_SEED;
        g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_CONTROL + k * BC250_PHX_DCN314_HPD_STRIDE] =
            BC250_PHX_DCN314_HPD_EN_MASK;
        g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_CONTROL + k * BC250_PHX_DCN314_HPD_STRIDE] =
            BC250_PHX_DCN314_HPD_INT_EN_MASK | BC250_PHX_DCN314_HPD_RX_INT_EN_MASK;
    }
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS] =
        BC250_PHX_DCN314_HPD_SENSE_MASK | BC250_PHX_DCN314_HPD_SENSE_DELAYED_MASK;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS + 2u * BC250_PHX_DCN314_HPD_STRIDE] =
        BC250_PHX_DCN314_HPD_SENSE_MASK | BC250_PHX_DCN314_HPD_SENSE_DELAYED_MASK;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5] = KMD_AUX_CTRL5_SEED;

    g_hw.bar5[KMD_SEG3_BASE_DW + BC250_PHX_DCN314_MPCC0_STATUS + BC250_PHX_DCN314_MPCC_STRIDE] =
        BC250_PHX_DCN314_MPCC_STATUS_IDLE_MASK;

    cw4Base29 = BC250_PHX_DCN314_DMCUB_CW4_BASE & BC250_PHX_DCN314_DMCUB_CW4_TOP_ADDRESS_MASK;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_CNTL] = NAGI_PHX_DMCUB_CNTL_ENABLE_MASK;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_SCRATCH0] =
        NAGI_PHX_DMCUB_SCRATCH0_DAL_FW_MASK | NAGI_PHX_DMCUB_SCRATCH0_MAILBOX_MASK;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_REGION3_CW4_BASE_ADDRESS] = cw4Base29;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_REGION3_CW4_TOP_ADDRESS] =
        BC250_PHX_DCN314_DMCUB_CW4_ENABLE_MASK |
        ((cw4Base29 + 0x100000u) & NAGI_PHX_DMUB_CW4_ADDR_MASK);
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_REGION3_CW4_OFFSET] = 0xF0000000u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_REGION3_CW4_OFFSET_HIGH] = 0x00000008u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_BASE_ADDRESS] = BC250_PHX_DCN314_DMCUB_CW4_BASE;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_SIZE] = NAGI_PHX_DMUB_RB_DEFAULT_SIZE;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_WPTR] = 0u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_RPTR] = 0u;

    g_hw.mp1[BC250_PHX_MP1_SMN_C2PMSG_91] = BC250_PHX_VBIOSSMC_RESULT_OK;
    g_hw.dmub_alt_is_usb = 0;
    g_hw.dmub_alt_is_dp4 = 1;

    build_edid_2560x1440(g_hw.edid);
    g_hw.edid_len = 128u;
    g_hw.dpcd[0x000] = 0x14u;
    g_hw.dpcd[0x001] = PHX_DP_RATE_HBR2;
    g_hw.dpcd[0x002] = 0xC4u;
    g_hw.dpcd[0x003] = 0x80u;
    g_hw.dpcd[0x00E] = 0x00u;
    g_hw.dpcd[0x200] = 0x01u;
    g_hw.dpcd[0x600] = 0x01u;
    g_hw.dpcd_esi[0] = 0x01u;
    g_hw.dpcd_esi[1] = 0x00u;

    PhoenixDcn314HpdOpen(&g_dev);
    g_test.pipe0_writes_before = g_hw.pipe0_writes;
}

static void fixture_pump_hpd_work(void)
{
    while (g_test.hpd_work_storage.Queued && g_test.hpd_work_storage.Routine != NULL) {
        PIO_WORKITEM_ROUTINE fn = g_test.hpd_work_storage.Routine;
        PVOID ctx = g_test.hpd_work_storage.Context;
        PDEVICE_OBJECT pdo = g_test.hpd_work_storage.DeviceObject;
        g_test.hpd_work_storage.Queued = FALSE;
        fn(pdo, ctx);
    }
}

static void fixture_check_invariants_ex(const char *tag, uint32_t pipe0Before, int requirePipe0Unchanged)
{
    char msg[128];
    (void)snprintf(msg, sizeof(msg), "%s_INVARIANTS_CLEAN", tag);
    CHECK(g_test.ext_lock_depth == 0u &&
          g_test.hpd_spinlock_depth == 0u &&
          g_test.in_wddm_section == 0u &&
          g_test.irql == PASSIVE_LEVEL &&
          g_test.pool_live_allocs == 0u &&
          g_test.mm_live_maps == 0u &&
          g_test.xstate_depth == 0u &&
          g_test.nt_assert_failures == 0u &&
          g_test.log_in_section_errors == 0u &&
          g_test.delay_in_section_errors == 0u &&
          (!requirePipe0Unchanged || g_hw.pipe0_writes == pipe0Before) &&
          g_hw.hdcp_dpcd_touches == 0u &&
          g_hw.mmio_oob_errors == 0u,
          msg);
}

static void fixture_check_invariants(const char *tag)
{
    fixture_check_invariants_ex(tag, g_test.pipe0_writes_before, 1);
}

static NTSTATUS fixture_inject_dirql_flip(ULONGLONG CardAddr, ULONG Pitch, BOOLEAN *OutWrote)
{
    BC250_FLIP_REQ req;
    const KIRQL savedIrql = g_test.irql;
    const ULONG savedSec = g_test.in_wddm_section;
    const int savedTrack = g_test.track_hubp1_cntl_section;
    NTSTATUS st;

    memset(&req, 0, sizeof(req));
    req.CardAddress = CardAddr;
    req.AllocationBytes = (ULONGLONG)Pitch * 1440ULL;
    req.Pitch = Pitch;
    req.PlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    req.Immediate = FALSE;

    g_test.track_hubp1_cntl_section = 0;
    g_test.in_wddm_section = 1u;
    g_test.irql = TEST_DIRQL;
    st = PhoenixDcn314FlipPipe1Ex(&g_dev, &req, NULL, OutWrote);
    g_test.irql = savedIrql;
    g_test.in_wddm_section = savedSec;
    g_test.track_hubp1_cntl_section = savedTrack;
    return st;
}

static BOOLEAN fixture_bringup_active_pipe1_with_static_desktop(ULONGLONG PrimaryAddr)
{
    D3DKMDT_VIDEO_SIGNAL_INFO sig;
    ULONG w = 0u, h = 0u;
    BOOLEAN wrote = FALSE;
    NTSTATUS st;

    if (!PhxDualKmdProbeExternalPort(&g_dev, &g_kmd, &g_kmd.Dcn314, 2u)) {
        return FALSE;
    }
    if (!PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h)) {
        return FALSE;
    }
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    if (!NT_SUCCESS(st)) {
        return FALSE;
    }
    g_wddm.Source[1].PrimaryAddress.QuadPart = (LONGLONG)PrimaryAddr;
    g_wddm.Source[1].PrimaryPitch = w * 4u;
    g_wddm.Source[1].PrimaryBytes = (ULONGLONG)w * 4ULL * (ULONGLONG)h;
    g_wddm.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    g_wddm.Source[1].PrimaryNeedsRestore = FALSE;

    st = fixture_inject_dirql_flip(PrimaryAddr, w * 4u, &wrote);
    return (NT_SUCCESS(st) && wrote) ? TRUE : FALSE;
}

static ULONG hw_read_hubp1_cntl(void)
{
    return g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + BC250_PHX_DCN314_HUBP_STRIDE];
}

/* ============================================================================
 * Scenario C1: Multi-Interleaving DIRQL Flip Injection vs Drain & SetBlank
 * ========================================================================== */

typedef struct _C1_INTERLEAVE_STATE {
    int seen_drain_write;
    int pt1_fired;
    NTSTATUS pt1_status;
    BOOLEAN pt1_wrote;
    ULONG pt1_cntl_after;

    ULONG pt2_count;
    NTSTATUS pt2_status[3];
    BOOLEAN pt2_wrote[3];
    ULONG pt2_cntl_after[3];

    int pt4_fired;
    NTSTATUS pt4_flip_status;
    BOOLEAN pt4_flip_wrote;
    ULONG pt4_cntl_after;
} C1_INTERLEAVE_STATE;

static void c1_on_hubp1_write(void *ctx)
{
    C1_INTERLEAVE_STATE *s = (C1_INTERLEAVE_STATE *)ctx;
    const ULONG drainBits = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                            BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
    if ((hw_read_hubp1_cntl() & drainBits) == drainBits) {
        s->seen_drain_write = 1;
    }
}

static void c1_on_hubp1_read(void *ctx)
{
    C1_INTERLEAVE_STATE *s = (C1_INTERLEAVE_STATE *)ctx;
    /* Point 1: immediately after BLANK_EN | TTU_DISABLE write, outside L, before poll #0. */
    if (s->seen_drain_write && !s->pt1_fired && g_test.in_wddm_section == 0u) {
        s->pt1_fired = 1;
        s->pt1_status = fixture_inject_dirql_flip(KMD_VRAM_MC_BASE + 0x02000000ULL,
                                                  2560u * 4u, &s->pt1_wrote);
        s->pt1_cntl_after = hw_read_hubp1_cntl();
    }
}

static void c1_on_delay(void *ctx)
{
    C1_INTERLEAVE_STATE *s = (C1_INTERLEAVE_STATE *)ctx;
    /* Point 2: poll iterations 0, 1, 2 while waiting for NO_OUTSTANDING_REQ. */
    if (s->pt2_count < 3u) {
        ULONG idx = s->pt2_count++;
        s->pt2_status[idx] = fixture_inject_dirql_flip(KMD_VRAM_MC_BASE + 0x03000000ULL +
                                                           ((ULONGLONG)idx << 20u),
                                                       2560u * 4u, &s->pt2_wrote[idx]);
        s->pt2_cntl_after[idx] = hw_read_hubp1_cntl();
    }
}

static void c1_pt4_inject_flip(void *ctx)
{
    C1_INTERLEAVE_STATE *s = (C1_INTERLEAVE_STATE *)ctx;
    if (!s->pt4_fired) {
        s->pt4_fired = 1;
        s->pt4_flip_status = fixture_inject_dirql_flip(KMD_VRAM_MC_BASE + 0x06000000ULL,
                                                       2560u * 4u, &s->pt4_flip_wrote);
        s->pt4_cntl_after = hw_read_hubp1_cntl();
    }
}

static void test_c1_drain_and_blank_dirql_interleaving(void)
{
    const ULONG drainBits = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                            BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
    C1_INTERLEAVE_STATE s;
    NTSTATUS drainSt, pt3St, postSt, blankSt;
    BOOLEAN armed = FALSE, pt3Wrote = TRUE, postWrote = FALSE;
    ULONG pt3Cntl = 0u, postCntl = 0u;
    ULONGLONG scanned = 0ULL;
    ULONG i;

    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "C1_SETUP_ACTIVE_PIPE1");
    CHECK((hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) == 0u,
          "C1_SETUP_HUBP1_UNBLANKED");

    memset(&s, 0, sizeof(s));
    g_hw.hubp1_drain_delay_reads = 3u;
    g_test.hubp1_cntl_writes_inside_section = 0u;
    g_test.hubp1_cntl_writes_outside_section = 0u;
    g_test.track_hubp1_cntl_section = 1;
    g_test.on_hubp1_cntl_write = c1_on_hubp1_write;
    g_test.on_hubp1_cntl_write_ctx = &s;
    g_test.on_hubp1_cntl_read = c1_on_hubp1_read;
    g_test.on_hubp1_cntl_read_ctx = &s;
    g_test.on_delay_hook = c1_on_delay;
    g_test.on_delay_ctx = &s;

    drainSt = CALL_DRAIN_PIPE1_FOR_DESTROY(&g_dev, &armed);

    g_test.on_hubp1_cntl_write = NULL;
    g_test.on_hubp1_cntl_read = NULL;
    g_test.on_delay_hook = NULL;
    g_test.track_hubp1_cntl_section = 0;

    CHECK(NT_SUCCESS(drainSt), "C1_DRAIN_SUCCEEDED");
    CHECK(g_test.hubp1_cntl_writes_outside_section == 0u &&
          g_test.hubp1_cntl_writes_inside_section >= 1u,
          "C1_DRAIN_HUBP1_CNTL_WRITE_ONLY_IN_WDDM_SECTION");

    /* Point 1: right after blank+TTU_DISABLE write, before poll #0. */
    CHECK(s.pt1_fired == 1, "C1_PT1_INJECTED");
    CHECK(s.pt1_status == STATUS_DEVICE_BUSY && !s.pt1_wrote,
          "C1_PT1_DIRQL_FLIP_REFUSED_BUSY_NO_WRITE");
    CHECK((s.pt1_cntl_after & drainBits) == drainBits,
          "C1_PT1_BLANK_AND_TTU_DISABLE_HELD");

    /* Point 2: poll iterations 0, 1, 2. */
    CHECK(s.pt2_count == 3u, "C1_PT2_THREE_POLL_ITERATIONS_INJECTED");
    for (i = 0u; i < 3u; i++) {
        char name[96];
        (void)snprintf(name, sizeof(name), "C1_PT2_ITER%lu_DIRQL_FLIP_REFUSED_BUSY", (unsigned long)i);
        CHECK(s.pt2_status[i] == STATUS_DEVICE_BUSY && !s.pt2_wrote[i], name);
        (void)snprintf(name, sizeof(name), "C1_PT2_ITER%lu_BLANK_AND_TTU_DISABLE_HELD", (unsigned long)i);
        CHECK((s.pt2_cntl_after[i] & drainBits) == drainBits, name);
    }

    /* Point 3: after DrainPipe1ForDestroy returns, BEFORE EndPipe1DrainLocked. */
    pt3St = fixture_inject_dirql_flip(KMD_VRAM_MC_BASE + 0x04000000ULL, 2560u * 4u, &pt3Wrote);
    pt3Cntl = hw_read_hubp1_cntl();
    CHECK(pt3St == STATUS_DEVICE_BUSY && !pt3Wrote,
          "C1_PT3_POST_DRAIN_PRE_END_FLIP_REFUSED_BUSY");
    CHECK((pt3Cntl & drainBits) == drainBits,
          "C1_PT3_BLANK_AND_TTU_DISABLE_HELD");

    /* Release drain fence inside WddmRunSection (matching WddmDestroyClearPipe1Locked). */
    CHECK(NT_SUCCESS(WddmRunSection(&g_dev, test_end_pipe1_drain_locked_cb, &g_dev)),
          "C1_END_DRAIN_LOCKED_OK");

    /* Post-EndPipe1DrainLocked (ExplicitBlanked == 0): flip succeeds & unblanks HUBP1. */
    postSt = fixture_inject_dirql_flip(KMD_VRAM_MC_BASE + 0x05000000ULL, 2560u * 4u, &postWrote);
    postCntl = hw_read_hubp1_cntl();
    CHECK(NT_SUCCESS(postSt) && postWrote, "C1_POST_END_DRAIN_FLIP_SUCCEEDS");
    CHECK((postCntl & drainBits) == 0u, "C1_POST_END_DRAIN_FLIP_UNBLANKS_HUBP1");
    CHECK(NT_SUCCESS(PhoenixDcn314ReadScanoutAddressPipe1(&g_dev, &scanned)) &&
          scanned == (KMD_VRAM_MC_BASE + 0x05000000ULL),
          "C1_POST_END_DRAIN_SCANOUT_UPDATED");

    /* Point 4: PhoenixDcn314SetPipe1Blank(TRUE) writes HUBP1_DCHUBP_CNTL ONLY in section,
     * and a concurrent DIRQL flip cannot unblank HUBP1. */
    g_test.hubp1_cntl_writes_inside_section = 0u;
    g_test.hubp1_cntl_writes_outside_section = 0u;
    g_test.track_hubp1_cntl_section = 1;
    g_test.on_after_section = c1_pt4_inject_flip;
    g_test.on_after_section_ctx = &s;

    blankSt = PhoenixDcn314SetPipe1Blank(&g_dev, TRUE);

    g_test.on_after_section = NULL;
    g_test.track_hubp1_cntl_section = 0;

    CHECK(NT_SUCCESS(blankSt), "C1_PT4_SET_BLANK_TRUE_OK");
    CHECK(g_test.hubp1_cntl_writes_outside_section == 0u &&
          g_test.hubp1_cntl_writes_inside_section >= 1u,
          "C1_PT4_SET_BLANK_WRITE_ONLY_IN_WDDM_SECTION");
    if (!s.pt4_fired) {
        c1_pt4_inject_flip(&s);
    }
    CHECK((s.pt4_cntl_after & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u,
          "C1_PT4_CONCURRENT_DIRQL_FLIP_CANNOT_UNBLANK");

    /* Subcase (c): Drain + EndPipe1DrainLocked while ExplicitBlanked == 1 -> subsequent flip keeps BLANK_EN. */
    g_hw.hubp1_drain_delay_reads = 1u;
    drainSt = CALL_DRAIN_PIPE1_FOR_DESTROY(&g_dev, &armed);
    CHECK(NT_SUCCESS(drainSt), "C1_EXPLICIT_BLANK_DRAIN_OK");
    CHECK(NT_SUCCESS(WddmRunSection(&g_dev, test_end_pipe1_drain_locked_cb, &g_dev)),
          "C1_EXPLICIT_BLANK_END_DRAIN_OK");
    postWrote = FALSE;
    postSt = fixture_inject_dirql_flip(KMD_VRAM_MC_BASE + 0x07000000ULL, 2560u * 4u, &postWrote);
    CHECK(NT_SUCCESS(postSt) && postWrote, "C1_EXPLICIT_BLANK_POST_DRAIN_FLIP_OK");
    CHECK((hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u &&
          g_kmd.Dcn314.ExtPipe.ExplicitBlanked == 1u,
          "C1_EXPLICIT_BLANK_STAYS_BLANKED_AFTER_FLIP");

    /* Verify SetPipe1Blank(FALSE) also writes HUBP1_DCHUBP_CNTL strictly inside section. */
    g_test.hubp1_cntl_writes_inside_section = 0u;
    g_test.hubp1_cntl_writes_outside_section = 0u;
    g_test.track_hubp1_cntl_section = 1;
    CHECK(NT_SUCCESS(PhoenixDcn314SetPipe1Blank(&g_dev, FALSE)), "C1_SET_BLANK_FALSE_OK");
    g_test.track_hubp1_cntl_section = 0;
    CHECK(g_test.hubp1_cntl_writes_outside_section == 0u &&
          g_test.hubp1_cntl_writes_inside_section >= 1u,
          "C1_SET_BLANK_FALSE_ONLY_IN_WDDM_SECTION");
    CHECK((hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) == 0u,
          "C1_SET_BLANK_FALSE_UNBLANKED");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("C1");
}

/* ============================================================================
 * Scenario H1: KMD-Layer PHX_EXT_STATE_FAULT Teardown Lockout
 * ========================================================================== */

static void test_h1_fault_teardown_lockout(void)
{
    LONG genBefore;
    NTSTATUS st;

    /* Part A: direct PhoenixDcn314TeardownExternalPath in PHX_EXT_STATE_FAULT. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H1_SETUP_ACTIVE_PIPE1");

    g_kmd.Dcn314.ExtPipe.State = PHX_EXT_STATE_FAULT;
    g_kmd.Dcn314.ExtPipe.ActiveStageMask = PHX_DUAL_STAGE_OTG1 | PHX_DUAL_STAGE_DOMAIN1 | PHX_DUAL_STAGE_DET1;
    g_dev.DcnVsyncArmed = 1L;
    genBefore = g_kmd.Dcn314.ExtRouteGen;
    g_test.otg_detach_calls = 0u;
    g_test.vsync_enable_calls = 0u;
    g_hw.total_hw_writes = 0u;
    g_hw.non_hpd_ack_hw_writes = 0u;

    st = PhoenixDcn314TeardownExternalPath(&g_dev);
    CHECK(st == STATUS_DEVICE_HARDWARE_ERROR, "H1_DIRECT_RETURNS_HARDWARE_ERROR");
    CHECK(g_test.otg_detach_calls == 1u && !Bc250OtgIsBound(&g_dev.Otg[1]),
          "H1_DIRECT_DETACHES_OTG1_ONCE");
    CHECK(g_test.vsync_enable_calls == 0u, "H1_DIRECT_ZERO_VSYNC_ENABLE_CALLS");
    CHECK(g_hw.total_hw_writes == 0u, "H1_DIRECT_ZERO_HW_MMIO_WRITES");
    CHECK(g_kmd.Dcn314.ExtRouteGen == genBefore, "H1_DIRECT_EXT_ROUTE_GEN_UNCHANGED");
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_FAULT, "H1_DIRECT_STAYS_FAULT");

    /* Repeat call after OTG1 is already unbound: must not detach again, zero writes, zero VSync. */
    st = PhoenixDcn314TeardownExternalPath(&g_dev);
    CHECK(st == STATUS_DEVICE_HARDWARE_ERROR, "H1_REPEAT_RETURNS_HARDWARE_ERROR");
    CHECK(g_test.otg_detach_calls == 1u, "H1_REPEAT_NO_SECOND_DETACH");
    CHECK(g_test.vsync_enable_calls == 0u && g_hw.total_hw_writes == 0u &&
          g_kmd.Dcn314.ExtRouteGen == genBefore &&
          g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_FAULT,
          "H1_REPEAT_STILL_LOCKED_OUT");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H1_DIRECT");

    /* Part B: HPD unplug (sense == FALSE) while in PHX_EXT_STATE_FAULT. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H1_HPD_SETUP_ACTIVE_PIPE1");

    g_kmd.Dcn314.ExtPipe.State = PHX_EXT_STATE_FAULT;
    g_kmd.Dcn314.ExtPipe.ActiveStageMask = PHX_DUAL_STAGE_OTG1 | PHX_DUAL_STAGE_DOMAIN1;
    g_dev.DcnVsyncArmed = 1L;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] = 0u; /* sense == FALSE */

    genBefore = g_kmd.Dcn314.ExtRouteGen;
    g_test.otg_detach_calls = 0u;
    g_test.vsync_enable_calls = 0u;
    g_hw.non_hpd_ack_hw_writes = 0u;
    memset(g_hw.aux_tx_count, 0, sizeof(g_hw.aux_tx_count));

    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();

    CHECK(g_test.otg_detach_calls == 1u && !Bc250OtgIsBound(&g_dev.Otg[1]),
          "H1_HPD_UNPLUG_DETACHES_OTG1_ONCE");
    CHECK(g_test.vsync_enable_calls == 0u, "H1_HPD_UNPLUG_ZERO_VSYNC_ENABLE_CALLS");
    CHECK(g_hw.non_hpd_ack_hw_writes == 0u && g_hw.aux_tx_count[2] == 0u,
          "H1_HPD_UNPLUG_ZERO_PIPE1_AND_AUX_WRITES");
    CHECK(g_kmd.Dcn314.ExtRouteGen == genBefore, "H1_HPD_UNPLUG_EXT_ROUTE_GEN_UNCHANGED");
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_FAULT, "H1_HPD_UNPLUG_STAYS_FAULT");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H1_HPD");
}

/* ============================================================================
 * Scenario H2: Static Desktop Restoration on Recommit + Blank Predicate + Fallback
 * ========================================================================== */

static void test_h2_recommit_static_desktop_and_blank_predicate(void)
{
    ULONGLONG scanned = 0ULL;
    BOOLEAN wrote = FALSE;
    NTSTATUS st;
    D3DKMDT_VIDEO_SIGNAL_INFO sig;
    ULONG w = 0u, h = 0u;

    /* H2(a): Short-HPD retrain + panel refresh revalidation preserve static desktop. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H2A_SETUP_ACTIVE_PIPE1");
    CHECK(g_dev.DisplayLifecycle.TargetVisibleMask == 0x3ul &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 0ul) == 0 &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) == 0,
          "H2A_SETUP_VISIBLE_AND_DPMS_ON");

    /* H2(a1): Short-HPD retrain (PHX_EXT_HPD_RETRAIN_NEEDED). */
    g_hw.force_short_hpd_lane_loss = 1;
    g_test.otg_pause_recommit_calls = 0u;
    g_test.otg_resume_recommit_calls = 0u;
    g_test.otg_detach_calls = 0u;
    g_test.notify_count = 0u;

    PhoenixDcn314QueueHpdWork(&g_dev, 0ul, (1ul << 2u));
    fixture_pump_hpd_work();

    CHECK(g_test.otg_pause_recommit_calls == 1u && g_test.otg_resume_recommit_calls == 1u,
          "H2A_RETRAIN_USED_PAUSE_AND_RESUME_RECOMMIT");
    CHECK(g_test.otg_detach_calls == 0u, "H2A_RETRAIN_NO_WDDM_DETACH_OTG");
    CHECK((ULONGLONG)g_wddm.Source[1].PrimaryAddress.QuadPart == KMD_STATIC_PRIMARY_ADDR,
          "H2A_RETRAIN_PRIMARY_ADDR_PRESERVED");
    CHECK(NT_SUCCESS(PhoenixDcn314ReadScanoutAddressPipe1(&g_dev, &scanned)) &&
          scanned == KMD_STATIC_PRIMARY_ADDR,
          "H2A_RETRAIN_HUBP1_FLIPPED_BACK_TO_STATIC_DESKTOP");
    CHECK(PhoenixDcn314PlaneBlankedPipe1(&g_dev) == 0 &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) == 0u,
          "H2A_RETRAIN_HUBP1_UNBLANKED");
    CHECK(g_test.notify_count == 0u, "H2A_RETRAIN_NO_SPURIOUS_NOTIFY");

    /* H2(a2): Panel refresh revalidation (144 Hz -> 60 Hz). */
    g_kmd.Dcn314.ActiveRefreshIndex = 1u;
    g_test.otg_pause_recommit_calls = 0u;
    g_test.otg_resume_recommit_calls = 0u;
    g_test.otg_detach_calls = 0u;

    st = PhoenixDcn314RevalidateExternalForPanelRefresh(&g_dev);
    CHECK(NT_SUCCESS(st), "H2A_PANEL_REFRESH_REVALIDATE_OK");
    CHECK(g_test.otg_pause_recommit_calls == 1u && g_test.otg_resume_recommit_calls == 1u,
          "H2A_PANEL_REFRESH_USED_PAUSE_AND_RESUME_RECOMMIT");
    CHECK(g_test.otg_detach_calls == 0u, "H2A_PANEL_REFRESH_NO_WDDM_DETACH_OTG");
    CHECK((ULONGLONG)g_wddm.Source[1].PrimaryAddress.QuadPart == KMD_STATIC_PRIMARY_ADDR,
          "H2A_PANEL_REFRESH_PRIMARY_ADDR_PRESERVED");
    CHECK(NT_SUCCESS(PhoenixDcn314ReadScanoutAddressPipe1(&g_dev, &scanned)) &&
          scanned == KMD_STATIC_PRIMARY_ADDR,
          "H2A_PANEL_REFRESH_HUBP1_FLIPPED_BACK_TO_STATIC_DESKTOP");
    CHECK(PhoenixDcn314PlaneBlankedPipe1(&g_dev) == 0 &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) == 0u,
          "H2A_PANEL_REFRESH_HUBP1_UNBLANKED");

    /* H2(b1): Recommit while Target 1 is DPMS-off (TargetDpmsOffMask |= 2). */
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 1ul, 0);
    Bc250DisplaySetSourceVisible(&g_dev.DisplayLifecycle, 1ul, 1);
    g_kmd.Dcn314.ActiveRefreshIndex = 0u;
    st = PhoenixDcn314RevalidateExternalForPanelRefresh(&g_dev);
    CHECK(NT_SUCCESS(st), "H2B_DPMS_OFF_RECOMMIT_OK");
    CHECK(g_kmd.Dcn314.ExtPipe.ExplicitBlanked == 1u &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u,
          "H2B_DPMS_OFF_BLANKED_AFTER_RECOMMIT");
    wrote = FALSE;
    st = fixture_inject_dirql_flip(KMD_VRAM_MC_BASE + 0x01200000ULL, 2560u * 4u, &wrote);
    CHECK(NT_SUCCESS(st) && wrote, "H2B_DPMS_OFF_SUBSEQUENT_FLIP_OK");
    CHECK(g_kmd.Dcn314.ExtPipe.ExplicitBlanked == 1u &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u,
          "H2B_DPMS_OFF_STAYS_BLANKED_AFTER_FLIP");

    /* H2(b2): Recommit while Source 1 is hidden (TargetVisibleMask bit 1 == 0, DPMS ON). */
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 1ul, 1);
    Bc250DisplaySetSourceVisible(&g_dev.DisplayLifecycle, 1ul, 0);
    g_kmd.Dcn314.ActiveRefreshIndex = 1u;
    st = PhoenixDcn314RevalidateExternalForPanelRefresh(&g_dev);
    CHECK(NT_SUCCESS(st), "H2B_HIDDEN_SOURCE_RECOMMIT_OK");
    CHECK(g_kmd.Dcn314.ExtPipe.ExplicitBlanked == 1u &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u,
          "H2B_HIDDEN_SOURCE_BLANKED_AFTER_RECOMMIT");
    wrote = FALSE;
    st = fixture_inject_dirql_flip(KMD_VRAM_MC_BASE + 0x01400000ULL, 2560u * 4u, &wrote);
    CHECK(NT_SUCCESS(st) && wrote, "H2B_HIDDEN_SOURCE_SUBSEQUENT_FLIP_OK");
    CHECK(g_kmd.Dcn314.ExtPipe.ExplicitBlanked == 1u &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u,
          "H2B_HIDDEN_SOURCE_STAYS_BLANKED_AFTER_FLIP");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H2AB");

    /* H2(c1): PhoenixDcn314CommitExternalPath recommitInPlace failure during bring-up
     * falls back to full WddmDetachOtgChecked(1) (never leaves Otg[1] dangling bound). */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H2C1_SETUP_ACTIVE_PIPE1");
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "H2C1_QUERY_MODE");
    g_kmd.Dcn314.ActiveRefreshIndex = 1u; /* Bypass fast-path so recommitInPlace runs */
    g_hw.fail_dp_train_cr = 1;
    g_test.otg_pause_recommit_calls = 0u;
    g_test.otg_detach_calls = 0u;

    {
        BOOLEAN changed = FALSE;
        st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, &changed);
        CHECK(!NT_SUCCESS(st) && changed, "H2C1_RECOMMIT_FAILED_AFTER_TOUCHING_THE_PIPE");
    }
    CHECK(g_test.otg_pause_recommit_calls == 1u, "H2C1_USED_PAUSE_FOR_RECOMMIT");
    CHECK(g_test.otg_detach_calls >= 1u && !Bc250OtgIsBound(&g_dev.Otg[1]) &&
          (g_dev.OtgActiveMask & 2L) == 0L,
          "H2C1_FALLBACK_FULL_DETACH_OTG1_UNBOUND");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H2C1");

    /* H2(c2): recommitInPlace failure during resume falls back to full WddmDetachOtgChecked(1). */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H2C2_SETUP_ACTIVE_PIPE1");
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "H2C2_QUERY_MODE");
    g_kmd.Dcn314.ActiveRefreshIndex = 1u;
    g_test.fail_resume_recommit = STATUS_DEVICE_HARDWARE_ERROR;
    g_test.otg_pause_recommit_calls = 0u;
    g_test.otg_resume_recommit_calls = 0u;
    g_test.otg_detach_calls = 0u;

    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(!NT_SUCCESS(st), "H2C2_RECOMMIT_RESUME_FAILS");
    CHECK(g_test.otg_pause_recommit_calls == 1u && g_test.otg_resume_recommit_calls == 1u,
          "H2C2_PAUSED_AND_ATTEMPTED_RESUME");
    CHECK(g_test.otg_detach_calls >= 1u && !Bc250OtgIsBound(&g_dev.Otg[1]) &&
          (g_dev.OtgActiveMask & 2L) == 0L,
          "H2C2_FALLBACK_FULL_DETACH_OTG1_UNBOUND");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H2C2");
}

/* ============================================================================
 * Scenario H4: USB-C->HDMI Hub & Dock Hot-Plug Scenarios (a through g)
 * ========================================================================== */

static void test_h4_hub_and_dock_hotplug(void)
{
    ULONGLONG scanned = 0ULL;

    /* H4(a): Empty hub (State == IDLE, HPD2 SINK_SENSE_DELAYED == 1) fires RxMask = (1 << 2)
     * -> probes HPD2, transitions IDLE -> CONNECTED, notifies Connected=TRUE. */
    fixture_init();
    g_kmd.Dcn314.ExtPipe.State = PHX_EXT_STATE_IDLE;
    g_test.notify_count = 0u;
    g_test.link_probe_calls = 0u;

    PhoenixDcn314QueueHpdWork(&g_dev, 0ul, (1ul << 2u));
    fixture_pump_hpd_work();

    CHECK(g_test.link_probe_calls == 1u, "H4A_EMPTY_HUB_RX_PROBED_HPD2");
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_CONNECTED && g_kmd.Dcn314.ExtEdidParsed,
          "H4A_IDLE_TO_CONNECTED");
    CHECK(g_test.notify_count == 1u &&
          g_test.notify_events[0].TargetId == (BC250_DISPLAY_FIRST_UID + 1u) &&
          g_test.notify_events[0].Connected == TRUE,
          "H4A_NOTIFIED_CONNECTED_TRUE");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H4A");

    /* H4(b): State == CONNECTED (HPD2 USB-C->HDMI branch hub) fires RxMask = (1 << 2)
     * with SINK_COUNT == 0 -> transitions CONNECTED -> IDLE, notifies Connected=FALSE. */
    fixture_init();
    g_hw.dpcd[0x00005] = 0x01u; /* DP_DWN_STRM_PORT_PRESENT (branch device / hub) */
    CHECK(PhxDualKmdProbeExternalPort(&g_dev, &g_kmd, &g_kmd.Dcn314, 2u), "H4B_SETUP_CONNECTED");
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_CONNECTED, "H4B_IS_CONNECTED");
    g_hw.dpcd[0x200] = 0x00u;
    g_hw.dpcd_esi[0] = 0x00u;
    g_test.notify_count = 0u;

    PhoenixDcn314QueueHpdWork(&g_dev, 0ul, (1ul << 2u));
    fixture_pump_hpd_work();

    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_IDLE && !g_kmd.Dcn314.ExtEdidParsed,
          "H4B_CONNECTED_TO_IDLE_ON_SINK_COUNT_ZERO");
    CHECK(g_test.notify_count == 1u &&
          g_test.notify_events[0].TargetId == (BC250_DISPLAY_FIRST_UID + 1u) &&
          g_test.notify_events[0].Connected == FALSE,
          "H4B_NOTIFIED_CONNECTED_FALSE");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H4B");

    /* H4(c): State == ACTIVE (HPD2) fires RxMask = (1 << 3) (wrong engine!)
     * -> 0 AUX calls on HPD2, state stays ACTIVE. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H4C_SETUP_ACTIVE_HPD2");
    memset(g_hw.aux_tx_count, 0, sizeof(g_hw.aux_tx_count));
    g_test.link_hpd_calls = 0u;
    g_test.link_probe_calls = 0u;
    g_test.notify_count = 0u;

    PhoenixDcn314QueueHpdWork(&g_dev, 0ul, (1ul << 3u));
    fixture_pump_hpd_work();

    CHECK(g_hw.aux_tx_count[2] == 0u && g_test.link_hpd_calls == 0u,
          "H4C_WRONG_ENGINE_ZERO_AUX2_CALLS");
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_ACTIVE && g_test.notify_count == 0u,
          "H4C_STAYS_ACTIVE_NO_NOTIFY");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H4C");

    /* H4(d): State == ACTIVE (HPD2) fires LongMask = (1 << 2) with live sense == TRUE and SAME EDID
     * -> retrains in place (static desktop preserved, no spurious disconnect). */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H4D_SETUP_ACTIVE_HPD2");
    g_test.link_probe_calls = 0u;
    g_test.link_enable_calls = 0u;
    g_test.otg_pause_recommit_calls = 0u;
    g_test.otg_resume_recommit_calls = 0u;
    g_test.otg_detach_calls = 0u;
    g_test.notify_count = 0u;

    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();

    CHECK(g_test.link_probe_calls >= 1u && g_test.link_enable_calls >= 1u,
          "H4D_SAME_EDID_RETRAINED");
    CHECK(g_test.otg_pause_recommit_calls == 1u && g_test.otg_resume_recommit_calls == 1u &&
          g_test.otg_detach_calls == 0u,
          "H4D_SAME_EDID_IN_PLACE_RECOMMIT");
    CHECK(g_test.notify_count == 0u && g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_ACTIVE,
          "H4D_SAME_EDID_NO_SPURIOUS_DISCONNECT");
    CHECK((ULONGLONG)g_wddm.Source[1].PrimaryAddress.QuadPart == KMD_STATIC_PRIMARY_ADDR &&
          NT_SUCCESS(PhoenixDcn314ReadScanoutAddressPipe1(&g_dev, &scanned)) &&
          scanned == KMD_STATIC_PRIMARY_ADDR &&
          PhoenixDcn314PlaneBlankedPipe1(&g_dev) == 0,
          "H4D_SAME_EDID_STATIC_DESKTOP_PRESERVED_UNBLANKED");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H4D");

    /* H4(e): State == ACTIVE (HPD2) fires LongMask = (1 << 2) with live sense == TRUE and DIFFERENT EDID
     * -> tears down, notifies FALSE, re-probes new EDID, notifies TRUE. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H4E_SETUP_ACTIVE_HPD2");
    build_edid_dual_1080p(g_hw.edid);
    g_hw.edid_len = 128u;
    g_test.otg_detach_calls = 0u;
    g_test.notify_count = 0u;

    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();

    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_CONNECTED &&
          !Bc250OtgIsBound(&g_dev.Otg[1]) && g_test.otg_detach_calls >= 1u,
          "H4E_DIFF_EDID_TORNDOWN_AND_REPROBED");
    CHECK(g_kmd.Dcn314.ExtEdidParsed &&
          g_kmd.Dcn314.ExtEdidInfo.TargetCount >= 2u &&
          g_kmd.Dcn314.ExtEdidInfo.Targets[0].HActive == 1920u &&
          g_kmd.Dcn314.ExtEdidInfo.Targets[0].VActive == 1080u,
          "H4E_DIFF_EDID_NEW_MODES_INSTALLED");
    CHECK(g_test.notify_count == 2u &&
          g_test.notify_events[0].Connected == FALSE &&
          g_test.notify_events[1].Connected == TRUE,
          "H4E_DIFF_EDID_NOTIFIED_FALSE_THEN_TRUE");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H4E");

    /* H4(f): State == ACTIVE (HPD2 USB-C->HDMI branch hub) fires LongMask = (1 << 2)
     * with live sense == TRUE and probe fails (SINK_COUNT == 0) -> tears down, notifies FALSE. */
    fixture_init();
    g_hw.dpcd[0x00005] = 0x01u; /* DP_DWN_STRM_PORT_PRESENT (branch device / hub) */
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H4F_SETUP_ACTIVE_HPD2");
    g_hw.dpcd[0x200] = 0x00u;
    g_hw.dpcd_esi[0] = 0x00u;
    g_test.otg_detach_calls = 0u;
    g_test.notify_count = 0u;

    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();

    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_IDLE &&
          !Bc250OtgIsBound(&g_dev.Otg[1]) &&
          !g_kmd.Dcn314.ExtEdidParsed &&
          g_test.otg_detach_calls >= 1u,
          "H4F_PROBE_FAIL_TORNDOWN_TO_IDLE");
    CHECK(g_test.notify_count == 1u && g_test.notify_events[0].Connected == FALSE,
          "H4F_PROBE_FAIL_NOTIFIED_FALSE");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H4F");

    /* H4(g): State == FAULT + LongMask (sense == TRUE) and RxMask -> 0 AUX/MMIO writes, stays FAULT. */
    fixture_init();
    g_kmd.Dcn314.ExtPipe.State = PHX_EXT_STATE_FAULT;
    g_kmd.Dcn314.ExtPipe.Port.HpdEngine = 2u;
    g_kmd.Dcn314.ExtPipe.Port.AuxEngine = 2u;
    g_hw.non_hpd_ack_hw_writes = 0u;
    memset(g_hw.aux_tx_count, 0, sizeof(g_hw.aux_tx_count));
    g_test.link_probe_calls = 0u;
    g_test.link_hpd_calls = 0u;
    g_test.vsync_enable_calls = 0u;
    g_test.notify_count = 0u;

    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    PhoenixDcn314QueueHpdWork(&g_dev, 0ul, (1ul << 2u));
    fixture_pump_hpd_work();

    CHECK(g_hw.non_hpd_ack_hw_writes == 0u &&
          g_hw.aux_tx_count[2] == 0u &&
          g_test.link_probe_calls == 0u &&
          g_test.link_hpd_calls == 0u &&
          g_test.vsync_enable_calls == 0u &&
          g_test.notify_count == 0u &&
          g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_FAULT,
          "H4G_FAULT_LONG_AND_RX_ZERO_AUX_MMIO_STAYS_FAULT");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H4G");
}

/* ============================================================================
 * Scenario M3: Unlocked AUX Probe TOCTOU Race Guard
 * ========================================================================== */

static void m3_race_set_fault(void *ctx)
{
    PHOENIX_DCN314_STATE *dcn = (PHOENIX_DCN314_STATE *)ctx;
    dcn->ExtPipe.State = PHX_EXT_STATE_FAULT;
}

static void m3_race_set_active(void *ctx)
{
    PHOENIX_DCN314_STATE *dcn = (PHOENIX_DCN314_STATE *)ctx;
    dcn->ExtPipe.State = PHX_EXT_STATE_ACTIVE;
}

static void m3_race_set_access_lost(void *ctx)
{
    PHOENIX_DCN314_STATE *dcn = (PHOENIX_DCN314_STATE *)ctx;
    dcn->HwAccessLost = TRUE;
}

static void m3_race_set_hpd_closing(void *ctx)
{
    PHOENIX_DCN314_STATE *dcn = (PHOENIX_DCN314_STATE *)ctx;
    InterlockedExchange(&dcn->HpdClosing, 1L);
}

static void run_m3_case(const char *tag, TEST_HOOK_FN raceHook, PHX_EXT_STATE expectedState)
{
    static const uint8_t kSentinelEdid[8] = { 0xDEu, 0xADu, 0xBEu, 0xEFu, 0x11u, 0x22u, 0x33u, 0x44u };
    BOOLEAN ok;
    char name[96];

    fixture_init();
    g_kmd.Dcn314.ExtPipe.State = PHX_EXT_STATE_IDLE;
    g_kmd.Dcn314.ExtPipe.Port.HpdEngine = 3u;
    g_kmd.Dcn314.ExtPipe.Port.AuxEngine = 3u;
    g_kmd.Dcn314.ExtPipe.Port.PhyId = 3u;
    memcpy(g_kmd.Dcn314.ExtPipe.Edid, kSentinelEdid, sizeof(kSentinelEdid));
    g_kmd.Dcn314.ExtPipe.EdidBytes = (uint32_t)sizeof(kSentinelEdid);
    g_kmd.Dcn314.ExtPipe.Timing.HActive = 1234u;
    g_kmd.Dcn314.ExtPipe.Timing.PixelClockKhz = 99999u;
    g_kmd.Dcn314.ExtEdidParsed = FALSE;
    g_kmd.Dcn314.ExtRouteGen = 42L;

    g_test.post_probe_hook = raceHook;
    g_test.post_probe_ctx = &g_kmd.Dcn314;
    g_test.post_probe_fired = 0u;
    g_test.post_probe_unlocked_ok = 0u;

    ok = PhxDualKmdProbeExternalPort(&g_dev, &g_kmd, &g_kmd.Dcn314, 2u);

    (void)snprintf(name, sizeof(name), "M3_%s_PROBE_RAN_UNLOCKED", tag);
    CHECK(g_test.post_probe_fired == 1u && g_test.post_probe_unlocked_ok == 1u, name);
    (void)snprintf(name, sizeof(name), "M3_%s_RETURNED_FALSE", tag);
    CHECK(ok == FALSE, name);
    (void)snprintf(name, sizeof(name), "M3_%s_STATE_UNCHANGED", tag);
    CHECK(g_kmd.Dcn314.ExtPipe.State == expectedState, name);
    (void)snprintf(name, sizeof(name), "M3_%s_PORT_EDID_TIMING_NOT_CLOBBERED", tag);
    CHECK(g_kmd.Dcn314.ExtPipe.Port.HpdEngine == 3u &&
          g_kmd.Dcn314.ExtPipe.Port.PhyId == 3u &&
          g_kmd.Dcn314.ExtPipe.EdidBytes == (uint32_t)sizeof(kSentinelEdid) &&
          memcmp(g_kmd.Dcn314.ExtPipe.Edid, kSentinelEdid, sizeof(kSentinelEdid)) == 0 &&
          g_kmd.Dcn314.ExtPipe.Timing.HActive == 1234u &&
          g_kmd.Dcn314.ExtPipe.Timing.PixelClockKhz == 99999u &&
          g_kmd.Dcn314.ExtRouteGen == 42L,
          name);

    g_kmd.Dcn314.HwAccessLost = FALSE;
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants(tag);
}

static void test_m3_toctou_probe_races(void)
{
    run_m3_case("FAULT", m3_race_set_fault, PHX_EXT_STATE_FAULT);
    run_m3_case("ACTIVE", m3_race_set_active, PHX_EXT_STATE_ACTIVE);
    run_m3_case("ACCESS_LOST", m3_race_set_access_lost, PHX_EXT_STATE_IDLE);
    run_m3_case("HPD_CLOSING", m3_race_set_hpd_closing, PHX_EXT_STATE_IDLE);
}

/* ============================================================================
 * Scenario M4: PhxDualKmdReadRaw 0xFFFFFFFFu Reachability + HPD Control Guard
 * ========================================================================== */

static void test_hpd_reopen_and_enable_resample(void)
{
    fixture_init();
    PhoenixDcn314HpdClose(&g_dev);
    g_test.fail_hpd_alloc = TRUE;
    CHECK(PhoenixDcn314HpdOpen(&g_dev) == STATUS_INSUFFICIENT_RESOURCES &&
          g_kmd.Dcn314.HpdClosing && !g_kmd.Dcn314.HpdWorkItem, "HPD_REOPEN_NO_WORKER_FAILS_CLOSED");
    g_test.fail_hpd_alloc = FALSE;
    CHECK(PhoenixDcn314HpdOpen(&g_dev) == STATUS_SUCCESS, "HPD_REOPEN_RETRY");
    PhoenixDcn314SetExternalHpdIrq(&g_dev, TRUE);
    CHECK(g_test.hpd_work_storage.Queued && g_kmd.Dcn314.PendingHpdLongMask == (1L << 2),
          "HPD_ENABLE_RECHECKS_ONLY_THE_NEWLY_CONNECTED_SINK");
    fixture_pump_hpd_work();
    CHECK(PhoenixDcn314ExternalConnected(&g_dev) && g_test.notify_count == 1u &&
          g_test.notify_events[0].Connected, "HPD_ENABLE_PUBLISHES_MISSED_CONNECT");
    PhoenixDcn314SetExternalHpdIrq(&g_dev, FALSE);
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] = 0u;
    PhoenixDcn314SetExternalHpdIrq(&g_dev, TRUE);
    fixture_pump_hpd_work();
    CHECK(!PhoenixDcn314ExternalConnected(&g_dev) && g_test.notify_count == 2u &&
          !g_test.notify_events[1].Connected, "HPD_ENABLE_PUBLISHES_MISSED_DISCONNECT");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("HPD_REOPEN");
}

static void test_m4_read_raw_all_ones_and_hpd_guard(void)
{
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_DUAL_BRINGUP_REQ req;
    D3DKMDT_VIDEO_SIGNAL_INFO sig;
    ULONG w = 0u, h = 0u;
    uint32_t rawVal = 0u;
    BOOLEAN sense = FALSE;
    NTSTATUS commitSt;
    int rc;
    const ULONG wmDw = KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A;
    const ULONG hpd2CtlDw = KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_CONTROL +
                            2u * BC250_PHX_DCN314_HPD_STRIDE;

    fixture_init();
    CHECK(PhxDualKmdProbeExternalPort(&g_dev, &g_kmd, &g_kmd.Dcn314, 2u), "M4_SETUP_PROBE_OK");
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "M4_SETUP_MODE_OK");

    /* Seed DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A = 0xFFFFFFFFu. */
    g_hw.bar5[wmDw] = 0xFFFFFFFFu;

    /* 1. Direct PhxDualKmdReadRaw check. */
    rc = PhxDualKmdReadRaw(&g_kmd, &g_kmd.Dcn314, wmDw, &rawVal);
    CHECK(rc == 0 && rawVal == 0xFFFFFFFFu, "M4_READ_RAW_RETURNS_ZERO_WITH_ALL_ONES");

    /* 2. End-to-end PhxDualBringUpPipe1 via PhxDualKmdBuildOps reaches PHX_DUAL_ERR_PANEL_INCOMPAT. */
    PhxDualKmdBuildOps(&g_dev, &g_kmd, &g_kmd.Dcn314, g_kmd.Dcn314.ExtPipe.Port.AuxEngine, &ioCtx, &ops);
    PhxDualKmdSeedPanelRoute(&g_kmd.Dcn314, &ioCtx, &g_kmd.Dcn314.ExtPipe);
    memset(&caps, 0, sizeof(caps));
    caps.Pipes = BC250_PHX_DCN314_HUBP_COUNT;
    caps.TimingGenerators = BC250_PHX_DCN314_OTG_COUNT;
    caps.TotalCrbSegments = PHX_ROUTE_CRB_TOTAL_SEGMENTS;
    caps.MinCompbufSegments = PHX_ROUTE_MIN_COMPBUF_SEGMENTS;
    memset(&req, 0, sizeof(req));
    req.TargetId = BC250_DISPLAY_FIRST_UID + 1u;
    req.SourceId = 1u;
    req.Width = w;
    req.Height = h;
    req.StartBlanked = 1u;
    req.SkipProbe = 1u;
    req.DchubRefclk = PhxDchubRefclkFromGlobalTimer(
        g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL]);
    req.Port = g_kmd.Dcn314.ExtPipe.Port;
    req.Sink = g_kmd.Dcn314.ExtPipe.Sink;
    req.Timing = g_kmd.Dcn314.ExtPipe.Timing;
    PhxDualKmdBuildPanelDml(&g_kmd.Dcn314, &ioCtx, &req.PanelDml);

    rc = PhxDualBringUpPipe1(&ops, &caps, &g_kmd.Dcn314.ExtPipe, &req);
    CHECK(rc == PHX_DUAL_ERR_PANEL_INCOMPAT,
          "M4_BRINGUP_REACHES_PANEL_INCOMPAT_NOT_ERR_MMIO");

    /* CommitExternalPath maps PANEL_INCOMPAT to MODALITY_NOT_SUPPORTED (not HARDWARE_ERROR). */
    commitSt = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(commitSt == STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED,
          "M4_COMMIT_RETURNS_MODALITY_NOT_SUPPORTED");

    /* 3. PhxDualKmdAckHpdEngine seeing HPD_INT_CONTROL == 0xFFFFFFFFu performs 0 writes. */
    g_hw.bar5[hpd2CtlDw] = 0xFFFFFFFFu;
    g_hw.hpd_ctl_writes[2] = 0u;
    ioCtx.Device = &g_dev;
    ioCtx.Kmd = &g_kmd;
    ioCtx.Dcn = &g_kmd.Dcn314;

    PhxDualKmdAckHpdEngine(&ioCtx, 2u, TRUE, TRUE, &sense);
    CHECK(g_hw.hpd_ctl_writes[2] == 0u && g_hw.bar5[hpd2CtlDw] == 0xFFFFFFFFu,
          "M4_ACK_HPD_GUARD_ZERO_WRITES_ON_ALL_ONES_CONTROL");

    /* Positive control: normal HPD_INT_CONTROL != 0xFFFFFFFFu still acks cleanly. */
    g_hw.bar5[hpd2CtlDw] = BC250_PHX_DCN314_HPD_INT_EN_MASK | BC250_PHX_DCN314_HPD_RX_INT_EN_MASK;
    g_hw.hpd_ctl_writes[2] = 0u;
    PhxDualKmdAckHpdEngine(&ioCtx, 2u, TRUE, TRUE, &sense);
    CHECK(g_hw.hpd_ctl_writes[2] >= 2u && sense == TRUE,
          "M4_ACK_HPD_NORMAL_CONTROL_STILL_ACKS");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("M4");
}

/* ============================================================================
 * Pipe 0 Write-Counter Guard Coverage Self-Test
 * ========================================================================== */

static void test_pipe0_write_guard_coverage(void)
{
    uint32_t expected = 0u;
    BOOLEAN wrote = FALSE;
    volatile LONG gen = 2L;
    NagiPhxDmubDig1TransmitterCmd dmubCmd;
    uint8_t dmubSlot[NAGI_PHX_DMUB_RB_CMD_SIZE];

    fixture_init();
    CHECK(g_hw.pipe0_writes == 0u, "P0GUARD_INITIAL_ZERO");

    /* Seg 1: OTG0 pixel rate / DTO / DPPCLK0 / shared control bits for Pipe 0. */
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG1_BASE_DW + BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG1_OTG0_PIXRATE");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG1_BASE_DW + BC250_PHX_DCN314_DPPCLK0_DTO_PARAM, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG1_DPPCLK0_DTO");

    /* Seg 2: OTG0 / HUBP0 / DPG0 / DPP0 / OPTC0 / PWRSEQ0 / PHYASYMCLK / DDC1 / DET0 / DOMAIN0. */
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_CONTROL, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG2_OTG0");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG2_HUBP0");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DPG0_CONTROL, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG2_DPG0");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DPP_TOP0_DPP_CONTROL, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG2_DPP0");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG2_OPTC0");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG2_PWRSEQ0");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_PHYASYMCLK_CLOCK_CNTL, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG2_PHYASYMCLK");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DC_GPIO_DDC1_MASK, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG2_DDC1");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG2_DET0");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DOMAIN0_PG_CONFIG, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG2_DOMAIN0");

    /* Seg 3: MPCC0 / MPC_OUT0. */
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG3_BASE_DW + BC250_PHX_DCN314_MPCC0_CONTROL, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG3_MPCC0");
    WRITE_REGISTER_ULONG(g_hw.bar5 + KMD_SEG3_BASE_DW + BC250_PHX_DCN314_MPC_OUT0_MUX, 0u);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SEG3_MPC_OUT0");

    /* DMUB DIG1 TX command targeting UNIPHY_A (phy_id == 0). */
    memset(&dmubCmd, 0, sizeof(dmubCmd));
    dmubCmd.phy_id = 0u;
    dmubCmd.action = 1u;
    CHECK(nagi_phx_dmub_encode_dig1_transmitter(&dmubCmd, dmubSlot) == NAGI_PHX_OK,
          "P0GUARD_DMUB_ENCODE_OK");
    memcpy(g_hw.dmub_ring, dmubSlot, sizeof(dmubSlot));
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_RPTR] = 0u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_WPTR] = NAGI_PHX_DMUB_RB_CMD_SIZE;
    (void)READ_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_RPTR);
    (void)READ_REGISTER_ULONG(g_hw.bar5 + KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_INBOX1_RPTR);
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_DMUB_PHY0");

    /* High-level Pipe 0 KMD write entrypoints (WriterBridge, DcnFlipSourceAddress, Visibility). */
    CHECK(NT_SUCCESS(PhoenixDcn314WriterBridge(&g_dev, &gen, 2u, &wrote, NULL)), "P0GUARD_WRITER_BRIDGE_CALL");
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_WRITER_BRIDGE_COUNTED");
    CHECK(NT_SUCCESS(DcnFlipSourceAddress(&g_dev, KMD_STATIC_PRIMARY_ADDR, 1600u * 4u,
                                          1600ULL * 2560ULL * 4ULL, FALSE, NULL, &wrote)),
          "P0GUARD_DCN_FLIP_PIPE0_CALL");
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_DCN_FLIP_PIPE0_COUNTED");
    CHECK(NT_SUCCESS(PhoenixDcn314SetVisibility(&g_dev, TRUE)), "P0GUARD_SET_VIS_CALL");
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SET_VIS_COUNTED");
    CHECK(NT_SUCCESS(PhoenixDcn314SetSourceVisibility(&g_dev, TRUE)), "P0GUARD_SET_SRC_VIS_CALL");
    CHECK(g_hw.pipe0_writes == ++expected, "P0GUARD_SET_SRC_VIS_COUNTED");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants_ex("P0GUARD", expected, 1);
}

/* ============================================================================
 * Scenario H1-MultiPath: PHX_EXT_STATE_FAULT Recovery Across All 3 VidPN Sites
 * ========================================================================== */

static void test_h1_fill_edp_and_ext_paths(BC250_PHX_PATH_INFO *Edp,
                                           BC250_PHX_PATH_INFO *Ext)
{
    memset(Edp, 0, sizeof(*Edp));
    Edp->SourceId = 0u;
    Edp->TargetId = BC250_CHILD_UID;
    Edp->PathCopy.VidPnSourceId = 0u;
    Edp->PathCopy.VidPnTargetId = BC250_CHILD_UID;
    Edp->PathCopy.ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
    Edp->PathCopy.ContentTransformation.Rotation = BC250_VPPR_IDENTITY;
    Edp->SourceMode.Type = D3DKMDT_RMT_GRAPHICS;
    Edp->SourceMode.Format.Graphics.PrimSurfSize.cx = 1600u;
    Edp->SourceMode.Format.Graphics.PrimSurfSize.cy = 2560u;
    Edp->SourceMode.Format.Graphics.VisibleRegionSize = Edp->SourceMode.Format.Graphics.PrimSurfSize;
    Edp->SourceMode.Format.Graphics.Stride = 1600u * 4u;
    Edp->SourceMode.Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
    Edp->TargetSig = g_dev.InheritedSignal;
    Edp->SourcePinned = TRUE;
    Edp->TargetPinned = TRUE;
    Edp->IsExternal = FALSE;

    memset(Ext, 0, sizeof(*Ext));
    Ext->SourceId = 1u;
    Ext->TargetId = BC250_DISPLAY_FIRST_UID + 1u;
    Ext->PathCopy.VidPnSourceId = 1u;
    Ext->PathCopy.VidPnTargetId = BC250_DISPLAY_FIRST_UID + 1u;
    Ext->PathCopy.ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
    Ext->PathCopy.ContentTransformation.Rotation = BC250_VPPR_IDENTITY;
    Ext->SourceMode.Type = D3DKMDT_RMT_GRAPHICS;
    Ext->SourceMode.Format.Graphics.PrimSurfSize.cx = 2560u;
    Ext->SourceMode.Format.Graphics.PrimSurfSize.cy = 1440u;
    Ext->SourceMode.Format.Graphics.VisibleRegionSize = Ext->SourceMode.Format.Graphics.PrimSurfSize;
    Ext->SourceMode.Format.Graphics.Stride = 2560u * 4u;
    Ext->SourceMode.Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
    Ext->ExtTiming = g_kmd.Dcn314.ExtPipe.Timing;
    Ext->HasExtTiming = TRUE;
    Ext->SourcePinned = TRUE;
    Ext->TargetPinned = TRUE;
    Ext->IsExternal = TRUE;
}

static void test_external_recommit_picture(void)
{
    BC250_PHX_PATH_INFO panel, ext;
    BC250_PATH_RESULT result = {0};
    NTSTATUS st;
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "RECOMMIT_SETUP_ACTIVE_PIPE1");
    test_h1_fill_edp_and_ext_paths(&panel, &ext);
    ext.SourceMode.Format.Graphics.PrimSurfSize.cx--;
    st = PhxMultiCommitExtPath(&g_dev, &ext, &result);
    CHECK(!NT_SUCCESS(st) && result.Outcome == BC250_PATH_REFUSED && result.Picture == BC250_PATH_PICTURE_KEPT &&
          Bc250OtgIsRunning(&g_dev.Otg[1]), "RECOMMIT_REJECTED_TIMING_KEEPS_PICTURE");
    ext.SourceMode.Format.Graphics.PrimSurfSize.cx++;
    g_kmd.Dcn314.ActiveRefreshIndex = 1u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL] = 0xFFFFFFFFu;
    st = PhxMultiCommitExtPath(&g_dev, &ext, &result);
    CHECK(st == STATUS_DEVICE_HARDWARE_ERROR && result.Outcome == BC250_PATH_INCOMPLETE &&
          result.Picture == BC250_PATH_PICTURE_UNKNOWN && !Bc250OtgIsBound(&g_dev.Otg[1]),
          "RECOMMIT_TIMER_FAILURE_AFTER_TEARDOWN_LOSES_PICTURE");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("RECOMMIT_TIMER");
}

static void test_rejected_otg_binding(void)
{
    BC250_PHX_PATH_INFO panel, ext;
    BC250_PATH_RESULT result = {0};
    D3DKMDT_VIDEO_SIGNAL_INFO sig;
    ULONG w = 0u, h = 0u;
    NTSTATUS st;

    fixture_init();
    Bc250OtgUnbind(g_dev.Otg, &g_dev.OtgActiveMask, 0u);
    test_h1_fill_edp_and_ext_paths(&panel, &ext);
    panel.SourceId = panel.PathCopy.VidPnSourceId = 1u;
    g_test.fail_otg_bind_stopped = STATUS_DEVICE_NOT_READY;
    st = PhxMultiCommitPanelPath(&g_dev, &panel, BC250_PATH_ACTIVE, &result, FALSE);
    CHECK(st == STATUS_DEVICE_NOT_READY && result.Outcome == BC250_PATH_INCOMPLETE &&
          result.Status == st && g_test.otg_bind_stopped_calls == 1u &&
          !Bc250OtgIsBound(&g_dev.Otg[0]) && g_test.otg_set_running_calls == 0u &&
          g_dev.CommittedSourceWidth == 0u && g_dev.CommittedSourceHeight == 0u &&
          g_test.source_mode_w[1] == 0u, "PANEL_BIND_FAILURE_STOPS_PUBLICATION");

    st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
    CHECK(st == STATUS_DEVICE_NOT_READY && g_test.otg_bind_stopped_calls == 2u &&
          g_test.otg_set_running_calls == 0u &&
          !Bc250OtgIsBound(&g_dev.Otg[0]) && g_test.source_mode_w[0] == 0u,
          "SINGLE_BIND_FAILURE_STOPS_PUBLICATION");

    /* The binding took effect and the synchronization failed after it: OTG 0 belongs to source 1 now, so the
     * visibility of the panel is that of source 1. */
    fixture_init();
    Bc250OtgUnbind(g_dev.Otg, &g_dev.OtgActiveMask, 0u);
    test_h1_fill_edp_and_ext_paths(&panel, &ext);
    panel.SourceId = panel.PathCopy.VidPnSourceId = 1u;
    g_dev.DisplayLifecycle.TargetVisibleMask = 1ul;
    g_test.fail_otg_bind_stopped = STATUS_DEVICE_NOT_READY;
    g_test.fail_otg_bind_after_callback = TRUE;
    st = PhxMultiCommitPanelPath(&g_dev, &panel, BC250_PATH_ACTIVE, &result, FALSE);
    CHECK(st == STATUS_DEVICE_NOT_READY && result.Outcome == BC250_PATH_INCOMPLETE &&
          Bc250OtgIsBound(&g_dev.Otg[0]) && g_dev.Otg[0].SourceId == 1u && !g_dev.SourceVisible &&
          g_test.otg_set_running_calls == 0u, "PANEL_BIND_LATE_FAILURE_MOVES_VISIBILITY");

    /* The barrier of a destroy waits for the lock of the external pipe and changes nothing. Without an initialized
     * Phoenix display there is no lock to wait for. */
    fixture_init();
    {
        const uint32_t before = g_test.ext_lock_acquires;
        PhoenixDcn314WaitPipe1Transition(&g_dev);
        CHECK(g_test.ext_lock_acquires == before + 1u && g_test.ext_lock_depth == 0u, "TRANSITION_WAIT_TAKES_LOCK");
        g_dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
        PhoenixDcn314WaitPipe1Transition(&g_dev);
        g_dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
        g_kmd.Dcn314.Initialized = FALSE;
        PhoenixDcn314WaitPipe1Transition(&g_dev);
        g_kmd.Dcn314.Initialized = TRUE;
        PhoenixDcn314WaitPipe1Transition(NULL);
        CHECK(g_test.ext_lock_acquires == before + 1u, "TRANSITION_WAIT_ONLY_WITH_A_LOCK");
    }

    fixture_init();
    CHECK(PhxDualKmdProbeExternalPort(&g_dev, &g_kmd, &g_kmd.Dcn314, 2u) &&
          PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "PIPE1_BIND_SETUP");
    g_test.fail_otg_bind_stopped = STATUS_DEVICE_NOT_READY;
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(st == STATUS_DEVICE_NOT_READY && g_test.otg_bind_stopped_calls == 1u &&
          g_test.otg_set_running_calls == 0u && !Bc250OtgIsBound(&g_dev.Otg[1]) &&
          g_kmd.Dcn314.ExtPipe.State != PHX_EXT_STATE_ACTIVE, "PIPE1_BIND_FAILURE_ROLLS_BACK");
    fixture_check_invariants("PIPE1_BIND_FAILURE");
}

static BOOLEAN test_h1_latch_real_otg1_stop_fault(void)
{
    NTSTATUS st;
    g_hw.fail_otg1_stop_stuck = 1;
    st = PhoenixDcn314TeardownExternalPath(&g_dev);
    g_hw.fail_otg1_stop_stuck = 0;
    return (st == STATUS_DEVICE_HARDWARE_ERROR &&
            g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_FAULT &&
            !Bc250OtgIsBound(&g_dev.Otg[1]))
               ? TRUE
               : FALSE;
}

static void test_h1_fault_multipath_recovery(void)
{
    BC250_PHX_PATH_INFO edpInfo, extInfo;
    BC250_PATH_RESULT edpRes, extRes, emptyRes;
    BC250_PHX_VIDPN_REQ emptyReq;
    BOOLEAN supported = FALSE;
    uint32_t pipe0Before, writesBefore;
    ULONG logsBefore;
    NTSTATUS st;

    /* (a) Real OnOtgStop timeout -> PHX_EXT_STATE_FAULT with Otg[1] unbound ->
     *     PhxInheritedOnSingleCommit (2->1 and 60<->144 Hz eDP modeset) succeeds,
     *     Target 0 stays active, GuardLog fires ONCE on call 1 and NOT on call 2. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H1MP_A_SETUP_ACTIVE_PIPE1");
    CHECK(test_h1_latch_real_otg1_stop_fault(), "H1MP_A_LATCHED_REAL_FAULT_OTG1_UNBOUND");
    CHECK(Bc250OtgIsBound(&g_dev.Otg[0]) && Bc250OtgIsRunning(&g_dev.Otg[0]),
          "H1MP_A_OTG0_STILL_RUNNING");

    pipe0Before = g_hw.pipe0_writes;
    writesBefore = g_hw.total_hw_writes;
    logsBefore = g_test.log_count;
    st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
    CHECK(st == STATUS_SUCCESS, "H1MP_A_2TO1_SINGLE_COMMIT_SUCCEEDS");
    CHECK(Bc250OtgIsBound(&g_dev.Otg[0]) && Bc250OtgIsRunning(&g_dev.Otg[0]) &&
          !Bc250OtgIsBound(&g_dev.Otg[1]),
          "H1MP_A_2TO1_TARGET0_ACTIVE_OTG1_UNBOUND");
    CHECK(g_test.source_mode_w[0] == 1600u && g_test.source_mode_h[0] == 2560u &&
          g_test.source_mode_w[1] == 0u && g_test.source_mode_h[1] == 0u,
          "H1MP_A_2TO1_SOURCE_MODES_UPDATED");
    CHECK(g_hw.total_hw_writes == writesBefore && g_hw.pipe0_writes == pipe0Before,
          "H1MP_A_2TO1_ZERO_HW_AND_PIPE0_WRITES");
    CHECK(g_test.log_count == (logsBefore + 1u) &&
          g_dev.PhxExtFaultTeardownLogged == 1L &&
          strstr(g_test.last_log, "ignoring faulted unbound external teardown") != NULL,
          "H1MP_A_FIRST_CALL_LOGS_ONCE");

    /* Second call: 60 <-> 144 Hz refresh switch in FAULT -> succeeds with NO second log. */
    g_kmd.Dcn314.ActiveRefreshIndex = 1u;
    st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
    CHECK(st == STATUS_SUCCESS, "H1MP_A_60_144_SINGLE_COMMIT_SUCCEEDS");
    CHECK(Bc250OtgIsRunning(&g_dev.Otg[0]), "H1MP_A_60_144_TARGET0_ACTIVE");
    CHECK(g_hw.total_hw_writes == writesBefore && g_hw.pipe0_writes == pipe0Before,
          "H1MP_A_60_144_ZERO_HW_AND_PIPE0_WRITES");
    CHECK(g_test.log_count == (logsBefore + 1u), "H1MP_A_SECOND_CALL_DOES_NOT_LOG_AGAIN");

    /* (g) Negative control 3: direct PhoenixDcn314TeardownExternalPath still fails closed
     *     with STATUS_DEVICE_HARDWARE_ERROR and 0 HW writes. */
    st = PhoenixDcn314TeardownExternalPath(&g_dev);
    CHECK(st == STATUS_DEVICE_HARDWARE_ERROR &&
          g_hw.total_hw_writes == writesBefore &&
          g_hw.pipe0_writes == pipe0Before,
          "H1MP_G_DIRECT_TEARDOWN_STILL_FAILS_CLOSED_ZERO_WRITES");

    /* Fresh adapter start (HpdOpen with ExtPipe IDLE) clears the log-once latch. */
    PhoenixDcn314HpdClose(&g_dev);
    PhxDualPipeInit(&g_kmd.Dcn314.ExtPipe);
    PhoenixDcn314HpdOpen(&g_dev);
    CHECK(g_dev.PhxExtFaultTeardownLogged == 0L, "H1MP_A_FRESH_START_RESETS_LOG_ONCE_LATCH");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H1MP_A");

    /* (b) PHX_EXT_STATE_FAULT with Otg[1] unbound -> External-only -> eDP recovery
     *     (Otg[0] detached/unbound): re-binds & starts Otg[0], unblanks built-in eDP
     *     via PhoenixDcn314SetVisibility(TRUE), and re-arms VSync. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H1MP_B_SETUP_ACTIVE_PIPE1");
    CHECK(NT_SUCCESS(PhxMultiDetachPanelOtg(&g_dev)) && !Bc250OtgIsBound(&g_dev.Otg[0]),
          "H1MP_B_SETUP_EXTERNAL_ONLY_OTG0_DETACHED");
    CHECK(test_h1_latch_real_otg1_stop_fault(), "H1MP_B_LATCHED_REAL_FAULT_OTG1_UNBOUND");

    g_dev.SourceVisible = TRUE;
    g_dev.DcnVsyncArmed = 1L;
    g_test.otg_bind_stopped_calls = 0u;
    g_test.otg_set_running_calls = 0u;
    g_test.pipe0_set_vis_calls = 0u;
    g_test.last_pipe0_vis = FALSE;
    g_test.vsync_enable_calls = 0u;
    g_test.vsync_reconcile_calls = 0u;
    g_test.last_vsync_on = FALSE;
    g_hw.otg0_gss_writes = 0u;
    writesBefore = g_hw.total_hw_writes;
    logsBefore = g_test.log_count;

    st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
    CHECK(st == STATUS_SUCCESS, "H1MP_B_EXT_ONLY_TO_EDP_RECOVERY_SUCCEEDS");
    CHECK(Bc250OtgIsBound(&g_dev.Otg[0]) && Bc250OtgIsRunning(&g_dev.Otg[0]) &&
          g_dev.Otg[0].TargetId == BC250_CHILD_UID && g_dev.Otg[0].SourceId == 0u,
          "H1MP_B_OTG0_REBOUND_AND_RUNNING");
    CHECK(g_test.otg_bind_stopped_calls == 1u && g_test.otg_set_running_calls == 1u,
          "H1MP_B_OTG0_BIND_AND_START_CALLED");
    CHECK(g_test.pipe0_set_vis_calls == 1u && g_test.last_pipe0_vis == TRUE,
          "H1MP_B_EDP_UNBLANKED_SET_VISIBILITY_TRUE");
    CHECK(g_test.vsync_enable_calls == 1u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS] &
           BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN) != 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 1ul &&
          g_dev.DcnVsyncArmed == 1L,
          "H1MP_B_VSYNC_REARMED_TRUE");
    CHECK(g_hw.total_hw_writes == (writesBefore + g_hw.otg0_gss_writes) &&
          g_hw.otg0_gss_writes == 1u,
          "H1MP_B_ZERO_PIPE1_MMIO_WRITES");
    CHECK(g_test.log_count == (logsBefore + 1u), "H1MP_B_RECOVERY_LOGGED_ONCE");
    CHECK(g_test.source_mode_w[0] == 1600u && g_test.source_mode_h[0] == 2560u &&
          g_test.source_mode_w[1] == 0u && g_test.source_mode_h[1] == 0u,
          "H1MP_B_SOURCE_MODES_RESTORED");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants_ex("H1MP_B", g_hw.pipe0_writes, 0);

    /* (c) PHX_EXT_STATE_FAULT with Otg[1] unbound -> PhxMultiTeardownOffTargets
     *     (Ext == NULL AND ExtAction == PhxTargetExplicitOff) returns STATUS_SUCCESS
     *     and allows eDP commit to proceed, while ExtAction == PhxTargetCommit still fails closed. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H1MP_C_SETUP_ACTIVE_PIPE1");
    test_h1_fill_edp_and_ext_paths(&edpInfo, &extInfo);
    CHECK(test_h1_latch_real_otg1_stop_fault(), "H1MP_C_LATCHED_REAL_FAULT_OTG1_UNBOUND");

    pipe0Before = g_hw.pipe0_writes;
    writesBefore = g_hw.total_hw_writes;
    logsBefore = g_test.log_count;
    memset(&edpRes, 0, sizeof(edpRes));
    st = PhxMultiTeardownOffTargets(&g_dev, &edpInfo, NULL,
                                    PhxTargetCommit, PhxTargetOmitted, &edpRes, NULL);
    CHECK(st == STATUS_SUCCESS, "H1MP_C1_OFF_TARGETS_EXT_NULL_SUCCEEDS");
    CHECK(g_hw.total_hw_writes == writesBefore && g_hw.pipe0_writes == pipe0Before,
          "H1MP_C1_ZERO_HW_AND_PIPE0_WRITES");
    CHECK(g_test.log_count == (logsBefore + 1u), "H1MP_C1_LOGGED_ONCE");

    /* Verify eDP commit proceeds cleanly right after off-target teardown. */
    st = PhxMultiCommitPanelPath(&g_dev, &edpInfo, BC250_PATH_ACTIVE, &edpRes, FALSE);
    CHECK(st == STATUS_SUCCESS && edpRes.Status == STATUS_SUCCESS &&
          Bc250OtgIsRunning(&g_dev.Otg[0]),
          "H1MP_C1_EDP_COMMIT_PROCEEDS");

    /* Subcase (c2): Ext != NULL && ExtAction == PhxTargetExplicitOff -> STATUS_SUCCESS,
     * ExtRes marked OFF/PICTURE_OFF/STATUS_SUCCESS, and NO second log line. */
    pipe0Before = g_hw.pipe0_writes;
    writesBefore = g_hw.total_hw_writes;
    memset(&edpRes, 0, sizeof(edpRes));
    memset(&extRes, 0, sizeof(extRes));
    st = PhxMultiTeardownOffTargets(&g_dev, &edpInfo, &extInfo,
                                    PhxTargetCommit, PhxTargetExplicitOff, &edpRes, &extRes);
    CHECK(st == STATUS_SUCCESS, "H1MP_C2_OFF_TARGETS_EXPLICIT_OFF_SUCCEEDS");
    CHECK(extRes.Outcome == BC250_PATH_OFF &&
          extRes.Picture == BC250_PATH_PICTURE_OFF &&
          extRes.Status == STATUS_SUCCESS,
          "H1MP_C2_EXT_RESULT_MARKED_OFF_SUCCESS");
    CHECK(g_hw.total_hw_writes == writesBefore && g_hw.pipe0_writes == pipe0Before,
          "H1MP_C2_ZERO_HW_AND_PIPE0_WRITES");
    CHECK(g_test.log_count == (logsBefore + 1u), "H1MP_C2_NO_DUPLICATE_LOG");

    /* Subcase (c3): Ext != NULL && ExtAction == PhxTargetCommit still fails closed in FAULT. */
    memset(&extRes, 0, sizeof(extRes));
    st = PhxMultiCommitExtPath(&g_dev, &extInfo, &extRes);
    CHECK(!NT_SUCCESS(st) && extRes.Outcome == BC250_PATH_REFUSED &&
          g_hw.total_hw_writes == writesBefore && g_hw.pipe0_writes == pipe0Before,
          "H1MP_C3_EXT_COMMIT_STILL_FAILS_CLOSED_IN_FAULT");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants_ex("H1MP_C", g_hw.pipe0_writes, 0);

    /* (d) PHX_EXT_STATE_FAULT with Otg[1] unbound -> PhxMultiTeardownAllPaths via
     *     0-path empty topology (DisplayInheritedPhoenixMultiPath) returns STATUS_SUCCESS
     *     and detaches panel OTG cleanly. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "H1MP_D_SETUP_ACTIVE_PIPE1");
    CHECK(test_h1_latch_real_otg1_stop_fault(), "H1MP_D_LATCHED_REAL_FAULT_OTG1_UNBOUND");

    g_dev.ModeActive = TRUE;
    g_test.pipe0_set_vis_calls = 0u;
    g_test.last_pipe0_vis = TRUE;
    g_test.vsync_enable_calls = 0u;
    g_test.vsync_reconcile_calls = 0u;
    g_test.last_vsync_on = TRUE;
    g_hw.otg0_gss_writes = 0u;
    writesBefore = g_hw.total_hw_writes;
    logsBefore = g_test.log_count;

    memset(&emptyRes, 0, sizeof(emptyRes));
    memset(&emptyReq, 0, sizeof(emptyReq));
    emptyReq.Handle = NULL;
    emptyReq.InputCount = 1u;
    emptyReq.Results = &emptyRes;
    emptyReq.Commit = TRUE;
    supported = FALSE;

    st = DisplayInheritedPhoenixMultiPath(&g_dev, &emptyReq, &supported);
    CHECK(st == STATUS_SUCCESS && supported == TRUE, "H1MP_D_EMPTY_TOPOLOGY_SUCCEEDS");
    CHECK(!Bc250OtgIsBound(&g_dev.Otg[0]) && !Bc250OtgIsBound(&g_dev.Otg[1]) &&
          g_dev.ModeActive == FALSE,
          "H1MP_D_PANEL_OTG_DETACHED_AND_MODE_INACTIVE");
    CHECK(g_test.pipe0_set_vis_calls == 1u && g_test.last_pipe0_vis == FALSE,
          "H1MP_D_PANEL_BLANKED_ON_DETACH");
    CHECK(g_test.vsync_enable_calls == 1u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS] &
           BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul &&
          g_dev.DcnVsyncArmed == 0L,
          "H1MP_D_VSYNC_DISABLED_ON_0PATH");
    CHECK(emptyRes.Outcome == BC250_PATH_OFF &&
          emptyRes.Picture == BC250_PATH_PICTURE_OFF &&
          emptyRes.Status == STATUS_SUCCESS,
          "H1MP_D_EMPTY_RESULT_MARKED_OFF_SUCCESS");
    CHECK(g_hw.total_hw_writes == (writesBefore + g_hw.otg0_gss_writes) &&
          g_hw.otg0_gss_writes == 1u,
          "H1MP_D_ZERO_PIPE1_MMIO_WRITES");
    CHECK(g_test.log_count == (logsBefore + 1u), "H1MP_D_LOGGED_ONCE");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants_ex("H1MP_D", g_hw.pipe0_writes, 0);

    /* (e) Negative control 1: non-STATUS_DEVICE_HARDWARE_ERROR (STATUS_DEVICE_BUSY and
     *     STATUS_DEVICE_NOT_READY) while !Otg[1].Bound -> ALL THREE sites STILL abort. */
    fixture_init();
    test_h1_fill_edp_and_ext_paths(&edpInfo, &extInfo);
    CHECK(!Bc250OtgIsBound(&g_dev.Otg[1]), "H1MP_E_OTG1_UNBOUND");
    g_test.inject_teardown_override = TRUE;
    g_test.inject_teardown_status = STATUS_DEVICE_BUSY;
    pipe0Before = g_hw.pipe0_writes;
    logsBefore = g_test.log_count;

    st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
    CHECK(st == STATUS_DEVICE_BUSY, "H1MP_E_SINGLE_COMMIT_ABORTS_BUSY");

    memset(&extRes, 0, sizeof(extRes));
    st = PhxMultiTeardownOffTargets(&g_dev, &edpInfo, NULL,
                                    PhxTargetCommit, PhxTargetOmitted, &edpRes, NULL);
    CHECK(st == STATUS_DEVICE_BUSY, "H1MP_E_OFF_TARGETS_NULL_ABORTS_BUSY");

    memset(&extRes, 0, sizeof(extRes));
    st = PhxMultiTeardownOffTargets(&g_dev, &edpInfo, &extInfo,
                                    PhxTargetCommit, PhxTargetExplicitOff, &edpRes, &extRes);
    CHECK(st == STATUS_DEVICE_BUSY &&
          extRes.Outcome == BC250_PATH_INCOMPLETE &&
          extRes.Picture == BC250_PATH_PICTURE_UNKNOWN &&
          extRes.Status == STATUS_DEVICE_BUSY,
          "H1MP_E_OFF_TARGETS_EXPLICIT_OFF_ABORTS_BUSY");
    CHECK(g_hw.pipe0_writes == pipe0Before, "H1MP_E_SINGLE_AND_OFF_ZERO_PIPE0_WRITES");

    /* Detach Otg[0] first so PhxMultiTeardownAllPaths doesn't touch Pipe 0, then verify abort. */
    Bc250OtgUnbind(g_dev.Otg, &g_dev.OtgActiveMask, 0u);
    st = PhxMultiTeardownAllPaths(&g_dev);
    CHECK(st == STATUS_DEVICE_BUSY, "H1MP_E_TEARDOWN_ALL_ABORTS_BUSY");

    g_test.inject_teardown_status = STATUS_DEVICE_NOT_READY;
    CHECK(PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u) == STATUS_DEVICE_NOT_READY &&
          PhxMultiTeardownOffTargets(&g_dev, &edpInfo, NULL,
                                     PhxTargetCommit, PhxTargetOmitted, &edpRes, NULL) == STATUS_DEVICE_NOT_READY &&
          PhxMultiTeardownAllPaths(&g_dev) == STATUS_DEVICE_NOT_READY,
          "H1MP_E_ALL_THREE_ABORT_NOT_READY");
    CHECK(g_test.log_count == logsBefore && g_dev.PhxExtFaultTeardownLogged == 0L,
          "H1MP_E_NO_FAULT_TOLERANCE_LOG");

    g_test.inject_teardown_override = FALSE;
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H1MP_E");

    /* (f) Negative control 2: STATUS_DEVICE_HARDWARE_ERROR while Otg[1] IS STILL BOUND ->
     *     ALL THREE sites STILL abort with STATUS_DEVICE_HARDWARE_ERROR. */
    fixture_init();
    test_h1_fill_edp_and_ext_paths(&edpInfo, &extInfo);
    (void)WddmOtgBindStoppedChecked(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, 1u, NULL);
    CHECK(Bc250OtgIsBound(&g_dev.Otg[1]), "H1MP_F_OTG1_STILL_BOUND");
    g_test.inject_teardown_override = TRUE;
    g_test.inject_teardown_status = STATUS_DEVICE_HARDWARE_ERROR;
    pipe0Before = g_hw.pipe0_writes;
    logsBefore = g_test.log_count;

    st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
    CHECK(st == STATUS_DEVICE_HARDWARE_ERROR, "H1MP_F_SINGLE_COMMIT_ABORTS_WHEN_OTG1_BOUND");

    st = PhxMultiTeardownOffTargets(&g_dev, &edpInfo, NULL,
                                    PhxTargetCommit, PhxTargetOmitted, &edpRes, NULL);
    CHECK(st == STATUS_DEVICE_HARDWARE_ERROR, "H1MP_F_OFF_TARGETS_NULL_ABORTS_WHEN_OTG1_BOUND");

    memset(&extRes, 0, sizeof(extRes));
    st = PhxMultiTeardownOffTargets(&g_dev, &edpInfo, &extInfo,
                                    PhxTargetCommit, PhxTargetExplicitOff, &edpRes, &extRes);
    CHECK(st == STATUS_DEVICE_HARDWARE_ERROR &&
          extRes.Outcome == BC250_PATH_INCOMPLETE &&
          extRes.Picture == BC250_PATH_PICTURE_UNKNOWN &&
          extRes.Status == STATUS_DEVICE_HARDWARE_ERROR,
          "H1MP_F_OFF_TARGETS_EXPLICIT_OFF_ABORTS_WHEN_OTG1_BOUND");
    CHECK(g_hw.pipe0_writes == pipe0Before, "H1MP_F_SINGLE_AND_OFF_ZERO_PIPE0_WRITES");

    Bc250OtgUnbind(g_dev.Otg, &g_dev.OtgActiveMask, 0u);
    st = PhxMultiTeardownAllPaths(&g_dev);
    CHECK(st == STATUS_DEVICE_HARDWARE_ERROR, "H1MP_F_TEARDOWN_ALL_ABORTS_WHEN_OTG1_BOUND");
    CHECK(g_test.log_count == logsBefore && g_dev.PhxExtFaultTeardownLogged == 0L,
          "H1MP_F_NO_FAULT_TOLERANCE_LOG");

    g_test.inject_teardown_override = FALSE;
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("H1MP_F");
}

/* ============================================================================
 * Scenario V1: Real VSync Isolation, HW-Bit Check, Partial-Enable Cleanup,
 * and Mid-Flight ControlInterrupt(FALSE) Reconcile Across All 5 Call Sites
 * ========================================================================== */

static void hook_disable_vsync_before_sync(void *Ctx)
{
    BC250_DEVICE *dev = (BC250_DEVICE *)Ctx;
    CHECK(PhoenixDcn314VsyncEnable(dev, FALSE) == STATUS_SUCCESS,
          "V1_HOOK_OS_CONTROL_INTERRUPT_FALSE_OK");
}

static void test_v1_vsync_isolation_and_reconcile(void)
{
    const ULONG otg0Gss = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS;
    const ULONG otg1Gss = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS + BC250_PHX_DCN314_OTG_STRIDE;
    const ULONG enBit = BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN;
    BC250_PHX_PATH_INFO edpInfo, extInfo;
    BC250_PATH_RESULT edpRes;
    D3DKMDT_VIDEO_SIGNAL_INFO sig;
    ULONG w = 0u, h = 0u;
    uint32_t gss0Before, gss1Before;
    unsigned fmode;
    NTSTATUS st;

    /* (a) Happy publish + teardown via real CommitExternalPath / TeardownExternalPath:
     * 0 writes to OTG0_GLOBAL_SYNC_STATUS and 0 Pipe 0 writes. */
    fixture_init();
    PhoenixDcn314HpdOpen(&g_dev);
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "V1_A_MODE_OK");
    g_hw.otg0_gss_writes = 0u;
    g_hw.pipe0_writes = 0u;
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(NT_SUCCESS(st) &&
          g_hw.otg0_gss_writes == 0u && g_hw.pipe0_writes == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == enBit &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == enBit &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 3ul &&
          g_kmd.Dcn314.VsyncArmed == 1L && g_dev.DcnVsyncArmed == 1L,
          "V1_A_HAPPY_PUBLISH_ZERO_OTG0_WRITES");

    st = PhoenixDcn314TeardownExternalPath(&g_dev);
    CHECK(NT_SUCCESS(st) &&
          g_hw.otg0_gss_writes == 0u && g_hw.pipe0_writes == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == enBit &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 1ul &&
          g_kmd.Dcn314.VsyncArmed == 1L && g_dev.DcnVsyncArmed == 1L,
          "V1_A_HAPPY_TEARDOWN_ZERO_OTG0_WRITES");

    /* (b) OTG0 VsyncArmedMask==1 but OTG0 HW bit lost (0): publish detects and restores OTG0 HW bit=1. */
    g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] = 0u;
    g_hw.otg0_gss_writes = 0u;
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(NT_SUCCESS(st) &&
          g_hw.otg0_gss_writes == 1u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == enBit &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == enBit &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 3ul,
          "V1_B_LOST_OTG0_HW_BIT_RESTORED");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants_ex("V1_AB", g_hw.pipe0_writes, 0);

    /* (c) OTG1 VSync fail on initial read, on write (mutating), and on readback during real
     * CommitExternalPath (publish) and real TeardownExternalPath: OTG0 stays armed with 0 writes. */
    for (fmode = 0u; fmode < 3u; ++fmode) {
        fixture_init();
        PhoenixDcn314HpdOpen(&g_dev);
        PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
        fixture_pump_hpd_work();
        CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "V1_C_PUB_MODE_OK");
        g_hw.otg0_gss_writes = 0u;
        g_hw.otg1_gss_reads = 0u;
        g_hw.otg1_gss_writes = 0u;
        g_hw.pipe0_writes = 0u;
        if (fmode == 0u) {
            g_hw.vsync_fail_read_reg = otg1Gss;
            g_hw.vsync_fail_read_nth = 1u;
        } else if (fmode == 1u) {
            g_hw.vsync_fail_write_reg = otg1Gss;
            g_hw.vsync_fail_write_nth = 1u;
            g_hw.vsync_fail_write_mutate = 1;
        } else {
            g_hw.vsync_fail_read_reg = otg1Gss;
            g_hw.vsync_fail_read_nth = 2u;
        }
        st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
        CHECK(!NT_SUCCESS(st) &&
              g_hw.otg0_gss_writes == 0u && g_hw.pipe0_writes == 0u &&
              (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == enBit &&
              (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
              g_dev.DisplayLifecycle.VsyncArmedMask == 1ul &&
              g_kmd.Dcn314.VsyncArmed == 1L && g_dev.DcnVsyncArmed == 1L,
              "V1_C_PUB_FAIL_OTG0_UNTOUCHED_OTG1_DISARMED");
        PhoenixDcn314HpdClose(&g_dev);
        fixture_check_invariants("V1_C_PUB");
    }

    for (fmode = 0u; fmode < 3u; ++fmode) {
        fixture_init();
        CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
              "V1_C_TD_SETUP");
        g_hw.otg0_gss_writes = 0u;
        g_hw.otg1_gss_reads = 0u;
        g_hw.otg1_gss_writes = 0u;
        g_hw.pipe0_writes = 0u;
        if (fmode == 0u) {
            g_hw.vsync_fail_read_reg = otg1Gss;
            g_hw.vsync_fail_read_nth = 1u;
        } else if (fmode == 1u) {
            g_hw.vsync_fail_write_reg = otg1Gss;
            g_hw.vsync_fail_write_nth = 1u;
        } else {
            g_hw.vsync_fail_read_reg = otg1Gss;
            g_hw.vsync_fail_read_nth = 2u;
        }
        st = PhoenixDcn314TeardownExternalPath(&g_dev);
        CHECK(!NT_SUCCESS(st) &&
              g_hw.otg0_gss_writes == 0u && g_hw.pipe0_writes == 0u &&
              (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == enBit &&
              (g_dev.DisplayLifecycle.VsyncArmedMask & 1ul) == 1ul &&
              g_kmd.Dcn314.VsyncArmed == 1L && g_dev.DcnVsyncArmed == 1L,
              "V1_C_TD_FAIL_OTG0_UNTOUCHED_AND_ARMED");
        PhoenixDcn314HpdClose(&g_dev);
        fixture_check_invariants("V1_C_TD");
    }

    /* (d1) OS ControlInterrupt(FALSE) BEFORE all 5 call sites: 0 VSync writes, both OTGs stay 0. */
    fixture_init();
    PhoenixDcn314HpdOpen(&g_dev);
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "V1_D1_MODE_OK");
    CHECK(PhoenixDcn314VsyncEnable(&g_dev, FALSE) == STATUS_SUCCESS && g_dev.DcnVsyncArmed == 0L,
          "V1_D1_DISABLE_VSYNC");
    gss0Before = g_hw.otg0_gss_writes;
    gss1Before = g_hw.otg1_gss_writes;

    /* Site 1: PhxDualKmdPublishPipe1Locked (via CommitExternalPath) */
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(NT_SUCCESS(st) &&
          g_hw.otg0_gss_writes == gss0Before && g_hw.otg1_gss_writes == gss1Before &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul && g_dev.DcnVsyncArmed == 0L,
          "V1_D1_PUBLISH_ZERO_VSYNC_WRITES_WHEN_OS_DISABLED");

    /* Site 3: PhxMultiDetachPanelOtg while OTG1 is active */
    st = PhxMultiDetachPanelOtg(&g_dev);
    CHECK(NT_SUCCESS(st) &&
          g_hw.otg0_gss_writes == gss0Before && g_hw.otg1_gss_writes == gss1Before &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul && g_dev.DcnVsyncArmed == 0L,
          "V1_D1_DETACH_PANEL_ZERO_VSYNC_WRITES_WHEN_OS_DISABLED");

    /* Site 4: PhxMultiPanelApplyVisibilityAndVsync (via PhxMultiCommitPanelPath with WasDetached=TRUE) */
    test_h1_fill_edp_and_ext_paths(&edpInfo, &extInfo);
    memset(&edpRes, 0, sizeof(edpRes));
    st = PhxMultiCommitPanelPath(&g_dev, &edpInfo, BC250_PATH_ACTIVE, &edpRes, FALSE);
    CHECK(NT_SUCCESS(st) &&
          g_hw.otg0_gss_writes == gss0Before && g_hw.otg1_gss_writes == gss1Before &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul && g_dev.DcnVsyncArmed == 0L,
          "V1_D1_FINISH_PANEL_ZERO_VSYNC_WRITES_WHEN_OS_DISABLED");

    /* Site 2 & Site 5: PhxDualKmdTeardownLocked + PhxInheritedOnSingleCommit */
    st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
    CHECK(NT_SUCCESS(st) &&
          g_hw.otg0_gss_writes == gss0Before && g_hw.otg1_gss_writes == gss1Before &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul && g_dev.DcnVsyncArmed == 0L,
          "V1_D1_TEARDOWN_AND_SINGLE_COMMIT_ZERO_VSYNC_WRITES_WHEN_OS_DISABLED");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants_ex("V1_D1", g_hw.pipe0_writes, 0);

    /* (d2) OS ControlInterrupt(FALSE) MID-FLIGHT (right before PhxDcnVsyncEnableSynchronized
     * acquires lock L, AFTER any outer unlocked DcnVsyncArmed check!) across ALL 5 real call sites:
     * PublishPipe1Locked, PhxMultiDetachPanelOtg, PhxMultiPanelApplyVisibilityAndVsync,
     * PhxDualKmdTeardownLocked, and PhxInheritedOnSingleCommit. */
    fixture_init();
    PhoenixDcn314HpdOpen(&g_dev);
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "V1_D2_MODE");

    /* d2.1: Mid-flight during PhxDualKmdPublishPipe1Locked (CommitExternalPath) */
    CHECK(g_dev.DcnVsyncArmed == 1L && g_dev.DisplayLifecycle.VsyncArmedMask == 1ul, "V1_D2_PUB_ARMED");
    g_hw.otg0_gss_writes = 0u;
    g_hw.otg1_gss_writes = 0u;
    g_test.on_before_vsync_sync = hook_disable_vsync_before_sync;
    g_test.on_before_vsync_sync_ctx = &g_dev;
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(NT_SUCCESS(st) &&
          g_test.on_before_vsync_sync == NULL &&
          g_hw.otg0_gss_writes == 1u && g_hw.otg1_gss_writes == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul && g_dev.DcnVsyncArmed == 0L,
          "V1_D2_MIDFLIGHT_PUBLISH_RESPECTS_OS_DISABLE");

    /* d2.2: Mid-flight during PhxMultiDetachPanelOtg (with OTG1 running!) */
    CHECK(NT_SUCCESS(PhoenixDcn314VsyncEnable(&g_dev, TRUE)) &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 3ul,
          "V1_D2_DETACH_ARMED");
    g_hw.otg0_gss_writes = 0u;
    g_hw.otg1_gss_writes = 0u;
    g_test.on_before_vsync_sync = hook_disable_vsync_before_sync;
    g_test.on_before_vsync_sync_ctx = &g_dev;
    st = PhxMultiDetachPanelOtg(&g_dev);
    CHECK(NT_SUCCESS(st) &&
          g_test.on_before_vsync_sync == NULL &&
          g_hw.otg0_gss_writes == 1u && g_hw.otg1_gss_writes == 1u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul && g_dev.DcnVsyncArmed == 0L,
          "V1_D2_MIDFLIGHT_DETACH_PANEL_RESPECTS_OS_DISABLE");

    /* d2.3: Mid-flight during PhxMultiPanelApplyVisibilityAndVsync (PhxMultiCommitPanelPath, WasDetached=TRUE) */
    CHECK(NT_SUCCESS(PhoenixDcn314VsyncEnable(&g_dev, TRUE)) &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 2ul,
          "V1_D2_PANEL_ARMED");
    test_h1_fill_edp_and_ext_paths(&edpInfo, &extInfo);
    memset(&edpRes, 0, sizeof(edpRes));
    g_hw.otg0_gss_writes = 0u;
    g_hw.otg1_gss_writes = 0u;
    g_test.on_before_vsync_sync = hook_disable_vsync_before_sync;
    g_test.on_before_vsync_sync_ctx = &g_dev;
    st = PhxMultiCommitPanelPath(&g_dev, &edpInfo, BC250_PATH_ACTIVE, &edpRes, FALSE);
    CHECK(NT_SUCCESS(st) &&
          g_test.on_before_vsync_sync == NULL &&
          g_hw.otg0_gss_writes == 1u && g_hw.otg1_gss_writes == 1u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul && g_dev.DcnVsyncArmed == 0L,
          "V1_D2_MIDFLIGHT_FINISH_PANEL_RESPECTS_OS_DISABLE");

    /* d2.4: Mid-flight during PhxDualKmdTeardownLocked (TeardownExternalPath) */
    CHECK(NT_SUCCESS(PhoenixDcn314VsyncEnable(&g_dev, TRUE)) &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 3ul,
          "V1_D2_TD_ARMED");
    g_hw.otg0_gss_writes = 0u;
    g_hw.otg1_gss_writes = 0u;
    g_test.on_before_vsync_sync = hook_disable_vsync_before_sync;
    g_test.on_before_vsync_sync_ctx = &g_dev;
    st = PhoenixDcn314TeardownExternalPath(&g_dev);
    CHECK(NT_SUCCESS(st) &&
          g_test.on_before_vsync_sync == NULL &&
          g_hw.otg0_gss_writes == 1u && g_hw.otg1_gss_writes == 1u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul && g_dev.DcnVsyncArmed == 0L,
          "V1_D2_MIDFLIGHT_TEARDOWN_RESPECTS_OS_DISABLE");

    /* d2.5: Mid-flight during PhxInheritedOnSingleCommit (after detaching panel OTG0 while Pipe 1 runs) */
    CHECK(NT_SUCCESS(PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL)),
          "V1_D2_SINGLE_SETUP_EXT");
    CHECK(NT_SUCCESS(PhxMultiDetachPanelOtg(&g_dev)) && !Bc250OtgIsBound(&g_dev.Otg[0]),
          "V1_D2_SINGLE_DETACH_OTG0");
    CHECK(NT_SUCCESS(PhoenixDcn314TeardownExternalPath(&g_dev)) && !Bc250OtgIsBound(&g_dev.Otg[1]),
          "V1_D2_SINGLE_TD_EXT");
    /* Re-arm OTG0? No: OTG0 is detached, so re-enable Pipe 1 and arm VSync on OTG1, then tear down Pipe 1
     * first so only PhxInheritedOnSingleCommit's own reconcile hits the hook! */
    g_dev.DcnVsyncArmed = 1L;
    g_dev.DisplayLifecycle.VsyncArmedMask = 1ul;
    g_kmd.Dcn314.VsyncArmed = 1L;
    g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] = enBit;
    g_hw.otg0_gss_writes = 0u;
    g_hw.otg1_gss_writes = 0u;
    g_test.on_before_vsync_sync = hook_disable_vsync_before_sync;
    g_test.on_before_vsync_sync_ctx = &g_dev;
    st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
    CHECK(NT_SUCCESS(st) &&
          g_test.on_before_vsync_sync == NULL &&
          g_hw.otg0_gss_writes == 1u && g_hw.otg1_gss_writes == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul && g_dev.DcnVsyncArmed == 0L,
          "V1_D2_MIDFLIGHT_SINGLE_COMMIT_RESPECTS_OS_DISABLE");

    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants_ex("V1_D2", g_hw.pipe0_writes, 0);
}

/* ============================================================================
 * Scenario BIND: a refused OTG bind must stop the publication. The route still
 * carries the previous target, so starting it or reporting success would put
 * the wrong source on the external display.
 * ========================================================================== */

static void test_pipe1_publish_stops_on_a_refused_bind(void)
{
    D3DKMDT_VIDEO_SIGNAL_INFO sig;
    ULONG w = 0u, h = 0u;
    ULONG runCallsBefore;
    NTSTATUS st;

    fixture_init();
    PhoenixDcn314HpdOpen(&g_dev);
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "BIND_MODE_OK");

    g_test.fail_otg_bind_stopped = STATUS_UNSUCCESSFUL;
    runCallsBefore = g_test.otg_set_running_calls;
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(!NT_SUCCESS(st) &&
          g_test.otg_set_running_calls == runCallsBefore &&
          !Bc250OtgIsBound(&g_dev.Otg[1]) &&
          g_dev.Modeset.InheritedCommitCalls == 0L,
          "BIND_REFUSED_PUBLISHES_NOTHING");

    /* The same commit with the bind working publishes as before, so the refusal is the only difference. */
    g_test.fail_otg_bind_stopped = STATUS_SUCCESS;
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(NT_SUCCESS(st) &&
          g_test.otg_set_running_calls > runCallsBefore &&
          Bc250OtgIsBound(&g_dev.Otg[1]) &&
          g_dev.Otg[1].TargetId == BC250_DISPLAY_FIRST_UID + 1u,
          "BIND_ACCEPTED_PUBLISHES");
    PhoenixDcn314HpdClose(&g_dev);

    /* The panel path of the multi-path commit answers the same way: a refused rebind of OTG 0 stops before the
     * route is started and before the source dimensions are published. */
    {
        BC250_PHX_PATH_INFO edpInfo, extInfo;
        BC250_PATH_RESULT edpRes;

        fixture_init();
        Bc250OtgUnbind(g_dev.Otg, &g_dev.OtgActiveMask, 0u);
        test_h1_fill_edp_and_ext_paths(&edpInfo, &extInfo);
        memset(&edpRes, 0, sizeof(edpRes));
        g_test.source_mode_w[0] = 0u;
        runCallsBefore = g_test.otg_set_running_calls;
        g_test.fail_otg_bind_stopped = STATUS_UNSUCCESSFUL;
        st = PhxMultiCommitPanelPath(&g_dev, &edpInfo, BC250_PATH_ACTIVE, &edpRes, FALSE);
        CHECK(!NT_SUCCESS(st) &&
              g_test.otg_set_running_calls == runCallsBefore &&
              g_test.source_mode_w[0] == 0u &&
              !Bc250OtgIsBound(&g_dev.Otg[0]) &&
              edpRes.Outcome == BC250_PATH_INCOMPLETE,
              "BIND_REFUSED_PANEL_PATH_PUBLISHES_NOTHING");

        /* And the single-screen return, which starts OTG 0 right after the same bind. */
        g_test.fail_otg_bind_stopped = STATUS_UNSUCCESSFUL;
        g_test.source_mode_w[0] = 0u;
        runCallsBefore = g_test.otg_set_running_calls;
        st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
        CHECK(!NT_SUCCESS(st) &&
              g_test.otg_set_running_calls == runCallsBefore &&
              g_test.source_mode_w[0] == 0u,
              "BIND_REFUSED_SINGLE_COMMIT_PUBLISHES_NOTHING");
        g_test.fail_otg_bind_stopped = STATUS_SUCCESS;
    }
}

/* ============================================================================
 * Scenario VISR: the two answers of the DCN 3.1.4 VSync ISR. "Handled" belongs
 * to the hardware acknowledgment, the DPC request to the generation token. The
 * interrupt line is shared, so an event this driver dismissed must never be
 * answered as somebody else's.
 * ========================================================================== */

static void test_vsync_isr_answers_handled_without_a_token(void)
{
    const ULONG otg0Gss = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS;
    const ULONG occurred = BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_OCCURRED;
    const ULONG enBit = BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN;
    const ULONG clearBit = BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_EVENT_CLEAR;
    uint32_t writesBefore;
    ULONG dpcBefore;

    fixture_init();
    Bc250OtgSetRunning(g_dev.Otg, 0u, TRUE);
    g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] = enBit;

    /* (a) An armed OTG with an accepted token: handled, one acknowledgment write, one DPC request. */
    g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] = enBit | occurred;
    writesBefore = g_hw.otg0_gss_writes;
    dpcBefore = g_test.queue_dpc_calls;
    CHECK(PhoenixDcn314VsyncInterrupt(&g_dev) &&
          g_hw.otg0_gss_writes == writesBefore + 1u &&
          g_test.queue_dpc_calls == dpcBefore + 1u &&
          g_dev.DcnVsyncTicks == 1L && g_dev.DcnVsyncAckNoToken == 0L &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & clearBit) == clearBit,
          "VISR_A_ACCEPTED_TOKEN_REPORTS");

    /* (b) The same event with the token refused, which is what a route change leaves behind. The event is
     * dismissed in hardware all the same, so the answer stays "handled" and only the DPC is suppressed. */
    Bc250OtgMarkInvalidationPending(g_dev.Otg, 0u);
    g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] = enBit | occurred;
    writesBefore = g_hw.otg0_gss_writes;
    dpcBefore = g_test.queue_dpc_calls;
    CHECK(PhoenixDcn314VsyncInterrupt(&g_dev) &&
          g_hw.otg0_gss_writes == writesBefore + 1u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & clearBit) == clearBit &&
          g_test.queue_dpc_calls == dpcBefore &&
          g_dev.DcnVsyncAckNoToken == 1L && g_dev.DcnVsyncTicks == 1L &&
          g_dev.Otg[0].EpochInvalidationPending == 1L,
          "VISR_B_REFUSED_TOKEN_STILL_HANDLED");

    /* (c) No event of ours at all: not handled, nothing written, and the reason is counted. */
    g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] = enBit;
    writesBefore = g_hw.otg0_gss_writes;
    dpcBefore = g_test.queue_dpc_calls;
    g_dev.DcnVsyncNoEvent = 0L;
    CHECK(!PhoenixDcn314VsyncInterrupt(&g_dev) &&
          g_hw.otg0_gss_writes == writesBefore &&
          g_test.queue_dpc_calls == dpcBefore &&
          g_dev.DcnVsyncNoEvent == 1L,
          "VISR_C_NO_EVENT_NOT_HANDLED");

    /* (d) The acknowledgment write failed, so the event may still stand and claiming it would invite the same
     * interrupt without end. */
    g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] = enBit | occurred;
    g_hw.vsync_fail_write_reg = otg0Gss;
    g_hw.vsync_fail_write_nth = g_hw.otg0_gss_writes + 1u;
    dpcBefore = g_test.queue_dpc_calls;
    g_dev.DcnVsyncAckFailed = 0L;
    CHECK(!PhoenixDcn314VsyncInterrupt(&g_dev) &&
          g_test.queue_dpc_calls == dpcBefore &&
          g_dev.DcnVsyncAckFailed == 1L,
          "VISR_D_ACK_WRITE_FAILED_NOT_HANDLED");
    g_hw.vsync_fail_write_reg = 0u;
    g_hw.vsync_fail_write_nth = 0u;
}

/* ============================================================================
 * Scenario EXTD0: External D0 Retry Reset on Unplug/Replug & 2->1->2
 * While Preserving Explicit OS PowerDeviceD3
 * ========================================================================== */

static void test_external_d0_retry_reset(void)
{
    D3DKMDT_VIDEO_SIGNAL_INFO sig;
    ULONG w = 0u, h = 0u;
    BOOLEAN wrote = FALSE;
    NTSTATUS st;

    /* (a) Exhausted ExtD0RetryState==2 (driver-rolled-back DPMS) -> unplug + replug
     * without new OS D0 -> clears ExtD0RetryState=0, restores DPMS1=1, Pipe 1 unblanks cleanly. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "EXTD0_A_SETUP_ACTIVE_PIPE1");
    g_kmd.Dcn314.ExtD0RetryState = 2L;
    g_kmd.Dcn314.ExtD0LastError = (ULONG)STATUS_DEVICE_HARDWARE_ERROR;
#ifdef PHX_TEST_EXPECT_RED
    g_kmd.Dcn314.ExtDpmsRolledBackByDriver = TRUE;
#endif
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 1ul, 0);

    /* Unplug via HPD (sense == 0) */
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] = 0u;
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_IDLE &&
          g_kmd.Dcn314.ExtD0RetryState == 0L &&
          g_kmd.Dcn314.ExtD0LastError == (ULONG)STATUS_SUCCESS &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) == 0,
          "EXTD0_A_UNPLUG_CLEARS_EXHAUSTED_RETRY_AND_RESTORES_DRIVER_DPMS");

    /* Replug via HPD (sense == 1) and commit without any new OS D0 */
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] =
        BC250_PHX_DCN314_HPD_SENSE_MASK | BC250_PHX_DCN314_HPD_SENSE_DELAYED_MASK;
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "EXTD0_A_REPLUG_MODE");
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(NT_SUCCESS(st) && g_kmd.Dcn314.ExtPipe.ExplicitBlanked == 0u,
          "EXTD0_A_REPLUG_COMMIT_CLEARS_EXPLICIT_BLANK");
    wrote = FALSE;
    st = fixture_inject_dirql_flip(KMD_STATIC_PRIMARY_ADDR, w * 4u, &wrote);
    CHECK(NT_SUCCESS(st) && wrote &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) == 0u &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) == 0 &&
          g_kmd.Dcn314.ExtD0RetryState == 0L,
          "EXTD0_A_REPLUG_PIPE1_UNBLANKS_CLEANLY");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("EXTD0_A");

    /* (b) Exhausted ExtD0RetryState==2 (driver-rolled-back DPMS) -> 2->1->2 without unplug or new OS D0 ->
     * clears ExtD0RetryState=0, restores DPMS1=1, Pipe 1 unblanks cleanly. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "EXTD0_B_SETUP_ACTIVE_PIPE1");
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "EXTD0_B_MODE");
    g_kmd.Dcn314.ExtD0RetryState = 2L;
    g_kmd.Dcn314.ExtD0LastError = (ULONG)STATUS_DEVICE_HARDWARE_ERROR;
#ifdef PHX_TEST_EXPECT_RED
    g_kmd.Dcn314.ExtDpmsRolledBackByDriver = TRUE;
#endif
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 1ul, 0);

    st = PhoenixDcn314TeardownExternalPath(&g_dev);
    CHECK(NT_SUCCESS(st) &&
          g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_CONNECTED &&
          g_kmd.Dcn314.ExtD0RetryState == 0L &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) == 0,
          "EXTD0_B_2TO1_CLEARS_EXHAUSTED_RETRY_AND_RESTORES_DRIVER_DPMS");
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(NT_SUCCESS(st) && g_kmd.Dcn314.ExtPipe.ExplicitBlanked == 0u,
          "EXTD0_B_1TO2_COMMIT_CLEARS_EXPLICIT_BLANK");
    wrote = FALSE;
    st = fixture_inject_dirql_flip(KMD_STATIC_PRIMARY_ADDR, w * 4u, &wrote);
    CHECK(NT_SUCCESS(st) && wrote &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) == 0u &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) == 0,
          "EXTD0_B_1TO2_PIPE1_UNBLANKS_CLEANLY");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("EXTD0_B");

    /* (c) Explicit OS PowerDeviceD3 (ExtD0RetryState == 0, DPMS1 == 0) ->
     * unplug + replug AND 2->1->2 MUST preserve DPMS1 == 0 and keep Pipe 1 blanked even after flip! */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "EXTD0_C_SETUP_ACTIVE_PIPE1");
    g_kmd.Dcn314.ExtD0RetryState = 0L;
#ifdef PHX_TEST_EXPECT_RED
    g_kmd.Dcn314.ExtDpmsRolledBackByDriver = FALSE;
#endif
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 1ul, 0);

    /* Unplug + replug */
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] = 0u;
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0 &&
          g_kmd.Dcn314.ExtD0RetryState == 0L,
          "EXTD0_C_UNPLUG_PRESERVES_EXPLICIT_OS_D3");
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] =
        BC250_PHX_DCN314_HPD_SENSE_MASK | BC250_PHX_DCN314_HPD_SENSE_DELAYED_MASK;
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "EXTD0_C_REPLUG_MODE");
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    wrote = FALSE;
    CHECK(NT_SUCCESS(st) && NT_SUCCESS(fixture_inject_dirql_flip(KMD_STATIC_PRIMARY_ADDR, w * 4u, &wrote)) &&
          wrote && g_kmd.Dcn314.ExtPipe.ExplicitBlanked == 1u &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0 &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u,
          "EXTD0_C_REPLUG_KEEPS_EXPLICIT_OS_D3_BLANKED");

    /* Also verify 2->1->2 preserves explicit OS D3 */
    CHECK(NT_SUCCESS(PhoenixDcn314TeardownExternalPath(&g_dev)) &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0,
          "EXTD0_C_2TO1_PRESERVES_EXPLICIT_OS_D3");
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    wrote = FALSE;
    CHECK(NT_SUCCESS(st) && NT_SUCCESS(fixture_inject_dirql_flip(KMD_STATIC_PRIMARY_ADDR, w * 4u, &wrote)) &&
          wrote && g_kmd.Dcn314.ExtPipe.ExplicitBlanked == 1u &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0 &&
          (hw_read_hubp1_cntl() & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u,
          "EXTD0_C_1TO2_KEEPS_EXPLICIT_OS_D3_BLANKED");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("EXTD0_C");
}

/* ============================================================================
 * Scenario V2 & HPD Races: OS VSync Intent Across D3 / Empty Topology,
 * Atomic TargetDpmsOffMask, and ExtPipeLock Serialization vs HPD / FAULT
 * ========================================================================== */

static void fixture_t0_dpms_suspend(void)
{
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 0ul, 0);
#ifdef PHX_TEST_HAS_OS_VSYNC_WANTED
    (void)PhxDcnChangeVsync(&g_dev, FALSE, TRUE);
#else
    (void)PhxDcnChangeVsync(&g_dev, FALSE, TRUE, FALSE);
#endif
}

static void fixture_t0_dpms_resume(void)
{
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 0ul, 1);
#ifdef PHX_TEST_HAS_OS_VSYNC_WANTED
    (void)PhxDcnChangeVsync(&g_dev, TRUE, TRUE);
#else
    if (g_kmd.Dcn314.MonitorSavedVsyncArmed) {
        if (NT_SUCCESS(PhxDcnChangeVsync(&g_dev, TRUE, TRUE, FALSE))) {
            g_kmd.Dcn314.MonitorSavedVsyncArmed = FALSE;
        }
    }
#endif
}

static void hook_t0_dpms_off_during_hpd(void *ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 0ul, 0);
}

static void hook_t1_os_d3_after_hpd_unlock(void *ctx)
{
    UNREFERENCED_PARAMETER(ctx);
#ifdef PHX_TEST_HAS_EXT_POWER_STEP
    {
        BOOLEAN queued = FALSE;
        (void)PhoenixDcn314ApplyExternalPowerState(&g_dev, FALSE, TRUE, &queued);
    }
#else
    g_kmd.Dcn314.ExtD0RetryState = 0L;
    g_kmd.Dcn314.ExtDpmsRolledBackByDriver = FALSE;
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 1ul, 0);
#endif
}

static void test_vsync_os_intent_and_hpd_races(void)
{
    const ULONG otg0Gss = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS;
    const ULONG otg1Gss = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS + BC250_PHX_DCN314_OTG_STRIDE;
    const ULONG enBit = BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN;
    D3DKMDT_VIDEO_SIGNAL_INFO sig;
    BC250_PHX_PATH_INFO edpInfo, extInfo;
    BC250_PATH_RESULT edpRes;
    ULONG w = 0u, h = 0u;
    ULONG gss0Before, gss1Before, acqBefore;
    NTSTATUS st;

    /* 1. Real-multipath Case A1: Single-monitor eDP -> T0 D3 -> HPD plug & CommitExternalPath -> T0 D0. */
    fixture_init();
    CHECK(PhoenixDcn314VsyncEnable(&g_dev, TRUE) == STATUS_SUCCESS &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == enBit &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 1ul &&
          g_dev.DcnVsyncArmed == 1L,
          "V2_A1_INIT_SINGLE_VSYNC_ON");
    fixture_t0_dpms_suspend();
    CHECK((g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul &&
          g_dev.DcnVsyncArmed == 0L,
          "V2_A1_T0_D3_DISARMS_OTG0");

    /* Plug and commit external monitor while T0 is in D3. */
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "V2_A1_EXT_MODE");
    gss0Before = g_hw.otg0_gss_writes;
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(NT_SUCCESS(st) &&
          g_hw.otg0_gss_writes == gss0Before &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == enBit &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 2ul &&
          g_dev.DcnVsyncArmed == 1L,
          "V2_A1_EXT_COMMIT_IN_T0_D3_ARMS_OTG1_ZERO_OTG0_WRITES");

    /* Wake T0 to D0: arms OTG0 without writing OTG1. */
    gss1Before = g_hw.otg1_gss_writes;
    fixture_t0_dpms_resume();
    CHECK(g_hw.otg1_gss_writes == gss1Before &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == enBit &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == enBit &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 3ul &&
          g_kmd.Dcn314.VsyncArmed == 1L && g_dev.DcnVsyncArmed == 1L,
          "V2_A1_T0_D0_ARMS_OTG0_AND_KEEPS_OTG1_ARMED");

    /* Case A2: 2-monitor -> T0 D3 -> HPD unplug -> HPD replug & commit (still in T0 D3) -> OTG1 armed. */
    fixture_t0_dpms_suspend();
    CHECK(g_dev.DisplayLifecycle.VsyncArmedMask == 2ul, "V2_A2_T0_D3_KEEPS_OTG1");
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] = 0u;
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_IDLE &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul &&
          g_dev.DcnVsyncArmed == 0L,
          "V2_A2_UNPLUG_IN_T0_D3_DISARMS_OTG1");
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] =
        BC250_PHX_DCN314_HPD_SENSE_MASK | BC250_PHX_DCN314_HPD_SENSE_DELAYED_MASK;
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "V2_A2_REPLUG_MODE");
    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(NT_SUCCESS(st) &&
          (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == enBit &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 2ul &&
          g_dev.DcnVsyncArmed == 1L,
          "V2_A2_REPLUG_COMMIT_IN_T0_D3_REARMS_OTG1");

    /* OS ControlInterrupt(FALSE) in D3: subsequent T0 D0 performs 0 VSync HW writes. */
    CHECK(PhoenixDcn314VsyncEnable(&g_dev, FALSE) == STATUS_SUCCESS &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul,
          "V2_A3_OS_DISABLE_IN_D3");
    gss0Before = g_hw.otg0_gss_writes;
    gss1Before = g_hw.otg1_gss_writes;
    fixture_t0_dpms_resume();
    CHECK(g_hw.otg0_gss_writes == gss0Before && g_hw.otg1_gss_writes == gss1Before &&
          g_dev.DisplayLifecycle.VsyncArmedMask == 0ul && g_dev.DcnVsyncArmed == 0L,
          "V2_A3_T0_D0_ZERO_WRITES_AFTER_OS_DISABLE");
    PhoenixDcn314HpdClose(&g_dev);
    CHECK(g_hw.pipe0_writes - g_test.pipe0_writes_before == g_hw.otg0_gss_writes,
          "V2_A_ZERO_NON_VSYNC_PIPE0_WRITES");
    fixture_check_invariants_ex("V2_A", g_hw.pipe0_writes, 0);

    /* 2. Real-multipath Case B: Active eDP -> PhxMultiHandleEmptyTopology -> PhxInheritedOnSingleCommit
     * & PhxMultiCommitPanelPath (both with OS VSync ON and after OS ControlInterrupt(FALSE) while detached). */
    {
        unsigned mode;
        for (mode = 0u; mode < 2u; ++mode) {
            BC250_PHX_VIDPN_REQ emptyReq;
            BOOLEAN supported = FALSE;

            fixture_init();
            CHECK(PhoenixDcn314VsyncEnable(&g_dev, TRUE) == STATUS_SUCCESS &&
                  (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == enBit,
                  "V2_B_INIT_VSYNC_ON");

            memset(&emptyReq, 0, sizeof(emptyReq));
            emptyReq.Commit = TRUE;
            st = PhxMultiHandleEmptyTopology(&g_dev, &emptyReq, &supported);
            CHECK(NT_SUCCESS(st) && supported &&
                  !Bc250OtgIsBound(&g_dev.Otg[0]) &&
                  (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == 0u &&
                  g_dev.DisplayLifecycle.VsyncArmedMask == 0ul &&
                  g_dev.DcnVsyncArmed == 0L,
                  "V2_B_EMPTY_TOPOLOGY_DISARMS_OTG0");

            if (mode == 1u) {
                CHECK(PhoenixDcn314VsyncEnable(&g_dev, FALSE) == STATUS_SUCCESS,
                      "V2_B_OS_DISABLE_WHILE_DETACHED");
            }

            gss0Before = g_hw.otg0_gss_writes;
            if (mode == 0u) {
                st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
            } else {
                test_h1_fill_edp_and_ext_paths(&edpInfo, &extInfo);
                memset(&edpRes, 0, sizeof(edpRes));
                st = PhxMultiCommitPanelPath(&g_dev, &edpInfo, BC250_PATH_ACTIVE, &edpRes, FALSE);
            }
            CHECK(NT_SUCCESS(st) &&
                  (g_hw.bar5[KMD_SEG2_BASE_DW + otg0Gss] & enBit) == (mode == 0u ? enBit : 0u) &&
                  g_hw.otg0_gss_writes == gss0Before + (mode == 0u ? 1u : 0u) &&
                  g_dev.DisplayLifecycle.VsyncArmedMask == (mode == 0u ? 1ul : 0ul) &&
                  g_dev.DcnVsyncArmed == (mode == 0u ? 1L : 0L),
                  "V2_B_RECOMMIT_RESTORES_OR_SKIPS_PER_OS_INTENT");
            PhoenixDcn314HpdClose(&g_dev);
            fixture_check_invariants_ex("V2_B", g_hw.pipe0_writes, 0);
        }
    }

    /* 3. Deterministic HPD Race Windows & ExtPipeLock Serialization. */
    /* 3A. HPD unplug (ResetExternalD0Retry clearing bit 1) concurrent with Target 0 D3 (setting bit 0):
     * Target 0 bit 0 must never be lost (atomic TargetDpmsOffMask). */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "HPD_RACE_3A_SETUP");
    gss0Before = g_hw.otg0_gss_writes;
    g_kmd.Dcn314.ExtD0RetryState = 1L;
#ifdef PHX_TEST_EXPECT_RED
    g_kmd.Dcn314.ExtDpmsRolledBackByDriver = TRUE;
#endif
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 1ul, 0);
    g_test.on_after_section = hook_t0_dpms_off_during_hpd;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] = 0u;
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_IDLE &&
          g_kmd.Dcn314.ExtD0RetryState == 0L &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 0ul) != 0 &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) == 0 &&
          g_hw.pipe0_writes - g_test.pipe0_writes_before == g_hw.otg0_gss_writes - gss0Before,
          "HPD_RACE_3A_ATOMIC_DPMS_PRESERVES_T0_D3_WHILE_RESTORING_T1");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants_ex("HPD_RACE_3A", g_hw.pipe0_writes, 0);

    /* 3B. HPD unplug vs explicit OS Target 1 D3 serialized under ExtPipeLock:
     * in BOTH orderings (D3 before unplug and D3 after unplug), explicit OS D3 stays DPMS1=0. */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "HPD_RACE_3B_SETUP_1");
    g_kmd.Dcn314.ExtD0RetryState = 1L;
#ifdef PHX_TEST_EXPECT_RED
    g_kmd.Dcn314.ExtDpmsRolledBackByDriver = TRUE;
#endif
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 1ul, 0);
    acqBefore = g_test.ext_lock_acquires;
#ifdef PHX_TEST_HAS_EXT_POWER_STEP
    {
        BOOLEAN queued = FALSE;
        st = PhoenixDcn314ApplyExternalPowerState(&g_dev, FALSE, TRUE, &queued);
        CHECK(NT_SUCCESS(st) && !queued &&
              g_test.ext_lock_acquires == acqBefore + 1u &&
              g_test.ext_lock_depth == 0u,
              "HPD_RACE_3B_APPLY_EXT_POWER_SERIALIZES_UNDER_EXT_LOCK");
    }
#else
    (void)acqBefore;
    CHECK(0, "HPD_RACE_3B_APPLY_EXT_POWER_SERIALIZES_UNDER_EXT_LOCK");
#endif
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] = 0u;
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_IDLE &&
          g_kmd.Dcn314.ExtD0RetryState == 0L &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0,
          "HPD_RACE_3B_ORDER1_UNPLUG_PRESERVES_EXPLICIT_T1_D3");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("HPD_RACE_3B1");

    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "HPD_RACE_3B_SETUP_2");
    g_kmd.Dcn314.ExtD0RetryState = 1L;
#ifdef PHX_TEST_EXPECT_RED
    g_kmd.Dcn314.ExtDpmsRolledBackByDriver = TRUE;
#endif
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 1ul, 0);
    g_test.on_ext_lock_release = hook_t1_os_d3_after_hpd_unlock;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] = 0u;
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_IDLE &&
          g_kmd.Dcn314.ExtD0RetryState == 0L &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0,
          "HPD_RACE_3B_ORDER2_T1_D3_AFTER_UNPLUG_WINS");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("HPD_RACE_3B2");

    /* 3C. FAULT teardown (OnOtgStop timeout) clears ExtD0RetryState WITHOUT restoring DPMS1=1,
     * and ExternalD0RetryStep under ExtPipeLock distinguishes IDLE, FAULT, and mid-sleep cancel! */
    fixture_init();
    CHECK(fixture_bringup_active_pipe1_with_static_desktop(KMD_STATIC_PRIMARY_ADDR),
          "HPD_RACE_3C_SETUP");
    g_kmd.Dcn314.ExtD0RetryState = 1L;
#ifdef PHX_TEST_EXPECT_RED
    g_kmd.Dcn314.ExtDpmsRolledBackByDriver = TRUE;
#endif
    Bc250DisplayTargetSetDpms(&g_dev.DisplayLifecycle, 1ul, 0);
    g_hw.fail_otg1_stop_stuck = 1;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS +
              2u * BC250_PHX_DCN314_HPD_STRIDE] = 0u;
    PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
    fixture_pump_hpd_work();
    CHECK(g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_FAULT &&
          g_kmd.Dcn314.ExtD0RetryState == 0L &&
          Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0,
          "HPD_RACE_3C_FAULT_TEARDOWN_KEEPS_DPMS1_OFF");

#ifdef PHX_TEST_HAS_EXT_POWER_STEP
    {
        NTSTATUS stepSt = STATUS_SUCCESS;
        PHX_EXT_D0_RETRY_STEP step;
        ULONG hubpWritesBefore;

        g_kmd.Dcn314.ExtD0RetryState = 1L;
        hubpWritesBefore = g_test.hubp1_cntl_writes_inside_section;
        acqBefore = g_test.ext_lock_acquires;
        step = PhoenixDcn314ExternalD0RetryStep(&g_dev, FALSE, &stepSt);
        CHECK(step == PhxExtD0StepFault &&
              g_test.ext_lock_acquires == acqBefore + 1u &&
              g_test.ext_lock_depth == 0u &&
              g_kmd.Dcn314.ExtD0RetryState == 2L &&
              Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0 &&
              g_test.hubp1_cntl_writes_inside_section == hubpWritesBefore,
              "HPD_RACE_3C_STEP_FAULT_MOVES_TO_2_ZERO_MMIO");

        g_kmd.Dcn314.ExtD0RetryState = 0L;
        step = PhoenixDcn314ExternalD0RetryStep(&g_dev, TRUE, &stepSt);
        CHECK(step == PhxExtD0StepIdle &&
              g_kmd.Dcn314.ExtD0RetryState == 0L &&
              Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0 &&
              g_test.hubp1_cntl_writes_inside_section == hubpWritesBefore,
              "HPD_RACE_3C_STEP_CANCELED_NEVER_ENTERS_2L");

        g_kmd.Dcn314.ExtPipe.State = PHX_EXT_STATE_IDLE;
        g_kmd.Dcn314.ExtD0RetryState = 1L;
        step = PhoenixDcn314ExternalD0RetryStep(&g_dev, FALSE, &stepSt);
        CHECK(step == PhxExtD0StepNotActive &&
              g_kmd.Dcn314.ExtD0RetryState == 0L &&
              Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0 &&
              g_test.hubp1_cntl_writes_inside_section == hubpWritesBefore,
              "HPD_RACE_3C_STEP_IDLE_RETURNS_NOT_ACTIVE_DPMS1_UNTOUCHED");
    }
#else
    CHECK(0, "HPD_RACE_3C_STEP_FAULT_MOVES_TO_2_ZERO_MMIO");
    CHECK(0, "HPD_RACE_3C_STEP_CANCELED_NEVER_ENTERS_2L");
    CHECK(0, "HPD_RACE_3C_STEP_IDLE_RETURNS_NOT_ACTIVE_DPMS1_UNTOUCHED");
#endif
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("HPD_RACE_3C");

    /* 4. Real-multipath 6-step compound sequence:
     * eDP active (VSync ON) -> EmptyTopology -> T0 D3 -> HPD plug & CommitExternal ->
     * T1 D3 -> T0 D0 -> T1 D0 -> VSync OFF -> EmptyTopology -> SingleCommit. */
    fixture_init();
    PhoenixDcn314HpdOpen(&g_dev);
    CHECK(PhoenixDcn314VsyncEnable(&g_dev, TRUE) == STATUS_SUCCESS, "V2_SEQ_INIT_VSYNC");
    {
        BC250_PHX_VIDPN_REQ emptyReq;
        BOOLEAN supported = FALSE;
        memset(&emptyReq, 0, sizeof(emptyReq));
        emptyReq.Commit = TRUE;
        st = PhxMultiHandleEmptyTopology(&g_dev, &emptyReq, &supported);
        CHECK(NT_SUCCESS(st) && supported && g_dev.DisplayLifecycle.VsyncArmedMask == 0ul,
              "V2_SEQ_1_EMPTY_DISARMS");
        fixture_t0_dpms_suspend();
        CHECK(g_dev.DisplayLifecycle.VsyncArmedMask == 0ul &&
              Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 0ul) != 0,
              "V2_SEQ_2_T0_D3_WHILE_EMPTY");
        PhoenixDcn314QueueHpdWork(&g_dev, (1ul << 2u), 0ul);
        fixture_pump_hpd_work();
        CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "V2_SEQ_3_MODE");
        st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
        CHECK(NT_SUCCESS(st) && g_dev.DisplayLifecycle.VsyncArmedMask == 2ul &&
              (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == enBit,
              "V2_SEQ_3_EXT_COMMIT_ARMS_OTG1");
#ifdef PHX_TEST_HAS_EXT_POWER_STEP
        {
            BOOLEAN queued = FALSE;
            CHECK(NT_SUCCESS(PhoenixDcn314ApplyExternalPowerState(&g_dev, FALSE, TRUE, &queued)) && !queued,
                  "V2_SEQ_4_T1_D3_APPLY");
            CHECK(NT_SUCCESS(PhoenixDcn314VsyncReconcile(&g_dev)) &&
                  g_dev.DisplayLifecycle.VsyncArmedMask == 0ul &&
                  (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == 0u,
                  "V2_SEQ_4_T1_D3_DISARMS_OTG1");
            fixture_t0_dpms_resume();
            CHECK(g_dev.DisplayLifecycle.VsyncArmedMask == 0ul &&
                  Bc250DisplayTargetIsDpmsOff(&g_dev.DisplayLifecycle, 1ul) != 0,
                  "V2_SEQ_5_T0_D0_WHILE_DETACHED_PRESERVES_T1_D3");
            CHECK(NT_SUCCESS(PhoenixDcn314ApplyExternalPowerState(&g_dev, TRUE, FALSE, &queued)) && !queued,
                  "V2_SEQ_6_T1_D0_APPLY");
            CHECK(NT_SUCCESS(PhoenixDcn314VsyncReconcile(&g_dev)) &&
                  g_dev.DisplayLifecycle.VsyncArmedMask == 2ul &&
                  (g_hw.bar5[KMD_SEG2_BASE_DW + otg1Gss] & enBit) == enBit,
                  "V2_SEQ_6_T1_D0_REARMS_OTG1");
        }
#else
        CHECK(0, "V2_SEQ_4_T1_D3_APPLY");
#endif
        CHECK(PhoenixDcn314VsyncEnable(&g_dev, FALSE) == STATUS_SUCCESS &&
              g_dev.DisplayLifecycle.VsyncArmedMask == 0ul,
              "V2_SEQ_7_VSYNC_OFF");
        gss0Before = g_hw.otg0_gss_writes;
        gss1Before = g_hw.otg1_gss_writes;
        st = PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u);
        CHECK(NT_SUCCESS(st) &&
              g_hw.otg0_gss_writes == gss0Before && g_hw.otg1_gss_writes == gss1Before &&
              g_dev.DisplayLifecycle.VsyncArmedMask == 0ul,
              "V2_SEQ_8_SINGLE_COMMIT_ZERO_VSYNC_WRITES_WHEN_OFF");
    }
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants_ex("V2_SEQ", g_hw.pipe0_writes, 0);
}

static void test_dmub_ready_gate_refuses_unready(void)
{
    PHX_DUAL_KMD_CTX dual;
    PHX_DMUB_RING_CTX rctx;
    NagiPhxDmubInboxIo io;
    NagiPhxDmubInbox1 ring;
    NagiPhxDmubQueryDpAltReply rep;
    uint32_t readsBefore;

    fixture_init();
    dual.Device = &g_dev;
    dual.Kmd = &g_kmd;
    dual.Dcn = &g_kmd.Dcn314;

    /* Even when HW DMCUB_CNTL.ENABLE=1, SCRATCH0=0x3, and CW4/INBOX1 are valid,
     * DmubReady == FALSE MUST fail closed before touching CW4 or INBOX1 or mapping VRAM. */
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_CNTL] = NAGI_PHX_DMCUB_CNTL_ENABLE_MASK;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DMCUB_SCRATCH0] = 0x3u;
    g_kmd.Dcn314.DmubReady = FALSE;
    readsBefore = g_hw.dmub_alt_cmds;
    CHECK(!PhxDmubOpenInbox1(&dual, &rctx, &io, &ring) &&
          rctx.RingCpu == NULL && rctx.RingBytes == 0u &&
          g_test.mm_live_maps == 0u &&
          ring.initialized == 0u,
          "DMUB_READY_FALSE_REFUSES_INBOX1_EVEN_WITH_HW_SCRATCH0_3");
    CHECK(PhxDualKmdDmubQueryDpAlt(&dual, 1u, &rep) < 0 &&
          g_hw.dmub_alt_cmds == readsBefore &&
          g_test.mm_live_maps == 0u,
          "DMUB_READY_FALSE_BLOCKS_QUERY_DP_ALT");

    /* Positive control: once DmubReady == TRUE, PhxDmubOpenInbox1 succeeds cleanly. */
    g_kmd.Dcn314.DmubReady = TRUE;
    CHECK(PhxDmubOpenInbox1(&dual, &rctx, &io, &ring) &&
          rctx.RingCpu != NULL && ring.initialized == 1u,
          "DMUB_READY_TRUE_ALLOWS_INBOX1_OPEN");
    PhxDmubCloseInbox1(&rctx);
    CHECK(g_test.mm_live_maps == 0u, "DMUB_READY_TRUE_CLOSE_UNMAPS_CLEANLY");
}

/* ============================================================================
 * Entrypoint
 * ========================================================================== */

/* ============================================================================
 * The Refresh Step Inside the Inherited Commit
 *
 * The driver reaches PhoenixDcn314CommitRefreshMode from one place only: the
 * single inherited route of display_inherited_vidpn.h, between the mode-set
 * commit and the return to one screen. The case drives that route, never the
 * step on its own, so the result of a refused refresh stays pinned here.
 * ========================================================================== */

static void test_inherited_commit_refresh_step(void)
{
    const ULONG flags = BC250_PATH_ACTIVE | BC250_PATH_PRESERVE_INHERITED;
    BC250_PATH_RESULT result;
    BOOLEAN supported = TRUE;
    NTSTATUS st;

    fixture_init();
    memset(&g_ivpn, 0, sizeof(g_ivpn));
    g_ivpn.On = TRUE;
    g_ivpn.Paths = 1u;
    g_ivpn.SourcePinned = TRUE;
    g_ivpn.TargetPinned = TRUE;
    g_ivpn.Path.VidPnSourceId = 0u;
    g_ivpn.Path.VidPnTargetId = BC250_CHILD_UID;
    g_ivpn.Path.ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
    g_ivpn.Path.ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    g_ivpn.Source.Type = D3DKMDT_RMT_GRAPHICS;
    g_ivpn.Source.Format.Graphics.PrimSurfSize.cx = 1600u;
    g_ivpn.Source.Format.Graphics.PrimSurfSize.cy = 2560u;
    g_ivpn.Source.Format.Graphics.VisibleRegionSize = g_ivpn.Source.Format.Graphics.PrimSurfSize;
    g_ivpn.Target = g_dev.InheritedSignal;

    /* A refused refresh can leave a partial timing on the wire: the commit carries that status out and
     * reports no picture, and closes the mode that was open before it. */
    g_dev.ModeActive = TRUE;
    g_test.inject_refresh_override = TRUE;
    g_test.inject_refresh_status = STATUS_DEVICE_BUSY;
    memset(&result, 0, sizeof(result));
    st = DisplayInheritedVidPn(&g_dev, (D3DKMDT_HVIDPN)&g_ivpn, NULL, TRUE, &supported, flags, &result);
    CHECK(st == STATUS_DEVICE_BUSY, "IVPN_REFRESH_REFUSAL_IS_THE_COMMIT_STATUS");
    CHECK(g_test.pipe0_refresh_calls == 1u, "IVPN_REFRESH_STEP_RAN_INSIDE_THE_COMMIT");
    CHECK(result.Outcome == BC250_PATH_INCOMPLETE && result.Picture == BC250_PATH_PICTURE_UNKNOWN &&
          result.PrimaryPipes == 0u, "IVPN_REFRESH_REFUSAL_REPORTS_NO_PICTURE");
    CHECK(result.Owner == BC250_PATH_OWNER_STATIC, "IVPN_REFRESH_REFUSAL_KEEPS_THE_STATIC_OWNER");
    CHECK(!g_dev.ModeActive && !supported, "IVPN_REFRESH_REFUSAL_LEAVES_NO_MODE");

    /* The same commit with the refresh step admitted keeps the inherited picture and records the mode. */
    g_test.inject_refresh_override = FALSE;
    memset(&result, 0, sizeof(result));
    st = DisplayInheritedVidPn(&g_dev, (D3DKMDT_HVIDPN)&g_ivpn, NULL, TRUE, &supported, flags, &result);
    CHECK(st == STATUS_SUCCESS && supported, "IVPN_REFRESH_ADMITTED_COMMITS");
    CHECK(g_test.pipe0_refresh_calls == 2u, "IVPN_REFRESH_STEP_RAN_AGAIN");
    CHECK(result.Outcome == BC250_PATH_INHERITED && result.PrimaryPipes == 1u,
          "IVPN_REFRESH_ADMITTED_KEEPS_THE_INHERITED_PICTURE");
    CHECK(g_dev.ModeActive && g_dev.CommittedSourceWidth == 1600u && g_dev.CommittedSourceHeight == 2560u,
          "IVPN_REFRESH_ADMITTED_RECORDS_THE_MODE");

    g_test.inject_refresh_override = TRUE;
    g_test.reject_before_refresh_write = TRUE;
    g_test.inject_refresh_status = STATUS_INSUFFICIENT_RESOURCES;
    st = DisplayInheritedVidPn(&g_dev, (D3DKMDT_HVIDPN)&g_ivpn, NULL, TRUE, &supported, flags, &result);
    CHECK(st == STATUS_INSUFFICIENT_RESOURCES && !supported && g_dev.ModeActive &&
          result.Outcome == BC250_PATH_REFUSED && result.Picture == BC250_PATH_PICTURE_KEPT,
          "IVPN_REFRESH_PRE_WRITE_REFUSAL_PRESERVES_MODE");
    {
        BC250_PHX_PATH_INFO panel = {0};
        panel.SourceMode = g_ivpn.Source;
        panel.TargetSig = g_ivpn.Target;
        panel.PathCopy = g_ivpn.Path;
        st = PhxMultiCommitPanelPath(&g_dev, &panel, flags, &result, FALSE);
        CHECK(st == STATUS_INSUFFICIENT_RESOURCES && Bc250OtgIsRunning(&g_dev.Otg[0]) &&
              result.Outcome == BC250_PATH_REFUSED && result.Picture == BC250_PATH_PICTURE_KEPT,
              "MULTI_REFRESH_PRE_WRITE_REFUSAL_PRESERVES_OTG");
        g_test.reject_before_refresh_write = FALSE;
        g_test.inject_refresh_status = STATUS_DEVICE_BUSY;
        st = PhxMultiCommitPanelPath(&g_dev, &panel, flags, &result, FALSE);
        PhxMultiRefreshActiveState(&g_dev);
        CHECK(st == STATUS_DEVICE_BUSY && !Bc250OtgIsRunning(&g_dev.Otg[0]) && !g_dev.ModeActive &&
              result.Outcome == BC250_PATH_INCOMPLETE && result.Picture == BC250_PATH_PICTURE_UNKNOWN,
              "MULTI_REFRESH_PARTIAL_WRITE_CLOSES_OTG");
        // Even a stale running bit left by a failed synchronization must not reopen the panel.
        Bc250OtgBind(g_dev.Otg, &g_dev.OtgActiveMask, 0u, BC250_CHILD_UID, 0u);
        PhxMultiRefreshActiveState(&g_dev);
        CHECK(!g_dev.ModeActive, "MULTI_REFRESH_STALE_OTG_CANNOT_REOPEN_PANEL");
        Bc250OtgBind(g_dev.Otg, &g_dev.OtgActiveMask, 1u, BC250_DISPLAY_FIRST_UID + 1u, 1u);
        PhxMultiRefreshActiveState(&g_dev);
        CHECK(g_dev.ModeActive, "MULTI_REFRESH_UNAFFECTED_EXTERNAL_STAYS_ACTIVE");
        Bc250OtgUnbindOne(g_dev.Otg, &g_dev.OtgActiveMask, 1u);
        g_kmd.Dcn314.ActiveRefreshIndex = 0u;
    }
    g_test.inject_refresh_override = FALSE;

    /* One refresh mode is no refresh step at all, and the commit still succeeds. */
    g_kmd.Dcn314.RefreshModeCount = 1u;
    g_test.pipe0_refresh_calls = 0u;
    memset(&result, 0, sizeof(result));
    st = DisplayInheritedVidPn(&g_dev, (D3DKMDT_HVIDPN)&g_ivpn, NULL, TRUE, &supported, flags, &result);
    CHECK(st == STATUS_SUCCESS && g_test.pipe0_refresh_calls == 0u, "IVPN_ONE_MODE_NEEDS_NO_REFRESH_STEP");

    Bc250OtgBind(&g_dev.Otg[0], &g_dev.OtgActiveMask, 0u, BC250_CHILD_UID, 1u);
    Bc250DisplaySetSourceVisible(&g_dev.DisplayLifecycle, 0ul, 0);
    g_dev.SourceVisible = TRUE;
    CHECK(PhxDualKmdWantPipe1Blank(&g_dev, 0u, -1), "SOURCE0_DOES_NOT_INHERIT_SOURCE1_VISIBILITY");
    st = DisplayInheritedVidPn(&g_dev, (D3DKMDT_HVIDPN)&g_ivpn, NULL, TRUE, &supported, flags, &result);
    CHECK(st == STATUS_SUCCESS && Bc250OtgIsRunning(&g_dev.Otg[0]) &&
          g_dev.Otg[0].SourceId == 0u && !g_dev.SourceVisible, "IVPN_SINGLE_REBINDS_SOURCE0");

    g_ivpn.On = FALSE;
}

static void test_detached_panel_visibility(void)
{
    fixture_init();
    Bc250OtgBind(g_dev.Otg, &g_dev.OtgActiveMask, 0u, BC250_CHILD_UID, 1u);
    Bc250OtgBind(g_dev.Otg, &g_dev.OtgActiveMask, 1u, BC250_DISPLAY_FIRST_UID + 1u, 0u);
    Bc250DisplaySetSourceVisible(&g_dev.DisplayLifecycle, 0ul, 0);
    CHECK(NT_SUCCESS(PhxMultiDetachPanelOtg(&g_dev)) && !Bc250OtgIsBound(&g_dev.Otg[0]) &&
          Bc250OtgIsRunning(&g_dev.Otg[1]) && !g_dev.SourceVisible &&
          PhxDualKmdWantPipe1Blank(&g_dev, 0u, -1), "DETACH_VISIBLE_PANEL_KEEPS_EXTERNAL_HIDDEN");

    fixture_init();
    Bc250OtgBind(g_dev.Otg, &g_dev.OtgActiveMask, 0u, BC250_CHILD_UID, 1u);
    Bc250DisplaySetSourceVisible(&g_dev.DisplayLifecycle, 1ul, 0);
    g_dev.SourceVisible = FALSE;
    CHECK(NT_SUCCESS(PhxMultiDetachPanelOtg(&g_dev)) && g_dev.SourceVisible &&
          NT_SUCCESS(PhxInheritedOnSingleCommit(&g_dev, 1600u, 2560u)) && g_test.last_pipe0_vis,
          "DETACH_HIDDEN_PANEL_RESTORES_VISIBLE_SOURCE0");

    fixture_init();
    g_dev.DisplayLifecycle.TargetVisibleMask = 0ul;
    CHECK(NT_SUCCESS(PhxMultiDetachPanelOtg(&g_dev)) && !PhxDualKmdWantPipe1Blank(&g_dev, 0u, -1),
          "DETACH_ORIGINAL_SOURCE0_KEEPS_INITIAL_VISIBILITY");
}

/* One panel on DCN 3.1.4 goes through the single inherited path, so a commit of it can be refused before the
 * first write of the display. The picture of the inherited route is then still on the screen and the mode of
 * that route is still the mode, which is why the start health of display.c admits this backend with a failed
 * commit. The mode closes only where a step wrote the display and then failed. */
static void test_inherited_commit_refused_before_a_write_keeps_the_mode(void)
{
    const ULONG flags = BC250_PATH_ACTIVE | BC250_PATH_PRESERVE_INHERITED;
    BC250_PATH_RESULT result;
    BOOLEAN supported = TRUE;
    NTSTATUS st;

    fixture_init();
    memset(&g_ivpn, 0, sizeof(g_ivpn));
    g_ivpn.On = TRUE;
    g_ivpn.Paths = 1u;
    g_ivpn.SourcePinned = TRUE;
    g_ivpn.TargetPinned = TRUE;
    g_ivpn.Path.VidPnSourceId = 0u;
    g_ivpn.Path.VidPnTargetId = BC250_CHILD_UID;
    g_ivpn.Path.ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
    g_ivpn.Path.ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    g_ivpn.Source.Type = D3DKMDT_RMT_GRAPHICS;
    g_ivpn.Source.Format.Graphics.PrimSurfSize.cx = 1600u;
    g_ivpn.Source.Format.Graphics.PrimSurfSize.cy = 2560u;
    g_ivpn.Source.Format.Graphics.VisibleRegionSize = g_ivpn.Source.Format.Graphics.PrimSurfSize;
    g_ivpn.Target = g_dev.InheritedSignal;

    /* A read of the VidPN that fails: the commit never reached a write. */
    g_dev.ModeActive = TRUE;
    g_dev.CommittedSourceWidth = 1600u;
    g_ivpn.TargetStatus = STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE;
    memset(&result, 0, sizeof(result));
    st = DisplayInheritedVidPn(&g_dev, (D3DKMDT_HVIDPN)&g_ivpn, NULL, TRUE, &supported, flags, &result);
    CHECK(st == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE && !supported,
          "IVPN_READ_ERROR_IS_THE_COMMIT_STATUS");
    CHECK(g_dev.ModeActive, "IVPN_READ_ERROR_KEEPS_THE_MODE_OF_THE_INHERITED_ROUTE");
    CHECK(result.Outcome == BC250_PATH_REFUSED && result.Picture == BC250_PATH_PICTURE_KEPT,
          "IVPN_READ_ERROR_KEEPS_THE_PICTURE");
    CHECK(g_test.pipe0_refresh_calls == 0u && g_dev.CommittedSourceWidth == 1600u,
          "IVPN_READ_ERROR_WRITES_NOTHING");

    /* A mode that the commit refuses: read in full, still no write. */
    g_ivpn.TargetStatus = STATUS_SUCCESS;
    g_ivpn.SourcePinned = FALSE;
    g_dev.ModeActive = TRUE;
    memset(&result, 0, sizeof(result));
    st = DisplayInheritedVidPn(&g_dev, (D3DKMDT_HVIDPN)&g_ivpn, NULL, TRUE, &supported, flags, &result);
    CHECK(st == STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && !supported,
          "IVPN_UNPINNED_COMMIT_IS_REFUSED");
    CHECK(g_dev.ModeActive, "IVPN_REFUSED_MODE_KEEPS_THE_MODE_OF_THE_INHERITED_ROUTE");
    CHECK(result.Picture == BC250_PATH_PICTURE_KEPT && g_test.pipe0_refresh_calls == 0u,
          "IVPN_REFUSED_MODE_WRITES_NOTHING");

    g_ivpn.On = FALSE;
}

/* ============================================================================
 * Pipe 0 Compatibility Diagnostics (Startup Probe + Refusal Snapshot)
 *
 * Reproduces Legion Go 144 Hz Pipe 0 (1600x2560, 1820x2690, 704990 kHz, DET0=3,
 * 24000 kHz) + Dell 2560x1440 failing on each of the 3 GOP-owned checks
 * (VSTARTUP, DPPCLK0_DTO underclock, ARB urgency watermark) and verifies BOTH
 * read-only startup probe (PhxDualProbePipe0Compat / PhoenixDcn314LogPipe0StartupDiag)
 * and Pipe 1 bring-up refusal (PhxDualBringUpPipe1 / PhoenixDcn314CommitExternalPath)
 * report the exact check name, live/req values, and full GOP snapshot with 0 writes.
 * ========================================================================== */

static void fixture_seed_legion_go_144hz_pipe0(void)
{
    size_t wsSize = nagi_phx_dml314_workspace_size();
    void *ws = calloc(1u, wsSize);
    NagiPhxDmlPipesIn dmlIn;
    NagiPhxDmlPipesOut dmlOut;
    NagiPhxDmlRqDlgTtu dmlRegs[NAGI_PHX_DML_MAX_PIPES];
    BC250_PHX_DCN314_RQ_DLG_TTU_IN encIn;
    BC250_PHX_DCN314_RQ_DLG_TTU_REGS encRegs;

    g_kmd.Dcn314.RefreshTimings[0].VTotal = 2690u;
    g_kmd.Dcn314.RefreshTimings[0].VBlank = 130u;
    g_kmd.Dcn314.RefreshTimings[0].VSyncOffset = 20u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_V_BLANK_START_END] =
        (2670u & BC250_PHX_DCN314_OTG_V_BLANK_START_MASK) |
        ((110u << BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT) & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK);

    memset(&dmlIn, 0, sizeof(dmlIn));
    dmlIn.pipe_count = 1u;
    dmlIn.det_size_kb = KMD_LIVE_DET0 * NAGI_PHX_DML_DET_SEG_KB;
    dmlIn.modes[0].h_active = 1600u;
    dmlIn.modes[0].v_active = 2560u;
    dmlIn.modes[0].h_total = 1820u;
    dmlIn.modes[0].v_total = 2690u;
    dmlIn.modes[0].h_blank_end = 160u;
    dmlIn.modes[0].h_blank_start = 1760u;
    dmlIn.modes[0].v_blank_end = 110u;
    dmlIn.modes[0].v_blank_start = 2670u;
    dmlIn.modes[0].h_sync_width = 32u;
    dmlIn.modes[0].v_sync_width = 8u;
    dmlIn.modes[0].pixel_clock_khz = 704990u;
    dmlIn.modes[0].pitch_pixels = 1600u;
    dmlIn.modes[0].bpp = 32u;
    dmlIn.modes[0].dram_channels = 4u;
    dmlIn.modes[0].dram_width_bits = 32u;
    dmlIn.modes[0].output_type = NAGI_PHX_DML_OUT_EDP;
    memset(&dmlOut, 0, sizeof(dmlOut));
    memset(dmlRegs, 0, sizeof(dmlRegs));
    (void)nagi_phx_dml314_calc_rq_dlg_ttu_pipes(ws, wsSize, &dmlIn, 24000u, &dmlOut, dmlRegs);
    copy_dml_to_enc_in(&dmlRegs[0], &encIn);
    (void)Bc250PhxDcn314EncodeRqDlgTtu(&encIn, &encRegs);
    free(ws);

    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL] =
        (encRegs.VreadyAtOrAfterVsync != 0u) ? BC250_PHX_DCN314_DCHUBP_CNTL_VREADY_AFTER_VSYNC : 0u;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG] = encRegs.ReqSizeConfig;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_REF_FREQ_TO_PIX_FREQ] = encRegs.RefFreqToPixFreq;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_DCN_GLOBAL_TTU_CNTL] = encRegs.GlobalTtuCntl;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL0] = encRegs.Surf0TtuCntl0;
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM] = dmlRegs[0].vstartup_start;
}

static void test_pipe0_incompat_diagnostics(void)
{
    const uint32_t vstartDw = KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM;
    const uint32_t dtoCtrlDw = KMD_SEG1_BASE_DW + BC250_PHX_DCN314_DPPCLK_DTO_CTRL;
    const uint32_t dto0Dw = KMD_SEG1_BASE_DW + BC250_PHX_DCN314_DPPCLK0_DTO_PARAM;
    const uint32_t wmSelDw = KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL;
    const uint32_t urgWmADw = KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A;
    const uint32_t dramWmADw = KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A;
    const uint32_t dto800To705 = PhxDualEncodeDppDto(705000u, 800000u);
    D3DKMDT_VIDEO_SIGNAL_INFO sig;
    ULONG w = 0u, h = 0u;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    NagiPhxDmlModeIn panelDml;
    PHX_DUAL_COMPAT_DIAG diag;
    PHX_DCHUB_REFCLK_KHZ dchubClk;
    uint32_t writesBefore;
    NTSTATUS st;
    int rc;

    /* Case 1 (C4): OTG0_VSTARTUP_PARAM = 128 (< 129) while DTO + WM are populated. */
    fixture_init();
    fixture_seed_legion_go_144hz_pipe0();
    CHECK(PhxDualKmdProbeExternalPort(&g_dev, &g_kmd, &g_kmd.Dcn314, 2u), "P0DIAG_C4_PROBE_OK");
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h) && w == 2560u && h == 1440u,
          "P0DIAG_C4_MODE_2560X1440");
    g_hw.bar5[vstartDw] = 128u;
    g_hw.bar5[dtoCtrlDw] = 1u;
    g_hw.bar5[dto0Dw] = 0x00FF00FFu;
    g_hw.bar5[wmSelDw] = 0u;
    g_hw.bar5[urgWmADw] = 0x00001234u;
    g_hw.bar5[dramWmADw] = 0x0000069Cu;

    PhxDualKmdBuildOps(&g_dev, &g_kmd, &g_kmd.Dcn314, PHX_DDC_ENGINES, &ioCtx, &ops);
    PhxDualKmdBuildPanelDml(&g_kmd.Dcn314, &ioCtx, &panelDml);
    dchubClk = PhxDchubRefclkFromGlobalTimer(
        g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL]);

    writesBefore = g_hw.total_hw_writes;
    rc = PhxDualProbePipe0Compat(&ops, dchubClk, &panelDml, &diag);
    CHECK(rc == PHX_DUAL_ERR_PANEL_INCOMPAT && g_hw.total_hw_writes == writesBefore,
          "P0DIAG_C4_PROBE_RC_INCOMPAT_ZERO_WRITES");
    CHECK(diag.Reason == PHX_DUAL_COMPAT_VSTARTUP &&
          strcmp(PhxDualCompatReasonName(diag.Reason), "vstartup") == 0 &&
          diag.LiveVal == 128u && diag.ReqVal == 129u &&
          diag.VstartupLive == 128u && diag.VstartupReq == 129u,
          "P0DIAG_C4_PROBE_EXACT_VSTARTUP_REASON");
    CHECK(diag.DtoCtrl == 1u && diag.Dto0Param == 0x00FF00FFu &&
          diag.WmSel == 0u && diag.UrgWm == 0x00001234u && diag.DramWm == 0x0000069Cu &&
          diag.BaseDppclkKhz > 0u && diag.BaseDppclkKhz == diag.Pipe0DppclkKhz,
          "P0DIAG_C4_PROBE_CAPTURES_ALL_GOP_SNAPSHOTS");

    PhoenixDcn314LogPipe0StartupDiag(&g_dev);
    CHECK(g_hw.total_hw_writes == writesBefore &&
          strstr(g_test.prev_log, "phx-ext: probe pipe0 vstart=0x00000080(128)") != NULL &&
          strstr(g_test.prev_log, "dto=0x00000001/0x00FF00FF wm=0:0x00001234/0x0000069C") != NULL &&
          strstr(g_test.last_log, "phx-ext: probe pipe0 compat rc=-12 check=vstartup") != NULL &&
          strstr(g_test.last_log, "live=0x80 req=0x81") != NULL &&
          strstr(g_test.last_log, "vstart_req=129") != NULL,
          "P0DIAG_C4_STARTUP_LOG_FORMAT_AND_ZERO_WRITES");

    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(st == STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED &&
          g_hw.total_hw_writes == writesBefore &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.Reason == PHX_DUAL_COMPAT_VSTARTUP &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.LiveVal == 128u &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.ReqVal == 129u &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.DtoCtrl == 1u &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.Dto0Param == 0x00FF00FFu &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.UrgWm == 0x00001234u &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.DramWm == 0x0000069Cu,
          "P0DIAG_C4_BRINGUP_REFUSAL_DIAG_AND_SNAPSHOT");
    CHECK(strstr(g_test.prev_log, "phx-ext: pipe0 incompat check=vstartup live=0x80 req=0x81 vstart=128/129") != NULL &&
          strstr(g_test.last_log, "phx-ext: pipe0 snap dto=0x1/0xFF00FF") != NULL &&
          strstr(g_test.last_log, "wm=0:0x1234/0x69C") != NULL,
          "P0DIAG_C4_BRINGUP_REFUSAL_LOG_LINES");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("P0DIAG_C4");

    /* Case 2 (C8b): DPPCLK_DTO_CTRL=1, DPPCLK0_DTO_PARAM divides 800 -> 705 MHz. */
    fixture_init();
    fixture_seed_legion_go_144hz_pipe0();
    CHECK(PhxDualKmdProbeExternalPort(&g_dev, &g_kmd, &g_kmd.Dcn314, 2u), "P0DIAG_C8B_PROBE_OK");
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "P0DIAG_C8B_MODE_OK");
    g_hw.bar5[dtoCtrlDw] = 1u;
    g_hw.bar5[dto0Dw] = dto800To705;

    PhxDualKmdBuildOps(&g_dev, &g_kmd, &g_kmd.Dcn314, PHX_DDC_ENGINES, &ioCtx, &ops);
    PhxDualKmdBuildPanelDml(&g_kmd.Dcn314, &ioCtx, &panelDml);
    dchubClk = PhxDchubRefclkFromGlobalTimer(
        g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL]);

    writesBefore = g_hw.total_hw_writes;
    rc = PhxDualProbePipe0Compat(&ops, dchubClk, &panelDml, &diag);
    CHECK(rc == PHX_DUAL_ERR_PANEL_INCOMPAT && g_hw.total_hw_writes == writesBefore &&
          diag.Reason == PHX_DUAL_COMPAT_DPPCLK0_DTO_UNDERCLOCK &&
          strcmp(PhxDualCompatReasonName(diag.Reason), "dppclk0_dto_underclock") == 0 &&
          diag.DtoCtrl == 1u && diag.Dto0Param == dto800To705 &&
          diag.BaseDppclkKhz == diag.Pipe0DppclkKhz &&
          diag.LiveVal < diag.ReqVal && diag.ReqVal == diag.Pipe0DppclkKhz,
          "P0DIAG_C8B_PROBE_DTO_UNDERCLOCK");

    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(st == STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED &&
          g_hw.total_hw_writes == writesBefore &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.Reason == PHX_DUAL_COMPAT_DPPCLK0_DTO_UNDERCLOCK &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.DtoCtrl == 1u &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.Dto0Param == dto800To705 &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.BaseDppclkKhz == g_kmd.Dcn314.ExtPipe.CompatDiag.Pipe0DppclkKhz &&
          strstr(g_test.prev_log, "check=dppclk0_dto_underclock") != NULL,
          "P0DIAG_C8B_BRINGUP_DTO_UNDERCLOCK");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("P0DIAG_C8B");

    /* Case 3 (C8a): ARB urgency watermark == 0 -> wm_invalid. */
    fixture_init();
    fixture_seed_legion_go_144hz_pipe0();
    CHECK(PhxDualKmdProbeExternalPort(&g_dev, &g_kmd, &g_kmd.Dcn314, 2u), "P0DIAG_C8A_PROBE_OK");
    CHECK(PhoenixDcn314QueryExternalMode(&g_dev, 0u, &sig, &w, &h), "P0DIAG_C8A_MODE_OK");
    g_hw.bar5[wmSelDw] = 0u;
    g_hw.bar5[urgWmADw] = 0u;
    g_hw.bar5[dramWmADw] = 0x0000069Cu;

    PhxDualKmdBuildOps(&g_dev, &g_kmd, &g_kmd.Dcn314, PHX_DDC_ENGINES, &ioCtx, &ops);
    PhxDualKmdBuildPanelDml(&g_kmd.Dcn314, &ioCtx, &panelDml);
    dchubClk = PhxDchubRefclkFromGlobalTimer(
        g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL]);

    writesBefore = g_hw.total_hw_writes;
    rc = PhxDualProbePipe0Compat(&ops, dchubClk, &panelDml, &diag);
    CHECK(rc == PHX_DUAL_ERR_PANEL_INCOMPAT && g_hw.total_hw_writes == writesBefore &&
          diag.Reason == PHX_DUAL_COMPAT_WM_INVALID &&
          strcmp(PhxDualCompatReasonName(diag.Reason), "wm_invalid") == 0 &&
          diag.WmSel == 0u && diag.UrgWm == 0u && diag.DramWm == 0x0000069Cu &&
          diag.LiveVal == 0u && diag.ReqVal == 1u,
          "P0DIAG_C8A_PROBE_WM_INVALID");

    st = PhoenixDcn314CommitExternalPath(&g_dev, 1u, BC250_DISPLAY_FIRST_UID + 1u, &sig, NULL, w, h, NULL);
    CHECK(st == STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED &&
          g_hw.total_hw_writes == writesBefore &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.Reason == PHX_DUAL_COMPAT_WM_INVALID &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.WmSel == 0u &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.UrgWm == 0u &&
          g_kmd.Dcn314.ExtPipe.CompatDiag.DramWm == 0x0000069Cu &&
          strstr(g_test.prev_log, "check=wm_invalid") != NULL,
          "P0DIAG_C8A_BRINGUP_WM_INVALID");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("P0DIAG_C8A");
}

/* ============================================================================
 * PhxMultiCommitAll Teardown Ordering ("Show only on 2")
 *
 * Verifies that external-only commit (Edp=Off/omitted, Ext=Commit) attempts
 * Pipe 1 bring-up BEFORE detaching Pipe 0 (eDP):
 *  - On Pipe 1 refusal (e.g. rc=-12), eDP stays live (detachCount == 0,
 *    ModeActive == TRUE, Edp result stays REFUSED/KEPT, never 0 displays).
 *  - On Pipe 1 success, External commits FIRST (Otg[1] running & active) and
 *    eDP detaches SECOND (clean zero-blackout handoff).
 * ========================================================================== */

static void test_multipath_show_only_on_2_teardown_order(void)
{
    BC250_PHX_PATH_INFO edpInfo, extInfo, twoInfos[2];
    BC250_PATH_INPUT inputs[2];
    BC250_PATH_RESULT results[2];
    BC250_PHX_VIDPN_REQ req;
    NTSTATUS st;

    /* (a) Show only on 2 (1-path ext VidPN) with Pipe 1 refusal (VSTARTUP=128 -> rc=-12):
     *     eDP (OTG0) MUST NOT be detached; 0 displays must never occur. */
    fixture_init();
    fixture_seed_legion_go_144hz_pipe0();
    CHECK(PhxDualKmdProbeExternalPort(&g_dev, &g_kmd, &g_kmd.Dcn314, 2u), "MPO_A_PROBE_OK");
    test_h1_fill_edp_and_ext_paths(&edpInfo, &extInfo);
    g_hw.bar5[KMD_SEG2_BASE_DW + BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM] = 128u;
    g_dev.ModeActive = TRUE;
    g_test.pipe0_set_vis_calls = 0u;

    memset(inputs, 0, sizeof(inputs));
    inputs[0].TargetId = BC250_CHILD_UID;
    inputs[0].Flags = 0u; /* PhxTargetExplicitOff */
    inputs[1].TargetId = BC250_DISPLAY_FIRST_UID + 1u;
    inputs[1].Flags = BC250_PATH_ACTIVE; /* PhxTargetCommit */
    memset(results, 0, sizeof(results));
    results[0].Owner = BC250_PATH_OWNER_STATIC;
    results[0].Outcome = BC250_PATH_REFUSED;
    results[0].Picture = BC250_PATH_PICTURE_KEPT;
    results[1].Owner = BC250_PATH_OWNER_STATIC;
    results[1].Outcome = BC250_PATH_REFUSED;
    results[1].Picture = BC250_PATH_PICTURE_KEPT;
    memset(&req, 0, sizeof(req));
    req.Inputs = inputs;
    req.InputCount = 2u;
    req.Results = results;
    req.Commit = TRUE;

    st = PhxMultiCommitAll(&g_dev, &req, &extInfo, 1u);
    CHECK(st == STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED, "MPO_A_REFUSED_STATUS");
    CHECK(Bc250OtgIsBound(&g_dev.Otg[0]) && Bc250OtgIsRunning(&g_dev.Otg[0]) &&
          !Bc250OtgIsBound(&g_dev.Otg[1]) && g_dev.ModeActive == TRUE,
          "MPO_A_EDP_STAYS_LIVE_ON_EXT_REFUSAL");
    CHECK(g_test.pipe0_set_vis_calls == 0u, "MPO_A_OTG0_DETACH_NOT_CALLED");
    CHECK(results[0].Outcome == BC250_PATH_REFUSED &&
          results[0].Picture == BC250_PATH_PICTURE_KEPT &&
          results[1].Outcome == BC250_PATH_REFUSED &&
          results[1].Picture == BC250_PATH_PICTURE_KEPT,
          "MPO_A_RESULTS_KEEP_EDP_AND_REFUSE_EXT");

    /* (a2) Same refusal with 2-path VidPN where Edp is explicitly off (Edp != NULL). */
    twoInfos[0] = edpInfo;
    twoInfos[1] = extInfo;
    g_test.pipe0_set_vis_calls = 0u;
    results[0].Outcome = BC250_PATH_REFUSED;
    results[0].Picture = BC250_PATH_PICTURE_KEPT;
    results[1].Outcome = BC250_PATH_REFUSED;
    results[1].Picture = BC250_PATH_PICTURE_KEPT;
    st = PhxMultiCommitAll(&g_dev, &req, twoInfos, 2u);
    CHECK(st == STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED &&
          Bc250OtgIsRunning(&g_dev.Otg[0]) && !Bc250OtgIsBound(&g_dev.Otg[1]) &&
          g_dev.ModeActive == TRUE && g_test.pipe0_set_vis_calls == 0u,
          "MPO_A2_EXPLICIT_OFF_2PATH_EDP_STAYS_LIVE");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants("MPO_A");

    /* (b) Show only on 2 with Pipe 1 success: External commits FIRST (order 1),
     *     then eDP (OTG0) detaches SECOND (order 2) while OTG1 is already running. */
    fixture_init();
    CHECK(PhxDualKmdProbeExternalPort(&g_dev, &g_kmd, &g_kmd.Dcn314, 2u), "MPO_B_PROBE_OK");
    test_h1_fill_edp_and_ext_paths(&edpInfo, &extInfo);
    g_dev.ModeActive = TRUE;
    g_test.pipe0_set_vis_calls = 0u;
    g_test.pipe0_set_vis_saw_otg1_running = FALSE;
    g_test.pipe0_set_vis_saw_ext_active = FALSE;

    memset(inputs, 0, sizeof(inputs));
    inputs[0].TargetId = BC250_CHILD_UID;
    inputs[0].Flags = 0u;
    inputs[1].TargetId = BC250_DISPLAY_FIRST_UID + 1u;
    inputs[1].Flags = BC250_PATH_ACTIVE;
    memset(results, 0, sizeof(results));
    results[0].Owner = BC250_PATH_OWNER_STATIC;
    results[0].Outcome = BC250_PATH_REFUSED;
    results[0].Picture = BC250_PATH_PICTURE_KEPT;
    results[1].Owner = BC250_PATH_OWNER_STATIC;
    results[1].Outcome = BC250_PATH_REFUSED;
    results[1].Picture = BC250_PATH_PICTURE_KEPT;
    memset(&req, 0, sizeof(req));
    req.Inputs = inputs;
    req.InputCount = 2u;
    req.Results = results;
    req.Commit = TRUE;

    st = PhxMultiCommitAll(&g_dev, &req, &extInfo, 1u);
    CHECK(st == STATUS_SUCCESS, "MPO_B_SUCCESS_STATUS");
    CHECK(!Bc250OtgIsBound(&g_dev.Otg[0]) &&
          Bc250OtgIsBound(&g_dev.Otg[1]) && Bc250OtgIsRunning(&g_dev.Otg[1]) &&
          g_dev.ModeActive == TRUE,
          "MPO_B_EXT_ACTIVE_AND_EDP_DETACHED");
    CHECK(g_test.pipe0_set_vis_calls == 1u && g_test.last_pipe0_vis == FALSE &&
          g_test.pipe0_set_vis_saw_otg1_running == TRUE &&
          g_test.pipe0_set_vis_saw_ext_active == TRUE,
          "MPO_B_EXT_COMMITTED_BEFORE_EDP_DETACH");
    CHECK(results[0].Outcome == BC250_PATH_OFF &&
          results[0].Picture == BC250_PATH_PICTURE_OFF &&
          results[0].Status == STATUS_SUCCESS &&
          results[1].Outcome == BC250_PATH_TIMING &&
          results[1].Picture == BC250_PATH_PICTURE_DRIVER &&
          results[1].PrimaryPipes == 1u &&
          results[1].Status == STATUS_SUCCESS,
          "MPO_B_RESULTS_OFF_AND_TIMING");

    /* (c) Opposite direction ("Show only on 1": Edp=Commit, Ext=Off):
     *     tears down external cleanly and re-attaches eDP. */
    inputs[0].Flags = BC250_PATH_ACTIVE;
    inputs[1].Flags = 0u;
    memset(results, 0, sizeof(results));
    results[0].Owner = BC250_PATH_OWNER_STATIC;
    results[0].Outcome = BC250_PATH_REFUSED;
    results[0].Picture = BC250_PATH_PICTURE_KEPT;
    results[1].Owner = BC250_PATH_OWNER_STATIC;
    results[1].Outcome = BC250_PATH_REFUSED;
    results[1].Picture = BC250_PATH_PICTURE_KEPT;
    st = PhxMultiCommitAll(&g_dev, &req, &edpInfo, 1u);
    CHECK(st == STATUS_SUCCESS &&
          Bc250OtgIsRunning(&g_dev.Otg[0]) && !Bc250OtgIsBound(&g_dev.Otg[1]) &&
          g_kmd.Dcn314.ExtPipe.State == PHX_EXT_STATE_CONNECTED &&
          results[1].Outcome == BC250_PATH_OFF &&
          results[1].Status == STATUS_SUCCESS,
          "MPO_C_SHOW_ONLY_ON_1_TEARS_DOWN_EXT_AND_RESTORES_EDP");
    PhoenixDcn314HpdClose(&g_dev);
    fixture_check_invariants_ex("MPO_BC", g_hw.pipe0_writes, 0);
}

int main(void)
{
    test_pipe0_write_guard_coverage();
    test_c1_drain_and_blank_dirql_interleaving();
    test_h1_fault_teardown_lockout();
    test_external_recommit_picture();
    test_rejected_otg_binding();
    test_h1_fault_multipath_recovery();
    test_h2_recommit_static_desktop_and_blank_predicate();
    test_h4_hub_and_dock_hotplug();
    test_m3_toctou_probe_races();
    test_hpd_reopen_and_enable_resample();
    test_m4_read_raw_all_ones_and_hpd_guard();
    test_v1_vsync_isolation_and_reconcile();
    test_pipe1_publish_stops_on_a_refused_bind();
    test_vsync_isr_answers_handled_without_a_token();
    test_external_d0_retry_reset();
    test_vsync_os_intent_and_hpd_races();
    test_dmub_ready_gate_refuses_unready();
    test_inherited_commit_refresh_step();
    test_detached_panel_visibility();
    test_inherited_commit_refused_before_a_write_keeps_the_mode();
    test_pipe0_incompat_diagnostics();
    test_multipath_show_only_on_2_teardown_order();

    printf("phoenix_dual_kmd_test: %u checks, %u failures\n", g_checks, g_failures);
    return (g_failures == 0u) ? 0 : 1;
}
