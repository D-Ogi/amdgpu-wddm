/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host unit and adversarial contract test for driver/kmd/phoenix_inventory_bridge.h:
 * builds a real binary v4 AMD IP discovery image (40+ blocks including non-Phoenix
 * noise blocks + HARVEST_INFO + valid checksums), parses it through real production
 * driver/kmd/ip_discovery.c (Bc250IpTableCheck), translates it into NagiPhxInventory,
 * extracts runtime SMUIO base 1 into real GpuClockResolveDesc (gpu_clock.h), and
 * tests every fail-closed contract.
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

#include "gpu_clock.h"
#include "phoenix_inventory_bridge.h"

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

static uint16_t
Sum16(const unsigned char *bytes, unsigned count)
{
    unsigned i, sum = 0u;
    for (i = 0u; i < count; i++) {
        sum += bytes[i];
    }
    return (uint16_t)(sum & 0xFFFFu);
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

/* Build a valid AMD v4 IP discovery binary image (with 64-bit bases, HARVEST_INFO,
 * and valid table + image checksums) directly consumable by Bc250IpTableCheck(). */
static void
BuildPhoenixDiscoveryImageEx(BC250_IP_TABLE *table, int harvestVcn, int includeExtraNoise,
                             int base64Bit, int includeHarvestTable)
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
        { NAGI_PHX_HWID_VCN,    0u,  4u, 0u, 2u, 0u, 1u, 3u, { 0x00007800u, 0x00007E00u, 0x00008000u } },
    };
    const unsigned phxCount = (unsigned)(sizeof(kPhoenixSpecs) / sizeof(kPhoenixSpecs[0]));
    const unsigned noiseCount = includeExtraNoise ? 30u : 0u; /* 43 total blocks > NAGI_PHX_MAX_IP_ROWS (32) */
    const unsigned totalIps = phxCount + noiseCount;
    binary_header binHdr;
    ip_discovery_header ipHdr;
    die_header dieHdr;
    harvest_table harv;
    unsigned off, ipOff, dieOff, harvOff, i, b;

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
        unsigned baseCnt;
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
                rec.revision |= 0xC0u; /* VCN capability bits stripped by ip_discovery.c */
            }
            rec.sub_revision = sp->SubRev;
            rec.variant = sp->Variant;
            baseCnt = sp->BaseCount;
            memcpy(table->Image + off, &rec, sizeof(rec));
            off += (unsigned)sizeof(rec);
            for (b = 0u; b < baseCnt; b++) {
                if (base64Bit) {
                    /* 64-bit base encoding: low 32 bits carry dword offset + high flag bits cleared by Bc250IpTableBase. */
                    uint64_t rawBase = (uint64_t)sp->Bases[b] | (0xC0000000ull);
                    memcpy(table->Image + off, &rawBase, sizeof(rawBase));
                    off += (unsigned)sizeof(rawBase);
                } else {
                    uint32_t rawBase32 = sp->Bases[b];
                    memcpy(table->Image + off, &rawBase32, sizeof(rawBase32));
                    off += (unsigned)sizeof(rawBase32);
                }
            }
        } else {
            /* Non-Phoenix noise blocks (THM, DF, FUSE, UMC, CLK, etc.) using distinct HWIDs != Phoenix 13. */
            uint16_t noiseHwid = (uint16_t)(500u + (i - phxCount));
            rec.hw_id = noiseHwid;
            rec.instance_number = 0u;
            rec.num_base_address = 1u;
            rec.major = 1u;
            rec.minor = 0u;
            rec.revision = 0u;
            memcpy(table->Image + off, &rec, sizeof(rec));
            off += (unsigned)sizeof(rec);
            if (base64Bit) {
                uint64_t rawBase = 0x00000100ull + (uint64_t)i;
                memcpy(table->Image + off, &rawBase, sizeof(rawBase));
                off += (unsigned)sizeof(rawBase);
            } else {
                uint32_t rawBase32 = 0x00000100u + i;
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
    ipHdr.num_dies = 1u;
    ipHdr.die_info[0].die_id = 0u;
    ipHdr.die_info[0].die_offset = (uint16_t)dieOff;
    ipHdr.base_addr_64_bit = base64Bit ? 1u : 0u;
    memcpy(table->Image + ipOff, &ipHdr, sizeof(ipHdr));

    harvOff = off;
    if (includeHarvestTable) {
        harv.header.signature = HARVEST_TABLE_SIGNATURE;
        harv.header.version = 1u;
        if (harvestVcn) {
            harv.list[0].hw_id = NAGI_PHX_HWID_VCN;
            harv.list[0].number_instance = 0u;
        }
        memcpy(table->Image + harvOff, &harv, sizeof(harv));
        off += (unsigned)sizeof(harv);
    }

    binHdr.binary_signature = BINARY_SIGNATURE;
    binHdr.version_major = 1u;
    binHdr.version_minor = 0u;
    binHdr.binary_size = (uint16_t)off;
    binHdr.table_list[IP_DISCOVERY].offset = (uint16_t)ipOff;
    binHdr.table_list[IP_DISCOVERY].checksum = Sum16(table->Image + ipOff, ipHdr.size);
    if (includeHarvestTable) {
        binHdr.table_list[HARVEST_INFO].offset = (uint16_t)harvOff;
        binHdr.table_list[HARVEST_INFO].checksum = Sum16(table->Image + harvOff, (unsigned)sizeof(harv));
    }
    memcpy(table->Image, &binHdr, sizeof(binHdr));

    {
        unsigned summed = (unsigned)offsetof(binary_header, binary_checksum) + (unsigned)sizeof(uint16_t);
        binHdr.binary_checksum = Sum16(table->Image + summed, off - summed);
        memcpy(table->Image, &binHdr, sizeof(binHdr));
    }
}

static void
BuildPhoenixDiscoveryImage(BC250_IP_TABLE *table, int harvestVcn, int includeExtraNoise)
{
    BuildPhoenixDiscoveryImageEx(table, harvestVcn, includeExtraNoise, 1, 1);
}

static void
SeedLegionGoHostInput(BC250_PHX_INV_HOST_INPUT *host)
{
    memset(host, 0, sizeof(*host));
    host->VendorId = NAGI_PHX_PCI_VENDOR_AMD;
    host->DeviceId = NAGI_PHX_PCI_DEVICE_PHOENIX;
    host->SubsysVendorId = NAGI_PHX_PCI_SUBSYS_VENDOR;
    host->SubsysDeviceId = NAGI_PHX_PCI_SUBSYS_DEVICE;
    host->RevisionId = NAGI_PHX_PCI_REVISION_LEGION;

    host->Bar0FbStart = 0x7000000000ull;
    host->Bar0FbLen = 256ull * 1024ull * 1024ull;
    host->Bar2DoorbellStart = 0x7010000000ull;
    host->Bar2DoorbellLen = 8ull * 1024ull * 1024ull;
    host->Bar5MmioStart = 0x80500000ull;
    host->Bar5MmioLen = 512ull * 1024ull;

    host->MsiCountState = NAGI_PHX_MSI_COUNT_VERIFIED;
    host->MsiMessageCount = 1u;
    host->MsiMessageNumber = 0u;

    host->IsApu = 1u;
    host->EnableMes = 1u;
    host->EnableUniMes = 1u;
    host->RequireM4MemoryProof = 1u;
    host->EnableM5Runtime = 1u;

    host->VramStart = 0x0000008000000000ull;
    host->VramSize = 3ull * 1024ull * 1024ull * 1024ull;
    host->VramBaseOffset = 0x000000F400000000ull;
    host->GartStart = 0x0000008100000000ull;
    host->GartSize = 512ull * 1024ull * 1024ull;
    host->RmmioRemapOffset = 0x40000ull;
    host->DummyPagePa = 0x0000000100000000ull;
    host->DummyPageSize = 4096ull;
    host->MemScratchGpuAddr = host->VramStart + 0x02000000ull; /* +32 MiB: strictly outside 16 MiB GOP and extra reserved ranges */
    host->MemScratchSize = 4096ull;
    host->GartPdAddr = 0x0000000100100000ull;
    host->GartPdSize = 1024ull * 1024ull;
    host->GartPdInSystem = 1u;
    host->VmNumLevel = 1u;
    host->VmBlockSize = 9u;
    host->VmMaxPfn = 1ull << 36;

    host->HasGopFb = 1u;
    host->GopFbStart = host->VramStart;
    host->GopFbSize = 16ull * 1024ull * 1024ull;
    host->ReserveIpDiscoveryTmr = 1u;
}

static const NagiPhxIpRow *
FindRow(const NagiPhxInventory *inv, uint16_t hwId)
{
    uint32_t i;
    for (i = 0u; i < inv->ip_row_count; i++) {
        if (inv->ip_rows[i].hw_id == hwId && inv->ip_rows[i].instance == 0u) {
            return &inv->ip_rows[i];
        }
    }
    return NULL;
}

static void
TestRealIpDiscoveryToInventoryAndClockTsc(void)
{
    BC250_IP_TABLE table;
    BC250_PHX_INV_HOST_INPUT host;
    NagiPhxInventory inv;
    const NagiPhxIpRow *gc, *nbif, *dmu, *smuio, *vcn;
    uint32_t smuioBase1 = 0u;
    BC250_CLOCK_TSC_DESC clockDesc;

    /* Positive case 1: Real 43-block v4 IP discovery image (13 Phoenix + 30 non-Phoenix noise blocks),
     * VCN harvested -> filtered cleanly to 13 Phoenix rows (fits well under NAGI_PHX_MAX_IP_ROWS == 32). */
    BuildPhoenixDiscoveryImage(&table, 1, 1);
    CHECK(Bc250IpTableCheck(&table) == BC250_IP_GOOD);
    CHECK(table.Count == 43u);
    CHECK(table.BaseBytes == 8u);

    SeedLegionGoHostInput(&host);
    memset(&inv, 0xAA, sizeof(inv));
    CHECK(Bc250PhxInvBuildFromIpTable(&table, &host, &inv) == BC250_PHX_INV_OK);

    CHECK(inv.vendor_id == 0x1002u && inv.device_id == 0x15BFu &&
          inv.subsys_vendor_id == 0x17AAu && inv.subsys_device_id == 0x3812u &&
          inv.revision_id == 0x04u);
    CHECK(inv.ip_row_count == 13u);
    CHECK(inv.bar0_fb_start == host.Bar0FbStart && inv.bar0_fb_len == host.Bar0FbLen);
    CHECK(inv.bar2_doorbell_start == host.Bar2DoorbellStart && inv.bar2_doorbell_len == host.Bar2DoorbellLen);
    CHECK(inv.bar5_mmio_start == host.Bar5MmioStart && inv.bar5_mmio_len == host.Bar5MmioLen);
    CHECK(inv.msi_count_state == NAGI_PHX_MSI_COUNT_VERIFIED &&
          inv.msi_message_count == 1u && inv.msi_message_number == 0u);
    CHECK(inv.is_apu && !inv.is_passthrough && inv.enable_mes && inv.enable_uni_mes &&
          !inv.enable_umsch_mm && !inv.has_dc_support && inv.gart_pd_in_system &&
          inv.require_m4_memory_proof && inv.enable_m5_runtime);

    gc = FindRow(&inv, NAGI_PHX_HWID_GC);
    nbif = FindRow(&inv, NAGI_PHX_HWID_NBIF);
    dmu = FindRow(&inv, NAGI_PHX_HWID_DMU);
    smuio = FindRow(&inv, NAGI_PHX_HWID_SMUIO);
    vcn = FindRow(&inv, NAGI_PHX_HWID_VCN);
    CHECK(gc != NULL && gc->version == NAGI_PHX_IP_VER(11, 0, 1) &&
          gc->harvest == NAGI_PHX_HARVEST_PRESENT && gc->base_count == 3u &&
          gc->bases[0] == 0x1260u && gc->bases[1] == 0xA000u && gc->bases[2] == 0x1C000u);
    CHECK(nbif != NULL && nbif->version == NAGI_PHX_IP_VER(7, 7, 0) &&
          nbif->base_count == 6u && nbif->bases[5] == 0x12000u);
    CHECK(dmu != NULL && dmu->version == NAGI_PHX_IP_VER(3, 1, 4) &&
          dmu->base_count == 5u && dmu->bases[4] == 0x2403Cu);
    CHECK(smuio != NULL && smuio->version == NAGI_PHX_IP_VER(13, 0, 6) &&
          smuio->base_count == 2u && smuio->bases[1] == 0x16A00u);
    /* VCN capability bits stripped, subrev 1 preserved, harvest == HARVESTED from HARVEST_INFO! */
    CHECK(vcn != NULL && vcn->version == (NAGI_PHX_IP_VER(4, 0, 2) | 1u) &&
          vcn->harvest == NAGI_PHX_HARVEST_HARVESTED && vcn->base_count == 3u);

    /* Reserved ranges: [0] = UEFI GOP FB, [1] = IP discovery TMR [VramStart + VramSize - 64 KiB, 64 KiB). */
    CHECK(inv.reserved_range_count == 2u);
    CHECK(inv.reserved_ranges[0].start == host.GopFbStart && inv.reserved_ranges[0].size == host.GopFbSize);
    CHECK(inv.reserved_ranges[1].start == host.VramStart + host.VramSize - BC250_IP_IMAGE_BELOW_END &&
          inv.reserved_ranges[1].size == BC250_IP_IMAGE_BELOW_END);

    /* End-to-end runtime SMUIO base 1 -> GpuClockResolveDesc (VFCT verified 0x16a2d / 0x16a2e)! */
    CHECK(Bc250PhxInvExtractSmuioBase1(&inv, &smuioBase1) == BC250_PHX_INV_OK);
    CHECK(smuioBase1 == 0x16A00u);
    GpuClockResolveDesc(BC250_IP_VERSION(11, 0, 1), 0u, 1, (unsigned long)inv.bar5_mmio_len,
                        0ul, 0ul, 1, smuioBase1, &clockDesc);
    CHECK(clockDesc.MmioValid == 1u);
    CHECK(clockDesc.FrequencyHz == BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ);
    CHECK(clockDesc.UpperByteOffset == 0x16A2Dul * 4ul);
    CHECK(clockDesc.LowerByteOffset == 0x16A2Eul * 4ul);

    /* Positive case 2: VCN PRESENT, MSI UNKNOWN (M3 probe mode), extra reserved range appended. */
    BuildPhoenixDiscoveryImage(&table, 0, 1);
    CHECK(Bc250IpTableCheck(&table) == BC250_IP_GOOD);
    SeedLegionGoHostInput(&host);
    host.MsiCountState = NAGI_PHX_MSI_COUNT_UNKNOWN;
    host.MsiMessageCount = 0u;
    host.MsiMessageNumber = 0u;
    host.HasGopFb = 0u;
    host.GopFbStart = 0ull;
    host.GopFbSize = 0ull;
    host.ExtraReservedCount = 1u;
    host.ExtraReserved[0].start = host.VramStart + 0x01000000ull;
    host.ExtraReserved[0].size = 0x00100000ull;
    CHECK(Bc250PhxInvBuildFromIpTable(&table, &host, &inv) == BC250_PHX_INV_OK);
    vcn = FindRow(&inv, NAGI_PHX_HWID_VCN);
    CHECK(vcn != NULL && vcn->harvest == NAGI_PHX_HARVEST_PRESENT);
    CHECK(inv.msi_count_state == NAGI_PHX_MSI_COUNT_UNKNOWN);
    CHECK(inv.reserved_range_count == 2u);
    CHECK(inv.reserved_ranges[0].size == BC250_IP_IMAGE_BELOW_END);
    CHECK(inv.reserved_ranges[1].start == host.ExtraReserved[0].start &&
          inv.reserved_ranges[1].size == host.ExtraReserved[0].size);

    /* Positive case 3: 32-bit register bases (BaseBytes == 4), no HARVEST_INFO (BC250_IP_UNKNOWN ->
     * NAGI_PHX_HARVEST_UNKNOWN), RmmioRemapOffset == 0, ReserveIpDiscoveryTmr == 0, and exact 2^64
     * upper-edge VRAM boundary with TMR enabled. */
    BuildPhoenixDiscoveryImageEx(&table, 0, 0, 0, 0);
    CHECK(Bc250IpTableCheck(&table) == BC250_IP_GOOD);
    CHECK(table.BaseBytes == 4u);
    SeedLegionGoHostInput(&host);
    host.RmmioRemapOffset = 0ull;
    host.HasGopFb = 0u;
    host.GopFbStart = 0ull;
    host.GopFbSize = 0ull;
    host.ReserveIpDiscoveryTmr = 0u;
    CHECK(Bc250PhxInvBuildFromIpTable(&table, &host, &inv) == BC250_PHX_INV_OK);
    gc = FindRow(&inv, NAGI_PHX_HWID_GC);
    CHECK(gc != NULL && gc->harvest == NAGI_PHX_HARVEST_UNKNOWN && gc->bases[0] == 0x1260u && gc->bases[2] == 0x1C000u);
    CHECK(inv.reserved_range_count == 0u);
    CHECK(inv.rmmio_remap_offset == 0ull);

    /* Exact VramStart + VramSize == 2^64 boundary with ReserveIpDiscoveryTmr == 1 succeeds without overflow. */
    host.VramStart = 0xFFFFFFFFFFFF0000ull;
    host.VramSize = 0x10000ull;
    host.ReserveIpDiscoveryTmr = 1u;
    CHECK(Bc250PhxInvBuildFromIpTable(&table, &host, &inv) == BC250_PHX_INV_OK);
    CHECK(inv.reserved_range_count == 1u &&
          inv.reserved_ranges[0].start == 0xFFFFFFFFFFFF0000ull &&
          inv.reserved_ranges[0].size == BC250_IP_IMAGE_BELOW_END);
}

static void
CheckBuildFailsClosed(const BC250_IP_TABLE *table,
                      const BC250_PHX_INV_HOST_INPUT *host,
                      int expectedRc)
{
    NagiPhxInventory inv;
    memset(&inv, 0x5C, sizeof(inv));
    CHECK(Bc250PhxInvBuildFromIpTable(table, host, &inv) == expectedRc);
    CHECK(IsAllZero(&inv, sizeof(inv)));
}

static void
TestFailClosedContracts(void)
{
    BC250_IP_TABLE baseTable, badTable;
    BC250_PHX_INV_HOST_INPUT host;
    NagiPhxInventory inv;
    uint8_t mapped = 99u;
    uint32_t base1 = 99u;
    unsigned i;

    BuildPhoenixDiscoveryImage(&baseTable, 0, 0);
    CHECK(Bc250IpTableCheck(&baseTable) == BC250_IP_GOOD);
    SeedLegionGoHostInput(&host);

    /* Helper NULL / harvest / overlap guards */
    CHECK(Bc250PhxInvMapHarvest(BC250_IP_UNKNOWN, &mapped) == BC250_PHX_INV_OK && mapped == NAGI_PHX_HARVEST_UNKNOWN);
    CHECK(Bc250PhxInvMapHarvest(BC250_IP_PRESENT, &mapped) == BC250_PHX_INV_OK && mapped == NAGI_PHX_HARVEST_PRESENT);
    CHECK(Bc250PhxInvMapHarvest(BC250_IP_DISABLED, &mapped) == BC250_PHX_INV_OK && mapped == NAGI_PHX_HARVEST_HARVESTED);
    CHECK(Bc250PhxInvMapHarvest(3u, &mapped) == BC250_PHX_INV_ERR_HARVEST && mapped == NAGI_PHX_HARVEST_UNKNOWN);
    CHECK(Bc250PhxInvMapHarvest(BC250_IP_PRESENT, NULL) == BC250_PHX_INV_ERR_NULL);

    CHECK(Bc250PhxInvBuildFromIpTable(NULL, &host, &inv) == BC250_PHX_INV_ERR_NULL);
    CHECK(Bc250PhxInvBuildFromIpTable(&baseTable, NULL, &inv) == BC250_PHX_INV_ERR_NULL);
    CHECK(Bc250PhxInvBuildFromIpTable(&baseTable, &host, NULL) == BC250_PHX_INV_ERR_NULL);
    CHECK(Bc250PhxInvPopulateIpRows(NULL, &inv) == BC250_PHX_INV_ERR_NULL);
    CHECK(Bc250PhxInvPopulateIpRows(&baseTable, NULL) == BC250_PHX_INV_ERR_NULL);
    CHECK(Bc250PhxInvAppendReservedRange(NULL, 0x1000ull, 0x1000ull) == BC250_PHX_INV_ERR_NULL);
    CHECK(Bc250PhxInvBuildFromIpTable(&baseTable, &host, (NagiPhxInventory *)(void *)&baseTable) ==
          BC250_PHX_INV_ERR_NULL);
    CHECK(Bc250PhxInvBuildFromIpTable(&baseTable, &host, (NagiPhxInventory *)(void *)&host) ==
          BC250_PHX_INV_ERR_NULL);
    CHECK(Bc250PhxInvPopulateIpRows(&baseTable, (NagiPhxInventory *)(void *)&baseTable) ==
          BC250_PHX_INV_ERR_NULL);

    /* Unchecked / damaged / empty / OOB-Bytes / bad-BaseBytes IP table */
    badTable = baseTable;
    badTable.Fault = "damaged";
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_TABLE);

    badTable = baseTable;
    badTable.Count = 0u;
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_TABLE);

    badTable = baseTable;
    badTable.Count = BC250_IP_BLOCKS + 1u;
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_TABLE);

    badTable = baseTable;
    badTable.Bytes = 0u;
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_TABLE);

    /* Regression: Bytes > BC250_IP_IMAGE_BYTES with high At MUST fail closed without OOB memcpy! */
    badTable = baseTable;
    badTable.Bytes = 65535u;
    badTable.Blocks[0].At = 65000u;
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_TABLE);

    badTable = baseTable;
    badTable.BaseBytes = 6u;
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_TABLE);

    /* Table with only non-Phoenix HWIDs -> 0 Phoenix rows -> BC250_PHX_INV_ERR_TABLE */
    badTable = baseTable;
    for (i = 0u; i < badTable.Count; i++) {
        badTable.Blocks[i].HwId = 900u;
    }
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_TABLE);

    /* Non-zero die on a Phoenix HWID AND on a non-Phoenix HWID -> BC250_PHX_INV_ERR_DIE */
    badTable = baseTable;
    badTable.Blocks[0].Die = 1u;
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_DIE);

    badTable = baseTable;
    badTable.Blocks[badTable.Count] = badTable.Blocks[0];
    badTable.Blocks[badTable.Count].HwId = 777u; /* non-Phoenix block on die 1 */
    badTable.Blocks[badTable.Count].Die = 1u;
    badTable.Count++;
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_DIE);

    /* Direct Bc250PhxInvPopulateIpRows partial-fill failure zeroes Out->ip_rows cleanly */
    memset(&inv, 0x7E, sizeof(inv));
    CHECK(Bc250PhxInvPopulateIpRows(&badTable, &inv) == BC250_PHX_INV_ERR_DIE);
    CHECK(inv.ip_row_count == 0u && IsAllZero(inv.ip_rows, sizeof(inv.ip_rows)));

    /* Excess register bases (> NAGI_PHX_MAX_BASES == 8) -> BC250_PHX_INV_ERR_BASES (never truncated!) */
    badTable = baseTable;
    badTable.Blocks[3].Bases = (unsigned char)(NAGI_PHX_MAX_BASES + 1u);
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_BASES);

    /* Corrupt harvest state (> 2) -> BC250_PHX_INV_ERR_HARVEST */
    badTable = baseTable;
    badTable.Blocks[0].Harvest = 4u;
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_HARVEST);

    /* Duplicate (HwId, Instance) among Phoenix HWIDs -> BC250_PHX_INV_ERR_DUPLICATE */
    badTable = baseTable;
    badTable.Blocks[badTable.Count] = badTable.Blocks[0];
    badTable.Count++;
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_DUPLICATE);

    /* More than NAGI_PHX_MAX_IP_ROWS (32) distinct Phoenix instances -> BC250_PHX_INV_ERR_OVERFLOW */
    badTable = baseTable;
    badTable.Count = 0u;
    for (i = 0u; i < NAGI_PHX_MAX_IP_ROWS + 1u; i++) {
        badTable.Blocks[i] = baseTable.Blocks[0];
        badTable.Blocks[i].Instance = (unsigned char)i;
        badTable.Count++;
    }
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_OVERFLOW);

    /* Out-of-bounds block offset causing Bc250IpTableBase failure -> BC250_PHX_INV_ERR_TABLE */
    badTable = baseTable;
    badTable.Blocks[0].At = (unsigned short)badTable.Bytes;
    CheckBuildFailsClosed(&badTable, &host, BC250_PHX_INV_ERR_TABLE);

    /* PCI, BAR, RMMIO remap, 64-bit range overflow, MSI provenance, reserved ranges, boolean flags */
    SeedLegionGoHostInput(&host);
    host.VendorId = 0x8086u;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_PCI);

    SeedLegionGoHostInput(&host);
    host.DeviceId = 0u;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_PCI);

    SeedLegionGoHostInput(&host);
    host.Bar0FbStart = 0ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_BARS);

    SeedLegionGoHostInput(&host);
    host.Bar0FbLen = 0ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_BARS);

    SeedLegionGoHostInput(&host);
    host.Bar2DoorbellStart = 0ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_BARS);

    SeedLegionGoHostInput(&host);
    host.Bar2DoorbellLen = 0ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_BARS);

    SeedLegionGoHostInput(&host);
    host.Bar5MmioStart = 0ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_BARS);

    SeedLegionGoHostInput(&host);
    host.Bar5MmioLen = 0ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_BARS);

    SeedLegionGoHostInput(&host);
    host.RmmioRemapOffset = 0x40002ull; /* misaligned */
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_BARS);

    SeedLegionGoHostInput(&host);
    host.RmmioRemapOffset = host.Bar5MmioLen - 4ull; /* +8 exceeds BAR5 */
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_BARS);

    SeedLegionGoHostInput(&host);
    host.Bar5MmioLen = 0x200000000ull; /* > 4 GiB */
    host.RmmioRemapOffset = 0xFFFFFFFCull; /* u32+8 wrap */
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_BARS);

    SeedLegionGoHostInput(&host);
    host.Bar0FbStart = 0xFFFFFFFFFFFF0000ull;
    host.Bar0FbLen = 0x20000ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_OVERFLOW);

    SeedLegionGoHostInput(&host);
    host.Bar2DoorbellStart = 0xFFFFFFFFFFFF0000ull;
    host.Bar2DoorbellLen = 0x20000ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_OVERFLOW);

    SeedLegionGoHostInput(&host);
    host.Bar5MmioStart = 0xFFFFFFFFFFFF0000ull;
    host.Bar5MmioLen = 0x20000ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_OVERFLOW);

    SeedLegionGoHostInput(&host);
    host.VramStart = 0xFFFFFFFFFFFF0000ull;
    host.VramSize = 0x20000ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_OVERFLOW);

    SeedLegionGoHostInput(&host);
    host.GartStart = 0xFFFFFFFFFFFF0000ull;
    host.GartSize = 0x20000ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_OVERFLOW);

    /* MSI provenance: LINE_OR_INVALID, undefined enum, UNKNOWN with non-zero count/number,
     * VERIFIED with count != 1 or number != 0 */
    SeedLegionGoHostInput(&host);
    host.MsiCountState = NAGI_PHX_MSI_COUNT_LINE_OR_INVALID;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_MSI);

    SeedLegionGoHostInput(&host);
    host.MsiCountState = (NagiPhxMsiCountState)3;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_MSI);

    SeedLegionGoHostInput(&host);
    host.MsiCountState = NAGI_PHX_MSI_COUNT_UNKNOWN;
    host.MsiMessageCount = 1u; /* fabricated under UNKNOWN */
    host.MsiMessageNumber = 0u;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_MSI);

    SeedLegionGoHostInput(&host);
    host.MsiCountState = NAGI_PHX_MSI_COUNT_UNKNOWN;
    host.MsiMessageCount = 0u;
    host.MsiMessageNumber = 1u;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_MSI);

    SeedLegionGoHostInput(&host);
    host.MsiMessageCount = 2u;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_MSI);

    SeedLegionGoHostInput(&host);
    host.MsiMessageNumber = 1u;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_MSI);

    /* Reserved ranges: HasGopFb == 0 with non-zero start/size, zero-size GOP/Extra, TMR with small VRAM,
     * > 16 total ranges, u64 overflow */
    SeedLegionGoHostInput(&host);
    host.HasGopFb = 0u;
    host.GopFbSize = 0ull; /* GopFbStart still non-zero */
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_RESERVED);

    SeedLegionGoHostInput(&host);
    host.HasGopFb = 0u;
    host.GopFbStart = 0ull; /* GopFbSize still non-zero */
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_RESERVED);

    SeedLegionGoHostInput(&host);
    host.GopFbSize = 0ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_RESERVED);

    SeedLegionGoHostInput(&host);
    host.ExtraReservedCount = 1u;
    host.ExtraReserved[0].start = host.VramStart + 0x04000000ull;
    host.ExtraReserved[0].size = 0ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_RESERVED);

    SeedLegionGoHostInput(&host);
    host.ExtraReservedCount = 1u;
    host.ExtraReserved[0].start = 0xFFFFFFFFFFFFF000ull;
    host.ExtraReserved[0].size = 0x2000ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_OVERFLOW);

    SeedLegionGoHostInput(&host);
    host.VramSize = 4096ull; /* smaller than 64 KiB TMR */
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_RESERVED);

    SeedLegionGoHostInput(&host);
    host.ExtraReservedCount = NAGI_PHX_MAX_RESERVED + 1u;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_RESERVED);

    SeedLegionGoHostInput(&host);
    host.ExtraReservedCount = NAGI_PHX_MAX_RESERVED; /* GOP + TMR + 16 exceeds 16 */
    for (i = 0u; i < NAGI_PHX_MAX_RESERVED; i++) {
        host.ExtraReserved[i].start = host.VramStart + 0x02000000ull + (uint64_t)i * 4096ull;
        host.ExtraReserved[i].size = 4096ull;
    }
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_OVERFLOW);

    SeedLegionGoHostInput(&host);
    host.GopFbStart = 0xFFFFFFFFFFFFF000ull;
    host.GopFbSize = 0x2000ull;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_OVERFLOW);

    /* Invalid boolean switch > 1 */
    SeedLegionGoHostInput(&host);
    host.EnableMes = 2u;
    CheckBuildFailsClosed(&baseTable, &host, BC250_PHX_INV_ERR_FLAGS);

    /* SMUIO base 1 extraction edge cases: NULL, missing, harvested, base_count < 2, zero base1, duplicate conflict */
    CHECK(Bc250PhxInvExtractSmuioBase1(NULL, &base1) == BC250_PHX_INV_ERR_NULL && base1 == 0u);
    SeedLegionGoHostInput(&host);
    CHECK(Bc250PhxInvBuildFromIpTable(&baseTable, &host, &inv) == BC250_PHX_INV_OK);
    CHECK(Bc250PhxInvExtractSmuioBase1(&inv, NULL) == BC250_PHX_INV_ERR_NULL);

    {
        NagiPhxInventory badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[i].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_TABLE && base1 == 0u);

        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[i].base_count = 1u;
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_TABLE && base1 == 0u);

        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[i].bases[1] = 0u;
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_TABLE && base1 == 0u);

        /* Identical duplicate PRESENT SMUIO rows, conflicting base1, PRESENT before HARVESTED,
         * HARVESTED before PRESENT, HARVEST_UNKNOWN, missing SMUIO, base_count > max, die != 0,
         * non-zero instance ignored, ip_row_count == 0 / > max. */
        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[badInv.ip_row_count] = badInv.ip_rows[i]; /* identical duplicate */
                badInv.ip_row_count++;
                break;
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_DUPLICATE && base1 == 0u);

        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[badInv.ip_row_count] = badInv.ip_rows[i];
                badInv.ip_rows[badInv.ip_row_count].bases[1] = 0x16B00u;
                badInv.ip_row_count++;
                break;
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_DUPLICATE && base1 == 0u);

        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[badInv.ip_row_count] = badInv.ip_rows[i];
                badInv.ip_rows[badInv.ip_row_count].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED; /* PRESENT then HARVESTED */
                badInv.ip_row_count++;
                break;
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_DUPLICATE && base1 == 0u);

        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[badInv.ip_row_count] = badInv.ip_rows[i];
                badInv.ip_rows[i].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED; /* HARVESTED then PRESENT */
                badInv.ip_row_count++;
                break;
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_DUPLICATE && base1 == 0u);

        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[i].harvest = (uint8_t)NAGI_PHX_HARVEST_UNKNOWN;
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_TABLE && base1 == 0u);

        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[i].base_count = (uint8_t)(NAGI_PHX_MAX_BASES + 1u);
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_TABLE && base1 == 0u);

        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[i].hw_id = NAGI_PHX_HWID_GC; /* remove SMUIO */
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_TABLE && base1 == 0u);

        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[badInv.ip_row_count] = badInv.ip_rows[i];
                badInv.ip_rows[badInv.ip_row_count].die = 1u; /* multi-die SMUIO fails closed */
                badInv.ip_row_count++;
                break;
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_DIE && base1 == 0u);

        badInv = inv;
        for (i = 0u; i < badInv.ip_row_count; i++) {
            if (badInv.ip_rows[i].hw_id == NAGI_PHX_HWID_SMUIO) {
                badInv.ip_rows[badInv.ip_row_count] = badInv.ip_rows[i];
                badInv.ip_rows[badInv.ip_row_count].instance = 1u; /* non-zero instance on die 0 ignored */
                badInv.ip_rows[badInv.ip_row_count].bases[1] = 0x16F00u;
                badInv.ip_row_count++;
                break;
            }
        }
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_OK && base1 == 0x16A00u);

        badInv = inv;
        badInv.ip_row_count = 0u;
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_TABLE && base1 == 0u);

        badInv = inv;
        badInv.ip_row_count = NAGI_PHX_MAX_IP_ROWS + 1u;
        CHECK(Bc250PhxInvExtractSmuioBase1(&badInv, &base1) == BC250_PHX_INV_ERR_TABLE && base1 == 0u);
    }
}

int
main(void)
{
    TestRealIpDiscoveryToInventoryAndClockTsc();
    TestFailClosedContracts();
    printf("phoenix_inventory_bridge: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
