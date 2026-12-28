/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host unit and adversarial contract tests for driver/kmd/phoenix_dcn314_scanout.h:
 *   - Phoenix 39-block v4 IP discovery parsing via real driver/kmd/ip_discovery.c
 *     and DMU 3.1.4 / MMHUB 3.0.1 / NBIO 7.7.0 base extraction (32-bit and 64-bit bases)
 *   - DCN 3.1.4 pipe register BAR5 dword offset arithmetic, bounds and uint32 wrap rejection
 *   - DCN 3.1.4 active-plane scanout decoding (quiet blanked, partial blank, active 1200x1920,
 *     DCC metadata, non-zero VMID fail-closed, VRAM bounds, zero dimensions, 64-bpp formats)
 *   - Pinned 12-blob Phoenix firmware manifest lookup and rejection of unknown / BC-250 /
 *     path-traversal / NULL inputs.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LITTLEENDIAN_CPU
#define __packed
#define __counted_by(member)
#define DECLARE_FLEX_ARRAY(type, name) type name[1]
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4200 4201 4214)
#endif
#include "discovery.h"
#include "soc15_hw_ip.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "phoenix_dcn314_scanout.h"

static unsigned g_checks = 0u;
static unsigned g_failures = 0u;

#define CHECK(expr)                                                               \
    do {                                                                          \
        g_checks++;                                                               \
        if (!(expr)) {                                                            \
            g_failures++;                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);       \
        }                                                                         \
    } while (0)

#include "phoenix_dcn314_trial_test.h"

static uint16_t
Sum16(const unsigned char *bytes, unsigned count)
{
    unsigned i;
    unsigned sum = 0u;

    for (i = 0u; i < count; i++) {
        sum += bytes[i];
    }
    return (uint16_t)(sum & 0xFFFFu);
}

static int
IsAllZero(const void *buf, size_t n)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t i;

    for (i = 0u; i < n; i++) {
        if (p[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

typedef struct _SYNTH_IP_SPEC {
    uint16_t HwId;
    uint8_t  Instance;
    uint8_t  Major;
    uint8_t  Minor;
    uint8_t  Revision;
    uint8_t  Variant;
    uint8_t  SubRev;
    uint8_t  BaseCount;
    uint32_t Bases[NAGI_PHX_MAX_BASES];
} SYNTH_IP_SPEC;

/* Build a realistic 39-block Phoenix v4 IP discovery binary image (13 Phoenix IP blocks
 * + 26 distinct non-Phoenix SoC blocks) with valid table/binary checksums and optional
 * HARVEST_INFO table, directly consumable by Bc250IpTableCheck(). */
static void
BuildPhoenix39Image(BC250_IP_TABLE *table,
                    uint16_t harvestHwid,
                    uint8_t harvestInst,
                    int base64Bit,
                    int includeHarvestTable)
{
    static const SYNTH_IP_SPEC kPhoenixSpecs[] = {
        { NAGI_PHX_HWID_GC,     0u, 11u, 0u, 1u, 0u, 0u, 3u, { 0x00001260u, 0x0000A000u, 0x0001C000u } },
        { NAGI_PHX_HWID_MMHUB,  0u,  3u, 0u, 1u, 0u, 0u, 3u, { 0x0001A000u, 0x00024080u, 0x00030000u } },
        { NAGI_PHX_HWID_HDP,    0u,  5u, 2u, 1u, 0u, 0u, 2u, { 0x00000F20u, 0x00000F40u } },
        { NAGI_PHX_HWID_NBIF,   0u,  7u, 7u, 0u, 0u, 0u, 6u, { 0x00000000u, 0x00000014u, 0x00000D20u, 0x00010400u, 0x00011000u, 0x00012000u } },
        { NAGI_PHX_HWID_OSSSYS, 0u,  6u, 0u, 1u, 0u, 0u, 2u, { 0x000010A0u, 0x00001100u } },
        { NAGI_PHX_HWID_SDMA0,  0u,  6u, 0u, 1u, 0u, 0u, 3u, { 0x00001260u, 0x0000A000u, 0x0001C000u } },
        { NAGI_PHX_HWID_MP0,    0u, 13u, 0u, 4u, 0u, 0u, 2u, { 0x00016000u, 0x00017000u } },
        { NAGI_PHX_HWID_MP1,    0u, 13u, 0u, 4u, 0u, 0u, 2u, { 0x00016000u, 0x00017200u } },
        { NAGI_PHX_HWID_DMU,    0u,  3u, 1u, 4u, 0u, 0u, 5u, { 0x00000012u, 0x000000C0u, 0x000034C0u, 0x00009000u, 0x0002403Cu } },
        { NAGI_PHX_HWID_SMUIO,  0u, 13u, 0u, 6u, 0u, 0u, 2u, { 0x00016800u, 0x00016A00u } },
        { NAGI_PHX_HWID_ATHUB,  0u,  3u, 0u, 1u, 0u, 0u, 2u, { 0x00000C20u, 0x00000C40u } },
        { NAGI_PHX_HWID_LSDMA,  0u,  6u, 0u, 1u, 0u, 0u, 2u, { 0x00001260u, 0x0000A000u } },
        { NAGI_PHX_HWID_VCN,    0u,  4u, 0u, 2u, 0u, 1u, 3u, { 0x00007800u, 0x00007E00u, 0x00008000u } }
    };
    const unsigned phxCount = (unsigned)(sizeof(kPhoenixSpecs) / sizeof(kPhoenixSpecs[0]));
    const unsigned extraCount = 26u; /* 13 + 26 = 39 total blocks */
    const unsigned totalIps = phxCount + extraCount;
    binary_header binHdr;
    ip_discovery_header ipHdr;
    die_header dieHdr;
    harvest_table harv;
    unsigned ipOff;
    unsigned dieOff;
    unsigned off;
    unsigned harvOff;
    unsigned i;
    unsigned b;

    memset(table, 0, sizeof(*table));
    memset(&binHdr, 0, sizeof(binHdr));
    memset(&ipHdr, 0, sizeof(ipHdr));
    memset(&dieHdr, 0, sizeof(dieHdr));
    memset(&harv, 0, sizeof(harv));

    ipOff = (unsigned)sizeof(binary_header);
    dieOff = ipOff + (unsigned)sizeof(ip_discovery_header);
    off = dieOff + (unsigned)sizeof(die_header);

    for (i = 0u; i < totalIps; i++) {
        ip_v3 rec;
        memset(&rec, 0, sizeof(rec));
        if (i < phxCount) {
            const SYNTH_IP_SPEC *sp = &kPhoenixSpecs[i];
            rec.hw_id = sp->HwId;
            rec.instance_number = sp->Instance;
            rec.num_base_address = sp->BaseCount;
            rec.major = sp->Major;
            rec.minor = sp->Minor;
            rec.revision = sp->Revision;
            if (sp->HwId == NAGI_PHX_HWID_VCN) {
                rec.revision |= 0xC0u;
            }
            rec.sub_revision = sp->SubRev;
            rec.variant = sp->Variant;
            memcpy(table->Image + off, &rec, sizeof(rec));
            off += (unsigned)sizeof(rec);
            for (b = 0u; b < sp->BaseCount; b++) {
                if (base64Bit) {
                    uint64_t rawBase = (uint64_t)sp->Bases[b] | 0xC0000000ull;
                    memcpy(table->Image + off, &rawBase, sizeof(rawBase));
                    off += (unsigned)sizeof(rawBase);
                } else {
                    uint32_t rawBase32 = sp->Bases[b];
                    memcpy(table->Image + off, &rawBase32, sizeof(rawBase32));
                    off += (unsigned)sizeof(rawBase32);
                }
            }
        } else {
            uint16_t otherHwid = (uint16_t)(500u + (i - phxCount));
            rec.hw_id = otherHwid;
            rec.instance_number = 0u;
            rec.num_base_address = 1u;
            rec.major = 1u;
            rec.minor = 0u;
            rec.revision = 0u;
            memcpy(table->Image + off, &rec, sizeof(rec));
            off += (unsigned)sizeof(rec);
            if (base64Bit) {
                uint64_t rawBase = 0x00004000ull + ((uint64_t)(i - phxCount) * 0x10ull);
                memcpy(table->Image + off, &rawBase, sizeof(rawBase));
                off += (unsigned)sizeof(rawBase);
            } else {
                uint32_t rawBase32 = 0x00004000u + ((i - phxCount) * 0x10u);
                memcpy(table->Image + off, &rawBase32, sizeof(rawBase32));
                off += (unsigned)sizeof(rawBase32);
            }
        }
    }

    dieHdr.die_id = 0u;
    dieHdr.num_ips = (uint16_t)totalIps;
    memcpy(table->Image + dieOff, &dieHdr, sizeof(dieHdr));

    ipHdr.signature = DISCOVERY_TABLE_SIGNATURE;
    ipHdr.version = 4u;
    ipHdr.size = (uint16_t)(off - ipOff);
    ipHdr.id = 0x15BFu;
    ipHdr.num_dies = 1u;
    ipHdr.die_info[0].die_id = 0u;
    ipHdr.die_info[0].die_offset = (uint16_t)dieOff;
    ipHdr.base_addr_64_bit = base64Bit ? 1u : 0u;
    memcpy(table->Image + ipOff, &ipHdr, sizeof(ipHdr));

    harvOff = off;
    if (includeHarvestTable) {
        harv.header.signature = HARVEST_TABLE_SIGNATURE;
        harv.header.version = 1u;
        if (harvestHwid != 0u) {
            harv.list[0].hw_id = harvestHwid;
            harv.list[0].number_instance = harvestInst;
        }
        memcpy(table->Image + harvOff, &harv, sizeof(harv));
        off += (unsigned)sizeof(harv);
    }

    binHdr.binary_signature = BINARY_SIGNATURE;
    binHdr.version_major = 0u;
    binHdr.version_minor = 1u;
    binHdr.binary_size = (uint16_t)off;
    binHdr.table_list[IP_DISCOVERY].offset = (uint16_t)ipOff;
    binHdr.table_list[IP_DISCOVERY].checksum = Sum16(table->Image + ipOff, ipHdr.size);
    if (includeHarvestTable) {
        binHdr.table_list[HARVEST_INFO].offset = (uint16_t)harvOff;
        binHdr.table_list[HARVEST_INFO].checksum = Sum16(table->Image + harvOff, (unsigned)sizeof(harv));
    }
    memcpy(table->Image, &binHdr, sizeof(binHdr));

    {
        const unsigned summed = (unsigned)(offsetof(binary_header, binary_checksum) + sizeof(uint16_t));
        binHdr.binary_checksum = Sum16(table->Image + summed, off - summed);
        memcpy(table->Image, &binHdr, sizeof(binHdr));
    }
}

static BC250_IP_BLOCK *
FindMutableBlock(BC250_IP_TABLE *table, uint16_t hwId, uint8_t instance)
{
    unsigned i;
    for (i = 0u; i < table->Count; i++) {
        if (table->Blocks[i].Die == 0u &&
            table->Blocks[i].HwId == hwId &&
            table->Blocks[i].Instance == instance) {
            return &table->Blocks[i];
        }
    }
    return NULL;
}

static void
PatchBlockBaseInImage(BC250_IP_TABLE *table, const BC250_IP_BLOCK *block, unsigned idx, uint32_t newDw)
{
    unsigned pos = (unsigned)block->At + 8u + (idx * table->BaseBytes);
    if (table->BaseBytes == 8u) {
        uint64_t val = (uint64_t)newDw;
        memcpy(table->Image + pos, &val, sizeof(val));
    } else {
        memcpy(table->Image + pos, &newDw, sizeof(newDw));
    }
}

static void
test_ip_discovery_extractors(void)
{
    BC250_IP_TABLE baseTbl;
    BC250_IP_TABLE tbl;
    BC250_IP_BLOCK *blk;
    const BC250_IP_BLOCK *found = NULL;
    uint32_t dmuSeg2 = 0xDEADBEEFu;
    uint32_t mmhubSeg1 = 0xDEADBEEFu;
    uint32_t nbioSeg0 = 0xDEADBEEFu;
    uint32_t nbioSeg1 = 0xDEADBEEFu;
    uint32_t nbioSeg2 = 0xDEADBEEFu;
    uint32_t baseDw = 0xDEADBEEFu;

    /* 1. Realistic 39-block Phoenix v4 table (64-bit bases). */
    BuildPhoenix39Image(&baseTbl, 0u, 0u, 1, 1);
    CHECK(Bc250IpTableCheck(&baseTbl) == BC250_IP_GOOD);
    CHECK(baseTbl.Count == 39u);
    CHECK(baseTbl.BaseBytes == 8u);

    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&baseTbl, &dmuSeg2) == 1 && dmuSeg2 == 0x000034C0u);
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&baseTbl, &mmhubSeg1) == 1 && mmhubSeg1 == 0x00024080u);
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&baseTbl, &nbioSeg0, &nbioSeg1) == 1 &&
          nbioSeg0 == 0x00000000u && nbioSeg1 == 0x00000014u);
    CHECK(Bc250PhxDcn314ExtractNbioSeg2(&baseTbl, &nbioSeg2) == 1 && nbioSeg2 == 0x00000D20u);
    CHECK((nbioSeg2 + BC250_PHX_NBIO770_RCC_CONFIG_MEMSIZE_SEG2_OFF) == BC250_PHX_NBIO770_RCC_CONFIG_MEMSIZE);

    /* 2. Realistic 39-block Phoenix v4 table (32-bit bases). */
    BuildPhoenix39Image(&tbl, 0u, 0u, 0, 1);
    CHECK(Bc250IpTableCheck(&tbl) == BC250_IP_GOOD);
    CHECK(tbl.Count == 39u && tbl.BaseBytes == 4u);
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 1 && dmuSeg2 == 0x000034C0u);
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 1 && mmhubSeg1 == 0x00024080u);
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&tbl, &nbioSeg0, &nbioSeg1) == 1 &&
          nbioSeg0 == 0x00000000u && nbioSeg1 == 0x00000014u);
    nbioSeg2 = 0xDEADBEEFu;
    CHECK(Bc250PhxDcn314ExtractNbioSeg2(&tbl, &nbioSeg2) == 1 && nbioSeg2 == 0x00000D20u);

    /* 3. Variant / sub-revision low byte masked off (& 0xFFFFFF00u) is accepted. */
    tbl = baseTbl;
    blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u);
    CHECK(blk != NULL);
    blk->Version = BC250_IP_VERSION_FULL(3, 1, 4, 2, 1);
    blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_MMHUB, 0u);
    CHECK(blk != NULL);
    blk->Version = BC250_IP_VERSION_FULL(3, 0, 1, 1, 3);
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 1 && dmuSeg2 == 0x000034C0u);
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 1 && mmhubSeg1 == 0x00024080u);

    /* 4. NULL arguments and corrupt table metadata fail closed and zero out pointers. */
    dmuSeg2 = 0x12345678u;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(NULL, &dmuSeg2) == 0 && dmuSeg2 == 0u);
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&baseTbl, NULL) == 0);
    mmhubSeg1 = 0x12345678u;
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(NULL, &mmhubSeg1) == 0 && mmhubSeg1 == 0u);
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&baseTbl, NULL) == 0);
    nbioSeg0 = 0x1111u;
    nbioSeg1 = 0x2222u;
    CHECK(Bc250PhxDcn314ExtractNbioSegs(NULL, &nbioSeg0, &nbioSeg1) == 0 &&
          nbioSeg0 == 0u && nbioSeg1 == 0u);
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&baseTbl, NULL, &nbioSeg1) == 0);
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&baseTbl, &nbioSeg0, NULL) == 0);
    nbioSeg2 = 0x3333u;
    CHECK(Bc250PhxDcn314ExtractNbioSeg2(NULL, &nbioSeg2) == 0 && nbioSeg2 == 0u);
    CHECK(Bc250PhxDcn314ExtractNbioSeg2(&baseTbl, NULL) == 0);
    CHECK(Bc250PhxIpFindUniquePresentDie0(NULL, (uint16_t)NAGI_PHX_HWID_DMU, 0u, &found) == 0 && found == NULL);
    CHECK(Bc250PhxIpExtractBase(&baseTbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u, 0u, 0u, &baseDw) == 0 && baseDw == 0u);
    CHECK(Bc250PhxIpExtractBase(&baseTbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u, 2u, 2u, &baseDw) == 0 && baseDw == 0u);

    tbl = baseTbl;
    tbl.Fault = "injected fault";
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);
    tbl = baseTbl;
    tbl.Count = 0u;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);
    tbl = baseTbl;
    tbl.Count = BC250_IP_BLOCKS + 1u;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);
    tbl = baseTbl;
    tbl.Bytes = 0u;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);
    tbl = baseTbl;
    tbl.Bytes = BC250_IP_IMAGE_BYTES + 1u;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);
    tbl = baseTbl;
    tbl.BaseBytes = 2u;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);

    /* 5. Missing blocks rejected. */
    tbl = baseTbl;
    blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u);
    blk->HwId = 999u;
    dmuSeg2 = 0xAAu;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0 && dmuSeg2 == 0u);

    tbl = baseTbl;
    blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_MMHUB, 0u);
    blk->HwId = 999u;
    mmhubSeg1 = 0xBBu;
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 0 && mmhubSeg1 == 0u);

    tbl = baseTbl;
    blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_NBIF, 0u);
    blk->HwId = 999u;
    nbioSeg0 = 0xCCu;
    nbioSeg1 = 0xDDu;
    nbioSeg2 = 0xEEu;
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&tbl, &nbioSeg0, &nbioSeg1) == 0 &&
          nbioSeg0 == 0u && nbioSeg1 == 0u);
    CHECK(Bc250PhxDcn314ExtractNbioSeg2(&tbl, &nbioSeg2) == 0 && nbioSeg2 == 0u);

    /* 6. Harvested blocks (DISABLED via real HARVEST_INFO, and UNKNOWN without HARVEST_INFO) rejected. */
    BuildPhoenix39Image(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u, 1, 1);
    CHECK(Bc250IpTableCheck(&tbl) == BC250_IP_GOOD);
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0 && dmuSeg2 == 0u);
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 1);

    BuildPhoenix39Image(&tbl, (uint16_t)NAGI_PHX_HWID_MMHUB, 0u, 1, 1);
    CHECK(Bc250IpTableCheck(&tbl) == BC250_IP_GOOD);
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 0 && mmhubSeg1 == 0u);

    BuildPhoenix39Image(&tbl, (uint16_t)NAGI_PHX_HWID_NBIF, 0u, 1, 1);
    CHECK(Bc250IpTableCheck(&tbl) == BC250_IP_GOOD);
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&tbl, &nbioSeg0, &nbioSeg1) == 0);
    CHECK(Bc250PhxDcn314ExtractNbioSeg2(&tbl, &nbioSeg2) == 0);

    BuildPhoenix39Image(&tbl, 0u, 0u, 1, 0); /* no HARVEST_INFO -> BC250_IP_UNKNOWN */
    CHECK(Bc250IpTableCheck(&tbl) == BC250_IP_GOOD);
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 0);
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&tbl, &nbioSeg0, &nbioSeg1) == 0);
    CHECK(Bc250PhxDcn314ExtractNbioSeg2(&tbl, &nbioSeg2) == 0);

    /* 7. Wrong IP versions rejected for DMU (must be 3.1.4) and MMHUB (must be 3.0.1). */
    {
        static const unsigned kBadDmuVers[] = {
            BC250_IP_VERSION(3, 1, 3),
            BC250_IP_VERSION(3, 1, 5),
            BC250_IP_VERSION(3, 2, 4),
            BC250_IP_VERSION(2, 1, 4)
        };
        static const unsigned kBadMmhubVers[] = {
            BC250_IP_VERSION(3, 0, 0),
            BC250_IP_VERSION(3, 0, 2),
            BC250_IP_VERSION(3, 1, 1),
            BC250_IP_VERSION(2, 0, 1)
        };
        unsigned v;
        for (v = 0u; v < (unsigned)(sizeof(kBadDmuVers) / sizeof(kBadDmuVers[0])); v++) {
            tbl = baseTbl;
            blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u);
            blk->Version = kBadDmuVers[v];
            CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0 && dmuSeg2 == 0u);
        }
        for (v = 0u; v < (unsigned)(sizeof(kBadMmhubVers) / sizeof(kBadMmhubVers[0])); v++) {
            tbl = baseTbl;
            blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_MMHUB, 0u);
            blk->Version = kBadMmhubVers[v];
            CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 0 && mmhubSeg1 == 0u);
        }
    }

    /* 8. Non-zero die rejected when die 0 is absent; die 1 companion does not taint die 0. */
    tbl = baseTbl;
    FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u)->Die = 1u;
    FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_MMHUB, 0u)->Die = 1u;
    FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_NBIF, 0u)->Die = 1u;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 0);
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&tbl, &nbioSeg0, &nbioSeg1) == 0);

    tbl = baseTbl;
    tbl.Blocks[tbl.Count] = *FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u);
    tbl.Blocks[tbl.Count].Die = 1u;
    tbl.Count++;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 1 && dmuSeg2 == 0x000034C0u);

    /* 9. Duplicate instances on die 0 rejected (PRESENT+PRESENT, PRESENT+DISABLED, DISABLED+PRESENT). */
    tbl = baseTbl;
    tbl.Blocks[tbl.Count] = *FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u);
    tbl.Count++;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);

    tbl = baseTbl;
    tbl.Blocks[tbl.Count] = *FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_MMHUB, 0u);
    tbl.Count++;
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 0);

    tbl = baseTbl;
    tbl.Blocks[tbl.Count] = *FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_NBIF, 0u);
    tbl.Count++;
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&tbl, &nbioSeg0, &nbioSeg1) == 0);

    /* PRESENT followed by DISABLED duplicate for same (0, DMU, 0) -> rejected. */
    tbl = baseTbl;
    tbl.Blocks[tbl.Count] = *FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u);
    tbl.Blocks[tbl.Count].Harvest = BC250_IP_DISABLED;
    tbl.Count++;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);

    /* DISABLED followed by PRESENT duplicate for same (0, DMU, 0) -> rejected. */
    tbl = baseTbl;
    blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u);
    tbl.Blocks[tbl.Count] = *blk;
    blk->Harvest = BC250_IP_DISABLED;
    tbl.Count++;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);

    /* Non-zero instance alone is rejected, while extra instance 1 beside instance 0 is allowed. */
    tbl = baseTbl;
    FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u)->Instance = 1u;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);

    tbl = baseTbl;
    tbl.Blocks[tbl.Count] = *FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u);
    tbl.Blocks[tbl.Count].Instance = 1u;
    tbl.Count++;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 1 && dmuSeg2 == 0x000034C0u);

    /* 10. Insufficient base_count rejected (DMU < 5, MMHUB < 2, NBIF < 2). */
    tbl = baseTbl;
    FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u)->Bases = 4u;
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);

    tbl = baseTbl;
    FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_MMHUB, 0u)->Bases = 1u;
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 0);

    tbl = baseTbl;
    FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_NBIF, 0u)->Bases = 1u;
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&tbl, &nbioSeg0, &nbioSeg1) == 0);
    CHECK(Bc250PhxDcn314ExtractNbioSeg2(&tbl, &nbioSeg2) == 0);

    /* NBIF Bases == 2 passes ExtractNbioSegs (MinBases=2) but fails ExtractNbioSeg2 (MinBases=3). */
    tbl = baseTbl;
    FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_NBIF, 0u)->Bases = 2u;
    CHECK(Bc250PhxDcn314ExtractNbioSegs(&tbl, &nbioSeg0, &nbioSeg1) == 1);
    nbioSeg2 = 0x5555u;
    CHECK(Bc250PhxDcn314ExtractNbioSeg2(&tbl, &nbioSeg2) == 0 && nbioSeg2 == 0u);

    /* 11. Zero DMU seg2 and zero MMHUB seg1 rejected (NBIF seg0 == 0 was already proven valid). */
    tbl = baseTbl;
    blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u);
    PatchBlockBaseInImage(&tbl, blk, 2u, 0u);
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);

    tbl = baseTbl;
    blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_MMHUB, 0u);
    PatchBlockBaseInImage(&tbl, blk, 1u, 0u);
    CHECK(Bc250PhxDcn314ExtractMmhubSeg1(&tbl, &mmhubSeg1) == 0);

    /* Truncated image behind block base record rejected. */
    tbl = baseTbl;
    blk = FindMutableBlock(&tbl, (uint16_t)NAGI_PHX_HWID_DMU, 0u);
    tbl.Bytes = (unsigned)blk->At + 8u + (2u * tbl.BaseBytes); /* ends before seg2 bytes */
    CHECK(Bc250PhxDcn314ExtractDmuSeg2(&tbl, &dmuSeg2) == 0);
}

static void
test_pipe_reg_offset(void)
{
    static const uint32_t kRegs[] = {
        BC250_PHX_DCN314_HUBP0_SURFACE_CONFIG,
        BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIM,
        BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
        BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH,
        BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR,
        BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI,
        BC250_PHX_DCN314_HUBPREQ0_META_ADDR,
        BC250_PHX_DCN314_HUBPREQ0_META_ADDR_HI,
        BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL,
        BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL,
        BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE,
        BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI
    };
    const uint32_t dmuSeg2 = 0x000034C0u;
    const uint32_t bar5Dwords = 0x00020000u; /* 512 KiB BAR5 */
    uint32_t pipe;
    uint32_t r;
    uint32_t off = 0xDEADBEEFu;

    /* All 4 pipes (0..3) at fixed stride 0xDC dwords. */
    for (pipe = 0u; pipe < BC250_PHX_DCN314_PIPE_COUNT; pipe++) {
        for (r = 0u; r < (uint32_t)(sizeof(kRegs) / sizeof(kRegs[0])); r++) {
            uint32_t expected = dmuSeg2 + kRegs[r] + (pipe * 0xDCu);
            CHECK(Bc250PhxDcn314PipeRegOffset(dmuSeg2, pipe, kRegs[r], bar5Dwords, &off) == 1 &&
                  off == expected);
        }
    }

    /* Exact boundary: off == Bar5Dwords - 1 succeeds; off == Bar5Dwords fails and zeroes out. */
    {
        uint32_t p3InuseHi = dmuSeg2 + BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI + (3u * 0xDCu);
        CHECK(Bc250PhxDcn314PipeRegOffset(dmuSeg2, 3u, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI,
                                          p3InuseHi + 1u, &off) == 1 && off == p3InuseHi);
        off = 0x12345678u;
        CHECK(Bc250PhxDcn314PipeRegOffset(dmuSeg2, 3u, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI,
                                          p3InuseHi, &off) == 0 && off == 0u);
    }

    /* Reject pipe >= 4, Bar5Dwords == 0, NULL OutDwordOffset. */
    off = 0x5555u;
    CHECK(Bc250PhxDcn314PipeRegOffset(dmuSeg2, 4u, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                      bar5Dwords, &off) == 0 && off == 0u);
    CHECK(Bc250PhxDcn314PipeRegOffset(dmuSeg2, 5u, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                      bar5Dwords, &off) == 0);
    CHECK(Bc250PhxDcn314PipeRegOffset(dmuSeg2, 0xFFFFFFFFu, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                      bar5Dwords, &off) == 0);
    CHECK(Bc250PhxDcn314PipeRegOffset(dmuSeg2, 0u, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                      0u, &off) == 0);
    CHECK(Bc250PhxDcn314PipeRegOffset(dmuSeg2, 0u, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                      bar5Dwords, NULL) == 0);

    /* Reject uint32 wrap even when wrapped 32-bit value would appear < Bar5Dwords. */
    off = 0x7777u;
    CHECK(Bc250PhxDcn314PipeRegOffset(0xFFFFFF00u, 0u, BC250_PHX_DCN314_HUBP0_SURFACE_CONFIG,
                                      bar5Dwords, &off) == 0 && off == 0u);
    off = 0x8888u;
    CHECK(Bc250PhxDcn314PipeRegOffset(0xFFFFFE00u, 3u, 0x0050u,
                                      bar5Dwords, &off) == 0 && off == 0u);
    off = 0x9999u;
    CHECK(Bc250PhxDcn314PipeRegOffset(0xFFFFFFFFu, 3u, 0xFFFFFFFFu,
                                      0xFFFFFFFFu, &off) == 0 && off == 0u);
}

static BC250_PHX_DCN314_PIPE_REGS
MakeActive1200x1920Regs(uint32_t pipeIndex, uint64_t primaryAddr)
{
    BC250_PHX_DCN314_PIPE_REGS regs;
    memset(&regs, 0, sizeof(regs));
    regs.PipeIndex = pipeIndex;
    regs.SurfaceConfig = 0x08u; /* ARGB8888 (4 bpp) */
    regs.ViewportDim = (1920u << BC250_PHX_DCN314_VIEWPORT_HEIGHT_SHIFT) | 1200u;
    regs.DchubpCntl = 0u; /* active, unblanked */
    regs.SurfacePitch = 1199u; /* encoded as pitch - 1 -> 1200 pixels */
    regs.PrimaryAddrLo = (uint32_t)(primaryAddr & 0xFFFFFFFFULL);
    regs.PrimaryAddrHi = (uint32_t)((primaryAddr >> 32) & 0xFFFFULL);
    regs.EarliestInuseLo = regs.PrimaryAddrLo;
    regs.EarliestInuseHi = regs.PrimaryAddrHi; /* VMID 0 in bits [31:28] */
    return regs;
}

static void
test_decode_pipe(void)
{
    const uint64_t vramBase = 0x0000008000000000ULL;
    const uint64_t vramSize = 3ULL * 1024ULL * 1024ULL * 1024ULL; /* 3 GiB Legion Go UMA */
    const uint64_t vramEnd = vramBase + vramSize;
    const uint64_t priAddr = vramBase + 0x00400000ULL;
    const uint64_t metaAddr = vramBase + 0x01000000ULL;
    const uint64_t expected1200x1920Bytes = 1200ULL * 1920ULL * 4ULL; /* 9,216,000 B (0x8CA000) */
    BC250_PHX_DCN314_PIPE_REGS regs;
    BC250_PHX_DCN314_PLANE plane;

    /* 1. Invalid arguments rejected and OutPlane zeroed. */
    memset(&plane, 0xAA, sizeof(plane));
    CHECK(Bc250PhxDcn314DecodePipe(NULL, vramBase, vramSize, &plane) == 0 &&
          IsAllZero(&plane, sizeof(plane)));
    regs = MakeActive1200x1920Regs(0u, priAddr);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, NULL) == 0);
    regs.PipeIndex = 4u;
    memset(&plane, 0x55, sizeof(plane));
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 0 &&
          IsAllZero(&plane, sizeof(plane)));

    /* The initial reservation includes rows above the visible rectangle. */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.TilingConfig = 0x80u;
    regs.ViewportStart = 64u << BC250_PHX_DCN314_VIEWPORT_Y_START_SHIFT;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) &&
          !plane.UnknownTranslation && plane.SurfaceBytes == 1200ULL * 1984ULL * 4ULL);
    regs.ViewportStart |= 1u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) && plane.UnknownTranslation);
    regs.ViewportStart = 0u;
    regs.VmidSettings0 = 1u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) && plane.UnknownTranslation);
    regs.VmidSettings0 = 0u;
    regs.SurfacePitch = 1198u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) && plane.UnknownTranslation);
    regs.SurfacePitch = 1199u;
    regs.TilingConfig |= 27u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) && plane.UnknownTranslation);
    regs.DchubpCntl = 0xFFFFFFFFu;
    CHECK(!Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane));

    /* 2. Blanked quiet pipe (BLANK_EN | NO_OUTSTANDING_REQ | IN_BLANK) -> Active == 0, UnknownTranslation == 0. */
    memset(&regs, 0, sizeof(regs));
    regs.PipeIndex = 2u;
    regs.DchubpCntl = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                      BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ |
                      BC250_PHX_DCN314_DCHUBP_CNTL_IN_BLANK;
    regs.EarliestInuseHi = (5u << BC250_PHX_DCN314_EARLIEST_INUSE_VMID_SHIFT); /* non-zero VMID ignored when quiet */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1);
    CHECK(plane.PipeIndex == 2u);
    CHECK(plane.Active == 0u);
    CHECK(plane.BlankEn == 1u && plane.NoOutstandingReq == 1u && plane.InBlank == 1u);
    CHECK(plane.UnknownTranslation == 0u);
    CHECK(plane.Vmid == 5u);

    /* Quiet blanked pipe stays UnknownTranslation == 0 even if VramSize == 0 or FlipPending == 1. */
    regs.FlipControl = BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, 0ULL, 0ULL, &plane) == 1 &&
          plane.Active == 0u && plane.FlipPending == 1u && plane.UnknownTranslation == 0u);

    /* 3. Active 1200x1920 ARGB8888 pipe (VMID 0, no flip pending, primary inside 3 GiB VRAM, no DCC). */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.PrimaryAddrLo |= 0xFFu; /* low 8 bits must be masked off */
    regs.PrimaryAddrHi |= 0x00FF0000u; /* upper 16 bits must be masked off */
    regs.EarliestInuseLo |= 0xAAu; /* low 8 bits must be masked off */
    regs.EarliestInuseHi |= 0x00550000u; /* upper 16 bits (below VMID) must be masked off */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1);
    CHECK(plane.PipeIndex == 0u);
    CHECK(plane.Active == 1u);
    CHECK(plane.BlankEn == 0u && plane.InBlank == 0u && plane.NoOutstandingReq == 0u);
    CHECK(plane.DccEnabled == 0u && plane.FlipPending == 0u);
    CHECK(plane.Vmid == 0u);
    CHECK(plane.Width == 1200u && plane.Height == 1920u && plane.PitchPixels == 1200u);
    CHECK(plane.BytesPerPixel == 4u);
    CHECK(plane.UnknownTranslation == 0u);
    CHECK(plane.PrimaryAddr == priAddr);
    CHECK(plane.EarliestInuseAddr == priAddr);
    CHECK(plane.SurfaceBytes == expected1200x1920Bytes);
    CHECK(plane.MetaAddr == 0ULL && plane.MetaBytes == 0ULL);

    /* Active pipe with FlipPending != 0 fails closed (H4: active flip in flight). */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.FlipControl = BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.FlipPending == 1u &&
          plane.UnknownTranslation == 1u);

    /* A zero PITCH cannot cover 1200 pixels, even with META_PITCH set.
     * Keep the conservative width for diagnostics only. */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.SurfacePitch = 0u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.PitchPixels == 1200u && plane.SurfaceBytes == expected1200x1920Bytes &&
          plane.UnknownTranslation == 1u);

    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.SurfacePitch = (2048u << 16); /* META_PITCH != 0, PITCH == 0 */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.PitchPixels == 1200u && plane.SurfaceBytes == expected1200x1920Bytes &&
          plane.UnknownTranslation == 1u);

    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.SurfacePitch = (2048u << 16) | 1279u; /* META_PITCH != 0 and PITCH == 1279 -> 1280 pixels */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.PitchPixels == 1280u &&
          plane.SurfaceBytes == (1280ULL * 1920ULL * 4ULL) &&
          plane.UnknownTranslation == 0u);

    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.ViewportDim = (1920u << BC250_PHX_DCN314_VIEWPORT_HEIGHT_SHIFT) | 1201u;
    regs.SurfacePitch = 1200u; /* 1201 * 1920 * 4 = 9223680 -> 4K rounded = 9224192 */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.SurfaceBytes == ((1201ULL * 1920ULL * 4ULL + 4095ULL) & ~4095ULL));

    /* 64-bpp pixel formats (24..29) use 8 bpp; 23 and 30 stay 4 bpp. */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.SurfaceConfig = 24u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.BytesPerPixel == 8u && plane.SurfaceBytes == expected1200x1920Bytes * 2ULL &&
          plane.UnknownTranslation == 0u);
    regs.SurfaceConfig = 29u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.BytesPerPixel == 8u);
    regs.SurfaceConfig = 23u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.BytesPerPixel == 4u);
    regs.SurfaceConfig = 30u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.BytesPerPixel == 4u);

    /* PrimaryAddr == 0 falls back to EarliestInuse address (both fields populated). */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.PrimaryAddrLo = 0u;
    regs.PrimaryAddrHi = 0u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.PrimaryAddr == priAddr && plane.EarliestInuseAddr == priAddr &&
          plane.UnknownTranslation == 0u);

    /* PrimaryAddr != 0 and EarliestInuse == 0 -> PrimaryAddr valid, EarliestInuseAddr == 0, accepted. */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.EarliestInuseLo = 0u;
    regs.EarliestInuseHi = 0u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.PrimaryAddr == priAddr && plane.EarliestInuseAddr == 0ULL &&
          plane.UnknownTranslation == 0u);

    /* Both PrimaryAddr == 0 and EarliestInuse == 0 fail closed even when VramMcBase == 0. */
    regs = MakeActive1200x1920Regs(0u, 0ULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, 0ULL, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.PrimaryAddr == 0ULL && plane.EarliestInuseAddr == 0ULL &&
          plane.UnknownTranslation == 1u);

    /* Distinct PrimaryAddr and EarliestInuseAddr: both inside VRAM -> both recorded and accepted. */
    {
        const uint64_t inuseAddr2 = vramBase + 0x02000000ULL;
        regs = MakeActive1200x1920Regs(0u, priAddr);
        regs.EarliestInuseLo = (uint32_t)(inuseAddr2 & 0xFFFFFFFFULL) | 0x7Fu;
        regs.EarliestInuseHi = (uint32_t)((inuseAddr2 >> 32) & 0xFFFFULL) | 0x00CC0000u;
        CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
              plane.Active == 1u && plane.PrimaryAddr == priAddr &&
              plane.EarliestInuseAddr == inuseAddr2 && plane.UnknownTranslation == 0u);
    }

    /* Distinct PrimaryAddr (valid) with out-of-VRAM EarliestInuse (below base, straddling end, above end) fails closed. */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.EarliestInuseLo = (uint32_t)((vramBase - 0x10000ULL) & 0xFFFFFFFFULL);
    regs.EarliestInuseHi = (uint32_t)(((vramBase - 0x10000ULL) >> 32) & 0xFFFFULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.PrimaryAddr == priAddr &&
          plane.EarliestInuseAddr == (vramBase - 0x10000ULL) &&
          plane.UnknownTranslation == 1u);

    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.EarliestInuseLo = (uint32_t)((vramEnd - expected1200x1920Bytes + 0x1000ULL) & 0xFFFFFFFFULL);
    regs.EarliestInuseHi = (uint32_t)(((vramEnd - expected1200x1920Bytes + 0x1000ULL) >> 32) & 0xFFFFULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);

    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.EarliestInuseLo = (uint32_t)((vramEnd + 0x10000ULL) & 0xFFFFFFFFULL);
    regs.EarliestInuseHi = (uint32_t)(((vramEnd + 0x10000ULL) >> 32) & 0xFFFFULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);

    /* 4. Active pipe with DCC_EN and valid MetaAddr inside VRAM. */
    regs = MakeActive1200x1920Regs(1u, priAddr);
    regs.SurfaceControl = BC250_PHX_DCN314_SURFACE_CONTROL_DCC_EN;
    regs.MetaAddrLo = (uint32_t)(metaAddr & 0xFFFFFFFFULL) | 0x3Fu;
    regs.MetaAddrHi = (uint32_t)((metaAddr >> 32) & 0xFFFFULL) | 0x000F0000u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1);
    CHECK(plane.Active == 1u && plane.DccEnabled == 1u && plane.UnknownTranslation == 0u);
    CHECK(plane.MetaAddr == metaAddr);
    CHECK(plane.MetaBytes == 65536ULL); /* 9216000 / 256 = 36000 -> min 64 KiB floor */

    /* Large 3840x2160 8-bpp surface exceeds 64 KiB DCC metadata floor -> 4 KiB aligned size. */
    regs = MakeActive1200x1920Regs(1u, priAddr);
    regs.SurfaceConfig = 25u; /* 8 bpp */
    regs.ViewportDim = (2160u << BC250_PHX_DCN314_VIEWPORT_HEIGHT_SHIFT) | 3840u;
    regs.SurfacePitch = 3839u;
    regs.SurfaceControl = BC250_PHX_DCN314_SURFACE_CONTROL_DCC_EN;
    regs.MetaAddrLo = (uint32_t)(metaAddr & 0xFFFFFFFFULL);
    regs.MetaAddrHi = (uint32_t)((metaAddr >> 32) & 0xFFFFULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1);
    CHECK(plane.DccEnabled == 1u && plane.UnknownTranslation == 0u);
    CHECK(plane.SurfaceBytes == (3840ULL * 2160ULL * 8ULL));
    CHECK(plane.MetaBytes == (((plane.SurfaceBytes / 256ULL) + 4095ULL) & ~4095ULL) &&
          plane.MetaBytes > 65536ULL);

    /* 5. Active pipe with VMID != 0 -> UnknownTranslation == 1 (fail-closed!). */
    {
        static const uint32_t kBadVmids[] = { 1u, 3u, 7u, 15u };
        uint32_t i;
        for (i = 0u; i < (uint32_t)(sizeof(kBadVmids) / sizeof(kBadVmids[0])); i++) {
            regs = MakeActive1200x1920Regs(0u, priAddr);
            regs.EarliestInuseHi = (regs.EarliestInuseHi & 0x0FFFFFFFu) |
                                   (kBadVmids[i] << BC250_PHX_DCN314_EARLIEST_INUSE_VMID_SHIFT);
            CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
                  plane.Active == 1u && plane.Vmid == kBadVmids[i] &&
                  plane.UnknownTranslation == 1u);
        }
    }

    /* 6. Active pipe with PrimaryAddr outside [VramMcBase, VramMcBase + VramSize) -> UnknownTranslation == 1. */
    /* PrimaryAddr below VramMcBase with valid EarliestInuse inside VRAM (pending bad flip) */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.PrimaryAddrLo = (uint32_t)((vramBase - 0x1000ULL) & 0xFFFFFFFFULL);
    regs.PrimaryAddrHi = (uint32_t)(((vramBase - 0x1000ULL) >> 32) & 0xFFFFULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);
    /* PrimaryAddr straddling VramEnd with EarliestInuse == 0 */
    regs = MakeActive1200x1920Regs(0u, vramEnd - expected1200x1920Bytes + 0x1000ULL);
    regs.EarliestInuseLo = 0u;
    regs.EarliestInuseHi = 0u;
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);
    /* Below VramMcBase */
    regs = MakeActive1200x1920Regs(0u, vramBase - 0x1000ULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);
    /* At VramEnd and strictly above VramEnd */
    regs = MakeActive1200x1920Regs(0u, vramEnd);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);
    regs = MakeActive1200x1920Regs(0u, vramEnd + 0x10000ULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);
    /* Straddling VramEnd by 4 KiB */
    regs = MakeActive1200x1920Regs(0u, vramEnd - expected1200x1920Bytes + 0x1000ULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);
    /* Exact fit at VramEnd - SurfaceBytes -> accepted */
    regs = MakeActive1200x1920Regs(0u, vramEnd - expected1200x1920Bytes);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 0u);
    /* Zero VRAM size or wrapping VRAM range -> UnknownTranslation == 1 */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, 0ULL, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, (~(uint64_t)0ULL) - 0x10000ULL, 0x20000ULL, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);

    /* 7. Active pipe with DCC_EN and MetaAddr outside VRAM -> UnknownTranslation == 1. */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.SurfaceControl = BC250_PHX_DCN314_SURFACE_CONTROL_DCC_EN;
    regs.MetaAddrLo = 0u;
    regs.MetaAddrHi = 0u; /* below VramMcBase */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.DccEnabled == 1u && plane.UnknownTranslation == 1u);

    regs.MetaAddrLo = (uint32_t)((vramBase - 0x1000ULL) & 0xFFFFFFFFULL);
    regs.MetaAddrHi = (uint32_t)(((vramBase - 0x1000ULL) >> 32) & 0xFFFFULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.DccEnabled == 1u && plane.UnknownTranslation == 1u);

    /* Straddling VramEnd by 4 KiB (MetaBytes == 65536) and strictly above VramEnd */
    regs.MetaAddrLo = (uint32_t)((vramEnd - 65536ULL + 0x1000ULL) & 0xFFFFFFFFULL);
    regs.MetaAddrHi = (uint32_t)(((vramEnd - 65536ULL + 0x1000ULL) >> 32) & 0xFFFFULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.DccEnabled == 1u && plane.UnknownTranslation == 1u);

    regs.MetaAddrLo = (uint32_t)((vramEnd + 0x10000ULL) & 0xFFFFFFFFULL);
    regs.MetaAddrHi = (uint32_t)(((vramEnd + 0x10000ULL) >> 32) & 0xFFFFULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.DccEnabled == 1u && plane.UnknownTranslation == 1u);

    /* Exact fit at VramEnd - 65536 -> accepted */
    regs.MetaAddrLo = (uint32_t)((vramEnd - 65536ULL) & 0xFFFFFFFFULL);
    regs.MetaAddrHi = (uint32_t)(((vramEnd - 65536ULL) >> 32) & 0xFFFFULL);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.DccEnabled == 1u && plane.UnknownTranslation == 0u);

    /* 8. Active pipe with Width == 0 or Height == 0 -> UnknownTranslation == 1. */
    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.ViewportDim = (1920u << BC250_PHX_DCN314_VIEWPORT_HEIGHT_SHIFT); /* Width == 0 */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.Width == 0u && plane.SurfaceBytes == 0ULL &&
          plane.UnknownTranslation == 1u);

    regs = MakeActive1200x1920Regs(0u, priAddr);
    regs.ViewportDim = 1200u; /* Height == 0 */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.Height == 0u && plane.SurfaceBytes == 0ULL &&
          plane.UnknownTranslation == 1u);

    /* 9. Partially blanked pipes remain Active == 1 (and still fail-closed on bad VMID/bounds). */
    regs = MakeActive1200x1920Regs(3u, priAddr);
    regs.DchubpCntl = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                      BC250_PHX_DCN314_DCHUBP_CNTL_IN_BLANK; /* NO_OUTSTANDING_REQ == 0 */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.BlankEn == 1u && plane.InBlank == 1u &&
          plane.NoOutstandingReq == 0u && plane.UnknownTranslation == 0u);

    regs = MakeActive1200x1920Regs(3u, priAddr);
    regs.DchubpCntl = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                      BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ; /* IN_BLANK == 0 */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.BlankEn == 1u && plane.InBlank == 0u &&
          plane.NoOutstandingReq == 1u && plane.UnknownTranslation == 0u);

    regs = MakeActive1200x1920Regs(3u, priAddr);
    regs.DchubpCntl = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN; /* neither IN_BLANK nor NO_OUTSTANDING_REQ */
    regs.EarliestInuseHi |= (2u << BC250_PHX_DCN314_EARLIEST_INUSE_VMID_SHIFT);
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.UnknownTranslation == 1u);

    regs = MakeActive1200x1920Regs(3u, priAddr);
    regs.DchubpCntl = BC250_PHX_DCN314_DCHUBP_CNTL_IN_BLANK |
                      BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ; /* BLANK_EN == 0 */
    CHECK(Bc250PhxDcn314DecodePipe(&regs, vramBase, vramSize, &plane) == 1 &&
          plane.Active == 1u && plane.BlankEn == 0u);
}

static void
test_fw_manifest_lookup(void)
{
    typedef struct _EXPECTED_FW {
        const char *Name;
        uint32_t    Bytes;
        uint8_t     FirstByte;
        uint8_t     LastByte;
    } EXPECTED_FW;

    static const EXPECTED_FW kExpected[BC250_PHX_FW_MANIFEST_COUNT] = {
        { "psp_13_0_4_toc.bin",   2560u,   0x11u, 0x3du },
        { "psp_13_0_4_ta.bin",    254976u, 0xd5u, 0x9cu },
        { "gc_11_0_1_imu.bin",    132352u, 0xacu, 0x05u },
        { "gc_11_0_1_rlc.bin",    157040u, 0x5fu, 0xefu },
        { "gc_11_0_1_pfp.bin",    263424u, 0xfbu, 0xdcu },
        { "gc_11_0_1_me.bin",     263424u, 0x47u, 0x43u },
        { "gc_11_0_1_mec.bin",    268160u, 0x50u, 0x11u },
        { "gc_11_0_1_mes_2.bin",  263696u, 0x06u, 0xbbu },
        { "gc_11_0_1_mes1.bin",   235600u, 0x3au, 0xb8u },
        { "sdma_6_0_1.bin",       34560u,  0x70u, 0x68u },
        { "dcn_3_1_4_dmcub.bin",  350496u, 0x41u, 0x32u },
        { "vcn_4_0_2.bin",        395664u, 0x03u, 0xa5u }
    };
    static const char *const kRejected[] = {
        "",
        "unknown.bin",
        "psp_13_0_4_toc.bin.bak",
        "psp_13_0_4_toc",
        "PSP_13_0_4_TOC.BIN",
        "cyan_skillfish2_pfp.bin",
        "cyan_skillfish2_me.bin",
        "cyan_skillfish2_mec.bin",
        "cyan_skillfish2_rlc.bin",
        "cyan_skillfish2_ce.bin",
        "../psp_13_0_4_toc.bin",
        "..\\psp_13_0_4_toc.bin",
        "amdgpu/psp_13_0_4_toc.bin",
        "./gc_11_0_1_imu.bin",
        "vcn_4_0_2.bin/"
    };
    const uint8_t *digests[BC250_PHX_FW_MANIFEST_COUNT];
    uint32_t i;
    uint32_t j;
    uint32_t bytes = 0u;
    const uint8_t *sha = NULL;

    /* 1. All 12 pinned Phoenix blobs return exact sizes and non-zero digests. */
    for (i = 0u; i < BC250_PHX_FW_MANIFEST_COUNT; i++) {
        bytes = 0u;
        sha = NULL;
        CHECK(Bc250PhxFwManifestLookup(kExpected[i].Name, &bytes, &sha) == 1);
        CHECK(bytes == kExpected[i].Bytes);
        CHECK(sha != NULL);
        if (sha != NULL) {
            CHECK(!IsAllZero(sha, BC250_PHX_FW_SHA256_BYTES));
            CHECK(sha[0] == kExpected[i].FirstByte);
            CHECK(sha[BC250_PHX_FW_SHA256_BYTES - 1u] == kExpected[i].LastByte);
        }
        digests[i] = sha;
    }

    /* 2. All 12 SHA-256 digests are pairwise distinct. */
    for (i = 0u; i < BC250_PHX_FW_MANIFEST_COUNT; i++) {
        for (j = i + 1u; j < BC250_PHX_FW_MANIFEST_COUNT; j++) {
            CHECK(digests[i] != NULL && digests[j] != NULL &&
                  memcmp(digests[i], digests[j], BC250_PHX_FW_SHA256_BYTES) != 0);
        }
    }

    /* 3. Optional NULL output pointers work on valid lookup. */
    CHECK(Bc250PhxFwManifestLookup("sdma_6_0_1.bin", NULL, NULL) == 1);
    bytes = 0u;
    CHECK(Bc250PhxFwManifestLookup("sdma_6_0_1.bin", &bytes, NULL) == 1 && bytes == 34560u);
    sha = NULL;
    CHECK(Bc250PhxFwManifestLookup("sdma_6_0_1.bin", NULL, &sha) == 1 && sha != NULL);

    /* 4. Reject NULL name and zero out output pointers on miss. */
    bytes = 0xDEADBEEFu;
    sha = digests[0];
    CHECK(Bc250PhxFwManifestLookup(NULL, &bytes, &sha) == 0 && bytes == 0u && sha == NULL);
    CHECK(Bc250PhxFwManifestLookup(NULL, NULL, NULL) == 0);

    /* 5. Reject unknown, BC-250 cyan_skillfish2_*, and path traversal filenames. */
    for (i = 0u; i < (uint32_t)(sizeof(kRejected) / sizeof(kRejected[0])); i++) {
        bytes = 0xCAFEBABEu;
        sha = digests[0];
        CHECK(Bc250PhxFwManifestLookup(kRejected[i], &bytes, &sha) == 0 &&
              bytes == 0u && sha == NULL);
    }
}

int
main(void)
{
    test_trial_config();
    test_trial_ranges();
    test_trial_return();
    test_trial_identity();
    test_ip_discovery_extractors();
    test_pipe_reg_offset();
    test_decode_pipe();
    test_fw_manifest_lookup();

    printf("phoenix_dcn314_scanout_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
