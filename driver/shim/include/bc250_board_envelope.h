/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// BC-250 board operating envelope. Not an AMD-wide chip capability.
#ifndef BC250_BOARD_ENVELOPE_H
#define BC250_BOARD_ENVELOPE_H
#define BC250_CLOCK_MIN_MHZ 500u        /* the table's lowest clock: the idle point, below the lab floor */
#define BC250_CLOCK_FLOOR_MHZ 1000u     /* the lab point, and the lowest clock the load may ask for */
#define BC250_CLOCK_CEILING_MHZ 2000u
#define BC250_CLOCK_STEP_MHZ 50u
#define BC250_CLOCK_LEVELS 31u
#define BC250_CLOCK_FLOOR_MV 820u
#define BC250_CLOCK_WIDE_FLOOR_MV 700u   /* opt-in wide GPU undervolt floor (CYAN_SKILLFISH_VDDC_MIN, Issue #48) */
#define BC250_CLOCK_CEILING_MV 1000u
#define BC250_CLOCK_HOT_MC 87000     /* no raise of clock or voltage at or above this (since 2026-10-01; was 85000) */
#define BC250_CURVE_UNDERVOLT_MV 25u    /* how far under the table's line one level may go */
#define BC250_CURVE_WIDE_UNDERVOLT_MV 300u /* opt-in wide GPU undervolt depth (reaches 700 mV across 1000..2000 MHz) */
#define BC250_CPU_MIN_MHZ		2800u
#define BC250_CPU_MAX_MHZ		3500u
#define BC250_CPU_MAX_MHZ_LAB		4000u
#define BC250_CPU_LAB_MIN_UV_STEPS	4u	/* about 13 to 17 mV: what the lab bound needs first */
#define BC250_CPU_UV_MAX_STEPS		16u	/* about 50 to 115 mV; the reference tool's own GUI stops at 40 */
#define BC250_CPU_WIDE_UV_MAX_STEPS	40u	/* opt-in wide CPU undervolt steps without unlocking >3500 MHz OC */
#define BC250_CPU_TEMP_MIN_C		85u
#define BC250_CPU_TEMP_MAX_C		100u	/* the firmware's own cap: the highest value an operator may choose */
/* The cap a start applies when no CpuTempC is stored, and the value a reset or a revert puts back when nothing else
 * names one. Not the firmware's 100 C: on unit A the CPU test of 3DMark Time Spy took Tctl from 81 to 93.5 C in 12 s
 * at 3500 MHz and 1.21 V with the firmware's cap, past the lab's thermal stop; with an 85 C cap the firmware held
 * 86.2 C and the run completed (BD-180, 2026-11-03). The project decision of 2026-11-04 is 87 C. Any value of the
 * band stays a choice: 100 C is the firmware's own cap. */
#define BC250_CPU_TEMP_DEFAULT_C	87u
#define BC250_CPU_REFUSE_MV		1300u
#define BC250_CPU_PLAUSIBLE_MIN_MV	700u	/* a readback outside this band is not a voltage we understand */
#define BC250_CPU_PLAUSIBLE_MAX_MV	1600u
#define BC250_CPU_STRETCH_MHZ		200u
#define BC250_CPU_GPU_BUSY_PERMILLE	500u
#define BC250_CPU_MASK_STOCK	0x77u
#define BC250_CPU_MASK_FULL	0xFFu
#define BC250_FAN_POINTS_MIN		2u
#define BC250_FAN_POINTS_MAX		8u
#define BC250_FAN_FLOOR_PCT		20u	/* a three-wire fan can stall below this and not restart by itself */
#define BC250_FAN_FULL_PCT		100u
#define BC250_FAN_TEMP_MIN_C		20u	/* curve point temperatures, the range of the BIOS Customize page */
#define BC250_FAN_TEMP_MAX_C		95u
#define BC250_FAN_EMERGENCY_ON_MC	87000
#define BC250_FAN_EMERGENCY_OFF_MC	82000	/* the DPM's own release temperature */
#define BC250_FAN_EMERGENCY_HOLD_MS	10000u
#define BC250_FAN_BOOST_BUSY_PERMILLE	850u	/* the GPU busy share of the whole step */
#define BC250_FAN_BOOST_MHZ		1000u	/* and the GFX clock at or above the lab floor */
#define BC250_FAN_BOOST_POWER_MW	85000u	/* or the socket power: idle 41 to 56 W, the LLM arm 107 to 122 W */
#define BC250_FAN_BOOST_RISE_MS		3000u	/* or the guard temperature over this window */
#define BC250_FAN_BOOST_RISE_MC		3000	/* rising by this much, which is 1 C a second */
#define BC250_FAN_BOOST_ARM_MS		2000u	/* heavy for this long: the boost engages */
#define BC250_FAN_BOOST_LOAD_MAX_MS	4000u	/* and the heavy-time account stops here */
#define BC250_FAN_BOOST_STEP_MAX_MS	1500u	/* one step pays at most this much in, so one late step arms nothing */
#define BC250_FAN_BOOST_HOLD_MS		30000u	/* after the load: the boost holds at least this long */
#define BC250_FAN_LEASE_MIN_MS		5000u
#define BC250_FAN_LEASE_MAX_MS		300000u
#define BC250_FAN_LEASE_DEFAULT_MS	30000u
#define BC250_DPM_FLOOR_LEVEL	10u
#define BC250_DPM_THERMAL_FLOOR_LEVEL	6u
#define BC250_DPM_IDLE_LEVEL	0u
#define BC250_DPM_HOT_MC		BC250_CLOCK_HOT_MC	/* 87 C: one step down, no raise */
#define BC250_DPM_WARM_MC		BC250_DPM_HOT_MC
#define BC250_DPM_HOT_STEP_MS		250u	/* the default hot step: at most one 50 MHz step down per this */

static inline int bc250_board_supported(unsigned int provider_id)
{ return provider_id == 1u; }
#define BC250_DPM_DEFAULT_MAX_MHZ 2000u /* absent ceiling, fixed startup remains 1000 MHz */
#define BC250_BOARD_CPU_STOCK_CORES 6u
#define BC250_DPM_MODE_FIXED	0u	/* the lab point, BC250_DPM_FLOOR_LEVEL, set once at start: today's behaviour */
#define BC250_DPM_MODE_DPM	1u
#define BC250_DPM_MODE_PASSIVE	2u	/* telemetry-only: never write GPU clock or voltage (for firmware/SMU governors) */
#define BC250_DPM_DEFAULT_MODE	BC250_DPM_MODE_FIXED
#define BC250_DPM_TOP_LEVEL	(BC250_CLOCK_LEVELS - 1u)
/* The opt-in overclock tiers by cooling type (docs/design/dpm.md, "Overclock tiers"; include/bc250_oc.h). A project
 * decision on third-party numbers: nobody has measured them on unit A. Each value is the highest the tier admits.
 * The defaults (BC250_DPM_DEFAULT_MAX_MHZ, BC250_CPU_TEMP_DEFAULT_C, the CPU restore baseline) do not change with
 * the tier, and the thermal
 * rules above do not change either. */
#define BC250_OC_TIER_NONE		0u	/* the qualified table and the release CPU bound: the default */
#define BC250_OC_TIER_AIR		1u
#define BC250_OC_TIER_AIO		2u	/* an all-in-one liquid cooler */
#define BC250_OC_TIER_COUNT		3u
#define BC250_OC_AIR_GPU_MAX_MHZ	2200u
#define BC250_OC_AIR_GPU_MAX_MV		1050u
#define BC250_OC_AIR_CPU_MAX_MHZ	3900u
#define BC250_OC_AIO_GPU_MAX_MHZ	2300u
#define BC250_OC_AIO_GPU_MAX_MV		1075u
#define BC250_OC_AIO_CPU_MAX_MHZ	4100u
/* Six operating points above the qualified table (2050..2300 MHz at 50 MHz step), in the same array
 * (bc250_board_gpu_points.inc). Only a tier that admits a point makes it reachable; BC250_CLOCK_LEVELS stays the
 * qualified table of 31 points (500..2000 MHz). */
#define BC250_CLOCK_OC_LEVELS		6u
#define BC250_CLOCK_ALL_LEVELS		(BC250_CLOCK_LEVELS + BC250_CLOCK_OC_LEVELS)
#define BC250_CLOCK_OC_CEILING_MHZ	2300u
#define BC250_CLOCK_OC_CEILING_MV	1075u	/* 54 mV under amdgpu's overdrive maximum of 1129 mV */
#define BC250_DPM_OC_TOP_LEVEL		(BC250_CLOCK_ALL_LEVELS - 1u)
#define BC250_CPU_OC_MAX_MHZ		4100u	/* the mailbox bound of SetMaxBoostMHz with a tier */
#define BC250_CPU_OC_UV_MAX_STEPS	40u	/* the reference tool's own stop; a tier clock needs the depth */
#define BC250_DPM_ENCODED_TAG	0xD0000000u
#define BC250_DPM_UP_PERMILLE		900u	/* at or above: raise now */
#define BC250_DPM_TARGET_PERMILLE	800u	/* a raise aims at this share at the new clock */
#define BC250_DPM_DOWN_PERMILLE		650u	/* the average below this for DOWN_HOLD_MS: one step down */
#define BC250_DPM_DOWN_HOLD_MS		200u
/* BD-329, the sustained raise: a window this long whose mean busy share is at or above the target share raises the clock
 * (bc250_dpm.h has the reasons). Every governing start runs it with this window. */
#define BC250_DPM_SUSTAIN_MS		250u
#define BC250_DPM_SUSTAIN_MIN_MS	100u	/* four governor ticks: a shorter window is one tick's noise */
#define BC250_DPM_SUSTAIN_MAX_MS	5000u
/* The compute threshold set (BD-127): the three load thresholds in force while a compute context has work.
 * Measured on unit A: a 1.7B model generating through HIP held 57.9 % GPU busy at 1000 MHz and gained 31 %
 * of its tokens a second at a 2000 MHz floor, so the clock was the limit and the graphics thresholds above
 * never asked for it. 400/300/200 answer 58 % at 1000 MHz with about 1930 MHz, which the grid and the
 * ceiling make 2000, and 47 % at 2000 MHz stays above the lowering threshold. */
#define BC250_DPM_COMPUTE_UP_PERMILLE		400u
#define BC250_DPM_COMPUTE_TARGET_PERMILLE	300u
#define BC250_DPM_COMPUTE_DOWN_PERMILLE		200u
#define BC250_DPM_COMPUTE_PROFILE		1u	/* DpmComputeProfile absent: the set is on */
/* The set is in force for this long after the last submission of a compute context. It must be longer than the pause
 * of a client that prepares its next work on the CPU, or the thresholds change between two dispatches. It must be
 * short against the life of a process that only keeps its context open. The value is chosen and not measured
 * (docs/design/dpm.md has what a longer pause costs). */
#define BC250_DPM_COMPUTE_WORK_MS		1000u
#define BC250_DPM_RAMP_KNEE_MC		70000
#define BC250_DPM_RAMP_MIN_MS		500u
#define BC250_DPM_RAMP_MAX_MS		2000u
/* BD-228: the ramp lets a raise go back at once to the highest level that a confirmed transaction set within this
 * window. A heuristic: a load that comes back after a short stall is taken to be the load that held the level. A
 * stall of about a second in a game cost 30-36 s at a reduced clock with the ramp alone (OWN3, 80 C). The thermal
 * rules stay the bound; docs/design/dpm.md lists what ends the recall. */
#define BC250_DPM_RAMP_RECALL_MS	10000u
/* BD-329: the ramp's fast lane (bc250_dpm.h has the reasons). Under this raw reading, and only while both BD-281 rules
 * are on, a raise goes up to the lane top (min of the high-clock zone and BC250_DPM_RAMP_FAST_TOP_MHZ) in one step.
 * 2 C under the shipped threshold of both BD-281 rules (80 C): on the session 367 plant a jump from 78-79 C puts the
 * hot spot at 86.4 C, from 77 C at 85.4 C. The lane also ends under rate_from_mc when a setting moves the rate rule
 * lower. */
#define BC250_DPM_RAMP_FAST_MAX_MC	78000
/* The highest clock of the lane: the clock its analysis measured (session 367 plant, rc3 replay). The lane also stops
 * at the high-clock zone's level when DpmThermalHighZoneMHz puts that lower; a higher zone setting stays the operator's
 * and moves the zone, never the lane. */
#define BC250_DPM_RAMP_FAST_TOP_MHZ	1800u
#define BC250_DPM_CRITICAL_MC		90000
#define BC250_DPM_RELEASE_MC		82000	/* below: the thermal cap rises again (HOT_MC - 5 C) */
#define BC250_DPM_RELEASE_STEP_MS	500u	/* one 50 MHz level per this, while below RELEASE_MC */
#define BC250_DPM_SOFT_DELTA_MC		4000u	/* HOT_MC - this = 83.0 C; 0: no soft release */
#define BC250_DPM_SOFT_STEP_MS		2000u
#define BC250_DPM_ZONE_DELTA_MC		1000u	/* HOT_MC - this = 86.0 C: the zone's step-down threshold; 0: no zone */
#define BC250_DPM_ZONE_STEP_MS		750u
#define BC250_DPM_ZONE_LEAD_MS		15000u	/* 0: no lead, every threshold on the raw reading */
#define BC250_DPM_ZONE_SLOPE_MS		5000u	/* the window the slope is measured over; fixed, not a tune field */
#define BC250_DPM_ZONE_SLOPE_SLOTS	20u
#define BC250_DPM_ZONE_SLOPE_SLOT_MS	(BC250_DPM_ZONE_SLOPE_MS / BC250_DPM_ZONE_SLOPE_SLOTS)
#define BC250_DPM_ZONE_SLOPE_MAX_SPAN_MS (2u * BC250_DPM_ZONE_SLOPE_MS)
#define BC250_DPM_ZONE_SLOPE_MIN_MC	200	/* the fitted rise over the ring's span must reach this */
#define BC250_DPM_ZONE_LEAD_MAX_MC	2000	/* and the lead itself never exceeds this */
#define BC250_DPM_ZONE_WORK_PERMILLE	50u
#define BC250_DPM_ZONE_QUIET_MS		BC250_DPM_IDLE_HOLD_MS
/* BD-281: the rate rule and the high-clock zone (bc250_dpm.h has the reasons). The four values with "absent" are state
 * catalog settings that the KMD reads once per start (driver/kmd/dpm.c); the others are fixed. */
#define BC250_DPM_RATE_MC_PER_S		1500u	/* DpmThermalRate absent: the rate threshold in mC/s; 0: no rate rule */
#define BC250_DPM_RATE_FROM_MC		80000u	/* DpmThermalRateFromMc absent: the rule acts from this raw reading */
#define BC250_DPM_RATE_TICKS		40u	/* the rate is fitted over the readings of the last 40 ticks: about 1 s */
#define BC250_DPM_RATE_MAX_SPAN_MS	2000u	/* a wider or older ring gives no rate */
#define BC250_DPM_RATE_CONFIRM_MS	500u	/* the rate must stay at the threshold this long before a step */
#define BC250_DPM_RATE_LEVELS		10u	/* 500 MHz off the cap per rate step (preserves < 88.5 C burst ceiling with 50 MHz hot steps and 2000 MHz default high zone) */
#define BC250_DPM_RATE_STEP_MS		1000u	/* at most one rate step per this */
#define BC250_DPM_RATE_MIN_MC_PER_S	500u
#define BC250_DPM_RATE_MAX_MC_PER_S	10000u
#define BC250_DPM_RATE_MIN_FROM_MC	70000u
#define BC250_DPM_RATE_MAX_FROM_MC	86000u
#define BC250_DPM_HIGH_ZONE_MC		80000u	/* DpmThermalHighZoneMc absent: the threshold; 0: no high-clock zone */
#define BC250_DPM_HIGH_ZONE_MHZ		2000u	/* DpmThermalHighZoneMHz absent: the zone acts while the cap is above this */
#define BC250_DPM_HIGH_ZONE_HYST_MC	1000u	/* the cap goes above HIGH_ZONE_MHZ again only under the threshold minus this */
#define BC250_DPM_HIGH_ZONE_MIN_MC	70000u
#define BC250_DPM_HIGH_ZONE_MAX_MC	86000u
#define BC250_DPM_IDLE_MHZ		500u	/* absent DpmIdleMHz: the idle point, 0 for no idle state */
#define BC250_DPM_IDLE_HOLD_MS		3000u
#define BC250_DPM_IDLE_BUSY_PERMILLE	2u	/* the window's mean busy share must stay under this */
#define BC250_DPM_IDLE_MIN_HOLD_MS	250u	/* ten governor ticks */
#define BC250_DPM_IDLE_MAX_HOLD_MS	60000u
#define BC250_DPM_IDLE_MAX_BUSY_PERMILLE 100u	/* 10 %: anything higher is not an idle GPU */
#define BC250_DPM_IDLE_EXIT_PERMILLE	500u
#define BC250_DPM_IDLE_LEAVE_PERMILLE	150u
#define BC250_DPM_IDLE_MIN_LEAVE_PERMILLE 10u	/* and always above the window's admitted entry mean */
#define BC250_DPM_IDLE_MAX_LEAVE_PERMILLE 400u	/* and always under BC250_DPM_IDLE_EXIT_PERMILLE */
#define BC250_DPM_MAX_DT_MS		1000u	/* a longer tick (a stall, a resume) counts as this */
#define BC250_DPM_CAP_MS_MAX		0x7FFFFFFFu	/* where the time since the last cap change saturates */
#define BC250_DPM_HW_SAMPLE_US		1000u
#define BC250_DPM_HW_MIN_SAMPLES	8u
#define BC250_DPM_TUNE_MIN_PERMILLE	100u
#define BC250_DPM_TUNE_MAX_PERMILLE	1000u
#define BC250_DPM_TUNE_MIN_HOLD_MS	100u	/* at most one lowering per four ticks of the 25 ms governor */
#define BC250_DPM_TUNE_MAX_HOLD_MS	5000u
#define BC250_DPM_TUNE_MIN_HOT_STEP_MS	250u	/* ten governor ticks: the part's thermal response is slower still */
#define BC250_DPM_TUNE_MAX_HOT_STEP_MS	10000u
#define BC250_DPM_TUNE_MIN_SOFT_DELTA_MC 500u
#define BC250_DPM_TUNE_MAX_SOFT_DELTA_MC 4500u
#define BC250_DPM_TUNE_MIN_SOFT_STEP_MS	2000u	/* a soft raise never follows a thermal change by less than this */
#define BC250_DPM_TUNE_MAX_SOFT_STEP_MS	30000u
#define BC250_DPM_TUNE_MIN_ZONE_DELTA_MC 500u
#define BC250_DPM_TUNE_MAX_ZONE_DELTA_MC (BC250_DPM_TUNE_MAX_SOFT_DELTA_MC - 500u)
#define BC250_DPM_TUNE_MIN_ZONE_STEP_MS	250u
#define BC250_DPM_TUNE_MAX_ZONE_STEP_MS	30000u
#define BC250_DPM_TUNE_MAX_ZONE_LEAD_MS	60000u
#define BC250_DPM_CURVE_TRIAL_MS	25000u	/* the release default: the reference Control Center's own 25 s */
#define BC250_DPM_CURVE_TRIAL_MIN_MS	10000u
#define BC250_DPM_CURVE_TRIAL_MAX_MS	180000u	/* the three-minute lab bound */
#define BC250_DPM_CURVE_KEEP_MIN_MS	100u
#define BC250_DPM_SESSION_CLEAR_MS	10000u
/* Opt-in software DPM socket-power ceiling (Issue #48): 0 (default) disables power capping; 60..150 W in 5 W
 * steps tracks a single 8-pin PCIe + slot power budget (well under the 300 W PSU limit) using the existing
 * 1 Hz SMU metrics table (smu_metrics.c) without extra mailbox traffic. */
#define BC250_DPM_POWER_CAP_DEFAULT_W	0u
#define BC250_DPM_POWER_CAP_MIN_W	60u
#define BC250_DPM_POWER_CAP_MAX_W	150u
#define BC250_DPM_POWER_CAP_STEP_W	5u
#define BC250_DPM_POWER_CAP_HYST_W	5u
#define BC250_DPM_POWER_CAP_SHARP_W	15u
#define BC250_DPM_POWER_CAP_STEP_MS	1000u
#define BC250_DPM_POWER_CAP_SHARP_STEP_MS 1000u
#define BC250_DPM_POWER_CAP_RELEASE_MS	2000u
#define BC250_DPM_POWER_STALE_MS	3000u

#endif
