/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Coupled pure-integer Q10 state-space GPU/CPU DPM governor for the BC-250 APU.
 *
 * Replaces decoupled scalar loops with a three-layer fixed-point controller (zero floating-point types or
 * operations, safe under WDK /kernel and -mgeneral-regs-only):
 *   Layer 1: Non-bypassable hardware safety envelope (sensor-blind floor, 90 C critical clamp, 87 C unconditional
 *            hot backstop, and 270 W hard PSU guard below the 300 W PSU limit, plus optional user power_cap_w).
 *   Layer 2: Thermal source attribution (alpha_gpu_q10 in [256, 1024] from Tctl vs Tgfx and rail power split),
 *            proportional coupled transient rate shedding (eliminating false -500 MHz GPU slams on CPU-driven
 *            Tctl spikes while preserving fast GPU burst protection), and a 5x4 bilinear fixed-point ceiling
 *            manifold F_cap_gpu(teff_gpu, p_margin_mw).
 *   Layer 3: Coupled (gpu_busy, cpu_busy) bottleneck allocator with dual-rate EMA, smooth thermal-margin raise
 *            envelope, idle state, proactive GPU-bound CPU capping, CPU-bound release protection, and dual-hot
 *            marginal-efficiency tie-breaking.
 *
 * Strictly gated in the KMD behind positive BC-250 board identification and opt-in REG_DWORD DpmGovernorMode = 1.
 * All outputs map directly onto the existing 50 MHz clock grid, V/F curve, and RUN_DPM ABI 1..4 telemetry.
 */
#ifndef BC250_DPM_SS_H
#define BC250_DPM_SS_H

#include "bc250_dpm.h"

/* Fixed-point Q10 scale: 1024 == 1.0. */
#define BC250_DPM_SS_Q10_ONE        1024
#define BC250_DPM_SS_ALPHA_MIN_Q10  256
#define BC250_DPM_SS_ALPHA_MAX_Q10  1024

/* Hard PSU safety guard: 270 W (30 W margin below the 300 W Metalfish PSU). */
#define BC250_DPM_SS_PSU_GUARD_MW   270000u

/* Coupled CPU cap timings (pure integer milliseconds). */
#define BC250_DPM_SS_CPU_ENGAGE_MS  1000u
#define BC250_DPM_SS_CPU_STEP_MS    2000u
#define BC250_DPM_SS_CPU_HOT_MS     1000u
#define BC250_DPM_SS_CPU_FREE_MS    1000u
#define BC250_DPM_SS_CPU_COOL_MS    6000u

/* Bilinear ceiling manifold grid dimensions. */
#define BC250_DPM_SS_LUT_T_N        5u
#define BC250_DPM_SS_LUT_P_N        4u

struct bc250_dpm_ss_input {
	unsigned int    busy_permille;      /* GRBM GUI_ACTIVE 0..1000 */
	int             tctl_mc;            /* raw die hotspot Tctl in mC */
	int             tctl_valid;         /* 0/1 */
	int             tgfx_mc;            /* SMU GfxTemperature in mC (gfx_cc * 10); fallback tctl_mc if !tgfx_valid */
	int             tgfx_valid;         /* 0/1 */
	unsigned int    p_socket_mw;        /* max(SocketPowerMw, SocketPowerAvgMw) in mW */
	unsigned int    p_gfx_mw;           /* VDDCR_GFX power in mW */
	unsigned int    p_cpu_mw;           /* VDDCR_VDD (CPU/SoC) power in mW */
	int             power_valid;        /* 0/1 */
	unsigned int    cpu_c0_permille;    /* mean core C0 residency 0..1000 */
	int             cpu_c0_valid;       /* 0/1 */
	int             cpu_ready;          /* CPU joint cap interface ready */
	unsigned int    cpu_base_mhz;       /* CPU base/operator clock limit in MHz */
	int             joint_enabled;      /* 1 when DpmJointGovernor is active */
	unsigned int    dt_ms;              /* elapsed ms since previous tick */
	int             ring_busy;          /* 0/1 */
	unsigned int    sdma_permille;      /* 0..1000 */
	unsigned int    compute_work;   /* 0/1: compute work at this tick */
	unsigned int    curve_serial;       /* V/F curve generation */
};

struct bc250_dpm_ss_output {
	unsigned int    target_gpu_level;   /* 0..BC250_DPM_OC_TOP_LEVEL (50 MHz grid) */
	unsigned int    target_cpu_cap_mhz; /* 0 = uncapped, else BC250_JOINT_MIN_MHZ..cpu_base_mhz-100 */
	unsigned int    throttle;           /* enum bc250_dpm_throttle */
	unsigned int    joint_reason;       /* enum bc250_joint_reason */
	int             alpha_gpu_q10;      /* diagnostic attribution weight [256..1024] */
	int             teff_gpu_mc;        /* attributed effective GPU temperature in mC */
	int             dtctl_fast_mc_s;    /* 1 s OLS Tctl rate in mC/s */
	int             dtctl_slow_mc_s;    /* 5 s OLS Tctl slope in mC/s */
	unsigned int    manifold_cap_level; /* raw bilinear manifold ceiling level */
};

struct bc250_dpm_ss {
	/* Running GPU clock & limits. */
	unsigned int    level;              /* current applied GPU level */
	unsigned int    max_level;          /* configured ceiling (DpmMaxMHz) */
	unsigned int    thermal_cap;        /* active thermal/manifold ceiling level */
	unsigned int    power_cap_level;    /* active power-cap ceiling level */
	unsigned int    throttle;           /* enum bc250_dpm_throttle */
	int             stable;             /* SetStablePowerState */
	int             subfloor_refused;   /* 1 if sub-floor transition was refused */

	/* Active tuning & compute profile (synced from Gov.tune / Gov.compute). */
	struct bc250_dpm_tune tune;
	int             compute_on;
	unsigned int    compute_up, compute_target, compute_down;
	int             compute_set;
	unsigned int    compute_work;

	/* Idle state configuration & counters. */
	int             idle_on;
	unsigned int    idle_level;
	unsigned int    idle_hold_ms;
	unsigned int    idle_busy_permille;
	unsigned int    idle_leave_permille;
	int             idle;
	unsigned int    idle_quiet_ms;
	unsigned long long idle_work_accum;
	unsigned int    idle_work_ms;
	unsigned int    idle_entries;
	unsigned int    idle_exits;
	unsigned int    idle_fast_exits;
	unsigned int    idle_slow_exits;
	unsigned int    idle_total_ms;

	/* Dual-rate EMA busy estimators (GPU & CPU) and hold timers. */
	unsigned int    gpu_busy_fast;      /* alpha = 1/2 */
	unsigned int    gpu_busy_slow;      /* alpha = 1/8 */
	unsigned int    cpu_busy_slow;      /* alpha = 1/8 */
	unsigned int    down_ms;
	unsigned int    raise_ms;
	unsigned int    hot_ms;
	unsigned int    cap_ms;
	unsigned int    zone_ms;
	unsigned int    soft_ms;
	unsigned int    power_step_ms;
	unsigned int    power_rel_ms;
	unsigned int    zone_quiet_ms;
	int             hot;
	int             zone;

	/* 5 s OLS slow slope ring (20 slots @ 250 ms). */
	int             slope_mc[BC250_DPM_ZONE_SLOPE_SLOTS];
	unsigned long long slope_ms[BC250_DPM_ZONE_SLOPE_SLOTS];
	unsigned int    slope_head, slope_count, slope_acc_ms;
	unsigned long long clock_ms;

	/* 1 s OLS fast rate ring (40 slots @ 25 ms). */
	int             rate_mc[BC250_DPM_RATE_TICKS];
	unsigned long long rate_ms_ring[BC250_DPM_RATE_TICKS];
	unsigned int    rate_head, rate_count;
	unsigned int    rate_over_ms;
	unsigned int    rate_cool_ms;
	unsigned int    rate_steps;
	unsigned int    rate_levels;
	int             rate_last_mc_per_s;
	unsigned int    rate_cap_from;

	/* Coupled CPU cap state. */
	unsigned int    cpu_cap_mhz;        /* 0 = uncapped */
	unsigned int    joint_reason;       /* enum bc250_joint_reason */
	unsigned int    cpu_engage_ms;
	unsigned int    cpu_step_ms;
	unsigned int    cpu_free_ms;
	unsigned int    cpu_cool_ms;

	/* Last attribution diagnostics & ABI-mirrored counters. */
	int             last_alpha_q10;
	int             last_teff_gpu_mc;
	unsigned int    last_want;
	unsigned int    thermal_events;
	unsigned int    power_events;
	unsigned int    power_releases;
	unsigned int    compute_entries;
	unsigned int    compute_ticks;
	unsigned int    zone_steps;
	unsigned int    zone_ticks;
	unsigned int    floor_ticks;
};

/* Initializes state-space governor with ceiling max_level and default tune/idle parameters. */
void bc250_dpm_ss_init(struct bc250_dpm_ss *s, unsigned int max_level);

/* Copies tuning, compute profile, and idle settings from a configured bc250_dpm_governor. */
void bc250_dpm_ss_sync_config(struct bc250_dpm_ss *s, const struct bc250_dpm_governor *g);

/* Records an applied GPU level (after hardware transition or resync). */
void bc250_dpm_ss_set_level(struct bc250_dpm_ss *s, unsigned int level);

/* Leaves idle cleanly (resetting the quiet window) and increments idle_exits if currently idle. */
void bc250_dpm_ss_idle_leave(struct bc250_dpm_ss *s);

/* Handles a power-down / pause transition (leaves idle, resets OLS rings and coupled CPU cap). */
void bc250_dpm_ss_pause(struct bc250_dpm_ss *s);

/* Resets the coupled CPU cap state (on stop, pause, or give-up). */
void bc250_dpm_ss_reset_cpu_cap(struct bc250_dpm_ss *s);

/* Pure helper: compute thermal source attribution alpha_gpu_q10 in [256..1024]. */
int bc250_dpm_ss_alpha_q10(int tctl_mc, int tgfx_mc, int tgfx_valid,
			   unsigned int p_gfx_mw, unsigned int p_cpu_mw, int power_valid);

/* Pure helper: evaluate 5x4 bilinear Q10 ceiling manifold level in [thermal_floor..max_level]. */
unsigned int bc250_dpm_ss_manifold_cap(int teff_gpu_mc, unsigned int p_margin_mw,
				       unsigned int thermal_floor, unsigned int max_level);

/* Advances the coupled state-space governor by one tick (pure integer, zero float). */
void bc250_dpm_ss_step(struct bc250_dpm_ss *s, const struct bc250_dpm_ss_input *in,
		       struct bc250_dpm_ss_output *out);

#endif
