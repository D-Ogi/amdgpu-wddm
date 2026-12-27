/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Compiles the actual miniport binding of the CPU surface (driver/kmd/cpu.c) on the host, replacing only the
 * Windows kernel primitives and the mailbox owner, and drives its read stage against the firmware model of
 * cpu_native_mock.h.
 *
 * What is under test here is the part the pure-shim test (cpu_test.c) cannot reach: the BOOST PROBE'S SWEEP, which
 * is a loop inside CpuBoostProbe (audit finding F3, 2026-10-10). The shim holds the sweep's stop rule as a pure
 * function, bc250_cpu_boost_probe_more, and cpu_test.c checks it; but with BC250_CPU_BOOST_PROBE_ROUNDS = 2 the
 * loop's only call is bc250_cpu_boost_probe_more(0, ...), which the bound alone answers, so that check cannot tell
 * the shipped sweep from the one it replaced. The audit said so, and it is right: what the sweep does with the
 * firmware's replies is only visible against a firmware that answers DIFFERENT clocks in the two windows.
 *
 * So the arms below are firmware schedules, and each one states what the stage must end with:
 *
 *   ramp       2900 MHz in the first window, 3500 in the second. The sweep must read both windows and record
 *              3500, because the recorded number is what a restore gives back (the BD-094 cut). Up to 0.7.216.24
 *              the sweep stopped at the first reply inside the band and recorded 2900.
 *   thermal    3200 MHz in every window: the observed maximum is 3200, and it is a usable restore target.
 *   delayed    nothing inside the band in the first window, 3500 in the second: the sweep must still be running.
 *   hot        the part is at or above BC250_CLOCK_HOT_MC: no probe at all, and the clock control stays refused.
 *   refused    message 0x43 answers nothing: the stage records no ceiling and says so.
 *
 * The BD-295 arms drive whole driver loads of one boot (CpuStart, one pass of the worker, the escape, CpuStop)
 * against a chip whose clock limit, curve scale and cap outlive the load, and a volatile store that does too:
 *
 *   boot record    the first start of a boot writes its read; a later start adopts it, so a kept 3000 MHz limit in
 *                  the chip does not become the baseline, and a reset gives 3500 MHz back.
 *   leftover       a revert refused at the stop writes the mark; the next start sends every control of the boot
 *                  baseline before its own settings and clears the mark. Refused again, every setter is refused
 *                  with BC250_CPU_ERROR_LEFTOVER until the worker's retry goes through.
 *   foreign        a record of another version, a partial one and an unreadable store are not a baseline.
 *   resume         the D0 after a power transition adopts the record; dropped stored settings count as a leftover.
 *
 * Every arm of the probe also asserts the probe's discipline: it pins itself to the processor it runs on and reverts, it sends
 * no setter, and its stalls stay inside the bound its own comment claims.
 */
#define WIN32_NO_STATUS
#include "cpu_native_mock.h"
#include "cpu-native.inc"

static BC250_DEVICE device;

/* The sweep's bound, in stall microseconds: rounds * (window + cores * getter gap). The probe's comment calls it
 * "one core of six busy for about a fifth of a second", and this is that number. */
#define PROBE_STALL_US ((ULONG64)BC250_CPU_BOOST_PROBE_ROUNDS * \
    (BC250_CPU_BOOST_PROBE_MS * 1000ull + (ULONG64)BC250_CPU_CORES * BC250_CPU_GETTER_GAP_MS * 1000ull))
/* One window of the sweep ends after its busy wait and the getter gap of every core. A schedule that changes
 * between the rounds closes its first window a millisecond into the second round's busy wait. */
#define ROUND_STALL_US (BC250_CPU_BOOST_PROBE_MS * 1000ull + \
    (ULONG64)BC250_CPU_CORES * BC250_CPU_GETTER_GAP_MS * 1000ull)
#define FIRST_ROUND_WINDOW_US (ROUND_STALL_US + 1000ull)
/* The core reads of one full stage: one per core, and then the sweep's rounds. */
#define STAGE_CORE_READS BC250_CPU_CORES
#define ROUND_CORE_READS ((unsigned int)BC250_CPU_CORES)
#define SWEEP_CORE_READS ((unsigned int)(BC250_CPU_BOOST_PROBE_ROUNDS * BC250_CPU_CORES))

static void Fill(unsigned int *out, unsigned int mhz)
{
    unsigned int i;

    for (i = 0; i < BC250_CPU_CORES; i++) out[i] = mhz;
}

/* The model's window 0 is the one the READ STAGE itself reads in: an idle machine, which is the only start that
 * owes a sweep at all. It closes on the sweep's first stall, because the stage sleeps between its messages and
 * never stalls, so no arithmetic ties the stage's length to the schedule. */
static void StageWindow(unsigned int mhz)
{
    Fill(native_firmware.window[0].core_mhz, mhz);
    native_firmware.window[0].us = 1u;
    native_firmware.windows = 1;
}

/* One window of the sweep, in order. `us` of 0 makes it the last one, which never closes, so a sweep of more
 * rounds than the schedule describes still gets an answer. */
static void ProbeWindow(unsigned int mhz, ULONG64 us)
{
    CHECK(native_firmware.windows < NATIVE_WINDOWS);
    Fill(native_firmware.window[native_firmware.windows].core_mhz, mhz);
    native_firmware.window[native_firmware.windows].us = us;
    native_firmware.windows++;
}

/* A part that has answered nothing yet: an idle machine, a 3200 MHz P-state table (unit A's), 1300 mV and a
 * temperature well under the hot gate. The model's windows are filled by each arm. */
static void Reset(void)
{
    unsigned int i;

    memset(&native_firmware, 0, sizeof(native_firmware));
    memset(&device, 0, sizeof(device));
    native_guards = 0;
    native_between = NULL;
    native_after = NULL;
    native_mutex_held = 0;
    native_time = 0;
    native_stall_us = 0;
    native_sleep_ms = 0;
    native_stalls = 0;
    native_sleeps = 0;
    native_lines = 0;
    native_affinity_depth = 0;
    native_affinity_sets = 0;
    native_affinity_reverts = 0;
    native_processor = 3;
    NativeClearSettings();
    memset(&native_fault, 0, sizeof(native_fault));
    NativeBoot();                           /* a cold boot: no record of an earlier start (BD-295) */
    for (i = 0; i < BC250_CPU_PSTATES; i++) native_firmware.pstate_mhz[i] = i == 0 ? 3200u : 1600u;
    native_firmware.cpu_mv = 1300u;
    native_firmware.gpu_mv = 820u;
    native_firmware.cap_c = 95u;
    native_firmware.features = 0x12345678u;
    native_firmware.temperature_mc = 55000;
    native_firmware.temperature_valid = TRUE;
    CpuInitialize(&device);
    device.FullWddm = TRUE;
    device.Smu.Online = TRUE;
    device.Smu.CpuOnline = TRUE;
    device.Smu.BoardAllowed = TRUE;
}

/* A service call. It leaves no lock and no protection behind. */
static void Request(BC250_ESCAPE_CPU *d, ULONG size, BOOLEAN admin, ULONG flags)
{
    native_in_request = 1;
    CpuRequest(&device, d, size, admin, flags);
    native_in_request = 0;
    CHECK(native_rundown_held == 0 && !native_mutex_held);
}

/* One full read stage, as the worker runs it at the start of a start: under Lock, with the slow first-traffic gap. */
static NTSTATUS Stage(void)
{
    NTSTATUS status;

    CpuLock(&device.Cpu);
    status = CpuReadStage(&device, TRUE, BC250_CPU_MESSAGE_GAP_MS);
    CpuUnlock(&device.Cpu);
    return status;
}

/* One line per arm, so the run itself is the evidence of what the firmware answered and what the stage recorded. */
static void Report(const char *arm)
{
    printf("  %-31s core reads %2u (stage %u, rounds %u + %u), boost %u MHz, table %u MHz, baseline %u MHz,"
           " stalls %llu us\n", arm, native_firmware.core_reads, native_firmware.core_reads_per_window[0],
           native_firmware.core_reads_per_window[1], native_firmware.core_reads_per_window[2],
           device.Cpu.BaselineRead.boost_mhz, device.Cpu.BaselineRead.table_mhz,
           device.Cpu.Baseline.max_given ? device.Cpu.Baseline.max_mhz : 0u,
           (unsigned long long)native_stall_us);
}

/* What every arm must hold, whether the sweep ran or not. */
static void CheckDiscipline(void)
{
    CHECK(native_firmware.writes == 0);                     /* a read stage sends no setter */
    CHECK(native_firmware.sequence_open == 0);              /* SmuCpuBegin was matched by SmuCpuEnd */
    CHECK(native_firmware.sequences == 1);
    CHECK(native_affinity_depth == 0);                      /* the probe gave the thread back */
    CHECK(native_affinity_sets == native_affinity_reverts);
    CHECK(native_stall_us <= PROBE_STALL_US);               /* the sweep's own bound, nothing added to it */
}

/* ---- the arms ------------------------------------------------------------------------------------------- */

/* A ramping firmware. THIS IS THE REGRESSION: the first reply inside the band is not the maximum, and the sweep
 * that stopped there recorded 2900 MHz as "the boost" and gave that back at a restore. */
static void test_ramp(void)
{
    Reset();
    StageWindow(1200u);                                     /* the stage reads an idle machine, which owes a sweep */
    ProbeWindow(2900u, FIRST_ROUND_WINDOW_US);              /* the first round: already inside the band, but climbing */
    ProbeWindow(3500u, 0);                                  /* the second round: where the part actually settles */

    CHECK(Stage() == STATUS_SUCCESS);
    /* The whole sweep ran: every core of every round was read, and the first in-band reply did not end it. */
    CHECK(native_firmware.core_reads == STAGE_CORE_READS + SWEEP_CORE_READS);
    CHECK(native_firmware.core_reads_per_window[0] == STAGE_CORE_READS);
    CHECK(native_firmware.core_reads_per_window[1] == ROUND_CORE_READS);
    CHECK(native_firmware.core_reads_per_window[2] == ROUND_CORE_READS);
    /* And the record is the HIGHEST reply, not the first one inside the band. */
    CHECK(device.Cpu.BaselineRead.boost_given == 1);
    CHECK(device.Cpu.BaselineRead.boost_mhz == 3500u);
    CHECK(device.Cpu.BaselineRead.table_mhz == 3200u);      /* the P-state table is untouched by the sweep */
    CHECK(device.Cpu.BaselineRead.mhz == 3500u);
    /* What a restore of this start would give back. */
    CHECK(device.Cpu.BaselineValid == TRUE);
    CHECK(device.Cpu.Baseline.max_given == 1 && device.Cpu.Baseline.max_mhz == 3500u);
    /* Every core's cached reading is the highest that core answered, so the snapshot cannot show a core at its
     * idle clock after a window in which it ran at 3500 MHz. */
    CHECK(device.Cpu.Snap.CoreMHz[0] == 3500u);
    CHECK(device.Cpu.Snap.CoreMHz[BC250_CPU_CORES - 1] == 3500u);
    /* The log calls the quantity what it is. */
    CHECK(native_log_has("the highest observed core clock is 3500 MHz"));
    CHECK(!native_log_has("the firmware's own boost"));
    CheckDiscipline();
    Report(__func__ + 5);
}

/* A thermally limited part: every window answers the same clock. That is the observed maximum and the usable
 * restore target. It says nothing about what the firmware would allow on a cold part, and the driver does not
 * claim it does. */
static void test_thermally_limited(void)
{
    Reset();
    StageWindow(1200u);
    ProbeWindow(3200u, 0);                                  /* every round of the sweep reads the same clock */

    CHECK(Stage() == STATUS_SUCCESS);
    CHECK(native_firmware.core_reads == STAGE_CORE_READS + SWEEP_CORE_READS);
    CHECK(native_firmware.core_reads_per_window[1] == SWEEP_CORE_READS);
    CHECK(device.Cpu.BaselineRead.boost_given == 1 && device.Cpu.BaselineRead.boost_mhz == 3200u);
    CHECK(device.Cpu.BaselineRead.mhz == 3200u);
    CHECK(device.Cpu.Baseline.max_given == 1 && device.Cpu.Baseline.max_mhz == 3200u);
    CHECK(native_log_has("the highest observed core clock is 3200 MHz"));
    CheckDiscipline();
    Report(__func__ + 5);
}

/* A delayed answer: the first window has nothing inside the band. The sweep must still be running in the second,
 * which is why its bound is two rounds and not one. */
static void test_delayed_answer(void)
{
    Reset();
    StageWindow(1200u);
    ProbeWindow(1200u, FIRST_ROUND_WINDOW_US);              /* the first round answers nothing inside the band */
    ProbeWindow(3500u, 0);

    CHECK(Stage() == STATUS_SUCCESS);
    CHECK(native_firmware.core_reads == STAGE_CORE_READS + SWEEP_CORE_READS);
    CHECK(native_firmware.core_reads_per_window[2] == ROUND_CORE_READS);
    CHECK(device.Cpu.BaselineRead.boost_given == 1 && device.Cpu.BaselineRead.boost_mhz == 3500u);
    CHECK(device.Cpu.Snap.CoreMHz[0] == 3500u);
    CheckDiscipline();
    Report(__func__ + 5);
}

/* A hot part owes no probe: the sweep makes heat, and the only thing it would buy is the clock control, which the
 * start can refuse. The stage must read its cores once and stop there. */
static void test_hot_part_runs_no_probe(void)
{
    Reset();
    native_firmware.temperature_mc = BC250_CLOCK_HOT_MC + 1500;
    StageWindow(1200u);
    ProbeWindow(3500u, 0);                                  /* the model would answer, if the sweep ever ran */

    CHECK(Stage() == STATUS_SUCCESS);
    CHECK(native_firmware.core_reads == STAGE_CORE_READS);  /* the sweep did not run */
    CHECK(native_stalls == 0);                              /* and nothing kept a core busy */
    /* No ceiling, so the worker leaves a stored clock limit out of its plan (BD-094). The baseline's own clock is
     * the P-state table's top, which is not a ceiling and is not treated as one. */
    CHECK(device.Cpu.BaselineRead.boost_given == 0 && device.Cpu.BaselineRead.boost_mhz == 0u);
    CHECK(device.Cpu.BaselineRead.table_mhz == 3200u && device.Cpu.Baseline.max_mhz == 3200u);
    CHECK(native_log_has("the boost probe is not run"));
    CHECK(native_affinity_sets == 0);
    CheckDiscipline();
    Report(__func__ + 5);
}

/* The firmware refuses message 0x43. The stage records no ceiling and the log says the band was never reached:
 * an unanswered sweep must not leave a number behind that a restore would give back. */
static void test_refused_core_reads(void)
{
    Reset();
    native_firmware.refuse_core_reads = 1;
    StageWindow(3500u);                                     /* the model would answer, if it were asked */
    ProbeWindow(3500u, 0);

    CHECK(Stage() == STATUS_SUCCESS);                       /* the stage's own first getter answered */
    CHECK(native_firmware.core_reads == 0);                 /* the model answered none of them */
    CHECK(native_firmware.core_requests == STAGE_CORE_READS + SWEEP_CORE_READS);   /* all of them were asked for */
    CHECK(device.Cpu.BaselineRead.boost_given == 0);
    CHECK(device.Cpu.BaselineRead.boost_mhz == 0u);
    CHECK(device.Cpu.Baseline.max_mhz == 3200u);            /* the table alone, and no ceiling to give back */
    CHECK(native_log_has("still no clock inside the band"));
    CheckDiscipline();
    Report(__func__ + 5);
}

/* A part that is already inside the band when the stage reads it owes no sweep at all: the firmware has answered
 * the question the sweep exists to ask. */
static void test_an_answered_part_owes_no_probe(void)
{
    Reset();
    StageWindow(3500u);
    ProbeWindow(3500u, 0);

    CHECK(Stage() == STATUS_SUCCESS);
    CHECK(native_firmware.core_reads == STAGE_CORE_READS);
    CHECK(native_stalls == 0);
    CHECK(device.Cpu.BaselineRead.boost_mhz == 3500u);
    CHECK(device.Cpu.Baseline.max_mhz == 3500u);
    CheckDiscipline();
    Report(__func__ + 5);
}

/* ---- the default temperature cap (2026-11-04, BD-180) ----------------------------------------------- */
/* The start and the reset of the binding itself: CpuApplyStart and the RESET escape. The shim's own test pins the
 * rule (bc250_cpu_start_target, bc250_cpu_restore_target); these arms pin that cpu.c sends what the rule says. */

/* One full read stage of an idle part that is already inside the band, then the start's settings, as the worker
 * runs them. The firmware takes every setter. */
static void StartWith(void)
{
    StageWindow(3500u);
    ProbeWindow(3500u, 0);
    CHECK(Stage() == STATUS_SUCCESS);
    CHECK(native_firmware.writes == 0);
    native_firmware.accept_writes = 1;
    CpuLock(&device.Cpu);
    CpuApplyStart(&device);
    CpuUnlock(&device.Cpu);
}

static int CapSent(int at, unsigned int c)
{
    return native_firmware.set[at].queue == BC250_CPU_QUEUE_CPU &&
           native_firmware.set[at].message == BC250_CPU_MSG_SET_CAP_C && native_firmware.set[at].parameter == c;
}

/* Nothing stored: the start sends the default cap, one setter, and stores nothing. */
static void test_start_applies_the_default_cap(void)
{
    ULONG value = 0;

    Reset();
    native_firmware.cap_c = 100u;                           /* the firmware's own cap after a cold boot */
    StartWith();
    CHECK(native_firmware.writes == 1 && CapSent(0, BC250_CPU_TEMP_DEFAULT_C));
    CHECK(native_firmware.cap_c == BC250_CPU_TEMP_DEFAULT_C);
    CHECK(device.Cpu.Applied.temp_given && device.Cpu.Applied.temp_c == BC250_CPU_TEMP_DEFAULT_C);
    CHECK(!device.Cpu.Applied.max_given && !device.Cpu.Applied.uv_given);
    CHECK(!device.Cpu.Stored.temp_given);                   /* the default is not a stored value */
    CHECK(device.Cpu.Baseline.temp_given && device.Cpu.Baseline.temp_c == 100u);   /* the firmware's, unchanged */
    CHECK(GuardQuerySetting(L"CpuTempC", &value) == STATUS_OBJECT_NAME_NOT_FOUND);
    CHECK(GuardQuerySetting(L"CpuLastReason", &value) == STATUS_OBJECT_NAME_NOT_FOUND);
    CHECK(native_log_has("the default of 87 C goes in"));
    printf("  %-31s cap %lu C sent, baseline cap %u C\n", "start_default_cap", native_firmware.set[0].parameter,
           device.Cpu.Baseline.temp_c);
}

/* A stored cap wins: 100 C (the firmware's own) is sent as 100 C, and the default does not replace it. */
static void test_start_keeps_a_stored_cap(void)
{
    ULONG value = 0;

    Reset();
    native_firmware.cap_c = 100u;
    device.Cpu.Stored.temp_given = 1;
    device.Cpu.Stored.temp_c = BC250_CPU_TEMP_MAX_C;
    StartWith();
    CHECK(native_firmware.writes == 1 && CapSent(0, BC250_CPU_TEMP_MAX_C));
    CHECK(device.Cpu.Applied.temp_given && device.Cpu.Applied.temp_c == BC250_CPU_TEMP_MAX_C);
    CHECK(!native_log_has("goes in"));
    CHECK(GuardQuerySetting(L"CpuLastReason", &value) == STATUS_SUCCESS && value == 1u);    /* CPU_REASON_OK */
}

/* Stored settings without a cap: the undervolt goes in with the default cap, and the cap goes first (it cools). */
static void test_start_adds_the_cap_to_stored_settings(void)
{
    Reset();
    device.Cpu.Stored.uv_given = 1;
    device.Cpu.Stored.uv_steps = 4u;
    StartWith();
    CHECK(native_firmware.writes == 2 && CapSent(0, BC250_CPU_TEMP_DEFAULT_C));
    CHECK(native_firmware.set[1].message == BC250_CPU_MSG_SET_CURVE_SCALE &&
          native_firmware.set[1].parameter == bc250_cpu_scale_argument(4u));
    CHECK(device.Cpu.Applied.temp_c == BC250_CPU_TEMP_DEFAULT_C && device.Cpu.Applied.uv_steps == 4u);
    CHECK(!device.Cpu.Stored.temp_given);
}

/* One RESET escape, as the CLI and the control application send it. */
static void ResetEscape(BC250_ESCAPE_CPU *d)
{
    D3DDDI_ESCAPEFLAGS flags;

    memset(d, 0, sizeof(*d));
    memset(&flags, 0, sizeof(flags));
    flags.HardwareAccess = 1;
    d->AbiVersion = BC250_CPU_ABI;
    d->Op = BC250_CPU_OP_RESET;
    d->ExpectedGeneration = device.Cpu.Generation;
    Request(d, sizeof(*d), TRUE, flags.Value);
}

/* The RESET escape after a kept 100 C: the stored values go off the disk and the cap comes back to the default,
 * not to the 100 C of the baseline. The reply still names the baseline as the firmware's own value. */
static void test_reset_returns_to_the_default_cap(void)
{
    BC250_ESCAPE_CPU d;
    ULONG value = 0;

    Reset();
    native_firmware.cap_c = 100u;
    device.Cpu.Stored.temp_given = 1;
    device.Cpu.Stored.temp_c = BC250_CPU_TEMP_MAX_C;
    NativeSetSetting(L"CpuTempC", BC250_CPU_TEMP_MAX_C);
    StartWith();
    CHECK(device.Cpu.Applied.temp_c == BC250_CPU_TEMP_MAX_C);
    device.Cpu.Enabled = TRUE;
    device.Cpu.Created = TRUE;
    device.Cpu.Start = BC250_CPU_START_PROVEN;              /* the worker sets it after the stage answered */
    ResetEscape(&d);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
    CHECK(native_firmware.writes == 2 && CapSent(1, BC250_CPU_TEMP_DEFAULT_C));
    CHECK(native_firmware.cap_c == BC250_CPU_TEMP_DEFAULT_C);
    CHECK(d.AppliedTempC == BC250_CPU_TEMP_DEFAULT_C && d.StoredTempC == 0u && d.BaselineTempC == 100u);
    CHECK(!(d.Flags & BC250_CPU_FLAG_STORED));
    CHECK(GuardQuerySetting(L"CpuTempC", &value) == STATUS_OBJECT_NAME_NOT_FOUND);
    /* A second reset finds the default in force and sends nothing. */
    ResetEscape(&d);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && native_firmware.writes == 2);
    printf("  %-31s cap %u C -> %lu C, baseline cap %lu C\n", "reset_default_cap", BC250_CPU_TEMP_MAX_C,
           native_firmware.set[1].parameter, d.BaselineTempC);
}

/* ---- the cap in force after the cap write (BD-321) ------------------------------------------------- */
/* Before BD-321 the surface showed the 0x40 answer of the read stage, which runs before the start's cap write: on
 * unit A "firmware cap 100 C" next to "applied 87", while 87 C was in force (a later readback read 87). */

/* The start's cap goes in: the cap in force is the chip's answer right after the write, with no read stage. */
static void test_the_cap_in_force_is_read_after_the_write(void)
{
    Reset();
    native_firmware.cap_c = 100u;
    StartWith();
    CHECK(native_firmware.writes == 1 && CapSent(0, BC250_CPU_TEMP_DEFAULT_C));
    CHECK(device.Cpu.Snap.CapC == BC250_CPU_TEMP_DEFAULT_C);
    CHECK(device.Cpu.Snap.LastMessage == BC250_CPU_MSG_READ_CPU_MV);    /* the voltage read stays the last */
    CHECK(native_log_has("cap 87 C in force (read back)"));
    CHECK(!native_log_has("NOT in force"));
    printf("  %-31s sent %lu C, in force %lu C\n", "cap_read_after_write", native_firmware.set[0].parameter,
           device.Cpu.Snap.CapC);
}

/* The chip answers OK to 0x8B and keeps its own 100 C: the surface says 100 C, and the log says so. */
static void test_a_dropped_cap_write_shows(void)
{
    Reset();
    native_firmware.cap_c = 100u;
    native_firmware.drop_cap_writes = 1;
    StartWith();
    CHECK(native_firmware.writes == 1 && CapSent(0, BC250_CPU_TEMP_DEFAULT_C));
    CHECK(native_firmware.cap_c == 100u);
    CHECK(device.Cpu.Applied.temp_given && device.Cpu.Applied.temp_c == BC250_CPU_TEMP_DEFAULT_C);
    CHECK(device.Cpu.Snap.CapC == 100u);
    CHECK(native_log_has("sent the cap of 87 C and the chip answers 100 C: the cap is NOT in force"));
    CHECK(!native_log_has("in force (read back)"));
    printf("  %-31s sent %lu C, in force %lu C\n", "cap_write_dropped", native_firmware.set[0].parameter,
           device.Cpu.Snap.CapC);
}

/* The read back of the cap is refused: the cap in force is not known (0), never the stale read stage value, and the
 * start itself goes on (the cap write answered OK). */
static void test_a_refused_cap_read_is_unknown(void)
{
    Reset();
    native_firmware.cap_c = 100u;
    StageWindow(3500u);
    ProbeWindow(3500u, 0);
    CHECK(Stage() == STATUS_SUCCESS);
    CHECK(device.Cpu.Snap.CapC == 100u);                    /* the read stage's answer, before the write */
    native_firmware.accept_writes = 1;
    native_firmware.refuse_cap_reads = 1;
    CpuLock(&device.Cpu);
    CpuApplyStart(&device);
    CpuUnlock(&device.Cpu);
    CHECK(native_firmware.cap_c == BC250_CPU_TEMP_DEFAULT_C);
    CHECK(device.Cpu.Applied.temp_given && device.Cpu.Applied.temp_c == BC250_CPU_TEMP_DEFAULT_C);
    CHECK(device.Cpu.Snap.CapC == 0u);
    CHECK(native_log_has("the read back of the cap was refused"));
    CHECK(!native_log_has("the steps that did are undone now"));
}

/* A change without a cap step reads no cap: the clock limit alone leaves the cap value as it was. */
static void test_no_cap_step_no_cap_read(void)
{
    BC250_ESCAPE_CPU d;

    Reset();
    native_firmware.cap_c = 100u;
    StartWith();
    CHECK(device.Cpu.Snap.CapC == BC250_CPU_TEMP_DEFAULT_C);
    native_firmware.cap_c = 90u;                            /* a change the driver did not make */
    device.Cpu.Enabled = TRUE;
    device.Cpu.Created = TRUE;
    device.Cpu.Start = BC250_CPU_START_PROVEN;
    ResetEscape(&d);                                        /* the default cap is in Applied: nothing to send */
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && native_firmware.writes == 1);
    CHECK(device.Cpu.Snap.CapC == BC250_CPU_TEMP_DEFAULT_C);
}

/* The stop rule as the loop asks it, next to the sweep that uses it: only the bound ends the sweep. */
static void test_the_stop_rule(void)
{
    unsigned int round;

    CHECK(bc250_cpu_boost_probe_more(0u, 0u) == 1);
    CHECK(bc250_cpu_boost_probe_more(0u, 2800u) == 1);
    CHECK(bc250_cpu_boost_probe_more(0u, 3500u) == 1);
    CHECK(bc250_cpu_boost_probe_more(0u, 4000u) == 1);
    for (round = 0; round + 1u < BC250_CPU_BOOST_PROBE_ROUNDS; round++)
        CHECK(bc250_cpu_boost_probe_more(round, 3500u) == 1);
    CHECK(bc250_cpu_boost_probe_more(BC250_CPU_BOOST_PROBE_ROUNDS - 1u, 3500u) == 0);
    CHECK(bc250_cpu_boost_probe_more(BC250_CPU_BOOST_PROBE_ROUNDS, 0u) == 0);
}

/* BD-293: a failed power transaction keeps the governor paused until the next start. The CPU surface then needs only
 * its owner: the paused governor gates it in every other phase, and a missing owner gates it in FAILED too. */
static void test_failed_transaction_admits_the_cpu(void)
{
    Reset();
    CHECK(!CpuAdapterDown(&device));
    device.Dpm.Paused = 1;
    CHECK(CpuAdapterDown(&device));                         /* ACTIVE with the governor paused: on the way down */
    device.RetainedPowerPhase = BC250_POWER_SUSPENDING;
    CHECK(CpuAdapterDown(&device));
    device.RetainedPowerPhase = BC250_POWER_RESTORING;
    CHECK(CpuAdapterDown(&device));
    device.RetainedPowerPhase = BC250_POWER_FAILED;
    CHECK(!CpuAdapterDown(&device));                        /* the owner alone gates it now */
    device.Smu.Online = FALSE;
    CHECK(CpuAdapterDown(&device));
    device.Smu.Online = TRUE;
    device.Smu.CpuOnline = FALSE;
    CHECK(CpuAdapterDown(&device));
    printf("  %-31s the paused governor gates the CPU except in FAILED\n", "failed_transaction");
}

/* ---- BD-295: the boot record and the leftover mark ----------------------------------------------------------- */
/* A driver stop and start inside one boot: the device structure and every cached value of the surface go, and the
 * chip (native_firmware's limit, scale and cap) and the volatile store stay. The worker runs as the real one does,
 * one pass of CpuThread per call: the mock's waits time out and its stop event ends the loop after the pass. */

/* The firmware's answers for the next read stage: an idle stage, then the probe's window. The clock limit of the
 * chip holds every reply under it (cpu_native_mock.h). */
static void Chip(unsigned int stage_mhz, unsigned int probe_mhz)
{
    memset(native_firmware.window, 0, sizeof(native_firmware.window));
    native_firmware.windows = 0;
    native_firmware.at = 0;
    native_firmware.spent_us = 0;
    StageWindow(stage_mhz);
    ProbeWindow(probe_mhz, 0);
}

/* A cold boot: the chip is at its own values (cap 100 C, no limit), the volatile store is empty, CpuTune is 1. */
static void Boot(void)
{
    Reset();
    NativeBoot();
    NativeSetSetting(L"CpuTune", 1u);
    native_firmware.cap_c = 100u;
    native_firmware.accept_writes = 1;
}

/* One driver load of the same boot: a new device, CpuStart, and the worker's first pass. */
static void Load(void)
{
    memset(&device, 0, sizeof(device));
    CpuInitialize(&device);
    device.FullWddm = TRUE;
    device.Smu.Online = TRUE;
    device.Smu.CpuOnline = TRUE;
    device.Smu.BoardAllowed = TRUE;
    native_lines = 0;
    CpuStart(&device);
    CHECK(device.Cpu.Created);
    CpuThread(&device);
    CHECK(native_firmware.sequence_open == 0);
}

static void CpuEscape(BC250_ESCAPE_CPU *d, ULONG op, ULONG given, ULONG max_mhz, ULONG uv_steps)
{
    D3DDDI_ESCAPEFLAGS flags;

    memset(d, 0, sizeof(*d));
    memset(&flags, 0, sizeof(flags));
    if (op == BC250_CPU_OP_READ) flags.NoAdapterSynchronization = 1;
    else flags.HardwareAccess = 1;
    d->AbiVersion = BC250_CPU_ABI;
    d->Op = op;
    d->Given = given;
    d->MaxMHz = max_mhz;
    d->UvSteps = uv_steps;
    d->ExpectedGeneration = device.Cpu.Generation;
    Request(d, sizeof(*d), TRUE, flags.Value);
}

/* A value of the volatile store, or MAXULONG when it is not there. */
static ULONG Volatile(const WCHAR *key, const WCHAR *name)
{
    ULONG value = 0;

    return NT_SUCCESS(GuardVolatileQuery(key, name, &value)) ? value : MAXULONG;
}

/* The first start of a boot keeps its read in the record, and a clean stop leaves no mark. */
static void test_first_start_writes_the_boot_record(void)
{
    Boot();
    Chip(1200u, 3500u);
    Load();
    CHECK(device.Cpu.Start == BC250_CPU_START_PROVEN);
    CHECK(device.Cpu.Baseline.max_given && device.Cpu.Baseline.max_mhz == 3500u);
    CHECK(Volatile(L"CpuBoot", L"Valid") == 1u && Volatile(L"CpuBoot", L"Version") == 1u);
    CHECK(Volatile(L"CpuBoot", L"MaxMHz") == 3500u && Volatile(L"CpuBoot", L"CapC") == 100u);
    CHECK(Volatile(L"CpuBoot", L"TableMHz") == 3200u && Volatile(L"CpuBoot", L"BoostMHz") == 3500u);
    CHECK(native_log_has("the boot record is written"));
    CHECK(native_firmware.cap_c == BC250_CPU_TEMP_DEFAULT_C);      /* the start went on as before */
    CpuStop(&device);
    CHECK(Volatile(L"CpuLeftover", L"Owed") == MAXULONG);
    printf("  %-31s record clock %lu MHz, cap %lu C, boost %lu MHz\n", "boot_record_written",
           Volatile(L"CpuBoot", L"MaxMHz"), Volatile(L"CpuBoot", L"CapC"), Volatile(L"CpuBoot", L"BoostMHz"));
}

/* THE REGRESSION, case 2 of BD-295: a kept clock limit stays in the chip across a driver restart. The probe of the
 * next start then sees the limit, and up to BD-295 that start recorded the limit (or the P-state top over it) as the
 * firmware baseline, so a reset went back there and not to the boost. */
static void test_a_kept_limit_does_not_become_the_baseline(void)
{
    BC250_ESCAPE_CPU d;

    Boot();
    Chip(1200u, 3500u);
    Load();
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3000u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && native_firmware.limit_mhz == 3000u);
    CpuEscape(&d, BC250_CPU_OP_KEEP, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
    CpuStop(&device);
    CHECK(Volatile(L"CpuLeftover", L"Owed") == MAXULONG);         /* kept settings are not a leftover */

    Chip(1200u, 3500u);                                             /* the chip keeps its 3000 MHz limit */
    Load();
    CHECK(native_log_has("adopts the boot record"));
    CHECK(device.Cpu.Baseline.max_mhz == 3500u);                    /* the boot's, not the limit's 3000 or 3200 */
    CHECK(device.Cpu.BaselineRead.boost_given == 1 && device.Cpu.BaselineRead.boost_mhz == 3500u);
    CHECK(native_firmware.limit_mhz == 3000u);                      /* the stored limit went in again */
    CHECK(!native_log_has("the boost probe kept one core busy"));  /* the record answered the boost */
    CpuEscape(&d, BC250_CPU_OP_RESET, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
    CHECK(native_firmware.limit_mhz == 3500u);                      /* reset gives the boost back */
    CHECK(d.BaselineMaxMHz == 3500u);
    printf("  %-31s baseline %u MHz after a kept 3000 MHz, reset sent %u MHz\n", "kept_limit_adopts_record",
           device.Cpu.Baseline.max_mhz, native_firmware.limit_mhz);
}

/* One load that ends with a trial the firmware will not take back: the stop leaves the trial in the chip. */
static void LoadAndStopWithRevertRefused(void)
{
    BC250_ESCAPE_CPU d;

    Boot();
    Chip(1200u, 3500u);
    Load();
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX | BC250_CPU_GIVEN_UV, 3000u, 2u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && (d.Flags & BC250_CPU_FLAG_ON_TRIAL));
    CHECK(native_firmware.limit_mhz == 3000u && native_firmware.scale == bc250_cpu_scale_argument(2u));
    native_firmware.accept_writes = 0;
    CpuStop(&device);
    CHECK(native_log_has("a revert is still owed at the stop"));
    CHECK(native_log_has("the leftover mark is written"));
    CHECK(Volatile(L"CpuLeftover", L"Owed") == 1u && Volatile(L"CpuLeftover", L"What") == 1u);
    CHECK(Volatile(L"CpuLeftover", L"MaxMHz") == 3000u && Volatile(L"CpuLeftover", L"UvSteps") == 2u);
    CHECK(native_firmware.limit_mhz == 3000u);                      /* the trial is still in the chip */
}

/* Case 1 of BD-295: a revert refused at the stop. The next start sends the boot baseline back, every control of it,
 * before its own settings, and clears the mark. */
static void test_a_refused_revert_is_restored_at_the_next_start(void)
{
    BC250_ESCAPE_CPU d;
    int before;

    LoadAndStopWithRevertRefused();
    native_firmware.accept_writes = 1;
    before = native_firmware.writes;
    Chip(1200u, 3500u);
    Load();
    CHECK(native_log_has("an earlier stop of this boot left settings in the chip"));
    CHECK(native_log_has("is back at the boot baseline"));
    CHECK(!device.Cpu.LeftoverOwed);
    CHECK(Volatile(L"CpuLeftover", L"Owed") == 0u);
    CHECK(native_firmware.limit_mhz == 3500u);
    CHECK(native_firmware.scale == bc250_cpu_scale_argument(0u));
    CHECK(native_firmware.cap_c == BC250_CPU_TEMP_DEFAULT_C);
    CHECK(native_firmware.writes - before == 3);                    /* all three, and the default cap sends nothing */
    CHECK(device.Cpu.Applied.max_mhz == 3500u && device.Cpu.Applied.uv_steps == 0u);
    printf("  %-31s %d setters at the start, chip at %u MHz, scale 0x%X, cap %u C\n", "leftover_restored",
           native_firmware.writes - before, native_firmware.limit_mhz, native_firmware.scale, native_firmware.cap_c);
    CpuEscape(&d, BC250_CPU_OP_READ, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && !(d.Flags & BC250_CPU_FLAG_REVERT_OWED));
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3200u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && native_firmware.limit_mhz == 3200u);
}

/* The restore refused as well: every setter is refused with the reason the CLI names, a readback still runs, and the
 * worker's next pass sends the restore again. A stop in that state writes the mark again. */
static void test_a_refused_restore_keeps_the_surface_shut(void)
{
    BC250_ESCAPE_CPU d;

    LoadAndStopWithRevertRefused();
    Chip(1200u, 3500u);
    Load();                                                         /* the firmware still refuses every setter */
    CHECK(device.Cpu.LeftoverOwed && !device.Cpu.Applied.temp_given);   /* the start settings wait too */
    CHECK(native_log_has("the leftover restore is refused"));
    CHECK(native_firmware.limit_mhz == 3000u);
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3200u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_REFUSED && d.Error == BC250_CPU_REQUEST_ERROR_LEFTOVER);
    CHECK(d.NtStatus == (ULONG)STATUS_INVALID_DEVICE_STATE && (d.Flags & BC250_CPU_FLAG_REVERT_OWED));
    CpuEscape(&d, BC250_CPU_OP_RESET, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_REFUSED && d.Error == BC250_CPU_REQUEST_ERROR_LEFTOVER);
    CpuEscape(&d, BC250_CPU_OP_READBACK, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
    CHECK(device.Cpu.Baseline.max_mhz == 3500u);                    /* the readback did not move the baseline */
    CHECK(Volatile(L"CpuLeftover", L"Owed") == 1u);

    native_firmware.accept_writes = 1;
    CpuThread(&device);                                             /* the worker's next pass: the retry */
    CHECK(!device.Cpu.LeftoverOwed);
    CHECK(Volatile(L"CpuLeftover", L"Owed") == 0u);
    CHECK(native_firmware.limit_mhz == 3500u && native_firmware.scale == bc250_cpu_scale_argument(0u));
    CHECK(device.Cpu.Applied.temp_given && device.Cpu.Applied.temp_c == BC250_CPU_TEMP_DEFAULT_C);
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3200u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && native_firmware.limit_mhz == 3200u);

    /* A stop while the restore is still owed carries the mark on. */
    LoadAndStopWithRevertRefused();
    Chip(1200u, 3500u);
    Load();
    CHECK(device.Cpu.LeftoverOwed);
    CpuStop(&device);
    CHECK(Volatile(L"CpuLeftover", L"Owed") == 1u && (Volatile(L"CpuLeftover", L"What") & 4u));
    printf("  %-31s setters refused with error %lu, the retry restored %u MHz\n", "leftover_restore_refused",
           (ULONG)BC250_CPU_REQUEST_ERROR_LEFTOVER, 3500u);
}

/* A record this build does not know, or a partial one, is not a baseline: the start reads the chip, as before
 * BD-295, and leaves the record as it is. */
static void test_a_foreign_record_is_ignored(void)
{
    Boot();
    (void)GuardVolatileStore(L"CpuBoot", L"Version", 2u);
    (void)GuardVolatileStore(L"CpuBoot", L"MaxMHz", 3500u);
    (void)GuardVolatileStore(L"CpuBoot", L"CapC", 100u);
    (void)GuardVolatileStore(L"CpuBoot", L"TableMHz", 3200u);
    (void)GuardVolatileStore(L"CpuBoot", L"BoostMHz", 3500u);
    (void)GuardVolatileStore(L"CpuBoot", L"Valid", 1u);
    native_firmware.limit_mhz = 3000u;
    Chip(1200u, 3500u);
    Load();
    CHECK(native_log_has("the boot record is version 2, not 1"));
    CHECK(!native_log_has("adopts the boot record"));
    CHECK(device.Cpu.Baseline.max_mhz == 3200u);                    /* this start's own read */
    CHECK(Volatile(L"CpuBoot", L"Version") == 2u && Volatile(L"CpuBoot", L"MaxMHz") == 3500u);

    Boot();
    (void)GuardVolatileStore(L"CpuBoot", L"Version", 1u);
    (void)GuardVolatileStore(L"CpuBoot", L"MaxMHz", 3000u);
    (void)GuardVolatileStore(L"CpuBoot", L"Valid", 0u);             /* a writer stopped before Valid */
    Chip(1200u, 3500u);
    Load();
    CHECK(native_log_has("the boot record is partial"));
    CHECK(device.Cpu.Baseline.max_mhz == 3500u && Volatile(L"CpuBoot", L"Valid") == 0u);

    Boot();
    native_volatile_fail = STATUS_INVALID_DEVICE_STATE;              /* a store that is not ready */
    Chip(1200u, 3500u);
    Load();
    native_volatile_fail = STATUS_SUCCESS;
    CHECK(device.Cpu.Start == BC250_CPU_START_PROVEN && device.Cpu.Baseline.max_mhz == 3500u);
    CHECK(native_log_has("the boot record is not readable"));
    printf("  %-31s version 2, partial and unreadable records: the start keeps its own read\n", "foreign_record");
}

/* The D0 after a power transition takes the record too, and so does a start whose stored settings were dropped
 * after an earlier start of the boot may have sent them. */
static void test_resume_and_dropped_settings(void)
{
    BC250_ESCAPE_CPU d;

    Boot();
    Chip(1200u, 3500u);
    Load();
    CpuPause(&device);
    CpuResume(&device);
    native_lines = 0;
    native_firmware.limit_mhz = 3000u;
    Chip(1200u, 3500u);
    CpuThread(&device);
    CHECK(native_log_has("adopts the boot record") && device.Cpu.Baseline.max_mhz == 3500u);

    Boot();
    Chip(1200u, 3500u);
    Load();
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3000u, 0u);
    CpuEscape(&d, BC250_CPU_OP_KEEP, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
    CpuStop(&device);
    NativeSetSetting(L"CpuPending", 0x1234u);                       /* the kept set never became healthy */
    Chip(1200u, 3500u);
    Load();
    CHECK(native_log_has("may have sent the dropped settings"));
    CHECK(!device.Cpu.Stored.max_given && !device.Cpu.LeftoverOwed);
    CHECK(native_firmware.limit_mhz == 3500u);                      /* the dropped limit is out of the chip */
    printf("  %-31s resume adopts the record; a dropped kept limit goes back to %u MHz\n", "resume_dropped",
           native_firmware.limit_mhz);
}

/* BD-297: a start whose read stage does not answer keeps its start work. The next pass tries again and the default
 * cap goes in; setters wait for it. After BC250_CPU_START_TRIES attempts the worker gives up, and a readback that
 * answers gives the start back to it. */
static void test_a_refused_start_read_is_tried_again(void)
{
    /* The two voltages come first, then the cap, each core, each P-state and the features. */
    const unsigned int waits = 2u + BC250_CPU_CORES + BC250_CPU_PSTATES + 1u;
    BC250_ESCAPE_CPU d;
    unsigned int writes;
    ULONG64 slept;

    Boot();
    Chip(1200u, 3500u);
    native_firmware.refuse_getters = 1;
    Load();                                                         /* attempt 1 refused */
    CHECK(device.Cpu.Start == BC250_CPU_START_OWED);
    CHECK(native_firmware.cap_c == 100u && native_firmware.writes == 0);
    CHECK(native_log_has("tried again every"));
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3200u, 0u);
    CHECK(d.Status != BC250_ESCAPE_STATUS_DONE && d.NtStatus == (ULONG)STATUS_DEVICE_NOT_READY);
    native_firmware.refuse_getters = 0;
    /* A readback that answers while the start is owed: setters still wait for the start apply. */
    CpuEscape(&d, BC250_CPU_OP_READBACK, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && device.Cpu.Start == BC250_CPU_START_OWED);
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3200u, 0u);
    CHECK(d.Status != BC250_ESCAPE_STATUS_DONE && d.NtStatus == (ULONG)STATUS_DEVICE_NOT_READY);
    CHECK(native_firmware.writes == 0);
    Chip(1200u, 3500u);
    CpuThread(&device);                                             /* the next pass: the stage answers */
    CHECK(device.Cpu.Start == BC250_CPU_START_PROVEN);
    CHECK(native_firmware.cap_c == BC250_CPU_TEMP_DEFAULT_C);
    CHECK(device.Cpu.Applied.temp_given && device.Cpu.Applied.temp_c == BC250_CPU_TEMP_DEFAULT_C);
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3200u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && native_firmware.limit_mhz == 3200u);
    CpuStop(&device);

    /* The worker's own retries, in one thread: they run out after BC250_CPU_START_TRIES attempts. */
    Boot();
    Chip(1200u, 3500u);
    native_firmware.refuse_getters = 1;
    native_wait_passes = 20u * BC250_CPU_START_TRIES;               /* 100 ms waits, 1000 ms between attempts */
    Load();
    native_wait_passes = 0u;
    CHECK(device.Cpu.Start == BC250_CPU_START_MISSED);
    CHECK(native_log_has("did not answer in 30 attempts"));
    CHECK(native_firmware.cap_c == 100u && native_firmware.writes == 0);
    writes = (unsigned int)native_firmware.writes;
    CpuEscape(&d, BC250_CPU_OP_READBACK, 0u, 0u, 0u);
    CHECK(d.NtStatus == (ULONG)STATUS_IO_DEVICE_ERROR && device.Cpu.Start == BC250_CPU_START_MISSED);
    native_firmware.refuse_getters = 0;
    Chip(1200u, 3500u);
    slept = native_sleep_ms;
    CpuEscape(&d, BC250_CPU_OP_READBACK, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && device.Cpu.Start == BC250_CPU_START_OWED);
    /* The first messages of a start keep the slow rate. A later readback has the rate of the getters. */
    CHECK(native_sleep_ms - slept == waits * BC250_CPU_MESSAGE_GAP_MS);
    slept = native_sleep_ms;
    CpuEscape(&d, BC250_CPU_OP_READBACK, 0u, 0u, 0u);
    CHECK(native_sleep_ms - slept == waits * BC250_CPU_GETTER_GAP_MS);
    CHECK(native_log_has("the start apply runs now"));
    CHECK((unsigned int)native_firmware.writes == writes);         /* the readback itself sends no setter */
    Chip(1200u, 3500u);
    CpuThread(&device);
    CHECK(native_firmware.cap_c == BC250_CPU_TEMP_DEFAULT_C && device.Cpu.Start == BC250_CPU_START_PROVEN);
    CpuStop(&device);
    printf("  %-31s a refused start read is tried again; after %u attempts a readback restarts it\n",
           "start_read_retry", (unsigned int)BC250_CPU_START_TRIES);
}

/* A value of the durable store, or MAXULONG when it is not there. */
static ULONG Setting(const WCHAR *name)
{
    ULONG value = 0;

    return NT_SUCCESS(GuardQuerySetting(name, &value)) ? value : MAXULONG;
}

static void CoresEscape(BC250_ESCAPE_CPU *d, ULONG mask)
{
    D3DDDI_ESCAPEFLAGS flags;

    memset(d, 0, sizeof(*d));
    memset(&flags, 0, sizeof(flags));
    flags.HardwareAccess = 1;
    d->AbiVersion = BC250_CPU_ABI;
    d->Op = BC250_CPU_OP_CORES;
    d->CoreMask = mask;
    d->ExpectedGeneration = device.Cpu.Generation;
    Request(d, sizeof(*d), TRUE, flags.Value);
}

/* How many times this mask went out (BD-368): the full mask is queue 3's store of 0xFF at the core-enable mask
 * register, and the stock mask has no message. SetCoreEnableMask moved no core on unit A, and any send of it is a
 * failure of this test. */
static unsigned int MaskSends(ULONG mask)
{
    unsigned int i, n = 0;

    for (i = 0; i < (unsigned int)native_firmware.writes && i < NATIVE_SETS; i++) {
        unsigned int queue = native_firmware.set[i].queue, message = native_firmware.set[i].message;
        unsigned int parameter = native_firmware.set[i].parameter;

        CHECK(!(queue == BC250_CPU_QUEUE_GFX && message == BC250_CPU_MSG_SET_CORE_ENABLE_MASK));
        if (message == BC250_CPU_MSG_STORE_FF)
            CHECK(queue == BC250_CPU_QUEUE_CPU && parameter == BC250_CPU_SMN_CORE_ENABLE_MASK);
        if (mask == BC250_CPU_MASK_FULL && queue == BC250_CPU_QUEUE_CPU && message == BC250_CPU_MSG_STORE_FF) n++;
    }
    return n;
}

/* BD-368: kept settings live through every start that a healthy start confirms. Each start writes the pending mark
 * before it applies them; CpuConfirm (the start-health confirmation tail) takes the mark away. Without the
 * confirmation the guard holds: the second start finds the mark and drops the settings. */
static void test_a_confirmed_start_keeps_the_kept_settings(void)
{
    BC250_ESCAPE_CPU d;
    int start;

    Boot();
    Chip(1200u, 3500u);
    Load();
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3000u, 0u);
    CpuEscape(&d, BC250_CPU_OP_KEEP, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && Setting(L"CpuPending") == MAXULONG);
    CpuStop(&device);
    for (start = 0; start < 3; start++) {
        Chip(1200u, 3500u);
        Load();
        CHECK(device.Cpu.Stored.max_given && device.Cpu.Stored.max_mhz == 3000u);
        CHECK(device.Cpu.Mark == BC250_CPU_MARK_PENDING);
        CHECK(Setting(L"CpuPending") != MAXULONG);                  /* the mark of a start not yet healthy */
        CHECK(!native_log_has("never became healthy"));
        CHECK(native_firmware.limit_mhz == 3000u);
        CHECK(NT_SUCCESS(CpuConfirm(&device, "start-health")));
        CHECK(Setting(L"CpuPending") == MAXULONG && device.Cpu.Mark != BC250_CPU_MARK_PENDING && device.Cpu.Confirmed);
        CHECK(Setting(L"CpuConfirmed") != MAXULONG && Setting(L"CpuMaxMHz") == 3000u);
        CHECK(NT_SUCCESS(CpuConfirm(&device, "start-health")));    /* a second confirmation changes nothing */
        CHECK(Setting(L"CpuPending") == MAXULONG && Setting(L"CpuMaxMHz") == 3000u);
        CpuStop(&device);
    }
    /* The guard: a start that nothing confirmed leaves its mark, and the next start drops the settings. */
    Chip(1200u, 3500u);
    Load();
    CHECK(device.Cpu.Stored.max_given && Setting(L"CpuPending") != MAXULONG);
    CpuStop(&device);
    Chip(1200u, 3500u);
    Load();
    CHECK(native_log_has("never became healthy"));
    CHECK(!device.Cpu.Stored.max_given && Setting(L"CpuMaxMHz") == MAXULONG && Setting(L"CpuPending") == MAXULONG);
    CpuStop(&device);
    printf("  %-31s kept 3000 MHz lives through 3 confirmed starts; an unconfirmed start drops it\n",
           "confirmed_start_keeps");
}

/* BD-368, the core mask. A mask set before the start is healthy keeps its pending mark until CpuConfirm; a mask set
 * at the healthy milestone loses the mark in the request. Either way the next start sends the mask and writes its own
 * mark, and a start that nothing confirmed gives the stock mask back. */
static void test_the_core_mask_guard(void)
{
    BC250_ESCAPE_CPU d;

    /* Before the milestone: the mark stays, the confirmation tail takes it, the next start sends the mask. */
    Boot();
    Chip(1200u, 3500u);
    Load();
    CoresEscape(&d, BC250_CPU_MASK_FULL);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && MaskSends(BC250_CPU_MASK_FULL) == 1u);
    CHECK(Setting(L"CoreMask") == BC250_CPU_MASK_FULL && Setting(L"CoreMaskPending") == BC250_CPU_MASK_FULL);
    CHECK(device.Cpu.CoreMark == BC250_CPU_MARK_PENDING && !device.Cpu.CoreConfirmed);
    CHECK(NT_SUCCESS(CpuConfirm(&device, "start-health")));
    CHECK(Setting(L"CoreMaskPending") == MAXULONG && Setting(L"CoreMaskConfirmed") == BC250_CPU_MASK_FULL);
    CHECK(device.Cpu.CoreMark != BC250_CPU_MARK_PENDING && device.Cpu.CoreConfirmed);
    CpuStop(&device);
    native_firmware.writes = 0;
    Chip(1200u, 3500u);
    Load();
    CHECK(!native_log_has("the stock mask comes back"));
    CHECK(device.Cpu.CoreMask == BC250_CPU_MASK_FULL && MaskSends(BC250_CPU_MASK_FULL) == 1u);
    CHECK(Setting(L"CoreMask") == BC250_CPU_MASK_FULL && Setting(L"CoreMaskPending") == BC250_CPU_MASK_FULL);
    /* The confirmed mark is the one of the start before. */
    CHECK(device.Cpu.CoreMark == BC250_CPU_MARK_PENDING && device.Cpu.CoreConfirmed);

    /* The guard: nothing confirms this start, so the next one goes back to the stock mask and sends none. */
    CpuStop(&device);
    native_firmware.writes = 0;
    Chip(1200u, 3500u);
    Load();
    CHECK(native_log_has("the stock mask comes back"));
    CHECK(device.Cpu.CoreMask == BC250_CPU_MASK_STOCK && Setting(L"CoreMask") == BC250_CPU_MASK_STOCK);
    CHECK(Setting(L"CoreMaskPending") == MAXULONG && Setting(L"CoreMaskConfirmed") == MAXULONG);
    CHECK(MaskSends(BC250_CPU_MASK_FULL) == 0u && device.Cpu.CoreMark != BC250_CPU_MARK_PENDING);
    CHECK(device.Cpu.CoreMaskStored == BC250_CPU_MASK_STOCK);      /* the readback names the store after the drop */

    /* At the milestone: the request takes its own mark, because the start's confirmation has run already. */
    device.StartHealth.Ready = TRUE;
    CoresEscape(&d, BC250_CPU_MASK_FULL);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && native_log_has("confirmed by the request, start healthy"));
    CHECK(Setting(L"CoreMask") == BC250_CPU_MASK_FULL && Setting(L"CoreMaskPending") == MAXULONG);
    CHECK(Setting(L"CoreMaskConfirmed") == BC250_CPU_MASK_FULL && device.Cpu.CoreConfirmed);
    CHECK(device.Cpu.CoreMark != BC250_CPU_MARK_PENDING);
    CpuStop(&device);
    Chip(1200u, 3500u);
    Load();
    CHECK(!native_log_has("the stock mask comes back") && device.Cpu.CoreMask == BC250_CPU_MASK_FULL);

    /* The stock mask is the way out: it is stored with no message (none stores 0x77), both marks go, and the next
     * start sends no mask. The reply names the mask in force from the processor count, not the mask asked for. */
    native_firmware.writes = 0;
    CoresEscape(&d, BC250_CPU_MASK_STOCK);
    CHECK(native_firmware.writes == 0 && native_log_has("stored on request, no message"));
    CHECK(d.CoreMask == device.Cpu.CoreMaskInForce && d.CoreMaskStored == BC250_CPU_MASK_STOCK);
    CHECK(device.Cpu.CoreMaskInForce == bc250_cpu_mask_in_force(device.Cpu.Cores));
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && Setting(L"CoreMask") == BC250_CPU_MASK_STOCK);
    CHECK(Setting(L"CoreMaskPending") == MAXULONG && Setting(L"CoreMaskConfirmed") == MAXULONG);
    CHECK(device.Cpu.CoreMark != BC250_CPU_MARK_PENDING && !device.Cpu.CoreConfirmed);
    CpuStop(&device);

    /* A send that the firmware refuses at the milestone leaves nothing for the next start. */
    Boot();
    Chip(1200u, 3500u);
    Load();
    device.StartHealth.Ready = TRUE;
    native_firmware.accept_writes = 0;
    CoresEscape(&d, BC250_CPU_MASK_FULL);
    CHECK(d.Status != BC250_ESCAPE_STATUS_DONE && Setting(L"CoreMaskPending") == MAXULONG);
    CHECK(Setting(L"CoreMask") == BC250_CPU_MASK_STOCK && d.CoreMaskStored == BC250_CPU_MASK_STOCK);
    CHECK(device.Cpu.CoreMark == BC250_CPU_MARK_NONE && device.Cpu.CoreMask == BC250_CPU_MASK_STOCK);
    native_firmware.accept_writes = 1;

    /* A milestone of another start is not this surface's: the mark stays for the confirmation tail. */
    device.StartHealth.Generation = device.Cpu.Generation + 1u;
    CoresEscape(&d, BC250_CPU_MASK_FULL);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && Setting(L"CoreMaskPending") == BC250_CPU_MASK_FULL);
    CHECK(device.Cpu.CoreMark == BC250_CPU_MARK_PENDING && !native_log_has("confirmed by the request"));
    CpuStop(&device);
    printf("  %-31s mark stays until confirmed, goes in a request at the milestone, guard reverts to 0x%02X\n",
           "core_mask_guard", (unsigned int)BC250_CPU_MASK_STOCK);
}

/* BD-369. The notification of a system power transition, before the milestone, takes both pending marks back and
 * confirms nothing, so the next start keeps the settings and the mask and writes its own marks. A stop without it
 * keeps the marks, and the start after it drops both: the guard is as it was for a start that ends without a word.
 * The return to S0 writes the marks again (a sleep), and a start with a fault keeps them. */
static void test_an_orderly_end_keeps_the_settings(void)
{
    BC250_ESCAPE_CPU d;
    unsigned int start;

    Boot();
    Chip(1200u, 3500u);
    Load();
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3000u, 0u);
    CpuEscape(&d, BC250_CPU_OP_KEEP, 0u, 0u, 0u);
    CoresEscape(&d, BC250_CPU_MASK_FULL);
    CHECK(Setting(L"CoreMaskPending") == BC250_CPU_MASK_FULL);      /* the request's mark, before the milestone */
    SystemPower(TRUE);
    CpuStop(&device);
    for (start = 0; start < 3; start++) {
        Chip(1200u, 3500u);
        Load();
        CHECK(device.Cpu.Mark == BC250_CPU_MARK_PENDING && device.Cpu.CoreMark == BC250_CPU_MARK_PENDING);
        CHECK(Setting(L"CpuPending") != MAXULONG && Setting(L"CoreMaskPending") == BC250_CPU_MASK_FULL);
        SystemPower(TRUE);
        CHECK(device.Cpu.Mark == BC250_CPU_MARK_WITHDRAWN && device.Cpu.CoreMark == BC250_CPU_MARK_WITHDRAWN);
        CHECK(Setting(L"CpuPending") == MAXULONG && Setting(L"CoreMaskPending") == MAXULONG);
        CHECK(Setting(L"CoreMaskConfirmed") == MAXULONG && !device.Cpu.CoreConfirmed);     /* nothing is confirmed */
        SystemPower(TRUE);                                          /* a second notification changes nothing */
        CHECK(Setting(L"CpuMaxMHz") == 3000u && Setting(L"CoreMask") == BC250_CPU_MASK_FULL);
        CpuStop(&device);
        CHECK(!native_log_has("never became healthy") && !native_log_has("the stock mask comes back"));
    }

    /* A sleep: the marks go at the notification and are back with the return to S0. A machine that dies after the
     * resume is a start that never became healthy. */
    Chip(1200u, 3500u);
    Load();
    SystemPower(TRUE);
    CHECK(Setting(L"CpuPending") == MAXULONG && Setting(L"CoreMaskPending") == MAXULONG);
    SystemPower(FALSE);
    CHECK(device.Cpu.Mark == BC250_CPU_MARK_PENDING && device.Cpu.CoreMark == BC250_CPU_MARK_PENDING);
    CHECK(Setting(L"CpuPending") != MAXULONG && Setting(L"CoreMaskPending") == BC250_CPU_MASK_FULL);
    SystemPower(FALSE);                                             /* a second return changes nothing */
    CHECK(Setting(L"CoreMaskPending") == BC250_CPU_MASK_FULL);

    /* The confirmation between the two notifications is final: the return to S0 writes no mark again. */
    SystemPower(TRUE);
    CHECK(NT_SUCCESS(CpuConfirm(&device, "test")));
    CHECK(Setting(L"CpuConfirmed") != MAXULONG && Setting(L"CoreMaskConfirmed") == BC250_CPU_MASK_FULL);
    SystemPower(FALSE);
    CHECK(device.Cpu.Mark == BC250_CPU_MARK_NONE && device.Cpu.CoreMark == BC250_CPU_MARK_NONE);
    CHECK(Setting(L"CpuPending") == MAXULONG && Setting(L"CoreMaskPending") == MAXULONG);
    CpuStop(&device);

    /* A start with a fault keeps its marks at the notification, and the next start drops the settings and the mask. */
    Chip(1200u, 3500u);
    Load();
    CHECK(device.Cpu.Stored.max_given && device.Cpu.CoreMask == BC250_CPU_MASK_FULL);
    device.StartHealth.Faulted = TRUE;
    SystemPower(TRUE);
    CHECK(Setting(L"CpuPending") != MAXULONG && Setting(L"CoreMaskPending") == BC250_CPU_MASK_FULL);
    CHECK(native_log_has("the pending marks stay"));
    device.StartHealth.Faulted = FALSE;
    CpuStop(&device);
    SystemPower(TRUE);                                              /* no registration outlives the stop */
    Chip(1200u, 3500u);
    Load();
    CHECK(native_log_has("never became healthy") && native_log_has("the stock mask comes back"));
    CHECK(Setting(L"CpuMaxMHz") == MAXULONG && Setting(L"CoreMask") == BC250_CPU_MASK_STOCK);
    CpuStop(&device);

    /* Without the registration the start goes on, and says what it loses. */
    native_power_fail = 1;
    Chip(1200u, 3500u);
    Load();
    CHECK(native_log_has("an early restart drops the stored values") && device.Cpu.Created);
    CpuStop(&device);
    native_power_fail = 0;
    printf("  %-31s 3 orderly ends keep 3000 MHz and mask 0x%02X; a sleep gives the marks back; a fault keeps them\n",
           "orderly_end", (unsigned int)BC250_CPU_MASK_FULL);
}

/* ---- a store that stops in the middle ------------------------------------------------------------------- */

static const struct { ULONG given, max_mhz, uv_steps, temp_c; } sets[] = {
    { BC250_CPU_GIVEN_MAX, 3000u, 0u, 0u },
    { BC250_CPU_GIVEN_MAX | BC250_CPU_GIVEN_UV, BC250_CPU_MAX_MHZ, 5u, 0u },
    { BC250_CPU_GIVEN_MAX | BC250_CPU_GIVEN_UV | BC250_CPU_GIVEN_TEMP, 3200u, BC250_CPU_UV_MAX_STEPS, BC250_CPU_TEMP_MIN_C },
    { BC250_CPU_GIVEN_TEMP, 0u, 0u, BC250_CPU_TEMP_MAX_C },
};

static const struct { const char *name; NTSTATUS status; BOOLEAN applies, lasts; } faults[] = {
    { "power cut", STATUS_SUCCESS, FALSE, TRUE },
    { "one write refused", STATUS_ACCESS_DENIED, FALSE, FALSE },
    { "one write not flushed", STATUS_ACCESS_DENIED, TRUE, FALSE },
    { "every write refused", STATUS_ACCESS_DENIED, FALSE, TRUE },
    { "every write not flushed", STATUS_ACCESS_DENIED, TRUE, TRUE },
};

static void Break(int fault, ULONG write)
{
    native_fault.Count = 0;
    native_fault.From = write;
    native_fault.Until = faults[fault].lasts ? MAXULONG : write;
    native_fault.Applies = faults[fault].applies;
    native_fault.Status = faults[fault].status;
}

static int Same(const struct bc250_cpu_settings *a, const struct bc250_cpu_settings *b)
{
    return !a->max_given == !b->max_given && !a->uv_given == !b->uv_given && !a->temp_given == !b->temp_given &&
           (!a->max_given || a->max_mhz == b->max_mhz) && (!a->uv_given || a->uv_steps == b->uv_steps) &&
           (!a->temp_given || a->temp_c == b->temp_c);
}

/* The next start of the driver, with a disk that works again. */
static void Restart(void)
{
    memset(&native_fault, 0, sizeof(native_fault));
    CpuStop(&device);
    Chip(1200u, 3500u);
    Load();
}

static void Try(BC250_ESCAPE_CPU *d, int set)
{
    D3DDDI_ESCAPEFLAGS flags;

    memset(d, 0, sizeof(*d));
    memset(&flags, 0, sizeof(flags));
    flags.HardwareAccess = 1;
    d->AbiVersion = BC250_CPU_ABI;
    d->Op = BC250_CPU_OP_SET;
    d->Given = sets[set].given;
    d->MaxMHz = sets[set].max_mhz;
    d->UvSteps = sets[set].uv_steps;
    d->TempC = sets[set].temp_c;
    d->ExpectedGeneration = device.Cpu.Generation;
    Request(d, sizeof(*d), TRUE, flags.Value);
    CHECK(d->Status == BC250_ESCAPE_STATUS_DONE);
}

/* A start that applies the kept set `old` under its pending mark, with the set `new` on trial. A number past the end is
 * no set: nothing is stored, or nothing is on trial. */
static struct bc250_cpu_settings Prepare(BC250_ESCAPE_CPU *d, int old, int new)
{
    struct bc250_cpu_settings kept;

    Boot();
    Chip(1200u, 3500u);
    Load();
    kept = device.Cpu.Stored;
    if (old < (int)ARRAYSIZE(sets)) {
        Try(d, old);
        CpuEscape(d, BC250_CPU_OP_KEEP, 0u, 0u, 0u);
        CHECK(d->Status == BC250_ESCAPE_STATUS_DONE);
        kept = device.Cpu.Stored;
        Restart();
        CHECK(Same(&device.Cpu.Stored, &kept) && device.Cpu.Mark == BC250_CPU_MARK_PENDING);
    }
    if (new < (int)ARRAYSIZE(sets)) Try(d, new);
    return kept;
}

/* The kept settings are three registry values, and a clock limit of one set with the undervolt of another is a pair
 * that nobody tried. A KEEP or a RESET can stop after each write, so the next start must find the old set, the new set
 * or none. A request that reports an error keeps the trial and says what the next start will find, and a request that
 * reports success is on the disk. */
static void test_an_interrupted_store_never_mixes_two_sets(void)
{
    static const struct bc250_cpu_settings none = { 0 };
    struct bc250_cpu_settings kept, wanted, said, cancelled = none;
    BC250_ESCAPE_CPU d;
    static const char *const healthy[] = { "never", "before the request", "after the request" };
    int old, new, k, when, blind, cases = 0;
    ULONG n, writes, reads;
    long before = native_failures;

    for (old = 0; old <= (int)ARRAYSIZE(sets); old++)
        for (new = 0; new <= (int)ARRAYSIZE(sets); new++) {
            const BOOLEAN keep = new < (int)ARRAYSIZE(sets);
            const ULONG op = keep ? BC250_CPU_OP_KEEP : BC250_CPU_OP_RESET;

            if (keep) {
                Prepare(&d, old, new);
                CpuEscape(&d, BC250_CPU_OP_CANCEL, 0u, 0u, 0u);
                cancelled = device.Cpu.Applied;
            }
            Prepare(&d, old, new);
            wanted = keep ? device.Cpu.Applied : none;
            native_fault.Count = 0;
            CpuEscape(&d, op, 0u, 0u, 0u);
            writes = native_fault.Count;
            CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
            Restart();
            CHECK(Same(&device.Cpu.Stored, &wanted) && !native_log_has("never became healthy"));
            for (k = 0; k < (int)ARRAYSIZE(faults); k++)
                for (n = 1; n <= writes; n++)
                    for (when = 0; when < 2 * (int)ARRAYSIZE(healthy); when++, cases++) {
                        const struct bc250_cpu_settings *now = &device.Cpu.Stored;
                        const int health = when % (int)ARRAYSIZE(healthy);
                        BOOLEAN done;

                        blind = when / (int)ARRAYSIZE(healthy);
                        kept = Prepare(&d, old, new);
                        if (health == 1) CpuConfirm(&device, "start-health");   /* no mark is on the disk now */
                        Break(k, n);
                        native_fault.Blind = (BOOLEAN)blind;
                        reads = native_reads;
                        CpuEscape(&d, op, 0u, 0u, 0u);
                        CHECK(native_reads == reads);               /* a read can fail like the write before it */
                        done = d.Status == BC250_ESCAPE_STATUS_DONE;
                        said = device.Cpu.Stored;
                        if (!done && !faults[k].lasts) CHECK(Setting(L"CpuLastReason") == CPU_REASON_REGISTRY);
                        if (keep && !done) {
                            CHECK(device.Cpu.OnTrial);
                            CpuEscape(&d, BC250_CPU_OP_CANCEL, 0u, 0u, 0u);
                            CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && Same(&device.Cpu.Applied, &cancelled));
                        }
                        /* A start that becomes healthy after the request must not bless a half-written set. */
                        if (health == 2 && !NT_SUCCESS(faults[k].status)) {
                            memset(&native_fault, 0, sizeof(native_fault));
                            CpuConfirm(&device, "start-health");
                        }
                        Restart();
                        CHECK(Same(now, &kept) || Same(now, &wanted) || Same(now, &none));
                        /* Without an answer about the mark the state names no set that it is not sure of. */
                        if (!NT_SUCCESS(faults[k].status))
                            CHECK(Same(now, done ? &wanted : &said) || (blind && Same(&said, &none)));
                        if (native_failures != before) {
                            printf("  first failure: set %d to %d, %s, write %lu of %lu, healthy %s%s\n", old, new,
                                   faults[k].name, n, writes, healthy[health], blind ? ", blind" : "");
                            before = native_failures;
                        }
                    }
        }
    CpuStop(&device);
    printf("  %-31s %d cases: the next start has the old set, the new set or none\n", "interrupted_store", cases);
}

/* The core mask is sent only when its value and its mark are on the disk, and the reply names the mask of the next start.
 * A mark that is still there makes the next start drop the mask, and the reply says that too. */
static void test_a_refused_core_mask_store_sends_nothing(void)
{
    static const ULONG masks[] = { BC250_CPU_MASK_STOCK, BC250_CPU_MASK_FULL };
    BC250_ESCAPE_CPU d;
    int from, k;
    ULONG n;

    for (from = 0; from < 4; from++)                                /* the start is healthy already, or not yet */
        for (k = 1; k < (int)ARRAYSIZE(faults); k++)
            for (n = 1; n <= 4; n++) {
                const ULONG old = masks[from & 1], new = masks[!(from & 1)];
                unsigned int sent;

                Boot();
                Chip(1200u, 3500u);
                Load();
                CoresEscape(&d, old);
                CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
                CpuConfirm(&device, "start-health");
                sent = MaskSends(BC250_CPU_MASK_FULL);
                device.StartHealth.Ready = (BOOLEAN)(from >> 1);
                device.StartHealth.Generation = device.Cpu.Generation;
                Break(k, n);
                CoresEscape(&d, new);
                if (n == 1) CHECK(d.Status != BC250_ESCAPE_STATUS_DONE);
                if (d.Status != BC250_ESCAPE_STATUS_DONE) CHECK(MaskSends(BC250_CPU_MASK_FULL) == sent);
                CHECK(device.Cpu.CoreMask == (d.Status == BC250_ESCAPE_STATUS_DONE ? new : old));
                Restart();
                CHECK(device.Cpu.CoreMask == d.CoreMaskStored ||
                      ((d.Flags & BC250_CPU_FLAG_CORE_PENDING) != 0 && device.Cpu.CoreMask == BC250_CPU_MASK_STOCK));
                if (d.Status == BC250_ESCAPE_STATUS_DONE) CHECK(d.CoreMaskStored == new);
            }
    CpuStop(&device);
    printf("  %-31s a mask that is not on the disk is refused and not sent\n", "core_mask_store");
}

/* A start whose settings and core mask never became healthy drops both. When the disk fails during that drop, the start
 * after it must not run them unasked either, and a drop that ends leaves no mark behind. */
static void test_an_interrupted_drop_is_finished_by_the_next_start(void)
{
    BC250_ESCAPE_CPU d;
    int k, cases = 0;
    ULONG n, writes = 1;
    long before = native_failures;

    for (k = 0; k < (int)ARRAYSIZE(faults); k++)
        for (n = 1; n <= writes; n++, cases++) {
            Boot();
            Chip(1200u, 3500u);
            Load();
            Try(&d, 0);
            CpuEscape(&d, BC250_CPU_OP_KEEP, 0u, 0u, 0u);
            CoresEscape(&d, BC250_CPU_MASK_FULL);
            CpuConfirm(&device, "start-health");
            Restart();                                              /* runs both, and nothing confirms it */
            CHECK(device.Cpu.CoreMask == BC250_CPU_MASK_FULL && device.Cpu.Stored.max_given);
            CpuStop(&device);
            Chip(1200u, 3500u);
            Break(k, n);
            Load();                                                 /* drops both on a disk that fails */
            writes = max(writes, native_fault.Count);
            CHECK(device.Cpu.CoreMask == BC250_CPU_MASK_STOCK && !device.Cpu.Stored.max_given);
            memset(&native_fault, 0, sizeof(native_fault));
            CpuConfirm(&device, "start-health");                    /* a healthy start after the drop blesses nothing */
            native_firmware.writes = 0;
            Restart();
            CHECK(device.Cpu.CoreMask == BC250_CPU_MASK_STOCK && !device.Cpu.Stored.max_given);
            CHECK(MaskSends(BC250_CPU_MASK_FULL) == 0u);
            CHECK(Setting(L"CoreMask") == BC250_CPU_MASK_STOCK && Setting(L"CoreMaskPending") == MAXULONG);
            CHECK(Setting(L"CpuMaxMHz") == MAXULONG && Setting(L"CpuPending") == MAXULONG);
            if (native_failures != before) {
                printf("  first failure: %s, write %lu\n", faults[k].name, n);
                before = native_failures;
            }
        }
    CpuStop(&device);
    printf("  %-31s %d cases: the settings and the mask stay dropped\n", "interrupted_drop", cases);
}

/* The firmware refuses the mask, so the request fails. Neither a healthy start, nor an orderly end, nor a disk that fails
 * at the same time turns that into eight cores at the next start. */
static void test_a_mask_that_was_not_sent_never_comes_back(void)
{
    static const char *const ends[] = { "none", "healthy", "orderly" };
    BC250_ESCAPE_CPU d;
    int k, end;
    ULONG n;
    long before = native_failures;

    for (k = 0; k < (int)ARRAYSIZE(faults); k++)
        for (n = 1; n <= 7; n++)                                    /* 2 writes of the request, 4 of its withdrawal */
            for (end = 0; end < (int)ARRAYSIZE(ends); end++) {
                Boot();
                Chip(1200u, 3500u);
                Load();
                native_firmware.accept_writes = 0;
                Break(k, n);
                CoresEscape(&d, BC250_CPU_MASK_FULL);
                CHECK(d.Status != BC250_ESCAPE_STATUS_DONE && device.Cpu.CoreMask == BC250_CPU_MASK_STOCK);
                memset(&native_fault, 0, sizeof(native_fault));
                native_firmware.accept_writes = 1;
                if (end == 1) CpuConfirm(&device, "start-health");
                if (end == 2) SystemPower(TRUE);
                native_firmware.writes = 0;
                Restart();
                CHECK(device.Cpu.CoreMask == BC250_CPU_MASK_STOCK && MaskSends(BC250_CPU_MASK_FULL) == 0u);
                CHECK(Setting(L"CoreMaskPending") == MAXULONG);
                if (native_failures != before) {
                    printf("  first failure: %s, write %lu, end %s\n", faults[k].name, n, ends[end]);
                    before = native_failures;
                }
            }
    /* Asked again by a start that runs it already, confirmed or not: the error costs nothing. */
    for (end = 0; end < 2; end++) {
        Boot();
        Chip(1200u, 3500u);
        Load();
        CoresEscape(&d, BC250_CPU_MASK_FULL);
        if (end == 1) CpuConfirm(&device, "start-health");
        native_firmware.accept_writes = 0;
        CoresEscape(&d, BC250_CPU_MASK_FULL);
        CHECK(d.Status != BC250_ESCAPE_STATUS_DONE && d.CoreMaskStored == BC250_CPU_MASK_FULL);
        CHECK((Setting(L"CoreMaskPending") == MAXULONG) == (end == 1));
        native_firmware.accept_writes = 1;
        CpuConfirm(&device, "start-health");
        Restart();
        CHECK(device.Cpu.CoreMask == BC250_CPU_MASK_FULL && device.Cpu.CoreConfirmed);
    }
    CpuStop(&device);
    printf("  %-31s a mask that the firmware refused is not on the disk\n", "core_mask_refused");
}

/* ---- the reply of a write operation is one picture of the surface ----------------------------------- */
/* Every writer of this surface holds the surface lock, so the question is what a reply describes when the
 * surface changes while the reply is being built. native_between is the worker thread at the one moment it can
 * run: a spin lock that the escape takes with the surface lock free. A reply built at such a moment reads one
 * half of its fields before that change and the other half after it, and names a state that never existed.
 *
 * The change below moves both halves of the reply: the applied clock limit, which the surface lock owns, and the
 * revert counter, which SnapLock owns. */
static void WorkerMovesOn(void)
{
    device.Cpu.Applied.max_given = 1;
    device.Cpu.Applied.max_mhz = 3000u;
    device.Cpu.Snap.Reverts++;
}

static void test_the_reply_of_a_write_is_one_picture(void)
{
    BC250_ESCAPE_CPU d;
    D3DDDI_ESCAPEFLAGS flags;
    ULONG reverts;

    Reset();
    StartWith();
    device.Cpu.Enabled = TRUE;
    device.Cpu.Created = TRUE;
    device.Cpu.Start = BC250_CPU_START_PROVEN;
    device.Cpu.Applied.max_given = 1;
    device.Cpu.Applied.max_mhz = 3200u;
    device.Cpu.OnTrial = TRUE;                              /* KEEP needs a trial, and sends no message */
    device.Cpu.TrialDeadline = native_time + 10000ull * BC250_CPU_TRIAL_MS;
    reverts = device.Cpu.Snap.Reverts;
    memset(&d, 0, sizeof(d));
    memset(&flags, 0, sizeof(flags));
    flags.NoAdapterSynchronization = 1;
    d.AbiVersion = BC250_CPU_ABI;
    d.Op = BC250_CPU_OP_KEEP;
    d.ExpectedGeneration = device.Cpu.Generation;
    native_between = WorkerMovesOn;
    Request(&d, sizeof(d), TRUE, flags.Value);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
    /* The lock was held from the first refusal to the last byte of the reply, so the worker never ran inside it
     * and both halves of the reply describe the same moment. */
    CHECK(native_between == WorkerMovesOn);
    CHECK(d.AppliedMaxMHz == 3200u);
    CHECK(d.Reverts == reverts);
    native_between = NULL;
    printf("  %-31s applied %lu MHz and %lu reverts, from one moment\n", "write_reply_one_picture", d.AppliedMaxMHz,
           d.Reverts);
}

/* A READ holds no surface lock, so a change of the worker's can land right before or right after its spin lock. What
 * that lock owns is in the reply as it was before the change or as it was after it, and never a part of each. */
static void WorkerTakesTheNextStep(void)
{
    BC250_CPU_STATE *s = &device.Cpu;

    s->OnTrial = TRUE;
    s->TrialSerial++;
    s->TrialDeadline += 10000ull * 1000u;
    s->RevertOwed = !s->RevertOwed;
    s->Search.step++;
    s->Search.best++;
    s->Search.fail++;
    s->Search.tested++;
    s->Search.running = !s->Search.running;
    s->Snap.VoltageMv++;
    s->Snap.Reads++;
    s->Snap.RevertFailures++;
}

static void test_a_read_is_one_picture_of_its_lock(void)
{
    BC250_ESCAPE_CPU before, d, after;
    int first;

    for (first = 0; first < 2; first++) {
        Reset();
        device.Cpu.OnTrial = TRUE;
        device.Cpu.TrialDeadline = native_time + 10000ull * BC250_CPU_TRIAL_MS;
        CpuEscape(&before, BC250_CPU_OP_READ, 0, 0, 0);
        if (first) native_between = WorkerTakesTheNextStep;
        else native_after = WorkerTakesTheNextStep;
        CpuEscape(&d, BC250_CPU_OP_READ, 0, 0, 0);
        CHECK(native_between == NULL && native_after == NULL);
        CpuEscape(&after, BC250_CPU_OP_READ, 0, 0, 0);
        CHECK(after.TrialRemainingMs == before.TrialRemainingMs + 1000u && after.Reads == before.Reads + 1u);
        CHECK(memcmp(&d, first ? &after : &before, sizeof(d)) == 0);
    }
    printf("  %-31s a change before the lock, a change after it\n", "read_is_one_picture");
}

/* ---- the guided undervolt search ----------------------------------------------------------------------------- */

/* A loaded driver whose first search step is in the chip as a trial. The readback stands one step under the
 * baseline, so a step that holds asks for the next one. */
static void SearchBegin(BC250_ESCAPE_CPU *d)
{
    Boot();
    Chip(1200u, 3500u);
    Load();
    CHECK(InterlockedCompareExchange(&device.Cpu.JointReady, 0, 0) == 1);
    CpuEscape(d, BC250_CPU_OP_SEARCH_BEGIN, 0, 0, 0);
    CHECK(d->Status == BC250_ESCAPE_STATUS_DONE);
    CHECK((d->Flags & BC250_CPU_FLAG_SEARCHING) && (d->Flags & BC250_CPU_FLAG_ON_TRIAL) && d->SearchStep == 1u);
    CHECK(native_firmware.scale != 0);
    native_firmware.cpu_mv = 1299u;
}

static void SearchStep(BC250_ESCAPE_CPU *d, ULONG whea)
{
    D3DDDI_ESCAPEFLAGS flags;

    memset(d, 0, sizeof(*d));
    memset(&flags, 0, sizeof(flags));
    flags.HardwareAccess = 1;
    d->AbiVersion = BC250_CPU_ABI;
    d->Op = BC250_CPU_OP_SEARCH_STEP;
    d->WheaEvents = whea;
    d->ExpectedGeneration = device.Cpu.Generation;
    Request(d, sizeof(*d), TRUE, flags.Value);
}

/* A search walks inside one trial: the kernel's deadline takes every one of its steps back. So a trial that ends
 * ends the search too. A step after that end would judge settings that the chip no longer has, and would send the
 * next undervolt with no deadline over it. It would also keep the joint power arm out until a reset. */
static void test_a_search_ends_with_its_trial(void)
{
    static const char *const ends[] = { "cancel", "deadline", "keep", "refused step" };
    BC250_ESCAPE_CPU d;
    unsigned int end, scale, sequences;

    for (end = 0; end < sizeof(ends) / sizeof(ends[0]); end++) {
        SearchBegin(&d);
        switch (end) {
        case 0: CpuEscape(&d, BC250_CPU_OP_CANCEL, 0, 0, 0); break;
        case 1: native_time = device.Cpu.TrialDeadline; break;
        case 2: CpuEscape(&d, BC250_CPU_OP_KEEP, 0, 0, 0); break;
        default:
            native_firmware.accept_writes = 0;
            SearchStep(&d, 0);
            CHECK(d.Status == BC250_ESCAPE_STATUS_REFUSED);
            native_firmware.accept_writes = 1;
            break;
        }
        CpuThread(&device);                     /* the deadline, and the revert that a refused step owes */
        scale = native_firmware.scale;
        CpuEscape(&d, BC250_CPU_OP_READ, 0, 0, 0);
        CHECK(!(d.Flags & (BC250_CPU_FLAG_SEARCHING | BC250_CPU_FLAG_ON_TRIAL | BC250_CPU_FLAG_REVERT_OWED)));
        CHECK(InterlockedCompareExchange(&device.Cpu.JointReady, 0, 0) == 1);
        sequences = native_firmware.sequences;
        SearchStep(&d, 0);
        CHECK(d.Status == BC250_ESCAPE_STATUS_REFUSED && d.NtStatus == (ULONG)STATUS_INVALID_DEVICE_STATE);
        CHECK(native_firmware.scale == scale && native_firmware.sequences == sequences);
        printf("  %-31s after %s: scale %u, then %u\n", "search_ends_with_its_trial", ends[end], scale,
               native_firmware.scale);
        CpuStop(&device);
    }
}

/* A READ takes SnapLock and no other lock, so each field that it copies under that lock must be written under it.
 * The search runs here from its first step to the sign that stops it. */
static void test_what_a_read_copies_is_written_under_its_lock(void)
{
    BC250_CPU_STATE *s = &device.Cpu;
    BC250_ESCAPE_CPU d;

    SearchBegin(&d);
    CpuEscape(&d, BC250_CPU_OP_CANCEL, 0, 0, 0);
    NativeGuard(&s->SnapLock, &s->Search, sizeof(s->Search));
    NativeGuard(&s->SnapLock, &s->Snap, sizeof(s->Snap));
    NativeGuard(&s->SnapLock, &s->OnTrial, sizeof(s->OnTrial));
    NativeGuard(&s->SnapLock, &s->TrialDeadline, sizeof(s->TrialDeadline));
    NativeGuard(&s->SnapLock, &s->TrialSerial, sizeof(s->TrialSerial));
    NativeGuard(&s->SnapLock, &s->RevertOwed, sizeof(s->RevertOwed));
    NativeGuard(&s->SnapLock, &s->LeftoverOwed, sizeof(s->LeftoverOwed));
    native_firmware.cpu_mv = 1300u;
    CpuEscape(&d, BC250_CPU_OP_SEARCH_BEGIN, 0, 0, 0);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.SearchStep == 1u && d.SearchTested == 0);
    native_firmware.cpu_mv = 1290u;
    SearchStep(&d, 0);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && (d.Flags & BC250_CPU_FLAG_SEARCHING));
    CHECK(d.SearchStep == 2u && d.SearchBest == 1u && d.SearchTested == 1u && d.SearchFail == 0);
    native_firmware.cpu_mv = 1280u;
    SearchStep(&d, 1u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
    CHECK(!(d.Flags & (BC250_CPU_FLAG_SEARCHING | BC250_CPU_FLAG_ON_TRIAL)) && native_firmware.scale == 0);
    CHECK(d.SearchBest == 1u && d.SearchTested == 2u && d.SearchFail == BC250_CPU_FAIL_WHEA);
    CpuEscape(&d, BC250_CPU_OP_READ, 0, 0, 0);
    CHECK(d.SearchBest == 1u && d.SearchTested == 2u && d.SearchFail == BC250_CPU_FAIL_WHEA);
    native_guards = 0;
    CpuStop(&device);
    printf("  %-31s best step %lu of %lu tested, sign %lu\n", "search_state_under_its_lock", d.SearchBest,
           d.SearchTested, d.SearchFail);
}

/* ---- the requests that the driver refuses ------------------------------------------------------------------- */

/* Everything that a request can change, besides its reply: the adapter, the chip and both stores. Keep copies it. The
 * answer is 1 when all of it is still as in that copy. */
static int World(int keep)
{
    static unsigned char copy[sizeof(device) + sizeof(native_firmware) + sizeof(native_settings) +
                              sizeof(native_volatile) + sizeof(native_fault) + sizeof(native_lines)];
    const struct { const void *at; size_t size; } part[] = {
        { &device, sizeof(device) }, { &native_firmware, sizeof(native_firmware) },
        { native_settings, sizeof(native_settings) }, { native_volatile, sizeof(native_volatile) },
        { &native_fault, sizeof(native_fault) }, { &native_lines, sizeof(native_lines) },
    };
    size_t i, at = 0;
    int same = 1;

    for (i = 0; i < sizeof(part) / sizeof(part[0]); at += part[i++].size)
        if (keep) memcpy(copy + at, part[i].at, part[i].size);
        else same &= memcmp(copy + at, part[i].at, part[i].size) == 0;
    return same;
}

/* Every operation, from an administrator and from another caller, with each flag word that is one bit away from a
 * right one, and with one thing wrong at a time. A refused request gets its status and changes nothing else, not even
 * in its buffer. A buffer of another size is not read either: there is none behind that request. The start has a trial
 * and a search, so each operation has something to change. */
static void test_a_refused_request_does_nothing(void)
{
    enum { NOTHING, OLD_ABI, NEW_ABI, RESERVED_0, RESERVED_1, SHORT_BUFFER, LONG_BUFFER, REMOVED, WRONGS };
    enum { SOFTWARE = 1, HARDWARE = 2 };
    /* The flag words of each operation. The last one is no operation. */
    static const unsigned char words[BC250_CPU_OP_SEARCH_STEP + 2u] = {
        SOFTWARE, HARDWARE, HARDWARE, SOFTWARE | HARDWARE, HARDWARE, HARDWARE, HARDWARE, HARDWARE, HARDWARE, 0
    };
    const ULONG pattern = 0xA5A5A5A5u;
    D3DDDI_ESCAPEFLAGS right[2];
    BC250_ESCAPE_CPU d, want;
    unsigned int op, wrong, admin, base, bit, served = 0, refused = 0;

    memset(right, 0, sizeof(right));
    right[0].NoAdapterSynchronization = 1;
    right[1].HardwareAccess = 1;
    SearchBegin(&d);
    for (op = 0; op < sizeof(words); op++)
    for (wrong = 0; wrong < WRONGS; wrong++)
    for (admin = 0; admin < 2; admin++)
    for (base = 0; base < 2; base++)
    for (bit = 0; bit <= 32; bit++) {
        const ULONG flags = right[base].Value ^ (bit < 32 ? 1u << bit : 0u);
        const ULONG size = sizeof(d) + (wrong == LONG_BUFFER ? 4u : 0u) - (wrong == SHORT_BUFFER ? 4u : 0u);
        ULONG status = STATUS_SUCCESS;

        memset(&d, 0, sizeof(d));
        d.AbiVersion = wrong == OLD_ABI ? BC250_CPU_ABI - 1u : wrong == NEW_ABI ? BC250_CPU_ABI + 1u : BC250_CPU_ABI;
        d.Op = op;
        d.Given = BC250_CPU_GIVEN_MAX;
        d.MaxMHz = 3000u;
        d.CoreMask = 119u;
        d.ExpectedGeneration = device.Cpu.Generation;
        d.Reserved[0] = wrong == RESERVED_0;
        d.Reserved[1] = wrong == RESERVED_1;
        d.Version = d.Status = d.NtStatus = d.Flags = d.Error = d.Reads = pattern;
        want = d;

        if ((wrong >= OLD_ABI && wrong <= RESERVED_1) || !(((words[op] & SOFTWARE) && flags == right[0].Value) ||
                                                           ((words[op] & HARDWARE) && flags == right[1].Value)))
            status = (ULONG)STATUS_INVALID_PARAMETER;
        else if (op != BC250_CPU_OP_READ && !admin) status = (ULONG)STATUS_ACCESS_DENIED;
        else if (wrong == REMOVED) status = (ULONG)STATUS_DELETE_PENDING;

        World(1);
        native_rundown = wrong != REMOVED;
        Request(size == sizeof(d) ? &d : NULL, size, (BOOLEAN)admin, flags);
        native_rundown = 1;
        if (status == STATUS_SUCCESS && size == sizeof(d)) {
            CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.NtStatus == STATUS_SUCCESS);
            CHECK(d.Reads == device.Cpu.Snap.Reads && d.Generation == device.Cpu.Generation);
            served++;
            CpuStop(&device);
            SearchBegin(&d);
            continue;
        }
        if (size == sizeof(d)) {
            want.Version = BC250_KMD_VERSION;
            want.Status = status == (ULONG)STATUS_ACCESS_DENIED ? BC250_ESCAPE_STATUS_NOT_ADMIN
                                                                : BC250_ESCAPE_STATUS_REFUSED;
            want.NtStatus = status;
            want.Flags = want.Error = 0;
        }
        CHECK(memcmp(&d, &want, sizeof(d)) == 0);
        CHECK(World(0));
        refused++;
    }
    CpuStop(&device);
    CHECK(served == 2u + 2u + 7u);          /* READ from both callers, KEEP with both words, the other seven */
    printf("  %-31s %u served, %u refused\n", "refused_request_does_nothing", served, refused);
}

/* Each field of a reply has one source. Every number of the surface is different here, so a field that comes from
 * another source, or from none, shows. Then each value that is not given, and each flag alone. The READ that asks for
 * them changes nothing. */
static void test_each_field_of_a_reply_has_its_source(void)
{
    BC250_CPU_STATE *s = &device.Cpu;
    BC250_ESCAPE_CPU d, want;
    ULONG next = 1000u, i;

#define FROM(field, source) do { (source) = next; want.field = next++; } while (0)
    Reset();
    device.FullWddm = FALSE;
    memset(&want, 0, sizeof(want));
    want.AbiVersion = BC250_CPU_ABI;
    want.Version = BC250_KMD_VERSION;
    want.Status = BC250_ESCAPE_STATUS_DONE;
    want.Given = 5u;
    FROM(MaxMHz, s->Applied.max_mhz);
    FROM(UvSteps, s->Applied.uv_steps);
    FROM(TempC, s->Applied.temp_c);
    want.AppliedMaxMHz = want.MaxMHz;
    want.AppliedUvSteps = want.UvSteps;
    want.AppliedTempC = want.TempC;
    FROM(StoredMaxMHz, s->Stored.max_mhz);
    FROM(StoredUvSteps, s->Stored.uv_steps);
    FROM(StoredTempC, s->Stored.temp_c);
    FROM(BaselineMaxMHz, s->Baseline.max_mhz);
    FROM(BaselineUvSteps, s->Baseline.uv_steps);
    FROM(BaselineTempC, s->Baseline.temp_c);
    FROM(TrialMs, s->TrialMs);
    FROM(Serial, s->TrialSerial);
    FROM(Cores, s->Cores);
    FROM(Threads, s->Threads);
    FROM(CoreMask, s->CoreMaskInForce);
    FROM(CoreMaskStored, s->CoreMaskStored);
    s->CoreMask = next++;                   /* what this start asks for is in no field */
    FROM(VoltageMv, s->Snap.VoltageMv);
    FROM(GpuVoltageMv, s->Snap.GpuVoltageMv);
    FROM(CapC, s->Snap.CapC);
    FROM(Features, s->Snap.Features);
    for (i = 0; i < BC250_CPU_CORE_SLOTS; i++) {
        FROM(CoreMHz[i], s->Snap.CoreMHz[i]);
        FROM(PstateMHz[i], s->Snap.PstateMHz[i]);
    }
    FROM(LastQueue, s->Snap.LastQueue);
    FROM(LastMessage, s->Snap.LastMessage);
    FROM(LastStatus, s->Snap.LastStatus);
    FROM(LastParameter, s->Snap.LastParameter);
    s->Snap.TemperatureMc = want.TemperatureMc = -(LONG)next++;
    FROM(SearchStep, s->Search.step);
    FROM(SearchBest, s->Search.best);
    FROM(SearchFail, s->Search.fail);
    FROM(SearchTested, s->Search.tested);
    FROM(Reads, s->Snap.Reads);
    FROM(Writes, s->Snap.Writes);
    FROM(Refusals, s->Snap.Refusals);
    FROM(Reverts, s->Snap.Reverts);
    FROM(RevertRetries, s->Snap.RevertRetries);
    FROM(RevertFailures, s->Snap.RevertFailures);
#undef FROM
    s->Generation = want.Generation = want.ExpectedGeneration = 0x100000000ull + next++;
    s->TrialDeadline = native_time + 10000ull * next;
    {
        int *const given[9] = {
            &s->Applied.max_given, &s->Applied.uv_given, &s->Applied.temp_given,
            &s->Stored.max_given, &s->Stored.uv_given, &s->Stored.temp_given,
            &s->Baseline.max_given, &s->Baseline.uv_given, &s->Baseline.temp_given
        };
        ULONG *const field[9] = {
            &want.AppliedMaxMHz, &want.AppliedUvSteps, &want.AppliedTempC,
            &want.StoredMaxMHz, &want.StoredUvSteps, &want.StoredTempC,
            &want.BaselineMaxMHz, &want.BaselineUvSteps, &want.BaselineTempC
        };
        ULONG value[9], missing, trial;

        for (i = 0; i < 9; i++) value[i] = *field[i];
        for (missing = 0; missing < 512u; missing++)
        for (trial = 0; trial < 2; trial++) {
            for (i = 0; i < 9; i++) {
                *given[i] = !(missing >> i & 1u);
                *field[i] = *given[i] ? value[i] : 0;
            }
            want.MaxMHz = want.AppliedMaxMHz;
            want.UvSteps = want.AppliedUvSteps;
            want.TempC = want.AppliedTempC;
            s->OnTrial = (BOOLEAN)trial;
            want.TrialRemainingMs = trial ? next : 0;
            want.Flags = ((missing >> 3 & 7u) != 7u ? BC250_CPU_FLAG_STORED : 0) | (trial ? BC250_CPU_FLAG_ON_TRIAL : 0);
            World(1);
            CpuEscape(&d, BC250_CPU_OP_READ, 5u, 1u, 2u);
            CHECK(memcmp(&d, &want, sizeof(d)) == 0 && World(0));
        }
    }

#define FLAGS(change, bits) do { \
        Reset(); \
        device.FullWddm = FALSE; \
        change; \
        World(1); \
        CpuEscape(&d, BC250_CPU_OP_READ, 0u, 0u, 0u); \
        CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.Flags == (bits) && World(0)); \
    } while (0)
    FLAGS((void)0, 0u);
    FLAGS(device.FullWddm = TRUE, BC250_CPU_FLAG_VALID);
    FLAGS(s->Mark = BC250_CPU_MARK_PENDING, BC250_CPU_FLAG_PENDING);
    FLAGS(s->Mark = BC250_CPU_MARK_WITHDRAWN, 0u);
    FLAGS(s->Confirmed = TRUE, BC250_CPU_FLAG_CONFIRMED);
    FLAGS(s->Start = BC250_CPU_START_OWED, 0u);
    FLAGS(s->Start = BC250_CPU_START_MISSED, 0u);
    FLAGS(s->Start = BC250_CPU_START_PROVEN, BC250_CPU_FLAG_QUEUE3_PROVEN);
    FLAGS(s->Enabled = TRUE, BC250_CPU_FLAG_TUNE_ON);
    FLAGS(s->CoreMark = BC250_CPU_MARK_PENDING, BC250_CPU_FLAG_CORE_PENDING);
    FLAGS(s->CoreMark = BC250_CPU_MARK_WITHDRAWN, 0u);
    FLAGS(s->CoreConfirmed = TRUE, BC250_CPU_FLAG_CORE_CONFIRMED);
    FLAGS(s->BaselineValid = TRUE, 0u);
    FLAGS(s->BaselineRead.boost_given = 1, 0u);
    FLAGS(s->BaselineValid = TRUE; s->BaselineRead.boost_given = 1, BC250_CPU_FLAG_BOOST_KNOWN);
    FLAGS(s->WideUvActive = 1, BC250_CPU_FLAG_WIDE_UV);
    FLAGS(s->OnTrial = TRUE, BC250_CPU_FLAG_ON_TRIAL);
    FLAGS(s->Search.running = 1, BC250_CPU_FLAG_SEARCHING);
    FLAGS(s->RevertOwed = TRUE, BC250_CPU_FLAG_REVERT_OWED);
    FLAGS(s->LeftoverOwed = TRUE, BC250_CPU_FLAG_REVERT_OWED);
    FLAGS(s->Snap.TemperatureValid = TRUE, BC250_CPU_FLAG_TEMP_VALID);
#undef FLAGS
    printf("  %-31s each number, each value not given, each flag\n", "reply_fields_and_sources");
}

/* A write of an administrator with the right flags. In has the fields that the operation reads. The worker's event is
 * clear before it, and only the lines of this request are in the log. */
static void Write(BC250_ESCAPE_CPU *d, ULONG op, const BC250_ESCAPE_CPU *in)
{
    D3DDDI_ESCAPEFLAGS flags;

    *d = *in;
    memset(&flags, 0, sizeof(flags));
    flags.HardwareAccess = 1;
    d->AbiVersion = BC250_CPU_ABI;
    d->Op = op;
    d->ExpectedGeneration += device.Cpu.Generation;
    device.Cpu.Wake.Signalled = 0;
    native_lines = 0;
    Request(d, sizeof(*d), TRUE, flags.Value);
    /* The worker and the governor look at the surface again after each write, also after a refused one. */
    CHECK(device.Cpu.Wake.Signalled == 1);
    CHECK((d->Status == BC250_ESCAPE_STATUS_DONE) == !native_log_has("refused"));
    CHECK(((d->Flags & BC250_CPU_FLAG_BUSY) != 0) == (d->NtStatus == (ULONG)STATUS_DEVICE_BUSY));
}

/* Each input of a request reaches the rule that it is for. */
static void test_each_input_of_a_request_counts(void)
{
    const BC250_ESCAPE_CPU nothing = {0};
    BC250_ESCAPE_CPU d, in;
    ULONG serial;
    int writes;

    /* Another start: the trial goes on. */
    SearchBegin(&d);
    CHECK(device.Cpu.Search.max_steps == BC250_CPU_SEARCH_MAX_STEPS);
    CHECK(InterlockedCompareExchange(&device.Cpu.JointReady, 0, 0) == 0);
    in = nothing;
    in.ExpectedGeneration = 1u;
    Write(&d, BC250_CPU_OP_CANCEL, &in);
    CHECK(d.NtStatus == (ULONG)STATUS_RETRY && (d.Flags & BC250_CPU_FLAG_ON_TRIAL));
    Write(&d, BC250_CPU_OP_CANCEL, &nothing);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && !(d.Flags & BC250_CPU_FLAG_ON_TRIAL));
    CHECK(InterlockedCompareExchange(&device.Cpu.JointReady, 0, 0) == 1);
    writes = (int)native_firmware.writes;
    Write(&d, BC250_CPU_OP_CANCEL, &nothing);               /* there is no trial any more */
    CHECK(d.NtStatus == (ULONG)STATUS_INVALID_DEVICE_STATE && (int)native_firmware.writes == writes);

    /* A readback asks the chip and leaves a proven start proven. */
    Write(&d, BC250_CPU_OP_READBACK, &nothing);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && (d.Flags & BC250_CPU_FLAG_QUEUE3_PROVEN));

    /* An undervolt, and then a clock limit alone, which keeps it: for a time that the caller names and for the
     * default time. */
    in = nothing;
    in.Given = BC250_CPU_GIVEN_UV;
    in.UvSteps = 4u;
    Write(&d, BC250_CPU_OP_SET, &in);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.AppliedUvSteps == 4u);
    serial = d.Serial;
    in = nothing;
    in.Given = BC250_CPU_GIVEN_MAX;
    in.MaxMHz = 3000u;
    in.TrialMs = BC250_CPU_TRIAL_MIN_MS + 1u;
    Write(&d, BC250_CPU_OP_SET, &in);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.AppliedMaxMHz == 3000u && d.AppliedUvSteps == 4u);
    CHECK(device.Cpu.TrialDeadline == native_time + 10000ull * in.TrialMs);
    CHECK(d.Serial == serial + 1u && d.TrialRemainingMs == in.TrialMs);
    CHECK(InterlockedCompareExchange(&device.Cpu.JointReady, 0, 0) == 0);
    in.TrialMs = 0;
    Write(&d, BC250_CPU_OP_SET, &in);
    CHECK(device.Cpu.TrialDeadline == native_time + 10000ull * device.Cpu.TrialMs);
    /* A time outside the limits becomes the nearest limit. */
    in.TrialMs = BC250_CPU_TRIAL_MAX_MS + 1u;
    Write(&d, BC250_CPU_OP_SET, &in);
    CHECK(device.Cpu.TrialDeadline == native_time + 10000ull * BC250_CPU_TRIAL_MAX_MS);
    in.TrialMs = 1u;
    Write(&d, BC250_CPU_OP_SET, &in);
    CHECK(device.Cpu.TrialDeadline == native_time + 10000ull * BC250_CPU_TRIAL_MIN_MS);
    native_time += 10000ull * 4000u;
    CpuEscape(&d, BC250_CPU_OP_READ, 0u, 0u, 0u);
    CHECK(d.TrialRemainingMs == BC250_CPU_TRIAL_MIN_MS - 4000u);
    native_time += 10000ull * BC250_CPU_TRIAL_MIN_MS;
    CpuEscape(&d, BC250_CPU_OP_READ, 0u, 0u, 0u);
    CHECK((d.Flags & BC250_CPU_FLAG_ON_TRIAL) && d.TrialRemainingMs == 0);
    CpuStop(&device);

    /* A search of a named length: the last step ends it. */
    SearchBegin(&d);
    Write(&d, BC250_CPU_OP_CANCEL, &nothing);
    native_firmware.cpu_mv = 1300u;
    in = nothing;
    in.UvSteps = BC250_CPU_SEARCH_MAX_STEPS + 1u;
    Write(&d, BC250_CPU_OP_SEARCH_BEGIN, &in);
    CHECK(d.NtStatus == (ULONG)STATUS_INVALID_PARAMETER);
    CHECK(!(d.Flags & (BC250_CPU_FLAG_SEARCHING | BC250_CPU_FLAG_ON_TRIAL)));
    in.UvSteps = 1u;
    Write(&d, BC250_CPU_OP_SEARCH_BEGIN, &in);
    CHECK((d.Flags & BC250_CPU_FLAG_SEARCHING) && device.Cpu.Search.max_steps == 1u);
    native_firmware.cpu_mv = 1290u;
    Write(&d, BC250_CPU_OP_SEARCH_STEP, &nothing);
    CHECK(!(d.Flags & BC250_CPU_FLAG_SEARCHING) && d.SearchBest == 1u && d.SearchFail == BC250_CPU_FAIL_NONE);

    /* The clock that a loaded core must reach: the limit in the chip, or else the top of the firmware's own table. */
    Write(&d, BC250_CPU_OP_SEARCH_BEGIN, &nothing);
    CHECK(device.Cpu.Search.baseline_mhz == 3200u);
    Write(&d, BC250_CPU_OP_CANCEL, &nothing);
    device.Cpu.BaselineValid = FALSE;
    Write(&d, BC250_CPU_OP_SEARCH_BEGIN, &nothing);
    CHECK(device.Cpu.Search.baseline_mhz == 0);
    Write(&d, BC250_CPU_OP_CANCEL, &nothing);
    device.Cpu.BaselineValid = TRUE;
    in = nothing;
    in.Given = BC250_CPU_GIVEN_MAX;
    in.MaxMHz = 3000u;
    Write(&d, BC250_CPU_OP_SET, &in);
    Write(&d, BC250_CPU_OP_SEARCH_BEGIN, &nothing);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && device.Cpu.Search.baseline_mhz == 3000u);
    CpuStop(&device);

    /* A step that computed something wrong, and one whose loaded cores stay under their clock. */
    SearchBegin(&d);
    in = nothing;
    in.ChecksumErrors = 1u;
    Write(&d, BC250_CPU_OP_SEARCH_STEP, &in);
    CHECK(d.SearchFail == BC250_CPU_FAIL_CHECKSUM && native_firmware.scale == 0);
    CpuStop(&device);
    SearchBegin(&d);
    Chip(1200u, 1200u);
    in = nothing;
    in.Loaded = 1u;
    Write(&d, BC250_CPU_OP_SEARCH_STEP, &in);
    CHECK(d.SearchFail == BC250_CPU_FAIL_STRETCH && native_firmware.scale == 0);
    CpuStop(&device);
    /* The same clocks without a load are no sign, and a chip that does not answer ends no search. */
    SearchBegin(&d);
    Chip(1200u, 1200u);
    native_firmware.refuse_getters = 1;
    Write(&d, BC250_CPU_OP_SEARCH_STEP, &nothing);
    CHECK(d.NtStatus == (ULONG)STATUS_IO_DEVICE_ERROR && (d.Flags & BC250_CPU_FLAG_SEARCHING) && d.SearchTested == 0);
    native_firmware.refuse_getters = 0;
    Write(&d, BC250_CPU_OP_SEARCH_STEP, &nothing);
    CHECK((d.Flags & BC250_CPU_FLAG_SEARCHING) && d.SearchStep == 2u && d.SearchFail == BC250_CPU_FAIL_NONE);
    CpuStop(&device);
    printf("  %-31s start, trial time, steps, checksum, load\n", "each_input_counts");
}

/* The gate under the lock. No write reaches the chip while the adapter is on its way out of D0, on a surface that is
 * off, or for another start. The first reason in the order of the gate is the answer. And a request that needs the
 * operator's own limits waits until the joint power arm's cap is out. */
static void test_a_write_waits_for_the_chip(void)
{
    const BC250_ESCAPE_CPU nothing = {0};
    static const struct { int other_start, enabled, created, down; NTSTATUS status; } gate[] = {
        { 1, 0, 1, 1, STATUS_RETRY },
        { 0, 0, 1, 1, STATUS_INVALID_DEVICE_STATE },
        { 0, 1, 0, 0, STATUS_INVALID_DEVICE_STATE },
        { 0, 1, 1, 1, STATUS_DEVICE_NOT_READY },
    };
    BC250_ESCAPE_CPU d, in;
    unsigned int op, i;

    SearchBegin(&d);
    for (i = 0; i < sizeof(gate) / sizeof(gate[0]); i++)
    for (op = 0; op <= BC250_CPU_OP_SEARCH_STEP; op++) {
        const struct bc250_cpu_settings applied = device.Cpu.Applied;
        unsigned char chip[sizeof(native_firmware)];

        if (op == BC250_CPU_OP_READ) continue;
        memcpy(chip, &native_firmware, sizeof(chip));
        in = nothing;
        in.Given = BC250_CPU_GIVEN_MAX;
        in.MaxMHz = 3000u;
        in.CoreMask = 119u;
        in.ExpectedGeneration = (ULONG64)gate[i].other_start;
        device.Cpu.Enabled = (BOOLEAN)gate[i].enabled;
        device.Cpu.Created = (BOOLEAN)gate[i].created;
        device.Dpm.Paused = gate[i].down;
        Write(&d, op, &in);
        CHECK(d.NtStatus == (ULONG)gate[i].status);
        CHECK(memcmp(chip, &native_firmware, sizeof(chip)) == 0);
        CHECK(memcmp(&applied, &device.Cpu.Applied, sizeof(applied)) == 0);
        CHECK((d.Flags & BC250_CPU_FLAG_SEARCHING) && (d.Flags & BC250_CPU_FLAG_ON_TRIAL));
    }
    device.Cpu.Enabled = device.Cpu.Created = TRUE;
    device.Dpm.Paused = 0;
    CpuStop(&device);

    /* The arm's cap is in the chip, and the chip takes no write: the cap cannot go. */
    Boot();
    Chip(1200u, 3500u);
    Load();
    InterlockedExchange(&device.Cpu.JointWantMHz, 2800);
    CpuLock(&device.Cpu);
    CpuJointService(&device);
    CpuUnlock(&device.Cpu);
    CHECK(device.Cpu.JointAppliedMHz == 2800 && native_firmware.limit_mhz == 2800u);
    for (op = 0; op <= BC250_CPU_OP_SEARCH_STEP; op++) {
        if (op != BC250_CPU_OP_SET && op != BC250_CPU_OP_RESET && op != BC250_CPU_OP_SEARCH_BEGIN) continue;
        in = nothing;
        in.Given = BC250_CPU_GIVEN_MAX;
        in.MaxMHz = 3000u;
        /* A start that is not proven, and then settings that an earlier start left. Both are answers of their own, and
         * the cap stays for as long as one of them holds the request back. */
        device.Cpu.LeftoverOwed = TRUE;
        device.Cpu.Start = BC250_CPU_START_OWED;
        Write(&d, op, &in);
        CHECK(d.NtStatus == (ULONG)STATUS_DEVICE_NOT_READY && d.Error == BC250_CPU_OK);
        CHECK(device.Cpu.JointAppliedMHz == 2800 && native_firmware.limit_mhz == 2800u);
        device.Cpu.Start = BC250_CPU_START_PROVEN;
        Write(&d, op, &in);
        CHECK(d.NtStatus == (ULONG)STATUS_INVALID_DEVICE_STATE && d.Error == BC250_CPU_ERROR_LEFTOVER);
        CHECK(device.Cpu.JointAppliedMHz == 2800 && native_firmware.limit_mhz == 2800u);
        device.Cpu.LeftoverOwed = FALSE;
        native_firmware.accept_writes = 0;
        Write(&d, op, &in);
        CHECK(d.NtStatus == (ULONG)STATUS_DEVICE_BUSY);
        CHECK(!(d.Flags & (BC250_CPU_FLAG_SEARCHING | BC250_CPU_FLAG_ON_TRIAL)));
        CHECK(device.Cpu.JointAppliedMHz == 2800 && native_firmware.limit_mhz == 2800u);
    }
    native_firmware.accept_writes = 1;
    Write(&d, BC250_CPU_OP_SET, &in);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.AppliedMaxMHz == 3000u);
    CHECK(device.Cpu.JointAppliedMHz == 0 && native_firmware.limit_mhz == 3000u);
    CpuStop(&device);
    printf("  %-31s the adapter on its way down, the joint arm's cap\n", "write_waits_for_the_chip");
}

/* The way back of a trial is what was applied before the first change, also when changes follow each other, and also
 * when the chip refuses a part of one. A request outside the limits does not touch the trial that runs. */
static void test_a_trial_ends_at_the_settings_before_it(void)
{
    static const ULONG message[2] = { BC250_CPU_MSG_SET_MAX_MHZ, BC250_CPU_MSG_SET_CURVE_SCALE };
    const ULONG both = BC250_CPU_GIVEN_MAX | BC250_CPU_GIVEN_UV;
    BC250_ESCAPE_CPU d;
    unsigned int way, i;
    ULONG serial, reverts;
    int writes;

    Boot();
    Chip(1200u, 3500u);
    Load();
    CpuEscape(&d, BC250_CPU_OP_SET, both, 3000u, 2u);
    CpuEscape(&d, BC250_CPU_OP_KEEP, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && !(d.Flags & BC250_CPU_FLAG_ON_TRIAL));
    /* The trial is kept, so there is nothing to cancel: what was before it does not come back. */
    CHECK(!Same(&device.Cpu.TrialBefore, &device.Cpu.Applied));
    reverts = d.Reverts;
    writes = native_firmware.writes;
    CpuEscape(&d, BC250_CPU_OP_CANCEL, 0u, 0u, 0u);
    CHECK(d.NtStatus == (ULONG)STATUS_INVALID_DEVICE_STATE && d.Reverts == reverts && native_firmware.writes == writes);
    CHECK(d.AppliedMaxMHz == 3000u && d.AppliedUvSteps == 2u);
    for (way = 0; way < 4; way++) {
        memset(&device.Cpu.TrialBefore, 0, sizeof(device.Cpu.TrialBefore));     /* nothing from the trial before */
        if (way != 1) CpuEscape(&d, BC250_CPU_OP_SET, both, 2800u, 3u);
        if (way == 2) CpuEscape(&d, BC250_CPU_OP_SET, both, 2900u, 4u);
        if (way & 1) CpuEscape(&d, BC250_CPU_OP_SEARCH_BEGIN, 0u, 0u, 0u);
        CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && (d.Flags & BC250_CPU_FLAG_ON_TRIAL));
        CpuEscape(&d, BC250_CPU_OP_CANCEL, 0u, 0u, 0u);
        CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.AppliedMaxMHz == 3000u && d.AppliedUvSteps == 2u);
        CHECK(native_firmware.limit_mhz == 3000u && native_firmware.scale == bc250_cpu_scale_argument(2u));
    }
    for (i = 0; i < 3; i++) {
        native_firmware.refuse_setter = message[i > 0];
        serial = device.Cpu.TrialSerial;
        CpuEscape(&d, i == 2 ? BC250_CPU_OP_SEARCH_BEGIN : BC250_CPU_OP_SET, both, 2800u, 3u);
        native_firmware.refuse_setter = 0;
        CHECK(d.Status == BC250_ESCAPE_STATUS_REFUSED);
        CHECK(d.Serial == serial + 1u);     /* the way back alone: no trial began */
        CpuThread(&device);                 /* a way back that the chip refused is the worker's */
        CpuEscape(&d, BC250_CPU_OP_READ, 0u, 0u, 0u);
        CHECK(!(d.Flags & (BC250_CPU_FLAG_ON_TRIAL | BC250_CPU_FLAG_SEARCHING)));
        CHECK(d.AppliedMaxMHz == 3000u && d.AppliedUvSteps == 2u);
        CHECK(native_firmware.limit_mhz == 3000u && native_firmware.scale == bc250_cpu_scale_argument(2u));
    }
    CpuEscape(&d, BC250_CPU_OP_SET, both, 2800u, 2u);
    CpuEscape(&d, BC250_CPU_OP_SET, both, BC250_CPU_MAX_MHZ_LAB, BC250_CPU_LAB_MIN_UV_STEPS);
    CHECK(d.NtStatus == (ULONG)STATUS_INVALID_PARAMETER && d.Error == BC250_CPU_ERROR_CLOCK);
    CHECK((d.Flags & BC250_CPU_FLAG_ON_TRIAL) && d.AppliedMaxMHz == 2800u);
    CpuEscape(&d, BC250_CPU_OP_SET, both, 2800u, BC250_CPU_UV_MAX_STEPS + 1u);
    CHECK(d.NtStatus == (ULONG)STATUS_INVALID_PARAMETER && d.Error == BC250_CPU_ERROR_UV);
    CHECK((d.Flags & BC250_CPU_FLAG_ON_TRIAL) && d.AppliedMaxMHz == 2800u && native_firmware.limit_mhz == 2800u);
    /* The same two requests on a start whose own limits are wider. */
    device.Cpu.Lab = TRUE;
    CpuEscape(&d, BC250_CPU_OP_SET, both, BC250_CPU_MAX_MHZ_LAB, BC250_CPU_LAB_MIN_UV_STEPS);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.AppliedMaxMHz == BC250_CPU_MAX_MHZ_LAB);
    device.Cpu.Lab = FALSE;
    device.Cpu.WideUv = TRUE;
    CpuEscape(&d, BC250_CPU_OP_SET, both, 2800u, BC250_CPU_UV_MAX_STEPS + 1u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.AppliedUvSteps == BC250_CPU_UV_MAX_STEPS + 1u);
    CpuStop(&device);
    printf("  %-31s cancel, chain, search, refused part, bad request\n", "trial_ends_at_what_was_before");
}

/* A KEEP names the trial that it keeps. A person sees one trial and presses keep; a second writer, or a step of the
 * guided search, puts other settings in the chip before the request reaches the driver. Without the name in the
 * request the keep stores settings that nobody confirmed. The name travels in Serial, which every other operation
 * only answers, and is compared in the acquisition that reads whether a trial runs at all, so that no change can
 * come between the comparison and the store. A caller that names no trial sends 0 and keeps the older behaviour. */
static void test_a_keep_names_its_trial(void)
{
    const BC250_ESCAPE_CPU nothing = {0};
    BC250_ESCAPE_CPU d, in;
    ULONG mine, step;
    unsigned int i;

    Boot();
    Chip(1200u, 3500u);
    Load();

    /* The trial that a caller read and showed, and the one that a second writer puts in its place. */
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3000u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
    mine = d.Serial;
    CHECK(mine != 0);                                       /* a trial that runs always has a name */
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 2900u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.Serial != mine);
    in = nothing;
    in.Serial = mine;
    Write(&d, BC250_CPU_OP_KEEP, &in);
    CHECK(d.NtStatus == (ULONG)STATUS_RETRY && (d.Flags & BC250_CPU_FLAG_ON_TRIAL));
    CHECK(Setting(L"CpuMaxMHz") == MAXULONG);               /* the store did not start */
    CHECK(d.Serial != mine);                                /* the answer names the trial that runs now */

    /* The same keep, by the name of the trial that runs, stores it. The keep ends that trial in the chip, so the
     * serial moves on. Here the two surfaces differ: a kept curve stays active and holds its serial. */
    in.Serial = d.Serial;
    mine = d.Serial;
    Write(&d, BC250_CPU_OP_KEEP, &in);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && Setting(L"CpuMaxMHz") == 2900u);
    CHECK(d.Serial != mine && d.Serial != 0 && !(d.Flags & BC250_CPU_FLAG_ON_TRIAL));
    /* A second keep of the same name: no trial runs, so the comparison of the serial never happens. */
    Write(&d, BC250_CPU_OP_KEEP, &in);
    CHECK(d.NtStatus == (ULONG)STATUS_INVALID_DEVICE_STATE);

    /* A caller that names no trial keeps the behaviour that it had. */
    CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 2800u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);
    Write(&d, BC250_CPU_OP_KEEP, &nothing);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && Setting(L"CpuMaxMHz") == 2800u);

    /* Each step of the guided search that the chip takes is a trial of its own, so a keep that names the step before
     * it is refused: the settings in the chip are not the settings that the caller showed. */
    native_firmware.cpu_mv = 1300u;
    CpuEscape(&d, BC250_CPU_OP_SEARCH_BEGIN, 0u, 0u, 0u);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.SearchStep == 1u);
    step = d.Serial;
    native_firmware.cpu_mv = 1290u;
    SearchStep(&d, 0);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.SearchStep == 2u);
    CHECK(d.Serial != step);
    in = nothing;
    in.Serial = step;
    Write(&d, BC250_CPU_OP_KEEP, &in);
    CHECK(d.NtStatus == (ULONG)STATUS_RETRY && Setting(L"CpuMaxMHz") == 2800u);
    in.Serial = d.Serial;
    Write(&d, BC250_CPU_OP_KEEP, &in);
    CHECK(d.Status == BC250_ESCAPE_STATUS_DONE);

    /* The serial steps over 0 when it wraps: a trial named 0 would make every keep that names it behave like the
     * keep of a tool that names no trial at all. */
    for (i = 0; i < 4; i++) {
        device.Cpu.TrialSerial = 0xFFFFFFFFul - i;
        CpuEscape(&d, BC250_CPU_OP_SET, BC250_CPU_GIVEN_MAX, 3000u, 0u);
        CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.Serial != 0 && device.Cpu.TrialSerial != 0);
        CpuEscape(&d, BC250_CPU_OP_CANCEL, 0u, 0u, 0u);
        CHECK(d.Status == BC250_ESCAPE_STATUS_DONE && d.Serial != 0);
    }
    CpuStop(&device);
    printf("  %-31s another trial, this trial, none, a search step, the serial after a keep\n",
           "keep_names_its_trial");
}

int main(void)
{
    test_ramp();
    test_thermally_limited();
    test_delayed_answer();
    test_hot_part_runs_no_probe();
    test_refused_core_reads();
    test_an_answered_part_owes_no_probe();
    test_the_stop_rule();
    test_start_applies_the_default_cap();
    test_start_keeps_a_stored_cap();
    test_start_adds_the_cap_to_stored_settings();
    test_reset_returns_to_the_default_cap();
    test_the_cap_in_force_is_read_after_the_write();
    test_a_dropped_cap_write_shows();
    test_a_refused_cap_read_is_unknown();
    test_no_cap_step_no_cap_read();
    test_failed_transaction_admits_the_cpu();
    test_first_start_writes_the_boot_record();
    test_a_kept_limit_does_not_become_the_baseline();
    test_a_refused_revert_is_restored_at_the_next_start();
    test_a_refused_restore_keeps_the_surface_shut();
    test_a_foreign_record_is_ignored();
    test_resume_and_dropped_settings();
    test_a_refused_start_read_is_tried_again();
    test_a_confirmed_start_keeps_the_kept_settings();
    test_the_core_mask_guard();
    test_an_orderly_end_keeps_the_settings();
    test_an_interrupted_store_never_mixes_two_sets();
    test_a_refused_core_mask_store_sends_nothing();
    test_an_interrupted_drop_is_finished_by_the_next_start();
    test_a_mask_that_was_not_sent_never_comes_back();
    test_the_reply_of_a_write_is_one_picture();
    test_a_read_is_one_picture_of_its_lock();
    test_a_search_ends_with_its_trial();
    test_what_a_read_copies_is_written_under_its_lock();
    test_a_refused_request_does_nothing();
    test_each_field_of_a_reply_has_its_source();
    test_a_write_waits_for_the_chip();
    test_a_trial_ends_at_the_settings_before_it();
    test_each_input_of_a_request_counts();
    test_a_keep_names_its_trial();
    printf("cpu native (the boost probe's sweep, the default cap, the boot record): %ld checks, %ld failures\n",
           native_checks, native_failures);
    return native_failures != 0 ? 1 : 0;
}
