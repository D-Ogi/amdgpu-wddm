/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host lifecycle and multi-GPU isolation test of the real production driver/kmd/interop.c.
// Verifies:
//   1. Render-only (DisplayBackend == NONE) and non-Cyan-Skillfish (Phoenix) adapters skip InteropStart cleanly:
//      *GpuPresent = *CddInterop = FALSE, zero registry reads/writes/deletes, not added to g_InteropList,
//      clean NOT_RUN snapshot, and InteropUserBegin/InteropAdapterPower/InteropStop are safe no-ops.
//   2. Starting a render-only/Phoenix adapter while a Cyan Skillfish adapter holds an active InteropSession
//      leaves the live sibling's InteropSession and registry values completely untouched.
//   3. Two co-resident Cyan Skillfish display adapters share InteropSession safely under uniform lock order
//      (g_InteropListLock -> S->Lock -> SnapLock, enforced by runtime assertions):
//      - Adapter B starting while Adapter A is marked does not treat A's marker as stale or delete it;
//      - Adapter B unmarking (stop, last user gone, adapter D3, or system power callback) keeps InteropSession
//        on disk while Adapter A stays marked, and deletes InteropSession + records InteropLastEnd only when
//        the last marked adapter unmarks;
//      - System sleep/resume via PowerState callback unmarks cleanly across both adapters and re-marks on S0.
//   4. NULL-pointer and raised-IRQL guards across all public Interop* entry points.
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "device_profile.h"
#include "display_backend.h"
#include "interop_policy.h"
#include "bc250kmd_escape.h"

static unsigned g_Checks = 0u;
static unsigned g_Failures = 0u;
#define CHECK(c) do { \
    g_Checks++; \
    if (!(c)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); \
        g_Failures++; \
        return; \
    } \
} while (0)

/* ---- minimal WDK kernel primitives & lock-order verifier ----------------------------------------------------- */
typedef long NTSTATUS;
typedef unsigned char BOOLEAN;
typedef unsigned char UCHAR;
typedef unsigned int UINT;
typedef unsigned long ULONG;
typedef long LONG;
typedef unsigned long long ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef void* PVOID;
typedef void VOID;
typedef const char* PCSTR;
typedef const wchar_t* PCWSTR;
typedef UCHAR KIRQL;

#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define DISPATCH_LEVEL 2
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034L)
#define STATUS_DELETE_PENDING ((NTSTATUS)0xC0000056L)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xC0000185L)
#define NT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define CONTAINING_RECORD(addr, type, field) ((type*)((char*)(addr) - offsetof(type, field)))
#define C_ASSERT(e) typedef char _c_assert_##__LINE__[(e) ? 1 : -1]

#define PO_CB_SYSTEM_STATE_LOCK 3u

typedef enum _KWAIT_REASON { Executive = 0 } KWAIT_REASON;
typedef enum _KPROCESSOR_MODE { KernelMode = 0 } KPROCESSOR_MODE;
typedef enum _DEVICE_POWER_STATE {
    PowerDeviceUnspecified = 0,
    PowerDeviceD0 = 1,
    PowerDeviceD1 = 2,
    PowerDeviceD2 = 3,
    PowerDeviceD3 = 4
} DEVICE_POWER_STATE;
typedef enum _POWER_ACTION {
    PowerActionNone = 0,
    PowerActionReserved = 1,
    PowerActionSleep = 2,
    PowerActionHibernate = 3,
    PowerActionShutdown = 4,
    PowerActionShutdownReset = 5,
    PowerActionShutdownOff = 6,
    PowerActionWarmEject = 7,
    PowerActionDisplayOff = 8
} POWER_ACTION;

typedef struct _LIST_ENTRY {
    struct _LIST_ENTRY* Flink;
    struct _LIST_ENTRY* Blink;
} LIST_ENTRY, *PLIST_ENTRY;

static void InitializeListHead(PLIST_ENTRY h) { h->Flink = h->Blink = h; }
static void InsertTailList(PLIST_ENTRY h, PLIST_ENTRY e)
{
    PLIST_ENTRY prev = h->Blink;
    e->Flink = h;
    e->Blink = prev;
    prev->Flink = e;
    h->Blink = e;
}
static void RemoveEntryList(PLIST_ENTRY e)
{
    e->Blink->Flink = e->Flink;
    e->Flink->Blink = e->Blink;
}

typedef struct _KMUTEX {
    int Held;
    int IsListLock;
} KMUTEX;

typedef struct _KSPIN_LOCK {
    int Held;
} KSPIN_LOCK;

typedef struct _D3DDDI_ESCAPEFLAGS {
    union {
        struct {
            UINT HardwareAccess : 1;
            UINT DeviceStatusQuery : 1;
            UINT ChangeFrameLatency : 1;
            UINT NoAdapterSynchronization : 1;
            UINT Reserved : 28;
        };
        UINT Value;
    };
} D3DDDI_ESCAPEFLAGS;

typedef VOID CALLBACK_FUNCTION(PVOID Context, PVOID Argument1, PVOID Argument2);
typedef CALLBACK_FUNCTION* PCALLBACK_FUNCTION;
typedef struct _BC250_POWER_NOTIFY {
    PVOID Registration;
    PCALLBACK_FUNCTION Fn;
    PVOID Context;
} BC250_POWER_NOTIFY;

typedef struct _MOCK_SHARED_USER_DATA {
    ULONG BootId;
} MOCK_SHARED_USER_DATA;
static MOCK_SHARED_USER_DATA g_MockSharedUserData = { 42u };
#define SharedUserData (&g_MockSharedUserData)

#include "interop.h"

typedef struct _BC250_START_HEALTH_STATE {
    ULONGLONG Generation;
    int Readers;
} BC250_START_HEALTH_STATE;

typedef struct _BC250_DEVICE {
    const BC250_DEVICE_PROFILE* Profile;
    BC250_DISPLAY_BACKEND DisplayBackend;
    BC250_START_HEALTH_STATE StartHealth;
    BOOLEAN StartsConfirmed;
    BC250_INTEROP_STATE Interop;
} BC250_DEVICE;

/* Runtime lock-order verifier: g_InteropListLock -> adapter Lock -> SnapLock. */
static KIRQL g_MockIrql = PASSIVE_LEVEL;
static int g_ListLockDepth = 0;
static int g_AdapterLockDepth = 0;
static int g_SpinLockDepth = 0;
static int g_LockOrderViolations = 0;
static KMUTEX* g_KnownListMutex = NULL;

static KIRQL KeGetCurrentIrql(void) { return g_MockIrql; }
static LONG InterlockedIncrement(volatile LONG* p) { return ++(*p); }

static void KeInitializeMutex(KMUTEX* m, ULONG level)
{
    (void)level;
    m->Held = 0;
    m->IsListLock = 0;
}
static void KeInitializeSpinLock(KSPIN_LOCK* l) { l->Held = 0; }

static void KeWaitForSingleObject(KMUTEX* m, KWAIT_REASON r, KPROCESSOR_MODE mode, BOOLEAN alert, PVOID timeout)
{
    (void)r; (void)mode; (void)alert; (void)timeout;
    if (g_MockIrql != PASSIVE_LEVEL || g_SpinLockDepth != 0) g_LockOrderViolations++;
    if (m == g_KnownListMutex) {
        if (g_AdapterLockDepth != 0) g_LockOrderViolations++; /* Lock-order inversion! */
        g_ListLockDepth++;
    } else {
        g_AdapterLockDepth++;
    }
    m->Held++;
}
static void KeReleaseMutex(KMUTEX* m, BOOLEAN wait)
{
    (void)wait;
    if (m->Held <= 0) g_LockOrderViolations++;
    m->Held--;
    if (m == g_KnownListMutex) g_ListLockDepth--;
    else g_AdapterLockDepth--;
}
static void KeAcquireSpinLock(KSPIN_LOCK* l, KIRQL* oldIrql)
{
    *oldIrql = g_MockIrql;
    g_SpinLockDepth++;
    l->Held++;
}
static void KeReleaseSpinLock(KSPIN_LOCK* l, KIRQL oldIrql)
{
    (void)oldIrql;
    if (l->Held <= 0) g_LockOrderViolations++;
    l->Held--;
    g_SpinLockDepth--;
}

static BOOLEAN ExAcquireRundownProtection(int* readers) { return (*readers) ? TRUE : FALSE; }
static void ExReleaseRundownProtection(int* readers) { (void)readers; }

static void GuardLog(PCSTR fmt, ...) { (void)fmt; }

/* ---- simulated Parameters registry + volatile InteropBoot subkey --------------------------------------------- */
typedef struct _REG_SLOT {
    const wchar_t* Name;
    int Present;
    ULONG Value;
} REG_SLOT;

static struct {
    REG_SLOT Slots[8];
    int VolatileMarked;
    int FailWrites;
    int FailDeletes;
    unsigned Changes;               /* stores and deletes so far; the ones numbered FaultFrom..FaultUntil fail */
    unsigned FaultFrom, FaultUntil;
    int FaultApplies;               /* the value changes all the same, as when only the flush fails */
    const wchar_t* Unreadable;      /* this value gives an error */
    NTSTATUS FaultStatus;           /* success: a power cut, which the driver does not see */
    unsigned Reads;
    unsigned Writes;
    unsigned Deletes;
    unsigned VolatileReads;
    unsigned VolatileWrites;
} g_Reg;

static void RegReset(void)
{
    memset(&g_Reg, 0, sizeof(g_Reg));
    g_Reg.Slots[0].Name = L"EnableGpuPresentBlit";
    g_Reg.Slots[1].Name = L"EnableCddDwmInterop";
    g_Reg.Slots[2].Name = L"InteropSession";
    g_Reg.Slots[3].Name = L"InteropClosedReason";
    g_Reg.Slots[4].Name = L"InteropLastState";
    g_Reg.Slots[5].Name = L"InteropLastReason";
    g_Reg.Slots[6].Name = L"InteropLastEnd";
}

static REG_SLOT* RegFind(PCWSTR name)
{
    size_t i;
    for (i = 0; i < 7u; i++) {
        if (wcscmp(g_Reg.Slots[i].Name, name) == 0) return &g_Reg.Slots[i];
    }
    return NULL;
}

static NTSTATUS GuardQuerySetting(PCWSTR name, ULONG* outValue)
{
    REG_SLOT* s = RegFind(name);
    g_Reg.Reads++;
    if (g_Reg.Unreadable != NULL && wcscmp(g_Reg.Unreadable, name) == 0) return STATUS_IO_DEVICE_ERROR;
    if (s == NULL || !s->Present) return STATUS_OBJECT_NAME_NOT_FOUND;
    *outValue = s->Value;
    return STATUS_SUCCESS;
}

/* One more change of the registry. FALSE: it does not reach the value. */
static BOOLEAN RegChange(NTSTATUS* status)
{
    const unsigned n = ++g_Reg.Changes;
    const int faulty = n >= g_Reg.FaultFrom && n <= g_Reg.FaultUntil;
    *status = faulty ? g_Reg.FaultStatus : STATUS_SUCCESS;
    return (!faulty || g_Reg.FaultApplies) ? TRUE : FALSE;
}

static NTSTATUS GuardStoreSetting(PCWSTR name, ULONG value)
{
    REG_SLOT* s = RegFind(name);
    NTSTATUS status;
    g_Reg.Writes++;
    if (g_Reg.FailWrites || s == NULL) return STATUS_IO_DEVICE_ERROR;
    if (RegChange(&status)) {
        s->Present = 1;
        s->Value = value;
    }
    return status;
}

static NTSTATUS GuardDeleteSetting(PCWSTR name)
{
    REG_SLOT* s = RegFind(name);
    NTSTATUS status;
    g_Reg.Deletes++;
    if (g_Reg.FailDeletes || s == NULL) return STATUS_IO_DEVICE_ERROR;
    if (RegChange(&status)) {
        s->Present = 0;
        s->Value = 0u;
    }
    return status;
}

static NTSTATUS GuardVolatileQuery(PCWSTR subkey, PCWSTR name, ULONG* outValue)
{
    (void)subkey; (void)name;
    g_Reg.VolatileReads++;
    if (!g_Reg.VolatileMarked) return STATUS_OBJECT_NAME_NOT_FOUND;
    *outValue = 1u;
    return STATUS_SUCCESS;
}

static NTSTATUS GuardVolatileStore(PCWSTR subkey, PCWSTR name, ULONG value)
{
    (void)subkey; (void)name;
    g_Reg.VolatileWrites++;
    if (g_Reg.FailWrites) return STATUS_IO_DEVICE_ERROR;
    g_Reg.VolatileMarked = (value == 1u) ? 1 : 0;
    return STATUS_SUCCESS;
}

static NTSTATUS PowerNotifyRegister(BC250_POWER_NOTIFY* n, PCALLBACK_FUNCTION fn, PVOID ctx)
{
    n->Registration = (PVOID)(uintptr_t)0x1u;
    n->Fn = fn;
    n->Context = ctx;
    return STATUS_SUCCESS;
}

static void PowerNotifyUnregister(BC250_POWER_NOTIFY* n)
{
    n->Registration = NULL;
    n->Fn = NULL;
    n->Context = NULL;
}

static BOOLEAN g_BootConfirmed;
static BOOLEAN GuardBootConfirmed(void) { return g_BootConfirmed; }

/* Spliced production driver/kmd/interop.c */
/* ACTUAL_INTEROP_C */

#include "end_history.h"

static void InitDev(BC250_DEVICE* d, const BC250_DEVICE_PROFILE* prof, BC250_DISPLAY_BACKEND backend, ULONGLONG gen)
{
    memset(d, 0, sizeof(*d));
    d->Profile = prof;
    d->DisplayBackend = backend;
    d->StartHealth.Generation = gen;
    d->StartHealth.Readers = 1;
    InteropInitialize(d);
}

static void QuerySnap(BC250_DEVICE* d, BC250_ESCAPE_INTEROP* out)
{
    D3DDDI_ESCAPEFLAGS f;
    memset(&f, 0, sizeof(f));
    f.NoAdapterSynchronization = 1;
    memset(out, 0, sizeof(*out));
    out->AbiVersion = BC250_INTEROP_ABI;
    out->Op = BC250_INTEROP_OP_READ;
    InteropRequest(d, out, f.Value);
}

static void TestRenderOnlyAndNonCyanIsolation(void)
{
    const BC250_DEVICE_PROFILE* cyan = &g_Bc250DeviceProfiles[0];
    static const BC250_DEVICE_PROFILE phx = {
        BC250_PCI_VENDOR_AMD, 0x15BFu, "Phoenix", "gc_11_0_1",
        BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_NONE,
        1u, 1u, 6u, 12u, 12u, BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_NONE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE, 0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_TABLE, 44u, 1u
    };
    BC250_DEVICE devCyan, devPhxRo, devPhxDcn, devCyanRo;
    BC250_ESCAPE_INTEROP esc;
    BOOLEAN gpu = TRUE, cdd = TRUE;
    unsigned r0, w0, d0, vr0, vw0;

    RegReset();
    InteropDriverInit();
    g_KnownListMutex = &g_InteropListLock;
    g_LockOrderViolations = 0;

    InitDev(&devCyan, cyan, BC250_DISPLAY_BACKEND_DCN_2_01, 10ull);
    InitDev(&devPhxRo, &phx, BC250_DISPLAY_BACKEND_NONE, 20ull);
    InitDev(&devPhxDcn, &phx, BC250_DISPLAY_BACKEND_DCN_3_1_4, 21ull);
    InitDev(&devCyanRo, cyan, BC250_DISPLAY_BACKEND_NONE, 22ull);

    /* Start Cyan Skillfish display adapter and mark an active DWM interop session. */
    InteropStart(&devCyan, &gpu, &cdd);
    CHECK(gpu == TRUE && cdd == TRUE && devCyan.Interop.Listed == TRUE);
    CHECK(InteropUserBegin(&devCyan) == TRUE);
    CHECK(devCyan.Interop.Session.marked == 1 && RegFind(L"InteropSession")->Present == 1);

    /* Snapshot registry counters; starting render-only / Phoenix adapters must touch NOTHING on disk. */
    r0 = g_Reg.Reads; w0 = g_Reg.Writes; d0 = g_Reg.Deletes;
    vr0 = g_Reg.VolatileReads; vw0 = g_Reg.VolatileWrites;

    gpu = TRUE; cdd = TRUE;
    InteropStart(&devPhxRo, &gpu, &cdd);
    CHECK(gpu == FALSE && cdd == FALSE && devPhxRo.Interop.Listed == FALSE);
    QuerySnap(&devPhxRo, &esc);
    CHECK(esc.Status == BC250_ESCAPE_STATUS_DONE && esc.Reason == BC250_INTEROP_REASON_NOT_RUN &&
          esc.Flags == 0u && esc.Generation == 20ull);

    /* Phoenix even with DCN 3.1.4 and Cyan Skillfish render-only also skip interop cleanly. */
    gpu = TRUE; cdd = TRUE;
    InteropStart(&devPhxDcn, &gpu, &cdd);
    CHECK(gpu == FALSE && cdd == FALSE && devPhxDcn.Interop.Listed == FALSE);
    gpu = TRUE; cdd = TRUE;
    InteropStart(&devCyanRo, &gpu, &cdd);
    CHECK(gpu == FALSE && cdd == FALSE && devCyanRo.Interop.Listed == FALSE);

    /* Unlisted adapters refuse UserBegin and ignore UserEnd / AdapterPower / Stop with zero registry traffic. */
    CHECK(InteropUserBegin(&devPhxRo) == FALSE);
    InteropUserEnd(&devPhxRo);
    InteropAdapterPower(&devPhxRo, PowerDeviceD3, PowerActionSleep);
    InteropAdapterPower(&devPhxRo, PowerDeviceD0, PowerActionNone);
    InteropStop(&devPhxRo);
    InteropRemove(&devPhxRo);

    CHECK(g_Reg.Reads == r0 && g_Reg.Writes == w0 && g_Reg.Deletes == d0 &&
          g_Reg.VolatileReads == vr0 && g_Reg.VolatileWrites == vw0);
    /* Sibling Cyan Skillfish session marker remained intact on disk. */
    CHECK(RegFind(L"InteropSession")->Present == 1 && RegFind(L"InteropSession")->Value == 42u);
    CHECK(devCyan.Interop.Session.marked == 1);
    QuerySnap(&devPhxRo, &esc);
    CHECK(esc.Reason == BC250_INTEROP_REASON_NOT_RUN && esc.Flags == 0u && esc.Marks == 0u && esc.Unmarks == 0u);

    /* Stopping Cyan Skillfish cleans up the marker. */
    InteropStop(&devCyan);
    CHECK(devCyan.Interop.Listed == FALSE && devCyan.Interop.Session.marked == 0);
    CHECK(RegFind(L"InteropSession")->Present == 0 && RegFind(L"InteropLastEnd")->Value == BC250_INTEROP_END_STOP);
    InteropDriverUnload();
    CHECK(g_LockOrderViolations == 0 && g_ListLockDepth == 0 && g_AdapterLockDepth == 0 && g_SpinLockDepth == 0);
}

static void TestTwoInteropAdaptersSharedSession(void)
{
    const BC250_DEVICE_PROFILE* cyan = &g_Bc250DeviceProfiles[0];
    BC250_DEVICE a, b;
    BC250_ESCAPE_INTEROP escA, escB;
    BOOLEAN gpuA = FALSE, cddA = FALSE, gpuB = FALSE, cddB = FALSE;

    RegReset();
    InteropDriverInit();
    g_KnownListMutex = &g_InteropListLock;
    g_LockOrderViolations = 0;

    InitDev(&a, cyan, BC250_DISPLAY_BACKEND_DCN_2_01, 100ull);
    InitDev(&b, cyan, BC250_DISPLAY_BACKEND_DCN_2_01, 200ull);

    /* Adapter A starts and marks InteropSession. */
    InteropStart(&a, &gpuA, &cddA);
    CHECK(gpuA && cddA);
    CHECK(InteropUserBegin(&a) == TRUE);
    CHECK(a.Interop.Session.marked == 1 && RegFind(L"InteropSession")->Present == 1);

    /* Adapter B starts while A holds the live session: B must NOT treat it as STALE or delete InteropSession. */
    InteropStart(&b, &gpuB, &cddB);
    CHECK(gpuB && cddB && b.Interop.Listed == TRUE);
    CHECK(RegFind(L"InteropSession")->Present == 1 && RegFind(L"InteropSession")->Value == 42u);
    QuerySnap(&b, &escB);
    CHECK((escB.Flags & (BC250_INTEROP_FLAG_STALE | BC250_INTEROP_FLAG_UNCLEAN)) == 0u);
    CHECK(escB.SessionBootId == 0u && escB.Effective == BC250_INTEROP_ALL);

    /* Adapter B marks too; then B loses its last user -> InteropSession MUST remain on disk for A! */
    CHECK(InteropUserBegin(&b) == TRUE);
    CHECK(b.Interop.Session.marked == 1);
    InteropUserEnd(&b);
    CHECK(b.Interop.Session.marked == 0 && b.Interop.Work.Unmarks == 1u);
    CHECK(RegFind(L"InteropSession")->Present == 1 && RegFind(L"InteropLastEnd")->Present == 0);
    CHECK(a.Interop.Session.marked == 1);

    /* Adapter B marks again, then stops -> InteropSession MUST still remain on disk for A! */
    CHECK(InteropUserBegin(&b) == TRUE && b.Interop.Session.marked == 1);
    InteropStop(&b);
    CHECK(b.Interop.Listed == FALSE && b.Interop.Session.marked == 0);
    CHECK(RegFind(L"InteropSession")->Present == 1 && RegFind(L"InteropLastEnd")->Present == 0);

    /* Re-start B and test system sleep/resume via \Callback\PowerState across both marked adapters. */
    InteropStart(&b, &gpuB, &cddB);
    CHECK(gpuB && cddB && InteropUserBegin(&b) == TRUE);
    CHECK(a.Interop.Session.marked == 1 && b.Interop.Session.marked == 1);

    g_InteropPower.Fn(g_InteropPower.Context, (PVOID)(ULONG_PTR)PO_CB_SYSTEM_STATE_LOCK, NULL);
    CHECK(a.Interop.Session.marked == 0 && b.Interop.Session.marked == 0);
    CHECK(a.Interop.Session.down == 1 && b.Interop.Session.down == 1);
    CHECK(RegFind(L"InteropSession")->Present == 0);
    CHECK(RegFind(L"InteropLastEnd")->Present == 1 &&
          RegFind(L"InteropLastEnd")->Value == BC250_INTEROP_END_SYSTEM_POWER);

    /* Back in S0: both adapters re-mark cleanly. */
    g_InteropPower.Fn(g_InteropPower.Context, (PVOID)(ULONG_PTR)PO_CB_SYSTEM_STATE_LOCK, (PVOID)(ULONG_PTR)1u);
    CHECK(a.Interop.Session.marked == 1 && b.Interop.Session.marked == 1);
    CHECK(RegFind(L"InteropSession")->Present == 1);

    /* Adapter B goes to D3 for shutdown while A is still up -> shared marker stays until A also stops/D3s. */
    InteropAdapterPower(&b, PowerDeviceD3, PowerActionShutdown);
    CHECK(b.Interop.Session.marked == 0 && RegFind(L"InteropSession")->Present == 1);
    /* Now A stops as the last marked adapter -> shared marker deleted and InteropLastEnd recorded. */
    InteropStop(&a);
    CHECK(a.Interop.Session.marked == 0 && RegFind(L"InteropSession")->Present == 0);
    CHECK(RegFind(L"InteropLastEnd")->Value == BC250_INTEROP_END_STOP);

    QuerySnap(&a, &escA);
    CHECK(escA.LastEnd == BC250_INTEROP_END_STOP && escA.Users == 0u);

    InteropStop(&b);
    InteropDriverUnload();
    CHECK(g_LockOrderViolations == 0 && g_ListLockDepth == 0 && g_AdapterLockDepth == 0 && g_SpinLockDepth == 0);
}

static void TestFaultInjectionAndEdgeCases(void)
{
    const BC250_DEVICE_PROFILE* cyan = &g_Bc250DeviceProfiles[0];
    BC250_DEVICE a, b;
    BC250_ESCAPE_INTEROP esc;
    BOOLEAN gpu = FALSE, cdd = FALSE;

    /* 1. FailDeletes on last-marked SYSTEM_DOWN -> retried and cleared on AdapterPower(D3). */
    RegReset();
    g_MockSharedUserData.BootId = 42u;
    InteropDriverInit();
    g_KnownListMutex = &g_InteropListLock;
    g_LockOrderViolations = 0;

    InitDev(&a, cyan, BC250_DISPLAY_BACKEND_DCN_2_01, 10ull);
    InitDev(&b, cyan, BC250_DISPLAY_BACKEND_DCN_2_01, 20ull);
    InteropStart(&a, &gpu, &cdd); CHECK(gpu && cdd);
    InteropStart(&b, &gpu, &cdd); CHECK(gpu && cdd);
    CHECK(InteropUserBegin(&a) == TRUE && InteropUserBegin(&b) == TRUE);

    g_Reg.FailDeletes = 1;
    g_InteropPower.Fn(g_InteropPower.Context, (PVOID)(ULONG_PTR)PO_CB_SYSTEM_STATE_LOCK, NULL);
    /* First adapter unmarked locally; last adapter failed delete so it retains marked=1 and disk marker. */
    CHECK(a.Interop.Session.marked == 0 && b.Interop.Session.marked == 1);
    CHECK(RegFind(L"InteropSession")->Present == 1);

    g_Reg.FailDeletes = 0;
    InteropAdapterPower(&b, PowerDeviceD3, PowerActionShutdown);
    CHECK(b.Interop.Session.marked == 0 && RegFind(L"InteropSession")->Present == 0);
    CHECK(RegFind(L"InteropLastEnd")->Value == BC250_INTEROP_END_ADAPTER_D3);
    InteropStop(&a);
    InteropStop(&b);

    /* 2. Transient FailDeletes in InteropStop -> retried and cleared by InteropRemove; surprise InteropRemove
     * while sibling is marked preserves shared marker, then last adapter InteropRemove clears it. */
    InteropStart(&a, &gpu, &cdd); CHECK(gpu && cdd);
    InteropStart(&b, &gpu, &cdd); CHECK(gpu && cdd);
    CHECK(InteropUserBegin(&a) == TRUE && InteropUserBegin(&b) == TRUE);

    /* Surprise InteropRemove on B while A is marked keeps shared marker. */
    InteropRemove(&b);
    CHECK(b.Interop.Listed == FALSE && b.Interop.Session.marked == 0 && b.Interop.Session.users == 0u);
    CHECK(RegFind(L"InteropSession")->Present == 1 && a.Interop.Session.marked == 1);

    /* InteropStop on A hits transient delete failure -> InteropRemove retries and deletes marker. */
    g_Reg.FailDeletes = 1;
    InteropStop(&a);
    CHECK(a.Interop.Listed == FALSE && a.Interop.Session.marked == 1 && RegFind(L"InteropSession")->Present == 1);
    g_Reg.FailDeletes = 0;
    InteropRemove(&a);
    CHECK(a.Interop.Session.marked == 0 && RegFind(L"InteropSession")->Present == 0);
    CHECK(RegFind(L"InteropLastEnd")->Value == BC250_INTEROP_END_STOP);

    /* 3. FailWrites during InteropUserBegin -> MarkFailures++, marked stays 0; retry succeeds. */
    InteropStart(&a, &gpu, &cdd); CHECK(gpu && cdd);
    g_Reg.FailWrites = 1;
    CHECK(InteropUserBegin(&a) == TRUE);
    CHECK(a.Interop.Session.marked == 0 && a.Interop.Work.MarkFailures == 1u && RegFind(L"InteropSession")->Present == 0);
    g_Reg.FailWrites = 0;
    CHECK(InteropUserBegin(&a) == TRUE);
    CHECK(a.Interop.Session.marked == 1 && a.Interop.Work.Marks == 1u && RegFind(L"InteropSession")->Present == 1);

    /* 4. Single-adapter stale marker (same boot, volatile record present, delisted without unmark) -> cleared, open. */
    g_Reg.FailDeletes = 1;
    InteropStop(&a);
    g_Reg.FailDeletes = 0;
    CHECK(a.Interop.Session.marked == 1 && RegFind(L"InteropSession")->Present == 1 && g_Reg.VolatileMarked == 1);
    InteropStart(&a, &gpu, &cdd);
    CHECK(gpu == TRUE && cdd == TRUE && RegFind(L"InteropSession")->Present == 0);
    QuerySnap(&a, &esc);
    CHECK((esc.Flags & BC250_INTEROP_FLAG_STALE) != 0u && (esc.Flags & BC250_INTEROP_FLAG_UNCLEAN) == 0u);

    /* 5. Single-adapter unclean boot (marker survived reboot, volatile record gone) -> durable persist_close. */
    CHECK(InteropUserBegin(&a) == TRUE && RegFind(L"InteropSession")->Present == 1);
    g_Reg.FailDeletes = 1;
    InteropStop(&a);
    g_Reg.FailDeletes = 0;
    g_Reg.VolatileMarked = 0;
    g_MockSharedUserData.BootId = 43u;
    InteropStart(&a, &gpu, &cdd);
    CHECK(gpu == FALSE && cdd == FALSE);
    CHECK(RegFind(L"EnableGpuPresentBlit")->Present == 1 && RegFind(L"EnableGpuPresentBlit")->Value == 0u);
    CHECK(RegFind(L"EnableCddDwmInterop")->Present == 1 && RegFind(L"EnableCddDwmInterop")->Value == 0u);
    CHECK(RegFind(L"InteropClosedReason")->Present == 1 && RegFind(L"InteropClosedReason")->Value == BC250_INTEROP_REASON_UNCLEAN);
    CHECK(RegFind(L"InteropSession")->Present == 0);
    QuerySnap(&a, &esc);
    CHECK(esc.Reason == BC250_INTEROP_REASON_UNCLEAN && (esc.Flags & BC250_INTEROP_FLAG_PERSISTED) != 0u);

    InteropStop(&a);
    InteropDriverUnload();
    CHECK(g_LockOrderViolations == 0 && g_ListLockDepth == 0 && g_AdapterLockDepth == 0 && g_SpinLockDepth == 0);
}

/* Another start of the driver in the same boot. */
static BOOLEAN Restart(BC250_DEVICE* d)
{
    BOOLEAN gpu = FALSE, cdd = FALSE;
    InteropStart(d, &gpu, &cdd);
    return gpu;
}

/* ---- the end marker over several boots (end_history.h) -------------------------------------------------------- */

static BC250_DEVICE g_Part[2];
static unsigned g_Parts;                /* one adapter with the path, or two that share the marker */
static BOOLEAN g_PartOpen[2];
static unsigned g_PartErrors;           /* the adapters or the two switches do not agree */

static void PartFresh(void)
{
    RegReset();
    g_BootConfirmed = FALSE;
}

/* 1: a start opened the path. The second adapter counts after the first one, so for it a start always waits. */
static int PartStart(int new_boot, int starts_confirmed, int boot_confirmed)
{
    unsigned i;

    if (new_boot) {
        g_Reg.VolatileMarked = 0;
        g_MockSharedUserData.BootId++;
        InteropDriverInit();
        g_KnownListMutex = &g_InteropListLock;
    } else {
        for (i = 0; i < g_Parts; i++) InteropStop(&g_Part[i]);
    }
    g_BootConfirmed = boot_confirmed ? TRUE : FALSE;
    for (i = 0; i < g_Parts; i++) {
        BOOLEAN gpu = FALSE, cdd = FALSE;
        InitDev(&g_Part[i], &g_Bc250DeviceProfiles[0], BC250_DISPLAY_BACKEND_DCN_2_01, 1ull);
        g_Part[i].StartsConfirmed = (starts_confirmed && i == 0u) ? TRUE : FALSE;
        InteropStart(&g_Part[i], &gpu, &cdd);
        g_PartOpen[i] = gpu;
        if (gpu != cdd || (g_Reg.FaultFrom == 0u && gpu != g_PartOpen[0])) g_PartErrors++;
    }
    return g_PartOpen[0] || (g_Parts > 1u && g_PartOpen[1]);
}

static int PartRemembers(void)
{
    BC250_ESCAPE_INTEROP esc;
    unsigned i, kept = 0;

    for (i = 0; i < g_Parts; i++) {
        QuerySnap(&g_Part[i], &esc);
        kept += esc.Reason == BC250_INTEROP_REASON_KEPT;
    }
    if (kept != 0u && kept != g_Parts) g_PartErrors++;
    return kept != 0u;
}

static int PartClosed(void)
{
    const REG_SLOT *blit = RegFind(L"EnableGpuPresentBlit"), *cdd = RegFind(L"EnableCddDwmInterop");

    return blit->Present && blit->Value == 0u && cdd->Present && cdd->Value == 0u && !RegFind(L"InteropSession")->Present &&
           RegFind(L"InteropClosedReason")->Value == BC250_INTEROP_REASON_UNCLEAN;
}

static void PartUse(void)
{
    unsigned i;
    for (i = 0; i < g_Parts; i++)
        if (g_PartOpen[i]) CHECK(InteropUserBegin(&g_Part[i]) && g_Part[i].Interop.Session.marked);
}

static void PartStop(void)
{
    unsigned i;
    for (i = 0; i < g_Parts; i++) InteropAdapterPower(&g_Part[i], PowerDeviceD3, PowerActionShutdownReset);
}

static void PartFault(unsigned n, int lasts, int applies, int sees)
{
    g_Reg.FaultFrom = g_Reg.Changes + n;
    g_Reg.FaultUntil = lasts ? ~0u : g_Reg.FaultFrom;
    g_Reg.FaultApplies = applies;
    g_Reg.FaultStatus = sees ? STATUS_IO_DEVICE_ERROR : STATUS_SUCCESS;
}

static int PartFaulted(void)
{
    const int hit = g_Reg.Changes >= g_Reg.FaultFrom;
    g_Reg.FaultFrom = g_Reg.FaultUntil = 0u;
    return hit;
}

static void TestUncleanEnds(void)
{
    static const struct end_history_part one = { "the desktop path", PartFresh, PartStart, PartRemembers, PartClosed, PartUse,
                                                 PartStop, PartFault, PartFaulted };
    static const struct end_history_part two = { "the desktop path of two adapters", PartFresh, PartStart, PartRemembers,
                                                 PartClosed, PartUse, PartStop, PartFault, PartFaulted };
    BC250_ESCAPE_INTEROP esc;
    unsigned i;

    g_LockOrderViolations = 0;
    g_Parts = 1;
    EndHistories(&one);
    g_Parts = 2;
    EndHistories(&two);
    CHECK(g_PartErrors == 0u);

    /* What the tools read after the first death. */
    g_Parts = 1;
    PartFresh();
    CHECK(PartStart(1, 1, 0));
    PartUse();
    i = g_MockSharedUserData.BootId;
    CHECK(PartStart(1, 1, 0));
    QuerySnap(&g_Part[0], &esc);
    CHECK(esc.Reason == BC250_INTEROP_REASON_KEPT && esc.Effective == BC250_INTEROP_ALL && esc.ClosedReason == 0u);
    CHECK((esc.Flags & BC250_INTEROP_FLAG_UNCLEAN) != 0u && (esc.Flags & BC250_INTEROP_FLAG_CLOSED_BY_DRIVER) == 0u);
    CHECK(esc.SessionBootId == i && esc.BootId == i + 1u);
    CHECK(RegFind(L"InteropSession")->Value == END_MARKER_UNCLEAN && !RegFind(L"EnableGpuPresentBlit")->Present);
    /* The session after it has both: its own boot and the death. The next start still shows the boot alone. */
    PartUse();
    CHECK(RegFind(L"InteropSession")->Value == ((i + 1u) | END_MARKER_UNCLEAN));
    CHECK(!PartStart(1, 1, 0));
    QuerySnap(&g_Part[0], &esc);
    CHECK(esc.SessionBootId == i + 1u && esc.Reason == BC250_INTEROP_REASON_UNCLEAN);

    /* A disk that refuses every write from the first death on: no start of any later boot opens the path. */
    PartFresh();
    CHECK(PartStart(1, 1, 0));
    PartUse();
    g_Reg.FailWrites = 1;
    for (i = 0; i < 3u; i++) CHECK(!PartStart(1, 1, 0));
    QuerySnap(&g_Part[0], &esc);
    CHECK(esc.Reason == BC250_INTEROP_REASON_REGISTRY && esc.Effective == 0u && RegFind(L"InteropSession")->Present);
    /* A marker that nobody can read says nothing: closed for this start, and nothing is written over it. */
    PartFresh();
    CHECK(PartStart(1, 1, 0));
    PartUse();
    g_Reg.Unreadable = L"InteropSession";
    CHECK(!PartStart(1, 1, 0) && RegFind(L"InteropSession")->Present && !RegFind(L"InteropClosedReason")->Present);
    QuerySnap(&g_Part[0], &esc);
    CHECK(esc.Reason == BC250_INTEROP_REASON_REGISTRY);
    g_Reg.Unreadable = NULL;
    CHECK(PartStart(1, 1, 0) && PartRemembers());
    CHECK(g_LockOrderViolations == 0);
}

static void TestNullAndIrqlGuards(void)
{
    const BC250_DEVICE_PROFILE* cyan = &g_Bc250DeviceProfiles[0];
    BC250_DEVICE d;
    BC250_ESCAPE_INTEROP esc;
    BOOLEAN gpu = TRUE, cdd = TRUE;
    unsigned r0, w0, d0, vr0, vw0;

    RegReset();
    InteropDriverInit();
    g_KnownListMutex = &g_InteropListLock;
    g_LockOrderViolations = 0;

    InitDev(&d, cyan, BC250_DISPLAY_BACKEND_DCN_2_01, 1ull);

    InteropInitialize(NULL);
    InteropStart(NULL, &gpu, &cdd);
    CHECK(gpu == FALSE && cdd == FALSE);
    gpu = TRUE; cdd = TRUE;
    InteropStart(&d, NULL, &cdd);
    CHECK(cdd == FALSE && d.Interop.Listed == FALSE);
    gpu = TRUE; cdd = TRUE;
    InteropStart(&d, &gpu, NULL);
    CHECK(gpu == FALSE && d.Interop.Listed == FALSE);
    InteropStart(&d, NULL, NULL);
    CHECK(d.Interop.Listed == FALSE);
    CHECK(InteropUserBegin(NULL) == FALSE);
    InteropUserEnd(NULL);
    InteropStop(NULL);
    InteropRemove(NULL);
    InteropAdapterPower(NULL, PowerDeviceD3, PowerActionSleep);
    InteropLogSummary(NULL);
    InteropRequest(NULL, NULL, 0u);
    memset(&esc, 0xAA, sizeof(esc));
    esc.AbiVersion = BC250_INTEROP_ABI;
    esc.Op = BC250_INTEROP_OP_READ;
    InteropRequest(NULL, &esc, 8u);
    CHECK(esc.Status == BC250_ESCAPE_STATUS_REFUSED && esc.NtStatus == (ULONG)STATUS_INVALID_PARAMETER);

    /* Raised IRQL across all entry points and power callback: zero registry traffic and power-above counted. */
    InteropStart(&d, &gpu, &cdd);
    CHECK(gpu == TRUE && cdd == TRUE && InteropUserBegin(&d) == TRUE && d.Interop.Session.marked == 1);
    r0 = g_Reg.Reads; w0 = g_Reg.Writes; d0 = g_Reg.Deletes;
    vr0 = g_Reg.VolatileReads; vw0 = g_Reg.VolatileWrites;

    g_MockIrql = DISPATCH_LEVEL;
    gpu = TRUE; cdd = TRUE;
    InteropStart(&d, &gpu, &cdd);
    CHECK(gpu == FALSE && cdd == FALSE);
    CHECK(InteropUserBegin(&d) == FALSE);
    InteropUserEnd(&d);
    InteropAdapterPower(&d, PowerDeviceD3, PowerActionShutdown);
    InteropStop(&d);
    InteropRemove(&d);
    g_InteropPower.Fn(g_InteropPower.Context, (PVOID)(ULONG_PTR)PO_CB_SYSTEM_STATE_LOCK, NULL);
    g_MockIrql = PASSIVE_LEVEL;

    CHECK(g_InteropPowerAbove == 1);
    CHECK(d.Interop.Listed == TRUE && d.Interop.Session.marked == 1);
    CHECK(g_Reg.Reads == r0 && g_Reg.Writes == w0 && g_Reg.Deletes == d0 &&
          g_Reg.VolatileReads == vr0 && g_Reg.VolatileWrites == vw0);

    InteropStop(&d);
    InteropDriverUnload();
    CHECK(g_LockOrderViolations == 0 && g_ListLockDepth == 0 && g_AdapterLockDepth == 0 && g_SpinLockDepth == 0);
}

int main(void)
{
    TestRenderOnlyAndNonCyanIsolation();
    TestTwoInteropAdaptersSharedSession();
    TestFaultInjectionAndEdgeCases();
    TestUncleanEnds();
    TestNullAndIrqlGuards();
    printf("%s interop_lifecycle_test: %u checks, %u failures\n",
           g_Failures ? "FAIL" : "PASS", g_Checks, g_Failures);
    return g_Failures ? 1 : 0;
}
