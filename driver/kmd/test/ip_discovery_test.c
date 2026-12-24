/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The reader of the IP discovery table (driver/kmd/ip_discovery.c) on the host.
 *
 *   ip_discovery_test.exe <ip-discovery.bin of the BC-250> <ip_discovery.txt, the list that amdgpu made of it>
 *
 * The positive control has two independent sources: the bytes that Linux copied on one BC-250, and the blocks that the
 * amdgpu driver of Linux read from the same table. After it, each rule of the reader gets a table that breaks only this
 * rule. The checksums of that table are right again, so that the answer must name the rule and not a checksum. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asic_ip.h"
#include "ip_discovery.h"

static int g_Checks, g_Failures;
#define CHECK(x) do { g_Checks++; if (!(x)) { g_Failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* The table of the BC-250: where its parts are (tools/trace, docs/facts; the reader finds them by itself). */
#define UNIT_BYTES    1100u
#define UNIT_IP_TABLE 60u
#define UNIT_IP_BYTES 804u
#define UNIT_DIE      140u
#define UNIT_GC_TABLE 864u
#define UNIT_HARVEST  964u
#define LIST          12u          /* the list of tables in the first form of the header */

static unsigned char g_Unit[BC250_IP_IMAGE_BYTES];
static BC250_IP_TABLE g_Table, g_Other;

static unsigned Get16(const unsigned char* p) { return p[0] | (unsigned)p[1] << 8; }
static unsigned Get32(const unsigned char* p) { return Get16(p) | Get16(p + 2) << 16; }
static void Put16(unsigned char* p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void Put32(unsigned char* p, unsigned v) { Put16(p, v); Put16(p + 2, v >> 16); }

static unsigned Sum(const unsigned char* image, unsigned at, unsigned bytes)
{
    unsigned sum = 0;
    for (; bytes != 0 && at < BC250_IP_IMAGE_BYTES; at++, bytes--) sum += image[at];
    return sum & 0xFFFFu;
}

/* Makes the sum of the image right again. */
static void SealImage(unsigned char* image)
{
    unsigned bytes = Get16(image + 10);
    if (bytes >= 10u) Put16(image + 8, Sum(image, 10, bytes - 10u));
}

/* The same for the first four tables and then the image. The places come from the image itself, as far as they are in it. */
static void Seal(unsigned char* image)
{
    unsigned second = Get16(image + 4) == 2u, list = second ? 16u : LIST, tables = second ? Get16(image + 12) : 6u, id;

    for (id = 0; id < 4u && id < tables; id++) {
        unsigned char* info = image + list + id * 8u;
        unsigned at = Get16(info), bytes;
        if (at == 0 || at + 12u > BC250_IP_IMAGE_BYTES) continue;
        bytes = id == 0 ? Get16(image + at + 6) : id == 2u ? 136u : Get32(image + at + 8);
        Put16(info + 2, Sum(image, at, bytes));
    }
    SealImage(image);
}

static void Unit(void) { memcpy(g_Table.Image, g_Unit, sizeof(g_Unit)); }

static int Refused(const char* fault)
{
    int answer = Bc250IpTableCheck(&g_Table);
    if (answer == BC250_IP_DAMAGED && g_Table.Count == 0 && g_Table.Fault && strcmp(g_Table.Fault, fault) == 0) return 1;
    printf("  answer %d, %u blocks, fault '%s', expected '%s'\n", answer, g_Table.Count,
           g_Table.Fault ? g_Table.Fault : "none", fault);
    return 0;
}

static const BC250_IP_BLOCK* Block(unsigned hwId, unsigned instance)
{
    unsigned i;
    for (i = 0; i < g_Table.Count; i++)
        if (g_Table.Blocks[i].HwId == hwId && g_Table.Blocks[i].Instance == instance) return &g_Table.Blocks[i];
    return NULL;
}

/* The list of amdgpu: "ip_discovery/die/<die>/<hw_id>/<instance>/<name> <value>". */
static void TestUnit(const char* list)
{
    char line[512];
    unsigned records = 0, bases = 0, version[3] = { 0 };
    FILE* f = NULL;

    Unit();
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD);
    CHECK(g_Table.Fault == NULL && g_Table.Bytes == UNIT_BYTES && g_Table.Version == 2u && g_Table.BaseBytes == 4u);
    CHECK(g_Table.Count == 38u);

    if (fopen_s(&f, list, "r") != 0 || f == NULL) { CHECK(!"the list of amdgpu opens"); return; }
    while (fgets(line, sizeof(line), f)) {
        unsigned die, hwId, instance, value, at = 0;
        char name[32];
        const BC250_IP_BLOCK* block;

        if (sscanf_s(line, "ip_discovery/die/%u/%u/%u/%31s%n", &die, &hwId, &instance, name, (unsigned)sizeof(name), &at) != 4)
            continue;
        block = Block(hwId, instance);
        CHECK(block != NULL && block->Die == die);
        if (!block) continue;
        if (strcmp(name, "base_addr") == 0) {
            unsigned index = 0, base = 0;
            char* p = line + at;
            for (;;) {
                char* end = NULL;
                unsigned long want = strtoul(p, &end, 16);
                if (end == p) break;
                CHECK(Bc250IpTableBase(&g_Table, block, index, &base) && base == want);
                p = end;
                index++;
                bases++;
            }
            CHECK(index == block->Bases);
            CHECK(!Bc250IpTableBase(&g_Table, block, index, &base));
            records++;
        } else {
            value = strtoul(line + at, NULL, 0);
            if (strcmp(name, "num_base_addresses") == 0) CHECK(value == block->Bases);
            if (strcmp(name, "major") == 0) version[0] = value;
            if (strcmp(name, "minor") == 0) version[1] = value;
            if (strcmp(name, "revision") == 0) {        /* the last name of one block */
                version[2] = value;
                CHECK(block->Version == BC250_IP_VERSION(version[0], version[1], version[2]));
            }
        }
    }
    fclose(f);
    CHECK(records == 38u && bases > 100u);
    printf("the BC-250: %u blocks and %u bases equal to the list of amdgpu\n", records, bases);
}

/* What stands behind the end of the image has no part in the answer: twice the same image, with two other tails. */
static int SameWithOtherTail(const unsigned char* image)
{
    unsigned bytes = Get16(image + 10), i, base[2];
    int answer[2];

    if (bytes > BC250_IP_IMAGE_BYTES || bytes < LIST) bytes = LIST;
    memcpy(g_Table.Image, image, BC250_IP_IMAGE_BYTES);
    memcpy(g_Other.Image, image, BC250_IP_IMAGE_BYTES);
    memset(g_Table.Image + bytes, 0x00, BC250_IP_IMAGE_BYTES - bytes);
    memset(g_Other.Image + bytes, 0xFF, BC250_IP_IMAGE_BYTES - bytes);
    answer[0] = Bc250IpTableCheck(&g_Table);
    answer[1] = Bc250IpTableCheck(&g_Other);
    if (answer[0] != answer[1] || g_Table.Count != g_Other.Count || g_Table.Fault != g_Other.Fault ||
        memcmp(g_Table.Blocks, g_Other.Blocks, g_Table.Count * sizeof(g_Table.Blocks[0])) != 0) return 0;
    if (answer[0] != BC250_IP_GOOD) return g_Table.Count == 0;
    for (i = 0; i < g_Table.Count; i++) {
        const BC250_IP_BLOCK* block = &g_Table.Blocks[i];
        unsigned index;
        if (block->At + 8u + block->Bases * g_Table.BaseBytes > g_Table.Bytes) return 0;
        for (index = 0; index < block->Bases; index++)
            if (!Bc250IpTableBase(&g_Table, block, index, &base[0]) || !Bc250IpTableBase(&g_Other, block, index, &base[1]) ||
                base[0] != base[1]) return 0;
        if (Bc250IpTableBase(&g_Table, block, index, &base[0])) return 0;
    }
    return 1;
}

static void TestImage(void)
{
    unsigned char* image = g_Table.Image;

    memset(image, 0, BC250_IP_IMAGE_BYTES);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_MISSING && g_Table.Fault == NULL && g_Table.Count == 0);
    memset(image, 0xFF, BC250_IP_IMAGE_BYTES);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_MISSING && g_Table.Fault == NULL && g_Table.Count == 0);
    Unit(); image[0] ^= 1u;
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_MISSING && g_Table.Count == 0);

    /* The right signature with nothing behind it, as a copy that ended early would have it. */
    memset(image, 0, BC250_IP_IMAGE_BYTES); Put32(image, Get32(g_Unit));
    CHECK(Refused("the length of the image"));

    Unit(); Put16(image + 4, 3u); Seal(image);       CHECK(Refused("the version of the image"));
    Unit(); Put16(image + 10, 10241u);               CHECK(Refused("the length of the image"));
    Unit(); Put16(image + 10, 9u);                   CHECK(Refused("the length of the image"));
    Unit(); image[UNIT_BYTES - 1u] ^= 1u;            CHECK(Refused("the checksum of the image"));
    Unit(); Put16(image + 8, Get16(image + 8) + 1u); CHECK(Refused("the checksum of the image"));
    Unit(); Put16(image + 10, UNIT_BYTES - 1u); SealImage(image);       /* the last table is one byte too long now */
    CHECK(Refused("a table ends behind the end of the image"));
    Unit(); Put16(image + 10, 40u); SealImage(image);                   /* the list of tables is cut */
    CHECK(Refused("a table begins behind the end of the image"));
    Unit(); Put16(image + 10, 10u); SealImage(image);
    CHECK(Refused("the list of tables ends behind the end of the image"));
}

static void TestTables(void)
{
    unsigned char* image = g_Table.Image;
    static const unsigned place[3] = { UNIT_IP_TABLE, UNIT_GC_TABLE, UNIT_HARVEST };
    unsigned id;

    for (id = 0; id < 3u; id++) {
        Unit(); image[place[id] + 13u] ^= 1u; SealImage(image);         CHECK(Refused("the checksum of a table"));
        Unit(); image[place[id]] ^= 1u; Seal(image);                    CHECK(Refused("a table has another signature"));
        Unit(); Put16(image + LIST + id * 8u, UNIT_BYTES - 3u); SealImage(image);
        CHECK(Refused("a table begins behind the end of the image"));
    }
    Unit(); Put16(image + UNIT_IP_TABLE + 6u, UNIT_BYTES - UNIT_IP_TABLE + 1u); Seal(image);
    CHECK(Refused("a table ends behind the end of the image"));
    Unit(); Put32(image + UNIT_GC_TABLE + 8u, 0xFFFFFFFFu); SealImage(image);
    CHECK(Refused("a table ends behind the end of the image"));

    /* A table that is not there is no fault, but the one with the blocks must be there. */
    Unit(); Put32(image + LIST + 8u, 0); Put32(image + LIST + 16u, 0); SealImage(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && g_Table.Count == 38u);
    Unit(); Put32(image + LIST, 0); SealImage(image);                   CHECK(Refused("no IP table in the image"));

    Unit(); Put16(image + UNIT_IP_TABLE + 4u, 5u); Seal(image);         CHECK(Refused("the version of the IP table"));
    Unit(); Put16(image + UNIT_IP_TABLE + 6u, 79u); Seal(image);        CHECK(Refused("the length of the IP table"));
    Unit(); Put16(image + UNIT_IP_TABLE + 12u, 0); Seal(image);         CHECK(Refused("the number of dies"));
    Unit(); Put16(image + UNIT_IP_TABLE + 12u, 17u); Seal(image);       CHECK(Refused("the number of dies"));
}

static void TestBlocks(void)
{
    unsigned char* image = g_Table.Image;
    unsigned last;

    Unit(); Put16(image + UNIT_IP_TABLE + 16u, UNIT_DIE - 1u); Seal(image);
    CHECK(Refused("a die begins before the end of the table header"));
    Unit(); Put16(image + UNIT_IP_TABLE + 16u, UNIT_IP_TABLE + UNIT_IP_BYTES - 3u); Seal(image);
    CHECK(Refused("a die begins behind the end of the IP table"));
    Unit(); Put16(image + UNIT_DIE, 1u); Seal(image);                   CHECK(Refused("the number of a die"));
    Unit(); Put16(image + UNIT_IP_TABLE + 12u, 2u); Seal(image);        /* the second die has no place in the header */
    CHECK(Refused("a die begins before the end of the table header"));

    /* One block more than the table has. Its place is the GC table, which is inside the image. */
    Unit(); Put16(image + UNIT_DIE + 2u, 39u); Seal(image);
    CHECK(Refused("a block ends behind the end of the IP table"));
    /* One base more in the last block. */
    Unit();
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD);
    last = g_Table.Blocks[37].At;
    CHECK(last + 8u + g_Table.Blocks[37].Bases * 4u == UNIT_GC_TABLE);
    image[last + 3u]++; Seal(image);                                    CHECK(Refused("a block ends behind the end of the IP table"));
    Unit(); image[last + 3u] = 255u; Seal(image);                       CHECK(Refused("a block ends behind the end of the IP table"));
    /* One block less is another table, and still a whole one. */
    Unit(); Put16(image + UNIT_DIE + 2u, 37u); Seal(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && g_Table.Count == 37u);

    /* Before version 3 the last byte of a record is no part of the version. */
    Unit(); image[UNIT_DIE + 4u + 7u] = 0x21u; Seal(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && (g_Table.Blocks[0].Version & 0xFFu) == 0);
    /* The two high bits of a VCN revision are no part of the version. The same bits of another block are. */
    Unit();
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && Block(12u, 0) != NULL && Block(11u, 0) != NULL);
    if (Block(12u, 0) && Block(11u, 0)) {
        unsigned vcn = Block(12u, 0)->At, gc = Block(11u, 0)->At;
        image[vcn + 6u] |= 0xC0u; image[gc + 6u] |= 0x40u; Seal(image);
        CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD);
        CHECK(Block(12u, 0) && Block(12u, 0)->Version == BC250_IP_VERSION(2, 0, 3));
        CHECK(Block(11u, 0) && Block(11u, 0)->Version == BC250_IP_VERSION(10, 1, 0x43));
        CHECK(image[vcn + 6u] == 0xC3u);                                /* the copy keeps what the chip says */
    }
}

/* An image in the second form of the header: one IP table of the given version with the given blocks on each die. */
static void Build(unsigned version, unsigned wide, unsigned dies, unsigned blocks, unsigned bases)
{
    unsigned char* image = g_Table.Image;
    unsigned at = 16u + 8u, die, i, k, table = at;

    memset(image, 0, BC250_IP_IMAGE_BYTES);
    Put32(image, 0x28211407u); Put16(image + 4, 2u); Put16(image + 12, 1u);
    Put16(image + 16, table);
    Put32(image + table, 0x53445049u); Put16(image + table + 4, version); Put16(image + table + 12, dies);
    image[table + 78u] = (unsigned char)wide;
    at += 80u;
    for (die = 0; die < dies; die++) {
        Put16(image + table + 14u + die * 4u, die); Put16(image + table + 16u + die * 4u, at);
        Put16(image + at, die); Put16(image + at + 2u, blocks);
        at += 4u;
        for (i = 0; i < blocks; i++) {
            Put16(image + at, 11u + i); image[at + 2u] = (unsigned char)die; image[at + 3u] = (unsigned char)bases;
            image[at + 4u] = 11u; image[at + 5u] = 5u; image[at + 6u] = 2u; image[at + 7u] = 0x43u;
            at += 8u;
            for (k = 0; k < bases; k++) {
                Put32(image + at, 0xC0001000u + die * 0x100u + i * 0x10u + k);
                if (wide) Put32(image + at + 4u, 0x12345678u);
                at += wide ? 8u : 4u;
            }
        }
    }
    Put16(image + table + 6, at - table);
    Put16(image + 10, at);
    Seal(image);
}

/* The unit supplies a real table layout. Change its version and disabled list in the test copy only. */
static void TestHarvest(void)
{
    unsigned char* image = g_Table.Image;
    unsigned char* entries = image + UNIT_HARVEST + 8;
    unsigned gc, i;

    Unit();
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD);
    if (!Block(11u, 0) || !Block(12u, 0) || !Block(271u, 0)) { CHECK(0); return; }
    gc = Block(11u, 0)->At;
    CHECK(Block(11u, 0)->Harvest == BC250_IP_UNKNOWN);  /* legacy GC and record format */
    image[gc + 4] = 11;
    memset(entries, 0, 128);
    Seal(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && Block(11u, 0)->Harvest == BC250_IP_PRESENT);
    Put16(entries, 271); entries[2] = 1;
    Seal(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && Block(271u, 0)->Harvest == BC250_IP_DISABLED);
    Put16(entries, 12); entries[2] = 1;
    Seal(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && Block(12u, 0)->Harvest == BC250_IP_PRESENT);
    entries[2] = 0;
    Seal(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && Block(12u, 0)->Harvest == BC250_IP_DISABLED);
    CHECK(Block(11u, 0)->Harvest == BC250_IP_PRESENT);
    for (i = 1; i < 32; ++i) { Put16(entries + 4 * i, 11); entries[4 * i + 2] = (unsigned char)(31 - i); }
    Seal(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && Block(11u, 0)->Harvest == BC250_IP_DISABLED);
    entries[2] = 32;
    Seal(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && Block(11u, 0)->Harvest == BC250_IP_UNKNOWN);
    entries[2] = 0;
    SealImage(image);
    CHECK(Refused("the checksum of a table"));
    Put16(image + LIST + 16, 0);
    SealImage(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && Block(12u, 0)->Harvest == BC250_IP_UNKNOWN);
}

static void TestForms(void)
{
    unsigned base = 0;
    unsigned char* image = g_Table.Image;

    Build(3u, 0, 2u, 3u, 2u);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && g_Table.Count == 6u && g_Table.Version == 3u && g_Table.BaseBytes == 4u);
    CHECK(g_Table.Blocks[0].Version == BC250_IP_VERSION_FULL(11, 5, 2, 4, 3) && g_Table.Blocks[0].HwId == 11u);
    CHECK(g_Table.Blocks[5].Die == 1u && g_Table.Blocks[5].HwId == 13u && g_Table.Blocks[5].Instance == 1u);
    CHECK(Bc250IpTableBase(&g_Table, &g_Table.Blocks[5], 1u, &base) && base == 0xC0001121u);
    CHECK(!Bc250IpTableBase(&g_Table, &g_Table.Blocks[5], 2u, &base));

    Build(4u, 0, 1u, 2u, 3u);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && g_Table.BaseBytes == 4u);
    CHECK(Bc250IpTableBase(&g_Table, &g_Table.Blocks[1], 2u, &base) && base == 0xC0001012u);
    /* Bases with 64 bits: Linux takes the low half and clears its two high bits. */
    Build(4u, 1u, 1u, 2u, 3u);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && g_Table.BaseBytes == 8u && g_Table.Count == 2u);
    CHECK(Bc250IpTableBase(&g_Table, &g_Table.Blocks[1], 2u, &base) && base == 0x00001012u);
    CHECK(!Bc250IpTableBase(&g_Table, &g_Table.Blocks[1], 3u, &base));
    /* The bit has a meaning only in version 4: before it, the same two bytes are padding. */
    Build(3u, 0, 1u, 2u, 3u); image[24u + 78u] = 1u; Seal(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && g_Table.BaseBytes == 4u);

    Build(3u, 0, 16u, 16u, 0);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_GOOD && g_Table.Count == 256u && g_Table.Blocks[255].Die == 15u);
    Build(3u, 0, 1u, 257u, 0);
    CHECK(Refused("more blocks than this driver holds"));

    /* The second form says how many tables it has. */
    Build(3u, 0, 1u, 1u, 1u); Put16(image + 12, 0); SealImage(image);
    CHECK(Refused("no IP table in the image"));
    Build(3u, 0, 1u, 1u, 1u); Put16(image + 12, 3u); Put16(image + 24, 0);  /* the "second table" is the first one itself */
    SealImage(image);
    CHECK(Bc250IpTableCheck(&g_Table) == BC250_IP_DAMAGED && g_Table.Count == 0);
    Build(3u, 0, 1u, 1u, 1u); Put16(image + 10, 20u); SealImage(image);
    CHECK(Refused("the list of tables ends behind the end of the image"));
    /* A version-2 header is 16 bytes; a shorter image must fail on length without reading num_tables behind binary_size. */
    {
        static const unsigned shortSizes[] = { 10u, 12u, 13u, 15u };
        unsigned s;
        for (s = 0; s < sizeof(shortSizes) / sizeof(shortSizes[0]); s++) {
            unsigned char copy[BC250_IP_IMAGE_BYTES];
            Build(3u, 0, 1u, 1u, 1u); Put16(image + 10, shortSizes[s]); SealImage(image);
            memcpy(copy, image, sizeof(copy));
            CHECK(Refused("the length of the image"));
            CHECK(SameWithOtherTail(copy));
        }
    }
}

/* Random damage with right checksums: the reader gives an answer, never reads behind the end, and a good answer has only
 * blocks inside of the table. */
static void TestDamage(void)
{
    static unsigned char image[BC250_IP_IMAGE_BYTES];
    unsigned state = 0x2F6E2B1u, round, good = 0, refused = 0, bad = 0;

    CHECK(SameWithOtherTail(g_Unit));
    for (round = 0; round < 60000u; round++) {
        unsigned changes, i;
        memcpy(image, g_Unit, sizeof(image));
        state ^= state << 13; state ^= state >> 17; state ^= state << 5;
        changes = 1u + (state & 3u);
        for (i = 0; i < changes; i++) {
            unsigned at;
            state ^= state << 13; state ^= state >> 17; state ^= state << 5;
            /* Half of the changes hit the two headers and the first records, where the lengths are. */
            at = (state & 1u) ? 4u + (state >> 8) % 160u : 4u + (state >> 8) % (UNIT_BYTES - 4u);
            image[at] = (unsigned char)(state >> 24);
        }
        Seal(image);
        if (!SameWithOtherTail(image)) { if (bad++ == 0) printf("  round %u, fault '%s'\n", round, g_Table.Fault ? g_Table.Fault : "none"); }
        else if (g_Table.Fault) refused++;
        else good++;
    }
    CHECK(bad == 0);
    CHECK(good > 1000u && refused > 1000u);
    printf("random damage: %u tables good, %u refused, %u wrong answers\n", good, refused, bad);
}

int main(int argc, char** argv)
{
    FILE* f = NULL;
    size_t read = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 3 || fopen_s(&f, argv[1], "rb") != 0 || f == NULL) { printf("FAIL line %d: the two files\n", __LINE__); return 2; }
    read = fread(g_Unit, 1, sizeof(g_Unit), f);
    fclose(f);
    CHECK(read == sizeof(g_Unit));
    TestUnit(argv[2]);
    TestImage();
    TestTables();
    TestBlocks();
    TestHarvest();
    TestForms();
    TestDamage();
    printf("%s ip_discovery: %d checks, %d failures\n", g_Failures ? "FAIL" : "PASS", g_Checks, g_Failures);
    return g_Failures ? 1 : 0;
}
