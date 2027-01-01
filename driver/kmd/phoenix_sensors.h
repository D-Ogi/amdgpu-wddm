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

#define BC250_PHX_TBL_FIELD_MATCH(f) \
    (offsetof(NagiPhxSmuMetricsFull, f) == offsetof(struct nagi_phx_telemetry_table, f) && \
     sizeof(((const NagiPhxSmuMetricsFull *)0)->f) == sizeof(((const struct nagi_phx_telemetry_table *)0)->f))

typedef char bc250_phx_full_table_layout_check[
    (sizeof(NagiPhxSmuMetricsFull) == 160u && sizeof(struct nagi_phx_telemetry_table) == 160u &&
     BC250_PHX_TBL_FIELD_MATCH(gfxclk_mhz) && BC250_PHX_TBL_FIELD_MATCH(socclk_mhz) &&
     BC250_PHX_TBL_FIELD_MATCH(vclk_mhz) && BC250_PHX_TBL_FIELD_MATCH(dclk_mhz) &&
     BC250_PHX_TBL_FIELD_MATCH(memclk_mhz) && BC250_PHX_TBL_FIELD_MATCH(spare) &&
     BC250_PHX_TBL_FIELD_MATCH(gfx_activity_centi) && BC250_PHX_TBL_FIELD_MATCH(uvd_activity_centi) &&
     BC250_PHX_TBL_FIELD_MATCH(voltage_mv) && BC250_PHX_TBL_FIELD_MATCH(current_ma) &&
     BC250_PHX_TBL_FIELD_MATCH(power_mw) && BC250_PHX_TBL_FIELD_MATCH(core_frequency_mhz) &&
     BC250_PHX_TBL_FIELD_MATCH(core_power_mw) && BC250_PHX_TBL_FIELD_MATCH(core_temperature_centi_c) &&
     BC250_PHX_TBL_FIELD_MATCH(l3_frequency_mhz) && BC250_PHX_TBL_FIELD_MATCH(l3_temperature_centi_c) &&
     BC250_PHX_TBL_FIELD_MATCH(gfx_temp_centi_c) && BC250_PHX_TBL_FIELD_MATCH(soc_temp_centi_c) &&
     BC250_PHX_TBL_FIELD_MATCH(throttler_status) && BC250_PHX_TBL_FIELD_MATCH(current_socket_power_mw) &&
     BC250_PHX_TBL_FIELD_MATCH(stapm_opn_limit_w) && BC250_PHX_TBL_FIELD_MATCH(stapm_current_limit_w) &&
     BC250_PHX_TBL_FIELD_MATCH(apu_power_mw) && BC250_PHX_TBL_FIELD_MATCH(dgpu_power_mw) &&
     BC250_PHX_TBL_FIELD_MATCH(vdd_tdc_value_ma) && BC250_PHX_TBL_FIELD_MATCH(soc_tdc_value_ma) &&
     BC250_PHX_TBL_FIELD_MATCH(vdd_edc_value_ma) && BC250_PHX_TBL_FIELD_MATCH(soc_edc_value_ma) &&
     BC250_PHX_TBL_FIELD_MATCH(infra_cpu_max_freq_mhz) && BC250_PHX_TBL_FIELD_MATCH(infra_gfx_max_freq_mhz) &&
     BC250_PHX_TBL_FIELD_MATCH(skin_temp_centi_c) && BC250_PHX_TBL_FIELD_MATCH(device_state) &&
     BC250_PHX_TBL_FIELD_MATCH(cur_temp_centi_c) && BC250_PHX_TBL_FIELD_MATCH(filter_alpha_value) &&
     BC250_PHX_TBL_FIELD_MATCH(avg_gfxclk_mhz) && BC250_PHX_TBL_FIELD_MATCH(avg_fclk_mhz) &&
     BC250_PHX_TBL_FIELD_MATCH(avg_gfx_activity_centi) && BC250_PHX_TBL_FIELD_MATCH(avg_socclk_mhz) &&
     BC250_PHX_TBL_FIELD_MATCH(avg_vclk_mhz) && BC250_PHX_TBL_FIELD_MATCH(avg_vcn_activity_centi) &&
     BC250_PHX_TBL_FIELD_MATCH(avg_dram_reads) && BC250_PHX_TBL_FIELD_MATCH(avg_dram_writes) &&
     BC250_PHX_TBL_FIELD_MATCH(avg_socket_power_mw) && BC250_PHX_TBL_FIELD_MATCH(avg_core_power_mw) &&
     BC250_PHX_TBL_FIELD_MATCH(avg_core_c0_residency) && BC250_PHX_TBL_FIELD_MATCH(metrics_counter))
    ? 1 : -1];

#undef BC250_PHX_TBL_FIELD_MATCH

static __inline void Bc250PhxSensorsCopyFullTable(const NagiPhxSmuMetricsFull *src,
                                                  struct nagi_phx_telemetry_table *dst)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned char *d = (unsigned char *)dst;
    size_t i;

    if (src == NULL || dst == NULL) return;
    for (i = 0u; i < sizeof(*dst); i++) {
        d[i] = s[i];
    }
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
