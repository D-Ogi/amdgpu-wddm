/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure WDDM History Buffer precision and formatting logic (BD-506 / HLK SimpleETWCheck).
 *
 * Contract: WDK 10.0.26100.0 shared/d3dkmddi.h:
 * - DXGKQAITYPE_HISTORYBUFFERPRECISION (10): fills an array of DXGKARG_HISTORYBUFFERPRECISION
 *   (UINT32 PrecisionBits per node). Valid non-zero values are 32 or 33..64; 0 means unformatted
 *   (forces DxgkDdiFormatHistoryBuffer). When PrecisionBits is 64 (the 64-bit GPU timestamp domain
 *   calibrated by DxgkDdiCalibrateGpuClock), dxgkrnl logs formatted 64-bit timestamps directly.
 * - DxgkDdiFormatHistoryBuffer (DISPATCH_LEVEL): formats raw DXGK_HISTORY_BUFFER payloads into
 *   pFormattedBuffer when called, supporting Offset pagination until Offset returns 0.
 *
 * Pure C header (no WDK dependency) so driver/kmd/test/history_buffer_test.c verifies every edge
 * case on the host and compile-checks under /kernel /W4 /WX. */
#ifndef BC250_HISTORY_BUFFER_H
#define BC250_HISTORY_BUFFER_H

#define BC250_HISTORY_HEADER_BYTES      16u  /* sizeof(DXGK_HISTORY_BUFFER_HEADER) */
#define BC250_HISTORY_PRECISION_64      64u  /* 64-bit GPU timestamp counter */
#define BC250_HISTORY_TIMESTAMP_BYTES   8u   /* sizeof(UINT64) */

#define BC250_HIST_OK                   0
#define BC250_HIST_TOO_SMALL            1
#define BC250_HIST_INVALID_PARAM        2

static __inline unsigned long Bc250HistRd32(const unsigned char* p)
{
    return (unsigned long)p[0]
        | ((unsigned long)p[1] << 8)
        | ((unsigned long)p[2] << 16)
        | ((unsigned long)p[3] << 24);
}

static __inline void Bc250HistWr32(unsigned char* p, unsigned long v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

/* Fill DXGKQAITYPE_HISTORYBUFFERPRECISION output for every queried node entry.
 * PrecisionBits must be 0 or in [32, 64] per WDK DXGKARG_HISTORYBUFFERPRECISION.
 * When HasInput is non-zero, PhysicalAdapterIndex must be 0 (single-adapter LDA=1).
 * OutputDataSize must be at least 4 bytes (one DXGKARG_HISTORYBUFFERPRECISION); every complete
 * 4-byte element in OutputDataSize is written with PrecisionBits (handling both single-element
 * probes and full NbAsymetricProcessingNodes arrays). */
static __inline int Bc250HistoryPrecisionFill(unsigned PrecisionBits, void* OutputData,
                                              unsigned OutputDataSize, int HasInput,
                                              unsigned PhysicalAdapterIndex)
{
    unsigned count, i;
    unsigned char* dst;

    if (HasInput && PhysicalAdapterIndex != 0u) return BC250_HIST_INVALID_PARAM;
    if (PrecisionBits != 0u && (PrecisionBits < 32u || PrecisionBits > 64u)) return BC250_HIST_INVALID_PARAM;
    if (OutputDataSize < 4u) return BC250_HIST_TOO_SMALL;
    if (OutputData == 0) return BC250_HIST_INVALID_PARAM;

    count = OutputDataSize / 4u;
    dst = (unsigned char*)OutputData;
    for (i = 0; i < count; i++)
        Bc250HistWr32(dst + i * 4u, PrecisionBits);
    return BC250_HIST_OK;
}

/* Format contiguous 64-bit timestamps from a DXGK_HISTORY_BUFFER into pFormattedBuffer.
 * Enforces 8-byte alignment of Header.PrivateDataSize, overflow-safe bounds checks against
 * HistoryBufferSize, and Offset pagination (OutNextOffset = 0 when formatting completes). */
static __inline int Bc250HistoryFormat64(const void* HistoryBuf, unsigned HistoryBytes,
                                         void* FormattedBuf, unsigned FormattedBytes,
                                         unsigned InOffset, unsigned* OutNumTimestamps,
                                         unsigned* OutPrecisionBits, unsigned* OutNextOffset)
{
    const unsigned char* src;
    unsigned char* dst;
    unsigned long numTimestamps, privateDataSize;
    unsigned dataOffset, availBytes, availTimestamps, total, cap, rem, copied, i;

    if (OutNumTimestamps != 0) *OutNumTimestamps = 0u;
    if (OutPrecisionBits != 0) *OutPrecisionBits = BC250_HISTORY_PRECISION_64;
    if (OutNextOffset != 0) *OutNextOffset = 0u;

    if (HistoryBuf == 0 || FormattedBuf == 0 || OutNumTimestamps == 0 ||
        OutPrecisionBits == 0 || OutNextOffset == 0)
        return BC250_HIST_INVALID_PARAM;
    if (HistoryBytes < BC250_HISTORY_HEADER_BYTES)
        return BC250_HIST_INVALID_PARAM;

    src = (const unsigned char*)HistoryBuf;
    numTimestamps = Bc250HistRd32(src + 4u);
    privateDataSize = Bc250HistRd32(src + 8u);

    /* WDK DXGK_HISTORY_BUFFER_HEADER: PrivateDataSize must be a multiple of 8 bytes and fit inside
     * the history buffer after the 16-byte header. */
    if ((privateDataSize & 7u) != 0u) return BC250_HIST_INVALID_PARAM;
    if (privateDataSize > HistoryBytes - BC250_HISTORY_HEADER_BYTES) return BC250_HIST_INVALID_PARAM;

    dataOffset = BC250_HISTORY_HEADER_BYTES + (unsigned)privateDataSize;
    availBytes = HistoryBytes - dataOffset;
    availTimestamps = availBytes / BC250_HISTORY_TIMESTAMP_BYTES;
    total = ((unsigned)numTimestamps < availTimestamps) ? (unsigned)numTimestamps : availTimestamps;

    *OutPrecisionBits = BC250_HISTORY_PRECISION_64;
    if (InOffset >= total) {
        *OutNumTimestamps = 0u;
        *OutNextOffset = 0u;
        return BC250_HIST_OK;
    }

    cap = FormattedBytes / BC250_HISTORY_TIMESTAMP_BYTES;
    if (cap == 0u) return BC250_HIST_TOO_SMALL;

    rem = total - InOffset;
    copied = (rem < cap) ? rem : cap;
    dst = (unsigned char*)FormattedBuf;
    src += dataOffset + InOffset * BC250_HISTORY_TIMESTAMP_BYTES;
    for (i = 0; i < copied * BC250_HISTORY_TIMESTAMP_BYTES; i++)
        dst[i] = src[i];

    *OutNumTimestamps = copied;
    *OutNextOffset = (InOffset + copied < total) ? (InOffset + copied) : 0u;
    return BC250_HIST_OK;
}

#endif
