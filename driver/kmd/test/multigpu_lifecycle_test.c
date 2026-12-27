/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host unit tests for multi-adapter KMD lifecycle and per-adapter diagnostic isolation:
 *   1. driver/kmd/hang_lifecycle.h (refcounted start/stop/pause/resume/stop-while-paused/unload)
 *   2. Spliced driver/kmd/fan.c unload list (FanDriverInit, Register, Unregister, FanDriverUnload)
 *   3. Spliced driver/kmd/wddm.c WddmTraced (per-adapter trace budget and NULL-device safety)
 *
 * Compiled with both MSVC and clang-cl at /TC /W4 /WX. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hang_lifecycle.h"
#include "log_rate.h"

typedef unsigned char BOOLEAN;
typedef unsigned char KIRQL;
typedef unsigned long ULONG;
typedef long LONG;
typedef long NTSTATUS;
typedef void* PVOID;

#define FALSE ((BOOLEAN)0)
#define TRUE  ((BOOLEAN)1)
#define PASSIVE_LEVEL  ((KIRQL)0)
#define DISPATCH_LEVEL ((KIRQL)2)

#define STATUS_SUCCESS               ((NTSTATUS)0x00000000L)
#define STATUS_UNSUCCESSFUL          ((NTSTATUS)0xC0000001L)
#define STATUS_MONITOR_NO_DESCRIPTOR ((NTSTATUS)0xC01D0001L)
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)

#ifndef _In_
#define _In_
#endif
#ifndef _In_opt_
#define _In_opt_
#endif
#ifndef _In_z_
#define _In_z_
#endif
#ifndef _Inout_
#define _Inout_
#endif

#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define C_ASSERT(expr) typedef char _c_assert_##__LINE__[(expr) ? 1 : -1]
#define CONTAINING_RECORD(address, type, field) \
    ((type*)((char*)(address) - offsetof(type, field)))

#define BC250_FAN_REASON_UNLOAD 3u

typedef struct _LIST_ENTRY {
    struct _LIST_ENTRY* Flink;
    struct _LIST_ENTRY* Blink;
} LIST_ENTRY, *PLIST_ENTRY;

typedef struct _KSPIN_LOCK_HOST {
    int Held;
} KSPIN_LOCK;

typedef struct _BC250_FAN_OWNER {
    LIST_ENTRY UnloadLink;
    BOOLEAN OnUnloadList;
    ULONG Tag;
} BC250_FAN_OWNER;

typedef struct _BC250_DEVICE {
    BC250_FAN_OWNER Fan;
    volatile LONG TracedCalls[18];
    ULONG AdapterId;
} BC250_DEVICE;

static unsigned g_Checks = 0;
static unsigned g_Failures = 0;

#define CHECK(expr) do { \
    g_Checks++; \
    if (!(expr)) { \
        g_Failures++; \
        printf("FAIL line %d: %s\n", __LINE__, #expr); \
    } \
} while (0)

/* ---- host kernel primitives ----------------------------------------------------------------------------------- */

static int g_SpinBalance = 0;
static KIRQL g_CurrentIrql = PASSIVE_LEVEL;
static unsigned g_LogCount = 0;
static char g_LastLog[256];

static void InitializeListHead(PLIST_ENTRY Head)
{
    Head->Flink = Head;
    Head->Blink = Head;
}

static BOOLEAN IsListEmpty(const LIST_ENTRY* Head)
{
    return (Head->Flink == Head) ? TRUE : FALSE;
}

static void InsertTailList(PLIST_ENTRY Head, PLIST_ENTRY Entry)
{
    PLIST_ENTRY prev = Head->Blink;
    Entry->Flink = Head;
    Entry->Blink = prev;
    prev->Flink = Entry;
    Head->Blink = Entry;
}

static PLIST_ENTRY RemoveHeadList(PLIST_ENTRY Head)
{
    PLIST_ENTRY entry = Head->Flink;
    PLIST_ENTRY next = entry->Flink;
    Head->Flink = next;
    next->Blink = Head;
    return entry;
}

static BOOLEAN RemoveEntryList(PLIST_ENTRY Entry)
{
    PLIST_ENTRY prev = Entry->Blink;
    PLIST_ENTRY next = Entry->Flink;
    prev->Flink = next;
    next->Blink = prev;
    return (prev == next) ? TRUE : FALSE;
}

static void KeInitializeSpinLock(KSPIN_LOCK* Lock)
{
    Lock->Held = 0;
}

static void KeAcquireSpinLock(KSPIN_LOCK* Lock, KIRQL* OldIrql)
{
    CHECK(Lock->Held == 0);
    Lock->Held = 1;
    *OldIrql = g_CurrentIrql;
    g_CurrentIrql = DISPATCH_LEVEL;
    g_SpinBalance++;
}

static void KeReleaseSpinLock(KSPIN_LOCK* Lock, KIRQL OldIrql)
{
    CHECK(Lock->Held == 1);
    Lock->Held = 0;
    g_CurrentIrql = OldIrql;
    g_SpinBalance--;
}

static KIRQL KeGetCurrentIrql(void)
{
    return g_CurrentIrql;
}

static LONG InterlockedIncrement(volatile LONG* Value)
{
    *Value = *Value + 1;
    return *Value;
}

static void GuardLog(const char* Format, ...)
{
    va_list args;
    va_start(args, Format);
    vsnprintf(g_LastLog, sizeof(g_LastLog), Format, args);
    va_end(args);
    g_LogCount++;
}

/* Mock FanStop called by spliced FanDriverUnload. */
static unsigned g_FanStops = 0;
static BC250_DEVICE* g_FanStoppedDevices[8];
static ULONG g_FanStoppedReasons[8];

static void FanUnloadListUnregister(BC250_FAN_OWNER* Owner);

static void FanStop(BC250_DEVICE* Device, ULONG Reason)
{
    CHECK(g_CurrentIrql == PASSIVE_LEVEL);
    if (g_FanStops < RTL_NUMBER_OF(g_FanStoppedDevices)) {
        g_FanStoppedDevices[g_FanStops] = Device;
        g_FanStoppedReasons[g_FanStops] = Reason;
    }
    g_FanStops++;
    FanUnloadListUnregister(&Device->Fan);
}

/* ---- spliced production code from driver/kmd/fan.c and driver/kmd/wddm.c ------------------------------------- */

/* ACTUAL_FAN_UNLOAD */

/* ACTUAL_WDDM_TRACED */

/* ---- tests ---------------------------------------------------------------------------------------------------- */

static void TestHangLifecycleSingle(void)
{
    BC250_HANG_LIFECYCLE lc;
    BC250_HANG_ADAPTER_CLAIM a;
    int active = -1, reprime = -1;

    memset(&lc, 0, sizeof(lc));
    memset(&a, 0, sizeof(a));

    /* NULL safety */
    CHECK(Bc250HangClaimBegin(NULL, &a, &active) == -1 && active == 0);
    CHECK(Bc250HangClaimBegin(&lc, NULL, &active) == -1 && active == 0);
    Bc250HangClaimCreated(NULL, &a);
    Bc250HangClaimCreated(&lc, NULL);
    CHECK(Bc250HangRelease(NULL, &a, &active, &reprime) == 0);
    CHECK(Bc250HangRelease(&lc, NULL, &active, &reprime) == 0);
    CHECK(Bc250HangPause(NULL, &a) == 0);
    CHECK(Bc250HangPause(&lc, NULL) == 0);
    CHECK(Bc250HangResume(NULL, &a) == 0);
    CHECK(Bc250HangResume(&lc, NULL) == 0);
    CHECK(Bc250HangForceUnload(NULL) == 0);

    /* Failed creation leaves state clean for retry */
    CHECK(Bc250HangClaimBegin(&lc, &a, &active) == 1);
    CHECK(lc.Created == 0 && lc.ActiveAdapters == 0u && a.Claimed == 0u);
    CHECK(Bc250HangRelease(&lc, &a, &active, &reprime) == 0);

    /* Normal 0 -> 1 creation */
    CHECK(Bc250HangClaimBegin(&lc, &a, &active) == 1);
    Bc250HangClaimCreated(&lc, &a);
    CHECK(lc.Created == 1 && lc.ActiveAdapters == 1u && lc.PausedAdapters == 0u);
    CHECK(a.Claimed == 1u && a.Paused == 0u);

    /* Duplicate claim on same adapter is a no-op */
    CHECK(Bc250HangClaimBegin(&lc, &a, &active) == -1);
    CHECK(lc.ActiveAdapters == 1u);

    /* Pause / double-pause / resume / double-resume */
    CHECK(Bc250HangPause(&lc, &a) == 1);
    CHECK(lc.PausedAdapters == 1u && a.Paused == 1u);
    CHECK(Bc250HangPause(&lc, &a) == 0);
    CHECK(lc.PausedAdapters == 1u);
    CHECK(Bc250HangResume(&lc, &a) == 1);
    CHECK(lc.PausedAdapters == 0u && a.Paused == 0u);
    CHECK(Bc250HangResume(&lc, &a) == 0);

    /* Stop tears down on 1 -> 0; second stop is a no-op */
    CHECK(Bc250HangRelease(&lc, &a, &active, &reprime) == 1);
    CHECK(lc.Created == 0 && lc.ActiveAdapters == 0u && lc.PausedAdapters == 0u && a.Claimed == 0u);
    CHECK(Bc250HangRelease(&lc, &a, &active, &reprime) == 0);

    /* Stop while paused on last adapter cleans PausedAdapters and tears down */
    CHECK(Bc250HangClaimBegin(&lc, &a, &active) == 1);
    Bc250HangClaimCreated(&lc, &a);
    CHECK(Bc250HangPause(&lc, &a) == 1);
    CHECK(Bc250HangRelease(&lc, &a, &active, &reprime) == 1);
    CHECK(lc.Created == 0 && lc.ActiveAdapters == 0u && lc.PausedAdapters == 0u && a.Claimed == 0u && a.Paused == 0u);
}

static void TestHangLifecycleMultiAdapter(void)
{
    BC250_HANG_LIFECYCLE lc;
    BC250_HANG_ADAPTER_CLAIM a, b;
    int active = 0, reprime = 0;

    memset(&lc, 0, sizeof(lc));
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));

    /* A starts (0 -> 1), then B starts (1 -> 2, reuses existing detector) */
    CHECK(Bc250HangClaimBegin(&lc, &a, &active) == 1);
    Bc250HangClaimCreated(&lc, &a);
    CHECK(Bc250HangClaimBegin(&lc, &b, &active) == 0);
    CHECK(active == 1 && lc.Created == 1 && lc.ActiveAdapters == 2u && b.Claimed == 1u);

    /* Stopping B MUST NOT tear down detector while A is active */
    CHECK(Bc250HangRelease(&lc, &b, &active, &reprime) == 0);
    CHECK(lc.Created == 1 && lc.ActiveAdapters == 1u && active == 1 && reprime == 0);
    CHECK(b.Claimed == 0u && a.Claimed == 1u);

    /* B starts again; A stops -> B keeps detector alive */
    CHECK(Bc250HangClaimBegin(&lc, &b, &active) == 0 && active == 1);
    CHECK(Bc250HangRelease(&lc, &a, &active, &reprime) == 0);
    CHECK(lc.Created == 1 && lc.ActiveAdapters == 1u && active == 1 && reprime == 0);

    /* Now B stops -> last adapter leaves -> teardown */
    CHECK(Bc250HangRelease(&lc, &b, &active, &reprime) == 1);
    CHECK(lc.Created == 0 && lc.ActiveAdapters == 0u);

    /* Interleaved pause/resume across 2 adapters */
    CHECK(Bc250HangClaimBegin(&lc, &a, &active) == 1);
    Bc250HangClaimCreated(&lc, &a);
    CHECK(Bc250HangClaimBegin(&lc, &b, &active) == 0 && active == 1);
    CHECK(Bc250HangPause(&lc, &a) == 1 && lc.PausedAdapters == 1u);
    CHECK(Bc250HangPause(&lc, &b) == 1 && lc.PausedAdapters == 2u);
    /* Resuming A alone must NOT resume judging while B is still paused */
    CHECK(Bc250HangResume(&lc, &a) == 0 && lc.PausedAdapters == 1u);
    /* Resuming B brings PausedAdapters to 0 -> judging resumes */
    CHECK(Bc250HangResume(&lc, &b) == 1 && lc.PausedAdapters == 0u);

    /* Stop-while-paused on B releases B's pause count and reprimes judging for A */
    CHECK(Bc250HangPause(&lc, &b) == 1 && lc.PausedAdapters == 1u);
    CHECK(Bc250HangRelease(&lc, &b, &active, &reprime) == 0);
    CHECK(lc.Created == 1 && lc.ActiveAdapters == 1u && lc.PausedAdapters == 0u);
    CHECK(active == 1 && reprime == 1);

    /* B starts while A is paused: watchActive must stay 0 until A resumes */
    CHECK(Bc250HangPause(&lc, &a) == 1 && lc.PausedAdapters == 1u);
    CHECK(Bc250HangClaimBegin(&lc, &b, &active) == 0);
    CHECK(active == 0 && lc.ActiveAdapters == 2u && lc.PausedAdapters == 1u);
    CHECK(Bc250HangResume(&lc, &a) == 1 && lc.PausedAdapters == 0u);

    /* ForceUnload tears down cleanly even with 2 adapters still active */
    CHECK(Bc250HangForceUnload(&lc) == 1);
    CHECK(lc.Created == 0 && lc.ActiveAdapters == 0u && lc.PausedAdapters == 0u);
    CHECK(Bc250HangForceUnload(&lc) == 0);
}

static void TestFanUnloadList(void)
{
    BC250_DEVICE a, b, c;

    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    memset(&c, 0, sizeof(c));
    a.AdapterId = 1u;
    b.AdapterId = 2u;
    c.AdapterId = 3u;
    InitializeListHead(&a.Fan.UnloadLink);
    InitializeListHead(&b.Fan.UnloadLink);
    InitializeListHead(&c.Fan.UnloadLink);

    /* Before FanDriverInit, all list calls are safe no-ops */
    g_FanListInitialized = FALSE;
    g_FanStops = 0;
    FanUnloadListRegister(&a.Fan);
    CHECK(!a.Fan.OnUnloadList);
    FanUnloadListUnregister(&a.Fan);
    FanDriverUnload();
    CHECK(g_FanStops == 0 && g_SpinBalance == 0);

    /* Initialize list */
    FanDriverInit();
    CHECK(g_FanListInitialized);

    /* Register A and B; duplicate register of A is idempotent */
    FanUnloadListRegister(&a.Fan);
    FanUnloadListRegister(&a.Fan);
    FanUnloadListRegister(&b.Fan);
    CHECK(a.Fan.OnUnloadList && b.Fan.OnUnloadList);

    /* Unregister B (simulating FanStop(B)); A must remain registered */
    FanUnloadListUnregister(&b.Fan);
    CHECK(!b.Fan.OnUnloadList && a.Fan.OnUnloadList);
    /* Double unregister of B is a safe no-op */
    FanUnloadListUnregister(&b.Fan);
    CHECK(!b.Fan.OnUnloadList && a.Fan.OnUnloadList);

    /* Unload drains remaining A only */
    g_FanStops = 0;
    FanDriverUnload();
    CHECK(g_FanStops == 1u);
    CHECK(g_FanStoppedDevices[0] == &a && g_FanStoppedReasons[0] == BC250_FAN_REASON_UNLOAD);
    CHECK(!a.Fan.OnUnloadList && IsListEmpty(&g_FanList));
    CHECK(g_SpinBalance == 0);

    /* Register 3 adapters (A, B, C) and verify FanDriverUnload drains all 3 in FIFO order */
    FanUnloadListRegister(&a.Fan);
    FanUnloadListRegister(&b.Fan);
    FanUnloadListRegister(&c.Fan);
    CHECK(a.Fan.OnUnloadList && b.Fan.OnUnloadList && c.Fan.OnUnloadList);

    g_FanStops = 0;
    FanDriverUnload();
    CHECK(g_FanStops == 3u);
    CHECK(g_FanStoppedDevices[0] == &a && g_FanStoppedReasons[0] == BC250_FAN_REASON_UNLOAD);
    CHECK(g_FanStoppedDevices[1] == &b && g_FanStoppedReasons[1] == BC250_FAN_REASON_UNLOAD);
    CHECK(g_FanStoppedDevices[2] == &c && g_FanStoppedReasons[2] == BC250_FAN_REASON_UNLOAD);
    CHECK(!a.Fan.OnUnloadList && !b.Fan.OnUnloadList && !c.Fan.OnUnloadList);
    CHECK(IsListEmpty(&g_FanList) && g_SpinBalance == 0);

    /* Second unload is a no-op */
    g_FanStops = 0;
    FanDriverUnload();
    CHECK(g_FanStops == 0 && g_SpinBalance == 0);
}

static void TestWddmTracedPerAdapter(void)
{
    BC250_DEVICE a, b;
    unsigned i;

    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    a.AdapterId = 1u;
    b.AdapterId = 2u;

    /* Adapter A exhausts its 6-line success budget for CommitVidPn */
    g_LogCount = 0;
    for (i = 0; i < 10u; i++) {
        CHECK(WddmTraced(&a, TracedCommitVidPn, "CommitVidPn", STATUS_SUCCESS, i) == STATUS_SUCCESS);
    }
    CHECK(g_LogCount == 6u);
    CHECK(a.TracedCalls[TracedCommitVidPn] == 10);
    CHECK(b.TracedCalls[TracedCommitVidPn] == 0);

    /* Adapter B must still get its full 6-line budget independently of A */
    g_LogCount = 0;
    for (i = 0; i < 10u; i++) {
        CHECK(WddmTraced(&b, TracedCommitVidPn, "CommitVidPn", STATUS_SUCCESS, i) == STATUS_SUCCESS);
    }
    CHECK(g_LogCount == 6u);
    CHECK(b.TracedCalls[TracedCommitVidPn] == 10);

    /* Adapter A exhausts its 64-line failure budget for QueryDeviceDescriptor */
    g_LogCount = 0;
    for (i = 0; i < 70u; i++) {
        CHECK(WddmTraced(&a, TracedQueryDeviceDescriptor, "QueryDeviceDescriptor", STATUS_UNSUCCESSFUL, i) ==
              STATUS_UNSUCCESSFUL);
    }
    CHECK(g_LogCount == 64u);

    /* Adapter B still gets its full 64-line failure budget */
    g_LogCount = 0;
    for (i = 0; i < 70u; i++) {
        CHECK(WddmTraced(&b, TracedQueryDeviceDescriptor, "QueryDeviceDescriptor", STATUS_UNSUCCESSFUL, i) ==
              STATUS_UNSUCCESSFUL);
    }
    CHECK(g_LogCount == 64u);

    /* GetChildContainerId STATUS_MONITOR_NO_DESCRIPTOR stays capped at 6 per adapter */
    g_LogCount = 0;
    for (i = 0; i < 12u; i++) {
        CHECK(WddmTraced(&a, TracedGetChildContainerId, "GetChildContainerId", STATUS_MONITOR_NO_DESCRIPTOR, i) ==
              STATUS_MONITOR_NO_DESCRIPTOR);
    }
    CHECK(g_LogCount == 6u);
    g_LogCount = 0;
    for (i = 0; i < 12u; i++) {
        CHECK(WddmTraced(&b, TracedGetChildContainerId, "GetChildContainerId", STATUS_MONITOR_NO_DESCRIPTOR, i) ==
              STATUS_MONITOR_NO_DESCRIPTOR);
    }
    CHECK(g_LogCount == 6u);

    /* NULL device is safe and returns the original status */
    g_LogCount = 0;
    CHECK(WddmTraced(NULL, TracedQueryChildRelations, "QueryChildRelations", STATUS_SUCCESS, 4u) == STATUS_SUCCESS);
    CHECK(g_LogCount == 1u);
}

int main(void)
{
    TestHangLifecycleSingle();
    TestHangLifecycleMultiAdapter();
    TestFanUnloadList();
    TestWddmTracedPerAdapter();
    printf("multigpu_lifecycle: %u checks, %u failures\n", g_Checks, g_Failures);
    return g_Failures ? 1 : 0;
}
