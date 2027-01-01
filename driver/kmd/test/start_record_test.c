/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// BD-122: the start record of guard.c (StartRecord in the state store's Data key) and the start path that writes
// it, compiled on the host against a registry model, a log-ring model and a pool that can refuse.
//
// What it holds the driver to, requirement by requirement (the defect's text is in DEFECTS.md BD-122):
//   1. every start attempt that does not reach a started device leaves a record, with no gate: each step of
//      Bc250StartDevice by name, the sub-step of WddmStart where there is one, the NTSTATUS, the stage, a UTC
//      time, the UnconfirmedStarts count and the last ring lines, bounded to 64 lines of at most 159 characters;
//      the boot-loop guard's refusal says it was the guard;
//   2. the record always belongs to the newest attempt: "attempt" is written and flushed before any step can
//      fail, a started device writes "started" and drops the lines, and a failure of an earlier boot can never
//      be read as the current one;
//   4. the write cannot make a start fail or hang: every registry and pool failure leaves the step's own status,
//      one log line each, and the existing cleanup order; nothing is written above PASSIVE_LEVEL.
//
// The mutations of run_start_record.ps1 are the negative controls, one per requirement; each must fail here.
#include <stdio.h>
#include "display_start.h"     /* BD-341: the display-start state */
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>
#include "power_phase.h"
#include "start_record.h"      /* the start record and the AddDevice record in memory (DxgkDdiCollectDiagnosticInfo) */

typedef unsigned long ULONG;
typedef long NTSTATUS;
typedef long LONG;
typedef unsigned char BOOLEAN;
typedef unsigned char UCHAR;
typedef unsigned short USHORT;
typedef short CSHORT;
typedef wchar_t WCHAR;
typedef wchar_t* PWSTR;
typedef const wchar_t* PCWSTR;
typedef void* HANDLE;
typedef void* PVOID;
typedef ULONG* PULONG;
typedef size_t SIZE_T;
typedef long long LONGLONG;
typedef unsigned long long ULONGLONG;

#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0L
#define STATUS_ACCESS_DENIED (-1L)
#define STATUS_OBJECT_NAME_NOT_FOUND (-2L)
#define STATUS_REGISTRY_IO_FAILED (-4L)
#define STATUS_DEVICE_CONFIGURATION_ERROR (-5L)
#define STATUS_DEVICE_HARDWARE_ERROR (-6L)
#define STATUS_DEVICE_BUSY (-7L)
#define STATUS_INSUFFICIENT_RESOURCES (-8L)
#define STATUS_GRAPHICS_NO_VIDEO_MEMORY (-9L)
#define STATUS_UNSUCCESSFUL (-10L)
#define STATUS_DEVICE_NOT_READY (-11L)
#define STATUS_GRAPHICS_STALE_MODESET (-12L)
#define STATUS_NOT_SUPPORTED (-13L)
#define STATUS_REQUEST_ABORTED ((NTSTATUS)0xC0000240L)
#define STATUS_CANNOT_MAKE ((NTSTATUS)0xC00002EAL)
#define NT_SUCCESS(s) ((s)>=0)
#define PASSIVE_LEVEL 0
#define DISPATCH_LEVEL 2
#define REG_SZ 1u
#define REG_MULTI_SZ 7u
#define REG_DWORD 4u
#define REG_OPTION_NON_VOLATILE 0u
#define KEY_READ 1u
#define KEY_WRITE 2u
#define OBJ_KERNEL_HANDLE 0x200u
#define OBJ_CASE_INSENSITIVE 0x40u
#define POOL_FLAG_PAGED 1u
#define BC250_TAG 0x3035324Bu
#define BC250_KMD_VERSION 0x000700D8u
#define BC250_LOG_TEXT 160
#define BC250_MAX_UNCONFIRMED_STARTS 2u
#define StageStartEnter 30u
#define StageStartGuardPassed 31u
#define StageStartDeviceInfo 32u
#define StageStartPostDisplayAcquired 33u
#define StageStartFramebufferMapped 34u
#define StageStartMmioDone 35u
#define StageStartDone 39u
#define StageRefusedByGuard 90u
#define StageStartFailed 91u
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
// sal.h and stdlib.h are already in through <stdio.h>: take these names over rather than redefine them.
#undef _In_
#undef _In_opt_
#undef _In_z_
#undef _In_opt_z_
#undef _Out_
#undef _Inout_
#undef _Inout_opt_
#undef _Out_writes_
#undef _Out_writes_z_
#undef _Out_writes_to_
#undef _Outptr_
#undef min
#define _In_
#define _In_opt_
#define _In_z_
#define _In_opt_z_
#define _Out_
#define _Inout_
#define _Inout_opt_
#define _Out_writes_(n)
#define _Out_writes_z_(n)
#define _Out_writes_to_(a,b)
#define _Outptr_
#define min(a,b) ((a)<(b)?(a):(b))

typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { USHORT Length, MaximumLength; PWSTR Buffer; } UNICODE_STRING;
typedef struct { CSHORT Year, Month, Day, Hour, Minute, Second, Milliseconds, Weekday; } TIME_FIELDS;
typedef struct { ULONG Length; HANDLE RootDirectory; UNICODE_STRING* ObjectName; ULONG Attributes; PVOID a, b; } OBJECT_ATTRIBUTES;
typedef struct { ULONG Sequence, Milliseconds; char Text[BC250_LOG_TEXT]; } BC250_LOG_LINE;

static void RtlInitUnicodeString(UNICODE_STRING* s, PCWSTR t)
{ s->Buffer=(PWSTR)t; s->Length=(USHORT)(wcslen(t)*sizeof(WCHAR)); s->MaximumLength=(USHORT)(s->Length+sizeof(WCHAR)); }
#define InitializeObjectAttributes(a,n,f,r,s) do{(a)->Length=(ULONG)sizeof(*(a));(a)->ObjectName=(n);(a)->Attributes=(f);(a)->RootDirectory=(HANDLE)(r);(void)(s);}while(0)
#define RtlZeroMemory(d,n) memset((d),0,(n))
#define RtlCopyMemory(d,s,n) memcpy((d),(s),(n))

static int g_Irql = PASSIVE_LEVEL;
static int KeGetCurrentIrql(void) { return g_Irql; }
static int stateReady; static int DriverStateReady(void){return stateReady;}

// ---- the GuardLog ring, recorded so the self-check line can be asserted ---------------------------------------
#define MAXLOGS 64
static char logs[MAXLOGS][240];
static unsigned logCount;
static void GuardLog(const char* format, ...)
{
    va_list a;
    va_start(a, format);
    if (logCount < MAXLOGS) vsprintf_s(logs[logCount], sizeof(logs[0]), format, a);
    va_end(a);
    logCount++;
}
static unsigned LoggedTimes(const char* needle)
{
    unsigned i, n = 0;
    for (i = 0; i < logCount && i < MAXLOGS; i++) if (strstr(logs[i], needle)) n++;
    return n;
}

// ---- the log ring the record copies from ----------------------------------------------------------------------
static ULONG ringTotal;
static int ringLongLines;       // every line 159 characters, the widest GuardLog can write
static long ringEmptyAt;        // one line the ring holds empty, which a REG_MULTI_SZ must not end on
static ULONG ringGrowOnStop;    // lines the teardown of a started GPU writes after the failure (WddmStop and the rest)
static void GuardLogStats(ULONG* Total, ULONG* Lost, ULONG* Above) { *Total = ringTotal; *Lost = 0; *Above = 0; }
static ULONG GuardLogSequence(void) { return ringTotal; }
static ULONG GuardLogRead(ULONG From, BC250_LOG_LINE* Lines, ULONG Max, ULONG* Next)
{
    ULONG n = 0;
    while (n < Max && From < ringTotal) {
        memset(&Lines[n], 0, sizeof(Lines[n]));
        Lines[n].Sequence = From;
        if ((long)From == ringEmptyAt) Lines[n].Text[0] = '\0';
        else if (ringLongLines) { memset(Lines[n].Text, 'x', 159); Lines[n].Text[159] = '\0'; }
        else sprintf_s(Lines[n].Text, BC250_LOG_TEXT, "ring line %lu", From);
        From++; n++;
    }
    *Next = From;
    return n;
}
static ULONG lastStage;
static ULONG GuardLastStage(void) { return lastStage; }

// The interlocked pointer and synchronization calls of the StartRecord / AddDevice record. This test has one thread:
// a hook runs a reader at each exchange, which is the moment a level-zero reader on another thread can come in.
typedef ULONG KSPIN_LOCK;
typedef UCHAR KIRQL;
typedef struct { int Init; int Held; } KMUTEX;
#define Executive 0
#define KernelMode 0
static unsigned recordLockAcquires, recordLockReleases, recordLockDepth, recordLockMaxDepth, recordLockBadIrql;
static unsigned mirrorLockAcquires, mirrorLockReleases, mirrorLockDepth;
static void (*exchangeHook)(void);
static PVOID InterlockedExchangePointer(PVOID volatile* Target, PVOID Value)
{ PVOID old = *Target; *Target = Value; if (exchangeHook) exchangeHook(); return old; }
static PVOID InterlockedCompareExchangePointer(PVOID volatile* Target, PVOID Exchange, PVOID Comparand)
{ PVOID old = *Target; if (old == Comparand) *Target = Exchange; return old; }
static LONG InterlockedExchange(volatile LONG* Target, LONG Value)
{ LONG old = *Target; *Target = Value; return old; }
static LONG InterlockedCompareExchange(volatile LONG* Target, LONG Exchange, LONG Comparand)
{ LONG old = *Target; if (old == Comparand) *Target = Exchange; return old; }
static LONG InterlockedIncrement(volatile LONG* Target)
{ LONG next = ++(*Target); if (exchangeHook) exchangeHook(); return next; }
static int AdapterOwnerIs(void* id);
static KMUTEX g_StartRecordLock = { 1, 0 };     // GuardInit creates it; the runner looks at that line
static NTSTATUS KeWaitForSingleObject(KMUTEX* Mutex, int Reason, int Mode, BOOLEAN Alertable, PVOID Timeout)
{
    (void)Reason; (void)Mode; (void)Alertable; (void)Timeout;
    if (!Mutex->Init || Mutex->Held) abort();
    if (g_Irql != PASSIVE_LEVEL) recordLockBadIrql++;
    Mutex->Held = 1;
    recordLockAcquires++;
    recordLockDepth++;
    if (recordLockDepth > recordLockMaxDepth) recordLockMaxDepth = recordLockDepth;
    return STATUS_SUCCESS;
}
static LONG KeReleaseMutex(KMUTEX* Mutex, BOOLEAN Wait)
{
    (void)Wait;
    if (!Mutex->Init || !Mutex->Held || recordLockDepth == 0) abort();
    Mutex->Held = 0;
    recordLockReleases++;
    recordLockDepth--;
    return 0;
}
static void KeAcquireSpinLock(KSPIN_LOCK* Lock, KIRQL* OldIrql)
{
    if (*Lock != 0 || g_Irql > DISPATCH_LEVEL) abort();
    *Lock = 1;
    *OldIrql = (KIRQL)g_Irql;
    g_Irql = DISPATCH_LEVEL;
    mirrorLockAcquires++;
    mirrorLockDepth++;
}
static void KeReleaseSpinLock(KSPIN_LOCK* Lock, KIRQL OldIrql)
{
    if (*Lock != 1 || mirrorLockDepth == 0) abort();
    *Lock = 0;
    g_Irql = (int)OldIrql;
    mirrorLockReleases++;
    mirrorLockDepth--;
}

// ---- the registry model ---------------------------------------------------------------------------------------
// Handle 1 is the Data key (OpenParameters), handle 2 is its StartRecord subkey. Every write is counted so a failure can be injected
// at exactly the n-th one, and the order of the writes is kept as a trace: the rule of requirement 2 is an order.
#define MAXVAL 16
#define MAXDATA 21000
static struct { int key; WCHAR name[40]; ULONG type; ULONG bytes; unsigned char data[MAXDATA]; int present; } vals[MAXVAL];
static ULONG unconfirmed;
static NTSTATUS openStatus, createStatus, writeStatus, flushStatus;
static unsigned writeOps, failAt, opens, creates, closes, flushes;
static int durable;
static char trace[2048];
static int poolRefused;

static void Trace(const char* what) { strcat_s(trace, sizeof(trace), what); strcat_s(trace, sizeof(trace), ","); }
static void Narrow(PCWSTR wide, char* out, size_t room)
{ size_t i; for (i = 0; i + 1 < room && wide[i]; i++) out[i] = (char)wide[i]; out[i] = 0; }
static int Slot(int key, PCWSTR name)
{
    int i, free_ = -1;
    for (i = 0; i < MAXVAL; i++) {
        if (vals[i].present && vals[i].key == key && !wcscmp(vals[i].name, name)) return i;
        if (!vals[i].present && free_ < 0) free_ = i;
    }
    return free_;
}
static NTSTATUS Store(int key, PCWSTR name, ULONG type, const void* data, ULONG bytes)
{
    int i;
    writeOps++;
    if (failAt ? (writeOps == failAt) : !NT_SUCCESS(writeStatus)) return writeStatus;
    i = Slot(key, name);
    if (i < 0 || bytes > MAXDATA) return STATUS_INSUFFICIENT_RESOURCES;
    vals[i].present = 1; vals[i].key = key; wcscpy_s(vals[i].name, RTL_NUMBER_OF(vals[i].name), name);
    vals[i].type = type; vals[i].bytes = bytes; memcpy(vals[i].data, data, bytes);
    return STATUS_SUCCESS;
}
static int Find(int key, PCWSTR name)
{
    int i;
    for (i = 0; i < MAXVAL; i++) if (vals[i].present && vals[i].key == key && !wcscmp(vals[i].name, name)) return i;
    return -1;
}
static PCWSTR Str(PCWSTR name)
{
    int i = Find(2, name);
    return (i < 0 || vals[i].type != REG_SZ) ? NULL : (PCWSTR)vals[i].data;
}
static int Dword(PCWSTR name, ULONG* out)
{
    int i = Find(2, name);
    if (i < 0 || vals[i].type != REG_DWORD) return 0;
    memcpy(out, vals[i].data, sizeof(*out));
    return 1;
}

static NTSTATUS OpenParameters(HANDLE* Key) { opens++; *Key = (HANDLE)1; return openStatus; }
static NTSTATUS ReadDword(HANDLE Key, PCWSTR Name, ULONG* Value)
{
    (void)Key;
    *Value = 0;
    if (!wcscmp(Name, L"UnconfirmedStarts")) { *Value = unconfirmed; return STATUS_SUCCESS; }
    return STATUS_OBJECT_NAME_NOT_FOUND;
}
static NTSTATUS WriteDword(HANDLE Key, PCWSTR Name, ULONG Value)
{
    char utf[64];
    NTSTATUS s = Store((int)(size_t)Key, Name, REG_DWORD, &Value, sizeof(Value));
    if (NT_SUCCESS(s)) { Narrow(Name, utf, sizeof(utf)); Trace(utf); }
    return s;
}
static NTSTATUS ZwSetValueKey(HANDLE Key, UNICODE_STRING* Name, ULONG Title, ULONG Type, PVOID Data, ULONG Bytes)
{
    char utf[96], value[24];
    NTSTATUS s;
    (void)Title;
    s = Store((int)(size_t)Key, Name->Buffer, Type, Data, Bytes);
    if (!NT_SUCCESS(s)) return s;
    Narrow(Name->Buffer, utf, sizeof(utf));
    if (Type == REG_SZ) { Narrow((PCWSTR)Data, value, sizeof(value)); strcat_s(utf, sizeof(utf), "="); strcat_s(utf, sizeof(utf), value); }
    Trace(utf);
    return s;
}
static NTSTATUS ZwDeleteValueKey(HANDLE Key, UNICODE_STRING* Name)
{
    char utf[64];
    int slot = Find((int)(size_t)Key, Name->Buffer);
    Narrow(Name->Buffer, utf, sizeof(utf));
    strcat_s(trace, sizeof(trace), "-"); Trace(utf);
    if (slot < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    vals[slot].present = 0;
    return STATUS_SUCCESS;
}
static NTSTATUS ZwCreateKey(HANDLE* Key, ULONG Access, PVOID Attributes, ULONG Index, PVOID Class, ULONG Options,
                            PVOID Disposition)
{
    (void)Access; (void)Attributes; (void)Index; (void)Class; (void)Options; (void)Disposition;
    creates++;
    *Key = (HANDLE)2;
    return createStatus;
}
static NTSTATUS ZwFlushKey(HANDLE Key)
{ (void)Key; flushes++; Trace("flush"); if (NT_SUCCESS(flushStatus)) durable = 1; return flushStatus; }
static void ZwClose(HANDLE Key) { (void)Key; closes++; }
static void KeQuerySystemTime(LARGE_INTEGER* t) { t->QuadPart = 1; }
static void RtlTimeToTimeFields(LARGE_INTEGER* t, TIME_FIELDS* f)
{ (void)t; f->Year=2026; f->Month=10; f->Day=11; f->Hour=12; f->Minute=34; f->Second=56; f->Milliseconds=789; f->Weekday=0; }
static NTSTATUS RtlStringCchPrintfW(PWSTR Buffer, SIZE_T Chars, PCWSTR Format, ...)
{
    va_list a; int r;
    va_start(a, Format);
    r = _vsnwprintf_s(Buffer, Chars, Chars - 1, Format, a);
    va_end(a);
    return r < 0 ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}
static NTSTATUS RtlStringCchVPrintfW(PWSTR Buffer, SIZE_T Chars, PCWSTR Format, va_list a)
{
    int r = _vsnwprintf_s(Buffer, Chars, _TRUNCATE, Format, a);
    return r < 0 ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;   // the kernel says STATUS_BUFFER_OVERFLOW, kept truncated
}
static PVOID ExAllocatePool2(ULONG Flags, SIZE_T Bytes, ULONG Tag)
{ (void)Flags; (void)Tag; return poolRefused ? NULL : malloc(Bytes); }
static void ExFreePoolWithTag(PVOID P, ULONG Tag) { (void)Tag; free(P); }
static ULONG keepLog, enableNativeSmu;
static ULONG GuardReadSetting(PCWSTR Name, ULONG Default)
{
    if (!wcscmp(Name, L"KeepLog")) return keepLog;
    if (!wcscmp(Name, L"EnableNativeSmu")) return enableNativeSmu;
    return Default;
}

// ---- the start path -------------------------------------------------------------------------------------------
typedef struct { ULONG Width, Height, Pitch, ColorFormat, TargetId; LARGE_INTEGER PhysicAddress; } FAKE_POST;
typedef struct FAKE_IF {
    ULONG Size;
    void* DeviceHandle;
    NTSTATUS (*DxgkCbGetDeviceInformation)(void*, ULONG*);
    NTSTATUS (*DxgkCbAcquirePostDisplayOwnership)(void*, FAKE_POST*);
} FAKE_IF;
struct _BC250_DEVICE;
typedef struct _BC250_DISPLAY_BRIDGE_OPS {
    NTSTATUS (*Start)(struct _BC250_DEVICE* Device, PVOID* Context);
} BC250_DISPLAY_BRIDGE_OPS;
#include "display_backend.h"
#include "display_lifecycle.h"
#include "gpu_clock.h"
#include "memory_limits.h"
#include "wddm29_iommu_bridge.h"
#include "regs.generated.h"
typedef struct { const char* ChipName; unsigned DisplayRoute; unsigned GcVersion; unsigned DmaAddressBits; unsigned Procedure; } FAKE_PROFILE;
static const FAKE_PROFILE fakeDisplayProfile = { "Cyan Skillfish", 1u, BC250_IP_VERSION(10, 1, 3), 48u, 1u };
static const FAKE_PROFILE fakeRenderOnlyProfile = { "Phoenix", 0u, BC250_IP_VERSION(11, 0, 1), 44u, 1u };
static const FAKE_PROFILE fakeInventoryOnlyProfile = { "Phoenix", 0u, 0u, 44u, 0u };
#define BC250_PROCEDURE_NONE 0u
static unsigned Bc250StartProcedureOf(const FAKE_PROFILE* row) { return row != NULL ? row->Procedure : BC250_PROCEDURE_NONE; }
static unsigned Bc250DeviceProfileDmaAddressBits(const FAKE_PROFILE* row) { return (row && row->DmaAddressBits >= 16u && row->DmaAddressBits <= 48u) ? row->DmaAddressBits : 48u; }
typedef struct _BC250_DEVICE {
    void* PhysicalDeviceObject;
    ULONG PciId;
    const FAKE_PROFILE* Profile;
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DCN_CAPS* DcnCaps;
    const BC250_DISPLAY_BRIDGE_OPS* DisplayBridgeOps;
    PVOID DisplayBridgeContext;
    BOOLEAN InheritedSignalValid, GpuStopUnconfirmed, StopDone, Started, FullWddm;
    BOOLEAN IhQuiet, GfxStopQuiet, PspStopQuiet, GartStopQuiet, GfxStopPrepared, GartStopPrepared, GfxTlbBootstrap;
    int GartLock, GfxPagingLock;
    void *Ih, *Gfx, *Psp, *Gart;
    ULONG StartInfo, DeviceInfo;
    struct {
        PCWSTR volatile Step;
        PCWSTR volatile SubStep;
        BC250_START_RESULT_STATE volatile Result;
        NTSTATUS volatile Status;
        ULONG volatile DisplayStart;
        ULONG volatile LogMark;
        UCHAR volatile LogMarked;
        WCHAR Detail[BC250_START_DETAIL_CHARS];
    } StartRecord;
    struct { BOOLEAN BoardAllowed; } Smu;
    FAKE_IF Dxgk;
    FAKE_POST Post;
    void* Mmio;
    ULONG MmioLength;
    LONG RetainedPowerPhase;
    unsigned long long DisplayReservationEnd,RuntimeFramebufferLength;
    LONG RuntimePostValid,RuntimeDisplayChanged;
    BOOLEAN SourceVisible, DcnWriteEnabled, PostDisplayStopAttempted, StopRecordPending;
    unsigned long DisplayStart;
    ULONG ColdScanoutBytes;
    volatile LONG FirmwarePipesHeld;
    BOOLEAN VramEnabled, DmaRemappingActive;
    int IommuLock;
    BC250_WDDM29_IOMMU_STATE Iommu;
    LONG IommuExclusiveBlocking;
    ULONG GpuCounterFreqKhz;
    BC250_CLOCK_TSC_DESC ClockTsc;
    void* PhoenixCaps;
    unsigned long long VramLength;
    unsigned long long VramTopReserved;
    LONG StartVisibilityPending;
    LONG CommitBlankPending;
    NTSTATUS PostDisplayStopStatus;
    BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
} BC250_DEVICE;

#include "record_actual.inc"
#define PDXGK_START_INFO ULONG*
#define PDXGKRNL_INTERFACE FAKE_IF*

static int ownedPdo;
static void* ownerIdentity;
// The inherited output starts visible even when the software cache says FALSE.
// This model is separate from the visibility implementation: this fixture owns
// StartDevice's sequencing, result and unwind, while the DCN gate tests MMIO.
enum START_EVENT { EVENT_MMIO = 1, EVENT_BLANK, EVENT_LOGO, EVENT_GPU,
                   EVENT_CONNECTOR, EVENT_READY, EVENT_STOP, EVENT_CHILD_BEGIN, EVENT_RANGE };
static enum START_EVENT startEvents[32];
static unsigned startEventCount;
static unsigned blankCalls, logoCalls, gpuCalls, pendingAtStop, blankWithoutHold;
static unsigned originalCauseAtStop;
static unsigned admissionCalls, mmioStops;
static BOOLEAN mmioAvailable, hardwareVisible, connectorUnblanks;
static BOOLEAN blankChangesBeforeError, restoreAttempt, restoreWithMmio;
static BOOLEAN forceRestoreAttempt;
static BOOLEAN visibleAtLogo, visibleAtGpu, visibleAtReady, firstSoftwareVisible;
static NTSTATUS blankStatus[2], restoreStatus;
static NTSTATUS admissionStatus;
static void StartEvent(enum START_EVENT event)
{
    if (startEventCount < RTL_NUMBER_OF(startEvents)) startEvents[startEventCount++] = event;
}
static int EventSeen(enum START_EVENT event)
{
    unsigned i;
    for (i = 0; i < startEventCount && i < RTL_NUMBER_OF(startEvents); i++) if (startEvents[i] == event) return 1;
    return 0;
}
static int EventBefore(enum START_EVENT first, enum START_EVENT last)
{
    unsigned i;
    for (i = 0; i < startEventCount; ++i) {
        if (startEvents[i] == last) return 0;
        if (startEvents[i] == first) {
            for (++i; i < startEventCount; ++i) if (startEvents[i] == last) return 1;
            return 0;
        }
    }
    return 0;
}
static void* ownerExtra[BC250_START_RECORD_SLOTS];
static unsigned ownerExtraCount;
static int AdapterOwnerIs(void* id)
{
    unsigned i;
    if (id == NULL) return 0;
    if (id == ownerIdentity) return 1;
    for (i = 0; i < ownerExtraCount && i < BC250_START_RECORD_SLOTS; i++)
        if (ownerExtra[i] == id) return 1;
    return 0;
}
// State activation failures are covered by the actual state-device fixture.
static NTSTATUS DriverStateActivateDevice(void* id) { return id ? STATUS_SUCCESS : STATUS_DEVICE_BUSY; }
static void GuardStage(ULONG stage)
{
    char t[16];
    lastStage = stage;
    if (stage == StageStartFailed || stage == StageRefusedByGuard || stage == StageStartDone)
    { sprintf_s(t, sizeof(t), "stage%lu", stage); Trace(t); }
}
static void GuardLogKeepEpisode(PCWSTR label) { (void)label; }
static BOOLEAN WddmFullTableSelected(void) { return TRUE; }
static void WddmGateConsume(void) {}
static NTSTATUS guardStatus;
static BOOLEAN earlierImageUnconfirmed;   /* guard.c GuardStopUnconfirmedThisBoot: the volatile mark of this boot */
static BOOLEAN GuardStopUnconfirmedThisBoot(void) { return earlierImageUnconfirmed; }
static int guardCounts;
static NTSTATUS GuardCheckAndCountStart(BC250_DEVICE* d, BOOLEAN durableNeeded) { (void)d; (void)durableNeeded; guardCounts++; return guardStatus; }
static void StartHealthBegin(BC250_DEVICE* d, BOOLEAN f) { (void)d; (void)f; }
static void StartHealthClose(BC250_DEVICE* d) { (void)d; Trace("hclose"); }
static unsigned readyCalls;
static void StartHealthReady(BC250_DEVICE* d, BOOLEAN r)
{ (void)d; (void)r; readyCalls++; visibleAtReady = hardwareVisible; StartEvent(EVENT_READY); }
static void CuModeBegin(BC250_DEVICE* d) { (void)d; }
/* BD-341: the child-event ring of the start (connector.c). Its place in the start is what this test checks. */
static unsigned childBegins;
static void ConnectorChildBegin(BC250_DEVICE* d) { (void)d; childBegins++; StartEvent(EVENT_CHILD_BEGIN); }
static void ConnectionChangeStartReset(BC250_DEVICE* d) { (void)d; }
static void DisplayLifecycleStartReset(BC250_DEVICE* d) { (void)d; }
/* BD-343: the output state of the start-health witness, which the start sets once, before StartHealthReady, from its
   display-start state and the child connection the connector reports (start_health.c StartHealthOutput). */
static unsigned outputCalls, readyAtOutput;
static ULONG outputDisplayStart;
static BOOLEAN outputConnected, childConnected;
static BOOLEAN ConnectorChildConnected(BC250_DEVICE* d) { (void)d; return childConnected; }
static void StartHealthOutput(BC250_DEVICE* d, ULONG displayStart, BOOLEAN connected)
{ (void)d; outputCalls++; readyAtOutput = readyCalls; outputDisplayStart = displayStart; outputConnected = connected; }
static void WddmLevelStart(BC250_DEVICE* d) { (void)d; }
static void BoardMemoryIdentityClear(BC250_DEVICE* d) { (void)d; if (lastStage) Trace("bmclear"); }
static void BoardMemoryIdentityCapture(BC250_DEVICE* d) { (void)d; }
static void BoardMemoryStart(BC250_DEVICE* d) { (void)d; }
static void BoardMemoryStop(BC250_DEVICE* d) { (void)d; Trace("bmstop"); }
static BOOLEAN boardAllowed = TRUE;
static unsigned smuStartCalls;
static void BoardProviderBind(BC250_DEVICE* d) { d->Smu.BoardAllowed = boardAllowed; }
static NTSTATUS fbStatus, wddmStatus, timingStatus, smuStatus, connectorStartStatus;
static unsigned connectorPrepares,connectorStarts,connectorDirty;
static NTSTATUS ConnectorBufferPrepare(BC250_DEVICE* d) {
    connectorPrepares++;
    if(d->DisplayReservationEnd || d->RuntimeFramebufferLength || d->RuntimePostValid ||
       d->RuntimeDisplayChanged) connectorDirty++;
    return STATUS_SUCCESS;
}
/* dcn_cursor.c: the hardware pointer's surfaces follow the handoff buffer, and the stop turns the pointer off before
 * anything else of the display goes (dcn_cursor_test.c and connector_link_test.c test the cursor itself). */
static unsigned cursorPrepares,cursorStops;
static unsigned cursorBufferSeen;   /* connectorPrepares when the cursor prepared: the buffer came first */
static NTSTATUS DcnCursorPrepare(BC250_DEVICE* d) { (void)d; cursorBufferSeen = connectorPrepares; cursorPrepares++; return STATUS_SUCCESS; }
static void DcnCursorStop(BC250_DEVICE* d) { (void)d; cursorStops++; }
static NTSTATUS ConnectorStart(BC250_DEVICE* d)
{
    (void)d; connectorStarts++; StartEvent(EVENT_CONNECTOR);
    if (connectorUnblanks) hardwareVisible = TRUE;
    return connectorStartStatus;
}
// BD-169: whether a connector refusal leaves the static inherited path with a
// display. The real predicate is connector.c's; the display-timing host test
// owns its decision, and this test owns what the start does with it.
static int connectorRefusalKeeps;
static BOOLEAN ConnectorRefusalKeepsDisplay(const BC250_DEVICE* d)
{ (void)d;return connectorRefusalKeeps ? TRUE : FALSE; }
// What the record says at this point of the start, for the case where the machine never reaches the end of it, and
// for the case where the write of the record was torn: nothing of the last start may still stand here.
static WCHAR resultInsideStart[16], stepInsideStart[64];
static int logInsideStart, watchInsideStart;
static void Snap(PCWSTR name, PWSTR out, SIZE_T room)
{
    int i = Find(2, name);
    wcscpy_s(out, room, (i >= 0 && vals[i].type == REG_SZ) ? (PCWSTR)vals[i].data : L"absent");
}
// BD-341: how often each display step of the inherited path ran, so that a start without a firmware display can show
// that it ran none of them.
static unsigned fbMaps, fbSampleCalls, timingCalls, modesetCalls, audioCalls, coldPipeLogs, postAcquireCalls, bridgeStarts;
static NTSTATUS MockBridgeStart(BC250_DEVICE* d, PVOID* ctx) { (void)d; bridgeStarts++; *ctx = d; return STATUS_SUCCESS; }
static const BC250_DISPLAY_BRIDGE_OPS mockBridgeOps = { MockBridgeStart };
/* The cold pipe read answers amdgpu's firmware scan-out size; this value stands for one. */
#define COLD_SCANOUT_BYTES 0x7E9000ul
static ULONG ModesetReadColdPipe(BC250_DEVICE* d) { (void)d; coldPipeLogs++; return COLD_SCANOUT_BYTES; }
static NTSTATUS DisplayMapFramebuffer(BC250_DEVICE* d)
{
    (void)d;
    fbMaps++;
    if (watchInsideStart) {
        Snap(L"Result", resultInsideStart, RTL_NUMBER_OF(resultInsideStart));
        Snap(L"Step", stepInsideStart, RTL_NUMBER_OF(stepInsideStart));
        logInsideStart = Find(2, L"Log") >= 0;
    }
    return fbStatus;
}
static void DisplayUnmapFramebuffer(BC250_DEVICE* d) { (void)d; }
static void DisplayLogFramebufferSample(BC250_DEVICE* d) { (void)d; fbSampleCalls++; }
static void DisplayDrawBootLogo(BC250_DEVICE* d)
{ (void)d; logoCalls++; visibleAtLogo = hardwareVisible; StartEvent(EVENT_LOGO); }
// GitHub #38: the real step names its registers through GuardStartDetail when it refuses (display_timing_refused.h).
// BD-169: the inherited pipe's own refusal is written by this step even when the step succeeds, because an
// equal-size pipe this driver cannot classify passes it and the start fails later, in ConnectorStart. The text is
// ModesetPrepareInherited's (whose composition display_timing_test.c checks against the real gate names).
static int inheritedGateDetail;
static NTSTATUS DisplayPrepareInheritedTiming(BC250_DEVICE* d)
{
    (void)d;
    timingCalls++;
    if (!NT_SUCCESS(timingStatus)) GuardStartDetail(d, L"timing 0x%08X post %ux%u otg0 ctl %08X", timingStatus, 800u, 600u, 0u);
    else if (inheritedGateDetail)
        GuardStartDetail(d, L"inherited source 2720x1481 pitch 10880 target 2720x1481 total 3000x1500 pixel 483326400"
                         L" support 00000000 pipe C00000BB valid 007FFFFF gate 14 tiling word 00000080");
    return timingStatus;
}
static void NoteInterruptResource(BC250_DEVICE* d) { (void)d; }
static void MmioStart(BC250_DEVICE* d)
{ d->Mmio = mmioAvailable ? d : NULL; d->MmioLength = mmioAvailable ? 0x80000ul : 0ul; StartEvent(EVENT_MMIO); }
static void MmioStop(BC250_DEVICE* d) { d->Mmio = NULL; d->MmioLength = 0ul; mmioStops++; }
static NTSTATUS DcnSetVisibility(BC250_DEVICE* d, BOOLEAN visible)
{
    NTSTATUS status = blankStatus[blankCalls ? 1 : 0];
    if (!blankCalls) firstSoftwareVisible = d->SourceVisible;
    blankCalls++;
    if (!d->StartVisibilityPending) blankWithoutHold++;
    StartEvent(EVENT_BLANK);
    if (d->Mmio == NULL || !d->DcnWriteEnabled) return STATUS_DEVICE_NOT_READY;
    if (NT_SUCCESS(status) || blankChangesBeforeError) hardwareVisible = visible;
    return status;
}
static NTSTATUS DcnBeginStartVisibility(BC250_DEVICE* d, BOOLEAN* touched)
{
    NTSTATUS status;
    admissionCalls++; *touched = FALSE;
    firstSoftwareVisible = d->SourceVisible;
    if (d->Mmio == NULL || !d->DcnWriteEnabled) return STATUS_DEVICE_NOT_READY;
    if (!NT_SUCCESS(admissionStatus)) return admissionStatus;
    status = DcnSetVisibility(d, FALSE);
    *touched = NT_SUCCESS(status) || blankChangesBeforeError;
    return status;
}
static void HwmonStart(BC250_DEVICE* d) { (void)d; }
static NTSTATUS SmuOwnerStart(void* s, void* mmio) { (void)s; (void)mmio; smuStartCalls++; return smuStatus; }
/* VramStart behind its gate: closed unless a case opens it. vram_geometry_test.c runs the real range check
 * (VramFirmwareRangeBelowTop); here it answers what a case sets, and the start shows what it does with the answer. */
#define BC250_VRAM_TOP_RESERVED 0x2000000ull
#define STATUS_CONFLICTING_ADDRESSES (-14L)
static BOOLEAN vramOpen;
static unsigned rangeCalls;
static unsigned long long rangeTop;
static unsigned long long vramTopOverride;
static NTSTATUS rangeStatus;
static void VramStart(BC250_DEVICE* d)
{ d->VramEnabled = vramOpen; d->VramLength = vramOpen ? 431ull << 20 : 0; d->VramTopReserved = vramOpen ? vramTopOverride : 0; }
static NTSTATUS VramFirmwareRangeBelowTop(const BC250_DEVICE* d, unsigned long long top)
{ (void)d; rangeCalls++; rangeTop = top; StartEvent(EVENT_RANGE); return rangeStatus; }
// The VBIOS capture around HardwareInfoWrite (BD-245): the fixture has no firmware, so the capture fails and the
// start takes the no-VBIOS path. Only the fields that StartDevice reads are modelled.
typedef enum { BC250_ATOM_OK, BC250_ATOM_ARGUMENT, BC250_ATOM_IO } BC250_ATOM_STATUS;
typedef struct { struct { const UCHAR* Bytes; ULONG Length; } Image; } BC250_ATOM_FIRMWARE;
static NTSTATUS AtomFirmwareCapture(BC250_DEVICE* d, BC250_ATOM_FIRMWARE* f, BC250_ATOM_STATUS* why)
{ (void)d; (void)f; *why = BC250_ATOM_IO; return STATUS_UNSUCCESSFUL; }
static void AtomFirmwareRelease(BC250_ATOM_FIRMWARE* f) { (void)f; }
static void HardwareInfoWrite(BC250_DEVICE* d, const UCHAR* bytes, ULONG length)
{ (void)d; (void)bytes; (void)length; }
static void GartStart(BC250_DEVICE* d) { (void)d; }
static void PspStart(BC250_DEVICE* d) { (void)d; }
static void GpuMemStart(BC250_DEVICE* d) { (void)d; }
static void GfxStart(BC250_DEVICE* d) { (void)d; }
static void IhStart(BC250_DEVICE* d) { (void)d; }
/* The admission of the start (start_admission_test.c and inventory_test.c run the real functions): the resources that
   Windows gave, then the function itself, then its hardware blocks. Each of them ends the start before the registers
   are mapped for the driver. */
static NTSTATUS resourceStatus, identityStatus, inventoryStatus;
static unsigned informationCalls, resourceCalls, identityCalls, earlyResources, earlyIdentity, mmioAtIdentity;
static unsigned inventoryCalls, earlyInventory, mmioAtInventory;
static NTSTATUS MmioCheckResources(const BC250_DEVICE* d)
{ (void)d; resourceCalls++; if (!informationCalls || identityCalls) earlyResources++; return resourceStatus; }
static NTSTATUS PnpReadIdentity(BC250_DEVICE* d)
{
    identityCalls++;
    if (!resourceCalls) earlyIdentity++;
    if (d->Mmio != NULL || EventSeen(EVENT_MMIO)) mmioAtIdentity++;
    return identityStatus;
}
static NTSTATUS InventoryAdmit(BC250_DEVICE* d)
{
    inventoryCalls++;
    if (!identityCalls) earlyInventory++;
    if (d->Mmio != NULL || EventSeen(EVENT_MMIO)) mmioAtInventory++;
    return inventoryStatus;
}
// WddmStart and GpuStartupInitialize name sub-steps of their own; here one stands in for the phase that failed.
static PCWSTR wddmSubStep;
static NTSTATUS WddmStart(BC250_DEVICE* d)
{
    gpuCalls++; visibleAtGpu = hardwareVisible; StartEvent(EVENT_GPU);
    if (wddmSubStep) GuardStartSubStep(d, wddmSubStep);
    return wddmStatus;
}
static void ModesetStart(BC250_DEVICE* d) { (void)d; modesetCalls++; }
static void HdmiLinkStartAudio(BC250_DEVICE* d, BOOLEAN resume) { (void)d; (void)resume; audioCalls++; }
static BOOLEAN GfxStartupResources(BC250_DEVICE* d, BOOLEAN live) { (void)d; (void)live; return TRUE; }
static void HangDetectorStart(BC250_DEVICE* d) { (void)d; }
static void FanStart(BC250_DEVICE* d) { (void)d; }
static void SmuMetricsStart(BC250_DEVICE* d) { (void)d; }
static void OcTierStart(BC250_DEVICE* d) { (void)d; }
static void DpmStart(BC250_DEVICE* d) { (void)d; }
static void CpuStart(BC250_DEVICE* d) { (void)d; }
static void ExAcquireFastMutex(int* m) { if (*m != 0) abort(); *m = 1; }
static void ExReleaseFastMutex(int* m) { if (*m != 1) abort(); *m = 0; }
static void KeEnterCriticalRegion(void) {}
static void KeLeaveCriticalRegion(void) {}
static void ExAcquirePushLockExclusive(int* l) { if (*l != 0) abort(); *l = 1; }
static void ExReleasePushLockExclusive(int* l) { if (*l != 1) abort(); *l = 0; }
static void GfxAccessClose(BC250_DEVICE* d) { (void)d; }
static void GpuMemStop(BC250_DEVICE* d, BOOLEAN quiet) { (void)d; (void)quiet; }
static void GpuMemBeginSequence(BC250_DEVICE* d, void* a, ULONG b) { (void)d; (void)a; (void)b; }
static void GfxTraceRlcState(BC250_DEVICE* d, const char* tag) { (void)d; (void)tag; }
static NTSTATUS PspSessionAcquire(BC250_DEVICE* d, ULONG t) { (void)d; (void)t; return STATUS_SUCCESS; }
static void PspSessionRelease(BC250_DEVICE* d) { (void)d; }
struct amdgpu_device { void* backend; };
typedef struct { ULONG WriteCount; NTSTATUS Fault; } FAKE_SEQ;
typedef struct { BOOLEAN SetUp, Enabled; FAKE_SEQ Sequence; } BC250_IH;
typedef struct { ULONG StagesDone; BOOLEAN SetUp; FAKE_SEQ Sequence; } BC250_GFX;
typedef struct { BOOLEAN RingUp, TmrUp; FAKE_SEQ Sequence; void* Pages; void* Retained; } BC250_PSP;
typedef struct { BOOLEAN Enabled; struct amdgpu_device Adev; FAKE_SEQ Sequence; void* DummyPage; } BC250_GART;
#define BC250_PSP_PAGES_LENGTH 4096u
#define BC250_PSP_TAG 1u
#define BC250_GFX_TAG 2u
#define BC250_GART_TAG 3u
static NTSTATUS GartDevice(BC250_DEVICE* d, struct amdgpu_device** adev, BOOLEAN* en) { (void)d; *adev = NULL; *en = FALSE; return STATUS_UNSUCCESSFUL; }
static void SequenceBegin(FAKE_SEQ* s, BC250_DEVICE* d, BOOLEAN w, void* a, ULONG b) { (void)s; (void)d; (void)w; (void)a; (void)b; }
static BOOLEAN Fini(BC250_DEVICE* d, BC250_IH* ih, struct amdgpu_device* a) { (void)d; (void)ih; (void)a; return FALSE; }
static NTSTATUS IhCloseInterruptAdmission(BC250_DEVICE* d, BC250_IH* ih) { (void)d; (void)ih; return STATUS_SUCCESS; }
static BOOLEAN HaltForMappingRetirement(BC250_DEVICE* d, BC250_GFX* g, struct amdgpu_device* a, long* u) { (void)d; (void)g; (void)a; *u = 0; return FALSE; }
static void ReleaseStoppedStorage(BC250_DEVICE* d, BC250_GFX* g, struct amdgpu_device* a, BOOLEAN f, ULONG p) { (void)d; (void)g; (void)a; (void)f; (void)p; }
static void Unload(BC250_PSP* p, long* r) { (void)p; *r = 0; }
static void MmUnmapIoSpace(void* p, SIZE_T n) { (void)p; (void)n; }
static void PspReleaseFirmware(void* p) { (void)p; }
static void bc250_gmc_gart_disable(struct amdgpu_device* a) { (void)a; }
static NTSTATUS WriteSnapshotBack(BC250_GART* g) { (void)g; return STATUS_SUCCESS; }
static void MmFreeContiguousMemory(void* p) { (void)p; }
#include "stop_quiet_actual.inc"
static unsigned stops;
#include "stop_visibility_actual.inc"
// The real teardown logs through its own subsystems: the ring grows while it runs, which is why the record marks
// the failure point before the cleanup rather than taking the newest lines when it writes.
static NTSTATUS Bc250StopDevice(PVOID context)
{
    BC250_DEVICE* d = (BC250_DEVICE*)context;
    (void)StartTestStopPrelude(context);
    if (LoggedTimes("start: failing step status ")) originalCauseAtStop++;
    if (d->StartVisibilityPending) pendingAtStop++;
    d->PostDisplayStopAttempted = restoreAttempt && (blankCalls != 0 || forceRestoreAttempt);
    d->PostDisplayStopStatus = restoreStatus;
    restoreWithMmio = d->Mmio != NULL;
    if (d->PostDisplayStopAttempted && NT_SUCCESS(restoreStatus)) hardwareVisible = TRUE;
    IhStop(d);
    GfxPrepareStop(d);
    PspStop(d);
    GartPrepareStop(d);
    GfxStop(d);
    GartStop(d);
    d->StopDone = TRUE;
    stops++; ringTotal += ringGrowOnStop; Trace("stop"); StartEvent(EVENT_STOP);
    return STATUS_SUCCESS;
}

#include "pnp_actual.inc"

static unsigned checks, failures;
#define CHECK(x) do{checks++;if(!(x)){failures++;printf("FAIL %u: %s\n",__LINE__,#x);}}while(0)

static NTSTATUS GetDeviceInfo(void* h, ULONG* info) { (void)h; (void)info; informationCalls++; return STATUS_SUCCESS; }
static NTSTATUS GetDeviceInfoFails(void* h, ULONG* info) { (void)h; (void)info; informationCalls++; return STATUS_ACCESS_DENIED; }
static NTSTATUS AcquirePost(void* h, FAKE_POST* p)
{
    (void)h;
    postAcquireCalls++;
    p->Width = 1920; p->Height = 1080; p->Pitch = 7680; p->ColorFormat = 1; p->TargetId = 1;
    p->PhysicAddress.QuadPart = 0x10000000;
    return STATUS_SUCCESS;
}
static NTSTATUS AcquirePostFails(void* h, FAKE_POST* p) { (void)h; postAcquireCalls++; memset(p, 0, sizeof(*p)); return STATUS_DEVICE_NOT_READY; }
static NTSTATUS AcquirePostEmpty(void* h, FAKE_POST* p) { (void)h; postAcquireCalls++; memset(p, 0, sizeof(*p)); return STATUS_SUCCESS; }
// BD-341: partial answers. Each has one zero field of a display that cannot be scanned out, or a failure status with
// a geometry left in the buffer; none of it may survive into Post.
static NTSTATUS AcquirePostNoPitch(void* h, FAKE_POST* p) { NTSTATUS s = AcquirePost(h, p); p->Pitch = 0; return s; }
static NTSTATUS AcquirePostNoAddress(void* h, FAKE_POST* p) { NTSTATUS s = AcquirePost(h, p); p->PhysicAddress.QuadPart = 0; return s; }
static NTSTATUS AcquirePostNoHeight(void* h, FAKE_POST* p) { NTSTATUS s = AcquirePost(h, p); p->Height = 0; return s; }
static NTSTATUS AcquirePostFailsFilled(void* h, FAKE_POST* p) { (void)AcquirePost(h, p); return STATUS_UNSUCCESSFUL; }

static BC250_DEVICE dev;
static FAKE_IF iface;
static ULONG startInfo;
static ULONG outputSources, outputChildren;

static void Reset(void)
{
    guardCounts = 0;
    memset(vals, 0, sizeof(vals));
    memset(&dev, 0, sizeof(dev));
    dev.DisplayReservationEnd=1;dev.RuntimeFramebufferLength=1;
    dev.RuntimePostValid=dev.RuntimeDisplayChanged=1;
    dev.DcnWriteEnabled = TRUE;
    memset(&iface, 0, sizeof(iface));
    trace[0] = 0; logCount = 0; lastStage = 0; durable = 0; earlierImageUnconfirmed = FALSE;
    opens = creates = closes = flushes = writeOps = stops = readyCalls = 0;
    failAt = 0; openStatus = createStatus = writeStatus = flushStatus = STATUS_SUCCESS;
    fbStatus = wddmStatus = timingStatus = smuStatus = guardStatus = connectorStartStatus = STATUS_SUCCESS;
    startEventCount = blankCalls = logoCalls = gpuCalls = pendingAtStop = blankWithoutHold = 0;
    originalCauseAtStop = 0;
    admissionCalls = mmioStops = 0;
    cursorPrepares = cursorStops = cursorBufferSeen = 0;
    fbMaps = fbSampleCalls = timingCalls = modesetCalls = audioCalls = coldPipeLogs = postAcquireCalls = bridgeStarts = 0;
    childBegins = rangeCalls = 0; rangeTop = 0; rangeStatus = STATUS_SUCCESS; vramOpen = FALSE;
    outputCalls = readyAtOutput = 0; outputDisplayStart = 99; outputConnected = childConnected = FALSE;
    blankStatus[0] = blankStatus[1] = restoreStatus = STATUS_SUCCESS;
    admissionStatus = resourceStatus = identityStatus = inventoryStatus = STATUS_SUCCESS;
    informationCalls = resourceCalls = identityCalls = earlyResources = earlyIdentity = mmioAtIdentity = 0;
    inventoryCalls = earlyInventory = mmioAtInventory = 0;
    mmioAvailable = hardwareVisible = restoreAttempt = TRUE;
    connectorUnblanks = blankChangesBeforeError = restoreWithMmio = FALSE;
    forceRestoreAttempt = FALSE;
    visibleAtLogo = visibleAtGpu = visibleAtReady = firstSoftwareVisible = FALSE;
    connectorRefusalKeeps = 0; inheritedGateDetail = 0;
    unconfirmed = 1; keepLog = 0; enableNativeSmu = 0; poolRefused = 0;
    ringTotal = 12; ringLongLines = 0; ringEmptyAt = -1; ringGrowOnStop = 0;
    wddmSubStep = NULL; g_Irql = PASSIVE_LEVEL;
    stateReady = 1;
    ownerIdentity = &ownedPdo;
    ownerExtraCount = 0;
    memset(ownerExtra, 0, sizeof(ownerExtra));
    dev.PhysicalDeviceObject = &ownedPdo;
    dev.PciId = 0x13FE1002ul;
    dev.Profile = &fakeDisplayProfile;
    (void)Bc250Wddm29IommuInit(&dev.Iommu, Bc250DeviceProfileDmaAddressBits(dev.Profile));
    dev.IommuExclusiveBlocking = 0;
    iface.Size = (ULONG)sizeof(iface);
    iface.DeviceHandle = &iface;
    iface.DxgkCbGetDeviceInformation = GetDeviceInfo;
    iface.DxgkCbAcquirePostDisplayOwnership = AcquirePost;
    GuardStartStep(&dev, NULL);
}
static NTSTATUS Start(void)
{
    outputSources = outputChildren = 99;
    return Bc250StartDevice(&dev, &startInfo, &iface, &outputSources, &outputChildren);
}
// The lines of the Log value, as a reader walks a REG_MULTI_SZ.
static ULONG LogLines(SIZE_T* widest)
{
    int i = Find(2, L"Log");
    PCWSTR p;
    ULONG n = 0;
    if (widest) *widest = 0;
    if (i < 0 || vals[i].type != REG_MULTI_SZ) return 0;
    p = (PCWSTR)vals[i].data;
    while (*p) { SIZE_T len = wcslen(p); if (widest && len > *widest) *widest = len; n++; p += len + 1; }
    return n;
}
// The n-th line of the Log value, counted from the oldest, or NULL when there are fewer than that.
static PCWSTR LogLineAt(ULONG n)
{
    int i = Find(2, L"Log");
    PCWSTR p;
    if (i < 0 || vals[i].type != REG_MULTI_SZ) return NULL;
    p = (PCWSTR)vals[i].data;
    while (*p && n) { p += wcslen(p) + 1; n--; }
    return *p ? p : NULL;
}
static int RecordIs(PCWSTR result, PCWSTR step, PCWSTR sub, ULONG status, ULONG stage)
{
    ULONG v;
    PCWSTR s;
    if ((s = Str(L"Result")) == NULL || wcscmp(s, result)) return 0;
    if ((s = Str(L"Step")) == NULL || wcscmp(s, step)) return 0;
    if ((s = Str(L"SubStep")) == NULL || wcscmp(s, sub)) return 0;
    if (!Dword(L"Status", &v) || v != status) return 0;
    if (!Dword(L"Stage", &v) || v != stage) return 0;
    if (!Dword(L"Version", &v) || v != BC250_KMD_VERSION) return 0;
    if ((s = Str(L"TimeUtc")) == NULL || wcscmp(s, L"2026-10-11T12:34:56.789Z")) return 0;
    // The same record in memory (GuardStartRecordView, which DxgkDdiCollectDiagnosticInfo reads): the same result,
    // step, sub-step, status and display start as the registry record.
    {
        BC250_START_RECORD_VIEW view;
        char word[16];
        GuardStartRecordView(dev.PhysicalDeviceObject, &view);
        Narrow(result, word, sizeof(word));
        if (strcmp(Bc250StartResultName(view.Result), word)) return 0;
        if (view.Step ? wcscmp(view.Step, step) != 0 : wcscmp(step, L"-") != 0) return 0;
        if (view.SubStep ? wcscmp(view.SubStep, sub) != 0 : wcscmp(sub, L"-") != 0) return 0;
        if ((ULONG)view.Status != status) return 0;
        if (!Dword(L"DisplayStart", &v) || v != view.DisplayStart) return 0;
    }
    return 1;
}

// A reader beside the AddDevice record's writer (the exchange hook): at every exchange, the record of a device
// object is either absent or the whole newest record, never the values of one record with the identity of another.
static int hookPdoA, hookPdoB;
static unsigned hookReads, hookMixed;
static void AddRecordReader(void)
{
    BC250_ADD_RECORD_VIEW a, b;
    GuardAddRecordView(&hookPdoA, &a);
    GuardAddRecordView(&hookPdoB, &b);
    hookReads++;
    if (a.Result != BC250_ADD_RESULT_NONE &&
        !(a.Result == BC250_ADD_RESULT_REFUSED && a.Status == STATUS_INSUFFICIENT_RESOURCES && a.Step &&
          !wcscmp(a.Step, L"ExAllocatePool2"))) hookMixed++;
    if (b.Result != BC250_ADD_RESULT_NONE) hookMixed++;    // B's record is being replaced: absent, never a mix
}

/* Lock-free seqlock concurrency reader for g_StartMirror: invoked at every InterlockedIncrement (odd/even)
 * during in-place FAILED -> STARTED transition and release. At odd Seq the reader must return NONE (never a
 * torn mix); at even Seq it must return either the complete old FAILED state, the complete new STARTED state,
 * or NONE (after release). */
static void* seqHookPdo;
static unsigned seqHookReads, seqHookOddNone, seqHookComplete, seqHookTorn;
static void StartMirrorSeqlockReader(void)
{
    BC250_START_RECORD_VIEW v;
    GuardStartRecordView(seqHookPdo, &v);
    seqHookReads++;
    if (v.Result == BC250_START_RESULT_NONE && v.Status == 0 && v.Step == NULL && v.SubStep == NULL) {
        seqHookOddNone++;
    } else if (v.Result == BC250_START_RESULT_STARTED && v.Status == STATUS_SUCCESS &&
               v.Step == NULL && v.SubStep == NULL) {
        seqHookComplete++;
    } else if (v.Result == BC250_START_RESULT_FAILED && v.Status == STATUS_ACCESS_DENIED &&
               v.Step != NULL && !wcscmp(v.Step, L"WddmStart") &&
               v.SubStep != NULL && !wcscmp(v.SubStep, L"gfx-initialize")) {
        seqHookComplete++;
    } else {
        seqHookTorn++;
    }
}

int main(void)
{
    // StartDevice must return with each source invisible. The inherited output
    // is visible here and SourceVisible initially says FALSE: trusting that
    // cache would let startup drawing reach the screen before the OS permits it.
    {
        unsigned full;
        for (full = 0; full < 2; ++full) {
            Reset(); dev.FullWddm = (BOOLEAN)full;
            CHECK(hardwareVisible && !dev.SourceVisible);
            CHECK(Start() == STATUS_SUCCESS);
            CHECK(admissionCalls == 1 && blankCalls == 2 && blankWithoutHold == 0);
            CHECK(!hardwareVisible && !dev.SourceVisible && dev.StartVisibilityPending == 1);
            CHECK(!firstSoftwareVisible && !visibleAtLogo && !visibleAtGpu && !visibleAtReady);
            CHECK(EventBefore(EVENT_MMIO, EVENT_BLANK) && EventBefore(EVENT_BLANK, EVENT_LOGO));
            CHECK(EventBefore(EVENT_BLANK, EVENT_GPU) && EventBefore(EVENT_CONNECTOR, EVENT_READY));
            CHECK(logoCalls == 1 && gpuCalls == 1 && readyCalls == 1 && stops == 0);
            CHECK(cursorPrepares == 1 && cursorBufferSeen && cursorBufferSeen == connectorPrepares);
            CHECK(outputSources == 1 && outputChildren == 1);
        }
    }
    // Reusing a device context must clear the previous OS visibility request.
    Reset(); dev.SourceVisible = TRUE;
    CHECK(Start() == STATUS_SUCCESS);
    CHECK(!firstSoftwareVisible && !dev.SourceVisible && dev.StartVisibilityPending == 1);

    // A startup callback can change the hardware after the initial blank. Both
    // connector success and the static-inherited fallback need final readback
    // before health readiness and success are published.
    {
        unsigned fallback;
        for (fallback = 0; fallback < 2; ++fallback) {
            Reset(); connectorUnblanks = TRUE;
            if (fallback) { connectorStartStatus = STATUS_DEVICE_NOT_READY; connectorRefusalKeeps = 1; }
            CHECK(Start() == STATUS_SUCCESS);
            CHECK(blankCalls == 2 && !hardwareVisible && !visibleAtReady);
            CHECK(startEventCount >= 3 && startEvents[startEventCount - 3] == EVENT_CONNECTOR &&
                  startEvents[startEventCount - 2] == EVENT_BLANK &&
                  startEvents[startEventCount - 1] == EVENT_READY);
            CHECK(dev.StartVisibilityPending == 1 && outputSources == 1 && outputChildren == 1);
        }
    }
    // A missing MMIO mapping, a closed write gate, or a failed initial blank
    // cannot be treated as a successful start. No boot-logo or GPU work runs.
    {
        unsigned mode;
        for (mode = 0; mode < 3; ++mode) {
            NTSTATUS expected = mode == 2 ? STATUS_ACCESS_DENIED : STATUS_DEVICE_NOT_READY;
            Reset();
            if (mode == 0) mmioAvailable = FALSE;
            if (mode == 1) dev.DcnWriteEnabled = FALSE;
            if (mode == 2) { blankStatus[0] = expected; blankChangesBeforeError = TRUE; }
            CHECK(Start() == expected);
            CHECK(RecordIs(L"failed", L"StartDisplayBlank", L"-", (ULONG)expected, StageStartFailed));
            CHECK(admissionCalls == 1 && blankCalls == (mode == 2 ? 1u : 0u) &&
                  logoCalls == 0 && gpuCalls == 0 && readyCalls == 0);
            CHECK(mmioStops == (mode == 2 ? 0u : 1u));
            CHECK(stops == 1 && pendingAtStop == 0 && dev.StartVisibilityPending == 0);
            CHECK(outputSources == 0 && outputChildren == 0);
        }
    }
    // Read-only admission refuses inactive or unsupported pipes and unreadable
    // state. No hardware blank was attempted. Detach MMIO before common cleanup
    // so stop cannot write into an output that this start never owned.
    {
        NTSTATUS refused[] = { STATUS_DEVICE_NOT_READY, STATUS_NOT_SUPPORTED, STATUS_ACCESS_DENIED };
        unsigned i;
        for (i = 0; i < RTL_NUMBER_OF(refused); ++i) {
            Reset(); admissionStatus = refused[i]; restoreStatus = STATUS_DEVICE_HARDWARE_ERROR;
            forceRestoreAttempt = TRUE;
            CHECK(Start() == refused[i]);
            CHECK(RecordIs(L"failed", L"StartDisplayBlank", L"-", (ULONG)refused[i], StageStartFailed));
            CHECK(admissionCalls == 1 && blankCalls == 0 && logoCalls == 0 && gpuCalls == 0 && readyCalls == 0);
            CHECK(mmioStops == 1 && !restoreWithMmio && dev.Mmio == NULL);
            CHECK(dev.PostDisplayStopAttempted && dev.PostDisplayStopStatus == STATUS_DEVICE_HARDWARE_ERROR);
            CHECK(dev.StartVisibilityPending == 0 && pendingAtStop == 0 && outputSources == 0 && outputChildren == 0);
        }
    }
    // An admitted pipe can refuse its first write without touching hardware.
    // That is also an ordinary start refusal, even if cleanup reports failure.
    Reset(); blankStatus[0] = STATUS_ACCESS_DENIED; restoreStatus = STATUS_DEVICE_HARDWARE_ERROR;
    CHECK(Start() == STATUS_ACCESS_DENIED);
    CHECK(blankCalls == 1 && mmioStops == 1 && !restoreWithMmio && dev.Mmio == NULL);
    // The last blank can fail even though the first one succeeded. It must not
    // publish source/child counts or health readiness, and must restore with
    // MMIO still mapped after releasing the startup-only visibility hold.
    Reset(); connectorUnblanks = TRUE; blankStatus[1] = STATUS_DEVICE_HARDWARE_ERROR;
    CHECK(Start() == STATUS_DEVICE_HARDWARE_ERROR);
    CHECK(RecordIs(L"failed", L"StartDisplayBlankConfirm", L"-",
                   (ULONG)STATUS_DEVICE_HARDWARE_ERROR, StageStartFailed));
    CHECK(blankCalls == 2 && readyCalls == 0 && stops == 1 && restoreWithMmio);
    CHECK(pendingAtStop == 0 && dev.StartVisibilityPending == 0);
    CHECK(outputSources == 0 && outputChildren == 0);

    // Failure after the initial blank uses the common cleanup while BAR5 still
    // exists. In particular, an SMU refusal must not unmap it before restoring
    // the output. Check the other exits that used to stop the device early too.
    {
        unsigned step;
        for (step = 0; step < 4; ++step) {
            Reset();
            if (step == 0) { enableNativeSmu = 1; smuStatus = STATUS_ACCESS_DENIED; }
            if (step == 1) wddmStatus = STATUS_ACCESS_DENIED;
            if (step == 2) timingStatus = STATUS_ACCESS_DENIED;
            if (step == 3) connectorStartStatus = STATUS_ACCESS_DENIED;
            CHECK(Start() == STATUS_ACCESS_DENIED);
            CHECK(blankCalls == 1 && stops >= 1 && restoreWithMmio && hardwareVisible);
            CHECK(originalCauseAtStop == 1);
            CHECK(pendingAtStop == 0 && dev.StartVisibilityPending == 0 && readyCalls == 0);
            CHECK(outputSources == 0 && outputChildren == 0);
        }
    }
    // If rollback cannot restore a changed display, the caller needs the stale
    // modeset status. The start record retains the original failing step and
    // reports the status that the caller receives; the kept log has the cause.
    Reset(); connectorStartStatus = STATUS_ACCESS_DENIED; restoreStatus = STATUS_DEVICE_HARDWARE_ERROR;
    CHECK(Start() == STATUS_GRAPHICS_STALE_MODESET);
    CHECK(RecordIs(L"failed", L"ConnectorStart", L"-", (ULONG)STATUS_GRAPHICS_STALE_MODESET, StageStartFailed));
    CHECK(originalCauseAtStop == 1 &&
          LoggedTimes("start: failing step status 0xFFFFFFFF before display handoff") == 1);
    CHECK(dev.PostDisplayStopAttempted && dev.PostDisplayStopStatus == STATUS_DEVICE_HARDWARE_ERROR);
    CHECK(pendingAtStop == 0 && dev.StartVisibilityPending == 0 && outputSources == 0 && outputChildren == 0);
    // A partial initial blank has the same rollback requirement.
    Reset(); blankStatus[0] = STATUS_ACCESS_DENIED; blankChangesBeforeError = TRUE;
    restoreStatus = STATUS_DEVICE_HARDWARE_ERROR;
    CHECK(Start() == STATUS_GRAPHICS_STALE_MODESET);
    CHECK(RecordIs(L"failed", L"StartDisplayBlank", L"-", (ULONG)STATUS_GRAPHICS_STALE_MODESET, StageStartFailed));
    CHECK(!hardwareVisible && dev.StartVisibilityPending == 0 && pendingAtStop == 0);
    CHECK(mmioStops == 0 && restoreWithMmio);
    // Without an attempted restore, an unrelated stale saved status is not
    // enough to change the caller's failure classification.
    Reset(); connectorStartStatus = STATUS_ACCESS_DENIED; restoreAttempt = FALSE;
    restoreStatus = STATUS_DEVICE_HARDWARE_ERROR;
    CHECK(Start() == STATUS_ACCESS_DENIED && !dev.PostDisplayStopAttempted);
    Reset(); fbStatus = STATUS_ACCESS_DENIED; restoreStatus = STATUS_DEVICE_HARDWARE_ERROR;
    CHECK(Start() == STATUS_ACCESS_DENIED && blankCalls == 0 && !dev.PostDisplayStopAttempted);
    // A blank refusal without MMIO ownership does not make a stale stop-status
    // field a display transition owned by this start.
    Reset(); mmioAvailable = FALSE; restoreStatus = STATUS_DEVICE_HARDWARE_ERROR;
    CHECK(Start() == STATUS_DEVICE_NOT_READY);
    CHECK(dev.StartVisibilityPending == 0 && outputSources == 0 && outputChildren == 0);
    Reset(); dev.DcnWriteEnabled = FALSE; restoreStatus = STATUS_DEVICE_HARDWARE_ERROR;
    CHECK(Start() == STATUS_DEVICE_NOT_READY);
    CHECK(dev.StartVisibilityPending == 0 && outputSources == 0 && outputChildren == 0);

    // ---- requirement 1: every failing step names itself, with no gate ----------------------------------------
    // The step table of Bc250StartDevice: what makes it fail, and the step the record must name.
    {
        struct { const char* what; PCWSTR step; ULONG status; } table[] = {
            {"device information", L"DxgkCbGetDeviceInformation", (ULONG)STATUS_ACCESS_DENIED},
            {"framebuffer map", L"DisplayMapFramebuffer", (ULONG)STATUS_ACCESS_DENIED},
            {"native SMU owner", L"SmuOwnerStart", (ULONG)STATUS_ACCESS_DENIED},
            {"WDDM start", L"WddmStart", (ULONG)STATUS_DEVICE_NOT_READY},
            {"inherited timing", L"DisplayPrepareInheritedTiming", (ULONG)STATUS_UNSUCCESSFUL},
            {"connector admission", L"ConnectorStart", (ULONG)STATUS_DEVICE_NOT_READY},
            {"another function", L"DeviceIdentity", (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR},
            {"other resources", L"DeviceResources", (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR},
            {"other hardware blocks", L"DeviceInventory", (ULONG)STATUS_NOT_SUPPORTED},
        };
        unsigned i;
        for (i = 0; i < RTL_NUMBER_OF(table); i++) {
            Reset();
            if (i == 0) iface.DxgkCbGetDeviceInformation = GetDeviceInfoFails;
            if (i == 1) fbStatus = STATUS_ACCESS_DENIED;
            if (i == 2) { enableNativeSmu = 1; dev.Mmio = &dev; smuStatus = STATUS_ACCESS_DENIED; }
            if (i == 3) wddmStatus = STATUS_DEVICE_NOT_READY;
            if (i == 4) timingStatus = STATUS_UNSUCCESSFUL;
            if (i == 5) connectorStartStatus = STATUS_DEVICE_NOT_READY;
            if (i == 6) identityStatus = STATUS_DEVICE_CONFIGURATION_ERROR;
            if (i == 7) resourceStatus = STATUS_DEVICE_CONFIGURATION_ERROR;
            if (i == 8) inventoryStatus = STATUS_NOT_SUPPORTED;
            CHECK((ULONG)Start() == table[i].status);
            // KeepLog is 0, the release value: the record is written all the same. That is the defect.
            CHECK(RecordIs(L"failed", table[i].step, L"-", table[i].status, StageStartFailed));
            CHECK(durable == 1);
            CHECK(readyCalls == 0);
            CHECK(outputSources == 0 && outputChildren == 0 && dev.StartVisibilityPending == 0);
            CHECK(LogLines(NULL) == 12);
            if (failures) { printf("  (step case: %s)\n", table[i].what); break; }
        }
    }
    // ---- ADR 0022: the resources, the function or its blocks are not the admitted ones --------------------------
    // Windows describes the resources, the driver checks them, only then it reads the function, and last it compares the
    // hardware blocks: each one time for each start and before the registers are mapped for the driver. A refusal ends
    // the start there: no later step of the admission runs, BAR5 is not mapped for the driver, no block started, no
    // display was asked for, and the stop of this start finds no mapping.
    Reset();
    CHECK(Start() == STATUS_SUCCESS && informationCalls == 1 && resourceCalls == 1 && identityCalls == 1 && inventoryCalls == 1);
    CHECK(earlyResources == 0 && earlyIdentity == 0 && mmioAtIdentity == 0 && EventSeen(EVENT_MMIO));
    CHECK(earlyInventory == 0 && mmioAtInventory == 0);
    Reset(); iface.DxgkCbGetDeviceInformation = GetDeviceInfoFails;
    CHECK(Start() == STATUS_ACCESS_DENIED && resourceCalls == 0 && identityCalls == 0 && inventoryCalls == 0 && !EventSeen(EVENT_MMIO));
    {
        struct { NTSTATUS Resources, Identity, Inventory; } refused[] = {
            { STATUS_SUCCESS, STATUS_DEVICE_CONFIGURATION_ERROR, STATUS_SUCCESS },
            { STATUS_SUCCESS, STATUS_ACCESS_DENIED, STATUS_NOT_SUPPORTED },
            { STATUS_DEVICE_CONFIGURATION_ERROR, STATUS_SUCCESS, STATUS_SUCCESS },
            { STATUS_ACCESS_DENIED, STATUS_DEVICE_NOT_READY, STATUS_NOT_SUPPORTED },
            { STATUS_SUCCESS, STATUS_SUCCESS, STATUS_NOT_SUPPORTED },
            { STATUS_SUCCESS, STATUS_SUCCESS, STATUS_REQUEST_ABORTED },
            { STATUS_SUCCESS, STATUS_SUCCESS, STATUS_CANNOT_MAKE },
        };
        unsigned i, starts;
        for (i = 0; i < RTL_NUMBER_OF(refused); i++) {
            const BOOLEAN resources = !NT_SUCCESS(refused[i].Resources), identity = !resources && !NT_SUCCESS(refused[i].Identity);
            Reset(); resourceStatus = refused[i].Resources; identityStatus = refused[i].Identity; starts = connectorStarts;
            inventoryStatus = refused[i].Inventory;
            CHECK(Start() == (resources ? refused[i].Resources : identity ? refused[i].Identity : refused[i].Inventory) && stops == 1);
            CHECK(resourceCalls == 1 && identityCalls == (resources ? 0u : 1u) && inventoryCalls == (resources || identity ? 0u : 1u));
            CHECK(!EventSeen(EVENT_MMIO) && !EventSeen(EVENT_BLANK) && !EventSeen(EVENT_GPU) && !EventSeen(EVENT_LOGO));
            CHECK(dev.Mmio == NULL && !restoreWithMmio && blankCalls == 0 && fbMaps == 0 && gpuCalls == 0);
            CHECK(connectorStarts == starts && readyCalls == 0 && outputCalls == 0);
            if (!resources && !identity) {
                CHECK(RecordIs(L"failed", L"DeviceInventory", L"-", (ULONG)inventoryStatus, StageStartFailed));
                CHECK(!dev.Started && outputSources == 0 && outputChildren == 0);
            }
        }
    }
    // ---- BD-341: no firmware display is not a failed start ------------------------------------------------
    // A firmware that found no monitor at POST hands over no display: a failed acquire, or a geometry with a zero in
    // it. The start completes without any step of the inherited display path: no framebuffer map, no blank of a pipe
    // that is not lit, no inherited timing, mode list or audio, and no final blank. Post holds zeros, the read-only
    // cold pipe line is written, the connector still starts, and Windows gets its source and child.
    {
        NTSTATUS (*answers[])(void*, FAKE_POST*) = { AcquirePostFails, AcquirePostEmpty, AcquirePostNoPitch,
                                                     AcquirePostNoAddress, AcquirePostNoHeight, AcquirePostFailsFilled };
        unsigned i, mmio;
        for (mmio = 0; mmio < 2; mmio++) {
            for (i = 0; i < RTL_NUMBER_OF(answers); i++) {
                unsigned starts;
                ULONG shown = 99;
                Reset(); iface.DxgkCbAcquirePostDisplayOwnership = answers[i]; mmioAvailable = (BOOLEAN)(mmio != 0);
                starts = connectorStarts;
                CHECK(Start() == STATUS_SUCCESS);
                CHECK(RecordIs(L"started", L"-", L"-", 0, StageStartDone));
                CHECK(dev.DisplayStart == BC250_DISPLAY_START_NO_POST);
                CHECK(Dword(L"DisplayStart", &shown) && shown == BC250_DISPLAY_START_NO_POST);
                CHECK(dev.Post.Width == 0 && dev.Post.Height == 0 && dev.Post.Pitch == 0 &&
                      dev.Post.PhysicAddress.QuadPart == 0 && dev.Post.ColorFormat == 0 && dev.Post.TargetId == 0);
                CHECK(fbMaps == 0 && admissionCalls == 0 && blankCalls == 0);
                CHECK(timingCalls == 0 && modesetCalls == 0 && audioCalls == 0);
                CHECK(coldPipeLogs == (mmio ? 1u : 0u));
                /* With BAR5 the read gives the size; without it the size is unknown and the VGA allocation is kept. */
                CHECK(dev.ColdScanoutBytes == (mmio ? COLD_SCANOUT_BYTES : BC250_DISPLAY_START_VGA_ALLOCATION));
                CHECK(connectorStarts == starts + 1 && readyCalls == 1 && stops == 0);
                CHECK(outputSources == 1 && outputChildren == 1 && dev.StartVisibilityPending == 1);
                /* BD-343: the witness learns the start's own display-start state, before its engines are ready. */
                CHECK(outputCalls == 1 && readyAtOutput == 0 && outputDisplayStart == BC250_DISPLAY_START_NO_POST &&
                      !outputConnected);
                CHECK(LoggedTimes("post display: none") == 1 && LoggedTimes("start failed") == 0);
                if (failures) { printf("  (no-display case %u, mmio %u)\n", i, mmio); break; }
            }
        }
        // A start without a display, after it a start with one: the flag is this start's, not the device's.
        Reset(); iface.DxgkCbAcquirePostDisplayOwnership = AcquirePostEmpty;
        CHECK(Start() == STATUS_SUCCESS && dev.DisplayStart == BC250_DISPLAY_START_NO_POST);
        dev.Started = FALSE; dev.StopDone = TRUE;
        iface.DxgkCbAcquirePostDisplayOwnership = AcquirePost; childConnected = TRUE;
        CHECK(Start() == STATUS_SUCCESS && dev.DisplayStart == BC250_DISPLAY_START_INHERITED && dev.Post.Width == 1920);
        CHECK(dev.ColdScanoutBytes == 0 && dev.FirmwarePipesHeld == 0);
        CHECK(outputCalls == 2 && outputDisplayStart == BC250_DISPLAY_START_INHERITED && outputConnected);
        /* A start that fails before it is started tells the witness nothing: no output state, no readiness. */
        Reset(); iface.DxgkCbAcquirePostDisplayOwnership = AcquirePostEmpty; vramOpen = TRUE;
        rangeStatus = STATUS_CONFLICTING_ADDRESSES;
        CHECK(Start() == STATUS_CONFLICTING_ADDRESSES && outputCalls == 0 && readyCalls == 0);
    }
    // ---- BD-341: the cold scan-out reserve against the top of VRAM -----------------------------------------
    // With the VRAM carve-out known, a start without a firmware display asks vram.c whether its cold reserve stays
    // below the reserved tail (the GART, PSP and pool windows). A reserve that reaches into the tail refuses the start
    // in its own step, with a log line, before the GPU and the connector start; it does not pass silently.
    Reset(); iface.DxgkCbAcquirePostDisplayOwnership = AcquirePostEmpty; vramOpen = TRUE;
    CHECK(Start() == STATUS_SUCCESS && dev.DisplayStart == BC250_DISPLAY_START_NO_POST);
    CHECK(RecordIs(L"started", L"-", L"-", 0, StageStartDone));
    CHECK(rangeCalls == 1 && rangeTop == BC250_VRAM_TOP_RESERVED && EventBefore(EVENT_RANGE, EVENT_GPU));
    CHECK(LoggedTimes("vram: cold scan-out reserve") == 0);
    {
        NTSTATUS refused[] = { STATUS_CONFLICTING_ADDRESSES, STATUS_DEVICE_CONFIGURATION_ERROR };
        unsigned i, starts, prepares;
        for (i = 0; i < RTL_NUMBER_OF(refused); i++) {
            Reset(); iface.DxgkCbAcquirePostDisplayOwnership = AcquirePostEmpty; vramOpen = TRUE;
            rangeStatus = refused[i]; starts = connectorStarts; prepares = connectorPrepares;
            CHECK(Start() == refused[i]);
            CHECK(RecordIs(L"failed", L"ColdScanoutReserve", L"-", (ULONG)refused[i], StageStartFailed));
            CHECK(LoggedTimes("vram: cold scan-out reserve 0x7E9000 in the top 0x2000000 of VRAM 0x1AF00000") == 1);
            CHECK(rangeCalls == 1 && gpuCalls == 0 && connectorPrepares == prepares && connectorStarts == starts);
            CHECK(readyCalls == 0 && stops == 1 && outputSources == 0 && outputChildren == 0);
        }
    }
    // The gate closed: no carve-out, no top windows, nothing to check. An inherited display is unchanged: its range
    // is checked where it was before (gart.c, psp.c, gpumem.c), not by a new start step.
    Reset(); iface.DxgkCbAcquirePostDisplayOwnership = AcquirePostEmpty; rangeStatus = STATUS_CONFLICTING_ADDRESSES;
    CHECK(Start() == STATUS_SUCCESS && rangeCalls == 0);
    Reset(); vramOpen = TRUE; rangeStatus = STATUS_CONFLICTING_ADDRESSES;
    CHECK(Start() == STATUS_SUCCESS && dev.DisplayStart == BC250_DISPLAY_START_INHERITED && rangeCalls == 0);
    // ---- BD-341: the child events of a start begin at its top ---------------------------------------------
    // Once per admitted start, before the first step that touches the GPU and before the connector, so that a
    // QueryChildRelations of this start is kept in this start's ring with this start's epoch. Also a start that fails
    // after the guard begins its ring: its stop logs the events of this start, not of the start before it.
    Reset();
    CHECK(Start() == STATUS_SUCCESS && childBegins == 1);
    CHECK(startEventCount > 0 && startEvents[0] == EVENT_CHILD_BEGIN && EventBefore(EVENT_CHILD_BEGIN, EVENT_CONNECTOR));
    Reset(); iface.DxgkCbGetDeviceInformation = GetDeviceInfoFails;
    CHECK(Start() == STATUS_ACCESS_DENIED && childBegins == 1);
    Reset(); guardStatus = STATUS_DEVICE_BUSY;
    CHECK(Start() == STATUS_DEVICE_BUSY && childBegins == 0);
    // A firmware display is unchanged by BD-341: every step of the inherited path runs once, and Post is the answer.
    Reset();
    CHECK(Start() == STATUS_SUCCESS);
    CHECK(dev.DisplayStart == BC250_DISPLAY_START_INHERITED && dev.Post.Width == 1920 && dev.Post.Height == 1080 && dev.Post.Pitch == 7680 &&
          dev.Post.PhysicAddress.QuadPart == 0x10000000);
    CHECK(fbMaps == 1 && admissionCalls == 1 && blankCalls == 2 && coldPipeLogs == 0);
    CHECK(timingCalls == 1 && modesetCalls == 1 && audioCalls == 1);
    CHECK(LoggedTimes("post display: none") == 0 && LoggedTimes("post display 1920x1080 pitch 7680") == 1);
    {
        ULONG shown = 99;
        CHECK(Dword(L"DisplayStart", &shown) && shown == BC250_DISPLAY_START_INHERITED);
        // A start that fails before the POST answer records no display-start state of an earlier start.
        dev.Started = FALSE; dev.StopDone = TRUE; iface.DxgkCbGetDeviceInformation = GetDeviceInfoFails;
        CHECK(Start() == STATUS_ACCESS_DENIED);
        CHECK(Dword(L"DisplayStart", &shown) && shown == BC250_DISPLAY_START_UNKNOWN);
    }
    // ---- BD-169: a connector refusal that keeps a display completes the start ---------------------------
    // ConnectorStart programs no output, so its refusal leaves the firmware's own
    // stream on the wire. The case above is the other half: when nothing can be
    // presented the step still fails and names itself (#38's scaled tuple).
    {
        unsigned starts;
        Reset(); connectorStartStatus = STATUS_DEVICE_NOT_READY; connectorRefusalKeeps = 1;
        starts = connectorStarts;                       // Reset() does not clear this counter
        CHECK(Start() == STATUS_SUCCESS);
        CHECK(RecordIs(L"started", L"-", L"-", 0, StageStartDone));
        CHECK(connectorStarts == starts + 1 && readyCalls == 1 && stops == 0);
    }
    // BD-169: the check that refused the firmware pipe reaches the record of the step that fails. The classifier
    // runs in the display step, which an equal-size pipe passes whatever its verdict; the start then fails in
    // ConnectorStart, and that record is the file a tester sends us. Detail is written once, by the step that
    // measured it, so the later failure must still carry the gate number, its name and the word it read.
    {
        PCWSTR detail;
        Reset(); inheritedGateDetail = 1; connectorStartStatus = STATUS_DEVICE_NOT_READY;
        CHECK((ULONG)Start() == (ULONG)STATUS_DEVICE_NOT_READY);
        CHECK(RecordIs(L"failed", L"ConnectorStart", L"-", (ULONG)STATUS_DEVICE_NOT_READY, StageStartFailed));
        detail = Str(L"Detail");
        CHECK(detail != NULL && wcsstr(detail, L"gate 14 tiling word 00000080") != NULL);
        CHECK(detail != NULL && wcsstr(detail, L"support 00000000") != NULL);
        // A start that keeps the display is not a failure, so no record carries that line as a reason.
        Reset(); inheritedGateDetail = 1; connectorStartStatus = STATUS_DEVICE_NOT_READY; connectorRefusalKeeps = 1;
        CHECK(Start() == STATUS_SUCCESS);
        CHECK(RecordIs(L"started", L"-", L"-", 0, StageStartDone));
        CHECK(Find(2, L"Detail") < 0);
    }

    // The sub-step half: WddmStart and GpuStartupInitialize name the phase inside them.
    Reset(); wddmStatus = STATUS_DEVICE_NOT_READY; wddmSubStep = L"psp-initialize";
    CHECK(Start() == STATUS_DEVICE_NOT_READY);
    CHECK(RecordIs(L"failed", L"WddmStart", L"psp-initialize", (ULONG)STATUS_DEVICE_NOT_READY, StageStartFailed));
    // A later step with no sub-step of its own does not inherit the last one.
    Reset(); wddmSubStep = L"gfx-initialize"; timingStatus = STATUS_UNSUCCESSFUL;
    CHECK(Start() == STATUS_UNSUCCESSFUL);
    CHECK(RecordIs(L"failed", L"DisplayPrepareInheritedTiming", L"-", (ULONG)STATUS_UNSUCCESSFUL, StageStartFailed));
    // GitHub #38: the refusing step's measured values go with the failure as Detail.
    CHECK(Str(L"Detail") != NULL && !wcscmp(Str(L"Detail"), L"timing 0xFFFFFFF6 post 800x600 otg0 ctl 00000000"));

    // The boot-loop guard's refusal says it was the guard, and carries the count.
    Reset(); guardStatus = STATUS_DEVICE_CONFIGURATION_ERROR; unconfirmed = 2;
    CHECK(Start() == STATUS_DEVICE_CONFIGURATION_ERROR);
    CHECK(RecordIs(L"guard", L"BootLoopGuard", L"-", (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR, StageRefusedByGuard));
    CHECK(Find(2, L"Detail") < 0);   // the attempt cleared the previous start's Detail: it never pairs with this one
    { ULONG v = 0; CHECK(Dword(L"UnconfirmedStarts", &v) && v == 2 && v >= BC250_MAX_UNCONFIRMED_STARTS); }
    CHECK(LogLines(NULL) == 12 && durable == 1);

    // A previous stop that was never confirmed refuses the start before the guard, and is a step as well. It fails
    // the start, so it leaves stage 91 like every other failure: a reader of LastStage, and the record's own
    // documented "Stage 91 for a failure", must not miss this one.
    Reset(); dev.GpuStopUnconfirmed = TRUE;
    CHECK(Start() == STATUS_DEVICE_HARDWARE_ERROR);
    CHECK(RecordIs(L"failed", L"PreviousStopUnconfirmed", L"-", (ULONG)STATUS_DEVICE_HARDWARE_ERROR, StageStartFailed));
    CHECK(lastStage == StageStartFailed);
    // The same for an unconfirmed stop that an earlier image of this boot left (a reload after a disable/enable):
    // refused before the guard counts the start, so the guard count stays as it was.
    Reset(); earlierImageUnconfirmed = TRUE;
    CHECK(Start() == STATUS_DEVICE_HARDWARE_ERROR);
    CHECK(RecordIs(L"failed", L"EarlierImageStopUnconfirmed", L"-", (ULONG)STATUS_DEVICE_HARDWARE_ERROR, StageStartFailed));
    CHECK(lastStage == StageStartFailed && guardCounts == 0);

    // A device object this driver does not own writes nothing at all.
    Reset(); dev.PhysicalDeviceObject = NULL;
    CHECK(Start() == STATUS_DEVICE_BUSY && opens == 0 && creates == 0 && writeOps == 0 && Find(2, L"Result") < 0);

    // The lines are bounded: 64 of them at most, each at most 159 characters.
    Reset(); fbStatus = STATUS_ACCESS_DENIED; ringTotal = 500; ringLongLines = 1;
    CHECK(Start() == STATUS_ACCESS_DENIED);
    { SIZE_T widest = 0; CHECK(LogLines(&widest) == 64 && widest == 159); }
    { int i = Find(2, L"Log"); CHECK(i >= 0 && vals[i].type == REG_MULTI_SZ); }
    // The newest lines, oldest first: they must run up to the failure, not start at the driver's load.
    Reset(); fbStatus = STATUS_ACCESS_DENIED; ringTotal = 500;
    CHECK(Start() == STATUS_ACCESS_DENIED);
    { int i = Find(2, L"Log"); CHECK(i >= 0 && !wcscmp((PCWSTR)vals[i].data, L"ring line 436")); }
    // A shorter ring gives what it has, and an empty line in it does not end the sequence early.
    Reset(); fbStatus = STATUS_ACCESS_DENIED; ringTotal = 5; ringEmptyAt = 2;
    CHECK(Start() == STATUS_ACCESS_DENIED && LogLines(NULL) == 4);

    // The lines lead UP TO the failure, not through the unwind that follows it. The record is written after the
    // cleanup (requirement 4 keeps that order), and the teardown of a GPU that had started writes dozens of lines
    // of its own: without the failure mark the 64 kept lines would be the unwind, which names no step.
    Reset(); timingStatus = STATUS_UNSUCCESSFUL; ringTotal = 500; ringGrowOnStop = 120;
    CHECK(Start() == STATUS_UNSUCCESSFUL);
    CHECK(stops == 1 && ringTotal == 620);              // the common failed: unwind runs once
    CHECK(LogLines(NULL) == 64);
    CHECK(LogLineAt(0) != NULL && !wcscmp(LogLineAt(0), L"ring line 436"));
    CHECK(LogLineAt(63) != NULL && !wcscmp(LogLineAt(63), L"ring line 499"));   // the last line before the teardown
    CHECK(LogLineAt(64) == NULL);
    // The same where the teardown writes far more lines than the record keeps, and the failure point is lower than
    // the 64-line window: what is kept is still the start's own lines and none of the unwind's.
    Reset(); wddmStatus = STATUS_DEVICE_NOT_READY; ringTotal = 30; ringGrowOnStop = 400;
    CHECK(Start() == STATUS_DEVICE_NOT_READY);
    CHECK(LogLines(NULL) == 30 && LogLineAt(29) != NULL && !wcscmp(LogLineAt(29), L"ring line 29"));
    // A refusal that runs no cleanup at all has no mark, and keeps the newest lines the ring holds.
    Reset(); guardStatus = STATUS_DEVICE_CONFIGURATION_ERROR; ringTotal = 70;
    CHECK(Start() == STATUS_DEVICE_CONFIGURATION_ERROR);
    CHECK(LogLines(NULL) == 64 && LogLineAt(63) != NULL && !wcscmp(LogLineAt(63), L"ring line 69"));

    // ---- requirement 2: the record belongs to the newest attempt ----------------------------------------------
    // "attempt" is written and flushed before any step of this start can fail: Result is the first value written,
    // and the real result is the last one before the flush.
    Reset(); fbStatus = STATUS_ACCESS_DENIED;
    CHECK(Start() == STATUS_ACCESS_DENIED);
    CHECK(strstr(trace, "Result=attempt,") == trace);
    CHECK(strstr(trace, "Result=failed,flush,") != NULL);
    // A failure, then a start that succeeds: the record says started and the failure's lines are gone, so no
    // reader can pair this boot's result with the other boot's reason.
    Reset(); fbStatus = STATUS_ACCESS_DENIED;
    CHECK(Start() == STATUS_ACCESS_DENIED &&
          RecordIs(L"failed", L"DisplayMapFramebuffer", L"-", (ULONG)STATUS_ACCESS_DENIED, StageStartFailed));
    trace[0] = 0; logCount = 0; fbStatus = STATUS_SUCCESS; dev.StopDone = TRUE;
    CHECK(Start() == STATUS_SUCCESS);
    CHECK(RecordIs(L"started", L"-", L"-", 0, StageStartDone));
    CHECK(LogLines(NULL) == 0 && Find(2, L"Log") < 0 && Find(2, L"Detail") < 0);
    { const char* a = strstr(trace, "Result=attempt,"); const char* b = strstr(trace, "Result=started,flush,");
      CHECK(a != NULL && b != NULL && a < b); }
    // A failure, then a boot that dies inside the start (bugcheck, hang, AC loss): the attempt record of that
    // boot already replaced the reason, and Step "-" with no lines says the start got nowhere.
    {
        static unsigned char keep[sizeof(vals)];
        Reset(); fbStatus = STATUS_ACCESS_DENIED;
        CHECK(Start() == STATUS_ACCESS_DENIED);
        memcpy(keep, vals, sizeof(vals));
        Reset(); fbStatus = STATUS_ACCESS_DENIED;
        memcpy(vals, keep, sizeof(vals));
        CHECK(Str(L"Result") != NULL && !wcscmp(Str(L"Result"), L"failed"));    // the old boot's record survives
        // From inside the next start, before it can fail or finish, the record must already be this attempt's.
        // That is the moment a bugcheck or a hang freezes, and it is what a tester then reads.
        watchInsideStart = 1; resultInsideStart[0] = 0;
        CHECK(Start() == STATUS_ACCESS_DENIED);
        CHECK(!wcscmp(resultInsideStart, L"attempt"));
        watchInsideStart = 0;
        // The same record read on its own: Step "-" and no lines say the start got nowhere.
        Reset(); memcpy(vals, keep, sizeof(vals));
        GuardRecordStartAttempt(&dev);
        CHECK(RecordIs(L"attempt", L"-", L"-", 0, 0) && Find(2, L"Log") < 0 && durable == 1);

        // A torn write, on the kind of machine this record is for: one value of the record cannot be written. The
        // value that failed is REMOVED, never left at the last start's content, and Result stays "attempt" until
        // every value of this one is in. Here the Step write of the attempt record fails and the start then
        // succeeds: from inside that start nothing of the old failure stands any more.
        Reset(); memcpy(vals, keep, sizeof(vals));
        failAt = 2; writeStatus = STATUS_REGISTRY_IO_FAILED;    // the attempt record's Step write
        watchInsideStart = 1; resultInsideStart[0] = 0; stepInsideStart[0] = 0; logInsideStart = 1;
        CHECK(Start() == STATUS_SUCCESS);
        CHECK(!wcscmp(resultInsideStart, L"attempt"));          // not the old boot's "failed"
        CHECK(!wcscmp(stepInsideStart, L"absent"));             // and not the old boot's step either
        CHECK(logInsideStart == 0);                             // nor its log lines
        watchInsideStart = 0;
        // And a hive that answers nothing at all: every value goes, so the record reads as no record, which is the
        // truth. A reader must never find the previous boot's reason with this boot's Result beside it.
        Reset(); memcpy(vals, keep, sizeof(vals));
        writeStatus = STATUS_REGISTRY_IO_FAILED;
        CHECK(Start() == STATUS_SUCCESS);
        CHECK(Find(2, L"Result") < 0 && Find(2, L"Step") < 0 && Find(2, L"Status") < 0 && Find(2, L"Log") < 0);
        CHECK(flushes == 0 && durable == 0);                    // nothing claimed to be durable
        // The record in memory does not depend on the registry: it says "started" all the same.
        {
            BC250_START_RECORD_VIEW view;
            GuardStartRecordView(dev.PhysicalDeviceObject, &view);
            CHECK(view.Result == BC250_START_RESULT_STARTED && view.Status == 0 && view.Step == NULL);
        }
        // And a failure on that hive: the step and the status are in memory, where the DDI reads them.
        Reset(); writeStatus = STATUS_REGISTRY_IO_FAILED; fbStatus = STATUS_ACCESS_DENIED;
        CHECK(Start() == STATUS_ACCESS_DENIED);
        {
            BC250_START_RECORD_VIEW view;
            GuardStartRecordView(dev.PhysicalDeviceObject, &view);
            CHECK(view.Result == BC250_START_RESULT_FAILED && view.Status == STATUS_ACCESS_DENIED);
            CHECK(view.Step != NULL && !wcscmp(view.Step, L"DisplayMapFramebuffer"));
        }
    }

    // ---- requirement 4: the record can never fail or hang a start ---------------------------------------------
    // The failure path's cleanup order is the one it had before this change, and the record comes after all of it.
    Reset(); fbStatus = STATUS_ACCESS_DENIED;
    CHECK(Start() == STATUS_ACCESS_DENIED);
    CHECK(strstr(trace, "stop,bmstop,bmclear,hclose,stage91,Result=attempt,") != NULL);
    // Every registry and pool failure, one at a time: the start keeps the step's own status and says so, once per
    // record, and the cleanup order does not move.
    {
        unsigned i;
        for (i = 0; i < 12; i++) {
            Reset(); fbStatus = STATUS_ACCESS_DENIED;
            if (i == 0) openStatus = STATUS_ACCESS_DENIED;
            else if (i == 1) createStatus = STATUS_ACCESS_DENIED;
            else if (i == 2) flushStatus = STATUS_REGISTRY_IO_FAILED;
            else if (i == 3) poolRefused = 1;
            else { failAt = i - 3; writeStatus = STATUS_REGISTRY_IO_FAILED; }
            CHECK(Start() == STATUS_ACCESS_DENIED);     // the step's status, never the registry's
            CHECK(stops == 1);
            CHECK(strstr(trace, "stop,bmstop,bmclear,hclose,stage91,") != NULL);
            CHECK(logCount <= 12);                      // a line, not a storm
            if (i == 0) CHECK(LoggedTimes("Parameters open") == 2);     // the attempt's and the failure's
            if (i == 1) CHECK(LoggedTimes("subkey create") == 2);
            if (i == 3) CHECK(LoggedTimes("log lines not kept") == 1);  // only a failure keeps lines
            if (failures) { printf("  (registry failure case %u)\n", i); break; }
        }
    }
    // Nothing is written above PASSIVE_LEVEL, and nothing before GuardInit took the Parameters path.
    Reset(); g_Irql = DISPATCH_LEVEL;
    {
        unsigned beforeAcq = recordLockAcquires;
        GuardRecordStartFailed(&dev, STATUS_ACCESS_DENIED);
        CHECK(opens == 0 && creates == 0 && writeOps == 0 && LoggedTimes("IRQL or no Parameters path") == 1);
        CHECK(recordLockAcquires == beforeAcq && recordLockDepth == 0 && recordLockBadIrql == 0);
    }
    Reset(); stateReady = 0;
    {
        unsigned beforeAcq = recordLockAcquires;
        GuardRecordStartFailed(&dev, STATUS_ACCESS_DENIED);
        CHECK(opens == 0 && creates == 0 && writeOps == 0 && LoggedTimes("IRQL or no Parameters path") == 1);
        CHECK(recordLockAcquires == beforeAcq && recordLockDepth == 0);
    }
    // A start that works answers exactly as before: no stop, two records, two flushes, nothing else.
    Reset();
    CHECK(Start() == STATUS_SUCCESS && stops == 0 && flushes == 2 && creates == 2 && closes == 4);
    // Non-BC-250 board with EnableNativeSmu=1 and MMIO mapped skips BC-250 native SMU owner cleanly instead of failing.
    Reset();
    boardAllowed = FALSE; enableNativeSmu = 1; mmioAvailable = TRUE; smuStatus = STATUS_NOT_SUPPORTED; smuStartCalls = 0;
    CHECK(Start() == STATUS_SUCCESS && smuStartCalls == 0 && LoggedTimes("board provider not admitted") == 1);
    boardAllowed = TRUE;

    // ---- requirement 6: the self-check line, inside the ring's 159 characters ---------------------------------
    Reset(); fbStatus = STATUS_ACCESS_DENIED;
    CHECK(Start() == STATUS_ACCESS_DENIED);
    {
        unsigned i, found = 0;
        for (i = 0; i < logCount && i < MAXLOGS; i++)
            if (strstr(logs[i], "start record failed DisplayMapFramebuffer - 0x") &&
                strstr(logs[i], "12 lines, write 0x00000000")) { found++; CHECK(strlen(logs[i]) <= 159); }
        CHECK(found == 1);
    }

    // ---- the AddDevice record in memory (DxgkDdiCollectDiagnosticInfo, type DXGK_DI_ADDDEVICE) -------------------
    {
        BC250_ADD_RECORD_VIEW view;
        BC250_START_RECORD_VIEW start, before;
        GuardStartRecordView(dev.PhysicalDeviceObject, &before);
        CHECK(before.Result != BC250_START_RESULT_NONE);        // the starts above left a record
        GuardRecordAddDevice(&hookPdoA, L"AdapterOwnerClaim", STATUS_DEVICE_BUSY);
        GuardAddRecordView(&hookPdoA, &view);
        CHECK(view.Result == BC250_ADD_RESULT_REFUSED && view.Status == STATUS_DEVICE_BUSY && view.Step != NULL &&
              !wcscmp(view.Step, L"AdapterOwnerClaim"));
        // A refused device object (a second adapter) leaves the owner's start record as it is.
        GuardStartRecordView(dev.PhysicalDeviceObject, &start);
        CHECK(start.Result == before.Result && start.Status == before.Status && start.Step == before.Step);
        GuardAddRecordView(&hookPdoB, &view);                   // the record of another device object
        CHECK(view.Result == BC250_ADD_RESULT_NONE && view.Status == 0 && view.Step == NULL);
        GuardAddRecordView(NULL, &view);
        CHECK(view.Result == BC250_ADD_RESULT_NONE);
        GuardRecordAddDevice(&hookPdoB, NULL, STATUS_SUCCESS);
        GuardAddRecordView(&hookPdoB, &view);
        CHECK(view.Result == BC250_ADD_RESULT_ADDED && view.Status == 0 && view.Step == NULL);
        // A newly added sibling PDO has no start record yet, while the already-started owner keeps its own record.
        GuardStartRecordView(&hookPdoB, &start);
        CHECK(start.Result == BC250_START_RESULT_NONE && start.Status == 0 && start.Step == NULL &&
              start.SubStep == NULL);
        GuardStartRecordView(dev.PhysicalDeviceObject, &start);
        CHECK(start.Result == before.Result && start.Status == before.Status && start.Step == before.Step);
        // Re-adding the same PDO after a prior start clears that PDO's stale start record in memory.
        GuardRecordAddDevice(dev.PhysicalDeviceObject, NULL, STATUS_SUCCESS);
        GuardStartRecordView(dev.PhysicalDeviceObject, &start);
        CHECK(start.Result == BC250_START_RESULT_NONE && start.Status == 0 && start.Step == NULL &&
              start.SubStep == NULL);
        GuardReleaseStartRecord(&hookPdoB);
        GuardAddRecordView(&hookPdoA, &view);                   // only the newest AddDevice has a record
        CHECK(view.Result == BC250_ADD_RESULT_NONE);
        // A reader at each exchange of the next write: never a mix of two records.
        hookReads = hookMixed = 0; exchangeHook = AddRecordReader;
        GuardRecordAddDevice(&hookPdoA, L"ExAllocatePool2", STATUS_INSUFFICIENT_RESOURCES);
        exchangeHook = NULL;
        CHECK(hookReads == 2 && hookMixed == 0);
        GuardAddRecordView(&hookPdoA, &view);
        CHECK(view.Result == BC250_ADD_RESULT_REFUSED && view.Status == STATUS_INSUFFICIENT_RESOURCES);
    }

    // Per-adapter DisplayBackend, DcnCaps, ClockTsc, and VramTopReserved latching during StartDevice:
    // DCN 2.01 reports 1 source / 1 child and latches Cyan Skillfish TSC; render-only Phoenix
    // fails closed to DisplayBackend == NONE, DcnCaps == NULL, 0 sources / 0 children, 99.81 MHz QPC TSC.
    {
        Reset();
        CHECK(Start() == STATUS_SUCCESS);
        CHECK(dev.DisplayBackend == BC250_DISPLAY_BACKEND_DCN_2_01 && dev.DcnCaps == &Bc250DcnCaps201);
        CHECK(outputSources == 1 && outputChildren == 1);
        CHECK(dev.ClockTsc.MmioValid == 1u && dev.ClockTsc.FrequencyHz == 100000000ull &&
              dev.ClockTsc.UpperByteOffset == BC250_REG_SMUIO_GOLDEN_TSC_COUNT_UPPER_Cyan_Skillfish &&
              dev.ClockTsc.LowerByteOffset == BC250_REG_SMUIO_GOLDEN_TSC_COUNT_LOWER_Cyan_Skillfish);

        {
            unsigned prePrepares = connectorPrepares, preStarts = connectorStarts;
            Reset(); dev.Profile = &fakeRenderOnlyProfile; dev.DisplayBridgeOps = &mockBridgeOps;
            CHECK(Start() == STATUS_SUCCESS);
            CHECK(dev.DisplayBackend == BC250_DISPLAY_BACKEND_NONE && dev.DcnCaps == NULL);
            CHECK(dev.DisplayStart == BC250_DISPLAY_START_NO_POST && dev.Post.Width == 0 && dev.Post.PhysicAddress.QuadPart == 0);
            CHECK(postAcquireCalls == 0 && fbMaps == 0 && fbSampleCalls == 0 && admissionCalls == 0 && blankCalls == 0 && logoCalls == 0);
            CHECK(timingCalls == 0 && modesetCalls == 0 && audioCalls == 0 && coldPipeLogs == 0 && cursorPrepares == 0 && bridgeStarts == 0);
            CHECK(connectorPrepares == prePrepares && connectorStarts == preStarts);
            CHECK(outputSources == 0 && outputChildren == 0);
            CHECK(dev.ClockTsc.MmioValid == 0u && dev.ClockTsc.FrequencyHz == 99810000ull &&
                  dev.ClockTsc.UpperByteOffset == 0ul && dev.ClockTsc.LowerByteOffset == 0ul);
            CHECK(LoggedTimes("post display: skipped (display backend none)") == 1);
        }

        /* Render-only NO_POST start with mapped BAR5 must not call ModesetReadColdPipe (DCN 2.01 registers). */
        Reset(); dev.Profile = &fakeRenderOnlyProfile;
        iface.DxgkCbAcquirePostDisplayOwnership = AcquirePostEmpty;
        CHECK(Start() == STATUS_SUCCESS);
        CHECK(dev.DisplayBackend == BC250_DISPLAY_BACKEND_NONE && postAcquireCalls == 0 && fbSampleCalls == 0 && coldPipeLogs == 0 &&
              dev.ColdScanoutBytes == BC250_DISPLAY_START_VGA_ALLOCATION);

        {
            unsigned prePrepares = connectorPrepares, preStarts = connectorStarts;
            Reset(); dev.PciId = 0x15BF1002ul; dev.DisplayBridgeOps = &mockBridgeOps;
            CHECK(Start() == STATUS_SUCCESS);
            CHECK(dev.DisplayBackend == BC250_DISPLAY_BACKEND_NONE && dev.DcnCaps == NULL);
            CHECK(postAcquireCalls == 0 && fbMaps == 0 && fbSampleCalls == 0 && admissionCalls == 0 && blankCalls == 0 && logoCalls == 0 && bridgeStarts == 0);
            CHECK(cursorPrepares == 0 && connectorPrepares == prePrepares && connectorStarts == preStarts);
            CHECK(outputSources == 0 && outputChildren == 0);
        }

        /* Custom per-adapter VramTopReserved set by VramStart flows into VramFirmwareRangeBelowTop. */
        Reset(); iface.DxgkCbAcquirePostDisplayOwnership = AcquirePostEmpty; vramOpen = TRUE;
        vramTopOverride = 64ull << 20;
        CHECK(Start() == STATUS_SUCCESS && rangeCalls == 1 && rangeTop == (64ull << 20));
        CHECK(dev.Iommu.AdapterStarted == 1u && dev.IommuExclusiveBlocking == 0 && dev.IommuLock == 0);
        vramTopOverride = 0;

        /* WDDM 2.9 IOMMU exclusive access active during StartDevice must fail closed at entry with
           STATUS_DEVICE_BUSY: zero MMIO/display/GPU/stop calls, StopDone stays TRUE, and pre-start ACTIVE survives. */
        {
            unsigned q = 0u;
            Reset();
            dev.StopDone = TRUE;
            CHECK(Bc250Wddm29BeginExclusiveStart(&dev.Iommu, &q) == BC250_WDDM29_OK && q == 0u);
            dev.IommuExclusiveBlocking = Bc250Wddm29ExclusiveBlocking(&dev.Iommu);
            CHECK(Start() == STATUS_DEVICE_BUSY && !dev.Started && dev.StopDone && dev.IommuLock == 0);
            CHECK(stops == 0 && informationCalls == 0 && gpuCalls == 0 && blankCalls == 0 && guardCounts == 0);
            CHECK(dev.Iommu.State == BC250_WDDM29_EXCL_ACTIVE && dev.Iommu.DomainEpoch == 1ULL &&
                  dev.Iommu.BeginCount == 1ULL && dev.IommuExclusiveBlocking == 1);
            CHECK(LoggedTimes("start: refused while IOMMU exclusive access active") == 1);
        }
        /* Multi-GPU per-adapter StartRecord isolation: interleaved/co-resident starts on two adapters keep
           separate Step, SubStep, DisplayStart, Detail, LogMark, and PDO mirror slots; registry writes serialize
           symmetrically under g_StartRecordLock; GuardReleaseStartRecord cleans only its own PDO; NULL/high-IRQL
           inputs fail safe. */
        {
            static int pdoA, pdoB;
            BC250_DEVICE devA, devB;
            BC250_START_RECORD_VIEW viewA, viewB;
            unsigned beforeAcq, beforeRel, linesBefore;
            ULONG v = 0;

            Reset();
            memset(&devA, 0, sizeof(devA));
            memset(&devB, 0, sizeof(devB));
            devA.PhysicalDeviceObject = &pdoA;
            devB.PhysicalDeviceObject = &pdoB;

            beforeAcq = recordLockAcquires;
            beforeRel = recordLockReleases;
            ringTotal = 12;
            GuardRecordAddDevice(&pdoA, NULL, STATUS_SUCCESS);
            GuardRecordStartAttempt(&devA);
            GuardStartStep(&devA, L"WddmStart");
            GuardStartSubStep(&devA, L"gfx-initialize");
            GuardStartDisplay(&devA, BC250_DISPLAY_START_INHERITED);
            GuardStartDetail(&devA, L"adapterA detail %u", 101u);
            GuardStartFailureMark(&devA);

            /* Interleaved second adapter add + full start must not clobber adapter A's StartRecord or mirror. */
            GuardRecordAddDevice(&pdoB, NULL, STATUS_SUCCESS);
            GuardRecordStartAttempt(&devB);
            GuardStartStep(&devB, L"DeviceInventory");
            GuardStartDisplay(&devB, BC250_DISPLAY_START_NO_POST);
            GuardStartDetail(&devB, L"adapterB detail %u", 202u);
            ringTotal = 30;
            /* First failure mark wins per adapter: a second mark on devA at ringTotal=30 must keep 12. */
            GuardStartFailureMark(&devA);
            GuardStartFailureMark(&devB);
            GuardRecordStartStarted(&devB);

            CHECK(devA.StartRecord.Step != NULL && !wcscmp(devA.StartRecord.Step, L"WddmStart"));
            CHECK(devA.StartRecord.SubStep != NULL && !wcscmp(devA.StartRecord.SubStep, L"gfx-initialize"));
            CHECK(devA.StartRecord.DisplayStart == BC250_DISPLAY_START_INHERITED);
            CHECK(!wcscmp(devA.StartRecord.Detail, L"adapterA detail 101"));
            CHECK(devA.StartRecord.LogMarked == 1u && devA.StartRecord.LogMark == 12u);

            GuardStartRecordView(&pdoA, &viewA);
            GuardStartRecordView(&pdoB, &viewB);
            CHECK(viewA.Result == BC250_START_RESULT_ATTEMPT && viewA.DisplayStart == BC250_DISPLAY_START_INHERITED &&
                  viewA.Step != NULL && !wcscmp(viewA.Step, L"WddmStart") &&
                  viewA.SubStep != NULL && !wcscmp(viewA.SubStep, L"gfx-initialize"));
            CHECK(viewB.Result == BC250_START_RESULT_STARTED && viewB.DisplayStart == BC250_DISPLAY_START_NO_POST &&
                  viewB.Step == NULL && viewB.SubStep == NULL);

            /* Finishing adapter A writes A's own step, sub-step, detail, display state, and 12-line mark (not B's 30). */
            lastStage = StageStartFailed;
            GuardRecordStartFailed(&devA, STATUS_ACCESS_DENIED);
            CHECK(Str(L"Result") != NULL && !wcscmp(Str(L"Result"), L"failed"));
            CHECK(Str(L"Step") != NULL && !wcscmp(Str(L"Step"), L"WddmStart"));
            CHECK(Str(L"SubStep") != NULL && !wcscmp(Str(L"SubStep"), L"gfx-initialize"));
            CHECK(Str(L"Detail") != NULL && !wcscmp(Str(L"Detail"), L"adapterA detail 101"));
            CHECK(Dword(L"DisplayStart", &v) && v == BC250_DISPLAY_START_INHERITED);
            linesBefore = LogLines(NULL);
            CHECK(linesBefore == 12u);

            /* Both PDO mirror views remain isolated after A fails. */
            GuardStartRecordView(&pdoA, &viewA);
            GuardStartRecordView(&pdoB, &viewB);
            CHECK(viewA.Result == BC250_START_RESULT_FAILED && viewA.Status == STATUS_ACCESS_DENIED &&
                  viewA.Step != NULL && !wcscmp(viewA.Step, L"WddmStart"));
            CHECK(viewB.Result == BC250_START_RESULT_STARTED && viewB.Status == STATUS_SUCCESS && viewB.Step == NULL);

            /* Release removes only pdoA from mirror; pdoB remains intact. */
            GuardReleaseStartRecord(&pdoA);
            GuardStartRecordView(&pdoA, &viewA);
            GuardStartRecordView(&pdoB, &viewB);
            CHECK(viewA.Result == BC250_START_RESULT_NONE && viewA.Step == NULL);
            CHECK(viewB.Result == BC250_START_RESULT_STARTED && viewB.DisplayStart == BC250_DISPLAY_START_NO_POST);
            GuardReleaseStartRecord(&pdoB);
            GuardStartRecordView(&pdoB, &viewB);
            CHECK(viewB.Result == BC250_START_RESULT_NONE);

            /* Registry lock acquired & released symmetrically on every StartRecordWrite (4 writes above). */
            CHECK(recordLockAcquires == beforeAcq + 4u && recordLockReleases == beforeRel + 4u &&
                  recordLockDepth == 0u && recordLockMaxDepth == 1u && recordLockBadIrql == 0u &&
                  mirrorLockDepth == 0u);

            /* NULL and raised-IRQL safety on all StartRecord entry points. */
            GuardStartStep(NULL, L"Ignored");
            GuardStartSubStep(NULL, L"Ignored");
            GuardStartFailureMark(NULL);
            GuardStartDisplay(NULL, BC250_DISPLAY_START_INHERITED);
            GuardStartDetail(NULL, L"ignored %u", 1u);
            GuardStartDetail(&devA, NULL);
            GuardRecordStartAttempt(NULL);
            GuardRecordStartRefused(NULL, STATUS_DEVICE_BUSY);
            GuardRecordStartFailed(NULL, STATUS_ACCESS_DENIED);
            GuardRecordStartStarted(NULL);
            GuardStartRecordView(NULL, &viewA);
            CHECK(viewA.Result == BC250_START_RESULT_NONE);
            GuardStartRecordView(&pdoA, NULL);
            GuardReleaseStartRecord(NULL);
            g_Irql = DISPATCH_LEVEL + 1;
            GuardStartStep(&devA, L"HighIrqlStep");
            GuardStartSubStep(&devA, L"HighIrqlSub");
            GuardStartDisplay(&devA, BC250_DISPLAY_START_NO_POST);
            GuardReleaseStartRecord(&pdoA);
            g_Irql = PASSIVE_LEVEL;
            CHECK(devA.StartRecord.Step != NULL && !wcscmp(devA.StartRecord.Step, L"HighIrqlStep") &&
                  devA.StartRecord.SubStep != NULL && !wcscmp(devA.StartRecord.SubStep, L"HighIrqlSub") &&
                  devA.StartRecord.DisplayStart == BC250_DISPLAY_START_NO_POST && mirrorLockDepth == 0u);
            /* Device != NULL with PhysicalDeviceObject == NULL updates Device->StartRecord safely with zero mirror publish. */
            {
                BC250_DEVICE devNullPdo;
                memset(&devNullPdo, 0, sizeof(devNullPdo));
                GuardRecordStartAttempt(&devNullPdo);
                GuardStartStep(&devNullPdo, L"DeviceResources");
                GuardRecordStartFailed(&devNullPdo, STATUS_DEVICE_CONFIGURATION_ERROR);
                CHECK(devNullPdo.StartRecord.Result == Bc250StartResultFailed &&
                      devNullPdo.StartRecord.Status == STATUS_DEVICE_CONFIGURATION_ERROR &&
                      devNullPdo.StartRecord.Step != NULL && !wcscmp(devNullPdo.StartRecord.Step, L"DeviceResources") &&
                      mirrorLockDepth == 0u);
            }

            /* Seqlock concurrency proof: level-zero reader invoked at every InterlockedIncrement (odd/even)
               during in-place FAILED -> STARTED transition and release must never observe a torn mix. */
            {
                static int seqPdo;
                BC250_DEVICE seqDev;
                BC250_START_RECORD_VIEW snap;

                memset(&seqDev, 0, sizeof(seqDev));
                seqDev.PhysicalDeviceObject = &seqPdo;
                GuardRecordStartAttempt(&seqDev);
                GuardStartStep(&seqDev, L"WddmStart");
                GuardStartSubStep(&seqDev, L"gfx-initialize");
                GuardRecordStartFailed(&seqDev, STATUS_ACCESS_DENIED);
                GuardStartRecordView(&seqPdo, &snap);
                CHECK(snap.Result == BC250_START_RESULT_FAILED && snap.Status == STATUS_ACCESS_DENIED &&
                      snap.Step != NULL && !wcscmp(snap.Step, L"WddmStart"));

                seqHookPdo = &seqPdo;
                seqHookReads = seqHookOddNone = seqHookComplete = seqHookTorn = 0;
                exchangeHook = StartMirrorSeqlockReader;
                GuardRecordStartStarted(&seqDev);
                GuardReleaseStartRecord(&seqPdo);
                exchangeHook = NULL;
                /* 2 increments on Started (odd->NONE, even->STARTED) + 2 on Release (odd->NONE, even->NONE). */
                CHECK(seqHookReads == 4u && seqHookOddNone == 3u && seqHookComplete == 1u && seqHookTorn == 0u);
            }

            /* 8-slot mirror saturation & ownership-aware eviction:
               - 7 owned PDOs + 1 unowned/stale PDO fill all 8 slots.
               - A 9th PDO reclaims the unowned slot first without evicting any of the 7 live owned PDOs.
               - AddDevice on a 10th PDO never evicts or consumes any slot.
               - When all 8 slots hold live owned PDOs, a 9th PDO falls back to round-robin leaving the other 7 intact. */
            {
                static int slotPdos[BC250_START_RECORD_SLOTS + 2];
                BC250_DEVICE slotDevs[BC250_START_RECORD_SLOTS + 2];
                BC250_START_RECORD_VIEW sv;
                unsigned k, liveKept = 0;

                Reset();
                /* Release default dev slot if present so all 8 slots start clean. */
                GuardReleaseStartRecord(&ownedPdo);
                memset(slotDevs, 0, sizeof(slotDevs));
                for (k = 0; k < BC250_START_RECORD_SLOTS + 2; k++)
                    slotDevs[k].PhysicalDeviceObject = &slotPdos[k];

                /* Mark slots 0..6 as live owned; slot 7 is unowned/stale. */
                ownerExtraCount = BC250_START_RECORD_SLOTS - 1;
                for (k = 0; k < ownerExtraCount; k++) ownerExtra[k] = &slotPdos[k];
                for (k = 0; k < BC250_START_RECORD_SLOTS; k++) {
                    trace[0] = 0;
                    GuardRecordStartAttempt(&slotDevs[k]);
                    GuardRecordStartStarted(&slotDevs[k]);
                }
                /* Publish 9th PDO (index 8, live owned): must reclaim unowned slot 7, keeping all 0..6 intact! */
                ownerExtra[ownerExtraCount++] = &slotPdos[8];
                trace[0] = 0;
                GuardRecordStartAttempt(&slotDevs[8]);
                GuardRecordStartStarted(&slotDevs[8]);
                for (k = 0; k < BC250_START_RECORD_SLOTS - 1; k++) {
                    GuardStartRecordView(&slotPdos[k], &sv);
                    CHECK(sv.Result == BC250_START_RESULT_STARTED);
                }
                GuardStartRecordView(&slotPdos[7], &sv);
                CHECK(sv.Result == BC250_START_RESULT_NONE);
                GuardStartRecordView(&slotPdos[8], &sv);
                CHECK(sv.Result == BC250_START_RESULT_STARTED);

                /* Successful AddDevice for a 10th PDO (index 9) must NOT evict any of the 8 active slots! */
                GuardRecordAddDevice(&slotPdos[9], NULL, STATUS_SUCCESS);
                GuardStartRecordView(&slotPdos[9], &sv);
                CHECK(sv.Result == BC250_START_RESULT_NONE);
                for (k = 0; k < BC250_START_RECORD_SLOTS - 1; k++) {
                    GuardStartRecordView(&slotPdos[k], &sv);
                    CHECK(sv.Result == BC250_START_RESULT_STARTED);
                }
                GuardStartRecordView(&slotPdos[8], &sv);
                CHECK(sv.Result == BC250_START_RESULT_STARTED);

                /* Now publish 10th PDO when all 8 slots are live owned: round-robin evicts 1, keeping 7 + new one intact. */
                trace[0] = 0;
                GuardRecordStartAttempt(&slotDevs[9]);
                GuardRecordStartStarted(&slotDevs[9]);
                GuardStartRecordView(&slotPdos[9], &sv);
                CHECK(sv.Result == BC250_START_RESULT_STARTED);
                for (k = 0; k < BC250_START_RECORD_SLOTS - 1; k++) {
                    GuardStartRecordView(&slotPdos[k], &sv);
                    if (sv.Result == BC250_START_RESULT_STARTED) liveKept++;
                }
                GuardStartRecordView(&slotPdos[8], &sv);
                if (sv.Result == BC250_START_RESULT_STARTED) liveKept++;
                CHECK(liveKept == BC250_START_RECORD_SLOTS - 1);

                for (k = 0; k < BC250_START_RECORD_SLOTS + 2; k++) GuardReleaseStartRecord(&slotPdos[k]);
                ownerExtraCount = 0;
            }

            /* Early M3 inventory-only unwind and post-InventoryAdmit procedure guard:
               - A planned STATUS_REQUEST_ABORTED exit from InventoryAdmit before GartStart must unwind cleanly
                 through real IhStop/GfxPrepareStop/PspStop/GartPrepareStop/GfxStop/GartStop with
                 GpuStopUnconfirmed == FALSE and zero downstream MMIO/GPU/display/connector calls.
               - If InventoryAdmit unexpectedly returned STATUS_SUCCESS on a BC250_PROCEDURE_NONE profile,
                 Bc250StartDevice must still refuse with STATUS_NOT_SUPPORTED and unwind cleanly. */
            {
                NTSTATUS st;
                Reset();
                dev.Profile = &fakeInventoryOnlyProfile;
                inventoryStatus = (NTSTATUS)0xC0000240u;
                st = Bc250StartDevice(&dev, &startInfo, &iface, &outputSources, &outputChildren);
                CHECK(st == (NTSTATUS)0xC0000240u && stops == 1 && dev.StopDone == TRUE);
                CHECK(dev.GpuStopUnconfirmed == FALSE && dev.IhQuiet == TRUE && dev.GfxStopQuiet == TRUE &&
                      dev.PspStopQuiet == TRUE && dev.GartStopQuiet == TRUE &&
                      dev.GfxStopPrepared == TRUE && dev.GartStopPrepared == TRUE);
                CHECK(!EventSeen(EVENT_MMIO) && !EventSeen(EVENT_GPU) && !EventSeen(EVENT_CONNECTOR) &&
                      postAcquireCalls == 0 && outputSources == 0 && outputChildren == 0);

                Reset();
                dev.Profile = &fakeInventoryOnlyProfile;
                inventoryStatus = STATUS_SUCCESS;
                st = Bc250StartDevice(&dev, &startInfo, &iface, &outputSources, &outputChildren);
                CHECK(st == STATUS_NOT_SUPPORTED && stops == 1 && dev.StopDone == TRUE);
                CHECK(dev.GpuStopUnconfirmed == FALSE && dev.IhQuiet == TRUE && dev.GfxStopQuiet == TRUE &&
                      dev.PspStopQuiet == TRUE && dev.GartStopQuiet == TRUE &&
                      dev.GfxStopPrepared == TRUE && dev.GartStopPrepared == TRUE);
                CHECK(!EventSeen(EVENT_MMIO) && !EventSeen(EVENT_GPU) && !EventSeen(EVENT_CONNECTOR) &&
                      postAcquireCalls == 0 && outputSources == 0 && outputChildren == 0);
            }
        }
    }

    CHECK(connectorPrepares>0 && connectorStarts>0 && connectorDirty==0);
    printf("BD-122 start record: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
