/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Phoenix DCN 3.1.4 DMUB display service wrapper (M6b Pillar 1).
 *
 * Wraps the 5 unmodified MIT Linux v7.3 dmub/ translation units behind the
 * plain-C nagi_phx_dcn314_api.h boundary with ZERO file-scope mutable globals,
 * ZERO cross-adapter state, and STRICT integer-only codegen (sse_fp=0, ymm=0,
 * zmm=0, x87=0).
 *
 * Cross-DCN non-314 symbols referenced by unmodified dmub_srv.c are resolved
 * here as read-only const tables and fail-closed trap functions so
 * nagi_phoenix.lib links cleanly into bc250kmd.sys with zero unresolved
 * externals.
 */
#include "nagi_phx_dcn314_api.h"
#include "nagi_phx_internal.h"
#include "dcn/dcn_3_1_4_offset.h"
#include "dcn/dcn_3_1_4_sh_mask.h"

/* Compile-time verification of public header masks and VBIOS command layouts against Linux v7.3. */
_Static_assert(sizeof(struct dmcub_firmware_header_v1_0) <= 256u,
               "dmcub_firmware_header_v1_0 must fit inside 256-byte amdgpu_firmware_header");
_Static_assert((uint32_t)DMCUB_CNTL__DMCUB_ENABLE_MASK == NAGI_PHX_DMCUB_CNTL_ENABLE_MASK,
               "DMCUB_CNTL__DMCUB_ENABLE_MASK mismatch");
_Static_assert((uint32_t)DMCUB_CNTL2__DMCUB_SOFT_RESET_MASK == NAGI_PHX_DMCUB_CNTL2_SOFT_RESET_MASK,
               "DMCUB_CNTL2__DMCUB_SOFT_RESET_MASK mismatch");
_Static_assert((uint32_t)DMUB_FW_BOOT_STATUS_BIT_DAL_FIRMWARE == NAGI_PHX_DMCUB_SCRATCH0_DAL_FW_MASK,
               "DMUB_FW_BOOT_STATUS_BIT_DAL_FIRMWARE mismatch");
_Static_assert((uint32_t)DMUB_FW_BOOT_STATUS_BIT_MAILBOX_READY == NAGI_PHX_DMCUB_SCRATCH0_MAILBOX_MASK,
               "DMUB_FW_BOOT_STATUS_BIT_MAILBOX_READY mismatch");
_Static_assert(sizeof(union dmub_rb_cmd) == NAGI_PHX_DMUB_RB_CMD_SIZE,
               "dmub_rb_cmd must be 64 bytes");
_Static_assert(sizeof(struct dmub_cmd_header) == 4u,
               "dmub_cmd_header must be 4 bytes");
_Static_assert((uint32_t)DMUB_RB_SIZE == NAGI_PHX_DMUB_RB_DEFAULT_SIZE,
               "DMUB_RB_SIZE mismatch");
_Static_assert((uint32_t)DMUB_CMD__CLK_MGR == NAGI_PHX_DMUB_CMD_CLK_MGR,
               "DMUB_CMD__CLK_MGR mismatch");
_Static_assert((uint32_t)DMUB_CMD__CLK_MGR_NOTIFY_CLOCKS == NAGI_PHX_DMUB_CLK_MGR_NOTIFY_CLOCKS,
               "DMUB_CMD__CLK_MGR_NOTIFY_CLOCKS mismatch");
_Static_assert(sizeof(struct dmub_rb_cmd_clk_mgr_notify_clocks) <= NAGI_PHX_DMUB_RB_CMD_SIZE,
               "dmub_rb_cmd_clk_mgr_notify_clocks must fit in 64 bytes");
_Static_assert((uint32_t)DMUB_CMD__VBIOS == NAGI_PHX_DMUB_CMD_VBIOS,
               "DMUB_CMD__VBIOS mismatch");
_Static_assert((uint32_t)DMUB_CMD__VBIOS_DIGX_ENCODER_CONTROL == NAGI_PHX_DMUB_VBIOS_DIGX_ENCODER_CONTROL,
               "DMUB_CMD__VBIOS_DIGX_ENCODER_CONTROL mismatch");
_Static_assert((uint32_t)DMUB_CMD__VBIOS_DIG1_TRANSMITTER_CONTROL == NAGI_PHX_DMUB_VBIOS_DIG1_TRANSMITTER_CONTROL,
               "DMUB_CMD__VBIOS_DIG1_TRANSMITTER_CONTROL mismatch");
_Static_assert((uint32_t)DMUB_CMD__VBIOS_SET_PIXEL_CLOCK == NAGI_PHX_DMUB_VBIOS_SET_PIXEL_CLOCK,
               "DMUB_CMD__VBIOS_SET_PIXEL_CLOCK mismatch");
_Static_assert((uint32_t)DMUB_CMD__VBIOS_TRANSMITTER_QUERY_DP_ALT == NAGI_PHX_DMUB_VBIOS_TRANSMITTER_QUERY_DP_ALT,
               "DMUB_CMD__VBIOS_TRANSMITTER_QUERY_DP_ALT mismatch");
_Static_assert(regDMCUB_INBOX1_BASE_ADDRESS_BASE_IDX == 2u &&
               regDMCUB_INBOX1_SIZE_BASE_IDX == 2u &&
               regDMCUB_INBOX1_WPTR_BASE_IDX == 2u &&
               regDMCUB_INBOX1_RPTR_BASE_IDX == 2u &&
               regDMCUB_REGION3_CW4_BASE_ADDRESS_BASE_IDX == 2u &&
               regDMCUB_REGION3_CW4_TOP_ADDRESS_BASE_IDX == 2u,
               "DMCUB Inbox1/CW4 registers must use DMU BASE_IDX 2");

#define PHX_DMUB_HDR_CONTAINER_BYTES 256u
#define PHX_DMUB_FB_ALIGNMENT_BYTES  (1024u * 1024u)
#define PHX_DMUB_MIN_INST_BYTES      (512u + (uint32_t)sizeof(union dmub_fw_meta))
#define PHX_DMUB_MAX_SECTION_BYTES   (64u * 1024u * 1024u)
#define PHX_DMUB_DEFAULT_STEP_US     10u
/* Match Linux dc_dmub_srv_wait_idle 100 ms default (capped at 500 ms so a
 * wedged DMCUB cannot hang a Windows WDDM DDI call indefinitely). */
#define PHX_DMUB_DEFAULT_TIMEOUT_US  100000u
#define PHX_DMUB_MAX_TIMEOUT_US      500000u
#define PHX_DMUB_DCN314_SEG2_BASE    0x000034C0u

/* Exact DCN 3.1.4 DMU seg2 allow-list (dword offsets relative to seg2 base).
 * RW: REGION5, CW3..CW6, INBOX1/OUTBOX0/OUTBOX1, SCRATCH0/7/14/15,
 *     DMCUB_CNTL, GPINT_DATAIN1, DMCUB_CNTL2, MMHUBBUB_SOFT_RESET (bit 8 only).
 * RO: CC_DC_PIPE_DIS, SCRATCH1, GPINT_DATAOUT, DMCUB_SEC_CNTL, CW0..CW2. */
bool nagi_phx_dmub_seg2_reg_allowed(uint32_t dmu_seg2_rel_dw, bool is_write)
{
    switch (dmu_seg2_rel_dw) {
    case regDMCUB_REGION5_OFFSET:
    case regDMCUB_REGION5_OFFSET_HIGH:
    case regDMCUB_REGION5_TOP_ADDRESS:
    case regDMCUB_REGION3_CW3_BASE_ADDRESS:
    case regDMCUB_REGION3_CW4_BASE_ADDRESS:
    case regDMCUB_REGION3_CW5_BASE_ADDRESS:
    case regDMCUB_REGION3_CW6_BASE_ADDRESS:
    case regDMCUB_REGION3_CW3_TOP_ADDRESS:
    case regDMCUB_REGION3_CW4_TOP_ADDRESS:
    case regDMCUB_REGION3_CW5_TOP_ADDRESS:
    case regDMCUB_REGION3_CW6_TOP_ADDRESS:
    case regDMCUB_REGION3_CW3_OFFSET:
    case regDMCUB_REGION3_CW3_OFFSET_HIGH:
    case regDMCUB_REGION3_CW4_OFFSET:
    case regDMCUB_REGION3_CW4_OFFSET_HIGH:
    case regDMCUB_REGION3_CW5_OFFSET:
    case regDMCUB_REGION3_CW5_OFFSET_HIGH:
    case regDMCUB_REGION3_CW6_OFFSET:
    case regDMCUB_REGION3_CW6_OFFSET_HIGH:
    case regDMCUB_INBOX1_BASE_ADDRESS:
    case regDMCUB_INBOX1_SIZE:
    case regDMCUB_INBOX1_WPTR:
    case regDMCUB_INBOX1_RPTR:
    case regDMCUB_OUTBOX0_BASE_ADDRESS:
    case regDMCUB_OUTBOX0_SIZE:
    case regDMCUB_OUTBOX0_WPTR:
    case regDMCUB_OUTBOX0_RPTR:
    case regDMCUB_OUTBOX1_BASE_ADDRESS:
    case regDMCUB_OUTBOX1_SIZE:
    case regDMCUB_OUTBOX1_WPTR:
    case regDMCUB_OUTBOX1_RPTR:
    case regDMCUB_SCRATCH0:
    case regDMCUB_SCRATCH7:
    case regDMCUB_SCRATCH14:
    case regDMCUB_SCRATCH15:
    case regDMCUB_CNTL:
    case regDMCUB_GPINT_DATAIN1:
    case regDMCUB_CNTL2:
    case regMMHUBBUB_SOFT_RESET:
        return true;
    case regCC_DC_PIPE_DIS:
    case regDMCUB_SCRATCH1:
    case regDMCUB_GPINT_DATAOUT:
    case regDMCUB_SEC_CNTL:
    case regDMCUB_REGION3_CW0_BASE_ADDRESS:
    case regDMCUB_REGION3_CW1_BASE_ADDRESS:
    case regDMCUB_REGION3_CW2_BASE_ADDRESS:
    case regDMCUB_REGION3_CW0_TOP_ADDRESS:
    case regDMCUB_REGION3_CW1_TOP_ADDRESS:
    case regDMCUB_REGION3_CW2_TOP_ADDRESS:
    case regDMCUB_REGION3_CW0_OFFSET:
    case regDMCUB_REGION3_CW0_OFFSET_HIGH:
    case regDMCUB_REGION3_CW1_OFFSET:
    case regDMCUB_REGION3_CW1_OFFSET_HIGH:
    case regDMCUB_REGION3_CW2_OFFSET:
    case regDMCUB_REGION3_CW2_OFFSET_HIGH:
        return !is_write;
    default:
        return false;
    }
}

static bool phx_dmub_translate_seg2_addr(const NagiPhxAdapter *a,
                                         uint32_t address,
                                         bool is_write,
                                         uint32_t *out_bar5_dw,
                                         uint32_t *out_rel_dw)
{
    const NagiPhxIpRow *dmu_row;
    uint32_t rel_dw;
    uint32_t seg2_base;

    if (!a || !out_bar5_dw || !out_rel_dw || address < PHX_DMUB_DCN314_SEG2_BASE) {
        return false;
    }
    rel_dw = address - PHX_DMUB_DCN314_SEG2_BASE;
    if (!nagi_phx_dmub_seg2_reg_allowed(rel_dw, is_write)) {
        return false;
    }
    dmu_row = nagi_phx_find_ip_row(&a->inv, NAGI_PHX_HWID_DMU, 0u);
    if (!dmu_row || dmu_row->harvest != (uint8_t)NAGI_PHX_HARVEST_PRESENT ||
        dmu_row->base_count <= 2u || dmu_row->bases[2] == 0u) {
        return false;
    }
    seg2_base = dmu_row->bases[2];
    if (rel_dw > (UINT32_MAX - seg2_base)) {
        return false;
    }
    *out_bar5_dw = seg2_base + rel_dw;
    *out_rel_dw = rel_dw;
    return true;
}

static uint32_t phx_dmub_hw_reg_read(void *ctx, uint32_t address)
{
    NagiPhxAdapter *a = (NagiPhxAdapter *)ctx;
    uint32_t bar5_dw = 0u;
    uint32_t rel_dw = 0u;

    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return 0xFFFFFFFFu;
    }
    if (!phx_dmub_translate_seg2_addr(a, address, false, &bar5_dw, &rel_dw)) {
        (void)nagi_phx_record_trap(a, "phx_dmub_hw_reg_read", NAGI_PHX_ERR_ALLOWLIST);
        return 0xFFFFFFFFu;
    }
    return amdgpu_device_rreg(&a->adev, bar5_dw, 0u);
}

static void phx_dmub_hw_reg_write(void *ctx, uint32_t address, uint32_t value)
{
    NagiPhxAdapter *a = (NagiPhxAdapter *)ctx;
    uint32_t bar5_dw = 0u;
    uint32_t rel_dw = 0u;

    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return;
    }
    if (!phx_dmub_translate_seg2_addr(a, address, true, &bar5_dw, &rel_dw)) {
        (void)nagi_phx_record_trap(a, "phx_dmub_hw_reg_write", NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    if (rel_dw == regMMHUBBUB_SOFT_RESET) {
        uint32_t before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
        uint32_t cur = amdgpu_device_rreg(&a->adev, bar5_dw, 0u);
        const uint32_t dmuif_mask = (uint32_t)MMHUBBUB_SOFT_RESET__DMUIF_SOFT_RESET_MASK;
        if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
            cur == 0xFFFFFFFFu ||
            ((value ^ cur) & ~dmuif_mask) != 0u) {
            (void)nagi_phx_record_trap(a, "phx_dmub_hw_reg_write", NAGI_PHX_ERR_ALLOWLIST);
            return;
        }
        value = (cur & ~dmuif_mask) | (value & dmuif_mask);
    }
    amdgpu_device_wreg(&a->adev, bar5_dw, value, 0u);
}

static int phx_dmub_ensure_srv(NagiPhxAdapter *a)
{
    struct dmub_srv_create_params create_params;
    enum dmub_status st;

    if (a->dmub_srv_sw_init) {
        return NAGI_PHX_OK;
    }
    memset(&a->dmub_srv, 0, sizeof(a->dmub_srv));
    memset(&create_params, 0, sizeof(create_params));
    create_params.asic = DMUB_ASIC_DCN314;
    create_params.funcs.reg_read = phx_dmub_hw_reg_read;
    create_params.funcs.reg_write = phx_dmub_hw_reg_write;
    create_params.user_ctx = a;

    st = dmub_srv_create(&a->dmub_srv, &create_params);
    if (st != DMUB_STATUS_OK) {
        return NAGI_PHX_ERR_IO;
    }
    a->dmub_srv_sw_init = true;
    return NAGI_PHX_OK;
}

void nagi_phx_dmub_destroy_srv(NagiPhxAdapter *a)
{
    if (!a || !a->dmub_srv_sw_init) {
        return;
    }
    dmub_srv_destroy(&a->dmub_srv);
    memset(&a->dmub_srv, 0, sizeof(a->dmub_srv));
    a->dmub_srv_sw_init = false;
    a->dmub_hw_started = false;
}

int nagi_phx_dmub_halt_foreign(NagiPhxAdapter *adapter,
                               NagiPhxDmubHaltInfo *out_info)
{
    NagiPhxDmubHaltInfo info;
    uint32_t before_traps;
    uint64_t t_start = 0ULL;
    uint64_t t_end = 0ULL;
    bool has_hw_support = false;
    enum dmub_status st;
    int rc;

    if (out_info) {
        memset(out_info, 0, sizeof(*out_info));
    }
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_dmub_halt_foreign", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_hw_access_lost(adapter)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (!adapter->dmu_present) {
        return NAGI_PHX_ERR_NODEV;
    }

    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    memset(&info, 0, sizeof(info));
    rc = phx_dmub_ensure_srv(adapter);
    if (rc != NAGI_PHX_OK) {
        nagi_phx_scope_leave(adapter);
        return rc;
    }

    before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
    info.pre_cntl = phx_dmub_hw_reg_read(adapter, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_CNTL);
    info.pre_scratch0 = phx_dmub_hw_reg_read(adapter, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_SCRATCH0);
    info.pre_scratch14 = phx_dmub_hw_reg_read(adapter, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_SCRATCH14);
    st = dmub_srv_has_hw_support(&adapter->dmub_srv, &has_hw_support);
    if (st != DMUB_STATUS_OK ||
        __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        nagi_phx_hw_access_lost(adapter) ||
        info.pre_cntl == 0xFFFFFFFFu) {
        if (out_info) {
            *out_info = info;
        }
        nagi_phx_scope_leave(adapter);
        return nagi_phx_hw_access_lost(adapter) ? NAGI_PHX_ERR_NOT_READY : NAGI_PHX_ERR_IO;
    }
    info.hw_supported = has_hw_support ? 1u : 0u;

    if (!has_hw_support && (info.pre_cntl & (uint32_t)DMCUB_CNTL__DMCUB_ENABLE_MASK) == 0u) {
        info.post_cntl = info.pre_cntl;
        info.post_scratch0 = info.pre_scratch0;
        adapter->dmub_hw_started = false;
        if (out_info) {
            *out_info = info;
        }
        nagi_phx_scope_leave(adapter);
        return NAGI_PHX_OK;
    }

    if (adapter->ops.monotonic_ns) {
        t_start = adapter->ops.monotonic_ns(adapter->ops.ctx);
    }
    st = dmub_srv_hw_reset(&adapter->dmub_srv);
    if (adapter->ops.monotonic_ns) {
        t_end = adapter->ops.monotonic_ns(adapter->ops.ctx);
        if (t_end >= t_start) {
            info.duration_us = (t_end - t_start) / 1000ULL;
        }
    }
    adapter->dmub_hw_started = false;

    info.post_cntl = phx_dmub_hw_reg_read(adapter, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_CNTL);
    info.post_scratch0 = phx_dmub_hw_reg_read(adapter, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_SCRATCH0);
    if (out_info) {
        *out_info = info;
    }

    if (st != DMUB_STATUS_OK ||
        __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        nagi_phx_hw_access_lost(adapter) ||
        info.post_cntl == 0xFFFFFFFFu ||
        (info.post_cntl & (uint32_t)DMCUB_CNTL__DMCUB_ENABLE_MASK) != 0u) {
        nagi_phx_scope_leave(adapter);
        return nagi_phx_hw_access_lost(adapter) ? NAGI_PHX_ERR_NOT_READY : NAGI_PHX_ERR_IO;
    }

    nagi_phx_scope_leave(adapter);
    return NAGI_PHX_OK;
}

/* No-op MMIO callbacks for pure software dmub_srv_create + calc_region_info. */
static uint32_t phx_dmub_nop_read(void *ctx, uint32_t address)
{
    (void)ctx;
    (void)address;
    return 0u;
}

static void phx_dmub_nop_write(void *ctx, uint32_t address, uint32_t value)
{
    (void)ctx;
    (void)address;
    (void)value;
}

int nagi_phx_dmub_calc_window(const void *fw_blob, uint32_t fw_bytes, NagiPhxDmubWindowInfo *out_info)
{
    struct dmcub_firmware_header_v1_0 hdr;
    struct dmub_srv srv;
    struct dmub_srv_create_params create_params;
    struct dmub_srv_fw_meta_info_params meta_params;
    struct dmub_fw_meta_info meta_info;
    struct dmub_srv_region_params region_params;
    struct dmub_srv_region_info region_info;
    static const enum dmub_window_memory_type k_fb_win_types[DMUB_WINDOW_TOTAL] = { 0 };
    const uint8_t *blob_bytes;
    uint64_t required_bytes;
    uint32_t i;
    uint32_t inbox1_base;
    uint32_t inbox1_top;
    uint32_t mailbox_size;
    enum dmub_status st;
    bool has_meta = false;

    if (out_info) {
        memset(out_info, 0, sizeof(*out_info));
    }
    if (!fw_blob || !out_info || fw_bytes <= PHX_DMUB_HDR_CONTAINER_BYTES) {
        return NAGI_PHX_ERR_INVALID;
    }

    memcpy(&hdr, fw_blob, sizeof(hdr));

    /* Validate dmcub_firmware_header_v1_0 fields and payload bounds. */
    if (hdr.header.header_version_major != 1u) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (hdr.header.header_size_bytes < (uint32_t)sizeof(hdr) ||
        hdr.header.header_size_bytes > PHX_DMUB_HDR_CONTAINER_BYTES) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (hdr.header.ucode_array_offset_bytes != PHX_DMUB_HDR_CONTAINER_BYTES) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (hdr.header.size_bytes != 0u && hdr.header.size_bytes > fw_bytes) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* Prevent unsigned underflow in upstream dmub_srv_get_fw_meta_info_from_raw_fw
     * (which subtracts 256 twice from inst_const_size) and cap section sizes. */
    if (hdr.inst_const_bytes < PHX_DMUB_MIN_INST_BYTES ||
        hdr.inst_const_bytes > PHX_DMUB_MAX_SECTION_BYTES ||
        hdr.bss_data_bytes > PHX_DMUB_MAX_SECTION_BYTES) {
        return NAGI_PHX_ERR_INVALID;
    }

    required_bytes = (uint64_t)PHX_DMUB_HDR_CONTAINER_BYTES +
                     (uint64_t)hdr.inst_const_bytes +
                     (uint64_t)hdr.bss_data_bytes;
    if (required_bytes > (uint64_t)fw_bytes) {
        return NAGI_PHX_ERR_INVALID;
    }

    memset(&srv, 0, sizeof(srv));
    memset(&create_params, 0, sizeof(create_params));
    create_params.asic = DMUB_ASIC_DCN314;
    create_params.funcs.reg_read = phx_dmub_nop_read;
    create_params.funcs.reg_write = phx_dmub_nop_write;
    create_params.user_ctx = NULL;

    st = dmub_srv_create(&srv, &create_params);
    if (st != DMUB_STATUS_OK) {
        return NAGI_PHX_ERR_IO;
    }

    blob_bytes = (const uint8_t *)fw_blob;
    memset(&meta_params, 0, sizeof(meta_params));
    memset(&meta_info, 0, sizeof(meta_info));
    meta_params.fw_inst_const = blob_bytes + PHX_DMUB_HDR_CONTAINER_BYTES;
    meta_params.inst_const_size = hdr.inst_const_bytes;
    if (hdr.bss_data_bytes > 0u) {
        meta_params.fw_bss_data = blob_bytes + PHX_DMUB_HDR_CONTAINER_BYTES + hdr.inst_const_bytes;
        meta_params.bss_data_size = hdr.bss_data_bytes;
    }
    if (dmub_srv_get_fw_meta_info_from_raw_fw(&meta_params, &meta_info) == DMUB_STATUS_OK) {
        has_meta = true;
        if (meta_info.fw_region_size > PHX_DMUB_MAX_SECTION_BYTES ||
            meta_info.trace_buffer_size > PHX_DMUB_MAX_SECTION_BYTES ||
            meta_info.shared_state_size > PHX_DMUB_MAX_SECTION_BYTES) {
            dmub_srv_destroy(&srv);
            return NAGI_PHX_ERR_INVALID;
        }
    }

    memset(&region_params, 0, sizeof(region_params));
    memset(&region_info, 0, sizeof(region_info));
    region_params.inst_const_size = hdr.inst_const_bytes;
    region_params.bss_data_size = hdr.bss_data_bytes;
    region_params.vbios_size = 64u * 1024u;
    region_params.fw_info = has_meta ? &meta_info : NULL;
    region_params.window_memory_type = k_fb_win_types;

    st = dmub_srv_calc_region_info(&srv, &region_params, &region_info);
    dmub_srv_destroy(&srv);

    if (st != DMUB_STATUS_OK ||
        region_info.num_regions == 0u ||
        region_info.num_regions > DMUB_WINDOW_TOTAL ||
        region_info.num_regions <= DMUB_WINDOW_4_MAILBOX ||
        region_info.fb_size == 0u) {
        return NAGI_PHX_ERR_IO;
    }

    /* Verify monotonic, non-wrapping regions bounded by fb_size. */
    for (i = 0u; i < (uint32_t)region_info.num_regions; i++) {
        if (region_info.regions[i].top < region_info.regions[i].base) {
            return NAGI_PHX_ERR_IO;
        }
        if (i > 0u && region_info.regions[i].base < region_info.regions[i - 1u].top) {
            return NAGI_PHX_ERR_IO;
        }
    }
    if (region_info.fb_size < region_info.regions[region_info.num_regions - 1u].top) {
        return NAGI_PHX_ERR_IO;
    }

    inbox1_base = region_info.regions[DMUB_WINDOW_4_MAILBOX].base;
    inbox1_top = region_info.regions[DMUB_WINDOW_4_MAILBOX].top;
    mailbox_size = inbox1_top - inbox1_base;
    if (mailbox_size < DMUB_RB_SIZE ||
        inbox1_top > region_info.fb_size ||
        inbox1_base > (region_info.fb_size - DMUB_RB_SIZE)) {
        return NAGI_PHX_ERR_IO;
    }

    out_info->fb_size = region_info.fb_size;
    out_info->fb_alignment = PHX_DMUB_FB_ALIGNMENT_BYTES;
    out_info->region_count = (uint32_t)region_info.num_regions;
    out_info->inst_const_size = hdr.inst_const_bytes;
    out_info->bss_data_size = hdr.bss_data_bytes;
    out_info->inbox1_offset = inbox1_base;
    out_info->inbox1_size = DMUB_RB_SIZE;
    return NAGI_PHX_OK;
}

NagiPhxDmubState nagi_phx_dmub_classify_hw_state(uint32_t dmub_cntl, uint32_t dmub_scratch0)
{
    union dmub_fw_boot_status boot_status;

    /* Fail closed on all-ones bus fault reads or DMCUB disabled. */
    if (dmub_cntl == 0xFFFFFFFFu || dmub_scratch0 == 0xFFFFFFFFu) {
        return NAGI_PHX_DMUB_UNINIT;
    }
    if ((dmub_cntl & (uint32_t)DMCUB_CNTL__DMCUB_ENABLE_MASK) == 0u) {
        return NAGI_PHX_DMUB_UNINIT;
    }

    boot_status.all = dmub_scratch0;
    if (!boot_status.bits.dal_fw) {
        return NAGI_PHX_DMUB_RESET_DONE;
    }
    if (!boot_status.bits.mailbox_rdy) {
        return NAGI_PHX_DMUB_HW_INIT_DONE;
    }
    return NAGI_PHX_DMUB_FW_AND_MAILBOX_READY;
}

/* ============================================================================
 * DMUB Inbox1 (CW4 = 0x64000000) ring transport and VBIOS command builders.
 *
 * Strictly enforces:
 *   1. Validated CW4 base, power-of-two 64-byte-aligned ring geometry.
 *   2. Explicit VRAM read-back flush (ring_read64) BEFORE writing INBOX1_WPTR.
 *   3. Bounded RPTR catch-up polling with clean timeout and I/O propagation.
 *   4. Zero file-scope mutable globals and integer-only code generation.
 * ============================================================================ */

static int phx_dmub_valid_io(const NagiPhxDmubInboxIo *io)
{
    return (io != NULL &&
            io->reg_read32 != NULL &&
            io->reg_write32 != NULL &&
            io->ring_write64 != NULL &&
            io->ring_read64 != NULL) ? 1 : 0;
}

static int phx_dmub_valid_ring_geometry(uint32_t dmcub_inbox1_base,
                                        uint32_t cw4_base_29,
                                        uint32_t size_bytes)
{
    uint32_t inbox1_29;

    if ((dmcub_inbox1_base & ~NAGI_PHX_DMUB_CW4_ADDR_MASK) !=
        (NAGI_PHX_DMUB_CW4_BASE & ~NAGI_PHX_DMUB_CW4_ADDR_MASK)) {
        return 0;
    }
    inbox1_29 = dmcub_inbox1_base & NAGI_PHX_DMUB_CW4_ADDR_MASK;
    if (inbox1_29 < cw4_base_29) {
        return 0;
    }
    if ((dmcub_inbox1_base & (NAGI_PHX_DMUB_RB_CMD_SIZE - 1u)) != 0u) {
        return 0;
    }
    if (size_bytes < NAGI_PHX_DMUB_RB_MIN_SIZE || size_bytes > NAGI_PHX_DMUB_RB_MAX_SIZE) {
        return 0;
    }
    if ((size_bytes & (NAGI_PHX_DMUB_RB_CMD_SIZE - 1u)) != 0u) {
        return 0;
    }
    if ((size_bytes & (size_bytes - 1u)) != 0u) {
        return 0;
    }
    return 1;
}

static int phx_dmub_valid_ptr(uint32_t ptr, uint32_t size_bytes)
{
    return (ptr < size_bytes && (ptr & (NAGI_PHX_DMUB_RB_CMD_SIZE - 1u)) == 0u) ? 1 : 0;
}

int nagi_phx_dmub_inbox1_attach(NagiPhxDmubInbox1 *ring,
                                const NagiPhxDmubInboxIo *io,
                                uint32_t poll_step_us,
                                uint32_t poll_timeout_us)
{
    uint32_t cntl = 0u;
    uint32_t scratch0 = 0u;
    uint32_t cw4_base = 0u;
    uint32_t cw4_base_29 = 0u;
    uint32_t cw4_top_reg = 0u;
    uint32_t cw4_top_addr = 0u;
    uint32_t inbox1_base = 0u;
    uint32_t inbox1_size = 0u;
    uint32_t rptr = 0u;
    uint32_t wptr = 0u;
    uint32_t step_us;
    uint32_t timeout_us;
    int rc;

    if (ring != NULL) {
        memset(ring, 0, sizeof(*ring));
    }
    if (ring == NULL || !phx_dmub_valid_io(io)) {
        return NAGI_PHX_ERR_INVALID;
    }

    rc = io->reg_read32(io->ctx, regDMCUB_CNTL, &cntl);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = io->reg_read32(io->ctx, regDMCUB_SCRATCH0, &scratch0);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_dmub_classify_hw_state(cntl, scratch0) != NAGI_PHX_DMUB_FW_AND_MAILBOX_READY) {
        return NAGI_PHX_ERR_NOT_READY;
    }

    rc = io->reg_read32(io->ctx, regDMCUB_REGION3_CW4_BASE_ADDRESS, &cw4_base);
    if (rc == NAGI_PHX_OK) {
        rc = io->reg_read32(io->ctx, regDMCUB_REGION3_CW4_TOP_ADDRESS, &cw4_top_reg);
    }
    if (rc == NAGI_PHX_OK) {
        rc = io->reg_read32(io->ctx, regDMCUB_INBOX1_BASE_ADDRESS, &inbox1_base);
    }
    if (rc == NAGI_PHX_OK) {
        rc = io->reg_read32(io->ctx, regDMCUB_INBOX1_SIZE, &inbox1_size);
    }
    if (rc == NAGI_PHX_OK) {
        rc = io->reg_read32(io->ctx, regDMCUB_INBOX1_RPTR, &rptr);
    }
    if (rc == NAGI_PHX_OK) {
        rc = io->reg_read32(io->ctx, regDMCUB_INBOX1_WPTR, &wptr);
    }
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    if ((cw4_top_reg & (uint32_t)DMCUB_REGION3_CW4_TOP_ADDRESS__DMCUB_REGION3_CW4_ENABLE_MASK) == 0u) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    /* DMCUB_REGION3_CW4_BASE_ADDRESS is 29 bits wide (0x1FFFFFFF), so silicon
     * drops bits 31:29 and reads 0x04000000 while INBOX1_BASE reads 0x64000000. */
    cw4_base_29 = cw4_base &
                  (uint32_t)DMCUB_REGION3_CW4_BASE_ADDRESS__DMCUB_REGION3_CW4_BASE_ADDRESS_MASK;
    if (cw4_base_29 !=
        (NAGI_PHX_DMUB_CW4_BASE &
         (uint32_t)DMCUB_REGION3_CW4_BASE_ADDRESS__DMCUB_REGION3_CW4_BASE_ADDRESS_MASK)) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (!phx_dmub_valid_ring_geometry(inbox1_base, cw4_base_29, inbox1_size)) {
        return NAGI_PHX_ERR_INVALID;
    }

    /* DMCUB_REGION3_CW4_TOP_ADDRESS holds the 29-bit top address (mask 0x1FFFFFFF);
     * verify Inbox1 fits inside the CW4 [cw4_base_29, cw4_top_addr] window. */
    cw4_top_addr = cw4_top_reg &
                   (uint32_t)DMCUB_REGION3_CW4_TOP_ADDRESS__DMCUB_REGION3_CW4_TOP_ADDRESS_MASK;
    {
        uint32_t inbox1_29 = inbox1_base & NAGI_PHX_DMUB_CW4_ADDR_MASK;
        if (cw4_top_addr < inbox1_29 || (cw4_top_addr - inbox1_29) < inbox1_size) {
            return NAGI_PHX_ERR_INVALID;
        }
    }
    if (!phx_dmub_valid_ptr(rptr, inbox1_size) || !phx_dmub_valid_ptr(wptr, inbox1_size)) {
        return NAGI_PHX_ERR_IO;
    }

    step_us = (poll_step_us != 0u) ? poll_step_us : PHX_DMUB_DEFAULT_STEP_US;
    timeout_us = (poll_timeout_us != 0u) ? poll_timeout_us : PHX_DMUB_DEFAULT_TIMEOUT_US;
    if (timeout_us > PHX_DMUB_MAX_TIMEOUT_US) {
        timeout_us = PHX_DMUB_MAX_TIMEOUT_US;
    }
    if (step_us > timeout_us) {
        step_us = timeout_us;
    }

    ring->dmcub_inbox1_base = inbox1_base;
    ring->cw4_base_29 = cw4_base_29;
    ring->size_bytes = inbox1_size;
    ring->poll_step_us = step_us;
    ring->poll_timeout_us = timeout_us;
    ring->last_rptr = rptr;
    ring->last_wptr = wptr;
    ring->initialized = 1u;
    return NAGI_PHX_OK;
}

uint64_t nagi_phx_dmub_inbox1_mc_addr(uint64_t cw4_mc,
                                      const NagiPhxDmubInbox1 *ring)
{
    uint32_t inbox1_29;
    uint64_t delta;

    if (ring == NULL || ring->initialized == 0u) {
        return 0ULL;
    }
    inbox1_29 = ring->dmcub_inbox1_base & NAGI_PHX_DMUB_CW4_ADDR_MASK;
    if (inbox1_29 < ring->cw4_base_29) {
        return 0ULL;
    }
    delta = (uint64_t)(inbox1_29 - ring->cw4_base_29);
    if (cw4_mc > ((~(uint64_t)0ULL) - delta)) {
        return 0ULL;
    }
    return cw4_mc + delta;
}

int nagi_phx_dmub_inbox1_submit(NagiPhxDmubInbox1 *ring,
                                const NagiPhxDmubInboxIo *io,
                                const uint8_t cmd_bytes[NAGI_PHX_DMUB_RB_CMD_SIZE],
                                int wait_with_reply,
                                uint8_t out_reply_bytes[NAGI_PHX_DMUB_RB_CMD_SIZE])
{
    uint8_t flush_buf[NAGI_PHX_DMUB_RB_CMD_SIZE];
    uint32_t rptr = 0u;
    uint32_t wptr = 0u;
    uint32_t next_wptr;
    uint32_t step_us;
    uint32_t timeout_us;
    uint32_t max_iters;
    uint32_t iter;
    int rc;

    if (out_reply_bytes != NULL) {
        memset(out_reply_bytes, 0, NAGI_PHX_DMUB_RB_CMD_SIZE);
    }
    if (ring == NULL || cmd_bytes == NULL || !phx_dmub_valid_io(io)) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (wait_with_reply != 0 && out_reply_bytes == NULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (ring->initialized == 0u ||
        !phx_dmub_valid_ring_geometry(ring->dmcub_inbox1_base, ring->cw4_base_29, ring->size_bytes)) {
        return NAGI_PHX_ERR_NOT_READY;
    }

    rc = io->reg_read32(io->ctx, regDMCUB_INBOX1_RPTR, &rptr);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = io->reg_read32(io->ctx, regDMCUB_INBOX1_WPTR, &wptr);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (!phx_dmub_valid_ptr(rptr, ring->size_bytes) ||
        !phx_dmub_valid_ptr(wptr, ring->size_bytes)) {
        return NAGI_PHX_ERR_IO;
    }

    next_wptr = (wptr + NAGI_PHX_DMUB_RB_CMD_SIZE) & (ring->size_bytes - 1u);
    if (next_wptr == rptr) {
        return NAGI_PHX_ERR_NOSPC;
    }

    /* 1. Write 64-byte command into CW4 Inbox1 slot at current WPTR. */
    rc = io->ring_write64(io->ctx, wptr, cmd_bytes);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    /* 2. Mandatory VRAM write-combining read-back flush BEFORE writing WPTR
     *    so DMCUB never fetches stale or partial command bytes. */
    memset(flush_buf, 0, sizeof(flush_buf));
    rc = io->ring_read64(io->ctx, wptr, flush_buf);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    /* 3. Ring doorbell by advancing DMCUB_INBOX1_WPTR. */
    rc = io->reg_write32(io->ctx, regDMCUB_INBOX1_WPTR, next_wptr);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    ring->last_wptr = next_wptr;

    /* 4. Bounded poll waiting for DMCUB RPTR to catch up to next_wptr. */
    step_us = (ring->poll_step_us != 0u) ? ring->poll_step_us : PHX_DMUB_DEFAULT_STEP_US;
    timeout_us = (ring->poll_timeout_us != 0u) ? ring->poll_timeout_us : PHX_DMUB_DEFAULT_TIMEOUT_US;
    if (timeout_us > PHX_DMUB_MAX_TIMEOUT_US) {
        timeout_us = PHX_DMUB_MAX_TIMEOUT_US;
    }
    if (step_us > timeout_us) {
        step_us = timeout_us;
    }
    max_iters = timeout_us / step_us;
    if (max_iters == 0u) {
        max_iters = 1u;
    }

    for (iter = 0u; iter <= max_iters; iter++) {
        rc = io->reg_read32(io->ctx, regDMCUB_INBOX1_RPTR, &rptr);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
        if (!phx_dmub_valid_ptr(rptr, ring->size_bytes)) {
            return NAGI_PHX_ERR_IO;
        }
        ring->last_rptr = rptr;
        if (rptr == next_wptr) {
            if (wait_with_reply != 0) {
                /* Matches dmub_rb_get_return_data(): completed slot sits at
                 * (rptr - 64) wrapped by capacity, which equals our submitted wptr. */
                rc = io->ring_read64(io->ctx, wptr, out_reply_bytes);
                if (rc != NAGI_PHX_OK) {
                    memset(out_reply_bytes, 0, NAGI_PHX_DMUB_RB_CMD_SIZE);
                    return rc;
                }
            }
            return NAGI_PHX_OK;
        }
        if (iter < max_iters && io->stall_us != NULL) {
            io->stall_us(io->ctx, step_us);
        }
    }

    return NAGI_PHX_ERR_TIMEOUT;
}

int nagi_phx_dmub_encode_digx_encoder(const NagiPhxDmubDigxEncoderCmd *in,
                                      uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE])
{
    union dmub_rb_cmd cmd;

    if (out_cmd != NULL) {
        memset(out_cmd, 0, NAGI_PHX_DMUB_RB_CMD_SIZE);
    }
    if (in == NULL || out_cmd == NULL) {
        return NAGI_PHX_ERR_INVALID;
    }

    memset(&cmd, 0, sizeof(cmd));
    cmd.digx_encoder_control.header.type = DMUB_CMD__VBIOS;
    cmd.digx_encoder_control.header.sub_type = DMUB_CMD__VBIOS_DIGX_ENCODER_CONTROL;
    cmd.digx_encoder_control.header.payload_bytes =
        (unsigned int)(sizeof(cmd.digx_encoder_control) -
                       sizeof(cmd.digx_encoder_control.header));
    cmd.digx_encoder_control.encoder_control.dig.stream_param.digid = in->dig_id;
    cmd.digx_encoder_control.encoder_control.dig.stream_param.action = in->action;
    cmd.digx_encoder_control.encoder_control.dig.stream_param.digmode = in->dig_mode;
    cmd.digx_encoder_control.encoder_control.dig.stream_param.lanenum = in->lane_num;
    cmd.digx_encoder_control.encoder_control.dig.stream_param.pclk_10khz = in->pclk_10khz;
    cmd.digx_encoder_control.encoder_control.dig.stream_param.bitpercolor = in->bit_per_color;
    cmd.digx_encoder_control.encoder_control.dig.stream_param.dplinkrate_270mhz = in->dp_link_rate_270mhz;

    memcpy(out_cmd, &cmd, NAGI_PHX_DMUB_RB_CMD_SIZE);
    return NAGI_PHX_OK;
}

int nagi_phx_dmub_encode_dig1_transmitter(const NagiPhxDmubDig1TransmitterCmd *in,
                                          uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE])
{
    union dmub_rb_cmd cmd;

    if (out_cmd != NULL) {
        memset(out_cmd, 0, NAGI_PHX_DMUB_RB_CMD_SIZE);
    }
    if (in == NULL || out_cmd == NULL) {
        return NAGI_PHX_ERR_INVALID;
    }

    memset(&cmd, 0, sizeof(cmd));
    cmd.dig1_transmitter_control.header.type = DMUB_CMD__VBIOS;
    cmd.dig1_transmitter_control.header.sub_type = DMUB_CMD__VBIOS_DIG1_TRANSMITTER_CONTROL;
    cmd.dig1_transmitter_control.header.payload_bytes =
        (unsigned int)(sizeof(cmd.dig1_transmitter_control) -
                       sizeof(cmd.dig1_transmitter_control.header));
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.phyid = in->phy_id;
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.action = in->action;
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.mode_laneset.digmode = in->mode_or_laneset;
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.lanenum = in->lane_num;
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.symclk_units.symclk_10khz = in->symclk_10khz;
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.hpdsel = in->hpd_sel;
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.digfe_sel = in->digfe_sel;
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.connobj_id = in->connobj_id;
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.HPO_instance = in->hpo_instance;
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.TxFFELaneSel = in->txffe_lane_sel;
    cmd.dig1_transmitter_control.transmitter_control.dig_v1_7.skip_phy_ssc_reduction = in->skip_phy_ssc_reduction;

    memcpy(out_cmd, &cmd, NAGI_PHX_DMUB_RB_CMD_SIZE);
    return NAGI_PHX_OK;
}

int nagi_phx_dmub_encode_set_pixel_clock(const NagiPhxDmubSetPixelClockCmd *in,
                                         uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE])
{
    union dmub_rb_cmd cmd;

    if (out_cmd != NULL) {
        memset(out_cmd, 0, NAGI_PHX_DMUB_RB_CMD_SIZE);
    }
    if (in == NULL || out_cmd == NULL) {
        return NAGI_PHX_ERR_INVALID;
    }

    memset(&cmd, 0, sizeof(cmd));
    cmd.set_pixel_clock.header.type = DMUB_CMD__VBIOS;
    cmd.set_pixel_clock.header.sub_type = DMUB_CMD__VBIOS_SET_PIXEL_CLOCK;
    cmd.set_pixel_clock.header.payload_bytes =
        (unsigned int)(sizeof(cmd.set_pixel_clock) -
                       sizeof(cmd.set_pixel_clock.header));
    cmd.set_pixel_clock.pixel_clock.clk.pixclk_100hz = in->pixclk_100hz;
    cmd.set_pixel_clock.pixel_clock.clk.pll_id = in->pll_id;
    cmd.set_pixel_clock.pixel_clock.clk.encoderobjid = in->encoder_obj_id;
    cmd.set_pixel_clock.pixel_clock.clk.encoder_mode = in->encoder_mode;
    cmd.set_pixel_clock.pixel_clock.clk.miscinfo = in->misc_info;
    cmd.set_pixel_clock.pixel_clock.clk.crtc_id = in->crtc_id;
    cmd.set_pixel_clock.pixel_clock.clk.deep_color_ratio = in->deep_color_ratio;

    memcpy(out_cmd, &cmd, NAGI_PHX_DMUB_RB_CMD_SIZE);
    return NAGI_PHX_OK;
}

int nagi_phx_dmub_encode_query_dp_alt(uint8_t phy_id,
                                      uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE])
{
    union dmub_rb_cmd cmd;

    if (out_cmd != NULL) {
        memset(out_cmd, 0, NAGI_PHX_DMUB_RB_CMD_SIZE);
    }
    if (out_cmd == NULL) {
        return NAGI_PHX_ERR_INVALID;
    }

    /* Requires Phoenix DMCUB firmware >= 8.x (dcn_3_1_4_dmcub.bin 0x0800xxxx). */
    memset(&cmd, 0, sizeof(cmd));
    cmd.query_dp_alt.header.type = DMUB_CMD__VBIOS;
    cmd.query_dp_alt.header.sub_type = DMUB_CMD__VBIOS_TRANSMITTER_QUERY_DP_ALT;
    cmd.query_dp_alt.header.payload_bytes = (unsigned int)sizeof(cmd.query_dp_alt.data);
    cmd.query_dp_alt.data.phy_id = phy_id;

    memcpy(out_cmd, &cmd, NAGI_PHX_DMUB_RB_CMD_SIZE);
    return NAGI_PHX_OK;
}

int nagi_phx_dmub_encode_clk_mgr_notify_clocks(const NagiPhxDmubNotifyClocksCmd *in,
                                               uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE])
{
    union dmub_rb_cmd cmd;

    if (out_cmd != NULL) {
        memset(out_cmd, 0, NAGI_PHX_DMUB_RB_CMD_SIZE);
    }
    if (in == NULL || out_cmd == NULL) {
        return NAGI_PHX_ERR_INVALID;
    }

    memset(&cmd, 0, sizeof(cmd));
    cmd.notify_clocks.header.type = DMUB_CMD__CLK_MGR;
    cmd.notify_clocks.header.sub_type = DMUB_CMD__CLK_MGR_NOTIFY_CLOCKS;
    cmd.notify_clocks.header.payload_bytes =
        (unsigned int)(sizeof(cmd.notify_clocks) -
                       sizeof(cmd.notify_clocks.header));
    cmd.notify_clocks.clocks.dispclk_khz = in->dispclk_khz;
    cmd.notify_clocks.clocks.dppclk_khz = in->dppclk_khz;
    cmd.notify_clocks.clocks.dcfclk_khz = in->dcfclk_khz;
    cmd.notify_clocks.clocks.dcfclk_deep_sleep_khz = in->dcfclk_deep_sleep_khz;

    memcpy(out_cmd, &cmd, NAGI_PHX_DMUB_RB_CMD_SIZE);
    return NAGI_PHX_OK;
}

int nagi_phx_dmub_vbios_digx_encoder_control(NagiPhxDmubInbox1 *ring,
                                             const NagiPhxDmubInboxIo *io,
                                             const NagiPhxDmubDigxEncoderCmd *in)
{
    uint8_t cmd_bytes[NAGI_PHX_DMUB_RB_CMD_SIZE];
    int rc;

    rc = nagi_phx_dmub_encode_digx_encoder(in, cmd_bytes);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    return nagi_phx_dmub_inbox1_submit(ring, io, cmd_bytes, 0, NULL);
}

int nagi_phx_dmub_vbios_dig1_transmitter_control(NagiPhxDmubInbox1 *ring,
                                                 const NagiPhxDmubInboxIo *io,
                                                 const NagiPhxDmubDig1TransmitterCmd *in)
{
    uint8_t cmd_bytes[NAGI_PHX_DMUB_RB_CMD_SIZE];
    int rc;

    rc = nagi_phx_dmub_encode_dig1_transmitter(in, cmd_bytes);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    return nagi_phx_dmub_inbox1_submit(ring, io, cmd_bytes, 0, NULL);
}

int nagi_phx_dmub_vbios_set_pixel_clock(NagiPhxDmubInbox1 *ring,
                                        const NagiPhxDmubInboxIo *io,
                                        const NagiPhxDmubSetPixelClockCmd *in)
{
    uint8_t cmd_bytes[NAGI_PHX_DMUB_RB_CMD_SIZE];
    int rc;

    rc = nagi_phx_dmub_encode_set_pixel_clock(in, cmd_bytes);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    return nagi_phx_dmub_inbox1_submit(ring, io, cmd_bytes, 0, NULL);
}

int nagi_phx_dmub_vbios_query_dp_alt(NagiPhxDmubInbox1 *ring,
                                     const NagiPhxDmubInboxIo *io,
                                     uint8_t phy_id,
                                     NagiPhxDmubQueryDpAltReply *out_reply)
{
    uint8_t cmd_bytes[NAGI_PHX_DMUB_RB_CMD_SIZE];
    uint8_t reply_bytes[NAGI_PHX_DMUB_RB_CMD_SIZE];
    union dmub_rb_cmd reply_cmd;
    int rc;

    if (out_reply != NULL) {
        memset(out_reply, 0, sizeof(*out_reply));
    }
    if (out_reply == NULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_dmub_encode_query_dp_alt(phy_id, cmd_bytes);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_dmub_inbox1_submit(ring, io, cmd_bytes, 1, reply_bytes);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    memcpy(&reply_cmd, reply_bytes, sizeof(reply_cmd));
    if (reply_cmd.query_dp_alt.header.type != DMUB_CMD__VBIOS ||
        reply_cmd.query_dp_alt.header.sub_type != DMUB_CMD__VBIOS_TRANSMITTER_QUERY_DP_ALT) {
        return NAGI_PHX_ERR_IO;
    }

    out_reply->phy_id = reply_cmd.query_dp_alt.data.phy_id;
    out_reply->is_usb = reply_cmd.query_dp_alt.data.is_usb;
    out_reply->is_dp_alt_disable = reply_cmd.query_dp_alt.data.is_dp_alt_disable;
    out_reply->is_dp4 = reply_cmd.query_dp_alt.data.is_dp4;
    return NAGI_PHX_OK;
}

int nagi_phx_dmub_clk_mgr_notify_clocks(NagiPhxDmubInbox1 *ring,
                                        const NagiPhxDmubInboxIo *io,
                                        const NagiPhxDmubNotifyClocksCmd *in)
{
    uint8_t cmd_bytes[NAGI_PHX_DMUB_RB_CMD_SIZE];
    int rc;

    rc = nagi_phx_dmub_encode_clk_mgr_notify_clocks(in, cmd_bytes);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    return nagi_phx_dmub_inbox1_submit(ring, io, cmd_bytes, 0, NULL);
}

/* ============================================================================
 * Unreachable cross-DCN non-314 DMUB stubs.
 * All data symbols are const (.rdata, zero writable globals).
 * All function symbols fail closed via __fastfail(0x4731u).
 * ============================================================================ */

static noinline void phx_disp_unreachable_trap(void)
{
    __fastfail(0x4731u);
}

#define PHX_DISP_TRAP_FN(sym) \
    intptr_t sym(void); \
    intptr_t sym(void) { phx_disp_unreachable_trap(); return -1; }

#define PHX_DISP_CONST_REGS(sym) \
    extern const uint32_t sym[256]; \
    const uint32_t sym[256] = { 0 };

/* Non-314 register tables referenced by dmub_srv.c switch branches. */
PHX_DISP_CONST_REGS(dmub_srv_dcn20_regs)
PHX_DISP_CONST_REGS(dmub_srv_dcn21_regs)
PHX_DISP_CONST_REGS(dmub_srv_dcn30_regs)
PHX_DISP_CONST_REGS(dmub_srv_dcn301_regs)
PHX_DISP_CONST_REGS(dmub_srv_dcn302_regs)
PHX_DISP_CONST_REGS(dmub_srv_dcn303_regs)
PHX_DISP_CONST_REGS(dmub_srv_dcn315_regs)
PHX_DISP_CONST_REGS(dmub_srv_dcn316_regs)
PHX_DISP_CONST_REGS(dmub_srv_dcn401_regs)
PHX_DISP_CONST_REGS(dmub_srv_dcn60_regs)

/* Non-314 DMUB reg-offset init helpers. */
PHX_DISP_TRAP_FN(dmub_srv_dcn32_regs_init)
PHX_DISP_TRAP_FN(dmub_srv_dcn35_regs_init)
PHX_DISP_TRAP_FN(dmub_srv_dcn351_regs_init)
PHX_DISP_TRAP_FN(dmub_srv_dcn36_regs_init)
PHX_DISP_TRAP_FN(dmub_srv_dcn42_regs_init)
PHX_DISP_TRAP_FN(dmub_srv_dcn42b_regs_init)

/* DCN 2.0 / 3.0 DMUB stubs. */
PHX_DISP_TRAP_FN(dmub_dcn20_backdoor_load)
PHX_DISP_TRAP_FN(dmub_dcn20_enable_dmub_boot_options)
PHX_DISP_TRAP_FN(dmub_dcn20_get_current_time)
PHX_DISP_TRAP_FN(dmub_dcn20_get_diagnostic_data)
PHX_DISP_TRAP_FN(dmub_dcn20_get_fw_boot_status)
PHX_DISP_TRAP_FN(dmub_dcn20_get_gpint_response)
PHX_DISP_TRAP_FN(dmub_dcn20_get_inbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn20_get_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn20_get_outbox0_wptr)
PHX_DISP_TRAP_FN(dmub_dcn20_get_outbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn20_is_gpint_acked)
PHX_DISP_TRAP_FN(dmub_dcn20_is_hw_init)
PHX_DISP_TRAP_FN(dmub_dcn20_is_supported)
PHX_DISP_TRAP_FN(dmub_dcn20_reset)
PHX_DISP_TRAP_FN(dmub_dcn20_reset_release)
PHX_DISP_TRAP_FN(dmub_dcn20_set_gpint)
PHX_DISP_TRAP_FN(dmub_dcn20_set_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn20_set_outbox0_rptr)
PHX_DISP_TRAP_FN(dmub_dcn20_set_outbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn20_setup_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn20_setup_out_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn20_setup_outbox0)
PHX_DISP_TRAP_FN(dmub_dcn20_setup_windows)
PHX_DISP_TRAP_FN(dmub_dcn20_skip_dmub_panel_power_sequence)
PHX_DISP_TRAP_FN(dmub_dcn30_backdoor_load)
PHX_DISP_TRAP_FN(dmub_dcn30_setup_windows)

/* DCN 3.2 DMUB stubs. */
PHX_DISP_TRAP_FN(dmub_dcn32_backdoor_load)
PHX_DISP_TRAP_FN(dmub_dcn32_backdoor_load_zfb_mode)
PHX_DISP_TRAP_FN(dmub_dcn32_clear_inbox0_ack_register)
PHX_DISP_TRAP_FN(dmub_dcn32_configure_dmub_in_system_memory)
PHX_DISP_TRAP_FN(dmub_dcn32_enable_dmub_boot_options)
PHX_DISP_TRAP_FN(dmub_dcn32_get_current_time)
PHX_DISP_TRAP_FN(dmub_dcn32_get_diagnostic_data)
PHX_DISP_TRAP_FN(dmub_dcn32_get_fw_boot_status)
PHX_DISP_TRAP_FN(dmub_dcn32_get_gpint_dataout)
PHX_DISP_TRAP_FN(dmub_dcn32_get_gpint_response)
PHX_DISP_TRAP_FN(dmub_dcn32_get_inbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn32_get_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn32_get_outbox0_wptr)
PHX_DISP_TRAP_FN(dmub_dcn32_get_outbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn32_is_gpint_acked)
PHX_DISP_TRAP_FN(dmub_dcn32_is_hw_init)
PHX_DISP_TRAP_FN(dmub_dcn32_is_supported)
PHX_DISP_TRAP_FN(dmub_dcn32_read_inbox0_ack_register)
PHX_DISP_TRAP_FN(dmub_dcn32_reset)
PHX_DISP_TRAP_FN(dmub_dcn32_reset_release)
PHX_DISP_TRAP_FN(dmub_dcn32_save_surf_addr)
PHX_DISP_TRAP_FN(dmub_dcn32_send_inbox0_cmd)
PHX_DISP_TRAP_FN(dmub_dcn32_set_gpint)
PHX_DISP_TRAP_FN(dmub_dcn32_set_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn32_set_outbox0_rptr)
PHX_DISP_TRAP_FN(dmub_dcn32_set_outbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn32_setup_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn32_setup_out_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn32_setup_outbox0)
PHX_DISP_TRAP_FN(dmub_dcn32_setup_windows)
PHX_DISP_TRAP_FN(dmub_dcn32_skip_dmub_panel_power_sequence)

/* DCN 3.5 DMUB stubs. */
PHX_DISP_TRAP_FN(dmub_dcn35_backdoor_load)
PHX_DISP_TRAP_FN(dmub_dcn35_backdoor_load_zfb_mode)
PHX_DISP_TRAP_FN(dmub_dcn35_clear_inbox0_ack_register)
PHX_DISP_TRAP_FN(dmub_dcn35_configure_dmub_in_system_memory)
PHX_DISP_TRAP_FN(dmub_dcn35_enable_dmub_boot_options)
PHX_DISP_TRAP_FN(dmub_dcn35_get_current_time)
PHX_DISP_TRAP_FN(dmub_dcn35_get_diagnostic_data)
PHX_DISP_TRAP_FN(dmub_dcn35_get_fw_boot_option)
PHX_DISP_TRAP_FN(dmub_dcn35_get_fw_boot_status)
PHX_DISP_TRAP_FN(dmub_dcn35_get_gpint_dataout)
PHX_DISP_TRAP_FN(dmub_dcn35_get_gpint_response)
PHX_DISP_TRAP_FN(dmub_dcn35_get_inbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn35_get_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn35_get_outbox0_wptr)
PHX_DISP_TRAP_FN(dmub_dcn35_get_outbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn35_get_preos_fw_info)
PHX_DISP_TRAP_FN(dmub_dcn35_is_gpint_acked)
PHX_DISP_TRAP_FN(dmub_dcn35_is_hw_init)
PHX_DISP_TRAP_FN(dmub_dcn35_is_hw_powered_up)
PHX_DISP_TRAP_FN(dmub_dcn35_is_supported)
PHX_DISP_TRAP_FN(dmub_dcn35_read_inbox0_ack_register)
PHX_DISP_TRAP_FN(dmub_dcn35_reset)
PHX_DISP_TRAP_FN(dmub_dcn35_reset_release)
PHX_DISP_TRAP_FN(dmub_dcn35_send_inbox0_cmd)
PHX_DISP_TRAP_FN(dmub_dcn35_set_gpint)
PHX_DISP_TRAP_FN(dmub_dcn35_set_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn35_set_outbox0_rptr)
PHX_DISP_TRAP_FN(dmub_dcn35_set_outbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn35_setup_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn35_setup_out_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn35_setup_outbox0)
PHX_DISP_TRAP_FN(dmub_dcn35_setup_windows)
PHX_DISP_TRAP_FN(dmub_dcn35_should_detect)
PHX_DISP_TRAP_FN(dmub_dcn35_skip_dmub_panel_power_sequence)

/* DCN 4.01 DMUB stubs. */
PHX_DISP_TRAP_FN(dmub_dcn401_backdoor_load)
PHX_DISP_TRAP_FN(dmub_dcn401_backdoor_load_zfb_mode)
PHX_DISP_TRAP_FN(dmub_dcn401_clear_inbox0_ack_register)
PHX_DISP_TRAP_FN(dmub_dcn401_clear_reg_inbox0_rsp_int_ack)
PHX_DISP_TRAP_FN(dmub_dcn401_configure_dmub_in_system_memory)
PHX_DISP_TRAP_FN(dmub_dcn401_enable_dmub_boot_options)
PHX_DISP_TRAP_FN(dmub_dcn401_enable_reg_inbox0_rsp_int)
PHX_DISP_TRAP_FN(dmub_dcn401_enable_reg_outbox0_rdy_int)
PHX_DISP_TRAP_FN(dmub_dcn401_get_current_time)
PHX_DISP_TRAP_FN(dmub_dcn401_get_diagnostic_data)
PHX_DISP_TRAP_FN(dmub_dcn401_get_fw_boot_status)
PHX_DISP_TRAP_FN(dmub_dcn401_get_gpint_dataout)
PHX_DISP_TRAP_FN(dmub_dcn401_get_gpint_response)
PHX_DISP_TRAP_FN(dmub_dcn401_get_inbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn401_get_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn401_get_outbox0_wptr)
PHX_DISP_TRAP_FN(dmub_dcn401_get_outbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn401_is_gpint_acked)
PHX_DISP_TRAP_FN(dmub_dcn401_is_hw_init)
PHX_DISP_TRAP_FN(dmub_dcn401_is_supported)
PHX_DISP_TRAP_FN(dmub_dcn401_read_inbox0_ack_register)
PHX_DISP_TRAP_FN(dmub_dcn401_read_reg_inbox0_cmd_rsp)
PHX_DISP_TRAP_FN(dmub_dcn401_read_reg_inbox0_rsp_int_status)
PHX_DISP_TRAP_FN(dmub_dcn401_read_reg_outbox0_msg)
PHX_DISP_TRAP_FN(dmub_dcn401_read_reg_outbox0_rdy_int_status)
PHX_DISP_TRAP_FN(dmub_dcn401_read_reg_outbox0_rsp_int_status)
PHX_DISP_TRAP_FN(dmub_dcn401_reset)
PHX_DISP_TRAP_FN(dmub_dcn401_reset_release)
PHX_DISP_TRAP_FN(dmub_dcn401_send_inbox0_cmd)
PHX_DISP_TRAP_FN(dmub_dcn401_send_reg_inbox0_cmd_msg)
PHX_DISP_TRAP_FN(dmub_dcn401_set_gpint)
PHX_DISP_TRAP_FN(dmub_dcn401_set_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn401_set_outbox0_rptr)
PHX_DISP_TRAP_FN(dmub_dcn401_set_outbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn401_setup_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn401_setup_out_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn401_setup_outbox0)
PHX_DISP_TRAP_FN(dmub_dcn401_setup_windows)
PHX_DISP_TRAP_FN(dmub_dcn401_skip_dmub_panel_power_sequence)
PHX_DISP_TRAP_FN(dmub_dcn401_write_reg_inbox0_rsp_int_ack)
PHX_DISP_TRAP_FN(dmub_dcn401_write_reg_outbox0_rdy_int_ack)
PHX_DISP_TRAP_FN(dmub_dcn401_write_reg_outbox0_rsp)

/* DCN 4.2 DMUB stubs. */
PHX_DISP_TRAP_FN(dmub_dcn42_backdoor_load)
PHX_DISP_TRAP_FN(dmub_dcn42_backdoor_load_zfb_mode)
PHX_DISP_TRAP_FN(dmub_dcn42_clear_inbox0_ack_register)
PHX_DISP_TRAP_FN(dmub_dcn42_clear_reg_inbox0_rsp_int_ack)
PHX_DISP_TRAP_FN(dmub_dcn42_configure_dmub_in_system_memory)
PHX_DISP_TRAP_FN(dmub_dcn42_enable_dmub_boot_options)
PHX_DISP_TRAP_FN(dmub_dcn42_enable_reg_inbox0_rsp_int)
PHX_DISP_TRAP_FN(dmub_dcn42_enable_reg_outbox0_rdy_int)
PHX_DISP_TRAP_FN(dmub_dcn42_get_current_time)
PHX_DISP_TRAP_FN(dmub_dcn42_get_diagnostic_data)
PHX_DISP_TRAP_FN(dmub_dcn42_get_fw_boot_option)
PHX_DISP_TRAP_FN(dmub_dcn42_get_fw_boot_status)
PHX_DISP_TRAP_FN(dmub_dcn42_get_gpint_dataout)
PHX_DISP_TRAP_FN(dmub_dcn42_get_gpint_response)
PHX_DISP_TRAP_FN(dmub_dcn42_get_inbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn42_get_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn42_get_outbox0_wptr)
PHX_DISP_TRAP_FN(dmub_dcn42_get_outbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn42_get_preos_fw_info)
PHX_DISP_TRAP_FN(dmub_dcn42_is_gpint_acked)
PHX_DISP_TRAP_FN(dmub_dcn42_is_hw_init)
PHX_DISP_TRAP_FN(dmub_dcn42_is_hw_powered_up)
PHX_DISP_TRAP_FN(dmub_dcn42_is_supported)
PHX_DISP_TRAP_FN(dmub_dcn42_read_inbox0_ack_register)
PHX_DISP_TRAP_FN(dmub_dcn42_read_reg_inbox0_cmd_rsp)
PHX_DISP_TRAP_FN(dmub_dcn42_read_reg_inbox0_rsp_int_status)
PHX_DISP_TRAP_FN(dmub_dcn42_read_reg_outbox0_msg)
PHX_DISP_TRAP_FN(dmub_dcn42_read_reg_outbox0_rdy_int_status)
PHX_DISP_TRAP_FN(dmub_dcn42_read_reg_outbox0_rsp_int_status)
PHX_DISP_TRAP_FN(dmub_dcn42_reset)
PHX_DISP_TRAP_FN(dmub_dcn42_reset_release)
PHX_DISP_TRAP_FN(dmub_dcn42_send_inbox0_cmd)
PHX_DISP_TRAP_FN(dmub_dcn42_send_reg_inbox0_cmd_msg)
PHX_DISP_TRAP_FN(dmub_dcn42_set_gpint)
PHX_DISP_TRAP_FN(dmub_dcn42_set_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn42_set_outbox0_rptr)
PHX_DISP_TRAP_FN(dmub_dcn42_set_outbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn42_setup_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn42_setup_out_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn42_setup_outbox0)
PHX_DISP_TRAP_FN(dmub_dcn42_setup_windows)
PHX_DISP_TRAP_FN(dmub_dcn42_should_detect)
PHX_DISP_TRAP_FN(dmub_dcn42_skip_dmub_panel_power_sequence)
PHX_DISP_TRAP_FN(dmub_dcn42_write_reg_inbox0_rsp_int_ack)
PHX_DISP_TRAP_FN(dmub_dcn42_write_reg_outbox0_rdy_int_ack)
PHX_DISP_TRAP_FN(dmub_dcn42_write_reg_outbox0_rsp)

/* DCN 6.0 DMUB stubs. */
PHX_DISP_TRAP_FN(dmub_dcn60_backdoor_load)
PHX_DISP_TRAP_FN(dmub_dcn60_backdoor_load_zfb_mode)
PHX_DISP_TRAP_FN(dmub_dcn60_clear_inbox0_ack_register)
PHX_DISP_TRAP_FN(dmub_dcn60_clear_reg_inbox0_rsp_int_ack)
PHX_DISP_TRAP_FN(dmub_dcn60_configure_dmub_in_system_memory)
PHX_DISP_TRAP_FN(dmub_dcn60_enable_dmub_boot_options)
PHX_DISP_TRAP_FN(dmub_dcn60_enable_reg_inbox0_rsp_int)
PHX_DISP_TRAP_FN(dmub_dcn60_enable_reg_outbox0_rdy_int)
PHX_DISP_TRAP_FN(dmub_dcn60_get_current_time)
PHX_DISP_TRAP_FN(dmub_dcn60_get_diagnostic_data)
PHX_DISP_TRAP_FN(dmub_dcn60_get_fw_boot_status)
PHX_DISP_TRAP_FN(dmub_dcn60_get_gpint_dataout)
PHX_DISP_TRAP_FN(dmub_dcn60_get_gpint_response)
PHX_DISP_TRAP_FN(dmub_dcn60_get_inbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn60_get_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn60_get_outbox0_wptr)
PHX_DISP_TRAP_FN(dmub_dcn60_get_outbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn60_is_gpint_acked)
PHX_DISP_TRAP_FN(dmub_dcn60_is_hw_init)
PHX_DISP_TRAP_FN(dmub_dcn60_is_supported)
PHX_DISP_TRAP_FN(dmub_dcn60_read_inbox0_ack_register)
PHX_DISP_TRAP_FN(dmub_dcn60_read_reg_inbox0_cmd_rsp)
PHX_DISP_TRAP_FN(dmub_dcn60_read_reg_inbox0_rsp_int_status)
PHX_DISP_TRAP_FN(dmub_dcn60_read_reg_outbox0_msg)
PHX_DISP_TRAP_FN(dmub_dcn60_read_reg_outbox0_rdy_int_status)
PHX_DISP_TRAP_FN(dmub_dcn60_read_reg_outbox0_rsp_int_status)
PHX_DISP_TRAP_FN(dmub_dcn60_reset)
PHX_DISP_TRAP_FN(dmub_dcn60_reset_release)
PHX_DISP_TRAP_FN(dmub_dcn60_send_inbox0_cmd)
PHX_DISP_TRAP_FN(dmub_dcn60_send_reg_inbox0_cmd_msg)
PHX_DISP_TRAP_FN(dmub_dcn60_set_gpint)
PHX_DISP_TRAP_FN(dmub_dcn60_set_inbox1_wptr)
PHX_DISP_TRAP_FN(dmub_dcn60_set_outbox0_rptr)
PHX_DISP_TRAP_FN(dmub_dcn60_set_outbox1_rptr)
PHX_DISP_TRAP_FN(dmub_dcn60_setup_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn60_setup_out_mailbox)
PHX_DISP_TRAP_FN(dmub_dcn60_setup_outbox0)
PHX_DISP_TRAP_FN(dmub_dcn60_setup_windows)
PHX_DISP_TRAP_FN(dmub_dcn60_skip_dmub_panel_power_sequence)
PHX_DISP_TRAP_FN(dmub_dcn60_write_reg_inbox0_rsp_int_ack)
PHX_DISP_TRAP_FN(dmub_dcn60_write_reg_outbox0_rdy_int_ack)
PHX_DISP_TRAP_FN(dmub_dcn60_write_reg_outbox0_rsp)
