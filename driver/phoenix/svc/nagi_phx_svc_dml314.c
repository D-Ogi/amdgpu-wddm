/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Phoenix DCN 3.1.4 DML314 mode validation service wrapper (M6b Pillar 1).
 *
 * Wraps the 5 unmodified MIT Linux v7.3 dml314/ translation units behind the
 * plain-C nagi_phx_dcn314_api.h boundary with ZERO file-scope mutable globals
 * and ZERO cross-adapter state. This is the only svc translation unit in
 * dml_allowed_fp (caller must wrap nagi_phx_dml314_validate_mode in
 * KeSaveExtendedProcessorState / KeRestoreExtendedProcessorState at PASSIVE).
 */
#include "nagi_phx_dcn314_api.h"
#include "nagi_phoenix_api.h"
#include "linux_compat.h"
#include "dml/display_mode_lib.h"
#include "dml/dcn314/display_mode_vba_314.h"
#include "dml/dcn314/display_rq_dlg_calc_314.h"

#define PHX_DML_NUM_STATES 4u
#define PHX_DML_DEFAULT_REFCLK_KHZ 24000u

/* Caller-owned DML314 workspace: zero stack bloat, zero mutable globals. */
typedef struct NagiPhxDml314Workspace {
    struct display_mode_lib     lib;
    display_e2e_pipe_params_st  pipe;
    display_rq_regs_st          rq_regs;
    display_dlg_regs_st         dlg_regs;
    display_ttu_regs_st         ttu_regs;
} NagiPhxDml314Workspace;

/* Read-only Phoenix DCN 3.1.4 IP parameters (copied per-call into caller workspace). */
static const struct _vcs_dpi_ip_params_st k_phx_dcn314_ip = {
    .VBlankNomDefaultUS = 668,
    .gpuvm_enable = 0,
    .gpuvm_max_page_table_levels = 1,
    .hostvm_enable = 0,
    .hostvm_max_page_table_levels = 2,
    .rob_buffer_size_kbytes = 64,
    .det_buffer_size_kbytes = 320,
    .config_return_buffer_size_in_kbytes = 1792,
    .compressed_buffer_segment_size_in_kbytes = 64,
    .meta_fifo_size_in_kentries = 32,
    .zero_size_buffer_entries = 512,
    .compbuf_reserved_space_64b = 256,
    .compbuf_reserved_space_zs = 64,
    .dpp_output_buffer_pixels = 2560,
    .opp_output_buffer_lines = 1,
    .pixel_chunk_size_kbytes = 8,
    .meta_chunk_size_kbytes = 2,
    .min_meta_chunk_size_bytes = 256,
    .writeback_chunk_size_kbytes = 8,
    .ptoi_supported = false,
    .num_dsc = 4,
    .maximum_dsc_bits_per_component = 10,
    .dsc422_native_support = false,
    .is_line_buffer_bpp_fixed = true,
    .line_buffer_fixed_bpp = 48,
    .line_buffer_size_bits = 789504,
    .max_line_buffer_lines = 12,
    .writeback_interface_buffer_size_kbytes = 90,
    .max_num_dpp = 4,
    .max_num_otg = 4,
    .max_num_hdmi_frl_outputs = 1,
    .max_num_wb = 1,
    .max_dchub_pscl_bw_pix_per_clk = 4,
    .max_pscl_lb_bw_pix_per_clk = 2,
    .max_lb_vscl_bw_pix_per_clk = 4,
    .max_vscl_hscl_bw_pix_per_clk = 4,
    .max_hscl_ratio = 6,
    .max_vscl_ratio = 6,
    .max_hscl_taps = 8,
    .max_vscl_taps = 8,
    .dpte_buffer_size_in_pte_reqs_luma = 64,
    .dpte_buffer_size_in_pte_reqs_chroma = 34,
    .dispclk_ramp_margin_percent = 1,
    .max_inter_dcn_tile_repeaters = 8,
    .cursor_buffer_size = 16,
    .cursor_chunk_size = 2,
    .writeback_line_buffer_buffer_size = 0,
    .writeback_min_hscl_ratio = 1,
    .writeback_min_vscl_ratio = 1,
    .writeback_max_hscl_ratio = 1,
    .writeback_max_vscl_ratio = 1,
    .writeback_max_hscl_taps = 1,
    .writeback_max_vscl_taps = 1,
    .dppclk_delay_subtotal = 46,
    .dppclk_delay_scl = 50,
    .dppclk_delay_scl_lb_only = 16,
    .dppclk_delay_cnvc_formatter = 27,
    .dppclk_delay_cnvc_cursor = 6,
    .dispclk_delay_subtotal = 119,
    .dynamic_metadata_vm_enabled = false,
    .odm_combine_4to1_supported = false,
    .dcc_supported = true,
};

/* Read-only Phoenix DCN 3.1.4 SoC bounding box (4 states: 0..3, LPDDR5X baseline). */
static const struct _vcs_dpi_soc_bounding_box_st k_phx_dcn314_soc = {
    .clock_limits = {
        {
            .state = 0,
            .dcfclk_mhz = 400.0,
            .fabricclk_mhz = 800.0,
            .socclk_mhz = 600.0,
            .dram_speed_mts = 3200.0,
            .dispclk_mhz = 1200.0,
            .dppclk_mhz = 1200.0,
            .phyclk_mhz = 600.0,
            .phyclk_d18_mhz = 667.0,
            .dscclk_mhz = 186.0,
            .dtbclk_mhz = 600.0,
        },
        {
            .state = 1,
            .dcfclk_mhz = 600.0,
            .fabricclk_mhz = 1200.0,
            .socclk_mhz = 800.0,
            .dram_speed_mts = 4800.0,
            .dispclk_mhz = 1200.0,
            .dppclk_mhz = 1200.0,
            .phyclk_mhz = 810.0,
            .phyclk_d18_mhz = 667.0,
            .dscclk_mhz = 209.0,
            .dtbclk_mhz = 600.0,
        },
        {
            .state = 2,
            .dcfclk_mhz = 800.0,
            .fabricclk_mhz = 1400.0,
            .socclk_mhz = 900.0,
            .dram_speed_mts = 6400.0,
            .dispclk_mhz = 1200.0,
            .dppclk_mhz = 1200.0,
            .phyclk_mhz = 810.0,
            .phyclk_d18_mhz = 667.0,
            .dscclk_mhz = 371.0,
            .dtbclk_mhz = 600.0,
        },
        {
            .state = 3,
            .dcfclk_mhz = 1000.0,
            .fabricclk_mhz = 1600.0,
            .socclk_mhz = 1000.0,
            .dram_speed_mts = 7500.0,
            .dispclk_mhz = 1200.0,
            .dppclk_mhz = 1200.0,
            .phyclk_mhz = 810.0,
            .phyclk_d18_mhz = 667.0,
            .dscclk_mhz = 417.0,
            .dtbclk_mhz = 600.0,
        },
    },
    .num_states = PHX_DML_NUM_STATES,
    .num_chans = 4,
    .dram_channel_width_bytes = 4,
    .sr_exit_time_us = 16.5,
    .sr_enter_plus_exit_time_us = 18.5,
    .sr_exit_z8_time_us = 268.0,
    .sr_enter_plus_exit_z8_time_us = 393.0,
    .writeback_latency_us = 12.0,
    .round_trip_ping_latency_dcfclk_cycles = 106,
    .urgent_latency_pixel_data_only_us = 4.0,
    .urgent_latency_pixel_mixed_with_vm_data_us = 4.0,
    .urgent_latency_vm_data_only_us = 4.0,
    .urgent_out_of_order_return_per_channel_pixel_only_bytes = 4096,
    .urgent_out_of_order_return_per_channel_pixel_and_vm_bytes = 4096,
    .urgent_out_of_order_return_per_channel_vm_only_bytes = 4096,
    .pct_ideal_sdp_bw_after_urgent = 80.0,
    .pct_ideal_dram_sdp_bw_after_urgent_pixel_only = 65.0,
    .pct_ideal_dram_sdp_bw_after_urgent_pixel_and_vm = 60.0,
    .pct_ideal_dram_sdp_bw_after_urgent_vm_only = 30.0,
    .max_avg_sdp_bw_use_normal_percent = 60.0,
    .max_avg_dram_bw_use_normal_percent = 60.0,
    .fabric_datapath_to_dcn_data_return_bytes = 32,
    .return_bus_width_bytes = 64,
    .downspread_percent = 0.38,
    .dcn_downspread_percent = 0.5,
    .gpuvm_min_page_size_bytes = 4096,
    .hostvm_min_page_size_bytes = 4096,
    .dispclk_dppclk_vco_speed_mhz = 2400.0,
    .do_urgent_latency_adjustment = false,
    .urgent_latency_adjustment_fabric_clock_component_us = 0.0,
    .urgent_latency_adjustment_fabric_clock_reference_mhz = 0.0,
};

static uint32_t phx_dml_double_to_u32(double v)
{
    if (!(v > 0.0)) {
        return 0u;
    }
    if (v >= 4294967295.0) {
        return 0xFFFFFFFFu;
    }
    return (uint32_t)(v + 0.5);
}

size_t nagi_phx_dml314_workspace_size(void)
{
    return sizeof(NagiPhxDml314Workspace);
}

/* This experiment accepts only the two measured panel timings. */
static bool phx_dml314_rx_input(const NagiPhxDmlModeIn *m)
{
    /* 64KB_R_X stores 128 RGB32 pixels per block row. The visible
     * width stays at 1600 even with a pitch of 13 blocks. */
    const bool native = m->rotation_deg == 0u && m->pitch_pixels == 1664u;
    const bool turned = (m->rotation_deg == 90u || m->rotation_deg == 270u) &&
                        m->pitch_pixels == 2560u;

    return (native || turned) &&
           m->h_active == 1600u && m->v_active == 2560u &&
           m->h_total == 1820u && m->pixel_clock_khz == 704990u &&
           m->h_blank_start == 1760u && m->h_blank_end == 160u &&
           m->h_sync_width == 30u && m->v_sync_width == 4u &&
           ((m->v_total == 2690u && m->v_blank_start == 2660u && m->v_blank_end == 100u) ||
            (m->v_total == 6456u && m->v_blank_start == 2657u && m->v_blank_end == 97u)) &&
           m->dram_channels == 4u && m->dram_width_bits == 32u;
}

static int phx_dml314_run_common(void *workspace, size_t workspace_bytes,
                                 const NagiPhxDmlModeIn *in_mode,
                                 uint32_t dchub_refclk_khz,
                                 NagiPhxDmlModeOut *out_result,
                                 NagiPhxDmlRqDlgTtu *out_regs, bool tiled_rx)
{
    NagiPhxDml314Workspace *ws;
    bool quarter_turn;
    uint32_t source_width;
    uint32_t source_height;
    uint32_t chans;
    uint32_t width_bits;
    uint32_t refclk_khz;
    uint32_t hblank;
    uint32_t vblank;
    uint32_t hfront_porch;
    uint32_t vfront_porch;
    uint32_t v_back_porch;
    uint32_t hblank_start;
    uint32_t hblank_end;
    uint32_t vblank_start;
    uint32_t vblank_end;
    uint32_t vblank_nom;
    uint32_t min_vblank_nom;
    double line_time_us;
    double nom_lines_d;
    uint32_t num_lines;
    unsigned int vl;
    unsigned int mpc;
    double dispclk_mhz;
    double dcfclk_mhz;
    double dppclk_mhz;
    double margin_us;

    if (out_result) {
        memset(out_result, 0, sizeof(*out_result));
    }
    if (out_regs) {
        memset(out_regs, 0, sizeof(*out_regs));
    }
    if (!workspace || workspace_bytes < sizeof(NagiPhxDml314Workspace) ||
        (((uintptr_t)workspace) & 7u) != 0u ||
        !in_mode || !out_result) {
        return NAGI_PHX_ERR_INVALID;
    }

    if (tiled_rx && !phx_dml314_rx_input(in_mode)) {
        return NAGI_PHX_ERR_INVALID;
    }
    quarter_turn = in_mode->rotation_deg == 90u || in_mode->rotation_deg == 270u;
    source_width = tiled_rx && quarter_turn ? in_mode->v_active : in_mode->h_active;
    source_height = tiled_rx && quarter_turn ? in_mode->h_active : in_mode->v_active;

    /* Validate basic geometry and supported arguments. */
    if (in_mode->h_active == 0u || in_mode->v_active == 0u ||
        in_mode->h_total <= in_mode->h_active ||
        in_mode->v_total <= in_mode->v_active ||
        in_mode->pixel_clock_khz == 0u ||
        in_mode->bpp != 32u) {
        return NAGI_PHX_ERR_INVALID;
    }
    hblank = in_mode->h_total - in_mode->h_active;
    vblank = in_mode->v_total - in_mode->v_active;
    if (in_mode->h_sync_width == 0u || in_mode->h_sync_width >= hblank ||
        in_mode->v_sync_width == 0u || in_mode->v_sync_width >= vblank) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (in_mode->rotation_deg != 0u &&
        in_mode->rotation_deg != 90u &&
        in_mode->rotation_deg != 180u &&
        in_mode->rotation_deg != 270u) {
        return NAGI_PHX_ERR_INVALID;
    }

    chans = (in_mode->dram_channels != 0u) ? in_mode->dram_channels : 4u;
    width_bits = (in_mode->dram_width_bits != 0u) ? in_mode->dram_width_bits : 32u;
    if (chans > 16u || (width_bits % 8u) != 0u || width_bits < 8u || width_bits > 128u) {
        return NAGI_PHX_ERR_INVALID;
    }

    refclk_khz = (dchub_refclk_khz != 0u) ? dchub_refclk_khz : PHX_DML_DEFAULT_REFCLK_KHZ;
    if (refclk_khz < 10000u || refclk_khz > 100000u) {
        return NAGI_PHX_ERR_INVALID;
    }

    /* OTG register blank convention: blank_end = blank - front_porch < blank_start = blank_end + active. */
    if (in_mode->h_blank_start != 0u && in_mode->h_blank_end != 0u) {
        if (in_mode->h_blank_start <= in_mode->h_blank_end ||
            in_mode->h_blank_start > in_mode->h_total) {
            return NAGI_PHX_ERR_INVALID;
        }
        hblank_start = in_mode->h_blank_start;
        hblank_end = in_mode->h_blank_end;
    } else {
        if (hblank > 2u && in_mode->h_sync_width < (hblank - 2u)) {
            uint32_t h_rem = hblank - in_mode->h_sync_width;
            hfront_porch = (h_rem > 48u) ? 48u : h_rem;
        } else {
            hfront_porch = 1u;
        }
        hblank_end = hblank - hfront_porch;
        hblank_start = hblank_end + in_mode->h_active;
    }

    if (in_mode->v_blank_start != 0u && in_mode->v_blank_end != 0u) {
        if (in_mode->v_blank_start <= in_mode->v_blank_end ||
            in_mode->v_blank_start > in_mode->v_total) {
            return NAGI_PHX_ERR_INVALID;
        }
        vblank_start = in_mode->v_blank_start;
        vblank_end = in_mode->v_blank_end;
        vfront_porch = (in_mode->v_total > vblank_start) ? (in_mode->v_total - vblank_start) : 1u;
    } else {
        if (vblank > 2u && in_mode->v_sync_width < (vblank - 2u)) {
            uint32_t v_rem = vblank - in_mode->v_sync_width;
            vfront_porch = (v_rem > 16u) ? 16u : v_rem;
        } else {
            vfront_porch = 1u;
        }
        vblank_end = vblank - vfront_porch;
        vblank_start = vblank_end + in_mode->v_active;
    }
    v_back_porch = (vblank_end > in_mode->v_sync_width) ? (vblank_end - in_mode->v_sync_width) : 0u;

    /* Undersized pitch or zero pitch is rejected cleanly (never divide by zero in DML). */
    if (in_mode->pitch_pixels < source_width) {
        out_result->supported = 0u;
        return NAGI_PHX_OK;
    }

    /* Compute vblank_nom matching Linux v7.3 dcn314_fpu.c:332-349:
     *   num_lines = floor(VBlankNomDefaultUS / line_time_us)
     *   vblank_nom = clamp(min(vblank, num_lines), v_sync_width + v_back_porch + 2, min(vblank, 1023)) */
    line_time_us = ((double)in_mode->h_total * 1000.0) / (double)in_mode->pixel_clock_khz;
    nom_lines_d = (line_time_us > 0.0) ? ((double)k_phx_dcn314_ip.VBlankNomDefaultUS / line_time_us) : (double)vblank;
    if (nom_lines_d >= 1023.0) {
        num_lines = 1023u;
    } else if (nom_lines_d > 0.0) {
        num_lines = (uint32_t)nom_lines_d;
    } else {
        num_lines = 0u;
    }
    vblank_nom = (vblank < num_lines) ? vblank : num_lines;
    min_vblank_nom = in_mode->v_sync_width + v_back_porch + 2u;
    if (vblank_nom < min_vblank_nom) {
        vblank_nom = min_vblank_nom;
    }
    if (vblank_nom > 1023u) {
        vblank_nom = 1023u;
    }
    if (vblank_nom > vblank) {
        vblank_nom = vblank;
    }

    ws = (NagiPhxDml314Workspace *)workspace;
    memset(ws, 0, sizeof(*ws));

    ws->lib.project = DML_PROJECT_DCN314;
    ws->lib.funcs.validate = dml314_ModeSupportAndSystemConfigurationFull;
    ws->lib.funcs.recalculate = dml314_recalculate;
    ws->lib.funcs.rq_dlg_get_rq_reg = dml314_rq_dlg_get_rq_reg;
    ws->lib.funcs.rq_dlg_get_dlg_reg = dml314_rq_dlg_get_dlg_reg;
    ws->lib.ip = k_phx_dcn314_ip;
    ws->lib.soc = k_phx_dcn314_soc;
    ws->lib.soc.num_chans = chans;
    ws->lib.soc.dram_channel_width_bytes = width_bits / 8u;

    ws->pipe.pipe.src.source_format = dm_444_32;
    ws->pipe.pipe.src.source_scan = quarter_turn ? dm_vert : dm_horz;
    ws->pipe.pipe.src.sw_mode = tiled_rx ? dm_sw_64kb_r_x : dm_sw_linear;
    if (tiled_rx) {
        ws->lib.ip.det_buffer_size_kbytes = 384u;
        ws->lib.ip.gpuvm_enable = true;
        ws->pipe.pipe.src.gpuvm = true;
        ws->pipe.pipe.src.macro_tile_size = dm_64k_tile;
        ws->pipe.pipe.src.source_rotation = !quarter_turn ? dm_rotation_0 :
            in_mode->rotation_deg == 90u ? dm_rotation_90 : dm_rotation_270;
    }
    ws->pipe.pipe.src.surface_width_y = source_width;
    ws->pipe.pipe.src.surface_height_y = source_height;
    ws->pipe.pipe.src.viewport_width = source_width;
    ws->pipe.pipe.src.viewport_height = source_height;
    ws->pipe.pipe.src.viewport_width_max = source_width;
    ws->pipe.pipe.src.viewport_height_max = source_height;
    ws->pipe.pipe.src.data_pitch = in_mode->pitch_pixels;
    ws->pipe.pipe.src.cur0_src_width = 256;
    ws->pipe.pipe.src.cur0_bpp = dm_cur_32bit;
    ws->pipe.pipe.src.num_cursors = 1;
    ws->pipe.pipe.src.is_hsplit = false;
    ws->pipe.pipe.src.immediate_flip = !tiled_rx;

    ws->pipe.pipe.dest.hactive = in_mode->h_active;
    ws->pipe.pipe.dest.vactive = in_mode->v_active;
    ws->pipe.pipe.dest.htotal = in_mode->h_total;
    ws->pipe.pipe.dest.vtotal = in_mode->v_total;
    ws->pipe.pipe.dest.hblank_start = hblank_start;
    ws->pipe.pipe.dest.hblank_end = hblank_end;
    ws->pipe.pipe.dest.vblank_start = vblank_start;
    ws->pipe.pipe.dest.vblank_end = vblank_end;
    ws->pipe.pipe.dest.vfront_porch = vfront_porch;
    ws->pipe.pipe.dest.vblank_nom = vblank_nom;
    ws->pipe.pipe.dest.pixel_rate_mhz = (double)in_mode->pixel_clock_khz / 1000.0;
    ws->pipe.pipe.dest.otg_inst = 0;
    ws->pipe.pipe.dest.recout_width = in_mode->h_active;
    ws->pipe.pipe.dest.recout_height = in_mode->v_active;
    ws->pipe.pipe.dest.full_recout_width = in_mode->h_active;
    ws->pipe.pipe.dest.full_recout_height = in_mode->v_active;

    ws->pipe.pipe.scale_ratio_depth.hscl_ratio = 1.0;
    ws->pipe.pipe.scale_ratio_depth.vscl_ratio = 1.0;
    ws->pipe.pipe.scale_ratio_depth.lb_depth = dm_lb_16;
    ws->pipe.pipe.scale_taps.htaps = 1;
    ws->pipe.pipe.scale_taps.vtaps = 1;

    ws->pipe.dout.output_type = dm_edp;
    ws->pipe.dout.output_format = dm_444;
    ws->pipe.dout.output_bpp = 24.0;
    ws->pipe.dout.dp_lanes = 4;
    ws->pipe.dout.dp_rate = dm_dp_rate_hbr3;

    ws->pipe.clks_cfg.refclk_mhz = (double)refclk_khz / 1000.0;

    vl = dml_get_voltage_level(&ws->lib, &ws->pipe, 1u);
    if (vl >= ws->lib.soc.num_states || !ws->lib.vba.ModeIsSupported) {
        out_result->supported = 0u;
        return NAGI_PHX_OK;
    }

    mpc = ws->lib.vba.maxMpcComb;
    if (tiled_rx && (mpc > 1u || ws->lib.vba.NoOfDPP[vl][mpc][0] != 1u)) {
        return NAGI_PHX_OK;
    }
    if (mpc > 1u) {
        mpc = 0u;
    }
    dispclk_mhz = ws->lib.vba.RequiredDISPCLK[vl][mpc];
    dcfclk_mhz = ws->lib.vba.DCFCLKState[vl][mpc];
    dppclk_mhz = ws->lib.vba.RequiredDPPCLK[vl][mpc][0];

    /* Recalculate watermarks and VActive DRAM clock-change margin at chosen state vl. */
    ws->pipe.clks_cfg.voltage = vl;
    ws->pipe.clks_cfg.dcfclk_mhz = dcfclk_mhz;
    ws->pipe.clks_cfg.dispclk_mhz = dispclk_mhz;
    ws->pipe.clks_cfg.dppclk_mhz = dppclk_mhz;
    ws->pipe.clks_cfg.socclk_mhz = ws->lib.soc.clock_limits[vl].socclk_mhz;
    ws->pipe.clks_cfg.refclk_mhz = (double)refclk_khz / 1000.0;
    ws->lib.vba.cache_pipes[0] = ws->pipe;
    dml314_recalculate(&ws->lib);

    if (tiled_rx && (ws->lib.vba.DPPPerPlane[0] != 1u ||
                     ws->lib.vba.CompressedBufferSizeInkByte != 256u ||
                     ws->lib.vba.DETBufferSizeInKByte[0] != 384u ||
                     ws->lib.vba.UnboundedRequestEnabled ||
                     ws->pipe.pipe.src.unbounded_req_mode)) {
        return NAGI_PHX_OK;
    }

    margin_us = ws->lib.vba.ActiveDRAMClockChangeLatencyMargin[0];

    out_result->supported = 1u;
    out_result->voltage_level = (uint32_t)vl;
    out_result->dispclk_khz = phx_dml_double_to_u32(dispclk_mhz * 1000.0);
    out_result->dcfclk_khz = phx_dml_double_to_u32(dcfclk_mhz * 1000.0);
    out_result->dppclk_khz = phx_dml_double_to_u32(dppclk_mhz * 1000.0);
    out_result->vactive_margin_us = phx_dml_double_to_u32(margin_us);

    if (out_regs) {
        bool cstate_en;
        bool pstate_en;
        uint32_t vstartup;
        uint32_t vupdate_off;
        uint32_t vupdate_w;
        uint32_t vready_off;
        uint32_t sync_lines;

        vstartup = (uint32_t)get_vstartup(&ws->lib, &ws->pipe, 1u, 0u);
        vupdate_off = (uint32_t)get_vupdate_offset(&ws->lib, &ws->pipe, 1u, 0u);
        vupdate_w = (uint32_t)get_vupdate_width(&ws->lib, &ws->pipe, 1u, 0u);
        vready_off = (uint32_t)get_vready_offset(&ws->lib, &ws->pipe, 1u, 0u);

        ws->pipe.pipe.dest.vstartup_start = vstartup;
        ws->pipe.pipe.dest.vupdate_offset = vupdate_off;
        ws->pipe.pipe.dest.vupdate_width = vupdate_w;
        ws->pipe.pipe.dest.vready_offset = vready_off;

        cstate_en = (ws->lib.vba.PrefetchMode[vl][mpc] != 2u);
        pstate_en = (ws->lib.vba.DRAMClockChangeSupport[vl][mpc] != dm_dram_clock_change_unsupported);

        dml314_rq_dlg_get_rq_reg(&ws->lib, &ws->rq_regs, &ws->pipe.pipe);
        dml314_rq_dlg_get_dlg_reg(&ws->lib, &ws->dlg_regs, &ws->ttu_regs,
                                  &ws->pipe, 1u, 0u,
                                  cstate_en, pstate_en, ws->pipe.pipe.src.gpuvm,
                                  false, ws->pipe.pipe.src.immediate_flip);

        out_regs->plane1_base_address = ws->rq_regs.plane1_base_address;
        out_regs->drq_expansion_mode = ws->rq_regs.drq_expansion_mode;
        out_regs->prq_expansion_mode = ws->rq_regs.prq_expansion_mode;
        out_regs->mrq_expansion_mode = ws->rq_regs.mrq_expansion_mode;
        out_regs->crq_expansion_mode = ws->rq_regs.crq_expansion_mode;
        out_regs->rq_l_chunk_size = ws->rq_regs.rq_regs_l.chunk_size;
        out_regs->rq_l_min_chunk_size = ws->rq_regs.rq_regs_l.min_chunk_size;
        out_regs->rq_l_meta_chunk_size = ws->rq_regs.rq_regs_l.meta_chunk_size;
        out_regs->rq_l_min_meta_chunk_size = ws->rq_regs.rq_regs_l.min_meta_chunk_size;
        out_regs->rq_l_dpte_group_size = ws->rq_regs.rq_regs_l.dpte_group_size;
        out_regs->rq_l_mpte_group_size = ws->rq_regs.rq_regs_l.mpte_group_size;
        out_regs->rq_l_swath_height = ws->rq_regs.rq_regs_l.swath_height;
        out_regs->rq_l_pte_row_height_linear = ws->rq_regs.rq_regs_l.pte_row_height_linear;
        out_regs->rq_c_chunk_size = ws->rq_regs.rq_regs_c.chunk_size;
        out_regs->rq_c_min_chunk_size = ws->rq_regs.rq_regs_c.min_chunk_size;
        out_regs->rq_c_meta_chunk_size = ws->rq_regs.rq_regs_c.meta_chunk_size;
        out_regs->rq_c_min_meta_chunk_size = ws->rq_regs.rq_regs_c.min_meta_chunk_size;
        out_regs->rq_c_dpte_group_size = ws->rq_regs.rq_regs_c.dpte_group_size;
        out_regs->rq_c_swath_height = ws->rq_regs.rq_regs_c.swath_height;
        out_regs->rq_c_pte_row_height_linear = ws->rq_regs.rq_regs_c.pte_row_height_linear;

        out_regs->refcyc_h_blank_end = ws->dlg_regs.refcyc_h_blank_end;
        out_regs->dlg_vblank_end = ws->dlg_regs.dlg_vblank_end;
        out_regs->min_dst_y_next_start = ws->dlg_regs.min_dst_y_next_start;
        out_regs->refcyc_per_htotal = ws->dlg_regs.refcyc_per_htotal;
        out_regs->refcyc_x_after_scaler = ws->dlg_regs.refcyc_x_after_scaler;
        out_regs->dst_y_after_scaler = ws->dlg_regs.dst_y_after_scaler;
        out_regs->ref_freq_to_pix_freq = ws->dlg_regs.ref_freq_to_pix_freq;
        out_regs->dst_y_prefetch = ws->dlg_regs.dst_y_prefetch;
        out_regs->vratio_prefetch = ws->dlg_regs.vratio_prefetch;
        out_regs->vratio_prefetch_c = ws->dlg_regs.vratio_prefetch_c;
        out_regs->dst_y_per_vm_vblank = ws->dlg_regs.dst_y_per_vm_vblank;
        out_regs->dst_y_per_row_vblank = ws->dlg_regs.dst_y_per_row_vblank;
        out_regs->refcyc_per_pte_group_vblank_l = ws->dlg_regs.refcyc_per_pte_group_vblank_l;
        out_regs->refcyc_per_pte_group_vblank_c = ws->dlg_regs.refcyc_per_pte_group_vblank_c;
        out_regs->refcyc_per_meta_chunk_vblank_l = ws->dlg_regs.refcyc_per_meta_chunk_vblank_l;
        out_regs->refcyc_per_meta_chunk_vblank_c = ws->dlg_regs.refcyc_per_meta_chunk_vblank_c;
        out_regs->dst_y_per_vm_flip = ws->dlg_regs.dst_y_per_vm_flip;
        out_regs->dst_y_per_row_flip = ws->dlg_regs.dst_y_per_row_flip;
        out_regs->refcyc_per_pte_group_flip_l = ws->dlg_regs.refcyc_per_pte_group_flip_l;
        out_regs->refcyc_per_meta_chunk_flip_l = ws->dlg_regs.refcyc_per_meta_chunk_flip_l;
        out_regs->dst_y_per_pte_row_nom_l = ws->dlg_regs.dst_y_per_pte_row_nom_l;
        out_regs->refcyc_per_pte_group_nom_l = ws->dlg_regs.refcyc_per_pte_group_nom_l;
        out_regs->dst_y_per_pte_row_nom_c = ws->dlg_regs.dst_y_per_pte_row_nom_c;
        out_regs->refcyc_per_pte_group_nom_c = ws->dlg_regs.refcyc_per_pte_group_nom_c;
        out_regs->dst_y_per_meta_row_nom_l = ws->dlg_regs.dst_y_per_meta_row_nom_l;
        out_regs->refcyc_per_meta_chunk_nom_l = ws->dlg_regs.refcyc_per_meta_chunk_nom_l;
        out_regs->dst_y_per_meta_row_nom_c = ws->dlg_regs.dst_y_per_meta_row_nom_c;
        out_regs->refcyc_per_meta_chunk_nom_c = ws->dlg_regs.refcyc_per_meta_chunk_nom_c;
        out_regs->refcyc_per_line_delivery_pre_l = ws->dlg_regs.refcyc_per_line_delivery_pre_l;
        out_regs->refcyc_per_line_delivery_pre_c = ws->dlg_regs.refcyc_per_line_delivery_pre_c;
        out_regs->refcyc_per_line_delivery_l = ws->dlg_regs.refcyc_per_line_delivery_l;
        out_regs->refcyc_per_line_delivery_c = ws->dlg_regs.refcyc_per_line_delivery_c;
        out_regs->refcyc_per_vm_dmdata = ws->dlg_regs.refcyc_per_vm_dmdata;

        /* hubp2_vready_at_or_After_vsync (dcn20_hubp.c:176-184). */
        sync_lines = (vready_off + vupdate_w + vupdate_off) / in_mode->h_total;
        if (vstartup <= sync_lines || (vstartup - sync_lines) <= vblank_end) {
            out_regs->vready_at_or_after_vsync = 1u;
        } else {
            out_regs->vready_at_or_after_vsync = 0u;
        }

        out_regs->qos_level_low_wm = ws->ttu_regs.qos_level_low_wm;
        out_regs->qos_level_high_wm = ws->ttu_regs.qos_level_high_wm;
        out_regs->min_ttu_vblank = ws->ttu_regs.min_ttu_vblank;
        out_regs->qos_level_flip = ws->ttu_regs.qos_level_flip;
        out_regs->refcyc_per_req_delivery_l = ws->ttu_regs.refcyc_per_req_delivery_l;
        out_regs->refcyc_per_req_delivery_pre_l = ws->ttu_regs.refcyc_per_req_delivery_pre_l;
        out_regs->qos_level_fixed_l = ws->ttu_regs.qos_level_fixed_l;
        out_regs->qos_ramp_disable_l = ws->ttu_regs.qos_ramp_disable_l;
        out_regs->refcyc_per_req_delivery_c = ws->ttu_regs.refcyc_per_req_delivery_c;
        out_regs->refcyc_per_req_delivery_pre_c = ws->ttu_regs.refcyc_per_req_delivery_pre_c;
        out_regs->qos_level_fixed_c = ws->ttu_regs.qos_level_fixed_c;
        out_regs->qos_ramp_disable_c = ws->ttu_regs.qos_ramp_disable_c;
        out_regs->refcyc_per_req_delivery_cur0 = ws->ttu_regs.refcyc_per_req_delivery_cur0;
        out_regs->refcyc_per_req_delivery_pre_cur0 = ws->ttu_regs.refcyc_per_req_delivery_pre_cur0;
        out_regs->qos_level_fixed_cur0 = ws->ttu_regs.qos_level_fixed_cur0;
        out_regs->qos_ramp_disable_cur0 = ws->ttu_regs.qos_ramp_disable_cur0;
        out_regs->refcyc_per_req_delivery_pre_cur1 = ws->ttu_regs.refcyc_per_req_delivery_pre_cur1;
    }

    return NAGI_PHX_OK;
}

int nagi_phx_dml314_validate_mode(void *workspace, size_t workspace_bytes,
                                  const NagiPhxDmlModeIn *in_mode,
                                  NagiPhxDmlModeOut *out_result)
{
    return phx_dml314_run_common(workspace, workspace_bytes, in_mode, 0u, out_result, NULL, false);
}

int nagi_phx_dml314_calc_rq_dlg_ttu(void *workspace, size_t workspace_bytes,
                                    const NagiPhxDmlModeIn *in_mode,
                                    uint32_t dchub_refclk_khz,
                                    NagiPhxDmlModeOut *out_mode,
                                    NagiPhxDmlRqDlgTtu *out_regs)
{
    if (!out_regs) {
        if (out_mode) {
            memset(out_mode, 0, sizeof(*out_mode));
        }
        return NAGI_PHX_ERR_INVALID;
    }
    return phx_dml314_run_common(workspace, workspace_bytes, in_mode,
                                 dchub_refclk_khz, out_mode, out_regs, false);
}

int nagi_phx_dml314_model_rotated_rx(void *workspace, size_t workspace_bytes,
                                    const NagiPhxDmlModeIn *in_mode,
                                    uint32_t dchub_refclk_khz,
                                    NagiPhxDmlModeOut *out_mode,
                                    NagiPhxDmlRqDlgTtu *out_regs)
{
    return phx_dml314_run_common(workspace, workspace_bytes, in_mode,
                                 dchub_refclk_khz, out_mode, out_regs, true);
}

/* Unreachable HDMI FRL helper referenced by display_mode_vba_314.c (eDP only). */
static noinline void phx_dml_unreachable_trap(void)
{
    __fastfail(0x4731u);
}

intptr_t dml1_frl_cap_chk_inter(void);
intptr_t dml1_frl_cap_chk_inter(void)
{
    phx_dml_unreachable_trap();
    return -1;
}
