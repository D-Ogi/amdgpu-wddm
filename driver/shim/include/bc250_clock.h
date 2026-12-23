/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bc250_board_envelope.h"
/* Fixed-clock startup transaction. Caller supplies the single serialized SMU owner. */
#ifndef BC250_CLOCK_H
#define BC250_CLOCK_H

struct bc250_clock_io {
    void *context;
    /* begin/end exclude every mailbox client for the entire transaction. A
     * driver-local lock is insufficient if bc250rd still accesses SMU directly. */
    int (*begin)(void *context);
    void (*end)(void *context);
    int (*temperature)(void *context, int *millidegrees_c);
    /* Return zero only after transport and firmware both report success. */
    int (*message)(void *context, unsigned int message, unsigned int parameter,
                   unsigned int *value);
    /* Optional (NULL: re-read at once). Waits at least usec between the settle reads below. */
    void (*delay)(void *context, unsigned int usec);
};
struct bc250_clock_report {
    unsigned int requested_mhz, requested_mv, expected_vid;
    unsigned int initial_mhz, initial_vid, staged_vid, voltage_staged;
    unsigned int observed_mhz, observed_vid;
    unsigned int messages_attempted, messages_completed;
    int temperature_mc, status;
    unsigned int ready;
    unsigned int settle_reads;  /* GetGfxFrequency re-reads while the clock was on its way */
};
#define BC250_CLOCK_INVALID (-22)
#define BC250_CLOCK_TOO_HOT (-1001)
#define BC250_CLOCK_MISMATCH (-1002)
#define BC250_CLOCK_STATE_INVALID (-1003)

/* The operating points this driver may request (docs/design/dpm.md). One table serves the fixed
 * lab point (level BC250_DPM_FLOOR_LEVEL), the governor's steps and the administrator's escape: a point is
 * admitted only on the 100 MHz grid, with a voltage at or above bc250_clock_floor_mv() for that clock and at
 * or below the ceiling. Up to 0.7.207 that floor was the table's own line, which forbade every undervolt;
 * since 0.7.210 it is the line less BC250_CURVE_UNDERVOLT_MV, never under BC250_CLOCK_FLOOR_MV, so that the
 * operator's V/F curve has a bounded band to work in (docs/design/tuner.md). Anchors: 1000 MHz / 820 mV, the lab point under Windows since E04 (facts M22);
 * 1500 MHz / 918.75 mV (VID 101), the firmware's own point (facts M22, M47); 2000 MHz / 1000 mV, the
 * DPM ceiling, 61 mV above the community curve's interpolated 939 mV and 129 mV
 * below amdgpu's overdrive maximum of 1129 mV. Linear between anchors, rounded up to a whole mV.
 * Below the lab floor the table holds five points, 900 down to 500 MHz, all at the floor's 820 mV
 * (VID 116): a lower clock at the voltage the part is known to run at, never an undervolt, and the
 * anchors' line is not extrapolated below its lowest anchor. Two of them, 900 and 800 MHz, are the
 * thermal cap's (0.7.205: a clock under 1000 MHz is allowed when Tctl reaches 87 C). 500 MHz is the idle
 * point (0.7.207: when the lab has no work, its GPU clock is 500 MHz). 700 and 600 MHz
 * keep the 100 MHz grid whole, so that a level stays (mhz - MIN) / STEP; no rule of the governor selects
 * them, and only an administrator's own request (DpmIdleMHz, the clock escape) reaches them.
 * The load never asks below the lab floor (the governor's BC250_DPM_FLOOR_LEVEL is 1000 MHz).
 * The power tables publish no level below 1000 MHz (facts M47: SCLK levels 1000/1500/2000, and Linux clamps
 * its sysfs there) although unit A's firmware accepts 800 and 900 MHz at VID 116 (facts M785), so the KMD
 * still treats a refused transition under the floor as "this part has no such point" (driver/kmd/dpm.c):
 * the thermal sub-floor or the idle point is withdrawn for the rest of the start. */
/* After the commit the SMU reports the clock on its way to a raised request (unit A, KMD 0.7.176.1: 1028-1029 MHz
 * right after 1000 -> 1200, 1200 one 25 ms governor tick later; lowerings read back exact). While the readback lies
 * between the initial clock and the request, it is read again, at most this often, with this pause before each. */
#define BC250_CLOCK_SETTLE_READS 50u
#define BC250_CLOCK_SETTLE_US 1000u
/* The operator's V/F curve (0.7.210, docs/design/tuner.md, ADR 0020). The clock grid cannot move - a level is
 * (mhz - MIN) / STEP - so a curve changes the voltage column alone, and only from the lab floor up: the five
 * points under it are already at BC250_CLOCK_FLOOR_MV, where nothing can be taken away. A curve is therefore a
 * vector of BC250_CURVE_POINTS voltages, one per level from BC250_CURVE_FIRST_LEVEL (1000 MHz) to the ceiling
 * (2000 MHz). The default curve is the table above, so a driver that nobody tuned behaves as 0.7.207 did.
 * BC250_CURVE_UNDERVOLT_MV bounds how far under the table's own line a level may go; 820 mV remains the hard
 * floor and 1000 mV the hard ceiling, whatever the depth allows. Stage one of the lab plan uses 25 mV, which
 * already covers the community's interpolated 900 mV at 1500 MHz (the table's line is 919 mV there). */
#define BC250_CURVE_STEP_MHZ 100u       /* anchor spacing for the 11 stored V/F curve values (1000..2000 MHz) */
#define BC250_CURVE_STRIDE (BC250_CURVE_STEP_MHZ / BC250_CLOCK_STEP_MHZ)
#define BC250_CURVE_FIRST_LEVEL BC250_DPM_FLOOR_LEVEL /* 1000 MHz: the lowest level a curve may change */
#define BC250_CURVE_POINTS 11u          /* 11 anchor points at 1000..2000 MHz (50 MHz midpoints linearly interpolated) */
struct bc250_clock_point { unsigned int mhz, mv, vid; };
/* The qualified table is the first BC250_CLOCK_LEVELS rows. The BC250_CLOCK_OC_LEVELS rows after them are the
 * overclock points, which only bc250_clock_point_allowed_tier() admits (include/bc250_oc.h). */
extern const struct bc250_clock_point bc250_clock_points[BC250_CLOCK_ALL_LEVELS];
struct bc250_clock_curve { unsigned int mv[BC250_CURVE_POINTS]; };
/* Why a candidate curve was refused; the escape, the CLI and the GUI share it, and the reply names the level. */
enum bc250_clock_curve_error {
	BC250_CLOCK_CURVE_OK = 0,
	BC250_CLOCK_CURVE_RANGE = 1,	/* a value outside BC250_CLOCK_FLOOR_MV..BC250_CLOCK_CEILING_MV */
	BC250_CLOCK_CURVE_DEPTH = 2,	/* more than BC250_CURVE_UNDERVOLT_MV under the table's line */
	BC250_CLOCK_CURVE_ORDER = 3,	/* the voltage falls as the clock rises (mv or its encoded VID) */
	BC250_CLOCK_CURVE_FLOOR = 4,	/* level BC250_CURVE_FIRST_LEVEL is not exactly BC250_CLOCK_FLOOR_MV */
	BC250_CLOCK_CURVE_NULL = 5,	/* no candidate */
	BC250_CLOCK_CURVE_UNTRIED = 6,	/* a KEEP of a candidate the governor has not applied yet (0.7.211) */
	BC250_CLOCK_CURVE_ERROR_COUNT
};
/* AMD's SVI2 encoding, as the imported commit computes it. Truncation: the VID's voltage is never
 * below the requested mV. */
static __inline unsigned int bc250_clock_vid(unsigned int mv) { return (1550u - mv) * 160u / 1000u; }
/* Voltage of a VID in microvolts (6.25 mV steps). */
static __inline unsigned int bc250_clock_vid_uv(unsigned int vid) { return 1550000u - vid * 6250u; }
/* The table's voltage for a clock on the grid (BC250_CLOCK_MIN_MHZ..BC250_CLOCK_CEILING_MHZ); 0 for any
 * other clock. This is the default curve's own line and the editor's reset. */
unsigned int bc250_clock_min_mv(unsigned int mhz);
/* The lowest voltage any request may carry at a clock on the grid, 0 for any other clock: the table's line less
 * BC250_CURVE_UNDERVOLT_MV, never below BC250_CLOCK_FLOOR_MV. Up to 0.7.207 this was the table's line itself,
 * which is what forbade an undervolt; since 0.7.210 a bounded band under it is open. Under
 * the lab floor the table is already at BC250_CLOCK_FLOOR_MV, so the band is empty there. */
unsigned int bc250_clock_floor_mv(unsigned int mhz);
/* Same floor with optional opt-in wide undervolt (wide_uv != 0 admits down to BC250_CLOCK_WIDE_FLOOR_MV,
 * 700 mV, across 500..2000 MHz). wide_uv == 0 is bc250_clock_floor_mv() verbatim. */
unsigned int bc250_clock_floor_mv_ex(unsigned int mhz, int wide_uv);
/* Clock on the grid within the table, voltage between bc250_clock_floor_mv() and the ceiling. */
int bc250_clock_point_allowed(unsigned int mhz, unsigned int mv);
int bc250_clock_point_allowed_ex(unsigned int mhz, unsigned int mv, int wide_uv);
/* The same rule under an overclock tier (include/bc250_oc.h). Up to BC250_CLOCK_CEILING_MHZ it is
 * bc250_clock_point_allowed(). Above it, a point of the overclock rows at or under the tier's clock and voltage, at
 * exactly the table's voltage: no curve reaches those rows, so there is no band under them. The tier none admits
 * none of them, and an unknown tier is the tier none. */
int bc250_clock_point_allowed_tier(unsigned int tier, unsigned int mhz, unsigned int mv);
int bc250_clock_point_allowed_tier_ex(unsigned int tier, unsigned int mhz, unsigned int mv, int wide_uv);
/* The table's own line as a curve: the default of every start, and what RESET puts back. */
void bc250_clock_curve_default(struct bc250_clock_curve *curve);
/* The voltage a curve asks for at a level of the whole table: the curve from BC250_CURVE_FIRST_LEVEL up,
 * min(table_mv, curve->mv[0]) below it (keeping stock 820 mV unchanged while preventing thermal downclocking
 * under wide undervolt from attempting a voltage raise), and the table's own value on overclock rows above it.
 * A level past the overclock rows reads as the curve's top one. */
unsigned int bc250_clock_curve_mv(const struct bc250_clock_curve *curve, unsigned int level);
/* Every rule a candidate must keep (docs/design/tuner.md): each value whole and inside the hard bounds, none
 * more than BC250_CURVE_UNDERVOLT_MV under the table's line, the voltage never falling as the clock rises,
 * the encoded VID never inverting, and level BC250_CURVE_FIRST_LEVEL exactly at the floor's 820 mV. On a
 * refusal *level (optional) names the level that broke the rule, as a level of the whole table. */
enum bc250_clock_curve_error bc250_clock_curve_check(const struct bc250_clock_curve *curve, unsigned int *level);
/* Same curve validation with optional opt-in wide undervolt: when wide_uv != 0, admits 700..1000 mV (with
 * level BC250_CURVE_FIRST_LEVEL bounded to 700..820 mV so 1000 MHz cannot overvolt) while preserving strict
 * voltage and VID monotonicity. */
enum bc250_clock_curve_error bc250_clock_curve_check_ex(const struct bc250_clock_curve *curve, int wide_uv,
							unsigned int *level);
/* 1 when a curve is valid under wide undervolt and lies outside the narrow 25 mV / 820 mV floor envelope. */
int bc250_clock_curve_is_wide(const struct bc250_clock_curve *curve);
/* 1 when a curve is the table's own line. */
int bc250_clock_curve_is_default(const struct bc250_clock_curve *curve);
/* A 16-bit checksum over the 11 values, for the boot guard's pending and confirmed marks. Never 0 for a
 * well-formed curve, so 0 can mean "no mark". */
unsigned int bc250_clock_curve_checksum(const struct bc250_clock_curve *curve);
/* The only SMU messages the native owner sends; smu.c refuses every other one. */
int bc250_clock_message_allowed(unsigned int message);

/* PASSIVE/sleepable owner only. No allocation, MMIO mapping or async work.
 * Readback matches encoded VID, not an exact analogue voltage claim. The clock readback must end exactly at
 * the request; readings on the way there are re-read (BC250_CLOCK_SETTLE_READS), anything else is MISMATCH.
 * On partial failure do not undo a successful downclock by raising frequency.
 * At or above BC250_CLOCK_HOT_MC a transition that raises clock or voltage is refused (TOO_HOT)
 * after the two readbacks; one that raises neither is carried out, so a hot part can always be
 * clocked down. One exception (0.7.205): a request up to BC250_CLOCK_FLOOR_MHZ that does not raise
 * the voltage is carried out however hot the part is, so that the lab point - the one operating point
 * this part is known to run at - is reachable from the two thermal-only points below it. Without it the
 * fixed start/resume request, the stop and power-down applies and the resync would all fail at a hot part.
 * A clock below CYAN_SKILLFISH_SCLK_MIN (every point under the lab floor) cannot go through the imported
 * commit, which refuses it; the same two messages are then sent directly, in the same order (bc250_clock.c).
 * Caller must prohibit GPU startup unless report.ready and status zero. */
int bc250_clock_prepare(const struct bc250_clock_io *io, unsigned int mhz,
                        unsigned int mv, struct bc250_clock_report *report);
/* The same transaction under an overclock tier: the point must pass bc250_clock_point_allowed_tier(). The imported
 * commit refuses a clock above CYAN_SKILLFISH_SCLK_MAX as well, so such a clock goes out as the same two messages
 * as a point under the lab floor, in the same order. bc250_clock_prepare() is this with the tier none. */
int bc250_clock_prepare_tier(const struct bc250_clock_io *io, unsigned int tier, unsigned int mhz,
                             unsigned int mv, struct bc250_clock_report *report);
/* Same transaction with optional opt-in wide undervolt (admits 700..1000 mV on 500..2000 MHz via
 * bc250_clock_point_allowed_tier_ex while keeping AMD's CYAN_SKILLFISH_VDDC_MIN..MAX and hot-gate intact). */
int bc250_clock_prepare_ex(const struct bc250_clock_io *io, unsigned int tier, unsigned int mhz,
                           unsigned int mv, int wide_uv, struct bc250_clock_report *report);
/* Pure read-only SMU clock/voltage/temperature observation for passive telemetry-only starts (BC250_DPM_MODE_PASSIVE).
 * Never sends RequestGfxclk, ForceGfxVid, or UnforceGfxVid; validates that SMU answers with non-zero frequency and
 * valid SVI2 VID (0..255) regardless of whether the clock sits on the driver grid or the die is warm. */
int bc250_clock_observe(const struct bc250_clock_io *io, struct bc250_clock_report *report);
#endif
