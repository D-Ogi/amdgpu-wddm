/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Caller holds the adapter cache lock. Do not query hardware under it. */
#ifndef BC250_SENSOR_CACHE_H
#define BC250_SENSOR_CACHE_H

#include "sensor_snapshot.h"
#include "nagi_telemetry_phoenix.h"

#define BC250_SENSOR_TTL_100NS 40000000ULL
#define BC250_SENSOR_CLOCK_BITS (BC250_SENSOR_BIT(GfxMHz) | BC250_SENSOR_BIT(FclkMHz))
#define BC250_SENSOR_TABLE_BITS (0xfffffu & ~BC250_SENSOR_CLOCK_BITS)

typedef struct _BC250_SENSOR_CACHE {
    BC250_SENSOR_SNAPSHOT Last;
    uint64_t CounterLuid;
    uint64_t ResumeTime;
    uint32_t Counter;
    int SeenTable;
    int AwaitingChange;
    int Active;
} BC250_SENSOR_CACHE;

typedef struct _BC250_PHX_SENSOR_SESSION {
    BC250_SENSOR_CACHE Cache;
    uint64_t Luid;
    uint32_t Paused;
    uint32_t HasFullTable;
    struct nagi_phx_telemetry_table FullTable;
} BC250_PHX_SENSOR_SESSION;

static __inline void Bc250SensorStop(BC250_SENSOR_CACHE *cache)
{
    BC250_SENSOR_CACHE empty = {0};
    empty.Last.Epoch = cache->Last.Epoch;
    empty.CounterLuid = cache->CounterLuid;
    empty.SeenTable = cache->SeenTable;
    empty.Counter = cache->Counter;
    *cache = empty;
}

static __inline uint64_t Bc250SensorStart(BC250_SENSOR_CACHE *cache, uint64_t luid, uint64_t now)
{
    Bc250SensorStop(cache);
    if (cache->CounterLuid != luid) {
        cache->SeenTable = 0;
        cache->Counter = 0;
    }
    cache->CounterLuid = luid;
    cache->AwaitingChange = cache->SeenTable;
    cache->ResumeTime = now;
    if (++cache->Last.Epoch == 0) ++cache->Last.Epoch;
    cache->Last.AdapterLuid = luid;
    cache->Active = 1;
    return cache->Last.Epoch;
}

/* Source flags and ranges must be checked before publishing. The private
 * counter survives a failed read so a retry cannot redate the old table.
 * Timestamp each source as its read completes. A slow table transfer
 * must not extend the lifetime of the earlier clock reading. */
static __inline int Bc250SensorPublish(BC250_SENSOR_CACHE *cache,
                                       const BC250_SENSOR_SNAPSHOT *sample,
                                       uint64_t clockTime, uint64_t tableTime)
{
    BC250_SENSOR_SNAPSHOT *last = &cache->Last;
    uint32_t clocks = sample->Valid & BC250_SENSOR_CLOCK_BITS;
    uint32_t table = sample->Valid & BC250_SENSOR_TABLE_BITS;
    if (!cache->Active || last->AdapterLuid != sample->AdapterLuid || last->Epoch != sample->Epoch)
        return 0;

    ++last->Sequence;
    last->ClockTime = clocks ? clockTime : 0;
    last->GfxMHz = (clocks & BC250_SENSOR_BIT(GfxMHz)) ? sample->GfxMHz : 0;
    last->FclkMHz = (clocks & BC250_SENSOR_BIT(FclkMHz)) ? sample->FclkMHz : 0;
    if (!(table & BC250_SENSOR_BIT(MetricsCounter))) {
        table = 0;
    } else if (cache->SeenTable && cache->Counter == sample->MetricsCounter) {
        table &= last->Valid;
    } else {
        cache->SeenTable = 1;
        cache->AwaitingChange = 0;
        cache->Counter = sample->MetricsCounter;
        last->TableTime = tableTime;
#define BC250_SENSOR_SAVE(type, name) last->name = sample->name;
        BC250_SENSOR_TABLE(BC250_SENSOR_SAVE)
#undef BC250_SENSOR_SAVE
    }
    if (!table) last->TableTime = 0;
#define BC250_SENSOR_CLEAR(type, name) if (!(table & BC250_SENSOR_BIT(name))) last->name = 0;
    BC250_SENSOR_TABLE(BC250_SENSOR_CLEAR)
#undef BC250_SENSOR_CLEAR
    last->Valid = clocks | table;
    return 1;
}

static __inline int Bc250SensorFresh(uint64_t now, uint64_t stamp)
{
    return now >= stamp && now - stamp < BC250_SENSOR_TTL_100NS;
}

/* The escape dispatcher fills in the transport header after this copy. */
static __inline int Bc250SensorCopy(const BC250_SENSOR_CACHE *cache, uint64_t luid,
                                   uint64_t now, BC250_SENSOR_SNAPSHOT *out)
{
    if (!cache->Active || cache->Last.AdapterLuid != luid) {
        BC250_SENSOR_SNAPSHOT empty = {0};
        *out = empty;
        return 0;
    }
    *out = cache->Last;
    out->AbiVersion = BC250_SENSOR_VERSION;
    out->Size = (uint32_t)sizeof(*out);
    out->CopyTime = now;
    /* A resumed table starts unavailable. Give firmware one TTL to
     * advance the counter. Never present the pre-sleep timestamp. */
    if (cache->AwaitingChange && now >= cache->ResumeTime &&
        now - cache->ResumeTime >= BC250_SENSOR_TTL_100NS) out->TableStale = 1;
    if (!Bc250SensorFresh(now, out->ClockTime)) {
        out->Valid &= ~BC250_SENSOR_CLOCK_BITS;
        out->GfxMHz = out->FclkMHz = 0;
    }
    if (!Bc250SensorFresh(now, out->TableTime)) {
        if (out->Valid & BC250_SENSOR_TABLE_BITS) out->TableStale = 1;
        out->Valid &= ~BC250_SENSOR_TABLE_BITS;
#define BC250_SENSOR_EXPIRE(type, name) out->name = 0;
        BC250_SENSOR_TABLE(BC250_SENSOR_EXPIRE)
#undef BC250_SENSOR_EXPIRE
    }
    return 1;
}

#endif
