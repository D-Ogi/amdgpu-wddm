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

/* Verified DMUB Inbox1 (CW4) constants matching Linux v7.3 dmub_srv.c / dmub_cmd.h. */
#define NAGI_PHX_DMUB_CW4_BASE                        0x64000000u
#define NAGI_PHX_DMUB_CW4_ADDR_MASK                   0x1FFFFFFFu
#define NAGI_PHX_DMUB_RB_CMD_SIZE                     64u
#define NAGI_PHX_DMUB_RB_DEFAULT_SIZE                 8192u
#define NAGI_PHX_DMUB_RB_MIN_SIZE                     128u
#define NAGI_PHX_DMUB_RB_MAX_SIZE                     65536u
#define NAGI_PHX_DMUB_CMD_CLK_MGR                     73u
#define NAGI_PHX_DMUB_CLK_MGR_NOTIFY_CLOCKS           0u
#define NAGI_PHX_DMUB_CMD_VBIOS                       128u
#define NAGI_PHX_DMUB_VBIOS_DIGX_ENCODER_CONTROL      0u
#define NAGI_PHX_DMUB_VBIOS_DIG1_TRANSMITTER_CONTROL  1u
#define NAGI_PHX_DMUB_VBIOS_SET_PIXEL_CLOCK           2u
#define NAGI_PHX_DMUB_VBIOS_TRANSMITTER_QUERY_DP_ALT  26u

/* Caller contract for all nagi_phx_dmub_inbox1_* and vbios/clk_mgr calls:
 *   1. Serialize all calls per adapter under a PASSIVE_LEVEL mutex.
 *   2. Provide a yielding stall_us (or sleep for >= 1 ms waits) at PASSIVE_LEVEL
 *      so multi-ms RPTR polls do not spin KeStallExecutionProcessor.
 *   3. TRANSMITTER_QUERY_DP_ALT (subtype 26) requires Phoenix DMCUB firmware
 *      8.x or newer (dcn_3_1_4_dmcub.bin 0x0800xxxx). */
typedef struct NagiPhxDmubInboxIo {
    void *ctx;
    int (*reg_read32)(void *ctx, uint32_t dmu_seg2_off, uint32_t *out_val);
    int (*reg_write32)(void *ctx, uint32_t dmu_seg2_off, uint32_t val);
    int (*ring_write64)(void *ctx, uint32_t ring_byte_off, const uint8_t cmd[NAGI_PHX_DMUB_RB_CMD_SIZE]);
    int (*ring_read64)(void *ctx, uint32_t ring_byte_off, uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE]);
    void (*stall_us)(void *ctx, uint32_t usec);
} NagiPhxDmubInboxIo;

typedef struct NagiPhxDmubInbox1 {
    uint32_t dmcub_inbox1_base;
    uint32_t cw4_base_29;
    uint32_t size_bytes;
    uint32_t poll_step_us;
    uint32_t poll_timeout_us;
    uint32_t last_wptr;
    uint32_t last_rptr;
    uint32_t initialized;
} NagiPhxDmubInbox1;

typedef struct NagiPhxDmubNotifyClocksCmd {
    uint32_t dispclk_khz;
    uint32_t dppclk_khz;
    uint32_t dcfclk_khz;
    uint32_t dcfclk_deep_sleep_khz;
} NagiPhxDmubNotifyClocksCmd;

typedef struct NagiPhxDmubDigxEncoderCmd {
    uint8_t dig_id;
    uint8_t action;
    uint8_t dig_mode;
    uint8_t lane_num;
    uint32_t pclk_10khz;
    uint8_t bit_per_color;
    uint8_t dp_link_rate_270mhz;
} NagiPhxDmubDigxEncoderCmd;

typedef struct NagiPhxDmubDig1TransmitterCmd {
    uint8_t phy_id;
    uint8_t action;
    uint8_t mode_or_laneset;
    uint8_t lane_num;
    uint32_t symclk_10khz;
    uint8_t hpd_sel;
    uint8_t digfe_sel;
    uint8_t connobj_id;
    uint8_t hpo_instance;
    uint8_t txffe_lane_sel;
    uint8_t skip_phy_ssc_reduction;
} NagiPhxDmubDig1TransmitterCmd;

typedef struct NagiPhxDmubSetPixelClockCmd {
    uint32_t pixclk_100hz;
    uint8_t pll_id;
    uint8_t encoder_obj_id;
    uint8_t encoder_mode;
    uint8_t misc_info;
    uint8_t crtc_id;
    uint8_t deep_color_ratio;
} NagiPhxDmubSetPixelClockCmd;

typedef struct NagiPhxDmubQueryDpAltReply {
    uint8_t phy_id;
    uint8_t is_usb;
    uint8_t is_dp_alt_disable;
    uint8_t is_dp4;
} NagiPhxDmubQueryDpAltReply;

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

#define NAGI_PHX_DML_OUT_EDP        0u
#define NAGI_PHX_DML_OUT_DP         1u
#define NAGI_PHX_DML_MAX_PIPES      2u
#define NAGI_PHX_DML_CRB_TOTAL_KB   1792u
#define NAGI_PHX_DML_MIN_COMPBUF_KB 128u
#define NAGI_PHX_DML_DET_SEG_KB     64u
#define NAGI_PHX_DML_DET_MIN_KB     64u
#define NAGI_PHX_DML_DET_MAX_KB     384u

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
    uint32_t output_type;      /* NAGI_PHX_DML_OUT_EDP (0) or NAGI_PHX_DML_OUT_DP (1) */
} NagiPhxDmlModeIn;

typedef struct NagiPhxDmlPipesIn {
    NagiPhxDmlModeIn modes[NAGI_PHX_DML_MAX_PIPES];
    uint32_t pipe_count;       /* 1..NAGI_PHX_DML_MAX_PIPES */
    uint32_t det_size_kb;      /* 0 => 384 KiB default; else 64 KiB multiple in 64..384 */
} NagiPhxDmlPipesIn;

typedef struct NagiPhxDmlModeOut {
    uint32_t supported;        /* 1 = ModeIsSupported, 0 = rejected */
    uint32_t voltage_level;    /* lowest passing state 0..3 */
    uint32_t dispclk_khz;
    uint32_t dcfclk_khz;
    uint32_t dppclk_khz;
    uint32_t vactive_margin_us;
} NagiPhxDmlModeOut;

typedef struct NagiPhxDmlPipesOut {
    uint32_t supported;        /* 1 = ModeIsSupported + CRB/COMPBUF valid, 0 = rejected */
    uint32_t pipe_count;       /* 1..NAGI_PHX_DML_MAX_PIPES */
    uint32_t voltage_level;    /* lowest passing state 0..3 */
    uint32_t dispclk_khz;
    uint32_t dcfclk_khz;
    uint32_t dppclk_khz;       /* combined max across active pipes */
    uint32_t phyclk_khz;       /* state phyclk_mhz * 1000 */
    uint32_t vactive_margin_us;/* combined min across active pipes */
    uint32_t pipe_dppclk_khz[NAGI_PHX_DML_MAX_PIPES];
    uint32_t det_size_kb[NAGI_PHX_DML_MAX_PIPES];
    uint32_t compbuf_size_kb;
    uint32_t unbounded_req_mode; /* 0 whenever pipe_count > 1 */
} NagiPhxDmlPipesOut;

/* Linux v7.3 DCN 3.1.4 HUBP0/HUBPREQ0/HUBPRET0 RQ + DLG + TTU register field values
 * produced by dml314_rq_dlg_get_rq_reg() and dml314_rq_dlg_get_dlg_reg(). */
typedef struct NagiPhxDmlRqDlgTtu {
    /* RQ (hubp21_program_requestor) */
    uint32_t plane1_base_address;
    uint32_t drq_expansion_mode;
    uint32_t prq_expansion_mode;
    uint32_t mrq_expansion_mode;
    uint32_t crq_expansion_mode;
    uint32_t rq_l_chunk_size;
    uint32_t rq_l_min_chunk_size;
    uint32_t rq_l_meta_chunk_size;
    uint32_t rq_l_min_meta_chunk_size;
    uint32_t rq_l_dpte_group_size;
    uint32_t rq_l_mpte_group_size;
    uint32_t rq_l_swath_height;
    uint32_t rq_l_pte_row_height_linear;
    uint32_t rq_c_chunk_size;
    uint32_t rq_c_min_chunk_size;
    uint32_t rq_c_meta_chunk_size;
    uint32_t rq_c_min_meta_chunk_size;
    uint32_t rq_c_dpte_group_size;
    uint32_t rq_c_swath_height;
    uint32_t rq_c_pte_row_height_linear;

    /* DLG (hubp2_program_deadline + hubp3_program_deadline + hubp2_setup_interdependent) */
    uint32_t refcyc_h_blank_end;
    uint32_t dlg_vblank_end;
    uint32_t min_dst_y_next_start;
    uint32_t refcyc_per_htotal;
    uint32_t refcyc_x_after_scaler;
    uint32_t dst_y_after_scaler;
    uint32_t ref_freq_to_pix_freq;
    uint32_t dst_y_prefetch;
    uint32_t vratio_prefetch;
    uint32_t vratio_prefetch_c;
    uint32_t dst_y_per_vm_vblank;
    uint32_t dst_y_per_row_vblank;
    uint32_t refcyc_per_pte_group_vblank_l;
    uint32_t refcyc_per_pte_group_vblank_c;
    uint32_t refcyc_per_meta_chunk_vblank_l;
    uint32_t refcyc_per_meta_chunk_vblank_c;
    uint32_t dst_y_per_vm_flip;
    uint32_t dst_y_per_row_flip;
    uint32_t refcyc_per_pte_group_flip_l;
    uint32_t refcyc_per_meta_chunk_flip_l;
    uint32_t dst_y_per_pte_row_nom_l;
    uint32_t refcyc_per_pte_group_nom_l;
    uint32_t dst_y_per_pte_row_nom_c;
    uint32_t refcyc_per_pte_group_nom_c;
    uint32_t dst_y_per_meta_row_nom_l;
    uint32_t refcyc_per_meta_chunk_nom_l;
    uint32_t dst_y_per_meta_row_nom_c;
    uint32_t refcyc_per_meta_chunk_nom_c;
    uint32_t refcyc_per_line_delivery_pre_l;
    uint32_t refcyc_per_line_delivery_pre_c;
    uint32_t refcyc_per_line_delivery_l;
    uint32_t refcyc_per_line_delivery_c;
    uint32_t refcyc_per_vm_dmdata;
    uint32_t vready_at_or_after_vsync;

    /* TTU (hubp2_program_deadline + hubp2_setup_interdependent) */
    uint32_t qos_level_low_wm;
    uint32_t qos_level_high_wm;
    uint32_t min_ttu_vblank;
    uint32_t qos_level_flip;
    uint32_t refcyc_per_req_delivery_l;
    uint32_t refcyc_per_req_delivery_pre_l;
    uint32_t qos_level_fixed_l;
    uint32_t qos_ramp_disable_l;
    uint32_t refcyc_per_req_delivery_c;
    uint32_t refcyc_per_req_delivery_pre_c;
    uint32_t qos_level_fixed_c;
    uint32_t qos_ramp_disable_c;
    uint32_t refcyc_per_req_delivery_cur0;
    uint32_t refcyc_per_req_delivery_pre_cur0;
    uint32_t qos_level_fixed_cur0;
    uint32_t qos_ramp_disable_cur0;
    uint32_t refcyc_per_req_delivery_pre_cur1;

    /* OTG global-sync parameters (optc1_program_global_sync). */
    uint32_t vstartup_start;
    uint32_t vupdate_offset;
    uint32_t vupdate_width;
    uint32_t vready_offset;
} NagiPhxDmlRqDlgTtu;

int nagi_phx_dmub_calc_window(const void *fw_blob, uint32_t fw_bytes, NagiPhxDmubWindowInfo *out_info);
NagiPhxDmubState nagi_phx_dmub_classify_hw_state(uint32_t dmub_cntl, uint32_t dmub_scratch0);
int nagi_phx_dmub_inbox1_attach(NagiPhxDmubInbox1 *ring,
                                const NagiPhxDmubInboxIo *io,
                                uint32_t poll_step_us,
                                uint32_t poll_timeout_us);
uint64_t nagi_phx_dmub_inbox1_mc_addr(uint64_t cw4_mc,
                                      const NagiPhxDmubInbox1 *ring);
int nagi_phx_dmub_inbox1_submit(NagiPhxDmubInbox1 *ring,
                                const NagiPhxDmubInboxIo *io,
                                const uint8_t cmd_bytes[NAGI_PHX_DMUB_RB_CMD_SIZE],
                                int wait_with_reply,
                                uint8_t out_reply_bytes[NAGI_PHX_DMUB_RB_CMD_SIZE]);
int nagi_phx_dmub_encode_digx_encoder(const NagiPhxDmubDigxEncoderCmd *in,
                                      uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE]);
int nagi_phx_dmub_encode_dig1_transmitter(const NagiPhxDmubDig1TransmitterCmd *in,
                                          uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE]);
int nagi_phx_dmub_encode_set_pixel_clock(const NagiPhxDmubSetPixelClockCmd *in,
                                         uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE]);
int nagi_phx_dmub_encode_query_dp_alt(uint8_t phy_id,
                                      uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE]);
int nagi_phx_dmub_encode_clk_mgr_notify_clocks(const NagiPhxDmubNotifyClocksCmd *in,
                                               uint8_t out_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE]);
int nagi_phx_dmub_vbios_digx_encoder_control(NagiPhxDmubInbox1 *ring,
                                             const NagiPhxDmubInboxIo *io,
                                             const NagiPhxDmubDigxEncoderCmd *in);
int nagi_phx_dmub_vbios_dig1_transmitter_control(NagiPhxDmubInbox1 *ring,
                                                 const NagiPhxDmubInboxIo *io,
                                                 const NagiPhxDmubDig1TransmitterCmd *in);
int nagi_phx_dmub_vbios_set_pixel_clock(NagiPhxDmubInbox1 *ring,
                                        const NagiPhxDmubInboxIo *io,
                                        const NagiPhxDmubSetPixelClockCmd *in);
int nagi_phx_dmub_vbios_query_dp_alt(NagiPhxDmubInbox1 *ring,
                                     const NagiPhxDmubInboxIo *io,
                                     uint8_t phy_id,
                                     NagiPhxDmubQueryDpAltReply *out_reply);
int nagi_phx_dmub_clk_mgr_notify_clocks(NagiPhxDmubInbox1 *ring,
                                        const NagiPhxDmubInboxIo *io,
                                        const NagiPhxDmubNotifyClocksCmd *in);
size_t nagi_phx_dml314_workspace_size(void);
int nagi_phx_dml314_validate_mode(void *workspace, size_t workspace_bytes,
                                  const NagiPhxDmlModeIn *in_mode,
                                  NagiPhxDmlModeOut *out_result);
int nagi_phx_dml314_calc_rq_dlg_ttu(void *workspace, size_t workspace_bytes,
                                    const NagiPhxDmlModeIn *in_mode,
                                    uint32_t dchub_refclk_khz,
                                    NagiPhxDmlModeOut *out_mode,
                                    NagiPhxDmlRqDlgTtu *out_regs);
int nagi_phx_dml314_validate_pipes(void *workspace, size_t workspace_bytes,
                                   const NagiPhxDmlPipesIn *in_pipes,
                                   NagiPhxDmlPipesOut *out_result);
int nagi_phx_dml314_calc_rq_dlg_ttu_pipes(void *workspace, size_t workspace_bytes,
                                          const NagiPhxDmlPipesIn *in_pipes,
                                          uint32_t dchub_refclk_khz,
                                          NagiPhxDmlPipesOut *out_result,
                                          NagiPhxDmlRqDlgTtu *out_regs);

/* Host model only. One full 64KB_R_X RGB32 plane with GPUVM, no DCC,
 * 384 KiB DET, 256 KiB COMPBUF and a flip at vblank. For 0 degrees use
 * 1600 x 2560 with pitch 1664. For 90 or 270 degrees use 2560 x 1600
 * with pitch 2560. Pass NULL for out_regs to validate only.
 * Set dram_channels to 4 and dram_width_bits to 32 explicitly.
 * A supported mode does not qualify an allocation for scan-out. */
int nagi_phx_dml314_model_rotated_rx(void *workspace, size_t workspace_bytes,
                                    const NagiPhxDmlModeIn *in_mode,
                                    uint32_t dchub_refclk_khz,
                                    NagiPhxDmlModeOut *out_mode,
                                    NagiPhxDmlRqDlgTtu *out_regs);

#ifdef __cplusplus
}
#endif
#endif /* NAGI_PHX_DCN314_API_H */
