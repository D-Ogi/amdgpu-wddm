/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host mocked-MMIO simulation test for DCN 3.1.4 Pipe 1 / OTG 1 dual-display
 * bring-up, retained Pipe 0 compatibility gate, COMPBUF and SMU baseline
 * restore on teardown and rollback, Pipe 1 scanout/pending/scanline readback,
 * multi-source flips, short-HPD CP_IRQ safety, and 2-target inventory / OPM.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "../phoenix_dcn314_dual.h"
#include "../phoenix_dcn314_ext_link.h"
#include "../phoenix_dcn314_dp.h"
#include "../phoenix_dcn314_regs.h"
#include "../display_backend.h"
#include "../display_io.h"
#include "../dpaux.h"
#include "../opm_policy.h"
#include "dcn_2_0_1_sh_mask.h"

#ifndef BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A
#define BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A 0x04FDu
#define BC250_PHX_DCN314_DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL    0x0522u
#endif

static unsigned g_checks = 0u;
static unsigned g_fails = 0u;

#define CHECK(cond, name) do { \
    g_checks++; \
    if (!(cond)) { \
        g_fails++; \
        fprintf(stderr, "FAIL [%s:%d] %s\n", __FILE__, __LINE__, (name)); \
    } \
} while (0)

typedef struct MockAuxHw {
    uint8_t tx_buf[32];
    uint32_t tx_len;
    uint8_t rx_buf[32];
    uint32_t rx_len;
    uint32_t sw_index;
    uint32_t i2c_offset;
} MockAuxHw;

typedef struct MockDualHw {
    uint32_t seg1[0x200];
    uint32_t seg2[0x3000];
    uint32_t seg3[0x600];
    MockAuxHw aux[5];
    uint8_t dpcd[0x1000];
    uint8_t edid[128];

    uint32_t pipe0_writes;
    uint32_t total_mmio_writes;
    uint32_t total_mmio_reads;
    uint32_t domain1_pg_off_writes;
    uint32_t domain1_last_pg_cfg;
    uint32_t compbuf_writes;
    uint32_t compbuf_last_req;
    uint32_t otg1_control_writes;
    uint32_t dp_dto1_enabled;
    uint32_t last_stream_enc_index;
    uint32_t otg1_cleared_while_dp_dto1_on;
    uint32_t otg1_cleared_while_dp_dto1_off;
    uint32_t otg1_cleared_while_stream_blanked;
    uint32_t otg1_ctrl_before_stop;
    uint32_t otg1_ctrl_after_stop;
    uint32_t otg1_writes_before_stop;
    uint32_t otg1_writes_after_stop;
    uint32_t sleep_calls_at_otg1_clear;
    uint32_t sleep_us_at_otg1_clear;
    uint32_t sleep_calls;
    uint32_t sleep_total_us;
    uint32_t stall_calls;
    uint32_t stall_total_us;
    uint32_t smu_calls;
    uint32_t last_smu_disp_khz;
    uint32_t last_smu_dcf_khz;
    uint32_t last_smu_dpp_khz;
    uint32_t smu_cur_disp_khz;
    uint32_t smu_cur_dcf_khz;
    uint32_t smu_cur_dpp_khz;
    uint32_t dmub_tx_calls;
    uint32_t hdcp_dpcd_touches;
    uint32_t dml_last_det_kb;
    uint32_t dml_last_refclk_khz;
    uint32_t compbuf_restored_while_det1_nonzero;

    /* Hardware timing/delay simulation counters. */
    uint32_t otg1_stop_delay_reads;
    uint32_t otg1_stop_reads_left;
    uint32_t hubp1_drain_delay_reads;
    uint32_t hubp1_drain_reads_left;

    /* Concurrent drain/blank race injection hooks. */
    const PHX_DUAL_OPS *c1_ops;
    PHX_EXT_PIPE *c1_pipe;
    uint32_t c1_hook_mode;
    uint32_t c1_target_sleep_idx;
    uint32_t c1_sleep_seen;
    uint32_t c1_read_seen;
    uint32_t c1_injected_count;
    int c1_last_flip_rc;
    int c1_last_blank_rc;
    uint32_t c1_flip_mmio_delta;
    uint32_t c1_blank_mmio_delta;
    uint32_t c1_cntl_after_inject;
    uint32_t c1_cntl_after_blank;

    /* Fault injection toggles for rollback & negative controls. */
    int fail_domain1_pg;
    int fail_det1_err;
    int fail_compbuf_timeout_once;
    int fail_dp_train;
    int fail_dp_unblank;
    int fail_otg1_enable;
    int fail_otg1_stop_stuck;
    int fail_hubp1_drain;
    int fail_dml;
    int fail_smu_underclock;
    int fail_smu_underclock_once;
    int fail_smu_partial_dpp;
    int fail_smu_on_restore;
    int force_usbc_2lane;
    uint8_t irq_vec_201;
} MockDualHw;

static void mock_build_edid_2560x1440(uint8_t out[128])
{
    static const uint8_t hdr[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    uint32_t sum = 0u;
    uint32_t i;

    memset(out, 0, 128u);
    memcpy(out, hdr, 8u);
    out[8] = 0x10u; out[9] = 0xACu;
    out[18] = 1u; out[19] = 4u;
    out[20] = 0xA5u;
    out[21] = 60u; out[22] = 34u;
    out[23] = 0x78u; out[24] = 0x06u;
    /* DTD 1: 2560x1440@60, pclk = 241.50 MHz (24150 * 10 kHz), hblank=160, vblank=41 */
    out[54] = (uint8_t)(24150u & 0xFFu);
    out[55] = (uint8_t)((24150u >> 8) & 0xFFu);
    out[56] = (uint8_t)(2560u & 0xFFu);
    out[57] = (uint8_t)(160u & 0xFFu);
    out[58] = (uint8_t)(((2560u >> 4) & 0xF0u) | ((160u >> 8) & 0x0Fu));
    out[59] = (uint8_t)(1440u & 0xFFu);
    out[60] = (uint8_t)(41u & 0xFFu);
    out[61] = (uint8_t)(((1440u >> 4) & 0xF0u) | ((41u >> 8) & 0x0Fu));
    out[62] = 48u; out[63] = 32u;
    out[64] = 0x35u;
    out[71] = 0x1Eu;
    for (i = 0u; i < 127u; i++) {
        sum += out[i];
    }
    out[127] = (uint8_t)((0x100u - (sum & 0xFFu)) & 0xFFu);
}

static void mock_fill_dml_pipe_regs(NagiPhxDmlRqDlgTtu *r)
{
    memset(r, 0, sizeof(*r));
    r->rq_l_chunk_size = 2u;
    r->rq_l_min_chunk_size = 1u;
    r->rq_l_meta_chunk_size = 0u;
    r->rq_l_min_meta_chunk_size = 0u;
    r->rq_l_dpte_group_size = 1u;
    r->rq_l_swath_height = 4u;
    r->rq_l_pte_row_height_linear = 4u;
    r->refcyc_h_blank_end = 1200u;
    r->dlg_vblank_end = 38u;
    r->min_dst_y_next_start = 16u;
    r->refcyc_per_htotal = 4096u;
    r->refcyc_x_after_scaler = 64u;
    r->dst_y_after_scaler = 2u;
    r->ref_freq_to_pix_freq = 1024u;
    r->dst_y_prefetch = 20u;
    r->dst_y_per_vm_vblank = 4u;
    r->dst_y_per_row_vblank = 4u;
    r->dst_y_per_vm_flip = 4u;
    r->dst_y_per_row_flip = 4u;
    r->refcyc_per_pte_group_vblank_l = 512u;
    r->refcyc_per_pte_group_flip_l = 512u;
    r->dst_y_per_pte_row_nom_l = 8u;
    r->refcyc_per_pte_group_nom_l = 256u;
    r->refcyc_per_line_delivery_pre_l = 128u;
    r->refcyc_per_line_delivery_l = 128u;
    r->vratio_prefetch = 1024u;
    r->vready_at_or_after_vsync = 1u;
    r->vstartup_start = 41u;
    r->vupdate_offset = 10u;
    r->vupdate_width = 4u;
    r->vready_offset = 6u;
    r->qos_level_low_wm = 100u;
    r->qos_level_high_wm = 200u;
    r->min_ttu_vblank = 300u;
    r->qos_level_flip = 50u;
    r->refcyc_per_req_delivery_l = 64u;
    r->refcyc_per_req_delivery_pre_l = 64u;
}

static void mock_seed_pipe0_compat(MockDualHw *hw)
{
    NagiPhxDmlRqDlgTtu r0;
    BC250_PHX_DCN314_RQ_DLG_TTU_IN in;
    BC250_PHX_DCN314_RQ_DLG_TTU_REGS enc;

    mock_fill_dml_pipe_regs(&r0);
    memset(&in, 0, sizeof(in));
    in.RqLChunkSize = r0.rq_l_chunk_size;
    in.RqLMinChunkSize = r0.rq_l_min_chunk_size;
    in.RqLSwathHeight = r0.rq_l_swath_height;
    in.RqLPteRowHeightLinear = r0.rq_l_pte_row_height_linear;
    in.RefcycPerHtotal = r0.refcyc_per_htotal;
    in.RefFreqToPixFreq = r0.ref_freq_to_pix_freq;
    in.DstYPrefetch = r0.dst_y_prefetch;
    in.VratioPrefetch = r0.vratio_prefetch;
    in.RefcycPerLineDeliveryL = r0.refcyc_per_line_delivery_l;
    in.VreadyAtOrAfterVsync = r0.vready_at_or_after_vsync;
    in.MinTtuVblank = r0.min_ttu_vblank;
    in.RefcycPerReqDeliveryL = r0.refcyc_per_req_delivery_l;
    in.RefcycPerReqDeliveryPreL = r0.refcyc_per_req_delivery_pre_l;
    CHECK(Bc250PhxDcn314EncodeRqDlgTtu(&in, &enc) == 1, "MOCK_SEED_PIPE0_ENCODE_OK");

    hw->seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL] = BC250_PHX_DCN314_DCHUBP_CNTL_VREADY_AFTER_VSYNC;
    hw->seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG] = enc.ReqSizeConfig;
    hw->seg2[BC250_PHX_DCN314_HUBPREQ0_REF_FREQ_TO_PIX_FREQ] = enc.RefFreqToPixFreq;
    hw->seg2[BC250_PHX_DCN314_HUBPREQ0_DCN_GLOBAL_TTU_CNTL] = enc.GlobalTtuCntl;
    hw->seg2[BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL0] = enc.Surf0TtuCntl0;
    hw->seg2[BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM] = r0.vstartup_start;
    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL] = 0u;
    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A] = 0x200u;
    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A] = 0x400u;
    hw->seg1[BC250_PHX_DCN314_DPPCLK0_DTO_PARAM] = (0xFFu << 16u) | 0xFFu;
}

static void mock_hw_init(MockDualHw *hw, uint32_t liveDet0)
{
    uint32_t k;
    memset(hw, 0, sizeof(*hw));
    mock_build_edid_2560x1440(hw->edid);
    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        hw->seg2[BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE] = 1u;
    }
    /* Live eDP Pipe 0 / OTG 0 baseline state (must never be modified). */
    hw->seg1[BC250_PHX_DCN314_DPPCLK_DTO_CTRL] = 0x00000003u; /* Pipe 0 DTO enabled */
    hw->seg1[BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV] = 0x00000006u; /* Pipe 0 K1=0, K2=3 */
    hw->seg2[BC250_PHX_DCN314_HUBP0_DCSURF_ADDR_CONFIG] = 0x00010042u;
    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL] =
        (liveDet0 & 0x7u) | ((liveDet0 & 0x7u) << BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT);
    /* Start COMPBUF at 24 so liveDet0=3 requires shrinking to 22 (28-6) and restoring to 24! */
    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] =
        24u | (24u << BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT);
    hw->seg2[BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE] =
        (2u << BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT); /* DOMAIN1 initially OFF */
    hw->seg2[BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5] = (1u << 12u); /* eDP AUX0 bit 12 */
    hw->seg3[BC250_PHX_DCN314_MPCC0_STATUS + BC250_PHX_DCN314_MPCC_STRIDE] =
        BC250_PHX_DCN314_MPCC_STATUS_IDLE_MASK;
    mock_seed_pipe0_compat(hw);

    /* DPCD sink defaults (DP 1.4, HBR2 4-lane, TPS3/TPS4, D0 power state). */
    hw->dpcd[PHX_DPCD_REV] = 0x14u;
    hw->dpcd[PHX_DPCD_REV + 1u] = PHX_DP_RATE_HBR2;
    hw->dpcd[PHX_DPCD_REV + 2u] = 0xC4u; /* 4 lanes + enhanced frame + TPS3 */
    hw->dpcd[PHX_DPCD_REV + 3u] = 0x80u; /* TPS4 */
    hw->dpcd[PHX_DPCD_REV + 14u] = 0x00u;
    hw->dpcd[PHX_DPCD_SINK_COUNT] = 0x01u;
    hw->dpcd[PHX_DPCD_LANE0_1_STATUS] = 0x77u; /* CR + EQ + sym locked on lanes 0..1 */
    hw->dpcd[PHX_DPCD_LANE0_1_STATUS + 1u] = 0x77u; /* CR + EQ + sym locked on lanes 2..3 */
    hw->dpcd[PHX_DPCD_LANE_ALIGN_STATUS_UPDATED] = 0x01u; /* interlane aligned */
    hw->dpcd[PHX_DPCD_SET_POWER] = 0x01u; /* D0 */
}

static int mock_is_pipe0_seg2(uint32_t off)
{
    if (off == BC250_PHX_DCN314_DOMAIN0_PG_CONFIG ||
        off == BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_HUBP0_DCSURF_SURFACE_CONFIG &&
        off < (BC250_PHX_DCN314_HUBP0_DCSURF_SURFACE_CONFIG + BC250_PHX_DCN314_HUBP_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DPP_TOP0_DPP_CONTROL &&
        off < (BC250_PHX_DCN314_DPP_TOP0_DPP_CONTROL + BC250_PHX_DCN314_DPP_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_FMT0_FMT_BIT_DEPTH_CONTROL &&
        off < (BC250_PHX_DCN314_FMT0_FMT_BIT_DEPTH_CONTROL + BC250_PHX_DCN314_OPP_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL &&
        off < (BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL + BC250_PHX_DCN314_ODM_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_OTG0_H_TOTAL &&
        off < (BC250_PHX_DCN314_OTG0_H_TOTAL + BC250_PHX_DCN314_OTG_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DIG0_DIG_FE_CNTL &&
        off < (BC250_PHX_DCN314_DIG0_DIG_FE_CNTL + BC250_PHX_DCN314_DIG_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL &&
        off < (BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + BC250_PHX_DCN314_AUX_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DC_GPIO_DDC1_MASK &&
        off < (BC250_PHX_DCN314_DC_GPIO_DDC1_MASK + BC250_PHX_DCN314_DDC_GPIO_STRIDE)) {
        return 1;
    }
    return 0;
}

static int mock_read_seg1(void *ctx, uint32_t off, uint32_t *out)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    if (off >= 0x200u) return -1;
    hw->total_mmio_reads++;
    *out = hw->seg1[off];
    return 0;
}

static int mock_write_seg1(void *ctx, uint32_t off, uint32_t val)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    if (off >= 0x200u) return -1;
    hw->total_mmio_writes++;
    if (off == BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL ||
        off == BC250_PHX_DCN314_DP_DTO0_PHASE ||
        off == BC250_PHX_DCN314_DP_DTO0_MODULO ||
        off == BC250_PHX_DCN314_DPPCLK0_DTO_PARAM) {
        hw->pipe0_writes++;
    }
    if (off == BC250_PHX_DCN314_DPPCLK_DTO_CTRL &&
        ((val ^ hw->seg1[off]) & 0x0Fu) != 0u) {
        hw->pipe0_writes++;
    }
    if (off == BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV &&
        ((val ^ hw->seg1[off]) & 0x07u) != 0u) {
        hw->pipe0_writes++;
    }
    if (off == (BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + BC250_PHX_DCN314_DCCG_OTG_STRIDE)) {
        hw->dp_dto1_enabled = ((val & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u) ? 1u : 0u;
    }
    hw->seg1[off] = val;
    return 0;
}

static uint8_t mock_dpcd_read_byte(const MockDualHw *hw, uint32_t ra)
{
    uint8_t lanes = hw->dpcd[PHX_DPCD_LANE_COUNT_SET] & 0x1Fu;
    uint8_t pat = hw->dpcd[PHX_DPCD_TRAINING_PATTERN_SET] & 0x0Fu;
    uint8_t st0 = 0u;
    uint8_t st1 = 0u;
    uint8_t align = 0u;

    if (lanes == 0u || lanes > 4u) {
        lanes = 4u;
    }
    if (hw->fail_dp_train == 0) {
        uint8_t nib = (pat == 1u) ? 0x01u : 0x07u;
        if (lanes >= 1u) st0 |= nib;
        if (lanes >= 2u) st0 |= (uint8_t)(nib << 4u);
        if (lanes >= 3u) st1 |= nib;
        if (lanes >= 4u) st1 |= (uint8_t)(nib << 4u);
        align = (pat == 1u) ? 0x00u : 0x01u;
    }

    if (ra == PHX_DPCD_SINK_COUNT || ra == PHX_DPCD_SINK_COUNT_ESI) {
        return hw->dpcd[PHX_DPCD_SINK_COUNT];
    }
    if (ra == PHX_DPCD_DEVICE_SERVICE_IRQ_VECTOR || ra == PHX_DPCD_DEVICE_SERVICE_IRQ_ESI0) {
        return hw->irq_vec_201;
    }
    if (ra == PHX_DPCD_LANE0_1_STATUS || ra == (PHX_DPCD_SINK_COUNT_ESI + 10u)) {
        return st0;
    }
    if (ra == (PHX_DPCD_LANE0_1_STATUS + 1u) || ra == (PHX_DPCD_SINK_COUNT_ESI + 11u)) {
        return st1;
    }
    if (ra == PHX_DPCD_LANE_ALIGN_STATUS_UPDATED || ra == (PHX_DPCD_SINK_COUNT_ESI + 12u)) {
        return align;
    }
    if (ra < sizeof(hw->dpcd)) {
        return hw->dpcd[ra];
    }
    return 0u;
}

static void mock_aux_execute_tx(MockDualHw *hw, uint32_t eng)
{
    MockAuxHw *a = &hw->aux[eng];
    uint32_t base = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + eng * BC250_PHX_DCN314_AUX_STRIDE;
    uint32_t hdr, cmd, addr, len, i;

    a->rx_len = 0u;
    if (a->tx_len < 3u) {
        hw->seg2[base + 4u] = DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK;
        return;
    }
    hdr = ((uint32_t)a->tx_buf[0] << 16u) | ((uint32_t)a->tx_buf[1] << 8u) | (uint32_t)a->tx_buf[2];
    cmd = (hdr >> 20u) & 0x0Fu;
    addr = hdr & 0xFFFFFu;
    len = (a->tx_len >= 4u) ? ((uint32_t)a->tx_buf[3] + 1u) : 0u;

    if ((cmd == 0x9u || cmd == 0x8u) && len > 0u &&
        addr <= PHX_DPCD_HDCP_RANGE_END && (addr + len - 1u) >= PHX_DPCD_HDCP_RANGE_START) {
        hw->hdcp_dpcd_touches++;
        a->rx_buf[0] = 0x10u; /* AUX_NACK */
        a->rx_len = 1u;
        hw->seg2[base + 4u] = DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK |
                              Bc250DispField(DP_AUX0_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT_MASK, a->rx_len);
        return;
    }

    a->rx_buf[0] = 0x00u; /* AUX_ACK */
    a->rx_len = 1u;

    if (cmd == 0x9u) { /* Native DPCD read */
        if (addr >= PHX_DPCD_LTTPR_REV && addr <= (PHX_DPCD_LTTPR_REV + 0xFFu)) {
            /* No LTTPR present: NACK 0xF0000 probe cleanly. */
            a->rx_buf[0] = 0x10u;
            a->rx_len = 1u;
        } else {
            for (i = 0u; i < len && (1u + i) < sizeof(a->rx_buf); i++) {
                a->rx_buf[a->rx_len++] = mock_dpcd_read_byte(hw, addr + i);
            }
        }
    } else if (cmd == 0x8u) { /* Native DPCD write */
        for (i = 0u; i < len && (4u + i) < a->tx_len; i++) {
            uint32_t wa = addr + i;
            if (wa == PHX_DPCD_DEVICE_SERVICE_IRQ_VECTOR ||
                wa == PHX_DPCD_DEVICE_SERVICE_IRQ_ESI0) {
                hw->irq_vec_201 &= (uint8_t)(~a->tx_buf[4u + i]);
            } else if (wa < sizeof(hw->dpcd)) {
                hw->dpcd[wa] = a->tx_buf[4u + i];
            }
        }
    } else if ((cmd & 0x8u) == 0u) { /* I2C-over-AUX for EDID */
        uint32_t isRead = (cmd & 0x1u);
        if (!isRead && addr == 0x50u && a->tx_len >= 5u) {
            a->i2c_offset = a->tx_buf[4];
        } else if (isRead && addr == 0x50u) {
            for (i = 0u; i < len && (1u + i) < sizeof(a->rx_buf); i++) {
                uint32_t pos = a->i2c_offset + i;
                a->rx_buf[a->rx_len++] = (pos < sizeof(hw->edid)) ? hw->edid[pos] : 0u;
            }
            a->i2c_offset += len;
        }
    }

    hw->seg2[base + 4u] = DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK |
                          Bc250DispField(DP_AUX0_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT_MASK, a->rx_len);
}

static void mock_c1_inject_flip(MockDualHw *hw, uint64_t addr)
{
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t wBefore = hw->total_mmio_writes;
    uint32_t rBefore = hw->total_mmio_reads;

    hw->c1_last_flip_rc = PhxDualFlipPipe1(hw->c1_ops, hw->c1_pipe, addr, 2560u * 4u, 0);
    hw->c1_flip_mmio_delta = (hw->total_mmio_writes - wBefore) + (hw->total_mmio_reads - rBefore);
    hw->c1_cntl_after_inject = hw->seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff];
    hw->c1_injected_count++;
}

static void mock_c1_inject_blank(MockDualHw *hw, int blank)
{
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t wBefore = hw->total_mmio_writes;

    hw->c1_last_blank_rc = PhxDualSetBlankPipe1(hw->c1_ops, hw->c1_pipe, blank);
    hw->c1_blank_mmio_delta = hw->total_mmio_writes - wBefore;
    hw->c1_cntl_after_blank = hw->seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff];
}

static int mock_read_seg2(void *ctx, uint32_t off, uint32_t *out)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    uint32_t k;
    if (off >= 0x3000u) return -1;
    hw->total_mmio_reads++;
    if (off == (BC250_PHX_DCN314_OTG0_CONTROL + BC250_PHX_DCN314_OTG_STRIDE)) {
        uint32_t cur = hw->seg2[off];
        if ((cur & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) == 0u &&
            (cur & BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK) != 0u &&
            hw->dp_dto1_enabled != 0u &&
            hw->fail_otg1_stop_stuck == 0) {
            if (hw->otg1_stop_reads_left > 0u) {
                hw->otg1_stop_reads_left--;
            } else {
                cur &= ~BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
                hw->seg2[off] = cur;
                hw->otg1_ctrl_after_stop = cur;
            }
        }
        *out = cur;
        return 0;
    }
    if (off == (BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + BC250_PHX_DCN314_HUBP_STRIDE)) {
        const uint32_t drainMask = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                                   BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
        uint32_t cur;
        if (hw->c1_hook_mode == 1u && hw->c1_read_seen == 0u) {
            hw->c1_read_seen++;
            hw->c1_hook_mode = 0u;
            mock_c1_inject_flip(hw, 0x8041000000ULL);
        }
        cur = hw->seg2[off];
        if ((cur & drainMask) == drainMask &&
            (cur & BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) == 0u &&
            !hw->fail_hubp1_drain) {
            if (hw->hubp1_drain_reads_left > 0u) {
                hw->hubp1_drain_reads_left--;
            } else {
                cur |= BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ;
                hw->seg2[off] = cur;
                if (hw->c1_hook_mode == 3u) {
                    hw->c1_hook_mode = 0u;
                    mock_c1_inject_flip(hw, 0x8045000000ULL);
                    cur = hw->seg2[off];
                }
            }
        }
        *out = cur;
        return 0;
    }
    for (k = 0u; k < BC250_PHX_DCN314_DIG_COUNT; k++) {
        uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + k * BC250_PHX_DCN314_DIG_STRIDE;
        uint32_t fifoReg = BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + k * BC250_PHX_DCN314_DIG_STRIDE;
        if (off == vidReg &&
            (hw->seg2[vidReg] & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) == 0u &&
            (hw->seg2[vidReg] & BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK) != 0u) {
            hw->seg2[vidReg] &= ~BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
        }
        if (off == fifoReg) {
            if ((hw->seg2[fifoReg] & BC250_PHX_DCN314_DIG_FIFO_RESET_MASK) != 0u) {
                hw->seg2[fifoReg] |= BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            } else {
                hw->seg2[fifoReg] &= ~BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            }
        }
    }
    for (k = 0u; k < 5u; k++) {
        uint32_t base = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE;
        if (off == base + 6u) {
            MockAuxHw *a = &hw->aux[k];
            uint32_t cur = hw->seg2[off];
            if ((cur & DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_RW_MASK) != 0u) {
                uint8_t b = (a->sw_index < a->rx_len) ? a->rx_buf[a->sw_index++] : 0u;
                *out = (cur & ~DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK) |
                       Bc250DispField(DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK, b);
            } else {
                *out = cur;
            }
            return 0;
        }
    }
    *out = hw->seg2[off];
    return 0;
}

static int mock_write_seg2(void *ctx, uint32_t off, uint32_t val)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    uint32_t k;
    if (off >= 0x3000u) return -1;
    hw->total_mmio_writes++;
    if (mock_is_pipe0_seg2(off)) {
        hw->pipe0_writes++;
    }
    if (off == BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5 &&
        ((val ^ hw->seg2[off]) & (1u << 12u)) != 0u) {
        hw->pipe0_writes++;
    }
    if (off == BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL) {
        uint32_t curSize = (hw->seg2[off] & BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
                           BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT;
        uint32_t reqSize = val & BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_MASK;
        uint32_t det1Cur = (hw->seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] &
                            BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_MASK) >>
                           BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT;
        hw->compbuf_writes++;
        hw->compbuf_last_req = reqSize;
        if (reqSize > curSize && det1Cur != 0u) {
            hw->compbuf_restored_while_det1_nonzero++;
        }
        if (hw->fail_compbuf_timeout_once && hw->compbuf_writes == 1u) {
            /* Write COMPBUF_SIZE request but leave COMPBUF_SIZE_CURRENT stuck so poll times out. */
            uint32_t stuckCur = (curSize > 1u) ? (curSize - 1u) : curSize;
            hw->seg2[off] = (val & ~BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) |
                            (stuckCur << BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT);
            return 0;
        }
        hw->seg2[off] = (val & ~BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) |
                        (reqSize << BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT);
        return 0;
    }
    /* Realistic OTG1_CONTROL hardware model: bit 0 (MASTER_EN) is RW,
     * bit 16 (CUR_MASTER_EN) is RO hardware status driven by live DP_DTO1. */
    if (off == (BC250_PHX_DCN314_OTG0_CONTROL + BC250_PHX_DCN314_OTG_STRIDE)) {
        uint32_t prevFull = hw->seg2[off];
        uint32_t prevCur = prevFull & BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
        uint32_t nextVal = val & ~BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
        int isClear = ((val & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) == 0u) ? 1 : 0;
        if (isClear) {
            hw->otg1_ctrl_before_stop = prevFull;
            hw->otg1_writes_before_stop = hw->otg1_control_writes;
            hw->sleep_calls_at_otg1_clear = hw->sleep_calls;
            hw->sleep_us_at_otg1_clear = hw->sleep_total_us;
        }
        hw->otg1_control_writes++;
        if (!isClear) {
            hw->otg1_stop_reads_left = 0u;
            if (!hw->fail_otg1_enable && hw->dp_dto1_enabled != 0u) {
                nextVal |= BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
            } else {
                nextVal |= prevCur;
            }
        } else {
            uint32_t se = (hw->last_stream_enc_index != 0u) ? hw->last_stream_enc_index : 1u;
            uint32_t seOff = se * BC250_PHX_DCN314_DIG_STRIDE;
            uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + seOff;
            uint32_t fifoReg = BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + seOff;
            if (hw->dp_dto1_enabled != 0u) {
                hw->otg1_cleared_while_dp_dto1_on++;
            } else {
                hw->otg1_cleared_while_dp_dto1_off++;
            }
            if ((hw->seg2[vidReg] & (BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK |
                                     BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK)) == 0u &&
                (hw->seg2[fifoReg] & BC250_PHX_DCN314_DIG_FIFO_ENABLE_MASK) == 0u) {
                hw->otg1_cleared_while_stream_blanked++;
            }
            if (hw->fail_otg1_stop_stuck > 1) {
                nextVal |= BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
            } else if (prevCur != 0u) {
                if (hw->dp_dto1_enabled == 0u || hw->fail_otg1_stop_stuck != 0) {
                    nextVal |= BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
                } else if (hw->otg1_stop_delay_reads > 0u) {
                    nextVal |= BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
                    hw->otg1_stop_reads_left = hw->otg1_stop_delay_reads;
                }
            }
        }
        hw->seg2[off] = nextVal;
        if (isClear) {
            hw->otg1_ctrl_after_stop = nextVal;
            hw->otg1_writes_after_stop = hw->otg1_control_writes;
        }
        return 0;
    }
    /* Realistic HUBP1_DCHUBP_CNTL drain status model: bit 1 (NO_OUTSTANDING_REQ) is RO. */
    if (off == (BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + BC250_PHX_DCN314_HUBP_STRIDE)) {
        const uint32_t drainMask = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                                   BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
        uint32_t nextVal = val & ~BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ;
        if ((val & drainMask) == drainMask) {
            if (!hw->fail_hubp1_drain) {
                if (hw->hubp1_drain_delay_reads == 0u) {
                    nextVal |= BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ;
                    hw->hubp1_drain_reads_left = 0u;
                } else {
                    hw->hubp1_drain_reads_left = hw->hubp1_drain_delay_reads;
                }
            }
        } else {
            hw->hubp1_drain_reads_left = 0u;
        }
        hw->seg2[off] = nextVal;
        return 0;
    }
    /* Fault injection for DP stream unblank (ENABLE 0 -> 1) directly on real PhxExtLinkEnable. */
    for (k = 0u; k < BC250_PHX_DCN314_DIG_COUNT; k++) {
        uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + k * BC250_PHX_DCN314_DIG_STRIDE;
        if (off == vidReg) {
            if (k > 0u) {
                hw->last_stream_enc_index = k;
            }
            if (hw->fail_dp_unblank != 0 &&
                (val & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) != 0u &&
                (hw->seg2[off] & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) == 0u) {
                return -1;
            }
        }
    }
    hw->seg2[off] = val;

    /* Simulate DOMAIN1 PG status transition. */
    if (off == (BC250_PHX_DCN314_DOMAIN0_PG_CONFIG + BC250_PHX_DCN314_DOMAIN_PG_STRIDE)) {
        uint32_t stReg = BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE;
        hw->domain1_last_pg_cfg = val;
        if ((val & BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) != 0u) {
            hw->domain1_pg_off_writes++;
            hw->seg2[stReg] = (2u << BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT);
        } else if (!hw->fail_domain1_pg) {
            hw->seg2[stReg] = 0u;
        }
    }
    if (off == BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL) {
        uint32_t reqDet = val & BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_MASK;
        hw->seg2[off] = reqDet | (reqDet << BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT);
        if (hw->fail_det1_err && reqDet != 0u) {
            hw->seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] |=
                BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CONFIG_ERROR_MASK;
        }
    }
    /* Simulate DIG FIFO reset done & DP_VID_STREAM_STATUS latching on ENABLE=1. */
    for (k = 0u; k < BC250_PHX_DCN314_DIG_COUNT; k++) {
        uint32_t fifoReg = BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + k * BC250_PHX_DCN314_DIG_STRIDE;
        uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + k * BC250_PHX_DCN314_DIG_STRIDE;
        if (off == fifoReg) {
            if ((val & BC250_PHX_DCN314_DIG_FIFO_RESET_MASK) != 0u) {
                hw->seg2[off] |= BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            } else {
                hw->seg2[off] &= ~BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            }
        }
        if (off == vidReg && (val & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) != 0u) {
            hw->seg2[off] |= BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
        }
    }
    /* Simulate AUX1..4 engines. */
    for (k = 0u; k < 5u; k++) {
        uint32_t base = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE;
        if (off == base + 2u) {
            if ((val & DP_AUX0_AUX_ARB_CONTROL__AUX_SW_USE_AUX_REG_REQ_MASK) != 0u) {
                hw->seg2[off] = (val & ~DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK) |
                                Bc250DispField(DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK, 1ul);
            } else if ((val & DP_AUX0_AUX_ARB_CONTROL__AUX_SW_DONE_USING_AUX_REG_MASK) != 0u) {
                hw->seg2[off] = 0u;
            }
        } else if (off == base + 3u && (val & DP_AUX0_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK_MASK) != 0u) {
            hw->seg2[base + 4u] &= ~DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK;
        } else if (off == base + 6u) {
            MockAuxHw *a = &hw->aux[k];
            if ((val & DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_RW_MASK) != 0u) {
                a->sw_index = (uint32_t)Bc250DispGet(val, DP_AUX0_AUX_SW_DATA__AUX_SW_INDEX_MASK);
            } else {
                if ((val & DP_AUX0_AUX_SW_DATA__AUX_SW_AUTOINCREMENT_DISABLE_MASK) != 0u) {
                    a->tx_len = 0u;
                    a->sw_index = 0u;
                }
                if (a->tx_len < sizeof(a->tx_buf)) {
                    a->tx_buf[a->tx_len++] = (uint8_t)Bc250DispGet(val, DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK);
                }
            }
        } else if (off == base + 1u && (val & DP_AUX0_AUX_SW_CONTROL__AUX_SW_GO_MASK) != 0u) {
            mock_aux_execute_tx(hw, k);
        }
    }
    return 0;
}

static int mock_read_seg3(void *ctx, uint32_t off, uint32_t *out)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    if (off >= 0x600u) return -1;
    hw->total_mmio_reads++;
    *out = hw->seg3[off];
    return 0;
}

static int mock_write_seg3(void *ctx, uint32_t off, uint32_t val)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    if (off >= 0x600u) return -1;
    hw->total_mmio_writes++;
    if (off < BC250_PHX_DCN314_MPCC_STRIDE || off == BC250_PHX_DCN314_MPC_OUT0_MUX) {
        hw->pipe0_writes++;
    }
    hw->seg3[off] = val;
    return 0;
}

static void mock_stall(void *ctx, uint32_t usec)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    if (hw != NULL) {
        hw->stall_calls++;
        hw->stall_total_us += usec;
    }
}

static void mock_sleep_us(void *ctx, uint32_t usec)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    if (hw != NULL) {
        hw->sleep_calls++;
        hw->sleep_total_us += usec;
        if (hw->c1_hook_mode == 2u) {
            uint32_t idx = hw->c1_sleep_seen++;
            if (idx == hw->c1_target_sleep_idx) {
                hw->c1_hook_mode = 0u;
                mock_c1_inject_flip(hw, 0x8042000000ULL + ((uint64_t)idx << 20u));
            }
        } else if (hw->c1_hook_mode == 4u) {
            hw->c1_hook_mode = 0u;
            mock_c1_inject_blank(hw, 1);
            mock_c1_inject_flip(hw, 0x8046000000ULL);
        } else if (hw->c1_hook_mode == 5u) {
            hw->c1_hook_mode = 0u;
            mock_c1_inject_flip(hw, 0x8047000000ULL);
            mock_c1_inject_blank(hw, 1);
        } else if (hw->c1_hook_mode == 6u) {
            hw->c1_hook_mode = 0u;
            mock_c1_inject_blank(hw, 0);
        }
    }
}

static int mock_smu_clocks(void *ctx,
                           uint32_t disp,
                           uint32_t dcf,
                           uint32_t dpp,
                           uint32_t *outDisp,
                           uint32_t *outDcf,
                           uint32_t *outDpp)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    hw->smu_calls++;
    if (hw->fail_smu_on_restore && hw->smu_calls > 1u) {
        return -1;
    }
    if (hw->fail_smu_partial_dpp && hw->smu_calls == 1u) {
        /* DCFCLK (0x07) and DISPCLK (0x04) succeed, then DPPCLK (0x06) fails. */
        hw->smu_cur_dcf_khz = dcf;
        hw->smu_cur_disp_khz = disp;
        return -1;
    }
    hw->last_smu_disp_khz = disp;
    hw->last_smu_dcf_khz = dcf;
    hw->last_smu_dpp_khz = dpp;
    hw->smu_cur_disp_khz = disp;
    hw->smu_cur_dcf_khz = dcf;
    *outDisp = Bc250PhxDcn314KhzToMhzCeil(disp) * 1000u;
    *outDcf = Bc250PhxDcn314KhzToMhzCeil(dcf) * 1000u;
    if (hw->fail_smu_underclock || (hw->fail_smu_underclock_once && hw->smu_calls == 1u)) {
        *outDpp = dpp / 2u;
        hw->smu_cur_dpp_khz = *outDpp;
    } else {
        *outDpp = Bc250PhxDcn314KhzToMhzCeil(dpp) * 1000u;
        hw->smu_cur_dpp_khz = dpp;
    }
    return 0;
}

static int mock_dml_calc_pipes(void *ctx,
                               const NagiPhxDmlPipesIn *in,
                               PHX_DCHUB_REFCLK_KHZ refclk,
                               NagiPhxDmlPipesOut *out,
                               NagiPhxDmlRqDlgTtu *outPipeRegs)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    hw->dml_last_det_kb = in->det_size_kb;
    hw->dml_last_refclk_khz = refclk.Khz;
    memset(out, 0, sizeof(*out));
    if (hw->fail_dml || in->pipe_count == 0u || in->pipe_count > 2u || in->det_size_kb == 0u ||
        refclk.Khz < 10000u || refclk.Khz > 100000u) {
        return -1;
    }
    out->supported = 1u;
    out->pipe_count = in->pipe_count;
    out->voltage_level = 0u;
    if (in->pipe_count == 1u) {
        out->dispclk_khz = 660000u;
        out->dcfclk_khz = 400000u;
        out->dppclk_khz = 700000u;
        out->pipe_dppclk_khz[0] = 700000u;
        out->det_size_kb[0] = in->det_size_kb;
        out->compbuf_size_kb = NAGI_PHX_DML_CRB_TOTAL_KB - in->det_size_kb;
        mock_fill_dml_pipe_regs(&outPipeRegs[0]);
        return 0;
    }
    out->dispclk_khz = 708515u;
    out->dcfclk_khz = 500000u;
    out->dppclk_khz = 708515u;
    out->phyclk_khz = 810000u;
    /* Intentionally set pipe 0 calculated DPPCLK ~1 MHz higher than aggregate dppclk_khz
     * to verify PhxDualComputeSmuDppclkKhz floors SMU DPPCLK cleanly. */
    out->pipe_dppclk_khz[0] = 709502u;
    out->pipe_dppclk_khz[1] = 243258u;
    out->det_size_kb[0] = in->det_size_kb;
    out->det_size_kb[1] = in->det_size_kb;
    out->compbuf_size_kb = NAGI_PHX_DML_CRB_TOTAL_KB - (2u * in->det_size_kb);
    out->unbounded_req_mode = 0u;
    mock_fill_dml_pipe_regs(&outPipeRegs[0]);
    mock_fill_dml_pipe_regs(&outPipeRegs[1]);
    return 0;
}

static int mock_dmub_tx(void *ctx, const NagiPhxDmubDig1TransmitterCmd *cmd)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    (void)cmd;
    hw->dmub_tx_calls++;
    return 0;
}

static int mock_dmub_dp_alt(void *ctx, uint8_t phyId, NagiPhxDmubQueryDpAltReply *reply)
{
    MockDualHw *hw = (MockDualHw *)ctx;
    memset(reply, 0, sizeof(*reply));
    reply->phy_id = phyId;
    reply->is_usb = hw->force_usbc_2lane ? 1u : 0u;
    reply->is_dp_alt_disable = 0u;
    reply->is_dp4 = hw->force_usbc_2lane ? 0u : 1u;
    return 0;
}

static void build_ops(MockDualHw *hw, PHX_DUAL_OPS *ops)
{
    memset(ops, 0, sizeof(*ops));
    ops->Ctx = hw;
    ops->ReadSeg1 = mock_read_seg1;
    ops->WriteSeg1 = mock_write_seg1;
    ops->ReadSeg2 = mock_read_seg2;
    ops->WriteSeg2 = mock_write_seg2;
    ops->ReadSeg3 = mock_read_seg3;
    ops->WriteSeg3 = mock_write_seg3;
    ops->StallUs = mock_stall;
    ops->SmuSetClocks = mock_smu_clocks;
    ops->DmlCalcPipesRegs = mock_dml_calc_pipes;
    ops->LinkOps.Ctx = hw;
    ops->LinkOps.ReadSeg1 = mock_read_seg1;
    ops->LinkOps.WriteSeg1 = mock_write_seg1;
    ops->LinkOps.ReadSeg2 = mock_read_seg2;
    ops->LinkOps.WriteSeg2 = mock_write_seg2;
    ops->LinkOps.StallUs = mock_stall;
    ops->LinkOps.SleepUs = mock_sleep_us;
    ops->LinkOps.DmubDig1Transmitter = mock_dmub_tx;
    ops->LinkOps.DmubQueryDpAlt = mock_dmub_dp_alt;
    ops->LinkProbe = PhxExtLinkProbe;
    ops->LinkEnable = PhxExtLinkEnable;
    ops->LinkDisable = PhxExtLinkDisable;
    ops->LinkHandleHpd = PhxExtLinkHandleHpd;
}

static void build_caps_and_req(PHX_ROUTE_CAPS *caps, PHX_EXT_PIPE *pipe, PHX_DUAL_BRINGUP_REQ *req, uint32_t liveDet0)
{
    PHX_ROUTE_DESC edp;

    memset(caps, 0, sizeof(*caps));
    caps->Pipes = 4u;
    caps->TimingGenerators = 4u;
    caps->TotalCrbSegments = 28u;
    caps->MinCompbufSegments = 2u;

    PhxDualPipeInit(pipe);
    memset(&edp, 0, sizeof(edp));
    edp.TargetId = BC250_DISPLAY_FIRST_UID;
    edp.SourceId = 0u;
    edp.AllocSerial = 1001ULL;
    edp.IsPanel = 1u;
    edp.DetSegments = liveDet0;
    edp.PixelClockKhz = 658944u;
    edp.BandwidthKbps = 650000ULL * 4ULL;
    edp.DioOutputType = PHX_DIO_DIRECT;
    CHECK(PhxRouteSeedLivePanel(&pipe->Routes, 0u, &edp, 0u, 0u, 0u) == 1, "SEED_EDP_PANEL");
    edp.TargetId = BC250_DISPLAY_FIRST_UID + 5u;
    CHECK(PhxRouteSeedLivePanel(&pipe->Routes, 1u, &edp, 1u, 1u, 0u) == 0, "SEED_SECOND_PANEL_REFUSED");

    memset(req, 0, sizeof(*req));
    req->TargetId = BC250_DISPLAY_FIRST_UID + 1u;
    req->SourceId = 1u;
    req->AllocSerial = 2002ULL;
    req->PrimaryAddr = 0x8020000000ULL;
    req->PitchBytes = 2560u * 4u;
    req->Width = 2560u;
    req->Height = 1440u;
    req->DchubRefclk = PhxDchubRefclkFromGlobalTimer(0x00001001u); /* 24 MHz */

    req->Port.PhyId = 2u;
    req->Port.DigBeIndex = 2u;
    req->Port.StreamEncIndex = 1u;
    req->Port.OtgIndex = 1u;
    req->Port.AuxEngine = 2u;
    req->Port.HpdEngine = 2u;
    req->Port.MaxLanes = 4u;
    req->Port.MaxLinkRate = 0x14u;
    req->Port.EncoderCaps = PHX_PORT_USB_C;

    req->Timing.PixelClockKhz = 241500u;
    req->Timing.DpDtoRefclkKhz = 600000u;
    req->Timing.HActive = 2560u;
    req->Timing.HTotal = 2720u;
    req->Timing.HBlankEnd = 112u;
    req->Timing.HBlankStart = 2672u;
    req->Timing.HSyncWidth = 32u;
    req->Timing.VActive = 1440u;
    req->Timing.VTotal = 1481u;
    req->Timing.VBlankEnd = 38u;
    req->Timing.VBlankStart = 1478u;
    req->Timing.VSyncWidth = 5u;
    req->Timing.Bpc = 8u;

    req->PanelDml.h_active = 1600u;
    req->PanelDml.v_active = 2560u;
    req->PanelDml.h_total = 1760u;
    req->PanelDml.v_total = 2600u;
    req->PanelDml.h_blank_end = 112u;
    req->PanelDml.h_blank_start = 1712u;
    req->PanelDml.v_blank_end = 36u;
    req->PanelDml.v_blank_start = 2596u;
    req->PanelDml.h_sync_width = 32u;
    req->PanelDml.v_sync_width = 4u;
    req->PanelDml.pixel_clock_khz = 658944u;
    req->PanelDml.pitch_pixels = 1600u;
    req->PanelDml.bpp = 32u;
    req->PanelDml.dram_channels = 4u;
    req->PanelDml.dram_width_bits = 32u;
    req->PanelDml.output_type = NAGI_PHX_DML_OUT_EDP;
}

static void test_full_bringup_flip_readback_teardown_and_replug(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    PHX_EXT_LINK_HPD_EVENT hpdEv;
    PHX_EXT_LINK_RESULT hpdRes;
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    const uint32_t oOff = BC250_PHX_DCN314_OTG_STRIDE;
    uint64_t scanAddr = 0ULL;
    int inBlank = 0;
    uint32_t scanLine = 0u;
    int rc;

    mock_hw_init(&hw, 3u);
    hw.force_usbc_2lane = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);

    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_OK, "BRINGUP_2560x1440_OK");
    CHECK(pipe.State == PHX_EXT_STATE_ACTIVE, "PIPE1_STATE_ACTIVE");
    CHECK(hw.pipe0_writes == 0u, "BRINGUP_ZERO_PIPE0_WRITES");
    CHECK(hw.dml_last_det_kb == 192u, "BRINGUP_DML_USED_LIVE_DET0_192KB");
    CHECK(hw.dml_last_refclk_khz == 24000u, "BRINGUP_DML_USED_24MHZ_REFCLK");
    CHECK(hw.last_smu_dpp_khz == 709502u, "BRINGUP_SMU_DPPCLK_FLOORED_TO_MAX_PIPE");
    CHECK((hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] & 0x7Fu) == 22u, "BRINGUP_COMPBUF_SHRUNK_TO_22");
    CHECK(pipe.Link.LaneCount == 2u, "BRINGUP_USBC_2LANE_CLAMP");
    CHECK(((hw.seg2[BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE] >> 30u) & 3u) == 0u &&
          (hw.domain1_last_pg_cfg & BC250_PHX_DCN314_DOMAIN_PG_POWER_FORCEON_MASK) != 0u &&
          (hw.domain1_last_pg_cfg & BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) == 0u,
          "BRINGUP_DOMAIN1_POWERED_ON");
    CHECK(hw.seg2[BC250_PHX_DCN314_DC_IP_REQUEST_CNTL] == 0u, "BRINGUP_IP_REQUEST_RESTORED");
    CHECK((hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == 3u, "BRINGUP_DET1_EQUALS_LIVE_DET0");
    CHECK((hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL] & 7u) == 3u, "BRINGUP_DET0_UNMODIFIED");
    CHECK((hw.seg1[BC250_PHX_DCN314_DPPCLK_DTO_CTRL] & 0x33u) == 0x33u, "BRINGUP_DPPCLK1_DTO_AND_PIPE0_KEPT");
    CHECK(hw.seg1[BC250_PHX_DCN314_DPPCLK0_DTO_PARAM + 1u] == PhxDualEncodeDppDto(243258u, 710000u),
          "BRINGUP_DPPCLK1_DTO_USES_GLOBAL_DPPCLK");
    CHECK(hw.seg3[BC250_PHX_DCN314_MPCC0_TOP_SEL + BC250_PHX_DCN314_MPCC_STRIDE] == 1u &&
          hw.seg3[BC250_PHX_DCN314_MPCC0_BOT_SEL + BC250_PHX_DCN314_MPCC_STRIDE] == 0xFu &&
          hw.seg3[BC250_PHX_DCN314_MPCC0_OPP_ID + BC250_PHX_DCN314_MPCC_STRIDE] == 1u &&
          hw.seg3[BC250_PHX_DCN314_MPC_OUT0_MUX + BC250_PHX_DCN314_MPC_OUT_STRIDE] == 1u,
          "BRINGUP_MPC1_SEG3_PROGRAMMED");
    CHECK((hw.seg2[BC250_PHX_DCN314_OTG0_CONTROL + oOff] &
           BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK) != 0u,
          "BRINGUP_OTG1_MASTER_ENABLED");

    /* Pipe 1 flips + C2 hardware completion / scanout / scanline readback. */
    CHECK(PhxDualFlipPipe1(&ops, &pipe, 0x8021000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK, "FLIP_PIPE1_VSYNC_OK");
    hw.seg2[BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL + hOff] |= BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING;
    hw.seg2[BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI + hOff] = 0x80u;
    hw.seg2[BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE + hOff] = 0x20000000u;
    CHECK(PhxDualFlipPendingPipe1(&ops, &pipe, 0x8000000000ULL, 0x100000000ULL, 0x8021000000ULL) == 1,
          "C2_PIPE1_PENDING_WHILE_FLIP_PENDING_SET");
    CHECK(PhxDualReadScanoutAddressPipe1(&ops, &pipe, 0x8000000000ULL, 0x100000000ULL, &scanAddr) == PHX_DUAL_OK &&
          scanAddr == 0x8020000000ULL,
          "C2_PIPE1_READ_PREVIOUS_BUFFER_OK");
    hw.seg2[BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL + hOff] &= ~BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING;
    hw.seg2[BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE + hOff] = 0x21000000u;
    CHECK(PhxDualFlipPendingPipe1(&ops, &pipe, 0x8000000000ULL, 0x100000000ULL, 0x8021000000ULL) == 0,
          "C2_PIPE1_COMPLETE_WHEN_LATCHED");
    CHECK(PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0, "C2_PIPE1_UNBLANKED");
    hw.seg2[BC250_PHX_DCN314_OTG0_STATUS_POSITION + oOff] = 138u; /* 100 lines past vblank end (38) */
    CHECK(PhxDualReadScanLinePipe1(&ops, &pipe, &inBlank, &scanLine) == PHX_DUAL_OK &&
          inBlank == 0 && scanLine == 100u,
          "C2_PIPE1_SCANLINE_ACTIVE_100");
    hw.seg2[BC250_PHX_DCN314_OTG0_STATUS_POSITION + oOff] = 10u; /* inside vblank (<38) */
    CHECK(PhxDualReadScanLinePipe1(&ops, &pipe, &inBlank, &scanLine) == PHX_DUAL_OK &&
          inBlank == 1 && scanLine == 0u,
          "C2_PIPE1_SCANLINE_IN_BLANK");

    /* Short-HPD CP_IRQ safety: ignored with zero HDCP DPCD accesses and zero link teardown. */
    hw.irq_vec_201 = 0x04u;
    hpdRes = ops.LinkHandleHpd(&ops.LinkOps, &pipe.Port, &pipe.Sink, &pipe.Link, &hpdEv);
    CHECK(hpdRes.Status == PHX_EXT_LINK_OK && hpdEv.Action == PHX_EXT_HPD_CP_IGNORED &&
          hw.irq_vec_201 == 0u && hw.hdcp_dpcd_touches == 0u &&
          pipe.State == PHX_EXT_STATE_ACTIVE && hw.pipe0_writes == 0u,
          "SHORT_HPD_CP_IRQ_IGNORED_NO_HDCP_NO_TEARDOWN");

    /* Unplug teardown: H3 restores COMPBUF (24) strictly after DET1==0 AND restores 1-pipe SMU baseline! */
    CHECK(PhxDualTeardownPipe1(&ops, &pipe) == PHX_DUAL_OK, "TEARDOWN_UNPLUG_OK");
    CHECK(pipe.ActiveStageMask == 0u && PhxRouteActiveCount(&pipe.Routes) == 1u, "TEARDOWN_ROUTE_REMOVED");
    CHECK((hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == 0u, "TEARDOWN_DET1_ZEROED");
    CHECK((hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] & 0x7Fu) == 24u, "H3_TEARDOWN_COMPBUF_RESTORED_24");
    CHECK(hw.compbuf_restored_while_det1_nonzero == 0u, "H3_COMPBUF_RESTORED_AFTER_DET1_ZERO");
    CHECK(hw.last_smu_disp_khz == 660000u && hw.last_smu_dcf_khz == 400000u && hw.last_smu_dpp_khz == 700000u,
          "H3_TEARDOWN_SMU_RESTORED_TO_1PIPE_BASELINE");
    CHECK(((hw.seg2[BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE] >> 30u) & 3u) == 0u &&
          (hw.domain1_last_pg_cfg & BC250_PHX_DCN314_DOMAIN_PG_POWER_FORCEON_MASK) != 0u &&
          (hw.domain1_last_pg_cfg & BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) == 0u &&
          hw.domain1_pg_off_writes == 0u,
          "TEARDOWN_DOMAIN1_KEPT_POWERED_ON");
    CHECK(hw.pipe0_writes == 0u, "TEARDOWN_ZERO_PIPE0_WRITES");

    /* Replug brings Pipe 1 cleanly back to ACTIVE. */
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK &&
          pipe.State == PHX_EXT_STATE_ACTIVE && hw.pipe0_writes == 0u,
          "REPLUG_BRINGUP_OK_ZERO_PIPE0_WRITES");
}

static void test_precheck_compat_and_rollbacks(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    int rc;

    /* C1: 600 MHz DPREFCLK passed as DchubRefclk is refused before any HW write. */
    mock_hw_init(&hw, 3u);
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    req.DchubRefclk.Khz = 600000u;
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_DML && hw.smu_calls == 0u && hw.pipe0_writes == 0u,
          "C1_REFUSE_600MHZ_DCHUB_REFCLK");

    /* Pre-check: HUBP0 UNBOUNDED_REQ_MODE == 1 refuses with zero writes. */
    mock_hw_init(&hw, 3u);
    hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL] = BC250_PHX_DCN314_DCHUBP_CNTL_UNBOUNDED_REQ_MODE;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_UNBOUNDED && hw.smu_calls == 0u && hw.pipe0_writes == 0u,
          "REFUSE_UNBOUNDED_REQ_MODE");

    /* H4: Incompatible retained Pipe 0 (REQ_SIZE_CONFIG mismatch) refused with 0 SMU & 0 Pipe 0 writes. */
    mock_hw_init(&hw, 3u);
    hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG] ^= BC250_PHX_DCN314_REQ_CHUNK_SIZE_MASK;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_PANEL_INCOMPAT && hw.smu_calls == 0u && hw.pipe0_writes == 0u,
          "H4_REFUSE_INCOMPAT_PIPE0_REQ_CONFIG");

    /* H4: Incompatible retained Pipe 0 (URGENCY_WM == 0) refused before any write. */
    mock_hw_init(&hw, 3u);
    hw.seg2[BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A] = 0u;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_PANEL_INCOMPAT && hw.smu_calls == 0u && hw.pipe0_writes == 0u,
          "H4_REFUSE_INCOMPAT_PIPE0_URGENCY_WM");

    /* H4: Incompatible retained Pipe 0 (DPPCLK0_DTO ratio would underclock Pipe 0 on restore). */
    mock_hw_init(&hw, 3u);
    hw.seg1[BC250_PHX_DCN314_DPPCLK0_DTO_PARAM] = (0xFFu << 16u) | 0x80u;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_PANEL_INCOMPAT && hw.smu_calls == 0u && hw.pipe0_writes == 0u,
          "H4_REFUSE_INCOMPAT_PIPE0_DPPCLK0_DTO");

    /* H3: SMU underclock returned actual < requested MHz ceil refused cleanly and attempts restore. */
    mock_hw_init(&hw, 3u);
    hw.fail_smu_underclock = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_SMU && pipe.FailedStep == 1u &&
          hw.smu_calls == 2u && hw.last_smu_disp_khz == 660000u && hw.pipe0_writes == 0u,
          "H3_REFUSE_SMU_ACTUAL_UNDERCLOCK");

    /* Rollback at Step 2 (DOMAIN1 PG timeout) restores SMU baseline clocks. */
    mock_hw_init(&hw, 3u);
    hw.fail_domain1_pg = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_POWER_GATE && pipe.FailedStep == 2u &&
          hw.last_smu_disp_khz == 660000u && pipe.ActiveStageMask == 0u && hw.pipe0_writes == 0u,
          "ROLLBACK_STEP2_DOMAIN1_RESTORES_SMU");

    /* Rollback at Step 3 (DET1 CONFIG_ERROR) restores COMPBUF=24 + SMU baseline + DOMAIN1 off. */
    mock_hw_init(&hw, 3u);
    hw.fail_det1_err = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_CRB && pipe.FailedStep == 3u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] & 0x7Fu) == 24u &&
          hw.last_smu_disp_khz == 660000u && pipe.ActiveStageMask == 0u && hw.pipe0_writes == 0u,
          "ROLLBACK_STEP3_CRB_RESTORES_COMPBUF_AND_SMU");

    /* Rollback at Step 5 (DP link training failure) restores DET1=0, COMPBUF=24, DOMAIN1 off, SMU baseline. */
    mock_hw_init(&hw, 3u);
    hw.fail_dp_train = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_DP && pipe.FailedStep == 5u &&
          pipe.ActiveStageMask == 0u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == 0u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] & 0x7Fu) == 24u &&
          hw.compbuf_restored_while_det1_nonzero == 0u &&
          hw.last_smu_disp_khz == 660000u && hw.pipe0_writes == 0u,
          "ROLLBACK_STEP5_DP_REWINDS_DET1_COMPBUF_DOMAIN1_SMU");

    /* Rollback at Step 8 (OTG1 master enable timeout) full unwind + restore. */
    mock_hw_init(&hw, 3u);
    hw.fail_otg1_enable = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG && pipe.FailedStep == 8u &&
          pipe.ActiveStageMask == 0u &&
          hw.seg3[BC250_PHX_DCN314_MPC_OUT0_MUX + BC250_PHX_DCN314_MPC_OUT_STRIDE] == 0xFu &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == 0u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] & 0x7Fu) == 24u &&
          hw.last_smu_disp_khz == 660000u && PhxRouteActiveCount(&pipe.Routes) == 1u && hw.pipe0_writes == 0u,
          "ROLLBACK_STEP8_OTG1_FULL_REVERSE_UNWIND");

    /* H3: Teardown SMU restore error propagates and transitions pipe to FAULT. */
    mock_hw_init(&hw, 3u);
    hw.fail_smu_on_restore = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "BRINGUP_BEFORE_FAULT_TEARDOWN");
    CHECK(PhxDualTeardownPipe1(&ops, &pipe) == PHX_DUAL_ERR_SMU && pipe.State == PHX_EXT_STATE_FAULT,
          "H3_TEARDOWN_PROPAGATES_SMU_RESTORE_ERR");
}

static void test_dml_regs_clocks_and_start_blanked(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    const uint32_t dOff = BC250_PHX_DCN314_DPP_STRIDE;
    const uint32_t oOff = BC250_PHX_DCN314_OTG_STRIDE;
    int rc;

    mock_hw_init(&hw, 3u);
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    req.StartBlanked = 1u;
    req.PrimaryAddr = 0ULL;
    req.PitchBytes = 0u;

    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_OK, "BLANKED_DML_BRINGUP_OK");
    CHECK(hw.pipe0_writes == 0u, "BLANKED_DML_ZERO_PIPE0_WRITES");
    CHECK((hw.seg2[BC250_PHX_DCN314_HUBP0_HUBP_CLK_CNTL + hOff] &
           BC250_PHX_DCN314_HUBP_CLK_CNTL_CLOCK_ENABLE_MASK) != 0u,
          "BLANKED_HUBP1_CLK_ENABLED");
    CHECK((hw.seg2[BC250_PHX_DCN314_DPP_TOP0_DPP_CONTROL + dOff] &
           BC250_PHX_DCN314_DPP_CONTROL_CLOCK_ENABLE_MASK) != 0u,
          "BLANKED_DPP1_CLK_ENABLED");
    CHECK((hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] &
           BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u &&
          (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] &
           BC250_PHX_DCN314_DCHUBP_CNTL_VREADY_AFTER_VSYNC) != 0u,
          "BLANKED_HUBP1_STARTS_BLANKED_WITH_VREADY_AFTER_VSYNC");
    CHECK(hw.seg2[BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM + oOff] == 41u &&
          hw.seg2[BC250_PHX_DCN314_OTG0_VUPDATE_PARAM + oOff] == (10u | (4u << 16u)) &&
          hw.seg2[BC250_PHX_DCN314_OTG0_VREADY_PARAM + oOff] == 6u,
          "BLANKED_OTG1_GLOBAL_SYNC_WRITTEN");

    {
        const uint32_t limit = 4u * (BC250_PHX_DCN314_SURFACE_PITCH_MASK + 1u);
        const uint32_t before = hw.total_mmio_writes;
        CHECK(PhxDualPitchFits(pipe.Width, limit) && !PhxDualPitchFits(pipe.Width, limit + 256u) &&
              PhxDualFlipPipe1(&ops, &pipe, 0x8030000000ULL, 2u * limit, 0) == PHX_DUAL_ERR_INVALID &&
              hw.total_mmio_writes == before && pipe.StartBlanked, "BLANKED_OVERSIZE_PITCH_NO_WRITES");
    }
    CHECK(PhxDualFlipPipe1(&ops, &pipe, 0x8030000000ULL, 10496u, 0) == PHX_DUAL_OK,
          "BLANKED_FIRST_FLIP_UNBLANKS");
    CHECK(pipe.StartBlanked == 0u && pipe.CurrentPitchBytes == 10496u, "BLANKED_PITCH_UPDATED");
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 1) == PHX_DUAL_OK && PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "SET_BLANK_PIPE1_ON");
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK && PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0,
          "SET_BLANK_PIPE1_OFF");

    CHECK(PhxDualTeardownPipe1(&ops, &pipe) == PHX_DUAL_OK, "BLANKED_TEARDOWN_OK");
    CHECK(hw.seg2[BC250_PHX_DCN314_HUBP0_HUBP_CLK_CNTL + hOff] == 0u &&
          hw.seg2[BC250_PHX_DCN314_DPP_TOP0_DPP_CONTROL + dOff] == 0u &&
          hw.pipe0_writes == 0u,
          "TEARDOWN_GATES_HUBP1_AND_DPP1_CLKS");
}

static void test_inventory_and_opm_two_targets(void)
{
    BC250_DISPLAY_INVENTORY invPhx = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_DCN_3_1_4, NULL);
    BC250_DISPLAY_INVENTORY invBc = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_DCN_2_01, &Bc250DcnCaps201);
    OPM_OUTPUTS opm;
    unsigned long long h0 = 0ULL, h1 = 0ULL, hBad = 0ULL;
    long opm0, opm1, opmBad;

    memset(&opm, 0, sizeof(opm));
    CHECK(invPhx.Sources == 2u && invPhx.Children == 2u, "DCN314_INVENTORY_2_2");
    CHECK(invBc.Sources == 1u && invBc.Children == 1u, "DCN201_INVENTORY_STAYS_1_1");
    CHECK(Bc250DisplayHasChild(BC250_DISPLAY_BACKEND_DCN_3_1_4, NULL, BC250_DISPLAY_FIRST_UID) == 1 &&
          Bc250DisplayHasChild(BC250_DISPLAY_BACKEND_DCN_3_1_4, NULL, BC250_DISPLAY_FIRST_UID + 1u) == 1 &&
          Bc250DisplayHasChild(BC250_DISPLAY_BACKEND_DCN_3_1_4, NULL, BC250_DISPLAY_FIRST_UID + 2u) == 0,
          "DCN314_TWO_CHILDREN_UIDS");

    opm0 = OpmCreateForRange(&opm, (unsigned)BC250_DISPLAY_FIRST_UID, (unsigned)BC250_DISPLAY_FIRST_UID,
                             invPhx.Children, OPM_SEMANTICS_OPM, &h0);
    opm1 = OpmCreateForRange(&opm, (unsigned)(BC250_DISPLAY_FIRST_UID + 1u), (unsigned)BC250_DISPLAY_FIRST_UID,
                             invPhx.Children, OPM_SEMANTICS_OPM, &h1);
    opmBad = OpmCreateForRange(&opm, (unsigned)(BC250_DISPLAY_FIRST_UID + 2u), (unsigned)BC250_DISPLAY_FIRST_UID,
                               invPhx.Children, OPM_SEMANTICS_OPM, &hBad);
    CHECK(opm0 == OPM_STATUS_SUCCESS && opm1 == OPM_STATUS_SUCCESS &&
          OpmTargetOf(&opm, h0) == BC250_DISPLAY_FIRST_UID &&
          OpmTargetOf(&opm, h1) == (BC250_DISPLAY_FIRST_UID + 1u) &&
          opmBad == OPM_STATUS_INVALID_TARGET && hBad == 0ULL,
          "OPM_ADMITS_BOTH_DCN314_TARGETS_AND_REFUSES_THIRD");
}

static int dummy_otg_ready_cb(void *ctx)
{
    (void)ctx;
    return 0;
}

/* Negative-control LinkDisable that disables DP_DTO1 via seg1 BEFORE calling
 * real PhxExtLinkDisable/OnOtgStop, proving the OTG1 model traps wrong order. */
static PHX_EXT_LINK_RESULT test_link_disable_bad_order(const PHX_EXT_LINK_OPS *ops,
                                                       const PHX_EXT_LINK_PORT *port,
                                                       PHX_EXT_LINK_OTG_STOP_FN onOtgStop,
                                                       void *otgStopCtx)
{
    uint32_t pixRateReg;
    uint32_t val = 0u;

    if (ops == NULL || ops->ReadSeg1 == NULL || ops->WriteSeg1 == NULL ||
        port == NULL || onOtgStop == NULL) {
        return PhxExtLinkDisable(ops, port, onOtgStop, otgStopCtx);
    }
    pixRateReg = BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL +
                 port->OtgIndex * BC250_PHX_DCN314_DCCG_OTG_STRIDE;
    if (ops->ReadSeg1(ops->Ctx, pixRateReg, &val) == 0) {
        (void)ops->WriteSeg1(ops->Ctx, pixRateReg, val & ~BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN);
    }
    return PhxExtLinkDisable(ops, port, onOtgStop, otgStopCtx);
}

typedef struct DoubleStopCtx {
    MockDualHw *hw;
    PHX_EXT_LINK_OTG_STOP_FN inner;
    void *inner_ctx;
} DoubleStopCtx;

static int double_stop_otg_cb(void *ctx)
{
    DoubleStopCtx *ds = (DoubleStopCtx *)ctx;
    int rc1;
    int rc2;

    rc1 = ds->inner(ds->inner_ctx);
    ds->hw->otg1_writes_before_stop = ds->hw->otg1_control_writes;
    rc2 = ds->inner(ds->inner_ctx);
    ds->hw->otg1_writes_after_stop = ds->hw->otg1_control_writes;
    return (rc1 != 0) ? rc1 : rc2;
}

/* Helper LinkDisable that wraps OnOtgStop to invoke it twice while forwarding
 * to real PhxExtLinkDisable (second call must do zero OTG1_CONTROL writes). */
static PHX_EXT_LINK_RESULT test_link_disable_double_stop(const PHX_EXT_LINK_OPS *ops,
                                                         const PHX_EXT_LINK_PORT *port,
                                                         PHX_EXT_LINK_OTG_STOP_FN onOtgStop,
                                                         void *otgStopCtx)
{
    DoubleStopCtx ds;

    if (ops == NULL || ops->Ctx == NULL || port == NULL || onOtgStop == NULL) {
        return PhxExtLinkDisable(ops, port, onOtgStop, otgStopCtx);
    }
    ds.hw = (MockDualHw *)ops->Ctx;
    ds.inner = onOtgStop;
    ds.inner_ctx = otgStopCtx;
    return PhxExtLinkDisable(ops, port, double_stop_otg_cb, &ds);
}

/* Test A: OnOtgStop order, SleepUs yielding, upfront validation, and DP_DTO1 guard. */
static void test_a_on_otg_stop_order_and_sleep_us(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    PHX_EXT_LINK_SINK sink;
    PHX_EXT_LINK_ACTIVE active;
    PHX_EXT_LINK_RESULT lres;
    const uint32_t oOff = BC250_PHX_DCN314_OTG_STRIDE;
    const uint32_t activeMask = BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK |
                                BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
    uint32_t writesBefore, sleepBefore, sleepUsBefore, stallBefore;
    int rc;

    /* Upfront 4-call boundary argument validation with zero writes. */
    mock_hw_init(&hw, 3u);
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    memset(&sink, 0, sizeof(sink));
    memset(&active, 0, sizeof(active));
    writesBefore = hw.total_mmio_writes;
    lres = ops.LinkEnable(&ops.LinkOps, &req.Port, &sink, &req.Timing,
                          dummy_otg_ready_cb, NULL, &hw, &active);
    CHECK(lres.Status == PHX_EXT_LINK_ERR_ARGS &&
          lres.Stage == PHX_EXT_STAGE_VALIDATE_PORT &&
          hw.total_mmio_writes == writesBefore &&
          hw.dp_dto1_enabled == 0u,
          "A_LINK_ENABLE_REJECTS_NULL_STOP_CB_ZERO_WRITES");

    writesBefore = hw.total_mmio_writes;
    lres = ops.LinkDisable(&ops.LinkOps, &req.Port, NULL, &hw);
    CHECK(lres.Status == PHX_EXT_LINK_ERR_ARGS &&
          lres.Stage == PHX_EXT_STAGE_VALIDATE_PORT &&
          hw.total_mmio_writes == writesBefore,
          "A_LINK_DISABLE_REJECTS_NULL_STOP_CB_ZERO_WRITES");

    /* Positive path: delayed CUR_MASTER_EN drop exercises SleepUs while DP_DTO1 is ON. */
    mock_hw_init(&hw, 3u);
    hw.otg1_stop_delay_reads = 4u;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK,
          "A_BRINGUP_BEFORE_DELAYED_TEARDOWN");
    CHECK(hw.dp_dto1_enabled == 1u &&
          (hw.seg2[BC250_PHX_DCN314_OTG0_CONTROL + oOff] & activeMask) == activeMask,
          "A_OTG1_ACTIVE_WITH_LIVE_DP_DTO1");

    sleepBefore = hw.sleep_calls;
    sleepUsBefore = hw.sleep_total_us;
    stallBefore = hw.stall_calls;
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_OK && pipe.State == PHX_EXT_STATE_CONNECTED,
          "A_TEARDOWN_DELAYED_OTG_STOP_OK");
    CHECK(hw.otg1_cleared_while_dp_dto1_on == 1u &&
          hw.otg1_cleared_while_dp_dto1_off == 0u &&
          hw.otg1_cleared_while_stream_blanked == 1u,
          "A_OTG1_CLEARED_AFTER_BLANK_WHILE_DP_DTO1_ON");
    CHECK(hw.dp_dto1_enabled == 0u &&
          (hw.seg2[BC250_PHX_DCN314_OTG0_CONTROL + oOff] & activeMask) == 0u,
          "A_DP_DTO1_OFF_AND_OTG1_STOPPED_AFTER_TEARDOWN");
    CHECK(hw.sleep_calls == (sleepBefore + 4u) &&
          hw.sleep_total_us == (sleepUsBefore + 4000u) &&
          hw.stall_calls == stallBefore,
          "A_ON_OTG_STOP_YIELDS_VIA_SLEEP_US_NOT_STALL");
    CHECK(hw.pipe0_writes == 0u, "A_ZERO_PIPE0_WRITES");

    /* Negative control: disabling DP_DTO1 before OnOtgStop leaves CUR_MASTER_EN stuck at 1. */
    mock_hw_init(&hw, 3u);
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK,
          "A_BRINGUP_BEFORE_WRONG_ORDER_TEARDOWN");
    ops.LinkDisable = test_link_disable_bad_order;
    sleepBefore = hw.sleep_calls;
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          pipe.State == PHX_EXT_STATE_FAULT &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_OTG_STOP_CB &&
          (hw.seg2[BC250_PHX_DCN314_OTG0_CONTROL + oOff] &
           BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK) != 0u &&
          hw.sleep_calls == (sleepBefore + 50u),
          "A_WRONG_ORDER_DP_DTO1_OFF_FIRST_STALLS_CUR_MASTER_EN");
}

/* Test B: OnOtgStop idempotency and timed-out OnOtgReady start-intent cleanup. */
static void test_b_on_otg_stop_idempotency_and_start_intent(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    const uint32_t oOff = BC250_PHX_DCN314_OTG_STRIDE;
    const uint32_t activeMask = BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK |
                                BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
    int rc;

    /* B1a: When MASTER_EN==0 && CUR_MASTER_EN==0, OnOtgStop returns 0 with ZERO OTG1_CONTROL writes. */
    mock_hw_init(&hw, 3u);
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK,
          "B1A_BRINGUP_OK");
    hw.seg2[BC250_PHX_DCN314_OTG0_CONTROL + oOff] = 0u;
    hw.otg1_control_writes = 0u;
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_OK &&
          hw.otg1_control_writes == 0u &&
          hw.dp_dto1_enabled == 0u &&
          hw.pipe0_writes == 0u,
          "B1A_IDEMPOTENT_ZERO_WRITES_WHEN_ALREADY_STOPPED");

    /* B1b: Second consecutive OnOtgStop call performs zero additional writes to OTG1_CONTROL. */
    mock_hw_init(&hw, 3u);
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK,
          "B1B_BRINGUP_OK");
    ops.LinkDisable = test_link_disable_double_stop;
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_OK &&
          hw.otg1_writes_after_stop == hw.otg1_writes_before_stop &&
          hw.pipe0_writes == 0u,
          "B1B_SECOND_ON_OTG_STOP_ZERO_WRITES");

    /* B1c: OnOtgReady fails at Step 7 (MPC1 busy) before touching OTG1 -> OnOtgStop does 0 writes. */
    mock_hw_init(&hw, 3u);
    hw.seg3[BC250_PHX_DCN314_MPCC0_STATUS + BC250_PHX_DCN314_MPCC_STRIDE] = 0u;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_MPC &&
          pipe.FailedStep == 7u &&
          hw.otg1_control_writes == 0u &&
          hw.dp_dto1_enabled == 0u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] & 0x7Fu) == 24u &&
          hw.last_smu_disp_khz == 660000u &&
          hw.pipe0_writes == 0u,
          "B1C_MPC_FAIL_ROLLBACK_ON_OTG_STOP_ZERO_WRITES");

    /* B2: OnOtgReady writes MASTER_EN=1 and times out (MASTER_EN==1 && CUR_MASTER_EN==0).
     * LinkEnable rollback invokes OnOtgStop, which DOES write MASTER_EN=0 and verifies both bits==0,
     * then cleanly restores COMPBUF, SMU, DOMAIN1, DP_DTO1=0 with zero Pipe 0 writes. */
    mock_hw_init(&hw, 3u);
    hw.fail_otg1_enable = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG && pipe.FailedStep == 8u,
          "B2_TIMED_OUT_OTG_READY_RETURNS_ERR_OTG");
    CHECK(hw.otg1_ctrl_before_stop == BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK &&
          hw.otg1_writes_after_stop == (hw.otg1_writes_before_stop + 1u) &&
          (hw.otg1_ctrl_after_stop & activeMask) == 0u,
          "B2_ON_OTG_STOP_CLEARED_START_INTENT_MASTER_EN");
    CHECK(pipe.State == PHX_EXT_STATE_IDLE &&
          pipe.ActiveStageMask == 0u &&
          hw.dp_dto1_enabled == 0u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == 0u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] & 0x7Fu) == 24u &&
          ((hw.seg2[BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE] >> 30u) & 3u) == 0u &&
          hw.domain1_pg_off_writes == 0u &&
          hw.last_smu_disp_khz == 660000u &&
          hw.last_smu_dcf_khz == 400000u &&
          hw.last_smu_dpp_khz == 700000u &&
          hw.pipe0_writes == 0u,
          "B2_TIMED_OUT_OTG_CLEAN_ROLLBACK_COMPBUF_SMU_DPDTO_OFF");
}

/* Test C: OnOtgStop failure transitions to PHX_EXT_STATE_FAULT and locks out future writes. */
static void test_c_on_otg_stop_failure_fault_state(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    const uint32_t pgStReg = BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE;
    uint32_t writesBefore, smuBefore, sleepBefore, sleepUsBefore;
    int rc;

    /* Case C1: Stuck CUR_MASTER_EN==1 during PhxDualTeardownPipe1. */
    mock_hw_init(&hw, 3u);
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK,
          "C1_BRINGUP_BEFORE_STUCK_TEARDOWN");
    hw.fail_otg1_stop_stuck = 1;
    smuBefore = hw.smu_calls;
    sleepBefore = hw.sleep_calls;
    sleepUsBefore = hw.sleep_total_us;
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          pipe.LastLinkResult.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_OTG_STOP_CB,
          "C1_TEARDOWN_REPORTS_OTG_STOP_CB_FAILURE");
    CHECK(hw.dp_dto1_enabled == 1u &&
          pipe.State == PHX_EXT_STATE_FAULT &&
          hw.sleep_calls == (sleepBefore + 50u) &&
          hw.sleep_total_us == (sleepUsBefore + 50000u),
          "C1_DP_DTO1_STAYED_ON_AND_PIPE_ENTERED_FAULT");
    CHECK(((hw.seg2[pgStReg] >> 30u) & 3u) == 0u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == 3u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] & 0x7Fu) == 22u &&
          hw.smu_calls == smuBefore &&
          hw.last_smu_disp_khz == 708515u &&
          hw.pipe0_writes == 0u,
          "C1_DOMAIN1_DET1_COMPBUF_SMU_UNTOUCHED_ON_FAULT");

    writesBefore = hw.total_mmio_writes;
    smuBefore = hw.smu_calls;
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          pipe.State == PHX_EXT_STATE_FAULT &&
          hw.total_mmio_writes == writesBefore &&
          hw.smu_calls == smuBefore &&
          hw.pipe0_writes == 0u,
          "C1_SUBSEQUENT_BRINGUP_REFUSED_ZERO_MMIO_WRITES");
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          hw.total_mmio_writes == writesBefore,
          "C1_SUBSEQUENT_TEARDOWN_REFUSED_ZERO_MMIO_WRITES");

    /* Case C2a: Stuck CUR_MASTER_EN==1 during PhxDualBringUpPipe1 rollback after unblank fail. */
    mock_hw_init(&hw, 3u);
    hw.fail_dp_unblank = 1;
    hw.fail_otg1_stop_stuck = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          pipe.LastLinkResult.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_OTG_STOP_CB &&
          hw.dp_dto1_enabled == 1u &&
          pipe.State == PHX_EXT_STATE_FAULT &&
          (hw.sleep_calls - hw.sleep_calls_at_otg1_clear) == 50u &&
          (hw.sleep_total_us - hw.sleep_us_at_otg1_clear) == 50000u,
          "C2A_UNBLANK_FAIL_STUCK_OTG_ENTERS_FAULT_DP_DTO1_ON");
    CHECK(((hw.seg2[pgStReg] >> 30u) & 3u) == 0u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == 3u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] & 0x7Fu) == 22u &&
          hw.smu_calls == 1u &&
          hw.last_smu_disp_khz == 708515u &&
          hw.pipe0_writes == 0u,
          "C2A_UNBLANK_FAIL_DOMAIN1_SMU_UNTOUCHED");

    writesBefore = hw.total_mmio_writes;
    smuBefore = hw.smu_calls;
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          pipe.State == PHX_EXT_STATE_FAULT &&
          hw.total_mmio_writes == writesBefore &&
          hw.smu_calls == smuBefore,
          "C2A_SUBSEQUENT_BRINGUP_REFUSED_ZERO_MMIO_WRITES");

    /* Case C2b: Stuck CUR_MASTER_EN==1 during PhxDualBringUpPipe1 rollback after timed-out OTG. */
    mock_hw_init(&hw, 3u);
    hw.fail_otg1_enable = 1;
    hw.fail_otg1_stop_stuck = 2;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_OTG_STOP_CB &&
          hw.dp_dto1_enabled == 1u &&
          pipe.State == PHX_EXT_STATE_FAULT &&
          ((hw.seg2[pgStReg] >> 30u) & 3u) == 0u &&
          hw.smu_calls == 1u &&
          hw.last_smu_disp_khz == 708515u &&
          hw.pipe0_writes == 0u,
          "C2B_TIMED_OUT_OTG_STUCK_STOP_ENTERS_FAULT_DP_DTO1_ON");

    writesBefore = hw.total_mmio_writes;
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          hw.total_mmio_writes == writesBefore,
          "C2B_SUBSEQUENT_BRINGUP_REFUSED_ZERO_MMIO_WRITES");
}

/* Test D: ExplicitBlanked vs StartBlanked interactions. */
static void test_d_explicit_blanked_vs_start_blanked(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;

    /* D1 + D2: Start-blanked bring-up refuses unblank on addr 0; first flip unblanks;
     * explicit blank (DPMS off) prevents subsequent flip from unblanking until SetBlank(0). */
    mock_hw_init(&hw, 3u);
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    req.StartBlanked = 1u;
    req.PrimaryAddr = 0ULL;
    req.PitchBytes = 0u;

    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK,
          "D1_START_BLANKED_BRINGUP_OK");
    CHECK(pipe.StartBlanked == 1u && pipe.ExplicitBlanked == 0u &&
          pipe.CurrentAddr == 0ULL && PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "D1_STARTS_BLANKED_WITH_ZERO_ADDR");

    /* SetBlank(0) must NEVER unblank addr 0 while StartBlanked==1 / CurrentAddr==0. */
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK &&
          pipe.ExplicitBlanked == 0u &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1 &&
          (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] &
           BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u,
          "D1_SET_BLANK_0_KEEPS_HUBP1_BLANKED_ON_ADDR_ZERO");

    /* First valid flip unblanks HUBP1. */
    CHECK(PhxDualFlipPipe1(&ops, &pipe, 0x8031000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK &&
          pipe.StartBlanked == 0u &&
          pipe.CurrentAddr == 0x8031000000ULL &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0,
          "D1_FIRST_VALID_FLIP_UNBLANKS_HUBP1");

    /* Explicit blank (DPMS off / invisible) followed by flip keeps HUBP1 blanked. */
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 1) == PHX_DUAL_OK &&
          pipe.ExplicitBlanked == 1u &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "D2_EXPLICIT_BLANK_SETS_HUBP1_BLANK_EN");
    CHECK(PhxDualFlipPipe1(&ops, &pipe, 0x8032000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK &&
          pipe.CurrentAddr == 0x8032000000ULL &&
          hw.seg2[BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI + hOff] == 0x80u &&
          hw.seg2[BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR + hOff] == 0x32000000u &&
          pipe.ExplicitBlanked == 1u &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "D2_FLIP_WHILE_EXPLICIT_BLANKED_LATCHES_ADDR_WITHOUT_UNBLANK");
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK &&
          pipe.ExplicitBlanked == 0u &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0,
          "D2_SUBSEQUENT_SET_BLANK_0_UNBLANKS_CLEANLY");
    CHECK(hw.pipe0_writes == 0u, "D12_ZERO_PIPE0_WRITES");

    /* D3: ExplicitBlanked set BEFORE first flip keeps HUBP1 blanked across first flip too. */
    mock_hw_init(&hw, 3u);
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    req.StartBlanked = 1u;
    req.PrimaryAddr = 0ULL;
    req.PitchBytes = 0u;
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK,
          "D3_START_BLANKED_BRINGUP_OK");
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 1) == PHX_DUAL_OK &&
          pipe.ExplicitBlanked == 1u &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "D3_EXPLICIT_BLANK_BEFORE_FIRST_FLIP");
    CHECK(PhxDualFlipPipe1(&ops, &pipe, 0x8033000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK &&
          pipe.StartBlanked == 0u &&
          pipe.CurrentAddr == 0x8033000000ULL &&
          pipe.ExplicitBlanked == 1u &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "D3_FIRST_FLIP_HONORS_EXPLICIT_BLANKED");
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0 &&
          hw.pipe0_writes == 0u,
          "D3_SET_BLANK_0_AFTER_FIRST_FLIP_UNBLANKS");
}

static int PhxDualDrainPipe1ForDestroy(const PHX_DUAL_OPS *Ops, PHX_EXT_PIPE *Pipe)
{
    int armed = 0;
    int rc;

    if (Ops == NULL || Pipe == NULL || Ops->ReadSeg2 == NULL || Ops->WriteSeg2 == NULL) {
        return PHX_DUAL_ERR_INVALID;
    }
    rc = PhxDualBeginDrainPipe1Locked(Ops, Pipe, &armed);
    if (rc != PHX_DUAL_OK || armed == 0) {
        return rc;
    }
    rc = PhxDualPollDrainPipe1Passive(Ops, Pipe);
    PhxDualEndDrainPipe1Locked(Pipe);
    return rc;
}

/* Test E: PhxDualDrainPipe1ForDestroy blanks, disables TTU, polls via SleepUs, and guards addr 0. */
static void test_e_drain_pipe1_for_destroy(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    const uint32_t drainBits = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                               BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
    uint32_t sleepBefore, sleepUsBefore, stallBefore, writesBefore;
    int rc;

    /* E1: Delayed NO_OUTSTANDING_REQ assertion polls via SleepUs and prevents unblanking destroyed addr. */
    mock_hw_init(&hw, 3u);
    hw.hubp1_drain_delay_reads = 5u;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);

    /* Inactive pipe drain is a safe zero-write no-op. */
    writesBefore = hw.total_mmio_writes;
    CHECK(PhxDualDrainPipe1ForDestroy(&ops, &pipe) == PHX_DUAL_OK &&
          hw.total_mmio_writes == writesBefore,
          "E1_DRAIN_INACTIVE_PIPE_NOOP");

    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0,
          "E1_BRINGUP_ACTIVE_BEFORE_DRAIN");

    sleepBefore = hw.sleep_calls;
    sleepUsBefore = hw.sleep_total_us;
    stallBefore = hw.stall_calls;
    rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
    CHECK(rc == PHX_DUAL_OK, "E1_DRAIN_PIPE1_OK");
    CHECK((hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] &
           (drainBits | BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ)) ==
          (drainBits | BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ),
          "E1_HUBP1_BLANK_EN_TTU_DISABLE_AND_NO_OUTSTANDING_SET");
    CHECK(hw.sleep_calls == (sleepBefore + 5u) &&
          hw.sleep_total_us == (sleepUsBefore + 5000u) &&
          hw.stall_calls == stallBefore,
          "E1_DRAIN_POLLS_VIA_SLEEP_US");
    CHECK(pipe.CurrentAddr == 0ULL && pipe.StartBlanked == 1u,
          "E1_DRAIN_CLEARS_ADDR_AND_SETS_START_BLANKED");
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "E1_SET_BLANK_0_CANNOT_UNBLANK_DESTROYED_ALLOC");
    CHECK(PhxDualFlipPipe1(&ops, &pipe, 0x8040000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0 &&
          (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] &
           BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE) == 0u,
          "E1_NEW_VALID_FLIP_REENABLES_SCANOUT_AND_TTU");
    CHECK(hw.pipe0_writes == 0u, "E1_ZERO_PIPE0_WRITES");

    /* E2: Drain timeout returns error after 50 ms SleepUs polling and still guards addr 0. */
    mock_hw_init(&hw, 3u);
    hw.fail_hubp1_drain = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK,
          "E2_BRINGUP_ACTIVE_BEFORE_DRAIN_TIMEOUT");

    sleepBefore = hw.sleep_calls;
    sleepUsBefore = hw.sleep_total_us;
    stallBefore = hw.stall_calls;
    rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
    CHECK(rc == PHX_DUAL_ERR_OTG, "E2_DRAIN_TIMEOUT_RETURNS_ERROR");
    CHECK((hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] & drainBits) == drainBits &&
          (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] &
           BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) == 0u,
          "E2_DRAIN_TIMEOUT_LEAVES_BLANK_AND_TTU_DISABLE_SET");
    CHECK(hw.sleep_calls == (sleepBefore + 50u) &&
          hw.sleep_total_us == (sleepUsBefore + 50000u) &&
          hw.stall_calls == stallBefore,
          "E2_DRAIN_TIMEOUT_POLLED_50MS_VIA_SLEEP_US");
    CHECK(pipe.CurrentAddr == 0ULL &&
          pipe.StartBlanked == 1u &&
          PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1 &&
          hw.pipe0_writes == 0u,
          "E2_DRAIN_TIMEOUT_STILL_BLOCKS_UNBLANK_AND_ZERO_PIPE0_WRITES");
}

/* Test F: C1 multi-interleaving drain + flip + SetBlank race isolation. */
static void test_f_c1_drain_flip_interleaving(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    const uint32_t drainBits = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                               BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
    uint32_t pollIter;
    int rc;

    /* F1: Flip injected immediately after BLANK_EN | TTU_DISABLE write before poll #0. */
    mock_hw_init(&hw, 3u);
    hw.hubp1_drain_delay_reads = 3u;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "F1_BRINGUP");
    hw.c1_ops = &ops;
    hw.c1_pipe = &pipe;
    hw.c1_hook_mode = 1u;
    rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
    if (hw.c1_last_flip_rc != PHX_DUAL_ERR_BUSY || (hw.c1_cntl_after_inject & drainBits) != drainBits) {
        fprintf(stderr, "DIAG F1: drain_rc=%d flip_rc=%d mmio_delta=%u cntl=0x%08X addr=0x%llX\n",
                rc, hw.c1_last_flip_rc, hw.c1_flip_mmio_delta, hw.c1_cntl_after_inject,
                (unsigned long long)pipe.CurrentAddr);
    }
    CHECK(rc == PHX_DUAL_OK &&
          hw.c1_injected_count == 1u &&
          hw.c1_last_flip_rc == PHX_DUAL_ERR_BUSY &&
          hw.c1_flip_mmio_delta == 0u &&
          (hw.c1_cntl_after_inject & drainBits) == drainBits &&
          (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] &
           (drainBits | BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ)) ==
              (drainBits | BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) &&
          pipe.StartBlanked == 1u && pipe.CurrentAddr == 0ULL,
          "F1_C1_FLIP_BEFORE_POLL0_REJECTED_BUSY_AND_DRAIN_BITS_PRESERVED");

    /* F2: Flip injected during poll iterations 0, 1, 2 while NO_OUTSTANDING_REQ == 0. */
    for (pollIter = 0u; pollIter < 3u; pollIter++) {
        const char *tag = (pollIter == 0u) ? "F2_C1_FLIP_DURING_POLL0_REJECTED_BUSY"
                        : (pollIter == 1u) ? "F2_C1_FLIP_DURING_POLL1_REJECTED_BUSY"
                                           : "F2_C1_FLIP_DURING_POLL2_REJECTED_BUSY";
        mock_hw_init(&hw, 3u);
        hw.hubp1_drain_delay_reads = 4u;
        build_ops(&hw, &ops);
        build_caps_and_req(&caps, &pipe, &req, 3u);
        CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "F2_BRINGUP");
        hw.c1_ops = &ops;
        hw.c1_pipe = &pipe;
        hw.c1_hook_mode = 2u;
        hw.c1_target_sleep_idx = pollIter;
        rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
        if (hw.c1_last_flip_rc != PHX_DUAL_ERR_BUSY || (hw.c1_cntl_after_inject & drainBits) != drainBits) {
            fprintf(stderr, "DIAG F2[%u]: drain_rc=%d flip_rc=%d mmio_delta=%u cntl=0x%08X addr=0x%llX\n",
                    pollIter, rc, hw.c1_last_flip_rc, hw.c1_flip_mmio_delta, hw.c1_cntl_after_inject,
                    (unsigned long long)pipe.CurrentAddr);
        }
        CHECK(rc == PHX_DUAL_OK &&
              hw.c1_injected_count == 1u &&
              hw.c1_last_flip_rc == PHX_DUAL_ERR_BUSY &&
              hw.c1_flip_mmio_delta == 0u &&
              (hw.c1_cntl_after_inject & drainBits) == drainBits &&
              (hw.c1_cntl_after_inject & BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) == 0u &&
              pipe.StartBlanked == 1u && pipe.CurrentAddr == 0ULL,
              tag);
    }

    /* F3: Flip injected immediately after NO_OUTSTANDING_REQ == 1 before drain finishes. */
    mock_hw_init(&hw, 3u);
    hw.hubp1_drain_delay_reads = 2u;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "F3_BRINGUP");
    hw.c1_ops = &ops;
    hw.c1_pipe = &pipe;
    hw.c1_hook_mode = 3u;
    rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
    if (hw.c1_last_flip_rc != PHX_DUAL_ERR_BUSY || (hw.c1_cntl_after_inject & drainBits) != drainBits) {
        fprintf(stderr, "DIAG F3: drain_rc=%d flip_rc=%d mmio_delta=%u cntl=0x%08X addr=0x%llX\n",
                rc, hw.c1_last_flip_rc, hw.c1_flip_mmio_delta, hw.c1_cntl_after_inject,
                (unsigned long long)pipe.CurrentAddr);
    }
    CHECK(rc == PHX_DUAL_OK &&
          hw.c1_injected_count == 1u &&
          hw.c1_last_flip_rc == PHX_DUAL_ERR_BUSY &&
          hw.c1_flip_mmio_delta == 0u &&
          (hw.c1_cntl_after_inject & (drainBits | BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ)) ==
              (drainBits | BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) &&
          pipe.StartBlanked == 1u && pipe.CurrentAddr == 0ULL,
          "F3_C1_FLIP_AFTER_NO_OUTSTANDING_BEFORE_END_REJECTED_BUSY");

    /* F4: SetBlank(TRUE) + Flip racing during drain preserves BLANK_EN | TTU_DISABLE and ExplicitBlanked. */
    mock_hw_init(&hw, 3u);
    hw.hubp1_drain_delay_reads = 2u;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "F4_BRINGUP");
    hw.c1_ops = &ops;
    hw.c1_pipe = &pipe;
    hw.c1_hook_mode = 4u;
    rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
    if (hw.c1_last_flip_rc != PHX_DUAL_ERR_BUSY || hw.c1_blank_mmio_delta != 0u) {
        fprintf(stderr, "DIAG F4: drain_rc=%d blank_delta=%u cntl_blank=0x%08X flip_rc=%d cntl_flip=0x%08X\n",
                rc, hw.c1_blank_mmio_delta, hw.c1_cntl_after_blank, hw.c1_last_flip_rc, hw.c1_cntl_after_inject);
    }
    CHECK(rc == PHX_DUAL_OK &&
          hw.c1_last_blank_rc == PHX_DUAL_OK &&
          hw.c1_blank_mmio_delta == 0u &&
          (hw.c1_cntl_after_blank & drainBits) == drainBits &&
          hw.c1_last_flip_rc == PHX_DUAL_ERR_BUSY &&
          hw.c1_flip_mmio_delta == 0u &&
          (hw.c1_cntl_after_inject & drainBits) == drainBits &&
          pipe.ExplicitBlanked == 1u && pipe.StartBlanked == 1u && pipe.CurrentAddr == 0ULL,
          "F4_C1_SET_BLANK_TRUE_AND_FLIP_RACE_PRESERVES_DRAIN_BITS");

    /* F5: Reverse order (Flip then SetBlank(TRUE)) racing during drain. */
    mock_hw_init(&hw, 3u);
    hw.hubp1_drain_delay_reads = 2u;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "F5_BRINGUP");
    hw.c1_ops = &ops;
    hw.c1_pipe = &pipe;
    hw.c1_hook_mode = 5u;
    rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
    if (hw.c1_last_flip_rc != PHX_DUAL_ERR_BUSY || hw.c1_blank_mmio_delta != 0u) {
        fprintf(stderr, "DIAG F5: drain_rc=%d flip_rc=%d cntl_flip=0x%08X blank_delta=%u cntl_blank=0x%08X\n",
                rc, hw.c1_last_flip_rc, hw.c1_cntl_after_inject, hw.c1_blank_mmio_delta, hw.c1_cntl_after_blank);
    }
    CHECK(rc == PHX_DUAL_OK &&
          hw.c1_last_flip_rc == PHX_DUAL_ERR_BUSY &&
          hw.c1_flip_mmio_delta == 0u &&
          (hw.c1_cntl_after_inject & drainBits) == drainBits &&
          hw.c1_last_blank_rc == PHX_DUAL_OK &&
          hw.c1_blank_mmio_delta == 0u &&
          (hw.c1_cntl_after_blank & drainBits) == drainBits &&
          pipe.ExplicitBlanked == 1u && pipe.StartBlanked == 1u && pipe.CurrentAddr == 0ULL,
          "F5_C1_FLIP_THEN_SET_BLANK_TRUE_RACE_PRESERVES_DRAIN_BITS");

    /* F6: SetBlank(FALSE) during drain preserves BLANK_EN | TTU_DISABLE with 0 MMIO writes. */
    mock_hw_init(&hw, 3u);
    hw.hubp1_drain_delay_reads = 2u;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "F6_BRINGUP");
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 1) == PHX_DUAL_OK, "F6_PRE_EXPLICIT_BLANK");
    hw.c1_ops = &ops;
    hw.c1_pipe = &pipe;
    hw.c1_hook_mode = 6u;
    rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
    CHECK(rc == PHX_DUAL_OK &&
          hw.c1_last_blank_rc == PHX_DUAL_OK &&
          hw.c1_blank_mmio_delta == 0u &&
          (hw.c1_cntl_after_blank & drainBits) == drainBits &&
          pipe.ExplicitBlanked == 0u && pipe.StartBlanked == 1u,
          "F6_C1_SET_BLANK_FALSE_DURING_DRAIN_ZERO_WRITES_PRESERVES_DRAIN_BITS");
    CHECK(PhxDualFlipPipe1(&ops, &pipe, 0x8048000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0 &&
          (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] & drainBits) == 0u,
          "F6_C1_POST_DRAIN_FLIP_UNBLANKS_CLEANLY");

    /* F7: Nested/concurrent BeginDrain refcount (0 -> 1 -> 2 -> 1 -> 0), read-only PollDrain,
     * BeginDrain MMIO error preserves Pipe1Draining, and post-drain ExplicitBlanked retention. */
    {
        int armed1 = -1, armed2 = -1, armedErr = -1;
        uint32_t wBefore, rBefore;
        PHX_DUAL_OPS badOps;

        mock_hw_init(&hw, 3u);
        hw.hubp1_drain_delay_reads = 2u;
        build_ops(&hw, &ops);
        build_caps_and_req(&caps, &pipe, &req, 3u);
        CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "F7_BRINGUP");

        /* First BeginDrain: 0 -> 1. */
        CHECK(PhxDualBeginDrainPipe1Locked(&ops, &pipe, &armed1) == PHX_DUAL_OK &&
              armed1 == 1 && pipe.Pipe1Draining == 1u &&
              pipe.StartBlanked == 1u && pipe.CurrentAddr == 0ULL,
              "F7_BEGIN_DRAIN_REFCOUNT_1");

        /* Second nested BeginDrain: 1 -> 2. */
        CHECK(PhxDualBeginDrainPipe1Locked(&ops, &pipe, &armed2) == PHX_DUAL_OK &&
              armed2 == 1 && pipe.Pipe1Draining == 2u,
              "F7_BEGIN_DRAIN_REFCOUNT_2");

        /* BeginDrain with failing WriteSeg2 leaves Pipe1Draining unchanged (2) and armed=0. */
        badOps = ops;
        badOps.WriteSeg2 = NULL;
        CHECK(PhxDualBeginDrainPipe1Locked(&badOps, &pipe, &armedErr) == PHX_DUAL_ERR_INVALID &&
              armedErr == 0 && pipe.Pipe1Draining == 2u,
              "F7_BEGIN_DRAIN_INVALID_PRESERVES_REFCOUNT");

        /* PollDrainPipe1Passive performs strictly read-only MMIO (0 writes). */
        wBefore = hw.total_mmio_writes;
        CHECK(PhxDualPollDrainPipe1Passive(&ops, &pipe) == PHX_DUAL_OK &&
              hw.total_mmio_writes == wBefore,
              "F7_POLL_DRAIN_PASSIVE_ZERO_WRITES");

        /* SetBlank(TRUE) while draining (refcount 2) records ExplicitBlanked with 0 MMIO writes. */
        wBefore = hw.total_mmio_writes;
        CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 1) == PHX_DUAL_OK &&
              hw.total_mmio_writes == wBefore &&
              pipe.ExplicitBlanked == 1u &&
              (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] & drainBits) == drainBits,
              "F7_SET_BLANK_TRUE_AT_REFCOUNT_2_ZERO_WRITES");

        /* First EndDrain: 2 -> 1. Flips MUST STILL be rejected with PHX_DUAL_ERR_BUSY and 0 MMIO! */
        PhxDualEndDrainPipe1Locked(&pipe);
        wBefore = hw.total_mmio_writes;
        rBefore = hw.total_mmio_reads;
        CHECK(pipe.Pipe1Draining == 1u &&
              PhxDualFlipPipe1(&ops, &pipe, 0x8049000000ULL, 2560u * 4u, 0) == PHX_DUAL_ERR_BUSY &&
              hw.total_mmio_writes == wBefore && hw.total_mmio_reads == rBefore,
              "F7_FIRST_END_DRAIN_REFCOUNT_1_STILL_BLOCKS_FLIPS");

        /* Second EndDrain: 1 -> 0. Extra EndDrain is a safe no-op at 0. */
        PhxDualEndDrainPipe1Locked(&pipe);
        PhxDualEndDrainPipe1Locked(&pipe);
        CHECK(pipe.Pipe1Draining == 0u && pipe.StartBlanked == 1u && pipe.ExplicitBlanked == 1u,
              "F7_SECOND_END_DRAIN_REFCOUNT_0_KEEPS_BLANKED");

        /* Post-drain flip latches new address while honoring ExplicitBlanked==1, then SetBlank(0) unblanks. */
        CHECK(PhxDualFlipPipe1(&ops, &pipe, 0x804A000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK &&
              pipe.CurrentAddr == 0x804A000000ULL &&
              pipe.StartBlanked == 0u &&
              PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
              "F7_POST_DRAIN_FLIP_HONORS_EXPLICIT_BLANKED");
        CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK &&
              PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0 &&
              (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] & drainBits) == 0u &&
              hw.pipe0_writes == 0u,
              "F7_POST_DRAIN_SET_BLANK_0_UNBLANKS_CLEANLY");
    }
}

/* Test G: H3 partial SMU failure, underclock rollback, and COMPBUF timeout restore. */
static void test_g_h3_partial_smu_and_compbuf_rollback(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    int rc;

    /* G1: SMU accepts DCFCLK + DISPCLK then fails DPPCLK -> rollback restores 1-pipe baseline. */
    mock_hw_init(&hw, 3u);
    hw.fail_smu_partial_dpp = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    if (hw.smu_calls != 2u || hw.smu_cur_disp_khz != 660000u) {
        fprintf(stderr, "DIAG G1: rc=%d smu_calls=%u disp=%u dcf=%u dpp=%u\n",
                rc, hw.smu_calls, hw.smu_cur_disp_khz, hw.smu_cur_dcf_khz, hw.smu_cur_dpp_khz);
    }
    CHECK(rc == PHX_DUAL_ERR_SMU &&
          pipe.FailedStep == 1u &&
          hw.smu_calls == 2u &&
          hw.smu_cur_disp_khz == 660000u &&
          hw.smu_cur_dcf_khz == 400000u &&
          hw.smu_cur_dpp_khz == 700000u &&
          pipe.ActiveStageMask == 0u &&
          pipe.State == PHX_EXT_STATE_IDLE &&
          hw.pipe0_writes == 0u,
          "G1_H3_PARTIAL_SMU_FAIL_RESTORES_BASELINE_CLOCKS");

    /* G2: SMU returns underclocked DPPCLK (PhxDualSmuClockSatisfies == 0) -> rollback restores baseline. */
    mock_hw_init(&hw, 3u);
    hw.fail_smu_underclock_once = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    if (hw.smu_calls != 2u || hw.smu_cur_disp_khz != 660000u) {
        fprintf(stderr, "DIAG G2: rc=%d smu_calls=%u disp=%u dcf=%u dpp=%u\n",
                rc, hw.smu_calls, hw.smu_cur_disp_khz, hw.smu_cur_dcf_khz, hw.smu_cur_dpp_khz);
    }
    CHECK(rc == PHX_DUAL_ERR_SMU &&
          pipe.FailedStep == 1u &&
          hw.smu_calls == 2u &&
          hw.smu_cur_disp_khz == 660000u &&
          hw.smu_cur_dcf_khz == 400000u &&
          hw.smu_cur_dpp_khz == 700000u &&
          pipe.ActiveStageMask == 0u &&
          pipe.State == PHX_EXT_STATE_IDLE &&
          hw.pipe0_writes == 0u,
          "G2_H3_SMU_UNDERCLOCK_RESTORES_BASELINE_CLOCKS");

    /* G3: COMPBUF_CTRL write succeeds then poll times out -> rollback restores SavedCompbufSegments (24). */
    mock_hw_init(&hw, 3u);
    hw.fail_compbuf_timeout_once = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    if (hw.compbuf_writes != 2u || hw.compbuf_last_req != 24u) {
        fprintf(stderr, "DIAG G3: rc=%d compbuf_writes=%u last_req=%u ctrl=0x%08X\n",
                rc, hw.compbuf_writes, hw.compbuf_last_req, hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL]);
    }
    CHECK(rc == PHX_DUAL_ERR_CRB &&
          pipe.FailedStep == 3u &&
          hw.compbuf_writes == 2u &&
          hw.compbuf_last_req == 24u &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] & BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_MASK) == 24u &&
          ((hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] &
            BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
           BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT) == 24u &&
          hw.smu_cur_disp_khz == 660000u &&
          pipe.ActiveStageMask == 0u &&
          pipe.State == PHX_EXT_STATE_IDLE &&
          hw.pipe0_writes == 0u,
          "G3_H3_COMPBUF_TIMEOUT_ROLLBACK_RESTORES_SAVED_SEGMENTS");
}

/* Test H: M2 DOMAIN1 kept powered on (POWER_FORCEON=1, POWER_GATE=0) on teardown and rollback. */
static void test_h_m2_domain1_stays_powered_on(void)
{
    MockDualHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    const uint32_t cfgReg = BC250_PHX_DCN314_DOMAIN0_PG_CONFIG + BC250_PHX_DCN314_DOMAIN_PG_STRIDE;
    const uint32_t stReg = BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE;

    /* H1: Normal bring-up + teardown performs 0 DOMAIN1 power-gate-down writes. */
    mock_hw_init(&hw, 3u);
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "H1_M2_BRINGUP");
    CHECK(PhxDualTeardownPipe1(&ops, &pipe) == PHX_DUAL_OK, "H1_M2_TEARDOWN");
    if (hw.domain1_pg_off_writes != 0u || ((hw.seg2[stReg] >> 30u) & 3u) != 0u) {
        fprintf(stderr, "DIAG H1: pg_off_writes=%u pg_cfg=0x%08X pg_st=0x%08X\n",
                hw.domain1_pg_off_writes, hw.seg2[cfgReg], hw.seg2[stReg]);
    }
    CHECK(hw.domain1_pg_off_writes == 0u &&
          ((hw.seg2[stReg] >> 30u) & 3u) == 0u &&
          (hw.seg2[cfgReg] & BC250_PHX_DCN314_DOMAIN_PG_POWER_FORCEON_MASK) != 0u &&
          (hw.seg2[cfgReg] & BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) == 0u &&
          hw.pipe0_writes == 0u,
          "H1_M2_TEARDOWN_ZERO_DOMAIN1_PG_OFF_WRITES");

    /* H2: Bring-up failure rollback (DP train fail) performs 0 DOMAIN1 power-gate-down writes. */
    mock_hw_init(&hw, 3u);
    hw.fail_dp_train = 1;
    build_ops(&hw, &ops);
    build_caps_and_req(&caps, &pipe, &req, 3u);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_ERR_DP, "H2_M2_DP_FAIL");
    CHECK(hw.domain1_pg_off_writes == 0u &&
          ((hw.seg2[stReg] >> 30u) & 3u) == 0u &&
          (hw.seg2[cfgReg] & BC250_PHX_DCN314_DOMAIN_PG_POWER_FORCEON_MASK) != 0u &&
          (hw.seg2[cfgReg] & BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) == 0u &&
          hw.pipe0_writes == 0u,
          "H2_M2_ROLLBACK_ZERO_DOMAIN1_PG_OFF_WRITES");
}

int main(void)
{
    test_full_bringup_flip_readback_teardown_and_replug();
    test_precheck_compat_and_rollbacks();
    test_dml_regs_clocks_and_start_blanked();
    test_inventory_and_opm_two_targets();
    test_a_on_otg_stop_order_and_sleep_us();
    test_b_on_otg_stop_idempotency_and_start_intent();
    test_c_on_otg_stop_failure_fault_state();
    test_d_explicit_blanked_vs_start_blanked();
    test_e_drain_pipe1_for_destroy();
    test_f_c1_drain_flip_interleaving();
    test_g_h3_partial_smu_and_compbuf_rollback();
    test_h_m2_domain1_stays_powered_on();
    printf("phoenix_dual_pipe_test: %u/%u checks passed, %u failures\n",
           g_checks - g_fails, g_checks, g_fails);
    return g_fails ? 1 : 0;
}
