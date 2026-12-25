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
#include "nagi_phoenix_api.h"
#include "linux_compat.h"
#include "amdgpu_ucode.h"
#include "dmub_srv.h"
#include "dcn/dcn_3_1_4_sh_mask.h"

/* Compile-time verification of public header masks against Linux v7.3 headers. */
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

#define PHX_DMUB_HDR_CONTAINER_BYTES 256u
#define PHX_DMUB_FB_ALIGNMENT_BYTES  (1024u * 1024u)
#define PHX_DMUB_MIN_INST_BYTES      (512u + (uint32_t)sizeof(union dmub_fw_meta))
#define PHX_DMUB_MAX_SECTION_BYTES   (64u * 1024u * 1024u)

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
