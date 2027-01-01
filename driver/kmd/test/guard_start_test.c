/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Executes the actual settingGate, budget, stage history, and initial PnP admission functions with a
// registry model that distinguishes cached writes from durable flushes and checks multi-adapter isolation.
#include <stdio.h>
#include "display_start.h"     /* BD-341: the display-start state */
#include <string.h>
#include <stdarg.h>
#include <wchar.h>
typedef unsigned long ULONG;
typedef long LONG;
typedef long NTSTATUS;
typedef unsigned char BOOLEAN;
typedef void* HANDLE;
typedef void* PVOID;
typedef ULONG* PULONG;
typedef const wchar_t* PCWSTR;
typedef wchar_t WCHAR;
typedef size_t SIZE_T;
typedef struct { unsigned short Length, MaximumLength; WCHAR* Buffer; } UNICODE_STRING;
typedef int KMUTEX;
typedef int BC250_STAGE;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0L
#define STATUS_ACCESS_DENIED (-1L)
#define STATUS_OBJECT_NAME_NOT_FOUND (-2L)
#define STATUS_OBJECT_TYPE_MISMATCH (-3L)
#define STATUS_REGISTRY_IO_FAILED (-4L)
#define STATUS_DEVICE_CONFIGURATION_ERROR (-5L)
#define STATUS_DEVICE_HARDWARE_ERROR (-6L)
#define STATUS_DEVICE_BUSY (-7L)
#define STATUS_INVALID_DEVICE_STATE (-8L)
#define NT_SUCCESS(s) ((s)>=0)
#define PASSIVE_LEVEL 0
#define DISPATCH_LEVEL 2
#define Executive 0
#define KernelMode 0
#define REG_DWORD 4
#define REG_SZ 1
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlMoveMemory(d, s, n) memmove((d), (s), (n))
#define BC250_MAX_UNCONFIRMED_STARTS 2u
#define StageNone 0
#define StageStartEnter 30
#define StageStartGuardPassed 31
#define StageStartDone 39
#define StageStopDone 79
#define StageRefusedByGuard 90
#define StageStartFailed 91     /* BD-122: an unconfirmed previous stop fails the start and leaves this stage */
typedef struct {
    BOOLEAN InheritedSignalValid, GpuStopUnconfirmed, StopDone, SourceVisible;
    BOOLEAN IhQuiet, GfxStopQuiet, PspStopQuiet, GartStopQuiet, GfxStopPrepared, GartStopPrepared;
    ULONG StartBudgetEpoch;
    BOOLEAN StartsConfirmed;
    void* PhysicalDeviceObject;
    unsigned long long DisplayReservationEnd, RuntimeFramebufferLength;
    long RuntimePostValid, RuntimeDisplayChanged, StartVisibilityPending, CommitBlankPending;
    unsigned long DisplayStart, ColdScanoutBytes;
    long FirmwarePipesHeld;
    volatile LONG IommuExclusiveBlocking;
} BC250_DEVICE;
typedef void* PDXGK_START_INFO;
typedef void* PDXGKRNL_INTERFACE;
static ULONG settingGate, cached, durable;
static NTSTATUS openStatus, readStatus, writeStatus, flushStatus;
static unsigned opens, writes, flushes, closes, admissions, checks, failures, logs, episodes;
static char lastLog[180];
static BOOLEAN g_FullWddm;
static int ownedPdo, ownedPdoB, foreignPdo;
static void* ownerIdentity;
static void* ownerIdentityB;
static int g_MockIrql = PASSIVE_LEVEL;
static KMUTEX g_GuardBudgetLock;
static KMUTEX g_GuardStageLock;
static int g_BudgetLockDepth, g_StageLockDepth, g_LockErrors;
static unsigned g_BudgetLockDuringWrite, g_StageLockDuringWrite;
static BOOLEAN g_DriverStateReadyFlag = TRUE;
static WCHAR g_History[256];
static volatile LONG g_LastStage;
static WCHAR g_LastWrittenHistory[256];
static ULONG g_LastWrittenStage;
static ULONG g_StartConfirmEpoch = 1;
/* The atomic owner protocol has its own test. Admission here requires an
 * exact non-null PDO retained by AddDevice, not merely an existing device. */
static int AdapterOwnerIs(void* identity)
{
    return identity && (identity == ownerIdentity || (ownerIdentityB != NULL && identity == ownerIdentityB));
}
/* State activation and its failures have their own actual-source lifecycle test. */
static NTSTATUS DriverStateActivateDevice(void* identity)
{ return identity ? STATUS_SUCCESS : STATUS_DEVICE_BUSY; }
static BOOLEAN DriverStateReady(void) { return g_DriverStateReadyFlag; }
static int KeGetCurrentIrql(void) { return g_MockIrql; }
static void KeWaitForSingleObject(KMUTEX* m, int r, int mode, BOOLEAN alert, void* timeout)
{
    (void)r; (void)mode; (void)alert; (void)timeout;
    if (g_MockIrql != PASSIVE_LEVEL || *m != 0) g_LockErrors++;
    *m = 1;
    if (m == &g_GuardBudgetLock) g_BudgetLockDepth++;
    if (m == &g_GuardStageLock) g_StageLockDepth++;
}
static void KeReleaseMutex(KMUTEX* m, BOOLEAN wait)
{
    (void)wait;
    if (*m != 1) g_LockErrors++;
    *m = 0;
    if (m == &g_GuardBudgetLock) g_BudgetLockDepth--;
    if (m == &g_GuardStageLock) g_StageLockDepth--;
}
static void RtlInitUnicodeString(UNICODE_STRING* u, PCWSTR s)
{
    u->Length = (unsigned short)(wcslen(s) * sizeof(WCHAR));
    u->MaximumLength = (unsigned short)(u->Length + sizeof(WCHAR));
    u->Buffer = (WCHAR*)s;
}
static NTSTATUS RtlStringCchPrintfW(WCHAR* dst, size_t cch, PCWSTR fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = _vsnwprintf_s(dst, cch, _TRUNCATE, fmt, ap);
    va_end(ap);
    return n >= 0 ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
}
static NTSTATUS RtlStringCchCatW(WCHAR* dst, size_t cch, PCWSTR src)
{
    /* As ntstrsafe.h: a string that does not fit is cut, and the part of it stays in the destination. */
    size_t a = wcslen(dst), b = wcslen(src), fits = a + b + 1u > cch ? cch - 1u - a : b;
    memcpy(dst + a, src, fits * sizeof(WCHAR));
    dst[a + fits] = L'\0';
    return fits == b ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
}
static NTSTATUS OpenParameters(HANDLE* key) { opens++; *key = (HANDLE)1; return openStatus; }
static NTSTATUS ReadDword(HANDLE key, PCWSTR name, ULONG* value)
{
    (void)key;
    *value = 0;
    if (!NT_SUCCESS(readStatus)) return readStatus;
    *value = !wcscmp(name, L"EnableFullWddm") ? settingGate : cached;
    return STATUS_SUCCESS;
}
static NTSTATUS WriteDword(HANDLE key, PCWSTR name, ULONG value)
{
    (void)key;
    writes++;
    if (!wcscmp(name, L"UnconfirmedStarts") && g_BudgetLockDepth == 1) g_BudgetLockDuringWrite++;
    if (!wcscmp(name, L"LastStage")) {
        if (g_StageLockDepth == 1) g_StageLockDuringWrite++;
        g_LastWrittenStage = value;
        return writeStatus;
    }
    if (!NT_SUCCESS(writeStatus)) return writeStatus;
    if (!wcscmp(name, L"EnableFullWddm")) settingGate = value;
    else cached = value;
    return STATUS_SUCCESS;
}
static NTSTATUS ZwSetValueKey(HANDLE key, UNICODE_STRING* name, ULONG idx, ULONG type, void* data, ULONG bytes)
{
    (void)key; (void)idx; (void)type;
    if (name && name->Buffer && !wcscmp(name->Buffer, L"StageHistory")) {
        if (g_StageLockDepth == 1) g_StageLockDuringWrite++;
        if (bytes <= sizeof(g_LastWrittenHistory)) memcpy(g_LastWrittenHistory, data, bytes);
    }
    return writeStatus;
}
static NTSTATUS ZwFlushKey(HANDLE key) { (void)key; flushes++; if (NT_SUCCESS(flushStatus)) durable = cached; return flushStatus; }
static void ZwClose(HANDLE key) { (void)key; closes++; }
static ULONG DriverStateEntryFullWddm(void) { return settingGate; }
/* The state adapter has its own raw-type/default tests. Here its durable path
 * uses the same failing registry model as the boot-budget record writer. */
static NTSTATUS DriverStateNumber(PCWSTR child, PCWSTR name, BOOLEAN effective, ULONG* value)
{
    HANDLE key; NTSTATUS s; (void)child; (void)effective; *value = 0;
    s = OpenParameters(&key); if (!NT_SUCCESS(s)) return s;
    s = ReadDword(key, name, value); ZwClose(key); return s;
}
static NTSTATUS DriverStateSet(PCWSTR child, PCWSTR name, ULONG type, const void* data, ULONG bytes)
{
    HANDLE key; NTSTATUS s; (void)child; (void)type; (void)bytes;
    s = OpenParameters(&key); if (!NT_SUCCESS(s)) return s;
    s = WriteDword(key, name, *(const ULONG*)data); if (NT_SUCCESS(s)) s = ZwFlushKey(key); ZwClose(key); return s;
}
static void GuardLog(const char* format, ...)
{
    if (g_StageLockDepth != 0) g_LockErrors++;
    logs++;
    strcpy_s(lastLog, sizeof(lastLog), format);
}
static void GuardStage(ULONG stage) { if (stage == StageStartGuardPassed) admissions++; }
static long InterlockedExchange(volatile long* target, long value) { long old = *target; *target = value; return old; }
static long InterlockedCompareExchange(volatile long* target, long exch, long comp)
{ long old = *target; if (old == comp) *target = exch; return old; }
/* BD-090: the volatile GuardBoot key, which a reboot drops. */
static ULONG bootMark;
static NTSTATUS volatileStatus;
static NTSTATUS GuardVolatileQuery(PCWSTR k, PCWSTR n, ULONG* v)
{ (void)n; *v = 0; if (wcscmp(k, L"GuardBoot")) return STATUS_ACCESS_DENIED; if (!bootMark) return STATUS_OBJECT_NAME_NOT_FOUND; *v = bootMark; return volatileStatus; }
static NTSTATUS GuardVolatileStore(PCWSTR k, PCWSTR n, ULONG v)
{ (void)n; if (wcscmp(k, L"GuardBoot")) return STATUS_ACCESS_DENIED; if (NT_SUCCESS(volatileStatus)) bootMark = v; return volatileStatus; }
// One kept log file per device start: the start names its episode before anything else can log.
static void GuardLogKeepEpisode(PCWSTR label) { if (!wcscmp(label, L"start")) episodes++; }
/* BD-122: the start record (guard.c StartRecord) has a test of its own, start_record_test.c, which runs the real
 * writer against a registry model. Here it is only counted: this test measures the guard's budget writes, so a
 * record that opened the key would change every opens/writes/flushes/closes count below. */
static unsigned records, recordAttempts, recordRefusals, recordFailures;
static PCWSTR recordStep;
static void GuardStartStep(BC250_DEVICE* d, PCWSTR step) { (void)d; recordStep = step; }
static void GuardRecordStartAttempt(BC250_DEVICE* d) { (void)d; records++; recordAttempts++; recordStep = NULL; }
static void GuardRecordStartRefused(BC250_DEVICE* d, NTSTATUS s) { (void)d; (void)s; records++; recordRefusals++; }
static void GuardRecordStartFailed(BC250_DEVICE* d, NTSTATUS s) { (void)d; (void)s; records++; recordFailures++; }
#include "guard_actual.inc"
#include "release_actual.inc"
#include "stage_actual.inc"
#include "gate_actual.inc"
// The start bookkeeping after the guard (start_health.c, cumode.c, board_memory_identity.c) is not what
// this test is about.
static void StartHealthBegin(BC250_DEVICE* d, BOOLEAN full) { (void)d; (void)full; }
static void CuModeBegin(BC250_DEVICE* d) { (void)d; }
static void ConnectorChildBegin(BC250_DEVICE* d) { (void)d; }   /* BD-341: start_record_test.c checks its place */
static void ConnectionChangeStartReset(BC250_DEVICE* d) { (void)d; }
static void DisplayLifecycleStartReset(BC250_DEVICE* d) { (void)d; }
static void WddmLevelStart(BC250_DEVICE* d) { (void)d; }
static void BoardMemoryIdentityClear(BC250_DEVICE* d) { (void)d; }
static void BoardMemoryIdentityCapture(BC250_DEVICE* d) { (void)d; }
static void BoardMemoryStart(BC250_DEVICE* d) { (void)d; }
static void BoardMemoryStop(BC250_DEVICE* d) { (void)d; }
#include "pnp_actual.inc"
#define CHECK(x) do{checks++;if(!(x)){failures++;printf("FAIL %u: %s\n",__LINE__,#x);}}while(0)
static BC250_DEVICE g_SingleDev;
static void Reset(void)
{
    settingGate = cached = durable = 0;
    openStatus = readStatus = writeStatus = flushStatus = 0;
    opens = writes = flushes = closes = admissions = logs = episodes = 0;
    g_FullWddm = FALSE; lastLog[0] = 0;
    bootMark = 0; volatileStatus = 0;
    ownerIdentity = &ownedPdo; ownerIdentityB = NULL;
    g_MockIrql = PASSIVE_LEVEL;
    g_GuardBudgetLock = 0; g_GuardStageLock = 0;
    g_BudgetLockDepth = 0; g_StageLockDepth = 0; g_LockErrors = 0;
    g_BudgetLockDuringWrite = 0; g_StageLockDuringWrite = 0;
    g_DriverStateReadyFlag = TRUE;
    g_History[0] = L'\0'; g_LastStage = StageNone;
    g_LastWrittenHistory[0] = L'\0'; g_LastWrittenStage = 0;
    g_StartConfirmEpoch = 1;
    memset(&g_SingleDev, 0, sizeof(g_SingleDev));
    records = recordAttempts = recordRefusals = recordFailures = 0; recordStep = NULL;
}
/* The confirmation GuardConfirmStartDurable performs after its durable zero (start_health.c's CONFIRM). */
static void Confirm(void)
{
    KeWaitForSingleObject(&g_GuardBudgetLock, Executive, KernelMode, FALSE, NULL);
    cached = durable = 0;
    GuardStartConfirmed();
    KeReleaseMutex(&g_GuardBudgetLock, FALSE);
}
static NTSTATUS StartDevice(BC250_DEVICE* d, void* pdo)
{
    ULONG src = 99, children = 99;
    unsigned before = episodes;
    NTSTATUS s;
    memset(d, 0, sizeof(*d));
    d->PhysicalDeviceObject = pdo;
    d->SourceVisible = TRUE;
    s = Bc250StartDevice(d, NULL, NULL, &src, &children);
    CHECK(src == 0 && children == 0);
    CHECK(episodes == before + 1);
    if (NT_SUCCESS(s)) { CHECK(!d->SourceVisible && d->StartVisibilityPending == 1); }
    CHECK(g_BudgetLockDepth == 0 && g_LockErrors == 0);
    return s;
}
/* One episode per start, also for the BD-090 cases that start twice in one scenario without a Reset. */
static NTSTATUS Start(void) { return StartDevice(&g_SingleDev, &ownedPdo); }

int main(void)
{
    unsigned before;
    /* A foreign or absent PDO cannot consume the guard budget or start an
     * episode, even when this driver image selected the full WDDM table. */
    {unsigned i; for (i = 0; i < 4; i++) {
        BC250_DEVICE d = {0}; ULONG src = 99, children = 99;
        Reset(); g_FullWddm = TRUE; d.PhysicalDeviceObject = &ownedPdo;
        if (i == 0) d.PhysicalDeviceObject = &foreignPdo;
        if (i == 1) d.PhysicalDeviceObject = NULL;
        if (i == 2) ownerIdentity = NULL;
        CHECK(Bc250StartDevice(i == 3 ? NULL : &d, NULL, NULL, &src, &children) == STATUS_DEVICE_BUSY);
        CHECK(src == 0 && children == 0 && episodes == 0 && admissions == 0 && opens == 0 && writes == 0 && flushes == 0);
        /* BD-122: a device object this driver does not own leaves no start record either. */
        CHECK(records == 0);
    }}
    Reset(); settingGate = 2;
    CHECK(WddmGateOpen() && settingGate == 2 && writes == 0 && flushes == 0);
    before = opens; CHECK(WddmFullTableSelected() && opens == before && writes == 0);
    CHECK(Start() == STATUS_SUCCESS && admissions == 1 && cached == 1 && durable == 1 && flushes == 1);
    CHECK(g_BudgetLockDuringWrite >= 1);
    Reset(); settingGate = 2; CHECK(WddmGateOpen()); readStatus = STATUS_OBJECT_NAME_NOT_FOUND;
    CHECK(Start() == STATUS_SUCCESS && durable == 1 && admissions == 1); // absent initial count
    Reset(); settingGate = 2; CHECK(WddmGateOpen()); openStatus = STATUS_ACCESS_DENIED;
    CHECK(Start() == STATUS_ACCESS_DENIED && admissions == 0 && writes == 0 && flushes == 0);
    Reset(); settingGate = 2; CHECK(WddmGateOpen()); readStatus = STATUS_OBJECT_TYPE_MISMATCH;
    CHECK(Start() == STATUS_OBJECT_TYPE_MISMATCH && admissions == 0 && writes == 0 && closes == 2);
    Reset(); settingGate = 2; CHECK(WddmGateOpen()); readStatus = STATUS_ACCESS_DENIED;
    CHECK(Start() == STATUS_ACCESS_DENIED && admissions == 0 && writes == 0);
    Reset(); settingGate = 2; CHECK(WddmGateOpen()); writeStatus = STATUS_ACCESS_DENIED;
    CHECK(Start() == STATUS_ACCESS_DENIED && admissions == 0 && flushes == 0 && durable == 0);
    Reset(); settingGate = 2; CHECK(WddmGateOpen()); flushStatus = STATUS_REGISTRY_IO_FAILED;
    CHECK(Start() == STATUS_REGISTRY_IO_FAILED && admissions == 0 && cached == 1 && durable == 0);
    CHECK(strstr(lastLog, "flush") != NULL);
    Reset(); settingGate = 2; CHECK(WddmGateOpen()); cached = durable = 2;
    CHECK(Start() == STATUS_DEVICE_CONFIGURATION_ERROR && admissions == 0 && writes == 0);
    /* BD-122: the guard's refusal is recorded as the guard's, after the attempt record of this start. */
    CHECK(recordAttempts == 1 && recordRefusals == 1 && recordFailures == 0 && recordStep != NULL && !wcscmp(recordStep, L"BootLoopGuard"));
    /* BD-185: WddmGateOpen reads the cached entry value without consuming.
       A hand-set 1 opens the gate and is consumed at Start, not at DriverEntry. */
    Reset(); settingGate = 1; CHECK(WddmGateOpen() && settingGate == 1 && writes == 0 && flushes == 0);
    before = opens; CHECK(WddmFullTableSelected() && opens == before);
    CHECK(Start() == STATUS_SUCCESS && settingGate == 0 && admissions == 1);
    Reset(); openStatus = STATUS_ACCESS_DENIED; CHECK(Start() == STATUS_SUCCESS && admissions == 1);
    Reset(); readStatus = STATUS_OBJECT_TYPE_MISMATCH; CHECK(Start() == STATUS_SUCCESS && admissions == 1);
    Reset(); writeStatus = STATUS_ACCESS_DENIED; CHECK(Start() == STATUS_SUCCESS && admissions == 1);
    Reset(); flushStatus = STATUS_REGISTRY_IO_FAILED; CHECK(Start() == STATUS_SUCCESS && admissions == 1);
    Reset(); cached = 2; CHECK(Start() == STATUS_DEVICE_CONFIGURATION_ERROR && admissions == 0);

    /* BD-090 (b21 v2-restart): boot start confirmed at logon, then three runtime restarts in the same boot. Each
       orderly stop gives its own count back, so none is refused, and the count never goes below zero. */
    Reset(); settingGate = 2; CHECK(WddmGateOpen());
    CHECK(Start() == STATUS_SUCCESS && durable == 1 && g_SingleDev.StartBudgetEpoch == 1u && g_SingleDev.StartsConfirmed);
    Confirm(); CHECK(bootMark == 1 && g_StartConfirmEpoch == 2u);
    GuardReleaseStart(&g_SingleDev); CHECK(durable == 0 && g_SingleDev.StartBudgetEpoch == 0u); /* confirmed start: nothing to give back */
    {int i; for (i = 0; i < 3; i++) {
        CHECK(Start() == STATUS_SUCCESS && durable == 1 && g_SingleDev.StartBudgetEpoch == 2u);
        GuardReleaseStart(&g_SingleDev);
        CHECK(durable == 0 && cached == 0 && g_SingleDev.StartBudgetEpoch == 0u);
    }}
    CHECK(admissions == 4);
    /* A second release of one start gives back nothing more. */
    cached = durable = 1; GuardReleaseStart(&g_SingleDev); CHECK(durable == 1);
    /* A boot never confirmed (the volatile mark is gone after a reboot): the count stays, the third start is refused. */
    Reset(); settingGate = 2; CHECK(WddmGateOpen());
    CHECK(Start() == STATUS_SUCCESS && g_SingleDev.StartsConfirmed); GuardReleaseStart(&g_SingleDev); CHECK(durable == 1);
    CHECK(Start() == STATUS_SUCCESS && !g_SingleDev.StartsConfirmed); GuardReleaseStart(&g_SingleDev); CHECK(durable == 2);
    CHECK(Start() == STATUS_DEVICE_CONFIGURATION_ERROR && admissions == 2 && g_SingleDev.StartBudgetEpoch == 0u &&
          !g_SingleDev.StartsConfirmed);
    /* A crash in a confirmed boot never reaches the stop; the reboot drops the mark: the boot-loop budget holds. */
    Reset(); settingGate = 2; CHECK(WddmGateOpen());
    CHECK(Start() == STATUS_SUCCESS); Confirm(); CHECK(Start() == STATUS_SUCCESS && durable == 1);
    bootMark = 0; memset(&g_SingleDev, 0, sizeof(g_SingleDev)); /* crash and reboot: image and volatile key gone */
    CHECK(Start() == STATUS_SUCCESS && durable == 2); GuardReleaseStart(&g_SingleDev); CHECK(durable == 2);
    CHECK(Start() == STATUS_DEVICE_CONFIGURATION_ERROR);
    /* A count whose flush failed was not counted: nothing to give back even in a confirmed boot. */
    Reset(); bootMark = 1; flushStatus = STATUS_REGISTRY_IO_FAILED;
    CHECK(Start() == STATUS_SUCCESS && g_SingleDev.StartBudgetEpoch == 0u); /* display-only keeps its recovery policy */
    flushStatus = 0; cached = durable = 1; GuardReleaseStart(&g_SingleDev); CHECK(durable == 1);
    /* The give-back itself must reach the disk, and a refused flush is only logged. */
    Reset(); bootMark = 1; CHECK(Start() == STATUS_SUCCESS && durable == 1); flushStatus = STATUS_REGISTRY_IO_FAILED;
    GuardReleaseStart(&g_SingleDev); CHECK(cached == 0 && durable == 1 && g_SingleDev.StartBudgetEpoch == 0u);
    /* StartsConfirmed needs a count that was read as zero and that reached the disk. */
    Reset(); g_SingleDev.StartsConfirmed = TRUE; readStatus = STATUS_OBJECT_TYPE_MISMATCH;
    CHECK(Start() == STATUS_SUCCESS && !g_SingleDev.StartsConfirmed);
    Reset(); g_SingleDev.StartsConfirmed = TRUE; writeStatus = STATUS_ACCESS_DENIED;
    CHECK(Start() == STATUS_SUCCESS && !g_SingleDev.StartsConfirmed);
    Reset(); g_SingleDev.StartsConfirmed = TRUE; flushStatus = STATUS_REGISTRY_IO_FAILED;
    CHECK(Start() == STATUS_SUCCESS && !g_SingleDev.StartsConfirmed);
    Reset(); g_SingleDev.StartsConfirmed = TRUE; openStatus = STATUS_ACCESS_DENIED;
    CHECK(Start() == STATUS_SUCCESS && !g_SingleDev.StartsConfirmed);
    /* Whether this boot was confirmed: a death of the machine is forgotten only when the answer is a clear no. */
    Reset(); CHECK(!GuardBootConfirmed()); bootMark = 1; CHECK(GuardBootConfirmed());
    volatileStatus = STATUS_ACCESS_DENIED; CHECK(GuardBootConfirmed());
    /* An unreadable mark is no mark. */
    Reset(); bootMark = 1; volatileStatus = STATUS_ACCESS_DENIED; CHECK(Start() == STATUS_SUCCESS); GuardReleaseStart(&g_SingleDev); CHECK(durable == 1);

    /* ---- Multi-adapter boot-loop budget isolation ------------------------------------------------------------- */
    /* 1. Two co-resident adapters starting and stopping repeatedly in a confirmed boot each give back their own
     *    count independently without starving the sibling or hitting the budget cap. */
    {
        BC250_DEVICE devA, devB;
        int round;
        Reset();
        ownerIdentityB = &ownedPdoB;
        settingGate = 2; CHECK(WddmGateOpen());
        bootMark = 1;
        for (round = 0; round < 3; round++) {
            CHECK(StartDevice(&devA, &ownedPdo) == STATUS_SUCCESS && durable == 1 && devA.StartBudgetEpoch == 1u);
            CHECK(StartDevice(&devB, &ownedPdoB) == STATUS_SUCCESS && durable == 2 && devB.StartBudgetEpoch == 1u);
            GuardReleaseStart(&devA);
            CHECK(durable == 1 && devA.StartBudgetEpoch == 0u && devB.StartBudgetEpoch == 1u);
            GuardReleaseStart(&devB);
            CHECK(durable == 0 && devB.StartBudgetEpoch == 0u);
        }
        CHECK(g_BudgetLockDepth == 0 && g_LockErrors == 0);
    }

    /* 2. A failed start on adapter B does NOT clear adapter A's StartBudgetEpoch. */
    {
        BC250_DEVICE devA, devB;
        Reset();
        ownerIdentityB = &ownedPdoB;
        settingGate = 2; CHECK(WddmGateOpen());
        bootMark = 1;
        CHECK(StartDevice(&devA, &ownedPdo) == STATUS_SUCCESS && durable == 1 && devA.StartBudgetEpoch == 1u);
        writeStatus = STATUS_ACCESS_DENIED;
        CHECK(StartDevice(&devB, &ownedPdoB) == STATUS_ACCESS_DENIED && devB.StartBudgetEpoch == 0u && devA.StartBudgetEpoch == 1u);
        writeStatus = 0;
        GuardReleaseStart(&devA);
        CHECK(durable == 0 && devA.StartBudgetEpoch == 0u);
    }

    /* 3. Confirmation epoch isolation: A starts (epoch 1), boot confirms (epoch 1->2, durable 0), then B starts
     *    after confirmation (epoch 2, durable 1). Stopping A must NOT steal B's unconfirmed start count! */
    {
        BC250_DEVICE devA, devB;
        Reset();
        ownerIdentityB = &ownedPdoB;
        settingGate = 2; CHECK(WddmGateOpen());
        CHECK(StartDevice(&devA, &ownedPdo) == STATUS_SUCCESS && durable == 1 && devA.StartBudgetEpoch == 1u);
        Confirm();
        CHECK(bootMark == 1 && durable == 0 && g_StartConfirmEpoch == 2u);
        CHECK(StartDevice(&devB, &ownedPdoB) == STATUS_SUCCESS && durable == 1 && devB.StartBudgetEpoch == 2u);
        /* A stops cleanly after its own start was already confirmed: must leave B's count (1) untouched! */
        GuardReleaseStart(&devA);
        CHECK(durable == 1 && devA.StartBudgetEpoch == 0u && devB.StartBudgetEpoch == 2u);
        /* B stops cleanly: gives back its own count (1 -> 0). */
        GuardReleaseStart(&devB);
        CHECK(durable == 0 && devB.StartBudgetEpoch == 0u);
        CHECK(g_BudgetLockDepth == 0 && g_LockErrors == 0);
    }

    /* 4. NULL device, epoch wrap-around skipping 0, and raised-IRQL guards on budget functions. */
    {
        BC250_DEVICE d = {0};
        Reset();
        g_StartConfirmEpoch = 0xFFFFFFFFu;
        Confirm();
        CHECK(g_StartConfirmEpoch == 1u);
        GuardReleaseStart(NULL);
        CHECK(g_BudgetLockDepth == 0 && g_LockErrors == 0);
        g_MockIrql = DISPATCH_LEVEL;
        d.StartBudgetEpoch = 1u;
        CHECK(GuardCheckAndCountStart(&d, TRUE) == STATUS_INVALID_DEVICE_STATE && d.StartBudgetEpoch == 0u);
        d.StartBudgetEpoch = 1u;
        CHECK(GuardCheckAndCountStart(&d, FALSE) == STATUS_SUCCESS && d.StartBudgetEpoch == 0u);
        d.StartBudgetEpoch = 1u;
        GuardReleaseStart(&d);
        CHECK(d.StartBudgetEpoch == 1u && writes == 0);
        g_MockIrql = PASSIVE_LEVEL;
        CHECK(g_BudgetLockDepth == 0 && g_LockErrors == 0);
    }

    /* ---- Synchronized GuardStage / GuardLastStage tests (real spliced guard.c) -------------------------------- */
    {
        unsigned i;
        Reset();
        CHECK(RealGuardLastStage() == StageNone);
        RealGuardStage(StageStartEnter);
        CHECK(RealGuardLastStage() == StageStartEnter);
        CHECK(g_LastWrittenStage == (ULONG)StageStartEnter);
        CHECK(wcscmp(g_LastWrittenHistory, L"30 ") == 0);
        CHECK(g_StageLockDuringWrite >= 2u && g_StageLockDepth == 0 && g_LockErrors == 0);

        /* Duplicate stage is a no-op with zero extra writes. */
        before = g_StageLockDuringWrite;
        RealGuardStage(StageStartEnter);
        CHECK(g_StageLockDuringWrite == before && g_StageLockDepth == 0);

        /* Raised IRQL is a no-op. */
        g_MockIrql = DISPATCH_LEVEL;
        RealGuardStage(StageStartDone);
        g_MockIrql = PASSIVE_LEVEL;
        CHECK(RealGuardLastStage() == StageStartEnter && g_StageLockDuringWrite == before);

        /* The history is the newest stages, whole numbers only, as many as fit: the longest end of the full list
         * that the buffer holds. Numbers of one, two and three digits. */
        {
            static WCHAR all[8192];
            unsigned seed = 7u, bad = 0;
            wcscpy_s(all, RTL_NUMBER_OF(all), g_History);
            for (i = 0; i < 2000; i++) {
                WCHAR item[16];
                const WCHAR* expected;
                int stage;
                seed = seed * 1103515245u + 12345u;
                stage = (int)((seed >> 16) % 120u) + 1;
                if (stage == g_LastStage) continue;
                RealGuardStage(stage);
                (void)RtlStringCchPrintfW(item, RTL_NUMBER_OF(item), L"%u ", (unsigned)stage);
                wcscat_s(all, RTL_NUMBER_OF(all), item);
                expected = all;
                while (wcslen(expected) >= RTL_NUMBER_OF(g_History)) expected = wcschr(expected, L' ') + 1;
                if (wcscmp(g_LastWrittenHistory, expected) != 0 && bad++ == 0)
                    printf("stage %u, number %d: \"%ls\"\n", i, stage, g_LastWrittenHistory);
            }
            CHECK(bad == 0);
        }
        CHECK(g_StageLockDepth == 0 && g_LockErrors == 0);

        /* OpenParameters failure still releases g_GuardStageLock cleanly. */
        openStatus = STATUS_ACCESS_DENIED;
        RealGuardStage(StageStartFailed);
        openStatus = 0;
        CHECK(g_StageLockDepth == 0 && g_LockErrors == 0);
    }

    printf("durable start guard: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
