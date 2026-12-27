/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of what a start of the clock governor reads and leaves on the disk. run_dpm_start_store.ps1 takes the
 * functions out of dpm.c (dpm-start-store.inc), the decision is bc250_dpm.c itself, and this file gives them a state
 * store whose writes can stop, be refused or stay without a flush.
 *
 * The rule under test is that of end_marker.h: DPM stays on after the machine died above the floor one time, and goes back
 * to the fixed clock when it dies so again before a clean boot, whatever happened to the writes in between.
 */
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <stdio.h>
#include <string.h>
#include "bc250_clock.h"
#include "bc250_dpm.h"
#include "start_mark.h"

typedef LONG NTSTATUS;
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)
#define GuardLog(...) ((void)(0, __VA_ARGS__))

typedef struct {
    struct bc250_dpm_decision Decision;
    BC250_START_MARK Mark;
} BC250_DPM_STATE;
typedef struct {
    BC250_DPM_STATE Dpm;
    struct { BOOLEAN Online; } Smu;
    ULONG OcTier;
    BOOLEAN StartsConfirmed;
} BC250_DEVICE;

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* The state store. The writes From..Until fail, counted from 1. Applies: the value changes all the same, as when only
 * the flush to the disk fails. A power cut is a fault that the driver does not see: success, and nothing applies. */
static struct { const WCHAR *Name; ULONG Value; } disk[16];
/* A stored value that its rule refuses. A read of it closes the whole DPM group, as DriverStateNumber does. */
static const WCHAR *not_valid;
static BOOLEAN group_closed;
static struct { ULONG Count, From, Until; BOOLEAN Applies; NTSTATUS Status; } fault;
static BOOLEAN boot_confirmed;

static int Find(const WCHAR *name)
{
    int i;

    for (i = 0; i < ARRAYSIZE(disk); i++)
        if (disk[i].Name != NULL && wcscmp(disk[i].Name, name) == 0) return i;
    return -1;
}

static void Put(const WCHAR *name, const ULONG *value)
{
    int i = Find(name);

    if (i < 0 && value != NULL)
        for (i = 0; i < ARRAYSIZE(disk) - 1 && disk[i].Name != NULL; i++) ;
    if (i < 0) return;
    disk[i].Name = value != NULL ? name : NULL;
    disk[i].Value = value != NULL ? *value : 0;
}

static NTSTATUS Write(const WCHAR *name, const ULONG *value)
{
    const ULONG n = ++fault.Count;
    const BOOLEAN faulty = n >= fault.From && n <= fault.Until;

    if (!faulty || fault.Applies) Put(name, value);
    return faulty ? fault.Status : STATUS_SUCCESS;
}

static NTSTATUS GuardStoreSetting(const WCHAR *name, ULONG value) { return Write(name, &value); }
static NTSTATUS GuardDeleteSetting(const WCHAR *name) { return Write(name, NULL); }
static BOOLEAN GuardBootConfirmed(void) { return boot_confirmed; }

static NTSTATUS GuardQuerySetting(const WCHAR *name, ULONG *value)
{
    const int i = Find(name);

    if (i < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (not_valid != NULL && wcscmp(name, not_valid) == 0) {
        group_closed = TRUE;
        return STATUS_DATA_ERROR;
    }
    *value = disk[i].Value;
    return STATUS_SUCCESS;
}
static BOOLEAN DriverStateAbsent(const WCHAR *name) { return Find(name) < 0; }

#include "dpm-start-store.inc"
#include "end_history.h"

static BC250_DEVICE device;

static ULONG Value(const WCHAR *name) { const int i = Find(name); return i < 0 ? ~0u : disk[i].Value; }
static void Set(const WCHAR *name, ULONG value) { Put(name, &value); }

/* A machine whose clock was confirmed long ago. */
static void Fresh(void)
{
    memset(disk, 0, sizeof(disk));
    memset(&fault, 0, sizeof(fault));
    not_valid = NULL;
    group_closed = FALSE;
    Set(DPM_SETTING_MODE, BC250_DPM_MODE_DPM);
    Set(DPM_SETTING_CONFIRMED, bc250_dpm_encode(BC250_DPM_DEFAULT_MAX_MHZ));
}

/* The part of DpmStart under test. TRUE when this start governs the clock. */
static int Start(int new_boot, int confirmed, int restart)
{
    struct bc250_dpm_request r;

    (void)new_boot;
    memset(&r, 0, sizeof(r));
    memset(&device, 0, sizeof(device));
    device.Smu.Online = TRUE;
    device.StartsConfirmed = confirmed != 0;
    boot_confirmed = restart != 0;
    DpmReadRequest(&device, &r);
    bc250_dpm_decide(&r, &device.Dpm.Decision);
    DpmPersistDecision(&device.Dpm, &r);
    return device.Dpm.Decision.mode == BC250_DPM_MODE_DPM;
}
#define BOOT() Start(1, 1, 0)

/* The clock goes above the floor, and it comes back. A machine that dies above the floor never comes back. */
static void Raise(void) { CHECK(NT_SUCCESS(DpmSessionIn(&device.Dpm))); }
static void Lower(void) { CHECK(NT_SUCCESS(DpmSessionOut(&device.Dpm))); }
static int Remembers(void) { return Value(DPM_SETTING_LAST_REASON) == BC250_DPM_REASON_KEPT; }

static BOOLEAN Closed(ULONG reason)
{
    return Value(DPM_SETTING_MODE) == BC250_DPM_MODE_FIXED && Value(DPM_SETTING_CLOSED) == reason &&
           Find(DPM_SETTING_SESSION) < 0;
}
static int ClosedUnclean(void) { return Closed(BC250_DPM_REASON_UNCLEAN); }

static void Fault(unsigned n, int lasts, int applies, int sees)
{
    fault.Count = 0;
    fault.From = n;
    fault.Until = lasts ? ~0u : n;
    fault.Applies = applies != 0;
    fault.Status = sees ? STATUS_IO_DEVICE_ERROR : STATUS_SUCCESS;
}

static int Faulted(void)
{
    const int hit = fault.Count >= fault.From;

    memset(&fault, 0, sizeof(fault));
    return hit;
}

static void TestWhatIsNotHistory(void)
{
    unsigned n;

    Fresh();
    CHECK(BOOT() && Value(DPM_SETTING_LAST_REASON) == BC250_DPM_REASON_NONE);
    Raise();
    CHECK(BOOT() && Remembers() && Value(DPM_SETTING_SESSION) == END_MARKER_UNCLEAN);
    CHECK(Value(DPM_SETTING_MODE) == BC250_DPM_MODE_DPM && Find(DPM_SETTING_CLOSED) < 0 &&
          device.Dpm.Mark == BC250_START_MARK_CONFIRMED);
    /* A marker of a driver from before this rule has no bit for the death. It reads as the first one. */
    Fresh();
    Set(DPM_SETTING_SESSION, bc250_dpm_encode(BC250_DPM_DEFAULT_MAX_MHZ));
    CHECK(BOOT() && Remembers());
    /* A stored voltage curve ran when the machine died. */
    Fresh();
    Set(g_CurveSetting[BC250_CURVE_POINTS - 1], 950);
    CHECK(BOOT());
    Raise();
    CHECK(!BOOT() && ClosedUnclean() && Value(g_CurveSetting[BC250_CURVE_POINTS - 1]) == 950);
    /* A stored curve that is not valid must not close the settings of a start that reads no curve for itself. */
    for (n = BC250_DPM_MODE_FIXED; n <= BC250_DPM_MODE_PASSIVE; n++) {
        if (n == BC250_DPM_MODE_DPM) continue;
        Fresh();
        CHECK(BOOT());
        Raise();
        Set(DPM_SETTING_MODE, n);
        Set(g_CurveSetting[2], 1);
        not_valid = g_CurveSetting[2];
        CHECK(!BOOT() && !group_closed && device.Dpm.Decision.mode == n && Find(DPM_SETTING_SESSION) < 0);
    }
    /* A ceiling that nobody confirmed. */
    Fresh();
    Set(DPM_SETTING_MAX, 1800);
    CHECK(BOOT() && device.Dpm.Mark == BC250_START_MARK_PENDING);
    Raise();
    CHECK(!BOOT() && Closed(BC250_DPM_REASON_UNCONFIRMED));
    /* A person asks for the fixed clock after the death, and later for DPM again: nothing is remembered. */
    Fresh();
    CHECK(BOOT());
    Raise();
    Set(DPM_SETTING_MODE, BC250_DPM_MODE_FIXED);
    CHECK(!BOOT() && Find(DPM_SETTING_SESSION) < 0);
    Set(DPM_SETTING_MODE, BC250_DPM_MODE_DPM);
    CHECK(BOOT() && !Remembers());
    /* A disk that refuses every write from the death on: the clock stays at the floor, and the marker stays. */
    Fresh();
    CHECK(BOOT());
    Raise();
    Fault(1, 1, 0, 1);
    for (n = 0; n < 3; n++) {
        CHECK(!BOOT() && device.Dpm.Decision.reason == BC250_DPM_REASON_REGISTRY &&
              device.Dpm.Mark == BC250_START_MARK_NONE);
        CHECK(Find(DPM_SETTING_SESSION) >= 0 && device.Dpm.Decision.max_mhz == BC250_CLOCK_FLOOR_MHZ);
    }
}

int main(void)
{
    static const struct end_history_part clock = { "the clock governor", Fresh, Start, Remembers, ClosedUnclean, Raise,
                                                   Lower, Fault, Faulted };

    TestWhatIsNotHistory();
    EndHistories(&clock);
    printf("%s dpm_start_store: %u checks, %u failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}