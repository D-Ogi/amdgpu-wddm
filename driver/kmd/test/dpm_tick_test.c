/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of one tick of the clock governor. run_dpm_tick.ps1 takes DpmTick and everything it calls out of dpm.c
 * (dpm-tick.inc), so a negative control changes that copy and never the tree. The policies (bc250_dpm.c,
 * bc250_dpm_ss.c) and the clock table (bc250_clock.c) are the real ones; this file models the SMU, the settings
 * store, the board monitor and the fan.
 *
 * The rules under test are the ones that no other test holds, and each one is about an order of side effects or a
 * refusal:
 *   1. A paused tick asks the hardware for nothing and still publishes its telemetry.
 *   2. No raise before the session marker is durable (end_marker.h).
 *   3. A curve that is due reaches the hardware at an unchanged level.
 *   4. The clock goes to the floor and stays there while the system goes down.
 *   5. A read-back that is not the committed point asks for a resync.
 *   6. The governor gives up after BC250_DPM_ERROR_LIMIT failed transitions in a row, and not before.
 *   7. The fan gets the mean busy share of its whole second, not the share of one tick.
 *   8. The CPU limit of the joint power arm reaches the CPU surface in the tick that decides it, under both policies,
 *      and a governor that gave up takes it back.
 *   9. Only a submission of a compute context selects the compute thresholds, for its window, and it does so before the
 *      GPU gets the work. This one also takes WddmSubmitUmd out of wddm.c.
 * And in every tick of every case: no line and no store under a spin lock, and no spin lock left held.
 */
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

typedef LONG NTSTATUS;
typedef ULONG KIRQL;
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)
#pragma warning(disable : 4505)

/* Kernel objects that dpm.h names and the tick never touches. */
typedef struct { int Unused; } KMUTEX;
typedef struct { int Unused; } KEVENT;
typedef ULONG_PTR KSPIN_LOCK;
typedef void* PKTHREAD;
typedef void* PEX_TIMER;
typedef struct { void* Object; void* Registration; } BC250_POWER_NOTIFY;

static ULONGLONG MockNow(void);
#define KeQueryInterruptTime() MockNow()
#define IO_NO_INCREMENT 0

#include "bc250_board_envelope.h"
#include "bc250_clock.h"
#include "bc250kmd_escape.h"
#include "dpm.h"
#include "log_rate.h"
#include "end_marker.h"
#include "dpm-tick-types.inc"       /* BC250_FAN_LOAD and BC250_HWMON_PERIOD_MS, out of the driver's headers */

typedef struct { volatile LONG WideUv, GovernorActive, PassiveClock; } BC250_SMU_OWNER;
typedef struct _BC250_DEVICE {
    BC250_DPM_STATE Dpm;
    BC250_SMU_OWNER Smu;
    struct {
        volatile LONG JointWantMHz, JointAppliedMHz, JointReady, JointBaseMHz, JointSends, JointRefusals;
        KEVENT Wake;
    } Cpu;
} BC250_DEVICE;

/* What WddmSubmitUmd needs of wddm.c. The real submission is replaced: it only says whether the mark was there first. */
typedef struct { int Unused; } BC250_WDDM;
typedef struct { BOOLEAN ComputeContext; } BC250_WDDM_OBJECT;
typedef struct { int Unused; } DXGKARG_SUBMITCOMMANDVIRTUAL;
static BOOLEAN marked_first;
static NTSTATUS WddmSubmitUmdImpl(BC250_DEVICE* Device, BC250_WDDM* Wddm, const BC250_WDDM_OBJECT* Context,
                                  const DXGKARG_SUBMITCOMMANDVIRTUAL* Submit, UINT Node)
{
    (void)Wddm; (void)Context; (void)Submit; (void)Node;
    marked_first = Device->Dpm.ComputeWorkAt == (LONG64)MockNow();
    return STATUS_SUCCESS;
}

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* The two verdicts over the whole run. Start() clears the world below, so they live outside it. */
static int spin_bad;            /* a line or a store under a spin lock */
static int text_lost;           /* a line that Text had no room for, so Saw() could miss it */

/* The world around the tick. Spin counts the spin locks that are held. */
static struct {
    ULONGLONG Now, LogMs;
    ULONG Mhz, Vid;
    LONG TemperatureMc;
    int SetFails, StoreFails, Spin;
    ULONG SetPoints, TempReads, ClockReads, MetricsSamples, HwmonSamples, FanSteps, Lines;
    ULONG LastSetMhz, LastSetMv, LastFanBusy;
    struct { const WCHAR* Name; ULONG Value; int Present; } Disk[8];
    size_t Used;
    char Text[8192];
} m;

static ULONGLONG MockNow(void) { return m.Now; }
static ULONGLONG GuardLogMilliseconds(void) { return m.LogMs; }

static void Note(const char* format, ...)
{
    const size_t room = sizeof(m.Text) - m.Used - 1;    /* one byte stays for the zero after the line feed */
    va_list args;
    int n;

    if (m.Spin) spin_bad = 1;
    va_start(args, format);
    n = vsnprintf(m.Text + m.Used, room, format, args);
    va_end(args);
    if (n < 0 || (size_t)n >= room) {
        text_lost = 1;
        return;
    }
    m.Used += (size_t)n;
    m.Text[m.Used++] = '\n';
    m.Text[m.Used] = 0;
}
#define GuardLog(...) (m.Lines++, Note(__VA_ARGS__))
#define KeAcquireSpinLock(l, irql) ((void)(l), *(irql) = 0, (void)m.Spin++)
#define KeReleaseSpinLock(l, irql) ((void)(l), (void)(irql), (void)m.Spin--)
#define KeSetEvent(e, i, w) ((void)(e), (void)(i), (void)(w))

static int Saw(const char* what) { return strstr(m.Text, what) != NULL; }

static int Find(const WCHAR* name)
{
    int i;

    for (i = 0; i < ARRAYSIZE(m.Disk); i++)
        if (m.Disk[i].Name != NULL && wcscmp(m.Disk[i].Name, name) == 0) return i;
    return -1;
}

static ULONG Stored(const WCHAR* name) { const int i = Find(name); return i < 0 || !m.Disk[i].Present ? ~0u : m.Disk[i].Value; }

static NTSTATUS Write(const WCHAR* name, const ULONG* value)
{
    int i = Find(name);

    if (m.Spin) spin_bad = 1;
    if (m.StoreFails) return STATUS_INSUFFICIENT_RESOURCES;
    if (i < 0)
        for (i = 0; i < ARRAYSIZE(m.Disk) && m.Disk[i].Name != NULL; i++) ;
    if (i >= ARRAYSIZE(m.Disk)) return STATUS_SUCCESS;
    m.Disk[i].Name = name;
    m.Disk[i].Value = value != NULL ? *value : 0;
    m.Disk[i].Present = value != NULL;
    return STATUS_SUCCESS;
}

static NTSTATUS GuardStoreSetting(const WCHAR* Name, ULONG Value) { return Write(Name, &Value); }
static NTSTATUS GuardDeleteSetting(const WCHAR* Name) { return Write(Name, NULL); }

static int ring_busy;
static BOOLEAN GfxSubmitBusy(const BC250_DEVICE* Device) { (void)Device; return ring_busy ? TRUE : FALSE; }

static NTSTATUS SmuReadTemperature(BC250_SMU_OWNER* Owner, LONG* TemperatureMc)
{
    (void)Owner;
    m.TempReads++;
    *TemperatureMc = m.TemperatureMc;
    return STATUS_SUCCESS;
}

static NTSTATUS SmuReadClock(BC250_SMU_OWNER* Owner, ULONG* MHz, ULONG* Vid, LONG* TemperatureMc)
{
    (void)Owner;
    m.ClockReads++;
    *MHz = m.Mhz;
    *Vid = m.Vid;
    *TemperatureMc = m.TemperatureMc;
    return STATUS_SUCCESS;
}

/* One clock transaction. SetFails makes the part answer an error, which is what the give-up rule needs. */
static NTSTATUS SmuSetPoint(BC250_SMU_OWNER* Owner, ULONG MHz, ULONG Mv, struct bc250_clock_report* Report)
{
    (void)Owner;
    m.SetPoints++;
    m.LastSetMhz = MHz;
    m.LastSetMv = Mv;
    memset(Report, 0, sizeof(*Report));
    Report->requested_mhz = MHz;
    Report->requested_mv = Mv;
    Report->initial_mhz = m.Mhz;
    Report->initial_vid = m.Vid;
    Report->observed_mhz = m.Mhz;
    Report->observed_vid = m.Vid;
    Report->temperature_mc = m.TemperatureMc;
    Report->messages_attempted = 3;
    if (m.SetFails) {
        Report->status = BC250_CLOCK_MISMATCH;
        return STATUS_UNSUCCESSFUL;
    }
    m.Mhz = MHz;
    m.Vid = bc250_clock_vid(Mv);
    Report->messages_completed = 3;
    Report->observed_mhz = m.Mhz;
    Report->observed_vid = m.Vid;
    Report->ready = 1;
    return STATUS_SUCCESS;
}

static BC250_DPM_METRICS metrics_table;
static void SmuMetricsSample(BC250_DEVICE* Device) { (void)Device; m.MetricsSamples++; }
static BOOLEAN SmuMetricsFill(BC250_DEVICE* Device, BC250_DPM_METRICS* Out) { (void)Device; *Out = metrics_table; return TRUE; }
static BOOLEAN SmuMetricsFillEx(BC250_DEVICE* Device, BC250_DPM_METRICS* Out, ULONG* C0, BOOLEAN* C0Valid)
{
    (void)Device;
    *Out = metrics_table;
    *C0 = 400;
    *C0Valid = TRUE;
    return TRUE;
}
static void SmuMetricsLogLine(BC250_DEVICE* Device, const char* What) { (void)Device; (void)What; m.Lines++; }
static void HwmonSample(BC250_DEVICE* Device) { (void)Device; m.HwmonSamples++; }
static void HwmonLogLine(BC250_DEVICE* Device, const char* What) { (void)Device; (void)What; m.Lines++; }
static void FanLogLine(BC250_DEVICE* Device, const char* What) { (void)Device; (void)What; m.Lines++; }
static void FanStep(BC250_DEVICE* Device, LONG TctlMc, BOOLEAN TctlValid, const BC250_FAN_LOAD* Load)
{
    (void)Device;
    (void)TctlMc;
    (void)TctlValid;
    m.FanSteps++;
    m.LastFanBusy = Load->BusyPermille;
}

#include "dpm-tick.inc"

static BC250_DEVICE device;
static DPM_TICK tick;
static ULONG busy_permille;     /* the share the hardware sampler reports from now on */

/* A governing start at the lab floor, as DpmStart and DpmThread leave it. */
static void Start(void)
{
    BC250_DPM_STATE* s = &device.Dpm;

    memset(&m, 0, sizeof(m));
    memset(&device, 0, sizeof(device));
    memset(&metrics_table, 0, sizeof(metrics_table));
    ring_busy = 0;
    busy_permille = 0;
    m.Now = 1000000ull;
    m.Mhz = bc250_dpm_level_mhz(BC250_DPM_FLOOR_LEVEL);
    m.Vid = bc250_clock_vid(BC250_CLOCK_FLOOR_MV);
    m.TemperatureMc = 55000;
    bc250_dpm_tune_default(&s->Tune);
    bc250_dpm_curve_init(&s->Curve, NULL);
    bc250_joint_init(&s->Joint);
    s->CurveTrialMs = BC250_DPM_CURVE_TRIAL_MS;
    bc250_dpm_init(&s->Gov, BC250_DPM_TOP_LEVEL);
    s->Gov.level = BC250_DPM_FLOOR_LEVEL;
    bc250_dpm_ss_init(&s->Ss, BC250_DPM_TOP_LEVEL);
    bc250_dpm_ss_sync_config(&s->Ss, &s->Gov);
    s->Decision.mode = BC250_DPM_MODE_DPM;
    s->Decision.requested = BC250_DPM_MODE_DPM;
    s->Decision.max_level = BC250_DPM_TOP_LEVEL;
    s->Decision.max_mhz = bc250_dpm_level_mhz(BC250_DPM_TOP_LEVEL);
    s->Decision.encoded = bc250_dpm_encode(s->Decision.max_mhz);
    memset(&tick, 0, sizeof(tick));
    tick.Begin = tick.Last = m.Now;
    tick.NextVerify = m.Now;
    tick.NextHwmon = m.Now;
    tick.NextLog = m.Now + 10000ull * BC250_DPM_LOG_MS;
    tick.IdleLogMs = BC250_DPM_IDLE_LOG_MS;
}

/* Each tick hands the sampler's counts over and clears them, so the share is written again before every tick. */
static void Busy(ULONG permille) { busy_permille = permille; }

/* One tick of BC250_DPM_TICK_MS. The log text and the call counts are those of this tick alone. */
static void Tick(void)
{
    m.Used = 0;
    m.Text[0] = 0;
    m.SetPoints = m.TempReads = m.ClockReads = m.MetricsSamples = m.HwmonSamples = m.FanSteps = m.Lines = 0;
    m.Now += 10000ull * BC250_DPM_TICK_MS;
    m.LogMs += BC250_DPM_TICK_MS;
    device.Dpm.HwSamples = 40;
    device.Dpm.HwGfxActive = (LONG)(40u * busy_permille / 1000u);
    ring_busy = busy_permille != 0;
    DpmTick(&device, &device.Dpm, &tick);
    CHECK(m.Spin == 0);
}

static void Ticks(unsigned n) { while (n--) Tick(); }

/* Rule 1: out of D0 the tick asks the hardware for nothing, and the telemetry stays readable. */
static void TestPaused(void)
{
    Start();
    Busy(1000);
    Ticks(4);
    InterlockedExchange(&device.Dpm.Paused, 1);
    Tick();
    CHECK(m.TempReads == 0);
    CHECK(m.SetPoints == 0);
    CHECK(m.MetricsSamples == 0);
    CHECK(m.HwmonSamples == 0 && m.FanSteps == 0);
    CHECK(m.ClockReads == 0);
    CHECK(m.Lines == 0);
    CHECK(device.Dpm.Snap.Ticks == tick.Ticks);
    InterlockedExchange(&device.Dpm.Paused, 0);
    Tick();
    CHECK(m.TempReads == 1);
}

/* Rule 2: the marker of a start above the floor is durable before the first raise, or the clock stays at the
 * floor. A refused write says so once and holds the floor for as long as it is refused. */
static void TestSessionMarker(void)
{
    Start();
    m.StoreFails = 1;
    Busy(1000);
    Ticks(200);
    CHECK(m.Mhz == bc250_dpm_level_mhz(BC250_DPM_FLOOR_LEVEL));
    CHECK(device.Dpm.Gov.level == BC250_DPM_FLOOR_LEVEL);
    CHECK(device.Dpm.Session.marked == 0);
    CHECK(Stored(DPM_SETTING_SESSION) == ~0u);
    m.StoreFails = 0;
    Ticks(20);
    CHECK(device.Dpm.Session.marked == 1);
    CHECK(Stored(DPM_SETTING_SESSION) != ~0u);
    CHECK(m.Mhz > bc250_dpm_level_mhz(BC250_DPM_FLOOR_LEVEL));
}

/* Rule 3: a curve the escape set reaches the hardware in the next tick even when the level does not change, and
 * the level it reaches the hardware at is the one the governor holds. The level is the top one: the floor's voltage
 * is the same in both curves, so there the hardware would show nothing. */
static void TestCurveAtTheSameLevel(void)
{
    struct bc250_clock_curve curve;
    unsigned int i;
    ULONG level, mv;

    Start();
    Busy(1000);
    Ticks(400);
    level = device.Dpm.Gov.level;
    mv = m.LastSetMv;
    CHECK(level == BC250_DPM_TOP_LEVEL);
    CHECK(mv == bc250_dpm_curve_level_mv(&device.Dpm.Curve, level));
    bc250_clock_curve_default(&curve);
    for (i = 1; i < BC250_CURVE_POINTS; i++) curve.mv[i] -= 5;   /* the floor level stays at the floor voltage */
    CHECK(bc250_dpm_curve_set_ex(&device.Dpm.Curve, &curve, BC250_DPM_CURVE_TRIAL_MS, 0, NULL) ==
          BC250_CLOCK_CURVE_OK);
    Tick();
    CHECK(device.Dpm.Gov.level == level);
    CHECK(m.SetPoints == 1);
    CHECK(m.LastSetMhz == bc250_dpm_level_mhz(level));
    CHECK(m.LastSetMv == mv - 5);
    CHECK(device.Dpm.Curve.applied == device.Dpm.Curve.serial);
    Tick();
    CHECK(m.SetPoints == 0);            /* one re-apply, not one a tick */
}

/* Rule 4: from the start of a system power transition until S0 the governor holds the floor. */
static void TestSystemDown(void)
{
    Start();
    Busy(1000);
    Ticks(200);
    CHECK(device.Dpm.Gov.level > BC250_DPM_FLOOR_LEVEL);
    InterlockedExchange(&device.Dpm.SystemDown, 1);
    Ticks(200);
    CHECK(device.Dpm.Gov.level == BC250_DPM_FLOOR_LEVEL);
    CHECK(m.Mhz == bc250_dpm_level_mhz(BC250_DPM_FLOOR_LEVEL));
    InterlockedExchange(&device.Dpm.SystemDown, 0);
    Ticks(200);
    CHECK(device.Dpm.Gov.level > BC250_DPM_FLOOR_LEVEL);
}

/* Rule 5: a read-back that is not the point the governor committed asks for a resync, and the next tick reads the
 * hardware back and puts the clock where the table has a point. */
static void TestReadBackMismatch(void)
{
    Start();
    Busy(1000);
    Ticks(200);
    CHECK(device.Dpm.Gov.level > BC250_DPM_FLOOR_LEVEL);
    m.Vid += 4;                         /* somebody else moved the rail */
    tick.NextVerify = m.Now;
    Tick();
    CHECK(Saw("is not the committed"));
    CHECK(InterlockedCompareExchange(&device.Dpm.Resync, 0, 0) == 1);
    Tick();
    CHECK(InterlockedCompareExchange(&device.Dpm.Resync, 0, 0) == 0);
    CHECK(tick.Resyncs == 1);
}

/* Rule 6: the governor gives up after BC250_DPM_ERROR_LIMIT failed transitions in a row, not before, and the next
 * start finds the fixed clock on the disk with the record of who wrote it. */
static void TestGiveUp(void)
{
    const ULONG marks = BC250_DPM_FLAG_PENDING | BC250_DPM_FLAG_CONFIRMED;
    unsigned fails = 0, asked = 0, i;

    Start();
    device.Dpm.Mark = BC250_START_MARK_CONFIRMED;       /* a healthy start confirmed the request earlier */
    Busy(1000);
    Ticks(20);                          /* the session marker is durable, so a raise is admitted */
    CHECK((device.Dpm.Snap.Flags & marks) == BC250_DPM_FLAG_CONFIRMED);
    m.SetFails = 1;
    Busy(0);                            /* the governor now wants to come down, and every transition fails */
    for (i = 0; i < 400 && !device.Dpm.GaveUp; i++) {
        Tick();
        if (Saw("FAILED 0x")) fails++;
        if (!device.Dpm.GaveUp) CHECK(fails < BC250_DPM_ERROR_LIMIT);
    }
    CHECK(device.Dpm.GaveUp);
    CHECK(fails == BC250_DPM_ERROR_LIMIT);
    CHECK(Stored(DPM_SETTING_MODE) == BC250_DPM_MODE_FIXED);
    CHECK(Stored(DPM_SETTING_CLOSED) == BC250_DPM_REASON_SMU_ERROR);
    CHECK(device.Dpm.Session.marked == 0);
    /* The part answers again. The clock is still where the last transition failed, above the floor, so a governor that
     * went on would come down without a load and go up again with one. */
    CHECK(m.Mhz > bc250_dpm_level_mhz(BC250_DPM_FLOOR_LEVEL));
    m.SetFails = 0;
    for (i = 0; i < 800; i++) {
        Busy(i < 400 ? 0 : 1000);
        Tick();
        asked += m.SetPoints;
    }
    CHECK(asked == 0);                  /* a governor that gave up asks for nothing more */
    CHECK((device.Dpm.Snap.Flags & marks) == 0);    /* the fallback deleted the confirmation, so no reply names it */
}

/* A start that cannot read its settings: the floor, and no mark of the request in the reply. The mark of the curve
 * stays, because a healthy start must remove it from the disk: this curve did not run. */
static void TestRefusedStart(void)
{
    BC250_DPM_STATE* s = &device.Dpm;

    Start();
    s->Mark = s->CurveMark = BC250_START_MARK_PENDING;
    s->Gov.level = BC250_DPM_TOP_LEVEL;
    s->SsOn = s->JointOn = s->WideUv = TRUE;
    device.Smu.WideUv = device.Smu.PassiveClock = 1;
    DpmRefuseStart(&device, s);
    CHECK(s->Decision.mode == BC250_DPM_MODE_FIXED && s->Decision.reason == BC250_DPM_REASON_REGISTRY);
    CHECK(s->Gov.level == BC250_DPM_FLOOR_LEVEL && s->Snap.Mode == BC250_DPM_MODE_FIXED);
    CHECK(!s->SsOn && !s->JointOn && !s->WideUv && device.Smu.WideUv == 0 && device.Smu.PassiveClock == 0);
    CHECK(s->Mark == BC250_START_MARK_NONE && s->CurveMark == BC250_START_MARK_PENDING);
    CHECK((s->Snap.Flags & (BC250_DPM_FLAG_PENDING | BC250_DPM_FLAG_CONFIRMED)) == 0);
}

/* Rule 7: the fan control reads the mean busy share of its whole second, not the share of the last tick. */
static void TestFanWindow(void)
{
    unsigned i;

    Start();
    Busy(0);
    Ticks(45);                          /* past one board-monitor period, so the next window starts empty */
    for (i = 0; i < 80; i++) {
        Busy(i % 2 ? 1000 : 0);
        Tick();
        if (m.FanSteps) break;
    }
    CHECK(m.FanSteps == 1);
    CHECK(m.LastFanBusy > 400 && m.LastFanBusy < 600);
}

/* Rule 8, for one policy: a hot and fully loaded GPU takes CPU clock away, the limit is what cpu.c reads in the same
 * tick, and both ways out of it leave no limit behind. */
static void TestJointArm(BOOLEAN StateSpace)
{
    const ULONG base = 3500;
    unsigned i, caps = 0;

    Start();
    device.Dpm.SsOn = StateSpace;
    device.Dpm.JointOn = TRUE;
    device.Cpu.JointReady = 1;
    device.Cpu.JointBaseMHz = (LONG)base;
    Busy(1000);
    Ticks(200);
    CHECK(device.Dpm.Gov.level > BC250_DPM_FLOOR_LEVEL);
    CHECK(device.Cpu.JointWantMHz == 0);
    /* Which policy decides: only the state-space one moves the state in Ss. */
    CHECK((device.Dpm.Ss.gpu_busy_slow != 0) == (StateSpace != FALSE));
    CHECK((device.Dpm.Snap.SsOn != FALSE) == (StateSpace != FALSE));
    m.TemperatureMc = BC250_DPM_HOT_MC + 1000;
    for (i = 0; i < 400; i++) {
        Tick();
        CHECK((ULONG)device.Cpu.JointWantMHz == device.Dpm.Joint.cap_mhz);
        if (device.Dpm.Joint.cap_mhz != 0) caps++;
    }
    CHECK(caps != 0);
    CHECK(device.Cpu.JointWantMHz >= BC250_JOINT_MIN_MHZ && (ULONG)device.Cpu.JointWantMHz < base);
    CHECK(device.Dpm.Joint.engages == 1);
    CHECK(device.Dpm.Snap.JointWantMHz == device.Dpm.Joint.cap_mhz);
    /* The GPU is free and cool: the whole limit goes. */
    m.TemperatureMc = 55000;
    Busy(0);
    Ticks(800);
    CHECK(device.Cpu.JointWantMHz == 0);
    CHECK(device.Dpm.Joint.releases == 1);
    /* The limit is there again, and the governor gives up: nobody would ever take it back. */
    Busy(1000);
    m.TemperatureMc = BC250_DPM_HOT_MC + 1000;
    Ticks(400);
    CHECK(device.Cpu.JointWantMHz != 0);
    device.Dpm.GaveUp = TRUE;
    Tick();
    CHECK(device.Cpu.JointWantMHz == 0);
}

/* Rule 9, for one policy: the compute thresholds follow the work of a compute context and not its life. The share of
 * 550 permille is under the raise threshold of graphics and over the one of compute, so the clock shows the set. */
static BOOLEAN Submit(BOOLEAN Compute)
{
    const BC250_WDDM_OBJECT context = { Compute };
    const DXGKARG_SUBMITCOMMANDVIRTUAL submit = { 0 };

    CHECK(WddmSubmitUmd(&device, NULL, &context, &submit, 0) == STATUS_SUCCESS);
    return marked_first;
}

static void TestComputeWork(BOOLEAN StateSpace)
{
    BC250_DPM_STATE* s = &device.Dpm;
    const unsigned window = BC250_DPM_COMPUTE_WORK_MS / BC250_DPM_TICK_MS;
    unsigned i;

    Start();
    s->SsOn = StateSpace;
    Busy(550);
    Ticks(200);
    CHECK(s->Gov.level == BC250_DPM_FLOOR_LEVEL && !s->Gov.compute_set);
    /* An open context without a submission changes nothing, and the submissions of a game beside it do not either. */
    DpmComputeContextAdd(&device, 1);
    for (i = 0; i < 200; i++) {
        CHECK(!Submit(FALSE));
        Tick();
        CHECK(s->Gov.level == BC250_DPM_FLOOR_LEVEL && !s->Gov.compute_set);
    }
    /* Its first submission does, in the next tick. */
    CHECK(Submit(TRUE));
    Tick();
    CHECK(s->Gov.compute_set && s->Gov.level > BC250_DPM_FLOOR_LEVEL);
    /* A client that needs most of the window for its next work keeps the set. */
    for (i = 0; i < 10 * window; i++) {
        if (i % (window - 1) == 0) CHECK(Submit(TRUE));
        Tick();
        CHECK(s->Gov.compute_set);
    }
    /* The last submission counts for the whole window and not for one tick more. */
    CHECK(Submit(TRUE));
    for (i = 0; i < window; i++) {
        Tick();
        CHECK(s->Gov.compute_set);
    }
    Tick();
    CHECK(!s->Gov.compute_set);
    CHECK(Saw("compute set off, contexts 1"));
    CHECK(s->Snap.ComputeContexts == 1);
    Ticks(800);
    CHECK(s->Gov.level == BC250_DPM_FLOOR_LEVEL);
    /* A submission that arrives after the tick read its time is new work, not work of an unknown age. */
    s->ComputeWorkAt = (LONG64)m.Now + 10000ll * (BC250_DPM_TICK_MS + 1);
    Tick();
    CHECK(s->Gov.compute_set);
    /* The last context closes: its work is gone with it, also for a context that opens at once and does nothing. */
    CHECK(Submit(TRUE));
    DpmComputeContextAdd(&device, -1);
    Tick();
    CHECK(!s->Gov.compute_set);
    CHECK(Submit(TRUE));
    DpmComputeContextAdd(&device, 1);
    DpmComputeContextAdd(&device, -1);
    DpmComputeContextAdd(&device, 1);
    Tick();
    CHECK(!s->Gov.compute_set);
    /* One count too many is said and clamped. */
    DpmComputeContextAdd(&device, -2);
    CHECK(Saw("went under zero (delta -2)") && s->ComputeContexts == 0);
}

int main(void)
{
    TestPaused();
    TestSessionMarker();
    TestCurveAtTheSameLevel();
    TestSystemDown();
    TestReadBackMismatch();
    TestGiveUp();
    TestRefusedStart();
    TestFanWindow();
    TestJointArm(FALSE);
    TestJointArm(TRUE);
    TestComputeWork(FALSE);
    TestComputeWork(TRUE);
    CHECK(!spin_bad);
    CHECK(!text_lost);
    printf("dpm_tick_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
