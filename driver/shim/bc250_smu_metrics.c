/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * The SMU metrics table: the allowlist of its three messages, the decode of one table in either layout, the layout
 * detection and latch, and the reader's rules.
 * Contract and sources: include/bc250_smu_metrics.h. Pure: no OS call, so driver/shim/test/smu_metrics_test.c
 * drives exactly what the miniport drives (driver/shim/test/run_smu_metrics.ps1).
 */
#include <string.h>
#include "bc250_smu_metrics.h"

#define TOP_WINDOW 0x200000ull  /* the carve-out's top 2 MB: bc250kmd.h BC250_VRAM_GART_BELOW */

enum stock_core_trust {
	STOCK_TRUST_ALL = 0,
	STOCK_TRUST_8C_OVERWRITE = 1,
	STOCK_TRUST_UNKNOWN = 2
};

int bc250_smu_metrics_message_allowed(unsigned int message, unsigned int parameter, unsigned long long table_mc)
{
	if (table_mc == 0 || (table_mc & (BC250_SMU_METRICS_PAGE - 1u)) != 0)
		return 0;
	switch (message) {
	case BC250_SMU_METRICS_MSG_ADDR_HIGH:
		return parameter == (unsigned int)(table_mc >> 32);
	case BC250_SMU_METRICS_MSG_ADDR_LOW:
		return parameter == (unsigned int)(table_mc & 0xFFFFFFFFull);
	case BC250_SMU_METRICS_MSG_TRANSFER:
		return parameter == BC250_SMU_METRICS_TABLE_ID;
	default:
		return 0;
	}
}

int bc250_smu_metrics_table_allowed(unsigned long long table_mc, unsigned long long vram_mc,
				    unsigned long long vram_len)
{
	unsigned long long end;
	if (table_mc == 0 || (table_mc & (BC250_SMU_METRICS_PAGE - 1u)) != 0)
		return 0;
	if (vram_len < TOP_WINDOW || vram_mc + vram_len < vram_mc)
		return 0;
	end = vram_mc + vram_len;
	if (table_mc < end - TOP_WINDOW || table_mc > end - BC250_SMU_METRICS_PAGE)
		return 0;
	return 1;
}

static unsigned int u16_at(const unsigned char *raw, unsigned int offset)
{
	return (unsigned int)raw[offset] | (unsigned int)raw[offset + 1] << 8;
}

static unsigned int u32_at(const unsigned char *raw, unsigned int offset)
{
	return u16_at(raw, offset) | u16_at(raw, offset + 2) << 16;
}

static int valid_temp_cc(unsigned int v)
{
	return v >= 1u && v <= BC250_SMU_METRICS_MAX_CC;
}

static int valid_clk_mhz(unsigned int v)
{
	return v != 0xFFFFu && v <= BC250_SMU_METRICS_MAX_CLK_MHZ;
}

static int valid_mw(unsigned int v)
{
	return v != 0xFFFFFFFFu && v <= BC250_SMU_METRICS_MAX_MW;
}

static int valid_ma(unsigned int v)
{
	return v != 0xFFFFFFFFu && v <= BC250_SMU_METRICS_MAX_MA;
}

/* The offsets one decode needs. Index: enum bc250_smu_metrics_layout. */
struct layout {
	unsigned int bytes, half, core_count;
	unsigned int core_clk, core_power, core_temp, l3_clk, l3_temp, c0;
	unsigned int gfxclk, gfx_temp, socclk, vclk, dclk, memclk;
	unsigned int voltage, current, power, socket, soc_temp, edge_temp, throttler, spare, accnt;
};

static const struct layout layouts[BC250_SMU_METRICS_LAYOUT_COUNT] = {
	{ 0 },
	{ BC250_SMU_METRICS_BYTES, BC250_SMU_METRICS_HALF, 6u,
	  BC250_SMU_METRICS_OFF_CORE_CLK, BC250_SMU_METRICS_OFF_CORE_POWER, BC250_SMU_METRICS_OFF_CORE_TEMP,
	  BC250_SMU_METRICS_OFF_L3_CLK, BC250_SMU_METRICS_OFF_L3_TEMP, BC250_SMU_METRICS_OFF_C0,
	  BC250_SMU_METRICS_OFF_GFXCLK, BC250_SMU_METRICS_OFF_GFX_TEMP,
	  BC250_SMU_METRICS_OFF_SOCCLK, BC250_SMU_METRICS_OFF_VCLK,
	  BC250_SMU_METRICS_OFF_DCLK, BC250_SMU_METRICS_OFF_MEMCLK,
	  BC250_SMU_METRICS_OFF_VOLTAGE, BC250_SMU_METRICS_OFF_CURRENT, BC250_SMU_METRICS_OFF_POWER,
	  BC250_SMU_METRICS_OFF_SOCKET, BC250_SMU_METRICS_OFF_SOC_TEMP, BC250_SMU_METRICS_OFF_EDGE_TEMP,
	  BC250_SMU_METRICS_OFF_THROTTLER, BC250_SMU_METRICS_OFF_SPARE, BC250_SMU_METRICS_OFF_ACCNT },
	{ BC250_SMU_METRICS_8C_BYTES, BC250_SMU_METRICS_8C_HALF, 8u,
	  BC250_SMU_METRICS_8C_OFF_CORE_CLK, BC250_SMU_METRICS_8C_OFF_CORE_POWER, BC250_SMU_METRICS_8C_OFF_CORE_TEMP,
	  BC250_SMU_METRICS_8C_OFF_L3_CLK, BC250_SMU_METRICS_8C_OFF_L3_TEMP, BC250_SMU_METRICS_8C_OFF_C0,
	  BC250_SMU_METRICS_8C_OFF_GFXCLK, BC250_SMU_METRICS_8C_OFF_GFX_TEMP,
	  BC250_SMU_METRICS_8C_OFF_SOCCLK, BC250_SMU_METRICS_8C_OFF_VCLK,
	  BC250_SMU_METRICS_8C_OFF_DCLK, BC250_SMU_METRICS_8C_OFF_MEMCLK,
	  BC250_SMU_METRICS_8C_OFF_VOLTAGE, BC250_SMU_METRICS_8C_OFF_CURRENT, BC250_SMU_METRICS_8C_OFF_POWER,
	  BC250_SMU_METRICS_8C_OFF_SOCKET, BC250_SMU_METRICS_8C_OFF_SOC_TEMP, BC250_SMU_METRICS_8C_OFF_EDGE_TEMP,
	  BC250_SMU_METRICS_8C_OFF_THROTTLER, BC250_SMU_METRICS_8C_OFF_SPARE, BC250_SMU_METRICS_8C_OFF_ACCNT },
};

static const struct layout *layout_of(unsigned int layout)
{
	if (layout != BC250_SMU_METRICS_LAYOUT_STOCK && layout != BC250_SMU_METRICS_LAYOUT_8CORE)
		return NULL;
	return &layouts[layout];
}

unsigned int bc250_smu_metrics_detect(const unsigned char *raw, unsigned int length)
{
	unsigned int i;
	if (raw == NULL || length < BC250_SMU_METRICS_COPY_BYTES)
		return BC250_SMU_METRICS_LAYOUT_AUTO;
	for (i = BC250_SMU_METRICS_BYTES; i < BC250_SMU_METRICS_COPY_BYTES; i++)
		if (raw[i] != BC250_SMU_METRICS_POISON)
			return BC250_SMU_METRICS_LAYOUT_8CORE;
	return BC250_SMU_METRICS_LAYOUT_STOCK;
}

unsigned int bc250_smu_metrics_marker(const unsigned char *raw, unsigned int length, unsigned int layout)
{
	const struct layout *l = layout_of(layout);
	unsigned int i, mask = 0;
	if (raw == NULL || l == NULL || length < l->bytes)
		return 0;
	for (i = 0; i < 4u; i++) {
		unsigned int offset = l->spare + (i / 2u) * l->half + i % 2u;
		if (raw[offset] == 0x67u)
			mask |= 1u << i;
	}
	return mask;
}

static enum bc250_smu_metrics_parse parse_core_scalars(const unsigned char *raw, unsigned int layout,
						       const struct layout *l, struct bc250_smu_metrics *m)
{
	m->socket_mw = u32_at(raw, l->socket);
	m->socket_avg_mw = u32_at(raw, l->half + l->socket);
	m->soc_mw = u32_at(raw, l->power);
	m->gfx_mw = u32_at(raw, l->power + 4u);
	m->soc_mv = u32_at(raw, l->voltage);
	m->gfx_mv = u32_at(raw, l->voltage + 4u);
	m->gfx_mhz = u16_at(raw, l->gfxclk);
	m->gfx_cc = u16_at(raw, l->gfx_temp);
	m->soc_cc = u16_at(raw, l->soc_temp);
	m->throttler = u16_at(raw, l->throttler);
	/* A complete poison field is not a measurement. Include every required field, including the opaque
	 * throttler word. A single 0xFF byte can occur in a valid value, so do not reject individual bytes. */
	if (m->socket_mw == 0xFFFFFFFFu || m->socket_avg_mw == 0xFFFFFFFFu || m->gfx_mv == 0xFFFFFFFFu ||
	    m->soc_mv == 0xFFFFFFFFu || m->gfx_mw == 0xFFFFFFFFu || m->soc_mw == 0xFFFFFFFFu ||
	    m->gfx_mhz == 0xFFFFu || m->gfx_cc == 0xFFFFu || m->soc_cc == 0xFFFFu || m->throttler == 0xFFFFu)
		return BC250_SMU_METRICS_PARSE_UNWRITTEN;
	/* BD-148: C0Residency ends directly before GfxclkFrequency. Two percentages in clock+temp imply
	 * <=100 MHz AND <=1 C, which is a refusal signature in both layouts. */
	if (m->gfx_mhz <= BC250_SMU_METRICS_MAX_RESIDENCY && m->gfx_cc <= BC250_SMU_METRICS_MAX_RESIDENCY)
		return BC250_SMU_METRICS_PARSE_CORE_OVERFLOW;
	/* BD-368: stock 244-byte table written on an unlocked 8-core board puts C0Residency[6] in GfxclkFrequency
	 * while GfxTemperature and every field after it remain valid. */
	m->clock_lost = 0u;
	if (layout == BC250_SMU_METRICS_LAYOUT_STOCK && m->gfx_mhz != 0u &&
	    m->gfx_mhz <= BC250_SMU_METRICS_MAX_RESIDENCY) {
		m->gfx_mhz = 0u;
		m->clock_lost = 1u;
	}
	if (m->gfx_mhz != 0u && (m->gfx_mhz < BC250_SMU_METRICS_MIN_GFX_MHZ ||
	    m->gfx_mhz > BC250_SMU_METRICS_MAX_GFX_MHZ))
		return BC250_SMU_METRICS_PARSE_CLOCK;
	if (m->socket_mw > BC250_SMU_METRICS_MAX_MW || m->socket_avg_mw > BC250_SMU_METRICS_MAX_MW ||
	    m->gfx_mw > BC250_SMU_METRICS_MAX_MW || m->soc_mw > BC250_SMU_METRICS_MAX_MW ||
	    m->gfx_mv > BC250_SMU_METRICS_MAX_GFX_MV || m->soc_mv > BC250_SMU_METRICS_MAX_SOC_MV ||
	    m->gfx_cc > BC250_SMU_METRICS_MAX_CC || m->soc_cc > BC250_SMU_METRICS_MAX_CC)
		return BC250_SMU_METRICS_PARSE_RANGE;
	if (m->socket_mw == 0u || m->socket_avg_mw == 0u)
		return BC250_SMU_METRICS_PARSE_ZERO_POWER;
	m->scalar_valid_mask |= BC250_SMU_VALID_SOCKET_MW | BC250_SMU_VALID_SOCKET_AVG_MW |
				BC250_SMU_VALID_GFX_MW | BC250_SMU_VALID_SOC_MW |
				BC250_SMU_VALID_GFX_MV | BC250_SMU_VALID_SOC_MV |
				BC250_SMU_VALID_THROTTLER;
	if (!m->clock_lost)
		m->scalar_valid_mask |= BC250_SMU_VALID_GFX_MHZ;
	if (valid_temp_cc(m->gfx_cc))
		m->scalar_valid_mask |= BC250_SMU_VALID_GFX_CC;
	if (valid_temp_cc(m->soc_cc))
		m->scalar_valid_mask |= BC250_SMU_VALID_SOC_CC;
	return BC250_SMU_METRICS_PARSE_OK;
}

static void parse_extra_scalars(const unsigned char *raw, const struct layout *l, struct bc250_smu_metrics *m)
{
	unsigned int v;
	v = u32_at(raw, l->current);
	if (valid_ma(v)) { m->soc_ma = v; m->scalar_valid_mask |= BC250_SMU_VALID_SOC_MA; }
	v = u32_at(raw, l->current + 4u);
	if (valid_ma(v)) { m->gfx_ma = v; m->scalar_valid_mask |= BC250_SMU_VALID_GFX_MA; }
	v = u16_at(raw, l->socclk);
	if (valid_clk_mhz(v)) { m->socclk_mhz = v; m->scalar_valid_mask |= BC250_SMU_VALID_SOCCLK_MHZ; }
	v = u16_at(raw, l->vclk);
	if (valid_clk_mhz(v)) { m->vclk_mhz = v; m->scalar_valid_mask |= BC250_SMU_VALID_VCLK_MHZ; }
	v = u16_at(raw, l->dclk);
	if (valid_clk_mhz(v)) { m->dclk_mhz = v; m->scalar_valid_mask |= BC250_SMU_VALID_DCLK_MHZ; }
	v = u16_at(raw, l->memclk);
	if (valid_clk_mhz(v)) { m->memclk_mhz = v; m->scalar_valid_mask |= BC250_SMU_VALID_MEMCLK_MHZ; }
	v = u16_at(raw, l->edge_temp);
	if (valid_temp_cc(v)) { m->edge_cc = v; m->scalar_valid_mask |= BC250_SMU_VALID_EDGE_CC; }
	v = u32_at(raw, l->accnt);
	if (v != 0xFFFFFFFFu) { m->accnt = v; m->scalar_valid_mask |= BC250_SMU_VALID_ACCNT; }
}

static int is_stock_8c_overrun(const unsigned char *raw, unsigned int layout,
			       const struct layout *l, const struct bc250_smu_metrics *m)
{
	unsigned int cp0;
	if (layout != BC250_SMU_METRICS_LAYOUT_STOCK)
		return 0;
	if (m->clock_lost != 0u)
		return 1;
	if (m->gfx_mhz != 0u)
		return 0;
	cp0 = u32_at(raw, l->core_power);
	return cp0 != 0xFFFFFFFFu && cp0 > BC250_SMU_METRICS_MAX_MW &&
	       valid_clk_mhz(cp0 & 0xFFFFu) && valid_clk_mhz(cp0 >> 16);
}

static unsigned int stock_trust_mode(unsigned int layout, unsigned int active_cores, int overrun_seen)
{
	if (layout == BC250_SMU_METRICS_LAYOUT_8CORE)
		return STOCK_TRUST_ALL;
	if (active_cores == 8u)
		return STOCK_TRUST_8C_OVERWRITE;
	if (active_cores == 6u)
		return overrun_seen ? STOCK_TRUST_8C_OVERWRITE : STOCK_TRUST_ALL;
	return STOCK_TRUST_UNKNOWN;
}

static void parse_core_clocks_and_power(const unsigned char *raw, const struct layout *l,
					unsigned int trust, struct bc250_smu_metrics *m)
{
	unsigned int i, max_clk = 0u;
	for (i = 0u; i < m->core_count; i++) {
		unsigned int clk = u16_at(raw, l->core_clk + i * 2u);
		unsigned int mw = u32_at(raw, l->core_power + i * 4u);
		if (valid_clk_mhz(clk)) {
			m->core_mhz[i] = clk;
			m->core_clk_valid_mask |= 1u << i;
			if (clk > max_clk)
				max_clk = clk;
		}
		if ((i > 0u || trust == STOCK_TRUST_ALL) && valid_mw(mw)) {
			m->core_mw[i] = mw;
			m->core_power_valid_mask |= 1u << i;
		}
	}
	if (trust != STOCK_TRUST_UNKNOWN && m->core_clk_valid_mask != 0u) {
		m->cpu_mhz = max_clk;
		m->cpu_clk_valid = 1u;
		m->scalar_valid_mask |= BC250_SMU_VALID_CPU_MHZ;
	}
}

static void parse_core_temps_and_c0(const unsigned char *raw, const struct layout *l,
				    unsigned int trust, struct bc250_smu_metrics *m)
{
	unsigned int i, sum = 0u, valid_c0 = 0u;
	unsigned int c0_slots = (trust == STOCK_TRUST_8C_OVERWRITE) ? 7u : l->core_count;
	for (i = 0u; i < l->core_count; i++) {
		unsigned int cc = u16_at(raw, l->core_temp + i * 2u);
		int temp_trusted = (trust == STOCK_TRUST_ALL) ||
				   (trust == STOCK_TRUST_8C_OVERWRITE && (i == 4u || i == 5u));
		if (temp_trusted && valid_temp_cc(cc)) {
			m->core_cc[i] = cc;
			m->core_temp_valid_mask |= 1u << i;
		}
	}
	for (i = 0u; i < c0_slots; i++) {
		unsigned int c0 = u16_at(raw, l->c0 + i * 2u);
		if (c0 <= BC250_SMU_METRICS_MAX_RESIDENCY) {
			m->core_c0[i] = c0;
			m->core_c0_valid_mask |= 1u << i;
			sum += c0;
			valid_c0++;
		}
	}
	if (valid_c0 > 0u) {
		unsigned int pm = (sum * 10u + valid_c0 / 2u) / valid_c0;
		m->cpu_c0_permille = pm > 1000u ? 1000u : pm;
		m->cpu_c0_valid = 1u;
		m->scalar_valid_mask |= BC250_SMU_VALID_CPU_C0;
	}
}

static void parse_l3_arrays(const unsigned char *raw, const struct layout *l,
			    unsigned int trust, struct bc250_smu_metrics *m)
{
	unsigned int i;
	for (i = 0u; i < BC250_SMU_METRICS_L3_COUNT; i++) {
		unsigned int clk = u16_at(raw, l->l3_clk + i * 2u);
		unsigned int cc = u16_at(raw, l->l3_temp + i * 2u);
		if (trust != STOCK_TRUST_UNKNOWN && valid_clk_mhz(clk)) {
			m->l3_mhz[i] = clk;
			m->l3_clk_valid_mask |= 1u << i;
		}
		if (valid_temp_cc(cc)) {
			m->l3_cc[i] = cc;
			m->l3_temp_valid_mask |= 1u << i;
		}
	}
}

static void derive_cpu_temp(unsigned int trust, struct bc250_smu_metrics *m)
{
	unsigned int i, max_temp = 0u;
	int found = 0;
	if (trust == STOCK_TRUST_UNKNOWN)
		return;
	for (i = 0u; i < BC250_SMU_METRICS_MAX_CORES; i++) {
		if ((m->core_temp_valid_mask & (1u << i)) != 0u && m->core_cc[i] > max_temp) {
			max_temp = m->core_cc[i];
			found = 1;
		}
	}
	for (i = 0u; i < BC250_SMU_METRICS_L3_COUNT; i++) {
		if ((m->l3_temp_valid_mask & (1u << i)) != 0u && m->l3_cc[i] > max_temp) {
			max_temp = m->l3_cc[i];
			found = 1;
		}
	}
	if (found) {
		m->cpu_cc = max_temp;
		m->cpu_temp_valid = 1u;
		m->scalar_valid_mask |= BC250_SMU_VALID_CPU_CC;
	}
}

enum bc250_smu_metrics_parse bc250_smu_metrics_parse_ex(const unsigned char *raw, unsigned int length,
							unsigned int layout, unsigned int active_cores,
							struct bc250_smu_metrics *out)
{
	const struct layout *l = layout_of(layout);
	struct bc250_smu_metrics m;
	enum bc250_smu_metrics_parse rc;
	unsigned int trust;
	int overrun_seen;

	memset(out, 0, sizeof(*out));
	if (l == NULL)
		return BC250_SMU_METRICS_PARSE_LAYOUT;
	if (raw == NULL || length < l->bytes)
		return BC250_SMU_METRICS_PARSE_SHORT;

	memset(&m, 0, sizeof(m));
	rc = parse_core_scalars(raw, layout, l, &m);
	if (rc != BC250_SMU_METRICS_PARSE_OK)
		return rc;

	overrun_seen = is_stock_8c_overrun(raw, layout, l, &m);
	trust = stock_trust_mode(layout, active_cores, overrun_seen);
	m.core_count = (trust == STOCK_TRUST_8C_OVERWRITE) ? BC250_SMU_METRICS_MAX_CORES : l->core_count;
	if (trust == STOCK_TRUST_8C_OVERWRITE || (trust == STOCK_TRUST_UNKNOWN && overrun_seen)) {
		m.clock_lost = 1u;
		m.gfx_mhz = 0u;
		m.scalar_valid_mask &= ~BC250_SMU_VALID_GFX_MHZ;
	} else if (trust == STOCK_TRUST_UNKNOWN && m.gfx_mhz == 0u) {
		m.scalar_valid_mask &= ~BC250_SMU_VALID_GFX_MHZ;
	}
	parse_extra_scalars(raw, l, &m);
	parse_core_clocks_and_power(raw, l, trust, &m);
	parse_core_temps_and_c0(raw, l, trust, &m);
	parse_l3_arrays(raw, l, trust, &m);
	derive_cpu_temp(trust, &m);

	*out = m;
	return BC250_SMU_METRICS_PARSE_OK;
}

enum bc250_smu_metrics_parse bc250_smu_metrics_parse(const unsigned char *raw, unsigned int length,
						     unsigned int layout, struct bc250_smu_metrics *out)
{
	return bc250_smu_metrics_parse_ex(raw, length, layout, 0u, out);
}

void bc250_smu_metrics_reader_init(struct bc250_smu_metrics_reader *r, int enabled, int table_ok,
				   int refused_this_boot, unsigned int layout_setting)
{
	memset(r, 0, sizeof(*r));
	if (layout_of(layout_setting) != NULL) {
		r->layout = layout_setting;
		r->layout_forced = 1;
	}
	if (!enabled)
		r->state = BC250_SMU_METRICS_STATE_OFF;
	else if (refused_this_boot)
		r->state = BC250_SMU_METRICS_STATE_REFUSED;
	else if (!table_ok)
		r->state = BC250_SMU_METRICS_STATE_NO_TABLE;
	else
		r->state = BC250_SMU_METRICS_STATE_WAITING;
}

void bc250_smu_metrics_reader_set_cores(struct bc250_smu_metrics_reader *r, unsigned int active_cores)
{
	if (r != NULL)
		r->active_cores = active_cores;
}

int bc250_smu_metrics_due(const struct bc250_smu_metrics_reader *r, unsigned long long now_ms)
{
	if (r->state != BC250_SMU_METRICS_STATE_WAITING && r->state != BC250_SMU_METRICS_STATE_OK)
		return 0;
	return now_ms >= r->next_ms;
}

int bc250_smu_metrics_record(struct bc250_smu_metrics_reader *r, unsigned long long now_ms, int status,
			     const unsigned char *raw, unsigned int length)
{
	struct bc250_smu_metrics m;
	enum bc250_smu_metrics_parse parse;
	unsigned int layout;
	const struct layout *l;
	if (r->state != BC250_SMU_METRICS_STATE_WAITING && r->state != BC250_SMU_METRICS_STATE_OK)
		return 0;
	r->next_ms = now_ms + BC250_SMU_METRICS_PERIOD_MS;
	r->last_status = status;
	if (status == BC250_SMU_METRICS_OFFLINE)
		return 0;       /* nothing was sent: a power transition or a stop is under way */
	if (status != 0) {
		/* The firmware refused, did not answer within the transport's bound, or the allowlist said no. None of
		 * them gets better by asking again, and a timeout costs the governor its bound every time. */
		r->failures++;
		r->state = BC250_SMU_METRICS_STATE_REFUSED;
		return 1;
	}
	/* The whole window or nothing: without the tail the layout is unknown, and a forced layout reads it too. */
	memset(&m, 0, sizeof(m));
	r->last_tail = bc250_smu_metrics_detect(raw, length);
	layout = r->layout != BC250_SMU_METRICS_LAYOUT_AUTO ? r->layout : r->last_tail;
	if (r->last_tail == BC250_SMU_METRICS_LAYOUT_AUTO)
		parse = BC250_SMU_METRICS_PARSE_SHORT;
	else if (!r->layout_forced && r->layout != BC250_SMU_METRICS_LAYOUT_AUTO && r->last_tail != r->layout)
		parse = BC250_SMU_METRICS_PARSE_LAYOUT;
	else
		parse = bc250_smu_metrics_parse_ex(raw, length, layout, r->active_cores, &m);
	r->last_parse = (unsigned int)parse;
	r->marker_mask = bc250_smu_metrics_marker(raw, length, layout);
	l = layout_of(layout);
	r->spare_bytes = raw != NULL && l != NULL && length >= l->bytes ?
		u16_at(raw, l->spare) | (u16_at(raw, l->half + l->spare) << 16) : 0u;
	if (parse != BC250_SMU_METRICS_PARSE_OK) {
		if (r->rejected_tables != 0xFFFFFFFFu)
			r->rejected_tables++;
		r->last_reject = (unsigned int)parse;
		r->layout_run = 0;
	}
	if (parse == BC250_SMU_METRICS_PARSE_ZERO_POWER) {
		r->failures++;  /* counted, but not toward the bad-table limit: the next table is usually whole */
		return 0;
	}
	if (parse != BC250_SMU_METRICS_PARSE_OK) {
		r->failures++;
		if (++r->bad_in_row >= BC250_SMU_METRICS_BAD_LIMIT)
			r->state = BC250_SMU_METRICS_STATE_BAD_TABLE;
		return 0;
	}
	r->bad_in_row = 0;
	if (r->layout == BC250_SMU_METRICS_LAYOUT_AUTO) {
		if (r->layout_run != 0 && r->layout_candidate == layout) {
			r->layout_run++;
		} else {
			r->layout_candidate = layout;
			r->layout_run = 1;
		}
		if (r->layout_run < BC250_SMU_METRICS_LATCH_TABLES)
			return 0;       /* a good table, not published: the layout is not latched yet */
		r->layout = layout;
	}
	r->reads++;
	if (m.clock_lost && r->clock_lost_tables != 0xFFFFFFFFu)
		r->clock_lost_tables++;
	r->last = m;
	r->has_last = 1;
	r->last_ok_ms = now_ms;
	r->state = BC250_SMU_METRICS_STATE_OK;
	return 0;
}

int bc250_smu_metrics_fresh(const struct bc250_smu_metrics_reader *r, unsigned long long now_ms)
{
	return r->state == BC250_SMU_METRICS_STATE_OK && r->has_last && now_ms >= r->last_ok_ms &&
	       now_ms - r->last_ok_ms <= BC250_SMU_METRICS_FRESH_MS;
}

unsigned int bc250_smu_metrics_age_ms(const struct bc250_smu_metrics_reader *r, unsigned long long now_ms)
{
	unsigned long long age;
	if (!r->has_last || now_ms < r->last_ok_ms)
		return 0;
	age = now_ms - r->last_ok_ms;
	return age > 0xFFFFFFFFull ? 0xFFFFFFFFu : (unsigned int)age;
}
