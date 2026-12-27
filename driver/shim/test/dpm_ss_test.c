/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Offline host verification suite for the coupled pure-integer Q10 state-space DPM/CPU governor (bc250_dpm_ss.c).
 *
 * Covers:
 *   1. Layer 1 non-bypassable safety envelope (sensor-blind, 90 C critical, 87 C unconditional backstop,
 *      270 W hard PSU guard, opt-in power_cap_w, stable state, subfloor refusal).
 *   2. Layer 2 thermal attribution (alpha_gpu_q10), CPU-spike false-slam rejection vs GPU burst shedding,
 *      54-case thermal burst sweep (< 88.5 C peak, 0 thermal stops), and 5x4 bilinear manifold monotonicity.
 *   3. Layer 3 coupled bottleneck allocator (GPU-bound proactive CPU cap, CPU-bound release, idle entry/exit,
 *      compute context profile).
 *   4. Closed-loop coupled two-node APU plant simulation + 1 Hz noisy metrics replay (< 87.3 C steady-state).
 *   5. 100,000-tick deterministic fuzz & overflow / 50 MHz grid invariant stress test.
 */
#include <stdio.h>
#include <string.h>
#include "bc250_dpm_ss.h"

static int g_checks;
static int g_failures;

#define CHECK(cond) do { \
	g_checks++; \
	if (!(cond)) { \
		g_failures++; \
		printf("FAIL line %d: %s\n", __LINE__, #cond); \
	} \
} while (0)

static struct bc250_dpm_ss_input base_input(void)
{
	struct bc250_dpm_ss_input in;
	memset(&in, 0, sizeof(in));
	in.busy_permille = 500u;
	in.tctl_mc = 65000;
	in.tctl_valid = 1;
	in.tgfx_mc = 64000;
	in.tgfx_valid = 1;
	in.p_socket_mw = 90000u;
	in.p_gfx_mw = 55000u;
	in.p_cpu_mw = 25000u;
	in.power_valid = 1;
	in.cpu_c0_permille = 400u;
	in.cpu_c0_valid = 1;
	in.cpu_ready = 1;
	in.cpu_base_mhz = 3500u;
	in.joint_enabled = 1;
	in.dt_ms = 25u;
	in.ring_busy = 1;
	return in;
}

static void test_layer1_safety(void)
{
	struct bc250_dpm_ss s;
	struct bc250_dpm_ss_input in;
	struct bc250_dpm_ss_output out;
	unsigned int i;

	/* 1a. Sensor-blind -> immediate lab floor, SENSOR throttle, CPU cap released. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_TOP_LEVEL);
	in = base_input();
	in.busy_permille = 1000u;
	in.tctl_valid = 0;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.target_gpu_level == BC250_DPM_FLOOR_LEVEL);
	CHECK(out.throttle == BC250_DPM_THROTTLE_SENSOR);
	CHECK(out.target_cpu_cap_mhz == 0u);
	CHECK(out.joint_reason == BC250_JOINT_BLIND);

	/* 1b. Critical 90 C clamp -> immediate thermal floor (800 MHz). */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_TOP_LEVEL);
	in = base_input();
	in.busy_permille = 1000u;
	in.tctl_mc = 90000;
	in.tgfx_mc = 70000;
	in.p_cpu_mw = 80000u;
	in.p_gfx_mw = 10000u;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.target_gpu_level == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(out.throttle == BC250_DPM_THROTTLE_THERMAL_HARD);

	/* 1c. Subfloor refused clamps thermal floor at 1000 MHz even at 90 C. */
	s.subfloor_refused = 1;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.target_gpu_level == BC250_DPM_FLOOR_LEVEL);

	/* 1d. 87 C unconditional hot backstop acts even when CPU drives all heat (low alpha). */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_TOP_LEVEL);
	in = base_input();
	in.busy_permille = 1000u;
	in.tctl_mc = 87500;
	in.tgfx_mc = 68000;
	in.p_cpu_mw = 80000u;
	in.p_gfx_mw = 10000u;
	for (i = 0; i < 80u; i++) {
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	/* At >= 86.5 C near the 87 C wall, alpha_gpu_q10 converges unconditionally to 1.0 (1024)
	 * so Layer 1 safety is non-bypassable even when CPU drives the heat. */
	CHECK(out.alpha_gpu_q10 == BC250_DPM_SS_ALPHA_MAX_Q10);
	CHECK(s.thermal_cap < BC250_DPM_TOP_LEVEL);
	CHECK(out.target_gpu_level < BC250_DPM_TOP_LEVEL);

	/* 1e. 270 W hard PSU guard steps power_cap_level down even when user power_cap_w == 0. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_TOP_LEVEL);
	in = base_input();
	in.busy_permille = 1000u;
	in.tctl_mc = 70000;
	in.tgfx_mc = 70000;
	in.p_socket_mw = 275000u;
	for (i = 0; i < 120u; i++) {
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(s.power_cap_level < BC250_DPM_TOP_LEVEL);
	CHECK(out.target_gpu_level <= s.power_cap_level);

	/* 1f. Opt-in user power_cap_w (100 W) caps and then releases when power drops. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	s.tune.power_cap_w = 100u;
	bc250_dpm_ss_set_level(&s, BC250_DPM_TOP_LEVEL);
	in = base_input();
	in.busy_permille = 1000u;
	in.p_socket_mw = 115000u;
	for (i = 0; i < 200u; i++) {
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(s.power_cap_level < BC250_DPM_TOP_LEVEL);
	in.p_socket_mw = 80000u;
	for (i = 0; i < 1200u; i++) {
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(s.power_cap_level == BC250_DPM_TOP_LEVEL);

	/* 1g. SetStablePowerState pins to lab floor regardless of busy load. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	s.stable = 1;
	in = base_input();
	in.busy_permille = 1000u;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.target_gpu_level == BC250_DPM_FLOOR_LEVEL);
	CHECK(out.throttle == BC250_DPM_THROTTLE_STABLE);
}

static void test_layer2_attribution_and_manifold(void)
{
	int a_gpu, a_cpu, a_fallback;
	int t, p;
	struct bc250_dpm_ss s_cpu, s_gpu;
	struct bc250_dpm_ss_input in;
	struct bc250_dpm_ss_output out_cpu, out_gpu;
	unsigned int i;

	/* 2a. Attribution bounds and ordering. */
	a_gpu = bc250_dpm_ss_alpha_q10(84000, 84000, 1, 90000u, 15000u, 1);
	a_cpu = bc250_dpm_ss_alpha_q10(84000, 68000, 1, 15000u, 75000u, 1);
	a_fallback = bc250_dpm_ss_alpha_q10(84000, 0, 0, 0u, 0u, 0);
	CHECK(a_gpu >= 900 && a_gpu <= BC250_DPM_SS_ALPHA_MAX_Q10);
	CHECK(a_cpu >= BC250_DPM_SS_ALPHA_MIN_Q10 && a_cpu <= 450);
	CHECK(a_fallback == BC250_DPM_SS_ALPHA_MAX_Q10);

	/* 2b. Bilinear manifold monotonicity across full (teff, p_margin) domain. */
	for (p = 0; p <= 150000; p += 10000) {
		unsigned int prev = BC250_DPM_TOP_LEVEL;
		for (t = 60000; t <= 92000; t += 1000) {
			unsigned int cur = bc250_dpm_ss_manifold_cap(
				t, (unsigned int)p, BC250_DPM_THERMAL_FLOOR_LEVEL, BC250_DPM_TOP_LEVEL);
			CHECK(cur >= BC250_DPM_THERMAL_FLOOR_LEVEL && cur <= BC250_DPM_TOP_LEVEL);
			CHECK(cur <= prev);
			prev = cur;
		}
	}
	for (t = 60000; t <= 92000; t += 2000) {
		unsigned int prev = BC250_DPM_THERMAL_FLOOR_LEVEL;
		for (p = 0; p <= 150000; p += 5000) {
			unsigned int cur = bc250_dpm_ss_manifold_cap(
				t, (unsigned int)p, BC250_DPM_THERMAL_FLOOR_LEVEL, BC250_DPM_TOP_LEVEL);
			CHECK(cur >= prev);
			prev = cur;
		}
	}

	/* 2c. CPU-driven Tctl spike (72->85 C in 4 s) must NOT slam GPU by -500 MHz,
	 * while an identical GPU-driven spike DOES shed GPU cap rapidly. */
	bc250_dpm_ss_init(&s_cpu, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_init(&s_gpu, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s_cpu, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s_gpu, BC250_DPM_TOP_LEVEL);

	for (i = 0; i < 160u; i++) {
		int tctl = 72000 + (int)((13000u * i) / 159u); /* +3250 mC/s */

		in = base_input();
		in.busy_permille = 920u;
		in.tctl_mc = tctl;
		in.tgfx_mc = 70000;
		in.p_socket_mw = 95000u;
		in.p_cpu_mw = 68000u;
		in.p_gfx_mw = 16000u;
		bc250_dpm_ss_step(&s_cpu, &in, &out_cpu);
		bc250_dpm_ss_set_level(&s_cpu, out_cpu.target_gpu_level);

		in.tgfx_mc = tctl;
		in.p_socket_mw = 135000u;
		in.p_gfx_mw = 95000u;
		in.p_cpu_mw = 20000u;
		bc250_dpm_ss_step(&s_gpu, &in, &out_gpu);
		bc250_dpm_ss_set_level(&s_gpu, out_gpu.target_gpu_level);
	}
	CHECK(bc250_dpm_level_mhz(out_cpu.target_gpu_level) >= 1700u);
	CHECK(bc250_dpm_level_mhz(out_gpu.target_gpu_level) < bc250_dpm_level_mhz(out_cpu.target_gpu_level));
	CHECK(s_gpu.thermal_cap < s_cpu.thermal_cap);
}

static void test_burst_sweep_54_cases(void)
{
	/* 3 start clocks x 3 ambient/start temps x 3 heat loads x 2 thermal capacitances = 54 scenarios. */
	const unsigned int start_mhz[3] = { 1500u, 1800u, 2000u };
	const int start_mc[3] = { 74000, 78000, 81000 };
	const int heat_gain[3] = { 140, 175, 210 }; /* mC/s at 2000 MHz scaled by (mhz/1000)^2 */
	const int tau_scale[2] = { 10, 14 };        /* thermal response speed divisor */
	unsigned int c_idx, t_idx, h_idx, k_idx;
	int worst_peak_mc = 0;
	unsigned int stops = 0u;

	for (c_idx = 0; c_idx < 3u; c_idx++) {
		for (t_idx = 0; t_idx < 3u; t_idx++) {
			for (h_idx = 0; h_idx < 3u; h_idx++) {
				for (k_idx = 0; k_idx < 2u; k_idx++) {
					struct bc250_dpm_ss s;
					struct bc250_dpm_ss_input in;
					struct bc250_dpm_ss_output out;
					int start_lvl = bc250_dpm_level_of(start_mhz[c_idx]);
					int temp_q8 = start_mc[t_idx] * 256;
					int peak_mc = start_mc[t_idx];
					unsigned int step;

					CHECK(start_lvl >= 0);
					bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
					bc250_dpm_ss_set_level(&s, (unsigned int)start_lvl);

					for (step = 0; step < 800u; step++) { /* 20 s @ 25 ms */
						unsigned int mhz = bc250_dpm_level_mhz(s.level);
						int cur_mc = temp_q8 / 256;
						int p_gpu_w = (int)((mhz * mhz) / 36000u); /* ~111 W @ 2000 MHz, ~28 W @ 1000 MHz */
						int drive_mc_s = (p_gpu_w * heat_gain[h_idx]) / tau_scale[k_idx] -
								 ((cur_mc - 58000) * 65) / 1000;
						temp_q8 += (drive_mc_s * 256) / 40; /* 25 ms = 1/40 s */
						cur_mc = temp_q8 / 256;
						if (cur_mc > peak_mc) peak_mc = cur_mc;

						in = base_input();
						in.busy_permille = 980u;
						in.tctl_mc = cur_mc;
						in.tgfx_mc = cur_mc - 500;
						in.p_gfx_mw = (unsigned int)(p_gpu_w * 1000);
						in.p_cpu_mw = 20000u;
						in.p_socket_mw = in.p_gfx_mw + in.p_cpu_mw + 10000u;
						bc250_dpm_ss_step(&s, &in, &out);
						bc250_dpm_ss_set_level(&s, out.target_gpu_level);
					}
					if (peak_mc > worst_peak_mc) worst_peak_mc = peak_mc;
					if (peak_mc >= 92000) stops++;
				}
			}
		}
	}
	CHECK(stops == 0u);
	CHECK(worst_peak_mc < 88500);
}

static void test_layer3_coupled_allocator_idle_compute(void)
{
	struct bc250_dpm_ss s;
	struct bc250_dpm_ss_input in;
	struct bc250_dpm_ss_output out;
	unsigned int i, cap_after_gpu_bound;

	/* 3a. GPU-bound warm workload proactively lowers CPU cap to shift thermal headroom to GPU. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_TOP_LEVEL);
	in = base_input();
	in.busy_permille = 960u;
	in.cpu_c0_permille = 450u;
	in.tctl_mc = 84500;
	in.tgfx_mc = 83500;
	in.p_gfx_mw = 80000u;
	in.p_cpu_mw = 35000u;
	in.p_socket_mw = 125000u;
	for (i = 0; i < 200u; i++) { /* 5 s */
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	cap_after_gpu_bound = out.target_cpu_cap_mhz;
	CHECK(cap_after_gpu_bound >= BC250_JOINT_MIN_MHZ && cap_after_gpu_bound < 3500u);

	/* 3b. CPU-bound transition (low GPU busy, high CPU C0) releases CPU cap promptly. */
	in.busy_permille = 450u;
	in.cpu_c0_permille = 920u;
	in.tctl_mc = 81000;
	in.tgfx_mc = 68000;
	in.p_gfx_mw = 20000u;
	in.p_cpu_mw = 60000u;
	for (i = 0; i < 400u; i++) { /* 10 s */
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(out.target_cpu_cap_mhz == 0u);

	/* 3c. Idle state entry after idle_hold_ms quiet ticks and 1-tick fast exit on burst. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	s.idle_level = (unsigned int)bc250_dpm_level_of(BC250_DPM_IDLE_MHZ);
	s.idle_hold_ms = 1000u;
	s.idle_busy_permille = 20u;
	s.idle_leave_permille = 150u;
	bc250_dpm_ss_set_level(&s, BC250_DPM_FLOOR_LEVEL);
	in = base_input();
	in.busy_permille = 0u;
	in.ring_busy = 0;
	in.tctl_mc = 55000;
	in.tgfx_mc = 55000;
	for (i = 0; i < 60u; i++) { /* 1.5 s quiet */
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(s.idle == 1 && out.target_gpu_level == s.idle_level);
	in.busy_permille = 600u;
	in.ring_busy = 1;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(s.idle == 0 && out.target_gpu_level >= BC250_DPM_FLOOR_LEVEL);

	/* 3d. Compute profile raises clock at moderate busy (550 permille) where graphics thresholds hold. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_FLOOR_LEVEL);
	in = base_input();
	in.busy_permille = 550u;
	in.tctl_mc = 60000;
	in.tgfx_mc = 60000;
	in.compute_contexts = 1u;
	for (i = 0; i < 80u; i++) {
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(s.compute_set == 1);
	CHECK(out.target_gpu_level > BC250_DPM_FLOOR_LEVEL);
}

static void test_closed_loop_plant_1000s(void)
{
	struct bc250_dpm_ss s;
	struct bc250_dpm_ss_input in;
	struct bc250_dpm_ss_output out;
	int t_gpu_q8 = 62000 * 256;
	int t_cpu_q8 = 62000 * 256;
	int steady_peak_mc = 0;
	unsigned int tick;
	unsigned int rng = 0x5A17C3D1u;

	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_FLOOR_LEVEL);

	/* 1000 s = 40,000 ticks @ 25 ms with alternating GPU-bound gameplay and CPU shader-compile bursts. */
	for (tick = 0; tick < 40000u; tick++) {
		unsigned int phase = (tick / 800u) % 4u; /* 20 s phases */
		unsigned int gpu_mhz = bc250_dpm_level_mhz(s.level);
		unsigned int cpu_mhz = s.cpu_cap_mhz ? s.cpu_cap_mhz : 3500u;
		unsigned int gpu_busy = (phase == 2u) ? 550u : 940u;
		unsigned int cpu_c0 = (phase == 2u) ? 880u : 480u;
		int p_gpu_w = (int)(((gpu_mhz * gpu_mhz) / 42000u) * gpu_busy / 1000u + 8u);
		int p_cpu_w = (int)(((cpu_mhz * cpu_mhz) / 260000u) * cpu_c0 / 1000u + 10u);
		int t_gpu_mc = t_gpu_q8 / 256;
		int t_cpu_mc = t_cpu_q8 / 256;
		int tctl_mc;
		int noise;

		/* Coupled shared-heatsink two-node thermal update. */
		int d_gpu = p_gpu_w * 55 + (t_cpu_mc - t_gpu_mc) * 2 / 5 - (t_gpu_mc - 42000) * 95 / 1000;
		int d_cpu = p_cpu_w * 70 + (t_gpu_mc - t_cpu_mc) * 2 / 5 - (t_cpu_mc - 42000) * 105 / 1000;
		t_gpu_q8 += (d_gpu * 256) / 40;
		t_cpu_q8 += (d_cpu * 256) / 40;
		t_gpu_mc = t_gpu_q8 / 256;
		t_cpu_mc = t_cpu_q8 / 256;

		rng = rng * 1664525u + 1013904223u;
		noise = (int)((rng >> 24) % 401u) - 200; /* +/- 0.2 C sensor jitter */
		tctl_mc = (t_cpu_mc > t_gpu_mc ? t_cpu_mc : t_gpu_mc) + noise;
		if (tick >= 4000u && tctl_mc > steady_peak_mc) steady_peak_mc = tctl_mc;

		in = base_input();
		in.busy_permille = gpu_busy;
		in.tctl_mc = tctl_mc;
		in.tgfx_mc = t_gpu_mc + (noise / 2);
		in.p_gfx_mw = (unsigned int)(p_gpu_w * 1000);
		in.p_cpu_mw = (unsigned int)(p_cpu_w * 1000);
		in.p_socket_mw = in.p_gfx_mw + in.p_cpu_mw + 12000u;
		in.cpu_c0_permille = cpu_c0;
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(steady_peak_mc < 87300);
}

static void test_fuzz_100k_invariants(void)
{
	struct bc250_dpm_ss s;
	struct bc250_dpm_ss_input in;
	struct bc250_dpm_ss_output out;
	unsigned int rng = 0xDEADBEEFu;
	unsigned int i;

	bc250_dpm_ss_init(&s, BC250_DPM_OC_TOP_LEVEL);
	s.idle_level = (unsigned int)bc250_dpm_level_of(BC250_DPM_IDLE_MHZ);
	s.idle_hold_ms = 500u;
	s.idle_busy_permille = 50u;
	s.idle_leave_permille = 200u;

	for (i = 0; i < 100000u; i++) {
		unsigned int r0, r1, r2, r3;
		rng = rng * 1664525u + 1013904223u; r0 = rng;
		rng = rng * 1664525u + 1013904223u; r1 = rng;
		rng = rng * 1664525u + 1013904223u; r2 = rng;
		rng = rng * 1664525u + 1013904223u; r3 = rng;

		if ((i % 5000u) == 0u) {
			s.subfloor_refused = (int)(r0 & 1u);
			s.stable = (int)((r0 >> 1) & 1u);
			s.tune.power_cap_w = ((r0 >> 2) & 3u) == 0u ? 0u : (60u + (((r0 >> 4) % 19u) * 5u));
		}

		memset(&in, 0, sizeof(in));
		in.busy_permille = r0 % 1200u; /* intentionally test out-of-range > 1000 clamping */
		in.tctl_mc = (int)(r1 % 130000u) - 10000;
		in.tctl_valid = (r1 & 0xF0000000u) ? 1 : 0;
		in.tgfx_mc = (int)((r1 >> 8) % 130000u) - 10000;
		in.tgfx_valid = (r1 & 0x08000000u) ? 1 : 0;
		in.p_socket_mw = (r2 % 400000u);
		in.p_gfx_mw = (r2 >> 4) % 250000u;
		in.p_cpu_mw = (r2 >> 8) % 150000u;
		in.power_valid = (r2 & 0x80000000u) ? 1 : 0;
		in.cpu_c0_permille = r3 % 1200u;
		in.cpu_c0_valid = (r3 & 1u) ? 1 : 0;
		in.cpu_ready = (r3 & 2u) ? 1 : 0;
		in.cpu_base_mhz = 2000u + (((r3 >> 2) % 20u) * 100u);
		in.joint_enabled = (r3 & 0x80u) ? 1 : 0;
		in.dt_ms = (r3 >> 8) % 1200u;
		in.ring_busy = (r3 >> 20) & 1;
		in.sdma_permille = (r3 >> 21) % 1001u;
		in.compute_contexts = (r3 >> 28) & 3u;

		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);

		CHECK(out.target_gpu_level <= s.max_level);
		/* Forbidden 550..750 MHz levels (indices 1..5) must NEVER be selected. */
		CHECK(out.target_gpu_level == 0u || out.target_gpu_level >= BC250_DPM_THERMAL_FLOOR_LEVEL);
		if (s.subfloor_refused)
			CHECK(out.target_gpu_level >= BC250_DPM_FLOOR_LEVEL);
		CHECK(out.alpha_gpu_q10 >= BC250_DPM_SS_ALPHA_MIN_Q10 &&
		      out.alpha_gpu_q10 <= BC250_DPM_SS_ALPHA_MAX_Q10);
		CHECK(out.throttle < BC250_DPM_THROTTLE_COUNT);
		CHECK(out.joint_reason < BC250_JOINT_REASON_COUNT);
		CHECK((bc250_dpm_level_mhz(out.target_gpu_level) % 50u) == 0u);
		if (out.target_cpu_cap_mhz != 0u) {
			CHECK(out.target_cpu_cap_mhz >= BC250_JOINT_MIN_MHZ);
			CHECK((out.target_cpu_cap_mhz % 100u) == 0u);
			CHECK(out.target_cpu_cap_mhz < in.cpu_base_mhz);
		}
	}
}

static void test_audit_regressions(void)
{
	struct bc250_dpm_ss s;
	struct bc250_dpm_ss_input in;
	struct bc250_dpm_ss_output out;
	struct bc250_dpm_governor gov;
	unsigned int i;

	/* 1. Idle exit at >= 85 C (and 79..84 C) jumps straight to floor (1000 MHz), never trapped at 500 MHz or 550-750 MHz. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	s.idle_hold_ms = 200u;
	in = base_input();
	in.busy_permille = 0u;
	in.ring_busy = 0;
	for (i = 0; i < 10; i++) {
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(s.idle == 1 && out.target_gpu_level == 0u && out.throttle == BC250_DPM_THROTTLE_IDLE && s.idle_entries == 1u);
	/* Sudden load while die is 86 C: must jump directly to 1000 MHz (level 10), not stay at 500 MHz or 550 MHz. */
	in.busy_permille = 950u;
	in.tctl_mc = 86000;
	in.tgfx_mc = 86000;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(s.idle == 0 && out.target_gpu_level == BC250_DPM_FLOOR_LEVEL && s.idle_exits == 1u && s.idle_fast_exits == 1u);

	/* 2. Sensor-blind or >= 87 C forces immediate exit from 500 MHz idle back to floor (1000 MHz). */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	s.idle_hold_ms = 200u;
	in = base_input();
	in.busy_permille = 0u;
	in.ring_busy = 0;
	for (i = 0; i < 10; i++) {
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(s.idle == 1 && out.target_gpu_level == 0u);
	in.tctl_valid = 0;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(s.idle == 0 && out.target_gpu_level == BC250_DPM_FLOOR_LEVEL && out.throttle == BC250_DPM_THROTTLE_SENSOR);

	/* 3. subfloor_refused clamps power_cap_level >= BC250_DPM_FLOOR_LEVEL and disables idle. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	s.power_cap_level = BC250_DPM_THERMAL_FLOOR_LEVEL; /* 800 MHz */
	s.thermal_cap = BC250_DPM_THERMAL_FLOOR_LEVEL;
	s.subfloor_refused = 1;
	in = base_input();
	in.busy_permille = 0u;
	for (i = 0; i < 50; i++) {
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
		CHECK(out.target_gpu_level >= BC250_DPM_FLOOR_LEVEL);
		CHECK(s.power_cap_level >= BC250_DPM_FLOOR_LEVEL);
		CHECK(s.idle == 0);
	}

	/* 4. Removing runtime power_cap_w resets power_cap_level immediately even when metrics are stale. */
	bc250_dpm_init(&gov, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	s.tune.power_cap_w = 80u;
	s.power_cap_level = BC250_DPM_FLOOR_LEVEL;
	gov.tune.power_cap_w = 0u;
	bc250_dpm_ss_sync_config(&s, &gov);
	CHECK(s.power_cap_level == BC250_DPM_TOP_LEVEL);

	/* 5. Idle CPU power excursion does not slam power_cap_level straight to 800 MHz. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	s.tune.power_cap_w = 80u;
	s.idle_hold_ms = 100u;
	in = base_input();
	in.busy_permille = 0u;
	in.ring_busy = 0;
	for (i = 0; i < 6; i++) {
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(s.idle == 1 && s.level == 0u);
	in.p_socket_mw = 90000u; /* 10 W over 80 W cap while GPU idle at 500 MHz */
	for (i = 0; i < 20; i++) /* 500 ms -> 1 step down from top (30 -> 29), NOT straight to 6 */
		bc250_dpm_ss_step(&s, &in, &out);
	CHECK(s.power_cap_level == BC250_DPM_TOP_LEVEL - 1u);

	/* 6. Stalled dt_ms > MAX_DT_MS resets OLS rings; sensor outage invalidates stale rings. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	in = base_input();
	in.tctl_mc = 70000;
	for (i = 0; i < 60; i++) {
		in.tctl_mc += 60; /* +2400 mC/s */
		bc250_dpm_ss_step(&s, &in, &out);
	}
	CHECK(out.dtctl_fast_mc_s > 1500);
	/* Sleep gap > MAX_DT_MS must clear both rings and report 0 slope on wake. */
	in.dt_ms = 5000u;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.dtctl_fast_mc_s == 0 && out.dtctl_slow_mc_s == 0 && s.rate_count == 1u);

	/* 7. Layer 1 87 C backstop carries cap_ms into hot_ms and is not reset by manifold steps. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	s.level = BC250_DPM_TOP_LEVEL;
	s.thermal_cap = BC250_DPM_TOP_LEVEL;
	s.cap_ms = 150u; /* < 250 ms hot_step_ms */
	in = base_input();
	in.tctl_mc = 87000;
	in.tgfx_mc = 87000;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(s.hot == 1 && s.hot_ms == 175u); /* 150 + 25 carried over */
	for (i = 0; i < 3; i++) { /* +75 ms -> reaches 250 ms total, steps down without waiting 450 ms */
		bc250_dpm_ss_step(&s, &in, &out);
		bc250_dpm_ss_set_level(&s, out.target_gpu_level);
	}
	CHECK(s.thermal_cap == BC250_DPM_TOP_LEVEL - 1u);
}

/*
 * The order of the rules inside one step.
 *
 * The chain's later rules read what the earlier ones wrote, so a pair that changes places can leave the
 * clock of the tick where it was and still change the CPU cap, the reason or a reported slope. The cases
 * below take the shortest input that tells one such pair apart, and their expected values from the layer
 * that pair belongs to (driver/shim/include/bc250_dpm_ss.h). Three pairs of rules are covered: the socket
 * power ceiling before the CPU allocator, the dual-hot arm before the GPU-bound arm, and the attribution
 * after the demand layer. A fourth case holds an order inside one rule, ss_measure: the two slope windows
 * before this tick's reading. Each was proved by an exchange of the two in a copy of bc250_dpm_ss.c and a
 * run of the whole suite against it: its own case fails and the other cases pass. The reason cases are two,
 * one for each side of the pair, and the exchange is caught by the second of them.
 */
static void test_rule_order(void)
{
	struct bc250_dpm_ss s;
	struct bc250_dpm_ss_input in;
	struct bc250_dpm_ss_output out;
	unsigned int i;

	/* The socket power ceiling of Layer 1 runs before the CPU allocator of Layer 3. The ceiling marks the
	 * tick as over the socket power, and the allocator's second arm then steps the CPU down on that mark
	 * exactly as it does at 87 C, whatever the die reads. One tick 50 W over a 100 W user cap on a 65 C
	 * die therefore takes the first 200 MHz step off the CPU at once. With the allocator first the mark is
	 * still clear, the tick falls through to the free arm, and the CPU keeps its whole boost while the
	 * socket stays over its cap. The transient rate shed hands the allocator the same kind of mark from
	 * Layer 2 and reaches it over the same seam. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_TOP_LEVEL);
	s.tune.power_cap_w = 100u;
	in = base_input();
	in.p_socket_mw = 150000u;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(in.tctl_mc < BC250_DPM_HOT_MC);		/* the die alone would cap nothing */
	CHECK(out.joint_reason == BC250_JOINT_CAPPING);
	CHECK(out.target_cpu_cap_mhz == in.cpu_base_mhz - BC250_JOINT_STEP_MHZ);

	/* Inside the allocator the dual-hot arm stands before the GPU-bound arm. Dual hot gives up the CPU
	 * boost band above 3200 MHz at once when both engines are busy and the die is at 84 C, where the
	 * GPU-bound arm would instead start its 1000 ms engage timer and cap nothing in this tick. The shares
	 * below make both arms true at the same time (the GPU share over the bound threshold and 100 permille
	 * above the CPU's, the CPU share over 750, the die at 85 C), so the order alone decides the answer:
	 * one 200 MHz step off the 3500 MHz base, and the reason is a cap and not a wait. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_TOP_LEVEL);
	s.gpu_busy_fast = 900u;
	s.gpu_busy_slow = 900u;
	s.cpu_busy_slow = 780u;
	in = base_input();
	in.busy_permille = 900u;
	in.cpu_c0_permille = 800u;
	in.tctl_mc = 85000;
	in.tgfx_mc = 85000;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(s.gpu_busy_slow >= 750u && s.cpu_busy_slow >= 750u && in.tctl_mc >= 84000);
	CHECK(s.gpu_busy_slow >= BC250_JOINT_BOUND_PERMILLE &&
	      s.gpu_busy_slow - s.cpu_busy_slow >= 100u);
	CHECK(out.joint_reason == BC250_JOINT_CAPPING);
	CHECK(out.target_cpu_cap_mhz == in.cpu_base_mhz - BC250_JOINT_STEP_MHZ);

	/* The throttle attribution runs after the demand layer, so it sees the target the layer chose.
	 * Held at the lab floor by SetStablePowerState the reason is STABLE and not a ceiling. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_TOP_LEVEL);
	s.stable = 1;
	in = base_input();
	in.busy_permille = 1000u;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.throttle == BC250_DPM_THROTTLE_STABLE);
	CHECK(out.target_gpu_level == BC250_DPM_FLOOR_LEVEL);

	/* A ceiling that strictly holds the demand down names itself, and thermal wins a tie. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_FLOOR_LEVEL);
	s.thermal_cap = BC250_DPM_FLOOR_LEVEL;
	s.power_cap_level = BC250_DPM_FLOOR_LEVEL;
	s.gpu_busy_fast = 1000u;
	s.gpu_busy_slow = 1000u;
	in = base_input();
	in.busy_permille = 1000u;
	in.tctl_mc = 70000;
	in.tgfx_mc = 70000;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.throttle == BC250_DPM_THROTTLE_THERMAL_ZONE);

	/* Layer 2 fits its two slopes over a consistent full window, measured before this tick's reading joins
	 * it (the last statement of ss_measure in bc250_dpm_ss.c), so the slope a tick reports belongs to the
	 * ticks before it. A fresh state therefore reports no slope at all, and after forty flat ticks have filled
	 * the 1 s window the tick that jumps 2 C still reports the flat window's zero; the tick after it
	 * reports the rise. With the ring written first the jump would be inside the window of its own tick. */
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_FLOOR_LEVEL);
	in = base_input();
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.dtctl_fast_mc_s == 0);
	CHECK(out.dtctl_slow_mc_s == 0);
	bc250_dpm_ss_init(&s, BC250_DPM_TOP_LEVEL);
	bc250_dpm_ss_set_level(&s, BC250_DPM_FLOOR_LEVEL);
	in = base_input();
	in.tctl_mc = 70000;
	in.tgfx_mc = 70000;
	for (i = 0; i < BC250_DPM_RATE_TICKS; i++)
		bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.dtctl_fast_mc_s == 0);
	in.tctl_mc = 72000;
	in.tgfx_mc = 72000;
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.dtctl_fast_mc_s == 0);
	bc250_dpm_ss_step(&s, &in, &out);
	CHECK(out.dtctl_fast_mc_s > 0);
}
int main(void)
{
	test_rule_order();
	test_layer1_safety();
	test_layer2_attribution_and_manifold();
	test_burst_sweep_54_cases();
	test_layer3_coupled_allocator_idle_compute();
	test_closed_loop_plant_1000s();
	test_fuzz_100k_invariants();
	test_audit_regressions();
	printf("dpm-ss policy: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
