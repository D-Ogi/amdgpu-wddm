/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Coupled pure-integer Q10 state-space GPU/CPU DPM governor.
 *
 * Zero floating-point types or operations anywhere in this translation unit.
 * Safe under WDK /kernel and clang -mgeneral-regs-only.
 */
#include <string.h>
#include "bc250_dpm_ss.h"

static unsigned int add_ms(unsigned int acc, unsigned int dt)
{
	if (acc >= BC250_DPM_CAP_MS_MAX || dt >= BC250_DPM_CAP_MS_MAX - acc)
		return BC250_DPM_CAP_MS_MAX;
	return acc + dt;
}

static unsigned int sub_ms(unsigned int acc, unsigned int dt)
{
	return acc > dt ? acc - dt : 0u;
}

static int clamp_int(int v, int lo, int hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

static unsigned int clamp_u32(unsigned int v, unsigned int lo, unsigned int hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

static unsigned int thermal_floor(const struct bc250_dpm_ss *s)
{
	return s->subfloor_refused ? BC250_DPM_FLOOR_LEVEL : BC250_DPM_THERMAL_FLOOR_LEVEL;
}

static unsigned int load_top(unsigned int max_level)
{
	unsigned int top = max_level > BC250_DPM_OC_TOP_LEVEL ? BC250_DPM_OC_TOP_LEVEL : max_level;
	return top < BC250_DPM_FLOOR_LEVEL ? BC250_DPM_FLOOR_LEVEL : top;
}

/* OLS slope in mC/s over a circular ring of (t_ms, temp_mc) samples. Returns 1 if valid and fresh vs now_ms. */
static int ols_slope_mc_s(const int *temps, const unsigned long long *times,
			  unsigned int head, unsigned int count, unsigned int cap,
			  unsigned int min_samples, unsigned int min_span_ms,
			  unsigned int max_span_ms, unsigned long long now_ms, int *out_slope_mc_s)
{
	unsigned int oldest, newest, i;
	unsigned long long t0, span;
	long long sx = 0, sy = 0, sxx = 0, sxy = 0, n, num, den;

	*out_slope_mc_s = 0;
	if (count < min_samples || count > cap)
		return 0;
	oldest = (head + cap - count) % cap;
	newest = (head + cap - 1u) % cap;
	if (times[newest] <= times[oldest])
		return 0;
	t0 = times[oldest];
	if (now_ms < t0 || now_ms - t0 > (unsigned long long)max_span_ms)
		return 0;
	span = times[newest] - t0;
	if (span < (unsigned long long)min_span_ms || span > (unsigned long long)max_span_ms)
		return 0;

	n = (long long)count;
	for (i = 0u; i < count; i++) {
		unsigned int idx = (oldest + i) % cap;
		long long x = (long long)(times[idx] - t0);
		long long y = (long long)temps[idx];
		sx += x;
		sy += y;
		sxx += x * x;
		sxy += x * y;
	}
	den = n * sxx - sx * sx;
	if (den <= 0)
		return 0;
	num = n * sxy - sx * sy;
	/* Multiply by 1000 for mC/s with overflow guard via scaling if large. */
	{
		long long slope;
		if (num > 900000000000000ll || num < -900000000000000ll)
			slope = (num / den) * 1000ll;
		else
			slope = (num * 1000ll) / den;
		if (slope > 100000ll) slope = 100000ll;
		else if (slope < -100000ll) slope = -100000ll;
		*out_slope_mc_s = (int)slope;
	}
	return 1;
}

static void reset_rings(struct bc250_dpm_ss *s)
{
	s->rate_head = 0u;
	s->rate_count = 0u;
	s->rate_over_ms = 0u;
	s->slope_head = 0u;
	s->slope_count = 0u;
	s->slope_acc_ms = 0u;
}

static void record_rings(struct bc250_dpm_ss *s, int tctl_mc, int tctl_valid, unsigned int dt)
{
	s->clock_ms += (unsigned long long)dt;

	if (!tctl_valid)
		return;

	/* 1 s fast rate ring: sample every tick. */
	s->rate_mc[s->rate_head] = tctl_mc;
	s->rate_ms_ring[s->rate_head] = s->clock_ms;
	s->rate_head = (s->rate_head + 1u) % BC250_DPM_RATE_TICKS;
	if (s->rate_count < BC250_DPM_RATE_TICKS)
		s->rate_count++;

	/* 5 s slow slope ring: one slot every BC250_DPM_ZONE_SLOPE_SLOT_MS (250 ms). */
	s->slope_acc_ms = add_ms(s->slope_acc_ms, dt);
	if (s->slope_count == 0u || s->slope_acc_ms >= BC250_DPM_ZONE_SLOPE_SLOT_MS) {
		s->slope_acc_ms = 0u;
		s->slope_mc[s->slope_head] = tctl_mc;
		s->slope_ms[s->slope_head] = s->clock_ms;
		s->slope_head = (s->slope_head + 1u) % BC250_DPM_ZONE_SLOPE_SLOTS;
		if (s->slope_count < BC250_DPM_ZONE_SLOPE_SLOTS)
			s->slope_count++;
	}
}

int bc250_dpm_ss_alpha_q10(int tctl_mc, int tgfx_mc, int tgfx_valid,
			   unsigned int p_gfx_mw, unsigned int p_cpu_mw, int power_valid)
{
	int dT, a_temp, alpha;

	/* Fail-closed to raw Tctl when Tgfx is unavailable. */
	if (!tgfx_valid)
		return BC250_DPM_SS_ALPHA_MAX_Q10;

	/* Near the 87 C safety wall, converge unconditionally to 1.0 (1024). */
	if (tctl_mc >= 86500)
		return BC250_DPM_SS_ALPHA_MAX_Q10;

	{
		long long diff = (long long)tctl_mc - (long long)tgfx_mc;
		if (diff <= 0ll) dT = 0;
		else if (diff > 1000000ll) dT = 1000000;
		else dT = (int)diff;
	}

	/* Base thermal attribution from Tgfx and thermal split dT = Tctl - Tgfx. */
	if (tgfx_mc >= 81000 || dT <= 2000) {
		a_temp = BC250_DPM_SS_ALPHA_MAX_Q10;
	} else if (tgfx_mc <= 75000 && dT >= 6000) {
		a_temp = BC250_DPM_SS_ALPHA_MIN_Q10;
	} else {
		/* Compute temperature-driven weight (75..81 C) and split-driven weight (6..2 C), take max. */
		int w_tgfx = BC250_DPM_SS_ALPHA_MIN_Q10;
		int w_dt = BC250_DPM_SS_ALPHA_MIN_Q10;
		if (tgfx_mc > 75000)
			w_tgfx = BC250_DPM_SS_ALPHA_MIN_Q10 + ((tgfx_mc - 75000) * 768) / 6000;
		if (dT < 6000)
			w_dt = BC250_DPM_SS_ALPHA_MIN_Q10 + ((6000 - dT) * 768) / 4000;
		a_temp = w_tgfx > w_dt ? w_tgfx : w_dt;
		a_temp = clamp_int(a_temp, BC250_DPM_SS_ALPHA_MIN_Q10, BC250_DPM_SS_ALPHA_MAX_Q10);
	}

	alpha = a_temp;

	/* Conservative power-rail cross-check: catches sudden GPU load before 1 Hz Tgfx rises. */
	if (power_valid) {
		unsigned long long p_sum = (unsigned long long)p_gfx_mw + (unsigned long long)p_cpu_mw;
		if (p_sum >= 20000ull) {
			int a_pwr = (int)(((unsigned long long)p_gfx_mw << 10) / p_sum);
			int blend;
			a_pwr = clamp_int(a_pwr, BC250_DPM_SS_ALPHA_MIN_Q10, BC250_DPM_SS_ALPHA_MAX_Q10);
			blend = (a_temp + a_pwr) >> 1;
			if (blend > alpha)
				alpha = blend;
		}
	}

	/* Hard wall convergence over [84500..86500] mC -> ramp linearly to 1024. */
	if (tctl_mc > 84500) {
		int wall = BC250_DPM_SS_ALPHA_MIN_Q10 + ((tctl_mc - 84500) * 768) / 2000;
		int ramp = alpha + (((BC250_DPM_SS_ALPHA_MAX_Q10 - alpha) * (tctl_mc - 84500)) / 2000);
		alpha = ramp > wall ? ramp : wall;
	}

	return clamp_int(alpha, BC250_DPM_SS_ALPHA_MIN_Q10, BC250_DPM_SS_ALPHA_MAX_Q10);
}

/*
 * 5 x 4 bilinear ceiling manifold in Q10 fraction of [thermal_floor .. max_level] (where 1024 = 100% of range).
 * Rows: teff_gpu_mc at { 74000, 78000, 82000, 85000, 87000 } mC.
 * Cols: p_margin_mw at { 0, 15000, 35000, 60000 } mW below active eff_power_cap_mw.
 *
 * Monotone non-increasing with temperature and monotone non-decreasing with power headroom.
 */
static const int k_lut_t[BC250_DPM_SS_LUT_T_N] = { 74000, 78000, 82000, 85000, 87000 };
static const unsigned int k_lut_p[BC250_DPM_SS_LUT_P_N] = { 0u, 15000u, 35000u, 60000u };
static const int k_lut_frac_q10[BC250_DPM_SS_LUT_T_N][BC250_DPM_SS_LUT_P_N] = {
	/* T = 74 C */ {  640,  896, 1024, 1024 },
	/* T = 78 C */ {  576,  832,  960, 1024 },
	/* T = 82 C */ {  448,  704,  896,  960 },
	/* T = 85 C */ {  256,  512,  704,  768 },
	/* T = 87 C */ {    0,  192,  256,  256 },
};

unsigned int bc250_dpm_ss_manifold_cap(int teff_gpu_mc, unsigned int p_margin_mw,
				       unsigned int t_floor, unsigned int max_level)
{
	unsigned int ti = 0u, pi = 0u;
	long long t_clamped, p_clamped;
	long long dx0, dx1, dy0, dy1, span_x, span_y;
	long long v00, v10, v01, v11, frac_q10;
	unsigned int range, level;

	if (max_level <= t_floor)
		return t_floor;

	t_clamped = clamp_int(teff_gpu_mc, k_lut_t[0], k_lut_t[BC250_DPM_SS_LUT_T_N - 1u]);
	p_clamped = (long long)clamp_u32(p_margin_mw, k_lut_p[0], k_lut_p[BC250_DPM_SS_LUT_P_N - 1u]);

	while (ti + 2u < BC250_DPM_SS_LUT_T_N && t_clamped > (long long)k_lut_t[ti + 1u])
		ti++;
	while (pi + 2u < BC250_DPM_SS_LUT_P_N && p_clamped > (long long)k_lut_p[pi + 1u])
		pi++;

	span_x = (long long)k_lut_t[ti + 1u] - (long long)k_lut_t[ti];
	span_y = (long long)k_lut_p[pi + 1u] - (long long)k_lut_p[pi];
	dx0 = t_clamped - (long long)k_lut_t[ti];
	dx1 = (long long)k_lut_t[ti + 1u] - t_clamped;
	dy0 = p_clamped - (long long)k_lut_p[pi];
	dy1 = (long long)k_lut_p[pi + 1u] - p_clamped;

	v00 = (long long)k_lut_frac_q10[ti][pi];
	v10 = (long long)k_lut_frac_q10[ti + 1u][pi];
	v01 = (long long)k_lut_frac_q10[ti][pi + 1u];
	v11 = (long long)k_lut_frac_q10[ti + 1u][pi + 1u];

	frac_q10 = (v00 * dx1 * dy1 + v10 * dx0 * dy1 + v01 * dx1 * dy0 + v11 * dx0 * dy0) / (span_x * span_y);
	if (frac_q10 < 0) frac_q10 = 0;
	if (frac_q10 > BC250_DPM_SS_Q10_ONE) frac_q10 = BC250_DPM_SS_Q10_ONE;

	range = max_level - t_floor;
	level = t_floor + (unsigned int)(((unsigned long long)range * (unsigned long long)frac_q10 + 512ull) >> 10);
	return clamp_u32(level, t_floor, max_level);
}

void bc250_dpm_ss_init(struct bc250_dpm_ss *s, unsigned int max_level)
{
	unsigned int top = load_top(max_level);
	memset(s, 0, sizeof(*s));
	s->level = BC250_DPM_FLOOR_LEVEL;
	s->max_level = top;
	s->thermal_cap = top;
	s->power_cap_level = top;
	s->throttle = BC250_DPM_THROTTLE_NONE;
	bc250_dpm_tune_default(&s->tune);
	s->compute_on = 1;
	s->compute_up = BC250_DPM_COMPUTE_UP_PERMILLE;
	s->compute_target = BC250_DPM_COMPUTE_TARGET_PERMILLE;
	s->compute_down = BC250_DPM_COMPUTE_DOWN_PERMILLE;
	s->idle_on = 1;
	s->idle_level = (unsigned int)bc250_dpm_level_of(BC250_DPM_IDLE_MHZ);
	s->idle_hold_ms = BC250_DPM_IDLE_HOLD_MS;
	s->idle_busy_permille = BC250_DPM_IDLE_BUSY_PERMILLE;
	s->idle_leave_permille = BC250_DPM_IDLE_LEAVE_PERMILLE;
	s->zone_quiet_ms = BC250_DPM_CAP_MS_MAX;
	s->cap_ms = BC250_DPM_CAP_MS_MAX;
	s->raise_ms = BC250_DPM_CAP_MS_MAX;
	s->rate_cool_ms = BC250_DPM_CAP_MS_MAX;
	s->cpu_cap_mhz = 0u;
	s->joint_reason = BC250_JOINT_FREE;
	s->last_alpha_q10 = BC250_DPM_SS_ALPHA_MAX_Q10;
	s->last_want = BC250_DPM_FLOOR_LEVEL;
}

void bc250_dpm_ss_idle_leave(struct bc250_dpm_ss *s)
{
	if (s->idle) {
		s->idle = 0;
		s->idle_exits++;
	}
	s->idle_quiet_ms = 0u;
	s->idle_work_accum = 0ull;
	s->idle_work_ms = 0u;
}

void bc250_dpm_ss_pause(struct bc250_dpm_ss *s)
{
	bc250_dpm_ss_idle_leave(s);
	reset_rings(s);
	bc250_dpm_ss_reset_cpu_cap(s);
}

void bc250_dpm_ss_sync_config(struct bc250_dpm_ss *s, const struct bc250_dpm_governor *g)
{
	unsigned int top = load_top(g->max_level);
	unsigned int t_floor;
	unsigned int old_power_cap_w = s->tune.power_cap_w;
	s->max_level = top;
	s->subfloor_refused = g->subfloor_ok ? 0 : 1;
	t_floor = thermal_floor(s);
	if (s->thermal_cap > top) s->thermal_cap = top;
	if (s->thermal_cap < t_floor) s->thermal_cap = t_floor;
	if (s->power_cap_level > top) s->power_cap_level = top;
	if (s->power_cap_level < t_floor) s->power_cap_level = t_floor;
	s->tune = g->tune;
	if (s->tune.power_cap_w != old_power_cap_w) {
		s->power_cap_level = top;
		s->power_step_ms = 0u;
		s->power_rel_ms = 0u;
	}
	s->stable = g->stable;
	s->compute_on = g->compute.on;
	s->compute_up = g->compute.up_permille;
	s->compute_target = g->compute.target_permille;
	s->compute_down = g->compute.down_permille;
	s->idle_on = g->idle_on ? 1 : 0;
	s->idle_level = g->idle_on ? g->idle_level : BC250_DPM_FLOOR_LEVEL;
	s->idle_hold_ms = g->idle_hold_ms;
	s->idle_busy_permille = g->idle_busy_permille;
	s->idle_leave_permille = g->idle_leave_permille;
	if (!g->idle_on || !g->idle) {
		s->idle = 0;
		s->idle_quiet_ms = 0u;
		s->idle_work_accum = 0ull;
		s->idle_work_ms = 0u;
	}
}

void bc250_dpm_ss_set_level(struct bc250_dpm_ss *s, unsigned int level)
{
	s->level = level > BC250_DPM_OC_TOP_LEVEL ? BC250_DPM_OC_TOP_LEVEL : level;
}

void bc250_dpm_ss_reset_cpu_cap(struct bc250_dpm_ss *s)
{
	s->cpu_cap_mhz = 0u;
	s->joint_reason = BC250_JOINT_FREE;
	s->cpu_engage_ms = 0u;
	s->cpu_step_ms = 0u;
	s->cpu_free_ms = 0u;
	s->cpu_cool_ms = 0u;
}

/* Compute next lower CPU cap step in MHz, bounded below by BC250_JOINT_MIN_MHZ. */
static unsigned int step_cpu_down(unsigned int current_cap, unsigned int base_mhz, unsigned int step_mhz)
{
	unsigned int start = current_cap ? current_cap : base_mhz;
	if (base_mhz <= BC250_JOINT_MIN_MHZ)
		return 0u;
	if (start <= BC250_JOINT_MIN_MHZ + step_mhz)
		return BC250_JOINT_MIN_MHZ;
	return start - step_mhz;
}

/* Compute next higher CPU cap step in MHz; returns 0 (uncapped) once >= base_mhz. */
static unsigned int step_cpu_up(unsigned int current_cap, unsigned int base_mhz, unsigned int step_mhz)
{
	if (!current_cap || current_cap + step_mhz >= base_mhz)
		return 0u;
	return current_cap + step_mhz;
}

/*
 * The facts of one tick.
 *
 * The first group is derived once, before any rule runs. The second is what the rules decide, in the
 * order of the chain below; each rule's own comment names what it decides. Nothing here outlives the
 * tick, and no rule writes a field of the first group after ss_attribution has run.
 *
 * The step clears the whole structure before the first rule, and seven fields depend on it: slow_ok,
 * fast_ok, dtctl_slow and dtctl_fast stay clear on a tick with no die reading, and that zero is what the
 * tick reports as its two slopes; rate_shed_cpu and power_shed_both stay clear on every tick that neither
 * rule marks; idle_left stays clear on every tick that no idle episode ends in. A reader who replaces
 * that clear with an initializer of the named fields alone, or drops it as work a 25 ms tick does not
 * need, changes what those fields report.
 */
struct ss_tick {
	unsigned int	dt;			/* dt_ms, clamped to BC250_DPM_MAX_DT_MS */
	unsigned int	busy;			/* busy_permille, clamped to 1000 */
	unsigned int	cur;			/* the running level, clamped to the table */
	unsigned int	t_floor;		/* the lowest level a cap may use now */
	unsigned int	top;			/* the highest level the load may name */
	unsigned int	floor;			/* the runtime floor, never under the lab floor */
	unsigned int	up_pm, target_pm, down_pm;	/* the three load thresholds in force */
	int		compute;		/* the compute set governs this tick */
	int		tctl_mc;		/* the raw die reading */
	int		tgfx_mc;		/* the GFX reading, or tctl_mc when it is unavailable */
	int		fast_ok, slow_ok;	/* the 1 s and the 5 s OLS fit are valid */
	int		dtctl_fast, dtctl_slow;	/* and their slopes in mC/s */
	int		alpha_q10;		/* the GPU's share of the thermal split, Q10 */
	int		teff_gpu, teff_tctl;	/* the attributed and the raw effective temperatures */
	unsigned int	eff_power_cap_mw;	/* the active socket-power ceiling */
	unsigned int	p_margin_mw;		/* the headroom under it */
	unsigned int	manifold_cap;		/* the bilinear ceiling of this tick */
	unsigned int	cpu_cap_before;		/* the CPU cap at the head of the tick */

	unsigned int	throttle;		/* the reason the clock is where it is */
	unsigned int	limit;			/* min(top, thermal_cap, power_cap_level) */
	unsigned int	want;			/* what the load asked for */
	unsigned int	target;			/* the level this tick requests */
	int		rate_shed_cpu;		/* the transient shed goes to the CPU as well */
	int		power_shed_both;	/* the socket power is over its ceiling */
	int		idle_left;		/* an idle episode ended in this tick */
};

/* The clamped inputs, the floors and the ceiling of this tick, and the two caps brought back inside
 * them: a caller writes level, stable and subfloor_refused by hand, and an escape may write a tune. */
static void ss_derive(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	k->dt = in->dt_ms > BC250_DPM_MAX_DT_MS ? BC250_DPM_MAX_DT_MS : in->dt_ms;
	k->busy = in->busy_permille > 1000u ? 1000u : in->busy_permille;
	k->cur = s->level > BC250_DPM_OC_TOP_LEVEL ? BC250_DPM_OC_TOP_LEVEL : s->level;
	k->t_floor = thermal_floor(s);
	k->top = load_top(s->max_level);
	k->floor = s->tune.floor_level < k->top ? s->tune.floor_level : k->top;
	k->tctl_mc = in->tctl_mc;
	k->tgfx_mc = in->tgfx_valid ? in->tgfx_mc : in->tctl_mc;
	k->throttle = BC250_DPM_THROTTLE_NONE;
	k->cpu_cap_before = s->cpu_cap_mhz;

	if (k->floor < BC250_DPM_FLOOR_LEVEL)
		k->floor = BC250_DPM_FLOOR_LEVEL;
	if (s->thermal_cap < k->t_floor)
		s->thermal_cap = k->t_floor;
	if (s->thermal_cap > k->top)
		s->thermal_cap = k->top;
	if (s->power_cap_level < k->t_floor)
		s->power_cap_level = k->t_floor;
	if (s->power_cap_level > k->top)
		s->power_cap_level = k->top;
}

/* The compute threshold set of this tick: it replaces the three load thresholds and nothing else. */
static void ss_compute_set(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	k->compute = s->compute_on && in->compute_contexts != 0u;
	s->compute_contexts = in->compute_contexts;
	if (k->compute && !s->compute_set)
		s->compute_entries++;
	s->compute_set = k->compute;
	if (k->compute)
		s->compute_ticks++;
	k->up_pm = k->compute ? s->compute_up : s->tune.up_permille;
	k->target_pm = k->compute ? s->compute_target : s->tune.target_permille;
	k->down_pm = k->compute ? s->compute_down : s->tune.down_permille;
}

/* The two OLS windows, measured BEFORE this tick's reading joins them (a consistent full-window fit,
 * checked against clock_ms). A stalled or post-sleep tick discards the prior windows instead of
 * compressing an unbounded gap. */
static void ss_measure(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	if (in->dt_ms > BC250_DPM_MAX_DT_MS)
		reset_rings(s);

	if (in->tctl_valid) {
		k->slow_ok = ols_slope_mc_s(s->slope_mc, s->slope_ms, s->slope_head, s->slope_count,
					    BC250_DPM_ZONE_SLOPE_SLOTS, BC250_DPM_ZONE_SLOPE_SLOTS, 1000u,
					    BC250_DPM_ZONE_SLOPE_MAX_SPAN_MS, s->clock_ms, &k->dtctl_slow);
		k->fast_ok = ols_slope_mc_s(s->rate_mc, s->rate_ms_ring, s->rate_head, s->rate_count,
					    BC250_DPM_RATE_TICKS, BC250_DPM_RATE_TICKS,
					    500u, BC250_DPM_RATE_MAX_SPAN_MS, s->clock_ms, &k->dtctl_fast);
	}
	record_rings(s, k->tctl_mc, in->tctl_valid, k->dt);
}

/* Dual-rate GPU busy EMA and CPU busy EMA. The CPU sample falls back to the VDDCR_VDD rail power and
 * then to a neutral share, because neither C0 residency nor rail power is always there. */
static void ss_busy_ema(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	unsigned int cpu_busy_sample;

	s->gpu_busy_fast = (s->gpu_busy_fast + k->busy + 1u) / 2u;
	s->gpu_busy_slow = (s->gpu_busy_slow * 7u + k->busy + 4u) / 8u;

	if (in->cpu_c0_valid) {
		cpu_busy_sample = in->cpu_c0_permille > 1000u ? 1000u : in->cpu_c0_permille;
	} else if (in->power_valid && in->p_cpu_mw > 0u) {
		/* Fallback estimate from VDDCR_VDD rail power (0..45 W mapped to 0..1000 permille). */
		unsigned long long est = ((unsigned long long)in->p_cpu_mw * 1000ull) / 45000ull;
		cpu_busy_sample = est > 1000ull ? 1000u : (unsigned int)est;
	} else {
		cpu_busy_sample = 500u; /* neutral when neither C0 nor rail power is available */
	}
	s->cpu_busy_slow = (s->cpu_busy_slow * 7u + cpu_busy_sample + 4u) / 8u;
}

/* GPU activity gate for thermal zone actions (matches scalar quiet gate), and the saturating timers
 * the thermal rules space their steps with. */
static void ss_work_gate(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	int gpu_work = (in->ring_busy || k->busy >= BC250_DPM_ZONE_WORK_PERMILLE ||
			in->sdma_permille >= BC250_DPM_ZONE_WORK_PERMILLE);

	if (gpu_work)
		s->zone_quiet_ms = 0u;
	else if (in->dt_ms > BC250_DPM_MAX_DT_MS)
		s->zone_quiet_ms = BC250_DPM_CAP_MS_MAX;
	else
		s->zone_quiet_ms = add_ms(s->zone_quiet_ms, k->dt);

	s->cap_ms = add_ms(s->cap_ms, k->dt);
	s->raise_ms = add_ms(s->raise_ms, k->dt);
	s->rate_cool_ms = add_ms(s->rate_cool_ms, k->dt);
}

/* Active power ceiling: unconditional 270 W PSU backstop, tightened by optional user power_cap_w. */
static void ss_power_margin(const struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			    struct ss_tick *k)
{
	k->eff_power_cap_mw = BC250_DPM_SS_PSU_GUARD_MW;
	if (s->tune.power_cap_w >= BC250_DPM_POWER_CAP_MIN_W &&
	    s->tune.power_cap_w <= BC250_DPM_POWER_CAP_MAX_W) {
		unsigned int user_mw = s->tune.power_cap_w * 1000u;
		if (user_mw < k->eff_power_cap_mw)
			k->eff_power_cap_mw = user_mw;
	}
	if (in->power_valid) {
		k->p_margin_mw = in->p_socket_mw < k->eff_power_cap_mw
			       ? k->eff_power_cap_mw - in->p_socket_mw : 0u;
	} else {
		k->p_margin_mw = 60000u; /* assume full power headroom when metrics are unavailable */
	}
}

/* Layer 2 attribution and effective temperatures, then the bilinear ceiling they select. */
static void ss_attribution(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	int lead_raw_mc = 0, lead_gpu_mc = 0;
	int t_gpu_ctrl;

	k->alpha_q10 = bc250_dpm_ss_alpha_q10(k->tctl_mc, k->tgfx_mc, in->tgfx_valid,
					      in->p_gfx_mw, in->p_cpu_mw, in->power_valid);
	s->last_alpha_q10 = k->alpha_q10;

	if (k->slow_ok && s->tune.zone_lead_ms > 0u && k->dtctl_slow > 40) {
		long long raw = ((long long)k->dtctl_slow * (long long)s->tune.zone_lead_ms) / 1000ll;
		if (raw < 0ll) raw = 0ll;
		if (raw > (long long)BC250_DPM_ZONE_LEAD_MAX_MC) raw = (long long)BC250_DPM_ZONE_LEAD_MAX_MC;
		lead_raw_mc = (int)raw;
		lead_gpu_mc = (int)(((long long)lead_raw_mc * (long long)k->alpha_q10) / 1024ll);
	}
	{
		long long diff_mc = (long long)k->tctl_mc - (long long)k->tgfx_mc;
		long long scaled = (diff_mc * (long long)k->alpha_q10) / 1024ll;
		t_gpu_ctrl = k->tgfx_mc + (int)scaled;
	}
	k->teff_gpu = t_gpu_ctrl + lead_gpu_mc;
	k->teff_tctl = k->tctl_mc + lead_raw_mc;
	s->last_teff_gpu_mc = k->teff_gpu;

	k->manifold_cap = bc250_dpm_ss_manifold_cap(k->teff_gpu, k->p_margin_mw, k->t_floor, k->top);
}

/* Layer 1, the non-bypassable safety envelope: a blind sensor or 90 C drops the cap to the bottom at
 * once. A blind tick keeps a cap that is already under the lab floor, because nothing may raise the
 * clock while the die temperature is unknown. */
static void ss_safety_envelope(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			       struct ss_tick *k)
{
	unsigned int bottom = in->tctl_valid ? k->t_floor
			    : (s->thermal_cap < BC250_DPM_FLOOR_LEVEL ? s->thermal_cap : BC250_DPM_FLOOR_LEVEL);

	if (s->thermal_cap != bottom || !s->hot)
		s->thermal_events++;
	if (s->thermal_cap != bottom)
		s->cap_ms = 0u;
	s->thermal_cap = bottom;
	s->hot = 1;
	s->hot_ms = 0u;
	s->soft_ms = 0u;
	s->zone_ms = 0u;
	s->zone = in->tctl_valid;
	k->throttle = in->tctl_valid ? BC250_DPM_THROTTLE_THERMAL_HARD : BC250_DPM_THROTTLE_SENSOR;
}

/* Unconditional 87 C hot backstop: clamps GPU regardless of Tgfx or alpha. */
static void ss_hot_backstop(struct bc250_dpm_ss *s, struct ss_tick *k)
{
	unsigned int base = k->cur > k->t_floor ? k->cur : k->t_floor;

	if (!s->hot) {
		s->hot = 1;
		s->hot_ms = 0u;
		s->thermal_events++;
		if (s->thermal_cap >= base) {
			if (s->cap_ms >= s->tune.hot_step_ms) {
				s->thermal_cap = base > k->t_floor ? base - 1u : k->t_floor;
				s->cap_ms = 0u;
			} else {
				s->thermal_cap = base;
				s->hot_ms = s->cap_ms;
			}
		}
	} else {
		s->hot_ms = add_ms(s->hot_ms, k->dt);
		if (s->hot_ms >= s->tune.hot_step_ms) {
			s->hot_ms = 0u;
			if (s->thermal_cap > k->t_floor) {
				s->thermal_cap--;
				s->cap_ms = 0u;
			}
		}
	}
	s->soft_ms = 0u;
	s->zone_ms = 0u;
	s->zone = 1;
	k->throttle = BC250_DPM_THROTTLE_THERMAL_SOFT;
}

/* One confirmed proportional transient shed: the GPU's attributed share goes to the clock cap, and
 * the rest is handed to the CPU allocator through rate_shed_cpu. */
static void ss_rate_shed_apply(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			       struct ss_tick *k)
{
	int total_shed = 6 + ((k->dtctl_fast - (int)BC250_DPM_RATE_MC_PER_S) * 4) / 500;
	unsigned int gpu_shed;

	total_shed = clamp_int(total_shed, 6, (int)BC250_DPM_RATE_LEVELS);
	if (in->tgfx_valid && k->tgfx_mc < 75000 && k->tctl_mc < 84000 && k->alpha_q10 <= 512) {
		/* Pure CPU spike (low GPU attribution): do not slam GPU; route shed to CPU. */
		gpu_shed = 0u;
	} else {
		gpu_shed = (unsigned int)((total_shed * k->alpha_q10 + 512) >> 10);
	}
	if (gpu_shed > 0u) {
		unsigned int base = k->cur < s->thermal_cap ? k->cur : s->thermal_cap;
		unsigned int next_cap = base > k->t_floor + gpu_shed ? base - gpu_shed : k->t_floor;
		if (next_cap < s->thermal_cap) {
			s->rate_cap_from = s->thermal_cap;
			s->rate_levels += s->thermal_cap - next_cap;
			s->thermal_cap = next_cap;
			s->rate_steps++;
			s->rate_last_mc_per_s = k->dtctl_fast;
			k->throttle = BC250_DPM_THROTTLE_THERMAL_ZONE;
		}
	}
	if (k->alpha_q10 < 768 || s->gpu_busy_slow >= BC250_JOINT_BOUND_PERMILLE)
		k->rate_shed_cpu = 1;
	s->rate_over_ms = 0u;
	s->rate_cool_ms = 0u;
}

/* Proportional coupled transient rate shed (confirmed for 500 ms >= 1500 mC/s from >= 80 C). */
static void ss_rate_shed(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	if (k->fast_ok && k->tctl_mc >= (int)BC250_DPM_RATE_FROM_MC &&
	    k->dtctl_fast >= (int)BC250_DPM_RATE_MC_PER_S &&
	    s->zone_quiet_ms < BC250_DPM_ZONE_QUIET_MS) {
		s->rate_over_ms = add_ms(s->rate_over_ms, k->dt);
		if (s->rate_over_ms >= BC250_DPM_RATE_CONFIRM_MS &&
		    s->rate_cool_ms >= BC250_DPM_RATE_STEP_MS)
			ss_rate_shed_apply(s, in, k);
	} else {
		s->rate_over_ms = sub_ms(s->rate_over_ms, k->dt);
	}
}

/* Slew thermal_cap smoothly toward bilinear manifold_cap. */
static void ss_manifold_slew_down(struct bc250_dpm_ss *s, struct ss_tick *k)
{
	unsigned int step_ms = s->tune.zone_step_ms ? s->tune.zone_step_ms : BC250_DPM_ZONE_STEP_MS;
	unsigned int gap = s->thermal_cap - k->manifold_cap;
	/* Faster slew when manifold_cap is well below current thermal_cap. */
	unsigned int eff_step_ms = gap >= 4u ? (step_ms / 2u) : step_ms;

	if (eff_step_ms < BC250_DPM_HOT_STEP_MS)
		eff_step_ms = BC250_DPM_HOT_STEP_MS;
	s->zone = 1;
	s->zone_ticks++;
	s->soft_ms = 0u;
	s->zone_ms = add_ms(s->zone_ms, k->dt);
	if (s->zone_ms >= eff_step_ms) {
		unsigned int drop = gap >= 6u ? 2u : 1u;
		s->zone_ms = 0u;
		s->thermal_cap = s->thermal_cap > k->manifold_cap + drop ? s->thermal_cap - drop
									 : k->manifold_cap;
		s->zone_steps++;
		if (k->throttle == BC250_DPM_THROTTLE_NONE)
			k->throttle = BC250_DPM_THROTTLE_THERMAL_ZONE;
	}
}

/* Smooth upward release: 500 ms below 80 C, scaling linearly to 2000 ms at 83 C. */
static void ss_manifold_release(struct bc250_dpm_ss *s, struct ss_tick *k)
{
	unsigned int rel_ms;

	if (k->teff_gpu <= 80000)
		rel_ms = 500u;
	else
		rel_ms = 500u + (unsigned int)(((long long)(k->teff_gpu - 80000) * 1500ll) / 3000ll);
	s->zone = 0;
	s->zone_ms = 0u;
	s->soft_ms = add_ms(s->soft_ms, k->dt);
	if (s->soft_ms >= rel_ms) {
		s->soft_ms = 0u;
		s->thermal_cap++;
	}
}

/* The cap tracks the manifold: down while it is lower and the GPU is working, up while it is higher
 * and the die is under 83 C, and otherwise it holds and only the zone flag follows the temperature. */
static void ss_manifold_track(struct bc250_dpm_ss *s, struct ss_tick *k)
{
	if (k->manifold_cap < s->thermal_cap && s->zone_quiet_ms < BC250_DPM_ZONE_QUIET_MS) {
		ss_manifold_slew_down(s, k);
	} else if (s->thermal_cap < k->top && k->manifold_cap > s->thermal_cap && k->teff_gpu < 83000) {
		ss_manifold_release(s, k);
	} else {
		s->zone_ms = 0u;
		s->soft_ms = 0u;
		if (k->teff_gpu < 83000)
			s->zone = 0;
		else if (s->zone)
			s->zone_ticks++;
	}
}

/* Layers 1 and 2 of the thermal chain, in the order the contract fixes: the safety envelope, the
 * 87 C backstop, and below it the proportional shed followed by the ceiling manifold. */
static void ss_thermal(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	if (!in->tctl_valid || k->tctl_mc >= BC250_DPM_CRITICAL_MC) {
		ss_safety_envelope(s, in, k);
	} else if (k->tctl_mc >= BC250_DPM_HOT_MC) {
		ss_hot_backstop(s, k);
	} else {
		/* Below 87 C: Layer 2 proportional rate shedding + bilinear ceiling manifold. */
		s->hot = 0;
		s->hot_ms = 0u;
		ss_rate_shed(s, in, k);
		ss_manifold_track(s, k);
	}
}

/* One step down of the socket-power ceiling: twice as fast and twice as deep from 15 W over. */
static void ss_power_cap_step(struct bc250_dpm_ss *s, struct ss_tick *k, unsigned int excess_mw)
{
	unsigned int drop = excess_mw >= 15000u ? 2u : 1u;
	unsigned int cur_eff = (k->cur < k->t_floor || s->idle) ? s->power_cap_level : k->cur;
	unsigned int base = cur_eff < s->power_cap_level ? cur_eff : s->power_cap_level;
	unsigned int next_pcap = base > k->t_floor + drop ? base - drop : k->t_floor;

	s->power_step_ms = 0u;
	if (next_pcap < s->power_cap_level) {
		s->power_cap_level = next_pcap;
		s->power_events++;
	}
}

/* Hard PSU / User Socket Power Cap Loop (active even when user power_cap_w == 0 via 270 W PSU guard). */
static void ss_power_cap(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	if (in->power_valid && in->p_socket_mw > k->eff_power_cap_mw) {
		unsigned int excess_mw = in->p_socket_mw - k->eff_power_cap_mw;
		k->power_shed_both = 1;
		s->power_rel_ms = 0u;
		s->power_step_ms = add_ms(s->power_step_ms, k->dt);
		if (s->power_step_ms >= (excess_mw >= 15000u ? 250u : 500u))
			ss_power_cap_step(s, k, excess_mw);
	} else if (in->power_valid && s->power_cap_level < k->top &&
		   in->p_socket_mw + (BC250_DPM_POWER_CAP_HYST_W * 1000u) <= k->eff_power_cap_mw) {
		s->power_step_ms = 0u;
		s->power_rel_ms = add_ms(s->power_rel_ms, k->dt);
		if (s->power_rel_ms >= 1000u) {
			s->power_rel_ms = 0u;
			s->power_cap_level++;
			s->power_releases++;
		}
	} else {
		s->power_step_ms = 0u;
		s->power_rel_ms = 0u;
	}
}

/* One tick inside the idle state: the fast exit on a busy sample, and the slow exit on the mean of a
 * trailing window of the hold time. */
static void ss_idle_hold(struct bc250_dpm_ss *s, struct ss_tick *k, unsigned int idle_busy)
{
	if (idle_busy >= BC250_DPM_IDLE_EXIT_PERMILLE) {
		s->idle_fast_exits++;
		bc250_dpm_ss_idle_leave(s);
		k->idle_left = 1;
		return;
	}
	s->idle_work_ms = add_ms(s->idle_work_ms, k->dt);
	s->idle_work_accum += (unsigned long long)idle_busy * k->dt;
	if (s->idle_work_accum >= (unsigned long long)s->idle_leave_permille * s->idle_hold_ms) {
		s->idle_slow_exits++;
		bc250_dpm_ss_idle_leave(s);
		k->idle_left = 1;
		return;
	}
	if (s->idle_work_ms >= s->idle_hold_ms) {
		s->idle_work_ms = 0u;
		s->idle_work_accum = 0ull;
	}
	s->idle_total_ms = add_ms(s->idle_total_ms, k->dt);
}

/* One tick outside the idle state: a quiet window of the hold time whose mean stays under the entry
 * share opens an episode. Any ring work or any clock above the lab floor restarts the window. */
static void ss_idle_watch(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k,
			  unsigned int idle_busy)
{
	if (in->ring_busy || k->cur > BC250_DPM_FLOOR_LEVEL) {
		s->idle_quiet_ms = 0u;
		s->idle_work_accum = 0ull;
		return;
	}
	s->idle_quiet_ms = add_ms(s->idle_quiet_ms, k->dt);
	s->idle_work_accum += (unsigned long long)idle_busy * k->dt;
	if (s->idle_quiet_ms >= s->idle_hold_ms) {
		int too_busy = s->idle_work_accum >
			       (unsigned long long)s->idle_busy_permille * s->idle_quiet_ms;
		s->idle_quiet_ms = 0u;
		s->idle_work_accum = 0ull;
		if (!too_busy) {
			s->idle = 1;
			s->idle_entries++;
			s->idle_work_ms = 0u;
		}
	}
}

/* Idle state handling (500 MHz desktop hold, mirroring bc250_dpm.c window mean & fast/slow exits). */
static void ss_idle_tick(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	unsigned int idle_busy = k->busy >= in->sdma_permille ? k->busy : in->sdma_permille;
	int idle_enabled = s->idle_on && !s->subfloor_refused && !s->hot &&
			   s->idle_level < BC250_DPM_FLOOR_LEVEL && k->floor == BC250_DPM_FLOOR_LEVEL &&
			   in->tctl_valid && k->tctl_mc < BC250_DPM_HOT_MC;

	if (!idle_enabled) {
		if (s->idle) {
			bc250_dpm_ss_idle_leave(s);
			k->idle_left = 1;
		} else {
			s->idle_quiet_ms = 0u;
			s->idle_work_accum = 0ull;
			s->idle_work_ms = 0u;
		}
	} else if (s->idle) {
		ss_idle_hold(s, k, idle_busy);
	} else {
		ss_idle_watch(s, in, k, idle_busy);
	}
}

/* What the load asks for: the faster of the two busy averages against the thresholds in force, scaled
 * so the clock lands near the target share, and a down step only after the hold time. */
static unsigned int ss_demand(struct bc250_dpm_ss *s, struct ss_tick *k, unsigned int base_cur)
{
	unsigned int cur_mhz = bc250_dpm_level_mhz(base_cur);
	unsigned int demand_busy = s->gpu_busy_fast > s->gpu_busy_slow ? s->gpu_busy_fast : s->gpu_busy_slow;
	unsigned int eff_target_pm = k->target_pm ? k->target_pm : 1u;
	unsigned int want = base_cur;

	if (demand_busy >= k->up_pm) {
		unsigned int want_mhz = (unsigned int)(((unsigned long long)cur_mhz * demand_busy +
							eff_target_pm / 2u) / eff_target_pm);
		int lv;
		if (want_mhz <= cur_mhz)
			want_mhz = cur_mhz + BC250_CLOCK_STEP_MHZ;
		/* Round up to 50 MHz grid. */
		want_mhz = ((want_mhz + BC250_CLOCK_STEP_MHZ - 1u) / BC250_CLOCK_STEP_MHZ) *
			   BC250_CLOCK_STEP_MHZ;
		if (want_mhz > bc250_dpm_level_mhz(k->top))
			want_mhz = bc250_dpm_level_mhz(k->top);
		lv = bc250_dpm_level_of(want_mhz);
		want = lv >= 0 ? (unsigned int)lv : k->top;
		if (want <= base_cur && base_cur < k->top)
			want = base_cur + 1u;
		s->down_ms = 0u;
	} else if (s->gpu_busy_slow < k->down_pm && base_cur > k->floor) {
		unsigned int hold_ms = s->tune.down_hold_ms ? s->tune.down_hold_ms : BC250_DPM_DOWN_HOLD_MS;
		s->down_ms = add_ms(s->down_ms, k->dt);
		if (s->down_ms >= hold_ms) {
			s->down_ms = 0u;
			want = base_cur - 1u;
		}
	} else {
		s->down_ms = 0u;
	}
	return want;
}

/* Smooth thermal-margin raise envelope: the thinner the margin under 87 C, the smaller and the rarer
 * the step up. It only ever lowers the target that the limit already allowed. */
static void ss_raise_envelope(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			      struct ss_tick *k)
{
	int margin_mc = in->tctl_valid ? (BC250_DPM_HOT_MC - k->teff_gpu) : 0;
	unsigned int fast_top = (unsigned int)bc250_dpm_level_of(BC250_DPM_RAMP_FAST_TOP_MHZ);

	if (!in->tctl_valid || k->tctl_mc >= BC250_DPM_HOT_MC || margin_mc < 2000) {
		/* < 2 C margin (teff_gpu >= 85 C) or hot/blind: hold, zero raises. */
		k->target = k->cur;
		if (k->throttle == BC250_DPM_THROTTLE_NONE)
			k->throttle = BC250_DPM_THROTTLE_THERMAL_WARM;
	} else if (margin_mc >= 9000) {
		/* >= 9 C margin (teff_gpu <= 78 C): fast jump up to 1800 MHz, then +1/500 ms. */
		if (k->cur < fast_top) {
			unsigned int cap_jump = k->target < fast_top ? k->target : fast_top;
			k->target = cap_jump;
		} else if (s->raise_ms < 500u) {
			k->target = k->cur;
		} else {
			k->target = k->cur + 1u;
		}
	} else if (margin_mc >= 5000) {
		/* 5..9 C margin: +2 levels / 500 ms. */
		if (s->raise_ms < 500u) {
			k->target = k->cur;
		} else {
			unsigned int max_step = k->cur + 2u;
			if (k->target > max_step)
				k->target = max_step;
		}
	} else {
		/* 2..5 C margin: +1 level / 1000..2000 ms linear. */
		unsigned int interval = 1000u +
			(unsigned int)(((long long)(5000 - margin_mc) * 1000ll) / 3000ll);
		if (s->raise_ms < interval)
			k->target = k->cur;
		else
			k->target = k->cur + 1u;
	}
}

/* The target of a tick that is neither held stable nor idle. */
static void ss_target_active(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			     struct ss_tick *k)
{
	unsigned int base_cur = k->cur < k->floor ? k->floor : k->cur;

	k->want = ss_demand(s, k, base_cur);
	if (k->floor > BC250_DPM_FLOOR_LEVEL && k->want == k->floor)
		s->floor_ticks++;
	s->last_want = k->want;

	if (k->cur < BC250_DPM_FLOOR_LEVEL && (k->idle_left || k->cur < k->t_floor)) {
		/* Returning from 500 MHz idle (or below thermal floor): jump straight to lab floor
		 * (or active limit if lower), bypassing the raise envelope and forbidden 550-750 MHz. */
		k->target = BC250_DPM_FLOOR_LEVEL < k->limit ? BC250_DPM_FLOOR_LEVEL : k->limit;
		if (k->target < k->want && k->throttle == BC250_DPM_THROTTLE_NONE)
			k->throttle = BC250_DPM_THROTTLE_IDLE;
	} else {
		/* Apply limit and smooth thermal-margin raise envelope. */
		k->target = k->want < k->limit ? k->want : k->limit;
		if (k->target > k->cur)
			ss_raise_envelope(s, in, k);
		if (k->target > k->cur)
			s->raise_ms = 0u;
	}
}

/* Layer 3a: the active limit, then the demand of one of the three states the governor can be in. */
static void ss_layer3a(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	k->limit = k->top;
	if (s->thermal_cap < k->limit) k->limit = s->thermal_cap;
	if (s->power_cap_level < k->limit) k->limit = s->power_cap_level;

	if (s->stable) {
		/* SetStablePowerState holds lab floor unless thermal/power limit forces lower. */
		if (s->idle)
			bc250_dpm_ss_idle_leave(s);
		/* idle_left stays clear: it only tells the active branch to bypass the raise envelope,
		 * and this branch names the same floor target itself. */
		k->want = BC250_DPM_FLOOR_LEVEL;
		s->last_want = k->want;
		k->target = BC250_DPM_FLOOR_LEVEL < k->limit ? BC250_DPM_FLOOR_LEVEL : k->limit;
		if (k->throttle == BC250_DPM_THROTTLE_NONE)
			k->throttle = BC250_DPM_THROTTLE_STABLE;
		return;
	}

	ss_idle_tick(s, in, k);
	if (s->idle) {
		k->want = s->idle_level;
		s->last_want = k->want;
		k->target = s->idle_level < k->limit ? s->idle_level : k->limit;
		k->throttle = BC250_DPM_THROTTLE_IDLE;
	} else {
		ss_target_active(s, in, k);
	}
}

/* Steady-state throttle attribution when a ceiling strictly holds want below demand (thermal wins ties). */
static void ss_throttle_reason(const struct bc250_dpm_ss *s, struct ss_tick *k)
{
	if (k->throttle == BC250_DPM_THROTTLE_NONE && !s->stable && !s->idle && k->want > k->target) {
		if (s->thermal_cap <= s->power_cap_level && s->thermal_cap < k->top &&
		    k->target >= s->thermal_cap)
			k->throttle = BC250_DPM_THROTTLE_THERMAL_ZONE;
		else if (s->power_cap_level < k->top && k->target >= s->power_cap_level)
			k->throttle = BC250_DPM_THROTTLE_POWER_CAP;
	}
}

/* Layer 1 Hot Backstop / PSU Guard: unconditional CPU step down (-200 MHz / 1000 ms). */
static void ss_cpu_hot_step(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			    struct ss_tick *k)
{
	s->cpu_cool_ms = 0u;
	s->cpu_free_ms = 0u;
	s->cpu_step_ms = add_ms(s->cpu_step_ms, k->dt);
	if (!s->cpu_cap_mhz || s->cpu_step_ms >= BC250_DPM_SS_CPU_HOT_MS) {
		s->cpu_step_ms = 0u;
		s->cpu_cap_mhz = step_cpu_down(s->cpu_cap_mhz, in->cpu_base_mhz, BC250_JOINT_STEP_MHZ);
		s->joint_reason = s->cpu_cap_mhz != k->cpu_cap_before ? BC250_JOINT_CAPPING
								      : BC250_JOINT_HOLD;
	} else {
		s->joint_reason = BC250_JOINT_HOLD;
	}
}

/* Layer 2 Immediate coupled transient CPU shed (zero engage delay). */
static void ss_cpu_shed_now(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			    struct ss_tick *k)
{
	unsigned int step = k->alpha_q10 < 512 ? (2u * BC250_JOINT_STEP_MHZ) : BC250_JOINT_STEP_MHZ;

	s->cpu_cap_mhz = step_cpu_down(s->cpu_cap_mhz, in->cpu_base_mhz, step);
	s->cpu_step_ms = 0u;
	s->cpu_engage_ms = 0u;
	s->cpu_cool_ms = 0u;
	s->cpu_free_ms = 0u;
	s->joint_reason = s->cpu_cap_mhz != k->cpu_cap_before ? BC250_JOINT_CAPPING : BC250_JOINT_HOLD;
}

/* CPU-bound protection: release CPU cap after 1000 ms debounce. */
static void ss_cpu_starved(struct bc250_dpm_ss *s, struct ss_tick *k)
{
	s->cpu_engage_ms = 0u;
	s->cpu_step_ms = 0u;
	s->cpu_cool_ms = 0u;
	if (!s->cpu_cap_mhz) {
		s->joint_reason = BC250_JOINT_FREE;
		return;
	}
	s->cpu_free_ms = add_ms(s->cpu_free_ms, k->dt);
	if (s->cpu_free_ms >= BC250_DPM_SS_CPU_FREE_MS) {
		s->cpu_cap_mhz = 0u;
		s->cpu_free_ms = 0u;
		s->joint_reason = BC250_JOINT_FREE;
	} else {
		s->joint_reason = BC250_JOINT_HOLD;
	}
}

/* Dual-hot marginal-efficiency tie-breaker: shed CPU boost > 3200 MHz first. */
static void ss_cpu_shed_boost(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			      struct ss_tick *k)
{
	s->cpu_step_ms = add_ms(s->cpu_step_ms, k->dt);
	if (!s->cpu_cap_mhz || s->cpu_step_ms >= BC250_DPM_SS_CPU_STEP_MS) {
		unsigned int next = step_cpu_down(s->cpu_cap_mhz, in->cpu_base_mhz, BC250_JOINT_STEP_MHZ);
		if (next < 3200u && BC250_JOINT_MIN_MHZ <= 3200u)
			next = 3200u;
		s->cpu_cap_mhz = next;
		s->cpu_step_ms = 0u;
		s->joint_reason = s->cpu_cap_mhz != k->cpu_cap_before ? BC250_JOINT_CAPPING
								      : BC250_JOINT_HOLD;
	} else {
		s->joint_reason = s->cpu_cap_mhz ? BC250_JOINT_HOLD : BC250_JOINT_WAIT;
	}
}

/* Both engines are busy and the die is at 84 C: give up the CPU boost band first, and only keep
 * shedding below it while the die still climbs toward the backstop. */
static void ss_cpu_dual_hot(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			    struct ss_tick *k)
{
	unsigned int cur_cpu = s->cpu_cap_mhz ? s->cpu_cap_mhz : in->cpu_base_mhz;

	s->cpu_cool_ms = 0u;
	s->cpu_free_ms = 0u;
	if (cur_cpu > 3200u) {
		ss_cpu_shed_boost(s, in, k);
	} else if (k->tctl_mc >= 85500) {
		/* Still approaching 87 C: shed symmetrically below 3200 MHz. */
		s->cpu_step_ms = add_ms(s->cpu_step_ms, k->dt);
		if (s->cpu_step_ms >= BC250_DPM_SS_CPU_STEP_MS) {
			s->cpu_step_ms = 0u;
			s->cpu_cap_mhz = step_cpu_down(s->cpu_cap_mhz, in->cpu_base_mhz,
						       BC250_JOINT_STEP_MHZ);
			s->joint_reason = s->cpu_cap_mhz != k->cpu_cap_before ? BC250_JOINT_CAPPING
									      : BC250_JOINT_HOLD;
		} else {
			s->joint_reason = s->cpu_cap_mhz ? BC250_JOINT_HOLD : BC250_JOINT_WAIT;
		}
	} else {
		s->joint_reason = s->cpu_cap_mhz ? BC250_JOINT_HOLD : BC250_JOINT_FREE;
	}
}

/* Proactive GPU-bound shift: 1000 ms engage, -200 MHz / 2000 ms step. */
static void ss_cpu_gpu_bound(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			     struct ss_tick *k)
{
	s->cpu_cool_ms = 0u;
	s->cpu_free_ms = 0u;
	if (!s->cpu_cap_mhz) {
		s->cpu_engage_ms = add_ms(s->cpu_engage_ms, k->dt);
		if (s->cpu_engage_ms >= BC250_DPM_SS_CPU_ENGAGE_MS) {
			s->cpu_engage_ms = 0u;
			s->cpu_step_ms = 0u;
			s->cpu_cap_mhz = step_cpu_down(0u, in->cpu_base_mhz, BC250_JOINT_STEP_MHZ);
			s->joint_reason = BC250_JOINT_CAPPING;
		} else {
			s->joint_reason = BC250_JOINT_WAIT;
		}
		return;
	}
	s->cpu_step_ms = add_ms(s->cpu_step_ms, k->dt);
	if (s->cpu_step_ms >= BC250_DPM_SS_CPU_STEP_MS) {
		s->cpu_step_ms = 0u;
		s->cpu_cap_mhz = step_cpu_down(s->cpu_cap_mhz, in->cpu_base_mhz, BC250_JOINT_STEP_MHZ);
		s->joint_reason = s->cpu_cap_mhz != k->cpu_cap_before ? BC250_JOINT_CAPPING
								      : BC250_JOINT_HOLD;
	} else {
		s->joint_reason = s->cpu_cap_mhz ? BC250_JOINT_HOLD : BC250_JOINT_WAIT;
	}
}

/* Cool or GPU free: release smoothly. */
static void ss_cpu_relax(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	s->cpu_engage_ms = 0u;
	s->cpu_step_ms = 0u;
	if (s->gpu_busy_slow < BC250_JOINT_FREE_PERMILLE) {
		s->cpu_free_ms = add_ms(s->cpu_free_ms, k->dt);
		if (s->cpu_free_ms >= BC250_DPM_SS_CPU_FREE_MS) {
			s->cpu_cap_mhz = 0u;
			s->cpu_free_ms = 0u;
			s->joint_reason = BC250_JOINT_FREE;
		} else {
			s->joint_reason = BC250_JOINT_HOLD;
		}
	} else if (k->tctl_mc < BC250_DPM_HOT_MC - BC250_JOINT_COOL_DELTA_MC &&
		   s->thermal_cap >= k->top && s->power_cap_level >= k->top) {
		s->cpu_free_ms = 0u;
		s->cpu_cool_ms = add_ms(s->cpu_cool_ms, k->dt);
		if (s->cpu_cool_ms >= BC250_DPM_SS_CPU_COOL_MS) {
			s->cpu_cool_ms = 0u;
			s->cpu_cap_mhz = step_cpu_up(s->cpu_cap_mhz, in->cpu_base_mhz, BC250_JOINT_STEP_MHZ);
			s->joint_reason = s->cpu_cap_mhz ? BC250_JOINT_RAISING : BC250_JOINT_FREE;
		} else {
			s->joint_reason = BC250_JOINT_HOLD;
		}
	} else {
		s->cpu_free_ms = 0u;
		s->cpu_cool_ms = 0u;
		s->joint_reason = BC250_JOINT_HOLD;
	}
}

/* The allocator proper, with a valid die reading: the arms stand in the order of their authority,
 * safety first, and exactly one of them runs. */
static void ss_cpu_allocate(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
			    struct ss_tick *k)
{
	int gpu_dom = (int)s->gpu_busy_slow - (int)s->cpu_busy_slow;
	int gpu_bound_hot = (s->gpu_busy_slow >= BC250_JOINT_BOUND_PERMILLE && gpu_dom >= 100 &&
			     (k->teff_tctl >= 82000 || k->p_margin_mw < 15000u ||
			      s->thermal_cap < k->top || s->power_cap_level < k->top));
	int cpu_bound_starved = (s->cpu_busy_slow >= 750u && s->gpu_busy_slow < 650u &&
				 k->tctl_mc < BC250_DPM_HOT_MC && !k->power_shed_both &&
				 !k->rate_shed_cpu);
	int dual_hot = (s->gpu_busy_slow >= 750u && s->cpu_busy_slow >= 750u && k->tctl_mc >= 84000);

	/* Enforce base ceiling if operator lowered base_mhz below current cap. */
	if (s->cpu_cap_mhz && s->cpu_cap_mhz >= in->cpu_base_mhz)
		s->cpu_cap_mhz = 0u;

	if (k->tctl_mc >= BC250_DPM_CRITICAL_MC) {
		/* Layer 1 Critical: immediate CPU floor. */
		s->cpu_cap_mhz = BC250_JOINT_MIN_MHZ;
		s->cpu_step_ms = 0u;
		s->cpu_cool_ms = 0u;
		s->cpu_free_ms = 0u;
		s->joint_reason = s->cpu_cap_mhz != k->cpu_cap_before ? BC250_JOINT_CAPPING
								      : BC250_JOINT_HOLD;
	} else if (k->tctl_mc >= BC250_DPM_HOT_MC || k->power_shed_both) {
		ss_cpu_hot_step(s, in, k);
	} else if (k->rate_shed_cpu) {
		ss_cpu_shed_now(s, in, k);
	} else if (cpu_bound_starved) {
		ss_cpu_starved(s, k);
	} else if (dual_hot) {
		ss_cpu_dual_hot(s, in, k);
	} else if (gpu_bound_hot) {
		ss_cpu_gpu_bound(s, in, k);
	} else if (s->cpu_cap_mhz) {
		ss_cpu_relax(s, in, k);
	} else {
		s->cpu_engage_ms = sub_ms(s->cpu_engage_ms, k->dt);
		s->cpu_step_ms = 0u;
		s->cpu_cool_ms = 0u;
		s->cpu_free_ms = 0u;
		s->joint_reason = BC250_JOINT_FREE;
	}
}

/* Layer 3b: the coupled CPU cap allocator. The three gates in front of it say the allocator has
 * nothing to work with; without a die reading it holds what it has. */
static void ss_cpu_cap(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in, struct ss_tick *k)
{
	if (!in->joint_enabled) {
		bc250_dpm_ss_reset_cpu_cap(s);
		s->joint_reason = BC250_JOINT_OFF;
	} else if (!in->cpu_ready) {
		bc250_dpm_ss_reset_cpu_cap(s);
		s->joint_reason = BC250_JOINT_NO_CPU;
	} else if (in->cpu_base_mhz <= BC250_JOINT_MIN_MHZ) {
		bc250_dpm_ss_reset_cpu_cap(s);
		s->joint_reason = BC250_JOINT_NO_ROOM;
	} else if (!in->tctl_valid) {
		/* Blind: hold current CPU cap, but never hold above a lowered operator base ceiling. */
		if (s->cpu_cap_mhz && s->cpu_cap_mhz >= in->cpu_base_mhz)
			s->cpu_cap_mhz = 0u;
		s->joint_reason = BC250_JOINT_BLIND;
	} else {
		ss_cpu_allocate(s, in, k);
	}
}

void bc250_dpm_ss_step(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
		       struct bc250_dpm_ss_output *out)
{
	struct ss_tick tick;
	struct ss_tick *k = &tick;

	memset(k, 0, sizeof(*k));
	ss_derive(s, in, k);
	ss_compute_set(s, in, k);
	ss_measure(s, in, k);
	ss_busy_ema(s, in, k);
	ss_work_gate(s, in, k);
	ss_power_margin(s, in, k);
	ss_attribution(s, in, k);
	ss_thermal(s, in, k);
	ss_power_cap(s, in, k);
	ss_layer3a(s, in, k);
	ss_throttle_reason(s, k);
	ss_cpu_cap(s, in, k);

	s->throttle = k->throttle;
	if (out) {
		out->target_gpu_level = k->target;
		out->target_cpu_cap_mhz = s->cpu_cap_mhz;
		out->throttle = k->throttle;
		out->joint_reason = s->joint_reason;
		out->alpha_gpu_q10 = k->alpha_q10;
		out->teff_gpu_mc = k->teff_gpu;
		out->dtctl_fast_mc_s = k->dtctl_fast;
		out->dtctl_slow_mc_s = k->dtctl_slow;
		out->manifold_cap_level = k->manifold_cap;
	}
}
