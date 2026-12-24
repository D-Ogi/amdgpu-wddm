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

void bc250_dpm_ss_step(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
		       struct bc250_dpm_ss_output *out)
{
	unsigned int dt = in->dt_ms > BC250_DPM_MAX_DT_MS ? BC250_DPM_MAX_DT_MS : in->dt_ms;
	unsigned int busy = in->busy_permille > 1000u ? 1000u : in->busy_permille;
	unsigned int cur = s->level > BC250_DPM_OC_TOP_LEVEL ? BC250_DPM_OC_TOP_LEVEL : s->level;
	unsigned int t_floor = thermal_floor(s);
	unsigned int top = load_top(s->max_level);
	unsigned int floor = s->tune.floor_level < top ? s->tune.floor_level : top;
	unsigned int up_pm, target_pm, down_pm;
	int compute = s->compute_on && in->compute_contexts != 0u;
	int tctl_mc = in->tctl_mc;
	int tgfx_mc = in->tgfx_valid ? in->tgfx_mc : tctl_mc;
	int alpha_q10;
	int dtctl_fast = 0, dtctl_slow = 0, fast_ok = 0, slow_ok = 0;
	int lead_raw_mc = 0, lead_gpu_mc = 0;
	int t_gpu_ctrl, teff_gpu, teff_tctl;
	unsigned int eff_power_cap_mw, p_margin_mw;
	unsigned int manifold_cap;
	unsigned int throttle = BC250_DPM_THROTTLE_NONE;
	unsigned int limit, want, target;
	unsigned int cpu_busy_sample;
	unsigned int cpu_cap_before = s->cpu_cap_mhz;
	int rate_shed_cpu = 0;
	int power_shed_both = 0;
	int gpu_work;
	int idle_left = 0;

	if (floor < BC250_DPM_FLOOR_LEVEL)
		floor = BC250_DPM_FLOOR_LEVEL;
	if (s->thermal_cap < t_floor)
		s->thermal_cap = t_floor;
	if (s->thermal_cap > top)
		s->thermal_cap = top;
	if (s->power_cap_level < t_floor)
		s->power_cap_level = t_floor;
	if (s->power_cap_level > top)
		s->power_cap_level = top;

	s->compute_contexts = in->compute_contexts;
	if (compute && !s->compute_set)
		s->compute_entries++;
	s->compute_set = compute;
	if (compute)
		s->compute_ticks++;
	up_pm = compute ? s->compute_up : s->tune.up_permille;
	target_pm = compute ? s->compute_target : s->tune.target_permille;
	down_pm = compute ? s->compute_down : s->tune.down_permille;

	/* A stalled or post-sleep tick discards prior OLS windows instead of compressing an unbounded gap. */
	if (in->dt_ms > BC250_DPM_MAX_DT_MS)
		reset_rings(s);

	/* Measure OLS slopes BEFORE appending this tick's reading (consistent full-window fit, checked vs clock_ms). */
	if (in->tctl_valid) {
		slow_ok = ols_slope_mc_s(s->slope_mc, s->slope_ms, s->slope_head, s->slope_count,
					 BC250_DPM_ZONE_SLOPE_SLOTS, BC250_DPM_ZONE_SLOPE_SLOTS, 1000u,
					 BC250_DPM_ZONE_SLOPE_MAX_SPAN_MS, s->clock_ms, &dtctl_slow);
		fast_ok = ols_slope_mc_s(s->rate_mc, s->rate_ms_ring, s->rate_head, s->rate_count,
					 BC250_DPM_RATE_TICKS, BC250_DPM_RATE_TICKS,
					 500u, BC250_DPM_RATE_MAX_SPAN_MS, s->clock_ms, &dtctl_fast);
	}
	record_rings(s, tctl_mc, in->tctl_valid, dt);

	/* Dual-rate GPU busy EMA and CPU busy EMA. */
	s->gpu_busy_fast = (s->gpu_busy_fast + busy + 1u) / 2u;
	s->gpu_busy_slow = (s->gpu_busy_slow * 7u + busy + 4u) / 8u;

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

	/* GPU activity gate for thermal zone actions (matches scalar quiet gate). */
	gpu_work = (in->ring_busy || busy >= BC250_DPM_ZONE_WORK_PERMILLE ||
		    in->sdma_permille >= BC250_DPM_ZONE_WORK_PERMILLE);
	if (gpu_work)
		s->zone_quiet_ms = 0u;
	else if (in->dt_ms > BC250_DPM_MAX_DT_MS)
		s->zone_quiet_ms = BC250_DPM_CAP_MS_MAX;
	else
		s->zone_quiet_ms = add_ms(s->zone_quiet_ms, dt);

	s->cap_ms = add_ms(s->cap_ms, dt);
	s->raise_ms = add_ms(s->raise_ms, dt);
	s->rate_cool_ms = add_ms(s->rate_cool_ms, dt);

	/* Active power ceiling: unconditional 270 W PSU backstop, tightened by optional user power_cap_w. */
	eff_power_cap_mw = BC250_DPM_SS_PSU_GUARD_MW;
	if (s->tune.power_cap_w >= BC250_DPM_POWER_CAP_MIN_W &&
	    s->tune.power_cap_w <= BC250_DPM_POWER_CAP_MAX_W) {
		unsigned int user_mw = s->tune.power_cap_w * 1000u;
		if (user_mw < eff_power_cap_mw)
			eff_power_cap_mw = user_mw;
	}
	if (in->power_valid) {
		p_margin_mw = in->p_socket_mw < eff_power_cap_mw ? eff_power_cap_mw - in->p_socket_mw : 0u;
	} else {
		p_margin_mw = 60000u; /* assume full power headroom when metrics are unavailable */
	}

	/* Layer 2 attribution & effective temperatures. */
	alpha_q10 = bc250_dpm_ss_alpha_q10(tctl_mc, tgfx_mc, in->tgfx_valid,
					   in->p_gfx_mw, in->p_cpu_mw, in->power_valid);
	s->last_alpha_q10 = alpha_q10;

	if (slow_ok && s->tune.zone_lead_ms > 0u && dtctl_slow > 40) {
		long long raw = ((long long)dtctl_slow * (long long)s->tune.zone_lead_ms) / 1000ll;
		if (raw < 0ll) raw = 0ll;
		if (raw > (long long)BC250_DPM_ZONE_LEAD_MAX_MC) raw = (long long)BC250_DPM_ZONE_LEAD_MAX_MC;
		lead_raw_mc = (int)raw;
		lead_gpu_mc = (int)(((long long)lead_raw_mc * (long long)alpha_q10) / 1024ll);
	}
	{
		long long diff_mc = (long long)tctl_mc - (long long)tgfx_mc;
		long long scaled = (diff_mc * (long long)alpha_q10) / 1024ll;
		t_gpu_ctrl = tgfx_mc + (int)scaled;
	}
	teff_gpu = t_gpu_ctrl + lead_gpu_mc;
	teff_tctl = tctl_mc + lead_raw_mc;
	s->last_teff_gpu_mc = teff_gpu;

	manifold_cap = bc250_dpm_ss_manifold_cap(teff_gpu, p_margin_mw, t_floor, top);

	/* ---------------- Layer 1: Non-Bypassable Hard Safety Envelope ---------------- */
	if (!in->tctl_valid || tctl_mc >= BC250_DPM_CRITICAL_MC) {
		unsigned int bottom = in->tctl_valid ? t_floor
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
		throttle = in->tctl_valid ? BC250_DPM_THROTTLE_THERMAL_HARD : BC250_DPM_THROTTLE_SENSOR;
	} else if (tctl_mc >= BC250_DPM_HOT_MC) {
		/* Unconditional 87 C hot backstop: clamps GPU regardless of Tgfx or alpha. */
		unsigned int base = cur > t_floor ? cur : t_floor;
		if (!s->hot) {
			s->hot = 1;
			s->hot_ms = 0u;
			s->thermal_events++;
			if (s->thermal_cap >= base) {
				if (s->cap_ms >= s->tune.hot_step_ms) {
					s->thermal_cap = base > t_floor ? base - 1u : t_floor;
					s->cap_ms = 0u;
				} else {
					s->thermal_cap = base;
					s->hot_ms = s->cap_ms;
				}
			}
		} else {
			s->hot_ms = add_ms(s->hot_ms, dt);
			if (s->hot_ms >= s->tune.hot_step_ms) {
				s->hot_ms = 0u;
				if (s->thermal_cap > t_floor) {
					s->thermal_cap--;
					s->cap_ms = 0u;
				}
			}
		}
		s->soft_ms = 0u;
		s->zone_ms = 0u;
		s->zone = 1;
		throttle = BC250_DPM_THROTTLE_THERMAL_SOFT;
	} else {
		/* Below 87 C: Layer 2 proportional rate shedding + bilinear ceiling manifold. */
		s->hot = 0;
		s->hot_ms = 0u;

		/* Proportional coupled transient rate shed (confirmed for 500 ms >= 1500 mC/s from >= 80 C). */
		if (fast_ok && tctl_mc >= (int)BC250_DPM_RATE_FROM_MC && dtctl_fast >= (int)BC250_DPM_RATE_MC_PER_S &&
		    s->zone_quiet_ms < BC250_DPM_ZONE_QUIET_MS) {
			s->rate_over_ms = add_ms(s->rate_over_ms, dt);
			if (s->rate_over_ms >= BC250_DPM_RATE_CONFIRM_MS &&
			    s->rate_cool_ms >= BC250_DPM_RATE_STEP_MS) {
				int total_shed = 6 + ((dtctl_fast - (int)BC250_DPM_RATE_MC_PER_S) * 4) / 500;
				unsigned int gpu_shed;
				total_shed = clamp_int(total_shed, 6, (int)BC250_DPM_RATE_LEVELS);
				if (in->tgfx_valid && tgfx_mc < 75000 && tctl_mc < 84000 && alpha_q10 <= 512) {
					/* Pure CPU spike (low GPU attribution): do not slam GPU; route shed to CPU. */
					gpu_shed = 0u;
				} else {
					gpu_shed = (unsigned int)((total_shed * alpha_q10 + 512) >> 10);
				}
				if (gpu_shed > 0u) {
					unsigned int base = cur < s->thermal_cap ? cur : s->thermal_cap;
					unsigned int next_cap = base > t_floor + gpu_shed ? base - gpu_shed : t_floor;
					if (next_cap < s->thermal_cap) {
						s->rate_cap_from = s->thermal_cap;
						s->rate_levels += s->thermal_cap - next_cap;
						s->thermal_cap = next_cap;
						s->rate_steps++;
						s->rate_last_mc_per_s = dtctl_fast;
						throttle = BC250_DPM_THROTTLE_THERMAL_ZONE;
					}
				}
				if (alpha_q10 < 768 || s->gpu_busy_slow >= BC250_JOINT_BOUND_PERMILLE)
					rate_shed_cpu = 1;
				s->rate_over_ms = 0u;
				s->rate_cool_ms = 0u;
			}
		} else {
			s->rate_over_ms = sub_ms(s->rate_over_ms, dt);
		}

		/* Slew thermal_cap smoothly toward bilinear manifold_cap. */
		if (manifold_cap < s->thermal_cap && s->zone_quiet_ms < BC250_DPM_ZONE_QUIET_MS) {
			unsigned int step_ms = s->tune.zone_step_ms ? s->tune.zone_step_ms : BC250_DPM_ZONE_STEP_MS;
			unsigned int gap = s->thermal_cap - manifold_cap;
			/* Faster slew when manifold_cap is well below current thermal_cap. */
			unsigned int eff_step_ms = gap >= 4u ? (step_ms / 2u) : step_ms;
			if (eff_step_ms < BC250_DPM_HOT_STEP_MS)
				eff_step_ms = BC250_DPM_HOT_STEP_MS;
			s->zone = 1;
			s->zone_ticks++;
			s->soft_ms = 0u;
			s->zone_ms = add_ms(s->zone_ms, dt);
			if (s->zone_ms >= eff_step_ms) {
				unsigned int drop = gap >= 6u ? 2u : 1u;
				s->zone_ms = 0u;
				s->thermal_cap = s->thermal_cap > manifold_cap + drop ? s->thermal_cap - drop : manifold_cap;
				s->zone_steps++;
				if (throttle == BC250_DPM_THROTTLE_NONE)
					throttle = BC250_DPM_THROTTLE_THERMAL_ZONE;
			}
		} else if (s->thermal_cap < top && manifold_cap > s->thermal_cap && teff_gpu < 83000) {
			/* Smooth upward release: 500 ms below 80 C, scaling linearly to 2000 ms at 83 C. */
			unsigned int rel_ms;
			if (teff_gpu <= 80000)
				rel_ms = 500u;
			else
				rel_ms = 500u + (unsigned int)(((long long)(teff_gpu - 80000) * 1500ll) / 3000ll);
			s->zone = 0;
			s->zone_ms = 0u;
			s->soft_ms = add_ms(s->soft_ms, dt);
			if (s->soft_ms >= rel_ms) {
				s->soft_ms = 0u;
				s->thermal_cap++;
			}
		} else {
			s->zone_ms = 0u;
			s->soft_ms = 0u;
			if (teff_gpu < 83000)
				s->zone = 0;
			else if (s->zone)
				s->zone_ticks++;
		}
	}

	/* Hard PSU / User Socket Power Cap Loop (active even when user power_cap_w == 0 via 270 W PSU guard). */
	if (in->power_valid && in->p_socket_mw > eff_power_cap_mw) {
		unsigned int excess_mw = in->p_socket_mw - eff_power_cap_mw;
		power_shed_both = 1;
		s->power_rel_ms = 0u;
		s->power_step_ms = add_ms(s->power_step_ms, dt);
		if (s->power_step_ms >= (excess_mw >= 15000u ? 250u : 500u)) {
			unsigned int drop = excess_mw >= 15000u ? 2u : 1u;
			unsigned int cur_eff = (cur < t_floor || s->idle) ? s->power_cap_level : cur;
			unsigned int base = cur_eff < s->power_cap_level ? cur_eff : s->power_cap_level;
			unsigned int next_pcap = base > t_floor + drop ? base - drop : t_floor;
			s->power_step_ms = 0u;
			if (next_pcap < s->power_cap_level) {
				s->power_cap_level = next_pcap;
				s->power_events++;
			}
		}
	} else if (in->power_valid && s->power_cap_level < top &&
		   in->p_socket_mw + (BC250_DPM_POWER_CAP_HYST_W * 1000u) <= eff_power_cap_mw) {
		s->power_step_ms = 0u;
		s->power_rel_ms = add_ms(s->power_rel_ms, dt);
		if (s->power_rel_ms >= 1000u) {
			s->power_rel_ms = 0u;
			s->power_cap_level++;
			s->power_releases++;
		}
	} else {
		s->power_step_ms = 0u;
		s->power_rel_ms = 0u;
	}

	/* ---------------- Layer 3a: GPU Load Demand & Smooth Raise Envelope ---------------- */
	limit = top;
	if (s->thermal_cap < limit) limit = s->thermal_cap;
	if (s->power_cap_level < limit) limit = s->power_cap_level;

	if (s->stable) {
		/* SetStablePowerState holds lab floor unless thermal/power limit forces lower. */
		if (s->idle)
			bc250_dpm_ss_idle_leave(s);
		/* idle_left is not set here: it tells the active branch below to bypass the raise envelope, and this
		 * branch sets the same floor target itself on the line after the next. */
		want = BC250_DPM_FLOOR_LEVEL;
		s->last_want = want;
		target = BC250_DPM_FLOOR_LEVEL < limit ? BC250_DPM_FLOOR_LEVEL : limit;
		if (throttle == BC250_DPM_THROTTLE_NONE)
			throttle = BC250_DPM_THROTTLE_STABLE;
	} else {
		/* Idle state handling (500 MHz desktop hold, mirroring bc250_dpm.c window mean & fast/slow exits). */
		unsigned int idle_busy = busy >= in->sdma_permille ? busy : in->sdma_permille;
		int idle_enabled = s->idle_on && !s->subfloor_refused && !s->hot &&
				   s->idle_level < BC250_DPM_FLOOR_LEVEL && floor == BC250_DPM_FLOOR_LEVEL &&
				   in->tctl_valid && tctl_mc < BC250_DPM_HOT_MC;
		if (!idle_enabled) {
			if (s->idle) {
				bc250_dpm_ss_idle_leave(s);
				idle_left = 1;
			} else {
				s->idle_quiet_ms = 0u;
				s->idle_work_accum = 0ull;
				s->idle_work_ms = 0u;
			}
		} else if (s->idle) {
			if (idle_busy >= BC250_DPM_IDLE_EXIT_PERMILLE) {
				s->idle_fast_exits++;
				bc250_dpm_ss_idle_leave(s);
				idle_left = 1;
			} else {
				s->idle_work_ms = add_ms(s->idle_work_ms, dt);
				s->idle_work_accum += (unsigned long long)idle_busy * dt;
				if (s->idle_work_accum >= (unsigned long long)s->idle_leave_permille * s->idle_hold_ms) {
					s->idle_slow_exits++;
					bc250_dpm_ss_idle_leave(s);
					idle_left = 1;
				} else {
					if (s->idle_work_ms >= s->idle_hold_ms) {
						s->idle_work_ms = 0u;
						s->idle_work_accum = 0ull;
					}
					s->idle_total_ms = add_ms(s->idle_total_ms, dt);
				}
			}
		} else {
			if (in->ring_busy || cur > BC250_DPM_FLOOR_LEVEL) {
				s->idle_quiet_ms = 0u;
				s->idle_work_accum = 0ull;
			} else {
				s->idle_quiet_ms = add_ms(s->idle_quiet_ms, dt);
				s->idle_work_accum += (unsigned long long)idle_busy * dt;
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
		}

		if (s->idle) {
			want = s->idle_level;
			s->last_want = want;
			target = s->idle_level < limit ? s->idle_level : limit;
			throttle = BC250_DPM_THROTTLE_IDLE;
		} else {
			unsigned int base_cur = cur < floor ? floor : cur;
			unsigned int cur_mhz = bc250_dpm_level_mhz(base_cur);
			unsigned int demand_busy = s->gpu_busy_fast > s->gpu_busy_slow ? s->gpu_busy_fast : s->gpu_busy_slow;
			unsigned int eff_target_pm = target_pm ? target_pm : 1u;
			want = base_cur;

			if (demand_busy >= up_pm) {
				unsigned int want_mhz = (unsigned int)(((unsigned long long)cur_mhz * demand_busy +
									eff_target_pm / 2u) / eff_target_pm);
				int lv;
				if (want_mhz <= cur_mhz)
					want_mhz = cur_mhz + BC250_CLOCK_STEP_MHZ;
				/* Round up to 50 MHz grid. */
				want_mhz = ((want_mhz + BC250_CLOCK_STEP_MHZ - 1u) / BC250_CLOCK_STEP_MHZ) *
					   BC250_CLOCK_STEP_MHZ;
				if (want_mhz > bc250_dpm_level_mhz(top))
					want_mhz = bc250_dpm_level_mhz(top);
				lv = bc250_dpm_level_of(want_mhz);
				want = lv >= 0 ? (unsigned int)lv : top;
				if (want <= base_cur && base_cur < top)
					want = base_cur + 1u;
				s->down_ms = 0u;
			} else if (s->gpu_busy_slow < down_pm && base_cur > floor) {
				unsigned int hold_ms = s->tune.down_hold_ms ? s->tune.down_hold_ms : BC250_DPM_DOWN_HOLD_MS;
				s->down_ms = add_ms(s->down_ms, dt);
				if (s->down_ms >= hold_ms) {
					s->down_ms = 0u;
					want = base_cur - 1u;
				}
			} else {
				s->down_ms = 0u;
			}

			if (floor > BC250_DPM_FLOOR_LEVEL && want == floor)
				s->floor_ticks++;
			s->last_want = want;

			if (cur < BC250_DPM_FLOOR_LEVEL && (idle_left || cur < t_floor)) {
				/* Returning from 500 MHz idle (or below thermal floor): jump straight to lab floor
				 * (or active limit if lower), bypassing the raise envelope and forbidden 550-750 MHz. */
				target = BC250_DPM_FLOOR_LEVEL < limit ? BC250_DPM_FLOOR_LEVEL : limit;
				if (target < want && throttle == BC250_DPM_THROTTLE_NONE)
					throttle = BC250_DPM_THROTTLE_IDLE;
			} else {
				/* Apply limit and smooth thermal-margin raise envelope. */
				target = want < limit ? want : limit;
				if (target > cur) {
					int margin_mc = in->tctl_valid ? (BC250_DPM_HOT_MC - teff_gpu) : 0;
					unsigned int fast_top = (unsigned int)bc250_dpm_level_of(BC250_DPM_RAMP_FAST_TOP_MHZ);
					if (!in->tctl_valid || tctl_mc >= BC250_DPM_HOT_MC || margin_mc < 2000) {
						/* < 2 C margin (teff_gpu >= 85 C) or hot/blind: hold, zero raises. */
						target = cur;
						if (throttle == BC250_DPM_THROTTLE_NONE)
							throttle = BC250_DPM_THROTTLE_THERMAL_WARM;
					} else if (margin_mc >= 9000) {
						/* >= 9 C margin (teff_gpu <= 78 C): fast jump up to 1800 MHz, then +1/500 ms. */
						if (cur < fast_top) {
							unsigned int cap_jump = target < fast_top ? target : fast_top;
							target = cap_jump;
						} else if (s->raise_ms < 500u) {
							target = cur;
						} else {
							target = cur + 1u;
						}
					} else if (margin_mc >= 5000) {
						/* 5..9 C margin: +2 levels / 500 ms. */
						if (s->raise_ms < 500u) {
							target = cur;
						} else {
							unsigned int max_step = cur + 2u;
							if (target > max_step)
								target = max_step;
						}
					} else {
						/* 2..5 C margin: +1 level / 1000..2000 ms linear. */
						unsigned int interval = 1000u + (unsigned int)(((long long)(5000 - margin_mc) * 1000ll) / 3000ll);
						if (s->raise_ms < interval)
							target = cur;
						else
							target = cur + 1u;
					}
				}

				if (target > cur)
					s->raise_ms = 0u;
			}
		}
	}

	/* Steady-state throttle attribution when a ceiling strictly holds want below demand (thermal wins ties). */
	if (throttle == BC250_DPM_THROTTLE_NONE && !s->stable && !s->idle && want > target) {
		if (s->thermal_cap <= s->power_cap_level && s->thermal_cap < top && target >= s->thermal_cap)
			throttle = BC250_DPM_THROTTLE_THERMAL_ZONE;
		else if (s->power_cap_level < top && target >= s->power_cap_level)
			throttle = BC250_DPM_THROTTLE_POWER_CAP;
	}

	/* ---------------- Layer 3b: Coupled CPU Cap Allocator ---------------- */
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
		int gpu_dom = (int)s->gpu_busy_slow - (int)s->cpu_busy_slow;
		int gpu_bound_hot = (s->gpu_busy_slow >= BC250_JOINT_BOUND_PERMILLE && gpu_dom >= 100 &&
				     (teff_tctl >= 82000 || p_margin_mw < 15000u ||
				      s->thermal_cap < top || s->power_cap_level < top));
		int cpu_bound_starved = (s->cpu_busy_slow >= 750u && s->gpu_busy_slow < 650u &&
					 tctl_mc < BC250_DPM_HOT_MC && !power_shed_both && !rate_shed_cpu);
		int dual_hot = (s->gpu_busy_slow >= 750u && s->cpu_busy_slow >= 750u && tctl_mc >= 84000);

		/* Enforce base ceiling if operator lowered base_mhz below current cap. */
		if (s->cpu_cap_mhz && s->cpu_cap_mhz >= in->cpu_base_mhz)
			s->cpu_cap_mhz = 0u;

		if (tctl_mc >= BC250_DPM_CRITICAL_MC) {
			/* Layer 1 Critical: immediate CPU floor. */
			s->cpu_cap_mhz = BC250_JOINT_MIN_MHZ;
			s->cpu_step_ms = 0u;
			s->cpu_cool_ms = 0u;
			s->cpu_free_ms = 0u;
			s->joint_reason = s->cpu_cap_mhz != cpu_cap_before ? BC250_JOINT_CAPPING : BC250_JOINT_HOLD;
		} else if (tctl_mc >= BC250_DPM_HOT_MC || power_shed_both) {
			/* Layer 1 Hot Backstop / PSU Guard: unconditional CPU step down (-200 MHz / 1000 ms). */
			s->cpu_cool_ms = 0u;
			s->cpu_free_ms = 0u;
			s->cpu_step_ms = add_ms(s->cpu_step_ms, dt);
			if (!s->cpu_cap_mhz || s->cpu_step_ms >= BC250_DPM_SS_CPU_HOT_MS) {
				s->cpu_step_ms = 0u;
				s->cpu_cap_mhz = step_cpu_down(s->cpu_cap_mhz, in->cpu_base_mhz, BC250_JOINT_STEP_MHZ);
				s->joint_reason = s->cpu_cap_mhz != cpu_cap_before ? BC250_JOINT_CAPPING : BC250_JOINT_HOLD;
			} else {
				s->joint_reason = BC250_JOINT_HOLD;
			}
		} else if (rate_shed_cpu) {
			/* Layer 2 Immediate coupled transient CPU shed (zero engage delay). */
			unsigned int step = alpha_q10 < 512 ? (2u * BC250_JOINT_STEP_MHZ) : BC250_JOINT_STEP_MHZ;
			s->cpu_cap_mhz = step_cpu_down(s->cpu_cap_mhz, in->cpu_base_mhz, step);
			s->cpu_step_ms = 0u;
			s->cpu_engage_ms = 0u;
			s->cpu_cool_ms = 0u;
			s->cpu_free_ms = 0u;
			s->joint_reason = s->cpu_cap_mhz != cpu_cap_before ? BC250_JOINT_CAPPING : BC250_JOINT_HOLD;
		} else if (cpu_bound_starved) {
			/* CPU-bound protection: release CPU cap after 1000 ms debounce. */
			s->cpu_engage_ms = 0u;
			s->cpu_step_ms = 0u;
			s->cpu_cool_ms = 0u;
			if (s->cpu_cap_mhz) {
				s->cpu_free_ms = add_ms(s->cpu_free_ms, dt);
				if (s->cpu_free_ms >= BC250_DPM_SS_CPU_FREE_MS) {
					s->cpu_cap_mhz = 0u;
					s->cpu_free_ms = 0u;
					s->joint_reason = BC250_JOINT_FREE;
				} else {
					s->joint_reason = BC250_JOINT_HOLD;
				}
			} else {
				s->joint_reason = BC250_JOINT_FREE;
			}
		} else if (dual_hot) {
			/* Dual-hot marginal-efficiency tie-breaker: shed CPU boost > 3200 MHz first. */
			unsigned int cur_cpu = s->cpu_cap_mhz ? s->cpu_cap_mhz : in->cpu_base_mhz;
			s->cpu_cool_ms = 0u;
			s->cpu_free_ms = 0u;
			if (cur_cpu > 3200u) {
				s->cpu_step_ms = add_ms(s->cpu_step_ms, dt);
				if (!s->cpu_cap_mhz || s->cpu_step_ms >= BC250_DPM_SS_CPU_STEP_MS) {
					unsigned int next = step_cpu_down(s->cpu_cap_mhz, in->cpu_base_mhz, BC250_JOINT_STEP_MHZ);
					if (next < 3200u && BC250_JOINT_MIN_MHZ <= 3200u)
						next = 3200u;
					s->cpu_cap_mhz = next;
					s->cpu_step_ms = 0u;
					s->joint_reason = s->cpu_cap_mhz != cpu_cap_before ? BC250_JOINT_CAPPING : BC250_JOINT_HOLD;
				} else {
					s->joint_reason = s->cpu_cap_mhz ? BC250_JOINT_HOLD : BC250_JOINT_WAIT;
				}
			} else if (tctl_mc >= 85500) {
				/* Still approaching 87 C: shed symmetrically below 3200 MHz. */
				s->cpu_step_ms = add_ms(s->cpu_step_ms, dt);
				if (s->cpu_step_ms >= BC250_DPM_SS_CPU_STEP_MS) {
					s->cpu_step_ms = 0u;
					s->cpu_cap_mhz = step_cpu_down(s->cpu_cap_mhz, in->cpu_base_mhz, BC250_JOINT_STEP_MHZ);
					s->joint_reason = s->cpu_cap_mhz != cpu_cap_before ? BC250_JOINT_CAPPING : BC250_JOINT_HOLD;
				} else {
					s->joint_reason = s->cpu_cap_mhz ? BC250_JOINT_HOLD : BC250_JOINT_WAIT;
				}
			} else {
				s->joint_reason = s->cpu_cap_mhz ? BC250_JOINT_HOLD : BC250_JOINT_FREE;
			}
		} else if (gpu_bound_hot) {
			/* Proactive GPU-bound shift: 1000 ms engage, -200 MHz / 2000 ms step. */
			s->cpu_cool_ms = 0u;
			s->cpu_free_ms = 0u;
			if (!s->cpu_cap_mhz) {
				s->cpu_engage_ms = add_ms(s->cpu_engage_ms, dt);
				if (s->cpu_engage_ms >= BC250_DPM_SS_CPU_ENGAGE_MS) {
					s->cpu_engage_ms = 0u;
					s->cpu_step_ms = 0u;
					s->cpu_cap_mhz = step_cpu_down(0u, in->cpu_base_mhz, BC250_JOINT_STEP_MHZ);
					s->joint_reason = BC250_JOINT_CAPPING;
				} else {
					s->joint_reason = BC250_JOINT_WAIT;
				}
			} else {
				s->cpu_step_ms = add_ms(s->cpu_step_ms, dt);
				if (s->cpu_step_ms >= BC250_DPM_SS_CPU_STEP_MS) {
					s->cpu_step_ms = 0u;
					s->cpu_cap_mhz = step_cpu_down(s->cpu_cap_mhz, in->cpu_base_mhz, BC250_JOINT_STEP_MHZ);
					s->joint_reason = s->cpu_cap_mhz != cpu_cap_before ? BC250_JOINT_CAPPING : BC250_JOINT_HOLD;
				} else {
					s->joint_reason = s->cpu_cap_mhz ? BC250_JOINT_HOLD : BC250_JOINT_WAIT;
				}
			}
		} else if (s->cpu_cap_mhz) {
			/* Cool or GPU free: release smoothly. */
			s->cpu_engage_ms = 0u;
			s->cpu_step_ms = 0u;
			if (s->gpu_busy_slow < BC250_JOINT_FREE_PERMILLE) {
				s->cpu_free_ms = add_ms(s->cpu_free_ms, dt);
				if (s->cpu_free_ms >= BC250_DPM_SS_CPU_FREE_MS) {
					s->cpu_cap_mhz = 0u;
					s->cpu_free_ms = 0u;
					s->joint_reason = BC250_JOINT_FREE;
				} else {
					s->joint_reason = BC250_JOINT_HOLD;
				}
			} else if (tctl_mc < BC250_DPM_HOT_MC - BC250_JOINT_COOL_DELTA_MC &&
				   s->thermal_cap >= top && s->power_cap_level >= top) {
				s->cpu_free_ms = 0u;
				s->cpu_cool_ms = add_ms(s->cpu_cool_ms, dt);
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
		} else {
			s->cpu_engage_ms = sub_ms(s->cpu_engage_ms, dt);
			s->cpu_step_ms = 0u;
			s->cpu_cool_ms = 0u;
			s->cpu_free_ms = 0u;
			s->joint_reason = BC250_JOINT_FREE;
		}
	}

	s->throttle = throttle;
	if (out) {
		out->target_gpu_level = target;
		out->target_cpu_cap_mhz = s->cpu_cap_mhz;
		out->throttle = throttle;
		out->joint_reason = s->joint_reason;
		out->alpha_gpu_q10 = alpha_q10;
		out->teff_gpu_mc = teff_gpu;
		out->dtctl_fast_mc_s = dtctl_fast;
		out->dtctl_slow_mc_s = dtctl_slow;
		out->manifold_cap_level = manifold_cap;
	}
}
