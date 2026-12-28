/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/contract/bc250_umd_caps_phoenix.h - pure-C, WDK-free version-3 BC25 UMD caps
 * builder for AMD Phoenix / Hawk Point (FAMILY_PHX, GC 11.0.x).
 *
 * Compiles identically under WDK /kernel (zero CRT dependency) and user-mode clang-cl
 * so KMD and cross-repo Mesa contract tests execute the exact same serialization logic.
 * BC-250 (1002:13FE) keeps its byte-identical umd_caps_blob untouched.
 */
#ifndef BC250_UMD_CAPS_PHOENIX_H
#define BC250_UMD_CAPS_PHOENIX_H

#include "bc250_umd_private.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* AMD family and revision constants matching amdgpu_asic_addr.h (FAMILY_PHX = 0x94).
 * Covers Phoenix1 (0x01..0x7F), Phoenix2 (0x80..0xBF), Hawk Point1 (0xC0..0xEF),
 * and Hawk Point2 (0xF0..0xFE). */
#define BC250_PHX_FAMILY_ID            0x94u
#define BC250_PHX_EXT_REV_MIN          0x01u
#define BC250_PHX_EXT_REV_MAX          0xFEu

/* Upper bound for KiB cache fields so (kb * 1024u) never overflows 32-bit uint32_t in Mesa. */
#define BC250_PHX_MAX_CACHE_KB         (0xFFFFFFFFu / 1024u)

/* Upper bounds for memory heap bytes so Mesa uint32_t KiB fields (and 256 MiB VRAM alignment)
 * never overflow or wrap in ac_gpu_info.c. */
#define BC250_PHX_MAX_GTT_BYTES        (0xFFFFFFFFull * 1024ull)
#define BC250_PHX_MAX_VRAM_BYTES       ((0xFFFFFFFFull - (256ull * 1024ull)) * 1024ull)

/* Node mask bits allowed for UMD submission: bit 0 (GFX) required, bit 2 (COMPUTE) optional,
 * and bit 3 (VCN) optional when expose_vcn_ip && vcn_fw_version != 0.
 * Bit 1 (SDMA copy node without VMID SubmitCommandVirtual) and bits 4..31 stay strictly clear. */
#define BC250_PHX_ALLOWED_NODE_MASK     0x5u
#define BC250_PHX_ALLOWED_NODE_MASK_VCN 0xDu

#define BC250_PHX_ALLOWED_FLAGS \
    (BC250_UMD_F_APU | BC250_UMD_F_ALL_VRAM_VISIBLE | BC250_UMD_F_GOLDEN_GB_ADDR | \
     BC250_UMD_F_MULTI_IB_SUBMIT)

/* Return codes for bc250_umd_caps_build_phoenix (0 on success, negative on fail-closed refusal). */
#define BC250_PHX_CAPS_OK                 0
#define BC250_PHX_CAPS_ERR_NULL          -1
#define BC250_PHX_CAPS_ERR_PCI_ID        -2
#define BC250_PHX_CAPS_ERR_EXT_REV       -3
#define BC250_PHX_CAPS_ERR_GFX_IP        -4
#define BC250_PHX_CAPS_ERR_TOPOLOGY      -5
#define BC250_PHX_CAPS_ERR_CU_BITMAP     -6
#define BC250_PHX_CAPS_ERR_RB_TCC        -7
#define BC250_PHX_CAPS_ERR_GL2C_CACHE    -8
#define BC250_PHX_CAPS_ERR_GB_ADDR       -9
#define BC250_PHX_CAPS_ERR_MEM_CLOCK    -10
#define BC250_PHX_CAPS_ERR_NODE_MASK    -11
#define BC250_PHX_CAPS_ERR_FLAGS        -12
#define BC250_PHX_CAPS_ERR_FIRMWARE     -13
#define BC250_PHX_CAPS_ERR_SDMA_IP      -14
#define BC250_PHX_CAPS_ERR_VIS_VRAM     -15
#define BC250_PHX_CAPS_ERR_MAX_IBS      -16

/* Convert a 32-bit IP discovery version ((maj << 24) | (min << 16) | (rev << 8) | subrev)
 * into the Linux AMDGPU UAPI ip_discovery_version layout ((maj << 16) | (min << 8) | rev). */
static __inline __u32
bc250_phx_ip_ver32_to_uapi(__u32 ip_ver_32)
{
    return (ip_ver_32 >> 8u) & 0x00FFFFFFu;
}

static __inline __u32
bc250_phx_popcount32(__u32 v)
{
    __u32 count = 0u;
    while (v != 0u) {
        v &= (v - 1u);
        count++;
    }
    return count;
}

struct bc250_phoenix_caps_input {
    __u32 pci_device_id;
    __u32 pci_rev;
    __u32 chip_rev;
    __u32 external_rev;               /* 0x01..0xFE (Phoenix1/2, Hawk Point1/2) */

    /* 32-bit IP discovery versions: (maj << 24) | (min << 16) | (rev << 8) | subrev */
    __u32 gfx_ip_ver_32;              /* required: GC 11.0.x (e.g. 0x0B000100 for GC 11.0.1) */
    __u32 sdma_ip_ver_32;             /* optional (0 = omit DMA IP): SDMA 6.0.x (e.g. 0x06000100) */

    /* Shader and backend topology (bounded to Mesa ac_gpu_info limits) */
    __u32 num_se;                     /* 1..4 (must be 1 when mall_size_bytes == 0) */
    __u32 num_sa_per_se;              /* 1..2 (AMD_MAX_SA_PER_SE = 2; Phoenix1 = 2) */
    __u32 num_cu_per_sa;              /* 1..16 (fits uint16_t cu_mask; Phoenix1 = 6) */
    __u32 cu_bitmap[4][4];
    __u32 enabled_rb_pipes_mask;      /* non-zero subset of low num_rb_pipes bits */
    __u32 num_rb_pipes;               /* 1..32 (Phoenix1 = 4) */
    __u32 num_tcc_blocks;             /* 1..32 (Phoenix1 = 4) */
    __u32 tcc_disabled_mask;          /* subset of low num_tcc_blocks bits, < num_tcc_blocks set */

    /* Tiling and caches */
    __u32 gb_addr_config;             /* required: non-zero, PIPE_INTERLEAVE_SIZE [5:3] == 0 */
    __u32 tcp_cache_size_kb;          /* 0 -> default 32 KiB; <= BC250_PHX_MAX_CACHE_KB */
    __u32 gl1c_cache_size_kb;         /* 0 -> default 256 KiB; <= BC250_PHX_MAX_CACHE_KB */
    __u32 gl2c_cache_size_kb;         /* required: 1..BC250_PHX_MAX_CACHE_KB (2048 on Phoenix) */
    __u32 mall_size_bytes;            /* 0 on Phoenix APU */

    /* Memory and clocks */
    __u64 vram_bytes;                 /* required: non-zero */
    __u64 cpu_visible_vram_bytes;     /* 0 -> equals vram_bytes; must be <= vram_bytes */
    __u64 gtt_bytes;                  /* required: non-zero (APU max_heap_size_kb source) */
    __u32 vram_type;                  /* 0 -> AMDGPU_VRAM_TYPE_LPDDR5; <= AMDGPU_VRAM_TYPE_LPDDR5 */
    __u32 vram_bit_width;             /* 0 -> 128 */
    __u32 gpu_counter_freq_khz;       /* required: non-zero (e.g. 100000 kHz) */
    __u32 min_engine_clock_khz;       /* <= max_engine_clock_khz */
    __u32 max_engine_clock_khz;       /* required: >= 1000 kHz */
    __u32 min_memory_clock_khz;       /* <= max_memory_clock_khz */
    __u32 max_memory_clock_khz;       /* 0 or >= 1000 kHz */

    /* Hardware feature proof flags (set only when KMD programmed the matching register) */
    __u32 conformant_trunc_coord;     /* 0 = omit IDS flag; 1 = TA_CNTL2.TRUNCATE_COORD_MODE == 1 */

    /* Firmware versions (ME, PFP, MEC must be non-zero; reserved must be 0) */
    struct bc250_umd_firmware fw;

    /* WDDM node/submit policy and PCI BDF */
    __u32 submittable_node_mask;      /* bit 0 (GFX) required; optional bit 2 (COMPUTE), bit 3 (VCN); other bits 0 */
    __u32 flags;                      /* subset of BC250_PHX_ALLOWED_FLAGS */
    __u32 max_submitted_ibs[BC250_UMD_HW_IP_MAX]; /* 0 lets RADV use ac_get_default_max_submitted_ibs */
    __u32 pci_domain;
    __u32 pci_bus;
    __u32 pci_dev;
    __u32 pci_func;

    /* VCN 4.0.2 unified queue (version 4 when expose_vcn_ip != 0 && vcn_fw_version != 0) */
    __u32 vcn_fw_version;
    __u32 expose_vcn_ip;
};

/* Validate a bc250_phoenix_caps_input without writing any output blob.
 * Returns BC250_PHX_CAPS_OK on success (optionally returning total active CUs
 * in *out_cu_total) or a negative BC250_PHX_CAPS_ERR_* code on any violation. */
static __inline int
bc250_umd_caps_validate_phoenix(const struct bc250_phoenix_caps_input *in,
                                __u32 *out_cu_total)
{
    __u32 se, sa, i;
    __u32 gfx_maj, gfx_min;
    __u32 sdma_maj, sdma_min;
    __u32 cu_total = 0u;
    __u32 valid_cu_mask, valid_rb_mask, valid_tcc_mask;
    __u32 any_max_ibs = 0u;

    if (out_cu_total != 0) {
        *out_cu_total = 0u;
    }
    if (in == 0) {
        return BC250_PHX_CAPS_ERR_NULL;
    }
    if (in->pci_device_id == 0u || in->pci_device_id > 0xFFFFu ||
        in->pci_rev > 0xFFu || in->pci_domain > 0xFFFFu ||
        in->pci_bus > 0xFFu || in->pci_dev > 31u || in->pci_func > 7u) {
        return BC250_PHX_CAPS_ERR_PCI_ID;
    }
    if (in->external_rev < BC250_PHX_EXT_REV_MIN ||
        in->external_rev > BC250_PHX_EXT_REV_MAX) {
        return BC250_PHX_CAPS_ERR_EXT_REV;
    }

    gfx_maj = (in->gfx_ip_ver_32 >> 24u) & 0xFFu;
    gfx_min = (in->gfx_ip_ver_32 >> 16u) & 0xFFu;
    if (gfx_maj != 11u || gfx_min != 0u) {
        return BC250_PHX_CAPS_ERR_GFX_IP;
    }

    if (in->sdma_ip_ver_32 != 0u) {
        sdma_maj = (in->sdma_ip_ver_32 >> 24u) & 0xFFu;
        sdma_min = (in->sdma_ip_ver_32 >> 16u) & 0xFFu;
        if (sdma_maj != 6u || sdma_min != 0u) {
            return BC250_PHX_CAPS_ERR_SDMA_IP;
        }
    }

    /* Mesa ac_gpu_info.h: AMD_MAX_SA_PER_SE = 2, uint16_t cu_mask[][], and
     * ac_fill_attribute_ring_info asserts info->num_se == 1 when mall_size == 0. */
    if (in->num_se == 0u || in->num_se > 4u ||
        in->num_sa_per_se == 0u || in->num_sa_per_se > 2u ||
        in->num_cu_per_sa == 0u || in->num_cu_per_sa > 16u ||
        (in->mall_size_bytes == 0u && in->num_se != 1u)) {
        return BC250_PHX_CAPS_ERR_TOPOLOGY;
    }

    valid_cu_mask = (1u << in->num_cu_per_sa) - 1u;
    for (se = 0u; se < 4u; se++) {
        for (sa = 0u; sa < 4u; sa++) {
            __u32 bits = in->cu_bitmap[se][sa];
            if (se >= in->num_se || sa >= in->num_sa_per_se) {
                if (bits != 0u) {
                    return BC250_PHX_CAPS_ERR_CU_BITMAP;
                }
            } else {
                if ((bits & ~valid_cu_mask) != 0u) {
                    return BC250_PHX_CAPS_ERR_CU_BITMAP;
                }
                cu_total += bc250_phx_popcount32(bits);
            }
        }
        /* Mesa ac_se_is_disabled() treats an SE as disabled when cu_mask[se][0] == 0. */
        if (se < in->num_se && in->cu_bitmap[se][0] == 0u) {
            return BC250_PHX_CAPS_ERR_CU_BITMAP;
        }
    }
    if (cu_total == 0u) {
        return BC250_PHX_CAPS_ERR_CU_BITMAP;
    }

    if (in->num_rb_pipes == 0u || in->num_rb_pipes > 32u ||
        in->num_tcc_blocks == 0u || in->num_tcc_blocks > 32u) {
        return BC250_PHX_CAPS_ERR_RB_TCC;
    }
    valid_rb_mask = (in->num_rb_pipes == 32u) ? 0xFFFFFFFFu : ((1u << in->num_rb_pipes) - 1u);
    valid_tcc_mask = (in->num_tcc_blocks == 32u) ? 0xFFFFFFFFu : ((1u << in->num_tcc_blocks) - 1u);
    if (in->enabled_rb_pipes_mask == 0u ||
        (in->enabled_rb_pipes_mask & ~valid_rb_mask) != 0u ||
        (in->tcc_disabled_mask & ~valid_tcc_mask) != 0u ||
        bc250_phx_popcount32(in->tcc_disabled_mask) >= in->num_tcc_blocks) {
        return BC250_PHX_CAPS_ERR_RB_TCC;
    }

    if (in->gl2c_cache_size_kb == 0u || in->gl2c_cache_size_kb > BC250_PHX_MAX_CACHE_KB ||
        in->tcp_cache_size_kb > BC250_PHX_MAX_CACHE_KB ||
        in->gl1c_cache_size_kb > BC250_PHX_MAX_CACHE_KB) {
        return BC250_PHX_CAPS_ERR_GL2C_CACHE;
    }
    /* Non-zero, not bus-error all-ones, and PIPE_INTERLEAVE_SIZE bits [5:3] == 0 (256 B). */
    if (in->gb_addr_config == 0u || in->gb_addr_config == 0xFFFFFFFFu ||
        ((in->gb_addr_config >> 3u) & 0x7u) != 0u) {
        return BC250_PHX_CAPS_ERR_GB_ADDR;
    }
    if (in->vram_bytes == 0u || in->vram_bytes > BC250_PHX_MAX_VRAM_BYTES ||
        in->gtt_bytes == 0u || in->gtt_bytes > BC250_PHX_MAX_GTT_BYTES ||
        in->gpu_counter_freq_khz == 0u ||
        in->max_engine_clock_khz < 1000u ||
        in->min_engine_clock_khz > in->max_engine_clock_khz ||
        in->min_memory_clock_khz > in->max_memory_clock_khz ||
        (in->max_memory_clock_khz != 0u && in->max_memory_clock_khz < 1000u) ||
        in->vram_type > AMDGPU_VRAM_TYPE_LPDDR5) {
        return BC250_PHX_CAPS_ERR_MEM_CLOCK;
    }
    if (in->cpu_visible_vram_bytes > in->vram_bytes) {
        return BC250_PHX_CAPS_ERR_VIS_VRAM;
    }
    if ((in->flags & BC250_UMD_F_ALL_VRAM_VISIBLE) != 0u &&
        in->cpu_visible_vram_bytes != 0u &&
        in->cpu_visible_vram_bytes != in->vram_bytes) {
        return BC250_PHX_CAPS_ERR_VIS_VRAM;
    }
    {
        int vcn_active = (in->expose_vcn_ip != 0u && in->vcn_fw_version != 0u);
        __u32 allowed_node_mask = vcn_active ? BC250_PHX_ALLOWED_NODE_MASK_VCN : BC250_PHX_ALLOWED_NODE_MASK;
        if (in->expose_vcn_ip > 1u) {
            return BC250_PHX_CAPS_ERR_FLAGS;
        }
        if ((in->submittable_node_mask & 1u) == 0u ||
            (in->submittable_node_mask & ~allowed_node_mask) != 0u) {
            return BC250_PHX_CAPS_ERR_NODE_MASK;
        }
    }
    if ((in->flags & ~BC250_PHX_ALLOWED_FLAGS) != 0u ||
        in->conformant_trunc_coord > 1u) {
        return BC250_PHX_CAPS_ERR_FLAGS;
    }
    if (in->fw.me_version == 0u || in->fw.pfp_version == 0u || in->fw.mec_version == 0u ||
        in->fw.reserved != 0u) {
        return BC250_PHX_CAPS_ERR_FIRMWARE;
    }
    /* max_submitted_ibs[]: either all zero (Mesa uses ac_get_default_max_submitted_ibs) or
     * every active IP is non-zero and every inactive IP slot is strictly zero. */
    for (i = 0u; i < BC250_UMD_HW_IP_MAX; i++) {
        any_max_ibs |= in->max_submitted_ibs[i];
    }
    if (any_max_ibs != 0u) {
        int has_compute = ((in->submittable_node_mask & (1u << 2)) != 0u);
        int has_dma = (in->sdma_ip_ver_32 != 0u);
        int has_vcn = (in->expose_vcn_ip != 0u && in->vcn_fw_version != 0u);
        if (in->max_submitted_ibs[AMDGPU_HW_IP_GFX] == 0u) {
            return BC250_PHX_CAPS_ERR_MAX_IBS;
        }
        if ((in->max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] != 0u) != has_compute) {
            return BC250_PHX_CAPS_ERR_MAX_IBS;
        }
        if ((in->max_submitted_ibs[AMDGPU_HW_IP_DMA] != 0u) != has_dma) {
            return BC250_PHX_CAPS_ERR_MAX_IBS;
        }
        for (i = 3u; i < BC250_UMD_HW_IP_MAX; i++) {
            if (i == AMDGPU_HW_IP_VCN_ENC && has_vcn) {
                if (in->max_submitted_ibs[i] == 0u || in->max_submitted_ibs[i] > 16u) {
                    return BC250_PHX_CAPS_ERR_MAX_IBS;
                }
                continue;
            }
            if (in->max_submitted_ibs[i] != 0u) {
                return BC250_PHX_CAPS_ERR_MAX_IBS;
            }
        }
    }

    if (out_cu_total != 0) {
        *out_cu_total = cu_total;
    }
    return BC250_PHX_CAPS_OK;
}

/* Populate a 1472-byte version-3 or version-4 bc250_umd_private blob for Phoenix / Hawk Point.
 * Fails closed and leaves *out zeroed on any invalid or incomplete input. */
static __inline int
bc250_umd_caps_build_phoenix(const struct bc250_phoenix_caps_input *in,
                             struct bc250_umd_private *out)
{
    unsigned char *raw;
    unsigned long idx;
    __u32 se, sa, i;
    __u32 gfx_maj, gfx_min, gfx_uapi;
    __u32 sdma_maj = 0u, sdma_min = 0u, sdma_uapi = 0u;
    __u32 cu_total = 0u;
    __u64 vis_vram;
    int rc;

    if (out != 0) {
        raw = (unsigned char *)out;
        for (idx = 0u; idx < sizeof(*out); idx++) {
            raw[idx] = 0u;
        }
    }
    if (in == 0 || out == 0) {
        return BC250_PHX_CAPS_ERR_NULL;
    }
    rc = bc250_umd_caps_validate_phoenix(in, &cu_total);
    if (rc != BC250_PHX_CAPS_OK) {
        return rc;
    }

    gfx_maj = (in->gfx_ip_ver_32 >> 24u) & 0xFFu;
    gfx_min = (in->gfx_ip_ver_32 >> 16u) & 0xFFu;
    gfx_uapi = bc250_phx_ip_ver32_to_uapi(in->gfx_ip_ver_32);
    if (in->sdma_ip_ver_32 != 0u) {
        sdma_maj = (in->sdma_ip_ver_32 >> 24u) & 0xFFu;
        sdma_min = (in->sdma_ip_ver_32 >> 16u) & 0xFFu;
        sdma_uapi = bc250_phx_ip_ver32_to_uapi(in->sdma_ip_ver_32);
    }

    vis_vram = (in->cpu_visible_vram_bytes != 0u) ? in->cpu_visible_vram_bytes : in->vram_bytes;

    /* Envelope */
    out->magic = BC250_UMD_PRIVATE_MAGIC;
    out->version = BC250_UMD_PRIVATE_VERSION;
    out->size = (__u32)sizeof(*out);
    out->flags = in->flags | BC250_UMD_F_APU;
    if (vis_vram == in->vram_bytes) {
        out->flags |= BC250_UMD_F_ALL_VRAM_VISIBLE;
    }

    /* Device info (Linux UAPI struct drm_amdgpu_info_device) */
    out->device.device_id = in->pci_device_id;
    out->device.chip_rev = in->chip_rev;
    out->device.external_rev = in->external_rev;
    out->device.pci_rev = in->pci_rev;
    out->device.family = BC250_PHX_FAMILY_ID;
    out->device.num_shader_engines = in->num_se;
    out->device.num_shader_arrays_per_engine = in->num_sa_per_se;
    out->device.gpu_counter_freq = in->gpu_counter_freq_khz;
    out->device.min_engine_clock = in->min_engine_clock_khz;
    out->device.max_engine_clock = in->max_engine_clock_khz;
    out->device.min_memory_clock = in->min_memory_clock_khz;
    out->device.max_memory_clock = in->max_memory_clock_khz;
    out->device.cu_active_number = cu_total;
    out->device.cu_ao_mask = 0u;
    for (se = 0u; se < 4u; se++) {
        for (sa = 0u; sa < 4u; sa++) {
            out->device.cu_bitmap[se][sa] = in->cu_bitmap[se][sa];
            out->device.cu_ao_bitmap[se][sa] = in->cu_bitmap[se][sa];
        }
    }
    out->device.enabled_rb_pipes_mask = in->enabled_rb_pipes_mask;
    out->device.num_rb_pipes = in->num_rb_pipes;
    out->device.num_hw_gfx_contexts = 8u;
    out->device.ids_flags = AMDGPU_IDS_FLAGS_FUSION;
    if (in->conformant_trunc_coord != 0u) {
        out->device.ids_flags |= AMDGPU_IDS_FLAGS_CONFORMANT_TRUNC_COORD;
    }
    out->device.virtual_address_offset = 0x200000ull;
    out->device.virtual_address_max = 0x800000000000ull;
    out->device.virtual_address_alignment = 4096u;
    out->device.pte_fragment_size = 2097152u;
    out->device.gart_page_size = 4096u;
    out->device.vram_type = (in->vram_type != 0u) ? in->vram_type : AMDGPU_VRAM_TYPE_LPDDR5;
    out->device.vram_bit_width = (in->vram_bit_width != 0u) ? in->vram_bit_width : 128u;
    out->device.wave_front_size = 32u;
    /* GFX11 physical Wave32 VGPRs per SIMD (1024 -> 512 Wave64 VGPRs, alloc granularity 8/16). */
    out->device.num_shader_visible_vgprs = 1024u;
    out->device.num_cu_per_sh = in->num_cu_per_sa;
    out->device.num_tcc_blocks = in->num_tcc_blocks;
    out->device.tcc_disabled_mask = in->tcc_disabled_mask;
    out->device.high_va_offset = 0xffff800000000000ull;
    out->device.high_va_max = 0xffffffffffbf0000ull;
    out->device.tcp_cache_size = (in->tcp_cache_size_kb != 0u) ? in->tcp_cache_size_kb : 32u;
    out->device.num_sqc_per_wgp = 1u;
    out->device.sqc_data_cache_size = 16u;
    out->device.sqc_inst_cache_size = 32u;
    out->device.gl1c_cache_size = (in->gl1c_cache_size_kb != 0u) ? in->gl1c_cache_size_kb : 256u;
    out->device.gl2c_cache_size = in->gl2c_cache_size_kb;
    out->device.mall_size = in->mall_size_bytes;
    out->device.userq_ip_mask = 0u;

    /* Memory */
    out->memory.vram.total_heap_size = in->vram_bytes;
    out->memory.vram.usable_heap_size = in->vram_bytes;
    out->memory.vram.max_allocation = in->vram_bytes;
    out->memory.cpu_accessible_vram.total_heap_size = vis_vram;
    out->memory.cpu_accessible_vram.usable_heap_size = vis_vram;
    out->memory.cpu_accessible_vram.max_allocation = vis_vram;
    out->memory.gtt.total_heap_size = in->gtt_bytes;
    out->memory.gtt.usable_heap_size = in->gtt_bytes;
    out->memory.gtt.max_allocation = in->gtt_bytes;

    /* HW IP blocks */
    out->hw_ip_mask = (1u << AMDGPU_HW_IP_GFX) | (1u << AMDGPU_HW_IP_COMPUTE);

    out->hw_ip[AMDGPU_HW_IP_GFX].hw_ip_version_major = gfx_maj;
    out->hw_ip[AMDGPU_HW_IP_GFX].hw_ip_version_minor = gfx_min;
    out->hw_ip[AMDGPU_HW_IP_GFX].ib_start_alignment = 32u;
    out->hw_ip[AMDGPU_HW_IP_GFX].ib_size_alignment = 32u;
    out->hw_ip[AMDGPU_HW_IP_GFX].available_rings = 1u;
    out->hw_ip[AMDGPU_HW_IP_GFX].ip_discovery_version = gfx_uapi;
    out->hw_ip_instances[AMDGPU_HW_IP_GFX] = 1u;

    out->hw_ip[AMDGPU_HW_IP_COMPUTE].hw_ip_version_major = gfx_maj;
    out->hw_ip[AMDGPU_HW_IP_COMPUTE].hw_ip_version_minor = gfx_min;
    out->hw_ip[AMDGPU_HW_IP_COMPUTE].ib_start_alignment = 32u;
    out->hw_ip[AMDGPU_HW_IP_COMPUTE].ib_size_alignment = 32u;
    out->hw_ip[AMDGPU_HW_IP_COMPUTE].available_rings = ((in->submittable_node_mask & (1u << 2)) != 0u) ? 1u : 0u;
    out->hw_ip[AMDGPU_HW_IP_COMPUTE].ip_discovery_version = gfx_uapi;
    out->hw_ip_instances[AMDGPU_HW_IP_COMPUTE] = 1u;

    if (in->sdma_ip_ver_32 != 0u) {
        out->hw_ip_mask |= (1u << AMDGPU_HW_IP_DMA);
        out->hw_ip[AMDGPU_HW_IP_DMA].hw_ip_version_major = sdma_maj;
        out->hw_ip[AMDGPU_HW_IP_DMA].hw_ip_version_minor = sdma_min;
        out->hw_ip[AMDGPU_HW_IP_DMA].ib_start_alignment = 256u;
        out->hw_ip[AMDGPU_HW_IP_DMA].ib_size_alignment = 4u;
        out->hw_ip[AMDGPU_HW_IP_DMA].available_rings = 1u;
        out->hw_ip[AMDGPU_HW_IP_DMA].ip_discovery_version = sdma_uapi;
        out->hw_ip_instances[AMDGPU_HW_IP_DMA] = 1u;
    }

    /* Tiling, firmware, kernel metadata, v2 max_submitted_ibs, v3 submittable_node_mask */
    out->tiling.gb_addr_config = in->gb_addr_config;
    out->tiling.mc_arb_ramcfg = 0u;
    out->firmware = in->fw;
    out->firmware.reserved = 0u;

    out->kernel.drm_major = 3u;
    out->kernel.drm_minor = 64u;
    out->kernel.drm_patchlevel = 0u;
    out->kernel.address32_hi = 0xffff8000u;
    out->kernel.pci_domain = in->pci_domain;
    out->kernel.pci_bus = in->pci_bus;
    out->kernel.pci_dev = in->pci_dev;
    out->kernel.pci_func = in->pci_func;

    for (i = 0u; i < BC250_UMD_HW_IP_MAX; i++) {
        out->max_submitted_ibs[i] = in->max_submitted_ibs[i];
    }
    out->submittable_node_mask = in->submittable_node_mask;

    if (in->expose_vcn_ip != 0u && in->vcn_fw_version != 0u) {
        out->version = BC250_UMD_PRIVATE_VERSION_VCN;
        out->hw_ip_mask |= (1u << AMDGPU_HW_IP_VCN_ENC);
        out->hw_ip[AMDGPU_HW_IP_VCN_ENC].hw_ip_version_major = 4u;
        out->hw_ip[AMDGPU_HW_IP_VCN_ENC].hw_ip_version_minor = 0u;
        out->hw_ip[AMDGPU_HW_IP_VCN_ENC].capabilities_flags = 0u;
        out->hw_ip[AMDGPU_HW_IP_VCN_ENC].ib_start_alignment = 16u;
        out->hw_ip[AMDGPU_HW_IP_VCN_ENC].ib_size_alignment = 16u;
        out->hw_ip[AMDGPU_HW_IP_VCN_ENC].available_rings = 1u;
        out->hw_ip[AMDGPU_HW_IP_VCN_ENC].ip_discovery_version = 0x00040002u;
        out->hw_ip_instances[AMDGPU_HW_IP_VCN_ENC] = 1u;
        out->max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] =
            (in->max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] != 0u)
                ? in->max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC]
                : 16u;
        out->submittable_node_mask |= (1u << 3u);
        out->vcn_fw_version = in->vcn_fw_version;
        out->vcn_dec_version = (in->vcn_fw_version & 0x0F000000u) >> 24u;
        out->vcn_enc_version = (((in->vcn_fw_version & 0x00F00000u) >> 20u) << 16u) |
                               ((in->vcn_fw_version & 0x000FF000u) >> 12u);
        out->vcn_unified_queues = 1u;
        out->vcn_node_ordinal = 3u;
    }

    return BC250_PHX_CAPS_OK;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_UMD_CAPS_PHOENIX_H */
