/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * BC-250 DPM policy (include/bc250_dpm.h, docs/design/dpm.md). Pure: no locks, no time source, no
 * registry, no SMU. The miniport (driver/kmd/dpm.c) samples, persists and executes.
 *
 * The governor is the classic utilisation governor, not an import: the demand of a tick is
 * busy x clock, and a raise picks the lowest level at which that demand would fill TARGET of the
 * time. Raises happen at once, lowerings one step at a time after DOWN_HOLD_MS below DOWN on the
 * average, so a step down never lands at or above UP (the invariant at bc250_dpm_tune_check; the
 * defaults: 651 x 1.05 = 683.55 <= 900) and the two cannot chase each other. The thermal cap sits on
 * top and wins over everything, the lab floor included: since 0.7.205 it alone may go under it, to 950..800 MHz
 * at the floor's own 820 mV. Since 0.7.207 the idle state goes lower
 * still, to 500 MHz, entered after a quiet window and held, since 0.7.216.6, while its own work fits it (a desktop
 * frame no longer leaves it). Since 0.7.213 the cap starts stepping in the soft
 * zone, 86 C, with the reading extrapolated 15 s along its own slope, and the clock stops rising at 83 C
 * (bc250_dpm_warm_mc); the 87 C hot cap and the 90 C critical rule stay behind both as backstops on the raw reading.
 * From the warm threshold up no raise happens at all, and from RAMP_KNEE_MC
 * (70 C) a raise goes one level per ramp interval (0.7.203), except in the fast lane of BD-329 (under 78 C with both
 * BD-281 rules on, up to the high-clock zone's level). The thresholds and a runtime floor can change at run
 * time (struct bc250_dpm_tune, 0.7.185); the runtime floor lifts only what the load asks for, below
 * every limit. Since BD-127 the three load thresholds have a second set, the compute set, in force while a
 * compute context has work: a compute client waits on the CPU between dispatches, so its busy share measures
 * the split and not the headroom, and the graphics thresholds held the lab floor through a whole LLM run that
 * ran 31 % faster at 2000 MHz. Kto wysoko lata, ten nisko upada - who flies high falls low; here it is the clock, on purpose.
 */
#include <string.h>
#include "bc250_dpm.h"
#include "bc250_oc.h"

int bc250_dpm_level_of(unsigned int mhz)
{
	if (mhz < BC250_CLOCK_MIN_MHZ || mhz > BC250_CLOCK_OC_CEILING_MHZ ||
	    (mhz - BC250_CLOCK_MIN_MHZ) % BC250_CLOCK_STEP_MHZ)
		return -1;
	return (int)((mhz - BC250_CLOCK_MIN_MHZ) / BC250_CLOCK_STEP_MHZ);
}

/* Saturating sum, for the millisecond and permille-millisecond counters. */
static unsigned int add_ms(unsigned int a, unsigned int b)
{
	return a > BC250_DPM_CAP_MS_MAX - b ? BC250_DPM_CAP_MS_MAX : a + b;
}

/* The highest level the load's arithmetic may name for a start whose ceiling is max_level: the qualified table's top,
 * or the ceiling itself when an overclock tier put it above that. With no tier this is BC250_DPM_TOP_LEVEL for every
 * start, which is the arithmetic of every release before the tiers; the ceiling then clamps it as it always did. */
static unsigned int load_top(unsigned int max_level)
{
	if (max_level <= BC250_DPM_TOP_LEVEL) return BC250_DPM_TOP_LEVEL;
	return max_level > BC250_DPM_OC_TOP_LEVEL ? BC250_DPM_OC_TOP_LEVEL : max_level;
}

/* The lowest level at or above a clock, over the table up to top (the points under the lab floor included). */
static unsigned int ceil_level(unsigned int mhz, unsigned int top)
{
	unsigned int level;
	if (mhz <= BC250_CLOCK_MIN_MHZ) return BC250_DPM_IDLE_LEVEL;
	level = (mhz - BC250_CLOCK_MIN_MHZ + BC250_CLOCK_STEP_MHZ - 1u) / BC250_CLOCK_STEP_MHZ;
	return level > top ? top : level;
}

/* The lowest level the thermal cap may use now: the thermal floor, or the lab floor once a sub-floor
 * transition has been refused for this start. */
static unsigned int thermal_floor(const struct bc250_dpm_governor *g)
{
	return g->subfloor_ok ? BC250_DPM_THERMAL_FLOOR_LEVEL : BC250_DPM_FLOOR_LEVEL;
}

/* The clock a load could be running at now: the running clock, never from under the cap's own bottom
 * (0.7.207). The idle point is not a load level, and a step measured from it would hold a loaded GPU at
 * 500 MHz until the release below 82 C, a point nothing has measured under load. With the clock at or
 * above the thermal floor this is the running clock itself, exactly as in 0.7.205. The rules that step the
 * thermal cap down by a level measure from here. The socket power cap does not: its bottom is always the lab
 * floor (gov_power_over_step). */
static unsigned int load_base(const struct bc250_dpm_governor *g, unsigned int cur)
{
	return cur > thermal_floor(g) ? cur : thermal_floor(g);
}

/* Where a raise from cur goes: the lowest level at which the tick's work (busy x clock) would fill target
 * permille, at least one level up, and never below the lab floor (the load's own lowest level).
 * bc250_dpm_step and invariant 2 of bc250_dpm_tune_check share it. top is load_top() of the start's ceiling. */
static unsigned int raise_level(unsigned int cur, unsigned int busy, unsigned int target_permille, unsigned int top)
{
	unsigned int want = ceil_level(bc250_dpm_level_mhz(cur) * busy / target_permille, top);
	if (want <= cur && cur < top) want = cur + 1u;
	return want < BC250_DPM_FLOOR_LEVEL ? BC250_DPM_FLOOR_LEVEL : want;
}

unsigned int bc250_dpm_ramp_interval_ms(int temperature_mc)
{
	if (temperature_mc < BC250_DPM_RAMP_KNEE_MC) return 0u;
	if (temperature_mc >= BC250_DPM_WARM_MC) return BC250_DPM_RAMP_MAX_MS;
	return BC250_DPM_RAMP_MIN_MS + (unsigned int)((unsigned long long)(BC250_DPM_RAMP_MAX_MS - BC250_DPM_RAMP_MIN_MS) *
		(unsigned int)(temperature_mc - BC250_DPM_RAMP_KNEE_MC) / (unsigned int)(BC250_DPM_WARM_MC - BC250_DPM_RAMP_KNEE_MC));
}

unsigned int bc250_dpm_busy_permille(unsigned int samples, unsigned int active, unsigned int submit_permille,
				     enum bc250_dpm_busy_source *source)
{
	if (samples < BC250_DPM_HW_MIN_SAMPLES) {
		*source = BC250_DPM_BUSY_SUBMIT;
		return submit_permille > 1000u ? 1000u : submit_permille;
	}
	*source = BC250_DPM_BUSY_GRBM;
	if (active > samples) active = samples;
	return (unsigned int)(((unsigned long long)active * 1000u + samples / 2u) / samples);
}

void bc250_dpm_decide(const struct bc250_dpm_request *r, struct bc250_dpm_decision *d)
{
	struct bc250_oc_envelope oc;
	unsigned int max;
	struct end_marker_facts facts;

	memset(d, 0, sizeof(*d));
	d->requested = r->mode_present ? r->mode : BC250_DPM_DEFAULT_MODE;
	d->mode = BC250_DPM_MODE_FIXED;
	d->max_mhz = BC250_CLOCK_FLOOR_MHZ;
	d->max_level = BC250_DPM_FLOOR_LEVEL;
	/* The record of an earlier fallback stays as it is, unless this start closes DPM or opens it again. */
	d->closed_reason = r->closed_present ? r->closed : 0u;
	/* Without the owner nothing below runs, so nothing is persisted either. */
	if (!r->smu_online) {
		d->reason = BC250_DPM_REASON_NO_SMU;
		return;
	}
	if (d->requested == BC250_DPM_MODE_FIXED) {
		/* A fixed start never leaves the floor: both marks describe a request no longer made. The record
		 * of a fallback is not a mark of a request. It describes who wrote this 0, so it stays: the
		 * installer reads it one boot later and offers the repair (BD-069). */
		d->reason = BC250_DPM_REASON_NOT_REQUESTED;
		d->clear_pending = r->pending_present;
		d->marker.remove = r->session_present;
		return;
	}
	/* DpmMode is not the fixed mode any more, so somebody wrote over the fallback: the record goes, the way
	 * interop_policy.c clears InteropClosedReason when a switch is open again. */
	d->clear_closed = r->closed_present;
	d->closed_reason = 0u;
	if (d->requested == BC250_DPM_MODE_PASSIVE) {
		/* Passive telemetry-only mode: never touch GPU clock/voltage; clear stale software-governor marks. */
		d->mode = BC250_DPM_MODE_PASSIVE;
		d->max_mhz = 0u;
		d->max_level = BC250_DPM_FLOOR_LEVEL;
		d->reason = BC250_DPM_REASON_NONE;
		d->clear_pending = r->pending_present;
		d->marker.remove = r->session_present;
		return;
	}
	if (d->requested != BC250_DPM_MODE_DPM) {
		/* Kept as written: the typo is the user's to fix, the marks stay for the next try. */
		d->reason = BC250_DPM_REASON_INVALID_SETTING;
		return;
	}
	max = r->max_present ? r->max_mhz : BC250_DPM_DEFAULT_MAX_MHZ;
	if (max < BC250_CLOCK_FLOOR_MHZ || max > BC250_CLOCK_OC_CEILING_MHZ) {
		d->reason = BC250_DPM_REASON_INVALID_SETTING;
		return;
	}
	max -= (max - BC250_CLOCK_FLOOR_MHZ) % BC250_CLOCK_STEP_MHZ;
	/* The overclock tier (include/bc250_oc.h) sets the highest ceiling. A stored ceiling above it, inside the
	 * overclock range, is a choice made under a tier that this start does not run: DPM stays on at the tier's own
	 * ceiling, and the stored value is not touched. Above the overclock range it stays INVALID_SETTING, as above. */
	(void)bc250_oc_envelope_of(r->tier, &oc);
	if (max > oc.gpu_max_mhz) {
		max = oc.gpu_max_mhz;
		d->clamped = 1;
	}
	d->encoded = bc250_dpm_encode(max);
	if (r->pending_present) {
		/* Whatever happened to the start that set it, DPM is not tried twice unasked. */
		d->reason = BC250_DPM_REASON_UNCONFIRMED;
		d->force_fixed = 1;
		d->clear_closed = 0;
		d->closed_reason = d->reason;		/* the driver wrote this 0: DpmClosedReason records it */
		return;
	}
	facts.present = r->session_present;
	facts.value = r->session;
	facts.this_boot = 0;
	facts.boot_confirmed = r->boot_confirmed;
	facts.starts_confirmed = r->starts_confirmed;
	facts.against = r->own_curve;
	end_marker_start(&facts, &d->marker);
	if (d->marker.close) {
		d->reason = BC250_DPM_REASON_UNCLEAN;
		d->force_fixed = 1;
		d->clear_closed = 0;
		d->closed_reason = d->reason;
		return;
	}
	d->mode = BC250_DPM_MODE_DPM;
	d->max_mhz = max;
	d->max_level = (unsigned int)bc250_dpm_level_of(max);
	d->reason = d->marker.unclean ? BC250_DPM_REASON_KEPT : BC250_DPM_REASON_NONE;
	if (r->confirmed_present && r->confirmed == d->encoded) d->confirmed = 1;
	else d->mark_pending = 1;
}

void bc250_dpm_tune_default(struct bc250_dpm_tune *t)
{
	t->up_permille = BC250_DPM_UP_PERMILLE;
	t->target_permille = BC250_DPM_TARGET_PERMILLE;
	t->down_permille = BC250_DPM_DOWN_PERMILLE;
	t->down_hold_ms = BC250_DPM_DOWN_HOLD_MS;
	t->floor_level = BC250_DPM_FLOOR_LEVEL;
	t->hot_step_ms = BC250_DPM_HOT_STEP_MS;
	t->soft_delta_mc = BC250_DPM_SOFT_DELTA_MC;
	t->soft_step_ms = BC250_DPM_SOFT_STEP_MS;
	t->zone_delta_mc = BC250_DPM_ZONE_DELTA_MC;
	t->zone_step_ms = BC250_DPM_ZONE_STEP_MS;
	t->zone_lead_ms = BC250_DPM_ZONE_LEAD_MS;
	t->power_cap_w = BC250_DPM_POWER_CAP_DEFAULT_W;
}

void bc250_dpm_tune_zone_off(struct bc250_dpm_tune *t)
{
	/* The zone, the lead and the soft release together: with the zone off the only rule that reads the temperature is
	 * the hot cap at HOT_MC, which is 0.7.212 exactly. zone_step_ms keeps a value inside its range, because
	 * bc250_dpm_tune_check checks it even while the zone is off, so turning the zone back on is one field. */
	t->zone_delta_mc = 0u;
	t->zone_step_ms = BC250_DPM_ZONE_STEP_MS;
	t->zone_lead_ms = 0u;
	t->soft_delta_mc = 0u;
}

int bc250_dpm_zone_mc(const struct bc250_dpm_tune *t)
{
	return t->zone_delta_mc ? (int)BC250_DPM_HOT_MC - (int)t->zone_delta_mc : 0;
}

int bc250_dpm_warm_mc(const struct bc250_dpm_tune *t)
{
	/* With the zone on, the clock stops rising exactly where the cap's up side is: the soft-release threshold. The two
	 * must not disagree, or a released cap would be followed by a clock the zone is about to take back one tick later.
	 * bc250_dpm_tune_check refuses a zone without a soft release, so the second test is the "zone off" case alone. */
	if (t->zone_delta_mc && t->soft_delta_mc) return (int)BC250_DPM_HOT_MC - (int)t->soft_delta_mc;
	return BC250_DPM_WARM_MC;
}

enum bc250_dpm_tune_error bc250_dpm_tune_check(const struct bc250_dpm_tune *t, unsigned int max_level)
{
	unsigned int level, top = load_top(max_level);

	if (t->up_permille < BC250_DPM_TUNE_MIN_PERMILLE || t->up_permille > BC250_DPM_TUNE_MAX_PERMILLE ||
	    t->target_permille < BC250_DPM_TUNE_MIN_PERMILLE || t->target_permille > BC250_DPM_TUNE_MAX_PERMILLE ||
	    t->down_permille < BC250_DPM_TUNE_MIN_PERMILLE || t->down_permille > BC250_DPM_TUNE_MAX_PERMILLE)
		return BC250_DPM_TUNE_RANGE;
	if (!(t->down_permille < t->target_permille && t->target_permille < t->up_permille))
		return BC250_DPM_TUNE_ORDER;
	/* Invariant 1, every adjacent pair of the load's levels (the lab floor up; the two thermal-only points
	 * below it are never a load decision), not only the bottom one: the inequality is the contract, the
	 * table's shape (where the ratio peaks) is not. Under an overclock tier the pairs go up to its ceiling. */
	for (level = BC250_DPM_FLOOR_LEVEL + 1u; level <= top; level++)
		if ((t->down_permille + 1u) * bc250_dpm_level_mhz(level) > t->up_permille * bc250_dpm_level_mhz(level - 1u))
			return BC250_DPM_TUNE_LOWERING;
	/* Invariant 2, with bc250_dpm_step's own arithmetic. At most 26 x 901 cases; run only when a tune changes. */
	for (level = BC250_DPM_FLOOR_LEVEL; level < top; level++) {
		unsigned int busy, mhz = bc250_dpm_level_mhz(level);
		for (busy = t->up_permille; busy <= 1000u; busy++) {
			unsigned int next = raise_level(level, busy, t->target_permille, top);
			if (t->down_permille * bc250_dpm_level_mhz(next) > busy * mhz) return BC250_DPM_TUNE_RAISE;
		}
	}
	if (t->down_hold_ms < BC250_DPM_TUNE_MIN_HOLD_MS || t->down_hold_ms > BC250_DPM_TUNE_MAX_HOLD_MS)
		return BC250_DPM_TUNE_HOLD;
	/* The runtime floor stays between the lab floor and the start's ceiling: the thermal-only points below
	 * BC250_DPM_FLOOR_LEVEL are the cap's, and the load never lands there (0.7.205). */
	if (t->floor_level < BC250_DPM_FLOOR_LEVEL || t->floor_level > max_level ||
	    t->floor_level > top)
		return BC250_DPM_TUNE_FLOOR;
	if (t->hot_step_ms < BC250_DPM_TUNE_MIN_HOT_STEP_MS || t->hot_step_ms > BC250_DPM_TUNE_MAX_HOT_STEP_MS ||
	    (t->soft_delta_mc != 0u &&
	     (t->soft_delta_mc < BC250_DPM_TUNE_MIN_SOFT_DELTA_MC || t->soft_delta_mc > BC250_DPM_TUNE_MAX_SOFT_DELTA_MC)) ||
	    t->soft_step_ms < BC250_DPM_TUNE_MIN_SOFT_STEP_MS || t->soft_step_ms > BC250_DPM_TUNE_MAX_SOFT_STEP_MS)
		return BC250_DPM_TUNE_THERMAL;
	/* The soft zone (0.7.213) last, so that an older caller's refusal keeps its old error number. The deadband is the
	 * point of the third test: the zone steps the cap down from HOT_MC - zone_delta_mc and the soft release raises it
	 * below HOT_MC - soft_delta_mc, so with no half degree between them one reading would ask for both. A zone with the
	 * soft release off is refused by the same inequality (soft_delta_mc 0), and that is deliberate: the cap would then
	 * have a way down at 86 C and no way back up until 82 C. */
	if (t->zone_step_ms < BC250_DPM_TUNE_MIN_ZONE_STEP_MS || t->zone_step_ms > BC250_DPM_TUNE_MAX_ZONE_STEP_MS ||
	    t->zone_lead_ms > BC250_DPM_TUNE_MAX_ZONE_LEAD_MS ||
	    (t->zone_delta_mc != 0u &&
	     (t->zone_delta_mc < BC250_DPM_TUNE_MIN_ZONE_DELTA_MC || t->zone_delta_mc > BC250_DPM_TUNE_MAX_ZONE_DELTA_MC ||
	      t->zone_delta_mc + 500u > t->soft_delta_mc)))
		return BC250_DPM_TUNE_ZONE;
	if (t->power_cap_w != 0u &&
	    (t->power_cap_w < BC250_DPM_POWER_CAP_MIN_W || t->power_cap_w > BC250_DPM_POWER_CAP_MAX_W ||
	     (t->power_cap_w - BC250_DPM_POWER_CAP_MIN_W) % BC250_DPM_POWER_CAP_STEP_W != 0u))
		return BC250_DPM_TUNE_POWER_CAP;
	return BC250_DPM_TUNE_OK;
}

/* ---- the compute threshold set (BD-127) ------------------------------------------------------ */

void bc250_dpm_compute_default(struct bc250_dpm_compute *c)
{
	c->on = BC250_DPM_COMPUTE_PROFILE ? 1 : 0;
	c->up_permille = BC250_DPM_COMPUTE_UP_PERMILLE;
	c->target_permille = BC250_DPM_COMPUTE_TARGET_PERMILLE;
	c->down_permille = BC250_DPM_COMPUTE_DOWN_PERMILLE;
}

enum bc250_dpm_tune_error bc250_dpm_compute_check(const struct bc250_dpm_compute *c,
						  const struct bc250_dpm_tune *t, unsigned int max_level)
{
	/* The candidate the governor would really run with: the tune in force with the three load thresholds
	 * replaced. One rule set for both, so a compute set cannot break an invariant a tune could not break,
	 * and an administrator reading an error number finds it in one enum. */
	struct bc250_dpm_tune candidate = *t;
	candidate.up_permille = c->up_permille;
	candidate.target_permille = c->target_permille;
	candidate.down_permille = c->down_permille;
	return bc250_dpm_tune_check(&candidate, max_level);
}

enum bc250_dpm_tune_error bc250_dpm_set_compute(struct bc250_dpm_governor *g,
						const struct bc250_dpm_compute *c)
{
	enum bc250_dpm_tune_error e = bc250_dpm_compute_check(c, &g->tune, g->max_level);
	/* The switch always lands; only the three thresholds can be refused. One key carries both, so refusing
	 * them together would let a typo in a threshold hold a default-on power policy ON against an explicit
	 * off, which is the opposite of what a refusal is for: an operator who writes DpmComputeProfile 0 to
	 * bisect a regression gets the graphics thresholds, whatever else is in the key (BD-127 review).
	 * A refused triple leaves the measured defaults of bc250_dpm_init, which is what the caller logs. */
	if (e == BC250_DPM_TUNE_OK) g->compute = *c;
	g->compute.on = c->on ? 1 : 0;
	return e;
}

int bc250_dpm_compute_on(const struct bc250_dpm_governor *g)
{
	return g->compute.on && g->compute_work != 0u;
}

void bc250_dpm_init(struct bc250_dpm_governor *g, unsigned int max_level)
{
	memset(g, 0, sizeof(*g));
	g->max_level = max_level > BC250_DPM_OC_TOP_LEVEL ? BC250_DPM_OC_TOP_LEVEL : max_level;
	g->thermal_cap = g->max_level;
	g->power_cap_level = g->max_level;
	g->level = BC250_DPM_FLOOR_LEVEL;
	g->cap_ms = BC250_DPM_CAP_MS_MAX;	/* no change yet: the first hot tick steps at once */
	g->raise_ms = BC250_DPM_CAP_MS_MAX;	/* no raise yet: the first one is not held */
	bc250_dpm_recall_forget(g);		/* no level confirmed yet: nothing to go back to (BD-228) */
	/* A governor that has seen no tick has seen no work, so the soft zone's gate (zone_may_act) starts closed and the
	 * first tick that carries work opens it. Starting this at 0 said "work just now" and gave the zone the whole
	 * QUIET_MS window at every start: on a die the CPU holds at 86 C that window took the cap down a level, and with
	 * the clock DpmResyncLevel read from an idle SMU it took the cap straight to the thermal floor, which is the
	 * symptom of the safety review's finding 2 by another path (0.7.213 safety review, second round). */
	g->zone_quiet_ms = BC250_DPM_CAP_MS_MAX;
	/* BD-281: both rules off until bc250_dpm_burst_config (the memset above), and no step yet, so the first one of
	 * each is not held. high_level is a valid level even while the zone is off. */
	g->rate_ms = BC250_DPM_CAP_MS_MAX;
	g->high_ms = BC250_DPM_CAP_MS_MAX;
	g->high_level = BC250_DPM_TOP_LEVEL;
	g->subfloor_ok = 1;			/* until the hardware refuses a point under the lab floor */
	/* The idle state is off until a caller configures it (bc250_dpm_idle_config), so a governor built here
	 * and stepped behaves exactly as 0.7.205. The values below are only what the state would run with. */
	g->idle_level = BC250_DPM_IDLE_LEVEL;
	g->idle_hold_ms = BC250_DPM_IDLE_HOLD_MS;
	g->idle_busy_permille = BC250_DPM_IDLE_BUSY_PERMILLE;
	g->idle_leave_permille = BC250_DPM_IDLE_LEAVE_PERMILLE;
	bc250_dpm_tune_default(&g->tune);
	/* The compute set is on by default (BD-127) and selects nothing by itself: without an open compute
	 * context every tick reads the graphics thresholds, so a governor built here and stepped with the
	 * default input behaves exactly as 0.7.216.7. */
	bc250_dpm_compute_default(&g->compute);
}

int bc250_dpm_sustain_config(struct bc250_dpm_governor *g, unsigned int hold_ms)
{
	g->sustain_ms = 0;
	g->sustain_acc = 0;
	if (hold_ms != 0u && (hold_ms < BC250_DPM_SUSTAIN_MIN_MS || hold_ms > BC250_DPM_SUSTAIN_MAX_MS)) {
		g->sustain_hold_ms = 0;
		return 0;
	}
	g->sustain_hold_ms = hold_ms;
	return 1;
}

enum bc250_dpm_idle_error bc250_dpm_idle_config(struct bc250_dpm_governor *g, unsigned int idle_mhz,
						unsigned int hold_ms, unsigned int busy_permille)
{
	int level = idle_mhz ? bc250_dpm_level_of(idle_mhz) : -1;

	g->idle_on = 0;
	g->idle = 0;
	g->idle_ms = 0;
	g->idle_acc = 0;
	if (!idle_mhz) return BC250_DPM_IDLE_OK;			/* the state is off, as asked */
	if (level < 0 || (unsigned int)level >= BC250_DPM_FLOOR_LEVEL) return BC250_DPM_IDLE_CLOCK;
	if (hold_ms < BC250_DPM_IDLE_MIN_HOLD_MS || hold_ms > BC250_DPM_IDLE_MAX_HOLD_MS)
		return BC250_DPM_IDLE_HOLD;
	if (busy_permille > BC250_DPM_IDLE_MAX_BUSY_PERMILLE) return BC250_DPM_IDLE_BUSY;
	g->idle_level = (unsigned int)level;
	g->idle_hold_ms = hold_ms;
	g->idle_busy_permille = busy_permille;
	g->idle_on = 1;
	return BC250_DPM_IDLE_OK;
}

enum bc250_dpm_idle_error bc250_dpm_idle_set_leave(struct bc250_dpm_governor *g, unsigned int leave_permille)
{
	if (leave_permille < BC250_DPM_IDLE_MIN_LEAVE_PERMILLE || leave_permille > BC250_DPM_IDLE_MAX_LEAVE_PERMILLE ||
	    leave_permille <= g->idle_busy_permille) {
		g->idle_on = 0;
		g->idle = 0;
		g->idle_ms = 0;
		g->idle_acc = 0;
		return BC250_DPM_IDLE_LEAVE;
	}
	g->idle_leave_permille = leave_permille;
	return BC250_DPM_IDLE_OK;
}

void bc250_dpm_idle_refused(struct bc250_dpm_governor *g)
{
	g->idle_refusals++;
	g->idle = 0;
	g->idle_ms = 0;
	g->idle_acc = 0;
	/* One step up the fallback: the idle point, then the thermal floor, then nothing. A refused point at or
	 * above the thermal floor is the thermal cap's own lowest point, asked for with the same two messages, so
	 * the cap loses it too and nothing below the lab floor is asked for again (0.7.207). */
	if (g->idle_level < BC250_DPM_THERMAL_FLOOR_LEVEL) g->idle_level = BC250_DPM_THERMAL_FLOOR_LEVEL;
	else {
		g->idle_on = 0;
		bc250_dpm_subfloor_refused(g);
	}
}

void bc250_dpm_idle_leave(struct bc250_dpm_governor *g)
{
	if (g->idle) g->idle_exits++;
	g->idle = 0;
	g->idle_ms = 0;
	g->idle_acc = 0;
}

/* ---- the operator's V/F curve and its trial (0.7.210, docs/design/tuner.md, ADR 0020) ------------------- */

/* The next serial of the trial. It steps over 0, because 0 is the serial of a start that has had no trial and the
 * answer a caller sends when it names no trial, so a wrap must not make a running trial look unnamed. */
static unsigned int curve_serial_next(unsigned int serial)
{
	return serial + 1u != 0u ? serial + 1u : 1u;
}

void bc250_dpm_curve_init(struct bc250_dpm_curve_state *s, const struct bc250_clock_curve *stored)
{
	memset(s, 0, sizeof(*s));
	if (stored) s->stored = *stored;
	else bc250_clock_curve_default(&s->stored);
	s->active = s->stored;
	/* The start applies the floor itself through the same transaction, so no forced re-apply is owed here. */
}

enum bc250_clock_curve_error bc250_dpm_curve_set_ex(struct bc250_dpm_curve_state *s, const struct bc250_clock_curve *c,
						    unsigned int trial_ms, int wide_uv, unsigned int *level)
{
	enum bc250_clock_curve_error error = bc250_clock_curve_check_ex(c, wide_uv, level);
	if (error != BC250_CLOCK_CURVE_OK) return error;
	if (trial_ms < BC250_DPM_CURVE_TRIAL_MIN_MS) trial_ms = BC250_DPM_CURVE_TRIAL_MIN_MS;
	if (trial_ms > BC250_DPM_CURVE_TRIAL_MAX_MS) trial_ms = BC250_DPM_CURVE_TRIAL_MAX_MS;
	/* A second SET replaces the candidate and restarts the window. The revert target stays s->stored: a chain
	 * of trials never leaves a candidate behind as the thing a deadline would fall back to. */
	s->candidate = *c;
	s->active = *c;
	s->trial = 1;
	s->trial_ms = trial_ms;
	s->elapsed_ms = 0;
	s->serial = curve_serial_next(s->serial);
	s->sets++;
	s->apply = 1;
	return BC250_CLOCK_CURVE_OK;
}

int bc250_dpm_curve_keep(struct bc250_dpm_curve_state *s, unsigned int asked)
{
	if (!s->trial) return 0;
	/* The trial that the caller shows is the trial that it keeps. A second writer, or a step of a guided search,
	 * can replace the candidate between the read that a person saw and this request; without this comparison the
	 * caller stores settings that nobody confirmed. 0 names no trial and keeps the behaviour of an older tool. */
	if (asked != 0u && asked != s->serial) return BC250_DPM_CURVE_KEEP_OTHER;
	/* A curve is kept because it ran, not because it was asked for. Two states look like a running trial and
	 * are not one: a KEEP in the same governor tick as the SET, where the level has not been re-applied yet,
	 * and a SET whose apply the clock gate refused as too hot, where the resync drops the level to the floor.
	 * Both stored a candidate the hardware never carried, and a start that merely resyncs to the floor is a
	 * healthy start, so no boot guard caught it either (0.7.211). */
	if (s->applied != s->serial || s->elapsed_ms < BC250_DPM_CURVE_KEEP_MIN_MS) return -1;
	s->keeping = 1;
	return 1;
}

void bc250_dpm_curve_kept(struct bc250_dpm_curve_state *s, int on_disk)
{
	s->keeping = 0;
	/* A power transition ended the trial while the disk was busy, and put the curve back that was stored then. */
	if (!s->trial) {
		s->active = s->stored;
		s->serial = curve_serial_next(s->serial);
		s->apply = 1;
	}
	if (!on_disk) return;
	/* The candidate is active already, so the hardware needs nothing. */
	s->keeps++;
	s->trial = 0;
	s->elapsed_ms = 0;
}

/* The one revert. Both the deadline and a cancel go through it, so there is exactly one way back. */
static int curve_revert(struct bc250_dpm_curve_state *s)
{
	if (!s->trial) return 0;
	s->active = s->stored;
	s->trial = 0;
	s->elapsed_ms = 0;
	s->serial = curve_serial_next(s->serial);
	s->apply = 1;
	return 1;
}

int bc250_dpm_curve_cancel(struct bc250_dpm_curve_state *s)
{
	if (!curve_revert(s)) return 0;
	s->cancels++;
	return 1;
}

int bc250_dpm_curve_reset(struct bc250_dpm_curve_state *s)
{
	struct bc250_clock_curve line;
	int changed;
	bc250_clock_curve_default(&line);
	changed = s->trial || !bc250_clock_curve_is_default(&s->active);
	if (s->trial) s->cancels++;
	s->trial = 0;
	s->elapsed_ms = 0;
	s->active = line;
	if (changed) {
		s->serial = curve_serial_next(s->serial);
		s->apply = 1;
	}
	return changed;
}

int bc250_dpm_curve_tick(struct bc250_dpm_curve_state *s, unsigned int dt_ms)
{
	if (!s->trial) return 0;
	s->elapsed_ms = add_ms(s->elapsed_ms, dt_ms);
	if (s->elapsed_ms < s->trial_ms || s->keeping) return 0;
	if (!curve_revert(s)) return 0;
	s->reverts++;
	return 1;
}

int bc250_dpm_curve_take(struct bc250_dpm_curve_state *s)
{
	if (!s->apply) return 0;
	s->apply = 0;
	return 1;
}

void bc250_dpm_curve_applied(struct bc250_dpm_curve_state *s, unsigned int serial)
{
	if (serial == s->serial) s->applied = serial;
}

unsigned int bc250_dpm_curve_level_mv(const struct bc250_dpm_curve_state *s, unsigned int level)
{
	return bc250_clock_curve_mv(&s->active, level);
}

unsigned int bc250_dpm_curve_level_vid(const struct bc250_dpm_curve_state *s, unsigned int level)
{
	return bc250_clock_vid(bc250_clock_curve_mv(&s->active, level));
}

unsigned int bc250_dpm_curve_remaining_ms(const struct bc250_dpm_curve_state *s)
{
	if (!s->trial) return 0;
	return s->elapsed_ms >= s->trial_ms ? 0u : s->trial_ms - s->elapsed_ms;
}

unsigned int bc250_dpm_idle_mhz(const struct bc250_dpm_governor *g)
{
	/* The thermal sub-floor and the idle state stand or fall together below the lab floor: a point the
	 * firmware refused for one of them is refused for the other (bc250_dpm_subfloor_refused). */
	return g->idle_on && g->subfloor_ok ? bc250_dpm_level_mhz(g->idle_level) : 0u;
}

unsigned int bc250_dpm_oc_refused(struct bc250_dpm_governor *g, unsigned int level)
{
	if (level <= BC250_DPM_TOP_LEVEL || level > BC250_DPM_OC_TOP_LEVEL) return g->max_level;
	g->oc_refusals++;
	if (g->max_level >= level) g->max_level = level - 1u;
	if (g->thermal_cap > g->max_level) {
		g->thermal_cap = g->max_level;
		g->cap_ms = 0;
	}
	if (g->power_cap_level > g->max_level) g->power_cap_level = g->max_level;
	return g->max_level;
}

void bc250_dpm_subfloor_refused(struct bc250_dpm_governor *g)
{
	g->subfloor_refusals++;
	g->subfloor_ok = 0;
	if (g->thermal_cap < BC250_DPM_FLOOR_LEVEL) {
		g->thermal_cap = BC250_DPM_FLOOR_LEVEL;
		g->cap_ms = 0;
	}
	if (g->power_cap_level < BC250_DPM_FLOOR_LEVEL) g->power_cap_level = BC250_DPM_FLOOR_LEVEL;
	/* Nothing under the lab floor works on this part, so the idle state goes with the sub-floor (0.7.207);
	 * bc250_dpm_idle_mhz then reads 0 and the step below never asks for the point again. */
	g->idle = 0;
	g->idle_ms = 0;
	g->idle_acc = 0;
}

enum bc250_dpm_tune_error bc250_dpm_set_tune(struct bc250_dpm_governor *g, const struct bc250_dpm_tune *t)
{
	enum bc250_dpm_tune_error e = bc250_dpm_tune_check(t, g->max_level);
	if (e == BC250_DPM_TUNE_OK) {
		unsigned int old_cap = g->tune.power_cap_w;
		g->tune = *t;
		if (t->power_cap_w == 0u) {
			g->power_cap_level = g->max_level;
			g->power_over_ms = 0;
			g->power_sharp_ms = 0;
			g->power_release_ms = 0;
			g->power_active = 0;
		} else if (t->power_cap_w != old_cap) {
			g->power_over_ms = 0;
			g->power_sharp_ms = 0;
			g->power_release_ms = 0;
			if (g->power_cap_level > g->max_level) g->power_cap_level = g->max_level;
		}
	}
	return e;
}

/* The busy share the idle state reads: the graphics engine's, or the paging node's when that is higher
 * (0.7.207). busy_permille is GRBM GUI_ACTIVE and ring_busy is the GFX ring, so an eviction or an upload on
 * the paging queue shows in neither; without this the clock would drop to the idle point in the middle of such
 * a transfer and nothing would end the state. The load governor keeps the GFX-only share it always had. */
static unsigned int idle_busy_of(const struct bc250_dpm_input *in, unsigned int busy)
{
	unsigned int sdma = in->sdma_permille > 1000u ? 1000u : in->sdma_permille;
	return sdma > busy ? sdma : busy;
}

/* The share at which one tick of its own leaves the state (BC250_DPM_IDLE_EXIT_PERMILLE and why), never at or
 * below the mean the entry window admits, however that is configured. */
static unsigned int idle_exit_permille(const struct bc250_dpm_governor *g)
{
	return g->idle_busy_permille < BC250_DPM_IDLE_EXIT_PERMILLE ? BC250_DPM_IDLE_EXIT_PERMILLE
								    : g->idle_busy_permille + 1u;
}

/* The slow exit's share (BC250_DPM_IDLE_LEAVE_PERMILLE and why), never at or below the entry window's admitted mean:
 * bc250_dpm_idle_set_leave refuses such a value, and a caller that wrote the fields itself gets the mean plus one. */
static unsigned int idle_leave_permille(const struct bc250_dpm_governor *g)
{
	return g->idle_leave_permille > g->idle_busy_permille ? g->idle_leave_permille : g->idle_busy_permille + 1u;
}

/* One exit from the state: the counters and the window, and *left for the caller's return to the lab floor. */
static void idle_exit(struct bc250_dpm_governor *g, int *left)
{
	if (g->idle) {
		g->idle = 0;
		g->idle_exits++;
		*left = 1;
	}
	g->idle_ms = 0;
	g->idle_acc = 0;
}

/* One tick of the idle state (0.7.207). Returns 1 while the clock belongs at the idle point, and sets *left
 * when this tick ended an episode (the caller's exit rule reads it).
 *
 * Entry needs a quiet window: no work outstanding on either ring at any tick of it, and a mean busy share
 * under idle_busy_permille over the whole hold time. The mean, not a strict zero, because the desktop on
 * the GPU wakes for a cursor or a frame now and then: one active GRBM sample in a 3 s window at the
 * 1 ms sample rate is 0.3 permille, and the default admits 2. A window whose mean is too high starts
 * again, so a busy GPU never enters, and the worst case from "the GPU went quiet" to the idle point is
 * two hold times (the burst lands at the end of a window that then has to run again).
 *
 * Inside the state the point behaves like a DPM level with hysteresis (0.7.216.6): it holds while its own work fits
 * it. Two rules end an episode. The fast one is a tick whose own busy share (the higher of the graphics engine's and
 * the paging node's) reaches idle_exit_permille, half its wall time: a game's first frame, an upload, any work the
 * point cannot serve, leaves in that tick. The slow one is the trailing window: the same hold time as the entry,
 * with its work counted as it comes, and the state is left at the tick at which that work reaches
 * idle_leave_permille of the whole window (150 permille by default, 75 times the admitted entry mean). Work on the
 * GFX ring no longer leaves by itself: every DWM frame of a desktop composed on this GPU is a submission, and the
 * ring rule turned each one into 500 -> 1000 -> 500 MHz (BC250_DPM_IDLE_EXIT_PERMILLE has the lab record). The ring
 * still gates the entry. The clock is back at the lab floor after the governor's detection (one tick) plus the SMU
 * transaction the caller runs; bc250_dpm_step names the latency.
 *
 * The state does not run at all while another rule owns the clock: a runtime floor (an operator asked for
 * a clock), SetStablePowerState (a profiler asked for one steady clock), a temperature at or above HOT_MC
 * or a hot episode (the thermal cap is stepping and must not be undercut by a state with its own timing),
 * and no reading at all (blind, the driver holds the one point this part is known to run at). */
static int idle_step(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in, unsigned int busy,
		     unsigned int dt, int *left)
{
	int allowed = g->idle_on && g->subfloor_ok && !g->stable && !g->hot &&
		      g->idle_level < BC250_DPM_FLOOR_LEVEL &&
		      g->tune.floor_level == BC250_DPM_FLOOR_LEVEL &&
		      in->temperature_valid && in->temperature_mc < BC250_DPM_HOT_MC;
	unsigned int idle_busy = idle_busy_of(in, busy);

	*left = 0;
	if (!allowed) {
		idle_exit(g, left);
		return 0;
	}
	if (g->idle) {
		/* In the state. The fast exit first, then this tick's work into the trailing window, then the window's
		 * budget: leave_permille x hold_ms of work per window, checked at every tick, so the exit does not wait for
		 * the window's end. 64-bit: the budget is at most 400 x 60000. */
		if (idle_busy >= idle_exit_permille(g)) {
			g->idle_fast_exits++;
			idle_exit(g, left);
			return 0;
		}
		g->idle_ms = add_ms(g->idle_ms, dt);
		g->idle_acc = add_ms(g->idle_acc, idle_busy * dt);
		if ((unsigned long long)g->idle_acc >= (unsigned long long)idle_leave_permille(g) * g->idle_hold_ms) {
			g->idle_slow_exits++;
			idle_exit(g, left);
			return 0;
		}
		if (g->idle_ms >= g->idle_hold_ms) {
			g->idle_ms = 0;		/* the window is over and its work fitted: the next one starts */
			g->idle_acc = 0;
		}
		g->idle_total_ms = add_ms(g->idle_total_ms, dt);
		return 1;
	}
	/* Before the state: the entry rule of 0.7.207, unchanged. A tick with work on the GFX ring starts the window
	 * again, and a whole window must stay under the admitted mean. */
	if (in->ring_busy) {
		g->idle_ms = 0;
		g->idle_acc = 0;
		return 0;
	}
	g->idle_ms = add_ms(g->idle_ms, dt);
	g->idle_acc = add_ms(g->idle_acc, idle_busy * dt);
	if (g->idle_ms >= g->idle_hold_ms) {
		int too_busy = (unsigned long long)g->idle_acc >
			       (unsigned long long)g->idle_busy_permille * g->idle_ms;
		g->idle_ms = 0;		/* entered or too busy: either way the window starts again */
		g->idle_acc = 0;
		if (too_busy) return 0;	/* the candidate window failed and the next one decides */
		g->idle = 1;
		g->idle_entries++;
		return 1;		/* the caller's apply takes the clock there: no time at the point yet */
	}
	return 0;
}

/* ---- the soft zone's lead (0.7.213, BD-087) ---------------------------------------------------------- */

/* The lead in mC: the least-squares slope of the ring's readings over the span the ring really covers, scaled to
 * lead_ms, with BC250_DPM_ZONE_SLOPE_MIN_MC as a deadband under it and BC250_DPM_ZONE_LEAD_MAX_MC as a cap over it. 0
 * for a falling or flat die, for a ring that is not full yet, for a ring whose span has grown past
 * BC250_DPM_ZONE_SLOPE_MAX_SPAN_MS, and with the lead turned off - every one of those cases reads the raw sensor, which
 * is the conservative direction for the release rules and the only honest one for the step-down rules. *available says
 * whether the ring could measure a slope at all, so a start whose sensor keeps failing can be told from a flat die
 * (0.7.213 safety review, finding 6).
 *
 * Why the fit and not the difference of the two ends: the header's SLOPE_MIN_MC comment has the measurements. Both
 * estimators were replayed on the 21 recorded sessions; the fit averages the noise of twenty readings instead of two,
 * and the cap is what bounds the worst case either way.
 *
 * The oldest slot of a full ring is slope_head, the slot about to be overwritten, and the newest is the one before it.
 * Ages come from unsigned differences of a wrapping millisecond clock, so they stay exact over a start of any length.
 * The arithmetic is 64-bit and bounded: x is each slot's age relative to the oldest, at most SLOPE_MAX_SPAN_MS (1e4),
 * and y is a reading, which the SMU path bounds at 2047 x 125 = 255875 mC with 49000 subtracted on the other range
 * (driver/kmd/smu.c), so |y| <= 2.6e5. Then den <= n^2 span^2 = 4e10, |num| <= 2 n^2 span |y| = 2.1e12, num x span is
 * 2.1e16, and num x lead_ms with lead_ms at most BC250_DPM_TUNE_MAX_ZONE_LEAD_MS (6e4) is 1.3e17 at worst - some
 * seventy times inside a signed 64-bit integer. */
static int zone_lead_mc(const struct bc250_dpm_governor *g, unsigned int lead_ms, int *available)
{
	long long sx = 0, sy = 0, sxy = 0, sxx = 0, num, den, lead, rise;
	unsigned int i, base, span, newest;

	*available = 0;
	if (!lead_ms || g->slope_count < BC250_DPM_ZONE_SLOPE_SLOTS) return 0;
	base = g->slope_at_ms[g->slope_head];
	newest = (g->slope_head + BC250_DPM_ZONE_SLOPE_SLOTS - 1u) % BC250_DPM_ZONE_SLOPE_SLOTS;
	span = g->slope_at_ms[newest] - base;
	/* The span the fit runs over, and the age of the whole ring measured to now. Both have to be inside
	 * SLOPE_MAX_SPAN_MS: the first refuses a ring widened by skipped slots, the second a ring that is complete and
	 * narrow but old, which is what a sensor that failed for ten seconds leaves behind. */
	if (!span || span > BC250_DPM_ZONE_SLOPE_MAX_SPAN_MS) return 0;
	if (g->zone_now_ms - base > BC250_DPM_ZONE_SLOPE_MAX_SPAN_MS) return 0;
	for (i = 0; i < BC250_DPM_ZONE_SLOPE_SLOTS; i++) {
		long long x = (long long)(unsigned int)(g->slope_at_ms[i] - base);
		long long y = (long long)g->slope_mc[i];
		sx += x;
		sy += y;
		sxy += x * y;
		sxx += x * x;
	}
	den = (long long)BC250_DPM_ZONE_SLOPE_SLOTS * sxx - sx * sx;
	if (den <= 0) return 0;			/* every slot at one instant: no span to fit over */
	num = (long long)BC250_DPM_ZONE_SLOPE_SLOTS * sxy - sx * sy;
	*available = 1;
	if (num <= 0) return 0;			/* flat or falling: read the sensor itself */
	rise = num * (long long)span / den;	/* the deadband is on the rise over the window, not on the lead */
	if (rise < BC250_DPM_ZONE_SLOPE_MIN_MC) return 0;
	lead = num * (long long)lead_ms / den;
	return lead > BC250_DPM_ZONE_LEAD_MAX_MC ? BC250_DPM_ZONE_LEAD_MAX_MC : (int)lead;
}

/* One reading into the ring, at most one per slot.
 *
 * A tick whose dt_ms had to be clamped (a stall, a resume, a DpmPause) empties the ring: zone_now_ms advanced by the
 * clamp and not by the time that really passed, so every age in the ring is now short and the fit above would read a
 * slope several times the real one (0.7.213 safety review, finding 3: a 30 s stall reported a lead of 48 C and put a
 * 78 C die in the zone). The next lead waits for a whole fresh window.
 *
 * A tick that brings no reading only skips its slot. Emptying the ring there disabled the lead for a whole 5 s window
 * after every single failed SmuReadTemperature, and an intermittent sensor would have turned the zone off for good
 * while the log showed nothing but a lead of 0 (finding 6). The slots that are there still carry real readings at real
 * times, the fit divides by the span it measures, and SLOPE_MAX_SPAN_MS refuses a ring that has grown stale. */
static void zone_slope_sample(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in, unsigned int dt)
{
	g->zone_now_ms += dt;			/* wraps; only differences of it are ever read */
	if (in->dt_ms > BC250_DPM_MAX_DT_MS) {
		g->slope_count = 0;
		g->slope_head = 0;
		g->slope_push_ms = 0;
		return;
	}
	if (!in->temperature_valid) return;
	g->slope_push_ms += dt;
	if (g->slope_push_ms < BC250_DPM_ZONE_SLOPE_SLOT_MS && g->slope_count) return;
	g->slope_push_ms = 0;
	g->slope_mc[g->slope_head] = in->temperature_mc;
	g->slope_at_ms[g->slope_head] = g->zone_now_ms;
	g->slope_head = (g->slope_head + 1u) % BC250_DPM_ZONE_SLOPE_SLOTS;
	if (g->slope_count < BC250_DPM_ZONE_SLOPE_SLOTS) g->slope_count++;
}

/* Does the zone act this tick (0.7.213 safety review, finding 2)? Only while the GPU is doing work: the header's
 * BC250_DPM_ZONE_WORK_PERMILLE comment has the argument, and the short of it is that an idle GPU is not the heat the
 * zone can take out, while a cap left at the thermal floor is heat the next burst of work cannot use. g->idle is the
 * previous tick's state of the idle state, which is one tick of lag on a rule about three seconds of quiet.
 *
 * The quiet timer starts saturated (bc250_dpm_init) and saturates again on a clamped tick that brought no work, so
 * neither a fresh governor nor a resume has a window in which the zone acts on a GPU that nobody has given work to. */
static int zone_may_act(const struct bc250_dpm_governor *g)
{
	return !g->idle && g->zone_quiet_ms < BC250_DPM_ZONE_QUIET_MS;
}

/* ---- the rate rule and the high-clock zone (BD-281) ---------------------------------------------- */

/* One valid reading per tick into the rate ring, after zone_slope_sample has moved zone_now_ms. A clamped tick empties
 * the ring (the ages in it are wrong); a tick with no reading only skips its entry, and the span check of the fit then
 * refuses a ring with a gap. */
static void rate_sample(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in)
{
	if (in->dt_ms > BC250_DPM_MAX_DT_MS) {
		g->rate_count = 0;
		g->rate_head = 0;
		return;
	}
	if (!in->temperature_valid) return;
	g->rate_mc[g->rate_head] = in->temperature_mc;
	g->rate_at_ms[g->rate_head] = g->zone_now_ms;
	g->rate_head = (g->rate_head + 1u) % BC250_DPM_RATE_TICKS;
	if (g->rate_count < BC250_DPM_RATE_TICKS) g->rate_count++;
}

/* The least-squares slope of the rate ring, in mC/s: the readings of the last BC250_DPM_RATE_TICKS ticks, about 1 s.
 * The fit of zone_lead_mc over a shorter window and over every tick, with no deadband and no cap: the rate rule
 * compares the slope itself with its threshold. Every tick and not one reading per 250 ms slot, so that 40 readings
 * and not 4 carry the noise: with +-0.5 C of white noise the slope varies by some 0.16 C/s. A step of one reading
 * cannot be told from a rise by any fit over 1 s: a step of h in the middle of the window reads 1.5 h per second, which
 * is why the rule also waits BC250_DPM_RATE_CONFIRM_MS. The ring must be full and fresh: a span or an age past
 * BC250_DPM_RATE_MAX_SPAN_MS says that readings were skipped or are old, and the rate is then unavailable. Bounds of the
 * arithmetic: x is at most RATE_MAX_SPAN_MS (2000), |y| at most 2.6e5 mC (see zone_lead_mc), so with n = 40,
 * |num| <= 2 n^2 x |y| is 1.7e12 and num x 1000 is 1.7e15, far inside a signed 64-bit integer. */
int bc250_dpm_rate_mc_per_s(const struct bc250_dpm_governor *g, int *available)
{
	long long sx = 0, sy = 0, sxy = 0, sxx = 0, num, den;
	unsigned int i, base, span, newest, oldest;
	const unsigned int n = BC250_DPM_RATE_TICKS;

	*available = 0;
	if (g->rate_count < n) return 0;
	oldest = g->rate_head;			/* a full ring: the next entry to write is the oldest */
	newest = (g->rate_head + n - 1u) % n;
	base = g->rate_at_ms[oldest];
	span = g->rate_at_ms[newest] - base;
	if (!span || span > BC250_DPM_RATE_MAX_SPAN_MS) return 0;
	if (g->zone_now_ms - base > BC250_DPM_RATE_MAX_SPAN_MS) return 0;
	for (i = 0; i < n; i++) {
		long long x = (long long)(unsigned int)(g->rate_at_ms[i] - base);
		long long y = (long long)g->rate_mc[i];
		sx += x;
		sy += y;
		sxy += x * y;
		sxx += x * x;
	}
	den = (long long)n * sxx - sx * sx;
	if (den <= 0) return 0;
	num = (long long)n * sxy - sx * sy;
	*available = 1;
	return (int)(num * 1000ll / den);
}

enum bc250_dpm_burst_error bc250_dpm_burst_config(struct bc250_dpm_governor *g, unsigned int rate_mc_per_s,
						  unsigned int rate_from_mc, unsigned int high_mc, unsigned int high_mhz)
{
	enum bc250_dpm_burst_error e = BC250_DPM_BURST_OK;
	int high_level = bc250_dpm_level_of(high_mhz);

	/* Each refused value falls back to its default and the rule stays on: a typo must not remove a safety rule. */
	if (rate_mc_per_s != 0u &&
	    (rate_mc_per_s < BC250_DPM_RATE_MIN_MC_PER_S || rate_mc_per_s > BC250_DPM_RATE_MAX_MC_PER_S)) {
		rate_mc_per_s = BC250_DPM_RATE_MC_PER_S;
		e = BC250_DPM_BURST_RATE;
	}
	if (rate_from_mc < BC250_DPM_RATE_MIN_FROM_MC || rate_from_mc > BC250_DPM_RATE_MAX_FROM_MC) {
		rate_from_mc = BC250_DPM_RATE_FROM_MC;
		if (e == BC250_DPM_BURST_OK) e = BC250_DPM_BURST_FROM;
	}
	if (high_mc != 0u && (high_mc < BC250_DPM_HIGH_ZONE_MIN_MC || high_mc > BC250_DPM_HIGH_ZONE_MAX_MC)) {
		high_mc = BC250_DPM_HIGH_ZONE_MC;
		if (e == BC250_DPM_BURST_OK) e = BC250_DPM_BURST_HIGH;
	}
	if (high_level < (int)BC250_DPM_FLOOR_LEVEL) {
		high_level = bc250_dpm_level_of(BC250_DPM_HIGH_ZONE_MHZ);
		if (e == BC250_DPM_BURST_OK) e = BC250_DPM_BURST_HIGH_MHZ;
	}
	g->rate_mc_per_s = rate_mc_per_s;
	g->rate_from_mc = rate_from_mc;
	g->high_mc = high_mc;
	g->high_level = (unsigned int)high_level;
	return e;
}

/* Both rules need the soft zone: zone_delta_mc 0 is the 0.7.212 rule set of a bisect (bc250_dpm_tune_zone_off). */
static int rate_on(const struct bc250_dpm_governor *g, const struct bc250_dpm_tune *t)
{
	return g->rate_mc_per_s != 0u && t->zone_delta_mc != 0u;
}
static int high_on(const struct bc250_dpm_governor *g, const struct bc250_dpm_tune *t)
{
	return g->high_mc != 0u && t->zone_delta_mc != 0u;
}
/* From this lead reading up, nothing takes the cap or the clock above high_level. */
static int high_band(const struct bc250_dpm_governor *g, const struct bc250_dpm_tune *t, int teff)
{
	return high_on(g, t) && teff >= (int)g->high_mc - (int)BC250_DPM_HIGH_ZONE_HYST_MC;
}
/* BD-329: the ramp's fast lane is open. Both BD-281 rules must be on, because they are what replaces the ramp's spacing:
 * the lane ends under the raw reading at which the rate rule starts (and never above BC250_DPM_RAMP_FAST_MAX_MC), and
 * under the lead reading at which the high-clock band holds the clock. A tick with no reading gets no lane. */
/* The lane's highest level: the high-clock zone's level, but never above BC250_DPM_RAMP_FAST_TOP_MHZ, the clock the
 * lane's analysis measured. DpmThermalHighZoneMHz admits 1000-2300 MHz, and a zone at 2000 MHz would otherwise let one
 * tick jump from 1100 to 2000 MHz under 78 C, which is the session 367 case. */
static unsigned int ramp_fast_top(const struct bc250_dpm_governor *g)
{
	unsigned int top = (unsigned int)bc250_dpm_level_of(BC250_DPM_RAMP_FAST_TOP_MHZ);
	return g->high_level < top ? g->high_level : top;
}
static int ramp_fast(const struct bc250_dpm_governor *g, const struct bc250_dpm_tune *t,
		     const struct bc250_dpm_input *in, int teff)
{
	int top = (int)g->rate_from_mc < BC250_DPM_RAMP_FAST_MAX_MC ? (int)g->rate_from_mc : BC250_DPM_RAMP_FAST_MAX_MC;
	return rate_on(g, t) && high_on(g, t) && in->temperature_valid && in->temperature_mc < top &&
	       !high_band(g, t, teff);
}

/*
 * The facts of one tick of the scalar governor.
 *
 * The first group is derived once, before any rule runs; the second is what the rules decide, in the
 * order of the chain. Nothing here outlives the tick. t points either at g->tune or at compute_tune
 * inside this same structure, so it stays valid for the whole tick.
 *
 * The step clears the whole structure before the first rule, and three fields depend on it: lead_ok
 * stays clear on a tick with no reading, idle_exit on every tick that does not return from under the
 * floor, and high_zone on every tick the high-clock zone does not act in. A reader who replaces that
 * clear with an initializer of the named fields alone, or drops it as work a 25 ms tick does not need,
 * changes what those three report.
 */
struct gov_tick {
	unsigned int	dt;		/* dt_ms, clamped to BC250_DPM_MAX_DT_MS */
	unsigned int	busy;		/* busy_permille, clamped to 1000 */
	unsigned int	cur;		/* the running level, clamped to the table */
	unsigned int	floor;		/* the runtime floor, bounded by the ceiling */
	const struct bc250_dpm_tune *t;		/* the tune in force */
	struct bc250_dpm_tune compute_tune;	/* the compute threshold set of this tick */
	int		compute;	/* the compute set governs this tick */
	int		compute_was;	/* and governed the one before it */
	int		lead_ok;	/* the zone's lead reading is valid */
	int		lead_mc;	/* and its value */
	int		teff;		/* the reading the soft rules are judged on */

	unsigned int	want;		/* what the load asked for */
	unsigned int	limit;		/* the tighter of the thermal and the power ceiling */
	unsigned int	target;		/* the level this tick requests */
	unsigned int	thermal;	/* the reason the thermal chain named */
	int		idle_exit;	/* this tick returns from under the floor */
	int		high_zone;	/* BD-281: the high-clock zone acted in this tick */
};

/* The clamped inputs, the runtime floor and the lead reading. */
static void gov_derive(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
		       struct gov_tick *k)
{
	k->dt = in->dt_ms > BC250_DPM_MAX_DT_MS ? BC250_DPM_MAX_DT_MS : in->dt_ms;
	k->busy = in->busy_permille > 1000u ? 1000u : in->busy_permille;
	k->cur = g->level > BC250_DPM_OC_TOP_LEVEL ? BC250_DPM_OC_TOP_LEVEL : g->level;
	k->want = k->cur;
	k->thermal = BC250_DPM_THROTTLE_NONE;
	k->t = &g->tune;
	/* The compute threshold set of this tick (BD-127): the tune in force with the three load thresholds
	 * replaced, selected below. Every initializer in this block that reads t reads a field the set leaves
	 * alone (the runtime floor and the zone's lead), so the copy is made before the selection without
	 * changing either one. */
	k->compute_tune = g->tune;
	k->compute = g->compute.on && in->compute_work != 0u;
	k->compute_was = g->compute_set;	/* BD-228: a change of the threshold set limits the recall */
	/* bc250_dpm_set_tune admits no floor above the ceiling; a caller that wrote g->tune itself gets it clamped. */
	k->floor = k->t->floor_level < g->max_level ? k->t->floor_level : g->max_level;
	/* The reading the soft rules are judged on (0.7.213): this tick's, or its straight-line extrapolation over
	 * zone_lead_ms when the die is rising, whichever is higher. HOT_MC and CRITICAL_MC below read in->temperature_mc
	 * itself. The lead is computed before this tick's reading enters the ring, so it measures a whole window. */
	k->lead_mc = in->temperature_valid ? zone_lead_mc(g, k->t->zone_lead_ms, &k->lead_ok) : 0;
	k->teff = in->temperature_mc + k->lead_mc;
}

/* The compute set (BD-127). It replaces the three load thresholds of this tick and nothing else: the
 * thermal rules, the runtime floor, SetStablePowerState, the ceiling and the idle state below all read
 * the values they always read, so a hot part is held by the cap and a quiet GPU still reaches the idle
 * point while a compute process keeps a context open. */
static void gov_compute_set(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
			    struct gov_tick *k)
{
	g->compute_work = in->compute_work;
	if (k->compute) {
		k->compute_tune.up_permille = g->compute.up_permille;
		k->compute_tune.target_permille = g->compute.target_permille;
		k->compute_tune.down_permille = g->compute.down_permille;
		k->t = &k->compute_tune;
		if (!g->compute_set) g->compute_entries++;
		g->compute_ticks++;
	}
	g->compute_set = k->compute;
}

/* The published lead, the two sample rings, the busy average, and how long the GPU has had nothing to
 * do, for the zone's own gate (zone_may_act). The three signals are the ones the idle state reads, and
 * the share has to beat a single desktop frame of a 25 ms tick.
 *
 * A tick whose dt_ms had to be clamped is counted as a whole quiet window, not as the clamp: the time that really
 * passed is unknown and at least BC250_DPM_MAX_DT_MS, and this tick's own signals are the only ones that say
 * anything about it. Adding the clamp instead let a 60 s stall with no work buy the zone a step on the far side
 * (0.7.213 safety review, second round), the same way the clamp inflated the lead in finding 3. Work in the stalled tick
 * itself still says the GPU is busy and clears the timer. */
static void gov_sample(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in, struct gov_tick *k)
{
	g->zone_lead_mc = k->lead_mc;
	g->zone_lead_ok = k->lead_ok;
	if (k->t->zone_delta_mc && k->t->zone_lead_ms && !k->lead_ok) g->zone_lead_gaps++;
	zone_slope_sample(g, in, k->dt);
	rate_sample(g, in);		/* BD-281 */
	g->avg_permille = (g->avg_permille * 3u + k->busy + 2u) / 4u;
	if (in->ring_busy || k->busy >= BC250_DPM_ZONE_WORK_PERMILLE ||
	    in->sdma_permille >= BC250_DPM_ZONE_WORK_PERMILLE)
		g->zone_quiet_ms = 0;
	else if (in->dt_ms > BC250_DPM_MAX_DT_MS) g->zone_quiet_ms = BC250_DPM_CAP_MS_MAX;
	else g->zone_quiet_ms = add_ms(g->zone_quiet_ms, k->dt);
}

/* Thermal first: it bounds whatever the load asks for. cap_ms is the time since the cap last moved the clock's
 * bound, and the spacing of a hot re-entry's step is measured from it. Two changes deliberately leave it running:
 * the hot entry's clamp to the running clock, which lowers nothing, and the soft zone's own step down, which does
 * lower the bound but keeps its time in zone_ms instead - cap_ms spaces the first step of the 87 C backstop, and a
 * zone step 100 ms before the die crossed 87 C used to defer that step by a whole hot step (0.7.213 safety review,
 * finding 7). So cap_ms measures the changes the hot, critical and release rules make, not every change of
 * thermal_cap. */
static void gov_timers(struct bc250_dpm_governor *g, struct gov_tick *k)
{
	g->cap_ms = g->cap_ms > BC250_DPM_CAP_MS_MAX - k->dt ? BC250_DPM_CAP_MS_MAX : g->cap_ms + k->dt;
	g->raise_ms = g->raise_ms > BC250_DPM_CAP_MS_MAX - k->dt ? BC250_DPM_CAP_MS_MAX : g->raise_ms + k->dt;
	g->rate_ms = add_ms(g->rate_ms, k->dt);	/* BD-281 */
	g->high_ms = add_ms(g->high_ms, k->dt);
}

/* BD-228, the recall. Only bc250_dpm_recall_confirm sets a level; here the governor ages it and ends it. Each of
 * these ends it: another curve serial (the voltage the level ran with is not the one a return would get), a
 * running level above the confirmed one (the caller wrote g->level without a transaction, as a readback or the
 * unknown-clock sentinel does), and a tick whose dt_ms had to be clamped (the time that really passed is unknown,
 * the rule of zone_quiet_ms). While the clock runs at the confirmed level the window starts again. A thermal cap
 * under it, the end of the window, and a change of the threshold set put the running level in its place: a clock the
 * cap took down follows the released cap at the pace of the ramp as before, and only a drop of the load itself (a
 * stall, a loading screen) comes back at once. A change of the set is another load, so a higher level of the load
 * before it is gone. The running level stays: a compute client that works now and then must not take the recall from
 * a game that holds its clock. */
static void gov_recall_age(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
			   struct gov_tick *k)
{
	g->recall_used = 0;
	g->ramp_fast_used = 0;	/* BD-329 */
	if (g->recall_valid && (in->curve_serial != g->recall_serial || k->cur > g->recall_level ||
				in->dt_ms > BC250_DPM_MAX_DT_MS))
		bc250_dpm_recall_forget(g);
	if (g->recall_valid) {
		if (g->thermal_cap < g->recall_level || k->compute != k->compute_was) g->recall_level = k->cur;
		if (k->cur == g->recall_level) g->recall_ms = 0;
		else g->recall_ms = add_ms(g->recall_ms, k->dt);
		if (g->recall_ms >= BC250_DPM_RAMP_RECALL_MS) {
			g->recall_level = k->cur;
			g->recall_ms = 0;
		}
	}
}

/* Critical goes to the lowest level the cap may use (800 MHz since 0.7.205). A missing reading goes
 * to the lab floor instead: blind, the driver owns the one point this part is known to run at. That
 * rule is a clamp and never a raise: a cap already below the floor stays where it is. Up to 0.7.204
 * the cap could not be below the floor, so this was always a lowering; with the two thermal-only
 * points a bare "go to the floor" would let one blind tick undo every hot step the governor had
 * taken (the release rule, RELEASE_MC, is the only sanctioned way back up), and a flaky sensor would
 * walk the clock up and down through the warm zone. The stale reading the KMD leaves in the tick
 * when SmuReadTemperature fails may sit between RELEASE_MC and HOT_MC, where neither the warm zone
 * nor the clock transaction's own gate refuses a raise. */
static void gov_thermal_critical(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
				 struct gov_tick *k)
{
	unsigned int bottom = in->temperature_valid ? thermal_floor(g)
			    : (g->thermal_cap < BC250_DPM_FLOOR_LEVEL ? g->thermal_cap : BC250_DPM_FLOOR_LEVEL);

	if (g->thermal_cap != bottom || !g->hot) g->thermal_events++;
	if (g->thermal_cap != bottom) g->cap_ms = 0;
	g->thermal_cap = bottom;
	g->hot = 1;
	g->hot_ms = 0;
	g->release_ms = 0;
	g->soft_ms = 0;
	g->zone_ms = 0;
	/* A reading at or above CRITICAL_MC is inside the zone by definition, so the episode holds and no later
	 * tick clamps the cap to a clock a lull left. A missing reading says nothing about the die: the episode
	 * ends, and the clamp a later episode makes can lower nothing anyway, because this branch has already
	 * taken the cap to the lab floor or below. */
	g->zone = in->temperature_valid;
	k->thermal = in->temperature_valid ? BC250_DPM_THROTTLE_THERMAL_HARD : BC250_DPM_THROTTLE_SENSOR;
}

/* The 87 C backstop. */
static void gov_thermal_hot(struct bc250_dpm_governor *g, struct gov_tick *k)
{
	if (!g->hot) {
		/* One step below where the clock is now, whatever the load: at once when the cap last changed at
		 * least a hot step ago. A temperature hovering at 87 C enters again and again, and stepped once per
		 * crossing before 0.7.197 (BD-055); a re-entry inside the hot step only stops raises (the cap down
		 * to the clock, which lowers nothing) and its step follows a hot step after the last change.
		 *
		 * The step is measured from the clock a load could be running at (load_base), never from below
		 * the cap's own bottom. */
		unsigned int base = load_base(g, k->cur);
		g->hot = 1;
		g->hot_ms = 0;
		g->thermal_events++;
		if (g->thermal_cap >= base) {
			if (g->cap_ms >= k->t->hot_step_ms) {
				g->thermal_cap = base > thermal_floor(g) ? base - 1u : thermal_floor(g);
				g->cap_ms = 0;
			} else {
				g->thermal_cap = base;
				g->hot_ms = g->cap_ms;
			}
		}
	} else {
		g->hot_ms += k->dt;
		if (g->hot_ms >= k->t->hot_step_ms) {
			g->hot_ms = 0;
			if (g->thermal_cap > thermal_floor(g)) {
				/* One level per hot step, down to 800 MHz since 0.7.205 (the last two
				 * levels are below the lab floor). */
				g->thermal_cap--;
				g->cap_ms = 0;
			}
		}
	}
	g->release_ms = 0;
	g->soft_ms = 0;
	g->zone_ms = 0;
	g->zone = 1;			/* above HOT_MC is inside the zone: the episode holds under it */
	k->thermal = BC250_DPM_THROTTLE_THERMAL_SOFT;
}

/* The soft zone (0.7.213, BD-087, after session 436): the hot branch's shape at a lower threshold, on its own
 * timer, and on the lead reading. Entry and continue are split as they are there, and for a stronger reason
 * (0.7.213 safety review, finding 1).
 *
 * At entry the cap comes down once to the clock the GPU is running at, which lowers no clock. After that the
 * zone steps the CAP, one level per zone_step_ms, and never looks at cur again. A clamp written every tick
 * followed the load instead of the die: one lull inside the zone drops cur to the lab floor, the cap followed
 * it to 1000 and then stepped to 800, and nothing between the two thresholds raises the cap again, so the
 * lull cost the rest of the load every level it had won.
 *
 * The episode ends under the soft-release threshold, not under the zone's own (see gov_zone_off). Entering
 * again at every excursion over 86.0 C would clamp the cap to whatever clock the lull had left, which is the
 * same defect by another path.
 *
 * The step is measured from a clock a load could run at (load_base), never from under the cap's own bottom,
 * for the same reason as the hot branch.
 *
 * cap_ms is left alone, by both the clamp and the step: it spaces the hot branch's own first step, and a zone
 * step 100 ms before the die crossed 87 C used to defer that step by a whole hot step (finding 7). The zone
 * keeps its time in zone_ms; the backstop keeps its own. */
static void gov_zone_step(struct bc250_dpm_governor *g, struct gov_tick *k)
{
	unsigned int base = load_base(g, k->cur);

	g->hot = 0;
	g->hot_ms = 0;
	g->zone_ticks++;
	if (!g->zone) {
		g->zone = 1;
		g->zone_ms = 0;
		if (g->thermal_cap > base) g->thermal_cap = base;
	} else {
		g->zone_ms += k->dt;
		if (g->zone_ms >= k->t->zone_step_ms) {
			g->zone_ms = 0;
			if (g->thermal_cap > thermal_floor(g)) {
				g->thermal_cap--;
				g->zone_steps++;
			}
		}
	}
	g->release_ms = 0;
	g->soft_ms = 0;
	k->thermal = BC250_DPM_THROTTLE_THERMAL_ZONE;
}

/* Under every threshold that lowers the cap: the high-clock zone, then the two release rules. Exactly
 * one arm runs, and each arm that holds the cap clears the other arm's timer. */
static void gov_release_chain(struct bc250_dpm_governor *g, struct gov_tick *k)
{
	/* BD-281, the high-clock zone: under the soft zone's threshold, but with the cap above high_level. It steps the
	 * cap toward high_level on its own timer, the first step at once, and holds the release rules while the lead
	 * reading is in its band. Under high_level, and under the band, the rules below run as before. */
	if (high_on(g, k->t) && g->thermal_cap > g->high_level && k->teff >= (int)g->high_mc &&
	    zone_may_act(g)) {
		if (g->high_ms >= k->t->zone_step_ms) {
			g->high_ms = 0;
			g->thermal_cap--;
			g->high_steps++;
		}
		g->release_ms = 0;
		g->soft_ms = 0;
		k->high_zone = 1;
	} else if (g->thermal_cap >= g->high_level && g->thermal_cap < g->max_level &&
		   high_band(g, k->t, k->teff)) {
		/* The band: a release would take the cap above high_level, so it waits. */
		g->release_ms = 0;
		g->soft_ms = 0;
		g->high_holds++;
	} else if (k->teff < BC250_DPM_RELEASE_MC && g->thermal_cap < g->max_level) {
		/* The release rules read the lead temperature too (0.7.213): a cap that rises while the die is
		 * already climbing towards the zone is the one thing the search found no threshold can repair
		 * afterwards. */
		g->soft_ms = 0;
		g->release_ms += k->dt;
		if (g->release_ms >= BC250_DPM_RELEASE_STEP_MS) {
			g->release_ms = 0;
			g->thermal_cap++;
			g->cap_ms = 0;
		}
	} else if (k->t->soft_delta_mc && g->thermal_cap < g->max_level &&
		   k->teff < BC250_DPM_HOT_MC - (int)k->t->soft_delta_mc) {
		/* The soft release: held below the soft threshold for a whole step without a break, one level. A
		 * thermal change resets the hold (no step down happens below HOT_MC, and the paths above clear
		 * soft_ms), so a soft raise is at least soft_step_ms after any change of the cap. */
		g->release_ms = 0;
		g->soft_ms += k->dt;
		if (g->soft_ms >= k->t->soft_step_ms) {
			g->soft_ms = 0;
			g->thermal_cap++;
			g->cap_ms = 0;
			g->soft_releases++;
		}
	} else {
		g->release_ms = 0;
		g->soft_ms = 0;
	}
}

/* Under the soft zone's threshold: the episode may end, and the cap may rise again.
 *
 * The zone's episode ends where the cap may rise again (bc250_dpm_warm_mc), not at the zone's own threshold:
 * between the two the cap holds, and the episode holds with it, so an excursion back over the threshold
 * continues the same episode instead of clamping the cap to the clock a lull left (finding 1). The step timer
 * keeps its value across the hold band - a reading that dips under the threshold for one tick must neither
 * advance it nor start it again - and only an ended episode clears it.
 * A tick in which the zone's threshold is met but the GPU is idle lands here too (zone_may_act): the cap
 * holds, which is what the zone would do with nothing to take out. */
static void gov_zone_off(struct bc250_dpm_governor *g, struct gov_tick *k)
{
	g->hot = 0;
	g->hot_ms = 0;
	if (!k->t->zone_delta_mc || k->teff < bc250_dpm_warm_mc(k->t)) {
		g->zone = 0;
		g->zone_ms = 0;
	} else if (k->t->zone_delta_mc && k->teff >= bc250_dpm_zone_mc(k->t)) g->zone_idle_holds++;
	gov_release_chain(g, k);
	/* Between the release threshold in force and HOT the cap holds; it still names what holds the clock. */
	if (g->thermal_cap < g->max_level) k->thermal = BC250_DPM_THROTTLE_THERMAL_SOFT;
	if (k->high_zone) k->thermal = BC250_DPM_THROTTLE_THERMAL_ZONE;
}

/* The thermal chain, in the order the contract fixes. */
static void gov_thermal(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
			struct gov_tick *k)
{
	if (!in->temperature_valid || in->temperature_mc >= BC250_DPM_CRITICAL_MC)
		gov_thermal_critical(g, in, k);
	else if (in->temperature_mc >= BC250_DPM_HOT_MC)
		gov_thermal_hot(g, k);
	else if (k->t->zone_delta_mc && k->teff >= bc250_dpm_zone_mc(k->t) && zone_may_act(g))
		gov_zone_step(g, k);
	else
		gov_zone_off(g, k);
}

/* One confirmed rate step: from the lower of the cap and the running clock, RATE_LEVELS at once. */
static void gov_rate_step(struct bc250_dpm_governor *g, struct gov_tick *k)
{
	unsigned int base = load_base(g, k->cur);
	unsigned int from = g->thermal_cap < base ? g->thermal_cap : base;

	if (from > BC250_DPM_FLOOR_LEVEL) {
		unsigned int to = from > BC250_DPM_FLOOR_LEVEL + BC250_DPM_RATE_LEVELS ?
				  from - BC250_DPM_RATE_LEVELS : BC250_DPM_FLOOR_LEVEL;
		g->rate_cap_from = g->thermal_cap;
		g->rate_levels += g->thermal_cap - to;
		g->thermal_cap = to;
		g->rate_steps++;
		g->rate_ms = 0;
		g->release_ms = 0;
		g->soft_ms = 0;
		k->thermal = BC250_DPM_THROTTLE_THERMAL_ZONE;
	}
}

/* BD-281, the rate rule: after the thermal chain, so it acts at any reading from rate_from_mc up to the critical
 * rule, which has already put the cap at its bottom. It measures the raw readings, because a fast rise is in the
 * readings themselves; the lead extrapolates a slow one. It lowers the cap from the lower of the cap and the running
 * clock (never from under the thermal floor, as the hot rule), RATE_LEVELS at once, and not under the lab floor:
 * under it the 87 C backstop decides on the real reading. cap_ms stays as it is (finding 7 of the soft zone), and
 * the release timers start again, so no release follows a rate step in the same second. */
static void gov_rate_rule(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
			  struct gov_tick *k)
{
	g->rate_last_mc_per_s = 0;
	if (rate_on(g, k->t) && in->temperature_valid && in->temperature_mc < BC250_DPM_CRITICAL_MC &&
	    in->temperature_mc >= (int)g->rate_from_mc && zone_may_act(g)) {
		int rate_ok = 0;
		int rate = bc250_dpm_rate_mc_per_s(g, &rate_ok);
		g->rate_last_mc_per_s = rate_ok ? rate : 0;
		/* The rate has to hold for CONFIRM_MS without a break: a jump of one reading passes the threshold only while it
		 * sits near the middle of the window. */
		if (rate_ok && rate >= (int)g->rate_mc_per_s) g->rate_over_ms = add_ms(g->rate_over_ms, k->dt);
		else g->rate_over_ms = 0;
		if (g->rate_over_ms >= BC250_DPM_RATE_CONFIRM_MS && g->rate_ms >= BC250_DPM_RATE_STEP_MS)
			gov_rate_step(g, k);
	} else g->rate_over_ms = 0;
}

/* Two levels at once, over the sharp threshold. */
static void gov_power_sharp_step(struct bc250_dpm_governor *g, struct gov_tick *k)
{
	unsigned int bottom = thermal_floor(g);
	unsigned int base = load_base(g, k->cur);
	unsigned int from = g->power_cap_level < base ? g->power_cap_level : base;
	unsigned int next = from > bottom + 2u ? from - 2u : bottom;

	g->power_sharp_ms = 0;
	if (next < g->power_cap_level) {
		g->power_cap_level = next;
		g->power_steps++;
	}
}

/* One level at a time, over the ceiling itself, and never under the lab floor. */
static void gov_power_over_step(struct bc250_dpm_governor *g, struct gov_tick *k)
{
	unsigned int base = k->cur > BC250_DPM_FLOOR_LEVEL ? k->cur : BC250_DPM_FLOOR_LEVEL;
	unsigned int from = g->power_cap_level < base ? g->power_cap_level : base;

	g->power_over_ms = 0;
	if (from > BC250_DPM_FLOOR_LEVEL) {
		unsigned int next = from - 1u;
		if (next < g->power_cap_level) {
			g->power_cap_level = next;
			g->power_steps++;
		}
	}
}

/* The ceiling's answer to one fresh metrics reading: sharp over, over, release, or hold. */
static void gov_power_window(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
			     struct gov_tick *k)
{
	unsigned int p_mw = in->socket_power_avg_mw > in->socket_power_mw ? in->socket_power_avg_mw
									 : in->socket_power_mw;
	unsigned int cap_mw = k->t->power_cap_w * 1000u;
	unsigned int sharp_mw = cap_mw + BC250_DPM_POWER_CAP_SHARP_W * 1000u;
	unsigned int rel_mw = cap_mw > BC250_DPM_POWER_CAP_HYST_W * 1000u
				      ? cap_mw - BC250_DPM_POWER_CAP_HYST_W * 1000u
				      : 0u;

	if (p_mw > sharp_mw) {
		g->power_release_ms = 0;
		g->power_over_ms = 0;
		if (!g->idle) {
			g->power_sharp_ms = add_ms(g->power_sharp_ms, k->dt);
			if (g->power_sharp_ms >= BC250_DPM_POWER_CAP_SHARP_STEP_MS)
				gov_power_sharp_step(g, k);
		} else g->power_sharp_ms = 0;
	} else if (p_mw > cap_mw) {
		g->power_release_ms = 0;
		g->power_sharp_ms = 0;
		if (!g->idle) {
			g->power_over_ms = add_ms(g->power_over_ms, k->dt);
			if (g->power_over_ms >= BC250_DPM_POWER_CAP_STEP_MS)
				gov_power_over_step(g, k);
		} else g->power_over_ms = 0;
	} else if (p_mw <= rel_mw) {
		g->power_over_ms = 0;
		g->power_sharp_ms = 0;
		if (g->power_cap_level < g->max_level) {
			g->power_release_ms = add_ms(g->power_release_ms, k->dt);
			if (g->power_release_ms >= BC250_DPM_POWER_CAP_RELEASE_MS) {
				g->power_release_ms = 0;
				g->power_cap_level++;
				g->power_releases++;
			}
		} else g->power_release_ms = 0;
	} else {
		g->power_over_ms = 0;
		g->power_sharp_ms = 0;
		g->power_release_ms = 0;
	}
}

/* Opt-in software socket-power ceiling (Issue #48): tracks the 1 Hz SMU metrics table when tune.power_cap_w
 * is non-zero (60..150 W). Thermal rules remain independent and always take precedence when equal or tighter.
 * Stale/0 mW readings and clamped resume ticks hold the current cap cleanly without releasing or ratcheting. */
static void gov_power_cap(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
			  struct gov_tick *k)
{
	if (k->t->power_cap_w == 0u) {
		g->power_cap_level = g->max_level;
		g->power_over_ms = 0;
		g->power_sharp_ms = 0;
		g->power_release_ms = 0;
		g->power_active = 0;
		return;
	}
	if (g->power_cap_level > g->max_level) g->power_cap_level = g->max_level;
	if (in->dt_ms > BC250_DPM_MAX_DT_MS || !in->power_valid ||
	    (in->socket_power_mw == 0u && in->socket_power_avg_mw == 0u)) {
		g->power_over_ms = 0;
		g->power_sharp_ms = 0;
		g->power_release_ms = 0;
	} else {
		gov_power_window(g, in, k);
	}
	g->power_active = g->power_cap_level < g->max_level ? 1 : 0;
	if (g->recall_valid && g->power_active && g->power_cap_level < g->recall_level)
		g->recall_level = k->cur;
}

/* BD-329, the sustained raise (bc250_dpm.h): the band between the lowering threshold and up_permille holds a
 * level for ever when the load sits at the target share. The rule reads the mean busy share of a whole window
 * at one clock, not the average above: with ticks that swing by 100 permille around the mean, the average
 * dips under the target often enough that a hold on it rarely runs out. The window starts again at every
 * change of the clock, so it measures the load at the clock it would be raised from. The guard is the
 * lowering rule's own arithmetic: a raise whose landing share would be at or under down_permille is refused,
 * so the two cannot chase each other for any tune.
 *
 * The hold time is also the divisor of the window's mean, so the rule starts with the test that a hold
 * time of zero turns it off: that is the state of every governor until bc250_dpm_sustain_config sets one,
 * and of every governor whose caller refused a value. */
static void gov_sustain(struct bc250_dpm_governor *g, struct gov_tick *k)
{
	unsigned int mean, next;

	if (!g->sustain_hold_ms) return;
	if (k->cur != g->sustain_level) {
		g->sustain_level = k->cur;
		g->sustain_ms = 0;
		g->sustain_acc = 0;
	}
	g->sustain_ms = add_ms(g->sustain_ms, k->dt);
	g->sustain_acc = add_ms(g->sustain_acc, k->busy * k->dt);
	if (g->sustain_ms < g->sustain_hold_ms) return;
	mean = g->sustain_acc / g->sustain_ms;
	g->sustain_ms = 0;
	g->sustain_acc = 0;
	if (mean < k->t->target_permille) return;
	next = raise_level(k->cur, mean, k->t->target_permille, load_top(g->max_level));
	if (next <= k->cur) return;
	if ((unsigned long long)k->t->down_permille * bc250_dpm_level_mhz(next) <
	    (unsigned long long)mean * bc250_dpm_level_mhz(k->cur)) {
		k->want = next;
		g->sustain_raises++;
		g->sustain_used = 1;
	} else g->sustain_refusals++;
}

/* Above the thermal-ramp knee (70 C), non-fast-lane raises are rate-limited to RAMP_MIN_MS..RAMP_MAX_MS
 * (500..2000 ms per 50 MHz step) while down_hold_ms defaults to 200 ms. For an actively loaded GPU (at or above the
 * configured idle-leave threshold), scale the load-driven downshift hold to the ramp
 * interval (500..2000 ms) so brief CPU stalls do not ratchet the clock down faster than the ramp can recover
 * (and micro-dips in the 70..78 C fast-lane band do not churn SMU writes either). Dipping below
 * idle_leave_permille(g) restores t->down_hold_ms immediately on that tick so genuine idle
 * transitions remain fast and thermally conservative, and every thermal cap still acts with zero
 * added delay. */
static void gov_down_step(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
			  struct gov_tick *k)
{
	unsigned int down_hold = k->t->down_hold_ms;

	if (in->temperature_valid && in->temperature_mc >= BC250_DPM_RAMP_KNEE_MC &&
	    g->avg_permille >= idle_leave_permille(g)) {
		unsigned int ramp_hold = bc250_dpm_ramp_interval_ms(in->temperature_mc);
		if (ramp_hold > down_hold) down_hold = ramp_hold;
	}
	g->down_ms += k->dt;
	if (g->down_ms >= down_hold) {
		g->down_ms = 0;
		if (k->cur > BC250_DPM_FLOOR_LEVEL) k->want = k->cur - 1u;
	}
}

/* The load. */
static void gov_load(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in, struct gov_tick *k)
{
	g->sustain_used = 0;
	if (k->busy >= k->t->up_permille) {
		k->want = raise_level(k->cur, k->busy, k->t->target_permille, load_top(g->max_level));
		g->down_ms = 0;
	} else {
		gov_sustain(g, k);
		if (k->want == k->cur && g->avg_permille < k->t->down_permille)
			gov_down_step(g, in, k);
		else g->down_ms = 0;
	}
	/* The load's own answer never goes under the lab floor: the two levels below it are the thermal cap's
	 * alone (0.7.205). cur is below the floor only while that cap holds it there, and the cap is applied
	 * further down anyway, so this changes nothing but what the telemetry calls the load's demand. */
	if (k->want < BC250_DPM_FLOOR_LEVEL) k->want = BC250_DPM_FLOOR_LEVEL;
	g->want = k->want;
}

/* The limits, in the order that names the reason. SetStablePowerState asks for the lab floor, and since
 * 0.7.205 a thermal cap below it still wins (a profiler's request for one steady clock is no reason to
 * raise a hot part); up to 0.7.204 the cap could not be lower, so this changes nothing else.
 * When the opt-in software socket-power ceiling is active, eff_cap = min(thermal_limit, power_limit)
 * and thermal always wins attribution on ties or when hard/sensor clamps apply. */
static void gov_limits(struct bc250_dpm_governor *g, struct gov_tick *k)
{
	unsigned int thermal_limit = g->thermal_cap < g->max_level ? g->thermal_cap : g->max_level;
	unsigned int power_limit = g->power_active ? g->power_cap_level : g->max_level;

	/* The runtime floor lifts what the load asks for; the limits below still bound it. want stays the
	 * load's own answer, so the telemetry shows what the governor would do without the floor. */
	k->target = k->want;
	if (k->target < k->floor) {
		k->target = k->floor;
		g->floor_ticks++;
	}

	g->throttle = BC250_DPM_THROTTLE_NONE;
	k->limit = thermal_limit <= power_limit ? thermal_limit : power_limit;
	if (g->stable) {
		k->target = BC250_DPM_FLOOR_LEVEL;
		g->throttle = BC250_DPM_THROTTLE_STABLE;
	}
	if (k->target > k->limit) {
		/* Thermal always wins attribution when tighter or tied, or when the sensor is gone / critical. */
		if (thermal_limit <= power_limit || k->thermal == BC250_DPM_THROTTLE_THERMAL_HARD ||
		    k->thermal == BC250_DPM_THROTTLE_SENSOR) {
			if (g->thermal_cap < g->max_level || k->thermal == BC250_DPM_THROTTLE_THERMAL_HARD ||
			    k->thermal == BC250_DPM_THROTTLE_SENSOR)
				g->throttle = k->thermal != BC250_DPM_THROTTLE_NONE ? k->thermal
										   : BC250_DPM_THROTTLE_THERMAL_SOFT;
			else g->throttle = BC250_DPM_THROTTLE_MAX_SETTING;
		} else {
			g->throttle = BC250_DPM_THROTTLE_POWER_CAP;
		}
		k->target = k->limit;
	}
}

/* The thermal ramp (RAMP_KNEE_MC up to WARM_MC, 0.7.203): a raise goes one level at most, and only a ramp interval
 * after the last raise. Like the warm zone it bounds every raise (load, runtime floor, the clock following a released
 * cap) and lowers nothing. A step that returned a raise starts the interval again, also when the caller's
 * transaction then failed: the retry waits, which is the safe side. Below the knee raise_ms still counts, so a raise
 * at 74.9 C spaces the next one at 75 C. A stalled tick counts as MAX_DT_MS, as everywhere. */
static void gov_ramp(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in, struct gov_tick *k)
{
	unsigned int ramp = g->raise_ms >= bc250_dpm_ramp_interval_ms(in->temperature_mc) ? k->cur + 1u
											  : k->cur;
	/* BD-329, the fast lane (bc250_dpm.h): under the BD-281 rules' own thresholds a raise goes to high_level at
	 * once. target is already bounded by the cap, the ceiling, the warm zone and the high-clock band. */
	unsigned int lane_top = ramp_fast_top(g);

	if (ramp_fast(g, k->t, in, k->teff) && k->cur < lane_top) {
		unsigned int fast = k->target < lane_top ? k->target : lane_top;
		if (fast > ramp) {
			ramp = fast;
			g->ramp_fast_raises++;
			g->ramp_fast_used = 1;
		}
	}
	/* BD-228: a return to the level held within the recall window is free; a raise above it keeps the ramp.
	 * The warm zone, which runs before this rule, has already held any raise at or above its threshold, and
	 * target is bounded by the thermal cap and the ceiling, so this widens nothing that those rules refuse. */
	if (g->recall_valid && g->recall_ms < BC250_DPM_RAMP_RECALL_MS && g->recall_level > ramp) {
		unsigned int back = k->target < g->recall_level ? k->target : g->recall_level;
		if (back > ramp) {
			g->recall_ramp = ramp;
			ramp = back;
			g->recall_raises++;
			g->recall_used = 1;
		}
	}
	if (k->target > ramp) {
		k->target = ramp;
		g->throttle = BC250_DPM_THROTTLE_THERMAL_RAMP;
		g->ramp_holds++;
	}
}

/* The warm zone (from WARM_MC, 0.7.200; 87 C = HOT_MC since 0.7.204): no raise of clock or voltage, the level holds;
 * a lowering, and the paths above, act as below it. It comes last, so it bounds a raise from the load and from the
 * runtime floor alike, and it names the reason when it is what holds the level. From HOT_MC up the hot cap already
 * holds the target at or below the running level (a step down, or the clamp of a re-entry), so there the rule is a
 * backstop that never fires; before 0.7.204 it ended at HOT_MC. The soft release threshold (HOT_MC minus 0.5 to
 * 4.5 C) now always lies under WARM_MC, so a released cap is followed at the ramp's pace. The cap's timing (cap_ms,
 * soft_ms) does not depend on this zone.
 * Since 0.7.213 the threshold is bc250_dpm_warm_mc(): HOT_MC with the soft zone off, and the soft-release
 * threshold (83.0 C by default) with it on, read with the zone's lead. So the clock stops rising exactly where
 * the cap stops rising, and from the zone's own threshold up it has been held for 3 C already. */
static void gov_warm_and_ramp(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
			      struct gov_tick *k)
{
	if (k->teff >= bc250_dpm_warm_mc(k->t) && k->target > k->cur) {
		k->target = k->cur;
		g->throttle = BC250_DPM_THROTTLE_THERMAL_WARM;
		g->warm_holds++;
	}
	/* BD-281: in the high-clock zone's band the clock does not rise above high_level, as the cap does not. A cap at
	 * the ceiling with the die at 79.5 C would otherwise let the load raise to 2000 MHz for the zone to take back at
	 * 80 C. A raise up to high_level, and every lowering, stay as they are. */
	if (k->target > k->cur && k->target > g->high_level && high_band(g, k->t, k->teff)) {
		k->target = k->cur > g->high_level ? k->cur : g->high_level;
		g->throttle = BC250_DPM_THROTTLE_THERMAL_WARM;
		g->high_holds++;
	}
	if (k->target > k->cur && in->temperature_mc >= BC250_DPM_RAMP_KNEE_MC)
		gov_ramp(g, in, k);
}

/* The idle state (0.7.207: 500 MHz while the lab does not work). It is a
 * lowering below the lab floor, so it comes after the limits and replaces the warm zone and the ramp,
 * which bound raises only. Three outcomes:
 *   in idle          the idle point, whatever the load wanted, and never above the limits
 *   leaving idle     at least the lab floor (bounded by the limits), this tick, not one level at a time
 *   neither          the warm zone and the ramp as before
 * The exit is not bounded by the warm zone or the ramp on purpose: every point under the lab floor is
 * 820 mV, so the return raises no voltage, and the lab floor is the one operating point this part is known
 * to run at, so the rules that keep a hot part from gaining voltage have nothing to refuse here. The
 * condition is "the state held this clock", not "the clock is under the thermal floor": the idle point can
 * be the thermal floor itself (a configured DpmIdleMHz, or the fallback after the firmware refused 500 MHz),
 * and the thermal cap can hold the clock at the same level, where the ramp's bound must stay. cur under the
 * cap's own bottom belongs to no cap, so the floor goes in there whether or not an episode just ended: an
 * administrator's own request, or a point the cap lost (bc250_dpm_subfloor_refused), does not walk back up
 * through 600 and 700 MHz one ramp interval at a time.
 *
 * Exit latency: this tick's detection plus the caller's SMU transaction. The tick is
 * BC250_DPM_TICK_MS (25 ms) and the transaction's two messages measure in single milliseconds, so the first
 * work of a burst runs some 25 to 35 ms at the idle point. Neither figure is a bound: the governor's thread
 * is an ordinary system thread, the period is relative to the end of the previous tick, DpmPause holds its
 * lock across a power transition, and a raise re-reads the clock up to BC250_CLOCK_SETTLE_READS times with
 * BC250_CLOCK_SETTLE_US between the reads (50 ms if the firmware reports the clock on its way). Nothing has
 * measured the figure on the hardware yet; BC250_DPM_MAX_DT_MS is the clamp this policy puts on dt_ms and
 * says nothing about the real period. */
static void gov_idle_or_ramp(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
			     struct gov_tick *k)
{
	int left = 0;			/* the idle state ended in this tick; this rule alone reads it */

	if (idle_step(g, in, k->busy, k->dt, &left)) {
		/* Never above the limits: the thermal cap's lowest level is the thermal floor, so a cap holding a hot
		 * part at 800 MHz wins over a configured idle point of 900. */
		k->target = g->idle_level < k->limit ? g->idle_level : k->limit;
		g->throttle = BC250_DPM_THROTTLE_IDLE;
	} else if (k->cur < BC250_DPM_FLOOR_LEVEL && (left || k->cur < thermal_floor(g))) {
		/* The hardware sits below the lab floor and no rule claims the point any more: the lab floor, or the
		 * limits when they are lower (a critical reading caps at 800 MHz). The governor goes on from there at
		 * the next tick, where cur is the floor and every rule reads as it always did. */
		k->idle_exit = 1;
		k->target = BC250_DPM_FLOOR_LEVEL < k->limit ? BC250_DPM_FLOOR_LEVEL : k->limit;
		if (k->target < g->want && g->throttle == BC250_DPM_THROTTLE_NONE)
			g->throttle = BC250_DPM_THROTTLE_IDLE;
	} else {
		gov_warm_and_ramp(g, in, k);
	}
}

unsigned int bc250_dpm_step(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in)
{
	struct gov_tick tick;
	struct gov_tick *k = &tick;

	memset(k, 0, sizeof(*k));
	gov_derive(g, in, k);
	gov_compute_set(g, in, k);
	gov_sample(g, in, k);
	gov_timers(g, k);
	gov_recall_age(g, in, k);
	gov_thermal(g, in, k);
	gov_rate_rule(g, in, k);
	gov_power_cap(g, in, k);
	gov_load(g, in, k);
	gov_limits(g, k);
	gov_idle_or_ramp(g, in, k);
	/* A return from a point below the lab floor to the floor does not start the ramp's interval again: it adds
	 * no voltage, and treating it as a raise would make the first real raise after every idle episode wait a
	 * ramp interval above the knee. Same condition as the branch above, so a cap-driven 800 or 900 MHz keeps
	 * the ramp's timing. */
	if (k->target > k->cur && !(k->idle_exit && k->target <= BC250_DPM_FLOOR_LEVEL))
		g->raise_ms = 0;
	return k->target;
}

void bc250_dpm_commit(struct bc250_dpm_governor *g, unsigned int level)
{
	if (level > BC250_DPM_OC_TOP_LEVEL) level = BC250_DPM_OC_TOP_LEVEL;
	if (level > g->level) g->raises++;
	else if (level < g->level) g->lowers++;
	g->level = level;
}

void bc250_dpm_recall_confirm(struct bc250_dpm_governor *g, unsigned int level, unsigned int serial)
{
	if (level > BC250_DPM_OC_TOP_LEVEL) level = BC250_DPM_OC_TOP_LEVEL;
	/* A lower level under the same curve keeps the higher one and its age: that is the drop a return goes back from. */
	if (g->recall_valid && serial == g->recall_serial && level < g->recall_level) return;
	g->recall_valid = 1;
	g->recall_serial = serial;
	g->recall_level = level;
	g->recall_ms = 0;
}

void bc250_dpm_recall_forget(struct bc250_dpm_governor *g)
{
	g->recall_valid = 0;
	g->recall_level = 0;
	g->recall_ms = BC250_DPM_CAP_MS_MAX;
}

unsigned int bc250_dpm_recall_revoke(struct bc250_dpm_governor *g, unsigned int target)
{
	if (g->recall_used) {
		g->recall_used = 0;
		g->recall_revokes++;
		if (target > g->recall_ramp) target = g->recall_ramp;
	}
	bc250_dpm_recall_forget(g);
	return target;
}

int bc250_joint_relaxed(unsigned int before_mhz, unsigned int after_mhz)
{
	return before_mhz != 0u && (after_mhz == 0u || after_mhz > before_mhz);
}

enum bc250_dpm_session_action bc250_dpm_session_step(struct bc250_dpm_session *s, unsigned int level,
						     unsigned int dt_ms)
{
	if (level > BC250_DPM_FLOOR_LEVEL) {
		s->floor_ms = 0;
		return s->marked ? BC250_DPM_SESSION_NONE : BC250_DPM_SESSION_SET;
	}
	if (!s->marked) return BC250_DPM_SESSION_NONE;
	s->floor_ms += dt_ms > BC250_DPM_MAX_DT_MS ? BC250_DPM_MAX_DT_MS : dt_ms;
	return s->floor_ms >= BC250_DPM_SESSION_CLEAR_MS ? BC250_DPM_SESSION_CLEAR : BC250_DPM_SESSION_NONE;
}

int bc250_dpm_session_ends_clean(const struct bc250_dpm_session *s, unsigned int level)
{
	return s->marked && level <= BC250_DPM_FLOOR_LEVEL;
}

unsigned int bc250_dpm_system_down_target(unsigned int target, int system_down)
{
	return system_down && target > BC250_DPM_FLOOR_LEVEL ? BC250_DPM_FLOOR_LEVEL : target;
}

/* ---- the joint power arm (C62, 0.7.216.7) ------------------------------------------------------ */

void bc250_joint_init(struct bc250_joint *j)
{
	memset(j, 0, sizeof(*j));
	j->reason = BC250_JOINT_FREE;
}

void bc250_joint_read(const struct bc250_dpm_governor *g, const struct bc250_dpm_input *in,
		      struct bc250_joint_input *out)
{
	/* The threshold the soft release raises the cap under; with the soft release off, the hot cap's own release. */
	int release_mc = g->tune.soft_delta_mc ? (int)BC250_DPM_HOT_MC - (int)g->tune.soft_delta_mc
					       : BC250_DPM_RELEASE_MC;
	int valid = in->temperature_valid ? 1 : 0;
	int clamped = g->thermal_cap < g->max_level;
	int thermal_throttle = g->throttle == BC250_DPM_THROTTLE_THERMAL_SOFT ||
			       g->throttle == BC250_DPM_THROTTLE_THERMAL_HARD ||
			       g->throttle == BC250_DPM_THROTTLE_THERMAL_WARM ||
			       g->throttle == BC250_DPM_THROTTLE_THERMAL_ZONE;
	int power_clamped = g->tune.power_cap_w != 0u && g->power_cap_level < g->max_level;
	int power_throttle = g->throttle == BC250_DPM_THROTTLE_POWER_CAP;
	memset(out, 0, sizeof(*out));
	out->busy_permille = g->avg_permille;
	out->blind = !valid;
	out->power_constrained = (power_clamped || power_throttle) ? 1 : 0;
	out->heat = valid && (g->hot || g->zone || thermal_throttle ||
			      (clamped && in->temperature_mc >= release_mc));
	out->cool = valid && !clamped && !g->hot && !g->zone && !out->power_constrained &&
		    in->temperature_mc < (int)BC250_DPM_HOT_MC - BC250_JOINT_COOL_DELTA_MC;
	out->dt_ms = in->dt_ms > BC250_DPM_MAX_DT_MS ? BC250_DPM_MAX_DT_MS : in->dt_ms;
}

static void joint_clear(struct bc250_joint *j)
{
	if (j->cap_mhz) j->releases++;
	j->cap_mhz = 0;
	j->bound_ms = j->free_ms = j->step_ms = j->cool_ms = 0;
}

void bc250_joint_reset(struct bc250_joint *j)
{
	joint_clear(j);
	j->reason = BC250_JOINT_FREE;
}

unsigned int bc250_joint_step(struct bc250_joint *j, const struct bc250_joint_input *in)
{
	unsigned int dt = in->dt_ms > BC250_DPM_MAX_DT_MS ? BC250_DPM_MAX_DT_MS : in->dt_ms;
	int bound = in->busy_permille >= BC250_JOINT_BOUND_PERMILLE;
	int free_gpu = in->busy_permille < BC250_JOINT_FREE_PERMILLE;

	if (!in->cpu_ready) {
		joint_clear(j);
		j->reason = BC250_JOINT_NO_CPU;
		return 0;
	}
	if (in->base_mhz <= BC250_JOINT_MIN_MHZ) {
		joint_clear(j);
		j->reason = BC250_JOINT_NO_ROOM;
		return 0;
	}
	/* The base moved under the cap (the operator's own limit came down): the cap has nothing left to do. */
	if (j->cap_mhz && j->cap_mhz >= in->base_mhz) {
		joint_clear(j);
		j->reason = BC250_JOINT_FREE;
		return 0;
	}
	/* No reading: neither "hot" nor "cool" can be judged, so nothing moves and no timer runs. */
	if (in->blind) {
		j->reason = BC250_JOINT_BLIND;
		return j->cap_mhz;
	}
	if (!j->cap_mhz) {
		if (bound && (in->heat || in->power_constrained)) {
			j->bound_ms = add_ms(j->bound_ms, dt);
			if (j->bound_ms < BC250_JOINT_ENGAGE_MS) {
				j->reason = BC250_JOINT_WAIT;
				return 0;
			}
			j->cap_mhz = in->base_mhz - BC250_JOINT_STEP_MHZ;
			if (j->cap_mhz < BC250_JOINT_MIN_MHZ || in->base_mhz < BC250_JOINT_MIN_MHZ + BC250_JOINT_STEP_MHZ)
				j->cap_mhz = BC250_JOINT_MIN_MHZ;
			j->bound_ms = j->free_ms = j->step_ms = j->cool_ms = 0;
			j->engages++;
			j->steps_down++;
			j->reason = BC250_JOINT_CAPPING;
			return j->cap_mhz;
		}
		/* Hysteresis band (FREE_PERMILLE..BOUND_PERMILLE - 1) while still thermally or power constrained:
		 * decay bound_ms by dt instead of resetting to zero on a single 25 ms preemption or present dip.
		 * A genuine free GPU (< FREE_PERMILLE) or cleared heat/power constraint resets bound_ms at once. */
		if (!free_gpu && (in->heat || in->power_constrained) && j->bound_ms > 0u) {
			j->bound_ms = j->bound_ms > dt ? j->bound_ms - dt : 0u;
			j->reason = j->bound_ms ? BC250_JOINT_WAIT : BC250_JOINT_FREE;
			return 0;
		}
		j->bound_ms = 0;
		j->reason = BC250_JOINT_FREE;
		return 0;
	}
	/* Capped. The GPU is not the bottleneck any more: the whole cap goes, after FREE_MS of it. */
	if (free_gpu) {
		j->step_ms = j->cool_ms = 0;
		j->free_ms = add_ms(j->free_ms, dt);
		if (j->free_ms >= BC250_JOINT_FREE_MS) {
			joint_clear(j);
			j->reason = BC250_JOINT_FREE;
			return 0;
		}
		j->reason = BC250_JOINT_HOLD;
		return j->cap_mhz;
	}
	j->free_ms = 0;
	if (bound && (in->heat || in->power_constrained)) {
		j->cool_ms = 0;
		j->step_ms = add_ms(j->step_ms, dt);
		if (j->step_ms >= BC250_JOINT_STEP_MS && j->cap_mhz > BC250_JOINT_MIN_MHZ) {
			j->cap_mhz = j->cap_mhz - BC250_JOINT_MIN_MHZ < BC250_JOINT_STEP_MHZ ? BC250_JOINT_MIN_MHZ
							: j->cap_mhz - BC250_JOINT_STEP_MHZ;
			j->step_ms = 0;
			j->steps_down++;
			j->reason = BC250_JOINT_CAPPING;
			return j->cap_mhz;
		}
		j->reason = BC250_JOINT_HOLD;
		return j->cap_mhz;
	}
	if (in->heat || in->power_constrained) {
		/* Hysteresis band while still constrained (free_gpu already returned above): decay step_ms by dt
		 * instead of resetting to zero, and do not count cool time while constrained. */
		j->step_ms = j->step_ms > dt ? j->step_ms - dt : 0u;
		j->cool_ms = 0;
		j->reason = BC250_JOINT_HOLD;
		return j->cap_mhz;
	}
	j->step_ms = 0;
	if (in->cool) {
		j->cool_ms = add_ms(j->cool_ms, dt);
		if (j->cool_ms >= BC250_JOINT_COOL_MS) {
			j->cool_ms = 0;
			if (in->base_mhz - j->cap_mhz <= BC250_JOINT_STEP_MHZ) {
				joint_clear(j);
				j->reason = BC250_JOINT_FREE;
				return 0;
			}
			j->cap_mhz += BC250_JOINT_STEP_MHZ;
			j->steps_up++;
			j->reason = BC250_JOINT_RAISING;
			return j->cap_mhz;
		}
	} else j->cool_ms = 0;
	j->reason = BC250_JOINT_HOLD;
	return j->cap_mhz;
}
