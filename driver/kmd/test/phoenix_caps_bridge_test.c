/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host unit and adversarial contract test for driver/kmd/phoenix_caps_bridge.h
 * and Bc250UmdCapsFillPhoenix(): bridges Phoenix M5 NagiPhxGfxConfig +
 * NagiPhxInventory + KMD host info into struct bc250_phoenix_caps_input and
 * the 1472-byte v3 BC25 UMD caps blob.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "phoenix_caps_bridge.h"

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

static int
IsAllByte(const void *buf, size_t n, unsigned char val)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t i;
    for (i = 0u; i < n; i++) {
        if (p[i] != val) {
            return 0;
        }
    }
    return 1;
}

/* Seed the exact NagiPhxGfxConfig, NagiPhxInventory, and host info produced by a
 * Lenovo Legion Go (1002:15BF rev 0x04, GC 11.0.1, SDMA 6.0.1, 3 GiB UMA carve-out). */
static void
SeedLegionGoFixture(NagiPhxGfxConfig *cfg, NagiPhxInventory *inv, BC250_PHX_CAPS_HOST_INFO *host)
{
    memset(cfg, 0, sizeof(*cfg));
    memset(inv, 0, sizeof(*inv));
    memset(host, 0, sizeof(*host));

    /* Exact shape emitted by nagi_phx_gfx_get_config() (including ids_flags == 0x09!). */
    cfg->ip_discovery_version = 0x0B0001u;
    cfg->family = 148u;
    cfg->external_rev = 3u; /* Live NBIO 7.7 strap chip_rev = 2 -> external_rev = 3 (distinct from PCI rev 4!) */
    cfg->gb_addr_config = 0x00000242u;
    cfg->vmid_mask_driver = 0x00FAu;
    cfg->num_se = 1u;
    cfg->num_sa_per_se = 2u;
    cfg->num_cu_per_sh = 6u;
    cfg->num_rb = 4u;
    cfg->num_tcc = 4u;
    cfg->gl2c_kib = 2048u;
    cfg->vram_type = AMDGPU_VRAM_TYPE_LPDDR5;
    cfg->vram_bit_width = 128u;
    cfg->ids_flags = 0x09u; /* Hardcoded in nagi_phx_adapter.c; bridge MUST NOT trust bit 3 blindly! */
    cfg->pfp_fw_version = 0x00000028u;
    cfg->me_fw_version = 0x00000019u;
    cfg->mec_fw_version = 0x0000001Eu;
    cfg->rlc_fw_version = 0x00000060u;
    cfg->mes_fw_version = 0x00000064u;
    cfg->mes_kiq_fw_version = 0x00000062u;
    cfg->sdma_fw_version = 0x00000015u;
    cfg->imu_fw_version = 0x0000000Cu;
    cfg->max_ibs_per_submit = 16u;
    cfg->max_submitted_ibs_gfx = 16u;
    cfg->max_submitted_ibs_compute = 16u;
    cfg->vm_num_ids_gfxhub = 16u;
    cfg->vm_num_ids_mmhub = 16u;
    cfg->mes_db_start_dw_offset = 0x800u;
    cfg->mes_doorbell_reserved_bytes = 12288u;

    inv->vendor_id = NAGI_PHX_PCI_VENDOR_AMD;
    inv->device_id = NAGI_PHX_PCI_DEVICE_PHOENIX;
    inv->subsys_vendor_id = NAGI_PHX_PCI_SUBSYS_VENDOR;
    inv->subsys_device_id = NAGI_PHX_PCI_SUBSYS_DEVICE;
    inv->revision_id = NAGI_PHX_PCI_REVISION_LEGION;
    inv->is_apu = true;
    inv->vram_size = 3ull * 1024ull * 1024ull * 1024ull;
    inv->bar0_fb_len = 256ull * 1024ull * 1024ull;
    inv->ip_row_count = 3u;

    inv->ip_rows[0].die = 0u;
    inv->ip_rows[0].hw_id = NAGI_PHX_HWID_GC;
    inv->ip_rows[0].instance = 0u;
    inv->ip_rows[0].harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
    inv->ip_rows[0].version = NAGI_PHX_IP_VER(11, 0, 1);

    inv->ip_rows[1].die = 0u;
    inv->ip_rows[1].hw_id = NAGI_PHX_HWID_SDMA0;
    inv->ip_rows[1].instance = 0u;
    inv->ip_rows[1].harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
    inv->ip_rows[1].version = NAGI_PHX_IP_VER(6, 0, 1);

    inv->ip_rows[2].die = 0u;
    inv->ip_rows[2].hw_id = NAGI_PHX_HWID_SMUIO;
    inv->ip_rows[2].instance = 0u;
    inv->ip_rows[2].harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
    inv->ip_rows[2].version = NAGI_PHX_IP_VER(13, 0, 6);

    host->PciDomain = 0u;
    host->PciBus = 0xC4u;
    host->PciDev = 0u;
    host->PciFunc = 0u;
    host->CuBitmap[0][0] = 0x3Fu;
    host->CuBitmap[0][1] = 0x3Fu;
    host->EnabledRbPipesMask = 0x0Fu;
    host->TccDisabledMask = 0u;
    host->CpuVisibleVramBytes = inv->vram_size; /* Full 3 GiB carve-out visible via FB_OFFSET */
    host->GttBytes = 8ull * 1024ull * 1024ull * 1024ull;
    host->GpuCounterFreqKhz = 0u; /* Default Phoenix spread-spectrum 99810 kHz */
    host->MinEngineClockKhz = 800000u;
    host->MaxEngineClockKhz = 2700000u;
    host->MinMemoryClockKhz = 800000u;
    host->MaxMemoryClockKhz = 3200000u;
    host->MeFeature = 40u;
    host->PfpFeature = 40u;
    host->MecFeature = 40u;
    host->SmcVersion = 0x004C4E00u;
    host->NodeCount = 3u; /* GFX + SDMA paging + COMPUTE */
    host->ConformantTruncCoordProven = 0u;
    host->UseGoldenGbAddrFlag = 0u; /* Live register read (not amdgpu's golden constant) */
    host->ExposeSdmaIp = 1u;
    host->ExplicitMaxSubmittedIbs = 1u;
}

/* Helper mirroring the real KMD two-step path: StartDevice calls Bc250PhxCapsTranslate
 * into Device->PhoenixCaps, then QueryAdapterInfo calls Bc250UmdCapsFillPhoenix(). */
static int
TranslateAndFill(const NagiPhxGfxConfig *cfg,
                 const NagiPhxInventory *inv,
                 const BC250_PHX_CAPS_HOST_INFO *host,
                 struct bc250_phoenix_caps_input *capsIn,
                 struct bc250_umd_private *scratch,
                 void *blob,
                 unsigned long blobBytes)
{
    int rc = Bc250PhxCapsTranslate(cfg, inv, host, capsIn);
    if (rc != BC250_PHX_BRIDGE_CAPS_OK) {
        return rc;
    }
    return Bc250UmdCapsFillPhoenix(capsIn, host->NodeCount, scratch, blob, blobBytes);
}

static void
CheckTranslateFailsClosed(const NagiPhxGfxConfig *cfg,
                          const NagiPhxInventory *inv,
                          const BC250_PHX_CAPS_HOST_INFO *host,
                          int expectedRc)
{
    struct bc250_phoenix_caps_input out;
    struct bc250_umd_private scratch;
    unsigned char blob[UMD_CAPS_BYTES];

    memset(&out, 0xA5, sizeof(out));
    memset(&scratch, 0x3C, sizeof(scratch));
    memset(blob, 0xC3, sizeof(blob));
    CHECK(TranslateAndFill(cfg, inv, host, &out, &scratch, blob, sizeof(blob)) == expectedRc);
    CHECK(IsAllZero(&out, sizeof(out)));
    CHECK(IsAllByte(blob, sizeof(blob), 0xC3u));
}

static void
TestChipRevAndIpHelpers(void)
{
    uint32_t chipRev = 99u;
    uint32_t ver = 0u;
    uint32_t mask = 0u;
    NagiPhxInventory inv;
    NagiPhxGfxConfig cfg;
    BC250_PHX_CAPS_HOST_INFO host;

    /* All 4 FAMILY_PHX ranges (amdgpu_asic_addr.h). */
    CHECK(Bc250PhxCapsChipRevFromExternal(0x01u, &chipRev) == BC250_PHX_BRIDGE_CAPS_OK && chipRev == 0u);
    CHECK(Bc250PhxCapsChipRevFromExternal(0x03u, &chipRev) == BC250_PHX_BRIDGE_CAPS_OK && chipRev == 2u);
    CHECK(Bc250PhxCapsChipRevFromExternal(0x7Fu, &chipRev) == BC250_PHX_BRIDGE_CAPS_OK && chipRev == 0x7Eu);
    CHECK(Bc250PhxCapsChipRevFromExternal(0x80u, &chipRev) == BC250_PHX_BRIDGE_CAPS_OK && chipRev == 0u);
    CHECK(Bc250PhxCapsChipRevFromExternal(0x82u, &chipRev) == BC250_PHX_BRIDGE_CAPS_OK && chipRev == 2u);
    CHECK(Bc250PhxCapsChipRevFromExternal(0xBFu, &chipRev) == BC250_PHX_BRIDGE_CAPS_OK && chipRev == 0x3Fu);
    CHECK(Bc250PhxCapsChipRevFromExternal(0xC0u, &chipRev) == BC250_PHX_BRIDGE_CAPS_OK && chipRev == 0u);
    CHECK(Bc250PhxCapsChipRevFromExternal(0xEFu, &chipRev) == BC250_PHX_BRIDGE_CAPS_OK && chipRev == 0x2Fu);
    CHECK(Bc250PhxCapsChipRevFromExternal(0xF0u, &chipRev) == BC250_PHX_BRIDGE_CAPS_OK && chipRev == 0u);
    CHECK(Bc250PhxCapsChipRevFromExternal(0xFEu, &chipRev) == BC250_PHX_BRIDGE_CAPS_OK && chipRev == 0x0Eu);

    CHECK(Bc250PhxCapsChipRevFromExternal(0x00u, &chipRev) == BC250_PHX_CAPS_ERR_EXT_REV && chipRev == 0u);
    CHECK(Bc250PhxCapsChipRevFromExternal(0xFFu, &chipRev) == BC250_PHX_CAPS_ERR_EXT_REV && chipRev == 0u);
    CHECK(Bc250PhxCapsChipRevFromExternal(0x01u, NULL) == BC250_PHX_CAPS_ERR_NULL);

    /* Node mask mapping (never sets bit 1 SDMA). */
    CHECK(Bc250PhxCapsResolveNodeMask(0u, &mask) == BC250_PHX_CAPS_ERR_NODE_COUNT && mask == 0u);
    CHECK(Bc250PhxCapsResolveNodeMask(1u, &mask) == BC250_PHX_BRIDGE_CAPS_OK && mask == 0x1u);
    CHECK(Bc250PhxCapsResolveNodeMask(2u, &mask) == BC250_PHX_BRIDGE_CAPS_OK && mask == 0x1u);
    CHECK(Bc250PhxCapsResolveNodeMask(3u, &mask) == BC250_PHX_BRIDGE_CAPS_OK && mask == 0x5u);
    CHECK(Bc250PhxCapsResolveNodeMask(4u, &mask) == BC250_PHX_BRIDGE_CAPS_OK && mask == 0xDu);
    CHECK(Bc250PhxCapsResolveNodeMask(3u, NULL) == BC250_PHX_CAPS_ERR_NULL);

    /* IP table resolution: present, duplicate identical, conflicting version, harvested, unknown, corrupt. */
    SeedLegionGoFixture(&cfg, &inv, &host);
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_BRIDGE_CAPS_OK &&
          ver == NAGI_PHX_IP_VER(11, 0, 1));
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_SDMA0, &ver) == BC250_PHX_BRIDGE_CAPS_OK &&
          ver == NAGI_PHX_IP_VER(6, 0, 1));
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_VCN, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE && ver == 0u);

    /* Identical duplicate PRESENT row is tolerated; conflicting version or harvest fails closed. */
    inv.ip_rows[inv.ip_row_count] = inv.ip_rows[0];
    inv.ip_row_count++;
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_BRIDGE_CAPS_OK &&
          ver == NAGI_PHX_IP_VER(11, 0, 1));

    inv.ip_rows[inv.ip_row_count - 1u].version = NAGI_PHX_IP_VER(11, 0, 4);
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE && ver == 0u);

    /* PRESENT followed by HARVESTED / UNKNOWN fails closed. */
    inv.ip_rows[inv.ip_row_count - 1u].version = NAGI_PHX_IP_VER(11, 0, 1);
    inv.ip_rows[inv.ip_row_count - 1u].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE && ver == 0u);

    inv.ip_rows[inv.ip_row_count - 1u].harvest = (uint8_t)NAGI_PHX_HARVEST_UNKNOWN;
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE && ver == 0u);

    /* HARVESTED / UNKNOWN appearing BEFORE a PRESENT row also fails closed (exercises sawNonPresent). */
    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[inv.ip_row_count] = inv.ip_rows[0];
    inv.ip_rows[0].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
    inv.ip_row_count++;
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE && ver == 0u);

    inv.ip_rows[0].harvest = (uint8_t)NAGI_PHX_HARVEST_UNKNOWN;
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE && ver == 0u);

    /* Solo UNKNOWN, corrupt harvest value (> 2), and version == 0 fail closed. */
    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[0].harvest = (uint8_t)NAGI_PHX_HARVEST_UNKNOWN;
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE && ver == 0u);

    inv.ip_rows[0].harvest = 3u; /* Corrupt harvest enum outside 0..2 */
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE && ver == 0u);

    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[0].version = 0u;
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE && ver == 0u);

    /* Non-zero die or instance rows do not interfere with die 0 instance 0. */
    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[inv.ip_row_count] = inv.ip_rows[0];
    inv.ip_rows[inv.ip_row_count].instance = 1u;
    inv.ip_rows[inv.ip_row_count].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
    inv.ip_row_count++;
    inv.ip_rows[inv.ip_row_count] = inv.ip_rows[0];
    inv.ip_rows[inv.ip_row_count].die = 1u;
    inv.ip_rows[inv.ip_row_count].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
    inv.ip_row_count++;
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_BRIDGE_CAPS_OK &&
          ver == NAGI_PHX_IP_VER(11, 0, 1));

    inv.ip_row_count = NAGI_PHX_MAX_IP_ROWS + 1u;
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE);
    inv.ip_row_count = 0u;
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_IP_TABLE);
    CHECK(Bc250PhxCapsResolveIpVersion(NULL, NAGI_PHX_HWID_GC, &ver) == BC250_PHX_CAPS_ERR_NULL);
    CHECK(Bc250PhxCapsResolveIpVersion(&inv, NAGI_PHX_HWID_GC, NULL) == BC250_PHX_CAPS_ERR_NULL);
}

static void
TestPositiveLegionGoAndVariants(void)
{
    NagiPhxGfxConfig cfg;
    NagiPhxInventory inv;
    BC250_PHX_CAPS_HOST_INFO host;
    struct bc250_phoenix_caps_input capsIn;
    struct bc250_umd_private scratch;
    struct bc250_umd_private blob;
    unsigned char paddedBlob[UMD_CAPS_BYTES + 64u];

    /* Case 1: Full Legion Go (3 GiB full visible VRAM, 3 nodes GFX+COMPUTE, SDMA 6.0.1,
     * live register gb_addr_config -> GOLDEN_GB_ADDR clear, GfxCfg.ids_flags == 0x09 MUST
     * NOT set CONFORMANT_TRUNC_COORD when unproven). Also checks trailing bytes untouched. */
    SeedLegionGoFixture(&cfg, &inv, &host);
    memset(&capsIn, 0xCC, sizeof(capsIn));
    memset(paddedBlob, 0xDD, sizeof(paddedBlob));
    CHECK(TranslateAndFill(&cfg, &inv, &host, &capsIn, &scratch, paddedBlob, sizeof(paddedBlob)) ==
          BC250_PHX_BRIDGE_CAPS_OK);
    memcpy(&blob, paddedBlob, sizeof(blob));
    CHECK(IsAllByte(paddedBlob + UMD_CAPS_BYTES, 64u, 0xDDu));

    /* D3D12 shell adapter-contract.h envelope invariants */
    CHECK(blob.magic == BC250_UMD_PRIVATE_MAGIC);
    CHECK(blob.version == BC250_UMD_PRIVATE_VERSION);
    CHECK(blob.size == UMD_CAPS_BYTES);
    CHECK((blob.flags & BC250_UMD_F_UNMEASURED) == 0u);
    CHECK((blob.flags & BC250_UMD_F_APU) != 0u);
    CHECK((blob.flags & BC250_UMD_F_ALL_VRAM_VISIBLE) != 0u);
    CHECK((blob.flags & BC250_UMD_F_GOLDEN_GB_ADDR) == 0u);
    CHECK((blob.flags & BC250_UMD_F_MULTI_IB_SUBMIT) != 0u);
    CHECK(blob.submittable_node_mask == 0x5u);

    /* Identity, revision separation, clock default, and CONFORMANT_TRUNC_COORD gating */
    CHECK(blob.device.device_id == 0x15BFu);
    CHECK(blob.device.pci_rev == 0x04u);
    CHECK(blob.device.chip_rev == 0x02u);
    CHECK(blob.device.external_rev == 0x03u);
    CHECK(blob.device.family == 148u);
    CHECK(blob.device.gpu_counter_freq == 99810u);
    CHECK(Bc250DeviceGpuCounterHz(BC250_IP_VERSION(11, 0, 1), 1, blob.device.gpu_counter_freq) ==
          BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ);
    CHECK((blob.device.ids_flags & AMDGPU_IDS_FLAGS_FUSION) != 0u);
    CHECK((blob.device.ids_flags & AMDGPU_IDS_FLAGS_CONFORMANT_TRUNC_COORD) == 0u);
    CHECK((blob.device.ids_flags & AMDGPU_IDS_FLAGS_GANG_SUBMIT) == 0u);
    CHECK(blob.device.num_shader_engines == 1u);
    CHECK(blob.device.num_shader_arrays_per_engine == 2u);
    CHECK(blob.device.num_cu_per_sh == 6u);
    CHECK(blob.device.cu_active_number == 12u);
    CHECK(blob.device.cu_bitmap[0][0] == 0x3Fu && blob.device.cu_bitmap[0][1] == 0x3Fu);
    CHECK(blob.device.enabled_rb_pipes_mask == 0x0Fu && blob.device.num_rb_pipes == 4u);
    CHECK(blob.device.num_tcc_blocks == 4u && blob.device.tcc_disabled_mask == 0u);
    CHECK(blob.device.tcp_cache_size == 32u);
    CHECK(blob.device.gl1c_cache_size == 256u);
    CHECK(blob.device.gl2c_cache_size == 2048u);
    CHECK(blob.device.mall_size == 0u);
    CHECK(blob.device.num_shader_visible_vgprs == 1024u);
    CHECK(blob.device.wave_front_size == 32u);
    CHECK(blob.device.vram_type == AMDGPU_VRAM_TYPE_LPDDR5);
    CHECK(blob.device.vram_bit_width == 128u);
    CHECK(blob.memory.vram.total_heap_size == 3ull * 1024ull * 1024ull * 1024ull);
    CHECK(blob.memory.cpu_accessible_vram.total_heap_size == 3ull * 1024ull * 1024ull * 1024ull);
    CHECK(blob.memory.gtt.total_heap_size == 8ull * 1024ull * 1024ull * 1024ull);
    CHECK(blob.hw_ip_mask == ((1u << AMDGPU_HW_IP_GFX) | (1u << AMDGPU_HW_IP_COMPUTE) | (1u << AMDGPU_HW_IP_DMA)));
    CHECK(blob.hw_ip[AMDGPU_HW_IP_GFX].ip_discovery_version == 0x0B0001u);
    CHECK(blob.hw_ip[AMDGPU_HW_IP_GFX].available_rings == 1u);
    CHECK(blob.hw_ip[AMDGPU_HW_IP_COMPUTE].available_rings == 1u);
    CHECK(blob.hw_ip[AMDGPU_HW_IP_DMA].ip_discovery_version == 0x060001u);
    CHECK(blob.hw_ip[AMDGPU_HW_IP_DMA].available_rings == 1u);
    CHECK(blob.max_submitted_ibs[AMDGPU_HW_IP_GFX] == 16u);
    CHECK(blob.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] == 16u);
    CHECK(blob.max_submitted_ibs[AMDGPU_HW_IP_DMA] == 16u);
    CHECK(blob.firmware.me_version == 0x19u && blob.firmware.me_feature == 40u);
    CHECK(blob.firmware.pfp_version == 0x28u && blob.firmware.pfp_feature == 40u);
    CHECK(blob.firmware.mec_version == 0x1Eu && blob.firmware.mec_feature == 40u);
    CHECK(blob.firmware.rlc_version == 0x60u && blob.firmware.sdma_version == 0x15u);
    CHECK(blob.firmware.smc_version == 0x004C4E00u && blob.firmware.reserved == 0u);
    CHECK(blob.kernel.pci_domain == 0u && blob.kernel.pci_bus == 0xC4u &&
          blob.kernel.pci_dev == 0u && blob.kernel.pci_func == 0u);

    /* Case 2: GFX-only (NodeCount == 2), BAR0-only CPU visibility (256 MiB < 3 GiB),
     * SDMA omitted (with max_ibs_per_submit == 0 tolerated when ExposeSdmaIp == 0),
     * golden constant flag set, live 100000 kHz counter, CONFORMANT_TRUNC_COORD proven. */
    SeedLegionGoFixture(&cfg, &inv, &host);
    host.NodeCount = 2u;
    host.CpuVisibleVramBytes = 256ull * 1024ull * 1024ull;
    host.ExposeSdmaIp = 0u;
    cfg.max_ibs_per_submit = 0u;
    host.UseGoldenGbAddrFlag = 1u;
    host.GpuCounterFreqKhz = 100000u;
    host.ConformantTruncCoordProven = 1u;
    CHECK(TranslateAndFill(&cfg, &inv, &host, &capsIn, &scratch, &blob, sizeof(blob)) ==
          BC250_PHX_BRIDGE_CAPS_OK);
    CHECK(blob.submittable_node_mask == 0x1u);
    CHECK(blob.hw_ip[AMDGPU_HW_IP_COMPUTE].available_rings == 0u);
    CHECK((blob.hw_ip_mask & (1u << AMDGPU_HW_IP_DMA)) == 0u);
    CHECK(blob.max_submitted_ibs[AMDGPU_HW_IP_GFX] == 16u);
    CHECK(blob.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] == 0u);
    CHECK(blob.max_submitted_ibs[AMDGPU_HW_IP_DMA] == 0u);
    CHECK((blob.flags & BC250_UMD_F_ALL_VRAM_VISIBLE) == 0u);
    CHECK((blob.flags & BC250_UMD_F_GOLDEN_GB_ADDR) != 0u);
    CHECK(blob.memory.cpu_accessible_vram.total_heap_size == 256ull * 1024ull * 1024ull);
    CHECK(blob.device.gpu_counter_freq == 100000u);
    CHECK((blob.device.ids_flags & AMDGPU_IDS_FLAGS_CONFORMANT_TRUNC_COORD) != 0u);

    /* Case 3a: Phoenix2 / Hawk Point2 (GC 11.0.4, external_rev 0xF1 -> chip_rev 1),
     * partial CU & TCC harvest, ExplicitMaxSubmittedIbs == 0 (Mesa defaults). */
    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.ip_discovery_version = 0x0B0004u;
    inv.ip_rows[0].version = NAGI_PHX_IP_VER(11, 0, 4);
    cfg.external_rev = 0xF1u;
    host.CuBitmap[0][0] = 0x0Fu;
    host.CuBitmap[0][1] = 0x0Fu;
    host.TccDisabledMask = 0x8u;
    host.ExplicitMaxSubmittedIbs = 0u;
    CHECK(TranslateAndFill(&cfg, &inv, &host, &capsIn, &scratch, &blob, sizeof(blob)) ==
          BC250_PHX_BRIDGE_CAPS_OK);
    CHECK(blob.device.external_rev == 0xF1u && blob.device.chip_rev == 1u);
    CHECK(blob.device.cu_active_number == 8u);
    CHECK(blob.device.tcc_disabled_mask == 0x8u);
    CHECK(blob.hw_ip[AMDGPU_HW_IP_GFX].ip_discovery_version == 0x0B0004u);
    CHECK(IsAllZero(blob.max_submitted_ibs, sizeof(blob.max_submitted_ibs)));

    /* Case 3b: Hawk Point1 (GC 11.0.1, external_rev 0xC1 -> chip_rev 1), plus 0 defaults
     * for vram_type/bit_width and non-zero low-byte subrev in gcVer32. */
    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[0].version = NAGI_PHX_IP_VER(11, 0, 1) | 0x02u; /* subrev 2, UAPI >> 8 stays 0x0B0001 */
    cfg.external_rev = 0xC1u;
    cfg.vram_type = 0u;
    cfg.vram_bit_width = 0u;
    CHECK(TranslateAndFill(&cfg, &inv, &host, &capsIn, &scratch, &blob, sizeof(blob)) ==
          BC250_PHX_BRIDGE_CAPS_OK);
    CHECK(blob.device.external_rev == 0xC1u && blob.device.chip_rev == 1u);
    CHECK(blob.device.vram_type == AMDGPU_VRAM_TYPE_LPDDR5);
    CHECK(blob.device.vram_bit_width == 128u);

    /* Case 4: Multi-SE with non-zero MALL and boundary 32 RBs / 32 TCCs (verifies num_rb * num_se). */
    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_se = 2u;
    cfg.num_rb = 16u; /* 16 per SE * 2 SE = 32 total RBs */
    cfg.num_tcc = 32u;
    host.MallSizeBytes = 16u * 1024u * 1024u;
    host.CuBitmap[0][0] = 0x3Fu;
    host.CuBitmap[0][1] = 0x3Fu;
    host.CuBitmap[1][0] = 0x3Fu;
    host.CuBitmap[1][1] = 0x3Fu;
    host.EnabledRbPipesMask = 0xFFFFFFFFu;
    host.TccDisabledMask = 0x80000000u;
    CHECK(TranslateAndFill(&cfg, &inv, &host, &capsIn, &scratch, &blob, sizeof(blob)) ==
          BC250_PHX_BRIDGE_CAPS_OK);
    CHECK(blob.device.num_shader_engines == 2u);
    CHECK(blob.device.num_rb_pipes == 32u);
    CHECK(blob.device.num_tcc_blocks == 32u);
    CHECK(blob.device.cu_active_number == 24u);

    /* Case 5: Cross-call node-count reduction fails closed in Bc250UmdCapsFillPhoenix without touching blob. */
    SeedLegionGoFixture(&cfg, &inv, &host);
    CHECK(Bc250PhxCapsTranslate(&cfg, &inv, &host, &capsIn) == BC250_PHX_BRIDGE_CAPS_OK);
    memset(&blob, 0xE1, sizeof(blob));
    CHECK(Bc250UmdCapsFillPhoenix(&capsIn, 2u, &scratch, &blob, sizeof(blob)) == BC250_PHX_CAPS_ERR_NODE_MASK);
    CHECK(IsAllByte(&blob, sizeof(blob), 0xE1u));

    /* Case 6: Phoenix VCN 4.0.2 live (NodeCount == 4, ExposeVcnIp == 1, vcn_fw_version == 0x09118022) -> BC25 v4. */
    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.vcn_fw_version = 0x09118022u;
    host.NodeCount = 4u;
    host.ExposeVcnIp = 1u;
    CHECK(TranslateAndFill(&cfg, &inv, &host, &capsIn, &scratch, &blob, sizeof(blob)) ==
          BC250_PHX_BRIDGE_CAPS_OK);
    CHECK(blob.version == BC250_UMD_PRIVATE_VERSION_VCN);
    CHECK(blob.size == UMD_CAPS_BYTES);
    CHECK(blob.submittable_node_mask == 0xDu);
    CHECK((blob.hw_ip_mask & (1u << AMDGPU_HW_IP_VCN_ENC)) != 0u);
    CHECK(blob.hw_ip[AMDGPU_HW_IP_VCN_ENC].hw_ip_version_major == 4u &&
          blob.hw_ip[AMDGPU_HW_IP_VCN_ENC].hw_ip_version_minor == 0u &&
          blob.hw_ip[AMDGPU_HW_IP_VCN_ENC].ib_start_alignment == 16u &&
          blob.hw_ip[AMDGPU_HW_IP_VCN_ENC].ib_size_alignment == 16u &&
          blob.hw_ip[AMDGPU_HW_IP_VCN_ENC].available_rings == 1u);
    CHECK(blob.hw_ip_instances[AMDGPU_HW_IP_VCN_ENC] == 1u);
    CHECK(blob.max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] == 16u);
    CHECK(blob.vcn_fw_version == 0x09118022u);
    CHECK(blob.vcn_dec_version == 9u);
    CHECK(blob.vcn_enc_version == 0x00010018u);
    CHECK(blob.vcn_unified_queues == 1u && blob.vcn_node_ordinal == 3u);
    /* NodeCount == 4 with ExposeVcnIp == 0 stays version 3 and clears bit 3. */
    host.ExposeVcnIp = 0u;
    CHECK(TranslateAndFill(&cfg, &inv, &host, &capsIn, &scratch, &blob, sizeof(blob)) ==
          BC250_PHX_BRIDGE_CAPS_OK);
    CHECK(blob.version == BC250_UMD_PRIVATE_VERSION && blob.submittable_node_mask == 0x5u);
    CHECK(blob.vcn_fw_version == 0u && blob.vcn_unified_queues == 0u && blob.vcn_node_ordinal == 0u);
}

static void
TestOverlapAndAliasingGuards(void)
{
    NagiPhxGfxConfig cfg;
    NagiPhxInventory inv;
    BC250_PHX_CAPS_HOST_INFO host;
    struct bc250_phoenix_caps_input capsIn;
    struct bc250_umd_private scratch;
    unsigned char shared[UMD_CAPS_BYTES + 256u];

    SeedLegionGoFixture(&cfg, &inv, &host);
    CHECK(Bc250PhxCapsTranslate(&cfg, &inv, &host, &capsIn) == BC250_PHX_BRIDGE_CAPS_OK);

    /* Identical scratch == out fails closed and leaves buffer untouched. */
    memset(shared, 0x91, sizeof(shared));
    CHECK(Bc250UmdCapsFillPhoenix(&capsIn, 3u, (struct bc250_umd_private *)shared,
                                  shared, UMD_CAPS_BYTES) == BC250_PHX_CAPS_ERR_NULL);
    CHECK(IsAllByte(shared, sizeof(shared), 0x91u));

    /* Forward overlap: scratch < out < scratch + UMD_CAPS_BYTES fails closed untouched. */
    memset(shared, 0x92, sizeof(shared));
    CHECK(Bc250UmdCapsFillPhoenix(&capsIn, 3u, (struct bc250_umd_private *)shared,
                                  shared + 128u, UMD_CAPS_BYTES) == BC250_PHX_CAPS_ERR_NULL);
    CHECK(IsAllByte(shared, sizeof(shared), 0x92u));

    /* Backward overlap: out < scratch < out + UMD_CAPS_BYTES fails closed untouched. */
    memset(shared, 0x93, sizeof(shared));
    CHECK(Bc250UmdCapsFillPhoenix(&capsIn, 3u, (struct bc250_umd_private *)(shared + 128u),
                                  shared, UMD_CAPS_BYTES) == BC250_PHX_CAPS_ERR_NULL);
    CHECK(IsAllByte(shared, sizeof(shared), 0x93u));

    /* Input overlapping out or scratch fails closed untouched. */
    memcpy(shared, &capsIn, sizeof(capsIn));
    CHECK(Bc250UmdCapsFillPhoenix((const struct bc250_phoenix_caps_input *)shared, 3u,
                                  &scratch, shared, UMD_CAPS_BYTES) == BC250_PHX_CAPS_ERR_NULL);
    CHECK(memcmp(shared, &capsIn, sizeof(capsIn)) == 0);
    CHECK(Bc250UmdCapsFillPhoenix((const struct bc250_phoenix_caps_input *)shared, 3u,
                                  (struct bc250_umd_private *)shared, &scratch, UMD_CAPS_BYTES) ==
          BC250_PHX_CAPS_ERR_NULL);

    /* Short output buffer fails closed untouched. */
    memset(shared, 0x94, sizeof(shared));
    CHECK(Bc250UmdCapsFillPhoenix(&capsIn, 3u, &scratch, shared, UMD_CAPS_BYTES - 1u) ==
          BC250_PHX_CAPS_ERR_NULL);
    CHECK(IsAllByte(shared, sizeof(shared), 0x94u));
}

static void
TestFailClosedContracts(void)
{
    NagiPhxGfxConfig cfg;
    NagiPhxInventory inv;
    BC250_PHX_CAPS_HOST_INFO host;
    struct bc250_phoenix_caps_input out;

    /* NULL guards */
    SeedLegionGoFixture(&cfg, &inv, &host);
    CheckTranslateFailsClosed(NULL, &inv, &host, BC250_PHX_CAPS_ERR_NULL);
    CheckTranslateFailsClosed(&cfg, NULL, &host, BC250_PHX_CAPS_ERR_NULL);
    CheckTranslateFailsClosed(&cfg, &inv, NULL, BC250_PHX_CAPS_ERR_NULL);
    CHECK(Bc250PhxCapsTranslate(&cfg, &inv, &host, NULL) == BC250_PHX_CAPS_ERR_NULL);

    /* Vendor / APU / PCI BDF / family guards */
    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.vendor_id = 0x10DEu;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_VENDOR);

    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.is_apu = false;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_VENDOR);

    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.device_id = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_PCI_ID);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.PciDomain = 0x10000u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_PCI_ID);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.PciBus = 0x100u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_PCI_ID);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.PciDev = 32u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_PCI_ID);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.PciFunc = 8u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_PCI_ID);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.family = 143u; /* FAMILY_NV (Cyan Skillfish) must never pass Phoenix bridge */
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_FAMILY);

    /* Unmeasured external_rev == 0 (before STEP_NBIO) must NEVER fall back to PCI rev! */
    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.external_rev = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_EXT_REV);

    /* IP table mismatch (GC 11.0.4 in table vs 11.0.1 in cfg), 32-bit shifted value in cfg,
     * harvested GC, non-Phoenix GC 11.0.0 / 11.5.0 */
    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[0].version = NAGI_PHX_IP_VER(11, 0, 4);
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_IP_TABLE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.ip_discovery_version = 0x0B000100u; /* Unshifted 32-bit word instead of 24-bit UAPI */
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_IP_TABLE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[0].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_IP_TABLE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[0].version = NAGI_PHX_IP_VER(11, 0, 0);
    cfg.ip_discovery_version = 0x0B0000u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_GFX_IP);

    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[0].version = NAGI_PHX_IP_VER(11, 5, 0);
    cfg.ip_discovery_version = 0x0B0500u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_GFX_IP);

    /* SDMA missing/harvested or wrong version (5.0.1 / 6.1.0) when ExposeSdmaIp == 1 */
    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[1].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_SDMA_TABLE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[1].version = NAGI_PHX_IP_VER(5, 0, 1);
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_SDMA_IP);

    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.ip_rows[1].version = NAGI_PHX_IP_VER(6, 1, 0);
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_SDMA_IP);

    /* Unmeasured GB_ADDR_CONFIG (0, all-ones, non-zero PIPE_INTERLEAVE_SIZE [5:3]) */
    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.gb_addr_config = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_GB_ADDR);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.gb_addr_config = 0xFFFFFFFFu;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_GB_ADDR);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.gb_addr_config = 0x0000024Au; /* bits [5:3] = 1 != 0 */
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_GB_ADDR);

    /* Explicit CPU-visible VRAM required (0 or > vram_size fails closed) */
    SeedLegionGoFixture(&cfg, &inv, &host);
    host.CpuVisibleVramBytes = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_VIS_VRAM);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.CpuVisibleVramBytes = inv.vram_size + 4096ull;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_VIS_VRAM);

    /* Topology, CU bitmap, RB, TCC, cache, firmware, memory, clock, node count, host flags */
    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_se = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_TOPOLOGY);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_se = 5u;
    host.MallSizeBytes = 16u * 1024u * 1024u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_TOPOLOGY);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_se = 2u;
    host.MallSizeBytes = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_TOPOLOGY);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_sa_per_se = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_TOPOLOGY);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_sa_per_se = 3u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_TOPOLOGY);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_cu_per_sh = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_TOPOLOGY);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_cu_per_sh = 17u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_TOPOLOGY);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.CuBitmap[0][0] = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_CU_BITMAP);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.CuBitmap[0][0] = 0x7Fu; /* bit 6 out of 6 CUs/SA */
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_CU_BITMAP);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.CuBitmap[0][2] = 0x01u; /* non-zero outside num_sa_per_se == 2 */
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_CU_BITMAP);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.CuBitmap[1][0] = 0x01u; /* non-zero outside num_se == 1 */
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_CU_BITMAP);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_rb = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_RB_TCC);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_rb = 33u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_RB_TCC);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_tcc = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_RB_TCC);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.num_tcc = 33u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_RB_TCC);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.EnabledRbPipesMask = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_RB_TCC);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.EnabledRbPipesMask = 0x10u; /* bit 4 out of 4 RBs */
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_RB_TCC);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.TccDisabledMask = 0x0Fu; /* all 4 TCCs disabled */
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_RB_TCC);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.TccDisabledMask = 0x10u; /* bit 4 out of 4 TCCs */
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_RB_TCC);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.gl2c_kib = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_GL2C_CACHE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.gl2c_kib = BC250_PHX_MAX_CACHE_KB + 1u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_GL2C_CACHE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.TcpCacheSizeKb = BC250_PHX_MAX_CACHE_KB + 1u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_GL2C_CACHE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.Gl1cCacheSizeKb = BC250_PHX_MAX_CACHE_KB + 1u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_GL2C_CACHE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.me_fw_version = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_FIRMWARE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.pfp_fw_version = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_FIRMWARE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.mec_fw_version = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_FIRMWARE);

    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.vram_size = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    SeedLegionGoFixture(&cfg, &inv, &host);
    inv.vram_size = BC250_PHX_MAX_VRAM_BYTES + 4096ull;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.GttBytes = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.GttBytes = BC250_PHX_MAX_GTT_BYTES + 4096ull;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.MaxEngineClockKhz = 500u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.MinEngineClockKhz = host.MaxEngineClockKhz + 1u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.MinMemoryClockKhz = host.MaxMemoryClockKhz + 1u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.MinMemoryClockKhz = 0u;
    host.MaxMemoryClockKhz = 500u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.vram_type = AMDGPU_VRAM_TYPE_LPDDR5 + 1u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.NodeCount = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_NODE_COUNT);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.ConformantTruncCoordProven = 2u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_HOST_FLAGS);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.UseGoldenGbAddrFlag = 2u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_HOST_FLAGS);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.ExposeSdmaIp = 2u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_HOST_FLAGS);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.ExplicitMaxSubmittedIbs = 2u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_HOST_FLAGS);

    SeedLegionGoFixture(&cfg, &inv, &host);
    host.ExposeVcnIp = 2u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_HOST_FLAGS);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.max_submitted_ibs_gfx = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MAX_IBS);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.max_ibs_per_submit = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MAX_IBS);

    SeedLegionGoFixture(&cfg, &inv, &host);
    cfg.max_submitted_ibs_compute = 0u;
    CheckTranslateFailsClosed(&cfg, &inv, &host, BC250_PHX_CAPS_ERR_MAX_IBS);

    /* When NodeCount == 2 (compute closed), zero max_submitted_ibs_compute is VALID. */
    host.NodeCount = 2u;
    CHECK(Bc250PhxCapsTranslate(&cfg, &inv, &host, &out) == BC250_PHX_BRIDGE_CAPS_OK);
    CHECK(out.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] == 0u);
}

int
main(void)
{
    TestChipRevAndIpHelpers();
    TestPositiveLegionGoAndVariants();
    TestOverlapAndAliasingGuards();
    TestFailClosedContracts();
    printf("phoenix_caps_bridge: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
