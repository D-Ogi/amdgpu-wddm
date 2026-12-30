/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Cross-boundary real-wiring host integration test for Phoenix DCN 3.1.4
 * multi-monitor display bring-up, retained Pipe 0 compatibility gating,
 * transactional rollback with COMPBUF and SMU baseline restore, symmetric
 * OTG stop and fault lockout, DigBe/StreamEnc register separation,
 * Pipe 1 flip/blank/drain/scanout readback, multi-OTG VSync/clone state
 * transitions, EDID exact timing comparison, and Linux v7.3 DML 3.1.4 +
 * DMUB Inbox1 wiring.
 *
 * Links real phoenix_dcn314_dp.c, phoenix_dcn314_dual.c, dpaux.c,
 * display_io.c, edid.c, phoenix_route_alloc.h, phoenix_dcn314_regs.h,
 * phoenix_dcn314_ext.h, otg_vsync.h, and nagi_phoenix.lib against a
 * register-level DCN 3.1.4 hardware model.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "phoenix_dcn314_dual.h"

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
#include "phoenix_dcn314_dp.h"
#include "phoenix_dcn314_ext.h"
#include "phoenix_dcn314_regs.h"
#include "phoenix_route_alloc.h"
#include "display_backend.h"
#include "display_io.h"
#include "dpaux.h"
#include "edid.h"
#include "dcn_2_0_1_sh_mask.h"

/* Lightweight WDK type definitions for including real otg_vsync.h on host. */
typedef long LONG;
typedef unsigned long ULONG;
typedef unsigned int UINT;
typedef UINT D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef unsigned char BOOLEAN;
typedef long long LONGLONG;
typedef union _RW_LARGE_INTEGER {
    LONGLONG QuadPart;
} LARGE_INTEGER;

#ifndef TRUE
#define TRUE ((BOOLEAN)1u)
#endif
#ifndef FALSE
#define FALSE ((BOOLEAN)0u)
#endif

static LONG InterlockedExchange(volatile LONG *Target, LONG Value)
{
    LONG oldVal = *Target;
    *Target = Value;
    return oldVal;
}

static LONG InterlockedCompareExchange(volatile LONG *Dest, LONG Exchange, LONG Comperand)
{
    LONG oldVal = *Dest;
    if (oldVal == Comperand) {
        *Dest = Exchange;
    }
    return oldVal;
}

#include "otg_vsync.h"

/* DMU seg2 watermark offsets matching phoenix_dcn314_dual.c. */
#ifndef BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A
#define BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A 0x04FDu
#define BC250_PHX_DCN314_DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL    0x0522u
#endif

#define RW_VRAM_MC_BASE         0x8000000000ULL
#define RW_VRAM_LENGTH          0x100000000ULL
#define RW_INITIAL_COMPBUF_SEGS 22u
#define RW_LIVE_DET0_SEGS       5u
#define RW_AUX_CTRL5_SEED       0xAABB5000u /* bit 12 (eDP) & bit 14 (AUX2) set */
#define RW_AUX_RX_CTRL1_SEED    0x00000123u

static unsigned g_checks = 0u;
static unsigned g_failures = 0u;

#define CHECK(cond, name) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL: %s (line %u)\n", (name), (unsigned)__LINE__); \
    } \
} while (0)

/* ============================================================================
 * Bottom-Level DCN 3.1.4 + MP1 VBIOSSMC + DMUB CW4 + AUX Hardware Model
 * ========================================================================== */

typedef struct RwAuxModel {
    uint8_t tx_buf[32];
    uint32_t tx_len;
    uint8_t rx_buf[32];
    uint32_t rx_len;
    uint32_t sw_index;
    uint32_t i2c_seg;
    uint32_t i2c_offset;
} RwAuxModel;

typedef struct RwHw {
    uint32_t seg1[0x200];
    uint32_t seg2[0x3000];
    uint32_t seg3[0x600];
    uint32_t mp1[0x400];
    uint8_t dmub_ring[NAGI_PHX_DMUB_RB_MAX_SIZE];
    RwAuxModel aux[BC250_PHX_DCN314_AUX_COUNT];
    uint8_t dpcd[0x1000];
    uint8_t dpcd_esi[16];     /* 0x02002..0x02011 (DPCD 1.4 ESI) */
    uint8_t dpcd_lttpr[8];    /* 0xF0000..0xF0007 (0 -> NACK / 0 repeaters) */
    uint8_t edid[BC250_EDID_MAX_BYTES];
    uint32_t edid_len;

    /* DML workspace allocated once per fixture so real DML 3.1.4 runs cleanly. */
    void *dml_ws;
    size_t dml_ws_size;

    /* Telemetry and invariant counters. */
    uint32_t seg1_writes;
    uint32_t seg2_writes;
    uint32_t seg3_writes;
    uint32_t mp1_writes;
    uint32_t total_hw_writes;
    uint32_t total_hw_reads;
    uint32_t domain1_pg_off_writes;
    uint32_t compbuf_writes;
    uint32_t compbuf_last_req;
    uint32_t pipe0_writes;
    uint32_t smu_calls;
    uint32_t dmub_tx_cmds;
    uint32_t dmub_alt_cmds;
    uint32_t dmub_clk_cmds;
    uint32_t dmub_last_tx_action;
    uint8_t dmub_last_clk_cmd[NAGI_PHX_DMUB_RB_CMD_SIZE];
    uint32_t dml_calls;
    uint32_t dml_last_pipe_count;
    uint32_t dml_last_det_kb;
    uint32_t dml_last_refclk_khz;
    NagiPhxDmlPipesOut dml_last_out;
    NagiPhxDmlRqDlgTtu dml_last_regs[NAGI_PHX_DML_MAX_PIPES];
    NagiPhxDmlPipesOut dml_base_out;
    uint32_t dml_base_disp_khz;
    uint32_t dml_base_dcf_khz;
    uint32_t dml_base_dpp_khz;

    uint32_t last_smu_disp_khz;
    uint32_t last_smu_dcf_khz;
    uint32_t last_smu_dpp_khz;
    uint32_t smu_cur_disp_mhz;
    uint32_t smu_cur_dcf_mhz;
    uint32_t smu_cur_dpp_mhz;

    uint32_t dp_dto1_enabled;
    uint32_t last_stream_enc_index;
    uint32_t otg1_control_writes;
    uint32_t otg1_enable_writes;
    uint32_t otg1_disable_writes;
    uint32_t otg1_cleared_while_dp_dto1_on;
    uint32_t otg1_cleared_while_dp_dto1_off;
    uint32_t otg1_cleared_while_stream_blanked;
    uint32_t otg1_writes_before_stop;
    uint32_t otg1_writes_after_stop;
    uint32_t compbuf_restored_while_det1_nonzero;
    uint32_t sleep_calls;
    uint32_t sleep_total_us;
    uint32_t stall_calls;
    uint32_t stall_total_us;
    uint32_t in_otg1_stop_wait;
    uint32_t otg1_stop_sleep_calls;
    uint32_t otg1_stop_sleep_us;
    uint32_t lttpr_probe_reads;
    uint32_t aux_rx_ctrl1_timeout_writes;
    uint32_t dp_post_idle_checks;
    uint32_t dp_eq_locked;
    uint32_t hdcp_dpcd_touches;

    /* DIG BE vs FE/Stream instance separation audit. */
    uint32_t audit_dig_sep;
    uint32_t audit_expected_be;
    uint32_t audit_expected_fe;
    uint32_t audit_dig_bad_writes;
    uint32_t audit_be_writes;
    uint32_t audit_fe_writes;

    /* Delayed hardware transitions. */
    uint32_t otg1_stop_delay_reads;
    uint32_t otg1_stop_reads_left;
    uint32_t hubp1_drain_delay_reads;
    uint32_t hubp1_drain_reads_left;
    uint32_t vid_stream_clear_reads;
    uint32_t dmub_poll_counter;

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

    /* Fault injection controls. */
    int fail_dccg_write;
    int fail_hubp1_write;
    int fail_compbuf_timeout_once;
    int fail_dp_train_cr;
    int fail_dp_train_eq;
    int fail_dp_post_idle;
    int fail_dp_unblank;
    int fail_otg1_enable;
    int fail_otg1_stop_stuck;
    int fail_hubp1_drain;
    int fail_smu_underclock;
    int fail_smu_underclock_once;
    int fail_smu_partial_dpp_once;
    int dmub_alt_is_usb;
    int dmub_alt_is_dp4;
    int hold_hubp1_flip_pending;
} RwHw;

static void rw_edid_fix_checksum(uint8_t block[128])
{
    uint32_t i;
    uint32_t sum = 0u;
    for (i = 0u; i < 127u; i++) {
        sum += block[i];
    }
    block[127] = (uint8_t)((0x100u - (sum & 0xFFu)) & 0xFFu);
}

static void rw_edid_write_dtd(uint8_t dst[18],
                              uint32_t pclk10khz,
                              uint32_t hActive,
                              uint32_t hBlank,
                              uint32_t vActive,
                              uint32_t vBlank,
                              uint32_t hSyncOff,
                              uint32_t hSyncW,
                              uint32_t vSyncOff,
                              uint32_t vSyncW,
                              uint8_t flags)
{
    memset(dst, 0, 18u);
    dst[0] = (uint8_t)(pclk10khz & 0xFFu);
    dst[1] = (uint8_t)((pclk10khz >> 8u) & 0xFFu);
    dst[2] = (uint8_t)(hActive & 0xFFu);
    dst[3] = (uint8_t)(hBlank & 0xFFu);
    dst[4] = (uint8_t)(((hActive >> 4u) & 0xF0u) | ((hBlank >> 8u) & 0x0Fu));
    dst[5] = (uint8_t)(vActive & 0xFFu);
    dst[6] = (uint8_t)(vBlank & 0xFFu);
    dst[7] = (uint8_t)(((vActive >> 4u) & 0xF0u) | ((vBlank >> 8u) & 0x0Fu));
    dst[8] = (uint8_t)(hSyncOff & 0xFFu);
    dst[9] = (uint8_t)(hSyncW & 0xFFu);
    dst[10] = (uint8_t)(((vSyncOff & 0x0Fu) << 4u) | (vSyncW & 0x0Fu));
    dst[11] = (uint8_t)((((hSyncOff >> 8u) & 0x03u) << 6u) |
                        (((hSyncW >> 8u) & 0x03u) << 4u) |
                        (((vSyncOff >> 4u) & 0x03u) << 2u) |
                        ((vSyncW >> 4u) & 0x03u));
    dst[17] = flags;
}

static void rw_build_edid_2560x1440(uint8_t out[128])
{
    static const uint8_t kHdr[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u };
    memset(out, 0, 128u);
    memcpy(out, kHdr, 8u);
    out[8] = 0x10u;
    out[9] = 0xACu;
    out[18] = 1u;
    out[19] = 4u;
    out[20] = 0xA5u;
    out[21] = 60u;
    out[22] = 34u;
    out[23] = 0x78u;
    out[24] = 0x06u;
    /* 2560x1440@60 Hz: 241.50 MHz, hblank=160, vblank=41, hsync=48/32, vsync=3/5 */
    rw_edid_write_dtd(out + 54u, 24150u, 2560u, 160u, 1440u, 41u, 48u, 32u, 3u, 5u, 0x1Eu);
    rw_edid_fix_checksum(out);
}

static void rw_build_edid_dual_1080p(uint8_t out[128])
{
    static const uint8_t kHdr[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u };
    memset(out, 0, 128u);
    memcpy(out, kHdr, 8u);
    out[8] = 0x10u;
    out[9] = 0xACu;
    out[18] = 1u;
    out[19] = 4u;
    out[20] = 0xA5u;
    out[21] = 53u;
    out[22] = 30u;
    out[23] = 0x78u;
    out[24] = 0x06u;
    /* DTD 1: 1920x1080@60 Hz, 148.50 MHz, hblank=280, vblank=45, +H +V */
    rw_edid_write_dtd(out + 54u, 14850u, 1920u, 280u, 1080u, 45u, 88u, 44u, 4u, 5u, 0x1Eu);
    /* DTD 2: 1920x1080@120 Hz, 297.00 MHz, hblank=280, vblank=45, +H +V */
    rw_edid_write_dtd(out + 72u, 29700u, 1920u, 280u, 1080u, 45u, 88u, 44u, 4u, 5u, 0x1Eu);
    rw_edid_fix_checksum(out);
}

static NagiPhxDmlModeIn rw_make_panel_144hz_dml(void)
{
    NagiPhxDmlModeIn m;
    memset(&m, 0, sizeof(m));
    m.h_active = 1600u;
    m.v_active = 2560u;
    m.h_total = 1820u;
    m.v_total = 2690u;
    m.h_blank_end = 160u;
    m.h_blank_start = 1760u;
    m.v_blank_end = 110u;
    m.v_blank_start = 2670u;
    m.h_sync_width = 32u;
    m.v_sync_width = 8u;
    m.pixel_clock_khz = 704990u;
    m.pitch_pixels = 1600u;
    m.bpp = 32u;
    m.rotation_deg = 0u;
    m.dram_channels = 4u;
    m.dram_width_bits = 32u;
    m.output_type = NAGI_PHX_DML_OUT_EDP;
    return m;
}

static PHX_EXT_LINK_TIMING rw_make_ext_2560x1440_timing(void)
{
    PHX_EXT_LINK_TIMING t;
    memset(&t, 0, sizeof(t));
    t.PixelClockKhz = 241500u;
    t.DpDtoRefclkKhz = BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ;
    t.HActive = 2560u;
    t.HTotal = 2720u;
    t.HBlankEnd = 112u;
    t.HBlankStart = 2672u;
    t.HSyncWidth = 32u;
    t.HSyncPolNeg = 0u;
    t.VActive = 1440u;
    t.VTotal = 1481u;
    t.VBlankEnd = 38u;
    t.VBlankStart = 1478u;
    t.VSyncWidth = 5u;
    t.VSyncPolNeg = 0u;
    t.Bpc = 8u;
    t.OdmCombine = 0u;
    return t;
}

static void rw_copy_dml_to_enc_in(const NagiPhxDmlRqDlgTtu *src,
                                  BC250_PHX_DCN314_RQ_DLG_TTU_IN *dst)
{
    memset(dst, 0, sizeof(*dst));
    dst->Plane1BaseAddress = src->plane1_base_address;
    dst->DrqExpansionMode = src->drq_expansion_mode;
    dst->PrqExpansionMode = src->prq_expansion_mode;
    dst->MrqExpansionMode = src->mrq_expansion_mode;
    dst->CrqExpansionMode = src->crq_expansion_mode;
    dst->RqLChunkSize = src->rq_l_chunk_size;
    dst->RqLMinChunkSize = src->rq_l_min_chunk_size;
    dst->RqLMetaChunkSize = src->rq_l_meta_chunk_size;
    dst->RqLMinMetaChunkSize = src->rq_l_min_meta_chunk_size;
    dst->RqLDpteGroupSize = src->rq_l_dpte_group_size;
    dst->RqLMpteGroupSize = src->rq_l_mpte_group_size;
    dst->RqLSwathHeight = src->rq_l_swath_height;
    dst->RqLPteRowHeightLinear = src->rq_l_pte_row_height_linear;
    dst->RqCChunkSize = src->rq_c_chunk_size;
    dst->RqCMinChunkSize = src->rq_c_min_chunk_size;
    dst->RqCMetaChunkSize = src->rq_c_meta_chunk_size;
    dst->RqCMinMetaChunkSize = src->rq_c_min_meta_chunk_size;
    dst->RqCDpteGroupSize = src->rq_c_dpte_group_size;
    dst->RqCSwathHeight = src->rq_c_swath_height;
    dst->RqCPteRowHeightLinear = src->rq_c_pte_row_height_linear;
    dst->RefcycHBlankEnd = src->refcyc_h_blank_end;
    dst->DlgVblankEnd = src->dlg_vblank_end;
    dst->MinDstYNextStart = src->min_dst_y_next_start;
    dst->RefcycPerHtotal = src->refcyc_per_htotal;
    dst->RefcycXAfterScaler = src->refcyc_x_after_scaler;
    dst->DstYAfterScaler = src->dst_y_after_scaler;
    dst->RefFreqToPixFreq = src->ref_freq_to_pix_freq;
    dst->DstYPrefetch = src->dst_y_prefetch;
    dst->VratioPrefetch = src->vratio_prefetch;
    dst->VratioPrefetchC = src->vratio_prefetch_c;
    dst->DstYPerVmVblank = src->dst_y_per_vm_vblank;
    dst->DstYPerRowVblank = src->dst_y_per_row_vblank;
    dst->RefcycPerPteGroupVblankL = src->refcyc_per_pte_group_vblank_l;
    dst->RefcycPerPteGroupVblankC = src->refcyc_per_pte_group_vblank_c;
    dst->RefcycPerMetaChunkVblankL = src->refcyc_per_meta_chunk_vblank_l;
    dst->RefcycPerMetaChunkVblankC = src->refcyc_per_meta_chunk_vblank_c;
    dst->DstYPerVmFlip = src->dst_y_per_vm_flip;
    dst->DstYPerRowFlip = src->dst_y_per_row_flip;
    dst->RefcycPerPteGroupFlipL = src->refcyc_per_pte_group_flip_l;
    dst->RefcycPerMetaChunkFlipL = src->refcyc_per_meta_chunk_flip_l;
    dst->DstYPerPteRowNomL = src->dst_y_per_pte_row_nom_l;
    dst->RefcycPerPteGroupNomL = src->refcyc_per_pte_group_nom_l;
    dst->DstYPerPteRowNomC = src->dst_y_per_pte_row_nom_c;
    dst->RefcycPerPteGroupNomC = src->refcyc_per_pte_group_nom_c;
    dst->DstYPerMetaRowNomL = src->dst_y_per_meta_row_nom_l;
    dst->RefcycPerMetaChunkNomL = src->refcyc_per_meta_chunk_nom_l;
    dst->DstYPerMetaRowNomC = src->dst_y_per_meta_row_nom_c;
    dst->RefcycPerMetaChunkNomC = src->refcyc_per_meta_chunk_nom_c;
    dst->RefcycPerLineDeliveryPreL = src->refcyc_per_line_delivery_pre_l;
    dst->RefcycPerLineDeliveryPreC = src->refcyc_per_line_delivery_pre_c;
    dst->RefcycPerLineDeliveryL = src->refcyc_per_line_delivery_l;
    dst->RefcycPerLineDeliveryC = src->refcyc_per_line_delivery_c;
    dst->RefcycPerVmDmdata = src->refcyc_per_vm_dmdata;
    dst->VreadyAtOrAfterVsync = src->vready_at_or_after_vsync;
    dst->QosLevelLowWm = src->qos_level_low_wm;
    dst->QosLevelHighWm = src->qos_level_high_wm;
    dst->MinTtuVblank = src->min_ttu_vblank;
    dst->QosLevelFlip = src->qos_level_flip;
    dst->RefcycPerReqDeliveryL = src->refcyc_per_req_delivery_l;
    dst->RefcycPerReqDeliveryPreL = src->refcyc_per_req_delivery_pre_l;
    dst->QosLevelFixedL = src->qos_level_fixed_l;
    dst->QosRampDisableL = src->qos_ramp_disable_l;
    dst->RefcycPerReqDeliveryC = src->refcyc_per_req_delivery_c;
    dst->RefcycPerReqDeliveryPreC = src->refcyc_per_req_delivery_pre_c;
    dst->QosLevelFixedC = src->qos_level_fixed_c;
    dst->QosRampDisableC = src->qos_ramp_disable_c;
    dst->RefcycPerReqDeliveryCur0 = src->refcyc_per_req_delivery_cur0;
    dst->RefcycPerReqDeliveryPreCur0 = src->refcyc_per_req_delivery_pre_cur0;
    dst->QosLevelFixedCur0 = src->qos_level_fixed_cur0;
    dst->QosRampDisableCur0 = src->qos_ramp_disable_cur0;
    dst->RefcycPerReqDeliveryPreCur1 = src->refcyc_per_req_delivery_pre_cur1;
}

static int rw_hw_init(RwHw *hw, uint32_t liveDet0, uint32_t globalTimerCntl)
{
    NagiPhxDmlPipesIn dmlIn;
    NagiPhxDmlPipesOut dmlOut;
    NagiPhxDmlRqDlgTtu dmlRegs[NAGI_PHX_DML_MAX_PIPES];
    BC250_PHX_DCN314_RQ_DLG_TTU_IN encIn;
    BC250_PHX_DCN314_RQ_DLG_TTU_REGS encRegs;
    uint32_t refclkKhz;
    uint32_t cw4Base29;
    uint32_t k;

    memset(hw, 0, sizeof(*hw));
    hw->dml_ws_size = nagi_phx_dml314_workspace_size();
    if (hw->dml_ws_size == 0u) {
        return 0;
    }
    hw->dml_ws = calloc(1u, hw->dml_ws_size);
    if (hw->dml_ws == NULL) {
        return 0;
    }

    rw_build_edid_2560x1440(hw->edid);
    hw->edid_len = 128u;
    hw->dmub_alt_is_usb = 0;
    hw->dmub_alt_is_dp4 = 1;

    /* Run REAL 1-pipe AMD DML 3.1.4 to seed realistic live Pipe 0 hardware registers. */
    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL] = globalTimerCntl;
    refclkKhz = Bc250PhxDcn314DecodeDchubRefclkKhz(globalTimerCntl);

    memset(&dmlIn, 0, sizeof(dmlIn));
    dmlIn.pipe_count = 1u;
    dmlIn.det_size_kb = liveDet0 * NAGI_PHX_DML_DET_SEG_KB;
    dmlIn.modes[0] = rw_make_panel_144hz_dml();
    memset(&dmlOut, 0, sizeof(dmlOut));
    memset(dmlRegs, 0, sizeof(dmlRegs));
    if (nagi_phx_dml314_calc_rq_dlg_ttu_pipes(hw->dml_ws, hw->dml_ws_size,
                                              &dmlIn, refclkKhz, &dmlOut, dmlRegs) != 0 ||
        dmlOut.supported == 0u) {
        free(hw->dml_ws);
        hw->dml_ws = NULL;
        return 0;
    }
    rw_copy_dml_to_enc_in(&dmlRegs[0], &encIn);
    if (!Bc250PhxDcn314EncodeRqDlgTtu(&encIn, &encRegs)) {
        free(hw->dml_ws);
        hw->dml_ws = NULL;
        return 0;
    }

    hw->dml_base_out = dmlOut;
    hw->dml_base_disp_khz = dmlOut.dispclk_khz;
    hw->dml_base_dcf_khz = dmlOut.dcfclk_khz;
    hw->dml_base_dpp_khz = PhxDualComputeSmuDppclkKhz(&dmlOut, 1u);

    /* Populate Pipe 0 live registers from real 1-pipe DML 3.1.4 output. */
    hw->seg1[BC250_PHX_DCN314_DPPCLK_DTO_CTRL] = 0x00000003u; /* Pipe 0 DTO on */
    hw->seg1[BC250_PHX_DCN314_DPPCLK0_DTO_PARAM] = (0xFFu << 16u) | 0xFFu;
    hw->seg1[BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV] = 0x00000006u; /* Pipe 0 K1=0, K2=3 */

    hw->seg2[BC250_PHX_DCN314_DOMAIN0_PG_STATUS] = 0u; /* DOMAIN0 ON */
    hw->seg2[BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE] =
        (2u << BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT); /* DOMAIN1 OFF */
    hw->seg2[BC250_PHX_DCN314_DOMAIN0_PG_STATUS + 2u * BC250_PHX_DCN314_DOMAIN_PG_STRIDE] =
        (2u << BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT);
    hw->seg2[BC250_PHX_DCN314_DOMAIN0_PG_STATUS + 3u * BC250_PHX_DCN314_DOMAIN_PG_STRIDE] =
        (2u << BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT);

    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL] =
        (liveDet0 & 0x7u) | ((liveDet0 & 0x7u) << BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT);
    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] =
        RW_INITIAL_COMPBUF_SEGS |
        (RW_INITIAL_COMPBUF_SEGS << BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT);

    hw->seg2[BC250_PHX_DCN314_HUBP0_DCSURF_ADDR_CONFIG] = 0x00010042u;
    hw->seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL] =
        (encRegs.VreadyAtOrAfterVsync != 0u) ? BC250_PHX_DCN314_DCHUBP_CNTL_VREADY_AFTER_VSYNC : 0u;
    hw->seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG] = encRegs.ReqSizeConfig;
    hw->seg2[BC250_PHX_DCN314_HUBPREQ0_REF_FREQ_TO_PIX_FREQ] = encRegs.RefFreqToPixFreq;
    hw->seg2[BC250_PHX_DCN314_HUBPREQ0_DCN_GLOBAL_TTU_CNTL] = encRegs.GlobalTtuCntl;
    hw->seg2[BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL0] = encRegs.Surf0TtuCntl0;
    hw->seg2[BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM] = dmlRegs[0].vstartup_start;
    hw->seg2[BC250_PHX_DCN314_OTG0_CONTROL] =
        BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK |
        BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL] = 0u;
    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A] = 0x0240u;
    hw->seg2[BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A] = 0x0500u;

    /* AUX0..4 enabled with RX timeout seed; eDP AUX0 pad bit 12 preserved. */
    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        hw->seg2[BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE] = 1u;
        hw->seg2[BC250_PHX_DCN314_DP_AUX0_AUX_DPHY_RX_CONTROL1 + k * BC250_PHX_DCN314_AUX_STRIDE] =
            RW_AUX_RX_CTRL1_SEED;
        hw->seg2[BC250_PHX_DCN314_HPD0_DC_HPD_CONTROL + k * BC250_PHX_DCN314_HPD_STRIDE] =
            BC250_PHX_DCN314_HPD_EN_MASK;
    }
    hw->seg2[BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS] =
        BC250_PHX_DCN314_HPD_SENSE_MASK | BC250_PHX_DCN314_HPD_SENSE_DELAYED_MASK;
    hw->seg2[BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS + 2u * BC250_PHX_DCN314_HPD_STRIDE] =
        BC250_PHX_DCN314_HPD_SENSE_MASK | BC250_PHX_DCN314_HPD_SENSE_DELAYED_MASK;
    hw->seg2[BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5] = RW_AUX_CTRL5_SEED;

    /* MPCC1 initially idle (DMU Seg 3). */
    hw->seg3[BC250_PHX_DCN314_MPCC0_STATUS + BC250_PHX_DCN314_MPCC_STRIDE] =
        BC250_PHX_DCN314_MPCC_STATUS_IDLE_MASK;

    /* DMCUB CW4 + Inbox1 live ready state (DMU Seg 2). */
    cw4Base29 = BC250_PHX_DCN314_DMCUB_CW4_BASE & BC250_PHX_DCN314_DMCUB_CW4_TOP_ADDRESS_MASK;
    hw->seg2[BC250_PHX_DCN314_DMCUB_CNTL] = NAGI_PHX_DMCUB_CNTL_ENABLE_MASK;
    hw->seg2[BC250_PHX_DCN314_DMCUB_SCRATCH0] =
        NAGI_PHX_DMCUB_SCRATCH0_DAL_FW_MASK | NAGI_PHX_DMCUB_SCRATCH0_MAILBOX_MASK;
    hw->seg2[BC250_PHX_DCN314_DMCUB_REGION3_CW4_BASE_ADDRESS] = cw4Base29;
    hw->seg2[BC250_PHX_DCN314_DMCUB_REGION3_CW4_TOP_ADDRESS] =
        BC250_PHX_DCN314_DMCUB_CW4_ENABLE_MASK |
        ((cw4Base29 + 0x100000u) & NAGI_PHX_DMUB_CW4_ADDR_MASK);
    hw->seg2[BC250_PHX_DCN314_DMCUB_REGION3_CW4_OFFSET] = 0xF0000000u;
    hw->seg2[BC250_PHX_DCN314_DMCUB_REGION3_CW4_OFFSET_HIGH] = 0x00000080u;
    hw->seg2[BC250_PHX_DCN314_DMCUB_INBOX1_BASE_ADDRESS] = BC250_PHX_DCN314_DMCUB_CW4_BASE;
    hw->seg2[BC250_PHX_DCN314_DMCUB_INBOX1_SIZE] = NAGI_PHX_DMUB_RB_DEFAULT_SIZE;
    hw->seg2[BC250_PHX_DCN314_DMCUB_INBOX1_WPTR] = 0u;
    hw->seg2[BC250_PHX_DCN314_DMCUB_INBOX1_RPTR] = 0u;

    /* MP1 VBIOSSMC mailbox initially idle (RESULT_OK). */
    hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_91] = BC250_PHX_VBIOSSMC_RESULT_OK;

    /* External DP sink DPCD defaults (DP 1.4, HBR2 4-lane, TPS3+TPS4, 0 LTTPR). */
    hw->dpcd[0x000] = 0x14u;
    hw->dpcd[0x001] = PHX_DP_RATE_HBR2;
    hw->dpcd[0x002] = 0xC4u; /* 4 lanes + enhanced framing + TPS3 */
    hw->dpcd[0x003] = 0x80u; /* TPS4 */
    hw->dpcd[0x00E] = 0x00u; /* TrainingRdInterval = 0 (100 us CR, 400 us EQ) */
    hw->dpcd[0x200] = 0x01u; /* SINK_COUNT = 1 */
    hw->dpcd[0x600] = 0x01u; /* Power state D0 */
    hw->dpcd_esi[0] = 0x01u; /* 0x2002 SINK_COUNT_ESI = 1 */
    hw->dpcd_esi[1] = 0x00u; /* 0x2003 DEVICE_SERVICE_IRQ_ESI0 */
    return 1;
}

static void rw_hw_destroy(RwHw *hw)
{
    if (hw != NULL && hw->dml_ws != NULL) {
        free(hw->dml_ws);
        hw->dml_ws = NULL;
    }
}

static int rw_is_pipe0_seg2(uint32_t off)
{
    if (off == BC250_PHX_DCN314_PHYASYMCLK_CLOCK_CNTL ||
        off == BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DOMAIN0_PG_CONFIG &&
        off < (BC250_PHX_DCN314_DOMAIN0_PG_CONFIG + BC250_PHX_DCN314_DOMAIN_PG_STRIDE)) {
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
    if (off >= BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS &&
        off < (BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS + BC250_PHX_DCN314_HPD_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL &&
        off < (BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + BC250_PHX_DCN314_AUX_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DIG0_DIG_FE_CNTL &&
        off < (BC250_PHX_DCN314_DIG0_DIG_FE_CNTL + BC250_PHX_DCN314_DIG_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_DC_GPIO_DDC1_MASK &&
        off < (BC250_PHX_DCN314_DC_GPIO_DDC1_MASK + BC250_PHX_DCN314_DDC_GPIO_STRIDE)) {
        return 1;
    }
    if (off >= BC250_PHX_DCN314_PWRSEQ0_PANEL_PWRSEQ_CNTL &&
        off <= (BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK + 3u)) {
        return 1;
    }
    return 0;
}

static void rw_dpcd_update_training_status(RwHw *hw, uint8_t out6[6])
{
    uint8_t lanes = hw->dpcd[PHX_DPCD_LANE_COUNT_SET] & 0x1Fu;
    uint8_t pat = hw->dpcd[PHX_DPCD_TRAINING_PATTERN_SET] & 0x0Fu;
    uint8_t curVs = hw->dpcd[PHX_DPCD_TRAINING_LANE0_SET] & 0x03u;
    uint8_t i;

    memset(out6, 0, 6u);
    if (lanes > 4u) {
        lanes = 4u;
    }
    if (pat == 1u) {
        /* Clock Recovery (TPS1). */
        hw->dp_eq_locked = 0u;
        if (hw->fail_dp_train_cr != 0) {
            uint8_t reqVs = (curVs < 3u) ? (uint8_t)(curVs + 1u) : 3u;
            uint8_t adj = (uint8_t)(reqVs | (reqVs << 4u));
            out6[4] = adj;
            out6[5] = adj;
        } else {
            for (i = 0u; i < lanes; i++) {
                out6[i >> 1u] |= (uint8_t)(0x01u << ((i & 1u) * 4u));
            }
        }
    } else if (pat == 2u || pat == 3u || pat == 7u) {
        /* Channel Equalization (TPS2 / TPS3 / TPS4). */
        for (i = 0u; i < lanes; i++) {
            out6[i >> 1u] |= (uint8_t)(0x01u << ((i & 1u) * 4u));
        }
        if (hw->fail_dp_train_eq == 0) {
            for (i = 0u; i < lanes; i++) {
                out6[i >> 1u] |= (uint8_t)(0x07u << ((i & 1u) * 4u));
            }
            out6[2] = 0x01u; /* INTERLANE_ALIGN_DONE */
            hw->dp_eq_locked = 1u;
        } else {
            hw->dp_eq_locked = 0u;
        }
    } else {
        /* TPS_NONE (video idle): 5 ms post-idle link check. */
        hw->dp_post_idle_checks++;
        if (hw->fail_dp_post_idle == 0 && hw->dp_eq_locked != 0u) {
            for (i = 0u; i < lanes; i++) {
                out6[i >> 1u] |= (uint8_t)(0x07u << ((i & 1u) * 4u));
            }
            out6[2] = 0x01u;
        }
    }

    hw->dpcd[0x202] = out6[0];
    hw->dpcd[0x203] = out6[1];
    hw->dpcd[0x204] = out6[2];
    hw->dpcd[0x205] = out6[3];
    hw->dpcd[0x206] = out6[4];
    hw->dpcd[0x207] = out6[5];
    hw->dpcd_esi[10] = out6[0]; /* 0x200C */
    hw->dpcd_esi[11] = out6[1]; /* 0x200D */
    hw->dpcd_esi[12] = out6[2]; /* 0x200E */
}

static void rw_aux_execute(RwHw *hw, uint32_t eng)
{
    RwAuxModel *a = &hw->aux[eng];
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

    /* Trap any HDCP DPCD access (0x68000..0x69FFF) and NACK immediately. */
    if ((cmd == 0x8u || cmd == 0x9u) &&
        addr <= PHX_DPCD_HDCP_RANGE_END &&
        (len == 0u || (addr + len - 1u) >= PHX_DPCD_HDCP_RANGE_START)) {
        hw->hdcp_dpcd_touches++;
        a->rx_buf[0] = 0x10u; /* AUX_NACK */
        a->rx_len = 1u;
        hw->seg2[base + 4u] = DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK |
                              Bc250DispField(DP_AUX0_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT_MASK, a->rx_len);
        return;
    }

    a->rx_buf[0] = 0x00u; /* AUX_ACK */
    a->rx_len = 1u;

    if (cmd == 0x9u) {
        if (addr >= PHX_DPCD_LTTPR_REV && addr < (PHX_DPCD_LTTPR_REV + 8u)) {
            hw->lttpr_probe_reads++;
            if (hw->dpcd_lttpr[0] == 0u) {
                a->rx_buf[0] = 0x10u; /* AUX_NACK: no LTTPR repeaters */
                a->rx_len = 1u;
            } else {
                for (i = 0u; i < len && (1u + i) < sizeof(a->rx_buf); i++) {
                    uint32_t idx = (addr - PHX_DPCD_LTTPR_REV) + i;
                    a->rx_buf[a->rx_len++] = (idx < sizeof(hw->dpcd_lttpr)) ? hw->dpcd_lttpr[idx] : 0u;
                }
            }
        } else if (addr == PHX_DPCD_LANE0_1_STATUS && len == 6u) {
            uint8_t st[6];
            rw_dpcd_update_training_status(hw, st);
            for (i = 0u; i < 6u; i++) {
                a->rx_buf[a->rx_len++] = st[i];
            }
        } else if (addr >= PHX_DPCD_SINK_COUNT_ESI && addr < (PHX_DPCD_SINK_COUNT_ESI + 16u)) {
            for (i = 0u; i < len && (1u + i) < sizeof(a->rx_buf); i++) {
                uint32_t idx = (addr - PHX_DPCD_SINK_COUNT_ESI) + i;
                a->rx_buf[a->rx_len++] = (idx < sizeof(hw->dpcd_esi)) ? hw->dpcd_esi[idx] : 0u;
            }
        } else {
            for (i = 0u; i < len && (1u + i) < sizeof(a->rx_buf); i++) {
                uint32_t ra = addr + i;
                a->rx_buf[a->rx_len++] = (ra < sizeof(hw->dpcd)) ? hw->dpcd[ra] : 0u;
            }
        }
    } else if (cmd == 0x8u) {
        for (i = 0u; i < len && (4u + i) < a->tx_len; i++) {
            uint32_t wa = addr + i;
            uint8_t b = a->tx_buf[4u + i];
            if (wa == PHX_DPCD_DEVICE_SERVICE_IRQ_VECTOR) {
                hw->dpcd[wa] &= (uint8_t)(~b); /* W1C */
            } else if (wa == PHX_DPCD_DEVICE_SERVICE_IRQ_ESI0) {
                hw->dpcd_esi[1] &= (uint8_t)(~b); /* W1C */
            } else if (wa < sizeof(hw->dpcd)) {
                hw->dpcd[wa] = b;
            }
        }
    } else if ((cmd & 0x8u) == 0u) {
        uint32_t isRead = (cmd & 0x1u);
        if (!isRead && addr == 0x30u && a->tx_len >= 5u) {
            a->i2c_seg = a->tx_buf[4];
        } else if (!isRead && addr == 0x50u && a->tx_len >= 5u) {
            a->i2c_offset = a->tx_buf[4];
        } else if (isRead && addr == 0x50u) {
            for (i = 0u; i < len && (1u + i) < sizeof(a->rx_buf); i++) {
                uint32_t pos = (a->i2c_seg * 256u) + a->i2c_offset + i;
                a->rx_buf[a->rx_len++] = (pos < hw->edid_len) ? hw->edid[pos] : 0u;
            }
            a->i2c_offset += len;
        }
    }

    hw->seg2[base + 4u] = DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK |
                          Bc250DispField(DP_AUX0_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT_MASK, a->rx_len);
}

static int rw_read_seg1(void *ctx, uint32_t off, uint32_t *out)
{
    RwHw *hw = (RwHw *)ctx;
    if (off >= 0x200u) return -1;
    hw->total_hw_reads++;
    *out = hw->seg1[off];
    return 0;
}

static int rw_write_seg1(void *ctx, uint32_t off, uint32_t val)
{
    RwHw *hw = (RwHw *)ctx;
    uint32_t k;

    if (off >= 0x200u) return -1;
    if (hw->fail_dccg_write != 0 &&
        (off == (BC250_PHX_DCN314_DPPCLK0_DTO_PARAM + 1u) ||
         off == BC250_PHX_DCN314_DPPCLK_DTO_CTRL)) {
        return -1;
    }
    hw->seg1_writes++;
    hw->total_hw_writes++;
    if (off == BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL ||
        off == BC250_PHX_DCN314_DP_DTO0_PHASE ||
        off == BC250_PHX_DCN314_DP_DTO0_MODULO ||
        off == BC250_PHX_DCN314_DPPCLK0_DTO_PARAM) {
        hw->pipe0_writes++;
    }
    if (off == BC250_PHX_DCN314_DPPCLK_DTO_CTRL && ((val ^ hw->seg1[off]) & 0x0Fu) != 0u) {
        hw->pipe0_writes++;
    }
    if (off == BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV && ((val ^ hw->seg1[off]) & 0x07u) != 0u) {
        hw->pipe0_writes++;
    }
    for (k = 1u; k < BC250_PHX_DCN314_OTG_COUNT; k++) {
        uint32_t pixCntl = BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + k * BC250_PHX_DCN314_DCCG_OTG_STRIDE;
        if (off == pixCntl) {
            if ((val & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u) {
                val |= BC250_PHX_DCN314_PIXRATE_DPDTO0_EN_STATUS;
                if (k == 1u) {
                    hw->dp_dto1_enabled = 1u;
                }
            } else {
                val &= ~BC250_PHX_DCN314_PIXRATE_DPDTO0_EN_STATUS;
                if (k == 1u) {
                    hw->dp_dto1_enabled = 0u;
                }
            }
        }
    }
    hw->seg1[off] = val;
    return 0;
}

static void rw_c1_inject_flip(RwHw *hw, uint64_t addr)
{
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t wBefore = hw->total_hw_writes;
    uint32_t rBefore = hw->total_hw_reads;

    hw->c1_last_flip_rc = PhxDualFlipPipe1(hw->c1_ops, hw->c1_pipe, addr, 2560u * 4u, 0);
    hw->c1_flip_mmio_delta = (hw->total_hw_writes - wBefore) + (hw->total_hw_reads - rBefore);
    hw->c1_cntl_after_inject = hw->seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff];
    hw->c1_injected_count++;
}

static void rw_c1_inject_blank(RwHw *hw, int blank)
{
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t wBefore = hw->total_hw_writes;

    hw->c1_last_blank_rc = PhxDualSetBlankPipe1(hw->c1_ops, hw->c1_pipe, blank);
    hw->c1_blank_mmio_delta = hw->total_hw_writes - wBefore;
    hw->c1_cntl_after_blank = hw->seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff];
}

static int rw_read_seg2(void *ctx, uint32_t off, uint32_t *out)
{
    RwHw *hw = (RwHw *)ctx;
    uint32_t k;
    if (off >= 0x3000u) return -1;
    hw->total_hw_reads++;

    /* Simulated DMCUB processing Inbox1 commands when RPTR is polled. */
    if (off == BC250_PHX_DCN314_DMCUB_INBOX1_RPTR) {
        uint32_t rptr = hw->seg2[BC250_PHX_DCN314_DMCUB_INBOX1_RPTR];
        uint32_t wptr = hw->seg2[BC250_PHX_DCN314_DMCUB_INBOX1_WPTR];
        if (rptr != wptr) {
            if (hw->dmub_poll_counter == 0u) {
                hw->dmub_poll_counter = 1u;
            } else {
                uint8_t *slot = &hw->dmub_ring[rptr];
                if (slot[0] == NAGI_PHX_DMUB_CMD_VBIOS) {
                    if (slot[1] == NAGI_PHX_DMUB_VBIOS_DIG1_TRANSMITTER_CONTROL) {
                        hw->dmub_tx_cmds++;
                        hw->dmub_last_tx_action = slot[5];
                    } else if (slot[1] == NAGI_PHX_DMUB_VBIOS_TRANSMITTER_QUERY_DP_ALT) {
                        hw->dmub_alt_cmds++;
                        slot[5] = (uint8_t)(hw->dmub_alt_is_usb ? 1u : 0u);
                        slot[6] = 0u;
                        slot[7] = (uint8_t)(hw->dmub_alt_is_dp4 ? 1u : 0u);
                    }
                } else if (slot[0] == NAGI_PHX_DMUB_CMD_CLK_MGR &&
                           slot[1] == NAGI_PHX_DMUB_CLK_MGR_NOTIFY_CLOCKS) {
                    hw->dmub_clk_cmds++;
                    memcpy(hw->dmub_last_clk_cmd, slot, NAGI_PHX_DMUB_RB_CMD_SIZE);
                }
                hw->seg2[BC250_PHX_DCN314_DMCUB_INBOX1_RPTR] = wptr;
                hw->dmub_poll_counter = 0u;
            }
        }
        *out = hw->seg2[off];
        return 0;
    }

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
                hw->in_otg1_stop_wait = 0u;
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
            rw_c1_inject_flip(hw, RW_VRAM_MC_BASE + 0x41000000ULL);
        }
        cur = hw->seg2[off];
        if ((cur & drainMask) == drainMask &&
            (cur & BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) == 0u &&
            hw->fail_hubp1_drain == 0) {
            if (hw->hubp1_drain_reads_left > 0u) {
                hw->hubp1_drain_reads_left--;
            } else {
                cur |= BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ;
                hw->seg2[off] = cur;
                if (hw->c1_hook_mode == 3u) {
                    hw->c1_hook_mode = 0u;
                    rw_c1_inject_flip(hw, RW_VRAM_MC_BASE + 0x45000000ULL);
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
            if (hw->vid_stream_clear_reads > 0u) {
                hw->vid_stream_clear_reads--;
            } else {
                hw->seg2[vidReg] &= ~BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
            }
        }
        if (off == fifoReg) {
            if ((hw->seg2[fifoReg] & BC250_PHX_DCN314_DIG_FIFO_RESET_MASK) != 0u) {
                hw->seg2[fifoReg] |= BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            } else {
                hw->seg2[fifoReg] &= ~BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            }
        }
    }

    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        uint32_t base = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE;
        if (off == (base + 6u)) {
            RwAuxModel *a = &hw->aux[k];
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

static void rw_audit_dig_write(RwHw *hw, uint32_t off)
{
    uint32_t inst;
    uint32_t base;

    if (hw->audit_dig_sep == 0u ||
        off < BC250_PHX_DCN314_DIG0_DIG_FE_CNTL ||
        off >= (BC250_PHX_DCN314_DIG0_DIG_FE_CNTL +
                BC250_PHX_DCN314_DIG_COUNT * BC250_PHX_DCN314_DIG_STRIDE)) {
        return;
    }
    inst = (off - BC250_PHX_DCN314_DIG0_DIG_FE_CNTL) / BC250_PHX_DCN314_DIG_STRIDE;
    base = off - inst * BC250_PHX_DCN314_DIG_STRIDE;

    if (base == BC250_PHX_DCN314_DIG0_DIG_BE_CNTL ||
        base == BC250_PHX_DCN314_DIG0_DIG_BE_EN_CNTL ||
        base == BC250_PHX_DCN314_DP0_DP_CONFIG ||
        base == BC250_PHX_DCN314_DP0_DP_DPHY_INTERNAL_CTRL ||
        base == BC250_PHX_DCN314_DP0_DP_DPHY_CNTL ||
        base == BC250_PHX_DCN314_DP0_DP_DPHY_TRAINING_PATTERN_SEL ||
        base == BC250_PHX_DCN314_DP0_DP_DPHY_PRBS_CNTL ||
        base == BC250_PHX_DCN314_DP0_DP_DPHY_SCRAM_CNTL ||
        base == BC250_PHX_DCN314_DP0_DP_LINK_CNTL ||
        base == BC250_PHX_DCN314_DP0_DP_LINK_FRAMING_CNTL) {
        hw->audit_be_writes++;
        if (inst != hw->audit_expected_be) {
            hw->audit_dig_bad_writes++;
        }
    } else {
        hw->audit_fe_writes++;
        if (inst != hw->audit_expected_fe) {
            hw->audit_dig_bad_writes++;
        }
    }
}

static int rw_write_seg2(void *ctx, uint32_t off, uint32_t val)
{
    RwHw *hw = (RwHw *)ctx;
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    const uint32_t oOff = BC250_PHX_DCN314_OTG_STRIDE;
    uint32_t k;

    if (off >= 0x3000u) return -1;
    if (hw->fail_hubp1_write != 0 &&
        off == (BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG + hOff)) {
        return -1;
    }

    /* Inject failure on DP_VID_STREAM_CNTL unblank (ENABLE 0 -> 1) so real
     * PhxExtLinkEnable executes its real post-OnOtgReady rollback. */
    if (hw->fail_dp_unblank != 0) {
        for (k = 1u; k < BC250_PHX_DCN314_DIG_COUNT; k++) {
            uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + k * BC250_PHX_DCN314_DIG_STRIDE;
            if (off == vidReg &&
                (hw->seg2[off] & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) == 0u &&
                (val & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) != 0u) {
                return -1;
            }
        }
    }

    hw->seg2_writes++;
    hw->total_hw_writes++;
    if (rw_is_pipe0_seg2(off)) {
        hw->pipe0_writes++;
    }
    if (off == BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5 && ((val ^ hw->seg2[off]) & (1u << 12u)) != 0u) {
        hw->pipe0_writes++;
    }
    rw_audit_dig_write(hw, off);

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
        if (hw->fail_compbuf_timeout_once != 0 && hw->compbuf_writes == 1u) {
            uint32_t stuckCur = (curSize > 1u) ? (curSize - 1u) : curSize;
            hw->seg2[off] = (val & ~BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) |
                            (stuckCur << BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT);
            return 0;
        }
        hw->seg2[off] = (val & ~BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) |
                        (reqSize << BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT);
        return 0;
    }

    if (off == (BC250_PHX_DCN314_OTG0_CONTROL + oOff)) {
        uint32_t prevCur = hw->seg2[off] & BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
        uint32_t nextVal = val & ~BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
        hw->otg1_control_writes++;
        if ((val & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0u) {
            hw->otg1_enable_writes++;
            hw->otg1_stop_reads_left = 0u;
            hw->in_otg1_stop_wait = 0u;
            if (hw->fail_otg1_enable == 0 && hw->dp_dto1_enabled != 0u) {
                nextVal |= BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
            } else {
                nextVal |= prevCur;
            }
        } else {
            uint32_t se = (hw->last_stream_enc_index != 0u) ? hw->last_stream_enc_index : 1u;
            uint32_t seOff = se * BC250_PHX_DCN314_DIG_STRIDE;
            uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + seOff;
            uint32_t fifoReg = BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + seOff;
            hw->otg1_disable_writes++;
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
            hw->in_otg1_stop_wait =
                ((nextVal & BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK) != 0u) ? 1u : 0u;
        }
        hw->seg2[off] = nextVal;
        return 0;
    }

    if (off == (BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff)) {
        const uint32_t drainMask = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                                   BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
        uint32_t nextVal = val & ~BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ;
        if ((val & drainMask) == drainMask) {
            if (hw->fail_hubp1_drain == 0) {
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

    if (off == (BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL + hOff)) {
        uint32_t prev = hw->seg2[off];
        hw->seg2[off] = val & ~BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING;
        if ((prev & BC250_PHX_DCN314_FLIP_CONTROL_UPDATE_LOCK) != 0u &&
            (val & BC250_PHX_DCN314_FLIP_CONTROL_UPDATE_LOCK) == 0u) {
            if (hw->hold_hubp1_flip_pending != 0) {
                hw->seg2[off] |= BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING;
            } else {
                hw->seg2[BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE + hOff] =
                    hw->seg2[BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR + hOff];
                hw->seg2[BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI + hOff] =
                    hw->seg2[BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI + hOff];
            }
        }
        return 0;
    }

    hw->seg2[off] = val;

    if (off == (BC250_PHX_DCN314_DOMAIN0_PG_CONFIG + BC250_PHX_DCN314_DOMAIN_PG_STRIDE)) {
        uint32_t stReg = BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE;
        if ((val & BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) != 0u) {
            hw->domain1_pg_off_writes++;
            hw->seg2[stReg] = (2u << BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT);
        } else {
            hw->seg2[stReg] = 0u;
        }
    }

    if (off == BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL) {
        uint32_t reqDet = val & BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_MASK;
        hw->seg2[off] = reqDet | (reqDet << BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT);
    }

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
        if (off == vidReg) {
            if (k >= 1u) {
                hw->last_stream_enc_index = k;
            }
            if ((val & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) != 0u) {
                hw->seg2[off] |= BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
            }
        }
    }

    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        uint32_t base = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE;
        uint32_t rxCtrl1 = BC250_PHX_DCN314_DP_AUX0_AUX_DPHY_RX_CONTROL1 + k * BC250_PHX_DCN314_AUX_STRIDE;
        if (off == rxCtrl1) {
            uint32_t lenF = (val & BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_MASK) >>
                            BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_SHIFT;
            uint32_t mulF = (val & BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_MUL_MASK) >>
                            BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_MUL_SHIFT;
            if (lenF == 100u && mulF == 2u) {
                hw->aux_rx_ctrl1_timeout_writes++;
            }
        } else if (off == (base + 2u)) {
            if ((val & DP_AUX0_AUX_ARB_CONTROL__AUX_SW_USE_AUX_REG_REQ_MASK) != 0u) {
                hw->seg2[off] = (val & ~DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK) |
                                Bc250DispField(DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK, 1ul);
            } else if ((val & DP_AUX0_AUX_ARB_CONTROL__AUX_SW_DONE_USING_AUX_REG_MASK) != 0u) {
                hw->seg2[off] = 0u;
            }
        } else if (off == (base + 3u) &&
                   (val & DP_AUX0_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK_MASK) != 0u) {
            hw->seg2[base + 4u] &= ~DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK;
        } else if (off == (base + 6u)) {
            RwAuxModel *a = &hw->aux[k];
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
        } else if (off == (base + 1u) && (val & DP_AUX0_AUX_SW_CONTROL__AUX_SW_GO_MASK) != 0u) {
            rw_aux_execute(hw, k);
        }
    }
    return 0;
}

static int rw_read_seg3(void *ctx, uint32_t off, uint32_t *out)
{
    RwHw *hw = (RwHw *)ctx;
    if (off >= 0x600u) return -1;
    hw->total_hw_reads++;
    *out = hw->seg3[off];
    return 0;
}

static int rw_write_seg3(void *ctx, uint32_t off, uint32_t val)
{
    RwHw *hw = (RwHw *)ctx;
    if (off >= 0x600u) return -1;
    hw->seg3_writes++;
    hw->total_hw_writes++;
    if (off < BC250_PHX_DCN314_MPCC_STRIDE || off == BC250_PHX_DCN314_MPC_OUT0_MUX) {
        hw->pipe0_writes++;
    }
    hw->seg3[off] = val;
    return 0;
}

static void rw_stall_us(void *ctx, uint32_t usec)
{
    RwHw *hw = (RwHw *)ctx;
    if (hw != NULL) {
        hw->stall_calls++;
        hw->stall_total_us += usec;
    }
}

static void rw_sleep_us(void *ctx, uint32_t usec)
{
    RwHw *hw = (RwHw *)ctx;
    if (hw != NULL) {
        hw->sleep_calls++;
        hw->sleep_total_us += usec;
        if (hw->in_otg1_stop_wait != 0u) {
            hw->otg1_stop_sleep_calls++;
            hw->otg1_stop_sleep_us += usec;
        }
        if (hw->c1_hook_mode == 2u) {
            uint32_t idx = hw->c1_sleep_seen++;
            if (idx == hw->c1_target_sleep_idx) {
                hw->c1_hook_mode = 0u;
                rw_c1_inject_flip(hw, RW_VRAM_MC_BASE + 0x42000000ULL + ((uint64_t)idx << 20u));
            }
        } else if (hw->c1_hook_mode == 4u) {
            hw->c1_hook_mode = 0u;
            rw_c1_inject_blank(hw, 1);
            rw_c1_inject_flip(hw, RW_VRAM_MC_BASE + 0x46000000ULL);
        }
    }
}

/* ============================================================================
 * Real MP1 VBIOSSMC Mailbox Wiring (Bc250PhxDcn314SmuSet* from regs header)
 * ========================================================================== */

static int rw_mp1_read(void *ctx, uint32_t off, uint32_t *out)
{
    RwHw *hw = (RwHw *)ctx;
    if (off >= 0x400u) return -1;
    *out = hw->mp1[off];
    return 0;
}

static int rw_mp1_write(void *ctx, uint32_t off, uint32_t val)
{
    RwHw *hw = (RwHw *)ctx;
    if (off >= 0x400u) return -1;
    hw->mp1_writes++;
    hw->total_hw_writes++;
    hw->mp1[off] = val;
    if (off == BC250_PHX_MP1_SMN_C2PMSG_67) {
        uint32_t param = hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_83];
        if (val == BC250_PHX_VBIOSSMC_MSG_SetHardMinDcfclkByFreq) {
            hw->smu_cur_dcf_mhz = param;
            hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_83] = param;
            hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_91] = BC250_PHX_VBIOSSMC_RESULT_OK;
        } else if (val == BC250_PHX_VBIOSSMC_MSG_SetDispclkFreq) {
            hw->smu_cur_disp_mhz = param;
            hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_83] = param;
            hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_91] = BC250_PHX_VBIOSSMC_RESULT_OK;
        } else if (val == BC250_PHX_VBIOSSMC_MSG_SetDppclkFreq) {
            if (hw->fail_smu_partial_dpp_once != 0 && hw->smu_calls == 1u) {
                hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_91] = BC250_PHX_VBIOSSMC_RESULT_UNKNOWN_CMD;
            } else {
                int under = (hw->fail_smu_underclock != 0) ||
                            (hw->fail_smu_underclock_once != 0 && hw->smu_calls == 1u);
                uint32_t actual = under ? (param / 2u) : param;
                hw->smu_cur_dpp_mhz = actual;
                hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_83] = actual;
                hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_91] = BC250_PHX_VBIOSSMC_RESULT_OK;
            }
        } else {
            hw->mp1[BC250_PHX_MP1_SMN_C2PMSG_91] = BC250_PHX_VBIOSSMC_RESULT_UNKNOWN_CMD;
        }
    }
    return 0;
}

static int rw_smu_set_clocks(void *ctx,
                             uint32_t dispKhz,
                             uint32_t dcfKhz,
                             uint32_t dppKhz,
                             uint32_t *outActDisp,
                             uint32_t *outActDcf,
                             uint32_t *outActDpp)
{
    RwHw *hw = (RwHw *)ctx;
    BC250_PHX_SMU_IO smuIo;
    BC250_PHX_SMU_REPLY rep;
    uint32_t actDcf = 0u, actDisp = 0u, actDpp = 0u;

    hw->smu_calls++;
    hw->last_smu_disp_khz = dispKhz;
    hw->last_smu_dcf_khz = dcfKhz;
    hw->last_smu_dpp_khz = dppKhz;

    memset(&smuIo, 0, sizeof(smuIo));
    smuIo.Ctx = hw;
    smuIo.ReadMp1 = rw_mp1_read;
    smuIo.WriteMp1 = rw_mp1_write;
    smuIo.StallUs = rw_stall_us;
    smuIo.PollStepUs = 10u;
    smuIo.PollMaxSteps = 100u;

    if (Bc250PhxDcn314SmuSetHardMinDcfclkKhz(&smuIo, dcfKhz, &actDcf, &rep) != BC250_PHX_SMU_TX_OK ||
        Bc250PhxDcn314SmuSetDispclkKhz(&smuIo, dispKhz, &actDisp, &rep) != BC250_PHX_SMU_TX_OK ||
        Bc250PhxDcn314SmuSetDppclkKhz(&smuIo, dppKhz, &actDpp, &rep) != BC250_PHX_SMU_TX_OK) {
        return -1;
    }
    *outActDisp = actDisp;
    *outActDcf = actDcf;
    *outActDpp = actDpp;
    return 0;
}

/* ============================================================================
 * Real AMD Linux v7.3 DML 3.1.4 Wiring (nagi_phoenix.lib)
 * ========================================================================== */

static int rw_dml_calc_pipes_regs(void *ctx,
                                  const NagiPhxDmlPipesIn *in,
                                  PHX_DCHUB_REFCLK_KHZ refclk,
                                  NagiPhxDmlPipesOut *out,
                                  NagiPhxDmlRqDlgTtu *outPipeRegs)
{
    RwHw *hw = (RwHw *)ctx;
    int rc;

    hw->dml_calls++;
    hw->dml_last_pipe_count = in->pipe_count;
    hw->dml_last_det_kb = in->det_size_kb;
    hw->dml_last_refclk_khz = refclk.Khz;

    rc = nagi_phx_dml314_calc_rq_dlg_ttu_pipes(hw->dml_ws, hw->dml_ws_size,
                                               in, refclk.Khz, out, outPipeRegs);
    if (rc == 0) {
        hw->dml_last_out = *out;
        if (in->pipe_count >= 1u) {
            hw->dml_last_regs[0] = outPipeRegs[0];
        }
        if (in->pipe_count >= 2u) {
            hw->dml_last_regs[1] = outPipeRegs[1];
        }
    }
    return rc;
}

/* ============================================================================
 * Real DMUB Inbox1 Wiring (nagi_phoenix.lib)
 * ========================================================================== */

static int rw_dmub_reg_read(void *ctx, uint32_t off, uint32_t *outVal)
{
    return (rw_read_seg2(ctx, off, outVal) == 0) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
}

static int rw_dmub_reg_write(void *ctx, uint32_t off, uint32_t val)
{
    return (rw_write_seg2(ctx, off, val) == 0) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
}

static int rw_dmub_ring_write64(void *ctx,
                                uint32_t byteOff,
                                const uint8_t cmd[NAGI_PHX_DMUB_RB_CMD_SIZE])
{
    RwHw *hw = (RwHw *)ctx;
    if (byteOff + NAGI_PHX_DMUB_RB_CMD_SIZE > sizeof(hw->dmub_ring)) {
        return NAGI_PHX_ERR_INVALID;
    }
    memcpy(hw->dmub_ring + byteOff, cmd, NAGI_PHX_DMUB_RB_CMD_SIZE);
    return NAGI_PHX_OK;
}

static int rw_dmub_ring_read64(void *ctx,
                               uint32_t byteOff,
                               uint8_t outCmd[NAGI_PHX_DMUB_RB_CMD_SIZE])
{
    RwHw *hw = (RwHw *)ctx;
    if (byteOff + NAGI_PHX_DMUB_RB_CMD_SIZE > sizeof(hw->dmub_ring)) {
        return NAGI_PHX_ERR_INVALID;
    }
    memcpy(outCmd, hw->dmub_ring + byteOff, NAGI_PHX_DMUB_RB_CMD_SIZE);
    return NAGI_PHX_OK;
}

static int rw_dmub_open(RwHw *hw, NagiPhxDmubInboxIo *io, NagiPhxDmubInbox1 *ring)
{
    memset(io, 0, sizeof(*io));
    memset(ring, 0, sizeof(*ring));
    io->ctx = hw;
    io->reg_read32 = rw_dmub_reg_read;
    io->reg_write32 = rw_dmub_reg_write;
    io->ring_write64 = rw_dmub_ring_write64;
    io->ring_read64 = rw_dmub_ring_read64;
    io->stall_us = rw_stall_us;
    return nagi_phx_dmub_inbox1_attach(ring, io, 10u, 50000u);
}

static int rw_dmub_dig1_tx(void *ctx, const NagiPhxDmubDig1TransmitterCmd *cmd)
{
    RwHw *hw = (RwHw *)ctx;
    NagiPhxDmubInboxIo io;
    NagiPhxDmubInbox1 ring;
    if (rw_dmub_open(hw, &io, &ring) != NAGI_PHX_OK) {
        return -1;
    }
    return nagi_phx_dmub_vbios_dig1_transmitter_control(&ring, &io, cmd);
}

static int rw_dmub_query_dp_alt(void *ctx, uint8_t phyId, NagiPhxDmubQueryDpAltReply *outReply)
{
    RwHw *hw = (RwHw *)ctx;
    NagiPhxDmubInboxIo io;
    NagiPhxDmubInbox1 ring;
    if (rw_dmub_open(hw, &io, &ring) != NAGI_PHX_OK) {
        return -1;
    }
    return nagi_phx_dmub_vbios_query_dp_alt(&ring, &io, phyId, outReply);
}

/* ============================================================================
 * Negative-Control & Idempotency Test Wrappers around Real LinkDisable
 * ========================================================================== */

/* Negative-control LinkDisable: shuts down DP_DTO1 BEFORE OnOtgStop to verify
 * hardware CUR_MASTER_EN refusal and FAULT lockout. */
static PHX_EXT_LINK_RESULT rw_link_disable_wrong_order(const PHX_EXT_LINK_OPS *ops,
                                                       const PHX_EXT_LINK_PORT *port,
                                                       PHX_EXT_LINK_OTG_STOP_FN onOtgStop,
                                                       void *otgStopCtx)
{
    PHX_EXT_LINK_RESULT res = { PHX_EXT_LINK_OK, PHX_EXT_STAGE_COMPLETE, 0u };
    const uint32_t pixCntlOff = BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL +
                                BC250_PHX_DCN314_DCCG_OTG_STRIDE;
    uint32_t cntl = 0u;
    int stopRc;

    if (ops == NULL || ops->Ctx == NULL || port == NULL || onOtgStop == NULL) {
        res.Status = PHX_EXT_LINK_ERR_ARGS;
        res.Stage = PHX_EXT_STAGE_VALIDATE_PORT;
        return res;
    }
    /* Wrong order: gate DP_DTO1 before stopping OTG1. */
    if (ops->ReadSeg1(ops->Ctx, pixCntlOff, &cntl) == 0) {
        (void)ops->WriteSeg1(ops->Ctx, pixCntlOff, cntl & ~BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN);
    }
    stopRc = onOtgStop(otgStopCtx);
    if (stopRc != 0) {
        res.Status = PHX_EXT_LINK_ERR_OTG_CALLBACK;
        res.Stage = PHX_EXT_STAGE_OTG_STOP_CB;
        res.Detail = (uint32_t)(stopRc < 0 ? -stopRc : stopRc);
    }
    return res;
}

typedef struct RwDoubleStopCtx {
    RwHw *Hw;
    PHX_EXT_LINK_OTG_STOP_FN InnerStop;
    void *InnerCtx;
} RwDoubleStopCtx;

static int rw_double_otg_stop_cb(void *ctx)
{
    RwDoubleStopCtx *ds = (RwDoubleStopCtx *)ctx;
    int rc1, rc2;

    rc1 = ds->InnerStop(ds->InnerCtx);
    ds->Hw->otg1_writes_before_stop = ds->Hw->otg1_control_writes;
    rc2 = ds->InnerStop(ds->InnerCtx);
    ds->Hw->otg1_writes_after_stop = ds->Hw->otg1_control_writes;
    return (rc1 != 0) ? rc1 : rc2;
}

/* Delegates to REAL PhxExtLinkDisable while invoking OnOtgStop twice to prove
 * strict idempotency on the real teardown path. */
static PHX_EXT_LINK_RESULT rw_link_disable_double_stop(const PHX_EXT_LINK_OPS *ops,
                                                       const PHX_EXT_LINK_PORT *port,
                                                       PHX_EXT_LINK_OTG_STOP_FN onOtgStop,
                                                       void *otgStopCtx)
{
    RwDoubleStopCtx ds;

    if (ops == NULL || ops->Ctx == NULL || onOtgStop == NULL) {
        PHX_EXT_LINK_RESULT bad = { PHX_EXT_LINK_ERR_ARGS, PHX_EXT_STAGE_VALIDATE_PORT, 0u };
        return bad;
    }
    ds.Hw = (RwHw *)ops->Ctx;
    ds.InnerStop = onOtgStop;
    ds.InnerCtx = otgStopCtx;
    return PhxExtLinkDisable(ops, port, rw_double_otg_stop_cb, &ds);
}

static void rw_build_ops(RwHw *hw, PHX_DUAL_OPS *ops)
{
    memset(ops, 0, sizeof(*ops));
    ops->Ctx = hw;
    ops->ReadSeg1 = rw_read_seg1;
    ops->WriteSeg1 = rw_write_seg1;
    ops->ReadSeg2 = rw_read_seg2;
    ops->WriteSeg2 = rw_write_seg2;
    ops->ReadSeg3 = rw_read_seg3;
    ops->WriteSeg3 = rw_write_seg3;
    ops->StallUs = rw_stall_us;
    ops->SmuSetClocks = rw_smu_set_clocks;
    ops->DmlCalcPipesRegs = rw_dml_calc_pipes_regs;

    /* Wire all 4 callbacks directly to REAL phoenix_dcn314_dp.c entrypoints. */
    ops->LinkOps.Ctx = hw;
    ops->LinkOps.ReadSeg1 = rw_read_seg1;
    ops->LinkOps.WriteSeg1 = rw_write_seg1;
    ops->LinkOps.ReadSeg2 = rw_read_seg2;
    ops->LinkOps.WriteSeg2 = rw_write_seg2;
    ops->LinkOps.StallUs = rw_stall_us;
    ops->LinkOps.SleepUs = rw_sleep_us;
    ops->LinkOps.DmubDig1Transmitter = rw_dmub_dig1_tx;
    ops->LinkOps.DmubQueryDpAlt = rw_dmub_query_dp_alt;
    ops->LinkProbe = PhxExtLinkProbe;
    ops->LinkEnable = PhxExtLinkEnable;
    ops->LinkDisable = PhxExtLinkDisable;
    ops->LinkHandleHpd = PhxExtLinkHandleHpd;
}

static void rw_build_caps_and_req(const RwHw *hw,
                                  PHX_ROUTE_CAPS *caps,
                                  PHX_EXT_PIPE *pipe,
                                  PHX_DUAL_BRINGUP_REQ *req,
                                  BC250_EDID_INFO *edidOut,
                                  uint32_t liveDet0)
{
    PHX_ROUTE_DESC edp;

    memset(caps, 0, sizeof(*caps));
    caps->Pipes = 4u;
    caps->TimingGenerators = 4u;
    caps->TotalCrbSegments = PHX_ROUTE_CRB_TOTAL_SEGMENTS;
    caps->MinCompbufSegments = PHX_ROUTE_MIN_COMPBUF_SEGMENTS;

    PhxDualPipeInit(pipe);
    memset(&edp, 0, sizeof(edp));
    edp.TargetId = BC250_DISPLAY_FIRST_UID;
    edp.SourceId = 0u;
    edp.AllocSerial = 1001ULL;
    edp.IsPanel = 1u;
    edp.DetSegments = liveDet0;
    edp.PixelClockKhz = 704990u;
    edp.BandwidthKbps = 704990ULL * 4ULL;
    edp.DioOutputType = PHX_DIO_DIRECT;
    CHECK(PhxRouteSeedLivePanel(&pipe->Routes, 0u, &edp, 0u, 0u, 0u) == 1,
          "ROUTE_SEED_LIVE_PANEL_OK");

    memset(req, 0, sizeof(*req));
    req->TargetId = BC250_DISPLAY_FIRST_UID + 1u;
    req->SourceId = 1u;
    req->AllocSerial = 2002ULL;
    req->PrimaryAddr = RW_VRAM_MC_BASE + 0x20000000ULL;
    req->PitchBytes = 2560u * 4u;
    req->Width = 2560u;
    req->Height = 1440u;
    req->SkipProbe = 0u;
    req->StartBlanked = 0u;
    req->DchubRefclk =
        PhxDchubRefclkFromGlobalTimer(hw->seg2[BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL]);
    req->ProbeEdidOut = edidOut;

    req->Port.AuxEngine = 2u;
    req->Port.PhyId = 2u;
    req->Port.DigBeIndex = 2u;
    req->Port.StreamEncIndex = 1u;
    req->Port.HpdEngine = 2u;
    req->Port.OtgIndex = 1u;
    req->Port.EncoderCaps = PHX_PORT_USB_C;
    req->Port.MaxLanes = 4u;
    req->Port.MaxLinkRate = PHX_DP_RATE_HBR2;

    req->Timing = rw_make_ext_2560x1440_timing();
    req->PanelDml = rw_make_panel_144hz_dml();
}

static int rw_dummy_otg_ready(void *ctx)
{
    (void)ctx;
    return 0;
}

static int rw_ext_seg2_reader(void *ctx, uint32_t regOff, uint32_t *outVal)
{
    return (rw_read_seg2(ctx, regOff, outVal) == 0) ? 1 : 0;
}

/* ============================================================================
 * Scenario 1: Real AMD DML 3.1.4 + Real PhxExtLink* + Panel & Ext Bring-Up
 * ========================================================================== */

static void test_scenario1_real_dml_bringup_and_teardown(void)
{
    RwHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    BC250_EDID_INFO edidInfo;
    BC250_PHX_DCN314_RQ_DLG_TTU_IN expIn;
    BC250_PHX_DCN314_RQ_DLG_TTU_REGS expP1;
    PHX_EXT_LINK_HPD_EVENT hpdEv;
    PHX_EXT_LINK_RESULT hpdRes;
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    const uint32_t oOff = BC250_PHX_DCN314_OTG_STRIDE;
    const uint32_t mOff = BC250_PHX_DCN314_MPCC_STRIDE;
    const uint32_t pg1St = BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE;
    const uint32_t otg1DtoReg = BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL +
                                BC250_PHX_DCN314_DCCG_OTG_STRIDE;
    const uint32_t aux2RxCtrl1 = BC250_PHX_DCN314_DP_AUX0_AUX_DPHY_RX_CONTROL1 +
                                 2u * BC250_PHX_DCN314_AUX_STRIDE;
    uint32_t expectedCompbuf;
    uint32_t curCompbuf;
    uint32_t sleepBefore;
    int rc;

    /* Verify DCHUB refclk decoder for enabled div=1 (24 MHz), div=2 (12 MHz), disabled (24 MHz). */
    CHECK(PhxDchubRefclkFromGlobalTimer(0x00001001u).Khz == 24000u,
          "S1_DCHUB_REFCLK_0X1001_IS_24MHZ");
    CHECK(PhxDchubRefclkFromGlobalTimer(0x00001002u).Khz == 12000u,
          "S1_DCHUB_REFCLK_0X1002_IS_12MHZ");
    CHECK(PhxDchubRefclkFromGlobalTimer(0x00000002u).Khz == 24000u,
          "S1_DCHUB_REFCLK_DISABLED_IS_24MHZ");

    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S1_HW_INIT_REAL_1PIPE_DML");
    rw_build_ops(&hw, &ops);
    memset(&edidInfo, 0, sizeof(edidInfo));
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, &edidInfo, RW_LIVE_DET0_SEGS);

    /* Negative control: passing 600 MHz DPREFCLK as DchubRefclk must fail with zero writes. */
    req.DchubRefclk.Khz = BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ;
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_DML && hw.total_hw_writes == 0u && hw.dml_calls == 0u,
          "S1_REFUSE_600MHZ_DPREFCLK_AS_DCHUB_REFCLK");

    /* Restore real decoded 24 MHz DCHUB refclk and execute full real-wired bring-up. */
    req.DchubRefclk = PhxDchubRefclkFromGlobalTimer(0x00001001u);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_OK && pipe.State == PHX_EXT_STATE_ACTIVE,
          "S1_REAL_DML_BRINGUP_PIPE1_OK");
    CHECK(hw.dml_calls == 2u && hw.dml_last_pipe_count == 2u &&
          hw.dml_last_det_kb == (RW_LIVE_DET0_SEGS * NAGI_PHX_DML_DET_SEG_KB) &&
          hw.dml_last_refclk_khz == 24000u,
          "S1_REAL_DML_RAN_1PIPE_AND_2PIPE_WITH_24MHZ");
    CHECK(hw.dml_last_out.supported == 1u &&
          hw.dml_last_out.unbounded_req_mode == 0u &&
          hw.dml_last_out.dppclk_khz == hw.dml_last_out.pipe_dppclk_khz[0] &&
          hw.dml_last_out.pipe_dppclk_khz[0] >= 709502u &&
          hw.dml_last_out.dispclk_khz >= 738462u,
          "S1_REAL_DML_EXPORTED_CALC_CLOCKS_MATCH_PIPE0_AND_FLOORS");
    CHECK(pipe.DppclkKhz >= hw.dml_last_out.pipe_dppclk_khz[0] &&
          hw.last_smu_dpp_khz == hw.dml_last_out.pipe_dppclk_khz[0] &&
          pipe.DppclkKhz >= 709502u,
          "S1_SMU_DPPCLK_FLOORED_TO_MAX_PIPE_DPPCLK");
    CHECK(edidInfo.Reason == BC250_EDID_OK && edidInfo.TargetCount >= 1u &&
          edidInfo.Targets[0].HActive == 2560u && edidInfo.Targets[0].VActive == 1440u,
          "S1_REAL_DPAUX_AND_EDID_PROBED_2560X1440");
    CHECK(hw.lttpr_probe_reads >= 1u &&
          hw.aux_rx_ctrl1_timeout_writes >= 1u &&
          hw.seg2[aux2RxCtrl1] == RW_AUX_RX_CTRL1_SEED &&
          hw.dp_post_idle_checks >= 1u &&
          hw.dp_eq_locked == 1u,
          "S1_REAL_DP_PROBE_LTTPR_TIMEOUT_RESTORE_AND_POST_IDLE_CHECK");
    CHECK(hw.dmub_alt_cmds >= 1u && hw.dmub_tx_cmds >= 3u &&
          pipe.Link.LinkRate == PHX_DP_RATE_HBR2 &&
          pipe.Link.LaneCount == 4u &&
          pipe.Link.UsedTps == PHX_DP_TPS3,
          "S1_REAL_DMUB_INBOX1_AND_DP_LINK_TRAINED_HBR2_4L_TPS3");

    /* Real DCCG DP_DTO1 active in seg1 with Pipe 0 OTG_PIXEL_RATE_DIV [2:0] untouched. */
    CHECK(hw.dp_dto1_enabled == 1u &&
          (hw.seg1[otg1DtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u &&
          hw.seg1[BC250_PHX_DCN314_DP_DTO0_PHASE + BC250_PHX_DCN314_DCCG_OTG_STRIDE] == 241500000u &&
          hw.seg1[BC250_PHX_DCN314_DP_DTO0_MODULO + BC250_PHX_DCN314_DCCG_OTG_STRIDE] == 600000000u &&
          (hw.seg1[BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV] & 0x3Fu) == (0x06u | (3u << 4u)) &&
          hw.seg2[BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5] == RW_AUX_CTRL5_SEED,
          "S1_REAL_DP_DTO1_ON_AND_PIPE0_DIV_AUX_CTRL5_PRESERVED");

    expectedCompbuf = PHX_ROUTE_CRB_TOTAL_SEGMENTS - (2u * RW_LIVE_DET0_SEGS);
    curCompbuf = (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] &
                  BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
                 BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT;
    CHECK((hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == RW_LIVE_DET0_SEGS &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 0x707u) ==
              (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL] & 0x707u),
          "S1_DET1_MATCHES_DET0");
    CHECK(curCompbuf == expectedCompbuf &&
          (RW_LIVE_DET0_SEGS + RW_LIVE_DET0_SEGS + curCompbuf) <= PHX_ROUTE_CRB_TOTAL_SEGMENTS &&
          curCompbuf <= 18u,
          "S1_COMPBUF_SHRUNK_SAFELY_WITHIN_CRB");

    CHECK((hw.seg1[BC250_PHX_DCN314_DPPCLK_DTO_CTRL] & 0x33u) == 0x33u &&
          hw.seg1[BC250_PHX_DCN314_DPPCLK0_DTO_PARAM + 1u] ==
              PhxDualEncodeDppDto(hw.dml_last_out.pipe_dppclk_khz[1], pipe.DppclkKhz),
          "S1_DPPCLK1_DTO_ENABLED_WITH_EXACT_CEIL_RATIO");

    /* Verify HUBP1 RQ/DLG/TTU + OTG1 global sync match real DML 3.1.4 pipe 1 output. */
    rw_copy_dml_to_enc_in(&hw.dml_last_regs[1], &expIn);
    CHECK(Bc250PhxDcn314EncodeRqDlgTtu(&expIn, &expP1) == 1, "S1_ENCODE_REAL_PIPE1_RQ_DLG_TTU");
    CHECK(hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG + hOff] == expP1.ReqSizeConfig &&
          hw.seg2[BC250_PHX_DCN314_HUBPREQ0_REF_FREQ_TO_PIX_FREQ + hOff] == expP1.RefFreqToPixFreq &&
          hw.seg2[BC250_PHX_DCN314_HUBPREQ0_PREFETCH_SETTINGS + hOff] == expP1.PrefetchSettings &&
          hw.seg2[BC250_PHX_DCN314_HUBPREQ0_DCN_GLOBAL_TTU_CNTL + hOff] == expP1.GlobalTtuCntl &&
          hw.seg2[BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL0 + hOff] == expP1.Surf0TtuCntl0 &&
          hw.seg2[BC250_PHX_DCN314_HUBPRET0_HUBPRET_CONTROL + hOff] == expP1.HubpretPlane1BaseField,
          "S1_HUBP1_RQ_DLG_TTU_WRITTEN_FROM_REAL_DML");
    CHECK(hw.seg2[BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM + oOff] ==
              (hw.dml_last_regs[1].vstartup_start & BC250_PHX_DCN314_OTG_VSTARTUP_START_MASK) &&
          hw.seg2[BC250_PHX_DCN314_OTG0_H_TOTAL + oOff] == (2720u - 1u) &&
          hw.seg2[BC250_PHX_DCN314_OTG0_V_TOTAL + oOff] == (1481u - 1u) &&
          (hw.seg2[BC250_PHX_DCN314_OTG0_CONTROL + oOff] &
           BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK) != 0u,
          "S1_OTG1_TIMING_GLOBAL_SYNC_AND_MASTER_ENABLED");
    CHECK(hw.seg3[BC250_PHX_DCN314_MPCC0_TOP_SEL + mOff] == 1u &&
          hw.seg3[BC250_PHX_DCN314_MPCC0_BOT_SEL + mOff] == 0xFu &&
          hw.seg3[BC250_PHX_DCN314_MPCC0_OPP_ID + mOff] == 1u &&
          hw.seg3[BC250_PHX_DCN314_MPCC0_CONTROL + mOff] == 1u &&
          hw.seg3[BC250_PHX_DCN314_MPC_OUT0_MUX + BC250_PHX_DCN314_MPC_OUT_STRIDE] == 1u,
          "S1_MPCC1_SEG3_PROGRAMMED");

    /* Real PhxExtLinkHandleHpd on DPCD 1.4 ESI: CP_IRQ W1C clear with zero HDCP access. */
    hw.dpcd_esi[1] = 0x04u; /* CP_IRQ */
    memset(&hpdEv, 0, sizeof(hpdEv));
    hpdRes = ops.LinkHandleHpd(&ops.LinkOps, &pipe.Port, &pipe.Sink, &pipe.Link, &hpdEv);
    CHECK(hpdRes.Status == PHX_EXT_LINK_OK &&
          hpdEv.Action == PHX_EXT_HPD_CP_IGNORED &&
          hw.dpcd_esi[1] == 0x00u &&
          hw.hdcp_dpcd_touches == 0u,
          "S1_REAL_HANDLE_HPD_CP_IRQ_W1C_ZERO_HDCP");
    CHECK(hw.pipe0_writes == 0u, "S1_BRINGUP_ZERO_PIPE0_WRITES");

    /* Teardown with delayed OTG1 CUR_MASTER_EN drop to exercise SleepUs polling. */
    hw.otg1_stop_delay_reads = 3u;
    sleepBefore = hw.sleep_calls;
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_OK && pipe.State == PHX_EXT_STATE_CONNECTED && pipe.ActiveStageMask == 0u,
          "S1_TEARDOWN_OK");
    CHECK(hw.otg1_cleared_while_dp_dto1_on == 1u &&
          hw.otg1_cleared_while_dp_dto1_off == 0u &&
          hw.otg1_cleared_while_stream_blanked == 1u &&
          hw.dp_dto1_enabled == 0u &&
          (hw.seg1[otg1DtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) == 0u &&
          hw.dpcd[PHX_DPCD_SET_POWER] == 0x02u &&
          hw.dmub_last_tx_action == PHX_ATOM_TX_ACTION_DISABLE &&
          hw.sleep_calls == (sleepBefore + 3u),
          "S1_TEARDOWN_REAL_LINK_DISABLE_OTG_STOP_THEN_D3_PHY_DTO_OFF");
    CHECK((hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 0x707u) == 0u &&
          ((hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] &
            BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
           BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT) == RW_INITIAL_COMPBUF_SEGS &&
          hw.compbuf_restored_while_det1_nonzero == 0u,
          "S1_TEARDOWN_DET1_ZERO_BEFORE_COMPBUF_RESTORED");
    CHECK(((hw.seg2[pg1St] & BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_MASK) >>
           BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT) == 0u &&
          (hw.seg2[BC250_PHX_DCN314_DOMAIN0_PG_CONFIG + BC250_PHX_DCN314_DOMAIN_PG_STRIDE] &
           BC250_PHX_DCN314_DOMAIN_PG_POWER_FORCEON_MASK) != 0u &&
          (hw.seg2[BC250_PHX_DCN314_DOMAIN0_PG_CONFIG + BC250_PHX_DCN314_DOMAIN_PG_STRIDE] &
           BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) == 0u &&
          hw.domain1_pg_off_writes == 0u,
          "S1_TEARDOWN_DOMAIN1_KEPT_POWERED_ON");
    CHECK(hw.last_smu_disp_khz == hw.dml_base_disp_khz &&
          hw.last_smu_dcf_khz == hw.dml_base_dcf_khz &&
          hw.last_smu_dpp_khz == hw.dml_base_dpp_khz,
          "S1_TEARDOWN_SMU_RESTORED_TO_1PIPE_BASELINE");
    CHECK(PhxRouteActiveCount(&pipe.Routes) == 1u &&
          hw.pipe0_writes == 0u &&
          hw.hdcp_dpcd_touches == 0u,
          "S1_TEARDOWN_ZERO_PIPE0_WRITES_AND_ZERO_HDCP");

    /* Negative control: disabling DP_DTO1 BEFORE OnOtgStop stalls CUR_MASTER_EN -> FAULT. */
    hw.otg1_stop_delay_reads = 0u;
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK,
          "S1_REPLUG_BEFORE_BAD_ORDER_CONTROL");
    ops.LinkDisable = rw_link_disable_wrong_order;
    sleepBefore = hw.sleep_calls;
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          pipe.State == PHX_EXT_STATE_FAULT &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_OTG_STOP_CB &&
          (hw.seg2[BC250_PHX_DCN314_OTG0_CONTROL + oOff] &
           BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK) != 0u &&
          hw.sleep_calls == (sleepBefore + 50u),
          "S1_WRONG_ORDER_DP_DTO1_OFF_FIRST_REFUSES_CUR_MASTER_DROP");

    rw_hw_destroy(&hw);
}

/* ============================================================================
 * Scenario 2: Real 2-Pipe DML + Retained Pipe 0 Compatibility Rejection
 * ========================================================================== */

static void test_scenario2_pipe0_compat_rejections(void)
{
    RwHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    int rc;

    /* 2a: Corrupt HUBP0_DCHUBP_REQ_SIZE_CONFIG -> PHX_DUAL_ERR_PANEL_INCOMPAT, 0 writes. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S2A_INIT");
    hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG] ^= BC250_PHX_DCN314_REQ_CHUNK_SIZE_MASK;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_PANEL_INCOMPAT &&
          hw.seg1_writes == 0u && hw.seg2_writes == 0u && hw.seg3_writes == 0u &&
          hw.mp1_writes == 0u && hw.smu_calls == 0u &&
          hw.dmub_alt_cmds == 0u && hw.dmub_tx_cmds == 0u && hw.lttpr_probe_reads == 0u,
          "S2A_CORRUPT_REQ_SIZE_CONFIG_REJECTED_ZERO_WRITES");
    rw_hw_destroy(&hw);

    /* 2b: HUBP0 UNBOUNDED_REQ_MODE set -> PHX_DUAL_ERR_UNBOUNDED, 0 writes. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S2B_INIT");
    hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL] |= BC250_PHX_DCN314_DCHUBP_CNTL_UNBOUNDED_REQ_MODE;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_UNBOUNDED &&
          hw.total_hw_writes == 0u && hw.smu_calls == 0u && hw.dmub_tx_cmds == 0u,
          "S2B_UNBOUNDED_REQ_MODE_REJECTED_ZERO_WRITES");
    rw_hw_destroy(&hw);

    /* 2c: OTG0_VSTARTUP_PARAM too low -> PHX_DUAL_ERR_PANEL_INCOMPAT, 0 writes. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S2C_INIT");
    hw.seg2[BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM] = 1u;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_PANEL_INCOMPAT &&
          hw.total_hw_writes == 0u && hw.smu_calls == 0u && hw.dmub_tx_cmds == 0u,
          "S2C_LOW_OTG0_VSTARTUP_REJECTED_ZERO_WRITES");
    rw_hw_destroy(&hw);

    /* 2d: DPPCLK0_DTO_PARAM too low for 1-pipe baseline restore -> PHX_DUAL_ERR_PANEL_INCOMPAT, 0 writes. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S2D_INIT");
    hw.seg1[BC250_PHX_DCN314_DPPCLK0_DTO_PARAM] = (0xFFu << 16u) | 0x40u;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_PANEL_INCOMPAT &&
          hw.total_hw_writes == 0u && hw.smu_calls == 0u && hw.dmub_tx_cmds == 0u,
          "S2D_LOW_DPPCLK0_DTO_REJECTED_ZERO_WRITES");
    rw_hw_destroy(&hw);
}

/* ============================================================================
 * Scenario 3: Mid-Bringup Failure Rollbacks Restoring COMPBUF + SMU Baseline
 * ========================================================================== */

static void rw_check_clean_rollback(const RwHw *hw, const PHX_EXT_PIPE *pipe, const char *tag)
{
    const uint32_t pg1Cfg = BC250_PHX_DCN314_DOMAIN0_PG_CONFIG + BC250_PHX_DCN314_DOMAIN_PG_STRIDE;
    const uint32_t pg1St = BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE;
    const uint32_t otg1DtoReg = BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL +
                                BC250_PHX_DCN314_DCCG_OTG_STRIDE;
    uint32_t compCur = (hw->seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] &
                        BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
                       BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT;
    uint32_t pgState = (hw->seg2[pg1St] & BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_MASK) >>
                       BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT;

    CHECK((hw->seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 0x707u) == 0u &&
          compCur == RW_INITIAL_COMPBUF_SEGS &&
          hw->compbuf_restored_while_det1_nonzero == 0u &&
          pgState == 0u &&
          (hw->seg2[pg1Cfg] & BC250_PHX_DCN314_DOMAIN_PG_POWER_FORCEON_MASK) != 0u &&
          (hw->seg2[pg1Cfg] & BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) == 0u &&
          hw->domain1_pg_off_writes == 0u &&
          hw->dp_dto1_enabled == 0u &&
          (hw->seg1[otg1DtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) == 0u &&
          hw->last_smu_disp_khz == hw->dml_base_disp_khz &&
          hw->last_smu_dcf_khz == hw->dml_base_dcf_khz &&
          hw->last_smu_dpp_khz == hw->dml_base_dpp_khz &&
          pipe->ActiveStageMask == 0u &&
          pipe->State == PHX_EXT_STATE_IDLE &&
          PhxRouteActiveCount(&pipe->Routes) == 1u &&
          hw->pipe0_writes == 0u &&
          hw->hdcp_dpcd_touches == 0u,
          tag);
}

static void test_scenario3_mid_bringup_rollbacks(void)
{
    RwHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    const uint32_t oOff = BC250_PHX_DCN314_OTG_STRIDE;
    const uint32_t activeMask = BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK |
                                BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
    int rc;

    /* Step 4 failure: DCCG Pipe 1 DTO write fails. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S3_STEP4_INIT");
    hw.fail_dccg_write = 1;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_MMIO && pipe.FailedStep == 4u, "S3_STEP4_DCCG_RC");
    rw_check_clean_rollback(&hw, &pipe, "S3_STEP4_DCCG_CLEAN_ROLLBACK");
    rw_hw_destroy(&hw);

    /* Step 5 failure: Real PhxExtLinkEnable CR training fails across all fallback pairs. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S3_STEP5_INIT");
    hw.fail_dp_train_cr = 1;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_DP && pipe.FailedStep == 5u &&
          pipe.LastLinkResult.Status == PHX_EXT_LINK_ERR_TRAIN_CR &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_TRAIN_CR,
          "S3_STEP5_REAL_LINK_CR_RC");
    rw_check_clean_rollback(&hw, &pipe, "S3_STEP5_REAL_LINK_CR_CLEAN_ROLLBACK");
    rw_hw_destroy(&hw);

    /* Step 6 failure: HUBP1 write fails inside OnOtgReady. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S3_STEP6_INIT");
    hw.fail_hubp1_write = 1;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_MMIO && pipe.FailedStep == 6u && hw.otg1_control_writes == 0u,
          "S3_STEP6_HUBP1_RC_ZERO_OTG_WRITES");
    rw_check_clean_rollback(&hw, &pipe, "S3_STEP6_HUBP1_CLEAN_ROLLBACK");
    rw_hw_destroy(&hw);

    /* Step 7 failure: MPC1 stays busy inside OnOtgReady. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S3_STEP7_INIT");
    hw.seg3[BC250_PHX_DCN314_MPCC0_STATUS + BC250_PHX_DCN314_MPCC_STRIDE] = 0u;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_MPC && pipe.FailedStep == 7u && hw.otg1_control_writes == 0u,
          "S3_STEP7_MPC1_RC_ZERO_OTG_WRITES");
    rw_check_clean_rollback(&hw, &pipe, "S3_STEP7_MPC1_CLEAN_ROLLBACK");
    rw_hw_destroy(&hw);

    /* Step 8a failure: OTG1 master enable timeout (MASTER_EN==1 && CUR_MASTER_EN==0). */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S3_STEP8_OTG_INIT");
    hw.fail_otg1_enable = 1;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG && pipe.FailedStep == 8u &&
          pipe.LastLinkResult.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_OTG_READY_CB,
          "S3_STEP8_OTG_TIMEOUT_RC");
    CHECK(hw.otg1_enable_writes == 1u &&
          hw.otg1_disable_writes == 1u &&
          (hw.seg2[BC250_PHX_DCN314_OTG0_CONTROL + oOff] & activeMask) == 0u &&
          hw.otg1_cleared_while_dp_dto1_on == 1u &&
          hw.otg1_cleared_while_dp_dto1_off == 0u,
          "S3_STEP8_REAL_ROLLBACK_CLEARED_MASTER_EN_BEFORE_DTO_OFF");
    rw_check_clean_rollback(&hw, &pipe, "S3_STEP8_OTG_TIMEOUT_CLEAN_ROLLBACK");
    rw_hw_destroy(&hw);

    /* Step 8b failure: post-OnOtgReady DP_VID_STREAM_CNTL unblank fails in real PhxExtLinkEnable. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S3_UNBLANK_INIT");
    hw.fail_dp_unblank = 1;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_DP && pipe.FailedStep == 8u &&
          pipe.LastLinkResult.Status == PHX_EXT_LINK_ERR_IO &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_STREAM_UNBLANK &&
          hw.otg1_cleared_while_dp_dto1_on == 1u &&
          hw.otg1_cleared_while_dp_dto1_off == 0u &&
          (hw.seg2[BC250_PHX_DCN314_OTG0_CONTROL + oOff] & activeMask) == 0u,
          "S3_UNBLANK_FAIL_REAL_ROLLBACK_STOPPED_OTG_BEFORE_DTO_OFF");
    rw_check_clean_rollback(&hw, &pipe, "S3_UNBLANK_FAIL_CLEAN_ROLLBACK");
    rw_hw_destroy(&hw);
}

/* ============================================================================
 * Scenario 4: Symmetric OnOtgStop Fault Lockout, Contract, Idempotency,
 *             and DigBeIndex=3 / StreamEncIndex=1 Separation through Real DP
 * ========================================================================== */

static void test_scenario4_otg_stop_fault_and_contract(void)
{
    RwHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    PHX_EXT_LINK_SINK dummySink;
    PHX_EXT_LINK_ACTIVE dummyActive;
    PHX_EXT_LINK_RESULT lres;
    const uint32_t oOff = BC250_PHX_DCN314_OTG_STRIDE;
    const uint32_t pg1St = BC250_PHX_DCN314_DOMAIN0_PG_STATUS + BC250_PHX_DCN314_DOMAIN_PG_STRIDE;
    const uint32_t otg1DtoReg = BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL +
                                BC250_PHX_DCN314_DCCG_OTG_STRIDE;
    uint32_t writesBefore, smuBefore, sleepBefore, sleepUsBefore, compCur;
    uint32_t twoPipeDisp;
    int rc;

    /* 4a: Upfront contract checks on REAL PhxExtLinkEnable & PhxExtLinkDisable. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S4A_INIT");
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    memset(&dummySink, 0, sizeof(dummySink));
    memset(&dummyActive, 0, sizeof(dummyActive));
    lres = PhxExtLinkEnable(&ops.LinkOps, &req.Port, &dummySink, &req.Timing,
                            rw_dummy_otg_ready, NULL, &hw, &dummyActive);
    CHECK(lres.Status == PHX_EXT_LINK_ERR_ARGS &&
          lres.Stage == PHX_EXT_STAGE_VALIDATE_PORT &&
          hw.total_hw_writes == 0u && hw.dp_dto1_enabled == 0u,
          "S4A_REAL_LINK_ENABLE_NULL_STOP_CB_REJECTED_ZERO_WRITES");
    lres = PhxExtLinkDisable(&ops.LinkOps, &req.Port, NULL, &hw);
    CHECK(lres.Status == PHX_EXT_LINK_ERR_ARGS &&
          lres.Stage == PHX_EXT_STAGE_VALIDATE_PORT &&
          hw.total_hw_writes == 0u,
          "S4A_REAL_LINK_DISABLE_NULL_STOP_CB_REJECTED_ZERO_WRITES");
    rw_hw_destroy(&hw);

    /* 4b: Stuck OTG1 (CUR_MASTER_EN==1) during REAL PhxExtLinkDisable ->
     *     ~50 ms SleepUs, DP_DTO1 stays ON in seg1, FAULT state, zero-write lockout. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S4B_INIT");
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "S4B_BRINGUP_OK");
    twoPipeDisp = hw.last_smu_disp_khz;
    hw.fail_otg1_stop_stuck = 1;
    smuBefore = hw.smu_calls;
    sleepBefore = hw.sleep_calls;
    sleepUsBefore = hw.sleep_total_us;
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    compCur = (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] &
               BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
              BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT;
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          pipe.State == PHX_EXT_STATE_FAULT &&
          pipe.LastLinkResult.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_OTG_STOP_CB &&
          hw.sleep_calls == (sleepBefore + 50u) &&
          hw.sleep_total_us >= (sleepUsBefore + 50000u) &&
          hw.otg1_stop_sleep_calls == 50u &&
          hw.otg1_stop_sleep_us == 50000u,
          "S4B_REAL_DISABLE_STUCK_OTG_SLEEPS_50MS_AND_FAULTS");
    CHECK(hw.dp_dto1_enabled == 1u &&
          (hw.seg1[otg1DtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u &&
          (((hw.seg2[pg1St] >> 30u) & 3u) == 0u) &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == RW_LIVE_DET0_SEGS &&
          compCur == (PHX_ROUTE_CRB_TOTAL_SEGMENTS - 2u * RW_LIVE_DET0_SEGS) &&
          hw.smu_calls == smuBefore &&
          hw.last_smu_disp_khz == twoPipeDisp &&
          hw.pipe0_writes == 0u &&
          hw.hdcp_dpcd_touches == 0u,
          "S4B_REAL_DISABLE_FAULT_KEEPS_DTO_DOMAIN1_DET1_COMPBUF_SMU_INTACT");

    writesBefore = hw.total_hw_writes;
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG && pipe.State == PHX_EXT_STATE_FAULT &&
          hw.total_hw_writes == writesBefore,
          "S4B_FAULT_LOCKOUT_REFUSES_BRINGUP_ZERO_WRITES");
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_ERR_OTG && pipe.State == PHX_EXT_STATE_FAULT &&
          hw.total_hw_writes == writesBefore,
          "S4B_FAULT_LOCKOUT_REFUSES_TEARDOWN_ZERO_WRITES");
    rw_hw_destroy(&hw);

    /* 4c(i): Stuck OTG1 during REAL PhxExtLinkEnable rollback when OnOtgReady fails
     *        after writing OTG1_CONTROL.MASTER_EN = 1 + stuck OnOtgStop. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S4C1_INIT");
    hw.fail_otg1_enable = 1;
    hw.fail_otg1_stop_stuck = 2; /* CUR_MASTER_EN sticks 1 when OnOtgStop clears MASTER_EN */
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    compCur = (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] &
               BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
              BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT;
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          pipe.State == PHX_EXT_STATE_FAULT &&
          pipe.LastLinkResult.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_OTG_STOP_CB &&
          hw.otg1_enable_writes == 1u &&
          hw.otg1_disable_writes == 1u &&
          hw.sleep_total_us >= 50000u &&
          hw.otg1_stop_sleep_calls == 50u &&
          hw.otg1_stop_sleep_us == 50000u &&
          hw.dp_dto1_enabled == 1u &&
          (hw.seg1[otg1DtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u &&
          (((hw.seg2[pg1St] >> 30u) & 3u) == 0u) &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == RW_LIVE_DET0_SEGS &&
          compCur == (PHX_ROUTE_CRB_TOTAL_SEGMENTS - 2u * RW_LIVE_DET0_SEGS) &&
          hw.smu_calls == 1u &&
          hw.pipe0_writes == 0u,
          "S4C1_REAL_ROLLBACK_ON_OTG_READY_FAIL_STUCK_STOP_FAULTS_AND_KEEPS_DTO");
    writesBefore = hw.total_hw_writes;
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG && pipe.State == PHX_EXT_STATE_FAULT &&
          hw.total_hw_writes == writesBefore,
          "S4C1_FAULT_LOCKOUT_REFUSES_BRINGUP_ZERO_WRITES");
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_ERR_OTG && hw.total_hw_writes == writesBefore,
          "S4C1_FAULT_LOCKOUT_REFUSES_TEARDOWN_ZERO_WRITES");
    rw_hw_destroy(&hw);

    /* 4c(ii): Stuck OTG1 during REAL PhxExtLinkEnable post-OnOtgReady rollback when
     *         DP_VID_STREAM_CNTL unblank fails (fail_dp_unblank=1) + stuck OnOtgStop. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S4C2_INIT");
    hw.fail_dp_unblank = 1;
    hw.fail_otg1_stop_stuck = 1;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    compCur = (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] &
               BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
              BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT;
    CHECK(rc == PHX_DUAL_ERR_OTG &&
          pipe.State == PHX_EXT_STATE_FAULT &&
          pipe.LastLinkResult.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK &&
          pipe.LastLinkResult.Stage == PHX_EXT_STAGE_OTG_STOP_CB &&
          hw.sleep_total_us >= 50000u &&
          hw.otg1_stop_sleep_calls == 50u &&
          hw.otg1_stop_sleep_us == 50000u &&
          hw.dp_dto1_enabled == 1u &&
          (hw.seg1[otg1DtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u &&
          (((hw.seg2[pg1St] >> 30u) & 3u) == 0u) &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL] & 7u) == RW_LIVE_DET0_SEGS &&
          compCur == (PHX_ROUTE_CRB_TOTAL_SEGMENTS - 2u * RW_LIVE_DET0_SEGS) &&
          hw.smu_calls == 1u &&
          hw.pipe0_writes == 0u,
          "S4C2_REAL_ROLLBACK_UNBLANK_FAIL_STUCK_STOP_FAULTS_AND_KEEPS_DTO");
    writesBefore = hw.total_hw_writes;
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_OTG && pipe.State == PHX_EXT_STATE_FAULT &&
          hw.total_hw_writes == writesBefore,
          "S4C2_FAULT_LOCKOUT_REFUSES_BRINGUP_ZERO_WRITES");
    rc = PhxDualTeardownPipe1(&ops, &pipe);
    CHECK(rc == PHX_DUAL_ERR_OTG && hw.total_hw_writes == writesBefore,
          "S4C2_FAULT_LOCKOUT_REFUSES_TEARDOWN_ZERO_WRITES");
    rw_hw_destroy(&hw);

    /* 4d: OnOtgStop idempotency through REAL PhxExtLinkDisable:
     *     already-stopped (0 writes) and double-stop (0 extra writes). */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S4D_INIT");
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "S4D_BRINGUP_1");
    hw.seg2[BC250_PHX_DCN314_OTG0_CONTROL + oOff] = 0u;
    hw.otg1_control_writes = 0u;
    CHECK(PhxDualTeardownPipe1(&ops, &pipe) == PHX_DUAL_OK &&
          hw.otg1_control_writes == 0u &&
          hw.dp_dto1_enabled == 0u &&
          (hw.seg1[otg1DtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) == 0u,
          "S4D_IDEMPOTENT_ALREADY_STOPPED_ZERO_WRITES");

    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "S4D_BRINGUP_2");
    ops.LinkDisable = rw_link_disable_double_stop;
    CHECK(PhxDualTeardownPipe1(&ops, &pipe) == PHX_DUAL_OK &&
          hw.otg1_writes_after_stop == hw.otg1_writes_before_stop &&
          hw.dp_dto1_enabled == 0u &&
          hw.pipe0_writes == 0u,
          "S4D_SECOND_ON_OTG_STOP_ZERO_EXTRA_WRITES");
    rw_hw_destroy(&hw);

    /* 4e: Strict DigBeIndex=3 / StreamEncIndex=1 register separation across full
     *     REAL PhxDualBringUpPipe1 + PhxExtLinkEnable + PhxDualTeardownPipe1 + PhxExtLinkDisable. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S4E_INIT");
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    req.Port.PhyId = 3u;
    req.Port.DigBeIndex = 3u;
    req.Port.StreamEncIndex = 1u;
    req.Port.AuxEngine = 2u;
    req.Port.HpdEngine = 3u;
    req.Port.OtgIndex = 1u;
    hw.audit_dig_sep = 1u;
    hw.audit_expected_be = 3u;
    hw.audit_expected_fe = 1u;
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK &&
          pipe.State == PHX_EXT_STATE_ACTIVE,
          "S4E_DIGBE3_FE1_BRINGUP_OK");
    {
        uint32_t be3Reg = BC250_PHX_DCN314_DIG0_DIG_BE_CNTL + 3u * BC250_PHX_DCN314_DIG_STRIDE;
        uint32_t feSel = (hw.seg2[be3Reg] & BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_MASK) >>
                         BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_SHIFT;
        CHECK(feSel == (1u << 1u), "S4E_DIGBE3_FE_SOURCE_SELECT_IS_BIT1");
    }
    CHECK(PhxDualTeardownPipe1(&ops, &pipe) == PHX_DUAL_OK &&
          hw.audit_dig_bad_writes == 0u &&
          hw.audit_be_writes > 0u &&
          hw.audit_fe_writes > 0u &&
          hw.dp_dto1_enabled == 0u &&
          hw.pipe0_writes == 0u &&
          hw.hdcp_dpcd_touches == 0u,
          "S4E_DIGBE3_FE1_STRICT_SEPARATION_ZERO_CROSS_HITS");
    rw_hw_destroy(&hw);
}

/* ============================================================================
 * Scenario 5: Blank/Flip/Scanout/Drain + Real otg_vsync.h Multi-OTG/Clone
 * ========================================================================== */

static void test_scenario5_flip_blank_drain_and_otg_vsync(void)
{
    RwHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    const uint32_t oOff = BC250_PHX_DCN314_OTG_STRIDE;
    const uint64_t addrPrev = RW_VRAM_MC_BASE + 0x1F000000ULL;
    const uint64_t addrA = RW_VRAM_MC_BASE + 0x20000000ULL;
    const uint64_t addrB = RW_VRAM_MC_BASE + 0x21000000ULL;
    const uint64_t addrC = RW_VRAM_MC_BASE + 0x22000000ULL;
    uint64_t scanned = 0ULL;
    int inBlank = 0;
    uint32_t scanLine = 0u;
    uint32_t sleepBefore;

    /* Part 5a: StartBlanked vs ExplicitBlanked, Flip/Pending/ScanLine, DrainPipe1ForDestroy. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S5A_INIT");
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    req.StartBlanked = 1u;
    req.PrimaryAddr = 0ULL;
    req.PitchBytes = 0u;

    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK &&
          pipe.StartBlanked == 1u && pipe.CurrentAddr == 0ULL &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "S5A_START_BLANKED_BRINGUP_OK");

    /* SetBlank(0) must keep HUBP1_BLANK_EN==1 while CurrentAddr==0 (no DMA from addr 0). */
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1 &&
          (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] &
           BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u,
          "S5A_SET_BLANK_0_NEVER_UNBLANKS_ADDR_ZERO");

    /* First valid flip unblanks HUBP1; test pending -> latched scanout readback. */
    hw.seg2[BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE + hOff] = (uint32_t)(addrPrev & ~0xFFULL);
    hw.seg2[BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI + hOff] = (uint32_t)(addrPrev >> 32u);
    hw.hold_hubp1_flip_pending = 1;
    CHECK(PhxDualFlipPipe1(&ops, &pipe, addrA, 2560u * 4u, 0) == PHX_DUAL_OK &&
          pipe.StartBlanked == 0u && PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0,
          "S5A_FIRST_FLIP_UNBLANKS_HUBP1");
    CHECK(PhxDualFlipPendingPipe1(&ops, &pipe, RW_VRAM_MC_BASE, RW_VRAM_LENGTH, addrA) == 1 &&
          PhxDualReadScanoutAddressPipe1(&ops, &pipe, RW_VRAM_MC_BASE, RW_VRAM_LENGTH, &scanned) == PHX_DUAL_OK &&
          scanned == addrPrev,
          "S5A_FLIP_PENDING_REPORTS_1_AND_PREV_ADDR");

    /* Simulate VSync latch completing flip to addrA. */
    hw.seg2[BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL + hOff] &= ~BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING;
    hw.seg2[BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE + hOff] = (uint32_t)(addrA & ~0xFFULL);
    hw.seg2[BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI + hOff] = (uint32_t)(addrA >> 32u);
    hw.hold_hubp1_flip_pending = 0;
    CHECK(PhxDualFlipPendingPipe1(&ops, &pipe, RW_VRAM_MC_BASE, RW_VRAM_LENGTH, addrA) == 0 &&
          PhxDualReadScanoutAddressPipe1(&ops, &pipe, RW_VRAM_MC_BASE, RW_VRAM_LENGTH, &scanned) == PHX_DUAL_OK &&
          scanned == addrA,
          "S5A_FLIP_LATCHED_REPORTS_0_AND_NEW_ADDR");

    /* Active + blanking scanline readback on OTG1 (v_blank_end = 38, v_total = 1481). */
    hw.seg2[BC250_PHX_DCN314_OTG0_STATUS_POSITION + oOff] = 138u;
    CHECK(PhxDualReadScanLinePipe1(&ops, &pipe, &inBlank, &scanLine) == PHX_DUAL_OK &&
          inBlank == 0 && scanLine == 100u,
          "S5A_SCANLINE_ACTIVE_100");
    hw.seg2[BC250_PHX_DCN314_OTG0_STATUS_POSITION + oOff] = 12u;
    CHECK(PhxDualReadScanLinePipe1(&ops, &pipe, &inBlank, &scanLine) == PHX_DUAL_OK &&
          inBlank == 1 && scanLine == 0u,
          "S5A_SCANLINE_IN_BLANK");

    /* ExplicitBlanked preserved across flip until explicit SetBlank(0). */
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 1) == PHX_DUAL_OK &&
          pipe.ExplicitBlanked == 1u && PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "S5A_EXPLICIT_BLANK_ON");
    CHECK(PhxDualFlipPipe1(&ops, &pipe, addrB, 2560u * 4u, 0) == PHX_DUAL_OK &&
          pipe.CurrentAddr == addrB && pipe.ExplicitBlanked == 1u &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "S5A_FLIP_WHILE_EXPLICIT_BLANKED_STAYS_BLANKED");
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK &&
          pipe.ExplicitBlanked == 0u && PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0,
          "S5A_SET_BLANK_0_UNBLANKS");

    /* DrainPipe1ForDestroy sets BLANK_EN | TTU_DISABLE, waits NO_OUTSTANDING_REQ, guards addr 0. */
    hw.hubp1_drain_delay_reads = 4u;
    sleepBefore = hw.sleep_calls;
    CHECK(PhxDualDrainPipe1ForDestroy(&ops, &pipe) == PHX_DUAL_OK &&
          hw.sleep_calls == (sleepBefore + 4u) &&
          (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] &
           (BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
            BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE |
            BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ)) ==
              (BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
               BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE |
               BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) &&
          pipe.StartBlanked == 1u && pipe.CurrentAddr == 0ULL,
          "S5A_DRAIN_FOR_DESTROY_BLANKS_DISABLES_TTU_AND_WAITS");
    CHECK(PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1,
          "S5A_DRAIN_BLOCKS_UNBLANK_UNTIL_FRESH_FLIP");
    CHECK(PhxDualFlipPipe1(&ops, &pipe, addrC, 2560u * 4u, 0) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0 &&
          (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] &
           BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE) == 0u &&
          hw.pipe0_writes == 0u,
          "S5A_FRESH_FLIP_AFTER_DRAIN_UNBLANKS_ZERO_PIPE0_WRITES");
    rw_hw_destroy(&hw);

    /* Part 5b: REAL otg_vsync.h extended, external-only Source 0, and clone latching. */
    {
        BC250_OTG_VSYNC otgs[BC250_OTG_COUNT];
        volatile LONG mask = 0L;
        ULONG singleSrc = 99u;
        LONG gen0Before, gen1Before;

        memset(otgs, 0, sizeof(otgs));

        /* Extended mode: bind OTG0 (Target 0x100, Source 0) stopped -> running -> mask 0x1. */
        Bc250OtgBindWithState(otgs, &mask, 0u, 0x100u, 0u, FALSE);
        CHECK(mask == 0x1L && Bc250OtgIsBound(&otgs[0]) == TRUE && Bc250OtgIsRunning(&otgs[0]) == FALSE,
              "S5B_OTG0_BOUND_STOPPED_MASK_0X1");
        gen0Before = otgs[0].RouteGen;
        Bc250OtgSetRunning(otgs, 0u, TRUE);
        CHECK(Bc250OtgIsRunning(&otgs[0]) == TRUE && otgs[0].RouteGen != gen0Before,
              "S5B_OTG0_RUNNING_ADVANCES_ROUTEGEN");

        /* Add OTG1 (Target 0x101, Source 1) stopped -> running -> mask 0x3. */
        Bc250OtgBindWithState(otgs, &mask, 1u, 0x101u, 1u, FALSE);
        CHECK(mask == 0x3L &&
              Bc250OtgActiveSourceTopology(otgs, (ULONG)mask, 2u, &singleSrc) == 1u &&
              singleSrc == 0u,
              "S5B_OTG1_BOUND_STOPPED_MASK_0X3_SINGLE_ACTIVE_SRC0");
        Bc250OtgSetRunning(otgs, 1u, TRUE);
        CHECK(Bc250OtgActiveSourceTopology(otgs, (ULONG)mask, 2u, &singleSrc) == 2u,
              "S5B_EXTENDED_2_ACTIVE_SOURCES");

        /* Independent source flips: Source 0 latches OTG0 only; Source 1 latches OTG1 only. */
        Bc250OtgRecordLatch(&otgs[0], 4u);
        CHECK(Bc250OtgAllRunningLatched(otgs, 0u, 4u) == TRUE &&
              Bc250OtgAllRunningLatched(otgs, 1u, 4u) == FALSE &&
              Bc250OtgLatchedMatches(&otgs[0], 4u) == TRUE &&
              Bc250OtgHasLatched(&otgs[1]) == FALSE,
              "S5B_EXTENDED_SRC0_LATCH_ISOLATED_FROM_SRC1");
        Bc250OtgRecordLatch(&otgs[1], 6u);
        CHECK(Bc250OtgAllRunningLatched(otgs, 1u, 6u) == TRUE &&
              Bc250OtgAllRunningLatched(otgs, 0u, 4u) == TRUE,
              "S5B_EXTENDED_SRC1_LATCH_ISOLATED_FROM_SRC0");

        /* Mask transitions: 0x3 -> 0x1 (unbind OTG1) -> 0x2 (external-only Source 0) -> 0x0. */
        Bc250OtgUnbind(otgs, &mask, 1u);
        CHECK(mask == 0x1L && Bc250OtgIsBound(&otgs[1]) == FALSE, "S5B_MASK_0X3_TO_0X1");
        Bc250OtgUnbind(otgs, &mask, 0u);
        Bc250OtgBindWithState(otgs, &mask, 1u, 0x101u, 0u, TRUE);
        CHECK(mask == 0x2L &&
              Bc250OtgActiveSourceTopology(otgs, (ULONG)mask, 2u, &singleSrc) == 1u &&
              singleSrc == 0u &&
              Bc250OtgRunningTargetForSource(otgs, 0u, 0u) == 0x101u &&
              Bc250OtgFindByTarget(otgs, (ULONG)mask, 0x101u) == 1L,
              "S5B_MASK_EXTERNAL_ONLY_SOURCE0_0X2");
        Bc250OtgUnbind(otgs, &mask, 1u);
        CHECK(mask == 0x0L && Bc250OtgActiveSourceTopology(otgs, (ULONG)mask, 2u, &singleSrc) == 0u,
              "S5B_MASK_0X2_TO_0X0");

        /* Clone mode: OTG0 & OTG1 both bound to Source 0. */
        Bc250OtgBindWithState(otgs, &mask, 0u, 0x100u, 0u, TRUE);
        Bc250OtgBindWithState(otgs, &mask, 1u, 0x101u, 0u, TRUE);
        CHECK(mask == 0x3L &&
              Bc250OtgRunningCloneCount(otgs, 0u) == 2u &&
              Bc250OtgActiveSourceTopology(otgs, (ULONG)mask, 2u, &singleSrc) == 1u &&
              singleSrc == 0u,
              "S5B_CLONE_RUNNING_COUNT_IS_2");

        /* Partial latch (OTG0 only) is FALSE; complete latch (OTG0 + OTG1) is TRUE. */
        Bc250OtgRecordLatch(&otgs[0], 10u);
        CHECK(Bc250OtgAllRunningLatched(otgs, 0u, 10u) == FALSE,
              "S5B_CLONE_SINGLE_OTG_LATCH_NOT_COMPLETE");
        Bc250OtgRecordLatch(&otgs[1], 10u);
        CHECK(Bc250OtgAllRunningLatched(otgs, 0u, 10u) == TRUE,
              "S5B_CLONE_BOTH_OTGS_LATCHED_COMPLETE");

        /* ISR ACK + epoch invalidation advances RouteGen and clears clone latches. */
        gen1Before = otgs[1].RouteGen;
        CHECK(Bc250OtgAckIsr(&otgs[1]) == TRUE && otgs[1].PendingAckGen == gen1Before,
              "S5B_CLONE_ISR_ACK_CAPTURES_ROUTEGEN");
        Bc250OtgInvalidateEpoch(otgs, 1u);
        CHECK(otgs[1].RouteGen != gen1Before && otgs[1].PendingAckGen == 0L &&
              Bc250OtgAllRunningLatched(otgs, 0u, 10u) == FALSE,
              "S5B_EPOCH_INVALIDATE_CLEARS_PENDING_AND_CLONE_LATCHES");

        /* Detach OTG1 drops clone count cleanly from 2 to 1. */
        Bc250OtgUnbind(otgs, &mask, 1u);
        CHECK(mask == 0x1L && Bc250OtgRunningCloneCount(otgs, 0u) == 1u &&
              Bc250OtgRunningTargetSlotMask(otgs, 0x100u, 2u) == 0x1u,
              "S5B_CLONE_DETACH_OTG1_DROPS_COUNT_TO_1");
    }
}

/* ============================================================================
 * Scenario 6: Exact Timing Comparison (PhxDualTimingEquals) + Real EDID Parse
 * ========================================================================== */

static void rw_target_to_ext_timing(const BC250_TARGET_TIMING *src, PHX_EXT_LINK_TIMING *dst)
{
    memset(dst, 0, sizeof(*dst));
    dst->PixelClockKhz = (uint32_t)src->PixelClockKhz;
    dst->DpDtoRefclkKhz = BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ;
    dst->HActive = (uint32_t)src->HActive;
    dst->VActive = (uint32_t)src->VActive;
    dst->HTotal = (uint32_t)(src->HActive + src->HBlank);
    dst->VTotal = (uint32_t)(src->VActive + src->VBlank);
    dst->HBlankEnd = (uint32_t)(src->HBlank - src->HSyncOffset);
    dst->HBlankStart = dst->HBlankEnd + dst->HActive;
    dst->VBlankEnd = (uint32_t)(src->VBlank - src->VSyncOffset);
    dst->VBlankStart = dst->VBlankEnd + dst->VActive;
    dst->HSyncWidth = (uint32_t)src->HSyncWidth;
    dst->VSyncWidth = (uint32_t)src->VSyncWidth;
    dst->HSyncPolNeg = ((src->Flags & 0x02u) == 0u) ? 1u : 0u;
    dst->VSyncPolNeg = ((src->Flags & 0x04u) == 0u) ? 1u : 0u;
    dst->Bpc = 8u;
}

static void test_scenario6_edid_and_exact_timing_compare(void)
{
    uint8_t edid[128];
    BC250_EDID_INFO info;
    PHX_EXT_LINK_TIMING t60, t120, mut;
    unsigned long hz60, hz120;

    rw_build_edid_dual_1080p(edid);
    memset(&info, 0, sizeof(info));
    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK,
          "S6_EDID_PARSE_DUAL_1080P_OK");
    CHECK(info.TargetCount >= 2u &&
          info.Targets[0].HActive == 1920u && info.Targets[0].VActive == 1080u &&
          info.Targets[1].HActive == 1920u && info.Targets[1].VActive == 1080u,
          "S6_EDID_CONTAINS_TWO_1920X1080_TARGETS");

    hz60 = Bc250TargetRefreshMilliHz(&info.Targets[0]);
    hz120 = Bc250TargetRefreshMilliHz(&info.Targets[1]);
    CHECK(hz60 >= 59900ul && hz60 <= 60100ul &&
          hz120 >= 119900ul && hz120 <= 120100ul &&
          Bc250TargetTimingEqual(&info.Targets[0], &info.Targets[1]) == 0,
          "S6_EDID_DISTINGUISHES_1080P60_AND_1080P120");

    rw_target_to_ext_timing(&info.Targets[0], &t60);
    rw_target_to_ext_timing(&info.Targets[1], &t120);
    CHECK(PhxDualTimingEquals(&t60, &t60) == 1, "S6_TIMING_EQUALS_SELF");
    CHECK(PhxDualTimingEquals(&t60, &t120) == 0,
          "S6_TIMING_DISTINGUISHES_SAME_DIMS_DIFF_PCLK");

    mut = t60;
    mut.HBlankEnd += 8u;
    CHECK(PhxDualTimingEquals(&t60, &mut) == 0, "S6_TIMING_DISTINGUISHES_HBLANK");
    mut = t60;
    mut.HSyncPolNeg ^= 1u;
    CHECK(PhxDualTimingEquals(&t60, &mut) == 0, "S6_TIMING_DISTINGUISHES_POLARITY");
    mut = t60;
    mut.Bpc = 10u;
    CHECK(PhxDualTimingEquals(&t60, &mut) == 0, "S6_TIMING_DISTINGUISHES_BPC_8_VS_10");
    mut = t60;
    mut.Bpc = 0u; /* 0 defaults to 8 bpc */
    CHECK(PhxDualTimingEquals(&t60, &mut) == 1, "S6_TIMING_BPC_0_NORMALIZES_TO_8");
    mut = t60;
    mut.OdmCombine = 1u;
    CHECK(PhxDualTimingEquals(&t60, &mut) == 0, "S6_TIMING_DISTINGUISHES_ODM");
}

/* ============================================================================
 * Scenario 7: Real DMUB Inbox1 Attach, Real nagi_phx_dmub_inbox1_mc_addr,
 *             Real nagi_phx_dmub_clk_mgr_notify_clocks, and Read-Only Probe
 * ========================================================================== */

static void test_scenario7_dmub_attach_cw4_and_readonly_probe(void)
{
    RwHw hw;
    NagiPhxDmubInboxIo io;
    NagiPhxDmubInbox1 ring;
    NagiPhxDmubInbox1 ringShifted;
    NagiPhxDmubInbox1 ringBad;
    NagiPhxDmubQueryDpAltReply altRep;
    NagiPhxDmubNotifyClocksCmd clkCmd;
    uint8_t expectedClkBytes[NAGI_PHX_DMUB_RB_CMD_SIZE];
    PHX_EXT_SNAPSHOT snap;
    PHX_DCHUB_REFCLK_KHZ refclk;
    uint64_t cw4Mc;
    uint64_t ringMc;
    int rc;

    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S7_INIT");

    /* 7a: Read-only probe path performs ZERO hardware MMIO writes. */
    CHECK(PhxExtCaptureSnapshot(rw_ext_seg2_reader, &hw, NULL, 1u, &snap) == 1 &&
          snap.Valid == 1u && snap.HubpValid[0] == 1u && snap.HubpValid[1] == 0u,
          "S7A_PASSIVE_SNAPSHOT_VALID");
    refclk = PhxDchubRefclkFromGlobalTimer(hw.seg2[BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL]);
    CHECK(refclk.Khz == 24000u, "S7A_PROBE_REFCLK_24MHZ");

    /* Real nagi_phx_dmub_inbox1_attach from nagi_phoenix.lib attaches read-only. */
    rc = rw_dmub_open(&hw, &io, &ring);
    CHECK(rc == NAGI_PHX_OK && ring.initialized == 1u &&
          ring.dmcub_inbox1_base == BC250_PHX_DCN314_DMCUB_CW4_BASE &&
          ring.cw4_base_29 == (BC250_PHX_DCN314_DMCUB_CW4_BASE & NAGI_PHX_DMUB_CW4_ADDR_MASK) &&
          ring.size_bytes == NAGI_PHX_DMUB_RB_DEFAULT_SIZE,
          "S7A_REAL_DMUB_INBOX1_ATTACH_OK");
    CHECK(hw.total_hw_writes == 0u && hw.seg1_writes == 0u &&
          hw.seg2_writes == 0u && hw.seg3_writes == 0u && hw.mp1_writes == 0u,
          "S7A_READONLY_PROBE_AND_ATTACH_ZERO_WRITES");

    /* 7b: REAL nagi_phx_dmub_inbox1_mc_addr(cw4_mc, &ring) never adds 0x64000000. */
    cw4Mc = ((uint64_t)hw.seg2[BC250_PHX_DCN314_DMCUB_REGION3_CW4_OFFSET_HIGH] << 32u) |
            (uint64_t)hw.seg2[BC250_PHX_DCN314_DMCUB_REGION3_CW4_OFFSET];
    ringMc = nagi_phx_dmub_inbox1_mc_addr(cw4Mc, &ring);
    CHECK(cw4Mc == 0x80F0000000ULL && ringMc == 0x80F0000000ULL,
          "S7B_REAL_MC_ADDR_CW4_BASE_IS_0X80F0000000");

    /* Shifted Inbox1 inside CW4: INBOX1_BASE=0x64004000 with 29-bit silicon CW4_BASE=0x04000000. */
    hw.seg2[BC250_PHX_DCN314_DMCUB_INBOX1_BASE_ADDRESS] = 0x64004000u;
    rc = rw_dmub_open(&hw, &io, &ringShifted);
    ringMc = nagi_phx_dmub_inbox1_mc_addr(cw4Mc, &ringShifted);
    CHECK(rc == NAGI_PHX_OK &&
          ringShifted.dmcub_inbox1_base == 0x64004000u &&
          ringShifted.cw4_base_29 == 0x04000000u &&
          ringMc == 0x80F0004000ULL,
          "S7B_REAL_MC_ADDR_SHIFTED_0X4000_IS_0X80F0004000");

    /* Overflow guard on real nagi_phx_dmub_inbox1_mc_addr returns 0. */
    CHECK(nagi_phx_dmub_inbox1_mc_addr(0xFFFFFFFFFFFFF000ULL, &ringShifted) == 0ULL &&
          nagi_phx_dmub_inbox1_mc_addr(cw4Mc, NULL) == 0ULL,
          "S7B_REAL_MC_ADDR_OVERFLOW_AND_NULL_GUARD");

    /* Out-of-window INBOX1 base rejected cleanly by real attach and mc_addr returns 0. */
    hw.seg2[BC250_PHX_DCN314_DMCUB_INBOX1_BASE_ADDRESS] = 0x640FF000u;
    rc = rw_dmub_open(&hw, &io, &ringBad);
    CHECK(rc == NAGI_PHX_ERR_INVALID && ringBad.initialized == 0u &&
          nagi_phx_dmub_inbox1_mc_addr(cw4Mc, &ringBad) == 0ULL,
          "S7B_CW4_OUT_OF_WINDOW_REJECTED_BY_REAL_ATTACH");

    /* Restore base Inbox1 address and re-attach for command round-trips. */
    hw.seg2[BC250_PHX_DCN314_DMCUB_INBOX1_BASE_ADDRESS] = BC250_PHX_DCN314_DMCUB_CW4_BASE;
    CHECK(rw_dmub_open(&hw, &io, &ring) == NAGI_PHX_OK, "S7C_REATTACH_OK");

    /* 7c: Real DMUB VBIOS query over attached Inbox1 ring verifies round-trip reply. */
    hw.dmub_alt_is_usb = 1;
    hw.dmub_alt_is_dp4 = 0;
    memset(&altRep, 0, sizeof(altRep));
    rc = nagi_phx_dmub_vbios_query_dp_alt(&ring, &io, 2u, &altRep);
    CHECK(rc == NAGI_PHX_OK && altRep.phy_id == 2u &&
          altRep.is_usb == 1u && altRep.is_dp4 == 0u &&
          hw.seg2[BC250_PHX_DCN314_DMCUB_INBOX1_WPTR] == NAGI_PHX_DMUB_RB_CMD_SIZE &&
          hw.seg2[BC250_PHX_DCN314_DMCUB_INBOX1_RPTR] == NAGI_PHX_DMUB_RB_CMD_SIZE,
          "S7C_REAL_DMUB_QUERY_DP_ALT_ROUNDTRIP_OK");

    /* 7d: Real nagi_phx_dmub_clk_mgr_notify_clocks(&ring, &io, &clkCmd) over Inbox1. */
    memset(&clkCmd, 0, sizeof(clkCmd));
    clkCmd.dispclk_khz = hw.dml_base_disp_khz;
    clkCmd.dppclk_khz = hw.dml_base_dpp_khz;
    clkCmd.dcfclk_khz = hw.dml_base_dcf_khz;
    clkCmd.dcfclk_deep_sleep_khz = 100000u;
    memset(expectedClkBytes, 0, sizeof(expectedClkBytes));
    CHECK(nagi_phx_dmub_encode_clk_mgr_notify_clocks(&clkCmd, expectedClkBytes) == NAGI_PHX_OK,
          "S7D_ENCODE_CLK_MGR_NOTIFY_CLOCKS_OK");
    rc = nagi_phx_dmub_clk_mgr_notify_clocks(&ring, &io, &clkCmd);
    CHECK(rc == NAGI_PHX_OK &&
          hw.dmub_clk_cmds == 1u &&
          hw.dmub_last_clk_cmd[0] == NAGI_PHX_DMUB_CMD_CLK_MGR &&
          hw.dmub_last_clk_cmd[1] == NAGI_PHX_DMUB_CLK_MGR_NOTIFY_CLOCKS &&
          memcmp(hw.dmub_last_clk_cmd, expectedClkBytes, NAGI_PHX_DMUB_RB_CMD_SIZE) == 0 &&
          hw.seg2[BC250_PHX_DCN314_DMCUB_INBOX1_WPTR] == (2u * NAGI_PHX_DMUB_RB_CMD_SIZE) &&
          hw.seg2[BC250_PHX_DCN314_DMCUB_INBOX1_RPTR] == (2u * NAGI_PHX_DMUB_RB_CMD_SIZE),
          "S7D_REAL_DMUB_CLK_MGR_NOTIFY_CLOCKS_SUBMITTED_OK");

    rw_hw_destroy(&hw);
}

/* ============================================================================
 * Scenario 8: Real-Wired C1 Drain+Flip/Blank Interleaving & H3 Rollbacks
 * ========================================================================== */

static void test_scenario8_c1_drain_interleaving_and_h3_rollbacks(void)
{
    RwHw hw;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    PHX_EXT_PIPE pipe;
    PHX_DUAL_BRINGUP_REQ req;
    const uint32_t hOff = BC250_PHX_DCN314_HUBP_STRIDE;
    const uint32_t drainBits = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                               BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
    uint32_t pollIter;
    int rc;

    /* 8a: Real-wired C1 flip injection before poll #0, during polls #0..#2,
     * after NO_OUTSTANDING_REQ==1, and racing SetBlank(TRUE). */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S8A_INIT");
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    CHECK(PhxDualBringUpPipe1(&ops, &caps, &pipe, &req) == PHX_DUAL_OK, "S8A_BRINGUP");

    hw.hubp1_drain_delay_reads = 3u;
    hw.c1_ops = &ops;
    hw.c1_pipe = &pipe;
    hw.c1_hook_mode = 1u;
    rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
    CHECK(rc == PHX_DUAL_OK &&
          hw.c1_injected_count == 1u &&
          hw.c1_last_flip_rc == PHX_DUAL_ERR_BUSY &&
          hw.c1_flip_mmio_delta == 0u &&
          (hw.c1_cntl_after_inject & drainBits) == drainBits &&
          pipe.Pipe1Draining == 0u && pipe.StartBlanked == 1u && pipe.CurrentAddr == 0ULL,
          "S8A_C1_FLIP_BEFORE_POLL0_REJECTED_BUSY");

    for (pollIter = 0u; pollIter < 3u; pollIter++) {
        CHECK(PhxDualFlipPipe1(&ops, &pipe, RW_VRAM_MC_BASE + 0x24000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK,
              "S8A_REARM_FLIP_BEFORE_POLL_ITER");
        hw.hubp1_drain_delay_reads = 4u;
        hw.c1_injected_count = 0u;
        hw.c1_sleep_seen = 0u;
        hw.c1_target_sleep_idx = pollIter;
        hw.c1_hook_mode = 2u;
        rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
        CHECK(rc == PHX_DUAL_OK &&
              hw.c1_injected_count == 1u &&
              hw.c1_last_flip_rc == PHX_DUAL_ERR_BUSY &&
              hw.c1_flip_mmio_delta == 0u &&
              (hw.c1_cntl_after_inject & drainBits) == drainBits &&
              pipe.Pipe1Draining == 0u && pipe.StartBlanked == 1u && pipe.CurrentAddr == 0ULL,
              "S8A_C1_FLIP_DURING_POLL_ITER_REJECTED_BUSY");
    }

    CHECK(PhxDualFlipPipe1(&ops, &pipe, RW_VRAM_MC_BASE + 0x25000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK,
          "S8A_REARM_FLIP_BEFORE_POST_READY");
    hw.hubp1_drain_delay_reads = 2u;
    hw.c1_injected_count = 0u;
    hw.c1_hook_mode = 3u;
    rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
    CHECK(rc == PHX_DUAL_OK &&
          hw.c1_injected_count == 1u &&
          hw.c1_last_flip_rc == PHX_DUAL_ERR_BUSY &&
          hw.c1_flip_mmio_delta == 0u &&
          (hw.c1_cntl_after_inject & (drainBits | BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ)) ==
              (drainBits | BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) &&
          pipe.Pipe1Draining == 0u,
          "S8A_C1_FLIP_AFTER_NO_OUTSTANDING_BEFORE_END_REJECTED_BUSY");

    CHECK(PhxDualFlipPipe1(&ops, &pipe, RW_VRAM_MC_BASE + 0x26000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK,
          "S8A_REARM_FLIP_BEFORE_BLANK_RACE");
    hw.hubp1_drain_delay_reads = 2u;
    hw.c1_injected_count = 0u;
    hw.c1_hook_mode = 4u;
    rc = PhxDualDrainPipe1ForDestroy(&ops, &pipe);
    CHECK(rc == PHX_DUAL_OK &&
          hw.c1_last_blank_rc == PHX_DUAL_OK &&
          hw.c1_blank_mmio_delta == 0u &&
          (hw.c1_cntl_after_blank & drainBits) == drainBits &&
          hw.c1_last_flip_rc == PHX_DUAL_ERR_BUSY &&
          hw.c1_flip_mmio_delta == 0u &&
          pipe.ExplicitBlanked == 1u && pipe.StartBlanked == 1u &&
          pipe.Pipe1Draining == 0u && hw.pipe0_writes == 0u,
          "S8A_C1_SET_BLANK_TRUE_AND_FLIP_RACE_PRESERVES_DRAIN");
    CHECK(PhxDualFlipPipe1(&ops, &pipe, RW_VRAM_MC_BASE + 0x27000000ULL, 2560u * 4u, 0) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 1 &&
          PhxDualSetBlankPipe1(&ops, &pipe, 0) == PHX_DUAL_OK &&
          PhxDualPlaneBlankedPipe1(&ops, &pipe) == 0 &&
          (hw.seg2[BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff] & drainBits) == 0u,
          "S8A_C1_POST_DRAIN_EXPLICIT_BLANK_HONORED_AND_UNBLANKED");
    rw_hw_destroy(&hw);

    /* 8b: Real-wired H3 partial SMU MP1 failure (DCF+DISP ok, DPP fails) restores 1-pipe baseline. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S8B_INIT");
    hw.fail_smu_partial_dpp_once = 1;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_SMU &&
          pipe.FailedStep == 1u &&
          hw.smu_calls == 2u &&
          hw.smu_cur_disp_mhz == Bc250PhxDcn314KhzToMhzCeil(hw.dml_base_disp_khz) &&
          hw.smu_cur_dcf_mhz == Bc250PhxDcn314KhzToMhzCeil(hw.dml_base_dcf_khz) &&
          hw.smu_cur_dpp_mhz == Bc250PhxDcn314KhzToMhzCeil(hw.dml_base_dpp_khz) &&
          pipe.ActiveStageMask == 0u &&
          pipe.State == PHX_EXT_STATE_IDLE &&
          hw.pipe0_writes == 0u,
          "S8B_H3_REAL_MP1_PARTIAL_SMU_FAIL_RESTORES_BASELINE");
    rw_hw_destroy(&hw);

    /* 8c: Real-wired H3 SMU underclock reply restores 1-pipe baseline through MP1 mailbox. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S8C_INIT");
    hw.fail_smu_underclock_once = 1;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_SMU &&
          pipe.FailedStep == 1u &&
          hw.smu_calls == 2u &&
          hw.smu_cur_disp_mhz == Bc250PhxDcn314KhzToMhzCeil(hw.dml_base_disp_khz) &&
          hw.smu_cur_dcf_mhz == Bc250PhxDcn314KhzToMhzCeil(hw.dml_base_dcf_khz) &&
          hw.smu_cur_dpp_mhz == Bc250PhxDcn314KhzToMhzCeil(hw.dml_base_dpp_khz) &&
          pipe.ActiveStageMask == 0u &&
          pipe.State == PHX_EXT_STATE_IDLE &&
          hw.pipe0_writes == 0u,
          "S8C_H3_REAL_MP1_SMU_UNDERCLOCK_RESTORES_BASELINE");
    rw_hw_destroy(&hw);

    /* 8d: Real-wired H3 COMPBUF write + poll timeout restores SavedCompbufSegments (22) and SMU. */
    CHECK(rw_hw_init(&hw, RW_LIVE_DET0_SEGS, 0x00001001u) == 1, "S8D_INIT");
    hw.fail_compbuf_timeout_once = 1;
    rw_build_ops(&hw, &ops);
    rw_build_caps_and_req(&hw, &caps, &pipe, &req, NULL, RW_LIVE_DET0_SEGS);
    rc = PhxDualBringUpPipe1(&ops, &caps, &pipe, &req);
    CHECK(rc == PHX_DUAL_ERR_CRB &&
          pipe.FailedStep == 3u &&
          hw.compbuf_writes == 2u &&
          hw.compbuf_last_req == RW_INITIAL_COMPBUF_SEGS &&
          (hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] &
           BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_MASK) == RW_INITIAL_COMPBUF_SEGS &&
          ((hw.seg2[BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL] &
            BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
           BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT) == RW_INITIAL_COMPBUF_SEGS &&
          hw.smu_cur_disp_mhz == Bc250PhxDcn314KhzToMhzCeil(hw.dml_base_disp_khz) &&
          hw.domain1_pg_off_writes == 0u &&
          pipe.ActiveStageMask == 0u &&
          pipe.State == PHX_EXT_STATE_IDLE &&
          hw.pipe0_writes == 0u,
          "S8D_H3_REAL_COMPBUF_TIMEOUT_ROLLBACK_RESTORES_SAVED_SEGMENTS");
    rw_hw_destroy(&hw);
}

int main(void)
{
    test_scenario1_real_dml_bringup_and_teardown();
    test_scenario2_pipe0_compat_rejections();
    test_scenario3_mid_bringup_rollbacks();
    test_scenario4_otg_stop_fault_and_contract();
    test_scenario5_flip_blank_drain_and_otg_vsync();
    test_scenario6_edid_and_exact_timing_compare();
    test_scenario7_dmub_attach_cw4_and_readonly_probe();
    test_scenario8_c1_drain_interleaving_and_h3_rollbacks();

    printf("phoenix_dual_real_wiring_test: %u checks, %u failures\n", g_checks, g_failures);
    return (g_failures == 0u) ? 0 : 1;
}
