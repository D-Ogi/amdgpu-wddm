/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Deterministic interleavings of actual source, not a multicore test.
//
// BD-170 r7 (docs/design/vidpn-flip.md section 7.2): the flip DDI's transaction, the writers' sections, E5 and the
// report of a VSync run under L, the interrupt lock of message 0. This fixture models L. DxgkCbSynchronizeExecution
// runs its routine with in_lock set, at the device's interrupt level, and refuses a section inside a section, a caller
// above DISPATCH_LEVEL and another message. The flip DDI's high entry runs with in_lock set, because dxgmms2 holds L
// there (facts M904). A log line, a stall or an arm inside L is a failure, and so is a read or write of the display
// hardware by the state machine outside L. Another processor is work done where L is free: a vblank DPC during a
// programming, which must see only the odd generation, a flip during a writer's restore, and a flip that wins L just
// before a writer's section (the section hook).
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "dcn_translate.h"
#include "surface_format.h"
#include "scanout_admit.h"
#include "flip_state.h"
#include "log_rate.h"
#include "dcn_scale.h"   /* BD-223: BC250_SCALER_PLAN, the shape of a multiplane-overlay plane 0 */
#include "mpo3_track.h"  /* BD-307: plane 0 of the MPO3 DDIs */
#include "dcn_plane.h"   /* BD-223 Part S: the shared scaled-plane rule of Check3, linked from dcn_plane.c */
#include "dcn_overlay_input.h"  /* BD-223 Part Y: the answer of the two-plane Check3 preflight */
#include "dcn_cnvc_color.h"      /* BD-223 Part Y: the planner formats and colour inputs of the group description */
#include "wddm_mpo_storage.h"    /* BD-223 Part Y: the storage snapshot that the group description reads */
#include "bc250_scanout_caps.h"  /* BD-223: the stretch and shrink limits the caps DDI answers */
#include "bc250_direct_flip.h"   /* P019.6 Pre (6c): hotplug MULTI_SOURCE stand-down proof */
#include "regs.generated.h"      /* BD-412/BD-439: SMUIO golden TSC offsets */
#include "gpu_clock.h"           /* BD-412/BD-439: GpuClockRead / GpuClockScale */
#include "dcn_caps.h"            /* BD-412/BD-439: per-IP display table lookup */
#include "display_backend.h"     /* explicit 3-state per-adapter display backend */
#include "display_lifecycle.h"   /* display lifecycle, writer gate, and multi-claim helpers */
typedef struct _BC250_DEVICE_PROFILE { unsigned GcVersion; } BC250_DEVICE_PROFILE;
static const BC250_DEVICE_PROFILE test_profile_gc1013 = { BC250_IP_VERSION(10, 1, 3) };
static const BC250_DEVICE_PROFILE test_profile_gc1101 = { BC250_IP_VERSION(11, 0, 1) };
#include "hdr10_policy.h"        /* Wave D1: BC250_HDR10_METADATA and Bc250Hdr10MetaFromFields */
#include "vrr_policy.h"          /* Wave D2c: VRR duration mapping */
#include "gdi_admission.h"       /* BD-223: Bc250DesktopDxvkAdmitted, Bc250DesktopKillSwitch, Bc250DesktopMpoAdmitted */
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define BC250_WDDM_REPORTED_LEVEL 0x2900
typedef int32_t NTSTATUS;
typedef long LONG;
typedef unsigned long ULONG;
typedef int64_t LONGLONG;
typedef int64_t LONG64;
typedef uint64_t ULONGLONG;
typedef uint64_t UINT64;
typedef int BOOLEAN;
typedef void *HANDLE;
typedef void *PVOID;
typedef unsigned UINT;
typedef unsigned long long ULONG_PTR;
typedef struct { LONGLONG QuadPart; } PHYSICAL_ADDRESS;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
#define TRUE 1
#define FALSE 0
#define DISPATCH_LEVEL 2
#define PASSIVE_LEVEL 0
typedef int KPROCESSOR_MODE;
#define KernelMode 0
#define TEST_DIRQL 5                /* the device's interrupt level: L, and dxgmms2's flip call (facts M904) */
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001u)
#define STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002u)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022u)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000Du)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3u)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011u)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xC00000B5u)
#define STATUS_ILLEGAL_INSTRUCTION ((NTSTATUS)0xC000001Du)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBu)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184u)
#define STATUS_DEVICE_HARDWARE_ERROR ((NTSTATUS)0xC0000483u)
#define STATUS_RETRY ((NTSTATUS)0xC000022Du)
#define NT_SUCCESS(s) ((s)>=0)
/* DXGK_INTERRUPT_TYPE values of shared/d3dkmddi.h 10.0.26100 (line 689 on). */
typedef unsigned DXGK_INTERRUPT_TYPE;
#define DXGK_INTERRUPT_DMA_COMPLETED 1
#define DXGK_INTERRUPT_CRTC_VSYNC 3
#define DXGK_INTERRUPT_DMA_PAGE_FAULTED 9
#define DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 10
typedef enum { DXGK_INTERRUPT_ENABLE=0, DXGK_INTERRUPT_DISABLE=1 } DXGK_INTERRUPT_STATE;
typedef enum { DXGK_VSYNC_ENABLE=0, DXGK_VSYNC_DISABLE_KEEP_PHASE=1, DXGK_VSYNC_DISABLE_NO_PHASE=2 } DXGK_CRTC_VSYNC_STATE;
typedef struct {
    DXGK_INTERRUPT_TYPE InterruptType;
    union {
        DXGK_INTERRUPT_STATE InterruptState;
        DXGK_CRTC_VSYNC_STATE CrtcVsyncState;
    };
} DXGKARG_CONTROLINTERRUPT2;
/* BD-307: DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 (shared/d3dkmddi.h 10.0.26100 line 780), the payload of the type 10
 * report, with its flags as one UINT. */
typedef unsigned long DWORD;
typedef struct { DWORD LayerIndex; ULONGLONG PresentId; struct { UINT Value; } Flags; } DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2;
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
/* E5's payload (shared/d3dkmddi.h 10.0.26100 DmaPageFaulted, line 1064 on) and its types and values (shared/d3dkmdt.h
 * 10.0.26100, line 2297 on): the UNKNOWN values, the page fault flags, and DXGK_FAULT_ERROR_CODE with UINT in place of
 * the enum bit field, which /W4 calls nonstandard. wddm.c gets ULONGLONG_MAX the same way (limits.h). */
#define ULONGLONG_MAX ULLONG_MAX
#define DXGK_PRIMITIVE_API_SEQUENCE_NUMBER_UNKNOWN ULONGLONG_MAX
#define DXGK_BIND_TABLE_ENTRY_UNKNOWN UINT_MAX
typedef enum { DXGK_RENDER_PIPELINE_STAGE_UNKNOWN = 0 } DXGK_RENDER_PIPELINE_STAGE;
typedef enum {
    DXGK_PAGE_FAULT_WRITE = 0x1,
    DXGK_PAGE_FAULT_FENCE_INVALID = 0x2,
    DXGK_PAGE_FAULT_ADAPTER_RESET_REQUIRED = 0x4
} DXGK_PAGE_FAULT_FLAGS;
typedef struct {
    union {
        struct { UINT IsDeviceSpecificCode:1; UINT GeneralErrorCode:31; };
        struct { UINT IsDeviceSpecificCodeReservedBit:1; UINT DeviceSpecificCode:31; };
    };
} DXGK_FAULT_ERROR_CODE;
typedef struct {
    DXGK_INTERRUPT_TYPE InterruptType;
    union {
        struct { unsigned VidPnTargetId, PhysicalAdapterMask; PHYSICAL_ADDRESS PhysicalAddress; } CrtcVsync;
        struct {
            UINT FaultedFenceId;
            UINT64 FaultedPrimitiveAPISequenceNumber;
            DXGK_RENDER_PIPELINE_STAGE FaultedPipelineStage;
            UINT FaultedBindTableEntry;
            DXGK_PAGE_FAULT_FLAGS PageFaultFlags;
            ULONGLONG FaultedVirtualAddress;
            UINT NodeOrdinal, EngineOrdinal, PageTableLevel;
            DXGK_FAULT_ERROR_CODE FaultErrorCode;
            HANDLE FaultedProcessHandle;
        } DmaPageFaulted;
        struct {
            unsigned VidPnTargetId, PhysicalAdapterMask, MultiPlaneOverlayVsyncInfoCount;
            DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 *pMultiPlaneOverlayVsyncInfo;
            ULONGLONG GpuFrequency, GpuClockCounter;
        } CrtcVsyncWithMultiPlaneOverlay2;
    };
    struct { UINT Value; } Flags;       /* DXGKCB_NOTIFY_INTERRUPT_DATA_FLAGS */
} DXGKARGCB_NOTIFY_INTERRUPT_DATA;
#define WddmDdiSetVidPnSourceAddress 0
#define WddmDdiDestroyAllocation 1
#define WddmDdiControlInterrupt 2
#define WddmDdiControlInterrupt2 3
#define RtlZeroMemory(p,n) memset(p,0,n)
#define BC250_WDDM_SEGMENT_VRAM 1u
#define BC250_WDDM_SEGMENT_APERTURE 2u
// DXGK_SETVIDPNSOURCEADDRESS_FLAGS, in the DECLARATION ORDER of the WDK's shared/d3dkmddi.h (10.0.26100,
// around line 6213). The order is the ABI and the trailing comments in that header are not: they give
// 0x00000010 for both FlipStereoTemporaryMono and FlipStereoPreferRight and are shifted by one bit from
// there on, while Reserved:23 after nine named bits fixes the layout. The driver therefore reads these as
// bitfields and never as transcribed masks, and FlipFlagBits() below asserts what this copy comes out as,
// so a transcription error in this fixture cannot pass either. Context and ContextCount: the contexts the flip
// call carries (E5's node, WddmFlipNode), 1 + D3DDDI_MAX_BROADCAST_CONTEXT (shared/d3dukmdt.h, 64) of them.
typedef union {
    struct {
        unsigned ModeChange:1;
        unsigned FlipImmediate:1;
        unsigned FlipOnNextVSync:1;
        unsigned FlipStereo:1;
        unsigned FlipStereoTemporaryMono:1;
        unsigned FlipStereoPreferRight:1;
        unsigned SharedPrimaryTransition:1;
        unsigned IndependentFlipExclusive:1;
        unsigned MoveFlip:1;
        unsigned Reserved:23;
    };
    unsigned Value;
} DXGK_SETVIDPNSOURCEADDRESS_FLAGS;
typedef struct {
    HANDLE hAllocation;
    unsigned VidPnSourceId, PrimarySegment;
    PHYSICAL_ADDRESS PrimaryAddress;
    UINT ContextCount;
    HANDLE Context[1 + 64];
    DXGK_SETVIDPNSOURCEADDRESS_FLAGS Flags;
    UINT Duration;
} DXGKARG_SETVIDPNSOURCEADDRESS;
typedef NTSTATUS DXGKDDI_SETVIDPNSOURCEADDRESS(const HANDLE, const DXGKARG_SETVIDPNSOURCEADDRESS*);
/* BD-307: the MPO3 DDIs' arguments (shared/d3dkmddi.h 10.0.26100, lines 6248-6600 and 6781-6818), the members the
 * driver reads, in their declaration order. The bit fields are the WDK's; Plane3InputFlagBits() asserts them. Rotation
 * and ColorSpaceType are the enums' values as UINT (D3DDDI_ROTATION_IDENTITY 1, RGB_FULL_G22_NONE_P709 0). */
typedef struct { LONG left, top, right, bottom; } RECT;
typedef int BOOL;
#define D3DDDI_ROTATION_IDENTITY 1u
#define D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 0u
/* The left-sited YCbCr colour spaces of D3DDDI_COLOR_SPACE_TYPE (shared/d3dukmdt.h 10.0.26100). */
#define D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601 6u
#define D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 7u
#define D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709 8u
#define D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 9u
/* DXGK_MULTIPLANE_OVERLAY_FLAGS (shared/d3dkmddi.h 295-311 below WDDM 3.0): the two mirror bits, then reserved. */
typedef struct { union { struct { UINT VerticalFlip:1; UINT HorizontalFlip:1; UINT Reserved:30; }; UINT Value; }; } DXGK_MULTIPLANE_OVERLAY_FLAGS;
#define DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR 1u
#define DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_HIGH 2u
typedef struct {
    DXGK_MULTIPLANE_OVERLAY_FLAGS Flags;
    RECT SrcRect, DstRect, ClipRect;
    UINT Rotation;
    union { struct { UINT AlphaBlend:1; UINT Reserved:31; }; UINT Value; } Blend;
    UINT ColorSpaceType, StretchQuality, SDRWhiteLevel, DirtyRectCnt;
    const RECT *pDirtyRects;
} DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3;
typedef struct { struct { UINT Value; } Flags; RECT SrcRect, DstRect; UINT Rotation; } DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION;
typedef struct { HANDLE hContext, hAllocation; unsigned short SegmentId; PHYSICAL_ADDRESS SegmentAddress; } DXGK_PRIMARYCONTEXTDATA;
typedef struct {
    UINT LayerIndex;
    ULONGLONG PresentId;
    union {
        struct {
            UINT Enabled:1; UINT FlipImmediate:1; UINT FlipOnNextVSync:1; UINT SharedPrimaryTransition:1;
            UINT IndependentFlipExclusive:1; UINT FlipImmediateNoTearing:1; UINT Reserved:26;
        };
        UINT Value;
    } InputFlags;
    union {
        struct { UINT FlipConvertedToImmediate:1; UINT PostPresentNeeded:1; UINT HsyncInterruptCompletion:1; UINT Reserved:29; };
        UINT Value;
    } OutputFlags;
    UINT MaxImmediateFlipLine, ContextCount;
    DXGK_PRIMARYCONTEXTDATA **ppContextData;
    UINT DriverPrivateDataSize;
    void *pDriverPrivateData;
    DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3 PlaneAttributes;
} DXGK_MULTIPLANE_OVERLAY_PLANE3;
typedef struct {
    unsigned short RedPrimary[2];
    unsigned short GreenPrimary[2];
    unsigned short BluePrimary[2];
    unsigned short WhitePoint[2];
    unsigned int MaxMasteringLuminance;
    unsigned int MinMasteringLuminance;
    unsigned short MaxContentLightLevel;
    unsigned short MaxFrameAverageLightLevel;
} D3DDDI_HDR_METADATA_HDR10;
typedef enum {
    D3DDDI_HDR_METADATA_TYPE_NONE = 0,
    D3DDDI_HDR_METADATA_TYPE_HDR10 = 1
} D3DDDI_HDR_METADATA_TYPE;
typedef struct {
    D3DDDI_HDR_METADATA_TYPE Type;
    UINT Size;
    void *pMetaData;
} DXGK_HDR_METADATA;
typedef struct {
    unsigned VidPnSourceId;
    struct { UINT Value; } InputFlags, OutputFlags;
    UINT PlaneCount;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 **ppPlanes;
    DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION *pPostComposition;
    UINT Duration;
    DXGK_HDR_METADATA *pHDRMetaData;
    UINT64 TargetFlipTime;
} DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3;
typedef struct { unsigned VidPnTargetId; UINT PhysicalAdapterMask; DWORD LayerIndex; ULONGLONG PresentID; } DXGKARG_POSTMULTIPLANEOVERLAYPRESENT;
typedef struct { HANDLE hAllocation; unsigned VidPnSourceId; UINT LayerIndex; DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3 PlaneAttributes; } DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2;
typedef struct { unsigned VidPnSourceId; DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION PostComposition; } DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION_WITH_SOURCE;
typedef struct {
    UINT PlaneCount;
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 **ppPlanes;
    UINT PostCompositionCount;
    DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION_WITH_SOURCE **ppPostComposition;
    BOOL Supported;
    union { struct { UINT FailingPlane:4; UINT TryAgain:1; UINT Reserved:27; }; UINT Value; } ReturnInfo;
} DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3;
typedef NTSTATUS DXGKDDI_CHECKMULTIPLANEOVERLAYSUPPORT3(const HANDLE, DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3*);
typedef NTSTATUS DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3(const HANDLE, DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3*);
typedef NTSTATUS DXGKDDI_POSTMULTIPLANEOVERLAYPRESENT(const HANDLE, const DXGKARG_POSTMULTIPLANEOVERLAYPRESENT*);
#define DXGK_MULTIPLANE_OVERLAY_VIDEO_FRAME_FORMAT_PROGRESSIVE 0u
#define DXGK_MULTIPLANE_OVERLAY_STEREO_FORMAT_MONO 0u
#define DXGK_MULTIPLANE_OVERLAY_STEREO_FLIP_NONE 0u
typedef struct {
    DXGK_MULTIPLANE_OVERLAY_FLAGS Flags;
    RECT SrcRect, DstRect, ClipRect;
    UINT Rotation;
    union { struct { UINT AlphaBlend:1; UINT Reserved:31; }; UINT Value; } Blend;
    UINT VideoFrameFormat, ColorSpaceType, StereoFormat;
    BOOL StereoLeftViewFrame0, StereoBaseViewFrame0;
    UINT StereoFlipMode, StretchQuality;
} DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES2;
typedef struct {
    HANDLE hAllocation;
    unsigned VidPnSourceId;
    UINT LayerIndex;
    DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES2 PlaneAttributes;
} DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE;
typedef struct {
    UINT PlaneCount;
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE *pPlanes;
    BOOL Supported;
    union { struct { UINT FailingPlane:4; UINT TryAgain:1; UINT Reserved:27; }; UINT Value; } ReturnInfo;
} DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT2;
typedef NTSTATUS DXGKDDI_CHECKMULTIPLANEOVERLAYSUPPORT2(const HANDLE, DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT2*);
typedef struct {
    UINT LayerIndex;
    BOOL Enabled;
    UINT AllocationSegment;
    PHYSICAL_ADDRESS AllocationAddress;
    HANDLE hAllocation;
    DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES2 PlaneAttributes;
} DXGK_MULTIPLANE_OVERLAY_PLANE2;
typedef struct {
    UINT ContextCount;
    HANDLE Context[1 + 64];
    DXGK_SETVIDPNSOURCEADDRESS_FLAGS Flags;
    unsigned VidPnSourceId;
    UINT PlaneCount;
    DXGK_MULTIPLANE_OVERLAY_PLANE2 *pPlanes;
    UINT Duration;
} DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY2;
typedef NTSTATUS DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY2(const HANDLE, const DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY2*);
/* BD-223 (T004): DXGKARG_GETMULTIPLANEOVERLAYCAPS (shared/d3dkmddi.h 10.0.26100, line 6695) and
 * DXGKARG_GETPOSTCOMPOSITIONCAPS (line 6720), the caps a WDDM 2.2 KMD answers in place of the compositor's
 * user-mode entries. */
typedef struct {
    union {
        struct {
            UINT Rotation:1; UINT RotationWithoutIndependentFlip:1; UINT VerticalFlip:1; UINT HorizontalFlip:1;
            UINT StretchRGB:1; UINT StretchYUV:1; UINT BilinearFilter:1; UINT HighFilter:1;
            UINT Shared:1; UINT Immediate:1; UINT Plane0ForVirtualModeOnly:1; UINT Reserved:21;
        };
        UINT Value;
    };
} DXGK_MULTIPLANEOVERLAYCAPS;
typedef struct {
    unsigned VidPnSourceId;
    UINT MaxPlanes, MaxRGBPlanes, MaxYUVPlanes;
    DXGK_MULTIPLANEOVERLAYCAPS OverlayCaps;
    float MaxStretchFactor, MaxShrinkFactor;
} DXGKARG_GETMULTIPLANEOVERLAYCAPS;
typedef NTSTATUS DXGKDDI_GETMULTIPLANEOVERLAYCAPS(const HANDLE, DXGKARG_GETMULTIPLANEOVERLAYCAPS*);
typedef struct { unsigned VidPnSourceId; float MaxStretchFactor, MaxShrinkFactor; } DXGKARG_GETPOSTCOMPOSITIONCAPS;
typedef NTSTATUS DXGKDDI_GETPOSTCOMPOSITIONCAPS(const HANDLE, DXGKARG_GETPOSTCOMPOSITIONCAPS*);
/* The part of DXGKARG_PRESENT that WddmPresentDmaFlip reads: DXGK_PRESENTFLAGS in the WDK's declaration order
 * (shared/d3dkmddi.h 10.0.26100, Blt 0x1, ColorFill 0x2, Flip 0x4, FlipWithNoWait 0x8), the DMA buffer and its size. */
typedef struct {
    union {
        struct {
            unsigned Blt:1;
            unsigned ColorFill:1;
            unsigned Flip:1;
            unsigned FlipWithNoWait:1;
            unsigned Reserved:28;
        };
        unsigned Value;
    } Flags;
    void *pDmaBuffer;
    unsigned DmaSize;
} DXGKARG_PRESENT;
/* The graphics kernel's three callbacks the flip path makes (dispmprt.h): the section on an interrupt message, the
 * notification, and the DPC request. */
typedef BOOLEAN (*PKSYNCHRONIZE_ROUTINE)(PVOID);
typedef NTSTATUS (*TEST_SYNCHRONIZE_EXECUTION)(HANDLE, PKSYNCHRONIZE_ROUTINE, PVOID, ULONG, BOOLEAN*);
typedef void (*TEST_NOTIFY_INTERRUPT)(HANDLE, const DXGKARGCB_NOTIFY_INTERRUPT_DATA*);
typedef BOOLEAN (*TEST_QUEUE_DPC)(HANDLE);
/* BD-170: wddm.c's record of one CRTC_VSYNC call of ControlInterrupt. */
#define BC250_WDDM_VSYNC_CONTROL_EVENTS 16u
typedef struct { LONG Call; BOOLEAN On; LONGLONG Qpc; LONGLONG Owed; } BC250_WDDM_VSYNC_CONTROL;
/* BD-170 r6: wddm.c's W-u record and the summary's copy of the records. */
#define BC250_WDDM_WU_RECORDS 8u
typedef struct {
    LONG Record; ULONG Code; ULONGLONG Request; ULONG Flags; ULONG SourceId; ULONG Generation; ULONG Writer; ULONG Deposit;
    BOOLEAN Unblank; ULONG End; LONGLONG DepositQpc; LONG ToEndUs;
} BC250_WDDM_WU_RECORD;
typedef struct { LONG Next; LONG ToEndMaxUs; BC250_WDDM_WU_RECORD Records[BC250_WDDM_WU_RECORDS]; } BC250_WDDM_WU_COPY;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
/* BD-170 r6, the lab flavour's witnesses: bc250kmd.h's arm and read, wddm.c's record and copy. */
typedef struct { NTSTATUS Status; ULONG InterruptBefore, InterruptCleared, PendingBefore, PendingAfter; BOOLEAN Fresh; } BC250_DCN_WITNESS_ARM;
typedef struct {
    ULONG Interrupt; BOOLEAN Event; ULONG Low1, High1, High2, Low2; ULONGLONG Earliest1, Earliest2;
} BC250_DCN_WITNESS_READ;
#define BC250_WDDM_WITNESS_RECORDS 16u
typedef struct {
    LONG Request; ULONG Generation, Flags, Outcome, Result; BOOLEAN Q, Fresh, E, R1, R2; NTSTATUS ArmStatus, ReadStatus;
    ULONGLONG Card, Physical, Earliest1, Earliest2; ULONG InterruptBefore, InterruptCleared, Interrupt;
    ULONG PendingBefore, PendingAfter;
    ULONG Low1, High1, High2, Low2;
} BC250_WDDM_WITNESS_RECORD;
typedef struct {
    LONG Requests, ReadFailed, Stale, Qe, Qr, Er, Order, Lost, Kept;
    BC250_WDDM_WITNESS_RECORD Records[BC250_WDDM_WITNESS_RECORDS];
    BC250_WDDM_WITNESS_RECORD Last;
} BC250_WDDM_WITNESS_COPY;
#endif
typedef UINT D3DDDI_VIDEO_PRESENT_TARGET_ID;
static LONG InterlockedCompareExchange(volatile LONG *p,LONG value,LONG compare);
#define ReadAcquire(p) (*(const volatile LONG*)(p))
static LONG InterlockedExchange(volatile LONG *p,LONG value);
#include "source_scanout.h"
#include "otg_vsync.h"    /* per-source and per-OTG VSync state, as the driver has it */
typedef struct {
    ULONG SourceCount;
    BC250_SOURCE_SCANOUT Source[BC250_SCANOUT_SOURCES];
    volatile LONG Flips, FlipsAboveDispatch, VSyncReports, ReportFailures;
    volatile LONG ImmediatePromotions, DmaFlipsRefused;     /* BD-170 */
    volatile LONG ExclusiveRefused, ExclusiveFailed;
    volatile LONG WriterBusy;
    volatile LONG WriterBusyByKind[BC250_WRITER_KINDS];
    /* BD-195: every FALSE answer of WddmPrimaryExclusiveBeginClaim, by kind, and the last one's site. */
    volatile LONG WriterRefused;
    volatile LONG WriterRefusedByKind[BC250_WRITER_KINDS];
    ULONG WriterRefusedKind, WriterRefusedSite, WriterRefusedAnswer;
    NTSTATUS WriterRefusedStatus;
    volatile LONG WriterBridgePrograms, WriterBridgeRetired, WriterBridgeFailures;
    volatile LONG WriterRecovery;
    volatile LONG Faulting;
    ULONG FaultCode;
    UINT FaultNode;
    NTSTATUS FaultBlank;
    volatile LONG FaultNotify, FaultDrain, FaultDrainReads;
    volatile LONG FlipEdges[BC250_FLIP_EDGES];
    volatile LONG FlipResults[BC250_FLIP_RESULTS];
    volatile LONG FlipFaults, FaultNotified, FaultNotifyFailed;
    volatile LONG WriterFaulting, WriterHigh, WriterSyncFailed, LowSyncFailed;
    volatile LONG DepositsResumed, EndPrograms, OwedInvalidated, OwedReported, FlipFlushes, DestroyUnsynchronized;
    volatile LONG OwedRetired;
    volatile LONG FlipLockedMaxUs;
    volatile LONG WuRecordNext, WuToEndMaxUs;
    BC250_WDDM_WU_RECORD WuRecords[BC250_WDDM_WU_RECORDS];
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    volatile LONG WitnessRequests, WitnessReadFailed, WitnessStale, WitnessQe, WitnessQr, WitnessEr, WitnessOrder;
    volatile LONG WitnessLost, WitnessKept;
    BC250_WDDM_WITNESS_RECORD WitnessRecords[BC250_WDDM_WITNESS_RECORDS];
    BC250_WDDM_WITNESS_RECORD WitnessLast;
#endif
    volatile LONG VSyncControlCalls, VSyncControlOn, VSyncControlOff;
    BC250_WDDM_VSYNC_CONTROL VSyncControl[BC250_WDDM_VSYNC_CONTROL_EVENTS];
    LARGE_INTEGER VSyncLast, VSyncFrequency;
    volatile LONG64 RingGapLastVsyncQpc;    /* C48's stamp of the last hardware vblank */
    volatile LONG RingGapVsyncStampsTimer, VSyncTicks;
    volatile LONG ScanoutFlips, ScanoutRequests, ScanoutAdmits[BC250_SCANOUT_STATUSES], ScanoutNotes, ScanoutTeardowns;
    /* M15.14 increment 2: the OS's own flip mode, per bit, for every accepted address call. */
    volatile LONG ScanoutFlipFlags[4];
    volatile LONG ScanoutFlipsByFormat[BC250_PLANE_FORMATS];   /* M15.14: written flips by plane format */
    BOOLEAN ScanoutAdmitGate;       /* EnableScanoutAdmit, absent = on (WddmStart) */
    volatile LONG VSyncEnabled;
    volatile LONG VSyncOwedWhileDisabled;
    unsigned VSyncTargetId;
    /* BD-307: plane 0 of the MPO3 DDIs (wddm.c says what each field is). */
    volatile LONG Mpo3Checks[BC250_MPO3_VERDICTS];
    volatile LONG Mpo3Flips, Mpo3Kept, Mpo3Empty, Mpo3Refused, Mpo3Failed, Mpo3Converted;
    volatile LONG Mpo3FrameTimes[3], Mpo3FrameTimeLast, Mpo3FrameTimeOwn, Mpo3NoTearing;
    volatile LONG Mpo3Reports, Mpo3ReportsEmpty, Mpo3PostPresents, Mpo3Notes;
    volatile LONG Mpo3Retries;
    volatile LONG Mpo3FlipVerdicts[BC250_MPO3_VERDICTS];
    volatile LONG Mpo3FlipOddTaken;
    BC250_MPO3_PLANE Mpo3FlipOdd;
    ULONG ScaledPlane;              /* BD-223: LabScaledPlane, which the caps DDI reads for its lab bit */
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    volatile LONG PlaneChecks[BC250_PLANE_VERDICTS];
    volatile LONG PlaneChecksOff;
    volatile LONG PlaneSets, PlaneSetsScaled, PlaneSetsRefused, PlaneSetsUnapproved;
    volatile LONG PlaneNotes;
#endif
    volatile LONG Mpo3PlaneChecks[BC250_PLANE_VERDICTS];   /* BD-223 Part S: Check3's scaled planes by verdict */
    volatile LONG Mpo3ChecksScaled;
    volatile LONG Mpo3SetsScaled, Mpo3SetsUnapproved;
    BOOLEAN Stopping;
} BC250_WDDM;
#include "power_phase.h"
/* BD-170: bc250kmd.h's immediate-flip record, for the summary's copy of it (WddmImmediateRecordCopy). */
#define BC250_DCN_IMMEDIATE_RECORDS 8u
#define BC250_DCN_IMMEDIATE_READS 3u
typedef struct {
    volatile LONG Version; LONG Sequence; ULONG Generation; ULONG Outcome; ULONG Flags;
    ULONGLONG CardAddress; ULONGLONG Physical; ULONGLONG Observed; LONG ReadStatus; ULONG Samples;
    ULONG Frame; ULONG PositionBefore; ULONG PositionAfter; ULONG Control;
    LONG ProgramUs; LONG FirstUs; LONG ClearUs; LONG DoneUs; LONG EndUs;
} BC250_DCN_IMMEDIATE_RECORD;
typedef struct {
    struct {ULONG Width,Height,Pitch;} Post,RuntimePost;
    BOOLEAN RuntimePostValid;
    volatile LONG RuntimeDisplayChanged;    /* BD-223: a runtime mode change committed (WddmPlaneRequestOf) */
    volatile LONG CommitBlankPending;
    volatile LONG RetainedPowerPhase;
    BC250_WDDM *Wddm;
    ULONG PciId;
    const BC250_DCN_CAPS* DcnCaps;
    BC250_DISPLAY_BACKEND DisplayBackend;
    ULONG WddmLevel;
    ULONG DcnCurrentPitch, DcnFirmwarePitch, DcnPlaneFormat;
    BOOLEAN DcnFirmwareKnown, DcnPlaneFormats;
    volatile ULONG *Mmio;
    // M15.14: the two bases the card address is translated through. The scan-out clause refuses a
    // candidate when either is not page aligned, because the predicate's 4 KiB test is on the card
    // address and the plane is given the physical one.
    ULONGLONG VramMcBase;
    PHYSICAL_ADDRESS VramPhysical;
    int VidPnFlipEnabled;
    struct {
        HANDLE DeviceHandle;
        TEST_SYNCHRONIZE_EXECUTION DxgkCbSynchronizeExecution;
        TEST_NOTIFY_INTERRUPT DxgkCbNotifyInterrupt;
        TEST_QUEUE_DPC DxgkCbQueueDpc;
    } Dxgk;
    volatile LONG DcnVsyncDeferred, DcnVsyncOldBufferReports, DcnVsyncStaleEpoch;
    volatile LONG OtgActiveMask;
    BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
    volatile LONG DcnVsyncSkipOddGeneration, DcnVsyncSkipReadFailure, DcnVsyncSkipSameAddress, DcnVsyncSkipChangedGeneration;
    volatile LONG64 DcnVsyncSkipOddGenerationTime, DcnVsyncSkipReadFailureTime, DcnVsyncSkipSameAddressTime,
        DcnVsyncSkipChangedGenerationTime, DcnVsyncNotifyTime;
    BC250_DCN_IMMEDIATE_RECORD DcnImmediateRecords[BC250_DCN_IMMEDIATE_RECORDS];
    LONGLONG DcnQpcFrequency;           /* 1 MHz here: one tick of the stub is 1 us */
    volatile LONG CommittedHdr10, CommittedWireBpc;
    volatile ULONG CommittedSourceFormat;
    volatile LONG CommittedVrrActive, LastProgrammedVTotalMin, LastProgrammedVTotalMax;
    ULONG PendingVrrVTotalMin, PendingVrrVTotalMax;
    const BC250_DEVICE_PROFILE* Profile;
    ULONG GpuCounterFreqKhz;
    BC250_CLOCK_TSC_DESC ClockTsc;
    BC250_VRR_RANGE CommittedVrrRange;
    BC250_TARGET_TIMING CommittedVrrTiming;
    volatile LONG MpoCapsCalls;
    BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
} BC250_DEVICE;
static ULONG ReadULongNoFence(const volatile ULONG* p) { return *p; }
static unsigned pipe0_writes;
static unsigned hdr_meta_calls;
static BOOLEAN hdr_meta_active;
static BC250_HDR10_METADATA hdr_meta_last;
static void ConnectorQueueHdrMeta(BC250_DEVICE* d, BOOLEAN active, const BC250_HDR10_METADATA* meta)
{
    (void)d;
    ++pipe0_writes;
    hdr_meta_calls++;
    hdr_meta_active = active;
    if (meta) hdr_meta_last = *meta;
    else memset(&hdr_meta_last, 0, sizeof(hdr_meta_last));
}
static ULONG vrr_state;             /* the last state that the flip path gave to the monitor packet */
static void ConnectorQueueVrrState(BC250_DEVICE* d, ULONG state, ULONG fixedHz)
{ (void)d; (void)fixedHz; ++pipe0_writes; vrr_state = state; }
static NTSTATUS DcnUpdateVrrDrr(BC250_DEVICE* d, ULONG vMin, ULONG vMax)
{ (void)d; (void)vMin; (void)vMax; ++pipe0_writes; return STATUS_SUCCESS; }
/* Display modes (bc250kmd.h): the source size is the committed mode when one is set, else the inherited mode.
 * This fixture commits no mode, so the source size is always the inherited one. */
static ULONG DisplaySourceWidth(const BC250_DEVICE *d){return d->Post.Width;}
static ULONG DisplaySourceHeight(const BC250_DEVICE *d){return d->Post.Height;}
#define BC250_WDDM_MAGIC_ALLOCATION 123
#define BC250_WDDM_MAGIC_RESOURCE 124
#define BC250_WDDM_MAGIC_CONTEXT 125
#define BC250_WDDM_NODE_3D 0u
#define BC250_WDDM_NODE_COUNT_MAX 2u
#define BC250_WDDM_LOG_CALLS 8
#define BC250_PJ_FLAG_UMD_ALLOCATION 1u
#define D3DDDIFMT_A8R8G8B8 21
#define D3DDDIFMT_X8R8G8B8 22
#define D3DDDIFMT_A8B8G8R8 32
#define D3DDDIFMT_A2B10G10R10 31
#define D3DDDIFMT_A8 28
#define D3DDDIFMT_A16B16G16R16F 113
/* Serial: adapter-unique, nonzero, never reused (wddm.c, WddmNewObject under the lock). The teardown record
 * holds it instead of the object's address, so a value that outlived its object cannot match a later object
 * allocated where the old one was. NodeOrdinal: a context's node. */
typedef struct {ULONG Magic; ULONGLONG Serial; int UmdAlloc; struct {ULONG Width,Height,Pitch,Format;ULONGLONG Size;} Allocation;
    int ScanoutRequested,Scannable; ULONG ScanoutWidth,ScanoutHeight,ScanoutPitch,ScanoutFormat; ULONGLONG UmdBytes;
    ULONGLONG UmdRequestedVa,UmdGemFlags; ULONG CreatorProcessId,UmdBlobVersion; UINT NodeOrdinal;} BC250_WDDM_OBJECT;
static BC250_WDDM_OBJECT* WddmObject(HANDLE h,ULONG magic){BC250_WDDM_OBJECT *a=h;return a && a->Magic==magic?a:NULL;}
typedef struct {
    UINT NumAllocations;
    HANDLE *pAllocationList, hResource;
    struct { int DestroyResource; } Flags;
} DXGKARG_DESTROYALLOCATION;
#define CHECK(x) do { ++checks; if(!(x)){++fails;printf("FAIL line %d: %s\n",__LINE__,#x);} } while(0)
static unsigned checks,fails;
/* L. in_lock: a section's routine or the high entry is running. No test exempts a protected operation from L.
 * sync_refusals: the next sections the callback refuses. sync_refuse_at: refuse the exact numbered section,
 * including a later stage of a multi-section operation. before_section: work another processor finishes just
 * before the next section takes L, once. */
static int irq,in_lock;
static unsigned syncs,sync_refusals,sync_refuse_at;
static int sync_no_callback,sync_fail_after_callback;
static PKSYNCHRONIZE_ROUTINE sync_refuse_routine;
static void (*before_section)(BC250_DEVICE*);
static PKSYNCHRONIZE_ROUTINE after_section_routine;
static void (*after_section)(BC250_DEVICE*);
/* What the graphics kernel was told: CRTC_VSYNC reports (the last address), DMA_PAGE_FAULTED notifications (the last
 * payload), and DPC requests. */
static unsigned reports,faults_notified,dpcs;
static LONGLONG reported;
static UINT reported_target;
static BOOLEAN hw_otg_active = TRUE;
static BOOLEAN TestOtgHwActive(const BC250_DEVICE *d)
{
    if (d != NULL && d->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4) return hw_otg_active;
    return TRUE;
}
#define WDDM_OTG_HW_ACTIVE_TEST_HOOK TestOtgHwActive
/* BD-407: the addresses of the CRTC_VSYNC reports in their order, for the exactly-once rule. */
#define REPORT_HISTORY 256u
static LONGLONG history[REPORT_HISTORY];
static UINT history_target[REPORT_HISTORY];
static unsigned history_n;
static unsigned ReportsOf(LONGLONG address)
{unsigned n=0,i;for(i=0;i<history_n;i++)n+=history[i]==address;return n;}
/* BD-307: CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 reports with plane 0 (the last PresentId) and without a plane. */
static unsigned mpo_reports,mpo_empty,mpo_target;
static ULONGLONG mpo_id,mpo_gpu_freq,mpo_gpu_counter;
/* BD-412 / BD-439: descriptor-scoped golden TSC mock matching production mmio.c MmioReadClockTsc. */
#define TEST_PHX_SMUIO_BASE1_DW 0x16A00ul
static ULONG tsc_hi,tsc_lo,phx_tsc_hi,phx_tsc_lo;
static int tsc_fail;
static unsigned tsc_mmio_reads;
static NTSTATUS MmioReadClockTsc(const BC250_DEVICE *d,ULONG offset,ULONG *value)
{
    ++tsc_mmio_reads;
    *value=0;
    if(d==NULL || d->Mmio==NULL || tsc_fail) return STATUS_DEVICE_NOT_READY;
    if(d->ClockTsc.MmioValid==0u) return STATUS_ACCESS_DENIED;
    if(offset!=d->ClockTsc.UpperByteOffset && offset!=d->ClockTsc.LowerByteOffset) return STATUS_ACCESS_DENIED;
    if(offset==BC250_REG_SMUIO_GOLDEN_TSC_COUNT_UPPER_Cyan_Skillfish){*value=tsc_hi;return STATUS_SUCCESS;}
    if(offset==BC250_REG_SMUIO_GOLDEN_TSC_COUNT_LOWER_Cyan_Skillfish){*value=tsc_lo;return STATUS_SUCCESS;}
    if(offset==(TEST_PHX_SMUIO_BASE1_DW + BC250_SMUIO_13_0_6_GOLDEN_TSC_UPPER_DW) * 4ul){*value=phx_tsc_hi;return STATUS_SUCCESS;}
    if(offset==(TEST_PHX_SMUIO_BASE1_DW + BC250_SMUIO_13_0_6_GOLDEN_TSC_LOWER_DW) * 4ul){*value=phx_tsc_lo;return STATUS_SUCCESS;}
    return STATUS_ACCESS_DENIED;
}
static DXGKARGCB_NOTIFY_INTERRUPT_DATA fault_data;
static unsigned arms,logs,stalls1,stalls10,delays,stall_release_at,delay_release_at,delay_fault_at;
static LONGLONG delay_qpc_step,qpc_jump_delta;
static int qpc_frozen,qpc_jump_arm;
static BC250_WDDM *delay_wddm;
static NTSTATUS TestSync(HANDLE h,PKSYNCHRONIZE_ROUTINE routine,PVOID context,ULONG message,BOOLEAN *returned)
{
    const int level=irq;
    CHECK(h!=NULL && message==0 && !in_lock && irq<=DISPATCH_LEVEL);
    ++syncs;
    if(sync_no_callback){sync_no_callback=0;*returned=FALSE;return STATUS_SUCCESS;}
    if(sync_refusals){--sync_refusals;return STATUS_UNSUCCESSFUL;}
    if(sync_refuse_at==syncs){sync_refuse_at=0;return STATUS_UNSUCCESSFUL;}
    if(sync_refuse_routine==routine){sync_refuse_routine=NULL;return STATUS_UNSUCCESSFUL;}
    if(before_section){void (*first)(BC250_DEVICE*)=before_section;before_section=NULL;first((BC250_DEVICE*)h);}
    in_lock=1;irq=TEST_DIRQL;
    *returned=routine(context);
    in_lock=0;irq=level;
    if(sync_fail_after_callback){--sync_fail_after_callback;return STATUS_UNSUCCESSFUL;}
    if(after_section && after_section_routine==routine){
        void (*next)(BC250_DEVICE*)=after_section;after_section=NULL;after_section_routine=NULL;next((BC250_DEVICE*)h);
    }
    return STATUS_SUCCESS;
}
/* DxgkCbNotifyInterrupt must be called inside L (wddm.c's WddmNotifyRoutine), never reentrantly. */
static void TestNotify(HANDLE h,const DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    (void)h;
    CHECK(in_lock);
    if(data->InterruptType==DXGK_INTERRUPT_CRTC_VSYNC){reports++;reported=data->CrtcVsync.PhysicalAddress.QuadPart;
        reported_target=data->CrtcVsync.VidPnTargetId;
        if(history_n<REPORT_HISTORY){history[history_n]=reported;history_target[history_n]=reported_target;history_n++;}}
    else if(data->InterruptType==DXGK_INTERRUPT_DMA_PAGE_FAULTED){faults_notified++;fault_data=*data;}
    else if(data->InterruptType==DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2){
        /* BD-307: at most plane 0, with its layer and a PresentId; no plane means no pointer. */
        const unsigned count=data->CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount;
        const DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 *info=data->CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo;
        CHECK(count<=1 && (count==0)==(info==NULL));
        mpo_target=data->CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId;
        mpo_gpu_freq=data->CrtcVsyncWithMultiPlaneOverlay2.GpuFrequency;
        mpo_gpu_counter=data->CrtcVsyncWithMultiPlaneOverlay2.GpuClockCounter;
        if(count){CHECK(info->LayerIndex==0 && info->Flags.Value==0);++mpo_reports;mpo_id=info->PresentId;}
        else ++mpo_empty;
    }
    else CHECK(!"another interrupt type");
}
static BOOLEAN TestQueueDpc(HANDLE h){(void)h;++dpcs;return TRUE;}
static int KeGetCurrentIrql(void){return irq;}
static ULONGLONG KeQueryInterruptTime(void){return 1;}
/* GuardLog takes a spin lock: never inside L, never above DISPATCH_LEVEL. Its arguments are not evaluated here. */
static void TestLog(void){CHECK(!in_lock && irq<=DISPATCH_LEVEL);++logs;}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
static BOOLEAN composeWindows;
static BOOLEAN GuardLabComposeWindows(void) { return composeWindows; }
#endif
#define GuardLog(...) TestLog()
static ULONG programmed_pitch;
static ULONG programmed_vtotal_min,programmed_vtotal_max;   /* the frame length that the last written flip carried */
static ULONG programmed_format;     /* M15.14: the plane format the last written flip carried */
static unsigned freed,journaled,hardware,healthCompletions,pairedVsyncReports;
static ULONG healthSequence;
static NTSTATUS hardware_result;
/* hardware_wrote: a failing DcnFlipSourceAddress had run its write sequence (E5) rather than refused before it (A). */
static int hardware_wrote,pending,inject_update,inject_fallback_update;
static DXGKARG_SETVIDPNSOURCEADDRESS interleave_request;
static LONGLONG plane_card,displayed;
/* The teardown record a test requires while the plane is written (the lifetime tie), and how often it was seen. */
static LONGLONG expect_record;
static unsigned record_checked;
/* The state machine's display hardware: the HUBP drained readback (1, 0, or -1 for a failed read; or, with
 * hubp_drain_after, 0 until that read and 1 from it on), the OTG (1, 0, -1), and E5's blank request. */
static int hubp_state,otg_state;
/* BD-407: HUBP_BLANK_EN as DcnPlaneBlanked reads it (1, 0, or -1 for a failed read). */
static int plane_blanked;
/* begin_kind: the writer that the test's Begin names (a W-u record keeps it). */
static ULONG begin_kind;
static unsigned hubp_reads,hubp_drain_after,otg_reads,fault_blanks;
static NTSTATUS fault_blank_status;
#define BRIDGE_CARD 0xF00000ull
static unsigned bridge_writes;
static NTSTATUS bridge_result;
static BOOLEAN bridge_wrote;
static NTSTATUS bridge_retire_result;
static unsigned bridge_retires;
/* Whether the model makes a retire wait for a real latch, and whether the plane already held the reserved
 * surface when the bridge wrote it (the one case the driver retires without a latch). */
static BOOLEAN bridge_needs_latch,bridge_preheld;
static void (*retire_hook)(BC250_DEVICE*);
typedef struct {
    ULONGLONG Physical;
    ULONG Pitch;
    LONGLONG ProgramEndQpc;
    BOOLEAN Retired;
    BOOLEAN NoApplicationSource;
} BC250_DCN_WRITER_BRIDGE;
static LONG InterlockedCompareExchange(volatile LONG *p,LONG value,LONG compare){LONG old=*p;if(old==compare)*p=value;return old;}
static LONG InterlockedExchange(volatile LONG *p,LONG value){LONG old=*p;*p=value;return old;}
static LONGLONG InterlockedCompareExchange64(volatile LONGLONG *p,LONGLONG value,LONGLONG compare){LONGLONG old=*p;if(old==compare)*p=value;return old;}
/* Each write of a watched scan-out object counts when the generation of the primary is even at that moment. */
static volatile LONGLONG *watched_scanout;static volatile LONG *watched_sequence;static unsigned even_publishes;
static LONGLONG InterlockedExchange64(volatile LONGLONG *p,LONGLONG value)
{
    LONGLONG old=*p;
    if(watched_scanout!=NULL && p==watched_scanout && !(*watched_sequence&1)) ++even_publishes;
    *p=value;return old;
}
static LONG InterlockedIncrement(volatile LONG *p){return ++*p;}
static BC250_WDDM *WddmOf(HANDLE h){return ((BC250_DEVICE*)h)->Wddm;}
static int WddmFirstCalls(BC250_WDDM *w,int call){(void)w;(void)call;return 0;}
static void WddmVSyncArm(BC250_DEVICE *d,int on){(void)d;CHECK(on && irq<=DISPATCH_LEVEL && !in_lock);++arms;}
static int WddmStopping(BC250_WDDM *w){(void)w;return 0;}
/* C48: the vblank time the ring-gap accounting keys on. Counted here, not timed: what the fixture has to
 * prove is that it is taken for EVERY acknowledged vblank, before any of the deferral paths can return. */
static int ringGapVsyncs;
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *frequency);
static void WddmRingGapVsync(BC250_WDDM *w){++ringGapVsyncs;w->RingGapLastVsyncQpc=KeQueryPerformanceCounter(NULL).QuadPart;}
/* C50: a CRTC_VSYNC report owes the same DPC-level notification as any other, so this path has to count one. The stub
 * insists on the vsync flavour, because the only paired reports this fixture can produce are vblank ones. */
static void WddmPairingReport(BC250_WDDM *w,BOOLEAN vsync){(void)w;CHECK(vsync);++pairedVsyncReports;}
static BOOLEAN WddmReadCompletedPrimary(BC250_DEVICE*,BC250_SOURCE_SCANOUT*,ULONG,PHYSICAL_ADDRESS*,ULONG*,ULONG*);
static BC250_SOURCE_SCANOUT* FindOddSource(BC250_DEVICE *d)
{
    ULONG s;
    for(s=0;s<BC250_SCANOUT_SOURCES;s++)
        if(d->Wddm->Source[s].PrimarySequence&1) return &d->Wddm->Source[s];
    return NULL;
}
static NTSTATUS Bc250WddmSetVidPnSourceAddress(const HANDLE,const DXGKARG_SETVIDPNSOURCEADDRESS*);
typedef int KDPC;
#ifndef BC250_CHILD_UID
#define BC250_CHILD_UID 0x250001u
#endif
#ifndef UNREFERENCED_PARAMETER
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#endif
void WddmDcnVsync(BC250_DEVICE*);
void WddmFlipFaultDpc(BC250_DEVICE*);
void WddmFlipFlushed(BC250_DEVICE*);
/* The flip DDI as dxgmms2 calls it: at or below DISPATCH_LEVEL without L, above it inside L (facts M904). */
static NTSTATUS Flip(BC250_DEVICE *d,const DXGKARG_SETVIDPNSOURCEADDRESS *request)
{
    NTSTATUS status;
    if(irq<=DISPATCH_LEVEL) return Bc250WddmSetVidPnSourceAddress(d,request);
    CHECK(!in_lock);
    in_lock=1;status=Bc250WddmSetVidPnSourceAddress(d,request);in_lock=0;
    return status;
}
static void PagingJournalDestroy(const void* adapter,ULONGLONG va,HANDLE h,ULONGLONG bytes,unsigned flags,ULONG pid,ULONG version,ULONGLONG gem)
{(void)adapter;(void)va;(void)h;(void)bytes;(void)flags;(void)pid;(void)version;(void)gem;++journaled;}
static void WddmFreeObject(BC250_WDDM_OBJECT *o){if(o)++freed;}
#define PHYS(card) ((ULONGLONG)(card)+0x400000000ull)  /* the stub's translation of a card address */
static unsigned checks_at_vblank;
static unsigned immediate_writes,observed,pending_samples;
static int programmed_immediate;
/* BD-170: the outcomes DcnImmediateObserve reports (bc250kmd.h's BC250_DCN_IMMEDIATE_*); only DONE and DONE_LATE are P'. */
#define BC250_DCN_IMMEDIATE_DONE 1u
#define BC250_DCN_IMMEDIATE_DONE_LATE 2u
#define BC250_DCN_IMMEDIATE_PENDING 3u
#define BC250_DCN_IMMEDIATE_PRIMARY_OTHER 4u
#define BC250_DCN_IMMEDIATE_READ_FAILED 5u
#define BC250_DCN_IMMEDIATE_SUPERSEDED 6u
static ULONG observe_outcome=BC250_DCN_IMMEDIATE_DONE,observed_flags;
static LONGLONG observed_address,qpc=1000;
/* WddmFlipLocked reads QPC twice under L. The injected vblank runs outside L. */
static unsigned locked_qpc_reads;
static LONGLONG qpc_at_program;
/* One tick a call; frequency is 10 MHz when requested (WddmReadGpuClockDirql fallback). */
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *frequency)
{
    LARGE_INTEGER now;
    if(in_lock)++locked_qpc_reads;
    if(frequency)frequency->QuadPart=10000000;
    if(qpc_jump_arm){
        if(--qpc_jump_arm==0)qpc+=qpc_jump_delta;
    } else if(!qpc_frozen){
        ++qpc;
    }
    now.QuadPart=qpc;
    return now;
}
/* BD-223: the pipe shape of dcn.c. A full-size write puts the 1:1 shape back (shape_on 0); a shaped write leaves
 * its shape on the pipe. Both are read only inside L, by the transaction. */
static int shape_on;
static BC250_SCALER_PLAN shape_now;
static unsigned shaped_writes;
static BOOLEAN DcnPlaneShapeIs(const BC250_DEVICE *d,const BC250_SCALER_PLAN *shape)
{(void)d;CHECK(in_lock);return shape?(shape_on && memcmp(shape,&shape_now,sizeof(*shape))==0):!shape_on;}
static BOOLEAN DcnPlaneOnPipe(const BC250_DEVICE *d,const BC250_SCALER_PLAN *shape,ULONG pitch)
{CHECK(in_lock);return shape_on && memcmp(shape,&shape_now,sizeof(*shape))==0 && d->DcnCurrentPitch==pitch;}
static BOOLEAN DcnPlaneShapeCurrent(const BC250_DEVICE *d,BC250_SCALER_PLAN *shape)
{(void)d;CHECK(in_lock);*shape=shape_now;return shape_on;}
static BOOLEAN DcnFlipIsAddressOnly(const BC250_DEVICE *d,const BC250_SCALER_PLAN *shape,ULONG pitch,ULONG format);
/* BD-223 Part S: dcn.c's side of Check3's scaled plane. The pitch rule of a full-size flip is the inherited mode's;
 * the plane formats are open; DML answers dml_verdict, at PASSIVE_LEVEL outside L only, and keeps the last plan. */
typedef struct {
    NTSTATUS Status; int Result;
    ULONG Valid, DispClockKhz, DppClockKhz, BudgetDispKhz, BudgetDppKhz;
    ULONG VStartup, VReady, VUpdateOffset, VUpdateWidth;
    ULONG OtgVStartup, OtgVUpdateOffset;
} BC250_DCN_PLANE_CHECK;
static ULONG dml_verdict=BC250_PLANE_OK,dml_calls,dml_pitch,dml_bpp;
static unsigned dml_approved,dml_stamp,mode_stamp;
static BC250_PLANE_PLAN dml_plan;
static ULONG DcnPlanePitch(BC250_DEVICE *d){return d->Post.Pitch;}
static BOOLEAN DcnPlaneFormatsOpen(BC250_DEVICE *d){(void)d;return TRUE;}
static ULONG DcnPlaneCheck(BC250_DEVICE *d,const BC250_PLANE_PLAN *plan,ULONG pitch,ULONG bpp,BC250_DCN_PLANE_CHECK *out)
{
    (void)d;CHECK(!in_lock && irq==PASSIVE_LEVEL && !plan->Identity);
    memset(out,0,sizeof(*out));out->Status=STATUS_SUCCESS;out->Valid=1;
    dml_calls++;dml_plan=*plan;dml_pitch=pitch;dml_bpp=bpp;
    dml_approved=dml_verdict==BC250_PLANE_OK;dml_stamp=mode_stamp;
    return dml_verdict;
}
static BOOLEAN DcnPlaneApproved(BC250_DEVICE *d,const BC250_SCALER_PLAN *shape,ULONG pitch)
{
    (void)d;
    return dml_approved && dml_stamp==mode_stamp && pitch==dml_pitch &&
        memcmp(shape,&dml_plan.Scaler,sizeof(*shape))==0;
}
static NTSTATUS DcnFlipSourceAddressCore(BC250_DEVICE *d,ULONGLONG address,ULONG pitch,ULONG format,ULONGLONG bytes,
    BOOLEAN immediate,const BC250_SCALER_PLAN *shape,ULONGLONG *out,BOOLEAN *wrote)
{
    PHYSICAL_ADDRESS sample={-1};
    const BC250_PLANE_ENCODING *plane=Bc250PlaneEncoding(format);
    CHECK(in_lock);
    /* B1 zero-split-brain invariant: WddmFlipTransaction must never request immediate programming when the
     * hardware predicate says the flip is not address-only (otherwise DcnFlipSourceAddressShaped would demote
     * to VSync while WddmFlipTransaction still ran DcnImmediateObserve). */
    CHECK(!immediate || DcnFlipIsAddressOnly(d,shape,pitch,format));
    /* M15.14: every flip names a plane format with an encoding, and the pitch is whole pixels of it. */
    CHECK(plane!=NULL && plane && pitch%plane->BytesPerPixel==0 && pitch>=d->Post.Width*plane->BytesPerPixel);
    CHECK(bytes==(ULONGLONG)pitch*d->Post.Height);
    qpc_at_program=qpc;
    hardware++;
    ++pipe0_writes;
    /* The generation is odd while the plane is written: the lock-free completion read refuses it, and a vblank DPC on
     * another processor reports nothing and never waits for L. Its stamp is put back, so this check is no vblank. */
    {
        BC250_SOURCE_SCANOUT *odd=FindOddSource(d);
        CHECK(odd!=NULL && !WddmReadCompletedPrimary(d,odd,0u,&sample,NULL,NULL));
        CHECK(sample.QuadPart==-1);
        if(odd==&d->Wddm->Source[0])
        {
            LONG saved_ack[BC250_OTG_COUNT];
            ULONG k;
            const LONG64 stamp=d->Wddm->RingGapLastVsyncQpc;
            const unsigned before=reports,sections=syncs;
            const int held=in_lock,level=irq;
            for(k=1u;k<BC250_OTG_COUNT;k++){saved_ack[k]=d->Otg[k].PendingAckGen;d->Otg[k].PendingAckGen=0;}
            in_lock=0;irq=DISPATCH_LEVEL;
            Bc250OtgAckIsr(&d->Otg[0]);WddmDcnVsync(d);
            CHECK(reports==before && syncs==sections);
            in_lock=held;irq=level;
            for(k=1u;k<BC250_OTG_COUNT;k++) d->Otg[k].PendingAckGen=saved_ack[k];
            d->Wddm->RingGapLastVsyncQpc=stamp;
            ++checks_at_vblank;
        }
    }
    /* The lifetime tie: the teardown record names the new buffer before the plane is written with it, so a destroy
     * that reads it on another processor now waits for L and then restores. */
    if(expect_record){CHECK(d->Wddm->Source[0].ScanoutObject==expect_record);++record_checked;expect_record=0;}
    *wrote=NT_SUCCESS(hardware_result) || hardware_wrote;
    if(NT_SUCCESS(hardware_result)){plane_card=(LONGLONG)address;programmed_pitch=pitch;programmed_format=format;
        d->DcnCurrentPitch=pitch;d->DcnPlaneFormat=format;shape_on=0;
        programmed_vtotal_min=d->PendingVrrVTotalMin;programmed_vtotal_max=d->PendingVrrVTotalMax;
        programmed_immediate=immediate;if(immediate)++immediate_writes;if(out)*out=PHYS(address);}
    return hardware_result;
}
/* The shaped write: every check of the full-size write, at the shape's source size (the allocation is that size). */
static NTSTATUS DcnFlipSourceAddressShaped(BC250_DEVICE *d,ULONGLONG address,ULONG pitch,ULONG format,ULONGLONG bytes,
    BOOLEAN immediate,const BC250_SCALER_PLAN *shape,ULONGLONG *out,BOOLEAN *wrote)
{
    const ULONG width=d->Post.Width,height=d->Post.Height;
    NTSTATUS status;
    /* Match dcn.c: a null shape is the full-size path. */
    if(!shape)return DcnFlipSourceAddressCore(d,address,pitch,format,bytes,immediate,NULL,out,wrote);
    CHECK(shape->Scaling==BC250_SCALING_PLANE);
    d->Post.Width=shape->SourceWidth;d->Post.Height=shape->SourceHeight;
    status=DcnFlipSourceAddressCore(d,address,pitch,format,bytes,immediate,shape,out,wrote);
    d->Post.Width=width;d->Post.Height=height;
    if(NT_SUCCESS(status)){shape_on=1;shape_now=*shape;++shaped_writes;}
    return status;
}
typedef struct _BC250_FLIP_REQ {
    ULONGLONG CardAddress;
    ULONGLONG AllocationBytes;
    const BC250_SCALER_PLAN *Shape;
    ULONG Pitch;
    ULONG PlaneFormat;
    BOOLEAN Immediate;
} BC250_FLIP_REQ;
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
static NTSTATUS PhoenixDcn314FlipPipe1Ex(BC250_DEVICE *d, const BC250_FLIP_REQ *req,
    ULONGLONG *physicalOut, BOOLEAN *wrote);
#endif
static NTSTATUS DcnFlipSourceAddressForSource(BC250_DEVICE *d,ULONG sourceId,const BC250_FLIP_REQ *req,
    ULONGLONG *out,BOOLEAN *wrote)
{
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (d != NULL && d->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        const BOOLEAN hit0 = (BOOLEAN)(Bc250OtgIsRunning(&d->Otg[0]) && d->Otg[0].SourceId == sourceId);
        const BOOLEAN hit1 = (BOOLEAN)(Bc250OtgIsRunning(&d->Otg[1]) && d->Otg[1].SourceId == sourceId);
        NTSTATUS st0 = STATUS_SUCCESS, st1 = STATUS_SUCCESS;
        BOOLEAN w0 = FALSE, w1 = FALSE;
        *wrote = FALSE;
        if (!hit0 && !hit1) {
            if (sourceId == 0u &&
                InterlockedCompareExchange(&d->Otg[0].RouteGen, 0, 0) == 0 &&
                !Bc250OtgIsBound(&d->Otg[1])) {
                return DcnFlipSourceAddressShaped(d, req->CardAddress, req->Pitch, req->PlaneFormat,
                                                  req->AllocationBytes, req->Immediate, req->Shape, out, wrote);
            }
            return STATUS_NOT_SUPPORTED;
        }
        if (hit0) {
            st0 = DcnFlipSourceAddressShaped(d, req->CardAddress, req->Pitch, req->PlaneFormat,
                                             req->AllocationBytes, req->Immediate, req->Shape, out, &w0);
        }
        if (hit1 && NT_SUCCESS(st0)) {
            st1 = PhoenixDcn314FlipPipe1Ex(d, req, hit0 ? NULL : out, &w1);
        }
        *wrote = (BOOLEAN)(w0 || w1);
        return NT_SUCCESS(st0) ? st1 : st0;
    }
#endif
    (void)sourceId;
    return DcnFlipSourceAddressShaped(d,req->CardAddress,req->Pitch,req->PlaneFormat,req->AllocationBytes,
                                      req->Immediate,req->Shape,out,wrote);
}
static unsigned run_section_hits;
static BOOLEAN TestRunSectionRoutine(PVOID ctx)
{
    CHECK(in_lock && ctx != NULL);
    ++run_section_hits;
    return TRUE;
}
static void BeforeSectionClearSource1Primary(BC250_DEVICE *d)
{
    if (d != NULL && d->Wddm != NULL) {
        d->Wddm->Source[1].PrimaryAddress.QuadPart = 0;
        d->Wddm->Source[1].ScanoutObject = 0;
        d->Wddm->Source[1].PrimaryNeedsRestore = TRUE;
    }
}
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
static unsigned phx_pipe1_flips, phx_drain_calls, phx_drain_end_in_lock, phx_drain_aborts;
static unsigned phx_drain_while_writer_active, phx_drain_armed;
static LONGLONG phx_pipe1_card;
static NTSTATUS phx_pipe1_result = STATUS_SUCCESS;
static BOOLEAN phx_pipe1_wrote_on_fail = FALSE;
static NTSTATUS phx_drain_result = STATUS_SUCCESS;
static BOOLEAN PhoenixKmdIsLiveWddm(const BC250_DEVICE *d)
{
    return (d != NULL && d->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4) ? TRUE : FALSE;
}
static BOOLEAN PhoenixDcn314FlipIsAddressOnly(const BC250_DEVICE *d, const BC250_SCALER_PLAN *shape,
    ULONG pitch, ULONG format)
{
    if (d == NULL || shape != NULL) return FALSE;
    return (d->DcnCurrentPitch != 0u && pitch == d->DcnCurrentPitch && format == d->DcnPlaneFormat) ? TRUE : FALSE;
}
static NTSTATUS PhoenixDcn314FlipPipe1Ex(BC250_DEVICE *d, const BC250_FLIP_REQ *req,
    ULONGLONG *physicalOut, BOOLEAN *wrote)
{
    (void)d;
    CHECK(in_lock);
    ++phx_pipe1_flips;
    *wrote = (BOOLEAN)(NT_SUCCESS(phx_pipe1_result) || phx_pipe1_wrote_on_fail);
    if (!NT_SUCCESS(phx_pipe1_result)) return phx_pipe1_result;
    if (physicalOut) *physicalOut = req->CardAddress;
    phx_pipe1_card = (LONGLONG)req->CardAddress;
    return STATUS_SUCCESS;
}
static NTSTATUS PhoenixDcn314DrainPipe1ForDestroy(BC250_DEVICE *d, BOOLEAN *drainArmed)
{
    CHECK(!in_lock);
    ++phx_drain_calls;
    if (drainArmed != NULL) *drainArmed = FALSE;
    if (d != NULL && d->Wddm != NULL && d->Wddm->Source[0].WriterActive)
        ++phx_drain_while_writer_active;
    if (!NT_SUCCESS(phx_drain_result)) return phx_drain_result;
    phx_drain_armed = 1u;
    if (drainArmed != NULL) *drainArmed = TRUE;
    return STATUS_SUCCESS;
}
/* The barrier of a destroy: it runs outside L, and the test compares the frees before it. */
static unsigned phx_transition_waits;
static int phx_transition_freed;
static void PhoenixDcn314WaitPipe1Transition(BC250_DEVICE *d)
{
    (void)d;
    CHECK(!in_lock);
    phx_transition_freed = freed;
    ++phx_transition_waits;
}
static void PhoenixDcn314EndPipe1DrainLocked(BC250_DEVICE *d)
{
    (void)d;
    CHECK(in_lock && phx_drain_armed != 0u);
    ++phx_drain_end_in_lock;
    phx_drain_armed = 0u;
}
static void PhoenixDcn314AbortPipe1Drain(BC250_DEVICE *d)
{
    (void)d;
    CHECK(!in_lock && phx_drain_armed != 0u);
    ++phx_drain_aborts;
    phx_drain_armed = 0u;
}
#endif
static unsigned commit_blank_lifts;
static void DcnCommitBlankLift(BC250_DEVICE *d)
{
    CHECK(in_lock);
    if(d->CommitBlankPending){++commit_blank_lifts;++pipe0_writes;d->CommitBlankPending=0;}
}
/* The report's call (wddm.c WddmNotifyCall): the shipping flavour passes the data on as it is. */
static void WddmNotifyCall(BC250_DEVICE *d,DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{d->Dxgk.DxgkCbNotifyInterrupt(d->Dxgk.DeviceHandle,data);}
/* P' is observed inside L, in the transaction that wrote the plane: the generation is the odd value the transaction
 * holds it at, passed by reference; the physical address is the one the write returned; the programming time is taken
 * around the write, start before end. Nothing is published yet. */
static ULONG DcnImmediateObserve(BC250_DEVICE *d,ULONGLONG address,ULONGLONG physical,LONGLONG programStart,
    LONGLONG programEnd,volatile LONG *generation,ULONG expected,ULONG flags)
{
    CHECK(in_lock);
    CHECK(generation==&d->Wddm->Source[0].PrimarySequence && (ULONG)*generation==expected && (expected&1));
    CHECK(plane_card==(LONGLONG)address && physical==PHYS(address));
    CHECK(programmed_immediate && programStart>1000 && programStart<programEnd && programEnd<=qpc);
    CHECK(programStart==qpc_at_program && programEnd==qpc);
    ++observed;observed_address=(LONGLONG)address;observed_flags=flags;
    return observe_outcome;
}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
/* The witnesses. The arm comes before the programming of an immediate request, inside L; the read comes after the
 * shipping decision: P' was observed and the result counted since the arm, or the read is refused with a FAIL line.
 * witness_*: what the read returns (the event, and whether EARLIEST_INUSE names the request in each order). */
static unsigned witness_arms,witness_reads,witness_observed,witness_results,witness_hardware;
static int witness_fresh=1,witness_event,witness_r1,witness_r2;
static ULONG witness_pending_before,witness_pending_after;
static NTSTATUS witness_status;
static unsigned Results(const BC250_WDDM *w)
{unsigned n=0,i;for(i=0;i<BC250_FLIP_RESULTS;i++)n+=(unsigned)w->FlipResults[i];return n;}
static void DcnWitnessArm(const BC250_DEVICE *d,BOOLEAN immediate,BC250_DCN_WITNESS_ARM *arm)
{
    CHECK(in_lock);
    memset(arm,0,sizeof(*arm));arm->Status=STATUS_NOT_SUPPORTED;
    if(!immediate)return;
    ++witness_arms;++pipe0_writes;witness_observed=observed;witness_results=Results(d->Wddm);witness_hardware=hardware;
    arm->Status=STATUS_SUCCESS;arm->InterruptBefore=0x101;arm->InterruptCleared=witness_fresh?0:0x100;
    arm->PendingBefore=witness_pending_before;arm->PendingAfter=witness_pending_after;
    arm->Fresh=witness_fresh && !witness_pending_before && !witness_pending_after?TRUE:FALSE;
}
static NTSTATUS DcnWitnessRead(const BC250_DEVICE *d,BC250_DCN_WITNESS_READ *read)
{
    CHECK(in_lock);
    CHECK(observed==witness_observed+1 && Results(d->Wddm)==witness_results+1 && hardware==witness_hardware+1);
    ++witness_reads;
    memset(read,0,sizeof(*read));
    read->Interrupt=witness_event?0x100:0;read->Event=witness_event?TRUE:FALSE;
    read->Earliest1=witness_r1?PHYS(plane_card):PHYS(0x1000);read->Earliest2=witness_r2?PHYS(plane_card):PHYS(0x1000);
    read->Low1=(ULONG)read->Earliest1;read->High1=(ULONG)(read->Earliest1>>32);
    read->Low2=(ULONG)read->Earliest2;read->High2=(ULONG)(read->Earliest2>>32);
    return witness_status;
}
#endif
/* const as in bc250kmd.h. The injected flip is the DDI on the same adapter, from another processor. */
static BOOLEAN DcnFlipPending(const BC250_DEVICE *d, ULONGLONG expected)
{
    ++pending_samples;
    if(inject_update){
        DXGKARG_SETVIDPNSOURCEADDRESS next={0};
        inject_update=0;
        next.PrimaryAddress.QuadPart=30;next.PrimarySegment=3;
        CHECK(Flip((BC250_DEVICE*)(ULONG_PTR)d,&next)==STATUS_SUCCESS);
    }
    return pending || displayed != (LONGLONG)expected;
}
static NTSTATUS DcnReadScanoutAddress(BC250_DEVICE *d, ULONGLONG *out)
{
    *out=(ULONGLONG)displayed;
    if(inject_fallback_update){inject_fallback_update=0;d->Wddm->Source[0].PrimarySequence+=2;}
    return STATUS_SUCCESS;
}
static int DcnHubpDrained(const BC250_DEVICE *d)
{
    (void)d;
    ++hubp_reads;
    if(hubp_drain_after) return hubp_reads>=hubp_drain_after?1:0;
    return hubp_state;
}
static int otg_scan_split;
static LONGLONG otg_displayed[BC250_OTG_COUNT];
static int otg_pending[BC250_OTG_COUNT];
static int otg_plane_blanked[BC250_OTG_COUNT];
static int otg_scan_unknown[BC250_OTG_COUNT];
static unsigned otg_pending_samples[BC250_OTG_COUNT];
static BOOLEAN DcnFlipPendingForOtg(const BC250_DEVICE *d, ULONG otg, ULONGLONG expected)
{
    if(d==NULL || otg>=BC250_OTG_COUNT || otg_scan_unknown[otg]) return TRUE;
    ++otg_pending_samples[otg];
    if(!otg_scan_split) return DcnFlipPending(d, expected);
    ++pending_samples;
    return (otg_pending[otg] || otg_displayed[otg]!=(LONGLONG)expected) ? TRUE : FALSE;
}
static NTSTATUS DcnReadScanoutAddressForOtg(BC250_DEVICE *d, ULONG otg, ULONGLONG *out)
{
    if(out==NULL) return STATUS_INVALID_PARAMETER;
    *out=0;
    if(d==NULL || otg>=BC250_OTG_COUNT) return STATUS_INVALID_PARAMETER;
    if(otg_scan_unknown[otg]) return STATUS_NOT_SUPPORTED;
    if(!otg_scan_split) return DcnReadScanoutAddress(d, out);
    *out=(ULONGLONG)otg_displayed[otg];
    return STATUS_SUCCESS;
}
/* BD-407: read outside L by the vblank DPC, only for an owed flip that the plane has not latched. */
static int DcnPlaneBlanked(const BC250_DEVICE *d){(void)d;CHECK(!in_lock);return plane_blanked;}
static int DcnPlaneBlankedForOtg(const BC250_DEVICE *d, ULONG otg)
{
    CHECK(!in_lock);
    if(d==NULL || otg>=BC250_OTG_COUNT || otg_scan_unknown[otg]) return -1;
    if(!otg_scan_split) return DcnPlaneBlanked(d);
    return otg_plane_blanked[otg];
}
static int DcnOtgRunning(const BC250_DEVICE *d){(void)d;CHECK(in_lock);++otg_reads;return otg_state;}
static NTSTATUS DcnFaultBlank(BC250_DEVICE *d){(void)d;CHECK(in_lock);++fault_blanks;++pipe0_writes;return fault_blank_status;}
/* Programming is not retirement. The separate actual-DCN suite measures full-frame EARLIEST lag. This boundary
 * leaves the old displayed surface until the PASSIVE retirement operation; the hook injects OS work meanwhile. */
static BC250_SOURCE_SCANOUT* FindWriterSource(BC250_DEVICE *d,volatile LONG *generation)
{
    ULONG s;
    for(s=0;s<BC250_SCANOUT_SOURCES;s++)
        if(generation==&d->Wddm->Source[s].PrimarySequence) return &d->Wddm->Source[s];
    return NULL;
}
static NTSTATUS DcnWriterBridge(BC250_DEVICE *d,volatile LONG *generation,ULONG expected,BOOLEAN *wrote,
                              BC250_DCN_WRITER_BRIDGE *bridge)
{
    BC250_SOURCE_SCANOUT *src=FindWriterSource(d,generation);
    CHECK(in_lock && src!=NULL && (ULONG)*generation==expected && (expected&1));
    CHECK(src!=NULL && src->WriterActive && !src->WriterReady);
    ++bridge_writes;++pipe0_writes;*wrote=NT_SUCCESS(bridge_result) || bridge_wrote;
    bridge_preheld=(BOOLEAN)(plane_card==(LONGLONG)BRIDGE_CARD);
    memset(bridge,0,sizeof(*bridge));bridge->Physical=BRIDGE_CARD;
    if(NT_SUCCESS(bridge_result)){plane_card=(LONGLONG)BRIDGE_CARD;pending=0;}
    return bridge_result;
}
static NTSTATUS DcnWriterBridgeRetire(BC250_DEVICE *d,volatile LONG *generation,ULONG expected,
                                     const BC250_DCN_WRITER_BRIDGE *bridge)
{
    BC250_SOURCE_SCANOUT *src=FindWriterSource(d,generation);
    CHECK(!in_lock && irq==PASSIVE_LEVEL && src!=NULL && src->WriterActive && !src->WriterReady);
    CHECK(src!=NULL && (ULONG)*generation==expected);
    CHECK(bridge->Physical==BRIDGE_CARD);
    ++bridge_retires;
    if(retire_hook){void (*hook)(BC250_DEVICE*)=retire_hook;retire_hook=NULL;hook(d);}
    /* A stopped OTG raises no VUPDATE, so the double-buffered surface address never becomes the scanned one and
     * the real poll (DcnWriterBridgeCurrent) runs out its whole budget: only the short circuit for a plane that
     * already holds the reserved surface retires without a latch (dcn.c, Bridge->Retired). The model can answer
     * the same way, so that a caller which waits for the latch of a stopped OTG fails here instead of looking
     * green. It is a switch because the older blocks of this suite leave an application surface on a stopped
     * plane and expect a retire, which is the wider case of the same question. */
    if(bridge_needs_latch && !bridge_preheld &&
       Bc250OtgRunningCloneCount(d->Otg,(ULONG)(src-d->Wddm->Source))==0u) return STATUS_IO_TIMEOUT;
    if(NT_SUCCESS(bridge_retire_result)) displayed=(LONGLONG)BRIDGE_CARD;
    return bridge_retire_result;
}
/* BD-170: a writer the summary's copy can meet. Each copy of a record moves the slot's Version by writer_step
 * for writer_copies copies (a writer that finished one or more records meanwhile). */
static unsigned record_copies,writer_copies;
static LONG writer_step;
/* Stalls: 1 us between record copies and between drain reads, 10 us between a writer's fast tries. Never inside L. */
static void KeStallExecutionProcessor(ULONG us)
{
    CHECK(!in_lock && (us==1 || us==10));
    if(us==1)++stalls1;
    else {
        ++stalls10;
        if(delay_wddm && stall_release_at && stalls10==stall_release_at){
            delay_wddm->Source[0].WriterActive=FALSE;
            delay_wddm->Source[0].PrimarySequence++;
            stall_release_at=0;
        }
    }
}
/* BD-575: PASSIVE_LEVEL 1 ms relative sleep used by WddmPrimaryExclusiveBeginClaim after its short fast spin. Never inside L. */
static NTSTATUS KeDelayExecutionThread(KPROCESSOR_MODE mode,BOOLEAN alertable,const LARGE_INTEGER *interval)
{
    CHECK(!in_lock && irq==PASSIVE_LEVEL && mode==KernelMode && !alertable && interval!=NULL && interval->QuadPart==-10000LL);
    ++delays;
    if(!qpc_frozen)qpc+=delay_qpc_step;
    if(delay_wddm && delay_release_at && delays==delay_release_at){
        delay_wddm->Source[0].WriterActive=FALSE;
        delay_wddm->Source[0].PrimarySequence++;
        delay_release_at=0;
    }
    if(delay_wddm && delay_fault_at && delays==delay_fault_at){
        delay_wddm->Faulting=1;
        delay_fault_at=0;
    }
    return STATUS_SUCCESS;
}
static void TestRecordCopy(void *to,const void *from,size_t bytes)
{
    BC250_DCN_IMMEDIATE_RECORD *slot=(BC250_DCN_IMMEDIATE_RECORD*)(ULONG_PTR)from;
    CHECK(bytes==sizeof(BC250_DCN_IMMEDIATE_RECORD) && !(slot->Version&1));
    memcpy(to,from,bytes);
    ++record_copies;
    if(writer_copies){--writer_copies;slot->Version+=writer_step;slot->Sequence+=8;}
}
#define RtlCopyMemory(to,from,bytes) TestRecordCopy((to),(from),(bytes))
static void StartHealthCompleted(BC250_DEVICE *d,ULONG sequence)
{
    (void)d;
    if(sequence && sequence!=healthSequence){healthSequence=sequence;healthCompletions++;}
}
/* ACTUAL_SOURCE */
/* The driver binds an OTG stopped and starts it afterwards (phoenix_dcn314_dual_kmd.c, display_phoenix_multipath.h),
 * so it has no entry that does both. The cases below want one call for a bound and running OTG. */
static void WddmOtgBind(BC250_DEVICE* Device, ULONG OtgIndex, D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId, ULONG SourceId)
{
    (void)WddmOtgBindWithState(Device, OtgIndex, TargetId, SourceId, TRUE, NULL);
}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
/* BD-223 Part Y: the WDDM side of the two-plane preflight (wddm_mpo_group.inc) is outside the extracted block; this
 * model counts the calls. Its answer only goes to the log: Check3 must refuse two planes whatever it says. */
static unsigned groupChecks;
static NTSTATUS WddmMpo3CheckGroup(BC250_DEVICE* Device, BC250_WDDM* Wddm,
    const DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3* Check, const DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION* Post,
    BC250_LINK_OVERLAY_CHECK* Out)
{
    (void)Device;(void)Wddm;(void)Check;(void)Post;
    ++groupChecks;memset(Out,0,sizeof(*Out));Out->Described=1;Out->WithinCurrentBudget=1;
    return STATUS_SUCCESS;
}
#endif
static BC250_WRITER_CLAIM last_claim;
/* A started adapter on the inherited 1366x768 mode, its desktop primary at 0x1000, the flip gate open, CRTC_VSYNC on,
 * the OTG running and the plane drained; every stub reset. level 1: the flip DDI arrives above DISPATCH_LEVEL. */
static void Setup(BC250_DEVICE *d,BC250_WDDM *w,int level)
{
    memset(d,0,sizeof(*d));memset(w,0,sizeof(*w));
    w->SourceCount=1u;
    d->Post.Width=1366;d->Post.Height=768;d->Post.Pitch=5632;w->Source[0].PrimaryPitch=5632;d->DcnQpcFrequency=1000000;
    w->Source[0].PrimaryBytes=5632ull*768;w->Source[0].PrimaryPlaneFormat=BC250_PLANE_FORMAT_ARGB8888;
    d->Wddm=w;d->VidPnFlipEnabled=1;w->VSyncEnabled=1;w->ScanoutAdmitGate=TRUE;
    d->PciId=0x13FE1002ul;d->DcnCaps=Bc250DcnCapsForPciId(d->PciId);d->DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d->Profile=&test_profile_gc1013;d->WddmLevel=0x2900ul;d->Mmio=(volatile ULONG*)d;
    GpuClockResolveDesc(d->Profile->GcVersion,0u,1,0x80000ul,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_UPPER_Cyan_Skillfish,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_LOWER_Cyan_Skillfish,
                        0,0ul,&d->ClockTsc);
    d->DcnFirmwareKnown=TRUE;d->DcnFirmwarePitch=d->Post.Pitch;d->DcnPlaneFormats=TRUE;
    d->DcnPlaneFormat=BC250_PLANE_FORMAT_ARGB8888;
    tsc_hi=0x00000012ul;tsc_lo=0x3456789Aul;phx_tsc_hi=0x000000ABul;phx_tsc_lo=0xCDEF1234ul;tsc_fail=0;tsc_mmio_reads=0;
    w->Source[0].PrimaryAddress.QuadPart=0x1000;w->Source[0].PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    Bc250OtgBind(d->Otg,&d->OtgActiveMask,0u,w->VSyncTargetId,0u);
    hw_otg_active=TRUE;
    d->Dxgk.DeviceHandle=d;d->Dxgk.DxgkCbSynchronizeExecution=TestSync;
    d->Dxgk.DxgkCbNotifyInterrupt=TestNotify;d->Dxgk.DxgkCbQueueDpc=TestQueueDpc;
    irq=level?TEST_DIRQL:0;in_lock=0;syncs=sync_refusals=sync_refuse_at=0;sync_no_callback=0;sync_fail_after_callback=0;
    Bc250DisplayLifecycleReset(&d->DisplayLifecycle);
    sync_refuse_routine=after_section_routine=NULL;before_section=after_section=NULL;
    reports=faults_notified=dpcs=0;reported=0;reported_target=0;memset(&fault_data,0,sizeof(fault_data));
    history_n=0;plane_blanked=0;
    otg_scan_split=0;
    { ULONG k; for(k=0u;k<BC250_OTG_COUNT;k++){
        otg_displayed[k]=0x1000;otg_pending[k]=0;otg_plane_blanked[k]=0;
        otg_scan_unknown[k]=0;otg_pending_samples[k]=0u;
    }}
    mpo_reports=mpo_empty=mpo_target=0;mpo_id=0;mpo_gpu_freq=0;mpo_gpu_counter=0;
    hdr_meta_calls=0;hdr_meta_active=FALSE;memset(&hdr_meta_last,0,sizeof(hdr_meta_last));
    arms=logs=stalls1=stalls10=delays=stall_release_at=delay_release_at=delay_fault_at=0;
    delay_qpc_step=1000;qpc_jump_delta=0;qpc_frozen=0;qpc_jump_arm=0;delay_wddm=NULL;
    freed=journaled=hardware=healthCompletions=pairedVsyncReports=0;healthSequence=0;
    hardware_result=STATUS_SUCCESS;
    hardware_wrote=pending=inject_update=inject_fallback_update=0;
    plane_card=displayed=0x1000;programmed_pitch=programmed_format=0;expect_record=0;record_checked=0;
    hubp_state=1;otg_state=1;hubp_reads=hubp_drain_after=otg_reads=fault_blanks=0;fault_blank_status=STATUS_SUCCESS;
    bridge_writes=0;pipe0_writes=0;bridge_result=STATUS_SUCCESS;bridge_wrote=FALSE;
    bridge_retire_result=STATUS_SUCCESS;bridge_retires=0;retire_hook=NULL;
    bridge_needs_latch=FALSE;bridge_preheld=FALSE;
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    phx_pipe1_flips=0u;phx_pipe1_card=0;phx_pipe1_result=STATUS_SUCCESS;phx_pipe1_wrote_on_fail=FALSE;
#endif
    immediate_writes=observed=pending_samples=0;programmed_immediate=0;
    observe_outcome=BC250_DCN_IMMEDIATE_DONE;observed_flags=0;observed_address=0;
    ringGapVsyncs=0;begin_kind=BC250_WRITER_MODESET_COMMIT;
    memset(&last_claim,0,sizeof(last_claim));
    shape_on=0;memset(&shape_now,0,sizeof(shape_now));shaped_writes=0;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    witness_arms=witness_reads=0;witness_fresh=witness_event=witness_r1=witness_r2=1;witness_status=STATUS_SUCCESS;
    witness_pending_before=witness_pending_after=0;
#endif
}
/* The vblank DPC, at DISPATCH_LEVEL outside L. */
static void Vblank(BC250_DEVICE *d){const int level=irq;irq=DISPATCH_LEVEL;Bc250OtgAckIsr(&d->Otg[0]);WddmDcnVsync(d);irq=level;}
/* pnp.c's DPC, which makes E5's notification. */
static void FaultDpc(BC250_DEVICE *d){const int level=irq;irq=DISPATCH_LEVEL;WddmFlipFaultDpc(d);irq=level;}
/* The PASSIVE_LEVEL callers: DestroyAllocation, and a writer's Begin, Resume and End. */
static NTSTATUS Destroy(BC250_DEVICE *d,HANDLE allocation)
{
    DXGKARG_DESTROYALLOCATION destroy={0};
    HANDLE list[1];
    const int level=irq;
    NTSTATUS status;
    list[0]=allocation;destroy.NumAllocations=1;destroy.pAllocationList=list;
    irq=0;status=Bc250WddmDestroyAllocation(d,&destroy);irq=level;
    return status;
}
static BOOLEAN Begin(BC250_DEVICE *d,ULONG *generation)
{
    const int level=irq;BOOLEAN taken;
    irq=0;taken=WddmPrimaryExclusiveBeginClaim(d,BC250_SCANOUT_SOURCE_UNBOUND,begin_kind,&last_claim,NULL);irq=level;
    *generation=taken?last_claim.Generation:0u;
    return taken;
}
/* The summary's copy of the W-u records, from PASSIVE_LEVEL. */
static BOOLEAN WuCopy(BC250_DEVICE *d,BC250_WDDM_WU_COPY *copy)
{const int level=irq;BOOLEAN copied;irq=0;copied=WddmWuCopy(d,d->Wddm,copy);irq=level;return copied;}
static NTSTATUS Resume(BC250_DEVICE *d)
{
    const int level=irq;NTSTATUS status;
    BC250_WRITER_CLAIM claim=last_claim;
    if(claim.Epoch==0ul){
        claim.SourceId=BC250_SCANOUT_SOURCE_UNBOUND;
        claim.Generation=0u;
        claim.Epoch=Bc250WriterGateEnsureEpoch(&d->DisplayLifecycle.WriterGate);
    }
    irq=0;status=WddmWriterResumeClaim(d,&claim);irq=level;return status;
}
static NTSTATUS End(BC250_DEVICE *d,ULONG generation,BOOLEAN invalidate)
{
    const int level=irq;NTSTATUS status;
    BC250_WRITER_CLAIM claim;
    claim.SourceId=BC250_SCANOUT_SOURCE_UNBOUND;
    claim.Generation=generation;
    claim.Epoch=last_claim.Epoch!=0ul?last_claim.Epoch:Bc250WriterGateEnsureEpoch(&d->DisplayLifecycle.WriterGate);
    irq=0;status=WddmPrimaryExclusiveEndClaim(d,&claim,invalidate);irq=level;return status;
}
/* E5's notification as the DPC made it: DMA_PAGE_FAULTED with the payload of section 7.2. */
static void CheckFault(ULONG code,UINT node)
{
    CHECK(faults_notified==1 && fault_data.InterruptType==DXGK_INTERRUPT_DMA_PAGE_FAULTED && DXGK_INTERRUPT_DMA_PAGE_FAULTED==9);
    CHECK(fault_data.DmaPageFaulted.FaultedFenceId==0 && fault_data.DmaPageFaulted.FaultedVirtualAddress==0);
    CHECK(fault_data.DmaPageFaulted.FaultedPrimitiveAPISequenceNumber==0xFFFFFFFFFFFFFFFFull);
    CHECK(fault_data.DmaPageFaulted.FaultedPipelineStage==0 && fault_data.DmaPageFaulted.FaultedBindTableEntry==0xFFFFFFFFu);
    /* FENCE_INVALID 0x2 and ADAPTER_RESET_REQUIRED 0x4, nothing else. */
    CHECK((unsigned)fault_data.DmaPageFaulted.PageFaultFlags==0x6u);
    CHECK(fault_data.DmaPageFaulted.NodeOrdinal==node && fault_data.DmaPageFaulted.EngineOrdinal==0);
    CHECK(fault_data.DmaPageFaulted.PageTableLevel==0 && fault_data.DmaPageFaulted.FaultedProcessHandle==NULL);
    CHECK(fault_data.DmaPageFaulted.FaultErrorCode.IsDeviceSpecificCode==1);
    CHECK(fault_data.DmaPageFaulted.FaultErrorCode.DeviceSpecificCode==code);
}
/* M15.14 increment 2: the kernel-side witness of the OS's flip mode. Two things are asserted, because the
 * counters were declared and written by nothing at all before this, and because the one way to get them
 * wrong is to copy a number out of the WDK header's trailing comments.
 *   First, that the four named bits of DXGK_SETVIDPNSOURCEADDRESS_FLAGS land where the declaration order
 * puts them, not where those comments say: SharedPrimaryTransition is 0x40 and IndependentFlipExclusive is
 * 0x80. An analyser or a lab predicate reading 0x20 and 0x40 would call a run that did enter independent
 * flip a run that never did.
 *   Second, that the driver counts every accepted address call, admitted or refused, and does not obey any
 * of the bits. A refusal arriving after the OS has taken a SharedPrimaryTransition is the shape that blanks
 * the output (the OS does not fall back to composition seamlessly), so that case must be visible. */
static void FlipFlagBits(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    BC250_WDDM_OBJECT allocation={0};
    unsigned written;

    allocation.Magic=BC250_WDDM_MAGIC_ALLOCATION;

    request.Flags.Value=0;request.Flags.ModeChange=1;CHECK(request.Flags.Value==0x00000001u);
    request.Flags.Value=0;request.Flags.FlipImmediate=1;CHECK(request.Flags.Value==0x00000002u);
    request.Flags.Value=0;request.Flags.FlipOnNextVSync=1;CHECK(request.Flags.Value==0x00000004u);
    request.Flags.Value=0;request.Flags.FlipStereo=1;CHECK(request.Flags.Value==0x00000008u);
    request.Flags.Value=0;request.Flags.FlipStereoTemporaryMono=1;CHECK(request.Flags.Value==0x00000010u);
    request.Flags.Value=0;request.Flags.FlipStereoPreferRight=1;CHECK(request.Flags.Value==0x00000020u);
    request.Flags.Value=0;request.Flags.SharedPrimaryTransition=1;CHECK(request.Flags.Value==0x00000040u);
    request.Flags.Value=0;request.Flags.IndependentFlipExclusive=1;CHECK(request.Flags.Value==0x00000080u);
    request.Flags.Value=0;request.Flags.MoveFlip=1;CHECK(request.Flags.Value==0x00000100u);

    Setup(&d,&w,0);
    /* The compositor's own primary, with the two bits that say the OS entered DirectFlip and then
     * independent flip. Both are counted and neither changes the answer. */
    request.hAllocation=NULL;request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    request.PrimaryAddress.QuadPart=0x2000;
    request.Flags.Value=0;request.Flags.SharedPrimaryTransition=1;request.Flags.IndependentFlipExclusive=1;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(w.ScanoutFlipFlags[0]==0 && w.ScanoutFlipFlags[1]==0);
    CHECK(w.ScanoutFlipFlags[2]==1 && w.ScanoutFlipFlags[3]==1);
    request.PrimaryAddress.QuadPart=0x3000;
    request.Flags.Value=0;request.Flags.ModeChange=1;request.Flags.FlipImmediate=1;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(w.ScanoutFlipFlags[0]==1 && w.ScanoutFlipFlags[1]==1);
    CHECK(w.ScanoutFlipFlags[2]==1 && w.ScanoutFlipFlags[3]==1);
    /* A refused candidate still counts its flags: the OS has already transitioned, and that is exactly the
     * run an operator has to be able to see. Nothing was programmed. */
    allocation.UmdAlloc=1;allocation.ScanoutRequested=1;allocation.UmdBytes=4096;
    allocation.ScanoutWidth=1;allocation.ScanoutHeight=1;allocation.ScanoutPitch=4;
    allocation.ScanoutFormat=D3DDDIFMT_A8R8G8B8;
    written=hardware;
    request.hAllocation=&allocation;request.PrimaryAddress.QuadPart=0x4000;
    request.Flags.Value=0;request.Flags.SharedPrimaryTransition=1;
    CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
    CHECK(w.ScanoutFlipFlags[2]==2 && hardware==written && w.ScanoutFlips==0);
    CHECK(w.FlipEdges[BC250_FLIP_EDGE_REFUSED]==1 && !w.Faulting);
    /* A call refused before the transaction is not counted twice: VidPnSourceId != 0 never gets that far. */
    request.VidPnSourceId=1;
    CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
    CHECK(w.ScanoutFlipFlags[2]==2 && w.FlipEdges[BC250_FLIP_EDGE_REFUSED]==1);
    request.VidPnSourceId=0;
}
/* M15.14 (0.7.216.20): the plane format travels with the flip. Each admitted SCANOUT_PRIMARY format reaches the
 * hardware with its own plane format, the same address in another format is a change, a NULL allocation keeps
 * the published format, and the composed-only formats (A8, A16B16G16R16F) and a mismatched pitch are refused
 * before hardware. The compositor's B8G8R8A8 flip takes the plane back to the firmware's format. */
static void PlaneFormatFlips(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    BC250_WDDM_OBJECT game={0},desktop={0};
    unsigned written;
    Setup(&d,&w,0);
    game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0x7001;game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;
    game.ScanoutWidth=1366;game.ScanoutHeight=768;game.ScanoutPitch=5632;game.UmdBytes=5632ull*768;
    game.ScanoutFormat=D3DDDIFMT_A8B8G8R8;
    desktop.Magic=BC250_WDDM_MAGIC_ALLOCATION;desktop.Serial=0x7002;desktop.Scannable=1;
    desktop.Allocation.Width=1366;desktop.Allocation.Height=768;desktop.Allocation.Pitch=5632;
    desktop.Allocation.Format=D3DDDIFMT_A8R8G8B8;desktop.Allocation.Size=5632ull*768;
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    /* The Witcher 3 shape: an R8G8B8A8 swap chain (lab session 458). */
    request.hAllocation=&game;request.PrimaryAddress.QuadPart=0x10000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==1 && programmed_format==BC250_PLANE_FORMAT_ABGR8888 && w.Source[0].PrimaryPlaneFormat==BC250_PLANE_FORMAT_ABGR8888);
    CHECK(w.ScanoutFlips==1 && w.ScanoutFlipsByFormat[BC250_PLANE_FORMAT_ABGR8888]==1 && w.Source[0].ScanoutObject==(LONGLONG)game.Serial);
    /* Same address, same pitch, another format: a change, so the hardware is written. */
    game.ScanoutFormat=D3DDDIFMT_A2B10G10R10;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==2 && programmed_format==BC250_PLANE_FORMAT_ABGR2101010);
    CHECK(w.ScanoutFlipsByFormat[BC250_PLANE_FORMAT_ABGR2101010]==1 && w.Source[0].PrimaryPlaneFormat==BC250_PLANE_FORMAT_ABGR2101010);
    /* The identical flip again is no change. */
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==2);
    /* A repeated address after a forced restore still refers to the same application primary.
     * Moving to a different address keeps its format and pitch, but drops its teardown record. */
    request.hAllocation=NULL;w.Source[0].PrimaryNeedsRestore=TRUE;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && hardware==3 && w.Source[0].ScanoutObject==(LONGLONG)game.Serial);
    request.PrimaryAddress.QuadPart=0x20000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==4 && programmed_format==BC250_PLANE_FORMAT_ABGR2101010 && programmed_pitch==5632 &&
          w.Source[0].ScanoutObject==0);
    /* The compositor's own B8G8R8A8 primary takes the plane back to the firmware's format. */
    request.hAllocation=&desktop;request.PrimaryAddress.QuadPart=0x30000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==5 && programmed_format==BC250_PLANE_FORMAT_ARGB8888 && w.Source[0].PrimaryPlaneFormat==BC250_PLANE_FORMAT_ARGB8888);
    CHECK(w.ScanoutFlipsByFormat[BC250_PLANE_FORMAT_ARGB8888]==1 && w.Source[0].ScanoutObject==0);
    /* Refused before hardware: the composed-only rows and a pitch that is not whole pixels of the row. The
     * plane keeps the surface and the format it has. */
    {
        LONG formats=w.ScanoutAdmits[BC250_SCANOUT_FORMAT],pitches=w.ScanoutAdmits[BC250_SCANOUT_PITCH];
        written=hardware;request.hAllocation=&game;request.PrimaryAddress.QuadPart=0x40000;
        game.ScanoutFormat=D3DDDIFMT_A16B16G16R16F;game.ScanoutPitch=1366*8;game.UmdBytes=1366ull*8*768;
        CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
        game.ScanoutFormat=D3DDDIFMT_A8;game.ScanoutPitch=1408;game.UmdBytes=1408ull*768;
        CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
        CHECK(w.ScanoutAdmits[BC250_SCANOUT_FORMAT]==formats+2);
        game.ScanoutFormat=D3DDDIFMT_A8B8G8R8;game.UmdBytes=5632ull*768;
        game.ScanoutPitch=1366*4-4;     /* shorter than a row */
        CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
        game.ScanoutPitch=5634;         /* not a whole number of 4-byte pixels */
        CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
        CHECK(w.ScanoutAdmits[BC250_SCANOUT_PITCH]==pitches+2);
        CHECK(hardware==written && w.Source[0].PrimaryPlaneFormat==BC250_PLANE_FORMAT_ARGB8888 && w.Source[0].PrimaryAddress.QuadPart==0x30000);
        game.ScanoutPitch=5632;
    }
    /* The kernel refuses another format before its write sequence when the firmware's format was not captured
     * (dcn.c, STATUS_NOT_SUPPORTED): nothing is published and the format stays. */
    hardware_result=STATUS_NOT_SUPPORTED;
    CHECK(Flip(&d,&request)==STATUS_NOT_SUPPORTED);
    CHECK(w.Source[0].PrimaryPlaneFormat==BC250_PLANE_FORMAT_ARGB8888 && w.Source[0].PrimaryAddress.QuadPart==0x30000);
    CHECK(w.ScanoutFlipsByFormat[BC250_PLANE_FORMAT_ABGR8888]==1 && w.Source[0].ScanoutObject==0);
    CHECK(w.FlipResults[BC250_FLIP_RESULT_REFUSED]==1 && !w.Faulting);
    hardware_result=STATUS_SUCCESS;
    /* The game's buffer scanned out again, then destroyed: the firmware surface comes back and the next flip
     * starts from the firmware's format. */
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(programmed_format==BC250_PLANE_FORMAT_ABGR8888 && w.ScanoutFlipsByFormat[BC250_PLANE_FORMAT_ABGR8888]==2);
    CHECK(Destroy(&d,&game)==STATUS_SUCCESS);
    CHECK(plane_card==(LONGLONG)BRIDGE_CARD && w.Source[0].PrimaryPlaneFormat==0 && w.Source[0].PrimaryPitch==0);
    request.hAllocation=NULL;request.PrimaryAddress.QuadPart=0x50000;w.Source[0].PrimaryPitch=0;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(programmed_format==BC250_PLANE_FORMAT_ARGB8888 && programmed_pitch==5632);
    /* A detached allocation has no private pitch; use the current runtime
     * handoff pitch rather than the immutable boot surface. */
    d.RuntimePostValid=TRUE;d.RuntimePost.Pitch=5888;w.Source[0].PrimaryPitch=0;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(programmed_pitch==5888 && w.Source[0].PrimaryPitch==5888 && d.Post.Pitch==5632);
}
/* The publication path through the actual DDI: a refusal before the write sequence publishes nothing, a programmed
 * next-VSync request is Desired and owed until a vblank report carries it, every vblank reports (the old buffer while
 * the new one is not proven on the plane), and the admission of the compositor's primary and of an application's
 * scan-out surface, with the teardown record that ties the plane to the surface it reads. At PASSIVE and above
 * DISPATCH alike. */
static void Publication(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    PHYSICAL_ADDRESS sample={-1};
    unsigned before;
    int gapVsyncsBefore;
    Setup(&d,&w,level);
    w.Source[0].PrimaryAddress.QuadPart=10;w.Source[0].PrimarySegment=1;plane_card=displayed=10;
    request.PrimaryAddress.QuadPart=20;request.PrimarySegment=2;
    /* dcn.c refused the request before its write sequence (Wrote FALSE): A after the fact. Nothing is published, the
     * plane keeps what it had, and the answer is dcn.c's. */
    hardware_result=STATUS_ACCESS_DENIED;
    CHECK(Flip(&d,&request)==STATUS_ACCESS_DENIED);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==10 && w.Source[0].PrimarySegment==1 && w.Flips==0);
    CHECK(plane_card==10 && hardware==1 && !(w.Source[0].PrimarySequence&1) && arms==(level?0u:1u));
    CHECK(w.FlipEdges[BC250_FLIP_EDGE_PROGRAM]==1 && w.FlipResults[BC250_FLIP_RESULT_REFUSED]==1 && !w.Faulting);
    CHECK(checks_at_vblank>0 && !w.Source[0].DesiredOwed);
    before=reports;Vblank(&d);
    CHECK(reports==before+1 && reported==10);
    CHECK(healthCompletions==0); // rejected flip is not progress
    hardware_result=STATUS_SUCCESS;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(plane_card==20 && w.Source[0].PrimaryAddress.QuadPart==20 && w.Source[0].PrimarySegment==2);
    CHECK(w.Flips==1 && hardware==2 && !(w.Source[0].PrimarySequence&1) && w.FlipResults[BC250_FLIP_RESULT_SUCCESS]==1);
    CHECK(w.Source[0].DesiredOwed);   // a next-VSync success: owed until a report carries it
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==2 && w.Flips==1 && w.Source[0].DesiredOwed);
    // Every vblank reports; neither pending nor cleared-before-inuse retires 20, and the old buffer completes nothing.
    before=reports;pending=1;Vblank(&d);
    CHECK(reports==before+1 && reported==10);
    before=reports;pending=0;Vblank(&d);
    CHECK(reports==before+1 && reported==10);
    CHECK(d.DcnVsyncOldBufferReports==2 && w.Source[0].DesiredOwed && w.OwedReported==0);
    CHECK(healthCompletions==0); // old-buffer fallback is not progress
    // Fallback is also generation-protected, even for an ABA writer.
    before=reports;gapVsyncsBefore=ringGapVsyncs;pending=1;inject_fallback_update=1;Vblank(&d);
    CHECK(reports==before);
    // C48: the report was refused, the vblank still happened and its time was taken.
    CHECK(ringGapVsyncs==gapVsyncsBefore+1);
    // Matching address alone cannot override an asserted pending bit.
    before=reports;gapVsyncsBefore=ringGapVsyncs;displayed=20;pending=1;Vblank(&d);
    CHECK(reports==before && ringGapVsyncs==gapVsyncsBefore+1);
    // The report that carries 20 completes the owed success, inside L (WddmNotifyRoutine).
    pending=0;Vblank(&d);
    CHECK(reports==before+1 && reported==20);
    CHECK(!w.Source[0].DesiredOwed && w.OwedReported==1);
    CHECK(healthCompletions==1);
    Vblank(&d);
    CHECK(healthCompletions==1 && w.OwedReported==1); // repeated completed primary is not progress
    // C50: every report this fixture made is a vblank one, and every one of them was counted as owing a
    // notification and queued the DPC that pairs it. A refused vblank (above) counts neither.
    CHECK(pairedVsyncReports==reports && dpcs==reports);
    // A whole new transaction during the observation invalidates completion.
    inject_update=1;
    CHECK(!WddmReadCompletedPrimary(&d,&w.Source[0],0u,&sample,NULL,NULL));
    CHECK(sample.QuadPart==-1);
    CHECK(!WddmReadCompletedPrimary(&d,&w.Source[0],0u,&sample,NULL,NULL));
    CHECK(sample.QuadPart==-1 && w.Source[0].PrimaryAddress.QuadPart==30);
    displayed=30;
    CHECK(WddmReadCompletedPrimary(&d,&w.Source[0],0u,&sample,NULL,NULL) && sample.QuadPart==30);
    CHECK(w.Source[0].PrimarySegment==3 && hardware==3);
    CHECK(level ? arms==0 : arms==4);
    request.VidPnSourceId=1;CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
    CHECK(hardware==3);
    {
        BC250_WDDM_OBJECT allocation={0};
        allocation.Magic=BC250_WDDM_MAGIC_ALLOCATION;allocation.Scannable=1;
        allocation.Allocation.Width=1366;allocation.Allocation.Height=768;
        allocation.Allocation.Pitch=5888;allocation.Allocation.Format=D3DDDIFMT_A8R8G8B8;
        allocation.Allocation.Size=5888ull*768;
        request.VidPnSourceId=0;request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.PrimaryAddress.QuadPart=30;
        request.hAllocation=&allocation;
        hardware_result=STATUS_ACCESS_DENIED;
        CHECK(Flip(&d,&request)==STATUS_ACCESS_DENIED);
        CHECK(w.Source[0].PrimaryPitch==5632 && hardware==4 && programmed_pitch==5632);
        hardware_result=STATUS_SUCCESS;
        CHECK(Flip(&d,&request)==STATUS_SUCCESS);
        CHECK(w.Source[0].PrimaryPitch==5888 && hardware==5 && programmed_pitch==5888);
        request.hAllocation=NULL;request.PrimaryAddress.QuadPart=40;
        CHECK(Flip(&d,&request)==STATUS_SUCCESS);
        CHECK(programmed_pitch==5888 && w.Source[0].PrimaryBytes==5888ull*768);
        request.hAllocation=&allocation;allocation.Allocation.Size--;
        CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
        CHECK(hardware==6 && !(w.Source[0].PrimarySequence&1));
        {
            // Only the table's SCANOUT_PRIMARY rows with a plane encoding are scanned out (M15.14:
            // A8R8G8B8, X8R8G8B8, and from 0.7.216.20 A8B8G8R8 and A2B10G10R10, PlaneFormatFlips above).
            // A8, X8B8G8R8, A16B16G16R16F and the rest are refused before hardware.
            static const ULONG refused[]={0,28,33,35,113};
            unsigned k;
            allocation.Allocation.Size=5888ull*768;request.PrimaryAddress.QuadPart=50;
            for(k=0;k<sizeof(refused)/sizeof(refused[0]);k++){
                allocation.Allocation.Format=refused[k];
                CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
            }
            CHECK(hardware==6 && w.Source[0].PrimaryAddress.QuadPart==40 && !(w.Source[0].PrimarySequence&1));
            allocation.Allocation.Format=D3DDDIFMT_X8R8G8B8;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS);
            CHECK(hardware==7 && w.Source[0].PrimaryAddress.QuadPart==50 && programmed_pitch==5888);
        }
        // M15.14: the inherited primary above asked for no scan-out, so none of these flips counted
        // as one, and dxgkrnl's shared primary reached the hardware all the same.
        CHECK(w.ScanoutFlips==0 && w.ScanoutRequests==0);
        {
            // An application allocation. Without a scan-out request it is refused exactly as every
            // UMD allocation was before this revision, and the refusal is now named.
            BC250_WDDM_OBJECT umd={0};
            LONG flips=w.Flips,hw=(LONG)hardware;
            umd.Magic=BC250_WDDM_MAGIC_ALLOCATION;umd.UmdAlloc=1;
            umd.ScanoutWidth=1366;umd.ScanoutHeight=768;umd.ScanoutPitch=5632;
            umd.ScanoutFormat=D3DDDIFMT_A8R8G8B8;umd.UmdBytes=5632ull*768;
            request.hAllocation=&umd;request.PrimaryAddress.QuadPart=0x4000;request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
            CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
            CHECK(w.ScanoutAdmits[BC250_SCANOUT_NOT_REQUESTED]==1 && w.ScanoutRequests==0);
            CHECK(w.Flips==flips && (LONG)hardware==hw && !(w.Source[0].PrimarySequence&1));
            // The same allocation, now asking for scan-out and describing the POST surface: the
            // first flip of an application buffer this driver has ever programmed.
            umd.ScanoutRequested=1;umd.Scannable=1;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS);
            CHECK(w.ScanoutRequests==1 && w.ScanoutAdmits[BC250_SCANOUT_ADMIT_OK]>=1);
            CHECK(w.Flips==flips+1 && w.ScanoutFlips==1 && programmed_pitch==5632);
            CHECK(w.Source[0].PrimaryAddress.QuadPart==0x4000 && w.Source[0].PrimaryBytes==5632ull*768);
            // Each refusal of a described surface: the wrong segment, an unaligned address, a
            // composed-only format, and geometry that is not the POST mode's. None reaches the
            // hardware, none publishes, and the plane keeps the surface it has.
            hw=(LONG)hardware;flips=w.Flips;
            {LONG formats=w.ScanoutAdmits[BC250_SCANOUT_FORMAT],sizes=w.ScanoutAdmits[BC250_SCANOUT_SIZE];
            request.PrimaryAddress.QuadPart=0x8000;request.PrimarySegment=2;
            CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
            CHECK(w.ScanoutAdmits[BC250_SCANOUT_SEGMENT]==1);
            request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.PrimaryAddress.QuadPart=0x8010;
            CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
            CHECK(w.ScanoutAdmits[BC250_SCANOUT_ALIGNMENT]==1);
            request.PrimaryAddress.QuadPart=0x8000;umd.ScanoutFormat=D3DDDIFMT_A16B16G16R16F;
            CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
            CHECK(w.ScanoutAdmits[BC250_SCANOUT_FORMAT]==formats+1);
            umd.ScanoutFormat=D3DDDIFMT_A8R8G8B8;umd.ScanoutHeight=767;
            CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
            CHECK(w.ScanoutAdmits[BC250_SCANOUT_GEOMETRY]==1);
            umd.ScanoutHeight=768;umd.UmdBytes=5632ull*768-1;
            CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
            CHECK(w.ScanoutAdmits[BC250_SCANOUT_SIZE]==sizes+1);
            }
            CHECK((LONG)hardware==hw && w.Flips==flips && w.ScanoutFlips==1 && !(w.Source[0].PrimarySequence&1));
            CHECK(w.Source[0].PrimaryAddress.QuadPart==0x4000 && w.Source[0].PrimaryPitch==5632);
            // A handle that is not an allocation of this adapter.
            request.hAllocation=(HANDLE)&w;
            CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
            CHECK(w.ScanoutAdmits[BC250_SCANOUT_NO_ALLOCATION]==1);
            {
                // The two bases the card address is translated through. The predicate's 4 KiB test
                // is on the card address; the plane is given Address - VramMcBase + VramPhysical,
                // so page alignment only carries over while both bases are page aligned, and a
                // board where they are not refuses scan-out instead of programming the plane.
                BC250_WDDM_OBJECT good={0};
                LONG aligned=w.ScanoutAdmits[BC250_SCANOUT_ALIGNMENT];
                LONG notes;
                LONGLONG record=w.Source[0].ScanoutObject;   // a refusal must leave the teardown record alone
                hardware_result=STATUS_SUCCESS;
                good.Magic=BC250_WDDM_MAGIC_ALLOCATION;good.Serial=0x9001;good.UmdAlloc=1;good.ScanoutRequested=1;good.Scannable=1;
                good.ScanoutWidth=1366;good.ScanoutHeight=768;good.ScanoutPitch=5632;
                good.ScanoutFormat=D3DDDIFMT_A8R8G8B8;good.UmdBytes=5632ull*768;
                request.hAllocation=&good;request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
                request.PrimaryAddress.QuadPart=0xC000;
                d.VramPhysical.QuadPart=0x270000800;
                CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
                CHECK(w.ScanoutAdmits[BC250_SCANOUT_ALIGNMENT]==aligned+1 && w.Source[0].ScanoutObject==record);
                d.VramPhysical.QuadPart=0x270000000;d.VramMcBase=0x800;
                CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
                CHECK(w.ScanoutAdmits[BC250_SCANOUT_ALIGNMENT]==aligned+2);
                d.VramMcBase=0;
                // Admitted, programmed, and recorded as the surface the plane is reading.
                CHECK(Flip(&d,&request)==STATUS_SUCCESS);
                CHECK(w.ScanoutFlips==2 && w.Source[0].ScanoutObject==(LONGLONG)good.Serial);
                {   // P5.4. The base a scan-out create asks VidMm for and the base this clause admits
                    // are one number, asserted here through the actual DDI and not only over the pure
                    // header: a create that asked for the wrong alignment would still pass the header
                    // test. One step of the alignment every other allocation keeps (64 bytes) above an
                    // admitted base is refused, and that refusal is the one that blanks the output when
                    // it arrives after SharedPrimaryTransition.
                    LONG refusals=w.ScanoutAdmits[BC250_SCANOUT_ALIGNMENT];
                    LONG admitted=w.ScanoutFlips;
                    request.PrimaryAddress.QuadPart=(LONGLONG)Bc250ScanoutCreateAlignment(1)*7;
                    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
                    CHECK(w.ScanoutFlips==admitted+1 && w.ScanoutAdmits[BC250_SCANOUT_ALIGNMENT]==refusals);
                    request.PrimaryAddress.QuadPart+=(LONGLONG)Bc250ScanoutCreateAlignment(0);
                    CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
                    CHECK(w.ScanoutAdmits[BC250_SCANOUT_ALIGNMENT]==refusals+1 && w.ScanoutFlips==admitted+1);
                    request.PrimaryAddress.QuadPart=0xC000;
                    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
                    CHECK(w.ScanoutFlips==admitted+2 && w.Source[0].ScanoutObject==(LONGLONG)good.Serial);
                }
                {   // With the flip gate closed this DDI still succeeds and still publishes, and
                    // no scan-out flip is counted: nothing was written to the display hardware,
                    // and a counter that moved here would report the whole increment's result on
                    // a machine where no address ever reached HUBP0.
                    LONG gated=w.ScanoutFlips;unsigned gatedHardware=hardware;
                    d.VidPnFlipEnabled=0;request.PrimaryAddress.QuadPart=0xD000;
                    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
                    CHECK(w.ScanoutFlips==gated && hardware==gatedHardware && w.Source[0].ScanoutObject==0 && w.Source[0].DesiredOwed);
                    d.VidPnFlipEnabled=1;request.PrimaryAddress.QuadPart=0xC000;
                    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
                    CHECK(w.ScanoutFlips==gated+1 && w.Source[0].ScanoutObject==(LONGLONG)good.Serial);
                }
                // Freeing the surface the plane is reading restores the firmware surface before
                // the object goes: an application swap-chain buffer has no lifetime tie to the
                // video present source, so this is the only thing between a crashed game and a
                // plane scanning VRAM that VidMm has handed to somebody else. Begin first proves a
                // reserved bridge; flips during the writer are refused until End releases it.
                freed=journaled=0;
                // The flip lines are written per frame and spend their allowance in the first
                // seconds; the teardown line keeps its own, so the one line that says the plane
                // was taken back is still written after a long run.
                w.ScanoutNotes=notes=BC250_WDDM_LOG_CALLS*4;
                CHECK(Destroy(&d,&good)==STATUS_SUCCESS);
                CHECK(w.ScanoutTeardowns==1 && w.ScanoutNotes==notes);
                CHECK(plane_card==(LONGLONG)BRIDGE_CARD && freed==1 && journaled==1 && w.Source[0].ScanoutObject==0);
                CHECK(w.Source[0].PrimaryNeedsRestore && w.Source[0].PrimaryAddress.QuadPart==0 && w.Source[0].PrimaryPitch==0);
                CHECK(w.Source[0].PrimaryPlaneFormat==0);   // M15.14: the restore put the firmware's format back
                CHECK(!w.Source[0].DesiredOwed && !w.Source[0].WriterActive && !(w.Source[0].PrimarySequence&1) && w.DestroyUnsynchronized==0);
                // Any other allocation's destroy touches neither the plane nor the record.
                w.Source[0].PrimaryNeedsRestore=FALSE;freed=0;
                CHECK(Destroy(&d,&umd)==STATUS_SUCCESS);
                CHECK(freed==1 && !w.Source[0].PrimaryNeedsRestore && w.Source[0].ScanoutObject==0);
                // The interleaving the tie exists for: dxgkrnl frees the buffer of a flip that is still
                // inside SetVidPnSourceAddress, after the plane has been written with it. The record must
                // already name that buffer while the plane is written, or a destroy on another processor
                // misses, frees it, and leaves HUBP0 reading VRAM that VidMm may hand to somebody else. The
                // record is 0 before this flip, so a record published after the programming would make this
                // the unrecoverable case. That destroy's section waits for L and runs after the flip.
                {
                    LONG teardowns=w.ScanoutTeardowns;
                    LONGLONG scanned;
                    request.hAllocation=&good;request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
                    request.PrimaryAddress.QuadPart=0xE000;
                    hardware_result=STATUS_SUCCESS;freed=journaled=0;
                    expect_record=(LONGLONG)good.Serial;
                    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
                    CHECK(record_checked==1 && !expect_record);
                    CHECK(Destroy(&d,&good)==STATUS_SUCCESS);
                    CHECK(plane_card==(LONGLONG)BRIDGE_CARD && freed==1 && journaled==1);
                    CHECK(w.ScanoutTeardowns==teardowns+1 && w.Source[0].ScanoutObject==0);
                    // A programming refused before its write sequence gave the plane no address it keeps, so
                    // the record goes back to the object the previous flip left there.
                    w.Source[0].PrimaryNeedsRestore=FALSE;request.PrimaryAddress.QuadPart=0xC000;
                    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
                    scanned=w.Source[0].ScanoutObject;
                    CHECK(scanned==(LONGLONG)good.Serial);
                    request.hAllocation=NULL;request.PrimaryAddress.QuadPart=0xF000;
                    hardware_result=STATUS_ACCESS_DENIED;
                    CHECK(Flip(&d,&request)==STATUS_ACCESS_DENIED);
                    CHECK(w.Source[0].ScanoutObject==scanned);
                    hardware_result=STATUS_SUCCESS;
                    // The operator's switch (EnableScanoutAdmit 0): a candidate that asks for scan-out is
                    // refused and named, dxgkrnl's own primary still reaches the hardware, and no record is
                    // taken. That is 0.7.205.1 behaviour, reachable without a rebuild.
                    {
                        LONG gated=w.ScanoutAdmits[BC250_SCANOUT_GATED],gatedFlips=w.ScanoutFlips;
                        unsigned written=hardware;
                        w.ScanoutAdmitGate=FALSE;
                        request.hAllocation=&good;request.PrimaryAddress.QuadPart=0xD000;
                        CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
                        CHECK(w.ScanoutAdmits[BC250_SCANOUT_GATED]==gated+1);
                        CHECK(w.ScanoutFlips==gatedFlips && hardware==written && w.Source[0].ScanoutObject==scanned);
                        request.hAllocation=&allocation;request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
                        request.PrimaryAddress.QuadPart=0x50;
                        CHECK(Flip(&d,&request)==STATUS_SUCCESS);
                        CHECK(hardware==written+1 && w.ScanoutFlips==gatedFlips && w.Source[0].ScanoutObject==0);
                        w.ScanoutAdmitGate=TRUE;
                    }
                    CHECK(!strcmp(Bc250ScanoutStatusText(BC250_SCANOUT_GATED),"gated"));
                    // Give the record back, so what follows starts from the compositor's own primary.
                    request.hAllocation=&good;request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
                    request.PrimaryAddress.QuadPart=0xC000;
                    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
                    CHECK(w.Source[0].ScanoutObject==scanned);
                    // The record names the object's serial and not its address. The same storage with a
                    // new serial is what a freed object and the next allocation at its address look
                    // like, and it must not match: a pointer record would have matched and taken the
                    // plane back to the firmware surface for a buffer nobody destroyed.
                    good.Serial=0x9002;freed=journaled=0;
                    CHECK(Destroy(&d,&good)==STATUS_SUCCESS);
                    CHECK(freed==1 && w.Source[0].ScanoutObject==scanned);
                    // A serial of 0 is the record's own "nothing is being scanned out" and must never
                    // match either, whatever the record holds.
                    good.Serial=0;freed=journaled=0;
                    CHECK(Destroy(&d,&good)==STATUS_SUCCESS);
                    CHECK(freed==1 && w.Source[0].ScanoutObject==scanned);
                    good.Serial=0x9001;freed=journaled=0;
                    CHECK(Destroy(&d,&good)==STATUS_SUCCESS);
                    CHECK(plane_card==(LONGLONG)BRIDGE_CARD && w.Source[0].ScanoutObject==0);
                    w.Source[0].PrimaryNeedsRestore=FALSE;
                }
                w.Source[0].PrimaryPitch=5632;w.Source[0].PrimaryAddress.QuadPart=0x4000;
            }
            request.hAllocation=NULL;request.PrimarySegment=3;
        }
    }
    request.hAllocation=NULL;request.PrimaryAddress=w.Source[0].PrimaryAddress;
    w.Source[0].PrimaryNeedsRestore=TRUE;before=hardware;hardware_result=STATUS_ACCESS_DENIED;
    CHECK(Flip(&d,&request)==STATUS_ACCESS_DENIED && w.Source[0].PrimaryNeedsRestore);
    CHECK(hardware==before+1);
    hardware_result=STATUS_SUCCESS;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && !w.Source[0].PrimaryNeedsRestore);
    CHECK(hardware==before+2); // identical OS address still reprograms lost hardware
    CHECK(!w.Faulting && w.FlipFaults==0 && faults_notified==0 && w.DestroyUnsynchronized==0);
}
/* BD-170: the immediate flip through the actual DDI. FlipImmediate reaches the hardware as the immediate flip type,
 * for that flip only, and P' is observed inside the transaction; a vsync flip is unchanged and is not observed; rapid
 * A-B-C and A-B-A each program every request, in order; a next-vsync request for B still pending and then an
 * immediate request for B programs B again, now immediate (same-address promotion), while a plane already on B, a
 * vsync repeat and a closed flip gate program nothing. P' in the call (DONE, DONE_LATE) is the success. At PASSIVE
 * and above DISPATCH alike. ImmediateUnproven below: an immediate request programmed without P'. */
static void ImmediateFlips(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    static const LONGLONG abc[]={0xB000,0xC000,0xD000}, aba[]={0xB000,0xC000,0xB000};
    unsigned before,seen,i,qpc_before;
    LONG flips;
    Setup(&d,&w,level);
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    /* Interval 1: the vsync flip type, no observation - the path 0.7.216.64 had. */
    request.PrimaryAddress.QuadPart=0xA000;request.Flags.Value=0;request.Flags.FlipOnNextVSync=1;
    qpc_before=locked_qpc_reads;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(locked_qpc_reads==qpc_before+2);
    CHECK(hardware==1 && plane_card==0xA000 && !programmed_immediate && observed==0 && w.Flips==1 && w.Source[0].DesiredOwed);
    displayed=0xA000;
    /* Interval 0, rapid A-B-C and then A-B-A: each request is a change, programmed immediate and observed. An
     * immediate success owes no report. */
    request.Flags.Value=0;request.Flags.FlipImmediate=1;
    for(i=0;i<3;i++){
        request.PrimaryAddress.QuadPart=abc[i];
        qpc_before=locked_qpc_reads;
        CHECK(Flip(&d,&request)==STATUS_SUCCESS);
        CHECK(locked_qpc_reads==qpc_before+4); /* Both ends of the programming interval. */
        CHECK(plane_card==abc[i] && programmed_immediate && observed_address==abc[i] && !w.Source[0].DesiredOwed);
        displayed=abc[i];
    }
    for(i=0;i<3;i++){
        request.PrimaryAddress.QuadPart=aba[i];
        CHECK(Flip(&d,&request)==STATUS_SUCCESS);
        CHECK(plane_card==aba[i] && programmed_immediate && observed_address==aba[i]);
        displayed=aba[i];
    }
    CHECK(hardware==7 && immediate_writes==6 && observed==6 && w.Flips==7 && !(w.Source[0].PrimarySequence&1));
    CHECK(w.ScanoutFlipFlags[1]==6 && w.ImmediatePromotions==0 && w.FlipResults[BC250_FLIP_RESULT_SUCCESS]==7);
    /* An immediate request for the surface the plane is already on: nothing to program, nothing to observe. */
    qpc_before=locked_qpc_reads;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(locked_qpc_reads==qpc_before+2);
    CHECK(hardware==7 && observed==6 && w.ImmediatePromotions==0);
    /* Same-address promotion: a next-vsync request for E, which the hardware has not latched yet ... */
    request.Flags.Value=0;request.Flags.FlipOnNextVSync=1;request.PrimaryAddress.QuadPart=0xE000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==8 && plane_card==0xE000 && !programmed_immediate && observed==6);
    flips=w.Flips;pending=1;
    /* ... and its vsync repeat programs nothing, as before BD-170 ... */
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==8 && w.ImmediatePromotions==0);
    /* ... but an immediate request for E programs E again, immediate, and is observed. Not a new flip. */
    request.Flags.Value=0;request.Flags.FlipImmediate=1;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==9 && plane_card==0xE000 && programmed_immediate && observed==7 && observed_address==0xE000);
    CHECK(w.ImmediatePromotions==1 && w.Flips==flips && w.Source[0].PrimaryAddress.QuadPart==0xE000 && !w.Source[0].DesiredOwed);
    /* The pending bit alone is enough (EARLIEST_INUSE may already name E), and so is EARLIEST_INUSE alone. */
    displayed=0xE000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==10 && w.ImmediatePromotions==2);
    pending=0;displayed=0xB000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==11 && w.ImmediatePromotions==3);
    /* Once the hardware is on E, an immediate E is complete as it stands. */
    displayed=0xE000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==11 && w.ImmediatePromotions==3 && observed==9);
    /* A promotion that dcn.c refuses before its write sequence returns that refusal, publishes nothing new and is not
     * observed. */
    pending=1;hardware_result=STATUS_ACCESS_DENIED;seen=observed;before=hardware;
    CHECK(Flip(&d,&request)==STATUS_ACCESS_DENIED);
    CHECK(hardware==before+1 && observed==seen && w.ImmediatePromotions==3 && w.Source[0].PrimaryAddress.QuadPart==0xE000);
    CHECK(!(w.Source[0].PrimarySequence&1) && !w.Faulting);
    hardware_result=STATUS_SUCCESS;
    /* With the flip gate closed no hardware is written, so there is nothing to promote or observe. */
    d.VidPnFlipEnabled=0;before=hardware;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==before && observed==seen && w.ImmediatePromotions==3);
    request.PrimaryAddress.QuadPart=0xF000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==before && observed==seen && w.Source[0].PrimaryAddress.QuadPart==0xF000);
    d.VidPnFlipEnabled=1;pending=0;displayed=0xF000;
    /* After immediate flips, the next vsync flip carries the vsync type again. */
    request.Flags.Value=0;request.PrimaryAddress.QuadPart=0x10000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(plane_card==0x10000 && !programmed_immediate && observed==seen);
    /* A refused immediate programming is not observed either. */
    request.Flags.Value=0;request.Flags.FlipImmediate=1;request.PrimaryAddress.QuadPart=0x11000;
    hardware_result=STATUS_ACCESS_DENIED;
    qpc_before=locked_qpc_reads;
    CHECK(Flip(&d,&request)==STATUS_ACCESS_DENIED);
    CHECK(locked_qpc_reads==qpc_before+3); /* The refusal leaves only the start stamp. */
    CHECK(observed==seen && w.Source[0].PrimaryAddress.QuadPart==0x10000);
    hardware_result=STATUS_SUCCESS;
    /* DONE_LATE (the first sample already past the bound) is P' too: success. */
    observe_outcome=BC250_DCN_IMMEDIATE_DONE_LATE;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(observed==seen+1 && w.Source[0].PrimaryAddress.QuadPart==0x11000 && !w.Faulting);
    /* The observation is legal above DISPATCH_LEVEL; only the vsync arm is skipped there. */
    CHECK(level ? w.FlipsAboveDispatch>0 : w.FlipsAboveDispatch==0);
    CHECK(w.FlipResults[BC250_FLIP_RESULT_UNPROVEN]==0 && w.FlipFaults==0 && dpcs==0);
}
/* BD-170 r6: U, an immediate request programmed without P' in the call (PENDING, PRIMARY_OTHER, READ_FAILED,
 * SUPERSEDED). The hardware has the request, so it is Desired; the answer is STATUS_DEVICE_HARDWARE_ERROR, never
 * success (the OS would release a surface the plane may still read) and never STATUS_DEVICE_BUSY (facts M902). E5:
 * FAULTING, the blank request and the DPC inside L, the node of the call's first context. From then on F0: every
 * request is answered the error with nothing programmed, and no writer can begin. The DPC makes one DMA_PAGE_FAULTED
 * notification and the drain record. */
static void ImmediateUnproven(int level)
{
    static const ULONG unproven[]={BC250_DCN_IMMEDIATE_PENDING,BC250_DCN_IMMEDIATE_PRIMARY_OTHER,
                                   BC250_DCN_IMMEDIATE_READ_FAILED,BC250_DCN_IMMEDIATE_SUPERSEDED};
    BC250_WDDM_OBJECT context={0};
    unsigned i;
    context.Magic=BC250_WDDM_MAGIC_CONTEXT;context.NodeOrdinal=1;
    for(i=0;i<sizeof(unproven)/sizeof(unproven[0]);i++){
        BC250_WDDM w;BC250_DEVICE d;
        DXGKARG_SETVIDPNSOURCEADDRESS request={0};
        ULONG generation=7;
        Setup(&d,&w,level);
        /* Half of the cases with the VSync off: r5b answered success there when its own vblank was not live, and r6
         * has no such exception. */
        w.VSyncEnabled=(i&1)?0:1;
        request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.Flags.FlipImmediate=1;
        request.ContextCount=1;request.Context[0]=&context;
        observe_outcome=unproven[i];request.PrimaryAddress.QuadPart=0x20000;
        CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR);
        CHECK(hardware==1 && observed==1 && plane_card==0x20000 && programmed_immediate);
        CHECK(w.Source[0].PrimaryAddress.QuadPart==0x20000 && w.Flips==1 && !w.Source[0].PrimaryNeedsRestore && !w.Source[0].DesiredOwed);
        CHECK(w.FlipEdges[BC250_FLIP_EDGE_PROGRAM]==1 && w.FlipResults[BC250_FLIP_RESULT_UNPROVEN]==1);
        CHECK(w.Faulting==1 && w.FaultCode==BC250_FLIP_FAULT_UNPROVEN && w.FaultNode==1 && w.FlipFaults==1);
        /* Inside L: the blank request and the DPC request, no notification yet (DxgkCbNotifyInterrupt is not made
         * inside dxgmms2's own DIRQL call). */
        CHECK(fault_blanks==1 && dpcs==1 && w.FaultNotify==1 && faults_notified==0 && !(w.Source[0].PrimarySequence&1));
        CHECK(arms==(level?0u:1u));
        /* F0: nothing programmed, the error answered, the fault not entered again. */
        request.PrimaryAddress.QuadPart=0x21000;
        CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR);
        request.Flags.Value=0;request.PrimaryAddress.QuadPart=0x22000;
        CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR);
        CHECK(hardware==1 && w.FlipEdges[BC250_FLIP_EDGE_FAULTING]==2 && w.FlipFaults==1 && dpcs==1);
        CHECK(w.Source[0].PrimaryAddress.QuadPart==0x20000 && fault_blanks==1);
        /* The DPC: the notification once, with the drain record. */
        FaultDpc(&d);
        CheckFault(BC250_FLIP_FAULT_UNPROVEN,1);
        CHECK(w.FaultNotified==1 && w.FaultNotifyFailed==0 && w.FaultNotify==0 && dpcs==2);
        CHECK(w.FaultDrain==BC250_FLIP_DRAIN_DRAINED && w.FaultDrainReads==1);
        FaultDpc(&d);
        CHECK(faults_notified==1 && w.FaultNotified==1);
        /* No writer begins in FAULTING. */
        CHECK(!Begin(&d,&generation) && generation==0 && w.WriterFaulting==1 && !w.Source[0].WriterActive);
    }
}
/* BD-170 r6: E5's DPC. The node: the call's first context when it is one of this driver's with a node in range, else
 * node 0. The drain record: at most BC250_FLIP_DRAIN_READS reads 1 us apart, DRAINED or UNKNOWN. The notification
 * that could not be made is counted and not made again; a fault in FAULTING is counted only. */
static void FaultDpcs(void)
{
    static const struct {int state;unsigned after;ULONG drain;LONG reads;unsigned stalls;} drains[]={
        {1,0,BC250_FLIP_DRAIN_DRAINED,1,0},
        {0,3,BC250_FLIP_DRAIN_DRAINED,3,2},
        {0,0,BC250_FLIP_DRAIN_UNKNOWN,(LONG)BC250_FLIP_DRAIN_READS,BC250_FLIP_DRAIN_READS-1},
        {-1,0,BC250_FLIP_DRAIN_UNKNOWN,1,0}};
    BC250_WDDM_OBJECT context={0},allocation={0};
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    unsigned i;
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.Flags.FlipImmediate=1;request.PrimaryAddress.QuadPart=0x30000;
    for(i=0;i<sizeof(drains)/sizeof(drains[0]);i++){
        Setup(&d,&w,0);observe_outcome=BC250_DCN_IMMEDIATE_PENDING;
        CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR && w.Faulting);
        hubp_state=drains[i].state;hubp_drain_after=drains[i].after;hubp_reads=0;stalls1=0;
        FaultDpc(&d);
        CHECK(w.FaultDrain==(LONG)drains[i].drain && w.FaultDrainReads==drains[i].reads && stalls1==drains[i].stalls);
        CHECK(faults_notified==1 && w.FaultNotified==1);
    }
    /* The node: a context of this driver on node 1; another object; a node out of range; no context at all. */
    context.Magic=BC250_WDDM_MAGIC_CONTEXT;allocation.Magic=BC250_WDDM_MAGIC_ALLOCATION;allocation.NodeOrdinal=1;
    {
        static const struct {int which;UINT node;UINT expect;} nodes[]={{1,1,1},{2,1,0},{1,BC250_WDDM_NODE_COUNT_MAX,0},{0,1,0}};
        for(i=0;i<sizeof(nodes)/sizeof(nodes[0]);i++){
            Setup(&d,&w,0);observe_outcome=BC250_DCN_IMMEDIATE_PENDING;
            context.NodeOrdinal=nodes[i].node;
            request.ContextCount=nodes[i].which?1:0;
            request.Context[0]=nodes[i].which==1?(HANDLE)&context:(HANDLE)&allocation;
            CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR && w.FaultNode==nodes[i].expect);
            FaultDpc(&d);
            CheckFault(BC250_FLIP_FAULT_UNPROVEN,nodes[i].expect);
        }
        request.ContextCount=0;request.Context[0]=NULL;
    }
    /* The notification fails (no NotifyInterrupt): counted, NOT sent, the drain still recorded, and not tried again. */
    Setup(&d,&w,0);observe_outcome=BC250_DCN_IMMEDIATE_PENDING;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR);
    d.Dxgk.DxgkCbNotifyInterrupt=NULL;
    FaultDpc(&d);
    CHECK(w.FaultNotifyFailed==1 && w.FaultNotified==0 && w.FaultDrain==BC250_FLIP_DRAIN_DRAINED && w.FaultNotify==0);
    d.Dxgk.DxgkCbNotifyInterrupt=TestNotify;
    FaultDpc(&d);
    CHECK(faults_notified==0 && w.FaultNotifyFailed==1);
    /* No DPC could be requested at the fault: counted; the notification still waits for the next DPC of this driver. */
    Setup(&d,&w,0);observe_outcome=BC250_DCN_IMMEDIATE_PENDING;
    d.Dxgk.DxgkCbQueueDpc=NULL;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR);
    CHECK(w.FaultNotifyFailed==1 && w.FaultNotify==1 && dpcs==0 && fault_blanks==1);
    d.Dxgk.DxgkCbQueueDpc=TestQueueDpc;
    FaultDpc(&d);
    CHECK(faults_notified==1 && w.FaultNotified==1);
    /* The blank request's status is kept, whatever it is. */
    Setup(&d,&w,0);observe_outcome=BC250_DCN_IMMEDIATE_PENDING;fault_blank_status=STATUS_IO_TIMEOUT;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR && w.FaultBlank==STATUS_IO_TIMEOUT);
    /* No WDDM state: the DPC does nothing. */
    d.Wddm=NULL;FaultDpc(&d);d.Wddm=&w;
    CHECK(faults_notified==0);
}
/* A write sequence that ran and failed is unknown, never proof that nothing was written: E5 with
 * BC250_FLIP_FAULT_PROGRAM. Nothing is published, and the teardown record keeps the new object, which the plane may
 * read. Begin refuses in FAULTING, so destroy must keep the allocation instead of taking an unsynchronized fallback. */
static void FaultProgram(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    BC250_WDDM_OBJECT game={0},context={0};
    Setup(&d,&w,level);
    game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0x6001;game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;
    game.ScanoutWidth=1366;game.ScanoutHeight=768;game.ScanoutPitch=5632;game.UmdBytes=5632ull*768;
    game.ScanoutFormat=D3DDDIFMT_A8R8G8B8;
    context.Magic=BC250_WDDM_MAGIC_CONTEXT;context.NodeOrdinal=1;
    w.Source[0].ScanoutObject=0x6000;
    hardware_result=STATUS_IO_TIMEOUT;hardware_wrote=1;
    request.hAllocation=&game;request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.PrimaryAddress.QuadPart=0x61000;
    request.ContextCount=1;request.Context[0]=&context;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR);
    CHECK(hardware==1 && w.FlipResults[BC250_FLIP_RESULT_FAULT_PROGRAM]==1 && w.ScanoutFlips==0);
    CHECK(w.Faulting && w.FaultCode==BC250_FLIP_FAULT_PROGRAM && w.FaultNode==1 && fault_blanks==1 && dpcs==1);
    CHECK(w.Source[0].ScanoutObject==(LONGLONG)game.Serial && w.Source[0].PrimaryAddress.QuadPart==0x1000 && !w.Source[0].DesiredOwed);
    CHECK(!(w.Source[0].PrimarySequence&1));
    /* F0 from here on: the same request again programs nothing. */
    hardware_result=STATUS_SUCCESS;hardware_wrote=0;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR && hardware==1 && w.FlipEdges[BC250_FLIP_EDGE_FAULTING]==1);
    FaultDpc(&d);
    CheckFault(BC250_FLIP_FAULT_PROGRAM,1);
    CHECK(!NT_SUCCESS(Destroy(&d,&game)));
    CHECK(freed==0 && w.DestroyUnsynchronized==0 && w.WriterFaulting==1);
    CHECK(w.Source[0].ScanoutObject==(LONGLONG)game.Serial && w.Source[0].PrimaryAddress.QuadPart==0x1000);
}
/* BD-170 r6: F1. A request that meets an odd generation with no writer, or a writer with an even generation, was not
 * serialized by L, which facts M904 says cannot happen: E5 with BC250_FLIP_FAULT_OVERLAP, nothing programmed. */
static void Overlap(int level)
{
    int k;
    for(k=0;k<2;k++){
        BC250_WDDM w;BC250_DEVICE d;
        DXGKARG_SETVIDPNSOURCEADDRESS request={0};
        Setup(&d,&w,level);
        if(k==0)w.Source[0].PrimarySequence=3;else w.Source[0].WriterActive=TRUE;
        request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.PrimaryAddress.QuadPart=0x60000;
        CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR);
        CHECK(w.FlipEdges[BC250_FLIP_EDGE_OVERLAP]==1 && hardware==0 && w.Source[0].PrimaryAddress.QuadPart==0x1000 && w.Flips==0);
        CHECK(w.Faulting && w.FaultCode==BC250_FLIP_FAULT_OVERLAP && w.FaultNode==BC250_WDDM_NODE_3D);
        CHECK(fault_blanks==1 && dpcs==1 && w.FaultNotify==1 && w.Source[0].PrimarySequence==(k?0:3) && hubp_reads==0);
        FaultDpc(&d);
        CheckFault(BC250_FLIP_FAULT_OVERLAP,0);
    }
}
/* R7 writer ownership: Begin retires the application surface through the reserved bridge before it publishes
 * WriterActive. That proof does not fulfill a new request's immediate or next-VSync timing. Requests during a
 * hardware writer are refused without publishing anything; End restores the original Desired inside L. */
static void Writers(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    BC250_WDDM_OBJECT game[3];
    BC250_WDDM_WU_COPY copy;
    ULONG generation;
    unsigned k,i,hw,sections,timing;
    memset(game,0,sizeof(game));
    for(i=0;i<3;i++){
        game[i].Magic=BC250_WDDM_MAGIC_ALLOCATION;game[i].Serial=0x5001+i;game[i].UmdAlloc=1;game[i].ScanoutRequested=1;game[i].Scannable=1;
        game[i].ScanoutWidth=1366;game[i].ScanoutHeight=768;game[i].ScanoutPitch=5632;game[i].UmdBytes=5632ull*768;
        game[i].ScanoutFormat=D3DDDIFMT_A8B8G8R8;
    }
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    for(k=BC250_WRITER_MODESET_COMMIT;k<BC250_WRITER_KINDS;k++)for(timing=0;timing<2;timing++){
        Setup(&d,&w,level);begin_kind=k;
        request.Flags.Value=0;request.hAllocation=&game[0];request.PrimaryAddress.QuadPart=0x30000;
        CHECK(Flip(&d,&request)==STATUS_SUCCESS);
        displayed=0x30000;Vblank(&d);
        CHECK(reported==0x30000 && !w.Source[0].DesiredOwed);
        hw=hardware;
        CHECK(Begin(&d,&generation));
        CHECK(w.Source[0].WriterActive && (w.Source[0].PrimarySequence&1) && !w.Source[0].WriterDeposit && !w.Source[0].WriterResumed);
        CHECK(bridge_writes==1 && plane_card==(LONGLONG)BRIDGE_CARD && hardware==hw);
        /* W-u's old success could retire A without satisfying B's timing. Both timing modes keep A owned and
         * unchanged, irrespective of the reserved bridge's DRAINED readback. */
        hubp_state=(k%3)==0?1:(k%3)==1?0:-1;
        request.hAllocation=&game[1];request.PrimaryAddress.QuadPart=0x40000;
        request.Flags.Value=0;request.Flags.FlipImmediate=timing;request.Flags.FlipOnNextVSync=!timing;
        CHECK(Flip(&d,&request)==STATUS_DEVICE_BUSY && !w.Faulting && !w.Source[0].DesiredOwed);
        CHECK(hardware==hw && plane_card==(LONGLONG)BRIDGE_CARD && w.Source[0].ScanoutObject==(LONGLONG)game[0].Serial);
        CHECK(w.Source[0].PrimaryAddress.QuadPart==0x30000 && !w.Source[0].WriterDeposit && w.WuRecordNext==0);
        /* Resume authorizes reserved storage only. Neither a stale B nor C can become End's target. */
        CHECK(Resume(&d)==STATUS_SUCCESS && w.Source[0].WriterResumed);
        request.hAllocation=&game[2];request.PrimaryAddress.QuadPart=0x50000;
        CHECK(Flip(&d,&request)==STATUS_DEVICE_BUSY && !w.Faulting && !w.Source[0].WriterDeposit);
        CHECK(w.Source[0].PrimaryAddress.QuadPart==0x30000 && w.Source[0].ScanoutObject==(LONGLONG)game[0].Serial && !w.Source[0].DesiredOwed);
        CHECK(w.WriterBusy==2 && w.Flips==1 && w.WuRecordNext==0);
        CHECK(Destroy(&d,&game[2])==STATUS_SUCCESS && freed==1);
        CHECK(plane_card==(LONGLONG)BRIDGE_CARD && hardware==hw && w.Source[0].WriterActive);
        CHECK(End(&d,generation,FALSE)==STATUS_SUCCESS);
        CHECK(hardware==hw+1 && plane_card==0x30000 && w.Source[0].PrimaryAddress.QuadPart==0x30000);
        CHECK(!w.Source[0].WriterActive && !w.Source[0].WriterDeposit && !(w.Source[0].PrimarySequence&1));
        CHECK(w.Source[0].ScanoutObject==(LONGLONG)game[0].Serial && !w.Source[0].PrimaryNeedsRestore && !w.Source[0].DesiredOwed);
        CHECK(w.FlipFaults==0 && fault_blanks==0 && faults_notified==0);
        /* After End the OS can retry B. This real immediate completion can finally release A. */
        request.hAllocation=&game[1];request.PrimaryAddress.QuadPart=0x40000;
        request.Flags.Value=0;request.Flags.FlipImmediate=1;
        CHECK(Flip(&d,&request)==STATUS_SUCCESS && plane_card==0x40000 && w.Source[0].ScanoutObject==(LONGLONG)game[1].Serial);
        CHECK(Destroy(&d,&game[0])==STATUS_SUCCESS && freed==2 && plane_card==0x40000);
    }

    /* A next-VSync flip accepted before Begin remains owed. Refusing a new request cannot consume that debt. */
    Setup(&d,&w,level);
    request.Flags.Value=0;request.hAllocation=NULL;request.PrimaryAddress.QuadPart=0x20000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].DesiredOwed);
    CHECK(Begin(&d,&generation));
    request.PrimaryAddress.QuadPart=0x21000;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_BUSY && !w.Source[0].WriterDeposit && w.Source[0].DesiredOwed);
    CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS && plane_card==0x20000);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0x20000 && !w.Source[0].PrimaryNeedsRestore);
    CHECK(w.Source[0].DesiredOwed && !programmed_immediate);
    pending=0;displayed=0x20000;Vblank(&d);
    CHECK(reported==0x20000 && !w.Source[0].DesiredOwed && w.OwedReported==1);
    CHECK(Begin(&d,&generation));
    request.Flags.FlipImmediate=1;request.PrimaryAddress.QuadPart=0x22000;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_BUSY && !w.Source[0].DesiredOwed);
    CHECK(End(&d,generation,FALSE)==STATUS_SUCCESS && plane_card==0x20000);

    /* Resume with no writer exports no app state; high IRQL cannot acquire its section. */
    sections=syncs;
    CHECK(Resume(&d)==STATUS_INVALID_DEVICE_STATE && syncs==sections+1 && !w.Source[0].WriterResumed);
    {
        BC250_WRITER_CLAIM probeClaim = { BC250_SCANOUT_SOURCE_UNBOUND, 0u,
            Bc250WriterGateEnsureEpoch(&d.DisplayLifecycle.WriterGate) };
        irq=TEST_DIRQL;
        CHECK(!NT_SUCCESS(WddmWriterResumeClaim(&d,&probeClaim)) && syncs==sections+1);
        irq=level?TEST_DIRQL:0;
    }

    /* Invalidate removes the old Desired. A request refused during the writer cannot survive as a new Desired. */
    Setup(&d,&w,level);
    w.Source[0].ScanoutObject=0x55;w.Source[0].PrimaryPlaneFormat=BC250_PLANE_FORMAT_ARGB8888;
    CHECK(Begin(&d,&generation));
    CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0 && w.Source[0].PrimaryNeedsRestore && w.Source[0].PrimaryPitch==0 && w.Source[0].ScanoutObject==0);
    CHECK(plane_card==(LONGLONG)BRIDGE_CARD && hardware==0);
    w.Source[0].PrimaryPitch=5632;
    CHECK(Begin(&d,&generation));
    request.Flags.Value=0;request.PrimaryAddress.QuadPart=0x27000;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_BUSY);
    CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS);
    CHECK(plane_card==(LONGLONG)BRIDGE_CARD && w.Source[0].PrimaryAddress.QuadPart==0 && w.Source[0].PrimaryNeedsRestore);

    /* A closed flip gate carries only software state. The timer still owns a next-VSync completion. */
    Setup(&d,&w,level);d.VidPnFlipEnabled=0;
    CHECK(Begin(&d,&generation) && bridge_writes==0);
    request.Flags.Value=0;request.PrimaryAddress.QuadPart=0x28000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].DesiredOwed);
    CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS);
    CHECK(hardware==0 && otg_reads==0 && w.Source[0].PrimaryAddress.QuadPart==0x28000 && w.Source[0].DesiredOwed);
    CHECK(Begin(&d,&generation) && bridge_writes==0);
    request.Flags.Value=0;request.Flags.FlipImmediate=1;request.PrimaryAddress.QuadPart=0x28500;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && !w.Source[0].DesiredOwed);
    CHECK(hubp_reads==0 && w.FlipEdges[BC250_FLIP_EDGE_DEPOSIT_VSYNC]==2 && w.WuRecordNext==0);
    CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS);
    CHECK(hardware==0 && otg_reads==0 && w.Source[0].PrimaryAddress.QuadPart==0x28500);
    /* D3 flush removes report debt before the power writer invalidates the primary. */
    Setup(&d,&w,level);
    request.Flags.Value=0;request.PrimaryAddress.QuadPart=0x29000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].DesiredOwed);
    irq=0;WddmFlipFlushed(&d);irq=level?TEST_DIRQL:0;
    CHECK(!w.Source[0].DesiredOwed && w.FlipFlushes==1);
    hw=hardware;CHECK(Begin(&d,&generation));CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS);
    CHECK(hardware==hw && w.Source[0].PrimaryAddress.QuadPart==0);

    /* End cannot complete an owed application flip through a stopped or unreadable OTG. */
    for(k=0;k<2;k++){
        Setup(&d,&w,level);
        request.PrimaryAddress.QuadPart=0x2A000;
        CHECK(Flip(&d,&request)==STATUS_SUCCESS);CHECK(Begin(&d,&generation));
        otg_state=k?-1:0;hw=hardware;
        CHECK(End(&d,generation,FALSE)==STATUS_DEVICE_HARDWARE_ERROR);
        CHECK(w.Faulting && w.FaultCode==BC250_FLIP_FAULT_OWED_STOPPED && hardware==hw && fault_blanks==1);
    }

    /* A refused bridge has not released the old allocation. Failure after a write is a hardware failure, not a
     * normal writer conflict. A post-write failure must retain ownership for recovery. */
    /* BD-195: a refused bridge (31v2's LINK_DISABLE) is counted by kind and logged with its site and status, outside
     * L and without E5; 31v2 left neither a counter nor a line. */
    Setup(&d,&w,level);bridge_result=STATUS_ACCESS_DENIED;begin_kind=BC250_WRITER_LINK_DISABLE;
    CHECK(!Begin(&d,&generation) && !w.Source[0].WriterActive && !(w.Source[0].PrimarySequence&1));
    CHECK(plane_card==0x1000 && hardware==0 && !w.Faulting);
    CHECK(w.WriterRefused==1 && w.WriterRefusedByKind[BC250_WRITER_LINK_DISABLE]==1);
    CHECK(w.WriterRefusedKind==BC250_WRITER_LINK_DISABLE && w.WriterRefusedSite==BC250_WRITER_REFUSED_BRIDGE);
    CHECK(w.WriterRefusedAnswer==BC250_WRITER_BEGIN_REFUSED && w.WriterRefusedStatus==STATUS_ACCESS_DENIED);
    CHECK(logs==2 && w.FlipFaults==0 && faults_notified==0 && dpcs==0);
    Setup(&d,&w,level);bridge_result=STATUS_IO_TIMEOUT;bridge_wrote=TRUE;
    CHECK(!Begin(&d,&generation) && w.Source[0].WriterActive && (w.Source[0].PrimarySequence&1) && w.Faulting && fault_blanks==1);
    CHECK(w.WriterRefused==1 && w.WriterRefusedSite==BC250_WRITER_REFUSED_FAULTING);
    CHECK(w.WriterRefusedStatus==STATUS_IO_TIMEOUT);

    /* A different writer owns the generation: Begin is bounded and never makes the interrupted writer progress. */
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;
    CHECK(!Begin(&d,&generation) && syncs==121 && stalls10==20 && delays==100 && w.Source[0].PrimarySequence==5 && bridge_writes==0);
    CHECK(w.WriterRefused==1 && w.WriterRefusedSite==BC250_WRITER_REFUSED_RETRY && logs==2);
    CHECK(w.WriterRefusedStatus==STATUS_DEVICE_BUSY && w.WriterRefusedAnswer==BC250_WRITER_BEGIN_RETRY);
    w.Source[0].PrimarySequence=6;w.Source[0].WriterActive=FALSE;w.Faulting=1;sections=syncs;
    CHECK(!Begin(&d,&generation) && syncs==sections+1 && bridge_writes==0);
    CHECK(w.WriterRefused==2 && w.WriterRefusedSite==BC250_WRITER_REFUSED_FAULTING && logs==4);
    /* Above PASSIVE_LEVEL the refusal is counted, never logged (GuardLog takes a spin lock). */
    {
        BC250_WRITER_CLAIM highClaim;
        w.Faulting=0;irq=TEST_DIRQL;
        CHECK(!WddmPrimaryExclusiveBeginClaim(&d,BC250_SCANOUT_SOURCE_UNBOUND,BC250_WRITER_HDMI_START,&highClaim,NULL) && syncs==sections+1);
        CHECK(w.WriterRefused==3 && w.WriterRefusedByKind[BC250_WRITER_HDMI_START]==1 && logs==4);
        CHECK(w.WriterRefusedSite==BC250_WRITER_REFUSED_IRQL && w.WriterHigh==1);
        irq=level?TEST_DIRQL:0;
    }
    /* BD-575: a contending writer (for example, LINK_COMMIT after WddmDestroyRestore) waits out fast spin or 20/45 ms retirement. */
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;delay_wddm=&w;stall_release_at=5;
    CHECK(Begin(&d,&generation) && generation==6 && stalls10==5 && delays==0 && syncs==7 && bridge_writes==1);
    CHECK(End(&d,generation,FALSE)==STATUS_SUCCESS && !w.Source[0].WriterActive && w.Source[0].PrimarySequence==8);
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;delay_wddm=&w;delay_release_at=20;
    CHECK(Begin(&d,&generation) && generation==6 && stalls10==20 && delays==20 && syncs==42 && bridge_writes==1);
    CHECK(End(&d,generation,FALSE)==STATUS_SUCCESS && !w.Source[0].WriterActive && w.Source[0].PrimarySequence==8);
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;delay_wddm=&w;delay_release_at=45;
    CHECK(Begin(&d,&generation) && generation==6 && stalls10==20 && delays==45 && bridge_writes==1);
    CHECK(End(&d,generation,FALSE)==STATUS_SUCCESS && !w.Source[0].WriterActive && w.Source[0].PrimarySequence==8);
    /* Coarse 15.625 ms Windows timer ticks hit the 100 ms QPC wall-clock cap at 7 sleeps, not 100 sleeps (1.56 s). */
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;delay_qpc_step=15625;
    CHECK(!Begin(&d,&generation) && stalls10==20 && delays==7 && syncs==28 && bridge_writes==0);
    CHECK(w.WriterRefusedSite==BC250_WRITER_REFUSED_RETRY && w.WriterRefusedStatus==STATUS_DEVICE_BUSY);
    /* Backward QPC jump and huge overflow-threshold delta terminate immediately before sleeping. */
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;qpc_jump_arm=2;qpc_jump_delta=-10;
    CHECK(!Begin(&d,&generation) && stalls10==20 && delays==0 && syncs==21 && w.WriterRefusedSite==BC250_WRITER_REFUSED_RETRY);
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;qpc_jump_arm=2;qpc_jump_delta=(0x7FFFFFFFFFFFFFFFLL/1000000LL)+100LL;
    CHECK(!Begin(&d,&generation) && stalls10==20 && delays==0 && syncs==21 && w.WriterRefusedSite==BC250_WRITER_REFUSED_RETRY);
    /* A frozen, zero-frequency, or negative-frequency QPC still terminates via the bounded iteration cap. */
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;qpc_frozen=1;
    CHECK(!Begin(&d,&generation) && stalls10==20 && delays==100 && syncs==121 && w.WriterRefusedSite==BC250_WRITER_REFUSED_RETRY);
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;d.DcnQpcFrequency=0;
    CHECK(!Begin(&d,&generation) && stalls10==20 && delays==100 && syncs==121 && w.WriterRefusedSite==BC250_WRITER_REFUSED_RETRY);
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;d.DcnQpcFrequency=-1;
    CHECK(!Begin(&d,&generation) && stalls10==20 && delays==100 && syncs==121 && w.WriterRefusedSite==BC250_WRITER_REFUSED_RETRY);
    /* Transition to FAULTING while sleeping refuses on the next wake without finishing the retry budget. */
    Setup(&d,&w,level);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;delay_wddm=&w;delay_fault_at=5;
    CHECK(!Begin(&d,&generation) && stalls10==20 && delays==5 && bridge_writes==0);
    CHECK(w.WriterRefusedSite==BC250_WRITER_REFUSED_FAULTING && w.WriterFaulting==1);
    d.Wddm=NULL;generation=9;
    CHECK(Begin(&d,&generation) && generation==0);
    CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS);

    /* The record-copy section is independently refused; no copied diagnostic data can grant ownership. */
    Setup(&d,&w,level);sections=syncs;
    CHECK(WuCopy(&d,&copy) && syncs==sections+1 && copy.Next==0);
    sync_refusals=1;
    CHECK(!WuCopy(&d,&copy) && copy.Next==0);
}
/* BD-407 (HLK FSPresentMS case 12, WATCHDOG-20261125-2040.dmp): the rule of the flip state machine, "an accepted flip
 * is always retired by exactly one CRTC_VSYNC report that carries its address". The DP sink dropped the link, and the
 * physical detach writer (LINK_DISABLE) could not program the owed next-VSync flip at its End: the program was refused
 * and End dropped the debt (OwedInvalidated 1, EndPrograms 0, DesiredOwed 0, PrimaryAddress 0). No later report carried
 * the flip's address, and the drain of dxgmms2's flip queue timed out: TDR 0x117. */
static void OwedAcrossDetach(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    ULONG generation;
    unsigned i;
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;

    /* 1. The dump's sequence. The flip is accepted and owed when the detach writer begins. The writer blanks the plane
     * on the bridge, and End's program of the owed flip is refused, so nothing is written. */
    Setup(&d,&w,level);begin_kind=BC250_WRITER_LINK_DISABLE;
    request.Flags.Value=0;request.PrimaryAddress.QuadPart=0x20000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].DesiredOwed && ReportsOf(0x20000)==0);
    CHECK(Begin(&d,&generation));
    CHECK(plane_card==(LONGLONG)BRIDGE_CARD);
    plane_blanked=1;hardware_result=STATUS_NOT_SUPPORTED;
    CHECK(End(&d,generation,TRUE)==STATUS_NOT_SUPPORTED);
    CHECK(w.EndPrograms==0 && w.OwedInvalidated==1 && !w.Source[0].DesiredOwed && w.Source[0].PrimaryAddress.QuadPart==0);
    CHECK(plane_card==(LONGLONG)BRIDGE_CARD && !w.Faulting && faults_notified==0);
    /* The debt is kept: the next vblank's report carries the flip's address, once. */
    CHECK(w.Source[0].RetireOwed && w.Source[0].RetireAddress.QuadPart==0x20000 && ReportsOf(0x20000)==0);
    Vblank(&d);
    CHECK(reports==1 && reported==0x20000 && ReportsOf(0x20000)==1);
    CHECK(!w.Source[0].RetireOwed && w.OwedRetired==1 && w.OwedReported==1);
    /* Later vblanks report what the plane holds, the bridge, and never the retired address again. */
    for(i=0;i<3;i++)Vblank(&d);
    CHECK(reports==4 && reported==(LONGLONG)BRIDGE_CARD && ReportsOf(0x20000)==1 && w.OwedRetired==1);

    /* 2. A flip that the hardware refuses while the link is detached is not accepted and owes nothing. */
    request.PrimaryAddress.QuadPart=0x21000;
    CHECK(Flip(&d,&request)==STATUS_NOT_SUPPORTED);
    CHECK(!w.Source[0].DesiredOwed && !w.Source[0].RetireOwed && w.Source[0].PrimaryAddress.QuadPart==0);
    Vblank(&d);
    CHECK(reported==(LONGLONG)BRIDGE_CARD && ReportsOf(0x21000)==0 && w.OwedRetired==1 && w.OwedReported==1);

    /* 3. A flip accepted while the link is detached: the write goes to the blanked plane, which does not latch it (the
     * pending bit stays set). The plane cannot show it, so the next vblank retires it in software, once. */
    hardware_result=STATUS_SUCCESS;pending=1;
    request.PrimaryAddress.QuadPart=0x22000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].DesiredOwed && plane_card==0x22000);
    CHECK(displayed==(LONGLONG)BRIDGE_CARD && !w.Source[0].RetireOwed);
    Vblank(&d);
    CHECK(reported==0x22000 && ReportsOf(0x22000)==1);
    CHECK(!w.Source[0].DesiredOwed && w.OwedReported==2 && w.OwedRetired==2);
    for(i=0;i<3;i++)Vblank(&d);
    CHECK(reported==(LONGLONG)BRIDGE_CARD && ReportsOf(0x22000)==1 && w.OwedRetired==2);

    /* 4. Exactly once across the reconnect. The link commit writer unblanks the plane on the bridge, and the hardware
     * latches it; then a new flip is latched and retired by the hardware readback. Neither address that was retired in
     * software is reported again, and no debt is counted twice. */
    begin_kind=BC250_WRITER_LINK_COMMIT;
    CHECK(Begin(&d,&generation));
    plane_blanked=0;
    CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS && !w.Source[0].RetireOwed && w.EndPrograms==0);
    pending=0;displayed=(LONGLONG)BRIDGE_CARD;
    for(i=0;i<2;i++)Vblank(&d);
    CHECK(reported==(LONGLONG)BRIDGE_CARD);
    request.PrimaryAddress.QuadPart=0x23000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].DesiredOwed && plane_card==0x23000);
    pending=1;Vblank(&d);
    CHECK(reported==(LONGLONG)BRIDGE_CARD && w.Source[0].DesiredOwed);   /* not latched yet: no software retirement */
    pending=0;displayed=0x23000;
    for(i=0;i<3;i++)Vblank(&d);
    CHECK(reported==0x23000 && !w.Source[0].DesiredOwed && w.OwedReported==3 && w.OwedRetired==2);
    CHECK(ReportsOf(0x20000)==1 && ReportsOf(0x22000)==1 && !w.Source[0].RetireOwed);

    /* 5. The D3 flush ends the unprogrammed debt with no report: the OS flushed the flip queue. */
    Setup(&d,&w,level);begin_kind=BC250_WRITER_LINK_DISABLE;
    request.Flags.Value=0;request.PrimaryAddress.QuadPart=0x26000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && Begin(&d,&generation));
    hardware_result=STATUS_NOT_SUPPORTED;
    CHECK(End(&d,generation,TRUE)==STATUS_NOT_SUPPORTED && w.Source[0].RetireOwed);
    {const int saved=irq;irq=0;WddmFlipFlushed(&d);irq=saved;}
    CHECK(!w.Source[0].RetireOwed && w.FlipFlushes==1);
    Vblank(&d);
    CHECK(ReportsOf(0x26000)==0 && w.OwedRetired==0 && w.OwedReported==0);

    /* 6. Control: a writer End that programs the owed flip leaves it to the hardware readback, as before. */
    Setup(&d,&w,level);begin_kind=BC250_WRITER_LINK_COMMIT;
    request.Flags.Value=0;request.PrimaryAddress.QuadPart=0x24000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].DesiredOwed);
    CHECK(Begin(&d,&generation));
    CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS && plane_card==0x24000 && w.EndPrograms==1);
    CHECK(w.Source[0].DesiredOwed && !w.Source[0].RetireOwed && w.OwedInvalidated==0);
    pending=1;Vblank(&d);
    CHECK(ReportsOf(0x24000)==0 && w.Source[0].DesiredOwed);
    pending=0;displayed=0x24000;Vblank(&d);
    CHECK(ReportsOf(0x24000)==1 && !w.Source[0].DesiredOwed && w.OwedReported==1 && w.OwedRetired==0);

    /* 7. Control: SetVidPnSourceVisibility(FALSE) blanks the OTG data only (dcn.c DcnSetVisibility), so the plane is not
     * blanked and still latches. A flip that is not latched yet stays owed, and the hardware readback retires it. */
    Setup(&d,&w,level);
    request.Flags.Value=0;request.PrimaryAddress.QuadPart=0x25000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].DesiredOwed && plane_card==0x25000);
    pending=1;Vblank(&d);Vblank(&d);
    CHECK(ReportsOf(0x25000)==0 && reported==0x1000 && w.Source[0].DesiredOwed && w.OwedRetired==0);
    pending=0;displayed=0x25000;Vblank(&d);
    CHECK(ReportsOf(0x25000)==1 && !w.Source[0].DesiredOwed && w.OwedReported==1);
    CHECK(w.OwedRetired==0 && !w.Source[0].RetireOwed && w.OwedInvalidated==0);
}
/* A flip on another processor that wins L just before a section: interleave_request at PASSIVE_LEVEL. */
static void FirstFlip(BC250_DEVICE *d)
{
    const int level=irq;
    irq=0;CHECK(Bc250WddmSetVidPnSourceAddress(d,&interleave_request)==STATUS_SUCCESS);irq=level;
}
static void RefusedFlip(BC250_DEVICE *d)
{
    const int level=irq;
    irq=0;CHECK(Bc250WddmSetVidPnSourceAddress(d,&interleave_request)==STATUS_DEVICE_BUSY);irq=level;
}
/* DestroyAllocation retires the application surface before it frees it. An active writer already owns a reserved
 * bridge, so destroy can remove its matching Desired under L without nesting another writer or touching hardware. */
static void DestroyWriter(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    BC250_WDDM_OBJECT game[4];
    unsigned i,sections;
    ULONG generation;
    memset(game,0,sizeof(game));
    for(i=0;i<4;i++){
        game[i].Magic=BC250_WDDM_MAGIC_ALLOCATION;game[i].Serial=0x8001+i;game[i].UmdAlloc=1;game[i].ScanoutRequested=1;game[i].Scannable=1;
        game[i].ScanoutWidth=1366;game[i].ScanoutHeight=768;game[i].ScanoutPitch=5632;game[i].UmdBytes=5632ull*768;
        game[i].ScanoutFormat=D3DDDIFMT_A8B8G8R8;
    }
    Setup(&d,&w,0);
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    request.hAllocation=&game[0];request.PrimaryAddress.QuadPart=0x30000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].ScanoutObject==(LONGLONG)game[0].Serial && w.Source[0].DesiredOwed);
    /* Begin proves the reserved bridge before Take clears the app Desired; End then closes ownership. */
    sections=syncs;
    CHECK(Destroy(&d,&game[0])==STATUS_SUCCESS);
    CHECK(bridge_writes==1 && plane_card==(LONGLONG)BRIDGE_CARD && syncs>sections && w.DestroyUnsynchronized==0);
    CHECK(w.Source[0].ScanoutObject==0 && w.Source[0].PrimaryAddress.QuadPart==0 && w.Source[0].PrimaryNeedsRestore && !w.Source[0].DesiredOwed);
    CHECK(!w.Source[0].WriterActive && !(w.Source[0].PrimarySequence&1) && w.ScanoutTeardowns==1 && freed==1);
    /* A flip on another processor after Begin is refused. It cannot replace the destroyed Desired or make End
     * program a surface for which the caller never received success. */
    w.Source[0].PrimaryPitch=5632;
    request.hAllocation=&game[1];request.PrimaryAddress.QuadPart=0x31000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].ScanoutObject==(LONGLONG)game[1].Serial);
    memset(&interleave_request,0,sizeof(interleave_request));
    interleave_request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;interleave_request.PrimaryAddress.QuadPart=0x32000;
    after_section_routine=WddmWriterBeginLocked;after_section=RefusedFlip;
    CHECK(Destroy(&d,&game[1])==STATUS_SUCCESS);
    CHECK(after_section==NULL && w.FlipEdges[BC250_FLIP_EDGE_DEPOSIT_VSYNC]==1 && w.WriterBusy==1);
    CHECK(plane_card==(LONGLONG)BRIDGE_CARD && w.EndPrograms==0 && w.Source[0].PrimaryAddress.QuadPart==0 && w.Source[0].PrimaryNeedsRestore);
    CHECK(w.Source[0].ScanoutObject==0 && !w.Source[0].WriterActive && !(w.Source[0].PrimarySequence&1));
    /* The record moved on before the section: a flip on another processor won L first. Nothing taken, nothing
     * restored, and End does not invalidate the primary that flip published. */
    request.hAllocation=&game[2];request.PrimaryAddress.QuadPart=0x33000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].ScanoutObject==(LONGLONG)game[2].Serial);
    {
        static DXGKARG_SETVIDPNSOURCEADDRESS first;
        memset(&first,0,sizeof(first));
        first.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;first.PrimaryAddress.QuadPart=0x34000;
        interleave_request=first;
        before_section=FirstFlip;
    }
    CHECK(Destroy(&d,&game[2])==STATUS_SUCCESS);
    CHECK(w.Source[0].ScanoutObject==0 && w.Source[0].PrimaryAddress.QuadPart==0x34000 && !w.Source[0].PrimaryNeedsRestore);
    CHECK(w.DestroyUnsynchronized==0 && !w.Source[0].WriterActive && !(w.Source[0].PrimarySequence&1));
    /* Another writer owns a proved bridge: taking its Desired is safe, needs no nested Begin, and leaves its
     * generation held. This is not the old unsynchronized restore after a failed Begin. */
    request.hAllocation=&game[3];request.PrimaryAddress.QuadPart=0x35000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].ScanoutObject==(LONGLONG)game[3].Serial);
    CHECK(Begin(&d,&generation));sections=syncs;
    CHECK(Destroy(&d,&game[3])==STATUS_SUCCESS);
    CHECK(w.DestroyUnsynchronized==0 && w.Source[0].ScanoutObject==0 && w.Source[0].PrimaryAddress.QuadPart==0);
    CHECK(syncs>sections && stalls10==0 && w.Source[0].WriterActive && (w.Source[0].PrimarySequence&1));
    CHECK(plane_card==(LONGLONG)BRIDGE_CARD);
    CHECK(End(&d,generation,FALSE)==STATUS_SUCCESS);
    /* A flip accepted while the only bound route is stopped writes nothing. Stopping a route writes nothing
     * either, so the plane still names the surface of the last programmed flip while the new one waits in
     * PrimaryAddress for the restore. Both objects are therefore in use at once, and DestroyAllocation, which
     * matches an object by these records, has to find either of them. */
    {
        BC250_WDDM_OBJECT deferred;
        BOOLEAN cbRan=FALSE;
        unsigned hwBefore;
        LONGLONG planeBefore;
        deferred=game[0];deferred.Serial=0x8011;
        Setup(&d,&w,0);
        Bc250OtgSetRunning(d.Otg,0u,FALSE);
        request.hAllocation=&deferred;request.PrimaryAddress.QuadPart=0x36000;
        request.Flags.Value=0;request.Flags.FlipImmediate=1;
        hwBefore=hardware;
        CHECK(Flip(&d,&request)==STATUS_SUCCESS && hardware==hwBefore);
        CHECK(w.Source[0].PrimaryNeedsRestore && w.Source[0].PrimaryAddress.QuadPart==0x36000 &&
              w.Source[0].PendingScanoutObject==(LONGLONG)deferred.Serial);
        /* The route returns: the restore programs the deferred address, and only now does the plane's own
         * record name that surface. */
        CHECK(WddmOtgSetRunningChecked(&d,0u,TRUE,&cbRan)==STATUS_SUCCESS && cbRan);
        CHECK(plane_card==0x36000 && Bc250OtgIsRunning(&d.Otg[0]) &&
              w.Source[0].ScanoutObject==(LONGLONG)deferred.Serial &&
              w.Source[0].PendingScanoutObject==0);
        /* The destroy of the restored surface takes the plane back to the reserved storage before the free. */
        CHECK(Destroy(&d,&deferred)==STATUS_SUCCESS);
        CHECK(plane_card==(LONGLONG)BRIDGE_CARD && freed==1 && w.ScanoutTeardowns==1 &&
              w.Source[0].ScanoutObject==0 && w.Source[0].PrimaryAddress.QuadPart==0 &&
              w.Source[0].PrimaryNeedsRestore);
        /* A destroy BEFORE the restore invalidates the pending restore instead of leaving the address armed. The
         * plane never received that surface, so nothing is written and no writer is claimed - and for the same
         * reason the record of the surface the plane IS reading must survive this destroy untouched. The start
         * state is therefore a programmed surface A, not a fresh one: with A already gone the assertion that the
         * live record is still A would hold for the wrong reason. */
        {
            BC250_WDDM_OBJECT programmed;
            BOOLEAN owedBefore;
            programmed=game[0];programmed.Serial=0x8013;
            Setup(&d,&w,0);
            request.hAllocation=&programmed;request.PrimaryAddress.QuadPart=0x37000;
            request.Flags.Value=0;request.Flags.FlipImmediate=1;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS && plane_card==0x37000 &&
                  w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial);
            CHECK(WddmOtgBindStoppedChecked(&d,0u,0x250001u,0u,&cbRan)==STATUS_SUCCESS);
            /* A next-VSync flip, so the owed report is part of the case: a destroy is not the D3 flush, and only
             * that flush ends a debt without a report. */
            request.hAllocation=&deferred;request.PrimaryAddress.QuadPart=0x3C000;
            request.Flags.Value=0;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS);
            CHECK(w.Source[0].PendingScanoutObject==(LONGLONG)deferred.Serial);
            CHECK(w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial);
            owedBefore=w.Source[0].DesiredOwed;
            CHECK(owedBefore);
            planeBefore=plane_card;sections=syncs;freed=0;
            CHECK(Destroy(&d,&deferred)==STATUS_SUCCESS);
            CHECK(freed==1 && plane_card==planeBefore && !w.Source[0].WriterActive &&
                  w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial &&
                  w.Source[0].PendingScanoutObject==0 && w.Source[0].PrimaryAddress.QuadPart==0 &&
                  w.Source[0].PrimaryNeedsRestore);
            /* The debt did not vanish with the address: it moved to the owed retirement, which carries the
             * address of the present it belongs to. Leaving it on DesiredOwed would report the zero this branch
             * just wrote into PrimaryAddress, which is a vsync naming no surface. */
            CHECK(!w.Source[0].DesiredOwed && w.Source[0].RetireOwed &&
                  w.Source[0].RetireAddress.QuadPart==0x3C000);
            /* The route returns with no address to restore, so the OTG runs again on the surface the plane never
             * stopped naming. That surface must still be found when it is freed. */
            CHECK(WddmOtgSetRunningChecked(&d,0u,TRUE,&cbRan)==STATUS_SUCCESS && cbRan);
            CHECK(plane_card==planeBefore && Bc250OtgIsRunning(&d.Otg[0]) &&
                  w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial);
            freed=0;
            CHECK(Destroy(&d,&programmed)==STATUS_SUCCESS);
            CHECK(freed==1 && plane_card==(LONGLONG)BRIDGE_CARD && w.Source[0].ScanoutObject==0);
        }

        /* A writer's End is the fourth way the plane gets programmed, and it programs PrimaryAddress: after a
         * deferred flip that address is the pending record's. The route can be started while the writer still
         * holds the source, which skips the restore, so the End is what puts that surface on the plane. */
        {
            BC250_WDDM_OBJECT programmed;
            ULONG endGeneration=0;
            programmed=game[0];programmed.Serial=0x8016;
            Setup(&d,&w,0);
            request.hAllocation=&programmed;request.PrimaryAddress.QuadPart=0x3E000;
            request.Flags.Value=0;request.Flags.FlipImmediate=1;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS &&
                  w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial);
            CHECK(WddmOtgBindStoppedChecked(&d,0u,0x250001u,0u,&cbRan)==STATUS_SUCCESS);
            request.hAllocation=&deferred;request.PrimaryAddress.QuadPart=0x3F000;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS &&
                  w.Source[0].PendingScanoutObject==(LONGLONG)deferred.Serial &&
                  w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial);
            CHECK(Begin(&d,&endGeneration));
            CHECK(WddmOtgSetRunningChecked(&d,0u,TRUE,&cbRan)==STATUS_SUCCESS);
            CHECK(End(&d,endGeneration,FALSE)==STATUS_SUCCESS);
            /* The plane has the deferred surface now, so the record of it has to be the plane's own. */
            CHECK(plane_card==0x3F000 && w.Source[0].ScanoutObject==(LONGLONG)deferred.Serial &&
                  w.Source[0].PendingScanoutObject==0);
            freed=0;
            CHECK(Destroy(&d,&deferred)==STATUS_SUCCESS);
            CHECK(freed==1 && plane_card==(LONGLONG)BRIDGE_CARD);
        }

        /* The same End with a write sequence that ran and then failed. The plane can have the deferred surface, so
         * the record names it, and the fault keeps its storage: a destroy must not free it as never received. */
        {
            BC250_WDDM_OBJECT programmed;
            ULONG endGeneration=0;
            programmed=game[0];programmed.Serial=0x8019;
            Setup(&d,&w,0);
            request.hAllocation=&programmed;request.PrimaryAddress.QuadPart=0x45000;
            request.Flags.Value=0;request.Flags.FlipImmediate=1;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS);
            CHECK(WddmOtgBindStoppedChecked(&d,0u,0x250001u,0u,&cbRan)==STATUS_SUCCESS);
            request.hAllocation=&deferred;request.PrimaryAddress.QuadPart=0x46000;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS &&
                  w.Source[0].PendingScanoutObject==(LONGLONG)deferred.Serial);
            CHECK(Begin(&d,&endGeneration));
            CHECK(WddmOtgSetRunningChecked(&d,0u,TRUE,&cbRan)==STATUS_SUCCESS);
            hardware_result=STATUS_UNSUCCESSFUL;hardware_wrote=1;
            CHECK(!NT_SUCCESS(End(&d,endGeneration,FALSE)));
            hardware_result=STATUS_SUCCESS;hardware_wrote=0;
            CHECK(w.Faulting!=0 && w.Source[0].ScanoutObject==(LONGLONG)deferred.Serial &&
                  w.Source[0].PendingScanoutObject==0);
            freed=0;
            CHECK(!NT_SUCCESS(Destroy(&d,&deferred)) && freed==0);
        }

        /* A restore whose write sequence ran and then failed leaves the plane with that surface: a failing status
         * is not proof that nothing was written. The record follows the plane, not the status. */
        {
            BC250_WDDM_OBJECT programmed;
            programmed=game[0];programmed.Serial=0x8017;
            Setup(&d,&w,0);
            request.hAllocation=&programmed;request.PrimaryAddress.QuadPart=0x40000;
            request.Flags.Value=0;request.Flags.FlipImmediate=1;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS);
            CHECK(WddmOtgBindStoppedChecked(&d,0u,0x250001u,0u,&cbRan)==STATUS_SUCCESS);
            request.hAllocation=&deferred;request.PrimaryAddress.QuadPart=0x41000;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS &&
                  w.Source[0].PendingScanoutObject==(LONGLONG)deferred.Serial);
            hardware_result=STATUS_UNSUCCESSFUL;hardware_wrote=1;
            CHECK(!NT_SUCCESS(WddmOtgSetRunningChecked(&d,0u,TRUE,&cbRan)));
            hardware_result=STATUS_SUCCESS;hardware_wrote=0;
            CHECK(w.Source[0].ScanoutObject==(LONGLONG)deferred.Serial &&
                  w.Source[0].PendingScanoutObject==0);
        }

        /* A repeat without an allocation on a stopped route names the primary that is published at its address: the
         * one the plane reads, or the one that waits for the restore. Neither record may change. A new address
         * without an allocation names no primary, and its repeat must not borrow the record of the plane. */
        {
            BC250_WDDM_OBJECT programmed;
            programmed=game[0];programmed.Serial=0x8018;
            Setup(&d,&w,0);
            request.hAllocation=&programmed;request.PrimaryAddress.QuadPart=0x42000;
            request.Flags.Value=0;request.Flags.FlipImmediate=1;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS);
            CHECK(WddmOtgBindStoppedChecked(&d,0u,0x250001u,0u,&cbRan)==STATUS_SUCCESS);
            request.hAllocation=NULL;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial &&
                  w.Source[0].PendingScanoutObject==(LONGLONG)programmed.Serial);
            request.hAllocation=&deferred;request.PrimaryAddress.QuadPart=0x43000;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS);
            request.hAllocation=NULL;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial &&
                  w.Source[0].PendingScanoutObject==(LONGLONG)deferred.Serial);
            request.PrimaryAddress.QuadPart=0x44000;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].PendingScanoutObject==0);
            CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].PendingScanoutObject==0 &&
                  w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial);
        }

        /* The same surface in both records: a repeat on a stopped route names the primary that the plane still has.
         * A destroy ends both, so the restore must not program the freed address when the route returns. */
        {
            BC250_WDDM_OBJECT programmed;
            programmed=game[0];programmed.Serial=0x801A;
            Setup(&d,&w,0);
            request.hAllocation=&programmed;request.PrimaryAddress.QuadPart=0x47000;
            request.Flags.Value=0;request.Flags.FlipImmediate=1;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS);
            CHECK(WddmOtgBindStoppedChecked(&d,0u,0x250001u,0u,&cbRan)==STATUS_SUCCESS);
            CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial &&
                  w.Source[0].PendingScanoutObject==(LONGLONG)programmed.Serial);
            freed=0;
            CHECK(Destroy(&d,&programmed)==STATUS_SUCCESS && freed==1);
            CHECK(w.Source[0].ScanoutObject==0 && w.Source[0].PendingScanoutObject==0 &&
                  w.Source[0].PrimaryAddress.QuadPart==0 && w.Source[0].PrimaryNeedsRestore);
            hwBefore=hardware;
            CHECK(WddmOtgSetRunningChecked(&d,0u,TRUE,&cbRan)==STATUS_SUCCESS && hardware==hwBefore);
        }

        /* A programmed next-VSync flip is owed when its route stops. The destroy of its surface keeps the report: the
         * debt goes to RetireOwed with the address, and the route epoch that the stopped report needs stays. */
        {
            BC250_WDDM_OBJECT programmed;
            LONG reported;
            programmed=game[0];programmed.Serial=0x801B;
            Setup(&d,&w,0);
            request.hAllocation=&programmed;request.PrimaryAddress.QuadPart=0x48000;
            request.Flags.Value=0;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.Source[0].DesiredOwed);
            CHECK(WddmOtgSetRunningChecked(&d,0u,FALSE,&cbRan)==STATUS_SUCCESS);
            CHECK(w.Source[0].StoppedRouteEpoch!=0u && w.Source[0].PendingScanoutObject==0);
            freed=0;
            CHECK(Destroy(&d,&programmed)==STATUS_SUCCESS && freed==1);
            CHECK(!w.Source[0].DesiredOwed && w.Source[0].RetireOwed &&
                  w.Source[0].RetireAddress.QuadPart==0x48000 && w.Source[0].StoppedRouteEpoch!=0u &&
                  w.Source[0].PrimaryAddress.QuadPart==0 && w.Source[0].ScanoutObject==0);
            reported=w.OwedReported;
            Vblank(&d);
            CHECK(!w.Source[0].RetireOwed && w.OwedReported==reported+1 && w.Source[0].StoppedRouteEpoch==0u);
        }

        /* A detach takes the whole route away, so the pending restore of that source is dead with it. A record
         * left behind would make the next destroy of that serial take the branch above and wipe the live record,
         * and a later restore would install the stale serial over the surface it just programmed. */
        {
            BC250_WDDM_OBJECT programmed;
            BOOLEAN ran=FALSE;
            ULONG retiredMask=0;
            programmed=game[0];programmed.Serial=0x8014;
            Setup(&d,&w,0);
            request.hAllocation=&programmed;request.PrimaryAddress.QuadPart=0x3A000;
            request.Flags.Value=0;request.Flags.FlipImmediate=1;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS);
            CHECK(WddmOtgBindStoppedChecked(&d,0u,0x250001u,0u,&cbRan)==STATUS_SUCCESS);
            request.hAllocation=&deferred;request.PrimaryAddress.QuadPart=0x3D000;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS &&
                  w.Source[0].PendingScanoutObject==(LONGLONG)deferred.Serial);
            CHECK(WddmDetachOtgMaskChecked(&d,1ul,&ran,&retiredMask)==STATUS_SUCCESS && ran);
            CHECK(w.Source[0].PendingScanoutObject==0 && w.Source[0].PendingScanoutAddress==0 &&
                  w.Source[0].PrimaryAddress.QuadPart==0 && w.Source[0].ScanoutObject==0);
        }

        /* A restore promotes only the record it was taken for. The invariant above forbids every path that would
         * leave a record armed for another address, so the stale pair is injected here: without the address check
         * the promotion would name a surface the plane never received and hide the one it has. */
        {
            BC250_WDDM_OBJECT programmed;
            programmed=game[0];programmed.Serial=0x8015;
            Setup(&d,&w,0);
            request.hAllocation=&programmed;request.PrimaryAddress.QuadPart=0x3B000;
            request.Flags.Value=0;request.Flags.FlipImmediate=1;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS &&
                  w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial);
            CHECK(WddmOtgBindStoppedChecked(&d,0u,0x250001u,0u,&cbRan)==STATUS_SUCCESS);
            w.Source[0].PendingScanoutObject=(LONGLONG)0x9911u;
            w.Source[0].PendingScanoutAddress=0xDEAD000ull;
            w.Source[0].PrimaryNeedsRestore=TRUE;
            CHECK(WddmOtgSetRunningChecked(&d,0u,TRUE,&cbRan)==STATUS_SUCCESS && cbRan);
            CHECK(plane_card==0x3B000 && w.Source[0].ScanoutObject==(LONGLONG)programmed.Serial &&
                  w.Source[0].PendingScanoutObject==0 && w.Source[0].PendingScanoutAddress==0);
        }

        /* The surface the plane is really reading keeps its record for as long as the route stays stopped, which
         * is as long as the monitor is away. A destroy of it is found, and because no route runs the record is
         * taken without a writer: a stopped OTG never latches the bridge write, so waiting for that latch would
         * end in a bridge timeout instead of a free. The newer flip still waits, so its address stays armed. */
        {
            BC250_WDDM_OBJECT reading;
            reading=game[0];reading.Serial=0x8012;
            Setup(&d,&w,0);
            /* The model answers like the hardware here: a retire that waits for the latch of a stopped OTG never
             * comes back, so a destroy that goes to the writer faults instead of freeing. */
            bridge_needs_latch=TRUE;
            request.hAllocation=&reading;request.PrimaryAddress.QuadPart=0x38000;
            request.Flags.Value=0;request.Flags.FlipImmediate=1;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS && plane_card==0x38000 &&
                  w.Source[0].ScanoutObject==(LONGLONG)reading.Serial);
            CHECK(WddmOtgBindStoppedChecked(&d,0u,0x250001u,0u,&cbRan)==STATUS_SUCCESS);
            CHECK(!Bc250OtgIsRunning(&d.Otg[0]));
            request.hAllocation=&deferred;request.PrimaryAddress.QuadPart=0x39000;
            CHECK(Flip(&d,&request)==STATUS_SUCCESS &&
                  w.Source[0].ScanoutObject==(LONGLONG)reading.Serial &&
                  w.Source[0].PendingScanoutObject==(LONGLONG)deferred.Serial);
            planeBefore=plane_card;sections=syncs;freed=0;
            CHECK(Destroy(&d,&reading)==STATUS_SUCCESS);
            CHECK(freed==1 && plane_card==planeBefore && !w.Source[0].WriterActive &&
                  w.Source[0].ScanoutObject==0 &&
                  w.Source[0].PendingScanoutObject==(LONGLONG)deferred.Serial &&
                  w.Source[0].PrimaryAddress.QuadPart==0x39000);
            /* And the restore still programs the newer surface when the route returns. The latch rule goes off
             * for it: the resume of a plane that still holds an application surface runs its own bridge write
             * into the same wall, which is the wider case of this question and not what this block decides. */
            bridge_needs_latch=FALSE;
            CHECK(WddmOtgSetRunningChecked(&d,0u,TRUE,&cbRan)==STATUS_SUCCESS && cbRan);
            CHECK(plane_card==0x39000 && w.Source[0].ScanoutObject==(LONGLONG)deferred.Serial);
        }
    }
}
/* R2 regressions: the callback's failure did not run its routine. A failed acquisition must not run that routine
 * directly, publish an End, restore a surface, or free the allocation that still owns the active scan-out. Every
 * hardware stub keeps its L assertion enabled. The named-routine refusal targets a later stage without relying on
 * how many safe sections Begin uses. */
static BC250_WDDM_OBJECT *retire_allocation;
static void DuringBridgeRetirement(BC250_DEVICE *d)
{
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    unsigned immediate;
    CHECK(d->Wddm->Source[0].WriterActive && !d->Wddm->Source[0].WriterReady && (d->Wddm->Source[0].PrimarySequence&1));
    CHECK(displayed==0x62000 && freed==0);
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.PrimaryAddress.QuadPart=0x63000;
    for(immediate=0;immediate<2;immediate++) {
        request.Flags.FlipImmediate=immediate;
        CHECK(Flip(d,&request)==STATUS_DEVICE_BUSY);
        CHECK(d->Wddm->Source[0].PrimaryAddress.QuadPart==0x62000 && displayed==0x62000);
    }
    CHECK(Destroy(d,retire_allocation)==STATUS_DEVICE_BUSY);
    CHECK(freed==0 && d->Wddm->Source[0].ScanoutObject==(LONGLONG)retire_allocation->Serial && !d->Wddm->Faulting);
}

static void WriterRetirement(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    BC250_WDDM_OBJECT game={0};
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    ULONG generation,kind;
    game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0xB001;game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;
    game.ScanoutWidth=1366;game.ScanoutHeight=768;game.ScanoutPitch=5632;game.UmdBytes=5632ull*768;
    game.ScanoutFormat=D3DDDIFMT_A8B8G8R8;
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.PrimaryAddress.QuadPart=0x62000;request.hAllocation=&game;
    for(kind=BC250_WRITER_MODESET_COMMIT;kind<BC250_WRITER_KINDS;kind++) {
        Setup(&d,&w,level);begin_kind=kind;
        CHECK(Flip(&d,&request)==STATUS_SUCCESS);displayed=0x62000;
        retire_allocation=&game;retire_hook=DuringBridgeRetirement;
        CHECK(Begin(&d,&generation) && !retire_hook && bridge_retires==1 && w.Source[0].WriterReady);
        CHECK(w.WriterBusyByKind[kind]==2 && w.WriterBridgePrograms==1 && w.WriterBridgeRetired==1);
        CHECK(w.WriterBridgeFailures==0 && freed==0 && displayed==(LONGLONG)BRIDGE_CARD);
        CHECK(Destroy(&d,&game)==STATUS_SUCCESS && freed==1);
        CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS && !w.Source[0].WriterReady && !w.Source[0].WriterActive);
    }
    Setup(&d,&w,level);CHECK(Flip(&d,&request)==STATUS_SUCCESS);displayed=0x62000;
    bridge_retire_result=STATUS_IO_TIMEOUT;
    CHECK(!Begin(&d,&generation));
    CHECK(w.Source[0].WriterActive && !w.Source[0].WriterReady && (w.Source[0].PrimarySequence&1) && freed==0);
    CHECK(w.Faulting && w.FaultCode==BC250_FLIP_FAULT_BRIDGE && w.WriterBridgeFailures==1);
    CHECK(Destroy(&d,&game)==STATUS_DEVICE_BUSY && freed==0);

    Setup(&d,&w,level);CHECK(Flip(&d,&request)==STATUS_SUCCESS);displayed=0x62000;
    sync_refuse_routine=WddmWriterRetiredLocked;
    CHECK(!Begin(&d,&generation) && bridge_retires==1 && w.WriterRecovery && !w.Source[0].WriterReady);
    CHECK(Destroy(&d,&game)==STATUS_DEVICE_BUSY && freed==0);
    FaultDpc(&d);CHECK(w.Faulting && w.FaultCode==BC250_FLIP_FAULT_SECTION);

    Setup(&d,&w,level);CHECK(Flip(&d,&request)==STATUS_SUCCESS);displayed=0x62000;
    bridge_retire_result=STATUS_IO_TIMEOUT;
    CHECK(!NT_SUCCESS(Destroy(&d,&game)) && freed==0 && bridge_retires==1 && w.Faulting);
}

/* Start with the opposite answer. A refusal must set the output for this call. */
static void WriterPictureRefusals(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    BC250_WRITER_CLAIM claim;
    BOOLEAN untouched;
    const ULONG kind=BC250_WRITER_LINK_DISABLE;

    Setup(&d,&w,0);bridge_result=STATUS_ACCESS_DENIED;untouched=FALSE;
    CHECK(!WddmPrimaryExclusiveBeginClaim(&d,BC250_SCANOUT_SOURCE_UNBOUND,kind,&claim,&untouched));
    CHECK(untouched && w.WriterRefusedSite==BC250_WRITER_REFUSED_BRIDGE && !w.Faulting);

    Setup(&d,&w,0);bridge_result=STATUS_IO_TIMEOUT;bridge_wrote=TRUE;untouched=TRUE;
    CHECK(!WddmPrimaryExclusiveBeginClaim(&d,BC250_SCANOUT_SOURCE_UNBOUND,kind,&claim,&untouched));
    CHECK(!untouched && w.WriterRefusedSite==BC250_WRITER_REFUSED_FAULTING && w.WriterBridgePrograms==1);

    Setup(&d,&w,0);sync_refusals=1;untouched=TRUE;
    CHECK(!WddmPrimaryExclusiveBeginClaim(&d,BC250_SCANOUT_SOURCE_UNBOUND,kind,&claim,&untouched));
    CHECK(!untouched && w.WriterRefusedSite==BC250_WRITER_REFUSED_SECTION && !w.WriterRecovery);

    Setup(&d,&w,0);sync_refuse_routine=WddmWriterRetiredLocked;untouched=TRUE;
    CHECK(!WddmPrimaryExclusiveBeginClaim(&d,BC250_SCANOUT_SOURCE_UNBOUND,kind,&claim,&untouched));
    CHECK(!untouched && w.WriterRefusedSite==BC250_WRITER_REFUSED_SECTION && w.WriterRecovery);

    Setup(&d,&w,0);bridge_retire_result=STATUS_IO_TIMEOUT;untouched=TRUE;
    CHECK(!WddmPrimaryExclusiveBeginClaim(&d,BC250_SCANOUT_SOURCE_UNBOUND,kind,&claim,&untouched));
    CHECK(!untouched && w.WriterRefusedSite==BC250_WRITER_REFUSED_RETIRE && w.Faulting);

    Setup(&d,&w,0);w.Faulting=1;untouched=TRUE;
    CHECK(!WddmPrimaryExclusiveBeginClaim(&d,BC250_SCANOUT_SOURCE_UNBOUND,kind,&claim,&untouched));
    CHECK(!untouched && w.WriterRefusedSite==BC250_WRITER_REFUSED_FAULTING && !bridge_writes);
    CHECK(w.WriterRefusedStatus==STATUS_DEVICE_HARDWARE_ERROR);

    Setup(&d,&w,0);w.Source[0].PrimarySequence=5;w.Source[0].WriterActive=TRUE;untouched=FALSE;
    CHECK(!WddmPrimaryExclusiveBeginClaim(&d,BC250_SCANOUT_SOURCE_UNBOUND,kind,&claim,&untouched));
    CHECK(untouched && w.WriterRefusedSite==BC250_WRITER_REFUSED_RETRY && !bridge_writes);

    Setup(&d,&w,0);irq=TEST_DIRQL;untouched=FALSE;
    CHECK(!WddmPrimaryExclusiveBeginClaim(&d,BC250_SCANOUT_SOURCE_UNBOUND,kind,&claim,&untouched));
    CHECK(untouched && w.WriterRefusedSite==BC250_WRITER_REFUSED_IRQL && !syncs);
    irq=0;
}

static void WriterSynchronizationRefusals(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    BC250_WDDM_OBJECT game={0};
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    ULONG generation;
    unsigned before;

    Setup(&d,&w,0);
    sync_refusals=1;
    CHECK(!Begin(&d,&generation));
    CHECK(w.WriterSyncFailed==1 && !w.Source[0].WriterActive && w.Source[0].PrimarySequence==0);
    CHECK(hardware==0 && fault_blanks==0 && w.Source[0].PrimaryAddress.QuadPart==0x1000);
    CHECK(!w.WriterRecovery && !w.Faulting && dpcs==0);
    FaultDpc(&d);
    CHECK(!w.Faulting && faults_notified==0 && fault_blanks==0);
    CHECK(Begin(&d,&generation) && w.Source[0].WriterReady);

    Setup(&d,&w,0);
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.PrimaryAddress.QuadPart=0x60000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);CHECK(Begin(&d,&generation));
    before=hardware;sync_refusals=1;
    CHECK(!NT_SUCCESS(Resume(&d)));
    CHECK(w.Source[0].WriterActive && !w.Source[0].WriterResumed && (w.Source[0].PrimarySequence&1) && !w.Source[0].WriterDeposit && w.Source[0].DesiredOwed);
    CHECK(w.WriterSyncFailed==1 && hardware==before && w.Source[0].PrimaryAddress.QuadPart==0x60000);

    Setup(&d,&w,0);
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);CHECK(Begin(&d,&generation));
    before=hardware;sync_refusals=1;
    CHECK(!NT_SUCCESS(End(&d,generation,FALSE)));
    CHECK(w.WriterSyncFailed==1 && hardware==before && w.EndPrograms==0);
    CHECK(w.Source[0].WriterActive && (w.Source[0].PrimarySequence&1) && !w.Source[0].WriterDeposit && w.Source[0].DesiredOwed);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0x60000);

    game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0xA001;game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;
    game.ScanoutWidth=1366;game.ScanoutHeight=768;game.ScanoutPitch=5632;game.UmdBytes=5632ull*768;
    game.ScanoutFormat=D3DDDIFMT_A8B8G8R8;
    Setup(&d,&w,0);
    request.hAllocation=&game;request.PrimaryAddress.QuadPart=0x61000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    displayed=0x61000;Vblank(&d);
    before=hardware;sync_refusals=1;
    CHECK(!NT_SUCCESS(Destroy(&d,&game)));
    CHECK(freed==0 && hardware==before && w.Source[0].ScanoutObject==(LONGLONG)game.Serial);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0x61000 && !w.Source[0].WriterActive && !(w.Source[0].PrimarySequence&1));

    Setup(&d,&w,0);
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    displayed=0x61000;Vblank(&d);
    sync_refuse_routine=WddmDestroyTakeLocked;
    CHECK(!NT_SUCCESS(Destroy(&d,&game)));
    CHECK(sync_refuse_routine==NULL && freed==0);
    CHECK(w.Source[0].ScanoutObject==(LONGLONG)game.Serial && w.Source[0].PrimaryAddress.QuadPart==0x61000);

    /* The first member does not need retirement. A later failure must keep the complete list retryable, with no
     * journal or free of the earlier member and no partial resource destruction. */
    {
        BC250_WDDM_OBJECT unrelated={0},resource={0};
        unrelated.Magic=BC250_WDDM_MAGIC_ALLOCATION;resource.Magic=BC250_WDDM_MAGIC_RESOURCE;
        HANDLE list[2]={&unrelated,&game};
        DXGKARG_DESTROYALLOCATION destroy={0};
        Setup(&d,&w,0);CHECK(Flip(&d,&request)==STATUS_SUCCESS);
        unrelated.Serial=0xA002;destroy.NumAllocations=2;destroy.pAllocationList=list;
        destroy.Flags.DestroyResource=1;destroy.hResource=&resource;sync_refusals=1;
        CHECK(!NT_SUCCESS(Bc250WddmDestroyAllocation(&d,&destroy)));
        CHECK(freed==0 && journaled==0 && w.Source[0].ScanoutObject==(LONGLONG)game.Serial);
    }

    /* Destroy's initial Take, Begin and second Take fail independently. A failed later Take keeps the bridge
     * active, but still cannot free an object whose protected teardown did not complete. */
    Setup(&d,&w,0);CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    sync_refuse_routine=WddmWriterBeginLocked;
    CHECK(!NT_SUCCESS(Destroy(&d,&game)) && freed==0 && bridge_writes==0 && w.Source[0].ScanoutObject==(LONGLONG)game.Serial);
    Setup(&d,&w,0);CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    sync_refuse_at=syncs+3;
    CHECK(!NT_SUCCESS(Destroy(&d,&game)) && freed==0 && bridge_writes==1);
    CHECK(w.Source[0].WriterActive && (w.Source[0].PrimarySequence&1) && w.Source[0].ScanoutObject==(LONGLONG)game.Serial);
    CHECK(plane_card==(LONGLONG)BRIDGE_CARD && w.WriterRecovery);

    /* The status alone is insufficient when the OS callback reports success without invoking the routine. */
    Setup(&d,&w,0);
    request.hAllocation=NULL;CHECK(Flip(&d,&request)==STATUS_SUCCESS);CHECK(Begin(&d,&generation));
    before=hardware;sync_no_callback=1;
    CHECK(End(&d,generation,FALSE)==STATUS_UNSUCCESSFUL);
    CHECK(w.Source[0].WriterActive && (w.Source[0].PrimarySequence&1) && !w.Source[0].WriterDeposit && w.Source[0].DesiredOwed && hardware==before && w.WriterRecovery);
}

static void WriterRecovery(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    ULONG generation;
    unsigned before;
    Setup(&d,&w,level);
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.PrimaryAddress.QuadPart=0x62000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);CHECK(Begin(&d,&generation));
    before=hardware;sync_refusals=1;
    CHECK(End(&d,generation,FALSE)==STATUS_UNSUCCESSFUL);
    CHECK(w.WriterRecovery && !w.Faulting && w.Source[0].WriterActive && !w.Source[0].WriterDeposit && w.Source[0].DesiredOwed);
    CHECK(hardware==before && fault_blanks==0 && dpcs==1);
    /* A refused recovery section keeps the request pending and still touches no protected state or MMIO. */
    sync_refusals=1;FaultDpc(&d);
    CHECK(w.WriterRecovery && !w.Faulting && hardware==before && fault_blanks==0 && faults_notified==0);
    FaultDpc(&d);
    CHECK(!w.WriterRecovery && w.Faulting && w.FaultCode==BC250_FLIP_FAULT_SECTION);
    CHECK(hardware==before && fault_blanks==1 && w.Source[0].WriterActive && !w.Source[0].WriterDeposit && w.Source[0].DesiredOwed && (w.Source[0].PrimarySequence&1));
    CheckFault(BC250_FLIP_FAULT_SECTION,0);
    FaultDpc(&d);CHECK(faults_notified==1);
    before=hardware;CHECK(End(&d,generation,FALSE)==STATUS_DEVICE_HARDWARE_ERROR);
    CHECK(hardware==before && !w.Source[0].WriterActive && !(w.Source[0].PrimarySequence&1));
    /* The next flip can instead consume the queued request, in either legal DDI entry. It must refuse this flip
     * before any hardware programming or Desired update. */
    Setup(&d,&w,level);CHECK(Begin(&d,&generation));sync_refusals=1;
    CHECK(!NT_SUCCESS(Resume(&d)) && w.WriterRecovery);
    before=hardware;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR);
    CHECK(!w.WriterRecovery && w.Faulting && w.FaultCode==BC250_FLIP_FAULT_SECTION && hardware==before);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0x1000 && !w.Source[0].WriterDeposit);
}

/* The two entries of the flip DDI. Above DISPATCH_LEVEL dxgmms2 holds L: the transaction runs directly, no
 * section, no arm, no log line. At or below it: one section, then the logs and the arm. A section that fails ran
 * nothing: the request fails with the section's status, counted, and nothing is published or armed. */
static void Entries(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    unsigned sections;
    Setup(&d,&w,0);
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.PrimaryAddress.QuadPart=0x40000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && syncs==1 && arms==1 && w.FlipsAboveDispatch==0);
    irq=DISPATCH_LEVEL;request.PrimaryAddress.QuadPart=0x41000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && syncs==2 && arms==2 && w.FlipsAboveDispatch==0);
    irq=TEST_DIRQL;request.PrimaryAddress.QuadPart=0x42000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && syncs==2 && arms==2 && w.FlipsAboveDispatch==1);
    CHECK(plane_card==0x42000 && w.Source[0].PrimaryAddress.QuadPart==0x42000);
    /* The transaction's time inside L is kept on both entries: here at least the two reads around a programming. */
    CHECK(w.FlipLockedMaxUs>=2);
    irq=0;sections=syncs;sync_refusals=1;request.PrimaryAddress.QuadPart=0x43000;
    CHECK(Flip(&d,&request)==STATUS_UNSUCCESSFUL && w.LowSyncFailed==1 && syncs==sections+1);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0x42000 && arms==2 && hardware==3);
    d.Dxgk.DxgkCbSynchronizeExecution=NULL;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_NOT_READY && w.LowSyncFailed==2 && arms==2);
    d.Dxgk.DxgkCbSynchronizeExecution=TestSync;
    request.VidPnSourceId=1;
    CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER && syncs==sections+1);
    request.VidPnSourceId=0;d.Wddm=NULL;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_NOT_READY);
    d.Wddm=&w;
    /* The scan-out lines are logged after the section, never inside it (GuardLog's check). */
    {
        BC250_WDDM_OBJECT game={0};
        unsigned lines=logs;
        game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0x4001;game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;
        game.ScanoutWidth=1366;game.ScanoutHeight=768;game.ScanoutPitch=5632;game.UmdBytes=5632ull*768;
        game.ScanoutFormat=D3DDDIFMT_A8R8G8B8;
        request.hAllocation=&game;request.PrimaryAddress.QuadPart=0x44000;
        CHECK(Flip(&d,&request)==STATUS_SUCCESS && logs==lines+1);
        game.ScanoutFormat=D3DDDIFMT_A16B16G16R16F;game.ScanoutPitch=1366*8;game.UmdBytes=1366ull*8*768;
        CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER && logs==lines+2);
        irq=TEST_DIRQL;
        CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER && logs==lines+2);
        irq=0;
    }
}
/* BD-170 r6: the flip gate closed (EnableVidPnFlip): the transaction publishes only. A next-VSync request is owed to
 * the software timer's report, an immediate one is not, and nothing is read or written. */
static void GateClosed(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    Setup(&d,&w,level);
    d.VidPnFlipEnabled=0;
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.PrimaryAddress.QuadPart=0x50000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==0 && w.Source[0].PrimaryAddress.QuadPart==0x50000 && w.Source[0].DesiredOwed && w.Flips==1 && w.Source[0].PrimarySequence==2);
    request.Flags.FlipImmediate=1;request.PrimaryAddress.QuadPart=0x51000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==0 && observed==0 && hubp_reads==0 && !w.Source[0].DesiredOwed && !w.Faulting && w.Flips==2);
    CHECK(w.FlipEdges[BC250_FLIP_EDGE_PROGRAM]==2 && w.FlipResults[BC250_FLIP_RESULT_SUCCESS]==0);
}
/* IndependentFlipExclusive changes the counter, never a refused request into success. Admission and prewrite
 * refusal keep the old primary and their status; a write without P' faults like any other immediate request.
 * Returning success without retiring the old primary would authorize the OS to release a fetched surface. */
static void Exclusive(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    BC250_WDDM_OBJECT game={0};
    Setup(&d,&w,level);
    game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0x7101;game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;
    game.ScanoutWidth=1366;game.ScanoutHeight=768;game.ScanoutFormat=D3DDDIFMT_A16B16G16R16F;
    game.ScanoutPitch=1366*8;game.UmdBytes=1366ull*8*768;
    w.Source[0].ScanoutObject=0x7100;
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;request.hAllocation=&game;request.PrimaryAddress.QuadPart=0x70000;
    request.Flags.Value=0x82u;
    CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER);
    CHECK(w.ExclusiveRefused==1 && hardware==0 && w.Source[0].PrimaryAddress.QuadPart==0x1000 && w.Source[0].ScanoutObject==0x7100);
    CHECK(w.FlipEdges[BC250_FLIP_EDGE_REFUSED]==1 && !(w.Source[0].PrimarySequence&1));
    request.Flags.Value=0x80u;
    CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER && w.ExclusiveFailed==1);
    request.Flags.Value=0x2u;
    CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER && w.ExclusiveFailed==1 && w.ExclusiveRefused==1);
    /* dcn.c's refusal before its write sequence: the same answers, and the record goes back. */
    request.hAllocation=NULL;hardware_result=STATUS_ACCESS_DENIED;request.Flags.Value=0x82u;
    CHECK(Flip(&d,&request)==STATUS_ACCESS_DENIED);
    CHECK(w.ExclusiveRefused==2 && hardware==1 && w.Source[0].PrimaryAddress.QuadPart==0x1000 && w.Source[0].ScanoutObject==0x7100);
    CHECK(w.FlipResults[BC250_FLIP_RESULT_REFUSED]==1 && observed==0);
    request.Flags.Value=0x80u;
    CHECK(Flip(&d,&request)==STATUS_ACCESS_DENIED && w.ExclusiveFailed==2);
    request.Flags.Value=0x2u;
    CHECK(Flip(&d,&request)==STATUS_ACCESS_DENIED && w.ExclusiveFailed==2 && w.ExclusiveRefused==2);
    hardware_result=STATUS_SUCCESS;
    /* P': success, the flags in the record as they came. */
    request.Flags.Value=0x182u;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && observed_flags==0x182u && w.Source[0].PrimaryAddress.QuadPart==0x70000);
    /* Without P': U, E5. */
    observe_outcome=BC250_DCN_IMMEDIATE_PENDING;request.Flags.Value=0x82u;request.PrimaryAddress.QuadPart=0x71000;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR && w.Faulting && w.FaultCode==BC250_FLIP_FAULT_UNPROVEN);
    CHECK(w.ExclusiveRefused==2);
}
/* BD-170: the VSync switch's history. Every CRTC_VSYNC call of ControlInterrupt is counted on or off and kept with
 * its number, its time and the address owed then (a next-VSync success no report carried); the last
 * BC250_WDDM_VSYNC_CONTROL_EVENTS stay. Other types and a call with no WDDM state record nothing. */
static void VSyncControlHistory(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    unsigned i;
    LONGLONG before;
    Setup(&d,&w,0);
    before=qpc;
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC,TRUE)==STATUS_SUCCESS && arms==1);
    CHECK(w.VSyncControlCalls==1 && w.VSyncControlOn==1 && w.VSyncControlOff==0);
    CHECK(w.VSyncControl[0].Call==1 && w.VSyncControl[0].On && w.VSyncControl[0].Qpc>before && w.VSyncControl[0].Owed==0);
    w.Source[0].DesiredOwed=TRUE;w.Source[0].PrimaryAddress.QuadPart=0x9000;
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC,FALSE)==STATUS_SUCCESS && !w.VSyncEnabled);
    CHECK(w.VSyncControl[1].Call==2 && !w.VSyncControl[1].On && w.VSyncControl[1].Owed==0x9000);
    CHECK(w.VSyncControl[1].Qpc>w.VSyncControl[0].Qpc && arms==1);
    w.Source[0].DesiredOwed=FALSE;
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_DMA_COMPLETED,FALSE)==STATUS_SUCCESS && w.VSyncControlCalls==2);
    CHECK(Bc250WddmControlInterrupt(&d,7,TRUE)==STATUS_NOT_IMPLEMENTED && w.VSyncControlCalls==2 && !w.VSyncEnabled);
    for(i=0;i<20;i++) CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC,(i&1)?TRUE:FALSE)==STATUS_SUCCESS);
    CHECK(w.VSyncControlCalls==22 && w.VSyncControlOn==11 && w.VSyncControlOff==11);
    /* The ring: call n is in slot (n - 1) % 16, so calls 7 to 22 are kept. */
    for(i=0;i<BC250_WDDM_VSYNC_CONTROL_EVENTS;i++){
        const BC250_WDDM_VSYNC_CONTROL *event=&w.VSyncControl[i];
        CHECK((ULONG)(event->Call-1)%BC250_WDDM_VSYNC_CONTROL_EVENTS==i && event->Call>=7 && event->Call<=22);
        CHECK(event->On==((event->Call>2) ? (BOOLEAN)(((event->Call-3)&1)!=0) : (BOOLEAN)(event->Call==1)));
    }
    /* BD-439: ControlInterrupt2 shares the VSync switch and history, handles KEEP_PHASE and NO_PHASE without
     * disarming hardware, validates state enums, and returns STATUS_NOT_IMPLEMENTED for unsupported types. */
    {
        DXGKARG_CONTROLINTERRUPT2 ctrl;
        unsigned before_arms=arms;
        ctrl.InterruptType=DXGK_INTERRUPT_CRTC_VSYNC;ctrl.CrtcVsyncState=DXGK_VSYNC_DISABLE_KEEP_PHASE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && !w.VSyncEnabled && arms==before_arms && w.VSyncControlCalls==23);
        ctrl.CrtcVsyncState=DXGK_VSYNC_ENABLE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && w.VSyncEnabled && arms==before_arms+1 && w.VSyncControlCalls==24);
        ctrl.CrtcVsyncState=DXGK_VSYNC_DISABLE_NO_PHASE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && !w.VSyncEnabled && arms==before_arms+1 && w.VSyncControlCalls==25);
        ctrl.CrtcVsyncState=(DXGK_CRTC_VSYNC_STATE)3;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_INVALID_PARAMETER && !w.VSyncEnabled && w.VSyncControlCalls==25);
        ctrl.InterruptType=DXGK_INTERRUPT_DMA_COMPLETED;ctrl.InterruptState=DXGK_INTERRUPT_DISABLE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && w.VSyncControlCalls==25);
        ctrl.InterruptState=(DXGK_INTERRUPT_STATE)2;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_INVALID_PARAMETER);
        ctrl.InterruptType=7;ctrl.CrtcVsyncState=DXGK_VSYNC_DISABLE_NO_PHASE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_NOT_IMPLEMENTED && w.VSyncControlCalls==25);
    }
    d.Wddm=NULL;
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC,TRUE)==STATUS_SUCCESS && w.VSyncControlCalls==25);
}
/* BD-170: a flip that comes to Present with a DMA buffer is refused with a status of the DDI's own table, counted,
 * and nothing in the buffer is written or skipped over; an MMIO flip (no DMA buffer) and a Blt are not touched. */
static void DmaFlips(void)
{
    BC250_WDDM w={0};
    DXGKARG_PRESENT present={0};
    unsigned char dma[64];
    unsigned i;
    memset(dma,0xA5,sizeof(dma));
    in_lock=0;irq=0;
    present.Flags.Flip=1;
    CHECK(WddmPresentDmaFlip(&w,&present)==STATUS_SUCCESS && w.DmaFlipsRefused==0);
    present.Flags.Value=0;present.Flags.Blt=1;present.pDmaBuffer=dma;present.DmaSize=sizeof(dma);
    CHECK(WddmPresentDmaFlip(&w,&present)==STATUS_SUCCESS && w.DmaFlipsRefused==0);
    present.Flags.Value=0;present.Flags.Flip=1;present.Flags.FlipWithNoWait=1;
    CHECK(present.Flags.Value==0x0000000Cu);
    CHECK(WddmPresentDmaFlip(&w,&present)==STATUS_ILLEGAL_INSTRUCTION);
    CHECK(w.DmaFlipsRefused==1 && present.pDmaBuffer==dma && present.DmaSize==sizeof(dma));
    for(i=0;i<sizeof(dma);i++) CHECK(dma[i]==0xA5);
    CHECK(WddmPresentDmaFlip(NULL,&present)==STATUS_ILLEGAL_INSTRUCTION && w.DmaFlipsRefused==1);
}
/* BD-170: the summary prints a record only as a whole copy under its sequence lock: an empty slot is skipped, a
 * stable one copied once, one that changed during a copy copied again, and one that stays odd or keeps changing
 * for three tries is reported unavailable, with nothing of it kept. */
static void RecordCopies(void)
{
    BC250_DEVICE d;
    BC250_DCN_IMMEDIATE_RECORD copy;
    BC250_DCN_IMMEDIATE_RECORD *slot=&d.DcnImmediateRecords[3];
    memset(&d,0,sizeof(d));in_lock=0;irq=0;
    record_copies=stalls1=writer_copies=0;writer_step=0;
    CHECK(WddmImmediateRecordCopy(&d,3,&copy)==0 && record_copies==0);
    slot->Version=2;slot->Sequence=4;slot->CardAddress=0xA000;slot->Outcome=1;slot->EndUs=7;
    CHECK(WddmImmediateRecordCopy(&d,3,&copy)==1 && record_copies==1 && stalls1==0);
    CHECK(copy.Version==2 && copy.Sequence==4 && copy.CardAddress==0xA000 && copy.Outcome==1 && copy.EndUs==7);
    /* The slot index wraps like the ring. */
    CHECK(WddmImmediateRecordCopy(&d,3+BC250_DCN_IMMEDIATE_RECORDS,&copy)==1 && copy.Sequence==4);
    /* A writer finished another record into the slot during the first copy: the second copy is the new one. */
    record_copies=0;writer_copies=1;writer_step=2;
    CHECK(WddmImmediateRecordCopy(&d,3,&copy)==1 && record_copies==2 && stalls1==1);
    CHECK(copy.Version==4 && copy.Sequence==12);
    /* A writer in the slot for every try (odd Version): no copy at all, unavailable. */
    record_copies=stalls1=0;slot->Version=5;
    CHECK(WddmImmediateRecordCopy(&d,3,&copy)==2 && record_copies==0 && stalls1==BC250_DCN_IMMEDIATE_READS-1);
    CHECK(copy.Version==0 && copy.Sequence==0 && copy.CardAddress==0);
    /* Changed during every copy: unavailable after three, nothing of them kept. */
    record_copies=stalls1=0;slot->Version=6;writer_copies=BC250_DCN_IMMEDIATE_READS;writer_step=2;
    CHECK(WddmImmediateRecordCopy(&d,3,&copy)==2 && record_copies==BC250_DCN_IMMEDIATE_READS);
    CHECK(copy.Version==0 && copy.Sequence==0 && copy.CardAddress==0);
    writer_copies=0;
}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
/* BD-170 r6, the lab flavour's witnesses: each immediate request that edge E programs is armed before its programming,
 * decided by the shipping reader, and only then read for E and R. The answer is the shipping decision's whatever the
 * witnesses show; disagreements are counted per kind and the first sixteen kept, the rest counted as lost. */
static void Witnesses(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    BC250_WDDM_WITNESS_COPY copy;
    unsigned k,sections;
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    /* Agreement: P', the event and EARLIEST_INUSE in both orders. Nothing kept but the last record. */
    Setup(&d,&w,level);
    request.Flags.Value=0;request.Flags.FlipImmediate=1;request.PrimaryAddress.QuadPart=0x40000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && witness_arms==1 && witness_reads==1 && hardware==1);
    CHECK(w.WitnessRequests==1 && w.WitnessKept==0 && w.WitnessLost==0 && w.WitnessReadFailed==0 && w.WitnessStale==0);
    CHECK(w.WitnessQe==0 && w.WitnessQr==0 && w.WitnessEr==0 && w.WitnessOrder==0);
    CHECK(w.WitnessLast.Request==1 && w.WitnessLast.Q && w.WitnessLast.Fresh && w.WitnessLast.E);
    CHECK(w.WitnessLast.R1 && w.WitnessLast.R2 && w.WitnessLast.Result==BC250_FLIP_RESULT_SUCCESS);
    CHECK(w.WitnessLast.Outcome==BC250_DCN_IMMEDIATE_DONE && w.WitnessLast.Card==0x40000);
    CHECK(w.WitnessLast.Physical==PHYS(0x40000) && w.WitnessLast.Generation==1 && w.WitnessLast.Flags==request.Flags.Value);
    CHECK(w.WitnessLast.PendingBefore==0 && w.WitnessLast.PendingAfter==0);
    /* A next-VSync request is neither armed nor read. */
    request.Flags.Value=0;request.PrimaryAddress.QuadPart=0x41000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && witness_arms==1 && witness_reads==1 && hardware==2);
    /* P' held but the event did not come and EARLIEST_INUSE still names the old surface: the answer stays success (the
     * witnesses never change it); Q against E and Q against R are counted and the request kept whole. */
    Setup(&d,&w,level);
    witness_event=0;witness_r1=witness_r2=0;
    request.Flags.Value=0;request.Flags.FlipImmediate=1;request.PrimaryAddress.QuadPart=0x42000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && !w.Faulting);
    CHECK(w.WitnessQe==1 && w.WitnessQr==1 && w.WitnessEr==0 && w.WitnessOrder==0 && w.WitnessKept==1);
    CHECK(w.WitnessRecords[0].Request==1 && w.WitnessRecords[0].Q && !w.WitnessRecords[0].E);
    CHECK(w.WitnessRecords[0].Earliest1==PHYS(0x1000) && w.WitnessRecords[0].Low1==(ULONG)(PHYS(0x1000)&0xFFFFFFFFull));
    CHECK(w.WitnessRecords[0].High1==(ULONG)(PHYS(0x1000)>>32) && w.WitnessRecords[0].InterruptBefore==0x101);
    /* U (P' did not hold): the shipping answer is E5 as before, and the witnesses still read after it. */
    Setup(&d,&w,level);
    observe_outcome=BC250_DCN_IMMEDIATE_PENDING;witness_event=0;witness_r1=witness_r2=0;
    request.PrimaryAddress.QuadPart=0x43000;
    CHECK(Flip(&d,&request)==STATUS_DEVICE_HARDWARE_ERROR && w.Faulting && witness_reads==1);
    CHECK(w.WitnessLast.Result==BC250_FLIP_RESULT_UNPROVEN && !w.WitnessLast.Q && w.WitnessKept==0);
    /* The clear failed: E is not this flip's and is not compared; counted as stale and kept. EARLIEST_INUSE in one
     * order only: an order disagreement. A failed read: counted and kept. */
    Setup(&d,&w,level);
    witness_fresh=0;witness_event=0;
    request.PrimaryAddress.QuadPart=0x44000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(w.WitnessStale==1 && w.WitnessQe==0 && w.WitnessEr==0 && w.WitnessQr==0 && w.WitnessKept==1);
    witness_fresh=1;witness_event=1;witness_r2=0;
    request.PrimaryAddress.QuadPart=0x45000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.WitnessOrder==1 && w.WitnessKept==2);
    witness_r2=1;witness_status=STATUS_IO_TIMEOUT;
    request.PrimaryAddress.QuadPart=0x46000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && w.WitnessReadFailed==1 && w.WitnessKept==3);
    CHECK(w.WitnessRecords[2].ReadStatus==STATUS_IO_TIMEOUT && w.WitnessLast.Request==3);
    /* The bound: sixteen records kept, the rest counted as lost. */
    witness_status=STATUS_SUCCESS;witness_event=0;
    for(k=0;k<14;k++){request.PrimaryAddress.QuadPart=0x47000+0x1000*k;CHECK(Flip(&d,&request)==STATUS_SUCCESS);}
    CHECK(w.WitnessKept==16 && w.WitnessLost==1 && w.WitnessRequests==17);
    /* The summary's copy: one section with everything; with the section refused, nothing. */
    {const int lv=irq;irq=0;sections=syncs;
     CHECK(WddmWitnessCopy(&d,&w,&copy) && syncs==sections+1 && copy.Kept==16 && copy.Lost==1 && copy.Qe==14);
     CHECK(copy.Records[15].Request==16 && copy.Last.Request==17);
     sync_refusals=1;CHECK(!WddmWitnessCopy(&d,&w,&copy) && copy.Requests==0);irq=lv;}
    /* A prior flip pending at either side of the arm excludes Q/E correlation, while retaining the raw controls. */
    for(k=0;k<2;k++){
        Setup(&d,&w,level);witness_event=0;
        witness_pending_before=k?0:0x10;witness_pending_after=k?0x10:0;
        request.Flags.Value=0;request.Flags.FlipImmediate=1;request.PrimaryAddress.QuadPart=0x60000;
        CHECK(Flip(&d,&request)==STATUS_SUCCESS && !w.Faulting);
        CHECK(w.WitnessStale==1 && w.WitnessQe==0 && w.WitnessEr==0 && w.WitnessKept==1);
        CHECK(!w.WitnessLast.Fresh && w.WitnessLast.PendingBefore==witness_pending_before);
        CHECK(w.WitnessLast.PendingAfter==witness_pending_after);
    }
}
#endif
/* BD-223: plane 0 of the multiplane-overlay flip DDI, smaller than the source mode (a 1366x704 game chain on the
 * 1366x768 mode), through the same entry and transaction as SetVidPnSourceAddress. The surface checks use the
 * shape's size, a shape is part of what the plane shows, a NULL allocation keeps the shape, a full-size flip ends it,
 * and a shape is refused with no allocation or with the flip gate closed. */
static NTSTATUS ShapedFlip(BC250_DEVICE *d,const DXGKARG_SETVIDPNSOURCEADDRESS *request,const BC250_SCALER_PLAN *shape)
{
    NTSTATUS status;
    if(irq<=DISPATCH_LEVEL) return WddmFlipEntry(d,request,shape,FALSE,0);
    CHECK(!in_lock);
    in_lock=1;status=WddmFlipEntry(d,request,shape,FALSE,0);in_lock=0;
    return status;
}
static NTSTATUS ReportedFlip(BC250_DEVICE *d,const DXGKARG_SETVIDPNSOURCEADDRESS *request,const BC250_SCALER_PLAN *shape,
                             BOOLEAN *immediate)
{
    NTSTATUS status;
    if(irq<=DISPATCH_LEVEL) return WddmFlipEntryEx(d,request,shape,TRUE,1,immediate);
    CHECK(!in_lock);
    in_lock=1;status=WddmFlipEntryEx(d,request,shape,TRUE,1,immediate);in_lock=0;
    return status;
}
/* A panel that keeps the mode of the firmware takes an immediate flip in software. A refused flip reports FALSE,
 * changes no published primary and leaves the generation as it was. */
static void InheritedFlipReports(int level, BC250_DISPLAY_BACKEND backend)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    BC250_WDDM_OBJECT desktop={0};
    BC250_SCALER_PLAN shape;
    BOOLEAN immediate;
    LONG sequence,flips;
    Setup(&d,&w,level);
    d.DisplayBackend=backend;d.VidPnFlipEnabled=FALSE;
    if (backend == BC250_DISPLAY_BACKEND_DCN_3_1_4_GOP) CHECK(!WddmOtgHardwareActive(&d));
    desktop.Magic=BC250_WDDM_MAGIC_ALLOCATION;desktop.Serial=0x7201;desktop.Scannable=1;
    desktop.Allocation.Width=1366;desktop.Allocation.Height=768;desktop.Allocation.Pitch=5632;
    desktop.Allocation.Format=D3DDDIFMT_A8R8G8B8;desktop.Allocation.Size=5632ull*768;
    request.hAllocation=&desktop;request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    request.PrimaryAddress.QuadPart=0x70000;request.Flags.FlipImmediate=1;
    watched_scanout=&w.Source[0].ScanoutObject;watched_sequence=&w.Source[0].PrimarySequence;even_publishes=0;
    immediate=FALSE;
    CHECK(ReportedFlip(&d,&request,NULL,&immediate)==STATUS_SUCCESS && immediate);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0x70000 && !(w.Source[0].PrimarySequence&1) && even_publishes==0 && hardware==0);
    CHECK(w.ScanoutAdmits[BC250_SCANOUT_ADMIT_OK] == 0);
    sequence=w.Source[0].PrimarySequence;flips=w.Flips;
    /* No pipe takes a shape here. */
    memset(&shape,0,sizeof(shape));
    shape.SourceWidth=1366;shape.SourceHeight=768;shape.TargetWidth=1366;shape.TargetHeight=768;
    shape.Scaling=BC250_SCALING_PLANE;shape.Recout.Width=1366;shape.Recout.Height=768;
    request.PrimaryAddress.QuadPart=0x80000;immediate=TRUE;
    CHECK(ReportedFlip(&d,&request,&shape,&immediate)==STATUS_NOT_SUPPORTED && !immediate);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0x70000 && w.Source[0].PrimarySequence==sequence && w.Flips==flips);
    /* A kept surface with an unknown plane format has no size. */
    request.hAllocation=NULL;w.Source[0].PrimaryPlaneFormat=0xFFu;immediate=TRUE;
    CHECK(ReportedFlip(&d,&request,NULL,&immediate)==STATUS_INVALID_PARAMETER && !immediate);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0x70000 && w.Source[0].PrimarySequence==sequence && w.Flips==flips && hardware==0);
    watched_scanout=NULL;
}
static void PlaneShapeFlips(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    BC250_WDDM_OBJECT game={0},desktop={0};
    BC250_SCALER_PLAN shape,other;
    Setup(&d,&w,level);
    memset(&shape,0,sizeof(shape));
    shape.SourceWidth=1366;shape.SourceHeight=704;shape.TargetWidth=1366;shape.TargetHeight=768;
    shape.Scaling=BC250_SCALING_PLANE;shape.Recout.Width=1366;shape.Recout.Height=768;
    other=shape;other.Recout.Y=32;other.Recout.Height=704;
    game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0x7101;game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;
    game.ScanoutWidth=1366;game.ScanoutHeight=704;game.ScanoutPitch=5632;game.UmdBytes=5632ull*704;
    game.ScanoutFormat=D3DDDIFMT_A8R8G8B8;
    desktop.Magic=BC250_WDDM_MAGIC_ALLOCATION;desktop.Serial=0x7102;desktop.Scannable=1;
    desktop.Allocation.Width=1366;desktop.Allocation.Height=768;desktop.Allocation.Pitch=5632;
    desktop.Allocation.Format=D3DDDIFMT_A8R8G8B8;desktop.Allocation.Size=5632ull*768;
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    /* Full size, the game chain is the wrong geometry, as before this work. */
    request.hAllocation=&game;request.PrimaryAddress.QuadPart=0x50000;
    CHECK(Flip(&d,&request)==STATUS_INVALID_PARAMETER && hardware==0);
    /* Shaped, it is the plane's own size: programmed with the shape, published like any scan-out flip. */
    CHECK(ShapedFlip(&d,&request,&shape)==STATUS_SUCCESS);
    CHECK(hardware==1 && shaped_writes==1 && shape_on && plane_card==0x50000 && programmed_pitch==5632);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0x50000 && w.Source[0].PrimaryBytes==5632ull*704 && w.Source[0].ScanoutObject==(LONGLONG)game.Serial);
    CHECK(!in_lock);
    /* The same flip again is no change; the same address in another shape is one. */
    CHECK(ShapedFlip(&d,&request,&shape)==STATUS_SUCCESS && hardware==1);
    CHECK(ShapedFlip(&d,&request,&other)==STATUS_SUCCESS && hardware==2 && shaped_writes==2 && shape_now.Recout.Y==32);
    /* A NULL allocation keeps the surface and its shape (the DDI's rule): the shaped write at the kept shape. */
    request.hAllocation=NULL;request.PrimaryAddress.QuadPart=0x60000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && hardware==3 && shaped_writes==3 && shape_on && shape_now.Recout.Y==32);
    /* A shape needs its allocation. */
    CHECK(ShapedFlip(&d,&request,&shape)==STATUS_NOT_SUPPORTED && hardware==3);
    /* The compositor's full-size primary at the published address ends the shape: a change, so written. */
    request.hAllocation=&desktop;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS && hardware==4 && !shape_on && w.Source[0].ScanoutObject==0);
    CHECK(w.Source[0].PrimaryBytes==5632ull*768);
    /* The flip gate closed: no pipe to shape, refused; the full-size flip publishes as before. */
    request.hAllocation=&game;
    d.VidPnFlipEnabled=0;
    CHECK(ShapedFlip(&d,&request,&shape)==STATUS_NOT_SUPPORTED && hardware==4);
    d.VidPnFlipEnabled=1;
    /* A refused shaped write leaves the plane as it is. */
    hardware_result=STATUS_ACCESS_DENIED;
    CHECK(ShapedFlip(&d,&request,&shape)==STATUS_ACCESS_DENIED && !shape_on && w.Source[0].PrimaryAddress.QuadPart==0x60000);
    hardware_result=STATUS_SUCCESS;
    CHECK(!in_lock);
}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
static void LatchProbeOwner(void)
{
    BC250_WDDM w;BC250_DEVICE d;ULONG generation;unsigned before;
    BC250_WRITER_CLAIM claim, bogus, zeroClaim = { BC250_SCANOUT_SOURCE_UNBOUND, 0u, 0ul };
    Setup(&d,&w,0);begin_kind=BC250_WRITER_LATCH_PROBE;
    CHECK(!NT_SUCCESS(WddmLatchProbeCheck(&d,&zeroClaim,FALSE)));
    CHECK(Begin(&d,&generation));
    claim=last_claim;
    CHECK(!NT_SUCCESS(WddmLatchProbeCheck(&d,&claim,FALSE)) && !w.Faulting);
    CHECK(NT_SUCCESS(Resume(&d)));
    CHECK(NT_SUCCESS(WddmLatchProbeCheck(&d,&claim,FALSE)));
    bogus=claim;bogus.Generation=generation+2;
    CHECK(!NT_SUCCESS(WddmLatchProbeCheck(&d,&bogus,TRUE)) && !w.Faulting);
    before=hardware;
    CHECK(!NT_SUCCESS(WddmLatchProbeCheck(&d,&claim,TRUE)) && w.Faulting);
    CHECK(!NT_SUCCESS(End(&d,generation,FALSE)) && hardware==before && !w.Source[0].WriterActive);
    Setup(&d,&w,0);begin_kind=BC250_WRITER_LATCH_PROBE;
    CHECK(Begin(&d,&generation));
    claim=last_claim;
    CHECK(!NT_SUCCESS(WddmLatchProbeCheck(&d,&claim,TRUE)) && w.Faulting && !w.Source[0].WriterResumed);
    CHECK(!NT_SUCCESS(End(&d,generation,FALSE)) && !w.Source[0].WriterActive);
    Setup(&d,&w,0);begin_kind=BC250_WRITER_LATCH_PROBE;
    CHECK(Begin(&d,&generation) && NT_SUCCESS(Resume(&d)));
    claim=last_claim;
    sync_refusals=1;before=hardware;
    CHECK(!NT_SUCCESS(WddmLatchProbeCheck(&d,&claim,FALSE)) && w.WriterRecovery);
    CHECK(!NT_SUCCESS(End(&d,generation,FALSE)) && w.Faulting && hardware==before && !w.Source[0].WriterActive);
    Setup(&d,&w,0);
    CHECK(Begin(&d,&generation) && NT_SUCCESS(Resume(&d)));
    claim=last_claim;
    CHECK(!NT_SUCCESS(WddmLatchProbeCheck(&d,&claim,TRUE)) && !w.Faulting);
    CHECK(NT_SUCCESS(End(&d,generation,FALSE)));
}
#endif
/* BD-307: the MPO3 flip DDI as dxgmms2 calls it, like Flip: without L at or below DISPATCH_LEVEL, inside L above it
 * (the ...MultiPlaneOverlayAtISR frame of the 0x139 stack). */
static NTSTATUS Flip3(BC250_DEVICE *d,DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *request)
{
    NTSTATUS status;
    if(irq<=DISPATCH_LEVEL) return Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3(d,request);
    CHECK(!in_lock);
    in_lock=1;status=Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3(d,request);in_lock=0;
    return status;
}
/* The whole 1366x768 source mode of Setup, unscaled, sRGB. */
static void Mpo3Attributes(DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3 *a)
{
    memset(a,0,sizeof(*a));
    a->SrcRect.right=a->DstRect.right=a->ClipRect.right=1366;
    a->SrcRect.bottom=a->DstRect.bottom=a->ClipRect.bottom=768;
    a->Rotation=D3DDDI_ROTATION_IDENTITY;a->ColorSpaceType=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
}
static void Mpo3Desktop(BC250_WDDM_OBJECT *o)
{
    memset(o,0,sizeof(*o));
    o->Magic=BC250_WDDM_MAGIC_ALLOCATION;o->Serial=0x7101;o->Scannable=1;
    o->Allocation.Width=1366;o->Allocation.Height=768;o->Allocation.Pitch=5632;
    o->Allocation.Format=D3DDDIFMT_A8R8G8B8;o->Allocation.Size=5632ull*768;
}
/* The bit fields of DXGK_PLANE_SPECIFIC_INPUT_FLAGS and _OUTPUT_FLAGS land where the WDK's comments put them. */
static void Plane3InputFlagBits(void)
{
    DXGK_MULTIPLANE_OVERLAY_PLANE3 p;
    memset(&p,0,sizeof(p));
    p.InputFlags.Enabled=1;CHECK(p.InputFlags.Value==0x1u);p.InputFlags.Value=0;
    p.InputFlags.FlipImmediate=1;CHECK(p.InputFlags.Value==0x2u);p.InputFlags.Value=0;
    p.InputFlags.FlipOnNextVSync=1;CHECK(p.InputFlags.Value==0x4u);p.InputFlags.Value=0;
    p.InputFlags.SharedPrimaryTransition=1;CHECK(p.InputFlags.Value==0x8u);p.InputFlags.Value=0;
    p.InputFlags.IndependentFlipExclusive=1;CHECK(p.InputFlags.Value==0x10u);p.InputFlags.Value=0;
    p.InputFlags.FlipImmediateNoTearing=1;CHECK(p.InputFlags.Value==0x20u);
    p.OutputFlags.FlipConvertedToImmediate=1;CHECK(p.OutputFlags.Value==0x1u);p.OutputFlags.Value=0;
    p.OutputFlags.PostPresentNeeded=1;CHECK(p.OutputFlags.Value==0x2u);p.OutputFlags.Value=0;
    p.OutputFlags.HsyncInterruptCompletion=1;CHECK(p.OutputFlags.Value==0x4u);
}
/* BD-307, at PASSIVE and above DISPATCH alike. The disable-planes flip of CddDisable (the 0x139 of 2026-11-05) writes
 * nothing, completes on return and is named by the next report; a one-plane flip goes through the transaction of
 * SetVidPnSourceAddress and is retired by its PresentId only on the report that shows its surface; a legacy flip
 * ends the mode. */
static void Mpo3Flips(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 set;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 plane,other,*planes[2];
    DXGK_PRIMARYCONTEXTDATA data,*contexts[1];
    BC250_WDDM_OBJECT desktop;
    DXGKARG_SETVIDPNSOURCEADDRESS legacy={0};
    unsigned before,written,sections;

    Setup(&d,&w,level);
    Mpo3Desktop(&desktop);
    memset(&set,0,sizeof(set));memset(&plane,0,sizeof(plane));memset(&other,0,sizeof(other));memset(&data,0,sizeof(data));
    planes[0]=&plane;planes[1]=&other;contexts[0]=&data;
    Mpo3Attributes(&plane.PlaneAttributes);Mpo3Attributes(&other.PlaneAttributes);
    data.hAllocation=&desktop;data.SegmentId=BC250_WDDM_SEGMENT_VRAM;

    /* Before any MPO3 request the report is CRTC_VSYNC with the address. */
    before=reports;Vblank(&d);
    CHECK(reports==before+1 && reported==0x1000 && mpo_reports==0 && mpo_empty==0);

    /* The disable-planes flip: plane 0 disabled, next VSync asked. Nothing written, success at once, converted to
     * immediate; the next report names its id, with the surface the plane keeps. */
    set.PlaneCount=1;set.ppPlanes=planes;
    plane.PresentId=100;plane.InputFlags.FlipOnNextVSync=1;
    written=hardware;sections=syncs;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(hardware==written && plane.OutputFlags.Value==0x1u && set.OutputFlags.Value==0);
    CHECK(w.Mpo3Kept==1 && w.Mpo3Converted==1 && w.Mpo3Flips==0 && w.Source[0].PrimaryAddress.QuadPart==0x1000 && !w.Source[0].DesiredOwed);
    CHECK(syncs==sections+(level?0u:1u) && !in_lock);       /* low: one section; high: inside dxgmms2's L */
    before=reports;Vblank(&d);
    CHECK(reports==before && mpo_reports==1 && mpo_id==100 && mpo_target==0);
    /* An immediate disable was immediate already: not converted. */
    plane.InputFlags.Value=0;plane.InputFlags.FlipImmediate=1;plane.PresentId=101;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && plane.OutputFlags.Value==0 && w.Mpo3Kept==2 && w.Mpo3Converted==1);
    Vblank(&d);
    CHECK(mpo_reports==2 && mpo_id==101 && hardware==written);

    /* One enabled plane 0, next VSync: the transaction programs the surface from the first context's data. The old
     * buffer's report still names 101; the report that shows 0x20000 names 110 and pays the owed success. */
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipOnNextVSync=1;plane.PresentId=110;
    plane.ContextCount=1;plane.ppContextData=contexts;data.SegmentAddress.QuadPart=0x20000;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(hardware==written+1 && plane_card==0x20000 && !programmed_immediate && w.Source[0].PrimaryAddress.QuadPart==0x20000);
    CHECK(w.Source[0].DesiredOwed && plane.OutputFlags.Value==0 && w.Mpo3Flips==1 && w.Mpo3FlipVerdicts[BC250_MPO3_OK]==1);
    displayed=0x1000;pending=0;Vblank(&d);
    CHECK(mpo_reports==3 && mpo_id==101 && w.Source[0].DesiredOwed);
    displayed=0x20000;Vblank(&d);
    CHECK(mpo_reports==4 && mpo_id==110 && !w.Source[0].DesiredOwed && w.OwedReported==1);

    /* An immediate one is complete on return: the next report names it. */
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediate=1;plane.PresentId=111;
    data.SegmentAddress.QuadPart=0x30000;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(hardware==written+2 && plane_card==0x30000 && programmed_immediate && w.ScanoutFlipFlags[1]==1);
    displayed=0x30000;Vblank(&d);
    CHECK(mpo_id==111);

    /* FlipImmediateNoTearing starts only in a blank period: a next-VSync flip here, alone and next to FlipImmediate. It is
     * no FlipOnNextVSync of Windows, so HsyncInterruptCompletion says that the report of the blank completes it. */
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediateNoTearing=1;plane.PresentId=114;
    data.SegmentAddress.QuadPart=0x34000;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && !programmed_immediate && w.Source[0].DesiredOwed && w.Mpo3NoTearing==1);
    CHECK(plane.OutputFlags.Value==0x4u);
    displayed=0x30000;Vblank(&d);
    CHECK(mpo_id==111 && w.Source[0].DesiredOwed);
    displayed=0x34000;Vblank(&d);
    CHECK(mpo_id==114 && !w.Source[0].DesiredOwed);
    plane.InputFlags.FlipImmediate=1;plane.PresentId=115;
    data.SegmentAddress.QuadPart=0x38000;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && !programmed_immediate && w.Source[0].DesiredOwed && w.Mpo3NoTearing==2);
    CHECK(plane.OutputFlags.Value==0x4u);
    displayed=0x38000;Vblank(&d);
    CHECK(mpo_id==115 && !w.Source[0].DesiredOwed);

    /* A disable while a next-VSync flip is pending waits for that flip's surface, and then names the later id. */
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipOnNextVSync=1;plane.PresentId=120;
    data.SegmentAddress.QuadPart=0x40000;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    plane.InputFlags.Value=0;plane.InputFlags.FlipOnNextVSync=1;plane.PresentId=121;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && plane.OutputFlags.FlipConvertedToImmediate==1);
    Vblank(&d);                         /* the plane still reads 0x38000 */
    CHECK(mpo_id==115);
    displayed=0x40000;Vblank(&d);
    CHECK(mpo_id==121);

    /* A disabled plane of another layer next to plane 0 asks for nothing and is complete on return; an enabled one is
     * refused before the transaction, and nothing is written. */
    set.PlaneCount=2;other.LayerIndex=1;other.PresentId=7;other.InputFlags.FlipOnNextVSync=1;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipOnNextVSync=1;plane.PresentId=130;
    data.SegmentAddress.QuadPart=0x48000;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && other.OutputFlags.FlipConvertedToImmediate==1);
    displayed=0x48000;Vblank(&d);
    CHECK(mpo_id==130);
    written=hardware;
    other.InputFlags.Enabled=1;plane.PresentId=131;data.SegmentAddress.QuadPart=0x50000;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && hardware==written && w.Mpo3Refused==1);
    CHECK(w.Source[0].PrimaryAddress.QuadPart==0x48000);
    set.PlaneCount=1;
    /* A source other than 0, and planes with no array, are refused too. */
    set.VidPnSourceId=1;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && hardware==written);
    set.VidPnSourceId=0;set.ppPlanes=NULL;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && hardware==written && w.Mpo3Refused==2);
    set.ppPlanes=planes;

    /* A plane the rule would not approve is still flipped in full (the OS's own flip may come without a Check), and
     * counted by verdict with the first one kept. */
    plane.PlaneAttributes.DstRect.right=1280;plane.PresentId=140;data.SegmentAddress.QuadPart=0x58000;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && hardware==written+1 && plane_card==0x58000);
    CHECK(w.Mpo3FlipVerdicts[BC250_MPO3_GEOMETRY]==1 && w.Mpo3FlipOddTaken && w.Mpo3FlipOdd.Dst.Right==1280);
    plane.PlaneAttributes.DstRect.right=1366;
    displayed=0x58000;Vblank(&d);
    CHECK(mpo_id==140);

    /* A flip the transaction refuses changes nothing: the id is not taken, the report keeps the last one. */
    hardware_result=STATUS_ACCESS_DENIED;plane.PresentId=150;data.SegmentAddress.QuadPart=0x60000;
    CHECK(Flip3(&d,&set)==STATUS_ACCESS_DENIED && w.Mpo3Failed==1);
    hardware_result=STATUS_SUCCESS;
    Vblank(&d);
    CHECK(mpo_id==140 && w.Source[0].PrimaryAddress.QuadPart==0x58000);

    /* A legacy flip ends the mode: CRTC_VSYNC with the address again, no MPO3 report. */
    before=reports;written=mpo_reports;
    legacy.PrimaryAddress.QuadPart=0x68000;legacy.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;legacy.hAllocation=&desktop;
    CHECK(Flip(&d,&legacy)==STATUS_SUCCESS);
    displayed=0x68000;Vblank(&d);
    CHECK(reports==before+1 && reported==0x68000 && mpo_reports==written && !w.Source[0].Mpo3.Active);

    /* PlaneCount 0: no plane at all. Success, nothing written, and the reports carry no plane. */
    Setup(&d,&w,level);
    memset(&set,0,sizeof(set));
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && hardware==0 && w.Mpo3Empty==1);
    before=reports;Vblank(&d);
    CHECK(reports==before && mpo_empty==1 && mpo_reports==0);

    /* At or below DISPATCH_LEVEL a failed section runs nothing, and the request fails like a legacy one. */
    if(!level){
        Setup(&d,&w,0);
        memset(&set,0,sizeof(set));memset(&plane,0,sizeof(plane));
        set.PlaneCount=1;set.ppPlanes=planes;planes[0]=&plane;plane.PresentId=5;
        sync_refusals=1;
        CHECK(Flip3(&d,&set)==STATUS_UNSUCCESSFUL && w.LowSyncFailed==1 && !w.Source[0].Mpo3.Active);
    }

    /* A writer owns the pipe: the transaction refuses the flip with STATUS_DEVICE_BUSY, which is outside the return
     * set of this DDI. The answer is STATUS_RETRY; nothing is published, and the reports keep the last id. */
    {
        ULONG generation;
        Setup(&d,&w,level);
        memset(&set,0,sizeof(set));memset(&plane,0,sizeof(plane));memset(&data,0,sizeof(data));
        planes[0]=&plane;contexts[0]=&data;Mpo3Attributes(&plane.PlaneAttributes);
        data.hAllocation=&desktop;data.SegmentId=BC250_WDDM_SEGMENT_VRAM;data.SegmentAddress.QuadPart=0x20000;
        set.PlaneCount=1;set.ppPlanes=planes;plane.ContextCount=1;plane.ppContextData=contexts;
        plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediate=1;plane.PresentId=200;
        CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
        displayed=0x20000;Vblank(&d);
        CHECK(mpo_id==200);
        CHECK(Begin(&d,&generation));
        plane.PresentId=201;data.SegmentAddress.QuadPart=0x28000;
        CHECK(Flip3(&d,&set)==STATUS_RETRY && w.Mpo3Retries==1 && w.Mpo3Failed==1 && w.WriterBusy==1);
        CHECK(w.Source[0].PrimaryAddress.QuadPart==0x20000 && set.OutputFlags.Value==0);
        CHECK(End(&d,generation,FALSE)==STATUS_SUCCESS);
        Vblank(&d);
        CHECK(mpo_id==200);
        /* After End the OS calls again, and the flip is taken. */
        CHECK(Flip3(&d,&set)==STATUS_SUCCESS && w.Mpo3Retries==1);
        displayed=0x28000;Vblank(&d);
        CHECK(mpo_id==201);

        /* A kept disable-planes request during an active writer also returns STATUS_RETRY without advancing Mpo3
         * or mutating FlipConvertedToImmediate; an invalidating End drops the stale PresentId across modeset. */
        CHECK(Begin(&d,&generation));
        plane.InputFlags.Enabled=0;plane.InputFlags.FlipImmediate=0;plane.PresentId=202;
        CHECK(Flip3(&d,&set)==STATUS_RETRY && plane.OutputFlags.Value==0 && w.Mpo3Retries==2 && w.Source[0].Mpo3.CurrentId==201);
        CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS);
        before=mpo_empty;written=mpo_reports;Vblank(&d);
        CHECK(mpo_empty==before+1 && mpo_reports==written && w.Source[0].Mpo3.Active && !w.Source[0].Mpo3.CurrentValid && !w.Source[0].Mpo3.PendingValid);
        /* A new lower PresentId after modeset reports cleanly. */
        plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediate=1;plane.PresentId=12;data.SegmentAddress.QuadPart=0x30000;
        CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
        displayed=0x30000;Vblank(&d);
        CHECK(mpo_id==12);
    }
}
/* BD-307, PASSIVE_LEVEL: Check3 approves the full-size plane 0 that SetVidPnSourceAddress programs and nothing else,
 * logs each call with its answer, and PostMultiPlaneOverlayPresent is answered and counted. */
static void Mpo3Checks(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 c;
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 p,q,*pp[2];
    DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION_WITH_SOURCE post,*posts[1];
    DXGKARG_POSTMULTIPLANEOVERLAYPRESENT pres={0};
    BC250_WDDM_OBJECT desktop,game;
    unsigned logged;
    int i;

    Setup(&d,&w,0);
    Mpo3Desktop(&desktop);
    game=desktop;game.UmdAlloc=1;game.ScanoutRequested=1;game.ScanoutWidth=1366;game.ScanoutHeight=768;
    game.ScanoutPitch=5632;game.ScanoutFormat=D3DDDIFMT_A8B8G8R8;game.UmdBytes=5632ull*768;
    memset(&c,0,sizeof(c));memset(&p,0,sizeof(p));memset(&q,0,sizeof(q));memset(&post,0,sizeof(post));
    pp[0]=&p;pp[1]=&q;posts[0]=&post;
    p.hAllocation=&desktop;Mpo3Attributes(&p.PlaneAttributes);q=p;q.LayerIndex=1;
    c.PlaneCount=1;c.ppPlanes=pp;
    logged=logs;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && c.Supported && c.ReturnInfo.Value==0);
    CHECK(w.Mpo3Checks[BC250_MPO3_OK]==1 && logs==logged+4);
    /* A client's scan-out buffer of the mode's size is the independent flip's request. */
    p.hAllocation=&game;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && c.Supported);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    composeWindows=TRUE;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    composeWindows=FALSE;
#endif
    /* The operator's scan-out switch off: refused by the scan-out rule. */
    w.ScanoutAdmitGate=FALSE;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3Checks[BC250_MPO3_SCANOUT]==1 && c.ReturnInfo.FailingPlane==0);
    w.ScanoutAdmitGate=TRUE;p.hAllocation=&desktop;
    /* No allocation: nothing to scan out. */
    p.hAllocation=NULL;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3Checks[BC250_MPO3_SCANOUT]==2);
    p.hAllocation=&desktop;
    /* The flip gate closed: no flip reaches the plane. */
    d.VidPnFlipEnabled=0;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported && w.Mpo3Checks[BC250_MPO3_GATE]==1);
    d.VidPnFlipEnabled=1;
    /* A scaled plane, a second plane (the second one fails), none at all. */
    p.PlaneAttributes.DstRect.right=1280;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3Checks[BC250_MPO3_GEOMETRY]==1 && c.ReturnInfo.FailingPlane==0);
    p.PlaneAttributes.DstRect.right=1366;
    c.PlaneCount=2;
    {
        const unsigned before=logs;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        const unsigned groups=groupChecks;
#endif
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
        /* BD-223: the second plane has a line of its own (layer, format, colour space). Part Y, lab flavour: one
         * preflight and two lines, and a described group within budget is still refused. */
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        CHECK(logs==before+7 && groupChecks==groups+1);
#else
        CHECK(logs==before+5);
#endif
    }
    CHECK(w.Mpo3Checks[BC250_MPO3_COUNT]==1 && c.ReturnInfo.FailingPlane==1);
    c.PlaneCount=0;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported && w.Mpo3Checks[BC250_MPO3_COUNT]==2);
    c.PlaneCount=1;
    /* A post-composition of source 0 that mirrors is refused; one of another source is not this source's. */
    c.PostCompositionCount=1;c.ppPostComposition=posts;
    post.PostComposition.Flags.Value=2;post.PostComposition.Rotation=D3DDDI_ROTATION_IDENTITY;
    post.PostComposition.SrcRect=post.PostComposition.DstRect=p.PlaneAttributes.DstRect;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported && w.Mpo3Checks[BC250_MPO3_POST]==1);
    post.VidPnSourceId=1;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && c.Supported);
    post.VidPnSourceId=0;post.PostComposition.Flags.Value=0;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && c.Supported);
    /* Four lines a call for the first BC250_WDDM_MPO3_LOG_CALLS calls of the three DDIs, then none (one more for the
     * call with a second plane, and in the lab flavour two more for its Part Y preflight). */
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
#define PART_Y_GROUP_LINES 2u
#else
#define PART_Y_GROUP_LINES 0u
#endif
    CHECK(w.Mpo3Notes==11 && logs==logged+45+PART_Y_GROUP_LINES);
    for(i=0;i<40;i++) (void)Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c);
    CHECK(logs==logged+129+PART_Y_GROUP_LINES);
#undef PART_Y_GROUP_LINES
    /* PostMultiPlaneOverlayPresent: counted, success. */
    pres.PresentID=9;
    CHECK(Bc250WddmPostMultiPlaneOverlayPresent(&d,&pres)==STATUS_SUCCESS && w.Mpo3PostPresents==1);
    /* No adapter state yet: not ready, nothing answered as supported. */
    d.Wddm=NULL;c.Supported=TRUE;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_DEVICE_NOT_READY && !c.Supported);
    CHECK(Bc250WddmPostMultiPlaneOverlayPresent(&d,&pres)==STATUS_DEVICE_NOT_READY);
}
/* BD-223: an IEEE-754 pattern as the float it stands for. */
static float BitsOfFloat(ULONG Bits)
{
    union { ULONG Bits; float Value; } u;
    u.Bits=Bits;
    return u.Value;
}
/* BD-223 (T004): the two caps DDIs answer what the check admits and nothing more. */
static void MpoCaps(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_GETMULTIPLANEOVERLAYCAPS c;
    DXGKARG_GETPOSTCOMPOSITIONCAPS p;
    unsigned logged;

    Setup(&d,&w,0);
    memset(&c,0,sizeof(c));
    memset(&p,0,sizeof(p));
    logged=logs;
    /* One plane (the primary), RGB only, no scaling, and no capability bit the check does not admit. */
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    composeWindows=TRUE;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&c)==STATUS_NOT_SUPPORTED);
    composeWindows=FALSE;
#endif
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&c)==STATUS_SUCCESS);
    CHECK(c.MaxPlanes==1 && c.MaxRGBPlanes==1 && c.MaxYUVPlanes==0 && c.OverlayCaps.Value==0);
    CHECK(c.MaxStretchFactor==1.0f && c.MaxShrinkFactor==1.0f);
    CHECK(logs==logged+2);   /* the caps answer is two log lines: the counts, then the factors */
    /* The factors are IEEE-754 patterns: 1.0 and the two contract limits. */
    CHECK(BitsOfFloat(BC250_WDDM_MPO_ONE_BITS)==1.0f);
    CHECK(BitsOfFloat(BC250_WDDM_MPO_STRETCH_BITS)==(float)BC250_MPO_MAX_STRETCH_MILLI/1000.0f);
    CHECK(BitsOfFloat(BC250_WDDM_MPO_SHRINK_BITS)==(float)BC250_MPO_MAX_SHRINK_MILLI/1000.0f);
    /* CHECK bit enables OverlayCaps.Immediate at WDDM 2.1+, while plane count stays 1 and stretch stays 1.0x. */
    w.ScaledPlane=0x1ul|0x4ul;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&c)==STATUS_SUCCESS && c.OverlayCaps.Immediate==1 &&
          c.OverlayCaps.StretchRGB==0 && c.MaxPlanes==1 &&
          c.MaxStretchFactor==1.0f && c.MaxShrinkFactor==1.0f);
    /* Below WDDM 2.1, OverlayCaps.Immediate stays 0 even with CHECK set. */
    d.WddmLevel=0x2000ul;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&c)==STATUS_SUCCESS && c.OverlayCaps.Value==0);
    d.WddmLevel=0x2900ul;
    /* The stretch-caps bit alone lifts the stretch factor and the two filters, without Immediate. */
    w.ScaledPlane=BC250_WDDM_SCALED_PLANE_STRETCH_CAPS;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&c)==STATUS_SUCCESS);
    CHECK(c.MaxPlanes==1 && c.MaxRGBPlanes==1 && c.MaxYUVPlanes==0);
    CHECK(c.OverlayCaps.StretchRGB==1 && c.OverlayCaps.BilinearFilter==1 && c.OverlayCaps.HighFilter==1);
    CHECK(c.OverlayCaps.StretchYUV==0 && c.OverlayCaps.Rotation==0 && c.OverlayCaps.RotationWithoutIndependentFlip==0 &&
          c.OverlayCaps.VerticalFlip==0 && c.OverlayCaps.HorizontalFlip==0 && c.OverlayCaps.Shared==0 &&
          c.OverlayCaps.Immediate==0 && c.OverlayCaps.Plane0ForVirtualModeOnly==0);
    CHECK(c.MaxStretchFactor==(float)BC250_MPO_MAX_STRETCH_MILLI/1000.0f &&
          c.MaxShrinkFactor==(float)BC250_MPO_MAX_SHRINK_MILLI/1000.0f);
    /* Release default (CHECK | STRETCH_CAPS) sets StretchRGB, both filters, and Immediate (all other bits 0). */
    w.ScaledPlane=BC250_WDDM_SCALED_PLANE_RELEASE;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&c)==STATUS_SUCCESS);
    CHECK(c.OverlayCaps.StretchRGB==1 && c.OverlayCaps.BilinearFilter==1 && c.OverlayCaps.HighFilter==1 &&
          c.OverlayCaps.Immediate==1);
    CHECK(c.OverlayCaps.StretchYUV==0 && c.OverlayCaps.Rotation==0 && c.OverlayCaps.RotationWithoutIndependentFlip==0 &&
          c.OverlayCaps.VerticalFlip==0 && c.OverlayCaps.HorizontalFlip==0 && c.OverlayCaps.Shared==0 &&
          c.OverlayCaps.Plane0ForVirtualModeOnly==0);
    w.ScaledPlane=0;
    /* A second source is not this pipeline, a null answer is no answer, and no adapter state is not ready. */
    c.VidPnSourceId=1;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&c)==STATUS_INVALID_PARAMETER);
    c.VidPnSourceId=0;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,NULL)==STATUS_INVALID_PARAMETER);
    d.Wddm=NULL;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&c)==STATUS_DEVICE_NOT_READY);
    d.Wddm=&w;
    /* Post-composition: the identity only, so no scaling. */
    logged=logs;
    CHECK(Bc250WddmGetPostCompositionCaps(&d,&p)==STATUS_SUCCESS);
    CHECK(p.MaxStretchFactor==1.0f && p.MaxShrinkFactor==1.0f);
    CHECK(logs==logged+1);
    p.VidPnSourceId=2;
    CHECK(Bc250WddmGetPostCompositionCaps(&d,&p)==STATUS_INVALID_PARAMETER);
    p.VidPnSourceId=0;
    CHECK(Bc250WddmGetPostCompositionCaps(&d,NULL)==STATUS_INVALID_PARAMETER);
    d.Wddm=NULL;
    CHECK(Bc250WddmGetPostCompositionCaps(&d,&p)==STATUS_DEVICE_NOT_READY);
}
/* BD-223 Part S1, PASSIVE_LEVEL: with the internal CHECK bit, Check3 gives a plane 0 of another geometry to the
 * scaled-plane rule of dcn_plane.c (linked, not modelled) and the DML step (modelled), and keeps every other refusal. */
static void Mpo3ScaledChecks(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 c;
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 p,*pp[1];
    BC250_WDDM_OBJECT game,desktop;
    unsigned before;

    Setup(&d,&w,0);
    Mpo3Desktop(&desktop);
    memset(&game,0,sizeof(game));
    game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0x7102;
    game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;game.ScanoutWidth=1280;game.ScanoutHeight=720;
    game.ScanoutPitch=5120;game.ScanoutFormat=D3DDDIFMT_A8R8G8B8;game.UmdBytes=5120ull*720;
    memset(&c,0,sizeof(c));memset(&p,0,sizeof(p));
    pp[0]=&p;c.PlaneCount=1;c.ppPlanes=pp;
    /* A 1280x720 game buffer stretched over the 1366x768 mode. */
    p.hAllocation=&game;Mpo3Attributes(&p.PlaneAttributes);
    p.PlaneAttributes.SrcRect.right=1280;p.PlaneAttributes.SrcRect.bottom=720;
    p.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR;
    dml_verdict=BC250_PLANE_OK;dml_calls=0;
    /* Without the lab bit the full-size rule decides: geometry, and no DML. */
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3Checks[BC250_MPO3_GEOMETRY]==1 && dml_calls==0 && w.Mpo3ChecksScaled==0);
    /* With it: approved through the scaled-plane rule and DML, at the allocation's own pitch and 4 bytes a pixel. */
    w.ScaledPlane=BC250_WDDM_SCALED_PLANE_CHECK;
    before=logs;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && c.Supported && c.ReturnInfo.Value==0);
    CHECK(w.Mpo3Checks[BC250_MPO3_OK]==1 && w.Mpo3ChecksScaled==1 && w.Mpo3PlaneChecks[BC250_PLANE_OK]==1);
    CHECK(dml_calls==1 && dml_pitch==5120 && dml_bpp==4 && !dml_plan.Identity);
    CHECK(dml_plan.Scaler.TargetWidth==1366 && dml_plan.Scaler.TargetHeight==768);
    CHECK(logs==before+7);   /* the four lines, the scaled line, the DML and sync lines */
    /* DML refuses: the plane is composed, by the scaled-plane rule's verdict. */
    dml_verdict=BC250_PLANE_CLOCKS;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported && c.ReturnInfo.FailingPlane==0);
    CHECK(w.Mpo3Checks[BC250_MPO3_SCALED_RULE]==1 && w.Mpo3PlaneChecks[BC250_PLANE_CLOCKS]==1 && dml_calls==2);
    dml_verdict=BC250_PLANE_OK;
    /* The flip gate closed: refused last, after DML approved. */
    d.VidPnFlipEnabled=0;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported && w.Mpo3Checks[BC250_MPO3_GATE]==1);
    d.VidPnFlipEnabled=1;
    /* The operator's scan-out switch off: the scan-out rule at the allocation's own size, before DML. */
    w.ScanoutAdmitGate=FALSE;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3Checks[BC250_MPO3_SCANOUT]==1 && w.Mpo3PlaneChecks[BC250_PLANE_SCANOUT]==1 && dml_calls==3);
    w.ScanoutAdmitGate=TRUE;
    /* A crop of the allocation and a destination outside the mode: dcn_plane.c's refusals, no DML. */
    p.PlaneAttributes.SrcRect.right=1000;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3PlaneChecks[BC250_PLANE_SRC_CROP]==1 && w.Mpo3Checks[BC250_MPO3_SCALED_RULE]==2 && dml_calls==3);
    p.PlaneAttributes.SrcRect.right=1280;
    p.PlaneAttributes.DstRect.right=1400;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3PlaneChecks[BC250_PLANE_DST_BOUNDS]==1 && dml_calls==3);
    p.PlaneAttributes.DstRect.right=1366;
    /* A stretch quality the contract does not name: refused (the rule of Check2). */
    p.PlaneAttributes.StretchQuality=0;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3PlaneChecks[BC250_PLANE_STRETCH_QUALITY]==1 && dml_calls==3);
    p.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_HIGH;
    /* The other refusals of the full-size rule stay, now named: rotation, a mirror flag, blend, colour space. */
    p.PlaneAttributes.Rotation=2;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported && w.Mpo3Checks[BC250_MPO3_ROTATION]==1);
    p.PlaneAttributes.Rotation=D3DDDI_ROTATION_IDENTITY;
    p.PlaneAttributes.Flags.HorizontalFlip=1;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported && w.Mpo3Checks[BC250_MPO3_FLAGS]==1);
    p.PlaneAttributes.Flags.Value=0;
    p.PlaneAttributes.Blend.AlphaBlend=1;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported && w.Mpo3Checks[BC250_MPO3_BLEND]==1);
    p.PlaneAttributes.Blend.Value=0;
    p.PlaneAttributes.ColorSpaceType=12;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported && w.Mpo3Checks[BC250_MPO3_COLOR]==1);
    p.PlaneAttributes.ColorSpaceType=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    CHECK(dml_calls==3 && w.Mpo3ChecksScaled==1);
    /* A format with no plane encoding: dcn_plane.c refuses it. */
    game.ScanoutFormat=1;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3PlaneChecks[BC250_PLANE_FORMAT]==1 && dml_calls==3);
    game.ScanoutFormat=D3DDDIFMT_A8R8G8B8;
    /* The mode's own buffer with a clip past the mode: not the full-size rule's, but the identity plane, which needs no
     * DML (the committed pipe). */
    p.hAllocation=&desktop;Mpo3Attributes(&p.PlaneAttributes);
    p.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR;
    p.PlaneAttributes.ClipRect.right=2000;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && c.Supported);
    CHECK(w.Mpo3ChecksScaled==2 && dml_calls==3);
    /* The full-size plane never goes to the scaled rule. */
    p.PlaneAttributes.ClipRect.right=1366;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && c.Supported);
    CHECK(w.Mpo3ChecksScaled==2 && dml_calls==3);
}
/* BD-223 S2: the actual MPO3 flip entry consumes a Check3 approval at either IRQL, keeps its PresentId, and restores
 * the unscaled desktop. DML is never called by the flip. Pitch, shape and mode changes invalidate an old approval. */
static void Mpo3ScaledFlips(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    BC250_WDDM_OBJECT game,desktop;
    DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 check={0};
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 cp={0},*checked[1]={&cp};
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 set={0};
    DXGK_MULTIPLANE_OVERLAY_PLANE3 plane={0},*planes[1]={&plane};
    DXGK_PRIMARYCONTEXTDATA data={0},*contexts[1]={&data};
    unsigned calls,written;

    Setup(&d,&w,0);
    Mpo3Desktop(&desktop);
    memset(&game,0,sizeof(game));game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0x7202;
    game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;game.ScanoutWidth=1280;game.ScanoutHeight=720;
    game.ScanoutPitch=5120;game.ScanoutFormat=D3DDDIFMT_A8R8G8B8;game.UmdBytes=5632ull*768;
    Mpo3Attributes(&cp.PlaneAttributes);
    cp.PlaneAttributes.SrcRect.right=1280;cp.PlaneAttributes.SrcRect.bottom=720;
    cp.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR;
    cp.hAllocation=&game;check.PlaneCount=1;check.ppPlanes=checked;
    plane.PlaneAttributes=cp.PlaneAttributes;plane.InputFlags.Enabled=1;plane.InputFlags.FlipOnNextVSync=1;
    plane.ContextCount=1;plane.ppContextData=contexts;plane.PresentId=900;
    data.hAllocation=&game;data.SegmentId=BC250_WDDM_SEGMENT_VRAM;data.SegmentAddress.QuadPart=0x20000;
    set.PlaneCount=1;set.ppPlanes=planes;
    w.ScaledPlane=BC250_WDDM_SCALED_PLANE_CHECK;
    dml_approved=0;mode_stamp=1;dml_calls=0;dml_verdict=BC250_PLANE_OK;
    /* A smaller surface without an approval cannot be programmed as the mode-sized desktop. */
    irq=level;written=hardware;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && shaped_writes==0 && hardware==written);
    CHECK(w.Mpo3SetsUnapproved==1 && dml_calls==0);
    irq=PASSIVE_LEVEL;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&check)==STATUS_SUCCESS && check.Supported);
    calls=dml_calls;irq=level;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && shape_on && shaped_writes==1 && hardware==written+1);
    CHECK(w.Mpo3SetsScaled==1 && dml_calls==calls && !w.Source[0].Mpo3.CurrentValid);
    CHECK(shape_now.SourceWidth==1280 && shape_now.SourceHeight==720 &&
          shape_now.TargetWidth==1366 && shape_now.TargetHeight==768);
    displayed=0x20000;Vblank(&d);
    CHECK(mpo_id==900 && w.Source[0].Mpo3.CurrentValid);
    /* A NULL allocation keeps the displayed surface and shape, including MPO3 reporting. */
    data.hAllocation=NULL;plane.PresentId=901;written=hardware;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && shape_on && hardware==written && dml_calls==calls);
    Vblank(&d);CHECK(mpo_id==901);
    /* A full-size compositor surface at the same address restores the 1:1 pipe in the same transaction. */
    data.hAllocation=&desktop;Mpo3Attributes(&plane.PlaneAttributes);plane.PresentId=902;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && !shape_on && hardware==written+1 && shaped_writes==1);
    Vblank(&d);CHECK(mpo_id==902);
    data.hAllocation=&game;plane.PlaneAttributes=cp.PlaneAttributes;plane.PresentId=903;
    written=hardware;
    /* Same shape, different pitch: no approval for these requestor registers. */
    game.ScanoutPitch=5376;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && !shape_on && hardware==written);
    game.ScanoutPitch=5120;
    /* Same pitch, different destination: no approval for the new scaler plan. */
    plane.PlaneAttributes.DstRect.right=1280;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && !shape_on && hardware==written);
    plane.PlaneAttributes=cp.PlaneAttributes;
    /* A mode program retires the approval even when the requested dimensions happen to match. */
    mode_stamp++;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && !shape_on && hardware==written);
    CHECK(w.Mpo3SetsUnapproved==4 && dml_calls==calls);
    irq=PASSIVE_LEVEL;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&check)==STATUS_SUCCESS && check.Supported);
    calls=dml_calls;irq=level;
    /* The selector is still needed, and another property cannot borrow a geometry approval. */
    w.ScaledPlane=0;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && !shape_on && hardware==written);
    w.ScaledPlane=BC250_WDDM_SCALED_PLANE_CHECK;plane.PlaneAttributes.Rotation=2;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && !shape_on && hardware==written);
    plane.PlaneAttributes.Rotation=D3DDDI_ROTATION_IDENTITY;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && shape_on && hardware==written+1 && dml_calls==calls);
    displayed=0x20000;Vblank(&d);CHECK(mpo_id==903);
}
/* BD-223: SupportMultiPlaneOverlayImmediateFlip helper (extracted from wddm.c).
 * TRUE iff SupportMultiPlaneOverlay && FlipImmediateMmIo != 0 && Level >= 2.1. */
static void MpoImmediateFlipCap(void)
{
    static const ULONG levels[]={0x1300ul, 0x2000ul, 0x2100ul, 0x2200ul, 0x2900ul};
    unsigned i;
    for(i=0;i<sizeof(levels)/sizeof(levels[0]);i++) {
        const ULONG lvl=levels[i];
        const BOOLEAN at21=(lvl>=0x2100ul)?TRUE:FALSE;
        CHECK(WddmMpoImmediateFlipSupported(TRUE, 1u, lvl)==at21);
        CHECK(WddmMpoImmediateFlipSupported(FALSE, 1u, lvl)==FALSE);
        CHECK(WddmMpoImmediateFlipSupported(TRUE, 0u, lvl)==FALSE);
        CHECK(WddmMpoImmediateFlipSupported(FALSE, 0u, lvl)==FALSE);
    }
}
/* BD-223: address-only immediate-flip guard on MPO3 at both PASSIVE_LEVEL and DIRQL.
 * Same-shape/same-pitch/same-format MPO3 FlipImmediate stays immediate (HsyncInterruptCompletion=0);
 * any shape, pitch, or format change demotes to next-VSync (HsyncInterruptCompletion=1 at WDDM 2.2+)
 * and retires PresentId cleanly on the next VSync report without triggering DcnImmediateObserve. */
static void Mpo3ImmediateAddressOnlyGuard(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    BC250_WDDM_OBJECT game,gamePitch,desktop,desktopRgba;
    DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 check={0};
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 cp={0},*checked[1]={&cp};
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 set={0};
    DXGK_MULTIPLANE_OVERLAY_PLANE3 plane={0},*planes[1]={&plane};
    DXGK_PRIMARYCONTEXTDATA data={0},*contexts[1]={&data};
    unsigned obsBefore,qpc_before;

    Setup(&d,&w,level);
    Mpo3Desktop(&desktop);
    desktopRgba=desktop;desktopRgba.Serial=0x7301;desktopRgba.Allocation.Format=D3DDDIFMT_A8B8G8R8;
    memset(&game,0,sizeof(game));game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0x7302;
    game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;game.ScanoutWidth=1280;game.ScanoutHeight=720;
    game.ScanoutPitch=5120;game.ScanoutFormat=D3DDDIFMT_A8R8G8B8;game.UmdBytes=5632ull*768;
    gamePitch=game;gamePitch.Serial=0x7303;gamePitch.ScanoutPitch=5376;
    Mpo3Attributes(&cp.PlaneAttributes);
    cp.PlaneAttributes.SrcRect.right=1280;cp.PlaneAttributes.SrcRect.bottom=720;
    cp.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR;
    cp.hAllocation=&game;check.PlaneCount=1;check.ppPlanes=checked;
    w.ScaledPlane=BC250_WDDM_SCALED_PLANE_RELEASE;
    dml_approved=0;mode_stamp=1;dml_calls=0;dml_verdict=BC250_PLANE_OK;
    plane.ContextCount=1;plane.ppContextData=contexts;
    data.SegmentId=BC250_WDDM_SEGMENT_VRAM;
    set.PlaneCount=1;set.ppPlanes=planes;

    /* 1. Positive control: full-size desktop address-only immediate flip stays immediate. */
    Mpo3Attributes(&plane.PlaneAttributes);
    data.hAllocation=&desktop;data.SegmentAddress.QuadPart=0x20000;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediate=1;plane.PresentId=1001;
    obsBefore=observed;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(programmed_immediate && observed==obsBefore+1 && !w.Source[0].DesiredOwed);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==0 && w.Source[0].Mpo3.CurrentValid && !w.Source[0].Mpo3.PendingValid);
    displayed=0x20000;Vblank(&d);CHECK(mpo_id==1001);

    /* 2. Negative control (format change): ARGB8888 -> ABGR8888 immediate flip demotes to VSync + HsyncCompletion. */
    data.hAllocation=&desktopRgba;data.SegmentAddress.QuadPart=0x24000;
    plane.PresentId=1002;obsBefore=observed;
    qpc_before=locked_qpc_reads;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(locked_qpc_reads==qpc_before+2 && plane_card==0x24000);
    CHECK(!programmed_immediate && observed==obsBefore && w.Source[0].DesiredOwed);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==1 && w.Source[0].Mpo3.PendingValid && w.Source[0].Mpo3.PendingId==1002);
    displayed=0x24000;Vblank(&d);CHECK(mpo_id==1002 && !w.Source[0].DesiredOwed && !w.Source[0].Mpo3.PendingValid);

    /* Restore ARGB8888 via VSync before scaled tests. */
    data.hAllocation=&desktop;data.SegmentAddress.QuadPart=0x20000;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipOnNextVSync=1;plane.PresentId=1003;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    displayed=0x20000;Vblank(&d);CHECK(mpo_id==1003);

    /* Approve scaled game plane at pitch 5120. */
    irq=PASSIVE_LEVEL;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&check)==STATUS_SUCCESS && check.Supported);
    irq=level?TEST_DIRQL:0;

    /* 3. Negative control (shape change): unscaled -> scaled immediate flip demotes to VSync + HsyncCompletion. */
    plane.PlaneAttributes=cp.PlaneAttributes;
    data.hAllocation=&game;data.SegmentAddress.QuadPart=0x30000;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediate=1;plane.PresentId=1004;
    obsBefore=observed;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(shape_on && !programmed_immediate && observed==obsBefore && w.Source[0].DesiredOwed);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==1 && w.Source[0].Mpo3.PendingValid && w.Source[0].Mpo3.PendingId==1004);
    displayed=0x30000;Vblank(&d);CHECK(mpo_id==1004 && !w.Source[0].DesiredOwed && !w.Source[0].Mpo3.PendingValid);

    /* 4. Positive control (scaled steady-state): same scaled shape/pitch/format, new address -> stays immediate. */
    data.SegmentAddress.QuadPart=0x34000;plane.PresentId=1005;obsBefore=observed;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(shape_on && programmed_immediate && observed==obsBefore+1 && !w.Source[0].DesiredOwed);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==0 && w.Source[0].Mpo3.CurrentValid && !w.Source[0].Mpo3.PendingValid);
    displayed=0x34000;Vblank(&d);CHECK(mpo_id==1005);

    /* 5. Negative control (pitch change): same scaled shape at new approved pitch 5376 -> demotes to VSync. */
    cp.hAllocation=&gamePitch;
    irq=PASSIVE_LEVEL;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&check)==STATUS_SUCCESS && check.Supported);
    irq=level?TEST_DIRQL:0;
    data.hAllocation=&gamePitch;data.SegmentAddress.QuadPart=0x38000;plane.PresentId=1006;obsBefore=observed;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(shape_on && !programmed_immediate && observed==obsBefore && w.Source[0].DesiredOwed);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==1 && w.Source[0].Mpo3.PendingValid && w.Source[0].Mpo3.PendingId==1006);
    displayed=0x38000;Vblank(&d);CHECK(mpo_id==1006 && !w.Source[0].DesiredOwed);

    /* 6. Negative control (shape restore): scaled -> full-size immediate flip demotes to VSync + HsyncCompletion. */
    Mpo3Attributes(&plane.PlaneAttributes);
    data.hAllocation=&desktop;data.SegmentAddress.QuadPart=0x20000;plane.PresentId=1007;obsBefore=observed;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(!shape_on && !programmed_immediate && observed==obsBefore && w.Source[0].DesiredOwed);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==1 && w.Source[0].Mpo3.PendingValid && w.Source[0].Mpo3.PendingId==1007);
    displayed=0x20000;Vblank(&d);CHECK(mpo_id==1007 && !w.Source[0].DesiredOwed);

    /* 7. Negative control (WDDM 2.1): demotion still happens on format change, HsyncInterruptCompletion stays 0. */
    d.WddmLevel=0x2100ul;
    data.hAllocation=&desktopRgba;data.SegmentAddress.QuadPart=0x24000;plane.PresentId=1008;obsBefore=observed;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(!programmed_immediate && observed==obsBefore && w.Source[0].DesiredOwed);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==0 && w.Source[0].Mpo3.PendingValid && w.Source[0].Mpo3.PendingId==1008);
    displayed=0x24000;Vblank(&d);CHECK(mpo_id==1008 && !w.Source[0].DesiredOwed);

    /* Restore ARGB8888 at WDDM 2.9 before B1 retained-resume regressions. */
    d.WddmLevel=0x2900ul;
    data.hAllocation=&desktop;data.SegmentAddress.QuadPart=0x20000;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipOnNextVSync=1;plane.PresentId=1009;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    displayed=0x20000;Vblank(&d);CHECK(mpo_id==1009 && !w.Source[0].DesiredOwed);

    /* 8. B1 regression (PrimaryNeedsRestore=TRUE): a restore flip is not steady-state address-only, so FlipImmediate
     * demotes to VSync + HsyncInterruptCompletion with zero DcnImmediateObserve and zero E5 fault. */
    w.Source[0].PrimaryNeedsRestore=TRUE;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediate=1;
    data.hAllocation=&desktop;data.SegmentAddress.QuadPart=0x28000;plane.PresentId=1010;obsBefore=observed;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && !w.Faulting);
    CHECK(!programmed_immediate && observed==obsBefore && w.Source[0].DesiredOwed && !w.Source[0].PrimaryNeedsRestore);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==1 && w.Source[0].Mpo3.PendingValid && w.Source[0].Mpo3.PendingId==1010);
    displayed=0x28000;Vblank(&d);CHECK(mpo_id==1010 && !w.Source[0].DesiredOwed && !w.Source[0].Mpo3.PendingValid);

    /* 9. B1 regression (retained D3/D0 resume): Device->DcnPlaneFormat == BC250_PLANE_FORMAT_NONE while
     * wddm->Source[0].PrimaryPlaneFormat stays ARGB8888 and PrimaryNeedsRestore is FALSE. DcnFlipIsAddressOnly detects
     * hardware format divergence and demotes FlipImmediate to VSync + HsyncInterruptCompletion (zero E5 fault),
     * after which the next flip at ARGB8888 executes immediate. */
    d.DcnPlaneFormat=BC250_PLANE_FORMAT_NONE;
    data.hAllocation=&desktop;data.SegmentAddress.QuadPart=0x2C000;plane.PresentId=1011;obsBefore=observed;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && !w.Faulting);
    CHECK(!programmed_immediate && observed==obsBefore && w.Source[0].DesiredOwed);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==1 && w.Source[0].Mpo3.PendingValid && w.Source[0].Mpo3.PendingId==1011);
    CHECK(d.DcnPlaneFormat==BC250_PLANE_FORMAT_ARGB8888);
    displayed=0x2C000;Vblank(&d);CHECK(mpo_id==1011 && !w.Source[0].DesiredOwed && !w.Source[0].Mpo3.PendingValid);
    data.SegmentAddress.QuadPart=0x30000;plane.PresentId=1012;obsBefore=observed;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && !w.Faulting);
    CHECK(programmed_immediate && observed==obsBefore+1 && !w.Source[0].DesiredOwed);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==0 && w.Source[0].Mpo3.CurrentValid && !w.Source[0].Mpo3.PendingValid);
    displayed=0x30000;Vblank(&d);CHECK(mpo_id==1012);
}
/* Variable refresh. Windows sends an immediate flip of a full-screen program with Duration 0. The driver opens the
 * whole range for it, with and without tearing, and a flip on the next vertical blank closes the range again. A device
 * whose display IP has no proven variable refresh keeps the rate of the mode for every flip. */
static void VrrFrameTimes(int level)
{
    const int open=Bc250DcnCapsVrr(Bc250DcnCapsForPciId(0x13FE1002ul)) ? 1 : 0;
    BC250_WDDM w;BC250_DEVICE d;
    BC250_WDDM_OBJECT desktop;
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 set={0};
    DXGK_MULTIPLANE_OVERLAY_PLANE3 plane={0},*planes[1]={&plane};
    DXGK_PRIMARYCONTEXTDATA data={0},*contexts[1]={&data};

    Setup(&d,&w,level);
    Mpo3Desktop(&desktop);
    d.CommittedVrrRange.Protocol=BC250_VRR_PROTO_HDMI_FREESYNC;
    d.CommittedVrrRange.VTotalNominal=1100;d.CommittedVrrRange.VTotalMin=1100;d.CommittedVrrRange.VTotalMax=2291;
    d.CommittedVrrRange.MinDuration100Ns=100000;d.CommittedVrrRange.MaxDuration100Ns=208333;
    d.CommittedVrrRange.MinRefreshUhz=48000000;d.CommittedVrrRange.MaxRefreshUhz=100000000;
    d.CommittedVrrTiming.HActive=1920;d.CommittedVrrTiming.HBlank=160;d.CommittedVrrTiming.PixelClockKhz=228800;
    d.LastProgrammedVTotalMin=d.LastProgrammedVTotalMax=1100;d.CommittedVrrActive=1;
    vrr_state=99;programmed_vtotal_min=programmed_vtotal_max=0;
    plane.ContextCount=1;plane.ppContextData=contexts;Mpo3Attributes(&plane.PlaneAttributes);
    data.SegmentId=BC250_WDDM_SEGMENT_VRAM;data.hAllocation=&desktop;
    set.PlaneCount=1;set.ppPlanes=planes;

    /* 1. The desktop: a flip on the next vertical blank keeps the rate of the mode. */
    data.SegmentAddress.QuadPart=0x20000;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipOnNextVSync=1;plane.PresentId=2001;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(programmed_vtotal_min==0 && programmed_vtotal_max==0 && d.LastProgrammedVTotalMax==1100);
    CHECK(vrr_state==(open?(ULONG)BC250_VRR_STATE_INACTIVE:99u));
    displayed=0x20000;Vblank(&d);

    /* 2. The first immediate flip opens the range. It is written on a vertical blank, so that it cannot tear. */
    data.SegmentAddress.QuadPart=0x24000;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediate=1;plane.PresentId=2002;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(programmed_vtotal_min==(open?1100u:0u) && programmed_vtotal_max==(open?2291u:0u));
    CHECK(d.LastProgrammedVTotalMin==1100 && d.LastProgrammedVTotalMax==(open?2291:1100));
    CHECK(vrr_state==(open?(ULONG)BC250_VRR_STATE_ACTIVE_VARIABLE:99u));
    CHECK(programmed_immediate==(open?0:1) && plane.OutputFlags.HsyncInterruptCompletion==(open?1u:0u));
    displayed=0x24000;Vblank(&d);

    /* 3. The next immediate flips change only the address, and nothing writes the frame length again. */
    data.SegmentAddress.QuadPart=0x28000;plane.PresentId=2003;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(programmed_immediate && programmed_vtotal_min==0 && programmed_vtotal_max==0);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==0 && d.LastProgrammedVTotalMax==(open?2291:1100));
    displayed=0x28000;Vblank(&d);
    CHECK(w.Mpo3FrameTimes[0]==1 && w.Mpo3FrameTimes[1]==0 && w.Mpo3FrameTimes[2]==2 && w.Mpo3FrameTimeOwn==2);

    /* 4. A flip that may not tear (FlipImmediateNoTearing) keeps the range open. The hardware takes it on a vertical
     *    blank, which it ends early, so the program still sets the pace. */
    data.SegmentAddress.QuadPart=0x2A000;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediateNoTearing=1;plane.PresentId=2010;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(!programmed_immediate && programmed_vtotal_min==0 && programmed_vtotal_max==0);
    CHECK(plane.OutputFlags.HsyncInterruptCompletion==1 && d.LastProgrammedVTotalMax==(open?2291:1100));
    CHECK(vrr_state==(open?(ULONG)BC250_VRR_STATE_ACTIVE_VARIABLE:99u));
    CHECK(w.Source[0].DesiredOwed);displayed=0x2A000;Vblank(&d);CHECK(!w.Source[0].DesiredOwed && mpo_id==2010);

    /* 5. An immediate request without a new surface keeps the surface and the open range. */
    plane.ContextCount=0;plane.PresentId=2011;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && w.Mpo3Kept==1);
    CHECK(d.LastProgrammedVTotalMax==(open?2291:1100) && vrr_state==(open?(ULONG)BC250_VRR_STATE_ACTIVE_VARIABLE:99u));
    plane.ContextCount=1;
    CHECK(w.Mpo3FrameTimes[0]==1 && w.Mpo3FrameTimes[2]==4 && w.Mpo3FrameTimeOwn==4);

    /* 6. A frame time that Windows does give wins over the rule: 60 Hz is a fixed frame length. */
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediate=1;
    set.Duration=166667;data.SegmentAddress.QuadPart=0x2C000;plane.PresentId=2012;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(vrr_state==(open?(ULONG)BC250_VRR_STATE_ACTIVE_FIXED:99u));
    CHECK(programmed_vtotal_min==programmed_vtotal_max && programmed_vtotal_min==(open?1834u:0u));
    displayed=0x2C000;Vblank(&d);set.Duration=0;
    CHECK(w.Mpo3FrameTimes[1]==1 && w.Mpo3FrameTimeLast==166667 && w.Mpo3FrameTimeOwn==4);

    /* 7. The desktop is back: the rate of the mode is back with its first flip. */
    data.SegmentAddress.QuadPart=0x20000;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipOnNextVSync=1;plane.PresentId=2013;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(programmed_vtotal_min==(open?1100u:0u) && programmed_vtotal_max==(open?1100u:0u));
    CHECK(d.LastProgrammedVTotalMax==1100 && vrr_state==(open?(ULONG)BC250_VRR_STATE_INACTIVE:99u));
    displayed=0x20000;Vblank(&d);

    /* 8. A flip that may not tear opens the range too, when it is the first one of its program. */
    data.SegmentAddress.QuadPart=0x22000;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediateNoTearing=1;plane.PresentId=2014;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && !programmed_immediate);
    CHECK(programmed_vtotal_min==(open?1100u:0u) && programmed_vtotal_max==(open?2291u:0u));
    CHECK(vrr_state==(open?(ULONG)BC250_VRR_STATE_ACTIVE_VARIABLE:99u));
    displayed=0x22000;Vblank(&d);

    /* 9. The program leaves the screen: the disable of the plane brings the rate of the mode back. */
    plane.InputFlags.Value=0;plane.InputFlags.FlipOnNextVSync=1;plane.ContextCount=0;plane.PresentId=2015;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && w.Mpo3Kept==2);
    CHECK(d.LastProgrammedVTotalMax==1100 && vrr_state==(open?(ULONG)BC250_VRR_STATE_INACTIVE:99u));
    plane.ContextCount=1;Vblank(&d);

    /* 10. A monitor or a mode without variable refresh: an immediate flip stays immediate and writes no length. */
    d.CommittedVrrActive=0;vrr_state=99;
    data.SegmentAddress.QuadPart=0x24000;
    plane.InputFlags.Value=0;plane.InputFlags.Enabled=1;plane.InputFlags.FlipImmediate=1;plane.PresentId=2016;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
    CHECK(programmed_immediate && programmed_vtotal_min==0 && programmed_vtotal_max==0 && vrr_state==99);
    CHECK(d.LastProgrammedVTotalMax==1100);

    /* 11. The counts are the requests that the driver took. A refused one shows nothing, and after STATUS_RETRY Windows
     *     sends the same request again. The three kinds of a request: a flip, a kept surface, and no plane at all. */
    {
        ULONG generation;
        const LONG mode=w.Mpo3FrameTimes[0],fixed=w.Mpo3FrameTimes[1],range=w.Mpo3FrameTimes[2];
        const LONG own=w.Mpo3FrameTimeOwn,late=w.Mpo3NoTearing;
        plane.InputFlags.FlipImmediateNoTearing=1;plane.PresentId=2017;data.SegmentAddress.QuadPart=0x2E000;
        CHECK(Begin(&d,&generation));
        CHECK(Flip3(&d,&set)==STATUS_RETRY);
        plane.ContextCount=0;CHECK(Flip3(&d,&set)==STATUS_RETRY);plane.ContextCount=1;
        set.PlaneCount=0;CHECK(Flip3(&d,&set)==STATUS_RETRY);set.PlaneCount=1;
        CHECK(End(&d,generation,FALSE)==STATUS_SUCCESS);
        hardware_result=STATUS_ACCESS_DENIED;CHECK(Flip3(&d,&set)==STATUS_ACCESS_DENIED);hardware_result=STATUS_SUCCESS;
        CHECK(w.Mpo3FrameTimes[0]==mode && w.Mpo3FrameTimes[1]==fixed && w.Mpo3FrameTimes[2]==range);
        CHECK(w.Mpo3FrameTimeOwn==own && w.Mpo3NoTearing==late);
        CHECK(Flip3(&d,&set)==STATUS_SUCCESS);
        CHECK(w.Mpo3FrameTimes[2]==range+1 && w.Mpo3FrameTimeOwn==own+1 && w.Mpo3NoTearing==late+1);
        displayed=0x2E000;Vblank(&d);
        set.PlaneCount=0;CHECK(Flip3(&d,&set)==STATUS_SUCCESS && w.Mpo3FrameTimes[0]==mode+1);
    }
}
/* BD-223 Part S: single-plane scaled MPO3 follows DirectFlip handshake, desktop compositor route admission
 * (Bc250DesktopMpoAdmitted), the display IP table state (NONE/WITNESS/PROVEN), and WDDM level (0 at 2.0 where
 * release has no MPO DDIs, CHECK 0x1 at 2.1, CHECK | STRETCH_CAPS 0x9 at >= 2.2). PROVEN enables by default in
 * both flavours (lab RawSet overrides); WITNESS stays 0 by default in both flavours and admits explicit
 * LabScaledPlane opt-in in lab only; NONE and MPO-inert desktop routes stay 0 everywhere (even with LabScaledPlane). */
static void ScaledPlaneStart(void)
{
    static const ULONG raw[]={0u,1u,5u,8u,9u,15u,16u,31u,~0ul};
    static const struct { ULONG Level, Expected; } levels[]={
        {0x2000ul, 0ul},
        {0x2100ul, BC250_WDDM_SCALED_PLANE_CHECK},
        {0x2200ul, BC250_WDDM_SCALED_PLANE_RELEASE},
        {0x2900ul, BC250_WDDM_SCALED_PLANE_RELEASE},
    };
    unsigned i, j;
    for(j=0;j<sizeof(levels)/sizeof(levels[0]);j++) {
        const ULONG lvl=levels[j].Level, want=levels[j].Expected;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        {
            const unsigned flags[]={0x42u,0x6bu,0x42u,0x6bu};
            unsigned n;
            composeWindows=TRUE;
            for(i=0;i<sizeof(raw)/sizeof(raw[0]);i++) {
                CHECK(!WddmScaledPlaneStart(raw[i],TRUE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl));
                CHECK(!WddmScaledPlaneStart(raw[i],TRUE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_WITNESS,lvl));
            }
            CHECK(!WddmScaledPlaneStart(0,FALSE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl));
            for(n=0;n<sizeof(flags)/sizeof(flags[0]);n++) {
                CHECK(bc250_scanout_window_flags(flags[n],0,0)==flags[n]);
                CHECK(bc250_scanout_window_flags(flags[n],1,0)==0xc2u);
                CHECK(bc250_scanout_window_flags(flags[n],1,1)==0x42u);
            }
            CHECK(bc250_scanout_window_flags(0x3bu,1,0)==0x02u);
            composeWindows=FALSE;
        }
#endif
        CHECK(WddmScaledPlaneReleaseDefault(lvl)==want);
        for(i=0;i<sizeof(raw)/sizeof(raw[0]);i++) {
            /* No handshake, MPO-inert desktop route, or IP state NONE: always 0 (even when LabScaledPlane is set). */
            CHECK(WddmScaledPlaneStart(raw[i],FALSE,FALSE,TRUE,BC250_DCN_SCALED_PLANE0_NONE,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,FALSE,TRUE,BC250_DCN_SCALED_PLANE0_NONE,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],FALSE,FALSE,TRUE,BC250_DCN_SCALED_PLANE0_WITNESS,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,FALSE,TRUE,BC250_DCN_SCALED_PLANE0_WITNESS,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],FALSE,FALSE,TRUE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,FALSE,TRUE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],FALSE,TRUE,FALSE,BC250_DCN_SCALED_PLANE0_NONE,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,TRUE,FALSE,BC250_DCN_SCALED_PLANE0_NONE,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],FALSE,TRUE,FALSE,BC250_DCN_SCALED_PLANE0_WITNESS,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,TRUE,FALSE,BC250_DCN_SCALED_PLANE0_WITNESS,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],FALSE,TRUE,FALSE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,TRUE,FALSE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],FALSE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_NONE,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_NONE,lvl)==0);
            /* WITNESS: default 0 in both flavours; lab admits explicit RawSet only when desktop route admits MPO. */
            CHECK(WddmScaledPlaneStart(raw[i],FALSE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_WITNESS,lvl)==0);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_WITNESS,lvl)==WddmScaledPlaneLatch(raw[i],TRUE));
            /* PROVEN: default = want, explicit RawSet overrides. */
            CHECK(WddmScaledPlaneStart(raw[i],FALSE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl)==want);
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl)==WddmScaledPlaneLatch(raw[i],TRUE));
#else
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_WITNESS,lvl)==0);
            CHECK(WddmScaledPlaneStart(raw[i],FALSE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl)==want);
            CHECK(WddmScaledPlaneStart(raw[i],TRUE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl)==want);
#endif
        }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        /* Explicit LabScaledPlane = 0 overrides PROVEN default to 0, while absent uses PROVEN default. */
        CHECK(WddmScaledPlaneStart(0u,FALSE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl)==want);
        CHECK(WddmScaledPlaneStart(0u,TRUE,TRUE,TRUE,BC250_DCN_SCALED_PLANE0_PROVEN,lvl)==0u);
#endif
    }
    /* End-to-end desktop route policy -> WddmScaledPlaneStart -> DRIVERCAPS / trailer / immediate flip caps. */
    {
        static const struct {
            int GpuDesktop;
            int KillRead; ULONG KillVal;
            int DxvkRead; ULONG DxvkVal;
            BOOLEAN ExpectAdmit;
        } cases[] = {
            /* Absent DwmUseDxvk + absent DwmForceCpu on GPU desktop -> MPO admitted (DXVK WDDM 2.9 default). */
            {1, BC250_KILL_SWITCH_READ_ABSENT, 0u, BC250_KILL_SWITCH_READ_ABSENT, 0u, TRUE},
            /* Explicit DwmUseDxvk = 1 + DwmForceCpu = 0 -> MPO admitted. */
            {1, BC250_KILL_SWITCH_READ_VALUE, 0u, BC250_KILL_SWITCH_READ_VALUE, 1u, TRUE},
            /* Explicit DwmUseDxvk = 2 (any non-zero DWORD) -> MPO admitted. */
            {1, BC250_KILL_SWITCH_READ_VALUE, 0u, BC250_KILL_SWITCH_READ_VALUE, 2u, TRUE},
            /* DwmUseDxvk = 0 (legacy WDDM 1.3 Zink opt-out) -> MPO suppressed. */
            {1, BC250_KILL_SWITCH_READ_VALUE, 0u, BC250_KILL_SWITCH_READ_VALUE, 0u, FALSE},
            /* DwmUseDxvk wrong type/size -> fail safe to Zink, MPO suppressed. */
            {1, BC250_KILL_SWITCH_READ_ABSENT, 0u, BC250_KILL_SWITCH_READ_OTHER_TYPE, 1u, FALSE},
            /* DwmUseDxvk open/query failure -> fail safe, MPO suppressed. */
            {1, BC250_KILL_SWITCH_READ_ABSENT, 0u, BC250_KILL_SWITCH_READ_FAILED, 1u, FALSE},
            /* DwmForceCpu = 1 (CPU UMD route) -> MPO suppressed even when DwmUseDxvk = 1. */
            {1, BC250_KILL_SWITCH_READ_VALUE, 1u, BC250_KILL_SWITCH_READ_VALUE, 1u, FALSE},
            /* DwmForceCpu wrong type/size -> fail safe to CPU route, MPO suppressed. */
            {1, BC250_KILL_SWITCH_READ_OTHER_TYPE, 0u, BC250_KILL_SWITCH_READ_ABSENT, 0u, FALSE},
            /* KMD desktop interop switches off (CPU UMD route) -> MPO suppressed. */
            {0, BC250_KILL_SWITCH_READ_VALUE, 0u, BC250_KILL_SWITCH_READ_VALUE, 1u, FALSE},
        };
        for(i=0;i<sizeof(cases)/sizeof(cases[0]);i++) {
            const int kill=Bc250DesktopKillSwitch(cases[i].KillRead, cases[i].KillVal);
            const int dxvk=Bc250DesktopDxvkAdmitted(cases[i].DxvkRead, cases[i].DxvkVal);
            const BOOLEAN admit=Bc250DesktopMpoAdmitted(cases[i].GpuDesktop, kill, dxvk) ? TRUE : FALSE;
            const ULONG scaled=WddmScaledPlaneStart(BC250_WDDM_SCALED_PLANE_RELEASE, FALSE, TRUE, admit,
                                                    BC250_DCN_SCALED_PLANE0_PROVEN, 0x2900ul);
            const ULONG scaledLab=WddmScaledPlaneStart(BC250_WDDM_SCALED_PLANE_RELEASE, TRUE, TRUE, admit,
                                                       BC250_DCN_SCALED_PLANE0_PROVEN, 0x2900ul);
            const BOOLEAN supportMpo=(scaled & BC250_WDDM_SCALED_PLANE_CHECK) ? TRUE : FALSE;
            const BOOLEAN immMpo=WddmMpoImmediateFlipSupported(supportMpo, BC250_WDDM_FLIP_IMMEDIATE_MMIO, 0x2900ul);
            const unsigned int trailer=WddmMpoFlags(scaled, 0x2900ul);
            CHECK(admit==cases[i].ExpectAdmit);
            if (cases[i].ExpectAdmit) {
                CHECK(scaled==BC250_WDDM_SCALED_PLANE_RELEASE && scaledLab==BC250_WDDM_SCALED_PLANE_RELEASE);
                CHECK(supportMpo && immMpo && (trailer & BC250_SCANOUT_CAPS_MPO)!=0u);
            } else {
                CHECK(scaled==0ul && scaledLab==0ul);
                CHECK(!supportMpo && !immMpo && (trailer & BC250_SCANOUT_CAPS_MPO)==0u);
            }
        }
    }
}
/* BD-223: the planes clamp (WddmMpoFlags, extracted from wddm.c). Release never emits MPO_PLANE1 (MaxOverlayPlanes
 * is always 0 or 1). In the lab flavour, from level 2.2 the caps DDI answers MaxPlanes 1, so bit 2 asks 2 only on a
 * start below 2.2. */
static void MpoPlanesClamp(void)
{
    static const struct { ULONG Plane, Level; unsigned LabPlanes, RelPlanes; } cases[]={
        {0x5ul,0x2900ul,1u,1u},   /* bit 2 at the default level: clamped to 1 */
        {0x5ul,0x2200ul,1u,1u},   /* the first level with the caps DDI */
        {0x5ul,0x2100ul,2u,1u},   /* below 2.2: 2 in lab, never > 1 in release */
        {0x5ul,0x2000ul,2u,1u},
        {0x1ul,0x2900ul,1u,1u},   /* plane 0 alone */
        {0x1ul,0x2000ul,1u,1u},
        {0x9ul,0x2900ul,1u,1u},   /* release default: CHECK | STRETCH_CAPS */
        {0xDul,0x2900ul,1u,1u},   /* with STRETCH_CAPS too */
        {0x4ul,0x2000ul,0u,0u},   /* no CHECK bit: no multiplane overlay */
        {0x0ul,0x2900ul,0u,0u}};
    unsigned i;
    for(i=0;i<sizeof(cases)/sizeof(cases[0]);++i) {
        unsigned int flags=WddmMpoFlags(cases[i].Plane,cases[i].Level);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        CHECK(bc250_scanout_mpo_planes(flags)==cases[i].LabPlanes);
#else
        CHECK((flags & BC250_SCANOUT_CAPS_MPO_PLANE1)==0u);
        CHECK(bc250_scanout_mpo_planes(flags)==cases[i].RelPlanes);
#endif
    }
}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
/* BD-223 (T004): the step of WddmStart that stores ScaledPlane from the raw LabScaledPlane value (WddmScaledPlaneLatch,
 * extracted from wddm.c). An unknown bit goes, and nothing is stored without bit 0 or without the handshake. */
static void ScaledPlaneLatch(void)
{
    static const struct { ULONG Raw, On; } cases[]={
        {0x10ul,0x0ul},   /* an unknown bit alone: no CHECK bit after the mask */
        {0x1Ful,0xFul},   /* every bit: the unknown one goes, the four lab bits stay */
        {0x8ul,0x0ul},    /* STRETCH_CAPS without CHECK */
        {0x9ul,0x9ul},    /* STRETCH_CAPS with CHECK */
        {0x1ul,0x1ul},
        {0x0ul,0x0ul}};
    unsigned i;
    for(i=0;i<sizeof(cases)/sizeof(cases[0]);++i){
        CHECK(WddmScaledPlaneLatch(cases[i].Raw,TRUE)==cases[i].On);
        CHECK(WddmScaledPlaneLatch(cases[i].Raw,FALSE)==0);   /* a closed handshake closes the plane */
    }
}
#endif
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
/* BD-223 Part Y, lab flavour: WddmMpo3GroupDescribe, the translation of two WDDM planes and their storage snapshots
 * into the planner's description. Every format and colour space that it takes, and every refusal. */
static void GroupStorage(BC250_MPO_STORAGE *s,ULONG format)
{
    memset(s,0,sizeof(*s));
    s->Surface=(BC250_WDDM_ALLOCATION_PRIVATE){BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,1366,768,5632,format,5632ull*768};
}
static void GroupNv12(BC250_MPO_STORAGE *s)
{
    memset(s,0,sizeof(*s));
    s->Nv12.Surface=(BC250_WDDM_ALLOCATION_PRIVATE){BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,BC250_WDDM_NV12_VERSION,1280,720,
        1280,BC250_NV12_D3DDDI_FORMAT,1382400};
    s->Nv12.ChromaPitch=1280;s->Nv12.Layout=BC250_WDDM_NV12_LINEAR;s->Nv12.ChromaOffset=921600;s->Nv12.Alignment=256;
    s->Surface=s->Nv12.Surface;
}
static void Mpo3GroupDescribe(void)
{
    static const struct { UINT space; unsigned color; } spaces[]={
        {D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601,BC250_INPUT_601_LIMITED},
        {D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601,BC250_INPUT_601_FULL},
        {D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,BC250_INPUT_709_LIMITED},
        {D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709,BC250_INPUT_709_FULL}};
    static const struct { ULONG format; unsigned planner; } rgb[]={
        {D3DDDIFMT_A8R8G8B8,BC250_LINEAR_BGRA8},{D3DDDIFMT_X8R8G8B8,BC250_LINEAR_BGRX8},{D3DDDIFMT_A8B8G8R8,BC250_LINEAR_RGBA8}};
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 c;
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 p,q,*pp[2];
    DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION post;
    BC250_MPO_STORAGE s[2];
    BC250_OVERLAY_DESCRIPTION g;
    unsigned i;

    Setup(&d,&w,0);
    memset(&c,0,sizeof(c));memset(&p,0,sizeof(p));memset(&q,0,sizeof(q));memset(&post,0,sizeof(post));
    pp[0]=&p;pp[1]=&q;c.PlaneCount=2;c.ppPlanes=pp;
    Mpo3Attributes(&p.PlaneAttributes);p.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR;
    q=p;q.LayerIndex=1;q.PlaneAttributes.ColorSpaceType=D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    q.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_HIGH;
    q.PlaneAttributes.SrcRect.right=1280;q.PlaneAttributes.SrcRect.bottom=720;
    GroupStorage(&s[0],D3DDDIFMT_A8R8G8B8);GroupNv12(&s[1]);
    /* The RGB plane 0 and the NV12 plane of the YUV overlay: every field the planner reads. */
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_SUCCESS && g.Count==2 && !g.PostCompositionChanged);
    CHECK(g.Plane[0].Format==BC250_LINEAR_BGRA8 && g.Plane[0].Color==BC250_INPUT_RGB_FULL && g.Plane[0].LayerIndex==0 &&
          g.Plane[0].Filter==BC250_OVERLAY_FILTER_AMD && !g.Plane[0].UnsupportedFlags && g.Plane[0].Width==1366 &&
          g.Plane[0].PitchBytes==5632 && g.Plane[0].AllocationBytes==5632ull*768 && !g.Plane[0].ChromaPitchBytes &&
          g.Plane[0].Destination.Right==1366 && g.Plane[0].Clip.Bottom==768);
    CHECK(g.Plane[1].Format==BC250_CNVC_NV12 && g.Plane[1].Color==BC250_INPUT_709_LIMITED && g.Plane[1].LayerIndex==1 &&
          !g.Plane[1].UnsupportedFlags && g.Plane[1].Width==1280 && g.Plane[1].Height==720 && g.Plane[1].PitchBytes==1280 &&
          g.Plane[1].ChromaPitchBytes==1280 && g.Plane[1].ChromaOffset==921600 && g.Plane[1].SurfaceOffset==0 &&
          g.Plane[1].Source.Right==1280 && g.Plane[1].Source.Bottom==720);
    for (i=0;i<sizeof(spaces)/sizeof(spaces[0]);i++) {
        q.PlaneAttributes.ColorSpaceType=spaces[i].space;
        CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_SUCCESS && g.Plane[1].Color==spaces[i].color);
    }
    for (i=0;i<sizeof(rgb)/sizeof(rgb[0]);i++) {
        GroupStorage(&s[0],rgb[i].format);
        CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_SUCCESS && g.Plane[0].Format==rgb[i].planner);
    }
    /* Refusals: the description is all zero after each. */
    q.PlaneAttributes.ColorSpaceType=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_NOT_SUPPORTED && !g.Count && !g.Plane[0].Format);
    q.PlaneAttributes.ColorSpaceType=D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    p.PlaneAttributes.ColorSpaceType=D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_NOT_SUPPORTED && !g.Count);
    p.PlaneAttributes.ColorSpaceType=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    GroupStorage(&s[0],D3DDDIFMT_A2B10G10R10);
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_NOT_SUPPORTED && !g.Count);
    GroupStorage(&s[0],D3DDDIFMT_A8R8G8B8);
    /* NV12 is taken only from a KMD allocation with the v2 record: a UMD one or a v1 record is no planar plane. */
    s[1].UmdAlloc=1;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_NOT_SUPPORTED && !g.Count);
    s[1].UmdAlloc=0;s[1].Nv12.Surface.Version=1;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_NOT_SUPPORTED && !g.Count);
    GroupNv12(&s[1]);
    q.VidPnSourceId=1;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_INVALID_PARAMETER && !g.Count);
    q.VidPnSourceId=0;c.PlaneCount=1;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_INVALID_PARAMETER && !g.Count);
    c.PlaneCount=2;
    /* A WDDM attribute that the planner refuses is an exclusion, not a status. */
    q.PlaneAttributes.Flags.VerticalFlip=1;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_SUCCESS && g.Plane[1].UnsupportedFlags && !g.Plane[0].UnsupportedFlags);
    q.PlaneAttributes.Flags.Value=0;q.PlaneAttributes.Blend.AlphaBlend=1;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_SUCCESS && g.Plane[1].UnsupportedFlags);
    q.PlaneAttributes.Blend.Value=0;q.PlaneAttributes.Rotation=D3DDDI_ROTATION_IDENTITY+1u;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_SUCCESS && g.Plane[1].UnsupportedFlags);
    q.PlaneAttributes.Rotation=D3DDDI_ROTATION_IDENTITY;q.PlaneAttributes.StretchQuality=0;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_SUCCESS && g.Plane[1].UnsupportedFlags);
    q.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_HIGH;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_SUCCESS && !g.Plane[1].UnsupportedFlags);
    /* A post-composition of the whole mode is no change; a mirrored one is. */
    post.Rotation=D3DDDI_ROTATION_IDENTITY;post.SrcRect=post.DstRect=p.PlaneAttributes.DstRect;
    CHECK(WddmMpo3GroupDescribe(&d,&c,&post,s,&g)==STATUS_SUCCESS && !g.PostCompositionChanged);
    post.Flags.Value=2;
    CHECK(WddmMpo3GroupDescribe(&d,&c,&post,s,&g)==STATUS_SUCCESS && g.PostCompositionChanged);
    /* SourceCount 2: matching planes on source 1 are described with SourceId/SourceCount; mismatched or out-of-range
     * plane sources fail closed with STATUS_INVALID_PARAMETER. */
    w.SourceCount=2u;
    p.VidPnSourceId=1;q.VidPnSourceId=1;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_SUCCESS && g.Count==2 && g.SourceId==1 && g.SourceCount==2);
    p.VidPnSourceId=0;q.VidPnSourceId=1;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_INVALID_PARAMETER && !g.Count);
    p.VidPnSourceId=1;q.VidPnSourceId=0;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_INVALID_PARAMETER && !g.Count);
    p.VidPnSourceId=2;q.VidPnSourceId=2;
    CHECK(WddmMpo3GroupDescribe(&d,&c,NULL,s,&g)==STATUS_INVALID_PARAMETER && !g.Count);
}
#endif
/* Multi-source MPO policy: caps, post-composition caps, full-size Check3/MPO3 flip on active secondary source,
 * post-composition matching by plane source id, OTG route readiness on secondary sources, and scaled Check3/MPO3
 * flip gated to source 0 until Step 9. */
static void MpoMultiSourcePolicy(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_GETMULTIPLANEOVERLAYCAPS mc;
    DXGKARG_GETPOSTCOMPOSITIONCAPS pc;
    DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 ck;
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 p,*pp[1];
    DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION_WITH_SOURCE post0,post1,*posts[2];
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 set;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 p3,*pp3[1];
    DXGK_PRIMARYCONTEXTDATA ctx,*pctx[1];
    BC250_WDDM_OBJECT desktop,game;

    Setup(&d,&w,0);
    w.SourceCount=2u;
    w.Source[1].PrimaryPitch=5632;w.Source[1].PrimaryBytes=5632ull*768;
    w.Source[1].PrimaryPlaneFormat=BC250_PLANE_FORMAT_ARGB8888;
    w.Source[1].PrimaryAddress.QuadPart=0x1000;w.Source[1].PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    Mpo3Desktop(&desktop);
    memset(&game,0,sizeof(game));game.Magic=BC250_WDDM_MAGIC_ALLOCATION;game.Serial=0x7301;
    game.UmdAlloc=1;game.ScanoutRequested=1;game.Scannable=1;game.ScanoutWidth=1280;game.ScanoutHeight=720;
    game.ScanoutPitch=5120;game.ScanoutFormat=D3DDDIFMT_A8R8G8B8;game.UmdBytes=5120ull*720;

    /* MPO caps and post-composition caps admit active source 1 and refuse out-of-range source 2.
     * Stretch caps stay gated to source 0 even when BC250_WDDM_SCALED_PLANE_STRETCH_CAPS is enabled. */
    w.ScaledPlane=BC250_WDDM_SCALED_PLANE_CHECK|BC250_WDDM_SCALED_PLANE_STRETCH_CAPS;
    memset(&mc,0,sizeof(mc));mc.VidPnSourceId=0;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&mc)==STATUS_SUCCESS && mc.MaxPlanes==1 && mc.MaxRGBPlanes==1 &&
          mc.OverlayCaps.StretchRGB==1 && mc.OverlayCaps.BilinearFilter==1 && mc.OverlayCaps.HighFilter==1 &&
          mc.MaxStretchFactor==16.0f && mc.MaxShrinkFactor==4.0f);
    memset(&mc,0,sizeof(mc));mc.VidPnSourceId=1;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&mc)==STATUS_SUCCESS && mc.MaxPlanes==1 && mc.MaxRGBPlanes==1 &&
          mc.OverlayCaps.StretchRGB==0 && mc.OverlayCaps.BilinearFilter==0 && mc.OverlayCaps.HighFilter==0 &&
          mc.MaxStretchFactor==1.0f && mc.MaxShrinkFactor==1.0f);
    mc.VidPnSourceId=2;
    CHECK(Bc250WddmGetMultiplaneOverlayCaps(&d,&mc)==STATUS_INVALID_PARAMETER);
    w.ScaledPlane=0;
    memset(&pc,0,sizeof(pc));pc.VidPnSourceId=1;
    CHECK(Bc250WddmGetPostCompositionCaps(&d,&pc)==STATUS_SUCCESS && pc.MaxStretchFactor==1.0f && pc.MaxShrinkFactor==1.0f);
    pc.VidPnSourceId=2;
    CHECK(Bc250WddmGetPostCompositionCaps(&d,&pc)==STATUS_INVALID_PARAMETER);

    /* Full-size Check3 on source 1 requires a mapped running OTG route so no pending flip can hang. */
    memset(&ck,0,sizeof(ck));memset(&p,0,sizeof(p));
    pp[0]=&p;ck.PlaneCount=1;ck.ppPlanes=pp;
    p.hAllocation=&desktop;p.VidPnSourceId=1;Mpo3Attributes(&p.PlaneAttributes);
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&ck)==STATUS_SUCCESS && !ck.Supported &&
          w.Mpo3Checks[BC250_MPO3_SOURCE]==1);
    Bc250OtgBind(d.Otg,&d.OtgActiveMask,1u,BC250_CHILD_UID+1u,1u);
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&ck)==STATUS_SUCCESS && ck.Supported);
    /* Stopped OTG on source 1 refuses admission again. */
    Bc250OtgSetRunning(d.Otg,1u,FALSE);
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&ck)==STATUS_SUCCESS && !ck.Supported);
    Bc250OtgSetRunning(d.Otg,1u,TRUE);
    /* Out-of-range source 2 is refused. */
    p.VidPnSourceId=2;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&ck)==STATUS_SUCCESS && !ck.Supported);
    p.VidPnSourceId=1;

    /* Post-composition is matched against the plane's own source id, not hardcoded source 0. */
    memset(&post0,0,sizeof(post0));memset(&post1,0,sizeof(post1));
    post0.VidPnSourceId=0;post0.PostComposition.Rotation=D3DDDI_ROTATION_IDENTITY;
    post0.PostComposition.SrcRect=post0.PostComposition.DstRect=p.PlaneAttributes.DstRect;
    post0.PostComposition.Flags.Value=2;
    post1.VidPnSourceId=1;post1.PostComposition.Rotation=D3DDDI_ROTATION_IDENTITY;
    post1.PostComposition.SrcRect=post1.PostComposition.DstRect=p.PlaneAttributes.DstRect;
    post1.PostComposition.Flags.Value=0;
    posts[0]=&post0;posts[1]=&post1;
    ck.PostCompositionCount=2;ck.ppPostComposition=posts;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&ck)==STATUS_SUCCESS && ck.Supported);
    post0.PostComposition.Flags.Value=0;post1.PostComposition.Flags.Value=2;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&ck)==STATUS_SUCCESS && !ck.Supported &&
          w.Mpo3Checks[BC250_MPO3_POST]==1);
    ck.PostCompositionCount=0;ck.ppPostComposition=NULL;

    /* Scaled Check3 stays gated to source 0 (source 1 refused with 0 DML calls; source 0 admitted). */
    w.ScaledPlane=BC250_WDDM_SCALED_PLANE_CHECK;
    dml_verdict=BC250_PLANE_OK;dml_calls=0;dml_approved=0;mode_stamp=1;
    p.hAllocation=&game;p.VidPnSourceId=1;
    p.PlaneAttributes.SrcRect.right=1280;p.PlaneAttributes.SrcRect.bottom=720;
    p.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&ck)==STATUS_SUCCESS && !ck.Supported && dml_calls==0);
    p.VidPnSourceId=0;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&ck)==STATUS_SUCCESS && ck.Supported && dml_calls==1);

    /* Full-size MPO3 flip on source 1 records BC250_MPO3_OK and programs source 1 cleanly; scaled MPO3 flip
     * on source 1 cannot borrow source 0's scaler approval. */
    memset(&set,0,sizeof(set));memset(&p3,0,sizeof(p3));memset(&ctx,0,sizeof(ctx));
    pp3[0]=&p3;pctx[0]=&ctx;
    ctx.hAllocation=&desktop;ctx.SegmentId=BC250_WDDM_SEGMENT_VRAM;ctx.SegmentAddress.QuadPart=0x20000;
    p3.LayerIndex=0;p3.PresentId=301;p3.InputFlags.Enabled=1;p3.InputFlags.FlipOnNextVSync=1;
    p3.ContextCount=1;p3.ppContextData=pctx;Mpo3Attributes(&p3.PlaneAttributes);
    set.VidPnSourceId=1;set.PlaneCount=1;set.ppPlanes=pp3;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && w.Mpo3FlipVerdicts[BC250_MPO3_OK]==1 &&
          w.Mpo3FlipVerdicts[BC250_MPO3_SOURCE]==0 &&
          w.Source[1].PrimaryAddress.QuadPart==0x20000 && w.Source[1].Mpo3.PendingValid &&
          w.Source[1].Mpo3.PendingId==301);
    ctx.hAllocation=&game;ctx.SegmentAddress.QuadPart=0x28000;
    p3.PresentId=302;p3.PlaneAttributes=p.PlaneAttributes;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && shaped_writes==0 && w.Mpo3SetsScaled==0);
    set.VidPnSourceId=2;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER);

    /* HDR10 plane admission and static HDR metadata updates are gated to source 0 (target 0's active HDR10 state
     * must not admit HDR10 planes on secondary sources or be mutated/cleared by secondary-source flips). */
    {
        BC250_DCN_CAPS hdrCaps=*d.DcnCaps;
        D3DDDI_HDR_METADATA_HDR10 meta0,meta1;
        DXGK_HDR_METADATA hdr0,hdr1,hdrNone;
        hdrCaps.Hdr10=BC250_DCN_FEAT_PROVEN;
        d.DcnCaps=&hdrCaps;
        d.CommittedHdr10=1;
        p.hAllocation=&desktop;Mpo3Attributes(&p.PlaneAttributes);
        p.PlaneAttributes.ColorSpaceType=BC250_MPO3_COLOR_HDR10;
        p.VidPnSourceId=0;
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&ck)==STATUS_SUCCESS && ck.Supported);
        p.VidPnSourceId=1;
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&ck)==STATUS_SUCCESS && !ck.Supported &&
              w.Mpo3Checks[BC250_MPO3_COLOR]==1);
        memset(&meta0,0,sizeof(meta0));meta0.MaxMasteringLuminance=1000u;meta0.MaxContentLightLevel=400u;
        memset(&meta1,0,sizeof(meta1));meta1.MaxMasteringLuminance=4000u;meta1.MaxContentLightLevel=900u;
        hdr0.Type=D3DDDI_HDR_METADATA_TYPE_HDR10;hdr0.Size=sizeof(meta0);hdr0.pMetaData=&meta0;
        hdr1.Type=D3DDDI_HDR_METADATA_TYPE_HDR10;hdr1.Size=sizeof(meta1);hdr1.pMetaData=&meta1;
        hdrNone.Type=D3DDDI_HDR_METADATA_TYPE_NONE;hdrNone.Size=0;hdrNone.pMetaData=NULL;
        /* Source 0 flip installs target 0's active HDR10 metadata. */
        ctx.hAllocation=&desktop;ctx.SegmentAddress.QuadPart=0x22000;
        Mpo3Attributes(&p3.PlaneAttributes);p3.PlaneAttributes.ColorSpaceType=BC250_MPO3_COLOR_HDR10;
        p3.InputFlags.Enabled=1;p3.PresentId=303;
        set.VidPnSourceId=0;set.PlaneCount=1;set.ppPlanes=pp3;set.pHDRMetaData=&hdr0;
        CHECK(Flip3(&d,&set)==STATUS_SUCCESS && hdr_meta_calls==1 && hdr_meta_active &&
              hdr_meta_last.MaxMasteringLuminance==1000u && hdr_meta_last.MaxContentLightLevel==400u);
        /* Secondary-source flip with HDR10 metadata or HDR_METADATA_TYPE_NONE (normal and keep/empty) leaves target 0 untouched. */
        p3.PlaneAttributes.ColorSpaceType=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        ctx.SegmentAddress.QuadPart=0x24000;p3.PresentId=304;
        set.VidPnSourceId=1;set.pHDRMetaData=&hdr1;
        CHECK(Flip3(&d,&set)==STATUS_SUCCESS && hdr_meta_calls==1 && hdr_meta_active &&
              hdr_meta_last.MaxMasteringLuminance==1000u);
        ctx.SegmentAddress.QuadPart=0x26000;p3.PresentId=305;
        set.pHDRMetaData=&hdrNone;
        CHECK(Flip3(&d,&set)==STATUS_SUCCESS && hdr_meta_calls==1 && hdr_meta_active &&
              hdr_meta_last.MaxMasteringLuminance==1000u);
        p3.InputFlags.Enabled=0;p3.PresentId=306;
        CHECK(Flip3(&d,&set)==STATUS_SUCCESS && hdr_meta_calls==1 && hdr_meta_active &&
              hdr_meta_last.MaxMasteringLuminance==1000u);
        set.PlaneCount=0;set.ppPlanes=NULL;
        CHECK(Flip3(&d,&set)==STATUS_SUCCESS && hdr_meta_calls==1 && hdr_meta_active &&
              hdr_meta_last.MaxMasteringLuminance==1000u);
        d.DcnCaps=Bc250DcnCapsForPciId(d.PciId);
        d.CommittedHdr10=0;
    }

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    /* Lab MPO2 path (Check2 / SetAddress2) on secondary sources: unmapped refused, mapped identity admitted,
     * scaled refused with 0 DML calls and 0 shaped writes. */
    {
        DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT2 ck2;
        DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE p2s;
        DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY2 set2;
        DXGK_MULTIPLANE_OVERLAY_PLANE2 pl2;
        Setup(&d,&w,0);
        w.SourceCount=2u;
        w.ScaledPlane=BC250_WDDM_SCALED_PLANE_CHECK;
        w.Source[1].PrimaryPitch=5632;w.Source[1].PrimaryBytes=5632ull*768;
        w.Source[1].PrimaryPlaneFormat=BC250_PLANE_FORMAT_ARGB8888;
        w.Source[1].PrimaryAddress.QuadPart=0x1000;w.Source[1].PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
        memset(&ck2,0,sizeof(ck2));memset(&p2s,0,sizeof(p2s));
        ck2.PlaneCount=1;ck2.pPlanes=&p2s;
        p2s.hAllocation=&desktop;p2s.VidPnSourceId=1;p2s.LayerIndex=0;
        p2s.PlaneAttributes.SrcRect=(RECT){0,0,1366,768};
        p2s.PlaneAttributes.DstRect=(RECT){0,0,1366,768};
        p2s.PlaneAttributes.ClipRect=(RECT){0,0,1366,768};
        p2s.PlaneAttributes.Rotation=D3DDDI_ROTATION_IDENTITY;
        p2s.PlaneAttributes.VideoFrameFormat=DXGK_MULTIPLANE_OVERLAY_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        p2s.PlaneAttributes.ColorSpaceType=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        p2s.PlaneAttributes.StereoFormat=DXGK_MULTIPLANE_OVERLAY_STEREO_FORMAT_MONO;
        p2s.PlaneAttributes.StereoFlipMode=DXGK_MULTIPLANE_OVERLAY_STEREO_FLIP_NONE;
        p2s.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR;
        dml_verdict=BC250_PLANE_OK;dml_calls=0;dml_approved=0;mode_stamp=1;
        /* Unmapped source 1 is refused by Check2 with 0 DML calls. */
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport2(&d,&ck2)==STATUS_SUCCESS && !ck2.Supported && dml_calls==0);
        /* Mapped running OTG on source 1 admits full-size identity Check2 and SetAddress2. */
        Bc250OtgBind(d.Otg,&d.OtgActiveMask,1u,BC250_CHILD_UID+1u,1u);
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport2(&d,&ck2)==STATUS_SUCCESS && ck2.Supported && dml_calls==0);
        Bc250OtgSetRunning(d.Otg,1u,FALSE);
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport2(&d,&ck2)==STATUS_SUCCESS && !ck2.Supported && dml_calls==0);
        Bc250OtgSetRunning(d.Otg,1u,TRUE);
        p2s.VidPnSourceId=2;
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport2(&d,&ck2)==STATUS_SUCCESS && !ck2.Supported && dml_calls==0);
        p2s.VidPnSourceId=1;

        memset(&set2,0,sizeof(set2));memset(&pl2,0,sizeof(pl2));
        set2.VidPnSourceId=1;set2.PlaneCount=1;set2.pPlanes=&pl2;set2.Flags.FlipOnNextVSync=1;
        pl2.LayerIndex=0;pl2.Enabled=TRUE;pl2.hAllocation=&desktop;
        pl2.AllocationSegment=BC250_WDDM_SEGMENT_VRAM;pl2.AllocationAddress.QuadPart=0x30000;
        pl2.PlaneAttributes=p2s.PlaneAttributes;
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay2(&d,&set2)==STATUS_SUCCESS &&
              w.Source[1].PrimaryAddress.QuadPart==0x30000 && shaped_writes==0);

        /* Scaled Check2 and SetAddress2 stay gated to source 0 (source 1 refused with 0 DML calls and 0 shaped writes). */
        p2s.hAllocation=&game;p2s.PlaneAttributes.SrcRect=(RECT){0,0,1280,720};
        p2s.VidPnSourceId=1;
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport2(&d,&ck2)==STATUS_SUCCESS && !ck2.Supported && dml_calls==0);
        p2s.VidPnSourceId=0;
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport2(&d,&ck2)==STATUS_SUCCESS && ck2.Supported && dml_calls==1);
        /* Even with source 0's scaler plan approved in DML, scaled SetAddress2 on source 1 is refused. */
        pl2.hAllocation=&game;pl2.AllocationAddress.QuadPart=0x38000;
        pl2.PlaneAttributes=p2s.PlaneAttributes;
        set2.VidPnSourceId=1;
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay2(&d,&set2)==STATUS_INVALID_PARAMETER &&
              shaped_writes==0 && w.PlaneSetsScaled==0);
        set2.VidPnSourceId=2;
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay2(&d,&set2)==STATUS_INVALID_PARAMETER);
    }
#endif
}
static void CommitBlankInteraction(int level)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS request={0};
    BC250_WDDM_OBJECT surf[2];
    ULONG generation=0;
    unsigned hw;
    memset(surf,0,sizeof(surf));
    surf[0].Magic=BC250_WDDM_MAGIC_ALLOCATION;surf[0].Serial=0x6001;surf[0].UmdAlloc=1;surf[0].ScanoutRequested=1;surf[0].Scannable=1;
    surf[0].ScanoutWidth=1366;surf[0].ScanoutHeight=768;surf[0].ScanoutPitch=5632;surf[0].UmdBytes=5632ull*768;
    surf[0].ScanoutFormat=D3DDDIFMT_A8B8G8R8;
    surf[1]=surf[0];surf[1].Serial=0x6002;
    request.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;
    /* Invalidate=TRUE End does not re-flip old primary and keeps CommitBlankPending=1 until an OS flip arrives. */
    Setup(&d,&w,level);
    request.hAllocation=&surf[0];request.PrimaryAddress.QuadPart=0x30000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    displayed=0x30000;Vblank(&d);
    CHECK(Begin(&d,&generation));
    d.CommitBlankPending=1;commit_blank_lifts=0;hw=hardware;
    CHECK(End(&d,generation,TRUE)==STATUS_SUCCESS);
    CHECK(hardware==hw && d.CommitBlankPending==1 && commit_blank_lifts==0);
    /* OS flip lifts CommitBlankPending cleanly inside L. */
    request.hAllocation=&surf[1];request.PrimaryAddress.QuadPart=0x40000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(d.CommitBlankPending==0 && commit_blank_lifts==1);
    displayed=0x40000;Vblank(&d);
    /* Internal restore flip in WddmWriterEndLocked (Invalidate=FALSE) must NEVER lift CommitBlankPending. */
    CHECK(Begin(&d,&generation));
    d.CommitBlankPending=1;commit_blank_lifts=0;hw=hardware;
    CHECK(End(&d,generation,FALSE)==STATUS_SUCCESS);
    CHECK(hardware==hw+1 && d.CommitBlankPending==1 && commit_blank_lifts==0);
    /* Next OS flip (even to the same address!) sees CommitBlankPending!=0 as changed and lifts it. */
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(d.CommitBlankPending==0 && commit_blank_lifts==1);
    /* Software flip path (!VidPnFlipEnabled) also lifts CommitBlankPending so the screen cannot stay black. */
    Setup(&d,&w,level);d.VidPnFlipEnabled=FALSE;d.CommitBlankPending=1;commit_blank_lifts=0;
    request.hAllocation=&surf[0];request.PrimaryAddress.QuadPart=0x30000;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(d.CommitBlankPending==0 && commit_blank_lifts==1);
    /* Phoenix Phase 1 publishes only to software. No primary went to the display engine. */
    Setup(&d,&w,level);
    d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_3_1_4;
    d.VidPnFlipEnabled=FALSE;d.CommitBlankPending=1;commit_blank_lifts=0;
    request.hAllocation=&surf[0];request.PrimaryAddress.QuadPart=0x30000;
    hw=hardware;
    CHECK(Flip(&d,&request)==STATUS_SUCCESS);
    CHECK(hardware==hw && d.CommitBlankPending==1 && commit_blank_lifts==0);
    /* WddmCommitBlankClear clears CommitBlankPending inside WddmSection at PASSIVE_LEVEL. */
    if(!level){
        unsigned before_syncs=syncs;
        d.CommitBlankPending=1;
        WddmCommitBlankClear(&d);
        CHECK(d.CommitBlankPending==0 && syncs==before_syncs+1);
        WddmCommitBlankClear(&d);
        CHECK(syncs==before_syncs+1);
    }
}
/* BD-439 & BD-412: owed next-VSync flips always drain even when VSyncEnabled is 0 (ControlInterrupt2 disable),
 * idle vblanks after retirement are suppressed, and WddmMpo3Notify populates GpuFrequency/GpuClockCounter via
 * DIRQL-safe SMUIO TSC on DCN 2.01 or QPC fallback when MMIO is absent or on another GPU. */
static void VSyncOwedFlipDrainAndGpuClock(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS req={0};
    DXGKARG_CONTROLINTERRUPT2 ctrl;
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 set;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 plane,*planes[1];
    DXGK_PRIMARYCONTEXTDATA ctx,*contexts[1];
    BC250_WDDM_OBJECT desktop;
    unsigned r0,d0,s0,m0,mmio0;
    LONGLONG q0;

    /* 1. Legacy next-VSync flip queued -> DISABLE_KEEP_PHASE -> latches & retires -> idle vblanks silent. */
    Setup(&d,&w,0);
    req.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;req.PrimaryAddress.QuadPart=0x20000;
    CHECK(Flip(&d,&req)==STATUS_SUCCESS && w.Source[0].DesiredOwed);
    ctrl.InterruptType=DXGK_INTERRUPT_CRTC_VSYNC;ctrl.CrtcVsyncState=DXGK_VSYNC_DISABLE_KEEP_PHASE;
    CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && !w.VSyncEnabled);
    /* Still pending latch: no spurious old-buffer report while VSync is disabled. */
    r0=reports;d0=dpcs;
    Vblank(&d);
    CHECK(reports==r0 && dpcs==d0 && w.Source[0].DesiredOwed && w.VSyncOwedWhileDisabled==0);
    /* Latches on next vblank: retires owed flip, increments VSyncOwedWhileDisabled, clears DesiredOwed. */
    displayed=0x20000;
    Vblank(&d);
    CHECK(reports==r0+1 && reported==0x20000 && dpcs==d0+1 && !w.Source[0].DesiredOwed && w.VSyncOwedWhileDisabled==1);
    /* Subsequent idle vblank with VSyncEnabled == 0: completely suppressed (no sync, no notify, no DPC). */
    s0=syncs;
    Vblank(&d);
    CHECK(reports==r0+1 && dpcs==d0+1 && syncs==s0 && w.VSyncOwedWhileDisabled==1);

    /* 2. Authoritative DIRQL check: WddmReport with VSyncEnabled == 0 and no owed flip suppresses inside L. */
    {
        DXGKARGCB_NOTIFY_INTERRUPT_DATA data={0};
        data.InterruptType=DXGK_INTERRUPT_CRTC_VSYNC;
        data.CrtcVsync.PhysicalAddress.QuadPart=0x20000;
        r0=reports;d0=dpcs;
        CHECK(!WddmReport(&d,&data,&w.Source[0],FALSE));
        CHECK(reports==r0 && dpcs==d0 && w.VSyncOwedWhileDisabled==1);
    }

    /* 3. Unprogrammed RetireOwed drains on DISABLE_NO_PHASE, then subsequent vblanks are silent. */
    w.Source[0].RetireOwed=TRUE;w.Source[0].RetireAddress.QuadPart=0x33000;
    ctrl.CrtcVsyncState=DXGK_VSYNC_DISABLE_NO_PHASE;
    CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && !w.VSyncEnabled);
    r0=reports;d0=dpcs;
    Vblank(&d);
    CHECK(reports==r0+1 && reported==0x33000 && dpcs==d0+1 && !w.Source[0].RetireOwed && w.OwedRetired==1 && w.VSyncOwedWhileDisabled==2);
    Vblank(&d);
    CHECK(reports==r0+1 && dpcs==d0+1 && w.VSyncOwedWhileDisabled==2);

    /* 4. MPO3 next-VSync flip queued -> DISABLE_NO_PHASE -> retires with PresentId + SMUIO GPU clock -> silent. */
    Setup(&d,&w,0);
    Mpo3Desktop(&desktop);
    memset(&set,0,sizeof(set));memset(&plane,0,sizeof(plane));memset(&ctx,0,sizeof(ctx));
    planes[0]=&plane;contexts[0]=&ctx;
    Mpo3Attributes(&plane.PlaneAttributes);
    ctx.hAllocation=&desktop;ctx.SegmentId=BC250_WDDM_SEGMENT_VRAM;ctx.SegmentAddress.QuadPart=0x44000;
    set.PlaneCount=1;set.ppPlanes=planes;
    plane.InputFlags.Enabled=1;plane.InputFlags.FlipOnNextVSync=1;plane.PresentId=777;
    plane.ContextCount=1;plane.ppContextData=contexts;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && w.Source[0].DesiredOwed && w.Source[0].Mpo3.PendingValid==1u);
    ctrl.InterruptType=DXGK_INTERRUPT_CRTC_VSYNC;ctrl.CrtcVsyncState=DXGK_VSYNC_DISABLE_NO_PHASE;
    CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && !w.VSyncEnabled);
    /* Still pending latch: silent while disabled. */
    m0=mpo_reports;d0=dpcs;
    Vblank(&d);
    CHECK(mpo_reports==m0 && dpcs==d0 && w.Source[0].Mpo3.PendingValid==1u);
    /* Latches: retires PresentId 777 with SMUIO golden TSC counter (0x12:0x3456789A at 100 MHz). */
    tsc_hi=0x00000012ul;tsc_lo=0x3456789Aul;tsc_fail=0;mmio0=tsc_mmio_reads;
    displayed=0x44000;
    Vblank(&d);
    CHECK(mpo_reports==m0+1 && mpo_id==777 && dpcs==d0+1 && !w.Source[0].DesiredOwed && !w.Source[0].Mpo3.PendingValid);
    CHECK(w.VSyncOwedWhileDisabled==1);
    CHECK(mpo_gpu_freq==100000000ull && mpo_gpu_counter==0x000000123456789Aull && tsc_mmio_reads>mmio0);
    /* Next idle vblank with VSync disabled: completely suppressed. */
    s0=syncs;
    Vblank(&d);
    CHECK(mpo_reports==m0+1 && dpcs==d0+1 && syncs==s0);

    /* 5. WddmMpo3Notify GPU clock fallbacks: MMIO absent, MMIO read failure, all-ones, and non-DCN-2.01 PCI ID. */
    ctrl.CrtcVsyncState=DXGK_VSYNC_ENABLE;
    CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && w.VSyncEnabled);
    /* 5a. MMIO absent -> QPC scaled to 100 MHz (10x of 10 MHz QPC), zero MMIO reads. */
    d.Mmio=NULL;mmio0=tsc_mmio_reads;q0=qpc;mpo_gpu_freq=0;mpo_gpu_counter=0;
    Vblank(&d);
    CHECK(tsc_mmio_reads==mmio0 && mpo_gpu_freq==100000000ull &&
          mpo_gpu_counter==GpuClockScale((ULONGLONG)qpc,10000000ull,100000000ull) && qpc>q0);
    /* 5b. Phoenix GC 11.0.1 without SMUIO base 1 -> ClockTsc.MmioValid == 0, zero MMIO reads, QPC fallback at 99.81 MHz. */
    d.Mmio=(volatile ULONG*)&d;d.PciId=0x15BF1002ul;d.DcnCaps=Bc250DcnCapsForPciId(d.PciId);d.Profile=&test_profile_gc1101;
    GpuClockResolveDesc(d.Profile->GcVersion,0u,1,0x80000ul,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_UPPER_Cyan_Skillfish,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_LOWER_Cyan_Skillfish,
                        0,0ul,&d.ClockTsc);
    mmio0=tsc_mmio_reads;mpo_gpu_freq=0;mpo_gpu_counter=0;
    Vblank(&d);
    CHECK(tsc_mmio_reads==mmio0 && mpo_gpu_freq==99810000ull &&
          mpo_gpu_counter==GpuClockScale((ULONGLONG)qpc,10000000ull,99810000ull));
    /* Phoenix GC 11.0.1 with latched SMUIO 13.0.6 base 1 -> reads Phoenix golden TSC at 99.81 MHz at DIRQL. */
    GpuClockResolveDesc(d.Profile->GcVersion,0u,1,0x80000ul,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_UPPER_Cyan_Skillfish,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_LOWER_Cyan_Skillfish,
                        1,TEST_PHX_SMUIO_BASE1_DW,&d.ClockTsc);
    mmio0=tsc_mmio_reads;mpo_gpu_freq=0;mpo_gpu_counter=0;
    Vblank(&d);
    CHECK(tsc_mmio_reads>mmio0 && mpo_gpu_freq==99810000ull && mpo_gpu_counter==0x000000ABCDEF1234ull);
    /* Live GpuCounterFreqKhz populated after start takes precedence over latched ClockTsc baseline (both MMIO and QPC). */
    d.GpuCounterFreqKhz=27000u;mmio0=tsc_mmio_reads;mpo_gpu_freq=0;mpo_gpu_counter=0;
    Vblank(&d);
    CHECK(tsc_mmio_reads>mmio0 && mpo_gpu_freq==27000000ull && mpo_gpu_counter==0x000000ABCDEF1234ull);
    d.ClockTsc.MmioValid=0u;mmio0=tsc_mmio_reads;mpo_gpu_freq=0;mpo_gpu_counter=0;
    Vblank(&d);
    CHECK(tsc_mmio_reads==mmio0 && mpo_gpu_freq==27000000ull &&
          mpo_gpu_counter==GpuClockScale((ULONGLONG)qpc,10000000ull,27000000ull));
    /* Non-100 MHz frequency latched directly in ClockTsc with GpuCounterFreqKhz == 0 propagates too. */
    d.GpuCounterFreqKhz=0u;
    GpuClockResolveDesc(d.Profile->GcVersion,25000u,1,0x80000ul,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_UPPER_Cyan_Skillfish,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_LOWER_Cyan_Skillfish,
                        1,TEST_PHX_SMUIO_BASE1_DW,&d.ClockTsc);
    mmio0=tsc_mmio_reads;mpo_gpu_freq=0;mpo_gpu_counter=0;
    Vblank(&d);
    CHECK(tsc_mmio_reads>mmio0 && mpo_gpu_freq==25000000ull && mpo_gpu_counter==0x000000ABCDEF1234ull);
    d.Profile=NULL;
    GpuClockResolveDesc(0u,0u,1,0x80000ul,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_UPPER_Cyan_Skillfish,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_LOWER_Cyan_Skillfish,
                        0,0ul,&d.ClockTsc);
    mmio0=tsc_mmio_reads;mpo_gpu_freq=0;mpo_gpu_counter=0;
    Vblank(&d);
    CHECK(tsc_mmio_reads==mmio0 && mpo_gpu_freq==100000000ull &&
          mpo_gpu_counter==GpuClockScale((ULONGLONG)qpc,10000000ull,100000000ull));
    /* 5c. GC 10.1.3 with all-ones TSC (powered down BAR) -> QPC fallback. */
    d.PciId=0x13FE1002ul;d.DcnCaps=Bc250DcnCapsForPciId(d.PciId);d.Profile=&test_profile_gc1013;
    GpuClockResolveDesc(d.Profile->GcVersion,0u,1,0x80000ul,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_UPPER_Cyan_Skillfish,
                        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_LOWER_Cyan_Skillfish,
                        0,0ul,&d.ClockTsc);
    tsc_hi=0xFFFFFFFFul;tsc_lo=0xFFFFFFFFul;mmio0=tsc_mmio_reads;mpo_gpu_counter=0;
    Vblank(&d);
    CHECK(tsc_mmio_reads>mmio0 && mpo_gpu_freq==100000000ull &&
          mpo_gpu_counter==GpuClockScale((ULONGLONG)qpc,10000000ull,100000000ull));
    /* 5d. DCN 2.01 with MMIO read error -> QPC fallback. */
    tsc_hi=0x11ul;tsc_lo=0x22ul;tsc_fail=1;mmio0=tsc_mmio_reads;mpo_gpu_counter=0;
    Vblank(&d);
    CHECK(tsc_mmio_reads>mmio0 && mpo_gpu_freq==100000000ull &&
          mpo_gpu_counter==GpuClockScale((ULONGLONG)qpc,10000000ull,100000000ull));
}
/* BD-223: defense-in-depth scannability & VRAM residency enforcement for non-ScanoutRequested LB7A surfaces
 * (e.g. AppContainer swapchains placed in APERTURE without SCANOUT, or GDI textures with AccessedPhysically == 0).
 * Both CheckMultiPlaneOverlaySupport3 (full-size and scaled) and WddmFlipTransaction must refuse them cleanly
 * with Supported = FALSE / STATUS_INVALID_PARAMETER without reaching DcnFlipSourceAddress, while DWM's own
 * non-shared VRAM primary (Scannable = 1, Segment = VRAM) and client SCANOUT VRAM surfaces stay admitted. */
static void Mpo3ScannableAdmission(void)
{
    BC250_WDDM w;BC250_DEVICE d;
    BC250_WDDM_OBJECT desktop,apertureLb7a,scaledApertureLb7a,clientScanout;
    DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 c={0};
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 p={0},*pp[1]={&p};
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 set={0};
    DXGK_MULTIPLANE_OVERLAY_PLANE3 plane={0},*planes[1]={&plane};
    DXGK_PRIMARYCONTEXTDATA data={0},*contexts[1]={&data};
    DXGKARG_SETVIDPNSOURCEADDRESS legacy={0};
    unsigned hwBefore;

    Setup(&d,&w,0);
    w.ScaledPlane=BC250_WDDM_SCALED_PLANE_RELEASE;
    Mpo3Desktop(&desktop);
    /* Non-scannable LB7A aperture surface (AppContainer composed swapchain): UmdAlloc=0, ScanoutRequested=0, Scannable=0. */
    apertureLb7a=desktop;apertureLb7a.Serial=0x7401;apertureLb7a.Scannable=0;
    /* Smaller non-scannable LB7A surface routed to scaled Check3 path. */
    scaledApertureLb7a=apertureLb7a;scaledApertureLb7a.Serial=0x7402;
    scaledApertureLb7a.Allocation.Width=1280;scaledApertureLb7a.Allocation.Height=720;
    scaledApertureLb7a.Allocation.Pitch=5120;scaledApertureLb7a.Allocation.Size=5120ull*720;
    /* Client LB7A SCANOUT VRAM surface: UmdAlloc=0, ScanoutRequested=1, Scannable=1. */
    clientScanout=desktop;clientScanout.Serial=0x7403;clientScanout.ScanoutRequested=1;clientScanout.Scannable=1;

    /* 1. Full-size Check3: DWM VRAM primary and client SCANOUT VRAM stay admitted; non-scannable LB7A refused. */
    c.PlaneCount=1;c.ppPlanes=pp;
    Mpo3Attributes(&p.PlaneAttributes);
    p.hAllocation=&desktop;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && c.Supported);
    p.hAllocation=&clientScanout;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && c.Supported);
    p.hAllocation=&apertureLb7a;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3Checks[BC250_MPO3_SCANOUT]==1);

    /* 2. Scaled Check3: non-scannable LB7A refused at BC250_MPO3_SCANOUT before DML. */
    dml_calls=0;dml_verdict=BC250_PLANE_OK;
    p.hAllocation=&scaledApertureLb7a;
    p.PlaneAttributes.SrcRect.right=1280;p.PlaneAttributes.SrcRect.bottom=720;
    p.PlaneAttributes.StretchQuality=DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d,&c)==STATUS_SUCCESS && !c.Supported);
    CHECK(w.Mpo3Checks[BC250_MPO3_SCANOUT]==2 && w.Mpo3PlaneChecks[BC250_PLANE_SCANOUT]==1 && dml_calls==0);

    /* 3. Flip3 & legacy Flip: non-scannable LB7A (whether SegmentId=APERTURE or SegmentId=VRAM, e.g. GDI Type 1)
     * and scannable LB7A in APERTURE are all rejected at admission with STATUS_INVALID_PARAMETER, never reaching hardware. */
    set.PlaneCount=1;set.ppPlanes=planes;
    Mpo3Attributes(&plane.PlaneAttributes);
    plane.InputFlags.Enabled=1;plane.InputFlags.FlipOnNextVSync=1;plane.PresentId=4201;
    plane.ContextCount=1;plane.ppContextData=contexts;
    hwBefore=hardware;
    /* 3a. Non-scannable LB7A in APERTURE (exact TestFlipModes failure). */
    data.hAllocation=&apertureLb7a;data.SegmentId=BC250_WDDM_SEGMENT_APERTURE;data.SegmentAddress.QuadPart=0x20000;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && hardware==hwBefore);
    CHECK(w.ScanoutAdmits[BC250_SCANOUT_SEGMENT]==1);
    /* 3b. Non-scannable LB7A even in VRAM (e.g. GDI Type 1 with AccessedPhysically == 0). */
    data.SegmentId=BC250_WDDM_SEGMENT_VRAM;data.SegmentAddress.QuadPart=0x24000;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && hardware==hwBefore);
    CHECK(w.ScanoutAdmits[BC250_SCANOUT_SEGMENT]==2);
    /* 3c. Scannable DWM primary in APERTURE (wrong segment). */
    data.hAllocation=&desktop;data.SegmentId=BC250_WDDM_SEGMENT_APERTURE;data.SegmentAddress.QuadPart=0x28000;
    CHECK(Flip3(&d,&set)==STATUS_INVALID_PARAMETER && hardware==hwBefore);
    CHECK(w.ScanoutAdmits[BC250_SCANOUT_SEGMENT]==3);
    /* 3d. Legacy SetVidPnSourceAddress also rejects non-scannable LB7A cleanly at admission. */
    legacy.VidPnSourceId=0;legacy.hAllocation=&apertureLb7a;
    legacy.PrimarySegment=BC250_WDDM_SEGMENT_VRAM;legacy.PrimaryAddress.QuadPart=0x2C000;
    CHECK(Flip(&d,&legacy)==STATUS_INVALID_PARAMETER && hardware==hwBefore);
    CHECK(w.ScanoutAdmits[BC250_SCANOUT_SEGMENT]==4);
    /* 3e. Positive controls: scannable DWM primary and client SCANOUT VRAM succeed. */
    data.hAllocation=&desktop;data.SegmentId=BC250_WDDM_SEGMENT_VRAM;data.SegmentAddress.QuadPart=0x30000;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && hardware==hwBefore+1);
    data.hAllocation=&clientScanout;data.SegmentId=BC250_WDDM_SEGMENT_VRAM;data.SegmentAddress.QuadPart=0x34000;
    plane.PresentId=4202;
    CHECK(Flip3(&d,&set)==STATUS_SUCCESS && hardware==hwBefore+2);
}
/* P019.3: independent per-source scanout state across two active sources, plus count 0 and out-of-range bounds. */
static void MultiSourceState(void)
{
    BC250_DEVICE d; BC250_WDDM w;
    DXGKARG_SETVIDPNSOURCEADDRESS req;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA vsync;
    PHYSICAL_ADDRESS sample;
    ULONG gen0 = 0, gen1 = 0;

    /* 1. Same address on A and B, two presents pending (both legacy and MPO3): VSync of A does not retire B. */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
    w.Source[1].PrimaryPitch = 5632;
    w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    w.Source[1].PrimaryAddress.QuadPart = 0x1000;
    w.Source[1].PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 0; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0x2000;
    req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed && !w.Source[1].DesiredOwed);
    req.VidPnSourceId = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed && w.Source[1].DesiredOwed);
    memset(&vsync, 0, sizeof(vsync));
    vsync.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    vsync.CrtcVsync.PhysicalAddress.QuadPart = 0x2000;
    CHECK(WddmReport(&d, &vsync, &w.Source[0], FALSE));
    CHECK(!w.Source[0].DesiredOwed && w.Source[1].DesiredOwed);
    CHECK(WddmReport(&d, &vsync, &w.Source[1], FALSE));
    CHECK(!w.Source[1].DesiredOwed);

    /* Same address on A and B via MPO3: PresentId 101 on source 0, PresentId 202 on source 1. */
    {
        DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 m3;
        DXGK_MULTIPLANE_OVERLAY_PLANE3 p3, *pp3[1];
        DXGK_PRIMARYCONTEXTDATA ctx, *pctx[1];
        BC250_WDDM_OBJECT desktop;
        Mpo3Desktop(&desktop);
        memset(&ctx, 0, sizeof(ctx)); ctx.hAllocation = &desktop; ctx.SegmentId = BC250_WDDM_SEGMENT_VRAM; ctx.SegmentAddress.QuadPart = 0x3000;
        pctx[0] = &ctx;
        memset(&p3, 0, sizeof(p3)); p3.LayerIndex = 0; p3.PresentId = 101; p3.InputFlags.Enabled = 1;
        p3.ContextCount = 1; p3.ppContextData = pctx; Mpo3Attributes(&p3.PlaneAttributes);
        pp3[0] = &p3;
        memset(&m3, 0, sizeof(m3)); m3.VidPnSourceId = 0; m3.PlaneCount = 1; m3.ppPlanes = pp3;
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3(&d, &m3) == STATUS_SUCCESS);
        p3.PresentId = 202; m3.VidPnSourceId = 1;
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3(&d, &m3) == STATUS_SUCCESS);
        CHECK(w.Source[0].Mpo3.PendingValid && w.Source[1].Mpo3.PendingValid);
        vsync.CrtcVsync.PhysicalAddress.QuadPart = 0x3000;
        mpo_reports = 0; mpo_id = 0;
        CHECK(WddmReport(&d, &vsync, &w.Source[0], FALSE));
        CHECK(mpo_reports == 1 && mpo_id == 101 && !w.Source[0].Mpo3.PendingValid && w.Source[1].Mpo3.PendingValid);
        CHECK(WddmReport(&d, &vsync, &w.Source[1], FALSE));
        CHECK(mpo_reports == 2 && mpo_id == 202 && !w.Source[1].Mpo3.PendingValid);
    }

    /* Lab flavour: LatchProbeCheck binds to its own source id and refuses an out-of-range id. */
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    {
        BC250_WRITER_CLAIM pclaim, otherSrc, badSrc;
        CHECK(WddmPrimaryExclusiveBeginClaim(&d, 1, BC250_WRITER_LATCH_PROBE, &pclaim, NULL));
        CHECK(WddmWriterResumeClaim(&d, &pclaim) == STATUS_SUCCESS);
        CHECK(WddmLatchProbeCheck(&d, &pclaim, FALSE) == STATUS_SUCCESS);
        otherSrc = pclaim; otherSrc.SourceId = 0;
        CHECK(WddmLatchProbeCheck(&d, &otherSrc, FALSE) == STATUS_INVALID_DEVICE_STATE);
        badSrc = pclaim; badSrc.SourceId = 2;
        CHECK(WddmLatchProbeCheck(&d, &badSrc, FALSE) == STATUS_INVALID_PARAMETER);
        CHECK(WddmPrimaryExclusiveEndClaim(&d, &pclaim, FALSE) == STATUS_SUCCESS);
    }
#endif

    /* 2. Source A in a mode change (writer active) while Source B flips freely. */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    w.Source[1].PrimaryAddress.QuadPart = 0x1000; w.Source[1].PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
    {
        BC250_WRITER_CLAIM c0;
        CHECK(WddmPrimaryExclusiveBeginClaim(&d, 0, BC250_WRITER_MODESET_COMMIT, &c0, NULL));
        CHECK(w.Source[0].WriterActive && !w.Source[1].WriterActive);
        memset(&req, 0, sizeof(req));
        req.VidPnSourceId = 0; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0x4100;
        CHECK(Flip(&d, &req) == STATUS_DEVICE_BUSY);
        req.VidPnSourceId = 1; req.PrimaryAddress.QuadPart = 0x4200;
        CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[1].PrimaryAddress.QuadPart == 0x4200 &&
              w.Source[0].PrimaryAddress.QuadPart == 0x1000);
        CHECK(WddmPrimaryExclusiveEndClaim(&d, &c0, FALSE) == STATUS_SUCCESS && !w.Source[0].WriterActive);
    }

    /* 3. One scan-out allocation read by both sources is destroyed: both restore before free; if source 1 refuses
     *    BUSY after source 0 retired, the allocation is NOT freed and a retry completes cleanly. */
    {
        BC250_WDDM_OBJECT alloc = { 0 };
        unsigned resumeFirst;
        alloc.Magic = BC250_WDDM_MAGIC_ALLOCATION; alloc.Serial = 777;
        alloc.UmdAlloc = TRUE; alloc.ScanoutRequested = TRUE; alloc.Scannable = TRUE;
        alloc.ScanoutWidth = 1366; alloc.ScanoutHeight = 768; alloc.ScanoutPitch = 5632;
        alloc.ScanoutFormat = D3DDDIFMT_A8R8G8B8; alloc.UmdBytes = 5632ull * 768;

        /* 3a. Both sources scanning alloc -> both retired, then freed. */
        Setup(&d, &w, 0);
        w.SourceCount = 2u;
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
        w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
        w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        memset(&req, 0, sizeof(req));
        req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0x5000; req.hAllocation = &alloc;
        req.VidPnSourceId = 0; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
        req.VidPnSourceId = 1; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
        CHECK(w.Source[0].ScanoutObject == 777 && w.Source[1].ScanoutObject == 777);
        CHECK(Destroy(&d, &alloc) == STATUS_SUCCESS && freed == 1 &&
              w.Source[0].ScanoutObject == 0 && w.Source[1].ScanoutObject == 0 &&
              w.Source[0].PrimaryNeedsRestore && w.Source[1].PrimaryNeedsRestore);

        /* 3b. Source 0 retires, Source 1 has an un-ready writer -> BUSY, memory NOT freed; retry succeeds. */
        Setup(&d, &w, 0);
        w.SourceCount = 2u;
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
        w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
        w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        req.VidPnSourceId = 0; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
        req.VidPnSourceId = 1; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
        w.Source[1].WriterActive = TRUE; w.Source[1].WriterReady = FALSE; w.Source[1].PrimarySequence = 3;
        CHECK(Destroy(&d, &alloc) == STATUS_DEVICE_BUSY && freed == 0 &&
              w.Source[0].ScanoutObject == 0 && w.Source[1].ScanoutObject == 777);
        w.Source[1].WriterReady = TRUE;
        CHECK(Destroy(&d, &alloc) == STATUS_SUCCESS && freed == 1 &&
              w.Source[0].ScanoutObject == 0 && w.Source[1].ScanoutObject == 0);

        /* 3c. Allocation scanned ONLY by source 1 (not source 0) is still detected and retired. */
        Setup(&d, &w, 0);
        w.SourceCount = 2u;
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
        w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
        w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        req.VidPnSourceId = 1; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
        CHECK(w.Source[0].ScanoutObject == 0 && w.Source[1].ScanoutObject == 777);
        CHECK(Destroy(&d, &alloc) == STATUS_SUCCESS && freed == 1 && w.Source[1].ScanoutObject == 0);

        /* 3d. A stopped pipe accepts an application primary without writing it. Destroy must
         * cancel the restore or drain the restored surface, depending on which runs first. */
        for (resumeFirst = 0u; resumeFirst <= 1u; ++resumeFirst) {
            Setup(&d, &w, 0);
            w.SourceCount = 2u;
            d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
            CHECK(WddmOtgBindStoppedChecked(&d, 1u, BC250_CHILD_UID + 1u, 1u, NULL) == STATUS_SUCCESS);
            req.Flags.FlipImmediate = 1;
            req.PrimaryAddress.QuadPart = 0x30000;
            CHECK(Flip(&d, &req) == STATUS_SUCCESS && hardware == 0 && w.Source[1].PrimaryNeedsRestore &&
                  w.Source[1].PrimaryAddress.QuadPart == 0x30000 && WddmAllocationScanned(&w, alloc.Serial));
            /* An address-only repeat while stopped must retain the serial of this primary. */
            req.hAllocation = NULL;
            CHECK(Flip(&d, &req) == STATUS_SUCCESS && !hardware && WddmAllocationScanned(&w, alloc.Serial));
            req.hAllocation = &alloc;
            if (resumeFirst) {
                CHECK(WddmOtgSetRunningChecked(&d, 1u, TRUE, NULL) == STATUS_SUCCESS &&
                      WddmAllocationScanned(&w, alloc.Serial));
            }
            CHECK(phx_pipe1_flips == resumeFirst && (!resumeFirst || phx_pipe1_card == 0x30000));
            /* Only a surface that Pipe 1 received has fetches to drain. */
            if (resumeFirst) {
                phx_drain_result = STATUS_DEVICE_BUSY;
                CHECK(Destroy(&d, &alloc) == STATUS_DEVICE_BUSY && !freed && WddmAllocationScanned(&w, alloc.Serial));
                phx_drain_result = STATUS_SUCCESS;
            }
            CHECK(Destroy(&d, &alloc) == STATUS_SUCCESS && freed == 1 &&
                  w.Source[1].PrimaryAddress.QuadPart == 0 && !WddmAllocationScanned(&w, alloc.Serial));
            if (!resumeFirst) {
                unsigned before = hardware;
                CHECK(WddmOtgSetRunningChecked(&d, 1u, TRUE, NULL) == STATUS_SUCCESS && hardware == before);
                CHECK(phx_pipe1_flips == 0u);
            }
        }
    }

    /* 4. Target detached and reused (both different address 0x6200 and SAME address 0x6100 ABA), then a late VSync
     *    sampled before the detach arrives: must not retire the new flip even when the address matches 0x6100. */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0u, 1u);
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 1; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0x6100;
    req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[1].DesiredOwed);
    {
        ULONG oldSampleGen = 0u, newSampleGen = 0u;
        displayed = 0x6100; pending = 0;
        CHECK(WddmReadCompletedPrimary(&d, &w.Source[1], 1u, &sample, NULL, &oldSampleGen) && sample.QuadPart == 0x6100);
        memset(&vsync, 0, sizeof(vsync));
        vsync.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
        vsync.CrtcVsync.PhysicalAddress.QuadPart = 0x6100;
        CHECK(WddmReportOtgVsync(&d, &vsync, &w.Source[1], &d.Otg[1], d.Otg[1].RouteGen, oldSampleGen, TRUE) && !w.Source[1].DesiredOwed);
        {
            BC250_WRITER_CLAIM c1;
            CHECK(WddmPrimaryExclusiveBeginClaim(&d, 1, BC250_WRITER_LINK_DISABLE, &c1, NULL));
            CHECK(WddmPrimaryExclusiveEndClaim(&d, &c1, TRUE) == STATUS_SUCCESS);
        }
        CHECK(w.Source[1].PrimaryAddress.QuadPart == 0);
        /* 4a. Reuse the SAME address 0x6100 on the same slot: late VSync carrying oldSampleGen must be suppressed
         *     before WddmMpo3Notify or DesiredOwed clearing. */
        req.PrimaryAddress.QuadPart = 0x6100;
        CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[1].DesiredOwed && w.Source[1].PrimaryAddress.QuadPart == 0x6100);
        Bc250Mpo3Flipped(&w.Source[1].Mpo3, 0x6100, 404, 0);
        mpo_reports = 0; mpo_id = 0;
        displayed = 0x6100; pending = 0;
        CHECK(WddmReadCompletedPrimary(&d, &w.Source[1], 1u, &sample, NULL, &newSampleGen) && newSampleGen != oldSampleGen);
        vsync.CrtcVsync.PhysicalAddress.QuadPart = 0x6100;
        CHECK(!WddmReportOtgVsync(&d, &vsync, &w.Source[1], &d.Otg[1], d.Otg[1].RouteGen, oldSampleGen, TRUE));
        CHECK(w.Source[1].DesiredOwed && w.Source[1].Mpo3.PendingValid && mpo_reports == 0);
        CHECK(WddmReportOtgVsync(&d, &vsync, &w.Source[1], &d.Otg[1], d.Otg[1].RouteGen, newSampleGen, TRUE));
        CHECK(!w.Source[1].DesiredOwed && !w.Source[1].Mpo3.PendingValid && mpo_reports == 1 && mpo_id == 404);
        /* 4b. Reuse with a different address 0x6200: late VSync for 0x6100 must not retire 0x6200. */
        req.PrimaryAddress.QuadPart = 0x6200;
        CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[1].DesiredOwed && w.Source[1].PrimaryAddress.QuadPart == 0x6200);
        vsync.CrtcVsync.PhysicalAddress.QuadPart = 0x6100;
        CHECK(WddmReport(&d, &vsync, &w.Source[1], FALSE));
        CHECK(w.Source[1].DesiredOwed);
        vsync.CrtcVsync.PhysicalAddress.QuadPart = 0x6200;
        CHECK(WddmReport(&d, &vsync, &w.Source[1], FALSE));
        CHECK(!w.Source[1].DesiredOwed);
    }

    /* 5. Two sources showing the same address (0x7000) where only one hardware update is complete: A completes, B stays
     *    pending. (Per-target OTG tracking for a single cloned source feeding two targets belongs to step 5.) */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    memset(&req, 0, sizeof(req));
    req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0x7000; req.Flags.FlipOnNextVSync = 1;
    req.VidPnSourceId = 0; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    req.VidPnSourceId = 1; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    displayed = 0x7000; pending = 0;
    CHECK(WddmReadCompletedPrimary(&d, &w.Source[0], 0u, &sample, NULL, NULL) && sample.QuadPart == 0x7000);
    memset(&vsync, 0, sizeof(vsync));
    vsync.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC; vsync.CrtcVsync.PhysicalAddress = sample;
    CHECK(WddmReport(&d, &vsync, &w.Source[0], FALSE));
    pending = 1;
    CHECK(!WddmReadCompletedPrimary(&d, &w.Source[1], 1u, &sample, NULL, NULL));
    CHECK(!w.Source[0].DesiredOwed && w.Source[1].DesiredOwed);
    pending = 0;
    CHECK(WddmReadCompletedPrimary(&d, &w.Source[1], 1u, &sample, NULL, NULL) && sample.QuadPart == 0x7000);
    CHECK(WddmReport(&d, &vsync, &w.Source[1], FALSE) && !w.Source[1].DesiredOwed);

    /* 6. Equal generations of two sources in W-u records: End on source 0 closes only source 0's record. */
    {
        BC250_WDDM_WU_COPY wu;
        DXGKARG_SETVIDPNSOURCEADDRESS req0, req1;
        BC250_WRITER_CLAIM c0, c1;
        Setup(&d, &w, 0);
        d.VidPnFlipEnabled = 0;
        w.SourceCount = 2u;
        w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
        w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        CHECK(WddmPrimaryExclusiveBeginClaim(&d, 0, BC250_WRITER_MODESET_COMMIT, &c0, NULL));
        CHECK(WddmPrimaryExclusiveBeginClaim(&d, 1, BC250_WRITER_MODESET_COMMIT, &c1, NULL));
        gen0 = c0.Generation; gen1 = c1.Generation;
        CHECK(gen0 == gen1);
        memset(&req0, 0, sizeof(req0)); memset(&req1, 0, sizeof(req1));
        req0.VidPnSourceId = 0; req0.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req0.PrimaryAddress.QuadPart = 0x8100;
        req1.VidPnSourceId = 1; req1.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req1.PrimaryAddress.QuadPart = 0x8200;
        w.Source[0].DepositSequence = 1; w.Source[1].DepositSequence = 1;
        in_lock = 1;
        WddmWuRecord(&w, &w.Source[0], &req0, gen0 + 1u);
        WddmWuRecord(&w, &w.Source[1], &req1, gen1 + 1u);
        in_lock = 0;
        CHECK(WuCopy(&d, &wu) && wu.Next == 2);
        CHECK(wu.Records[0].SourceId == 0 && wu.Records[0].Generation == gen0 + 1u && wu.Records[0].End == BC250_WU_OPEN);
        CHECK(wu.Records[1].SourceId == 1 && wu.Records[1].Generation == gen1 + 1u && wu.Records[1].End == BC250_WU_OPEN);
        CHECK(WddmPrimaryExclusiveEndClaim(&d, &c0, FALSE) == STATUS_SUCCESS);
        CHECK(WuCopy(&d, &wu));
        CHECK(wu.Records[0].End != BC250_WU_OPEN && wu.Records[1].End == BC250_WU_OPEN);
        CHECK(WddmPrimaryExclusiveEndClaim(&d, &c1, FALSE) == STATUS_SUCCESS);
        CHECK(WuCopy(&d, &wu) && wu.Records[1].End != BC250_WU_OPEN);
    }

    /* 7. SourceCount == 0 (render-only): flips fail closed, unbound writer keeps full transaction and mutual exclusion,
     *    and out-of-range SourceId fails closed on both flips and writers. */
    Setup(&d, &w, 0);
    w.SourceCount = 0u;
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 0; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0x9000;
    CHECK(Flip(&d, &req) == STATUS_INVALID_PARAMETER);
    {
        BC250_WRITER_CLAIM uclaim, secondClaim, badClaim;
        CHECK(!WddmPrimaryExclusiveBeginClaim(&d, 1, BC250_WRITER_MODESET_COMMIT, &secondClaim, NULL));
        CHECK(WddmPrimaryExclusiveBeginClaim(&d, BC250_SCANOUT_SOURCE_UNBOUND, BC250_WRITER_MODESET_COMMIT, &uclaim, NULL));
        CHECK(w.Source[0].WriterActive && (w.Source[0].PrimarySequence & 1));
        secondClaim.Generation = 0xDEADBEEFu;
        CHECK(!WddmPrimaryExclusiveBeginClaim(&d, BC250_SCANOUT_SOURCE_UNBOUND, BC250_WRITER_LINK_COMMIT, &secondClaim, NULL));
        CHECK(w.Source[0].WriterActive && (ULONG)w.Source[0].PrimarySequence == uclaim.Generation + 1u &&
              w.Source[0].WriterKind == BC250_WRITER_MODESET_COMMIT && secondClaim.Generation == 0u);
        CHECK(WddmWriterResumeClaim(&d, &uclaim) == STATUS_SUCCESS && w.Source[0].WriterResumed);
        badClaim = uclaim; badClaim.SourceId = 1u;
        CHECK(WddmWriterResumeClaim(&d, &badClaim) == STATUS_INVALID_PARAMETER);
        CHECK(WddmPrimaryExclusiveEndClaim(&d, &badClaim, FALSE) == STATUS_INVALID_PARAMETER);
        CHECK(WddmPrimaryExclusiveEndClaim(&d, &uclaim, FALSE) == STATUS_SUCCESS && !w.Source[0].WriterActive);
    }
}

/* Cross-source DirectFlip KMD proof: an allocation created for source 0 (LB7A or BC2A) checked or flipped on
 * source 1 either produces a valid source-1 flip without touching source 0 or fails closed cleanly with zero
 * hardware writes and zero state mutation. */
static void CrossSourceDirectFlipProof(void)
{
    BC250_DEVICE d;
    BC250_WDDM w;
    BC250_WDDM_OBJECT lb7aClient, bc2aClient, lb7aMismatch, bc2aMismatch, nonScannable, noScanoutReq;
    BC250_SOURCE_SCANOUT src0Before, src1Before;
    DXGKARG_SETVIDPNSOURCEADDRESS flip;
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 mpo3;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 p3, *pp3[1];
    DXGK_PRIMARYCONTEXTDATA ctx, *pctx[1];
    DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 ck;
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 cp, *cpp[1];
    unsigned hwBefore;
    LONG geomBefore, segBefore, noReqBefore, alignBefore, gatedBefore;

    memset(&lb7aClient, 0, sizeof(lb7aClient));
    lb7aClient.Magic = BC250_WDDM_MAGIC_ALLOCATION;
    lb7aClient.Serial = 0x8101;
    lb7aClient.UmdAlloc = FALSE;
    lb7aClient.ScanoutRequested = TRUE;
    lb7aClient.Scannable = TRUE;
    lb7aClient.Allocation.Width = 1366;
    lb7aClient.Allocation.Height = 768;
    lb7aClient.Allocation.Pitch = 5632;
    lb7aClient.Allocation.Format = D3DDDIFMT_A8R8G8B8;
    lb7aClient.Allocation.Size = 5632ull * 768;

    memset(&bc2aClient, 0, sizeof(bc2aClient));
    bc2aClient.Magic = BC250_WDDM_MAGIC_ALLOCATION;
    bc2aClient.Serial = 0x8102;
    bc2aClient.UmdAlloc = TRUE;
    bc2aClient.ScanoutRequested = TRUE;
    bc2aClient.Scannable = TRUE;
    bc2aClient.ScanoutWidth = 1366;
    bc2aClient.ScanoutHeight = 768;
    bc2aClient.ScanoutPitch = 5632;
    bc2aClient.ScanoutFormat = D3DDDIFMT_A8R8G8B8;
    bc2aClient.UmdBytes = 5632ull * 768;

    /* 1. SourceCount == 1: single-source topology refuses source 1 on Flip, Flip3, and Check3. */
    Setup(&d, &w, 0);
    src0Before = w.Source[0];
    hwBefore = hardware;
    memset(&flip, 0, sizeof(flip));
    flip.VidPnSourceId = 1;
    flip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
    flip.PrimaryAddress.QuadPart = 0x10000;
    flip.Flags.FlipOnNextVSync = 1;
    flip.hAllocation = &lb7aClient;
    CHECK(Flip(&d, &flip) == STATUS_INVALID_PARAMETER && hardware == hwBefore &&
          memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0);
    flip.hAllocation = &bc2aClient;
    CHECK(Flip(&d, &flip) == STATUS_INVALID_PARAMETER && hardware == hwBefore &&
          memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0);

    memset(&ctx, 0, sizeof(ctx));
    ctx.SegmentId = BC250_WDDM_SEGMENT_VRAM;
    ctx.SegmentAddress.QuadPart = 0x20000;
    pctx[0] = &ctx;
    memset(&p3, 0, sizeof(p3));
    p3.LayerIndex = 0;
    p3.PresentId = 7001;
    p3.InputFlags.Enabled = 1;
    p3.InputFlags.FlipOnNextVSync = 1;
    p3.ContextCount = 1;
    p3.ppContextData = pctx;
    Mpo3Attributes(&p3.PlaneAttributes);
    pp3[0] = &p3;
    memset(&mpo3, 0, sizeof(mpo3));
    mpo3.VidPnSourceId = 1;
    mpo3.PlaneCount = 1;
    mpo3.ppPlanes = pp3;
    ctx.hAllocation = &lb7aClient;
    CHECK(Flip3(&d, &mpo3) == STATUS_INVALID_PARAMETER && mpo3.OutputFlags.Value == 0 &&
          hardware == hwBefore && memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0);
    ctx.hAllocation = &bc2aClient;
    CHECK(Flip3(&d, &mpo3) == STATUS_INVALID_PARAMETER && mpo3.OutputFlags.Value == 0 &&
          hardware == hwBefore && memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0);

    memset(&ck, 0, sizeof(ck));
    memset(&cp, 0, sizeof(cp));
    cp.VidPnSourceId = 1;
    cp.hAllocation = &lb7aClient;
    Mpo3Attributes(&cp.PlaneAttributes);
    cpp[0] = &cp;
    ck.PlaneCount = 1;
    ck.ppPlanes = cpp;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d, &ck) == STATUS_SUCCESS && !ck.Supported &&
          w.Mpo3Checks[BC250_MPO3_SOURCE] == 1);

    /* 2. SourceCount == 2: CheckMultiPlaneOverlaySupport3 on source 1 stays refused (BC250_MPO3_SOURCE). */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    w.Source[1].PrimaryPitch = 5632;
    w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    w.Source[1].PrimaryAddress.QuadPart = 0x1000;
    w.Source[1].PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
    {
        LONG srcChecks = w.Mpo3Checks[BC250_MPO3_SOURCE];
        cp.hAllocation = &lb7aClient;
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d, &ck) == STATUS_SUCCESS && !ck.Supported);
        cp.hAllocation = &bc2aClient;
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d, &ck) == STATUS_SUCCESS && !ck.Supported);
        CHECK(w.Mpo3Checks[BC250_MPO3_SOURCE] == srcChecks + 2);
    }

    /* 3. SourceCount == 2, matching 1366x768 BGRA8 VRAM 4 KiB-aligned mode on source 1:
     *    Legacy Flip, MPO3 Flip, and Destroy all update Source[1] cleanly with zero Source[0] contamination. */
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
    src0Before = w.Source[0];
    hwBefore = hardware;
    flip.VidPnSourceId = 1;
    flip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
    flip.PrimaryAddress.QuadPart = 0x10000;
    flip.Flags.Value = 0;
    flip.Flags.FlipOnNextVSync = 1;
    flip.hAllocation = &lb7aClient;
    CHECK(Flip(&d, &flip) == STATUS_SUCCESS && hardware == hwBefore + 1 &&
          programmed_pitch == 5632 && programmed_format == BC250_PLANE_FORMAT_ARGB8888 &&
          w.Source[1].PrimaryAddress.QuadPart == 0x10000 &&
          (ULONGLONG)w.Source[1].ScanoutObject == lb7aClient.Serial && w.Source[1].DesiredOwed &&
          memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0);

    ctx.hAllocation = &bc2aClient;
    ctx.SegmentId = BC250_WDDM_SEGMENT_VRAM;
    ctx.SegmentAddress.QuadPart = 0x20000;
    p3.PresentId = 7101;
    p3.InputFlags.Value = 0;
    p3.InputFlags.Enabled = 1;
    p3.InputFlags.FlipOnNextVSync = 1;
    mpo3.VidPnSourceId = 1;
    CHECK(Flip3(&d, &mpo3) == STATUS_SUCCESS && hardware == hwBefore + 2 &&
          (ULONGLONG)w.Source[1].ScanoutObject == bc2aClient.Serial &&
          w.Source[1].Mpo3.PendingValid && w.Source[1].Mpo3.PendingId == 7101 &&
          memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0);

    freed = 0;
    CHECK(Destroy(&d, &bc2aClient) == STATUS_SUCCESS && freed == 1 &&
          w.Source[1].ScanoutObject == 0 && w.Source[1].PrimaryNeedsRestore &&
          memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0);

    /* 4. SourceCount == 2, mismatched mode geometry (1920x1080 client from source 0 on 1366x768 source 1):
     *    Both LB7A and BC2A refused with BC250_SCANOUT_GEOMETRY on Legacy Flip and Flip3, zero HW writes. */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    w.Source[1].PrimaryPitch = 5632;
    w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    w.Source[1].PrimaryAddress.QuadPart = 0x1000;
    w.Source[1].PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
    lb7aMismatch = lb7aClient;
    lb7aMismatch.Serial = 0x8201;
    lb7aMismatch.Allocation.Width = 1920;
    lb7aMismatch.Allocation.Height = 1080;
    lb7aMismatch.Allocation.Pitch = 7680;
    lb7aMismatch.Allocation.Size = 7680ull * 1080;
    bc2aMismatch = bc2aClient;
    bc2aMismatch.Serial = 0x8202;
    bc2aMismatch.ScanoutWidth = 1920;
    bc2aMismatch.ScanoutHeight = 1080;
    bc2aMismatch.ScanoutPitch = 7680;
    bc2aMismatch.UmdBytes = 7680ull * 1080;

    src0Before = w.Source[0];
    src1Before = w.Source[1];
    hwBefore = hardware;
    geomBefore = w.ScanoutAdmits[BC250_SCANOUT_GEOMETRY];
    flip.VidPnSourceId = 1;
    flip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
    flip.PrimaryAddress.QuadPart = 0x30000;
    flip.hAllocation = &lb7aMismatch;
    CHECK(Flip(&d, &flip) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_GEOMETRY] == geomBefore + 1 &&
          hardware == hwBefore &&
          memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0 &&
          memcmp(&w.Source[1], &src1Before, sizeof(src1Before)) == 0);
    flip.hAllocation = &bc2aMismatch;
    CHECK(Flip(&d, &flip) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_GEOMETRY] == geomBefore + 2 &&
          hardware == hwBefore &&
          memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0 &&
          memcmp(&w.Source[1], &src1Before, sizeof(src1Before)) == 0);
    p3.PresentId = 7201;
    ctx.SegmentId = BC250_WDDM_SEGMENT_VRAM;
    ctx.SegmentAddress.QuadPart = 0x30000;
    ctx.hAllocation = &lb7aMismatch;
    CHECK(Flip3(&d, &mpo3) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_GEOMETRY] == geomBefore + 3 &&
          hardware == hwBefore &&
          memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0 &&
          memcmp(&w.Source[1], &src1Before, sizeof(src1Before)) == 0);
    ctx.hAllocation = &bc2aMismatch;
    CHECK(Flip3(&d, &mpo3) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_GEOMETRY] == geomBefore + 4 &&
          hardware == hwBefore &&
          memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0 &&
          memcmp(&w.Source[1], &src1Before, sizeof(src1Before)) == 0);

    /* 5. SourceCount == 2, safety refusals on source 1 (both Legacy Flip and Flip3):
     *    non-scannable LB7A, non-scanout BC2A, APERTURE segment, non-4 KiB address, and ScanoutAdmitGate=0. */
    nonScannable = lb7aClient;
    nonScannable.Serial = 0x8301;
    nonScannable.Scannable = FALSE;
    noScanoutReq = bc2aClient;
    noScanoutReq.Serial = 0x8302;
    noScanoutReq.ScanoutRequested = FALSE;

    segBefore = w.ScanoutAdmits[BC250_SCANOUT_SEGMENT];
    flip.hAllocation = &nonScannable;
    CHECK(Flip(&d, &flip) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_SEGMENT] == segBefore + 1 && hardware == hwBefore);
    ctx.hAllocation = &nonScannable;
    CHECK(Flip3(&d, &mpo3) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_SEGMENT] == segBefore + 2 && hardware == hwBefore);

    noReqBefore = w.ScanoutAdmits[BC250_SCANOUT_NOT_REQUESTED];
    flip.hAllocation = &noScanoutReq;
    CHECK(Flip(&d, &flip) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_NOT_REQUESTED] == noReqBefore + 1 && hardware == hwBefore);
    ctx.hAllocation = &noScanoutReq;
    CHECK(Flip3(&d, &mpo3) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_NOT_REQUESTED] == noReqBefore + 2 && hardware == hwBefore);

    segBefore = w.ScanoutAdmits[BC250_SCANOUT_SEGMENT];
    flip.hAllocation = &lb7aClient;
    flip.PrimarySegment = BC250_WDDM_SEGMENT_APERTURE;
    CHECK(Flip(&d, &flip) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_SEGMENT] == segBefore + 1 && hardware == hwBefore);
    ctx.hAllocation = &lb7aClient;
    ctx.SegmentId = BC250_WDDM_SEGMENT_APERTURE;
    CHECK(Flip3(&d, &mpo3) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_SEGMENT] == segBefore + 2 && hardware == hwBefore);

    alignBefore = w.ScanoutAdmits[BC250_SCANOUT_ALIGNMENT];
    flip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
    flip.PrimaryAddress.QuadPart = 0x30080;
    CHECK(Flip(&d, &flip) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_ALIGNMENT] == alignBefore + 1 && hardware == hwBefore);
    ctx.SegmentId = BC250_WDDM_SEGMENT_VRAM;
    ctx.SegmentAddress.QuadPart = 0x30080;
    CHECK(Flip3(&d, &mpo3) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_ALIGNMENT] == alignBefore + 2 && hardware == hwBefore);

    gatedBefore = w.ScanoutAdmits[BC250_SCANOUT_GATED];
    w.ScanoutAdmitGate = FALSE;
    flip.PrimaryAddress.QuadPart = 0x30000;
    CHECK(Flip(&d, &flip) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_GATED] == gatedBefore + 1 && hardware == hwBefore);
    ctx.SegmentAddress.QuadPart = 0x30000;
    CHECK(Flip3(&d, &mpo3) == STATUS_INVALID_PARAMETER &&
          w.ScanoutAdmits[BC250_SCANOUT_GATED] == gatedBefore + 2 && hardware == hwBefore);
    CHECK(memcmp(&w.Source[0], &src0Before, sizeof(src0Before)) == 0 &&
          memcmp(&w.Source[1], &src1Before, sizeof(src1Before)) == 0);
}

static void BeforeSectionRebindAndAckOtg1(BC250_DEVICE *d)
{
    /* While the old DPC is in flight (after claiming oldGen and sampling Source, before L), rebind OTG 1
     * to a new target and publish a fresh ISR ACK under the new RouteGen. */
    Bc250OtgBind(d->Otg, &d->OtgActiveMask, 1u, 0x250004u, 1u);
    CHECK(Bc250OtgAckIsr(&d->Otg[1]));
}

static void BeforeSectionRetargetOtg1(BC250_DEVICE *d)
{
    /* Rebind OTG 1 to a new target while keeping the SAME SourceId (1) and PrimarySequence! */
    Bc250OtgBind(d->Otg, &d->OtgActiveMask, 1u, 0x250003u, 1u);
}

static void BeforeSectionPhoenixRevokeReadmit(BC250_DEVICE *d)
{
    /* Phoenix revokes and re-admits the SAME panel (same TargetId, SourceId, PrimarySequence), advancing epoch. */
    hw_otg_active = FALSE;
    Bc250OtgInvalidateEpoch(d->Otg, 0u);
    hw_otg_active = TRUE;
    Bc250OtgInvalidateEpoch(d->Otg, 0u);
}

static void BeforeSectionPhoenixHwLost(BC250_DEVICE *d)
{
    (void)d;
    hw_otg_active = FALSE;
}

static void BeforeSectionDetachWddm(BC250_DEVICE *d)
{
    /* WddmStop detaches Device->Wddm before KeFlushQueuedDpcs joins an already-running VSync DPC. */
    d->Wddm = NULL;
}

/* Step 5a: per-OTG VSync ACKs, monotonic RouteGen epochs, stale pre-rebind and post-sample suppression,
 * simultaneous OTG 0+1 delivery, Phoenix revoke/re-admit and HwAccessLost checks, and disabled-VSync drain. */
static void PerOtgVsync5a(void)
{
    BC250_WDDM w;
    BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS req;

    /* 1. Simultaneous OTG 0 (Target 0x250001, Source 0) and OTG 1 (Target 0x250002, Source 1) in one DPC pass. */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 1u);
    memset(&req, 0, sizeof(req));
    req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
    req.VidPnSourceId = 0; req.PrimaryAddress.QuadPart = 0xA100; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    req.VidPnSourceId = 1; req.PrimaryAddress.QuadPart = 0xA100; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    displayed = 0xA100; pending = 0;
    CHECK(Bc250OtgAckIsr(&d.Otg[0]) && Bc250OtgAckIsr(&d.Otg[1]));
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 2 && history_n == 2 && history_target[0] == 0x250001u && history_target[1] == 0x250002u);
    CHECK(!w.Source[0].DesiredOwed && !w.Source[1].DesiredOwed);

    /* 2. DCN 2.0.1 stale pre-rebind ISR ACK: OTG 1 ACKed under old RouteGen, rebound before DPC runs -> dropped. */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 1u);
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 1; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0xA200;
    req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[1].DesiredOwed);
    {
        LONG oldGen = d.Otg[1].RouteGen;
        /* Simulate stale pre-rebind ACK surviving into PendingAckGen after rebind advanced RouteGen. */
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250009u, 1u);
        CHECK(d.Otg[1].RouteGen != oldGen && d.Otg[1].RouteGen != 0);
        d.Otg[1].PendingAckGen = oldGen;
        displayed = 0xA200; pending = 0;
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 0 && d.DcnVsyncStaleEpoch == 1 && w.Source[1].DesiredOwed);
        /* Fresh ISR ACK under current RouteGen retires cleanly. */
        CHECK(Bc250OtgAckIsr(&d.Otg[1]));
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 1 && reported_target == 0x250009u && !w.Source[1].DesiredOwed);
    }

    /* 3. Interleaving: old DPC in flight claims oldGen; before L, rebind + fresh ISR writes newGen into
     *    PendingAckGen. Old DPC suppresses without disturbing new PendingAckGen; next DPC delivers once;
     *    a third DPC delivers nothing (zero double-delivery). */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 1u);
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 1; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0xA300;
    req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    displayed = 0xA300; pending = 0;
    CHECK(Bc250OtgAckIsr(&d.Otg[1]));
    before_section = BeforeSectionRebindAndAckOtg1;
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 0 && w.Source[1].DesiredOwed && d.Otg[1].PendingAckGen == d.Otg[1].RouteGen);
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 1 && reported_target == 0x250004u && !w.Source[1].DesiredOwed && d.Otg[1].PendingAckGen == 0);

    /* 4. Post-sample retarget under L with SAME SourceId and SAME PrimarySequence: suppressed before MPO3/Notify. */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 1u);
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 1; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0xA400;
    req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    Bc250Mpo3Flipped(&w.Source[1].Mpo3, 0xA400, 505, 0);
    displayed = 0xA400; pending = 0;
    CHECK(Bc250OtgAckIsr(&d.Otg[1]));
    before_section = BeforeSectionRetargetOtg1;
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 0 && mpo_reports == 0 && w.Source[1].DesiredOwed && w.Source[1].Mpo3.PendingValid);
    /* Next fresh ISR on new target 0x250003 succeeds. */
    CHECK(Bc250OtgAckIsr(&d.Otg[1]));
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(mpo_reports == 1 && mpo_target == 0x250003u && mpo_id == 505 && !w.Source[1].DesiredOwed);

    /* 5. Phoenix revoke + re-admit of SAME panel after DPC sample (same TargetId, SourceId, PrimarySequence):
     *    stale report rejected under L; fresh post-re-admit ACK delivered once; HwAccessLost also rejected. */
    Setup(&d, &w, 0);
    d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 0; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0xA500;
    req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    displayed = 0xA500; pending = 0;
    CHECK(Bc250OtgAckIsr(&d.Otg[0]));
    before_section = BeforeSectionPhoenixRevokeReadmit;
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 0 && w.Source[0].DesiredOwed);
    /* Fresh ACK after re-admit delivers exactly once. */
    CHECK(Bc250OtgAckIsr(&d.Otg[0]));
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 1 && reported_target == 0x250001u && !w.Source[0].DesiredOwed);
    /* HwAccessLost after sample suppresses under L even if RouteGen was not yet bumped. */
    req.PrimaryAddress.QuadPart = 0xA510; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    displayed = 0xA510; pending = 0;
    CHECK(Bc250OtgAckIsr(&d.Otg[0]));
    before_section = BeforeSectionPhoenixHwLost;
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 1 && w.Source[0].DesiredOwed);

    /* 6. Monotonic RouteGen wrap: 0xFFFFFFFF -> 1 (skips 0), and signed-negative token 0x80000000 works. */
    Setup(&d, &w, 0);
    d.Otg[0].RouteGen = (LONG)0xFFFFFFFFu;
    Bc250OtgInvalidateEpoch(d.Otg, 0u);
    CHECK(d.Otg[0].RouteGen == 1);
    d.Otg[0].RouteGen = (LONG)0x80000000u;
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 0; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0xA600;
    req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    displayed = 0xA600; pending = 0;
    CHECK(Bc250OtgAckIsr(&d.Otg[0]) && d.Otg[0].PendingAckGen == (LONG)0x80000000u);
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 1 && !w.Source[0].DesiredOwed);

    /* 7. Disabled VSync with owed flip only on OTG 1 while OTG 0 is idle: only OTG 1 drains, OTG 0 stays silent. */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 1u);
    w.VSyncEnabled = 0;
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 1; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0xA700;
    req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && !w.Source[0].DesiredOwed && w.Source[1].DesiredOwed);
    displayed = 0xA700; pending = 0;
    CHECK(Bc250OtgAckIsr(&d.Otg[0]) && Bc250OtgAckIsr(&d.Otg[1]));
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 1 && reported_target == 0x250002u && !w.Source[1].DesiredOwed);

    /* 8. Software timer VSync on Phoenix inherited GOP (VidPnFlipEnabled == 0, hardware not admitted):
     *    WddmVSyncDpcTick must still deliver for the bound target without requiring WddmOtgHardwareActive,
     *    while hardware ACK loss under L still suppresses WddmDcnVsync. */
    Setup(&d, &w, 0);
    d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
    d.VidPnFlipEnabled = 0;
    hw_otg_active = FALSE;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    {
        KDPC dummyDpc = 0;
        irq = DISPATCH_LEVEL; WddmVSyncDpcTick(&dummyDpc, &d, NULL, NULL); irq = 0;
        CHECK(reports == 1 && reported_target == 0x250001u && d.Otg[0].SoftwareLastQpc.QuadPart > 0);
    }
    /* 9. Render-only restart clears stale OTG bindings from an earlier display start. */
    w.SourceCount = 0u;
    WddmBindInitialOtg(&d, &w);
    CHECK(d.OtgActiveMask == 0 && !Bc250OtgIsBound(&d.Otg[0]) && d.Otg[0].RouteGen != 0);

    /* 10. Detached adapter (WddmStop clears Device->Wddm after DPC claims ACK and before L):
     *     WddmNotifyRoutine must suppress the OTG report -> zero notifications, zero pairing/DPC, zero retire. */
    Setup(&d, &w, 0);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 0; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0xA800;
    req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
    displayed = 0xA800; pending = 0;
    CHECK(Bc250OtgAckIsr(&d.Otg[0]));
    before_section = BeforeSectionDetachWddm;
    {
        unsigned r0 = reports, p0 = pairedVsyncReports, d0 = dpcs;
        LONG vr0 = w.VSyncReports, or0 = w.OwedReported;
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(d.Wddm == NULL);
        d.Wddm = &w; /* restore fixture pointer */
        CHECK(reports == r0 && pairedVsyncReports == p0 && dpcs == d0);
        CHECK(w.VSyncReports == vr0 && w.OwedReported == or0 && w.Source[0].DesiredOwed);
    }

    /* 11. Same detach race for software VSync timer (WddmVSyncDpcTick): WddmStop clears Device->Wddm after
     *     the timer DPC enters and before WddmNotifyRoutine runs under L -> zero reports, pairing, or retire. */
    Setup(&d, &w, 0);
    d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
    d.VidPnFlipEnabled = 0;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    memset(&req, 0, sizeof(req));
    req.VidPnSourceId = 0; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.PrimaryAddress.QuadPart = 0xA900;
    req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
    before_section = BeforeSectionDetachWddm;
    {
        KDPC dummyDpc = 0;
        unsigned r0 = reports, p0 = pairedVsyncReports, d0 = dpcs;
        LONG vr0 = w.VSyncReports, or0 = w.OwedReported;
        irq = DISPATCH_LEVEL; WddmVSyncDpcTick(&dummyDpc, &d, NULL, NULL); irq = 0;
        CHECK(d.Wddm == NULL);
        d.Wddm = &w; /* restore fixture pointer */
        CHECK(reports == r0 && pairedVsyncReports == p0 && dpcs == d0);
        CHECK(w.VSyncReports == vr0 && w.OwedReported == or0 && w.Source[0].DesiredOwed);
    }
}

static void SetOtgScan(ULONG k, LONGLONG addr, int pend, int blank)
{
    CHECK(k < BC250_OTG_COUNT);
    otg_displayed[k] = addr;
    otg_pending[k] = pend;
    otg_plane_blanked[k] = blank;
}

static void CloneVsync(BC250_DEVICE *d, ULONG k)
{
    CHECK(Bc250OtgAckIsr(&d->Otg[k]));
    irq = DISPATCH_LEVEL; WddmDcnVsync(d); irq = 0;
}

static void BeforeSectionStopResumeOtg1(BC250_DEVICE *d)
{
    Bc250OtgSetRunning(d->Otg, 1u, FALSE);
    Bc250OtgSetRunning(d->Otg, 1u, TRUE);
}

static void BeforeSectionStopOtg1State(BC250_DEVICE *d)
{
    /* Isolate WddmNotifyOtgStaleLocked's running-state check from RouteGen advancement. */
    d->Otg[1].State = BC250_OTG_STOPPED;
}

static void BeforeSectionArmRetirePrev(BC250_DEVICE *d)
{
    /* Arm RetireOwed == PreviousPrimaryAddress (0x1000) before L to prove !HeldBack blocks false retirement. */
    d->Wddm->Source[0].RetireOwed = TRUE;
    d->Wddm->Source[0].RetireAddress.QuadPart = 0x1000;
}

typedef struct _TEST_OTG_RUNNING {
    BC250_DEVICE *Device;
    ULONG OtgIndex;
    BOOLEAN Running;
} TEST_OTG_RUNNING;

static BOOLEAN TestOtgSetRunningLocked(PVOID ctx)
{
    const TEST_OTG_RUNNING *r = (const TEST_OTG_RUNNING *)ctx;
    CHECK(in_lock);
    Bc250OtgSetRunning(r->Device->Otg, r->OtgIndex, r->Running);
    return TRUE;
}

static BOOLEAN TestOtgSetRunning(BC250_DEVICE *d, ULONG otgIndex, BOOLEAN running)
{
    TEST_OTG_RUNNING req;
    BOOLEAN returned = FALSE;
    req.Device = d; req.OtgIndex = otgIndex; req.Running = running;
    return (NT_SUCCESS(TestSync(d->Dxgk.DeviceHandle, TestOtgSetRunningLocked, &req, 0u, &returned)) &&
            returned) ? TRUE : FALSE;
}

/* Step 5b: clone-group flip completion across shared-source OTGs with independent per-OTG scanout/pending/blank
 * states, running/stopped gating, previous-address fallback and stale-previous suppression, MPO3/blanked/RetireOwed
 * hold-back, ping-pong (normal and slow-clone overwrite), 2->1 and 3->2 hang prevention, all-stopped resume,
 * retarget/flush latch clearing, delayed slow-OTG ACK isolation, unknown-mapping fail-closed, and fail-closed
 * sync-failure handling + recovery for WddmOtgInvalidateEpoch / WddmOtgFlushPendingInvalidations. */
static void CloneCompletion5b(void)
{
    BC250_WDDM w;
    BC250_DEVICE d;
    DXGKARG_SETVIDPNSOURCEADDRESS req;
    unsigned r0, p0, d0;
    ULONG gen = 0u, seqB;
    LONG gen1, gen1b;

    /* 1. Two running clones on source 0: OTG 0 holds back with previous A, OTG 1 retires B and clears latches. */
    Setup(&d, &w, 0); otg_scan_split = 1;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
    CHECK(Bc250OtgIsBound(&d.Otg[0]) && Bc250OtgIsRunning(&d.Otg[0]));
    CHECK(Bc250OtgIsBound(&d.Otg[1]) && Bc250OtgIsRunning(&d.Otg[1]));
    memset(&req, 0, sizeof(req));
    req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
    req.PrimaryAddress.QuadPart = 0xB100;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
    SetOtgScan(0u, 0xB100, 0, 0); SetOtgScan(1u, 0x1000, 1, 0);
    CloneVsync(&d, 0u);
    CHECK(reports == 1u && reported == 0x1000 && reported_target == 0x250001u);
    CHECK(w.Source[0].DesiredOwed && w.OwedReported == 0);
    CHECK(Bc250OtgLatchedMatches(&d.Otg[0], (ULONG)w.Source[0].PrimarySequence) && !Bc250OtgHasLatched(&d.Otg[1]));
    CloneVsync(&d, 0u);
    CHECK(reports == 2u && reported == 0x1000 && w.Source[0].DesiredOwed && w.OwedReported == 0);
    SetOtgScan(1u, 0xB100, 0, 0);
    CloneVsync(&d, 1u);
    CHECK(reports == 3u && reported == 0xB100 && reported_target == 0x250002u && !w.Source[0].DesiredOwed && w.OwedReported == 1);
    CHECK(!Bc250OtgHasLatched(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[1]));

    /* 2. Stale-previous suppression: same-address B->B and immediate flip must never report stale A; flush clears latches. */
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
    r0 = reports; CloneVsync(&d, 0u);
    CHECK(reports == r0 && reported != 0x1000 && w.Source[0].DesiredOwed);
    CHECK(Bc250OtgLatchedMatches(&d.Otg[0], (ULONG)w.Source[0].PrimarySequence));
    CloneVsync(&d, 1u);
    CHECK(reports == r0 + 1u && reported == 0xB100 && !w.Source[0].DesiredOwed);
    CHECK(!Bc250OtgHasLatched(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[1]));
    /* Also test same-address flip through WddmFlipPublish (format/VRR change sets changed=TRUE with prev==next). */
    req.PrimaryAddress.QuadPart = 0xB110; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    SetOtgScan(0u, 0xB110, 0, 0); SetOtgScan(1u, 0xB110, 0, 0);
    CloneVsync(&d, 0u); CloneVsync(&d, 1u);
    CHECK(!w.Source[0].DesiredOwed && w.Source[0].PreviousPrimaryAddress.QuadPart == 0);
    w.Source[0].PreviousPrimaryAddress.QuadPart = 0x1000;
    w.Source[0].PrimaryNeedsRestore = TRUE;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
    CHECK(w.Source[0].PreviousPrimaryAddress.QuadPart == 0);
    r0 = reports; CloneVsync(&d, 0u);
    CHECK(reports == r0 && w.Source[0].DesiredOwed);
    CloneVsync(&d, 1u); CHECK(reports == r0 + 1u && reported == 0xB110 && !w.Source[0].DesiredOwed);
    /* An owed flip that goes back to the earlier address leaves no previous address: that address is Desired now. */
    req.PrimaryAddress.QuadPart = 0xB120; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    CHECK(w.Source[0].DesiredOwed && w.Source[0].PreviousPrimaryAddress.QuadPart == 0xB110);
    req.PrimaryAddress.QuadPart = 0xB110; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    CHECK(w.Source[0].DesiredOwed && w.Source[0].PreviousPrimaryAddress.QuadPart == 0);
    SetOtgScan(0u, 0xB110, 0, 0); SetOtgScan(1u, 0xB110, 0, 0);
    CloneVsync(&d, 0u); CloneVsync(&d, 1u);
    CHECK(!w.Source[0].DesiredOwed);
    /* Immediate flip clears PreviousPrimaryAddress so later same-address flip suppresses instead of leaking stale A. */
    req.PrimaryAddress.QuadPart = 0xB120; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    req.Flags.Value = 0; req.Flags.FlipImmediate = 1; req.PrimaryAddress.QuadPart = 0xB130;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && !w.Source[0].DesiredOwed);
    SetOtgScan(0u, 0xB130, 0, 0); SetOtgScan(1u, 0xB130, 0, 0);
    CloneVsync(&d, 0u); CHECK(reported == 0xB130);
    req.Flags.Value = 0; req.Flags.FlipOnNextVSync = 1;
    CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
    r0 = reports; CloneVsync(&d, 0u);
    CHECK(reports == r0 && reported == 0xB130 && w.Source[0].DesiredOwed);
    CloneVsync(&d, 1u); CHECK(reports == r0 + 1u && reported == 0xB130 && !w.Source[0].DesiredOwed);
    req.PrimaryAddress.QuadPart = 0xB140; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    SetOtgScan(0u, 0xB140, 0, 0); SetOtgScan(1u, 0xB130, 1, 0);
    CloneVsync(&d, 0u); CHECK(Bc250OtgHasLatched(&d.Otg[0]));
    WddmFlipFlushed(&d);
    CHECK(!w.Source[0].DesiredOwed && !Bc250OtgHasLatched(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[1]));

    /* 3. Ping-pong A->B->A: normal retirement and slow-clone overwrite while OTG 0 latched B. */
    Setup(&d, &w, 0); otg_scan_split = 1;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
    memset(&req, 0, sizeof(req)); req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
    req.PrimaryAddress.QuadPart = 0xB200; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    SetOtgScan(0u, 0xB200, 0, 0); SetOtgScan(1u, 0x1000, 1, 0);
    CloneVsync(&d, 0u); CHECK(reports == 1u && reported == 0x1000 && w.Source[0].DesiredOwed);
    SetOtgScan(1u, 0xB200, 0, 0);
    CloneVsync(&d, 1u); CHECK(reports == 2u && reported == 0xB200 && !w.Source[0].DesiredOwed);
    req.PrimaryAddress.QuadPart = 0x1000; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    SetOtgScan(0u, 0x1000, 0, 0); SetOtgScan(1u, 0xB200, 1, 0);
    CloneVsync(&d, 0u); CHECK(reports == 3u && reported == 0xB200 && w.Source[0].DesiredOwed);
    SetOtgScan(1u, 0x1000, 0, 0);
    CloneVsync(&d, 1u); CHECK(reports == 4u && reported == 0x1000 && !w.Source[0].DesiredOwed);
    req.PrimaryAddress.QuadPart = 0xB200; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    seqB = (ULONG)w.Source[0].PrimarySequence; SetOtgScan(0u, 0xB200, 0, 0); SetOtgScan(1u, 0x1000, 1, 0);
    CloneVsync(&d, 0u); CHECK(Bc250OtgLatchedMatches(&d.Otg[0], seqB) && w.Source[0].DesiredOwed);
    req.PrimaryAddress.QuadPart = 0x1000; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    SetOtgScan(0u, 0xB200, 1, 0); SetOtgScan(1u, 0x1000, 0, 0);
    CHECK(!Bc250OtgLatchedMatches(&d.Otg[0], (ULONG)w.Source[0].PrimarySequence));
    r0 = reports; CloneVsync(&d, 1u);
    CHECK(w.Source[0].DesiredOwed && Bc250OtgLatchedMatches(&d.Otg[1], (ULONG)w.Source[0].PrimarySequence));
    CHECK(reports == r0 || reported == 0xB200);
    SetOtgScan(0u, 0x1000, 0, 0);
    CloneVsync(&d, 0u);
    CHECK(reported == 0x1000 && reported_target == 0x250001u && !w.Source[0].DesiredOwed);
    CHECK(!Bc250OtgHasLatched(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[1]));

    /* 4. Bc250OtgSetRunning under L clears latches & advances epoch; stopped OTG emits no VSync & does not block (2->1). */
    Setup(&d, &w, 0); otg_scan_split = 1;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
    memset(&req, 0, sizeof(req)); req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
    req.PrimaryAddress.QuadPart = 0xB300; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    SetOtgScan(0u, 0xB300, 0, 0); SetOtgScan(1u, 0xB300, 0, 0);
    CloneVsync(&d, 0u); CHECK(Bc250OtgLatchedMatches(&d.Otg[0], (ULONG)w.Source[0].PrimarySequence));
    CHECK(TestOtgSetRunning(&d, 0u, FALSE));
    CHECK(Bc250OtgIsBound(&d.Otg[0]) && !Bc250OtgIsRunning(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[0]));
    CHECK(TestOtgSetRunning(&d, 0u, TRUE));
    CHECK(Bc250OtgIsRunning(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[0]));
    CloneVsync(&d, 1u);
    CHECK(w.Source[0].DesiredOwed && !Bc250OtgHasLatched(&d.Otg[0]) && Bc250OtgLatchedMatches(&d.Otg[1], (ULONG)w.Source[0].PrimarySequence));
    gen1 = d.Otg[1].RouteGen; r0 = reports;
    CHECK(Bc250OtgAckIsr(&d.Otg[1]));
    before_section = BeforeSectionStopResumeOtg1;
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == r0 && d.Otg[1].RouteGen != gen1 && w.Source[0].DesiredOwed && !Bc250OtgHasLatched(&d.Otg[1]));
    /* Post-sample stop under L with unchanged RouteGen: WddmNotifyOtgStaleLocked suppresses STOPPED OTG. */
    r0 = reports; p0 = pairedVsyncReports; d0 = dpcs;
    CHECK(Bc250OtgAckIsr(&d.Otg[1]));
    before_section = BeforeSectionStopOtg1State;
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == r0 && pairedVsyncReports == p0 && dpcs == d0 && w.Source[0].DesiredOwed);
    d.Otg[1].State = BC250_OTG_RUNNING;
    gen1b = d.Otg[1].RouteGen; CHECK(Bc250OtgAckIsr(&d.Otg[1]));
    CHECK(TestOtgSetRunning(&d, 1u, FALSE));
    CHECK(d.Otg[1].RouteGen != gen1b && d.Otg[1].PendingAckGen == 0 && !Bc250OtgIsRunning(&d.Otg[1]));
    CHECK(Bc250OtgFindByTarget(d.Otg, (ULONG)d.OtgActiveMask, 0x250002u) == 1);
    r0 = reports; p0 = pairedVsyncReports; d0 = dpcs;
    d.Otg[1].PendingAckGen = d.Otg[1].RouteGen;
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == r0 && pairedVsyncReports == p0 && dpcs == d0 && w.Source[0].DesiredOwed);
    CloneVsync(&d, 0u);
    CHECK(reports == r0 + 1u && reported == 0xB300 && reported_target == 0x250001u && !w.Source[0].DesiredOwed);

    /* 5. Software timer skips stopped OTG; all-stopped -> resume-1 retires without waiting for stopped sibling. */
    Setup(&d, &w, 0); otg_scan_split = 1; d.VidPnFlipEnabled = 0;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
    CHECK(TestOtgSetRunning(&d, 1u, FALSE));
    {
        KDPC dummyDpc = 0;
        irq = DISPATCH_LEVEL; WddmVSyncDpcTick(&dummyDpc, &d, NULL, NULL); irq = 0;
        CHECK(reports == 1u && reported_target == 0x250001u && d.Otg[0].SoftwareLastQpc.QuadPart > 0 && d.Otg[1].SoftwareLastQpc.QuadPart == 0);
    }
    Setup(&d, &w, 0); otg_scan_split = 1;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
    memset(&req, 0, sizeof(req)); req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
    req.PrimaryAddress.QuadPart = 0xB400; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    SetOtgScan(0u, 0xB400, 0, 0); SetOtgScan(1u, 0xB400, 0, 0);
    CHECK(TestOtgSetRunning(&d, 0u, FALSE)); CHECK(TestOtgSetRunning(&d, 1u, FALSE));
    d.Otg[0].PendingAckGen = d.Otg[0].RouteGen; d.Otg[1].PendingAckGen = d.Otg[1].RouteGen;
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 0u && w.Source[0].DesiredOwed);
    CHECK(TestOtgSetRunning(&d, 1u, TRUE));
    CloneVsync(&d, 1u);
    CHECK(reports == 1u && reported == 0xB400 && reported_target == 0x250002u && !w.Source[0].DesiredOwed);

    /* 6. VSyncEnabled == 0 suppresses held-back clone OTG while latching, then drains on final OTG. */
    Setup(&d, &w, 0); otg_scan_split = 1; w.VSyncEnabled = 0;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
    memset(&req, 0, sizeof(req)); req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
    req.PrimaryAddress.QuadPart = 0xB500; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    SetOtgScan(0u, 0xB500, 0, 0); SetOtgScan(1u, 0x1000, 1, 0);
    CloneVsync(&d, 0u);
    CHECK(reports == 0u && pairedVsyncReports == 0u && dpcs == 0u && w.Source[0].DesiredOwed);
    CHECK(Bc250OtgLatchedMatches(&d.Otg[0], (ULONG)w.Source[0].PrimarySequence));
    SetOtgScan(1u, 0xB500, 0, 0);
    CloneVsync(&d, 1u);
    CHECK(reports == 1u && reported == 0xB500 && reported_target == 0x250002u && !w.Source[0].DesiredOwed);
    CHECK(pairedVsyncReports == 1u && dpcs == 1u && !Bc250OtgHasLatched(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[1]));

    /* 7. MPO3 clone hold-back: CurrentValid==0 emits empty MPO2 on OTG 0; CurrentValid==1 keeps previous PresentId. */
    {
        DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 set;
        DXGK_MULTIPLANE_OVERLAY_PLANE3 plane, *planes[1];
        DXGK_PRIMARYCONTEXTDATA data, *contexts[1];
        BC250_WDDM_OBJECT desktop;
        Setup(&d, &w, 0); otg_scan_split = 1; Mpo3Desktop(&desktop);
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
        memset(&set, 0, sizeof(set)); memset(&plane, 0, sizeof(plane)); memset(&data, 0, sizeof(data));
        Mpo3Attributes(&plane.PlaneAttributes);
        planes[0] = &plane; contexts[0] = &data;
        data.hAllocation = &desktop; data.SegmentId = BC250_WDDM_SEGMENT_VRAM; data.SegmentAddress.QuadPart = 0x20000;
        set.PlaneCount = 1u; set.ppPlanes = planes;
        plane.InputFlags.Enabled = 1; plane.InputFlags.FlipOnNextVSync = 1; plane.PresentId = 200ull;
        plane.ContextCount = 1u; plane.ppContextData = contexts;
        CHECK(Flip3(&d, &set) == STATUS_SUCCESS && w.Source[0].DesiredOwed && w.Source[0].Mpo3.PendingValid == 1u && w.Source[0].Mpo3.CurrentValid == 0u);
        SetOtgScan(0u, 0x20000, 0, 0); SetOtgScan(1u, 0x1000, 1, 0);
        CloneVsync(&d, 0u);
        CHECK(mpo_empty == 1u && mpo_reports == 0u && mpo_target == 0x250001u && w.Source[0].Mpo3.PendingValid == 1u && w.Source[0].DesiredOwed);
        SetOtgScan(1u, 0x20000, 0, 0);
        CloneVsync(&d, 1u);
        CHECK(mpo_reports == 1u && mpo_id == 200ull && mpo_target == 0x250002u && w.Source[0].Mpo3.PendingValid == 0u && !w.Source[0].DesiredOwed);
        plane.PresentId = 201ull; data.SegmentAddress.QuadPart = 0x30000;
        CHECK(Flip3(&d, &set) == STATUS_SUCCESS && w.Source[0].DesiredOwed && w.Source[0].Mpo3.PendingValid == 1u);
        SetOtgScan(0u, 0x30000, 0, 0); SetOtgScan(1u, 0x20000, 1, 0);
        CloneVsync(&d, 0u);
        CHECK(mpo_reports == 2u && mpo_id == 200ull && mpo_target == 0x250001u && w.Source[0].Mpo3.PendingValid == 1u && w.Source[0].DesiredOwed);
        SetOtgScan(1u, 0x30000, 0, 0);
        CloneVsync(&d, 1u);
        CHECK(mpo_reports == 3u && mpo_id == 201ull && mpo_target == 0x250002u && w.Source[0].Mpo3.PendingValid == 0u && !w.Source[0].DesiredOwed);
        CHECK(!Bc250OtgHasLatched(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[1]));
    }

    /* 8. Blanked plane & RetireOwed with 2 clones: OTG 0 held back does not retire or bump OwedRetired; OTG 1 bumps once. */
    Setup(&d, &w, 0); otg_scan_split = 1;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
    memset(&req, 0, sizeof(req)); req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
    req.PrimaryAddress.QuadPart = 0xB600; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    /* Concurrent RetireOwed matching PreviousPrimaryAddress (0x1000) must NOT retire on held-back OTG 0! */
    SetOtgScan(0u, 0x1000, 1, 1); SetOtgScan(1u, 0x1000, 1, 1);
    before_section = BeforeSectionArmRetirePrev;
    CloneVsync(&d, 0u);
    CHECK(reports == 1u && reported == 0x1000 && w.Source[0].DesiredOwed && w.Source[0].RetireOwed && w.OwedReported == 0 && w.OwedRetired == 0);
    w.Source[0].RetireOwed = FALSE;
    CloneVsync(&d, 1u);
    CHECK(reports == 2u && reported == 0xB600 && !w.Source[0].DesiredOwed && w.OwedReported == 1 && w.OwedRetired == 1);
    /* Pure RetireOwed (!DesiredOwed) after writer bridge already retired the app surface completes on first OTG. */
    SetOtgScan(0u, 0x1000, 0, 0); SetOtgScan(1u, 0x1000, 0, 0);
    req.PrimaryAddress.QuadPart = 0xB610; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    CHECK(Begin(&d, &gen)); hardware_result = STATUS_ACCESS_DENIED;
    CHECK(End(&d, gen, FALSE) == STATUS_ACCESS_DENIED); hardware_result = STATUS_SUCCESS;
    CHECK(w.Source[0].RetireOwed && !w.Source[0].DesiredOwed);
    CloneVsync(&d, 0u); CHECK(!w.Source[0].RetireOwed && reported == 0xB610 && w.OwedRetired == 2 && w.OwedReported == 2);

    /* 9. 3->2 hang prevention (STOPPED 3rd clone does not block AllRunningLatched; unbind clears latches) & retarget. */
    Setup(&d, &w, 0); otg_scan_split = 1;
    w.SourceCount = 2u;
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 2u, 0x250003u, 0u);
    memset(&req, 0, sizeof(req)); req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
    req.PrimaryAddress.QuadPart = 0xB700; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    SetOtgScan(0u, 0xB700, 0, 0); SetOtgScan(1u, 0xB700, 0, 0); SetOtgScan(2u, 0x1000, 1, 0);
    CloneVsync(&d, 0u); CHECK(reports == 1u && reported == 0x1000 && w.Source[0].DesiredOwed);
    /* Stop OTG 2 (still BOUND in ActiveMask, STOPPED state) -> latches cleared, then OTG 1 + OTG 0 retire without OTG 2! */
    CHECK(TestOtgSetRunning(&d, 2u, FALSE));
    CHECK(Bc250OtgIsBound(&d.Otg[2]) && !Bc250OtgIsRunning(&d.Otg[2]) && !Bc250OtgHasLatched(&d.Otg[0]));
    CloneVsync(&d, 1u); CHECK(reports == 2u && reported == 0x1000 && w.Source[0].DesiredOwed);
    CloneVsync(&d, 0u); CHECK(reports == 3u && reported == 0xB700 && !w.Source[0].DesiredOwed);
    /* Retarget OTG 1 from source 0 -> source 1 clears remaining source-0 latch on OTG 0. */
    Bc250OtgUnbind(d.Otg, &d.OtgActiveMask, 2u);
    req.PrimaryAddress.QuadPart = 0xB800; CHECK(Flip(&d, &req) == STATUS_SUCCESS);
    SetOtgScan(0u, 0xB800, 0, 0); SetOtgScan(1u, 0xB700, 1, 0);
    CloneVsync(&d, 0u); CHECK(Bc250OtgLatchedMatches(&d.Otg[0], (ULONG)w.Source[0].PrimarySequence) && w.Source[0].DesiredOwed);
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 1u);
    CHECK(Bc250OtgIsBound(&d.Otg[1]) && Bc250OtgIsRunning(&d.Otg[1]) && !Bc250OtgHasLatched(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[1]));
    CloneVsync(&d, 0u); CHECK(reported == 0xB800 && reported_target == 0x250001u && !w.Source[0].DesiredOwed);

    /* 10. Delayed slow-OTG ACK isolation: slow OTG 1 ACKs on A (0x1000), flip B (0xB900), fast OTG 0 latches B
     *     while slow OTG 1 stays on A (pending=0 and 1), single DPC consumes both ACKs for VSyncEnabled=0 and 1. */
    {
        unsigned enabled, slow_pend;
        for (enabled = 0u; enabled <= 1u; enabled++) {
            for (slow_pend = 0u; slow_pend <= 1u; slow_pend++) {
                Setup(&d, &w, 0); otg_scan_split = 1;
                w.VSyncEnabled = (LONG)enabled;
                Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
                Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
                SetOtgScan(0u, 0x1000, 0, 0); SetOtgScan(1u, 0x1000, 0, 0);
                CHECK(Bc250OtgAckIsr(&d.Otg[1]));
                memset(&req, 0, sizeof(req));
                req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
                req.PrimaryAddress.QuadPart = 0xB900;
                CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
                SetOtgScan(0u, 0xB900, 0, 0);
                SetOtgScan(1u, 0x1000, (int)slow_pend, 0);
                CHECK(Bc250OtgAckIsr(&d.Otg[0]));
                irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
                CHECK(w.Source[0].DesiredOwed && w.OwedReported == 0);
                CHECK(Bc250OtgLatchedMatches(&d.Otg[0], (ULONG)w.Source[0].PrimarySequence) && !Bc250OtgHasLatched(&d.Otg[1]));
                if (enabled == 0u) {
                    CHECK(reports == 0u);
                } else {
                    CHECK(reports == 2u && history_n == 2u && history[0] == 0x1000 && history[1] == 0x1000 &&
                          history_target[0] == 0x250001u && history_target[1] == 0x250002u);
                }
                /* Slow OTG 1 now latches B and retires 0xB900 exactly once. */
                SetOtgScan(1u, 0xB900, 0, 0);
                CloneVsync(&d, 1u);
                CHECK(!w.Source[0].DesiredOwed && w.OwedReported == 1 &&
                      reported == 0xB900 && reported_target == 0x250002u);
                CHECK(!Bc250OtgHasLatched(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[1]));
            }
        }
        /* Single-output control: no extra pending read per VSync. */
        Setup(&d, &w, 0); otg_scan_split = 1;
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
        SetOtgScan(0u, 0x1000, 0, 0);
        memset(&req, 0, sizeof(req));
        req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
        req.PrimaryAddress.QuadPart = 0xB910;
        CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
        SetOtgScan(0u, 0xB910, 0, 0);
        otg_pending_samples[0] = 0u;
        CloneVsync(&d, 0u);
        CHECK(!w.Source[0].DesiredOwed && w.OwedReported == 1 && otg_pending_samples[0] == 1u);
        w.VSyncEnabled = 0;
        CloneVsync(&d, 0u);
        CHECK(otg_pending_samples[0] == 1u);
    }

    /* 11. Independent per-OTG blank state and unknown-mapping fail-closed. */
    {
        unsigned enabled;
        for (enabled = 0u; enabled <= 1u; enabled++) {
            Setup(&d, &w, 0); otg_scan_split = 1;
            w.VSyncEnabled = (LONG)enabled;
            Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
            Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
            memset(&req, 0, sizeof(req));
            req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
            req.PrimaryAddress.QuadPart = 0xB920;
            CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
            SetOtgScan(0u, 0x1000, 1, 1); /* OTG 0 blanked */
            SetOtgScan(1u, 0x1000, 1, 0); /* OTG 1 unblanked, still on A */
            CloneVsync(&d, 0u);
            CHECK(w.Source[0].DesiredOwed && w.OwedReported == 0 &&
                  Bc250OtgLatchedMatches(&d.Otg[0], (ULONG)w.Source[0].PrimarySequence) &&
                  !Bc250OtgHasLatched(&d.Otg[1]));
            r0 = reports;
            CloneVsync(&d, 1u);
            CHECK(w.Source[0].DesiredOwed && w.OwedReported == 0 && !Bc250OtgHasLatched(&d.Otg[1]));
            if (enabled == 0u) CHECK(reports == r0);
            else CHECK(reports == r0 + 1u && reported == 0x1000 && reported_target == 0x250002u);
            SetOtgScan(1u, 0xB920, 0, 0);
            CloneVsync(&d, 1u);
            CHECK(!w.Source[0].DesiredOwed && w.OwedReported == 1 &&
                  reported == 0xB920 && reported_target == 0x250002u);
        }
        /* Unknown mapping on OTG 1 fails closed: cannot prove completion or blank, increments read-failure counter. */
        Setup(&d, &w, 0); otg_scan_split = 1;
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
        memset(&req, 0, sizeof(req));
        req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; req.Flags.FlipOnNextVSync = 1;
        req.PrimaryAddress.QuadPart = 0xB930;
        CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
        SetOtgScan(0u, 0xB930, 0, 0);
        SetOtgScan(1u, 0xB930, 0, 1);
        otg_scan_unknown[1] = 1;
        CloneVsync(&d, 0u);
        CHECK(w.Source[0].DesiredOwed && Bc250OtgLatchedMatches(&d.Otg[0], (ULONG)w.Source[0].PrimarySequence));
        r0 = reports;
        CloneVsync(&d, 1u);
        CHECK(reports == r0 && d.DcnVsyncSkipReadFailure == 1 &&
              w.Source[0].DesiredOwed && w.OwedReported == 0 && !Bc250OtgHasLatched(&d.Otg[1]));
    }

    /* 12. Fail-closed synchronization zero-mutation for WddmOtgInvalidateEpoch and WddmOtgFlushPendingInvalidations. */
    {
        unsigned mode;
        for (mode = 0u; mode < 4u; mode++) {
            BC250_OTG_VSYNC snap0, snap1;
            BOOLEAN ok;
            Setup(&d, &w, 0);
            Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
            Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
            d.Otg[0].LatchedGenToken = 5u;
            d.Otg[1].PendingAckGen = d.Otg[1].RouteGen;
            d.Otg[1].SoftwareLastQpc.QuadPart = 12345;
            snap0 = d.Otg[0]; snap1 = d.Otg[1];
            if (mode == 0u) sync_refusals = 1u;
            else if (mode == 1u) sync_no_callback = 1;
            else if (mode == 2u) d.Dxgk.DxgkCbSynchronizeExecution = NULL;
            else irq = TEST_DIRQL;
            ok = WddmOtgInvalidateEpoch(&d, 1u);
            irq = 0;
            CHECK(!ok);
            CHECK(d.Otg[1].EpochInvalidationPending == 1 && Bc250OtgInvalidationPending(&d.Otg[1]) &&
                  Bc250OtgAnyInvalidationPending(d.Otg));
            snap1.EpochInvalidationPending = 1;
            CHECK(memcmp(&d.Otg[0], &snap0, sizeof(snap0)) == 0);
            CHECK(memcmp(&d.Otg[1], &snap1, sizeof(snap1)) == 0);
            /* Failing flush in the same mode also keeps EpochInvalidationPending == 1 with zero other mutation. */
            if (mode == 0u) sync_refusals = 1u;
            else if (mode == 1u) sync_no_callback = 1;
            else if (mode == 2u) d.Dxgk.DxgkCbSynchronizeExecution = NULL;
            else irq = TEST_DIRQL;
            ok = WddmOtgFlushPendingInvalidations(&d);
            irq = 0;
            CHECK(!ok);
            CHECK(memcmp(&d.Otg[0], &snap0, sizeof(snap0)) == 0);
            CHECK(memcmp(&d.Otg[1], &snap1, sizeof(snap1)) == 0);
        }
        /* Out-of-range and NULL arguments also return FALSE with zero mutation. */
        Setup(&d, &w, 0);
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
        d.Otg[0].LatchedGenToken = 5u;
        d.Otg[1].PendingAckGen = d.Otg[1].RouteGen;
        d.Otg[1].SoftwareLastQpc.QuadPart = 12345;
        {
            BC250_OTG_VSYNC snap0 = d.Otg[0], snap1 = d.Otg[1];
            LONG g1 = d.Otg[1].RouteGen;
            unsigned s0 = syncs;
            CHECK(!WddmOtgInvalidateEpoch(NULL, 1u));
            CHECK(!WddmOtgInvalidateEpoch(&d, BC250_OTG_COUNT));
            CHECK(!WddmOtgFlushPendingInvalidations(NULL));
            CHECK(WddmOtgFlushPendingInvalidations(&d) && syncs == s0);
            CHECK(memcmp(&d.Otg[0], &snap0, sizeof(snap0)) == 0);
            CHECK(memcmp(&d.Otg[1], &snap1, sizeof(snap1)) == 0);
            /* Positive control: working synchronization at PASSIVE_LEVEL updates state & clears sibling latches under L. */
            CHECK(WddmOtgInvalidateEpoch(&d, 1u));
            CHECK(d.Otg[1].RouteGen != g1 && d.Otg[1].PendingAckGen == 0 &&
                  d.Otg[1].EpochInvalidationPending == 0 && d.Otg[0].LatchedGenToken == 0u);
            /* Positive control for Bc250OtgSetRunning inside L. */
            g1 = d.Otg[1].RouteGen;
            d.Otg[0].LatchedGenToken = 7u;
            d.Otg[1].PendingAckGen = g1;
            d.Otg[1].SoftwareLastQpc.QuadPart = 54321;
            CHECK(TestOtgSetRunning(&d, 1u, FALSE));
            CHECK(d.Otg[1].State == BC250_OTG_STOPPED && d.Otg[1].RouteGen != g1 &&
                  d.Otg[1].PendingAckGen == 0 && d.Otg[1].SoftwareLastQpc.QuadPart == 0 &&
                  d.Otg[0].LatchedGenToken == 0u);
        }
    }

    /* 13. InvalidateEpochFailClosedAndRecovery: Caller 1 (WddmOtgInvalidateAll) fail-closed gating and recovery. */
    {
        LONG oldGen;
        ULONG sampleSeq;
        DXGKARGCB_NOTIFY_INTERRUPT_DATA vsyncData;
        KDPC dummyDpc = 0;

        Setup(&d, &w, 0);
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
        memset(&req, 0, sizeof(req));
        req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
        req.Flags.FlipOnNextVSync = 1;
        req.PrimaryAddress.QuadPart = 0xC100;
        CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
        displayed = 0xC100; pending = 0;
        oldGen = d.Otg[0].RouteGen;
        sampleSeq = (ULONG)w.Source[0].PrimarySequence;
        d.Otg[0].LatchedGenToken = sampleSeq | 1u;
        CHECK(Bc250OtgAckIsr(&d.Otg[0]) && d.Otg[0].PendingAckGen == oldGen);

        /* Close flip gate before DPC consumes PendingAckGen. */
        d.VidPnFlipEnabled = 0;
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 0u && d.Otg[0].PendingAckGen == oldGen);

        /* Failing sync on WddmOtgInvalidateAll marks EpochInvalidationPending == 1 with zero other mutation. */
        sync_refusals = BC250_OTG_COUNT;
        WddmOtgInvalidateAll(&d);
        CHECK(d.Otg[0].EpochInvalidationPending == 1 && Bc250OtgInvalidationPending(&d.Otg[0]));
        CHECK(d.Otg[0].RouteGen == oldGen && d.Otg[0].PendingAckGen == oldGen &&
              d.Otg[0].LatchedGenToken == (sampleSeq | 1u));

        /* Failing flush keeps fail-closed state untouched. */
        sync_refusals = 1u;
        CHECK(!WddmOtgFlushPendingInvalidations(&d));
        CHECK(d.Otg[0].EpochInvalidationPending == 1 && d.Otg[0].RouteGen == oldGen &&
              d.Otg[0].PendingAckGen == oldGen && d.Otg[0].LatchedGenToken == (sampleSeq | 1u));

        /* Re-open flip gate: non-display DPC WddmDcnVsync with NO fresh ACK must emit 0 reports and leave PendingAckGen untouched. */
        d.VidPnFlipEnabled = 1;
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 0u && w.Source[0].DesiredOwed && d.Otg[0].PendingAckGen == oldGen && d.DcnVsyncStaleEpoch == 0);

        /* Direct WddmDcnVsyncOtg fails closed and increments DcnVsyncStaleEpoch. */
        irq = DISPATCH_LEVEL; WddmDcnVsyncOtg(&d, &w, 0u, oldGen); irq = 0;
        CHECK(reports == 0u && d.DcnVsyncStaleEpoch == 1 && w.Source[0].DesiredOwed);

        /* Direct WddmReportOtgVsync fails closed inside L (WddmNotifyOtgStaleLocked). */
        memset(&vsyncData, 0, sizeof(vsyncData));
        vsyncData.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
        vsyncData.CrtcVsync.VidPnTargetId = 0x250001u;
        vsyncData.CrtcVsync.PhysicalAddress.QuadPart = 0xC100;
        CHECK(!WddmReportOtgVsync(&d, &vsyncData, &w.Source[0], &d.Otg[0], oldGen, sampleSeq, TRUE));
        CHECK(reports == 0u && w.Source[0].DesiredOwed);

        /* Software timer WddmVSyncDpcTick fails closed while EpochInvalidationPending != 0. */
        irq = DISPATCH_LEVEL; WddmVSyncDpcTick(&dummyDpc, &d, NULL, NULL); irq = 0;
        CHECK(reports == 0u && d.Otg[0].SoftwareLastQpc.QuadPart == 0 && w.Source[0].DesiredOwed);

        /* ISR Bc250OtgAckIsr refuses ACK while EpochInvalidationPending != 0. */
        CHECK(!Bc250OtgAckIsr(&d.Otg[0]));
        CHECK(d.Otg[0].PendingAckGen == oldGen);

        /* Recovery without restart: sync recovers -> flush under L advances RouteGen and clears stale state. */
        CHECK(WddmOtgFlushPendingInvalidations(&d));
        CHECK(d.Otg[0].RouteGen != oldGen && d.Otg[0].PendingAckGen == 0 &&
              d.Otg[0].LatchedGenToken == 0u && d.Otg[0].EpochInvalidationPending == 0 &&
              !Bc250OtgAnyInvalidationPending(d.Otg));

        /* Non-display DPC without fresh ACK emits 0 reports; fresh ACK + DPC retires the flip cleanly. */
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 0u && w.Source[0].DesiredOwed);
        CHECK(Bc250OtgAckIsr(&d.Otg[0]) && d.Otg[0].PendingAckGen == d.Otg[0].RouteGen);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 1u && reported == 0xC100 && reported_target == 0x250001u && !w.Source[0].DesiredOwed);

        /* Cloned sibling with EpochInvalidationPending must NOT satisfy Bc250OtgAllRunningLatched. */
        Setup(&d, &w, 0); otg_scan_split = 1;
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 0u, 0x250001u, 0u);
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, 0x250002u, 0u);
        memset(&req, 0, sizeof(req));
        req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
        req.Flags.FlipOnNextVSync = 1;
        req.PrimaryAddress.QuadPart = 0xC200;
        CHECK(Flip(&d, &req) == STATUS_SUCCESS && w.Source[0].DesiredOwed);
        sampleSeq = (ULONG)w.Source[0].PrimarySequence;
        SetOtgScan(0u, 0xC200, 0, 0); SetOtgScan(1u, 0x1000, 1, 0);
        CloneVsync(&d, 0u);
        CHECK(reports == 1u && reported == 0x1000 && reported_target == 0x250001u);
        CHECK(w.Source[0].DesiredOwed && w.OwedReported == 0 && Bc250OtgLatchedMatches(&d.Otg[0], sampleSeq));
        oldGen = d.Otg[0].RouteGen;
        sync_refusals = 1u;
        CHECK(!WddmOtgInvalidateEpoch(&d, 0u));
        CHECK(d.Otg[0].EpochInvalidationPending == 1 && d.Otg[0].RouteGen == oldGen &&
              d.Otg[0].LatchedGenToken == (sampleSeq | 1u));
        /* Sibling OTG 1 ticks on 0xC200: must hold back with PreviousPrimaryAddress while OTG 0 awaits flush. */
        SetOtgScan(1u, 0xC200, 0, 0);
        CloneVsync(&d, 1u);
        CHECK(reports == 2u && reported == 0x1000 && reported_target == 0x250002u);
        CHECK(w.Source[0].DesiredOwed && w.OwedReported == 0);
        CHECK(Bc250OtgLatchedMatches(&d.Otg[1], sampleSeq) && d.Otg[0].LatchedGenToken == (sampleSeq | 1u));
        /* Flush clears OTG 0 + sibling OTG 1 latches, advances OTG 0 RouteGen, and clears pending marker. */
        CHECK(WddmOtgFlushPendingInvalidations(&d));
        CHECK(d.Otg[0].EpochInvalidationPending == 0 && d.Otg[0].RouteGen != oldGen);
        CHECK(!Bc250OtgHasLatched(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[1]));
        /* Fresh post-flush VSyncs on OTG 0 and OTG 1 retire 0xC200 cleanly. */
        CloneVsync(&d, 0u);
        CHECK(reports == 3u && reported == 0x1000 && reported_target == 0x250001u &&
              w.Source[0].DesiredOwed && w.OwedReported == 0);
        CloneVsync(&d, 1u);
        CHECK(reports == 4u && reported == 0xC200 && reported_target == 0x250002u &&
              !w.Source[0].DesiredOwed && w.OwedReported == 1);
        CHECK(!Bc250OtgHasLatched(&d.Otg[0]) && !Bc250OtgHasLatched(&d.Otg[1]));
    }
}

/* P019.6 Pre (6c):
 * 1. MPO3 Check3 -> stop OTG1 -> Flip3 (non-immediate, NoTearing, already-FlipImmediate, and route return).
 * 2. MPO2 (lab) Check2 -> stop OTG1 -> SetAddress2 (FlipImmediate, FlipOnNextVSync route stays gone,
 *    FlipOnNextVSync route returns before DPC -> strictly 1 report in both cases, plus route return).
 * 3. Legacy SetVidPnSourceAddress on stopped OTG (FlipImmediate and FlipOnNextVSync, both DPC orderings).
 * 4. Hotplug active_sources: 1 -> 2 in-flight DirectFlip continuity (KMD keeps accepting source 0 flips
 *    including SharedPrimaryTransition while bc250_direct_flip_reason stands down to FALSE). */
static void CheckStopSetAndHotplugContinuity(void)
{
    BC250_DEVICE d;
    BC250_WDDM w;
    BC250_WDDM_OBJECT desktop;
    DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 ck3;
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 cp3, *cpp3[1];
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 set3;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 p3, *pp3[1];
    DXGK_PRIMARYCONTEXTDATA ctx, *pctx[1];
    DXGKARG_SETVIDPNSOURCEADDRESS flip;
    unsigned hwBefore, dpcBefore;

    Mpo3Desktop(&desktop);

    /* 1. MPO3 Check3 -> stop OTG1 -> Flip3 (both non-immediate and already-FlipImmediate) -> route return. */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    w.Source[1].PrimaryAddress.QuadPart = 0x1000; w.Source[1].PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);

    memset(&ck3, 0, sizeof(ck3)); memset(&cp3, 0, sizeof(cp3));
    cp3.VidPnSourceId = 1u; cp3.hAllocation = &desktop; Mpo3Attributes(&cp3.PlaneAttributes);
    cpp3[0] = &cp3; ck3.PlaneCount = 1u; ck3.ppPlanes = cpp3;
    CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&d, &ck3) == STATUS_SUCCESS && ck3.Supported);

    /* Stop OTG1 between Check3 and Flip3. */
    Bc250OtgSetRunning(d.Otg, 1u, FALSE);

    /* 1a. Non-immediate Flip3 (FlipOnNextVSync = 1, SharedPrimaryTransition = 1):
     *     STATUS_SUCCESS, zero HW write, zero NotifyInterrupt, PendingValid = 0, PrimaryNeedsRestore = TRUE,
     *     FlipConvertedToImmediate = 1, HsyncInterruptCompletion = 0. */
    memset(&ctx, 0, sizeof(ctx));
    ctx.hAllocation = &desktop; ctx.SegmentId = BC250_WDDM_SEGMENT_VRAM; ctx.SegmentAddress.QuadPart = 0x41000;
    pctx[0] = &ctx;
    memset(&p3, 0, sizeof(p3));
    p3.LayerIndex = 0u; p3.PresentId = 9001;
    p3.InputFlags.Enabled = 1; p3.InputFlags.FlipOnNextVSync = 1; p3.InputFlags.SharedPrimaryTransition = 1;
    p3.ContextCount = 1u; p3.ppContextData = pctx; Mpo3Attributes(&p3.PlaneAttributes);
    pp3[0] = &p3;
    memset(&set3, 0, sizeof(set3));
    set3.VidPnSourceId = 1u; set3.PlaneCount = 1u; set3.ppPlanes = pp3;
    hwBefore = hardware;
    CHECK(Flip3(&d, &set3) == STATUS_SUCCESS);
    CHECK(hardware == hwBefore && reports == 0 && mpo_reports == 0);
    CHECK(w.Source[1].PrimaryAddress.QuadPart == 0x41000 && w.Source[1].PrimaryNeedsRestore &&
          !w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch == 0u);
    CHECK(w.Source[1].Mpo3.Active == 1u && w.Source[1].Mpo3.PendingValid == 0u &&
          w.Source[1].Mpo3.CurrentValid == 1u && w.Source[1].Mpo3.CurrentId == 9001);
    CHECK(p3.OutputFlags.FlipConvertedToImmediate == 1 && p3.OutputFlags.HsyncInterruptCompletion == 0);

    /* 1b. FlipImmediateNoTearing = 1 (InputFlags.FlipImmediate == 0): FlipConvertedToImmediate = 1, Hsync = 0. */
    ctx.SegmentAddress.QuadPart = 0x42000;
    p3.PresentId = 9002;
    p3.InputFlags.Value = 0; p3.InputFlags.Enabled = 1; p3.InputFlags.FlipImmediateNoTearing = 1;
    CHECK(Flip3(&d, &set3) == STATUS_SUCCESS);
    CHECK(hardware == hwBefore && reports == 0 && mpo_reports == 0);
    CHECK(w.Source[1].PrimaryAddress.QuadPart == 0x42000 && w.Source[1].PrimaryNeedsRestore &&
          !w.Source[1].DesiredOwed && w.Source[1].Mpo3.PendingValid == 0u && w.Source[1].Mpo3.CurrentId == 9002);
    CHECK(p3.OutputFlags.FlipConvertedToImmediate == 1 && p3.OutputFlags.HsyncInterruptCompletion == 0);

    /* 1c. Already-FlipImmediate = 1 (alone and with FlipImmediateNoTearing = 1):
     *     FlipConvertedToImmediate = 0 AND HsyncInterruptCompletion = 0, zero HW write, PendingValid = 0. */
    ctx.SegmentAddress.QuadPart = 0x43000;
    p3.PresentId = 9003;
    p3.InputFlags.Value = 0; p3.InputFlags.Enabled = 1; p3.InputFlags.FlipImmediate = 1;
    CHECK(Flip3(&d, &set3) == STATUS_SUCCESS);
    CHECK(hardware == hwBefore && reports == 0 && mpo_reports == 0);
    CHECK(w.Source[1].PrimaryAddress.QuadPart == 0x43000 && w.Source[1].PrimaryNeedsRestore &&
          !w.Source[1].DesiredOwed && w.Source[1].Mpo3.PendingValid == 0u && w.Source[1].Mpo3.CurrentId == 9003);
    CHECK(p3.OutputFlags.FlipConvertedToImmediate == 0 && p3.OutputFlags.HsyncInterruptCompletion == 0);

    ctx.SegmentAddress.QuadPart = 0x44000;
    p3.PresentId = 9004;
    p3.InputFlags.Value = 0; p3.InputFlags.Enabled = 1;
    p3.InputFlags.FlipImmediate = 1; p3.InputFlags.FlipImmediateNoTearing = 1;
    CHECK(Flip3(&d, &set3) == STATUS_SUCCESS);
    CHECK(hardware == hwBefore && reports == 0 && mpo_reports == 0);
    CHECK(w.Source[1].PrimaryAddress.QuadPart == 0x44000 && w.Source[1].PrimaryNeedsRestore &&
          !w.Source[1].DesiredOwed && w.Source[1].Mpo3.PendingValid == 0u && w.Source[1].Mpo3.CurrentId == 9004);
    CHECK(p3.OutputFlags.FlipConvertedToImmediate == 0 && p3.OutputFlags.HsyncInterruptCompletion == 0);

    /* 1d. Route returns -> next flip (even to the exact same saved address 0x44000) programs hardware cleanly! */
    Bc250OtgSetRunning(d.Otg, 1u, TRUE);
    p3.PresentId = 9005;
    p3.InputFlags.Value = 0; p3.InputFlags.Enabled = 1; p3.InputFlags.FlipOnNextVSync = 1;
    CHECK(Flip3(&d, &set3) == STATUS_SUCCESS);
    CHECK(hardware == hwBefore + 1 && plane_card == 0x44000 && !w.Source[1].PrimaryNeedsRestore &&
          w.Source[1].Mpo3.PendingValid == 1u && w.Source[1].Mpo3.PendingId == 9005);
    CHECK(p3.OutputFlags.FlipConvertedToImmediate == 0 && p3.OutputFlags.HsyncInterruptCompletion == 0);

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    /* 2. Lab MPO2 Check2 -> stop OTG1 -> SetAddress2 (FlipImmediate + FlipOnNextVSync, both DPC orderings). */
    {
        DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT2 ck2;
        DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE p2s;
        DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY2 set2;
        DXGK_MULTIPLANE_OVERLAY_PLANE2 pl2;

        Setup(&d, &w, 0);
        w.SourceCount = 2u;
        w.ScaledPlane = BC250_WDDM_SCALED_PLANE_CHECK;
        w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
        w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        w.Source[1].PrimaryAddress.QuadPart = 0x1000; w.Source[1].PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);

        memset(&ck2, 0, sizeof(ck2)); memset(&p2s, 0, sizeof(p2s));
        ck2.PlaneCount = 1u; ck2.pPlanes = &p2s;
        p2s.hAllocation = &desktop; p2s.VidPnSourceId = 1u; p2s.LayerIndex = 0u;
        p2s.PlaneAttributes.SrcRect = (RECT){0, 0, 1366, 768};
        p2s.PlaneAttributes.DstRect = (RECT){0, 0, 1366, 768};
        p2s.PlaneAttributes.ClipRect = (RECT){0, 0, 1366, 768};
        p2s.PlaneAttributes.Rotation = D3DDDI_ROTATION_IDENTITY;
        p2s.PlaneAttributes.VideoFrameFormat = DXGK_MULTIPLANE_OVERLAY_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        p2s.PlaneAttributes.ColorSpaceType = D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        p2s.PlaneAttributes.StereoFormat = DXGK_MULTIPLANE_OVERLAY_STEREO_FORMAT_MONO;
        p2s.PlaneAttributes.StereoFlipMode = DXGK_MULTIPLANE_OVERLAY_STEREO_FLIP_NONE;
        p2s.PlaneAttributes.StretchQuality = DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR;
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport2(&d, &ck2) == STATUS_SUCCESS && ck2.Supported);

        /* Stop OTG1 between Check2 and SetAddress2. */
        Bc250OtgSetRunning(d.Otg, 1u, FALSE);
        memset(&set2, 0, sizeof(set2)); memset(&pl2, 0, sizeof(pl2));
        set2.VidPnSourceId = 1u; set2.PlaneCount = 1u; set2.pPlanes = &pl2;
        pl2.LayerIndex = 0u; pl2.Enabled = TRUE; pl2.hAllocation = &desktop;
        pl2.AllocationSegment = BC250_WDDM_SEGMENT_VRAM;
        pl2.PlaneAttributes = p2s.PlaneAttributes;

        /* 2a. MPO2 FlipImmediate == 1 on stopped OTG1: immediate STATUS_SUCCESS, zero HW write, no DPC. */
        set2.Flags.Value = 0; set2.Flags.FlipImmediate = 1;
        pl2.AllocationAddress.QuadPart = 0x51000;
        hwBefore = hardware; dpcBefore = dpcs;
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay2(&d, &set2) == STATUS_SUCCESS);
        CHECK(hardware == hwBefore && dpcs == dpcBefore && reports == 0);
        CHECK(w.Source[1].PrimaryAddress.QuadPart == 0x51000 && w.Source[1].PrimaryNeedsRestore &&
              !w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch == 0u && w.Source[1].Mpo3.PendingValid == 0u);

        /* 2b. MPO2 FlipOnNextVSync == 1 on stopped OTG1, route STAYS gone -> deferred DPC reports strictly once. */
        set2.Flags.Value = 0; set2.Flags.FlipOnNextVSync = 1;
        pl2.AllocationAddress.QuadPart = 0x52000;
        hwBefore = hardware; dpcBefore = dpcs;
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay2(&d, &set2) == STATUS_SUCCESS);
        CHECK(hardware == hwBefore && dpcs == dpcBefore + 1 && reports == 0);
        CHECK(w.Source[1].PrimaryAddress.QuadPart == 0x52000 && w.Source[1].PrimaryNeedsRestore &&
              w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch != 0u && w.Source[1].Mpo3.PendingValid == 0u);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 1 && reported == 0x52000 && reported_target == BC250_CHILD_UID + 1u &&
              !w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch == 0u);
        /* Repeated DPC emits zero extra reports. */
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 1);

        /* 2c. MPO2 FlipOnNextVSync == 1 on stopped OTG1, route RETURNS BEFORE DPC (without any hardware write of
         *     0x53000!) -> DPC suppresses (0 reports), real VSync retires in software via WddmOwedUnshown strictly
         *     once (zero wedge!). */
        reports = 0; reported = 0;
        displayed = 0x1000; pending = 0;
        pl2.AllocationAddress.QuadPart = 0x53000;
        hwBefore = hardware; dpcBefore = dpcs;
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay2(&d, &set2) == STATUS_SUCCESS);
        CHECK(hardware == hwBefore && dpcs == dpcBefore + 1 && reports == 0 &&
              w.Source[1].DesiredOwed && w.Source[1].PrimaryNeedsRestore && w.Source[1].StoppedRouteEpoch != 0u);
        Bc250OtgSetRunning(d.Otg, 1u, TRUE);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 0 && w.Source[1].DesiredOwed);
        /* Real VSync on OTG1 completes strictly once WITHOUT forging displayed == 0x53000! */
        Bc250OtgAckIsr(&d.Otg[1]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 1 && reported == 0x53000 && reported_target == BC250_CHILD_UID + 1u &&
              !w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch == 0u);
        /* Repeated DPC (and subsequent VSync with VSyncEnabled=0) emit zero extra reports. */
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        CHECK(reports == 1);
        w.VSyncEnabled = 0;
        Bc250OtgAckIsr(&d.Otg[1]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
        w.VSyncEnabled = 1;
        CHECK(reports == 1);

        /* 2d. Route returned -> next SetAddress2 programs hardware cleanly (valid picture). */
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay2(&d, &set2) == STATUS_SUCCESS);
        CHECK(hardware == hwBefore + 1 && plane_card == 0x53000 && !w.Source[1].PrimaryNeedsRestore);
    }
#endif

    /* 3. Legacy SetVidPnSourceAddress on stopped OTG (FlipImmediate + FlipOnNextVSync both orderings + return). */
    Setup(&d, &w, 0);
    w.SourceCount = 2u;
    w.Source[1].PrimaryPitch = 5632; w.Source[1].PrimaryBytes = 5632ull * 768;
    w.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    w.Source[1].PrimaryAddress.QuadPart = 0x1000; w.Source[1].PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
    Bc250OtgSetRunning(d.Otg, 1u, FALSE);
    memset(&flip, 0, sizeof(flip));
    flip.VidPnSourceId = 1u; flip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; flip.hAllocation = &desktop;
    /* 3a. FlipImmediate on stopped OTG. */
    flip.Flags.FlipImmediate = 1; flip.PrimaryAddress.QuadPart = 0x61000;
    hwBefore = hardware; dpcBefore = dpcs;
    CHECK(Flip(&d, &flip) == STATUS_SUCCESS && hardware == hwBefore && dpcs == dpcBefore &&
          w.Source[1].PrimaryAddress.QuadPart == 0x61000 && w.Source[1].PrimaryNeedsRestore &&
          !w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch == 0u);
    /* 3b. FlipOnNextVSync on stopped OTG, route stays gone -> DPC reports strictly once. */
    flip.Flags.Value = 0; flip.Flags.FlipOnNextVSync = 1; flip.PrimaryAddress.QuadPart = 0x62000;
    hwBefore = hardware; dpcBefore = dpcs;
    CHECK(Flip(&d, &flip) == STATUS_SUCCESS && hardware == hwBefore && dpcs == dpcBefore + 1 &&
          w.Source[1].PrimaryAddress.QuadPart == 0x62000 && w.Source[1].PrimaryNeedsRestore &&
          w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch != 0u);
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 1 && reported == 0x62000 && reported_target == BC250_CHILD_UID + 1u &&
          !w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch == 0u);
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 1);
    /* 3c. FlipOnNextVSync on stopped OTG, route returns before DPC (without hardware write of 0x63000!) ->
     *     DPC suppresses, real VSync retires strictly once via WddmOwedUnshown (zero wedge!). */
    reports = 0; reported = 0;
    displayed = 0x1000; pending = 0;
    flip.PrimaryAddress.QuadPart = 0x63000;
    hwBefore = hardware; dpcBefore = dpcs;
    CHECK(Flip(&d, &flip) == STATUS_SUCCESS && hardware == hwBefore && dpcs == dpcBefore + 1 &&
          w.Source[1].DesiredOwed && w.Source[1].PrimaryNeedsRestore && w.Source[1].StoppedRouteEpoch != 0u);
    Bc250OtgSetRunning(d.Otg, 1u, TRUE);
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 0 && w.Source[1].DesiredOwed);
    Bc250OtgAckIsr(&d.Otg[1]);
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 1 && reported == 0x63000 && reported_target == BC250_CHILD_UID + 1u &&
          !w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch == 0u);
    /* 3d. Resume then re-stop BEFORE any real VSync fires -> DPC retires cleanly once, zero wedge! */
    Bc250OtgSetRunning(d.Otg, 1u, FALSE);
    reports = 0; reported = 0;
    flip.PrimaryAddress.QuadPart = 0x64000;
    CHECK(Flip(&d, &flip) == STATUS_SUCCESS && w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch != 0u);
    Bc250OtgSetRunning(d.Otg, 1u, TRUE);
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 0 && w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch != 0u);
    Bc250OtgSetRunning(d.Otg, 1u, FALSE);
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 1 && reported == 0x64000 && reported_target == BC250_CHILD_UID + 1u &&
          !w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch == 0u);
    /* 3e. Unbound secondary source after prior bind resolves LastTargetId under L; never-bound secondary
     *     source suppresses instead of emitting D3DDDI_ID_UNINITIALIZED (0xFFFFFFFFu). */
    Bc250OtgUnbind(d.Otg, &d.OtgActiveMask, 1u);
    reports = 0; reported = 0; reported_target = 0;
    flip.PrimaryAddress.QuadPart = 0x65000;
    CHECK(Flip(&d, &flip) == STATUS_SUCCESS && w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch != 0u);
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 1 && reported == 0x65000 && reported_target == BC250_CHILD_UID + 1u && !w.Source[1].DesiredOwed);
    w.Source[1].LastTargetId = 0u;
    reports = 0; reported = 0; reported_target = 0;
    flip.PrimaryAddress.QuadPart = 0x66000;
    CHECK(Flip(&d, &flip) == STATUS_SUCCESS && w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch != 0u);
    irq = DISPATCH_LEVEL; WddmDcnVsync(&d); irq = 0;
    CHECK(reports == 0 && !w.Source[1].DesiredOwed && w.Source[1].StoppedRouteEpoch == 0u);
    /* 3f. Detached-adapter guard (H1): Device->Wddm == NULL with Otg == NULL + BC250_WDDM_NOTIFY_STOPPED_ROUTE
     *     suppresses cleanly inside WddmNotifyRoutine (Suppressed == TRUE, 0 interrupts, 0 DPCs). */
    {
        BC250_WDDM_NOTIFY n;
        memset(&n, 0, sizeof(n));
        n.Device = &d;
        n.Source = &w.Source[1];
        n.Otg = NULL;
        n.Flags = BC250_WDDM_NOTIFY_CHECK_SEQ | BC250_WDDM_NOTIFY_SOFTWARE | BC250_WDDM_NOTIFY_STOPPED_ROUTE;
        n.Data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
        n.Data.CrtcVsync.VidPnTargetId = BC250_CHILD_UID + 1u;
        n.Data.CrtcVsync.PhysicalAddress.QuadPart = 0x66000;
        d.Wddm = NULL;
        reports = 0; dpcBefore = dpcs;
        WddmNotifyRoutine(&n);
        d.Wddm = &w;
        CHECK(n.Suppressed && reports == 0 && dpcs == dpcBefore);
    }
    /* Route return -> next flip programs hardware cleanly. */
    Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
    hwBefore = hardware;
    flip.PrimaryAddress.QuadPart = 0x63000;
    CHECK(Flip(&d, &flip) == STATUS_SUCCESS && hardware == hwBefore + 1 && plane_card == 0x63000 &&
          !w.Source[1].PrimaryNeedsRestore);

    /* 4. Hotplug active_sources: 1 -> 2 in-flight DirectFlip continuity:
     *    KMD continues admitting in-flight flips on source 0 (including SharedPrimaryTransition) while
     *    MULTI_SOURCE turns on and bc250_direct_flip_reason stands down cleanly to FALSE. */
    {
        struct bc250_scanout_caps caps;
        struct bc250_direct_flip_resource client, comp;
        ULONG singleSrc = 0u, activeSrcs;

        Setup(&d, &w, 0);
        w.SourceCount = 4u;
        activeSrcs = Bc250OtgActiveSourceTopology(d.Otg, (ULONG)d.OtgActiveMask, w.SourceCount, &singleSrc);
        CHECK(activeSrcs == 1u && singleSrc == 0u);
        memset(&caps, 0, sizeof(caps));
        caps.magic = BC250_SCANOUT_CAPS_MAGIC; caps.version = BC250_SCANOUT_CAPS_VERSION;
        caps.size = sizeof(caps); caps.post_width = 1366; caps.post_height = 768;
        caps.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP |
                     bc250_scanout_pack_source_topology(w.SourceCount, activeSrcs, singleSrc);
        memset(&client, 0, sizeof(client)); memset(&comp, 0, sizeof(comp));
        client.recorded = 1; client.opened = 1; client.primary = 1; client.shared = 1;
        client.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
        client.width = 1366; client.height = 768; client.pitch = 5632; client.format = AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM;
        client.record.Magic = BC250_SURFACE_RESOURCE_MAGIC; client.record.Version = BC250_SURFACE_RESOURCE_TEXTURE_VERSION;
        client.record.Shared = 1u; client.record.Access = BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT;
        comp = client; comp.opened = 0; comp.shared = 0; comp.vidpn_source = 0u;
        comp.record.Shared = 0u; comp.record.Access = BC250_SURFACE_RESOURCE_PRIMARY;
        CHECK(bc250_direct_flip_reason(&caps, &client, &comp, 0u) == BC250_DIRECT_FLIP_OK);

        /* Hotplug 2nd active monitor on source 1 -> active_sources becomes 2, MULTI_SOURCE turns on. */
        Bc250OtgBind(d.Otg, &d.OtgActiveMask, 1u, BC250_CHILD_UID + 1u, 1u);
        activeSrcs = Bc250OtgActiveSourceTopology(d.Otg, (ULONG)d.OtgActiveMask, w.SourceCount, &singleSrc);
        CHECK(activeSrcs == 2u);
        caps.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP |
                     bc250_scanout_pack_source_topology(w.SourceCount, activeSrcs, singleSrc);
        CHECK((caps.flags & BC250_SCANOUT_CAPS_MULTI_SOURCE) != 0u && bc250_scanout_single_source(&caps) == 0);
        /* DWM CheckDirectFlipSupport stands down cleanly to FALSE. */
        CHECK(bc250_direct_flip_reason(&caps, &client, &comp, 0u) == BC250_DIRECT_FLIP_VIDPN_SOURCE);
        /* In-flight DirectFlip on source 0 (with SharedPrimaryTransition = 1) is STILL accepted by KMD! */
        hwBefore = hardware;
        memset(&flip, 0, sizeof(flip));
        flip.VidPnSourceId = 0u; flip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
        flip.PrimaryAddress.QuadPart = 0x71000; flip.hAllocation = &desktop;
        flip.Flags.FlipOnNextVSync = 1; flip.Flags.SharedPrimaryTransition = 1;
        CHECK(Flip(&d, &flip) == STATUS_SUCCESS && hardware == hwBefore + 1 &&
              w.Source[0].PrimaryAddress.QuadPart == 0x71000 && w.Source[0].DesiredOwed);
        /* Same for in-flight MPO3 flip on source 0 with SharedPrimaryTransition = 1. */
        ctx.hAllocation = &desktop; ctx.SegmentId = BC250_WDDM_SEGMENT_VRAM; ctx.SegmentAddress.QuadPart = 0x72000;
        p3.PresentId = 9101;
        p3.InputFlags.Value = 0; p3.InputFlags.Enabled = 1;
        p3.InputFlags.FlipOnNextVSync = 1; p3.InputFlags.SharedPrimaryTransition = 1;
        set3.VidPnSourceId = 0u;
        CHECK(Flip3(&d, &set3) == STATUS_SUCCESS && hardware == hwBefore + 2 &&
              w.Source[0].PrimaryAddress.QuadPart == 0x72000 && w.Source[0].Mpo3.PendingValid == 1u);
    }
}

static void TestArmNextSyncRefusal(BC250_DEVICE *d)
{
    (void)d;
    sync_refusals = 1u;
}

static BC250_WRITER_CLAIM g_retireHookClaimB;
static void TestRetireHookAdvanceAndBeginB(BC250_DEVICE *d)
{
    (void)WddmWriterGatePause(d, BC250_WRITER_BARRIER_NONE, 0ul, TRUE, NULL);
    CHECK(WddmPrimaryExclusiveBeginClaim(d, 0u, BC250_WRITER_LINK_COMMIT, &g_retireHookClaimB, NULL));
}

int main(void)
{
    int level;
    for(level=0;level<2;level++){
        Publication(level);
        ImmediateFlips(level);
        ImmediateUnproven(level);
        FaultProgram(level);
        Overlap(level);
        Writers(level);
        CommitBlankInteraction(level);
        OwedAcrossDetach(level);
        WriterRetirement(level);
        WriterRecovery(level);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        Witnesses(level);
#endif
        GateClosed(level);
        Exclusive(level);
        PlaneShapeFlips(level);
        InheritedFlipReports(level, BC250_DISPLAY_BACKEND_DCN_3_1_4);
        InheritedFlipReports(level, BC250_DISPLAY_BACKEND_DCN_3_1_4_GOP);
        Mpo3Flips(level);
        Mpo3ScaledFlips(level);
        Mpo3ImmediateAddressOnlyGuard(level);
        VrrFrameTimes(level);
    }
    Plane3InputFlagBits();
    Mpo3Checks();
    Mpo3ScannableAdmission();
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    Mpo3GroupDescribe();
#endif
    MpoCaps();
    MpoMultiSourcePolicy();
    MpoImmediateFlipCap();
    Mpo3ScaledChecks();
    ScaledPlaneStart();
    MpoPlanesClamp();
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    ScaledPlaneLatch();
#endif
    FlipFlagBits();
    PlaneFormatFlips();
    FaultDpcs();
    DestroyWriter();
    WriterPictureRefusals();
    WriterSynchronizationRefusals();
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    LatchProbeOwner();
#endif
    Entries();
    VSyncControlHistory();
    VSyncOwedFlipDrainAndGpuClock();
    RecordCopies();
    DmaFlips();
    MultiSourceState();
    PerOtgVsync5a();
    CloneCompletion5b();
    CrossSourceDirectFlipProof();
    CheckStopSetAndHotplugContinuity();
    /* Render-only adapter (DisplayBackend == NONE): display/MPO/flip/CRTC_VSYNC DDIs fail closed cleanly while
     * DXGK_INTERRUPT_DMA_COMPLETED stays enabled. */
    {
        BC250_WDDM rw; BC250_DEVICE rd;
        DXGKARG_GETMULTIPLANEOVERLAYCAPS mc;
        DXGKARG_GETPOSTCOMPOSITIONCAPS pc;
        DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 ck3;
        DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 roPlane, *roPlanes[1];
        BC250_WDDM_OBJECT roDesktop;
        DXGKARG_SETVIDPNSOURCEADDRESS flip;
        DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 mpo3;
        DXGKARG_POSTMULTIPLANEOVERLAYPRESENT post;
        DXGKARG_CONTROLINTERRUPT2 ctrl;
        Setup(&rd, &rw, 0);
        Mpo3Desktop(&roDesktop);
        memset(&roPlane, 0, sizeof(roPlane));
        roPlane.hAllocation = &roDesktop;
        Mpo3Attributes(&roPlane.PlaneAttributes);
        roPlanes[0] = &roPlane;
        memset(&ck3, 0, sizeof(ck3));
        ck3.PlaneCount = 1u; ck3.ppPlanes = roPlanes;
        /* Positive control on DCN 2.01: the exact same full-size plane-0 request is Supported == TRUE. */
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&rd, &ck3) == STATUS_SUCCESS && ck3.Supported);
        rd.DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
        rw.VSyncEnabled = 0; rw.Mpo3Notes = 0;
        memset(&mc, 0, sizeof(mc)); memset(&pc, 0, sizeof(pc));
        memset(&flip, 0, sizeof(flip));
        memset(&mpo3, 0, sizeof(mpo3)); memset(&post, 0, sizeof(post));
        CHECK(Bc250WddmGetMultiplaneOverlayCaps(&rd, &mc) == STATUS_NOT_SUPPORTED);
        CHECK(Bc250WddmGetPostCompositionCaps(&rd, &pc) == STATUS_NOT_SUPPORTED);
        ck3.Supported = TRUE; ck3.ReturnInfo.Value = 7u;
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&rd, &ck3) == STATUS_SUCCESS &&
              !ck3.Supported && ck3.ReturnInfo.Value == 0u && rw.Mpo3Notes == 0);
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(&rd, NULL) == STATUS_INVALID_PARAMETER);
        CHECK(Bc250WddmCheckMultiPlaneOverlaySupport3(NULL, &ck3) == STATUS_INVALID_PARAMETER);
        CHECK(Bc250WddmSetVidPnSourceAddress(&rd, &flip) == STATUS_INVALID_PARAMETER && arms == 0 && hardware == 0);
        CHECK(Bc250WddmSetVidPnSourceAddress(NULL, &flip) == STATUS_INVALID_PARAMETER);
        CHECK(Bc250WddmSetVidPnSourceAddress(&rd, NULL) == STATUS_INVALID_PARAMETER);
        mpo3.OutputFlags.Value = 1u;
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3(&rd, &mpo3) == STATUS_INVALID_PARAMETER &&
              mpo3.OutputFlags.Value == 0u && arms == 0 && hardware == 0);
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3(NULL, &mpo3) == STATUS_INVALID_PARAMETER);
        CHECK(Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3(&rd, NULL) == STATUS_INVALID_PARAMETER);
        CHECK(Bc250WddmPostMultiPlaneOverlayPresent(&rd, &post) == STATUS_NOT_SUPPORTED);
        CHECK(Bc250WddmPostMultiPlaneOverlayPresent(NULL, &post) == STATUS_INVALID_PARAMETER);
        CHECK(Bc250WddmPostMultiPlaneOverlayPresent(&rd, NULL) == STATUS_INVALID_PARAMETER);
        CHECK(Bc250WddmControlInterrupt(&rd, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_NOT_IMPLEMENTED &&
              !rw.VSyncEnabled && arms == 0);
        CHECK(Bc250WddmControlInterrupt(&rd, DXGK_INTERRUPT_DMA_COMPLETED, TRUE) == STATUS_SUCCESS);
        CHECK(Bc250WddmControlInterrupt(NULL, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_SUCCESS && arms == 0);
        memset(&ctrl, 0, sizeof(ctrl));
        ctrl.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC; ctrl.CrtcVsyncState = DXGK_VSYNC_ENABLE;
        CHECK(Bc250WddmControlInterrupt2(&rd, ctrl) == STATUS_NOT_IMPLEMENTED && !rw.VSyncEnabled && arms == 0);
        ctrl.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED; ctrl.InterruptState = DXGK_INTERRUPT_ENABLE;
        CHECK(Bc250WddmControlInterrupt2(&rd, ctrl) == STATUS_SUCCESS);
        CHECK(Bc250WddmControlInterrupt2(NULL, ctrl) == STATUS_SUCCESS && arms == 0);
    }
    /* Bc250OtgInvalidateAll invalidates all OTG slots 0..BC250_OTG_COUNT-1. */
    {
        BC250_OTG_VSYNC otgs[BC250_OTG_COUNT];
        volatile LONG mask = 0;
        LONG g0, g1;
        memset(otgs, 0, sizeof(otgs));
        Bc250OtgBind(otgs, &mask, 0u, 0x250001u, 0u);
        Bc250OtgBind(otgs, &mask, 1u, 0x250002u, 1u);
        g0 = otgs[0].RouteGen; g1 = otgs[1].RouteGen;
        otgs[0].PendingAckGen = g0; otgs[0].LatchedGenToken = 5u;
        otgs[1].PendingAckGen = g1; otgs[1].LatchedGenToken = 7u;
        Bc250OtgInvalidateAll(otgs);
        CHECK(otgs[0].RouteGen != g0 && otgs[0].PendingAckGen == 0 && otgs[0].LatchedGenToken == 0u);
        CHECK(otgs[1].RouteGen != g1 && otgs[1].PendingAckGen == 0 && otgs[1].LatchedGenToken == 0u);
    }
    /* First-ever flip on source 1 after route bind -> unplug before any prior flip: must report TargetId 0x250002. */
    {
        BC250_WDDM fw; BC250_DEVICE fd;
        BC250_WDDM_OBJECT fdesk;
        DXGKARG_SETVIDPNSOURCEADDRESS fflip;
        Setup(&fd, &fw, 0);
        Mpo3Desktop(&fdesk);
        fw.SourceCount = 2u;
        fw.Source[1].PrimaryPitch = 5632; fw.Source[1].PrimaryBytes = 5632ull * 768;
        fw.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        fw.Source[1].PrimaryAddress.QuadPart = 0x1000; fw.Source[1].PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
        WddmOtgBind(&fd, 1u, BC250_CHILD_UID + 1u, 1u);
        CHECK(fw.Source[1].LastTargetId == BC250_CHILD_UID + 1u);
        Bc250OtgUnbind(fd.Otg, &fd.OtgActiveMask, 1u);
        memset(&fflip, 0, sizeof(fflip));
        fflip.VidPnSourceId = 1u; fflip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM; fflip.hAllocation = &fdesk;
        fflip.Flags.FlipOnNextVSync = 1; fflip.PrimaryAddress.QuadPart = 0x67000;
        reports = 0; reported = 0; reported_target = 0;
        CHECK(Flip(&fd, &fflip) == STATUS_SUCCESS && fw.Source[1].DesiredOwed && fw.Source[1].StoppedRouteEpoch != 0u);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&fd); irq = 0;
        CHECK(reports == 1 && reported == 0x67000 && reported_target == BC250_CHILD_UID + 1u && !fw.Source[1].DesiredOwed);
    }

    /* Per-source and clone disconnect flush (extended unplug + clone unplug under both orderings + sync certainty). */
    {
        BC250_WDDM dw; BC250_DEVICE dd;
        BOOLEAN ran = FALSE, retired = FALSE;
        LONG oldOtg1Gen, idleReports;

        /* 1. Extended unplug: source 0 (OTG 0) and source 1 (OTG 1) carry distinct owed flips, PreviousPrimaryAddress,
         *    and MPO3 PresentIds. Unplugging OTG 1 flushes ONLY source 1; source 0 completes strictly once at real VSync. */
        Setup(&dd, &dw, 0);
        dw.SourceCount = 2u;
        dw.VSyncEnabled = 1;
        WddmOtgBind(&dd, 0u, BC250_CHILD_UID, 0u);
        WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 1u, 1u);
        dw.Source[0].PrimaryAddress.QuadPart = 0x12000;
        dw.Source[0].PreviousPrimaryAddress.QuadPart = 0x11000;
        dw.Source[0].PrimarySequence = 4;
        dw.Source[0].DesiredOwed = TRUE;
        Bc250Mpo3Flipped(&dw.Source[0].Mpo3, 0x12000, 10ull, 0u);
        dw.Source[1].PrimaryAddress.QuadPart = 0x22000;
        dw.Source[1].PreviousPrimaryAddress.QuadPart = 0x21000;
        dw.Source[1].PrimarySequence = 6;
        dw.Source[1].DesiredOwed = TRUE;
        dw.Source[1].RetireOwed = TRUE;
        Bc250Mpo3Flipped(&dw.Source[1].Mpo3, 0x22000, 20ull, 0u);
        oldOtg1Gen = dd.Otg[1].RouteGen;
        CHECK(WddmDetachOtgChecked(&dd, 1u, &ran, &retired) == STATUS_SUCCESS && ran && retired);
        /* Source 1 is completely flushed; source 0 survives completely untouched. */
        CHECK(!dw.Source[1].DesiredOwed && !dw.Source[1].RetireOwed &&
              dw.Source[1].PreviousPrimaryAddress.QuadPart == 0 && !dw.Source[1].Mpo3.PendingValid);
        CHECK(dw.Source[0].DesiredOwed && dw.Source[0].PreviousPrimaryAddress.QuadPart == 0x11000 &&
              dw.Source[0].Mpo3.PendingValid && dw.Source[0].Mpo3.PendingId == 10ull);
        CHECK(dd.Otg[1].RouteGen != oldOtg1Gen && !Bc250OtgIsBound(&dd.Otg[1]));
        /* Reusing OTG 1 for another target produces zero completions for old source 1. */
        WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 2u, 1u);
        mpo_reports = 0; reports = 0; mpo_id = 0; mpo_target = 0;
        displayed = 0x22000; pending = 0;
        dw.VSyncEnabled = 0;
        Bc250OtgAckIsr(&dd.Otg[1]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
        CHECK(mpo_reports == 0 && reports == 0);
        /* Real VSync on OTG 0 completes source 0 strictly once (PresentId 10, target 0x250001). */
        displayed = 0x12000; pending = 0;
        Bc250OtgAckIsr(&dd.Otg[0]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
        CHECK(mpo_reports == 1 && mpo_id == 10ull && mpo_target == BC250_CHILD_UID &&
              !dw.Source[0].DesiredOwed && !dw.Source[0].Mpo3.PendingValid);
        /* Second VSync on OTG 0 emits zero duplicate completions. */
        Bc250OtgAckIsr(&dd.Otg[0]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
        CHECK(mpo_reports == 1 && reports == 0);

        /* 2a. Clone unplug, Ordering 1 (detach BEFORE last pending interrupt): source 0 drives OTG 0 + OTG 1. */
        Setup(&dd, &dw, 0);
        dw.SourceCount = 2u;
        dw.VSyncEnabled = 0;
        WddmOtgBind(&dd, 0u, BC250_CHILD_UID, 0u);
        WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 1u, 0u);
        dw.Source[0].PrimaryAddress.QuadPart = 0x32000;
        dw.Source[0].PreviousPrimaryAddress.QuadPart = 0x31000;
        dw.Source[0].PrimarySequence = 8;
        dw.Source[0].DesiredOwed = TRUE;
        Bc250Mpo3Flipped(&dw.Source[0].Mpo3, 0x32000, 30ull, 0u);
        oldOtg1Gen = dd.Otg[1].RouteGen;
        dd.Otg[1].PendingAckGen = oldOtg1Gen; /* pending ACK in flight before detach */
        CHECK(WddmDetachOtgChecked(&dd, 1u, &ran, &retired) == STATUS_SUCCESS && ran && !retired);
        CHECK(dw.Source[0].DesiredOwed && dw.Source[0].PreviousPrimaryAddress.QuadPart == 0x31000 &&
              dw.Source[0].Mpo3.PendingValid && dw.Source[0].Mpo3.PendingId == 30ull);
        CHECK(dd.Otg[1].PendingAckGen == 0 && dd.Otg[1].RouteGen != oldOtg1Gen);
        /* Reusing OTG 1 for source 1 yields zero completions for source 0. */
        WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 2u, 1u);
        mpo_reports = 0; reports = 0; mpo_id = 0; mpo_target = 0;
        displayed = 0x32000; pending = 0;
        Bc250OtgAckIsr(&dd.Otg[1]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
        CHECK(mpo_reports == 0 && reports == 0 && dw.Source[0].DesiredOwed);
        /* Real VSync on surviving OTG 0 completes source 0 strictly once. */
        Bc250OtgAckIsr(&dd.Otg[0]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
        CHECK(mpo_reports == 1 && mpo_id == 30ull && mpo_target == BC250_CHILD_UID && !dw.Source[0].DesiredOwed);
        Bc250OtgAckIsr(&dd.Otg[0]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
        CHECK(mpo_reports == 1);

        /* 2b. Clone unplug, Ordering 2 (last pending interrupt on OTG 1 arrives BEFORE detach). */
        Setup(&dd, &dw, 0);
        dw.SourceCount = 2u;
        dw.VSyncEnabled = 0;
        WddmOtgBind(&dd, 0u, BC250_CHILD_UID, 0u);
        WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 1u, 0u);
        dw.Source[0].PrimaryAddress.QuadPart = 0x42000;
        dw.Source[0].PreviousPrimaryAddress.QuadPart = 0x41000;
        dw.Source[0].PrimarySequence = 10;
        dw.Source[0].DesiredOwed = TRUE;
        Bc250Mpo3Flipped(&dw.Source[0].Mpo3, 0x42000, 40ull, 0u);
        mpo_reports = 0; reports = 0; mpo_id = 0; mpo_target = 0;
        displayed = 0x42000; pending = 0;
        /* OTG 1 fires first -> latches only, zero premature completion. */
        Bc250OtgAckIsr(&dd.Otg[1]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
        CHECK(mpo_reports == 0 && reports == 0 && dw.Source[0].DesiredOwed);
        /* External DP unplugs before OTG 0 fires -> OTG 1 detached, source 0 NOT retired. */
        CHECK(WddmDetachOtgChecked(&dd, 1u, &ran, &retired) == STATUS_SUCCESS && ran && !retired);
        CHECK(dw.Source[0].DesiredOwed && dw.Source[0].Mpo3.PendingValid);
        /* Surviving OTG 0 real VSync completes strictly once. */
        Bc250OtgAckIsr(&dd.Otg[0]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
        CHECK(mpo_reports == 1 && mpo_id == 40ull && mpo_target == BC250_CHILD_UID && !dw.Source[0].DesiredOwed);
        Bc250OtgAckIsr(&dd.Otg[0]);
        irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
        CHECK(mpo_reports == 1);

        /* 2c. Clone unplug updates LastTargetId to the surviving target (NOT the disconnected one):
         *     clone Source 0 on OTG 0 (0x250001) + OTG 1 (0x250002), detach OTG 1, then stop OTG 0 before VSync
         *     and deliver a stopped-route flip on Source 0 -> reports 0x250001. */
        Setup(&dd, &dw, 0);
        dw.SourceCount = 2u;
        dw.VSyncEnabled = 0;
        WddmOtgBind(&dd, 0u, BC250_CHILD_UID, 0u);
        WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 1u, 0u);
        CHECK(Bc250OtgRunningTargetSlotMask(dd.Otg, BC250_DISPLAY_FIRST_UID, BC250_DISPLAY_MAX_TARGETS) == 0x3u);
        CHECK(WddmDetachOtgChecked(&dd, 1u, &ran, &retired) == STATUS_SUCCESS && ran && !retired);
        CHECK(dw.Source[0].LastTargetId == BC250_CHILD_UID);
        CHECK(Bc250OtgRunningTargetSlotMask(dd.Otg, BC250_DISPLAY_FIRST_UID, BC250_DISPLAY_MAX_TARGETS) == 0x1u);
        Bc250OtgSetRunning(dd.Otg, 0u, FALSE);
        {
            DXGKARG_SETVIDPNSOURCEADDRESS flip;
            memset(&flip, 0, sizeof(flip));
            flip.VidPnSourceId = 0u;
            flip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
            flip.PrimaryAddress.QuadPart = 0x45000;
            flip.Flags.FlipOnNextVSync = 1;
            reports = 0; reported = 0; reported_target = 0;
            CHECK(Flip(&dd, &flip) == STATUS_SUCCESS && dw.Source[0].DesiredOwed);
            irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
            CHECK(reports == 1 && reported == 0x45000 && reported_target == BC250_CHILD_UID && !dw.Source[0].DesiredOwed);
        }
        /* Non-identity OTG-to-target slot mapping: Target 1 on OTG 0 yields slot mask 0x2u. */
        Setup(&dd, &dw, 0);
        Bc250OtgUnbind(dd.Otg, &dd.OtgActiveMask, 0u);
        Bc250OtgBind(dd.Otg, &dd.OtgActiveMask, 0u, BC250_CHILD_UID + 1u, 1u);
        CHECK(Bc250OtgRunningTargetSlotMask(dd.Otg, BC250_DISPLAY_FIRST_UID, BC250_DISPLAY_MAX_TARGETS) == 0x2u);

        /* 2d. All 8 (stoppedMask=0..3, first=0..1) sequential clone detach combinations:
         *     every combination retires the source strictly once (a + b == 1) and increments FlipFlushes by +1. */
        {
            unsigned stoppedMask, first;
            for (stoppedMask = 0u; stoppedMask < 4u; stoppedMask++) {
                for (first = 0u; first < 2u; first++) {
                    const ULONG second = first ^ 1u;
                    BOOLEAN retA = FALSE, retB = FALSE;
                    LONG flushes0;
                    Setup(&dd, &dw, 0);
                    dw.SourceCount = 2u;
                    dw.VSyncEnabled = 0;
                    WddmOtgBind(&dd, 0u, BC250_CHILD_UID, 0u);
                    WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 1u, 0u);
                    if ((stoppedMask & 1u) != 0u) Bc250OtgSetRunning(dd.Otg, 0u, FALSE);
                    if ((stoppedMask & 2u) != 0u) Bc250OtgSetRunning(dd.Otg, 1u, FALSE);
                    dw.Source[0].PrimaryAddress.QuadPart = 0x46000;
                    dw.Source[0].PreviousPrimaryAddress.QuadPart = 0x45000;
                    dw.Source[0].DesiredOwed = TRUE;
                    Bc250Mpo3Flipped(&dw.Source[0].Mpo3, 0x46000, 50ull, 0u);
                    flushes0 = dw.FlipFlushes;
                    CHECK(WddmDetachOtgChecked(&dd, first, &ran, &retA) == STATUS_SUCCESS && ran);
                    CHECK(WddmDetachOtgChecked(&dd, second, &ran, &retB) == STATUS_SUCCESS && ran);
                    CHECK(((retA ? 1u : 0u) + (retB ? 1u : 0u)) == 1u);
                    CHECK(dw.FlipFlushes == flushes0 + 1 && mpo_reports == 1u && mpo_id == 50ull &&
                          reports == 0u && pairedVsyncReports == 1u && dpcs == 1u);
                    CHECK(!dw.Source[0].DesiredOwed && dw.Source[0].PreviousPrimaryAddress.QuadPart == 0 &&
                          !dw.Source[0].Mpo3.PendingValid);
                }
            }
        }

        /* 2e. Simultaneous 2-OTG clone unplug in one WddmSection (WddmDetachOtgMaskChecked(0x3ul)) increments
         *     FlipFlushes strictly once (+1) and retires the owed flip with exactly one MPO3 report, even with
         *     VSyncEnabled == 0: the debt may not be cleared without a report (docs/design/vidpn-flip.md
         *     section "The retirement rule"), and no later step of a detach reports it. */
        {
            ULONG retiredMask = 0ul;
            LONG flushes0, owedRet0;
            Setup(&dd, &dw, 0);
            dw.SourceCount = 2u;
            dw.VSyncEnabled = 0;
            WddmOtgBind(&dd, 0u, BC250_CHILD_UID, 0u);
            WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 1u, 0u);
            dw.Source[0].PrimaryAddress.QuadPart = 0x47000;
            dw.Source[0].DesiredOwed = TRUE;
            Bc250Mpo3Flipped(&dw.Source[0].Mpo3, 0x47000, 60ull, 0u);
            flushes0 = dw.FlipFlushes;
            owedRet0 = dw.OwedRetired;
            reports = 0; mpo_reports = 0; mpo_id = 0;
            CHECK(WddmDetachOtgMaskChecked(&dd, 0ul, &ran, &retiredMask) == STATUS_INVALID_PARAMETER && !ran);
            CHECK(WddmDetachOtgMaskChecked(&dd, 0x100ul, &ran, &retiredMask) == STATUS_INVALID_PARAMETER && !ran);
            CHECK(WddmDetachOtgMaskChecked(&dd, 0x3ul, &ran, &retiredMask) == STATUS_SUCCESS &&
                  ran && retiredMask == 0x1ul && dw.FlipFlushes == flushes0 + 1);
            CHECK(!Bc250OtgIsBound(&dd.Otg[0]) && !Bc250OtgIsBound(&dd.Otg[1]) &&
                  !dw.Source[0].DesiredOwed && !dw.Source[0].Mpo3.PendingValid &&
                  reports == 0 && mpo_reports == 1 && mpo_id == 60ull && mpo_target == BC250_CHILD_UID &&
                  dw.OwedRetired == owedRet0 + 1 && dw.VSyncOwedWhileDisabled == 1 &&
                  dpcs == 1u && pairedVsyncReports == 1u);
        }

        /* 2e-bis. The last detach retires an owed flip exactly once, pairs the VSync report
         * and queues one DPC, independent of the idle VSync setting. */
        for (idleReports = 0; idleReports <= 1; ++idleReports) {
            LONG flushes0, owedRep0, owedRet0, vsyncRep0;
            Setup(&dd, &dw, 0);
            dw.SourceCount = 2u;
            dw.VSyncEnabled = idleReports;
            WddmOtgBind(&dd, 0u, BC250_CHILD_UID, 0u);
            WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 1u, 1u);
            dw.Source[1].PrimaryAddress.QuadPart = 0x48000;
            dw.Source[1].DesiredOwed = TRUE;
            reports = 0; mpo_reports = 0; dpcs = 0; pairedVsyncReports = 0;
            reported = 0; reported_target = 0;
            flushes0 = dw.FlipFlushes;
            owedRep0 = dw.OwedReported;
            owedRet0 = dw.OwedRetired;
            vsyncRep0 = dw.VSyncReports;
            CHECK(WddmDetachOtgChecked(&dd, 1u, &ran, &retired) == STATUS_SUCCESS && ran && retired);
            CHECK(reports == 1u && mpo_reports == 0u && reported == 0x48000 &&
                  reported_target == BC250_CHILD_UID + 1u &&
                  dpcs == 1u && pairedVsyncReports == 1u &&
                  dw.OwedReported == owedRep0 + 1 && dw.OwedRetired == owedRet0 + 1 &&
                  dw.VSyncReports == vsyncRep0 + 1 && dw.FlipFlushes == flushes0 + 1 &&
                  !dw.Source[1].DesiredOwed && dw.Source[1].PrimaryAddress.QuadPart == 0);
            /* Repeat detach must be strictly idempotent (0 extra reports or DPCs). */
            CHECK(WddmDetachOtgChecked(&dd, 1u, &ran, &retired) == STATUS_SUCCESS && ran && !retired);
            CHECK(reports == 1u && mpo_reports == 0u && dpcs == 1u && pairedVsyncReports == 1u);
        }
        {
            ULONG retiredMask = 0ul;
            LONG flushes0;
            Setup(&dd, &dw, 0);
            dw.SourceCount = 2u;
            dw.VSyncEnabled = 1;
            WddmOtgBind(&dd, 0u, BC250_CHILD_UID, 0u);
            WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 1u, 0u);
            dw.Source[0].PrimaryAddress.QuadPart = 0x47000;
            dw.Source[0].DesiredOwed = TRUE;
            Bc250Mpo3Flipped(&dw.Source[0].Mpo3, 0x47000, 60ull, 0u);
            flushes0 = dw.FlipFlushes;
            reports = 0; mpo_reports = 0; dpcs = 0; pairedVsyncReports = 0;
            mpo_id = 0ull; mpo_target = 0u;
            CHECK(WddmDetachOtgMaskChecked(&dd, 0x3ul, &ran, &retiredMask) == STATUS_SUCCESS &&
                  ran && retiredMask == 0x1ul && dw.FlipFlushes == flushes0 + 1);
            CHECK(mpo_reports == 1u && reports == 0u && mpo_id == 60ull &&
                  mpo_target == BC250_CHILD_UID &&
                  dpcs == 1u && pairedVsyncReports == 1u &&
                  dw.OwedReported == 1 && dw.OwedRetired == 1 && dw.VSyncReports == 1 &&
                  !dw.Source[0].DesiredOwed && !dw.Source[0].Mpo3.PendingValid &&
                  dw.Source[0].PrimaryAddress.QuadPart == 0);
            CHECK(WddmDetachOtgMaskChecked(&dd, 0x3ul, &ran, &retiredMask) == STATUS_SUCCESS &&
                  ran && retiredMask == 0ul && mpo_reports == 1u && dpcs == 1u);
        }

        /* A next-VSync flip on an already stopped route queues retirement. If detach wins
         * the race, the pending DPC must not report it again. */
        {
            DXGKARG_SETVIDPNSOURCEADDRESS req = { 0 };
            Setup(&dd, &dw, 0);
            dw.SourceCount = 2u;
            dw.VSyncEnabled = 0;
            CHECK(WddmOtgBindStoppedChecked(&dd, 1u, BC250_CHILD_UID + 1u, 1u, &ran) == STATUS_SUCCESS);
            req.VidPnSourceId = 1u; req.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
            req.PrimaryAddress.QuadPart = 0x48000; req.Flags.FlipOnNextVSync = 1;
            CHECK(Flip(&dd, &req) == STATUS_SUCCESS && dw.Source[1].StoppedRouteEpoch != 0u &&
                  dw.Source[1].DesiredOwed && reports == 0u && dpcs == 1u);
            CHECK(WddmDetachOtgChecked(&dd, 1u, &ran, &retired) == STATUS_SUCCESS && ran && retired);
            CHECK(reports == 1u && reported == 0x48000 && reported_target == BC250_CHILD_UID + 1u &&
                  !dw.Source[1].DesiredOwed && dw.Source[1].StoppedRouteEpoch == 0u);
            irq = DISPATCH_LEVEL; WddmDcnVsync(&dd); irq = 0;
            CHECK(reports == 1u && !mpo_reports && dw.OwedRetired == 1 && pairedVsyncReports == 1u);
        }

        /* 2f. Detaching sibling clone OTG 1 preserves surviving OTG 0 LatchedGenToken (11 -> 11). */
        Setup(&dd, &dw, 0);
        dw.SourceCount = 2u;
        WddmOtgBind(&dd, 0u, BC250_CHILD_UID, 0u);
        WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 1u, 0u);
        dd.Otg[0].LatchedGenToken = 11u;
        dd.Otg[1].LatchedGenToken = 11u;
        CHECK(WddmDetachOtgChecked(&dd, 1u, &ran, &retired) == STATUS_SUCCESS && ran && !retired);
        CHECK(dd.Otg[0].LatchedGenToken == 11u && dd.Otg[1].LatchedGenToken == 0u);

        /* 3. A flush of one source (its bit in the mask) and synchronization-error certainty tracking
         *    (before and after callback). */
        Setup(&dd, &dw, 0);
        dw.SourceCount = 2u;
        dw.Source[0].DesiredOwed = TRUE; dw.Source[0].PreviousPrimaryAddress.QuadPart = 0x11000;
        dw.Source[1].DesiredOwed = TRUE; dw.Source[1].PreviousPrimaryAddress.QuadPart = 0x21000;
        CHECK(WddmFlipFlushedChecked(&dd, 1ul << 1u, &ran) == STATUS_SUCCESS && ran);
        CHECK(!dw.Source[1].DesiredOwed && dw.Source[1].PreviousPrimaryAddress.QuadPart == 0);
        CHECK(dw.Source[0].DesiredOwed && dw.Source[0].PreviousPrimaryAddress.QuadPart == 0x11000);
        /* Sync failure before callback sets BEFORE_CB; per-source flush MUST NOT clear adapter-wide uncertainty;
         * failure after callback sets AFTER_CB; only full adapter-wide flush clears uncertainty. */
        sync_refusals = 1;
        CHECK(!NT_SUCCESS(WddmFlipFlushedChecked(&dd, 0xFFFFFFFFul, &ran)) && !ran);
        CHECK(WddmSyncUncertainAny(&dd));
        CHECK((dd.DisplayLifecycle.WriterGate.ScanoutSyncUncertain & BC250_SYNC_UNCERTAIN_BEFORE_CB) != 0L);
        CHECK(dw.Source[0].DesiredOwed);
        CHECK(WddmFlipFlushedChecked(&dd, 1ul << 1u, &ran) == STATUS_SUCCESS && ran);
        CHECK(WddmSyncUncertainAny(&dd) &&
              (dd.DisplayLifecycle.WriterGate.ScanoutSyncUncertain & BC250_SYNC_UNCERTAIN_BEFORE_CB) != 0L);
        sync_fail_after_callback = 1;
        CHECK(!NT_SUCCESS(WddmFlipFlushedChecked(&dd, 0xFFFFFFFFul, &ran)) && ran);
        CHECK((dd.DisplayLifecycle.WriterGate.ScanoutSyncUncertain & BC250_SYNC_UNCERTAIN_AFTER_CB) != 0L);
        CHECK(!dw.Source[0].DesiredOwed);
        CHECK(WddmFlipFlushedChecked(&dd, 0xFFFFFFFFul, &ran) == STATUS_SUCCESS && ran &&
              !WddmSyncUncertainAny(&dd) &&
              !Bc250WriterGateIsSyncUncertain(&dd.DisplayLifecycle.WriterGate));
        /* WddmDetachOtgChecked sets CallbackRan == TRUE and AFTER_CB when sync fails after callback ran. */
        WddmOtgBind(&dd, 1u, BC250_CHILD_UID + 1u, 1u);
        sync_fail_after_callback = 1;
        CHECK(!NT_SUCCESS(WddmDetachOtgChecked(&dd, 1u, &ran, &retired)) && ran && retired);
        CHECK((dd.DisplayLifecycle.WriterGate.ScanoutSyncUncertain & BC250_SYNC_UNCERTAIN_AFTER_CB) != 0L);
        CHECK(WddmFlipFlushedChecked(&dd, 0xFFFFFFFFul, &ran) == STATUS_SUCCESS && !WddmSyncUncertainAny(&dd));
    }

    /* A failed bind must reach the caller both before and after the synchronized callback.
     * With WDDM live, a missing callback cannot permit an unlocked bind. */
    {
        BC250_DEVICE bd; BC250_WDDM bw;
        Setup(&bd, &bw, 0);
        bw.SourceCount = 2u;
        sync_refusals = 1;
        CHECK(WddmOtgBindStoppedChecked(&bd, 0u, BC250_CHILD_UID, 1u, NULL) == STATUS_UNSUCCESSFUL &&
              Bc250OtgIsRunning(&bd.Otg[0]) && bd.Otg[0].SourceId == 0u && bw.Source[1].LastTargetId == 0u);
        CHECK((bd.DisplayLifecycle.WriterGate.ScanoutSyncUncertain & BC250_SYNC_UNCERTAIN_BEFORE_CB) != 0L);
        sync_fail_after_callback = 1;
        CHECK(WddmOtgBindStoppedChecked(&bd, 0u, BC250_CHILD_UID, 1u, NULL) == STATUS_UNSUCCESSFUL &&
              !Bc250OtgIsRunning(&bd.Otg[0]) && bd.Otg[0].SourceId == 1u && bw.Source[1].LastTargetId == BC250_CHILD_UID);
        CHECK((bd.DisplayLifecycle.WriterGate.ScanoutSyncUncertain & BC250_SYNC_UNCERTAIN_AFTER_CB) != 0L);
        bd.Dxgk.DxgkCbSynchronizeExecution = NULL;
        CHECK(WddmOtgBindStoppedChecked(&bd, 0u, BC250_CHILD_UID, 0u, NULL) == STATUS_DEVICE_NOT_READY &&
              bd.Otg[0].SourceId == 1u && bw.WriterSyncFailed == 3);
    }

    /* Four-step WddmSection writer protocol: 3-point D3/TDR interposition, claim tokens, and multi-source rollback. */
    {
        BC250_WDDM gw; BC250_DEVICE gd;
        BOOLEAN untouched = FALSE, ran = FALSE;
        unsigned hwBefore;
        BC250_WRITER_CLAIM claimA, claimB, claimTmp;

        /* Point 1: D3 closes writer admission BEFORE WddmPrimaryExclusiveBeginClaim -> non-exempt writer refused,
         * exempt power-resume writer admitted without self-deadlock, reopen restores normal writer admission. */
        Setup(&gd, &gw, 0);
        gw.SourceCount = 2u;
        CHECK(WddmWriterGatePause(&gd, BC250_WRITER_BARRIER_D3, BC250_WRITER_D3_EXEMPT_MASK, FALSE, &ran) && ran);
        hwBefore = hardware;
        CHECK(!WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_MODESET_COMMIT, &claimTmp, &untouched) &&
              untouched && hardware == hwBefore && !gw.Source[0].WriterActive && gw.Faulting == 0);
        CHECK(WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_LINK_RESUME, &claimTmp, &untouched) &&
              gw.Source[0].WriterActive);
        CHECK(WddmPrimaryExclusiveEndClaim(&gd, &claimTmp, FALSE) == STATUS_SUCCESS && !gw.Source[0].WriterActive);
        CHECK(WddmWriterGateResume(&gd, BC250_WRITER_BARRIER_D3, &ran) && ran);
        CHECK(WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_MODESET_COMMIT, &claimTmp, &untouched) &&
              gw.Source[0].WriterActive);
        CHECK(WddmPrimaryExclusiveEndClaim(&gd, &claimTmp, FALSE) == STATUS_SUCCESS && !gw.Source[0].WriterActive);

        /* Point 2 & Point 3: AdvanceEpoch retires active stale writer A under L (and closes A's open W-u record)
         * so new-epoch Begin B succeeds immediately; late ResumeClaim(A)/EndClaim(A), zero-epoch tokens carrying B's
         * Generation, and reused-Generation stale End reject with STATUS_INVALID_DEVICE_STATE, ZERO HW writes,
         * ZERO Faulting, and ZERO mutation of B or B's open W-u record. */
        Setup(&gd, &gw, 0);
        gw.SourceCount = 2u;
        gw.Source[0].PrimaryAddress.QuadPart = 0x55000;
        gw.Source[0].PrimaryPitch = 5632;
        gw.Source[0].PrimaryBytes = 5632ull * 768;
        gw.Source[0].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        gw.Source[0].DesiredOwed = TRUE;
        CHECK(WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_LINK_COMMIT, &claimA, &untouched) &&
              gw.Source[0].WriterActive && claimA.Epoch != 0ul);
        {
            BC250_WDDM_WU_COPY wu;
            DXGKARG_SETVIDPNSOURCEADDRESS wuReq;
            BC250_WRITER_CLAIM zeroEpoch, reusedA;
            memset(&wuReq, 0, sizeof(wuReq));
            wuReq.VidPnSourceId = 0u;
            wuReq.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
            wuReq.PrimaryAddress.QuadPart = 0x55100;
            gw.Source[0].DepositSequence = 1;
            in_lock = 1;
            WddmWuRecord(&gw, &gw.Source[0], &wuReq, claimA.Generation + 1u);
            in_lock = 0;
            CHECK(WuCopy(&gd, &wu) && wu.Next == 1 && wu.Records[0].End == BC250_WU_OPEN);
            CHECK(WddmWriterGatePause(&gd, BC250_WRITER_BARRIER_D3, BC250_WRITER_D3_EXEMPT_MASK, TRUE, &ran) && ran);
            /* AdvanceEpoch retired A immediately under L, closing A's W-u record and marking PrimaryNeedsRestore. */
            CHECK(!gw.Source[0].WriterActive && (gw.Source[0].PrimarySequence & 1) == 0 &&
                  gw.Source[0].PrimaryNeedsRestore);
            CHECK(WuCopy(&gd, &wu) && wu.Records[0].End != BC250_WU_OPEN);
            CHECK(WddmWriterGateResume(&gd, BC250_WRITER_BARRIER_D3, &ran) && ran);
            /* New writer B immediately claims source 0 on the new epoch. */
            CHECK(WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_MODESET_COMMIT, &claimB, &untouched) &&
                  gw.Source[0].WriterActive && claimB.Epoch != claimA.Epoch);
            /* Stale A ResumeClaim, zero-epoch ResumeClaim/EndClaim carrying B's Generation, and stale EndClaim reject
             * cleanly without touching B, writing hardware, or tripping E5. */
            hwBefore = hardware;
            CHECK(WddmWriterResumeClaim(&gd, &claimA) == STATUS_INVALID_DEVICE_STATE && !gw.Source[0].WriterResumed);
            zeroEpoch.SourceId = 0u; zeroEpoch.Generation = claimB.Generation; zeroEpoch.Epoch = 0ul;
            CHECK(WddmWriterResumeClaim(&gd, &zeroEpoch) == STATUS_INVALID_DEVICE_STATE && !gw.Source[0].WriterResumed);
            CHECK(WddmPrimaryExclusiveEndClaim(&gd, &zeroEpoch, FALSE) == STATUS_INVALID_DEVICE_STATE);
            CHECK(hardware == hwBefore && gw.Source[0].WriterActive && gw.Source[0].WriterEpoch == claimB.Epoch &&
                  (ULONG)gw.Source[0].PrimarySequence == claimB.Generation + 1u &&
                  gw.Faulting == 0 && gw.WriterRecovery == 0);
            CHECK(WddmPrimaryExclusiveEndClaim(&gd, &claimA, FALSE) == STATUS_INVALID_DEVICE_STATE);
            CHECK(hardware == hwBefore && gw.Source[0].WriterActive && gw.Source[0].WriterEpoch == claimB.Epoch &&
                  (ULONG)gw.Source[0].PrimarySequence == claimB.Generation + 1u &&
                  gw.Faulting == 0 && gw.WriterRecovery == 0);
            /* Reused-generation test: even if A carries the EXACT SAME Generation as live B (reused Generation ==
             * genB) and B has an open W-u record, stale EndClaim(A) leaves B and B's open W-u record completely untouched. */
            reusedA = claimA;
            reusedA.Generation = claimB.Generation;
            gw.Source[0].DepositSequence = 2;
            in_lock = 1;
            WddmWuRecord(&gw, &gw.Source[0], &wuReq, claimB.Generation + 1u);
            in_lock = 0;
            CHECK(WuCopy(&gd, &wu) && wu.Next == 2 && wu.Records[1].End == BC250_WU_OPEN);
            CHECK(WddmPrimaryExclusiveEndClaim(&gd, &reusedA, FALSE) == STATUS_INVALID_DEVICE_STATE);
            CHECK(hardware == hwBefore && gw.Source[0].WriterActive && gw.Source[0].WriterEpoch == claimB.Epoch &&
                  (ULONG)gw.Source[0].PrimarySequence == claimB.Generation + 1u &&
                  gw.Faulting == 0 && gw.WriterRecovery == 0);
            CHECK(WuCopy(&gd, &wu) && wu.Records[1].End == BC250_WU_OPEN);
            /* B itself resumes and ends cleanly, closing its own W-u record. */
            CHECK(WddmWriterResumeClaim(&gd, &claimB) == STATUS_SUCCESS && gw.Source[0].WriterResumed);
            CHECK(WddmPrimaryExclusiveEndClaim(&gd, &claimB, FALSE) == STATUS_SUCCESS && !gw.Source[0].WriterActive);
            CHECK(WuCopy(&gd, &wu) && wu.Records[1].End != BC250_WU_OPEN);
        }

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        /* Lab flavour: stale probe A calling WddmLatchProbeCheck(Fail=TRUE) on a reused Generation while probe B
         * owns the slot returns STATUS_INVALID_DEVICE_STATE with zero Faulting/WriterRecovery and B intact. */
        {
            BC250_WRITER_CLAIM probeA, probeB, zeroProbe;
            Setup(&gd, &gw, 0);
            gw.SourceCount = 2u;
            CHECK(WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_LATCH_PROBE, &probeA, &untouched));
            CHECK(WddmWriterResumeClaim(&gd, &probeA) == STATUS_SUCCESS);
            CHECK(WddmWriterGatePause(&gd, BC250_WRITER_BARRIER_D3, BC250_WRITER_D3_EXEMPT_MASK, TRUE, &ran) && ran);
            CHECK(WddmWriterGateResume(&gd, BC250_WRITER_BARRIER_D3, &ran) && ran);
            CHECK(WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_LATCH_PROBE, &probeB, &untouched));
            CHECK(WddmWriterResumeClaim(&gd, &probeB) == STATUS_SUCCESS);
            gw.Source[0].PrimarySequence = (LONG)(probeA.Generation + 1u);
            probeB.Generation = probeA.Generation;
            CHECK(WddmLatchProbeCheck(&gd, &probeA, TRUE) == STATUS_INVALID_DEVICE_STATE);
            zeroProbe.SourceId = 0u; zeroProbe.Generation = probeB.Generation; zeroProbe.Epoch = 0ul;
            CHECK(WddmLatchProbeCheck(&gd, &zeroProbe, TRUE) == STATUS_INVALID_DEVICE_STATE);
            CHECK(gw.Faulting == 0 && gw.WriterRecovery == 0 && gw.Source[0].WriterActive &&
                  gw.Source[0].WriterResumed && gw.Source[0].WriterEpoch == probeB.Epoch);
            CHECK(WddmLatchProbeCheck(&gd, &probeB, FALSE) == STATUS_SUCCESS);
            CHECK(WddmPrimaryExclusiveEndClaim(&gd, &probeB, FALSE) == STATUS_SUCCESS && !gw.Source[0].WriterActive);
        }
#endif

        /* Same-epoch corruption (matching epoch, wrong generation) STILL triggers E5 fault cleanly. */
        Setup(&gd, &gw, 0);
        gw.SourceCount = 2u;
        CHECK(WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_MODESET_COMMIT, &claimA, &untouched));
        {
            BC250_WRITER_CLAIM bogus = claimA;
            bogus.Generation = claimA.Generation + 4u;
            CHECK(WddmPrimaryExclusiveEndClaim(&gd, &bogus, FALSE) == STATUS_INVALID_DEVICE_STATE);
            CHECK(gw.WriterRecovery != 0 || gw.Faulting != 0);
        }

        /* Stale-epoch WddmWriterRetiredLocked: writer A pauses inside DcnWriterBridgeRetire, AdvanceEpoch retires A
         * and B claims source 0 -> A finishes retire and enters WddmWriterRetiredLocked -> rejected without touching B or E5. */
        Setup(&gd, &gw, 0);
        gw.SourceCount = 2u;
        memset(&g_retireHookClaimB, 0, sizeof(g_retireHookClaimB));
        retire_hook = TestRetireHookAdvanceAndBeginB;
        CHECK(!WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_MODESET_COMMIT, &claimA, &untouched));
        CHECK(gw.Source[0].WriterActive && gw.Source[0].WriterEpoch == g_retireHookClaimB.Epoch &&
              (ULONG)gw.Source[0].PrimarySequence == g_retireHookClaimB.Generation + 1u &&
              gw.Faulting == 0 && gw.WriterRecovery == 0);
        CHECK(WddmPrimaryExclusiveEndClaim(&gd, &g_retireHookClaimB, FALSE) == STATUS_SUCCESS &&
              !gw.Source[0].WriterActive);

        /* Deferred EPOCH_PENDING: Pause(..., AdvanceEpoch=TRUE) fails sync before callback -> latches BEFORE_CB | EPOCH_PENDING;
         * adapter-wide WddmFlipFlushedChecked clears BEFORE_CB while PRESERVING EPOCH_PENDING; WddmWriterGateResume
         * executes deferred AdvanceEpoch under L before clearing barrier. */
        Setup(&gd, &gw, 0);
        gw.SourceCount = 2u;
        {
            unsigned long ep0 = Bc250WriterGateEnsureEpoch(&gd.DisplayLifecycle.WriterGate);
            sync_refusals = 1;
            CHECK(!WddmWriterGatePause(&gd, BC250_WRITER_BARRIER_D3, BC250_WRITER_D3_EXEMPT_MASK, TRUE, &ran) && !ran);
            CHECK((WddmSyncUncertainBits(&gd) & (BC250_SYNC_UNCERTAIN_BEFORE_CB | BC250_SYNC_UNCERTAIN_EPOCH_PENDING)) ==
                  (BC250_SYNC_UNCERTAIN_BEFORE_CB | BC250_SYNC_UNCERTAIN_EPOCH_PENDING));
            CHECK(WddmFlipFlushedChecked(&gd, 0xFFFFFFFFul, &ran) == STATUS_SUCCESS && ran);
            CHECK((WddmSyncUncertainBits(&gd) & BC250_SYNC_UNCERTAIN_BEFORE_CB) == 0ul);
            CHECK((WddmSyncUncertainBits(&gd) & BC250_SYNC_UNCERTAIN_EPOCH_PENDING) != 0ul);
            CHECK(WddmWriterGateResume(&gd, BC250_WRITER_BARRIER_D3, &ran) && ran);
            CHECK(Bc250WriterGateEpoch(&gd.DisplayLifecycle.WriterGate) != ep0);
            CHECK(!WddmSyncUncertainAny(&gd));
        }
    }

    /* TDR multi-source display state preservation, writer barrier, Case (a)/(b) sync faults, recovery, and 3-point interposition. */
    {
        BC250_WDDM tw; BC250_DEVICE td;
        DXGKARG_SETVIDPNSOURCEADDRESS flip;
        BC250_WRITER_CLAIM claimA, claimB, claimTmp, reusedA, zeroClaim;
        LONG oldGen0, oldGen1, flushesBefore;
        unsigned long epochBefore;
        unsigned hwBefore, liftsBefore;
        BOOLEAN untouched = FALSE, ran = FALSE;

        /* 1. Normal multi-source TDR preservation: invalidates ALL OTGs 0..1, flushes all sources once,
         *    marks PrimaryNeedsRestore = TRUE across sources 0 & 1, advances LifecycleEpoch, demotes CommitBlankPending 2->1. */
        Setup(&td, &tw, 0);
        tw.SourceCount = 2u;
        WddmOtgBind(&td, 0u, BC250_CHILD_UID, 0u);
        WddmOtgBind(&td, 1u, BC250_CHILD_UID + 1u, 1u);
        oldGen0 = td.Otg[0].RouteGen; oldGen1 = td.Otg[1].RouteGen;
        td.Otg[0].PendingAckGen = oldGen0; td.Otg[0].LatchedGenToken = 5u;
        td.Otg[1].PendingAckGen = oldGen1; td.Otg[1].LatchedGenToken = 7u;
        tw.Source[0].DesiredOwed = TRUE; tw.Source[0].PrimaryNeedsRestore = FALSE;
        tw.Source[1].DesiredOwed = TRUE; tw.Source[1].RetireOwed = TRUE; tw.Source[1].PrimaryNeedsRestore = FALSE;
        td.CommitBlankPending = 2;
        epochBefore = Bc250WriterGateEpoch(&td.DisplayLifecycle.WriterGate);
        flushesBefore = tw.FlipFlushes;
        WddmTdrPreserveDisplayState(&td);
        CHECK(td.CommitBlankPending == 1);
        CHECK(td.Otg[0].RouteGen != oldGen0 && td.Otg[0].PendingAckGen == 0 && td.Otg[0].LatchedGenToken == 0u);
        CHECK(td.Otg[1].RouteGen != oldGen1 && td.Otg[1].PendingAckGen == 0 && td.Otg[1].LatchedGenToken == 0u);
        CHECK(!tw.Source[0].DesiredOwed && !tw.Source[1].DesiredOwed && !tw.Source[1].RetireOwed);
        CHECK(tw.Source[0].PrimaryNeedsRestore && tw.Source[1].PrimaryNeedsRestore);
        CHECK(tw.FlipFlushes == flushesBefore + 1);
        CHECK(Bc250WriterGateEpoch(&td.DisplayLifecycle.WriterGate) != epochBefore);
        CHECK(WddmDisplayReadyPictureAllowed(&td));
        CHECK(WddmTdrWriterBarrierRelease(&td) &&
              (td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) == 0ul);

        /* 2. Case (a) sync refused BEFORE callback on WddmFlipFlushedChecked during TDR:
         *    CallbackRan == FALSE, debts stay unresolved, ScanoutSyncUncertain has BEFORE_CB,
         *    PrimaryNeedsRestore == TRUE across all active sources, ready-picture gate blocks CommitBlankLift
         *    and PrimaryNeedsRestore clearing; healthy RestartFromTimeout release recovers cleanly. */
        Setup(&td, &tw, 0);
        tw.SourceCount = 2u;
        WddmOtgBind(&td, 0u, BC250_CHILD_UID, 0u);
        WddmOtgBind(&td, 1u, BC250_CHILD_UID + 1u, 1u);
        tw.Source[0].DesiredOwed = TRUE; tw.Source[0].PrimaryNeedsRestore = FALSE;
        tw.Source[1].DesiredOwed = TRUE; tw.Source[1].PrimaryNeedsRestore = FALSE;
        td.CommitBlankPending = 2;
        CHECK(WddmTdrWriterBarrierEnter(&td, NULL));
        sync_refuse_routine = WddmFlipFlushedLocked;
        flushesBefore = tw.FlipFlushes;
        WddmTdrPreserveDisplayState(&td);
        CHECK(td.CommitBlankPending == 1);
        CHECK(tw.FlipFlushes == flushesBefore);
        CHECK(tw.Source[0].DesiredOwed && tw.Source[1].DesiredOwed);
        CHECK(tw.Source[0].PrimaryNeedsRestore && tw.Source[1].PrimaryNeedsRestore);
        CHECK((WddmSyncUncertainBits(&td) & BC250_SYNC_UNCERTAIN_BEFORE_CB) != 0ul);
        CHECK(!WddmDisplayReadyPictureAllowed(&td));
        memset(&flip, 0, sizeof(flip));
        flip.VidPnSourceId = 0u; flip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
        flip.PrimaryAddress.QuadPart = 0x62000; flip.Flags.FlipOnNextVSync = 1;
        liftsBefore = commit_blank_lifts;
        CHECK(Flip(&td, &flip) == STATUS_SUCCESS);
        CHECK(commit_blank_lifts == liftsBefore && td.CommitBlankPending == 1 && tw.Source[0].PrimaryNeedsRestore);
        /* Healthy RestartFromTimeout release recovers transient BEFORE_CB while preserving PrimaryNeedsRestore. */
        CHECK(WddmTdrWriterBarrierRelease(&td));
        CHECK(!WddmSyncUncertainAny(&td) && WddmDisplayReadyPictureAllowed(&td));
        CHECK((td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) == 0ul);
        CHECK(tw.Source[0].PrimaryNeedsRestore && tw.Source[1].PrimaryNeedsRestore);
        flip.PrimaryAddress.QuadPart = 0x63000;
        CHECK(Flip(&td, &flip) == STATUS_SUCCESS && commit_blank_lifts == liftsBefore + 1 &&
              td.CommitBlankPending == 0 && !tw.Source[0].PrimaryNeedsRestore);

        /* 3. Case (b) sync error AFTER callback on WddmFlipFlushedChecked:
         *    CallbackRan == TRUE, debts cleared once (zero duplicate completion), AFTER_CB set, ready-picture gate
         *    blocked; live sync failure or AccessLostFence on release keeps barrier CLOSED with zero out-of-section write. */
        Setup(&td, &tw, 0);
        tw.SourceCount = 2u;
        WddmOtgBind(&td, 0u, BC250_CHILD_UID, 0u);
        WddmOtgBind(&td, 1u, BC250_CHILD_UID + 1u, 1u);
        tw.Source[0].DesiredOwed = TRUE; tw.Source[0].PrimaryNeedsRestore = FALSE;
        tw.Source[1].DesiredOwed = TRUE; tw.Source[1].PrimaryNeedsRestore = FALSE;
        td.CommitBlankPending = 1;
        CHECK(WddmTdrWriterBarrierEnter(&td, NULL));
        flushesBefore = tw.FlipFlushes;
        sync_fail_after_callback = 1;
        CHECK(!NT_SUCCESS(WddmFlipFlushedChecked(&td, 0xFFFFFFFFul, &ran)) && ran);
        CHECK(tw.FlipFlushes == flushesBefore + 1 && !tw.Source[0].DesiredOwed && !tw.Source[1].DesiredOwed);
        CHECK((WddmSyncUncertainBits(&td) & BC250_SYNC_UNCERTAIN_AFTER_CB) != 0ul);
        CHECK(!WddmDisplayReadyPictureAllowed(&td));
        liftsBefore = commit_blank_lifts;
        flip.PrimaryAddress.QuadPart = 0x64000;
        CHECK(Flip(&td, &flip) == STATUS_SUCCESS && commit_blank_lifts == liftsBefore && td.CommitBlankPending == 1);
        /* AccessLostFence set -> release fails closed, keeps barrier closed & uncertainty set. */
        Bc250DisplayLifecycleSetFence(&td.DisplayLifecycle, BC250_DISPLAY_FENCE_ACCESS_LOST);
        CHECK(!WddmTdrWriterBarrierRelease(&td));
        CHECK((td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) != 0ul);
        CHECK(!WddmDisplayReadyPictureAllowed(&td));
        td.DisplayLifecycle.AccessLostFence = BC250_DISPLAY_FENCE_NONE;
        /* Live sync failure on recovery flush during release -> fails closed, keeps barrier closed. */
        sync_refusals = 1;
        CHECK(!WddmTdrWriterBarrierRelease(&td));
        CHECK((td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) != 0ul &&
              WddmSyncUncertainAny(&td));
        /* Healthy release clears transient AFTER_CB and reopens admission; next flip restores picture. */
        CHECK(WddmTdrWriterBarrierRelease(&td) && !WddmSyncUncertainAny(&td) &&
              (td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) == 0ul &&
              WddmDisplayReadyPictureAllowed(&td));
        flip.PrimaryAddress.QuadPart = 0x65000;
        CHECK(Flip(&td, &flip) == STATUS_SUCCESS && commit_blank_lifts == liftsBefore + 1 &&
              td.CommitBlankPending == 0 && !tw.Source[0].PrimaryNeedsRestore);

        /* 4. Deferred EPOCH_PENDING during TDR: AdvanceEpoch sync refusal latches EPOCH_PENDING -> healthy
         *    WddmTdrWriterBarrierRelease executes deferred AdvanceEpoch (retiring stale writer) before reopening barrier. */
        Setup(&td, &tw, 0);
        tw.SourceCount = 2u;
        CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_LINK_COMMIT, &claimA, &untouched));
        epochBefore = Bc250WriterGateEpoch(&td.DisplayLifecycle.WriterGate);
        CHECK(WddmWriterGatePause(&td, BC250_WRITER_BARRIER_TDR, BC250_WRITER_TDR_EXEMPT_MASK, FALSE, &ran) && ran);
        sync_refuse_routine = WddmWriterGateLocked;
        WddmTdrPreserveDisplayState(&td);
        CHECK((WddmSyncUncertainBits(&td) & BC250_SYNC_UNCERTAIN_EPOCH_PENDING) != 0ul);
        CHECK(Bc250WriterGateEpoch(&td.DisplayLifecycle.WriterGate) == epochBefore);
        CHECK(WddmTdrWriterBarrierRelease(&td));
        CHECK(Bc250WriterGateEpoch(&td.DisplayLifecycle.WriterGate) != epochBefore);
        CHECK(!tw.Source[0].WriterActive && !WddmSyncUncertainAny(&td) &&
              (td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) == 0ul);

        /* 5. 3-point writer-pause interposition with TDR + claim tokens + barrier release on failure exit:
         *    Point 1 (before claim): TDR barrier refuses modeset writer with *Untouched = TRUE, exempts power writer,
         *    and release fails closed (zero out-of-section write) on open sync failure before succeeding on healthy sync. */
        Setup(&td, &tw, 0);
        tw.SourceCount = 2u;
        CHECK(WddmTdrWriterBarrierEnter(&td, NULL));
        CHECK((td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) != 0ul);
        hwBefore = hardware;
        CHECK(!WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_MODESET_COMMIT, &claimTmp, &untouched) &&
              untouched && hardware == hwBefore && !tw.Source[0].WriterActive && tw.Faulting == 0);
        CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_LINK_SUSPEND, &claimTmp, &untouched) &&
              tw.Source[0].WriterActive);
        CHECK(WddmPrimaryExclusiveEndClaim(&td, &claimTmp, FALSE) == STATUS_SUCCESS && !tw.Source[0].WriterActive);
        /* Open sync refusal leaves barrier CLOSED (zero out-of-section mutation); healthy retry reopens cleanly. */
        sync_refusals = 1;
        CHECK(!WddmTdrWriterBarrierRelease(&td));
        CHECK((td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) != 0ul &&
              WddmSyncUncertainAny(&td));
        CHECK(WddmTdrWriterBarrierRelease(&td));
        CHECK((td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) == 0ul &&
              !WddmSyncUncertainAny(&td));
        CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_MODESET_COMMIT, &claimTmp, &untouched) &&
              tw.Source[0].WriterActive);
        CHECK(WddmPrimaryExclusiveEndClaim(&td, &claimTmp, FALSE) == STATUS_SUCCESS && !tw.Source[0].WriterActive);

        /* Point 2 (after claim while holding source): WddmTdrWriterBarrierEnter drains active writer OUTSIDE WddmSection. */
        Setup(&td, &tw, 0);
        tw.SourceCount = 2u;
        CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_MODESET_COMMIT, &claimTmp, NULL) &&
              tw.Source[0].WriterActive);
        delay_wddm = &tw; delay_release_at = 2; delays = 0;
        CHECK(WddmTdrWriterBarrierEnter(&td, NULL));
        CHECK(delays == 2 && !tw.Source[0].WriterActive &&
              (td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) != 0ul);
        delay_wddm = NULL; delay_release_at = 0;
        CHECK(WddmTdrWriterBarrierRelease(&td));

        /* Point 3 (after HW work just before End): TDR retires A & closes A's W-u record -> Restart -> B claims
         * immediately -> late ResumeClaim(A), EndClaim(A), reused-Generation EndClaim(A), zero-epoch EndClaim, and
         * (Lab) stale LatchProbeCheck all reject with STATUS_INVALID_DEVICE_STATE, ZERO HW writes, ZERO E5 fault,
         * and ZERO touch on B or B's open W-u record. */
        Setup(&td, &tw, 0);
        tw.SourceCount = 2u;
        tw.Source[0].PrimaryAddress.QuadPart = 0x66000;
        tw.Source[0].PrimaryPitch = 5632;
        tw.Source[0].PrimaryBytes = 5632ull * 768;
        tw.Source[0].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        tw.Source[0].DesiredOwed = TRUE;
        CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_LINK_COMMIT, &claimA, &untouched) &&
              tw.Source[0].WriterActive);
        {
            BC250_WDDM_WU_COPY wu;
            DXGKARG_SETVIDPNSOURCEADDRESS wuReq;
            memset(&wuReq, 0, sizeof(wuReq));
            wuReq.VidPnSourceId = 0u; wuReq.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
            wuReq.PrimaryAddress.QuadPart = 0x66100;
            tw.Source[0].DepositSequence = 1;
            in_lock = 1;
            WddmWuRecord(&tw, &tw.Source[0], &wuReq, claimA.Generation + 1u);
            in_lock = 0;
            CHECK(WuCopy(&td, &wu) && wu.Next == 1 && wu.Records[0].End == BC250_WU_OPEN);
            WddmTdrPreserveDisplayState(&td);
            CHECK(!tw.Source[0].WriterActive && (tw.Source[0].PrimarySequence & 1) == 0 &&
                  WuCopy(&td, &wu) && wu.Records[0].End != BC250_WU_OPEN);
            CHECK(WddmTdrWriterBarrierRelease(&td));
            CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_MODESET_COMMIT, &claimB, &untouched) &&
                  tw.Source[0].WriterActive && claimB.Epoch != claimA.Epoch);
            tw.Source[0].DepositSequence = 2;
            in_lock = 1;
            WddmWuRecord(&tw, &tw.Source[0], &wuReq, claimB.Generation + 1u);
            in_lock = 0;
            CHECK(WuCopy(&td, &wu) && wu.Next == 2 && wu.Records[1].End == BC250_WU_OPEN);
            hwBefore = hardware;
            reusedA = claimA; reusedA.Generation = claimB.Generation;
            zeroClaim.SourceId = 0u; zeroClaim.Generation = claimB.Generation; zeroClaim.Epoch = 0ul;
            CHECK(WddmWriterResumeClaim(&td, &claimA) == STATUS_INVALID_DEVICE_STATE && !tw.Source[0].WriterResumed);
            CHECK(WddmWriterResumeClaim(&td, &zeroClaim) == STATUS_INVALID_DEVICE_STATE && !tw.Source[0].WriterResumed);
            CHECK(WddmPrimaryExclusiveEndClaim(&td, &claimA, FALSE) == STATUS_INVALID_DEVICE_STATE);
            CHECK(WddmPrimaryExclusiveEndClaim(&td, &reusedA, FALSE) == STATUS_INVALID_DEVICE_STATE);
            CHECK(WddmPrimaryExclusiveEndClaim(&td, &zeroClaim, FALSE) == STATUS_INVALID_DEVICE_STATE);
            CHECK(hardware == hwBefore && tw.Source[0].WriterActive && tw.Source[0].WriterEpoch == claimB.Epoch &&
                  (ULONG)tw.Source[0].PrimarySequence == claimB.Generation + 1u &&
                  tw.Faulting == 0 && tw.WriterRecovery == 0);
            CHECK(WuCopy(&td, &wu) && wu.Records[1].End == BC250_WU_OPEN);
            CHECK(WddmPrimaryExclusiveEndClaim(&td, &claimB, FALSE) == STATUS_SUCCESS && !tw.Source[0].WriterActive);
            CHECK(WuCopy(&td, &wu) && wu.Records[1].End != BC250_WU_OPEN);
        }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        /* Lab flavour: stale probe A after TDR -> Restart -> probe B on reused Generation rejected with 0 Faulting. */
        {
            BC250_WRITER_CLAIM pA, pB, pReused;
            Setup(&td, &tw, 0);
            tw.SourceCount = 2u;
            CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_LATCH_PROBE, &pA, &untouched));
            CHECK(WddmWriterResumeClaim(&td, &pA) == STATUS_SUCCESS);
            WddmTdrPreserveDisplayState(&td);
            CHECK(WddmTdrWriterBarrierRelease(&td));
            CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_LATCH_PROBE, &pB, &untouched));
            CHECK(WddmWriterResumeClaim(&td, &pB) == STATUS_SUCCESS);
            pReused = pA; pReused.Generation = pB.Generation;
            CHECK(WddmLatchProbeCheck(&td, &pReused, TRUE) == STATUS_INVALID_DEVICE_STATE);
            CHECK(tw.Faulting == 0 && tw.WriterRecovery == 0 && tw.Source[0].WriterActive &&
                  tw.Source[0].WriterResumed && tw.Source[0].WriterEpoch == pB.Epoch);
            CHECK(WddmPrimaryExclusiveEndClaim(&td, &pB, FALSE) == STATUS_SUCCESS);
        }
#endif

        /* 7. Drain timeout in WddmTdrWriterBarrierEnter advances LifecycleEpoch BEFORE HW reset,
         *    retiring stuck writer so late ResumeClaim/EndClaim reject even before PreserveDisplayState. */
        {
            BOOLEAN alreadyClosed = TRUE;
            Setup(&td, &tw, 0);
            tw.SourceCount = 2u;
            tw.Source[0].PrimaryAddress.QuadPart = 0x68000;
            tw.Source[0].PrimaryPitch = 5632;
            tw.Source[0].PrimaryBytes = 5632ull * 768;
            tw.Source[0].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
            CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_MODESET_COMMIT, &claimA, &untouched) &&
                  tw.Source[0].WriterActive);
            epochBefore = Bc250WriterGateEpoch(&td.DisplayLifecycle.WriterGate);
            delay_wddm = NULL; delay_release_at = 0; delays = 0;
            CHECK(WddmTdrWriterBarrierEnter(&td, &alreadyClosed) && !alreadyClosed);
            CHECK(delays >= BC250_WDDM_TDR_WRITER_DRAIN_MS);
            CHECK(Bc250WriterGateEpoch(&td.DisplayLifecycle.WriterGate) != epochBefore);
            CHECK(!tw.Source[0].WriterActive && (tw.Source[0].PrimarySequence & 1) == 0 &&
                  tw.Source[0].PrimaryNeedsRestore && tw.Source[1].PrimaryNeedsRestore);
            hwBefore = hardware;
            CHECK(WddmWriterResumeClaim(&td, &claimA) == STATUS_INVALID_DEVICE_STATE);
            CHECK(WddmPrimaryExclusiveEndClaim(&td, &claimA, FALSE) == STATUS_INVALID_DEVICE_STATE);
            CHECK(hardware == hwBefore && tw.Faulting == 0);
            /* Re-entrant Enter while TDR barrier is already closed reports alreadyClosed == TRUE. */
            alreadyClosed = FALSE;
            CHECK(WddmTdrWriterBarrierEnter(&td, &alreadyClosed) && alreadyClosed);
            CHECK(WddmTdrWriterBarrierRelease(&td));
        }

        /* 8. EPOCH_PENDING rejects pre-TDR stale claim immediately in WddmWriterIsStaleLocked (zero HW
         *    writes), and an exempt writer drains EPOCH_PENDING inside WddmWriterBeginLocked. */
        Setup(&td, &tw, 0);
        tw.SourceCount = 2u;
        tw.Source[0].PrimaryAddress.QuadPart = 0x69000;
        tw.Source[0].PrimaryPitch = 5632;
        tw.Source[0].PrimaryBytes = 5632ull * 768;
        tw.Source[0].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_LINK_COMMIT, &claimA, &untouched) &&
              tw.Source[0].WriterActive);
        epochBefore = Bc250WriterGateEpoch(&td.DisplayLifecycle.WriterGate);
        CHECK(WddmWriterGatePause(&td, BC250_WRITER_BARRIER_TDR, BC250_WRITER_TDR_EXEMPT_MASK, FALSE, &ran) && ran);
        sync_refuse_routine = WddmWriterGateLocked;
        CHECK(!WddmWriterGatePause(&td, BC250_WRITER_BARRIER_TDR, BC250_WRITER_TDR_EXEMPT_MASK, TRUE, &ran) && !ran);
        CHECK((WddmSyncUncertainBits(&td) & BC250_SYNC_UNCERTAIN_EPOCH_PENDING) != 0ul);
        CHECK(Bc250WriterGateEpoch(&td.DisplayLifecycle.WriterGate) == epochBefore);
        hwBefore = hardware;
        CHECK(WddmWriterResumeClaim(&td, &claimA) == STATUS_INVALID_DEVICE_STATE && !tw.Source[0].WriterResumed);
        CHECK(WddmPrimaryExclusiveEndClaim(&td, &claimA, FALSE) == STATUS_INVALID_DEVICE_STATE);
        CHECK(hardware == hwBefore && tw.Source[0].PrimaryNeedsRestore && tw.Faulting == 0);
        /* Exempt writer enters BeginLocked: flushes EPOCH_PENDING, retires claimA, gets new epoch. */
        CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_LINK_RESUME, &claimB, &untouched) &&
              tw.Source[0].WriterActive && claimB.Epoch != epochBefore &&
              (WddmSyncUncertainBits(&td) & BC250_SYNC_UNCERTAIN_EPOCH_PENDING) == 0ul);
        CHECK(WddmPrimaryExclusiveEndClaim(&td, &claimB, FALSE) == STATUS_SUCCESS && !tw.Source[0].WriterActive);
        CHECK(WddmTdrWriterBarrierRelease(&td));

        /* 9. Refused TDR during D3 or Stopping preserves D3 BEFORE_CB/AFTER_CB and queued D3 flips. */
        Setup(&td, &tw, 0);
        tw.SourceCount = 2u;
        tw.Source[0].DesiredOwed = TRUE;
        td.RetainedPowerPhase = BC250_POWER_SUSPENDED;
        CHECK(WddmWriterGatePause(&td, BC250_WRITER_BARRIER_D3, BC250_WRITER_D3_EXEMPT_MASK, FALSE, &ran) && ran);
        CHECK(WddmTdrWriterBarrierEnter(&td, NULL));
        Bc250WriterGateSetSyncUncertain(&td.DisplayLifecycle.WriterGate, BC250_SYNC_UNCERTAIN_BEFORE_CB);
        flushesBefore = tw.FlipFlushes;
        CHECK(WddmTdrWriterBarrierRelease(&td));
        CHECK((td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_TDR) == 0ul);
        CHECK((td.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_D3) != 0ul);
        CHECK((WddmSyncUncertainBits(&td) & BC250_SYNC_UNCERTAIN_BEFORE_CB) != 0ul);
        CHECK(tw.FlipFlushes == flushesBefore && tw.Source[0].DesiredOwed);
        /* Stopping == TRUE also skips recovery flush in WddmTdrWriterBarrierRelease. */
        td.RetainedPowerPhase = BC250_POWER_ACTIVE;
        tw.Stopping = TRUE;
        CHECK(WddmTdrWriterBarrierEnter(&td, NULL));
        CHECK(WddmTdrWriterBarrierRelease(&td));
        CHECK((WddmSyncUncertainBits(&td) & BC250_SYNC_UNCERTAIN_BEFORE_CB) != 0ul &&
              tw.FlipFlushes == flushesBefore && tw.Source[0].DesiredOwed);

        /* 10. Ready-picture gate preserves PrimaryNeedsRestore in WriterEnd, FlipSoftware, and FlipInherited
         *     while ScanoutSyncUncertain != 0; recovery + next flip restores cleanly with zero SetMode. */
        Setup(&td, &tw, 0);
        tw.Source[0].PrimaryAddress.QuadPart = 0x6A000;
        tw.Source[0].PrimaryPitch = 5632;
        tw.Source[0].PrimaryBytes = 5632ull * 768;
        tw.Source[0].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        CHECK(WddmPrimaryExclusiveBeginClaim(&td, 0u, BC250_WRITER_LINK_COMMIT, &claimA, &untouched));
        Bc250WriterGateSetSyncUncertain(&td.DisplayLifecycle.WriterGate, BC250_SYNC_UNCERTAIN_BEFORE_CB);
        CHECK(WddmPrimaryExclusiveEndClaim(&td, &claimA, FALSE) == STATUS_SUCCESS);
        CHECK(tw.Source[0].PrimaryNeedsRestore);
        /* Software flip (!VidPnFlipEnabled) keeps PrimaryNeedsRestore == TRUE while uncertain. */
        td.VidPnFlipEnabled = FALSE;
        td.CommitBlankPending = 1;
        liftsBefore = commit_blank_lifts;
        memset(&flip, 0, sizeof(flip));
        flip.VidPnSourceId = 0u; flip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
        flip.PrimaryAddress.QuadPart = 0x6A100; flip.Flags.FlipOnNextVSync = 1;
        CHECK(Flip(&td, &flip) == STATUS_SUCCESS && tw.Source[0].PrimaryNeedsRestore &&
              td.CommitBlankPending == 1 && commit_blank_lifts == liftsBefore);
        /* Inherited flip (DCN 3.1.4 with !VidPnFlipEnabled) keeps PrimaryNeedsRestore == TRUE while uncertain. */
        td.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
        flip.PrimaryAddress.QuadPart = 0x6A200;
        CHECK(Flip(&td, &flip) == STATUS_SUCCESS && tw.Source[0].PrimaryNeedsRestore);
        /* Recovery clears uncertainty; next normal flip restores primary & lifts blank with zero SetMode. */
        td.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
        td.VidPnFlipEnabled = TRUE;
        WddmLogReadyPictureBlockedOnce(&td, "test-vis");
        CHECK(td.DisplayLifecycle.ReadyGateBlockedState != 0L);
        CHECK(WddmRecoverTransientSync(&td) && !WddmSyncUncertainAny(&td) &&
              td.DisplayLifecycle.ReadyGateBlockedState == 0L);
        flip.PrimaryAddress.QuadPart = 0x6A300;
        CHECK(Flip(&td, &flip) == STATUS_SUCCESS && !tw.Source[0].PrimaryNeedsRestore &&
              td.CommitBlankPending == 0 && commit_blank_lifts == liftsBefore + 1);
    }
    /* Post-BeginClaim section failure handoff in WddmDestroyRestoreSource:
     * Point 1 (immediately after failed Destroy), Point 2 (after fault DPC),
     * Point 3 (after adapter reset with new epoch and late stale EndClaim). */
    {
        BC250_DEVICE gd;
        BC250_WDDM gw;
        BC250_WDDM_OBJECT obj = {0};
        BC250_WRITER_CLAIM oldClaim = {0};
        BC250_WRITER_CLAIM claimB = {0};
        BOOLEAN untouched = FALSE;
        BOOLEAN ran = FALSE;
        unsigned hwBefore, dpcsBefore;

        Setup(&gd, &gw, 0);
        obj.Magic = BC250_WDDM_MAGIC_ALLOCATION;
        obj.Serial = 77ull;
        obj.UmdAlloc = 1;
        obj.ScanoutRequested = 1;
        obj.Scannable = 1;
        obj.ScanoutWidth = 1366;
        obj.ScanoutHeight = 768;
        obj.ScanoutPitch = 5632;
        obj.ScanoutFormat = D3DDDIFMT_A8R8G8B8;
        obj.UmdBytes = 5632ull * 768;
        gw.Source[0].ScanoutObject = (LONGLONG)obj.Serial;
        gw.Source[0].PrimaryAddress.QuadPart = 0x58000;
        gw.Source[0].PrimaryPitch = 5632;
        gw.Source[0].PrimaryBytes = 5632ull * 768;
        gw.Source[0].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;

        after_section_routine = WddmWriterRetiredLocked;
        after_section = TestArmNextSyncRefusal;
        hwBefore = hardware;
        dpcsBefore = dpcs;
        CHECK(!NT_SUCCESS(Destroy(&gd, &obj)));

        /* Point 1: claim abandoned into recovery handoff, DPC queued, zero extra HW writes. */
        CHECK(gw.Source[0].WriterActive && (gw.Source[0].PrimarySequence & 1) == 1);
        CHECK(gw.WriterRecovery == 1 && gw.Faulting == 0);
        CHECK(dpcs == dpcsBefore + 1u && hardware == hwBefore);
        oldClaim.SourceId = 0u;
        oldClaim.Generation = (ULONG)gw.Source[0].PrimarySequence - 1u;
        oldClaim.Epoch = gw.Source[0].WriterEpoch;
        CHECK(oldClaim.Epoch != 0ul);

        /* Point 2: fault DPC moves device to Faulting and blocks new BeginClaim. */
        FaultDpc(&gd);
        CHECK(gw.WriterRecovery == 0 && gw.Faulting == 1);
        CheckFault(BC250_FLIP_FAULT_SECTION, BC250_WDDM_NODE_3D);
        CHECK(!WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_MODESET_COMMIT, &claimB, &untouched) &&
              gw.WriterFaulting != 0 && hardware == hwBefore);

        /* Point 3: adapter reset advances epoch, clears abandoned writer, new claim succeeds,
         * and late EndClaim with oldClaim is rejected without touching claimB or hardware. */
        gw.Faulting = 0;
        gw.WriterRecovery = 0;
        gw.FaultNotify = 0;
        CHECK(WddmWriterGatePause(&gd, BC250_WRITER_BARRIER_TDR, 0ul, TRUE, &ran) && ran);
        CHECK(!gw.Source[0].WriterActive && (gw.Source[0].PrimarySequence & 1) == 0 &&
              gw.Source[0].PrimaryNeedsRestore);
        CHECK(WddmWriterGateResume(&gd, BC250_WRITER_BARRIER_TDR, &ran) && ran);
        CHECK(WddmPrimaryExclusiveBeginClaim(&gd, 0u, BC250_WRITER_MODESET_COMMIT, &claimB, &untouched));
        CHECK(claimB.Epoch != oldClaim.Epoch && gw.Source[0].WriterActive);
        hwBefore = hardware;
        CHECK(WddmPrimaryExclusiveEndClaim(&gd, &oldClaim, TRUE) == STATUS_INVALID_DEVICE_STATE);
        CHECK(gw.Source[0].WriterActive && gw.Source[0].WriterEpoch == claimB.Epoch &&
              hardware == hwBefore && gw.Faulting == 0 && gw.WriterRecovery == 0);
        CHECK(WddmPrimaryExclusiveEndClaim(&gd, &claimB, FALSE) == STATUS_SUCCESS &&
              !gw.Source[0].WriterActive);

        after_section = NULL;
        after_section_routine = NULL;
        sync_refusals = 0;
    }

    /* Section 6 pre-hardware invariants: WddmOtgSetRunningChecked (RUNNING->STOPPED DPC re-queue +
     * non-bracketed STOPPED->RUNNING primary restore) and per-source bc250_scanout_caps dimensions. */
    {
        BC250_DEVICE sd;
        BC250_WDDM sw;
        BOOLEAN cbRan = FALSE;
        unsigned dpcBefore, hwBefore, pipe0Before, bridgeBefore;
        LONGLONG planeBefore;
        LONG syncFailed0;
        unsigned int outW = 0u, outH = 0u;

        /* 0. A synchronization refusal BEFORE the callback leaves the previous binding in place, and the
         *    checked bind hands that failure to its caller: recording uncertainty is not a binding, so a
         *    commit path must not publish a mode or report success for a binding that never happened. */
        Setup(&sd, &sw, 0);
        sw.SourceCount = 2u;
        WddmOtgBind(&sd, 1u, 0x250002u, 1u);
        syncFailed0 = sw.WriterSyncFailed;
        sync_refusals = 1;
        cbRan = TRUE;
        CHECK(WddmOtgBindStoppedChecked(&sd, 1u, 0x250009u, 0u, &cbRan) == STATUS_UNSUCCESSFUL && !cbRan);
        CHECK(sd.Otg[1].TargetId == 0x250002u && sd.Otg[1].SourceId == 1u &&
              Bc250OtgIsRunning(&sd.Otg[1]) && sw.WriterSyncFailed == syncFailed0 + 1 &&
              (WddmSyncUncertainBits(&sd) & BC250_SYNC_UNCERTAIN_BEFORE_CB) != 0ul);
        /* A refusal AFTER the callback is a different fact for the caller: the new binding took effect, so a
         * rollback has something of its own to undo. Only CallbackRan separates the two. */
        sync_fail_after_callback = 1;
        cbRan = FALSE;
        CHECK(WddmOtgBindStoppedChecked(&sd, 1u, 0x25000Au, 1u, &cbRan) == STATUS_UNSUCCESSFUL && cbRan);
        CHECK(sd.Otg[1].TargetId == 0x25000Au && sd.Otg[1].SourceId == 1u &&
              !Bc250OtgIsRunning(&sd.Otg[1]) && sw.WriterSyncFailed == syncFailed0 + 2 &&
              (WddmSyncUncertainBits(&sd) & BC250_SYNC_UNCERTAIN_AFTER_CB) != 0ul);
        /* The same request, with synchronization working, takes effect and reports success. */
        cbRan = FALSE;
        CHECK(WddmOtgBindStoppedChecked(&sd, 1u, 0x250009u, 0u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(sd.Otg[1].TargetId == 0x250009u && sd.Otg[1].SourceId == 0u &&
              !Bc250OtgIsRunning(&sd.Otg[1]) && sw.WriterSyncFailed == syncFailed0 + 2);
        /* An out-of-range OTG is refused without a section, and nothing ran. */
        cbRan = TRUE;
        CHECK(WddmOtgBindStoppedChecked(&sd, BC250_OTG_COUNT, 0x250009u, 0u, &cbRan) ==
                  STATUS_INVALID_PARAMETER && !cbRan);

        /* 1. RUNNING -> STOPPED on last running clone with owed flip arms StoppedRouteEpoch & queues DPC. */
        Setup(&sd, &sw, 0);
        sw.SourceCount = 2u;
        WddmOtgBind(&sd, 0u, 0x250001u, 0u);
        WddmOtgBind(&sd, 1u, 0x250002u, 1u);
        Bc250OtgSetRunning(sd.Otg, 0u, 1);
        Bc250OtgSetRunning(sd.Otg, 1u, 1);
        sw.Source[1].PrimaryAddress.QuadPart = 0x71000;
        sw.Source[1].PrimaryPitch = 5632;
        sw.Source[1].PrimaryBytes = 5632ull * 768;
        sw.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        sw.Source[1].PrimarySequence = 6;
        sw.Source[1].DesiredOwed = TRUE;
        sw.Source[1].StoppedRouteEpoch = 0u;
        dpcBefore = dpcs; pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;
        CHECK(WddmOtgSetRunningChecked(&sd, 1u, FALSE, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);
        CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && Bc250OtgIsRunning(&sd.Otg[0]));
        CHECK(sw.Source[1].StoppedRouteEpoch == 7u && dpcs == dpcBefore + 1u);

        /* 2a. Non-bracketed STOPPED -> RUNNING refuses Running=TRUE when DcnFlipSourceAddress fails. */
        sw.Source[1].PrimaryNeedsRestore = TRUE;
        sw.Source[1].DesiredOwed = FALSE;
        sw.Source[1].StoppedRouteEpoch = 0u;
        hardware_result = STATUS_DEVICE_HARDWARE_ERROR;
        hwBefore = hardware;
        CHECK(WddmOtgSetRunningChecked(&sd, 1u, TRUE, &cbRan) == STATUS_DEVICE_HARDWARE_ERROR);
        CHECK(hardware == hwBefore + 1u && !Bc250OtgIsRunning(&sd.Otg[1]) &&
              sw.Source[1].PrimaryNeedsRestore && !sw.Source[1].WriterActive &&
              sw.Source[1].PrimaryAddress.QuadPart == 0x71000);

        /* 2b. Non-bracketed STOPPED -> RUNNING programs primary once, sets RUNNING, clears PrimaryNeedsRestore. */
        hardware_result = STATUS_SUCCESS;
        hwBefore = hardware;
        CHECK(WddmOtgSetRunningChecked(&sd, 1u, TRUE, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(hardware == hwBefore + 1u && plane_card == 0x71000 &&
              Bc250OtgIsRunning(&sd.Otg[1]) && !sw.Source[1].PrimaryNeedsRestore &&
              !sw.Source[1].WriterActive);

        /* 3. Per-source bc250_scanout_caps dimensions follow singleActiveSource. */
        sw.Source[0].ModeWidth = 1600u; sw.Source[0].ModeHeight = 2560u;
        sw.Source[1].ModeWidth = 2560u; sw.Source[1].ModeHeight = 1440u;
        Bc250ScanoutSourceDimensions(sw.Source, sw.SourceCount, 1u, 1u, 1600u, 2560u, &outW, &outH);
        CHECK(outW == 2560u && outH == 1440u);
        Bc250ScanoutSourceDimensions(sw.Source, sw.SourceCount, 2u, 0u, 1600u, 2560u, &outW, &outH);
        CHECK(outW == 1600u && outH == 2560u);
        sw.Source[1].ModeWidth = 0u; sw.Source[1].ModeHeight = 0u;
        Bc250ScanoutSourceDimensions(sw.Source, sw.SourceCount, 1u, 1u, 1600u, 2560u, &outW, &outH);
        CHECK(outW == 1600u && outH == 2560u);

        /* 4. WddmRunSection: validates arguments, runs inside L, and propagates sync refusal. */
        {
            const unsigned syncsBefore = syncs;
            run_section_hits = 0u;
            CHECK(WddmRunSection(NULL, TestRunSectionRoutine, &sd) == STATUS_INVALID_PARAMETER);
            CHECK(WddmRunSection(&sd, NULL, &sd) == STATUS_INVALID_PARAMETER);
            CHECK(WddmRunSection(&sd, TestRunSectionRoutine, &sd) == STATUS_SUCCESS);
            CHECK(run_section_hits == 1u && syncs == syncsBefore + 1u);
            sync_refusals = 1u;
            CHECK(!NT_SUCCESS(WddmRunSection(&sd, TestRunSectionRoutine, &sd)));
            CHECK(run_section_hits == 1u);
        }

        /* 5. WddmSourceSetMode executes inside WddmSection and fails closed on sync refusal. */
        {
            const unsigned syncsBefore = syncs;
            WddmSourceSetMode(&sd, 1u, 1920u, 1080u);
            CHECK(syncs == syncsBefore + 1u && sw.Source[1].ModeWidth == 1920u &&
                  sw.Source[1].ModeHeight == 1080u);
            sync_refuse_routine = WddmSourceSetModeLocked;
            WddmSourceSetMode(&sd, 1u, 3840u, 2160u);
            CHECK(sw.Source[1].ModeWidth == 1920u && sw.Source[1].ModeHeight == 1080u &&
                  (WddmSyncUncertainBits(&sd) & BC250_SYNC_UNCERTAIN_BEFORE_CB) != 0ul);
            CHECK(WddmRecoverTransientSync(&sd) && !WddmSyncUncertainAny(&sd));
            /* Fallback direct execution when sync callback is not yet wired. */
            sd.Dxgk.DxgkCbSynchronizeExecution = NULL;
            WddmSourceSetMode(&sd, 1u, 1280u, 720u);
            CHECK(sw.Source[1].ModeWidth == 1280u && sw.Source[1].ModeHeight == 720u);
            sd.Dxgk.DxgkCbSynchronizeExecution = TestSync;
        }

        /* 6. WddmOtgPauseForRecommitChecked / WddmOtgResumeAfterRecommitChecked:
         *    preserves static desktop primary on Extended, skips flip when concurrent Destroy
         *    clears PrimaryAddress before FinishLocked, and preserves normal SetRunningChecked. */
        Setup(&sd, &sw, 0);
        sw.SourceCount = 2u;
        WddmOtgBind(&sd, 0u, 0x250001u, 0u);
        WddmOtgBind(&sd, 1u, 0x250002u, 1u);
        sw.Source[1].PrimaryAddress.QuadPart = 0x72000;
        sw.Source[1].PrimaryPitch = 5632;
        sw.Source[1].PrimaryBytes = 5632ull * 768;
        sw.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        sw.Source[1].PrimaryNeedsRestore = FALSE;
        pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;
        CHECK(WddmOtgSetRunningChecked(&sd, 1u, FALSE, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(!sw.Source[1].PrimaryNeedsRestore && !Bc250OtgIsRunning(&sd.Otg[1]) &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);
        CHECK(WddmOtgSetRunningChecked(&sd, 1u, TRUE, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(Bc250OtgIsRunning(&sd.Otg[1]) &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);
        /* Recommit pause arms PrimaryNeedsRestore on a static desktop; resume restores primary. */
        CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[1].PrimaryNeedsRestore &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);
        hwBefore = hardware;
        plane_card = 0x1000;
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(hardware == hwBefore + 1u && plane_card == 0x72000 &&
              Bc250OtgIsRunning(&sd.Otg[1]) && !sw.Source[1].PrimaryNeedsRestore &&
              !sw.Source[1].WriterActive);
        /* Concurrent DestroyAllocation clearing PrimaryAddress before FinishLocked skips flip. */
        pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;
        CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[1].PrimaryNeedsRestore &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);
        retire_hook = BeforeSectionClearSource1Primary;
        hwBefore = hardware;
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(hardware == hwBefore && Bc250OtgIsRunning(&sd.Otg[1]) &&
              sw.Source[1].PrimaryAddress.QuadPart == 0 && sw.Source[1].PrimaryNeedsRestore &&
              !sw.Source[1].WriterActive);

        /* 6b. Shared-source PrimaryNeedsRestore ownership invariant (all flavours):
         *     - Pausing one clone OTG while sibling still runs must not pollute PrimaryNeedsRestore.
         *     - Resuming OTG0, flipping, or closing a writer while sibling OTG1 is STOPPED must
         *       not clear PrimaryNeedsRestore until all bound OTGs on the source are serviced. */
        {
            DXGKARG_SETVIDPNSOURCEADDRESS cloneFlip = {0};
            BC250_WRITER_CLAIM cloneClaim;
            BOOLEAN untouched = FALSE;

            Setup(&sd, &sw, 0);
            sw.SourceCount = 2u;
            WddmOtgBind(&sd, 0u, 0x250001u, 0u);
            WddmOtgBind(&sd, 1u, 0x250002u, 0u);
            sw.Source[0].PrimaryAddress.QuadPart = 0x72400;
            sw.Source[0].PrimaryPitch = 5632;
            sw.Source[0].PrimaryBytes = 5632ull * 768;
            sw.Source[0].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
            sw.Source[0].PrimaryNeedsRestore = FALSE;
            plane_card = 0x72400;
            pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;
            CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && Bc250OtgIsRunning(&sd.Otg[0]) &&
                  !sw.Source[0].PrimaryNeedsRestore &&
                  pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);

            /* Both OTG0 and OTG1 bound to Source 0 and STOPPED: OTG0 resume leaves PrimaryNeedsRestore TRUE. */
            CHECK(WddmOtgSetRunningChecked(&sd, 0u, FALSE, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(!Bc250OtgIsRunning(&sd.Otg[0]) && !Bc250OtgIsRunning(&sd.Otg[1]));
            sw.Source[0].PrimaryAddress.QuadPart = 0x72500;
            sw.Source[0].PrimaryNeedsRestore = TRUE;
            CHECK(WddmOtgSetRunningChecked(&sd, 0u, TRUE, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(Bc250OtgIsRunning(&sd.Otg[0]) && !Bc250OtgIsRunning(&sd.Otg[1]) &&
                  plane_card == 0x72500 && sw.Source[0].PrimaryNeedsRestore);

            /* OS flip and writer End on Source 0 while OTG1 is STOPPED preserve PrimaryNeedsRestore. */
            cloneFlip.VidPnSourceId = 0u;
            cloneFlip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
            cloneFlip.PrimaryAddress.QuadPart = 0x72600;
            cloneFlip.Flags.FlipOnNextVSync = 1;
            CHECK(Flip(&sd, &cloneFlip) == STATUS_SUCCESS && sw.Source[0].PrimaryNeedsRestore);
            CHECK(WddmPrimaryExclusiveBeginClaim(&sd, 0u, BC250_WRITER_MODESET_COMMIT, &cloneClaim, &untouched));
            CHECK(WddmPrimaryExclusiveEndClaim(&sd, &cloneClaim, FALSE) == STATUS_SUCCESS &&
                  sw.Source[0].PrimaryNeedsRestore);

            /* Once OTG1 is RUNNING too, a joint flip or OTG0 resume services all bound OTGs and clears it. */
            CHECK(TestOtgSetRunning(&sd, 1u, TRUE) && Bc250OtgIsRunning(&sd.Otg[1]));
            cloneFlip.PrimaryAddress.QuadPart = 0x72700;
            CHECK(Flip(&sd, &cloneFlip) == STATUS_SUCCESS && !sw.Source[0].PrimaryNeedsRestore);
            CHECK(WddmOtgSetRunningChecked(&sd, 0u, FALSE, &cbRan) == STATUS_SUCCESS && cbRan);
            sw.Source[0].PrimaryNeedsRestore = TRUE;
            CHECK(WddmOtgSetRunningChecked(&sd, 0u, TRUE, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(Bc250OtgIsRunning(&sd.Otg[0]) && Bc250OtgIsRunning(&sd.Otg[1]) &&
                  !sw.Source[0].PrimaryNeedsRestore);
        }

#if defined(AMDGPU_WDDM_PHOENIX_KMD)
        /* 7a. DCN 3.1.4 Extended mode OTG1 stop/resume, recommit, flip, concurrent destroy, and
         *     ready-picture gate: strictly zero Pipe 0 writes (no GOP writer bridge, plane_card untouched). */
        {
            DXGKARG_SETVIDPNSOURCEADDRESS extFlip = {0};

            Setup(&sd, &sw, 0);
            sd.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
            sw.SourceCount = 2u;
            WddmOtgBind(&sd, 0u, 0x250001u, 0u);
            WddmOtgBind(&sd, 1u, 0x250002u, 1u);
            sw.Source[0].PrimaryAddress.QuadPart = 0x70000;
            sw.Source[1].PrimaryAddress.QuadPart = 0x72000;
            sw.Source[1].PrimaryPitch = 5632;
            sw.Source[1].PrimaryBytes = 5632ull * 768;
            sw.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
            sw.Source[1].PrimaryNeedsRestore = FALSE;
            plane_card = 0x70000;

            /* Normal stop/resume with PrimaryNeedsRestore == FALSE: zero HW writes on Pipe 0 and Pipe 1. */
            phx_pipe1_flips = 0u; phx_pipe1_card = 0;
            hwBefore = hardware; pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;
            CHECK(WddmOtgSetRunningChecked(&sd, 1u, FALSE, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && !sw.Source[1].PrimaryNeedsRestore &&
                  pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
                  plane_card == planeBefore && hardware == hwBefore && phx_pipe1_flips == 0u);
            CHECK(WddmOtgSetRunningChecked(&sd, 1u, TRUE, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(Bc250OtgIsRunning(&sd.Otg[1]) && !sw.Source[1].PrimaryNeedsRestore &&
                  pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
                  plane_card == planeBefore && hardware == hwBefore && phx_pipe1_flips == 0u);

            /* Recommit pause + resume: flips ONLY Pipe 1, zero Pipe 0 / bridge writes, clears Source[1] restore. */
            CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && Bc250OtgIsRunning(&sd.Otg[0]) &&
                  sw.Source[1].PrimaryNeedsRestore &&
                  pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);
            CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
                  plane_card == 0x70000 && hardware == hwBefore &&
                  phx_pipe1_flips == 1u && phx_pipe1_card == 0x72000 &&
                  Bc250OtgIsRunning(&sd.Otg[1]) && !sw.Source[1].PrimaryNeedsRestore &&
                  !sw.Source[1].WriterActive);

            /* Non-recommit SetRunningChecked(1, TRUE) with PrimaryNeedsRestore == TRUE restores Pipe 1 directly. */
            CHECK(WddmOtgSetRunningChecked(&sd, 1u, FALSE, &cbRan) == STATUS_SUCCESS && cbRan);
            sw.Source[1].PrimaryNeedsRestore = TRUE;
            phx_pipe1_flips = 0u; phx_pipe1_card = 0;
            CHECK(WddmOtgSetRunningChecked(&sd, 1u, TRUE, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
                  plane_card == 0x70000 && hardware == hwBefore &&
                  phx_pipe1_flips == 1u && phx_pipe1_card == 0x72000 &&
                  Bc250OtgIsRunning(&sd.Otg[1]) && !sw.Source[1].PrimaryNeedsRestore);

            /* Extended OTG1 OS flip on Source 1: zero Pipe 0 writes and does not lift Pipe 0 CommitBlankPending. */
            sd.CommitBlankPending = 1;
            phx_pipe1_flips = 0u; phx_pipe1_card = 0;
            extFlip.VidPnSourceId = 1u;
            extFlip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
            extFlip.PrimaryAddress.QuadPart = 0x72100;
            extFlip.Flags.FlipOnNextVSync = 1;
            CHECK(Flip(&sd, &extFlip) == STATUS_SUCCESS);
            CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
                  plane_card == 0x70000 && hardware == hwBefore &&
                  sd.CommitBlankPending == 1 &&
                  phx_pipe1_flips == 1u && phx_pipe1_card == 0x72100);
            sd.CommitBlankPending = 0;

            /* Ready-picture gate blocked during Extended OTG1 recommit keeps PrimaryNeedsRestore == TRUE. */
            CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
            Bc250WriterGateSetSyncUncertain(&sd.DisplayLifecycle.WriterGate, BC250_SYNC_UNCERTAIN_BEFORE_CB);
            phx_pipe1_flips = 0u; phx_pipe1_card = 0;
            CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
                  plane_card == 0x70000 && hardware == hwBefore &&
                  phx_pipe1_flips == 1u && phx_pipe1_card == 0x72100 &&
                  Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[1].PrimaryNeedsRestore);
            CHECK(WddmRecoverTransientSync(&sd) && !WddmSyncUncertainAny(&sd));

            /* Concurrent destroy clearing Source[1].PrimaryAddress = 0 before resume skips Pipe 1 flip. */
            CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
            sw.Source[1].PrimaryAddress.QuadPart = 0;
            sw.Source[1].ScanoutObject = 0;
            phx_pipe1_flips = 0u; phx_pipe1_card = 0;
            CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
                  plane_card == 0x70000 && hardware == hwBefore && phx_pipe1_flips == 0u &&
                  Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[1].PrimaryNeedsRestore);
        }

        /* 7b. DCN 3.1.4 External-only mode (OTG0 unbound, OTG1 on Source 0): zero Pipe 0 writes,
         *     clears Source[0].PrimaryNeedsRestore because OTG1 is the sole bound OTG on Source 0. */
        {
            DXGKARG_SETVIDPNSOURCEADDRESS extOnlyFlip = {0};

            Setup(&sd, &sw, 0);
            sd.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
            sw.SourceCount = 2u;
            CHECK(WddmDetachOtgChecked(&sd, 0u, NULL, NULL) == STATUS_SUCCESS);
            CHECK(!Bc250OtgIsBound(&sd.Otg[0]));
            WddmOtgBind(&sd, 1u, 0x250002u, 0u);
            sw.Source[0].PrimaryAddress.QuadPart = 0x72800;
            sw.Source[0].PrimaryPitch = 5632;
            sw.Source[0].PrimaryBytes = 5632ull * 768;
            sw.Source[0].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
            sw.Source[0].PrimaryNeedsRestore = FALSE;
            plane_card = 0x70000;
            phx_pipe1_flips = 0u; phx_pipe1_card = 0;
            hwBefore = hardware; pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;

            CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[0].PrimaryNeedsRestore &&
                  pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);
            CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
                  plane_card == 0x70000 && hardware == hwBefore &&
                  phx_pipe1_flips == 1u && phx_pipe1_card == 0x72800 &&
                  Bc250OtgIsRunning(&sd.Otg[1]) && !sw.Source[0].PrimaryNeedsRestore &&
                  !sw.Source[0].WriterActive);

            /* External-only OTG1 OS flip on Source 0: zero Pipe 0 writes. */
            phx_pipe1_flips = 0u; phx_pipe1_card = 0;
            extOnlyFlip.VidPnSourceId = 0u;
            extOnlyFlip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
            extOnlyFlip.PrimaryAddress.QuadPart = 0x72900;
            extOnlyFlip.Flags.FlipOnNextVSync = 1;
            CHECK(Flip(&sd, &extOnlyFlip) == STATUS_SUCCESS);
            CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
                  plane_card == 0x70000 && hardware == hwBefore &&
                  phx_pipe1_flips == 1u && phx_pipe1_card == 0x72900);
        }

        /* 7c. DCN 3.1.4 Clone mode OTG1 recommit: strictly zero Pipe 0 / bridge writes, never pollutes
         *     Source[0].PrimaryNeedsRestore while OTG0 runs, never clears PrimaryNeedsRestore owed to
         *     OTG0, and refuses with STATUS_DEVICE_BUSY while Source[0].WriterActive is set. */
        Setup(&sd, &sw, 0);
        sd.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
        sw.SourceCount = 2u;
        WddmOtgBind(&sd, 0u, 0x250001u, 0u);
        WddmOtgBind(&sd, 1u, 0x250002u, 0u);
        sw.Source[0].PrimaryAddress.QuadPart = 0x73000;
        sw.Source[0].PrimaryPitch = 5632;
        sw.Source[0].PrimaryBytes = 5632ull * 768;
        sw.Source[0].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        sw.Source[0].PrimaryNeedsRestore = FALSE;
        plane_card = 0x73000;
        hwBefore = hardware; pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;
        CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && Bc250OtgIsRunning(&sd.Otg[0]) &&
              !sw.Source[0].PrimaryNeedsRestore &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);
        phx_pipe1_flips = 0u; phx_pipe1_card = 0;
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
              plane_card == 0x73000 && hardware == hwBefore &&
              phx_pipe1_flips == 1u && phx_pipe1_card == 0x73000 &&
              Bc250OtgIsRunning(&sd.Otg[1]) && !sw.Source[0].PrimaryNeedsRestore &&
              !sw.Source[0].WriterActive);

        /* Pre-existing Source[0].PrimaryNeedsRestore == TRUE (owed to OTG0) must survive OTG1 recommit. */
        sw.Source[0].PrimaryNeedsRestore = TRUE;
        phx_pipe1_flips = 0u; phx_pipe1_card = 0;
        CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[0].PrimaryNeedsRestore &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
              plane_card == 0x73000 && hardware == hwBefore &&
              phx_pipe1_flips == 1u && phx_pipe1_card == 0x73000 &&
              Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[0].PrimaryNeedsRestore &&
              !sw.Source[0].WriterActive);

        /* Concurrent WriterActive on shared Source 0 refuses OTG1 recommit cleanly with zero HW writes. */
        CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        sw.Source[0].WriterActive = TRUE;
        sw.Source[0].PrimarySequence |= 1;
        phx_pipe1_flips = 0u; phx_pipe1_card = 0;
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_DEVICE_BUSY && cbRan);
        CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && phx_pipe1_flips == 0u &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
              plane_card == 0x73000 && hardware == hwBefore);
        sw.Source[0].WriterActive = FALSE;
        sw.Source[0].PrimarySequence &= ~1;
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(Bc250OtgIsRunning(&sd.Otg[1]) && phx_pipe1_flips == 1u && phx_pipe1_card == 0x73000 &&
              sw.Source[0].PrimaryNeedsRestore &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
              plane_card == 0x73000 && hardware == hwBefore);

        /* 7d. DCN 3.1.4 Clone mode: OTG0 resumes while OTG1 is STOPPED -> keeps PrimaryNeedsRestore TRUE
         *     until all bound OTGs are serviced; subsequent OTG1 resume writes Pipe 1 only; joint flip clears it. */
        {
            DXGKARG_SETVIDPNSOURCEADDRESS jointFlip = {0};

            Setup(&sd, &sw, 0);
            sd.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
            sw.SourceCount = 2u;
            CHECK(WddmOtgBindStoppedChecked(&sd, 0u, 0x250001u, 0u, NULL) == STATUS_SUCCESS);
            CHECK(WddmOtgBindStoppedChecked(&sd, 1u, 0x250002u, 0u, NULL) == STATUS_SUCCESS);
            sw.Source[0].PrimaryAddress.QuadPart = 0x73500;
            sw.Source[0].PrimaryPitch = 5632;
            sw.Source[0].PrimaryBytes = 5632ull * 768;
            sw.Source[0].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
            sw.Source[0].PrimaryNeedsRestore = TRUE;
            phx_pipe1_flips = 0u; phx_pipe1_card = 0;
            CHECK(WddmOtgSetRunningChecked(&sd, 0u, TRUE, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(Bc250OtgIsRunning(&sd.Otg[0]) && !Bc250OtgIsRunning(&sd.Otg[1]) &&
                  plane_card == 0x73500 && phx_pipe1_flips == 0u &&
                  sw.Source[0].PrimaryNeedsRestore);

            /* OTG1 resumes via preserved PrimaryNeedsRestore: flips ONLY Pipe 1, zero Pipe 0 writes. */
            hwBefore = hardware; pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;
            CHECK(WddmOtgSetRunningChecked(&sd, 1u, TRUE, &cbRan) == STATUS_SUCCESS && cbRan);
            CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
                  plane_card == 0x73500 && hardware == hwBefore &&
                  phx_pipe1_flips == 1u && phx_pipe1_card == 0x73500 &&
                  Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[0].PrimaryNeedsRestore);

            /* Joint Clone flip services both running OTGs and clears PrimaryNeedsRestore. */
            jointFlip.VidPnSourceId = 0u;
            jointFlip.PrimarySegment = BC250_WDDM_SEGMENT_VRAM;
            jointFlip.PrimaryAddress.QuadPart = 0x73600;
            jointFlip.Flags.FlipOnNextVSync = 1;
            phx_pipe1_flips = 0u; phx_pipe1_card = 0;
            CHECK(Flip(&sd, &jointFlip) == STATUS_SUCCESS);
            CHECK(plane_card == 0x73600 && phx_pipe1_flips == 1u && phx_pipe1_card == 0x73600 &&
                  !sw.Source[0].PrimaryNeedsRestore);
        }

        /* 7e. DCN 3.1.4 OTG1 recommit failure paths: hardware error, busy (Pipe1Draining), and FAULTING
         *     keep OTG1 STOPPED, preserve PrimaryNeedsRestore, and execute zero Pipe 0 / bridge writes. */
        Setup(&sd, &sw, 0);
        sd.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
        sw.SourceCount = 2u;
        WddmOtgBind(&sd, 0u, 0x250001u, 0u);
        WddmOtgBind(&sd, 1u, 0x250002u, 1u);
        sw.Source[0].PrimaryAddress.QuadPart = 0x70000;
        sw.Source[1].PrimaryAddress.QuadPart = 0x73800;
        sw.Source[1].PrimaryPitch = 5632;
        sw.Source[1].PrimaryBytes = 5632ull * 768;
        sw.Source[1].PrimaryPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
        sw.Source[1].PrimaryNeedsRestore = FALSE;
        plane_card = 0x70000;
        hwBefore = hardware; pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;
        CHECK(WddmOtgPauseForRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[1].PrimaryNeedsRestore &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore);

        phx_pipe1_flips = 0u; phx_pipe1_card = 0;
        phx_pipe1_result = STATUS_DEVICE_HARDWARE_ERROR;
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_DEVICE_HARDWARE_ERROR && cbRan);
        CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[1].PrimaryNeedsRestore &&
              phx_pipe1_flips == 1u && phx_pipe1_card == 0 &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
              plane_card == 0x70000 && hardware == hwBefore);

        phx_pipe1_flips = 0u;
        phx_pipe1_result = STATUS_DEVICE_BUSY;
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_DEVICE_BUSY && cbRan);
        CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[1].PrimaryNeedsRestore &&
              phx_pipe1_flips == 1u &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
              plane_card == 0x70000 && hardware == hwBefore);

        /* A retained primary of another mode: Pipe 1 refuses its layout before the first write. The route starts
         * without a picture and waits for the first flip of its own mode. No other route shows source 1, so the
         * dead primary goes and its owed flip keeps a report. */
        sw.Source[1].DesiredOwed = TRUE;
        phx_pipe1_flips = 0u;
        phx_pipe1_result = STATUS_INVALID_PARAMETER;
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[1].PrimaryNeedsRestore &&
              phx_pipe1_flips == 1u && phx_pipe1_card == 0 &&
              sw.Source[1].PrimaryAddress.QuadPart == 0 && !sw.Source[1].DesiredOwed &&
              sw.Source[1].RetireOwed && sw.Source[1].RetireAddress.QuadPart == 0x73800 &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
              plane_card == 0x70000 && hardware == hwBefore);
        /* The same refusal while Pipe 0 shows that source: its primary stays for Pipe 0. */
        CHECK(WddmOtgSetRunningChecked(&sd, 1u, FALSE, &cbRan) == STATUS_SUCCESS);
        CHECK(WddmOtgBindStoppedChecked(&sd, 1u, 0x250002u, 0u, &cbRan) == STATUS_SUCCESS);
        sw.Source[0].PrimaryNeedsRestore = TRUE;
        CHECK(WddmOtgSetRunningChecked(&sd, 1u, TRUE, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[0].PrimaryAddress.QuadPart == 0x70000);
        CHECK(WddmOtgSetRunningChecked(&sd, 1u, FALSE, &cbRan) == STATUS_SUCCESS);
        CHECK(WddmOtgBindStoppedChecked(&sd, 1u, 0x250002u, 1u, &cbRan) == STATUS_SUCCESS);
        sw.Source[1].PrimaryAddress.QuadPart = 0x73800;
        sw.Source[1].RetireOwed = FALSE;
        sw.Source[1].StoppedRouteEpoch = 0u;

        phx_pipe1_flips = 0u;
        phx_pipe1_result = STATUS_SUCCESS;
        sw.Faulting = 1;
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_DEVICE_HARDWARE_ERROR && cbRan);
        CHECK(!Bc250OtgIsRunning(&sd.Otg[1]) && sw.Source[1].PrimaryNeedsRestore &&
              phx_pipe1_flips == 0u &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
              plane_card == 0x70000 && hardware == hwBefore);

        sw.Faulting = 0;
        CHECK(WddmOtgResumeAfterRecommitChecked(&sd, 1u, &cbRan) == STATUS_SUCCESS && cbRan);
        CHECK(Bc250OtgIsRunning(&sd.Otg[1]) && !sw.Source[1].PrimaryNeedsRestore &&
              phx_pipe1_flips == 1u && phx_pipe1_card == 0x73800 &&
              pipe0_writes == pipe0Before && bridge_writes == bridgeBefore &&
              plane_card == 0x70000 && hardware == hwBefore);

        /* 8. Pipe 1 destroy atomic drain + clear, lock-order DAG, and error unwind. */
        {
            BC250_WDDM_OBJECT obj1 = {0}, objClone = {0};
            BOOLEAN ran = FALSE;
            Setup(&sd, &sw, 0);
            sd.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
            sw.SourceCount = 2u;
            WddmOtgBind(&sd, 0u, 0x250001u, 0u);
            WddmOtgBind(&sd, 1u, 0x250002u, 1u);
            obj1.Magic = BC250_WDDM_MAGIC_ALLOCATION;
            obj1.Serial = 901ull;
            sw.Source[1].ScanoutObject = (LONGLONG)obj1.Serial;
            sw.Source[1].PrimaryAddress.QuadPart = 0x74000;
            plane_card = 0x70000;
            phx_drain_result = STATUS_SUCCESS;
            phx_drain_calls = phx_drain_end_in_lock = phx_drain_aborts = phx_drain_armed = 0u;
            pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;
            CHECK(Destroy(&sd, &obj1) == STATUS_SUCCESS);
            CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore &&
                  phx_drain_calls == 1u && phx_drain_end_in_lock == 1u &&
                  phx_drain_aborts == 0u && phx_drain_armed == 0u &&
                  sw.Source[1].PrimaryAddress.QuadPart == 0 && sw.Source[1].ScanoutObject == 0);

            /* 8a. A teardown clears the records before it stops Pipe 1. A surface that can be scanned out therefore waits
         * for a transition in progress, also without a record. Other storage does not. */
        {
            BC250_WDDM_OBJECT plain;
            memset(&plain, 0, sizeof(plain));
            plain.Magic = BC250_WDDM_MAGIC_ALLOCATION; plain.Serial = 0x9A01;
            phx_transition_waits = 0u; freed = 0;
            CHECK(Destroy(&sd, &plain) == STATUS_SUCCESS && freed == 1 && phx_transition_waits == 0u);
            plain.Serial = 0x9A02; plain.Scannable = TRUE; freed = 0;
            CHECK(Destroy(&sd, &plain) == STATUS_SUCCESS && freed == 1 && phx_transition_waits == 1u &&
                  phx_transition_freed == 0);
        }

        /* 8b. Pipe1-only destroy aborts Pipe 1 drain if ClearPipe1Locked section fails. */
            sw.Source[1].ScanoutObject = (LONGLONG)obj1.Serial;
            sw.Source[1].PrimaryAddress.QuadPart = 0x74100;
            phx_drain_calls = phx_drain_end_in_lock = phx_drain_aborts = phx_drain_armed = 0u;
            sync_refuse_routine = WddmDestroyClearPipe1Locked;
            pipe0Before = pipe0_writes; bridgeBefore = bridge_writes; planeBefore = plane_card;
            CHECK(!NT_SUCCESS(Destroy(&sd, &obj1)));
            CHECK(pipe0_writes == pipe0Before && bridge_writes == bridgeBefore && plane_card == planeBefore &&
                  phx_drain_calls == 1u && phx_drain_end_in_lock == 0u &&
                  phx_drain_aborts == 1u && phx_drain_armed == 0u && sw.WriterRecovery == 1);
            sw.WriterRecovery = 0;

            /* 8c. Clone destroy drains Pipe 1 BEFORE BeginClaim and ends drain inside L. */
            WddmOtgBind(&sd, 1u, 0x250002u, 0u);
            objClone.Magic = BC250_WDDM_MAGIC_ALLOCATION;
            objClone.Serial = 902ull;
            sw.Source[0].ScanoutObject = (LONGLONG)objClone.Serial;
            sw.Source[0].PrimaryAddress.QuadPart = 0x75000;
            phx_drain_calls = phx_drain_end_in_lock = phx_drain_aborts = 0u;
            phx_drain_while_writer_active = phx_drain_armed = 0u;
            CHECK(Destroy(&sd, &objClone) == STATUS_SUCCESS);
            CHECK(phx_drain_calls == 1u && phx_drain_while_writer_active == 0u &&
                  phx_drain_end_in_lock == 1u && phx_drain_aborts == 0u &&
                  phx_drain_armed == 0u && sw.Source[0].PrimaryAddress.QuadPart == 0);

            /* 8d. Clone destroy aborts Pipe 1 drain when BeginClaim is refused (closed barrier). */
            sw.Source[0].ScanoutObject = (LONGLONG)objClone.Serial;
            sw.Source[0].PrimaryAddress.QuadPart = 0x75100;
            CHECK(WddmWriterGatePause(&sd, BC250_WRITER_BARRIER_D3, 0ul, FALSE, &ran) && ran);
            phx_drain_calls = phx_drain_end_in_lock = phx_drain_aborts = phx_drain_armed = 0u;
            CHECK(Destroy(&sd, &objClone) == STATUS_DEVICE_BUSY);
            CHECK(phx_drain_calls == 1u && phx_drain_end_in_lock == 0u &&
                  phx_drain_aborts == 1u && phx_drain_armed == 0u);
            CHECK(WddmWriterGateResume(&sd, BC250_WRITER_BARRIER_D3, &ran) && ran);

            /* 8e. Clone destroy aborts Pipe 1 drain when post-BeginClaim TakeLocked fails. */
            sw.Source[0].ScanoutObject = (LONGLONG)objClone.Serial;
            sw.Source[0].PrimaryAddress.QuadPart = 0x75200;
            phx_drain_calls = phx_drain_end_in_lock = phx_drain_aborts = phx_drain_armed = 0u;
            after_section_routine = WddmWriterRetiredLocked;
            after_section = TestArmNextSyncRefusal;
            CHECK(!NT_SUCCESS(Destroy(&sd, &objClone)));
            CHECK(phx_drain_calls == 1u && phx_drain_end_in_lock == 0u &&
                  phx_drain_aborts == 1u && phx_drain_armed == 0u && sw.WriterRecovery == 1);
            after_section = NULL;
            after_section_routine = NULL;
            sync_refusals = 0;
        }
#endif
    }
    CHECK(!in_lock);
    printf("vidpn publication: %u checks, %u failures\n",checks,fails);
    return fails?1:0;
}
