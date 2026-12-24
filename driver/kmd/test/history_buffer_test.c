/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host unit test for driver/kmd/history_buffer.h (BD-506 / HLK SimpleETWCheck).
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "../history_buffer.h"

static int g_failures;

#define CHECK(cond) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } } while (0)

static void TestPrecisionFill(void)
{
    uint32_t out[4];
    memset(out, 0xCC, sizeof(out));

    // Single-node query (matches qai_bridge.c)
    CHECK(Bc250HistoryPrecisionFill(64u, out, sizeof(uint32_t), 0, 0u) == BC250_HIST_OK);
    CHECK(out[0] == 64u && out[1] == 0xCCCCCCCCu);

    // Multi-node query (3 asymmetric processing nodes: 3D, Copy, Compute)
    memset(out, 0xAA, sizeof(out));
    CHECK(Bc250HistoryPrecisionFill(64u, out, 3u * sizeof(uint32_t), 1, 0u) == BC250_HIST_OK);
    CHECK(out[0] == 64u && out[1] == 64u && out[2] == 64u && out[3] == 0xAAAAAAAAu);

    // 32-bit and 0-bit valid per WDK; 1..31 and >64 invalid
    CHECK(Bc250HistoryPrecisionFill(32u, out, sizeof(uint32_t), 0, 0u) == BC250_HIST_OK && out[0] == 32u);
    CHECK(Bc250HistoryPrecisionFill(0u, out, sizeof(uint32_t), 0, 0u) == BC250_HIST_OK && out[0] == 0u);
    CHECK(Bc250HistoryPrecisionFill(16u, out, sizeof(uint32_t), 0, 0u) == BC250_HIST_INVALID_PARAM);
    CHECK(Bc250HistoryPrecisionFill(65u, out, sizeof(uint32_t), 0, 0u) == BC250_HIST_INVALID_PARAM);

    // Non-zero PhysicalAdapterIndex refused
    CHECK(Bc250HistoryPrecisionFill(64u, out, sizeof(uint32_t), 1, 1u) == BC250_HIST_INVALID_PARAM);

    // Too small, non-multiple-of-4 size, and NULL checks
    CHECK(Bc250HistoryPrecisionFill(64u, out, 3u, 0, 0u) == BC250_HIST_TOO_SMALL);
    CHECK(Bc250HistoryPrecisionFill(64u, NULL, 0u, 0, 0u) == BC250_HIST_TOO_SMALL);
    CHECK(Bc250HistoryPrecisionFill(64u, NULL, 4u, 0, 0u) == BC250_HIST_INVALID_PARAM);
    memset(out, 0x55, sizeof(out));
    CHECK(Bc250HistoryPrecisionFill(64u, out, 6u, 0, 0u) == BC250_HIST_OK);
    CHECK(out[0] == 64u && out[1] == 0x55555555u);
}

static void WriteHeader(unsigned char* buf, uint32_t seq, uint32_t count, uint32_t priv, uint32_t res)
{
    Bc250HistWr32(buf + 0u, seq);
    Bc250HistWr32(buf + 4u, count);
    Bc250HistWr32(buf + 8u, priv);
    Bc250HistWr32(buf + 12u, res);
}

static void TestFormatHistoryBuffer(void)
{
    unsigned char raw[16 + 8 + 5 * 8];
    uint64_t formatted[5];
    unsigned outCount = 99, outPrec = 0, nextOff = 99;

    memset(raw, 0, sizeof(raw));
    WriteHeader(raw, 0x80000001u, 5u, 8u, 0u);
    for (uint64_t i = 0; i < 5; i++) {
        uint64_t ts = 0x100000000ull + i * 1000ull;
        memcpy(raw + 24u + i * 8u, &ts, sizeof(ts));
    }

    // Full single-shot format with 8-byte private data prefix
    memset(formatted, 0, sizeof(formatted));
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, sizeof(formatted), 0u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_OK);
    CHECK(outCount == 5u && outPrec == 64u && nextOff == 0u);
    for (uint64_t i = 0; i < 5; i++)
        CHECK(formatted[i] == 0x100000000ull + i * 1000ull);

    // Paginated format (2 timestamps per call: 0->2->4->0)
    uint64_t page[2];
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), page, sizeof(page), 0u, &outCount, &outPrec, &nextOff) == BC250_HIST_OK);
    CHECK(outCount == 2u && outPrec == 64u && nextOff == 2u);
    CHECK(page[0] == 0x100000000ull && page[1] == 0x1000003E8ull);

    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), page, sizeof(page), nextOff, &outCount, &outPrec, &nextOff) == BC250_HIST_OK);
    CHECK(outCount == 2u && outPrec == 64u && nextOff == 4u);
    CHECK(page[0] == 0x1000007D0ull && page[1] == 0x100000BB8ull);

    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), page, sizeof(page), nextOff, &outCount, &outPrec, &nextOff) == BC250_HIST_OK);
    CHECK(outCount == 1u && outPrec == 64u && nextOff == 0u);
    CHECK(page[0] == 0x100000FA0ull);

    // NumTimestamps exceeding physical buffer capacity clamps cleanly
    WriteHeader(raw, 1u, 1000u, 8u, 0u);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, sizeof(formatted), 0u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_OK);
    CHECK(outCount == 5u && nextOff == 0u);

    // Zero timestamps succeeds with 0 copied
    WriteHeader(raw, 1u, 0u, 0u, 0u);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, sizeof(formatted), 0u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_OK);
    CHECK(outCount == 0u && outPrec == 64u && nextOff == 0u);

    // Unaligned PrivateDataSize rejected
    WriteHeader(raw, 1u, 1u, 4u, 0u);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, sizeof(formatted), 0u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_INVALID_PARAM);

    // PrivateDataSize past HistoryBufferSize rejected (overflow-safe)
    WriteHeader(raw, 1u, 1u, 0xFFFFFFF8u, 0u);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, sizeof(formatted), 0u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_INVALID_PARAM);

    // FormattedBufferSize < 8 bytes when timestamps remain -> TOO_SMALL
    WriteHeader(raw, 1u, 2u, 0u, 0u);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, 4u, 0u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_TOO_SMALL);

    // Short raw buffer, exact-fit PrivateDataSize (0 timestamps left), InOffset >= total, and NULLs
    WriteHeader(raw, 1u, 3u, 0u, 0u);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, sizeof(formatted), 3u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_OK);
    CHECK(outCount == 0u && outPrec == 64u && nextOff == 0u);

    WriteHeader(raw, 1u, 1u, sizeof(raw) - BC250_HISTORY_HEADER_BYTES, 0u);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, sizeof(formatted), 0u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_OK);
    CHECK(outCount == 0u && outPrec == 64u && nextOff == 0u);

    CHECK(Bc250HistoryFormat64(raw, 12u, formatted, sizeof(formatted), 0u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_INVALID_PARAM);
    CHECK(Bc250HistoryFormat64(NULL, sizeof(raw), formatted, sizeof(formatted), 0u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_INVALID_PARAM);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), NULL, sizeof(formatted), 0u,
                                &outCount, &outPrec, &nextOff) == BC250_HIST_INVALID_PARAM);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, sizeof(formatted), 0u,
                                NULL, &outPrec, &nextOff) == BC250_HIST_INVALID_PARAM);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, sizeof(formatted), 0u,
                                &outCount, NULL, &nextOff) == BC250_HIST_INVALID_PARAM);
    CHECK(Bc250HistoryFormat64(raw, sizeof(raw), formatted, sizeof(formatted), 0u,
                                &outCount, &outPrec, NULL) == BC250_HIST_INVALID_PARAM);
}

int main(void)
{
    TestPrecisionFill();
    TestFormatHistoryBuffer();
    if (g_failures == 0) {
        printf("history_buffer_test: all cases passed\n");
        return 0;
    }
    fprintf(stderr, "history_buffer_test: %d failure(s)\n", g_failures);
    return 1;
}
