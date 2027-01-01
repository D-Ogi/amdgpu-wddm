/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/nagi_telemetry_phoenix.h - pure-C, WDK-free Phoenix (SMU 13.0.4) Escape 41
 * telemetry serializer.
 *
 * Converts spin-lock-copied snapshots (direct SMU clocks, full 160-byte SMU metrics table,
 * VRAM total) into the card-neutral Escape 41 wire format (driver/contract/nagi_telemetry.h).
 * Compiles on MSVC and clang-cl without WDK or nagi_phoenix.lib. Zero hardware I/O.
 */
#ifndef NAGI_TELEMETRY_PHOENIX_H
#define NAGI_TELEMETRY_PHOENIX_H

#include "../contract/nagi_telemetry.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Exact 4000 ms (40,000,000 x 100 ns) TTL matching BC250_SENSOR_TTL_100NS. */
#define NAGI_PHX_TELEM_TTL_100NS 40000000ull
#define NAGI_PHX_ESCAPE_STATUS_DONE 0u

/* Direct clock validity mask bits. */
#define NAGI_PHX_TELEM_CLK_GFX_VALID  (1u << 0)
#define NAGI_PHX_TELEM_CLK_FCLK_VALID (1u << 1)

/* Explicit feature provenance bitmask: only silicon-verified metric groups are emitted.
 * Phase 1 enables ONLY DIRECT_CLOCKS | TABLE_T1_VERIFIED (23 entries total with VRAM_TOTAL).
 * Phase 2 bits stay zero until verified against a live 160-byte raw dump on hardware. */
#define NAGI_PHX_FEAT_DIRECT_CLOCKS     (1u << 0)
#define NAGI_PHX_FEAT_TABLE_T1_VERIFIED (1u << 1)
#define NAGI_PHX_FEAT_RAIL_VOLT_CURR    (1u << 2)
#define NAGI_PHX_FEAT_CORES_AND_L3      (1u << 3)
#define NAGI_PHX_FEAT_EXTRA_TEMPS       (1u << 4)
#define NAGI_PHX_FEAT_TDC_EDC_LIMITS    (1u << 5)
#define NAGI_PHX_FEAT_TABLE_AVERAGES    (1u << 6)
#define NAGI_PHX_FEAT_LEGION_GO_PHASE1  (NAGI_PHX_FEAT_DIRECT_CLOCKS | NAGI_PHX_FEAT_TABLE_T1_VERIFIED)

/* Pure-C 160-byte mirror of SMU 13.0.4 SmuMetrics_t (zero WDK or nagi_phoenix_api.h dependency).
 * Rail polarity on Phoenix is [0] = VDDCR_VDD (GFX), [1] = VDDCR_SOC (SOC). */
struct nagi_phx_telemetry_table {
    nagi_telemetry_u16 gfxclk_mhz;
    nagi_telemetry_u16 socclk_mhz;
    nagi_telemetry_u16 vclk_mhz;
    nagi_telemetry_u16 dclk_mhz;
    nagi_telemetry_u16 memclk_mhz;
    nagi_telemetry_u16 spare;
    nagi_telemetry_u16 gfx_activity_centi;
    nagi_telemetry_u16 uvd_activity_centi;
    nagi_telemetry_u16 voltage_mv[2];
    nagi_telemetry_u16 current_ma[2];
    nagi_telemetry_u16 power_mw[2];
    nagi_telemetry_u16 core_frequency_mhz[8];
    nagi_telemetry_u16 core_power_mw[8];
    nagi_telemetry_u16 core_temperature_centi_c[8];
    nagi_telemetry_u16 l3_frequency_mhz;
    nagi_telemetry_u16 l3_temperature_centi_c;
    nagi_telemetry_u16 gfx_temp_centi_c;
    nagi_telemetry_u16 soc_temp_centi_c;
    nagi_telemetry_u16 throttler_status;
    nagi_telemetry_u16 current_socket_power_mw;
    nagi_telemetry_u16 stapm_opn_limit_w;
    nagi_telemetry_u16 stapm_current_limit_w;
    nagi_telemetry_u32 apu_power_mw;
    nagi_telemetry_u32 dgpu_power_mw;
    nagi_telemetry_u16 vdd_tdc_value_ma;
    nagi_telemetry_u16 soc_tdc_value_ma;
    nagi_telemetry_u16 vdd_edc_value_ma;
    nagi_telemetry_u16 soc_edc_value_ma;
    nagi_telemetry_u16 infra_cpu_max_freq_mhz;
    nagi_telemetry_u16 infra_gfx_max_freq_mhz;
    nagi_telemetry_u16 skin_temp_centi_c;
    nagi_telemetry_u16 device_state;
    nagi_telemetry_u16 cur_temp_centi_c;
    nagi_telemetry_u16 filter_alpha_value;
    nagi_telemetry_u16 avg_gfxclk_mhz;
    nagi_telemetry_u16 avg_fclk_mhz;
    nagi_telemetry_u16 avg_gfx_activity_centi;
    nagi_telemetry_u16 avg_socclk_mhz;
    nagi_telemetry_u16 avg_vclk_mhz;
    nagi_telemetry_u16 avg_vcn_activity_centi;
    nagi_telemetry_u16 avg_dram_reads;
    nagi_telemetry_u16 avg_dram_writes;
    nagi_telemetry_u16 avg_socket_power_mw;
    nagi_telemetry_u16 avg_core_power_mw;
    nagi_telemetry_u16 avg_core_c0_residency[8];
    nagi_telemetry_u32 metrics_counter;
};

typedef char nagi_phx_telem_chk_tbl[(sizeof(struct nagi_phx_telemetry_table) == 160u) ? 1 : -1];

struct nagi_phx_telemetry_input {
    nagi_telemetry_u32 escape_magic;
    nagi_telemetry_u64 adapter_luid;
    nagi_telemetry_u64 epoch;
    nagi_telemetry_u64 sequence;
    nagi_telemetry_u64 now_100ns;

    int vram_enabled;
    nagi_telemetry_u64 vram_length;
    nagi_telemetry_u32 verified_features;

    nagi_telemetry_u32 clock_valid_mask;
    nagi_telemetry_u32 gfxclk_direct_mhz;
    nagi_telemetry_u32 fclk_direct_mhz;
    nagi_telemetry_u64 clock_time_100ns;

    int has_table;
    int table_stale;
    nagi_telemetry_u64 table_time_100ns;
    struct nagi_phx_telemetry_table table;
};

struct nagi_phx_source_ctx {
    int fresh;
    nagi_telemetry_u16 stale_flag;
    nagi_telemetry_u32 age_ms;
};

NAGI_TELEMETRY_INLINE nagi_telemetry_u32
nagi_phx_age_ms(nagi_telemetry_u64 now_100ns, nagi_telemetry_u64 sample_at_100ns)
{
    nagi_telemetry_u64 delta_ms;
    if (sample_at_100ns == 0ull || now_100ns < sample_at_100ns) {
        return NAGI_TELEMETRY_AGE_UNKNOWN;
    }
    delta_ms = (now_100ns - sample_at_100ns) / 10000ull;
    return delta_ms > 0xFFFFFFFFull ? 0xFFFFFFFFu : (nagi_telemetry_u32)delta_ms;
}

NAGI_TELEMETRY_INLINE int
nagi_phx_is_expired(nagi_telemetry_u64 now_100ns, nagi_telemetry_u64 sample_at_100ns)
{
    if (sample_at_100ns == 0ull || now_100ns < sample_at_100ns) {
        return 0;
    }
    return ((now_100ns - sample_at_100ns) >= NAGI_PHX_TELEM_TTL_100NS) ? 1 : 0;
}

NAGI_TELEMETRY_INLINE void
nagi_phx_emit_scalar(struct nagi_telemetry_writer *w,
                     const struct nagi_phx_source_ctx *ctx,
                     nagi_telemetry_u16 id,
                     nagi_telemetry_u16 unit,
                     nagi_telemetry_u16 extra_flags,
                     int valid,
                     nagi_telemetry_i64 value)
{
    nagi_telemetry_u16 flags = (nagi_telemetry_u16)(extra_flags | ctx->stale_flag);
    if (ctx->fresh && valid) {
        flags = (nagi_telemetry_u16)(flags | NAGI_TELEMETRY_VALID);
        (void)nagi_telemetry_emit(w, id, 0u, unit, flags, value, ctx->age_ms);
    } else {
        (void)nagi_telemetry_emit_unavailable(w, id, 0u, unit, flags, ctx->age_ms);
    }
}

NAGI_TELEMETRY_INLINE void
nagi_phx_emit_direct_clocks(struct nagi_telemetry_writer *w,
                            const struct nagi_phx_telemetry_input *in)
{
    struct nagi_phx_source_ctx ctx;
    int expired = nagi_phx_is_expired(in->now_100ns, in->clock_time_100ns);

    ctx.age_ms = nagi_phx_age_ms(in->now_100ns, in->clock_time_100ns);
    ctx.fresh = (in->clock_time_100ns != 0ull) &&
                (in->now_100ns >= in->clock_time_100ns) &&
                !expired;
    ctx.stale_flag = expired ? (nagi_telemetry_u16)NAGI_TELEMETRY_STALE : 0u;

    nagi_phx_emit_scalar(w, &ctx, NAGI_TELEMETRY_GFX_CLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                         ((in->clock_valid_mask & NAGI_PHX_TELEM_CLK_GFX_VALID) != 0u) &&
                             (in->gfxclk_direct_mhz != 0xFFFFFFFFu),
                         (nagi_telemetry_i64)in->gfxclk_direct_mhz);
    nagi_phx_emit_scalar(w, &ctx, NAGI_TELEMETRY_FCLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                         ((in->clock_valid_mask & NAGI_PHX_TELEM_CLK_FCLK_VALID) != 0u) &&
                             (in->fclk_direct_mhz != 0xFFFFFFFFu),
                         (nagi_telemetry_i64)in->fclk_direct_mhz);
}

NAGI_TELEMETRY_INLINE void
nagi_phx_emit_table_t1(struct nagi_telemetry_writer *w,
                       const struct nagi_phx_source_ctx *ctx,
                       const struct nagi_phx_telemetry_table *t)
{
    /* Clocks from SMU 13.0.4 metrics table. */
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_CLK_TABLE, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                         1, (nagi_telemetry_i64)t->gfxclk_mhz);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_SOC_CLK, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                         1, (nagi_telemetry_i64)t->socclk_mhz);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_VCLK, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                         1, (nagi_telemetry_i64)t->vclk_mhz);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_DCLK, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                         1, (nagi_telemetry_i64)t->dclk_mhz);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_MEM_CLK, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                         1, (nagi_telemetry_i64)t->memclk_mhz);

    /* Activity (centi-percent, fail-closed > 10000). */
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_ACTIVITY, NAGI_TELEMETRY_UNIT_CENTI_PCT, 0u,
                         t->gfx_activity_centi <= 10000u,
                         (nagi_telemetry_i64)t->gfx_activity_centi);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_VCN_ACTIVITY, NAGI_TELEMETRY_UNIT_CENTI_PCT, 0u,
                         t->uvd_activity_centi <= 10000u,
                         (nagi_telemetry_i64)t->uvd_activity_centi);

    /* Power rails: Phoenix [0] = VDDCR_VDD (GFX), [1] = VDDCR_SOC (SOC). */
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 0u,
                         1, (nagi_telemetry_i64)t->power_mw[0]);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_SOC_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 0u,
                         1, (nagi_telemetry_i64)t->power_mw[1]);

    /* Temperature (centi-C, fail-closed == 0 or > 15000) and throttler bitmask. */
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_TEMP, NAGI_TELEMETRY_UNIT_CENTI_C, 0u,
                         t->gfx_temp_centi_c > 0u && t->gfx_temp_centi_c <= 15000u,
                         (nagi_telemetry_i64)t->gfx_temp_centi_c);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_THROTTLER_STATUS, NAGI_TELEMETRY_UNIT_BITMASK, 0u,
                         1, (nagi_telemetry_i64)t->throttler_status);

    /* Socket/APU power and STAPM limits (W -> mW). */
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_SOCKET_POWER, NAGI_TELEMETRY_UNIT_MW, 0u,
                         1, (nagi_telemetry_i64)t->current_socket_power_mw);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_STAPM_OPN_LIMIT, NAGI_TELEMETRY_UNIT_MW, 0u,
                         1, (nagi_telemetry_i64)t->stapm_opn_limit_w * 1000);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_STAPM_CURRENT_LIMIT, NAGI_TELEMETRY_UNIT_MW, 0u,
                         1, (nagi_telemetry_i64)t->stapm_current_limit_w * 1000);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_APU_POWER, NAGI_TELEMETRY_UNIT_MW, 0u,
                         1, (nagi_telemetry_i64)t->apu_power_mw);

    /* Infrastructure limit, filtered averages, and firmware metrics counter. */
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_CLK_LIMIT, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                         1, (nagi_telemetry_i64)t->infra_gfx_max_freq_mhz);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_CLK_AVG, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                         1, (nagi_telemetry_i64)t->avg_gfxclk_mhz);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_FCLK_AVG, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                         1, (nagi_telemetry_i64)t->avg_fclk_mhz);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_SOCKET_POWER_AVG, NAGI_TELEMETRY_UNIT_MW, 0u,
                         1, (nagi_telemetry_i64)t->avg_socket_power_mw);
    nagi_phx_emit_scalar(w, ctx, NAGI_TELEMETRY_METRICS_COUNTER, NAGI_TELEMETRY_UNIT_COUNT, 0u,
                         1, (nagi_telemetry_i64)t->metrics_counter);
}

/* Serialize Phoenix telemetry readings into a validated Escape 41 buffer.
 * Returns 1 on valid buffer (even when truncated: check header->total_count > header->capacity),
 * or 0 on invalid arguments / malformed buffer size. */
NAGI_TELEMETRY_INLINE int
nagi_phx_telemetry_serialize(const struct nagi_phx_telemetry_input *in,
                             void *buffer,
                             unsigned int byte_size)
{
    struct nagi_telemetry_writer w;

    if (in == 0 || !nagi_telemetry_writer_init(&w, buffer, byte_size)) {
        return 0;
    }

    w.header->magic = in->escape_magic;
    w.header->status = NAGI_PHX_ESCAPE_STATUS_DONE;
    w.header->nt_status = 0u;
    w.header->adapter_luid = in->adapter_luid;
    w.header->epoch = in->epoch;
    w.header->sequence = in->sequence;
    w.header->copy_time_100ns = in->now_100ns;

    if ((in->verified_features & NAGI_PHX_FEAT_DIRECT_CLOCKS) != 0u) {
        nagi_phx_emit_direct_clocks(&w, in);
    }

    if ((in->verified_features & NAGI_PHX_FEAT_TABLE_T1_VERIFIED) != 0u) {
        struct nagi_phx_source_ctx table_ctx;
        int table_expired = nagi_phx_is_expired(in->now_100ns, in->table_time_100ns);
        int table_stale = (in->table_stale != 0) || table_expired;

        table_ctx.age_ms = nagi_phx_age_ms(in->now_100ns, in->table_time_100ns);
        table_ctx.fresh = (in->has_table != 0) && !table_stale &&
                          (in->table_time_100ns != 0ull) &&
                          (in->now_100ns >= in->table_time_100ns);
        table_ctx.stale_flag = table_stale ? (nagi_telemetry_u16)NAGI_TELEMETRY_STALE : 0u;
        if (table_stale) {
            w.header->flags |= NAGI_TELEMETRY_HDR_TABLE_STALE;
        }
        nagi_phx_emit_table_t1(&w, &table_ctx, &in->table);
    }

    if (in->vram_enabled && in->vram_length != 0ull) {
        (void)nagi_telemetry_emit(&w, NAGI_TELEMETRY_VRAM_TOTAL, 0u, NAGI_TELEMETRY_UNIT_BYTES,
                                  NAGI_TELEMETRY_VALID, (nagi_telemetry_i64)in->vram_length, 0u);
    } else {
        (void)nagi_telemetry_emit_unavailable(&w, NAGI_TELEMETRY_VRAM_TOTAL, 0u,
                                              NAGI_TELEMETRY_UNIT_BYTES, 0u, NAGI_TELEMETRY_AGE_UNKNOWN);
    }

    (void)nagi_telemetry_writer_finish(&w);
    return 1;
}

#if defined(__cplusplus)
}
#endif

#endif /* NAGI_TELEMETRY_PHOENIX_H */
