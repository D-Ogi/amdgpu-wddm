/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host test for the summary ring buffer (guard.c), summary escape metadata (display.c),
// and summary section ordering (wddm.c). Compiles the real extracted KMD functions with
// AMDGPU_WDDM_LAB_FLAVOUR so all lab-only variable-length lists are active.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bc250kmd_escape.h"
#include "log_rate.h"
#include "gdi_private.h"
#include "gdi_admission.h"
#include "present_snapshot.h"
#include "scanout_admit.h"
#include "plane_format.h"
#include "dcn_plane.h"
#include "ring_gap.h"
#include "notify_pairing.h"
#include "flip_state.h"
#include "mpo3_track.h"

typedef unsigned long ULONG, KIRQL;
typedef unsigned int UINT;
typedef long NTSTATUS, LONG;
typedef long long LONGLONG, LONG64;
typedef unsigned long long ULONGLONG;
typedef unsigned char BOOLEAN, UCHAR;
typedef void *HANDLE, *PVOID;
typedef size_t SIZE_T;
typedef int KSPIN_LOCK;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { LONG left, top, right, bottom; } RECT;
#pragma warning(push)
#pragma warning(disable: 4201)
typedef struct {
    PVOID pPrivateDriverData;
    UINT PrivateDriverDataSize;
    union {
        struct {
            UINT HardwareAccess : 1;
            UINT DeviceStatusQuery : 1;
            UINT ChangeFrameLatency : 1;
            UINT NoAdapterSynchronization : 1;
        };
        UINT Value;
    } Flags;
} DXGKARG_ESCAPE;
#pragma warning(pop)

#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0L
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022L)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define STATUS_FAILED (-1L)
#define PASSIVE_LEVEL 0
#define DISPATCH_LEVEL 2
#define DPFLTR_IHVVIDEO_ID 0
#define DPFLTR_ERROR_LEVEL 0
#define POOL_FLAG_NON_PAGED 0
#define BC250_TAG 0
#define C_ASSERT(e) typedef char _c_assert_##__LINE__[(e) ? 1 : -1]
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlZeroMemory(p, n) memset(p, 0, n)
#define RtlCopyMemory memcpy
#define KeAcquireSpinLock(l, i) (*(i) = 0, *(l) = 1)
#define KeReleaseSpinLock(l, i) ((void)(i), *(l) = 0)
#define InterlockedIncrement(p) (++*(p))
#define InterlockedCompareExchange(p, x, c) ((void)(x), (void)(c), *(p))
#define InterlockedCompareExchange64(p, x, c) ((void)(x), (void)(c), *(p))
#define KeStallExecutionProcessor(us) ((void)(us))

#define BC250_WDDM_KINDS 24
#define BC250_WDDM_NODE_3D 0u
#define BC250_WDDM_NODE_COPY 1u
#define BC250_WDDM_NODE_COMPUTE 2u
#define BC250_WDDM_NODE_COUNT_MAX 3u
#define BC250_WDDM_HOLD_BUCKETS 9
#define BC250_WDDM_RECORD_KINDS 5u
#define BC250_WDDM_RECORD_OTHER 4u
#define BC250_PRESENT_OBSERVATIONS 16
#define BC250_VISIBILITY_HISTORY_COUNT 16u
#define BC250_WDDM_VSYNC_CONTROL_EVENTS 16u
#define BC250_WDDM_WU_RECORDS 8u
#define BC250_WDDM_WITNESS_RECORDS 16u
#define BC250_DCN_IMMEDIATE_RECORDS 8u
#define BC250_DCN_IMMEDIATE_READS 3u
#define BC250_DCN_IMMEDIATE_DONE 1u
#define BC250_DCN_IMMEDIATE_DONE_LATE 2u
#define BC250_DCN_IMMEDIATE_PENDING 3u
#define BC250_DCN_IMMEDIATE_PRIMARY_OTHER 4u
#define BC250_DCN_IMMEDIATE_READ_FAILED 5u
#define BC250_DCN_IMMEDIATE_SUPERSEDED 6u
#define BC250_DCN_IMMEDIATE_OUTCOMES 7u

typedef enum _BC250_WDDM_XFER {
    BC250WddmXferVirtualToSystem = 0,
    BC250WddmXferVirtualFromSystem,
    BC250WddmXferVirtualOther,
    BC250WddmXferPhysicalToSystem,
    BC250WddmXferPhysicalFromSystem,
    BC250WddmXferPhysicalOther,
    BC250WddmXferKinds
} BC250_WDDM_XFER;

typedef enum _BC250_WDDM_PAGING_UNSUPPORTED {
    BC250PagingSupported = 0,
    BC250PagingNotReady,
    BC250PagingNoRoot,
    BC250PagingNoTranslation,
    BC250PagingSystemMemory,
    BC250PagingNotContiguous
} BC250_WDDM_PAGING_UNSUPPORTED;

/* ACTUAL_WDDM_DDI_ENUM */

typedef struct _BC250_WDDM_KIND {
    volatile LONG Value;
    volatile LONG Count;
    volatile LONG FirstSequence;
} BC250_WDDM_KIND;

typedef struct _BC250_OBJECT_INDEX {
    ULONG Count;
    ULONG Misses;
} BC250_OBJECT_INDEX;

typedef struct _BC250_WDDM_RING {
    volatile LONG Submitted;
    volatile LONG Completed;
    volatile LONG Refused;
} BC250_WDDM_RING;

typedef struct _BC250_SOURCE_SCANOUT {
    BOOLEAN RetireOwed;
} BC250_SOURCE_SCANOUT;

typedef struct _BC250_PRESENT_OBSERVATION {
    volatile LONG Published;
    HANDLE Context, OwnerDevice, Handles[2];
    UINT Flags, Node, ListSize, DmaBytes, PrivateBytes, Offset, SubRects;
    UINT PhysicalAdapter[2];
    BOOLEAN UmdContext, SystemContext, ListValid, SnapshotValid;
    ULONGLONG InterruptTime, Qpc, Va[2];
    RECT Src, Dst;
    BC250_WDDM_ALLOCATION_PRIVATE Allocations[2];
} BC250_PRESENT_OBSERVATION;

typedef struct _BC250_VISIBILITY_EVENT {
    ULONG Call, Source, Requested;
    NTSTATUS Status;
    ULONG SourceVisible, Blanked;
    LONGLONG BeginQpc, EndQpc;
} BC250_VISIBILITY_EVENT;

typedef struct _BC250_WDDM_VSYNC_CONTROL {
    LONG Call;
    BOOLEAN On;
    LONGLONG Qpc;
    LONGLONG Owed;
} BC250_WDDM_VSYNC_CONTROL;

typedef struct _BC250_WDDM_WU_RECORD {
    LONG Record;
    ULONG Code;
    ULONGLONG Request;
    ULONG Flags;
    ULONG SourceId;
    ULONG Generation;
    ULONG Writer;
    ULONG Deposit;
    BOOLEAN Unblank;
    ULONG End;
    LONGLONG DepositQpc;
    LONG ToEndUs;
} BC250_WDDM_WU_RECORD;

typedef struct _BC250_WDDM_WU_COPY {
    LONG Next;
    LONG ToEndMaxUs;
    BC250_WDDM_WU_RECORD Records[BC250_WDDM_WU_RECORDS];
} BC250_WDDM_WU_COPY;

typedef struct _BC250_WDDM_WITNESS_RECORD {
    LONG Request;
    ULONG Generation;
    ULONG Flags;
    ULONG Outcome;
    ULONG Result;
    BOOLEAN Q, Fresh, E, R1, R2;
    NTSTATUS ArmStatus, ReadStatus;
    ULONGLONG Card, Physical;
    ULONGLONG Earliest1, Earliest2;
    ULONG InterruptBefore, InterruptCleared, Interrupt;
    ULONG PendingBefore, PendingAfter;
    ULONG Low1, High1, High2, Low2;
} BC250_WDDM_WITNESS_RECORD;

typedef struct _BC250_WDDM_WITNESS_COPY {
    LONG Requests, ReadFailed, Stale, Qe, Qr, Er, Order, Lost, Kept;
    BC250_WDDM_WITNESS_RECORD Records[BC250_WDDM_WITNESS_RECORDS];
    BC250_WDDM_WITNESS_RECORD Last;
} BC250_WDDM_WITNESS_COPY;

typedef struct _BC250_DCN_IMMEDIATE_RECORD {
    volatile LONG Version;
    LONG Sequence;
    ULONG Generation;
    ULONG Outcome;
    ULONG Flags;
    ULONGLONG CardAddress;
    ULONGLONG Physical;
    ULONGLONG Observed;
    LONG ReadStatus;
    ULONG Samples;
    ULONG Frame;
    ULONG PositionBefore;
    ULONG PositionAfter;
    ULONG Control;
    LONG ProgramUs, FirstUs, ClearUs, DoneUs, EndUs;
} BC250_DCN_IMMEDIATE_RECORD;

typedef struct _BC250_GFX_VMID_COUNTERS {
    BOOLEAN Gate;
    ULONG Claims, Reuses, Busy, RuleRefusals, Flushes, FlushVmids;
    BOOLEAN RingFlushGate;
    ULONG RingFlushes, RingFlushSame;
    BOOLEAN RingFlushElideGate;
    ULONG RingFlushesElided;
} BC250_GFX_VMID_COUNTERS;

typedef struct _BC250_DEVICE {
    PVOID Wddm;
    BOOLEAN FullWddm;
    PVOID Mmio;
    BOOLEAN VramEnabled;
    BC250_LOG_RATE SummaryNoteRate;
    BOOLEAN DcnPlaneFormats;
    volatile LONG DcnFormatChanges, DcnFormatRefused;
    volatile LONG DcnPlaneShapeWrites, DcnPlaneShapeRestores, DcnPlaneShapeFailures, DcnPlaneModeStamp;
    volatile LONG DcnPlaneRequestorWrites, DcnPlaneRequestorRestores, DcnPlaneRequestorDropped;
    volatile LONG DcnScanoutRemaps, DcnScanoutMapFailed;
    volatile LONG VisibilityCalls;
    ULONG VisibilityLastSource;
    BOOLEAN VisibilityLastRequested;
    NTSTATUS VisibilityLastStatus;
    BOOLEAN SourceVisible;
    BOOLEAN ModeActive, DcnBlanked, DcnWriteEnabled;
    volatile LONG CommitPowerCalls;
    BOOLEAN CommitLastPowerTransition, CommitLastPoweredOff;
    volatile LONG CommitPowerOnly, VisibilityLinkOff;
    ULONG VisibilityTrueCalls, VisibilityFalseCalls, VisibilityFailures;
    NTSTATUS VisibilityFirstTrueStatus, VisibilityLastTrueStatus;
    BC250_VISIBILITY_EVENT VisibilityHistory[BC250_VISIBILITY_HISTORY_COUNT];
    volatile LONG DcnLockTimeouts;
    BOOLEAN VidPnFlipEnabled;
    volatile LONG DcnFlipsHardware, DcnFlipRefused;
    volatile LONG DcnVsyncArmed, DcnVsyncTicks, DcnVsyncRefused, DcnVsyncDeferred, DcnVsyncOldBufferReports;
    volatile LONG DcnVsyncAckNoToken, DcnVsyncStaleEpoch;
    volatile LONG DcnImmediateFlips, DcnImmediateSameFrame;
    volatile LONG DcnImmediateOutcomes[BC250_DCN_IMMEDIATE_OUTCOMES];
    volatile LONG DcnImmediateDoneMaxUs, DcnImmediateObserveMaxUs, DcnImmediateOverruns;
    volatile LONG64 DcnImmediateDoneSumUs;
    volatile LONG DcnImmediateRecordNext;
    BC250_DCN_IMMEDIATE_RECORD DcnImmediateRecords[BC250_DCN_IMMEDIATE_RECORDS];
    volatile LONG DcnVsyncSkipOddGeneration, DcnVsyncSkipReadFailure, DcnVsyncSkipSameAddress, DcnVsyncSkipChangedGeneration;
    volatile LONG64 DcnVsyncSkipOddGenerationTime, DcnVsyncSkipReadFailureTime, DcnVsyncSkipSameAddressTime, DcnVsyncSkipChangedGenerationTime;
    volatile LONG DcnVsyncDpcPolls, DcnVsyncDpcAcked, DcnVsyncDpcSyncFailures;
    volatile LONG InterruptCount, DcnVsyncNoMmio, DcnVsyncFlipDisabled, DcnVsyncUnarmed;
    volatile LONG DcnVsyncNoEvent, DcnVsyncReadFailed, DcnVsyncAckFailed, DcnVsyncLastStatus;
    volatile LONG64 InterruptLastTime, DcnVsyncEntryTime, DcnVsyncAckTime, DcnVsyncNotifyTime;
    volatile LONG CommittedVrrActive, CommittedVrrMinVTotal, CommittedVrrMaxVTotal;
    volatile LONG LastProgrammedVTotalMin, LastProgrammedVTotalMax;
} BC250_DEVICE;

typedef struct _BC250_WDDM {
    BC250_DEVICE* Device;
    volatile LONG Calls[WddmDdiCount];
    volatile LONG FirstSequence[WddmDdiCount];
    BC250_WDDM_KIND AdapterInfo[BC250_WDDM_KINDS];
    BC250_WDDM_KIND PagingOps[BC250_WDDM_KINDS];
    volatile LONG AdapterInfoOverflow, PagingOpsOverflow;
    volatile LONG64 CaptureReservedTotal, CaptureHeapTotal;
    volatile LONG64 CaptureContextPeakPlans, CaptureContextPeakReservedBytes;
    volatile LONG ReportFailures;
    KSPIN_LOCK Lock;
    LONG ObjectCount;
    BC250_OBJECT_INDEX ObjectIndex;
    volatile LONG CompletionRetries[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG CompletionsDropped[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG PreemptionReportsLost;
    BC250_LOG_RATE PreemptQueuedRate[BC250_WDDM_NODE_COUNT_MAX];
    BC250_LOG_RATE PreemptReportRate[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG LastCompletedFence;
    UINT NodeCount;
    volatile LONG SoftRecoveries;
    ULONG AdapterRecovery;
    volatile LONG AdapterResets, AdapterRefusals, AdapterRestarts, PagingEvictionNotices;
    volatile LONG PagingQueueBorrowed, PagingHwSubmitted, PagingHwCompleted, PagingHwTimeouts, PagingHwRefused;
    volatile LONG PagingTransfersBuilt, PagingFillsBuilt, PagingFlushesBuilt, PagingUpdatesBuilt;
    volatile LONG PagingMapsBuilt, PagingUnmapsBuilt;
    volatile LONG64 PagingBytesMoved, PagingFillBytes, PagingMapPages, PagingUnmapPages;
    volatile LONG PagingXferCount[BC250WddmXferKinds];
    volatile LONG64 PagingXferBytes[BC250WddmXferKinds];
    volatile LONG PagingInsufficientBuffer;
    volatile LONG PagingUnsupported[BC250PagingNotContiguous + 1];
    volatile LONG PagingContractRefusals, PagingContractLastStatus, PagingContractLastOperation, PagingInnerFailures;
    volatile LONG PagingVirtualSubmits[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG PagingVirtualUnmapped;
    volatile LONG64 PagingDmaVaBuilds, PagingDmaZeroVaBuilds;
    volatile LONG PagingDmaVaObserved, PagingDmaVaMatched;
    ULONGLONG PagingDmaLastVa, PagingDmaLastRoot, PagingDmaLastPa, PagingDmaLastCpu;
    BOOLEAN NativePteCopies;
    volatile LONG64 PagingNativePtes, PagingNativeTransfers, PagingNativeFills, PagingNativeBytes, PagingDmaGapProofs;
    volatile LONG64 PagingPerPageFillCalls, PagingPerPageTransferCalls, PagingPerPageBytes, PagingOutsideBound;
    BC250_WDDM_RING Gfx, Compute;
    ULONG SubmitBudgetMs;
    volatile LONG SubmitRearms, SubmitActivityChanges, SubmitPrimes, SubmitGapResets, SubmitChecks;
    volatile LONG SubmitHeadMaxMs, SubmitQueueMaxMs, HwTimeouts, ComputePolls;
    volatile LONG UmdAllocs, UmdAllocRefused, UmdOpenRefused;
    volatile LONG DescribeSurface, DescribeBuffer, DescribeRefused;
    BOOLEAN SharedResidency;
    volatile LONG UmdAllocsLocalOnly, UmdAllocsShared, UmdAllocsAperture;
    volatile LONG UmdAllocs64K, UmdAllocs64KGrown, UmdAllocs64KAligned;
    volatile LONG64 UmdAllocs64KGrownBytes;
    volatile LONG UmdAllocsGpuOnly;
    volatile LONG64 UmdGpuOnlyBytes, UmdCpuVisibleBytes;
    BOOLEAN CpuVisibleOnDemand;
    volatile LONG UmdAllocsOnDemand, Lb7aAllocsOnDemand;
    volatile LONG64 UmdOnDemandBytes, Lb7aOnDemandBytes;
    volatile LONG Lb7aAllocs, Lb7aAllocsGpuOnly, Lb7aNoCpuAccess;
    volatile LONG64 Lb7aGpuOnlyBytes, Lb7aCpuVisibleBytes;
    volatile LONG UmdContexts, UmdSubmitHw, UmdSubmitSoft;
    BOOLEAN TraceUmdProbes;
    volatile LONG UmdProfileCalls, UmdProbeCalls;
    volatile LONG64 UmdSubmitTicks, UmdProbeTicks;
    LARGE_INTEGER UmdProfileFrequency;
    volatile LONG SubmitHolds, SubmitHoldSpinOnly;
    volatile LONG64 SubmitHeldUs, SubmitHeldMaxUs, SubmitHoldSpins;
    volatile LONG64 SubmitHoldEventWakes, SubmitHoldTimeoutWakes;
    volatile LONG SubmitHeldHistogram[BC250_WDDM_HOLD_BUCKETS];
    BC250_RING_GAP RingGap[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG RingGapVsyncStampsHw, RingGapVsyncStampsTimer;
    BOOLEAN NotifyDpcInReport;
    BC250_NOTIFY_PAIRING NotifyPairing;
    volatile LONG VSyncEnabled, VSyncTicks, VSyncReports, VSyncOwedWhileDisabled;
    ULONG SourceCount;
    BC250_SOURCE_SCANOUT Source[2];
    BC250_STDALLOC_COUNTERS StdAlloc;
    BOOLEAN BlitGate, HandleIdentityProbe, GpuPresentGate, CddDwmInterop;
    volatile LONG64 GpuPresentCalls, GpuPresentRecords, GpuPresentRotates, GpuPresentRefused;
    volatile LONG64 GpuPresentSubmits, GpuPresentSubmitRejected, GpuPresentSubmitFailed;
    volatile LONG64 GpuPresentStatuses[4];
    volatile LONG64 GpuPresentSnapshotRefusals[Bc250SnapshotRefusalCount];
    volatile LONG64 GpuPresentParameterRefusals[Bc250GpuPresentStepCount];
    volatile LONG64 GpuPresentScaled, GpuPresentClipped;
    volatile LONG64 PresentObservationCalls;
    BC250_PRESENT_OBSERVATION PresentObservations[BC250_PRESENT_OBSERVATIONS];
    volatile LONG64 DriverCapsInteropReturned[2];
    volatile LONG64 DriverCapsFirstTime[2], DriverCapsLastTime[2];
    volatile LONG DriverCapsKept;
    ULONG DriverCapsKeptSize, DriverCapsKeptVersion, DriverCapsKeptSched, DriverCapsKeptMm, DriverCapsKeptFlip;
    ULONG DriverCapsKeptSlots, DriverCapsKeptPlanes;
    char DriverCapsKeptSource;
    UCHAR DriverCapsKeptFlags;
    volatile LONG Blits, BlitSkips, BlitTranslations, BlitsToFlip, BlitsToFirmware, BlitsMapFailed;
    volatile LONG BlitRowsLast, BlitRowsMax, BlitSeeds;
    volatile LONG BlitReadingLast, BlitWidthLast, BlitHeightLast, BlitPitchLast, BlitSubRectsLast;
    volatile LONGLONG BlitSourceLast;
    volatile LONG Flips, FlipsAboveDispatch, ImmediatePromotions, DmaFlipsRefused;
    volatile LONG ExclusiveRefused, ExclusiveFailed;
    volatile LONG WriterBusy, WriterBusyByKind[BC250_WRITER_KINDS];
    volatile LONG WriterRefused, WriterRefusedByKind[BC250_WRITER_KINDS];
    ULONG WriterRefusedKind, WriterRefusedSite, WriterRefusedAnswer;
    NTSTATUS WriterRefusedStatus;
    volatile LONG WriterBridgePrograms, WriterBridgeRetired, WriterBridgeFailures;
    volatile LONG WriterRecovery, OwedRetired, Faulting;
    ULONG FaultCode;
    UINT FaultNode;
    NTSTATUS FaultBlank;
    volatile LONG FaultDrain, FaultDrainReads;
    volatile LONG FlipEdges[BC250_FLIP_EDGES];
    volatile LONG FlipResults[BC250_FLIP_RESULTS];
    volatile LONG FlipFaults, FaultNotified, FaultNotifyFailed;
    volatile LONG WriterFaulting, WriterHigh, WriterSyncFailed, LowSyncFailed;
    volatile LONG DepositsResumed, EndPrograms, OwedInvalidated, OwedReported, FlipFlushes, DestroyUnsynchronized;
    volatile LONG FlipLockedMaxUs;
    volatile LONG VSyncControlCalls, VSyncControlOn, VSyncControlOff;
    BC250_WDDM_VSYNC_CONTROL VSyncControl[BC250_WDDM_VSYNC_CONTROL_EVENTS];
    volatile LONG ScanoutFlips, ScanoutRequests, ScanoutAdmits[BC250_SCANOUT_STATUSES];
    volatile LONG ScanoutCreates[BC250_WDDM_RECORD_KINDS][2];
    volatile LONG ScanoutCreatePrimaries, ScanoutCreateResources;
    volatile LONG ScanoutFlipFlags[4];
    volatile LONG ScanoutFlipsByFormat[BC250_PLANE_FORMATS];
    volatile LONG RedirectedPresents;
    BOOLEAN DirectFlipHandshake;
    BOOLEAN GdiHwAccel;
    volatile LONG64 GdiRenderCalls, GdiRenderCommands, GdiRenderItems, GdiRenderDwords;
    volatile LONG64 GdiRenderRefusedCall, GdiRenderMalformed, GdiRenderOutside, GdiRenderEmpty;
    volatile LONG64 GdiRenderOverflow, GdiRenderItemRefused, GdiRenderScopeRefused;
    volatile LONG64 GdiRenderSameSkip, GdiRenderSameOrdered, GdiRenderSameReordered, GdiRenderSameUnordered;
    ULONG ScaledPlane;
    volatile LONG PlaneChecks[BC250_PLANE_VERDICTS];
    volatile LONG PlaneChecksOff, PlaneSets, PlaneSetsScaled, PlaneSetsRefused, PlaneSetsUnapproved;
    volatile LONG Mpo3PlaneChecks[BC250_PLANE_VERDICTS];
    volatile LONG Mpo3ChecksScaled, Mpo3SetsScaled, Mpo3SetsUnapproved;
    volatile LONG Mpo3Checks[BC250_MPO3_VERDICTS];
    volatile LONG Mpo3Flips, Mpo3Kept, Mpo3Empty, Mpo3Refused, Mpo3Failed, Mpo3Converted;
    volatile LONG Mpo3Reports, Mpo3ReportsEmpty, Mpo3PostPresents, Mpo3Retries;
    volatile LONG Mpo3FrameTimes[3], Mpo3FrameTimeLast, Mpo3FrameTimeOwn, Mpo3NoTearing;
    volatile LONG Mpo3FlipVerdicts[BC250_MPO3_VERDICTS];
    volatile LONG Mpo3FlipOddTaken;
    BC250_MPO3_PLANE Mpo3FlipOdd;
} BC250_WDDM;

static const char* const g_WddmHoldBucketNames[BC250_WDDM_HOLD_BUCKETS] = {
    "<100", "100", "200", "500", "1k", "2k", "5k", "10k", "20k+"
};
static volatile LONG g_ContextlessPresents[3];
static volatile LONG g_CollectDbgInfoCalls;

static unsigned g_Checks, g_Failures;
#define CHECK(expr) do { \
    g_Checks++; \
    if (!(expr)) { \
        g_Failures++; \
        printf("FAIL line %d: %s\n", __LINE__, #expr); \
    } \
} while (0)

// Full emission capture via DbgPrintEx (records every GuardLog line in order, even past 512).
#define MAX_CAPTURE 2048
static char g_Capture[MAX_CAPTURE][BC250_LOG_TEXT];
static unsigned g_CaptureCount;
static BOOLEAN g_CaptureOn;
static BOOLEAN g_InDpc;
static BOOLEAN g_IsAdmin = TRUE;
static PVOID g_CurrentThread = (PVOID)1;
static ULONGLONG g_Clock100ns = 10000000ull;
static BOOLEAN g_FillAllLists;

static void CaptureReset(void) { g_CaptureCount = 0; g_CaptureOn = TRUE; }
static int CaptureFindPrefix(const char* prefix)
{
    unsigned i;
    SIZE_T n = strlen(prefix);
    for (i = 0; i < g_CaptureCount; i++)
        if (strncmp(g_Capture[i], prefix, n) == 0) return (int)(i + 1);
    return 0;
}

static ULONG DbgPrintEx(ULONG id, ULONG level, const char* fmt, ...)
{
    char buf[BC250_LOG_TEXT + 32];
    va_list ap;
    const char* text;
    (void)id; (void)level;
    if (!g_CaptureOn) return 0;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    text = buf;
    if (strncmp(text, "bc250kmd: ", 10) == 0) text += 10;
    if (g_CaptureCount < MAX_CAPTURE) {
        SIZE_T len = strlen(text);
        if (len > 0 && text[len - 1] == '\n') len--;
        if (len >= BC250_LOG_TEXT) len = BC250_LOG_TEXT - 1;
        memcpy(g_Capture[g_CaptureCount], text, len);
        g_Capture[g_CaptureCount][len] = '\0';
        g_CaptureCount++;
    }
    return 0;
}

static int KeGetCurrentIrql(void) { return PASSIVE_LEVEL; }
static PVOID KeGetCurrentThread(void) { return g_CurrentThread; }
static BOOLEAN KeIsExecutingDpc(void) { return g_InDpc; }
static ULONGLONG KeQueryInterruptTime(void) { return g_Clock100ns += 10000ull; }
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER* freq)
{
    LARGE_INTEGER now;
    if (freq != NULL) freq->QuadPart = 10000000ll;
    now.QuadPart = (LONGLONG)g_Clock100ns;
    return now;
}
static NTSTATUS RtlStringCchVPrintfA(char* d, SIZE_T n, const char* f, va_list a)
{ return _vsnprintf_s(d, n, _TRUNCATE, f, a) < 0 ? STATUS_FAILED : STATUS_SUCCESS; }
static void* ExAllocatePool2(ULONG flags, SIZE_T bytes, ULONG tag)
{ (void)flags; (void)tag; return calloc(1, bytes); }
static void ExFreePoolWithTag(void* p, ULONG tag) { (void)tag; free(p); }
static BOOLEAN CallerIsAdmin(void) { return g_IsAdmin; }

void GuardLog(_In_z_ const char* Format, ...);
void WddmSummary(_In_ BC250_DEVICE* Device);

/* ACTUAL_GUARD_RING */
#ifdef BC250_TEST_NO_SUMMARY_DROPPED
static ULONG GuardLogSummaryDropped(ULONG From) { (void)From; return 0xFFFFFFFFul; }
#endif

static ULONG WddmActiveSources(const BC250_WDDM* Wddm) { return Wddm->SourceCount; }
const char* Bc250PlaneVerdictText(unsigned long Verdict) { (void)Verdict; return "ok"; }
static ULONG GfxHotSubmitLinesSkipped(const BC250_DEVICE* Device) { (void)Device; return 7ul; }
static void GfxPagingLogCounts(const BC250_DEVICE* Device, ULONG* s, ULONG* k, ULONG* sum)
{ (void)Device; *s = 12; *k = 3; *sum = 1; }
static void GfxVmidCounters(const BC250_DEVICE* Device, BC250_GFX_VMID_COUNTERS* c)
{ (void)Device; memset(c, 0, sizeof(*c)); c->Gate = TRUE; c->Claims = 5; }

static void Bd289ProbeSummary(void)
{
    unsigned i;
    if (!g_FillAllLists) return;
    GuardLog("bd289 summary: probes 128 writes 64");
    for (i = 0; i < 128; i++) GuardLog("bd289 r%u sample-line", i);
    GuardLog("bd289 ring: 128 lines written, summary done");
}

static void ConnectorLinkLogOpen(BC250_DEVICE* Device)
{
    (void)Device;
    GuardLog("link: open retained gen 1 step 1 ok status 00000000 atom 0 ready 7");
    GuardLog("connector-link: open pipe support 1 status 00000000 valid 1 bottom 00000000 control 00000000");
    GuardLog("link: target first-retained width 1920 height 1080");
    GuardLog("link: failure first-retained none");
}

static void ConnectorLogChildSummaryHeader(BC250_DEVICE* Device)
{
    (void)Device;
    GuardLog("connector: child summary display-start post enabled 1 events 10 firmware pipes held 0");
    GuardLog("connector: child summary status 4 disconnected 0 indicate 1 failed 0");
    GuardLog("connector: child summary hpd sense 1 control 00000001 status 00000000 armed 1 irq 1 work 1 refused 0");
}

static void ConnectorLogChildEvents(BC250_DEVICE* Device)
{
    unsigned i;
    (void)Device;
    if (!g_FillAllLists) return;
    for (i = 0; i < 8; i++) {
        GuardLog("connector: child kept %u status enabled 1 connected 1 suspended 0", i);
        GuardLog("connector: child kept %u %u ms gen 1 published 1 sense 1 status 00000000", i, i * 10u);
    }
    GuardLog("connector: child last 9 status enabled 1 connected 1 suspended 0");
    GuardLog("connector: child last 9 100 ms gen 1 published 1 sense 1 status 00000000");
}

static void ConnectorLogChildSummary(BC250_DEVICE* Device)
{
    ConnectorLogChildSummaryHeader(Device);
    ConnectorLogChildEvents(Device);
}

static void DcnLogVsyncSnapshot(const BC250_DEVICE* Device)
{
    (void)Device;
    GuardLog("vsync snapshot: 100ns begin 1000 end 1001 valid 1F");
    GuardLog("vsync snapshot: frame 00000010 sync 00000001 control 00000001 lock 00000000 position 00000100");
}

static void DcnLogOutputSnapshot(const BC250_DEVICE* Device)
{
    (void)Device;
    GuardLog("output snapshot: otg 00000001 htotal 00000898 vtotal 00000465 hblank 00000000 hsync 00000000 pixrate 00000000 dentist 00000000");
    GuardLog("output snapshot: dig-fe 00000001 dig-fifo 00000000 dig-be 00000001 mpc-out 00000000 opp 00000000 dpg 00000000");
    GuardLog("output snapshot: viewport 00000000 recout 00000000 mpc-size 07800438 vstartup 00000000 freq-change 00000000 valid 3FFFF");
}

static void DpmLogSummary(BC250_DEVICE* Device)
{
    unsigned i;
    (void)Device;
    GuardLog("dpm: summary running 1500 MHz/900 mV 60.0 C");
    for (i = 0; i < 19; i++) GuardLog("dpm: summary line %u", i);
}

static void InteropLogSummary(BC250_DEVICE* Device)
{
    (void)Device;
    GuardLog("interop summary: requested 0x3 effective 0x3 reason 0 (ok) closed-reason 0 flags 0x1 users 1 marks 1 unmarks 0 mark-failures 0 last-end 0");
}

static void VidMmSummary(const BC250_DEVICE* Device)
{
    unsigned i;
    (void)Device;
    for (i = 0; i < 24; i++) GuardLog("vidmm summary: line %u", i);
}

/* ACTUAL_WDDM_SUMMARY */

static BOOLEAN WddmWuCopy(BC250_DEVICE* Device, BC250_WDDM* Wddm, BC250_WDDM_WU_COPY* Copy)
{
    unsigned k;
    (void)Device; (void)Wddm;
    memset(Copy, 0, sizeof(*Copy));
    if (!g_FillAllLists) return TRUE;
    Copy->Next = BC250_WDDM_WU_RECORDS;
    Copy->ToEndMaxUs = 42;
    for (k = 0; k < BC250_WDDM_WU_RECORDS; k++) {
        Copy->Records[k].Record = (LONG)(k + 1);
        Copy->Records[k].Code = 1;
        Copy->Records[k].End = 2;
    }
    return TRUE;
}

static BOOLEAN WddmWitnessCopy(BC250_DEVICE* Device, BC250_WDDM* Wddm, BC250_WDDM_WITNESS_COPY* Copy)
{
    unsigned k;
    (void)Device; (void)Wddm;
    memset(Copy, 0, sizeof(*Copy));
    if (!g_FillAllLists) return TRUE;
    Copy->Requests = 17;
    Copy->Kept = BC250_WDDM_WITNESS_RECORDS;
    for (k = 0; k < BC250_WDDM_WITNESS_RECORDS; k++) {
        Copy->Records[k].Request = (LONG)(k + 1);
        Copy->Records[k].Q = TRUE;
    }
    Copy->Last.Request = 17;
    Copy->Last.Q = TRUE;
    return TRUE;
}

/* ACTUAL_DISPLAY_LOG */

static void ResetGuardState(void)
{
    memset(g_Log, 0, sizeof(g_Log));
    memset(g_Summary, 0, sizeof(g_Summary));
    g_LogNext = 0;
    g_LogLost = 0;
    g_LogAbove = 0;
    g_LogStart = g_Clock100ns;
    g_LogReady = TRUE;
    g_SummaryThread = NULL;
    g_SummaryWritten = 0;
    g_SummaryDropped = 0;
    g_SummaryRingSeq = 0;
    g_SummaryBlock = 0;
    g_SummaryTaken = FALSE;
    g_InDpc = FALSE;
    g_CurrentThread = (PVOID)1;
    g_IsAdmin = TRUE;
}

static void PopulateFullWddm(BC250_DEVICE* dev, BC250_WDDM* wddm)
{
    unsigned i;
    memset(dev, 0, sizeof(*dev));
    memset(wddm, 0, sizeof(*wddm));
    dev->Wddm = wddm;
    dev->FullWddm = TRUE;
    dev->Mmio = (PVOID)1;
    dev->VramEnabled = TRUE;
    dev->VidPnFlipEnabled = TRUE;
    dev->DcnPlaneFormats = TRUE;
    dev->VisibilityCalls = BC250_VISIBILITY_HISTORY_COUNT;
    for (i = 0; i < BC250_VISIBILITY_HISTORY_COUNT; i++) {
        dev->VisibilityHistory[i].Call = i + 1;
        dev->VisibilityHistory[i].Requested = 1;
    }
    dev->DcnImmediateRecordNext = BC250_DCN_IMMEDIATE_RECORDS;
    for (i = 0; i < BC250_DCN_IMMEDIATE_RECORDS; i++) {
        dev->DcnImmediateRecords[i].Version = 2;
        dev->DcnImmediateRecords[i].Sequence = (LONG)(i + 1);
        dev->DcnImmediateRecords[i].Outcome = BC250_DCN_IMMEDIATE_DONE;
    }
    dev->InterruptCount = 999;

    wddm->Device = dev;
    wddm->NodeCount = 3;
    wddm->SourceCount = 1;
    wddm->DirectFlipHandshake = TRUE;
    wddm->GdiHwAccel = TRUE;
    wddm->GdiRenderCalls = 10;
    wddm->UmdAllocs64K = 5;
    wddm->Mpo3FlipOddTaken = 1;
    wddm->DriverCapsKept = 2;
    wddm->AdapterInfoOverflow = 1;
    wddm->PagingOpsOverflow = 1;
    for (i = 0; i < WddmDdiCount; i++) {
        wddm->Calls[i] = (LONG)(i + 1);
        wddm->FirstSequence[i] = (LONG)(i + 10);
    }
    wddm->Calls[WddmDdiResetFromTimeout] = 0;
    wddm->Calls[WddmDdiRestartFromTimeout] = 0;
    wddm->Calls[WddmDdiResetEngine] = 0;
    for (i = 0; i < BC250_WDDM_KINDS; i++) {
        wddm->AdapterInfo[i].Value = (LONG)(i + 1);
        wddm->AdapterInfo[i].Count = 2;
        wddm->PagingOps[i].Value = (LONG)(i + 1);
        wddm->PagingOps[i].Count = 3;
    }
    for (i = 0; i < BC250_STDALLOC_KINDS; i++) wddm->StdAlloc.Requests[i][0] = 1;
    for (i = 0; i < BC250_GDI_SLOTS; i++) {
        wddm->StdAlloc.GdiRequests[i][0] = 1;
        wddm->StdAlloc.GdiCreated[i][0] = 1;
    }
    for (i = 0; i < BC250_WDDM_NODE_COUNT_MAX; i++) {
        wddm->RingGap[i].Gaps = 5;
        wddm->PreemptQueuedRate[i].Calls = 2;
    }
    for (i = 0; i < 5; i++) {
        wddm->PlaneChecks[i] = 1;
        wddm->Mpo3PlaneChecks[i] = 1;
    }
    wddm->PresentObservationCalls = BC250_PRESENT_OBSERVATIONS;
    for (i = 0; i < BC250_PRESENT_OBSERVATIONS; i++) {
        wddm->PresentObservations[i].Published = 1;
        wddm->PresentObservations[i].SnapshotValid = TRUE;
    }
    wddm->VSyncControlCalls = BC250_WDDM_VSYNC_CONTROL_EVENTS;
    for (i = 0; i < BC250_WDDM_VSYNC_CONTROL_EVENTS; i++) {
        wddm->VSyncControl[i].Call = (LONG)(i + 1);
        wddm->VSyncControl[i].On = (i & 1) ? TRUE : FALSE;
    }
}

static void TestGuardSummaryBuffer(void)
{
    ULONG first = 0, lines = 0, dropped = 0, ringSeq = 0;
    ULONG overFirst = 0, next = 0, got, totalRead;
    BC250_LOG_LINE page[BC250_LOG_MAX_LINES];
    unsigned i;

    ResetGuardState();
    g_CaptureOn = FALSE;

#ifdef BC250_TEST_NO_SUMMARY_DROPPED
    CHECK(0 && "guard.c does not define GuardLogSummaryDropped");
#endif

    // 1. Under-cap summary (100 lines) + DPC line stays in main ring + active-write refusal.
    GuardLog("ring before");
    CHECK(GuardLogSummaryBegin() == TRUE);
    CHECK(GuardLogSummaryBegin() == FALSE);
    for (i = 0; i < 100; i++) GuardLog("under %u", i);
    g_InDpc = TRUE;
    GuardLog("ring from dpc");
    g_InDpc = FALSE;
    // While writing, GuardLogSummaryDropped and GuardLogRead must report 0.
    CHECK(GuardLogSummaryDropped(BC250_LOG_SUMMARY_SEQ) == 0ul);
    CHECK(GuardLogRead(BC250_LOG_SUMMARY_SEQ, page, BC250_LOG_MAX_LINES, &next) == 0ul);
    GuardLogSummaryEnd(&first, &lines, &dropped, &ringSeq);

    CHECK(first == BC250_LOG_SUMMARY_SEQ);
    CHECK(lines == 100ul);
    CHECK(dropped == 0ul);
    CHECK(ringSeq == 1ul);
    CHECK(g_LogNext == 2ul);
    CHECK(GuardLogSummaryBase() == first);
    CHECK(GuardLogSummaryDropped(first) == 0ul);
    CHECK(GuardLogSummaryDropped(first + 64ul) == 0ul);
    CHECK(GuardLogSummaryDropped(0ul) == 0ul);
    CHECK(GuardLogSummaryDropped(BC250_LOG_SUMMARY_SEQ - 1ul) == 0ul);

    totalRead = 0;
    next = first;
    while ((got = GuardLogRead(next, page, BC250_LOG_MAX_LINES, &next)) > 0) totalRead += got;
    CHECK(totalRead == 100ul);

    // 2. Overflow summary (600 lines > 512): lines == 512, dropped == 88.
    CHECK(GuardLogSummaryBegin() == TRUE);
    for (i = 0; i < 600; i++) GuardLog("over %u", i);
    GuardLogSummaryEnd(&overFirst, &lines, &dropped, &ringSeq);

    CHECK(overFirst == BC250_LOG_SUMMARY_SEQ + BC250_LOG_SUMMARY_LINES);
    CHECK(lines == BC250_LOG_SUMMARY_LINES);
    CHECK(dropped == 88ul);
    CHECK(GuardLogSummaryBase() == overFirst);
    CHECK(GuardLogSummaryDropped(overFirst) == 88ul);
    CHECK(GuardLogSummaryDropped(overFirst + 64ul) == 88ul);
    CHECK(GuardLogSummaryDropped(overFirst + BC250_LOG_SUMMARY_LINES - 1ul) == 88ul);
    // Superseded block 0 and non-summary sequences must return 0.
    CHECK(GuardLogSummaryDropped(first) == 0ul);
    CHECK(GuardLogRead(first, page, BC250_LOG_MAX_LINES, &next) == 0ul);
    CHECK(GuardLogSummaryDropped(0ul) == 0ul);
    CHECK(GuardLogSummaryDropped(BC250_LOG_SUMMARY_SEQ - 1ul) == 0ul);

    totalRead = 0;
    next = overFirst;
    while ((got = GuardLogRead(next, page, BC250_LOG_MAX_LINES, &next)) > 0) {
        if (totalRead == 0) CHECK(strcmp(page[0].Text, "over 0") == 0);
        totalRead += got;
        if (totalRead == BC250_LOG_SUMMARY_LINES)
            CHECK(strcmp(page[got - 1].Text, "over 511") == 0);
    }
    CHECK(totalRead == BC250_LOG_SUMMARY_LINES);

    // 3. Next under-cap summary (50 lines) supersedes the overflow block.
    CHECK(GuardLogSummaryBegin() == TRUE);
    for (i = 0; i < 50; i++) GuardLog("after %u", i);
    GuardLogSummaryEnd(&first, &lines, &dropped, &ringSeq);
    CHECK(first == BC250_LOG_SUMMARY_SEQ + 2ul * BC250_LOG_SUMMARY_LINES);
    CHECK(lines == 50ul);
    CHECK(dropped == 0ul);
    CHECK(GuardLogSummaryDropped(overFirst) == 0ul);
    CHECK(GuardLogSummaryDropped(first) == 0ul);
}

static void TestWddmSummaryAndEscape(void)
{
    static BC250_DEVICE dev;
    static BC250_WDDM wddm;
    static BC250_ESCAPE_LOG_EX ex;
    static struct { BC250_ESCAPE_LOG Base; ULONG GuardWord; } oldBuf;
    static char readLines[BC250_LOG_SUMMARY_LINES][BC250_LOG_TEXT];
    DXGKARG_ESCAPE esc;
    NTSTATUS status;
    ULONG totalRead = 0, firstBlock, secondBlock, expectedDropped, ringBefore;
    int posVsyncSnap, posOutputSnap, posDpm, posInterop, posLinkOpen, posChildHdr;
    int posVsyncSkip, posVsyncSkip100, posVsyncVec, posVsyncIrq, posVsyncNoEvt, posVsync100;
    int posTdr, posRecovery, posDbgInfo, posGdiLive, posVidmm;
    int posDdiTable, posVisEvt, posVsyncCtl, posWu, posImmRec, posBltObs, posWitness, posChildEvt, posBd289;
    int maxCore, minTable, minLong;
    unsigned i;
    BOOLEAN foundIrqInRead = FALSE, foundTdrInRead = FALSE, foundGdiInRead = FALSE, foundVidmmInRead = FALSE;

    ResetGuardState();
    PopulateFullWddm(&dev, &wddm);
    g_FillAllLists = TRUE;

    // 1. Full Lab summary via BC250_ESCAPE_LOG_EX (10820 B).
    CaptureReset();
    memset(&ex, 0, sizeof(ex));
    ex.Base.Magic = BC250_ESCAPE_MAGIC;
    ex.Base.Command = BC250_ESCAPE_LOG_SUMMARY;
    ex.Base.From = BC250_LOG_FROM_SUMMARY;
    memset(&esc, 0, sizeof(esc));
    esc.pPrivateDriverData = &ex;
    esc.PrivateDriverDataSize = sizeof(ex);
    esc.Flags.HardwareAccess = 1;

    status = LogEscape(&dev, &esc, TRUE);
    CHECK(status == STATUS_SUCCESS);
    CHECK(ex.Base.Status == BC250_ESCAPE_STATUS_DONE);
    firstBlock = ex.Base.SummaryFrom;
    CHECK(firstBlock == BC250_LOG_SUMMARY_SEQ);

    // Note: the last captured line is LogSummaryNote's ring line, written after GuardLogSummaryEnd.
    CHECK(g_CaptureCount > BC250_LOG_SUMMARY_LINES + 1u);
    expectedDropped = (g_CaptureCount - 1u) - BC250_LOG_SUMMARY_LINES;
    CHECK(expectedDropped > 0ul);
    CHECK(ex.SummaryCapacity == BC250_LOG_SUMMARY_LINES);
    CHECK(ex.SummaryDropped == expectedDropped);

    posVsyncSnap  = CaptureFindPrefix("vsync snapshot:");
    posOutputSnap = CaptureFindPrefix("output snapshot:");
    posDpm        = CaptureFindPrefix("dpm: summary");
    posInterop    = CaptureFindPrefix("interop summary:");
    posLinkOpen   = CaptureFindPrefix("link: open");
    posChildHdr   = CaptureFindPrefix("connector: child summary");
    posVsyncSkip  = CaptureFindPrefix("vsync skip:");
    posVsyncSkip100 = CaptureFindPrefix("vsync skip100ns:");
    posVsyncVec   = CaptureFindPrefix("vsync vector:");
    posVsyncIrq   = CaptureFindPrefix("vsync diagnostic: irq");
    posVsyncNoEvt = CaptureFindPrefix("vsync diagnostic: no-event");
    posVsync100   = CaptureFindPrefix("vsync diagnostic: 100ns");
    posTdr        = CaptureFindPrefix("wddm summary: no TDR");
    posRecovery   = CaptureFindPrefix("wddm summary: adapter recovery");
    posDbgInfo    = CaptureFindPrefix("wddm summary: CollectDbgInfo");
    posGdiLive    = CaptureFindPrefix("wddm: gdi live totals");
    posVidmm      = CaptureFindPrefix("vidmm summary:");

    posDdiTable   = CaptureFindPrefix("wddm summary: ---- DDI calls:");
    posVisEvt     = CaptureFindPrefix("wddm visibility event:");
    posVsyncCtl   = CaptureFindPrefix("wddm vsync control ");
    posWu         = CaptureFindPrefix("flip wu ");
    posImmRec     = CaptureFindPrefix("immediate flip ");
    posBltObs     = CaptureFindPrefix("wddm: Blt obs0");
    posWitness    = CaptureFindPrefix("flip witness 0");
    posChildEvt   = CaptureFindPrefix("connector: child kept");
    posBd289      = CaptureFindPrefix("bd289 ");

    printf("summary lines: emitted=%u (cap=%u, dropped=%lu)\n",
           g_CaptureCount - 1u, (unsigned)BC250_LOG_SUMMARY_LINES, expectedDropped);
    printf("  tier1 pos: vsync_snap=%d out_snap=%d dpm=%d interop=%d link=%d child_hdr=%d "
           "vsync_irq=%d tdr=%d gdi_live=%d vidmm=%d\n",
           posVsyncSnap, posOutputSnap, posDpm, posInterop, posLinkOpen, posChildHdr,
           posVsyncIrq, posTdr, posGdiLive, posVidmm);
    printf("  tier2/3 pos: ddi_tbl=%d vis_evt=%d vsync_ctl=%d wu=%d imm=%d blt_obs=%d witness=%d child_evt=%d bd289=%d\n",
           posDdiTable, posVisEvt, posVsyncCtl, posWu, posImmRec, posBltObs, posWitness, posChildEvt, posBd289);

    CHECK(posVsyncSnap > 0 && posOutputSnap > 0 && posDpm > 0 && posInterop > 0 && posLinkOpen > 0 && posChildHdr > 0);
    CHECK(posVsyncSkip > 0 && posVsyncSkip100 > 0 && posVsyncVec > 0 && posVsyncIrq > 0);
    CHECK(posVsyncNoEvt > 0 && posVsync100 > 0 && posTdr > 0 && posRecovery > 0 && posDbgInfo > 0);
    CHECK(posGdiLive > 0 && posVidmm > 0);
    CHECK(posDdiTable > 0 && posVisEvt > 0 && posVsyncCtl > 0 && posWu > 0 && posImmRec > 0);
    CHECK(posBltObs > 0 && posWitness > 0 && posChildEvt > 0 && posBd289 > 0);

    // All Tier 1 counters must sit strictly inside the 512-line summary buffer.
    maxCore = posVsyncSnap;
    if (posOutputSnap > maxCore) maxCore = posOutputSnap;
    if (posDpm > maxCore) maxCore = posDpm;
    if (posInterop > maxCore) maxCore = posInterop;
    if (posLinkOpen > maxCore) maxCore = posLinkOpen;
    if (posChildHdr > maxCore) maxCore = posChildHdr;
    if (posVsyncSkip > maxCore) maxCore = posVsyncSkip;
    if (posVsyncSkip100 > maxCore) maxCore = posVsyncSkip100;
    if (posVsyncVec > maxCore) maxCore = posVsyncVec;
    if (posVsyncIrq > maxCore) maxCore = posVsyncIrq;
    if (posVsyncNoEvt > maxCore) maxCore = posVsyncNoEvt;
    if (posVsync100 > maxCore) maxCore = posVsync100;
    if (posTdr > maxCore) maxCore = posTdr;
    if (posRecovery > maxCore) maxCore = posRecovery;
    if (posDbgInfo > maxCore) maxCore = posDbgInfo;
    if (posGdiLive > maxCore) maxCore = posGdiLive;
    if (posVidmm > maxCore) maxCore = posVidmm;

    minTable = posDdiTable;
    minLong = posVisEvt;
    if (posVsyncCtl > 0 && posVsyncCtl < minLong) minLong = posVsyncCtl;
    if (posWu > 0 && posWu < minLong) minLong = posWu;
    if (posImmRec > 0 && posImmRec < minLong) minLong = posImmRec;
    if (posBltObs > 0 && posBltObs < minLong) minLong = posBltObs;
    if (posWitness > 0 && posWitness < minLong) minLong = posWitness;
    if (posChildEvt > 0 && posChildEvt < minLong) minLong = posChildEvt;
    if (posBd289 > 0 && posBd289 < minLong) minLong = posBd289;

    CHECK(maxCore < (int)BC250_LOG_SUMMARY_LINES);
    CHECK(posVsyncIrq < (int)BC250_LOG_SUMMARY_LINES);
    CHECK(posTdr < (int)BC250_LOG_SUMMARY_LINES);
    CHECK(posGdiLive < (int)BC250_LOG_SUMMARY_LINES);
    CHECK(posVidmm < (int)BC250_LOG_SUMMARY_LINES);
    CHECK(maxCore < minTable);
    CHECK(minTable < minLong);
    CHECK(maxCore < minLong);

    // 2. Page through the entire 512-line summary via GET_LOG (BC250_ESCAPE_LOG_EX) and verify every page carries SummaryDropped.
    g_CaptureOn = FALSE;
    for (i = 0; i < ex.Base.Returned && totalRead < BC250_LOG_SUMMARY_LINES; i++)
        memcpy(readLines[totalRead++], ex.Base.Lines[i].Text, BC250_LOG_TEXT);
    while (ex.Base.Returned > 0) {
        ULONG nextSeq = ex.Base.Next;
        memset(&ex, 0, sizeof(ex));
        ex.Base.Magic = BC250_ESCAPE_MAGIC;
        ex.Base.Command = BC250_ESCAPE_GET_LOG;
        ex.Base.From = nextSeq;
        memset(&esc, 0, sizeof(esc));
        esc.pPrivateDriverData = &ex;
        esc.PrivateDriverDataSize = sizeof(ex);
        esc.Flags.NoAdapterSynchronization = 1;
        CHECK(LogEscape(&dev, &esc, FALSE) == STATUS_SUCCESS);
        CHECK(ex.Base.Status == BC250_ESCAPE_STATUS_DONE);
        CHECK(ex.Base.SummaryFrom == firstBlock);
        CHECK(ex.SummaryCapacity == BC250_LOG_SUMMARY_LINES);
        // Active pages within the block carry SummaryDropped; once Next crosses into the next block
        // (firstBlock + 512), GuardLogRead returns 0 and GuardLogSummaryDropped returns 0 for that block.
        if (ex.Base.Returned > 0) CHECK(ex.SummaryDropped == expectedDropped);
        else CHECK(ex.SummaryDropped == 0ul);
        for (i = 0; i < ex.Base.Returned && totalRead < BC250_LOG_SUMMARY_LINES; i++)
            memcpy(readLines[totalRead++], ex.Base.Lines[i].Text, BC250_LOG_TEXT);
    }
    CHECK(totalRead == BC250_LOG_SUMMARY_LINES);
    for (i = 0; i < totalRead; i++) {
        if (strncmp(readLines[i], "vsync diagnostic: irq", 21) == 0) foundIrqInRead = TRUE;
        if (strncmp(readLines[i], "wddm summary: no TDR", 20) == 0) foundTdrInRead = TRUE;
        if (strncmp(readLines[i], "wddm: gdi live totals", 21) == 0) foundGdiInRead = TRUE;
        if (strncmp(readLines[i], "vidmm summary:", 14) == 0) foundVidmmInRead = TRUE;
    }
    CHECK(foundIrqInRead && foundTdrInRead && foundGdiInRead && foundVidmmInRead);

    // 3. Backward compat: old 10812-byte BC250_ESCAPE_LOG must succeed without touching bytes past sizeof(BC250_ESCAPE_LOG).
    memset(&oldBuf, 0, sizeof(oldBuf));
    oldBuf.Base.Magic = BC250_ESCAPE_MAGIC;
    oldBuf.Base.Command = BC250_ESCAPE_LOG_SUMMARY;
    oldBuf.Base.From = BC250_LOG_FROM_SUMMARY;
    oldBuf.GuardWord = 0xA55A1234ul;
    memset(&esc, 0, sizeof(esc));
    esc.pPrivateDriverData = &oldBuf.Base;
    esc.PrivateDriverDataSize = sizeof(BC250_ESCAPE_LOG);
    esc.Flags.HardwareAccess = 1;
    CHECK(LogEscape(&dev, &esc, TRUE) == STATUS_SUCCESS);
    CHECK(oldBuf.Base.Status == BC250_ESCAPE_STATUS_DONE);
    CHECK(oldBuf.GuardWord == 0xA55A1234ul);
    secondBlock = oldBuf.Base.SummaryFrom;
    CHECK(secondBlock == BC250_LOG_SUMMARY_SEQ + BC250_LOG_SUMMARY_LINES);

    // 4. Superseded block GET_LOG on BC250_ESCAPE_LOG_EX returns 0 lines and SummaryDropped == 0.
    memset(&ex, 0, sizeof(ex));
    ex.Base.From = firstBlock;
    ex.SummaryDropped = 0xDEADBEEFul;
    ex.SummaryCapacity = 0xDEADBEEFul;
    memset(&esc, 0, sizeof(esc));
    esc.pPrivateDriverData = &ex;
    esc.PrivateDriverDataSize = sizeof(ex);
    esc.Flags.NoAdapterSynchronization = 1;
    CHECK(LogEscape(&dev, &esc, FALSE) == STATUS_SUCCESS);
    CHECK(ex.Base.Returned == 0ul);
    CHECK(ex.Base.SummaryFrom == secondBlock);
    CHECK(ex.SummaryDropped == 0ul);
    CHECK(ex.SummaryCapacity == BC250_LOG_SUMMARY_LINES);

    // 5. Ring GET_LOG (From == 0) on BC250_ESCAPE_LOG_EX zeroes SummaryDropped and SummaryCapacity.
    memset(&ex, 0, sizeof(ex));
    ex.Base.From = 0;
    ex.SummaryDropped = 77;
    ex.SummaryCapacity = 99;
    memset(&esc, 0, sizeof(esc));
    esc.pPrivateDriverData = &ex;
    esc.PrivateDriverDataSize = sizeof(ex);
    esc.Flags.NoAdapterSynchronization = 1;
    CHECK(LogEscape(&dev, &esc, FALSE) == STATUS_SUCCESS);
    CHECK(ex.SummaryDropped == 0ul);
    CHECK(ex.SummaryCapacity == 0ul);

    // 6. Refused calls (non-admin, and summary without HardwareAccess) pre-zero extended fields.
    g_IsAdmin = FALSE;
    memset(&ex, 0, sizeof(ex));
    ex.SummaryDropped = 123;
    ex.SummaryCapacity = 456;
    esc.pPrivateDriverData = &ex;
    esc.PrivateDriverDataSize = sizeof(ex);
    CHECK(LogEscape(&dev, &esc, FALSE) == STATUS_SUCCESS);
    CHECK(ex.Base.Status == BC250_ESCAPE_STATUS_NOT_ADMIN);
    CHECK(ex.SummaryDropped == 0ul && ex.SummaryCapacity == 0ul);
    g_IsAdmin = TRUE;

    memset(&ex, 0, sizeof(ex));
    ex.SummaryDropped = 123;
    ex.SummaryCapacity = 456;
    memset(&esc, 0, sizeof(esc));
    esc.pPrivateDriverData = &ex;
    esc.PrivateDriverDataSize = sizeof(ex);
    esc.Flags.NoAdapterSynchronization = 1;
    CHECK(LogEscape(&dev, &esc, TRUE) == STATUS_SUCCESS);
    CHECK(ex.Base.Status == BC250_ESCAPE_STATUS_REFUSED);
    CHECK(ex.SummaryDropped == 0ul && ex.SummaryCapacity == 0ul);

    // 7. LogSummaryNote rate-limited BC250_LOG_RATE_SUMMARY line includes dropped=<N> when Dropped > 0.
    memset(&dev.SummaryNoteRate, 0, sizeof(dev.SummaryNoteRate));
    for (i = 0; i < BC250_LOG_RATE_BURST + 2u; i++) {
        g_Clock100ns += 1000000ull; // +100 ms per call
        LogSummaryNote(&dev, secondBlock, BC250_LOG_SUMMARY_LINES, 42ul, g_LogNext);
    }
    ringBefore = g_LogNext;
    g_Clock100ns += (ULONGLONG)(BC250_LOG_RATE_INTERVAL_MS + 1000u) * 10000ull;
    CaptureReset();
    LogSummaryNote(&dev, secondBlock, BC250_LOG_SUMMARY_LINES, 42ul, g_LogNext);
    CHECK(g_LogNext == ringBefore + 1ul);
    CHECK(g_CaptureCount == 1u && strstr(g_Capture[0], "dropped=42") != NULL);
}

int main(void)
{
    TestGuardSummaryBuffer();
    TestWddmSummaryAndEscape();
    printf("log summary: %u checks, %u failures\n", g_Checks, g_Failures);
    return g_Failures ? 1 : 0;
}
