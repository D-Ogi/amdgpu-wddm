/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the stored V/F curve on a disk that fails. run_dpm_curve_store.ps1 takes the functions of dpm.c that
 * store the curve, read it at a start and confirm it (dpm-curve-store.inc), and this file gives them a state store
 * whose writes can stop, be refused or stay without a flush.
 *
 * The stored curve is eleven registry values and two marks. The first part of one curve and the rest of another is
 * often a curve that passes every rule, so a start would run voltages that nobody chose. The rule under test: after
 * any interruption the next start has the old curve, the new curve or the table's own line. A request that reports
 * success is on the disk, and a request that reports an error says what the next start will run. It never reads the
 * curve back to say it, because after a failed write a read can fail too.
 */
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <stdio.h>
#include <string.h>
#include "bc250_clock.h"
#include "bc250_dpm.h"
#include "bc250kmd_escape.h"
#include "start_mark.h"

typedef LONG NTSTATUS;
typedef ULONG KIRQL;
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)
#define KeAcquireSpinLock(lock, irql) ((void)(lock), *(irql) = 0)
#define KeReleaseSpinLock(lock, irql) ((void)(lock), (void)(irql))
#define DpmLock(s) ((void)(s))
#define DpmUnlock(s) ((void)(s))
#define GuardLog(...) ((void)(0, __VA_ARGS__))
#define DriverStateGroupEnabled(group) TRUE
#define KeWaitForSingleObject(object, reason, mode, alertable, timeout) ((void)(object))
#define KeReleaseMutex(mutex, wait) ((void)(mutex))
#define ExAcquireRundownProtection(rundown) ((void)(rundown), TRUE)
#define ExReleaseRundownProtection(rundown) ((void)(rundown))
#pragma warning(disable : 4201)     /* the unnamed bit fields of the display header */
typedef union { struct { UINT HardwareAccess : 1, DeviceStatusQuery : 1, ChangeFrameLatency : 1, NoAdapterSynchronization : 1; }; UINT Value; } D3DDDI_ESCAPEFLAGS;
typedef struct { ULONG Flags, ObservedMHz, ObservedVid, MaxMHz, Mode; LONG TemperatureMc; ULONGLONG Generation; } BC250_DPM_SNAP;

typedef struct {
    struct bc250_dpm_curve_state Curve;
    struct { ULONG mode, reason, encoded; } Decision;
    struct { ULONG level; } Gov;
    BC250_DPM_SNAP Snap;
    BC250_START_MARK Mark, CurveMark;
    BOOLEAN WideUv, Created, GaveUp;
    ULONG CurveTrialMs;
    ULONGLONG Generation;
    int TickLock;
    KSPIN_LOCK SnapLock;
} BC250_DPM_STATE;
typedef struct {
    BC250_DPM_STATE Dpm;
    struct { volatile LONG WideUv; BOOLEAN BoardAllowed; } Smu;
    struct { int Readers; } StartHealth;
    BOOLEAN FullWddm;
} BC250_DEVICE;

static const struct fault_kind { const char *name; NTSTATUS status; BOOLEAN applies, lasts; } faults[] = {
    { "power cut", STATUS_SUCCESS, FALSE, TRUE },
    { "one write refused", STATUS_ACCESS_DENIED, FALSE, FALSE },
    { "one write not flushed", STATUS_ACCESS_DENIED, TRUE, FALSE },
    { "every write refused", STATUS_ACCESS_DENIED, FALSE, TRUE },
    { "every write not flushed", STATUS_ACCESS_DENIED, TRUE, TRUE },
};
static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* The state store. The writes From..Until fail, counted from 1. Applies: the value changes all the same, as when only
 * the flush to the disk fails. A power cut is a fault that the driver does not see: success, and nothing applies.
 * Blind: nobody can say any more whether a mark is there. Pause: a power transition ends the trial during write 1. */
static struct { const WCHAR *Name; ULONG Value; } disk[32];
static struct { ULONG Count, From, Until; BOOLEAN Applies, Blind, Pause; NTSTATUS Status; } fault;
static ULONG reads;
static void PauseTrial(void);

static NTSTATUS Write(const WCHAR *name, const ULONG *value)
{
    const ULONG n = ++fault.Count;
    const BOOLEAN faulty = n >= fault.From && n <= fault.Until;
    int i;

    if (fault.Pause && n == 1) PauseTrial();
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

    reads++;
    for (i = 0; i < ARRAYSIZE(disk); i++)
        if (disk[i].Name != NULL && wcscmp(disk[i].Name, name) == 0) {
            *value = disk[i].Value;
            return STATUS_SUCCESS;
        }
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

static BOOLEAN DriverStateAbsent(const WCHAR *name)
{
    int i;

    for (i = 0; i < ARRAYSIZE(disk) && (disk[i].Name == NULL || wcscmp(disk[i].Name, name) != 0); i++) ;
    return !fault.Blind && i == ARRAYSIZE(disk);
}

#include "dpm-curve-store.inc"

static BC250_DEVICE device;
#define STATE (&device.Dpm)
static void PauseTrial(void) { CHECK(bc250_dpm_curve_cancel(&STATE->Curve)); }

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

/* A keep that names the trial it keeps, and the keep of a caller that names none (0, an older tool). */
static NTSTATUS KeepAs(ULONG asked)
{
    enum bc250_clock_curve_error error = BC250_CLOCK_CURVE_OK;

    return DpmKeepCurveLocked(STATE, asked, &error);
}

static NTSTATUS Keep(void) { return KeepAs(0); }

static ULONG Reason(void)
{
    ULONG reason = 0;

    return NT_SUCCESS(GuardQuerySetting(DPM_SETTING_CURVE_REASON, &reason)) ? reason : 0;
}

static int Equal(const struct bc250_clock_curve *a, const struct bc250_clock_curve *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

static int Runs(const struct bc250_clock_curve *curve)
{
    return Equal(&STATE->Curve.stored, curve) && Equal(&STATE->Curve.active, curve);
}

/* A start that runs the kept curve under its pending mark, or a start with nothing stored. */
static void Prepare(const struct bc250_clock_curve *old, BOOLEAN stored)
{
    memset(disk, 0, sizeof(disk));
    Start();
    if (stored) {
        Try(old);
        CHECK(NT_SUCCESS(Keep()));
        Start();
    }
    CHECK(Runs(old) && STATE->CurveMark == (stored ? BC250_START_MARK_PENDING : BC250_START_MARK_NONE));
}

static void Break(const struct fault_kind *kind, ULONG write)
{
    memset(&fault, 0, sizeof(fault));
    fault.From = write;
    fault.Until = kind->lasts ? 0xFFFFFFFFul : write;
    fault.Applies = kind->applies;
    fault.Status = kind->status;
}

/* A sleep or a shutdown ends the trial while a KEEP is on its way to the disk. The curve in force is then the one that
 * the state calls stored, whatever the disk answered. */
static void TestAPauseDuringTheStore(const struct bc250_clock_curve *old, const struct bc250_clock_curve *new,
                                     ULONG writes)
{
    unsigned int k;
    ULONG n;

    for (k = 0; k < ARRAYSIZE(faults); k++)
        for (n = 1; n <= writes; n++) {
            Prepare(old, TRUE);
            Try(new);
            Break(&faults[k], n);
            fault.Pause = TRUE;
            (void)Keep();
            CHECK(!STATE->Curve.trial && Equal(&STATE->Curve.active, &STATE->Curve.stored));
            CHECK(STATE->Curve.apply && STATE->Curve.applied != STATE->Curve.serial);
        }
}

/* A KEEP names the trial that it keeps. A person sees one candidate and presses keep; a second writer puts a
 * different candidate on trial before the request reaches the driver, and without the name in the request the keep
 * would store settings that nobody confirmed. The name is compared where the keep happens, under the lock of the
 * state, so no writer can come between the comparison and the store. */
static void TestAKeepNamesItsTrial(const struct bc250_clock_curve *old, const struct bc250_clock_curve *new,
                                   const struct bc250_clock_curve *line)
{
    BC250_ESCAPE_DPM_CURVE d;
    D3DDDI_ESCAPEFLAGS flags;
    ULONG mine;

    /* The trial a person sees, and the one a second writer puts in its place. */
    Prepare(line, FALSE);
    Try(old);
    mine = STATE->Curve.serial;
    CHECK(mine != 0);                               /* a trial always has a name */
    Try(new);
    CHECK(STATE->Curve.serial != mine);
    fault.Count = 0;
    CHECK(KeepAs(mine) == STATUS_RETRY);
    CHECK(fault.Count == 0);                        /* the store did not start: nothing reached the disk */
    CHECK(STATE->Curve.trial && STATE->Curve.keeps == 0);
    Start();
    CHECK(Runs(line));                              /* and the next start runs what it ran before */

    /* The same keep, by the name of the trial that runs now, stores it. */
    Prepare(line, FALSE);
    Try(old);
    Try(new);
    CHECK(NT_SUCCESS(KeepAs(STATE->Curve.serial)));
    Start();
    CHECK(Runs(new));

    /* A caller that names no trial keeps the behaviour it had. */
    Prepare(line, FALSE);
    Try(new);
    CHECK(NT_SUCCESS(KeepAs(0)));
    Start();
    CHECK(Runs(new));

    /* Through the escape: the request carries the name in Serial, and the answer carries the name of the trial that
     * runs, so that the caller can read again and show a person what it would keep now. */
    Prepare(line, FALSE);
    Try(old);
    mine = STATE->Curve.serial;
    Try(new);
    fault.Count = 0;
    /* A write operation of the escape needs a governing start of the board (DpmAdmitCurveLocked). */
    device.Smu.BoardAllowed = TRUE;
    STATE->Created = TRUE;
    STATE->Decision.mode = BC250_DPM_MODE_DPM;
    memset(&d, 0, sizeof(d));
    flags.Value = 0;
    flags.NoAdapterSynchronization = 1;
    d.AbiVersion = BC250_DPM_CURVE_ABI;
    d.Op = BC250_DPM_CURVE_OP_KEEP;
    d.Serial = mine;
    DpmCurveRequest(&device, &d, sizeof(d), TRUE, flags.Value);
    CHECK(d.Status == BC250_ESCAPE_STATUS_REFUSED && d.NtStatus == (ULONG)STATUS_RETRY);
    CHECK(d.Serial == STATE->Curve.serial && d.Serial != mine && fault.Count == 0);
    memset(&d, 0, sizeof(d));
    d.AbiVersion = BC250_DPM_CURVE_ABI;
    d.Op = BC250_DPM_CURVE_OP_KEEP;
    d.Serial = STATE->Curve.serial;
    DpmCurveRequest(&device, &d, sizeof(d), TRUE, flags.Value);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
    Start();
    CHECK(Runs(new));
}

/* The reply names the start that runs now. The gate compares the caller's expectation with the live generation,
 * which a start writes before the governor publishes its first snapshot of that start. A reply built from the
 * snapshot carried the generation of the start before it for as long as the rest of the start took, so a caller
 * that was refused read its own generation back and could not tell that the device had started again. */
static void TestTheReplyNamesTheStartThatRuns(const struct bc250_clock_curve *new,
                                              const struct bc250_clock_curve *line)
{
    BC250_ESCAPE_DPM_CURVE d;
    D3DDDI_ESCAPEFLAGS flags;
    ULONG op;

    flags.Value = 0;
    flags.NoAdapterSynchronization = 1;
    for (op = 0; op <= BC250_DPM_CURVE_OP_RESET; op++) {
        Prepare(line, FALSE);
        Try(new);
        device.Smu.BoardAllowed = TRUE;
        STATE->Created = TRUE;
        STATE->Decision.mode = BC250_DPM_MODE_DPM;
        /* A start has written its own generation and the governor has not published it yet. */
        STATE->Generation = 5;
        STATE->Snap.Generation = 4;
        memset(&d, 0, sizeof(d));
        d.AbiVersion = BC250_DPM_CURVE_ABI;
        d.Op = op;
        d.ExpectedGeneration = 4;                   /* what a caller read during the start before */
        DpmCurveRequest(&device, &d, sizeof(d), TRUE, flags.Value);
        CHECK(d.Generation == 5);                   /* the start that runs, so the caller sees that it changed */
        if (op != BC250_DPM_CURVE_OP_READ)
            CHECK(d.Status == BC250_ESCAPE_STATUS_REFUSED && d.NtStatus == (ULONG)STATUS_RETRY);
        /* The same request with the generation of the start that runs is admitted, and the answer carries it. */
        memset(&d, 0, sizeof(d));
        d.AbiVersion = BC250_DPM_CURVE_ABI;
        d.Op = op;
        d.ExpectedGeneration = 5;
        DpmCurveRequest(&device, &d, sizeof(d), TRUE, flags.Value);
        CHECK(d.Generation == 5);
        CHECK(d.NtStatus != (ULONG)STATUS_RETRY);
    }
    Start();
}

/* A serial is never 0 while a trial runs, also after it wraps: 0 is the answer of a caller that names no trial, so a
 * trial with the name 0 would make every keep of an attentive caller behave like the keep of an older tool. */
static void TestTheSerialNeverWraps(const struct bc250_clock_curve *new, const struct bc250_clock_curve *line)
{
    unsigned int step;

    for (step = 0; step < 4; step++) {
        Prepare(line, FALSE);
        STATE->Curve.serial = 0xFFFFFFFFul - step;
        Try(new);
        CHECK(STATE->Curve.serial != 0);
        CHECK(NT_SUCCESS(KeepAs(STATE->Curve.serial)));
        CHECK(STATE->Curve.serial != 0);
    }
}

/* The registry values belong to the board. The RESET of another adapter in the same machine leaves them alone. */
static void TestTheResetOfAnotherAdapter(const struct bc250_clock_curve *curve, const struct bc250_clock_curve *line)
{
    int allowed;

    for (allowed = 0; allowed < 2; allowed++) {
        BC250_ESCAPE_DPM_CURVE d;
        D3DDDI_ESCAPEFLAGS flags;

        Prepare(curve, TRUE);
        DpmConfirm(&device, "test");
        device.Smu.BoardAllowed = (BOOLEAN)allowed;
        fault.Count = 0;
        memset(&d, 0, sizeof(d));
        flags.Value = 0;
        flags.NoAdapterSynchronization = 1;
        d.AbiVersion = BC250_DPM_CURVE_ABI;
        d.Op = BC250_DPM_CURVE_OP_RESET;
        DpmCurveRequest(&device, &d, sizeof(d), TRUE, flags.Value);
        CHECK(d.Status == (allowed ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED));
        CHECK((fault.Count != 0) == (allowed != 0));
        Start();
        CHECK(Runs(allowed ? line : curve));
    }
}

int main(void)
{
    static const char *const healthy[] = { "never", "before the request", "after the request" };
    enum { CURVES = 4 };
    struct bc250_clock_curve curve[CURVES], line, said;
    unsigned int a, b, i, k, when, blind, cases = 0, before, first = 0;
    ULONG n, writes, asked;

    /* Undervolts of 5, 10, 15 and 20 mV, never under the floor of a level: each mix of two of them is a rising curve. */
    bc250_clock_curve_default(&line);
    for (a = 0; a < CURVES; a++)
        for (i = 0; i < BC250_CURVE_POINTS; i++) {
            const unsigned int floor = bc250_clock_floor_mv_ex(
                bc250_dpm_level_mhz(BC250_CURVE_FIRST_LEVEL + i * BC250_CURVE_STRIDE), 0);
            const unsigned int mv = line.mv[i] - 5u * (a + 1u);

            curve[a].mv[i] = mv > floor ? mv : floor;
        }

    for (a = 0; a <= CURVES; a++)                   /* a == CURVES: nothing is stored */
        for (b = 0; b <= CURVES; b++) {             /* b == CURVES is a RESET */
            const struct bc250_clock_curve *old = a < CURVES ? &curve[a] : &line, *new = b < CURVES ? &curve[b] : &line;

            Prepare(old, a < CURVES);
            if (b < CURVES) Try(new);
            fault.Count = 0;
            CHECK(NT_SUCCESS(b < CURVES ? Keep() : DpmResetCurveLocked(STATE)));
            writes = fault.Count;
            Start();
            CHECK(Runs(new));
            for (k = 0; k < ARRAYSIZE(faults); k++)
                for (n = 1; n <= writes; n++)
                    for (when = 0; when < 2 * ARRAYSIZE(healthy); when++, cases++) {
                        NTSTATUS status;

                        before = failures;
                        blind = when / ARRAYSIZE(healthy);
                        Prepare(old, a < CURVES);
                        if (when % ARRAYSIZE(healthy) == 1) DpmConfirm(&device, "test");         /* no mark is on the disk now */
                        if (b < CURVES) Try(new);
                        Break(&faults[k], n);
                        fault.Blind = (BOOLEAN)blind;
                        asked = reads;
                        status = b < CURVES ? Keep() : DpmResetCurveLocked(STATE);
                        CHECK(reads == asked && Equal(&STATE->Curve.active, new));
                        said = STATE->Curve.stored;
                        if (!NT_SUCCESS(status) && !faults[k].lasts) CHECK(Reason() == DPM_CURVE_REASON_REGISTRY);
                        if (b < CURVES && !NT_SUCCESS(status)) {
                            CHECK(STATE->Curve.trial && !bc250_dpm_curve_tick(&STATE->Curve, 1));
                            CHECK(bc250_dpm_curve_tick(&STATE->Curve, BC250_DPM_CURVE_TRIAL_MS) && Runs(&said));
                        }
                        /* A start that becomes healthy after the request must not bless half a curve. */
                        if (when % ARRAYSIZE(healthy) == 2 && !NT_SUCCESS(faults[k].status)) {
                            memset(&fault, 0, sizeof(fault));
                            DpmConfirm(&device, "test");
                        }
                        Start();
                        CHECK(Runs(old) || Runs(new) || Runs(&line));
                        /* Without an answer about the mark the state names no curve that it is not sure of. */
                        if (!NT_SUCCESS(faults[k].status))
                            CHECK(Runs(NT_SUCCESS(status) ? new : &said) || (blind && Equal(&said, &line)));
                        if (failures != before && first++ < 12)
                            printf("  curve %u to %u, %s, write %lu of %lu, healthy %s%s\n", a, b, faults[k].name, n,
                                   writes, healthy[when % ARRAYSIZE(healthy)], blind ? ", blind" : "");
                    }
        }
    /* A start that drops a dead curve on a disk that fails: the start after it does not run it unasked. */
    for (k = 0; k < ARRAYSIZE(faults); k++)
        for (n = 1; n <= writes + 1; n++, cases++) {
            Prepare(&curve[0], TRUE);
            memset(&device, 0, sizeof(device));
            Break(&faults[k], n);
            DpmConfigureCurve(&device, STATE, TRUE);
            CHECK(Runs(&line));
            memset(&fault, 0, sizeof(fault));
            DpmConfirm(&device, "test");
            Start();
            CHECK(Runs(&line) && STATE->CurveMark == BC250_START_MARK_NONE);
        }
    TestAPauseDuringTheStore(&curve[0], &curve[1], writes);
    TestAKeepNamesItsTrial(&curve[0], &curve[1], &line);
    TestTheReplyNamesTheStartThatRuns(&curve[1], &line);
    TestTheSerialNeverWraps(&curve[1], &line);
    TestTheResetOfAnotherAdapter(&curve[0], &line);
    printf("dpm curve store: %u cases, %u with a failure, %u checks, %u failures\n", cases, first, checks, failures);
    return failures != 0;
}
