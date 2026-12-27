/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bc250_board_envelope.h"
/*
 * BC-250 DPM: a load-driven GFX clock governor between the lab floor (1000 MHz / 820 mV) and at
 * most 2000 MHz, with thermal clamps and a boot guard. The load never goes under the lab floor. Two
 * other rules do, both at the floor's own 820 mV: the thermal clamp, down to 800 MHz (0.7.205), and the
 * idle state, 500 MHz while the GPU has no work (0.7.207).
 * Not amdgpu: amdgpu does no DPM on this part
 * under load (facts M90), the community governors run in user space. docs/design/dpm.md in
 * bc250-win is the design; this header is the part without Windows in it, so the host test
 * (test/dpm_test.c) runs exactly what the miniport runs.
 *
 * Four pure pieces:
 *   bc250_dpm_decide()        the settings and the boot guard: fixed-lab or DPM for this start,
 *                             and what the caller must persist before and after
 *   bc250_dpm_step()          one governor tick: GPU busy share and temperature in, a level out
 *   bc250_dpm_tune_check()    the thresholds and floor an administrator may set at run time (0.7.185)
 *   bc250_dpm_compute_check() the compute threshold set, in force while a compute context has work (BD-127)
 *   bc250_dpm_session_step()  the "running above the floor" marker that turns a crash at a high
 *                             clock into a fixed-lab next start
 * The idle state (0.7.207) is part of bc250_dpm_step(); bc250_dpm_idle_config() turns it on. So is the soft thermal
 * zone (0.7.213, BD-087): the cap starts stepping down at 86 C instead of 87 C, judged on the reading plus its own
 * slope extrapolated 15 s, and the 87 C hot cap stays behind it as the backstop on the raw reading. BD-281 adds two
 * rules for a load burst at a high clock, configured by bc250_dpm_burst_config(): a rate rule and a high-clock zone.
 * The operating points themselves are bc250_clock.h's table; a level is an index into it.
 */
#ifndef BC250_DPM_H
#define BC250_DPM_H

#include "bc250_clock.h"
#include "end_marker.h"

/* The board envelope defines fixed startup mode and the default DPM ceiling. */

/* The lab floor, 1000 MHz: the level a fixed start runs at, the lowest the load may ask for, and where every
 * rule that needs one clock this part is known to run puts it (a missing sensor, SetStablePowerState, the
 * fixed mode, stop, power down, giving up, an unknown readback). Index 10 on the 50 MHz grid (was index 5 on
 * the 100 MHz grid in 0.7.207). */
/* 800 MHz: the lowest level the thermal cap may reach (index 6 on the 50 MHz grid; 0.7.205, after RotTR scene
 * 2 held 88 C with the governor already at its 1000 MHz floor and the GPU 97 % busy). The tables publish no
 * level below 1000 MHz (facts M47) although unit A's firmware accepts 800 and 900 MHz (facts M785), so the
 * KMD may still withdraw it for a start: bc250_dpm_subfloor_refused(). */
/* 500 MHz: the idle point (0.7.207). Only the idle state goes there, and only while the GPU has no work; the
 * levels between it and the thermal floor (550..750 MHz) exist to keep the 50 MHz grid whole and no rule
 * selects them. The KMD may withdraw the point for a start: bc250_dpm_idle_refused(). */

/* A level of the whole table, the overclock rows included (a governor reaches them only when its start's tier and
 * ceiling admit them, bc250_dpm_decide). A level past the whole table reads as the qualified table's top. */
static __inline unsigned int bc250_dpm_level_mhz(unsigned int level)
{
	return bc250_clock_points[level < BC250_CLOCK_ALL_LEVELS ? level : BC250_DPM_TOP_LEVEL].mhz;
}
static __inline unsigned int bc250_dpm_level_mv(unsigned int level)
{
	return bc250_clock_points[level < BC250_CLOCK_ALL_LEVELS ? level : BC250_DPM_TOP_LEVEL].mv;
}
/* The level of an exact grid clock up to BC250_CLOCK_OC_CEILING_MHZ, or -1 (a clock somebody else set, a failed
 * readback). */
int bc250_dpm_level_of(unsigned int mhz);

/* ---- the settings and the boot guard -------------------------------------------------------- */

/* What the guard did, or why this start is fixed. Shared with the escape and the CLI. */
enum bc250_dpm_reason {
	BC250_DPM_REASON_NONE = 0,
	BC250_DPM_REASON_NOT_REQUESTED = 1,	/* DpmMode is 0, or absent with a fixed default */
	BC250_DPM_REASON_INVALID_SETTING = 2,	/* DpmMode or DpmMaxMHz out of range: fixed, kept */
	BC250_DPM_REASON_UNCONFIRMED = 3,	/* an earlier DPM start was never confirmed */
	BC250_DPM_REASON_UNCLEAN = 4,		/* earlier starts ended while above the floor, not only the last one */
	BC250_DPM_REASON_REGISTRY = 5,		/* the pending mark could not be made durable */
	BC250_DPM_REASON_NO_SMU = 6,		/* no native SMU owner (EnableNativeSmu closed) */
	BC250_DPM_REASON_NOT_RUN = 7,		/* the device start did not reach the governor */
	BC250_DPM_REASON_SMU_ERROR = 8,		/* the governor gave up after repeated SMU failures */
	BC250_DPM_REASON_KEPT = 9,		/* DPM runs, with one death of the machine above the floor to remember */
	BC250_DPM_REASON_COUNT
};

/* The encoded request: a tag and the ceiling clock. Pending and Confirmed hold it, so a confirmed
 * 1600 MHz ceiling does not cover a later 2000. */
static __inline unsigned int bc250_dpm_encode(unsigned int max_mhz)
{
	return BC250_DPM_ENCODED_TAG | (max_mhz & 0xFFFFu);
}

struct bc250_dpm_request {
	int		smu_online;		/* the native SMU owner started */
	int		mode_present;		/* DpmMode exists as a REG_DWORD */
	unsigned int	mode;
	int		max_present;		/* DpmMaxMHz */
	unsigned int	max_mhz;
	int		pending_present;	/* DpmPending */
	unsigned int	pending;
	int		confirmed_present;	/* DpmConfirmed */
	unsigned int	confirmed;
	/* DpmSession, the marker of end_marker.h: a start ran above the floor and did not end. DPM stays on after one
	 * such death of the machine, and a second one in a row falls back. */
	int		session_present;
	unsigned int	session;
	int		starts_confirmed;	/* no start before this one still waits for its confirmation (guard.c) */
	int		boot_confirmed;		/* an earlier start of this same boot was confirmed: a driver restart */
	int		own_curve;		/* a stored voltage curve: one such end is evidence against it */
	int		closed_present;		/* DpmClosedReason: the driver itself wrote the fixed mode (0.7.208) */
	unsigned int	closed;
	/* The overclock tier this start runs (include/bc250_oc.h, already decided). It moves the highest ceiling
	 * DpmMaxMHz may name and nothing else: the default ceiling stays BC250_DPM_DEFAULT_MAX_MHZ. 0 is the tier none,
	 * so a request that never set it is today's request. */
	unsigned int	tier;
};

struct bc250_dpm_decision {
	unsigned int	requested;		/* the mode asked for, the default when absent */
	unsigned int	mode;			/* what this start runs */
	unsigned int	max_mhz, max_level;	/* the ceiling, grid-rounded down; the floor when fixed */
	unsigned int	encoded;		/* bc250_dpm_encode(max_mhz) of a DPM request, else 0 */
	unsigned int	reason;
	int		force_fixed;		/* persist: DpmMode = 0, delete Pending, Confirmed, Session */
	int		mark_pending;		/* persist DpmPending = encoded before the first raise */
	int		clear_pending;		/* a stale mark of a request that is no longer made */
	struct end_marker_plan marker;		/* what to do with DpmSession; force_fixed deletes it by itself */
	int		confirmed;		/* Confirmed == encoded: no pending mark for this start */
	/* The durable record of a fallback (0.7.208), the way interop_policy.c keeps InteropClosedReason.
	 * force_fixed writes closed_reason into DpmClosedReason, so the next boot still knows that the driver
	 * wrote DpmMode 0 and the release installer does not read the 0 as a setting of the tester (BD-069).
	 * DpmLastReason cannot carry that: every start overwrites it, and a start that reads DpmMode 0 writes
	 * NOT_REQUESTED over the fallback. */
	unsigned int	closed_reason;		/* the record after this start: force_fixed writes this value into
						 * DpmClosedReason (driver/kmd/dpm.c PersistFallback), every other
						 * start reports here what the key keeps. 0 for no record */
	int		clear_closed;		/* delete DpmClosedReason: DpmMode is not the fixed mode any more */
	/* DpmMaxMHz is above what this start's tier admits but inside the overclock range: the start runs at the
	 * tier's own ceiling instead (a tier that was turned off or reset keeps DPM, at a lower clock). The stored
	 * value is kept, so the same ceiling comes back with the tier. */
	int		clamped;
};

void bc250_dpm_decide(const struct bc250_dpm_request *r, struct bc250_dpm_decision *d);

/* ---- the governor ---------------------------------------------------------------------------- */

/* What holds the level below what the load asks for. Shared with the escape and the CLI. */
enum bc250_dpm_throttle {
	BC250_DPM_THROTTLE_NONE = 0,
	BC250_DPM_THROTTLE_THERMAL_SOFT = 1,	/* 87 C: stepped down, no raise */
	BC250_DPM_THROTTLE_THERMAL_HARD = 2,	/* 90 C: at the thermal floor (800 MHz since 0.7.205) */
	BC250_DPM_THROTTLE_SENSOR = 3,		/* no temperature reading: at the floor */
	BC250_DPM_THROTTLE_MAX_SETTING = 4,	/* DpmMaxMHz */
	BC250_DPM_THROTTLE_STABLE = 5,		/* D3D12 SetStablePowerState: pinned to the floor */
	BC250_DPM_THROTTLE_SMU = 6,		/* the governor stopped after SMU failures */
	BC250_DPM_THROTTLE_FIXED = 7,		/* this start is fixed-lab */
	BC250_DPM_THROTTLE_THERMAL_WARM = 8,	/* WARM_MC (85 C in 0.7.200, 87 C from 0.7.204): a raise refused */
	BC250_DPM_THROTTLE_THERMAL_RAMP = 9,	/* 70 C to WARM_MC (0.7.203): a raise cut to one level, or held */
	BC250_DPM_THROTTLE_IDLE = 10,		/* the idle state holds the clock at the idle point, or is being left (0.7.207) */
	BC250_DPM_THROTTLE_THERMAL_ZONE = 11,	/* the soft zone (0.7.213): the cap stepped down below HOT_MC */
	BC250_DPM_THROTTLE_POWER_CAP = 12,	/* opt-in software socket-power ceiling (Issue #48) */
	BC250_DPM_THROTTLE_COUNT
};

/* Thresholds. Busy is in permille of the tick's wall time. These are the defaults every start begins
 * with; an administrator may change them at run time (struct bc250_dpm_tune below). */
/* The warm zone (0.7.200, after session 344: 1500 MHz held while Tctl rose 83.5 -> 85.3 C): from here up no
 * raise of clock or voltage; the level holds, a lowering still happens. 85 C (HOT_MC - 2 C) in 0.7.200-203; at HOT_MC
 * (87 C) from 0.7.204. The rule stays as a backstop at and above
 * HOT_MC, where the hot cap already holds the clock at or below the running level, and the clock gate refuses a
 * raise. Never above HOT_MC: the hot cap's step down and this rule's hold then cover the same readings.
 * Since 0.7.213 this constant is only what the rule falls back to with the soft zone off: with the zone on the
 * threshold in force is the soft-release threshold, HOT_MC - soft_delta_mc (83.0 C by default), and it is read with the
 * zone's lead. bc250_dpm_warm_mc() is the one place that decides. The two belong together: the cap's up side and the
 * clock's up side must not disagree, or a released cap would be followed by a clock the zone is about to take back.
 * The thermal ramp's table still runs to BC250_DPM_WARM_MC (bc250_dpm_ramp_interval_ms), on the raw reading, because
 * it spaces raises below the knee as well and its shape was measured against 87 C (session 367). */
/* The thermal ramp (0.7.203, session 367): from RAMP_KNEE_MC up to WARM_MC a raise goes one level at most, and only
 * when the last raise is at least the ramp interval ago. The interval grows linearly from RAMP_MIN_MS at the knee to
 * RAMP_MAX_MS at WARM_MC (bc250_dpm_ramp_interval_ms). In session 367 the load raised 1000 -> 2000 MHz within one
 * telemetry interval at 75.7 C; at 2000 MHz / 1000 mV the hot spot gained some 12 C in 5 s and read 87.1 C, and the
 * 85 C warm zone of that KMD could not act, because it looks only at the reading of the tick and the raise was already
 * done. One 50 MHz level (at most 10 mV) per halved ramp interval (500..2000 ms, preserving the 100 MHz baseline's
 * 1000..4000 ms slew rate in MHz/s) lets each raise show in the reading before the next one: the hot spot's fast time
 * constant is about 3 s (session 367: some 12 C of a 15 C rise in 5 s). Below the knee the load raises as before: the
 * knee plus the fast rise of a jump to 2000 MHz (about
 * 15 C) stays under 87 C. test_plant367 in dpm_test.c holds the evidence: on its plant the old rule puts the hot spot
 * past 87 C for every start from 74 C, the ramp for none up to 83 C, and both settle at the same clock from a cold
 * start. Fixed values, not in struct bc250_dpm_tune: the RUN_DPM_TUNE escape (ABI 2, 152 bytes) has no field for them,
 * and a new field is an ABI change. */
/* 90 C: the thermal floor at once (800 MHz since 0.7.205; the lab floor when a sub-floor transition was
 * refused, bc250_dpm_subfloor_refused). A missing reading clamps to the lab floor and never raises the cap. */
/* The soft release (BD-055): below HOT_MC - delta for a whole step, the cap rises one level. Without it the cap holds
 * anywhere between RELEASE_MC and HOT_MC, so under a sustained load one excursion past 87 C costs levels for the rest
 * of the load (sessions 318, 320, 321: 2000 -> 1500..1600 MHz, frozen at 85.6-86.2 C). It was off by default until
 * 0.7.213, where it became the up side of the soft zone below: 4.0 C under HOT_MC, which is 83.0 C, held for 4 s.
 * The soft zone's own search picked both numbers (scratch/thermal-zone/sim, best.txt "What the recommendation needs"),
 * and this threshold is also where the warm zone now refuses a raise (bc250_dpm_warm_mc). */
/* The soft thermal zone (0.7.213, BD-087, GRAPH.md C56, after session 436). The hot cap first acts at HOT_MC, which is
 * also where the lab runner ends a game (87 C held 10 s, or 89 C at once), and the die's time constant is about 25 s:
 * in 436 the benchmark read 80.2 C at 1500 MHz, 84.0 C at 1200 MHz 32 s later and 88.8 C at 800 MHz 31 s after that,
 * and the runner stopped the game while the governor was still stepping down. A controller that first acts at 87 C
 * cannot hold 87 C, so the cap now starts stepping at ZONE_MC and the clock stops rising at the soft-release
 * threshold, both of them read with a lead.
 *
 * The numbers are the result of an exhaustive search over 6393 threshold/timer/trigger variants, replayed on 21
 * recorded game sessions with each session's own measured disturbance over a fitted die model
 * (P:\BC-250\scratch\thermal-zone, sim/best.txt; the model reproduces each session's Tctl to 0.13-0.23 C rms). The
 * recommendation is the highest-clock variant that never reaches 87 C on any trace AND keeps the runner clear under
 * every perturbation a fixed 800 MHz itself survives: peak 86.7 C, 0 s at or above 87 C, mean 1073 MHz against the
 * shipped governor's 1131 MHz, which peaks 89.0 C and loses four of the traces. On 436 it peaks 85.9 C instead of
 * 88.9 C and does not stop.
 *
 * Those are the numbers of a search whose plant has no sensor noise in it, and the lead they were scored with had no
 * cap on it. The safety review of this change measured what the recorded noise does to such a lead (LEAD_MAX_MC below)
 * and the thresholds were scored again with it, by replaying the same 21 sessions through this code over the same plant
 * with each session's own recorded noise added to the die (scratch/thermal-zone/review-dpm, validation.txt). What ships
 * is that second set of numbers: peak 87.3 C, 9.4 s at or above 87 C in some two hours of play, no runner stop on any
 * trace, mean 1048 MHz, and 436 at 85.4 C with no reading at 87 C. The figures of the paragraph above stand as what the
 * search found on a noise-free plant, not as a claim about the driver.
 *
 * ZONE_MC is HOT_MC - ZONE_DELTA_MC = 86.0 C. It is not "87 C minus a margin": the overshoot the controller allows
 * grows with the clock it is allowed to reach, which is why a cooler die wants a LOWER threshold, not a higher one. */
/* One level off the cap per this, while in the zone. The noise-free search picked 3000 ms, with a lead that had no cap
 * on it; the safety review's cap (BC250_DPM_ZONE_LEAD_MAX_MC) means the zone acts at a raw 84.0 C instead of the 78 to
 * 83 C that the noise itself was producing, so it has less warning and has to step faster. 1500 ms is where both
 * validations come out clean: on the fitted plant every arm of test_zone436 stays under 87 C with no runner stop, and
 * over the 21 recorded sessions replayed closed-loop with their own sensor noise the die peaks at 87.3 C with 9.4 s at
 * or above 87 C in some two hours of play and no stop, against 89.3 C, 149.3 s and five stops for the 0.7.212 rules, for
 * a mean clock of 1048 MHz against 1099 (scratch/thermal-zone/review-dpm). */
/* The lead. Every threshold of the zone and of the soft release is judged on Tctl plus the slope of the last
 * ZONE_SLOPE_MS seconds times this, when that is higher than Tctl itself. It is the whole gain of the search: at
 * identical thresholds, turning it off gives peak 87.58 C and 47.5 s at or above 87 C over the 21 traces, and turning
 * it on gives 86.71 C and no second at all, for 2.7 % of the mean clock. A plain threshold, however low, cannot do
 * this - it is the 25 s lag that beats it. In the driver it is a least-squares fit over a short ring of past readings
 * (bc250_dpm_governor::slope_mc), a deadband, and a cap: SLOPE_MIN_MC and LEAD_MAX_MC below say why each of the three
 * is there. The fit's span is whatever the ring really covers, never a figure assumed from the slot spacing, because a
 * skipped slot widens it. HOT_MC and CRITICAL_MC keep reading the raw sensor: the backstop must never be a guess. */
/* The ring the slope is measured over: one reading per slot, a slot every SLOPE_SLOT_MS. With 20 slots a full ring
 * spans 4.75 to 5.0 s, which is SLOPE_MS within one slot, and the fit below divides by the span it measures, so the
 * estimate is exact whatever the governor's real tick period turned out to be. 20 slots is 160 bytes of the governor;
 * a per-tick ring at BC250_DPM_TICK_MS would be ten times that for no better slope. A tick that brings no reading
 * skips its slot and the span grows, so the span is checked against SLOPE_MAX_SPAN_MS instead of assumed. */
/* The widest ring the lead is taken from. A reading that fails now and then skips its slot instead of emptying the
 * ring (0.7.213 review), so the span may exceed SLOPE_MS; past this the readings are too old to extrapolate from and
 * the lead reports unavailable. Twice the window: a slope over 10 s still says something about a die whose time
 * constant is 25 s. */
/* The deadband and the cap on the lead (0.7.213 safety review, finding 4). The slope is the least-squares fit over the
 * ring, not the difference of its two ends, because both ends carry the full noise of one reading each: replayed on the
 * recorded sessions' thermally flat segments the two-point estimator reported a lead of up to 7.8 C, which moved the
 * zone's 86.0 C threshold down to a raw 78 C.
 *   The deadband is on the fitted rise over the ring's own span: under it the die counts as flat and there is no lead at
 *   all. 200 mC over 5 s is 0.04 C/s, well under the 0.12 to 0.15 C/s of session 436, so it costs no signal.
 *   The cap is what makes the bound provable, and the fit alone does not: the recorded 1 s samples jump by up to 1 C on
 *   a die whose time constant is 25 s, and no estimator over a 5 s window can tell one such jump from the start of a
 *   real rise. With the lead capped the zone cannot engage below bc250_dpm_zone_mc() minus the cap, a raw 84.0 C at the
 *   default threshold. It costs almost nothing: over the 21 recorded sessions the median lead on a rising die is 1.2 to
 *   1.5 C, and 436's own rise carries 1.8 to 2.25 C, so the signal sits at or under the cap already. */
/* The zone acts only while the GPU is doing work (0.7.213 safety review, finding 2). An idle GPU is not the heat source
 * the zone addresses: the clock is already at the idle point or the lab floor, a cap stepped down to 800 MHz lowers
 * nothing, and the cap then stays there until the die falls under the soft-release threshold, so the first work of the
 * next burst runs at 800 MHz on a die the CPU was heating. Refusing to act costs no safety, because from the
 * soft-release threshold up the clock gate already refuses every raise: a GPU that gets work at 86 C cannot go above the
 * lab floor whatever the cap says.
 * "Work" is the GFX ring, the graphics engine or the paging engine; the share has to beat a single desktop frame, which
 * is 1000 / BC250_DPM_TICK_MS = 40 permille of its own tick, and QUIET_MS without any of the three is the idle state's
 * own definition of an idle GPU (BC250_DPM_IDLE_HOLD_MS). The gate holds from the governor's first tick and across a
 * stall: zone_quiet_ms starts saturated and saturates again on a clamped tick with no work, because a window counted
 * from a start or from a resume is a window in which the zone acts on a GPU nobody has given work to. */
/* The idle state (0.7.207: when the lab has no work, its GPU clock is 500 MHz). While the GPU has no work the
 * governor holds the idle point, below the lab floor, at the floor's own 820 mV. The three settings are the
 * KMD's registry values DpmIdleMHz, DpmIdleHoldMs and DpmIdleBusyPermille (driver/kmd/dpm.c), checked and
 * taken by bc250_dpm_idle_config(); they are not part of struct bc250_dpm_tune, so the RUN_DPM_TUNE escape
 * and its ABI do not change. DpmIdleMHz 0 turns the whole state off, which is exactly 0.7.205 behaviour. */
/* The GPU must have had no work for this long before the clock goes to the idle point. The desktop on the
 * GPU (DWM) gives short bursts, so the rule is the busy share over the whole window, not a strict zero. */
/* The share at which one tick of its own leaves the state: the fast exit. It is not the entry threshold on purpose.
 * Entry admits a mean of 2 permille because a static desktop wakes for single frames, and one such frame is
 * 1000 / BC250_DPM_TICK_MS = 40 permille of its own tick (one active GRBM sample of the 25 a 25 ms tick holds),
 * twenty times that mean. Comparing a tick's own share with the entry threshold therefore left the state at the
 * very frame the mean rule was written to tolerate: on the policy itself, one wake per second gave 15 entries and
 * 15 exits a minute and held the point for a quarter of the time. A tick at or above half its own wall time is
 * work no desktop frame reaches: 12.5 ms of GPU work inside one 25 ms tick at 500 MHz is a frame that comes near a
 * 60 Hz deadline, and a game's first busy tick reads 900 permille and more. Anything under it that lasts leaves
 * through the window rule: the work of the trailing window reaches BC250_DPM_IDLE_LEAVE_PERMILLE.
 *
 * Since 0.7.216.6 work on the GFX ring (ring_busy) no longer leaves the state by itself. With the desktop composed
 * on our GPU every DWM frame - the cursor, the clock, an overlay redraw - is a submission, and the ring rule left the
 * idle point at each one: 500 -> 1000 MHz, three seconds at the lab floor for the next quiet window, back to 500, and
 * again, every two seconds on the lab monitor and 29 exits in 6.5 minutes at a quiet desktop (2026-10-07). The
 * idle point is now a DPM level with hysteresis: it holds while its own work fits it and is left by work that does
 * not. The ring still gates the entry, which is unchanged. */
/* The slow exit: the trailing window's mean busy share at the idle point, in permille, at which the state is left
 * (DpmIdleLeavePermille). The window is the hold time; its work is counted as the ticks come, and the state is left
 * at the tick at which the window's work reaches this share of the whole window, not at the window's end, so a
 * steady load of at least twice the share leaves within one hold time wherever in a window it starts.
 *
 * Why 150. The measured desktop is far under it: the idle phases of the C62 identification (R120, 24 samples at
 * 1.75 s, 500 MHz, quiet desktop on the GPU) read a tick share of 0 and a busy average of 2 to 6 permille, and the
 * DWM frames that caused the flapping are about 2 ms of GPU work per 2 s, some 1 permille at the lab floor and 2 at
 * the idle point. A desktop that animates at 60 Hz with 2 ms of work a frame is 120 permille here and still fits.
 * And what stays under it fits the point: 150 permille at 500 MHz is about 75 at the lab floor, an order of magnitude
 * under the load governor's own lowering threshold (BC250_DPM_DOWN_PERMILLE, 650), so the lab floor would serve the
 * same work at the same throughput, only each frame's 2.5 ms becomes 1.25 ms, both far inside a 16.7 ms frame. It is
 * the middle of the 100 to 250 permille band the review asked for: below it a video or an animated page starts to
 * flap again, above it a sustained 30 % load (the test's case) would need more than one hold time. */

/* The busy signal (docs/design/dpm.md, "Busy"). The miniport samples GRBM_STATUS.GUI_ACTIVE every
 * HW_SAMPLE_US and counts the samples and the active ones per tick: the graphics engine's own
 * activity, whichever path fed it. KMD 0.7.175 used the GFX ring's submit-to-fence time instead;
 * that stays as the fallback for a tick with too few samples (a sampler that could not start, a
 * power transition). */
enum bc250_dpm_busy_source { BC250_DPM_BUSY_SUBMIT = 0, BC250_DPM_BUSY_GRBM = 1 };
/* The tick's busy share in permille: active/samples rounded, or submit_permille (clamped to 1000)
 * when samples < HW_MIN_SAMPLES. An active count above samples (a sample that landed between the
 * caller's two reads) counts as samples. */
unsigned int bc250_dpm_busy_permille(unsigned int samples, unsigned int active, unsigned int submit_permille,
				     enum bc250_dpm_busy_source *source);
/* The least time between two raises at a temperature (the thermal ramp, 0.7.203): 0 below RAMP_KNEE_MC, RAMP_MIN_MS at
 * the knee, linear up to RAMP_MAX_MS at WARM_MC (87 C from 0.7.204) and above, where no raise happens anyway. */
unsigned int bc250_dpm_ramp_interval_ms(int temperature_mc);

/* ---- runtime tuning (0.7.185) --------------------------------------------------------------- */

/* The four thresholds above and a runtime floor, set by an administrator through the driver's escape
 * (BC250_ESCAPE_RUN_DPM_TUNE) while a DPM start runs, for A/B experiments. Never persisted: every start
 * begins with bc250_dpm_tune_default(). The floor is a level of the clock table the governor does not go
 * below on its own; it never beats the thermal cap, the critical rule, a missing sensor or
 * SetStablePowerState, and it never exceeds the start's ceiling (max_level, DpmMaxMHz). It never goes under
 * BC250_DPM_FLOOR_LEVEL either (0.7.205): the points below it belong to the thermal cap and the idle state
 * alone, and a runtime floor there would say nothing, because the load never asks for them. A runtime floor
 * also turns the idle state off while it is set (0.7.207): the operator asked for a clock, not for 500 MHz. */
struct bc250_dpm_tune {
	unsigned int	up_permille;
	unsigned int	target_permille;
	unsigned int	down_permille;
	unsigned int	down_hold_ms;
	unsigned int	floor_level;		/* BC250_DPM_FLOOR_LEVEL: no runtime floor; never below it */
	/* The thermal cap's timing (0.7.197, BD-055). Not the limits: HOT, RELEASE and CRITICAL stay fixed. */
	unsigned int	hot_step_ms;		/* at most one thermal step down per this */
	unsigned int	soft_delta_mc;		/* soft release below HOT_MC - this; 0: none */
	unsigned int	soft_step_ms;		/* held below that for this: the cap rises one level */
	/* The soft zone (0.7.213, BD-087). zone_delta_mc 0 turns the whole zone off, the lead with it. */
	unsigned int	zone_delta_mc;		/* the zone steps the cap down from HOT_MC - this; 0: no zone */
	unsigned int	zone_step_ms;		/* at most one zone step down per this */
	unsigned int	zone_lead_ms;		/* the lead the zone's thresholds are judged with; 0: raw readings */
	/* Opt-in software socket-power ceiling (Issue #48). 0: off (default); 60..150 W in 5 W steps. */
	unsigned int	power_cap_w;
};
/* The soft threshold lies strictly between RELEASE_MC and HOT_MC, at least half a degree from each. */
/* The soft zone (0.7.213). Its threshold lies strictly between the soft-release threshold and HOT_MC, at least half a
 * degree from each, so the two never read the same temperature: zone_delta_mc + 500 <= soft_delta_mc, and a zone with
 * no soft release above it is refused (the cap could then only ever fall). The upper bound on zone_delta_mc is the
 * soft-release bound less that half degree; the arithmetic, not a second number, keeps them consistent. The step's
 * lower bound is the hot step's, ten governor ticks. The lead has no lower bound (0 turns it off) and a minute is as
 * far as an extrapolation of a 5 s slope can be worth anything on a die whose time constant is 25 s. */
/* Why a tune was refused. Shared with the escape and the CLI. */
enum bc250_dpm_tune_error {
	BC250_DPM_TUNE_OK = 0,
	BC250_DPM_TUNE_RANGE = 1,		/* a threshold outside MIN..MAX_PERMILLE */
	BC250_DPM_TUNE_ORDER = 2,		/* not down < target < up */
	BC250_DPM_TUNE_LOWERING = 3,		/* invariant 1: a one-step lowering could land at or above up */
	BC250_DPM_TUNE_RAISE = 4,		/* invariant 2: a raise could land below down */
	BC250_DPM_TUNE_HOLD = 5,		/* down_hold_ms outside MIN..MAX_HOLD_MS */
	BC250_DPM_TUNE_FLOOR = 6,		/* the floor is not a table level from the lab floor to the start's ceiling */
	BC250_DPM_TUNE_THERMAL = 7,		/* hot step, soft delta or soft step outside its range */
	BC250_DPM_TUNE_ZONE = 8,		/* the soft zone: a value out of range, or no deadband under HOT_MC (0.7.213) */
	BC250_DPM_TUNE_POWER_CAP = 9,		/* power_cap_w not 0 or 60..150 W in 5 W steps */
	BC250_DPM_TUNE_COUNT
};
void bc250_dpm_tune_default(struct bc250_dpm_tune *t);
/* The 0.7.212 thermal rules in a tune: no soft zone, no lead, no soft release, so the hot cap at HOT_MC is the only
 * rule that reads the temperature and the warm zone is back at HOT_MC. The KMD calls it for a start whose
 * DpmThermalZone is 0, which is the one switch that turns the zone off; a run-time RUN_DPM_TUNE reset goes back to
 * bc250_dpm_tune_default() and therefore turns the zone on again. The thresholds, the floor and the hot step are left
 * exactly as they are, so this composes with any other tune. */
void bc250_dpm_tune_zone_off(struct bc250_dpm_tune *t);
/* The zone's step-down threshold in mC, 0 when the zone is off, and the highest reading at which a raise of the clock
 * is still admitted (BC250_DPM_WARM_MC, or the soft-release threshold with the zone on). The KMD's log line, the escape
 * and the host test read both instead of recomputing them. */
int bc250_dpm_zone_mc(const struct bc250_dpm_tune *t);
int bc250_dpm_warm_mc(const struct bc250_dpm_tune *t);
/* Ranges, order, then two invariants over the clock table, both checked exactly (every level, every busy
 * share the governor can see), not by a rule of thumb about the table's shape:
 *
 * 1. A one-step lowering never lands at or above up. For every level L in 1..TOP:
 *	(down + 1) x mhz(L) <= up x mhz(L - 1)
 *    A lowering from L happens once the average stays below down. With the average settled on the load (it
 *    settles at most one permille under the tick's busy share, and that share is truncated to a whole
 *    permille) the load at L is below down + 1 permille, so at L - 1 the same work is below
 *    (down + 1) x mhz(L) / mhz(L - 1) <= up permille: no raise answers the step down. mhz(L) / mhz(L - 1) is
 *    largest at the bottom of this table (1050 / 1000), where the inequality reads 21 x (down + 1) <= 20 x up;
 *    the defaults: 21 x 651 = 13671 <= 18000.
 * 2. A raise never lands below down. For every level L in 0..TOP-1 and every busy share b in up..1000, with
 *    N the level bc250_dpm_step raises to (the lowest whose clock covers mhz(L) x b / target, at least L + 1):
 *	down x mhz(N) <= b x mhz(L)
 *    The same work then fills at least down permille at N, the average comes down to it from above up and
 *    never crosses down, so no lowering follows a raise. Together with the order (target < up) a constant
 *    load settles after at most one raise. Invariant 1 alone does not give that: the average lags a step
 *    down by several ticks, so a short hold can take a second step during that lag, and a raise landing
 *    below down then starts the cycle again (the host test sweeps both). The defaults: the lowest landing
 *    on the 50 MHz grid stays well above 650 permille (e.g. 921 at 1000 MHz raised to 1200 MHz lands at 767.5).
 *
 * The hold's lower bound is about SMU traffic (each lowering is a transaction), not stability: with both
 * invariants the host test finds no oscillation down to a one-tick hold.
 *
 * The thermal timing last: hot step MIN..MAX_HOT_STEP_MS, soft delta 0 or MIN..MAX_SOFT_DELTA_MC, soft step
 * MIN..MAX_SOFT_STEP_MS (checked even while the soft release is off, so that turning it on later is one field), and
 * then the soft zone (0.7.213): zone delta 0 or MIN..MAX_ZONE_DELTA_MC, zone step MIN..MAX_ZONE_STEP_MS, zone lead at
 * most MAX_ZONE_LEAD_MS, and the deadband zone_delta_mc + 500 <= soft_delta_mc, which also refuses a zone with the soft
 * release off. */
enum bc250_dpm_tune_error bc250_dpm_tune_check(const struct bc250_dpm_tune *t, unsigned int max_level);

/* ---- the compute threshold set (BD-127) ------------------------------------------------------ */

/* A second set of the three load thresholds, in force while the GPU has compute work: a compute context is open and
 * one submitted something in the last BC250_DPM_COMPUTE_WORK_MS. The KMD counts those contexts (a BC2C blob with
 * BC250_UMD_C_COMPUTE, driver/kmd/wddm.c), marks the time of their submissions and reports the count in every tick;
 * nothing else selects the set.
 *
 * Why a second set at all. The graphics thresholds raise at 900 permille, which a frame-bound renderer
 * reaches whenever the clock is its limit. A compute client does not: it hands the GPU one dispatch, waits
 * for it on the CPU and hands over the next, so the busy share measures the split between the two and not
 * the headroom. Measured on unit A (BD-127, 2026-10-12): a 1.7B model generating through HIP held a mean
 * busy share of 57.9 % at 1000 MHz, 54.9 % at 1500 and 47.2 % at 2000, while the tokens a second went
 * 47.4 -> 59.6 -> 62.0. The share hardly moves with the clock, so it says nothing about the headroom, and
 * the 900 permille threshold never fired: the governor sat at the lab floor through the whole run and left
 * 31 % of the throughput on the table. The compute set raises from 400 permille instead and aims a raise at
 * 300, which takes 58 % at 1000 MHz to the ceiling in one step and holds it there at 47 %.
 *
 * What it does NOT change. Every thermal rule, the runtime floor, SetStablePowerState, the ceiling
 * (DpmMaxMHz) and the idle state read the same values they always did: the set replaces the three load
 * thresholds of the tick and nothing else, so a hot part is still held by the cap and a quiet GPU still goes
 * to the idle point - an open but idle compute process (a model server with nothing to answer) costs no
 * power. The set is checked by bc250_dpm_tune_check, through bc250_dpm_compute_check, so both invariants
 * over the clock table hold for it exactly as for the graphics set. */
struct bc250_dpm_compute {
	int		on;			/* the set may be selected in this start (DpmComputeProfile) */
	unsigned int	up_permille;
	unsigned int	target_permille;
	unsigned int	down_permille;
};
void bc250_dpm_compute_default(struct bc250_dpm_compute *c);
/* The compute set under the same rules as the graphics one: the three thresholds are put into a copy of *t
 * and bc250_dpm_tune_check judges the whole thing, so a compute set can never break an invariant a tune
 * could not break either. An off set (on 0) is checked all the same, so that turning it on later is one
 * field and not a new refusal. */
enum bc250_dpm_tune_error bc250_dpm_compute_check(const struct bc250_dpm_compute *c,
						  const struct bc250_dpm_tune *t, unsigned int max_level);
/* bc250_dpm_set_compute and bc250_dpm_compute_on are below, with the governor they read. */

struct bc250_dpm_input {
	unsigned int	busy_permille;		/* 0..1000 over this tick */
	int		temperature_mc;
	int		temperature_valid;
	unsigned int	dt_ms;			/* since the previous tick */
	/* Work outstanding on the GFX ring at this tick (the KMD's GfxSubmitBusy): submitted and not yet
	 * retired, whatever the hardware's busy samples say. The idle state reads it for its entry (0.7.207): a
	 * submission waiting on a fence keeps the clock at the lab floor. Since 0.7.216.6 it no longer ends an idle
	 * episode by itself (BC250_DPM_IDLE_EXIT_PERMILLE says why); the soft zone's work gate reads it as well.
	 * Zero is "the ring is empty". */
	int		ring_busy;
	/* The paging node's busy share over this tick, from the same hardware samples as busy_permille
	 * (SDMA0_STATUS_REG.IDLE), 0 for a tick with too few samples. The idle state alone reads it (0.7.207):
	 * busy_permille is GRBM GUI_ACTIVE and ring_busy is the GFX ring, so both are blind to a transfer on the
	 * paging queue, and without this field an eviction or an upload with the GFX ring empty would run at the
	 * idle point and nothing would end the state. The load governor keeps its GFX-only accounting. */
	unsigned int	sdma_permille;
	/* Compute work at this tick (BD-127): not zero while a compute context is open and one submitted something in
	 * the last BC250_DPM_COMPUTE_WORK_MS. Then, and with the compute set on for this start, the three load
	 * thresholds of this tick are the compute set's. Zero is also what a caller that knows nothing of this field
	 * leaves behind, so the graphics thresholds are the unchanged default. */
	unsigned int	compute_work;
	/* The serial of the active voltage curve at this tick (BD-228), read with the curve under its lock. A recalled
	 * level counts only under the serial it was confirmed with. 0 for a caller that has no curve. */
	unsigned int	curve_serial;
	/* Fresh SMU socket-power telemetry for the optional software power ceiling (Issue #48). 0 / power_valid=0
	 * when unavailable or stale; zero-initialized callers are unchanged. */
	unsigned int	socket_power_mw;
	unsigned int	socket_power_avg_mw;
	int		power_valid;
};

struct bc250_dpm_governor {
	unsigned int	max_level;		/* the setting's ceiling */
	unsigned int	level;			/* the level the hardware is at, as the caller committed it */
	unsigned int	thermal_cap;		/* the thermal clamp, max_level when released */
	unsigned int	avg_permille;		/* busy, exponential average, 1/4 per tick */
	unsigned int	down_ms, hot_ms, release_ms;
	unsigned int	soft_ms;		/* held below the soft threshold */
	unsigned int	cap_ms;			/* since the thermal cap last changed, saturating */
	unsigned int	soft_releases;		/* cap raises by the soft release */
	int		hot;			/* inside a >= 87 C episode */
	int		stable;			/* SetStablePowerState(TRUE) */
	unsigned int	throttle;		/* enum bc250_dpm_throttle of the last step */
	unsigned int	want;			/* what the load asked for in the last step */
	unsigned int	raises, lowers, thermal_events;
	struct bc250_dpm_tune tune;		/* the thresholds and floor in force; bc250_dpm_set_tune changes them */
	/* The compute threshold set (BD-127). compute is the setting of this start, compute_set says whether the
	 * last tick governed with it, and compute_work is what that tick reported. */
	struct bc250_dpm_compute compute;
	unsigned int	compute_work;
	int		compute_set;
	unsigned int	compute_entries;	/* ticks at which the set took over from the graphics one */
	unsigned int	compute_ticks;		/* ticks governed with the compute set */
	unsigned int	floor_ticks;		/* steps in which the runtime floor lifted the request above want */
	unsigned int	warm_holds;		/* steps in which the warm zone refused a raise (0.7.200) */
	unsigned int	raise_ms;		/* since the last step that returned a raise, saturating (0.7.203) */
	unsigned int	ramp_holds;		/* steps in which the thermal ramp cut or held a raise (0.7.203) */
	/* BD-228, the recall of the ramp. recall_valid says that the caller confirmed recall_level: the hardware ran it,
	 * set by a transaction that carried the curve of recall_serial (bc250_dpm_recall_confirm). recall_ms is the time
	 * since the clock last ran at recall_level (saturating), recall_raises counts the steps in which a raise went
	 * back to it past the ramp, and recall_used says that the last step did that. */
	int		recall_valid, recall_used;
	unsigned int	recall_level, recall_ms, recall_serial, recall_raises;
	unsigned int	recall_ramp;		/* with recall_used: the level the ramp alone gave in the last step */
	unsigned int	recall_revokes;		/* recalled raises taken back before the transaction */
	int		subfloor_ok;		/* the thermal cap may use the points under the lab floor (0.7.205) */
	unsigned int	subfloor_refusals;	/* bc250_dpm_subfloor_refused() calls of this start */
	unsigned int	oc_refusals;		/* bc250_dpm_oc_refused() calls of this start */
	/* The idle state (0.7.207). idle_on is the setting of this start, idle the state now. */
	int		idle_on, idle;
	unsigned int	idle_level;		/* the point idle holds; raised to the thermal floor after a refusal */
	unsigned int	idle_hold_ms;		/* the window the GPU must be quiet for */
	unsigned int	idle_busy_permille;	/* the entry window's admitted mean busy share */
	unsigned int	idle_ms;		/* the window so far: the candidate one before entry, the trailing one in idle */
	unsigned int	idle_acc;		/* busy permille x ms over that window, saturating */
	unsigned int	idle_entries, idle_exits, idle_refusals;
	unsigned int	idle_total_ms;		/* time held at the idle point, saturating */
	unsigned int	idle_leave_permille;	/* the slow exit's share (0.7.216.6, BC250_DPM_IDLE_LEAVE_PERMILLE) */
	unsigned int	idle_fast_exits;	/* exits by one tick at BC250_DPM_IDLE_EXIT_PERMILLE (0.7.216.6) */
	unsigned int	idle_slow_exits;	/* exits by the window's work reaching idle_leave_permille (0.7.216.6) */
	/* The soft zone (0.7.213, BD-087). */
	unsigned int	zone_ms;		/* time in the zone since its last step down */
	unsigned int	zone_steps;		/* cap lowerings by the zone */
	unsigned int	zone_ticks;		/* steps spent in the zone */
	int		zone;			/* inside a zone episode: entered at the zone's threshold, left under the
						 * soft-release threshold, so the cap is clamped to the running clock once
						 * per episode and never follows a load lull (0.7.213 review) */
	int		zone_lead_mc;		/* the lead of the last step, 0 without one (the log and the escape print it) */
	int		zone_lead_ok;		/* the ring could measure a slope in the last step (the log prints it): 0
						 * means every soft threshold read the raw sensor, which the zone's own
						 * numbers were not chosen for */
	unsigned int	zone_lead_gaps;		/* steps in which the lead was wanted and unavailable */
	unsigned int	zone_quiet_ms;		/* since the GPU last had work, saturating: the zone acts only under
						 * BC250_DPM_ZONE_QUIET_MS of it. It starts saturated (a governor that has
						 * seen no tick has seen no work) and saturates again on a clamped tick that
						 * brought no work, so no start and no resume gives the zone a window on a
						 * GPU nobody has given work to (0.7.213 safety review, second round) */
	unsigned int	zone_idle_holds;	/* steps in which the zone's threshold was met and the GPU was idle */
	/* The slope ring the lead is measured from: one reading per BC250_DPM_ZONE_SLOPE_SLOT_MS. slope_at_ms and
	 * zone_now_ms are the governor's own millisecond clock and WRAP on purpose - only unsigned differences of them
	 * are ever read, which stay exact across the wrap, so no saturation can turn an age into a zero. A tick whose
	 * dt_ms had to be clamped empties the ring: zone_now_ms then advanced by less than the time that really passed,
	 * so every age in the ring is wrong. A tick that brings no reading skips its slot and keeps the window. */
	int		slope_mc[BC250_DPM_ZONE_SLOPE_SLOTS];
	unsigned int	slope_at_ms[BC250_DPM_ZONE_SLOPE_SLOTS];
	unsigned int	slope_head;		/* the next slot to write, and the oldest one once the ring is full */
	unsigned int	slope_count;		/* slots written, up to BC250_DPM_ZONE_SLOPE_SLOTS */
	unsigned int	slope_push_ms;		/* since the last slot was written */
	unsigned int	zone_now_ms;		/* the governor's millisecond clock, wrapping */
	/* BD-281: the rate rule and the high-clock zone. bc250_dpm_burst_config sets the first four; bc250_dpm_init leaves
	 * both rules off, so a caller that does not configure them keeps the 0.7.216 thermal rules exactly. */
	unsigned int	rate_mc_per_s;		/* the rate threshold, 0: no rate rule */
	unsigned int	rate_from_mc;		/* the lowest raw reading at which the rate rule acts */
	unsigned int	high_mc;		/* the high-clock zone's threshold, 0: no high-clock zone */
	unsigned int	high_level;		/* the zone acts while the cap is above this level */
	unsigned int	rate_ms;		/* since the last rate step, saturating */
	unsigned int	high_ms;		/* since the last high-clock zone step, saturating */
	unsigned int	rate_steps;		/* rate steps of this start */
	unsigned int	rate_levels;		/* cap levels that the rate steps removed */
	unsigned int	high_steps;		/* high-clock zone steps of this start */
	unsigned int	high_holds;		/* steps in which the high-clock zone held a cap release or a clock raise */
	int		rate_last_mc_per_s;	/* the rate of the last step, 0 when the ring could not give one */
	unsigned int	rate_cap_from;		/* the cap before the last rate step (the KMD log line) */
	unsigned int	rate_over_ms;		/* the rate has been at or above the threshold this long, saturating */
	/* The rate ring: one valid reading per tick, the zone ring's clock (zone_now_ms) as its time. A tick whose dt_ms had
	 * to be clamped empties it, for the reason of zone_slope_sample. 320 bytes. */
	int		rate_mc[BC250_DPM_RATE_TICKS];
	unsigned int	rate_at_ms[BC250_DPM_RATE_TICKS];
	unsigned int	rate_head, rate_count;
	/* BD-329, the sustained raise. bc250_dpm_sustain_config sets sustain_hold_ms; bc250_dpm_init leaves it 0 (off), so a
	 * caller that does not configure it keeps the single-tick rule alone. */
	unsigned int	sustain_hold_ms;	/* the window the mean busy share is taken over; 0: off */
	unsigned int	sustain_level;		/* the level the window measures at; a change starts the window again */
	unsigned int	sustain_ms;		/* the window so far, saturating */
	unsigned int	sustain_acc;		/* busy permille x ms over the window, saturating */
	unsigned int	sustain_raises;		/* steps in which the rule chose a raise */
	int		sustain_used;		/* the last step's want came from the rule */
	unsigned int	sustain_refusals;	/* steps in which the hold ran out and the raise would have landed at or
						 * under the lowering threshold, so no raise happened */
	/* BD-329, the ramp's fast lane (bc250_dpm_ramp_fast). No setting: it follows the BD-281 configuration. */
	unsigned int	ramp_fast_raises;	/* steps in which the lane let a raise go past the ramp's one level */
	int		ramp_fast_used;		/* the last step's target came from the lane */
	/* Opt-in software socket-power ceiling state (Issue #48). Inactive (== max_level) when tune.power_cap_w == 0. */
	unsigned int	power_cap_level;
	unsigned int	power_over_ms;
	unsigned int	power_sharp_ms;
	unsigned int	power_release_ms;
	unsigned int	power_steps;
	unsigned int	power_releases;
	int		power_active;
};

void bc250_dpm_init(struct bc250_dpm_governor *g, unsigned int max_level);
/* A checked tune replaces g->tune (the next step uses it); a refused one leaves it as it was. */
enum bc250_dpm_tune_error bc250_dpm_set_tune(struct bc250_dpm_governor *g, const struct bc250_dpm_tune *t);
/* A checked compute set replaces g->compute (the next tick may use it); a refused one leaves the three
 * thresholds as they were, which is the default of bc250_dpm_init. c->on is applied in EITHER case, because
 * one registry key carries the switch and the thresholds and a typo in a threshold must not hold a
 * default-on policy on against an explicit off (BD-127 review). The KMD calls it once per start, from the
 * registry values. */
enum bc250_dpm_tune_error bc250_dpm_set_compute(struct bc250_dpm_governor *g,
						const struct bc250_dpm_compute *c);
/* 1 while the compute set governs: it is on for this start and the last tick reported compute work.
 * It is the condition bc250_dpm_step itself applies, for a caller that has no tick of its own;
 * the KMD reads g->compute_set, which that step wrote, for its log line and the escape's flag. */
int bc250_dpm_compute_on(const struct bc250_dpm_governor *g);
/* One tick. Returns the level to apply; the caller applies it and reports with bc250_dpm_commit()
 * (success) or leaves g->level as it was (failure). Never returns above min(max_level, thermal_cap). */
unsigned int bc250_dpm_step(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in);
void bc250_dpm_commit(struct bc250_dpm_governor *g, unsigned int level);
/* BD-228. confirm: the hardware runs level now, set by a transaction that carried the voltage of the curve with this
 * serial; only this call gives the ramp a level to go back to. forget: no level held before counts (a power
 * transition, a readback that replaced the level, a change of the operating conditions the caller sees). */
void bc250_dpm_recall_confirm(struct bc250_dpm_governor *g, unsigned int level, unsigned int serial);
void bc250_dpm_recall_forget(struct bc250_dpm_governor *g);
/* The operating conditions changed after this tick's step (the joint arm gave the CPU more room): the recall ends,
 * and a target the recall chose falls back to what the ramp alone gave. Returns the level to apply. */
unsigned int bc250_dpm_recall_revoke(struct bc250_dpm_governor *g, unsigned int target);
/* The caller could not put the hardware at a level below BC250_DPM_FLOOR_LEVEL (the SMU refused it, the
 * readback did not match). From here on, for the rest of this start, the thermal cap's lowest level is the
 * lab floor again, and a cap already below it is raised to it. The two sub-floor points are outside the
 * published tables (facts M47), so one refusal is enough: the governor does not try the same point again and
 * again. Unit A's own firmware accepts them (facts M785). */
void bc250_dpm_subfloor_refused(struct bc250_dpm_governor *g);
/* The caller could not put the hardware at an overclock point (a level above BC250_DPM_TOP_LEVEL, admitted only by
 * an overclock tier). The same rule as the sub-floor: for the rest of this start the ceiling stops one level under
 * the refused point, and a thermal cap above it comes down to it. The governor never asks for the refused point
 * again, and the refusal does not count toward the SMU give-up limit. Returns the new ceiling level. A level at or
 * under BC250_DPM_TOP_LEVEL changes nothing. */
unsigned int bc250_dpm_oc_refused(struct bc250_dpm_governor *g, unsigned int level);

/* ---- the sustained raise (BD-329) ------------------------------------------------------------- */

/* The load rule above raises on one tick at or above up_permille (900) and lowers on the average under down_permille
 * (650). Between the two nothing moves the clock. A load whose ticks stay at 800 to 899 permille therefore holds any
 * level, the lab floor included, and each raise needs a tick in which the engine was busy for 23 of its 25 samples.
 *
 * BD-329: in 2 of 3 Quake II RTX timedemo runs that were the first GPU load after a boot, the clock stayed at 1000 to
 * 1300 MHz for the whole 10 s demo (58 and 61 fps), where every other run reached 1800 or 1900 MHz (70 to 72 fps).
 * Three raises in 10 s means few ticks at 900 permille. The first runs after a boot read 67 to 68 C at 2 s, so above
 * 70 C the thermal ramp also cut each raise to one level; the first run that did ramp read 67.5 C, so the temperature
 * alone does not decide it. The BD-329 trace (bc250kmd_cli dpm trace) measures the busy share of such a run; this rule
 * is the fix for the case where that share sits in the band.
 *
 * The rule: the governor takes the mean busy share over a window of sustain_hold_ms at one clock. When a window ends
 * with that mean at or above target_permille, the load asks for raise_level() of the mean, which is at least one
 * level. A change of the clock starts the window again, so the mean is always the load at the clock it would be raised
 * from. A window and not the average avg_permille: a frame loop gives ticks that swing by 100 permille and more around
 * their mean, so the average dips under the target often and a hold on it rarely runs out (the BD-329 plant in
 * dpm_test.c stopped 1500 MHz with a mean of 818 that way). The same tick's limits then apply as for any raise: the
 * ceiling, the thermal cap, the warm zone, the high-clock zone and the thermal ramp. The raise is refused when it would
 * land at or under the lowering threshold (down_permille x the new clock >= the mean x the current clock): a load that
 * scales with the clock then cannot chase the lowering rule, for any tune. With the defaults the lowest landing of a
 * one-level raise is 800 x 1000 / 1100 = 727 permille, above 650. The compute set, when it governs, gives the rule its
 * own target (300 permille), with the same guard. */
/* hold_ms 0 turns the rule off. Any other value must be SUSTAIN_MIN_MS..SUSTAIN_MAX_MS; a refused value turns the rule
 * off and returns 0. Not a run-time operation: the KMD calls it once per governing start with BC250_DPM_SUSTAIN_MS. */
int bc250_dpm_sustain_config(struct bc250_dpm_governor *g, unsigned int hold_ms);

/* ---- the idle state (0.7.207) ----------------------------------------------------------------- */

/* Why an idle setting was refused; the KMD logs it and runs without the idle state. */
enum bc250_dpm_idle_error {
	BC250_DPM_IDLE_OK = 0,
	BC250_DPM_IDLE_CLOCK = 1,	/* DpmIdleMHz is not a table clock below the lab floor */
	BC250_DPM_IDLE_HOLD = 2,	/* DpmIdleHoldMs outside MIN..MAX_HOLD_MS */
	BC250_DPM_IDLE_BUSY = 3,	/* DpmIdleBusyPermille above MAX_BUSY_PERMILLE */
	BC250_DPM_IDLE_LEAVE = 4,	/* DpmIdleLeavePermille outside MIN..MAX_LEAVE_PERMILLE, or not above the entry mean */
	BC250_DPM_IDLE_ERROR_COUNT
};
/* The start's idle setting, after bc250_dpm_init (which leaves the state off, so a caller that does not
 * configure it keeps 0.7.205 behaviour exactly). idle_mhz 0 turns it off and is not an error; any other
 * value must be a clock of the table below BC250_CLOCK_FLOOR_MHZ. A refused setting leaves the state off.
 * Not a run-time operation: the KMD calls it once per start, before the governor thread exists. */
enum bc250_dpm_idle_error bc250_dpm_idle_config(struct bc250_dpm_governor *g, unsigned int idle_mhz,
						unsigned int hold_ms, unsigned int busy_permille);
/* The slow exit's share (DpmIdleLeavePermille, 0.7.216.6), after bc250_dpm_idle_config, which leaves the default in
 * place. MIN..MAX_LEAVE_PERMILLE and strictly above the entry window's admitted mean: a share at or under that mean
 * would leave the state on the very work that entered it. A refused value turns the idle state off, as every refused
 * idle setting does, and the KMD logs it. */
enum bc250_dpm_idle_error bc250_dpm_idle_set_leave(struct bc250_dpm_governor *g, unsigned int leave_permille);
/* The caller could not put the hardware at the idle point (the SMU refused it, the readback did not match).
 * The idle point falls back one step at a time: 500 MHz, then the thermal floor
 * (800 MHz), then off, which is the lab floor. One refusal is enough for each step: the firmware has never
 * been seen below 1000 MHz (facts M47), so the governor does not try the same point every tick. A refusal of a
 * point at or above the thermal floor is the thermal cap's answer as well - the same clock, the same two
 * messages - so it calls bc250_dpm_subfloor_refused() and nothing under the lab floor is asked for again. */
void bc250_dpm_idle_refused(struct bc250_dpm_governor *g);
/* The idle point in force, 0 when the idle state is off for this start (the escape and the log print it). */
unsigned int bc250_dpm_idle_mhz(const struct bc250_dpm_governor *g);
/* The caller took the hardware off the idle point outside a governing tick (a stop, a power transition). It
 * counts as an exit, and the next entry needs a whole quiet window again. The setting itself stays. */
void bc250_dpm_idle_leave(struct bc250_dpm_governor *g);

/* ---- the rate rule and the high-clock zone (BD-281) -------------------------------------------- */

/* Two thermal rules for a load burst at a high clock. They add to the rules above and change none of them: the 87 C hot
 * cap, the 90 C critical rule, the soft zone at 86 C, the soft release and the warm zone keep their thresholds and
 * their timing.
 *
 * Why. In the RotTR scene change of BD-281 (tester.35, DpmMaxMHz 2000, 24 CU, the fan at 100 % from 80 C) the die rose
 * from 2000 MHz at 1 to 2 C a second: run 1 81.5 C -> 85.9 -> 89.25 C in seven seconds, 90.9 C at the peak; run 2
 * 83.9 C -> 86.8 C at 1800 MHz -> 89.75 C 1.5 s later. The hot cap that starts at 87 C takes one level per 500 ms, and
 * the soft zone at 86 C one level per 1500 ms. From 2000 MHz that is too slow. The same scene from 1600 MHz peaked at
 * 87.3 C. So the height of the spike depends on the clock at the start of the burst.
 *
 * The rate rule. From BC250_DPM_RATE_FROM_MC (80 C, raw reading) up, while the GPU has work (zone_may_act), the
 * governor fits the slope of the readings of the last BC250_DPM_RATE_TICKS ticks (about 1 s, a ring of its own). When
 * the slope stays at or above rate_mc_per_s (1.5 C/s) for BC250_DPM_RATE_CONFIRM_MS (500 ms), the cap goes down by
 * BC250_DPM_RATE_LEVELS levels at once, from the lower of the cap and the running clock, but not below the lab floor.
 * Another rate step can follow after BC250_DPM_RATE_STEP_MS while the rise continues. A fit over every tick and not one
 * reading per 250 ms slot is for latency and noise: the 1.75 s fit of eight slots reacted about 1 s after the start of
 * a 3 C/s rise, and 40 readings average white noise to some 0.16 C/s. No fit over 1 s tells a jump of one reading from
 * a rise (a 1 C jump reads 1.5 C/s for an instant), so the confirmation time filters it: on the recorded sessions, with
 * each 1 s sample held as a step, the rule took 1 step in 1041 s at 500 ms and 3 at 250 ms (dpm_test.c,
 * test_burst_traces), and on the BD-281 plant the two give the same peak. The rule does not touch cap_ms, for the
 * reason of finding 7 of the soft zone: the first step of the 87 C backstop must not wait for a rule above it.
 *
 * The high-clock zone. While the cap is above high_level (default 2000 MHz, configurable via DpmThermalHighZoneMHz;
 * originally 1800 MHz in BD-281) and the lead reading (the soft zone's teff) is at or above high_mc (80 C), the cap
 * goes down one level at once and then one level per zone_step_ms, to high_level and not below it. Under high_level
 * the soft zone at 86 C and the other rules are unchanged. The cap goes above high_level again only when the lead
 * reading is under high_mc - BC250_DPM_HIGH_ZONE_HYST_MC (79 C); from that reading up, a raise of the clock above
 * high_level is also refused, so the clock's up side and the cap's up side agree.
 *
 * Both rules are off with the soft zone off (zone_delta_mc 0, DpmThermalZone 0), so the 0.7.212 rules of a bisect stay
 * exact. A throttle that one of the two rules causes reads BC250_DPM_THROTTLE_THERMAL_ZONE; the enum and the escape ABI
 * do not change. */
enum bc250_dpm_burst_error {
	BC250_DPM_BURST_OK = 0,
	BC250_DPM_BURST_RATE = 1,	/* rate_mc_per_s not 0 or MIN..MAX_MC_PER_S: the rate rule runs with its defaults */
	BC250_DPM_BURST_FROM = 2,	/* rate_from_mc outside MIN..MAX_FROM_MC: the rate rule runs with its defaults */
	BC250_DPM_BURST_HIGH = 3,	/* high_mc not 0 or MIN..MAX_MC: the high-clock zone runs with its defaults */
	BC250_DPM_BURST_HIGH_MHZ = 4,	/* high_mhz not a grid clock from the lab floor up: the zone runs with its defaults */
	BC250_DPM_BURST_ERROR_COUNT
};
/* The start's settings, after bc250_dpm_init. 0 for rate_mc_per_s or high_mc turns that rule off. A refused value
 * does not turn a rule off: that rule runs with the defaults of bc250_board_envelope.h, and the return value names the
 * first refusal. These are safety rules, so only an explicit 0 removes one. Not a run-time operation: the KMD calls it
 * once per start, before the governor thread exists. */
enum bc250_dpm_burst_error bc250_dpm_burst_config(struct bc250_dpm_governor *g, unsigned int rate_mc_per_s,
						  unsigned int rate_from_mc, unsigned int high_mc, unsigned int high_mhz);
/* The fitted rate in mC/s of the rate ring (the last BC250_DPM_RATE_TICKS readings), for the host test and the log;
 * *available is 0 when the ring cannot give one (not full, a span or an age past BC250_DPM_RATE_MAX_SPAN_MS). */
int bc250_dpm_rate_mc_per_s(const struct bc250_dpm_governor *g, int *available);

/* ---- the ramp's fast lane (BD-329) ------------------------------------------------------------ */

/* The thermal ramp (0.7.203) cuts every raise from 70 C to one level per ramp interval: 1.5 s at 73 C, 2.3 s at 77 C.
 * It was the only rule against a fast rise when it came: the session 367 jump to 2000 MHz at 75.7 C gave the hot spot
 * some 12 C in 5 s, and no rule of that KMD looked at anything but the reading of the tick. BD-281 added two rules
 * that do look at the rise: the rate rule (from 80 C raw, 1.5 C/s for 500 ms takes three levels off the cap) and the
 * high-clock zone (originally 1800 MHz in BD-281, now 2000 MHz by default: from a lead reading of 80 C the cap steps
 * down toward high_level, and from 79 C no clock or cap rises above high_level; BC250_DPM_RAMP_FAST_TOP_MHZ remains
 * 1800 MHz). With both on, the ramp under 80 C guards against what those rules now catch, and it costs a game
 * that starts warm the whole climb: BD-329, rc3, Quake II RTX from 73.2 C at 1100 MHz with every tick at 900 permille
 * or more took 9.5 s to 1700 MHz, one level per 1.5-2 s, for 56 fps against 70.7 fps from a 64 C start.
 *
 * The lane: while both BD-281 rules are on, the raw reading is under the lower of BC250_DPM_RAMP_FAST_MAX_MC (78 C)
 * and rate_from_mc, and the lead reading is under the high-clock zone's band, a raise from under the lane's top goes to
 * what the load asks for, up to that top, with no ramp interval. The top is the lower of high_level and
 * BC250_DPM_RAMP_FAST_TOP_MHZ (1800 MHz, the clock the analysis below measured): a DpmThermalHighZoneMHz above 1800
 * moves the zone and not the lane. A raise from the top up keeps the ramp. Every other
 * limit of the tick stays first: the ceiling, the thermal cap, the warm zone and the high-clock band. With either
 * BD-281 rule off (DpmThermalRate 0, DpmThermalHighZoneMc 0, DpmThermalZone 0) the lane is off and the ramp is exactly
 * 0.7.203's.
 *
 * The tradeoff: a jump under 78 C is not seen in the reading before it is done. The bound is that the jump stops at
 * 1800 MHz at most, not at 2000 MHz, that it starts 2 C under the readings from which the rate rule and the high-clock zone
 * act on its rise, and the closed-loop result: on the session 367 plant of dpm_test.c (16 C fast rise at full power,
 * steady state 86 C at 1400 MHz) a lane start peaks at most 1.2 C above the same start with the ramp, and no start
 * from 50 to 83 C puts the hot spot at 87 C or stops the lab runner (test_burst_regression). A lane up to 80 C gave
 * 86.4 C from 78-79 C, which is why the top is 78 C. The lab decides the real board. */

/* ---- the operator's V/F curve and its trial (0.7.210) ---------------------------------------- */

/* The curve the governor's levels are applied with, and the trial that lets an operator try one without putting
 * it on disk. Pure policy: the caller (driver/kmd/dpm.c) owns the lock, the time source, the registry and the
 * one SMU transaction. docs/design/tuner.md and ADR 0020 are the design; the host test drives this struct
 * directly, so the whole lifecycle is tested with no kernel in the loop.
 *
 * Three curves live here:
 *   stored     what the registry holds, and what every revert goes back to. The start reads it.
 *   active     what the governor applies now. Equal to stored outside a trial.
 *   candidate  the curve under trial.
 *
 * A SET stores a candidate, makes it active, starts the window and raises apply. The caller re-applies the
 * current level once at its next tick, which is the only way a curve reaches the hardware. A KEEP inside the
 * window makes the candidate the stored curve and tells the caller to persist it. A CANCEL, the deadline, a
 * stop or a power transition put the stored curve back and raise apply again. Nothing here writes to disk, so a
 * killed tool, a hung tool, a lost remote session and a bugcheck all end at the stored curve. */
/* A KEEP needs a candidate that has run: this much of the window must have passed, and the governor must have
 * applied the candidate's own serial (0.7.211). SET and KEEP inside one governor tick stored a curve that never
 * reached the hardware, and a SET whose apply the clock gate refused as too hot stored the candidate all the
 * same. Four governor ticks, which is the shortest window in which a level is re-applied and read back. */
/* The serial names one trial. Every start of a trial, and every end that puts another curve in the hardware,
 * moves it: a SET, a revert, a cancel and a reset. A trial that a KEEP kept holds its serial, because the kept
 * candidate stays in the hardware and nothing is on trial after it. A second KEEP of that serial is refused
 * before the comparison, because no trial runs. The serial never becomes 0 again, because 0 is the state of a
 * start that has had no trial, and a caller sends 0 to say that it names no trial at all. So a KEEP can say
 * which trial it means, and a second writer cannot make the driver store a candidate that nobody confirmed. */

struct bc250_dpm_curve_state {
	struct bc250_clock_curve stored, active, candidate;
	int		trial;			/* a candidate is on trial */
	int		keeping;		/* a KEEP is on its way to the disk: the window cannot end by itself */
	unsigned int	trial_ms, elapsed_ms;	/* the window, and how much of it has passed */
	unsigned int	serial;			/* one more for every change of the trial; never 0 while one runs */
	unsigned int	applied;		/* the serial the governor has applied */
	unsigned int	sets, keeps, cancels, reverts;
	int		apply;			/* the caller must re-apply the current level once */
};

/* The start's curve: stored and active both become *stored (the default line when it is 0). */
void bc250_dpm_curve_init(struct bc250_dpm_curve_state *s, const struct bc250_clock_curve *stored);
/* A checked candidate becomes active and starts a window of trial_ms (clamped to MIN..MAX_MS); a refused one
 * changes nothing. *level (optional) names the level a refusal broke. A second SET replaces the first candidate
 * and restarts the window; the revert target stays the stored curve, never the first candidate.
 * wide_uv is the opt-in wide undervolt of bc250_clock_curve_check_ex. */
enum bc250_clock_curve_error bc250_dpm_curve_set_ex(struct bc250_dpm_curve_state *s, const struct bc250_clock_curve *c,
						    unsigned int trial_ms, int wide_uv, unsigned int *level);
/* 1 when the candidate may be kept: the caller stores it, puts what the next start will find into s->stored and calls
 * bc250_dpm_curve_kept. The window does not end in between. 0 when no trial runs, and -1 when one runs but the governor
 * has not carried it for BC250_DPM_CURVE_KEEP_MIN_MS yet, which is a different answer for the caller to show
 * (BC250_CLOCK_CURVE_UNTRIED).
 * asked is the serial of the trial that the caller shows a person, or 0 when it names none (an older tool). A serial
 * that is not 0 and not the serial of the trial that runs now gives BC250_DPM_CURVE_KEEP_OTHER and changes nothing:
 * another writer, or a step of a guided search, replaced the trial between the read and this request. */
#define BC250_DPM_CURVE_KEEP_OTHER (-2)
int bc250_dpm_curve_keep(struct bc250_dpm_curve_state *s, unsigned int asked);
/* The end of a KEEP. on_disk: the trial is over and the stored curve is in force. Otherwise the trial goes on, and a
 * window that ran out during the store ends at the next tick. A trial that ended during the store stays ended, with the
 * stored curve of now in force. */
void bc250_dpm_curve_kept(struct bc250_dpm_curve_state *s, int on_disk);
/* 1 when a trial was ended and the stored curve put back (apply raised). 0 when none ran. */
int bc250_dpm_curve_cancel(struct bc250_dpm_curve_state *s);
/* The table's own line becomes active, any trial ends. 1 when something changed. The caller takes the stored curve off
 * the disk and puts what the next start will find into s->stored, as after a KEEP. */
int bc250_dpm_curve_reset(struct bc250_dpm_curve_state *s);
/* One tick's worth of the window. 1 when the deadline passed and the stored curve was put back. */
int bc250_dpm_curve_tick(struct bc250_dpm_curve_state *s, unsigned int dt_ms);
/* 1 once after every change of the active curve: the caller re-applies the current level through its checked
 * transaction. Clears the flag; it does NOT record the serial as applied, because at that point the apply has
 * not happened yet - bc250_dpm_curve_applied() records it once the transaction went through (0.7.211). */
int bc250_dpm_curve_take(struct bc250_dpm_curve_state *s);
/* The serial the caller has just applied to the hardware, after a transaction that went through. Ignored when a
 * newer SET arrived in the meantime, so a candidate nobody applied can never count as applied. */
void bc250_dpm_curve_applied(struct bc250_dpm_curve_state *s, unsigned int serial);
/* The active curve's voltage and VID at a level of the whole table (below BC250_CURVE_FIRST_LEVEL: the table's
 * own, where no curve may act). Every reader of the voltage column goes through these two. */
unsigned int bc250_dpm_curve_level_mv(const struct bc250_dpm_curve_state *s, unsigned int level);
unsigned int bc250_dpm_curve_level_vid(const struct bc250_dpm_curve_state *s, unsigned int level);
/* What is left of the window, 0 outside a trial. */
unsigned int bc250_dpm_curve_remaining_ms(const struct bc250_dpm_curve_state *s);

/* ---- the session marker ---------------------------------------------------------------------- */

/* DpmSession is written (and flushed) when the governor first goes above the floor (a thermal-only level
 * under it counts as "not above the floor": it is no risk to carry into the next start), and taken out after
 * SESSION_CLEAR_MS at the floor, at a clean stop, or at the start of a system power transition (BD-275). A start
 * that finds it knows the previous one ended above the floor without a stop: a bugcheck, a hang, a power cut at a
 * high clock. */
enum bc250_dpm_session_action { BC250_DPM_SESSION_NONE = 0, BC250_DPM_SESSION_SET = 1, BC250_DPM_SESSION_CLEAR = 2 };
struct bc250_dpm_session {
	int		marked;			/* DpmSession has a use: the caller sets and clears it after a durable write */
	unsigned int	floor_ms;
};
/* Call with the level about to be applied (SET must be durable before it) and after each tick. */
enum bc250_dpm_session_action bc250_dpm_session_step(struct bc250_dpm_session *s, unsigned int level,
						     unsigned int dt_ms);
/* A stop or the start of a system power transition ends the start clean when it is not above the floor, the same
 * reading as the step's own clear: 1 tells the caller to take the use out of the marker (BD-275). */
int bc250_dpm_session_ends_clean(const struct bc250_dpm_session *s, unsigned int level);
/* From the start of a system power transition until S0 the governor holds the floor, so a start that ended clean is
 * not marked again on the way down (BD-275). A target at or under the floor (the idle point, a thermal-only point)
 * stays as it is. */
unsigned int bc250_dpm_system_down_target(unsigned int target, int system_down);

/* ---- the joint power arm (C62, 0.7.216.7) ------------------------------------------------------ */

/* The GPU clock governor above, the CPU surface (bc250_cpu.h) and the fan control each run their own loop, and none
 * of them knows what the others cost in heat. In a GPU-bound game the package's heat is shared: the CPU's part of it
 * takes clock from the GPU through the thermal cap and the soft zone, while the CPU itself waits for the GPU. The
 * joint arm closes that loop in one direction only. When the GPU is the bottleneck AND its clock is held by heat, it
 * lowers the CPU's maximum boost clock (queue 3 BC250_CPU_MSG_SET_MAX_MHZ, the one CPU control that is a pure
 * lowering) one step at a time; the GPU gets the headroom back through the governor's own soft release, whose rules
 * stay exactly as they are. When the GPU is no longer the bottleneck, or the heat is gone, the CPU limit comes back.
 *
 * Pure policy, like the rest of this file: the KMD (driver/kmd/dpm.c) feeds one tick of the governor's own state and
 * the CPU surface's readiness, and publishes the cap it returns; driver/kmd/cpu.c owns every mailbox message. The
 * arm never names a GPU clock, never touches a thermal rule and never sends anything itself.
 *
 *   bound      the governor's busy average at or above BOUND_PERMILLE: the GPU is the bottleneck
 *   free       the average under FREE_PERMILLE: it is not
 *   heat       the governor's clock is held by a thermal rule: an 87 C episode, the soft zone, a throttle that names a
 *              thermal rule (soft, hard, warm, zone), or a lowered thermal cap with the reading still at or above the
 *              soft-release threshold. A lowered cap under that threshold is the soft release at work, and the arm
 *              waits for it instead of capping the CPU further.
 *   cool       a valid reading under BC250_DPM_HOT_MC - COOL_DELTA_MC, the thermal cap released, no episode, no zone
 *   blind      no temperature reading this tick: the arm holds whatever it has (the governor itself goes to the floor)
 *
 * The states, by enum bc250_joint_reason:
 *   no cap     bound and heat for ENGAGE_MS -> the first cap, base - STEP_MHZ (never under MIN_MHZ);
 *              dips into the hysteresis band (FREE_PERMILLE..BOUND_PERMILLE - 1) while still hot or
 *              power-constrained decay bound_ms by dt instead of resetting it, while free or cleared heat resets it
 *   capped     bound and heat for another STEP_MS -> one step lower, down to MIN_MHZ (same hysteresis decay on step_ms)
 *              free for FREE_MS -> released at once, the whole cap
 *              cool for COOL_MS -> one step higher; reaching base is the release
 *   any        the CPU surface not ready (CpuTune 0, queue 3 not proven, a trial, a search, an owed revert, a fault),
 *              or a base that leaves no room under it -> no cap, every timer cleared
 * The cap never goes above base, and a base that falls to the cap or below releases it. */
#define BC250_DPM_JOINT_GOVERNOR	1u	/* DpmJointGovernor absent: the joint arm is on in governing starts */
#define BC250_JOINT_BOUND_PERMILLE	700u	/* active GPU load held by heat: above DOWN_PERMILLE (650), catches 800 MHz CPU-heat lock-in */
#define BC250_JOINT_FREE_PERMILLE	450u	/* 250-permille hysteresis band under BOUND_PERMILLE: a menu or loading screen */
#define BC250_JOINT_ENGAGE_MS		2000u	/* bound and hot this long before the first CPU message */
#define BC250_JOINT_FREE_MS		2000u
#define BC250_JOINT_STEP_MS		4000u	/* one CPU step per this, at most: the package's heat answers in seconds */
#define BC250_JOINT_COOL_MS		8000u	/* a step back up waits twice as long as a step down */
#define BC250_JOINT_STEP_MHZ		200u
#define BC250_JOINT_MIN_MHZ		2800u	/* BC250_CPU_MIN_MHZ; driver/kmd/cpu.c asserts that they are equal */
#define BC250_JOINT_COOL_DELTA_MC	6000	/* 81 C: two degrees under the default soft-release threshold of 83 C */

enum bc250_joint_reason {
	BC250_JOINT_OFF = 0,		/* the arm is off for this start (DpmJointGovernor 0) */
	BC250_JOINT_NO_CPU = 1,		/* the CPU surface cannot take a cap now */
	BC250_JOINT_NO_ROOM = 2,	/* the CPU's base clock is at MIN_MHZ already: nothing to lower */
	BC250_JOINT_FREE = 3,		/* the GPU is not bound, or not held by heat: no cap */
	BC250_JOINT_WAIT = 4,		/* bound and hot, ENGAGE_MS not yet over */
	BC250_JOINT_CAPPING = 5,	/* this tick lowered the cap */
	BC250_JOINT_HOLD = 6,		/* capped, waiting (for a step, for the cool time, at MIN_MHZ) */
	BC250_JOINT_RAISING = 7,	/* this tick raised the cap one step */
	BC250_JOINT_BLIND = 8,		/* no temperature reading: everything held */
	BC250_JOINT_REASON_COUNT
};

struct bc250_joint_input {
	unsigned int	busy_permille;		/* the governor's busy average (bc250_dpm_governor.avg_permille) */
	int		heat, cool, blind;
	int		cpu_ready;		/* the CPU surface can take a cap now (driver/kmd/cpu.c) */
	unsigned int	base_mhz;		/* the CPU's limit without the arm: the operator's, or the recorded baseline */
	unsigned int	dt_ms;
	int		power_constrained;	/* 1 when the software socket-power ceiling is holding the GPU clock */
};

/* BD-228: the joint arm gave the CPU more room between these two caps (0 is no cap): a release, or a step up. */
int bc250_joint_relaxed(unsigned int before_mhz, unsigned int after_mhz);

struct bc250_joint {
	unsigned int	cap_mhz;		/* the CPU limit the arm asks for, 0 for none */
	unsigned int	reason;			/* enum bc250_joint_reason of the last step */
	unsigned int	bound_ms, free_ms, step_ms, cool_ms;
	unsigned int	engages, steps_down, steps_up, releases;
};

void bc250_joint_init(struct bc250_joint *j);
/* The tick's heat, cool, blind and busy average out of the governor right after bc250_dpm_step(), and the tick's
 * input. The caller adds cpu_ready and base_mhz. */
void bc250_joint_read(const struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
		      struct bc250_joint_input *out);
/* One tick. Returns the CPU limit to ask for, 0 for none; j->reason says why. */
unsigned int bc250_joint_step(struct bc250_joint *j, const struct bc250_joint_input *in);
/* The cap is gone outside a tick (a stop, a power transition, the governor gave up): no cap, timers cleared, and a
 * cap that was in force counts as a release. */
void bc250_joint_reset(struct bc250_joint *j);

#endif
