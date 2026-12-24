/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <string.h>
#include "inventory_report.h"

#if !defined(_KERNEL_MODE) || defined(AMDGPU_WDDM_LAB_FLAVOUR)

static void Put16(unsigned char* p, unsigned n)
{
    p[0] = (unsigned char)n;
    p[1] = (unsigned char)(n >> 8);
}

static void Put32(unsigned char* p, unsigned n)
{
    Put16(p, n);
    Put16(p + 2, n >> 16);
}

static void Put64(unsigned char* p, unsigned long long n)
{
    Put32(p, (unsigned)n);
    Put32(p + 4, (unsigned)(n >> 32));
}

/* One short record per start. This form needs no table or runtime library. */
static unsigned ReportCrc(const unsigned char* p, unsigned bytes)
{
    unsigned crc = 0xffffffffu;
    unsigned bit;

    while (bytes--) {
        crc ^= *p++;
        for (bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

static NAGI_REPORT_RESULT CheckInput(const NAGI_INVENTORY_INPUT* in)
{
    unsigned i;

    if (!in) return NAGI_REPORT_INVALID;
    if (in->ResourceBytes > NAGI_REPORT_MAX_RESOURCES || in->ImageBytes > NAGI_REPORT_MAX_IMAGE ||
        in->BlockCount > NAGI_REPORT_MAX_BLOCKS) return NAGI_REPORT_TOO_LONG;
    if (!in->Resources || !in->ResourceBytes || !in->Image || !in->ImageBytes ||
        !in->Blocks || !in->BlockCount || !in->MemoryBytes || !in->Attempt || !in->Time100ns ||
        !in->Vendor || !in->Device || !in->DriverBytes ||
        !(in->DriverVersion[0] | in->DriverVersion[1] | in->DriverVersion[2] | in->DriverVersion[3]))
        return NAGI_REPORT_NO_DATA;
    if (in->Recorded > 1 || (!in->Recorded && in->Attempt != in->Time100ns)) return NAGI_REPORT_INVALID;
    if (in->ImageAt > in->MemoryBytes || in->ImageBytes > in->MemoryBytes - in->ImageAt ||
        in->IpVersion > 4 || (in->BaseBytes != 4 && !(in->IpVersion == 4 && in->BaseBytes == 8)))
        return NAGI_REPORT_INVALID;

    /* Discovery has already parsed the table. Check the links to the copy
     * that the caller supplied before we put a single byte in the buffer. */
    for (i = 0; i < in->BlockCount; ++i) {
        const NAGI_INVENTORY_BLOCK* b = &in->Blocks[i];
        const unsigned char* row;
        unsigned j;

        if (b->Harvest > NAGI_REPORT_HARVESTED || b->At > in->ImageBytes ||
            8u + (unsigned)b->Bases * in->BaseBytes > in->ImageBytes - b->At) return NAGI_REPORT_INVALID;
        /* A key must name one row in the reader, even for blocks this driver does not use. */
        for (j = 0; j < i; ++j) {
            const NAGI_INVENTORY_BLOCK* prior = &in->Blocks[j];
            if (prior->Die == b->Die && prior->HwId == b->HwId && prior->Instance == b->Instance)
                return NAGI_REPORT_INVALID;
        }
        row = in->Image + b->At;
        if ((row[0] | ((unsigned)row[1] << 8)) != b->HwId || row[2] != b->Instance || row[3] != b->Bases)
            return NAGI_REPORT_INVALID;
    }
    return NAGI_REPORT_OK;
}

NAGI_REPORT_RESULT NagiInventoryReportPack(const NAGI_INVENTORY_INPUT* Input, void* Buffer,
                                            unsigned Capacity, unsigned* Written)
{
    unsigned char* p = (unsigned char*)Buffer;
    NAGI_REPORT_RESULT result;
    unsigned bytes, i;

    if (!Written) return NAGI_REPORT_INVALID;
    *Written = 0;
    result = CheckInput(Input);
    if (result != NAGI_REPORT_OK) return result;
    /* Each term has a fixed upper bound. The sum is at most 78944. */
    bytes = NAGI_REPORT_HEADER_BYTES + Input->ResourceBytes + Input->ImageBytes +
            Input->BlockCount * NAGI_REPORT_BLOCK_BYTES + NAGI_REPORT_END_BYTES;
    if (Capacity < bytes) return NAGI_REPORT_TOO_SMALL;
    if (!Buffer) return NAGI_REPORT_INVALID;

    memcpy(p, "NAGI", 4);
    Put16(p + 4, 1);
    Put16(p + 6, NAGI_REPORT_HEADER_BYTES);
    Put32(p + 8, bytes);
    Put32(p + 12, Input->ResourceBytes);
    Put32(p + 16, Input->ImageBytes);
    Put32(p + 20, Input->BlockCount);
    Put64(p + 24, Input->Attempt);
    Put64(p + 32, Input->Time100ns);
    Put64(p + 40, Input->MemoryBytes);
    Put64(p + 48, Input->ImageAt);
    for (i = 0; i < 4; ++i) Put16(p + 56 + 2 * i, Input->DriverVersion[i]);
    Put32(p + 64, Input->StartStatus);
    Put16(p + 68, Input->Vendor);
    Put16(p + 70, Input->Device);
    Put16(p + 72, Input->SubVendor);
    Put16(p + 74, Input->SubDevice);
    p[76] = Input->Revision;
    p[77] = Input->IpVersion;
    p[78] = Input->BaseBytes;
    p[79] = Input->Recorded;
    Put32(p + 80, Input->DriverStamp);
    Put32(p + 84, Input->DriverBytes);

    p += NAGI_REPORT_HEADER_BYTES;
    memcpy(p, Input->Resources, Input->ResourceBytes);
    p += Input->ResourceBytes;
    memcpy(p, Input->Image, Input->ImageBytes);
    p += Input->ImageBytes;
    for (i = 0; i < Input->BlockCount; ++i) {
        const NAGI_INVENTORY_BLOCK* b = &Input->Blocks[i];
        Put32(p, b->Version);
        Put16(p + 4, b->HwId);
        Put16(p + 6, b->At);
        p[8] = b->Die;
        p[9] = b->Instance;
        p[10] = b->Bases;
        p[11] = b->Harvest;
        p += NAGI_REPORT_BLOCK_BYTES;
    }
    memcpy(p, "DONE", 4);
    Put32(p + 4, ReportCrc((const unsigned char*)Buffer, bytes - 4));
    *Written = bytes;
    return NAGI_REPORT_OK;
}
#endif
