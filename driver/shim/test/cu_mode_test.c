/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host test of the CU mode (driver/shim/bc250_cu_mode.c, docs/design/cu-mode.md): the setting and
 * the boot guard (bc250_cu_decide), the register values (bc250_cu_targets_ex), the CU bitmap the caps
 * report (bc250_cu_info_from_wgps), and the register sequence itself (bc250_cu_mode_apply) against a
 * model of the four banked shader arrays behind GRBM_GFX_INDEX. Every register the sequence touches
 * must be in the miniport's Gfx allow table (driver/kmd/regs.generated.h), or the lab start would
 * stop at the first refused access.
 *
 *   pwsh driver\shim\test\run_cu_mode.ps1
 *
 * Stock values are unit A's (the reference's measurement, fact M5's derivation): CC 0xfff80000
 * (WGPs 3 and 4 inactive), SPI 0x7 on every shader array.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "amdgpu.h"
#include "bc250_cu_mode.h"
#include "nv.h"                         /* cyan_skillfish_reg_base_init() */

#include "gc/gc_10_1_0_offset.h"
#include "gc/gc_10_1_0_sh_mask.h"
#include "soc15_common.h"

/* The miniport's allow tables. The DCN table's element type lives in bc250kmd.h, which is kernel
 * only; this is its layout, for the one table the test does not read. */
typedef struct { const char *Name; unsigned long Offset; } BC250_DCN_REG_INFO;
#define BC250_REGS_WITH_TABLES
#include "../../kmd/regs.generated.h"

#define STOCK_CC	0xfff80000u
#define STOCK_SPI	0x7u
#define FULL_CC		0xffe00000u
#define FULL_SPI	0x1Fu
#define SA		4u

static int g_failures, g_checks;

#define CHECK(cond) \
	do { g_checks++; if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } } while (0)
#define CHECK_EQ(a, b) \
	do { unsigned long long a_ = (a), b_ = (b); g_checks++; if (a_ != b_) { \
		fprintf(stderr, "FAIL %s:%d: %s == 0x%llX, expected %s == 0x%llX\n", __FILE__, __LINE__, #a, a_, #b, b_); \
		g_failures++; } } while (0)

/* ---- the register model ------------------------------------------------------------------ */

static struct amdgpu_device *g_adev;
static unsigned int g_idx_grbm, g_idx_cc, g_idx_user, g_idx_spi, g_idx_pg, g_idx_aon;

static struct {
	unsigned int grbm;
	unsigned int cc[SA], user[SA], spi[SA];
	unsigned int pg_cntl, aon;
	unsigned int stuck_spi_sa;	/* SA + 1 whose SPI ignores writes, 0 = none */
	unsigned int stuck_cc_sa;	/* the same for CC */
	unsigned int drop_after;	/* CC/SPI writes after this many are dropped, 0 = never */
	unsigned int banked_writes;	/* CC/SPI writes that reached the model */
	unsigned int refused;		/* accesses outside the Gfx allow table */
} m;

static void model_reset(unsigned int cc, unsigned int spi)
{
	unsigned int k;

	memset(&m, 0, sizeof(m));
	m.grbm = 0xE0000000u;
	for (k = 0; k < SA; k++) {
		m.cc[k] = cc;
		m.user[k] = 0;
		m.spi[k] = spi;
	}
	m.aon = 0;
}

static int allowed(unsigned int dword_index)
{
	unsigned int i;

	for (i = 0; i < BC250_MMIO_GFX_ALLOW_COUNT; i++)
		if (g_MmioGfxAllow[i] == dword_index * 4u)
			return 1;
	return 0;
}

/* The SAs a GRBM_GFX_INDEX value addresses: one, or all of them for a broadcast. Every access is for all instances. */
static unsigned int selected(unsigned int *list)
{
	unsigned int se_bc = REG_GET_FIELD(m.grbm, GRBM_GFX_INDEX, SE_BROADCAST_WRITES);
	unsigned int sa_bc = REG_GET_FIELD(m.grbm, GRBM_GFX_INDEX, SA_BROADCAST_WRITES);
	unsigned int se = REG_GET_FIELD(m.grbm, GRBM_GFX_INDEX, SE_INDEX);
	unsigned int sh = REG_GET_FIELD(m.grbm, GRBM_GFX_INDEX, SA_INDEX);
	unsigned int i, j, n = 0;

	CHECK(REG_GET_FIELD(m.grbm, GRBM_GFX_INDEX, INSTANCE_BROADCAST_WRITES) == 1u);
	for (i = 0; i < 2u; i++)
		for (j = 0; j < 2u; j++)
			if ((se_bc || i == se) && (sa_bc || j == sh))
				list[n++] = i * 2u + j;
	return n;
}

unsigned int bc250_shim_rreg(struct amdgpu_device *adev, unsigned int dword_index)
{
	unsigned int list[SA], n;

	(void)adev;
	if (!allowed(dword_index))
		m.refused++;
	n = selected(list);
	/* A broadcast read answers from the first SA, as the hardware's SE0/SA0. */
	if (dword_index == g_idx_grbm) return m.grbm;
	if (dword_index == g_idx_cc) return n ? m.cc[list[0]] : 0;
	if (dword_index == g_idx_user) return n ? m.user[list[0]] : 0;
	if (dword_index == g_idx_spi) return n ? m.spi[list[0]] : 0;
	if (dword_index == g_idx_pg) return m.pg_cntl;
	if (dword_index == g_idx_aon) return m.aon;
	fprintf(stderr, "read of unmodelled register 0x%05X\n", dword_index * 4u);
	g_failures++;
	return 0;
}

void bc250_shim_wreg(struct amdgpu_device *adev, unsigned int dword_index, unsigned int value)
{
	unsigned int list[SA], n, k;

	(void)adev;
	if (!allowed(dword_index))
		m.refused++;
	if (dword_index == g_idx_grbm) {
		m.grbm = value;
		return;
	}
	if (dword_index != g_idx_cc && dword_index != g_idx_spi) {
		fprintf(stderr, "write of register 0x%05X, which the CU mode must never write\n", dword_index * 4u);
		g_failures++;
		return;
	}
	m.banked_writes++;
	if (m.drop_after && m.banked_writes > m.drop_after)
		return;
	n = selected(list);
	for (k = 0; k < n; k++) {
		if (dword_index == g_idx_cc) {
			if (m.stuck_cc_sa != list[k] + 1u)
				m.cc[list[k]] = value;
		} else if (m.stuck_spi_sa != list[k] + 1u)
			m.spi[list[k]] = value;
	}
}

void bc250_shim_udelay(unsigned int usec) { (void)usec; }
void bc250_shim_wdoorbell64(struct amdgpu_device *adev, unsigned int index, unsigned long long value)
{
	(void)adev; (void)index; (void)value;
}
void bc250_shim_log(int level, void *dev, const char *fmt, ...) { (void)level; (void)dev; (void)fmt; }
int bc250_shim_mem_alloc(struct amdgpu_device *adev, enum bc250_mem_domain domain,
			 unsigned int size, unsigned int align, struct bc250_mem *out)
{
	(void)adev; (void)domain; (void)size; (void)align; (void)out;
	return -1;
}
void bc250_shim_mem_free(struct amdgpu_device *adev, struct bc250_mem *mem) { (void)adev; (void)mem; }

/* gfx_v10_0_select_se_sh(), as bc250_gfx.c transcribes it (there it is static). */
static void select_se_sh(struct amdgpu_device *adev, unsigned int se, unsigned int sh, unsigned int instance)
{
	u32 data;

	if (instance == 0xffffffff)
		data = REG_SET_FIELD(0, GRBM_GFX_INDEX, INSTANCE_BROADCAST_WRITES, 1);
	else
		data = REG_SET_FIELD(0, GRBM_GFX_INDEX, INSTANCE_INDEX, instance);
	if (se == 0xffffffff)
		data = REG_SET_FIELD(data, GRBM_GFX_INDEX, SE_BROADCAST_WRITES, 1);
	else
		data = REG_SET_FIELD(data, GRBM_GFX_INDEX, SE_INDEX, se);
	if (sh == 0xffffffff)
		data = REG_SET_FIELD(data, GRBM_GFX_INDEX, SA_BROADCAST_WRITES, 1);
	else
		data = REG_SET_FIELD(data, GRBM_GFX_INDEX, SA_INDEX, sh);
	WREG32_SOC15(GC, 0, mmGRBM_GFX_INDEX, data);
}

static unsigned int broadcast_index(void)
{
	u32 data = REG_SET_FIELD(0, GRBM_GFX_INDEX, INSTANCE_BROADCAST_WRITES, 1);

	data = REG_SET_FIELD(data, GRBM_GFX_INDEX, SE_BROADCAST_WRITES, 1);
	return REG_SET_FIELD(data, GRBM_GFX_INDEX, SA_BROADCAST_WRITES, 1);
}

static void run(struct bc250_cu_mode_hw *hw, unsigned int mode, unsigned int disable,
		const unsigned int *stock_cc, const unsigned int *stock_spi)
{
	unsigned int k;

	memset(hw, 0, sizeof(*hw));
	hw->mode = mode;
	hw->disable = disable;
	hw->max_cu_per_sh = 10;
	if (stock_cc) {
		hw->have_stock = 1;
		for (k = 0; k < SA; k++) {
			hw->stock_cc[k] = stock_cc[k];
			hw->stock_spi[k] = stock_spi[k];
		}
	}
	bc250_cu_mode_apply(g_adev, hw, select_se_sh);
}

static void check_registers(unsigned int cc, unsigned int spi)
{
	unsigned int k;

	for (k = 0; k < SA; k++) {
		CHECK_EQ(m.cc[k], cc);
		CHECK_EQ(m.spi[k], spi);
	}
}

/* ---- cases ------------------------------------------------------------------------------- */

static struct bc250_cu_request request(int present, unsigned int mode)
{
	struct bc250_cu_request r;

	memset(&r, 0, sizeof(r));
	r.mode_present = present;
	r.mode = mode;
	r.sa_count = SA;
	r.wgps_per_sa = 5;
	return r;
}

static void test_decide_closed_record(void);

/* BD-343: a 40 request that a start with a display confirmed stays applied over later starts that nobody
 * confirms by the display milestone (a start without output: CONFIRM by the no-output rule calls no
 * CuModeConfirm). The registry is modelled as cumode.c CuModePrepare writes it. */
struct cu_reg { unsigned int mode, pending, confirmed; int fallbacks; };

static struct bc250_cu_decision cu_start(struct cu_reg *g)
{
	struct bc250_cu_request r = request(1, g->mode);
	struct bc250_cu_decision d;

	r.pending = g->pending;
	r.confirmed = g->confirmed;
	bc250_cu_decide(&r, &d);
	if (d.force_stock) { g->mode = 24; g->pending = 0; g->fallbacks++; }
	else if (d.clear_pending) g->pending = 0;
	if (d.mark_pending) g->pending = d.encoded;
	return d;
}

static void test_confirmed_survives_headless_starts(void)
{
	struct cu_reg g = { 40, 0, 0, 0 };
	struct bc250_cu_decision d;
	int i;

	/* A start with a display: pending, then confirmed (CuModeConfirm: Pending away, Confirmed written). */
	d = cu_start(&g);
	CHECK(d.mark_pending && g.pending == 40);
	g.pending = 0; g.confirmed = d.encoded;
	/* Three starts without output: 40 runs, no mark, no fallback. */
	for (i = 0; i < 3; i++) {
		d = cu_start(&g);
		CHECK_EQ(d.mode, 40); CHECK(d.confirmed && !d.mark_pending && !d.force_stock);
		CHECK(g.pending == 0 && g.mode == 40 && g.fallbacks == 0);
	}
	/* Control: a request that no start with a display confirmed yet. A start without output leaves it
	 * pending, and the next start falls back, as after any unconfirmed start. */
	g.confirmed = 0;
	d = cu_start(&g);
	CHECK(d.mark_pending && g.pending == 40);
	d = cu_start(&g);
	CHECK(d.force_stock && g.mode == 24 && g.fallbacks == 1);
}

static void test_decide(void)
{
	struct bc250_cu_request r;
	struct bc250_cu_decision d;

	r = request(0, 0);
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 24); CHECK_EQ(d.reason, BC250_CU_REASON_NONE);
	CHECK(!d.mark_pending && !d.clear_pending && !d.force_stock);

	r = request(1, 24);
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 24); CHECK_EQ(d.reason, BC250_CU_REASON_NONE);

	r = request(1, 32);
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 24); CHECK_EQ(d.reason, BC250_CU_REASON_INVALID_SETTING);
	CHECK(!d.force_stock && !d.mark_pending);

	r = request(1, 0);
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.reason, BC250_CU_REASON_INVALID_SETTING);

	/* A fresh 40: pending before anything is written. */
	r = request(1, 40);
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 40); CHECK_EQ(d.encoded, 40); CHECK(d.mark_pending); CHECK(!d.confirmed);
	CHECK(!d.clear_pending);

	/* The boot guard: the mark of a start nobody confirmed. */
	r.pending = 40;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 24); CHECK_EQ(d.reason, BC250_CU_REASON_PENDING_UNCONFIRMED);
	CHECK(d.force_stock); CHECK(d.clear_pending); CHECK(!d.mark_pending);

	/* Confirmed on an earlier start: nothing pending. */
	r = request(1, 40);
	r.confirmed = 40;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 40); CHECK(d.confirmed); CHECK(!d.mark_pending);

	/* A confirmation covers only the request it was made for. */
	r.disable_present = 1;
	r.disable = 1u << 4;		/* WGP 4 of SA 0 */
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 40); CHECK_EQ(d.encoded, 40u | (0x10u << 8)); CHECK(d.mark_pending); CHECK(!d.confirmed);

	/* Disable bits past the fourth SA. */
	r.disable = 1u << 20;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 24); CHECK_EQ(d.reason, BC250_CU_REASON_INVALID_DISABLE);

	/* 24 with a stale mark: the mark goes. */
	r = request(1, 24);
	r.pending = 40;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 24); CHECK(d.clear_pending); CHECK(!d.force_stock);

	r = request(1, 40);
	r.wgps_per_sa = 6;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 24); CHECK_EQ(d.reason, BC250_CU_REASON_TOPOLOGY);

	CHECK(bc250_cu_hardware_fallback(40, 24));
	CHECK(bc250_cu_hardware_fallback(40, 0));
	CHECK(!bc250_cu_hardware_fallback(40, 40));
	CHECK(!bc250_cu_hardware_fallback(24, 24));
	CHECK(!bc250_cu_hardware_fallback(24, 0));

	test_decide_closed_record();
}

/* The durable record of a fallback (0.7.216.62, BD-077): CuModeClosedReason tells the release installer, one
 * boot later, that the driver wrote CuMode 24 and the tester did not. force_stock writes it, a start with a
 * CuMode other than 24 deletes it, and a start that reads 24 (or no value, which means 24) leaves it where it
 * is. The release default is 40, so without the record an unconfirmed start would hold a tester at 24 compute
 * units through every later upgrade. */
static void test_decide_closed_record(void)
{
	struct bc250_cu_request r;
	struct bc250_cu_decision d;

	/* The boot guard's fallback records its own reason and does not clear the record it writes. */
	r = request(1, 40);
	r.pending = 40;
	bc250_cu_decide(&r, &d);
	CHECK(d.force_stock && d.closed_reason == BC250_CU_REASON_PENDING_UNCONFIRMED && d.closed_reason == 3u &&
	      !d.clear_closed);
	/* A fallback over an older record writes the new reason. */
	r.closed_present = 1; r.closed = BC250_CU_REASON_READBACK;
	bc250_cu_decide(&r, &d);
	CHECK(d.force_stock && d.closed_reason == BC250_CU_REASON_PENDING_UNCONFIRMED && !d.clear_closed);

	/* The next start of the fallback's own boot, and every start after it: CuMode 24, reason NONE over
	 * CuModeLastReason, and the record untouched. This is the start that would make the installer blind
	 * without the record (BD-069 for the CU mode). */
	r = request(1, 24);
	r.closed_present = 1; r.closed = BC250_CU_REASON_PENDING_UNCONFIRMED;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 24); CHECK_EQ(d.reason, BC250_CU_REASON_NONE);
	CHECK(d.closed_reason == BC250_CU_REASON_PENDING_UNCONFIRMED && !d.clear_closed && !d.force_stock);
	/* An absent CuMode means 24, so it keeps the record too. */
	r = request(0, 0);
	r.closed_present = 1; r.closed = BC250_CU_REASON_POWER_GATING;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 24);
	CHECK(d.closed_reason == BC250_CU_REASON_POWER_GATING && !d.clear_closed);
	/* A stale pending mark next to the record: the mark goes, the record stays. */
	r.pending = 40;
	bc250_cu_decide(&r, &d);
	CHECK(d.clear_pending && !d.clear_closed && d.closed_reason == BC250_CU_REASON_POWER_GATING);

	/* CuMode 40 again (the tester, the control application or install.cmd -Repair): the record goes. */
	r = request(1, 40);
	r.closed_present = 1; r.closed = BC250_CU_REASON_READBACK;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 40);
	CHECK(d.clear_closed && d.closed_reason == 0u && d.mark_pending);
	/* Nothing to delete when there is no record. */
	r.closed_present = 0; r.closed = 0;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 40);
	CHECK(!d.clear_closed && d.closed_reason == 0u);

	/* A CuMode that is neither 24 nor 40 is not 24 either: the record goes with it, as DpmMode does for a
	 * value that is neither the fixed mode nor 1. The setting itself is kept for its owner to fix. */
	r = request(1, 32);
	r.closed_present = 1; r.closed = BC250_CU_REASON_PENDING_UNCONFIRMED;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.mode, 24); CHECK_EQ(d.reason, BC250_CU_REASON_INVALID_SETTING);
	CHECK(d.clear_closed && d.closed_reason == 0u && !d.force_stock);

	/* A 40 request the part cannot take (topology, mask) clears it as well: the stored value says 40. */
	r = request(1, 40);
	r.closed_present = 1; r.closed = BC250_CU_REASON_PENDING_UNCONFIRMED;
	r.disable_present = 1; r.disable = 1u << 20;
	bc250_cu_decide(&r, &d);
	CHECK_EQ(d.reason, BC250_CU_REASON_INVALID_DISABLE);
	CHECK(d.clear_closed && d.closed_reason == 0u);
}

/* The driver reads each field of a decision, so each start writes all of them, and a start at 24 names no mask. */
static void test_decide_writes_all(void)
{
	static const unsigned int modes[] = { 0, 24, 32, 40 };
	unsigned int c, i;

	for (c = 0; c < 4u * 64u; c++) {
		struct bc250_cu_request r = request((c & 4u) != 0, modes[c & 3u]);
		struct bc250_cu_decision zeros, ones;

		r.pending = (c & 8u) ? 40 : 0;
		r.confirmed = (c & 16u) ? 40 : 0;
		r.closed_present = (c & 32u) != 0;
		r.closed = 7;
		r.disable_present = (c & 64u) != 0;
		r.disable = 0x210u;		/* WGP 4 of SA 0 and SA 1 */
		if (c & 128u)
			r.sa_count = 0;
		memset(&zeros, 0, sizeof(zeros));
		memset(&ones, 0xFF, sizeof(ones));
		bc250_cu_decide(&r, &zeros);
		bc250_cu_decide(&r, &ones);
		CHECK(memcmp(&zeros, &ones, sizeof(zeros)) == 0);
		if (zeros.mode == 40) {
			CHECK_EQ(zeros.disable, r.disable_present ? r.disable : 0u);
			CHECK_EQ(zeros.encoded, 40u | zeros.disable << 8);
		} else {
			CHECK(zeros.disable == 0 && zeros.encoded == 0);
		}
		if (!r.closed_present)
			CHECK(zeros.closed_reason == 0 || zeros.force_stock);
	}
	/* Each bit of the mask belongs to one WGP of one SA, and only a WGP that the part has can be named. */
	for (c = 0; c < 6u * 7u; c++) {
		const unsigned int sas = c % 6u, wgps = c / 6u;

		for (i = 0; i < 32u; i++) {
			struct bc250_cu_request r = request(1, 40);
			struct bc250_cu_decision d;

			r.sa_count = sas;
			r.wgps_per_sa = wgps;
			r.disable_present = 1;
			r.disable = 1u << i;
			bc250_cu_decide(&r, &d);
			if (sas < 1u || sas > 4u || wgps < 1u || wgps > 5u)
				CHECK_EQ(d.reason, BC250_CU_REASON_TOPOLOGY);
			else
				CHECK_EQ(d.reason, i / 5u < sas && i % 5u < wgps ? BC250_CU_REASON_NONE :
						   BC250_CU_REASON_INVALID_DISABLE);
		}
	}
}

static void test_targets(void)
{
	unsigned int cc, spi;

	CHECK_EQ(bc250_cu_active_wgps_cc(STOCK_CC, 0, 5), 0x7);
	CHECK_EQ(bc250_cu_active_wgps_cc(FULL_CC, 0, 5), 0x1F);
	CHECK_EQ(bc250_cu_active_wgps_cc(FULL_CC, 1u << 16, 5), 0x1E);	/* USER masks too */
	CHECK_EQ(bc250_cu_active_wgps_spi(STOCK_SPI, 5), 0x7);

	CHECK_EQ(bc250_cu_targets_ex(24, 0, 5, BC250_CU_SPI_ZERO_HI, STOCK_CC, STOCK_SPI, &cc, &spi), BC250_CU_REASON_NONE);
	CHECK_EQ(cc, STOCK_CC); CHECK_EQ(spi, STOCK_SPI);
	/* The reference's pair. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_ZERO_HI, STOCK_CC, STOCK_SPI, &cc, &spi), BC250_CU_REASON_NONE);
	CHECK_EQ(cc, FULL_CC); CHECK_EQ(spi, FULL_SPI);
	/* WGP 4 stays masked: 36 CUs on this SA's share. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0x10, 5, BC250_CU_SPI_ZERO_HI, STOCK_CC, STOCK_SPI, &cc, &spi), BC250_CU_REASON_NONE);
	CHECK_EQ(cc, 0xfff00000u); CHECK_EQ(spi, 0xFu);
	/* Never below stock. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0x1, 5, BC250_CU_SPI_ZERO_HI, STOCK_CC, STOCK_SPI, &cc, &spi), BC250_CU_REASON_INVALID_DISABLE);
	CHECK_EQ(cc, STOCK_CC); CHECK_EQ(spi, STOCK_SPI);
	/* A firmware state nobody measured. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_ZERO_HI, STOCK_CC, 0x3, &cc, &spi), BC250_CU_REASON_STOCK_UNEXPECTED);
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_ZERO_HI, STOCK_CC, 0x27, &cc, &spi), BC250_CU_REASON_STOCK_UNEXPECTED);
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_ZERO_HI, 0xffff0000u, 0x0, &cc, &spi), BC250_CU_REASON_STOCK_UNEXPECTED);
	CHECK_EQ(bc250_cu_targets_ex(33, 0, 5, BC250_CU_SPI_ZERO_HI, STOCK_CC, STOCK_SPI, &cc, &spi), BC250_CU_REASON_INVALID_SETTING);
	/* An SPI policy that this code does not know accepts no state. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_RESET_HI + 1, STOCK_CC, STOCK_SPI, &cc, &spi), BC250_CU_REASON_STOCK_UNEXPECTED);
	/* One WGP is the smallest SA, five the largest. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 0, BC250_CU_SPI_ZERO_HI, STOCK_CC, STOCK_SPI, &cc, &spi), BC250_CU_REASON_TOPOLOGY);
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 1, BC250_CU_SPI_ZERO_HI, 0xfffe0000u, 0x1, &cc, &spi), BC250_CU_REASON_NONE);
	CHECK_EQ(cc, 0xfffe0000u); CHECK_EQ(spi, 0x1u);
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 6, BC250_CU_SPI_ZERO_HI, STOCK_CC, STOCK_SPI, &cc, &spi), BC250_CU_REASON_TOPOLOGY);
}

static void test_info(void)
{
	const unsigned int stock[SA] = { 7, 7, 7, 7 }, full[SA] = { 0x1F, 0x1F, 0x1F, 0x1F };
	const unsigned int mixed[SA] = { 0x1F, 0x0F, 0x1F, 0x1F };
	struct bc250_cu_info info;
	unsigned int i, j;

	/* Stock is byte for byte the measured template (umd_caps_test.c checks the template's side). */
	bc250_cu_info_from_wgps(stock, 2, 2, 10, &info);
	CHECK_EQ(info.active, 24); CHECK_EQ(info.ao_mask, 0x3F3F3F3Fu);
	for (i = 0; i < 4; i++)
		for (j = 0; j < 4; j++) {
			CHECK_EQ(info.bitmap[i][j], i < 2 && j < 2 ? 0x3Fu : 0u);
			CHECK_EQ(info.ao_bitmap[i][j], i < 2 && j < 2 ? 0x3Fu : 0u);
		}
	bc250_cu_info_from_wgps(full, 2, 2, 10, &info);
	CHECK_EQ(info.active, 40); CHECK_EQ(info.ao_mask, 0xFFFFFFFFu);	/* amdgpu's wrap */
	CHECK_EQ(info.bitmap[0][0], 0x3FF); CHECK_EQ(info.bitmap[1][1], 0x3FF); CHECK_EQ(info.ao_bitmap[1][0], 0x3FF);
	bc250_cu_info_from_wgps(mixed, 2, 2, 10, &info);
	CHECK_EQ(info.active, 38); CHECK_EQ(info.bitmap[0][1], 0xFF);

	/* Another WGP in each SA: each SA has its own byte of the mask. Bits past the SA's WGPs count for nothing. */
	{
		const unsigned int one[SA] = { 0x01, 0x02, 0x04, 0xFFE8 };

		bc250_cu_info_from_wgps(one, 2, 2, 8, &info);
		CHECK_EQ(info.active, 8); CHECK_EQ(info.ao_mask, 0xC0300C03u);
		CHECK_EQ(info.bitmap[1][1], 0xC0); CHECK_EQ(info.ao_bitmap[1][1], 0xC0);
	}
	/* More SEs and SAs than the mask has bytes for: they count, and only the first two of each are in the mask. A fifth
	 * one has no place in the result. */
	{
		unsigned int all[9];

		for (i = 0; i < 9; i++)
			all[i] = 0x8;		/* CU 6 and 7, which the first two SAs of an SE do not have here */
		all[0] = all[1] = all[3] = all[4] = 0x1;
		bc250_cu_info_from_wgps(all, 3, 3, 10, &info);
		CHECK_EQ(info.active, 18); CHECK_EQ(info.ao_mask, 0x03030303u);
		CHECK_EQ(info.bitmap[2][2], 0xC0); CHECK_EQ(info.ao_bitmap[0][2], 0xC0);
		bc250_cu_info_from_wgps(all, 5, 1, 10, &info);
		CHECK_EQ(info.active, 8);
		bc250_cu_info_from_wgps(all, 1, 5, 10, &info);
		CHECK_EQ(info.active, 8);
	}
}

static void check_broadcast_left(void)
{
	CHECK_EQ(m.grbm, broadcast_index());
	CHECK_EQ(m.refused, 0);
}

static void test_apply(void)
{
	struct bc250_cu_mode_hw hw;
	unsigned int stock_cc[SA], stock_spi[SA], k;

	for (k = 0; k < SA; k++) { stock_cc[k] = STOCK_CC; stock_spi[k] = STOCK_SPI; }

	/* Cold boot, 24: read only. */
	model_reset(STOCK_CC, STOCK_SPI);
	run(&hw, 24, 0, NULL, NULL);
	CHECK(hw.ran); CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE);
	CHECK_EQ(m.banked_writes, 0); CHECK(!hw.wrote); CHECK(hw.consistent);
	CHECK_EQ(hw.stock_cc[3], STOCK_CC); CHECK_EQ(hw.stock_spi[2], STOCK_SPI);
	CHECK_EQ(hw.active_wgps[0], 0x7);
	check_registers(STOCK_CC, STOCK_SPI);
	check_broadcast_left();

	/* Cold boot, 40. */
	model_reset(STOCK_CC, STOCK_SPI);
	run(&hw, 40, 0, NULL, NULL);
	CHECK_EQ(hw.applied, 40); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE); CHECK(hw.wrote); CHECK(hw.consistent);
	CHECK_EQ(m.banked_writes, 8);
	for (k = 0; k < SA; k++) CHECK_EQ(hw.active_wgps[k], 0x1F);
	check_registers(FULL_CC, FULL_SPI);
	check_broadcast_left();

	/* 40 with one WGP of SA 3 kept masked. */
	model_reset(STOCK_CC, STOCK_SPI);
	run(&hw, 40, 0x10u << 15, NULL, NULL);
	CHECK_EQ(hw.applied, 40); CHECK_EQ(m.cc[3], 0xfff00000u); CHECK_EQ(m.spi[3], 0xF); CHECK_EQ(m.spi[0], FULL_SPI);
	CHECK_EQ(hw.active_wgps[3], 0xF);

	/* 40 with a disable bit on a stock-active WGP: stock, nothing written. */
	model_reset(STOCK_CC, STOCK_SPI);
	run(&hw, 40, 0x1, NULL, NULL);
	CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_INVALID_DISABLE); CHECK_EQ(m.banked_writes, 0);

	/* RLC power gating on at the constants stage with an enable the PSP load does not leave: 40
	 * refused, nothing written, alone and next to the static one. */
	{
		static const unsigned int enables[] = { 0x1, 0x4, 0x10, 0x1 | 0x8, 0x4 | 0x8, 0x10 | 0x8 };
		unsigned int e;

		for (e = 0; e < sizeof(enables) / sizeof(enables[0]); e++) {
			model_reset(STOCK_CC, STOCK_SPI);
			m.pg_cntl = enables[e] | 0x00800000u;
			run(&hw, 40, 0, NULL, NULL);
			CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_POWER_GATING);
			CHECK_EQ(m.banked_writes, 0);
			CHECK_EQ(hw.rlc_pg_cntl, enables[e] | 0x00800000u);
			check_registers(STOCK_CC, STOCK_SPI);
			check_broadcast_left();
		}
	}
	CHECK_EQ(bc250_cu_pg_enables(0xFFFFFFFFu), 0x1Du);

	/* A warm device restart on unit A (KMD 175 and 176, 2026-09-30): only bit 23, set by our own RLC
	 * start (SMU handshake off). Not a PG enable: 40 applies, and after the RLC stage stays. */
	model_reset(STOCK_CC, STOCK_SPI);
	m.pg_cntl = 0x00800000u;
	run(&hw, 40, 0, NULL, NULL);
	CHECK_EQ(hw.applied, 40); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE); CHECK_EQ(hw.rlc_pg_cntl, 0x00800000u);
	CHECK(!hw.after_rlc_ran);
	bc250_cu_mode_after_rlc(g_adev, &hw, select_se_sh);
	CHECK(hw.after_rlc_ran); CHECK_EQ(hw.rlc_pg_cntl_after, 0x00800000u);
	CHECK_EQ(hw.applied, 40); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE); CHECK_EQ(m.banked_writes, 8);
	check_registers(FULL_CC, FULL_SPI);
	check_broadcast_left();

	/* A cold start (E11: the PSP-started RLC leaves 0x8 until the RLC stage writes 0): 40 applies at
	 * the constants stage, and holds because the RLC stage turned PG off. */
	model_reset(STOCK_CC, STOCK_SPI);
	m.pg_cntl = 0x8;
	run(&hw, 40, 0, NULL, NULL);
	CHECK_EQ(hw.applied, 40); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE); CHECK_EQ(hw.rlc_pg_cntl, 0x8);
	check_registers(FULL_CC, FULL_SPI);
	m.pg_cntl = 0x00800000u;
	bc250_cu_mode_after_rlc(g_adev, &hw, select_se_sh);
	CHECK_EQ(hw.applied, 40); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE); CHECK_EQ(hw.rlc_pg_cntl_after, 0x00800000u);
	CHECK_EQ(m.banked_writes, 8);
	check_registers(FULL_CC, FULL_SPI);
	check_broadcast_left();

	/* The same, but an enable is still on after the RLC stage: every SA back to stock, verified,
	 * reason POWER_GATING. Each enable alone. */
	{
		static const unsigned int after[] = { 0x1, 0x4, 0x8, 0x10 };
		unsigned int e;

		for (e = 0; e < sizeof(after) / sizeof(after[0]); e++) {
			model_reset(STOCK_CC, STOCK_SPI);
			m.pg_cntl = 0x8;
			run(&hw, 40, 0, NULL, NULL);
			CHECK_EQ(hw.applied, 40);
			m.pg_cntl = after[e] | 0x00800000u;
			bc250_cu_mode_after_rlc(g_adev, &hw, select_se_sh);
			CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_POWER_GATING);
			CHECK_EQ(hw.rlc_pg_cntl, 0x8); CHECK_EQ(hw.rlc_pg_cntl_after, after[e] | 0x00800000u);
			CHECK_EQ(m.banked_writes, 16); CHECK(hw.consistent);
			for (k = 0; k < SA; k++) CHECK_EQ(hw.active_wgps[k], 0x7);
			check_registers(STOCK_CC, STOCK_SPI);
			check_broadcast_left();
			CHECK(bc250_cu_hardware_fallback(40, hw.applied));
		}
	}

	/* ...and stock does not read back either: unknown, as for a failed readback. */
	model_reset(STOCK_CC, STOCK_SPI);
	m.pg_cntl = 0x8;
	run(&hw, 40, 0, NULL, NULL);
	m.pg_cntl = 0x1;
	m.stuck_spi_sa = 2;
	bc250_cu_mode_after_rlc(g_adev, &hw, select_se_sh);
	CHECK_EQ(hw.applied, 0); CHECK_EQ(hw.reason, BC250_CU_REASON_RESTORE_FAILED); CHECK(!hw.consistent);
	CHECK_EQ(hw.active_wgps[1], 0x1F);
	check_broadcast_left();

	/* After the RLC stage with 24 applied or the stage refused: read only, whatever PG says. */
	model_reset(STOCK_CC, STOCK_SPI);
	m.pg_cntl = 0x8;
	run(&hw, 24, 0, NULL, NULL);
	m.pg_cntl = 0x1D;
	bc250_cu_mode_after_rlc(g_adev, &hw, select_se_sh);
	CHECK(hw.after_rlc_ran); CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE);
	CHECK_EQ(m.banked_writes, 0);
	check_broadcast_left();

	/* Stock the reference never saw: refused, nothing written. */
	model_reset(STOCK_CC, 0x3);
	run(&hw, 40, 0, NULL, NULL);
	CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_STOCK_UNEXPECTED); CHECK_EQ(m.banked_writes, 0);

	/* SA 2's SPI does not take the write: every SA back to stock. */
	model_reset(STOCK_CC, STOCK_SPI);
	m.stuck_spi_sa = 3;
	run(&hw, 40, 0, NULL, NULL);
	CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_READBACK); CHECK(hw.consistent);
	check_registers(STOCK_CC, STOCK_SPI);
	for (k = 0; k < SA; k++) CHECK_EQ(hw.active_wgps[k], 0x7);
	check_broadcast_left();

	/* Writes stop halfway and the restore cannot land either: unknown, and the caps follow what
	 * the registers read (the union of both views, the safe side for scratch). */
	model_reset(STOCK_CC, STOCK_SPI);
	m.drop_after = 3;			/* SA 0 both, SA 1 CC only */
	run(&hw, 40, 0, NULL, NULL);
	CHECK_EQ(hw.applied, 0); CHECK_EQ(hw.reason, BC250_CU_REASON_RESTORE_FAILED); CHECK(!hw.consistent);
	CHECK_EQ(hw.active_wgps[0], 0x1F); CHECK_EQ(hw.active_wgps[1], 0x1F); CHECK_EQ(hw.active_wgps[2], 0x7);
	check_broadcast_left();

	/* Warm restart of the same boot, 40 left in the registers, 24 asked, the record at hand. */
	model_reset(FULL_CC, FULL_SPI);
	run(&hw, 24, 0, stock_cc, stock_spi);
	CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE); CHECK(hw.wrote);
	CHECK_EQ(hw.entry_cc[0], FULL_CC);
	check_registers(STOCK_CC, STOCK_SPI);
	for (k = 0; k < SA; k++) CHECK_EQ(hw.active_wgps[k], 0x7);

	/* The same without the record: 40 is taken for stock, and the caps still say 40 because that
	 * is what the SPI dispatches to. Wrong count of the harvest, right size of scratch. */
	model_reset(FULL_CC, FULL_SPI);
	run(&hw, 24, 0, NULL, NULL);
	CHECK_EQ(hw.applied, 24); CHECK_EQ(m.banked_writes, 0);
	for (k = 0; k < SA; k++) CHECK_EQ(hw.active_wgps[k], 0x1F);

	/* Warm restart, 40 again, already in place: nothing to write. */
	model_reset(FULL_CC, FULL_SPI);
	run(&hw, 40, 0, stock_cc, stock_spi);
	CHECK_EQ(hw.applied, 40); CHECK_EQ(m.banked_writes, 0); CHECK(!hw.wrote);

	/* A retained-power resume after a power loss: registers back at stock, mode 40 re-applied. */
	model_reset(STOCK_CC, STOCK_SPI);
	run(&hw, 40, 0, stock_cc, stock_spi);
	CHECK_EQ(hw.applied, 40); check_registers(FULL_CC, FULL_SPI);

	/* Outside the topology: nothing touched at all. */
	model_reset(STOCK_CC, STOCK_SPI);
	memset(&hw, 0, sizeof(hw));
	hw.mode = 40;
	hw.max_cu_per_sh = 12;
	bc250_cu_mode_apply(g_adev, &hw, select_se_sh);
	CHECK(!hw.ran); CHECK_EQ(hw.reason, BC250_CU_REASON_TOPOLOGY); CHECK_EQ(m.banked_writes, 0);
}

/* What the last start left in the record never becomes a part of this start's report. */
static void test_apply_record(void)
{
	static const unsigned int bad[][3] = {	/* SEs, SAs per SE, CUs per SA */
		{ 0, 2, 10 }, { 2, 0, 10 }, { 3, 2, 10 }, { 2, 2, 0 }, { 2, 2, 1 }, { 2, 2, 9 }, { 2, 2, 12 },
	};
	struct bc250_cu_mode_hw hw;
	unsigned int stock_cc[SA], stock_spi[SA], c, k;

	for (c = 0; c < sizeof(bad) / sizeof(bad[0]); c++) {
		model_reset(STOCK_CC, STOCK_SPI);
		m.pg_cntl = 0x123;
		m.grbm = 0x5A5A;
		memset(&hw, 0, sizeof(hw));
		hw.mode = 40;
		hw.max_cu_per_sh = bad[c][2];
		hw.ran = 1; hw.wrote = 1; hw.applied = 40; hw.consistent = 1; hw.after_rlc_ran = 1; hw.rlc_pg_cntl_after = 8;
		g_adev->gfx.config.max_shader_engines = bad[c][0];
		g_adev->gfx.config.max_sh_per_se = bad[c][1];
		bc250_cu_mode_apply(g_adev, &hw, select_se_sh);
		CHECK_EQ(hw.reason, BC250_CU_REASON_TOPOLOGY);
		CHECK(!hw.ran && !hw.wrote && !hw.applied && !hw.consistent && !hw.after_rlc_ran && !hw.rlc_pg_cntl_after);
		CHECK(hw.rlc_pg_cntl == 0 && m.grbm == 0x5A5A && m.banked_writes == 0);	/* no register was touched */
	}
	g_adev->gfx.config.max_shader_engines = 2;
	g_adev->gfx.config.max_sh_per_se = 2;

	/* No record or no bank select: no access. */
	model_reset(STOCK_CC, STOCK_SPI);
	m.grbm = 0x5A5A;
	memset(&hw, 0, sizeof(hw));
	hw.mode = 40; hw.max_cu_per_sh = 10;
	bc250_cu_mode_apply(g_adev, NULL, select_se_sh);
	bc250_cu_mode_apply(g_adev, &hw, NULL);
	bc250_cu_mode_after_rlc(g_adev, NULL, select_se_sh);
	bc250_cu_mode_after_rlc(g_adev, &hw, NULL);
	CHECK(!hw.ran && !hw.after_rlc_ran && m.grbm == 0x5A5A);

	model_reset(STOCK_CC, STOCK_SPI);
	m.aon = 0x55;
	run(&hw, 24, 0, NULL, NULL);
	CHECK_EQ(hw.rlc_aon_wgp_mask, 0x55u);

	/* SA 1's CC does not take the write, its SPI does. The way back must then look at the SPI too. */
	model_reset(STOCK_CC, STOCK_SPI);
	m.stuck_cc_sa = 2;
	run(&hw, 40, 0, NULL, NULL);
	CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_READBACK); CHECK(hw.consistent);
	check_registers(STOCK_CC, STOCK_SPI);

	/* 24 over the 40 of the last start, and one SA does not take it: unknown, not 24. */
	for (k = 0; k < SA; k++) { stock_cc[k] = STOCK_CC; stock_spi[k] = STOCK_SPI; }
	model_reset(FULL_CC, FULL_SPI);
	m.stuck_spi_sa = 4;
	run(&hw, 24, 0, stock_cc, stock_spi);
	CHECK_EQ(hw.applied, 0); CHECK_EQ(hw.reason, BC250_CU_REASON_RESTORE_FAILED); CHECK(!hw.consistent);
	check_broadcast_left();
}

static void test_targets_spi_zero_hi_strict(void)
{
	unsigned int cc = 0, spi = 0;

	/* BC-250 stock (0x0007) succeeds under ZERO_HI -> 0xFFE00000 / 0x001F. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_ZERO_HI, 0xFFF80000u, 0x0007u, &cc, &spi),
		 BC250_CU_REASON_NONE);
	CHECK_EQ(cc, 0xFFE00000u); CHECK_EQ(spi, 0x001Fu);

	/* Oberon reset-high upper bits MUST fail under ZERO_HI and return unmodified stock. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_ZERO_HI, 0xFFF80000u, 0xFFE7u, &cc, &spi),
		 BC250_CU_REASON_STOCK_UNEXPECTED);
	CHECK_EQ(cc, 0xFFF80000u); CHECK_EQ(spi, 0xFFE7u);
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_ZERO_HI, 0xFFF00000u, 0xFFEFu, &cc, &spi),
		 BC250_CU_REASON_STOCK_UNEXPECTED);
	CHECK_EQ(cc, 0xFFF00000u); CHECK_EQ(spi, 0xFFEFu);
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_ZERO_HI, 0xFFE00000u, 0xFFFFu, &cc, &spi),
		 BC250_CU_REASON_STOCK_UNEXPECTED);
	CHECK_EQ(cc, 0xFFE00000u); CHECK_EQ(spi, 0xFFFFu);

	/* The same refusal with WGP 4 inactive. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_ZERO_HI, 0xFFF00000u, 0xFFEFu, &cc, &spi),
		 BC250_CU_REASON_STOCK_UNEXPECTED);
	CHECK_EQ(cc, 0xFFF00000u); CHECK_EQ(spi, 0xFFEFu);
}

static void test_targets_spi_reset_hi_oberon(void)
{
	unsigned int cc = 0, spi = 0;

	/* Harvested Oberon SA (4 active WGPs 0x0F, stock_spi 0xFFEF) -> 0xFFE00000 / 0xFFFF. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_RESET_HI, 0xFFF00000u, 0xFFEFu, &cc, &spi),
		 BC250_CU_REASON_NONE);
	CHECK_EQ(cc, 0xFFE00000u); CHECK_EQ(spi, 0xFFFFu);

	/* Already-full Oberon SA (5 active WGPs 0x1F, stock_spi 0xFFFF) -> no-op target. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_RESET_HI, 0xFFE00000u, 0xFFFFu, &cc, &spi),
		 BC250_CU_REASON_NONE);
	CHECK_EQ(cc, 0xFFE00000u); CHECK_EQ(spi, 0xFFFFu);

	/* Zero-high stock is also accepted under RESET_HI and preserves zero upper bits. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_RESET_HI, 0xFFF00000u, 0x000Fu, &cc, &spi),
		 BC250_CU_REASON_NONE);
	CHECK_EQ(cc, 0xFFE00000u); CHECK_EQ(spi, 0x001Fu);

	/* Partial / corrupt upper bits MUST fail even under RESET_HI. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_RESET_HI, 0xFFF00000u, 0x002Fu, &cc, &spi),
		 BC250_CU_REASON_STOCK_UNEXPECTED);
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_RESET_HI, 0xFFF00000u, 0xFFCFu, &cc, &spi),
		 BC250_CU_REASON_STOCK_UNEXPECTED);
	CHECK_EQ(bc250_cu_targets_ex(40, 0, 5, BC250_CU_SPI_RESET_HI, 0xFFF00000u, 0x7FEFu, &cc, &spi),
		 BC250_CU_REASON_STOCK_UNEXPECTED);

	/* Disabling a stock-active WGP fails; disabling the harvested WGP succeeds. */
	CHECK_EQ(bc250_cu_targets_ex(40, 0x01u, 5, BC250_CU_SPI_RESET_HI, 0xFFF00000u, 0xFFEFu, &cc, &spi),
		 BC250_CU_REASON_INVALID_DISABLE);
	CHECK_EQ(bc250_cu_targets_ex(40, 0x10u, 5, BC250_CU_SPI_RESET_HI, 0xFFF00000u, 0xFFEFu, &cc, &spi),
		 BC250_CU_REASON_NONE);
	CHECK_EQ(cc, 0xFFF00000u); CHECK_EQ(spi, 0xFFEFu);
}

static void test_apply_oberon_36_to_40_and_restore(void)
{
	const unsigned int oberon_cc[SA] = { 0xFFE00000u, 0xFFE00000u, 0xFFF00000u, 0xFFF00000u };
	const unsigned int oberon_spi[SA] = { 0xFFFFu, 0xFFFFu, 0xFFEFu, 0xFFEFu };
	struct bc250_cu_mode_hw hw;
	struct bc250_cu_info info;
	unsigned int k;

	/* Cold unlock: 36 -> 40, writing only SA2 and SA3 (4 banked writes total). */
	model_reset(0, 0);
	for (k = 0; k < SA; k++) { m.cc[k] = oberon_cc[k]; m.spi[k] = oberon_spi[k]; }
	memset(&hw, 0, sizeof(hw));
	hw.mode = 40;
	hw.spi_policy = BC250_CU_SPI_RESET_HI;
	hw.max_cu_per_sh = 10;
	bc250_cu_mode_apply(g_adev, &hw, select_se_sh);
	CHECK_EQ(hw.applied, 40); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE);
	CHECK(hw.consistent); CHECK(hw.wrote); CHECK_EQ(m.banked_writes, 4);
	check_registers(0xFFE00000u, 0xFFFFu);
	bc250_cu_info_from_wgps(hw.active_wgps, hw.se_count, hw.sh_per_se, hw.max_cu_per_sh, &info);
	CHECK_EQ(info.active, 40);
	check_broadcast_left();

	/* Power gating stays on after the RLC stage: back to stock, and only SA2 and SA3 are written, because SA0 and SA1
	 * are at stock already. */
	m.banked_writes = 0;
	m.pg_cntl = 0x1;
	bc250_cu_mode_after_rlc(g_adev, &hw, select_se_sh);
	CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_POWER_GATING); CHECK_EQ(m.banked_writes, 4);
	for (k = 0; k < SA; k++) { CHECK_EQ(m.cc[k], oberon_cc[k]); CHECK_EQ(m.spi[k], oberon_spi[k]); }
	for (k = 0; k < SA; k++) { m.cc[k] = 0xFFE00000u; m.spi[k] = 0xFFFFu; }
	m.pg_cntl = 0;

	/* Warm restart back to stock (mode 24, have_stock = 1): restores exact 0xFFEF on SA2/SA3, leaves SA0/SA1 at 0xFFFF -> 36 CUs. */
	m.banked_writes = 0;
	memset(&hw, 0, sizeof(hw));
	hw.mode = 24;
	hw.spi_policy = BC250_CU_SPI_RESET_HI;
	hw.max_cu_per_sh = 10;
	hw.have_stock = 1;
	for (k = 0; k < SA; k++) { hw.stock_cc[k] = oberon_cc[k]; hw.stock_spi[k] = oberon_spi[k]; }
	bc250_cu_mode_apply(g_adev, &hw, select_se_sh);
	CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE);
	CHECK(hw.consistent); CHECK(hw.wrote); CHECK_EQ(m.banked_writes, 4);
	for (k = 0; k < SA; k++) { CHECK_EQ(m.cc[k], oberon_cc[k]); CHECK_EQ(m.spi[k], oberon_spi[k]); }
	bc250_cu_info_from_wgps(hw.active_wgps, hw.se_count, hw.sh_per_se, hw.max_cu_per_sh, &info);
	CHECK_EQ(info.active, 36);
	check_broadcast_left();

	/* Stuck SPI readback failure on SA3 restores SA2 back to 0xFFF00000 / 0xFFEF -> applied 24, READBACK. */
	model_reset(0, 0);
	for (k = 0; k < SA; k++) { m.cc[k] = oberon_cc[k]; m.spi[k] = oberon_spi[k]; }
	m.stuck_spi_sa = 4; /* SA3 */
	memset(&hw, 0, sizeof(hw));
	hw.mode = 40;
	hw.spi_policy = BC250_CU_SPI_RESET_HI;
	hw.max_cu_per_sh = 10;
	bc250_cu_mode_apply(g_adev, &hw, select_se_sh);
	CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_READBACK); CHECK(hw.consistent);
	for (k = 0; k < SA; k++) { CHECK_EQ(m.cc[k], oberon_cc[k]); CHECK_EQ(m.spi[k], oberon_spi[k]); }
	bc250_cu_info_from_wgps(hw.active_wgps, hw.se_count, hw.sh_per_se, hw.max_cu_per_sh, &info);
	CHECK_EQ(info.active, 36);
	check_broadcast_left();

	/* Firmware/BIOS already unlocked >24 CUs on BC-250 (SPI_ZERO_HI): stock mode (CuMode 24) writes nothing
	 * and publishes the full hardware-active CU count (32, 36, or 40 CUs) into cu_bitmap without clamping to 24. */
	{
		static const unsigned int bios_cases[3][5] = {
			/* { cc_inactive_mask_per_sa, spi_wgp_mask, expected_active_cus, expected_cu_bitmap, expected_wrote_full } */
			{ 0xFFF00000u, 0x0Fu, 32u, 0x0FFu, 1u }, /* 4 WGPs / SA = 32 CUs */
			{ 0xFFF00000u, 0x0Fu, 36u, 0x0FFu, 1u }, /* asymmetric SA0-1=5 WGPs, SA2-3=4 WGPs = 36 CUs */
			{ 0xFFE00000u, 0x1Fu, 40u, 0x3FFu, 0u }, /* all 5 WGPs / SA = 40 CUs pre-unlocked in BIOS */
		};
		unsigned int ci;
		for (ci = 0; ci < 3u; ci++) {
			model_reset(0, 0);
			for (k = 0; k < SA; k++) {
				if (ci == 1u && k < 2u) {
					m.cc[k] = 0xFFE00000u; m.spi[k] = 0x1Fu;
				} else {
					m.cc[k] = bios_cases[ci][0]; m.spi[k] = bios_cases[ci][1];
				}
			}
			memset(&hw, 0, sizeof(hw));
			hw.mode = 24;
			hw.spi_policy = BC250_CU_SPI_ZERO_HI;
			hw.max_cu_per_sh = 10;
			bc250_cu_mode_apply(g_adev, &hw, select_se_sh);
			CHECK_EQ(hw.applied, 24); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE);
			CHECK(hw.consistent); CHECK(!hw.wrote); CHECK_EQ(m.banked_writes, 0);
			bc250_cu_info_from_wgps(hw.active_wgps, hw.se_count, hw.sh_per_se, hw.max_cu_per_sh, &info);
			CHECK_EQ(info.active, bios_cases[ci][2]);
			CHECK_EQ(info.bitmap[0][0], ci == 0u ? 0xFFu : 0x3FFu);
			CHECK_EQ(info.bitmap[1][1], bios_cases[ci][3]);
			check_broadcast_left();

			/* Requesting mode 40 on a BIOS pre-unlocked board either unlocks remaining WGPs or performs 0 writes if already 40. */
			m.banked_writes = 0;
			memset(&hw, 0, sizeof(hw));
			hw.mode = 40;
			hw.spi_policy = BC250_CU_SPI_ZERO_HI;
			hw.max_cu_per_sh = 10;
			bc250_cu_mode_apply(g_adev, &hw, select_se_sh);
			CHECK_EQ(hw.applied, 40); CHECK_EQ(hw.reason, BC250_CU_REASON_NONE);
			CHECK(hw.consistent); CHECK_EQ(hw.wrote ? 1u : 0u, bios_cases[ci][4]);
			bc250_cu_info_from_wgps(hw.active_wgps, hw.se_count, hw.sh_per_se, hw.max_cu_per_sh, &info);
			CHECK_EQ(info.active, 40);
			CHECK_EQ(info.bitmap[0][0], 0x3FFu);
			CHECK_EQ(info.bitmap[1][1], 0x3FFu);
			check_broadcast_left();
		}
	}
}

int main(void)
{
	g_adev = (struct amdgpu_device *)calloc(1, sizeof(*g_adev));
	if (!g_adev)
		return 2;
	amdgpu_early_init_rlc_reg_funcs(g_adev);
	cyan_skillfish_reg_base_init(g_adev);
	g_adev->gfx.config.max_shader_engines = 2;
	g_adev->gfx.config.max_sh_per_se = 2;
	{
		struct amdgpu_device *adev = g_adev;

		g_idx_grbm = SOC15_REG_OFFSET(GC, 0, mmGRBM_GFX_INDEX);
		g_idx_cc = SOC15_REG_OFFSET(GC, 0, mmCC_GC_SHADER_ARRAY_CONFIG);
		g_idx_user = SOC15_REG_OFFSET(GC, 0, mmGC_USER_SHADER_ARRAY_CONFIG);
		g_idx_spi = SOC15_REG_OFFSET(GC, 0, mmSPI_PG_ENABLE_STATIC_WGP_MASK);
		g_idx_pg = SOC15_REG_OFFSET(GC, 0, mmRLC_PG_CNTL);
		g_idx_aon = SOC15_REG_OFFSET(GC, 0, mmRLC_PG_ALWAYS_ON_WGP_MASK);
	}
	/* The byte offsets regcalc gives (tools/regcalc, and the allow table's own comments). */
	CHECK_EQ(g_idx_cc * 4u, 0x089BC);
	CHECK_EQ(g_idx_spi * 4u, 0x0935C);
	CHECK_EQ(g_idx_aon * 4u, 0x3B14C);
	CHECK_EQ(g_idx_grbm * 4u, 0x30800);
	CHECK(allowed(g_idx_grbm) && allowed(g_idx_cc) && allowed(g_idx_user) && allowed(g_idx_spi) &&
	      allowed(g_idx_pg) && allowed(g_idx_aon));

	test_decide();
	test_decide_writes_all();
	test_confirmed_survives_headless_starts();
	test_targets();
	test_targets_spi_zero_hi_strict();
	test_targets_spi_reset_hi_oberon();
	test_info();
	test_apply();
	test_apply_record();
	test_apply_oberon_36_to_40_and_restore();
	free(g_adev);
	if (g_failures == 0) {
		printf("cu_mode_test: all %d checks passed\n", g_checks);
		return 0;
	}
	fprintf(stderr, "cu_mode_test: %d of %d checks failed\n", g_failures, g_checks);
	return 1;
}
