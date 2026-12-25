/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Nagi Phoenix DCN 3.1.4 hybrid display library boundary (M6b Pillar 1).
 *
 * Plain C types only. Zero file-scope mutable globals. No Linux headers or
 * WDK headers cross this boundary. All symbols carry the nagi_phx_ prefix.
 */
#ifndef NAGI_PHX_DCN314_API_H
#define NAGI_PHX_DCN314_API_H

#if defined(_KERNEL_MODE) && defined(_MSC_VER) && !defined(__clang__)
#include <stddef.h>
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;
typedef signed char        int8_t;
typedef short              int16_t;
typedef int                int32_t;
typedef long long          int64_t;
#else
#include <stddef.h>
#include <stdint.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Verified Linux v7.3 DCN 3.1.4 register bit masks:
 *   dcn_3_1_4_sh_mask.h: DMCUB_CNTL__DMCUB_ENABLE_MASK (bit 16)
 *   dcn_3_1_4_sh_mask.h: DMCUB_CNTL2__DMCUB_SOFT_RESET_MASK (bit 0 of DMCUB_CNTL2)
 *   dmub_cmd.h:          DMUB_FW_BOOT_STATUS_BIT_DAL_FIRMWARE (bit 0 of SCRATCH0)
 *   dmub_cmd.h:          DMUB_FW_BOOT_STATUS_BIT_MAILBOX_READY (bit 1 of SCRATCH0)
 */
#define NAGI_PHX_DMCUB_CNTL_ENABLE_MASK         0x00010000u
#define NAGI_PHX_DMCUB_CNTL2_SOFT_RESET_MASK    0x00000001u
#define NAGI_PHX_DMCUB_SCRATCH0_DAL_FW_MASK     0x00000001u
#define NAGI_PHX_DMCUB_SCRATCH0_MAILBOX_MASK    0x00000002u

typedef enum NagiPhxDmubState {
    NAGI_PHX_DMUB_UNINIT = 0,
    NAGI_PHX_DMUB_RESET_DONE = 1,
    NAGI_PHX_DMUB_HW_INIT_DONE = 2,
    NAGI_PHX_DMUB_FW_AND_MAILBOX_READY = 3
} NagiPhxDmubState;

typedef struct NagiPhxDmubWindowInfo {
    uint32_t fb_size;
    uint32_t fb_alignment;
    uint32_t region_count;
    uint32_t inst_const_size;
    uint32_t bss_data_size;
    uint32_t inbox1_offset;
    uint32_t inbox1_size;
} NagiPhxDmubWindowInfo;

typedef struct NagiPhxDmlModeIn {
    uint32_t h_active;
    uint32_t v_active;
    uint32_t h_total;
    uint32_t v_total;
    uint32_t h_blank_start;
    uint32_t h_blank_end;
    uint32_t v_blank_start;
    uint32_t v_blank_end;
    uint32_t h_sync_width;
    uint32_t v_sync_width;
    uint32_t pixel_clock_khz;
    uint32_t pitch_pixels;
    uint32_t bpp;              /* 32 */
    uint32_t rotation_deg;     /* 0, 90, 180, 270 (linear 90/270 must fail) */
    uint32_t dram_channels;    /* 4 on Legion Go LPDDR5X (0 => default 4) */
    uint32_t dram_width_bits;  /* 32 (0 => default 32) */
} NagiPhxDmlModeIn;

typedef struct NagiPhxDmlModeOut {
    uint32_t supported;        /* 1 = ModeIsSupported, 0 = rejected */
    uint32_t voltage_level;    /* lowest passing state 0..3 */
    uint32_t dispclk_khz;
    uint32_t dcfclk_khz;
    uint32_t dppclk_khz;
    uint32_t vactive_margin_us;
} NagiPhxDmlModeOut;

int nagi_phx_dmub_calc_window(const void *fw_blob, uint32_t fw_bytes, NagiPhxDmubWindowInfo *out_info);
NagiPhxDmubState nagi_phx_dmub_classify_hw_state(uint32_t dmub_cntl, uint32_t dmub_scratch0);
size_t nagi_phx_dml314_workspace_size(void);
int nagi_phx_dml314_validate_mode(void *workspace, size_t workspace_bytes,
                                  const NagiPhxDmlModeIn *in_mode,
                                  NagiPhxDmlModeOut *out_result);

#ifdef __cplusplus
}
#endif
#endif /* NAGI_PHX_DCN314_API_H */
