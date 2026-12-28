/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Compiles the actual miniport binding of the fan control (driver/kmd/fan.c) and the reader it reads its inputs from
 * (driver/kmd/hwmon.c) on the host, replacing only the Windows kernel primitives, and drives both against the EC
 * model of hwmon_ec_mock.h with the M803 engine. What is under test here is the part the pure-shim test
 * (fan_test.c) cannot reach: the gate, the step's inputs, each exit path as the miniport calls it (device stop and
 * remove, out of D0, unload, the watchdog, the bugcheck callback, DxgkDdiResetDevice), the escape and the stored
 * choice.
 *
 * The fan rule is checked after every exit path: the chip is back at the board's own values, the mode
 * bit of fan 1 clear and the duty target at the value the board had.
 */
#define WIN32_NO_STATUS
#include "fan_native_mock.h"
#include "hwmon-fan.inc"
#include "fan-native.inc"

static BC250_DEVICE device;
static DEVICE_OBJECT native_pdo = {1};

#define SECOND (1000ull * 10000ull)
#define TARGET1 BC250_HWMON_REG_DUTY_WRITE(BC250_FAN_CHANNEL)

/* ---- the wire ------------------------------------------------------------------------------------------ */

/* The control app (KmdReply.ParseFan, checked by its FanTests.cs) reads this reply by byte offset: every offset is pinned. */
C_ASSERT(sizeof(BC250_ESCAPE_FAN) == 272);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Magic) == 0);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Command) == 4);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Status) == 8);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Version) == 12);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, NtStatus) == 16);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, AbiVersion) == 20);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Op) == 24);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Flags) == 28);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Mode) == 32);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, State) == 36);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Reason) == 40);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, DoubtReason) == 44);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Profile) == 48);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Points) == 52);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, CurveC) == 56);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, CurvePct) == 88);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, FixedPct) == 120);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, LeaseMs) == 124);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Store) == 128);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, TargetPct) == 132);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, AppliedPct) == 136);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, WrittenRaw) == 140);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, ReadbackRaw) == 144);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, GuardMc) == 148);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Rpm) == 152);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Channel) == 156);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, SavedMode) == 160);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, SavedTarget) == 164);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Error) == 168);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, StoredMode) == 172);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, StoredProfile) == 176);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Gate) == 180);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Takeovers) == 184);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Handbacks) == 192);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Writes) == 200);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Failures) == 208);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Emergencies) == 216);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Doubts) == 224);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, LeaseExpiries) == 232);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, WatchdogFires) == 240);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Generation) == 248);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, ExpectedGeneration) == 256);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_FAN, Reserved) == 264);

/* ---- helpers ------------------------------------------------------------------------------------------- */

static void Fresh(int enable)
{
    NativeClearSettings();
    memset(&native_fault, 0, sizeof(native_fault));
    ec_unit_a_m803(&native_ec);
    native_ec.data_admitted = 1;
    /* The EC's own reading of the die, 70.0 C, so that it agrees with the Tctl the steps below hand in. */
    ec_put16(&native_ec, BC250_HWMON_REG_MON(EC_MOCK_APU_CHANNEL), 0x4600u);
    native_ports_outside = 0;
    native_stalls = 0;
    native_lines = 0;
    native_rundown = 1;
    native_rundown_held = 0;
    native_delays = 0;
    native_base = BC250_HWMON_BASE_DEFAULT;
    native_time = 10ull * SECOND;
    native_irql = NATIVE_IRQL_PASSIVE;
    native_stall_max_us = 0;
    native_stall_dispatch_us = 0;
    native_stall_dispatch_max_us = 0;
    native_work_allocations = native_work_queued = native_work_runs = 0;
    native_work_refused = 0;
    memset(&native_work_item, 0, sizeof(native_work_item));
    memset(&device, 0, sizeof(device));
    device.StartHealth.Generation = 7;
    device.PhysicalDeviceObject = &native_pdo;      /* what FanStart allocates the work item against */
    HwmonInitialize(&device.Hwmon);
    device.Hwmon.BoardAllowed = TRUE; // Fixture represents the qualified BC-250.
    native_port_lock = &device.Hwmon.PortLock;
    FanDriverInit();
    FanInitialize(&device);
    native_busy = &device.Fan.Busy;
    NativeSetSetting(L"EnableHwmon", 1);
    /* The state store resolves the catalog default before this binding reads it. */
    NativeSetSetting(L"FanLoadBoost", 1);
    NativeSetSetting(L"FanRiseConfirm", 0);
    if (enable >= 0) NativeSetSetting(L"EnableFanControl", (ULONG)enable);
}

static void Start(void)
{
    HwmonStart(&device);
    FanStart(&device);
}

/* One governor second: the reader's sample, then the fan step on this Tctl. No load feed, so the duty is the
 * temperature curve's alone (rule 10 engages on the feed only). */
static void Second(LONG tctl)
{
    native_time += SECOND;
    HwmonSample(&device);
    FanStep(&device, tctl, TRUE, NULL);
}

/* One governor second with the load feed the governor hands over (dpm.c): the busy share of the whole second,
 * the clock, and the socket power of the metrics table. */
static void SecondLoad(LONG tctl, ULONG permille, ULONG mhz, ULONG mw)
{
    BC250_FAN_LOAD load;

    RtlZeroMemory(&load, sizeof(load));
    load.Valid = TRUE;
    load.BusyPermille = permille;
    load.Mhz = mhz;
    load.SocketMw = mw;
    load.PowerValid = TRUE;
    native_time += SECOND;
    HwmonSample(&device);
    FanStep(&device, tctl, TRUE, &load);
}

static int Held(void) { return (ec_peek8(&native_ec, BC250_HWMON_REG_MODE) & (1u << BC250_FAN_CHANNEL)) != 0u; }

static int AtRest(void)
{
    return ec_peek8(&native_ec, BC250_HWMON_REG_MODE) == BC250_HWMON_MODE_REST &&
           ec_peek8(&native_ec, TARGET1) == BC250_HWMON_TARGET_REST &&
           (ec_peek8(&native_ec, BC250_HWMON_REG_ENGINE) & BC250_HWMON_ENGINE_LOCK) != 0u;
}

/* Every data-port write went to one of the three admitted registers, inside a phase, through the latch. */
static int CleanWrites(int lockless)
{
    unsigned int i;

    for (i = 0; i < native_ec.logged; i++)
        if (!bc250_hwmon_write_allowed(native_ec.log[i].reg)) return 0;
    return native_ec.writes_other == 0 && native_ec.sequence_errors == 0 && native_ports_outside == 0 &&
           native_ec.protocol_errors == 0 && (lockless || native_ec.outside_hold == 0);
}

static void Ask(BC250_ESCAPE_FAN *f, ULONG op, BOOLEAN admin)
{
    D3DDDI_ESCAPEFLAGS flags = {0};

    flags.NoAdapterSynchronization = 1;
    f->Magic = BC250_ESCAPE_MAGIC;
    f->Command = BC250_ESCAPE_RUN_FAN;
    f->AbiVersion = BC250_FAN_ABI;
    f->Op = op;
    if (op != BC250_FAN_OP_READ && f->ExpectedGeneration == 0) f->ExpectedGeneration = device.StartHealth.Generation;
    FanRequest(&device, f, admin, flags.Value);
}

static void Read(BC250_ESCAPE_FAN *f)
{
    memset(f, 0, sizeof(*f));
    Ask(f, BC250_FAN_OP_READ, FALSE);
}

/* ---- the gate ------------------------------------------------------------------------------------------ */

static void gate(void)
{
    BC250_ESCAPE_FAN f;
    unsigned int i;

    /* Absent is on: the INF writes 1, and a machine without the value runs the control as well. */
    Fresh(-1);
    Start();
    CHECK(device.Fan.Enabled && device.Fan.Gate == BC250_FAN_GATE_OK);
    CHECK(device.Fan.Timer.Armed && device.Fan.BugCheck.Registered);
    Read(&f);
    CHECK(f.Status == BC250_ESCAPE_STATUS_DONE && f.Version == BC250_KMD_VERSION && f.Generation == 7u);
    CHECK((f.Flags & BC250_FAN_FLAG_ENABLED) && !(f.Flags & BC250_FAN_FLAG_CONTROLLING));
    CHECK(f.Mode == BC250_FAN_MODE_CURVE && f.Profile == BC250_FAN_PROFILE_STANDARD && f.Points == 5u);
    CHECK(f.CurveC[0] == 40u && f.CurvePct[0] == 50u && f.CurveC[4] == 80u && f.CurvePct[4] == 100u);
    CHECK(f.Channel == BC250_FAN_CHANNEL && f.State == BC250_FAN_STATE_BOARD);
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* EnableFanControl 0: not one data-port write, at any temperature, and the escape says why. */
    Fresh(0);
    Start();
    CHECK(!device.Fan.Enabled && device.Fan.Gate == BC250_FAN_GATE_SETTING);
    CHECK(!device.Fan.Timer.Armed && !device.Fan.BugCheck.Registered);
    for (i = 0; i < 10u; i++) Second(88000);
    CHECK(native_ec.writes_data == 0u && native_ec.logged == 0u && AtRest());
    Read(&f);
    CHECK((f.Flags & BC250_FAN_FLAG_GATED) && f.Gate == BC250_FAN_GATE_SETTING && f.State == BC250_FAN_STATE_OFF);
    memset(&f, 0, sizeof(f));
    f.FixedPct = 60;
    f.LeaseMs = 30000;
    Ask(&f, BC250_FAN_OP_FIXED, TRUE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_REFUSED && f.NtStatus == (ULONG)STATUS_INVALID_DEVICE_STATE);
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* No reader, no control. */
    Fresh(1);
    NativeSetSetting(L"EnableHwmon", 0);
    Start();
    CHECK(!device.Fan.Enabled && device.Fan.Gate == BC250_FAN_GATE_READER);
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* A chip that is not unit A's and not pinned: the driver does not guess. Pinned, it drives it. */
    Fresh(1);
    ec_put16(&native_ec, BC250_HWMON_REG_CUSTOMER, 0x0E2Cu);
    Start();
    CHECK(!device.Fan.Enabled && device.Fan.Gate == BC250_FAN_GATE_CHIP);
    for (i = 0; i < 5u; i++) Second(70000);
    CHECK(native_ec.writes_data == 0u);
    FanStop(&device, BC250_FAN_REASON_STOP);
    Fresh(1);
    ec_put16(&native_ec, BC250_HWMON_REG_CUSTOMER, 0x0E2Cu);
    NativeSetSetting(L"HwmonExpectId", 0x0E2Cu);
    Start();
    CHECK(device.Fan.Enabled);
    FanStop(&device, BC250_FAN_REASON_STOP);
}

/* ---- the take and every exit path --------------------------------------------------------------------- */

static void TakeAt70(void)
{
    Fresh(1);
    Start();
    Second(70000);
    CHECK(Held() && ec_peek8(&native_ec, TARGET1) == bc250_fan_pct_to_raw(85));
    CHECK(device.Fan.Ctl.controlling && device.Fan.Ctl.restore.valid);
    CHECK(device.Fan.Ctl.restore.mode == BC250_HWMON_MODE_REST &&
          device.Fan.Ctl.restore.target == BC250_HWMON_TARGET_REST);
}

/* The watchdog's timer DPC, in the context the kernel runs it in: DISPATCH_LEVEL. Everything the DPC stalls is
 * recorded against that context (fan_native_mock.h), which is what the 100-microsecond rule is about. */
static void FireWatchdog(void)
{
    native_irql = NATIVE_IRQL_DISPATCH;
    device.Fan.Dpc.Routine(&device.Fan.Dpc, device.Fan.Dpc.Context, NULL, NULL);
    native_irql = NATIVE_IRQL_PASSIVE;
}

/* The engine closes a phase the blind restore left open at its next status polls. */
static void SettleEngine(void)
{
    unsigned int i;

    for (i = 0; i < 8u; i++) (void)ec_live(&native_ec, BC250_HWMON_REG_ENGINE);
}

static void exit_paths(void)
{
    BC250_ESCAPE_FAN f;
    unsigned int i;

    /* The step: the take, then the fan follows, and the escape shows it. */
    TakeAt70();
    Second(70000);
    Second(70000);
    Read(&f);
    CHECK((f.Flags & BC250_FAN_FLAG_CONTROLLING) && (f.Flags & BC250_FAN_FLAG_RESTORE_SAVED));
    CHECK(f.State == BC250_FAN_STATE_CURVE && f.AppliedPct == 85u && f.WrittenRaw == bc250_fan_pct_to_raw(85));
    CHECK(f.ReadbackRaw == f.WrittenRaw && f.Rpm == f.WrittenRaw * 1720u / 255u && f.GuardMc == 70000);
    CHECK(f.SavedMode == BC250_HWMON_MODE_REST && f.SavedTarget == BC250_HWMON_TARGET_REST && f.Takeovers == 1u);
    FanLogLine(&device, "telemetry");       /* the mock holds every line to the ring's 160 bytes */
    CHECK(CleanWrites(0));

    /* Device stop: the fan back, the watchdog and the callback gone, and a second stop does nothing. */
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(AtRest() && !device.Fan.Ctl.controlling && device.Fan.Ctl.reason == BC250_FAN_REASON_STOP);
    CHECK(!device.Fan.Timer.Armed && !device.Fan.BugCheck.Registered && !device.Fan.Configured);
    native_ec.logged = 0;
    FanStop(&device, BC250_FAN_REASON_STOP);
    FanDriverUnload();
    CHECK(native_ec.logged == 0u && CleanWrites(0));

    /* Out of D0: back to the board, PAUSED, no step while paused; at D0 the next step takes it again. */
    TakeAt70();
    FanPause(&device);
    CHECK(AtRest() && device.Fan.Ctl.reason == BC250_FAN_REASON_POWER);
    Read(&f);
    CHECK((f.Flags & BC250_FAN_FLAG_PAUSED) && !(f.Flags & BC250_FAN_FLAG_CONTROLLING));
    native_ec.logged = 0;
    Second(80000);
    CHECK(native_ec.logged == 0u && AtRest());
    FanResume(&device);
    Second(70000);
    CHECK(Held() && device.Fan.Ctl.takeovers == 2u);
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(AtRest() && CleanWrites(0));

    /* A lease does not survive the transition. */
    TakeAt70();
    memset(&f, 0, sizeof(f));
    f.FixedPct = 60;
    f.LeaseMs = 60000;
    Ask(&f, BC250_FAN_OP_FIXED, TRUE);
    Second(70000);
    CHECK(device.Fan.Ctl.mode == BC250_FAN_MODE_FIXED);
    FanPause(&device);
    FanResume(&device);
    Second(70000);
    CHECK(device.Fan.Ctl.mode == BC250_FAN_MODE_BOARD && AtRest());
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* The display-only branch stops the governor and the fan with it. */
    TakeAt70();
    FanStop(&device, BC250_FAN_REASON_POWER);
    CHECK(AtRest() && device.Fan.Ctl.reason == BC250_FAN_REASON_POWER);

    /* Unload with a device no stop reached. */
    TakeAt70();
    FanDriverUnload();
    CHECK(AtRest() && device.Fan.Ctl.reason == BC250_FAN_REASON_UNLOAD && !device.Fan.Configured);
    CHECK(!device.Fan.BugCheck.Registered && CleanWrites(0));

    /* The watchdog: quiet for 2 s, nothing; for 3 s, the fan goes back. The handback itself is not the DPC's own
     * work any more (audit finding F1): the DPC keeps the hold, queues the work item and returns, and the item
     * gives the fan back at PASSIVE_LEVEL. The next live step takes it again. */
    TakeAt70();
    CHECK(native_work_allocations == 1u && device.Fan.Worker != NULL);
    native_time += 2ull * SECOND;
    FireWatchdog();
    CHECK(Held() && device.Fan.WatchdogFires == 0u && native_work_queued == 0u);
    native_time += 1ull * SECOND;
    FireWatchdog();
    /* Inside the DPC: the fan is still the driver's, the controller is still held, nothing was stalled at
     * DISPATCH_LEVEL, and the work item is waiting. */
    CHECK(Held() && device.Fan.WatchdogFires == 1u && native_work_queued == 1u);
    CHECK(device.Fan.Busy == 1 && device.Fan.WorkerQueued == 1);
    CHECK(native_stall_dispatch_us == 0u && native_stall_dispatch_max_us == 0u);
    CHECK(NativeRunWorkItems() == 1 && native_work_runs == 1u);
    CHECK(AtRest() && device.Fan.Ctl.reason == BC250_FAN_REASON_WATCHDOG && device.Fan.WatchdogFires == 1u);
    CHECK(device.Fan.Busy == 0 && device.Fan.WorkerQueued == 0);
    /* The handshake did stall, and every one of those microseconds was spent at PASSIVE_LEVEL. */
    CHECK(native_stall_max_us >= BC250_FAN_POLL_US && native_stall_dispatch_us == 0u);
    Read(&f);
    CHECK(f.WatchdogFires == 1u && f.Reason == BC250_FAN_REASON_WATCHDOG);
    native_time += 5ull * SECOND;
    FireWatchdog();
    CHECK(device.Fan.WatchdogFires == 1u && native_work_queued == 1u);  /* nothing held, nothing to queue */
    Second(70000);
    CHECK(Held());
    CHECK(CleanWrites(0));
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(native_work_item.Freed && device.Fan.Worker == NULL);

    /* The same watchdog with no work item for this device object: the bounded blind restore runs instead, in the
     * DPC, and its stalls stay inside the 100 microseconds the contract allows there. */
    Fresh(1);
    native_work_refused = 1;
    Start();
    CHECK(device.Fan.Worker == NULL && native_log_has("blind: NO WORK ITEM"));
    Second(70000);
    CHECK(Held() && device.Fan.Ctl.controlling);
    native_time += 3ull * SECOND;
    FireWatchdog();
    SettleEngine();
    CHECK(AtRest() && device.Fan.WatchdogFires == 1u && native_work_queued == 0u);
    CHECK(native_log_has("no work item"));
    CHECK(native_stall_dispatch_max_us <= 100u);        /* the contract's ceiling for one stall in a DPC */
    CHECK(native_stall_dispatch_us <= BC250_FAN_BLIND_POLL_US * BC250_FAN_BLIND_POLL_MAX);
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* A stop while the item is still queued: the stop waits for it, the fan is the board's, and the item is
     * freed after it has run and not while the system still owns it. */
    TakeAt70();
    native_time += 3ull * SECOND;
    FireWatchdog();
    CHECK(native_work_queued == 1u && native_work_runs == 0u && device.Fan.Busy == 1);
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(native_work_runs == 1u && AtRest() && native_work_item.Freed && !native_work_item.Queued);
    CHECK(native_stall_dispatch_us == 0u);

    /* The watchdog against a step that never lets go of the controller: nothing for 6 s, then the blind restore,
     * once, without the lock and without the hold. */
    TakeAt70();
    device.Fan.Busy = 1;
    native_time += 4ull * SECOND;
    FireWatchdog();
    CHECK(Held() && device.Fan.WatchdogFires == 0u);
    native_time += 2ull * SECOND;
    FireWatchdog();
    SettleEngine();
    CHECK(AtRest() && device.Fan.BlindDone && device.Fan.WatchdogFires == 1u);
    /* The blind restore is the one chip access this DPC may make: 100-microsecond stalls, 2 ms at the most. */
    CHECK(native_stall_dispatch_max_us <= 100u);
    CHECK(native_stall_dispatch_us <= BC250_FAN_BLIND_POLL_US * BC250_FAN_BLIND_POLL_MAX);
    native_ec.logged = 0;
    FireWatchdog();
    CHECK(native_ec.logged == 0u && device.Fan.WatchdogFires == 1u);
    device.Fan.Busy = 0;
    CHECK(CleanWrites(1));
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* The bugcheck callback, as the kernel calls it: the buffer and the length it was registered with. */
    TakeAt70();
    native_ec.logged = 0;
    {
        int holds = native_ec.holds;

        device.Fan.BugCheck.Routine(device.Fan.BugCheck.Buffer, device.Fan.BugCheck.Length);
        CHECK(native_ec.holds == holds);        /* no lock taken */
    }
    SettleEngine();
    CHECK(AtRest() && device.Fan.Ctl.reason == BC250_FAN_REASON_BUGCHECK && !device.Fan.Ctl.controlling);
    CHECK(native_ec.logged == 4u && native_ec.log[1].reg == TARGET1 && native_ec.log[2].reg == BC250_HWMON_REG_MODE);
    CHECK(CleanWrites(1));
    /* A wrong length is not our record: nothing. */
    device.Fan.Ctl.controlling = 1;
    native_ec.logged = 0;
    device.Fan.BugCheck.Routine(device.Fan.BugCheck.Buffer, device.Fan.BugCheck.Length - 1u);
    CHECK(native_ec.logged == 0u);
    device.Fan.Ctl.controlling = 0;
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* DxgkDdiResetDevice: the same blind restore. */
    TakeAt70();
    FanResetDevice(&device);
    SettleEngine();
    CHECK(AtRest() && device.Fan.Ctl.reason == BC250_FAN_REASON_BUGCHECK);
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* The step's doubt: the reader goes offline under the control. Full speed, then the board. */
    TakeAt70();
    device.Hwmon.Online = FALSE;
    for (i = 0; i < 4u; i++) {
        native_time += SECOND;
        FanStep(&device, 70000, TRUE, NULL);
        CHECK(Held() && ec_peek8(&native_ec, TARGET1) == 255u);
    }
    native_time += SECOND;
    FanStep(&device, 70000, TRUE, NULL);
    CHECK(AtRest() && device.Fan.Ctl.reason == BC250_FAN_REASON_READER);
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* The emergency through the miniport: Tctl 87 C and the EC agreeing. */
    TakeAt70();
    ec_put16(&native_ec, BC250_HWMON_REG_MON(EC_MOCK_APU_CHANNEL), 0x5700u);     /* 87.0 C */
    Second(87000);
    CHECK(Held() && ec_peek8(&native_ec, TARGET1) == 255u);
    Read(&f);
    CHECK((f.Flags & BC250_FAN_FLAG_EMERGENCY) && f.State == BC250_FAN_STATE_EMERGENCY && f.Emergencies == 1u);
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(AtRest() && CleanWrites(0));
}

/* ---- the escape and the stored choice ------------------------------------------------------------------ */

static void escape(void)
{
    BC250_ESCAPE_FAN f;
    D3DDDI_ESCAPEFLAGS flags = {0};
    unsigned int i;
    ULONG value = 0;

    TakeAt70();

    /* Refusals: no administrator, a stale generation, the wrong flags, a reserved word, an unknown operation. */
    memset(&f, 0, sizeof(f));
    f.FixedPct = 40;
    f.LeaseMs = 5000;
    Ask(&f, BC250_FAN_OP_FIXED, FALSE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_NOT_ADMIN && f.NtStatus == (ULONG)STATUS_ACCESS_DENIED);
    memset(&f, 0, sizeof(f));
    f.FixedPct = 40;
    f.LeaseMs = 5000;
    f.ExpectedGeneration = 6;
    Ask(&f, BC250_FAN_OP_FIXED, TRUE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_REFUSED && f.NtStatus == (ULONG)STATUS_RETRY);
    memset(&f, 0, sizeof(f));
    f.Magic = BC250_ESCAPE_MAGIC;
    f.Command = BC250_ESCAPE_RUN_FAN;
    f.AbiVersion = BC250_FAN_ABI;
    flags.HardwareAccess = 1;
    FanRequest(&device, &f, TRUE, flags.Value);
    CHECK(f.Status == BC250_ESCAPE_STATUS_REFUSED && f.NtStatus == (ULONG)STATUS_INVALID_PARAMETER);
    memset(&f, 0, sizeof(f));
    f.Reserved[1] = 1;
    Ask(&f, BC250_FAN_OP_READ, FALSE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_REFUSED);
    memset(&f, 0, sizeof(f));
    Ask(&f, BC250_FAN_OP_RENEW + 1u, TRUE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_REFUSED);
    native_rundown = 0;
    Read(&f);
    CHECK(f.Status == BC250_ESCAPE_STATUS_REFUSED && f.NtStatus == (ULONG)STATUS_DELETE_PENDING);
    native_rundown = 1;
    CHECK(device.Fan.Ctl.mode == BC250_FAN_MODE_CURVE);

    /* A fixed duty under a lease, its renewal and its end. */
    memset(&f, 0, sizeof(f));
    f.FixedPct = 40;
    f.LeaseMs = 5000;
    Ask(&f, BC250_FAN_OP_FIXED, TRUE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_DONE && f.Error == BC250_FAN_ERROR_OK);
    Second(70000);
    CHECK(ec_peek8(&native_ec, TARGET1) == 102u);
    Read(&f);
    CHECK(f.State == BC250_FAN_STATE_FIXED && (f.Flags & BC250_FAN_FLAG_LEASED) && f.FixedPct == 40u &&
          f.LeaseMs == 4000u);
    memset(&f, 0, sizeof(f));
    f.LeaseMs = 10000;
    Ask(&f, BC250_FAN_OP_RENEW, TRUE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_DONE);
    Second(70000);
    Read(&f);
    CHECK(f.LeaseMs == 9000u);
    for (i = 0; i < 9u; i++) Second(70000);
    Read(&f);
    /* The lease ends with the durable mode from before it, the Standard curve: the driver keeps the fan. */
    CHECK(Held() && f.Mode == BC250_FAN_MODE_CURVE && f.Profile == BC250_FAN_PROFILE_STANDARD && f.LeaseExpiries == 1u);
    CHECK(f.State == BC250_FAN_STATE_CURVE && !(f.Flags & BC250_FAN_FLAG_LEASED) && (f.Flags & BC250_FAN_FLAG_CONTROLLING));
    /* Over a durable board, the lease ends with the board. */
    memset(&f, 0, sizeof(f));
    Ask(&f, BC250_FAN_OP_BOARD, TRUE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_DONE);
    Second(70000);
    memset(&f, 0, sizeof(f));
    f.FixedPct = 40;
    f.LeaseMs = 5000;
    Ask(&f, BC250_FAN_OP_FIXED, TRUE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_DONE && f.Error == BC250_FAN_ERROR_OK);
    for (i = 0; i < 6u; i++) Second(70000);
    Read(&f);
    CHECK(AtRest() && f.Reason == BC250_FAN_REASON_LEASE && f.Mode == BC250_FAN_MODE_BOARD && f.LeaseExpiries == 2u);
    CHECK(!(f.Flags & BC250_FAN_FLAG_LEASED) && !(f.Flags & BC250_FAN_FLAG_CONTROLLING));

    /* Requests the policy refuses: nothing changes, and Error names the rule. */
    memset(&f, 0, sizeof(f));
    f.FixedPct = 40;
    f.LeaseMs = 5000;
    f.Store = 1;
    Ask(&f, BC250_FAN_OP_FIXED, TRUE);
    CHECK(f.NtStatus == (ULONG)STATUS_INVALID_PARAMETER && f.Error == BC250_FAN_ERROR_LEASE);
    memset(&f, 0, sizeof(f));
    f.Profile = BC250_FAN_PROFILE_CUSTOM;
    f.Points = 9;
    Ask(&f, BC250_FAN_OP_CURVE, TRUE);
    CHECK(f.NtStatus == (ULONG)STATUS_INVALID_PARAMETER && f.Error == BC250_FAN_ERROR_POINTS);
    memset(&f, 0, sizeof(f));
    f.FixedPct = 10;
    f.LeaseMs = 5000;
    Ask(&f, BC250_FAN_OP_FIXED, TRUE);
    CHECK(f.Error == BC250_FAN_ERROR_DUTY);
    CHECK(!NT_SUCCESS(GuardQuerySetting(L"FanMode", &value)));

    /* A custom curve, stored: on disk, in force at the next step, and the choice of the next start. */
    memset(&f, 0, sizeof(f));
    f.Profile = BC250_FAN_PROFILE_CUSTOM;
    f.Points = 3;
    f.CurveC[0] = 30; f.CurvePct[0] = 40;
    f.CurveC[1] = 60; f.CurvePct[1] = 60;
    f.CurveC[2] = 80; f.CurvePct[2] = 100;
    f.Store = 1;
    Ask(&f, BC250_FAN_OP_CURVE, TRUE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_DONE && (f.Flags & BC250_FAN_FLAG_STORED));
    CHECK(f.StoredMode == BC250_FAN_MODE_CURVE && f.StoredProfile == BC250_FAN_PROFILE_CUSTOM);
    CHECK(NT_SUCCESS(GuardQuerySetting(L"FanMode", &value)) && value == 1u);
    CHECK(NT_SUCCESS(GuardQuerySetting(L"FanProfile", &value)) && value == 0u);
    CHECK(NT_SUCCESS(GuardQuerySetting(L"FanCurvePoints", &value)) && value == 3u);
    CHECK(NT_SUCCESS(GuardQuerySetting(L"FanCurve2", &value)) && value == ((80u << 8) | 100u));
    CHECK(!NT_SUCCESS(GuardQuerySetting(L"FanCurve3", &value)));
    Second(70000);
    CHECK(Held() && ec_peek8(&native_ec, TARGET1) == bc250_fan_pct_to_raw(80));
    Read(&f);
    CHECK(f.Profile == BC250_FAN_PROFILE_CUSTOM && f.Points == 3u && f.CurvePct[2] == 100u);
    FanStop(&device, BC250_FAN_REASON_STOP);
    HwmonStop(&device.Hwmon);
    Start();
    CHECK(device.Fan.Ctl.profile == BC250_FAN_PROFILE_CUSTOM && device.Fan.Ctl.curve.points == 3u);
    Read(&f);
    CHECK((f.Flags & BC250_FAN_FLAG_STORED) && f.StoredProfile == BC250_FAN_PROFILE_CUSTOM);

    /* The board's own curve, stored: given back at the next step, and the next start writes nothing. */
    Second(70000);
    CHECK(Held());
    memset(&f, 0, sizeof(f));
    f.Store = 1;
    Ask(&f, BC250_FAN_OP_BOARD, TRUE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_DONE);
    Second(70000);
    CHECK(AtRest() && device.Fan.Ctl.reason == BC250_FAN_REASON_USER);
    CHECK(NT_SUCCESS(GuardQuerySetting(L"FanMode", &value)) && value == 0u);
    FanStop(&device, BC250_FAN_REASON_STOP);
    HwmonStop(&device.Hwmon);
    native_ec.logged = 0;
    Start();
    for (i = 0; i < 5u; i++) Second(80000);
    CHECK(native_ec.logged == 0u && device.Fan.Ctl.mode == BC250_FAN_MODE_BOARD);
    /* And the driver's curve again, unstored: durable for this start only. */
    memset(&f, 0, sizeof(f));
    f.Profile = BC250_FAN_PROFILE_QUIET;
    Ask(&f, BC250_FAN_OP_CURVE, TRUE);
    Second(80000);      /* the guard stayed at 80 C through the five seconds above: quiet asks 80 % there */
    CHECK(Held() && ec_peek8(&native_ec, TARGET1) == bc250_fan_pct_to_raw(80));
    CHECK(NT_SUCCESS(GuardQuerySetting(L"FanMode", &value)) && value == 0u);
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(AtRest() && CleanWrites(0));

    /* An invalid stored curve closes ownership; it must not silently select another curve. */
    Fresh(1);
    NativeSetSetting(L"FanMode", 1);
    NativeSetSetting(L"FanProfile", 0);
    NativeSetSetting(L"FanCurvePoints", 1);
    NativeSetSetting(L"FanCurve0", (50u << 8) | 50u);
    Start();
    CHECK(!device.Fan.Enabled && device.Fan.Gate == BC250_FAN_GATE_SETTING && native_log_has("control closed"));
    Second(80000);
    CHECK(!Held() && AtRest());
    FanStop(&device, BC250_FAN_REASON_STOP);
}

/* ---- a store that stops in the middle ------------------------------------------------------------------- */

static const struct choice { ULONG op, profile, points, c[BC250_FAN_POINTS_MAX], pct[BC250_FAN_POINTS_MAX]; } choices[] = {
    { BC250_FAN_OP_BOARD },
    { BC250_FAN_OP_CURVE, BC250_FAN_PROFILE_STANDARD },
    { BC250_FAN_OP_CURVE, BC250_FAN_PROFILE_QUIET },
    { BC250_FAN_OP_CURVE, BC250_FAN_PROFILE_CUSTOM, 3, { 30, 60, 80 }, { 40, 60, 100 } },
    { BC250_FAN_OP_CURVE, BC250_FAN_PROFILE_CUSTOM, 8, { 25, 35, 45, 55, 65, 75, 85, 95 }, { 20, 30, 40, 50, 60, 70, 80, 100 } },
    { BC250_FAN_OP_CURVE, BC250_FAN_PROFILE_CUSTOM, 2, { 50, 70 }, { 20, 90 } },
};

static void Store(const struct choice *want, BC250_ESCAPE_FAN *f)
{
    memset(f, 0, sizeof(*f));
    f->Profile = want->profile;
    f->Points = want->points;
    memcpy(f->CurveC, want->c, sizeof(f->CurveC));
    memcpy(f->CurvePct, want->pct, sizeof(f->CurvePct));
    f->Store = 1;
    native_fault.Count = 0;
    Ask(f, want->op, TRUE);
}

/* What a store can meet from write n on. */
static const struct { const char *name; NTSTATUS status; BOOLEAN applies, lasts; } faults[] = {
    { "one write refused", STATUS_ACCESS_DENIED, FALSE, FALSE },
    { "one write not flushed", STATUS_ACCESS_DENIED, TRUE, FALSE },
    { "every write refused", STATUS_ACCESS_DENIED, FALSE, TRUE },
    { "every write not flushed", STATUS_ACCESS_DENIED, TRUE, TRUE },
};

static void Break(ULONG fault, ULONG write)
{
    native_fault.From = write;
    native_fault.Until = faults[fault].lasts ? 0xFFFFFFFFu : write;
    native_fault.Applies = faults[fault].applies;
    native_fault.Status = faults[fault].status;
}

/* Does the driver run this choice now? */
static int Runs(const struct choice *want)
{
    const struct bc250_fan_ctl *ctl = &device.Fan.Ctl;
    ULONG i;

    if (!device.Fan.Enabled) return 0;
    if (want->op == BC250_FAN_OP_BOARD) return ctl->mode == BC250_FAN_MODE_BOARD;
    if (ctl->mode != BC250_FAN_MODE_CURVE || ctl->profile != want->profile) return 0;
    if (want->profile != BC250_FAN_PROFILE_CUSTOM) return 1;
    if (ctl->curve.points != want->points) return 0;
    for (i = 0; i < want->points; i++)
        if (ctl->curve.p[i].c != want->c[i] || ctl->curve.p[i].pct != want->pct[i]) return 0;
    return 1;
}

/* The next start of Windows, with a disk that works again. */
static void Restart(void)
{
    memset(&native_fault, 0, sizeof(native_fault));
    memset(&native_read_fault, 0, sizeof(native_read_fault));
    FanStop(&device, BC250_FAN_REASON_STOP);
    HwmonStop(&device.Hwmon);
    Start();
}

/* The ways to a stored choice. Each leaves something that the next store must not trip over. */
enum { STORED, NEVER_STORED, AFTER_A_CUSTOM_CURVE, NOT_THE_RUNNING_ONE, HISTORIES };
static const char *const histories[HISTORIES] = { "stored", "never stored", "stored after a custom curve", "stored, another one runs" };

/* Makes old the stored choice. Returns the choice that runs, or NULL when this history cannot end in old. */
static const struct choice *Prepare(int history, const struct choice *old)
{
    const struct choice *standard = &choices[1], *quiet = &choices[2], *custom = &choices[4];
    BC250_ESCAPE_FAN f;

    if ((history == NEVER_STORED && old != standard) || (history == AFTER_A_CUSTOM_CURVE && old->points)) return NULL;
    Fresh(1);
    Start();
    if (history == AFTER_A_CUSTOM_CURVE) Store(custom, &f);
    if (history != NEVER_STORED) {
        Store(old, &f);
        CHECK(f.Status == BC250_ESCAPE_STATUS_DONE);
    }
    if (history == NOT_THE_RUNNING_ONE) {
        memset(&f, 0, sizeof(f));
        f.Profile = quiet->profile;
        Ask(&f, quiet->op, TRUE);
        old = quiet;
    }
    Second(70000);
    CHECK(Runs(old));
    return old;
}

/* The reply names what the registry holds, and the registry holds what the next start runs. */
static void Told(const BC250_ESCAPE_FAN *f)
{
    CHECK(((f->Flags & BC250_FAN_FLAG_STORED) != 0u) == device.Fan.Stored);
    if (!device.Fan.Stored) return;
    CHECK(f->StoredMode == device.Fan.Ctl.mode);
    CHECK(f->StoredMode != BC250_FAN_MODE_CURVE || f->StoredProfile == device.Fan.Ctl.profile);
}

/* The stored choice is several registry values, and a store can stop after each of them. The next start must find a
 * whole choice: the old one, the new one or, when one custom curve replaces another, the standard curve. A store that
 * reports an error changes nothing in this start, and the reply says what the registry holds. */
static void interrupted_store(void)
{
    const struct choice *standard = &choices[1], *running;
    BC250_ESCAPE_FAN f;
    ULONG a, b, k, n, m, writes, cases = 0, cuts = 0, reads = 0;
    long before = native_failures;
    int h;

    for (h = 0; h < HISTORIES; h++)
        for (a = 0; a < ARRAYSIZE(choices); a++)
            for (b = 0; b < ARRAYSIZE(choices); b++) {
                const struct choice *old = &choices[a], *new = &choices[b];
                const BOOLEAN curves = old->points && new->points;

                if (Prepare(h, old) == NULL) continue;
                Store(new, &f);
                writes = native_fault.Count;
                Second(70000);
                CHECK(f.Status == BC250_ESCAPE_STATUS_DONE && (f.Flags & BC250_FAN_FLAG_STORED) && Runs(new));
                Restart();
                CHECK(Runs(new));
                Told(&f);
                /* A write fails, or the power goes at write m: alone (k == 4), or while the old choice is written back. */
                for (k = 0; k <= ARRAYSIZE(faults); k++)
                    for (n = 1; n <= writes; n++)
                        for (m = k < ARRAYSIZE(faults) ? 0u : n;; m = m ? m + 1u : n + 1u) {
                            const BOOLEAN fault = k < ARRAYSIZE(faults);
                            ULONG count;

                            running = Prepare(h, old);
                            if (fault) Break(k, n);
                            native_fault.Cut = m;
                            Store(new, &f);
                            count = native_fault.Count;
                            if (fault) {
                                CHECK(f.Status == BC250_ESCAPE_STATUS_REFUSED && f.NtStatus == (ULONG)faults[k].status);
                                Second(70000);
                                CHECK(Runs(running));
                            }
                            Restart();
                            CHECK(Runs(old) || Runs(new) || (curves && Runs(standard)));
                            if (m == 0u) {
                                Told(&f);
                                CHECK(faults[k].lasts || Runs(old));    /* one bad write: the old choice is back */
                                cases++;
                            } else cuts++;
                            if (native_failures != before) {
                                printf("  first failure: %s, choice %lu to %lu, %s, write %lu of %lu, no power from %lu\n",
                                       histories[h], a, b, fault ? faults[k].name : "power cut", n, writes, m);
                                before = native_failures;
                            }
                            if (!fault || faults[k].lasts || m > count) break;
                        }
                /* The registry stops to answer at read n, and write m, if any, is not flushed. A store that is done is
                 * on the disk. One that is refused left the old choice there, and wrote nothing without a way back. */
                for (m = 0; m <= writes; m++)
                    for (n = 1;; n++, reads++) {
                        ULONG count;

                        running = Prepare(h, old);
                        native_read_fault.Count = 0;
                        native_read_fault.From = n;
                        native_read_fault.Status = STATUS_INSUFFICIENT_RESOURCES;
                        native_fault.From = native_fault.Until = m;
                        native_fault.Applies = TRUE;
                        native_fault.Status = STATUS_ACCESS_DENIED;
                        Store(new, &f);
                        count = native_read_fault.Count;
                        native_read_fault.From = 0;
                        CHECK(f.Status == BC250_ESCAPE_STATUS_DONE || m != 0u || native_fault.Count == 0u);
                        Second(70000);
                        CHECK(Runs(f.Status == BC250_ESCAPE_STATUS_DONE ? new : running));
                        Restart();
                        CHECK(Runs(f.Status == BC250_ESCAPE_STATUS_DONE ? new : old));
                        if (m == 0u) Told(&f);
                        if (native_failures != before) {
                            printf("  first failure: %s, choice %lu to %lu, read %lu and write %lu fail\n", histories[h],
                                   a, b, n, m);
                            before = native_failures;
                        }
                        if (n > count) break;
                    }
            }

    /* A damaged choice has nothing to go back to, and a good one replaces it while the driver runs. */
    CHECK(Prepare(STORED, &choices[3]) != NULL);
    NativeSetSetting(L"FanCurvePoints", 99);
    Store(&choices[2], &f);
    CHECK(f.Status == BC250_ESCAPE_STATUS_DONE);
    Restart();
    CHECK(Runs(&choices[2]));
    printf("  interrupted stores: %lu failed writes, %lu power cuts, %lu failed reads\n", cases, cuts, reads);
}

/* Quiet is stored, and then the board's own curve. The board's mode ignores the profile, so Quiet is still in the
 * registry behind it. A store of Performance then stops at each of its writes. The next start runs the board's curve or
 * Performance. The new mode with the profile behind the old one is Quiet, which nobody asked for this time. */
static void a_profile_behind_the_board(void)
{
    static const struct choice quiet = { BC250_FAN_OP_CURVE, BC250_FAN_PROFILE_QUIET };
    static const struct choice performance = { BC250_FAN_OP_CURVE, BC250_FAN_PROFILE_PERFORMANCE };
    const struct choice *board = &choices[0];
    BC250_ESCAPE_FAN f;
    ULONG k, n, value, writes = 1, cases = 0;

    /* The pass before the first fault has none, and it counts the writes of the store. */
    for (k = 0; k <= ARRAYSIZE(faults) + 1u; k++)
        for (n = 1; n <= writes; n++, cases++) {
            const BOOLEAN whole = k == 0u, fault = !whole && k <= ARRAYSIZE(faults);

            Fresh(1);
            Start();
            Store(&quiet, &f);
            Second(70000);
            CHECK(f.Status == BC250_ESCAPE_STATUS_DONE && Runs(&quiet));
            Store(board, &f);
            Second(70000);
            CHECK(f.Status == BC250_ESCAPE_STATUS_DONE && Runs(board) && AtRest());
            CHECK(NT_SUCCESS(GuardQuerySetting(L"FanMode", &value)) && value == BC250_FAN_MODE_BOARD);
            CHECK(NT_SUCCESS(GuardQuerySetting(L"FanProfile", &value)) && value == BC250_FAN_PROFILE_QUIET);

            if (fault) Break(k - 1u, n);
            else if (!whole) native_fault.Cut = n;
            Store(&performance, &f);
            CHECK((f.Status == BC250_ESCAPE_STATUS_DONE) == !fault);
            Second(70000);
            CHECK(Runs(fault ? board : &performance));
            if (whole) writes = native_fault.Count;
            Restart();
            CHECK(whole ? Runs(&performance) : Runs(board) || Runs(&performance));
            CHECK(!fault || faults[k - 1u].lasts || Runs(board));       /* one bad write: the old choice is back */
            if (whole || fault) Told(&f);
            if (whole) break;
        }
    CHECK(writes >= 2u);                                                /* the mode and the profile */
    printf("  a profile behind the board's mode: %lu interrupted stores of %lu writes\n", cases, writes);
}

/* ---- the restore debt ---------------------------------------------------------------------------------- */

/* A stop whose give-back fails: the phase is never granted, so the chip keeps our bit and the driver's duty. Then
 * the chip answers again, and the reader stops as Bc250StopDevice stops it. The device object stays, so the next
 * FanStart finds the same controller, as after a PnP stop and start. */
static void FailedStop(void)
{
    TakeAt70();
    native_ec.stuck_open = 1;
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(Held() && device.Fan.Ctl.controlling && device.Fan.Ctl.debt == BC250_FAN_DEBT_OWED);
    CHECK(native_log_has("the restore FAILED"));
    native_ec.stuck_open = 0;
    ec_put8(&native_ec, BC250_HWMON_REG_FAN_CTRL, 0);   /* the request it never granted is gone */
    HwmonStop(&device.Hwmon);
    native_ec.logged = 0;
}

static void restore_debt(void)
{
    BC250_ESCAPE_FAN f;
    unsigned int i;

    /* The stored mode is the board's: the start gives the fan back before anything else, then writes nothing. */
    FailedStop();
    NativeSetSetting(L"FanMode", 0);
    Start();
    CHECK(AtRest() && device.Fan.Enabled && device.Fan.Ctl.debt == BC250_FAN_DEBT_NONE);
    CHECK(native_log_has("owed hand-back done (the last restore failed)"));
    Read(&f);
    CHECK(f.State == BC250_FAN_STATE_BOARD && !(f.Flags & (BC250_FAN_FLAG_CONTROLLING | BC250_FAN_FLAG_FAULT)));
    native_ec.logged = 0;
    for (i = 0; i < 5u; i++) Second(80000);
    CHECK(native_ec.logged == 0u && CleanWrites(0));
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* EnableFanControl 0: the switch keeps the driver from taking the fan, not from giving it back. */
    FailedStop();
    NativeSetSetting(L"EnableFanControl", 0);
    Start();
    CHECK(AtRest() && device.Fan.Gate == BC250_FAN_GATE_SETTING && device.Fan.Ctl.debt == BC250_FAN_DEBT_NONE);
    Read(&f);
    CHECK(f.State == BC250_FAN_STATE_OFF && (f.Flags & BC250_FAN_FLAG_GATED) && CleanWrites(0));
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* The reader is offline, or the chip is not identified: not one access to the chip, the debt stays, and the
     * escape says FAULT and not board. A stop keeps the debt; the first start that reaches the chip pays it. */
    for (i = 0; i < 2u; i++) {
        FailedStop();
        if (i == 0u) NativeSetSetting(L"EnableHwmon", 0);
        else ec_put16(&native_ec, BC250_HWMON_REG_CUSTOMER, 0x0E2Cu);
        Start();
        CHECK(device.Fan.Gate == (i == 0u ? BC250_FAN_GATE_READER : BC250_FAN_GATE_CHIP));
        CHECK(Held() && native_ec.logged == 0u && native_log_has("the chip cannot be reached"));
        CHECK(device.Fan.Ctl.debt == BC250_FAN_DEBT_OWED && !device.Fan.Ctl.controlling);
        Read(&f);
        CHECK(f.State == BC250_FAN_STATE_FAULT && (f.Flags & BC250_FAN_FLAG_FAULT));
        CHECK(!(f.Flags & BC250_FAN_FLAG_CONTROLLING));
        FanStop(&device, BC250_FAN_REASON_STOP);
        CHECK(Held() && native_ec.logged == 0u && device.Fan.Ctl.debt == BC250_FAN_DEBT_OWED);
        HwmonStop(&device.Hwmon);
        NativeSetSetting(L"EnableHwmon", 1);
        ec_put16(&native_ec, BC250_HWMON_REG_CUSTOMER, EC_MOCK_M803_CUSTOMER);
        Start();
        CHECK(AtRest() && device.Fan.Ctl.debt == BC250_FAN_DEBT_NONE && CleanWrites(0));
        FanStop(&device, BC250_FAN_REASON_STOP);
    }

    /* A new device object (a remove, a driver update): the controller owes nothing, but the chip shows our bit and
     * an old duty. The start gives the fan back with the M803 rest target. */
    Fresh(1);
    NativeSetSetting(L"FanMode", 0);
    ec_put8(&native_ec, BC250_HWMON_REG_MODE, BC250_HWMON_MODE_REST | (1u << BC250_FAN_CHANNEL));
    ec_put8(&native_ec, TARGET1, 230);
    Start();
    CHECK(AtRest() && native_log_has("owed hand-back done (our mode bit was set in the chip)") && CleanWrites(0));
    FanStop(&device, BC250_FAN_REASON_STOP);
}

/* The load feed-forward through the miniport (rule 10): the FanLoadBoost setting, the feed the governor hands to
 * the step, and the flags the escape and the CLI line read. */
static void load_boost(void)
{
    BC250_ESCAPE_FAN f;
    unsigned int i;

    /* The catalog default enables feed-forward. The arm of 2026-10-10: 99 % busy at 1500 MHz, 112 W. */
    Fresh(1);
    Start();
    CHECK(device.Fan.Ctl.boost_enabled && native_log_has("load boost on"));
    /* 70 C is what the EC's own channel reads in this model, so the guard is 70 C and the curve asks 85 %. */
    SecondLoad(70000, 990, 1500, 112000);
    CHECK(Held() && !device.Fan.Ctl.boost);                 /* one heavy second is a spike */
    CHECK(ec_peek8(&native_ec, TARGET1) == bc250_fan_pct_to_raw(85));
    SecondLoad(70000, 990, 1500, 112000);
    CHECK(device.Fan.Ctl.boost && ec_peek8(&native_ec, TARGET1) == 255u);
    Read(&f);
    CHECK((f.Flags & BC250_FAN_FLAG_BOOST) != 0u && (f.Flags & BC250_FAN_FLAG_BOOST_OFF) == 0u);
    CHECK((f.Flags & BC250_FAN_FLAG_BOOST_BUSY) != 0u && (f.Flags & BC250_FAN_FLAG_BOOST_POWER) != 0u);
    CHECK((f.Flags & BC250_FAN_FLAG_BOOST_RISE) == 0u && f.AppliedPct == 100u && f.TargetPct == 100u);
    CHECK((f.Flags & BC250_FAN_FLAG_BOOST_ARMED) != 0u);    /* armed and raising: the CLI line says "on" */
    CHECK(native_log_has("load boost on (busy+power)"));
    /* A fixed duty under a lease takes the fan from the rule: the account and the arm run on, and everything the
     * driver reports stops saying full speed, because the fan turns at the operator's 40 % (round 2 review). */
    memset(&f, 0, sizeof(f));
    f.FixedPct = 40;
    f.LeaseMs = 5000;
    Ask(&f, BC250_FAN_OP_FIXED, TRUE);
    CHECK(f.Status == BC250_ESCAPE_STATUS_DONE && f.Error == BC250_FAN_ERROR_OK);
    SecondLoad(70000, 990, 1500, 112000);
    CHECK(device.Fan.Ctl.boost && !device.Fan.Ctl.boost_raised);
    CHECK(ec_peek8(&native_ec, TARGET1) == bc250_fan_pct_to_raw(40));
    Read(&f);
    CHECK((f.Flags & BC250_FAN_FLAG_BOOST) == 0u && (f.Flags & BC250_FAN_FLAG_BOOST_ARMED) != 0u);
    CHECK(native_log_has("load boost off after"));           /* the release is logged with the fixed duty */
    /* And the curve the lease ends with is raised at once, because the load never stopped. */
    for (i = 0; i < 4u; i++) SecondLoad(70000, 990, 1500, 112000);
    CHECK(device.Fan.Ctl.mode == BC250_FAN_MODE_CURVE && device.Fan.Ctl.boost_raised);
    Read(&f);
    CHECK((f.Flags & BC250_FAN_FLAG_BOOST) != 0u && f.AppliedPct == 100u);
    /* A step without the feed leaves the boost where it is until the hold runs out, and the duty with it. The
     * snapshot is read again after the loop: the one taken before it says nothing about these twenty seconds. */
    for (i = 0; i < 20u; i++) Second(70000);
    Read(&f);
    CHECK(device.Fan.Ctl.boost && f.AppliedPct == 100u && (f.Flags & BC250_FAN_FLAG_BOOST) != 0u);
    CHECK(ec_peek8(&native_ec, TARGET1) == 255u);
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(AtRest() && !device.Fan.Ctl.boost && CleanWrites(0));

    /* The heavy-time account's 4 s margin through the miniport: one quiet second inside a load does not disarm
     * the boost (the arm of 2026-10-10 has such seconds), and the duty byte is not written again for it. */
    Fresh(1);
    Start();
    for (i = 0; i < 4u; i++) SecondLoad(70000, 990, 1500, 112000);
    CHECK(device.Fan.Ctl.boost && device.Fan.Ctl.boost_load_ms == BC250_FAN_BOOST_LOAD_MAX_MS);
    CHECK(device.Fan.Ctl.boost_hold_ms == 0u && device.Fan.Ctl.writes == 2u);
    SecondLoad(70000, 20, 500, 45000);                      /* one quiet second: the account, not the hold */
    CHECK(device.Fan.Ctl.boost && device.Fan.Ctl.boost_hold_ms == 0u);
    CHECK(device.Fan.Ctl.boost_load_ms == BC250_FAN_BOOST_LOAD_MAX_MS - 1000u);
    Read(&f);
    CHECK(f.AppliedPct == 100u && ec_peek8(&native_ec, TARGET1) == 255u && device.Fan.Ctl.writes == 2u);
    CHECK(device.Fan.Ctl.boosts == 1u);                     /* one engagement, not two */
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(AtRest() && CleanWrites(0));

    /* FanLoadBoost 0: the same arm never reaches full speed, and the escape says the rule is off. */
    Fresh(1);
    NativeSetSetting(L"FanLoadBoost", 0);
    Start();
    CHECK(!device.Fan.Ctl.boost_enabled && native_log_has("load boost off (FanLoadBoost)"));
    for (i = 0; i < 20u; i++) SecondLoad(61000 + (LONG)i * 200, 1000, 1500, 120000);
    CHECK(Held() && !device.Fan.Ctl.boost && ec_peek8(&native_ec, TARGET1) != 255u);
    Read(&f);
    CHECK((f.Flags & BC250_FAN_FLAG_BOOST) == 0u && (f.Flags & BC250_FAN_FLAG_BOOST_OFF) != 0u);
    CHECK(f.AppliedPct < 100u);
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(AtRest() && CleanWrites(0));

    /* The stored quiet profile: the curve alone, and the escape does not call the setting off. */
    Fresh(1);
    NativeSetSetting(L"FanMode", BC250_FAN_MODE_CURVE);
    NativeSetSetting(L"FanProfile", BC250_FAN_PROFILE_QUIET);
    Start();
    for (i = 0; i < 20u; i++) SecondLoad(70000, 1000, 1500, 120000);
    Read(&f);
    CHECK(Held() && f.Profile == BC250_FAN_PROFILE_QUIET && f.AppliedPct == 60u);
    CHECK((f.Flags & (BC250_FAN_FLAG_BOOST | BC250_FAN_FLAG_BOOST_ARMED | BC250_FAN_FLAG_BOOST_OFF)) == 0u);
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(AtRest() && CleanWrites(0));

    /* Any other value of the setting is 0 as well, as EnableFanControl's is (fan.c's header). */
    Fresh(1);
    NativeSetSetting(L"FanLoadBoost", 7);
    Start();
    CHECK(!device.Fan.Ctl.boost_enabled);
    FanStop(&device, BC250_FAN_REASON_STOP);
}

/* The telemetry block's width (BD-097): the ring rotates 768 lines, so the block every 5 s stays at the four fan
 * lines it had, and the boost pair joins it only in a start that has something to report. */
static void telemetry_width(void)
{
    unsigned int i;

    /* A run that never boosts: four lines, and not a word about a boost. */
    Fresh(1);
    Start();
    Second(70000);
    native_lines = 0;
    FanLogLine(&device, "telemetry");
    CHECK(native_lines == 4 && !native_log_has("telemetry boost"));

    /* The arm of 2026-10-10 engages the boost: the pair joins the block, and says what called the load heavy. */
    SecondLoad(70000, 990, 1500, 112000);
    SecondLoad(70000, 990, 1500, 112000);
    CHECK(device.Fan.Ctl.boost);
    native_lines = 0;
    FanLogLine(&device, "telemetry");
    CHECK(native_lines == 6 && native_log_has("telemetry boost on (busy+power)"));
    CHECK(native_log_has("telemetry boost 1 times"));

    /* After the hold the boost lets go, and the pair stays: the count and the time are the arm's evidence. */
    for (i = 0; i < 31u; i++) Second(70000);
    CHECK(!device.Fan.Ctl.boost && device.Fan.Ctl.boosts == 1u);
    native_lines = 0;
    FanLogLine(&device, "telemetry");
    CHECK(native_lines == 6 && native_log_has("telemetry boost off"));
    FanStop(&device, BC250_FAN_REASON_STOP);

    /* FanLoadBoost 0: the rule cannot engage, so the block never grows. The start already logged that it is off. */
    Fresh(1);
    NativeSetSetting(L"FanLoadBoost", 0);
    Start();
    for (i = 0; i < 4u; i++) SecondLoad(70000, 990, 1500, 112000);
    native_lines = 0;
    FanLogLine(&device, "telemetry");
    CHECK(native_lines == 4 && !native_log_has("telemetry boost"));
    FanStop(&device, BC250_FAN_REASON_STOP);
}

static void rise_confirmation(void)
{
    Fresh(1);
    Start();
    CHECK(!device.Fan.Ctl.rise_confirm && native_log_has("rise confirmation off (FanRiseConfirm)"));
    FanStop(&device, BC250_FAN_REASON_STOP);
    Fresh(1);
    NativeSetSetting(L"FanRiseConfirm", 1);
    Start();
    CHECK(device.Fan.Ctl.rise_confirm && native_log_has("rise confirmation on (FanRiseConfirm)"));
    SecondLoad(70000, 990, 1500, 112000);
    SecondLoad(70000, 990, 1500, 112000);
    CHECK(device.Fan.Ctl.boost && ec_peek8(&native_ec, TARGET1) == 255u);
    FanStop(&device, BC250_FAN_REASON_STOP);
    CHECK(AtRest() && CleanWrites(0));
    Fresh(1);
    NativeSetSetting(L"FanRiseConfirm", 2);
    Start();
    CHECK(!device.Fan.Enabled && !Held());
    CHECK(native_log_has("stored choice unreadable or invalid"));
    FanStop(&device, BC250_FAN_REASON_STOP);
}

int main(void)
{
    rise_confirmation();
    gate();
    exit_paths();
    escape();
    interrupted_store();
    a_profile_behind_the_board();
    restore_debt();
    load_boost();
    telemetry_width();
    printf("fan control binding: %ld checks, %ld failures\n", native_checks, native_failures);
    return native_failures == 0 ? 0 : 1;
}
