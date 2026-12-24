/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Phoenix firmware manifest, RLC v2.0..v2.3 section parser, checked dynamic
 * staging sizer, and IH 6.0 IV decoder.
 *
 * Pure plain C (compiled with MSVC cl.exe /kernel /W4 /WX). Includes ONLY
 * nagi_phoenix_api.h -- never struct amdgpu_device or Linux headers.
 * Uses static char arrays (not pooled string literal pointers) so MSVC emits
 * zero unprefixed ??_C@_ COMDAT symbols into nagi_phoenix.lib.
 */
#include "nagi_phoenix_api.h"

#define PHX_PAGE_4K             4096u
#define PHX_MAX_SECTION_BYTES   0x10000000u
#define PHX_MAX_STAGING_BYTES   0x40000000u

/* Phoenix 11-file baseline firmware list (no VCN) and 12-file list (with VCN 4.0.2).
 * Flat filenames match the installed DriverStore layout (%13%\) in bc250kmd_phoenix.inf. */
static const char s_fw_psp_toc[]   = "psp_13_0_4_toc.bin";
static const char s_fw_psp_ta[]    = "psp_13_0_4_ta.bin";
static const char s_fw_gc_imu[]    = "gc_11_0_1_imu.bin";
static const char s_fw_gc_rlc[]    = "gc_11_0_1_rlc.bin";
static const char s_fw_gc_pfp[]    = "gc_11_0_1_pfp.bin";
static const char s_fw_gc_me[]     = "gc_11_0_1_me.bin";
static const char s_fw_gc_mec[]    = "gc_11_0_1_mec.bin";
static const char s_fw_gc_mes2[]   = "gc_11_0_1_mes_2.bin";
static const char s_fw_gc_mes1[]   = "gc_11_0_1_mes1.bin";
static const char s_fw_sdma[]      = "sdma_6_0_1.bin";
static const char s_fw_dmcub[]     = "dcn_3_1_4_dmcub.bin";
static const char s_fw_vcn[]       = "vcn_4_0_2.bin";

static const char *const g_phoenix_fw_no_vcn[] = {
    s_fw_psp_toc, s_fw_psp_ta, s_fw_gc_imu, s_fw_gc_rlc, s_fw_gc_pfp,
    s_fw_gc_me, s_fw_gc_mec, s_fw_gc_mes2, s_fw_gc_mes1, s_fw_sdma, s_fw_dmcub
};

static const char *const g_phoenix_fw_with_vcn[] = {
    s_fw_psp_toc, s_fw_psp_ta, s_fw_gc_imu, s_fw_gc_rlc, s_fw_gc_pfp,
    s_fw_gc_me, s_fw_gc_mec, s_fw_gc_mes2, s_fw_gc_mes1, s_fw_sdma, s_fw_dmcub, s_fw_vcn
};

static uint16_t rd16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int add_checked_section(uint32_t file_size,
                               uint32_t hdr_size,
                               uint32_t off,
                               uint32_t sz,
                               uint32_t fw_type,
                               NagiPhxFwSection *out,
                               uint32_t max_out,
                               uint32_t *cnt)
{
    if (sz == 0u) {
        return NAGI_PHX_OK;
    }
    if (off < hdr_size || off > file_size || sz > (file_size - off)) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (*cnt >= max_out) {
        return NAGI_PHX_ERR_OVERFLOW;
    }
    out[*cnt].offset = off;
    out[*cnt].size = sz;
    out[*cnt].psp_fw_type = fw_type;
    (*cnt)++;
    return NAGI_PHX_OK;
}

int nagi_phx_fw_list(bool include_vcn, const char *const **out_names, uint32_t *out_count)
{
    if (!out_names || !out_count) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (include_vcn) {
        *out_names = g_phoenix_fw_with_vcn;
        *out_count = (uint32_t)(sizeof(g_phoenix_fw_with_vcn) / sizeof(g_phoenix_fw_with_vcn[0]));
    } else {
        *out_names = g_phoenix_fw_no_vcn;
        *out_count = (uint32_t)(sizeof(g_phoenix_fw_no_vcn) / sizeof(g_phoenix_fw_no_vcn[0]));
    }
    return NAGI_PHX_OK;
}

/* Exact byte offsets verified against Linux v7.3 drivers/gpu/drm/amd/amdgpu/amdgpu_ucode.h:249-286:
 *   v2_0 (104 B): +20 rlc_g size, +24 rlc_g offset
 *   v2_1 (156 B): +116 cntl size, +120 cntl off; +132 gpm size, +136 gpm off; +148 srm size, +152 srm off
 *   v2_2 (172 B): +156 iram size, +160 iram off; +164 dram size, +168 dram off
 *   v2_3 (204 B): +172 rlcp_ver, +176 rlcp_feat, +180 rlcp_size, +184 rlcp_off,
 *                 +188 rlcv_ver, +192 rlcv_feat, +196 rlcv_size, +200 rlcv_off
 */
int nagi_phx_fw_enumerate_rlc(const uint8_t *file_data,
                              uint32_t file_size,
                              NagiPhxFwSection *out_secs,
                              uint32_t max_secs,
                              uint32_t *out_count)
{
    uint32_t hdr_size;
    uint32_t min_hdr;
    uint16_t maj;
    uint16_t min;
    uint32_t cnt = 0u;
    int rc;

    if (!file_data || !out_secs || !out_count || file_size < 104u) {
        return NAGI_PHX_ERR_INVALID;
    }
    hdr_size = rd32_le(file_data + 4u);
    maj = rd16_le(file_data + 8u);
    min = rd16_le(file_data + 10u);
    if (maj != 2u || min > 3u) {
        return NAGI_PHX_ERR_NOTSUPP;
    }
    min_hdr = (min == 0u) ? 104u : (min == 1u) ? 156u : (min == 2u) ? 172u : 204u;
    if (hdr_size < min_hdr || hdr_size > file_size) {
        return NAGI_PHX_ERR_INVALID;
    }

    rc = add_checked_section(file_size, hdr_size, rd32_le(file_data + 24u), rd32_le(file_data + 20u),
                             8u, out_secs, max_secs, &cnt);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (min >= 1u) {
        rc = add_checked_section(file_size, hdr_size, rd32_le(file_data + 120u), rd32_le(file_data + 116u),
                                 22u, out_secs, max_secs, &cnt);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
        rc = add_checked_section(file_size, hdr_size, rd32_le(file_data + 136u), rd32_le(file_data + 132u),
                                 20u, out_secs, max_secs, &cnt);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
        rc = add_checked_section(file_size, hdr_size, rd32_le(file_data + 152u), rd32_le(file_data + 148u),
                                 21u, out_secs, max_secs, &cnt);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
    }
    if (min >= 2u) {
        rc = add_checked_section(file_size, hdr_size, rd32_le(file_data + 160u), rd32_le(file_data + 156u),
                                 26u, out_secs, max_secs, &cnt);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
        rc = add_checked_section(file_size, hdr_size, rd32_le(file_data + 168u), rd32_le(file_data + 164u),
                                 48u, out_secs, max_secs, &cnt);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
    }
    if (min >= 3u) {
        rc = add_checked_section(file_size, hdr_size, rd32_le(file_data + 184u), rd32_le(file_data + 180u),
                                 25u, out_secs, max_secs, &cnt);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
        rc = add_checked_section(file_size, hdr_size, rd32_le(file_data + 200u), rd32_le(file_data + 196u),
                                 7u, out_secs, max_secs, &cnt);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
    }
    if (cnt == 0u) {
        return NAGI_PHX_ERR_INVALID;
    }
    *out_count = cnt;
    return NAGI_PHX_OK;
}

int nagi_phx_fw_plan_staging(const NagiPhxFwSection *secs,
                             uint32_t sec_count,
                             NagiPhxStagingPlan *out_plan)
{
    uint32_t used = 0u;
    uint32_t i;

    if (!secs || !out_plan || sec_count == 0u || sec_count >= NAGI_PHX_MAX_PSP_CMDS) {
        return NAGI_PHX_ERR_INVALID;
    }
    for (i = 0u; i < sec_count; i++) {
        uint32_t aligned;
        if (secs[i].size == 0u || secs[i].size > PHX_MAX_SECTION_BYTES) {
            return NAGI_PHX_ERR_OVERFLOW;
        }
        aligned = (secs[i].size + PHX_PAGE_4K - 1u) & ~(PHX_PAGE_4K - 1u);
        if (aligned > (PHX_MAX_STAGING_BYTES - used)) {
            return NAGI_PHX_ERR_OVERFLOW;
        }
        used += aligned;
    }
    out_plan->section_count = sec_count;
    out_plan->total_aligned_bytes = used;
    out_plan->escape_snapshot_count = ((sec_count + 1u) < NAGI_PHX_ESCAPE_PSP_CMDS)
                                          ? (sec_count + 1u)
                                          : NAGI_PHX_ESCAPE_PSP_CMDS;
    out_plan->mode = (used <= NAGI_PHX_PSP_FIXED_STAGING)
                         ? NAGI_PHX_STAGING_FIXED_2M
                         : NAGI_PHX_STAGING_DYNAMIC_POOL;
    return NAGI_PHX_OK;
}

/* IH 6.0 32-byte IV packet decoder (exact bit fields from amdgpu_ih.c:280-296). */
int nagi_phx_irq_decode_iv(const uint32_t raw_iv[8],
                           uint32_t *out_client_id,
                           uint32_t *out_src_id,
                           uint32_t *out_ring_id,
                           uint32_t *out_vmid,
                           uint64_t *out_timestamp)
{
    if (!raw_iv || !out_client_id || !out_src_id || !out_ring_id || !out_vmid || !out_timestamp) {
        return NAGI_PHX_ERR_INVALID;
    }
    *out_client_id = raw_iv[0] & 0xFFu;
    *out_src_id    = (raw_iv[0] >> 8) & 0xFFu;
    *out_ring_id   = (raw_iv[0] >> 16) & 0xFFu;
    *out_vmid      = (raw_iv[0] >> 24) & 0x0Fu;
    *out_timestamp = (uint64_t)raw_iv[1] | (((uint64_t)(raw_iv[2] & 0xFFFFu)) << 32);
    return NAGI_PHX_OK;
}
