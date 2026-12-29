/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/contract/nagi_telemetry.h - card-neutral Escape 41 telemetry contract.
 *
 * Pure C/C++ wire ABI shared between the kernel-mode driver and user-mode tools.
 * Depends on no WDK or Windows SDK headers and compiles identically under WDK
 * /kernel (/Zp8) and user-mode x64/x86 compilers.
 *
 * Wire layout:
 *   [ struct nagi_telemetry_header (80 bytes) ]
 *   [ struct nagi_telemetry_entry  (24 bytes) ] * capacity
 *
 * Contract invariants:
 *   - All structs are 8-byte aligned with zero implicit padding on x64 and x86.
 *   - Every emitted entry increments total_count, even when count == capacity.
 *     When total_count > capacity, the reply is truncated and the caller can
 *     re-query with capacity >= total_count.
 *   - Fail-closed values: any entry without NAGI_TELEMETRY_VALID MUST hold
 *     value == 0.
 *   - Unknown metric IDs are ignored safely by consumers (forward-compatible).
 */
#ifndef NAGI_TELEMETRY_H
#define NAGI_TELEMETRY_H

#if defined(__cplusplus)
extern "C" {
#endif

#define NAGI_ESCAPE_GET_TELEMETRY 41u

#define NAGI_TELEMETRY_ABI_VERSION 1u
#define NAGI_TELEMETRY_HEADER_BYTES 80u
#define NAGI_TELEMETRY_ENTRY_BYTES 24u
#define NAGI_TELEMETRY_DEFAULT_CAPACITY 96u
#define NAGI_TELEMETRY_DEFAULT_BYTES \
    (NAGI_TELEMETRY_HEADER_BYTES + (NAGI_TELEMETRY_DEFAULT_CAPACITY * NAGI_TELEMETRY_ENTRY_BYTES))
#define NAGI_TELEMETRY_AGE_UNKNOWN 0xFFFFFFFFu

/* Header flags. */
#define NAGI_TELEMETRY_HDR_TABLE_STALE 0x1u

/* Entry flags. */
#define NAGI_TELEMETRY_VALID 0x1u
#define NAGI_TELEMETRY_STALE 0x2u
#define NAGI_TELEMETRY_DERIVED 0x4u
#define NAGI_TELEMETRY_SIGNED 0x8u

typedef unsigned short nagi_telemetry_u16;
typedef unsigned int nagi_telemetry_u32;
typedef unsigned long long nagi_telemetry_u64;
typedef long long nagi_telemetry_i64;

enum nagi_telemetry_unit {
    NAGI_TELEMETRY_UNIT_NONE = 0,
    NAGI_TELEMETRY_UNIT_CENTI_C = 1,
    NAGI_TELEMETRY_UNIT_MILLI_C = 2,
    NAGI_TELEMETRY_UNIT_MHZ = 3,
    NAGI_TELEMETRY_UNIT_MW = 4,
    NAGI_TELEMETRY_UNIT_MV = 5,
    NAGI_TELEMETRY_UNIT_MA = 6,
    NAGI_TELEMETRY_UNIT_CENTI_PCT = 7,
    NAGI_TELEMETRY_UNIT_RPM = 8,
    NAGI_TELEMETRY_UNIT_BYTES = 9,
    NAGI_TELEMETRY_UNIT_BITMASK = 10,
    NAGI_TELEMETRY_UNIT_COUNT = 11
};

/* Stable, never-reused numeric metric identifiers across all supported GPUs. */
enum nagi_telemetry_id {
    /* Temperatures (1..19) */
    NAGI_TELEMETRY_GFX_TEMP = 1,
    NAGI_TELEMETRY_SOC_TEMP = 2,
    NAGI_TELEMETRY_EDGE_TEMP = 3,
    NAGI_TELEMETRY_SKIN_TEMP = 4,
    NAGI_TELEMETRY_TCTL_TEMP = 5,
    NAGI_TELEMETRY_CPU_TEMP = 6,        /* derived max of valid core and L3 temperatures */
    NAGI_TELEMETRY_CORE_TEMP = 7,       /* indexed 0..N-1 */
    NAGI_TELEMETRY_L3_TEMP = 8,         /* indexed 0..M-1 */
    NAGI_TELEMETRY_BOARD_TEMP = 9,      /* indexed board thermistors */

    /* Clocks (20..39) */
    NAGI_TELEMETRY_GFX_CLK_DIRECT = 20,
    NAGI_TELEMETRY_GFX_CLK_TABLE = 21,
    NAGI_TELEMETRY_GFX_CLK_AVG = 22,
    NAGI_TELEMETRY_GFX_CLK_LIMIT = 23,
    NAGI_TELEMETRY_FCLK_DIRECT = 24,
    NAGI_TELEMETRY_FCLK_AVG = 25,
    NAGI_TELEMETRY_SOC_CLK = 26,
    NAGI_TELEMETRY_MEM_CLK = 27,        /* BC-250: raw SMU table field; constant (450 MHz) under 3D load, not verified as a live dynamic clock */
    NAGI_TELEMETRY_VCLK = 28,
    NAGI_TELEMETRY_DCLK = 29,           /* BC-250: raw SMU table field; constant (1111 MHz) under 3D load, not verified as a live dynamic clock */
    NAGI_TELEMETRY_CPU_CLK = 30,        /* derived current core clock */
    NAGI_TELEMETRY_CPU_CLK_LIMIT = 31,
    NAGI_TELEMETRY_CORE_CLK = 32,       /* indexed 0..N-1 */
    NAGI_TELEMETRY_L3_CLK = 33,         /* indexed 0..M-1 */
    NAGI_TELEMETRY_SOC_CLK_AVG = 34,
    NAGI_TELEMETRY_VCLK_AVG = 35,

    /* Power, voltage, current (40..59) */
    NAGI_TELEMETRY_SOCKET_POWER = 40,
    NAGI_TELEMETRY_SOCKET_POWER_AVG = 41,
    NAGI_TELEMETRY_APU_POWER = 42,
    NAGI_TELEMETRY_STAPM_OPN_LIMIT = 43,
    NAGI_TELEMETRY_STAPM_CURRENT_LIMIT = 44,
    NAGI_TELEMETRY_GFX_RAIL_POWER = 45,
    NAGI_TELEMETRY_GFX_RAIL_VOLTAGE = 46,
    NAGI_TELEMETRY_GFX_RAIL_CURRENT = 47,
    NAGI_TELEMETRY_SOC_RAIL_POWER = 48,
    NAGI_TELEMETRY_SOC_RAIL_VOLTAGE = 49,
    NAGI_TELEMETRY_SOC_RAIL_CURRENT = 50,
    NAGI_TELEMETRY_CORE_POWER = 51,     /* indexed 0..N-1 */
    NAGI_TELEMETRY_CPU_POWER_AVG = 52,
    NAGI_TELEMETRY_VDD_TDC_CURRENT = 53,
    NAGI_TELEMETRY_SOC_TDC_CURRENT = 54,
    NAGI_TELEMETRY_VDD_EDC_CURRENT = 55,
    NAGI_TELEMETRY_SOC_EDC_CURRENT = 56,

    /* Activity and residency (60..69) */
    NAGI_TELEMETRY_GFX_ACTIVITY = 60,
    NAGI_TELEMETRY_CPU_C0_AVG = 61,
    NAGI_TELEMETRY_CORE_C0 = 62,        /* indexed 0..N-1 */
    NAGI_TELEMETRY_SDMA_ACTIVITY = 63,
    NAGI_TELEMETRY_SUBMIT_ACTIVITY = 64,
    NAGI_TELEMETRY_VCN_ACTIVITY = 65,
    NAGI_TELEMETRY_VCN_ACTIVITY_AVG = 66,
    NAGI_TELEMETRY_GFX_ACTIVITY_AVG = 67,

    /* Cooling (70..79) */
    NAGI_TELEMETRY_FAN_RPM = 70,        /* indexed; 0 can mean a stopped fan or an unoccupied EC-enabled header when Super I/O cannot tell them apart */
    NAGI_TELEMETRY_FAN_DUTY = 71,       /* indexed */

    /* Memory (80..89) */
    NAGI_TELEMETRY_VRAM_TOTAL = 80,
    NAGI_TELEMETRY_VRAM_USED = 81,
    NAGI_TELEMETRY_GTT_TOTAL = 82,
    NAGI_TELEMETRY_GTT_USED = 83,

    /* Status and counters (90..99) */
    NAGI_TELEMETRY_THROTTLER_STATUS = 90,
    NAGI_TELEMETRY_METRICS_COUNTER = 91
};

struct nagi_telemetry_header {
    nagi_telemetry_u32 magic;
    nagi_telemetry_u32 command;
    nagi_telemetry_u32 status;
    nagi_telemetry_u32 nt_status;
    nagi_telemetry_u32 abi_version;
    nagi_telemetry_u32 header_bytes;
    nagi_telemetry_u32 entry_bytes;
    nagi_telemetry_u32 flags;
    nagi_telemetry_u32 capacity;
    nagi_telemetry_u32 count;
    nagi_telemetry_u32 total_count;
    nagi_telemetry_u32 reserved;
    nagi_telemetry_u64 adapter_luid;
    nagi_telemetry_u64 epoch;
    nagi_telemetry_u64 sequence;
    nagi_telemetry_u64 copy_time_100ns;
};

struct nagi_telemetry_entry {
    nagi_telemetry_u16 id;
    nagi_telemetry_u16 index;
    nagi_telemetry_u16 unit;
    nagi_telemetry_u16 flags;
    nagi_telemetry_i64 value;
    nagi_telemetry_u32 age_ms;
    nagi_telemetry_u32 reserved;
};

typedef char nagi_telemetry_chk_u16[(sizeof(nagi_telemetry_u16) == 2u) ? 1 : -1];
typedef char nagi_telemetry_chk_u32[(sizeof(nagi_telemetry_u32) == 4u) ? 1 : -1];
typedef char nagi_telemetry_chk_u64[(sizeof(nagi_telemetry_u64) == 8u) ? 1 : -1];
typedef char nagi_telemetry_chk_i64[(sizeof(nagi_telemetry_i64) == 8u) ? 1 : -1];
typedef char nagi_telemetry_chk_hdr[(sizeof(struct nagi_telemetry_header) == NAGI_TELEMETRY_HEADER_BYTES) ? 1 : -1];
typedef char nagi_telemetry_chk_ent[(sizeof(struct nagi_telemetry_entry) == NAGI_TELEMETRY_ENTRY_BYTES) ? 1 : -1];
typedef char nagi_telemetry_chk_def[(NAGI_TELEMETRY_DEFAULT_BYTES == 2384u) ? 1 : -1];

#if defined(_MSC_VER)
#define NAGI_TELEMETRY_INLINE static __inline
#else
#define NAGI_TELEMETRY_INLINE static inline
#endif

/* Validate a caller-supplied byte size and compute its entry capacity.
 * Rejects sizes below 80 bytes and sizes with a partial trailing entry. */
NAGI_TELEMETRY_INLINE int
nagi_telemetry_buffer_capacity(unsigned int byte_size, unsigned int *out_capacity)
{
    unsigned int payload;
    if (out_capacity != 0) {
        *out_capacity = 0u;
    }
    if (byte_size < NAGI_TELEMETRY_HEADER_BYTES) {
        return 0;
    }
    payload = byte_size - NAGI_TELEMETRY_HEADER_BYTES;
    if ((payload % NAGI_TELEMETRY_ENTRY_BYTES) != 0u) {
        return 0;
    }
    if (out_capacity != 0) {
        *out_capacity = payload / NAGI_TELEMETRY_ENTRY_BYTES;
    }
    return 1;
}

struct nagi_telemetry_writer {
    struct nagi_telemetry_header *header;
    struct nagi_telemetry_entry *entries;
    nagi_telemetry_u32 capacity;
    nagi_telemetry_u32 count;
    nagi_telemetry_u32 total_count;
};

/* Initialize a writer over a caller-supplied buffer.
 * Zeroes the 80-byte header and leaves unused entry tail bytes untouched. */
NAGI_TELEMETRY_INLINE int
nagi_telemetry_writer_init(struct nagi_telemetry_writer *w, void *buffer, unsigned int byte_size)
{
    unsigned int cap = 0u;
    unsigned int i;
    unsigned char *raw;

    if (w == 0) {
        return 0;
    }
    w->header = 0;
    w->entries = 0;
    w->capacity = 0u;
    w->count = 0u;
    w->total_count = 0u;

    if (buffer == 0 || !nagi_telemetry_buffer_capacity(byte_size, &cap)) {
        return 0;
    }

    raw = (unsigned char *)buffer;
    for (i = 0u; i < NAGI_TELEMETRY_HEADER_BYTES; i++) {
        raw[i] = 0u;
    }

    w->header = (struct nagi_telemetry_header *)buffer;
    w->entries = (cap > 0u)
        ? (struct nagi_telemetry_entry *)(raw + NAGI_TELEMETRY_HEADER_BYTES)
        : 0;
    w->capacity = cap;
    w->count = 0u;
    w->total_count = 0u;

    w->header->command = NAGI_ESCAPE_GET_TELEMETRY;
    w->header->abi_version = NAGI_TELEMETRY_ABI_VERSION;
    w->header->header_bytes = NAGI_TELEMETRY_HEADER_BYTES;
    w->header->entry_bytes = NAGI_TELEMETRY_ENTRY_BYTES;
    w->header->capacity = cap;
    return 1;
}

/* Emit one telemetry entry. Always increments total_count even when truncated.
 * Enforces the fail-closed rule: if NAGI_TELEMETRY_VALID is clear, value is forced to 0.
 * Returns 1 if written to entries[], 0 if truncated or writer is uninitialized. */
NAGI_TELEMETRY_INLINE int
nagi_telemetry_emit(struct nagi_telemetry_writer *w,
                    nagi_telemetry_u16 id,
                    nagi_telemetry_u16 index,
                    nagi_telemetry_u16 unit,
                    nagi_telemetry_u16 flags,
                    nagi_telemetry_i64 value,
                    nagi_telemetry_u32 age_ms)
{
    struct nagi_telemetry_entry *e;
    if (w == 0 || w->header == 0) {
        return 0;
    }
    if (w->total_count < 0xFFFFFFFFu) {
        w->total_count++;
    }
    if (w->count >= w->capacity || w->entries == 0) {
        return 0;
    }
    e = &w->entries[w->count];
    e->id = id;
    e->index = index;
    e->unit = unit;
    e->flags = flags;
    e->value = ((flags & NAGI_TELEMETRY_VALID) != 0u) ? value : 0;
    e->age_ms = age_ms;
    e->reserved = 0u;
    w->count++;
    return 1;
}

/* Emit an explicitly unavailable entry (VALID cleared, value forced to 0). */
NAGI_TELEMETRY_INLINE int
nagi_telemetry_emit_unavailable(struct nagi_telemetry_writer *w,
                                nagi_telemetry_u16 id,
                                nagi_telemetry_u16 index,
                                nagi_telemetry_u16 unit,
                                nagi_telemetry_u16 extra_flags,
                                nagi_telemetry_u32 age_ms)
{
    nagi_telemetry_u16 flags = (nagi_telemetry_u16)((unsigned int)extra_flags & ~NAGI_TELEMETRY_VALID);
    return nagi_telemetry_emit(w, id, index, unit, flags, 0, age_ms);
}

/* Finalize header counts. Returns 1 when all entries fit, 0 when truncated or invalid. */
NAGI_TELEMETRY_INLINE int
nagi_telemetry_writer_finish(struct nagi_telemetry_writer *w)
{
    if (w == 0 || w->header == 0) {
        return 0;
    }
    w->header->capacity = w->capacity;
    w->header->count = w->count;
    w->header->total_count = w->total_count;
    return (w->total_count <= w->capacity) ? 1 : 0;
}

#if defined(__cplusplus)
}
#endif

#endif /* NAGI_TELEMETRY_H */
