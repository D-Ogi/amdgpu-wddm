/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../phoenix_sensors.h"

#define GFX_BIT      (1u << 0)
#define FCLK_BIT     (1u << 1)
#define ACTIVITY_BIT (1u << 7)
#define COUNTER_BIT  (1u << 19)
#define TABLE_BITS   (ACTIVITY_BIT | COUNTER_BIT)

static const uint64_t luid = 0x1234567887654321ULL;
static const uint64_t start = 5000000000ULL;
static unsigned checks, failures;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; printf("FAIL CHECK %d: %s\n", __LINE__, #x); } } while (0)

static void test_source_age(void)
{
    BC250_SENSOR_CACHE c = {0};
    BC250_SENSOR_SNAPSHOT s = {0}, out;
    uint64_t expiry = start + 40000000ULL;

    s.AdapterLuid = luid;
    s.Epoch = Bc250SensorStart(&c, luid, start);
    s.Valid = GFX_BIT | FCLK_BIT | TABLE_BITS;
    s.GfxMHz = 1500;
    s.FclkMHz = 800;
    s.ActivityCenti = 4200;
    s.MetricsCounter = 19;
    CHECK(Bc250SensorPublish(&c, &s, start, start));
    CHECK(Bc250SensorCopy(&c, luid, start - 1, &out));
    CHECK(out.Valid == 0);
    CHECK(Bc250SensorCopy(&c, luid, start, &out));
    CHECK(out.Valid == s.Valid && out.GfxMHz == 1500 && out.FclkMHz == 800);
    CHECK(out.ActivityCenti == 4200 && out.MetricsCounter == 19);

    /* A new clock sample can arrive with an old table. */
    s.Valid = FCLK_BIT | TABLE_BITS;
    s.FclkMHz = 900;
    s.ActivityCenti = 9800;
    CHECK(Bc250SensorPublish(&c, &s, start + 10, start + 10));
    CHECK(Bc250SensorCopy(&c, luid, start + 9, &out));
    CHECK(out.Valid == TABLE_BITS);
    CHECK(Bc250SensorCopy(&c, luid, expiry - 1, &out));
    CHECK(out.Valid == s.Valid && out.GfxMHz == 0 && out.FclkMHz == 900);
    CHECK(out.ClockTime == start + 10 && out.TableTime == start);
    CHECK(out.ActivityCenti == 4200 && out.CopyTime == expiry - 1);
    CHECK(Bc250SensorCopy(&c, luid, expiry, &out));
    CHECK(out.Valid == FCLK_BIT);
    CHECK(Bc250SensorCopy(&c, luid, expiry + 9, &out));
    CHECK(out.Valid == FCLK_BIT);
    CHECK(Bc250SensorCopy(&c, luid, expiry + 10, &out));
    CHECK(out.Valid == 0);
}

static void test_slow_table(void)
{
    BC250_SENSOR_CACHE c = {0};
    BC250_SENSOR_SNAPSHOT s = {0}, out;
    uint64_t completed = start + 3500000ULL;
    uint64_t expiry = start + 40000000ULL;

    s.AdapterLuid = luid;
    s.Epoch = Bc250SensorStart(&c, luid, start);
    s.Valid = GFX_BIT | TABLE_BITS;
    s.GfxMHz = 1440;
    s.ActivityCenti = 5000;
    s.MetricsCounter = 9;
    CHECK(Bc250SensorPublish(&c, &s, start, completed));
    CHECK(Bc250SensorCopy(&c, luid, expiry - 1, &out));
    CHECK(out.Valid == s.Valid && out.ClockTime == start && out.TableTime == completed);
    CHECK(Bc250SensorCopy(&c, luid, expiry, &out));
    CHECK(out.Valid == TABLE_BITS && out.GfxMHz == 0 && out.ActivityCenti == 5000);
    CHECK(Bc250SensorCopy(&c, luid, completed + 40000000ULL, &out));
    CHECK(out.Valid == 0 && out.ActivityCenti == 0 && out.MetricsCounter == 0);
}

static void test_source_failure(void)
{
    BC250_SENSOR_CACHE c = {0};
    BC250_SENSOR_SNAPSHOT s = {0}, out;

    s.AdapterLuid = luid;
    s.Epoch = Bc250SensorStart(&c, luid, start);
    s.Valid = GFX_BIT | TABLE_BITS;
    s.GfxMHz = 1600;
    s.ActivityCenti = 5300;
    s.MetricsCounter = UINT32_MAX;
    CHECK(Bc250SensorPublish(&c, &s, start, start));

    /* A repeated table can lose a field. It cannot restore it. */
    s.Valid = GFX_BIT | COUNTER_BIT;
    CHECK(Bc250SensorPublish(&c, &s, start + 1, start + 1));
    CHECK(Bc250SensorCopy(&c, luid, start + 1, &out));
    CHECK(out.Valid == s.Valid && out.ActivityCenti == 0 && out.TableTime == start);
    s.Valid = GFX_BIT | TABLE_BITS;
    CHECK(Bc250SensorPublish(&c, &s, start + 2, start + 2));
    CHECK(Bc250SensorCopy(&c, luid, start + 2, &out));
    CHECK(out.Valid == (GFX_BIT | COUNTER_BIT) && out.ActivityCenti == 0);

    /* The counter wraps. Zero activity is valid. Both clocks are missing. */
    s.Valid = TABLE_BITS;
    s.ActivityCenti = 0;
    s.MetricsCounter = 0;
    CHECK(Bc250SensorPublish(&c, &s, start + 3, start + 3));
    CHECK(Bc250SensorCopy(&c, luid, start + 3, &out));
    CHECK(out.Valid == TABLE_BITS && out.GfxMHz == 0);
    CHECK(out.TableTime == start + 3 && out.MetricsCounter == 0 && out.ActivityCenti == 0);

    /* No table counter means no table values. Keep the good clock. */
    s.Valid = GFX_BIT | ACTIVITY_BIT;
    s.ActivityCenti = 7400;
    CHECK(Bc250SensorPublish(&c, &s, start + 4, start + 4));
    CHECK(Bc250SensorCopy(&c, luid, start + 4, &out));
    CHECK(out.Valid == GFX_BIT && out.GfxMHz == 1600 && out.ActivityCenti == 0);
    s.Valid = GFX_BIT | TABLE_BITS;
    CHECK(Bc250SensorPublish(&c, &s, start + 5, start + 5));
    CHECK(Bc250SensorCopy(&c, luid, start + 5, &out));
    CHECK(out.Valid == GFX_BIT && out.ActivityCenti == 0);
    s.MetricsCounter = 1;
    CHECK(Bc250SensorPublish(&c, &s, start + 6, start + 6));
    CHECK(Bc250SensorCopy(&c, luid, start + 6, &out));
    CHECK(out.Valid == s.Valid && out.ActivityCenti == 7400 && out.TableTime == start + 6);

    s.Valid = 0;
    CHECK(Bc250SensorPublish(&c, &s, start + 7, start + 7));
    CHECK(Bc250SensorCopy(&c, luid, start + 7, &out));
    CHECK(out.Valid == 0 && out.GfxMHz == 0 && out.ActivityCenti == 0);
    CHECK(out.MetricsCounter == 0);

    /* A retry with the last good counter must not restore the failed table. */
    s.Valid = TABLE_BITS;
    CHECK(Bc250SensorPublish(&c, &s, start + 8, start + 8));
    CHECK(Bc250SensorCopy(&c, luid, start + 8, &out));
    CHECK(out.Valid == 0 && out.ActivityCenti == 0 && out.MetricsCounter == 0);
}

static void test_sleep(void)
{
    BC250_SENSOR_CACHE c = {0};
    BC250_SENSOR_SNAPSHOT s = {0}, out;
    const uint64_t wake = start + 1200000000ULL;
    s.AdapterLuid = luid;
    s.Epoch = Bc250SensorStart(&c, luid, start);
    s.Valid = TABLE_BITS | GFX_BIT;
    s.GfxMHz = 1175;
    s.MetricsCounter = 50;
    s.ActivityCenti = 6500;
    CHECK(Bc250SensorPublish(&c, &s, start, start));
    Bc250SensorStop(&c);
    Bc250SensorStop(&c);
    s.Epoch = Bc250SensorStart(&c, luid, wake);
    CHECK(Bc250SensorPublish(&c, &s, wake, wake));
    CHECK(Bc250SensorCopy(&c, luid, wake, &out));
    CHECK(out.Valid == GFX_BIT && out.GfxMHz == 1175);
    CHECK(out.TableTime == 0 && out.MetricsCounter == 0 && out.ActivityCenti == 0);
    CHECK(!out.TableStale);
    CHECK(Bc250SensorCopy(&c, luid, wake + 39999999ULL, &out));
    CHECK(!out.TableStale && out.Valid == GFX_BIT);
    CHECK(Bc250SensorCopy(&c, luid, wake + 40000000ULL, &out));
    CHECK(out.TableStale && !out.Valid);
    CHECK(Bc250SensorPublish(&c, &s, wake + 40000001ULL, wake + 40000001ULL));
    CHECK(Bc250SensorCopy(&c, luid, wake + 40000001ULL, &out));
    CHECK(out.TableStale && out.Valid == GFX_BIT && !out.TableTime);
    s.MetricsCounter++;
    CHECK(Bc250SensorPublish(&c, &s, wake + 60000001ULL, wake + 60000001ULL));
    CHECK(Bc250SensorCopy(&c, luid, wake + 60000001ULL, &out));
    CHECK(!out.TableStale && out.Valid == s.Valid && out.MetricsCounter == 51);
    CHECK(out.TableTime == wake + 60000001ULL);

    /* A different adapter can have exactly the same counter. */
    s.AdapterLuid ^= 1ULL << 32;
    s.Epoch = Bc250SensorStart(&c, s.AdapterLuid, wake + 70000000ULL);
    CHECK(Bc250SensorPublish(&c, &s, wake + 70000000ULL, wake + 70000000ULL));
    CHECK(Bc250SensorCopy(&c, s.AdapterLuid, wake + 70000000ULL, &out));
    CHECK(out.Valid == s.Valid && out.MetricsCounter == 51 && !out.TableStale);
}

static void test_power_epoch(void)
{
    BC250_SENSOR_CACHE c = {0};
    BC250_SENSOR_SNAPSHOT s = {0}, out;
    unsigned char empty[sizeof(out)] = {0};
    uint64_t other = luid ^ (1ULL << 32);
    uint64_t resumed;

    s.AdapterLuid = luid;
    s.Epoch = Bc250SensorStart(&c, luid, start);
    s.Valid = FCLK_BIT;
    s.FclkMHz = 900;
    CHECK(Bc250SensorPublish(&c, &s, start, start));
    memset(&out, 0xA5, sizeof(out));
    CHECK(!Bc250SensorCopy(&c, other, start, &out));
    CHECK(memcmp(&out, empty, sizeof(out)) == 0);
    s.AdapterLuid = other;
    s.FclkMHz = 1000;
    CHECK(!Bc250SensorPublish(&c, &s, start + 1, start + 1));
    CHECK(Bc250SensorCopy(&c, luid, start + 1, &out));
    CHECK(out.Valid == FCLK_BIT && out.FclkMHz == 900);

    Bc250SensorStop(&c);
    s.AdapterLuid = luid;
    CHECK(!Bc250SensorPublish(&c, &s, start + 2, start + 2));
    memset(&out, 0xA5, sizeof(out));
    CHECK(!Bc250SensorCopy(&c, luid, start + 2, &out));
    CHECK(memcmp(&out, empty, sizeof(out)) == 0);

    /* A worker from before D3 can finish after the same adapter resumes. */
    resumed = Bc250SensorStart(&c, luid, start);
    CHECK(resumed != s.Epoch);
    CHECK(!Bc250SensorPublish(&c, &s, start + 3, start + 3));
    CHECK(Bc250SensorCopy(&c, luid, start + 3, &out));
    CHECK(out.Valid == 0 && out.Epoch == resumed && out.AdapterLuid == luid);
    s.Epoch = resumed;
    CHECK(Bc250SensorPublish(&c, &s, start + 4, start + 4));
    CHECK(Bc250SensorCopy(&c, luid, start + 4, &out));
    CHECK(out.Valid == FCLK_BIT && out.FclkMHz == 1000 && out.Epoch == resumed);
}

static void test_overlapping_resets(void)
{
    BC250_PHX_SENSOR_SESSION session = {0};
    BC250_SENSOR_SNAPSHOT sample = {0}, out;
    uint64_t first, second;

    Bc250PhxSensorsOpen(&session, luid, start);
    CHECK(Bc250SensorCopy(&session.Cache, luid, start, &sample));
    sample.Valid = GFX_BIT;
    sample.GfxMHz = 1100;
    CHECK(Bc250SensorPublish(&session.Cache, &sample, start, start));

    first = Bc250PhxSensorsPause(&session);
    CHECK(first != 0 && !Bc250SensorCopy(&session.Cache, luid, start, &out));
    second = Bc250PhxSensorsPause(&session);
    CHECK(second != 0);
    Bc250PhxSensorsResume(&session, luid, second, start);
    CHECK(!Bc250SensorCopy(&session.Cache, luid, start, &out));
    CHECK(!Bc250SensorPublish(&session.Cache, &sample, start, start));

    Bc250PhxSensorsResume(&session, luid, first, start);
    CHECK(Bc250SensorCopy(&session.Cache, luid, start + 1, &out));
    CHECK(out.Epoch != sample.Epoch && out.Valid == 0);
    CHECK(!Bc250SensorPublish(&session.Cache, &sample, start + 1, start + 1));
    sample.Epoch = out.Epoch;
    CHECK(Bc250SensorPublish(&session.Cache, &sample, start + 2, start + 2));
    CHECK(Bc250SensorCopy(&session.Cache, luid, start + 2, &out));
    CHECK(out.Valid == GFX_BIT && out.GfxMHz == 1100);
}

static void test_reset_across_close(void)
{
    BC250_PHX_SENSOR_SESSION session = {0};
    BC250_SENSOR_SNAPSHOT out;
    uint64_t old, current;

    CHECK(Bc250PhxSensorsPause(&session) == 0);
    Bc250PhxSensorsOpen(&session, luid, start);
    old = Bc250PhxSensorsPause(&session);
    CHECK(old != 0);
    Bc250PhxSensorsClose(&session);
    CHECK(Bc250PhxSensorsPause(&session) == 0);
    Bc250PhxSensorsResume(&session, luid, old, start);
    CHECK(!Bc250SensorCopy(&session.Cache, luid, start, &out));

    /* A late completion must not release a reset in a new session. */
    Bc250PhxSensorsOpen(&session, luid, start);
    CHECK(Bc250SensorCopy(&session.Cache, luid, start, &out));
    current = Bc250PhxSensorsPause(&session);
    CHECK(current != 0 && current != old);
    Bc250PhxSensorsResume(&session, luid, old, start);
    CHECK(!Bc250SensorCopy(&session.Cache, luid, start, &out));
    Bc250PhxSensorsResume(&session, luid ^ (1ULL << 32), current, start);
    CHECK(!Bc250SensorCopy(&session.Cache, luid ^ (1ULL << 32), start, &out));
    CHECK(!Bc250SensorCopy(&session.Cache, luid, start, &out));
    Bc250PhxSensorsResume(&session, luid, current, start);
    CHECK(Bc250SensorCopy(&session.Cache, luid, start, &out));

    /* A failed reset has no resume. Another engine cannot reopen the cache. */
    CHECK(Bc250PhxSensorsPause(&session) != 0);
    current = Bc250PhxSensorsPause(&session);
    CHECK(current != 0);
    Bc250PhxSensorsResume(&session, luid, current, start);
    CHECK(!Bc250SensorCopy(&session.Cache, luid, start, &out));
    Bc250PhxSensorsClose(&session);
    Bc250PhxSensorsOpen(&session, luid, start);
    CHECK(Bc250SensorCopy(&session.Cache, luid, start, &out));
}

static void test_phoenix(void)
{
    BC250_SENSOR_CACHE c = {0};
    BC250_SENSOR_SNAPSHOT s, out;
    NagiPhxSmuClocks clocks = {0};
    NagiPhxSmuMetrics table = {0};
    uint64_t epoch = Bc250SensorStart(&c, luid, start);
    uint64_t tick = start + 20000000ULL;
    unsigned i;
    clocks.valid_mask = NAGI_PHX_SMU_CLK_GFXCLK_VALID | NAGI_PHX_SMU_CLK_FCLK_VALID;
    clocks.gfxclk_mhz = 1;
    clocks.fclk_mhz = 2;
    table.gfxclk_mhz = 3;
    table.avg_gfxclk_mhz = 4;
    table.avg_fclk_mhz = 5;
    table.socclk_mhz = 6;
    table.memclk_mhz = 7;
    table.gfx_activity_centi = 8;
    table.gfx_temp_centi_c = 9;
    table.soc_temp_centi_c = 10;
    table.skin_temp_centi_c = 11;
    table.throttler_status = 12;
    table.current_socket_power_mw = 13;
    table.average_socket_power_mw = 14;
    table.apu_power_mw = 15;
    table.stapm_opn_limit_w = 16;
    table.stapm_current_limit_w = 17;
    table.infra_gfx_max_freq_mhz = 18;
    table.infra_cpu_max_freq_mhz = 19;
    table.metrics_counter = 20;
    Bc250PhxSensorSample(&s, luid, epoch, ~0u, &clocks, &table);
    CHECK(Bc250SensorPublish(&c, &s, start, start));
    CHECK(Bc250SensorCopy(&c, luid, start, &out));
    CHECK(out.AbiVersion == 1 && out.Size == 160 && out.TableStale == 0 && out.Valid == 0xfffffu);
    for (i = 0; i < 20; ++i) {
        uint32_t value;
        memcpy(&value, (const unsigned char *)&out + 80 + 4 * i, sizeof(value));
        CHECK(value == i + 1);
    }
    /* Each board can omit any field. Check the returned words as well as
     * the bits. Removing the counter must suppress the entire table. */
    for (i = 0; i < 20; ++i) {
        const uint32_t allowed = ~(1u << i);
        const uint32_t expected = i == 19 ? 3u : allowed & 0xfffffu;
        uint32_t j;
        memset(&c, 0, sizeof(c));
        epoch = Bc250SensorStart(&c, luid, start);
        Bc250PhxSensorSample(&s, luid, epoch, allowed, &clocks, &table);
        CHECK(Bc250SensorPublish(&c, &s, start, start));
        CHECK(Bc250SensorCopy(&c, luid, start, &out));
        CHECK(out.Valid == expected && out.Sequence == 1 && out.Epoch == epoch);
        for (j = 0; j < 20; ++j) {
            uint32_t word;
            memcpy(&word, (const unsigned char *)&out + 80 + 4 * j, sizeof(word));
            CHECK(word == ((expected & (1u << j)) ? j + 1 : 0));
        }
    }
    Bc250PhxSensorSample(&s, luid, epoch, 0, &clocks, &table);
    CHECK(s.Valid == 0);
    Bc250PhxSensorSample(&s, luid, epoch, ACTIVITY_BIT, &clocks, &table);
    CHECK(s.Valid == 0);
    table.gfx_activity_centi = 10001;
    Bc250PhxSensorSample(&s, luid, epoch, TABLE_BITS, NULL, &table);
    CHECK(s.Valid == COUNTER_BIT);
    table.gfx_activity_centi = 0;
    Bc250PhxSensorSample(&s, luid, epoch, TABLE_BITS, NULL, &table);
    CHECK(s.Valid == TABLE_BITS && s.ActivityCenti == 0);
    clocks.valid_mask = NAGI_PHX_SMU_CLK_FCLK_VALID;
    Bc250PhxSensorSample(&s, luid, epoch, ~0u, &clocks, NULL);
    CHECK(s.Valid == FCLK_BIT);
    clocks.valid_mask |= NAGI_PHX_SMU_CLK_GFXCLK_VALID;
    clocks.fclk_mhz = UINT32_MAX;
    Bc250PhxSensorSample(&s, luid, epoch, ~0u, &clocks, NULL);
    CHECK(s.Valid == GFX_BIT);
    clocks.gfxclk_mhz = UINT32_MAX;
    Bc250PhxSensorSample(&s, luid, epoch, ~0u, &clocks, NULL);
    CHECK(s.Valid == 0);
    Bc250PhxSensorSample(&s, luid, epoch, ~0u, NULL, NULL);
    CHECK(s.Valid == 0);
    CHECK(!Bc250PhxSensorRefreshDue(&c, luid, 1, tick - 1, start));
    CHECK(Bc250PhxSensorRefreshDue(&c, luid, 1, tick, start));
    CHECK(!Bc250PhxSensorRefreshDue(&c, luid, 0, tick + 1, start));
    CHECK(!Bc250PhxSensorRefreshDue(&c, luid + 1, 1, tick + 1, start));
    Bc250SensorStop(&c);
    CHECK(!Bc250PhxSensorRefreshDue(&c, luid, 1, tick + 1, start));
}

static void test_full_table_session(void)
{
    BC250_PHX_SENSOR_SESSION session = {0};
    BC250_SENSOR_SNAPSHOT sample = {0};
    NagiPhxSmuMetricsFull full = {0};
    uint64_t epoch, tok;

    Bc250PhxSensorsOpen(&session, luid, start);
    CHECK(session.HasFullTable == 0u && session.FullTable.power_mw[0] == 0u);
    epoch = session.Cache.Last.Epoch;

    sample.AdapterLuid = luid;
    sample.Epoch = epoch;
    sample.Valid = GFX_BIT | COUNTER_BIT;
    sample.GfxMHz = 800u;
    sample.MetricsCounter = 0x1D7u;
    full.power_mw[0] = 6041u;
    full.power_mw[1] = 1199u;
    full.metrics_counter = 0x1D7u;
    CHECK(Bc250PhxSensorsPublish(&session, &sample, &full, start, start));
    CHECK(session.HasFullTable == 1u && session.FullTable.power_mw[0] == 6041u && session.FullTable.power_mw[1] == 1199u);

    /* Repeated counter keeps prior FullTable without overwriting it. */
    full.power_mw[0] = 9999u;
    CHECK(Bc250PhxSensorsPublish(&session, &sample, &full, start + 10, start + 10));
    CHECK(session.HasFullTable == 1u && session.FullTable.power_mw[0] == 6041u);

    /* New counter updates FullTable atomically. */
    sample.MetricsCounter = 0x1D6u;
    full.power_mw[0] = 7500u;
    full.metrics_counter = 0x1D6u;
    CHECK(Bc250PhxSensorsPublish(&session, &sample, &full, start + 20, start + 20));
    CHECK(session.HasFullTable == 1u && session.FullTable.power_mw[0] == 7500u);

    /* Missing table clears FullTable. */
    sample.Valid = GFX_BIT;
    CHECK(Bc250PhxSensorsPublish(&session, &sample, NULL, start + 30, start + 30));
    CHECK(session.HasFullTable == 0u && session.FullTable.power_mw[0] == 0u);

    /* Re-publish with new counter, then pause clears FullTable. */
    sample.Valid = GFX_BIT | COUNTER_BIT;
    sample.MetricsCounter = 0x200u;
    full.power_mw[0] = 8100u;
    CHECK(Bc250PhxSensorsPublish(&session, &sample, &full, start + 40, start + 40));
    CHECK(session.HasFullTable == 1u && session.FullTable.power_mw[0] == 8100u);
    tok = Bc250PhxSensorsPause(&session);
    CHECK(tok != 0u && session.HasFullTable == 0u && session.FullTable.power_mw[0] == 0u);
    Bc250PhxSensorsResume(&session, luid, tok, start + 50);
    CHECK(session.HasFullTable == 0u && session.FullTable.power_mw[0] == 0u);
    /* Post-resume same counter stays cleared while AwaitingChange. */
    sample.Epoch = session.Cache.Last.Epoch;
    CHECK(Bc250PhxSensorsPublish(&session, &sample, &full, start + 60, start + 60));
    CHECK(session.HasFullTable == 0u && session.FullTable.power_mw[0] == 0u);
    /* Advancing counter restores FullTable. */
    sample.MetricsCounter = 0x201u;
    CHECK(Bc250PhxSensorsPublish(&session, &sample, &full, start + 70, start + 70));
    CHECK(session.HasFullTable == 1u && session.FullTable.power_mw[0] == 8100u);
    /* Close clears FullTable. */
    Bc250PhxSensorsClose(&session);
    CHECK(session.HasFullTable == 0u && session.FullTable.power_mw[0] == 0u);
}

static void test_full_table_copy_all_46_fields(void)
{
    NagiPhxSmuMetricsFull src;
    struct nagi_phx_telemetry_table dst;
    unsigned int i;

    memset(&src, 0, sizeof(src));
    memset(&dst, 0xA5, sizeof(dst));

    /* Populate every scalar element across all 46 fields with a distinct unique value
     * so swapping any two same-size fields or array lanes fails immediately. */
    src.gfxclk_mhz = 1001u;
    src.socclk_mhz = 1002u;
    src.vclk_mhz = 1003u;
    src.dclk_mhz = 1004u;
    src.memclk_mhz = 1005u;
    src.spare = 1006u;
    src.gfx_activity_centi = 1007u;
    src.uvd_activity_centi = 1008u;
    for (i = 0u; i < 2u; i++) {
        src.voltage_mv[i] = (uint16_t)(1010u + i);
        src.current_ma[i] = (uint16_t)(1020u + i);
        src.power_mw[i] = (uint16_t)(1030u + i);
    }
    for (i = 0u; i < 8u; i++) {
        src.core_frequency_mhz[i] = (uint16_t)(1100u + i);
        src.core_power_mw[i] = (uint16_t)(1200u + i);
        src.core_temperature_centi_c[i] = (uint16_t)(1300u + i);
        src.avg_core_c0_residency[i] = (uint16_t)(1400u + i);
    }
    src.l3_frequency_mhz = 1501u;
    src.l3_temperature_centi_c = 1502u;
    src.gfx_temp_centi_c = 1503u;
    src.soc_temp_centi_c = 1504u;
    src.throttler_status = 1505u;
    src.current_socket_power_mw = 1506u;
    src.stapm_opn_limit_w = 1507u;
    src.stapm_current_limit_w = 1508u;
    src.apu_power_mw = 0x20010001u;
    src.dgpu_power_mw = 0x20020002u;
    src.vdd_tdc_value_ma = 1509u;
    src.soc_tdc_value_ma = 1510u;
    src.vdd_edc_value_ma = 1511u;
    src.soc_edc_value_ma = 1512u;
    src.infra_cpu_max_freq_mhz = 1513u;
    src.infra_gfx_max_freq_mhz = 1514u;
    src.skin_temp_centi_c = 1515u;
    src.device_state = 1516u;
    src.cur_temp_centi_c = 1517u;
    src.filter_alpha_value = 1518u;
    src.avg_gfxclk_mhz = 1519u;
    src.avg_fclk_mhz = 1520u;
    src.avg_gfx_activity_centi = 1521u;
    src.avg_socclk_mhz = 1522u;
    src.avg_vclk_mhz = 1523u;
    src.avg_vcn_activity_centi = 1524u;
    src.avg_dram_reads = 1525u;
    src.avg_dram_writes = 1526u;
    src.avg_socket_power_mw = 1527u;
    src.avg_core_power_mw = 1528u;
    src.metrics_counter = 0x20030003u;

    /* NULL guard does not fault or overwrite dst. */
    Bc250PhxSensorsCopyFullTable(NULL, &dst);
    Bc250PhxSensorsCopyFullTable(&src, NULL);
    CHECK(dst.gfxclk_mhz == 0xA5A5u);

    Bc250PhxSensorsCopyFullTable(&src, &dst);
    CHECK(dst.gfxclk_mhz == 1001u);
    CHECK(dst.socclk_mhz == 1002u);
    CHECK(dst.vclk_mhz == 1003u);
    CHECK(dst.dclk_mhz == 1004u);
    CHECK(dst.memclk_mhz == 1005u);
    CHECK(dst.spare == 1006u);
    CHECK(dst.gfx_activity_centi == 1007u);
    CHECK(dst.uvd_activity_centi == 1008u);
    for (i = 0u; i < 2u; i++) {
        CHECK(dst.voltage_mv[i] == (uint16_t)(1010u + i));
        CHECK(dst.current_ma[i] == (uint16_t)(1020u + i));
        CHECK(dst.power_mw[i] == (uint16_t)(1030u + i));
    }
    for (i = 0u; i < 8u; i++) {
        CHECK(dst.core_frequency_mhz[i] == (uint16_t)(1100u + i));
        CHECK(dst.core_power_mw[i] == (uint16_t)(1200u + i));
        CHECK(dst.core_temperature_centi_c[i] == (uint16_t)(1300u + i));
        CHECK(dst.avg_core_c0_residency[i] == (uint16_t)(1400u + i));
    }
    CHECK(dst.l3_frequency_mhz == 1501u);
    CHECK(dst.l3_temperature_centi_c == 1502u);
    CHECK(dst.gfx_temp_centi_c == 1503u);
    CHECK(dst.soc_temp_centi_c == 1504u);
    CHECK(dst.throttler_status == 1505u);
    CHECK(dst.current_socket_power_mw == 1506u);
    CHECK(dst.stapm_opn_limit_w == 1507u);
    CHECK(dst.stapm_current_limit_w == 1508u);
    CHECK(dst.apu_power_mw == 0x20010001u);
    CHECK(dst.dgpu_power_mw == 0x20020002u);
    CHECK(dst.vdd_tdc_value_ma == 1509u);
    CHECK(dst.soc_tdc_value_ma == 1510u);
    CHECK(dst.vdd_edc_value_ma == 1511u);
    CHECK(dst.soc_edc_value_ma == 1512u);
    CHECK(dst.infra_cpu_max_freq_mhz == 1513u);
    CHECK(dst.infra_gfx_max_freq_mhz == 1514u);
    CHECK(dst.skin_temp_centi_c == 1515u);
    CHECK(dst.device_state == 1516u);
    CHECK(dst.cur_temp_centi_c == 1517u);
    CHECK(dst.filter_alpha_value == 1518u);
    CHECK(dst.avg_gfxclk_mhz == 1519u);
    CHECK(dst.avg_fclk_mhz == 1520u);
    CHECK(dst.avg_gfx_activity_centi == 1521u);
    CHECK(dst.avg_socclk_mhz == 1522u);
    CHECK(dst.avg_vclk_mhz == 1523u);
    CHECK(dst.avg_vcn_activity_centi == 1524u);
    CHECK(dst.avg_dram_reads == 1525u);
    CHECK(dst.avg_dram_writes == 1526u);
    CHECK(dst.avg_socket_power_mw == 1527u);
    CHECK(dst.avg_core_power_mw == 1528u);
    CHECK(dst.metrics_counter == 0x20030003u);
}

int main(void)
{
    test_phoenix();
    test_source_age();
    test_slow_table();
    test_source_failure();
    test_power_epoch();
    test_sleep();
    test_overlapping_resets();
    test_reset_across_close();
    test_full_table_session();
    test_full_table_copy_all_46_fields();
    printf("Sensor cache checks %u, failures %u\n", checks, failures);
    return failures ? 1 : 0;
}
