/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * DPM policy host test (driver/shim/bc250_dpm.c, bc250_clock.c's table; docs/design/dpm.md):
 * the operating-point table against its anchors, the SMU message allowlist, the settings and
 * boot guard, the governor's load steps, hysteresis and thermal clamps, and the session marker.
 * Host-side only. Build and run: driver/shim/test/run_dpm.ps1.
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "bc250_dpm.h"
#include "replay.h"
#include "smu_v11_8_ppsmc.h"
#include "dpm_test_traces.h"

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* A level counted from the lab floor, which is where the load lives: L(0) is 1000 MHz, L(10) the 2000 MHz
 * ceiling, the two thermal-only points of 0.7.205 are L(-1) (900 MHz) and L(-2) (800 MHz,
 * BC250_DPM_THERMAL_FLOOR_LEVEL), and L(-5) == 0 is the idle point of 0.7.207 (500 MHz,
 * BC250_DPM_IDLE_LEVEL). Up to 0.7.204 the lab floor was index 0 and these tests wrote the index
 * itself; L() keeps every expectation below written in the same numbers. */
#define L(n) ((unsigned int)((int)BC250_DPM_FLOOR_LEVEL + (n)))

/* A governor with the thermal rules of 0.7.212: the hot cap at 87 C alone, no soft zone, no lead, no soft release.
 * Every case written before 0.7.213 asserts that governor and starts from here, so that the hot cap, the release, the
 * warm zone, the ramp and the sub-floor keep being tested on their own; test_zone covers the new default, which is the
 * zone on (bc250_dpm_tune_default). The 3000 ms soft step is the 0.7.212 default of that field: the release is off, so
 * it only has to stay inside its range, but a case that turns the release on by hand gets the old timing. */
static void init_old(struct bc250_dpm_governor *g, unsigned int max_level)
{
	struct bc250_dpm_tune t;
	bc250_dpm_init(g, max_level);
	t = g->tune;
	bc250_dpm_tune_zone_off(&t);
	t.soft_step_ms = 3000u;
	CHECK(bc250_dpm_set_tune(g, &t) == BC250_DPM_TUNE_OK);
}

/* ---- the table ---------------------------------------------------------------------------------- */

/* The table's shape on the uniform 50 MHz grid: 31 qualified levels, 500 MHz first (the idle point, index 0),
 * the thermal floor at index 6 (800 MHz) and the lab floor at index 10 (1000 MHz).
 * A constant CHECK would trip C4127 under /WX, so these fail the build instead. */
typedef char dpm_table_is_31_levels[(BC250_CLOCK_LEVELS == 31u && BC250_DPM_TOP_LEVEL == 30u &&
				     BC250_DPM_IDLE_LEVEL == 0u && BC250_DPM_THERMAL_FLOOR_LEVEL == 6u &&
				     BC250_DPM_FLOOR_LEVEL == 10u &&
				     BC250_CLOCK_MIN_MHZ == 500u && BC250_CLOCK_FLOOR_MHZ == 1000u) ? 1 : -1];

/* The anchors of bc250_clock.h, in microvolts: the table's mV is this line rounded up to a whole mV. */
static unsigned int anchor_uv(unsigned int mhz)
{
	if (mhz <= 1500u) return 820000u + (918750u - 820000u) * (mhz - 1000u) / 500u;
	return 918750u + (1000000u - 918750u) * (mhz - 1500u) / 500u;
}

static void test_table(void)
{
	unsigned int i, mhz;
	for (i = 0; i < BC250_CLOCK_LEVELS; i++) {
		const struct bc250_clock_point *p = &bc250_clock_points[i];
		/* From the lab floor up, the anchors' line rounded up. The two thermal-only points below it
		 * (0.7.205) keep the floor's own voltage: a lower clock at 820 mV, and no extrapolation of the
		 * line under its lowest anchor. */
		unsigned int want_mv = i < BC250_DPM_FLOOR_LEVEL ? BC250_CLOCK_FLOOR_MV
								: (anchor_uv(p->mhz) + 999u) / 1000u;
		CHECK(p->mhz == BC250_CLOCK_MIN_MHZ + i * BC250_CLOCK_STEP_MHZ);
		CHECK(p->mv == want_mv);
		CHECK(p->vid == bc250_clock_vid(p->mv));
		/* Truncating encoding: the voltage the VID stands for is never below the table's. */
		CHECK(bc250_clock_vid_uv(p->vid) >= p->mv * 1000u);
		CHECK(bc250_clock_vid_uv(p->vid) < p->mv * 1000u + 6250u);
		CHECK(p->mv >= BC250_CLOCK_FLOOR_MV && p->mv <= BC250_CLOCK_CEILING_MV);
		/* AMD's overdrive voltage range (cyan_skillfish_ppt.c) contains every point; its clock range starts
		 * at the lab floor, which the two thermal-only points are below on purpose. */
		CHECK(p->mhz >= BC250_CLOCK_MIN_MHZ && p->mhz <= 2000u && p->mv >= 700u && p->mv <= 1129u);
		if (i > BC250_DPM_FLOOR_LEVEL) {
			CHECK(p->mv > bc250_clock_points[i - 1].mv);
			CHECK(p->vid < bc250_clock_points[i - 1].vid);
		} else if (i) {
			/* 500 to 1000 MHz all share 820 mV and VID 116. */
			CHECK(p->mv == bc250_clock_points[i - 1].mv && p->vid == bc250_clock_points[i - 1].vid);
		}
		CHECK(bc250_dpm_level_of(p->mhz) == (int)i);
		CHECK(bc250_dpm_level_mhz(i) == p->mhz && bc250_dpm_level_mv(i) == p->mv);
		CHECK(bc250_clock_min_mv(p->mhz) == p->mv);
		CHECK(bc250_clock_point_allowed_ex(p->mhz, p->mv, 0));
		CHECK(bc250_clock_point_allowed_ex(p->mhz, BC250_CLOCK_CEILING_MV, 0));
		CHECK(!bc250_clock_point_allowed_ex(p->mhz, BC250_CLOCK_CEILING_MV + 1u, 0));
		/* The undervolt band of 0.7.210: from the lab floor up, a point may stand BC250_CURVE_UNDERVOLT_MV
		 * under the table's line but never under BC250_CLOCK_FLOOR_MV, and the floor itself and every point
		 * below it have nothing left to give. */
		CHECK(bc250_clock_floor_mv_ex(p->mhz, 0) ==
		      (i <= BC250_DPM_FLOOR_LEVEL ? BC250_CLOCK_FLOOR_MV
						  : (p->mv > BC250_CLOCK_FLOOR_MV + BC250_CURVE_UNDERVOLT_MV
						     ? p->mv - BC250_CURVE_UNDERVOLT_MV : BC250_CLOCK_FLOOR_MV)));
		CHECK(bc250_clock_point_allowed_ex(p->mhz, bc250_clock_floor_mv_ex(p->mhz, 0), 0));
		CHECK(!bc250_clock_point_allowed_ex(p->mhz, bc250_clock_floor_mv_ex(p->mhz, 0) - 1u, 0));
		if (i <= BC250_DPM_FLOOR_LEVEL) CHECK(!bc250_clock_point_allowed_ex(p->mhz, p->mv - 1u, 0));
		else CHECK(bc250_clock_point_allowed_ex(p->mhz, p->mv - 1u, 0));
	}
	/* The shape of the table is checked at compile time (dpm_table_is_16_levels below). */
	CHECK(bc250_dpm_level_mhz(BC250_DPM_THERMAL_FLOOR_LEVEL) == 800u);
	CHECK(bc250_dpm_level_mv(BC250_DPM_THERMAL_FLOOR_LEVEL) == BC250_CLOCK_FLOOR_MV);
	CHECK(bc250_dpm_level_mhz(BC250_DPM_FLOOR_LEVEL) == BC250_CLOCK_FLOOR_MHZ);
	CHECK(bc250_dpm_level_mv(BC250_DPM_FLOOR_LEVEL) == BC250_CLOCK_FLOOR_MV);
	CHECK(bc250_dpm_level_of(500) == 0 && bc250_dpm_level_of(800) == 6 && bc250_dpm_level_of(1000) == 10);
	CHECK(bc250_dpm_level_mhz(BC250_DPM_IDLE_LEVEL) == BC250_DPM_IDLE_MHZ);
	CHECK(bc250_dpm_level_mv(BC250_DPM_IDLE_LEVEL) == BC250_CLOCK_FLOOR_MV);
	/* Nothing below 500 MHz, and no undervolt at any point under the lab floor. */
	CHECK(bc250_clock_min_mv(500) == 820u && bc250_clock_min_mv(800) == 820u && bc250_clock_min_mv(900) == 820u);
	CHECK(bc250_clock_min_mv(400) == 0u && bc250_dpm_level_of(400) == -1);
	CHECK(!bc250_clock_point_allowed_ex(400, 820u, 0) && !bc250_clock_point_allowed_ex(500, 819u, 0));
	/* The measured anchors, by value: lab point VID 116 (facts M22), ceiling 1000 mV = VID 88. */
	CHECK(bc250_clock_points[L(0)].mhz == 1000u && bc250_clock_points[L(0)].mv == 820u &&
	      bc250_clock_points[L(0)].vid == 116u);
	CHECK(bc250_clock_points[L(10)].mhz == 1500u && bc250_clock_vid_uv(bc250_clock_points[L(10)].vid) >= 918750u);
	CHECK(bc250_clock_points[L(20)].mhz == 2000u && bc250_clock_points[L(20)].mv == 1000u &&
	      bc250_clock_points[L(20)].vid == 88u);
	CHECK(bc250_clock_vid(918u) == 101u && bc250_clock_vid_uv(101u) == 918750u);
	for (mhz = 0; mhz <= 2600u; mhz += 25u) {
		int on = mhz >= BC250_CLOCK_MIN_MHZ && mhz <= 2000u && mhz % BC250_CLOCK_STEP_MHZ == 0;
		/* The overclock points (include/bc250_oc.h) are levels too, but no plain point admits them. */
		int oc = mhz > 2000u && mhz <= BC250_CLOCK_OC_CEILING_MHZ && mhz % BC250_CLOCK_STEP_MHZ == 0;
		CHECK((bc250_clock_min_mv(mhz) != 0) == on);
		CHECK((bc250_dpm_level_of(mhz) >= 0) == (on || oc));
		if (!on) CHECK(!bc250_clock_point_allowed_ex(mhz, 950u, 0));
		if (oc) CHECK(!bc250_clock_point_allowed_ex(mhz, bc250_dpm_level_mv((unsigned int)bc250_dpm_level_of(mhz)), 0));
	}
	CHECK(bc250_dpm_level_mhz(BC250_DPM_TOP_LEVEL) == 2000u && bc250_dpm_level_mhz(99u) == 2000u);
	CHECK(bc250_dpm_level_mhz(BC250_DPM_OC_TOP_LEVEL) == 2300u && bc250_dpm_level_mv(BC250_DPM_OC_TOP_LEVEL) == 1075u);
	CHECK(bc250_dpm_level_mhz(BC250_DPM_TOP_LEVEL + 1u) == 2050u && bc250_dpm_level_mv(BC250_DPM_TOP_LEVEL + 1u) == 1025u);
	CHECK(bc250_dpm_level_mv(99u) == 1000u);
}

static void test_allowlist(void)
{
	unsigned int m, allowed = 0;
	for (m = 0; m < 0x100u; m++) if (bc250_clock_message_allowed(m)) allowed++;
	CHECK(allowed == 5u);
	CHECK(bc250_clock_message_allowed(PPSMC_MSG_GetSmuVersion));
	CHECK(bc250_clock_message_allowed(PPSMC_MSG_RequestGfxclk));
	CHECK(bc250_clock_message_allowed(PPSMC_MSG_ForceGfxVid));
	CHECK(bc250_clock_message_allowed(PPSMC_MSG_GetGfxFrequency));
	CHECK(bc250_clock_message_allowed(PPSMC_MSG_GetGfxVid));
	/* Not sent by this driver: the firmware's own voltage choice, frequency forcing, tables, resets. */
	CHECK(!bc250_clock_message_allowed(PPSMC_MSG_UnforceGfxVid));
	CHECK(!bc250_clock_message_allowed(PPSMC_MSG_ForceGfxFreq));
	CHECK(!bc250_clock_message_allowed(PPSMC_MSG_UnForceGfxFreq));
	CHECK(!bc250_clock_message_allowed(PPSMC_MSG_TransferTableSmu2Dram));
	CHECK(!bc250_clock_message_allowed(PPSMC_MSG_SetDriverTableDramAddrLow));
	CHECK(!bc250_clock_message_allowed(PPSMC_MSG_InitiateGcRsmuSoftReset));
	CHECK(!bc250_clock_message_allowed(PPSMC_MSG_SetCoreEnableMask));
	CHECK(!bc250_clock_message_allowed(PPSMC_MSG_RequestActiveWgp));
	CHECK(!bc250_clock_message_allowed(PPSMC_MSG_TestMessage));
}

/* ---- the settings and the boot guard ------------------------------------------------------------ */

static struct bc250_dpm_request req(void)
{
	struct bc250_dpm_request r;
	memset(&r, 0, sizeof(r));
	r.smu_online = 1;
	return r;
}

static void test_decide_closed_record(void);

/* BD-343: DpmMode 1 at the 2000 MHz ceiling, confirmed on a start with a display, stays on over later starts
 * that nobody confirms by the display milestone (a start without output: CONFIRM by the no-output rule calls
 * no DpmConfirm). The registry is modelled as dpm.c DpmStart writes it; each start ends with a clean stop, which
 * deletes DpmSession. */
struct dpm_reg { unsigned int mode, max; int pending_present; unsigned int pending; int confirmed_present;
	unsigned int confirmed; int fallbacks; };

static struct bc250_dpm_decision dpm_start(struct dpm_reg *g)
{
	struct bc250_dpm_request r = req();
	struct bc250_dpm_decision d;

	r.mode_present = 1; r.mode = g->mode;
	r.max_present = 1; r.max_mhz = g->max;
	r.pending_present = g->pending_present; r.pending = g->pending;
	r.confirmed_present = g->confirmed_present; r.confirmed = g->confirmed;
	bc250_dpm_decide(&r, &d);
	if (d.force_fixed) { g->mode = BC250_DPM_MODE_FIXED; g->pending_present = 0; g->fallbacks++; }
	else if (d.clear_pending) g->pending_present = 0;
	if (d.mark_pending) { g->pending_present = 1; g->pending = d.encoded; }
	return d;
}

static void test_confirmed_survives_headless_starts(void)
{
	struct dpm_reg g = { BC250_DPM_MODE_DPM, 2000u, 0, 0, 0, 0, 0 };
	struct bc250_dpm_decision d;
	int i;

	/* A start with a display: pending, then confirmed (DpmConfirm: DpmPending away, DpmConfirmed written). */
	d = dpm_start(&g);
	CHECK(d.mark_pending && g.pending_present);
	g.pending_present = 0; g.confirmed_present = 1; g.confirmed = d.encoded;
	/* Three starts without output: DPM at 2000 MHz, no mark, no fallback. */
	for (i = 0; i < 3; i++) {
		d = dpm_start(&g);
		CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 2000u && d.confirmed);
		CHECK(!d.mark_pending && !d.force_fixed && !g.pending_present && g.fallbacks == 0);
	}
	/* Control: a ceiling that no start with a display confirmed yet. A start without output leaves it pending,
	 * and the next start falls back to fixed-lab, as after any unconfirmed start. */
	g.max = 1800u;
	d = dpm_start(&g);
	CHECK(d.mark_pending && g.pending_present);
	d = dpm_start(&g);
	CHECK(d.force_fixed && g.mode == BC250_DPM_MODE_FIXED && g.fallbacks == 1);
}

static void test_decide(void)
{
	struct bc250_dpm_request r;
	struct bc250_dpm_decision d;

	/* Absent: the default, which is fixed until the lab accepts DPM. */
	r = req();
	bc250_dpm_decide(&r, &d);
	CHECK(d.requested == BC250_DPM_MODE_FIXED);   /* BC250_DPM_DEFAULT_MODE, pinned until lab acceptance */
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_NOT_REQUESTED && d.max_level == L(0));
	CHECK(!d.force_fixed && !d.mark_pending && !d.clear_pending && !d.marker.remove && !d.encoded);

	/* Fixed with stale marks: both go, nothing else is written. */
	r = req(); r.mode_present = 1; r.mode = 0; r.pending_present = 1; r.pending = bc250_dpm_encode(2000); r.session_present = 1;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.clear_pending && d.marker.remove && !d.force_fixed);

	/* DPM, first start without DpmMaxMHz: pending mark, the default 2000 ceiling. */
	r = req(); r.mode_present = 1; r.mode = 1;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.reason == BC250_DPM_REASON_NONE);
	CHECK(d.max_mhz == BC250_DPM_DEFAULT_MAX_MHZ && d.max_mhz == 2000u && d.max_level == L(20) && d.encoded == 0xD00007D0u);
	CHECK(d.mark_pending && !d.confirmed && !d.force_fixed);
	/* A confirmation of the default covers the default only. */
	r.confirmed_present = 1; r.confirmed = bc250_dpm_encode(2000);
	bc250_dpm_decide(&r, &d);
	CHECK(d.confirmed && !d.mark_pending);

	/* The old default's confirmation does not confirm the new ceiling. */
	r.confirmed = bc250_dpm_encode(1500);
	bc250_dpm_decide(&r, &d);
	CHECK(!d.confirmed && d.mark_pending && d.max_mhz == 2000u);
	/* Explicitly choosing the old default remains a supported lower ceiling. */
	r.max_present = 1; r.max_mhz = 1500;
	bc250_dpm_decide(&r, &d);
	CHECK(d.max_mhz == 1500u && d.max_level == L(10) && d.encoded == 0xD00005DCu);
	CHECK(d.confirmed && !d.mark_pending && !d.force_fixed);

	/* The override up to the hard ceiling: 2000. */
	r = req(); r.mode_present = 1; r.mode = 1; r.max_present = 1; r.max_mhz = 2000;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 2000u && d.max_level == L(20) && d.encoded == 0xD00007D0u);
	CHECK(d.mark_pending && !d.confirmed && !d.force_fixed);

	/* Confirmed earlier with the same request: no mark. */
	r.confirmed_present = 1; r.confirmed = bc250_dpm_encode(2000);
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.confirmed && !d.mark_pending);
	/* ...but a confirmation of another ceiling does not cover this one. */
	r.confirmed = bc250_dpm_encode(1600);
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && !d.confirmed && d.mark_pending);

	/* The ceiling override: grid-rounded down to 50 MHz, range-checked. */
	r = req(); r.mode_present = 1; r.mode = 1; r.max_present = 1; r.max_mhz = 1675;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 1650u && d.max_level == L(13) && d.encoded == bc250_dpm_encode(1650));
	r.max_mhz = 1000;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_level == L(0));
	r.max_mhz = 999;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_INVALID_SETTING && !d.force_fixed && !d.mark_pending);
	/* Inside the overclock range, with no tier: DPM stays on at the plain ceiling, the stored value is kept. 2001
	 * is rounded to the grid first, so it is not a clamp. */
	r.max_mhz = 2001;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 2000u && d.max_level == L(20) && !d.clamped);
	CHECK(d.encoded == bc250_dpm_encode(2000u));
	r.max_mhz = 2300;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 2000u && d.clamped);
	r.max_mhz = 2000;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 2000u && !d.clamped);
	/* Above it: the community's patched-kernel range up to 2500 MHz is not ours under any tier. */
	r.max_mhz = 2301;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_INVALID_SETTING);
	r.tier = BC250_OC_TIER_AIO;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_INVALID_SETTING);
	r.max_mhz = 2500;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_INVALID_SETTING);
	/* Each tier: its own ceiling, clamped from above, never raised from below. */
	r.max_mhz = 2300; r.tier = BC250_OC_TIER_AIO;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 2300u && d.max_level == BC250_DPM_OC_TOP_LEVEL && !d.clamped);
	CHECK(d.encoded == bc250_dpm_encode(2300u) && d.mark_pending);
	r.tier = BC250_OC_TIER_AIR;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 2200u && d.max_level == BC250_DPM_TOP_LEVEL + 4u && d.clamped);
	r.max_mhz = 2175;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 2150u && !d.clamped);
	r.max_mhz = 1800; r.tier = BC250_OC_TIER_AIO;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 1800u && !d.clamped);
	/* The default ceiling does not move with a tier: an absent DpmMaxMHz is 2000 under every tier. */
	r.max_present = 0;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 2000u && !d.clamped);
	/* An unknown tier is the tier none. */
	r.max_present = 1; r.max_mhz = 2300; r.tier = 7;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == 2000u && d.clamped);
	r.tier = BC250_OC_TIER_NONE; r.max_mhz = 1500; r.max_present = 1;

	/* Passive telemetry-only mode: never governs, clears stale software-governor marks and closed record. */
	r = req(); r.mode_present = 1; r.mode = BC250_DPM_MODE_PASSIVE;
	r.pending_present = 1; r.session_present = 1; r.closed_present = 1; r.closed = BC250_DPM_REASON_UNCONFIRMED;
	bc250_dpm_decide(&r, &d);
	CHECK(d.requested == BC250_DPM_MODE_PASSIVE && d.mode == BC250_DPM_MODE_PASSIVE);
	CHECK(d.reason == BC250_DPM_REASON_NONE && d.max_mhz == 0u);
	CHECK(!d.force_fixed && !d.mark_pending && d.clear_pending && d.marker.remove && d.clear_closed);
	/* Passive mode with no SMU owner still falls back to fixed with NO_SMU and clears nothing. */
	r.smu_online = 0;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_NO_SMU);
	CHECK(!d.clear_pending && !d.marker.remove && !d.clear_closed);

	/* An unknown mode is kept as written and runs fixed. */
	r = req(); r.mode_present = 1; r.mode = 3; r.pending_present = 1;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_INVALID_SETTING);
	CHECK(!d.force_fixed && !d.clear_pending && !d.mark_pending);

	/* The guard: an unconfirmed earlier start, whatever it asked for. */
	r = req(); r.mode_present = 1; r.mode = 1; r.pending_present = 1; r.pending = bc250_dpm_encode(1500);
	r.confirmed_present = 1; r.confirmed = bc250_dpm_encode(2000);
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_UNCONFIRMED && d.force_fixed);
	CHECK(!d.mark_pending && d.max_level == L(0));

	/* The guard: an earlier start ended above the floor, even a confirmed one. */
	r = req(); r.mode_present = 1; r.mode = 1; r.session_present = 1;
	r.confirmed_present = 1; r.confirmed = bc250_dpm_encode(2000);
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_UNCLEAN && d.force_fixed);

	/* No SMU owner: nothing runs and nothing is persisted, whatever the registry says. */
	r = req(); r.smu_online = 0; r.mode_present = 1; r.mode = 1; r.pending_present = 1; r.session_present = 1;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_NO_SMU);
	CHECK(!d.force_fixed && !d.clear_pending && !d.marker.remove && !d.mark_pending);

	test_decide_closed_record();
}

/* One death of the machine above the floor is no evidence against the clock: DPM stays on. The second in a row closes
 * it, and so does the first when an earlier start was never confirmed or when a stored voltage curve ran. */
static void test_decide_unclean_ends(void)
{
	const unsigned int use = bc250_dpm_encode(BC250_DPM_DEFAULT_MAX_MHZ);
	unsigned int c, i, kept = 0, closed = 0;

	/* The two bits of the marker: a use, and a death before it (end_marker.h). */
	CHECK((bc250_dpm_encode(0xFFFFu) & END_MARKER_UNCLEAN) == 0u);
	for (c = 0; c < 32; c++)
		for (i = 0; i < 4; i++) {
			struct bc250_dpm_request r = req();
			struct bc250_dpm_decision d;
			const int died = (i & 1) != 0, again = (i & 2) != 0, pending = (c & 1) != 0;
			unsigned int want = BC250_DPM_REASON_NONE;

			r.mode_present = 1; r.mode = BC250_DPM_MODE_DPM;
			r.confirmed_present = 1; r.confirmed = bc250_dpm_encode(BC250_DPM_DEFAULT_MAX_MHZ);
			r.session_present = i != 0;
			r.session = (died ? use : 0u) | (again ? END_MARKER_UNCLEAN : 0u);
			r.pending_present = pending;
			r.starts_confirmed = (c & 2) != 0;
			r.boot_confirmed = (c & 4) != 0;
			r.own_curve = (c & 8) != 0;
			r.closed_present = (c & 16) != 0; r.closed = BC250_DPM_REASON_UNCLEAN;
			bc250_dpm_decide(&r, &d);

			if (pending) want = BC250_DPM_REASON_UNCONFIRMED;
			else if (died) want = again || r.own_curve || !r.starts_confirmed ? BC250_DPM_REASON_UNCLEAN : BC250_DPM_REASON_KEPT;
			else if (again && !(r.starts_confirmed && !r.boot_confirmed)) want = BC250_DPM_REASON_KEPT;
			CHECK(d.reason == want);
			if (want == BC250_DPM_REASON_UNCONFIRMED || want == BC250_DPM_REASON_UNCLEAN) {
				CHECK(d.mode == BC250_DPM_MODE_FIXED && d.force_fixed && d.closed_reason == want && !d.clear_closed);
				closed++;
			} else {
				CHECK(d.mode == BC250_DPM_MODE_DPM && !d.force_fixed && d.closed_reason == 0u && d.confirmed);
				/* The death goes into the marker, or the marker goes. */
				CHECK(!d.marker.store == !died && (!died || d.marker.value == END_MARKER_UNCLEAN));
				CHECK(!d.marker.remove == !(again && !died && want == BC250_DPM_REASON_NONE));
				CHECK(!d.clear_closed == !r.closed_present);
				kept += want == BC250_DPM_REASON_KEPT;
			}
		}
	CHECK(kept != 0 && closed != 0);
}

/* The durable record of a fallback (0.7.208, BD-069): DpmClosedReason tells the release installer, one boot
 * later, that the driver wrote DpmMode 0 and the tester did not. force_fixed writes it, a start with a DpmMode
 * other than 0 deletes it, and a start with DpmMode 0 leaves it where it is. */
static void test_decide_closed_record(void)
{
	struct bc250_dpm_request r;
	struct bc250_dpm_decision d;

	/* Both fallbacks record their own reason, and neither clears the record it writes. */
	r = req(); r.mode_present = 1; r.mode = 1; r.pending_present = 1; r.pending = bc250_dpm_encode(1500);
	bc250_dpm_decide(&r, &d);
	CHECK(d.force_fixed && d.closed_reason == BC250_DPM_REASON_UNCONFIRMED && d.closed_reason == 3u && !d.clear_closed);
	r = req(); r.mode_present = 1; r.mode = 1; r.session_present = 1;
	bc250_dpm_decide(&r, &d);
	CHECK(d.force_fixed && d.closed_reason == BC250_DPM_REASON_UNCLEAN && d.closed_reason == 4u && !d.clear_closed);
	/* A fallback over an older record writes the new reason. */
	r.closed_present = 1; r.closed = BC250_DPM_REASON_UNCONFIRMED;
	bc250_dpm_decide(&r, &d);
	CHECK(d.force_fixed && d.closed_reason == BC250_DPM_REASON_UNCLEAN && !d.clear_closed);

	/* The next start of the fallback's own boot, and every start after it: DpmMode 0, reason NOT_REQUESTED
	 * over DpmLastReason, and the record untouched. This is the start that made the installer blind before
	 * the record existed (BD-069). */
	r = req(); r.mode_present = 1; r.mode = 0; r.closed_present = 1; r.closed = BC250_DPM_REASON_UNCLEAN;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_FIXED && d.reason == BC250_DPM_REASON_NOT_REQUESTED);
	CHECK(d.closed_reason == BC250_DPM_REASON_UNCLEAN && !d.clear_closed && !d.force_fixed);
	/* The default is the fixed mode, so an absent DpmMode keeps the record too. */
	r = req(); r.closed_present = 1; r.closed = BC250_DPM_REASON_SMU_ERROR;
	bc250_dpm_decide(&r, &d);
	CHECK(d.closed_reason == BC250_DPM_REASON_SMU_ERROR && !d.clear_closed);

	/* DpmMode 1 again (the tester, the control application or install.cmd -Repair): the record goes. */
	r = req(); r.mode_present = 1; r.mode = 1; r.closed_present = 1; r.closed = BC250_DPM_REASON_SMU_ERROR;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && d.clear_closed && d.closed_reason == 0u);
	/* Nothing to delete when there is no record. */
	r.closed_present = 0; r.closed = 0;
	bc250_dpm_decide(&r, &d);
	CHECK(d.mode == BC250_DPM_MODE_DPM && !d.clear_closed && d.closed_reason == 0u);
	/* An unknown mode is not the fixed mode either: the record describes a 0 that is gone. */
	r = req(); r.mode_present = 1; r.mode = 3; r.closed_present = 1; r.closed = BC250_DPM_REASON_UNCLEAN;
	bc250_dpm_decide(&r, &d);
	CHECK(d.reason == BC250_DPM_REASON_INVALID_SETTING && d.clear_closed && d.closed_reason == 0u);
	/* So is a DPM request with a ceiling out of range. */
	r = req(); r.mode_present = 1; r.mode = 1; r.max_present = 1; r.max_mhz = 2400;
	r.closed_present = 1; r.closed = BC250_DPM_REASON_UNCLEAN;
	bc250_dpm_decide(&r, &d);
	CHECK(d.reason == BC250_DPM_REASON_INVALID_SETTING && d.clear_closed && d.closed_reason == 0u);

	/* No SMU owner: this start writes nothing at all, so the record stays for the start that has one. */
	r = req(); r.smu_online = 0; r.mode_present = 1; r.mode = 1;
	r.closed_present = 1; r.closed = BC250_DPM_REASON_UNCLEAN;
	bc250_dpm_decide(&r, &d);
	CHECK(d.reason == BC250_DPM_REASON_NO_SMU && !d.clear_closed && d.closed_reason == BC250_DPM_REASON_UNCLEAN);
}

/* ---- the governor ------------------------------------------------------------------------------- */

static struct bc250_dpm_input tick(unsigned int busy, int temp_c, unsigned int dt)
{
	struct bc250_dpm_input in;

	memset(&in, 0, sizeof(in));	/* no socket power reading, unless the case has one */
	in.busy_permille = busy;
	in.temperature_mc = temp_c * 1000;
	in.temperature_valid = 1;
	in.dt_ms = dt;
	in.ring_busy = 0;		/* the ring is empty: only the idle state of 0.7.207 reads this */
	in.sdma_permille = 0;		/* the paging node is idle: the idle state alone reads this too */
	in.compute_work = 0;	/* no compute client: the graphics thresholds, as every case before BD-127 */
	in.curve_serial = 0;		/* no curve change: the recall of BD-228 keeps the serial it was confirmed with */
	return in;
}

/* The lowest level the thermal cap may hold, as bc250_dpm.c's thermal_floor() computes it: the thermal floor,
 * or the lab floor once a point under it has been refused. The cap never goes below this, whatever the clock
 * was when the part went hot - the idle point is not a load level (0.7.207). Every tick below checks it, so a
 * cap of 500 MHz (which would pin a loaded GPU there) fails the gate instead of passing `level <= cap`. */
static unsigned int cap_bottom(const struct bc250_dpm_governor *g)
{
	return g->subfloor_ok ? BC250_DPM_THERMAL_FLOOR_LEVEL : BC250_DPM_FLOOR_LEVEL;
}

/* The caller's transaction went through: the KMD commits the level and, when it moved, confirms it for the recall of
 * the ramp (BD-228) under curve serial 0. Every simulation goes through this, so the recall runs as it ships; a case
 * about an unconfirmed level writes g->level itself. */
static void commit_ok(struct bc250_dpm_governor *g, unsigned int level)
{
	unsigned int before = g->level;
	bc250_dpm_commit(g, level);
	if (g->level != before) bc250_dpm_recall_confirm(g, g->level, 0);
}

/* One tick applied without failure, the temperature in millidegrees (the thresholds' edges); returns the level. */
static unsigned int run_mc(struct bc250_dpm_governor *g, unsigned int busy, int temp_mc, unsigned int dt)
{
	struct bc250_dpm_input in = tick(busy, 0, dt);
	unsigned int level;
	in.temperature_mc = temp_mc;
	level = bc250_dpm_step(g, &in);
	CHECK(level <= g->max_level && level <= g->thermal_cap);
	CHECK(g->thermal_cap >= cap_bottom(g));
	commit_ok(g, level);
	return level;
}

/* The same in whole degrees. */
static unsigned int run(struct bc250_dpm_governor *g, unsigned int busy, int temp_c, unsigned int dt)
{
	return run_mc(g, busy, temp_c * 1000, dt);
}

/* The overclock tiers (include/bc250_oc.h): the governor reaches the tier's ceiling and no level above it, and a
 * start with the tier none behaves as before. */
static void test_oc_tiers(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_request r;
	struct bc250_dpm_decision d;
	unsigned int i, level = 0, tier, top;
	static const unsigned int want[3] = { 2000u, 2200u, 2300u };

	for (tier = 0; tier < 3u; tier++) {
		r = req(); r.mode_present = 1; r.mode = 1; r.max_present = 1; r.max_mhz = 2300; r.tier = tier;
		bc250_dpm_decide(&r, &d);
		CHECK(d.mode == BC250_DPM_MODE_DPM && d.max_mhz == want[tier]);
		bc250_dpm_init(&g, d.max_level);
		CHECK(g.level == L(0) && g.max_level == d.max_level);
		top = 0;
		for (i = 0; i < 40; i++) {
			level = run(&g, 1000, 60, 25);
			if (level > top) top = level;
		}
		CHECK(bc250_dpm_level_mhz(top) == want[tier] && level == d.max_level);
		/* Idle all the way down to the floor, one step at a time. */
		for (i = 0; i < 2000 && level > L(0); i++) level = run(&g, 0, 60, 25);
		CHECK(level == L(0));
		/* Hot: the thermal cap pulls an overclock level down like any other. */
		for (i = 0; i < 40; i++) level = run(&g, 1000, 60, 25);
		CHECK(level == d.max_level);
		for (i = 0; i < 400; i++) level = run(&g, 1000, 92, 25);
		CHECK(level < d.max_level && bc250_dpm_level_mhz(level) <= 2000u);
	}
	/* A ceiling above the plain top that no decision made is still clamped to the overclock top. */
	bc250_dpm_init(&g, 99u);
	CHECK(g.max_level == BC250_DPM_OC_TOP_LEVEL);

	/* A refused overclock point: that point and the points above it go for the rest of the start, the next lower
	 * one stays, and the governor never asks for the refused point again. */
	bc250_dpm_init(&g, BC250_DPM_OC_TOP_LEVEL);
	CHECK(bc250_dpm_oc_refused(&g, BC250_DPM_OC_TOP_LEVEL) == BC250_DPM_OC_TOP_LEVEL - 1u);
	CHECK(g.max_level == BC250_DPM_OC_TOP_LEVEL - 1u && g.oc_refusals == 1u);
	top = 0;
	for (i = 0; i < 400; i++) {
		level = run(&g, 1000, 60, 25);
		if (level > top) top = level;
	}
	CHECK(top == BC250_DPM_OC_TOP_LEVEL - 1u && bc250_dpm_level_mhz(top) == 2250u);
	/* The next refusal takes the next point; a refusal of a point above the ceiling changes nothing. */
	CHECK(bc250_dpm_oc_refused(&g, BC250_DPM_TOP_LEVEL + 2u) == BC250_DPM_TOP_LEVEL + 1u);
	CHECK(bc250_dpm_oc_refused(&g, BC250_DPM_OC_TOP_LEVEL) == BC250_DPM_TOP_LEVEL + 1u);
	CHECK(bc250_dpm_oc_refused(&g, BC250_DPM_TOP_LEVEL + 1u) == BC250_DPM_TOP_LEVEL);
	CHECK(g.oc_refusals == 4u && g.max_level == BC250_DPM_TOP_LEVEL);
	/* A plain level is not an overclock point: the SMU give-up path owns its refusal. */
	CHECK(bc250_dpm_oc_refused(&g, BC250_DPM_TOP_LEVEL) == BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_oc_refused(&g, 3u) == BC250_DPM_TOP_LEVEL && g.oc_refusals == 4u);
	for (i = 0; i < 400; i++) level = run(&g, 1000, 60, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL);
	/* A thermal cap above the new ceiling comes down to it. */
	bc250_dpm_init(&g, BC250_DPM_OC_TOP_LEVEL);
	CHECK(g.thermal_cap == BC250_DPM_OC_TOP_LEVEL);
	(void)bc250_dpm_oc_refused(&g, BC250_DPM_TOP_LEVEL + 1u);
	CHECK(g.thermal_cap == BC250_DPM_TOP_LEVEL && g.max_level == BC250_DPM_TOP_LEVEL);
	/* Without a tier the ceiling is the plain top already: a refusal report changes nothing. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_oc_refused(&g, BC250_DPM_OC_TOP_LEVEL) == BC250_DPM_TOP_LEVEL && g.thermal_cap == BC250_DPM_TOP_LEVEL);
}

static void test_load_steps(void)
{
	struct bc250_dpm_governor g;
	unsigned int i, level = 0;

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(g.level == L(0) && g.thermal_cap == BC250_DPM_TOP_LEVEL && g.max_level == BC250_DPM_TOP_LEVEL);
	/* Idle stays at the floor. */
	for (i = 0; i < 100; i++) CHECK(run(&g, 0, 60, 25) == L(0));
	CHECK(g.raises == 0 && g.lowers == 0 && g.throttle == BC250_DPM_THROTTLE_NONE);

	/* Saturated: 1000 -> 1250 (1250 needed) -> 1600 (1562) -> 2000 (2000, top). Three ticks. */
	CHECK(run(&g, 1000, 60, 25) == L(5));
	CHECK(run(&g, 1000, 60, 25) == L(12));
	CHECK(run(&g, 1000, 60, 25) == L(20));
	CHECK(run(&g, 1000, 60, 25) == L(20));
	CHECK(g.raises == 3);

	/* The band holds: 650..899 at 2000 MHz neither raises nor lowers. */
	for (i = 0; i < 200; i++) CHECK(run(&g, 650 + (i * 7) % 250, 60, 25) == L(20));

	/* 90 % at 1500 MHz: demand 1687 -> 1700 (L(14)). The observed game at 1000 MHz (91.5 %, ETW): 1144 -> 1150 (L(3)). */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = L(10);
	CHECK(run(&g, 900, 60, 25) == L(14));
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run(&g, 915, 60, 25) == L(3));
	/* Just under UP: no raise. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = L(4); g.avg_permille = 899;
	CHECK(run(&g, 899, 60, 25) == L(4));

	/* Down: only after DOWN_HOLD_MS with the average below DOWN, one step at a time. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = L(20);
	for (i = 0; i < 7; i++) CHECK(run(&g, 0, 60, 25) == L(20));   /* average falls, hold accumulates */
	level = run(&g, 0, 60, 25);
	CHECK(level == L(19));
	/* From the top to the floor at idle: twenty 50 MHz steps, each after a full hold. */
	for (i = 0; i < 800 && level > L(0); i++) level = run(&g, 0, 60, 25);
	CHECK(level == L(0) && g.lowers == 20);
	CHECK(i >= 19u * (BC250_DPM_DOWN_HOLD_MS / 25u) - 1u);

	/* A single idle tick in a busy stream does not lower (the average, not the tick, decides). */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = L(8);
	for (i = 0; i < 40; i++) run(&g, 850, 60, 25);
	CHECK(run(&g, 0, 60, 25) == L(8));
	CHECK(run(&g, 850, 60, 25) == L(8));

	/* A long tick (resume, stall) counts as MAX_DT_MS, not as minutes of hold. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = L(6); g.avg_permille = 0;
	CHECK(run(&g, 0, 60, 3600000u) == L(5));
	CHECK(g.down_ms == 0);

	/* Busy above 1000 permille is clamped, not trusted. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run(&g, 5000, 60, 25) == L(5));
}

/* A workload that needs a fixed amount of work per second: busy = demand / clock, saturated at 1. The
 * governor must settle, and must not oscillate between two levels, for every demand on a fine grid. */
static void test_no_oscillation(void)
{
	unsigned int demand, i;
	for (demand = 100; demand <= 2400; demand += 10) {
		struct bc250_dpm_governor g;
		unsigned int changes = 0, last = 0, level = 0;
		bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
		for (i = 0; i < 2000; i++) {
			unsigned int mhz = bc250_dpm_level_mhz(g.level);
			unsigned int busy = demand >= mhz ? 1000u : demand * 1000u / mhz;
			level = run(&g, busy, 60, 25);
			if (i >= 1000 && level != last) changes++;
			last = level;
		}
		CHECK(changes == 0);
		/* Settled where the load fits: not saturated below the top, not idling far above it. */
		{
			unsigned int mhz = bc250_dpm_level_mhz(level);
			unsigned int busy = demand >= mhz ? 1000u : demand * 1000u / mhz;
			if (level < BC250_DPM_TOP_LEVEL) CHECK(busy < BC250_DPM_UP_PERMILLE);
			if (level > L(0)) CHECK(busy >= BC250_DPM_DOWN_PERMILLE - 1u);
		}
	}
}

/* The limits: hot at 87 C (since 2026-10-01; 85 C before), the cap released 5 C lower, the floor at
 * 90 C. A constant CHECK would trip C4127 under /WX, so these fail the build instead. */
typedef char dpm_hot_is_87c[(BC250_DPM_HOT_MC == 87000 && BC250_CLOCK_HOT_MC == 87000) ? 1 : -1];
typedef char dpm_release_is_82c[(BC250_DPM_RELEASE_MC == 82000 && BC250_DPM_HOT_MC - BC250_DPM_RELEASE_MC == 5000) ? 1 : -1];
typedef char dpm_critical_is_90c[(BC250_DPM_CRITICAL_MC == 90000) ? 1 : -1];
/* The soft threshold (HOT - delta) lies strictly between RELEASE and HOT for every admitted delta. */
typedef char dpm_soft_threshold_inside[(BC250_DPM_TUNE_MIN_SOFT_DELTA_MC > 0u &&
					BC250_DPM_HOT_MC - (int)BC250_DPM_TUNE_MAX_SOFT_DELTA_MC > BC250_DPM_RELEASE_MC) ? 1 : -1];
/* The warm zone starts at HOT (0.7.204; 2 C under HOT in 0.7.200-203), never above it, above
 * RELEASE and above the ramp's knee, and above every admitted soft threshold. */
typedef char dpm_warm_is_87c[(BC250_DPM_WARM_MC == 87000 && BC250_DPM_WARM_MC <= BC250_DPM_HOT_MC &&
			      BC250_DPM_WARM_MC > BC250_DPM_RELEASE_MC && BC250_DPM_WARM_MC > BC250_DPM_RAMP_KNEE_MC &&
			      BC250_DPM_HOT_MC - (int)BC250_DPM_TUNE_MIN_SOFT_DELTA_MC < BC250_DPM_WARM_MC) ? 1 : -1];
/* A soft raise is never faster than the hot step that undoes it. */
typedef char dpm_soft_slower_than_hot[(BC250_DPM_TUNE_MIN_SOFT_STEP_MS >= BC250_DPM_TUNE_MIN_HOT_STEP_MS) ? 1 : -1];

static void test_thermal(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_input in;
	unsigned int i, level;

	/* The limits themselves are checked at compile time (dpm_hot_is_87c and the two after it). */

	/* Under full load at the top, 85 C (the old limit) and 86.999 C do nothing thermal. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	CHECK(run(&g, 1000, 85, 25) == BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 86999, 25) == BC250_DPM_TOP_LEVEL);
	CHECK(g.throttle == BC250_DPM_THROTTLE_NONE && g.thermal_events == 0 && g.thermal_cap == BC250_DPM_TOP_LEVEL && g.warm_holds == 0);
	/* 87 C at the top: one step down at once, under full load. */
	CHECK(run_mc(&g, 1000, 87000, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT && g.thermal_events == 1 && g.thermal_cap == BC250_DPM_TOP_LEVEL - 1u);
	/* Still hot: another step every HOT_STEP_MS, none in between. */
	for (i = 1; i < BC250_DPM_HOT_STEP_MS / 25u; i++) CHECK(run(&g, 1000, 88, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(run(&g, 1000, 88, 25) == BC250_DPM_TOP_LEVEL - 2u);
	CHECK(g.thermal_events == 1);
	/* 82..86.999: the cap holds, no raise, the reason stays thermal. Both edges, then the middle. */
	for (i = 0; i < 100; i++) CHECK(run_mc(&g, 1000, 86999, 25) == BC250_DPM_TOP_LEVEL - 2u);
	for (i = 0; i < 100; i++) CHECK(run_mc(&g, 1000, 82000, 25) == BC250_DPM_TOP_LEVEL - 2u);
	for (i = 0; i < 100; i++) CHECK(run(&g, 1000, 84, 25) == BC250_DPM_TOP_LEVEL - 2u);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT && g.thermal_events == 1);
	/* Below 82 (81.999 is enough): one level per RELEASE_STEP_MS, back to the top. The last level at 65 C, under the
	 * thermal ramp's knee (test_ramp covers the clock that follows a released cap above it). */
	for (i = 1; i < BC250_DPM_RELEASE_STEP_MS / 25u; i++) CHECK(run_mc(&g, 1000, 81999, 25) == BC250_DPM_TOP_LEVEL - 2u);
	CHECK(run_mc(&g, 1000, 81999, 25) == BC250_DPM_TOP_LEVEL - 1u);
	for (i = 0; i < BC250_DPM_RELEASE_STEP_MS / 25u; i++) level = run(&g, 1000, 65, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL && g.thermal_cap == BC250_DPM_TOP_LEVEL);
	CHECK(g.throttle == BC250_DPM_THROTTLE_NONE);

	/* A new episode after a cool spell clamps at once again, at exactly the limit: the spell has held the cap for
	 * a hot step since its last raise (0.7.197: a re-entry inside the hot step does not step, test_reentry). */
	for (i = 0; i < BC250_DPM_HOT_STEP_MS / 25u; i++) CHECK(run(&g, 1000, 65, 25) == BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 87000, 25) == BC250_DPM_TOP_LEVEL - 1u && g.thermal_events == 2);

	/* 90 C: the thermal floor at once (800 MHz since 0.7.205), whatever the load; recovery goes through
	 * release, step by step. 89.999 C is hot, not critical. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	CHECK(run_mc(&g, 1000, 89999, 25) == BC250_DPM_TOP_LEVEL - 1u && g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT);
	CHECK(run(&g, 1000, 90, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_HARD && g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL);
	/* Hot, not critical: the cap is at the bottom already and does not underflow. */
	for (i = 0; i < 100; i++) CHECK(run(&g, 1000, 88, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	for (i = 0; i < 100; i++) CHECK(run_mc(&g, 1000, 82000, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	for (i = 0; i < 30 * BC250_DPM_RELEASE_STEP_MS / 25u; i++) level = run(&g, 1000, 70, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL);

	/* 87 C at the lab floor: the hot step goes under it, one 50 MHz level per hot step, down to 800 MHz and no
	 * further. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 87000, 25) == L(-1) && g.thermal_cap == L(-1));
	CHECK(bc250_dpm_level_mhz(L(-1)) == 950u && bc250_dpm_level_mv(L(-1)) == 820u);
	for (i = 1; i < 3u * BC250_DPM_HOT_STEP_MS / 25u; i++) (void)run(&g, 1000, 89, 25);
	CHECK(run(&g, 1000, 89, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(bc250_dpm_level_mhz(BC250_DPM_THERMAL_FLOOR_LEVEL) == 800u);
	for (i = 0; i < 100; i++) CHECK(run(&g, 1000, 89, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(g.want == L(0));		/* the load never asks below the lab floor */

	/* No reading is treated as critical. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(7);
	in = tick(1000, 60, 25); in.temperature_valid = 0;
	level = bc250_dpm_step(&g, &in); commit_ok(&g, level);
	CHECK(level == L(0) && g.throttle == BC250_DPM_THROTTLE_SENSOR);

	/* Thermal wins over a max setting, the max setting over the load. */
	init_old(&g, L(6));
	for (i = 0; i < 10; i++) level = run(&g, 1000, 60, 25);
	CHECK(level == L(6) && g.throttle == BC250_DPM_THROTTLE_MAX_SETTING);
	CHECK(run(&g, 1000, 87, 25) == L(5) && g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT);
	for (i = 0; i < 20 * BC250_DPM_RELEASE_STEP_MS / 25u; i++) level = run(&g, 1000, 70, 25);
	CHECK(level == L(6) && g.thermal_cap == L(6));   /* the cap is released only up to the setting */
}

static void test_stable_and_failure(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_input in;
	unsigned int level;

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = L(9);
	g.stable = 1;
	CHECK(run(&g, 1000, 60, 25) == L(0) && g.throttle == BC250_DPM_THROTTLE_STABLE);
	CHECK(run(&g, 1000, 60, 25) == L(0));
	g.stable = 0;
	CHECK(run(&g, 1000, 60, 25) == L(5));

	/* A failed apply: the caller does not commit, the governor asks again from where it is. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	in = tick(1000, 60, 25);
	level = bc250_dpm_step(&g, &in);
	CHECK(level == L(5) && g.level == L(0));
	level = bc250_dpm_step(&g, &in);
	CHECK(level == L(5) && g.level == L(0) && g.raises == 0);
}

static void test_session(void)
{
	struct bc250_dpm_session s;
	unsigned int i;
	memset(&s, 0, sizeof(s));
	CHECK(bc250_dpm_session_step(&s, L(0), 25) == BC250_DPM_SESSION_NONE);
	CHECK(bc250_dpm_session_step(&s, L(3), 0) == BC250_DPM_SESSION_SET);
	/* Until the caller has made it durable, it keeps asking. */
	CHECK(bc250_dpm_session_step(&s, L(3), 25) == BC250_DPM_SESSION_SET);
	s.marked = 1;
	CHECK(bc250_dpm_session_step(&s, L(5), 25) == BC250_DPM_SESSION_NONE);
	/* At the floor: cleared only after SESSION_CLEAR_MS in a row. */
	for (i = 1; i < BC250_DPM_SESSION_CLEAR_MS / 25u; i++) CHECK(bc250_dpm_session_step(&s, L(0), 25) == BC250_DPM_SESSION_NONE);
	CHECK(bc250_dpm_session_step(&s, L(0), 25) == BC250_DPM_SESSION_CLEAR);
	/* A raise in between restarts the count. */
	memset(&s, 0, sizeof(s)); s.marked = 1;
	for (i = 0; i < 300; i++) bc250_dpm_session_step(&s, L(0), 25);
	CHECK(bc250_dpm_session_step(&s, L(1), 25) == BC250_DPM_SESSION_NONE && s.floor_ms == 0);
	for (i = 1; i < BC250_DPM_SESSION_CLEAR_MS / 25u; i++) CHECK(bc250_dpm_session_step(&s, L(0), 25) == BC250_DPM_SESSION_NONE);
	/* A stalled tick does not clear it in one go. */
	memset(&s, 0, sizeof(s)); s.marked = 1;
	CHECK(bc250_dpm_session_step(&s, L(0), 60000u) == BC250_DPM_SESSION_NONE);
	/* The thermal-only levels under the lab floor (0.7.205) are not "above the floor": a start that ends at
	 * 900 or 800 MHz is no reason to make the next one fixed, so nothing is marked and a marker still clears. */
	memset(&s, 0, sizeof(s));
	CHECK(bc250_dpm_session_step(&s, L(-1), 25) == BC250_DPM_SESSION_NONE);
	CHECK(bc250_dpm_session_step(&s, BC250_DPM_THERMAL_FLOOR_LEVEL, 25) == BC250_DPM_SESSION_NONE);
	CHECK(!s.marked);
	s.marked = 1; s.floor_ms = 0;
	for (i = 1; i < BC250_DPM_SESSION_CLEAR_MS / 25u; i++)
		CHECK(bc250_dpm_session_step(&s, (i & 1u) ? L(-1) : BC250_DPM_THERMAL_FLOOR_LEVEL, 25) == BC250_DPM_SESSION_NONE);
	CHECK(bc250_dpm_session_step(&s, L(-1), 25) == BC250_DPM_SESSION_CLEAR);
	/* BD-275: a stop or the start of a system power transition ends the start clean only when it is not above the
	 * floor; with nothing marked there is nothing to delete. */
	memset(&s, 0, sizeof(s));
	CHECK(!bc250_dpm_session_ends_clean(&s, L(0)));
	s.marked = 1;
	CHECK(bc250_dpm_session_ends_clean(&s, L(0)));
	CHECK(bc250_dpm_session_ends_clean(&s, L(-1)));
	CHECK(bc250_dpm_session_ends_clean(&s, BC250_DPM_THERMAL_FLOOR_LEVEL));
	CHECK(bc250_dpm_session_ends_clean(&s, BC250_DPM_IDLE_LEVEL));
	CHECK(!bc250_dpm_session_ends_clean(&s, L(1)));
	CHECK(!bc250_dpm_session_ends_clean(&s, BC250_DPM_TOP_LEVEL));
	/* While the system goes down the governor holds the floor; under the floor nothing moves. */
	CHECK(bc250_dpm_system_down_target(L(5), 1) == L(0));
	CHECK(bc250_dpm_system_down_target(BC250_DPM_TOP_LEVEL, 1) == L(0));
	CHECK(bc250_dpm_system_down_target(L(0), 1) == L(0));
	CHECK(bc250_dpm_system_down_target(L(-1), 1) == L(-1));
	CHECK(bc250_dpm_system_down_target(BC250_DPM_IDLE_LEVEL, 1) == BC250_DPM_IDLE_LEVEL);
	for (i = 0; i <= BC250_DPM_TOP_LEVEL; i++) CHECK(bc250_dpm_system_down_target(i, 0) == i);
	/* The restart of BD-275: an administrator floor of 1500 MHz holds the governor above the lab floor, so the 10 s
	 * clear never comes. At the start of the transition the floor goes in and the start ends clean; the held governor
	 * then asks for 1500 MHz at every tick of the way down and must never mark again. */
	memset(&s, 0, sizeof(s));
	CHECK(bc250_dpm_session_step(&s, L(5), 25) == BC250_DPM_SESSION_SET);
	s.marked = 1;
	for (i = 0; i < 1000; i++) CHECK(bc250_dpm_session_step(&s, L(5), 25) == BC250_DPM_SESSION_NONE);
	CHECK(!bc250_dpm_session_ends_clean(&s, L(5)));      /* not at the floor yet: the marker must stay */
	CHECK(bc250_dpm_session_ends_clean(&s, L(0)));       /* the floor apply went through */
	s.marked = 0; s.floor_ms = 0;                         /* the caller deleted it */
	for (i = 0; i < 1000; i++)
		CHECK(bc250_dpm_session_step(&s, bc250_dpm_system_down_target(L(5), 1), 25) == BC250_DPM_SESSION_NONE);
	CHECK(!s.marked);
	/* Back in S0 the hold ends, and the first raise marks before it reaches the hardware, as in any start. */
	CHECK(bc250_dpm_session_step(&s, bc250_dpm_system_down_target(L(5), 0), 25) == BC250_DPM_SESSION_SET);
}

/* ---- runtime tuning (0.7.185) ------------------------------------------------------------------- */

/* The defaults keep invariant 1 at the table's widest step (1100/1000) and the order, at compile time. */
typedef char dpm_default_lowering[(11u * (BC250_DPM_DOWN_PERMILLE + 1u) <= 10u * BC250_DPM_UP_PERMILLE) ? 1 : -1];
typedef char dpm_default_order[(BC250_DPM_DOWN_PERMILLE < BC250_DPM_TARGET_PERMILLE &&
				BC250_DPM_TARGET_PERMILLE < BC250_DPM_UP_PERMILLE) ? 1 : -1];
typedef char dpm_strict_form_admits_818[(818u * 1100u < 900u * 1000u) ? 1 : -1];
typedef char dpm_default_hold[(BC250_DPM_DOWN_HOLD_MS >= BC250_DPM_TUNE_MIN_HOLD_MS &&
			       BC250_DPM_DOWN_HOLD_MS <= BC250_DPM_TUNE_MAX_HOLD_MS) ? 1 : -1];

static struct bc250_dpm_tune tune(unsigned int up, unsigned int target, unsigned int down, unsigned int hold,
				  unsigned int floor_level)
{
	struct bc250_dpm_tune t;
	bc250_dpm_tune_default(&t);
	/* The thermal timing at its defaults, with the soft zone of 0.7.213 off: every case that builds a tune this way
	 * was written for the 0.7.212 thermal rules and asserts the clock they give. test_zone builds its own. */
	bc250_dpm_tune_zone_off(&t);
	t.up_permille = up;
	t.target_permille = target;
	t.down_permille = down;
	t.down_hold_ms = hold;
	t.floor_level = floor_level;
	return t;
}

/* Independent references for the two invariants. Invariant 1 straight from its inequality; invariant 2 by asking
 * bc250_dpm_step itself where a raise from each level goes, so the check is held to what the governor does. */
static int ref_lowering(const struct bc250_dpm_tune *t)
{
	unsigned int l;
	for (l = BC250_DPM_FLOOR_LEVEL + 1u; l < BC250_CLOCK_LEVELS; l++)
		if ((t->down_permille + 1u) * bc250_clock_points[l].mhz > t->up_permille * bc250_clock_points[l - 1].mhz)
			return 0;
	return 1;
}

static int ref_raise(const struct bc250_dpm_tune *t)
{
	unsigned int l, busy;
	for (l = BC250_DPM_FLOOR_LEVEL; l < BC250_DPM_TOP_LEVEL; l++)
		for (busy = t->up_permille; busy <= 1000u; busy++) {
			struct bc250_dpm_governor g;
			/* Through tick(), which sets EVERY field, and never field by field: an input this reference
			 * leaves unset is read by bc250_dpm_step all the same, and the reference then measures
			 * something else than the tune it is validating. BD-127 left compute_work unset here,
			 * and because the compute set is on by default a non-zero stack slot made this reference
			 * govern with 400/300/200 instead of *t: gcc 12.2 -O1 reported 807 failures of invariant 2
			 * where MSVC /Od reported none (BD-127 review). */
			struct bc250_dpm_input in = tick(busy, 60, 25);
			unsigned int next;
			bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
			g.tune = *t;
			g.tune.floor_level = L(0);
			g.level = l;
			next = bc250_dpm_step(&g, &in);
			if (next <= l) return -1;      /* not a raise: the reference itself is wrong */
			if (t->down_permille * bc250_clock_points[next].mhz > busy * bc250_clock_points[l].mhz) return 0;
		}
	return 1;
}

/* ---- the operator's V/F curve and its trial (0.7.210) ------------------------------------------- */

/* The default curve is the table's own line, so a start that nobody tuned behaves exactly as 0.7.207 did; a
 * candidate is checked whole, and a trial ends by itself. */
static void test_curve(void)
{
	struct bc250_clock_curve line, c;
	struct bc250_dpm_curve_state s;
	unsigned int i, level = 99u;

	bc250_clock_curve_default(&line);
	for (i = 0; i < BC250_CURVE_POINTS; i++)
		CHECK(line.mv[i] == bc250_clock_points[BC250_CURVE_FIRST_LEVEL + i * BC250_CURVE_STRIDE].mv);
	CHECK(bc250_clock_curve_is_default(&line));
	CHECK(bc250_clock_curve_check_ex(&line, 0, &level) == BC250_CLOCK_CURVE_OK);
	/* Below the first level the curve has no say: the table's own voltage, as every point under the lab floor
	 * is the floor's 820 mV. Above the table the last point answers, as bc250_dpm_level_mhz does.
	 * On the 50 MHz grid, midpoints between 100 MHz anchors interpolate linearly (exact match on the default line). */
	for (i = 0; i < BC250_CLOCK_LEVELS; i++)
		CHECK(bc250_clock_curve_mv(&line, i) == bc250_clock_points[i].mv);
	CHECK(bc250_clock_curve_mv(&line, 99u) == bc250_clock_points[BC250_CLOCK_LEVELS - 1].mv);
	CHECK(bc250_clock_curve_checksum(&line) == bc250_clock_curve_checksum(&line));

	/* A real undervolt: every editable point at its own floor. It passes, and it is not the default. */
	c = line;
	for (i = 0; i < BC250_CURVE_POINTS; i++)
		c.mv[i] = bc250_clock_floor_mv_ex(bc250_dpm_level_mhz(BC250_CURVE_FIRST_LEVEL + i * BC250_CURVE_STRIDE), 0);
	CHECK(bc250_clock_curve_check_ex(&c, 0, &level) == BC250_CLOCK_CURVE_OK);
	CHECK(!bc250_clock_curve_is_default(&c));
	CHECK(bc250_clock_curve_checksum(&c) != bc250_clock_curve_checksum(&line));
	CHECK(c.mv[0] == BC250_CLOCK_FLOOR_MV);
	/* Interpolated 50 MHz midpoints of an undervolted curve stay within the allowed voltage band and monotonic. */
	for (i = BC250_CURVE_FIRST_LEVEL; i < BC250_CLOCK_LEVELS; i++) {
		unsigned int mv = bc250_clock_curve_mv(&c, i);
		CHECK(bc250_clock_point_allowed_ex(bc250_clock_points[i].mhz, mv, 0));
		if (i > BC250_CURVE_FIRST_LEVEL) CHECK(mv >= bc250_clock_curve_mv(&c, i - 1u));
	}

	/* Every refusal, one at a time, with the level it happened at. */
	c = line; c.mv[0] = BC250_CLOCK_FLOOR_MV + 1u;
	CHECK(bc250_clock_curve_check_ex(&c, 0, &level) == BC250_CLOCK_CURVE_FLOOR && level == BC250_CURVE_FIRST_LEVEL);
	c = line; c.mv[0] = BC250_CLOCK_FLOOR_MV - 1u;
	CHECK(bc250_clock_curve_check_ex(&c, 0, &level) != BC250_CLOCK_CURVE_OK);
	c = line; c.mv[BC250_CURVE_POINTS - 1] = BC250_CLOCK_CEILING_MV + 1u;
	CHECK(bc250_clock_curve_check_ex(&c, 0, &level) == BC250_CLOCK_CURVE_RANGE &&
	      level == BC250_CLOCK_LEVELS - 1u);
	c = line; c.mv[BC250_CURVE_POINTS - 1] = BC250_CLOCK_FLOOR_MV - 1u;
	CHECK(bc250_clock_curve_check_ex(&c, 0, &level) == BC250_CLOCK_CURVE_RANGE);
	/* Deeper than the band admits at that clock. */
	c = line; c.mv[5] = bc250_clock_floor_mv_ex(bc250_dpm_level_mhz(BC250_CURVE_FIRST_LEVEL + 5u * BC250_CURVE_STRIDE), 0) - 1u;
	CHECK(bc250_clock_curve_check_ex(&c, 0, &level) == BC250_CLOCK_CURVE_DEPTH &&
	      level == BC250_CURVE_FIRST_LEVEL + 5u * BC250_CURVE_STRIDE);
	/* A falling voltage with a rising clock: the one shape the governor's own transitions could not carry. */
	c = line; c.mv[3] = c.mv[2] - 1u;
	CHECK(bc250_clock_curve_check_ex(&c, 0, &level) == BC250_CLOCK_CURVE_ORDER &&
	      level == BC250_CURVE_FIRST_LEVEL + 3u * BC250_CURVE_STRIDE);
	CHECK(bc250_clock_curve_check_ex(NULL, 0, &level) == BC250_CLOCK_CURVE_NULL);
	/* A flat step is legal: two neighbours at the same voltage is what the table itself does below the floor,
	 * and an operator who flattens the top of the line is not asking for anything new. */
	c = line; c.mv[BC250_CURVE_POINTS - 2] = c.mv[BC250_CURVE_POINTS - 1];
	CHECK(bc250_clock_curve_check_ex(&c, 0, &level) == BC250_CLOCK_CURVE_OK);
	/* The whole line at the lab point is not a curve, it is a 155 mV undervolt at 2000 MHz: the band refuses it
	 * at the first level where the line is further away than BC250_CURVE_UNDERVOLT_MV. */
	c = line;
	for (i = 1; i < BC250_CURVE_POINTS; i++) c.mv[i] = c.mv[0];
	CHECK(bc250_clock_curve_check_ex(&c, 0, &level) == BC250_CLOCK_CURVE_DEPTH);
	CHECK(level > BC250_CURVE_FIRST_LEVEL && level <= BC250_DPM_TOP_LEVEL);

	/* The trial's whole life. Nothing here writes to disk: that is the caller's, and only on a keep. */
	bc250_dpm_curve_init(&s, NULL);
	CHECK(bc250_clock_curve_is_default(&s.stored) && bc250_clock_curve_is_default(&s.active));
	CHECK(!s.trial && !s.apply && s.serial == 0 && bc250_dpm_curve_remaining_ms(&s) == 0);
	CHECK(bc250_dpm_curve_level_mv(&s, BC250_CURVE_FIRST_LEVEL) == BC250_CLOCK_FLOOR_MV);
	CHECK(bc250_dpm_curve_level_vid(&s, BC250_CURVE_FIRST_LEVEL) == bc250_clock_vid(BC250_CLOCK_FLOOR_MV));
	/* Nothing on trial: a keep and a cancel both have nothing to do, and neither invents a change. 0 means
	 * "no trial", which the caller shows differently from -1, "not applied yet" (0.7.211). */
	CHECK(bc250_dpm_curve_keep(&s, 0) == 0 && !bc250_dpm_curve_cancel(&s) && s.serial == 0);
	CHECK(!bc250_dpm_curve_reset(&s) && s.serial == 0);

	/* A candidate: active at once, a window of its own, and one forced re-apply owed to the governor. */
	c = line;
	for (i = 0; i < BC250_CURVE_POINTS; i++)
		c.mv[i] = bc250_clock_floor_mv_ex(bc250_dpm_level_mhz(BC250_CURVE_FIRST_LEVEL + i * BC250_CURVE_STRIDE), 0);
	CHECK(bc250_dpm_curve_set_ex(&s, &c, 20000u, 0, &level) == BC250_CLOCK_CURVE_OK);
	CHECK(s.trial && s.serial == 1 && s.sets == 1 && s.trial_ms == 20000u);
	CHECK(bc250_dpm_curve_remaining_ms(&s) == 20000u);
	CHECK(bc250_dpm_curve_level_mv(&s, BC250_DPM_TOP_LEVEL) == c.mv[BC250_CURVE_POINTS - 1]);
	/* Under the lab floor the candidate changes nothing at all. */
	CHECK(bc250_dpm_curve_level_mv(&s, BC250_DPM_IDLE_LEVEL) == BC250_CLOCK_FLOOR_MV);
	/* take() says the governor owes a re-apply; it does NOT say the hardware has the curve. Only a
	 * transaction that went through records that, which is what a KEEP is then allowed to rely on. */
	CHECK(bc250_dpm_curve_take(&s) && s.applied != s.serial);
	CHECK(!bc250_dpm_curve_take(&s));               /* once per change, not once per tick */
	bc250_dpm_curve_applied(&s, s.serial);
	CHECK(s.applied == s.serial);
	/* A serial that is not the current one is ignored, so a candidate nobody applied cannot count as
	 * applied because a later apply of an older one happened to land. */
	bc250_dpm_curve_applied(&s, s.serial + 7u);
	CHECK(s.applied == s.serial);
	/* The window runs out and the stored curve comes back by itself, with a re-apply owed again. */
	for (i = 0; i < 19u; i++) CHECK(!bc250_dpm_curve_tick(&s, 1000u));
	CHECK(bc250_dpm_curve_remaining_ms(&s) == 1000u);
	CHECK(bc250_dpm_curve_tick(&s, 1000u));
	CHECK(!s.trial && s.reverts == 1 && s.serial == 2 && bc250_clock_curve_is_default(&s.active));
	CHECK(bc250_dpm_curve_take(&s));
	bc250_dpm_curve_applied(&s, s.serial);
	CHECK(s.applied == 2u);
	CHECK(!bc250_dpm_curve_tick(&s, 100000u));      /* no window, no revert, no serial */
	CHECK(s.serial == 2u);

	/* A keep inside the window: the candidate becomes the stored curve and the hardware needs nothing. The
	 * candidate must have run first (0.7.211): a KEEP in the same governor tick as the SET, and a KEEP after
	 * an apply the clock gate refused, both answer -1 and store nothing. */
	CHECK(bc250_dpm_curve_set_ex(&s, &c, 0u, 0, &level) == BC250_CLOCK_CURVE_OK);
	CHECK(s.trial_ms == BC250_DPM_CURVE_TRIAL_MIN_MS);      /* 0 is clamped up, not taken literally */
	CHECK(bc250_dpm_curve_keep(&s, 0) == -1 && s.trial && s.keeps == 0);   /* nothing applied, no time passed */
	CHECK(bc250_dpm_curve_take(&s));
	CHECK(bc250_dpm_curve_keep(&s, 0) == -1 && s.trial);        /* the apply has not gone through yet */
	bc250_dpm_curve_applied(&s, s.serial);
	CHECK(bc250_dpm_curve_keep(&s, 0) == -1 && s.trial);        /* applied, but inside one governor tick */
	CHECK(!bc250_dpm_curve_tick(&s, BC250_DPM_CURVE_KEEP_MIN_MS));
	/* The caller stores the candidate between the two halves. The window cannot run out under it, and a disk
	 * that refuses gives the trial back: the deadline that passed meanwhile ends it at the next tick. */
	CHECK(bc250_dpm_curve_keep(&s, 0) == 1 && s.trial && s.keeps == 0);
	CHECK(!bc250_dpm_curve_tick(&s, 1000000u) && s.trial);
	bc250_dpm_curve_kept(&s, 0);
	CHECK(s.trial && s.keeps == 0 && bc250_clock_curve_is_default(&s.stored));
	CHECK(bc250_dpm_curve_tick(&s, 1u) && !s.trial && bc250_clock_curve_is_default(&s.active));
	CHECK(bc250_dpm_curve_take(&s));
	CHECK(bc250_dpm_curve_set_ex(&s, &c, 0u, 0, &level) == BC250_CLOCK_CURVE_OK && bc250_dpm_curve_take(&s));
	bc250_dpm_curve_applied(&s, s.serial);
	CHECK(!bc250_dpm_curve_tick(&s, BC250_DPM_CURVE_KEEP_MIN_MS) && bc250_dpm_curve_keep(&s, 0) == 1);
	{
		/* A trial that a KEEP kept holds its serial, because the kept candidate stays active and nothing is on
		 * trial after it. A second keep of that serial is refused because no trial runs, which the comparison of
		 * the serial never sees. */
		const unsigned int kept = s.serial;
		s.stored = s.candidate;
		bc250_dpm_curve_kept(&s, 1);
		CHECK(!s.trial && s.keeps == 1 && s.serial == kept);
		CHECK(bc250_dpm_curve_keep(&s, kept) == 0 && bc250_dpm_curve_keep(&s, kept + 1u) == 0);
	}
	CHECK(!bc250_dpm_curve_take(&s));               /* a keep changes no voltage: nothing to re-apply */
	for (i = 0; i < BC250_CURVE_POINTS; i++) CHECK(s.stored.mv[i] == c.mv[i] && s.active.mv[i] == c.mv[i]);
	CHECK(!bc250_clock_curve_is_default(&s.stored));
	CHECK(!bc250_dpm_curve_tick(&s, 1000000u));     /* a kept curve has no deadline */
	/* A power transition ends the trial while the disk is busy: the kept curve comes into force after it. */
	{
		struct bc250_dpm_curve_state t;
		bc250_dpm_curve_init(&t, NULL);
		CHECK(bc250_dpm_curve_set_ex(&t, &c, 0u, 0, &level) == BC250_CLOCK_CURVE_OK);
		bc250_dpm_curve_applied(&t, t.serial);
		CHECK(!bc250_dpm_curve_tick(&t, BC250_DPM_CURVE_KEEP_MIN_MS) && bc250_dpm_curve_keep(&t, 0) == 1);
		CHECK(bc250_dpm_curve_cancel(&t) && bc250_dpm_curve_take(&t) && bc250_clock_curve_is_default(&t.active));
		t.stored = t.candidate;
		bc250_dpm_curve_kept(&t, 1);
		CHECK(!t.trial && t.active.mv[0] == c.mv[0] && t.active.mv[BC250_CURVE_POINTS - 1] == c.mv[BC250_CURVE_POINTS - 1]);
		CHECK(t.applied != t.serial && bc250_dpm_curve_take(&t));
	}
	/* The same transition, and a disk that failed after it had touched the old curve: nothing is stored any more, so
	 * the curve that the end of the trial put back is not in force either. */
	{
		struct bc250_dpm_curve_state t;
		bc250_dpm_curve_init(&t, &c);
		CHECK(bc250_dpm_curve_set_ex(&t, &line, 0u, 0, &level) == BC250_CLOCK_CURVE_OK);
		bc250_dpm_curve_applied(&t, t.serial);
		CHECK(!bc250_dpm_curve_tick(&t, BC250_DPM_CURVE_KEEP_MIN_MS) && bc250_dpm_curve_keep(&t, 0) == 1);
		CHECK(bc250_dpm_curve_cancel(&t) && bc250_dpm_curve_take(&t) && t.active.mv[0] == c.mv[0]);
		bc250_clock_curve_default(&t.stored);
		bc250_dpm_curve_kept(&t, 0);
		CHECK(!t.trial && t.keeps == 0 && bc250_clock_curve_is_default(&t.active));
		CHECK(t.applied != t.serial && bc250_dpm_curve_take(&t));
	}

	/* A second trial on top of a kept curve, then a cancel: the revert target is the kept curve and never
	 * the first candidate. */
	{
		struct bc250_clock_curve deeper = line;
		unsigned int serial = s.serial;
		deeper.mv[BC250_CURVE_POINTS - 1] = BC250_CLOCK_CEILING_MV - 1u;
		CHECK(bc250_dpm_curve_set_ex(&s, &line, 30000u, 0, &level) == BC250_CLOCK_CURVE_OK);
		CHECK(s.serial == serial + 1u && s.trial);
		CHECK(bc250_dpm_curve_set_ex(&s, &deeper, 30000u, 0, &level) == BC250_CLOCK_CURVE_OK);
		CHECK(s.serial == serial + 2u && s.trial_ms == 30000u && bc250_dpm_curve_remaining_ms(&s) == 30000u);
		/* The second candidate was never applied, so a KEEP here would store a curve the hardware never
		 * carried: that is refused, and the cancel is the way out. */
		CHECK(bc250_dpm_curve_keep(&s, 0) == -1 && s.trial);
		CHECK(bc250_dpm_curve_cancel(&s) && s.cancels == 1);
		for (i = 0; i < BC250_CURVE_POINTS; i++) CHECK(s.active.mv[i] == c.mv[i]);
		CHECK(bc250_dpm_curve_take(&s));
		bc250_dpm_curve_applied(&s, s.serial);
	}
	/* The apply the clock gate refused: the governor takes the re-apply, the transaction fails, so nothing
	 * records the serial and the KEEP stays refused however long the window runs (0.7.211). */
	{
		unsigned int serial;
		CHECK(bc250_dpm_curve_set_ex(&s, &line, 30000u, 0, &level) == BC250_CLOCK_CURVE_OK);
		serial = s.serial;
		CHECK(bc250_dpm_curve_take(&s));        /* the caller tried and the hardware refused */
		CHECK(!bc250_dpm_curve_tick(&s, 5000u));
		CHECK(bc250_dpm_curve_keep(&s, 0) == -1 && s.trial && s.applied != serial);
		CHECK(bc250_dpm_curve_cancel(&s));
		CHECK(bc250_dpm_curve_take(&s));
		bc250_dpm_curve_applied(&s, s.serial);
	}
	/* A candidate the checks refuse never becomes active and never moves the serial. */
	{
		struct bc250_clock_curve bad = c;
		unsigned int serial = s.serial;
		bad.mv[0] = BC250_CLOCK_FLOOR_MV + 10u;
		CHECK(bc250_dpm_curve_set_ex(&s, &bad, 20000u, 0, &level) == BC250_CLOCK_CURVE_FLOOR);
		CHECK(s.serial == serial && !s.trial && s.active.mv[0] == c.mv[0]);
	}
	/* The window is bounded at both ends, whatever a caller asks for. */
	CHECK(bc250_dpm_curve_set_ex(&s, &line, 1u, 0, &level) == BC250_CLOCK_CURVE_OK);
	CHECK(s.trial_ms == BC250_DPM_CURVE_TRIAL_MIN_MS);
	CHECK(bc250_dpm_curve_set_ex(&s, &line, 10u * 60u * 1000u, 0, &level) == BC250_CLOCK_CURVE_OK);
	CHECK(s.trial_ms == BC250_DPM_CURVE_TRIAL_MAX_MS);
	/* The reset ends a trial too. The stored curve belongs to the disk: it goes when the caller has deleted it. */
	CHECK(bc250_dpm_curve_reset(&s));
	CHECK(!s.trial && bc250_clock_curve_is_default(&s.active) && !bc250_clock_curve_is_default(&s.stored));
	CHECK(bc250_dpm_curve_take(&s));
	bc250_dpm_curve_applied(&s, s.serial);
	CHECK(!bc250_dpm_curve_reset(&s));              /* already the line: nothing to change, nothing to apply */

	/* A start that reads a stored curve runs it from its first level change, with nothing owed. */
	bc250_dpm_curve_init(&s, &c);
	for (i = 0; i < BC250_CURVE_POINTS; i++) CHECK(s.active.mv[i] == c.mv[i] && s.stored.mv[i] == c.mv[i]);
	CHECK(!s.apply && !s.trial && s.serial == 0);
	CHECK(bc250_dpm_curve_level_vid(&s, BC250_DPM_TOP_LEVEL) ==
	      bc250_clock_vid(c.mv[BC250_CURVE_POINTS - 1]));

	/* A KEEP names the trial that it keeps. A second writer replaces the candidate between the read that a
	 * person saw and the request; the serial of that read is then not the serial of the trial that runs, and
	 * the keep stores nothing. The curve of the first trial is the one the person agreed to, so storing the
	 * second one would run voltages that nobody chose at every later start. */
	{
		struct bc250_clock_curve deeper = line;
		unsigned int first;

		bc250_dpm_curve_init(&s, NULL);
		CHECK(bc250_dpm_curve_set_ex(&s, &c, 0u, 0, &level) == BC250_CLOCK_CURVE_OK);
		first = s.serial;
		CHECK(first != 0u);
		bc250_dpm_curve_applied(&s, s.serial);
		CHECK(!bc250_dpm_curve_tick(&s, BC250_DPM_CURVE_KEEP_MIN_MS));
		/* The trial that the caller named is the one that runs: the keep stands. */
		CHECK(bc250_dpm_curve_keep(&s, first) == 1 && s.keeps == 0);
		s.keeping = 0;                  /* the caller did not go on to store it */
		/* The second writer, and a window long enough that the new candidate is applied and tried as well. */
		deeper.mv[BC250_CURVE_POINTS - 1] = BC250_CLOCK_CEILING_MV - 1u;
		CHECK(bc250_dpm_curve_set_ex(&s, &deeper, 0u, 0, &level) == BC250_CLOCK_CURVE_OK);
		CHECK(s.serial != first);
		bc250_dpm_curve_applied(&s, s.serial);
		CHECK(!bc250_dpm_curve_tick(&s, BC250_DPM_CURVE_KEEP_MIN_MS));
		/* Every rule but the identity now admits the keep, which is why the identity has to be its own rule. */
		CHECK(bc250_dpm_curve_keep(&s, first) == BC250_DPM_CURVE_KEEP_OTHER);
		CHECK(!s.keeping && s.keeps == 0 && s.trial && bc250_clock_curve_is_default(&s.stored));
		/* 0 names no trial: an older tool keeps the behaviour it had. */
		CHECK(bc250_dpm_curve_keep(&s, 0) == 1);
		s.keeping = 0;
		CHECK(bc250_dpm_curve_keep(&s, s.serial) == 1);
		s.keeping = 0;
		/* The identity is judged before the other rules: a cancelled trial is still "nothing on trial". */
		CHECK(bc250_dpm_curve_cancel(&s) && bc250_dpm_curve_keep(&s, first) == 0);
	}

	/* The serial never becomes 0 again while a trial runs. A start that wraps its counter would otherwise show
	 * a running trial as one that no caller can name, and every KEEP would be taken as a keep of anything. */
	{
		unsigned int step;

		bc250_dpm_curve_init(&s, NULL);
		s.serial = 0xFFFFFFFFu;
		for (step = 0; step < 4u; step++) {
			CHECK(bc250_dpm_curve_set_ex(&s, &c, 0u, 0, &level) == BC250_CLOCK_CURVE_OK);
			CHECK(s.trial && s.serial != 0u);
			CHECK(bc250_dpm_curve_cancel(&s) && s.serial != 0u);
			s.serial = 0xFFFFFFFFu - step;       /* the wrap from each of the last words of the range */
		}
	}
}

static void test_tune_check(void)
{
	struct bc250_dpm_tune t, d;
	struct bc250_dpm_governor g;
	unsigned int up, target, down, compared = 0;

	bc250_dpm_tune_default(&d);
	CHECK(d.up_permille == 900u && d.target_permille == 800u && d.down_permille == 650u && d.down_hold_ms == 200u &&
	      d.floor_level == L(0));
	/* 0.7.213 + 50 MHz grid: the soft release is on by default, 4.0 C under HOT_MC (83.0 C) with a 2 s step, and it is
	 * the up side of the soft zone, whose threshold is 1.0 C under HOT_MC (86.0 C) with a 750 ms step and a 15 s lead. */
	CHECK(d.hot_step_ms == 250u && d.soft_delta_mc == 4000u && d.soft_step_ms == 2000u);
	CHECK(d.zone_delta_mc == 1000u && d.zone_step_ms == 750u && d.zone_lead_ms == 15000u);
	CHECK(bc250_dpm_zone_mc(&d) == 86000 && bc250_dpm_warm_mc(&d) == 83000);
	CHECK(bc250_dpm_tune_check(&d, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_OK);
	CHECK(bc250_dpm_tune_check(&d, L(0)) == BC250_DPM_TUNE_OK);        /* a fixed-lab ceiling: no runtime floor is fine */
	CHECK(ref_lowering(&d) == 1 && ref_raise(&d) == 1);
	bc250_dpm_init(&g, L(7));
	CHECK(memcmp(&g.tune, &d, sizeof(d)) == 0 && g.floor_ticks == 0);

	/* Ranges. */
	t = tune(1001, 800, 650, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_RANGE);
	t = tune(900, 800, 99, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_RANGE);
	t = tune(900, 0, 650, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_RANGE);
	t = tune(1000, 999, 100, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	/* Order: down < target < up, strictly. */
	t = tune(900, 650, 650, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ORDER);
	t = tune(900, 900, 650, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ORDER);
	t = tune(600, 800, 650, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ORDER);
	/* Invariant 1 at its exact edge for up 900 on the 50 MHz grid: 1050 x 857 = 899850 <= 900000 admits down 856,
	 * 1050 x 858 = 900900 does not admit 857. (target 899 keeps invariant 2 out of the way.) */
	t = tune(900, 899, 856, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_OK);
	t = tune(900, 899, 857, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_LOWERING);
	/* The strict form without the +1 would admit 818 (dpm_strict_form_admits_818): at 1100 MHz a load that reads
	 * 818 permille (the work of 899.8 to 900.9 permille at 1000 MHz) can hold the average at 817, one under it, and
	 * lower; at 1000 MHz the same work reads 899 or 900, and 900 is up. */
	/* Invariant 2: a target just above down lets a raise land below down. */
	t = tune(370, 336, 335, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_RAISE);
	CHECK(ref_lowering(&t) == 1 && ref_raise(&t) == 0);
	/* The A/B tune of the 0.7.185 lab plan. */
	t = tune(750, 650, 500, 200, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	/* The hold. */
	t = tune(900, 800, 650, 99, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_HOLD);
	t = tune(900, 800, 650, 100, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = tune(900, 800, 650, 5000, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = tune(900, 800, 650, 5001, L(0)); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_HOLD);
	/* The floor: a level at or below the start's ceiling. */
	t = tune(900, 800, 650, 200, BC250_DPM_TOP_LEVEL); CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_OK);
	CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL - 1u) == BC250_DPM_TUNE_FLOOR);
	CHECK(bc250_dpm_tune_check(&t, L(0)) == BC250_DPM_TUNE_FLOOR);
	t = tune(900, 800, 650, 200, BC250_DPM_TOP_LEVEL + 1u); CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_FLOOR);
	/* Under an overclock tier the floor may sit up to the tier's ceiling, never above the overclock top. */
	CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL + 4u) == BC250_DPM_TUNE_OK);
	t = tune(900, 800, 650, 200, BC250_DPM_OC_TOP_LEVEL + 1u); CHECK(bc250_dpm_tune_check(&t, L(99)) == BC250_DPM_TUNE_FLOOR);
	t = tune(900, 800, 650, 200, L(6)); CHECK(bc250_dpm_tune_check(&t, L(6)) == BC250_DPM_TUNE_OK);
	/* The thermal timing (0.7.197): each field at both edges and one past each, the soft delta's 0 (off) admitted. */
	t = d; t.hot_step_ms = 249; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_THERMAL);
	t = d; t.hot_step_ms = 250; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.hot_step_ms = 10000; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.hot_step_ms = 10001; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_THERMAL);
	t = d; t.hot_step_ms = 0; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_THERMAL);
	/* The soft delta's own range, with the zone off so that the deadband rule is not what answers (it has its own
	 * cases below): 0 is the release off, then 500..4500 mC. */
	t = d; bc250_dpm_tune_zone_off(&t); CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.soft_delta_mc = 1; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_THERMAL);
	t = d; t.soft_delta_mc = 499; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_THERMAL);
	t = d; t.soft_delta_mc = 500; t.zone_delta_mc = 0; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.soft_delta_mc = 4500; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.soft_delta_mc = 4501; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_THERMAL);
	t = d; t.soft_delta_mc = 0x80000000u; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_THERMAL);
	t = d; t.soft_step_ms = 1999; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_THERMAL);
	t = d; t.soft_step_ms = 2000; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.soft_step_ms = 30000; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.soft_step_ms = 30001; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_THERMAL);
	/* The soft step is checked while the release is off, so that turning it on later is the delta alone. */
	t = d; bc250_dpm_tune_zone_off(&t); t.soft_step_ms = 0;
	CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_THERMAL);
	/* The soft threshold stays strictly inside RELEASE..HOT at both edges of the delta (compile time below). */

	/* The soft zone (0.7.213), each field at both edges and one past each, and the deadband. */
	t = d; t.zone_delta_mc = 0; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);   /* the zone off */
	t = d; t.zone_delta_mc = 499; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ZONE);
	t = d; t.zone_delta_mc = 500; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.zone_delta_mc = 3500; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.zone_delta_mc = 4000; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ZONE); /* no deadband */
	t = d; t.zone_delta_mc = 4001; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ZONE); /* past the max */
	t = d; t.zone_delta_mc = 0x80000000u; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ZONE);
	t = d; t.zone_step_ms = 249; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ZONE);
	t = d; t.zone_step_ms = 250; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.zone_step_ms = 30000; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.zone_step_ms = 30001; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ZONE);
	/* The zone's step and lead are checked while the zone is off, so that turning it on is the delta alone. */
	t = d; t.zone_delta_mc = 0; t.zone_step_ms = 0; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ZONE);
	t = d; t.zone_lead_ms = 0; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);     /* the lead off */
	t = d; t.zone_lead_ms = 60000; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	t = d; t.zone_lead_ms = 60001; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ZONE);
	/* A zone with no soft release above it would have a way down and no way back up until RELEASE_MC: refused by the
	 * same inequality, and the deadband at its exact edge. */
	t = d; t.soft_delta_mc = 0; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ZONE);
	t = d; t.zone_delta_mc = 1000; t.soft_delta_mc = 1499; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_ZONE);
	t = d; t.zone_delta_mc = 1000; t.soft_delta_mc = 1500; CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK);
	/* bc250_dpm_tune_zone_off is the 0.7.212 rules and must be admitted whatever else a tune holds. */
	t = d; bc250_dpm_tune_zone_off(&t);
	CHECK(bc250_dpm_tune_check(&t, L(10)) == BC250_DPM_TUNE_OK && bc250_dpm_zone_mc(&t) == 0 &&
	      bc250_dpm_warm_mc(&t) == BC250_DPM_WARM_MC && t.soft_delta_mc == 0u);

	/* set_tune: a refused tune leaves the governor's as it was, an admitted one replaces it. */
	bc250_dpm_init(&g, L(6));
	t = tune(750, 650, 500, 300, L(7));
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_FLOOR && memcmp(&g.tune, &d, sizeof(d)) == 0);
	t.floor_level = L(6);
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK && memcmp(&g.tune, &t, sizeof(t)) == 0);

	/* The check against the references: invariant 1 on a fine grid, invariant 2 (and 1) on a coarser one. */
	for (up = 110; up <= 1000; up += 7)
		for (down = 100; down < up; down++) {
			t = tune(up, up - 1u, down, 200, L(0));
			if (down + 1u >= up) continue;
			{
				enum bc250_dpm_tune_error e = bc250_dpm_tune_check(&t, L(10));
				CHECK((e != BC250_DPM_TUNE_LOWERING) == ref_lowering(&t));
				compared++;
			}
		}
	for (up = 150; up <= 1000; up += 50)
		for (down = 100; down < up; down += 45)
			for (target = down + 1u; target < up; target += 40) {
				enum bc250_dpm_tune_error e;
				int r1, r2;
				t = tune(up, target, down, 200, L(0));
				e = bc250_dpm_tune_check(&t, L(10));
				r1 = ref_lowering(&t);
				r2 = r1 ? ref_raise(&t) : 1;
				CHECK(r2 >= 0);
				CHECK((e == BC250_DPM_TUNE_OK) == (r1 && r2 == 1));
				if (!r1) CHECK(e == BC250_DPM_TUNE_LOWERING);
				else if (r2 == 0) CHECK(e == BC250_DPM_TUNE_RAISE);
				compared++;
			}
	CHECK(compared > 50000u);
}

/* The settle-and-hold sweep of test_no_oscillation, for any tune; returns the level changes after the settle. */
static unsigned int sweep_changes(const struct bc250_dpm_tune *t, unsigned int max_level, unsigned int demand,
				  unsigned int *settled)
{
	struct bc250_dpm_governor g;
	unsigned int i, last = 0, changes = 0, level = 0;
	bc250_dpm_init(&g, max_level);
	g.tune = *t;
	for (i = 0; i < 1000; i++) {
		unsigned int mhz = bc250_dpm_level_mhz(g.level);
		unsigned int busy = demand >= mhz ? 1000u : demand * 1000u / mhz;
		level = run(&g, busy, 60, 25);
		if (i >= 700 && level != last) changes++;
		last = level;
	}
	*settled = level;
	return changes;
}

static void test_tune_no_oscillation(void)
{
	static const unsigned int holds[] = { 100, 200, 5000 };
	struct bc250_dpm_tune t;
	unsigned int up, target, down, demand, h, settled, admitted = 0, seen_cycle = 0;

	/* Every admitted tune on a grid, three holds, every constant demand: settles, no cycle, and where the load fits. */
	for (up = 150; up <= 1000; up += 50)
		for (down = 100; down < up; down += 50)
			for (target = down + 10u; target < up; target += 50) {
				t = tune(up, target, down, 200, L(0));
				if (bc250_dpm_tune_check(&t, L(10)) != BC250_DPM_TUNE_OK) continue;
				admitted++;
				for (h = 0; h < sizeof(holds) / sizeof(holds[0]); h++) {
					t.down_hold_ms = holds[h];
					for (demand = 100; demand <= 2400; demand += 50) {
						unsigned int mhz, busy;
						CHECK(sweep_changes(&t, BC250_DPM_TOP_LEVEL, demand, &settled) == 0);
						mhz = bc250_dpm_level_mhz(settled);
						busy = demand >= mhz ? 1000u : demand * 1000u / mhz;
						if (settled < BC250_DPM_TOP_LEVEL) CHECK(busy < t.up_permille);
						if (settled > L(0)) CHECK(busy + 2u >= t.down_permille);
					}
				}
			}
	CHECK(admitted > 40u);

	/* The lab plan's tune, densely. */
	t = tune(750, 650, 500, 200, L(0));
	for (demand = 100; demand <= 2400; demand += 10) CHECK(sweep_changes(&t, BC250_DPM_TOP_LEVEL, demand, &settled) == 0);

	/* Negative control: tunes that keep invariant 1 but break invariant 2 do cycle. The check refuses them. */
	t = tune(900, 856, 855, 200, L(0));
	CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_RAISE);
	for (demand = 890; demand <= 960; demand += 5) if (sweep_changes(&t, BC250_DPM_TOP_LEVEL, demand, &settled)) seen_cycle++;
	CHECK(seen_cycle > 0);
	seen_cycle = 0;
	t = tune(300, 285, 284, 100, L(0));
	CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_RAISE);
	for (demand = 290; demand <= 360; demand += 5) if (sweep_changes(&t, BC250_DPM_TOP_LEVEL, demand, &settled)) seen_cycle++;
	CHECK(seen_cycle > 0);
}

/* The runtime floor: lifts the load's want, never the limits. */
static void test_floor(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_tune t;
	struct bc250_dpm_input in;
	unsigned int i, level;

	/* Floor 2000 at idle: the first tick goes there, want stays the load's (the floor). */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	t = tune(900, 800, 650, 200, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	CHECK(run(&g, 0, 60, 25) == BC250_DPM_TOP_LEVEL);
	CHECK(g.want == L(0) && g.throttle == BC250_DPM_THROTTLE_NONE && g.floor_ticks == 1 && g.raises == 1);
	for (i = 0; i < 400; i++) CHECK(run(&g, 0, 60, 25) == BC250_DPM_TOP_LEVEL);
	CHECK(g.lowers == 0 && g.floor_ticks > 1);
	/* Full load at the floor: nothing to raise, nothing lifted. */
	i = g.floor_ticks;
	CHECK(run(&g, 1000, 60, 25) == BC250_DPM_TOP_LEVEL && g.floor_ticks == i);

	/* Thermal soft beats the floor: one step at 87 C, another every HOT_STEP_MS, back only below 82 C. */
	CHECK(run_mc(&g, 0, 87000, 25) == BC250_DPM_TOP_LEVEL - 1u && g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT);
	for (i = 1; i < BC250_DPM_HOT_STEP_MS / 25u; i++) CHECK(run(&g, 0, 88, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(run(&g, 0, 88, 25) == BC250_DPM_TOP_LEVEL - 2u);
	for (i = 0; i < 100; i++) CHECK(run_mc(&g, 0, 82000, 25) == BC250_DPM_TOP_LEVEL - 2u);
	for (i = 0; i < 4 * BC250_DPM_RELEASE_STEP_MS / 25u; i++) level = run(&g, 0, 70, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL && g.throttle == BC250_DPM_THROTTLE_NONE);
	/* Critical: the thermal floor at once, whatever the runtime floor. */
	CHECK(run(&g, 0, 90, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL && g.throttle == BC250_DPM_THROTTLE_THERMAL_HARD);
	for (i = 0; i < 30 * BC250_DPM_RELEASE_STEP_MS / 25u; i++) level = run(&g, 0, 70, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL);
	/* No sensor: the lab floor, not the thermal floor (nothing is known about the temperature). */
	in = tick(0, 60, 25); in.temperature_valid = 0;
	level = bc250_dpm_step(&g, &in); commit_ok(&g, level);
	CHECK(level == L(0) && g.throttle == BC250_DPM_THROTTLE_SENSOR);
	for (i = 0; i < 30 * BC250_DPM_RELEASE_STEP_MS / 25u; i++) level = run(&g, 0, 70, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL);
	/* SetStablePowerState pins the table's floor over the runtime floor. */
	g.stable = 1;
	CHECK(run(&g, 0, 60, 25) == L(0) && g.throttle == BC250_DPM_THROTTLE_STABLE);
	g.stable = 0;
	CHECK(run(&g, 0, 60, 25) == BC250_DPM_TOP_LEVEL);

	/* Floor off: from 2000 at idle one step per hold, as before 0.7.185 (the hold counted from here). */
	t.floor_level = L(0);
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	g.down_ms = 0;
	for (i = 0; i < 7; i++) CHECK(run(&g, 0, 60, 25) == BC250_DPM_TOP_LEVEL);
	CHECK(run(&g, 0, 60, 25) == BC250_DPM_TOP_LEVEL - 1u);
	for (i = 0; i < 800 && level > L(0); i++) level = run(&g, 0, 60, 25);
	CHECK(level == L(0));

	/* A floor in the middle: the load still raises above it, lowerings stop at it. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	t = tune(900, 800, 650, 200, L(10));
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	CHECK(run(&g, 0, 60, 25) == L(10));
	CHECK(run(&g, 1000, 60, 25) == L(18));     /* 1500 x 1000 / 800 = 1875 -> 1900 (L(18)) */
	for (i = 0; i < 400; i++) level = run(&g, 0, 60, 25);
	CHECK(level == L(10) && g.want <= L(10));

	/* The max setting: a floor above it is refused; one written past the check is clamped, never above the ceiling. */
	init_old(&g, L(6));
	t = tune(900, 800, 650, 200, L(10));
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_FLOOR && g.tune.floor_level == L(0));
	t.floor_level = L(6);
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	CHECK(run(&g, 0, 60, 25) == L(6) && g.throttle == BC250_DPM_THROTTLE_NONE);
	CHECK(run(&g, 1000, 60, 25) == L(6) && g.throttle == BC250_DPM_THROTTLE_MAX_SETTING);
	g.tune.floor_level = L(10);
	/* The limit alone would also hold it at 6, but name MAX_SETTING; the clamp keeps the floor a floor. */
	for (i = 0; i < 50; i++) CHECK(run(&g, 0, 60, 25) == L(6) && g.throttle == BC250_DPM_THROTTLE_NONE);
	/* Thermal soft with the floor at the ceiling: below both. */
	CHECK(run(&g, 0, 87, 25) == L(5) && g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT);

	/* Tuned thresholds act: up 750 raises where 900 would not; down 500 holds where 650 would lower. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run(&g, 800, 60, 25) == L(0));
	t = tune(750, 650, 500, 200, L(0));
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	CHECK(run(&g, 800, 60, 25) == L(5));      /* 1000 x 800 / 650 = 1230 -> 1250 (L(5)) */
	for (i = 0; i < 100; i++) CHECK(run(&g, 600, 60, 25) == L(5));
	t = tune(900, 800, 650, 200, L(0));
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	for (i = 0; i < 100; i++) level = run(&g, 600, 60, 25);
	CHECK(level < L(5));
}

/* ---- the warm zone (0.7.200; at 87 C from 0.7.204) ------------------------------------------------ */

/* After session 344 (1500 MHz held while Tctl rose 83.5 -> 85.3 C) 0.7.200 refused every raise from 85 C up to 87 C.
 * 0.7.204 moves the zone to 87 C: from 87 C up no raise, the
 * hot cap lowers one level per hot step. Below 87 C a raise goes, one level per ramp interval (0.7.203). */
static void test_warm(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_tune t;
	struct bc250_dpm_input in;
	unsigned int i, level;

	/* Full load at 1500 MHz at 85.0 C and 86.999 C: the raise goes, one level (the ramp), no warm hold, no hot entry. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(10);
	CHECK(run_mc(&g, 1000, 85000, 25) == L(11) && g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP && g.warm_holds == 0);
	CHECK(g.want == L(18) && g.raises == 1);		/* want stays the load's own answer (1500/0.8=1875 -> 1900) */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(10);
	CHECK(run_mc(&g, 1000, 86999, 25) == L(11) && g.warm_holds == 0 && g.thermal_events == 0);
	/* Held at 86 C, the clock climbs one 50 MHz level per ramp interval (1.91 s at 86 C) up to the top, no thermal event. */
	for (i = 0; i < 20000u / 25u; i++) level = run_mc(&g, 1000, 86000, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL && g.warm_holds == 0 && g.thermal_events == 0 && g.raises == 10);

	/* 87 C is HOT: one step down at once, as before; the warm rule counts nothing, the cap holds the level. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	CHECK(run_mc(&g, 1000, 87000, 25) == BC250_DPM_TOP_LEVEL - 1u && g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT);
	CHECK(g.thermal_events == 1 && g.thermal_cap == BC250_DPM_TOP_LEVEL - 1u && g.warm_holds == 0);
	/* Still at 87 C or more: one more level per hot step, never a raise. */
	for (i = 1; i < BC250_DPM_HOT_STEP_MS / 25u; i++) CHECK(run_mc(&g, 1000, 87000, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(run_mc(&g, 1000, 88000, 25) == BC250_DPM_TOP_LEVEL - 2u);
	for (i = 0; i < 2000u / 25u; i++) level = run_mc(&g, 1000, 87500, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL - 10u && g.raises == 0 && g.warm_holds == 0);
	/* Back under 87 C, above 82 C: the cap holds (no release above 82 C), and so does the clock. */
	for (i = 0; i < 100; i++) CHECK(run_mc(&g, 1000, 86000, 25) == BC250_DPM_TOP_LEVEL - 10u);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT && g.thermal_cap == BC250_DPM_TOP_LEVEL - 10u);
	/* The release below 82 C is unchanged: one level per RELEASE_STEP_MS; the clock follows at the ramp's pace. */
	for (i = 1; i < BC250_DPM_RELEASE_STEP_MS / 25u; i++) CHECK(run_mc(&g, 1000, 81999, 25) == BC250_DPM_TOP_LEVEL - 10u);
	CHECK(run_mc(&g, 1000, 81999, 25) == BC250_DPM_TOP_LEVEL - 9u && g.thermal_cap == BC250_DPM_TOP_LEVEL - 9u);

	/* The backstop: the load lowered the clock under the hot cap inside a hot episode, then asks again at 87.5 C. The cap
	 * would allow it; the warm rule holds the level (before 0.7.204 the step asked for it and the clock gate refused it,
	 * "refused by the clock gate" in the driver log). */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	CHECK(run_mc(&g, 1000, 87000, 25) == BC250_DPM_TOP_LEVEL - 1u && g.thermal_cap == BC250_DPM_TOP_LEVEL - 1u);
	g.avg_permille = 0;
	for (i = 1; i < BC250_DPM_DOWN_HOLD_MS / 25u; i++) CHECK(run_mc(&g, 0, 87500, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(run_mc(&g, 0, 87500, 25) == BC250_DPM_TOP_LEVEL - 2u && g.thermal_cap == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(run_mc(&g, 1000, 87500, 25) == BC250_DPM_TOP_LEVEL - 2u && g.throttle == BC250_DPM_THROTTLE_THERMAL_WARM && g.warm_holds == 1);

	/* A lowering still happens at 85-86.999 C, after the same hold as at 60 C, one step at a time. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(8);
	for (i = 0; i < 7; i++) CHECK(run_mc(&g, 0, 85000, 25) == L(8));
	CHECK(run_mc(&g, 0, 86999, 25) == L(7) && g.lowers == 1 && g.warm_holds == 0);
	CHECK(g.throttle == BC250_DPM_THROTTLE_NONE);

	/* The runtime floor is a raise too: one level at 86.5 C, none at 87 C (the hot cap). */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(3);
	t = tune(900, 800, 650, 200, L(10));
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	CHECK(run_mc(&g, 0, 86500, 25) == L(4) && g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP && g.warm_holds == 0);
	CHECK(run_mc(&g, 0, 87000, 25) == L(3) && g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT);
	CHECK(run_mc(&g, 0, 60000, 25) == L(3));	/* one tick under 82 C releases nothing */

	/* At the max setting there is nothing to refuse: the setting names the reason. */
	init_old(&g, L(6)); g.level = L(6);
	CHECK(run_mc(&g, 1000, 86000, 25) == L(6) && g.throttle == BC250_DPM_THROTTLE_MAX_SETTING && g.warm_holds == 0);

	/* SetStablePowerState and a missing sensor go to the floor, never a hold. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(5); g.stable = 1;
	CHECK(run_mc(&g, 1000, 87000, 25) == L(0) && g.throttle == BC250_DPM_THROTTLE_STABLE && g.warm_holds == 0);
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(5);
	in = tick(1000, 0, 25); in.temperature_mc = 87000; in.temperature_valid = 0;
	CHECK(bc250_dpm_step(&g, &in) == L(0) && g.throttle == BC250_DPM_THROTTLE_SENSOR && g.warm_holds == 0);
}

/* ---- the thermal timing (0.7.197, BD-055) ------------------------------------------------------- */

/* A governor at the top under full load with a thermal tune; the tune must be admitted. The soft zone of 0.7.213 is off
 * here: these cases are about the hot cap's timing and the soft release on their own, and a zone at 86 C would take the
 * cap down before either of them acted. */
static void init_thermal(struct bc250_dpm_governor *g, unsigned int hot_step, unsigned int soft_delta, unsigned int soft_step)
{
	struct bc250_dpm_tune t;
	init_old(g, BC250_DPM_TOP_LEVEL);
	bc250_dpm_tune_default(&t);
	bc250_dpm_tune_zone_off(&t);
	t.hot_step_ms = hot_step;
	t.soft_delta_mc = soft_delta;
	t.soft_step_ms = soft_step;
	CHECK(bc250_dpm_set_tune(g, &t) == BC250_DPM_TUNE_OK);
	g->level = BC250_DPM_TOP_LEVEL;
}

/* A temperature hovering at the limit: in and out of the hot band every other tick. Before 0.7.197 each entry stepped
 * at once (20 steps in a second here); now steps are at least a hot step apart, as under a steady 87 C. */
static void test_reentry(void)
{
	static const unsigned int steps[] = { 250, 500, 2000 };
	struct bc250_dpm_governor g;
	unsigned int s, i, level = 0, last_change = 0, changes, min_gap;

	for (s = 0; s < sizeof(steps) / sizeof(steps[0]); s++) {
		init_thermal(&g, steps[s], 0, BC250_DPM_SOFT_STEP_MS);
		changes = 0; min_gap = ~0u; last_change = 0;
		for (i = 1; i <= 8000u / 25u; i++) {
			unsigned int before = g.thermal_cap;
			level = run_mc(&g, 1000, (i & 1u) ? 87000 : 86900, 25);
			if (g.thermal_cap != before) {
				CHECK(g.thermal_cap + 1u == before);
				if (changes && i * 25u - last_change < min_gap) min_gap = i * 25u - last_change;
				last_change = i * 25u;
				changes++;
			}
		}
		/* The first entry (t = 0) steps at once, no change since the start; then one per hot step until the last
		 * tick (t = 7975 ms), bounded by the floor ten levels down. */
		/* ... bounded by the thermal floor, which is TOP_LEVEL - THERMAL_FLOOR_LEVEL levels down: twelve
		 * since 0.7.205 (ten up to 0.7.204). Up to 0.7.205 that was BC250_DPM_TOP_LEVEL itself, because the
		 * thermal floor was index 0; since 0.7.207 the table has three idle-only levels under it. */
		{
			unsigned int span = BC250_DPM_TOP_LEVEL - BC250_DPM_THERMAL_FLOOR_LEVEL;
			CHECK(changes == (7975u / steps[s] + 1u < span ? 7975u / steps[s] + 1u : span));
		}
		CHECK(min_gap >= steps[s]);
		CHECK(level == g.thermal_cap && g.thermal_events == 8000u / 25u / 2u);
	}

	/* A steady 87 C: the same spacing, from the entry. */
	init_thermal(&g, 2000, 0, BC250_DPM_SOFT_STEP_MS);
	CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 1u);
	for (i = 1; i < 2000u / 25u; i++) CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 2u);

	/* A re-entry after a short cool spell inside the hot step: the cap is clamped to the running clock (nothing
	 * lowered, no raise), and the step follows a hot step after the last change, not after the entry. */
	init_thermal(&g, 2000, 0, BC250_DPM_SOFT_STEP_MS);
	CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 1u);                              /* t = 0: step */
	for (i = 0; i < 1000u / 25u; i++) CHECK(run(&g, 1000, 85, 25) == BC250_DPM_TOP_LEVEL - 1u);   /* out for 1 s */
	CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 1u && g.thermal_cap == BC250_DPM_TOP_LEVEL - 1u && g.thermal_events == 2);
	for (i = 1; i < 1000u / 25u - 1u; i++) CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 2u);                              /* 2 s after the first step */

	/* The clamp to the running clock: a load below the cap is not raised past the clock it ran at on entry. */
	init_thermal(&g, 2000, 0, BC250_DPM_SOFT_STEP_MS);
	g.level = L(6); g.cap_ms = 100;                                    /* a raise 100 ms ago */
	CHECK(run(&g, 1000, 87, 25) == L(6) && g.thermal_cap == L(6));       /* full load asks more; the clamp holds 6 */
}

static void test_soft_release(void)
{
	struct bc250_dpm_governor g;
	unsigned int i, level;

	/* Off by default: anywhere in 82..86.999 the cap holds, as before. */
	init_thermal(&g, 500, 0, 3000);
	CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 1u);
	for (i = 0; i < 60000u / 25u; i++) CHECK(run_mc(&g, 1000, 82500, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(g.soft_releases == 0);

	/* Delta 1.5 C (85.5 C), step 3 s: held below for a whole step without a break, one level. */
	init_thermal(&g, 500, 1500, 3000);
	CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 1u);
	for (i = 1; i < 3000u / 25u; i++) CHECK(run_mc(&g, 1000, 85499, 25) == BC250_DPM_TOP_LEVEL - 1u);
	/* 85.499 C is under the warm zone (87 C from 0.7.204; 85 C before, where only the cap rose): the clock follows the
	 * cap at once, one level, the first raise since the start. */
	CHECK(run_mc(&g, 1000, 85499, 25) == BC250_DPM_TOP_LEVEL && g.soft_releases == 1 && g.thermal_cap == BC250_DPM_TOP_LEVEL);
	CHECK(g.throttle == BC250_DPM_THROTTLE_NONE && g.warm_holds == 0);
	/* At the threshold itself: no raise. */
	init_thermal(&g, 500, 1500, 3000);
	CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 1u);
	for (i = 0; i < 30000u / 25u; i++) CHECK(run_mc(&g, 1000, 85500, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(g.soft_releases == 0 && g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT);
	/* A break restarts the hold: one tick at 85.6 C just before the step. */
	init_thermal(&g, 500, 1500, 3000);
	CHECK(run(&g, 1000, 87, 25) == BC250_DPM_TOP_LEVEL - 1u);
	for (i = 1; i < 3000u / 25u; i++) CHECK(run(&g, 1000, 85, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(run_mc(&g, 1000, 85600, 25) == BC250_DPM_TOP_LEVEL - 1u);
	for (i = 1; i < 3000u / 25u; i++) CHECK(run(&g, 1000, 85, 25) == BC250_DPM_TOP_LEVEL - 1u);
	CHECK(run(&g, 1000, 85, 25) == BC250_DPM_TOP_LEVEL && g.soft_releases == 1 && g.thermal_cap == BC250_DPM_TOP_LEVEL);
	/* A hot tick restarts it too, and it steps (cap_ms is past the hot step). */
	init_thermal(&g, 500, 1500, 3000);
	g.thermal_cap = L(8); g.level = L(8);
	for (i = 1; i < 3000u / 25u; i++) CHECK(run(&g, 1000, 85, 25) == L(8));
	CHECK(run(&g, 1000, 87, 25) == L(7) && g.soft_releases == 0);
	for (i = 1; i < 3000u / 25u; i++) CHECK(run(&g, 1000, 85, 25) == L(7));
	CHECK(run(&g, 1000, 85, 25) == L(8) && g.soft_releases == 1 && g.thermal_cap == L(8));
	/* The soft path climbs one level per step, all the way up; below 82 C the fast path (RELEASE_STEP_MS) takes over.
	 * On the 50 MHz grid the ramp interval at 84 C is 1.735 s (< 3 s soft step) and at 81 C is 1.47 s (> 500 ms release). */
	init_thermal(&g, 500, 1500, 3000);
	g.thermal_cap = BC250_DPM_TOP_LEVEL - 6u; g.level = BC250_DPM_TOP_LEVEL - 6u;
	for (i = 0; i < 6u * 3000u / 25u; i++) level = run(&g, 1000, 84, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL && g.thermal_cap == BC250_DPM_TOP_LEVEL && g.soft_releases == 6);
	g.thermal_cap = BC250_DPM_TOP_LEVEL - 6u; g.level = BC250_DPM_TOP_LEVEL - 6u; g.soft_ms = 0;
	for (i = 0; i < 6u * BC250_DPM_RELEASE_STEP_MS / 25u; i++) level = run(&g, 1000, 81, 25);
	CHECK(g.thermal_cap == BC250_DPM_TOP_LEVEL && level < BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 12000u / 25u; i++) level = run(&g, 1000, 81, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL && g.soft_releases == 6);
	/* The widest delta (82.5 C) and the narrowest (86.5 C). Both thresholds lie under the warm zone (87 C, 0.7.204): the
	 * clock follows the raised cap. */
	init_thermal(&g, 500, 4500, 2000);
	g.thermal_cap = L(8); g.level = L(8);
	for (i = 0; i < 2000u / 25u; i++) level = run_mc(&g, 1000, 82499, 25);
	CHECK(level == L(9));
	init_thermal(&g, 500, 500, 2000);
	g.thermal_cap = L(8); g.level = L(8);
	for (i = 0; i < 2000u / 25u; i++) level = run_mc(&g, 1000, 86499, 25);
	CHECK(level == L(9) && g.thermal_cap == L(9) && g.soft_releases == 1 && g.warm_holds == 0);
	/* Critical goes to the thermal floor (800 MHz = L(-4)); the soft release brings it back, a level per step, never
	 * past the setting (L(6) = 1300 MHz -> ten 50 MHz levels). */
	init_old(&g, L(6));
	{
		struct bc250_dpm_tune t;
		bc250_dpm_tune_default(&t); bc250_dpm_tune_zone_off(&t); t.soft_delta_mc = 1500;
		CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	}
	CHECK(run(&g, 1000, 90, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	for (i = 0; i < 20u * 3000u / 25u; i++) level = run(&g, 1000, 85, 25);
	CHECK(level == L(6) && g.thermal_cap == L(6) && g.soft_releases == 10 && g.raises == 10 && g.warm_holds == 0);
	/* A missing sensor resets the hold as critical does. */
	init_thermal(&g, 500, 1500, 3000);
	g.thermal_cap = L(8); g.level = L(8);
	for (i = 1; i < 3000u / 25u; i++) run(&g, 1000, 85, 25);
	{
		struct bc250_dpm_input in = tick(1000, 60, 25);
		in.temperature_valid = 0;
		level = bc250_dpm_step(&g, &in); commit_ok(&g, level);
	}
	CHECK(level == L(0) && g.soft_ms == 0 && g.soft_releases == 0);
}

/* A synthetic plant: the hot spot is a fast node (3 s, 20 C of the full-power rise) over a heat sink (60 s, 29.5 C)
 * at 40 C, the power is f x V^2 of the level times a scene factor, and the sensor carries +-0.4 C of noise. Its
 * constants are not the lab's: they put 2000 MHz above the limit (89.5 C) and 1900 MHz under it (85.5 C) at the base
 * scene, with a heavier scene (+12 % power, 20 s of every 60 s) that needs 1800 MHz (86.8 C), so that a scene change
 * pushes the hot spot past 87 C and leaves it in the 82..87 band afterwards (the shape of sessions 318, 320 and 321).
 * Returns the mean clock over minutes 2-10, the peak reading and the change counts. */
struct plant_result { unsigned int mean_mhz, peak_mc, changes, soft_releases, thermal_events, cap_changes, min_cap_gap_ms; };

static struct plant_result plant_run(unsigned int hot_step, unsigned int soft_delta, unsigned int soft_step)
{
	struct bc250_dpm_governor g;
	struct plant_result r;
	double sink = 40.0, die = 40.0;
	unsigned long long mhz_sum = 0;
	unsigned int i, n = 0, seed = 12345u, last, cap_change_ms = 0;
	const unsigned int ticks = 600000u / 25u;

	memset(&r, 0, sizeof(r));
	init_thermal(&g, hot_step, soft_delta, soft_step);
	last = g.level;
	r.min_cap_gap_ms = ~0u;
	for (i = 0; i < ticks; i++) {
		unsigned int cap_before = g.thermal_cap;
		double v = bc250_dpm_level_mv(g.level) / 1000.0;
		double p = bc250_dpm_level_mhz(g.level) / 2000.0 * v * v * ((i * 25u) % 60000u < 20000u ? 1.12 : 1.0);
		int sensor;
		seed = seed * 1103515245u + 12345u;
		sink += (40.0 + 29.5 * p - sink) * 0.025 / 60.0;
		die += (sink + 20.0 * p - die) * 0.025 / 3.0;
		sensor = (int)(die * 1000.0) + (int)((seed >> 16) % 801u) - 400;
		run_mc(&g, 1000, sensor, 25);
		if (g.level != last) { r.changes++; last = g.level; }
		if (g.thermal_cap != cap_before) {
			if (r.cap_changes && i * 25u - cap_change_ms < r.min_cap_gap_ms) r.min_cap_gap_ms = i * 25u - cap_change_ms;
			cap_change_ms = i * 25u;
			r.cap_changes++;
		}
		if (sensor > (int)r.peak_mc) r.peak_mc = (unsigned int)sensor;
		if (i >= 120000u / 25u) { mhz_sum += bc250_dpm_level_mhz(g.level); n++; }
	}
	r.mean_mhz = (unsigned int)(mhz_sum / n);
	r.soft_releases = g.soft_releases;
	r.thermal_events = g.thermal_events;
	return r;
}

static void plant_print(const char *name, const struct plant_result *r)
{
	printf("plant %-26s mean %u MHz, peak %u mC, %u level changes, %u cap changes (min gap %u ms), %u hot entries, "
	       "%u soft raises\n", name, r->mean_mhz, r->peak_mc, r->changes, r->cap_changes,
	       r->cap_changes > 1u ? r->min_cap_gap_ms : 0u, r->thermal_events, r->soft_releases);
}

static void test_plant(void)
{
	struct plant_result legacy = plant_run(500, 0, 3000), slow = plant_run(2000, 0, 3000),
			    soft = plant_run(500, 1500, 3000), both = plant_run(2000, 1500, 3000);
	plant_print("hot 500, soft off:", &legacy);
	plant_print("hot 2000, soft off:", &slow);
	plant_print("hot 500, soft 1.5 C/3 s:", &soft);
	plant_print("hot 2000, soft 1.5 C/3 s:", &both);
	/* The legacy rule latches: no soft raise, so the clock the first scene change left stays. */
	CHECK(legacy.soft_releases == 0 && legacy.mean_mhz <= 1820u);
	/* The proposed rule recovers between heavy scenes, without critical, within a degree of the limit, and with
	 * cap changes at least two seconds apart (the direction's "at most one cap change per 2 s"). */
	CHECK(both.soft_releases > 0 && both.mean_mhz >= legacy.mean_mhz + 50u);
	CHECK(both.peak_mc < 88000u && legacy.peak_mc < 88000u);
	CHECK(both.min_cap_gap_ms >= 2000u);
	CHECK(both.changes <= 30u * 10u);
	/* The 2 s hot step is what spaces them: with the soft release on a 500 ms hot step the cap churns more. */
	CHECK(soft.min_cap_gap_ms < 2000u && both.cap_changes < soft.cap_changes);
	CHECK(slow.min_cap_gap_ms >= 2000u);
}

/* ---- the soft thermal zone (0.7.213, BD-087, GRAPH.md C56) --------------------------------------- */

/* The rules, one at a time, on the defaults of bc250_dpm_tune_default: the zone's threshold and step, the hold band
 * between the zone and the soft release, the release, the lead, and the two backstops that keep reading the raw
 * sensor. The plant below then runs the whole thing against session 436. */
static void test_zone(void)
{
	struct bc250_dpm_governor g;
	unsigned int i, level, first;
	int mc;

	/* The thresholds the defaults put in force: 86.0 C for the zone, 83.0 C for the cap's and the clock's up side. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_zone_mc(&g.tune) == BC250_DPM_HOT_MC - 1000 && bc250_dpm_zone_mc(&g.tune) == 86000);
	CHECK(bc250_dpm_warm_mc(&g.tune) == BC250_DPM_HOT_MC - 4000 && bc250_dpm_warm_mc(&g.tune) == 83000);

	/* A steady 85.999 C is under the zone, and a steady reading has no slope, so there is no lead either: nothing
	 * thermal happens at all, three degrees under the hot cap's own limit. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	for (i = 0; i < 400u; i++) CHECK(run_mc(&g, 1000, 85999, 25) == BC250_DPM_TOP_LEVEL);
	CHECK(g.thermal_cap == BC250_DPM_TOP_LEVEL && g.zone_steps == 0 && g.zone_ticks == 0);
	CHECK(g.zone_lead_mc == 0 && !g.hot && g.thermal_events == 0 && g.throttle == BC250_DPM_THROTTLE_NONE);

	/* 86.0 C: the cap comes down to the clock the GPU is running at in that tick (which lowers nothing yet), then one
	 * level per zone step. The governor is not hot: the hot cap has not been reached. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	CHECK(run_mc(&g, 1000, 86000, 25) == BC250_DPM_TOP_LEVEL && g.thermal_cap == BC250_DPM_TOP_LEVEL);
	CHECK(g.zone_ticks == 1 && g.zone_steps == 0 && !g.hot && g.thermal_events == 0);
	for (i = 2; i <= BC250_DPM_ZONE_STEP_MS / 25u; i++) CHECK(run_mc(&g, 1000, 86000, 25) == BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 86000, 25) == BC250_DPM_TOP_LEVEL - 1u && g.zone_steps == 1);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_ZONE && g.thermal_cap == BC250_DPM_TOP_LEVEL - 1u);
	/* Down to the thermal floor (800 MHz) and no further, one level per zone step, still without going hot. */
	for (i = 0; i < 30u * BC250_DPM_ZONE_STEP_MS / 25u; i++) level = run_mc(&g, 1000, 86000, 25);
	CHECK(level == BC250_DPM_THERMAL_FLOOR_LEVEL && g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(g.zone_steps == BC250_DPM_TOP_LEVEL - BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(!g.hot && g.thermal_events == 0 && g.throttle == BC250_DPM_THROTTLE_THERMAL_ZONE);

	/* The band between the two thresholds, 83.0 to 85.999 C: the cap holds. No step down (the zone is above it) and
	 * no raise (the soft release is below it), however long the die stays there. */
	for (i = 0; i < 10u * BC250_DPM_SOFT_STEP_MS / 25u; i++)
		CHECK(run_mc(&g, 1000, 85999, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	for (i = 0; i < 10u * BC250_DPM_SOFT_STEP_MS / 25u; i++)
		CHECK(run_mc(&g, 1000, 83000, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL && g.soft_releases == 0 && g.zone_steps ==
	      BC250_DPM_TOP_LEVEL - BC250_DPM_THERMAL_FLOOR_LEVEL);

	/* 82.999 C: the soft release, one level per soft step. The clock follows the cap at the ramp's pace. */
	for (i = 1; i < BC250_DPM_SOFT_STEP_MS / 25u; i++)
		CHECK(run_mc(&g, 1000, 82999, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(run_mc(&g, 1000, 82999, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL + 1u && g.soft_releases == 1);
	/* Below RELEASE_MC the cap rises per release step instead; under the ramp's knee the clock follows at once, and
	 * the cap goes back to the ceiling. */
	for (i = 0; i < 30u * BC250_DPM_RELEASE_STEP_MS / 25u; i++) level = run_mc(&g, 1000, 65000, 25);
	CHECK(level == BC250_DPM_TOP_LEVEL && g.thermal_cap == BC250_DPM_TOP_LEVEL);
	CHECK(g.throttle == BC250_DPM_THROTTLE_NONE);

	/* No raise of the clock from the soft-release threshold up (bc250_dpm_warm_mc): the clock's up side and the cap's
	 * are the same temperature, so a released cap is never followed into the zone. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = L(0);
	CHECK(run_mc(&g, 1000, 83000, 25) == L(0) && g.throttle == BC250_DPM_THROTTLE_THERMAL_WARM && g.warm_holds == 1);
	CHECK(run_mc(&g, 1000, 82999, 25) == L(1) && g.warm_holds == 1);

	/* The lead, which is where the whole gain of the search sits (BC250_DPM_ZONE_LEAD_MS and the comment there).
	 * A whole slope window has to pass before there is a slope at all. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	mc = 60000;
	for (i = 0; i < (BC250_DPM_ZONE_SLOPE_SLOTS - 1u) * BC250_DPM_ZONE_SLOPE_SLOT_MS / 25u; i++, mc += 5) {
		run_mc(&g, 1000, mc, 25);
		CHECK(g.zone_lead_mc == 0 && g.thermal_cap == BC250_DPM_TOP_LEVEL);
	}
	/* Then it is the fitted rise of that window scaled to BC250_DPM_ZONE_LEAD_MS, and never more than
	 * BC250_DPM_ZONE_LEAD_MAX_MC. 5 mC a 25 ms tick is 0.2 C/s, which extrapolates to 0.2 x 15 = 3.0 C, so what this
	 * ramp reports is the cap (0.7.213 safety review, finding 4: the recorded sessions' own noise reached 7.8 C of
	 * lead on a die that was going nowhere, and no estimator over a 5 s window can tell the two apart). */
	for (i = 0; i < 400u; i++, mc += 5) run_mc(&g, 1000, mc, 25);
	CHECK(g.zone_lead_mc == BC250_DPM_ZONE_LEAD_MAX_MC && g.zone_lead_ok);

	/* So on that ramp the zone acts while the sensor still reads two degrees under its threshold, and the cap is what
	 * makes that bound provable: the zone can never engage below zone_mc minus the cap, a raw 84.0 C by default. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	mc = 80000;
	first = 0;
	for (i = 0; i < 1000u; i++, mc += 5) {
		run_mc(&g, 1000, mc, 25);
		if (!first && g.zone_ticks) first = (unsigned int)mc;
	}
	CHECK(first >= 83950u && first <= 84100u);
	CHECK(first >= (unsigned int)(BC250_DPM_HOT_MC - (int)BC250_DPM_ZONE_DELTA_MC - BC250_DPM_ZONE_LEAD_MAX_MC));
	CHECK(!g.hot && g.thermal_events == 0 && g.zone_steps > 0 && g.thermal_cap < BC250_DPM_TOP_LEVEL);

	/* The two backstops keep reading the raw sensor, so a lead can never invent a hot or a critical episode. A die
	 * rising 2.68 C/s would extrapolate to some 40 C of lead and reports the cap; at 86.8 C the governor is still only
	 * in the zone. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	mc = 60000;
	for (i = 0; i < 400u; i++, mc += 67) run_mc(&g, 1000, mc, 25);
	CHECK(mc - 67 == 86733 && g.zone_lead_mc == BC250_DPM_ZONE_LEAD_MAX_MC);
	CHECK(!g.hot && g.thermal_events == 0 && g.thermal_cap > BC250_DPM_THERMAL_FLOOR_LEVEL);
	/* 87.0 C on the sensor itself is the hot cap, as it always was. */
	CHECK(run_mc(&g, 1000, 87000, 25) <= g.thermal_cap && g.hot && g.thermal_events == 1);

	/* A falling die is read at its present temperature: no lead, so nothing the zone does depends on a guess about a
	 * die that is already on its way down. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	mc = 86500;
	for (i = 0; i < 400u; i++, mc -= 20) {
		run_mc(&g, 1000, mc, 25);
		CHECK(g.zone_lead_mc == 0);
	}

	/* A tick whose dt_ms had to be clamped empties the ring: the governor's own clock advanced by the clamp and not by
	 * the time that really passed, so every age in it is wrong (test_zone_stall has the case the review found). A tick
	 * that only brings no reading keeps the window and skips its slot (test_zone_sensor_gap). */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	mc = 60000;
	for (i = 0; i < 400u; i++, mc += 5) run_mc(&g, 1000, mc, 25);
	CHECK(g.zone_lead_mc == BC250_DPM_ZONE_LEAD_MAX_MC && g.slope_count == BC250_DPM_ZONE_SLOPE_SLOTS);
	{
		struct bc250_dpm_input in = tick(1000, 0, 25 + BC250_DPM_MAX_DT_MS);
		in.temperature_mc = mc;
		commit_ok(&g, bc250_dpm_step(&g, &in));
		CHECK(g.slope_count == 0);
	}
	for (i = 0; i < (BC250_DPM_ZONE_SLOPE_SLOTS - 1u) * BC250_DPM_ZONE_SLOPE_SLOT_MS / 25u; i++, mc += 5) {
		run_mc(&g, 1000, mc, 25);
		CHECK(g.zone_lead_mc == 0);
	}
	for (i = 0; i < 40u; i++, mc += 5) run_mc(&g, 1000, mc, 25);
	CHECK(g.zone_lead_mc == BC250_DPM_ZONE_LEAD_MAX_MC);

	/* The off switch (DpmThermalZone 0, bc250_dpm_tune_zone_off) is 0.7.212 exactly: a die climbing from 80 C to
	 * 86 C moves nothing at all, which is the behaviour BD-087 is about. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	mc = 80000;
	for (i = 0; i < 1200u; i++, mc += 5) run_mc(&g, 1000, mc, 25);
	CHECK(mc == 86000 && g.zone_ticks == 0 && g.zone_steps == 0 && g.zone_lead_mc == 0);
	CHECK(g.thermal_cap == BC250_DPM_TOP_LEVEL && g.soft_releases == 0 && g.thermal_events == 0);
}

/* The die model fitted to the recorded lab sessions (P:\BC-250\scratch\thermal-zone\model, fit.json "primary"):
 *
 *	dTj/dt = P - B (Tj - Tamb),   P = kdyn busy (f/1000) (mv/820)^2 + kf (f/1000) + dist
 *
 *	P += kcpu	while a game runs
 *
 * B = 0.0394934 (a 25.3 s time constant), kdyn = 0.37745, kf = 0.0240122, kcpu = 0.16834, Tamb pinned at 40 C, and
 * dist everything else unmeasured, 1.3256 tu at the median of the recorded game sessions. Power is in thermal units:
 * 1 tu raises the die 1 C/s with no heat leaving it, and the smart plug puts 1 tu at about 130 W at the wall. Replaying
 * each session's own clock reproduces its Tctl to 0.13-0.23 C rms. The model's steady points under a running game are
 * the whole problem in three numbers: 1500 MHz at 95 % busy settles at 95.8 C, 1000 MHz at 87.5 C, and 800 MHz - the
 * cap's own bottom - at 85.6 C. So the clock that holds this part is 800 MHz, and the only question is whether the die
 * passes 87 C on the way there.
 *
 * Session 436 is the case of BD-087: RotTR's benchmark at a 1500 MHz ceiling read 80.2 C at the start, 84.0 C at
 * 1200 MHz 32 s later and 88.8 C at 800 MHz 31 s after that, and the lab runner ended the game (Tctl >= 87 C held
 * 10 s). The governor was stepping the clock down the whole time; the die was one time constant behind it. Busy is
 * flat at 95 % whatever the clock, which is what the recorded sessions show (median busy 0.93-0.97 at every clock from
 * 800 to 1500 MHz): these games are GPU bound and render more frames at a higher clock instead of idling more.
 */
#define ZONE_PLANT_B		0.0394934
#define ZONE_PLANT_KDYN		0.37745
#define ZONE_PLANT_KF		0.0240122
#define ZONE_PLANT_KCPU		0.16834
#define ZONE_PLANT_DIST		1.3256		/* the median of the recorded game sessions */
/* The arm calibrated to 436's own outcome. The sessions' disturbance spreads from 1.173 tu (p10) to 1.443 (p90), and
 * 436 ran at the hot end of it: this value puts the steady point at the cap's own bottom, 800 MHz, at 86.4 C, which is
 * what the session showed - it was at 800 MHz and still over 87 C. It is the one arm on which the 0.7.212 rules meet the
 * lab runner's stop, so it is the one that reproduces the defect. */
#define ZONE_PLANT_DIST_436	1.3581
#define ZONE_PLANT_TAMB		40.0

struct zone_result {
	unsigned int peak_mc, hold87_ms, sec87_ms, mean_mhz, final_mhz, changes, zone_steps, hot_entries;
	int stop;			/* the lab runner's rule: 87 C held 10 s, or 89 C at once */
};

/* 436's shape under one set of rules: the governor at a 1500 MHz ceiling, 95 % busy, for three minutes of 25 ms ticks.
 * Two starts matter and they say different things.
 *   at_ceiling      the state 436 was in when the benchmark began: 80.2 C with the clock already at 1500 MHz, which is
 *                   where the 0.7.212 rules leave a part, because nothing under 87 C refuses a raise. The die holds
 *                   heat that has not arrived yet, so this arm asks what a governor can still save after the fact.
 *   from the floor  where a game really starts, and the only fair A/B: both sets of rules see the same die and raise
 *                   the clock under their own rules. */
#define ZONE_RULES_OLD		0	/* 0.7.212: the hot cap at 87 C alone */
#define ZONE_RULES_ZONE		1	/* 0.7.213 as shipped: the zone with its lead */
#define ZONE_RULES_NO_LEAD	2	/* the same thresholds with the lead off: a plain 86 C threshold */
#define ZONE_RULES_BD281	3	/* the release default with the BD-281 rules on (test_burst_regression) */

static struct zone_result zone_plant(int rules, int start_mc, int at_ceiling, double dist, unsigned int seconds)
{
	struct bc250_dpm_governor g;
	struct zone_result r;
	double die = start_mc / 1000.0;
	unsigned long long mhz_sum = 0;
	unsigned int i, last, hot_run_ms = 0;
	const unsigned int ticks = seconds * 1000u / 25u, ceiling = (unsigned int)bc250_dpm_level_of(1500);

	memset(&r, 0, sizeof(r));
	if (rules == ZONE_RULES_OLD) init_old(&g, ceiling);
	else bc250_dpm_init(&g, ceiling);
	if (rules == ZONE_RULES_BD281)
		CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC,
					     BC250_DPM_HIGH_ZONE_MHZ) == BC250_DPM_BURST_OK);
	if (rules == ZONE_RULES_NO_LEAD) {
		struct bc250_dpm_tune t = g.tune;
		t.zone_lead_ms = 0;
		CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	}
	if (at_ceiling) g.level = ceiling;	/* 436's own state: the 0.7.212 rules had already raised the clock this far */
	last = g.level;
	for (i = 0; i < ticks; i++) {
		unsigned int mhz = bc250_dpm_level_mhz(g.level);
		double v = bc250_dpm_level_mv(g.level) / 820.0;
		double p = ZONE_PLANT_KDYN * 0.95 * (mhz / 1000.0) * v * v + ZONE_PLANT_KF * (mhz / 1000.0) +
			   ZONE_PLANT_KCPU + dist;
		int sensor;
		die += (p - ZONE_PLANT_B * (die - ZONE_PLANT_TAMB)) * 0.025;
		sensor = (int)(die * 1000.0);
		if (sensor > (int)r.peak_mc) r.peak_mc = (unsigned int)sensor;
		if (sensor >= 87000) {
			r.sec87_ms += 25u;
			hot_run_ms += 25u;
			if (hot_run_ms > r.hold87_ms) r.hold87_ms = hot_run_ms;
		} else hot_run_ms = 0;
		if (sensor >= 89000 || hot_run_ms >= 10000u) r.stop = 1;
		run_mc(&g, 950, sensor, 25);
		if (g.level != last) { r.changes++; last = g.level; }
		mhz_sum += bc250_dpm_level_mhz(g.level);
	}
	r.mean_mhz = (unsigned int)(mhz_sum / ticks);
	r.final_mhz = bc250_dpm_level_mhz(g.level);
	r.zone_steps = g.zone_steps;
	r.hot_entries = g.thermal_events;
	return r;
}

static void zone_print(const char *name, const struct zone_result *r)
{
	printf("zone436 %-14s peak %u mC, %u ms >= 87 C (longest %u ms), runner %-4s mean %u MHz (final %u), "
	       "%u level changes, %u zone steps, %u hot entries\n", name, r->peak_mc, r->sec87_ms, r->hold87_ms,
	       r->stop ? "STOP" : "ok", r->mean_mhz, r->final_mhz, r->changes, r->zone_steps, r->hot_entries);
}

static void test_zone436(void)
{
	struct zone_result old = zone_plant(ZONE_RULES_OLD, 80200, 1, ZONE_PLANT_DIST_436, 180u);
	struct zone_result now = zone_plant(ZONE_RULES_ZONE, 80200, 1, ZONE_PLANT_DIST_436, 180u);
	struct zone_result cold_old = zone_plant(ZONE_RULES_OLD, 70000, 0, ZONE_PLANT_DIST_436, 180u);
	struct zone_result cold_now = zone_plant(ZONE_RULES_ZONE, 70000, 0, ZONE_PLANT_DIST_436, 180u);
	struct zone_result flat = zone_plant(ZONE_RULES_NO_LEAD, 70000, 0, ZONE_PLANT_DIST_436, 180u);
	struct zone_result med_old = zone_plant(ZONE_RULES_OLD, 70000, 0, ZONE_PLANT_DIST, 180u);
	struct zone_result med_now = zone_plant(ZONE_RULES_ZONE, 70000, 0, ZONE_PLANT_DIST, 180u);
	zone_print("436 state, 0.7.212", &old);
	zone_print("436 state, zone", &now);
	zone_print("from floor, 0.7.212", &cold_old);
	zone_print("from floor, zone", &cold_now);
	zone_print("from floor, lead off", &flat);
	zone_print("median, 0.7.212", &med_old);
	zone_print("median, zone", &med_now);

	/* What BD-087 reported: with the hot cap as the only rule the die goes past 87 C and the runner ends the game. It
	 * happens from either start, because the rule is the same in both - nothing under 87 C refuses a raise, so the clock
	 * is already at the ceiling by the time the die is anywhere near the limit. */
	CHECK(old.peak_mc >= 87000u && old.stop);
	CHECK(cold_old.peak_mc >= 87000u && cold_old.stop);
	/* With the zone, from the start a game really has: the cap comes down before the die arrives, so 87 C is never
	 * reached at all and the hot cap behind it never fires once. */
	CHECK(cold_now.peak_mc < 87000u && !cold_now.stop && cold_now.sec87_ms == 0u && cold_now.hold87_ms == 0u);
	CHECK(cold_now.zone_steps > 0 && cold_now.hot_entries == 0);
	/* From 436's own state the heat is already in the die and no governor can take it back out: the zone does not keep
	 * the reading under 87 C there. What it does is keep the excursion short enough that the runner does not end the
	 * game, which is the difference between a benchmark that finishes and one that does not. */
	CHECK(!now.stop && now.hold87_ms < 10000u && now.peak_mc < old.peak_mc && now.sec87_ms * 2u < old.sec87_ms);
	/* And it does not pay for it in clock: the cap stops where the die balances (800 MHz on this plant), which is where
	 * the hot cap ends up anyway after the overshoot that costs the game. */
	CHECK(now.mean_mhz >= 800u && now.final_mhz >= 800u && cold_now.mean_mhz >= 800u);
	CHECK(cold_now.mean_mhz * 10u >= cold_old.mean_mhz * 9u);
	/* At the sessions' median disturbance the 0.7.212 rules do not quite meet the stop rule, and they still park the die
	 * above 87 C for seconds at a time - the state the shipped governor was measured in on every sustained load. The zone
	 * keeps the same final clock and never reaches 87 C at all. */
	CHECK(med_old.sec87_ms >= 5000u && med_now.sec87_ms == 0u && med_now.peak_mc < 87000u);
	CHECK(med_now.final_mhz == med_old.final_mhz);
	/* It is the lead that does this and not the threshold, which is the one finding of the search worth carrying: the
	 * same thresholds with the lead off are a plain 86 C threshold, and a plain threshold on a die 25 s behind the clock
	 * still reaches 87 C. Over the 21 recorded sessions the same comparison was peak 86.71 C and no second at or above
	 * 87 C with the lead, against 87.58 C and 47.5 s without it. */
	CHECK(flat.peak_mc > cold_now.peak_mc && flat.sec87_ms > cold_now.sec87_ms);
}

/* ---- the soft zone after the safety review (0.7.213) --------------------------------------------- */

/* One tick with the GPU doing work: the zone's gate (zone_may_act) only acts while something is on the ring or the
 * engines, so every case that is about the zone under load has to say so. tick() leaves the ring empty, which is an
 * idle GPU. */
static unsigned int run_busy_mc(struct bc250_dpm_governor *g, unsigned int busy, int temp_mc, unsigned int dt)
{
	struct bc250_dpm_input in = tick(busy, 0, dt);
	unsigned int level;
	in.temperature_mc = temp_mc;
	in.ring_busy = 1;
	level = bc250_dpm_step(g, &in);
	CHECK(level <= g->max_level && level <= g->thermal_cap);
	CHECK(g->thermal_cap >= cap_bottom(g));
	CHECK(g->zone_lead_mc <= BC250_DPM_ZONE_LEAD_MAX_MC);
	commit_ok(g, level);
	return level;
}

/* A load lull inside the zone (0.7.213 safety review, finding 1). The GPU still has work outstanding, the die holds
 * 86.2 C, and the load's own answer falls to the lab floor because the frames stopped: a loading screen. The cap has to
 * follow the die at its own pace and never the load. The reviewed code wrote the clamp every tick, so cur took the cap
 * from 1500 to 1000 MHz in one tick and the next three seconds took it to 800, where it stayed for the rest of the
 * session - nothing between the soft-release threshold and the zone's own raises the cap again. */
static void test_zone_dip(void)
{
	struct bc250_dpm_governor g;
	unsigned int i, steps;

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(10);					/* 1500 MHz, a game start's ceiling on the lab */
	g.thermal_cap = L(10);
	for (i = 0; i < 40u; i++) CHECK(run_busy_mc(&g, 950, 85500, 25) == L(10));
	CHECK(g.zone_ticks == 0 && g.zone_steps == 0 && g.thermal_cap == L(10));

	/* Ten seconds of the lull. The load takes the clock to the lab floor within a second, the zone takes the cap down
	 * one level per zone step from the cap it had, and the two are independent. */
	for (i = 0; i < 400u; i++) run_busy_mc(&g, 10, 86200, 25);
	steps = 10000u / BC250_DPM_ZONE_STEP_MS;
	CHECK(g.zone_steps == steps && g.thermal_cap == L(10) - steps);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_ZONE && !g.hot && g.thermal_events == 0);
	/* The clamp of the entry is all cur ever gave the cap, and that clamp lowered nothing: the cap was at the clock. */
	CHECK(g.want == BC250_DPM_FLOOR_LEVEL && g.thermal_cap > BC250_DPM_THERMAL_FLOOR_LEVEL);

	/* Full load returns and the die, at the lower clock, settles at 84.0 C: the hold band. The cap holds there - no
	 * step down (the zone is above it) and no raise (the soft release is below it) - and the clock follows the cap. */
	for (i = 0; i < 2400u; i++) run_busy_mc(&g, 950, 84000, 25);
	CHECK(g.zone_steps == steps && g.thermal_cap == L(10) - steps && g.soft_releases == 0);
	/* And the episode is still open at 84.0 C, so a return to 86.2 C steps the cap instead of clamping it to the
	 * clock the lull left. */
	CHECK(g.zone == 1);
	for (i = 0; i < 60u; i++) run_busy_mc(&g, 950, 86200, 25);
	CHECK(g.zone_steps == steps + 1u && g.thermal_cap == L(10) - steps - 1u);
	/* Under the soft-release threshold the episode ends and the cap rises again, one level per soft step. */
	for (i = 0; i < 4u * BC250_DPM_SOFT_STEP_MS / 25u; i++) run_busy_mc(&g, 950, 82900, 25);
	CHECK(g.zone == 0 && g.soft_releases >= 3u && g.thermal_cap > L(10) - steps);
}

/* An idle GPU on a die the CPU is holding at 86.0 C (0.7.213 safety review, finding 2). The zone has nothing to take
 * out of it: the clock is at the idle point, a cap stepped down to 800 MHz lowers nothing, and the cap would then stay
 * there until the die fell under 83 C, so the first work of the next burst would run at 800 MHz. The reviewed code
 * pinned the cap at the thermal floor here, in a steady state, with no GPU load at all. */
static void test_zone_idle(void)
{
	struct bc250_dpm_governor g;
	unsigned int i;

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_config(&g, 500, 3000, 2) == BC250_DPM_IDLE_OK);
	g.level = L(5);
	g.thermal_cap = L(5);
	for (i = 0; i < 4000u; i++) run_mc(&g, 0, 86000, 25);		/* 100 s, the ring empty, 0 permille busy */
	/* Not one step, and not one in the first three seconds either: the quiet timer starts saturated, so a governor
	 * that has seen no work has no window at all (test_zone_quiet_gate has that case on its own). */
	CHECK(g.idle == 1 && g.zone_steps == 0 && g.zone_ticks == 0 && g.thermal_cap == L(5));
	CHECK(g.thermal_cap > BC250_DPM_THERMAL_FLOOR_LEVEL && g.zone_idle_holds > 3000u);
	CHECK(bc250_dpm_level_mhz(g.level) == 500u && g.throttle == BC250_DPM_THROTTLE_IDLE);
	/* Work comes back while the die is still at 86 C. The clock leaves the idle point for the lab floor and no raise
	 * above it is admitted anyway, which is why refusing to act above cost nothing. At 750 ms zone step, 1 s of work
	 * at 86 C takes one zone step off the cap (1000 -> 950 MHz). */
	for (i = 0; i < 20u; i++) run_busy_mc(&g, 1000, 86000, 25);
	CHECK(g.level == BC250_DPM_FLOOR_LEVEL && g.thermal_cap >= L(0));

	/* The same with the idle state off for this start (DpmIdleMHz 0): the gate is the quiet window itself, not the
	 * state, so a start that never configured the idle point is covered too. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(5);
	g.thermal_cap = L(5);
	for (i = 0; i < 4000u; i++) run_mc(&g, 0, 86000, 25);
	CHECK(g.idle == 0 && g.zone_steps == 0 && g.zone_ticks == 0 && g.thermal_cap == L(5));
	CHECK(g.thermal_cap > BC250_DPM_THERMAL_FLOOR_LEVEL);
}

/* The same idle GPU on a die the CPU is warming at 0.5 C/s, the shape the recorded sessions show while a game loads.
 * The lead is real here, so the reviewed code entered the zone early, collapsed the cap to 800 MHz and reported a
 * throttle at a raw reading in the seventies. */
static void test_zone_idle_rise(void)
{
	struct bc250_dpm_governor g;
	unsigned int i;
	int mc = 60000;

	/* The ceiling of a game start on the lab, so that the cool half of the ramp has no cap to raise: what this case
	 * watches is the cap coming down, and the release rule's way up is test_zone's business. */
	bc250_dpm_init(&g, L(5));
	(void)bc250_dpm_idle_config(&g, 500, 3000, 2);
	g.level = L(5);
	g.thermal_cap = L(5);
	for (i = 0; i < 2000u; i++, mc += 13) {				/* 50 s, 60.0 to 86.0 C */
		run_mc(&g, 0, mc, 25);
		CHECK(g.thermal_cap > BC250_DPM_THERMAL_FLOOR_LEVEL);
	}
	CHECK(g.idle == 1 && bc250_dpm_level_mhz(g.level) == 500u);
	CHECK(g.zone_steps == 0 && g.thermal_cap == L(5));
	/* And the zone did meet its threshold on the way: 86.0 C with the lead at its cap is 84.0 C of sensor, so the
	 * last two degrees of the ramp are ticks the zone would have acted on. */
	CHECK(g.zone_idle_holds > 0u && g.zone_ticks == 0u);
}

/* The two edges of the zone's work gate: the governor's first ticks, and the far side of a tick whose dt_ms had to be
 * clamped (0.7.213 safety review, second round). A quiet timer counted from zero read "work just now" in both
 * places, so the zone acted on a GPU that nobody had given work to - the symptom of finding 2 by another path. On a die
 * the CPU holds at 86 C the start window took a level off the cap, and with the clock DpmResyncLevel reads from an idle
 * SMU (500 MHz, under the thermal floor) the entry clamp took the cap straight to 800 MHz and held it there through the
 * whole 83 to 86 C band. A 60 s stall with no work bought the same credit again. */
static void test_zone_quiet_gate(void)
{
	struct bc250_dpm_governor g;
	const unsigned int ceiling = (unsigned int)bc250_dpm_level_of(1500);
	unsigned int i, cap0;

	/* A hot die at the first tick this governor ever takes, with no work on either engine. */
	bc250_dpm_init(&g, ceiling);
	CHECK(bc250_dpm_idle_config(&g, 500, 3000, 2) == BC250_DPM_IDLE_OK);
	CHECK(g.zone_quiet_ms >= BC250_DPM_ZONE_QUIET_MS);	/* no tick yet, so no work yet */
	for (i = 0; i < 200u; i++) run_mc(&g, 0, 86000, 25);	/* 5 s at 86.0 C: twice the quiet window */
	CHECK(g.zone_ticks == 0 && g.zone_steps == 0 && g.thermal_cap == ceiling && g.zone_idle_holds > 0u);
	for (i = 0; i < 2400u; i++) run_mc(&g, 0, 84000, 25);	/* and a minute in the hold band changes nothing */
	CHECK(g.thermal_cap == ceiling);
	/* So the first burst of work runs at the lab floor, which is what the die at 86 C admits, and not under it. */
	for (i = 0; i < 40u; i++) run_busy_mc(&g, 1000, 84000, 25);
	CHECK(g.level == BC250_DPM_FLOOR_LEVEL && g.thermal_cap == ceiling && g.zone_quiet_ms == 0);

	/* The worst case of the same window: DpmResyncLevel read 500 MHz from the SMU, so cur is under the thermal floor
	 * and an entry clamp to the running clock would take the cap to the thermal floor in one tick. */
	bc250_dpm_init(&g, ceiling);
	CHECK(bc250_dpm_idle_config(&g, 500, 3000, 2) == BC250_DPM_IDLE_OK);
	g.level = 0u;						/* what DpmResyncLevel writes after reading 500 MHz */
	for (i = 0; i < 200u; i++) run_mc(&g, 0, 86000, 25);
	CHECK(g.zone_ticks == 0 && g.zone_steps == 0 && g.thermal_cap == ceiling);
	for (i = 0; i < 2400u; i++) run_mc(&g, 0, 84000, 25);
	for (i = 0; i < 40u; i++) run_busy_mc(&g, 1000, 84000, 25);
	CHECK(g.level == BC250_DPM_FLOOR_LEVEL && g.thermal_cap == ceiling);

	/* A stall of a minute in which the GPU had no work: the clamped tick counts as a whole quiet window, not as the
	 * clamp, so the far side of it is no window for the zone either. */
	bc250_dpm_init(&g, ceiling);
	g.level = ceiling;
	for (i = 0; i < 400u; i++) run_busy_mc(&g, 950, 70000, 25);
	CHECK(g.zone_quiet_ms == 0);
	cap0 = g.thermal_cap;
	{
		struct bc250_dpm_input in = tick(0, 0, 60000);	/* one clamped tick, 60 s, nothing on either engine */
		in.temperature_mc = 86000;
		commit_ok(&g, bc250_dpm_step(&g, &in));
	}
	CHECK(g.zone_quiet_ms >= BC250_DPM_ZONE_QUIET_MS && g.zone_ticks == 0);
	for (i = 0; i < 200u; i++) run_mc(&g, 0, 86000, 25);
	CHECK(g.zone_ticks == 0 && g.zone_steps == 0 && g.thermal_cap == cap0);

	/* Work in the stalled tick itself still says the GPU is busy: the gate is about work, not about the stall. */
	bc250_dpm_init(&g, ceiling);
	g.level = ceiling;
	for (i = 0; i < 400u; i++) run_busy_mc(&g, 950, 70000, 25);
	{
		struct bc250_dpm_input in = tick(1000, 0, 60000);
		in.temperature_mc = 86000;
		in.ring_busy = 1;
		commit_ok(&g, bc250_dpm_step(&g, &in));
	}
	CHECK(g.zone_quiet_ms == 0 && g.zone_ticks == 1u && g.zone == 1);
}

/* A tick whose dt_ms had to be clamped (0.7.213 safety review, finding 3). The governor's own clock advances by
 * BC250_DPM_MAX_DT_MS while the die moved on for 30 s, so every age in the ring is short and a slope taken from it is
 * several times the real one: the reviewed code reported a lead of 48 C and put a 78 C die in the zone. */
static void test_zone_stall(void)
{
	struct bc250_dpm_governor g;
	unsigned int i;
	int mc = 60000;

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = BC250_DPM_TOP_LEVEL;
	for (i = 0; i < 400u; i++, mc += 5) run_busy_mc(&g, 1000, mc, 25);	/* a full, honest window at 0.2 C/s */
	CHECK(g.zone_lead_mc == BC250_DPM_ZONE_LEAD_MAX_MC && g.slope_count == BC250_DPM_ZONE_SLOPE_SLOTS);
	{
		/* The stalled tick itself reads the window it has, which is the pre-stall slope and nothing to do with the
		 * 30 s: the fit takes the ring's own readings and times, never this tick's reading against a stale slot. */
		struct bc250_dpm_input in = tick(1000, 0, 30000);
		in.temperature_mc = 78000;
		in.ring_busy = 1;
		commit_ok(&g, bc250_dpm_step(&g, &in));
		CHECK(g.zone_lead_mc <= BC250_DPM_ZONE_LEAD_MAX_MC && g.zone_ticks == 0 && g.thermal_cap == BC250_DPM_TOP_LEVEL);
		CHECK(g.slope_count == 0 && !g.zone);			/* and the ring is empty afterwards */
	}
	/* No lead at all until a whole fresh window has been measured, so the stall cannot leave an inflated one behind. */
	for (i = 0; i < (BC250_DPM_ZONE_SLOPE_SLOTS - 1u) * BC250_DPM_ZONE_SLOPE_SLOT_MS / 25u; i++) {
		run_busy_mc(&g, 1000, 78000, 25);
		CHECK(g.zone_lead_mc == 0 && g.zone_ticks == 0 && g.thermal_cap == BC250_DPM_TOP_LEVEL);
	}
	CHECK(g.zone_lead_gaps > 0u);

	/* The same stall with the GPU quiet and the cap under the ceiling, which is where the review found it: a quiet,
	 * slowly warming machine, one 30 s stall, and a 78 C die must not be throttled by either rule. */
	bc250_dpm_init(&g, (unsigned int)bc250_dpm_level_of(1500));
	(void)bc250_dpm_idle_config(&g, 500, 3000, 2);
	g.level = (unsigned int)bc250_dpm_level_of(1500);
	g.thermal_cap = (unsigned int)bc250_dpm_level_of(1500);
	mc = 60000;
	for (i = 0; i < 600u; i++, mc += 5) run_mc(&g, 0, mc, 25);
	{
		struct bc250_dpm_input in = tick(0, 0, 30000);
		in.temperature_mc = 78000;
		commit_ok(&g, bc250_dpm_step(&g, &in));
	}
	for (i = 0; i < 400u; i++) run_mc(&g, 0, 78000, 25);
	CHECK(g.zone_ticks == 0 && g.zone_steps == 0 && g.thermal_cap == (unsigned int)bc250_dpm_level_of(1500));
}

/* The lead's deadband and its cap (0.7.213 safety review, finding 4), and the noise they exist for. */
static void test_zone_lead_bound(void)
{
	struct bc250_dpm_governor g;
	unsigned int i;
	int mc, dir = 1;

	/* A die rising at 2.68 C/s would extrapolate to some 40 C of lead. The cap holds it at 2.0 C, so the zone's
	 * threshold can never come down by more than that from a raw reading. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = BC250_DPM_TOP_LEVEL;
	mc = 60000;
	for (i = 0; i < 300u; i++, mc += 67) run_busy_mc(&g, 1000, mc, 25);
	CHECK(g.zone_lead_mc == BC250_DPM_ZONE_LEAD_MAX_MC && g.zone_lead_ok);

	/* A die rising under the deadband (0.04 C/s over the window) carries no lead at all: a trend that small is the
	 * sensor's own 0.1 C grid, not a die on its way to 87 C. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = BC250_DPM_TOP_LEVEL;
	mc = 80000;
	for (i = 0; i < 2000u; i++) {
		if (i % 50u == 0u) mc += 1;				/* 0.8 mC/s: far under the deadband */
		run_busy_mc(&g, 1000, mc, 25);
		CHECK(g.zone_lead_mc == 0);
	}
	CHECK(g.zone_lead_ok && g.zone_ticks == 0 && g.thermal_cap == BC250_DPM_TOP_LEVEL);

	/* A flat die whose reading jitters by the sensor's own grid, slot by slot: no lead, so no zone two degrees under
	 * the threshold. The two-point estimator the review measured reported up to 7.8 C here. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = BC250_DPM_TOP_LEVEL;
	for (i = 0; i < 4000u; i++) {
		if (i % 10u == 0u) dir = -dir;
		run_busy_mc(&g, 1000, 84000 + (dir > 0 ? 100 : -100), 25);
		CHECK(g.zone_lead_mc == 0);
	}
	CHECK(g.zone_ticks == 0 && g.zone_steps == 0 && g.thermal_cap == BC250_DPM_TOP_LEVEL);
}

/* A reading that fails now and then (0.7.213 safety review, finding 6). The reviewed code emptied the ring on every
 * failed SmuReadTemperature, so one failure disabled the lead for a whole 5 s window and a failure every 5 s disabled
 * it for good, with nothing in the log but a lead of 0 - which the header itself says means 47.5 s at or above 87 C. */
static void test_zone_sensor_gap(void)
{
	struct bc250_dpm_governor g;
	unsigned int i, gaps;
	int mc = 60000;

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = BC250_DPM_TOP_LEVEL;
	for (i = 0; i < 400u; i++, mc += 5) run_busy_mc(&g, 1000, mc, 25);
	CHECK(g.zone_lead_mc == BC250_DPM_ZONE_LEAD_MAX_MC && g.slope_count == BC250_DPM_ZONE_SLOPE_SLOTS);
	gaps = g.zone_lead_gaps;
	{
		/* One failed reading: the slot is skipped, the window stays, and the tick itself reads the raw sensor
		 * (which is the floor rule's own business, not the lead's). */
		struct bc250_dpm_input in = tick(1000, 0, 25);
		in.temperature_valid = 0;
		in.ring_busy = 1;
		commit_ok(&g, bc250_dpm_step(&g, &in));
		CHECK(g.slope_count == BC250_DPM_ZONE_SLOPE_SLOTS && g.throttle == BC250_DPM_THROTTLE_SENSOR);
	}
	mc += 5;
	run_busy_mc(&g, 1000, mc, 25);
	/* The failed tick itself counts as a gap - it had no reading, so it had no lead - and the next one has the window
	 * back, which is the whole difference from the reviewed code. */
	CHECK(g.zone_lead_mc == BC250_DPM_ZONE_LEAD_MAX_MC && g.zone_lead_ok && g.zone_lead_gaps == gaps + 1u);

	/* A reading that fails for longer than the ring may span: the lead reports unavailable instead of quietly
	 * extrapolating from readings nobody has refreshed, and the log can count those ticks. */
	for (i = 0; i < BC250_DPM_ZONE_SLOPE_MAX_SPAN_MS / 25u + 40u; i++) {
		struct bc250_dpm_input in = tick(1000, 0, 25);
		in.temperature_valid = 0;
		in.ring_busy = 1;
		commit_ok(&g, bc250_dpm_step(&g, &in));
	}
	mc += 5;
	run_busy_mc(&g, 1000, mc, 25);
	CHECK(!g.zone_lead_ok && g.zone_lead_mc == 0 && g.zone_lead_gaps > gaps + 1u);
	/* And a fresh window brings it back. */
	for (i = 0; i < 400u; i++, mc += 5) run_busy_mc(&g, 1000, mc, 25);
	CHECK(g.zone_lead_mc == BC250_DPM_ZONE_LEAD_MAX_MC && g.zone_lead_ok);
}

/* The 87 C backstop is never delayed by a zone step (0.7.213 safety review, finding 7). The zone used to reset cap_ms,
 * which is what the hot entry measures its own first step from, so a zone step 100 ms before the die crossed 87 C
 * deferred that step by a whole hot step. */
static void test_zone_backstop_timing(void)
{
	struct bc250_dpm_governor g;
	unsigned int i, cap_after_zone;

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = BC250_DPM_TOP_LEVEL;
	/* In the zone long enough for a step, with the step as recent as a tick. */
	for (i = 0; i < BC250_DPM_ZONE_STEP_MS / 25u + 1u; i++) run_busy_mc(&g, 1000, 86000, 25);
	CHECK(g.zone_steps == 1 && g.zone == 1);
	cap_after_zone = g.thermal_cap;
	CHECK(g.cap_ms >= BC250_DPM_HOT_STEP_MS);	/* the zone left the hot step's own timer alone */
	/* 87.0 C on the sensor: the hot entry steps at once, in the same tick, not a hot step later. */
	run_busy_mc(&g, 1000, 87000, 25);
	CHECK(g.hot && g.thermal_events == 1 && g.thermal_cap == cap_after_zone - 1u);
}

/* The recorded sessions themselves, replayed through the governor (0.7.213 safety review, finding 4). Each sample is
 * held for 40 ticks of 25 ms, which is how the driver sees a 1 s telemetry sample, so the ring carries the sensor's own
 * noise. Open loop: the clock is pinned, because what these cases check is where the zone engages and not where the
 * clock ends up - the closed loop is test_zone436 and the harness in scratch/thermal-zone/review-dpm.
 *
 * The requirement of the review: on the recorded readings the zone never engages below a raw 84.0 C. The reviewed code
 * engaged at 74.8 to 82.9 C on these same traces, on noise alone. */
static void zone_replay(const char *name, const short *deci, unsigned int n, unsigned int *ticks, int *lowest)
{
	struct bc250_dpm_governor g;
	const unsigned int ceiling = (unsigned int)bc250_dpm_level_of(1500);
	unsigned int i, j;

	*lowest = 1000000;
	bc250_dpm_init(&g, ceiling);
	g.level = ceiling;
	g.thermal_cap = ceiling;
	for (i = 0; i < n; i++) {
		int mc = deci[i] * 100;
		for (j = 0; j < 40u; j++) {
			struct bc250_dpm_input in = tick(950, 0, 25);
			unsigned int before = g.zone_ticks;
			in.temperature_mc = mc;
			in.ring_busy = 1;
			(void)bc250_dpm_step(&g, &in);
			commit_ok(&g, ceiling);		/* open loop: hold the clock at the ceiling */
			CHECK(g.zone_lead_mc <= BC250_DPM_ZONE_LEAD_MAX_MC);
			if (g.zone_ticks > before && mc < *lowest) *lowest = mc;
		}
	}
	*ticks = g.zone_ticks;
	printf("zone replay %-16s %4u samples, %6u zone ticks, %u steps, lowest raw reading in the zone %d mC\n",
	       name, n, g.zone_ticks, g.zone_steps, g.zone_ticks ? *lowest : 0);
}

static void test_zone_traces(void)
{
	unsigned int ticks;
	int lowest;
	const int bound = BC250_DPM_HOT_MC - (int)BC250_DPM_ZONE_DELTA_MC - BC250_DPM_ZONE_LEAD_MAX_MC;

	CHECK(bound == 84000);		/* the review's requirement, as the three constants put it */

	/* 436, the session of BD-087: the zone does engage, and not one tick of it under the bound. */
	zone_replay("436", zone_trace_436, (unsigned int)(sizeof(zone_trace_436) / sizeof(zone_trace_436[0])),
		    &ticks, &lowest);
	CHECK(ticks > 0u && lowest >= bound);

	/* The four longest segments of recorded readings that go nowhere, from the sessions whose two-point lead was the
	 * largest. The warm, noisy ones must not engage under the bound; the cool one must not engage at all. */
	zone_replay("430 flat", zone_flat_430, (unsigned int)(sizeof(zone_flat_430) / sizeof(zone_flat_430[0])),
		    &ticks, &lowest);
	CHECK(!ticks || lowest >= bound);
	zone_replay("418 flat", zone_flat_418, (unsigned int)(sizeof(zone_flat_418) / sizeof(zone_flat_418[0])),
		    &ticks, &lowest);
	CHECK(!ticks || lowest >= bound);
	zone_replay("412 flat", zone_flat_412, (unsigned int)(sizeof(zone_flat_412) / sizeof(zone_flat_412[0])),
		    &ticks, &lowest);
	CHECK(!ticks || lowest >= bound);
	zone_replay("436 cool", zone_flat_436, (unsigned int)(sizeof(zone_flat_436) / sizeof(zone_flat_436[0])),
		    &ticks, &lowest);
	CHECK(ticks == 0u);
}

/* ---- the thermal ramp (0.7.203, session 367) ----------------------------------------------------- */

/* One step of the governor before 0.7.203, for the A/B below. The ramp is the step's last transform, it only lowers the
 * returned level, and it touches nothing but its own fields (raise_ms, ramp_holds, throttle); without a runtime floor
 * and SetStablePowerState the level it cut is min(want, cap, ceiling), with the throttle the limits named. */
static unsigned int step_without_ramp(struct bc250_dpm_governor *g, const struct bc250_dpm_input *in)
{
	unsigned int level = bc250_dpm_step(g, in);
	if (g->throttle == BC250_DPM_THROTTLE_THERMAL_RAMP) {
		unsigned int limit = g->thermal_cap < g->max_level ? g->thermal_cap : g->max_level;
		level = g->want < limit ? g->want : limit;
		g->throttle = g->want > limit ? (g->thermal_cap < g->max_level ? BC250_DPM_THROTTLE_THERMAL_SOFT :
						 BC250_DPM_THROTTLE_MAX_SETTING) : BC250_DPM_THROTTLE_NONE;
	}
	return level;
}

static void test_ramp(void)
{
	struct bc250_dpm_governor g;
	unsigned int i, level;

	/* The interval: 0 below the knee, 500 ms at 70 C, linear to 2 s at the warm zone (87 C), 2 s above. */
	CHECK(bc250_dpm_ramp_interval_ms(69999) == 0u && bc250_dpm_ramp_interval_ms(-5000) == 0u);
	CHECK(bc250_dpm_ramp_interval_ms(70000) == BC250_DPM_RAMP_MIN_MS);
	CHECK(bc250_dpm_ramp_interval_ms(78500) == (BC250_DPM_RAMP_MIN_MS + BC250_DPM_RAMP_MAX_MS) / 2u);
	CHECK(bc250_dpm_ramp_interval_ms(80000) == 1382u && bc250_dpm_ramp_interval_ms(84000) == 1735u);
	CHECK(bc250_dpm_ramp_interval_ms(85000) == 1823u && bc250_dpm_ramp_interval_ms(86999) < BC250_DPM_RAMP_MAX_MS);
	CHECK(bc250_dpm_ramp_interval_ms(87000) == BC250_DPM_RAMP_MAX_MS && bc250_dpm_ramp_interval_ms(99000) == BC250_DPM_RAMP_MAX_MS);
	for (i = 70000; i < 87000; i += 7) CHECK(bc250_dpm_ramp_interval_ms((int)i) <= bc250_dpm_ramp_interval_ms((int)i + 7));

	/* Below the knee the load raises as before: 1000 -> 1250 -> 1600 -> 2000 in three ticks at 69.999 C. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 69999, 25) == L(5) && run_mc(&g, 1000, 69999, 25) == L(12) && run_mc(&g, 1000, 69999, 25) == L(20));
	CHECK(g.ramp_holds == 0 && g.throttle == BC250_DPM_THROTTLE_NONE);

	/* At the knee: the first raise (none before) goes one level, the next waits a full interval. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 70000, 25) == L(1) && g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP && g.ramp_holds == 1);
	CHECK(g.want == L(5));					/* want stays the load's own answer */
	for (i = 1; i < BC250_DPM_RAMP_MIN_MS / 25u; i++) CHECK(run_mc(&g, 1000, 70000, 25) == L(1));
	CHECK(g.ramp_holds == BC250_DPM_RAMP_MIN_MS / 25u && g.raises == 1);
	CHECK(run_mc(&g, 1000, 70000, 25) == L(2) && g.raises == 2);
	/* At 84.9 C the interval is 1814 ms: 72 ticks hold (1800 ms), the 73rd raises. */
	for (i = 1; i < bc250_dpm_ramp_interval_ms(84900) / 25u; i++) CHECK(run_mc(&g, 1000, 84900, 25) == L(2));
	CHECK(run_mc(&g, 1000, 84900, 25) == L(2));
	CHECK(run_mc(&g, 1000, 84900, 25) == L(3) && g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP);
	/* A raise of one level is no hold: the load asks 2000 at 1950 MHz, the ramp lets it through. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL - 1u;
	CHECK(run_mc(&g, 915, 80000, 25) == BC250_DPM_TOP_LEVEL && g.ramp_holds == 0 && g.throttle == BC250_DPM_THROTTLE_NONE);

	/* A raise below the knee starts the interval too: a reading at 70 C 25 ms later waits for the rest of it. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 69000, 25) == L(5));
	for (i = 1; i < BC250_DPM_RAMP_MIN_MS / 25u; i++) CHECK(run_mc(&g, 1000, 70000, 25) == L(5));
	CHECK(run_mc(&g, 1000, 70000, 25) == L(6));

	/* Lowering is never held: idle at 80 C steps down after the usual hold. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(8); g.raise_ms = 0;
	for (i = 0; i < 7; i++) CHECK(run_mc(&g, 0, 80000, 25) == L(8));
	CHECK(run_mc(&g, 0, 80000, 25) == L(7) && g.ramp_holds == 0);

	/* The hot band (and the warm zone with it, 87 C from 0.7.204) names its own reason; the ramp adds no hold there. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(5);
	CHECK(run_mc(&g, 1000, 87000, 25) == L(4) && g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT && g.ramp_holds == 0);
	CHECK(run_mc(&g, 1000, 87000, 25) == L(4) && g.ramp_holds == 0 && g.warm_holds == 0);

	/* The runtime floor is a raise too: one level per interval above the knee. */
	{
		struct bc250_dpm_tune t = tune(900, 800, 650, 200, BC250_DPM_TOP_LEVEL);
		init_old(&g, BC250_DPM_TOP_LEVEL);
		CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
		CHECK(run_mc(&g, 0, 78000, 25) == L(1) && g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP);
		CHECK(run_mc(&g, 0, 60000, 25) == BC250_DPM_TOP_LEVEL);	/* below the knee: at once */
	}

	/* A stalled tick counts as MAX_DT_MS, so one stall does not open a raise. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 84000, 25) == L(1));
	CHECK(run_mc(&g, 1000, 84000, 3600000u) == L(1));
	for (i = 0; i < 400; i++) level = run_mc(&g, 1000, 84000, 25);
	CHECK(level == L(7));	/* 1 s of the stall + 10 s at a 1.735 s interval: six more 50 MHz raises */
}

/* BD-228: a stall of the load lets the clock fall; within BC250_DPM_RAMP_RECALL_MS a raise goes back at once to the
 * level that a confirmed transaction set before, past the ramp. Above that level, after the window, after a stalled
 * tick, a curve change, a power transition, a resync, a change of the threshold set and a thermal cap the ramp holds
 * as before; the warm zone holds every raise. OWN3: 2000 MHz at 80 C, a one-second stall, 36 s back to 2000 MHz with
 * the ramp alone. */
static unsigned int run_until_below(struct bc250_dpm_governor *g, unsigned int level, int temp_mc, unsigned int max_ticks)
{
	unsigned int i, now = g->level;
	for (i = 0; i < max_ticks && now >= level; i++) now = run_mc(g, 0, temp_mc, 25);
	return i;
}

/* One tick as the KMD runs it: a step under the curve of serial with or without compute work, and a confirmed
 * transaction when the level changes. */
static unsigned int run_rc(struct bc250_dpm_governor *g, unsigned int busy, int temp_mc, unsigned int serial,
			   unsigned int compute)
{
	struct bc250_dpm_input in = tick(busy, 0, 25);
	unsigned int level, before = g->level;
	in.temperature_mc = temp_mc;
	in.curve_serial = serial;
	in.compute_work = compute;
	level = bc250_dpm_step(g, &in);
	CHECK(level <= g->max_level && level <= g->thermal_cap);
	if (level != before) {
		bc250_dpm_commit(g, level);
		bc250_dpm_recall_confirm(g, level, serial);
	}
	return level;
}

/* A governor at level, set by a confirmed transaction under curve serial 0. */
static void held_at(struct bc250_dpm_governor *g, unsigned int level)
{
	init_old(g, BC250_DPM_TOP_LEVEL);
	g->level = level;
	bc250_dpm_recall_confirm(g, level, 0);
}

static void test_ramp_recall(void)
{
	struct bc250_dpm_governor g;
	unsigned int i, n;

	/* 2000 MHz at 80 C, then the load stops until the clock is at 1500 MHz or below. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 8; i++) CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	CHECK(g.recall_valid && g.recall_level == BC250_DPM_TOP_LEVEL && g.recall_ms == 0);
	n = run_until_below(&g, L(11), 80000, 400);
	CHECK(n < 400 && g.level <= L(10) && (unsigned long)n * 25u < BC250_DPM_RAMP_RECALL_MS);
	CHECK(g.recall_valid && g.recall_level == BC250_DPM_TOP_LEVEL);
	/* The load comes back. A raise aims at 80 % busy at the new clock, so a full load at 1500 MHz asks 1900 MHz and the
	 * next tick 2000 MHz: two ticks, both recalled, no ramp hold. The ramp alone gives one level per 0.5-2 s here. */
	n = run_mc(&g, 1000, 80000, 25);
	CHECK(n > L(11) && n < BC250_DPM_TOP_LEVEL && g.recall_raises == 1 && g.recall_used);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	CHECK(g.throttle == BC250_DPM_THROTTLE_NONE && g.recall_raises == 2 && g.ramp_holds == 0);

	/* A level written without a transaction is no recall: the first confirmed level is the first lowering, 1950 MHz. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL && !g.recall_valid);
	(void)run_until_below(&g, L(11), 80000, 400);
	CHECK(g.recall_valid && g.recall_level == BC250_DPM_TOP_LEVEL - 1u);
	(void)run_mc(&g, 1000, 80000, 25);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL - 1u && g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP);

	/* A raise above the recalled level keeps the ramp: held at 1500 MHz (870 permille: under the raise threshold,
	 * and over the one a level lower would need), a stall, then a full load: back to 1500 MHz at once, the rest waits. */
	held_at(&g, L(10));
	for (i = 0; i < 8; i++) CHECK(run_mc(&g, 870, 80000, 25) == L(10));
	(void)run_until_below(&g, L(6), 80000, 400);
	CHECK(run_mc(&g, 1000, 80000, 25) == L(10) && g.recall_raises == 1);
	CHECK(run_mc(&g, 1000, 80000, 25) == L(10) && g.recall_raises == 1);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP);

	/* After the window: the ramp as before, one level. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	(void)run_until_below(&g, L(6), 80000, 400);
	for (i = 0; i < BC250_DPM_RAMP_RECALL_MS / 25u; i++) (void)run_mc(&g, 0, 80000, 25);
	n = g.level;
	CHECK(run_mc(&g, 1000, 80000, 25) == n + 1u && g.recall_raises == 0 && g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP);

	/* A stalled tick ends the recall: the ramp as before. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	(void)run_until_below(&g, L(11), 80000, 400);
	n = run_mc(&g, 0, 80000, 3600000u);
	CHECK(!g.recall_valid || g.recall_level == n);	/* a lowering in the same tick confirms its own level */
	CHECK(run_mc(&g, 1000, 80000, 25) <= n + 1u && g.recall_raises == 0);

	/* Another curve (SET, CANCEL, RESET or the end of a trial: each moves the serial) ends the recall. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	(void)run_until_below(&g, L(11), 80000, 400);
	n = g.level;
	CHECK(run_rc(&g, 1000, 80000, 1, 0) <= n + 1u && g.recall_raises == 0 && g.recall_serial == 1);
	CHECK(run_rc(&g, 1000, 80000, 1, 0) <= n + 1u && g.recall_raises == 0);

	/* A change of the threshold set during the stall is another load: only the running level stays recalled. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	(void)run_until_below(&g, L(11), 80000, 400);
	n = g.level;
	CHECK(run_rc(&g, 1000, 80000, 0, 1) <= n + 1u && g.recall_raises == 0);

	/* A compute client beside a game that holds its clock, one burst every few seconds: each burst changes the set two
	 * times and no transaction follows, because the level stays. The stall after it comes back as without the client. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 1200; i++) CHECK(run_rc(&g, 1000, 80000, 0, i % 160u < 40u) == BC250_DPM_TOP_LEVEL);
	CHECK(g.compute_entries == 8u && g.recall_valid && g.recall_level == BC250_DPM_TOP_LEVEL);
	(void)run_until_below(&g, L(11), 80000, 400);
	(void)run_mc(&g, 1000, 80000, 25);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL && g.recall_raises == 2 && g.ramp_holds == 0);

	/* DpmResyncLevel: it forgets, writes the unknown-clock sentinel, and the floor transaction fails; the step runs on
	 * the sentinel and confirms nothing. The recovery transaction confirms the floor, and the load gets the ramp. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	(void)run_until_below(&g, L(11), 80000, 400);
	bc250_dpm_recall_forget(&g);
	g.level = BC250_DPM_TOP_LEVEL;
	for (i = 0; i < 4; i++) {
		struct bc250_dpm_input in = tick(0, 0, 25);
		in.temperature_mc = 80000;
		(void)bc250_dpm_step(&g, &in);
		CHECK(!g.recall_valid);
	}
	commit_ok(&g, BC250_DPM_FLOOR_LEVEL);
	bc250_dpm_recall_confirm(&g, BC250_DPM_FLOOR_LEVEL, 0);
	CHECK(g.recall_valid && g.recall_level == BC250_DPM_FLOOR_LEVEL);
	CHECK(run_mc(&g, 1000, 80000, 25) <= L(1) && g.recall_raises == 0);

	/* DpmPause: the floor transaction, then the recall ends; the paused ticks run no step. The resume's resync forgets
	 * again and reads the floor back. Without the two calls the floor would keep the 2000 MHz of before the pause. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	commit_ok(&g, BC250_DPM_FLOOR_LEVEL);
	bc250_dpm_recall_confirm(&g, BC250_DPM_FLOOR_LEVEL, 0);
	CHECK(g.recall_level == BC250_DPM_TOP_LEVEL);
	bc250_dpm_recall_forget(&g);
	bc250_dpm_recall_forget(&g);
	g.level = BC250_DPM_FLOOR_LEVEL;
	CHECK(run_mc(&g, 1000, 80000, 25) == L(1) && g.recall_raises == 0);

	/* From 87 C nothing rises, recalled or not: the hot entry clamps the cap to the running clock, under the recalled
	 * level, and the warm zone holds the raise. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	(void)run_until_below(&g, L(11), 80000, 400);
	n = g.level;
	CHECK(run_mc(&g, 1000, 87500, 25) <= n && g.recall_raises == 0);
	CHECK(run_mc(&g, 1000, 87500, 25) <= n && g.recall_raises == 0);

	/* A thermal cap under the recalled level forgets it: the clock follows the released cap at the ramp's pace. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 4000u / 25u; i++) (void)run_mc(&g, 1000, 88000, 25);	/* the hot cap steps the clock down */
	CHECK(g.thermal_cap < BC250_DPM_TOP_LEVEL && g.level < BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 20000u / 25u && g.thermal_cap < BC250_DPM_TOP_LEVEL; i++) (void)run_mc(&g, 1000, 75000, 25);
	CHECK(g.recall_raises == 0);

	/* Below the knee nothing changes: the load's raise is free there anyway. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 60000, 25) == BC250_DPM_TOP_LEVEL);
	(void)run_until_below(&g, L(6), 60000, 400);
	n = g.level;
	CHECK(run_mc(&g, 1000, 60000, 25) > n + 1u && g.recall_raises == 0 && g.throttle == BC250_DPM_THROTTLE_NONE);

	/* The joint arm gives the CPU more room in the tick of a recalled raise: the target falls back to the ramp before
	 * the transaction, and the recall ends. Only a release or a step up of the cap counts. */
	CHECK(bc250_joint_relaxed(2800u, 0u) && bc250_joint_relaxed(2800u, 2900u));
	CHECK(!bc250_joint_relaxed(0u, 2800u) && !bc250_joint_relaxed(2900u, 2800u) && !bc250_joint_relaxed(2800u, 2800u));
	CHECK(!bc250_joint_relaxed(0u, 0u));
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	(void)run_until_below(&g, L(11), 80000, 400);
	n = g.level;
	{
		struct bc250_dpm_input in = tick(1000, 0, 25);
		unsigned int target;
		in.temperature_mc = 80000;
		target = bc250_dpm_step(&g, &in);
		CHECK(target > n + 1u && g.recall_used && g.recall_ramp <= n + 1u);
		target = bc250_dpm_recall_revoke(&g, target);	/* the KMD: bc250_joint_relaxed after DpmJointTick */
		CHECK(target == g.recall_ramp && target <= n + 1u && !g.recall_valid && !g.recall_used && g.recall_revokes == 1);
		commit_ok(&g, target);
		CHECK(g.recall_level == target);
		CHECK(run_mc(&g, 1000, 80000, 25) <= target + 1u && g.recall_raises == 1);
	}
	/* A revoke in a tick without a recalled raise leaves the target alone. */
	held_at(&g, L(10));
	CHECK(bc250_dpm_recall_revoke(&g, L(14)) == L(14) && g.recall_revokes == 0 && !g.recall_valid);

	/* The release default: the soft zone and its lead on. A flat 80 C die comes back the same way. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL); g.level = BC250_DPM_TOP_LEVEL;
	bc250_dpm_recall_confirm(&g, BC250_DPM_TOP_LEVEL, 0);
	for (i = 0; i < 40; i++) CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	(void)run_until_below(&g, L(11), 80000, 400);
	for (i = 0; i < 4 && g.level < BC250_DPM_TOP_LEVEL; i++) (void)run_mc(&g, 1000, 80000, 25);
	CHECK(g.level == BC250_DPM_TOP_LEVEL && g.recall_raises >= 1 && g.ramp_holds == 0);

	/* The idle state: a short idle episode (a loading screen) leaves to the floor first, and a later tick recalls. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_config(&g, 500, 3000, 2) == BC250_DPM_IDLE_OK);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 8000u / 25u && g.level != BC250_DPM_IDLE_LEVEL; i++) (void)run_mc(&g, 0, 80000, 25);
	CHECK(g.level == BC250_DPM_IDLE_LEVEL && (i + 1u) * 25u < BC250_DPM_RAMP_RECALL_MS);
	CHECK(run_mc(&g, 1000, 80000, 25) <= BC250_DPM_FLOOR_LEVEL && g.recall_raises == 0);
	for (i = 0; i < 4 && g.level < BC250_DPM_TOP_LEVEL; i++) (void)run_mc(&g, 1000, 80000, 25);
	CHECK(g.level == BC250_DPM_TOP_LEVEL && g.recall_raises >= 1);
	/* An idle episode longer than the window: the ramp as before. */
	held_at(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_config(&g, 500, 3000, 2) == BC250_DPM_IDLE_OK);
	CHECK(run_mc(&g, 1000, 80000, 25) == BC250_DPM_TOP_LEVEL);
	for (i = 0; i < (BC250_DPM_RAMP_RECALL_MS + 4000u) / 25u; i++) (void)run_mc(&g, 0, 80000, 25);
	CHECK(g.level == BC250_DPM_IDLE_LEVEL);
	(void)run_mc(&g, 1000, 80000, 25);
	for (i = 0; i < 4; i++) (void)run_mc(&g, 1000, 80000, 25);
	CHECK(g.level <= BC250_DPM_FLOOR_LEVEL + 1u && g.recall_raises == 0);
}

/* Session 367 on a plant: the governor at 1000 MHz with the hot spot at 75.7 C after an earlier load (the sink still
 * warm), ceiling 2000 MHz, then a game whose work fills 93.1 % of 2000 MHz for ten minutes. The plant has the same two
 * nodes as plant_run with constants fitted to the lab instead of to the scene-change shape: the hot spot's fast node
 * (3 s, 16 C of the full-power rise) gains 12 C in 5 s at 2000 MHz / 1000 mV from 75.7 C, as in session 367, and the
 * steady state at full load is 82.8 C at 1300 MHz, 86.0 C at 1400 and 89.5 C at 1500, so 1300-1400 MHz at 84-86 C, as
 * in sessions 361-365 with the 1500 MHz ceiling. Ambient 56.6 C, sink 90 s and 36 C, sensor noise +-0.4 C. */
struct ramp_result {
	unsigned int peak_mc, die_peak_mc, hot_ms, longest_hot_ms, first_hot_ms, final_mhz, reach_ms, first_ge_ms, settle_ms, mean_mhz;
	unsigned int raises, lowers;
	unsigned int ramp_holds, warm_holds, thermal_events;
	unsigned int stops, stop_phases, longest_1s;	/* the lab runner's 1 s samples at 87 C or more (plant367_run) */
	/* BD-228 (plant367_stall): the level before the stall, the time from the end of the stall until the clock is
	 * back at it (~0u: never), and the recalled raises. */
	unsigned int pre_level, back_ms, recall_raises;
};

/* stall_ms: the load stops for one second at this time (0: no stall). recall 0: the KMD confirms nothing, so the
 * ramp runs as before BD-228. zone: the release default (bc250_dpm_init: the soft zone and its lead on) instead of the
 * 0.7.212 rules. */
static struct ramp_result plant367_ex(int ramp, int start_mc, unsigned int stall_ms, int recall, int zone)
{
	struct bc250_dpm_governor g;
	struct ramp_result r;
	static unsigned char trace[600000u / 25u];	/* the level after each tick */
	double die = start_mc / 1000.0, sink = die - 1.1;	/* 1.1 C: the fast node at 1000 MHz, 7 % busy */
	unsigned long long mhz_sum = 0;
	unsigned int i, n = 0, seed = 367u, last, hot_run = 0, run1s[40] = { 0 };
	unsigned long long stop_phases = 0;
	const unsigned int ticks = 600000u / 25u, demand = 1862u;

	memset(&r, 0, sizeof(r));
	r.first_hot_ms = ~0u;
	if (zone) bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	else init_old(&g, BC250_DPM_TOP_LEVEL);	/* session 367 is the ramp against the 0.7.212 thermal rules */
	if (zone == 2)				/* BD-281: the rate rule and the high-clock zone on, as the KMD starts */
		CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC,
					     BC250_DPM_HIGH_ZONE_MHZ) == BC250_DPM_BURST_OK);
	last = g.level;
	r.back_ms = ~0u;
	for (i = 0; i < ticks; i++) {
		unsigned int mhz = bc250_dpm_level_mhz(g.level), busy = demand >= mhz ? 1000u : demand * 1000u / mhz, level;
		int stalled = stall_ms && i * 25u >= stall_ms && i * 25u < stall_ms + 1000u;
		if (stall_ms && i * 25u == stall_ms) r.pre_level = g.level;
		if (stalled) busy = 0;
		if (stall_ms && !stalled && i * 25u >= stall_ms + 1000u && r.back_ms == ~0u && g.level >= r.pre_level)
			r.back_ms = i * 25u - (stall_ms + 1000u);
		if (!recall) bc250_dpm_recall_forget(&g);
		double v = bc250_dpm_level_mv(g.level) / 1000.0;
		double p = mhz / 2000.0 * v * v * (0.15 + 0.85 * busy / 1000.0);
		struct bc250_dpm_input in = tick(busy, 0, 25);
		seed = seed * 1103515245u + 12345u;
		sink += (56.6 + 36.0 * p - sink) * 0.025 / 90.0;
		die += (sink + 16.0 * p - die) * 0.025 / 3.0;
		in.temperature_mc = (int)(die * 1000.0) + (int)((seed >> 16) % 801u) - 400;
		level = ramp ? bc250_dpm_step(&g, &in) : step_without_ramp(&g, &in);
		CHECK(level <= g.max_level && level <= g.thermal_cap);
		commit_ok(&g, level);
		if (!stalled && g.level != last) { r.settle_ms = i * 25u; last = g.level; }
		if (in.temperature_mc >= BC250_DPM_HOT_MC) {
			if (r.first_hot_ms == ~0u) r.first_hot_ms = i * 25u;
			r.hot_ms += 25u;
			hot_run += 25u;
			if (hot_run > r.longest_hot_ms) r.longest_hot_ms = hot_run;
		} else hot_run = 0;
		/* The lab runner samples once a second, at a phase it does not choose: every one of the 40 phases of the
		 * 25 ms tick counts. A stop is three samples in a row at 87 C or more, counted once per run; stops sums them
		 * over the phases, stop_phases counts the phases with at least one. */
		{
			unsigned int *c = &run1s[i % 40u];
			*c = in.temperature_mc >= BC250_DPM_HOT_MC ? *c + 1u : 0u;
			if (*c == 3u) {
				r.stops++;
				stop_phases |= 1ull << (i % 40u);
			}
			if (*c > r.longest_1s) r.longest_1s = *c;
		}
		if (in.temperature_mc > (int)r.peak_mc) r.peak_mc = (unsigned int)in.temperature_mc;
		if (die * 1000.0 > r.die_peak_mc) r.die_peak_mc = (unsigned int)(die * 1000.0);
		trace[i] = (unsigned char)g.level;
		if (i >= 300000u / 25u) { mhz_sum += bc250_dpm_level_mhz(g.level); n++; }
	}
	for (i = 0; i < 40u; i++) if (stop_phases >> i & 1u) r.stop_phases++;
	r.final_mhz = bc250_dpm_level_mhz(g.level);
	for (i = 0; trace[i] != g.level; i++) {}
	r.reach_ms = i * 25u;
	for (i = 0; trace[i] < g.level; i++) {}
	r.first_ge_ms = i * 25u;
	r.mean_mhz = (unsigned int)(mhz_sum / n);
	r.raises = g.raises;
	r.lowers = g.lowers;
	r.ramp_holds = ramp ? g.ramp_holds : 0u;	/* the old rule's cuts were undone */
	r.warm_holds = g.warm_holds;
	r.thermal_events = g.thermal_events;
	r.recall_raises = g.recall_raises;
	return r;
}

static struct ramp_result plant367_run(int ramp, int start_mc)
{
	return plant367_ex(ramp, start_mc, 0, 1, 0);
}

static void ramp_print(const char *name, const struct ramp_result *r)
{
	printf("plant367 %-9s peak %u mC (hot spot %u mC), first >= 87 C at %d ms, %u ms >= 87 C (longest %u ms), 1 s "
	       "samples: longest run %u, stops %u in %u of 40 phases, final %u MHz (first at %u ms, last change at %u ms), "
	       "mean %u MHz (min 5-10), %u raises %u lowers, %u hot entries, %u warm holds, %u ramp holds\n",
	       name, r->peak_mc, r->die_peak_mc, r->first_hot_ms == ~0u ? -1 : (int)r->first_hot_ms, r->hot_ms,
	       r->longest_hot_ms, r->longest_1s, r->stops, r->stop_phases, r->final_mhz, r->reach_ms, r->settle_ms,
	       r->mean_mhz, r->raises, r->lowers, r->thermal_events, r->warm_holds, r->ramp_holds);
}

static void test_plant367(void)
{
	struct ramp_result old = plant367_run(0, 75700), now = plant367_run(1, 75700);
	ramp_print("old rule:", &old);
	ramp_print("ramp:", &now);
	/* Without the ramp: 2000 MHz in three ticks, the hot spot past 87 C within 5 s and the reading at 87 C or more for
	 * about 2 s without a break. The lab runner (87 C in three samples 1 s apart) stops it at 18 of the 40 sample
	 * phases. The hot steps then latch the cap at 1300 MHz: no reading falls under 82 C again. */
	CHECK(old.first_hot_ms < 10000u && old.longest_hot_ms >= 1000u && old.die_peak_mc >= (unsigned int)BC250_DPM_HOT_MC);
	CHECK(old.stop_phases >= 10u && old.final_mhz == 1350u);
	/* The ramp: the hot spot stays under 87 C, no reading reaches 87 C in the climb (the first 20 s), no runner stop in
	 * any 1 s sample phase, and the clock settles at 1400 MHz, the highest level whose steady state is under 87 C. The sink
	 * is still under its steady state at 1400 MHz when a reading under the warm zone lets one more level through:
	 * 1450 MHz then drifts to 87 C on the sink's 90 s scale, a reading touches 87.0 C for single ticks (sensor noise on
	 * a hot spot under 87 C) and the hot rule takes the level back at once. No rule that reads only the temperature of
	 * the tick sees that drift coming. With the warm zone at 87 C (0.7.204) the drift gets one more level than at 85 C
	 * more often; the hot rule, not the warm zone, then ends the climb. */
	CHECK(now.die_peak_mc < (unsigned int)BC250_DPM_HOT_MC && now.peak_mc < (unsigned int)BC250_DPM_HOT_MC + 500u);
	CHECK(now.first_hot_ms >= 20000u && now.longest_hot_ms <= 75u && now.longest_1s <= 2u && now.stops == 0u);
	CHECK(now.final_mhz == 1400u && now.mean_mhz == 1400u && now.reach_ms <= 15000u && now.settle_ms <= 120000u);
	/* Every start from 50 C (cold) to 83 C. Cold starts reach 2000 MHz below the knee and meet the band on the sink's
	 * slow drift, which the hot rule answers one level at a time: there the two rules behave the same. From 74 C the
	 * old rule's jump puts the hot spot past 87 C, from 75 C the runner stops it. The ramp keeps the hot spot under
	 * 87 C and gives the runner no stop for every start. From 79 C a start ends at 1300 MHz: the overshoot to 1500 MHz
	 * comes with a sink still hot from the earlier load, and the cap it costs is released only under 82 C. At 84 C the
	 * sink alone (from the earlier load) puts the hot spot over 87 C at 1000 MHz, so no clock rule decides there. */
	{
		int start;
		unsigned int old_hot = 0, old_stop = 0, at1300 = 0, worst = 0, worst_1s = 0, worst_ms = 0;
		for (start = 50000; start <= 83000; start += 1000) {
			struct ramp_result a = plant367_run(0, start), b = plant367_run(1, start);
			if (a.die_peak_mc >= (unsigned int)BC250_DPM_HOT_MC) old_hot++;
			if (a.stops) old_stop++;
			if (b.final_mhz == 1300u) at1300++;
			if (b.die_peak_mc > worst) worst = b.die_peak_mc;
			if (b.longest_1s > worst_1s) worst_1s = b.longest_1s;
			if (b.longest_hot_ms > worst_ms) worst_ms = b.longest_hot_ms;
			CHECK(b.die_peak_mc < (unsigned int)BC250_DPM_HOT_MC && b.stops == 0u && b.longest_1s <= 2u);
			CHECK(b.longest_hot_ms <= 125u && b.final_mhz >= 1300u && b.mean_mhz >= a.mean_mhz);
			if (start >= 74000) CHECK(a.die_peak_mc >= (unsigned int)BC250_DPM_HOT_MC);
			if (start >= 75000) CHECK(a.stops > 0u);
			if (start < BC250_DPM_RAMP_KNEE_MC - 1000) CHECK(a.die_peak_mc == b.die_peak_mc && a.mean_mhz == b.mean_mhz);
		}
		printf("plant367 starts 50-83 C: old rule hot spot >= 87 C in %u of 34, runner stop in %u; ramp: peak hot spot "
		       "%u mC, longest run of readings >= 87 C %u ms, of 1 s samples %u, no runner stop, %u starts end at "
		       "1300 MHz, the others at 1400\n", old_hot, old_stop, worst, worst_ms, worst_1s, at1300);
	}
}

/* BD-228 on the session 367 plant: a one-second stall of the game, on a die that is still warming (30 s in, the climb
 * at the ramp's pace) and at the steady state (300 s in, 1400 MHz at 84-86 C), with the 0.7.212 rules and with the
 * release default. The recall must bring the clock back faster than the ramp alone, and keep every bound of the
 * case without a stall: hot spot under 87 C, no stop of the lab runner. */
static void test_plant367_stall(void)
{
	static const unsigned int at[2] = { 30000u, 300000u };
	unsigned int k, zone;
	for (zone = 0; zone < 2; zone++) {
		for (k = 0; k < 2; k++) {
			struct ramp_result off = plant367_ex(1, 75700, at[k], 0, (int)zone);
			struct ramp_result on = plant367_ex(1, 75700, at[k], 1, (int)zone);
			printf("plant367 stall at %3u s, %-7s ramp only: back in %6d ms, peak %u mC, stops %u, mean %u; recall: back in "
			       "%6d ms, peak %u mC, stops %u, %u recalled raises, final %u MHz, mean %u\n", at[k] / 1000u,
			       zone ? "default" : "0.7.212", off.back_ms == ~0u ? -1 : (int)off.back_ms, off.die_peak_mc, off.stops,
			       off.mean_mhz, on.back_ms == ~0u ? -1 : (int)on.back_ms, on.die_peak_mc, on.stops, on.recall_raises,
			       on.final_mhz, on.mean_mhz);
			CHECK(off.recall_raises == 0u && on.recall_raises > 0u);
			CHECK(on.back_ms != ~0u && on.back_ms <= 100u && on.back_ms < off.back_ms);
			CHECK(on.die_peak_mc < (unsigned int)BC250_DPM_HOT_MC && on.stops == 0u && on.longest_1s <= 2u);
			/* With the 50 MHz grid and default soft zone, a 32 s ramp-only dip at 300 s cools the sink enough
			 * for one soft release (+50 MHz), whereas recall snaps back in 25 ms and holds the pre-stall clock. */
			CHECK(on.final_mhz >= 1300u && on.mean_mhz + BC250_CLOCK_STEP_MHZ >= off.mean_mhz);
		}
	}
}

/* ---- the thermal sub-floor (0.7.205) ------------------------------------------------------------ */

/* Four 50 MHz levels below the lab floor (950..800 MHz), and no more (a constant CHECK would trip C4127 under /WX). */
typedef char dpm_subfloor_is_four_levels[(L(-4) == BC250_DPM_THERMAL_FLOOR_LEVEL) ? 1 : -1];

/* RotTR scene 2 held 88 C with the governor already at its 1000 MHz floor and the GPU 97 % busy, so the
 * thermal cap gained two levels below the lab floor: 900 and 800 MHz, both at the floor's own 820 mV. The
 * load never asks for them, SetStablePowerState and a missing sensor stay at the lab floor, and the KMD can
 * withdraw them for a start (bc250_dpm_subfloor_refused) because the firmware has never been seen there
 * (facts M47). Nie ma dymu bez ognia - there is no smoke without fire; here we would rather have neither. */
static void test_subfloor(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_input in;
	struct bc250_dpm_tune t;
	unsigned int i, level, temp, busy;

	/* The four 50 MHz sub-floor points: lower clocks at the floor's voltage, no undervolt. */
	CHECK(bc250_dpm_level_mhz(L(-1)) == 950u && bc250_dpm_level_mhz(L(-2)) == 900u &&
	      bc250_dpm_level_mhz(L(-3)) == 850u && bc250_dpm_level_mhz(L(-4)) == 800u);
	CHECK(bc250_dpm_level_mv(L(-1)) == bc250_dpm_level_mv(L(0)));
	CHECK(bc250_dpm_level_mv(L(-4)) == bc250_dpm_level_mv(L(0)));

	/* A sustained 88 C at the lab floor under full load: the hot entry steps to 950 MHz at once, then 900, 850,
	 * 800 MHz per hot step, and there it stays (no underflow, however long it lasts). */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(g.level == L(0) && g.subfloor_ok);
	CHECK(run_mc(&g, 1000, 88000, 25) == L(-1) && g.thermal_cap == L(-1) && g.thermal_events == 1);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT);
	for (i = 1; i < BC250_DPM_HOT_STEP_MS / 25u; i++) CHECK(run_mc(&g, 1000, 88000, 25) == L(-1));
	CHECK(run_mc(&g, 1000, 88000, 25) == L(-2));
	for (i = 1; i < 2u * BC250_DPM_HOT_STEP_MS / 25u; i++) (void)run_mc(&g, 1000, 88000, 25);
	CHECK(run_mc(&g, 1000, 88000, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	for (i = 0; i < 2000u; i++) CHECK(run_mc(&g, 1000, 88000, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL && g.thermal_events == 1 && g.lowers == 4);
	/* The load's own answer stays at the lab floor: the telemetry shows what holds the clock, not a demand
	 * nobody made. */
	CHECK(g.want == L(0));

	/* The release comes back the same way: one level per RELEASE_STEP_MS, 800 -> 850 -> 900 -> 950 -> 1000 -> up. */
	for (i = 1; i < BC250_DPM_RELEASE_STEP_MS / 25u; i++)
		CHECK(run_mc(&g, 0, 60000, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(run_mc(&g, 0, 60000, 25) == L(-3) && g.thermal_cap == L(-3));
	for (i = 1; i < 3u * BC250_DPM_RELEASE_STEP_MS / 25u; i++) (void)run_mc(&g, 0, 60000, 25);
	CHECK(run_mc(&g, 0, 60000, 25) == L(0) && g.thermal_cap == L(0));
	for (i = 0; i < 30u * BC250_DPM_RELEASE_STEP_MS / 25u; i++) level = run_mc(&g, 0, 60000, 25);
	CHECK(level == L(0) && g.thermal_cap == BC250_DPM_TOP_LEVEL);	/* idle: the cap is free, the load is not */

	/* 90 C: 800 MHz at once, from anywhere. */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(10);
	CHECK(run(&g, 1000, 90, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL && g.throttle == BC250_DPM_THROTTLE_THERMAL_HARD);
	CHECK(g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL);

	/* The load never goes below the lab floor, at any temperature and any busy share: only the cap does, and
	 * what the step returns is below the floor only while the cap is. */
	for (temp = 40000; temp <= 95000; temp += 500)
		for (busy = 0; busy <= 1000u; busy += 100u) {
			init_old(&g, BC250_DPM_TOP_LEVEL);
			for (i = 0; i < 400u; i++) {
				level = run_mc(&g, busy, (int)temp, 25);
				CHECK(g.want >= L(0));
				CHECK(level >= L(0) || g.thermal_cap < L(0));
				CHECK(level >= BC250_DPM_THERMAL_FLOOR_LEVEL);
			}
			/* Under the hot threshold nothing drops below the lab floor. */
			if (temp < (unsigned int)BC250_DPM_HOT_MC) CHECK(g.level >= L(0));
		}

	/* A missing sensor and SetStablePowerState ask for the lab floor, but the missing-sensor rule is a clamp and
	 * never a raise: blind, the driver owns the point this part is known to run at, and a cap already below the
	 * floor stays where it is. The reading the KMD leaves in the tick when SmuReadTemperature fails is the last
	 * good one, so a bare "go to the floor" would let one blind tick discard both hot steps and walk the clock
	 * back up through the warm zone (the release below RELEASE_MC is the only way up). */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 90000, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	in = tick(1000, 60, 25); in.temperature_valid = 0;
	for (i = 0; i < 400u; i++) {
		level = bc250_dpm_step(&g, &in); commit_ok(&g, level);
		CHECK(level == BC250_DPM_THERMAL_FLOOR_LEVEL && g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL);
		CHECK(g.throttle == BC250_DPM_THROTTLE_SENSOR);
	}
	/* From the floor or above it the rule is the lowering it has always been (0.7.204 behaviour). */
	init_old(&g, BC250_DPM_TOP_LEVEL); g.level = L(5); g.thermal_cap = L(5);
	level = bc250_dpm_step(&g, &in); commit_ok(&g, level);
	CHECK(level == L(0) && g.thermal_cap == L(0) && g.throttle == BC250_DPM_THROTTLE_SENSOR);
	/* Only the release brings a sub-floor cap back up, and it does so one level at a time. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 90000, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	for (i = 0; i < 4u; i++) { level = bc250_dpm_step(&g, &in); commit_ok(&g, level); }
	for (i = 1; i < BC250_DPM_RELEASE_STEP_MS / 25u; i++)
		CHECK(run_mc(&g, 1000, 60000, 25) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(run_mc(&g, 1000, 60000, 25) == L(-3) && g.thermal_cap == L(-3));
	init_old(&g, BC250_DPM_TOP_LEVEL); g.stable = 1;
	CHECK(run_mc(&g, 1000, 88000, 25) == L(-1));		/* the cap is lower than the floor it asks for */
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT);
	g.stable = 0;
	for (i = 0; i < 30u * BC250_DPM_RELEASE_STEP_MS / 25u; i++) run_mc(&g, 0, 60000, 25);
	g.stable = 1;
	CHECK(run_mc(&g, 1000, 60000, 25) == L(0) && g.throttle == BC250_DPM_THROTTLE_STABLE);

	/* A runtime floor is never admitted below the lab floor (the points below it are the cap's). */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	t = tune(900, 800, 650, 200, L(-1));
	CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_FLOOR);
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_FLOOR && g.tune.floor_level == L(0));
	t.floor_level = BC250_DPM_THERMAL_FLOOR_LEVEL;
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_FLOOR && g.tune.floor_level == L(0));
	t.floor_level = L(0);
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);

	/* The refusal: the KMD could not put the hardware at a sub-floor point. From then on the cap stops at the
	 * lab floor for the rest of the start, whatever the temperature, and a cap already below it is raised. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 1000, 88000, 25) == L(-1) && g.thermal_cap == L(-1));
	bc250_dpm_subfloor_refused(&g);
	CHECK(!g.subfloor_ok && g.subfloor_refusals == 1 && g.thermal_cap == L(0));
	g.level = L(0);					/* the KMD applied the lab floor instead */
	for (i = 0; i < 4000u; i++) {
		level = run_mc(&g, 1000, (i & 1u) ? 88000 : 91000, 25);
		CHECK(level == L(0) && g.thermal_cap == L(0));
	}
	/* And a refusal before any hot tick keeps the whole start at or above the lab floor. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	bc250_dpm_subfloor_refused(&g);
	CHECK(g.thermal_cap == BC250_DPM_TOP_LEVEL);		/* nothing to raise: the cap was not below the floor */
	for (i = 0; i < 4000u; i++) CHECK(run_mc(&g, 1000, 89000, 25) >= L(0));
	CHECK(g.thermal_cap == L(0) && g.level == L(0));
}

/* The busy source: GRBM samples when there are enough, the submit accounting otherwise. */
static void test_busy_source(void)
{
	enum bc250_dpm_busy_source src = BC250_DPM_BUSY_GRBM;
	unsigned int s, a;

	CHECK(bc250_dpm_busy_permille(0, 0, 420, &src) == 420 && src == BC250_DPM_BUSY_SUBMIT);
	CHECK(bc250_dpm_busy_permille(BC250_DPM_HW_MIN_SAMPLES - 1u, 7, 1500, &src) == 1000 && src == BC250_DPM_BUSY_SUBMIT);
	CHECK(bc250_dpm_busy_permille(25, 0, 900, &src) == 0 && src == BC250_DPM_BUSY_GRBM);
	CHECK(bc250_dpm_busy_permille(25, 25, 0, &src) == 1000 && src == BC250_DPM_BUSY_GRBM);
	CHECK(bc250_dpm_busy_permille(25, 23, 0, &src) == 920);		/* 23 of 25 reaches UP */
	CHECK(bc250_dpm_busy_permille(25, 22, 0, &src) == 880);
	CHECK(bc250_dpm_busy_permille(3, 2, 0, &src) == 0 && src == BC250_DPM_BUSY_SUBMIT);	/* too few: no 667 */
	CHECK(bc250_dpm_busy_permille(24, 30, 0, &src) == 1000);	/* a late active sample: clamped */
	/* Every count from the minimum up: in range, monotonic in active, exact at the ends. */
	for (s = BC250_DPM_HW_MIN_SAMPLES; s <= 64u; s++) {
		unsigned int prev = 0;
		for (a = 0; a <= s; a++) {
			unsigned int p = bc250_dpm_busy_permille(s, a, 0, &src);
			CHECK(src == BC250_DPM_BUSY_GRBM && p <= 1000u && p >= prev);
			CHECK(a != 0 || p == 0);
			CHECK(a != s || p == 1000);
			prev = p;
		}
	}
}

/* ---- the idle state (0.7.207) ------------------------------------------------------------------- */

/* The idle point is the table's first level, ten 50 MHz levels below the lab floor (a constant CHECK would trip C4127). */
typedef char dpm_idle_is_level_zero[(L(-10) == BC250_DPM_IDLE_LEVEL && BC250_DPM_IDLE_LEVEL == 0u) ? 1 : -1];

/* One tick with the ring's state and the paging node's share named: the idle state is the only rule that reads
 * either of them. */
static unsigned int run_nodes(struct bc250_dpm_governor *g, unsigned int busy, int temp_mc, unsigned int dt,
			      int ring_busy, unsigned int sdma_permille)
{
	struct bc250_dpm_input in = tick(busy, 0, dt);
	unsigned int level;
	in.temperature_mc = temp_mc;
	in.ring_busy = ring_busy;
	in.sdma_permille = sdma_permille;
	level = bc250_dpm_step(g, &in);
	CHECK(level <= g->max_level && level <= g->thermal_cap);
	CHECK(g->thermal_cap >= cap_bottom(g));
	commit_ok(g, level);
	return level;
}

/* The same with an idle paging node, which is what most of the cases below describe. */
static unsigned int run_ring(struct bc250_dpm_governor *g, unsigned int busy, int temp_mc, unsigned int dt,
			     int ring_busy)
{
	return run_nodes(g, busy, temp_mc, dt, ring_busy, 0u);
}

/* One tick with no temperature reading at all. */
static unsigned int run_blind(struct bc250_dpm_governor *g, unsigned int busy, unsigned int dt)
{
	struct bc250_dpm_input in = tick(busy, 60, dt);
	unsigned int level;
	in.temperature_valid = 0;
	level = bc250_dpm_step(g, &in);
	commit_ok(g, level);
	return level;
}

/* A governor with the idle state on, as the KMD configures it from the registry defaults. */
static void idle_init(struct bc250_dpm_governor *g, unsigned int max_level)
{
	init_old(g, max_level);		/* the idle state against the 0.7.212 thermal rules; test_zone has the zone */
	CHECK(bc250_dpm_idle_config(g, BC250_DPM_IDLE_MHZ, BC250_DPM_IDLE_HOLD_MS,
				    BC250_DPM_IDLE_BUSY_PERMILLE) == BC250_DPM_IDLE_OK);
	CHECK(g->idle_on && !g->idle && bc250_dpm_idle_mhz(g) == 500u);
}

/* Quiet ticks; returns the tick (1-based) the state entered on, 0 when it did not. */
static unsigned int quiet_until_idle(struct bc250_dpm_governor *g, unsigned int ticks, int temp_mc)
{
	unsigned int i, entered = 0;
	for (i = 1; i <= ticks; i++) {
		unsigned int level = run_ring(g, 0, temp_mc, 25, 0);
		if (level == g->idle_level && !entered) entered = i;
		/* Until the state enters, nothing may go under the lab floor (the load's own lowest level); the
		 * clock may still be coming down from where the caller left it. */
		if (!entered) CHECK(level >= L(0));
	}
	return entered;
}

static void test_idle(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_tune t;
	unsigned int i, level, wake, hold = BC250_DPM_IDLE_HOLD_MS / 25u;

	/* The setting itself. 0 is "off" and not an error; anything that is not a table clock under the lab
	 * floor, and any hold or share out of range, is refused and leaves the state off. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_config(&g, 0, 0, 0) == BC250_DPM_IDLE_OK && !g.idle_on);
	CHECK(bc250_dpm_idle_mhz(&g) == 0u);
	CHECK(bc250_dpm_idle_config(&g, 1000, 3000, 2) == BC250_DPM_IDLE_CLOCK && !g.idle_on);
	CHECK(bc250_dpm_idle_config(&g, 2000, 3000, 2) == BC250_DPM_IDLE_CLOCK);
	CHECK(bc250_dpm_idle_config(&g, 450, 3000, 2) == BC250_DPM_IDLE_CLOCK);
	CHECK(bc250_dpm_idle_config(&g, 525, 3000, 2) == BC250_DPM_IDLE_CLOCK);	/* not on the 50 MHz grid */
	CHECK(bc250_dpm_idle_config(&g, 550, 3000, 2) == BC250_DPM_IDLE_OK && bc250_dpm_idle_mhz(&g) == 550u);
	CHECK(bc250_dpm_idle_config(&g, 500, BC250_DPM_IDLE_MIN_HOLD_MS - 1u, 2) == BC250_DPM_IDLE_HOLD);
	CHECK(bc250_dpm_idle_config(&g, 500, BC250_DPM_IDLE_MAX_HOLD_MS + 1u, 2) == BC250_DPM_IDLE_HOLD);
	CHECK(bc250_dpm_idle_config(&g, 500, 3000, BC250_DPM_IDLE_MAX_BUSY_PERMILLE + 1u) == BC250_DPM_IDLE_BUSY);
	CHECK(!g.idle_on && bc250_dpm_idle_mhz(&g) == 0u);
	/* Every point under the lab floor is admitted as the idle point, the thermal cap's two included. */
	CHECK(bc250_dpm_idle_config(&g, 900, 3000, 2) == BC250_DPM_IDLE_OK && bc250_dpm_idle_mhz(&g) == 900u);
	CHECK(bc250_dpm_idle_config(&g, 500, BC250_DPM_IDLE_MAX_HOLD_MS, 0) == BC250_DPM_IDLE_OK);

	/* The state off (DpmIdleMHz 0) is 0.7.205 behaviour exactly: ten seconds of a quiet GPU stay at the
	 * lab floor, and nothing of the state moves. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 400u; i++) CHECK(run_ring(&g, 0, 60000, 25, 0) == L(0));
	CHECK(!g.idle && g.idle_entries == 0 && g.idle_exits == 0 && g.idle_total_ms == 0 && g.lowers == 0);

	/* Entry: a quiet window of the hold time, then the idle point, one lowering, the throttle names it. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	CHECK(g.idle && g.idle_entries == 1 && g.idle_exits == 0 && g.lowers == 1);
	CHECK(g.throttle == BC250_DPM_THROTTLE_IDLE && g.level == BC250_DPM_IDLE_LEVEL);
	CHECK(bc250_dpm_level_mhz(g.level) == 500u && bc250_dpm_level_mv(g.level) == BC250_CLOCK_FLOOR_MV);
	/* It stays there, and the time at the point is counted from the tick after the entry (the caller's apply
	 * takes the clock there, so the entry tick itself was not spent at the point). */
	for (i = 0; i < 400u; i++) CHECK(run_ring(&g, 0, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL);
	CHECK(g.idle_total_ms == 400u * 25u && g.idle_entries == 1 && g.lowers == 1);

	/* Exit: one busy tick returns to the lab floor at once, whatever the load would ask for; the governor
	 * goes on from the floor at the next tick (1000 -> 1250 at full load). */
	CHECK(run_ring(&g, 1000, 60000, 25, 0) == L(0));
	CHECK(!g.idle && g.idle_exits == 1 && g.raises == 1);
	CHECK(run_ring(&g, 1000, 60000, 25, 0) == L(5));

	/* The exit threshold is the tick's own share and not the window's admitted mean (0.7.207, review): one
	 * active GRBM sample inside a 25 ms tick is 40 permille, twenty times the 2 permille mean the entry
	 * window admits, so a per-tick exit at the entry threshold left the state at the very frame the mean rule
	 * tolerates. A minute of a static desktop that wakes once per second must hold the point, with one entry,
	 * no exit and one transition of the clock. */
	for (wake = 500u; wake <= 3000u; wake += 500u) {
		unsigned int at_point = 0, ticks = 60000u / 25u, every = wake / 25u;
		idle_init(&g, BC250_DPM_TOP_LEVEL);
		for (i = 1; i <= ticks; i++)
			if (run_ring(&g, (i % every) == 0u ? 1000u / 25u : 0u, 45000, 25, 0) == BC250_DPM_IDLE_LEVEL)
				at_point++;
		CHECK(g.idle && g.idle_entries == 1 && g.idle_exits == 0);
		CHECK(g.raises + g.lowers == 1 && at_point > ticks - 2u * hold);
	}
	/* A tick at the exit share leaves in that tick, even with both rings empty: that is work the ring
	 * accounting cannot see, and half a tick of it is no desktop frame. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	CHECK(run_ring(&g, BC250_DPM_IDLE_EXIT_PERMILLE - 1u, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL && g.idle);
	CHECK(run_ring(&g, BC250_DPM_IDLE_EXIT_PERMILLE, 60000, 25, 0) == L(0) && !g.idle && g.idle_exits == 1);
	/* Between the two thresholds the trailing window decides (0.7.216.6): a share over the admitted entry mean but
	 * under the leave share is work the point serves, and it holds for as long as it lasts. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	for (i = 0; i < 10u * hold; i++)
		CHECK(run_ring(&g, BC250_DPM_IDLE_BUSY_PERMILLE + 50u, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL);
	for (i = 0; i < 10u * hold; i++)
		CHECK(run_ring(&g, BC250_DPM_IDLE_LEAVE_PERMILLE - 1u, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL);
	CHECK(g.idle && g.idle_exits == 0 && g.idle_entries == 1);
	/* A share at the leave share leaves when the window's work reaches it, which for exactly that share is the
	 * window's last tick: not at once and not never. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	for (i = 1; i < hold; i++)
		CHECK(run_ring(&g, BC250_DPM_IDLE_LEAVE_PERMILLE, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL);
	CHECK(run_ring(&g, BC250_DPM_IDLE_LEAVE_PERMILLE, 60000, 25, 0) == L(0));
	CHECK(!g.idle && g.idle_exits == 1 && g.idle_slow_exits == 1 && g.idle_fast_exits == 0);
	/* A higher share spends the window's budget sooner: 200 permille leaves at 150 / 200 of the window. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	for (i = 1; i < hold * BC250_DPM_IDLE_LEAVE_PERMILLE / 200u; i++)
		CHECK(run_ring(&g, 200u, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL);
	CHECK(run_ring(&g, 200u, 60000, 25, 0) == L(0) && g.idle_slow_exits == 1);
	/* The paging node (SDMA0) is work as well, and the GFX ring is empty throughout a transfer on it: no
	 * entry while it runs, and an exit at the first tick that sees it. A single sample of it is tolerated,
	 * exactly as a GFX one is. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 4u * hold; i++) CHECK(run_nodes(&g, 0, 60000, 25, 0, 1000u) == L(0));
	CHECK(!g.idle && g.idle_entries == 0);
	CHECK(quiet_until_idle(&g, 2u * hold, 60000) > 0);
	CHECK(run_nodes(&g, 0, 60000, 25, 0, 1000u) == L(0) && !g.idle && g.idle_exits == 1);
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 1; i < hold; i++) CHECK(run_nodes(&g, 0, 60000, 25, 0, i == 5u ? 40u : 0u) == L(0));
	CHECK(run_ring(&g, 0, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL && g.idle_entries == 1);

	/* A submission with no hardware busy share of its own (a tick waiting on a fence) no longer leaves the state
	 * (0.7.216.6): the point holds while its work fits it, and a submission is not work by itself. Outside the
	 * state the ring still keeps the window from starting, which is the entry rule of 0.7.207, unchanged. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	for (i = 0; i < 400u; i++) CHECK(run_ring(&g, 0, 60000, 25, 1) == BC250_DPM_IDLE_LEVEL);
	CHECK(g.idle && g.idle_exits == 0);
	CHECK(run_ring(&g, 1000, 60000, 25, 1) == L(0) && !g.idle && g.idle_exits == 1 && g.idle_fast_exits == 1);
	for (i = 0; i < 400u; i++) CHECK(run_ring(&g, 0, 60000, 25, 1) == L(0));
	CHECK(!g.idle && g.idle_entries == 1 && g.idle_ms == 0);
	/* With the ring empty again the next full window enters. */
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);

	/* The window is a mean, not a strict zero: one tick of a 40 permille sample (one active GRBM sample of
	 * 25) inside a window still enters, because 40 x 25 / 3000 = 0.33 permille is under the admitted 2. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 1; i < hold; i++) CHECK(run_ring(&g, i == 5u ? 40u : 0u, 60000, 25, 0) == L(0));
	CHECK(run_ring(&g, 0, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL && g.idle_entries == 1);

	/* A window whose mean is too high starts again: a full busy tick every hold time keeps the clock at the
	 * lab floor for as long as that goes on. Once it stops, the state enters within two hold times, which
	 * is the worst case of the rule. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 10u * hold; i++) {
		level = run_ring(&g, (i % hold) == 0u ? 1000u : 0u, 60000, 25, 0);
		CHECK(level >= L(0));
	}
	CHECK(!g.idle && g.idle_entries == 0);
	CHECK(quiet_until_idle(&g, 2u * hold, 60000) > 0);
	CHECK(g.idle && g.idle_entries == 1);

	/* A runtime floor owns the clock while it is set: no idle. Clearing it lets the state run again. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	t = tune(900, 800, 650, 200, L(5));
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	for (i = 0; i < 4u * hold; i++) CHECK(run_ring(&g, 0, 60000, 25, 0) == L(5));
	CHECK(!g.idle && g.idle_entries == 0);
	t.floor_level = BC250_DPM_FLOOR_LEVEL;
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	CHECK(quiet_until_idle(&g, 2u * hold, 60000) > 0 && g.idle);

	/* SetStablePowerState: one steady clock, so no idle, and it leaves the state at once. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	g.stable = 1;
	CHECK(run_ring(&g, 0, 60000, 25, 0) == L(0) && !g.idle && g.throttle == BC250_DPM_THROTTLE_STABLE);
	for (i = 0; i < 4u * hold; i++) CHECK(run_ring(&g, 0, 60000, 25, 0) == L(0));
	CHECK(g.idle_entries == 1 && g.idle_exits == 1);
	g.stable = 0;
	CHECK(quiet_until_idle(&g, 2u * hold, 60000) > 0);

	/* The thermal rules win. At 87 C and above no entry (the hot cap is stepping); a critical reading and a
	 * missing reading keep the clock where those rules put it. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 4u * hold; i++) CHECK(run_ring(&g, 0, 87000, 25, 0) >= BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(!g.idle && g.idle_entries == 0);
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 4u * hold; i++) CHECK(run_ring(&g, 0, 90000, 25, 0) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(!g.idle && g.idle_entries == 0);
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 4u * hold; i++) CHECK(run_blind(&g, 0, 25) == L(0));
	CHECK(!g.idle && g.idle_entries == 0);
	/* A sensor that fails while the clock is at the idle point: out of the state, back to the lab floor,
	 * which is the point the blind rule owns. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	CHECK(run_blind(&g, 0, 25) == L(0) && !g.idle && g.idle_exits == 1);

	/* The exit is not cut by the warm zone or the thermal ramp: at 86 C, above the ramp knee, the clock goes
	 * from 500 MHz to the lab floor in one step, not to 600 MHz. It does not start the ramp's interval
	 * again either, so the first real raise is spaced by the ramp's own timing from the lab floor. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	CHECK(run_ring(&g, 1000, 86000, 25, 0) == L(0) && g.ramp_holds == 0 && g.warm_holds == 0);
	CHECK(g.raise_ms >= BC250_DPM_RAMP_MAX_MS);
	CHECK(run_ring(&g, 1000, 86000, 25, 0) == L(1));

	/* The same for an idle point that is not 500 MHz (0.7.207, review). The exit is immediate because the
	 * state held the clock, not because the clock is under the thermal floor: a configured 800 MHz point, and
	 * the 800 MHz the fallback picks after the firmware refuses 500 MHz, both return to the lab floor in one
	 * tick at 80 C, where the ramp interval is 2.8 s and would otherwise give 900 MHz. */
	for (i = 0; i < 2u; i++) {
		init_old(&g, BC250_DPM_TOP_LEVEL);
		if (i == 0) {
			CHECK(bc250_dpm_idle_config(&g, 800, BC250_DPM_IDLE_HOLD_MS,
						    BC250_DPM_IDLE_BUSY_PERMILLE) == BC250_DPM_IDLE_OK);
		} else {
			CHECK(bc250_dpm_idle_config(&g, 500, BC250_DPM_IDLE_HOLD_MS,
						    BC250_DPM_IDLE_BUSY_PERMILLE) == BC250_DPM_IDLE_OK);
			bc250_dpm_idle_refused(&g);
		}
		CHECK(g.idle_level == BC250_DPM_THERMAL_FLOOR_LEVEL && bc250_dpm_idle_mhz(&g) == 800u);
		CHECK(quiet_until_idle(&g, 2u * hold, 80000) > 0);
		CHECK(g.level == BC250_DPM_THERMAL_FLOOR_LEVEL && g.ramp_holds == 0);
		CHECK(run_ring(&g, 1000, 80000, 25, 1) == L(0));
		CHECK(!g.idle && g.ramp_holds == 0 && g.raise_ms >= BC250_DPM_RAMP_MAX_MS);
	}
	/* The cap's own sub-floor keeps the ramp, though: a cap that walked down to 800 MHz under load comes back
	 * level by level, as it did in 0.7.205, and not in the one tick an idle exit takes (the idle state must
	 * not change that). */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 400u; i++) run_ring(&g, 1000, 88000, 25, 1);
	CHECK(g.level == BC250_DPM_THERMAL_FLOOR_LEVEL && g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL && !g.idle);
	CHECK(run_ring(&g, 1000, 80000, 25, 1) == BC250_DPM_THERMAL_FLOOR_LEVEL);	/* the cap still holds it */
	level = 0;
	for (i = 1; i <= 400u && level < L(0); i++) level = run_ring(&g, 1000, 80000, 25, 1);
	CHECK(level == L(0) && i * 25u > BC250_DPM_RELEASE_STEP_MS && g.ramp_holds > 0);

	/* A reading of 87 C or more while the clock is at the idle point: the thermal cap steps from the lab
	 * floor, never from the idle point (0.7.207, review). A cap at the idle point would hold a loaded GPU at
	 * 500 MHz, a point nothing has measured under load, until the release below 82 C. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	g.cap_ms = 0;					/* the cap moved just now: the hot entry takes its clamp */
	CHECK(run_ring(&g, 0, 87500, 25, 0) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL && g.hot && !g.idle);
	for (i = 0; i < 4000u; i++) level = run_ring(&g, 1000, 85000, 25, 1);
	CHECK(level == BC250_DPM_THERMAL_FLOOR_LEVEL && g.want == L(0));
	/* And with the sub-floor already refused the same entry steps to the lab floor. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	bc250_dpm_subfloor_refused(&g);
	g.cap_ms = 0;
	CHECK(run_ring(&g, 0, 87500, 25, 0) == L(0) && g.thermal_cap == L(0));

	/* The idle point is never above the limits (0.7.207, review): a cap holding a part at 800 MHz wins over a
	 * configured 900 MHz point, so the state lowers the clock and never raises it. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_config(&g, 900, BC250_DPM_IDLE_HOLD_MS, BC250_DPM_IDLE_BUSY_PERMILLE) == BC250_DPM_IDLE_OK);
	for (i = 0; i < 400u; i++) run_ring(&g, 1000, 88000, 25, 1);	/* the cap walks down to 800 MHz */
	CHECK(g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL);
	for (i = 0; i < 8u * hold; i++) {
		level = run_ring(&g, 0, 84000, 25, 0);		/* above RELEASE_MC: the cap holds */
		CHECK(level <= g.thermal_cap);
	}
	CHECK(g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL && level == BC250_DPM_THERMAL_FLOOR_LEVEL);

	/* An exit while the part is critical goes to the thermal floor, not above it. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	CHECK(run_ring(&g, 1000, 90000, 25, 0) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	CHECK(!g.idle && g.throttle == BC250_DPM_THROTTLE_THERMAL_HARD);

	/* The firmware refuses the point: the fallback is 500 MHz, then the thermal floor (800 MHz), then off.
	 * A refused point is not asked for again. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	bc250_dpm_idle_refused(&g);				/* the caller could not apply 500 MHz */
	CHECK(!g.idle && g.idle_refusals == 1 && bc250_dpm_idle_mhz(&g) == 800u);
	CHECK(g.idle_level == BC250_DPM_THERMAL_FLOOR_LEVEL);
	g.level = BC250_DPM_FLOOR_LEVEL;			/* the KMD put the lab floor back */
	CHECK(quiet_until_idle(&g, 2u * hold, 60000) > 0);
	CHECK(g.level == BC250_DPM_THERMAL_FLOOR_LEVEL && g.idle_entries == 2);
	bc250_dpm_idle_refused(&g);				/* 800 MHz refused too: nothing below the floor */
	CHECK(!g.idle && !g.idle_on && g.idle_refusals == 2 && bc250_dpm_idle_mhz(&g) == 0u);
	/* The second step is the thermal floor itself, which the cap asks for with the same two messages: the cap
	 * loses it as well, so no rule tries a point under the lab floor again for this start. */
	CHECK(!g.subfloor_ok && g.subfloor_refusals == 1 && g.thermal_cap >= BC250_DPM_FLOOR_LEVEL);
	for (i = 0; i < 400u; i++) CHECK(run_ring(&g, 1000, 91000, 25, 1) == L(0));
	g.level = BC250_DPM_FLOOR_LEVEL;
	for (i = 0; i < 4u * hold; i++) CHECK(run_ring(&g, 0, 60000, 25, 0) == L(0));
	CHECK(g.idle_entries == 2);

	/* A refused thermal sub-floor takes the idle state with it: the same firmware, the same refusal. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	bc250_dpm_subfloor_refused(&g);
	CHECK(!g.idle && bc250_dpm_idle_mhz(&g) == 0u);
	g.level = BC250_DPM_FLOOR_LEVEL;
	for (i = 0; i < 4u * hold; i++) CHECK(run_ring(&g, 0, 60000, 25, 0) == L(0));
	CHECK(g.idle_entries == 1);

	/* A ceiling below the default changes nothing: the idle point is below every ceiling. The hold and the
	 * admitted share are the setting's, so a 500 ms hold enters after 500 ms. */
	init_old(&g, L(5));
	CHECK(bc250_dpm_idle_config(&g, 500, 500, 2) == BC250_DPM_IDLE_OK);
	for (i = 0; i < 500u / 25u - 1u; i++) CHECK(run_ring(&g, 0, 60000, 25, 0) == L(0));
	CHECK(run_ring(&g, 0, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL && g.max_level == L(5));
	/* A stop or a power transition takes the hardware off the point outside a tick: it counts as an exit, and
	 * the next entry needs a whole quiet window again (the KMD calls this from DpmStop and DpmPause). */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	bc250_dpm_idle_leave(&g);
	CHECK(!g.idle && g.idle_exits == 1 && g.idle_ms == 0 && g.idle_on);
	bc250_dpm_idle_leave(&g);			/* again: no second exit counted */
	CHECK(g.idle_exits == 1);
	g.level = BC250_DPM_FLOOR_LEVEL;		/* the KMD put the lab floor back */
	for (i = 1; i < hold; i++) CHECK(run_ring(&g, 0, 60000, 25, 0) == L(0));
	CHECK(run_ring(&g, 0, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL && g.idle_entries == 2);

	/* The session marker reads the idle point as "not above the floor": nothing to carry into a next start,
	 * and a stop from there is clean. */
	{
		struct bc250_dpm_session s;
		memset(&s, 0, sizeof(s));
		CHECK(bc250_dpm_session_step(&s, BC250_DPM_IDLE_LEVEL, 25) == BC250_DPM_SESSION_NONE);
		s.marked = 1;
		for (i = 0; i < BC250_DPM_SESSION_CLEAR_MS / 25u - 1u; i++)
			CHECK(bc250_dpm_session_step(&s, BC250_DPM_IDLE_LEVEL, 25) == BC250_DPM_SESSION_NONE);
		CHECK(bc250_dpm_session_step(&s, BC250_DPM_IDLE_LEVEL, 25) == BC250_DPM_SESSION_CLEAR);
	}
}

/* The leave share lies above the default entry mean and every admitted leave share under the fast exit's share. */
typedef char dpm_idle_leave_order[(BC250_DPM_IDLE_BUSY_PERMILLE < BC250_DPM_IDLE_LEAVE_PERMILLE &&
				   BC250_DPM_IDLE_MIN_LEAVE_PERMILLE <= BC250_DPM_IDLE_LEAVE_PERMILLE &&
				   BC250_DPM_IDLE_LEAVE_PERMILLE <= BC250_DPM_IDLE_MAX_LEAVE_PERMILLE &&
				   BC250_DPM_IDLE_MAX_LEAVE_PERMILLE < BC250_DPM_IDLE_EXIT_PERMILLE) ? 1 : -1];

/* A small deterministic generator for the traces below (Numerical Recipes' LCG): the same trace on every run. */
static unsigned int trace_rand(unsigned int *seed)
{
	*seed = *seed * 1664525u + 1013904223u;
	return *seed >> 8;
}

/* The idle point as a DPM level with hysteresis (0.7.216.6). The lab record that asked for it: with the desktop
 * composed on our GPU, every DWM frame put work on the GFX ring, the ring rule left the idle point at each one, and
 * the lab monitor showed 500 -> 1000 -> 500 MHz every two seconds at an idle desktop (29 exits in 6.5 minutes when quiet).
 *   1. A desktop: one short frame every 0.5 to 2 s, 1 to 2 ticks of 40 to 160 permille with the ring busy in those
 *      ticks, for 6.5 minutes. Entered once, never left, one transition of the clock.
 *   2. The same desktop from the lab floor with the ring seen in one frame of eight: the entry rule (unchanged) still
 *      finds its quiet window, and from then on the point holds.
 *   3. A game: the first busy tick leaves, whatever the ring says, and the next tick is the load's own raise.
 *   4. A steady 30 % load leaves within one hold time, wherever in the trailing window it starts, ring or not.
 *   5. The setting DpmIdleLeavePermille: its bounds, and that it must be above the admitted entry mean. */
static void test_idle_desktop(void)
{
	struct bc250_dpm_governor g;
	unsigned int i, offset, ticks, frames, at_point, hold = BC250_DPM_IDLE_HOLD_MS / 25u;
	unsigned int seed, next, burst, share;
	const unsigned int minutes65 = 390000u / 25u;	/* 6.5 minutes of ticks */

	/* 1. From the idle point, 6.5 minutes of a waking desktop. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(quiet_until_idle(&g, hold, 45000) == hold);
	seed = 1u;
	next = (500u + trace_rand(&seed) % 1501u) / 25u;
	burst = 0;
	share = 0;
	frames = at_point = 0;
	for (i = 0; i < minutes65; i++) {
		int ring = 0;
		unsigned int busy = 0;
		if (burst) {
			ring = 1;
			busy = share;
			burst--;
		} else if (next-- == 0u) {
			frames++;
			burst = 1u + trace_rand(&seed) % 2u;		/* 1 or 2 ticks */
			share = 40u + trace_rand(&seed) % 121u;		/* 40 to 160 permille */
			ring = 1;
			busy = share;
			burst--;
			next = (500u + trace_rand(&seed) % 1501u) / 25u;
		}
		if (run_ring(&g, busy, 45000, 25, ring) == BC250_DPM_IDLE_LEVEL) at_point++;
	}
	CHECK(frames > 190u);					/* about one frame every 1.25 s */
	CHECK(g.idle && g.idle_entries == 1 && g.idle_exits == 0 && at_point == minutes65);
	CHECK(g.raises == 0 && g.lowers == 1);

	/* 2. From the lab floor. The ring is seen in one frame of eight, which is what a 25 ms tick sampling a 2 ms
	 * frame sees: the entry needs one window with no ring sample and a mean under 2 permille, and then holds. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	seed = 7u;
	next = (500u + trace_rand(&seed) % 1501u) / 25u;
	frames = at_point = 0;
	for (i = 0; i < minutes65; i++) {
		int ring = 0;
		unsigned int busy = 0;
		if (next-- == 0u) {
			frames++;
			busy = 40u;					/* one active sample of the 25 a tick holds */
			ring = (trace_rand(&seed) % 8u) == 0u;
			next = (500u + trace_rand(&seed) % 1501u) / 25u;
		}
		if (run_ring(&g, busy, 45000, 25, ring) == BC250_DPM_IDLE_LEVEL) at_point++;
	}
	CHECK(g.idle && g.idle_entries == 1 && g.idle_exits == 0);
	CHECK(at_point > minutes65 * 9u / 10u && g.raises + g.lowers == 1);

	/* 3. A game from the idle point: the first busy tick returns to the lab floor in that tick, with the ring busy
	 * or not, and the load raises from there at the next tick. A burst on the paging node alone does the same. */
	for (i = 0; i < 3u; i++) {
		idle_init(&g, BC250_DPM_TOP_LEVEL);
		CHECK(quiet_until_idle(&g, hold, 60000) == hold);
		if (i < 2u) CHECK(run_ring(&g, 950, 60000, 25, (int)i) == L(0));
		else CHECK(run_nodes(&g, 0, 60000, 25, 0, 950u) == L(0));
		CHECK(!g.idle && g.idle_exits == 1 && g.idle_fast_exits == 1);
		if (i < 2u) CHECK(run_ring(&g, 950, 60000, 25, 1) > L(0));
	}

	/* 4. A steady 30 % load, started at every tick of the trailing window: it leaves within one hold time, and
	 * through the window rule, not the fast share. */
	for (offset = 0; offset < hold; offset++) {
		int ring = (int)(offset & 1u);
		idle_init(&g, BC250_DPM_TOP_LEVEL);
		CHECK(quiet_until_idle(&g, hold, 60000) == hold);
		for (i = 0; i < offset; i++) CHECK(run_ring(&g, 0, 60000, 25, 0) == BC250_DPM_IDLE_LEVEL);
		for (ticks = 1; ticks <= 2u * hold; ticks++)
			if (run_ring(&g, 300, 60000, 25, ring) != BC250_DPM_IDLE_LEVEL) break;
		CHECK(ticks <= hold && !g.idle && g.idle_slow_exits == 1 && g.idle_fast_exits == 0);
		CHECK(g.level == L(0));
	}

	/* 5. The setting. The default is in place after bc250_dpm_idle_config; the bounds and the entry mean refuse, and a
	 * refusal turns the state off, as every refused idle setting does. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(g.idle_leave_permille == BC250_DPM_IDLE_LEAVE_PERMILLE);
	CHECK(bc250_dpm_idle_set_leave(&g, BC250_DPM_IDLE_MIN_LEAVE_PERMILLE) == BC250_DPM_IDLE_OK && g.idle_on);
	CHECK(bc250_dpm_idle_set_leave(&g, BC250_DPM_IDLE_MAX_LEAVE_PERMILLE) == BC250_DPM_IDLE_OK && g.idle_on);
	CHECK(bc250_dpm_idle_set_leave(&g, BC250_DPM_IDLE_MAX_LEAVE_PERMILLE + 1u) == BC250_DPM_IDLE_LEAVE && !g.idle_on);
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_set_leave(&g, BC250_DPM_IDLE_MIN_LEAVE_PERMILLE - 1u) == BC250_DPM_IDLE_LEAVE && !g.idle_on);
	CHECK(bc250_dpm_idle_config(&g, 500, 3000, 50) == BC250_DPM_IDLE_OK);
	CHECK(bc250_dpm_idle_set_leave(&g, 50) == BC250_DPM_IDLE_LEAVE && !g.idle_on);	/* not above the mean */
	CHECK(bc250_dpm_idle_config(&g, 500, 3000, 50) == BC250_DPM_IDLE_OK);
	CHECK(bc250_dpm_idle_set_leave(&g, 51) == BC250_DPM_IDLE_OK && g.idle_on && g.idle_leave_permille == 51u);
	/* A configured share is the one in force: 250 permille holds a 200 permille load that the default leaves. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_set_leave(&g, 250) == BC250_DPM_IDLE_OK);
	CHECK(quiet_until_idle(&g, hold, 60000) == hold);
	for (i = 0; i < 10u * hold; i++) CHECK(run_ring(&g, 200, 60000, 25, 1) == BC250_DPM_IDLE_LEVEL);
	CHECK(g.idle && g.idle_exits == 0);
}

/* ---- the joint power arm (C62, 0.7.216.7) ------------------------------------------------------- */

typedef char joint_min_is_the_cpu_floor[(BC250_JOINT_MIN_MHZ == 2800u && BC250_JOINT_STEP_MHZ == 200u &&
					 BC250_JOINT_FREE_PERMILLE < BC250_JOINT_BOUND_PERMILLE &&
					 BC250_JOINT_ENGAGE_MS >= 2000u && BC250_JOINT_FREE_MS >= 2000u &&
					 BC250_JOINT_STEP_MS >= BC250_JOINT_ENGAGE_MS &&
					 BC250_JOINT_COOL_MS > BC250_JOINT_STEP_MS) ? 1 : -1];

static struct bc250_joint_input jin(unsigned int busy, int heat, int cool, unsigned int base)
{
	struct bc250_joint_input in;
	memset(&in, 0, sizeof(in));
	in.busy_permille = busy;
	in.heat = heat;
	in.cool = cool;
	in.cpu_ready = 1;
	in.base_mhz = base;
	in.dt_ms = 25;
	return in;
}

/* Ticks of one input until the cap changes, or limit ticks; returns the ticks taken (limit when it did not change). */
static unsigned int joint_until_change(struct bc250_joint *j, const struct bc250_joint_input *in, unsigned int limit)
{
	unsigned int i, before = j->cap_mhz;
	for (i = 1; i <= limit; i++)
		if (bc250_joint_step(j, in) != before) return i;
	return limit;
}

static void test_joint(void)
{
	struct bc250_joint j;
	struct bc250_joint_input in;
	const unsigned int base = 3200u;	/* unit A's recorded baseline (facts M817) */
	const unsigned int engage = BC250_JOINT_ENGAGE_MS / 25u, step = BC250_JOINT_STEP_MS / 25u;
	const unsigned int freeTicks = BC250_JOINT_FREE_MS / 25u, cool = BC250_JOINT_COOL_MS / 25u;
	unsigned int i;

	bc250_joint_init(&j);
	CHECK(j.cap_mhz == 0 && j.reason == BC250_JOINT_FREE);

	/* Bound and hot: nothing for ENGAGE_MS, then base - one step, in the tick that completes it. */
	in = jin(900, 1, 0, base);
	for (i = 1; i < engage; i++) CHECK(bc250_joint_step(&j, &in) == 0 && j.reason == BC250_JOINT_WAIT);
	CHECK(bc250_joint_step(&j, &in) == 3000u && j.reason == BC250_JOINT_CAPPING && j.engages == 1);
	/* Then one step per STEP_MS, down to MIN_MHZ and no further. */
	CHECK(joint_until_change(&j, &in, 10u * step) == step && j.cap_mhz == 2800u);
	CHECK(joint_until_change(&j, &in, 10u * step) == 10u * step && j.cap_mhz == 2800u);
	CHECK(j.reason == BC250_JOINT_HOLD && j.steps_down == 2);

	/* Not bound any more: the whole cap goes after FREE_MS, and a dip shorter than that changes nothing.
	 * Exact FREE_PERMILLE boundary: FREE_PERMILLE holds; FREE_PERMILLE - 1 releases after FREE_MS. */
	in = jin(BC250_JOINT_FREE_PERMILLE, 0, 0, base);
	CHECK(joint_until_change(&j, &in, 10u * freeTicks) == 10u * freeTicks && j.cap_mhz == 2800u && j.free_ms == 0);
	in = jin(BC250_JOINT_FREE_PERMILLE - 1u, 0, 0, base);
	for (i = 1; i < freeTicks; i++) CHECK(bc250_joint_step(&j, &in) == 2800u);
	in = jin(900, 1, 0, base);
	CHECK(bc250_joint_step(&j, &in) == 2800u && j.free_ms == 0);
	in = jin(BC250_JOINT_FREE_PERMILLE - 1u, 0, 0, base);
	CHECK(joint_until_change(&j, &in, 10u * freeTicks) == freeTicks && j.cap_mhz == 0);
	CHECK(j.releases == 1 && j.reason == BC250_JOINT_FREE);

	/* Bound without heat never engages, and neither does heat without a bound GPU (the bound share is exact). */
	in = jin(1000, 0, 0, base);
	CHECK(joint_until_change(&j, &in, 100u * engage) == 100u * engage && j.cap_mhz == 0);
	in = jin(BC250_JOINT_BOUND_PERMILLE - 1u, 1, 0, base);
	CHECK(joint_until_change(&j, &in, 100u * engage) == 100u * engage && j.cap_mhz == 0);
	in = jin(BC250_JOINT_BOUND_PERMILLE, 1, 0, base);
	CHECK(joint_until_change(&j, &in, 100u * engage) == engage && j.cap_mhz == 3000u);
	/* A free-GPU or cleared-heat interruption resets the bound window immediately; a brief dip into the
	 * hysteresis band (FREE_PERMILLE..BOUND_PERMILLE - 1) while still constrained decays bound_ms by dt
	 * instead of wiping it out (so periodic 25 ms DWM preemption bubbles do not starve engagement). */
	bc250_joint_reset(&j);
	CHECK(j.cap_mhz == 0 && j.releases == 2);
	in = jin(900, 1, 0, base);
	for (i = 1; i < engage; i++) (void)bc250_joint_step(&j, &in);
	CHECK(j.bound_ms == (engage - 1u) * 25u);
	in = jin(BC250_JOINT_FREE_PERMILLE - 1u, 1, 0, base);
	CHECK(bc250_joint_step(&j, &in) == 0 && j.bound_ms == 0 && j.reason == BC250_JOINT_FREE);
	in = jin(900, 1, 0, base);
	for (i = 1; i < engage; i++) (void)bc250_joint_step(&j, &in);
	in = jin(900, 0, 0, base);
	CHECK(bc250_joint_step(&j, &in) == 0 && j.bound_ms == 0 && j.reason == BC250_JOINT_FREE);
	/* Hysteresis-band dip while hot: decays by one tick (25 ms) instead of zeroing. */
	in = jin(900, 1, 0, base);
	for (i = 1; i < engage; i++) (void)bc250_joint_step(&j, &in);
	in = jin(BC250_JOINT_BOUND_PERMILLE - 100u, 1, 0, base);
	CHECK(bc250_joint_step(&j, &in) == 0 && j.bound_ms == (engage - 2u) * 25u && j.reason == BC250_JOINT_WAIT);
	/* Exact lower hysteresis boundary (FREE_PERMILLE) also decays instead of resetting to zero. */
	in = jin(BC250_JOINT_FREE_PERMILLE, 1, 0, base);
	CHECK(bc250_joint_step(&j, &in) == 0 && j.bound_ms == (engage - 3u) * 25u && j.reason == BC250_JOINT_WAIT);
	/* Sustaining the hysteresis band drains bound_ms all the way to 0 without underflow or engagement. */
	in = jin(BC250_JOINT_BOUND_PERMILLE - 100u, 1, 0, base);
	for (i = 0; i < engage; i++) CHECK(bc250_joint_step(&j, &in) == 0);
	CHECK(j.bound_ms == 0 && j.reason == BC250_JOINT_FREE);
	/* Same hysteresis-band decay under power_constrained == 1 (heat == 0) on both uncapped and capped paths. */
	{
		struct bc250_joint jp;
		bc250_joint_init(&jp);
		in = jin(900, 0, 0, base);
		in.power_constrained = 1;
		for (i = 1; i < engage; i++) (void)bc250_joint_step(&jp, &in);
		in = jin(BC250_JOINT_FREE_PERMILLE, 0, 0, base);
		in.power_constrained = 1;
		CHECK(bc250_joint_step(&jp, &in) == 0 && jp.bound_ms == (engage - 2u) * 25u && jp.reason == BC250_JOINT_WAIT);
		in = jin(900, 0, 0, base);
		in.power_constrained = 1;
		CHECK(bc250_joint_step(&jp, &in) == 0 && jp.bound_ms == (engage - 1u) * 25u);
		CHECK(bc250_joint_step(&jp, &in) == 3000u && jp.reason == BC250_JOINT_CAPPING);
		for (i = 1; i < step; i++) CHECK(bc250_joint_step(&jp, &in) == 3000u);
		in = jin(BC250_JOINT_FREE_PERMILLE, 0, 1, base);
		in.power_constrained = 1;
		CHECK(bc250_joint_step(&jp, &in) == 3000u && jp.step_ms == (step - 2u) * 25u && jp.cool_ms == 0 &&
		      jp.reason == BC250_JOINT_HOLD);
		/* Sustaining hysteresis band while capped drains step_ms cleanly to 0 without underflow or stepping down. */
		in.dt_ms = 60000u;	/* clamps to BC250_DPM_MAX_DT_MS, testing step_ms <= dt clamp-to-0 */
		for (i = 0; i < 10u; i++) CHECK(bc250_joint_step(&jp, &in) == 3000u && jp.reason == BC250_JOINT_HOLD);
		CHECK(jp.step_ms == 0 && jp.cool_ms == 0);
	}
	/* Periodic preemption-style dips (3 bound ticks @ 85%, 1 hysteresis tick @ 60%) still engage cleanly. */
	{
		unsigned int ticks = 0;
		while (j.cap_mhz == 0 && ticks < 4u * engage) {
			in = jin((ticks % 4u) == 3u ? (BC250_JOINT_BOUND_PERMILLE - 100u) : 850u, 1, 0, base);
			(void)bc250_joint_step(&j, &in);
			ticks++;
		}
		CHECK(j.cap_mhz == 3000u && ticks > engage && ticks < 3u * engage);
	}
	/* Same hysteresis-band decay for step_ms while capped under heat: one 25 ms dip does not reset step_ms or advance cool. */
	in = jin(900, 1, 0, base);
	for (i = 1; i < step; i++) CHECK(bc250_joint_step(&j, &in) == 3000u);
	in = jin(BC250_JOINT_BOUND_PERMILLE - 100u, 1, 1, base);
	CHECK(bc250_joint_step(&j, &in) == 3000u && j.step_ms == (step - 2u) * 25u && j.cool_ms == 0 &&
	      j.reason == BC250_JOINT_HOLD);
	in = jin(900, 1, 0, base);
	CHECK(bc250_joint_step(&j, &in) == 3000u && j.step_ms == (step - 1u) * 25u);
	CHECK(bc250_joint_step(&j, &in) == 2800u && j.reason == BC250_JOINT_CAPPING);

	/* Cool: one step back up per COOL_MS, and the step that reaches base is the release. Bound and neither hot nor
	 * cool holds without a timer. */
	in = jin(900, 0, 0, base);
	CHECK(joint_until_change(&j, &in, 100u * cool) == 100u * cool && j.cap_mhz == 2800u);
	CHECK(j.step_ms == 0 && j.cool_ms == 0 && j.reason == BC250_JOINT_HOLD);
	in = jin(900, 0, 1, base);
	CHECK(joint_until_change(&j, &in, 10u * cool) == cool && j.cap_mhz == 3000u && j.reason == BC250_JOINT_RAISING);
	CHECK(joint_until_change(&j, &in, 10u * cool) == cool && j.cap_mhz == 0 && j.steps_up == 1);
	CHECK(j.releases == 3);

	/* Blind: everything holds, the cap and the timers alike. */
	in = jin(900, 1, 0, base);
	for (i = 0; i < engage / 2u; i++) (void)bc250_joint_step(&j, &in);
	in.blind = 1;
	in.heat = 0;
	for (i = 0; i < 10u * engage; i++) CHECK(bc250_joint_step(&j, &in) == 0 && j.reason == BC250_JOINT_BLIND);
	in = jin(900, 1, 0, base);
	CHECK(joint_until_change(&j, &in, 10u * engage) == engage - engage / 2u);
	in.blind = 1;
	for (i = 0; i < 10u * step; i++) CHECK(bc250_joint_step(&j, &in) == 3000u);

	/* The CPU surface not ready: the cap goes at once, and coming back needs a whole window. */
	in = jin(900, 1, 0, base);
	in.cpu_ready = 0;
	CHECK(bc250_joint_step(&j, &in) == 0 && j.reason == BC250_JOINT_NO_CPU && j.releases == 4);
	in.cpu_ready = 1;
	CHECK(joint_until_change(&j, &in, 10u * engage) == engage);

	/* A base under the cap releases it; a base at MIN_MHZ has no room; 2900 gets the floor as its first cap. */
	in = jin(900, 1, 0, 3000u);
	CHECK(bc250_joint_step(&j, &in) == 0 && j.reason == BC250_JOINT_FREE);
	in = jin(900, 1, 0, BC250_JOINT_MIN_MHZ);
	CHECK(joint_until_change(&j, &in, 10u * engage) == 10u * engage && j.cap_mhz == 0);
	CHECK(j.reason == BC250_JOINT_NO_ROOM);
	in = jin(900, 1, 0, 2900u);
	CHECK(joint_until_change(&j, &in, 10u * engage) == engage && j.cap_mhz == 2800u);
	CHECK(joint_until_change(&j, &in, 10u * step) == 10u * step);
	/* A long tick counts as BC250_DPM_MAX_DT_MS, so a stall cannot jump the windows. */
	bc250_joint_reset(&j);
	in = jin(900, 1, 0, base);
	in.dt_ms = 60000u;
	CHECK(bc250_joint_step(&j, &in) == 0 && bc250_joint_step(&j, &in) == 3000u);

	/* Random inputs, ready and a fixed base: the cap is 0 or inside MIN..base - STEP, a lowering only ever follows a
	 * bound and hot tick, a raise a cool one, a release a free one or a cool one, and two changes are never closer
	 * than the shortest window (ENGAGE_MS and FREE_MS). */
	{
		unsigned int seed = 12345u, last = 0, changes = 0, sinceChange = 1000000u, minGap = 1000000u;
		bc250_joint_init(&j);
		for (i = 0; i < 2000000u; i++) {
			unsigned int r, cap;
			seed = seed * 1103515245u + 12345u;
			r = seed >> 8;
			in = jin((r % 4u == 0u) ? (BC250_JOINT_FREE_PERMILLE - 50u)
					       : (r % 4u == 1u) ? ((BC250_JOINT_FREE_PERMILLE + BC250_JOINT_BOUND_PERMILLE) / 2u)
								: 920u,
				 (r >> 3) % 3u == 0u, 0, base);
			in.cool = !in.heat && (r >> 5) % 2u == 0u;
			/* Inputs stay put for a while, as a scene does: a fresh draw every 1..8 s. */
			{
				unsigned int k, hold = 40u + (r >> 9) % 280u;
				for (k = 0; k < hold && i < 2000000u; k++, i++) {
					cap = bc250_joint_step(&j, &in);
					sinceChange += 25u;
					CHECK(cap == 0 || (cap >= BC250_JOINT_MIN_MHZ && cap <= base - BC250_JOINT_STEP_MHZ));
					if (cap != last) {
						if (cap && (cap < last || !last)) CHECK(in.busy_permille >= BC250_JOINT_BOUND_PERMILLE && in.heat);
						if (cap > last && last) CHECK(in.cool);
						if (!cap) CHECK(in.busy_permille < BC250_JOINT_FREE_PERMILLE || in.cool);
						if (sinceChange < minGap) minGap = sinceChange;
						sinceChange = 0;
						changes++;
						last = cap;
					}
				}
			}
		}
		CHECK(changes > 1000u && minGap >= BC250_JOINT_ENGAGE_MS);
		printf("joint arm fuzz: %u cap changes, the closest two %u ms apart, %u engages %u releases\n", changes,
		       minGap, j.engages, j.releases);
	}
}

/* The arm's inputs out of the governor: heat, cool and blind as bc250_joint_read derives them. */
static void test_joint_read(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_input in;
	struct bc250_joint_input out;
	const unsigned int ceiling = (unsigned int)bc250_dpm_level_of(1500);

	bc250_dpm_init(&g, ceiling);
	g.avg_permille = 900;
	in = tick(900, 80, 25);
	bc250_joint_read(&g, &in, &out);
	CHECK(out.busy_permille == 900 && !out.heat && out.cool && !out.blind && out.dt_ms == 25);
	in.temperature_mc = 81000;		/* at the cool line: not cool, and not hot either */
	bc250_joint_read(&g, &in, &out);
	CHECK(!out.heat && !out.cool);
	in.temperature_mc = 80999;
	bc250_joint_read(&g, &in, &out);
	CHECK(out.cool);
	/* The soft zone and an 87 C episode are heat at any reading. */
	g.zone = 1;
	bc250_joint_read(&g, &in, &out);
	CHECK(out.heat && !out.cool);
	g.zone = 0;
	g.hot = 1;
	bc250_joint_read(&g, &in, &out);
	CHECK(out.heat && !out.cool);
	g.hot = 0;
	/* A lowered cap: heat at or above the soft-release threshold (83 C by default), the release at work under it. */
	g.thermal_cap = ceiling - 1u;
	in.temperature_mc = (int)BC250_DPM_HOT_MC - (int)g.tune.soft_delta_mc;
	bc250_joint_read(&g, &in, &out);
	CHECK(out.heat && !out.cool);
	in.temperature_mc -= 1;
	bc250_joint_read(&g, &in, &out);
	CHECK(!out.heat && !out.cool);
	in.temperature_mc = 70000;
	bc250_joint_read(&g, &in, &out);
	CHECK(!out.heat && !out.cool);		/* a lowered cap is never cool */
	/* With the soft release off, the hot cap's own release threshold. */
	g.tune.soft_delta_mc = 0;
	in.temperature_mc = BC250_DPM_RELEASE_MC;
	bc250_joint_read(&g, &in, &out);
	CHECK(out.heat);
	in.temperature_mc = BC250_DPM_RELEASE_MC - 1;
	bc250_joint_read(&g, &in, &out);
	CHECK(!out.heat);
	g.thermal_cap = ceiling;
	/* A thermal throttle is heat; the other throttles are not. */
	g.throttle = BC250_DPM_THROTTLE_THERMAL_WARM;
	bc250_joint_read(&g, &in, &out);
	CHECK(out.heat);
	g.throttle = BC250_DPM_THROTTLE_THERMAL_ZONE;
	bc250_joint_read(&g, &in, &out);
	CHECK(out.heat);
	g.throttle = BC250_DPM_THROTTLE_MAX_SETTING;
	bc250_joint_read(&g, &in, &out);
	CHECK(!out.heat);
	g.throttle = BC250_DPM_THROTTLE_THERMAL_RAMP;	/* the ramp slows raises from 70 C: not a held clock */
	bc250_joint_read(&g, &in, &out);
	CHECK(!out.heat);
	/* No reading: blind, never hot and never cool, whatever the governor's state says. */
	g.zone = 1;
	in.temperature_valid = 0;
	bc250_joint_read(&g, &in, &out);
	CHECK(out.blind && !out.heat && !out.cool);
	in.temperature_valid = 1;
	in.dt_ms = 60000;
	bc250_joint_read(&g, &in, &out);
	CHECK(out.dt_ms == BC250_DPM_MAX_DT_MS);
}

/* The arm on the governor, closed loop on the GPU clock, over recorded Tctl readings at a bound GPU: session 436
 * (BD-087, 89.2 C) must engage it, and only once the governor's clock was held by heat; the cool segment of the same
 * session must never engage it. The readings are replayed as recorded, so the CPU cap has no effect on them: this
 * shows when the arm acts, not what it buys. */
static void joint_replay(const char *name, const short *deci, unsigned int n, unsigned int *engages, int *first_mc)
{
	struct bc250_dpm_governor g;
	struct bc250_joint j;
	const unsigned int ceiling = (unsigned int)bc250_dpm_level_of(1500);
	unsigned int i, k, steps = 0;

	*first_mc = 0;
	bc250_dpm_init(&g, ceiling);
	g.level = ceiling;
	g.thermal_cap = ceiling;
	bc250_joint_init(&j);
	for (i = 0; i < n; i++) {
		for (k = 0; k < 40u; k++) {
			struct bc250_dpm_input in = tick(950, 0, 25);
			struct bc250_joint_input ji;
			unsigned int before = j.cap_mhz, level;
			in.temperature_mc = deci[i] * 100;
			in.ring_busy = 1;
			level = bc250_dpm_step(&g, &in);
			commit_ok(&g, level);
			bc250_joint_read(&g, &in, &ji);
			ji.cpu_ready = 1;
			ji.base_mhz = 3200u;
			(void)bc250_joint_step(&j, &ji);
			if (j.cap_mhz != before) steps++;
			if (!before && j.cap_mhz && !*first_mc) *first_mc = deci[i] * 100;
		}
	}
	*engages = j.engages;
	printf("joint replay %-10s %4u samples: %u engages, %u cap changes, %u down %u up %u releases, first at %d mC\n",
	       name, n, j.engages, steps, j.steps_down, j.steps_up, j.releases, *first_mc);
}

static void test_joint_traces(void)
{
	unsigned int engages;
	int first;
	joint_replay("436", zone_trace_436, (unsigned int)(sizeof(zone_trace_436) / sizeof(zone_trace_436[0])),
		     &engages, &first);
	CHECK(engages > 0u && first >= 83000);
	joint_replay("436 cool", zone_flat_436, (unsigned int)(sizeof(zone_flat_436) / sizeof(zone_flat_436[0])),
		     &engages, &first);
	CHECK(engages == 0u);
}

/* ---- the compute threshold set (BD-127) ------------------------------------------------------ */

/* The measured case. On unit A a 1.7B model generating through HIP held 57.9 % GPU busy at 1000 MHz and
 * 47.2 % at 2000 MHz, and ran 31 % faster at the higher clock: the share says nothing about the headroom,
 * because each token waits on the CPU. The graphics thresholds raise at 900 permille and never fired.
 * The compute set's three numbers, as constants, so a change to them has to come past this line. */
typedef char dpm_compute_set_ordered[(BC250_DPM_COMPUTE_DOWN_PERMILLE < BC250_DPM_COMPUTE_TARGET_PERMILLE &&
				      BC250_DPM_COMPUTE_TARGET_PERMILLE < BC250_DPM_COMPUTE_UP_PERMILLE &&
				      BC250_DPM_COMPUTE_UP_PERMILLE < BC250_DPM_UP_PERMILLE &&
				      BC250_DPM_COMPUTE_UP_PERMILLE >= BC250_DPM_TUNE_MIN_PERMILLE &&
				      BC250_DPM_COMPUTE_DOWN_PERMILLE >= BC250_DPM_TUNE_MIN_PERMILLE) ? 1 : -1];

/* One tick with or without compute work, everything else as run_mc. */
static unsigned int run_compute(struct bc250_dpm_governor *g, unsigned int busy, int temp_mc, unsigned int dt,
				unsigned int work)
{
	struct bc250_dpm_input in = tick(busy, 0, dt);
	unsigned int level;
	in.temperature_mc = temp_mc;
	in.compute_work = work;
	level = bc250_dpm_step(g, &in);
	CHECK(level <= g->max_level && level <= g->thermal_cap);
	CHECK(g->thermal_cap >= cap_bottom(g));
	commit_ok(g, level);
	return level;
}

static void test_compute(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_compute c;
	unsigned int i, level;

	/* The defaults: on, the three numbers of the envelope, and legal under the governor's own rules for
	 * every ceiling a start can have. */
	bc250_dpm_compute_default(&c);
	CHECK(c.on == 1 && c.up_permille == BC250_DPM_COMPUTE_UP_PERMILLE &&
	      c.target_permille == BC250_DPM_COMPUTE_TARGET_PERMILLE &&
	      c.down_permille == BC250_DPM_COMPUTE_DOWN_PERMILLE);
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(g.compute.on == 1 && g.compute_set == 0 && g.compute_work == 0u);
	for (i = BC250_DPM_FLOOR_LEVEL; i <= BC250_DPM_TOP_LEVEL; i++) {
		struct bc250_dpm_tune t;
		bc250_dpm_tune_default(&t);
		if (t.floor_level > i) t.floor_level = i;
		CHECK(bc250_dpm_compute_check(&c, &t, i) == BC250_DPM_TUNE_OK);
	}

	/* Selection. 58 % at the lab floor is under the graphics raise threshold, so with no compute work
	 * the clock stays where it is - which is what the lab measured (BD-127). */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 200; i++) CHECK(run_compute(&g, 579, 60000, 25, 0) == L(0));
	CHECK(g.raises == 0 && g.compute_set == 0 && g.compute_entries == 0u && g.compute_ticks == 0u);
	CHECK(g.throttle == BC250_DPM_THROTTLE_NONE);

	/* The same share with compute work: the compute set raises to 1950 MHz in one tick
	 * (1000 MHz x 579 / 300 = 1930 MHz -> 1950 MHz on the 50 MHz grid, L(19)). */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_compute(&g, 579, 60000, 25, 1) == L(19));
	CHECK(g.compute_set == 1 && g.compute_entries == 1u && g.compute_ticks == 1u && g.compute_work == 1u);
	/* And it holds there at 380 permille (between compute down 200 and up 400). */
	for (i = 0; i < 400; i++) CHECK(run_compute(&g, 380, 60000, 25, 1) == L(19));
	CHECK(g.lowers == 0 && g.raises == 1 && g.compute_ticks == 401u);
	/* Every value but zero is one state, not a stronger one; and the end of the work gives the graphics
	 * thresholds back without any step of its own. */
	CHECK(run_compute(&g, 380, 60000, 25, 4) == L(19));
	CHECK(g.compute_entries == 1u && g.compute_set == 1);
	CHECK(run_compute(&g, 380, 60000, 25, 0) == L(19));
	CHECK(g.compute_set == 0 && g.compute_work == 0u);
	/* With the clock already near the top, the graphics thresholds take it back down: 38 % is under their
	 * 650 permille, so the average falls and the level steps. */
	for (i = 0; i < 40; i++) level = run_compute(&g, 380, 60000, 25, 0);
	CHECK(level < L(19) && g.lowers > 0u);

	/* DpmComputeProfile 0: the set exists and is never selected, which is 0.7.216.7 behaviour exactly. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	bc250_dpm_compute_default(&c);
	c.on = 0;
	CHECK(bc250_dpm_set_compute(&g, &c) == BC250_DPM_TUNE_OK && g.compute.on == 0);
	for (i = 0; i < 200; i++) CHECK(run_compute(&g, 579, 60000, 25, 2) == L(0));
	CHECK(g.compute_set == 0 && g.compute_ticks == 0u && g.raises == 0);
	CHECK(bc250_dpm_compute_on(&g) == 0);

	/* A quiet GPU with compute work reported still goes to the idle point. The set lowers the raise threshold and nothing else. */
	idle_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 1, level = L(0); i <= 400 && level != g.idle_level; i++)
		level = run_compute(&g, 0, 60000, 25, 1);
	CHECK(level == g.idle_level && g.idle == 1 && g.idle_entries == 1u);
	CHECK(bc250_dpm_compute_on(&g) == 1);		/* the work is still reported while the clock is at 500 MHz */
	/* And the first real work leaves the point as it always did. */
	CHECK(run_compute(&g, 900, 60000, 25, 1) > g.idle_level && g.idle == 0 && g.idle_fast_exits == 1u);

	/* Thermal first, every rule. A hot part is held by the cap whatever the compute set asks for. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(10);
	level = run_compute(&g, 579, 87000, 25, 1);	/* the hot cap's entry: one step below the running clock */
	CHECK(level <= L(9) && g.hot == 1 && g.thermal_cap <= L(9));
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT || g.throttle == BC250_DPM_THROTTLE_THERMAL_WARM);
	for (i = 0; i < 400; i++) level = run_compute(&g, 1000, 87500, 25, 1);
	CHECK(level == BC250_DPM_THERMAL_FLOOR_LEVEL && g.thermal_cap == BC250_DPM_THERMAL_FLOOR_LEVEL);	/* down to 800 MHz, the thermal floor */
	/* The critical rule, and a tick with no reading at all. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	g.level = BC250_DPM_TOP_LEVEL;
	CHECK(run_compute(&g, 579, 90000, 25, 1) == BC250_DPM_THERMAL_FLOOR_LEVEL);
	init_old(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(6);
	{
		struct bc250_dpm_input in = tick(579, 60, 25);
		in.temperature_valid = 0;
		in.compute_work = 1;
		CHECK(bc250_dpm_step(&g, &in) == L(0));
	}
	/* The warm zone: at and above the warm threshold no raise happens, whichever set asked for it. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(2);
	CHECK(run_compute(&g, 579, BC250_DPM_WARM_MC, 25, 1) <= L(2));
	CHECK(g.warm_holds > 0u || g.hot == 1);
	/* The soft zone of the default rules holds the clock as well, from its own threshold up. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(2);
	CHECK(run_compute(&g, 579, bc250_dpm_zone_mc(&g.tune), 25, 1) <= L(2));
	/* The ceiling of the start. */
	bc250_dpm_init(&g, L(2));
	CHECK(run_compute(&g, 579, 60000, 25, 1) == L(2));
	CHECK(g.throttle == BC250_DPM_THROTTLE_MAX_SETTING);
	/* SetStablePowerState pins the lab floor against the compute set too. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.stable = 1;
	CHECK(run_compute(&g, 579, 60000, 25, 1) == L(0));
	CHECK(g.throttle == BC250_DPM_THROTTLE_STABLE);

	/* A runtime floor still lifts the request, and the compute set still raises above it. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	{
		struct bc250_dpm_tune t = g.tune;
		t.floor_level = L(4);
		CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	}
	CHECK(run_compute(&g, 0, 60000, 25, 1) == L(4) && g.floor_ticks > 0u);
	CHECK(run_compute(&g, 579, 60000, 25, 1) == BC250_DPM_TOP_LEVEL);
	/* The floor also keeps the idle state off while it is set, with or without a compute context. */
	CHECK(g.idle == 0);

	/* Refusals. Every one leaves the set that was in force, so a bad registry value costs the governor
	 * nothing. The error numbers are bc250_dpm_tune_check's own: one enum for both sets. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	bc250_dpm_compute_default(&c);
	c.up_permille = BC250_DPM_TUNE_MIN_PERMILLE - 1u;
	CHECK(bc250_dpm_set_compute(&g, &c) == BC250_DPM_TUNE_RANGE);
	bc250_dpm_compute_default(&c);
	c.up_permille = BC250_DPM_TUNE_MAX_PERMILLE + 1u;
	CHECK(bc250_dpm_set_compute(&g, &c) == BC250_DPM_TUNE_RANGE);
	bc250_dpm_compute_default(&c);
	c.down_permille = c.target_permille;
	CHECK(bc250_dpm_set_compute(&g, &c) == BC250_DPM_TUNE_ORDER);
	bc250_dpm_compute_default(&c);
	c.target_permille = c.up_permille;
	CHECK(bc250_dpm_set_compute(&g, &c) == BC250_DPM_TUNE_ORDER);
	/* Invariant 1: a one-step lowering that could land at or above the raise threshold. */
	c.on = 1; c.up_permille = 400u; c.target_permille = 390u; c.down_permille = 380u;
	CHECK(bc250_dpm_set_compute(&g, &c) == BC250_DPM_TUNE_LOWERING);
	/* The governor kept its defaults through all of that, and still behaves as the measured case asks. */
	CHECK(g.compute.on == 1 && g.compute.up_permille == BC250_DPM_COMPUTE_UP_PERMILLE &&
	      g.compute.target_permille == BC250_DPM_COMPUTE_TARGET_PERMILLE &&
	      g.compute.down_permille == BC250_DPM_COMPUTE_DOWN_PERMILLE);
	CHECK(run_compute(&g, 579, 60000, 25, 1) == L(19));

	/* The switch is not refused with the thresholds (BD-127 review). One registry key carries both, so an
	 * operator who writes DpmComputeProfile 0 to bisect a regression, and a bad threshold beside it, must
	 * get the graphics thresholds: the opposite would hold a default-on power policy on against an explicit
	 * off. The three numbers still keep the values that passed, which is what the KMD logs. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	bc250_dpm_compute_default(&c);
	c.on = 0;
	c.up_permille = BC250_DPM_TUNE_MAX_PERMILLE + 1u;
	CHECK(bc250_dpm_set_compute(&g, &c) == BC250_DPM_TUNE_RANGE);
	CHECK(g.compute.on == 0 && g.compute.up_permille == BC250_DPM_COMPUTE_UP_PERMILLE);
	CHECK(bc250_dpm_compute_on(&g) == 0);
	for (i = 0; i < 200; i++) CHECK(run_compute(&g, 579, 60000, 25, 2) == L(0));
	CHECK(g.compute_set == 0 && g.compute_ticks == 0u && g.raises == 0);
	/* And the same way round: a refused triple beside an explicit 1 turns the set on with the defaults. */
	bc250_dpm_compute_default(&c);
	c.on = 1;
	c.down_permille = c.target_permille;
	CHECK(bc250_dpm_set_compute(&g, &c) == BC250_DPM_TUNE_ORDER);
	CHECK(g.compute.on == 1 && g.compute.down_permille == BC250_DPM_COMPUTE_DOWN_PERMILLE);
	CHECK(run_compute(&g, 579, 60000, 25, 1) == L(19) && g.compute_set == 1);

	/* A compute load that needs a fixed amount of work per second settles, as the graphics one does: the
	 * set went through the same invariants, so no demand may oscillate between two levels. */
	for (i = 300; i <= 2400; i += 10) {
		struct bc250_dpm_governor h;
		unsigned int k, changes = 0, last = 0, lvl = 0;
		bc250_dpm_init(&h, BC250_DPM_TOP_LEVEL);
		for (k = 0; k < 2000; k++) {
			unsigned int mhz = bc250_dpm_level_mhz(h.level);
			unsigned int busy = i >= mhz ? 1000u : i * 1000u / mhz;
			lvl = run_compute(&h, busy, 60000, 25, 1);
			if (k >= 1000 && lvl != last) changes++;
			last = lvl;
		}
		CHECK(changes == 0);
	}
}

/* ---- BD-281: the rate rule and the high-clock zone ---------------------------------------------- */

/* The release default as the KMD starts it: bc250_dpm_init, then the four catalog defaults. */
static void burst_init(struct bc250_dpm_governor *g, unsigned int max_level)
{
	bc250_dpm_init(g, max_level);
	CHECK(bc250_dpm_burst_config(g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC,
				     BC250_DPM_HIGH_ZONE_MHZ) == BC250_DPM_BURST_OK);
}

static void test_burst_config(void)
{
	struct bc250_dpm_governor g;
	const unsigned int l1800 = (unsigned int)bc250_dpm_level_of(1800);
	const unsigned int ldef = (unsigned int)bc250_dpm_level_of(BC250_DPM_HIGH_ZONE_MHZ);

	/* bc250_dpm_init leaves both rules off, so every case before BD-281 runs the rules it was written for. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(g.rate_mc_per_s == 0u && g.high_mc == 0u && g.rate_steps == 0u && g.high_steps == 0u);
	CHECK(bc250_dpm_burst_config(&g, 1500u, 80000u, 80000u, 1800u) == BC250_DPM_BURST_OK);
	CHECK(g.rate_mc_per_s == 1500u && g.rate_from_mc == 80000u && g.high_mc == 80000u && g.high_level == l1800);
	/* 0 turns a rule off and is not an error. */
	CHECK(bc250_dpm_burst_config(&g, 0u, 80000u, 0u, 1800u) == BC250_DPM_BURST_OK);
	CHECK(g.rate_mc_per_s == 0u && g.high_mc == 0u);
	/* A refused value gives that rule its default and keeps it on: only an explicit 0 removes a safety rule. */
	CHECK(bc250_dpm_burst_config(&g, 100u, 80000u, 80000u, 1800u) == BC250_DPM_BURST_RATE);
	CHECK(g.rate_mc_per_s == BC250_DPM_RATE_MC_PER_S);
	CHECK(bc250_dpm_burst_config(&g, 20000u, 80000u, 80000u, 1800u) == BC250_DPM_BURST_RATE);
	CHECK(g.rate_mc_per_s == BC250_DPM_RATE_MC_PER_S);
	CHECK(bc250_dpm_burst_config(&g, 1500u, 60000u, 80000u, 1800u) == BC250_DPM_BURST_FROM);
	CHECK(g.rate_from_mc == BC250_DPM_RATE_FROM_MC);
	CHECK(bc250_dpm_burst_config(&g, 1500u, 87000u, 80000u, 1800u) == BC250_DPM_BURST_FROM);
	CHECK(bc250_dpm_burst_config(&g, 1500u, 80000u, 90000u, 1800u) == BC250_DPM_BURST_HIGH);
	CHECK(g.high_mc == BC250_DPM_HIGH_ZONE_MC);
	CHECK(bc250_dpm_burst_config(&g, 1500u, 80000u, 60000u, 1800u) == BC250_DPM_BURST_HIGH);
	CHECK(bc250_dpm_burst_config(&g, 1500u, 80000u, 80000u, 1825u) == BC250_DPM_BURST_HIGH_MHZ);
	CHECK(g.high_level == ldef);
	CHECK(bc250_dpm_burst_config(&g, 1500u, 80000u, 80000u, 1850u) == BC250_DPM_BURST_OK);
	CHECK(g.high_level == (unsigned int)bc250_dpm_level_of(1850));
	CHECK(bc250_dpm_burst_config(&g, 1500u, 80000u, 80000u, 900u) == BC250_DPM_BURST_HIGH_MHZ);
	CHECK(g.high_level == ldef);
	/* The first refusal is the one reported; every refused value still gets its default. */
	CHECK(bc250_dpm_burst_config(&g, 1u, 1u, 1u, 1u) == BC250_DPM_BURST_RATE);
	CHECK(g.rate_mc_per_s == BC250_DPM_RATE_MC_PER_S && g.rate_from_mc == BC250_DPM_RATE_FROM_MC &&
	      g.high_mc == BC250_DPM_HIGH_ZONE_MC && g.high_level == ldef);
	/* An overclock clock is a valid level; the zone then acts only above it. */
	CHECK(bc250_dpm_burst_config(&g, 1500u, 80000u, 80000u, 2200u) == BC250_DPM_BURST_OK);
	CHECK(g.high_level == (unsigned int)bc250_dpm_level_of(2200));
}

/* A uniform noise of +-amp mC from a fixed seed, the shape plant367_ex uses. */
static int burst_noise(unsigned int *seed, int amp)
{
	*seed = *seed * 1103515245u + 12345u;
	return (int)((*seed >> 16) % (unsigned int)(2 * amp + 1)) - amp;
}

/* The fit itself: a straight rise reads its own slope, a flat noisy die and a single jump of one reading stay under
 * the threshold, and a sensor gap makes the rate unavailable instead of stale. */
static void test_burst_rate_fit(void)
{
	struct bc250_dpm_governor g;
	unsigned int i, seed = 281u;
	int ok, rate, worst = 0;

	burst_init(&g, BC250_DPM_TOP_LEVEL);
	rate = bc250_dpm_rate_mc_per_s(&g, &ok);
	CHECK(!ok && rate == 0);
	for (i = 0; i < 200u; i++) run_mc(&g, 0, 70000 + (int)(i * 50u), 25);	/* 2.0 C/s */
	rate = bc250_dpm_rate_mc_per_s(&g, &ok);
	CHECK(ok && rate >= 1950 && rate <= 2050);
	/* Ten minutes at 85 C with +-0.5 C on every reading. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 24000u; i++) {
		run_mc(&g, 0, 85000 + burst_noise(&seed, 500), 25);
		rate = bc250_dpm_rate_mc_per_s(&g, &ok);
		if (ok && rate > worst) worst = rate;
	}
	printf("burst281 rate fit: flat 85 C +-0.5 C, highest rate %d mC/s in 10 min\n", worst);
	CHECK(worst > 0 && worst < (int)BC250_DPM_RATE_MC_PER_S);
	/* One reading jumps by 1 C and stays there. No fit over 1 s tells it from a rise: it reads about 1.5 C/s while the
	 * jump is near the middle of the window. The confirmation time is what keeps it from a rate step: at the 1.5 C/s
	 * threshold it passes for a tick or two, not for 250 ms. */
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = BC250_DPM_TOP_LEVEL;
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, 0u, 1800u) ==
	      BC250_DPM_BURST_OK);
	worst = 0;
	for (i = 0; i < 400u; i++) {
		run_busy_mc(&g, 950, i < 200u ? 84000 : 85000, 25);
		rate = bc250_dpm_rate_mc_per_s(&g, &ok);
		if (ok && rate > worst) worst = rate;
	}
	printf("burst281 rate fit: a 1 C jump of one reading, highest rate %d mC/s, %u rate steps\n", worst, g.rate_steps);
	CHECK(worst >= 1300 && worst <= 1600 && g.rate_steps == 0u);
	/* Three seconds without a reading: the newest slots are too old for the window. */
	for (i = 0; i < 120u; i++) {
		struct bc250_dpm_input in = tick(0, 85, 25);
		in.temperature_valid = 0;
		(void)bc250_dpm_step(&g, &in);
	}
	rate = bc250_dpm_rate_mc_per_s(&g, &ok);
	CHECK(!ok && rate == 0);
}

/* The rate rule on its own (the high-clock zone off): a rise of 3 C/s from 84 C at 2000 MHz. */
static void test_burst_rate(void)
{
	struct bc250_dpm_governor g;
	const unsigned int top = BC250_DPM_TOP_LEVEL;
	unsigned int i, first_ms = ~0u, second_ms = ~0u;

	bc250_dpm_init(&g, top);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, 0u, 1800u) ==
	      BC250_DPM_BURST_OK);
	g.level = top;
	for (i = 0; i < 240u; i++) run_busy_mc(&g, 950, 84000, 25);
	CHECK(g.thermal_cap == top && g.level == top && g.rate_steps == 0u);
	for (i = 1; i <= 100u; i++) {		/* 2.5 s: 84.0 -> 91.5 C would be the die with no rule */
		unsigned int steps = g.rate_steps;
		run_busy_mc(&g, 950, 84000 + (int)(i * 75u), 25);
		if (g.rate_steps > steps) {
			if (steps == 0u) {
				first_ms = i * 25u;
				/* BC250_DPM_RATE_LEVELS from the running clock at once, and the backstop's own timer untouched. */
				CHECK(g.thermal_cap == top - BC250_DPM_RATE_LEVELS && g.rate_cap_from == top);
				CHECK(g.cap_ms >= g.tune.hot_step_ms);
				CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_ZONE);
			} else if (steps == 1u) second_ms = i * 25u;
		}
		if (84000 + (int)(i * 75u) >= BC250_DPM_CRITICAL_MC) break;
	}
	printf("burst281 rate rule: 3 C/s from 84 C at 2000 MHz, first step at %u ms, second at %u ms, cap %u MHz\n",
	       first_ms, second_ms, bc250_dpm_level_mhz(g.thermal_cap));
	CHECK(first_ms <= 1000u);
	CHECK(second_ms != ~0u && second_ms - first_ms >= BC250_DPM_RATE_STEP_MS && second_ms - first_ms <= 1100u);

	/* The rule never takes the cap under the lab floor: from 1100 MHz (L(2)) one step goes to 1000 MHz and stops there. The
	 * rise ends at 84 C, under the soft zone's lead, so only the rate rule moves the cap. */
	bc250_dpm_init(&g, L(2));
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, 0u, 1800u) ==
	      BC250_DPM_BURST_OK);
	g.level = L(2);
	for (i = 0; i < 240u; i++) run_busy_mc(&g, 950, 79000, 25);
	for (i = 1; i <= 100u; i++) {
		run_busy_mc(&g, 950, 79000 + (int)(i * 50u), 25);	/* 2 C/s to 84 C */
		CHECK(g.thermal_cap >= L(0));
	}
	CHECK(g.rate_steps >= 1u && g.thermal_cap == L(0) && g.rate_levels == 2u);

	/* Under 80 C nothing: a rise of 3 C/s from 70 C to 79.9 C. */
	bc250_dpm_init(&g, top);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, 0u, 1800u) ==
	      BC250_DPM_BURST_OK);
	g.level = top;
	for (i = 0; i < 240u; i++) run_busy_mc(&g, 950, 70000, 25);
	for (i = 1; i <= 132u; i++) run_busy_mc(&g, 950, 70000 + (int)(i * 75u), 25);
	CHECK(g.rate_steps == 0u && g.thermal_cap == top);

	/* An idle GPU: the same rise, no work on any engine. The zone's work gate holds the rate rule as well. */
	bc250_dpm_init(&g, top);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, 0u, 1800u) ==
	      BC250_DPM_BURST_OK);
	for (i = 0; i < 240u; i++) run_mc(&g, 0, 80000, 25);
	for (i = 1; i <= 60u; i++) run_mc(&g, 0, 80000 + (int)(i * 75u), 25);
	CHECK(g.rate_steps == 0u);

	/* The soft zone off (DpmThermalZone 0) is the 0.7.212 rule set of a bisect: no rate rule either. */
	init_old(&g, top);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC,
				     BC250_DPM_HIGH_ZONE_MHZ) == BC250_DPM_BURST_OK);
	g.level = top;
	for (i = 0; i < 240u; i++) run_busy_mc(&g, 950, 84000, 25);
	for (i = 1; i <= 30u; i++) run_busy_mc(&g, 950, 84000 + (int)(i * 75u), 25);
	CHECK(g.rate_steps == 0u && g.high_steps == 0u);
}

/* The high-clock zone on its own (the rate rule off). */
static void test_burst_high_zone(void)
{
	struct bc250_dpm_governor g;
	const unsigned int top = BC250_DPM_TOP_LEVEL, high = (unsigned int)bc250_dpm_level_of(1800);
	unsigned int i, released_ms = ~0u;

	bc250_dpm_init(&g, top);
	CHECK(bc250_dpm_burst_config(&g, 0u, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC, 1800u) ==
	      BC250_DPM_BURST_OK);
	g.level = top;
	/* 79.5 C, in the band and under the threshold: the cap at the ceiling holds, the clock holds. */
	for (i = 0; i < 240u; i++) run_busy_mc(&g, 950, 79500, 25);
	CHECK(g.thermal_cap == top && g.level == top && g.high_steps == 0u);
	/* 80.5 C: one 50 MHz level at once, the next ones every zone_step_ms (four steps from 2000 to 1800), none under 1800 MHz. */
	run_busy_mc(&g, 950, 80500, 25);
	CHECK(g.thermal_cap == top - 1u && g.high_steps == 1u && g.throttle == BC250_DPM_THROTTLE_THERMAL_ZONE);
	for (i = 1; i < g.tune.zone_step_ms / 25u; i++) run_busy_mc(&g, 950, 80500, 25);
	CHECK(g.thermal_cap == top - 1u);
	for (i = 0; i < 3u * g.tune.zone_step_ms / 25u; i++) run_busy_mc(&g, 950, 80500, 25);
	CHECK(g.thermal_cap == high && g.high_steps == 4u);
	for (i = 0; i < 400u; i++) run_busy_mc(&g, 950, 80500, 25);
	CHECK(g.thermal_cap == high && g.level <= high && g.high_steps == 4u && g.zone_steps == 0u);
	/* Back to 79.5 C with a load that asks for more: the band holds the cap and refuses the raise above 1800 MHz. */
	for (i = 0; i < 800u; i++) run_busy_mc(&g, 1000, 79500, 25);
	CHECK(g.thermal_cap == high && g.level == high && g.high_holds > 0u);
	/* 78.5 C, under the band: the hot cap's release (under 82 C) gives a level per RELEASE_STEP_MS back. */
	for (i = 1; i <= 160u; i++) {
		run_busy_mc(&g, 1000, 78500, 25);
		if (g.thermal_cap == top && released_ms == ~0u) released_ms = i * 25u;
	}
	CHECK(released_ms != ~0u && released_ms <= 4u * BC250_DPM_RELEASE_STEP_MS + 25u);

	/* Under 1800 MHz the zone does nothing: a cap the hot rule left at 1500 MHz stays at the rules of 0.7.216. */
	bc250_dpm_init(&g, top);
	CHECK(bc250_dpm_burst_config(&g, 0u, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC, 1800u) ==
	      BC250_DPM_BURST_OK);
	g.thermal_cap = L(5);
	g.level = L(5);
	for (i = 0; i < 400u; i++) run_busy_mc(&g, 950, 84500, 25);
	CHECK(g.thermal_cap == L(5) && g.high_steps == 0u && g.high_holds == 0u);

	/* A ceiling of 1800 MHz with an explicit 1800 MHz zone: the zone never acts at equality. */
	bc250_dpm_init(&g, high);
	CHECK(bc250_dpm_burst_config(&g, 0u, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC, 1800u) ==
	      BC250_DPM_BURST_OK);
	g.level = high;
	for (i = 0; i < 400u; i++) run_busy_mc(&g, 950, 81500, 25);
	CHECK(g.thermal_cap == high && g.high_steps == 0u);

	/* Default 2000 MHz high-clock zone: does not cap a 2000 MHz ceiling, and steps an OC 2200 MHz tier down to 2000. */
	bc250_dpm_init(&g, top);
	CHECK(bc250_dpm_burst_config(&g, 0u, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC, BC250_DPM_HIGH_ZONE_MHZ) ==
	      BC250_DPM_BURST_OK);
	g.level = top;
	for (i = 0; i < 400u; i++) run_busy_mc(&g, 950, 81500, 25);
	CHECK(g.thermal_cap == top && g.high_steps == 0u);
	{
		const unsigned int oc2200 = (unsigned int)bc250_dpm_level_of(2200);
		bc250_dpm_init(&g, oc2200);
		CHECK(bc250_dpm_burst_config(&g, 0u, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC,
					     BC250_DPM_HIGH_ZONE_MHZ) == BC250_DPM_BURST_OK);
		g.level = oc2200;
		run_busy_mc(&g, 950, 80500, 25);
		CHECK(g.thermal_cap == oc2200 - 1u && g.high_steps == 1u);
		for (i = 0; i < 3u * g.tune.zone_step_ms / 25u; i++) run_busy_mc(&g, 950, 80500, 25);
		CHECK(g.thermal_cap == top && g.high_steps == 4u);

		/* An idle GPU at 81 C with thermal_cap > high_level: no step (the zone's work gate). */
		burst_init(&g, oc2200);
		for (i = 0; i < 400u; i++) run_mc(&g, 0, 81000, 25);
		CHECK(g.thermal_cap == oc2200 && g.high_steps == 0u);
	}

	/* Same idle work-gate check with an explicit 1800 MHz zone on the 2000 MHz ceiling. */
	bc250_dpm_init(&g, top);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC,
				     1800u) == BC250_DPM_BURST_OK);
	for (i = 0; i < 400u; i++) run_mc(&g, 0, 81000, 25);
	CHECK(g.thermal_cap == top && g.high_steps == 0u);
}

/* BD-281 on a plant. Two nodes, as plant367_ex: a fast hot spot (3 s, 22 C of the full-power rise) over a sink (60 s,
 * 40 C, ambient 45 C), power in units of 2000 MHz at 1000 mV with the whole die busy, sensor noise +-0.4 C. The
 * constants are chosen to give the shape of the BD-281 runs, not fitted to them: a scene at 2000 MHz that settles at
 * 82.2 C (w 0.60 of full power), then a scene load of 10 s at w 1.0, which starts at 2.9 C/s. The lab saw some 3 C/s
 * and a peak of 89.25-90.9 C. GPU bound at 95 % in both phases. The lab runner's rule is read on every tick: 89 C at
 * once, or 87 C held 10 s. */
struct burst_result {
	unsigned int peak_mc, hold87_ms, scene_mhz, burst_low_mhz, rate_steps, high_steps, zone_steps, hot_entries;
	unsigned int after_mhz;		/* the clock 60 s after the burst */
	int stop;
};

#define BURST_RULES_SHIPPED	0	/* tester.35: bc250_dpm_init, the soft zone on, no BD-281 rule */
#define BURST_RULES_BD281	1	/* the release default of this change */
#define BURST_RULES_RATE	2	/* the rate rule alone */
#define BURST_RULES_HIGH	3	/* the high-clock zone alone (1800 MHz explicit) */
#define BURST_RULES_BD281_1800	4	/* BD-281 historical 1800 MHz high-clock zone + rate rule */

static struct burst_result burst_plant(int rules, double w_scene, double w_burst, unsigned int ramp_ms,
				       unsigned int hold_ms)
{
	const unsigned int scene_s = 30u;
	struct bc250_dpm_governor g;
	struct burst_result r;
	const unsigned int top = BC250_DPM_TOP_LEVEL;
	const unsigned int t_burst = scene_s * 1000u, t_end = t_burst + 70000u;
	double p0 = w_scene, sink = 45.0 + 40.0 * p0, die = sink + 22.0 * p0;
	unsigned int t, hot_run = 0, seed = 281u, scene_sum = 0, scene_n = 0;

	memset(&r, 0, sizeof(r));
	r.burst_low_mhz = ~0u;
	bc250_dpm_init(&g, top);
	if (rules == BURST_RULES_BD281)
		CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC,
					     BC250_DPM_HIGH_ZONE_MHZ) == BC250_DPM_BURST_OK);
	else if (rules == BURST_RULES_RATE)
		CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, 0u, 1800u) ==
		      BC250_DPM_BURST_OK);
	else if (rules == BURST_RULES_HIGH)
		CHECK(bc250_dpm_burst_config(&g, 0u, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC, 1800u) ==
		      BC250_DPM_BURST_OK);
	else if (rules == BURST_RULES_BD281_1800)
		CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC,
					     1800u) == BC250_DPM_BURST_OK);
	g.level = top;			/* the scene already runs at 2000 MHz, as in both BD-281 runs */
	for (t = 0; t < t_end; t += 25u) {
		unsigned int mhz = bc250_dpm_level_mhz(g.level), level;
		double v = bc250_dpm_level_mv(g.level) / 1000.0;
		double w = w_scene;
		if (t >= t_burst && t < t_burst + ramp_ms) w = w_scene + (w_burst - w_scene) * (t - t_burst) / ramp_ms;
		else if (t >= t_burst + ramp_ms && t < t_burst + ramp_ms + hold_ms) w = w_burst;
		double p = mhz / 2000.0 * v * v * w;
		struct bc250_dpm_input in = tick(950, 0, 25);
		sink += (45.0 + 40.0 * p - sink) * 0.025 / 60.0;
		die += (sink + 22.0 * p - die) * 0.025 / 3.0;
		in.temperature_mc = (int)(die * 1000.0) + burst_noise(&seed, 400);
		in.ring_busy = 1;
		level = bc250_dpm_step(&g, &in);
		CHECK(level <= g.max_level && level <= g.thermal_cap && g.thermal_cap >= cap_bottom(&g));
		commit_ok(&g, level);
		if (t < t_burst && t + 5000u >= t_burst) { scene_sum += bc250_dpm_level_mhz(g.level); scene_n++; }
		if (t >= t_burst && t < t_burst + 10000u && bc250_dpm_level_mhz(g.level) < r.burst_low_mhz)
			r.burst_low_mhz = bc250_dpm_level_mhz(g.level);
		if (t >= t_burst && in.temperature_mc > (int)r.peak_mc) r.peak_mc = (unsigned int)in.temperature_mc;
		if (in.temperature_mc >= 87000) {
			hot_run += 25u;
			if (hot_run > r.hold87_ms) r.hold87_ms = hot_run;
		} else hot_run = 0;
		if (in.temperature_mc >= 89000 || hot_run >= 10000u) r.stop = 1;
	}
	r.scene_mhz = scene_n ? scene_sum / scene_n : 0u;
	r.after_mhz = bc250_dpm_level_mhz(g.level);
	r.rate_steps = g.rate_steps;
	r.high_steps = g.high_steps;
	r.zone_steps = g.zone_steps;
	r.hot_entries = g.thermal_events;
	return r;
}

static void burst_print(const char *name, const struct burst_result *r)
{
	printf("burst281 %-16s peak %u mC, longest >= 87 C %u ms, runner %-4s scene %u MHz, lowest in the burst %u MHz, "
	       "60 s after %u MHz, %u rate %u high %u zone steps, %u hot entries\n", name, r->peak_mc, r->hold87_ms,
	       r->stop ? "STOP" : "ok", r->scene_mhz, r->burst_low_mhz, r->after_mhz, r->rate_steps, r->high_steps,
	       r->zone_steps, r->hot_entries);
}

static void test_burst281(void)
{
	/* The case that has the shape of the two BD-281 runs: 82.2 C at 2000 MHz, then the scene load ramps to w 1.30 in
	 * 3 s and holds 4 s. The rise accelerates from about 1 C/s to 2 C/s, as in the runs (81.5 -> 85.9 C in 5 s, then
	 * 85.9 -> 89.25 C in 2.7 s), and the shipped rules peak near 90 C. */
	struct burst_result shipped = burst_plant(BURST_RULES_SHIPPED, 0.60, 1.30, 3000u, 4000u);
	struct burst_result now = burst_plant(BURST_RULES_BD281, 0.60, 1.30, 3000u, 4000u);
	struct burst_result now1800 = burst_plant(BURST_RULES_BD281_1800, 0.60, 1.30, 3000u, 4000u);
	struct burst_result rate = burst_plant(BURST_RULES_RATE, 0.60, 1.30, 3000u, 4000u);
	struct burst_result high = burst_plant(BURST_RULES_HIGH, 0.60, 1.30, 3000u, 4000u);
	burst_print("tester.35:", &shipped);
	burst_print("BD-281 (2000):", &now);
	burst_print("BD-281 (1800):", &now1800);
	burst_print("rate rule only:", &rate);
	burst_print("high zone 1800:", &high);
	/* The defect on the plant: from 2000 MHz the shipped rules let the burst pass 89 C. */
	CHECK(shipped.stop && shipped.peak_mc >= 89000u && shipped.scene_mhz == 2000u);
	/* The default 2000 MHz zone keeps 2000 MHz scenes and still clears the runner via the rate rule. */
	CHECK(!now.stop && now.peak_mc < 88000u && now.hold87_ms <= 250u && now.peak_mc + 2000u <= shipped.peak_mc);
	CHECK(now.rate_steps > 0u && now.scene_mhz == 2000u);
	/* With an explicit 1800 MHz high-clock zone, no reading reaches 87 C and the scene sits at 1800 MHz. */
	CHECK(!now1800.stop && now1800.peak_mc < 87000u && now1800.hold87_ms == 0u &&
	      now1800.peak_mc + 3000u <= shipped.peak_mc);
	CHECK(now1800.rate_steps > 0u && now1800.high_steps > 0u && now1800.scene_mhz == 1800u);
	/* Each rule alone does part of it. The rate rule alone keeps the 2000 MHz scene and still keeps the runner clear. */
	CHECK(!rate.stop && rate.peak_mc < shipped.peak_mc && rate.rate_steps > 0u && rate.scene_mhz == 2000u);
	CHECK(high.peak_mc < shipped.peak_mc && high.high_steps > 0u && high.scene_mhz == 1800u);

	/* A sweep around those numbers: scene loads 0.55-0.65 (2000 MHz at 79.9-84.4 C), bursts of w 0.9-1.4 that come at
	 * once or ramp over 3 or 6 s. The fix must stop the runner in no case, and its peak must never be more than 0.3 C
	 * above the peak of the shipped rules. */
	{
		unsigned int i, j, k, n = 0, stops_old = 0, stops_new = 0, worse = 0, worst_new = 0, worst_old = 0;
		for (i = 0; i <= 2u; i++)
			for (j = 0; j <= 5u; j++)
				for (k = 0; k <= 2u; k++) {
					struct burst_result a = burst_plant(BURST_RULES_SHIPPED, 0.55 + 0.05 * i, 0.9 + 0.1 * j,
									  k * 3000u, 4000u);
					struct burst_result b = burst_plant(BURST_RULES_BD281, 0.55 + 0.05 * i, 0.9 + 0.1 * j,
									  k * 3000u, 4000u);
					n++;
					if (a.stop) stops_old++;
					if (b.stop) stops_new++;
					if (b.peak_mc > a.peak_mc + 300u) worse++;
					if (a.peak_mc > worst_old) worst_old = a.peak_mc;
					if (b.peak_mc > worst_new) worst_new = b.peak_mc;
				}
		printf("burst281 sweep: %u cases, runner stops %u with the tester.35 rules and %u with BD-281, %u cases worse, "
		       "highest peak %u mC against %u mC\n", n, stops_old, stops_new, worse, worst_new, worst_old);
		CHECK(n == 54u && stops_old > 0u && stops_new == 0u && worse == 0u && worst_new < 88500u);
	}
}
/* The recorded sessions of the soft zone (dpm_test_traces.h), replayed open loop at 2000 MHz with both BD-281 rules on:
 * a 1 s sample held for 40 ticks is a step each second, which is the worst case for the rate fit. A recorded session
 * of a slow rise must give no rate step. */
static void burst_replay(const char *name, const short *deci, unsigned int n, int held, unsigned int *rate_steps,
			 int *top_rate)
{
	struct bc250_dpm_governor g;
	unsigned int i, j;

	*top_rate = 0;
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = BC250_DPM_TOP_LEVEL;
	for (i = 0; i < n; i++) {
		for (j = 0; j < 40u; j++) {
			struct bc250_dpm_input in = tick(950, 0, 25);
			int ok, rate, next = i + 1u < n ? deci[i + 1u] : deci[i];
			/* held: each sample for the whole second, a step at each sample. Else a straight line between two
			 * samples, which is how the die moves when the 1 s sample itself carries no noise. */
			in.temperature_mc = held ? deci[i] * 100 : deci[i] * 100 + (next - deci[i]) * 100 * (int)j / 40;
			in.ring_busy = 1;
			(void)bc250_dpm_step(&g, &in);
			commit_ok(&g, BC250_DPM_TOP_LEVEL);
			rate = bc250_dpm_rate_mc_per_s(&g, &ok);
			if (ok && in.temperature_mc >= (int)BC250_DPM_RATE_FROM_MC && rate > *top_rate) *top_rate = rate;
		}
	}
	*rate_steps = g.rate_steps;
	printf("burst281 replay %-10s %-6s %4u samples, %u rate steps, highest rate from 80 C %d mC/s, %u high zone steps\n",
	       name, held ? "held" : "linear", n, g.rate_steps, *top_rate, g.high_steps);
}

static void test_burst_traces(void)
{
	struct { const char *name; const short *deci; unsigned int n; } t[] = {
		{ "436", zone_trace_436, (unsigned int)(sizeof(zone_trace_436) / sizeof(zone_trace_436[0])) },
		{ "430 flat", zone_flat_430, (unsigned int)(sizeof(zone_flat_430) / sizeof(zone_flat_430[0])) },
		{ "418 flat", zone_flat_418, (unsigned int)(sizeof(zone_flat_418) / sizeof(zone_flat_418[0])) },
		{ "412 flat", zone_flat_412, (unsigned int)(sizeof(zone_flat_412) / sizeof(zone_flat_412[0])) },
	};
	unsigned int i, steps, held_steps = 0, seconds = 0;
	int top;
	for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		burst_replay(t[i].name, t[i].deci, t[i].n, 0, &steps, &top);
		CHECK(steps == 0u);
		burst_replay(t[i].name, t[i].deci, t[i].n, 1, &steps, &top);
		held_steps += steps;
		seconds += t[i].n;
	}
	printf("burst281 replay held: %u rate steps in %u s of recorded play\n", held_steps, seconds);
	CHECK(held_steps * 300u <= seconds);
}
/* The plants of the earlier thermal changes with the BD-281 rules on. Session 436 runs at a 1500 MHz ceiling, so the
 * high-clock zone never acts there and its rise is far under the rate threshold: every arm must give the same result as
 * the release default without the two rules. Session 367 runs to 2000 MHz: its bounds (the hot spot under 87 C, no
 * runner stop) must hold with the BD-281 rules and default 2000 MHz high-clock zone active.
 *
 * BD-329, the ramp's fast lane, runs with the two rules and changes both plants under 78 C. The median start of 436
 * (70 C, 1500 MHz ceiling) reaches its ceiling in fewer steps: the same peak and no stop, with the mean clock not lower.
 * The session 367 starts under BC250_DPM_RAMP_FAST_MAX_MC jump to 1300-1800 MHz instead of climbing, so their hot spot
 * peaks higher than with the ramp: the bound is the one test_plant367 holds the ramp to (under 87 C, no runner stop,
 * no two 1 s samples in a row at 87 C), and the lane may cost at most 1.5 C of that margin. From 1 C above the lane's
 * top (the plant's sensor noise is 0.4 C) nothing changes. */
static void test_burst_regression(void)
{
	struct zone_result a = zone_plant(ZONE_RULES_ZONE, 80200, 1, ZONE_PLANT_DIST_436, 180u);
	struct zone_result b = zone_plant(ZONE_RULES_BD281, 80200, 1, ZONE_PLANT_DIST_436, 180u);
	struct zone_result c = zone_plant(ZONE_RULES_ZONE, 70000, 0, ZONE_PLANT_DIST, 180u);
	struct zone_result d = zone_plant(ZONE_RULES_BD281, 70000, 0, ZONE_PLANT_DIST, 180u);
	struct ramp_result e = plant367_ex(1, 75700, 0, 1, 1), f = plant367_ex(1, 75700, 0, 1, 2);
	unsigned int worst = 0, worst_gain = 0, lane_starts = 0;
	int start, worst_at = 0;

	zone_print("436, BD-281", &b);
	zone_print("median, BD-281", &d);
	ramp_print("zone:", &e);
	ramp_print("BD-281:", &f);
	CHECK(a.peak_mc == b.peak_mc && a.mean_mhz == b.mean_mhz && a.stop == b.stop && a.changes == b.changes);
	CHECK(d.peak_mc <= c.peak_mc + 50u && c.stop == d.stop && d.mean_mhz >= c.mean_mhz && d.changes <= c.changes);
	CHECK(f.die_peak_mc < (unsigned int)BC250_DPM_HOT_MC && f.stops == 0u && f.die_peak_mc <= e.die_peak_mc + 1500u);
	for (start = 50000; start <= 83000; start += 1000) {
		struct ramp_result g = plant367_ex(1, start, 0, 1, 1), h = plant367_ex(1, start, 0, 1, 2);
		CHECK(h.die_peak_mc < (unsigned int)BC250_DPM_HOT_MC && h.stops == 0u && h.longest_1s <= 1u);
		CHECK(h.die_peak_mc <= g.die_peak_mc + 1500u && h.mean_mhz + 50u >= g.mean_mhz);
		if (start >= BC250_DPM_RAMP_FAST_MAX_MC + 1000)
			CHECK(h.die_peak_mc == g.die_peak_mc && h.mean_mhz == g.mean_mhz && h.reach_ms == g.reach_ms);
		else if (start >= BC250_DPM_RAMP_KNEE_MC) {
			lane_starts++;
			CHECK(h.first_ge_ms <= g.first_ge_ms && h.final_mhz >= 1300u);
		}
		if (h.die_peak_mc > worst) { worst = h.die_peak_mc; worst_at = start; }
		if (h.die_peak_mc > g.die_peak_mc && h.die_peak_mc - g.die_peak_mc > worst_gain)
			worst_gain = h.die_peak_mc - g.die_peak_mc;
	}
	printf("plant367 starts 50-83 C with BD-281 and the fast lane: %u starts in the lane, highest hot spot %u mC (start "
	       "%d mC), at most %u mC above the ramp's, no runner stop\n", lane_starts, worst, worst_at, worst_gain);
}

/* ---- the ramp's fast lane (BD-329) ------------------------------------------------------------------------------- */

/* The lane's edges. With both BD-281 rules on, under 78 C raw and under the high-clock band, a raise from under 1800 MHz
 * goes where the load asks, up to 1800 MHz, with no ramp interval; above 1800 MHz and outside the lane the ramp is
 * 0.7.203's. */
static void test_ramp_fast(void)
{
	struct bc250_dpm_governor g;
	const unsigned int l1800 = (unsigned int)bc250_dpm_level_of(1800);
	unsigned int i, level = 0;

	/* In the lane: 1100 MHz (L(2)) at 73 C, every tick at 1000 permille. The load asks 1400 MHz (1375 -> L(8)),
	 * then 1750 (L(15)), then 1800 (l1800): three ticks, no ramp hold, throttle none. */
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(2);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(8) && g.ramp_fast_used && g.throttle == BC250_DPM_THROTTLE_NONE);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(15) && g.ramp_fast_raises == 2u && g.ramp_holds == 0u);
	/* Tick 3 asks 2000 MHz (1750 x 1000 / 800); the fast lane lands at 1800 MHz while the ramp holds the excess above 1800. */
	CHECK(run_mc(&g, 1000, 73000, 25) == l1800 && g.ramp_fast_raises == 3u && g.ramp_holds == 1u);
	/* Above the fast-lane top the ramp holds: 1850 MHz one interval after the last raise, not before. */
	for (i = 1; i < bc250_dpm_ramp_interval_ms(73000) / 25u; i++) CHECK(run_mc(&g, 1000, 73000, 25) == l1800);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP && !g.ramp_fast_used);
	(void)run_mc(&g, 1000, 73000, 25);
	CHECK(run_mc(&g, 1000, 73000, 25) == l1800 + 1u && g.ramp_fast_raises == 3u);

	/* A raise that the load sizes under 1800 MHz stops where the load asks: 1000 MHz at 920 permille asks 1150 (L(3)). */
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(run_mc(&g, 920, 75000, 25) == L(3) && g.ramp_fast_used);

	/* The top of the lane: 77.999 C is in it, 78.000 C is not. */
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(2);
	CHECK(run_mc(&g, 1000, BC250_DPM_RAMP_FAST_MAX_MC - 1, 25) == L(8) && g.ramp_fast_raises == 1u);
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(2);
	CHECK(run_mc(&g, 1000, BC250_DPM_RAMP_FAST_MAX_MC, 25) == L(3) && g.ramp_fast_raises == 0u);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP);

	/* The lane needs both BD-281 rules. The release default without them, the rate rule alone and the high-clock zone
	 * alone each give the ramp of 0.7.203: one level. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(2);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(3) && g.ramp_fast_raises == 0u);
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, 0u, 1800u) == BC250_DPM_BURST_OK);
	g.level = L(2);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(3) && g.ramp_fast_raises == 0u);
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_burst_config(&g, 0u, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC, BC250_DPM_HIGH_ZONE_MHZ) ==
	      BC250_DPM_BURST_OK);
	g.level = L(2);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(3) && g.ramp_fast_raises == 0u);
	/* The soft zone off (DpmThermalZone 0) turns both rules off, and the lane with them. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC,
				     BC250_DPM_HIGH_ZONE_MHZ) == BC250_DPM_BURST_OK);
	g.level = L(2);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(3) && g.ramp_fast_raises == 0u);

	/* A rate rule set to act from 75 C ends the lane there. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, 75000u, BC250_DPM_HIGH_ZONE_MC, BC250_DPM_HIGH_ZONE_MHZ) ==
	      BC250_DPM_BURST_OK);
	g.level = L(2);
	CHECK(run_mc(&g, 1000, 75000, 25) == L(3) && g.ramp_fast_raises == 0u);
	g.raise_ms = BC250_DPM_CAP_MS_MAX;
	CHECK(run_mc(&g, 1000, 74999, 25) == L(9) && g.ramp_fast_raises == 1u);

	/* A high-clock zone at 1500 MHz (L(10)) is the lane's top too, and a 1500 MHz ceiling under the zone's level is the top. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC, 1500u) ==
	      BC250_DPM_BURST_OK);
	g.level = L(2);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(8) && run_mc(&g, 1000, 73000, 25) == L(10));
	CHECK(run_mc(&g, 1000, 73000, 25) == L(10) && g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP);
	burst_init(&g, L(10));
	g.level = L(2);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(8) && run_mc(&g, 1000, 73000, 25) == L(10) && g.ramp_fast_raises == 2u);

	/* A high-clock zone above 1800 MHz moves the zone and not the lane: with DpmThermalHighZoneMHz 2000 the lane still
	 * stops at BC250_DPM_RAMP_FAST_TOP_MHZ, and the ramp holds the raise above it (review T007, F1). */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC, 2000u) ==
	      BC250_DPM_BURST_OK);
	CHECK(g.high_level == BC250_DPM_TOP_LEVEL);
	g.level = L(2);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(8) && run_mc(&g, 1000, 73000, 25) == L(15) &&
	      run_mc(&g, 1000, 73000, 25) == l1800);
	CHECK(run_mc(&g, 1000, 73000, 25) == l1800 && g.throttle == BC250_DPM_THROTTLE_THERMAL_RAMP && g.ramp_fast_raises == 3u);
	CHECK(bc250_dpm_level_mhz(l1800) == BC250_DPM_RAMP_FAST_TOP_MHZ);

	/* The lane goes to the tick's target, which the thermal cap already bounds, not to what the load asks for: with the
	 * cap at 1600 MHz (L(12)) and the load asking 1650 MHz (L(13)) from 1300 MHz (L(6)), the lane gives 1600 MHz. */
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(6);
	g.thermal_cap = L(12);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(12) && g.ramp_fast_used && g.want == L(13));
	/* With the cap one level up and the ramp interval run out, the ramp alone gives the cap, and the lane must not count it. */
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(6);
	g.thermal_cap = L(7);
	CHECK(run_mc(&g, 1000, 73000, 25) == L(7) && !g.ramp_fast_used && g.ramp_fast_raises == 0u && g.want == L(13));

	/* The high-clock band reads the lead: a die that rose 1 C/s for 5 s reads 77 C raw and 79 C with the lead, so the
	 * lane is closed although the raw reading is in it. The same 77 C on a flat die opens it (the positive control). */
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 200u; i++) (void)run_mc(&g, 0, 72000 + (int)i * 25, 25);
	CHECK(g.level == L(0) && g.zone_lead_mc >= 1900);
	CHECK(run_mc(&g, 1000, 77000, 25) == L(1) && g.ramp_fast_raises == 0u);
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 200u; i++) (void)run_mc(&g, 0, 77000, 25);
	CHECK(g.level == L(0) && g.zone_lead_mc == 0);
	CHECK(run_mc(&g, 1000, 77000, 25) == L(5) && g.ramp_fast_raises == 1u);

	/* A tick with no reading gets no lane (the sensor rule holds the lab floor anyway). */
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(2);
	{
		struct bc250_dpm_input in = tick(1000, 73, 25);
		in.temperature_valid = 0;
		level = bc250_dpm_step(&g, &in);
		CHECK(level <= L(2) && g.ramp_fast_raises == 0u);
	}

	/* The BD-281 shape after a jump: the lane puts 1800 MHz on a die at 77 C, which then rises 3 C/s. Above the
	 * 1800 MHz fast-lane top the thermal ramp holds raises while the rate rule drops the cap within 1.5 s of 80 C. */
	burst_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(2);
	for (i = 0; i < 40u; i++) (void)run_mc(&g, 1000, 77000, 25);
	CHECK(g.level == l1800 && g.ramp_fast_raises >= 1u);
	{
		int mc = 77000, step_mc = 0;
		unsigned int top = 0;
		for (i = 0; i < 120u && mc < 86000; i++, mc += 75) {
			level = run_mc(&g, 1000, mc, 25);
			if (level > top) top = level;
			if (g.rate_steps && !step_mc) step_mc = mc;
		}
		CHECK(top <= l1800 + 1u && g.rate_steps >= 1u && step_mc > 0 && step_mc <= 84500);
		CHECK(g.thermal_cap <= l1800 - BC250_DPM_RATE_LEVELS && g.level <= l1800 - BC250_DPM_RATE_LEVELS);
		printf("ramp fast: 1800 MHz at 77 C, then 3 C/s: first rate step at %d mC, cap %u MHz\n", step_mc,
		       bc250_dpm_level_mhz(g.thermal_cap));
	}
}

/* BD-329 rc3 (2026-11-09, KMD 1801CAD7): Quake II RTX from 1100 MHz at 73.2 C, every tick at 900 permille or more. The
 * readings of the trace (one per 500 ms of the 11.1 s load, results\bd329-trace-rc3-1109112957.csv) are replayed open
 * loop at a busy share of 984 permille, the load's mean, with the governor as the KMD starts it. The replay without
 * the BD-281 rules is the ramp of rc3, and it must give the steps of the trace (1200 MHz at 1.55 s, 1500 at 5.95 s,
 * 1700 at 9.49 s): the positive control that the replay is the case. With the rules on, the lane must give 1700 MHz
 * within 4 s. The readings are those of the slow climb, so this test holds the timing of the rule, not the heat of
 * the faster clock: the closed-loop bound is test_burst_regression. */
static const int bd329_rc3_mc[] = {
	73250, 73125, 73000, 72875, 72750, 72625, 72625, 72500, 72500, 72375, 72375, 72375,
	72375, 72500, 72875, 73125, 73500, 74125, 74625, 75000, 75625, 76250, 76875
};

struct bd329_replay { unsigned int at1200_ms, at1500_ms, at1700_ms, at1800_ms, at1900_ms, mean_mhz, top_mhz, fast; };

static struct bd329_replay bd329_replay(int burst)
{
	struct bc250_dpm_governor g;
	struct bd329_replay r;
	const unsigned int n = (unsigned int)(sizeof(bd329_rc3_mc) / sizeof(bd329_rc3_mc[0]));
	const unsigned int ticks = (n - 1u) * 20u;
	unsigned long long sum = 0;
	unsigned int i;

	memset(&r, 0, sizeof(r));
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MS) == 1);
	if (burst)
		CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC, BC250_DPM_HIGH_ZONE_MC,
					     BC250_DPM_HIGH_ZONE_MHZ) == BC250_DPM_BURST_OK);
	g.level = L(2);		/* the load's first raise to 1100 MHz has just happened */
	g.raise_ms = 0;
	for (i = 0; i < ticks; i++) {
		unsigned int k = i / 20u, mhz;
		int mc = bd329_rc3_mc[k] + (bd329_rc3_mc[k + 1u] - bd329_rc3_mc[k]) * (int)(i % 20u) / 20;
		struct bc250_dpm_input in = tick(984, 0, 25);
		in.temperature_mc = mc;
		in.ring_busy = 1;
		commit_ok(&g, bc250_dpm_step(&g, &in));
		mhz = bc250_dpm_level_mhz(g.level);
		sum += mhz;
		if (mhz > r.top_mhz) r.top_mhz = mhz;
		if (mhz >= 1200u && !r.at1200_ms) r.at1200_ms = (i + 1u) * 25u;
		if (mhz >= 1500u && !r.at1500_ms) r.at1500_ms = (i + 1u) * 25u;
		if (mhz >= 1700u && !r.at1700_ms) r.at1700_ms = (i + 1u) * 25u;
		if (mhz >= 1800u && !r.at1800_ms) r.at1800_ms = (i + 1u) * 25u;
		if (mhz >= 1900u && !r.at1900_ms) r.at1900_ms = (i + 1u) * 25u;
	}
	r.mean_mhz = (unsigned int)(sum / ticks);
	r.fast = g.ramp_fast_raises;
	return r;
}

static void test_ramp_fast_bd329(void)
{
	struct bd329_replay old = bd329_replay(0), now = bd329_replay(1);
	printf("bd329 rc3 replay, ramp only: 1200 MHz at %u ms, 1500 at %u, 1700 at %u, mean %u MHz, top %u\n",
	       old.at1200_ms, old.at1500_ms, old.at1700_ms, old.mean_mhz, old.top_mhz);
	printf("bd329 rc3 replay, fast lane: 1700 MHz at %u ms, 1800 at %u, 1900 at %u, mean %u MHz, top %u, %u lane raises\n",
	       now.at1700_ms, now.at1800_ms, now.at1900_ms, now.mean_mhz, now.top_mhz, now.fast);
	/* The positive control: the trace's own steps, each within 500 ms. */
	CHECK(old.at1200_ms >= 1050u && old.at1200_ms <= 2050u);
	CHECK(old.at1500_ms >= 5450u && old.at1500_ms <= 6450u);
	CHECK(old.at1700_ms >= 8990u && old.at1700_ms <= 9990u && old.top_mhz == 1750u && old.fast == 0u);
	/* The fix: 1700 MHz within 4 s (two ticks here), 1800 MHz with it, and above 1800 MHz the ramp's interval. */
	CHECK(now.at1700_ms && now.at1700_ms <= 4000u && now.at1800_ms && now.at1800_ms <= 4000u && now.fast >= 1u);
	CHECK(now.at1900_ms >= now.at1800_ms + bc250_dpm_ramp_interval_ms(72000));
	CHECK(now.mean_mhz >= old.mean_mhz + 400u);
}

/* ---- the sustained raise (BD-329) ------------------------------------------------------------------------------------ */

/* The BD-329 plant: a frame loop whose GPU part scales with the clock (gpu_us_1000 microseconds at 1000 MHz) and whose
 * stall does not (stall_us: the CPU side of a frame, a wait on a residency or paging operation). The engine is sampled
 * every 1 ms, 25 samples a 25 ms tick, as DpmHwSample does, and the share goes through bc250_dpm_busy_permille. */
struct frame_plant {
	unsigned long long now_us, frame_us;	/* the plant's clock and the start of the running frame */
	unsigned int max_busy;			/* the highest tick share seen */
};

static unsigned int plant_busy(struct frame_plant *p, unsigned int mhz, unsigned int gpu_us_1000, unsigned int stall_us)
{
	enum bc250_dpm_busy_source src;
	unsigned int s, active = 0, busy;
	unsigned int gpu_us = gpu_us_1000 * 1000u / mhz;
	for (s = 0; s < 25u; s++) {
		p->now_us += 1000u;
		while (p->now_us >= p->frame_us + gpu_us + stall_us) p->frame_us += gpu_us + stall_us;
		if (p->now_us - p->frame_us < gpu_us) active++;
	}
	busy = bc250_dpm_busy_permille(25u, active, 0u, &src);
	if (busy > p->max_busy) p->max_busy = busy;
	return busy;
}

/* Ten seconds (the timedemo's length) of the plant at a fixed reading. Returns the highest level reached; *last is the
 * level at the end and *changes counts the level changes in the last 4 s. */
static unsigned int run_plant(struct bc250_dpm_governor *g, struct frame_plant *p, unsigned int gpu_us_1000,
			      unsigned int stall_us, int temp_c, unsigned int ticks, unsigned int *last, unsigned int *changes)
{
	unsigned int i, top = 0, level = g->level, before;
	*changes = 0;
	for (i = 0; i < ticks; i++) {
		before = level;
		level = run(g, plant_busy(p, bc250_dpm_level_mhz(g->level), gpu_us_1000, stall_us), temp_c, 25);
		if (level > top) top = level;
		if (i + 160u >= ticks && level != before) (*changes)++;
	}
	*last = level;
	return top;
}

static void test_sustain_bd329(void)
{
	struct bc250_dpm_governor g;
	struct frame_plant p;
	unsigned int top, last, changes;

	/* The plant is in the band: no tick reaches UP (each tick holds at least three sampled stall milliseconds), and the
	 * average at the lab floor is above the target. 20 ms + 3.2 ms a frame: 862 permille at 1000 MHz. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(g.sustain_hold_ms == 0u);		/* off until configured: every older case keeps the single-tick rule */
	memset(&p, 0, sizeof(p));
	top = run_plant(&g, &p, 20000u, 3200u, 71, 400u, &last, &changes);
	CHECK(p.max_busy < BC250_DPM_UP_PERMILLE);
	CHECK(g.avg_permille >= BC250_DPM_TARGET_PERMILLE);
	/* The BD-329 reading: without the rule the whole 10 s stay at the lab floor. */
	CHECK(top == L(0) && last == L(0) && g.raises == 0u && g.sustain_raises == 0u);

	/* With the rule, at 71 C (the ramp of 0.7.203: one level per raise, a raise per ~1.2 s): out of the band within the
	 * 10 s, and settled where the mean share falls under the target: 1800 MHz on this plant (11.1 ms + 3.2 ms a frame,
	 * which the 1 ms samples read as some 780 permille). */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MS) == 1 && g.sustain_hold_ms == BC250_DPM_SUSTAIN_MS);
	memset(&p, 0, sizeof(p));
	top = run_plant(&g, &p, 20000u, 3200u, 71, 400u, &last, &changes);
	CHECK(p.max_busy < BC250_DPM_UP_PERMILLE);
	CHECK(top >= L(5) && g.sustain_raises >= 5u);
	CHECK(g.ramp_holds > 0u);		/* the ramp still spaced them: the rule widens no thermal rule */
	/* Another 30 s: settled, the share under the target and over the lowering threshold (1700-1800 MHz on 50 MHz grid). */
	top = run_plant(&g, &p, 20000u, 3200u, 71, 1200u, &last, &changes);
	CHECK(changes == 0u && last >= (unsigned int)bc250_dpm_level_of(1650) && last <= (unsigned int)bc250_dpm_level_of(1800));
	CHECK(g.avg_permille < BC250_DPM_TARGET_PERMILLE && g.avg_permille >= BC250_DPM_DOWN_PERMILLE);
	CHECK(g.lowers == 0u);

	/* Under the ramp's knee the same plant gets there faster: a raise per window, within 4 s. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	(void)bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MS);
	memset(&p, 0, sizeof(p));
	top = run_plant(&g, &p, 20000u, 3200u, 60, 160u, &last, &changes);
	CHECK(top == last && last >= (unsigned int)bc250_dpm_level_of(1650) && last <= (unsigned int)bc250_dpm_level_of(1800));

	/* A plant out of the band keeps its old answer: a saturated load still jumps on its first tick, an idle one never
	 * raises, a 700 permille load holds (between DOWN and TARGET). */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	(void)bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MS);
	CHECK(run(&g, 1000, 60, 25) == L(5) && g.sustain_raises == 0u);
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	(void)bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MS);
	for (last = 0; last < 400u; last++) CHECK(run(&g, 0, 60, 25) == L(0));
	for (last = 0; last < 400u; last++) CHECK(run(&g, 700, 60, 25) == L(0));
	CHECK(g.sustain_raises == 0u && g.sustain_refusals == 0u);

	/* The window: nothing happens before it ends, and it judges its mean, not its last tick. Nine ticks at 850 and one
	 * at 0 are a mean of 765: no raise, and the next window starts empty. Ten ticks at 850 then raise, at the end of the
	 * window and not before: 1000 x 850 / 800 = 1062.5 -> 1100 MHz (L(2)). The window after the raise starts at the new clock. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	(void)bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MS);
	for (last = 0; last < BC250_DPM_SUSTAIN_MS / 25u - 1u; last++) CHECK(run(&g, 850, 60, 25) == L(0));
	CHECK(run(&g, 0, 60, 25) == L(0) && g.sustain_ms == 0u && g.sustain_raises == 0u);
	for (last = 0; last < BC250_DPM_SUSTAIN_MS / 25u - 1u; last++) CHECK(run(&g, 850, 60, 25) == L(0));
	CHECK(run(&g, 850, 60, 25) == L(2) && g.sustain_raises == 1u && g.sustain_used == 1);
	CHECK(run(&g, 850, 60, 25) == L(2) && g.sustain_used == 0 && g.sustain_level == L(2) && g.sustain_ms == 25u);
	/* A tick at UP inside a window raises at once, as it always did, and the window starts again at the new clock. */
	CHECK(run(&g, 950, 60, 25) == L(7) && g.sustain_used == 0);	/* 1100 x 950 / 800 = 1306 -> 1350 (L(7)) */
	CHECK(run(&g, 850, 60, 25) == L(7) && g.sustain_level == L(7) && g.sustain_ms == 25u);

	/* The ceiling and the thermal cap still bound it: at DpmMaxMHz 1500 no level above L(5), at 88 C no raise. */
	bc250_dpm_init(&g, L(5));
	(void)bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MS);
	for (last = 0; last < 400u; last++) CHECK(run(&g, 850, 60, 25) <= L(5));
	CHECK(g.level == L(5));
	init_old(&g, BC250_DPM_TOP_LEVEL);
	(void)bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MS);
	for (last = 0; last < 400u; last++) CHECK(run(&g, 850, 88, 25) <= L(0));

	/* The configuration: 0 is off, the range is checked, a refused value is off. */
	CHECK(bc250_dpm_sustain_config(&g, 0u) == 1 && g.sustain_hold_ms == 0u);
	CHECK(bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MIN_MS - 1u) == 0 && g.sustain_hold_ms == 0u);
	CHECK(bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MAX_MS + 1u) == 0 && g.sustain_hold_ms == 0u);
	CHECK(bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MAX_MS) == 1 && g.sustain_hold_ms == BC250_DPM_SUSTAIN_MAX_MS);
}

/* The landing guard: a tune whose target sits close to its lowering threshold must not raise into a lowering. up 900,
 * target 740, down 680 passes bc250_dpm_tune_check (both invariants are about UP); a one-level raise from 1000 MHz at
 * a mean of 745 would land at 677, under 680. */
static void test_sustain_guard(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_tune t;
	unsigned int i;

	/* The landing guard on the 50 MHz grid: up 900, target 740, down 710 passes bc250_dpm_tune_check; a one-level
	 * raise from 1000 to 1050 MHz at a mean of 745 would land at 709, under 710. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	(void)bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MS);
	t = g.tune;
	t.target_permille = 740u;
	t.down_permille = 710u;
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	for (i = 0; i < 200u; i++) CHECK(run(&g, 745, 60, 25) == L(0));
	CHECK(g.sustain_raises == 0u && g.sustain_refusals >= 10u && g.lowers == 0u);
	/* A load of 760 permille at 1000 MHz that scales with the clock lands at 723: the raise is admitted, and the
	 * lowering rule never undoes it. */
	for (i = 0; i < 400u; i++) run(&g, 760000u / bc250_dpm_level_mhz(g.level), 60, 25);
	CHECK(g.level == L(1) && g.sustain_raises == 1u && g.lowers == 0u);
}

/* The no-oscillation sweep of test_no_oscillation with the rule on, for the graphics set and the compute set: a load
 * that needs a fixed amount of work settles, never changes level after the first second, and the settled share is
 * under the target (or the level is the top) and at or over the lowering threshold (or the level is the floor). */
static void test_sustain_no_oscillation(void)
{
	unsigned int demand, i, set;
	for (set = 0; set < 2u; set++) {
		for (demand = 100; demand <= 2400; demand += 10) {
			struct bc250_dpm_governor g;
			struct bc250_dpm_input in;
			unsigned int changes = 0, last = 0, level = 0, mhz, busy;
			unsigned int target = set ? BC250_DPM_COMPUTE_TARGET_PERMILLE : BC250_DPM_TARGET_PERMILLE;
			unsigned int down = set ? BC250_DPM_COMPUTE_DOWN_PERMILLE : BC250_DPM_DOWN_PERMILLE;
			bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
			(void)bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MS);
			for (i = 0; i < 2000; i++) {
				mhz = bc250_dpm_level_mhz(g.level);
				busy = demand >= mhz ? 1000u : demand * 1000u / mhz;
				in = tick(busy, 60, 25);
				in.compute_work = set;
				level = bc250_dpm_step(&g, &in);
				commit_ok(&g, level);
				if (i >= 1000 && level != last) changes++;
				last = level;
			}
			CHECK(changes == 0);
			mhz = bc250_dpm_level_mhz(level);
			busy = demand >= mhz ? 1000u : demand * 1000u / mhz;
			if (level < BC250_DPM_TOP_LEVEL) CHECK(busy < target);
			if (level > L(0)) CHECK(busy >= down - 1u);
		}
	}
}

/* Non-idle thermal-ramp downshift hysteresis (Perf Wave 3): above RAMP_KNEE_MC, brief CPU-stall dips in
 * an actively loaded game (>= idle_leave_permille) must not ratchet the clock down faster than the ramp can
 * recover, while genuine idle (< idle_leave_permille), cool dies (< RAMP_KNEE_MC), blind temperature readings,
 * operator-configured longer down_hold_ms, and thermal caps retain their exact contracts. */
static void test_ramp_down_hold(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_input in;
	struct bc250_dpm_tune tune;
	unsigned int i;
	const unsigned int ramp_ms = bc250_dpm_ramp_interval_ms(82000);
	const unsigned int expected_hold = ramp_ms;		/* 1558 ms at 82 C */
	const unsigned int hold_ticks = (expected_hold + 24u) / 25u;
	const unsigned int knee_hold_ticks = (bc250_dpm_ramp_interval_ms(70000) + 24u) / 25u;	/* 500 ms */

	/* 1. Active load (550 permille) at 82 C holds through 200 ms micro-dips and steps down only at ramp_ms. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(5);		/* 1250 MHz (BC250_DPM_FLOOR_LEVEL + 5) */
	g.avg_permille = 550;
	for (i = 1; i < hold_ticks; i++) CHECK(run_mc(&g, 550, 82000, 25) == L(5));
	CHECK(run_mc(&g, 550, 82000, 25) == L(4));

	/* 2. Periodic 300 ms CPU dips (500 permille) alternating with 950 permille at 82 C climb from 1050 MHz
	 * instead of sawtoothing 1050 <-> 1000 MHz. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(1);		/* 1050 MHz (BC250_DPM_FLOOR_LEVEL + 1) */
	g.avg_permille = 800;
	for (i = 0; i < 400; i++) {
		unsigned int busy = (i % 40u) < 12u ? 500u : 950u;
		(void)run_mc(&g, busy, 82000, 25);
	}
	CHECK(g.level >= L(3) && g.lowers == 0);

	/* 3. Genuine idle (0 permille) and exact idle-leave boundary (149 vs 150 permille) at 82 C. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(5);
	g.avg_permille = 0;
	for (i = 1; i < BC250_DPM_DOWN_HOLD_MS / 25u; i++) CHECK(run_mc(&g, 0, 82000, 25) == L(5));
	CHECK(run_mc(&g, 0, 82000, 25) == L(4));

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(5);
	g.avg_permille = BC250_DPM_IDLE_LEAVE_PERMILLE - 1u;
	for (i = 1; i < BC250_DPM_DOWN_HOLD_MS / 25u; i++)
		CHECK(run_mc(&g, BC250_DPM_IDLE_LEAVE_PERMILLE - 1u, 82000, 25) == L(5));
	CHECK(run_mc(&g, BC250_DPM_IDLE_LEAVE_PERMILLE - 1u, 82000, 25) == L(4));

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(5);
	g.avg_permille = BC250_DPM_IDLE_LEAVE_PERMILLE;
	for (i = 1; i < hold_ticks; i++) CHECK(run_mc(&g, BC250_DPM_IDLE_LEAVE_PERMILLE, 82000, 25) == L(5));
	CHECK(run_mc(&g, BC250_DPM_IDLE_LEAVE_PERMILLE, 82000, 25) == L(4));

	/* 4. Custom DpmIdleLeavePermille (300) is honoured: 299 drops in 200 ms, 300 holds to ramp_ms. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_set_leave(&g, 300u) == 0);
	g.level = L(5);
	g.avg_permille = 299;
	for (i = 1; i < BC250_DPM_DOWN_HOLD_MS / 25u; i++) CHECK(run_mc(&g, 299, 82000, 25) == L(5));
	CHECK(run_mc(&g, 299, 82000, 25) == L(4));

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_set_leave(&g, 300u) == 0);
	g.level = L(5);
	g.avg_permille = 300;
	for (i = 1; i < hold_ticks; i++) CHECK(run_mc(&g, 300, 82000, 25) == L(5));
	CHECK(run_mc(&g, 300, 82000, 25) == L(4));

	/* 5. Exact RAMP_KNEE_MC boundary: 69999 mC uses 200 ms; 70000 mC uses 500 ms. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(5);
	g.avg_permille = 550;
	for (i = 1; i < BC250_DPM_DOWN_HOLD_MS / 25u; i++) CHECK(run_mc(&g, 550, 69999, 25) == L(5));
	CHECK(run_mc(&g, 550, 69999, 25) == L(4));

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(5);
	g.avg_permille = 550;
	for (i = 1; i < knee_hold_ticks; i++) CHECK(run_mc(&g, 550, 70000, 25) == L(5));
	CHECK(run_mc(&g, 550, 70000, 25) == L(4));

	/* 6. Operator-configured down_hold_ms > ramp_hold (3000 ms vs 1558 ms at 82 C) is never shortened. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	bc250_dpm_tune_default(&tune);
	tune.down_hold_ms = 3000u;
	CHECK(bc250_dpm_set_tune(&g, &tune) == 0);
	g.level = L(5);
	g.avg_permille = 550;
	for (i = 1; i < 3000u / 25u; i++) CHECK(run_mc(&g, 550, 82000, 25) == L(5));
	CHECK(run_mc(&g, 550, 82000, 25) == L(4));

	/* 7. Invalid temperature (temperature_valid == 0 with stale 82 C) does not inflate down_hold and still
	 * clamps to floor immediately via the blind-sensor rule. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(5);
	g.avg_permille = 550;
	memset(&in, 0, sizeof(in));
	in.busy_permille = 550;
	in.temperature_valid = 0;
	in.temperature_mc = 82000;
	in.dt_ms = 25;
	CHECK(bc250_dpm_step(&g, &in) == BC250_DPM_FLOOR_LEVEL && g.want == L(5));
	for (i = 2; i < BC250_DPM_DOWN_HOLD_MS / 25u; i++) {
		g.level = L(5);
		(void)bc250_dpm_step(&g, &in);
		CHECK(g.want == L(5));
	}
	g.level = L(5);
	(void)bc250_dpm_step(&g, &in);
	CHECK(g.want == L(4));

	/* 8. Thermal cap at 87 C still cuts clock immediately regardless of non-idle downshift hold. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = L(5);
	g.avg_permille = 550;
	CHECK(run_mc(&g, 550, 87000, 25) == L(4) && g.thermal_cap == L(4));
}

static void test_power_cap_and_wide_curve(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_tune t;
	struct bc250_dpm_input in;
	struct bc250_dpm_curve_state cs;
	struct bc250_clock_curve wide;
	struct bc250_joint j;
	struct bc250_joint_input jin;
	unsigned int i, err_lvl = 0, level;

	/* 1. Wide V/F curve trial lifecycle via bc250_dpm_curve_set_ex. */
	bc250_dpm_curve_init(&cs, NULL);
	for (i = 0; i < BC250_CURVE_POINTS; i++) wide.mv[i] = 750u + i * 15u;
	CHECK(bc250_dpm_curve_set_ex(&cs, &wide, 25000u, 0, &err_lvl) != BC250_CLOCK_CURVE_OK);
	CHECK(bc250_dpm_curve_set_ex(&cs, &wide, 25000u, 1, &err_lvl) == BC250_CLOCK_CURVE_OK && cs.trial);
	CHECK(bc250_dpm_curve_level_mv(&cs, BC250_DPM_THERMAL_FLOOR_LEVEL) == 750u);
	CHECK(bc250_dpm_curve_level_mv(&cs, BC250_DPM_FLOOR_LEVEL) == 750u);
	CHECK(bc250_dpm_curve_take(&cs) == 1);
	bc250_dpm_curve_applied(&cs, cs.serial);
	CHECK(bc250_dpm_curve_tick(&cs, 200u) == 0);
	CHECK(bc250_dpm_curve_keep(&cs, 0) == 1);
	cs.stored = cs.candidate;
	bc250_dpm_curve_kept(&cs, 1);
	CHECK(!cs.trial);
	CHECK(bc250_dpm_curve_reset(&cs) == 1 && bc250_dpm_curve_level_mv(&cs, BC250_DPM_THERMAL_FLOOR_LEVEL) == 820u);

	/* 2. power_cap_w tune validation: 0 or 60..150 W in 5 W steps. */
	bc250_dpm_tune_default(&t);
	CHECK(t.power_cap_w == 0u && bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_OK);
	for (i = BC250_DPM_POWER_CAP_MIN_W; i <= BC250_DPM_POWER_CAP_MAX_W; i += BC250_DPM_POWER_CAP_STEP_W) {
		t.power_cap_w = i;
		CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_OK);
	}
	{
		static const unsigned int bad[] = { 1u, 55u, 59u, 61u, 63u, 149u, 151u, 155u, 300u };
		for (i = 0; i < (unsigned int)(sizeof(bad) / sizeof(bad[0])); i++) {
			t.power_cap_w = bad[i];
			CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_POWER_CAP);
		}
	}

	/* 3. Default power_cap_w=0 does nothing even at 200 W. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	g.level = BC250_DPM_TOP_LEVEL;
	in = tick(1000, 65, 25);
	in.socket_power_mw = 200000u;
	in.power_valid = 1;
	for (i = 0; i < 80u; i++) {
		level = bc250_dpm_step(&g, &in);
		commit_ok(&g, level);
	}
	CHECK(g.level == BC250_DPM_TOP_LEVEL && !g.power_active && g.power_steps == 0u);

	/* 4. Mild overshoot (> cap): -1 level per 1000 ms down to lab floor (1000 MHz), never below floor. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	bc250_dpm_tune_default(&t);
	t.power_cap_w = 100u;
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	g.level = L(2); /* 1100 MHz */
	in = tick(1000, 65, 25);
	in.socket_power_mw = 105000u;
	in.power_valid = 1;
	for (i = 1; i < BC250_DPM_POWER_CAP_STEP_MS / 25u; i++) {
		level = bc250_dpm_step(&g, &in);
		CHECK(level == BC250_DPM_TOP_LEVEL || level >= L(2));
	}
	/* Anchor at cur=L(2) (1100 MHz): 1000 ms steps power_cap_level to L(1) (1050 MHz). */
	g.level = L(2);
	level = bc250_dpm_step(&g, &in);
	CHECK(level == L(1) && g.power_cap_level == L(1) && g.power_steps == 1u);
	CHECK(g.throttle == BC250_DPM_THROTTLE_POWER_CAP && g.power_active);
	commit_ok(&g, level);
	/* Another 1000 ms steps to L(0) (1000 MHz), then holds at L(0) on mild overshoot. */
	for (i = 0; i < BC250_DPM_POWER_CAP_STEP_MS / 25u; i++) {
		level = bc250_dpm_step(&g, &in);
		commit_ok(&g, level);
	}
	CHECK(g.level == L(0) && g.power_cap_level == L(0) && g.power_steps == 2u);
	for (i = 0; i < 80u; i++) {
		level = bc250_dpm_step(&g, &in);
		commit_ok(&g, level);
	}
	CHECK(g.level == L(0) && g.power_cap_level == L(0) && g.power_steps == 2u);

	/* 5. Sharp overshoot (> cap + 15 W): -2 levels per 1000 ms (1 Hz metrics cadence) down to thermal_floor (800 MHz). */
	in.socket_power_mw = 116000u;
	for (i = 1; i < BC250_DPM_POWER_CAP_SHARP_STEP_MS / 25u; i++) {
		level = bc250_dpm_step(&g, &in);
		CHECK(level == L(0));
	}
	level = bc250_dpm_step(&g, &in);
	CHECK(level == L(-2) && g.power_cap_level == L(-2) && g.throttle == BC250_DPM_THROTTLE_POWER_CAP);
	commit_ok(&g, level);
	for (i = 0; i < BC250_DPM_POWER_CAP_SHARP_STEP_MS / 25u; i++) {
		level = bc250_dpm_step(&g, &in);
		commit_ok(&g, level);
	}
	CHECK(g.level == BC250_DPM_THERMAL_FLOOR_LEVEL && g.power_cap_level == BC250_DPM_THERMAL_FLOOR_LEVEL);
	/* Subfloor refusal clamps power_cap_level back up to lab floor. */
	bc250_dpm_subfloor_refused(&g);
	CHECK(g.power_cap_level == BC250_DPM_FLOOR_LEVEL);

	/* 6. Deadband (96..100 W) holds cap; stale/invalid power holds cap; <= 95 W releases +1 level / 2000 ms. */
	g.level = L(0);
	in.socket_power_mw = 98000u;
	for (i = 0; i < 120u; i++) { level = bc250_dpm_step(&g, &in); commit_ok(&g, level); }
	CHECK(g.power_cap_level == L(0) && g.power_releases == 0u);
	in.power_valid = 0; in.socket_power_mw = 50000u;
	for (i = 0; i < 120u; i++) { level = bc250_dpm_step(&g, &in); commit_ok(&g, level); }
	CHECK(g.power_cap_level == L(0) && g.power_releases == 0u);
	in.power_valid = 1; in.socket_power_mw = 95000u;
	for (i = 1; i < BC250_DPM_POWER_CAP_RELEASE_MS / 25u; i++) {
		level = bc250_dpm_step(&g, &in); commit_ok(&g, level);
		CHECK(g.power_cap_level == L(0));
	}
	level = bc250_dpm_step(&g, &in); commit_ok(&g, level);
	CHECK(g.power_cap_level == L(1) && g.power_releases == 1u);

	/* 7. Thermal precedence: at >= 87 C thermal wins attribution over power cap when thermal <= power. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	g.level = L(10);
	g.power_cap_level = L(8);
	g.power_active = 1;
	in = tick(1000, 90, 25);
	in.socket_power_mw = 98000u;
	in.power_valid = 1;
	level = bc250_dpm_step(&g, &in);
	CHECK(level == BC250_DPM_THERMAL_FLOOR_LEVEL && g.throttle == BC250_DPM_THROTTLE_THERMAL_HARD);

	/* 8. Joint Power Arm reacts to power_constrained on a cool die and waits until cap clears to release. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	bc250_joint_init(&j);
	g.level = L(10);
	g.avg_permille = 900u;
	g.power_cap_level = L(6);
	g.power_active = 1;
	in = tick(950, 65, 25);
	in.socket_power_mw = 98000u;
	in.power_valid = 1;
	for (i = 0; i < BC250_JOINT_ENGAGE_MS / 25u; i++) {
		level = bc250_dpm_step(&g, &in);
		commit_ok(&g, level);
		bc250_joint_read(&g, &in, &jin);
		CHECK(jin.power_constrained == 1 && jin.cool == 0);
		jin.cpu_ready = 1;
		jin.base_mhz = 3500u;
		(void)bc250_joint_step(&j, &jin);
	}
	CHECK(j.cap_mhz == 3300u && j.engages == 1u);
}

/*
 * The order of the rules inside one step.
 *
 * The step is a chain of rules whose later members read what the earlier ones wrote. Two rules that
 * change places can leave the clock of the tick exactly where it was and still change what the governor
 * remembers, or the reason it reports. Each case below is the shortest input that tells one pair apart,
 * and takes its expected value from that pair's own rule in docs/design/dpm.md. Each was proved by an
 * exchange of the two, calls or arms of one chain, in a copy of bc250_dpm.c and a run of the whole suite
 * against it: the pair's own case fails every time. Two of the four swaps break nothing else in the suite's 312 million checks; the
 * high-clock swap also breaks the six burst cases, and the load swap much of the load suite.
 */
static void test_rule_order(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_tune t;
	struct bc250_dpm_input in;
	unsigned int i, level, steps, rnd = 12345u;
	int mc = 70000, dir = 1;

	/* The recall ages before the thermal chain. "A thermal cap below the recalled level ... puts the
	 * running level in its place" (docs/design/dpm.md, the recall of the ramp), and the cap that rule
	 * reads is the one in force when the tick begins. Here 2000 MHz is the confirmed level, the clock runs
	 * at the lab floor, and the tick is at 88 C, where the backstop takes the cap to one level under the
	 * running clock in this same tick (a fresh governor holds no hot step back). At the head of the tick
	 * the cap was still the ceiling, which is not below the recalled level, so the recall keeps 2000 MHz
	 * and its window ages by the tick. With the chain first the cap would already be under the recalled
	 * level, and the recall would fall back to the running level with its window at zero. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	bc250_dpm_commit(&g, BC250_DPM_FLOOR_LEVEL);
	bc250_dpm_recall_confirm(&g, BC250_DPM_TOP_LEVEL, 0);
	in = tick(900u, 88, 25u);
	in.ring_busy = 1;
	(void)bc250_dpm_step(&g, &in);
	CHECK(g.thermal_cap == BC250_DPM_FLOOR_LEVEL - 1u);
	CHECK(g.recall_valid && g.recall_level == BC250_DPM_TOP_LEVEL);
	CHECK(g.recall_ms == 25u);

	/* Inside the chain under the hot threshold, the high-clock zone's step stands before the band that
	 * holds a release. The zone "lowers a cap above DpmThermalHighZoneMHz by one level at once, and then
	 * by one level each 1500 ms" (docs/design/dpm.md, the rate rule and the high-clock zone), while the
	 * band starts one degree under the zone's own threshold and so is true from the threshold up as well.
	 * With the zone at 1800 MHz and the cap at 1950 MHz, one tick at the threshold of 80 C must take a
	 * level off the cap, because a fresh governor holds no zone step back. With the two arms the other way
	 * round the band would hold the cap where it is, which is the case the zone exists for. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC,
				     BC250_DPM_HIGH_ZONE_MC, 1800u) == BC250_DPM_BURST_OK);
	bc250_dpm_commit(&g, BC250_DPM_FLOOR_LEVEL);
	g.thermal_cap = BC250_DPM_TOP_LEVEL - 1u;
	in = tick(900u, 80, 25u);
	in.ring_busy = 1;
	(void)bc250_dpm_step(&g, &in);
	CHECK(g.high_steps == 1u && g.high_holds == 0u);
	CHECK(g.thermal_cap == BC250_DPM_TOP_LEVEL - 2u);

	/* The rate rule runs after the thermal chain. It "starts from the lower of the cap and the clock"
	 * (docs/design/dpm.md, the rate rule), which is the cap the chain has already set in this tick, and it
	 * names the reason of the tick last. The ramp below rises 100 mC a tick (4 C/s) from 83 C, so the fit
	 * is over its threshold from the fortieth tick and confirmed 500 ms later, by which time the reading
	 * is above 87 C and the backstop runs in the same tick. The backstop calls such a tick a soft thermal
	 * hold. From the hot threshold up to the critical one no other rule reports the zone reason, so a tick
	 * that reports the zone is the rate rule acting after the backstop. The step's own counter is the
	 * levels it took off the cap it found. With the two the other way round the backstop's reason would
	 * stand. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC,
				     BC250_DPM_HIGH_ZONE_MC, BC250_DPM_HIGH_ZONE_MHZ) == BC250_DPM_BURST_OK);
	bc250_dpm_commit(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 200u && g.rate_steps == 0u; i++) {
		in = tick(900u, 0, 25u);
		in.temperature_mc = 83000 + (int)(i * 100u);
		in.ring_busy = 1;
		level = bc250_dpm_step(&g, &in);
		bc250_dpm_commit(&g, level);
	}
	CHECK(g.rate_steps == 1u);
	CHECK(in.temperature_mc >= BC250_DPM_HOT_MC && in.temperature_mc < BC250_DPM_CRITICAL_MC);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_ZONE);
	CHECK(g.rate_cap_from > g.thermal_cap);
	CHECK(g.rate_levels == g.rate_cap_from - g.thermal_cap);

	/* The limits run after the load, so want stays the load's own answer and the clock alone is
	 * bounded. */
	init_old(&g, BC250_DPM_TOP_LEVEL);
	bc250_dpm_commit(&g, BC250_DPM_FLOOR_LEVEL);
	g.thermal_cap = BC250_DPM_FLOOR_LEVEL;
	in = tick(1000u, 60, 25u);
	level = bc250_dpm_step(&g, &in);
	CHECK(g.want > BC250_DPM_FLOOR_LEVEL);
	CHECK(level == BC250_DPM_FLOOR_LEVEL);
	CHECK(g.throttle == BC250_DPM_THROTTLE_THERMAL_SOFT);

	/* A deterministic thermal walk between 50 and 92 C under a heavy load, with the default rules on and
	 * the burst rules configured, so the soft zone, the backstop, the release rules and the rate rule all
	 * act, and often in the same tick. A sensor gap every 64th tick exercises the blind arm. The walk is
	 * not an order case: it is here so that the chain runs together over a long input, and it asserts the
	 * relations its own counters must keep, not the values of one recorded run. Its ceiling is 2000 MHz,
	 * so the high-clock zone (which acts above that clock) cannot act in it; the case above covers that
	 * rule, test_zone the zone's own step and test_soft_release the soft release. */
	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	t = g.tune;
	CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
	CHECK(bc250_dpm_burst_config(&g, BC250_DPM_RATE_MC_PER_S, BC250_DPM_RATE_FROM_MC,
				     BC250_DPM_HIGH_ZONE_MC, BC250_DPM_HIGH_ZONE_MHZ) == BC250_DPM_BURST_OK);
	bc250_dpm_commit(&g, BC250_DPM_TOP_LEVEL);
	for (i = 0; i < 20000u; i++) {
		rnd = rnd * 1103515245u + 12345u;
		mc += dir * (int)((rnd >> 16) % 400u);
		if (mc > 92000) dir = -1;
		if (mc < 50000) dir = 1;
		in = tick(850u + ((rnd >> 8) % 160u), 0, 25u);
		in.temperature_mc = mc;
		in.temperature_valid = ((rnd >> 4) % 64u) != 0u;
		in.ring_busy = 1;
		steps = g.rate_steps;
		level = bc250_dpm_step(&g, &in);
		/* In the tick of a rate step the cap stands under the one that the step found. A later release
		 * may take it over that one again. */
		if (g.rate_steps != steps) CHECK(g.rate_cap_from > g.thermal_cap);
		bc250_dpm_commit(&g, level);
	}
	printf("rule order: cap %u, rate %u steps %u levels from %u, zone %u steps %u ticks, "
	       "events %u, warm %u, ramp %u\n",
	       g.thermal_cap, g.rate_steps, g.rate_levels, g.rate_cap_from, g.zone_steps, g.zone_ticks,
	       g.thermal_events, g.warm_holds, g.ramp_holds);
	/* Every rule the walk is built to reach acted at least once. */
	CHECK(g.rate_steps > 0u && g.thermal_events > 0u && g.zone_ticks > 0u);
	CHECK(g.warm_holds > 0u && g.ramp_holds > 0u);
	/* A rate step takes at least one level off the cap it found, and the zone steps only on a tick it
	 * counts, so neither counter can run ahead of the other. */
	CHECK(g.rate_levels >= g.rate_steps);
	CHECK(g.zone_ticks >= g.zone_steps);
	/* No rule takes the cap under its own bottom or over the ceiling, and a rate step finds a cap that it
	 * can lower. */
	CHECK(g.rate_cap_from > BC250_DPM_FLOOR_LEVEL && g.rate_cap_from <= g.max_level);
	CHECK(g.thermal_cap >= cap_bottom(&g) && g.thermal_cap <= g.max_level);
}

/* ---- the limits of the settings ------------------------------------------------------------------ */

/* A value exactly at a limit is accepted, and the next one outside is refused. `at` changes one field of a default tune.
 * Another rule may refuse the accepted value (the order of the thresholds), so only the error of this field counts. */
static void tune_limits(size_t at, unsigned int lowest, unsigned int highest, enum bc250_dpm_tune_error error)
{
	const unsigned int value[4] = { lowest, highest, highest + 1u, lowest - 1u };
	unsigned int i;

	for (i = 0; i < (lowest ? 4u : 3u); i++) {
		struct bc250_dpm_tune t;

		bc250_dpm_tune_default(&t);
		if (error == BC250_DPM_TUNE_THERMAL) bc250_dpm_tune_zone_off(&t);	/* no deadband with the zone */
		memcpy((unsigned char *)&t + at, &value[i], sizeof(value[i]));
		CHECK((bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == error) == (i >= 2u));
	}
}

static void test_setting_limits(void)
{
	struct bc250_dpm_governor g;
	struct bc250_dpm_tune t;
	struct bc250_dpm_request r;
	struct bc250_dpm_decision d;
	enum bc250_dpm_busy_source source;
	unsigned int i;

#define LIMITS(field, lowest, highest, error) tune_limits(offsetof(struct bc250_dpm_tune, field), lowest, highest, error)
	LIMITS(up_permille, BC250_DPM_TUNE_MIN_PERMILLE, BC250_DPM_TUNE_MAX_PERMILLE, BC250_DPM_TUNE_RANGE);
	LIMITS(target_permille, BC250_DPM_TUNE_MIN_PERMILLE, BC250_DPM_TUNE_MAX_PERMILLE, BC250_DPM_TUNE_RANGE);
	LIMITS(down_permille, BC250_DPM_TUNE_MIN_PERMILLE, BC250_DPM_TUNE_MAX_PERMILLE, BC250_DPM_TUNE_RANGE);
	LIMITS(down_hold_ms, BC250_DPM_TUNE_MIN_HOLD_MS, BC250_DPM_TUNE_MAX_HOLD_MS, BC250_DPM_TUNE_HOLD);
	LIMITS(floor_level, BC250_DPM_FLOOR_LEVEL, BC250_DPM_TOP_LEVEL, BC250_DPM_TUNE_FLOOR);
	LIMITS(hot_step_ms, BC250_DPM_TUNE_MIN_HOT_STEP_MS, BC250_DPM_TUNE_MAX_HOT_STEP_MS, BC250_DPM_TUNE_THERMAL);
	LIMITS(soft_delta_mc, BC250_DPM_TUNE_MIN_SOFT_DELTA_MC, BC250_DPM_TUNE_MAX_SOFT_DELTA_MC, BC250_DPM_TUNE_THERMAL);
	LIMITS(soft_step_ms, BC250_DPM_TUNE_MIN_SOFT_STEP_MS, BC250_DPM_TUNE_MAX_SOFT_STEP_MS, BC250_DPM_TUNE_THERMAL);
	LIMITS(zone_step_ms, BC250_DPM_TUNE_MIN_ZONE_STEP_MS, BC250_DPM_TUNE_MAX_ZONE_STEP_MS, BC250_DPM_TUNE_ZONE);
	LIMITS(zone_lead_ms, 0u, BC250_DPM_TUNE_MAX_ZONE_LEAD_MS, BC250_DPM_TUNE_ZONE);
	LIMITS(power_cap_w, BC250_DPM_POWER_CAP_MIN_W, BC250_DPM_POWER_CAP_MAX_W, BC250_DPM_TUNE_POWER_CAP);
#undef LIMITS
	/* The zone's delta, with the widest soft release above it: the deadband of 500 is met exactly at the top. */
	bc250_dpm_tune_default(&t);
	t.soft_delta_mc = BC250_DPM_TUNE_MAX_SOFT_DELTA_MC;
	t.zone_delta_mc = BC250_DPM_TUNE_MIN_ZONE_DELTA_MC;
	CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_OK);
	t.zone_delta_mc = BC250_DPM_TUNE_MAX_ZONE_DELTA_MC;
	CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_OK);
	/* A step down that lands exactly at the raise threshold is refused by no rule: 21 x 800 = 20 x 840. */
	bc250_dpm_tune_default(&t);
	t.up_permille = 840u;
	t.target_permille = 820u;
	t.down_permille = 799u;
	CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) != BC250_DPM_TUNE_LOWERING);
	t.down_permille = 800u;
	CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_LOWERING);
	/* The default writes each field: a tune on the stack has no value of its own. */
	memset(&t, 0xA5, sizeof(t));
	bc250_dpm_tune_default(&t);
	CHECK(bc250_dpm_tune_check(&t, BC250_DPM_TOP_LEVEL) == BC250_DPM_TUNE_OK && t.zone_step_ms == BC250_DPM_ZONE_STEP_MS);

	bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_config(&g, 500u, BC250_DPM_IDLE_MIN_HOLD_MS, BC250_DPM_IDLE_MAX_BUSY_PERMILLE) == BC250_DPM_IDLE_OK);
	CHECK(bc250_dpm_idle_config(&g, 500u, BC250_DPM_IDLE_MAX_HOLD_MS, 0u) == BC250_DPM_IDLE_OK);
	CHECK(bc250_dpm_idle_config(&g, 500u, BC250_DPM_IDLE_MIN_HOLD_MS - 1u, 0u) == BC250_DPM_IDLE_HOLD);
	CHECK(bc250_dpm_idle_config(&g, 500u, BC250_DPM_IDLE_MAX_HOLD_MS + 1u, 0u) == BC250_DPM_IDLE_HOLD);
	CHECK(bc250_dpm_idle_config(&g, 500u, 1000u, BC250_DPM_IDLE_MAX_BUSY_PERMILLE + 1u) == BC250_DPM_IDLE_BUSY);

	CHECK(bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MIN_MS) && g.sustain_hold_ms == BC250_DPM_SUSTAIN_MIN_MS);
	CHECK(!bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MIN_MS - 1u) && g.sustain_hold_ms == 0u);
	CHECK(bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MAX_MS) && g.sustain_hold_ms == BC250_DPM_SUSTAIN_MAX_MS);
	CHECK(!bc250_dpm_sustain_config(&g, BC250_DPM_SUSTAIN_MAX_MS + 1u) && g.sustain_hold_ms == 0u);

	for (i = 0; i < 2u; i++) {
		static const unsigned int rate[2] = { BC250_DPM_RATE_MIN_MC_PER_S, BC250_DPM_RATE_MAX_MC_PER_S };
		static const unsigned int from[2] = { BC250_DPM_RATE_MIN_FROM_MC, BC250_DPM_RATE_MAX_FROM_MC };
		static const unsigned int high[2] = { BC250_DPM_HIGH_ZONE_MIN_MC, BC250_DPM_HIGH_ZONE_MAX_MC };
		const unsigned int out = i ? 1u : 0u - 1u;

		CHECK(bc250_dpm_burst_config(&g, rate[i], from[i], high[i], BC250_CLOCK_FLOOR_MHZ) == BC250_DPM_BURST_OK);
		CHECK(g.rate_mc_per_s == rate[i] && g.rate_from_mc == from[i] && g.high_mc == high[i] &&
		      g.high_level == BC250_DPM_FLOOR_LEVEL);
		CHECK(bc250_dpm_burst_config(&g, rate[i] + out, from[i], high[i], 2000u) == BC250_DPM_BURST_RATE);
		CHECK(bc250_dpm_burst_config(&g, rate[i], from[i] + out, high[i], 2000u) == BC250_DPM_BURST_FROM);
		CHECK(bc250_dpm_burst_config(&g, rate[i], from[i], high[i] + out, 2000u) == BC250_DPM_BURST_HIGH);
	}

	/* The busy share: never above the whole, and rounded to the nearest permille (one sample of 16 is 62.5). */
	CHECK(bc250_dpm_busy_permille(0u, 0u, 1001u, &source) == 1000u && source == BC250_DPM_BUSY_SUBMIT);
	CHECK(bc250_dpm_busy_permille(16u, 1u, 0u, &source) == 63u && source == BC250_DPM_BUSY_GRBM);

	/* A refused start holds the floor, whatever the memory of the decision held before. */
	memset(&r, 0, sizeof(r));
	memset(&d, 0xA5, sizeof(d));
	bc250_dpm_decide(&r, &d);
	CHECK(d.reason == BC250_DPM_REASON_NO_SMU && d.mode == BC250_DPM_MODE_FIXED && d.max_mhz == BC250_CLOCK_FLOOR_MHZ &&
	      d.max_level == BC250_DPM_FLOOR_LEVEL);
}

/* The three timers of the power ceiling (over it, far over it, under it) count time without a break. One tick before
 * the end something interrupts, and the whole time must pass again. The same ceiling set again is no interruption. */
static void test_power_timers(void)
{
	enum { BAND, OVER, SHARP, UNDER, NO_READING, ZERO, LATE, OTHER_CEILING, OFF_AND_ON, SAME_CEILING, BREAKS };
	static const unsigned int mw[4] = { 98000u, 105000u, 116000u, 90000u };
	static const unsigned int need[4] = { 0u, BC250_DPM_POWER_CAP_STEP_MS / 25u, BC250_DPM_POWER_CAP_SHARP_STEP_MS / 25u,
					      BC250_DPM_POWER_CAP_RELEASE_MS / 25u };
	unsigned int run, stop, i;

	for (run = OVER; run <= UNDER; run++)
		for (stop = BAND; stop < BREAKS; stop++) {
			struct bc250_dpm_governor g;
			struct bc250_dpm_tune t;
			struct bc250_dpm_input in = tick(1000, 65, 25), other;

			if (stop == run) continue;
			bc250_dpm_init(&g, BC250_DPM_TOP_LEVEL);
			bc250_dpm_tune_default(&t);
			t.power_cap_w = 100u;
			CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
			g.level = g.power_cap_level = L(5);
			in.socket_power_mw = mw[run];
			in.power_valid = 1;
			for (i = 1; i < need[run]; i++) (void)bc250_dpm_step(&g, &in);
			CHECK(g.power_cap_level == L(5) && g.power_steps + g.power_releases == 0u);

			other = in;
			if (stop <= UNDER) other.socket_power_mw = mw[stop];
			if (stop == NO_READING) other.power_valid = 0;
			if (stop == ZERO) other.socket_power_mw = 0u;
			if (stop == LATE) other.dt_ms = BC250_DPM_MAX_DT_MS + 1u;
			if (stop < OTHER_CEILING) {
				(void)bc250_dpm_step(&g, &other);
			} else {
				if (stop == OFF_AND_ON) {
					t.power_cap_w = 0u;
					CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
					CHECK(g.power_cap_level == g.max_level && !g.power_active);	/* at once */
					g.power_cap_level = L(5);
				}
				t.power_cap_w = stop == OTHER_CEILING ? 95u : 100u;
				t.down_hold_ms += 250u;
				CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
			}
			CHECK(g.power_cap_level == L(5) && g.power_steps + g.power_releases == 0u);
			for (i = 1; i <= need[run]; i++) {
				(void)bc250_dpm_step(&g, &in);
				if (g.power_steps + g.power_releases != 0u) break;
			}
			CHECK(i == (stop == SAME_CEILING ? 1u : need[run]));
			CHECK(g.power_cap_level == (run == OVER ? L(4) : run == SHARP ? L(3) : L(6)));
		}
}

/* ---- the replay --------------------------------------------------------------------------------- */

enum { REPLAY_DEFAULT, REPLAY_OLD_THERMAL, REPLAY_COMPUTE, REPLAY_POWER, REPLAY_TUNED, REPLAY_REFUSED, REPLAY_STABLE,
       REPLAY_MIXED, REPLAY_COUNT };

/* A start as the KMD configures it, then the difference of the setting. */
static void replay_start(struct bc250_dpm_governor *g, unsigned int setting)
{
	struct bc250_dpm_tune t;
	struct bc250_dpm_compute c;

	if (setting == REPLAY_OLD_THERMAL) {
		init_old(g, (unsigned int)bc250_dpm_level_of(1500));
		t = g->tune;
		t.soft_delta_mc = 4000u;		/* the soft release alone, without the zone */
		CHECK(bc250_dpm_set_tune(g, &t) == BC250_DPM_TUNE_OK);
		return;
	}
	burst_init(g, setting == REPLAY_TUNED ? BC250_DPM_OC_TOP_LEVEL : BC250_DPM_TOP_LEVEL);
	CHECK(bc250_dpm_idle_config(g, BC250_DPM_IDLE_MHZ, BC250_DPM_IDLE_HOLD_MS, BC250_DPM_IDLE_BUSY_PERMILLE) ==
	      BC250_DPM_IDLE_OK);
	CHECK(bc250_dpm_sustain_config(g, BC250_DPM_SUSTAIN_MS));
	bc250_dpm_compute_default(&c);
	c.on = setting == REPLAY_COMPUTE || setting == REPLAY_MIXED;
	CHECK(bc250_dpm_set_compute(g, &c) == BC250_DPM_TUNE_OK);
	t = g->tune;
	if (setting == REPLAY_POWER) t.power_cap_w = 100u;
	if (setting == REPLAY_TUNED) {
		t.up_permille = 850u; t.target_permille = 750u; t.down_permille = 600u; t.down_hold_ms = 750u;
		t.floor_level = 14u; t.hot_step_ms = 500u; t.zone_step_ms = 1500u; t.zone_lead_ms = 8000u;
	}
	CHECK(bc250_dpm_set_tune(g, &t) == BC250_DPM_TUNE_OK);
}

static unsigned int replay(unsigned int setting, unsigned int *throttles, unsigned int *joints)
{
	static const int warm[8] = { 62000, 72000, 78000, 80500, 83000, 85000, 87500, 90500 };
	static const int climb[8] = { 5, 10, 25, 40, 50, 75, 100, 200 };	/* mC in one tick */
	struct bc250_dpm_governor g;
	struct bc250_dpm_session session;
	struct bc250_dpm_input in;
	struct bc250_joint joint;
	struct bc250_joint_input ji;
	unsigned int seed = 1977u + setting, hash = 2166136261u, i, left = 0, dt = 25u, target, before, cap, serial = 0, base = 3500u;
	int die = 60000, die_goal = 60000, die_step = 250, load = 0, load_goal = 0, watt = 60, watt_goal = 60, down = 0, ready = 1;
	unsigned int spread = 0;

	replay_start(&g, setting);
	memset(&session, 0, sizeof(session));
	memset(&in, 0, sizeof(in));
	bc250_joint_init(&joint);
	for (i = 0; i < 100000u; i++) {
		if (left == 0u) {
			left = 40u + replay_next(&seed, 500u);
			dt = replay_next(&seed, 3u) == 0u ? 50u : 25u;
			die_goal = warm[replay_next(&seed, 8u)] + (int)replay_next(&seed, 5u) * 250;
			die_step = climb[replay_next(&seed, 8u)];
			load_goal = replay_next(&seed, 3u) == 0u ? (int)replay_next(&seed, 7u) * 10 : (int)replay_next(&seed, 21u) * 50;
			watt_goal = 70 + (int)replay_next(&seed, 13u) * 5;	/* around the ceiling of 100 W and its sharp 115 W */
			spread = replay_next(&seed, 5u) * 1000u;
			in.ring_busy = load_goal > 60 || replay_next(&seed, 4u) == 0u;
			in.sdma_permille = replay_next(&seed, 4u) == 0u ? replay_next(&seed, 11u) * 20u : 0u;
			in.compute_work = replay_next(&seed, 2u);
			in.power_valid = replay_next(&seed, 8u) != 0u;
			ready = replay_next(&seed, 12u) != 0u;
			base = replay_next(&seed, 10u) == 0u ? BC250_JOINT_MIN_MHZ : 2800u + 100u * replay_next(&seed, 8u);
			down = replay_next(&seed, 40u) == 0u;		/* a power transition of the system */
			if (replay_next(&seed, 6u) == 0u) serial++;	/* a new voltage curve */
			if (replay_next(&seed, 30u) == 0u) bc250_dpm_recall_forget(&g);
			if (setting == REPLAY_STABLE || setting == REPLAY_MIXED) g.stable = replay_next(&seed, 5u) == 0u;
			if (setting == REPLAY_MIXED) {
				struct bc250_dpm_tune t = g.tune;

				t.power_cap_w = replay_next(&seed, 3u) == 0u ? 60u + 5u * replay_next(&seed, 19u) : 0u;
				t.zone_lead_ms = 5000u * replay_next(&seed, 3u);
				t.floor_level = replay_next(&seed, 5u) == 0u ? 12u + replay_next(&seed, 9u) : BC250_DPM_FLOOR_LEVEL;
				CHECK(bc250_dpm_set_tune(&g, &t) == BC250_DPM_TUNE_OK);
			}
		}
		left--;
		die = replay_walk(die, die_goal, die_step);
		load = replay_walk(load, load_goal, 50);
		watt = replay_walk(watt, watt_goal, 5);
		in.dt_ms = replay_next(&seed, 200u) != 0u ? dt : 500u;		/* now and then a late one */
		in.busy_permille = (unsigned int)load;
		in.temperature_mc = die;
		in.temperature_valid = replay_next(&seed, 400u) != 0u;
		in.curve_serial = serial;
		in.socket_power_mw = (unsigned int)watt * 1000u;
		in.socket_power_avg_mw = (unsigned int)watt * 1000u - 2000u + spread;

		/* The order of a tick in the KMD (DpmGovernTick). */
		target = bc250_dpm_step(&g, &in);
		hash = replay_mix(hash, g.throttle * 256u + g.want);
		hash = replay_mix(hash, g.thermal_cap * 256u + g.power_cap_level);
		hash = replay_mix(hash, (unsigned int)(g.hot + 2 * g.zone + 4 * g.idle + 8 * g.recall_used + 16 * g.sustain_used +
						       32 * g.ramp_fast_used + 64 * g.compute_set + 128 * g.zone_lead_ok));
		hash = replay_mix(hash, (unsigned int)g.zone_lead_mc);
		hash = replay_mix(hash, (unsigned int)g.rate_last_mc_per_s);
		*throttles |= 1u << g.throttle;
		bc250_joint_read(&g, &in, &ji);
		ji.cpu_ready = ready;
		ji.base_mhz = base;
		cap = joint.cap_mhz;
		hash = replay_mix(hash, bc250_joint_step(&joint, &ji) * 16u + joint.reason);
		*joints |= 1u << joint.reason;
		if (bc250_joint_relaxed(cap, joint.cap_mhz)) target = bc250_dpm_recall_revoke(&g, target);
		target = bc250_dpm_system_down_target(target, down);
		switch (bc250_dpm_session_step(&session, target, in.dt_ms)) {
		case BC250_DPM_SESSION_SET: session.marked = 1; hash = replay_mix(hash, 1u); break;
		case BC250_DPM_SESSION_CLEAR: session.marked = 0; session.floor_ms = 0; hash = replay_mix(hash, 2u); break;
		default: break;
		}
		hash = replay_mix(hash, target);
		if (target == g.level) continue;
		before = g.level;
		if (replay_next(&seed, 50u) != 0u) {
			bc250_dpm_commit(&g, target);
			if (g.level != before) bc250_dpm_recall_confirm(&g, g.level, serial);
		} else if (setting == REPLAY_REFUSED && replay_next(&seed, 8u) == 0u) {
			if (g.idle) bc250_dpm_idle_refused(&g);		/* the SMU refused the point for good */
			else if (target < BC250_DPM_FLOOR_LEVEL) bc250_dpm_subfloor_refused(&g);
		}
	}
	/* What the status page shows of the whole run. */
	hash = replay_mix(hash, g.raises); hash = replay_mix(hash, g.lowers); hash = replay_mix(hash, g.thermal_events);
	hash = replay_mix(hash, g.soft_releases); hash = replay_mix(hash, g.compute_entries); hash = replay_mix(hash, g.compute_ticks);
	hash = replay_mix(hash, g.floor_ticks); hash = replay_mix(hash, g.warm_holds); hash = replay_mix(hash, g.ramp_holds);
	hash = replay_mix(hash, g.recall_raises); hash = replay_mix(hash, g.recall_revokes); hash = replay_mix(hash, g.idle_entries);
	hash = replay_mix(hash, g.idle_exits); hash = replay_mix(hash, g.idle_refusals); hash = replay_mix(hash, g.idle_total_ms);
	hash = replay_mix(hash, g.idle_fast_exits); hash = replay_mix(hash, g.idle_slow_exits); hash = replay_mix(hash, g.zone_steps);
	hash = replay_mix(hash, g.zone_ticks); hash = replay_mix(hash, g.zone_lead_gaps); hash = replay_mix(hash, g.zone_idle_holds);
	hash = replay_mix(hash, g.rate_steps); hash = replay_mix(hash, g.rate_levels); hash = replay_mix(hash, g.high_steps);
	hash = replay_mix(hash, g.high_holds); hash = replay_mix(hash, g.sustain_raises); hash = replay_mix(hash, g.sustain_refusals);
	hash = replay_mix(hash, g.ramp_fast_raises); hash = replay_mix(hash, g.power_steps); hash = replay_mix(hash, g.power_releases);
	hash = replay_mix(hash, joint.engages); hash = replay_mix(hash, joint.steps_down);
	hash = replay_mix(hash, joint.steps_up); hash = replay_mix(hash, joint.releases);
	return hash;
}

static void test_replay(void)
{
	static const struct { const char *name; unsigned int want; } run[REPLAY_COUNT] = {
		{ "default", 0x83EC86CAu }, { "old thermal", 0x1B5991FBu }, { "compute", 0xB1F9E65Fu }, { "power limit", 0x9CD2227Eu },
		{ "tuned", 0x0AF840A0u }, { "refused", 0xFC905A51u }, { "stable", 0xF2FD6065u }, { "mixed", 0x27334FF6u },
	};
	unsigned int i, throttles = 0, joints = 0;

	for (i = 0; i < REPLAY_COUNT; i++) {
		unsigned int got = replay(i, &throttles, &joints);

		if (got != run[i].want) printf("replay \"%s\": 0x%08X, expected 0x%08X\n", run[i].name, got, run[i].want);
		CHECK(got == run[i].want);
	}
	/* The replay is worth something only when it reaches the rules. The KMD alone sets the other two throttle reasons
	 * (SMU and FIXED) and the state OFF of the joint arm. */
	CHECK(throttles == (((1u << BC250_DPM_THROTTLE_COUNT) - 1u) & ~(1u << BC250_DPM_THROTTLE_SMU) &
			    ~(1u << BC250_DPM_THROTTLE_FIXED)));
	CHECK(joints == (((1u << BC250_JOINT_REASON_COUNT) - 1u) & ~(1u << BC250_JOINT_OFF)));
	if (failures) printf("replay reached throttles 0x%X, joint states 0x%X\n", throttles, joints);
}

int main(void)
{
	test_setting_limits();
	test_power_timers();
	test_replay();
	test_rule_order();
	test_table();
	test_allowlist();
	test_decide();
	test_decide_unclean_ends();
	test_confirmed_survives_headless_starts();
	test_oc_tiers();
	test_load_steps();
	test_no_oscillation();
	test_thermal();
	test_stable_and_failure();
	test_session();
	test_busy_source();
	test_idle();
	test_idle_desktop();
	test_joint();
	test_joint_read();
	test_joint_traces();
	test_curve();
	test_tune_check();
	test_tune_no_oscillation();
	test_floor();
	test_warm();
	test_reentry();
	test_soft_release();
	test_plant();
	test_zone();
	test_zone436();
	test_zone_dip();
	test_zone_idle();
	test_zone_idle_rise();
	test_zone_quiet_gate();
	test_zone_stall();
	test_zone_lead_bound();
	test_zone_sensor_gap();
	test_zone_backstop_timing();
	test_zone_traces();
	test_ramp();
	test_ramp_recall();
	test_plant367_stall();
	test_plant367();
	test_subfloor();
	test_compute();
	test_burst_config();
	test_burst_rate_fit();
	test_burst_rate();
	test_burst_high_zone();
	test_burst281();
	test_burst_traces();
	test_burst_regression();
	test_ramp_fast();
	test_ramp_fast_bd329();
	test_sustain_bd329();
	test_sustain_guard();
	test_sustain_no_oscillation();
	test_ramp_down_hold();
	test_power_cap_and_wide_curve();
	printf("dpm policy: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
