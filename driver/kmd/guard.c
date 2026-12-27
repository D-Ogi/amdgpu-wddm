/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Boot-loop guard, breadcrumbs and log (ADR 0006, points 3 and 4). This lab has no kernel debugger and a
// hang costs a walk to the machine, so the driver leaves its own trail:
//
//   <service key>\Parameters
//     UnconfirmedStarts  REG_DWORD  incremented at every DxgkDdiStartDevice, cleared from user mode
//                                   (bc250mon) once the desktop is up. At BC250_MAX_UNCONFIRMED_STARTS the
//                                   driver refuses to start and Windows falls back to Basic Display. An
//                                   orderly stop gives its start's count back in a boot that was confirmed
//                                   (BD-090, the section at the end of this file).
//     LastStage          REG_DWORD  BC250_STAGE, written and flushed at each step
//     StageHistory       REG_SZ     the last stages of this boot, oldest first
//
// The registry part runs at PASSIVE_LEVEL. DDIs that can run higher (present is not one of them on a
// display-only driver, the pointer and interrupt DDIs are) must not call in. GuardLog is the exception: since
// 0.7.1 it is safe up to DISPATCH_LEVEL, because the M7 submission and DPC paths log.
#include <ntifs.h>
#include "bc250kmd.h"
#include "adapter_owner.h"
#include "bc250kmd_escape.h"
#include "wave_snapshot.h"
#include "guard_keep_prune.h"
#include "hang_recovery.h"
#include "state_kernel.h"
#include "gdi_admission.h"   /* Bc250DesktopKillSwitch (BD-296), Bc250DesktopDxvkAdmitted (BD-223) */
#include <ntstrsafe.h>
#include <stdarg.h>

C_ASSERT(sizeof(BC250_STAGE) == sizeof(LONG));
static WCHAR g_History[256];
static volatile LONG g_LastStage;
static KMUTEX g_GuardStageLock;         // PASSIVE_LEVEL: serializes g_History, g_LastStage, and stage breadcrumbs
// Multi-adapter boot-loop budget lock (PASSIVE_LEVEL). Lock order: StartHealth.Lifecycle -> g_GuardBudgetLock.
// Each adapter records its own nonzero StartBudgetEpoch (0 = none) on BC250_DEVICE so concurrent starts, failed
// sibling starts, or post-confirmation stops of an earlier adapter never steal another adapter's count.
static KMUTEX g_GuardBudgetLock;
static ULONG g_StartConfirmEpoch = 1;
static HANDLE g_KeepRoot;
// The kept log file of the open episode (the g_Keep* values below). A stop opens its episode while the connector
// worker can still write into the file of the start. Lock order: g_KeepLock -> StateLock -> g_LogLock.
static KMUTEX g_KeepLock;
// PASSIVE_LEVEL serialization for registry StartRecord writes across co-resident adapters.
// Lock order: g_StartRecordLock -> StateLock -> g_LogLock. GuardLog always runs outside this lock.
static KMUTEX g_StartRecordLock;

// ---- the log ring --------------------------------------------------------------------------------------------
//
// The lab machine is headless over SSH: no kernel debugger, no DebugView, so DbgPrintEx reaches nobody and the
// evidence an experiment is run for would be unreadable. Every line therefore also lands here, and
// bc250kmd_cli log reads it back through BC250_ESCAPE_GET_LOG.
//
// The ring is a static array, so it lives in the driver image. It survives a device stop and start - which is
// exactly what an experiment does between runs - but **not** a driver unload: the image is loaded again with
// its statics zeroed and the sequence number back at 0. That is useful rather than a limitation, and the stage
// A procedure in README.md leans on it: if `log` shows the sequence starting from 0 again after a disable and
// enable, the driver really did unload and DriverEntry really did re-read its gates.
//
// The first BC250_LOG_HEAD_LINES of a load are never overwritten, because the order of the start-up is the
// point; everything after them wraps in the tail and counts up g_LogLost, so a gap is always visible.
#define BC250_LOG_TAIL_LINES (BC250_LOG_RING_LINES - BC250_LOG_HEAD_LINES)

static BC250_LOG_LINE g_Log[BC250_LOG_RING_LINES];
static KSPIN_LOCK g_LogLock;
static ULONG g_LogNext;                 // the sequence number the next line will get
static ULONG g_LogLost;                 // lines the tail has overwritten
static volatile LONG g_LogAbove;        // callers refused because the IRQL was above DISPATCH_LEVEL
static ULONGLONG g_LogStart;            // interrupt time at GuardInit
static BOOLEAN g_LogReady;

static ULONG LogSlot(ULONG Sequence)
{
    if (Sequence < BC250_LOG_HEAD_LINES) return Sequence;
    return BC250_LOG_HEAD_LINES + (Sequence - BC250_LOG_HEAD_LINES) % BC250_LOG_TAIL_LINES;
}

// ---- the summary's own lines, beside the ring (BD-097) ---------------------------------------------------------
//
// A log summary is about 320 GuardLog lines in one escape (wddm.c WddmSummary and what it calls). In the ring
// that is 42 % of the 768 rotating lines per call, and a caller that asks for one every few seconds - the b23
// lab read measured the overlay's old 5 s poll - rotates the whole ring in about 12 s, which defeats everything
// else this file does to keep a trail. So the summary writes into storage of its own: the lines go to
// g_Summary below, the ring gets nothing, and BC250_ESCAPE_GET_LOG hands them back by a sequence number
// above the ring's own space (BC250_LOG_SUMMARY_SEQ). The CLI's paging loop needs no change for that: it asks
// for the sequence the driver answered with, and this space pages like any other.
//
// One summary at a time, claimed by the thread that writes it (g_SummaryThread): the diversion must catch the
// lines of its own escape and nothing else, because another processor logging a device event at the same moment
// must not have its line taken out of the ring. A caller that finds the claim taken writes to the ring, as
// before - two summaries at once is not a case worth a second buffer.
//
// The thread is not enough by itself. A DPC runs in the context of whatever thread its processor was running, so
// KeGetCurrentThread() inside the submit or paging watchdog DPC answers the escape's own thread while the escape
// writes its summary on that processor. Those DPCs log the FENCE TIMEOUT lines, which are the evidence a hang is
// read from, and the diversion would move them out of the ring and into a block that the next summary overwrites.
// A line of a DPC therefore stays in the ring, whoever the current thread is, and the summary thread's own lines
// are diverted whether it holds a lock or not (WddmSummary logs some of its tables at DISPATCH_LEVEL, so the IRQL
// does not tell the two apart; KeIsExecutingDpc does).
//
// Each claim answers a block of its own in the summary space (g_SummaryBlock, BC250_LOG_SUMMARY_BLOCKS of them).
// The escapes that read a block are not serialized against the escape that writes one - GET_LOG pages go without
// adapter synchronization - so a reader can be half way through a block when the next summary starts. With a
// block number inside the sequence that reader's next page is refused and its paging ends; without it the page
// would be half of one summary and half of the next, with nothing to say so.
static BC250_LOG_LINE g_Summary[BC250_LOG_SUMMARY_LINES];
static PVOID g_SummaryThread;           // the thread whose GuardLog calls go to g_Summary; NULL = nobody's
static ULONG g_SummaryWritten;          // lines of the last (or running) summary that are in g_Summary
static ULONG g_SummaryDropped;          // lines of it that did not fit; the escape reports them
static ULONG g_SummaryRingSeq;          // the ring sequence the summary was taken at, for the one ring line
static ULONG g_SummaryBlock;            // the block of the summary space g_Summary answers as
static BOOLEAN g_SummaryTaken;          // a summary has been taken, so the next claim moves to the next block

// The first sequence number of the block in g_Summary. Callers hold g_LogLock.
static ULONG SummaryBase(void)
{
    return BC250_LOG_SUMMARY_SEQ + g_SummaryBlock * BC250_LOG_SUMMARY_LINES;
}

ULONGLONG GuardLogMilliseconds(void)
{
    ULONGLONG now = KeQueryInterruptTime();

    return (now > g_LogStart) ? (now - g_LogStart) / 10000ull : 0ull;
}

static NTSTATUS OpenParameters(_Out_ HANDLE* Key)
{
    // Retained helper name for the record writers. This opens mutable service
    // state through its OS-returned handle, never the installation parameters.
    return DriverStateOpenData(Key);
}

static NTSTATUS ReadDword(HANDLE Key, PCWSTR Name, _Out_ ULONG* Value)
{
    UNICODE_STRING name;
    union { KEY_VALUE_PARTIAL_INFORMATION Info; UCHAR Bytes[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)]; } buffer;
    PKEY_VALUE_PARTIAL_INFORMATION info = &buffer.Info;     // the union aligns the bytes as the structure
    ULONG length;
    NTSTATUS status;

    *Value = 0;
    RtlInitUnicodeString(&name, Name);
    status = ZwQueryValueKey(Key, &name, KeyValuePartialInformation, info, sizeof(buffer), &length);
    if (!NT_SUCCESS(status)) return status;
    if (info->Type != REG_DWORD || info->DataLength != sizeof(ULONG)) return STATUS_OBJECT_TYPE_MISMATCH;
    RtlCopyMemory(Value, info->Data, sizeof(ULONG));
    return STATUS_SUCCESS;
}

static NTSTATUS WriteDword(HANDLE Key, PCWSTR Name, ULONG Value)
{
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, Name);
    return ZwSetValueKey(Key, &name, 0, REG_DWORD, &Value, sizeof(Value));
}

NTSTATUS GuardInit(_In_ PDRIVER_OBJECT DriverObject)
{
    NTSTATUS status;
    // The ring first, so that everything DriverEntry does from here on is in it, including a failure below.
    KeInitializeSpinLock(&g_LogLock);
    KeInitializeMutex(&g_GuardStageLock, 0);
    KeInitializeMutex(&g_GuardBudgetLock, 0);
    KeInitializeMutex(&g_KeepLock, 0);
    KeInitializeMutex(&g_StartRecordLock, 0);
    g_History[0] = L'\0';
    InterlockedExchange(&g_LastStage, (LONG)StageNone);
    g_StartConfirmEpoch = 1;
    g_LogStart = KeQueryInterruptTime();
    g_LogReady = TRUE;

    status = IoGetDriverDirectory(DriverObject, DriverDirectorySharedData, 0, &g_KeepRoot);
    if (!NT_SUCCESS(status)) {
        g_KeepRoot = NULL;
        GuardLog("keeplog: shared directory unavailable 0x%08X", (ULONG)status);
    }
    status = DriverStateInit(DriverObject);
    if (!NT_SUCCESS(status)) GuardCleanup();
    return status;
}

void GuardCleanup(void)
{
    if (g_KeepRoot != NULL) { ZwClose(g_KeepRoot); g_KeepRoot = NULL; }
    DriverStateClose();
}

// One more stage at the end of the history. A full history loses its oldest stages: the end of the trail is what
// matters after a hang. Only whole numbers go, because a part of a number reads as another stage.
static void StageHistoryAdd(BC250_STAGE Stage)
{
    WCHAR item[16];
    SIZE_T used = wcslen(g_History), drop = 0;

    if (!NT_SUCCESS(RtlStringCchPrintfW(item, RTL_NUMBER_OF(item), L"%u ", (ULONG)Stage))) return;
    while (used - drop + wcslen(item) >= RTL_NUMBER_OF(g_History))
        while (g_History[drop++] != L' ') {}
    RtlMoveMemory(g_History, g_History + drop, (used - drop + 1) * sizeof(WCHAR));
    (void)RtlStringCchCatW(g_History, RTL_NUMBER_OF(g_History), item);
}

void GuardStage(BC250_STAGE Stage)
{
    HANDLE key;
    UNICODE_STRING name;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !DriverStateReady()) return;
    KeWaitForSingleObject(&g_GuardStageLock, Executive, KernelMode, FALSE, NULL);
    if ((LONG)Stage == InterlockedCompareExchange(&g_LastStage, 0, 0)) {
        KeReleaseMutex(&g_GuardStageLock, FALSE);
        return;
    }
    InterlockedExchange(&g_LastStage, (LONG)Stage);
    StageHistoryAdd(Stage);

    if (NT_SUCCESS(OpenParameters(&key))) {
        WriteDword(key, L"LastStage", (ULONG)Stage);
        RtlInitUnicodeString(&name, L"StageHistory");
        ZwSetValueKey(key, &name, 0, REG_SZ, g_History, (ULONG)((wcslen(g_History) + 1) * sizeof(WCHAR)));
        ZwFlushKey(key);        // the point of a breadcrumb is that it is on disk before the next step runs
        ZwClose(key);
        KeReleaseMutex(&g_GuardStageLock, FALSE);
        GuardLog("stage %u", (ULONG)Stage);
        return;
    }
    KeReleaseMutex(&g_GuardStageLock, FALSE);
}

BC250_STAGE GuardLastStage(void)
{
    return (BC250_STAGE)InterlockedCompareExchange(&g_LastStage, 0, 0);
}

// A failed read is 0, not the default: a name outside the catalog (STATUS_INVALID_PARAMETER), a closed group or a
// state that is not ready all select the old variant of the gate that asked. BD-190: BootLogo and LabDiagnostics
// read 0 this way from tester.31 on, and nothing said so. The line below says it, bounded, so a support file
// shows the name, the status and the value chosen; tools/state/check_settings.py refuses an unknown name at build
// time. Nothing in GuardLog reads a setting, so the line cannot recurse.
#define BC250_SETTING_FAILURE_LINES 32
static LONG g_SettingReadFailures;

ULONG GuardReadSetting(_In_z_ PCWSTR Name, ULONG Default)
{
    ULONG value=0;NTSTATUS status=DriverStateNumber(L"",Name,TRUE,&value);
    if(NT_SUCCESS(status))return value;
    if(status==STATUS_OBJECT_NAME_NOT_FOUND)return Default;
    if(Bc250LogFirst(InterlockedIncrement(&g_SettingReadFailures), BC250_SETTING_FAILURE_LINES))
        GuardLog("setting %ws: read failed 0x%08X, 0 used instead of the default %lu",Name,status,Default);
    return 0;
}

// A REG_DWORD of the driver's Parameters key, read only. Absent is STATUS_OBJECT_NAME_NOT_FOUND, another type
// STATUS_OBJECT_TYPE_MISMATCH; *Value is 0 then.
static NTSTATUS ParameterDword(HANDLE Key, PCWSTR Name, _Out_ ULONG* Value)
{
    union { KEY_VALUE_PARTIAL_INFORMATION Info; UCHAR Bytes[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)]; } buffer;
    PKEY_VALUE_PARTIAL_INFORMATION info = &buffer.Info;     // the union aligns the bytes as the structure
    UNICODE_STRING name;
    ULONG length = 0;
    NTSTATUS status;

    *Value = 0;
    RtlInitUnicodeString(&name, Name);
    status = ZwQueryValueKey(Key, &name, KeyValuePartialInformation, info, sizeof(buffer), &length);
    if (!NT_SUCCESS(status)) return status;
    if (info->Type != REG_DWORD || info->DataLength != sizeof(ULONG)) return STATUS_OBJECT_TYPE_MISMATCH;
    RtlCopyMemory(Value, info->Data, sizeof(ULONG));
    return STATUS_SUCCESS;
}

// The hardware pointer switch, both flavours: EnableHardwarePointer (REG_DWORD under Parameters, read only in
// DriverEntry), the BC250_CURSOR_SETTING_* bits of dcn_cursor_shape.h. Absent, unreadable or of another type is 1,
// the hardware pointer on. Not a catalog setting: a catalog entry changes the CatalogId, which needs every consumer
// of the catalog built again (the reason of LabScaledPlane below). An administrator sets it with reg.exe; it takes
// effect at the next start of the driver.
static ULONG g_HardwarePointer = 1;

void GuardReadHardwarePointer(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (NT_SUCCESS(status)) {
        status = ParameterDword(key, L"EnableHardwarePointer", &value);
        ZwClose(key);
    }
    g_HardwarePointer = NT_SUCCESS(status) ? value : 1;
    GuardLog("cursor: setting EnableHardwarePointer %lu (Parameters, read only, 0x%08X)", g_HardwarePointer, status);
}

ULONG GuardHardwarePointerSetting(void)
{
    return g_HardwarePointer;
}

// BD-296: the router's kill switch DwmForceCpu, as the KMD sees it. The router reads it from
// HKLM\SOFTWARE\amdgpu-wddm\DesktopRouter. The KMD reads the copy in its own Parameters key, read only, through
// IoOpenDriverRegistryKey: an absolute path to the SOFTWARE hive is a driver isolation violation (Driver Verifier
// rules 33 and 36), and no driver handle reaches that hive. One writer keeps the two values equal:
// tools/release/installer/RouteSwitch.cs, which every route action of the control app and the installer use. Read
// in DriverEntry, once: the value takes effect at the next Windows restart, as the router's own value does. Not a
// catalog setting: like EnableHardwarePointer above, and because the switch is the recovery route of a broken
// desktop, which a plain registry write (reg.exe, the lab emergency channel) must be able to set without the state
// worker. The read is one of Bc250DesktopKillSwitch's inputs (gdi_admission.h); WddmStart takes the answer.
static int g_DesktopKillSwitch;

void GuardReadDesktopKillSwitch(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;
    int read;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (NT_SUCCESS(status)) {
        status = ParameterDword(key, L"DwmForceCpu", &value);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        if (status == STATUS_OBJECT_NAME_NOT_FOUND) {
            UNICODE_STRING name;
            OBJECT_ATTRIBUTES attributes;
            HANDLE defaults;

            RtlInitUnicodeString(&name, L"DefaultsV2");
            InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, key, NULL);
            if (NT_SUCCESS(ZwOpenKey(&defaults, KEY_QUERY_VALUE, &attributes))) {
                status = ParameterDword(defaults, L"DwmForceCpu", &value);
                ZwClose(defaults);
            }
        }
#endif
        ZwClose(key);
    }
    if (NT_SUCCESS(status)) read = BC250_KILL_SWITCH_READ_VALUE;
    else if (status == STATUS_OBJECT_NAME_NOT_FOUND) read = BC250_KILL_SWITCH_READ_ABSENT;
    else if (status == STATUS_OBJECT_TYPE_MISMATCH) read = BC250_KILL_SWITCH_READ_OTHER_TYPE;
    else read = BC250_KILL_SWITCH_READ_FAILED;
    g_DesktopKillSwitch = Bc250DesktopKillSwitch(read, value);
    // One line, in DriverEntry: absent and unreadable keep the answer of the release before BD-296 (off).
    GuardLog("desktop: kill switch DwmForceCpu %s, value %lu, status 0x%08X: %s",
             read == BC250_KILL_SWITCH_READ_VALUE ? "read" :
             read == BC250_KILL_SWITCH_READ_ABSENT ? "absent" :
             read == BC250_KILL_SWITCH_READ_OTHER_TYPE ? "other type" : "unreadable",
             value, (ULONG)status, g_DesktopKillSwitch ? "on, CPU route" : "off");
}

int GuardDesktopKillSwitch(void)
{
    return g_DesktopKillSwitch;
}

// BD-223: the DXVK desktop compositor switch DwmUseDxvk, as the KMD sees it. The router reads it from
// HKLM\SOFTWARE\amdgpu-wddm\DesktopRouter. The KMD reads the mirrored copy in its own Parameters key, read only,
// through IoOpenDriverRegistryKey: Driver Verifier isolation rules 33 and 36 forbid opening the SOFTWARE hive by an
// absolute path (as for DwmForceCpu above). Absent admits DXVK (default on); REG_DWORD 0, another type/size, or any
// open/query failure fails safe to 0 so WddmStart keeps SupportMultiPlaneOverlay off.
static int g_DesktopDxvk = 1;

void GuardReadDesktopDxvk(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;
    int read;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (NT_SUCCESS(status)) {
        status = ParameterDword(key, L"DwmUseDxvk", &value);
        ZwClose(key);
    }
    if (NT_SUCCESS(status)) read = BC250_KILL_SWITCH_READ_VALUE;
    else if (status == STATUS_OBJECT_NAME_NOT_FOUND) read = BC250_KILL_SWITCH_READ_ABSENT;
    else if (status == STATUS_OBJECT_TYPE_MISMATCH) read = BC250_KILL_SWITCH_READ_OTHER_TYPE;
    else read = BC250_KILL_SWITCH_READ_FAILED;
    g_DesktopDxvk = Bc250DesktopDxvkAdmitted(read, value);
    GuardLog("desktop: DXVK switch DwmUseDxvk %s, value %lu, status 0x%08X: %s",
             read == BC250_KILL_SWITCH_READ_VALUE ? "read" :
             read == BC250_KILL_SWITCH_READ_ABSENT ? "absent" :
             read == BC250_KILL_SWITCH_READ_OTHER_TYPE ? "other type" : "unreadable",
             value, (ULONG)status, g_DesktopDxvk ? "on, DXVK" : "off, MPO suppressed");
}

int GuardDesktopDxvk(void)
{
    return g_DesktopDxvk;
}

// The second half of the LargePages gate, both flavours: LargePagesSmallCarveout (REG_DWORD under Parameters, read
// only in DriverEntry). The catalog setting LargePages stays the master gate with its values 0, 1 and 2. This value
// says what a start with LargePages 1 or 2 does when the carve-out holds no 1 GiB physical boundary: 0, absent,
// unreadable, another type or any other number keeps the answer of every earlier driver (large pages off, the plain
// layout); 1 lets the start use the layout with the segment base on 2 MiB (wddm.c WddmSettleLargePageLayout). Not a
// catalog setting: the allowed set of LargePages is {0, 1, 2} in driver/state/catalog.json, so a new value of it is
// refused at the write and at the read, and a change of the set is a new CatalogId, on which an image that replaces
// the installed one does not start (tools/state/kmd_swap_catalog.py). A later catalog entry can replace this value.
// An administrator sets it with reg.exe; it takes effect at the next load of the driver.
static ULONG g_LargePagesSmallCarveout;
static BOOLEAN g_LargePagesSmallCarveoutPresent;

void GuardReadLargePagesSmallCarveout(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (NT_SUCCESS(status)) {
        status = ParameterDword(key, L"LargePagesSmallCarveout", &value);
        ZwClose(key);
    }
    g_LargePagesSmallCarveoutPresent = NT_SUCCESS(status) ? TRUE : FALSE;
    g_LargePagesSmallCarveout = (NT_SUCCESS(status) && value == 1) ? 1 : 0;
    GuardLog("wddm: setting LargePagesSmallCarveout %lu (Parameters, read only, value %lu, 0x%08X)",
             g_LargePagesSmallCarveout, value, status);
}

ULONG GuardLargePagesSmallCarveout(void)
{
    return g_LargePagesSmallCarveout;
}

ULONG GuardLargePagesSmallCarveoutForPhoenix(void)
{
    return g_LargePagesSmallCarveoutPresent ? g_LargePagesSmallCarveout : 1u;
}

// Opt-in 64 KiB host page table switches, both flavours: SystemPages64K and SystemSizes64K (REG_DWORD under
// Parameters, read only in DriverEntry). Absent, 0, unreadable, another type or any value other than 1 stays 0.
// SystemPages64K = 1 reports SysMem64KBPageSupported and LeafPageTableSizeFor64KPagesInBytes and translates
// 64 KiB leaf page table updates (vidmm.c). SystemSizes64K = 1 (honoured only when SystemPages64K == 1) also
// sizes and aligns eligible aperture allocations to 64 KiB (wddm.c WddmCreateAdmit). Kept outside the state
// catalog for the same reason as LargePagesSmallCarveout: an administrator sets them with reg.exe and they
// take effect on the next driver load without changing CatalogId.
static ULONG g_SystemPages64K;
static ULONG g_SystemSizes64K;

void GuardReadSystemPages64K(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS openStatus, pagesStatus, sizesStatus;
    ULONG pagesValue = 0, sizesValue = 0;

    openStatus = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (NT_SUCCESS(openStatus)) {
        pagesStatus = ParameterDword(key, L"SystemPages64K", &pagesValue);
        sizesStatus = ParameterDword(key, L"SystemSizes64K", &sizesValue);
        ZwClose(key);
    } else {
        pagesStatus = openStatus;
        sizesStatus = openStatus;
    }
    g_SystemPages64K = (NT_SUCCESS(pagesStatus) && pagesValue == 1) ? 1 : 0;
    g_SystemSizes64K = (g_SystemPages64K && NT_SUCCESS(sizesStatus) && sizesValue == 1) ? 1 : 0;
    GuardLog("wddm: setting SystemPages64K %lu (Parameters, read only, value %lu, 0x%08X)",
             g_SystemPages64K, pagesValue, pagesStatus);
    GuardLog("wddm: setting SystemSizes64K %lu (Parameters, read only, value %lu, 0x%08X)",
             g_SystemSizes64K, sizesValue, sizesStatus);
}

ULONG GuardSystemPages64K(void)
{
    return g_SystemPages64K;
}

ULONG GuardSystemSizes64K(void)
{
    return g_SystemSizes64K;
}

// Opt-in coupled pure-integer state-space DPM/CPU governor (DpmGovernorMode REG_DWORD under Parameters,
// read only in DriverEntry, both flavours, absent = 0). Only value 1 enables bc250_dpm_ss on positively
// identified BC-250 boards; any other value keeps the existing scalar governor (bc250_dpm). Kept outside
// the state catalog so administrators can A/B test without changing CatalogId.
static ULONG g_DpmGovernorMode;

void GuardReadDpmGovernorMode(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (NT_SUCCESS(status)) {
        status = ParameterDword(key, L"DpmGovernorMode", &value);
        ZwClose(key);
    }
    g_DpmGovernorMode = (NT_SUCCESS(status) && value == 1) ? 1 : 0;
    GuardLog("dpm: setting DpmGovernorMode %lu (Parameters, read only, value %lu, 0x%08X)",
             g_DpmGovernorMode, value, status);
}

ULONG GuardDpmGovernorMode(void)
{
    return g_DpmGovernorMode;
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// Lab flavour only, not a catalog setting: EnableVcn (REG_DWORD under Parameters, read only in DriverEntry,
// absent = 0). Only value 1 enables Phoenix VCN 4.0.2 bring-up when VCN 4.0.2 IP is discovered.
static ULONG g_LabPhoenixVcn;

void GuardLabReadPhoenixVcn(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (NT_SUCCESS(status)) {
        status = ParameterDword(key, L"EnableVcn", &value);
        ZwClose(key);
    }
    g_LabPhoenixVcn = (NT_SUCCESS(status) && value == 1) ? 1 : 0;
    GuardLog("phx: setting EnableVcn %lu (Parameters, read only, value %lu, 0x%08X)",
             g_LabPhoenixVcn, value, status);
}

ULONG GuardLabPhoenixVcn(void)
{
    return g_LabPhoenixVcn;
}

// BD-235 lab experiment, lab flavour only: the paging ring's start pointer.
// The seed is PagingRingStartBytes (REG_QWORD) with PagingRingStartNonce (REG_QWORD, nonzero), both in the driver's
// Parameters key. The driver only reads that key: driver package isolation makes Parameters read only for the
// driver (develop/driver-isolation.md, "should only be read at runtime and not modified"), and on this OS
// IoOpenDriverRegistryKey(DriverRegKeyParameters) refuses KEY_SET_VALUE with 0xC0000022 (arm-ringstart1 boot a).
// A seed is consumed once per nonce: the start writes the nonce as LabPagingRingStartNonce into the driver's internal
// persistent state (DriverRegKeyPersistentState, the place isolation gives a driver for its own runtime state) and
// flushes it BEFORE the seed goes to the shim. A later start that finds the same nonce there does not use the seed,
// so a bug check at the bring-up it changes cannot repeat at the next boot, even though the seed stays in
// Parameters until the lab script removes it. The flush is the same ZwFlushKey at the same point of the start as
// the boot-loop guard's own count (GuardCheckAndCountStart), so it holds for a bug check in the boot itself.
static PDRIVER_OBJECT g_LabDriverObject;
static ULONGLONG g_LabSeed, g_LabNonce;
static NTSTATUS g_LabSeedRead = STATUS_OBJECT_NAME_NOT_FOUND;
// BD-235 lab selector, the same way: PagingBoundaryMode (REG_DWORD, Parameters, read only at DriverEntry). 1, and
// any value but 0, and no value at all: the ring boundary pad of both flavours (bc250_ring.c, gfx.c
// GfxSdmaBoundaryLocked). 0: no pad on any ring, the behaviour before the fix, for a lab control run only. Not a
// catalog setting: a lab arm swaps the KMD image only, and the installed catalog, its identity and bc250kmd_cli stay
// those of the installed package.
static ULONG g_LabBoundaryMode = BC250_PAGING_BOUNDARY_RELEASE_MODE;


static NTSTATUS LabQueryQword(HANDLE Key, PCWSTR Name, _Out_ ULONGLONG* Value)
{
    union { KEY_VALUE_PARTIAL_INFORMATION Info; UCHAR Bytes[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONGLONG)]; } buffer;
    PKEY_VALUE_PARTIAL_INFORMATION info = &buffer.Info;     // the union aligns the bytes as the structure
    UNICODE_STRING name;
    ULONG length = 0;
    NTSTATUS status;

    *Value = 0;
    RtlInitUnicodeString(&name, Name);
    status = ZwQueryValueKey(Key, &name, KeyValuePartialInformation, info, sizeof(buffer), &length);
    if (!NT_SUCCESS(status)) return status;
    if (info->Type != REG_QWORD || info->DataLength != sizeof(ULONGLONG)) return STATUS_OBJECT_TYPE_MISMATCH;
    RtlCopyMemory(Value, info->Data, sizeof(ULONGLONG));
    return STATUS_SUCCESS;
}

// DriverEntry: the seed and its nonce, read only. Nothing is used yet.
void GuardLabReadPagingRingStart(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status, nonce, mode;
    ULONG value;

    g_LabDriverObject = DriverObject;
    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (!NT_SUCCESS(status)) {
        g_LabSeedRead = status;
        GuardLog("lab: paging ring start: Parameters key not opened for reading (0x%08X), nothing used", status);
        return;
    }
    g_LabSeedRead = LabQueryQword(key, L"PagingRingStartBytes", &g_LabSeed);
    nonce = LabQueryQword(key, L"PagingRingStartNonce", &g_LabNonce);
    mode = ParameterDword(key, L"PagingBoundaryMode", &value);
    ZwClose(key);
    if (mode == STATUS_OBJECT_NAME_NOT_FOUND)
        GuardLog("lab: paging boundary mode %lu: PagingBoundaryMode absent, the default (pad)", g_LabBoundaryMode);
    else {
        g_LabBoundaryMode = (NT_SUCCESS(mode) && value == 0) ? 0 : 1;
        GuardLog("lab: paging boundary mode %lu read (read only; value %lu, 0x%08X): 0 none (control), else pad",
                 g_LabBoundaryMode, value, mode);
    }
    if (g_LabSeedRead == STATUS_OBJECT_NAME_NOT_FOUND) return;
    if (!NT_SUCCESS(g_LabSeedRead) || !NT_SUCCESS(nonce) || g_LabSeed == 0 || g_LabNonce == 0) {
        GuardLog("lab: paging ring start not used: seed 0x%llX (0x%08X), nonce 0x%llX (0x%08X); two nonzero REG_QWORDs "
                 "expected", g_LabSeed, g_LabSeedRead, g_LabNonce, nonce);
        g_LabSeed = 0;
        g_LabSeedRead = STATUS_OBJECT_TYPE_MISMATCH;
        return;
    }
    GuardLog("lab: paging ring start 0x%llX nonce 0x%llX read (read only), for this start", g_LabSeed, g_LabNonce);
}

// The GDI hardware acceleration selector, lab flavour only, not a catalog setting: a lab arm swaps the KMD image
// only, and the installed catalog stays that of the installed package (docs/design/gdi-hw-accel.md).
// LabGdiHwAccel (REG_DWORD, Parameters, read only at DriverEntry): 1 opens the GDI gate whatever EnableGdiHwAccel says.
// 2 opens it too, with the engine path only: no compute dispatch is submitted (the bisection arm of the GDI timeouts).
// Absent or any other value leaves the gate to EnableGdiHwAccel. The selector can open the gate, never close it.
static BOOLEAN g_LabGdiHwAccel = FALSE;
static BOOLEAN g_LabGdiEngineOnly = FALSE;

void GuardLabReadGdiHwAccel(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (!NT_SUCCESS(status)) {
        GuardLog("lab: GDI selector: Parameters key not opened for reading (0x%08X), not used", status);
        return;
    }
    status = ParameterDword(key, L"LabGdiHwAccel", &value);
    ZwClose(key);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND) {
        GuardLog("lab: GDI selector absent, the gate is EnableGdiHwAccel (the default)");
        return;
    }
    g_LabGdiHwAccel = (BOOLEAN)(NT_SUCCESS(status) && (value == 1 || value == 2));
    g_LabGdiEngineOnly = (BOOLEAN)(NT_SUCCESS(status) && value == 2);
    GuardLog("lab: GDI selector read (read only; value %lu, 0x%08X): %s", value, status,
             g_LabGdiEngineOnly ? "gate open, engine path only (no dispatch)" :
             g_LabGdiHwAccel ? "gate open" : "not used, the gate is EnableGdiHwAccel");
}

// BD-223: the scaled plane selector, lab flavour only, not a catalog setting for the reason of LabGdiHwAccel above:
// a catalog entry changes the CatalogId, and a KMD image of another catalog fails DriverStateInit over the installed
// package. LabScaledPlane (REG_DWORD, Parameters, read only at DriverEntry) overrides the release default with the
// BC250_WDDM_SCALED_PLANE_* bits (wddm.c, docs/design/scaled-flip.md); WddmStart latches it. Absent or not a
// REG_DWORD leaves g_LabScaledPlaneSet FALSE (release default); explicit 0 sets g_LabScaledPlaneSet TRUE and 0.
static ULONG g_LabScaledPlane = 0;
static BOOLEAN g_LabScaledPlaneSet = FALSE;

void GuardLabReadScaledPlane(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (!NT_SUCCESS(status)) {
        GuardLog("lab: scaled plane selector: Parameters key not opened for reading (0x%08X), default", status);
        return;
    }
    status = ParameterDword(key, L"LabScaledPlane", &value);
    ZwClose(key);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND) {
        GuardLog("lab: scaled plane selector absent (release default)");
        return;
    }
    if (NT_SUCCESS(status)) {
        g_LabScaledPlane = value;
        g_LabScaledPlaneSet = TRUE;
    }
    GuardLog("lab: scaled plane selector read (read only; value 0x%lX, 0x%08X, set %u)",
             value, status, (ULONG)(g_LabScaledPlaneSet ? 1 : 0));
}

// BD-293 lab arm, lab flavour only: LabPowerDownFault (REG_DWORD, Parameters, read only at DriverEntry) names one
// step of the next retained way down (GpuSetPowerRetained, power.c) that reports a failure instead of running:
// 1 WddmSuspendRetained, 2 IhSetPowerRetained, 3 GfxSetPowerRetained, 4 PspSetPowerRetained, 5 GartSetPowerRetained.
// The selector fires once per DriverEntry read (GuardLabTakePowerDownFault clears it), so the D0 after it and every
// later transition of this load run normally. A resume from hibernation does not run DriverEntry again: the lab
// script deletes the value after the start that read it, and the next load reads nothing. Absent, not a REG_DWORD or
// outside 1-5 is 0 (no fault).
static volatile LONG g_LabPowerDownFault = 0;

void GuardLabReadPowerDownFault(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (!NT_SUCCESS(status)) {
        GuardLog("lab: power fault selector: Parameters key not opened for reading (0x%08X), no fault", status);
        return;
    }
    status = ParameterDword(key, L"LabPowerDownFault", &value);
    ZwClose(key);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND) return;     // the default: no line, every start would log it
    g_LabPowerDownFault = (NT_SUCCESS(status) && value >= 1 && value <= 5) ? (LONG)value : 0;
    GuardLog("lab: power fault selector read (read only; value %lu, 0x%08X): %s", value, status,
             g_LabPowerDownFault ? "the next way down fails at this step" : "not used");
}

BOOLEAN GuardLabPowerDownFault(ULONG Step)
{
    // Only the named step takes the fault, and only once.
    if (InterlockedCompareExchange(&g_LabPowerDownFault, 0, (LONG)Step) != (LONG)Step) return FALSE;
    GuardLog("power: lab fault at way-down step %lu (LabPowerDownFault, BD-293 arm): the step does not run", Step);
    return TRUE;
}

// Stage 2 of the hang recovery (docs/design/queue-reset.md), lab flavour only, not a catalog setting for the reason
// of LabScaledPlane above. LabQueueReset (REG_DWORD, Parameters, read only at DriverEntry): 1 lets ResetEngine reset
// the queue of node 0 (GFX) through the KIQ when the stage-1 wave kill did not drain. Any other value, absent or
// not a REG_DWORD is 0, which keeps node 0 at stage 1 only. Node 2 takes stage 2 in both flavours without the
// selector since the lab Q2 trials of 2026-11-04 (hang_recovery.h, Bc250QueueResetWanted). Since tester.38 node 0
// does too (BC250_QRESET_GFX_DEFAULT 1, BD-180 point 3): the selector then has no effect, and it stays only so that
// one constant can bring the lab-only rule back if the lab Q3 trial refutes the node-0 reset.
static ULONG g_LabQueueReset = 0;

void GuardLabReadQueueReset(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (!NT_SUCCESS(status)) {
        GuardLog("lab: queue reset selector: Parameters key not opened for reading (0x%08X), 0", status);
        return;
    }
    status = ParameterDword(key, L"LabQueueReset", &value);
    ZwClose(key);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND) {
        GuardLog("lab: queue reset selector absent, 0 (the default)");
        return;
    }
    // 2 (lab row Q6): ResetEngine runs no stage 2 on any node, so a hang that stage 1 does not drain goes on to
    // ResetFromTimeout and its queue resets (queue-reset.md section 13).
    g_LabQueueReset = (NT_SUCCESS(status) && (value == 1 || value == BC250_LAB_QRESET_ENGINE_OFF)) ? value : 0;
    GuardLog("lab: queue reset selector read (value 0x%lX, 0x%08X): stage 2 %s", value, status,
             g_LabQueueReset == BC250_LAB_QRESET_ENGINE_OFF ? "off in ResetEngine (row Q6)" :
             g_LabQueueReset ? "on" : "off");
}

// Lab rows Q3, Q5 and Q6 of docs/design/queue-reset.md, lab flavour only. LabGfxHang (node 0) and LabPagingHang
// (node 1) (REG_DWORD, Parameters, read only at DriverEntry) are each a delay in seconds, 5 to 600. The first
// submission of that node at least that long after the read waits on a fence slot that nothing writes: a CP
// WAIT_REG_MEM before a GFX job (gfx.c SubmitIbsLocked), an SDMA POLL_REGMEM in a paging job (GfxSubmitPagingAccess).
// The node stops, and the OS timeout runs ResetEngine and, if that fails, ResetFromTimeout. Each fires once per
// DriverEntry read. A disable and enable of the device or a boot runs DriverEntry again, so the lab script deletes
// the value after the start that read it: a bug check in the trial then cannot repeat at the next boot. Absent, not a
// REG_DWORD or outside 5-600 is 0 (no hang).
static volatile LONG g_LabHangArmed[2] = { 0, 0 };
static LONGLONG g_LabHangAt[2] = { 0, 0 };       // interrupt time, 100 ns units

static void LabReadHang(HANDLE Key, ULONG Node, PCWSTR Name)
{
    ULONG value = 0;
    NTSTATUS status = ParameterDword(Key, Name, &value);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND) return;     // the default: no line
    if (NT_SUCCESS(status) && value >= 5 && value <= 600) {
        g_LabHangAt[Node] = (LONGLONG)KeQueryInterruptTime() + (LONGLONG)value * 10000000LL;
        InterlockedExchange(&g_LabHangArmed[Node], 1);
    }
    GuardLog("lab: node %lu hang selector read (read only; value %lu, 0x%08X): %s", Node, value, status,
             g_LabHangArmed[Node] ? "one submission after the delay stops the node" : "not used");
}

void GuardLabReadEngineHang(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (!NT_SUCCESS(status)) {
        GuardLog("lab: hang selectors: Parameters key not opened for reading (0x%08X), no hang", status);
        return;
    }
    LabReadHang(key, 0, L"LabGfxHang");
    LabReadHang(key, 1, L"LabPagingHang");
    ZwClose(key);
}

BOOLEAN GuardLabTakeEngineHang(ULONG Node)
{
    if (Node > 1 || g_LabHangArmed[Node] == 0) return FALSE;
    if ((LONGLONG)KeQueryInterruptTime() < g_LabHangAt[Node]) return FALSE;
    return InterlockedCompareExchange(&g_LabHangArmed[Node], 0, 1) == 1;
}
// BD-295 lab arm, lab flavour only: LabCpuRevertFault (REG_DWORD, Parameters, read only at DriverEntry) is the bit
// mask of cpu.h (BC250_CPU_LAB_FAULT_*). Bit 1: the next revert that CpuStop runs reports a refusal and sends
// nothing, so the stop leaves the trial in the chip and writes the leftover mark. Bit 2: the first restore of a
// leftover at a start of this load reports a refusal and sends nothing, so the surface stays read-only until the
// worker's retry. Bit 4 (BD-297): the first start read stage of this load reports a refusal and sends nothing, so
// the worker tries it again. Each bit fires once per DriverEntry read. A disable and enable of the device runs DriverEntry
// again, so the lab script deletes the value after the start that needs it. Absent, not a REG_DWORD or with no
// known bit is 0 (no fault).
static volatile LONG g_LabCpuFault = 0;

void GuardLabReadCpuRevertFault(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (!NT_SUCCESS(status)) {
        GuardLog("lab: CPU revert fault selector: Parameters key not opened for reading (0x%08X), no fault", status);
        return;
    }
    status = ParameterDword(key, L"LabCpuRevertFault", &value);
    ZwClose(key);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND) return;     // the default: no line, every start would log it
    g_LabCpuFault = NT_SUCCESS(status)
        ? (LONG)(value & (BC250_CPU_LAB_FAULT_STOP_REVERT | BC250_CPU_LAB_FAULT_LEFTOVER |
                  BC250_CPU_LAB_FAULT_START_READ)) : 0;
    GuardLog("lab: CPU revert fault selector read (read only; value %lu, 0x%08X): mask %ld (1 stop revert, "
             "2 leftover restore, 4 start read)", value, status, g_LabCpuFault);
}

BOOLEAN GuardLabCpuFault(ULONG Bit)
{
    LONG before;
    // Only a bit that is set fires, and it fires once: the bit is cleared before the caller acts on it.
    before = InterlockedAnd(&g_LabCpuFault, ~(LONG)Bit);
    if (!(before & (LONG)Bit)) return FALSE;
    GuardLog("cpu: lab fault %lu (LabCpuRevertFault, BD-295/BD-297 arm): the step reports a refusal and sends nothing",
             Bit);
    return TRUE;
}

// StartDevice, after the boot-loop guard passed: the seed for this start's first fresh SDMA0 bring-up, or 0. The
// nonce is written and flushed first; any failure on the way gives 0. Without a seed, a marker of an earlier seed is
// deleted, so the internal state holds nothing once the lab script has removed the seed.
ULONGLONG GuardLabCommitPagingRingStart(void)
{
    UNICODE_STRING name;
    ULONGLONG marker = 0, seed = g_LabSeed, nonce = g_LabNonce;
    HANDLE key;
    NTSTATUS status, query;

    g_LabSeed = 0;      // one look per DriverEntry read; a second start in this boot finds the marker in any case
    if (g_LabDriverObject == NULL) return 0;
    if (seed == 0 && g_LabSeedRead != STATUS_OBJECT_NAME_NOT_FOUND) return 0;   // malformed: already logged
    status = IoOpenDriverRegistryKey(g_LabDriverObject, DriverRegKeyPersistentState, KEY_QUERY_VALUE | KEY_SET_VALUE, 0,
                                     &key);
    if (!NT_SUCCESS(status)) {
        if (seed != 0)
            GuardLog("lab: paging ring start 0x%llX nonce 0x%llX not used: persistent state not opened (0x%08X)", seed,
                     nonce, status);
        return 0;
    }
    RtlInitUnicodeString(&name, L"LabPagingRingStartNonce");
    query = LabQueryQword(key, L"LabPagingRingStartNonce", &marker);
    if (seed == 0) {
        if (query != STATUS_OBJECT_NAME_NOT_FOUND) {
            status = ZwDeleteValueKey(key, &name);
            if (NT_SUCCESS(status)) status = ZwFlushKey(key);
            GuardLog("lab: paging ring start: no seed, marker 0x%llX deleted (0x%08X)", marker, status);
        }
        ZwClose(key);
        return 0;
    }
    if (NT_SUCCESS(query) && marker == nonce) {
        ZwClose(key);
        GuardLog("lab: paging ring start 0x%llX nonce 0x%llX already consumed at an earlier start, not used", seed,
                 nonce);
        return 0;
    }
    status = ZwSetValueKey(key, &name, 0, REG_QWORD, &nonce, sizeof(nonce));
    if (NT_SUCCESS(status)) status = ZwFlushKey(key);
    ZwClose(key);
    if (!NT_SUCCESS(status)) {
        GuardLog("lab: paging ring start 0x%llX nonce 0x%llX not used: marker not written (0x%08X)", seed, nonce,
                 status);
        return 0;
    }
    GuardLog("lab: paging ring start 0x%llX nonce 0x%llX consumed: marker written and flushed, for the first SDMA0 "
             "bring-up", seed, nonce);
    return seed;
}

// BD-210 G1, lab flavour only, not a catalog setting for the reason of LabScaledPlane above. LabCpuVisibleOnDemand
// (REG_DWORD, Parameters, read only at DriverEntry): 0 gives the UMD and the type-0 LB7A allocations (BD-352) no
// CpuVisibleOnDemand, which is the create-time CPU view of the drivers before it, for an A/B of the address space of
// one process on one KMD. Absent,
// not a REG_DWORD or any other value keeps the flag, as the release flavour does.
static BOOLEAN g_LabCpuVisibleOnDemand = TRUE;

void GuardLabReadCpuVisibleOnDemand(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (!NT_SUCCESS(status)) {
        GuardLog("lab: cpu view on demand selector: Parameters key not opened for reading (0x%08X), on", status);
        return;
    }
    status = ParameterDword(key, L"LabCpuVisibleOnDemand", &value);
    ZwClose(key);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND) return;     // the default: no line, every start would log it
    g_LabCpuVisibleOnDemand = !(NT_SUCCESS(status) && value == 0);
    GuardLog("lab: cpu view on demand selector read (read only; value %lu, 0x%08X): %s", value, status,
             g_LabCpuVisibleOnDemand ? "on" : "off (create-time cpu view)");
}

// BD-352, lab flavour only, not a catalog setting for the reason of LabScaledPlane above. LabAllocLogMiB (REG_DWORD,
// Parameters, read only at DriverEntry): N from 1 to 4096 makes WddmCreateAllocation write one guard-log line for each
// UMD allocation and each type-0 LB7A allocation of at least N MiB, with the creating process, the size, the segment
// set and the CPU view bits (wddm.c). It attributes the CPU views of one process to their creates. The log ring keeps
// its first BC250_LOG_HEAD_LINES lines and wraps the rest, so a large N keeps a game load inside it. Absent, 0, not a
// REG_DWORD or out of range: no line.
static ULONG g_LabAllocLogMiB;

void GuardLabReadAllocLog(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (!NT_SUCCESS(status)) return;
    status = ParameterDword(key, L"LabAllocLogMiB", &value);
    ZwClose(key);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND) return;     // the default: no line, every start would log it
    g_LabAllocLogMiB = NT_SUCCESS(status) && value >= 1 && value <= 4096 ? value : 0;
    GuardLog("lab: allocation log selector read (read only; value %lu, 0x%08X): %s %lu MiB", value, status,
             g_LabAllocLogMiB ? "creates of at least" : "off, out of range:", g_LabAllocLogMiB ? g_LabAllocLogMiB : value);
}

ULONG GuardLabAllocLogMiB(void)
{
    return g_LabAllocLogMiB;
}

// The recorder of hardware accesses (access_record.c), lab flavour only, not a catalog setting for the same reason.
// Read LabAccessRecord at DriverEntry. Try Parameters first. Only an absent value permits DefaultsV2.
// A DWORD of 1 enables a log of the accesses in each PnP entry. Any other result disables recording.
void GuardLabReadAccessRecord(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    const char* source = "Parameters";
    ULONG value = 0;

    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (NT_SUCCESS(status)) {
        status = ParameterDword(key, L"LabAccessRecord", &value);
        // A fresh service can have only the DefaultsV2 child. A value in Parameters, even zero, takes precedence.
        if (status == STATUS_OBJECT_NAME_NOT_FOUND) {
            UNICODE_STRING name;
            OBJECT_ATTRIBUTES attributes;
            HANDLE defaults;

            source = "DefaultsV2";
            RtlInitUnicodeString(&name, L"DefaultsV2");
            InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, key, NULL);
            status = ZwOpenKey(&defaults, KEY_QUERY_VALUE, &attributes);
            if (NT_SUCCESS(status)) {
                status = ParameterDword(defaults, L"LabAccessRecord", &value);
                ZwClose(defaults);
            }
        }
        ZwClose(key);
    }
    AccessRecordEnable(NT_SUCCESS(status) ? value : 0);
    if (status != STATUS_OBJECT_NAME_NOT_FOUND)
        GuardLog("lab: access record selector from %s (read only, value %lu, 0x%08X)", source, value, status);
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    GuardLabReadPhoenixWddm(DriverObject);
#endif
}

#if defined(AMDGPU_WDDM_PHOENIX_KMD)
// Non-catalog lab Phoenix live WDDM 2.9 gate: reads Parameters\LabPhoenixWddm first and falls back to
// Parameters\DefaultsV2\LabPhoenixWddm when absent. 1 = live WDDM 2.9 start; any other result = M4 proof.
static BOOLEAN g_LabPhoenixWddm = FALSE;

void GuardLabReadPhoenixWddm(_In_ PDRIVER_OBJECT DriverObject)
{
    HANDLE key;
    NTSTATUS status;
    const char* source = "Parameters";
    ULONG value = 0;

    g_LabPhoenixWddm = FALSE;
    status = IoOpenDriverRegistryKey(DriverObject, DriverRegKeyParameters, KEY_QUERY_VALUE, 0, &key);
    if (NT_SUCCESS(status)) {
        status = ParameterDword(key, L"LabPhoenixWddm", &value);
        if (status == STATUS_OBJECT_NAME_NOT_FOUND) {
            UNICODE_STRING name;
            OBJECT_ATTRIBUTES attributes;
            HANDLE defaults;

            source = "DefaultsV2";
            RtlInitUnicodeString(&name, L"DefaultsV2");
            InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, key, NULL);
            status = ZwOpenKey(&defaults, KEY_QUERY_VALUE, &attributes);
            if (NT_SUCCESS(status)) {
                status = ParameterDword(defaults, L"LabPhoenixWddm", &value);
                ZwClose(defaults);
            }
        }
        ZwClose(key);
    }
    g_LabPhoenixWddm = (BOOLEAN)(NT_SUCCESS(status) && value == 1);
    if (status != STATUS_OBJECT_NAME_NOT_FOUND)
        GuardLog("lab: phoenix wddm selector from %s (read only, value %lu, 0x%08X): %s",
                 source, value, status, g_LabPhoenixWddm ? "live WDDM 2.9" : "off");
}
#endif
#endif

// BD-235: the ring boundary rule (bc250_ring.c, gfx.c). The lab flavour takes the arm's selector; the release flavour
// takes BC250_PAGING_BOUNDARY_RELEASE_MODE (bc250kmd.h).
ULONG GuardPagingBoundaryMode(void)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    return g_LabBoundaryMode;
#else
    return BC250_PAGING_BOUNDARY_RELEASE_MODE;
#endif
}

BOOLEAN GuardLabGdiHwAccel(void)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    return g_LabGdiHwAccel;
#else
    return FALSE;
#endif
}

ULONG GuardLabScaledPlane(void)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    return g_LabScaledPlane;
#else
    return 0;
#endif
}

BOOLEAN GuardLabScaledPlaneSet(void)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    return g_LabScaledPlaneSet;
#else
    return FALSE;
#endif
}
ULONG GuardLabQueueReset(void)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    return g_LabQueueReset;
#else
    return 0;
#endif
}

BOOLEAN GuardCpuVisibleOnDemand(void)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    return g_LabCpuVisibleOnDemand;
#else
    return TRUE;
#endif
}

BOOLEAN GuardLabGdiEngineOnly(void)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    return g_LabGdiEngineOnly;
#else
    return FALSE;
#endif
}

BOOLEAN GuardLabPhoenixWddm(void)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    return g_LabPhoenixWddm;
#else
    return FALSE;
#endif
}

// A one-shot gate: the value 1 is read and put back to 0 on disk before anything it opens has run, so a bugcheck
// behind the gate cannot repeat itself at the next boot (E16 run 007 did, once). Any other value is left alone.
ULONG GuardConsumeSetting(_In_z_ PCWSTR Name, ULONG Default)
{
    ULONG value=0,closed=0;
    NTSTATUS status=DriverStateNumber(L"",Name,TRUE,&value);
    if(status==STATUS_OBJECT_NAME_NOT_FOUND)return Default;
    if(!NT_SUCCESS(status))return 0;
    if(value==1) {
        // DriverStateSet includes the durable flush. Failure never grants the
        // experiment permission, including when the caller's default is 1.
        status=DriverStateSet(L"",Name,REG_DWORD,&closed,sizeof(closed));
        if(!NT_SUCCESS(status)) {
            GuardLog("gate: one-shot durable closure failed, refused (0x%08X)",status);
            return 0;
        }
    }
    return value;
}

NTSTATUS GuardCheckAndCountStart(_In_opt_ BC250_DEVICE* Device, BOOLEAN RequireDurable)
{
    HANDLE key;
    ULONG starts;
    BOOLEAN countWritten, countRead;
    NTSTATUS status;

    if (Device != NULL) {
        Device->StartBudgetEpoch = 0;   // set below only when this start's count is on the disk
        Device->StartsConfirmed = FALSE;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return RequireDurable ? STATUS_INVALID_DEVICE_STATE : STATUS_SUCCESS;
    }
    KeWaitForSingleObject(&g_GuardBudgetLock, Executive, KernelMode, FALSE, NULL);
    status = OpenParameters(&key);
    if (!NT_SUCCESS(status)) {
        KeReleaseMutex(&g_GuardBudgetLock, FALSE);
        GuardLog("guard: open failed 0x%08X, durable required %u",status,RequireDurable);
        return RequireDurable ? status : STATUS_SUCCESS; // retain display-only recovery policy
    }
    status=ReadDword(key, L"UnconfirmedStarts", &starts);
    // A genuinely absent value starts at zero. Unreadable or malformed data is
    // not a fresh budget for the full table. ReadDword initializes starts to zero.
    countRead = NT_SUCCESS(status) || status==STATUS_OBJECT_NAME_NOT_FOUND;
    if (!countRead) {
        GuardLog("guard: read failed 0x%08X, durable required %u",status,RequireDurable);
        if (RequireDurable) { ZwClose(key); KeReleaseMutex(&g_GuardBudgetLock, FALSE); return status; }
    }
    if (starts >= BC250_MAX_UNCONFIRMED_STARTS)
    {
        ZwClose(key);
        KeReleaseMutex(&g_GuardBudgetLock, FALSE);
        GuardLog("guard: %u starts nobody confirmed, refusing to start", starts);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    status=WriteDword(key, L"UnconfirmedStarts", starts + 1);
    countWritten=NT_SUCCESS(status);
    if (!NT_SUCCESS(status)) {
        GuardLog("guard: count write failed 0x%08X, durable required %u",status,RequireDurable);
        if (RequireDurable) { ZwClose(key); KeReleaseMutex(&g_GuardBudgetLock, FALSE); return status; }
    }
    status=ZwFlushKey(key);
    ZwClose(key);
    if (!NT_SUCCESS(status)) {
        KeReleaseMutex(&g_GuardBudgetLock, FALSE);
        GuardLog("guard: count flush failed 0x%08X, durable required %u",status,RequireDurable);
        if (RequireDurable) return status;
    } else if (countWritten) {
        if (Device != NULL) {
            Device->StartBudgetEpoch = g_StartConfirmEpoch;
            Device->StartsConfirmed = countRead && starts == 0;
        }
        KeReleaseMutex(&g_GuardBudgetLock, FALSE);
        GuardLog("guard: count %u -> %u flushed, durable required %u",starts,starts+1,RequireDurable);
    } else {
        KeReleaseMutex(&g_GuardBudgetLock, FALSE);
    }
    return STATUS_SUCCESS;
}

void GuardLog(_In_z_ const char* Format, ...)
{
    va_list arguments;
    char line[BC250_LOG_TEXT];
    BC250_LOG_LINE* entry;
    ULONGLONG now;
    KIRQL irql;

    // Zeroed, not just terminated: whatever is in here is copied to user mode by the log escape, and the bytes
    // past the terminator would otherwise be whatever this stack happened to hold.
    RtlZeroMemory(line, sizeof(line));
    va_start(arguments, Format);
    RtlStringCchVPrintfA(line, sizeof(line), Format, arguments);     // truncates rather than fails; always terminated
    va_end(arguments);

    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_ERROR_LEVEL, "bc250kmd: %s\n", line);

    // The ring needs a spin lock and therefore DISPATCH_LEVEL or below. Nothing in this driver logs from higher:
    // the interrupt routine, the DxgkCbSynchronizeExecution routine and the bugcheck display path are all silent
    // by design, and the one DDI the WDK allows above DISPATCH (DxgkDdiSetVidPnSourceAddress, annotated
    // _IRQL_requires_max_(PROFILE_LEVEL - 1)) checks before it logs. A caller that ever gets here from higher is
    // counted instead of taking the machine down, and the count is reported next to the lines.
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) { InterlockedIncrement(&g_LogAbove); return; }
    if (!g_LogReady) return;

    KeAcquireSpinLock(&g_LogLock, &irql);
    now = KeQueryInterruptTime();       // inside the lock, so that the times rise with the sequence numbers
    // BD-097: a summary's own lines go beside the ring, for the thread that claimed the diversion and for no
    // other. Their sequence numbers are the summary space's, so a reader can tell them from a ring line. A DPC
    // of that same thread's processor is not that thread's work: its line stays in the ring (see the claim above).
    if (g_SummaryThread != NULL && g_SummaryThread == (PVOID)KeGetCurrentThread() && !KeIsExecutingDpc())
    {
        if (g_SummaryWritten < BC250_LOG_SUMMARY_LINES)
        {
            entry = &g_Summary[g_SummaryWritten];
            entry->Sequence = SummaryBase() + g_SummaryWritten;
            entry->Milliseconds = (ULONG)((now - g_LogStart) / 10000ull);
            RtlCopyMemory(entry->Text, line, sizeof(entry->Text));
            g_SummaryWritten++;
        }
        else g_SummaryDropped++;
        KeReleaseSpinLock(&g_LogLock, irql);
        return;
    }
    if (g_LogNext >= BC250_LOG_RING_LINES) g_LogLost++;      // this line overwrites one the tail still held
    entry = &g_Log[LogSlot(g_LogNext)];
    entry->Sequence = g_LogNext++;
    entry->Milliseconds = (ULONG)((now - g_LogStart) / 10000ull);
    RtlCopyMemory(entry->Text, line, sizeof(entry->Text));
    KeReleaseSpinLock(&g_LogLock, irql);
}

// BD-097: claim the diversion for this thread, so that the lines it writes next go beside the ring instead of
// into it. FALSE when another thread holds it; the caller then writes to the ring, which is what every build
// before this one did. Call GuardLogSummaryEnd on every path out, including a failure of what it wraps.
BOOLEAN GuardLogSummaryBegin(void)
{
    KIRQL irql;
    BOOLEAN claimed = FALSE;

    if (!g_LogReady) return FALSE;
    KeAcquireSpinLock(&g_LogLock, &irql);
    if (g_SummaryThread == NULL)
    {
        // The next block of the summary space, so that a reader of the last one is refused instead of mixed.
        // The first summary of a driver load keeps block 0, which is BC250_LOG_SUMMARY_SEQ itself.
        if (g_SummaryTaken) g_SummaryBlock = (g_SummaryBlock + 1u) % BC250_LOG_SUMMARY_BLOCKS;
        g_SummaryTaken = TRUE;
        g_SummaryThread = (PVOID)KeGetCurrentThread();
        g_SummaryWritten = 0;
        g_SummaryDropped = 0;
        g_SummaryRingSeq = g_LogNext;
        claimed = TRUE;
    }
    KeReleaseSpinLock(&g_LogLock, irql);
    return claimed;
}

// Release the claim and say what the summary wrote: First is the sequence number of its first line, which is the
// one to read it from, Lines how many lines it holds, Dropped the lines that did not fit the buffer (0 unless the
// summary outgrows BC250_LOG_SUMMARY_LINES), RingSeq the ring sequence the summary was taken at, which is what
// places the block in the ring's own trail.
void GuardLogSummaryEnd(_Out_ ULONG* First, _Out_ ULONG* Lines, _Out_ ULONG* Dropped, _Out_ ULONG* RingSeq)
{
    KIRQL irql;

    KeAcquireSpinLock(&g_LogLock, &irql);
    *First = SummaryBase();
    *Lines = g_SummaryWritten;
    *Dropped = g_SummaryDropped;
    *RingSeq = g_SummaryRingSeq;
    if (g_SummaryThread == (PVOID)KeGetCurrentThread()) g_SummaryThread = NULL;
    KeReleaseSpinLock(&g_LogLock, irql);
}

// The sequence number the block in the summary buffer is read from now. A page read of the summary space answers
// it, so that a caller whose block has been replaced learns that from the same escape (BC250_ESCAPE_LOG.SummaryFrom).
ULONG GuardLogSummaryBase(void)
{
    KIRQL irql;
    ULONG base;

    KeAcquireSpinLock(&g_LogLock, &irql);
    base = SummaryBase();
    KeReleaseSpinLock(&g_LogLock, irql);
    return base;
}

// The sequence number the next line will get. Racy by nature and that is fine: its only use is to stamp "the
// first call of this DDI happened about here" next to a counter.
ULONG GuardLogSequence(void)
{
    return g_LogNext;
}

// For the bugcheck callback's dump pages (hang.c): names storage, reads none of it, so no lock at HIGH_LEVEL.
void GuardLogDumpRegion(_Outptr_ const void** Ring, _Out_ SIZE_T* RingBytes, _Outptr_ const void** Cursor)
{
    *Ring = g_Log;
    *RingBytes = sizeof(g_Log);
    *Cursor = &g_LogNext;
}

// Under the lock, so that Total and Lost are the same moment: a reader that saw a total from before a wrap and a
// lost count from after it would compute a gap that never existed.
void GuardLogStats(_Out_ ULONG* Total, _Out_ ULONG* Lost, _Out_ ULONG* Above)
{
    KIRQL irql;

    KeAcquireSpinLock(&g_LogLock, &irql);
    *Total = g_LogNext;
    *Lost = g_LogLost;
    KeReleaseSpinLock(&g_LogLock, irql);
    *Above = (ULONG)g_LogAbove;         // its own counter, never taken under the lock: nothing pairs with it
}

// Lines with a sequence number of at least From that the ring still holds, oldest first. Next is where to carry
// on; a return of 0 means there is nothing more. The gap between the protected head and the wrapping tail is
// skipped silently - Lost says how big it is.
ULONG GuardLogRead(ULONG From, _Out_writes_to_(Max, return) BC250_LOG_LINE* Lines, ULONG Max, _Out_ ULONG* Next)
{
    ULONG count = 0, sequence = From, oldest;
    KIRQL irql;

    *Next = From;
    if (Lines == NULL || Max == 0) return 0;

    // BD-097: the summary space, above every sequence number the ring can give. A read in it stays in it: when
    // its lines run out the count is 0 and Next does not move, which is what ends the caller's paging loop.
    if (From >= BC250_LOG_SUMMARY_SEQ)
    {
        ULONG offset;

        KeAcquireSpinLock(&g_LogLock, &irql);
        offset = From - BC250_LOG_SUMMARY_SEQ;
        sequence = offset % BC250_LOG_SUMMARY_LINES;
        // Nothing while another thread is writing a summary: the buffer is then half of this one and half of the
        // last. Nothing either for a block the buffer no longer holds, which is a reader that another caller's
        // summary overtook: a short read is an answer, a page of two summaries is not.
        if (g_SummaryThread == NULL && offset / BC250_LOG_SUMMARY_LINES == g_SummaryBlock)
            while (count < Max && sequence < g_SummaryWritten) Lines[count++] = g_Summary[sequence++];
        KeReleaseSpinLock(&g_LogLock, irql);
        *Next = From + count;
        return count;
    }

    KeAcquireSpinLock(&g_LogLock, &irql);
    // The head region: sequences 0 .. BC250_LOG_HEAD_LINES-1, kept for as long as the driver is loaded.
    while (count < Max && sequence < BC250_LOG_HEAD_LINES && sequence < g_LogNext)
        Lines[count++] = g_Log[sequence++];

    if (count < Max)
    {
        // The tail: the most recent BC250_LOG_TAIL_LINES from BC250_LOG_HEAD_LINES on. Anything older is gone.
        if (sequence < BC250_LOG_HEAD_LINES) sequence = BC250_LOG_HEAD_LINES;
        oldest = (g_LogNext > BC250_LOG_RING_LINES) ? g_LogNext - BC250_LOG_TAIL_LINES : BC250_LOG_HEAD_LINES;
        if (sequence < oldest) sequence = oldest;
        while (count < Max && sequence < g_LogNext) Lines[count++] = g_Log[LogSlot(sequence++)];
    }
    if (sequence > g_LogNext) sequence = g_LogNext;     // do not ask the tool to come back for nothing
    *Next = sequence;
    KeReleaseSpinLock(&g_LogLock, irql);
    return count;
}

// ---- the log, kept ---------------------------------------------------------------------------------------------
//
// E16 run 1 (0.7.2): with EnableFullWddm open, DxgkDdiStartDevice returned success, dxgkrnl called some DDIs,
// did not like an answer, stopped the device and unloaded the driver - and the ring went with the image, so the
// one run the ring was built for left nothing but "stage 39, 70, 79". Windows keeps no reason either
// (CM_PROB_FAILED_POST_START, problem status 0). Kto nie ma w głowie, ten ma w nogach (what the head forgets,
// the legs pay for): the ring can now be written out at the end of a stop.
//
// GuardLogKeep reads KeepLog in active Data (default 0). A synchronous write can wait without a timeout.
// In the lab, a recorded Start also saves its result with KeepLog off, in the current episode. This can be the
// stop that unwinds a failed start. A refusal before activation can use the load label or append to an earlier
// episode. Check the attempt and the final return in the text. The file label alone cannot identify a start.
//
// Each episode uses one text file in Logs under the shared directory of the driver (IoGetDriverDirectory,
// DriverDirectorySharedData). User mode finds this directory with GetSharedServiceDirectory. The command
// bc250kmd_cli state paths shows it. After activation, a start or stop begins an episode in GuardLogKeepEpisode.
// The name gives the UTC time of the first keep of the episode in milliseconds and the episode label.
// The writer creates the directory if needed. When Data is available, KeepStatus records the result of opening,
// writing or flushing the file. Check the contents too. A short write can still report success.
// GuardLogKeepRecording and GuardLogKeep share the same writer.
// PASSIVE_LEVEL only: DxgkDdiStopDevice is, and everything here (Zw file and registry calls, paged pool) needs it.
//
// Up to 0.7.216.3 every call made its own file, and a start with the tracing gates open calls this about fifteen
// times (startup.c at each stage, gfx.c at each CP step and RLC boundary, gpumem.c at the bootstrap TLB). Fifteen
// files of one start, each holding the same early lines, and nothing ever removed one: unit A reached 11993 files
// and 134 MB. A later call now APPENDS the lines the file does not hold yet, at a byte offset this file keeps
// itself, so the checkpoints stay in order and in one file, and a crash between two of them leaves everything that
// was written before it. Each append writes its own "-- keep" line first, so a reader still sees where the
// checkpoints were. The number of files is bounded as well: see KeepPrune below.
#define BC250_LOG_KEEP_LINE (BC250_LOG_TEXT + 32)   // "%6lu %6lu.%03lu " is 18 characters, CR LF, and room to spare
#define BC250_KEEP_DIRECTORY L"Logs"
#define BC250_KEEP_SCAN_BYTES 8192u                 // one directory page; about 90 names of ours
#define BC250_KEEP_DELETE_MAX 512u                  // deletes in one prune: a bound on the work a PnP start does

static WCHAR g_KeepPath[160];           // the open episode's file, or empty when the next keep opens one
static LONGLONG g_KeepBytes;            // bytes that file already holds; the offset the next write uses
static ULONG g_KeepFrom;                // the first ring sequence that is not in it yet
static ULONG g_KeepAppends;             // keeps of this episode, the first one included
static PCWSTR g_KeepLabel = L"load";    // what the episode is; before the first GuardLogKeepEpisode, the load

static NTSTATUS KeepCheckFile(HANDLE File, BOOLEAN Directory)
{
    FILE_ATTRIBUTE_TAG_INFORMATION tag;
    IO_STATUS_BLOCK io;
    NTSTATUS status = ZwQueryInformationFile(File, &io, &tag, sizeof(tag), FileAttributeTagInformation);
    if (!NT_SUCCESS(status)) return status;
    if ((tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !!(tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != !!Directory)
        return STATUS_OBJECT_TYPE_MISMATCH;
    return STATUS_SUCCESS;
}

// The Logs directory, made when it is missing. The caller closes the handle.
static NTSTATUS KeepOpenDirectory(_Out_ HANDLE* Directory)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK io;
    NTSTATUS status;

    *Directory = NULL;
    if (g_KeepRoot == NULL) return STATUS_INVALID_DEVICE_STATE;
    RtlInitUnicodeString(&path, BC250_KEEP_DIRECTORY);
    InitializeObjectAttributes(&attributes, &path,
        OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE, g_KeepRoot, NULL);
    status = ZwCreateFile(Directory, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &attributes, &io, NULL,
                          FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT, NULL, 0);
    if (!NT_SUCCESS(status)) { *Directory = NULL; return status; }
    status = KeepCheckFile(*Directory, TRUE);
    if (!NT_SUCCESS(status)) { ZwClose(*Directory); *Directory = NULL; }
    return status;
}

// One file in it, for writing. The caller closes the handle.
static NTSTATUS KeepOpenFile(HANDLE Directory, _In_z_ PCWSTR Name, ULONG Disposition, _Out_ HANDLE* File)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK io;
    NTSTATUS status;

    RtlInitUnicodeString(&path, Name);
    InitializeObjectAttributes(&attributes, &path,
        OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE, Directory, NULL);
    status = ZwCreateFile(File, FILE_GENERIC_WRITE | FILE_READ_ATTRIBUTES, &attributes, &io, NULL,
                          FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, Disposition,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT, NULL, 0);
    if (!NT_SUCCESS(status)) { *File = NULL; return status; }
    status = KeepCheckFile(*File, FALSE);
    if (!NT_SUCCESS(status)) { ZwClose(*File); *File = NULL; }
    return status;
}

static void KeepStatus(NTSTATUS Status)
{
    HANDLE key;

    if (!NT_SUCCESS(OpenParameters(&key))) return;
    WriteDword(key, L"KeepStatus", (ULONG)Status);
    ZwFlushKey(key);
    ZwClose(key);
}

// A new episode: one device start, or one device stop. The next GuardLogKeep opens a file of its own for it; every
// keep after that appends to the same file. It waits for a keep that is running, and it opens no file itself, so a path
// that then never keeps anything can call it (KeepLog closed, which is the release default).
void GuardLogKeepEpisode(_In_z_ PCWSTR Label)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&g_KeepLock, Executive, KernelMode, FALSE, NULL);
    g_KeepPath[0] = 0;
    g_KeepBytes = 0;
    g_KeepFrom = 0;
    g_KeepAppends = 0;
    g_KeepLabel = Label;
    KeReleaseMutex(&g_KeepLock, FALSE);
}

// Keep at most BC250_KEEP_FILES of our ring files, the newest ones (driver/kmd/guard_keep_prune.h). Two passes over
// the directory: the first finds the oldest name that may stay, the second deletes what is older. Both are bounded,
// and so is the number of deletes in one prune: this runs inside a device start, and a directory that an older
// driver left with twelve thousand files must not hold that start for seconds. The rest goes at the next prune.
// Called once per episode, when its file is created, so the directory gains one file and loses at least one.
static void KeepPrune(HANDLE Directory)
{
    UNICODE_STRING pattern, path;
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK io;
    BC250_KEEP_PRUNE* table;
    UCHAR* buffer;
    FILE_NAMES_INFORMATION* entry;
    WCHAR leaf[BC250_KEEP_NAME];
    ULONG offset, length, deleted = 0, failed = 0, pass, i;
    NTSTATUS status;

    table = (BC250_KEEP_PRUNE*)ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*table), BC250_TAG);
    buffer = (UCHAR*)ExAllocatePool2(POOL_FLAG_PAGED, BC250_KEEP_SCAN_BYTES, BC250_TAG);
    if (table == NULL || buffer == NULL)
    {
        if (table != NULL) ExFreePoolWithTag(table, BC250_TAG);
        if (buffer != NULL) ExFreePoolWithTag(buffer, BC250_TAG);
        return;
    }
    Bc250KeepPruneBegin(table);
    RtlInitUnicodeString(&pattern, BC250_KEEP_PATTERN);
    for (pass = 0; pass < 2; pass++)
    {
        BOOLEAN restart = TRUE;

        if (pass == 1 && Bc250KeepPruneLimit(table) == NULL) break;
        for (;;)
        {
            status = ZwQueryDirectoryFile(Directory, NULL, NULL, NULL, &io, buffer, BC250_KEEP_SCAN_BYTES,
                                          FileNamesInformation, FALSE, &pattern, restart);
            restart = FALSE;
            if (!NT_SUCCESS(status)) break;             // STATUS_NO_MORE_FILES ends it
            offset = 0;
            for (;;)
            {
                entry = (FILE_NAMES_INFORMATION*)(buffer + offset);
                length = entry->FileNameLength / sizeof(WCHAR);
                if (pass == 0) (void)Bc250KeepPruneOffer(table, entry->FileName, length);
                else if (Bc250KeepPruneGoes(table, entry->FileName, length))
                {
                    if (deleted + failed >= BC250_KEEP_DELETE_MAX) break;
                    // Bc250KeepPruneGoes has accepted the name, so it is shorter than the buffer. Terminated here,
                    // because a directory entry is not: the printing below takes a string, not a counted name.
                    for (i = 0; i < length; i++) leaf[i] = entry->FileName[i];
                    leaf[length] = 0;
                    RtlInitUnicodeString(&path, leaf);
                    InitializeObjectAttributes(&attributes, &path,
                        OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE, Directory, NULL);
                    if (NT_SUCCESS(ZwDeleteFile(&attributes))) deleted++; else failed++;
                }
                if (entry->NextEntryOffset == 0) break;
                offset += entry->NextEntryOffset;
                if (offset >= BC250_KEEP_SCAN_BYTES) break;     // a malformed chain must not walk off the buffer
            }
            if (pass == 1 && deleted + failed >= BC250_KEEP_DELETE_MAX) break;
        }
    }
    if (table->Offered > BC250_KEEP_FILES || deleted != 0 || failed != 0)
        GuardLog("keeplog: %lu ring file(s), %lu over the limit of %lu, %lu deleted, %lu refused",
                 (ULONG)table->Offered, Bc250KeepPruneGoing(table), (ULONG)BC250_KEEP_FILES, deleted, failed);
    ExFreePoolWithTag(buffer, BC250_TAG);
    ExFreePoolWithTag(table, BC250_TAG);
}

// The file of the episode, new or continued. Caller holds g_KeepLock.
static NTSTATUS KeepOpenEpisode(_Out_ HANDLE* File)
{
    HANDLE directory = NULL;
    LARGE_INTEGER now;
    TIME_FIELDS t;
    const BOOLEAN created = g_KeepPath[0] == 0;
    NTSTATUS status;

    *File = NULL;
    // The directory first. The handle stays open while a new file is made, because the prune enumerates through it.
    status = KeepOpenDirectory(&directory);
    if (!NT_SUCCESS(status)) return status;
    if (created)
    {
        KeQuerySystemTime(&now);
        RtlTimeToTimeFields(&now, &t);
        status = RtlStringCchPrintfW(g_KeepPath, RTL_NUMBER_OF(g_KeepPath),
                                     L"ring-%04d%02d%02d-%02d%02d%02d-%03d-%ws.log",
                                     t.Year, t.Month, t.Day, t.Hour, t.Minute, t.Second, t.Milliseconds,
                                     g_KeepLabel);
        // Before the new file, so that the file this episode is about to write is never a candidate for the prune.
        if (NT_SUCCESS(status)) KeepPrune(directory);
    }
    if (NT_SUCCESS(status))
        status = KeepOpenFile(directory, g_KeepPath, created ? FILE_OVERWRITE_IF : FILE_OPEN, File);
    ZwClose(directory);
    if (!NT_SUCCESS(status))
    {
        // The file of this episode is gone (deleted by hand, another volume): the next keep starts a new one rather
        // than failing for the rest of the episode.
        g_KeepPath[0] = 0;
        return status;
    }
    if (created) { g_KeepBytes = 0; g_KeepFrom = 0; }
    return STATUS_SUCCESS;
}

// Caller holds g_KeepLock.
static NTSTATUS KeepAppend(_In_ HANDLE File, _In_reads_bytes_(Bytes) char* Text, ULONG Bytes)
{
    IO_STATUS_BLOCK io;
    LARGE_INTEGER offset;
    NTSTATUS status;

    offset.QuadPart = g_KeepBytes;
    status = ZwWriteFile(File, NULL, NULL, NULL, &io, Text, Bytes, &offset, NULL);
    if (NT_SUCCESS(status)) g_KeepBytes += (LONGLONG)io.Information;
    return status;
}

#define BC250_KEEP_TEXT_BYTES (BC250_LOG_MAX_LINES * BC250_LOG_KEEP_LINE)

static NTSTATUS KeepHeader(_In_ HANDLE File, _Pre_writable_byte_size_(BC250_KEEP_TEXT_BYTES) char* Text)
{
    char* cursor = Text;
    size_t left = BC250_KEEP_TEXT_BYTES;
    ULONG total, lost, above;

    GuardLogStats(&total, &lost, &above);
    if (g_KeepBytes == 0)       // also after a first keep that could not write
        RtlStringCchPrintfExA(cursor, left, &cursor, &left, 0,
                              "bc250kmd 0x%08X log snapshot, %ws: %lu lines, %lu lost to the wrap, %lu dropped "
                              "above DISPATCH_LEVEL\r\n", BC250_KMD_VERSION, g_KeepLabel, total, lost, above);
    else
        RtlStringCchPrintfExA(cursor, left, &cursor, &left, 0,
                              "-- keep %lu from sequence %lu: %lu lines, %lu lost to the wrap, %lu dropped "
                              "above DISPATCH_LEVEL\r\n", g_KeepAppends, g_KeepFrom, total, lost, above);
    return KeepAppend(File, Text, (ULONG)(cursor - Text));
}

// A page of the ring at a time, the way the escape reads it. The round count is a bound, not a need: the ring holds
// RING_LINES and nothing logs during a stop, but a loop over a live structure gets a limit.
static NTSTATUS KeepLines(_In_ HANDLE File, _Pre_writable_size_(BC250_LOG_MAX_LINES) BC250_LOG_LINE* Page,
    _Pre_writable_byte_size_(BC250_KEEP_TEXT_BYTES) char* Text)
{
    ULONG rounds, from, next = 0, returned, i;
    NTSTATUS status;

    for (rounds = 0; rounds < BC250_LOG_RING_LINES / BC250_LOG_MAX_LINES + 2; rounds++)
    {
        char* cursor = Text;
        size_t left = BC250_KEEP_TEXT_BYTES;

        from = g_KeepFrom;
        returned = GuardLogRead(from, Page, BC250_LOG_MAX_LINES, &next);
        if (returned == 0) break;
        for (i = 0; i < returned; i++)
        {
            Page[i].Text[BC250_LOG_TEXT - 1] = 0;
            RtlStringCchPrintfExA(cursor, left, &cursor, &left, 0, "%6lu %6lu.%03lu %s\r\n", Page[i].Sequence,
                                  Page[i].Milliseconds / 1000, Page[i].Milliseconds % 1000, Page[i].Text);
        }
        // The one write whose failure matters: a full volume leaves a file that exists and is short, which is the
        // most misleading thing this function could produce.
        status = KeepAppend(File, Text, (ULONG)(cursor - Text));
        if (!NT_SUCCESS(status)) return status;
        g_KeepFrom = next;
        if (next <= from) break;
    }
    return STATUS_SUCCESS;
}

static void KeepRing(void)
{
    IO_STATUS_BLOCK io;
    HANDLE file;
    BC250_LOG_LINE* page;
    char* text;
    NTSTATUS status;

    KeWaitForSingleObject(&g_KeepLock, Executive, KernelMode, FALSE, NULL);
    status = KeepOpenEpisode(&file);
    if (NT_SUCCESS(status))
    {
        g_KeepAppends++;
        page = (BC250_LOG_LINE*)ExAllocatePool2(POOL_FLAG_NON_PAGED, BC250_LOG_MAX_LINES * sizeof(BC250_LOG_LINE), BC250_TAG);
        text = (char*)ExAllocatePool2(POOL_FLAG_PAGED, BC250_KEEP_TEXT_BYTES, BC250_TAG);
        status = page != NULL && text != NULL ? KeepHeader(file, text) : STATUS_INSUFFICIENT_RESOURCES;
        if (NT_SUCCESS(status)) status = KeepLines(file, page, text);
        // KeepStatus is the only voice this function has, so a file that is short or not on the disk must not be
        // reported as kept.
        if (NT_SUCCESS(status)) status = ZwFlushBuffersFile(file, &io);
        if (text != NULL) ExFreePoolWithTag(text, BC250_TAG);
        if (page != NULL) ExFreePoolWithTag(page, BC250_TAG);
        ZwClose(file);
    }
    KeepStatus(status);
    KeReleaseMutex(&g_KeepLock, FALSE);
}

void GuardLogKeep(void)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    if (GuardReadSetting(L"KeepLog", 0) == 0) return;
    KeepRing();
}

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
// A recording needs the final return even on the first install, when KeepLog is off.
void GuardLogKeepRecording(void)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || KeAreAllApcsDisabled()) return;
    KeepRing();
}

// All the bytes, or an error: ZwWriteFile can end with success before it wrote all of them.
static NTSTATUS KeepWriteAll(HANDLE File, LONGLONG Offset, _In_reads_bytes_(Bytes) const void* Data, ULONG Bytes)
{
    IO_STATUS_BLOCK io = {0};
    LARGE_INTEGER offset;
    NTSTATUS status;

    offset.QuadPart = Offset;
    status = ZwWriteFile(File, NULL, NULL, NULL, &io, (PVOID)Data, Bytes, &offset, NULL);
    return NT_SUCCESS(status) && io.Information != Bytes ? STATUS_UNEXPECTED_IO_ERROR : status;
}

// One binary file in the same directory: <Kind>-<UTC>-<Entry>.bin, the header and then the body. Each call makes a
// file of its own, so a second start of a device is a second file, and an existing file is never overwritten. The
// system time stands still between two interrupts of the clock: a name that is there already gives way to the one of
// the next millisecond. Success: all the bytes are written and flushed. After an error a part of the file can be there.
// The caller reports the result. KeepStatus belongs to the text log above, and a reader of it must not get this one.
NTSTATUS GuardKeepBinary(_In_z_ const char* Kind, _In_z_ const char* Entry,
                         _In_reads_bytes_(HeaderBytes) const void* Header, ULONG HeaderBytes,
                         _In_reads_bytes_opt_(BodyBytes) const void* Body, ULONG BodyBytes)
{
    WCHAR name[80];
    IO_STATUS_BLOCK io;
    HANDLE directory, file = NULL;
    LARGE_INTEGER now;
    TIME_FIELDS t;
    NTSTATUS status;
    ULONG tries = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || KeAreAllApcsDisabled()) return STATUS_INVALID_DEVICE_STATE;
    status = KeepOpenDirectory(&directory);
    if (NT_SUCCESS(status)) {
        KeQuerySystemTime(&now);
        do {
            RtlTimeToTimeFields(&now, &t);
            status = RtlStringCchPrintfW(name, RTL_NUMBER_OF(name), L"%hs-%04d%02d%02d-%02d%02d%02d-%03d-%hs.bin", Kind,
                                         t.Year, t.Month, t.Day, t.Hour, t.Minute, t.Second, t.Milliseconds, Entry);
            if (NT_SUCCESS(status)) status = KeepOpenFile(directory, name, FILE_CREATE, &file);
            now.QuadPart += 10000;      // 1 ms
        } while (status == STATUS_OBJECT_NAME_COLLISION && ++tries < 32);
        ZwClose(directory);
        if (NT_SUCCESS(status)) {
            status = KeepWriteAll(file, 0, Header, HeaderBytes);
            if (NT_SUCCESS(status) && BodyBytes != 0) status = KeepWriteAll(file, HeaderBytes, Body, BodyBytes);
            if (NT_SUCCESS(status)) status = ZwFlushBuffersFile(file, &io);
            ZwClose(file);
        }
    }
    return status;
}
#endif

// BD-195: a hot-plug step that stops the whole machine leaves no ring to read after the power cycle. With KeepLog
// set, the connector paths append the ring to the keep file before each new step, so the last line on the disk
// names the step that never returned. The keep is synchronous file I/O: PASSIVE_LEVEL with special kernel APCs on.
BOOLEAN GuardKeepActive(void)
{
    return KeGetCurrentIrql() == PASSIVE_LEVEL && !KeAreAllApcsDisabled() && GuardReadSetting(L"KeepLog", 0) != 0;
}

static void GuardStartConfirmed(void);

// Used only after the typed health policy has accepted the live start identity.
NTSTATUS GuardConfirmStartDurable(void)
{
    HANDLE key;
    NTSTATUS status;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    KeWaitForSingleObject(&g_GuardBudgetLock, Executive, KernelMode, FALSE, NULL);
    status=OpenParameters(&key);
    if (!NT_SUCCESS(status)) {
        KeReleaseMutex(&g_GuardBudgetLock, FALSE);
        return status;
    }
    status=WriteDword(key,L"UnconfirmedStarts",0);
    if (NT_SUCCESS(status)) status=ZwFlushKey(key);
    ZwClose(key);
    if (NT_SUCCESS(status)) GuardStartConfirmed();
    KeReleaseMutex(&g_GuardBudgetLock, FALSE);
    GuardLog("guard: healthy start confirmation persistence 0x%08X",status);
    return status;
}

// ---- settings the driver itself owns (cumode.c) -------------------------------------------------------------------
//
// GuardReadSetting folds "absent" into a default; the CU mode's boot guard must tell absent from zero and must know
// that a write reached the disk before the registers it protects are touched. PASSIVE_LEVEL only.

NTSTATUS GuardQuerySetting(_In_z_ PCWSTR Name, _Out_ ULONG* Value)
{
    // Settings resolve their package default; records still distinguish absent
    // from zero. No malformed value or API failure becomes an absent override.
    return DriverStateNumber(L"",Name,TRUE,Value);
}

// Written and flushed: success means it is on the disk.
NTSTATUS GuardStoreSetting(_In_z_ PCWSTR Name, ULONG Value)
{
    return DriverStateSet(L"",Name,REG_DWORD,&Value,sizeof(Value));
}

// Deleted and flushed; a value that was not there is success.
NTSTATUS GuardDeleteSetting(_In_z_ PCWSTR Name)
{
    return DriverStateClear(L"",Name);
}

// A volatile child of service state: the configuration manager drops it at every reboot, which is exactly the life
// of what it holds (this boot's firmware values, cumode.c). Never flushed; there is no disk copy to flush.
static NTSTATUS OpenVolatile(_In_z_ PCWSTR Subkey, BOOLEAN Create, _Out_ HANDLE* Key)
{
    return DriverStateOpenVolatile(Subkey,Create,Key);
}

NTSTATUS GuardVolatileQuery(_In_z_ PCWSTR Subkey, _In_z_ PCWSTR Name, _Out_ ULONG* Value)
{
    HANDLE key;
    NTSTATUS status;

    *Value = 0;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !DriverStateReady()) return STATUS_INVALID_DEVICE_STATE;
    status = OpenVolatile(Subkey, FALSE, &key);
    if (!NT_SUCCESS(status)) return status;
    status = ReadDword(key, Name, Value);
    ZwClose(key);
    return status;
}

NTSTATUS GuardVolatileStore(_In_z_ PCWSTR Subkey, _In_z_ PCWSTR Name, ULONG Value)
{
    HANDLE key;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !DriverStateReady()) return STATUS_INVALID_DEVICE_STATE;
    status = OpenVolatile(Subkey, TRUE, &key);
    if (!NT_SUCCESS(status)) return status;
    status = WriteDword(key, Name, Value);
    ZwClose(key);
    return status;
}

// ---- the M15.12 hang-recovery record (docs/archive/design/hang-recovery.md) ---------------------------------------
//
//   HangRecovery records of the state store   non-volatile, written and flushed by DxgkDdiResetEngine (wddm.c) and,
//                                             since TDR recovery S1, by DxgkDdiResetFromTimeout and
//                                             DxgkDdiRestartFromTimeout
//     Attempts, Recovered, NotDrained, Refused  REG_DWORD  counters (Bc250HangVerdictCounts), never reset here
//     LastVerdict                               REG_DWORD  BC250_HANG_VERDICT_*; 0 = a kill was under way
//     LastSeq, LastFence                        REG_DWORD  the newest ring sequence, the OS fence it would abort
//                                               verdict 8: LastSeq is BC250_HANG_ADMISSION_*; LastFence is 0
//     LastKills, LastMicros                     REG_DWORD  SQ_CMD writes issued, time spent in the kill loop
//     LastTime                                  REG_QWORD  KeQuerySystemTime of this write (UTC FILETIME)
//     LastVersion                               REG_DWORD  BC250_KMD_VERSION of the writer
//     WavesPending                              REG_DWORD  capture admitted, no snapshot persisted yet
//     LastPath                                  REG_DWORD  BC250_HANG_PATH_*: 1 ResetEngine, 2 ResetFromTimeout
//     AdapterRestarts                           REG_DWORD  RestartFromTimeout calls after a successful adapter reset
//                                                          (GuardRecordAdapterRestart); lower than the verdict 9
//                                                          count when dxgkrnl did not restart after a reset
//
// The log ring tells the same story in prose, but it is about 1024 lines in memory and does not outlive the 0x116
// that a refusal leads to; this does, because every write is flushed before the caller goes on (the pending one
// before the first SQ_CMD write, the verdict before ResetEngine returns). A subkey rather than values of
// Parameters: the kmd-deploy kit compares the value names of Parameters with its capture and recover-after-boot.ps1
// writes captured values back, and neither looks at subkeys, so the record is neither a postflight difference nor
// overwritten by a recovery. PASSIVE_LEVEL only. A failure is logged and otherwise ignored: evidence, never a gate.
static NTSTATUS AddOne(HANDLE Key, PCWSTR Name)
{
    ULONG value;
    NTSTATUS status = ReadDword(Key, Name, &value);     // sets value to 0 first, so absent counts from 0

    if (!NT_SUCCESS(status) && status != STATUS_OBJECT_NAME_NOT_FOUND) return status;
    return WriteDword(Key, Name, value + 1);
}

void GuardRecordHangRecoveryPath(ULONG Path, ULONG Verdict, ULONG Seq, ULONG Fence, ULONG Kills, ULONG Micros,
                                 BOOLEAN WavesPending)
{
    HANDLE parameters, key;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    LARGE_INTEGER now;
    ULONG counts = Bc250HangVerdictCounts(Verdict);
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !DriverStateReady()) return;
    status = OpenParameters(&parameters);
    if (!NT_SUCCESS(status)) {
        GuardLog("hang record: verdict %lu NOT persisted, Parameters open 0x%08X", Verdict, status);
        return;
    }
    RtlInitUnicodeString(&name, L"HangRecovery");
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, parameters, NULL);
    status = ZwCreateKey(&key, KEY_READ | KEY_WRITE, &attributes, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ZwClose(parameters);
    if (!NT_SUCCESS(status)) {
        GuardLog("hang record: verdict %lu NOT persisted, subkey create 0x%08X", Verdict, status);
        return;
    }
    if (NT_SUCCESS(status) && (counts & BC250_HANG_COUNT_ATTEMPT)) status = AddOne(key, L"Attempts");
    if (NT_SUCCESS(status) && (counts & BC250_HANG_COUNT_RECOVERED)) status = AddOne(key, L"Recovered");
    if (NT_SUCCESS(status) && (counts & BC250_HANG_COUNT_NOT_DRAINED)) status = AddOne(key, L"NotDrained");
    if (NT_SUCCESS(status) && (counts & BC250_HANG_COUNT_REFUSED)) status = AddOne(key, L"Refused");
    if (NT_SUCCESS(status)) status = WriteDword(key, L"LastVerdict", Verdict);
    if (NT_SUCCESS(status)) status = WriteDword(key, L"LastSeq", Seq);
    if (NT_SUCCESS(status)) status = WriteDword(key, L"LastFence", Fence);
    if (NT_SUCCESS(status)) status = WriteDword(key, L"LastKills", Kills);
    if (NT_SUCCESS(status)) status = WriteDword(key, L"LastMicros", Micros);
    if (NT_SUCCESS(status)) status = WriteDword(key, L"LastVersion", BC250_KMD_VERSION);
    if (NT_SUCCESS(status)) status = WriteDword(key, L"LastPath", Path);
    // A new attempt replaces the marker, including when capture is disabled.
    // Final verdicts do not hide a failed or interrupted snapshot write.
    if (NT_SUCCESS(status) && Verdict == BC250_HANG_VERDICT_PENDING)
        status = WriteDword(key, L"WavesPending", WavesPending ? 1u : 0u);
    if (NT_SUCCESS(status)) {
        KeQuerySystemTime(&now);
        RtlInitUnicodeString(&name, L"LastTime");
        status = ZwSetValueKey(key, &name, 0, REG_QWORD, &now.QuadPart, sizeof(now.QuadPart));
    }
    if (NT_SUCCESS(status)) status = ZwFlushKey(key);   // on the disk before the caller kills, or refuses into 0x116
    ZwClose(key);
    GuardLog("hang record: path %lu verdict %lu seq %lu fence %lu kills %lu %lu us, persisted 0x%08X", Path, Verdict,
             Seq, Fence, Kills, Micros, status);
}

void GuardRecordHangRecovery(ULONG Verdict, ULONG Seq, ULONG Fence, ULONG Kills, ULONG Micros, BOOLEAN WavesPending)
{
    GuardRecordHangRecoveryPath(BC250_HANG_PATH_ENGINE, Verdict, Seq, Fence, Kills, Micros, WavesPending);
}

// TDR recovery S1: AdapterRestarts plus one, flushed, when DxgkDdiRestartFromTimeout ends a successful adapter
// reset. Same rules as above: PASSIVE_LEVEL, a failure is logged and otherwise ignored.
void GuardRecordAdapterRestart(void)
{
    HANDLE parameters, key;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !DriverStateReady()) return;
    status = OpenParameters(&parameters);
    if (!NT_SUCCESS(status)) {
        GuardLog("hang record: adapter restart NOT persisted, Parameters open 0x%08X", status);
        return;
    }
    RtlInitUnicodeString(&name, L"HangRecovery");
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, parameters, NULL);
    status = ZwCreateKey(&key, KEY_READ | KEY_WRITE, &attributes, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ZwClose(parameters);
    if (!NT_SUCCESS(status)) {
        GuardLog("hang record: adapter restart NOT persisted, subkey create 0x%08X", status);
        return;
    }
    status = AddOne(key, L"AdapterRestarts");
    if (NT_SUCCESS(status)) status = ZwFlushKey(key);
    ZwClose(key);
    GuardLog("hang record: AdapterRestarts + 1, persisted 0x%08X", status);
}
// The buffer is driver-owned and initialized, never an escape pointer. Keep the
// failure header too: an empty partial read must not leave an old success visible.
NTSTATUS GuardRecordWaveSnapshot(const BC250_WAVE_HEADER* Header)
{
    HANDLE parameters, recovery, key;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    SECURITY_DESCRIPTOR descriptor;
    union { ULONG Align; UCHAR Bytes[128]; } aclStorage;
    PACL acl = (PACL)aclStorage.Bytes;
    // S-1-5-18 (SYSTEM) and S-1-5-32-544 (Administrators). Shader instructions
    // can belong to another client: keep the saved snapshot behind the live
    // command's administrator boundary, without restricting existing counters.
    static const ULONG systemSid[] = {0x00000101u, 0x05000000u, 18u};
    static const ULONG adminSid[] = {0x00000201u, 0x05000000u, 32u, 544u};
    NTSTATUS status;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !DriverStateReady())
        return STATUS_INVALID_DEVICE_STATE;
    if (Header->AbiVersion != BC250_WAVE_ABI_VERSION ||
        Header->WaveCount > BC250_WAVE_MAX_RECORDS || Header->Kind != BC250_WAVE_KIND_PRE_KILL ||
        Header->Bytes != sizeof(*Header) + Header->WaveCount * sizeof(BC250_WAVE_RECORD))
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&aclStorage, sizeof(aclStorage));
    status = RtlCreateSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION);
    if (NT_SUCCESS(status)) status = RtlCreateAcl(acl, sizeof(aclStorage.Bytes), ACL_REVISION);
    if (NT_SUCCESS(status)) status = RtlAddAccessAllowedAce(acl, ACL_REVISION, KEY_ALL_ACCESS, (PSID)systemSid);
    if (NT_SUCCESS(status)) status = RtlAddAccessAllowedAce(acl, ACL_REVISION, KEY_READ | DELETE, (PSID)adminSid);
    if (NT_SUCCESS(status)) status = RtlSetDaclSecurityDescriptor(&descriptor, TRUE, acl, FALSE);
    if (NT_SUCCESS(status)) status = RtlSetOwnerSecurityDescriptor(&descriptor, (PSID)systemSid, FALSE);
    if (!NT_SUCCESS(status)) return status;
    descriptor.Control |= SE_DACL_PROTECTED;
    status = OpenParameters(&parameters);
    if (!NT_SUCCESS(status)) return status;
    RtlInitUnicodeString(&name, L"HangRecovery");
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, parameters, NULL);
    status = ZwCreateKey(&recovery, KEY_READ | KEY_WRITE, &attributes, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ZwClose(parameters);
    if (!NT_SUCCESS(status)) return status;
    RtlInitUnicodeString(&name, L"Waves");
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, recovery, &descriptor);
    status = ZwCreateKey(&key, KEY_READ | KEY_WRITE | WRITE_DAC | WRITE_OWNER, &attributes, 0, NULL,
                         REG_OPTION_NON_VOLATILE, NULL);
    if (!NT_SUCCESS(status)) { ZwClose(recovery); return status; }
    status = ZwSetSecurityObject(key, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION |
                                PROTECTED_DACL_SECURITY_INFORMATION, &descriptor);
    RtlInitUnicodeString(&name, L"Snapshot");
    if (NT_SUCCESS(status)) status = ZwSetValueKey(key, &name, 0, REG_BINARY, (PVOID)Header, Header->Bytes);
    // Data first: a failed write must retain the pending marker. One SYSTEM
    // hive flush then persists both the snapshot and its completion marker.
    if (NT_SUCCESS(status)) status = WriteDword(recovery, L"WavesPending", 0);
    if (NT_SUCCESS(status)) status = ZwFlushKey(key);
    ZwClose(key);
    ZwClose(recovery);
    return status;
}

// ---- BD-122: why a start failed, where a Code 43 device can still be read ------------------------------------
//
// GitHub #38: two testers get CM_PROB_FAILED_POST_START, and start-confirm.log said only "device problem 43,
// LastStage 91" at every logon. Stage 91 is StageStartFailed, which Bc250StartDevice reaches from any of its
// `goto failed` steps, and the NTSTATUS went to the log ring alone ("start failed 0x%08X"). A device with Code 43
// answers no escape, so nothing could read that ring: the tester could not name the step and neither could we.
// GuardLogKeep would have kept it in a file, but it is gated on the KeepLog setting (0 in every release) and is
// not called on that path anyway.
//
// So every start attempt that does not end with a started device now leaves its reason in the registry, with no
// gate at all. The record is a subkey of the Data key of the active state generation, the key that OpenParameters
// opens (DriverStateOpenData, state_kernel.c). That key is in the shared persistent state of the service
// (DriverRegKeySharedPersistentState), under StateV2: the Active value names the generation, and the record is
// Generations\<Active>\Data\StartRecord. It is not in <service key>\Parameters\StartRecord, and the code has no
// fallback to that key. Before DriverStateActivate makes the store ready, or when the Data key does not open, no
// record is written, and one GuardLog line says so. Readers use the state reader of the installation
// (Open-DriverStateRecordView, tools/release/installer/state-reader.ps1), not a registry path.
//
//   StateV2\Generations\<Active>\Data\StartRecord
//     Result             REG_SZ     attempt | started | failed | guard   (the only value a reader may trust)
//     Step               REG_SZ     the step of Bc250StartDevice, "-" when none was named
//     SubStep            REG_SZ     the step inside WddmStart / GpuStartupInitialize, "-" when none
//     Status             REG_DWORD  the NTSTATUS of the failure (0 for attempt and started)
//     Stage              REG_DWORD  BC250_STAGE at the record: 91 for a failure, 90 for the guard's refusal
//     UnconfirmedStarts  REG_DWORD  the boot-loop count read from the same Data key at the record
//     Version            REG_DWORD  BC250_KMD_VERSION, so a reader knows which driver wrote this
//     TimeUtc            REG_SZ     UTC, yyyy-mm-ddThh:mm:ss.fffZ
//     Detail             REG_SZ     measured values of the refusing step (GuardStartDetail), failures only
//     Log                REG_MULTI_SZ  the BC250_START_RECORD_LINES ring lines that run UP TO the failure point
//                                   (GuardStartFailureMark), oldest first, failures only - not the teardown's own
//
// THE RULE THAT KEEPS THE RECORD CURRENT (requirement 2 of the defect, and what a consumer must implement):
// `Result` is written as "attempt" by GuardRecordStartAttempt at the top of every Bc250StartDevice, flushed,
// before any step of that start can fail - and `Log` is deleted in the same write. A failure then writes its
// values and sets `Result` to "failed" or "guard" LAST; a started device sets it to "started". Therefore
//   * Result "failed" or "guard" always belongs to the newest start attempt, and the step, status and lines next
//     to it are that attempt's;
//   * Result "started" means the newest attempt reached a started device, whatever an older boot had left here;
//   * Result "attempt" means the newest attempt neither failed nor finished - the machine stopped inside the
//     start (a bugcheck, a hang, AC loss), which is itself the answer. Such a record names NO step: it is written
//     once, at the top of the start, before any step runs, so Step is "-" and Stage is StageStartEnter. How far
//     that start got is in LastStage and StageHistory of the same Data key, which every stage flushes; the
//     consumers point a reader there. "attempt" also stands where a write of the record itself was torn (below).
// A stale failure can never be read as the current one, because the current attempt overwrote Result before it
// could fail, every value of the record is written again beside it, and a value that cannot be written is deleted
// rather than left standing. One case is outside this rule and cannot be inside it: a start refused above the
// attempt record, which is a device object this driver does not own (pnp.c) and must leave no trace for. The
// record then still belongs to the previous start, and the consumers compare TimeUtc with the boot's own time and
// say so. A reader that finds no subkey at all is reading a KMD older than 0.7.216.30.
//
// PASSIVE_LEVEL only, like every other writer in this file. dxgkrnl serializes PnP starts per adapter, and
// g_StartRecordLock serializes registry writes across co-resident adapters. A failure of any of these writes is
// logged in one line and otherwise ignored: this is evidence, never a gate, and a start must not fail because the
// registry did (requirement 4).
#define BC250_START_RECORD_LINES 64u            // the newest ring lines kept with a failure
#define BC250_START_RECORD_CHUNK 8u             // lines per GuardLogRead call: 8 * sizeof(BC250_LOG_LINE) of stack

// Per-adapter start-record storage lives in BC250_DEVICE.StartRecord so concurrent or interleaved starts on
// co-resident adapters never overwrite each other's step, sub-step, failure mark, detail, display-start state, or
// result. This bounded PDO-keyed mirror keeps the five level-zero fields readable for DxgkDdiCollectDiagnosticInfo
// when dxgkrnl passes hAdapter == NULL (diag_collect.c). Each slot uses an odd/even monotonic seqlock (Seq):
// writers increment Seq to odd before mutating Pdo or fields and to even after all stores complete, so lock-free
// level-zero readers never observe torn in-place updates or Pdo ABA across reset, eviction, or reclaim.
typedef struct _BC250_START_RECORD_SLOT {
    volatile LONG Seq;
    PVOID volatile Pdo;
    BC250_START_RESULT_STATE volatile Result;
    NTSTATUS volatile Status;
    ULONG volatile DisplayStart;
    PCWSTR volatile Step;
    PCWSTR volatile SubStep;
} BC250_START_RECORD_SLOT;

static BC250_START_RECORD_SLOT g_StartMirror[BC250_START_RECORD_SLOTS];
static KSPIN_LOCK g_StartMirrorLock;    // zero-initialized BSS spinlock is free on Windows
static ULONG g_StartMirrorNext;

static BC250_START_RECORD_SLOT* StartMirrorFindOrClaimLocked(_In_ PVOID Pdo)
{
    ULONG i;
    BC250_START_RECORD_SLOT* empty = NULL;
    BC250_START_RECORD_SLOT* unowned = NULL;

    for (i = 0; i < BC250_START_RECORD_SLOTS; i++) {
        PVOID cur = InterlockedCompareExchangePointer(&g_StartMirror[i].Pdo, NULL, NULL);
        if (cur == Pdo) return &g_StartMirror[i];
        if (cur == NULL) {
            if (empty == NULL) empty = &g_StartMirror[i];
        } else if (unowned == NULL && !AdapterOwnerIs(cur)) {
            unowned = &g_StartMirror[i];
        }
    }
    if (empty != NULL) return empty;
    if (unowned != NULL) return unowned;
    return &g_StartMirror[(g_StartMirrorNext++) % BC250_START_RECORD_SLOTS];
}

static void StartMirrorPublish(_In_ const BC250_DEVICE* Device)
{
    KIRQL irql;
    BC250_START_RECORD_SLOT* slot;
    PVOID pdo;

    if (Device == NULL) return;
    pdo = Device->PhysicalDeviceObject;
    if (pdo == NULL || KeGetCurrentIrql() > DISPATCH_LEVEL) return;
    KeAcquireSpinLock(&g_StartMirrorLock, &irql);
    slot = StartMirrorFindOrClaimLocked(pdo);
    (void)InterlockedIncrement(&slot->Seq);     // odd: writer active (full barrier)
    slot->Pdo = pdo;
    slot->Step = Device->StartRecord.Step;
    slot->SubStep = Device->StartRecord.SubStep;
    slot->DisplayStart = Device->StartRecord.DisplayStart;
    slot->Status = Device->StartRecord.Status;
    slot->Result = Device->StartRecord.Result;
    (void)InterlockedIncrement(&slot->Seq);     // even: snapshot consistent (full barrier)
    KeReleaseSpinLock(&g_StartMirrorLock, irql);
}

void GuardReleaseStartRecord(_In_opt_ PVOID PhysicalDeviceObject)
{
    KIRQL irql;
    ULONG i;

    if (PhysicalDeviceObject == NULL || KeGetCurrentIrql() > DISPATCH_LEVEL) return;
    KeAcquireSpinLock(&g_StartMirrorLock, &irql);
    for (i = 0; i < BC250_START_RECORD_SLOTS; i++) {
        if (InterlockedCompareExchangePointer(&g_StartMirror[i].Pdo, NULL, NULL) == PhysicalDeviceObject) {
            (void)InterlockedIncrement(&g_StartMirror[i].Seq);
            g_StartMirror[i].Pdo = NULL;
            g_StartMirror[i].Result = Bc250StartResultNone;
            g_StartMirror[i].Status = STATUS_SUCCESS;
            g_StartMirror[i].DisplayStart = BC250_DISPLAY_START_UNKNOWN;
            g_StartMirror[i].Step = NULL;
            g_StartMirror[i].SubStep = NULL;
            (void)InterlockedIncrement(&g_StartMirror[i].Seq);
            break;
        }
    }
    KeReleaseSpinLock(&g_StartMirrorLock, irql);
}

void GuardStartStep(_Inout_opt_ BC250_DEVICE* Device, _In_opt_z_ PCWSTR Step)
{
    if (Device == NULL) return;
    Device->StartRecord.Step = Step;
    Device->StartRecord.SubStep = NULL;     // a new step owns no sub-step until one names itself
    StartMirrorPublish(Device);
}

void GuardStartSubStep(_Inout_opt_ BC250_DEVICE* Device, _In_opt_z_ PCWSTR SubStep)
{
    if (Device == NULL) return;
    Device->StartRecord.SubStep = SubStep;
    StartMirrorPublish(Device);
}

// The ring sequence at the moment a failure became known, before any cleanup of that failure ran. The record is
// written last on the failure path, and the teardown of a GPU that had already started writes dozens of GuardLog
// lines of its own (WddmStop, GartStop, PspStop, GfxStop and the rest): without this mark the 64 kept lines would
// hold that unwind and not the step that refused, which is the one thing the record exists for. The first caller
// of a start wins, because the earliest failure point is where the lines must end. Per-adapter, safe at any IRQL.
void GuardStartFailureMark(_Inout_opt_ BC250_DEVICE* Device)
{
    if (Device == NULL || Device->StartRecord.LogMarked) return;
    Device->StartRecord.LogMark = GuardLogSequence();
    Device->StartRecord.LogMarked = 1;
}

// BD-341: the display-start state of this start (display_start.h). Per-adapter; every record carries it, a started
// one too: "started without a firmware display" is a fact that a support file needs.
void GuardStartDisplay(_Inout_opt_ BC250_DEVICE* Device, ULONG State)
{
    if (Device == NULL) return;
    Device->StartRecord.DisplayStart = State;
    StartMirrorPublish(Device);
}

// GitHub #38: one line of measured values for a step whose NTSTATUS alone does not say which rule refused it (the
// inherited timing). Per-adapter: every attempt clears it, a failure or a refusal writes it as Detail, every other
// record deletes Detail. Integer conversions only, so any IRQL; a line too long for the buffer is kept truncated.
void GuardStartDetail(_Inout_opt_ BC250_DEVICE* Device, _In_z_ _Printf_format_string_ PCWSTR Format, ...)
{
    va_list args;
    if (Device == NULL || Format == NULL) return;
    va_start(args, Format);
    (void)RtlStringCchVPrintfW(Device->StartRecord.Detail, RTL_NUMBER_OF(Device->StartRecord.Detail), Format, args);
    va_end(args);
}

static NTSTATUS WriteString(HANDLE Key, PCWSTR Name, PCWSTR Value)
{
    UNICODE_STRING name;

    RtlInitUnicodeString(&name, Name);
    return ZwSetValueKey(Key, &name, 0, REG_SZ, (PVOID)Value, (ULONG)((wcslen(Value) + 1) * sizeof(WCHAR)));
}

static void DeleteString(HANDLE Key, PCWSTR Name)
{
    UNICODE_STRING name;

    RtlInitUnicodeString(&name, Name);
    (void)ZwDeleteValueKey(Key, &name);     // absent is the wanted end state too: nothing depends on the result
}

// UTC, because that is the clock every log in this project uses. KeQuerySystemTime is already UTC.
static void StartRecordTime(_Out_writes_(Chars) PWSTR Buffer, SIZE_T Chars)
{
    LARGE_INTEGER now;
    TIME_FIELDS fields;

    Buffer[0] = 0;
    KeQuerySystemTime(&now);
    RtlTimeToTimeFields(&now, &fields);
    if (!NT_SUCCESS(RtlStringCchPrintfW(Buffer, Chars, L"%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", (int)fields.Year,
                                        (int)fields.Month, (int)fields.Day, (int)fields.Hour, (int)fields.Minute,
                                        (int)fields.Second, (int)fields.Milliseconds)))
        Buffer[0] = 0;
}

// The ring lines that run up to the failure as one REG_MULTI_SZ, oldest first: exactly the text GuardLog wrote, so
// a line here never holds more than bc250kmd_cli log would print (at most 159 characters, BC250_LOG_TEXT). Mark is
// the sequence the failure was noticed at, or 0 for the newest lines of all (a refusal that runs no cleanup); every
// line at or above it belongs to the unwind that followed and is left out. The buffer comes from paged pool -
// 64 * 160 WCHAR is far too much for a PnP stack - and the lines are read in small chunks.
static NTSTATUS StartRecordLog(HANDLE Key, ULONG Mark, _Out_ ULONG* Written)
{
    const SIZE_T chars = (SIZE_T)BC250_START_RECORD_LINES * BC250_LOG_TEXT + 1;
    BC250_LOG_LINE chunk[BC250_START_RECORD_CHUNK];
    UNICODE_STRING name;
    PWSTR buffer;
    SIZE_T used = 0;
    ULONG total, lost, above, from, next, got, i, lines = 0;
    BOOLEAN past = FALSE;
    NTSTATUS status;

    *Written = 0;
    buffer = (PWSTR)ExAllocatePool2(POOL_FLAG_PAGED, chars * sizeof(WCHAR), BC250_TAG);
    if (buffer == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    GuardLogStats(&total, &lost, &above);
    if (Mark != 0 && Mark < total) total = Mark;    // the failure point, not the end of the teardown's lines
    from = (total > BC250_START_RECORD_LINES) ? total - BC250_START_RECORD_LINES : 0;
    while (lines < BC250_START_RECORD_LINES && !past)
    {
        got = GuardLogRead(from, chunk, BC250_START_RECORD_CHUNK, &next);
        if (got == 0) break;
        for (i = 0; i < got && lines < BC250_START_RECORD_LINES; i++)
        {
            const char* text = chunk[i].Text;
            SIZE_T j = 0;

            // At or past the failure point: everything from here on is the cleanup that ran after the failure, and
            // the ring may have wrapped past the mark while it ran. The sequence numbers only grow, so stop.
            if (chunk[i].Sequence >= total) { past = TRUE; break; }
            // An empty line would end the REG_MULTI_SZ in the middle of it. GuardLog never writes one; skip it
            // rather than lose every line after it.
            if (text[0] == '\0') continue;
            // ANSI to WCHAR by hand: the ring holds printable ASCII that this driver printed itself, so there is
            // no locale, no conversion table and no allocation in the way.
            while (text[j] != '\0' && j + 1 < BC250_LOG_TEXT && used + j + 2 <= chars)
            {
                buffer[used + j] = (WCHAR)(UCHAR)text[j];
                j++;
            }
            buffer[used + j] = L'\0';
            used += j + 1;
            lines++;
        }
        if (next == from) break;        // the ring gave what it has; do not spin on it
        from = next;
    }
    buffer[used] = L'\0';               // the empty string that ends a REG_MULTI_SZ
    RtlInitUnicodeString(&name, L"Log");
    status = ZwSetValueKey(Key, &name, 0, REG_MULTI_SZ, buffer, (ULONG)((used + 1) * sizeof(WCHAR)));
    ExFreePoolWithTag(buffer, BC250_TAG);
    *Written = lines;
    return status;
}

// A value this record could not write is removed instead of left behind: an older start's value beside a newer
// Result is the one lie the record must never tell. A failed delete can only mean the hive is beyond our reach,
// and the Result write below is then skipped anyway, so its status is nothing to act on.
static NTSTATUS WriteStringOrClear(HANDLE Key, PCWSTR Name, PCWSTR Value)
{
    NTSTATUS status = WriteString(Key, Name, Value);

    if (!NT_SUCCESS(status)) DeleteString(Key, Name);
    return status;
}

static NTSTATUS WriteDwordOrClear(HANDLE Key, PCWSTR Name, ULONG Value)
{
    NTSTATUS status = WriteDword(Key, Name, Value);

    if (!NT_SUCCESS(status)) DeleteString(Key, Name);
    return status;
}

// The first failure of a record's writes, for the one decision that depends on it: whether the real Result may be
// written at all. Every write is still attempted, whatever an earlier one answered.
static void StartRecordKeep(_Inout_ NTSTATUS* First, NTSTATUS Status)
{
    if (NT_SUCCESS(*First) && !NT_SUCCESS(Status)) *First = Status;
}

// One record. Result is what a reader trusts (see the rule above); Failed says whether the ring lines belong with
// it. Every failure here ends in one GuardLog line and nothing else: the caller's status is never touched.
static void StartRecordWrite(_In_ const BC250_DEVICE* Device, _In_z_ PCWSTR Result, BOOLEAN Failed, NTSTATUS Reason)
{
    HANDLE parameters, key;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    WCHAR time[32];
    PCWSTR step = Device->StartRecord.Step ? Device->StartRecord.Step : L"-";
    PCWSTR sub = Device->StartRecord.SubStep ? Device->StartRecord.SubStep : L"-";
    ULONG mark = Device->StartRecord.LogMark;   // 0 until a failure path marked one: then the lines end there
    ULONG display = Device->StartRecord.DisplayStart;
    ULONG starts = 0, lines = 0;
    NTSTATUS status, first = STATUS_SUCCESS, logStatus = STATUS_SUCCESS;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !DriverStateReady()) {
        GuardLog("start record %ws: not written, IRQL or no Parameters path", Result);
        return;
    }
    KeWaitForSingleObject(&g_StartRecordLock, Executive, KernelMode, FALSE, NULL);
    status = OpenParameters(&parameters);
    if (!NT_SUCCESS(status)) {
        KeReleaseMutex(&g_StartRecordLock, FALSE);
        GuardLog("start record %ws: not written, Parameters open 0x%08X", Result, status);
        return;
    }
    // The boot-loop count belongs with a guard refusal and tells a failure apart from a refusal; ReadDword sets
    // it to 0 first, so an absent or unreadable value records 0 rather than a stale number.
    (void)ReadDword(parameters, L"UnconfirmedStarts", &starts);
    RtlInitUnicodeString(&name, L"StartRecord");
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, parameters, NULL);
    status = ZwCreateKey(&key, KEY_READ | KEY_WRITE, &attributes, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ZwClose(parameters);
    if (!NT_SUCCESS(status)) {
        KeReleaseMutex(&g_StartRecordLock, FALSE);
        GuardLog("start record %ws: not written, subkey create 0x%08X", Result, status);
        return;
    }
    StartRecordTime(time, RTL_NUMBER_OF(time));
    // "attempt" first on every path: a torn or half-failed write then leaves a record nobody reads as a reason,
    // instead of a reason belonging to another start. The real Result is the last value written.
    //
    // No write below is skipped because an earlier one failed, and a value that could not be written is deleted:
    // a short-circuit here would leave an older boot's Step, Status or Log standing beside this start's fresh
    // Result, which a reader would then print as the current reason (a damaged or full hive is exactly the kind of
    // machine this record is for). `first` only decides whether the real Result may be written at all; if any value
    // of the record is missing, Result stays "attempt", which no consumer reads as a reason.
    StartRecordKeep(&first, WriteStringOrClear(key, L"Result", L"attempt"));
    StartRecordKeep(&first, WriteStringOrClear(key, L"Step", step));
    StartRecordKeep(&first, WriteStringOrClear(key, L"SubStep", sub));
    StartRecordKeep(&first, WriteDwordOrClear(key, L"Status", (ULONG)Reason));
    StartRecordKeep(&first, WriteDwordOrClear(key, L"Stage", (ULONG)GuardLastStage()));
    StartRecordKeep(&first, WriteDwordOrClear(key, L"UnconfirmedStarts", starts));
    StartRecordKeep(&first, WriteDwordOrClear(key, L"Version", BC250_KMD_VERSION));
    StartRecordKeep(&first, WriteStringOrClear(key, L"TimeUtc", time));
    StartRecordKeep(&first, WriteDwordOrClear(key, L"DisplayStart", display));
    if (Failed && Device->StartRecord.Detail[0] != L'\0')
        StartRecordKeep(&first, WriteStringOrClear(key, L"Detail", Device->StartRecord.Detail));
    else DeleteString(key, L"Detail");
    // The lines belong to the failure they were written for. An attempt or a started device deletes them, and so
    // does a failed write of them, so that no reader can pair this start's Result with another start's log.
    if (Failed) {
        logStatus = StartRecordLog(key, mark, &lines);
        if (!NT_SUCCESS(logStatus)) { DeleteString(key, L"Log"); lines = 0; }
    } else DeleteString(key, L"Log");
    status = first;
    if (NT_SUCCESS(status)) status = WriteStringOrClear(key, L"Result", Result);
    if (NT_SUCCESS(status)) status = ZwFlushKey(key);   // on the disk before the start returns Code 43 to dxgkrnl
    ZwClose(key);
    KeReleaseMutex(&g_StartRecordLock, FALSE);
    GuardLog("start record %ws %ws %ws 0x%08X, %u lines, write 0x%08X", Result, step, sub, Reason, lines, status);
    if (!NT_SUCCESS(logStatus)) GuardLog("start record %ws: log lines not kept, 0x%08X", Result, logStatus);
}

// The top of Bc250StartDevice: this attempt owns this adapter's record from here on. Nothing of this adapter's last
// start is left to pair with it - not its step, not its detail line and not its failure point.
void GuardRecordStartAttempt(_Inout_opt_ BC250_DEVICE* Device)
{
    if (Device == NULL) return;
    Device->StartRecord.Step = NULL;
    Device->StartRecord.SubStep = NULL;
    Device->StartRecord.Detail[0] = L'\0';
    Device->StartRecord.DisplayStart = BC250_DISPLAY_START_UNKNOWN;
    Device->StartRecord.LogMark = 0;
    Device->StartRecord.LogMarked = 0;
    Device->StartRecord.Status = STATUS_SUCCESS;
    Device->StartRecord.Result = Bc250StartResultAttempt;
    StartMirrorPublish(Device);
    StartRecordWrite(Device, L"attempt", FALSE, STATUS_SUCCESS);
}

// The boot-loop guard refused the start (stage 90). UnconfirmedStarts in the record says how many starts nobody
// confirmed; BC250_MAX_UNCONFIRMED_STARTS is the limit it reached.
void GuardRecordStartRefused(_Inout_opt_ BC250_DEVICE* Device, NTSTATUS Status)
{
    if (Device == NULL) return;
    Device->StartRecord.Status = Status;
    Device->StartRecord.Result = Bc250StartResultGuard;
    StartMirrorPublish(Device);
    StartRecordWrite(Device, L"guard", TRUE, Status);
}

// A step of Bc250StartDevice failed (stage 91). Called after GuardStage(StageStartFailed) and after the existing
// cleanup, so Stage is the stage a tester's start-confirm.log already prints; the lines still run up to the
// failure and not through the unwind, because the failure path marked that point (GuardStartFailureMark).
void GuardRecordStartFailed(_Inout_opt_ BC250_DEVICE* Device, NTSTATUS Status)
{
    if (Device == NULL) return;
    Device->StartRecord.Status = Status;
    Device->StartRecord.Result = Bc250StartResultFailed;
    StartMirrorPublish(Device);
    StartRecordWrite(Device, L"failed", TRUE, Status);
}

// The device is started (stage 39). Nothing in the record is a reason any more.
void GuardRecordStartStarted(_Inout_opt_ BC250_DEVICE* Device)
{
    if (Device == NULL) return;
    Device->StartRecord.Step = NULL;
    Device->StartRecord.SubStep = NULL;
    Device->StartRecord.Status = STATUS_SUCCESS;
    Device->StartRecord.Result = Bc250StartResultStarted;
    StartMirrorPublish(Device);
    StartRecordWrite(Device, L"started", FALSE, STATUS_SUCCESS);
}

// The start record in memory for one PDO when DxgkDdiCollectDiagnosticInfo has no hAdapter (diag_collect.c).
// No lock, any IRQL, any thread: reads each slot under its odd/even seqlock (Seq) with bounded retries so a
// concurrent in-place update, reset, eviction, or removal never exposes a torn view or Pdo ABA mix.
void GuardStartRecordView(_In_opt_ PVOID PhysicalDeviceObject, _Out_ BC250_START_RECORD_VIEW* View)
{
    ULONG attempt, i;

    if (View == NULL) return;
    RtlZeroMemory(View, sizeof(*View));
    if (PhysicalDeviceObject == NULL) return;
    for (attempt = 0; attempt < 4u; attempt++) {
        BOOLEAN sawBusy = FALSE;
        for (i = 0; i < BC250_START_RECORD_SLOTS; i++) {
            BC250_START_RECORD_VIEW snap;
            LONG seq1 = InterlockedCompareExchange(&g_StartMirror[i].Seq, 0, 0);
            PVOID pdo;

            if ((seq1 & 1L) != 0) { sawBusy = TRUE; continue; }
            pdo = InterlockedCompareExchangePointer(&g_StartMirror[i].Pdo, NULL, NULL);
            if (pdo != PhysicalDeviceObject) continue;
            snap.Result = (ULONG)g_StartMirror[i].Result;
            snap.Status = g_StartMirror[i].Status;
            snap.DisplayStart = g_StartMirror[i].DisplayStart;
            snap.Step = g_StartMirror[i].Step;
            snap.SubStep = g_StartMirror[i].SubStep;
            if (InterlockedCompareExchange(&g_StartMirror[i].Seq, 0, 0) == seq1) {
                *View = snap;
                return;
            }
            sawBusy = TRUE;
            break;
        }
        if (!sawBusy) return;
    }
}

// The AddDevice record: why dxgkrnl got no device from Bc250AddDevice, for DxgkDdiCollectDiagnosticInfo of type
// DXGK_DI_ADDDEVICE. It is only in memory: an AddDevice that fails leaves no device, so no escape can read it, and
// dxgkrnl asks for it at once through that DDI. One record, for the newest AddDevice of this image.
//
// AddDevice runs at level three, so one writer at a time; a level-zero reader can run beside it. The writer clears
// the device object first and sets it last, both interlocked. The reader reads the device object before and after
// the values and takes them only when both reads name the caller's device object: a write of another device object
// between the two reads changes the second read. The device object is compared and never dereferenced.
static PVOID volatile g_AddDevice;
static ULONG volatile g_AddResult;          // BC250_ADD_RESULT_ADDED or _REFUSED
static NTSTATUS volatile g_AddStatus;
static PCWSTR volatile g_AddStep;           // a literal of this image, NULL for an added device

void GuardRecordAddDevice(_In_opt_ PVOID PhysicalDeviceObject, _In_opt_z_ PCWSTR Step, NTSTATUS Status)
{
    // Release any stale start-record mirror slot for this device object when it is admitted: a newly added adapter
    // has no start yet (absent from mirror reads as NONE without consuming or evicting a slot), while co-resident
    // sibling adapters keep their own start records intact. A refused AddDevice leaves every slot untouched.
    if (NT_SUCCESS(Status)) GuardReleaseStartRecord(PhysicalDeviceObject);
    (void)InterlockedExchangePointer(&g_AddDevice, NULL);
    g_AddResult = NT_SUCCESS(Status) ? BC250_ADD_RESULT_ADDED : BC250_ADD_RESULT_REFUSED;
    g_AddStatus = Status;
    g_AddStep = Step;
    (void)InterlockedExchangePointer(&g_AddDevice, PhysicalDeviceObject);
}

void GuardAddRecordView(_In_opt_ PVOID PhysicalDeviceObject, _Out_ BC250_ADD_RECORD_VIEW* View)
{
    PVOID before = InterlockedCompareExchangePointer(&g_AddDevice, NULL, NULL);

    View->Result = g_AddResult;
    View->Status = g_AddStatus;
    View->Step = g_AddStep;
    if (PhysicalDeviceObject == NULL || before != PhysicalDeviceObject ||
        InterlockedCompareExchangePointer(&g_AddDevice, NULL, NULL) != before) {
        View->Result = BC250_ADD_RESULT_NONE;
        View->Status = STATUS_SUCCESS;
        View->Step = NULL;
    }
}

// ---- BD-090: a runtime restart in a confirmed boot -----------------------------------------------------------
//
// UnconfirmedStarts protects against a boot loop: a start that crashes the machine never reaches its stop, and
// dxgkrnl does not stop the adapter at a shutdown either, so across reboots the count only grows until a healthy
// desktop confirms it. The confirmation runs at logon (the start-confirm task). A runtime restart of the device
// (pnputil /restart-device, a live driver update, Device Manager) starts the driver again in the same boot, with
// no logon to confirm it: before this the second such restart was refused with Code 43 (b21 v2-restart cycle 3).
//
// The rule: an orderly stop of a start that completed gives its own count back, but only in a boot whose full
// table has once been confirmed healthy. The mark of that confirmation is a volatile key, which the configuration
// manager drops at every reboot, so the protection across reboots is unchanged: a crash, a power loss and a
// shutdown never reach the give-back, and a new boot has no mark until its own start is confirmed. A start that
// failed keeps its count (pnp.c calls this only for a device that was Started). No Linux counterpart: amdgpu has
// no start guard.
#define GUARD_BOOT_KEY L"GuardBoot"
#define GUARD_BOOT_CONFIRMED L"Confirmed"

// The unconfirmed GPU stop, kept for the rest of the boot (implicit-state-machine verification, 2026-11-04, entry 6).
// GpuStopUnconfirmed and the adapter owner's poison (adapter_owner.c) live in this image and its device context. A
// disable/enable or a driver update unloads the image, and the next image would start GART, PSP and the rings over
// engines that no stop confirmed halted. So a remove with an unconfirmed stop also writes a volatile mark, and every
// start of this boot refuses while it is there. The configuration manager drops the key at the reboot, which is
// the only event that resets the GPU. PASSIVE_LEVEL only.
#define GUARD_QUARANTINE_KEY L"AdapterQuarantine"
#define GUARD_QUARANTINE_STOP L"StopUnconfirmed"

void GuardMarkStopUnconfirmed(void)
{
    NTSTATUS status = GuardVolatileStore(GUARD_QUARANTINE_KEY, GUARD_QUARANTINE_STOP, 1);
    GuardLog("guard: unconfirmed GPU stop kept for this boot 0x%08X", status);
}

BOOLEAN GuardStopUnconfirmedThisBoot(void)
{
    ULONG mark = 0;
    NTSTATUS status = GuardVolatileQuery(GUARD_QUARANTINE_KEY, GUARD_QUARANTINE_STOP, &mark);
    return NT_SUCCESS(status) && mark == 1;
}

// Caller holds g_GuardBudgetLock.
static void GuardStartConfirmed(void)
{
    NTSTATUS status;

    // Advance confirmation epoch (skipping 0, which means uncounted) so prior starts cannot give back later.
    g_StartConfirmEpoch = (g_StartConfirmEpoch + 1u) != 0u ? (g_StartConfirmEpoch + 1u) : 1u;
    status = GuardVolatileStore(GUARD_BOOT_KEY, GUARD_BOOT_CONFIRMED, 1);
    GuardLog("guard: boot marked confirmed 0x%08X", status);
}

BOOLEAN GuardBootConfirmed(void)
{
    ULONG confirmed = 0;
    NTSTATUS status = GuardVolatileQuery(GUARD_BOOT_KEY, GUARD_BOOT_CONFIRMED, &confirmed);
    // The callers forget a death of the machine when this start is the first one of its boot. An answer that cannot be
    // read is no permission to forget.
    return NT_SUCCESS(status) ? confirmed == 1 : status != STATUS_OBJECT_NAME_NOT_FOUND;
}

void GuardReleaseStart(_In_opt_ BC250_DEVICE* Device)
{
    HANDLE key;
    ULONG starts, confirmed, epoch;
    NTSTATUS status;

    if (Device == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&g_GuardBudgetLock, Executive, KernelMode, FALSE, NULL);
    epoch = Device->StartBudgetEpoch;
    Device->StartBudgetEpoch = 0;       // once per counted start, whatever happens below
    if (epoch == 0 || epoch != g_StartConfirmEpoch) {
        KeReleaseMutex(&g_GuardBudgetLock, FALSE);
        return;
    }
    status = GuardVolatileQuery(GUARD_BOOT_KEY, GUARD_BOOT_CONFIRMED, &confirmed);
    if (!NT_SUCCESS(status) || confirmed != 1) {
        KeReleaseMutex(&g_GuardBudgetLock, FALSE);
        GuardLog("guard: stop keeps the count, boot not confirmed (0x%08X)", status);
        return;
    }
    status = OpenParameters(&key);
    if (!NT_SUCCESS(status)) {
        KeReleaseMutex(&g_GuardBudgetLock, FALSE);
        GuardLog("guard: stop give-back open failed 0x%08X", status);
        return;
    }
    status = ReadDword(key, L"UnconfirmedStarts", &starts);
    // Never below zero: a value user mode already cleared stays cleared.
    if (NT_SUCCESS(status) && starts > 0) {
        status = WriteDword(key, L"UnconfirmedStarts", starts - 1);
        if (NT_SUCCESS(status)) status = ZwFlushKey(key);
        ZwClose(key);
        KeReleaseMutex(&g_GuardBudgetLock, FALSE);
        GuardLog("guard: orderly stop in a confirmed boot, count %u -> %u status 0x%08X", starts, starts - 1, status);
        return;
    }
    ZwClose(key);
    KeReleaseMutex(&g_GuardBudgetLock, FALSE);
}

// StopDevice can follow a successful StartDevice before Windows admits the
// adapter. That one case is what this record is for, and Device->Started is
// what separates it from the start-failure path, which unwinds through this
// same StopDevice: see the Device->Started gate below.
// KeepLog is not needed for this record. StartRecord remains intact.
// Result=attempt is incomplete; stopping means the entry snapshot is complete;
// stopped means StageStopDone was reached. This does not invent an OS refusal
// status: StopDevice has no argument with dxgkrnl's reason for stopping it.
// StartStage/HealthFlags precede teardown. Log ends at that same entry point,
// not after cleanup has replaced the ring. BootId and generation identify it.
static NTSTATUS StopRecordOpen(_Out_ HANDLE* Key)
{
    HANDLE parameters;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    NTSTATUS status=OpenParameters(&parameters);
    if (!NT_SUCCESS(status)) return status;
    RtlInitUnicodeString(&name,L"StopRecord");
    InitializeObjectAttributes(&attributes,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,parameters,NULL);
    status=ZwCreateKey(Key,KEY_READ|KEY_WRITE,&attributes,0,NULL,REG_OPTION_NON_VOLATILE,NULL);
    ZwClose(parameters);
    return status;
}

void GuardRecordStopBegin(BC250_DEVICE* Device)
{
    BC250_ESCAPE_START_HEALTH health;
    HANDLE key;
    WCHAR time[32], generation[24], epoch[24];
    ULONG stage=(ULONG)GuardLastStage(), lines=0, mark=GuardLogSequence();
    NTSTATUS status, first=STATUS_SUCCESS;
    if (Device==NULL) return;
    Device->StopRecordPending=FALSE;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) { StartHealthFault(Device); return; }
    StartHealthStop(Device,&health);
    // A previous confirmed boot/start is not this generation's confirmation.
    // A normal confirmed stop writes nothing and preserves an older diagnostic.
    if (!health.Generation || (health.Flags&BC250_START_HEALTH_CONFIRMED)) return;
    // The start-failure path of Bc250StartDevice unwinds through this same StopDevice (pnp.c, the WddmStart and
    // inherited-timing failures and the `failed:` label). Windows stopped nothing there: our own code did, to
    // undo a start that failed, and StartRecord already names the step, the NTSTATUS and the stage of that
    // failure. A record written here would say "Windows stopped the device" of our own cleanup, and it would
    // overwrite the one case this record exists for when a retry of a stopped start then fails. Device->Started
    // is set at the last point of a start that can fail, so a stop before it is always such an unwind.
    if (!Device->Started) { GuardLog("stop record: none, this stop unwinds a start that did not reach a started device"); return; }
    if (!DriverStateReady()) return;
    status=StopRecordOpen(&key);
    if (!NT_SUCCESS(status)) {
        GuardLog("stop record: open failed 0x%08X",status);
        return;
    }
    StartRecordTime(time,RTL_NUMBER_OF(time));
    (void)RtlStringCchPrintfW(generation,RTL_NUMBER_OF(generation),L"%llu",health.Generation);
    (void)RtlStringCchPrintfW(epoch,RTL_NUMBER_OF(epoch),L"%llu",health.Epoch);
    StartRecordKeep(&first,WriteStringOrClear(key,L"Result",L"attempt"));
    StartRecordKeep(&first,WriteStringOrClear(key,L"Step",L"StopDevice"));
    StartRecordKeep(&first,WriteStringOrClear(key,L"SubStep",L"unconfirmed start"));
    StartRecordKeep(&first,WriteStringOrClear(key,L"Detail",L"Windows stopped the device; StopDevice supplies no reason code."));
    StartRecordKeep(&first,WriteDwordOrClear(key,L"Status",(ULONG)STATUS_SUCCESS));
    StartRecordKeep(&first,WriteDwordOrClear(key,L"Stage",StageStopEnter));
    StartRecordKeep(&first,WriteDwordOrClear(key,L"StartStage",stage));
    StartRecordKeep(&first,WriteDwordOrClear(key,L"HealthFlags",health.Flags));
    StartRecordKeep(&first,WriteDwordOrClear(key,L"BootId",SharedUserData->BootId));
    StartRecordKeep(&first,WriteDwordOrClear(key,L"Version",BC250_KMD_VERSION));
    StartRecordKeep(&first,WriteStringOrClear(key,L"Generation",generation));
    StartRecordKeep(&first,WriteStringOrClear(key,L"Epoch",epoch));
    StartRecordKeep(&first,WriteStringOrClear(key,L"TimeUtc",time));
    DeleteString(key,L"StopTimeUtc");
    status=StartRecordLog(key,mark,&lines);
    if (!NT_SUCCESS(status)) DeleteString(key,L"Log");
    StartRecordKeep(&first,status);
    StartRecordKeep(&first,WriteDwordOrClear(key,L"LogLines",lines));
    if (NT_SUCCESS(first)) first=WriteStringOrClear(key,L"Result",L"stopping");
    if (NT_SUCCESS(first)) first=ZwFlushKey(key);
    ZwClose(key);
    Device->StopRecordPending=NT_SUCCESS(first);
    GuardLog("stop record: stage %lu health 0x%lX, %lu lines, write 0x%08X",stage,health.Flags,lines,first);
}

void GuardRecordStopDone(BC250_DEVICE* Device)
{
    HANDLE key;
    WCHAR time[32];
    NTSTATUS status, first=STATUS_SUCCESS;
    if (Device==NULL || !Device->StopRecordPending) return;
    Device->StopRecordPending=FALSE;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !DriverStateReady()) return;
    status=StopRecordOpen(&key);
    if (!NT_SUCCESS(status)) { GuardLog("stop record: finish open failed 0x%08X",status); return; }
    StartRecordTime(time,RTL_NUMBER_OF(time));
    StartRecordKeep(&first,WriteStringOrClear(key,L"Result",L"attempt"));
    StartRecordKeep(&first,WriteDwordOrClear(key,L"Stage",(ULONG)GuardLastStage()));
    StartRecordKeep(&first,WriteStringOrClear(key,L"StopTimeUtc",time));
    if (NT_SUCCESS(first)) first=WriteStringOrClear(key,L"Result",L"stopped");
    if (NT_SUCCESS(first)) first=ZwFlushKey(key);
    ZwClose(key);
    if (!NT_SUCCESS(first)) GuardLog("stop record: finish failed 0x%08X",first);
}

