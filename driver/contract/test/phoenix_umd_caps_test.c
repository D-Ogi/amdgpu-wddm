/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/contract/test/phoenix_umd_caps_test.c - host unit tests for
 * bc250_umd_caps_phoenix.h (Phoenix / Hawk Point v3 BC25 UMD caps builder).
 *
 * Verifies:
 *   1. Positive Legion Go (1002:15BF, GC 11.0.1, 1 SE / 2 SA / 12 CU, 2 MiB L2, 1024 VGPR)
 *      build with compute node closed and open, Phoenix2 and Hawk Point SKUs, and opt-in
 *      CONFORMANT_TRUNC_COORD gating.
 *   2. Exact D3D12 shell adapter-contract.h envelope and Mesa ac_gpu_info invariants.
 *   3. Exact 32-bit IP discovery ((maj<<24)|(min<<16)|(rev<<8)) -> UAPI >> 8 conversion.
 *   4. Fail-closed negative controls on every error code and boundary condition (zeroing output).
 *   5. Optional binary dump (--dump-blob <path>) for cross-repo end-to-end verification
 *      directly against Mesa's radv_wddm2_parse_bc250_caps_blob() + ac_gpu_info.c.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "bc250_umd_caps_phoenix.h"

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
is_all_zero(const void *buf, size_t n)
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

static void
make_legion_go_input(struct bc250_phoenix_caps_input *in, int compute_open)
{
    memset(in, 0, sizeof(*in));
    in->pci_device_id = 0x15BFu;
    in->pci_rev = 0x04u;
    in->chip_rev = 0x04u;
    in->external_rev = 0x01u; /* PHOENIX1 */

    in->gfx_ip_ver_32 = 0x0B000100u;  /* GC 11.0.1 */
    in->sdma_ip_ver_32 = 0x06000100u; /* SDMA 6.0.1 */

    in->num_se = 1u;
    in->num_sa_per_se = 2u;
    in->num_cu_per_sa = 6u;
    in->cu_bitmap[0][0] = 0x3Fu;
    in->cu_bitmap[0][1] = 0x3Fu;
    in->enabled_rb_pipes_mask = 0x0Fu;
    in->num_rb_pipes = 4u;
    in->num_tcc_blocks = 4u;
    in->tcc_disabled_mask = 0u;

    in->gb_addr_config = 0x00000242u; /* 4-RB Phoenix (NUM_PKRS=2, PIPE_INTERLEAVE_SIZE=0) */
    in->tcp_cache_size_kb = 32u;
    in->gl1c_cache_size_kb = 256u;
    in->gl2c_cache_size_kb = 2048u;
    in->mall_size_bytes = 0u;

    in->vram_bytes = 4ull * 1024ull * 1024ull * 1024ull;
    in->cpu_visible_vram_bytes = in->vram_bytes;
    in->gtt_bytes = 8ull * 1024ull * 1024ull * 1024ull;
    in->vram_type = AMDGPU_VRAM_TYPE_LPDDR5;
    in->vram_bit_width = 128u;
    in->gpu_counter_freq_khz = 100000u;
    in->min_engine_clock_khz = 800000u;
    in->max_engine_clock_khz = 2700000u;
    in->min_memory_clock_khz = 800000u;
    in->max_memory_clock_khz = 3200000u;

    in->fw.me_version = 100u;
    in->fw.me_feature = 40u;
    in->fw.pfp_version = 100u;
    in->fw.pfp_feature = 40u;
    in->fw.mec_version = 100u;
    in->fw.mec_feature = 40u;
    in->fw.rlc_version = 10u;
    in->fw.sdma_version = 10u;

    in->submittable_node_mask = compute_open ? 0x5u : 0x1u;
    in->flags = BC250_UMD_F_APU | BC250_UMD_F_ALL_VRAM_VISIBLE | BC250_UMD_F_MULTI_IB_SUBMIT;
    in->pci_domain = 0u;
    in->pci_bus = 0xC4u;
    in->pci_dev = 0u;
    in->pci_func = 0u;
}

static void
check_fail_closed(const struct bc250_phoenix_caps_input *in, int expected_rc)
{
    struct bc250_umd_private out;
    memset(&out, 0xA5, sizeof(out));
    CHECK(bc250_umd_caps_build_phoenix(in, &out) == expected_rc);
    CHECK(is_all_zero(&out, sizeof(out)));
}

static void
test_positive_legion_go(const char *dump_path)
{
    struct bc250_phoenix_caps_input in;
    struct bc250_umd_private out;

    /* Case 1: Legion Go 1002:15BF, compute node closed, default trunc_coord off. */
    make_legion_go_input(&in, 0);
    memset(&out, 0xA5, sizeof(out));
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);

    /* Envelope invariants matching driver/umd/d3d12/adapter-contract.h */
    CHECK(out.magic == BC250_UMD_PRIVATE_MAGIC);
    CHECK(out.version == 3u);
    CHECK(out.size == 1472u);
    CHECK((out.flags & BC250_UMD_F_APU) != 0u);
    CHECK((out.flags & BC250_UMD_F_ALL_VRAM_VISIBLE) != 0u);
    CHECK((out.flags & BC250_UMD_F_MULTI_IB_SUBMIT) != 0u);
    CHECK(out.submittable_node_mask == 0x1u);

    /* Silicon / Mesa GFX11 invariants */
    CHECK(out.device.device_id == 0x15BFu);
    CHECK(out.device.family == 0x94u);
    CHECK(out.device.external_rev == 0x01u);
    CHECK(out.device.num_shader_engines == 1u);
    CHECK(out.device.num_shader_arrays_per_engine == 2u);
    CHECK(out.device.num_cu_per_sh == 6u);
    CHECK(out.device.cu_active_number == 12u);
    CHECK(out.device.cu_ao_mask == 0u);
    CHECK(out.device.num_rb_pipes == 4u);
    CHECK(out.device.enabled_rb_pipes_mask == 0x0Fu);
    CHECK(out.device.num_tcc_blocks == 4u);
    CHECK(out.device.tcc_disabled_mask == 0u);
    CHECK(out.device.wave_front_size == 32u);
    CHECK(out.device.num_shader_visible_vgprs == 1024u);
    CHECK(out.device.virtual_address_offset == 0x200000ull);
    CHECK(out.device.virtual_address_max == 0x800000000000ull);
    CHECK(out.device.high_va_offset == 0xffff800000000000ull);
    CHECK(out.device.high_va_max == 0xffffffffffbf0000ull);
    CHECK(out.device.tcp_cache_size == 32u);
    CHECK(out.device.gl1c_cache_size == 256u);
    CHECK(out.device.gl2c_cache_size == 2048u);
    CHECK(out.device.mall_size == 0u);
    CHECK((out.device.ids_flags & AMDGPU_IDS_FLAGS_FUSION) != 0u);
    CHECK((out.device.ids_flags & AMDGPU_IDS_FLAGS_CONFORMANT_TRUNC_COORD) == 0u);
    CHECK((out.device.ids_flags & AMDGPU_IDS_FLAGS_GANG_SUBMIT) == 0u);
    CHECK(out.device.userq_ip_mask == 0u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_GFX].hw_ip_version_major == 11u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_GFX].hw_ip_version_minor == 0u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_GFX].ip_discovery_version == 0x000B0001u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_GFX].available_rings == 1u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_COMPUTE].available_rings == 0u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_DMA].hw_ip_version_major == 6u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_DMA].hw_ip_version_minor == 0u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_DMA].ip_discovery_version == 0x00060001u);
    CHECK(out.tiling.gb_addr_config == 0x00000242u);
    CHECK(out.firmware.reserved == 0u);
    CHECK(out.kernel.drm_major == 3u && out.kernel.drm_minor >= 59u);
    CHECK(out.kernel.address32_hi == 0xffff8000u);

    if (dump_path != NULL) {
        FILE *fp = NULL;
#if defined(_MSC_VER)
        if (fopen_s(&fp, dump_path, "wb") != 0) {
            fp = NULL;
        }
#else
        fp = fopen(dump_path, "wb");
#endif
        CHECK(fp != NULL);
        if (fp != NULL) {
            CHECK(fwrite(&out, 1u, sizeof(out), fp) == sizeof(out));
            fclose(fp);
        }
    }

    /* Case 2: Compute node open (0x5), Phoenix2 external_rev, partial visible VRAM, opt-in trunc_coord. */
    make_legion_go_input(&in, 1);
    in.external_rev = 0x80u; /* Phoenix2 */
    in.cu_bitmap[0][0] = 0x0Fu;
    in.cu_bitmap[0][1] = 0x00u; /* 4 active CUs in SA0 */
    in.flags = BC250_UMD_F_APU | BC250_UMD_F_MULTI_IB_SUBMIT;
    in.cpu_visible_vram_bytes = 256ull * 1024ull * 1024ull;
    in.sdma_ip_ver_32 = 0u; /* Omit SDMA IP */
    in.conformant_trunc_coord = 1u;
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);
    CHECK(out.device.cu_active_number == 4u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_COMPUTE].available_rings == 1u);
    CHECK((out.hw_ip_mask & (1u << AMDGPU_HW_IP_DMA)) == 0u);
    CHECK(out.memory.cpu_accessible_vram.total_heap_size == 256ull * 1024ull * 1024ull);
    CHECK((out.flags & BC250_UMD_F_ALL_VRAM_VISIBLE) == 0u);
    CHECK((out.device.ids_flags & AMDGPU_IDS_FLAGS_CONFORMANT_TRUNC_COORD) != 0u);

    /* Case 3: Hawk Point1 (external_rev 0xC0) and partial TCC harvest (1 of 4 disabled). */
    make_legion_go_input(&in, 0);
    in.external_rev = 0xC0u;
    in.tcc_disabled_mask = 0x8u;
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);
    CHECK(out.device.external_rev == 0xC0u);
    CHECK(out.device.tcc_disabled_mask == 0x8u);
}

static void
test_negative_fail_closed(void)
{
    struct bc250_phoenix_caps_input in;

    /* NULL checks (poison out before NULL-input call) */
    check_fail_closed(NULL, BC250_PHX_CAPS_ERR_NULL);
    make_legion_go_input(&in, 0);
    CHECK(bc250_umd_caps_build_phoenix(&in, NULL) == BC250_PHX_CAPS_ERR_NULL);

    /* PCI ID bounds */
    make_legion_go_input(&in, 0);
    in.pci_device_id = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_PCI_ID);
    in.pci_device_id = 0x10000u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_PCI_ID);

    /* external_rev bounds (0 and 0xFF invalid) */
    make_legion_go_input(&in, 0);
    in.external_rev = 0x00u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_EXT_REV);
    in.external_rev = 0xFFu;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_EXT_REV);

    /* GFX IP version (reject non-11.0.x: 10.1.3, 11.1.0, 11.5.0 Strix) */
    make_legion_go_input(&in, 0);
    in.gfx_ip_ver_32 = 0x0A010300u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_GFX_IP);
    in.gfx_ip_ver_32 = 0x0B010000u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_GFX_IP);
    in.gfx_ip_ver_32 = 0x0B050000u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_GFX_IP);

    /* SDMA IP version (reject non-6.0.x: 5.0.1, 6.1.0) */
    make_legion_go_input(&in, 0);
    in.sdma_ip_ver_32 = 0x05000100u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_SDMA_IP);
    in.sdma_ip_ver_32 = 0x06010000u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_SDMA_IP);

    /* Topology bounds (SA > 2, CU/SA > 16, num_se > 1 with mall_size == 0) */
    make_legion_go_input(&in, 0);
    in.num_sa_per_se = 3u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_TOPOLOGY);
    make_legion_go_input(&in, 0);
    in.num_cu_per_sa = 17u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_TOPOLOGY);
    make_legion_go_input(&in, 0);
    in.num_se = 2u;
    in.cu_bitmap[1][0] = 0x3Fu;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_TOPOLOGY);

    /* CU bitmap checks (zero total, out-of-range bit, SA0 empty while SA1 active) */
    make_legion_go_input(&in, 0);
    in.cu_bitmap[0][0] = 0u;
    in.cu_bitmap[0][1] = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_CU_BITMAP);
    make_legion_go_input(&in, 0);
    in.cu_bitmap[0][0] = 0x40u; /* bit 6 invalid for num_cu_per_sa=6 */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_CU_BITMAP);
    make_legion_go_input(&in, 0);
    in.cu_bitmap[0][0] = 0x00u;
    in.cu_bitmap[0][1] = 0x3Fu; /* ac_se_is_disabled sees SA0 == 0 */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_CU_BITMAP);

    /* RB & TCC cross-validation */
    make_legion_go_input(&in, 0);
    in.enabled_rb_pipes_mask = 0x10u; /* bit 4 invalid for num_rb_pipes=4 */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_RB_TCC);
    make_legion_go_input(&in, 0);
    in.tcc_disabled_mask = 0x0Fu; /* all 4 TCCs disabled */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_RB_TCC);
    make_legion_go_input(&in, 0);
    in.tcc_disabled_mask = 0x10u; /* out-of-range TCC bit */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_RB_TCC);

    /* Cache size bounds (zero L2 and 32-bit * 1024 overflow) */
    make_legion_go_input(&in, 0);
    in.gl2c_cache_size_kb = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_GL2C_CACHE);
    make_legion_go_input(&in, 0);
    in.gl2c_cache_size_kb = 0x00400000u; /* wraps to 0 in Mesa * 1024 */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_GL2C_CACHE);

    /* GB_ADDR_CONFIG checks (0, 0xFFFFFFFF, non-zero PIPE_INTERLEAVE_SIZE bits [5:3]) */
    make_legion_go_input(&in, 0);
    in.gb_addr_config = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_GB_ADDR);
    in.gb_addr_config = 0xFFFFFFFFu;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_GB_ADDR);
    in.gb_addr_config = 0x0000024Au; /* bit 3 set => PIPE_INTERLEAVE_SIZE=1 */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_GB_ADDR);

    /* Memory / clocks / vram_type checks */
    make_legion_go_input(&in, 0);
    in.gtt_bytes = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MEM_CLOCK);
    make_legion_go_input(&in, 0);
    in.max_engine_clock_khz = 999u;
    in.min_engine_clock_khz = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MEM_CLOCK);
    make_legion_go_input(&in, 0);
    in.min_engine_clock_khz = in.max_engine_clock_khz + 1u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MEM_CLOCK);
    make_legion_go_input(&in, 0);
    in.min_memory_clock_khz = in.max_memory_clock_khz + 1u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MEM_CLOCK);
    make_legion_go_input(&in, 0);
    in.vram_type = AMDGPU_VRAM_TYPE_LPDDR5 + 1u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    /* Visible VRAM overflow and contradictory ALL_VRAM_VISIBLE + partial vis VRAM */
    make_legion_go_input(&in, 0);
    in.cpu_visible_vram_bytes = in.vram_bytes + 4096ull;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_VIS_VRAM);
    make_legion_go_input(&in, 0);
    in.cpu_visible_vram_bytes = 256ull * 1024ull * 1024ull; /* ALL_VRAM_VISIBLE still set in flags */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_VIS_VRAM);

    /* Node mask (missing bit 0, forbidden bit 1 SDMA, undefined bit 3) */
    make_legion_go_input(&in, 0);
    in.submittable_node_mask = 0x4u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_NODE_MASK);
    in.submittable_node_mask = 0x3u; /* bit 1 SDMA forbidden */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_NODE_MASK);
    in.submittable_node_mask = 0x9u; /* undefined bit 3 */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_NODE_MASK);

    /* Flags (unknown flag bit, invalid conformant_trunc_coord) */
    make_legion_go_input(&in, 0);
    in.flags |= 0x80000000u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_FLAGS);
    make_legion_go_input(&in, 0);
    in.conformant_trunc_coord = 2u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_FLAGS);

    /* Firmware (missing ME / PFP / MEC or non-zero reserved wire word) */
    make_legion_go_input(&in, 0);
    in.fw.me_version = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_FIRMWARE);
    make_legion_go_input(&in, 0);
    in.fw.pfp_version = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_FIRMWARE);
    make_legion_go_input(&in, 0);
    in.fw.mec_version = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_FIRMWARE);
    make_legion_go_input(&in, 0);
    in.fw.reserved = 1u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_FIRMWARE);

    /* Already-shifted 24-bit UAPI versions must fail closed */
    make_legion_go_input(&in, 0);
    in.gfx_ip_ver_32 = 0x000B0001u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_GFX_IP);
    make_legion_go_input(&in, 0);
    in.sdma_ip_ver_32 = 0x00060001u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_SDMA_IP);

    /* Non-zero cu_bitmap outside active (num_se, num_sa_per_se) must fail closed */
    make_legion_go_input(&in, 0);
    in.cu_bitmap[1][0] = 0x1u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_CU_BITMAP);
    make_legion_go_input(&in, 0);
    in.cu_bitmap[0][2] = 0x1u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_CU_BITMAP);

    /* Memory heap upper bounds (prevent uint32_t KiB wrap / 256 MiB align overflow in Mesa) */
    make_legion_go_input(&in, 0);
    in.gtt_bytes = BC250_PHX_MAX_GTT_BYTES + 1024ull;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MEM_CLOCK);
    make_legion_go_input(&in, 0);
    in.vram_bytes = BC250_PHX_MAX_VRAM_BYTES + 1024ull;
    in.cpu_visible_vram_bytes = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MEM_CLOCK);

    /* PCI rev / BDF range bounds */
    make_legion_go_input(&in, 0);
    in.pci_rev = 0x100u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_PCI_ID);
    make_legion_go_input(&in, 0);
    in.pci_domain = 0x10000u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_PCI_ID);
    make_legion_go_input(&in, 0);
    in.pci_bus = 0x100u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_PCI_ID);
    make_legion_go_input(&in, 0);
    in.pci_dev = 32u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_PCI_ID);
    make_legion_go_input(&in, 0);
    in.pci_func = 8u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_PCI_ID);

    /* max_submitted_ibs[] partial or inactive-slot configurations must fail closed */
    make_legion_go_input(&in, 1); /* GFX + COMPUTE + DMA active */
    in.max_submitted_ibs[AMDGPU_HW_IP_GFX] = 4u;
    in.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = 0u;
    in.max_submitted_ibs[AMDGPU_HW_IP_DMA] = 2u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MAX_IBS);

    make_legion_go_input(&in, 1);
    in.max_submitted_ibs[AMDGPU_HW_IP_GFX] = 4u;
    in.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = 4u;
    in.max_submitted_ibs[AMDGPU_HW_IP_DMA] = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MAX_IBS);

    make_legion_go_input(&in, 1);
    in.max_submitted_ibs[AMDGPU_HW_IP_GFX] = 0u;
    in.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = 4u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MAX_IBS);

    make_legion_go_input(&in, 0); /* GFX + DMA active, COMPUTE inactive */
    in.max_submitted_ibs[AMDGPU_HW_IP_GFX] = 4u;
    in.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = 4u;
    in.max_submitted_ibs[AMDGPU_HW_IP_DMA] = 2u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MAX_IBS);

    make_legion_go_input(&in, 1);
    in.max_submitted_ibs[AMDGPU_HW_IP_GFX] = 4u;
    in.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = 4u;
    in.max_submitted_ibs[AMDGPU_HW_IP_DMA] = 2u;
    in.max_submitted_ibs[3] = 1u; /* inactive slot */
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MAX_IBS);
}

static void
test_boundary_positives(void)
{
    struct bc250_phoenix_caps_input in;
    struct bc250_umd_private out;

    /* Zero-default fallbacks + explicit PCI BDF + explicit max_submitted_ibs[] */
    make_legion_go_input(&in, 1);
    in.tcp_cache_size_kb = 0u;
    in.gl1c_cache_size_kb = 0u;
    in.vram_type = 0u;
    in.vram_bit_width = 0u;
    in.cpu_visible_vram_bytes = 0u;
    in.pci_domain = 0x1234u;
    in.pci_bus = 0xC4u;
    in.pci_dev = 31u;
    in.pci_func = 7u;
    in.max_submitted_ibs[AMDGPU_HW_IP_GFX] = 4u;
    in.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = 8u;
    in.max_submitted_ibs[AMDGPU_HW_IP_DMA] = 2u;
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);
    CHECK(out.device.tcp_cache_size == 32u);
    CHECK(out.device.gl1c_cache_size == 256u);
    CHECK(out.device.vram_type == AMDGPU_VRAM_TYPE_LPDDR5);
    CHECK(out.device.vram_bit_width == 128u);
    CHECK(out.memory.cpu_accessible_vram.total_heap_size == in.vram_bytes);
    CHECK((out.flags & BC250_UMD_F_ALL_VRAM_VISIBLE) != 0u);
    CHECK(out.kernel.pci_domain == 0x1234u);
    CHECK(out.kernel.pci_bus == 0xC4u);
    CHECK(out.kernel.pci_dev == 31u);
    CHECK(out.kernel.pci_func == 7u);
    CHECK(out.max_submitted_ibs[AMDGPU_HW_IP_GFX] == 4u);
    CHECK(out.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] == 8u);
    CHECK(out.max_submitted_ibs[AMDGPU_HW_IP_DMA] == 2u);
    CHECK(out.max_submitted_ibs[3] == 0u);

    /* Shift boundaries: num_cu_per_sa == 16, num_rb_pipes == 32, num_tcc_blocks == 32, max VRAM/GTT */
    make_legion_go_input(&in, 0);
    in.num_cu_per_sa = 16u;
    in.cu_bitmap[0][0] = 0xFFFFu;
    in.cu_bitmap[0][1] = 0xFFFFu;
    in.num_rb_pipes = 32u;
    in.enabled_rb_pipes_mask = 0xFFFFFFFFu;
    in.num_tcc_blocks = 32u;
    in.tcc_disabled_mask = 0x80000000u;
    in.vram_bytes = BC250_PHX_MAX_VRAM_BYTES;
    in.cpu_visible_vram_bytes = 0u;
    in.gtt_bytes = BC250_PHX_MAX_GTT_BYTES;
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);
    CHECK(out.device.cu_active_number == 32u);
    CHECK(out.device.enabled_rb_pipes_mask == 0xFFFFFFFFu);
    CHECK(out.device.num_tcc_blocks == 32u);
    CHECK(out.memory.vram.total_heap_size == BC250_PHX_MAX_VRAM_BYTES);
    CHECK(out.memory.gtt.total_heap_size == BC250_PHX_MAX_GTT_BYTES);
}

static void
test_vcn_v4(void)
{
    struct bc250_phoenix_caps_input in;
    struct bc250_umd_private out;

    /* VCN live: BC25 v4, strictly 1472 bytes, IP 7 populated, submittable_node_mask 0xD. */
    make_legion_go_input(&in, 1);
    in.vcn_fw_version = 0x09118022u;
    in.expose_vcn_ip = 1u;
    in.submittable_node_mask = 0xDu;
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);
    CHECK(out.magic == BC250_UMD_PRIVATE_MAGIC);
    CHECK(out.version == BC250_UMD_PRIVATE_VERSION_VCN);
    CHECK(out.size == 1472u);
    CHECK(out.submittable_node_mask == 0xDu);
    CHECK((out.hw_ip_mask & (1u << AMDGPU_HW_IP_VCN_ENC)) != 0u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_VCN_ENC].hw_ip_version_major == 4u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_VCN_ENC].hw_ip_version_minor == 0u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_VCN_ENC].capabilities_flags == 0u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_VCN_ENC].ib_start_alignment == 16u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_VCN_ENC].ib_size_alignment == 16u);
    CHECK(out.hw_ip[AMDGPU_HW_IP_VCN_ENC].available_rings == 1u);
    CHECK(out.hw_ip_instances[AMDGPU_HW_IP_VCN_ENC] == 1u);
    CHECK(out.max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] == 16u);
    CHECK(out.vcn_fw_version == 0x09118022u);
    CHECK(out.vcn_dec_version == 9u);
    /* Encoder 1.24. The revision is in the low twelve firmware bits. */
    CHECK(out.vcn_enc_version == 0x00010018u);
    CHECK(out.vcn_unified_queues == 1u);
    CHECK(out.vcn_node_ordinal == 3u);

    /* A synthetic version puts different bits on both sides of each field boundary. */
    in.vcn_fw_version = 0x0ABCD123u;
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);
    CHECK(out.vcn_fw_version == 0x0ABCD123u);
    CHECK(out.vcn_dec_version == 10u);
    CHECK(out.vcn_enc_version == 0x000B00CDu);

    /* expose_vcn_ip == 0 or vcn_fw_version == 0 keeps version 3 and zero VCN fields. */
    make_legion_go_input(&in, 1);
    in.vcn_fw_version = 0x09118022u;
    in.expose_vcn_ip = 0u;
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);
    CHECK(out.version == BC250_UMD_PRIVATE_VERSION);
    CHECK((out.hw_ip_mask & (1u << AMDGPU_HW_IP_VCN_ENC)) == 0u);
    CHECK(out.vcn_fw_version == 0u && out.vcn_dec_version == 0u && out.vcn_enc_version == 0u);
    CHECK(out.vcn_unified_queues == 0u && out.vcn_node_ordinal == 0u);

    make_legion_go_input(&in, 1);
    in.vcn_fw_version = 0u;
    in.expose_vcn_ip = 1u;
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);
    CHECK(out.version == BC250_UMD_PRIVATE_VERSION);
    CHECK(out.vcn_unified_queues == 0u && out.vcn_node_ordinal == 0u);

    /* Explicit limits must cover each active IP and fit the unified ring. */
    make_legion_go_input(&in, 1);
    in.expose_vcn_ip = 1u;
    in.vcn_fw_version = 0x09118022u;
    in.submittable_node_mask = 0xDu;
    in.max_submitted_ibs[AMDGPU_HW_IP_GFX] = 4u;
    in.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = 4u;
    in.max_submitted_ibs[AMDGPU_HW_IP_DMA] = 2u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MAX_IBS);
    in.max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] = 17u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_MAX_IBS);
    in.max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] = 1u;
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);
    CHECK(out.max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] == 1u);
    in.max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] = 16u;
    CHECK(bc250_umd_caps_build_phoenix(&in, &out) == BC250_PHX_CAPS_OK);
    CHECK(out.max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] == 16u);

    /* Shared version gate: only versions 3 and 4 are accepted. */
    CHECK(!bc250_umd_private_version_supported(0u));
    CHECK(!bc250_umd_private_version_supported(1u));
    CHECK(!bc250_umd_private_version_supported(2u));
    CHECK(bc250_umd_private_version_supported(BC250_UMD_PRIVATE_VERSION));
    CHECK(bc250_umd_private_version_supported(BC250_UMD_PRIVATE_VERSION_VCN));
    CHECK(!bc250_umd_private_version_supported(5u));
    CHECK(!bc250_umd_private_version_supported(0xFFFFFFFFu));

    /* Fail closed on invalid expose_vcn_ip or bit 3 without VCN active. */
    make_legion_go_input(&in, 1);
    in.expose_vcn_ip = 2u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_FLAGS);
    make_legion_go_input(&in, 1);
    in.submittable_node_mask = 0xDu;
    in.expose_vcn_ip = 0u;
    check_fail_closed(&in, BC250_PHX_CAPS_ERR_NODE_MASK);
}

int
main(int argc, char **argv)
{
    const char *dump_path = NULL;
    if (argc >= 3 && strcmp(argv[1], "--dump-blob") == 0) {
        dump_path = argv[2];
    }

    test_positive_legion_go(dump_path);
    test_negative_fail_closed();
    test_boundary_positives();
    test_vcn_v4();

    printf("phoenix_umd_caps_test: checks=%u failures=%u\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
