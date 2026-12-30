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

static void phx_dmub_release_resources(NagiPhxAdapter *a, bool allow_bo_free)
{
    if (!a) {
        return;
    }
    if (allow_bo_free && a->dmub_bo) {
        amdgpu_bo_free_kernel(&a->dmub_bo, &a->dmub_bo_mc_addr, &a->dmub_bo_cpu_va);
        a->dmub_bo_size = 0u;
        a->dmub_vbios_bytes = 0u;
        a->dmub_fw_version = 0u;
        a->dmub_bo_quarantined = false;
        memset(&a->dmub_region_info, 0, sizeof(a->dmub_region_info));
        memset(&a->dmub_fb_info, 0, sizeof(a->dmub_fb_info));
    }
    if (a->dmub_fw) {
        amdgpu_ucode_release(&a->dmub_fw);
    }
}

static void phx_dmub_quarantine_bo(NagiPhxAdapter *a)
{
    if (a->dmub_bo) {
        nagi_phx_quarantine_tracked_bo(a, a->dmub_bo);
        a->dmub_bo_quarantined = true;
    }
    __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
    nagi_phx_sync_journal_quarantine(a);
}

static int phx_dmub_halt_and_quarantine(NagiPhxAdapter *a, bool hw_access_lost, bool force_halt)
{
    bool lost;
    bool was_active;
    uint32_t before_traps;
    uint32_t post_cntl;
    enum dmub_status st;

    if (!a) {
        return NAGI_PHX_ERR_INVALID;
    }
    lost = hw_access_lost || nagi_phx_hw_access_lost(a);
    was_active = force_halt || a->dmub_hw_started || a->dmub_srv.hw_init;

    if (lost) {
        a->dmub_hw_started = false;
        a->dmub_srv.hw_init = false;
        if (was_active) {
            phx_dmub_quarantine_bo(a);
            return NAGI_PHX_ERR_NOT_READY;
        }
        return NAGI_PHX_OK;
    }

    if (!was_active || !a->dmub_srv_sw_init) {
        a->dmub_hw_started = false;
        a->dmub_srv.hw_init = false;
        return NAGI_PHX_OK;
    }

    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    st = dmub_srv_hw_reset(&a->dmub_srv);
    post_cntl = phx_dmub_hw_reg_read(a, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_CNTL);
    a->dmub_hw_started = false;
    a->dmub_srv.hw_init = false;

    if (st != DMUB_STATUS_OK ||
        __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        nagi_phx_hw_access_lost(a) ||
        post_cntl == 0xFFFFFFFFu ||
        (post_cntl & (uint32_t)DMCUB_CNTL__DMCUB_ENABLE_MASK) != 0u) {
        phx_dmub_quarantine_bo(a);
        return nagi_phx_hw_access_lost(a) ? NAGI_PHX_ERR_NOT_READY : NAGI_PHX_ERR_IO;
    }
    return NAGI_PHX_OK;
}

int nagi_phx_dmub_hw_fini(NagiPhxAdapter *a, bool hw_access_lost)
{
    /* Strictly halts DMCUB without freeing a->dmub_bo or a->dmub_fw so TDR restart
     * and D3/S0ix resume reuse the resident VRAM BO and cached firmware image. */
    return phx_dmub_halt_and_quarantine(a, hw_access_lost, false);
}

void nagi_phx_dmub_destroy(NagiPhxAdapter *a)
{
    if (!a) {
        return;
    }
    phx_dmub_release_resources(a, true);
    if (a->dmub_srv_sw_init) {
        dmub_srv_destroy(&a->dmub_srv);
        memset(&a->dmub_srv, 0, sizeof(a->dmub_srv));
        a->dmub_srv_sw_init = false;
    }
    a->dmub_hw_started = false;
}

bool nagi_phx_dmub_has_resident_bo(const NagiPhxAdapter *adapter)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return false;
    }
    return (adapter->dmub_bo != NULL &&
            adapter->dmub_fw != NULL &&
            !adapter->dmub_bo_quarantined);
}

int nagi_phx_dmub_is_ready(const NagiPhxAdapter *adapter)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return 0;
    }
    return (adapter->dmub_hw_started && !adapter->dmub_bo_quarantined) ? 1 : 0;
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

static int phx_dmub_validate_and_calc_regions(const void *fw_blob,
                                              uint32_t fw_bytes,
                                              uint32_t vbios_size,
                                              struct dmub_srv *srv,
                                              struct dmcub_firmware_header_v1_0 *out_hdr,
                                              struct dmub_srv_region_info *out_region_info,
                                              uint32_t *out_fw_version)
{
    struct dmub_srv_fw_meta_info_params meta_params;
    struct dmub_fw_meta_info meta_info;
    struct dmub_srv_region_params region_params;
    static const enum dmub_window_memory_type k_fb_win_types[DMUB_WINDOW_TOTAL] = { 0 };
    const uint8_t *blob_bytes;
    uint64_t required_bytes;
    uint32_t i;
    uint32_t inbox1_base;
    uint32_t inbox1_top;
    uint32_t mailbox_size;
    enum dmub_status st;
    bool has_meta = false;

    if (out_hdr) {
        memset(out_hdr, 0, sizeof(*out_hdr));
    }
    if (out_region_info) {
        memset(out_region_info, 0, sizeof(*out_region_info));
    }
    if (out_fw_version) {
        *out_fw_version = 0u;
    }
    if (!fw_blob || !srv || !out_hdr || !out_region_info ||
        fw_bytes <= PHX_DMUB_HDR_CONTAINER_BYTES ||
        vbios_size == 0u || vbios_size > NAGI_PHX_DMUB_MAX_VBIOS_BYTES) {
        return NAGI_PHX_ERR_INVALID;
    }

    memcpy(out_hdr, fw_blob, sizeof(*out_hdr));

    /* Validate dmcub_firmware_header_v1_0 fields and payload bounds. */
    if (out_hdr->header.header_version_major != 1u) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (out_hdr->header.header_size_bytes < (uint32_t)sizeof(*out_hdr) ||
        out_hdr->header.header_size_bytes > PHX_DMUB_HDR_CONTAINER_BYTES) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (out_hdr->header.ucode_array_offset_bytes != PHX_DMUB_HDR_CONTAINER_BYTES) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (out_hdr->header.size_bytes != 0u && out_hdr->header.size_bytes > fw_bytes) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* Prevent unsigned underflow in upstream dmub_srv_get_fw_meta_info_from_raw_fw
     * (which subtracts 256 twice from inst_const_size) and cap section sizes. */
    if (out_hdr->inst_const_bytes < PHX_DMUB_MIN_INST_BYTES ||
        out_hdr->inst_const_bytes > PHX_DMUB_MAX_SECTION_BYTES ||
        out_hdr->bss_data_bytes > PHX_DMUB_MAX_SECTION_BYTES) {
        return NAGI_PHX_ERR_INVALID;
    }

    required_bytes = (uint64_t)PHX_DMUB_HDR_CONTAINER_BYTES +
                     (uint64_t)out_hdr->inst_const_bytes +
                     (uint64_t)out_hdr->bss_data_bytes;
    if (required_bytes > (uint64_t)fw_bytes) {
        return NAGI_PHX_ERR_INVALID;
    }

    blob_bytes = (const uint8_t *)fw_blob;
    memset(&meta_params, 0, sizeof(meta_params));
    memset(&meta_info, 0, sizeof(meta_info));
    meta_params.fw_inst_const = blob_bytes + PHX_DMUB_HDR_CONTAINER_BYTES;
    meta_params.inst_const_size = out_hdr->inst_const_bytes;
    if (out_hdr->bss_data_bytes > 0u) {
        meta_params.fw_bss_data = blob_bytes + PHX_DMUB_HDR_CONTAINER_BYTES + out_hdr->inst_const_bytes;
        meta_params.bss_data_size = out_hdr->bss_data_bytes;
    }
    if (dmub_srv_get_fw_meta_info_from_raw_fw(&meta_params, &meta_info) == DMUB_STATUS_OK) {
        has_meta = true;
        if (meta_info.fw_region_size > PHX_DMUB_MAX_SECTION_BYTES ||
            meta_info.trace_buffer_size > PHX_DMUB_MAX_SECTION_BYTES ||
            meta_info.shared_state_size > PHX_DMUB_MAX_SECTION_BYTES) {
            return NAGI_PHX_ERR_INVALID;
        }
    }

    memset(&region_params, 0, sizeof(region_params));
    region_params.inst_const_size = out_hdr->inst_const_bytes;
    region_params.bss_data_size = out_hdr->bss_data_bytes;
    region_params.vbios_size = vbios_size;
    region_params.fw_info = has_meta ? &meta_info : NULL;
    region_params.window_memory_type = k_fb_win_types;

    st = dmub_srv_calc_region_info(srv, &region_params, out_region_info);
    if (st != DMUB_STATUS_OK ||
        out_region_info->num_regions != DMUB_WINDOW_TOTAL ||
        out_region_info->fb_size == 0u) {
        return NAGI_PHX_ERR_IO;
    }

    /* Verify monotonic, non-wrapping regions bounded by fb_size. */
    for (i = 0u; i < (uint32_t)out_region_info->num_regions; i++) {
        if (out_region_info->regions[i].top < out_region_info->regions[i].base) {
            return NAGI_PHX_ERR_IO;
        }
        if (i > 0u && out_region_info->regions[i].base < out_region_info->regions[i - 1u].top) {
            return NAGI_PHX_ERR_IO;
        }
    }
    if (out_region_info->fb_size < out_region_info->regions[out_region_info->num_regions - 1u].top) {
        return NAGI_PHX_ERR_IO;
    }

    if ((out_region_info->regions[DMUB_WINDOW_3_VBIOS].top -
         out_region_info->regions[DMUB_WINDOW_3_VBIOS].base) < vbios_size) {
        return NAGI_PHX_ERR_IO;
    }

    inbox1_base = out_region_info->regions[DMUB_WINDOW_4_MAILBOX].base;
    inbox1_top = out_region_info->regions[DMUB_WINDOW_4_MAILBOX].top;
    mailbox_size = inbox1_top - inbox1_base;
    if (mailbox_size < DMUB_RB_SIZE ||
        inbox1_top > out_region_info->fb_size ||
        inbox1_base > (out_region_info->fb_size - DMUB_RB_SIZE)) {
        return NAGI_PHX_ERR_IO;
    }

    if (out_fw_version) {
        *out_fw_version = has_meta ? meta_info.fw_version : out_hdr->header.ucode_version;
    }
    return NAGI_PHX_OK;
}

static int phx_dmub_prepare_vram_windows(NagiPhxAdapter *a,
                                         const uint8_t *vbios_rom,
                                         uint32_t vbios_bytes)
{
    struct dmub_fb *cw3 = &a->dmub_fb_info.fb[DMUB_WINDOW_3_VBIOS];
    struct dmub_fb *cw4 = &a->dmub_fb_info.fb[DMUB_WINDOW_4_MAILBOX];
    struct dmub_fb *cw5 = &a->dmub_fb_info.fb[DMUB_WINDOW_5_TRACEBUFF];
    struct dmub_fb *cw6 = &a->dmub_fb_info.fb[DMUB_WINDOW_6_FW_STATE];
    struct dmub_fb *shs = &a->dmub_fb_info.fb[DMUB_WINDOW_SHARED_STATE];
    uint32_t copy_len = 0u;

    if (!cw3->cpu_addr || !cw4->cpu_addr || !cw5->cpu_addr ||
        !cw6->cpu_addr || !shs->cpu_addr) {
        return NAGI_PHX_ERR_INVALID;
    }

    if (vbios_rom != NULL) {
        if (vbios_bytes == 0u || vbios_bytes > NAGI_PHX_DMUB_MAX_VBIOS_BYTES ||
            vbios_bytes > cw3->size) {
            return NAGI_PHX_ERR_INVALID;
        }
        memcpy_toio((volatile void *)cw3->cpu_addr, vbios_rom, vbios_bytes);
        copy_len = vbios_bytes;
    } else {
        size_t cap;
        size_t got = 0u;
        int rc;

        if (vbios_bytes != 0u || !a->ops.read_vfct) {
            return NAGI_PHX_ERR_INVALID;
        }
        cap = (cw3->size < NAGI_PHX_DMUB_MAX_VBIOS_BYTES)
                  ? (size_t)cw3->size
                  : (size_t)NAGI_PHX_DMUB_MAX_VBIOS_BYTES;
        rc = a->ops.read_vfct(a->ops.ctx, (uint8_t *)cw3->cpu_addr, cap, &got);
        if (rc != NAGI_PHX_OK || got == 0u || got > cap || got > (size_t)cw3->size) {
            return (rc < 0) ? rc : NAGI_PHX_ERR_INVALID;
        }
        copy_len = (uint32_t)got;
    }

    if (cw3->size > copy_len) {
        memset_io((volatile uint8_t *)cw3->cpu_addr + copy_len, 0, cw3->size - copy_len);
    }
    memset_io((volatile void *)cw4->cpu_addr, 0, cw4->size);
    memset_io((volatile void *)cw5->cpu_addr, 0, cw5->size);
    memset_io((volatile void *)cw6->cpu_addr, 0, cw6->size);
    memset_io((volatile void *)shs->cpu_addr, 0, shs->size);

    mb();
    {
        uint32_t sink = 0u;
        if (cw3->size >= 4u) {
            sink ^= *(volatile const uint32_t *)cw3->cpu_addr;
        }
        if (cw4->size >= 4u) {
            sink ^= *(volatile const uint32_t *)cw4->cpu_addr;
        }
        if (cw5->size >= 4u) {
            sink ^= *(volatile const uint32_t *)cw5->cpu_addr;
        }
        if (cw6->size >= 4u) {
            sink ^= *(volatile const uint32_t *)cw6->cpu_addr;
        }
        if (shs->size >= 4u) {
            sink ^= *(volatile const uint32_t *)shs->cpu_addr;
        }
        (void)sink;
    }
    a->dmub_vbios_bytes = copy_len;
    return NAGI_PHX_OK;
}

static int phx_dmub_fill_boot_info_and_verify(NagiPhxAdapter *a,
                                              uint32_t before_traps,
                                              NagiPhxDmubBootInfo *out_info)
{
    NagiPhxDmubBootInfo info;

    memset(&info, 0, sizeof(info));
    info.fw_version = a->dmub_fw_version;
    info.cntl = phx_dmub_hw_reg_read(a, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_CNTL);
    info.scratch0 = phx_dmub_hw_reg_read(a, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_SCRATCH0);
    info.scratch1 = phx_dmub_hw_reg_read(a, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_SCRATCH1);
    info.scratch14 = phx_dmub_hw_reg_read(a, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_SCRATCH14);
    info.dmub_bo_size = a->dmub_bo_size;
    info.dmub_bo_mc_addr = a->dmub_bo_mc_addr;
    info.cw4_mc_addr = a->dmub_fb_info.fb[DMUB_WINDOW_4_MAILBOX].gpu_addr;

    if (out_info) {
        *out_info = info;
    }
    if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        nagi_phx_hw_access_lost(a)) {
        return nagi_phx_hw_access_lost(a) ? NAGI_PHX_ERR_NOT_READY : NAGI_PHX_ERR_IO;
    }
    if (nagi_phx_dmub_classify_hw_state(info.cntl, info.scratch0) != NAGI_PHX_DMUB_FW_AND_MAILBOX_READY ||
        (info.scratch0 & 0x3u) != 0x3u) {
        return NAGI_PHX_ERR_TIMEOUT;
    }
    return NAGI_PHX_OK;
}

static int phx_dmub_ensure_halted_before_load(NagiPhxAdapter *a)
{
    uint32_t before_traps;
    uint32_t pre_cntl;
    uint32_t post_cntl;
    enum dmub_status st;

    if (nagi_phx_hw_access_lost(a)) {
        phx_dmub_quarantine_bo(a);
        return NAGI_PHX_ERR_NOT_READY;
    }

    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    pre_cntl = phx_dmub_hw_reg_read(a, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_CNTL);
    if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        nagi_phx_hw_access_lost(a) ||
        pre_cntl == 0xFFFFFFFFu) {
        phx_dmub_quarantine_bo(a);
        return nagi_phx_hw_access_lost(a) ? NAGI_PHX_ERR_NOT_READY : NAGI_PHX_ERR_IO;
    }

    if ((pre_cntl & (uint32_t)DMCUB_CNTL__DMCUB_ENABLE_MASK) == 0u) {
        return NAGI_PHX_OK;
    }

    st = dmub_srv_hw_reset(&a->dmub_srv);
    post_cntl = phx_dmub_hw_reg_read(a, PHX_DMUB_DCN314_SEG2_BASE + regDMCUB_CNTL);
    if (st != DMUB_STATUS_OK ||
        __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        nagi_phx_hw_access_lost(a) ||
        post_cntl == 0xFFFFFFFFu ||
        (post_cntl & (uint32_t)DMCUB_CNTL__DMCUB_ENABLE_MASK) != 0u) {
        phx_dmub_quarantine_bo(a);
        return nagi_phx_hw_access_lost(a) ? NAGI_PHX_ERR_NOT_READY : NAGI_PHX_ERR_IO;
    }
    return NAGI_PHX_OK;
}

static int phx_dmub_program_and_boot(NagiPhxAdapter *a,
                                     const uint8_t *vbios_rom,
                                     uint32_t vbios_bytes,
                                     NagiPhxDmubBootInfo *out_info,
                                     bool *out_released)
{
    struct dmcub_firmware_header_v1_0 hdr;
    struct dmub_srv_hw_params hw_params;
    uint32_t before_traps;
    enum dmub_status st;
    int rc;

    *out_released = false;
    a->dmub_hw_started = false;
    a->dmub_srv.hw_init = false;
    if (!a->dmub_fw || !a->dmub_fw->data || a->dmub_fw->size < sizeof(hdr) ||
        !a->dmub_bo || !a->dmub_bo_cpu_va || a->dmub_bo_quarantined) {
        return NAGI_PHX_ERR_NOT_READY;
    }

    memcpy(&hdr, a->dmub_fw->data, sizeof(hdr));
    if (hdr.header.ucode_array_offset_bytes != PHX_DMUB_HDR_CONTAINER_BYTES ||
        hdr.inst_const_bytes < PHX_DMUB_MIN_INST_BYTES ||
        hdr.inst_const_bytes > NAGI_PHX_PSP_FIXED_STAGING ||
        ((uint64_t)PHX_DMUB_HDR_CONTAINER_BYTES + (uint64_t)hdr.inst_const_bytes) > (uint64_t)a->dmub_fw->size) {
        return NAGI_PHX_ERR_INVALID;
    }

    /* Enforce a verified DMCUB halt strictly BEFORE modifying VRAM windows
     * (CW3..CW6 / SHARED_STATE) or issuing PSP LOAD_IP_FW(51). */
    rc = phx_dmub_ensure_halted_before_load(a);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    rc = phx_dmub_prepare_vram_windows(a, vbios_rom, vbios_bytes);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    rc = nagi_phx_psp_load_dmub_fw(a,
                                   a->dmub_fw->data + hdr.header.ucode_array_offset_bytes,
                                   hdr.inst_const_bytes);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    memset(&hw_params, 0, sizeof(hw_params));
    hw_params.fb_info = &a->dmub_fb_info;
    hw_params.psp_version = a->adev.psp.sos.fw_version;
    hw_params.load_inst_const = false;
    hw_params.skip_panel_power_sequence = true;
    hw_params.disable_z10 = true;
    hw_params.dpia_supported = true;
    hw_params.disable_dpia = false;
    hw_params.dpia_hpd_int_enable_supported = false;
    hw_params.usb4_cm_version = false;

    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    st = dmub_srv_hw_init(&a->dmub_srv, &hw_params);
    *out_released = true;
    if (st != DMUB_STATUS_OK ||
        __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        nagi_phx_hw_access_lost(a)) {
        return nagi_phx_hw_access_lost(a) ? NAGI_PHX_ERR_NOT_READY : NAGI_PHX_ERR_IO;
    }

    st = dmub_srv_wait_for_auto_load(&a->dmub_srv, PHX_DMUB_DEFAULT_TIMEOUT_US);
    if (st != DMUB_STATUS_OK) {
        (void)phx_dmub_fill_boot_info_and_verify(a, before_traps, out_info);
        return (st == DMUB_STATUS_TIMEOUT) ? NAGI_PHX_ERR_TIMEOUT : NAGI_PHX_ERR_IO;
    }

    rc = phx_dmub_fill_boot_info_and_verify(a, before_traps, out_info);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    a->dmub_hw_started = true;
    return NAGI_PHX_OK;
}

int nagi_phx_dmub_load_and_init(NagiPhxAdapter *adapter,
                                const uint8_t *vbios_rom,
                                uint32_t vbios_bytes,
                                NagiPhxDmubBootInfo *out_info)
{
    static const enum dmub_window_memory_type k_fb_win_types[DMUB_WINDOW_TOTAL] = { 0 };
    struct dmcub_firmware_header_v1_0 hdr;
    struct dmub_srv_memory_params mem_params;
    uint32_t fw_version = 0u;
    bool has_hw_support = false;
    bool released = false;
    enum dmub_status st;
    int rc;

    if (out_info) {
        memset(out_info, 0, sizeof(*out_info));
    }
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_dmub_load_and_init", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (!vbios_rom || vbios_bytes == 0u || vbios_bytes > NAGI_PHX_DMUB_MAX_VBIOS_BYTES) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (!adapter->dmu_present) {
        return NAGI_PHX_ERR_NODEV;
    }
    if (nagi_phx_hw_access_lost(adapter) ||
        nagi_phx_forward_op_blocked(adapter) ||
        !adapter->psp_ring_active) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (adapter->dmub_bo != NULL || adapter->dmub_fw != NULL) {
        return NAGI_PHX_ERR_BUSY;
    }

    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    rc = phx_dmub_ensure_srv(adapter);
    if (rc != NAGI_PHX_OK) {
        goto fail;
    }

    st = dmub_srv_has_hw_support(&adapter->dmub_srv, &has_hw_support);
    if (st != DMUB_STATUS_OK || nagi_phx_hw_access_lost(adapter)) {
        rc = nagi_phx_hw_access_lost(adapter) ? NAGI_PHX_ERR_NOT_READY : NAGI_PHX_ERR_IO;
        goto fail;
    }
    if (!has_hw_support) {
        rc = NAGI_PHX_ERR_NOTSUPP;
        goto fail;
    }

    rc = amdgpu_ucode_request(&adapter->adev,
                              &adapter->dmub_fw,
                              AMDGPU_UCODE_REQUIRED,
                              "dcn_3_1_4_dmcub.bin");
    if (rc != 0 || !adapter->dmub_fw || !adapter->dmub_fw->data ||
        adapter->dmub_fw->size > (size_t)UINT32_MAX) {
        rc = (rc < 0) ? rc : NAGI_PHX_ERR_IO;
        goto fail;
    }

    rc = phx_dmub_validate_and_calc_regions(adapter->dmub_fw->data,
                                            (uint32_t)adapter->dmub_fw->size,
                                            vbios_bytes,
                                            &adapter->dmub_srv,
                                            &hdr,
                                            &adapter->dmub_region_info,
                                            &fw_version);
    if (rc != NAGI_PHX_OK) {
        goto fail;
    }
    if (hdr.inst_const_bytes > NAGI_PHX_PSP_FIXED_STAGING) {
        rc = NAGI_PHX_ERR_INVALID;
        goto fail;
    }
    adapter->dmub_fw_version = fw_version;

    rc = amdgpu_bo_create_kernel(&adapter->adev,
                                 (unsigned long)adapter->dmub_region_info.fb_size,
                                 (int)PHX_DMUB_FB_ALIGNMENT_BYTES,
                                 AMDGPU_GEM_DOMAIN_VRAM,
                                 &adapter->dmub_bo,
                                 &adapter->dmub_bo_mc_addr,
                                 &adapter->dmub_bo_cpu_va);
    if (rc != 0 || !adapter->dmub_bo || !adapter->dmub_bo_cpu_va ||
        adapter->dmub_bo_mc_addr == 0ULL) {
        rc = (rc < 0) ? rc : NAGI_PHX_ERR_NOMEM;
        goto fail;
    }
    adapter->dmub_bo_size = adapter->dmub_region_info.fb_size;
    adapter->dmub_bo_quarantined = false;

    memset(&mem_params, 0, sizeof(mem_params));
    mem_params.region_info = &adapter->dmub_region_info;
    mem_params.cpu_fb_addr = adapter->dmub_bo_cpu_va;
    mem_params.gpu_fb_addr = adapter->dmub_bo_mc_addr;
    mem_params.window_memory_type = k_fb_win_types;

    st = dmub_srv_calc_mem_info(&adapter->dmub_srv, &mem_params, &adapter->dmub_fb_info);
    if (st != DMUB_STATUS_OK || adapter->dmub_fb_info.num_fb < DMUB_WINDOW_TOTAL) {
        rc = NAGI_PHX_ERR_IO;
        goto fail;
    }

    rc = phx_dmub_program_and_boot(adapter, vbios_rom, vbios_bytes, out_info, &released);
    if (rc != NAGI_PHX_OK) {
        goto fail;
    }

    nagi_phx_scope_leave(adapter);
    return NAGI_PHX_OK;

fail:
    if (released) {
        nagi_phx_unwind_enter(adapter);
        (void)phx_dmub_halt_and_quarantine(adapter, nagi_phx_hw_access_lost(adapter), true);
        nagi_phx_unwind_leave(adapter);
    }
    /* Initial-boot fail-soft cleanup: free BO (unless quarantined) and FW -> NULL so
     * a later TDR restart sees dmub_bo == NULL and never attempts VRAM allocation. */
    phx_dmub_release_resources(adapter, !adapter->dmub_bo_quarantined);
    adapter->dmub_hw_started = false;
    nagi_phx_scope_leave(adapter);
    return rc;
}

int nagi_phx_dmub_resume(NagiPhxAdapter *adapter,
                         const uint8_t *vbios_rom,
                         uint32_t vbios_bytes,
                         NagiPhxDmubBootInfo *out_info)
{
    uint32_t before_traps;
    bool is_hw_init = false;
    bool released = false;
    int rc;

    if (out_info) {
        memset(out_info, 0, sizeof(*out_info));
    }
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_dmub_resume", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (!adapter->dmu_present) {
        return NAGI_PHX_ERR_NODEV;
    }
    if (nagi_phx_hw_access_lost(adapter) ||
        nagi_phx_forward_op_blocked(adapter) ||
        !adapter->psp_ring_active ||
        !adapter->dmub_bo || !adapter->dmub_bo_cpu_va ||
        !adapter->dmub_fw || !adapter->dmub_fw->data ||
        adapter->dmub_bo_quarantined ||
        adapter->dmub_fb_info.num_fb < DMUB_WINDOW_TOTAL) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (vbios_rom != NULL) {
        if (vbios_bytes == 0u || vbios_bytes > NAGI_PHX_DMUB_MAX_VBIOS_BYTES ||
            vbios_bytes > adapter->dmub_fb_info.fb[DMUB_WINDOW_3_VBIOS].size) {
            return NAGI_PHX_ERR_INVALID;
        }
    } else if (vbios_bytes != 0u || !adapter->ops.read_vfct) {
        return NAGI_PHX_ERR_INVALID;
    }

    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    rc = phx_dmub_ensure_srv(adapter);
    if (rc != NAGI_PHX_OK) {
        nagi_phx_scope_leave(adapter);
        return rc;
    }

    before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
    if (adapter->dmub_hw_started &&
        dmub_srv_is_hw_init(&adapter->dmub_srv, &is_hw_init) == DMUB_STATUS_OK &&
        is_hw_init &&
        dmub_srv_wait_for_auto_load(&adapter->dmub_srv, PHX_DMUB_DEFAULT_TIMEOUT_US) == DMUB_STATUS_OK) {
        rc = phx_dmub_fill_boot_info_and_verify(adapter, before_traps, out_info);
        if (rc == NAGI_PHX_OK) {
            nagi_phx_scope_leave(adapter);
            return NAGI_PHX_OK;
        }
    }

    if (nagi_phx_forward_op_blocked(adapter) || nagi_phx_hw_access_lost(adapter)) {
        nagi_phx_unwind_enter(adapter);
        (void)phx_dmub_halt_and_quarantine(adapter, nagi_phx_hw_access_lost(adapter), true);
        nagi_phx_unwind_leave(adapter);
        nagi_phx_scope_leave(adapter);
        return nagi_phx_hw_access_lost(adapter) ? NAGI_PHX_ERR_NOT_READY : NAGI_PHX_ERR_IO;
    }

    rc = phx_dmub_program_and_boot(adapter, vbios_rom, vbios_bytes, out_info, &released);
    if (rc != NAGI_PHX_OK && released) {
        nagi_phx_unwind_enter(adapter);
        (void)phx_dmub_halt_and_quarantine(adapter, nagi_phx_hw_access_lost(adapter), true);
        nagi_phx_unwind_leave(adapter);
    }
    nagi_phx_scope_leave(adapter);
    return rc;
}

static noinline enum dmub_status phx_dmub_create_nop_srv(struct dmub_srv *srv)
{
    struct dmub_srv_create_params create_params;

    memset(srv, 0, sizeof(*srv));
    memset(&create_params, 0, sizeof(create_params));
    create_params.asic = DMUB_ASIC_DCN314;
    create_params.funcs.reg_read = phx_dmub_nop_read;
    create_params.funcs.reg_write = phx_dmub_nop_write;
    create_params.user_ctx = NULL;
    return dmub_srv_create(srv, &create_params);
}

int nagi_phx_dmub_calc_window(const void *fw_blob, uint32_t fw_bytes, NagiPhxDmubWindowInfo *out_info)
{
    struct dmcub_firmware_header_v1_0 hdr;
    struct dmub_srv srv;
    struct dmub_srv_region_info region_info;
    enum dmub_status st;
    int rc;

    if (out_info) {
        memset(out_info, 0, sizeof(*out_info));
    }
    if (!fw_blob || !out_info || fw_bytes <= PHX_DMUB_HDR_CONTAINER_BYTES) {
        return NAGI_PHX_ERR_INVALID;
    }

    st = phx_dmub_create_nop_srv(&srv);
    if (st != DMUB_STATUS_OK) {
        return NAGI_PHX_ERR_IO;
    }

    rc = phx_dmub_validate_and_calc_regions(fw_blob,
                                            fw_bytes,
                                            64u * 1024u,
                                            &srv,
                                            &hdr,
                                            &region_info,
                                            NULL);
    dmub_srv_destroy(&srv);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    out_info->fb_size = region_info.fb_size;
    out_info->fb_alignment = PHX_DMUB_FB_ALIGNMENT_BYTES;
    out_info->region_count = (uint32_t)region_info.num_regions;
    out_info->inst_const_size = hdr.inst_const_bytes;
    out_info->bss_data_size = hdr.bss_data_bytes;
    out_info->inbox1_offset = region_info.regions[DMUB_WINDOW_4_MAILBOX].base;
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
