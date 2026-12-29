/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/nagi_telemetry_bc250.h - pure-C, WDK-free BC-250 Escape 41 telemetry serializer.
 *
 * Converts spin-lock-copied snapshots (SMU metrics table, DPM governor, NCT6686D hwmon, VRAM)
 * into the card-neutral Escape 41 wire format (driver/contract/nagi_telemetry.h).
 * Performs zero hardware I/O and zero SMU calls.
 */
#ifndef NAGI_TELEMETRY_BC250_H
#define NAGI_TELEMETRY_BC250_H

#include "../contract/nagi_telemetry.h"
#include "../shim/include/bc250_smu_metrics.h"

#if defined(__cplusplus)
extern "C" {
#endif

#define NAGI_BC250_TELEM_FAN_SLOTS 8u
#define NAGI_BC250_TELEM_TEMP_SLOTS 4u
#define NAGI_BC250_TELEM_SMU_FRESH_MS BC250_SMU_METRICS_FRESH_MS
#define NAGI_BC250_TELEM_DPM_FRESH_MS 3000u
#define NAGI_BC250_TELEM_HWMON_FRESH_MS 3000u

/* Mirrors of BC250_DPM_FLAG_* and BC250_HWMON_FLAG_* (compile-time asserted in telemetry.c). */
#define NAGI_BC250_DPM_FLAG_RUNNING 1u
#define NAGI_BC250_DPM_FLAG_PAUSED 16u
#define NAGI_BC250_DPM_FLAG_TEMPERATURE 128u
#define NAGI_BC250_DPM_FLAG_CLOCK 256u
#define NAGI_BC250_DPM_FLAG_HW_BUSY 512u

#define NAGI_BC250_HWMON_FLAG_VALID 1u
#define NAGI_BC250_HWMON_FLAG_DUTY_PROVEN 32u

#define NAGI_BC250_ESCAPE_STATUS_DONE 0u

struct nagi_bc250_telemetry_input {
    nagi_telemetry_u32 escape_magic;
    nagi_telemetry_u64 adapter_luid;
    nagi_telemetry_u64 epoch;
    nagi_telemetry_u64 sequence;
    nagi_telemetry_u64 now_100ns;

    int vram_enabled;
    nagi_telemetry_u64 vram_length;

    unsigned int smu_state;
    unsigned int smu_layout;
    int smu_has_table;
    nagi_telemetry_u64 smu_table_at_100ns;
    struct bc250_smu_metrics smu;

    unsigned int dpm_flags;
    unsigned int dpm_observed_mhz;
    int dpm_temperature_mc;
    unsigned int dpm_busy_avg_permille;
    unsigned int dpm_sdma_busy_permille;
    unsigned int dpm_submit_busy_permille;
    nagi_telemetry_u64 dpm_snap_at_100ns;

    unsigned int hwmon_flags;
    unsigned int hwmon_fan_present_mask;
    unsigned int hwmon_duty_present_mask;
    unsigned int hwmon_rpm_valid_mask;
    unsigned int hwmon_duty_valid_mask;
    unsigned int hwmon_rpm[NAGI_BC250_TELEM_FAN_SLOTS];
    unsigned int hwmon_duty_permille[NAGI_BC250_TELEM_FAN_SLOTS];
    int hwmon_temp_mc[NAGI_BC250_TELEM_TEMP_SLOTS];
    unsigned int hwmon_temp_source[NAGI_BC250_TELEM_TEMP_SLOTS];
    nagi_telemetry_u64 hwmon_sample_at_100ns;
};

struct nagi_bc250_source_ctx {
    int fresh;
    nagi_telemetry_u16 stale_flag;
    nagi_telemetry_u32 age_ms;
};

NAGI_TELEMETRY_INLINE nagi_telemetry_u32
nagi_bc250_age_ms(nagi_telemetry_u64 now_100ns, nagi_telemetry_u64 sample_at_100ns)
{
    nagi_telemetry_u64 delta_ms;
    if (sample_at_100ns == 0ull || now_100ns < sample_at_100ns) {
        return NAGI_TELEMETRY_AGE_UNKNOWN;
    }
    delta_ms = (now_100ns - sample_at_100ns) / 10000ull;
    return delta_ms > 0xFFFFFFFFull ? 0xFFFFFFFFu : (nagi_telemetry_u32)delta_ms;
}

NAGI_TELEMETRY_INLINE void
nagi_bc250_emit_scalar(struct nagi_telemetry_writer *w,
                       const struct nagi_bc250_source_ctx *ctx,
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
nagi_bc250_emit_indexed(struct nagi_telemetry_writer *w,
                        const struct nagi_bc250_source_ctx *ctx,
                        nagi_telemetry_u16 id,
                        nagi_telemetry_u16 index,
                        nagi_telemetry_u16 unit,
                        int valid,
                        nagi_telemetry_i64 value)
{
    nagi_telemetry_u16 flags = ctx->stale_flag;
    if (ctx->fresh && valid) {
        flags = (nagi_telemetry_u16)(flags | NAGI_TELEMETRY_VALID);
        (void)nagi_telemetry_emit(w, id, index, unit, flags, value, ctx->age_ms);
    } else {
        (void)nagi_telemetry_emit_unavailable(w, id, index, unit, flags, ctx->age_ms);
    }
}

NAGI_TELEMETRY_INLINE void
nagi_bc250_emit_smu_derived_and_cores(struct nagi_telemetry_writer *w,
                                      const struct nagi_bc250_source_ctx *ctx,
                                      const struct nagi_bc250_telemetry_input *in)
{
    const struct bc250_smu_metrics *s = &in->smu;
    unsigned int core_count = 0u;
    unsigned int i;

    /* Derived CPU summaries. */
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_CPU_TEMP, NAGI_TELEMETRY_UNIT_CENTI_C,
                           NAGI_TELEMETRY_DERIVED, (int)s->cpu_temp_valid, (nagi_telemetry_i64)s->cpu_cc);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_CPU_CLK, NAGI_TELEMETRY_UNIT_MHZ,
                           NAGI_TELEMETRY_DERIVED, (int)s->cpu_clk_valid, (nagi_telemetry_i64)s->cpu_mhz);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_CPU_C0_AVG, NAGI_TELEMETRY_UNIT_CENTI_PCT,
                           NAGI_TELEMETRY_DERIVED, (int)s->cpu_c0_valid,
                           (nagi_telemetry_i64)s->cpu_c0_permille * 10);

    if (in->smu_has_table && in->smu_layout != BC250_SMU_METRICS_LAYOUT_AUTO) {
        core_count = s->core_count;
        if (core_count > BC250_SMU_METRICS_MAX_CORES) {
            core_count = BC250_SMU_METRICS_MAX_CORES;
        }
    }
    for (i = 0u; i < core_count; i++) {
        unsigned int bit = 1u << i;
        nagi_bc250_emit_indexed(w, ctx, NAGI_TELEMETRY_CORE_TEMP, (nagi_telemetry_u16)i,
                                NAGI_TELEMETRY_UNIT_CENTI_C, (s->core_temp_valid_mask & bit) != 0u,
                                (nagi_telemetry_i64)s->core_cc[i]);
        nagi_bc250_emit_indexed(w, ctx, NAGI_TELEMETRY_CORE_CLK, (nagi_telemetry_u16)i,
                                NAGI_TELEMETRY_UNIT_MHZ, (s->core_clk_valid_mask & bit) != 0u,
                                (nagi_telemetry_i64)s->core_mhz[i]);
        nagi_bc250_emit_indexed(w, ctx, NAGI_TELEMETRY_CORE_POWER, (nagi_telemetry_u16)i,
                                NAGI_TELEMETRY_UNIT_MW, (s->core_power_valid_mask & bit) != 0u,
                                (nagi_telemetry_i64)s->core_mw[i]);
        nagi_bc250_emit_indexed(w, ctx, NAGI_TELEMETRY_CORE_C0, (nagi_telemetry_u16)i,
                                NAGI_TELEMETRY_UNIT_CENTI_PCT, (s->core_c0_valid_mask & bit) != 0u,
                                (nagi_telemetry_i64)s->core_c0[i] * 100);
    }
    for (i = 0u; i < BC250_SMU_METRICS_L3_COUNT; i++) {
        unsigned int bit = 1u << i;
        nagi_bc250_emit_indexed(w, ctx, NAGI_TELEMETRY_L3_TEMP, (nagi_telemetry_u16)i,
                                NAGI_TELEMETRY_UNIT_CENTI_C, (s->l3_temp_valid_mask & bit) != 0u,
                                (nagi_telemetry_i64)s->l3_cc[i]);
        nagi_bc250_emit_indexed(w, ctx, NAGI_TELEMETRY_L3_CLK, (nagi_telemetry_u16)i,
                                NAGI_TELEMETRY_UNIT_MHZ, (s->l3_clk_valid_mask & bit) != 0u,
                                (nagi_telemetry_i64)s->l3_mhz[i]);
    }
}

NAGI_TELEMETRY_INLINE void
nagi_bc250_emit_smu_scalars(struct nagi_telemetry_writer *w,
                            const struct nagi_bc250_source_ctx *ctx,
                            const struct bc250_smu_metrics *s)
{
    unsigned int vm = s->scalar_valid_mask;

    /* Clocks from SMU table. */
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_CLK_TABLE, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                           (vm & BC250_SMU_VALID_GFX_MHZ) != 0u, (nagi_telemetry_i64)s->gfx_mhz);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_SOC_CLK, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                           (vm & BC250_SMU_VALID_SOCCLK_MHZ) != 0u, (nagi_telemetry_i64)s->socclk_mhz);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_MEM_CLK, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                           (vm & BC250_SMU_VALID_MEMCLK_MHZ) != 0u, (nagi_telemetry_i64)s->memclk_mhz);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_VCLK, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                           (vm & BC250_SMU_VALID_VCLK_MHZ) != 0u, (nagi_telemetry_i64)s->vclk_mhz);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_DCLK, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                           (vm & BC250_SMU_VALID_DCLK_MHZ) != 0u, (nagi_telemetry_i64)s->dclk_mhz);

    /* Power, voltage, current. */
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_SOCKET_POWER, NAGI_TELEMETRY_UNIT_MW, 0u,
                           (vm & BC250_SMU_VALID_SOCKET_MW) != 0u, (nagi_telemetry_i64)s->socket_mw);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_SOCKET_POWER_AVG, NAGI_TELEMETRY_UNIT_MW, 0u,
                           (vm & BC250_SMU_VALID_SOCKET_AVG_MW) != 0u, (nagi_telemetry_i64)s->socket_avg_mw);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 0u,
                           (vm & BC250_SMU_VALID_GFX_MW) != 0u, (nagi_telemetry_i64)s->gfx_mw);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_RAIL_VOLTAGE, NAGI_TELEMETRY_UNIT_MV, 0u,
                           (vm & BC250_SMU_VALID_GFX_MV) != 0u, (nagi_telemetry_i64)s->gfx_mv);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_RAIL_CURRENT, NAGI_TELEMETRY_UNIT_MA, 0u,
                           (vm & BC250_SMU_VALID_GFX_MA) != 0u, (nagi_telemetry_i64)s->gfx_ma);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_SOC_RAIL_POWER, NAGI_TELEMETRY_UNIT_MW, 0u,
                           (vm & BC250_SMU_VALID_SOC_MW) != 0u, (nagi_telemetry_i64)s->soc_mw);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_SOC_RAIL_VOLTAGE, NAGI_TELEMETRY_UNIT_MV, 0u,
                           (vm & BC250_SMU_VALID_SOC_MV) != 0u, (nagi_telemetry_i64)s->soc_mv);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_SOC_RAIL_CURRENT, NAGI_TELEMETRY_UNIT_MA, 0u,
                           (vm & BC250_SMU_VALID_SOC_MA) != 0u, (nagi_telemetry_i64)s->soc_ma);

    /* SMU temperatures and status/counter. */
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_GFX_TEMP, NAGI_TELEMETRY_UNIT_CENTI_C, 0u,
                           (vm & BC250_SMU_VALID_GFX_CC) != 0u, (nagi_telemetry_i64)s->gfx_cc);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_SOC_TEMP, NAGI_TELEMETRY_UNIT_CENTI_C, 0u,
                           (vm & BC250_SMU_VALID_SOC_CC) != 0u, (nagi_telemetry_i64)s->soc_cc);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_EDGE_TEMP, NAGI_TELEMETRY_UNIT_CENTI_C, 0u,
                           (vm & BC250_SMU_VALID_EDGE_CC) != 0u, (nagi_telemetry_i64)s->edge_cc);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_THROTTLER_STATUS, NAGI_TELEMETRY_UNIT_BITMASK, 0u,
                           (vm & BC250_SMU_VALID_THROTTLER) != 0u, (nagi_telemetry_i64)s->throttler);
    nagi_bc250_emit_scalar(w, ctx, NAGI_TELEMETRY_METRICS_COUNTER, NAGI_TELEMETRY_UNIT_COUNT, 0u,
                           (vm & BC250_SMU_VALID_ACCNT) != 0u, (nagi_telemetry_i64)s->accnt);
}

NAGI_TELEMETRY_INLINE void
nagi_bc250_emit_dpm(struct nagi_telemetry_writer *w, const struct nagi_bc250_telemetry_input *in)
{
    struct nagi_bc250_source_ctx ctx;
    int running = ((in->dpm_flags & NAGI_BC250_DPM_FLAG_RUNNING) != 0u) &&
                  ((in->dpm_flags & NAGI_BC250_DPM_FLAG_PAUSED) == 0u);
    int expired;

    ctx.age_ms = nagi_bc250_age_ms(in->now_100ns, in->dpm_snap_at_100ns);
    expired = (ctx.age_ms != NAGI_TELEMETRY_AGE_UNKNOWN) && (ctx.age_ms > NAGI_BC250_TELEM_DPM_FRESH_MS);
    ctx.fresh = running && (ctx.age_ms != NAGI_TELEMETRY_AGE_UNKNOWN) && !expired;
    ctx.stale_flag = expired ? (nagi_telemetry_u16)NAGI_TELEMETRY_STALE : 0u;

    nagi_bc250_emit_scalar(w, &ctx, NAGI_TELEMETRY_GFX_CLK_DIRECT, NAGI_TELEMETRY_UNIT_MHZ, 0u,
                           (in->dpm_flags & NAGI_BC250_DPM_FLAG_CLOCK) != 0u,
                           (nagi_telemetry_i64)in->dpm_observed_mhz);
    nagi_bc250_emit_scalar(w, &ctx, NAGI_TELEMETRY_TCTL_TEMP, NAGI_TELEMETRY_UNIT_MILLI_C,
                           NAGI_TELEMETRY_SIGNED, (in->dpm_flags & NAGI_BC250_DPM_FLAG_TEMPERATURE) != 0u,
                           (nagi_telemetry_i64)in->dpm_temperature_mc);
    nagi_bc250_emit_scalar(w, &ctx, NAGI_TELEMETRY_GFX_ACTIVITY, NAGI_TELEMETRY_UNIT_CENTI_PCT, 0u,
                           (in->dpm_flags & NAGI_BC250_DPM_FLAG_HW_BUSY) != 0u,
                           (nagi_telemetry_i64)in->dpm_busy_avg_permille * 10);
    nagi_bc250_emit_scalar(w, &ctx, NAGI_TELEMETRY_SDMA_ACTIVITY, NAGI_TELEMETRY_UNIT_CENTI_PCT, 0u,
                           (in->dpm_flags & NAGI_BC250_DPM_FLAG_HW_BUSY) != 0u,
                           (nagi_telemetry_i64)in->dpm_sdma_busy_permille * 10);
    nagi_bc250_emit_scalar(w, &ctx, NAGI_TELEMETRY_SUBMIT_ACTIVITY, NAGI_TELEMETRY_UNIT_CENTI_PCT, 0u,
                           1, (nagi_telemetry_i64)in->dpm_submit_busy_permille * 10);
}

NAGI_TELEMETRY_INLINE void
nagi_bc250_emit_hwmon(struct nagi_telemetry_writer *w, const struct nagi_bc250_telemetry_input *in)
{
    struct nagi_bc250_source_ctx ctx;
    int has_sample = (in->hwmon_sample_at_100ns != 0ull);
    int duty_proven = (in->hwmon_flags & NAGI_BC250_HWMON_FLAG_DUTY_PROVEN) != 0u;
    int expired;
    unsigned int i;

    ctx.age_ms = nagi_bc250_age_ms(in->now_100ns, in->hwmon_sample_at_100ns);
    expired = has_sample && (ctx.age_ms != NAGI_TELEMETRY_AGE_UNKNOWN) &&
              (ctx.age_ms > NAGI_BC250_TELEM_HWMON_FRESH_MS);
    ctx.fresh = ((in->hwmon_flags & NAGI_BC250_HWMON_FLAG_VALID) != 0u) && has_sample &&
                (ctx.age_ms != NAGI_TELEMETRY_AGE_UNKNOWN) && !expired;
    ctx.stale_flag = expired ? (nagi_telemetry_u16)NAGI_TELEMETRY_STALE : 0u;

    for (i = 0u; i < NAGI_BC250_TELEM_TEMP_SLOTS; i++) {
        if (in->hwmon_temp_source[i] != 0u) {
            nagi_telemetry_u16 flags = (nagi_telemetry_u16)(NAGI_TELEMETRY_SIGNED | ctx.stale_flag);
            if (ctx.fresh) {
                flags = (nagi_telemetry_u16)(flags | NAGI_TELEMETRY_VALID);
                (void)nagi_telemetry_emit(w, NAGI_TELEMETRY_BOARD_TEMP, (nagi_telemetry_u16)i,
                                          NAGI_TELEMETRY_UNIT_MILLI_C, flags,
                                          (nagi_telemetry_i64)in->hwmon_temp_mc[i], ctx.age_ms);
            } else {
                (void)nagi_telemetry_emit_unavailable(w, NAGI_TELEMETRY_BOARD_TEMP, (nagi_telemetry_u16)i,
                                                      NAGI_TELEMETRY_UNIT_MILLI_C, flags, ctx.age_ms);
            }
        }
    }
    for (i = 0u; i < NAGI_BC250_TELEM_FAN_SLOTS; i++) {
        unsigned int bit = 1u << i;
        if ((in->hwmon_fan_present_mask & bit) != 0u) {
            nagi_bc250_emit_indexed(w, &ctx, NAGI_TELEMETRY_FAN_RPM, (nagi_telemetry_u16)i,
                                    NAGI_TELEMETRY_UNIT_RPM, (in->hwmon_rpm_valid_mask & bit) != 0u,
                                    (nagi_telemetry_i64)in->hwmon_rpm[i]);
        }
        if ((in->hwmon_duty_present_mask & bit) != 0u) {
            nagi_bc250_emit_indexed(w, &ctx, NAGI_TELEMETRY_FAN_DUTY, (nagi_telemetry_u16)i,
                                    NAGI_TELEMETRY_UNIT_CENTI_PCT,
                                    duty_proven && ((in->hwmon_duty_valid_mask & bit) != 0u),
                                    (nagi_telemetry_i64)in->hwmon_duty_permille[i] * 10);
        }
    }
}

/* Serialize all BC-250 telemetry readings into a validated Escape 41 buffer.
 * Returns 1 on valid buffer (even when truncated: check header->total_count > header->capacity),
 * or 0 on invalid arguments / malformed buffer size. */
NAGI_TELEMETRY_INLINE int
nagi_bc250_telemetry_serialize(const struct nagi_bc250_telemetry_input *in,
                               void *buffer,
                               unsigned int byte_size)
{
    struct nagi_telemetry_writer w;
    struct nagi_bc250_source_ctx smu_ctx;
    int smu_expired;

    if (in == 0 || !nagi_telemetry_writer_init(&w, buffer, byte_size)) {
        return 0;
    }

    w.header->magic = in->escape_magic;
    w.header->status = NAGI_BC250_ESCAPE_STATUS_DONE;
    w.header->nt_status = 0u;
    w.header->adapter_luid = in->adapter_luid;
    w.header->epoch = in->epoch;
    w.header->sequence = in->sequence;
    w.header->copy_time_100ns = in->now_100ns;

    smu_ctx.age_ms = in->smu_has_table
        ? nagi_bc250_age_ms(in->now_100ns, in->smu_table_at_100ns)
        : NAGI_TELEMETRY_AGE_UNKNOWN;
    smu_expired = (in->smu_has_table != 0) && (smu_ctx.age_ms != NAGI_TELEMETRY_AGE_UNKNOWN) &&
                  (smu_ctx.age_ms > NAGI_BC250_TELEM_SMU_FRESH_MS);
    smu_ctx.fresh = (in->smu_state == BC250_SMU_METRICS_STATE_OK) && (in->smu_has_table != 0) &&
                    (smu_ctx.age_ms != NAGI_TELEMETRY_AGE_UNKNOWN) && !smu_expired;
    smu_ctx.stale_flag = smu_expired ? (nagi_telemetry_u16)NAGI_TELEMETRY_STALE : 0u;
    if (smu_expired) {
        w.header->flags |= NAGI_TELEMETRY_HDR_TABLE_STALE;
    }

    nagi_bc250_emit_smu_derived_and_cores(&w, &smu_ctx, in);
    nagi_bc250_emit_smu_scalars(&w, &smu_ctx, &in->smu);
    nagi_bc250_emit_dpm(&w, in);
    nagi_bc250_emit_hwmon(&w, in);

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

#endif /* NAGI_TELEMETRY_BC250_H */
