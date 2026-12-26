/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the stored V/F curve on a disk that fails. run_dpm_curve_store.ps1 takes the functions of dpm.c that
 * store the curve, read it at a start and confirm it (dpm-curve-store.inc), and this file gives them a state store
 * whose writes can stop, be refused or stay without a flush.
 *
 * The stored curve is eleven registry values and two marks. The first part of one curve and the rest of another is
 * often a curve that passes every rule, so a start would run voltages that nobody chose. The rule under test: after
 * any interruption the next start has the old curve, the new curve or the table's own line. A request that reports
 * success is on the disk.
 */
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <stdio.h>
#include <string.h>
#include "bc250_clock.h"
#include "bc250_dpm.h"

typedef LONG NTSTATUS;
typedef ULONG KIRQL;
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)
#define KeAcquireSpinLock(lock, irql) ((void)(lock), *(irql) = 0)
#define KeReleaseSpinLock(lock, irql) ((void)(lock), (void)(irql))
#define DpmLock(s) ((void)(s))
#define DpmUnlock(s) ((void)(s))
#define GuardLog(...) ((void)(0, __VA_ARGS__))
#define DriverStateGroupEnabled(group) TRUE

typedef struct {
    struct bc250_dpm_curve_state Curve;
    struct { ULONG mode, reason, encoded; } Decision;
    BOOLEAN Pending, Confirmed, CurvePending, CurveConfirmed, WideUv;
    ULONG CurveTrialMs;
    KSPIN_LOCK SnapLock;
} BC250_DPM_STATE;
typedef struct { BC250_DPM_STATE Dpm; struct { volatile LONG WideUv; } Smu; } BC250_DEVICE;

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* The state store. The writes From..Until fail, counted from 1. Applies: the value changes all the same, as when only
 * the flush to the disk fails. A power cut is a fault that the driver does not see: success, and nothing applies. */
static struct { const WCHAR *Name; ULONG Value; } disk[32];
static struct { ULONG Count, From, Until; BOOLEAN Applies; NTSTATUS Status; } fault;

static NTSTATUS Write(const WCHAR *name, const ULONG *value)
{
    const ULONG n = ++fault.Count;
    const BOOLEAN faulty = n >= fault.From && n <= fault.Until;
    int i;

    if (!faulty || fault.Applies) {
        for (i = 0; i < ARRAYSIZE(disk) && (disk[i].Name == NULL || wcscmp(disk[i].Name, name) != 0); i++) ;
        if (i == ARRAYSIZE(disk) && value != NULL)
            for (i = 0; i < ARRAYSIZE(disk) - 1 && disk[i].Name != NULL; i++) ;
        if (i < ARRAYSIZE(disk)) {
            disk[i].Name = value != NULL ? name : NULL;
            disk[i].Value = value != NULL ? *value : 0;
        }
    }
    return faulty ? fault.Status : STATUS_SUCCESS;
}

static NTSTATUS GuardStoreSetting(const WCHAR *name, ULONG value) { return Write(name, &value); }
static NTSTATUS GuardDeleteSetting(const WCHAR *name) { return Write(name, NULL); }

static NTSTATUS GuardQuerySetting(const WCHAR *name, ULONG *value)
{
    int i;

    for (i = 0; i < ARRAYSIZE(disk); i++)
        if (disk[i].Name != NULL && wcscmp(disk[i].Name, name) == 0) {
            *value = disk[i].Value;
            return STATUS_SUCCESS;
        }
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

#include "dpm-curve-store.inc"

static BC250_DEVICE device;
#define STATE (&device.Dpm)

/* The next start of the driver, with a disk that works again. */
static void Start(void)
{
    memset(&fault, 0, sizeof(fault));
    memset(&device, 0, sizeof(device));
    DpmConfigureCurve(&device, STATE, TRUE);
}

static void Try(const struct bc250_clock_curve *curve)
{
    unsigned int level;

    CHECK(bc250_dpm_curve_set_ex(&STATE->Curve, curve, BC250_DPM_CURVE_TRIAL_MS, 0, &level) == BC250_CLOCK_CURVE_OK);
    bc250_dpm_curve_applied(&STATE->Curve, STATE->Curve.serial);
    STATE->Curve.elapsed_ms = BC250_DPM_CURVE_KEEP_MIN_MS;
}

static NTSTATUS Keep(void)
{
    enum bc250_clock_curve_error error = BC250_CLOCK_CURVE_OK;

    return DpmKeepCurveLocked(STATE, &error);
}

static int Runs(const struct bc250_clock_curve *curve)
{
    return memcmp(&STATE->Curve.stored, curve, sizeof(*curve)) == 0 &&
           memcmp(&STATE->Curve.active, curve, sizeof(*curve)) == 0;
}

/* A start that runs the kept curve under its pending mark. */
static void Prepare(const struct bc250_clock_curve *old)
{
    memset(disk, 0, sizeof(disk));
    Start();
    Try(old);
    CHECK(NT_SUCCESS(Keep()));
    Start();
    CHECK(Runs(old) && STATE->CurvePending);
}

int main(void)
{
    static const struct { const char *name; NTSTATUS status; BOOLEAN applies, lasts; } faults[] = {
        { "power cut", STATUS_SUCCESS, FALSE, TRUE },
        { "one write refused", STATUS_ACCESS_DENIED, FALSE, FALSE },
        { "one write not flushed", STATUS_ACCESS_DENIED, TRUE, FALSE },
        { "every write refused", STATUS_ACCESS_DENIED, FALSE, TRUE },
        { "every write not flushed", STATUS_ACCESS_DENIED, TRUE, TRUE },
    };
    static const char *const healthy[] = { "never", "before the request", "after the request" };
    enum { CURVES = 4 };
    struct bc250_clock_curve curve[CURVES], line;
    unsigned int a, b, i, k, when, cases = 0, before, first = 0;
    ULONG n, writes;

    /* Undervolts of 5, 10, 15 and 20 mV, never under the floor of a level: each mix of two of them is a rising curve. */
    bc250_clock_curve_default(&line);
    for (a = 0; a < CURVES; a++)
        for (i = 0; i < BC250_CURVE_POINTS; i++) {
            const unsigned int floor = bc250_clock_floor_mv_ex(
                bc250_dpm_level_mhz(BC250_CURVE_FIRST_LEVEL + i * BC250_CURVE_STRIDE), 0);
            const unsigned int mv = line.mv[i] - 5u * (a + 1u);

            curve[a].mv[i] = mv > floor ? mv : floor;
        }

    for (a = 0; a < CURVES; a++)
        for (b = 0; b <= CURVES; b++) {             /* b == CURVES is a RESET */
            const struct bc250_clock_curve *old = &curve[a], *new = b < CURVES ? &curve[b] : &line;

            Prepare(old);
            if (b < CURVES) Try(new);
            fault.Count = 0;
            CHECK(NT_SUCCESS(b < CURVES ? Keep() : DpmResetCurveLocked(STATE)));
            writes = fault.Count;
            Start();
            CHECK(Runs(new));
            for (k = 0; k < ARRAYSIZE(faults); k++)
                for (n = 1; n <= writes; n++)
                    for (when = 0; when < ARRAYSIZE(healthy); when++, cases++) {
                        NTSTATUS status;

                        before = failures;
                        Prepare(old);
                        if (when == 1) DpmConfirm(&device, "test");         /* no mark is on the disk now */
                        if (b < CURVES) Try(new);
                        fault.Count = 0;
                        fault.From = n;
                        fault.Until = faults[k].lasts ? 0xFFFFFFFFul : n;
                        fault.Applies = faults[k].applies;
                        fault.Status = faults[k].status;
                        status = b < CURVES ? Keep() : DpmResetCurveLocked(STATE);
                        CHECK(Runs(new));                                   /* in force until the end of this start */
                        /* A start that becomes healthy after the request must not bless half a curve. */
                        if (when == 2 && !NT_SUCCESS(faults[k].status)) {
                            memset(&fault, 0, sizeof(fault));
                            DpmConfirm(&device, "test");
                        }
                        Start();
                        CHECK(Runs(old) || Runs(new) || Runs(&line));
                        if (!NT_SUCCESS(faults[k].status)) CHECK(!NT_SUCCESS(status) || Runs(new));
                        if (failures != before && first++ < 12)
                            printf("  curve %u to %u, %s, write %lu of %lu, healthy %s\n", a, b, faults[k].name, n,
                                   writes, healthy[when]);
                    }
        }
    printf("dpm curve store: %u cases, %u with a failure, %u checks, %u failures\n", cases, first, checks, failures);
    return failures != 0;
}
