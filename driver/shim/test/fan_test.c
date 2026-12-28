/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The fan control policy (driver/shim/bc250_fan.c), driven on the host against the model of the chip in
 * hwmon_ec_mock.h, which follows the handshake that M803 measured on unit A.
 *
 * What this test holds the policy to: every write is one of the three admitted registers and lands inside an
 * open phase, the handshake runs in the measured order, the restore record is taken once and never records our own
 * bit as the board's, every exit path leaves the chip at the board's own values, doubt means full speed and then
 * the board, the duty never goes under the floor, the emergency, the slope rule, the lease and the watchdog's
 * hold-back. Since the load feed-forward (rule 10) also: a sustained heavy load drives the fan to full speed and
 * a short spike does not. Against the real driver/shim/bc250_fan.c, not a copy of it.
 *
 *   pwsh driver\shim\test\run_hwmon.ps1
 */
#include <stdio.h>
#include "hwmon_ec_mock.h"
#include "bc250_fan.h"

static int checks, failures;

#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

#define TARGET1 BC250_HWMON_REG_DUTY_WRITE(BC250_FAN_CHANNEL)
#define BIT1 (1u << BC250_FAN_CHANNEL)

/* ---- helpers ------------------------------------------------------------------------------------------------- */

/* Every data-port write of the run went to an admitted register, through the latch, and nothing else was written. */
static int clean_writes(const struct ec_mock *ec)
{
	unsigned int i;

	for (i = 0; i < ec->logged; i++) {
		unsigned int reg = ec->log[i].reg;

		if (!bc250_hwmon_write_allowed(reg))
			return 0;
		if (reg != BC250_HWMON_REG_FAN_CTRL && reg != BC250_HWMON_REG_MODE && reg != TARGET1)
			return 0;
		if (reg == TARGET1 && ec->log[i].value < bc250_fan_pct_to_raw(BC250_FAN_FLOOR_PCT))
			return 0;	/* never under the floor, and never 0 */
	}
	return ec->writes_other == 0 && ec->sequence_errors == 0;
}

/* The mode that the board gave the fans. Unit A holds the rest value (M803). bad_accesses() takes another one, so that a
 * rest value written over the board's mode does not pass. */
static unsigned char board_mode = BC250_HWMON_MODE_REST;

/* The chip as the board's own curve runs it: our bit clear, the target back at the board's value. */
static int at_rest(const struct ec_mock *ec, unsigned int target)
{
	return (ec_peek8(ec, BC250_HWMON_REG_MODE) & BIT1) == 0u && ec_peek8(ec, BC250_HWMON_REG_MODE) ==
	       board_mode && ec_peek8(ec, TARGET1) == target &&
	       (ec_peek8(ec, BC250_HWMON_REG_ENGINE) & BC250_HWMON_ENGINE_LOCK) != 0u;
}

static unsigned int model_read(struct ec_mock *ec, unsigned int reg)
{
	int live = ec_live(ec, reg);

	return live >= 0 ? (unsigned int)live : ec_peek8(ec, reg);
}

/* One second of inputs as the miniport gathers them: Tctl, the EC's own reading of the same die, the tachometer and
 * the duty read-back of fan 1 out of the model. */
static struct bc250_fan_input input(struct ec_mock *ec, int tctl_mc)
{
	struct bc250_fan_input in;

	memset(&in, 0, sizeof(in));
	in.dt_ms = 1000;
	in.tctl_mc = tctl_mc;
	in.tctl_valid = 1;
	in.tsi_mc = tctl_mc;
	in.tsi_valid = 1;
	in.tsi_mapped = 1;
	in.reader_valid = 1;
	in.rpm = (model_read(ec, BC250_HWMON_REG_FAN(BC250_FAN_CHANNEL)) << 8) |
		 model_read(ec, BC250_HWMON_REG_FAN(BC250_FAN_CHANNEL) + 1u);
	in.rpm_valid = 1;
	in.readback_raw = model_read(ec, BC250_HWMON_REG_DUTY(BC250_FAN_CHANNEL));
	in.readback_valid = 1;
	return in;
}

static int tick_at(struct bc250_hwmon_io *io, struct ec_mock *ec, struct bc250_fan_ctl *ctl, int mc)
{
	struct bc250_fan_input in = input(ec, mc);

	return bc250_fan_tick(io, ctl, &in);
}

static void start(struct ec_mock *ec, struct bc250_hwmon_io *io, struct bc250_fan_ctl *ctl)
{
	ec_unit_a_m803(ec);
	ec_put8(ec, BC250_HWMON_REG_MODE, board_mode);
	ec_io_write(io, ec);
	memset(ctl, 0, sizeof(*ctl));
	bc250_fan_init(ctl, 1, NULL);
}

/* ---- curves -------------------------------------------------------------------------------------------------- */

static void curves(void)
{
	struct bc250_fan_curve c;
	unsigned int p;

	for (p = BC250_FAN_PROFILE_STANDARD; p < BC250_FAN_PROFILE_COUNT; p++) {
		CHECK(bc250_fan_profile_curve(p, &c) == BC250_FAN_ERROR_OK);
		CHECK(bc250_fan_curve_check(&c) == BC250_FAN_ERROR_OK);
		/* Every preset reaches full speed before the DPM's hot step and the emergency at 87 C. */
		CHECK(bc250_fan_curve_eval(&c, 86000) == 100u);
	}
	CHECK(bc250_fan_profile_curve(BC250_FAN_PROFILE_CUSTOM, &c) == BC250_FAN_ERROR_PROFILE);
	CHECK(bc250_fan_profile_curve(BC250_FAN_PROFILE_COUNT, &c) == BC250_FAN_ERROR_PROFILE);

	/* The default never runs the fan slower than the BIOS Standard Mode did at the four points unit A measured:
	 * 65 C 65 % and 69 C 77 % (b20 read trial), 70 C 80 % (M803 at rest), 83 C 96 % (E01). */
	CHECK(bc250_fan_profile_curve(BC250_FAN_PROFILE_STANDARD, &c) == 0);
	CHECK(bc250_fan_curve_eval(&c, 65000) >= 65u && bc250_fan_curve_eval(&c, 65000) == 78u);
	CHECK(bc250_fan_curve_eval(&c, 69000) >= 77u);
	CHECK(bc250_fan_curve_eval(&c, 70000) >= 80u && bc250_fan_curve_eval(&c, 70000) == 85u);
	CHECK(bc250_fan_curve_eval(&c, 83000) >= 96u);
	/* 95 % (about 1630 RPM at 1720 RPM full) at 76 C, and 100 % by 80 C, under the 82 C of the DPM's cap release. */
	CHECK(bc250_fan_curve_eval(&c, 76000) == 95u && bc250_fan_curve_eval(&c, 78000) == 98u);
	CHECK(bc250_fan_curve_eval(&c, 80000) == 100u && bc250_fan_curve_eval(&c, 79000) == 99u);
	CHECK(bc250_fan_curve_eval(&c, 81900) == 100u);
	/* Flat at both ends, never below the floor. */
	CHECK(bc250_fan_curve_eval(&c, 20000) == 50u && bc250_fan_curve_eval(&c, -5000) == 50u);
	CHECK(bc250_fan_curve_eval(&c, 120000) == 100u);
	/* Rounded up between two points: 60.1 C is 70.12 % on the line, 71 % from the evaluator. */
	CHECK(bc250_fan_curve_eval(&c, 60100) == 71u);

	/* The checks of a custom curve. */
	memset(&c, 0, sizeof(c));
	c.points = 1; c.p[0].c = 50; c.p[0].pct = 50;
	CHECK(bc250_fan_curve_check(&c) == BC250_FAN_ERROR_POINTS);
	c.points = 9;
	CHECK(bc250_fan_curve_check(&c) == BC250_FAN_ERROR_POINTS);
	c.points = 2; c.p[1].c = 50; c.p[1].pct = 60;
	CHECK(bc250_fan_curve_check(&c) == BC250_FAN_ERROR_TEMPERATURE);	/* temperatures must rise */
	c.p[1].c = 96;
	CHECK(bc250_fan_curve_check(&c) == BC250_FAN_ERROR_TEMPERATURE);
	c.p[1].c = 70; c.p[0].c = 19;
	CHECK(bc250_fan_curve_check(&c) == BC250_FAN_ERROR_TEMPERATURE);
	c.p[0].c = 40; c.p[1].pct = 40;
	CHECK(bc250_fan_curve_check(&c) == BC250_FAN_ERROR_DUTY);		/* duties never fall */
	c.p[1].pct = 101;
	CHECK(bc250_fan_curve_check(&c) == BC250_FAN_ERROR_DUTY);
	c.p[1].pct = 60; c.p[0].pct = 19;
	CHECK(bc250_fan_curve_check(&c) == BC250_FAN_ERROR_DUTY);		/* the floor */
	c.p[0].pct = 20;
	CHECK(bc250_fan_curve_check(&c) == BC250_FAN_ERROR_OK);

	CHECK(bc250_fan_pct_to_raw(100) == 255u && bc250_fan_pct_to_raw(40) == 102u && bc250_fan_pct_to_raw(20) == 51u);
	CHECK(bc250_fan_pct_to_raw(150) == 255u);
	CHECK(bc250_fan_raw_to_pct(255) == 100u && bc250_fan_raw_to_pct(204) == 80u && bc250_fan_raw_to_pct(102) == 40u);
}

static void requests(void)
{
	struct bc250_fan_request r;
	struct bc250_fan_curve c;
	struct bc250_fan_ctl ctl;

	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_BOARD;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_OK);
	r.mode = BC250_FAN_MODE_COUNT;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_MODE);
	r.mode = BC250_FAN_MODE_FIXED;
	r.fixed_pct = 60;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_LEASE);	/* a fixed duty is never durable */
	r.lease_ms = 4999;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_LEASE);
	r.lease_ms = 300001;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_LEASE);
	r.lease_ms = 30000;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_OK);
	r.fixed_pct = 19;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_DUTY);	/* the floor holds for a fixed duty too */
	r.fixed_pct = 0;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_DUTY);
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_CURVE;
	r.profile = BC250_FAN_PROFILE_COUNT;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_PROFILE);
	r.profile = BC250_FAN_PROFILE_QUIET;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_OK && c.points == 5u);
	r.profile = BC250_FAN_PROFILE_CUSTOM;
	CHECK(bc250_fan_request_check(&r, &c) == BC250_FAN_ERROR_POINTS && c.points == 0u);

	/* A start never runs a leased or a fixed mode, and a stored curve that fails the check is the default. */
	memset(&ctl, 0, sizeof(ctl));
	r.mode = BC250_FAN_MODE_FIXED; r.fixed_pct = 50; r.lease_ms = 30000;
	bc250_fan_init(&ctl, 1, &r);
	CHECK(ctl.mode == BC250_FAN_MODE_CURVE && ctl.profile == BC250_FAN_PROFILE_STANDARD && ctl.lease_ms == 0u);
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_CURVE; r.profile = BC250_FAN_PROFILE_CUSTOM; r.curve.points = 1;
	bc250_fan_init(&ctl, 1, &r);
	CHECK(ctl.profile == BC250_FAN_PROFILE_STANDARD && ctl.curve.points == 5u);
	r.mode = BC250_FAN_MODE_BOARD;
	bc250_fan_init(&ctl, 1, &r);
	CHECK(ctl.mode == BC250_FAN_MODE_BOARD && ctl.state == BC250_FAN_STATE_BOARD);
	bc250_fan_init(&ctl, 0, NULL);
	CHECK(ctl.state == BC250_FAN_STATE_OFF);
}

/* ---- the handshake and the take-over ------------------------------------------------------------------------- */

static void handshake(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	unsigned int raw = bc250_fan_pct_to_raw(85);

	start(&ec, &io, &ctl);
	/* The first tick at 70 C takes the fan: one phase, the record, our bit, the target, the close. */
	CHECK(tick_at(&io, &ec, &ctl, 70000) == 0);
	CHECK(ctl.controlling && ctl.state == BC250_FAN_STATE_CURVE && ctl.takeovers == 1u);
	CHECK(ec.logged == 4u);
	CHECK(ec.log[0].reg == BC250_HWMON_REG_FAN_CTRL && ec.log[0].value == BC250_HWMON_FAN_CFG_REQUEST);
	CHECK(ec.log[1].reg == BC250_HWMON_REG_MODE && ec.log[1].value == (BC250_HWMON_MODE_REST | BIT1));
	CHECK(ec.log[2].reg == TARGET1 && ec.log[2].value == raw);
	CHECK(ec.log[3].reg == BC250_HWMON_REG_FAN_CTRL && ec.log[3].value == BC250_HWMON_FAN_CFG_DONE);
	CHECK(ec.protocol_errors == 0 && clean_writes(&ec));
	CHECK(ctl.restore.valid && ctl.restore.mode == BC250_HWMON_MODE_REST &&
	      ctl.restore.target == BC250_HWMON_TARGET_REST && !ctl.restore.substituted);
	CHECK(ec_peek8(&ec, BC250_HWMON_REG_ENGINE) == (BC250_HWMON_ENGINE_CHECK_DONE | BC250_HWMON_ENGINE_LOCK));
	/* The fan now follows our duty: the read-back is the target, the tachometer is the model's speed. */
	CHECK(model_read(&ec, BC250_HWMON_REG_DUTY(BC250_FAN_CHANNEL)) == raw);

	/* The same duty next second writes nothing. A rise writes the target alone, in its own phase. */
	CHECK(tick_at(&io, &ec, &ctl, 70000) == 0 && ec.logged == 4u);
	CHECK(tick_at(&io, &ec, &ctl, 76000) == 0);
	CHECK(ec.logged == 7u && ec.log[4].value == BC250_HWMON_FAN_CFG_REQUEST && ec.log[5].reg == TARGET1 &&
	      ec.log[5].value == bc250_fan_pct_to_raw(95) && ec.log[6].value == BC250_HWMON_FAN_CFG_DONE);

	/* The handback: the target first, then the mode with our bit clear, in one phase (rule 3). */
	CHECK(bc250_fan_handback(&io, &ctl, BC250_FAN_REASON_USER) == 0);
	CHECK(ec.logged == 11u);
	CHECK(ec.log[7].value == BC250_HWMON_FAN_CFG_REQUEST);
	CHECK(ec.log[8].reg == TARGET1 && ec.log[8].value == BC250_HWMON_TARGET_REST);
	CHECK(ec.log[9].reg == BC250_HWMON_REG_MODE && ec.log[9].value == BC250_HWMON_MODE_REST);
	CHECK(ec.log[10].value == BC250_HWMON_FAN_CFG_DONE);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && !ctl.controlling && ctl.handbacks == 1u);
	CHECK(model_read(&ec, BC250_HWMON_REG_DUTY(BC250_FAN_CHANNEL)) == 204u);	/* the EC curve again */
	CHECK(ec.protocol_errors == 0 && clean_writes(&ec));

	/* The open waits for a pending request to clear before it adds its own, and a slow engine is waited for. */
	start(&ec, &io, &ctl);
	ec.open_delay = 30;
	ec.close_delay = 40;
	ec_put8(&ec, BC250_HWMON_REG_FAN_CTRL, BC250_HWMON_FAN_CFG_REQUEST);
	CHECK(bc250_fan_open(&io) == BC250_FAN_E_BUSY && ec.logged == 0u);	/* someone else's request never clears */
	ec_put8(&ec, BC250_HWMON_REG_FAN_CTRL, 0);
	CHECK(bc250_fan_open(&io) == 0 && bc250_fan_close(&io) == 0);
	CHECK(ec.logged == 2u && clean_writes(&ec));
}

static void restore_record(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;

	/* A previous driver died holding the fan: our bit is set and its duty is in the target. Neither is recorded as
	 * the board's. The record holds the M803 rest values, and the handback writes those. */
	start(&ec, &io, &ctl);
	ec_put8(&ec, BC250_HWMON_REG_MODE, BC250_HWMON_MODE_REST | BIT1);
	ec_put8(&ec, TARGET1, 77);
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.controlling);
	CHECK(ctl.restore.valid && ctl.restore.substituted && ctl.restore.mode == BC250_HWMON_MODE_REST &&
	      ctl.restore.target == BC250_HWMON_TARGET_REST);
	CHECK(bc250_fan_handback(&io, &ctl, BC250_FAN_REASON_STOP) == 0 && at_rest(&ec, BC250_HWMON_TARGET_REST));

	/* Once per power-on: a stop and a start keep the record, so a second take does not read our own target. */
	start(&ec, &io, &ctl);
	ec_put8(&ec, TARGET1, 140);			/* the board's own target on this chip */
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.restore.target == 140u);
	CHECK(bc250_fan_handback(&io, &ctl, BC250_FAN_REASON_STOP) == 0 && at_rest(&ec, 140u));
	bc250_fan_init(&ctl, 1, NULL);			/* the next device start */
	CHECK(ctl.restore.valid && ctl.restore.target == 140u);
	ec_put8(&ec, TARGET1, 99);			/* whatever the chip holds now is not read again */
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.restore.target == 140u);
	CHECK(bc250_fan_handback(&io, &ctl, BC250_FAN_REASON_STOP) == 0 && at_rest(&ec, 140u));
	CHECK(clean_writes(&ec) && ec.protocol_errors == 0);
}

/* ---- every exit path ----------------------------------------------------------------------------------------- */

static void exit_paths(void)
{
	static const unsigned int direct[] = { BC250_FAN_REASON_STOP, BC250_FAN_REASON_POWER,
					       BC250_FAN_REASON_UNLOAD, BC250_FAN_REASON_WATCHDOG };
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	struct bc250_fan_request r;
	unsigned int i;

	/* The miniport's own paths: device stop and remove, a transition out of D0, unload, the watchdog. Each one is
	 * the same call, and each one must leave the chip at rest. */
	for (i = 0; i < sizeof(direct) / sizeof(direct[0]); i++) {
		start(&ec, &io, &ctl);
		CHECK(tick_at(&io, &ec, &ctl, 75000) == 0 && ctl.controlling);
		CHECK(bc250_fan_handback(&io, &ctl, direct[i]) == 0);
		CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && !ctl.controlling && ctl.reason == direct[i]);
		CHECK(ctl.state == BC250_FAN_STATE_BOARD && clean_writes(&ec) && ec.protocol_errors == 0);
		/* A second exit path after the first writes nothing. */
		ec.logged = 0;
		CHECK(bc250_fan_handback(&io, &ctl, direct[i]) == 0 && ec.logged == 0u);
	}

	/* The user asks for the board's own curve. */
	start(&ec, &io, &ctl);
	CHECK(tick_at(&io, &ec, &ctl, 75000) == 0 && ctl.controlling);
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_BOARD;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(tick_at(&io, &ec, &ctl, 75000) == 0);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && ctl.reason == BC250_FAN_REASON_USER &&
	      ctl.state == BC250_FAN_STATE_BOARD);
	ec.logged = 0;
	CHECK(tick_at(&io, &ec, &ctl, 90000) == 0 && ec.logged == 0u);	/* the board's choice: no emergency write */

	/* The control is switched off while the driver holds the fan. */
	start(&ec, &io, &ctl);
	CHECK(tick_at(&io, &ec, &ctl, 75000) == 0 && ctl.controlling);
	ctl.enabled = 0;
	CHECK(tick_at(&io, &ec, &ctl, 75000) == 0);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && ctl.reason == BC250_FAN_REASON_DISABLED &&
	      ctl.state == BC250_FAN_STATE_OFF);

	/* The bugcheck path: no lock (the transport has none), a bounded poll, no verification. */
	start(&ec, &io, &ctl);
	CHECK(tick_at(&io, &ec, &ctl, 75000) == 0 && ctl.controlling);
	io.lock = NULL;
	io.unlock = NULL;
	ec.logged = 0;
	{
		int holds = ec.holds;

		bc250_fan_handback_blind(&io, &ctl);
		CHECK(ec.holds == holds);		/* not one lock was taken */
	}
	CHECK(!ctl.controlling && ctl.reason == BC250_FAN_REASON_BUGCHECK);
	CHECK(ec.logged == 4u && ec.log[0].value == BC250_HWMON_FAN_CFG_REQUEST && ec.log[1].reg == TARGET1 &&
	      ec.log[2].reg == BC250_HWMON_REG_MODE && ec.log[3].value == BC250_HWMON_FAN_CFG_DONE);
	/* The model closes the phase after its close delay, i.e. at the next polls of the engine. */
	(void)model_read(&ec, BC250_HWMON_REG_ENGINE);
	(void)model_read(&ec, BC250_HWMON_REG_ENGINE);
	(void)model_read(&ec, BC250_HWMON_REG_ENGINE);
	(void)model_read(&ec, BC250_HWMON_REG_ENGINE);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && clean_writes(&ec) && ec.protocol_errors == 0);
	/* And on a fan the driver does not hold, the bugcheck path writes nothing at all. */
	ec.logged = 0;
	bc250_fan_handback_blind(&io, &ctl);
	CHECK(ec.logged == 0u);
	/* An engine that never grants the phase costs the bugcheck path at most its 20 polls. */
	start(&ec, &io, &ctl);
	CHECK(tick_at(&io, &ec, &ctl, 75000) == 0);
	ec.stuck_open = 1;
	io.lock = NULL;
	io.unlock = NULL;
	{
		unsigned int before = ec.engine_reads;

		bc250_fan_handback_blind(&io, &ctl);
		CHECK(ec.engine_reads - before <= BC250_FAN_BLIND_POLL_MAX);
	}
}

/* ---- leases -------------------------------------------------------------------------------------------------- */

static void leases(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	struct bc250_fan_request r;
	unsigned int i;

	start(&ec, &io, &ctl);
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_FIXED;
	r.fixed_pct = 40;
	r.lease_ms = 5000;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.state == BC250_FAN_STATE_FIXED);
	CHECK(ec_peek8(&ec, TARGET1) == 102u);		/* the M803 duty: 771..774 RPM on unit A */
	/* A renewal restarts the lease; a renewal of a durable mode is refused. */
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.lease_ms == 3000u);
	CHECK(bc250_fan_renew(&ctl, 5000) == 0 && ctl.lease_ms == 5000u);
	CHECK(bc250_fan_renew(&ctl, 1000) != 0);
	for (i = 0; i < 4u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.controlling);
	/* The lease runs out over the start's durable Standard curve: that curve comes back, the driver keeps the fan
	 * and the duty follows the temperature again, not the 40 % of the lease. */
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0);
	CHECK(ctl.controlling && ctl.mode == BC250_FAN_MODE_CURVE && ctl.profile == BC250_FAN_PROFILE_STANDARD);
	CHECK(ctl.state == BC250_FAN_STATE_CURVE && ctl.lease_ms == 0u && ctl.fixed_pct == 0u);
	CHECK(ctl.lease_expiries == 1u && ctl.handbacks == 0u);
	for (i = 0; i < 40u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.controlling && ctl.state == BC250_FAN_STATE_CURVE);
	CHECK(ec_peek8(&ec, TARGET1) != 102u);
	/* A leased Performance curve over a durable Quiet curve ends with Quiet. */
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_CURVE;
	r.profile = BC250_FAN_PROFILE_QUIET;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	r.profile = BC250_FAN_PROFILE_PERFORMANCE;
	r.lease_ms = 5000;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK && ctl.profile == BC250_FAN_PROFILE_PERFORMANCE);
	for (i = 0; i < 5u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000) == 0);
	CHECK(ctl.controlling && ctl.mode == BC250_FAN_MODE_CURVE && ctl.profile == BC250_FAN_PROFILE_QUIET);
	CHECK(ctl.lease_expiries == 2u);
	/* Over a durable board, the lease ends with the board: the fan goes back and stays with it. */
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_BOARD;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && !ctl.controlling);
	r.mode = BC250_FAN_MODE_FIXED;
	r.fixed_pct = 40;
	r.lease_ms = 5000;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	for (i = 0; i < 5u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000) == 0);
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0);
	CHECK(!ctl.controlling && ctl.reason == BC250_FAN_REASON_LEASE && ctl.mode == BC250_FAN_MODE_BOARD);
	CHECK(ctl.lease_expiries == 3u && at_rest(&ec, BC250_HWMON_TARGET_REST));
	ec.logged = 0;
	for (i = 0; i < 40u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000) == 0);
	CHECK(ec.logged == 0u && !ctl.controlling);
	/* A leased curve over the board ends the same way; a durable one has nothing to renew. */
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_CURVE;
	r.profile = BC250_FAN_PROFILE_PERFORMANCE;
	r.lease_ms = 5000;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	for (i = 0; i < 6u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000) == 0);
	CHECK(!ctl.controlling && ctl.reason == BC250_FAN_REASON_LEASE);
	r.lease_ms = 0;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK && bc250_fan_renew(&ctl, 5000) != 0);
	CHECK(clean_writes(&ec) && ec.protocol_errors == 0);
}

/* ---- doubt --------------------------------------------------------------------------------------------------- */

static void doubt(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	struct bc250_fan_input in;
	unsigned int i;

	/* No Tctl: full speed at once, and the board after 5 s of it. */
	start(&ec, &io, &ctl);
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ec_peek8(&ec, TARGET1) == bc250_fan_pct_to_raw(70));
	for (i = 0; i < 4u; i++) {
		in = input(&ec, 60000);
		in.tctl_valid = 0;
		CHECK(bc250_fan_tick(&io, &ctl, &in) == 0);
		CHECK(ctl.state == BC250_FAN_STATE_DOUBT && ec_peek8(&ec, TARGET1) == 255u && ctl.controlling);
	}
	in = input(&ec, 60000);
	in.tctl_valid = 0;
	CHECK(bc250_fan_tick(&io, &ctl, &in) == 0);
	CHECK(!ctl.controlling && ctl.reason == BC250_FAN_REASON_TEMPERATURE && ctl.held_back);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && ctl.doubts == 1u);
	/* Clean inputs for 30 s, and the driver takes the fan again; not one second earlier. */
	for (i = 0; i < 29u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && !ctl.controlling && ctl.state == BC250_FAN_STATE_BOARD);
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.controlling && ctl.retakes == 1u);

	/* Tctl and the EC's own reading 12 C apart: a doubt, and 100 %. */
	in = input(&ec, 60000);
	in.tsi_mc = 72000;
	CHECK(bc250_fan_tick(&io, &ctl, &in) == 0 && ctl.doubt == BC250_FAN_REASON_TEMPERATURE &&
	      ec_peek8(&ec, TARGET1) == 255u);
	/* 9 C apart is believed, and the guard is the hotter one. */
	in = input(&ec, 60000);
	in.tsi_mc = 69000;
	CHECK(bc250_fan_tick(&io, &ctl, &in) == 0 && ctl.doubt == 0u && ctl.guard_mc == 69000);
	/* One refused SB-TSI value is a collision on an unarbitrated window: Tctl carries the tick. */
	in = input(&ec, 60000);
	in.tsi_valid = 0;
	CHECK(bc250_fan_tick(&io, &ctl, &in) == 0 && ctl.doubt == 0u && ctl.guard_mc == 60000);
	/* A stale reader is a doubt. */
	in = input(&ec, 60000);
	in.reader_valid = 0;
	CHECK(bc250_fan_tick(&io, &ctl, &in) == 0 && ctl.doubt == BC250_FAN_REASON_READER &&
	      ec_peek8(&ec, TARGET1) == 255u);

	/* A driver that does not hold the fan does not take it on a doubt. */
	start(&ec, &io, &ctl);
	in = input(&ec, 60000);
	in.tctl_valid = 0;
	CHECK(bc250_fan_tick(&io, &ctl, &in) == 0 && !ctl.controlling && ec.logged == 0u);

	/* The retake budget: after three, the board keeps the fan for the rest of the start. */
	start(&ec, &io, &ctl);
	ctl.retakes = BC250_FAN_RETAKES_MAX;
	ctl.held_back = 1;
	for (i = 0; i < 60u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000) == 0);
	CHECK(!ctl.controlling && ec.logged == 0u);
	CHECK(clean_writes(&ec));
}

/* ---- the chip refuses ---------------------------------------------------------------------------------------- */

static void refusals(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	unsigned int i;

	/* The phase is never granted: the request went in and nothing else. No hold of the fan, a fault, and no
	 * further write in this start. */
	start(&ec, &io, &ctl);
	ec.stuck_open = 1;
	CHECK(tick_at(&io, &ec, &ctl, 70000) == BC250_FAN_E_OPEN);
	CHECK(!ctl.controlling && ctl.fault && ctl.state == BC250_FAN_STATE_FAULT && ctl.reason == BC250_FAN_REASON_HANDSHAKE);
	CHECK(ec.logged == 1u && ec.log[0].value == BC250_HWMON_FAN_CFG_REQUEST);
	ec.stuck_open = 0;
	for (i = 0; i < 30u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 70000) == 0);
	CHECK(ec.logged == 1u && ctl.state == BC250_FAN_STATE_FAULT);
	CHECK(ec.engine_reads <= BC250_FAN_POLL_MAX + 2u);	/* the poll is bounded */

	/* The close never completes: the fan may be ours, so `controlling` stays and the restore is tried again
	 * every 10 s until it succeeds. */
	start(&ec, &io, &ctl);
	ec.stuck_close = 1;
	CHECK(tick_at(&io, &ec, &ctl, 70000) == BC250_FAN_E_CLOSE);
	CHECK(ctl.controlling && ctl.fault && ctl.state == BC250_FAN_STATE_FAULT);
	ec.stuck_close = 0;
	for (i = 0; i < 9u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 70000) == 0 && ctl.controlling);
	CHECK(tick_at(&io, &ec, &ctl, 70000) == 0 && !ctl.controlling);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && ctl.state == BC250_FAN_STATE_FAULT);

	/* The chip rejects the configuration; LOCK stays clear; the target does not land; the bit does not stick. */
	{
		static const int expect[] = { BC250_FAN_E_INVALID, BC250_FAN_E_UNLOCKED, BC250_FAN_E_VERIFY, BC250_FAN_E_MODE };
		static const unsigned int reason[] = { BC250_FAN_REASON_HANDSHAKE, BC250_FAN_REASON_HANDSHAKE,
						       BC250_FAN_REASON_READBACK, BC250_FAN_REASON_MODE };

		for (i = 0; i < 4u; i++) {
			start(&ec, &io, &ctl);
			ec.invalid_on_close = i == 0u;
			ec.unlocked_on_close = i == 1u;
			ec.ignore_target = i == 2u;
			ec.drop_mode_at_close = i == 3u;
			CHECK(tick_at(&io, &ec, &ctl, 70000) == expect[i]);
			CHECK(ctl.fault && ctl.state == BC250_FAN_STATE_FAULT && ctl.failures >= 1u);
			/* The way back ran at once, and the reason names the first refusal. */
			CHECK(ec_writes_to(&ec, BC250_HWMON_REG_FAN_CTRL) >= 4u);
			CHECK(ctl.reason == reason[i] || ctl.controlling);
			CHECK(clean_writes(&ec) && ec.protocol_errors == 0);
		}
	}

	/* The duty read-back does not follow the target: the board, and a fault. */
	start(&ec, &io, &ctl);
	ec.readback_stuck = 1;
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.controlling);
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.controlling);		/* 1 s: not judged yet */
	CHECK(tick_at(&io, &ec, &ctl, 60000) == BC250_FAN_E_VERIFY);
	CHECK(!ctl.controlling && ctl.fault && ctl.reason == BC250_FAN_REASON_READBACK);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST));

	/* The fan stops with a duty at or above the floor: full speed first, then the board, and a fault. */
	start(&ec, &io, &ctl);
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0);
	ec.fan_stopped = 1;
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.controlling);
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.controlling);	/* sample 1 */
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.controlling);	/* sample 2 */
	ec.logged = 0;
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0);				/* sample 3 */
	CHECK(!ctl.controlling && ctl.fault && ctl.reason == BC250_FAN_REASON_STOPPED);
	CHECK(ec_writes_to(&ec, TARGET1) == 2u && ec.log[1].value == 255u);	/* 100 %, then the board's target */
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && clean_writes(&ec));
}

/* ---- the restore debt ---------------------------------------------------------------------------------------- */

/* The chip answers again: it grants the next request, and the request that it never granted is gone. */
static void chip_back(struct ec_mock *ec)
{
	ec->stuck_open = 0;
	ec_put8(ec, BC250_HWMON_REG_FAN_CTRL, 0);
}

/* The start after a stop whose give-back failed. The stop runs with the phase never granted (`stuck_open`), so the
 * chip keeps our bit and the driver's duty, which is what a refusing chip leaves on unit A. The next start in the
 * same device object calls bc250_fan_init and bc250_fan_settle on the same controller, as FanStart does. */
static void failed_stop(struct ec_mock *ec, struct bc250_hwmon_io *io, struct bc250_fan_ctl *ctl)
{
	start(ec, io, ctl);
	CHECK(tick_at(io, ec, ctl, 76000) == 0 && ctl->controlling && ctl->debt == BC250_FAN_DEBT_NONE);
	ec->stuck_open = 1;
	CHECK(bc250_fan_handback(io, ctl, BC250_FAN_REASON_STOP) == BC250_FAN_E_OPEN);
	CHECK(ctl->controlling && ctl->fault && ctl->debt == BC250_FAN_DEBT_OWED);
	CHECK((ec_peek8(ec, BC250_HWMON_REG_MODE) & BIT1) != 0u && ec_peek8(ec, TARGET1) == bc250_fan_pct_to_raw(95));
	chip_back(ec);
	ec->logged = 0;
}

static void restore_debt(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	struct bc250_fan_request board;
	unsigned int i, action, debt;
	int reach, bit;

	/* The decision alone, every edge: without the chip the debt stays or there is none, with the chip the debt is
	 * paid, and our bit in the chip is a debt of an earlier driver. */
	for (debt = 0; debt < 2u; debt++)
		for (reach = 0; reach < 2; reach++)
			for (bit = -1; bit <= 1; bit++) {
				unsigned int want = !reach ? (debt ? BC250_FAN_SETTLE_KEEP : BC250_FAN_SETTLE_NONE) :
						    debt ? BC250_FAN_SETTLE_RESTORE :
						    bit == 1 ? BC250_FAN_SETTLE_FOUND : BC250_FAN_SETTLE_NONE;

				CHECK(bc250_fan_debt_action(debt, reach, bit) == want);
			}

	memset(&board, 0, sizeof(board));
	board.mode = BC250_FAN_MODE_BOARD;

	/* (a) The stored mode is the board's. Before the fix the start wrote nothing and said "board" over a fan that
	 * ran at 95 %. Now the start pays the debt first, with the full handshake. */
	failed_stop(&ec, &io, &ctl);
	bc250_fan_init(&ctl, 1, &board);
	CHECK(ctl.debt == BC250_FAN_DEBT_OWED && ctl.restore.valid);
	action = BC250_FAN_SETTLE_COUNT;
	CHECK(bc250_fan_settle(&io, &ctl, 1, &action) == 0 && action == BC250_FAN_SETTLE_RESTORE);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && ctl.debt == BC250_FAN_DEBT_NONE);
	CHECK(!ctl.controlling && !ctl.fault && ctl.state == BC250_FAN_STATE_BOARD && ctl.handbacks == 1u);
	CHECK(ec.log[0].value == BC250_HWMON_FAN_CFG_REQUEST && ec.log[1].reg == TARGET1 &&
	      ec.log[2].reg == BC250_HWMON_REG_MODE && clean_writes(&ec) && ec.protocol_errors == 0);
	ec.logged = 0;
	for (i = 0; i < 20u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 76000) == 0);
	CHECK(ec.logged == 0u && ctl.state == BC250_FAN_STATE_BOARD);	/* the board's mode: nothing more */

	/* (b) The gate is closed (EnableFanControl 0): the give-back is the direction of the rule, so it still runs. */
	failed_stop(&ec, &io, &ctl);
	bc250_fan_init(&ctl, 0, NULL);
	CHECK(bc250_fan_settle(&io, &ctl, 1, &action) == 0 && action == BC250_FAN_SETTLE_RESTORE);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && ctl.debt == BC250_FAN_DEBT_NONE);
	CHECK(!ctl.controlling && ctl.state == BC250_FAN_STATE_OFF && clean_writes(&ec));

	/* (c) The chip cannot be reached (reader offline, a board not identified): not one access, the debt stays,
	 * and the controller says FAULT, not board. It does not say "holding": an exit path would then try a chip that
	 * the gate closed. A stop keeps the debt, a second start keeps it, and the first start that can reach the chip
	 * pays it. */
	failed_stop(&ec, &io, &ctl);
	for (i = 0; i < 2u; i++) {
		unsigned int reads = ec.reads;

		bc250_fan_init(&ctl, 0, &board);
		CHECK(bc250_fan_settle(&io, &ctl, 0, &action) == BC250_FAN_E_UNREACHABLE && action == BC250_FAN_SETTLE_KEEP);
		CHECK(ec.reads == reads && ec.logged == 0u);
		CHECK(ctl.debt == BC250_FAN_DEBT_OWED && !ctl.controlling && ctl.fault && ctl.state == BC250_FAN_STATE_FAULT);
		CHECK(bc250_fan_handback(&io, &ctl, BC250_FAN_REASON_STOP) == 0);
		CHECK(ec.reads == reads && ec.logged == 0u && ctl.debt == BC250_FAN_DEBT_OWED);
	}
	bc250_fan_init(&ctl, 1, &board);
	CHECK(bc250_fan_settle(&io, &ctl, 1, &action) == 0 && action == BC250_FAN_SETTLE_RESTORE);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && ctl.debt == BC250_FAN_DEBT_NONE && !ctl.controlling);

	/* (d) The chip still refuses at the start: the debt stays, and the fault retry of the tick (gate open) tries
	 * every 10 s. Only the restore that succeeds clears the debt. */
	failed_stop(&ec, &io, &ctl);
	bc250_fan_init(&ctl, 1, &board);
	ec.stuck_open = 1;
	CHECK(bc250_fan_settle(&io, &ctl, 1, &action) == BC250_FAN_E_OPEN && action == BC250_FAN_SETTLE_RESTORE);
	CHECK(ctl.debt == BC250_FAN_DEBT_OWED && ctl.controlling && ctl.fault && ctl.state == BC250_FAN_STATE_FAULT);
	for (i = 0; i < 10u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000) != 0 || i < 9u);
	CHECK(ctl.debt == BC250_FAN_DEBT_OWED && ctl.controlling);
	chip_back(&ec);
	for (i = 0; i < 10u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000) == 0);
	CHECK(ctl.debt == BC250_FAN_DEBT_NONE && !ctl.controlling && at_rest(&ec, BC250_HWMON_TARGET_REST));

	/* (e) A new device object (a remove, an unload): the controller is new and owes nothing, but the chip shows our
	 * bit and an old duty. The start gives the fan back with the M803 rest target. */
	start(&ec, &io, &ctl);
	ec_put8(&ec, BC250_HWMON_REG_MODE, BC250_HWMON_MODE_REST | BIT1);
	ec_put8(&ec, TARGET1, 230);
	bc250_fan_init(&ctl, 0, NULL);
	CHECK(bc250_fan_settle(&io, &ctl, 1, &action) == 0 && action == BC250_FAN_SETTLE_FOUND);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && !ctl.controlling && clean_writes(&ec));

	/* (f) Nothing owed and our bit clear: the start reads the mode and writes nothing. */
	start(&ec, &io, &ctl);
	CHECK(bc250_fan_settle(&io, &ctl, 1, &action) == 0 && action == BC250_FAN_SETTLE_NONE);
	CHECK(ec.logged == 0u && ctl.state == BC250_FAN_STATE_BOARD && !ctl.controlling && !ctl.fault);

	/* (g) A clean stop owes nothing, and a blind restore owes a verified one: the next start makes it. */
	start(&ec, &io, &ctl);
	CHECK(tick_at(&io, &ec, &ctl, 70000) == 0 && bc250_fan_handback(&io, &ctl, BC250_FAN_REASON_STOP) == 0);
	CHECK(ctl.debt == BC250_FAN_DEBT_NONE);
	CHECK(tick_at(&io, &ec, &ctl, 70000) == 0 && ctl.controlling);
	io.lock = NULL;
	io.unlock = NULL;
	bc250_fan_handback_blind(&io, &ctl);
	for (i = 0; i < 8u; i++)
		(void)ec_live(&ec, BC250_HWMON_REG_ENGINE);
	ec_io_write(&io, &ec);
	CHECK(!ctl.controlling && ctl.debt == BC250_FAN_DEBT_OWED);
	bc250_fan_init(&ctl, 1, &board);
	ec.logged = 0;
	CHECK(bc250_fan_settle(&io, &ctl, 1, &action) == 0 && action == BC250_FAN_SETTLE_RESTORE);
	CHECK(ec.logged > 0u && at_rest(&ec, BC250_HWMON_TARGET_REST) && ctl.debt == BC250_FAN_DEBT_NONE);
	CHECK(clean_writes(&ec) && ec.protocol_errors == 0);
}

/* ---- the slope rule, the hysteresis and the emergency -------------------------------------------------------- */

static void slope_rule(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	unsigned int i, last;

	start(&ec, &io, &ctl);
	CHECK(tick_at(&io, &ec, &ctl, 76000) == 0 && ctl.applied_pct == 95u);
	/* Down to 50 C: the curve's input stops 3 C above it, at 53 C, where the curve asks for 63 %. The output holds
	 * 95 % for 10 s. */
	for (i = 0; i < 9u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 50000) == 0 && ctl.applied_pct == 95u);
	CHECK(ctl.target_pct == bc250_fan_curve_eval(&ctl.curve, 53000));
	/* Then 10 points every 2 s, never past the target. */
	CHECK(tick_at(&io, &ec, &ctl, 50000) == 0 && ctl.applied_pct == 85u);
	CHECK(tick_at(&io, &ec, &ctl, 50000) == 0 && ctl.applied_pct == 85u);
	CHECK(tick_at(&io, &ec, &ctl, 50000) == 0 && ctl.applied_pct == 75u);
	CHECK(tick_at(&io, &ec, &ctl, 50000) == 0 && ctl.applied_pct == 75u);
	CHECK(tick_at(&io, &ec, &ctl, 50000) == 0 && ctl.applied_pct == 65u);
	CHECK(tick_at(&io, &ec, &ctl, 50000) == 0 && ctl.applied_pct == 65u);
	CHECK(tick_at(&io, &ec, &ctl, 50000) == 0 && ctl.applied_pct == ctl.target_pct);
	last = ctl.applied_pct;
	/* A rise is taken at once. */
	CHECK(tick_at(&io, &ec, &ctl, 84000) == 0 && ctl.applied_pct == bc250_fan_curve_eval(&ctl.curve, 84000));
	CHECK(ctl.applied_pct > last);

	/* The hysteresis: a wobble of less than 3 C does not move the curve's input down. */
	start(&ec, &io, &ctl);
	CHECK(tick_at(&io, &ec, &ctl, 70000) == 0);
	for (i = 0; i < 30u; i++)
		CHECK(tick_at(&io, &ec, &ctl, i % 2u ? 70000 : 67500) == 0 && ctl.target_pct == 85u);
	CHECK(ec.logged == 4u);		/* one take-over and nothing after it */
	CHECK(clean_writes(&ec));
}

static void emergency(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	struct bc250_fan_request r;
	unsigned int i;

	/* A quiet custom curve: 30 % at 86 C. */
	start(&ec, &io, &ctl);
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_CURVE;
	r.profile = BC250_FAN_PROFILE_CUSTOM;
	r.curve.points = 2;
	r.curve.p[0].c = 40; r.curve.p[0].pct = 20;
	r.curve.p[1].c = 90; r.curve.p[1].pct = 30;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(tick_at(&io, &ec, &ctl, 86000) == 0 && ctl.applied_pct == 30u && !ctl.emergency);
	/* 87 C: 100 % at once, whatever the curve says. */
	CHECK(tick_at(&io, &ec, &ctl, 87000) == 0 && ctl.state == BC250_FAN_STATE_EMERGENCY);
	CHECK(ec_peek8(&ec, TARGET1) == 255u && ctl.emergencies == 1u);
	/* Above 82 C it holds, however long. */
	for (i = 0; i < 30u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 83000) == 0 && ec_peek8(&ec, TARGET1) == 255u);
	/* At or below 82 C for 10 s it ends, and then the output falls by the slope rule, not at once. */
	for (i = 0; i < 9u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 82000) == 0 && ctl.emergency);
	CHECK(tick_at(&io, &ec, &ctl, 82000) == 0 && !ctl.emergency && ctl.applied_pct == 100u);
	CHECK(ctl.state == BC250_FAN_STATE_CURVE);
	/* A fixed duty yields to the emergency as well. */
	r.mode = BC250_FAN_MODE_FIXED;
	r.fixed_pct = 30;
	r.lease_ms = 60000;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ec_peek8(&ec, TARGET1) == bc250_fan_pct_to_raw(30));
	CHECK(tick_at(&io, &ec, &ctl, 88000) == 0 && ec_peek8(&ec, TARGET1) == 255u);
	CHECK(clean_writes(&ec) && ec.protocol_errors == 0);
}

/* ---- the load feed-forward (rule 10) ------------------------------------------------------------------------- */

/* The governor's load feed is what rule 10 is built on. These traces are written so that they also compile
 * against a policy that has no feed: the input fields and the controller's own boost state are then left out,
 * and what stays is the duty the trace must produce. A build without the rule answers those checks with the
 * curve's own duty, which is the point found on 2026-10-10: the curve alone is late.
 *
 *   (a) the LLM arm of 2026-10-10: 99 % busy for 50 s, Tctl 61 -> 77 C
 *   (b) an idle desktop
 *   (c) one-second spikes every ten seconds
 *   (d) a 20-minute game at 70 to 90 % busy
 *   (e) a boost with a lease, an EC fault and a handback inside it
 *   (f) a doubt that gives the fan back: the account runs, nothing engages until the retake
 *   (g) one late step, and a rise window that will not close over a gap
 *   (h) the account's margin against a quiet step inside a load
 *   (i) the blind give-back of a bugcheck or a hibernation
 *   (j) a measured rise outliving the reading that made it
 */
#ifdef BC250_FAN_BOOST_ARM_MS
#define HAVE_BOOST 1
#else
#define HAVE_BOOST 0
#endif

/* One second of inputs with the governor's load feed beside them. */
static struct bc250_fan_input load_input(struct ec_mock *ec, int tctl_mc, unsigned int permille, unsigned int mhz,
					 unsigned int mw)
{
	struct bc250_fan_input in = input(ec, tctl_mc);

#if HAVE_BOOST
	in.load_valid = 1;
	in.busy_permille = permille;
	in.gfx_mhz = mhz;
	in.socket_mw = mw;
	in.power_valid = 1;
#else
	(void)permille;
	(void)mhz;
	(void)mw;
#endif
	return in;
}

static int load_tick(struct bc250_hwmon_io *io, struct ec_mock *ec, struct bc250_fan_ctl *ctl, int mc,
		     unsigned int permille, unsigned int mhz, unsigned int mw)
{
	struct bc250_fan_input in = load_input(ec, mc, permille, mhz, mw);

	return bc250_fan_tick(io, ctl, &in);
}

/* The LLM arm: 99 % busy at 1500 MHz and 112 W, the temperature of the 2026-10-10 run. */
static int llm_tick(struct bc250_hwmon_io *io, struct ec_mock *ec, struct bc250_fan_ctl *ctl, int mc)
{
	return load_tick(io, ec, ctl, mc, 990, 1500, 112000);
}

/* An idle desktop: the GPU at its 500 MHz point, 45 W, a few permille of composition. */
static int idle_tick(struct bc250_hwmon_io *io, struct ec_mock *ec, struct bc250_fan_ctl *ctl, int mc)
{
	return load_tick(io, ec, ctl, mc, 4, 500, 45000);
}

static void load_boost(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	struct bc250_fan_request r;
	unsigned int i, curve_at_77;

	/* (a) The arm of 2026-10-10. The first second is the curve's answer, because one heavy second is a spike.
	 * The second second reaches BC250_FAN_BOOST_ARM_MS, and from there the fan runs at full speed although the
	 * curve asks for 72 % at 62 C: that is the whole point of the rule. */
	start(&ec, &io, &ctl);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0);
	CHECK(ctl.applied_pct == bc250_fan_curve_eval(&ctl.curve, 61000) && ctl.applied_pct < 100u);
	CHECK(llm_tick(&io, &ec, &ctl, 61500) == 0);
	CHECK(ctl.applied_pct == 100u && ec_peek8(&ec, TARGET1) == 255u);
	CHECK(bc250_fan_curve_eval(&ctl.curve, 61500) < 100u);		/* the curve would still be at 72 % */
#if HAVE_BOOST
	CHECK(ctl.boost && ctl.boosts == 1u && (ctl.boost_why & BC250_FAN_BOOST_WHY_BUSY) != 0u);
	CHECK((ctl.boost_why & BC250_FAN_BOOST_WHY_POWER) != 0u);	/* 112 W is over the threshold as well */
	CHECK(ctl.boost_raised);	/* the duty in force is the rule's own answer: that is what the driver reports */
#endif
	/* The arm's own ramp, 62 C to 77 C: full speed all the way, and the chip is written once. */
	for (i = 0; i < 46u; i++) {
		CHECK(llm_tick(&io, &ec, &ctl, 62000 + (int)i * 330) == 0);
		CHECK(ctl.applied_pct == 100u && ctl.target_pct == 100u);
	}
	CHECK(ctl.writes == 2u);		/* the take-over's duty and the boost's; nothing after that */
	CHECK(clean_writes(&ec) && ec.protocol_errors == 0);

	/* The load stops. The curve asks for 97 % at 77 C, and the boost holds full speed for its hold time all the
	 * same: BC250_FAN_BOOST_HOLD_MS after the heavy-time account has run out. */
	curve_at_77 = bc250_fan_curve_eval(&ctl.curve, 77000);
	CHECK(curve_at_77 == 97u);
	for (i = 0; i < 31u; i++) {
		CHECK(idle_tick(&io, &ec, &ctl, 77000) == 0);
		CHECK(ctl.applied_pct == 100u);
	}
#if HAVE_BOOST
	CHECK(ctl.boost);
	CHECK(idle_tick(&io, &ec, &ctl, 77000) == 0 && !ctl.boost);	/* the hold is over, the curve is under 100 % */
	CHECK(ctl.applied_pct == 100u && ctl.target_pct == curve_at_77);
	/* And the way down is the ordinary slope rule (rule 7): 10 s below, then at most 10 points every 2 s. The
	 * curve is 3 points under the duty in force, so the first step lands on it. */
	for (i = 0; i < 8u; i++)
		CHECK(idle_tick(&io, &ec, &ctl, 77000) == 0 && ctl.applied_pct == 100u);
	CHECK(idle_tick(&io, &ec, &ctl, 77000) == 0 && ctl.applied_pct == curve_at_77);
	CHECK(ctl.boost_ms >= 48000ull && ctl.boosts == 1u);
#endif

	/* (b) An idle desktop never boosts: two minutes of it, and the duty is the curve's. */
	start(&ec, &io, &ctl);
	for (i = 0; i < 120u; i++) {
		CHECK(idle_tick(&io, &ec, &ctl, 55000) == 0);
		CHECK(ctl.applied_pct == bc250_fan_curve_eval(&ctl.curve, 55000));
	}
	CHECK(ec_peek8(&ec, TARGET1) != 255u && ec.logged == 4u);
#if HAVE_BOOST
	CHECK(!ctl.boost && ctl.boosts == 0u && ctl.boost_ms == 0ull);
#endif

	/* (c) One busy second every ten: a menu, a single compile. The account never reaches the arming time. */
	start(&ec, &io, &ctl);
	for (i = 0; i < 12u; i++) {
		unsigned int j;

		CHECK(load_tick(&io, &ec, &ctl, 60000, 1000, 1500, 110000) == 0);
		for (j = 0; j < 9u; j++)
			CHECK(idle_tick(&io, &ec, &ctl, 60000) == 0);
		CHECK(ctl.applied_pct == bc250_fan_curve_eval(&ctl.curve, 60000));
	}
	CHECK(ec_peek8(&ec, TARGET1) != 255u);
#if HAVE_BOOST
	CHECK(!ctl.boost && ctl.boosts == 0u);
#endif

	/* (d) Twenty minutes of a game: 70 to 90 % busy at 1500 MHz and 100 W, 70 to 74 C. The boost engages once
	 * and holds, and the fan is written once more than the take-over: no thrashing for 20 minutes. */
	start(&ec, &io, &ctl);
	for (i = 0; i < 1200u; i++) {
		CHECK(load_tick(&io, &ec, &ctl, 70000 + (int)(i % 5u) * 1000, i % 2u ? 700u : 900u, 1500,
				100000) == 0);
		if (i >= 2u)
			CHECK(ctl.applied_pct == 100u);
	}
	CHECK(ctl.writes == 2u && ctl.failures == 0u);
#if HAVE_BOOST
	CHECK(ctl.boost && ctl.boosts == 1u);
	CHECK((ctl.boost_why & BC250_FAN_BOOST_WHY_POWER) != 0u);
#endif
	CHECK(clean_writes(&ec) && ec.protocol_errors == 0);

	/* (e) A lease inside a boost: a fixed duty is the operator's own number, and the feed-forward raises
	 * nothing while it runs (the emergency still does). The curve the lease ends with is boosted at once,
	 * because the load never stopped. */
	start(&ec, &io, &ctl);
	for (i = 0; i < 3u; i++)
		CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0);
	CHECK(ctl.applied_pct == 100u);
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_FIXED;
	r.fixed_pct = 40;
	r.lease_ms = 5000;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	for (i = 0; i < 4u; i++) {
		CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0);
		CHECK(ctl.applied_pct == 40u && ctl.state == BC250_FAN_STATE_FIXED);
#if HAVE_BOOST
		/* The arm stays, the raise does not: the fan turns at the operator's 40 %, so nothing the driver
		 * reports (the escape's BOOST flag, the log line, the window's card) may say full speed. */
		CHECK(ctl.boost && !ctl.boost_raised);
#endif
	}
	CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0);		/* the fifth second is the lease's last */
	CHECK(ctl.mode == BC250_FAN_MODE_CURVE && ctl.state == BC250_FAN_STATE_CURVE);
	CHECK(ctl.applied_pct == 100u && bc250_fan_curve_eval(&ctl.curve, 70000) == 85u);
#if HAVE_BOOST
	CHECK(ctl.boost && ctl.boost_raised && ctl.boosts == 1u);	/* one engagement, before the lease */
#endif
	/* A handback ends the boost: the duty is the board's again, and the driver has to see the load once more. */
	CHECK(bc250_fan_handback(&io, &ctl, BC250_FAN_REASON_USER) == 0);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST));
#if HAVE_BOOST
	CHECK(!ctl.boost && !ctl.boost_raised && ctl.boost_load_ms == 0u);
	/* And the measured rise goes with the duty: it was measured while this driver drove the fan. */
	CHECK(!ctl.rise_valid && ctl.rise_mc == 0 && ctl.rise_ms == 0u);
#endif

	/* The chip refuses while the boost holds the fan: the fault wins. The duty read-back does not follow, so
	 * the way back runs, the fault latches, and the boost is over with the duty it drove. */
	start(&ec, &io, &ctl);
	ec.readback_stuck = 1;
	CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && ctl.controlling);
	CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && ctl.applied_pct == 100u);
	/* The boost's own write restarted the settle time, so the read-back is judged a second later. */
	CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && !ctl.fault);
	CHECK(llm_tick(&io, &ec, &ctl, 70000) == BC250_FAN_E_VERIFY);
	CHECK(!ctl.controlling && ctl.fault && ctl.reason == BC250_FAN_REASON_READBACK);
	CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && clean_writes(&ec));
#if HAVE_BOOST
	CHECK(!ctl.boost);
	/* And a fault is final for the start: a heavy load after it writes nothing at all. */
	ec.logged = 0;
	for (i = 0; i < 30u; i++)
		CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0);
	CHECK(ec.logged == 0u && !ctl.boost);

	/* FanLoadBoost 0: the same arm, and the duty stays the curve's. */
	start(&ec, &io, &ctl);
	bc250_fan_load_boost(&ctl, 0);
	for (i = 0; i < 30u; i++) {
		CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0);
		CHECK(ctl.applied_pct == bc250_fan_curve_eval(&ctl.curve, 61000) && !ctl.boost);
	}
	/* Switched on again, the same load arms it. */
	bc250_fan_load_boost(&ctl, 1);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && !ctl.boost);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && ctl.boost && ctl.applied_pct == 100u);
	/* Switched off while it holds: the boost ends, and the slope rule takes the duty down from there. */
	bc250_fan_load_boost(&ctl, 0);
	CHECK(!ctl.boost);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && ctl.applied_pct == 100u);
	for (i = 0; i < 8u; i++)
		CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && ctl.applied_pct == 100u);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && ctl.applied_pct == 90u);

	/* The quiet profile: the same load, and the duty stays the curve's. The setting itself is still on. */
	start(&ec, &io, &ctl);
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_CURVE;
	r.profile = BC250_FAN_PROFILE_QUIET;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK && ctl.boost_enabled);
	for (i = 0; i < 30u; i++) {
		CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0);
		CHECK(ctl.applied_pct == 60u && !ctl.boost && ctl.boost_load_ms == 0u);
	}
	/* Its own curve and the emergency still give full speed. */
	CHECK(llm_tick(&io, &ec, &ctl, 85000) == 0 && ctl.applied_pct == 100u && !ctl.boost);
	CHECK(llm_tick(&io, &ec, &ctl, 87000) == 0 && ctl.emergency && ctl.applied_pct == 100u);
	/* Another profile under the same load arms the rule from the start of the account. */
	start(&ec, &io, &ctl);
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && llm_tick(&io, &ec, &ctl, 61000) == 0 && !ctl.boost);
	r.profile = BC250_FAN_PROFILE_STANDARD;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && !ctl.boost);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && ctl.boost && ctl.applied_pct == 100u);
	/* The quiet profile chosen while the boost holds: the boost ends, and the slope rule takes the duty down. */
	r.profile = BC250_FAN_PROFILE_QUIET;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	for (i = 0; i < 9u; i++)
		CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && !ctl.boost && ctl.applied_pct == 100u);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && ctl.applied_pct == 90u);
	/* A fixed duty over the quiet profile: the account runs under the lease, and the step that ends the lease
	 * already follows the quiet curve. */
	start(&ec, &io, &ctl);
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	r.mode = BC250_FAN_MODE_FIXED;
	r.profile = 0;
	r.fixed_pct = 40;
	r.lease_ms = 5000;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	for (i = 0; i < 4u; i++)
		CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && ctl.applied_pct == 40u && !ctl.boost_raised);
	CHECK(ctl.boost);
	CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && ctl.profile == BC250_FAN_PROFILE_QUIET);
	CHECK(ctl.applied_pct == 60u && !ctl.boost_raised);
	CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && ctl.applied_pct == 60u && !ctl.boost);

	/* The performance profile still gets the raise. */
	start(&ec, &io, &ctl);
	memset(&r, 0, sizeof(r));
	r.mode = BC250_FAN_MODE_CURVE;
	r.profile = BC250_FAN_PROFILE_PERFORMANCE;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && !ctl.boost);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && ctl.boost && ctl.boost_raised && ctl.applied_pct == 100u);
	/* The quiet profile gives the whole heavy-time account back, not only the flag. The next profile that gets
	 * the raise earns it from the start again. */
	r.profile = BC250_FAN_PROFILE_QUIET;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && !ctl.boost && ctl.boost_load_ms == 0u &&
	      ctl.boost_hold_ms == 0u && ctl.boost_why == 0u);
	r.profile = BC250_FAN_PROFILE_PERFORMANCE;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && !ctl.boost);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && ctl.boost);
	/* The step that chooses a fixed duty or full speed in an emergency starts the wait of the slope
	 * rule again, both halves of it. The quiet profile walks the fan down, which is when that wait runs. */
	r.mode = BC250_FAN_MODE_CURVE;
	r.profile = BC250_FAN_PROFILE_QUIET;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	for (i = 0; i < 11u; i++)
		CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0);
	/* The slope rule holds the duty for BC250_FAN_FALL_HOLD_MS and then walks it down a step at a time, so by
	 * now the gap of the next step is running. */
	CHECK(ctl.fall_wait_ms != 0u && ctl.applied_pct < 100u);
	r.mode = BC250_FAN_MODE_FIXED;
	r.profile = 0;
	r.fixed_pct = 70;
	r.lease_ms = 5000;
	CHECK(bc250_fan_set(&ctl, &r) == BC250_FAN_ERROR_OK);
	CHECK(llm_tick(&io, &ec, &ctl, 61000) == 0 && ctl.fall_wait_ms == 0u && ctl.below_ms == 0u);

	/* The temperature's own rise is a heavy load too, even with the GPU quiet: 1 C a second with the load feed
	 * present arms the boost. The window is BC250_FAN_BOOST_RISE_MS long, so the first one closes at 3 s. */
	start(&ec, &io, &ctl);
	for (i = 0; i < 8u; i++)
		CHECK(load_tick(&io, &ec, &ctl, 50000 + (int)i * 1500, 0, 500, 40000) == 0);
	CHECK(ctl.boost && (ctl.boost_why & BC250_FAN_BOOST_WHY_RISE) != 0u);
	CHECK(ctl.applied_pct == 100u);
	/* A rise without the feed is the curve's and the emergency's work, not the feed-forward's. */
	start(&ec, &io, &ctl);
	for (i = 0; i < 8u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 50000 + (int)i * 1500) == 0);
	CHECK(!ctl.boost && ctl.applied_pct < 100u);

	{
		struct bc250_fan_input in;

		/* (f) The boost needs a duty of ours to raise. A doubt held for 5 s gives the fan back (rule 4), and
		 * for the 30 s until the retake the board's own curve drives the fan: a heavy load fills the account
		 * and engages nothing, counts nothing and writes nothing. */
		start(&ec, &io, &ctl);
		CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && ctl.controlling);
		for (i = 0; i < 5u; i++) {
			in = input(&ec, 70000);
			in.tctl_valid = 0;
			CHECK(bc250_fan_tick(&io, &ctl, &in) == 0);
		}
		CHECK(!ctl.controlling && ctl.held_back && !ctl.boost && ctl.boosts == 0u);
		ec.logged = 0;
		for (i = 0; i < 29u; i++) {
			CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0);
			CHECK(!ctl.controlling && !ctl.boost && ctl.boosts == 0u && ctl.boost_ms == 0ull);
		}
		CHECK(ec.logged == 0u && ctl.boost_load_ms == BC250_FAN_BOOST_LOAD_MAX_MS);
		/* The retake's own step takes the fan; the step after it blows, because the load is already known. */
		CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && ctl.controlling && !ctl.boost);
		CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && ctl.boost && ctl.boosts == 1u && ctl.applied_pct == 100u);

		/* (g) One late step is no sustained load: a governor second that took four pays only
		 * BC250_FAN_BOOST_STEP_MAX_MS in, so the duty stays the curve's until a second such step. */
		start(&ec, &io, &ctl);
		in = load_input(&ec, 61000, 990, 1500, 112000);
		in.dt_ms = 4000;
		CHECK(bc250_fan_tick(&io, &ctl, &in) == 0 && !ctl.boost);
		CHECK(ctl.boost_load_ms == BC250_FAN_BOOST_STEP_MAX_MS);
		CHECK(ctl.applied_pct == bc250_fan_curve_eval(&ctl.curve, 61000) && ctl.applied_pct < 100u);
		in = load_input(&ec, 61000, 990, 1500, 112000);
		in.dt_ms = 4000;
		CHECK(bc250_fan_tick(&io, &ctl, &in) == 0 && ctl.boost && ctl.applied_pct == 100u);
		/* And a step that took four seconds opens the rise window again instead of closing one over the gap:
		 * a 2 C rise inside such a step is not the 3 C a second the rule looks for. */
		start(&ec, &io, &ctl);
		in = load_input(&ec, 50000, 0, 500, 40000);
		CHECK(bc250_fan_tick(&io, &ctl, &in) == 0);
		in = load_input(&ec, 52000, 0, 500, 40000);
		in.dt_ms = 4000;
		CHECK(bc250_fan_tick(&io, &ctl, &in) == 0 && !ctl.rise_valid && !ctl.boost);

		/* (h) The account's 4 s margin against a quiet step inside a load (the LLM arm has them): four heavy
		 * seconds fill it to the cap, and the first two quiet seconds leave it at or over the arming time, so
		 * the boost never enters its hold and the duty does not move. The third starts the hold. */
		start(&ec, &io, &ctl);
		for (i = 0; i < 4u; i++)
			CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0);
		CHECK(ctl.boost && ctl.boost_load_ms == BC250_FAN_BOOST_LOAD_MAX_MS && ctl.boost_hold_ms == 0u);
		CHECK(idle_tick(&io, &ec, &ctl, 70000) == 0 && ctl.boost && ctl.applied_pct == 100u);
		CHECK(ctl.boost_load_ms == BC250_FAN_BOOST_LOAD_MAX_MS - 1000u && ctl.boost_hold_ms == 0u);
		CHECK(idle_tick(&io, &ec, &ctl, 70000) == 0 && ctl.boost && ctl.applied_pct == 100u);
		CHECK(ctl.boost_load_ms == BC250_FAN_BOOST_ARM_MS && ctl.boost_hold_ms == 0u);
		CHECK(idle_tick(&io, &ec, &ctl, 70000) == 0 && ctl.boost && ctl.boost_hold_ms == 1000u);
		CHECK(ctl.boosts == 1u && ctl.writes == 2u);	/* one engagement, and the duty written once */
		/* The load comes back inside the hold: the account rises again and the hold goes with it. */
		CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && ctl.boost_hold_ms == 0u);
		CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0 && ctl.boost);
		CHECK(ctl.boost_hold_ms == 0u && ctl.boosts == 1u && ctl.writes == 2u);

		/* (i) The blind give-back (the bugcheck callback, FanResetDevice before a hibernation) leaves no boost
		 * behind either, so the start that comes back has to see the load again. */
		start(&ec, &io, &ctl);
		for (i = 0; i < 4u; i++)
			CHECK(llm_tick(&io, &ec, &ctl, 70000) == 0);
		CHECK(ctl.boost && ctl.boost_raised && ctl.boost_load_ms != 0u && ctl.rise_valid);
		bc250_fan_handback_blind(&io, &ctl);
		CHECK(!ctl.controlling && !ctl.boost && !ctl.boost_raised && ctl.boost_why == 0u);
		CHECK(ctl.boost_load_ms == 0u && ctl.boost_hold_ms == 0u);
		/* The rise too: a hibernation taken in the middle of a ramp would otherwise come back with a 3 C
		 * rise measured before the sleep and re-arm the rule on a cold chip. */
		CHECK(!ctl.rise_valid && ctl.rise_mc == 0 && ctl.rise_ms == 0u);

		/* (j) A measured rise is worth nothing without the reading that made it. The ramp of 1.5 C a second
		 * arms the boost through WHY_RISE alone; then the reader goes quiet, the doubt hands the fan back
		 * after 5 s (rule 4), and the 30 s wait for the retake runs with the GPU idle and the chip cool.
		 * A latched rise that no step can refresh would call every one of those steps heavy, fill the
		 * account to its cap and blow at full speed the step after the retake, on an idle board. */
		start(&ec, &io, &ctl);
		for (i = 0; i < 8u; i++)
			CHECK(load_tick(&io, &ec, &ctl, 50000 + (int)i * 1500, 0, 500, 40000) == 0);
		CHECK(ctl.rise_valid && ctl.boost && ctl.boost_why == BC250_FAN_BOOST_WHY_RISE);
		for (i = 0; i < 5u; i++) {
			in = input(&ec, 62000);
			in.tctl_valid = 0;
			CHECK(bc250_fan_tick(&io, &ctl, &in) == 0);
			CHECK(!ctl.rise_valid && ctl.rise_mc == 0 && ctl.rise_ms == 0u);
		}
		CHECK(!ctl.controlling && ctl.held_back && !ctl.boost && ctl.boost_load_ms == 0u);
		for (i = 0; i < 29u; i++) {
			CHECK(load_tick(&io, &ec, &ctl, 62000, 0, 500, 40000) == 0);
			CHECK(ctl.boost_load_ms == 0u && !ctl.boost);
		}
		CHECK(load_tick(&io, &ec, &ctl, 62000, 0, 500, 40000) == 0 && ctl.controlling);
		CHECK(load_tick(&io, &ec, &ctl, 62000, 0, 500, 40000) == 0 && !ctl.boost && ctl.applied_pct < 100u);
	}
#endif
}

static void disabled(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	unsigned int i;

	/* EnableFanControl 0: the read path of Part A and nothing else, at every temperature. */
	ec_unit_a_m803(&ec);
	ec_io_write(&io, &ec);
	memset(&ctl, 0, sizeof(ctl));
	bc250_fan_init(&ctl, 0, NULL);
	for (i = 0; i < 20u; i++)
		CHECK(tick_at(&io, &ec, &ctl, 60000 + (int)i * 2000) == 0);
	CHECK(ec.logged == 0u && ec.writes_latch == 0u && ctl.state == BC250_FAN_STATE_OFF);
}

/* BD-148: an absent/stale SMU sample removes only the power contribution. The native metrics test drives
 * that freshness result; here the real fan policy must still use temperature, temperature rise and GPU load. */
static void missing_power(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	struct bc250_fan_input in;
	unsigned int i;

	start(&ec, &io, &ctl);
	for (i = 0; i < 10; i++) {
		in = load_input(&ec, 60000, 0, 500, 300000);
		in.power_valid = 0;
		CHECK(bc250_fan_tick(&io, &ctl, &in) == 0);
		CHECK((ctl.boost_why & BC250_FAN_BOOST_WHY_POWER) == 0 && !ctl.boost);
	}
	CHECK(ctl.controlling && ctl.applied_pct == bc250_fan_curve_eval(&ctl.curve, 60000));
	for (i = 0; i < 3; i++) {
		in = load_input(&ec, 60000, 990, 1500, 0);
		in.power_valid = 0;
		CHECK(bc250_fan_tick(&io, &ctl, &in) == 0);
	}
	CHECK(ctl.boost && (ctl.boost_why & BC250_FAN_BOOST_WHY_BUSY) != 0 && ctl.applied_pct == 100);
	start(&ec, &io, &ctl);
	for (i = 0; i < 8; i++) {
		in = load_input(&ec, 50000 + (int)i * 1500, 0, 500, 0);
		in.power_valid = 0;
		CHECK(bc250_fan_tick(&io, &ctl, &in) == 0);
	}
	CHECK(ctl.boost && (ctl.boost_why & BC250_FAN_BOOST_WHY_RISE) != 0 && ctl.applied_pct == 100);
	in = load_input(&ec, 87000, 0, 500, 0);
	in.power_valid = 0;
	CHECK(bc250_fan_tick(&io, &ctl, &in) == 0 && ctl.emergency && ctl.applied_pct == 100);
	CHECK(clean_writes(&ec));
}

/* BD-143, a witness for the field report "100 % fan with a short screen refresh every couple of minutes" (tester.29,
 * guard 41 C, GPU idle at 500 MHz). Compare the default policy with the default-off confirmation candidate for a
 * modeled short burst that heats the chip and not the GPU, such as a desktop restart or a background CPU task.
 * The guard rises from 41 C by a peak of 3 to 8 C in two steps and falls back in three. The GPU stays idle and the
 * socket under 85 W. The rise window is 3 s, so the step at which the spike starts (its phase) decides what a
 * window sees: each spike runs at the three phases of the window. */
static void field_spike(void)
{
#if HAVE_BOOST
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	unsigned int peak, phase, i, confirm;

	for (confirm = 0; confirm <= 1u; confirm++) {
	for (peak = 3u; peak <= 8u; peak++) {
		unsigned int full[3] = { 0, 0, 0 };

		for (phase = 0; phase < 3u; phase++) {
			const int top = 41000 + (int)peak * 1000;
			const int shape[5] = { 41000 + (top - 41000) / 2, top, top - (top - 41000) / 3,
					       41000 + (top - 41000) / 3, 41000 };

			start(&ec, &io, &ctl);
			CHECK(ctl.rise_confirm == 0u);
			bc250_fan_rise_confirm(&ctl, (int)confirm);
			for (i = 0; i < 70u; i++) {
				const unsigned int at = i - (3u + phase);
				const int mc = i >= 3u + phase && at < 5u ? shape[at] : 41000;

				CHECK(load_tick(&io, &ec, &ctl, mc, 30, 500, 50000) == 0);
				if (ctl.applied_pct == 100u)
					full[phase]++;
			}
			/* The spike is over long before the end of the trace: no boost, and the duty is off full speed. */
			CHECK(!ctl.boost && ctl.applied_pct < 100u);
			if (confirm) CHECK(full[phase] == 0u && ctl.boosts == 0u);
			else CHECK(full[phase] == ((peak >= 6u || phase == 2u || (peak == 5u && phase == 1u)) ? 41u : 0u));
		}
		printf("BD-143 confirm %u spike of %u C at an idle GPU: full speed for %u / %u / %u s at the three phases\n", confirm, peak,
		       full[0], full[1], full[2]);
	}
	}
#endif
}

static void confirmed_rise(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	struct bc250_fan_input in;
	unsigned int i, kind;
	const int separated[] = {41000,42000,43000,44000,44000,44000,44000,45000,46000,47000,47000};

	start(&ec, &io, &ctl);
	bc250_fan_rise_confirm(&ctl, 1);
	/* A latched first window is read on several ticks; none of those ticks is a second window. */
	for (i = 0; i <= 6u; i++) {
		CHECK(load_tick(&io, &ec, &ctl, 41000 + (int)i * 1000, 30, 500, 50000) == 0);
		CHECK(!ctl.boost && ctl.applied_pct < 100u);
	}
	CHECK(ctl.rise_streak == 2u);
	CHECK(load_tick(&io, &ec, &ctl, 48000, 30, 500, 50000) == 0);
	CHECK(ctl.boost && ctl.boost_why == BC250_FAN_BOOST_WHY_RISE && ctl.applied_pct == 100u);
	CHECK(bc250_fan_handback(&io, &ctl, BC250_FAN_REASON_STOP) == 0);
	CHECK(!ctl.rise_streak && !ctl.rise_valid && !ctl.boost);

	start(&ec, &io, &ctl);
	bc250_fan_rise_confirm(&ctl, 1);
	for (i = 0; i < sizeof(separated) / sizeof(separated[0]); i++) {
		CHECK(load_tick(&io, &ec, &ctl, separated[i], 30, 500, 50000) == 0);
		CHECK(!ctl.boost);
	}
	/* A missing guard or a late tick cannot join windows across a gap. */
	for (kind = 0; kind < 2u; kind++) {
		start(&ec, &io, &ctl);
		bc250_fan_rise_confirm(&ctl, 1);
		for (i = 0; i <= 3u; i++) CHECK(load_tick(&io, &ec, &ctl, 41000 + (int)i * 1000, 30, 500, 50000) == 0);
		CHECK(ctl.rise_streak == 1u);
		in = load_input(&ec, 44000, 30, 500, 50000);
		if (kind) in.dt_ms = BC250_FAN_BOOST_STEP_MAX_MS + 1u;
		else in.tctl_valid = 0;
		CHECK(bc250_fan_tick(&io, &ctl, &in) == 0);
		CHECK(!ctl.rise_streak && !ctl.boost);
	}
	/* Busy alone and power alone still engage after two seconds, without temperature confirmation. */
	for (kind = 0; kind < 2u; kind++) {
		start(&ec, &io, &ctl);
		bc250_fan_rise_confirm(&ctl, 1);
		for (i = 0; i < 2u; i++)
			CHECK(load_tick(&io, &ec, &ctl, 60000, kind ? 30u : 990u, 1500, kind ? 112000u : 50000u) == 0);
		CHECK(ctl.boost && ctl.applied_pct == 100u && !ctl.rise_streak);
		CHECK(ctl.boost_why == (kind ? BC250_FAN_BOOST_WHY_POWER : BC250_FAN_BOOST_WHY_BUSY));
	}
	/* Thermal protection is outside the candidate, even with the whole load feed-forward disabled. */
	start(&ec, &io, &ctl);
	bc250_fan_rise_confirm(&ctl, 1);
	bc250_fan_load_boost(&ctl, 0);
	CHECK(load_tick(&io, &ec, &ctl, 87000, 0, 500, 50000) == 0);
	CHECK(ctl.emergency && ctl.applied_pct == 100u && !ctl.boost);
	CHECK(clean_writes(&ec));
}

/* ---- bad accesses at each place ------------------------------------------------------------------------------ */

/* The transport with a fault that begins at access `bad_from`: a bad read answers `bad_value` and a bad write does not
 * land. The chip stays healthy, as it does when another program moves the index between two port accesses of the
 * driver. BAD_ONCE is one collision. With BAD_EVERY_SECOND no two readings in a row agree, and the writes land, so that
 * a byte the driver should have refused reaches the chip. With BAD_ALWAYS all readings agree on the wrong byte, which
 * no rule of the driver can see. */
enum { BAD_NEVER, BAD_ONCE, BAD_EVERY_SECOND, BAD_ALWAYS, BAD_SHAPES };
static unsigned int bad_shape, bad_from, bad_seen;
static unsigned char bad_value;

static int bad_now(void)
{
	unsigned int n = bad_seen++;

	if (bad_shape == BAD_NEVER || n < bad_from)
		return 0;
	return bad_shape == BAD_ALWAYS || n == bad_from || (bad_shape == BAD_EVERY_SECOND && (n - bad_from) % 2u == 0u);
}

static unsigned char bad_in8(void *context, unsigned int port)
{
	unsigned char value = ec_in8(context, port);

	return bad_now() ? bad_value : value;
}

static void bad_out8_data(void *context, unsigned char value)
{
	if (bad_now() && bad_shape != BAD_EVERY_SECOND)
		((struct ec_mock *)context)->step = 0;
	else
		ec_out8_data(context, value);
}

enum { FAULT_TAKE, FAULT_WRITE, FAULT_HANDBACK, FAULT_SETTLE, FAULT_FOUND, FAULT_CLEAR, FAULT_BLIND, FAULT_OPS };

/* Brings a new model to the state in front of the operation and runs the operation with the fault. */
static void faulty_run(unsigned int op, struct ec_mock *ec, struct bc250_hwmon_io *io, struct bc250_fan_ctl *ctl)
{
	unsigned int action;

	if (op == FAULT_SETTLE) {
		failed_stop(ec, io, ctl);
		bc250_fan_init(ctl, 1, NULL);
	} else {
		start(ec, io, ctl);
		if (op != FAULT_TAKE && op != FAULT_CLEAR)
			CHECK(tick_at(io, ec, ctl, 60000) == 0 && ctl->controlling);
		if (op == FAULT_FOUND) {	/* the driver that held the fan is gone, and so is its record */
			memset(ctl, 0, sizeof(*ctl));
			bc250_fan_init(ctl, 1, NULL);
		}
	}
	io->in8 = bad_in8;
	io->out8_data = bad_out8_data;
	bad_seen = 0;
	switch (op) {
	case FAULT_TAKE: (void)tick_at(io, ec, ctl, 60000); break;
	case FAULT_WRITE: (void)tick_at(io, ec, ctl, 80000); break;
	case FAULT_HANDBACK: (void)bc250_fan_handback(io, ctl, BC250_FAN_REASON_STOP); break;
	case FAULT_BLIND: bc250_fan_handback_blind(io, ctl); break;
	case FAULT_SETTLE:
	case FAULT_FOUND:
	case FAULT_CLEAR: (void)bc250_fan_settle(io, ctl, 1, &action); break;
	}
}

/* The board changes the mode of another fan while the driver holds this one. Both ways back keep the change. */
static void other_fans(void)
{
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	unsigned int blind, i;

	for (blind = 0; blind < 2u; blind++) {
		start(&ec, &io, &ctl);
		CHECK(tick_at(&io, &ec, &ctl, 60000) == 0 && ctl.controlling);
		board_mode = 0xA4;
		ec_put8(&ec, BC250_HWMON_REG_MODE, board_mode | BIT1);
		if (blind)
			bc250_fan_handback_blind(&io, &ctl);
		else
			CHECK(bc250_fan_handback(&io, &ctl, BC250_FAN_REASON_STOP) == 0);
		for (i = 0; i < 4u; i++)	/* the blind path does not wait for the close */
			(void)model_read(&ec, BC250_HWMON_REG_ENGINE);
		CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && clean_writes(&ec));
		board_mode = BC250_HWMON_MODE_REST;
	}
}

static void bad_accesses(void)
{
	static const char *const names[FAULT_OPS] = { "take", "write", "handback", "settle", "found", "clear", "blind" };
	static const char *const shapes[BAD_SHAPES] = { "none", "one access", "every second one", "all later ones" };
	static const unsigned char values[] = { 0x00, 0xFF, 0x5A, 0xA5, 0x02 };
	struct ec_mock ec;
	struct bc250_hwmon_io io;
	struct bc250_fan_ctl ctl;
	unsigned int op, at, v, shape, accesses, action, i;

	board_mode = 0xA4;
	for (op = 0; op < FAULT_OPS; op++) {
		bad_shape = BAD_NEVER;
		faulty_run(op, &ec, &io, &ctl);
		accesses = bad_seen;
		CHECK(accesses >= 2u);
		for (at = 0; at < accesses; at++)
			for (v = 0; v < sizeof(values) / sizeof(values[0]); v++)
				for (shape = BAD_ONCE; shape < BAD_SHAPES; shape++) {
					int before = failures;

					bad_from = at;
					bad_shape = shape;
					bad_value = values[v];
					faulty_run(op, &ec, &io, &ctl);
					/* The driver knows that it holds the fan. Only a start that looks for the bit of an
					 * earlier driver needs a reading for that. */
					if (op != FAULT_FOUND || shape == BAD_ONCE)
						CHECK((ec_peek8(&ec, BC250_HWMON_REG_MODE) & BIT1) == 0u ||
						      ctl.controlling || ctl.debt == BC250_FAN_DEBT_OWED);
					/* A bugcheck waits for one more poll and one more pair of readings, or for all polls
					 * if the request did not land. */
					if (op == FAULT_BLIND)
						CHECK(bad_seen <= (shape == BAD_EVERY_SECOND ? accesses + 3u :
								   BC250_FAN_BLIND_POLL_MAX + 8u));
					if (shape != BAD_ALWAYS) {
						/* The other fans keep their mode, and a start that owes nothing writes nothing. */
						CHECK((ec_peek8(&ec, BC250_HWMON_REG_MODE) | BIT1) == (board_mode | BIT1));
						CHECK(op != FAULT_CLEAR || ec.logged == 0u);
						/* A stop, and the next start if the stop failed, end at the board's state. */
						bad_shape = BAD_NEVER;
						(void)bc250_fan_handback(&io, &ctl, BC250_FAN_REASON_STOP);
						bc250_fan_init(&ctl, 1, NULL);
						(void)bc250_fan_settle(&io, &ctl, 1, &action);
						for (i = 0; i < 4u; i++)	/* the blind path does not wait for the close */
							(void)model_read(&ec, BC250_HWMON_REG_ENGINE);
						CHECK(at_rest(&ec, BC250_HWMON_TARGET_REST) && clean_writes(&ec));
					}
					if (failures != before)
						printf("  %s: access %u of %u, value 0x%02X, %s\n", names[op], at, accesses,
						       bad_value, shapes[shape]);
				}
	}
	board_mode = BC250_HWMON_MODE_REST;
}

int main(void)
{
	field_spike();
	confirmed_rise();
	missing_power();
	curves();
	requests();
	handshake();
	restore_record();
	exit_paths();
	leases();
	doubt();
	refusals();
	restore_debt();
	other_fans();
	bad_accesses();
	slope_rule();
	emergency();
	load_boost();
	disabled();
	printf("fan control: %d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
