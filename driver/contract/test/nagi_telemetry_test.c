/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host contract tests for driver/contract/nagi_telemetry.h (Escape 41).
 * Compiled and executed under both x64 and x86 clang-cl via run_nagi_telemetry.ps1.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "nagi_telemetry.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL line %d: %s\n", __LINE__, #cond); \
    } \
} while (0)

#define STATIC_CHECK(name, cond) typedef char nagi_test_##name[(cond) ? 1 : -1]

/* Exact ABI size and field-offset checks on both x64 and x86 (0 bytes implicit padding). */
STATIC_CHECK(hdr_size, sizeof(struct nagi_telemetry_header) == 80u);
STATIC_CHECK(hdr_align8, (sizeof(struct nagi_telemetry_header) % 8u) == 0u);
STATIC_CHECK(hdr_off_magic, offsetof(struct nagi_telemetry_header, magic) == 0u);
STATIC_CHECK(hdr_off_command, offsetof(struct nagi_telemetry_header, command) == 4u);
STATIC_CHECK(hdr_off_status, offsetof(struct nagi_telemetry_header, status) == 8u);
STATIC_CHECK(hdr_off_nt_status, offsetof(struct nagi_telemetry_header, nt_status) == 12u);
STATIC_CHECK(hdr_off_abi_version, offsetof(struct nagi_telemetry_header, abi_version) == 16u);
STATIC_CHECK(hdr_off_header_bytes, offsetof(struct nagi_telemetry_header, header_bytes) == 20u);
STATIC_CHECK(hdr_off_entry_bytes, offsetof(struct nagi_telemetry_header, entry_bytes) == 24u);
STATIC_CHECK(hdr_off_flags, offsetof(struct nagi_telemetry_header, flags) == 28u);
STATIC_CHECK(hdr_off_capacity, offsetof(struct nagi_telemetry_header, capacity) == 32u);
STATIC_CHECK(hdr_off_count, offsetof(struct nagi_telemetry_header, count) == 36u);
STATIC_CHECK(hdr_off_total_count, offsetof(struct nagi_telemetry_header, total_count) == 40u);
STATIC_CHECK(hdr_off_reserved, offsetof(struct nagi_telemetry_header, reserved) == 44u);
STATIC_CHECK(hdr_off_adapter_luid, offsetof(struct nagi_telemetry_header, adapter_luid) == 48u);
STATIC_CHECK(hdr_off_epoch, offsetof(struct nagi_telemetry_header, epoch) == 56u);
STATIC_CHECK(hdr_off_sequence, offsetof(struct nagi_telemetry_header, sequence) == 64u);
STATIC_CHECK(hdr_off_copy_time, offsetof(struct nagi_telemetry_header, copy_time_100ns) == 72u);

STATIC_CHECK(ent_size, sizeof(struct nagi_telemetry_entry) == 24u);
STATIC_CHECK(ent_align8, (sizeof(struct nagi_telemetry_entry) % 8u) == 0u);
STATIC_CHECK(ent_off_id, offsetof(struct nagi_telemetry_entry, id) == 0u);
STATIC_CHECK(ent_off_index, offsetof(struct nagi_telemetry_entry, index) == 2u);
STATIC_CHECK(ent_off_unit, offsetof(struct nagi_telemetry_entry, unit) == 4u);
STATIC_CHECK(ent_off_flags, offsetof(struct nagi_telemetry_entry, flags) == 6u);
STATIC_CHECK(ent_off_value, offsetof(struct nagi_telemetry_entry, value) == 8u);
STATIC_CHECK(ent_off_age_ms, offsetof(struct nagi_telemetry_entry, age_ms) == 16u);
STATIC_CHECK(ent_off_reserved, offsetof(struct nagi_telemetry_entry, reserved) == 20u);

/* Cross-check fixed-width typedefs against <stdint.h>. */
STATIC_CHECK(type_u16, sizeof(nagi_telemetry_u16) == sizeof(uint16_t));
STATIC_CHECK(type_u32, sizeof(nagi_telemetry_u32) == sizeof(uint32_t));
STATIC_CHECK(type_u64, sizeof(nagi_telemetry_u64) == sizeof(uint64_t));
STATIC_CHECK(type_i64, sizeof(nagi_telemetry_i64) == sizeof(int64_t));

/* Constant spot checks. */
STATIC_CHECK(cmd_41, NAGI_ESCAPE_GET_TELEMETRY == 41u);
STATIC_CHECK(abi_1, NAGI_TELEMETRY_ABI_VERSION == 1u);
STATIC_CHECK(def_cap_96, NAGI_TELEMETRY_DEFAULT_CAPACITY == 96u);
STATIC_CHECK(def_bytes_2384, NAGI_TELEMETRY_DEFAULT_BYTES == 2384u);
STATIC_CHECK(age_unknown, NAGI_TELEMETRY_AGE_UNKNOWN == 0xFFFFFFFFu);
STATIC_CHECK(id_soc_clk_avg, NAGI_TELEMETRY_SOC_CLK_AVG == 34);
STATIC_CHECK(id_vclk_avg, NAGI_TELEMETRY_VCLK_AVG == 35);
STATIC_CHECK(id_cpu_power_avg, NAGI_TELEMETRY_CPU_POWER_AVG == 52);
STATIC_CHECK(id_vdd_tdc_current, NAGI_TELEMETRY_VDD_TDC_CURRENT == 53);
STATIC_CHECK(id_soc_tdc_current, NAGI_TELEMETRY_SOC_TDC_CURRENT == 54);
STATIC_CHECK(id_vdd_edc_current, NAGI_TELEMETRY_VDD_EDC_CURRENT == 55);
STATIC_CHECK(id_soc_edc_current, NAGI_TELEMETRY_SOC_EDC_CURRENT == 56);
STATIC_CHECK(id_vcn_activity, NAGI_TELEMETRY_VCN_ACTIVITY == 65);
STATIC_CHECK(id_vcn_activity_avg, NAGI_TELEMETRY_VCN_ACTIVITY_AVG == 66);
STATIC_CHECK(id_gfx_activity_avg, NAGI_TELEMETRY_GFX_ACTIVITY_AVG == 67);

static int all_bytes_equal(const unsigned char *buf, size_t len, unsigned char expected)
{
    size_t i;
    for (i = 0; i < len; i++) {
        if (buf[i] != expected) {
            return 0;
        }
    }
    return 1;
}

static void test_buffer_capacity(void)
{
    unsigned int cap = 999u;

    /* Below 80 bytes: rejected and out_capacity cleared. */
    CHECK(!nagi_telemetry_buffer_capacity(0u, &cap) && cap == 0u);
    cap = 999u;
    CHECK(!nagi_telemetry_buffer_capacity(79u, &cap) && cap == 0u);

    /* Exact header only (capacity 0). */
    CHECK(nagi_telemetry_buffer_capacity(80u, &cap) && cap == 0u);

    /* Misaligned / partial entry sizes: rejected. */
    cap = 999u;
    CHECK(!nagi_telemetry_buffer_capacity(81u, &cap) && cap == 0u);
    CHECK(!nagi_telemetry_buffer_capacity(80u + 23u, &cap) && cap == 0u);
    CHECK(!nagi_telemetry_buffer_capacity(80u + 25u, &cap) && cap == 0u);
    CHECK(!nagi_telemetry_buffer_capacity(NAGI_TELEMETRY_DEFAULT_BYTES + 12u, &cap) && cap == 0u);
    CHECK(!nagi_telemetry_buffer_capacity(0xFFFFFFFFu, &cap) && cap == 0u);

    /* Valid aligned sizes (including largest valid 32-bit aligned size). */
    CHECK(nagi_telemetry_buffer_capacity(80u + 24u, &cap) && cap == 1u);
    CHECK(nagi_telemetry_buffer_capacity(NAGI_TELEMETRY_DEFAULT_BYTES, &cap) && cap == 96u);
    CHECK(nagi_telemetry_buffer_capacity(0xFFFFFFF8u, &cap) && cap == 178956967u);
    CHECK(nagi_telemetry_buffer_capacity(80u + 24u * 10u, NULL));
}

static void test_boundary_capacity_0(void)
{
    unsigned char raw[80u + 32u];
    struct nagi_telemetry_writer w;
    const struct nagi_telemetry_header *h;

    memset(raw, 0xCC, sizeof(raw));
    CHECK(nagi_telemetry_writer_init(&w, raw, 80u));
    CHECK(w.capacity == 0u && w.entries == NULL);

    /* Emit 3 entries into a 0-capacity buffer: all truncated, total_count == 3, canary untouched. */
    CHECK(!nagi_telemetry_emit(&w, NAGI_TELEMETRY_GFX_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                               NAGI_TELEMETRY_VALID, 6200, 100u));
    CHECK(!nagi_telemetry_emit(&w, NAGI_TELEMETRY_SOC_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                               NAGI_TELEMETRY_VALID, 6050, 100u));
    CHECK(!nagi_telemetry_emit_unavailable(&w, NAGI_TELEMETRY_CPU_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                                           NAGI_TELEMETRY_DERIVED, NAGI_TELEMETRY_AGE_UNKNOWN));
    CHECK(!nagi_telemetry_writer_finish(&w));

    h = (const struct nagi_telemetry_header *)raw;
    CHECK(h->command == NAGI_ESCAPE_GET_TELEMETRY);
    CHECK(h->abi_version == NAGI_TELEMETRY_ABI_VERSION);
    CHECK(h->header_bytes == 80u && h->entry_bytes == 24u);
    CHECK(h->capacity == 0u && h->count == 0u && h->total_count == 3u);
    CHECK(all_bytes_equal(raw + 80u, 32u, 0xCCu));
}

static void test_boundary_capacity_1(void)
{
    unsigned char raw[80u + 24u + 32u];
    struct nagi_telemetry_writer w;
    const struct nagi_telemetry_header *h;
    const struct nagi_telemetry_entry *e;

    memset(raw, 0xA5, sizeof(raw));
    CHECK(nagi_telemetry_writer_init(&w, raw, 80u + 24u));
    CHECK(w.capacity == 1u);

    CHECK(nagi_telemetry_emit(&w, NAGI_TELEMETRY_SOCKET_POWER, 0u, NAGI_TELEMETRY_UNIT_MW,
                              NAGI_TELEMETRY_VALID, 78000, 250u));
    CHECK(!nagi_telemetry_emit(&w, NAGI_TELEMETRY_GFX_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                               NAGI_TELEMETRY_VALID, 6300, 250u));
    CHECK(!nagi_telemetry_writer_finish(&w));

    h = (const struct nagi_telemetry_header *)raw;
    e = (const struct nagi_telemetry_entry *)(raw + 80u);
    CHECK(h->capacity == 1u && h->count == 1u && h->total_count == 2u);
    CHECK(e[0].id == NAGI_TELEMETRY_SOCKET_POWER && e[0].index == 0u);
    CHECK(e[0].unit == NAGI_TELEMETRY_UNIT_MW && e[0].flags == NAGI_TELEMETRY_VALID);
    CHECK(e[0].value == 78000 && e[0].age_ms == 250u && e[0].reserved == 0u);
    CHECK(all_bytes_equal(raw + 80u + 24u, 32u, 0xA5u));
}

static void test_boundary_exact_truncated_and_oversized(void)
{
    /* Exact fit: capacity == total_count == 3. */
    {
        unsigned char raw[80u + 3u * 24u + 32u];
        struct nagi_telemetry_writer w;
        const struct nagi_telemetry_header *h;
        const struct nagi_telemetry_entry *e;

        memset(raw, 0x5A, sizeof(raw));
        CHECK(nagi_telemetry_writer_init(&w, raw, 80u + 3u * 24u));
        CHECK(nagi_telemetry_emit(&w, NAGI_TELEMETRY_GFX_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                                  NAGI_TELEMETRY_VALID, 6100, 50u));
        CHECK(nagi_telemetry_emit(&w, NAGI_TELEMETRY_CORE_TEMP, 4u, NAGI_TELEMETRY_UNIT_CENTI_C,
                                  NAGI_TELEMETRY_VALID, 5825, 50u));
        CHECK(nagi_telemetry_emit(&w, NAGI_TELEMETRY_L3_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                                  NAGI_TELEMETRY_VALID, 5850, 50u));
        CHECK(nagi_telemetry_writer_finish(&w));

        h = (const struct nagi_telemetry_header *)raw;
        e = (const struct nagi_telemetry_entry *)(raw + 80u);
        CHECK(h->capacity == 3u && h->count == 3u && h->total_count == 3u);
        CHECK(e[0].id == NAGI_TELEMETRY_GFX_TEMP && e[0].value == 6100);
        CHECK(e[1].id == NAGI_TELEMETRY_CORE_TEMP && e[1].index == 4u && e[1].value == 5825);
        CHECK(e[2].id == NAGI_TELEMETRY_L3_TEMP && e[2].index == 0u && e[2].value == 5850);
        CHECK(all_bytes_equal(raw + 80u + 3u * 24u, 32u, 0x5Au));
    }

    /* Truncated: capacity == 2 < total_count == 5. */
    {
        unsigned char raw[80u + 2u * 24u + 32u];
        struct nagi_telemetry_writer w;
        const struct nagi_telemetry_header *h;
        unsigned int i;

        memset(raw, 0xE7, sizeof(raw));
        CHECK(nagi_telemetry_writer_init(&w, raw, 80u + 2u * 24u));
        for (i = 0u; i < 5u; i++) {
            int stored = nagi_telemetry_emit(&w, NAGI_TELEMETRY_CORE_CLK, (nagi_telemetry_u16)i,
                                             NAGI_TELEMETRY_UNIT_MHZ, NAGI_TELEMETRY_VALID,
                                             (nagi_telemetry_i64)(3000u + i * 100u), 10u);
            CHECK(stored == (i < 2u ? 1 : 0));
        }
        CHECK(!nagi_telemetry_writer_finish(&w));

        h = (const struct nagi_telemetry_header *)raw;
        CHECK(h->capacity == 2u && h->count == 2u && h->total_count == 5u);
        CHECK(all_bytes_equal(raw + 80u + 2u * 24u, 32u, 0xE7u));
    }

    /* Oversized: capacity == 6 > total_count == 2 -> unused tail slots AND guard canary untouched. */
    {
        unsigned char raw[80u + 6u * 24u + 32u];
        struct nagi_telemetry_writer w;
        const struct nagi_telemetry_header *h;
        const struct nagi_telemetry_entry *e;

        memset(raw, 0x3C, sizeof(raw));
        CHECK(nagi_telemetry_writer_init(&w, raw, 80u + 6u * 24u));
        CHECK(nagi_telemetry_emit(&w, NAGI_TELEMETRY_VRAM_TOTAL, 0u, NAGI_TELEMETRY_UNIT_BYTES,
                                  NAGI_TELEMETRY_VALID, 8589934592ll, 0u));
        CHECK(nagi_telemetry_emit(&w, NAGI_TELEMETRY_THROTTLER_STATUS, 0u, NAGI_TELEMETRY_UNIT_BITMASK,
                                  NAGI_TELEMETRY_VALID, 0x10ll, 500u));
        CHECK(nagi_telemetry_writer_finish(&w));

        h = (const struct nagi_telemetry_header *)raw;
        e = (const struct nagi_telemetry_entry *)(raw + 80u);
        CHECK(h->capacity == 6u && h->count == 2u && h->total_count == 2u);
        CHECK(e[0].id == NAGI_TELEMETRY_VRAM_TOTAL && e[0].value == 8589934592ll);
        CHECK(e[1].id == NAGI_TELEMETRY_THROTTLER_STATUS && e[1].value == 0x10ll);
        /* Unused tail (slots 2..5 = 96 bytes) and 32-byte canary must stay untouched. */
        CHECK(all_bytes_equal(raw + 80u + 2u * 24u, 4u * 24u + 32u, 0x3Cu));
    }
}

static void test_fail_closed_and_signed(void)
{
    unsigned char raw[80u + 4u * 24u];
    struct nagi_telemetry_writer w;
    const struct nagi_telemetry_entry *e;

    memset(raw, 0xFF, sizeof(raw));
    CHECK(nagi_telemetry_writer_init(&w, raw, sizeof(raw)));

    /* Emitting !VALID with a non-zero raw value MUST force entry.value == 0. */
    CHECK(nagi_telemetry_emit(&w, NAGI_TELEMETRY_CPU_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                              NAGI_TELEMETRY_DERIVED, 987654321ll, NAGI_TELEMETRY_AGE_UNKNOWN));
    /* emit_unavailable clears VALID even if caller mistakenly passes VALID in extra_flags. */
    CHECK(nagi_telemetry_emit_unavailable(&w, NAGI_TELEMETRY_GFX_CLK_TABLE, 0u, NAGI_TELEMETRY_UNIT_MHZ,
                                          (nagi_telemetry_u16)(NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_STALE),
                                          NAGI_TELEMETRY_AGE_UNKNOWN));
    /* Valid negative signed value is preserved. */
    CHECK(nagi_telemetry_emit(&w, NAGI_TELEMETRY_BOARD_TEMP, 1u, NAGI_TELEMETRY_UNIT_CENTI_C,
                              (nagi_telemetry_u16)(NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_SIGNED),
                              -525ll, 100u));
    /* Null / uninitialized writer fails closed. */
    CHECK(!nagi_telemetry_writer_init(NULL, raw, sizeof(raw)));
    CHECK(!nagi_telemetry_writer_init(&w, NULL, sizeof(raw)));
    CHECK(!nagi_telemetry_writer_init(&w, raw, 79u));
    CHECK(!nagi_telemetry_writer_init(&w, raw, 80u + 12u));
    CHECK(!nagi_telemetry_emit(&w, NAGI_TELEMETRY_GFX_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                               NAGI_TELEMETRY_VALID, 5000, 0u));
    CHECK(!nagi_telemetry_writer_finish(&w));

    e = (const struct nagi_telemetry_entry *)(raw + 80u);
    CHECK((e[0].flags & NAGI_TELEMETRY_VALID) == 0u && (e[0].flags & NAGI_TELEMETRY_DERIVED) != 0u);
    CHECK(e[0].value == 0ll);
    CHECK((e[1].flags & NAGI_TELEMETRY_VALID) == 0u && (e[1].flags & NAGI_TELEMETRY_STALE) != 0u);
    CHECK(e[1].value == 0ll);
    CHECK((e[2].flags & NAGI_TELEMETRY_VALID) != 0u && (e[2].flags & NAGI_TELEMETRY_SIGNED) != 0u);
    CHECK(e[2].value == -525ll);
}

static void test_unknown_id_passthrough(void)
{
    unsigned char raw[80u + 3u * 24u];
    struct nagi_telemetry_writer w;
    const struct nagi_telemetry_header *h;
    const struct nagi_telemetry_entry *e;
    unsigned int i;
    int saw_known = 0, saw_unknown = 0;

    CHECK(nagi_telemetry_writer_init(&w, raw, sizeof(raw)));
    CHECK(nagi_telemetry_emit(&w, 9999u, 2u, NAGI_TELEMETRY_UNIT_COUNT, NAGI_TELEMETRY_VALID, 42ll, 5u));
    CHECK(nagi_telemetry_emit(&w, NAGI_TELEMETRY_GFX_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                              NAGI_TELEMETRY_VALID, 6175ll, 5u));
    CHECK(nagi_telemetry_writer_finish(&w));

    h = (const struct nagi_telemetry_header *)raw;
    e = (const struct nagi_telemetry_entry *)(raw + 80u);
    CHECK(h->count == 2u && h->total_count == 2u);
    for (i = 0u; i < h->count; i++) {
        if (e[i].id == NAGI_TELEMETRY_GFX_TEMP) {
            saw_known = (e[i].value == 6175ll);
        } else if (e[i].id == 9999u) {
            saw_unknown = (e[i].index == 2u && e[i].value == 42ll);
        }
    }
    CHECK(saw_known && saw_unknown);
}

int main(void)
{
    test_buffer_capacity();
    test_boundary_capacity_0();
    test_boundary_capacity_1();
    test_boundary_exact_truncated_and_oversized();
    test_fail_closed_and_signed();
    test_unknown_id_passthrough();
    printf("nagi_telemetry contract (%zu-bit): %d checks, %d failures\n",
           sizeof(void *) * 8u, g_checks, g_failures);
    return g_failures ? 1 : 0;
}
