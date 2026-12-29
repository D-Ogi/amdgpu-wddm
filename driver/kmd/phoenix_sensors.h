/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef BC250_PHOENIX_SENSORS_H
#define BC250_PHOENIX_SENSORS_H

#include "phoenix_power_bridge.h"
#include "sensor_cache.h"

/* All calls for a session hold the adapter sensor lock. Stop and adapter
 * reset cancel every pending engine resume. If an engine reset fails, its
 * pause remains until the adapter restarts. */
static __inline void Bc250PhxSensorsOpen(BC250_PHX_SENSOR_SESSION *session, uint64_t luid, uint64_t now)
{
    session->Paused = 0;
    session->Luid = luid;
    (void)Bc250SensorStart(&session->Cache, luid, now);
}

static __inline void Bc250PhxSensorsClose(BC250_PHX_SENSOR_SESSION *session)
{
    session->Paused = 0;
    session->Luid = 0;
    Bc250SensorStop(&session->Cache);
}

static __inline uint64_t Bc250PhxSensorsPause(BC250_PHX_SENSOR_SESSION *session)
{
    if (!session->Cache.Active && !session->Paused) return 0;
    Bc250SensorStop(&session->Cache);
    ++session->Paused;
    return session->Cache.Last.Epoch;
}

static __inline void Bc250PhxSensorsResume(BC250_PHX_SENSOR_SESSION *session,
                                          uint64_t luid, uint64_t token, uint64_t now)
{
    if (!token || token != session->Cache.Last.Epoch || session->Luid != luid || !session->Paused) return;
    if (--session->Paused == 0) (void)Bc250SensorStart(&session->Cache, luid, now);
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
