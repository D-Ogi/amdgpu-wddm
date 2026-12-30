/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The SMU metrics table policy (driver/shim/bc250_smu_metrics.c, KMD 0.7.215), driven on the host.
 *
 * What this test is for: the driver asks the SMU to write one table into one page, then believes a few numbers in
 * it. So the things that must not drift are the offsets of those numbers, the three messages and the one argument
 * each may carry, the page the driver may name, the decode's refusals, and the reader's rules: one read per
 * period, a refusal ends the reads for the boot, an owner that is offline costs nothing, three bad tables in a
 * row end the reads for the start, and a reading older than three periods is no reading. Two layouts: the stock
 * six-core table and the eight-core one of the patched community SMU firmware, told apart by the poisoned tail of
 * the copy and latched after three good tables in a row.
 *
 *   pwsh driver\shim\test\run_smu_metrics.ps1
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "bc250_smu_metrics.h"
#include "bc250_board_envelope.h"

static int checks, failures;

/* The driver always knows the active core count, so it decodes with bc250_smu_metrics_parse_ex. The cases below
 * read a table on its own, where an unknown count (0, fail-closed on stock core temperatures) is what they mean. */
static enum bc250_smu_metrics_parse bc250_smu_metrics_parse(const unsigned char *raw, unsigned int length,
							    unsigned int layout, struct bc250_smu_metrics *out)
{
	return bc250_smu_metrics_parse_ex(raw, length, layout, 0u, out);
}

#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

#define STOCK BC250_SMU_METRICS_LAYOUT_STOCK
#define EIGHT BC250_SMU_METRICS_LAYOUT_8CORE
#define COPY BC250_SMU_METRICS_COPY_BYTES

/* ---- the layout ---------------------------------------------------------------------------------------- */

/* SmuMetricsTable_t and SmuMetrics_t of Linux v6.18 swsmu/inc/pmfw_if/smu11_driver_if_cyan_skillfish.h
 * (MP1_DRIVER_IF_VERSION 0x8), written out here field by field in our own names, with the C compiler's natural
 * alignment, which is how amdgpu compiles its copy. The driver's offsets are plain numbers; this declaration is the
 * independent computation they are checked against. */
struct half {
	unsigned short core_mhz[6];
	unsigned int core_mw[6];
	unsigned short core_cc[6];
	unsigned short l3_mhz[2];
	unsigned short l3_cc[2];
	unsigned short c0_residency[6];
	unsigned short gfx_mhz;
	unsigned short gfx_cc;
	unsigned short soc_mhz, vclk_mhz, dclk_mhz, mem_mhz;
	unsigned int mv[2];         /* [0] VDDCR_VDD, [1] VDDCR_GFX */
	unsigned int ma[2];
	unsigned int mw[2];
	unsigned int socket_mw;
	unsigned short soc_cc;
	unsigned short edge_cc;
	unsigned short throttler;
	unsigned short spare;
};
struct table {
	struct half current, average;
	unsigned int start, stop, accnt;
};

/* Compile-time: a member of negative size stops the build, so a drifted offset never reaches a test run. */
#define SAME(name, cond) char name[(cond) ? 1 : -1]
struct layout_checks {
	SAME(half_size, sizeof(struct half) == BC250_SMU_METRICS_HALF);
	SAME(table_size, sizeof(struct table) == BC250_SMU_METRICS_BYTES);
	SAME(core_clk, offsetof(struct half, core_mhz) == BC250_SMU_METRICS_OFF_CORE_CLK);
	SAME(core_power, offsetof(struct half, core_mw) == BC250_SMU_METRICS_OFF_CORE_POWER);
	SAME(core_temp, offsetof(struct half, core_cc) == BC250_SMU_METRICS_OFF_CORE_TEMP);
	SAME(l3_clk, offsetof(struct half, l3_mhz) == BC250_SMU_METRICS_OFF_L3_CLK);
	SAME(l3_temp, offsetof(struct half, l3_cc) == BC250_SMU_METRICS_OFF_L3_TEMP);
	SAME(c0, offsetof(struct half, c0_residency) == BC250_SMU_METRICS_OFF_C0);
	SAME(gfxclk, offsetof(struct half, gfx_mhz) == BC250_SMU_METRICS_OFF_GFXCLK);
	SAME(gfx_temp, offsetof(struct half, gfx_cc) == BC250_SMU_METRICS_OFF_GFX_TEMP);
	SAME(socclk, offsetof(struct half, soc_mhz) == BC250_SMU_METRICS_OFF_SOCCLK);
	SAME(vclk, offsetof(struct half, vclk_mhz) == BC250_SMU_METRICS_OFF_VCLK);
	SAME(dclk, offsetof(struct half, dclk_mhz) == BC250_SMU_METRICS_OFF_DCLK);
	SAME(memclk, offsetof(struct half, mem_mhz) == BC250_SMU_METRICS_OFF_MEMCLK);
	SAME(voltage, offsetof(struct half, mv) == BC250_SMU_METRICS_OFF_VOLTAGE);
	SAME(current, offsetof(struct half, ma) == BC250_SMU_METRICS_OFF_CURRENT);
	SAME(power, offsetof(struct half, mw) == BC250_SMU_METRICS_OFF_POWER);
	SAME(socket, offsetof(struct half, socket_mw) == BC250_SMU_METRICS_OFF_SOCKET);
	SAME(soc_temp, offsetof(struct half, soc_cc) == BC250_SMU_METRICS_OFF_SOC_TEMP);
	SAME(edge_temp, offsetof(struct half, edge_cc) == BC250_SMU_METRICS_OFF_EDGE_TEMP);
	SAME(throttler, offsetof(struct half, throttler) == BC250_SMU_METRICS_OFF_THROTTLER);
	SAME(spare, offsetof(struct half, spare) == BC250_SMU_METRICS_OFF_SPARE);
	SAME(core_overflow, offsetof(struct half, c0_residency) + 6 * sizeof(unsigned short) == BC250_SMU_METRICS_OFF_GFXCLK);
	SAME(average, offsetof(struct table, average) == BC250_SMU_METRICS_HALF);
	SAME(accnt, offsetof(struct table, accnt) == BC250_SMU_METRICS_OFF_ACCNT);
	SAME(fits, BC250_SMU_METRICS_BYTES % 4u == 0 && BC250_SMU_METRICS_BYTES <= BC250_SMU_METRICS_PAGE);
	/* The numbers of smu_v11_8_ppsmc.h and of TABLE_SMU_METRICS. */
	SAME(addr, BC250_SMU_METRICS_MSG_ADDR_HIGH == 0x4u && BC250_SMU_METRICS_MSG_ADDR_LOW == 0x5u);
	SAME(transfer, BC250_SMU_METRICS_MSG_TRANSFER == 0x6u && BC250_SMU_METRICS_TABLE_ID == 6u);
};

/* The eight-core table of the patched community SMU firmware (bc250_smu_metrics.h), written out field by field in
 * our own names from the offsets of the facts study: every per-core array widened to 8 entries in place. */
struct half8 {
	unsigned short core_mhz[8];
	unsigned int core_mw[8];
	unsigned short core_cc[8];
	unsigned short l3_mhz[2];
	unsigned short l3_cc[2];
	unsigned short c0_residency[8];
	unsigned short gfx_mhz;
	unsigned short gfx_cc;
	unsigned short soc_mhz, vclk_mhz, dclk_mhz, mem_mhz;
	unsigned int mv[2];
	unsigned int ma[2];
	unsigned int mw[2];
	unsigned int socket_mw;
	unsigned short soc_cc;
	unsigned short edge_cc;
	unsigned short throttler;
	unsigned short spare;
};
struct table8 {
	struct half8 current, average;
	unsigned int start, stop, accnt;
};

struct layout8_checks {
	/* The study's numbers, as numbers. */
	SAME(study, offsetof(struct half8, core_mw) == 0x10 && offsetof(struct half8, core_cc) == 0x30 &&
	     offsetof(struct half8, l3_mhz) == 0x40 && offsetof(struct half8, l3_cc) == 0x44 &&
	     offsetof(struct half8, c0_residency) == 0x48 && offsetof(struct half8, gfx_mhz) == 0x58 &&
	     offsetof(struct half8, gfx_cc) == 0x5A && offsetof(struct half8, soc_mhz) == 0x5C &&
	     offsetof(struct half8, vclk_mhz) == 0x5E && offsetof(struct half8, dclk_mhz) == 0x60 &&
	     offsetof(struct half8, mem_mhz) == 0x62 && offsetof(struct half8, mv) == 0x64 &&
	     offsetof(struct half8, ma) == 0x6C && offsetof(struct half8, mw) == 0x74 &&
	     offsetof(struct half8, socket_mw) == 0x7C && offsetof(struct half8, soc_cc) == 0x80 &&
	     offsetof(struct half8, edge_cc) == 0x82 && offsetof(struct half8, throttler) == 0x84 &&
	     offsetof(struct half8, spare) == 0x86 && sizeof(struct half8) == 136 && sizeof(struct table8) == 0x11C);
	/* The driver's constants against the declaration. */
	SAME(half8_size, sizeof(struct half8) == BC250_SMU_METRICS_8C_HALF);
	SAME(table8_size, sizeof(struct table8) == BC250_SMU_METRICS_8C_BYTES);
	SAME(core_clk8, offsetof(struct half8, core_mhz) == BC250_SMU_METRICS_8C_OFF_CORE_CLK);
	SAME(core_power8, offsetof(struct half8, core_mw) == BC250_SMU_METRICS_8C_OFF_CORE_POWER);
	SAME(core_temp8, offsetof(struct half8, core_cc) == BC250_SMU_METRICS_8C_OFF_CORE_TEMP);
	SAME(l3_clk8, offsetof(struct half8, l3_mhz) == BC250_SMU_METRICS_8C_OFF_L3_CLK);
	SAME(l3_temp8, offsetof(struct half8, l3_cc) == BC250_SMU_METRICS_8C_OFF_L3_TEMP);
	SAME(c0_8, offsetof(struct half8, c0_residency) == BC250_SMU_METRICS_8C_OFF_C0);
	SAME(gfxclk8, offsetof(struct half8, gfx_mhz) == BC250_SMU_METRICS_8C_OFF_GFXCLK);
	SAME(gfx_temp8, offsetof(struct half8, gfx_cc) == BC250_SMU_METRICS_8C_OFF_GFX_TEMP);
	SAME(socclk8, offsetof(struct half8, soc_mhz) == BC250_SMU_METRICS_8C_OFF_SOCCLK);
	SAME(vclk8, offsetof(struct half8, vclk_mhz) == BC250_SMU_METRICS_8C_OFF_VCLK);
	SAME(dclk8, offsetof(struct half8, dclk_mhz) == BC250_SMU_METRICS_8C_OFF_DCLK);
	SAME(memclk8, offsetof(struct half8, mem_mhz) == BC250_SMU_METRICS_8C_OFF_MEMCLK);
	SAME(voltage8, offsetof(struct half8, mv) == BC250_SMU_METRICS_8C_OFF_VOLTAGE);
	SAME(current8, offsetof(struct half8, ma) == BC250_SMU_METRICS_8C_OFF_CURRENT);
	SAME(power8, offsetof(struct half8, mw) == BC250_SMU_METRICS_8C_OFF_POWER);
	SAME(socket8, offsetof(struct half8, socket_mw) == BC250_SMU_METRICS_8C_OFF_SOCKET);
	SAME(soc_temp8, offsetof(struct half8, soc_cc) == BC250_SMU_METRICS_8C_OFF_SOC_TEMP);
	SAME(edge_temp8, offsetof(struct half8, edge_cc) == BC250_SMU_METRICS_8C_OFF_EDGE_TEMP);
	SAME(throttler8, offsetof(struct half8, throttler) == BC250_SMU_METRICS_8C_OFF_THROTTLER);
	SAME(spare8, offsetof(struct half8, spare) == BC250_SMU_METRICS_8C_OFF_SPARE);
	SAME(core_overflow8, offsetof(struct half8, c0_residency) + 8 * sizeof(unsigned short) ==
	     BC250_SMU_METRICS_8C_OFF_GFXCLK);
	SAME(accnt8, offsetof(struct table8, accnt) == BC250_SMU_METRICS_8C_OFF_ACCNT);
	/* The window the miniport poisons and copies: the larger table, whole dwords, inside the page. */
	SAME(copy, BC250_SMU_METRICS_COPY_BYTES == sizeof(struct table8) && BC250_SMU_METRICS_COPY_BYTES % 4u == 0 &&
	     BC250_SMU_METRICS_COPY_BYTES > BC250_SMU_METRICS_BYTES && BC250_SMU_METRICS_COPY_BYTES <= BC250_SMU_METRICS_PAGE);
	SAME(latch, BC250_SMU_METRICS_LATCH_TABLES == 3u);
	SAME(layouts, STOCK == 1 && EIGHT == 2 && BC250_SMU_METRICS_LAYOUT_AUTO == 0);
};

/* The copy the miniport hands the reader: the firmware's table and, after it, the poison it did not overwrite. */
static void stock_copy(unsigned char *raw, const struct table *t)
{
	memset(raw, BC250_SMU_METRICS_POISON, COPY);
	memcpy(raw, t, sizeof(*t));
}

static void eight_copy(unsigned char *raw, const struct table8 *t)
{
	memcpy(raw, t, sizeof(*t));
}

static void layout(void)
{
	struct table t;
	unsigned char raw[sizeof(t)];
	struct bc250_smu_metrics m;

	/* The same at run time, through the decode: each field written in the firmware's structure comes out as the
	 * driver's field of the same meaning. */
	memset(&t, 0, sizeof(t));
	t.current.gfx_mhz = 1111; t.current.gfx_cc = 2222; t.current.mv[0] = 333; t.current.mv[1] = 444;
	t.current.mw[0] = 5555; t.current.mw[1] = 6666; t.current.socket_mw = 77777; t.current.soc_cc = 3333;
	t.current.throttler = 0x0102; t.average.socket_mw = 88888;
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.gfx_mhz == 1111 && m.gfx_cc == 2222 && m.soc_mv == 333 && m.gfx_mv == 444);
	CHECK(m.soc_mw == 5555 && m.gfx_mw == 6666 && m.socket_mw == 77777 && m.soc_cc == 3333);
	CHECK(m.throttler == 0x0102 && m.socket_avg_mw == 88888);
}

/* A table as the firmware writes it, in its own struct: 78 W on the package, 48 W on the GPU rail. */
static void good_table(struct table *t)
{
	memset(t, 0, sizeof(*t));
	t->current.gfx_mhz = 1500;
	t->current.gfx_cc = 6200;
	t->current.mv[0] = 900;
	t->current.mv[1] = 919;
	t->current.mw[0] = 21000;
	t->current.mw[1] = 48000;
	t->current.socket_mw = 78000;
	t->current.soc_cc = 6050;
	t->current.edge_cc = 6100;
	t->current.throttler = 0x0004;
	t->average = t->current;
	t->average.socket_mw = 77400;
	t->accnt = 12345;
}

/* An eight-core table: other GPU numbers than good_table, and live CPU fields in front of them, so a decode at the
 * stock offsets reads CPU data (offset 68 is L3Temperature[0], 55 C) and cannot pass for the right answer. */
static void good_table8(struct table8 *t)
{
	unsigned int i;
	memset(t, 0, sizeof(*t));
	for (i = 0; i < 8; i++) {
		t->current.core_mhz[i] = 3500;
		t->current.core_mw[i] = 4000 + i;
		t->current.core_cc[i] = 5800;
		t->current.c0_residency[i] = 40;
	}
	t->current.l3_mhz[0] = t->current.l3_mhz[1] = 3400;
	t->current.l3_cc[0] = t->current.l3_cc[1] = 5500;
	t->current.gfx_mhz = 1750;
	t->current.gfx_cc = 6400;
	t->current.soc_mhz = 1000;
	t->current.mem_mhz = 1750;
	t->current.mv[0] = 1100;
	t->current.mv[1] = 950;
	t->current.ma[0] = 20000;
	t->current.ma[1] = 60000;
	t->current.mw[0] = 33000;
	t->current.mw[1] = 61000;
	t->current.socket_mw = 112000;
	t->current.soc_cc = 6600;
	t->current.edge_cc = 6300;
	t->current.throttler = 0x0010;
	t->average = t->current;
	t->average.socket_mw = 109500;
	t->start = 1000;
	t->stop = 2000;
	t->accnt = 777;
}

/* ---- the message list and the page --------------------------------------------------------------------- */

static void messages(void)
{
	const unsigned long long mc = 0xF5FFFEC000ull;      /* unit A: VRAM end - 0x14000 (MC base 0xF400000000, 8 GB) */
	unsigned int m;

	CHECK(bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_ADDR_HIGH, 0xF5u, mc));
	CHECK(bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_ADDR_LOW, 0xFFFEC000u, mc));
	CHECK(bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_TRANSFER, BC250_SMU_METRICS_TABLE_ID, mc));
	/* Any other argument: the firmware is never told an address that is not the page's, nor another table. */
	CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_ADDR_HIGH, 0u, mc));
	CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_ADDR_HIGH, 0xF4u, mc));
	CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_ADDR_LOW, 0u, mc));
	CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_ADDR_LOW, 0xFFFED000u, mc));
	CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_TRANSFER, 0u, mc));
	CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_TRANSFER, 6u | (1u << 16), mc));
	CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_TRANSFER, 4u, mc));
	/* No address, or one that is not page-aligned: nothing at all. */
	CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_TRANSFER, BC250_SMU_METRICS_TABLE_ID, 0));
	CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_ADDR_HIGH, 0xF5u, mc + 8u));
	/* One low bit is enough, also when the argument names the same wrong address. */
	for (m = 0; m < 12u; m++) {
		const unsigned long long off = mc | (1ull << m);

		CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_ADDR_LOW, (unsigned int)off, off));
		CHECK(!bc250_smu_metrics_message_allowed(BC250_SMU_METRICS_MSG_TRANSFER, BC250_SMU_METRICS_TABLE_ID, off));
	}
	/* Every other message of queue 0, TransferTableDram2Smu (0x7) first: the only writer of SMU tables. */
	for (m = 0; m < 0x100u; m++)
		if (m < 0x4u || m > 0x6u)
			CHECK(!bc250_smu_metrics_message_allowed(m, 0u, mc) && !bc250_smu_metrics_message_allowed(m, 6u, mc));
}

static void page(void)
{
	const unsigned long long base = 0xF400000000ull, len = 0x200000000ull, end = base + len;
	unsigned int bit;

	CHECK(bc250_smu_metrics_table_allowed(end - 0x14000u, base, len));
	CHECK(bc250_smu_metrics_table_allowed(end - 0x200000u, base, len));            /* the lowest page of the window */
	CHECK(bc250_smu_metrics_table_allowed(end - BC250_SMU_METRICS_PAGE, base, len)); /* the highest */
	CHECK(!bc250_smu_metrics_table_allowed(end - 0x201000u, base, len));           /* under the window: Windows' */
	CHECK(!bc250_smu_metrics_table_allowed(end, base, len));                       /* past the carve-out */
	CHECK(!bc250_smu_metrics_table_allowed(end - 0x14000u + 0x800u, base, len));   /* not page-aligned */
	CHECK(!bc250_smu_metrics_table_allowed(0, base, len));
	CHECK(!bc250_smu_metrics_table_allowed(0, 0, 0x200000u));                      /* 0 is no page, also inside a window */
	CHECK(!bc250_smu_metrics_table_allowed(0x14000u, 0, 0x100000u));               /* a carve-out under 2 MB */
	CHECK(!bc250_smu_metrics_table_allowed(0xFFFFFFFFFFFFF000ull, 0xFFFFFFFFFFF00000ull, 0x200000u)); /* wraps */
	CHECK(!bc250_smu_metrics_table_allowed(0x300000u, 0xFFFFFFFFFFC00000ull, 0x800000u)); /* wraps, end at 4 MB */
	CHECK(bc250_smu_metrics_table_allowed(base, base, 0x200000u));                 /* a carve-out of exactly 2 MB */
	CHECK(!bc250_smu_metrics_table_allowed(base - 0x1000u, base, 0x1FF000u));      /* one page less: under its base */
	for (bit = 0; bit < 12u; bit++)
		CHECK(!bc250_smu_metrics_table_allowed((end - 0x14000u) | (1ull << bit), base, len));
}

/* ---- the decode ---------------------------------------------------------------------------------------- */

static void decode(void)
{
	struct table t;
	struct bc250_smu_metrics m;
	unsigned char raw[BC250_SMU_METRICS_BYTES];

	good_table(&t);
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.socket_mw == 78000 && m.socket_avg_mw == 77400);
	CHECK(m.gfx_mw == 48000 && m.soc_mw == 21000 && m.gfx_mv == 919 && m.soc_mv == 900);
	CHECK(m.gfx_mhz == 1500 && m.gfx_cc == 6200 && m.soc_cc == 6050 && m.throttler == 0x0004);

	/* Short: refused, and the output is zeroed rather than left with the caller's garbage. */
	memset(&m, 0x5A, sizeof(m));
	CHECK(bc250_smu_metrics_parse(raw, BC250_SMU_METRICS_BYTES - 4u, STOCK, &m) == BC250_SMU_METRICS_PARSE_SHORT);
	CHECK(m.socket_mw == 0 && m.gfx_mhz == 0);
	CHECK(bc250_smu_metrics_parse(NULL, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_SHORT);

	/* A page the firmware did not write: every byte still the poison. */
	memset(raw, BC250_SMU_METRICS_POISON, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_UNWRITTEN && m.socket_mw == 0);
	/* One field left unwritten is enough to refuse the table. */
	good_table(&t);
	t.average.socket_mw = 0xFFFFFFFFu;
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_UNWRITTEN);
	good_table(&t);
	t.current.soc_cc = 0xFFFFu;
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_UNWRITTEN);

	/* Out of range: 300 W + 1 mW, GPU 100 mV over the bound, 151 C. The bounds themselves pass. */
	good_table(&t);
	t.current.socket_mw = BC250_SMU_METRICS_MAX_MW + 1u;
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_RANGE);
	good_table(&t);
	t.current.mv[1] = BC250_SMU_METRICS_MAX_GFX_MV + 100u;
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_RANGE);
	good_table(&t);
	t.current.gfx_cc = (unsigned short)(BC250_SMU_METRICS_MAX_CC + 100u);
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_RANGE);
	good_table(&t);
	t.current.socket_mw = BC250_SMU_METRICS_MAX_MW;
	t.current.mv[1] = BC250_SMU_METRICS_MAX_GFX_MV;
	t.current.gfx_cc = (unsigned short)BC250_SMU_METRICS_MAX_CC;
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	/* 0 mW, current or average, is a table caught mid-write (Linux stress 2026-10-07): a skipped sample. */
	good_table(&t);
	t.current.socket_mw = 0;
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_ZERO_POWER);
	good_table(&t);
	t.average.socket_mw = 0;
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_ZERO_POWER);
	good_table(&t);
	t.current.socket_mw = 1u;
	memcpy(raw, &t, sizeof(raw));
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK && m.socket_mw == 1u);
}

/* Every published numeric field, the overflow signature, and diagnostic-only spare bytes. */
static void plausibility(void)
{
	struct table t;
	struct bc250_smu_metrics m;
	unsigned char raw[sizeof(t)];
	unsigned int i, half, core;
	const unsigned int offsets[] = {104, 220, 96, 100, 80, 84, 68, 70, 108, 112};
	const unsigned int widths[] = {4, 4, 4, 4, 4, 4, 2, 2, 2, 2};
	const unsigned int maxima[] = {300000, 300000, 300000, 300000, 1600, BC250_SMU_METRICS_MAX_GFX_MV,
				       BC250_SMU_METRICS_MAX_GFX_MHZ, 15000, 15000, 65534};
	for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
		unsigned int j, v;
		good_table(&t);
		memcpy(raw, &t, sizeof(raw));
		v = maxima[i];
		for (j = 0; j < widths[i]; j++) raw[offsets[i] + j] = (unsigned char)(v >> (8 * j));
		CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
		v++;
		for (j = 0; j < widths[i]; j++) raw[offsets[i] + j] = (unsigned char)(v >> (8 * j));
		CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) != BC250_SMU_METRICS_PARSE_OK);
		CHECK(m.socket_mw == 0 && m.gfx_mhz == 0 && m.throttler == 0);
		memset(raw + offsets[i], 0xFF, widths[i]);
		CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_UNWRITTEN);
	}
	good_table(&t);
	t.current.gfx_mhz = 500;
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	t.current.gfx_mhz = 499;
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_CLOCK);
	/* The opt-in overclock tiers: the table at the tier ceiling, and 5% above it, still parse. Under a tier the
	 * reader must not stop, or the fan curve loses its input. One MHz over the margin is refused. */
	{
		struct oc_bounds {
			SAME(clock_margin, BC250_SMU_METRICS_MAX_GFX_MHZ ==
			     BC250_CLOCK_OC_CEILING_MHZ + BC250_CLOCK_OC_CEILING_MHZ / 20u);
			SAME(volt_margin, BC250_SMU_METRICS_MAX_GFX_MV == BC250_CLOCK_OC_CEILING_MV + 100u);
			SAME(tiers_in_ceiling, BC250_OC_AIR_GPU_MAX_MHZ <= BC250_CLOCK_OC_CEILING_MHZ &&
			     BC250_OC_AIO_GPU_MAX_MHZ <= BC250_CLOCK_OC_CEILING_MHZ);
		};
	}
	t.current.gfx_mhz = (unsigned short)BC250_OC_AIO_GPU_MAX_MHZ;
	t.current.mv[1] = (unsigned short)BC250_OC_AIO_GPU_MAX_MV;
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK &&
	      m.gfx_mhz == BC250_OC_AIO_GPU_MAX_MHZ);
	t.current.gfx_mhz = (unsigned short)BC250_SMU_METRICS_MAX_GFX_MHZ;
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	t.current.gfx_mhz = (unsigned short)(BC250_SMU_METRICS_MAX_GFX_MHZ + 1u);
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_CLOCK);
	good_table(&t);
	t.current.gfx_mhz = 0; /* gated clock alone is not a corrupted table */
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	t.current.gfx_cc = 8900; /* hot telemetry must not disappear at the thermal stop threshold */
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);

	/* BD-368: the table that unit A wrote with eight cores and the stock SMU firmware (2026-11-12, the 61 words
	 * of evidence/windows/2026-11-12-core-unlock). The clock field holds C0Residency[6] (37); the temperature
	 * next to it and every field after it are real. The table is read, without a clock. */
	{
		static const unsigned int captured[61] = {
			0x05780578, 0x05780578, 0x05780578, 0x05780578, 0x00000125, 0x00000197, 0x00000066, 0x00000068,
			0x00000068, 0x00000068, 0x000000E3, 0x162B16C1, 0x05780578, 0x165D16DA, 0x004D002B, 0x00240045,
			0x00240024, 0x181F0025, 0x000004E6, 0x01C20457, 0x00000326, 0x00000338, 0x0000108B, 0x0000522F,
			0x00000D56, 0x000043CD, 0x0000B675, 0x1644168F, 0x00000000, 0x05780578, 0x05780578, 0x05780578,
			0x0035C480, 0x00000004, 0x00000004, 0x00000004, 0x00000004, 0x00000004, 0x0007615F, 0x00122CEF,
			0x15F91676, 0x0C820C7A, 0x163116BF, 0x00020004, 0x00020002, 0x00020002, 0x0AD30002, 0x000004E6,
			0x01C20457, 0x00000326, 0x00000332, 0x000004D9, 0x00004FA7, 0x00000470, 0x00004113, 0x0000AB2C,
			0x15F8166C, 0x00000000, 0x1C6FD2FC, 0x1DEFF7A2, 0x000003EF};
		unsigned char cap[BC250_SMU_METRICS_COPY_BYTES];
		memset(cap, BC250_SMU_METRICS_POISON, sizeof(cap));
		for (i = 0; i < 61u; i++) {
			unsigned int j;
			for (j = 0; j < 4u; j++) cap[4u * i + j] = (unsigned char)(captured[i] >> (8u * j));
		}
		CHECK(bc250_smu_metrics_detect(cap, sizeof(cap)) == STOCK);
		CHECK(bc250_smu_metrics_parse(cap, sizeof(cap), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
		CHECK(m.clock_lost == 1 && m.gfx_mhz == 0 && m.gfx_cc == 6175 && m.soc_cc == 5775);
		CHECK(m.socket_mw == 46709 && m.socket_avg_mw == 43820 && m.gfx_mw == 17357 && m.soc_mw == 3414);
		CHECK(m.soc_mv == 806 && m.gfx_mv == 824 && m.throttler == 0);
	}
	/* The rule's edges on the stock layout: 1..100 with a real temperature is a lost clock, 101..499 is a refusal,
	 * and a table of the eight-core layout never takes the rule. */
	good_table(&t);
	t.current.gfx_mhz = 100;
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK &&
	      m.clock_lost == 1 && m.gfx_mhz == 0 && m.socket_mw != 0);
	t.current.gfx_mhz = 101;
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_CLOCK);
	good_table(&t);
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK &&
	      m.clock_lost == 0);
	{
		struct table8 t8;
		good_table8(&t8);
		t8.current.gfx_mhz = 37;
		CHECK(bc250_smu_metrics_parse((const unsigned char *)&t8, sizeof(t8), BC250_SMU_METRICS_LAYOUT_8CORE,
					      &m) == BC250_SMU_METRICS_PARSE_CLOCK);
	}

	good_table(&t);
	memcpy(raw, &t, sizeof(raw));
	/* Synthetic stock-6 layout with stores for cores 6 and 7 at EACH per-core array base. Byte writes avoid
	 * undefined C array overruns in the test. This models the report, not a captured field-board table. */
	for (half = 0; half < 2; half++) {
		unsigned int base = half * (unsigned int)sizeof(struct half);
		for (core = 6; core < 8; core++) {
			const unsigned int bases[] = {0, 12, 36, 56};
			const unsigned int strides[] = {2, 4, 2, 2};
			const unsigned int values[] = {3500, 5000, 6500, 100};
			for (i = 0; i < 4; i++) {
				unsigned int j, off = base + bases[i] + core * strides[i];
				for (j = 0; j < strides[i]; j++) raw[off + j] = (unsigned char)(values[i] >> (8 * j));
			}
		}
	}
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_CORE_OVERFLOW);
	CHECK(m.socket_mw == 0 && m.gfx_mhz == 0);
	for (i = 0; i < 4; i++) {
		unsigned int off = 114 + (i / 2) * 116 + i % 2;
		raw[off] = 0x67;
		CHECK(bc250_smu_metrics_marker(raw, sizeof(raw), STOCK) == (1u << (i + 1)) - 1u);
		CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_CORE_OVERFLOW);
	}
	/* A marker does not require refusing an otherwise valid stock table or trusting another table. */
	good_table(&t);
	t.current.spare = 0x67;
	CHECK(bc250_smu_metrics_marker((const unsigned char *)&t, sizeof(t), STOCK) == 1);
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(bc250_smu_metrics_marker(NULL, sizeof(t), STOCK) == 0);
	CHECK(bc250_smu_metrics_marker((const unsigned char *)&t, 231, STOCK) == 0);
	t.current.spare = 0x42; /* unknown patch: no magic-based allow/deny decision */
	CHECK(bc250_smu_metrics_parse((const unsigned char *)&t, sizeof(t), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
}

/* ---- the eight-core layout ----------------------------------------------------------------------------- */

static void eight_core(void)
{
	struct table8 t;
	struct table s;
	struct bc250_smu_metrics m;
	unsigned char raw[COPY];
	unsigned int i, half, core;
	const unsigned int offsets[] = {
		BC250_SMU_METRICS_8C_OFF_SOCKET, BC250_SMU_METRICS_8C_HALF + BC250_SMU_METRICS_8C_OFF_SOCKET,
		BC250_SMU_METRICS_8C_OFF_POWER, BC250_SMU_METRICS_8C_OFF_POWER + 4u,
		BC250_SMU_METRICS_8C_OFF_VOLTAGE, BC250_SMU_METRICS_8C_OFF_VOLTAGE + 4u,
		BC250_SMU_METRICS_8C_OFF_GFXCLK, BC250_SMU_METRICS_8C_OFF_GFX_TEMP,
		BC250_SMU_METRICS_8C_OFF_SOC_TEMP, BC250_SMU_METRICS_8C_OFF_THROTTLER };
	const unsigned int widths[] = {4, 4, 4, 4, 4, 4, 2, 2, 2, 2};
	const unsigned int maxima[] = {300000, 300000, 300000, 300000, 1600, BC250_SMU_METRICS_MAX_GFX_MV,
				       BC250_SMU_METRICS_MAX_GFX_MHZ, 15000, 15000, 65534};

	/* Each published field, one at a time, written through the declaration and read back by the decode. */
	good_table8(&t);
	eight_copy(raw, &t);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.gfx_mhz == 1750 && m.gfx_cc == 6400 && m.soc_mv == 1100 && m.gfx_mv == 950);
	CHECK(m.soc_mw == 33000 && m.gfx_mw == 61000 && m.socket_mw == 112000 && m.socket_avg_mw == 109500);
	CHECK(m.soc_cc == 6600 && m.throttler == 0x0010);
	{
		struct field { unsigned int at, width, value; unsigned int (*get)(const struct bc250_smu_metrics *); };
		unsigned int k;
		good_table8(&t);
		t.current.gfx_mhz = 1234; t.current.gfx_cc = 4321; t.current.mv[0] = 1001; t.current.mv[1] = 902;
		t.current.mw[0] = 11111; t.current.mw[1] = 22222; t.current.socket_mw = 99999; t.average.socket_mw = 88888;
		t.current.soc_cc = 5151; t.current.throttler = 0xBEEF;
		eight_copy(raw, &t);
		CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_OK);
		CHECK(m.gfx_mhz == 1234 && m.gfx_cc == 4321 && m.soc_mv == 1001 && m.gfx_mv == 902);
		CHECK(m.soc_mw == 11111 && m.gfx_mw == 22222 && m.socket_mw == 99999 && m.socket_avg_mw == 88888);
		CHECK(m.soc_cc == 5151 && m.throttler == 0xBEEF);
		/* A change in an unpublished byte (Spare, Average except Average.CurrentSocketPower, SampleStartTime,
		 * SampleStopTime) changes nothing the parser publishes. */
		for (k = 0; k < sizeof(raw); k++) {
			struct bc250_smu_metrics n;
			int published = (k < BC250_SMU_METRICS_8C_OFF_SPARE) ||
				(k >= BC250_SMU_METRICS_8C_HALF + BC250_SMU_METRICS_8C_OFF_SOCKET &&
				 k < BC250_SMU_METRICS_8C_HALF + BC250_SMU_METRICS_8C_OFF_SOCKET + 4u) ||
				(k >= BC250_SMU_METRICS_8C_OFF_ACCNT && k < BC250_SMU_METRICS_8C_OFF_ACCNT + 4u);
			if (published)
				continue;
			eight_copy(raw, &t);
			raw[k] ^= 0x5Au;
			if (bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &n) != BC250_SMU_METRICS_PARSE_OK ||
			    memcmp(&n, &m, sizeof(n)) != 0) {
				CHECK(!"an unpublished byte changed a published value");
				printf("  byte %u\n", k);
			}
		}
		checks++;
	}

	/* The bounds of every published field at its eight-core offset: the maximum passes, one more is refused, and
	 * the complete poison word is unwritten. */
	for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
		unsigned int j, v;
		good_table8(&t);
		eight_copy(raw, &t);
		v = maxima[i];
		for (j = 0; j < widths[i]; j++) raw[offsets[i] + j] = (unsigned char)(v >> (8 * j));
		CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_OK);
		v++;
		for (j = 0; j < widths[i]; j++) raw[offsets[i] + j] = (unsigned char)(v >> (8 * j));
		CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) != BC250_SMU_METRICS_PARSE_OK);
		CHECK(m.socket_mw == 0 && m.gfx_mhz == 0 && m.throttler == 0);
		memset(raw + offsets[i], 0xFF, widths[i]);
		CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_UNWRITTEN);
	}
	/* Zero socket power in either half is the same skip as in the stock layout. */
	good_table8(&t);
	t.average.socket_mw = 0;
	eight_copy(raw, &t);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_ZERO_POWER);

	/* Short for the eight-core table, though long enough for the stock one. */
	good_table8(&t);
	eight_copy(raw, &t);
	CHECK(bc250_smu_metrics_parse(raw, BC250_SMU_METRICS_BYTES, EIGHT, &m) == BC250_SMU_METRICS_PARSE_SHORT);
	CHECK(bc250_smu_metrics_parse(raw, COPY - 4u, EIGHT, &m) == BC250_SMU_METRICS_PARSE_SHORT);
	CHECK(bc250_smu_metrics_parse(NULL, COPY, EIGHT, &m) == BC250_SMU_METRICS_PARSE_SHORT);
	/* No layout, or an unknown one: refused before any byte is read. */
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), BC250_SMU_METRICS_LAYOUT_AUTO, &m) == BC250_SMU_METRICS_PARSE_LAYOUT);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), 3u, &m) == BC250_SMU_METRICS_PARSE_LAYOUT && m.socket_mw == 0);

	/* The wrong decode of each table is refused, not read as plausible numbers. The stock decode of an
	 * eight-core table reads L3Temperature[0] (5500) as the GPU clock. The eight-core decode of a stock copy
	 * reads the average socket power from the poisoned tail. */
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_CLOCK);
	good_table(&s);
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_UNWRITTEN);

	/* Spare and its marker at the eight-core offsets. */
	good_table8(&t);
	t.current.spare = 0x67;
	t.average.spare = 0x6700;
	eight_copy(raw, &t);
	CHECK(bc250_smu_metrics_marker(raw, sizeof(raw), EIGHT) == 0x9u);
	CHECK(bc250_smu_metrics_marker(raw, sizeof(raw), STOCK) == 0);
	CHECK(bc250_smu_metrics_marker(raw, BC250_SMU_METRICS_BYTES, EIGHT) == 0);
	CHECK(bc250_smu_metrics_marker(raw, sizeof(raw), BC250_SMU_METRICS_LAYOUT_AUTO) == 0);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_OK);

	/* BD-148 under the eight-core layout. The same mechanism one array wider: stores for cores 8 and 9 past each
	 * eight-entry array put two percentages into GfxclkFrequency and GfxTemperature. Refused with reason 5. */
	good_table8(&t);
	eight_copy(raw, &t);
	for (half = 0; half < 2; half++) {
		unsigned int base = half * BC250_SMU_METRICS_8C_HALF;
		for (core = 8; core < 10; core++) {
			const unsigned int bases[] = {0x00, 0x10, 0x30, 0x48};
			const unsigned int strides[] = {2, 4, 2, 2};
			const unsigned int values[] = {3500, 5000, 6500, 100};
			for (i = 0; i < 4; i++) {
				unsigned int j, off = base + bases[i] + core * strides[i];
				for (j = 0; j < strides[i]; j++) raw[off + j] = (unsigned char)(values[i] >> (8 * j));
			}
		}
	}
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_CORE_OVERFLOW);
	CHECK(m.socket_mw == 0 && m.gfx_mhz == 0);
	/* A gated GPU clock alone, with a real temperature, is still a table. */
	good_table8(&t);
	t.current.gfx_mhz = 0;
	eight_copy(raw, &t);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_OK);
}

/* The layout one copy shows: the stock tail untouched, or any one byte of it changed. */
static void detect(void)
{
	struct table s;
	struct table8 t;
	unsigned char raw[COPY];
	unsigned int i;

	good_table(&s);
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_detect(raw, sizeof(raw)) == STOCK);
	/* The poison in the stock table itself changes nothing: only the tail is read. */
	memset(raw, BC250_SMU_METRICS_POISON, BC250_SMU_METRICS_BYTES);
	CHECK(bc250_smu_metrics_detect(raw, sizeof(raw)) == STOCK);
	for (i = BC250_SMU_METRICS_BYTES; i < COPY; i++) {
		stock_copy(raw, &s);
		raw[i] = 0xFE;
		if (bc250_smu_metrics_detect(raw, sizeof(raw)) != EIGHT) {
			CHECK(!"a changed tail byte was not detected");
			printf("  byte %u\n", i);
		}
	}
	checks++;
	good_table8(&t);
	eight_copy(raw, &t);
	CHECK(bc250_smu_metrics_detect(raw, sizeof(raw)) == EIGHT);
	/* No tail to read: unknown, whatever the bytes say. */
	CHECK(bc250_smu_metrics_detect(raw, COPY - 4u) == BC250_SMU_METRICS_LAYOUT_AUTO);
	CHECK(bc250_smu_metrics_detect(raw, BC250_SMU_METRICS_BYTES) == BC250_SMU_METRICS_LAYOUT_AUTO);
	CHECK(bc250_smu_metrics_detect(NULL, sizeof(raw)) == BC250_SMU_METRICS_LAYOUT_AUTO);
}

/* The latch: three good tables of one layout in a row, nothing published before it, never a second latch. */
static void latch(void)
{
	struct bc250_smu_metrics_reader r;
	struct table s;
	struct table8 t;
	unsigned char stock[COPY], eight[COPY], bad[COPY], zero[COPY], changed[COPY], overflow[COPY];
	struct bc250_smu_metrics m;
	unsigned long long now = 1000;
	unsigned int i;

	good_table(&s);
	stock_copy(stock, &s);
	good_table8(&t);
	eight_copy(eight, &t);
	memset(bad, BC250_SMU_METRICS_POISON, sizeof(bad));
	s.average.socket_mw = 0;
	stock_copy(zero, &s);
	good_table(&s);
	stock_copy(changed, &s);
	changed[COPY - 1u] = 0x00;              /* the stock table with one tail byte written */

	/* Unit A: the stock firmware. Two good tables are counted and not published; the third latches and is read. */
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, BC250_SMU_METRICS_LAYOUT_AUTO);
	CHECK(r.layout == BC250_SMU_METRICS_LAYOUT_AUTO && !r.layout_forced);
	for (i = 1; i <= 2; i++) {
		CHECK(bc250_smu_metrics_record(&r, now, 0, stock, sizeof(stock)) == 0);
		CHECK(r.state == BC250_SMU_METRICS_STATE_WAITING && r.layout_run == i && r.layout_candidate == STOCK);
		CHECK(!r.has_last && r.reads == 0 && r.failures == 0 && r.last_parse == BC250_SMU_METRICS_PARSE_OK);
		CHECK(!bc250_smu_metrics_fresh(&r, now) && r.layout == BC250_SMU_METRICS_LAYOUT_AUTO);
		now += BC250_SMU_METRICS_PERIOD_MS;
	}
	CHECK(bc250_smu_metrics_record(&r, now, 0, stock, sizeof(stock)) == 0);
	CHECK(r.state == BC250_SMU_METRICS_STATE_OK && r.layout == STOCK && r.reads == 1 && r.last_ok_ms == now);
	CHECK(r.last.socket_mw == 78000 && r.last.gfx_mhz == 1500 && r.last_tail == STOCK);
	CHECK(r.clock_lost_tables == 0);
	/* BD-368: a stock table whose clock field holds a residency is read and counted. */
	{
		unsigned char lost[sizeof(stock)];
		struct bc250_smu_metrics_reader q = r;
		unsigned long long t2 = now;
		memcpy(lost, stock, sizeof(lost));
		lost[BC250_SMU_METRICS_OFF_GFXCLK] = 37; lost[BC250_SMU_METRICS_OFF_GFXCLK + 1u] = 0;
		t2 += BC250_SMU_METRICS_PERIOD_MS;
		CHECK(bc250_smu_metrics_record(&q, t2, 0, lost, sizeof(lost)) == 0);
		CHECK(q.state == BC250_SMU_METRICS_STATE_OK && q.reads == 2 && q.clock_lost_tables == 1);
		CHECK(q.last.clock_lost == 1 && q.last.gfx_mhz == 0 && q.last.socket_mw == 78000);
		t2 += BC250_SMU_METRICS_PERIOD_MS;
		CHECK(bc250_smu_metrics_record(&q, t2, 0, stock, sizeof(stock)) == 0);
		CHECK(q.reads == 3 && q.clock_lost_tables == 1 && q.last.gfx_mhz == 1500);
	}

	/* A tail written while the stock layout is latched: refused with reason 7, the last table kept, never a
	 * second latch. A good stock table in between ends the run of bad ones; three in a row stop the reader. */
	now += BC250_SMU_METRICS_PERIOD_MS;
	CHECK(bc250_smu_metrics_record(&r, now, 0, changed, sizeof(changed)) == 0);
	CHECK(r.last_parse == BC250_SMU_METRICS_PARSE_LAYOUT && r.last_reject == BC250_SMU_METRICS_PARSE_LAYOUT);
	CHECK(r.layout == STOCK && r.last_tail == EIGHT && r.bad_in_row == 1 && r.reads == 1 && r.last.socket_mw == 78000);
	now += BC250_SMU_METRICS_PERIOD_MS;
	CHECK(bc250_smu_metrics_record(&r, now, 0, stock, sizeof(stock)) == 0);
	CHECK(r.bad_in_row == 0 && r.reads == 2 && r.last_parse == BC250_SMU_METRICS_PARSE_OK);
	for (i = 0; i < 3; i++) {
		now += BC250_SMU_METRICS_PERIOD_MS;
		CHECK(bc250_smu_metrics_record(&r, now, 0, i == 1 ? eight : changed, COPY) == 0);
		CHECK(r.last_parse == BC250_SMU_METRICS_PARSE_LAYOUT && r.layout == STOCK);
	}
	CHECK(r.state == BC250_SMU_METRICS_STATE_BAD_TABLE && r.reads == 2 && r.last.socket_mw == 78000);

	/* The 8-core firmware: the tail is written, three tables latch the eight-core decode and the third is read
	 * with its offsets. A stock-looking copy after that is refused the same way. */
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, BC250_SMU_METRICS_LAYOUT_AUTO);
	for (i = 0; i < 3; i++) {
		CHECK(bc250_smu_metrics_record(&r, now, 0, eight, sizeof(eight)) == 0);
		now += BC250_SMU_METRICS_PERIOD_MS;
	}
	CHECK(r.state == BC250_SMU_METRICS_STATE_OK && r.layout == EIGHT && r.reads == 1);
	CHECK(r.last.gfx_mhz == 1750 && r.last.gfx_cc == 6400 && r.last.socket_mw == 112000 && r.last.socket_avg_mw == 109500);
	CHECK(r.last.gfx_mv == 950 && r.last.soc_mv == 1100 && r.last.gfx_mw == 61000 && r.last.soc_mw == 33000);
	CHECK(r.last.soc_cc == 6600 && r.last.throttler == 0x0010);
	CHECK(bc250_smu_metrics_record(&r, now, 0, stock, sizeof(stock)) == 0);
	CHECK(r.last_parse == BC250_SMU_METRICS_PARSE_LAYOUT && r.layout == EIGHT && r.last_tail == STOCK && r.bad_in_row == 1);

	/* The run: a table of the other layout starts it again at 1, and any refused table ends it, a zero-power one
	 * included (which still does not count toward the bad-table limit). */
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, BC250_SMU_METRICS_LAYOUT_AUTO);
	CHECK(bc250_smu_metrics_record(&r, now, 0, stock, COPY) == 0 && r.layout_run == 1);
	CHECK(bc250_smu_metrics_record(&r, now, 0, stock, COPY) == 0 && r.layout_run == 2);
	CHECK(bc250_smu_metrics_record(&r, now, 0, eight, COPY) == 0 && r.layout_run == 1 && r.layout_candidate == EIGHT);
	CHECK(bc250_smu_metrics_record(&r, now, 0, eight, COPY) == 0 && r.layout_run == 2);
	CHECK(bc250_smu_metrics_record(&r, now, 0, zero, COPY) == 0 && r.layout_run == 0 && r.bad_in_row == 0);
	CHECK(r.last_parse == BC250_SMU_METRICS_PARSE_ZERO_POWER && r.failures == 1);
	CHECK(bc250_smu_metrics_record(&r, now, 0, eight, COPY) == 0 && r.layout_run == 1);
	CHECK(bc250_smu_metrics_record(&r, now, 0, bad, COPY) == 0 && r.layout_run == 0 && r.bad_in_row == 1);
	CHECK(bc250_smu_metrics_record(&r, now, 0, eight, COPY) == 0 && r.layout_run == 1 && r.bad_in_row == 0);
	CHECK(bc250_smu_metrics_record(&r, now, 0, eight, COPY) == 0 && r.layout_run == 2);
	CHECK(r.state == BC250_SMU_METRICS_STATE_WAITING && !r.has_last && r.layout == BC250_SMU_METRICS_LAYOUT_AUTO);
	CHECK(bc250_smu_metrics_record(&r, now, 0, eight, COPY) == 0);
	CHECK(r.state == BC250_SMU_METRICS_STATE_OK && r.layout == EIGHT && r.reads == 1);
	/* A short copy has no tail: refused as short before or after the latch, and never counted toward a run. */
	CHECK(bc250_smu_metrics_record(&r, now, 0, eight, BC250_SMU_METRICS_BYTES) == 0);
	CHECK(r.last_parse == BC250_SMU_METRICS_PARSE_SHORT && r.last_tail == BC250_SMU_METRICS_LAYOUT_AUTO);
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, BC250_SMU_METRICS_LAYOUT_AUTO);
	CHECK(bc250_smu_metrics_record(&r, now, 0, stock, COPY - 4u) == 0);
	CHECK(r.last_parse == BC250_SMU_METRICS_PARSE_SHORT && r.layout_run == 0 && r.bad_in_row == 1);

	/* BD-148 under the stock layout: an unlocked board with the stock SMU firmware writes 244 bytes, so the tail
	 * stays poisoned, the layout detected is stock, and the overwrite pattern is refused with reason 5 at every
	 * table. The reader never latches and stops after three. The eight-core layout never rescues such a copy. */
	good_table(&s);
	stock_copy(overflow, &s);
	for (i = 0; i < 2; i++) {
		unsigned int core;
		for (core = 6; core < 8; core++) {
			const unsigned int bases[] = {0, 12, 36, 56};
			const unsigned int strides[] = {2, 4, 2, 2};
			const unsigned int values[] = {3500, 5000, 6500, 100};
			unsigned int a;
			for (a = 0; a < 4; a++) {
				unsigned int j, off = i * BC250_SMU_METRICS_HALF + bases[a] + core * strides[a];
				for (j = 0; j < strides[a]; j++) overflow[off + j] = (unsigned char)(values[a] >> (8 * j));
			}
		}
	}
	CHECK(bc250_smu_metrics_detect(overflow, COPY) == STOCK);
	CHECK(bc250_smu_metrics_parse(overflow, COPY, STOCK, &m) == BC250_SMU_METRICS_PARSE_CORE_OVERFLOW);
	CHECK(bc250_smu_metrics_parse(overflow, COPY, EIGHT, &m) == BC250_SMU_METRICS_PARSE_UNWRITTEN);
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, BC250_SMU_METRICS_LAYOUT_AUTO);
	for (i = 0; i < 3; i++) {
		CHECK(bc250_smu_metrics_record(&r, now, 0, overflow, COPY) == 0);
		CHECK(r.last_parse == BC250_SMU_METRICS_PARSE_CORE_OVERFLOW && r.layout_run == 0);
		now += BC250_SMU_METRICS_PERIOD_MS;
	}
	CHECK(r.state == BC250_SMU_METRICS_STATE_BAD_TABLE && r.layout == BC250_SMU_METRICS_LAYOUT_AUTO && !r.has_last);
	/* The same copy with the eight-core layout forced: refused too (the average lies in the poisoned tail). */
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, EIGHT);
	for (i = 0; i < 3; i++)
		CHECK(bc250_smu_metrics_record(&r, now, 0, overflow, COPY) == 0 &&
		      r.last_parse == BC250_SMU_METRICS_PARSE_UNWRITTEN);
	CHECK(r.state == BC250_SMU_METRICS_STATE_BAD_TABLE && !r.has_last);

	/* SmuMetricsLayout. 1 or 2 latch at once, without the tail check: the first good table is read. */
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, STOCK);
	CHECK(r.layout == STOCK && r.layout_forced);
	CHECK(bc250_smu_metrics_record(&r, now, 0, stock, COPY) == 0 && r.state == BC250_SMU_METRICS_STATE_OK && r.reads == 1);
	CHECK(bc250_smu_metrics_record(&r, now, 0, changed, COPY) == 0 && r.last_parse == BC250_SMU_METRICS_PARSE_OK);
	CHECK(r.last_tail == EIGHT && r.reads == 2);
	/* Stock forced on the eight-core firmware: the decode reads CPU data and is refused. */
	CHECK(bc250_smu_metrics_record(&r, now, 0, eight, COPY) == 0 && r.last_parse == BC250_SMU_METRICS_PARSE_CLOCK);
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, EIGHT);
	CHECK(bc250_smu_metrics_record(&r, now, 0, eight, COPY) == 0 && r.reads == 1 && r.last.socket_mw == 112000);
	CHECK(bc250_smu_metrics_record(&r, now, 0, stock, COPY) == 0 && r.last_parse == BC250_SMU_METRICS_PARSE_UNWRITTEN);
	/* Any other value detects. */
	for (i = 3; i < 6; i++) {
		bc250_smu_metrics_reader_init(&r, 1, 1, 0, i == 5 ? 0xFFFFFFFFu : i);
		CHECK(r.layout == BC250_SMU_METRICS_LAYOUT_AUTO && !r.layout_forced);
	}
	/* The gate still wins: a forced layout on an off, refused or pageless reader is never due. */
	bc250_smu_metrics_reader_init(&r, 0, 1, 0, EIGHT);
	CHECK(r.state == BC250_SMU_METRICS_STATE_OFF && !bc250_smu_metrics_due(&r, now));
	bc250_smu_metrics_reader_init(&r, 1, 1, 1, EIGHT);
	CHECK(r.state == BC250_SMU_METRICS_STATE_REFUSED && !bc250_smu_metrics_due(&r, now));
}

/* ---- the reader ---------------------------------------------------------------------------------------- */

static void reader(void)
{
	struct bc250_smu_metrics_reader r;
	struct table t;
	unsigned char raw[COPY], bad[COPY];
	unsigned long long now = 5000;

	good_table(&t);
	stock_copy(raw, &t);
	memset(bad, BC250_SMU_METRICS_POISON, sizeof(bad));

	/* The cadence, freshness, refusal and bad-table rules do not depend on the layout: this reader has the stock
	 * layout forced (SmuMetricsLayout 1), so every good table is read at once. latch() covers detection. */
	/* The gate and the start states: off, refused earlier in this boot, no page; none of them is ever due. */
	bc250_smu_metrics_reader_init(&r, 0, 1, 0, STOCK);
	CHECK(r.state == BC250_SMU_METRICS_STATE_OFF && !bc250_smu_metrics_due(&r, now));
	CHECK(bc250_smu_metrics_record(&r, now, 0, raw, sizeof(raw)) == 0 && r.state == BC250_SMU_METRICS_STATE_OFF && !r.reads);
	bc250_smu_metrics_reader_init(&r, 0, 1, 1, STOCK);
	CHECK(r.state == BC250_SMU_METRICS_STATE_OFF);                  /* the switch wins over the latch */
	bc250_smu_metrics_reader_init(&r, 1, 1, 1, STOCK);
	CHECK(r.state == BC250_SMU_METRICS_STATE_REFUSED && !bc250_smu_metrics_due(&r, now));
	bc250_smu_metrics_reader_init(&r, 1, 0, 0, STOCK);
	CHECK(r.state == BC250_SMU_METRICS_STATE_NO_TABLE && !bc250_smu_metrics_due(&r, now));

	/* A good start: waiting, then one table, then due again only a period later. */
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, STOCK);
	CHECK(r.state == BC250_SMU_METRICS_STATE_WAITING && bc250_smu_metrics_due(&r, now));
	CHECK(!bc250_smu_metrics_fresh(&r, now) && bc250_smu_metrics_age_ms(&r, now) == 0);
	CHECK(bc250_smu_metrics_record(&r, now, 0, raw, sizeof(raw)) == 0);
	CHECK(r.state == BC250_SMU_METRICS_STATE_OK && r.reads == 1 && r.failures == 0 && r.has_last);
	CHECK(r.last.socket_mw == 78000 && r.last_ok_ms == now);
	CHECK(!bc250_smu_metrics_due(&r, now + BC250_SMU_METRICS_PERIOD_MS - 1u));
	CHECK(bc250_smu_metrics_due(&r, now + BC250_SMU_METRICS_PERIOD_MS));
	/* Freshness: three periods, not one more millisecond. */
	CHECK(bc250_smu_metrics_fresh(&r, now + BC250_SMU_METRICS_FRESH_MS));
	CHECK(!bc250_smu_metrics_fresh(&r, now + BC250_SMU_METRICS_FRESH_MS + 1u));
	CHECK(bc250_smu_metrics_age_ms(&r, now + 640u) == 640u);
	CHECK(bc250_smu_metrics_age_ms(&r, now - 1u) == 0);              /* a clock that went back: no negative age */
	CHECK(bc250_smu_metrics_age_ms(&r, now + 0x200000000ull) == 0xFFFFFFFFu);

	/* Offline (a power transition): nothing sent, nothing counted, the next period tries again. */
	now += BC250_SMU_METRICS_PERIOD_MS;
	CHECK(bc250_smu_metrics_record(&r, now, BC250_SMU_METRICS_OFFLINE, NULL, 0) == 0);
	CHECK(r.state == BC250_SMU_METRICS_STATE_OK && r.failures == 0 && r.reads == 1);
	CHECK(!bc250_smu_metrics_due(&r, now) && bc250_smu_metrics_due(&r, now + BC250_SMU_METRICS_PERIOD_MS));

	/* Two bad tables: counted, the last good table stays, the reader goes on. A good table resets the run. */
	now += BC250_SMU_METRICS_PERIOD_MS;
	CHECK(bc250_smu_metrics_record(&r, now, 0, bad, sizeof(bad)) == 0);
	now += BC250_SMU_METRICS_PERIOD_MS;
	CHECK(bc250_smu_metrics_record(&r, now, 0, bad, sizeof(bad)) == 0);
	CHECK(r.state == BC250_SMU_METRICS_STATE_OK && r.failures == 2 && r.bad_in_row == 2);
	CHECK(r.last_parse == BC250_SMU_METRICS_PARSE_UNWRITTEN && r.last.socket_mw == 78000);
	CHECK(!bc250_smu_metrics_fresh(&r, now + BC250_SMU_METRICS_FRESH_MS));  /* the good table is getting old */
	now += BC250_SMU_METRICS_PERIOD_MS;
	CHECK(bc250_smu_metrics_record(&r, now, 0, raw, sizeof(raw)) == 0);
	CHECK(r.bad_in_row == 0 && r.reads == 2 && r.last_parse == BC250_SMU_METRICS_PARSE_OK && r.last_ok_ms == now);

	/* Zero-power tables (caught mid-write): counted, never toward the bad-table limit, the last reading stays. Five
	 * in a row do not stop the reader; the reading ages out by freshness instead. */
	{
		struct table z;
		unsigned char zraw[COPY];
		unsigned int i, before = r.failures;
		good_table(&z);
		z.average.socket_mw = 0;
		stock_copy(zraw, &z);
		for (i = 0; i < 5u; i++) {
			now += BC250_SMU_METRICS_PERIOD_MS;
			CHECK(bc250_smu_metrics_record(&r, now, 0, zraw, sizeof(zraw)) == 0);
		}
		CHECK(r.state == BC250_SMU_METRICS_STATE_OK && r.bad_in_row == 0 && r.failures == before + 5u && r.reads == 2);
		CHECK(r.last_parse == BC250_SMU_METRICS_PARSE_ZERO_POWER && r.last.socket_mw == 78000);
		CHECK(!bc250_smu_metrics_fresh(&r, now) && bc250_smu_metrics_due(&r, now + BC250_SMU_METRICS_PERIOD_MS));
		now += BC250_SMU_METRICS_PERIOD_MS;
		CHECK(bc250_smu_metrics_record(&r, now, 0, raw, sizeof(raw)) == 0 && r.reads == 3 && bc250_smu_metrics_fresh(&r, now));
	}

	/* Three bad tables in a row: stopped for this start, but not latched for the boot (return 0). */
	now += BC250_SMU_METRICS_PERIOD_MS;
	CHECK(bc250_smu_metrics_record(&r, now, 0, bad, sizeof(bad)) == 0);
	now += BC250_SMU_METRICS_PERIOD_MS;
	CHECK(bc250_smu_metrics_record(&r, now, 0, bad, 8u) == 0);                 /* short counts as bad too */
	now += BC250_SMU_METRICS_PERIOD_MS;
	CHECK(bc250_smu_metrics_record(&r, now, 0, bad, sizeof(bad)) == 0);
	CHECK(r.state == BC250_SMU_METRICS_STATE_BAD_TABLE && !bc250_smu_metrics_due(&r, now + 100000u));
	CHECK(!bc250_smu_metrics_fresh(&r, now));
	CHECK(bc250_smu_metrics_record(&r, now + 100000u, 0, raw, sizeof(raw)) == 0 && r.state == BC250_SMU_METRICS_STATE_BAD_TABLE);

	/* A refusal: the firmware's answer (0xFE, unknown or not allowed), a timeout (-62) or the allowlist (-22). Each one
	 * ends the reader and asks the miniport to latch it for the boot (return 1). A reading it had is no longer fresh. */
	{
		const int refusals[] = { 0xFE, -62, -22, -1 };
		unsigned int i;
		for (i = 0; i < sizeof(refusals) / sizeof(refusals[0]); i++) {
			bc250_smu_metrics_reader_init(&r, 1, 1, 0, STOCK);
			CHECK(bc250_smu_metrics_record(&r, now, 0, raw, sizeof(raw)) == 0 && r.state == BC250_SMU_METRICS_STATE_OK);
			CHECK(bc250_smu_metrics_record(&r, now + 1000u, refusals[i], NULL, 0) == 1);
			CHECK(r.state == BC250_SMU_METRICS_STATE_REFUSED && r.failures == 1 && r.last_status == refusals[i]);
			CHECK(!bc250_smu_metrics_due(&r, now + 100000u) && !bc250_smu_metrics_fresh(&r, now + 1000u));
			/* Nothing after it changes anything, and nothing asks for a second latch. */
			CHECK(bc250_smu_metrics_record(&r, now + 2000u, 0, raw, sizeof(raw)) == 0);
			CHECK(r.state == BC250_SMU_METRICS_STATE_REFUSED && r.reads == 1);
		}
	}
	/* The first read refused: no table ever, still latched. */
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, STOCK);
	CHECK(bc250_smu_metrics_record(&r, now, 0xFE, NULL, 0) == 1 && !r.has_last && !bc250_smu_metrics_fresh(&r, now));
}

static void c0_residency(void)
{
	struct table s;
	struct table8 t8;
	struct bc250_smu_metrics m;
	unsigned char raw[COPY];
	unsigned int i;

	/* Stock 6-core mean C0Residency: (0+20+40+60+80+100)/6 = 50% -> 500 permille. */
	good_table(&s);
	for (i = 0; i < 6u; i++) s.current.c0_residency[i] = (unsigned short)(i * 20u);
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.cpu_c0_valid == 1 && m.cpu_c0_permille == 500u);

	/* 8-core mean C0Residency: good_table8 fills all 8 cores with 40% -> 400 permille. */
	good_table8(&t8);
	eight_copy(raw, &t8);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.cpu_c0_valid == 1 && m.cpu_c0_permille == 400u);

	/* Partial out-of-range / poisoned cores are skipped without failing the table. */
	good_table(&s);
	s.current.c0_residency[0] = 60u;
	s.current.c0_residency[1] = 80u;
	s.current.c0_residency[2] = 0xFFFFu;
	s.current.c0_residency[3] = 101u;
	s.current.c0_residency[4] = 40u;
	s.current.c0_residency[5] = 60u;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.cpu_c0_valid == 1 && m.cpu_c0_permille == 600u);

	/* All cores poisoned: cpu_c0_valid == 0, cpu_c0_permille == 0, table still accepted. */
	good_table(&s);
	for (i = 0; i < 6u; i++) s.current.c0_residency[i] = 0xFFFFu;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.cpu_c0_valid == 0 && m.cpu_c0_permille == 0u);

	/* One valid core is a mean. */
	s.current.c0_residency[4] = 70u;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.cpu_c0_valid == 1 && m.cpu_c0_permille == 700u);

	/* Four valid cores with 41 percent together: 102.5 permille, and the half goes up. */
	for (i = 0; i < 4u; i++) s.current.c0_residency[i] = i == 0 ? 11u : 10u;
	s.current.c0_residency[4] = 0xFFFFu;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.cpu_c0_permille == 103u);

	/* The field after the last core is the GPU clock, and it can hold a number that is a valid percentage: the seventh
	 * core of a part with eight cores, or 0 for a stopped clock. It is never a core of the mean. */
	good_table(&s);
	for (i = 0; i < 6u; i++) s.current.c0_residency[i] = 50u;
	s.current.gfx_mhz = 1;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.clock_lost == 1 && m.gfx_mhz == 0 && m.cpu_c0_permille == 500u);
	good_table8(&t8);
	t8.current.gfx_mhz = 0;
	eight_copy(raw, &t8);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), EIGHT, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.clock_lost == 0 && m.gfx_mhz == 0 && m.cpu_c0_permille == 400u);

	/* Two residencies in the clock and the temperature refuse the table. One of them alone does not. */
	good_table(&s);
	s.current.gfx_cc = 100;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.gfx_cc == 100 && m.clock_lost == 0 && m.gfx_mhz == 1500);
	s.current.gfx_mhz = 100;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse(raw, sizeof(raw), STOCK, &m) == BC250_SMU_METRICS_PARSE_CORE_OVERFLOW);
}

/* What the reader keeps for a report: both spare fields, and counters that stop at their end. */
static void report(void)
{
	struct bc250_smu_metrics_reader r;
	struct table s;
	struct table8 t8;
	unsigned char raw[COPY], many[2u * COPY];

	good_table8(&t8);
	t8.current.spare = 0x1267u;
	t8.average.spare = 0x6734u;
	eight_copy(raw, &t8);
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, EIGHT);
	CHECK(bc250_smu_metrics_record(&r, 1000, 0, raw, sizeof(raw)) == 0 && r.reads == 1);
	CHECK(r.spare_bytes == 0x67341267u && r.marker_mask == 0x9u);
	/* A copy that is one byte too short has neither. */
	CHECK(bc250_smu_metrics_record(&r, 2000, 0, raw, sizeof(raw) - 1u) == 0 && r.reads == 1);
	CHECK(r.spare_bytes == 0 && r.marker_mask == 0 && r.rejected_tables == 1);

	good_table(&s);
	s.current.spare = 0xABCDu;
	s.average.spare = 0x4321u;
	s.current.gfx_mhz = 90;         /* a residency in the clock field */
	stock_copy(raw, &s);
	bc250_smu_metrics_reader_init(&r, 1, 1, 0, STOCK);
	r.clock_lost_tables = 0xFFFFFFFEu;
	(void)bc250_smu_metrics_record(&r, 1000, 0, raw, sizeof(raw));
	CHECK(r.spare_bytes == 0x4321ABCDu && r.clock_lost_tables == 0xFFFFFFFFu);
	(void)bc250_smu_metrics_record(&r, 2000, 0, raw, sizeof(raw));
	CHECK(r.reads == 2 && r.clock_lost_tables == 0xFFFFFFFFu);

	s.current.socket_mw = 0;        /* a skipped sample, which does not stop the reader */
	stock_copy(raw, &s);
	r.rejected_tables = 0xFFFFFFFEu;
	(void)bc250_smu_metrics_record(&r, 3000, 0, raw, sizeof(raw));
	CHECK(r.rejected_tables == 0xFFFFFFFFu);
	(void)bc250_smu_metrics_record(&r, 4000, 0, raw, sizeof(raw));
	CHECK(r.reads == 2 && r.rejected_tables == 0xFFFFFFFFu);

	/* The last good reading was at 2000. */
	CHECK(bc250_smu_metrics_age_ms(&r, 2000u + 0xFFFFFFFFull) == 0xFFFFFFFFu);
	CHECK(bc250_smu_metrics_age_ms(&r, 2000u + 0x100000000ull) == 0xFFFFFFFFu);

	/* The marker is four bytes, also in a longer buffer that is full of it. */
	memset(many, 0x67, sizeof(many));
	CHECK(bc250_smu_metrics_marker(many, sizeof(many), STOCK) == 0xFu);
	CHECK(bc250_smu_metrics_marker(many, sizeof(many), EIGHT) == 0xFu);
}

/* ---- extended fields, deterministic 8-core stock guard, and real captures ------------------------------ */

static void extended_fields(void)
{
	struct table s;
	struct table8 t8;
	struct bc250_smu_metrics m;
	struct bc250_smu_metrics_reader r;
	unsigned char raw[COPY];
	unsigned int i;

	/* 1. Stock 6-core with active_cores == 6: all 6 cores, L3[0..1], and extra scalars are trusted. */
	good_table(&s);
	for (i = 0; i < 6u; i++) {
		s.current.core_mhz[i] = (unsigned short)(1500u + i * 400u);
		s.current.core_mw[i] = 1000u + i * 250u;
		s.current.core_cc[i] = (unsigned short)(5500u + i * 100u);
		s.current.c0_residency[i] = (unsigned short)(10u + i * 10u);
	}
	s.current.l3_mhz[0] = 3400; s.current.l3_mhz[1] = 3500;
	s.current.l3_cc[0] = 6900; s.current.l3_cc[1] = 6850; /* intentionally hotter than Core[5] (6000) */
	s.current.soc_mhz = 1254; s.current.vclk_mhz = 0; s.current.dclk_mhz = 1111; s.current.mem_mhz = 450;
	s.current.ma[0] = 12345; s.current.ma[1] = 45678;
	s.current.edge_cc = 6125;
	s.accnt = 98765u;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 6u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_count == 6u);
	CHECK(m.core_clk_valid_mask == 0x3Fu && m.core_power_valid_mask == 0x3Fu);
	CHECK(m.core_temp_valid_mask == 0x3Fu && m.core_c0_valid_mask == 0x3Fu);
	CHECK(m.l3_clk_valid_mask == 0x3u && m.l3_temp_valid_mask == 0x3u);
	/* CPU_TEMP = max(valid CoreTemperature[], valid L3Temperature[0..1]): L3[0] (6900) > Core[5] (6000). */
	CHECK(m.cpu_temp_valid == 1u && m.cpu_cc == 6900u && (m.scalar_valid_mask & BC250_SMU_VALID_CPU_CC));
	CHECK(m.cpu_clk_valid == 1u && m.cpu_mhz == 3500u && (m.scalar_valid_mask & BC250_SMU_VALID_CPU_MHZ));
	CHECK(m.l3_mhz[0] == 3400u && m.l3_mhz[1] == 3500u && m.l3_cc[0] == 6900u && m.l3_cc[1] == 6850u);
	CHECK(m.socclk_mhz == 1254u && m.vclk_mhz == 0u && m.dclk_mhz == 1111u && m.memclk_mhz == 450u);
	CHECK(m.soc_ma == 12345u && m.gfx_ma == 45678u && m.edge_cc == 6125u && m.accnt == 98765u);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_SOCCLK_MHZ) && (m.scalar_valid_mask & BC250_SMU_VALID_VCLK_MHZ));
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_DCLK_MHZ) && (m.scalar_valid_mask & BC250_SMU_VALID_MEMCLK_MHZ));
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_SOC_MA) && (m.scalar_valid_mask & BC250_SMU_VALID_GFX_MA));
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_EDGE_CC) && (m.scalar_valid_mask & BC250_SMU_VALID_ACCNT));
	CHECK(m.core_mhz[6] == 0u && m.core_mhz[7] == 0u && m.core_cc[6] == 0u && m.core_cc[7] == 0u);
	/* When CoreTemperature[] is hotter than L3Temperature[], cpu_cc takes CoreTemperature[]. */
	s.current.core_cc[2] = 7200u;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 6u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.cpu_temp_valid == 1u && m.cpu_cc == 7200u);

	/* 2. Patched 8-core layout: all 8 cores and L3[0..1] trusted regardless of active_cores. */
	good_table8(&t8);
	t8.current.core_cc[7] = 6150;
	t8.current.l3_cc[0] = 6500; /* hotter than Core[7] */
	t8.current.core_mhz[6] = 3650;
	t8.current.vclk_mhz = 800;
	t8.current.dclk_mhz = 1111;
	eight_copy(raw, &t8);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), EIGHT, 0u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_count == 8u && m.core_clk_valid_mask == 0xFFu && m.core_power_valid_mask == 0xFFu);
	CHECK(m.core_temp_valid_mask == 0xFFu && m.core_c0_valid_mask == 0xFFu);
	CHECK(m.l3_clk_valid_mask == 0x3u && m.l3_temp_valid_mask == 0x3u);
	CHECK(m.cpu_temp_valid == 1u && m.cpu_cc == 6500u && m.l3_cc[0] == 6500u && m.core_cc[7] == 6150u);
	CHECK(m.cpu_clk_valid == 1u && m.cpu_mhz == 3650u);
	CHECK(m.vclk_mhz == 800u && m.dclk_mhz == 1111u && m.soc_ma == 20000u && m.gfx_ma == 60000u && m.accnt == 777u);

	/* 3. Real Unit A 8-core stock capture (evidence/windows/2026-11-12-core-unlock/05-metrics-table-raw-8-cores.txt):
	 *    Silicon-proven 8-core stock map: core_count=8, CoreFrequency[0..7], CorePower[1..7], CoreTemp[4..5],
	 *    L3Freq[0..1], L3Temp[0..1], C0[0..6], Gfxclk lost, cpu_cc = max(Core[4..5], L3[0..1]) == 5850. */
	{
		static const unsigned int captured[61] = {
			0x05780578, 0x05780578, 0x05780578, 0x05780578, 0x00000125, 0x00000197, 0x00000066, 0x00000068,
			0x00000068, 0x00000068, 0x000000E3, 0x162B16C1, 0x05780578, 0x165D16DA, 0x004D002B, 0x00240045,
			0x00240024, 0x181F0025, 0x000004E6, 0x01C20457, 0x00000326, 0x00000338, 0x0000108B, 0x0000522F,
			0x00000D56, 0x000043CD, 0x0000B675, 0x1644168F, 0x00000000, 0x05780578, 0x05780578, 0x05780578,
			0x0035C480, 0x00000004, 0x00000004, 0x00000004, 0x00000004, 0x00000004, 0x0007615F, 0x00122CEF,
			0x15F91676, 0x0C820C7A, 0x163116BF, 0x00020004, 0x00020002, 0x00020002, 0x0AD30002, 0x000004E6,
			0x01C20457, 0x00000326, 0x00000332, 0x000004D9, 0x00004FA7, 0x00000470, 0x00004113, 0x0000AB2C,
			0x15F8166C, 0x00000000, 0x1C6FD2FC, 0x1DEFF7A2, 0x000003EF };
		unsigned char cap[COPY];
		memset(cap, BC250_SMU_METRICS_POISON, sizeof(cap));
		for (i = 0; i < 61u; i++) {
			unsigned int j;
			for (j = 0; j < 4u; j++) cap[4u * i + j] = (unsigned char)(captured[i] >> (8u * j));
		}
		CHECK(bc250_smu_metrics_parse_ex(cap, sizeof(cap), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
		CHECK(m.core_count == 8u);
		CHECK(m.clock_lost == 1u && m.gfx_mhz == 0u && (m.scalar_valid_mask & BC250_SMU_VALID_GFX_MHZ) == 0u);
		CHECK((m.scalar_valid_mask & BC250_SMU_VALID_GFX_CC) != 0u && m.gfx_cc == 6175u);
		CHECK(m.core_clk_valid_mask == 0xFFu && m.cpu_clk_valid == 1u && m.cpu_mhz == 1400u);
		CHECK(m.core_mhz[6] == 1400u && m.core_mhz[7] == 1400u);
		CHECK(m.core_power_valid_mask == 0xFEu && m.core_mw[0] == 0u && m.core_mw[1] == 293u && m.core_mw[2] == 407u);
		CHECK(m.core_mw[3] == 102u && m.core_mw[4] == 104u && m.core_mw[5] == 104u);
		CHECK(m.core_mw[6] == 104u && m.core_mw[7] == 227u);
		CHECK(m.core_temp_valid_mask == 0x30u);
		CHECK(m.core_cc[0] == 0u && m.core_cc[1] == 0u && m.core_cc[2] == 0u && m.core_cc[3] == 0u);
		CHECK(m.core_cc[4] == 5825u && m.core_cc[5] == 5675u && m.core_cc[6] == 0u && m.core_cc[7] == 0u);
		CHECK(m.l3_clk_valid_mask == 0x3u && m.l3_mhz[0] == 1400u && m.l3_mhz[1] == 1400u);
		CHECK(m.l3_temp_valid_mask == 0x3u && m.l3_cc[0] == 5850u && m.l3_cc[1] == 5725u);
		CHECK(m.cpu_temp_valid == 1u && m.cpu_cc == 5850u);
		CHECK(m.core_c0_valid_mask == 0x7Fu && m.core_c0[0] == 43u && m.core_c0[1] == 77u);
		CHECK(m.core_c0[6] == 37u && m.core_c0[7] == 0u);
		CHECK(m.socclk_mhz == 1254u && m.vclk_mhz == 0u && m.dclk_mhz == 1111u && m.memclk_mhz == 450u);
		CHECK(m.soc_ma == 4235u && m.gfx_ma == 21039u && m.edge_cc == 5700u && m.accnt == 1007u);

		/* Reader carries active_cores into bc250_smu_metrics_record. */
		bc250_smu_metrics_reader_init(&r, 1, 1, 0, STOCK);
		bc250_smu_metrics_reader_set_cores(&r, 8u);
		CHECK(r.active_cores == 8u);
		CHECK(bc250_smu_metrics_record(&r, 1000, 0, cap, sizeof(cap)) == 0);
		CHECK(r.last.cpu_temp_valid == 1u && r.last.cpu_cc == 5850u && r.last.core_cc[4] == 5825u);

		/* Unknown topology (active_cores == 0) on stock fails closed on CoreTemperature[] and CPU_TEMP. */
		CHECK(bc250_smu_metrics_parse_ex(cap, sizeof(cap), STOCK, 0u, &m) == BC250_SMU_METRICS_PARSE_OK);
		CHECK(m.core_count == 6u && m.core_temp_valid_mask == 0u && m.cpu_temp_valid == 0u && m.cpu_cc == 0u);
		CHECK((m.scalar_valid_mask & BC250_SMU_VALID_CPU_CC) == 0u);
		CHECK(m.core_power_valid_mask == 0x3Eu && m.l3_clk_valid_mask == 0u && m.l3_temp_valid_mask == 0x3u);
	}

	/* 4. Adversarial plausible-power overwrite trap: CorePower[6..7] = 8500 / 9200 land at @36..@43
	 *    (CoreTemp[0..3] slots) looking like 85 C and 92 C. Deterministic 8-core stock guard reads them as
	 *    core_mw[6..7], keeps CoreTemp[0..3] invalidated, and never leaks them into cpu_cc. */
	good_table(&s);
	s.current.core_mw[0] = 500u; /* synthetic small value at @12..@15 (CoreFrequency[6..7]) */
	s.current.core_cc[0] = 8500u; s.current.core_cc[1] = 0u; /* @36..@39 = CorePower[6] = 8500 mW */
	s.current.core_cc[2] = 9200u; s.current.core_cc[3] = 0u; /* @40..@43 = CorePower[7] = 9200 mW */
	s.current.core_cc[4] = 5800u; s.current.core_cc[5] = 5700u;
	s.current.l3_mhz[0] = 3400u; s.current.l3_mhz[1] = 3500u;
	s.current.l3_cc[0] = 5900u; s.current.l3_cc[1] = 5850u;
	s.current.gfx_mhz = 0u; /* idle 8-core stock: C0[6] == 0 at @68..@69 */
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_count == 8u);
	CHECK(m.clock_lost == 1u && m.gfx_mhz == 0u && (m.scalar_valid_mask & BC250_SMU_VALID_GFX_MHZ) == 0u);
	CHECK(m.core_power_valid_mask == 0xFEu && m.core_mw[0] == 0u);
	CHECK(m.core_mw[6] == 8500u && m.core_mw[7] == 9200u);
	CHECK(m.core_temp_valid_mask == 0x30u);
	CHECK(m.core_cc[0] == 0u && m.core_cc[1] == 0u && m.core_cc[2] == 0u && m.core_cc[3] == 0u);
	CHECK(m.cpu_temp_valid == 1u && m.cpu_cc == 5900u);
	CHECK(m.l3_clk_valid_mask == 0x3u && m.l3_mhz[0] == 3400u && m.l3_mhz[1] == 3500u);
	CHECK(m.l3_temp_valid_mask == 0x3u && m.l3_cc[0] == 5900u);
	CHECK(m.core_c0_valid_mask == 0x7Fu && m.core_c0[6] == 0u && m.core_c0[7] == 0u);

	/* 5. Idle 8-core stock with C0[6] == 0, caught by CorePower[0] > MAX_MW even if caller passed active_cores == 6. */
	s.current.core_mw[0] = 0x05780578u; /* CoreFrequency[6..7] = {1400, 1400} > 300000 mW */
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 6u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_count == 8u && m.clock_lost == 1u && (m.scalar_valid_mask & BC250_SMU_VALID_GFX_MHZ) == 0u);
	CHECK(m.core_power_valid_mask == 0xFEu && m.core_mw[0] == 0u && m.core_mw[6] == 8500u && m.core_mw[7] == 9200u);
	CHECK(m.core_temp_valid_mask == 0x30u && m.cpu_temp_valid == 1u && m.cpu_cc == 5900u);
	CHECK(m.l3_clk_valid_mask == 0x3u && m.core_c0_valid_mask == 0x7Fu);

	/* 6. Unknown active_cores (0 or non-6/8) on clean stock table fails closed on CoreTemperature[], CorePower[0],
	 *    L3Frequency[], derived CPU_TEMP, derived CPU_CLK, and ambiguous GfxclkFrequency == 0. */
	good_table(&s);
	for (i = 0; i < 6u; i++) {
		s.current.core_mhz[i] = 3200u;
		s.current.core_mw[i] = 1000u;
		s.current.core_cc[i] = 5500u;
	}
	s.current.l3_mhz[0] = 3400u; s.current.l3_mhz[1] = 3400u;
	s.current.l3_cc[0] = 5600u; s.current.l3_cc[1] = 5600u;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 0u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_temp_valid_mask == 0u && m.cpu_temp_valid == 0u && m.cpu_cc == 0u);
	CHECK(m.core_clk_valid_mask == 0x3Fu && m.cpu_clk_valid == 0u && m.cpu_mhz == 0u);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_CPU_MHZ) == 0u);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_GFX_MHZ) != 0u && m.gfx_mhz == 1500u);
	CHECK(m.core_power_valid_mask == 0x3Eu && m.core_mw[0] == 0u);
	CHECK(m.l3_clk_valid_mask == 0u && m.l3_mhz[0] == 0u && m.l3_mhz[1] == 0u);
	CHECK(m.l3_temp_valid_mask == 0x3u && m.l3_cc[0] == 5600u);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 12u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_temp_valid_mask == 0u && m.cpu_temp_valid == 0u && m.cpu_cc == 0u);
	CHECK(m.cpu_clk_valid == 0u && m.cpu_mhz == 0u && (m.scalar_valid_mask & BC250_SMU_VALID_CPU_MHZ) == 0u);
	/* Unknown active_cores with gfx_mhz == 0: ambiguous idle-8c C0[6]==0 vs gated-6c clock -> GFX_MHZ invalid. */
	s.current.gfx_mhz = 0u;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 0u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.clock_lost == 0u && m.gfx_mhz == 0u && (m.scalar_valid_mask & BC250_SMU_VALID_GFX_MHZ) == 0u);
	/* Unknown active_cores with idle-8c overrun signature (gfx_mhz == 0 + CoreFrequency[6..7] in @12..@15):
	 * marks clock_lost == 1 and keeps GFX_MHZ invalid. */
	s.current.core_mw[0] = 0x05780578u;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 0u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.clock_lost == 1u && m.gfx_mhz == 0u && (m.scalar_valid_mask & BC250_SMU_VALID_GFX_MHZ) == 0u);

	/* 6b. Genuine 6-core stock table with poisoned/OOB CorePower[0] while GfxclkFrequency is a real clock
	 *     MUST NOT false-positive as 8-core overrun (only CorePower[0] clears, core_count stays 6). */
	{
		static const unsigned int bad_cp0[3] = {
			0xFFFFFFFFu,
			BC250_SMU_METRICS_MAX_MW + 1u,
			0x05780578u /* looks like two 1400 MHz clocks, but gfx_mhz == 1500 proves no C0[6] overrun */
		};
		unsigned int k;
		for (k = 0; k < 3u; k++) {
			good_table(&s);
			for (i = 0; i < 6u; i++) {
				s.current.core_mw[i] = 1200u;
				s.current.core_cc[i] = 5800u;
			}
			s.current.core_mw[0] = bad_cp0[k];
			stock_copy(raw, &s);
			CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 6u, &m) == BC250_SMU_METRICS_PARSE_OK);
			CHECK(m.core_count == 6u && m.clock_lost == 0u && m.gfx_mhz == 1500u);
			CHECK((m.scalar_valid_mask & BC250_SMU_VALID_GFX_MHZ) != 0u);
			CHECK(m.core_power_valid_mask == 0x3Eu && m.core_mw[0] == 0u);
			CHECK(m.core_temp_valid_mask == 0x3Fu && m.cpu_temp_valid == 1u && m.cpu_cc == 5800u);
		}
		/* Even with gfx_mhz == 0, poisoned 0xFFFFFFFF or OOB MAX_MW+1 at @12..@15 is NOT two valid clocks. */
		for (k = 0; k < 2u; k++) {
			good_table(&s);
			for (i = 0; i < 6u; i++) {
				s.current.core_mw[i] = 1200u;
				s.current.core_cc[i] = 5800u;
			}
			s.current.gfx_mhz = 0u;
			s.current.core_mw[0] = bad_cp0[k];
			stock_copy(raw, &s);
			CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 6u, &m) == BC250_SMU_METRICS_PARSE_OK);
			CHECK(m.core_count == 6u && m.clock_lost == 0u && m.core_power_valid_mask == 0x3Eu);
			CHECK(m.core_temp_valid_mask == 0x3Fu);
		}
	}

	/* 6c. All CoreTemperature[] AND L3Temperature[0..1] invalid on known topologies (STOCK+6, STOCK+8, 8CORE):
	 *     derived CPU_TEMP stays invalid and zero. */
	good_table(&s);
	for (i = 0; i < 6u; i++)
		s.current.core_cc[i] = (i % 3u == 0u) ? 0u : (i % 3u == 1u ? 0xFFFFu : (BC250_SMU_METRICS_MAX_CC + 1u));
	s.current.l3_cc[0] = 0u; s.current.l3_cc[1] = 0xFFFFu;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 6u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_temp_valid_mask == 0u && m.l3_temp_valid_mask == 0u);
	CHECK(m.cpu_temp_valid == 0u && m.cpu_cc == 0u && (m.scalar_valid_mask & BC250_SMU_VALID_CPU_CC) == 0u);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_temp_valid_mask == 0u && m.l3_temp_valid_mask == 0u);
	CHECK(m.cpu_temp_valid == 0u && m.cpu_cc == 0u && (m.scalar_valid_mask & BC250_SMU_VALID_CPU_CC) == 0u);
	good_table8(&t8);
	for (i = 0; i < 8u; i++)
		t8.current.core_cc[i] = (i % 3u == 0u) ? 0u : (i % 3u == 1u ? 0xFFFFu : (BC250_SMU_METRICS_MAX_CC + 1u));
	t8.current.l3_cc[0] = BC250_SMU_METRICS_MAX_CC + 1u; t8.current.l3_cc[1] = 0u;
	eight_copy(raw, &t8);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), EIGHT, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_temp_valid_mask == 0u && m.l3_temp_valid_mask == 0u);
	CHECK(m.cpu_temp_valid == 0u && m.cpu_cc == 0u && (m.scalar_valid_mask & BC250_SMU_VALID_CPU_CC) == 0u);

	/* 7. Poisoned / zero / out-of-bounds boundaries on all extended fields (clear bit => value == 0). */
	good_table(&s);
	s.current.core_mhz[0] = 0u;
	s.current.core_mhz[1] = BC250_SMU_METRICS_MAX_CLK_MHZ;
	s.current.core_mhz[2] = BC250_SMU_METRICS_MAX_CLK_MHZ + 1u;
	s.current.core_mhz[3] = 0xFFFFu;
	s.current.core_mhz[4] = 3500u;
	s.current.core_mhz[5] = 0xFFFFu;
	s.current.core_mw[0] = 0u;
	s.current.core_mw[1] = BC250_SMU_METRICS_MAX_MW;
	s.current.core_mw[2] = BC250_SMU_METRICS_MAX_MW + 1u;
	s.current.core_mw[3] = 0xFFFFFFFFu;
	s.current.core_mw[4] = 1234u;
	s.current.core_mw[5] = 0xFFFFFFFFu;
	s.current.core_cc[0] = 0u;                                  /* 0 C is invalid */
	s.current.core_cc[1] = 1u;                                  /* 0.01 C is valid lower bound */
	s.current.core_cc[2] = BC250_SMU_METRICS_MAX_CC;            /* 150.00 C is valid upper bound */
	s.current.core_cc[3] = BC250_SMU_METRICS_MAX_CC + 1u;       /* OOB */
	s.current.core_cc[4] = 0xFFFFu;                             /* poison */
	s.current.core_cc[5] = 0u;
	s.current.l3_mhz[0] = BC250_SMU_METRICS_MAX_CLK_MHZ;
	s.current.l3_mhz[1] = BC250_SMU_METRICS_MAX_CLK_MHZ + 1u;
	s.current.l3_cc[0] = 0u;
	s.current.l3_cc[1] = 0xFFFFu;
	s.current.soc_mhz = 0xFFFFu;
	s.current.vclk_mhz = BC250_SMU_METRICS_MAX_CLK_MHZ + 1u;
	s.current.dclk_mhz = BC250_SMU_METRICS_MAX_CLK_MHZ;
	s.current.mem_mhz = 0u;
	s.current.ma[0] = BC250_SMU_METRICS_MAX_MA;
	s.current.ma[1] = BC250_SMU_METRICS_MAX_MA + 1u;
	s.current.edge_cc = 0u;
	s.accnt = 0xFFFFFFFFu;
	stock_copy(raw, &s);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 6u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_clk_valid_mask == ((1u << 0) | (1u << 1) | (1u << 4)));
	CHECK(m.core_mhz[0] == 0u && m.core_mhz[1] == 5000u && m.core_mhz[2] == 0u && m.core_mhz[3] == 0u);
	CHECK(m.core_mhz[4] == 3500u && m.core_mhz[5] == 0u && m.cpu_mhz == 5000u);
	CHECK(m.core_power_valid_mask == ((1u << 0) | (1u << 1) | (1u << 4)));
	CHECK(m.core_mw[0] == 0u && m.core_mw[1] == 300000u && m.core_mw[2] == 0u && m.core_mw[3] == 0u);
	CHECK(m.core_temp_valid_mask == ((1u << 1) | (1u << 2)));
	CHECK(m.core_cc[0] == 0u && m.core_cc[1] == 1u && m.core_cc[2] == 15000u && m.core_cc[3] == 0u && m.core_cc[4] == 0u);
	CHECK(m.cpu_temp_valid == 1u && m.cpu_cc == 15000u);
	CHECK(m.l3_clk_valid_mask == 0x1u && m.l3_mhz[0] == 5000u && m.l3_mhz[1] == 0u);
	CHECK(m.l3_temp_valid_mask == 0u && m.l3_cc[0] == 0u && m.l3_cc[1] == 0u);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_SOCCLK_MHZ) == 0u && m.socclk_mhz == 0u);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_VCLK_MHZ) == 0u && m.vclk_mhz == 0u);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_DCLK_MHZ) != 0u && m.dclk_mhz == 5000u);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_MEMCLK_MHZ) != 0u && m.memclk_mhz == 0u);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_SOC_MA) != 0u && m.soc_ma == BC250_SMU_METRICS_MAX_MA);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_GFX_MA) == 0u && m.gfx_ma == 0u);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_EDGE_CC) == 0u && m.edge_cc == 0u);
	CHECK((m.scalar_valid_mask & BC250_SMU_VALID_ACCNT) == 0u && m.accnt == 0u);
}

/* Real recorded bytes from all 5 Linux gpu_metrics_v2_2 captures (E21, L1006, L1007, L1031 boot-b, L1031 visit).
 * Each fixture carries the exact 128-byte Linux sysfs capture, maps its recorded SmuMetrics fields into a stock
 * 6-core SmuMetrics_t buffer, and verifies parser decode and derived CPU temperature/clock rules. */
static unsigned short le16_buf(const unsigned char *b, unsigned int off)
{
	return (unsigned short)((unsigned int)b[off] | ((unsigned int)b[off + 1u] << 8));
}

static void real_linux_captures(void)
{
	struct capture_case {
		const char *name;
		unsigned char v22[128];
		unsigned int expect_cpu_cc;
		unsigned int expect_l3_cc[2];
		unsigned int expect_cpu_mhz;
		unsigned int expect_gfx_cc;
		unsigned int expect_soc_cc;
	};
	static const struct capture_case cases[5] = {
		{ "E21", {
			0x80,0x00,0x02,0x02, 0xbc,0x1b,0xdb,0x1a, 0x7d,0x19,0xc8,0x19, 0x64,0x19,0x00,0x19,
			0x7d,0x19,0x19,0x19, 0xff,0xff,0xff,0xff, 0xaf,0x19,0x64,0x19, 0xff,0xff,0xff,0xff,
			0xec,0xce,0xbf,0x26, 0x5b,0x00,0x00,0x00, 0xa1,0x0a,0xff,0xff, 0xf7,0x29,0x46,0x7b,
			0x62,0x01,0x62,0x00, 0x56,0x03,0x56,0x00, 0x1d,0x08,0x54,0x00, 0xff,0xff,0xff,0xff,
			0xdc,0x05,0xe6,0x04, 0xc2,0x01,0xc2,0x01, 0x00,0x00,0x57,0x04, 0xdc,0x05,0xe6,0x04,
			0xc2,0x01,0xc2,0x01, 0x00,0x00,0x57,0x04, 0x13,0x06,0x13,0x06, 0xac,0x0d,0x13,0x06,
			0xac,0x0d,0x13,0x06, 0xff,0xff,0xff,0xff, 0xac,0x0d,0xac,0x0d, 0x00,0x00,0x00,0x00,
			0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff
		  }, 6600u, { 6575u, 6500u }, 3500u, 7100u, 6875u },
		{ "L1006", {
			0x80,0x00,0x02,0x02, 0x8a,0x1b,0xdb,0x1a, 0x45,0x1a,0xc8,0x19, 0x45,0x1a,0x7d,0x19,
			0x32,0x19,0x19,0x19, 0xff,0xff,0xff,0xff, 0x2c,0x1a,0x7d,0x19, 0xff,0xff,0xff,0xff,
			0xa8,0x90,0x01,0x9f, 0x2c,0x00,0x00,0x00, 0x0a,0xf9,0xff,0xff, 0x6d,0x18,0x46,0x7b,
			0x63,0x00,0x61,0x00, 0xb3,0x02,0x44,0x04, 0x5c,0x00,0xff,0x03, 0xff,0xff,0xff,0xff,
			0xdc,0x05,0xe6,0x04, 0xc2,0x01,0xc2,0x01, 0x00,0x00,0x57,0x04, 0xdc,0x05,0xe6,0x04,
			0xc2,0x01,0xc2,0x01, 0x00,0x00,0x57,0x04, 0x13,0x06,0xac,0x0d, 0xac,0x0d,0x13,0x06,
			0x13,0x06,0xac,0x0d, 0xff,0xff,0xff,0xff, 0xac,0x0d,0xac,0x0d, 0x00,0x00,0x00,0x00,
			0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff
		  }, 6725u, { 6700u, 6525u }, 3500u, 7050u, 6875u },
		{ "L1007", {
			0x80,0x00,0x02,0x02, 0x8a,0x1b,0xdb,0x1a, 0x7d,0x19,0x19,0x19, 0x00,0x19,0x6a,0x18,
			0x83,0x18,0x06,0x18, 0xff,0xff,0xff,0xff, 0x32,0x19,0x6a,0x18, 0xff,0xff,0xff,0xff,
			0xbe,0x6d,0xe0,0xc9, 0x47,0x00,0x00,0x00, 0x68,0xe8,0xff,0xff, 0xc7,0x07,0x46,0x7b,
			0x14,0x02,0x54,0x00, 0x4f,0x00,0xd3,0x00, 0x4e,0x00,0x4e,0x00, 0xff,0xff,0xff,0xff,
			0xdc,0x05,0xe6,0x04, 0xc2,0x01,0xc2,0x01, 0x00,0x00,0x57,0x04, 0xdc,0x05,0xe6,0x04,
			0xc2,0x01,0xc2,0x01, 0x00,0x00,0x57,0x04, 0xb9,0x08,0x3c,0x05, 0x3c,0x05,0xb9,0x08,
			0x3c,0x05,0x3c,0x05, 0xff,0xff,0xff,0xff, 0xb9,0x08,0xb9,0x08, 0x00,0x00,0x00,0x00,
			0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff
		  }, 6525u, { 6450u, 6250u }, 2233u, 7050u, 6875u },
		{ "L1031-boot-b", {
			0x80,0x00,0x02,0x02, 0xed,0x17,0x6a,0x18, 0xc7,0x15,0x12,0x16, 0x63,0x15,0xe0,0x15,
			0xe0,0x15,0xc7,0x15, 0xff,0xff,0xff,0xff, 0xc7,0x15,0xe0,0x15, 0xff,0xff,0xff,0xff,
			0x3d,0xc0,0xb6,0xeb, 0xb5,0x00,0x00,0x00, 0x63,0xe4,0xff,0xff, 0xab,0x09,0x23,0x76,
			0x3c,0x00,0x3d,0x00, 0x3b,0x00,0x3b,0x00, 0x3c,0x00,0x3a,0x00, 0xff,0xff,0xff,0xff,
			0xd8,0x05,0xe4,0x04, 0xc0,0x01,0xc0,0x01, 0x00,0x00,0x56,0x04, 0xdc,0x05,0xe6,0x04,
			0xc2,0x01,0xc2,0x01, 0x00,0x00,0x57,0x04, 0x43,0x05,0x87,0x0a, 0x43,0x05,0x43,0x05,
			0x43,0x05,0x87,0x0a, 0xff,0xff,0xff,0xff, 0x87,0x0a,0x87,0x0a, 0x00,0x00,0x00,0x00,
			0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff
		  }, 5650u, { 5575u, 5600u }, 2695u, 6125u, 6250u },
		/* L1031-visit: Core[3] = 5500, L3[1] = 5550 -> CPU_TEMP = max(Core[], L3[]) == 5550. */
		{ "L1031-visit", {
			0x80,0x00,0x02,0x02, 0xa8,0x16,0x0c,0x17, 0x63,0x15,0x4a,0x15, 0xe6,0x14,0x7c,0x15,
			0x31,0x15,0x63,0x15, 0xff,0xff,0xff,0xff, 0x4a,0x15,0xae,0x15, 0xff,0xff,0xff,0xff,
			0xaf,0x8a,0x43,0xc5, 0x12,0x00,0x00,0x00, 0x5f,0xee,0xff,0xff, 0x31,0x1a,0x39,0x70,
			0x4d,0x00,0x26,0x03, 0x42,0x00,0x61,0x08, 0x44,0x00,0x41,0x00, 0xff,0xff,0xff,0xff,
			0xdc,0x05,0xe6,0x04, 0xc2,0x01,0xc2,0x01, 0x00,0x00,0x57,0x04, 0xdc,0x05,0xe6,0x04,
			0xc2,0x01,0xc2,0x01, 0x00,0x00,0x57,0x04, 0x13,0x06,0xac,0x0d, 0x13,0x06,0xac,0x0d,
			0x13,0x06,0x13,0x06, 0xff,0xff,0xff,0xff, 0xac,0x0d,0xac,0x0d, 0x00,0x00,0x00,0x00,
			0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff
		  }, 5550u, { 5450u, 5550u }, 3500u, 5800u, 5900u }
	};
	unsigned int c, i;

	for (c = 0; c < 5u; c++) {
		const unsigned char *b = cases[c].v22;
		struct table s;
		struct bc250_smu_metrics m;
		unsigned char raw[COPY];

		memset(&s, 0, sizeof(s));
		for (i = 0; i < 6u; i++) {
			s.current.core_cc[i] = le16_buf(b, 8u + i * 2u);
			s.current.core_mw[i] = le16_buf(b, 48u + i * 2u);
			s.current.core_mhz[i] = le16_buf(b, 88u + i * 2u);
		}
		s.current.l3_cc[0] = le16_buf(b, 24u);
		s.current.l3_cc[1] = le16_buf(b, 26u);
		s.current.l3_mhz[0] = le16_buf(b, 104u);
		s.current.l3_mhz[1] = le16_buf(b, 106u);
		s.current.gfx_cc = le16_buf(b, 4u);
		s.current.soc_cc = le16_buf(b, 6u);
		s.current.gfx_mhz = le16_buf(b, 76u);
		s.current.soc_mhz = le16_buf(b, 78u);
		s.current.mem_mhz = le16_buf(b, 80u);
		s.current.vclk_mhz = le16_buf(b, 84u);
		s.current.dclk_mhz = le16_buf(b, 86u);
		s.current.socket_mw = le16_buf(b, 40u);
		s.current.mw[0] = le16_buf(b, 44u);
		s.current.mw[1] = le16_buf(b, 46u);
		s.current.throttler = le16_buf(b, 108u);
		s.average = s.current;
		stock_copy(raw, &s);

		CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 6u, &m) == BC250_SMU_METRICS_PARSE_OK);
		CHECK(m.gfx_cc == cases[c].expect_gfx_cc && m.soc_cc == cases[c].expect_soc_cc);
		CHECK(m.core_temp_valid_mask == 0x3Fu && m.l3_temp_valid_mask == 0x3u);
		CHECK(m.cpu_temp_valid == 1u && m.cpu_cc == cases[c].expect_cpu_cc);
		CHECK(m.l3_cc[0] == cases[c].expect_l3_cc[0] && m.l3_cc[1] == cases[c].expect_l3_cc[1]);
		CHECK(m.cpu_clk_valid == 1u && m.cpu_mhz == cases[c].expect_cpu_mhz);
		CHECK(m.socclk_mhz == 1254u && m.vclk_mhz == 0u && m.dclk_mhz == 1111u && m.memclk_mhz == 450u);
		CHECK((m.scalar_valid_mask & BC250_SMU_VALID_VCLK_MHZ) != 0u);
		(void)cases[c].name;
	}
}

/* Live silicon 8-core stock SMU captures from Unit A (idle, single-core pinned loads on cores 0/1/4/5/6/7, and
 * all-core load). Proves the exact firmware overwrite map: CoreFrequency[0..7], CorePower[1..7] (CorePower[0] lost),
 * CoreTemperature[4..5] (0..3 and 6..7 lost), L3Frequency[0..1], L3Temperature[0..1], C0Residency[0..6] (7 lost),
 * GfxclkFrequency lost, GfxTemperature valid, and CPU_TEMP = max(valid CoreTemperature[], valid L3Temperature[]). */
static void unpack_words(unsigned char *dst, const unsigned int *words, unsigned int nwords)
{
	unsigned int i, j;
	for (i = 0; i < nwords; i++)
		for (j = 0; j < 4u; j++)
			dst[i * 4u + j] = (unsigned char)(words[i] >> (8u * j));
}

static void real_unita_8core_phases(void)
{
	static const unsigned int p_rest[71] = {
		0x05780578,0x05780578,0x05780578,0x05780578,0x00000004,0x00000004,0x00000004,0x00000004,
		0x00000004,0x00000004,0x00000004,0x157C15F9,0x05780578,0x15AE1644,0x0002000B,0x00020002,
		0x00020002,0x17D40002,0x000004E6,0x01C20457,0x00000326,0x00000332,0x000006E4,0x00004F59,
		0x0000058E,0x000040F7,0x0000AAA5,0x14FF162B,0x00000000,0x05780578,0x05730571,0x056D056D,
		0x0008BCBC,0x00000004,0x00000004,0x00000004,0x00000004,0x00000004,0x003FB85E,0x003C8FDD,
		0x156C15D3,0x0C200C3E,0x15951619,0x00020006,0x00020002,0x00020002,0x0A9D0002,0x000004E6,
		0x01C20457,0x00000326,0x00000332,0x000002DA,0x00004F58,0x00000236,0x000040F7,0x0000A820,
		0x14C715F9,0x00000000,0x5FA5608F,0x6124010F,0x000003EB,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,
		0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF };
	static const unsigned int p_core0[71] = {
		0x06130DAC,0x06130613,0x05780578,0x05780578,0x00000004,0x00000005,0x00000004,0x00000004,
		0x00000004,0x00000004,0x00000004,0x16121644,0x05780DAC,0x162B1851,0x00020064,0x00020002,
		0x00020002,0x189C0002,0x000004E6,0x01C20457,0x0000049D,0x00000332,0x00000BB8,0x0000522F,
		0x00000DD7,0x00004349,0x0000B5B2,0x14FF165D,0x00000000,0x06130DAC,0x06130613,0x05780578,
		0x001BE298,0x00000004,0x00000005,0x00000004,0x00000004,0x00000004,0x0033EAD9,0x0027ADA9,
		0x15E015F9,0x0C62107D,0x15F217ED,0x00020064,0x00020002,0x00020002,0x0AEF0002,0x000004E6,
		0x01C20457,0x0000049D,0x00000332,0x00000B9F,0x00004FC1,0x00000DC2,0x00004127,0x0000B47C,
		0x14B8160C,0x00000000,0x763FF299,0x77C3B4E6,0x000003F9,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,
		0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF };
	static const unsigned int p_core1[71] = {
		0x0DAC0613,0x06130613,0x05780578,0x05780578,0x000006DB,0x00000004,0x00000005,0x00000004,
		0x00000005,0x00000004,0x00000004,0x173E1676,0x05780DAC,0x168F17D4,0x0064000B,0x00020002,
		0x00020002,0x186A0002,0x000004E6,0x01C20457,0x000004A9,0x00000332,0x00000D18,0x00004F59,
		0x00000FA2,0x000040F7,0x0000B4C9,0x1531162B,0x00000000,0x0DAC0613,0x06130613,0x05780578,
		0x000B47D5,0x0000066D,0x00000004,0x00000004,0x00000004,0x00000004,0x003EF071,0x002624CD,
		0x16E61635,0x0CB21096,0x165817B1,0x00640005,0x00020002,0x00020002,0x0ADF0002,0x000004E6,
		0x01C20457,0x000004A9,0x00000332,0x00000C02,0x00004FEC,0x00000E7E,0x00004144,0x0000B4FE,
		0x14C5160C,0x00000000,0x8CCFCD25,0x8E4EF712,0x000003EC,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,
		0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF };
	static const unsigned int p_core4[71] = {
		0x05780578,0x05780578,0x06130DAC,0x06130613,0x00000004,0x00000004,0x00000004,0x0000067E,
		0x00000004,0x00000005,0x00000004,0x165D1919,0x0DAC0578,0x17BB16C1,0x00020008,0x00020002,
		0x00020064,0x18830002,0x000004E6,0x01C20457,0x0000049D,0x00000332,0x00000C68,0x0000522F,
		0x00000EA8,0x00004349,0x0000B636,0x15311644,0x00000000,0x05780579,0x05780578,0x06130DAC,
		0x00185C9A,0x00000004,0x00000004,0x00000004,0x00000630,0x00000004,0x00306661,0x00388536,
		0x16041912,0x10A20D75,0x177C16A9,0x00020004,0x00020002,0x00020064,0x0AF70002,0x000004E6,
		0x01C20457,0x00000497,0x00000332,0x00000BB7,0x00004FE4,0x00000DE7,0x0000413B,0x0000B4B8,
		0x14C01620,0x00000000,0xC8D97317,0xCA59B71A,0x000003EF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,
		0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF };
	static const unsigned int p_core5[71] = {
		0x05780578,0x05780578,0x0DAC0613,0x06130613,0x00000005,0x00000004,0x00000004,0x00000004,
		0x000006B5,0x00000004,0x00000004,0x188316DA,0x0DAC0578,0x1789173E,0x00020008,0x00020002,
		0x00640002,0x18510002,0x000004E6,0x01C20457,0x000004A9,0x00000332,0x00000BB8,0x0000522F,
		0x00000DFD,0x00004349,0x0000B558,0x14FF1644,0x00000000,0x05780578,0x05780578,0x0DAC0613,
		0x001BE0B2,0x00000005,0x00000004,0x00000004,0x00000004,0x00000663,0x00395049,0x0039A4A4,
		0x184516BA,0x10FD0CF2,0x1749170C,0x00020004,0x00020002,0x00640002,0x0AE80002,0x000004E6,
		0x01C20457,0x000004A3,0x00000332,0x00000BD8,0x00005023,0x00000E43,0x00004176,0x0000B4F3,
		0x14D61626,0x00000000,0xDF64020F,0xE0E453DF,0x000003F0,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,
		0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF };
	static const unsigned int p_core6[71] = {
		0x06130DAC,0x06130613,0x06130613,0x06130DAC,0x00000004,0x00000005,0x00000004,0x00000005,
		0x00000004,0x00000691,0x00000004,0x16DA1883,0x0DAC0DAC,0x188317ED,0x00020064,0x00020002,
		0x00020002,0x18B50064,0x000004E6,0x01C20457,0x000004A3,0x00000332,0x0000129C,0x0000522F,
		0x0000161A,0x00004349,0x0000BDD8,0x15181644,0x00000000,0x077C065E,0x058205FC,0x0613073D,
		0x0017D24F,0x00000067,0x00000004,0x00000004,0x00000011,0x00000004,0x000C5E82,0x0014225B,
		0x16C51876,0x11181175,0x18561738,0x00020004,0x00020002,0x00020002,0x0B150064,0x000004E6,
		0x01C20457,0x00000497,0x00000332,0x00001077,0x00005055,0x000013B8,0x000041AA,0x0000BB46,
		0x14EA162B,0x00000000,0xF5E80695,0xF769B505,0x000003F3,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,
		0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF };
	static const unsigned int p_core7[71] = {
		0x05780578,0x05780578,0x06130613,0x0DAC0613,0x00000005,0x00000005,0x00000005,0x00000005,
		0x00000005,0x00000004,0x000006C3,0x185117A2,0x0DAC0578,0x18B51883,0x00020007,0x00020002,
		0x00020002,0x18E70002,0x000004E6,0x01C20457,0x0000049D,0x00000332,0x00000BB8,0x0000522F,
		0x00000DD7,0x00004349,0x0000B5B2,0x15631676,0x00000000,0x06C8096A,0x06C805D3,0x091B0644,
		0x002CA0D4,0x00000005,0x00000005,0x00000005,0x00000005,0x00000175,0x000C7CFA,0x00044770,
		0x17F2174B,0x12710F41,0x182B1809,0x00020002,0x00020002,0x00020002,0x0B620002,0x000004E6,
		0x01C20457,0x0000049D,0x00000332,0x000013AB,0x00005060,0x000017A6,0x000041B9,0x0000BF37,
		0x14FF1633,0x00000000,0x04F5D59E,0x067A9787,0x000003FB,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,
		0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF };
	static const unsigned int p_all[71] = {
		0x0DAC0DAC,0x0DAC0DAC,0x0DAC0DAC,0x0DAC0DAC,0x00000774,0x00000733,0x00000734,0x00000702,
		0x00000750,0x00000723,0x0000074C,0x1FA41F40,0x0DAC0DAC,0x1EAA1F40,0x00640064,0x00640064,
		0x00640064,0x1CE80064,0x000004E6,0x01C20457,0x000004C8,0x00000332,0x00003675,0x0000522F,
		0x000042B5,0x00004349,0x0000ED74,0x156316A8,0x00000000,0x0DAC0DAC,0x0DAC0DAC,0x0DAC0DAC,
		0x0026C0FB,0x000006F3,0x000006A9,0x000006F0,0x000006A8,0x000006DF,0x0025CB15,0x001E88DE,
		0x1FA11EDC,0x15CB151A,0x1E781EEE,0x00640064,0x00640064,0x00640064,0x0D6A0064,0x000004E6,
		0x01C20457,0x000004C2,0x00000332,0x000036C1,0x0000522E,0x000042F4,0x00004348,0x0000EE4E,
		0x152F167E,0x00000000,0x232AEF80,0x24AF1A72,0x000003F9,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,
		0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF };
	unsigned char raw[COPY];
	struct bc250_smu_metrics m;
	unsigned int i;

	/* Rest (idle). */
	unpack_words(raw, p_rest, 71u);
	CHECK(bc250_smu_metrics_detect(raw, sizeof(raw)) == STOCK);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_count == 8u && m.core_clk_valid_mask == 0xFFu && m.core_power_valid_mask == 0xFEu);
	CHECK(m.core_temp_valid_mask == 0x30u && m.l3_clk_valid_mask == 0x3u && m.l3_temp_valid_mask == 0x3u);
	CHECK(m.core_c0_valid_mask == 0x7Fu && m.clock_lost == 1u && (m.scalar_valid_mask & BC250_SMU_VALID_GFX_MHZ) == 0u);
	CHECK(m.gfx_cc == 6100u && m.cpu_cc == 5700u && m.l3_mhz[0] == 1400u && m.l3_mhz[1] == 1400u);
	CHECK(m.core_mw[0] == 0u && m.core_c0[7] == 0u);

	/* Core 0 loaded: core_mhz[0]==3500, core_mw[0] lost (0), c0[0]==100, l3_mhz[0]==3500, l3_cc[0]==6225 -> cpu_cc==6225. */
	unpack_words(raw, p_core0, 71u);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_mhz[0] == 3500u && m.core_mw[0] == 0u && (m.core_power_valid_mask & 1u) == 0u);
	CHECK(m.core_c0[0] == 100u && m.l3_mhz[0] == 3500u && m.l3_mhz[1] == 1400u);
	CHECK(m.l3_cc[0] == 6225u && m.l3_cc[1] == 5675u && m.cpu_cc == 6225u && m.gfx_cc == 6300u);

	/* Core 1 loaded: core_mhz[1]==3500, core_mw[1]==1755, c0[1]==100, l3_cc[0]==6100 -> cpu_cc==6100. */
	unpack_words(raw, p_core1, 71u);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_mhz[1] == 3500u && m.core_mw[1] == 1755u && m.core_c0[1] == 100u);
	CHECK(m.l3_cc[0] == 6100u && m.cpu_cc == 6100u);

	/* Core 4 loaded: core_mhz[4]==3500, core_mw[4]==1662, c0[4]==100, core_cc[4]==6425 jumps -> cpu_cc==6425. */
	unpack_words(raw, p_core4, 71u);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_mhz[4] == 3500u && m.core_mw[4] == 1662u && m.core_c0[4] == 100u);
	CHECK(m.core_cc[4] == 6425u && m.core_cc[5] == 5725u && m.l3_mhz[1] == 3500u && m.l3_cc[1] == 6075u);
	CHECK(m.cpu_cc == 6425u);

	/* Core 5 loaded: core_mhz[5]==3500, core_mw[5]==1717, c0[5]==100, core_cc[5]==6275 jumps -> cpu_cc==6275. */
	unpack_words(raw, p_core5, 71u);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_mhz[5] == 3500u && m.core_mw[5] == 1717u && m.core_c0[5] == 100u);
	CHECK(m.core_cc[4] == 5850u && m.core_cc[5] == 6275u && m.l3_mhz[1] == 3500u && m.cpu_cc == 6275u);

	/* Core 6 loaded: core_mhz[6]==3500 (@12), core_mw[6]==1681 (@36), c0[6]==100 (@68), l3_cc[1]==6275. */
	unpack_words(raw, p_core6, 71u);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_mhz[6] == 3500u && m.core_mw[6] == 1681u && m.core_c0[6] == 100u);
	CHECK(m.l3_mhz[0] == 3500u && m.l3_mhz[1] == 3500u && m.l3_cc[1] == 6275u && m.cpu_cc == 6275u);
	CHECK(m.clock_lost == 1u && m.gfx_mhz == 0u && m.gfx_cc == 6325u);

	/* Core 7 loaded: core_mhz[7]==3500 (@14), core_mw[7]==1731 (@40), c0[7] lost (0), l3_cc[1]==6325 -> cpu_cc==6325. */
	unpack_words(raw, p_core7, 71u);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_mhz[7] == 3500u && m.core_mw[7] == 1731u);
	CHECK(m.core_c0_valid_mask == 0x7Fu && m.core_c0[7] == 0u);
	CHECK(m.l3_mhz[0] == 1400u && m.l3_mhz[1] == 3500u && m.l3_cc[1] == 6325u && m.cpu_cc == 6325u);

	/* All 8 cores loaded: all 8 clocks 3500, CorePower[1..7] ~1800-1900 mW, C0[0..6]==100, cpu_cc==8100. */
	unpack_words(raw, p_all, 71u);
	CHECK(bc250_smu_metrics_parse_ex(raw, sizeof(raw), STOCK, 8u, &m) == BC250_SMU_METRICS_PARSE_OK);
	CHECK(m.core_count == 8u && m.core_clk_valid_mask == 0xFFu && m.cpu_mhz == 3500u);
	for (i = 0; i < 8u; i++) CHECK(m.core_mhz[i] == 3500u);
	CHECK(m.core_power_valid_mask == 0xFEu && m.core_mw[0] == 0u);
	CHECK(m.core_mw[1] == 1908u && m.core_mw[2] == 1843u && m.core_mw[3] == 1844u && m.core_mw[4] == 1794u);
	CHECK(m.core_mw[5] == 1872u && m.core_mw[6] == 1827u && m.core_mw[7] == 1868u);
	CHECK(m.core_c0_valid_mask == 0x7Fu && m.cpu_c0_valid == 1u && m.cpu_c0_permille == 1000u && m.core_c0[7] == 0u);
	for (i = 0; i < 7u; i++) CHECK(m.core_c0[i] == 100u);
	CHECK(m.core_cc[4] == 8000u && m.core_cc[5] == 8100u && m.l3_cc[0] == 8000u && m.l3_cc[1] == 7850u);
	CHECK(m.cpu_cc == 8100u && m.l3_mhz[0] == 3500u && m.l3_mhz[1] == 3500u);
	CHECK(m.clock_lost == 1u && m.gfx_mhz == 0u && m.gfx_cc == 7400u && m.socket_mw == 60788u && m.socket_avg_mw == 61006u);
}

int main(void)
{
	layout();
	messages();
	page();
	decode();
	plausibility();
	eight_core();
	c0_residency();
	extended_fields();
	real_linux_captures();
	real_unita_8core_phases();
	detect();
	latch();
	reader();
	report();
	printf("SMU metrics policy: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
