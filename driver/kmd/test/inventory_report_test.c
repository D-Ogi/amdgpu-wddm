/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the actual packer. All input bytes are synthetic. */
#include <stdio.h>
#include <string.h>
#include "inventory_report.h"

#define CHECK(expr) do { if (!(expr)) { printf("FAIL %d %s\n", __LINE__, #expr); return 1; } } while (0)

static unsigned char output[NAGI_REPORT_MAX_BYTES + 2];
static unsigned char resources[NAGI_REPORT_MAX_RESOURCES];
static unsigned char image[NAGI_REPORT_MAX_IMAGE];

/* The last row exercises the two VCN revision flags and the optional comparison. */
static NAGI_INVENTORY_BLOCK rows[NAGI_REPORT_MAX_BLOCKS] = {
    {0x0b000121,  11, 0, 0, 0, 3, 1}, {0x06000121,  42, 0, 0, 0, 3, 1},
    {0x03010421, 271, 0, 0, 0, 5, 1}, {0x0d000421, 255, 0, 0, 0, 6, 1},
    {0x0d000421,   1, 0, 0, 0, 6, 1}, {0x07070021, 108, 0, 0, 0, 6, 1},
    {0x03000121,  34, 0, 0, 0, 3, 1}, {0x06000121,  40, 0, 0, 0, 2, 1},
    {0x05020121,  41, 0, 0, 0, 2, 1}, {0x04000221,  12, 0, 0, 0, 2, 1}
};

static unsigned Read32(const unsigned char* p)
{
    return p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

static void Sum16(unsigned at, unsigned from, unsigned end)
{
    unsigned sum = 0;
    while (from < end) sum += image[from++];
    image[at] = (unsigned char)sum;
    image[at + 1] = (unsigned char)(sum >> 8);
}

static NAGI_INVENTORY_INPUT Example(void)
{
    /* A 64-bit CM_RESOURCE_LIST with memory and one interrupt (wdm.h). */
    static const unsigned char list[] = {
        1,0,0,0, 5,0,0,0, 0,0,0,0, 1,0,1,0, 2,0,0,0,
        3,1,0,0, 0,0,0,1, 0,0,0,0, 0,0,1,0, 0,0,0,0,
        2,1,2,0, 5,0,0,0, 49,0,0,0, 1,0,0,0, 0,0,0,128
    };
    /* binary_header, ip_discovery_header and die_header in discovery.h. */
    unsigned at = 60 + 80 + 4, i, j;
    NAGI_INVENTORY_INPUT in = {
        0x100000002ull, 0x0102030405060708ull, 0x200000000ull, 0x1ffff0000ull,
        {1, 2, 345, 6789}, 0xc0000240u, 0x1002, 0x15bf, 0x17aa, 0x3812, 4, 4, 8, 1, 0xfedcbacdu, 0x321000u,
        resources, sizeof(list), image, 0, rows, 10
    };
    memcpy(resources, list, sizeof(list));
    memcpy(image, "\x07\x14\x21\x28", 4);
    image[4] = 1;
    image[12] = 60;
    memcpy(image + 60, "IPDS", 4);
    image[64] = 4;
    image[72] = 1;
    image[76] = 140;
    image[138] = 1;
    image[142] = (unsigned char)in.BlockCount;
    for (i = 0; i < in.BlockCount; ++i) {
        NAGI_INVENTORY_BLOCK* b = &rows[i];
        b->At = (unsigned short)at;
        image[at++] = (unsigned char)b->HwId;
        image[at++] = (unsigned char)(b->HwId >> 8);
        image[at++] = b->Instance;
        image[at++] = b->Bases;
        image[at++] = (unsigned char)(b->Version >> 24);
        image[at++] = (unsigned char)(b->Version >> 16);
        image[at++] = (unsigned char)((b->Version >> 8) | (b->HwId == 12 ? 0xc0u : 0u));
        image[at++] = 0x21;
        for (j = 0; j < b->Bases * 8u; ++j) image[at++] = (unsigned char)(i + j + 1);
    }
    image[10] = (unsigned char)at;
    image[11] = (unsigned char)(at >> 8);
    image[16] = image[66] = (unsigned char)(at - 60);
    image[17] = image[67] = (unsigned char)((at - 60) >> 8);
    Sum16(14, 60, at);
    Sum16(8, 10, at);
    in.ImageBytes = at;
    return in;
}

/* A failure must leave every byte alone, including the first and last. */
static int Refused(const NAGI_INVENTORY_INPUT* in, unsigned capacity, NAGI_REPORT_RESULT expected)
{
    unsigned written = 1, i;
    memset(output, 0xa5, sizeof(output));
    if (NagiInventoryReportPack(in, output + 1, capacity, &written) != expected || written) return 0;
    for (i = 0; i < sizeof(output); ++i) if (output[i] != 0xa5) return 0;
    return 1;
}

static int Boundaries(NAGI_INVENTORY_INPUT good)
{
    NAGI_INVENTORY_INPUT in;
    unsigned written = 1;
    CHECK(Refused(NULL, 804, NAGI_REPORT_INVALID));
    CHECK(NagiInventoryReportPack(&good, NULL, 804, &written) == NAGI_REPORT_INVALID && !written);
    CHECK(NagiInventoryReportPack(&good, output, 804, NULL) == NAGI_REPORT_INVALID);
    CHECK(Refused(&good, 803, NAGI_REPORT_TOO_SMALL));
#define REJECT(field, value, error) do { in = good; in.field = (value); \
    CHECK(Refused(&in, NAGI_REPORT_MAX_BYTES, NAGI_REPORT_##error)); } while (0)
    REJECT(BlockCount, 257, TOO_LONG);
    REJECT(ImageBytes, 10241, TOO_LONG);
    REJECT(ResourceBytes, 65537, TOO_LONG);
    REJECT(BlockCount, ~0u, TOO_LONG);
    REJECT(ResourceBytes, 0, NO_DATA);
    REJECT(ImageBytes, 0, NO_DATA);
    REJECT(BlockCount, 0, NO_DATA);
    REJECT(Blocks, NULL, NO_DATA);
    REJECT(Image, NULL, NO_DATA);
    REJECT(Resources, NULL, NO_DATA);
    REJECT(Attempt, 0, NO_DATA);
    REJECT(DriverBytes, 0, NO_DATA);
    REJECT(Recorded, 2, INVALID);
    REJECT(Recorded, 0, INVALID);
    REJECT(Time100ns, 0, NO_DATA);
    REJECT(MemoryBytes, 0, NO_DATA);
    REJECT(Vendor, 0, NO_DATA);
    REJECT(Device, 0, NO_DATA);
    REJECT(ImageAt, ~0ull, INVALID);
    REJECT(ImageAt, good.MemoryBytes - good.ImageBytes + 1, INVALID);
    REJECT(BaseBytes, 2, INVALID);
    REJECT(IpVersion, 3, INVALID);
    REJECT(IpVersion, 5, INVALID);
    REJECT(ImageBytes, good.ImageBytes - 1, INVALID);
#undef REJECT
    in = good;
    memset(in.DriverVersion, 0, sizeof(in.DriverVersion));
    CHECK(Refused(&in, 804, NAGI_REPORT_NO_DATA));
    rows[9].Harvest = 3;
    CHECK(Refused(&good, 804, NAGI_REPORT_INVALID));
    rows[9].Harvest = 1;
    rows[9].Instance++;
    CHECK(Refused(&good, 804, NAGI_REPORT_INVALID));
    rows[9].Instance--;
    {
        const NAGI_INVENTORY_BLOCK original = rows[9];
        rows[9] = rows[0];
        CHECK(Refused(&good, 804, NAGI_REPORT_INVALID));
        rows[9] = original;
    }
    rows[9].At = 65535;
    CHECK(Refused(&good, 804, NAGI_REPORT_INVALID));
    return 0;
}

static int Maximum(NAGI_INVENTORY_INPUT in)
{
    unsigned i, written;
    in.ResourceBytes = sizeof(resources);
    in.ImageBytes = sizeof(image);
    in.BlockCount = 256;
    in.ImageAt = in.MemoryBytes - in.ImageBytes;
    for (i = 0; i < in.BlockCount; ++i) {
        rows[i] = rows[0];
        rows[i].At = (unsigned short)(32 * i);
        rows[i].Die = (unsigned char)(i / 16);
        rows[i].Instance = (unsigned char)(i % 16);
        rows[i].Harvest = (unsigned char)(i % 3);
        image[32 * i] = 11;
        image[32 * i + 1] = 0;
        image[32 * i + 2] = rows[i].Instance;
        image[32 * i + 3] = 3;
    }
    memset(output, 0xa5, sizeof(output));
    CHECK(NagiInventoryReportPack(&in, output + 1, NAGI_REPORT_MAX_BYTES, &written) == NAGI_REPORT_OK);
    CHECK(written == 78944 && output[0] == 0xa5 && output[written + 1] == 0xa5);
    for (i = 0; i < in.BlockCount; ++i) {
        const unsigned char* row = output + 1 + 88 + sizeof(resources) + sizeof(image) + i * 12;
        CHECK(row[8] == i / 16 && row[9] == i % 16 && row[11] == i % 3);
    }
    return 0;
}

int main(int argc, char** argv)
{
    NAGI_INVENTORY_INPUT in = Example();
    unsigned written, i;
    unsigned char* p = output + 1;
    FILE* file;

    CHECK(argc == 2);
    memset(output, 0xa5, sizeof(output));
    CHECK(NagiInventoryReportPack(&in, p, 804, &written) == NAGI_REPORT_OK);
    CHECK(written == 804 && output[0] == 0xa5 && p[written] == 0xa5);
    CHECK(memcmp(p, "NAGI\1\0\130\0", 8) == 0 && Read32(p + 8) == written);
    CHECK(Read32(p + 12) == 60 && Read32(p + 16) == 528 && Read32(p + 20) == 10);
    CHECK(Read32(p + 64) == 0xc0000240u);
    CHECK(p[79] == 1 && Read32(p + 80) == in.DriverStamp && Read32(p + 84) == in.DriverBytes);
    CHECK(memcmp(p + 88, resources, 60) == 0);
    CHECK(memcmp(p + 148, image, 528) == 0);
    for (i = 0; i < 10; ++i) {
        unsigned char* row = p + 676 + i * 12;
        CHECK(Read32(row) == rows[i].Version);
        CHECK(Read32(row + 4) == (rows[i].HwId | ((unsigned)rows[i].At << 16)));
        CHECK(row[10] == rows[i].Bases && row[11] == 1);
    }
    CHECK(memcmp(p + 796, "DONE", 4) == 0);
    /* Independent struct.pack and zlib.crc32 over the first 800 bytes. */
    CHECK(Read32(p + 800) == 0xfe300b80u);
    file = fopen(argv[1], "wb");
    CHECK(file && fwrite(p, 1, written, file) == written && fclose(file) == 0);
    CHECK(Boundaries(in) == 0);
    CHECK(Maximum(in) == 0);
    puts("PASS inventory packer");
    return 0;
}
