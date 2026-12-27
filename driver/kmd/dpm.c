/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// DPM: a load-driven GFX clock between the lab floor (1000 MHz / 820 mV) and at most 2000 MHz
// (docs/design/dpm.md). The reason: The Witcher 3 with RT ran 91.5 % GPU-busy at the fixed
// 1000 MHz, so the clock was the limit.
//
// Since 0.7.207 an idle GPU runs at 500 MHz, the idle point. The policy is in the shim
// (idle_step); this file feeds it the ring's state, reads its three registry settings, applies the point with the
// same checked transaction as every other level, and reports the state in the telemetry and the escape.
//
// Since 0.7.205 the thermal cap alone may go under that floor, to 900 or 800 MHz at the floor's own 820 mV
// (since RotTR scene 2 held 88 C with the governor already at 1000 MHz and the GPU
// 97 % busy). The firmware accepts both points (facts M785: session 402 held 800 and 900 MHz at VID 116
// with no refusal), and 1000 MHz is only the lowest level the power tables publish (facts M47). A part that
// does refuse costs nothing: DpmApply treats a refused
// sub-floor transition as "this part has no sub-floor": one log line, the lab floor applied instead, the SMU
// give-up counter untouched, and the governor's cap stops at the lab floor for the rest of the start.
//
// What lives where:
//   driver/shim/bc250_dpm.c     the policy: guard decision, governor step, session marker (host-tested)
//   driver/shim/bc250_clock.c   the operating-point table and the one SMU transaction every change uses
//   this file                   the thread, the busy sampling, the registry around the guard, telemetry
//
// Settings, all REG_DWORD under Services\bc250kmd\Parameters:
//   DpmMode         0 fixed-lab (today's 1000/820, set once at start), 1 DPM, 2 passive (telemetry-only, firmware
//                   owns the clock). Absent = BC250_DPM_DEFAULT_MODE.
//   DpmMaxMHz       optional ceiling with DPM, 1000..2300, rounded down to the 50 MHz grid. Absent =
//                   BC250_DPM_DEFAULT_MAX_MHZ (2000). The overclock tier of this start (oc_tier.c) sets the hard
//                   ceiling: 2000 with no tier, 2200 for air cooling, 2300 for liquid cooling. A value above the
//                   tier's ceiling runs at that ceiling and is kept as written.
//   DpmPending      the encoded DPM request of a start nobody confirmed yet
//   DpmConfirmed    the encoded DPM request a healthy start confirmed
//   DpmSession      the end marker (end_marker.h): in use when the governor first leaves the floor, not in use after
//                   10 s at the floor, at a clean stop, or at the start of a system sleep or shutdown (BD-275). A
//                   start that finds a use in it knows the last one died above the floor
//   DpmIdleMHz      the idle point (0.7.207): a table clock below 1000 MHz, or 0 for no idle state at all,
//                   which is exactly 0.7.205 behaviour. Absent = BC250_DPM_IDLE_MHZ (500).
//   DpmIdleHoldMs   how long the GPU must have no work before the clock goes to the idle point. Absent =
//                   BC250_DPM_IDLE_HOLD_MS (3000); BC250_DPM_IDLE_MIN/MAX_HOLD_MS bound it.
//   DpmIdleBusyPermille  the busy share the hold window still admits, in permille of its wall time. Absent =
//                   BC250_DPM_IDLE_BUSY_PERMILLE (2); at most BC250_DPM_IDLE_MAX_BUSY_PERMILLE. The desktop
//                   on the GPU wakes for single frames, so the rule is this mean, not a strict zero.
//   DpmIdleLeavePermille  the slow exit (0.7.216.6): the idle point is left when the work of its trailing window
//                   (DpmIdleHoldMs long) reaches this share; one tick at BC250_DPM_IDLE_EXIT_PERMILLE (500) leaves at
//                   once. Absent = BC250_DPM_IDLE_LEAVE_PERMILLE (150), range 10..400 and above DpmIdleBusyPermille.
//                   Work on the GFX ring no longer leaves the point by itself: every DWM frame is a submission.
//   DpmThermalZone  the soft thermal zone (0.7.213, BD-087): absent or any non-zero value runs it, which is the
//                   default, and 0 runs the 0.7.212 thermal rules instead (the hot cap at 87 C alone, no soft
//                   release, the warm zone back at 87 C). It is one switch for a whole start, for bisecting a
//                   regression against the rules the lab measured before it; the zone's own numbers are tunable at
//                   run time through RUN_DPM_TUNE ABI 3, and a RESET there turns the zone back on.
//   DpmThermalRate  the rate rule (BD-281), in mC/s: from DpmThermalRateFromMc up, a rise at this rate or faster for
//                   500 ms takes BC250_DPM_RATE_LEVELS (10 levels = 500 MHz) off the thermal cap at once. Absent =
//                   BC250_DPM_RATE_MC_PER_S (1500), 0 turns the rule off, 500..10000 otherwise.
//   DpmThermalRateFromMc  the lowest raw reading at which the rate rule acts. Absent = 80000, 70000..86000.
//   DpmThermalHighZoneMc  the high-clock zone (BD-281): while the cap is above DpmThermalHighZoneMHz, the cap steps
//                   down from this lead reading, and goes above that clock again only 1 C under it. Absent = 80000,
//                   0 turns the zone off, 70000..86000 otherwise.
//   DpmThermalHighZoneMHz  the clock above which the high-clock zone acts. Absent = 2000, a grid clock from 1000 up.
//                   Both BD-281 rules need the soft zone: DpmThermalZone 0 turns them off too. A refused value keeps
//                   its rule on with the default, because these are safety rules.
//   DpmComputeProfile  the compute threshold set (BD-127): absent or 1 runs it, which is the default, and 0 leaves the
//                   graphics thresholds in force at every tick. While a compute context (a BC2C blob with
//                   BC250_UMD_C_COMPUTE, counted in wddm.c) submits work, and for BC250_DPM_COMPUTE_WORK_MS after its
//                   last submission, the governor's three load thresholds are the compute set's. A compute client
//                   waits on the CPU between dispatches, so its busy share measures that split and not the headroom:
//                   the measured LLM run held 57.9 % at 1000 MHz, never reached the 900 permille raise threshold, and
//                   ran 31 % faster at 2000 MHz.
//   DpmComputeUpPermille, DpmComputeTargetPermille, DpmComputeDownPermille  the set's three thresholds. Absent =
//                   400 / 300 / 200 (BC250_DPM_COMPUTE_*_PERMILLE). They go through the same checks as the graphics
//                   thresholds (bc250_dpm_compute_check: ranges, the order, both invariants over the clock table);
//                   a refused set is logged and this start keeps the defaults.
//   DpmJointGovernor  the joint power arm (0.7.216.7, C62): absent or non-zero runs it in a governing start (default
//                   on since Perf Wave 3); 0 leaves it off for bisect. While the GPU is bound and its clock held by
//                   heat, the arm lowers the CPU's maximum boost clock (cpu.c) one step at a time and gives it back
//                   when either ends; it needs CpuTune 1 and a CPU read stage that answered.
//   DpmLastMode, DpmLastReason   what the last start did, for the tools when the adapter is gone
//   DpmClosedReason the reason the driver itself wrote DpmMode 0 (3 unconfirmed, 4 unclean, 8 SMU error).
//                   PersistFallback writes it, the first start that reads a DpmMode other than 0 deletes it,
//                   and a start that reads DpmMode 0 leaves it alone. DpmLastReason cannot do this work,
//                   because every start overwrites it: with DpmMode 0 the next start writes 1 (not requested)
//                   over the fallback. The release installer reads the record one boot later and offers its
//                   repair instead of taking the 0 for a setting of the tester (BD-069). InteropClosedReason
//                   works the same way (interop.c).
//
// The thread runs in both modes when the native SMU owner is online. Fixed-lab: it samples busy and
// temperature and logs them, and sends no SET. DPM: every BC250_DPM_TICK_MS it samples, asks the policy
// for a level and applies it through SmuSetPoint, the same checked transaction the start uses (voltage up
// before a raise, down after a lowering, read back). Every change is logged; so is a telemetry block every
// five seconds, which the game trials' kernel-log stream records, and every two minutes at the idle point
// (BD-097, dpm_log_cadence.h).
//
// Busy (0.7.177): the share of GRBM_STATUS.GUI_ACTIVE samples, read by a high-resolution timer every
// BC250_DPM_HW_SAMPLE_US (DpmHwSample) - the graphics engine's own activity, as amdgpu's gfx_v10_0_is_idle reads
// it. 0.7.175 used the GFX ring's submit-to-fence time (gfx.c DpmBusyBegin/DpmBusyEnd): the KMD's view, closed only
// when a fence is observed (docs/design/dpm.md, "Busy"). It stays beside the samples as telemetry and as the
// fallback for a tick without samples. SDMA0 (the paging node) is sampled as well, for the telemetry only.
#include "bc250kmd.h"
#include "bc250kmd_escape.h"
#include "bc250_board_envelope.h"
#include "state_kernel.h"
#include "log_rate.h"               // BD-127: the compute set's transition line, which a client could make hot
#include "dpm_curve_mark.h"         // BD-343: the curve's pending mark over starts with and without output
#include "marked_store.h"           // a store of the curve that stops in the middle is dropped at the next start
#include "regs.generated.h"
#include "gc_10_1_0_sh_mask.h"      // GRBM_STATUS and SDMA0_STATUS_REG field masks; the offsets come from regcalc

#define DPM_SETTING_MODE L"DpmMode"
#define DPM_SETTING_MAX L"DpmMaxMHz"
#define DPM_SETTING_PENDING L"DpmPending"
#define DPM_SETTING_CONFIRMED L"DpmConfirmed"
#define DPM_SETTING_SESSION L"DpmSession"
#define DPM_SETTING_IDLE_LOG L"TelemetryIdleLogMs"
#define DPM_SETTING_IDLE_MHZ L"DpmIdleMHz"
#define DPM_SETTING_IDLE_HOLD L"DpmIdleHoldMs"
#define DPM_SETTING_IDLE_BUSY L"DpmIdleBusyPermille"
#define DPM_SETTING_IDLE_LEAVE L"DpmIdleLeavePermille"
#define DPM_SETTING_ZONE L"DpmThermalZone"
// BD-281: the rate rule and the high-clock zone.
#define DPM_SETTING_RATE L"DpmThermalRate"
#define DPM_SETTING_RATE_FROM L"DpmThermalRateFromMc"
#define DPM_SETTING_HIGH L"DpmThermalHighZoneMc"
#define DPM_SETTING_HIGH_MHZ L"DpmThermalHighZoneMHz"
#define DPM_SETTING_JOINT L"DpmJointGovernor"
// The compute threshold set (BD-127): one switch and the three thresholds.
#define DPM_SETTING_COMPUTE L"DpmComputeProfile"
#define DPM_SETTING_COMPUTE_UP L"DpmComputeUpPermille"
#define DPM_SETTING_COMPUTE_TARGET L"DpmComputeTargetPermille"
#define DPM_SETTING_COMPUTE_DOWN L"DpmComputeDownPermille"
#define DPM_SETTING_LAST_MODE L"DpmLastMode"
#define DPM_SETTING_LAST_REASON L"DpmLastReason"
#define DPM_SETTING_CLOSED L"DpmClosedReason"
// The operator's V/F curve (0.7.210): 11 named values, one per level from the lab floor up, plus the boot guard's
// two marks over the curve's checksum and the default trial window. An absent value means the table's own line at
// that clock, so a machine that nobody tuned has none of these.
#define DPM_SETTING_CURVE_PENDING L"DpmCurvePending"
#define DPM_SETTING_CURVE_CONFIRMED L"DpmCurveConfirmed"
#define DPM_SETTING_CURVE_TRIAL L"DpmCurveTrialMs"
#define DPM_SETTING_CURVE_REASON L"DpmCurveLastReason"
#define DPM_SETTING_WIDE_UV L"DpmWideUv"
#define DPM_SETTING_POWER_CAP_W L"DpmPowerCapW"
// What DpmCurveLastReason says about this start's curve (docs/design/tuner.md). The tools read it when the
// adapter is gone, which is exactly the case this guard exists for.
#define DPM_CURVE_REASON_NONE 0u            // no stored curve: the table's own line
#define DPM_CURVE_REASON_OK 1u              // the stored curve runs this start
#define DPM_CURVE_REASON_REFUSED 2u         // the stored values broke a rule of bc250_clock_curve_check_ex
#define DPM_CURVE_REASON_UNCONFIRMED 3u     // an earlier start ran the curve and never became healthy
#define DPM_CURVE_REASON_REGISTRY 4u        // the pending mark would not reach the disk
#define DPM_CURVE_REASON_NOT_GOVERNING 5u   // this start applies no level, so no curve acts

C_ASSERT(sizeof(BC250_ESCAPE_DPM) == 192);        // ABI 2 (0.7.207); the ABI 1 prefix is 160 bytes
C_ASSERT(BC250_DPM_ABI1_SIZE == 160);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_DPM, IdleMHz) == BC250_DPM_ABI1_SIZE);
C_ASSERT(sizeof(BC250_ESCAPE_DPM) == BC250_DPM_ABI2_SIZE);
C_ASSERT(sizeof(BC250_DPM_METRICS) == 56);
C_ASSERT(sizeof(BC250_ESCAPE_DPM_EX) == BC250_DPM_ABI3_SIZE);   // ABI 3 (0.7.215): ABI 2 and the metrics tail
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_DPM_EX, Metrics) == BC250_DPM_ABI2_SIZE);
C_ASSERT(sizeof(BC250_ESCAPE_DPM_V4) == BC250_DPM_ABI4_SIZE);   // ABI 4 (Issue #48): ABI 3 and power-cap telemetry
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_DPM_V4, PowerCapW) == BC250_DPM_ABI3_SIZE);
C_ASSERT(BC250_DPM_THROTTLE_COUNT == 13);         // 0.7.207 "idle", 0.7.213 "thermal-zone", Issue #48 "power-cap"
C_ASSERT(sizeof(BC250_ESCAPE_DPM_TUNE) == 200);   // ABI 4 (Issue #48); ABI 3 is 184, ABI 2 is 152, ABI 1 is 120
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_DPM_TUNE, HotStepMs) == BC250_DPM_TUNE_ABI1_SIZE);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_DPM_TUNE, ZoneDeltaMc) == BC250_DPM_TUNE_ABI2_SIZE);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_DPM_TUNE, PowerCapW) == BC250_DPM_TUNE_ABI3_SIZE);
C_ASSERT(BC250_DPM_TUNE_ABI2_SIZE == 152);
C_ASSERT(BC250_DPM_TUNE_ABI3_SIZE == 184);
C_ASSERT(BC250_DPM_POWER_STALE_MS == BC250_SMU_METRICS_FRESH_MS);
C_ASSERT(BC250_DPM_TUNE_HOT_MC == BC250_DPM_HOT_MC); // the deltas of the escape are counted down from this one value
C_ASSERT(BC250_DPM_TUNE_COUNT == 10);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_DPM_TUNE, Status) == FIELD_OFFSET(BC250_ESCAPE, Status) &&
         FIELD_OFFSET(BC250_ESCAPE_DPM_TUNE, Version) == FIELD_OFFSET(BC250_ESCAPE, Version));
C_ASSERT(sizeof(BC250_ESCAPE_DPM_CURVE) == 360);  // ABI 1 (0.7.210); one size, so the dispatch has one test
C_ASSERT(BC250_DPM_CURVE_POINTS == BC250_CURVE_POINTS);
C_ASSERT(BC250_CURVE_FIRST_LEVEL == BC250_DPM_FLOOR_LEVEL);
C_ASSERT(BC250_CURVE_FIRST_LEVEL + (BC250_CURVE_POINTS - 1u) * BC250_CURVE_STRIDE == BC250_DPM_TOP_LEVEL);
C_ASSERT(BC250_CLOCK_CURVE_ERROR_COUNT == 7);     // 0.7.211 added UNTRIED: a KEEP of a candidate nobody applied
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_DPM_CURVE, Status) == FIELD_OFFSET(BC250_ESCAPE, Status) &&
         FIELD_OFFSET(BC250_ESCAPE_DPM_CURVE, Version) == FIELD_OFFSET(BC250_ESCAPE, Version));

// One registry value per editable level. The names carry the clock, so an operator reading the key sees what each
// one is; the order of this table is the order of the curve vector.
static const PCWSTR g_CurveSetting[BC250_CURVE_POINTS] = {
    L"DpmCurve1000", L"DpmCurve1100", L"DpmCurve1200", L"DpmCurve1300", L"DpmCurve1400", L"DpmCurve1500",
    L"DpmCurve1600", L"DpmCurve1700", L"DpmCurve1800", L"DpmCurve1900", L"DpmCurve2000"
};

static const char* const g_Throttle[BC250_DPM_THROTTLE_COUNT] = {
    "none", "thermal-soft", "thermal-hard", "sensor", "max-setting", "stable", "smu", "fixed", "thermal-warm",
    "thermal-ramp", "idle", "thermal-zone", "power-cap"
};

static const char* const g_JointReason[BC250_JOINT_REASON_COUNT] = {
    "off", "no-cpu", "no-room", "free", "wait", "capping", "hold", "raising", "blind"
};

static void DpmLock(BC250_DPM_STATE* S)
{
    KeWaitForSingleObject(&S->Lock, Executive, KernelMode, FALSE, NULL);
}
static void DpmUnlock(BC250_DPM_STATE* S)
{
    KeReleaseMutex(&S->Lock, FALSE);
}

void DpmInitialize(BC250_DEVICE* Device)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    KeInitializeMutex(&s->Lock, 0);
    KeInitializeMutex(&s->TickLock, 0);
    KeInitializeSpinLock(&s->SnapLock);
    KeInitializeEvent(&s->StopEvent, NotificationEvent, FALSE);
    s->Decision.reason = BC250_DPM_REASON_NOT_RUN;
    s->Snap.Reason = BC250_DPM_REASON_NOT_RUN;
    bc250_dpm_tune_default(&s->Tune);
    // The table's own line, so that a read before the first start (and a start that never governs) reports the
    // voltage of the table and not a zero.
    bc250_dpm_curve_init(&s->Curve, NULL);
    s->CurveTrialMs = BC250_DPM_CURVE_TRIAL_MS;
}

// ---- runtime tuning (0.7.185, BC250_ESCAPE_RUN_DPM_TUNE) ----------------------------------------------------------

static BOOLEAN ThermalEqual(const struct bc250_dpm_tune* A, const struct bc250_dpm_tune* B)
{
    return A->hot_step_ms == B->hot_step_ms && A->soft_delta_mc == B->soft_delta_mc && A->soft_step_ms == B->soft_step_ms;
}

// The soft zone's own three values (0.7.213). Separate from ThermalEqual, because the escape reports them under their
// own flag and an ABI 2 caller never sees them.
static BOOLEAN ZoneEqual(const struct bc250_dpm_tune* A, const struct bc250_dpm_tune* B)
{
    return A->zone_delta_mc == B->zone_delta_mc && A->zone_step_ms == B->zone_step_ms &&
           A->zone_lead_ms == B->zone_lead_ms;
}

static BOOLEAN ThresholdsEqual(const struct bc250_dpm_tune* A, const struct bc250_dpm_tune* B)
{
    return A->up_permille == B->up_permille && A->target_permille == B->target_permille &&
           A->down_permille == B->down_permille && A->down_hold_ms == B->down_hold_ms;
}

static BOOLEAN TuneEqual(const struct bc250_dpm_tune* A, const struct bc250_dpm_tune* B)
{
    return ThresholdsEqual(A, B) && A->floor_level == B->floor_level && ThermalEqual(A, B) && ZoneEqual(A, B) &&
           A->power_cap_w == B->power_cap_w;
}

// The floor as the escape and the log give it: the clock, 0 for none (BC250_DPM_FLOOR_LEVEL is the lab floor,
// which means no runtime floor; nothing below it is admitted as one).
static ULONG TuneFloorMHz(const struct bc250_dpm_tune* T)
{
    return T->floor_level != BC250_DPM_FLOOR_LEVEL ? bc250_dpm_level_mhz(T->floor_level) : 0;
}

// One line per change, old and new side by side, in the driver log (160 bytes a line: this one stays near 125).
static void DpmLogTuneChange(const char* What, const struct bc250_dpm_tune* Old, const struct bc250_dpm_tune* New,
                             ULONG Serial)
{
    GuardLog("dpm: tune (%s): up %lu->%lu target %lu->%lu down %lu->%lu permille, hold %lu->%lu ms, floor %lu->%lu MHz, "
             "serial %lu", What, Old->up_permille, New->up_permille, Old->target_permille, New->target_permille,
             Old->down_permille, New->down_permille, Old->down_hold_ms, New->down_hold_ms, TuneFloorMHz(Old),
             TuneFloorMHz(New), Serial);
    // The thermal timing (0.7.197) on a line of its own, only when it changed: the line above keeps its 0.7.185 shape.
    if (!ThermalEqual(Old, New))
        GuardLog("dpm: tune (%s): hot step %lu->%lu ms, soft release delta %lu->%lu mC step %lu->%lu ms, serial %lu",
                 What, Old->hot_step_ms, New->hot_step_ms, Old->soft_delta_mc, New->soft_delta_mc, Old->soft_step_ms,
                 New->soft_step_ms, Serial);
    // The soft zone (0.7.213) on a line of its own too, with the thresholds it puts in force spelled out in mC: the
    // deltas are relative to HOT_MC and nobody should have to subtract in their head while reading a game's log.
    if (!ZoneEqual(Old, New)) {
        GuardLog("dpm: tune (%s): zone delta %lu->%lu mC (at %d->%d mC), serial %lu", What, Old->zone_delta_mc,
                 New->zone_delta_mc, bc250_dpm_zone_mc(Old), bc250_dpm_zone_mc(New), Serial);
        GuardLog("dpm: tune (%s): zone step %lu->%lu ms lead %lu->%lu ms, no raise from %d->%d mC", What,
                 Old->zone_step_ms, New->zone_step_ms, Old->zone_lead_ms, New->zone_lead_ms,
                 bc250_dpm_warm_mc(Old), bc250_dpm_warm_mc(New));
    }
    if (Old->power_cap_w != New->power_cap_w)
        GuardLog("dpm: tune (%s): power cap %lu->%lu W, serial %lu", What, Old->power_cap_w, New->power_cap_w, Serial);
}

// The governor's own values (Gov.tune) next to the telemetry, while they are not the defaults, and in the summary.
static void DpmLogTune(const char* What, const struct bc250_dpm_tune* T, ULONG Serial, ULONG Applied, ULONG FloorTicks,
                       ULONG SoftReleases, const BC250_DPM_SNAP* Snap)
{
    GuardLog("dpm: %s up %lu target %lu down %lu permille, hold %lu ms, floor %lu MHz, serial %lu applied %lu, "
             "floor ticks %lu", What, T->up_permille, T->target_permille, T->down_permille, T->down_hold_ms,
             TuneFloorMHz(T), Serial, Applied, FloorTicks);
    GuardLog("dpm: %s thermal: hot step %lu ms, soft release delta %lu mC step %lu ms, soft raises %lu", What,
             T->hot_step_ms, T->soft_delta_mc, T->soft_step_ms, SoftReleases);
    // The soft zone (0.7.213, BD-087): the three tunable values, the two thresholds they put in force, and what the
    // zone has actually done this start. A reader of a game's log needs the thresholds in the same units as the
    // temperature samples beside them, so both are printed in mC.
    if (T->zone_delta_mc) {
        GuardLog("dpm: %s zone: at %d mC (delta %lu) step %lu ms, no raise from %d mC", What, bc250_dpm_zone_mc(T),
                 T->zone_delta_mc, T->zone_step_ms, bc250_dpm_warm_mc(T));
        GuardLog("dpm: %s zone lead: %lu ms over %lu ms, now %+d mC, %lu ticks with none", What, T->zone_lead_ms,
                 (ULONG)BC250_DPM_ZONE_SLOPE_MS, Snap->ZoneLeadMc, Snap->ZoneLeadGaps);
        // "slope none" is not "lead 0": the first says the ring could not measure the die's rise at all, so every soft
        // threshold read the raw sensor, which is not what the zone's numbers were chosen for (0.7.213 review).
        GuardLog("dpm: %s zone: %lu steps, %lu ticks, %lu idle holds, slope %s", What, Snap->ZoneSteps,
                 Snap->ZoneTicks, Snap->ZoneIdleHolds, Snap->ZoneLeadOk ? "measured" : "none");
    } else if (Snap->SsOn)
        GuardLog("dpm: %s zone: lead off (DpmThermalZone 0); state-space manifold and rate shedding stay active",
                 What);
    else
        GuardLog("dpm: %s zone: off (DpmThermalZone 0): the hot cap at %d mC is the only thermal rule, no raise "
                 "from %d mC", What, (int)BC250_DPM_HOT_MC, bc250_dpm_warm_mc(T));
    if (T->power_cap_w)
        GuardLog("dpm: %s power cap: %lu W, limit %lu MHz, %lu steps, %lu releases", What, T->power_cap_w,
                 Snap->PowerCapMHz, Snap->PowerSteps, Snap->PowerReleases);
}

// The thread, at the start of a governing tick: the escape's values, copied under SnapLock, at most once per change.
// The escape checked them against the same ceiling (Decision.max_level is Gov.max_level), so the governor's own check
// refuses nothing in practice; if it did, the governor keeps its values, Applied stays behind Serial and the log says
// so once.
static void DpmTakeTune(BC250_DPM_STATE* S)
{
    struct bc250_dpm_tune tune;
    ULONG serial;
    KIRQL irql;
    enum bc250_dpm_tune_error error;

    KeAcquireSpinLock(&S->SnapLock, &irql);
    serial = S->TuneSerial;
    tune = S->Tune;
    KeReleaseSpinLock(&S->SnapLock, irql);
    if (serial == S->TuneTaken || serial == S->TuneRefused) return;
    error = bc250_dpm_set_tune(&S->Gov, &tune);
    if (error == BC250_DPM_TUNE_OK) {
        S->TuneTaken = serial;
        if (S->SsOn) bc250_dpm_ss_sync_config(&S->Ss, &S->Gov);
    } else {
        S->TuneRefused = serial;
        GuardLog("dpm: tune serial %lu refused by the governor (error %d), running serial %lu", serial, (int)error,
                 S->TuneTaken);
    }
}

static BOOLEAN QueryPresent(PCWSTR Name, unsigned int* Value)
{
    ULONG value = 0;
    NTSTATUS status = GuardQuerySetting(Name, &value);
    *Value = value;
    if (NT_SUCCESS(status)) return TRUE;
    *Value = 0;
    if (status != STATUS_OBJECT_NAME_NOT_FOUND)
        GuardLog("dpm: reading %ws failed 0x%08X, the DPM state group is refused", Name, status);
    return FALSE;
}

static NTSTATUS StoreLogged(PCWSTR Name, ULONG Value)
{
    NTSTATUS status = GuardStoreSetting(Name, Value);
    if (!NT_SUCCESS(status)) GuardLog("dpm: writing %ws = %lu failed 0x%08X", Name, Value, status);
    return status;
}

static NTSTATUS DeleteLogged(PCWSTR Name)
{
    NTSTATUS status = GuardDeleteSetting(Name);
    if (!NT_SUCCESS(status)) GuardLog("dpm: deleting %ws failed 0x%08X", Name, status);
    return status;
}

// ---- the operator's V/F curve (0.7.210, docs/design/tuner.md, ADR 0020) --------------------------------------
// The policy and the trial are driver/shim/bc250_dpm.c; this part is the lock around them, the registry under
// them and the one forced re-apply that puts a new curve into the hardware.
//
// Every reader of the voltage column goes through these two, and both take SnapLock: the escape may replace the
// active curve at any moment, and a torn read of 11 values would ask the firmware for a voltage nobody chose.
// One spin lock per clock transition is nothing next to the transaction itself.
// The voltage and the serial of the curve it comes from, under one acquisition of SnapLock (BD-228): the recall of
// the ramp counts a level only under the curve whose voltage the transaction carried.
static ULONG DpmLevelMvSerial(BC250_DPM_STATE* S, ULONG Level, ULONG* Serial)
{
    KIRQL irql;
    ULONG mv;
    KeAcquireSpinLock(&S->SnapLock, &irql);
    mv = bc250_dpm_curve_level_mv(&S->Curve, Level);
    *Serial = S->Curve.serial;
    KeReleaseSpinLock(&S->SnapLock, irql);
    return mv;
}

static ULONG DpmLevelVid(BC250_DPM_STATE* S, ULONG Level)
{
    KIRQL irql;
    ULONG vid;
    KeAcquireSpinLock(&S->SnapLock, &irql);
    vid = bc250_dpm_curve_level_vid(&S->Curve, Level);
    KeReleaseSpinLock(&S->SnapLock, irql);
    return vid;
}

// A curve as a pair of log lines: the millivolts from 1000 MHz up, and whether they are the table's own line.
// A pair and not one line, by the rule of the guardlog-width gate: 11 values at their widest is 201 characters
// and BC250_LOG_TEXT holds 159, so one line would silently lose the last clocks (BD-070). Each line names the
// band of clocks it carries, so neither half can be read as the whole curve.
static void DpmLogCurve(const char* What, const struct bc250_clock_curve* Curve)
{
    GuardLog("dpm: curve (%s) 1000-1500 MHz: %lu %lu %lu %lu %lu %lu mV", What,
             Curve->mv[0], Curve->mv[1], Curve->mv[2], Curve->mv[3], Curve->mv[4], Curve->mv[5]);
    GuardLog("dpm: curve (%s) 1600-2000 MHz: %lu %lu %lu %lu %lu mV%s", What,
             Curve->mv[6], Curve->mv[7], Curve->mv[8], Curve->mv[9], Curve->mv[10],
             bc250_clock_curve_is_default(Curve) ? " (the table's own line)" : "");
}

// The stored curve of this start: 11 values, each absent meaning the table's line at that clock. A value that is
// not a whole millivolt, or a curve that breaks one of the rules, is refused as a whole: a half-applied curve is
// worse than none, and the operator's own typo is not something to interpolate around. PASSIVE_LEVEL, under Lock.
static void DpmReadCurve(BC250_DPM_STATE* S, struct bc250_clock_curve* Curve, BOOLEAN* Any, BOOLEAN* Refused)
{
    unsigned int i, level = 0;
    enum bc250_clock_curve_error error;
    bc250_clock_curve_default(Curve);
    *Any = FALSE;
    *Refused = FALSE;
    for (i = 0; i < BC250_CURVE_POINTS; i++) {
        unsigned int mv = 0;
        if (!QueryPresent(g_CurveSetting[i], &mv)) continue;
        *Any = TRUE;
        Curve->mv[i] = mv;
    }
    if (!*Any) return;
    error = bc250_clock_curve_check_ex(Curve, S->WideUv ? 1 : 0, &level);
    if (error == BC250_CLOCK_CURVE_OK) return;
    GuardLog("dpm: the stored curve is refused (error %d at %lu MHz): the table's own line runs this start",
             (int)error, bc250_dpm_level_mhz(level));
    bc250_clock_curve_default(Curve);
    *Refused = TRUE;
}

static BOOLEAN DpmCurveStored(void)
{
    unsigned int i;
    for (i = 0; i < BC250_CURVE_POINTS; i++)
        if (!DriverStateAbsent(g_CurveSetting[i])) return TRUE;
    return FALSE;
}

// The seal that DpmCurveConfirmed holds for a curve (dpm_curve_mark.h): not the 16-bit checksum of the pending mark.
static unsigned int DpmCurveSeal(const struct bc250_clock_curve* Curve)
{
    return Bc250DpmCurveSeal(Curve->mv, BC250_CURVE_POINTS);
}

// Writes the 11 values and the seal, or deletes them all when Curve is NULL. Half of one curve and half of another
// can pass every rule of DpmReadCurve, so the pending mark covers the writes (marked_store.h). After it the stored curve
// of the state is what the store left for the next start, also after an error, and no mark is this start's own: a mark
// that a failed store left must stay for the next start.
static NTSTATUS DpmStoreCurve(BC250_DPM_STATE* S, const struct bc250_clock_curve* Curve)
{
    BC250_STORED_VALUE values[BC250_CURVE_POINTS + 1];
    struct bc250_clock_curve next;
    BC250_STORE_LEFT left;
    const ULONG mark = Curve != NULL ? bc250_clock_curve_checksum(Curve) : 0;
    const ULONG seal = Curve != NULL ? DpmCurveSeal(Curve) : 0;
    NTSTATUS status;
    KIRQL irql;
    unsigned int i;
    for (i = 0; i < BC250_CURVE_POINTS; i++) {
        values[i].Name = g_CurveSetting[i];
        values[i].Value = Curve != NULL ? Curve->mv[i] : 0;
        values[i].Present = Curve != NULL;
    }
    values[BC250_CURVE_POINTS].Name = DPM_SETTING_CURVE_CONFIRMED;
    values[BC250_CURVE_POINTS].Value = seal;
    values[BC250_CURVE_POINTS].Present = Curve != NULL;
    status = MarkedStore(DPM_SETTING_CURVE_PENDING, mark, values, ARRAYSIZE(values), &left);
    if (left != StoreLeftOld) {
        bc250_clock_curve_default(&next);
        if (left == StoreLeftNew && Curve != NULL) next = *Curve;
        KeAcquireSpinLock(&S->SnapLock, &irql);
        S->Curve.stored = next;
        KeReleaseSpinLock(&S->SnapLock, irql);
        S->CurveMark = left == StoreLeftNew && Curve != NULL ? BC250_START_MARK_CONFIRMED : BC250_START_MARK_NONE;
    } else if (S->CurveMark == BC250_START_MARK_PENDING) {
        S->CurveMark = BC250_START_MARK_NONE;
    }
    if (NT_SUCCESS(status))
        GuardLog("dpm: the curve is %s, mark 0x%04X, seal 0x%08X", Curve != NULL ? "on the disk" : "off the disk", mark,
                 seal);
    else
        GuardLog("dpm: the store of the curve stopped 0x%08X: the next start %s", status, StoreLeftName(left));
    return status;
}

// The automatic fallback: DpmMode back to fixed-lab, durably, so that the next start does not try again.
// DpmClosedReason records who wrote that 0. It outlives the boot, because no later start overwrites it; only a
// start that reads a DpmMode other than 0 deletes it (DpmStart below). DpmLastReason keeps its old meaning: the
// reason of the last start, overwritten at every start.
// The record goes first, before the 0 it describes. Both writes are flushed, so a start that dies between them
// leaves a record beside a DpmMode that still asks for the clock, and the next start deletes that record by itself
// (clear_closed). The other order leaves the 0 without its record, which is the state BD-069 is about. The 0 is
// written whatever the record's status, because a start that tries DPM again is the worse failure. For the same reason
// the pending mark and the session stay when the 0 is not on the disk: the next start then falls back again.
static void PersistFallback(ULONG Reason)
{
    NTSTATUS record = StoreLogged(DPM_SETTING_CLOSED, Reason);
    NTSTATUS mode = StoreLogged(DPM_SETTING_MODE, BC250_DPM_MODE_FIXED);
    (void)DeleteLogged(DPM_SETTING_CONFIRMED);
    if (NT_SUCCESS(mode)) {
        (void)DeleteLogged(DPM_SETTING_PENDING);
        (void)DeleteLogged(DPM_SETTING_SESSION);
    }
    (void)StoreLogged(DPM_SETTING_LAST_REASON, Reason);
    if (NT_SUCCESS(record))
        GuardLog("dpm: DpmClosedReason %lu written next to DpmMode 0: this fallback is the driver's own, "
                 "not a setting", Reason);
    else
        GuardLog("dpm: the record of this fallback is not durable; DpmMode 0 stays, and an installer reads it "
                 "as a setting");
}

// DpmSession (end_marker.h) when the clock goes above the floor, and when it is there no more. A death before this boot
// stays in the marker, because only the start of the next boot forgets it.
static NTSTATUS DpmSessionIn(const BC250_DPM_STATE* S)
{
    C_ASSERT(((BC250_DPM_ENCODED_TAG | 0xFFFFu) & END_MARKER_UNCLEAN) == 0);
    return GuardStoreSetting(DPM_SETTING_SESSION, end_marker_in_use(S->Decision.encoded, S->Decision.marker.unclean));
}

static NTSTATUS DpmSessionOut(const BC250_DPM_STATE* S)
{
    return S->Decision.marker.unclean ? GuardStoreSetting(DPM_SETTING_SESSION, END_MARKER_UNCLEAN)
                                      : GuardDeleteSetting(DPM_SETTING_SESSION);
}

static BOOLEAN Governing(const BC250_DPM_STATE* S)
{
    return S->Decision.mode == BC250_DPM_MODE_DPM && !S->GaveUp;
}

static const char* DpmModeName(ULONG Mode)
{
    if (Mode == BC250_DPM_MODE_DPM) return "dpm";
    if (Mode == BC250_DPM_MODE_PASSIVE) return "passive";
    return "fixed";
}

BOOLEAN DpmIsPassiveRequested(void)
{
    unsigned mode = 0;
    if (!DriverStateGroupEnabled(AMDGPU_STATE_GROUP_DPM)) return FALSE;
    return QueryPresent(DPM_SETTING_MODE, &mode) && mode == BC250_DPM_MODE_PASSIVE;
}

BOOLEAN DpmIsPassive(const BC250_DEVICE* Device)
{
    return Device != NULL && InterlockedCompareExchange((volatile LONG*)&Device->Smu.PassiveClock, 0, 0) != 0;
}

// Total GFX busy time up to Now, in KeQueryInterruptTime units. The submit path's two hooks can race a
// completion against a new submission; the sampler repairs what they left against the ring's own state,
// so an error lasts one tick at most.
static ULONGLONG DpmBusyTotal(BC250_DEVICE* Device, BC250_DPM_STATE* S, ULONGLONG Now, BOOLEAN* Inflight)
{
    BOOLEAN inflight = GfxSubmitBusy(Device);
    if (Inflight != NULL) *Inflight = inflight;        // the idle state's ring input (0.7.207)
    LONG64 since = InterlockedCompareExchange64(&S->BusySince, 0, 0);
    if (!inflight && since != 0) {
        if (InterlockedCompareExchange64(&S->BusySince, 0, since) == since && (LONG64)Now > since)
            InterlockedAdd64(&S->BusyAccum, (LONG64)Now - since);
    } else if (inflight && since == 0)
        (void)InterlockedCompareExchange64(&S->BusySince, (LONG64)Now, 0);
    since = InterlockedCompareExchange64(&S->BusySince, 0, 0);
    return (ULONGLONG)InterlockedCompareExchange64(&S->BusyAccum, 0, 0) +
           (since != 0 && (LONG64)Now > since ? (ULONGLONG)((LONG64)Now - since) : 0);
}

// ---- the thread's own state, under TickLock ---------------------------------------------------------------------

typedef struct _DPM_TICK {
    ULONGLONG Begin, Last, LastBusy, NextVerify, NextLog, Ticks, ClockAt;
    ULONGLONG NextHwmon;                    // the board's hardware monitor, its own cadence (hwmon.c)
    ULONGLONG LastLog;                      // interrupt time of the last telemetry block in the driver log
    ULONG IdleLogMs;                        // the block's period at the idle point (BD-097, Parameters\TelemetryIdleLogMs)
    ULONG Permille, ObservedMHz, ObservedVid, Target;
    // The fan control's load feed (fan.h): the busy share weighted by each tick's own length, gathered over the
    // whole second between two fan steps. One 25 ms tick is too short a window for a rule about a sustained load.
    ULONGLONG FanBusyWeighted;
    ULONG FanBusyMs;
    ULONG SubmitPermille, SdmaPermille, HwSamples;
    enum bc250_dpm_busy_source Source;
    LONG TemperatureMc;
    BOOLEAN TemperatureValid, SessionRefused;
    ULONG Errors, Resyncs;
    // BD-127: what the last tick's compute state was, so that the log carries one line per change of the set
    // and not one per tick. ComputeLogged is FALSE until the first governing tick has said which set runs.
    // A change of the set is an event, but a client that opens and closes a context per operation (a loop over
    // hipDeviceReset, a harness with a device per prompt) makes it a cadence of up to 40 a second, which would
    // crowd the ring that the same session needs for its evidence. So the line goes through the rate limit the
    // driver already has (log_rate.h): the first eight changes of a start in full, then at most two a minute,
    // each carrying the count of the changes it stands for. The counters themselves travel in the 5 s
    // telemetry block, which loses nothing.
    BOOLEAN ComputeSet, ComputeLogged;
    BC250_LOG_RATE ComputeRate;
    // BD-281: the counters the last telemetry block printed, so the block prints its burst line only after a change.
    ULONG BurstRateSteps, BurstHighSteps, BurstHighHolds;
} DPM_TICK;

static ULONG DpmMarkFlags(const BC250_DPM_STATE* S)
{
    return S->Mark == BC250_START_MARK_PENDING ? BC250_DPM_FLAG_PENDING :
           S->Mark == BC250_START_MARK_CONFIRMED ? BC250_DPM_FLAG_CONFIRMED : 0;
}

static void DpmPublish(BC250_DEVICE* Device, BC250_DPM_STATE* S, const DPM_TICK* T, BOOLEAN Running)
{
    BC250_DPM_SNAP snap;
    const struct bc250_dpm_governor* g = &S->Gov;
    ULONGLONG now = KeQueryInterruptTime();
    KIRQL irql;
    BOOLEAN governing = Governing(S);

    RtlZeroMemory(&snap, sizeof(snap));
    snap.Flags = (Running ? BC250_DPM_FLAG_RUNNING : 0) |
                 (Running && governing ? BC250_DPM_FLAG_GOVERNING : 0) |
                 DpmMarkFlags(S) |
                 (InterlockedCompareExchange(&S->Paused, 0, 0) ? BC250_DPM_FLAG_PAUSED : 0) |
                 (InterlockedCompareExchange(&S->Stable, 0, 0) ? BC250_DPM_FLAG_STABLE : 0) |
                 (S->Session.marked ? BC250_DPM_FLAG_SESSION : 0);
    snap.Mode = S->Decision.mode;
    snap.Requested = S->Decision.requested;
    snap.Reason = S->GaveUp ? BC250_DPM_REASON_SMU_ERROR : S->Decision.reason;
    snap.Throttle = !governing ? (S->GaveUp ? BC250_DPM_THROTTLE_SMU : BC250_DPM_THROTTLE_FIXED) : g->throttle;
    snap.MaxMHz = bc250_dpm_level_mhz(S->Decision.max_level);
    snap.CapMHz = bc250_dpm_level_mhz(g->thermal_cap < g->max_level ? g->thermal_cap : g->max_level);
    snap.WantMHz = bc250_dpm_level_mhz(g->want);
    snap.CurrentMHz = bc250_dpm_level_mhz(g->level);
    snap.CurrentMv = bc250_dpm_level_mv(g->level);
    snap.Raises = g->raises;
    snap.Lowers = g->lowers;
    snap.ThermalEvents = g->thermal_events;
    snap.BusyAvgPermille = g->avg_permille;
    snap.Generation = S->Generation;
    snap.TuneApplied = S->TuneTaken;
    snap.FloorTicks = g->floor_ticks;
    snap.SoftReleases = g->soft_releases;
    snap.WarmHolds = g->warm_holds;
    snap.RampHolds = g->ramp_holds;
    snap.RecallRaises = g->recall_raises;
    snap.RecallRevokes = g->recall_revokes;
    snap.RecallLevel = g->recall_level;
    snap.ZoneSteps = g->zone_steps;
    snap.ZoneTicks = g->zone_ticks;
    snap.ZoneLeadMc = g->zone_lead_mc;
    snap.ZoneLeadOk = g->zone_lead_ok ? TRUE : FALSE;
    snap.ZoneLeadGaps = g->zone_lead_gaps;
    snap.ZoneIdleHolds = g->zone_idle_holds;
    snap.RateMcPerS = g->rate_mc_per_s;
    snap.RateFromMc = g->rate_from_mc;
    snap.HighMc = g->high_mc;
    snap.HighMHz = g->high_mc ? bc250_dpm_level_mhz(g->high_level) : 0;
    snap.RateSteps = g->rate_steps;
    snap.RateLevels = g->rate_levels;
    snap.HighSteps = g->high_steps;
    snap.HighHolds = g->high_holds;
    snap.SustainMs = g->sustain_hold_ms;
    snap.SustainRaises = g->sustain_raises;
    snap.SustainRefusals = g->sustain_refusals;
    snap.SustainTargetPermille = g->tune.target_permille;
    // The idle point only while this start governs the clock: a fixed-lab start never configures the state, and
    // a start that gave up after SMU failures no longer steps the governor, so neither may name a point that
    // nothing would apply (0.7.207, review). The flag below follows the same rule.
    snap.IdleMHz = governing ? bc250_dpm_idle_mhz(g) : 0;
    snap.IdleHoldMs = g->idle_hold_ms;
    snap.IdleBusyPermille = g->idle_busy_permille;
    snap.IdleEntries = g->idle_entries;
    snap.IdleExits = g->idle_exits;
    snap.IdleRefusals = g->idle_refusals;
    snap.IdleMs = g->idle_total_ms;
    snap.IdleLeavePermille = g->idle_leave_permille;
    snap.IdleFastExits = g->idle_fast_exits;
    snap.IdleSlowExits = g->idle_slow_exits;
    if (Running && governing && g->idle) snap.Flags |= BC250_DPM_FLAG_IDLE;
    // The joint power arm (0.7.216.7): the policy's half from S->Joint, the CPU surface's half from its interlocked
    // values. JOINT_CAP follows the chip, not the wish: it is set while cpu.c reports the arm's limit applied.
    snap.JointReason = S->JointOn ? S->Joint.reason : BC250_JOINT_OFF;
    snap.JointWantMHz = S->JointOn ? S->Joint.cap_mhz : 0;
    snap.JointAppliedMHz = (ULONG)InterlockedCompareExchange(&Device->Cpu.JointAppliedMHz, 0, 0);
    snap.JointBaseMHz = (ULONG)InterlockedCompareExchange(&Device->Cpu.JointBaseMHz, 0, 0);
    snap.JointReady = InterlockedCompareExchange(&Device->Cpu.JointReady, 0, 0) ? TRUE : FALSE;
    snap.JointSends = (ULONG)InterlockedCompareExchange(&Device->Cpu.JointSends, 0, 0);
    snap.JointRefusals = (ULONG)InterlockedCompareExchange(&Device->Cpu.JointRefusals, 0, 0);
    snap.JointEngages = S->Joint.engages;
    snap.JointStepsDown = S->Joint.steps_down;
    snap.JointStepsUp = S->Joint.steps_up;
    snap.JointReleases = S->Joint.releases;
    if (S->JointOn) snap.Flags |= BC250_DPM_FLAG_JOINT;
    if (snap.JointAppliedMHz) snap.Flags |= BC250_DPM_FLAG_JOINT_CAP;
    // The compute threshold set (BD-127). The count comes from the interlocked value, so it is current even in a
    // publish that no tick fed; the rest is the policy's own. COMPUTE follows the set that really governs, which is
    // why it needs a governing start, like the idle flag above.
    snap.ComputeOn = g->compute.on ? TRUE : FALSE;
    snap.ComputeUpPermille = g->compute.up_permille;
    snap.ComputeTargetPermille = g->compute.target_permille;
    snap.ComputeDownPermille = g->compute.down_permille;
    snap.ComputeContexts = (ULONG)InterlockedCompareExchange(&S->ComputeContexts, 0, 0);
    snap.ComputeEntries = g->compute_entries;
    snap.ComputeTicks = g->compute_ticks;
    snap.ComputeSet = (Running && governing && g->compute_set) ? TRUE : FALSE;
    if (snap.ComputeSet) snap.Flags |= BC250_DPM_FLAG_COMPUTE;
    snap.PowerCapW = g->tune.power_cap_w;
    snap.PowerCapMHz = bc250_dpm_level_mhz(g->power_cap_level);
    snap.PowerSteps = g->power_steps;
    snap.PowerReleases = g->power_releases;
    snap.SsOn = S->SsOn;
    snap.SsAlphaQ10 = S->SsOn ? (LONG)S->Ss.last_alpha_q10 : 0;
    snap.SsTeffGpuMc = S->SsOn ? (LONG)S->Ss.last_teff_gpu_mc : 0;
    InterlockedExchange(&S->PowerCapActiveW, (Running && governing) ? (LONG)snap.PowerCapW : 0);
    if (Running && governing && g->power_active) snap.Flags |= BC250_DPM_FLAG_POWER_CAP;
    if (T != NULL) {
        snap.TargetMHz = bc250_dpm_level_mhz(T->Target);
        snap.BusyPermille = T->Permille;
        snap.SubmitBusyPermille = T->SubmitPermille;
        snap.SdmaBusyPermille = T->SdmaPermille;
        snap.BusySource = T->Source;
        snap.HwSamples = T->HwSamples;
        if (T->Source == BC250_DPM_BUSY_GRBM) snap.Flags |= BC250_DPM_FLAG_HW_BUSY;
        snap.TemperatureMc = T->TemperatureMc;
        if (T->TemperatureValid) snap.Flags |= BC250_DPM_FLAG_TEMPERATURE;
        snap.ObservedMHz = T->ObservedMHz;
        snap.ObservedVid = T->ObservedVid;
        if (T->ClockAt && now - T->ClockAt <= 10000ull * BC250_DPM_VERIFY_MS + 10000ull * BC250_DPM_TICK_MS * 4)
            snap.Flags |= BC250_DPM_FLAG_CLOCK;
        snap.Errors = T->Errors;
        snap.Resyncs = T->Resyncs;
        snap.Ticks = T->Ticks;
        snap.UptimeMs = (now - T->Begin) / 10000ull;
        snap.BusyTime100ns = T->LastBusy;
    } else {
        KeAcquireSpinLock(&S->SnapLock, &irql);
        snap.TargetMHz = S->Snap.TargetMHz;
        snap.TemperatureMc = S->Snap.TemperatureMc;
        snap.ObservedMHz = S->Snap.ObservedMHz;
        snap.ObservedVid = S->Snap.ObservedVid;
        snap.Errors = S->Snap.Errors;
        snap.Resyncs = S->Snap.Resyncs;
        snap.Ticks = S->Snap.Ticks;
        snap.UptimeMs = S->Snap.UptimeMs;
        snap.BusyTime100ns = S->Snap.BusyTime100ns;
        snap.BusyPermille = S->Snap.BusyPermille;
        snap.SubmitBusyPermille = S->Snap.SubmitBusyPermille;
        snap.SdmaBusyPermille = S->Snap.SdmaBusyPermille;
        snap.BusySource = S->Snap.BusySource;
        snap.HwSamples = S->Snap.HwSamples;
        snap.Flags |= S->Snap.Flags & BC250_DPM_FLAG_HW_BUSY;
        KeReleaseSpinLock(&S->SnapLock, irql);
    }
    KeAcquireSpinLock(&S->SnapLock, &irql);
    // The curve's own three fields and the voltage it asks for at the level the governor committed (0.7.210).
    // CurrentMv was set from the table above; this is the value that actually reached the hardware.
    // In passive telemetry-only mode the firmware owns the rail, so report live observed clock/voltage.
    if (snap.Mode == BC250_DPM_MODE_PASSIVE) {
        snap.CurrentMHz = snap.ObservedMHz;
        snap.CurrentMv = (snap.ObservedMHz != 0u && snap.ObservedVid <= 248u)
            ? (bc250_clock_vid_uv(snap.ObservedVid) / 1000u) : 0u;
        snap.TargetMHz = snap.ObservedMHz;
        snap.WantMHz = 0u;
        snap.CapMHz = 0u;
        snap.MaxMHz = 0u;
    } else {
        snap.CurrentMv = bc250_dpm_curve_level_mv(&S->Curve, g->level);
    }
    snap.CurveSerial = S->Curve.serial;
    snap.CurveApplied = S->Curve.applied;
    snap.CurveTrialRemainingMs = bc250_dpm_curve_remaining_ms(&S->Curve);
    if (!bc250_clock_curve_is_default(&S->Curve.active)) snap.Flags |= BC250_DPM_FLAG_CURVE;
    if (S->Curve.trial) snap.Flags |= BC250_DPM_FLAG_CURVE_TRIAL;
    S->Snap = snap;
    KeReleaseSpinLock(&S->SnapLock, irql);
}

static void DpmLogLine(const char* What, const BC250_DPM_SNAP* P)
{
    LONG t = P->TemperatureMc;
    GuardLog("dpm: %s %s %lu MHz/%lu mV (SMU %lu MHz VID %lu) %ld.%01ld C busy %lu.%lu%% avg %lu.%lu%% "
             "want %lu cap %lu max %lu throttle %s, raises %lu lowers %lu thermal %lu warm %lu ramp %lu errors %lu resyncs %lu, busy from %s "
             "(%lu samples), submit %lu.%lu%%, sdma %lu.%lu%%",
             What, DpmModeName(P->Mode), P->CurrentMHz, P->CurrentMv,
             P->ObservedMHz, P->ObservedVid, t / 1000, (t < 0 ? -t : t) % 1000 / 100,
             P->BusyPermille / 10, P->BusyPermille % 10, P->BusyAvgPermille / 10, P->BusyAvgPermille % 10,
             P->WantMHz, P->CapMHz, P->MaxMHz,
             P->Throttle < BC250_DPM_THROTTLE_COUNT ? g_Throttle[P->Throttle] : "?",
             P->Raises, P->Lowers, P->ThermalEvents, P->WarmHolds, P->RampHolds, P->Errors, P->Resyncs,
             P->BusySource == BC250_DPM_BUSY_GRBM ? "grbm" : "submit", P->HwSamples,
             P->SubmitBusyPermille / 10, P->SubmitBusyPermille % 10, P->SdmaBusyPermille / 10, P->SdmaBusyPermille % 10);
}

// The idle state, on its own line: the telemetry line above is already near the log's 160 bytes. Only while
// the state is configured, so a start with DpmIdleMHz 0 logs exactly what 0.7.205 logged.
static void DpmLogIdleLine(const char* What, const BC250_DPM_SNAP* P)
{
    if (P->IdleMHz == 0 && P->IdleEntries == 0 && P->IdleRefusals == 0) return;
    GuardLog("dpm: %s idle %lu MHz%s, hold %lu ms under %lu permille, entries %lu exits %lu refusals %lu, "
             "%llu ms at the point", What, P->IdleMHz, (P->Flags & BC250_DPM_FLAG_IDLE) ? " (now)" : "",
             P->IdleHoldMs, P->IdleBusyPermille, P->IdleEntries, P->IdleExits, P->IdleRefusals, P->IdleMs);
    // The hysteresis (0.7.216.6) on a line of its own: the line above is near the log's width already. The exits it
    // counts are the ones by a busy tick and by the window; the rest of the exits are the other rules' (a thermal
    // rule, a runtime floor, SetStablePowerState, a stop or a power transition).
    GuardLog("dpm: %s idle leave at %lu permille, exits %lu by a busy tick, %lu by the window", What,
             P->IdleLeavePermille, P->IdleFastExits, P->IdleSlowExits);
}

// The ramp's recall (BD-228) on a line of its own, and only once a raise went back past the ramp: a start that never
// had one logs exactly what the release before it logged.
static void DpmLogRecallLine(const char* What, const BC250_DPM_SNAP* P)
{
    if (P->RecallRaises == 0) return;
    GuardLog("dpm: %s ramp recall raises %lu revoked %lu, recalled level %lu", What, P->RecallRaises, P->RecallRevokes,
             P->RecallLevel);
}

// The sustained raise (BD-329) on a line of its own, once it chose a raise or refused one: a start whose load never sat
// in the band logs what the release before it logged. N counts choices; the limits of the same tick (the ramp, the
// warm zone, the cap) may still have held the clock, and the `dpm: A -> B MHz` lines show what the hardware took.
// Which lines a block prints is dpm_sustain_log.h's decision (BD-336), which the host test runs.
static void DpmLogSustainLine(const char* What, const BC250_DPM_SNAP* P)
{
    if (!(Bc250DpmSustainLines(0, P->SustainRaises, P->SustainRefusals) & BC250_DPM_SUSTAIN_LINE_COUNTERS)) return;
    GuardLog("dpm: %s sustained raises %lu refused %lu, hold %lu ms", What, P->SustainRaises, P->SustainRefusals,
             P->SustainMs);
}

// BD-336: the configuration of the sustained raise in every log summary, also before the first choice. The start line
// (DpmConfigureSustain) goes out of the ring within seconds of the boot. The words after "sustained raise:" are the
// start line's own, so one pattern finds either line (run_dpm_sustain_log.ps1 checks that).
static void DpmLogSustainConfigLine(const char* State, const BC250_DPM_SNAP* P)
{
    if (!(Bc250DpmSustainLines(1, P->SustainRaises, P->SustainRefusals) & BC250_DPM_SUSTAIN_LINE_CONFIG)) return;
    GuardLog("dpm: summary rules: sustained raise: avg at %lu permille for %lu ms raises -> %s",
             P->SustainTargetPermille, P->SustainMs, State);
}

// The compute threshold set (BD-127) on two lines of its own, and only once it has something to say: a start whose GPU
// never gets a compute context, or one with DpmComputeProfile 0 and no context, logs exactly what 0.7.216.7 logged.
// Two lines, by the rule of the guardlog-width gate: one would be some 190 characters at its widest. The first line
// is the state and the counters, the second the three thresholds the set holds.
static void DpmLogComputeLine(const char* What, const BC250_DPM_SNAP* P)
{
    if (P->ComputeContexts == 0 && P->ComputeEntries == 0) return;
    GuardLog("dpm: %s compute %s, contexts %lu, entries %lu ticks %lu", What,
             P->ComputeSet ? "on (now)" : (P->ComputeOn ? "on" : "off"), P->ComputeContexts,
             P->ComputeEntries, P->ComputeTicks);
    GuardLog("dpm: %s compute thresholds up %lu target %lu down %lu permille", What, P->ComputeUpPermille,
             P->ComputeTargetPermille, P->ComputeDownPermille);
}

// The arm's reason as the logs name it. One place: the classic path, the state-space path and the
// telemetry block all print it.
static const char* DpmJointReasonName(ULONG Reason)
{
    return Reason < BC250_JOINT_REASON_COUNT ? g_JointReason[Reason] : "?";
}

// The joint power arm (0.7.216.7, default on from Perf Wave 3) on two lines of its own, only in a start that runs
// it: a start with DpmJointGovernor 0 logs exactly what 0.7.216.6 logged. The first line is the state, the second
// the counters: the policy's (engages, steps, releases) and the CPU surface's (changes that went through, refused
// attempts).
static void DpmLogJointLine(const char* What, const BC250_DPM_SNAP* P)
{
    if (!(P->Flags & BC250_DPM_FLAG_JOINT)) return;
    // Two lines, by the rule of the guardlog-width gate: one would be some 260 characters at its widest.
    GuardLog("dpm: %s joint %s, want %lu applied %lu base %lu MHz, CPU ready %lu", What,
             DpmJointReasonName(P->JointReason), P->JointWantMHz,
             P->JointAppliedMHz, P->JointBaseMHz, P->JointReady ? 1ul : 0ul);
    GuardLog("dpm: %s joint engages %lu down %lu up %lu releases %lu, CPU sent %lu refused %lu", What,
             P->JointEngages, P->JointStepsDown, P->JointStepsUp, P->JointReleases, P->JointSends,
             P->JointRefusals);
}

// The curve's state beside the telemetry, only while it is not the table's own line or a trial runs, so a start
// that nobody tuned logs exactly what 0.7.207 logged (0.7.210).
static void DpmLogCurveLine(const char* What, const BC250_DPM_SNAP* P)
{
    if (!(P->Flags & (BC250_DPM_FLAG_CURVE | BC250_DPM_FLAG_CURVE_TRIAL))) return;
    // The trial marker goes on its own line: one line with both markers is 177 characters at its widest, over
    // the 159 a log line holds (the guardlog-width gate, BD-070).
    GuardLog("dpm: %s curve serial %lu applied %lu, %lu mV at %lu MHz", What, P->CurveSerial, P->CurveApplied,
             P->CurrentMv, P->CurrentMHz);
    if (P->Flags & BC250_DPM_FLAG_CURVE_TRIAL) {
        GuardLog("dpm: %s curve on trial", What);
        GuardLog("dpm: %s curve trial: %lu ms left before the stored curve comes back", What,
                 P->CurveTrialRemainingMs);
    }
}

// The one place a level reaches the hardware. TRUE when the hardware is at Level now. Recalled: the governor's step
// chose Level by the recall of the ramp (BD-228) under the curve of TickSerial. When an escape changed the curve after
// that tick read it, the raise does not go to the hardware: the recalled level ran with the voltage of the old curve,
// not of this one. The level stays, nothing counts as an error, and the next tick sees the new serial and forgets the
// recall.
static BOOLEAN DpmApplyEx(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T, ULONG Level, const char* Why,
                          BOOLEAN Recalled, ULONG TickSerial)
{
    struct bc250_clock_report report;
    ULONG from = bc250_dpm_level_mhz(S->Gov.level);
    ULONG serial;
    // The voltage comes from the active curve (0.7.210), which is the table's own line until an operator sets
    // one. DpmLevelMvSerial takes SnapLock, so the value cannot be half of an old curve and half of a new one.
    ULONG mv = DpmLevelMvSerial(S, Level, &serial);
    NTSTATUS status;
    if (Recalled && (serial != TickSerial || !S->Gov.recall_valid)) {
        bc250_dpm_recall_forget(&S->Gov);
        GuardLog("dpm: the curve changed under a recalled raise to %lu MHz: not applied", bc250_dpm_level_mhz(Level));
        return FALSE;
    }
    status = SmuSetPoint(&Device->Smu, bc250_dpm_level_mhz(Level), mv, &report);
    if (NT_SUCCESS(status) && report.ready) {
        bc250_dpm_commit(&S->Gov, Level);
        if (S->SsOn) bc250_dpm_ss_set_level(&S->Ss, Level);
        bc250_dpm_recall_confirm(&S->Gov, Level, serial);
        S->ErrorsInRow = 0;
        T->ObservedMHz = report.observed_mhz;
        T->ObservedVid = report.observed_vid;
        T->ClockAt = KeQueryInterruptTime();
        GuardLog("dpm: %lu -> %lu MHz/%lu mV VID %u%s, %u settle reads (%s, busy %lu permille, %d.%01d C, throttle %s)",
                 from, report.observed_mhz, report.requested_mv, report.observed_vid,
                 report.voltage_staged ? " staged" : "", report.settle_reads, Why, T->Permille, report.temperature_mc / 1000,
                 (report.temperature_mc < 0 ? -report.temperature_mc : report.temperature_mc) % 1000 / 100,
                 S->Gov.throttle < BC250_DPM_THROTTLE_COUNT ? g_Throttle[S->Gov.throttle] : "?");
        return TRUE;
    }
    if (report.status == BC250_CLOCK_TOO_HOT) {
        // The transaction's own gate saw 87 C (BC250_CLOCK_HOT_MC) before the governor's sample did: nothing was requested.
        GuardLog("dpm: %lu -> %lu MHz refused by the clock gate at %d mC (%s)", from,
                 bc250_dpm_level_mhz(Level), report.temperature_mc, Why);
        return FALSE;
    }
    if (Level < BC250_DPM_FLOOR_LEVEL && S->Gov.idle && Level == S->Gov.idle_level) {
        // The idle point (0.7.207), refused. Same reasoning as the sub-floor below: a property of this part,
        // not an SMU fault, so the give-up counter is untouched. The idle point falls back one step
        // (bc250_dpm_idle_refused: 500 MHz, then the thermal floor, then off) and the lab floor goes in now;
        // the next quiet window asks for whatever is left, so the refused point is never asked for twice.
        // The test is the governor's own state and not the level alone (0.7.207, review): after the first
        // fallback the idle point IS the thermal floor, and a refusal of it has to count as the second idle
        // refusal, not as a sub-floor one. bc250_dpm_idle_refused then withdraws the cap's sub-floor as well,
        // which is what the branch below would have done. A clamped idle target (the cap holds the part lower
        // than the point) is the cap's own request and takes that branch.
        bc250_dpm_idle_refused(&S->Gov);
        if (S->SsOn) {
            bc250_dpm_ss_idle_leave(&S->Ss);
            bc250_dpm_ss_sync_config(&S->Ss, &S->Gov);
            S->Gov.idle_exits = S->Ss.idle_exits;
        }
        GuardLog("dpm: idle point refused: %lu MHz 0x%08X (clock %d, %u/%u msgs, read %u MHz VID %u), idle now "
                 "%lu MHz, refusals %lu (%s)", bc250_dpm_level_mhz(Level), status, report.status,
                 report.messages_completed, report.messages_attempted, report.observed_mhz, report.observed_vid,
                 bc250_dpm_idle_mhz(&S->Gov), S->Gov.idle_refusals, Why);
        InterlockedExchange(&S->Resync, 1);
        (void)DpmApplyEx(Device, S, T, BC250_DPM_FLOOR_LEVEL, "idle refused", FALSE, 0);
        return FALSE;       // the hardware is not at Level; the floor apply above reported its own result
    }
    if (Level < BC250_DPM_FLOOR_LEVEL) {
        // A thermal-only point under the lab floor (0.7.205). The tables publish no level below 1000 MHz
        // (facts M47: SCLK levels 1000/1500/2000, and Linux clamps its sysfs there) although unit A's firmware
        // accepts 800 and 900 MHz (facts M785), so a refusal here is a
        // property of this part, not an SMU fault: the governor loses the sub-floor for the rest of the start,
        // the lab floor goes in instead, and the SMU give-up counter (BC250_DPM_ERROR_LIMIT) is untouched, so
        // one unsupported point never costs the whole DPM start.
        // Kept under BC250_LOG_TEXT (160 bytes), so the whole line survives in the driver log.
        GuardLog("dpm: sub-floor refused: %lu MHz 0x%08X (clock %d, %u/%u msgs, read %u MHz VID %u), cap stops at "
                 "%lu MHz for this start (%s)", bc250_dpm_level_mhz(Level), status, report.status,
                 report.messages_completed, report.messages_attempted, report.observed_mhz, report.observed_vid,
                 bc250_dpm_level_mhz(BC250_DPM_FLOOR_LEVEL), Why);
        bc250_dpm_subfloor_refused(&S->Gov);
        if (S->SsOn) {
            S->Ss.subfloor_refused = S->Gov.subfloor_ok ? 0 : 1;
            if (S->Ss.thermal_cap < BC250_DPM_FLOOR_LEVEL) S->Ss.thermal_cap = BC250_DPM_FLOOR_LEVEL;
            if (S->Ss.power_cap_level < BC250_DPM_FLOOR_LEVEL) S->Ss.power_cap_level = BC250_DPM_FLOOR_LEVEL;
            bc250_dpm_ss_idle_leave(&S->Ss);
            S->Gov.idle = S->Ss.idle;
            S->Gov.idle_exits = S->Ss.idle_exits;
        }
        InterlockedExchange(&S->Resync, 1);
        (void)DpmApplyEx(Device, S, T, BC250_DPM_FLOOR_LEVEL, "sub-floor refused", FALSE, 0);
        return FALSE;       // the hardware is not at Level; the floor apply above reported its own result
    }
    if (Level > BC250_DPM_TOP_LEVEL) {
        // An overclock point (levels above 2000 MHz, admitted only by an overclock tier) is outside what AMD
        // qualified for this part, so a refusal is the same kind of answer as a refused sub-floor point: the
        // governor loses that point and every point above it for the rest of the start, the next lower level goes
        // in, and the SMU give-up counter is untouched. Each point is refused at most once per start, so this
        // line comes at most once per point.
        ULONG top = bc250_dpm_oc_refused(&S->Gov, Level);
        if (S->SsOn) {
            S->Ss.max_level = S->Gov.max_level;
            if (S->Ss.thermal_cap > S->Ss.max_level) S->Ss.thermal_cap = S->Ss.max_level;
            if (S->Ss.power_cap_level > S->Ss.max_level) S->Ss.power_cap_level = S->Ss.max_level;
        }
        GuardLog("dpm: overclock point %lu MHz refused 0x%08X (clock %d, %u/%u msgs, read %u MHz VID %u), top %lu MHz",
                 bc250_dpm_level_mhz(Level), status, report.status, report.messages_completed,
                 report.messages_attempted, report.observed_mhz, report.observed_vid, bc250_dpm_level_mhz(top));
        InterlockedExchange(&S->Resync, 1);
        (void)DpmApplyEx(Device, S, T, top, "overclock point refused", FALSE, 0);
        return FALSE;       // the hardware is not at Level; the apply above reported its own result
    }
    T->Errors++;
    S->ErrorsInRow++;
    InterlockedExchange(&S->Resync, 1);
    GuardLog("dpm: %lu -> %lu MHz FAILED 0x%08X (clock status %d, %u of %u messages, initial %u MHz VID %u, "
             "observed %u MHz VID %u, %u settle reads), %lu in a row (%s)", from, bc250_dpm_level_mhz(Level), status,
             report.status, report.messages_completed, report.messages_attempted, report.initial_mhz,
             report.initial_vid, report.observed_mhz, report.observed_vid, report.settle_reads, S->ErrorsInRow, Why);
    return FALSE;
}

static BOOLEAN DpmApply(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T, ULONG Level, const char* Why)
{
    return DpmApplyEx(Device, S, T, Level, Why, FALSE, 0);
}

// The candidate has reached the hardware: record its serial (0.7.211). Only a transaction that went through
// calls this, which is what makes BC250_DPM_CURVE_FLAG_APPLIED and the KEEP gate mean anything.
static void DpmCurveApplied(BC250_DPM_STATE* S, ULONG Serial)
{
    KIRQL irql;
    KeAcquireSpinLock(&S->SnapLock, &irql);
    bc250_dpm_curve_applied(&S->Curve, Serial);
    S->Snap.CurveApplied = S->Curve.applied;
    KeReleaseSpinLock(&S->SnapLock, irql);
}

// Repeated SMU failures: the floor if it can still be had, the escape's SET back, fixed-lab next start.
static void DpmGiveUp(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T)
{
    BOOLEAN curveCancelled;
    KIRQL irql;
    S->ErrorsInRow = 0;
    // A curve trial ends here (0.7.211). After GaveUp the governor stops ticking, so bc250_dpm_curve_tick
    // never runs again and the window would never end: the window said "the stored curve comes back by
    // itself", and only RESET could escape, which also deletes the stored curve. The floor apply below carries
    // the stored curve's own voltage, and at the floor every curve is pinned to BC250_CLOCK_FLOOR_MV anyway.
    KeAcquireSpinLock(&S->SnapLock, &irql);
    curveCancelled = bc250_dpm_curve_cancel(&S->Curve) ? TRUE : FALSE;
    (void)bc250_dpm_curve_take(&S->Curve);
    KeReleaseSpinLock(&S->SnapLock, irql);
    if (curveCancelled) GuardLog("dpm: the curve trial ends with the give-up; the stored curve is back");
    (void)DpmApply(Device, S, T, BC250_DPM_FLOOR_LEVEL, "giving up");
    if (S->SsOn) bc250_dpm_ss_reset_cpu_cap(&S->Ss);
    S->GaveUp = TRUE;
    S->WideUv = FALSE;
    InterlockedExchange(&Device->Smu.WideUv, 0);
    InterlockedExchange(&S->PowerCapActiveW, 0);
    InterlockedExchange(&Device->Smu.GovernorActive, 0);
    // A confirmed start at the floor has no mark on the disk, so one goes there first: when the 0 cannot be written, the
    // next start finds the mark and falls back by itself. This start owns no mark any more (DpmConfirm,
    // DpmSessionEndClean), because the ones that PersistFallback leaves are for that next start.
    (void)StoreLogged(DPM_SETTING_PENDING, S->Decision.encoded);
    PersistFallback(BC250_DPM_REASON_SMU_ERROR);
    S->Mark = BC250_START_MARK_NONE;
    S->Session.marked = 0;
    GuardLog("dpm: GAVE UP after %lu failed transitions in a row; DpmMode = 0 written, clock left at %lu MHz",
             (ULONG)BC250_DPM_ERROR_LIMIT, bc250_dpm_level_mhz(S->Gov.level));
}

// The hardware's operating point, read back, as the governor's level. A point outside the table (somebody
// else wrote it, a failed transaction stopped half-way) is replaced by the floor.
static void DpmResyncLevel(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T)
{
    ULONG mhz = 0, vid = 0;
    LONG degrees = 0;
    int level = -1;
    NTSTATUS status = SmuReadClock(&Device->Smu, &mhz, &vid, &degrees);
    T->Resyncs++;
    // BD-228: what the governor held before the resync does not count, and neither does the level written below,
    // a readback or the unknown-clock sentinel. Only a transaction confirms a level for the recall again.
    bc250_dpm_recall_forget(&S->Gov);
    if (NT_SUCCESS(status)) {
        T->ObservedMHz = mhz;
        T->ObservedVid = vid;
        T->ClockAt = KeQueryInterruptTime();
        level = bc250_dpm_level_of(mhz);
        // Against the ACTIVE curve, not the table (0.7.210). With a curve set, the table's own VID is not what the
        // hardware was asked for, and comparing against it would read every level as "not a table point" and drop
        // the clock to the floor at the first readback after a curve change.
        if (level >= 0 && vid == DpmLevelVid(S, (ULONG)level)) {
            S->Gov.level = (ULONG)level;
            if (S->SsOn) bc250_dpm_ss_set_level(&S->Ss, S->Gov.level);
            return;
        }
    }
    GuardLog("dpm: resync read 0x%08X %lu MHz VID %lu: not a table point, back to the floor", status, mhz, vid);
    S->Gov.level = BC250_DPM_OC_TOP_LEVEL;  // unknown: any floor request is a lowering
    if (!DpmApply(Device, S, T, BC250_DPM_FLOOR_LEVEL, "resync") && S->ErrorsInRow >= BC250_DPM_ERROR_LIMIT)
        DpmGiveUp(Device, S, T);
}

// The hardware sampler: one high-resolution timer callback every BC250_DPM_HW_SAMPLE_US at DISPATCH_LEVEL, two
// register reads from the general read table (MmioRead, no lock, no write), three counters. GRBM_STATUS is global
// (no GRBM_GFX_INDEX bank) and full WDDM runs without GFXOFF (gfx.c pp_gfxoff), so the read is always answered.
// Paused (a power transition) reads nothing; DpmPause flushes a callback in flight before it returns.
static EXT_CALLBACK DpmHwSample;
static void DpmHwSample(_In_ PEX_TIMER Timer, _In_opt_ PVOID Context)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;
    BC250_DPM_STATE* s;
    ULONG grbm = 0, sdma = 0;

    UNREFERENCED_PARAMETER(Timer);
    if (device == NULL) return;
    s = &device->Dpm;
    if (InterlockedCompareExchange(&s->Paused, 0, 0)) return;
    if (!NT_SUCCESS(MmioRead(device, BC250_REG_GC_GRBM_STATUS, &grbm))) return;
    InterlockedIncrement(&s->HwSamples);
    if ((grbm & GRBM_STATUS__GUI_ACTIVE_MASK) != 0) InterlockedIncrement(&s->HwGfxActive);
    if (NT_SUCCESS(MmioRead(device, BC250_REG_GC_SDMA0_STATUS_REG, &sdma)) && (sdma & SDMA0_STATUS_REG__IDLE_MASK) == 0)
        InterlockedIncrement(&s->HwSdmaActive);
}

// ---- the joint power arm (0.7.216.7, C62) -----------------------------------------------------------------------
// The policy is bc250_joint_step (driver/shim/bc250_dpm.c); cpu.c's worker owns every message. The cap the policy wants
// is written every tick, because cpu.c clears its copy at its own start, and the worker is woken on a change.

static void DpmJointPublishWant(BC250_DEVICE* Device, ULONG Want, BOOLEAN Changed)
{
    InterlockedExchange(&Device->Cpu.JointWantMHz, (LONG)Want);
    if (Changed) KeSetEvent(&Device->Cpu.Wake, IO_NO_INCREMENT, FALSE);
}

// Right after bc250_dpm_step, so the arm reads the governor's state of this very tick. The thread's, under TickLock.
static void DpmJointTick(BC250_DEVICE* Device, BC250_DPM_STATE* S, const struct bc250_dpm_input* In)
{
    struct bc250_joint_input j;
    ULONG before = S->Joint.cap_mhz, want;
    LONG t = In->temperature_mc;
    bc250_joint_read(&S->Gov, In, &j);
    j.cpu_ready = InterlockedCompareExchange(&Device->Cpu.JointReady, 0, 0) ? 1 : 0;
    j.base_mhz = (ULONG)InterlockedCompareExchange(&Device->Cpu.JointBaseMHz, 0, 0);
    want = bc250_joint_step(&S->Joint, &j);
    DpmJointPublishWant(Device, want, want != before ? TRUE : FALSE);
    // One line per change of the cap: at most one per ENGAGE_MS, FREE_MS or STEP_MS (the host test's fuzz bound).
    if (want != before) {
        unsigned int gpuCap = S->Gov.thermal_cap < S->Gov.max_level ? S->Gov.thermal_cap : S->Gov.max_level;
        if (S->Gov.power_cap_level < gpuCap) gpuCap = S->Gov.power_cap_level;
        GuardLog("dpm: joint CPU cap %lu -> %lu MHz (%s): busy avg %lu, %ld.%01ld C, GPU cap %lu MHz", before,
                 want, DpmJointReasonName(S->Joint.reason), j.busy_permille, t / 1000,
                 (t < 0 ? -t : t) % 1000 / 100,
                 bc250_dpm_level_mhz(gpuCap));
    }
}

// The cap is gone outside a governing tick: a governor that gave up, a power transition, a stop. Idempotent.
static void DpmJointEnd(BC250_DEVICE* Device, BC250_DPM_STATE* S, const char* Why)
{
    ULONG before = S->Joint.cap_mhz;
    if (!S->JointOn) return;
    bc250_joint_reset(&S->Joint);
    DpmJointPublishWant(Device, 0, before ? TRUE : FALSE);
    if (before) GuardLog("dpm: joint CPU cap %lu -> 0 MHz (%s)", before, Why);
}

// ---- the governor thread's tick ---------------------------------------------------------------------------------
// DpmTick at the end of this block runs the steps of one tick in the order its contract names: the busy accounting,
// the temperature, one metrics read a second, the policy, the durable session marker before the first raise, the
// clock, the slower read-back and board monitor, the publish and the log block. Each step is a function of its own,
// with the state it needs in its parameters, so that a reader and a test can take one step at a time.

// The busy accounting of one tick: the submit path's two hooks, the hardware sampler's counts since the last tick,
// and the length of the tick in milliseconds, which every later step needs. Inflight is the GFX ring's own state,
// which the idle policy reads.
static ULONG DpmAccountBusy(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T, ULONGLONG Now, BOOLEAN* Inflight)
{
    ULONGLONG busy = DpmBusyTotal(Device, S, Now, Inflight);
    ULONGLONG dt = Now > T->Last ? Now - T->Last : 0;
    ULONG samples, gfx, sdma;
    enum bc250_dpm_busy_source unused;

    T->SubmitPermille = dt ? (ULONG)min(1000ull, (busy > T->LastBusy ? busy - T->LastBusy : 0) * 1000ull / dt) : 0;
    // The sampler's counts since the last tick. A sample that lands between these reads is counted in the
    // next tick, or its active bit without its sample: the helper clamps that.
    samples = (ULONG)InterlockedExchange(&S->HwSamples, 0);
    gfx = (ULONG)InterlockedExchange(&S->HwGfxActive, 0);
    sdma = (ULONG)InterlockedExchange(&S->HwSdmaActive, 0);
    T->HwSamples = samples;
    T->Permille = bc250_dpm_busy_permille(samples, gfx, T->SubmitPermille, &T->Source);
    T->SdmaPermille = T->Source == BC250_DPM_BUSY_GRBM ? bc250_dpm_busy_permille(samples, sdma, 0, &unused) : 0;
    T->Last = Now;
    T->LastBusy = busy;
    T->Ticks++;
    return (ULONG)min(dt / 10000ull, 60000ull);
}

// The curve's window and its forced re-apply (0.7.210). Both under SnapLock, because the escape writes the same
// state: the tick is where a trial's deadline is noticed and where a changed curve reaches the hardware. The
// revert is therefore the kernel's own act and survives a killed or hung tool. The result is the serial of the
// curve this tick decides under; Take says that a changed curve still has to reach the hardware.
static ULONG DpmCurveWindow(BC250_DPM_STATE* S, ULONG DtMs, BOOLEAN* Take)
{
    struct bc250_clock_curve active;
    BOOLEAN reverted;
    ULONG serial;
    KIRQL irql;

    KeAcquireSpinLock(&S->SnapLock, &irql);
    reverted = bc250_dpm_curve_tick(&S->Curve, DtMs) ? TRUE : FALSE;
    *Take = bc250_dpm_curve_take(&S->Curve) ? TRUE : FALSE;
    serial = S->Curve.serial;
    active = S->Curve.active;
    KeReleaseSpinLock(&S->SnapLock, irql);
    if (reverted) DpmLogCurve("trial over, stored curve back", &active);
    return serial;
}

// The one reading of the SMU metrics table that a tick takes (0.7.215, smu_metrics.c). The classic policy reads
// the socket power alone; the state-space policy reads most of the table, so the whole reading travels together.
typedef struct _DPM_POWER {
    BC250_DPM_METRICS Metrics;
    ULONG CpuC0Permille;                    // the CPU's C0 residency, for the state-space policy
    BOOLEAN CpuC0Valid;
    BOOLEAN Fresh;                          // the table is young enough to decide with
} DPM_POWER;

// Compute work at this tick: a compute context is open, and the last submission of one is at most
// BC250_DPM_COMPUTE_WORK_MS old. That time is read after the time of the tick, so it can be the later one: the
// difference is signed, and new work is below the limit. Without any submission the time is 0, which is too old for
// every client, because none runs in the first second after the boot.
static BOOLEAN DpmComputeWorking(BC250_DPM_STATE* S, ULONGLONG Now)
{
    const LONG contexts = InterlockedCompareExchange(&S->ComputeContexts, 0, 0);
    const LONG64 age = (LONG64)Now - InterlockedCompareExchange64(&S->ComputeWorkAt, 0, 0);

    return contexts > 0 && age <= 10000ll * BC250_DPM_COMPUTE_WORK_MS;
}

// The governor's input for this tick. The busy shares and the temperature come from the steps above; the ring,
// the paging node and the compute contexts say what the idle policy and the threshold set may do.
// In->curve_serial is the caller's: DpmGovernTick knows the curve that this tick governs with.
static void DpmFillInput(BC250_DEVICE* Device, BC250_DPM_STATE* S, const DPM_TICK* T, ULONG DtMs, BOOLEAN Inflight,
                         struct bc250_dpm_input* In, DPM_POWER* Power)
{
    In->busy_permille = T->Permille;
    In->temperature_mc = T->TemperatureMc;
    In->temperature_valid = T->TemperatureValid;
    In->dt_ms = DtMs;
    // Work submitted and not yet retired, whatever the hardware samples said: the idle state (0.7.207)
    // does not leave the lab floor for the idle point while the ring holds anything. Since 0.7.216.6 the ring
    // no longer ends an idle episode by itself (every DWM frame is a submission): the episode ends at the first
    // tick whose busy share reaches BC250_DPM_IDLE_EXIT_PERMILLE, or when the trailing window's work reaches
    // DpmIdleLeavePermille. Exit latency: this tick's detection (the period is BC250_DPM_TICK_MS, 25 ms)
    // plus one SmuSetPoint, so some 25 to 35 ms for the first work of a burst. Neither figure is a bound.
    // This thread is an ordinary system thread, it waits a relative 25 ms after each tick, DpmPause holds
    // TickLock across a power transition, and a raise re-reads the clock up to BC250_CLOCK_SETTLE_READS
    // times with BC250_CLOCK_SETTLE_US between the reads. The figure is unmeasured on the hardware so far.
    In->ring_busy = Inflight ? 1 : 0;
    // The paging node's share of this tick, 0 for a tick that had too few hardware samples (then only the
    // GFX submit accounting is left, and ring_busy carries it). The idle state reads it beside the GRBM
    // share, so an eviction or an upload with the GFX ring empty neither enters the state nor runs at the
    // idle point; the load governor keeps the GFX-only share in In->busy_permille.
    In->sdma_permille = T->SdmaPermille;
    // BD-127: whether a compute context of this adapter has work. If one has, the policy governs with the compute
    // threshold set, because a compute client's busy share measures its wait on the CPU and not the
    // headroom. wddm.c keeps the count and marks the time of each submission.
    In->compute_work = DpmComputeWorking(S, T->Last);
    RtlZeroMemory(Power, sizeof(*Power));
    Power->Fresh = SmuMetricsFillEx(Device, &Power->Metrics, &Power->CpuC0Permille, &Power->CpuC0Valid);
    In->power_valid = Power->Fresh ? 1 : 0;
    In->socket_power_mw = Power->Fresh ? Power->Metrics.SocketPowerMw : 0u;
    In->socket_power_avg_mw = Power->Fresh ? Power->Metrics.SocketPowerAvgMw : 0u;
}

// The state-space policy's own input (driver/shim/bc250_dpm_ss.c). Everything the classic input already carries
// is copied straight over; the rest is the part of the metrics table that only this policy reads and the CPU
// surface's two published values.
static void DpmSsFillInput(BC250_DEVICE* Device, const BC250_DPM_STATE* S, const struct bc250_dpm_input* In,
                           const DPM_POWER* Power, struct bc250_dpm_ss_input* SsIn)
{
    RtlZeroMemory(SsIn, sizeof(*SsIn));
    SsIn->busy_permille = In->busy_permille;
    SsIn->tctl_mc = In->temperature_mc;
    SsIn->tctl_valid = In->temperature_valid ? 1 : 0;
    SsIn->tgfx_valid = (Power->Fresh && Power->Metrics.GfxTemperatureCc >= 1000u) ? 1 : 0;
    SsIn->tgfx_mc = SsIn->tgfx_valid ? (int)(Power->Metrics.GfxTemperatureCc * 10u) : In->temperature_mc;
    SsIn->p_socket_mw = Power->Fresh
        ? (Power->Metrics.SocketPowerMw >= Power->Metrics.SocketPowerAvgMw ? Power->Metrics.SocketPowerMw
                                                                          : Power->Metrics.SocketPowerAvgMw)
        : 0u;
    SsIn->p_gfx_mw = Power->Fresh ? Power->Metrics.GfxPowerMw : 0u;
    SsIn->p_cpu_mw = Power->Fresh ? Power->Metrics.SocPowerMw : 0u;
    SsIn->power_valid = Power->Fresh ? 1 : 0;
    SsIn->cpu_c0_permille = Power->CpuC0Permille;
    SsIn->cpu_c0_valid = Power->CpuC0Valid ? 1 : 0;
    SsIn->cpu_ready = InterlockedCompareExchange(&Device->Cpu.JointReady, 0, 0) ? 1 : 0;
    SsIn->cpu_base_mhz = (ULONG)InterlockedCompareExchange(&Device->Cpu.JointBaseMHz, 0, 0);
    SsIn->joint_enabled = S->JointOn ? 1 : 0;
    SsIn->dt_ms = In->dt_ms;
    SsIn->ring_busy = In->ring_busy;
    SsIn->sdma_permille = In->sdma_permille;
    SsIn->compute_work = In->compute_work;
    SsIn->curve_serial = In->curve_serial;
}

// The state-space outputs onto S->Gov, so that RUN_DPM ABI 1..4 and the telemetry stay unified: every reader of
// the governor's state (DpmPublish, the log lines, the escape) sees one set of fields whichever policy ran.
static void DpmSsMirror(BC250_DPM_STATE* S, const struct bc250_dpm_ss_output* Out)
{
    S->Gov.throttle = (enum bc250_dpm_throttle)Out->throttle;
    S->Gov.thermal_cap = S->Ss.thermal_cap;
    S->Gov.power_cap_level = S->Ss.power_cap_level;
    S->Gov.want = S->Ss.last_want;
    S->Gov.avg_permille = S->Ss.gpu_busy_slow;
    S->Gov.idle = S->Ss.idle;
    S->Gov.idle_entries = S->Ss.idle_entries;
    S->Gov.idle_exits = S->Ss.idle_exits;
    S->Gov.idle_fast_exits = S->Ss.idle_fast_exits;
    S->Gov.idle_slow_exits = S->Ss.idle_slow_exits;
    S->Gov.idle_total_ms = S->Ss.idle_total_ms;
    S->Gov.compute_set = S->Ss.compute_set;
    S->Gov.compute_entries = S->Ss.compute_entries;
    S->Gov.compute_ticks = S->Ss.compute_ticks;
    S->Gov.thermal_events = S->Ss.thermal_events;
    S->Gov.power_active = (S->Ss.power_cap_level < S->Ss.max_level) ? 1 : 0;
    S->Gov.power_steps = S->Ss.power_events;
    S->Gov.power_releases = S->Ss.power_releases;
    S->Gov.zone_steps = S->Ss.zone_steps;
    S->Gov.zone_ticks = S->Ss.zone_ticks;
    S->Gov.floor_ticks = S->Ss.floor_ticks;
    S->Gov.rate_steps = S->Ss.rate_steps;
    S->Gov.rate_levels = S->Ss.rate_levels;
    S->Gov.rate_last_mc_per_s = S->Ss.rate_last_mc_per_s;
    S->Gov.rate_cap_from = S->Ss.rate_cap_from;
    // The classic governor's three one-tick marks have no state-space equivalent: the transition line below must
    // not name a rule that did not run.
    S->Gov.sustain_used = 0;
    S->Gov.ramp_fast_used = 0;
    S->Gov.recall_used = 0;
}

// The joint power arm under the state-space policy: the arm's cap is the policy's own output, so this counts the
// change and publishes it. bc250_joint_step, which the classic policy runs, counts its own.
static void DpmSsJoint(BC250_DEVICE* Device, BC250_DPM_STATE* S, const struct bc250_dpm_ss_output* Out)
{
    ULONG before = S->Joint.cap_mhz;
    ULONG want = Out->target_cpu_cap_mhz;

    S->Joint.cap_mhz = want;
    S->Joint.reason = (enum bc250_joint_reason)Out->joint_reason;
    if (want != before) {
        if (before == 0u && want != 0u) { S->Joint.engages++; S->Joint.steps_down++; }
        else if (want == 0u) S->Joint.releases++;
        else if (want < before) S->Joint.steps_down++;
        else S->Joint.steps_up++;
    }
    DpmJointPublishWant(Device, want, want != before ? TRUE : FALSE);
    if (want != before)
        GuardLog("dpm: ss joint CPU cap %lu -> %lu MHz (%s): alpha %d, teff %d mC", before, want,
                 DpmJointReasonName(S->Joint.reason), Out->alpha_gpu_q10, Out->teff_gpu_mc);
}

// One step of the coupled state-space policy (driver/shim/bc250_dpm_ss.c), and the level it asks for.
static ULONG DpmSsStep(BC250_DEVICE* Device, BC250_DPM_STATE* S, const DPM_TICK* T,
                       const struct bc250_dpm_input* In, const DPM_POWER* Power)
{
    struct bc250_dpm_ss_input ssIn;
    struct bc250_dpm_ss_output ssOut;
    ULONG rateSteps = S->Ss.rate_steps;

    RtlZeroMemory(&ssOut, sizeof(ssOut));
    DpmSsFillInput(Device, S, In, Power, &ssIn);
    S->Ss.stable = S->Gov.stable;
    S->Ss.level = S->Gov.level;
    S->Ss.subfloor_refused = S->Gov.subfloor_ok ? 0 : 1;
    bc250_dpm_ss_step(&S->Ss, &ssIn, &ssOut);
    DpmSsMirror(S, &ssOut);
    if (S->Ss.rate_steps != rateSteps)
        GuardLog("dpm: ss rate step %lu: %ld mC rising %d mC/s, alpha %d, cap %lu -> %lu MHz",
                 (ULONG)S->Ss.rate_steps, T->TemperatureMc, S->Ss.rate_last_mc_per_s, ssOut.alpha_gpu_q10,
                 bc250_dpm_level_mhz(S->Ss.rate_cap_from), bc250_dpm_level_mhz(S->Ss.thermal_cap));
    if (S->JointOn) DpmSsJoint(Device, S, &ssOut);
    return ssOut.target_gpu_level;
}

// One step of the classic policy (driver/shim/bc250_dpm.c), and the level it asks for.
// BD-281: one line per rate step, the event a lab arm reads in the guard log. At most one a second, and
// only while the die rises at 1.5 C/s or more above 80 C, so it cannot crowd the ring.
static ULONG DpmClassicStep(BC250_DPM_STATE* S, const DPM_TICK* T, const struct bc250_dpm_input* In)
{
    ULONG rateSteps = S->Gov.rate_steps;
    ULONG target = bc250_dpm_step(&S->Gov, In);

    if (S->Gov.rate_steps != rateSteps)
        GuardLog("dpm: rate step %lu: %ld mC rising %d mC/s, cap %lu -> %lu MHz, clock %lu MHz",
                 (ULONG)S->Gov.rate_steps, T->TemperatureMc, S->Gov.rate_last_mc_per_s,
                 bc250_dpm_level_mhz(S->Gov.rate_cap_from), bc250_dpm_level_mhz(S->Gov.thermal_cap),
                 bc250_dpm_level_mhz(S->Gov.level));
    return target;
}

// One line per change of the compute threshold set, and one at the first governing tick: a line per tick would be
// 40 a second. A client that opens and closes a context per operation makes the CHANGE itself that fast, so
// the line goes through log_rate.h like the paging submit's: the first eight of a start in full, then at
// most two a minute, each standing for the changes it accounts for. The counters themselves travel in
// the telemetry block, which keeps its own cadence whatever this decides.
static void DpmLogComputeSet(BC250_DPM_STATE* S, DPM_TICK* T, ULONG Contexts)
{
    BC250_LOG_RATE_NOTE note;
    ULONG outcome;

    if (T->ComputeLogged && (S->Gov.compute_set ? TRUE : FALSE) == T->ComputeSet) return;
    outcome = Bc250LogRateDecide(&T->ComputeRate, GuardLogMilliseconds(), &note);
    T->ComputeLogged = TRUE;
    T->ComputeSet = S->Gov.compute_set ? TRUE : FALSE;
    if (outcome == BC250_LOG_RATE_LINE)
        GuardLog("dpm: compute set %s, contexts %lu, up %lu target %lu down %lu permille",
                 T->ComputeSet ? "on" : "off", Contexts,
                 (ULONG)(T->ComputeSet ? S->Gov.compute.up_permille : S->Gov.tune.up_permille),
                 (ULONG)(T->ComputeSet ? S->Gov.compute.target_permille : S->Gov.tune.target_permille),
                 (ULONG)(T->ComputeSet ? S->Gov.compute.down_permille : S->Gov.tune.down_permille));
    else if (outcome == BC250_LOG_RATE_SUMMARY)
        GuardLog("dpm: compute set %s, contexts %lu: %lu changes in %llu ms, %lu of %lu silent",
                 T->ComputeSet ? "on" : "off", Contexts, note.Pending, note.ElapsedMs, note.Skipped, note.Calls);
}

// The session marker (end_marker.h) around the level this tick asks for: durable before the first raise, or no
// raise. The result is the level that may reach the hardware.
static ULONG DpmSessionMark(BC250_DPM_STATE* S, DPM_TICK* T, ULONG Target, ULONG DtMs)
{
    enum bc250_dpm_session_action action = bc250_dpm_session_step(&S->Session, Target, DtMs);

    if (action == BC250_DPM_SESSION_SET) {
        NTSTATUS status = DpmSessionIn(S);
        if (NT_SUCCESS(status)) {
            S->Session.marked = 1;
            T->SessionRefused = FALSE;
        } else {
            if (!T->SessionRefused) GuardLog("dpm: session marker not durable 0x%08X, staying at the floor", status);
            T->SessionRefused = TRUE;
            return BC250_DPM_FLOOR_LEVEL;
        }
    } else if (action == BC250_DPM_SESSION_CLEAR) {
        if (NT_SUCCESS(DpmSessionOut(S))) {
            S->Session.marked = 0;
            S->Session.floor_ms = 0;
        }
    }
    return Target;
}

// Why the level changes, for its transition line. BD-329: a raise the sustained rule chose says so, and so does a
// raise that the thermal ramp's fast lane let past one level (the throttle column cannot show it: the lane cuts
// nothing).
static const char* DpmLoadReason(const struct bc250_dpm_governor* Gov, BOOLEAN CurveTake)
{
    if (Gov->sustain_used) return CurveTake ? "load sustained, curve" : "load sustained";
    if (Gov->ramp_fast_used) return CurveTake ? "load fast, curve" : "load fast";
    return CurveTake ? "load, curve" : "load";
}

// The level this tick chose reaches the hardware, or a changed curve's voltage does at an unchanged level. Both
// ways end the same: the governor gives up after BC250_DPM_ERROR_LIMIT failed transitions in a row, or the
// candidate curve counts as applied.
static void DpmApplyTarget(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T, ULONG Target, BOOLEAN CurveTake,
                           ULONG CurveSerial)
{
    BOOLEAN applied;

    if (Target != S->Gov.level) {
        // The level changes, so the transaction carries the new curve's voltage anyway.
        applied = DpmApplyEx(Device, S, T, Target, DpmLoadReason(&S->Gov, CurveTake),
                             S->Gov.recall_used ? TRUE : FALSE, CurveSerial);
    } else if (CurveTake) {
        // The level does not change, so without this the new voltage would reach the hardware at the next
        // level change, which can be minutes away. One re-apply of the same clock: the settle loop does not
        // run, and only the forced voltage identifier moves.
        applied = DpmApply(Device, S, T, Target, "curve");
    } else
        return;
    if (!applied) {
        if (S->ErrorsInRow >= BC250_DPM_ERROR_LIMIT) DpmGiveUp(Device, S, T);
    } else if (CurveTake)
        DpmCurveApplied(S, CurveSerial);
}

// The whole decision of a governing tick: the curve's window, the input, one of the two policies, the compute
// line, the joint arm, the session marker, and the clock. The order is the contract.
static void DpmGovernTick(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T, ULONG DtMs, BOOLEAN Inflight)
{
    struct bc250_dpm_input in;
    DPM_POWER power;
    BOOLEAN curveTake = FALSE;
    ULONG curveSerial = DpmCurveWindow(S, DtMs, &curveTake);
    ULONG target;

    DpmFillInput(Device, S, T, DtMs, Inflight, &in, &power);
    in.curve_serial = curveSerial;      // BD-228: the recall counts only under the curve it was confirmed with
    S->Gov.stable = InterlockedCompareExchange(&S->Stable, 0, 0) != 0;
    DpmTakeTune(S);
    target = S->SsOn ? DpmSsStep(Device, S, T, &in, &power) : DpmClassicStep(S, T, &in);
    DpmLogComputeSet(S, T, (ULONG)InterlockedCompareExchange(&S->ComputeContexts, 0, 0));
    // The joint power arm reads this tick's governor and decides the CPU limit; it never changes target.
    // BD-228: a release or a step up of its CPU cap ends the recall, because the CPU may now take more of the
    // package power than it had while the GPU held the recalled level. A raise this tick's step already chose
    // by the recall falls back to the ramp before it reaches the hardware.
    if (!S->SsOn && S->JointOn) {
        ULONG cap = S->Joint.cap_mhz;
        DpmJointTick(Device, S, &in);
        if (bc250_joint_relaxed(cap, S->Joint.cap_mhz)) target = bc250_dpm_recall_revoke(&S->Gov, target);
    }
    // BD-275: from the start of a system power transition until S0 the governor holds the floor, so the start that
    // DpmSystemPower ended clean is not marked again on the way down.
    target = bc250_dpm_system_down_target(target, InterlockedCompareExchange(&S->SystemDown, 0, 0) != 0);
    target = DpmSessionMark(S, T, target, DtMs);
    T->Target = target;
    DpmApplyTarget(Device, S, T, target, curveTake, curveSerial);
}

// The SMU's own read of the operating point, every BC250_DPM_VERIFY_MS. A read that does not match the level the
// governor committed asks for a resync before the next decision. WasGoverning is the state before this tick's
// policy ran: a tick that gave up in between verifies nothing.
static void DpmVerifyClock(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T, ULONGLONG Now,
                           BOOLEAN WasGoverning)
{
    ULONG mhz = 0, vid = 0;
    LONG degrees = 0;

    T->NextVerify = Now + 10000ull * BC250_DPM_VERIFY_MS;
    if (!NT_SUCCESS(SmuReadClock(&Device->Smu, &mhz, &vid, &degrees))) return;
    T->ObservedMHz = mhz;
    T->ObservedVid = vid;
    T->ClockAt = KeQueryInterruptTime();
    // Against the active curve, for the same reason as DpmResyncLevel (0.7.210).
    if (WasGoverning && Governing(S) &&
        (mhz != bc250_dpm_level_mhz(S->Gov.level) || vid != DpmLevelVid(S, S->Gov.level))) {
        GuardLog("dpm: readback %lu MHz VID %lu is not the committed %lu MHz VID %lu: resync", mhz, vid,
                 bc250_dpm_level_mhz(S->Gov.level), DpmLevelVid(S, S->Gov.level));
        InterlockedExchange(&S->Resync, 1);
    }
}

// The board's own hardware monitor (hwmon.c): the fan speed, the duty read-back and the chip's own
// temperature channels. Its own counter and not NextVerify, so a change to the SMU readback period
// cannot move the fan cadence. This thread is an ordinary system thread at PASSIVE_LEVEL, which is
// what the chip's port sequence needs, and it runs in fixed-lab mode as well as under DPM. The gate
// EnableHwmon decides whether anything happens at all; HwmonSample returns at once when it is closed.
static void DpmHwmonTick(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T, ULONGLONG Now)
{
    BC250_FAN_LOAD load;
    BC250_DPM_METRICS metrics;

    T->NextHwmon = Now + 10000ull * BC250_HWMON_PERIOD_MS;
    HwmonSample(Device);
    // The fan control's load feed (fan.h, rule 10 of bc250_fan.h): the mean busy share of the whole second,
    // the clock, and the socket power of the metrics table when it is fresh. The fan decides nothing from a
    // single 25 ms tick, so the governor hands over the window, not the sample. The clock is the level the
    // governor asks for while it governs, which is not a read-back of the chip: the read-back T->ObservedMHz
    // comes at most every BC250_DPM_VERIFY_MS and is what a start without a governor has.
    RtlZeroMemory(&load, sizeof(load));
    load.Valid = TRUE;
    load.BusyPermille = T->FanBusyMs != 0 ? (ULONG)(T->FanBusyWeighted / T->FanBusyMs) : T->Permille;
    load.Mhz = Governing(S) ? bc250_dpm_level_mhz(S->Gov.level) : T->ObservedMHz;
    load.PowerValid = SmuMetricsFill(Device, &metrics);
    load.SocketMw = load.PowerValid ? metrics.SocketPowerMw : 0;
    T->FanBusyWeighted = 0;
    T->FanBusyMs = 0;
    // The fan control (fan.c) on the sample just taken and this tick's Tctl. Its own gate, EnableFanControl,
    // decides whether it writes anything; with the gate closed it only publishes its state.
    FanStep(Device, T->TemperatureMc, T->TemperatureValid, &load);
}

// The periodic telemetry block of the driver log.
// BD-097: at the idle point the block comes every IdleLogMs (120 s by default) instead of every 5 s.
// Its twelve lines a tick used to fill the 768 wrapping lines of the ring in about five minutes, so an idle
// desktop lost every event (a mode set, a refusal) before anyone read it; at 60 s the measured idle ring
// still held only about 3000 s of the plan's 3600 s. The rule is dpm_log_cadence.h, which the host test
// drives. The check still runs every 5 s, so the first block after the governor leaves the idle point comes
// within 5 s, and a trial's stream keeps its cadence.
static void DpmLogBlock(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T, ULONGLONG Now)
{
    BC250_DPM_SNAP snap;
    struct bc250_dpm_tune defaults;
    ULONG serial;
    KIRQL irql;

    T->NextLog = Now + 10000ull * BC250_DPM_LOG_MS;
    KeAcquireSpinLock(&S->SnapLock, &irql);
    snap = S->Snap;
    serial = S->TuneSerial;
    KeReleaseSpinLock(&S->SnapLock, irql);
    if (!Bc250DpmTelemetryDue((snap.Flags & BC250_DPM_FLAG_IDLE) != 0, T->IdleLogMs, T->LastLog, Now)) return;
    T->LastLog = Now;
    DpmLogLine("telemetry", &snap);
    DpmLogIdleLine("telemetry", &snap);
    DpmLogComputeLine("telemetry", &snap);
    DpmLogRecallLine("telemetry", &snap);
    DpmLogSustainLine("telemetry", &snap);
    DpmLogJointLine("telemetry", &snap);
    if (snap.SsOn)
        GuardLog("dpm: telemetry ss: alpha %ld/1024 teff %ld mC", snap.SsAlphaQ10, snap.SsTeffGpuMc);
    // BD-281: the rate rule's and the high-clock zone's counters, only in a block after a change. This thread owns
    // S->Gov (DpmTick runs under TickLock), so the counters are read without the snapshot.
    if (S->Gov.rate_steps != T->BurstRateSteps || S->Gov.high_steps != T->BurstHighSteps ||
        S->Gov.high_holds != T->BurstHighHolds) {
        T->BurstRateSteps = S->Gov.rate_steps;
        T->BurstHighSteps = S->Gov.high_steps;
        T->BurstHighHolds = S->Gov.high_holds;
        GuardLog("dpm: telemetry burst: rate steps %lu levels %lu, high-zone steps %lu holds %lu, rate %d mC/s",
                 T->BurstRateSteps, (ULONG)S->Gov.rate_levels, T->BurstHighSteps, T->BurstHighHolds,
                 S->Gov.rate_last_mc_per_s);
    }
    HwmonLogLine(Device, "telemetry");
    SmuMetricsLogLine(Device, "telemetry");
    FanLogLine(Device, "telemetry");
    DpmLogCurveLine("telemetry", &snap);
    // A tuned governor says so next to every telemetry line (a trial's kernel stream then shows what ran).
    bc250_dpm_tune_default(&defaults);
    if (!TuneEqual(&S->Gov.tune, &defaults) || serial != S->TuneTaken)
        DpmLogTune("tune", &S->Gov.tune, serial, S->TuneTaken, S->Gov.floor_ticks, S->Gov.soft_releases, &snap);
}

static void DpmTick(BC250_DEVICE* Device, BC250_DPM_STATE* S, DPM_TICK* T)
{
    ULONGLONG now = KeQueryInterruptTime();
    BOOLEAN inflight = FALSE;
    ULONG dtMs = DpmAccountBusy(Device, S, T, now, &inflight);
    NTSTATUS status;
    BOOLEAN governing;

    if (InterlockedCompareExchange(&S->Paused, 0, 0)) {
        // Out of D0: what the fan's load feed had gathered goes, because the step that would have read it never
        // runs (FanPause gave the fan back already).
        T->FanBusyWeighted = 0;
        T->FanBusyMs = 0;
        DpmPublish(Device, S, T, TRUE);
        return;
    }
    T->FanBusyWeighted += (ULONGLONG)T->Permille * dtMs;
    T->FanBusyMs += dtMs;
    status = SmuReadTemperature(&Device->Smu, &T->TemperatureMc);
    T->TemperatureValid = NT_SUCCESS(status);
    // The SMU metrics table (0.7.215, smu_metrics.c): at most one read a second, on its own clock, before
    // the policy so the optional software socket-power ceiling (Issue #48) sees fresh readings with zero
    // extra mailbox traffic. Fixed-lab starts read it too; a paused governor returned above.
    SmuMetricsSample(Device);
    governing = Governing(S);
    if (governing && InterlockedExchange(&S->Resync, 0)) DpmResyncLevel(Device, S, T);
    governing = Governing(S);
    if (governing)
        DpmGovernTick(Device, S, T, dtMs, inflight);
    else {
        // Fixed-lab: the same average, for the telemetry, and nothing else.
        S->Gov.avg_permille = (S->Gov.avg_permille * 3u + T->Permille + 2u) / 4u;
        T->Target = S->Gov.level;
        // A governor that gave up after SMU failures takes the joint arm's cap with it (0.7.216.7).
        DpmJointEnd(Device, S, "the governor stopped governing");
    }
    if (now >= T->NextVerify) DpmVerifyClock(Device, S, T, now, governing);
    // SmuMetricsSample(Device) already ran on its 1 Hz clock above before the policy.
    if (now >= T->NextHwmon) DpmHwmonTick(Device, S, T, now);
    DpmPublish(Device, S, T, TRUE);
    if (now >= T->NextLog) DpmLogBlock(Device, S, T, now);
}

static KSTART_ROUTINE DpmThread;
static void DpmThread(_In_ PVOID Context)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;
    BC250_DPM_STATE* s = &device->Dpm;
    LARGE_INTEGER period;
    DPM_TICK tick;

    RtlZeroMemory(&tick, sizeof(tick));
    tick.Begin = tick.Last = KeQueryInterruptTime();
    tick.LastBusy = DpmBusyTotal(device, s, tick.Begin, NULL);
    tick.NextVerify = tick.Begin;
    tick.NextHwmon = tick.Begin;
    tick.NextLog = tick.Begin + 10000ull * BC250_DPM_LOG_MS;
    // Read once per thread start (PASSIVE_LEVEL here). 0 or a value at or below the 5 s period gives the old cadence;
    // out of range takes the default, said in the log.
    tick.IdleLogMs = GuardReadSetting(DPM_SETTING_IDLE_LOG, BC250_DPM_IDLE_LOG_MS);
    if (tick.IdleLogMs != Bc250DpmIdleLogMs(tick.IdleLogMs)) {
        GuardLog("dpm: TelemetryIdleLogMs %lu out of range (max %lu), %lu used", tick.IdleLogMs,
                 BC250_DPM_IDLE_LOG_MAX_MS, BC250_DPM_IDLE_LOG_MS);
        tick.IdleLogMs = Bc250DpmIdleLogMs(tick.IdleLogMs);
    }
    GuardLog("dpm: telemetry in the log every %lu ms, every %lu ms at the idle point", BC250_DPM_LOG_MS,
             Bc250DpmTelemetryPeriodMs(1, tick.IdleLogMs));
    period.QuadPart = -10000ll * BC250_DPM_TICK_MS;
    while (KeWaitForSingleObject(&s->StopEvent, Executive, KernelMode, FALSE, &period) == STATUS_TIMEOUT) {
        KeWaitForSingleObject(&s->TickLock, Executive, KernelMode, FALSE, NULL);
        DpmTick(device, s, &tick);
        KeReleaseMutex(&s->TickLock, FALSE);
    }
    // The last tick's telemetry stays readable after the stop.
    DpmPublish(device, s, &tick, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

// The idle state's three settings, read once per start and handed to the policy (0.7.207). A refused value
// leaves the state off and says so: the clock then behaves as it did in 0.7.205. Absent values are the
// defaults of bc250_dpm.h, so a lab machine with no DpmIdle* value at all runs the 500 MHz idle point.
// A start that does not govern (fixed-lab, an unconfirmed or unclean DPM request, no SMU owner) never reaches
// bc250_dpm_step, so the state could not act: it stays off, the log says why, and the escape and the CLI then
// read "off" instead of naming a point that nothing would ever apply (0.7.207, review).
// PASSIVE_LEVEL, under Lock, before the governor thread exists.
static void DpmConfigureIdle(BC250_DPM_STATE* S, BOOLEAN Dpm)
{
    unsigned int mhz = 0, hold = 0, permille = 0, leave = 0;
    BOOLEAN mhzPresent, holdPresent, busyPresent, leavePresent;
    enum bc250_dpm_idle_error error;

    if (!Dpm) {
        // bc250_dpm_init left the state off; nothing to configure and nothing to publish.
        GuardLog("dpm: idle state off: this start does not govern the clock (reason %lu)", S->Decision.reason);
        return;
    }
    mhzPresent = QueryPresent(DPM_SETTING_IDLE_MHZ, &mhz);
    holdPresent = QueryPresent(DPM_SETTING_IDLE_HOLD, &hold);
    busyPresent = QueryPresent(DPM_SETTING_IDLE_BUSY, &permille);
    if (!mhzPresent) mhz = BC250_DPM_IDLE_MHZ;
    if (!holdPresent) hold = BC250_DPM_IDLE_HOLD_MS;
    if (!busyPresent) permille = BC250_DPM_IDLE_BUSY_PERMILLE;
    error = bc250_dpm_idle_config(&S->Gov, mhz, hold, permille);
    // The slow exit's share (0.7.216.6, DpmIdleLeavePermille): the idle point holds while the trailing window's work
    // stays under it, and a desktop frame on the GFX ring no longer leaves the point by itself. Only for a state the
    // three values above turned on; a refused value turns the state off and is logged like the others.
    leavePresent = QueryPresent(DPM_SETTING_IDLE_LEAVE, &leave);
    if (!leavePresent) leave = BC250_DPM_IDLE_LEAVE_PERMILLE;
    if (error == BC250_DPM_IDLE_OK && S->Gov.idle_on) error = bc250_dpm_idle_set_leave(&S->Gov, leave);
    GuardLog("dpm: idle DpmIdleMHz %lu%s hold %lu ms%s under %lu permille%s -> %s (error %d)", (ULONG)mhz,
             mhzPresent ? "" : " (absent)", (ULONG)hold, holdPresent ? "" : " (absent)", (ULONG)permille,
             busyPresent ? "" : " (absent)",
             bc250_dpm_idle_mhz(&S->Gov) ? "on" : (mhz == 0 ? "off by setting" : "off"), (int)error);
    GuardLog("dpm: idle DpmIdleLeavePermille %lu%s: leaves at %lu permille over the window, or %lu in one tick",
             (ULONG)leave, leavePresent ? "" : " (absent)", (ULONG)S->Gov.idle_leave_permille,
             (ULONG)BC250_DPM_IDLE_EXIT_PERMILLE);
}

// The joint power arm's switch (0.7.216.7, C62; default on from Perf Wave 3): absent or non-zero runs it in a
// governing start, and 0 disables it for bisect. A start that does not govern never reaches bc250_dpm_step, so the
// arm could not act there and stays off.
// PASSIVE_LEVEL, under Lock, before the governor thread exists.
static void DpmConfigureJoint(BC250_DPM_STATE* S, BOOLEAN Dpm)
{
    unsigned int value = BC250_DPM_JOINT_GOVERNOR;
    BOOLEAN present = QueryPresent(DPM_SETTING_JOINT, &value);
    if (!present) value = BC250_DPM_JOINT_GOVERNOR;
    bc250_joint_init(&S->Joint);
    S->JointOn = (Dpm && value != 0u) ? TRUE : FALSE;
    GuardLog("dpm: joint power arm DpmJointGovernor %lu%s -> %s", (ULONG)value, present ? "" : " (absent)",
             S->JointOn ? "on: the CPU limit comes down while the GPU is bound and held by heat"
                        : (Dpm ? "off" : "off: this start does not govern the clock"));
}

// The compute threshold set (BD-127): one switch and three thresholds, read once per start and handed to the policy.
// A refused threshold leaves this start with the three defaults of bc250_dpm.h and says so; the set then still runs
// with them, because the defaults are what the lab measured. The switch is NOT refused with them
// (bc250_dpm_set_compute applies it either way): one key carries both, so a typo in a threshold must not hold a
// default-on power policy on against a DpmComputeProfile 0 written to bisect a regression (BD-127 review).
// The set selects nothing by itself: a start whose GPU never gets a compute context governs exactly as 0.7.216.7 did.
// A start that does not govern never reaches bc250_dpm_step, so the set could not act there either.
// PASSIVE_LEVEL, under Lock, before the governor thread exists.
static void DpmConfigureCompute(BC250_DPM_STATE* S, BOOLEAN Dpm)
{
    struct bc250_dpm_compute compute;
    unsigned int on = 0, up = 0, target = 0, down = 0;
    BOOLEAN onPresent, upPresent, targetPresent, downPresent;
    enum bc250_dpm_tune_error error;

    bc250_dpm_compute_default(&compute);
    InterlockedExchange(&S->ComputeContexts, 0);     // a new start counts the contexts of this start alone
    InterlockedExchange64(&S->ComputeWorkAt, 0);
    onPresent = QueryPresent(DPM_SETTING_COMPUTE, &on);
    upPresent = QueryPresent(DPM_SETTING_COMPUTE_UP, &up);
    targetPresent = QueryPresent(DPM_SETTING_COMPUTE_TARGET, &target);
    downPresent = QueryPresent(DPM_SETTING_COMPUTE_DOWN, &down);
    if (!onPresent) on = BC250_DPM_COMPUTE_PROFILE;
    if (upPresent) compute.up_permille = up;
    if (targetPresent) compute.target_permille = target;
    if (downPresent) compute.down_permille = down;
    // Only 0 turns it off, as DpmThermalZone does: anything else, an absent value included, is the default, so a
    // typo in THIS value never switches a measured default off silently. A typo in one of the three thresholds
    // cannot switch it on either: bc250_dpm_set_compute applies the switch whether it takes the thresholds or not.
    compute.on = (on != 0u) ? 1 : 0;
    error = bc250_dpm_set_compute(&S->Gov, &compute);   // the thread does not exist yet: no lock needed for Gov
    // Two lines, by the rule of the guardlog-width gate: one would be some 220 characters at its widest.
    GuardLog("dpm: compute set DpmComputeProfile %lu%s -> %s, error %d", (ULONG)on,
             onPresent ? "" : " (absent)", S->Gov.compute.on ? "on" : "off", (int)error);
    GuardLog("dpm: compute set up %lu target %lu down %lu permille%s",
             (ULONG)S->Gov.compute.up_permille, (ULONG)S->Gov.compute.target_permille,
             (ULONG)S->Gov.compute.down_permille,
             error == BC250_DPM_TUNE_OK ? "" : " (the refused values were not taken)");
    GuardLog("dpm: compute set: in force for %lu ms after a submission of a compute context%s",
             (ULONG)BC250_DPM_COMPUTE_WORK_MS, Dpm ? "" : " (this start does not govern the clock)");
}

// The soft thermal zone's one switch (0.7.213, BD-087). DpmThermalZone 0 runs the 0.7.212 thermal rules for this whole
// start: the hot cap at 87 C is then the only rule that reads the temperature, there is no soft release and the warm zone
// is back at 87 C. Anything else, including an absent value, runs the zone with the defaults of bc250_dpm.h, which is
// what the search over the recorded sessions picked. The switch is for bisecting a regression against the rules the lab
// measured before this change, so it acts once, at the start, on both copies of the tune: the escape's (S->Tune, with its
// serial bumped so a reader sees the change) and the governor's own (S->Gov.tune, which the thread will run with). A
// run-time RUN_DPM_TUNE reset goes back to the shim's defaults and therefore turns the zone on again; the escape's
// THERMAL operation is the way to set the zone's numbers while a start runs.
// PASSIVE_LEVEL, under Lock, before the governor thread exists.
static void DpmConfigureZone(BC250_DPM_STATE* S, BOOLEAN Dpm)
{
    unsigned int value = 0;
    BOOLEAN present = QueryPresent(DPM_SETTING_ZONE, &value);
    BOOLEAN off = present && value == 0;
    enum bc250_dpm_tune_error error = BC250_DPM_TUNE_OK;

    if (off) {
        struct bc250_dpm_tune tune;
        ULONG serial;
        KIRQL irql;
        bc250_dpm_tune_default(&tune);
        bc250_dpm_tune_zone_off(&tune);
        error = bc250_dpm_set_tune(&S->Gov, &tune);     // the thread does not exist yet: no lock needed for Gov
        if (error == BC250_DPM_TUNE_OK) {
            KeAcquireSpinLock(&S->SnapLock, &irql);
            S->Tune = tune;
            serial = ++S->TuneSerial;
            KeReleaseSpinLock(&S->SnapLock, irql);
            S->TuneTaken = S->TuneRefused = serial;
        }
    }
    GuardLog("dpm: thermal zone DpmThermalZone %lu%s -> %s, error %d", (ULONG)value, present ? "" : " (absent)",
             bc250_dpm_zone_mc(&S->Gov.tune) ? "on" : "off", (int)error);
    GuardLog("dpm: thermal zone: steps from %d mC, no raise from %d mC%s",
             bc250_dpm_zone_mc(&S->Gov.tune) ? bc250_dpm_zone_mc(&S->Gov.tune) : (int)BC250_DPM_HOT_MC,
             bc250_dpm_warm_mc(&S->Gov.tune), Dpm ? "" : " (this start does not govern the clock)");
}

// Opt-in software socket-power ceiling (Issue #48): DpmPowerCapW 0 (absent/default) disables it; 60..150 W in
// 5 W steps caps GPU clocks via bc250_dpm_step using the existing 1 Hz SMU metrics table. Composes with
// DpmConfigureZone; invalid values are logged and ignored (0 = off). PASSIVE_LEVEL, under Lock, before thread.
static void DpmConfigurePowerCap(BC250_DPM_STATE* S, BOOLEAN Dpm)
{
    unsigned int capW = 0;
    BOOLEAN present = QueryPresent(DPM_SETTING_POWER_CAP_W, &capW);
    enum bc250_dpm_tune_error error = BC250_DPM_TUNE_OK;

    if (Dpm && present && capW != 0u) {
        struct bc250_dpm_tune tune = S->Gov.tune;
        ULONG serial;
        KIRQL irql;
        tune.power_cap_w = capW;
        error = bc250_dpm_set_tune(&S->Gov, &tune);
        if (error == BC250_DPM_TUNE_OK) {
            KeAcquireSpinLock(&S->SnapLock, &irql);
            S->Tune = tune;
            serial = ++S->TuneSerial;
            KeReleaseSpinLock(&S->SnapLock, irql);
            S->TuneTaken = S->TuneRefused = serial;
        }
    }
    InterlockedExchange(&S->PowerCapActiveW, Dpm ? (LONG)S->Gov.tune.power_cap_w : 0);
    if (present || S->Gov.tune.power_cap_w != 0u)
        GuardLog("dpm: power cap DpmPowerCapW %lu%s -> %lu W, error %d%s", (ULONG)capW,
                 present ? "" : " (absent)", (ULONG)S->Gov.tune.power_cap_w, (int)error,
                 Dpm ? "" : " (this start does not govern)");
}

// BD-281: the rate rule and the high-clock zone, four values read once per start and handed to the policy. Absent values
// are the defaults of bc250_board_envelope.h, which turn both rules on. 0 in DpmThermalRate or DpmThermalHighZoneMc turns
// that rule off. A refused value keeps its rule on with the default and the log says so: these are safety rules, and a
// typo must not remove one. Both rules need the soft zone, so a start with DpmThermalZone 0 runs neither of them. A start
// that does not govern never reaches bc250_dpm_step, so the rules could not act there either.
// PASSIVE_LEVEL, under Lock, before the governor thread exists, after DpmConfigureZone.
static void DpmConfigureBurst(BC250_DPM_STATE* S, BOOLEAN Dpm)
{
    unsigned int rate = 0, from = 0, high = 0, mhz = 0;
    BOOLEAN ratePresent, fromPresent, highPresent, mhzPresent;
    enum bc250_dpm_burst_error error;
    const char* state;

    ratePresent = QueryPresent(DPM_SETTING_RATE, &rate);
    fromPresent = QueryPresent(DPM_SETTING_RATE_FROM, &from);
    highPresent = QueryPresent(DPM_SETTING_HIGH, &high);
    mhzPresent = QueryPresent(DPM_SETTING_HIGH_MHZ, &mhz);
    if (!ratePresent) rate = BC250_DPM_RATE_MC_PER_S;
    if (!fromPresent) from = BC250_DPM_RATE_FROM_MC;
    if (!highPresent) high = BC250_DPM_HIGH_ZONE_MC;
    if (!mhzPresent) mhz = BC250_DPM_HIGH_ZONE_MHZ;
    error = bc250_dpm_burst_config(&S->Gov, rate, from, high, mhz);   // the thread does not exist yet: no lock for Gov
    state = !Dpm ? "off: the start does not govern" : (!S->Gov.tune.zone_delta_mc ? "off: DpmThermalZone 0" : "on");
    S->BurstState = state;
    GuardLog("dpm: rate rule: DpmThermalRate %lu%s, DpmThermalRateFromMc %lu%s", (ULONG)rate,
             ratePresent ? "" : " (absent)", (ULONG)from, fromPresent ? "" : " (absent)");
    GuardLog("dpm: rate rule: %lu mC/s from %lu mC for %lu ms, %lu levels a step, one per %lu ms, error %d",
             (ULONG)S->Gov.rate_mc_per_s, (ULONG)S->Gov.rate_from_mc, (ULONG)BC250_DPM_RATE_CONFIRM_MS,
             (ULONG)BC250_DPM_RATE_LEVELS, (ULONG)BC250_DPM_RATE_STEP_MS, (int)error);
    GuardLog("dpm: high-clock zone: DpmThermalHighZoneMc %lu%s, DpmThermalHighZoneMHz %lu%s", (ULONG)high,
             highPresent ? "" : " (absent)", (ULONG)mhz, mhzPresent ? "" : " (absent)");
    GuardLog("dpm: high-clock zone: from %lu mC while the cap is above %lu MHz, up again under %lu mC",
             (ULONG)S->Gov.high_mc, bc250_dpm_level_mhz(S->Gov.high_level),
             S->Gov.high_mc ? (ULONG)(S->Gov.high_mc - BC250_DPM_HIGH_ZONE_HYST_MC) : 0ul);
    GuardLog("dpm: rate rule %s, high-clock zone %s", S->Gov.rate_mc_per_s ? state : "off by setting",
             S->Gov.high_mc ? state : "off by setting");
}

// BD-329: the sustained raise, on in every governing start with the hold of bc250_board_envelope.h. No registry value:
// a new setting is a new entry of the state catalog (driver/state/catalog.json), and a KMD built on another catalog
// does not load over an installed package (the MPO A1 s3 refusal of 2026-11-07), so the lab could not swap a candidate
// in. A bisect against the single-tick rule runs the KMD before this change. A start that does not govern never
// reaches bc250_dpm_step, so the rule could not act there either.
// PASSIVE_LEVEL, under Lock, before the governor thread exists.
static void DpmConfigureSustain(BC250_DPM_STATE* S, BOOLEAN Dpm)
{
    int accepted = bc250_dpm_sustain_config(&S->Gov, Dpm ? BC250_DPM_SUSTAIN_MS : 0u);   // no thread yet: no lock for Gov
    // BD-336: the word goes into every log summary as well (DpmLogSustainConfigLine).
    S->SustainState = Bc250DpmSustainState(Dpm, accepted);
    GuardLog("dpm: sustained raise: avg at %lu permille for %lu ms raises -> %s", (ULONG)S->Gov.tune.target_permille,
             (ULONG)S->Gov.sustain_hold_ms, S->SustainState);
}

// This start's V/F curve, with the same two-mark guard as DPM itself (docs/design/tuner.md, ADR 0020). A curve
// is on disk only after a KEEP, so what is read here once ran a whole trial window on this machine; the guard
// covers what a trial cannot see, which is a curve that is stable for 25 s and not stable for an hour, or one
// that survives the desktop and not the next game. A start that finds the pending mark of an earlier start drops
// the curve from the disk and runs the table's own line: one bad KEEP costs the curve, never the machine.
// A start that does not govern never applies a level, so it leaves the state at the table's line.
// PASSIVE_LEVEL, under Lock, before the governor thread exists.
static void DpmInstallCurve(BC250_DPM_STATE* S, const struct bc250_clock_curve* Curve)
{
    KIRQL irql;
    KeAcquireSpinLock(&S->SnapLock, &irql);
    bc250_dpm_curve_init(&S->Curve, Curve);
    KeReleaseSpinLock(&S->SnapLock, irql);
}

static void DpmConfigureCurve(BC250_DEVICE* Device, BC250_DPM_STATE* S, BOOLEAN Dpm)
{
    struct bc250_clock_curve curve;
    unsigned int trial = 0, pending = 0, confirmed = 0, wide = 0, sum;
    BOOLEAN any = FALSE, refused = FALSE, pendingPresent, trialPresent, widePresent;

    bc250_clock_curve_default(&curve);
    DpmInstallCurve(S, NULL);
    S->CurveMark = BC250_START_MARK_NONE;
    widePresent = QueryPresent(DPM_SETTING_WIDE_UV, &wide);
    S->WideUv = (Dpm && widePresent && wide == 1u) ? TRUE : FALSE;
    InterlockedExchange(&Device->Smu.WideUv, S->WideUv ? 1 : 0);
    if (widePresent)
        GuardLog("dpm: wide GPU undervolt DpmWideUv %lu -> %s (floor %lu mV)", (ULONG)wide,
                 S->WideUv ? "on" : "off", (ULONG)(S->WideUv ? BC250_CLOCK_WIDE_FLOOR_MV : BC250_CLOCK_FLOOR_MV));
    trialPresent = QueryPresent(DPM_SETTING_CURVE_TRIAL, &trial);
    if (!trialPresent) trial = BC250_DPM_CURVE_TRIAL_MS;
    if (trial < BC250_DPM_CURVE_TRIAL_MIN_MS) trial = BC250_DPM_CURVE_TRIAL_MIN_MS;
    if (trial > BC250_DPM_CURVE_TRIAL_MAX_MS) trial = BC250_DPM_CURVE_TRIAL_MAX_MS;
    S->CurveTrialMs = trial;
    if (!Dpm) {
        // The clock never leaves the floor here, and the floor's own voltage is not a curve's to change.
        GuardLog("dpm: curve off: this start does not govern the clock (reason %lu); trial window %lu ms",
                 S->Decision.reason, S->CurveTrialMs);
        StoreLogged(DPM_SETTING_CURVE_REASON, DPM_CURVE_REASON_NOT_GOVERNING);
        return;
    }
    pendingPresent = QueryPresent(DPM_SETTING_CURVE_PENDING, &pending);
    (void)QueryPresent(DPM_SETTING_CURVE_CONFIRMED, &confirmed);
    DpmReadCurve(S, &curve, &any, &refused);
    if (!DriverStateGroupEnabled(AMDGPU_STATE_GROUP_DPM)) return;
    if (Bc250DpmCurveDropAtStart(any, pendingPresent)) {
        GuardLog("dpm: the stored curve (mark 0x%04X) ran a start that never became healthy: the curve is "
                 "deleted and the table's own line runs", pending);
        any = FALSE;
    } else if (refused) {
        any = FALSE;
    }
    if (!any) {
        ULONG reason = pendingPresent ? DPM_CURVE_REASON_UNCONFIRMED
                                      : (refused ? DPM_CURVE_REASON_REFUSED : DPM_CURVE_REASON_NONE);
        // Nothing stored and nothing marked is the state of a machine nobody tuned: write no reason and leave
        // the key as it was, so a start on such a machine touches none of these values.
        if (pendingPresent || refused) {
            (void)DpmStoreCurve(S, NULL);
            StoreLogged(DPM_SETTING_CURVE_REASON, reason);
        }
        return;
    }
    sum = bc250_clock_curve_checksum(&curve);
    // Durable before the first transaction that carries the curve, or the table's own line instead.
    if (!NT_SUCCESS(GuardStoreSetting(DPM_SETTING_CURVE_PENDING, sum))) {
        GuardLog("dpm: the curve's pending mark is not durable: the table's own line runs this start");
        StoreLogged(DPM_SETTING_CURVE_REASON, DPM_CURVE_REASON_REGISTRY);
        return;
    }
    S->CurveMark = BC250_START_MARK_PENDING;
    DpmInstallCurve(S, &curve);
    StoreLogged(DPM_SETTING_CURVE_REASON, DPM_CURVE_REASON_OK);
    DpmLogCurve("stored", &curve);
    GuardLog("dpm: the stored curve runs this start: mark 0x%04X, earlier mark 0x%04X, trial window %lu ms",
             sum, confirmed, S->CurveTrialMs);
}

// StartDevice, last, after the start that set the floor (SmuPrepareClock) succeeded. PASSIVE_LEVEL.
// "Not above the floor" ends a start clean: the use goes out of the marker, and its bit in the snapshot with it. A
// failed write keeps both, so the next start reads the marker as it reads a dead machine. The caller holds TickLock or
// has joined the thread, so Session and Gov are its own.
static void DpmSessionEndClean(BC250_DPM_STATE* S, const char* Why)
{
    NTSTATUS status;
    KIRQL irql;
    if (!bc250_dpm_session_ends_clean(&S->Session, S->Gov.level)) return;
    status = DpmSessionOut(S);
    GuardLog("dpm: session ended clean at the %s, marker 0x%08X", Why, status);
    if (!NT_SUCCESS(status)) return;
    S->Session.marked = 0;
    S->Session.floor_ms = 0;
    KeAcquireSpinLock(&S->SnapLock, &irql);
    S->Snap.Flags &= ~BC250_DPM_FLAG_SESSION;
    KeReleaseSpinLock(&S->SnapLock, irql);
}

// BD-275: the start of a system power transition (Down) and the return to S0. dxgkrnl does not stop the adapter at a
// shutdown or a restart (interop.c, BD-059), so the start of the transition is where a clean restart can end the
// start: the clock goes to the floor and the session ends clean, as at a stop. From there to S0 the governor holds the
// floor (SystemDown), so nothing marks again on the way down. Before this, a restart less than
// BC250_DPM_SESSION_CLEAR_MS after a raise, and every restart with an administrator floor above the lab floor, left
// DpmSession on disk: the next start read a machine that died above the floor and closed DPM (DpmClosedReason 4).
// Two hooks call it, as in BD-059: \Callback\PowerState (DpmPowerCallback), sent before the system set-power IRP while
// the registry is still up, and DpmPause for a system action, for a notification that did not run or whose delete
// failed. PASSIVE_LEVEL.
static void DpmSystemPower(BC250_DEVICE* Device, BOOLEAN Down, const char* Why)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    DPM_TICK tick;

    if (!Down) {
        if (InterlockedExchange(&s->SystemDown, 0)) GuardLog("dpm: %s released: back in S0, the hold ends", Why);
        return;
    }
    // The tick in flight finishes first; the governor's state is ours until the release.
    KeWaitForSingleObject(&s->TickLock, Executive, KernelMode, FALSE, NULL);
    if (!InterlockedExchange(&s->SystemDown, 1)) GuardLog("dpm: %s: the governor holds the floor until S0", Why);
    RtlZeroMemory(&tick, sizeof(tick));
    // Out of D0 (Paused) there is no SMU traffic: DpmPause has applied the floor already, or the marker stays.
    if (!InterlockedCompareExchange(&s->Paused, 0, 0) && Governing(s) && s->Gov.level > BC250_DPM_FLOOR_LEVEL) {
        ULONG serial;
        KIRQL irql;
        KeAcquireSpinLock(&s->SnapLock, &irql);
        serial = s->Curve.serial;
        KeReleaseSpinLock(&s->SnapLock, irql);
        if (DpmApply(Device, s, &tick, BC250_DPM_FLOOR_LEVEL, "system power down")) DpmCurveApplied(s, serial);
    }
    DpmSessionEndClean(s, Why);
    KeReleaseMutex(&s->TickLock, FALSE);
}

// \Callback\PowerState, one registration per start with the device as the context. PO_CB_SYSTEM_STATE_LOCK with
// Argument2 0: a system sleep or shutdown is imminent, sent before the system set-power IRP; 1: back in S0. The
// registry and the SMU need PASSIVE_LEVEL, so a notification above it is left to DpmPause.
static VOID DpmPowerCallback(PVOID Context, PVOID Argument1, PVOID Argument2)
{
    if ((ULONG_PTR)Argument1 != PO_CB_SYSTEM_STATE_LOCK || Context == NULL) return;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    DpmSystemPower((BC250_DEVICE*)Context, Argument2 == NULL, "system power state lock");
}

// DpmStart, once the thread runs. Never fails the start: without the registration DpmPause is the only hook of a
// system transition, and the log line says so.
static void DpmPowerRegister(BC250_DEVICE* Device)
{
    NTSTATUS status = PowerNotifyRegister(&Device->Dpm.Power, DpmPowerCallback, Device);

    GuardLog("dpm: \\Callback\\PowerState registration 0x%08X%s", status,
             NT_SUCCESS(status) ? "" : ", only the adapter's D3 ends a start at a system transition");
}

// DpmStop, before the floor apply: the unregistration returns after a notification in progress has finished.
static void DpmPowerUnregister(BC250_DPM_STATE* S)
{
    PowerNotifyUnregister(&S->Power);
}

// The settings, and the marks that the starts before this one left. PASSIVE_LEVEL, under Lock.
static void DpmReadRequest(BC250_DEVICE* Device, struct bc250_dpm_request* R)
{
    R->smu_online = Device->Smu.Online ? 1 : 0;
    R->tier = Device->OcTier;            // OcTierStart ran before this start of the governor
    R->mode_present = QueryPresent(DPM_SETTING_MODE, &R->mode);
    R->max_present = QueryPresent(DPM_SETTING_MAX, &R->max_mhz);
    R->pending_present = QueryPresent(DPM_SETTING_PENDING, &R->pending);
    R->confirmed_present = QueryPresent(DPM_SETTING_CONFIRMED, &R->confirmed);
    R->session_present = QueryPresent(DPM_SETTING_SESSION, &R->session);
    R->starts_confirmed = Device->StartsConfirmed;
    R->boot_confirmed = GuardBootConfirmed();
    R->own_curve = R->session_present && DpmCurveStored();
    R->closed_present = QueryPresent(DPM_SETTING_CLOSED, &R->closed);
}

// This start holds the fixed floor, whatever was asked for.
static void DpmDecideFixed(struct bc250_dpm_decision* D, ULONG Reason)
{
    D->mode = BC250_DPM_MODE_FIXED;
    D->max_mhz = BC250_CLOCK_FLOOR_MHZ;
    D->max_level = BC250_DPM_FLOOR_LEVEL;
    D->reason = Reason;
    D->mark_pending = 0;
}

// What the decision of this start leaves on the disk, before the first clock change. A write that the decision needs
// and that does not reach the disk makes this start a fixed one. PASSIVE_LEVEL, under Lock.
static void DpmPersistDecision(BC250_DPM_STATE* S, const struct bc250_dpm_request* R)
{
    struct bc250_dpm_decision* d = &S->Decision;
    NTSTATUS marked = STATUS_SUCCESS;

    // The marker first: without it the next death would read as the first one again.
    if (d->marker.store) marked = StoreLogged(DPM_SETTING_SESSION, d->marker.value);
    if (d->force_fixed) {
        GuardLog("dpm: falling back to fixed-lab and writing DpmMode = 0: %s (pending 0x%08X, session 0x%08X)",
                 d->reason == BC250_DPM_REASON_UNCONFIRMED ? "an earlier DPM start was never confirmed" :
                 "an earlier start ended above the floor", R->pending, R->session);
        // The record is the shim's answer, not this reason read again: what the host test asserts is what the
        // key gets (DpmGiveUp has no shim decision and names its own reason).
        PersistFallback(d->closed_reason);
    } else {
        if (!NT_SUCCESS(marked))
            DpmDecideFixed(d, BC250_DPM_REASON_REGISTRY);
        else if (d->marker.died)
            GuardLog("dpm: the last start ended above the floor (session 0x%08X), the first time: DPM stays on", R->session);
        if (d->clear_pending) (void)DeleteLogged(DPM_SETTING_PENDING);
        if (d->marker.remove) (void)DeleteLogged(DPM_SETTING_SESSION);
        if (d->clear_closed) {
            // DpmMode is not 0 any more: the tester or a repair wrote over the fallback, so its record goes.
            (void)DeleteLogged(DPM_SETTING_CLOSED);
            GuardLog("dpm: DpmClosedReason %lu deleted: DpmMode %lu replaces the fallback", R->closed, R->mode);
        }
    }
    if (d->mark_pending) {
        // Durable before the first raise, or no DPM at all.
        NTSTATUS status = GuardStoreSetting(DPM_SETTING_PENDING, d->encoded);
        if (!NT_SUCCESS(status)) {
            GuardLog("dpm: pending mark not durable 0x%08X, running fixed-lab", status);
            DpmDecideFixed(d, BC250_DPM_REASON_REGISTRY);
        } else S->Mark = BC250_START_MARK_PENDING;
    } else if (d->confirmed && d->mode == BC250_DPM_MODE_DPM) S->Mark = BC250_START_MARK_CONFIRMED;
    if (R->smu_online) {
        (void)StoreLogged(DPM_SETTING_LAST_MODE, d->mode);
        (void)StoreLogged(DPM_SETTING_LAST_REASON, d->reason);
    }
}

// This start does not govern: the floor, and no curve of its own.
static void DpmHoldFloor(BC250_DEVICE* Device, BC250_DPM_STATE* S)
{
    bc250_dpm_init(&S->Gov, BC250_DPM_FLOOR_LEVEL);
    S->BurstState = "off: the start does not govern";
    S->SustainState = Bc250DpmSustainState(0, 0);
    DpmInstallCurve(S, NULL);           // the table's own line: nothing here applies a level
    DpmPublish(Device, S, NULL, FALSE);
}

// The stored settings of this start cannot be read: the fixed floor, and no governor thread.
// The pending mark of the request stays on the disk, so the next start falls back; no confirmation of this start may
// remove it. The mark of the curve is different: the curve did not run, so a confirmation may remove it.
static void DpmRefuseStart(BC250_DEVICE* Device, BC250_DPM_STATE* S)
{
    DpmDecideFixed(&S->Decision, BC250_DPM_REASON_REGISTRY);
    S->Decision.confirmed = 0;
    S->Mark = BC250_START_MARK_NONE;
    S->JointOn = FALSE;
    S->SsOn = FALSE;
    S->WideUv = FALSE;
    InterlockedExchange(&Device->Smu.WideUv, 0);
    InterlockedExchange(&Device->Smu.PassiveClock, 0);
    InterlockedExchange(&S->PowerCapActiveW, 0);
    DpmHoldFloor(Device, S);
    GuardLog("dpm: state read refused, fixed floor and no governor worker");
}

void DpmStart(BC250_DEVICE* Device)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    struct bc250_dpm_decision* d = &s->Decision;
    struct bc250_dpm_request r;
    OBJECT_ATTRIBUTES attributes;
    HANDLE handle;
    NTSTATUS status;

    DpmLock(s);
    if (s->Created) { DpmUnlock(s); return; }
    {
        // Runtime tuning is never carried into a new start: the defaults, and a log line when that drops something.
        struct bc250_dpm_tune old, defaults;
        ULONG serial;
        KIRQL irql;
        bc250_dpm_tune_default(&defaults);
        KeAcquireSpinLock(&s->SnapLock, &irql);
        old = s->Tune;
        s->Tune = defaults;
        if (!TuneEqual(&old, &defaults)) s->TuneSerial++;
        serial = s->TuneSerial;
        KeReleaseSpinLock(&s->SnapLock, irql);
        // bc250_dpm_init below gives Gov the defaults too: the thread starts with this serial taken.
        s->TuneTaken = s->TuneRefused = serial;
        if (!TuneEqual(&old, &defaults)) DpmLogTuneChange("start", &old, &defaults, serial);
    }
    RtlZeroMemory(&r, sizeof(r));
    RtlZeroMemory(d, sizeof(*d));
    RtlZeroMemory(&s->Session, sizeof(s->Session));
    s->Mark = s->CurveMark = BC250_START_MARK_NONE;
    s->GaveUp = FALSE;
    s->ErrorsInRow = 0;
    InterlockedExchange(&s->Paused, 0);
    InterlockedExchange(&s->SystemDown, 0);
    InterlockedExchange(&s->Resync, 0);
    InterlockedExchange(&s->Stable, 0);
    InterlockedExchange64(&s->BusySince, 0);
    InterlockedExchange64(&s->BusyAccum, 0);
    InterlockedExchange(&s->HwSamples, 0);
    InterlockedExchange(&s->HwGfxActive, 0);
    InterlockedExchange(&s->HwSdmaActive, 0);
    KeClearEvent(&s->StopEvent);
    s->Generation = Device->StartHealth.Generation;
    s->JointOn = FALSE;                 // DpmConfigureJoint below, in a start that governs
    s->SsOn = FALSE;
    s->WideUv = FALSE;
    InterlockedExchange(&Device->Smu.WideUv, 0);
    InterlockedExchange(&s->PowerCapActiveW, 0);
    bc250_joint_init(&s->Joint);

    if (!Device->FullWddm ||
        !bc250_board_supported((unsigned)InterlockedCompareExchange(&Device->BoardMemoryProviderId, 0, 0))) {
        d->reason = BC250_DPM_REASON_NOT_RUN;
        DpmHoldFloor(Device, s);
        DpmUnlock(s);
        return;
    }
    DpmReadRequest(Device, &r);
    if (!DriverStateGroupEnabled(AMDGPU_STATE_GROUP_DPM)) {
        DpmRefuseStart(Device, s);
        DpmUnlock(s);
        return;
    }
    // Honor the passive mode latched by startup.c (SmuObserveClock vs SmuPrepareClock) so mid-start registry edits
    // cannot split clock preparation from governor policy ("apply": "next-start").
    if (r.smu_online) {
        if (DpmIsPassive(Device)) {
            r.mode_present = 1;
            r.mode = BC250_DPM_MODE_PASSIVE;
        } else if (r.mode_present && r.mode == BC250_DPM_MODE_PASSIVE) {
            r.mode = BC250_DPM_MODE_FIXED;
        }
    }
    bc250_dpm_decide(&r, d);
    DpmPersistDecision(s, &r);
    bc250_dpm_init(&s->Gov, d->max_level);
    DpmConfigureZone(s, d->mode == BC250_DPM_MODE_DPM);
    DpmConfigurePowerCap(s, d->mode == BC250_DPM_MODE_DPM);
    DpmConfigureBurst(s, d->mode == BC250_DPM_MODE_DPM);     // BD-281, after the zone: it reads the zone's switch
    DpmConfigureCompute(s, d->mode == BC250_DPM_MODE_DPM);
    DpmConfigureSustain(s, d->mode == BC250_DPM_MODE_DPM);  // BD-329
    DpmConfigureIdle(s, d->mode == BC250_DPM_MODE_DPM);
    DpmConfigureCurve(Device, s, d->mode == BC250_DPM_MODE_DPM);
    DpmConfigureJoint(s, d->mode == BC250_DPM_MODE_DPM && r.smu_online);
    {
        BOOLEAN boardOk = bc250_board_supported((unsigned)InterlockedCompareExchange(
            &Device->BoardMemoryProviderId, 0, 0)) ? TRUE : FALSE;
        ULONG govMode = GuardDpmGovernorMode();
        s->SsOn = (d->mode == BC250_DPM_MODE_DPM && r.smu_online && boardOk && govMode == 1u) ? TRUE : FALSE;
        bc250_dpm_ss_init(&s->Ss, d->max_level);
        bc250_dpm_ss_sync_config(&s->Ss, &s->Gov);
        if (govMode != 0u || s->SsOn)
            GuardLog("dpm: governor mode DpmGovernorMode %lu (board %u) -> %s", govMode, boardOk ? 1u : 0u,
                     s->SsOn ? "state-space-q10" : "scalar");
    }
    if (!DriverStateGroupEnabled(AMDGPU_STATE_GROUP_DPM)) {
        DpmRefuseStart(Device, s);
        DpmUnlock(s);
        return;
    }
    GuardLog("dpm: DpmMode %lu%.9s DpmMaxMHz %lu%.9s -> %.9s, ceiling %lu MHz, reason %lu%s", r.mode,
             r.mode_present ? "" : " (absent)", r.max_mhz, r.max_present ? "" : " (absent)",
             d->mode == BC250_DPM_MODE_DPM ? "DPM" : (d->mode == BC250_DPM_MODE_PASSIVE ? "passive" : "fixed-lab"),
             d->max_mhz, d->reason, Bc250StartMarkText(s->Mark));
    if (d->clamped)
        GuardLog("dpm: DpmMaxMHz %lu is above the ceiling of overclock tier %lu: %lu MHz runs", r.max_mhz, r.tier,
                 d->max_mhz);
    if (!r.smu_online) {
        s->WideUv = FALSE;
        InterlockedExchange(&Device->Smu.WideUv, 0);
        InterlockedExchange(&Device->Smu.PassiveClock, 0);
        InterlockedExchange(&s->PowerCapActiveW, 0);
        DpmPublish(Device, s, NULL, FALSE);
        DpmUnlock(s);
        return;
    }
    if (d->mode == BC250_DPM_MODE_DPM) InterlockedExchange(&Device->Smu.GovernorActive, 1);
    InterlockedExchange(&Device->Smu.PassiveClock, d->mode == BC250_DPM_MODE_PASSIVE ? 1 : 0);
    DpmPublish(Device, s, NULL, FALSE);
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    status = PsCreateSystemThread(&handle, THREAD_ALL_ACCESS, &attributes, NULL, NULL, DpmThread, Device);
    if (NT_SUCCESS(status)) {
        status = ObReferenceObjectByHandle(handle, SYNCHRONIZE, *PsThreadType, KernelMode, (PVOID*)&s->Thread, NULL);
        if (!NT_SUCCESS(status)) {
            // Without the object there is nothing to join at Stop: end it now.
            KeSetEvent(&s->StopEvent, IO_NO_INCREMENT, FALSE);
            (void)ZwWaitForSingleObject(handle, FALSE, NULL);
            s->Thread = NULL;
        }
        ZwClose(handle);
    }
    if (!NT_SUCCESS(status)) {
        s->WideUv = FALSE;
        InterlockedExchange(&Device->Smu.WideUv, 0);
        InterlockedExchange(&s->PowerCapActiveW, 0);
        InterlockedExchange(&Device->Smu.GovernorActive, 0);
        GuardLog("dpm: governor thread NOT started 0x%08X, %s", status,
                 d->mode == BC250_DPM_MODE_PASSIVE ? "firmware keeps the clock" : "the clock stays at the floor");
    } else {
        s->Created = TRUE;
        // Without the sampler every tick falls back to the submit accounting; the governor still runs.
        s->HwTimer = ExAllocateTimer(DpmHwSample, Device, EX_TIMER_HIGH_RESOLUTION);
        if (s->HwTimer != NULL)
            (void)ExSetTimer(s->HwTimer, -10ll * BC250_DPM_HW_SAMPLE_US, 10ll * BC250_DPM_HW_SAMPLE_US, NULL);
        GuardLog("dpm: hardware busy sampler %s, every %lu us", s->HwTimer != NULL ? "running" : "NOT allocated (submit accounting only)",
                 (ULONG)BC250_DPM_HW_SAMPLE_US);
        DpmPowerRegister(Device);
    }
    DpmUnlock(s);
}

// StopDevice (before SmuOwnerStop) and RemoveDevice. Joins the thread, leaves the floor behind, and
// clears the session marker of a clean stop. PASSIVE_LEVEL, idempotent.
void DpmStop(BC250_DEVICE* Device)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    DPM_TICK tick;
    ULONG serial = 0;

    DpmLock(s);
    if (!s->Created) {
        s->WideUv = FALSE;
        InterlockedExchange(&Device->Smu.WideUv, 0);
        InterlockedExchange(&Device->Smu.PassiveClock, 0);
        InterlockedExchange(&s->PowerCapActiveW, 0);
        DpmUnlock(s);
        return;
    }
    // BD-275: no system power notification may run DpmSystemPower beside the floor apply below.
    DpmPowerUnregister(s);
    // The sampler first: after this no callback runs or will run (Wait), before the mapping can go.
    if (s->HwTimer != NULL) {
        (void)ExDeleteTimer(s->HwTimer, TRUE, TRUE, NULL);
        s->HwTimer = NULL;
    }
    KeSetEvent(&s->StopEvent, IO_NO_INCREMENT, FALSE);
    (void)KeWaitForSingleObject(s->Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(s->Thread);
    s->Thread = NULL;
    s->Created = FALSE;
    RtlZeroMemory(&tick, sizeof(tick));
    // A trial never outlives the start that began it: the stored curve goes back before the floor apply below,
    // so the clock this driver leaves behind carries a voltage somebody kept, not one somebody was trying.
    {
        BOOLEAN reverted;
        KIRQL irql;
        KeAcquireSpinLock(&s->SnapLock, &irql);
        reverted = bc250_dpm_curve_cancel(&s->Curve) ? TRUE : FALSE;
        (void)bc250_dpm_curve_take(&s->Curve);
        serial = s->Curve.serial;
        KeReleaseSpinLock(&s->SnapLock, irql);
        if (reverted) GuardLog("dpm: the curve trial ended with the stop; the stored curve is back");
    }
    // The lab floor, from above or from a point below it (a thermal-only one since 0.7.205, the idle point
    // since 0.7.207): the clock gate admits a request up to the floor that does not raise the voltage however
    // hot the part is, so the hardware does not keep an untested clock after the driver has given up ownership.
    if (Governing(s) && s->Gov.level != BC250_DPM_FLOOR_LEVEL &&
        DpmApply(Device, s, &tick, BC250_DPM_FLOOR_LEVEL, "stop"))
        DpmCurveApplied(s, serial);      // the floor apply carried the stored curve's own voltage
    if (s->SsOn) {
        bc250_dpm_ss_pause(&s->Ss);
        s->Gov.idle = 0;
        s->Gov.idle_exits = s->Ss.idle_exits;
    } else {
        bc250_dpm_idle_leave(&s->Gov);      // the thread is joined; the clock is not at the idle point any more
    }
    DpmJointEnd(Device, s, "stop");     // cpu.c's stop, which runs first, has taken the cap out of the chip
    // "Not above the floor" ends a start cleanly, the same reading the session marker itself uses
    // (bc250_dpm_session_step): since 0.7.205 the thermal cap can leave the governor at 800 or 900 MHz, and a
    // stop from there is clean. Testing for the floor alone left the marker behind whenever the floor apply
    // above did not go through, and the next start then read it as an unclean end and wrote DpmMode = 0.
    DpmSessionEndClean(s, "stop");
    InterlockedExchange(&Device->Smu.GovernorActive, 0);
    InterlockedExchange(&Device->Smu.PassiveClock, 0);
    s->WideUv = FALSE;
    InterlockedExchange(&Device->Smu.WideUv, 0);
    InterlockedExchange(&s->PowerCapActiveW, 0);
    {
        BC250_DPM_SNAP snap;
        KIRQL irql;
        KeAcquireSpinLock(&s->SnapLock, &irql);
        s->Snap.Flags &= ~(BC250_DPM_FLAG_RUNNING | BC250_DPM_FLAG_GOVERNING | BC250_DPM_FLAG_SESSION |
                           BC250_DPM_FLAG_IDLE | BC250_DPM_FLAG_POWER_CAP);
        if (s->Session.marked) s->Snap.Flags |= BC250_DPM_FLAG_SESSION;
        if (s->Decision.mode == BC250_DPM_MODE_PASSIVE) {
            s->Snap.CurrentMHz = s->Snap.ObservedMHz;
            s->Snap.CurrentMv = (s->Snap.ObservedMHz != 0u && s->Snap.ObservedVid <= 248u)
                ? (bc250_clock_vid_uv(s->Snap.ObservedVid) / 1000u) : 0u;
        } else {
            s->Snap.CurrentMHz = bc250_dpm_level_mhz(s->Gov.level);
            // The active curve's voltage, which the cancel above has already put back to the stored one. The lock is
            // ours here, so this is the policy call and not DpmLevelMv.
            s->Snap.CurrentMv = bc250_dpm_curve_level_mv(&s->Curve, s->Gov.level);
        }
        s->Snap.Flags &= ~BC250_DPM_FLAG_CURVE_TRIAL;
        s->Snap.CurveSerial = s->Curve.serial;
        s->Snap.CurveApplied = s->Curve.applied;
        s->Snap.CurveTrialRemainingMs = 0;
        snap = s->Snap;
        KeReleaseSpinLock(&s->SnapLock, irql);
        DpmLogLine("stopped", &snap);
        DpmLogIdleLine("stopped", &snap);
        DpmLogComputeLine("stopped", &snap);
        DpmLogRecallLine("stopped", &snap);
        DpmLogSustainLine("stopped", &snap);
        DpmLogJointLine("stopped", &snap);
        DpmLogCurveLine("stopped", &snap);
    }
    DpmUnlock(s);
}

// Before a transition out of D0: no SMU traffic from here until DpmResume, and the floor if it can be had.
// The tick in flight, if any, finishes first (TickLock). PASSIVE_LEVEL.
void DpmPause(BC250_DEVICE* Device, POWER_ACTION Action)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    DPM_TICK tick;
    ULONG serial = 0;
    if (!s->Created) return;
    InterlockedExchange(&s->Paused, 1);
    KeFlushQueuedDpcs();                // a sampler callback that read Paused as 0 has finished its reads
    KeWaitForSingleObject(&s->TickLock, Executive, KernelMode, FALSE, NULL);
    RtlZeroMemory(&tick, sizeof(tick));
    // As at a stop: a trial does not cross a power transition. The operator's window is seconds and the machine
    // may stay in D3 for hours, so a resume with a candidate still active would be a trial nobody watches.
    {
        BOOLEAN reverted;
        KIRQL irql;
        KeAcquireSpinLock(&s->SnapLock, &irql);
        reverted = bc250_dpm_curve_cancel(&s->Curve) ? TRUE : FALSE;
        (void)bc250_dpm_curve_take(&s->Curve);
        serial = s->Curve.serial;
        KeReleaseSpinLock(&s->SnapLock, irql);
        if (reverted) GuardLog("dpm: the curve trial ended with the power transition; the stored curve is back");
    }
    // As in DpmStop: the floor is reachable from every point below it at any temperature, so D3 is entered at
    // the lab point and the resume transaction (power.c, SmuPrepareClock) finds the clock it expects.
    if (Governing(s) && s->Gov.level != BC250_DPM_FLOOR_LEVEL &&
        DpmApply(Device, s, &tick, BC250_DPM_FLOOR_LEVEL, "power down"))
        DpmCurveApplied(s, serial);      // the floor apply carried the stored curve's own voltage
    // The thread holds TickLock, so Gov is ours here. Leaving the idle state means the governor after the resume
    // measures a whole quiet window again instead of asking for the point at its first tick.
    if (s->SsOn) {
        bc250_dpm_ss_pause(&s->Ss);
        s->Gov.idle = 0;
        s->Gov.idle_exits = s->Ss.idle_exits;
    } else {
        bc250_dpm_idle_leave(&s->Gov);
    }
    // The joint arm starts again from no cap after the resume; CpuPause, which runs first, took it out of the chip.
    DpmJointEnd(Device, s, "power down");
    // BD-228: the paused ticks do not run the governor, so nothing would age the recalled level across a transition
    // of any length. The resume's resync forgets it again and confirms nothing.
    bc250_dpm_recall_forget(&s->Gov);
    // BD-275: the second hook of a system transition (sleep, hibernate, shutdown, restart, off: the set of
    // bc250_interop_system_action), for a \Callback\PowerState notification that did not run or whose delete failed.
    // The floor apply above has run, so "not above the floor" reads the clock that D3 is entered at.
    if (bc250_interop_system_action((unsigned int)Action)) {
        if (!InterlockedExchange(&s->SystemDown, 1))
            GuardLog("dpm: power down for system action %d: the governor holds the floor until S0", (int)Action);
        DpmSessionEndClean(s, "power down for a system action");
    }
    KeReleaseMutex(&s->TickLock, FALSE);
}

// After a successful return to D0: the start transaction put the floor back (power.c); read it to be sure.
void DpmResume(BC250_DEVICE* Device)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    if (!s->Created) return;
    // BD-275: the adapter is in D0 again, so the system is back in S0 even when no release of the notification came.
    if (InterlockedExchange(&s->SystemDown, 0)) GuardLog("dpm: back in D0, the hold of the system transition ends");
    InterlockedExchange(&s->Resync, 1);
    InterlockedExchange(&s->Paused, 0);
}

// DxgkDdiSetStablePowerState: a profiler asks for clocks that do not move. The floor is the one clock this
// driver can promise.
void DpmSetStable(BC250_DEVICE* Device, BOOLEAN Enabled)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    if (InterlockedExchange(&s->Stable, Enabled ? 1 : 0) != (Enabled ? 1 : 0))
        GuardLog("dpm: stable power state %s", Enabled ? "on: pinned to the floor" : "off");
}

// BD-127: one more, or one fewer, live compute context (wddm.c, after the BC2C blob was accepted and in
// DxgkDdiDestroyContext). Interlocked and nothing else: any IRQL, no lock, no registry, no SMU message. The
// governor thread reads the count at its next tick and the policy selects the compute threshold set while it
// is above zero and one of the contexts has recent work. A count that would go under zero is clamped and logged: it
// means a context was counted out twice, which is a driver bug and not a reason to turn a clock policy on for the
// rest of the boot.
void DpmComputeContextAdd(BC250_DEVICE* Device, LONG Delta)
{
    BC250_DPM_STATE* s;
    LONG now;

    if (Device == NULL || Delta == 0) return;
    s = &Device->Dpm;
    now = InterlockedAdd(&s->ComputeContexts, Delta);
    if (now < 0) {
        InterlockedExchange(&s->ComputeContexts, 0);
        GuardLog("dpm: compute context count went under zero (delta %ld): clamped to 0", Delta);
    }
    // The work of the last context goes with it: the next context to open has none yet.
    if (now <= 0) InterlockedExchange64(&s->ComputeWorkAt, 0);
}

// Clears this start's pending mark. PASSIVE_LEVEL. Pending goes first, Confirmed second: a crash in
// between costs a reconfirmation, never a false DPM. Nothing to do is success.
// Under TickLock too: DpmGiveUp writes the same mark on the governor's thread, and that one is not to be cleared.
NTSTATUS DpmConfirm(BC250_DEVICE* Device, _In_z_ const char* Why)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    NTSTATUS status = STATUS_SUCCESS;
    DpmLock(s);
    KeWaitForSingleObject(&s->TickLock, Executive, KernelMode, FALSE, NULL);
    if (s->Mark == BC250_START_MARK_PENDING) {
        status = GuardDeleteSetting(DPM_SETTING_PENDING);
        if (NT_SUCCESS(status)) {
            status = GuardStoreSetting(DPM_SETTING_CONFIRMED, s->Decision.encoded);
            s->Mark = NT_SUCCESS(status) ? BC250_START_MARK_CONFIRMED : BC250_START_MARK_NONE;
        }
        GuardLog("dpm: request 0x%08X confirmed by %s: 0x%08X", s->Decision.encoded, Why, status);
    }
    KeReleaseMutex(&s->TickLock, FALSE);
    // The stored curve of this start, the same two steps in the same order (0.7.210). Its own failure costs the
    // curve at the next start and never this confirmation, so the result is logged and not returned.
    if (Bc250DpmCurveClearOnConfirm(s->CurveMark == BC250_START_MARK_PENDING, 1, 0, 0u, 0u)) {
        struct bc250_clock_curve stored;
        unsigned int sum, seal;
        KIRQL irql;
        NTSTATUS curveStatus;
        KeAcquireSpinLock(&s->SnapLock, &irql);
        stored = s->Curve.stored;
        KeReleaseSpinLock(&s->SnapLock, irql);
        sum = bc250_clock_curve_checksum(&stored);
        seal = DpmCurveSeal(&stored);
        curveStatus = GuardDeleteSetting(DPM_SETTING_CURVE_PENDING);
        if (NT_SUCCESS(curveStatus)) {
            curveStatus = GuardStoreSetting(DPM_SETTING_CURVE_CONFIRMED, seal);
            s->CurveMark = NT_SUCCESS(curveStatus) ? BC250_START_MARK_CONFIRMED : BC250_START_MARK_NONE;
        }
        GuardLog("dpm: the stored curve (mark 0x%04X, seal 0x%08X) confirmed by %s: 0x%08X", sum, seal, Why,
                 curveStatus);
    }
    DpmUnlock(s);
    return status;
}

// BD-343. The curve half of a confirmation by the rule without output (start_health.c, CONFIRM of a start with no
// display). It clears the pending mark of the curve this start applied only when a start with a display confirmed
// the same curve earlier (DpmCurveConfirmed equals its seal, dpm_curve_mark.h). Nothing else of DpmConfirm: the
// DPM request itself stays pending when it is new. A curve that no display start confirmed keeps its mark, and the
// next start drops it. PASSIVE_LEVEL. Nothing to do is success.
NTSTATUS DpmConfirmKnownCurve(BC250_DEVICE* Device, _In_z_ const char* Why)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    NTSTATUS status = STATUS_SUCCESS;
    DpmLock(s);
    if (s->CurveMark == BC250_START_MARK_PENDING) {
        struct bc250_clock_curve stored;
        unsigned int sum, seal, confirmed = 0;
        BOOLEAN present;
        KIRQL irql;
        KeAcquireSpinLock(&s->SnapLock, &irql);
        stored = s->Curve.stored;
        KeReleaseSpinLock(&s->SnapLock, irql);
        sum = bc250_clock_curve_checksum(&stored);
        seal = DpmCurveSeal(&stored);
        present = QueryPresent(DPM_SETTING_CURVE_CONFIRMED, &confirmed);
        if (Bc250DpmCurveClearOnConfirm(1, 0, present, confirmed, seal)) {
            status = GuardDeleteSetting(DPM_SETTING_CURVE_PENDING);
            if (NT_SUCCESS(status)) {
                s->CurveMark = BC250_START_MARK_CONFIRMED;
                GuardLog("dpm: curve mark 0x%04X cleared by %s, no-output rule: the same curve a display start "
                         "confirmed (0x%08X)", sum, Why, confirmed);
            } else {
                GuardLog("dpm: curve mark 0x%04X not cleared by %s (delete failed 0x%08X): the next start drops "
                         "the curve", sum, Why, status);
            }
        } else {
            GuardLog("dpm: curve mark 0x%04X left pending by %s, no-output rule: no display start confirmed it "
                     "(0x%08X, seal 0x%08X)", sum, Why, present ? confirmed : 0u, seal);
        }
    }
    DpmUnlock(s);
    return status;
}

// The kernel-log summary (BC250_ESCAPE_LOG_SUMMARY): one line with the last tick's telemetry.
void DpmLogSummary(BC250_DEVICE* Device)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    BC250_DPM_SNAP snap;
    struct bc250_dpm_tune tune;
    ULONG serial;
    const char* burst;
    const char* sustain;
    KIRQL irql;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    snap = s->Snap;
    tune = s->Tune;
    serial = s->TuneSerial;
    burst = s->BurstState ? s->BurstState : "not configured";
    sustain = s->SustainState ? s->SustainState : "not configured";
    KeReleaseSpinLock(&s->SnapLock, irql);
    DpmLogLine("summary", &snap);
    // BD-281: the rules of this start and what they did. The start lines say it once, in the part of the ring that a
    // long start overwrites (f3k-r2); the summary block is kept apart from the ring, so a reader always finds these.
    GuardLog("dpm: summary rules: rate rule %s, high-clock zone %s", snap.RateMcPerS ? burst : "off by setting",
             snap.HighMc ? burst : "off by setting");
    GuardLog("dpm: summary rules: rate %lu mC/s from %lu mC, high-clock zone from %lu mC above %lu MHz", snap.RateMcPerS,
             snap.RateFromMc, snap.HighMc, snap.HighMHz);
    GuardLog("dpm: summary rules: rate steps %lu levels %lu, high-zone steps %lu holds %lu", snap.RateSteps,
             snap.RateLevels, snap.HighSteps, snap.HighHolds);
    DpmLogSustainConfigLine(sustain, &snap);
    DpmLogIdleLine("summary", &snap);
    DpmLogComputeLine("summary", &snap);
    DpmLogRecallLine("summary", &snap);
    DpmLogSustainLine("summary", &snap);
    DpmLogJointLine("summary", &snap);
    if (snap.SsOn)
        GuardLog("dpm: summary ss: alpha %ld/1024 teff %ld mC", snap.SsAlphaQ10, snap.SsTeffGpuMc);
    HwmonLogLine(Device, "summary");
    SmuMetricsLogLine(Device, "summary");
    FanLogLine(Device, "summary");
    DpmLogCurveLine("summary", &snap);
    // The values the escape stored (the governor takes them at its next tick: applied == serial once it has).
    DpmLogTune("summary tune", &tune, serial, snap.TuneApplied, snap.FloorTicks, snap.SoftReleases, &snap);
}

void DpmReadSnapshot(BC250_DEVICE* Device, BC250_DPM_SNAP* Snapshot)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    KIRQL irql;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    *Snapshot = s->Snap;
    KeReleaseSpinLock(&s->SnapLock, irql);
}

// 0: this driver does not know the ABI.
static ULONG DpmAbiSize(ULONG Version)
{
    static const ULONG size[] = {0, BC250_DPM_ABI1_SIZE, sizeof(BC250_ESCAPE_DPM), sizeof(BC250_ESCAPE_DPM_EX),
                                 sizeof(BC250_ESCAPE_DPM_V4)};
    return Version < ARRAYSIZE(size) ? size[Version] : 0;
}

// CONFIRM: the same healthy milestone a deploy confirms: READY, visible, completions, a minute of it.
static NTSTATUS DpmConfirmRequest(BC250_DEVICE* Device, ULONGLONG Expected)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    ULONGLONG ready = 0;
    NTSTATUS status;
    KIRQL irql;

    if (Expected != s->Generation) status = STATUS_RETRY;
    else if (!StartHealthIsReady(Device, &ready) || ready != s->Generation) status = STATUS_DEVICE_NOT_READY;
    else status = DpmConfirm(Device, "escape");
    // The flags follow the confirmation at once, not at the next tick.
    KeAcquireSpinLock(&s->SnapLock, &irql);
    s->Snap.Flags &= ~(BC250_DPM_FLAG_PENDING | BC250_DPM_FLAG_CONFIRMED);
    s->Snap.Flags |= DpmMarkFlags(s);
    KeReleaseSpinLock(&s->SnapLock, irql);
    return status;
}

// The whole reply of ABI 4: the caller gets as much of it as its ABI has. The metrics are smu_metrics.c's published
// copy, so no SMU message is sent. Their flag shows only to a caller that has them.
static void DpmReply(BC250_DEVICE* Device, BC250_ESCAPE_DPM_V4* Reply)
{
    BC250_ESCAPE_DPM* r = &Reply->Ex.Dpm;
    BC250_DPM_SNAP snap;

    DpmReadSnapshot(Device, &snap);
    r->Flags = snap.Flags;
    r->Mode = snap.Mode;
    r->Requested = snap.Requested;
    r->Reason = snap.Reason;
    r->Throttle = snap.Throttle;
    r->MaxMHz = snap.MaxMHz;
    r->CapMHz = snap.CapMHz;
    r->TargetMHz = snap.TargetMHz;
    r->WantMHz = snap.WantMHz;
    r->CurrentMHz = snap.CurrentMHz;
    r->CurrentMv = snap.CurrentMv;
    r->ObservedMHz = snap.ObservedMHz;
    r->ObservedVid = snap.ObservedVid;
    r->TemperatureMc = snap.TemperatureMc;
    r->BusyPermille = snap.BusyPermille;
    r->BusyAvgPermille = snap.BusyAvgPermille;
    r->SubmitBusyPermille = snap.SubmitBusyPermille;
    r->SdmaBusyPermille = snap.SdmaBusyPermille;
    r->Raises = snap.Raises;
    r->Lowers = snap.Lowers;
    r->ThermalEvents = snap.ThermalEvents;
    r->Errors = snap.Errors;
    r->Resyncs = snap.Resyncs;
    r->Ticks = snap.Ticks;
    r->BusyTime100ns = snap.BusyTime100ns;
    r->UptimeMs = snap.UptimeMs;
    r->Generation = snap.Generation;
    if (r->AbiVersion >= BC250_DPM_ABI_3 && SmuMetricsFill(Device, &Reply->Ex.Metrics)) r->Flags |= BC250_DPM_FLAG_POWER;
    r->IdleMHz = snap.IdleMHz;
    r->IdleHoldMs = snap.IdleHoldMs;
    r->IdleBusyPermille = snap.IdleBusyPermille;
    r->IdleEntries = snap.IdleEntries;
    r->IdleExits = snap.IdleExits;
    r->IdleRefusals = snap.IdleRefusals;
    r->IdleMs = snap.IdleMs;
    Reply->PowerCapW = snap.PowerCapW;
    Reply->PowerCapMHz = snap.PowerCapMHz;
    Reply->PowerSteps = snap.PowerSteps;
    Reply->PowerReleases = snap.PowerReleases;
}

// BC250_ESCAPE_RUN_DPM. Software state only, so NoAdapterSynchronization=1 for both operations.
// Size (0.7.207, 0.7.215): display.c admits the four sizes of DpmAbiSize only. A size that is not its AbiVersion's is
// refused before anything else, with the ABI 1 part of the reply, as in DpmTuneRequest.
void DpmRequest(BC250_DEVICE* Device, BC250_ESCAPE_DPM* Data, ULONG Size, BOOLEAN Admin, ULONG EscapeFlags)
{
    const BOOLEAN known = Size != 0 && DpmAbiSize(Data->AbiVersion) == Size;     // 0 is the size of no ABI
    D3DDDI_ESCAPEFLAGS expectedFlags = {0};
    BC250_ESCAPE_DPM_V4 reply;
    BC250_ESCAPE_DPM* r = &reply.Ex.Dpm;
    NTSTATUS status;

    expectedFlags.NoAdapterSynchronization = 1;
    RtlZeroMemory(&reply, sizeof(reply));
    r->Magic = Data->Magic;
    r->Command = Data->Command;
    r->Status = BC250_ESCAPE_STATUS_REFUSED;
    r->Version = BC250_KMD_VERSION;
    r->AbiVersion = Data->AbiVersion;
    r->Op = Data->Op;
    r->ExpectedGeneration = Data->ExpectedGeneration;
    r->SubmitBusyPermille = Data->SubmitBusyPermille;
    r->SdmaBusyPermille = Data->SdmaBusyPermille;
    if (!known || r->SubmitBusyPermille || r->SdmaBusyPermille || r->Op > BC250_DPM_OP_CONFIRM ||
        EscapeFlags != expectedFlags.Value) {
        status = STATUS_INVALID_PARAMETER;
    } else if (r->Op == BC250_DPM_OP_CONFIRM && !Admin) {
        r->Status = BC250_ESCAPE_STATUS_NOT_ADMIN;
        status = STATUS_ACCESS_DENIED;
    } else if (!ExAcquireRundownProtection(&Device->StartHealth.Readers)) {
        status = STATUS_DELETE_PENDING;
    } else {
        status = r->Op == BC250_DPM_OP_CONFIRM ? DpmConfirmRequest(Device, r->ExpectedGeneration) : STATUS_SUCCESS;
        DpmReply(Device, &reply);
        ExReleaseRundownProtection(&Device->StartHealth.Readers);
        if (NT_SUCCESS(status)) r->Status = BC250_ESCAPE_STATUS_DONE;
    }
    r->NtStatus = (ULONG)status;
    RtlCopyMemory(Data, &reply, known ? Size : BC250_DPM_ABI1_SIZE);
}

// What the caller of each ABI has. Operations and flags are numbered in the order in which the ABIs added them.
typedef struct { ULONG Version, Size, LastOp, LastFlag; } DPM_TUNE_ABI;
static const DPM_TUNE_ABI g_TuneAbi[] = {
    {BC250_DPM_TUNE_ABI_1, BC250_DPM_TUNE_ABI1_SIZE, BC250_DPM_TUNE_OP_RESET, BC250_DPM_TUNE_FLAG_APPLIED},
    {BC250_DPM_TUNE_ABI_2, BC250_DPM_TUNE_ABI2_SIZE, BC250_DPM_TUNE_OP_THERMAL, BC250_DPM_TUNE_FLAG_THERMAL},
    {BC250_DPM_TUNE_ABI_3, BC250_DPM_TUNE_ABI3_SIZE, BC250_DPM_TUNE_OP_THERMAL, BC250_DPM_TUNE_FLAG_ZONE_OFF},
    {BC250_DPM_TUNE_ABI, sizeof(BC250_ESCAPE_DPM_TUNE), BC250_DPM_TUNE_OP_POWER_CAP, BC250_DPM_TUNE_FLAG_POWER_CAP},
};

static const DPM_TUNE_ABI* TuneAbi(ULONG Version, ULONG Size)
{
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(g_TuneAbi); i++)
        if (g_TuneAbi[i].Version == Version && g_TuneAbi[i].Size == Size) return &g_TuneAbi[i];
    return NULL;
}

// The tune that a write asks for: each operation changes its own part and keeps the rest as stored.
static enum bc250_dpm_tune_error TuneAsked(const BC250_ESCAPE_DPM_TUNE* In, const struct bc250_dpm_tune* Stored,
                                           unsigned int MaxLevel, struct bc250_dpm_tune* Asked)
{
    int level;

    *Asked = *Stored;
    switch (In->Op) {
    case BC250_DPM_TUNE_OP_THRESHOLDS:
        Asked->up_permille = In->UpPermille;
        Asked->target_permille = In->TargetPermille;
        Asked->down_permille = In->DownPermille;
        Asked->down_hold_ms = In->DownHoldMs;
        break;
    case BC250_DPM_TUNE_OP_FLOOR:
        level = In->FloorMHz == 0 ? (int)BC250_DPM_FLOOR_LEVEL : bc250_dpm_level_of(In->FloorMHz);
        if (level < 0) return BC250_DPM_TUNE_FLOOR;       // not a clock of the table
        Asked->floor_level = (unsigned int)level;
        break;
    case BC250_DPM_TUNE_OP_THERMAL:
        Asked->hot_step_ms = In->HotStepMs;
        Asked->soft_delta_mc = In->SoftReleaseDeltaMc;
        Asked->soft_step_ms = In->SoftReleaseStepMs;
        // The soft zone only from a caller that has it (0.7.213): an ABI 2 tool writes the three fields it knows and
        // keeps the stored zone, so it cannot switch the zone off by leaving three zeros where it sees nothing.
        if (In->AbiVersion < BC250_DPM_TUNE_ABI_3) break;
        Asked->zone_delta_mc = In->ZoneDeltaMc;
        Asked->zone_step_ms = In->ZoneStepMs;
        Asked->zone_lead_ms = In->ZoneLeadMs;
        break;
    case BC250_DPM_TUNE_OP_POWER_CAP:
        Asked->power_cap_w = In->PowerCapW;
        break;
    case BC250_DPM_TUNE_OP_RESET:
        bc250_dpm_tune_default(Asked);
        break;
    default:        // an operation of a later ABI: it never writes anything by accident
        return BC250_DPM_TUNE_RANGE;
    }
    return bc250_dpm_tune_check(Asked, MaxLevel);
}

static NTSTATUS DpmTuneWrite(BC250_DPM_STATE* S, const BC250_ESCAPE_DPM_TUNE* In, enum bc250_dpm_tune_error* Error)
{
    static const char* const name[] = {"read", "thresholds", "floor", "reset", "thermal", "power-cap"};
    struct bc250_dpm_tune old, asked;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG serial;
    KIRQL irql;

    C_ASSERT(RTL_NUMBER_OF(name) == BC250_DPM_TUNE_OP_POWER_CAP + 1);      // one name for each operation
    DpmLock(S);
    KeAcquireSpinLock(&S->SnapLock, &irql);
    old = S->Tune;
    KeReleaseSpinLock(&S->SnapLock, irql);
    if (In->ExpectedGeneration != S->Generation) status = STATUS_RETRY;
    else if (In->Op != BC250_DPM_TUNE_OP_RESET &&
             (!S->Created || S->Decision.mode != BC250_DPM_MODE_DPM || S->GaveUp)) status = STATUS_INVALID_DEVICE_STATE;
    else {
        *Error = TuneAsked(In, &old, S->Decision.max_level, &asked);
        if (*Error != BC250_DPM_TUNE_OK) status = STATUS_INVALID_PARAMETER;
        else if (!TuneEqual(&old, &asked)) {
            KeAcquireSpinLock(&S->SnapLock, &irql);
            S->Tune = asked;
            serial = ++S->TuneSerial;
            KeReleaseSpinLock(&S->SnapLock, irql);
            DpmLogTuneChange(name[In->Op], &old, &asked, serial);
        }
    }
    if (!NT_SUCCESS(status))
        GuardLog("dpm: tune op %lu refused 0x%08X (error %d)", In->Op, status, (int)*Error);
    DpmUnlock(S);
    return status;
}

// What is stored now, how far the thread got, and this start's frame.
static void DpmTuneReply(BC250_DPM_STATE* S, const DPM_TUNE_ABI* Abi, BC250_ESCAPE_DPM_TUNE* Reply)
{
    struct bc250_dpm_tune tune, defaults;
    ULONG governor;
    KIRQL irql;

    bc250_dpm_tune_default(&defaults);
    KeAcquireSpinLock(&S->SnapLock, &irql);
    tune = S->Tune;
    governor = S->Snap.Flags;
    Reply->Serial = S->TuneSerial;
    Reply->Applied = S->Snap.TuneApplied;
    Reply->FloorTicks = S->Snap.FloorTicks;
    Reply->Mode = S->Snap.Mode;
    Reply->MaxMHz = S->Snap.MaxMHz;
    Reply->Generation = S->Snap.Generation;
    Reply->PowerCapMHz = S->Snap.PowerCapMHz;
    KeReleaseSpinLock(&S->SnapLock, irql);
    Reply->Flags = ((governor & BC250_DPM_FLAG_GOVERNING) ? BC250_DPM_TUNE_FLAG_GOVERNING : 0) |
                   (ThresholdsEqual(&tune, &defaults) ? 0 : BC250_DPM_TUNE_FLAG_THRESHOLDS) |
                   (tune.floor_level != BC250_DPM_FLOOR_LEVEL ? BC250_DPM_TUNE_FLAG_FLOOR : 0) |
                   (Reply->Applied == Reply->Serial ? BC250_DPM_TUNE_FLAG_APPLIED : 0) |
                   (ThermalEqual(&tune, &defaults) ? 0 : BC250_DPM_TUNE_FLAG_THERMAL) |
                   (ZoneEqual(&tune, &defaults) ? 0 : BC250_DPM_TUNE_FLAG_ZONE) |
                   (tune.zone_delta_mc == 0u ? BC250_DPM_TUNE_FLAG_ZONE_OFF : 0) |
                   (tune.power_cap_w != 0u ? BC250_DPM_TUNE_FLAG_POWER_CAP : 0);
    Reply->Flags &= 2 * Abi->LastFlag - 1;                 // only the flags that this caller knows
    Reply->UpPermille = tune.up_permille;
    Reply->TargetPermille = tune.target_permille;
    Reply->DownPermille = tune.down_permille;
    Reply->DownHoldMs = tune.down_hold_ms;
    Reply->DefaultUpPermille = defaults.up_permille;
    Reply->DefaultTargetPermille = defaults.target_permille;
    Reply->DefaultDownPermille = defaults.down_permille;
    Reply->DefaultDownHoldMs = defaults.down_hold_ms;
    Reply->FloorMHz = TuneFloorMHz(&tune);
    Reply->HotStepMs = tune.hot_step_ms;
    Reply->SoftReleaseDeltaMc = tune.soft_delta_mc;
    Reply->SoftReleaseStepMs = tune.soft_step_ms;
    Reply->DefaultHotStepMs = defaults.hot_step_ms;
    Reply->DefaultSoftReleaseDeltaMc = defaults.soft_delta_mc;
    Reply->DefaultSoftReleaseStepMs = defaults.soft_step_ms;
    Reply->ZoneDeltaMc = tune.zone_delta_mc;
    Reply->ZoneStepMs = tune.zone_step_ms;
    Reply->ZoneLeadMs = tune.zone_lead_ms;
    Reply->DefaultZoneDeltaMc = defaults.zone_delta_mc;
    Reply->DefaultZoneStepMs = defaults.zone_step_ms;
    Reply->DefaultZoneLeadMs = defaults.zone_lead_ms;
    Reply->ZoneSlopeMs = BC250_DPM_ZONE_SLOPE_MS;
    Reply->PowerCapW = tune.power_cap_w;
    Reply->DefaultPowerCapW = defaults.power_cap_w;
}

// BC250_ESCAPE_RUN_DPM_TUNE (0.7.185). Software state only, so NoAdapterSynchronization=1 for every operation; what
// makes that safe:
// - Lifetime: the adapter context is valid while dxgkrnl calls DxgkDdiEscape, as for RUN_DPM; the StartHealth.Readers
//   rundown taken below keeps it past a RemoveDevice (StartHealthRemove waits for it before the context is freed).
//   Lock, SnapLock and Tune are set up in DpmInitialize (AddDevice) and live as long as the context.
// - Writes take Lock, the KMUTEX DpmStart, DpmStop and DpmConfirm hold: Created, Decision, Generation and GaveUp's
//   meaning cannot change under the check, and two writes cannot interleave their log lines. Inside it, SnapLock
//   covers the store of Tune and TuneSerial; the governor thread copies both under SnapLock at the start of a
//   governing tick (DpmTakeTune) and runs on its own copy (Gov.tune), so it never sees half a change. GaveUp is the
//   thread's: a write that races the governor giving up is accepted and never taken (Applied stays behind Serial).
// - Lock order: Readers (no wait) -> Lock -> SnapLock, and GuardLog after SnapLock is released. The thread takes
//   TickLock -> SnapLock and never Lock; DpmStop holds Lock while it joins the thread, which needs neither Lock nor
//   anything the escape holds; DpmPause takes TickLock only. No cycle.
// - No hardware: no register, no SMU message, nothing a power transition turns off. A new floor reaches the SMU only
//   through the thread's next tick and its checked transaction (SmuSetPoint); a paused governor (DpmPause, D3) takes
//   nothing until DpmResume, and DpmStop joins the thread before the owner stops. PASSIVE_LEVEL (the KMUTEX wait).
// - Size (0.7.197, 0.7.213): display.c admits the four sizes of g_TuneAbi only. The request is copied into a whole
//   structure and the reply is built in another one, so a field that the caller does not have reads as zero and its
//   place in the caller's buffer is never touched. A size that is not its AbiVersion's is refused before anything
//   else, with the ABI 1 part of the reply.
void DpmTuneRequest(BC250_DEVICE* Device, BC250_ESCAPE_DPM_TUNE* Data, ULONG Size, BOOLEAN Admin, ULONG EscapeFlags)
{
    const DPM_TUNE_ABI* abi = TuneAbi(Data->AbiVersion, Size);
    const ULONG bytes = abi != NULL ? abi->Size : BC250_DPM_TUNE_ABI1_SIZE;
    enum bc250_dpm_tune_error error = BC250_DPM_TUNE_OK;
    D3DDDI_ESCAPEFLAGS expectedFlags = {0};
    BC250_ESCAPE_DPM_TUNE in, reply;
    NTSTATUS status;

    expectedFlags.NoAdapterSynchronization = 1;
    RtlZeroMemory(&in, sizeof(in));
    RtlCopyMemory(&in, Data, bytes);
    RtlZeroMemory(&reply, sizeof(reply));
    reply.Magic = in.Magic;
    reply.Command = in.Command;
    reply.Status = BC250_ESCAPE_STATUS_REFUSED;
    reply.Version = BC250_KMD_VERSION;
    reply.AbiVersion = in.AbiVersion;
    reply.Op = in.Op;
    reply.ExpectedGeneration = in.ExpectedGeneration;
    reply.Reserved[0] = in.Reserved[0];
    reply.Reserved[1] = in.Reserved[1];
    reply.Reserved2[0] = in.Reserved2[0];
    reply.Reserved2[1] = in.Reserved2[1];
    reply.Reserved3 = in.Reserved3;
    reply.Reserved4 = in.Reserved4;
    if (abi == NULL || in.Op > abi->LastOp || EscapeFlags != expectedFlags.Value ||
        (in.Reserved[0] | in.Reserved[1] | in.Reserved2[0] | in.Reserved2[1] | in.Reserved3 | in.Reserved4) != 0) {
        status = STATUS_INVALID_PARAMETER;
    } else if (in.Op != BC250_DPM_TUNE_OP_READ && !Admin) {
        reply.Status = BC250_ESCAPE_STATUS_NOT_ADMIN;
        status = STATUS_ACCESS_DENIED;
    } else if (!ExAcquireRundownProtection(&Device->StartHealth.Readers)) {
        status = STATUS_DELETE_PENDING;
    } else {
        status = in.Op == BC250_DPM_TUNE_OP_READ ? STATUS_SUCCESS : DpmTuneWrite(&Device->Dpm, &in, &error);
        DpmTuneReply(&Device->Dpm, abi, &reply);
        ExReleaseRundownProtection(&Device->StartHealth.Readers);
        if (NT_SUCCESS(status)) reply.Status = BC250_ESCAPE_STATUS_DONE;
    }
    reply.Error = (ULONG)error;
    reply.NtStatus = (ULONG)status;
    RtlCopyMemory(Data, &reply, bytes);
}

// The two curve requests that change what is stored, each under Lock (DpmCurveRequest).

// KEEP. The candidate is in force already, so only the disk needs it. The next start marks this curve pending again by
// itself (DpmConfigureCurve), so a boot it does not survive still costs the curve and not the machine. A disk that
// refuses the store does not end the trial: the window goes on, and the stored curve comes back at its end.
//
// Asked is the serial of the trial the caller shows a person, or 0 when it names none. The comparison is the shim's
// and it runs inside the same acquisition as the keep itself: a second writer that replaces the candidate between the
// caller's read and this request must not get its own curve stored under the first one's name.
static NTSTATUS DpmKeepCurveLocked(BC250_DPM_STATE* S, ULONG Asked, enum bc250_clock_curve_error* Error)
{
    struct bc250_clock_curve candidate;
    NTSTATUS status;
    KIRQL irql;
    int answer;
    KeAcquireSpinLock(&S->SnapLock, &irql);
    answer = bc250_dpm_curve_keep(&S->Curve, Asked);
    candidate = S->Curve.candidate;
    KeReleaseSpinLock(&S->SnapLock, irql);
    if (answer == BC250_DPM_CURVE_KEEP_OTHER) {
        GuardLog("dpm: the curve KEEP is refused: it names trial %lu and another one runs", Asked);
        return STATUS_RETRY;
    }
    // A candidate the governor has not carried yet is its own answer, and not "nothing was on trial": the caller shows
    // it and asks again a tick later (0.7.211).
    if (answer < 0) {
        *Error = BC250_CLOCK_CURVE_UNTRIED;
        GuardLog("dpm: the curve KEEP is refused: the governor has not applied the candidate yet");
        return STATUS_DEVICE_NOT_READY;
    }
    if (answer != 1) return STATUS_INVALID_DEVICE_STATE;        // nothing was on trial
    DpmLogCurve("to keep", &candidate);
    status = DpmStoreCurve(S, &candidate);
    KeAcquireSpinLock(&S->SnapLock, &irql);
    bc250_dpm_curve_kept(&S->Curve, NT_SUCCESS(status));
    KeReleaseSpinLock(&S->SnapLock, irql);
    StoreLogged(DPM_SETTING_CURVE_REASON, NT_SUCCESS(status) ? DPM_CURVE_REASON_OK : DPM_CURVE_REASON_REGISTRY);
    return status;
}

// RESET. The table's own line is in force again, whatever the disk says, and nothing is stored.
static NTSTATUS DpmResetCurveLocked(BC250_DPM_STATE* S)
{
    NTSTATUS status;
    BOOLEAN changed;
    KIRQL irql;
    KeAcquireSpinLock(&S->SnapLock, &irql);
    changed = bc250_dpm_curve_reset(&S->Curve) ? TRUE : FALSE;
    KeReleaseSpinLock(&S->SnapLock, irql);
    status = DpmStoreCurve(S, NULL);
    StoreLogged(DPM_SETTING_CURVE_REASON, NT_SUCCESS(status) ? DPM_CURVE_REASON_NONE : DPM_CURVE_REASON_REGISTRY);
    GuardLog("dpm: the curve is the table's own line again%s", changed ? "" : " (it already was)");
    return status;
}

// Whether this start takes a write operation of the escape below. Under the governor's lock.
static NTSTATUS DpmAdmitCurveLocked(const BC250_DEVICE* Device, ULONG Op, ULONGLONG Expected)
{
    const BC250_DPM_STATE* s = &Device->Dpm;

    if (Expected != s->Generation) return STATUS_RETRY;
    // The registry values are the board's, not this adapter's: another GPU in the machine must not delete them.
    if (!Device->Smu.BoardAllowed) return STATUS_NOT_SUPPORTED;
    // RESET is also the way out of a curve that a start refused, so it does not need a governing start: it deletes
    // the registry values and leaves the table's own line behind. Every other write acts on a trial, which only a
    // running governor can carry.
    if (Op == BC250_DPM_CURVE_OP_RESET) return STATUS_SUCCESS;
    if (!s->Created || s->Decision.mode != BC250_DPM_MODE_DPM) return STATUS_INVALID_DEVICE_STATE;
    // CANCEL is admitted after a give-up as well (0.7.211): the governor has stopped ticking, so the window cannot
    // end by itself, and RESET - the only other way out - also deletes the stored curve.
    if (s->GaveUp && Op != BC250_DPM_CURVE_OP_CANCEL) return STATUS_INVALID_DEVICE_STATE;
    return STATUS_SUCCESS;
}

// BC250_ESCAPE_RUN_DPM_CURVE (0.7.210). Software state only, like RUN_DPM_TUNE, so NoAdapterSynchronization=1 for
// every operation and no HardwareAccess: a new curve reaches the SMU through the governor's next tick and its
// checked transaction (DpmApply -> SmuSetPoint), never from this thread. What makes that safe is the argument of
// DpmTuneRequest above, with one addition: the governor reads the voltage column at every level change, so the
// escape writes the curve under SnapLock and the thread copies nothing - DpmLevelMv and DpmLevelVid take the same
// lock, and a torn read of 11 values could ask the firmware for a voltage nobody chose.
//
// The trial is the kernel's, not the tool's: a SET starts a window of its own, and the only ways out are a KEEP
// inside it, a CANCEL, the deadline, a stop and a power transition. A tool that is killed, hung or disconnected in
// the middle of a trial changes nothing about that. Nothing reaches the registry before a KEEP.
void DpmCurveRequest(BC250_DEVICE* Device, BC250_ESCAPE_DPM_CURVE* Data, ULONG Size, BOOLEAN Admin, ULONG EscapeFlags)
{
    BC250_DPM_STATE* s = &Device->Dpm;
    D3DDDI_ESCAPEFLAGS expectedFlags = {0};
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    const ULONG op = Data->Op;
    const BOOLEAN write = op != BC250_DPM_CURVE_OP_READ;
    const ULONGLONG expected = Data->ExpectedGeneration;
    const ULONG trialIn = Data->TrialMs;
    // KEEP reads Serial as an input: the trial the caller shows. The reply clears the word below, so it is taken here,
    // with every other input, before anything of this request is answered.
    const ULONG serialIn = Data->Serial;
    struct bc250_clock_curve candidate, active, stored, defaults;
    enum bc250_clock_curve_error error = BC250_CLOCK_CURVE_OK;
    unsigned int errorLevel = 0, i;
    BC250_DPM_SNAP snap;
    ULONG trialMs = 0, remaining, serial, applied, sets, keeps, cancels, reverts, level;
    ULONGLONG generation;
    BOOLEAN onTrial;
    KIRQL irql;

    RtlZeroMemory(&candidate, sizeof(candidate));
    RtlZeroMemory(&stored, sizeof(stored));
    for (i = 0; i < BC250_CURVE_POINTS; i++) candidate.mv[i] = Data->CandidateMv[i];
    bc250_clock_curve_default(&defaults);
    expectedFlags.NoAdapterSynchronization = 1;
    Data->Version = BC250_KMD_VERSION;
    Data->Status = BC250_ESCAPE_STATUS_REFUSED;
    Data->NtStatus = (ULONG)status;
    RtlZeroMemory(Data->CandidateMv, sizeof(Data->CandidateMv));
    Data->Flags = Data->Error = Data->ErrorLevel = 0;
    Data->TrialMs = Data->TrialRemainingMs = Data->Serial = Data->Applied = 0;
    if (Data->AbiVersion != BC250_DPM_CURVE_ABI || Size != sizeof(BC250_ESCAPE_DPM_CURVE) ||
        op > BC250_DPM_CURVE_OP_RESET || Data->Reserved[0] || Data->Reserved[1] ||
        EscapeFlags != expectedFlags.Value) return;
    if (write && !Admin) {
        Data->Status = BC250_ESCAPE_STATUS_NOT_ADMIN;
        Data->NtStatus = (ULONG)STATUS_ACCESS_DENIED;
        return;
    }
    if (!ExAcquireRundownProtection(&Device->StartHealth.Readers)) {
        Data->NtStatus = (ULONG)STATUS_DELETE_PENDING;
        return;
    }
    status = STATUS_SUCCESS;
    if (write) {
        DpmLock(s);
        status = DpmAdmitCurveLocked(Device, op, expected);
        if (!NT_SUCCESS(status)) {
            // Refused: the line below names it.
        } else if (op == BC250_DPM_CURVE_OP_SET) {
            ULONG asked = trialIn ? trialIn : s->CurveTrialMs;
            KeAcquireSpinLock(&s->SnapLock, &irql);
            error = bc250_dpm_curve_set_ex(&s->Curve, &candidate, asked, s->WideUv ? 1 : 0, &errorLevel);
            asked = s->Curve.trial_ms;
            KeReleaseSpinLock(&s->SnapLock, irql);
            if (error != BC250_CLOCK_CURVE_OK) status = STATUS_INVALID_PARAMETER;
            else {
                DpmLogCurve("on trial", &candidate);
                GuardLog("dpm: the curve trial runs for %lu ms; the stored curve comes back by itself", asked);
            }
        } else if (op == BC250_DPM_CURVE_OP_KEEP) {
            status = DpmKeepCurveLocked(s, serialIn, &error);
        } else if (op == BC250_DPM_CURVE_OP_CANCEL) {
            BOOLEAN reverted;
            KeAcquireSpinLock(&s->SnapLock, &irql);
            reverted = bc250_dpm_curve_cancel(&s->Curve) ? TRUE : FALSE;
            stored = s->Curve.stored;
            KeReleaseSpinLock(&s->SnapLock, irql);
            if (!reverted) status = STATUS_INVALID_DEVICE_STATE;
            else DpmLogCurve("trial cancelled, the stored curve is back", &stored);
        } else {
            status = DpmResetCurveLocked(s);
        }
        if (!NT_SUCCESS(status))
            GuardLog("dpm: curve op %lu refused 0x%08X (error %d at level %lu)", op, status, (int)error,
                     (ULONG)errorLevel);
        DpmUnlock(s);
    }
    // The reply: the three curves, the grid they live on, and where the governor is inside them.
    KeAcquireSpinLock(&s->SnapLock, &irql);
    // The generation of the start that runs now, and not the one of the governor's last published snapshot. The
    // gate above compares the caller's expectation with this same live value, and a start writes it before the
    // governor publishes anything, so the snapshot still carries the generation of the start before it for as long
    // as the rest of DpmStart takes. A reply built from the snapshot then refused a caller and told it that its own
    // start still runs. The value only grows, so a refusal at the gate always leaves two numbers that differ, and a
    // caller can say which gate refused it from the reply alone. The processor surface answers the same way.
    generation = s->Generation;
    active = s->Curve.active;
    stored = s->Curve.stored;
    candidate = s->Curve.candidate;
    onTrial = s->Curve.trial ? TRUE : FALSE;
    trialMs = s->Curve.trial ? s->Curve.trial_ms : s->CurveTrialMs;
    remaining = bc250_dpm_curve_remaining_ms(&s->Curve);
    serial = s->Curve.serial;
    applied = s->Curve.applied;
    sets = s->Curve.sets;
    keeps = s->Curve.keeps;
    cancels = s->Curve.cancels;
    reverts = s->Curve.reverts;
    level = s->Gov.level;
    snap = s->Snap;
    KeReleaseSpinLock(&s->SnapLock, irql);
    ExReleaseRundownProtection(&Device->StartHealth.Readers);
    {
        const BOOLEAN wideUv = InterlockedCompareExchange(&Device->Smu.WideUv, 0, 0) != 0;
        for (i = 0; i < BC250_CURVE_POINTS; i++) {
            Data->CandidateMv[i] = onTrial ? candidate.mv[i] : 0;
            Data->ActiveMv[i] = active.mv[i];
            Data->StoredMv[i] = stored.mv[i];
            Data->DefaultMv[i] = defaults.mv[i];
            Data->FloorMv[i] = bc250_clock_floor_mv_ex(bc250_dpm_level_mhz(BC250_CURVE_FIRST_LEVEL + i * BC250_CURVE_STRIDE),
                                                       wideUv ? 1 : 0);
        }
        Data->FirstMHz = bc250_dpm_level_mhz(BC250_CURVE_FIRST_LEVEL);
        Data->StepMHz = BC250_CURVE_STEP_MHZ;
        Data->Points = BC250_CURVE_POINTS;
        Data->TrialMs = trialMs;
        Data->TrialRemainingMs = remaining;
        Data->Serial = serial;
        Data->Applied = applied;
        Data->Error = (ULONG)error;
        Data->ErrorLevel = errorLevel;
        Data->Level = level;
        Data->LevelMHz = bc250_dpm_level_mhz(level);
        Data->LevelMv = bc250_clock_curve_mv(&active, level);
        Data->ObservedMHz = snap.ObservedMHz;
        Data->ObservedVid = snap.ObservedVid;
        Data->TemperatureMc = snap.TemperatureMc;
        Data->CeilingMHz = snap.MaxMHz;
        Data->Mode = snap.Mode;
        Data->Sets = sets;
        Data->Keeps = keeps;
        Data->Cancels = cancels;
        Data->Reverts = reverts;
        Data->Generation = generation;
        Data->Flags = (Device->FullWddm ? BC250_DPM_CURVE_FLAG_VALID : 0) |
                      (onTrial ? BC250_DPM_CURVE_FLAG_ON_TRIAL : 0) |
                      (bc250_clock_curve_is_default(&stored) ? 0 : BC250_DPM_CURVE_FLAG_STORED) |
                      (s->CurveMark == BC250_START_MARK_PENDING ? BC250_DPM_CURVE_FLAG_PENDING : 0) |
                      (s->CurveMark == BC250_START_MARK_CONFIRMED ? BC250_DPM_CURVE_FLAG_CONFIRMED : 0) |
                      (bc250_clock_curve_is_default(&active) ? BC250_DPM_CURVE_FLAG_DEFAULT : 0) |
                      ((snap.Flags & BC250_DPM_FLAG_GOVERNING) ? BC250_DPM_CURVE_FLAG_GOVERNING : 0) |
                      (applied == serial ? BC250_DPM_CURVE_FLAG_APPLIED : 0) |
                      (wideUv ? BC250_DPM_CURVE_FLAG_WIDE_UV : 0);
    }
    Data->NtStatus = (ULONG)status;
    Data->Status = NT_SUCCESS(status) ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED;
}
