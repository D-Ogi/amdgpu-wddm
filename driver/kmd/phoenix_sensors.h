/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef BC250_PHOENIX_SENSORS_H
#define BC250_PHOENIX_SENSORS_H

#include "phoenix_power_bridge.h"
#include "sensor_cache.h"

/* All calls for a session hold the adapter sensor lock. Stop and adapter
 * reset cancel every pending engine resume. If an engine reset fails, its
 * pause remains until the adapter restarts. */
static __inline void Bc250PhxSensorsClearFullTable(BC250_PHX_SENSOR_SESSION *session)
{
    struct nagi_phx_telemetry_table emptyTable = {0};
    session->HasFullTable = 0u;
    session->FullTable = emptyTable;
}

static __inline void Bc250PhxSensorsCopyFullTable(const NagiPhxSmuMetricsFull *src,
                                                  struct nagi_phx_telemetry_table *dst)
{
    unsigned int i;

    dst->gfxclk_mhz = src->gfxclk_mhz;
    dst->socclk_mhz = src->socclk_mhz;
    dst->vclk_mhz = src->vclk_mhz;
    dst->dclk_mhz = src->dclk_mhz;
    dst->memclk_mhz = src->memclk_mhz;
    dst->spare = src->spare;
    dst->gfx_activity_centi = src->gfx_activity_centi;
    dst->uvd_activity_centi = src->uvd_activity_centi;
    for (i = 0u; i < 2u; i++) {
        dst->voltage_mv[i] = src->voltage_mv[i];
        dst->current_ma[i] = src->current_ma[i];
        dst->power_mw[i] = src->power_mw[i];
    }
    for (i = 0u; i < 8u; i++) {
        dst->core_frequency_mhz[i] = src->core_frequency_mhz[i];
        dst->core_power_mw[i] = src->core_power_mw[i];
        dst->core_temperature_centi_c[i] = src->core_temperature_centi_c[i];
        dst->avg_core_c0_residency[i] = src->avg_core_c0_residency[i];
    }
    dst->l3_frequency_mhz = src->l3_frequency_mhz;
    dst->l3_temperature_centi_c = src->l3_temperature_centi_c;
    dst->gfx_temp_centi_c = src->gfx_temp_centi_c;
    dst->soc_temp_centi_c = src->soc_temp_centi_c;
    dst->throttler_status = src->throttler_status;
    dst->current_socket_power_mw = src->current_socket_power_mw;
    dst->stapm_opn_limit_w = src->stapm_opn_limit_w;
    dst->stapm_current_limit_w = src->stapm_current_limit_w;
    dst->apu_power_mw = src->apu_power_mw;
    dst->dgpu_power_mw = src->dgpu_power_mw;
    dst->vdd_tdc_value_ma = src->vdd_tdc_value_ma;
    dst->soc_tdc_value_ma = src->soc_tdc_value_ma;
    dst->vdd_edc_value_ma = src->vdd_edc_value_ma;
    dst->soc_edc_value_ma = src->soc_edc_value_ma;
    dst->infra_cpu_max_freq_mhz = src->infra_cpu_max_freq_mhz;
    dst->infra_gfx_max_freq_mhz = src->infra_gfx_max_freq_mhz;
    dst->skin_temp_centi_c = src->skin_temp_centi_c;
    dst->device_state = src->device_state;
    dst->cur_temp_centi_c = src->cur_temp_centi_c;
    dst->filter_alpha_value = src->filter_alpha_value;
    dst->avg_gfxclk_mhz = src->avg_gfxclk_mhz;
    dst->avg_fclk_mhz = src->avg_fclk_mhz;
    dst->avg_gfx_activity_centi = src->avg_gfx_activity_centi;
    dst->avg_socclk_mhz = src->avg_socclk_mhz;
    dst->avg_vclk_mhz = src->avg_vclk_mhz;
    dst->avg_vcn_activity_centi = src->avg_vcn_activity_centi;
    dst->avg_dram_reads = src->avg_dram_reads;
    dst->avg_dram_writes = src->avg_dram_writes;
    dst->avg_socket_power_mw = src->avg_socket_power_mw;
    dst->avg_core_power_mw = src->avg_core_power_mw;
    dst->metrics_counter = src->metrics_counter;
}

static __inline void Bc250PhxSensorsOpen(BC250_PHX_SENSOR_SESSION *session, uint64_t luid, uint64_t now)
{
    session->Paused = 0;
    session->Luid = luid;
    Bc250PhxSensorsClearFullTable(session);
    (void)Bc250SensorStart(&session->Cache, luid, now);
}

static __inline void Bc250PhxSensorsClose(BC250_PHX_SENSOR_SESSION *session)
{
    session->Paused = 0;
    session->Luid = 0;
    Bc250PhxSensorsClearFullTable(session);
    Bc250SensorStop(&session->Cache);
}

static __inline uint64_t Bc250PhxSensorsPause(BC250_PHX_SENSOR_SESSION *session)
{
    if (!session->Cache.Active && !session->Paused) return 0;
    Bc250PhxSensorsClearFullTable(session);
    Bc250SensorStop(&session->Cache);
    ++session->Paused;
    return session->Cache.Last.Epoch;
}

static __inline void Bc250PhxSensorsResume(BC250_PHX_SENSOR_SESSION *session,
                                          uint64_t luid, uint64_t token, uint64_t now)
{
    if (!token || token != session->Cache.Last.Epoch || session->Luid != luid || !session->Paused) return;
    if (--session->Paused == 0) {
        Bc250PhxSensorsClearFullTable(session);
        (void)Bc250SensorStart(&session->Cache, luid, now);
    }
}

/* Publish both the frozen 160-byte snapshot and the full 160-byte SMU metrics table
 * atomically under Device->SensorLock. FullTable updates only when MetricsCounter
 * advances and clears whenever the table is missing, failed, or waiting for a post-sleep
 * counter change. */
static __inline int Bc250PhxSensorsPublish(BC250_PHX_SENSOR_SESSION *session,
                                           const BC250_SENSOR_SNAPSHOT *sample,
                                           const NagiPhxSmuMetricsFull *fullTable,
                                           uint64_t clockTime, uint64_t tableTime)
{
    int prevSeen = session->Cache.SeenTable;
    uint32_t prevCounter = session->Cache.Counter;
    int accepted = Bc250SensorPublish(&session->Cache, sample, clockTime, tableTime);

    if (!accepted) {
        return 0;
    }
    if (session->Cache.Last.TableTime == 0ULL ||
        (session->Cache.Last.Valid & BC250_SENSOR_BIT(MetricsCounter)) == 0u)
    {
        Bc250PhxSensorsClearFullTable(session);
    } else if (!prevSeen || prevCounter != session->Cache.Counter) {
        if (fullTable != NULL) {
            Bc250PhxSensorsCopyFullTable(fullTable, &session->FullTable);
            session->HasFullTable = 1u;
        } else {
            Bc250PhxSensorsClearFullTable(session);
        }
    }
    return 1;
}

/* Convert only successful reads. The caller supplies the mask of fields
 * checked for this adapter. A field in the firmware table is not proof
 * that a sensor exists. No value is inferred from another source. */
static __inline void Bc250PhxSensorSample(BC250_SENSOR_SNAPSHOT *out,
                                          uint64_t luid, uint64_t epoch, uint32_t supported,
                                          const NagiPhxSmuClocks *clocks,
                                          const NagiPhxSmuMetrics *table)
{
    BC250_SENSOR_SNAPSHOT s = {0};
    s.AdapterLuid = luid;
    s.Epoch = epoch;
    if (clocks != NULL) {
        if ((clocks->valid_mask & NAGI_PHX_SMU_CLK_GFXCLK_VALID) && clocks->gfxclk_mhz != 0xffffffffu) {
            s.GfxMHz = clocks->gfxclk_mhz;
            s.Valid |= BC250_SENSOR_BIT(GfxMHz);
        }
        if ((clocks->valid_mask & NAGI_PHX_SMU_CLK_FCLK_VALID) && clocks->fclk_mhz != 0xffffffffu) {
            s.FclkMHz = clocks->fclk_mhz;
            s.Valid |= BC250_SENSOR_BIT(FclkMHz);
        }
    }
    if (table != NULL && (supported & BC250_SENSOR_BIT(MetricsCounter))) {
        s.Valid |= BC250_SENSOR_TABLE_BITS;
        s.TableGfxMHz = table->gfxclk_mhz;
        s.AverageGfxMHz = table->avg_gfxclk_mhz;
        s.AverageFclkMHz = table->avg_fclk_mhz;
        s.SocMHz = table->socclk_mhz;
        s.MemoryMHz = table->memclk_mhz;
        s.ActivityCenti = table->gfx_activity_centi;
        if (s.ActivityCenti > 10000u) s.Valid &= ~BC250_SENSOR_BIT(ActivityCenti);
        s.GfxTempCentiC = table->gfx_temp_centi_c;
        s.SocTempCentiC = table->soc_temp_centi_c;
        s.SkinTempCentiC = table->skin_temp_centi_c;
        s.ThrottlerStatus = table->throttler_status;
        s.SocketMilliwatts = table->current_socket_power_mw;
        s.AverageSocketMilliwatts = table->average_socket_power_mw;
        s.ApuMilliwatts = table->apu_power_mw;
        s.StapmOpnWatts = table->stapm_opn_limit_w;
        s.StapmCurrentWatts = table->stapm_current_limit_w;
        s.GfxLimitMHz = table->infra_gfx_max_freq_mhz;
        s.CpuLimitMHz = table->infra_cpu_max_freq_mhz;
        s.MetricsCounter = table->metrics_counter;
    }
    s.Valid &= supported;
    *out = s;
}

/* A query can request the existing worker. Its adapter-wide queue and
 * the worker both recheck admission. Never invoke the SMU from a query. */
static __inline int Bc250PhxSensorRefreshDue(const BC250_SENSOR_CACHE *cache, uint64_t luid,
                                             int accessibleD0, uint64_t now, uint64_t lastAttempt)
{
    return accessibleD0 && cache->Active && cache->Last.AdapterLuid == luid &&
           Bc250PhxSmuSampleDue(now, lastAttempt);
}

#endif
