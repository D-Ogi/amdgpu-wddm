/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Standalone host test. The test link redirects one import in a copy of
 * the service object. Verifies 1-pipe rotated/linear inputs AND 2-pipe
 * per-pipe DPPCLK + fixed live DET0 inputs passed to dml314_rq_dlg_get_dlg_reg. */
#include "nagi_phx_dcn314_api.h"
#include "linux_compat.h"
#include "dml/display_mode_lib.h"
#include "dml/dcn314/display_rq_dlg_calc_314.h"

static uint64_t workspace[4u * 1024u * 1024u / sizeof(uint64_t)];
struct test_case {
    bool tiled;
    unsigned angle;
    unsigned pitch;
    unsigned pipe_count;
    unsigned det_kb;
};
static const struct test_case *expected;
static unsigned calls;
static unsigned failures;

void test_dlg_inputs(struct display_mode_lib *lib, display_dlg_regs_st *dlg,
                     display_ttu_regs_st *ttu, const display_e2e_pipe_params_st *pipes,
                     unsigned count, unsigned idx, bool cs, bool ps, bool vm,
                     bool ignore_pos, bool immediate)
{
    const bool rx = expected->tiled;
    const bool turn = expected->angle != 0u;
    const unsigned w = (idx == 1u) ? 2560u : (turn ? 2560u : 1600u);
    const unsigned h = (idx == 1u) ? 1440u : (turn ? 1600u : 2560u);
    const unsigned dst_w = (idx == 1u) ? 2560u : 1600u;
    const unsigned dst_h = (idx == 1u) ? 1440u : 2560u;
    const unsigned pitch = (idx == 1u) ? 2560u : expected->pitch;
    const unsigned rotation = !turn ? dm_rotation_0 :
                              expected->angle == 270u ? dm_rotation_270 : dm_rotation_90;

    ++calls;
    if (count != expected->pipe_count || idx >= count || vm != rx || ignore_pos || immediate == rx ||
        pipes[idx].pipe.src.gpuvm != rx || lib->ip.gpuvm_enable != rx ||
        lib->vba.GPUVMEnable != rx || lib->vba.ImmediateFlipSupport == rx ||
        pipes[idx].pipe.src.immediate_flip != immediate ||
        pipes[idx].pipe.src.surface_width_y != w || pipes[idx].pipe.src.surface_height_y != h ||
        pipes[idx].pipe.src.viewport_width != w || pipes[idx].pipe.src.viewport_height != h ||
        pipes[idx].pipe.src.viewport_width_max != w || pipes[idx].pipe.src.viewport_height_max != h ||
        pipes[idx].pipe.src.data_pitch != pitch || pipes[idx].pipe.dest.hactive != dst_w ||
        pipes[idx].pipe.dest.vactive != dst_h || pipes[idx].pipe.src.unbounded_req_mode ||
        pipes[idx].pipe.src.source_scan != (idx == 0u && turn ? dm_vert : dm_horz) ||
        pipes[idx].pipe.src.sw_mode != (rx ? dm_sw_64kb_r_x : dm_sw_linear) ||
        (rx && (lib->vba.DETBufferSizeInKByte[0] != 384u ||
                lib->vba.CompressedBufferSizeInkByte != 256u ||
                pipes[0].pipe.src.source_rotation != rotation ||
                pipes[0].pipe.src.macro_tile_size != dm_64k_tile))) {
        ++failures;
    }
    if (count == 2u) {
        /* Verify fixed live DET0 and genuine per-pipe DPPCLK (Pipe 0 ~708 MHz vs Pipe 1 ~243 MHz). */
        if (lib->ip.det_buffer_size_kbytes != expected->det_kb ||
            lib->vba.DETBufferSizeInKByte[0] != expected->det_kb ||
            lib->vba.DETBufferSizeInKByte[1] != expected->det_kb ||
            pipes[0].dout.output_type != dm_edp ||
            pipes[1].dout.output_type != dm_dp ||
            pipes[0].clks_cfg.dppclk_mhz < 650.0 ||
            pipes[1].clks_cfg.dppclk_mhz >= 350.0 ||
            pipes[1].clks_cfg.dppclk_mhz <= 200.0 ||
            pipes[0].clks_cfg.dppclk_mhz <= pipes[1].clks_cfg.dppclk_mhz) {
            ++failures;
        }
    }
    dml314_rq_dlg_get_dlg_reg(lib, dlg, ttu, pipes, count, idx, cs, ps, vm, ignore_pos, immediate);
}

static int check_mode(const struct test_case *test, unsigned total, unsigned start, unsigned ref)
{
    NagiPhxDmlModeIn m = {0};
    NagiPhxDmlModeOut out;
    NagiPhxDmlRqDlgTtu regs;
    int rc;

    m.h_active = 1600u;
    m.v_active = 2560u;
    m.h_total = 1820u;
    m.v_total = total;
    m.h_blank_start = 1760u;
    m.h_blank_end = 160u;
    m.v_blank_start = start;
    m.v_blank_end = start - m.v_active;
    m.h_sync_width = 30u;
    m.v_sync_width = 4u;
    m.pixel_clock_khz = 704990u;
    m.pitch_pixels = test->pitch;
    m.bpp = 32u;
    m.rotation_deg = test->angle;
    m.dram_channels = 4u;
    m.dram_width_bits = 32u;
    m.output_type = NAGI_PHX_DML_OUT_EDP;

    expected = test;
    calls = failures = 0u;
    if (test->tiled) {
        rc = nagi_phx_dml314_model_rotated_rx(workspace, sizeof(workspace), &m, ref, &out, &regs);
    } else {
        rc = nagi_phx_dml314_calc_rq_dlg_ttu(workspace, sizeof(workspace), &m, ref, &out, &regs);
    }
    return rc == 0 && out.supported && calls == 1u && failures == 0u;
}

static int check_two_pipe(unsigned det_kb)
{
    static const struct test_case tc_template = {false, 0u, 1600u, 2u, 0u};
    struct test_case tc = tc_template;
    NagiPhxDmlPipesIn pin = {0};
    NagiPhxDmlPipesOut pout;
    NagiPhxDmlRqDlgTtu regs[NAGI_PHX_DML_MAX_PIPES];
    int rc;

    tc.det_kb = det_kb;
    pin.pipe_count = 2u;
    pin.det_size_kb = det_kb;

    pin.modes[0].h_active = 1600u;
    pin.modes[0].v_active = 2560u;
    pin.modes[0].h_total = 1820u;
    pin.modes[0].v_total = 2690u;
    pin.modes[0].h_blank_start = 1760u;
    pin.modes[0].h_blank_end = 160u;
    pin.modes[0].v_blank_start = 2660u;
    pin.modes[0].v_blank_end = 100u;
    pin.modes[0].h_sync_width = 30u;
    pin.modes[0].v_sync_width = 4u;
    pin.modes[0].pixel_clock_khz = 704990u;
    pin.modes[0].pitch_pixels = 1600u;
    pin.modes[0].bpp = 32u;
    pin.modes[0].dram_channels = 4u;
    pin.modes[0].dram_width_bits = 32u;
    pin.modes[0].output_type = NAGI_PHX_DML_OUT_EDP;

    pin.modes[1].h_active = 2560u;
    pin.modes[1].v_active = 1440u;
    pin.modes[1].h_total = 2720u;
    pin.modes[1].v_total = 1481u;
    pin.modes[1].h_blank_end = 112u;
    pin.modes[1].h_blank_start = 2672u;
    pin.modes[1].v_blank_end = 38u;
    pin.modes[1].v_blank_start = 1478u;
    pin.modes[1].h_sync_width = 32u;
    pin.modes[1].v_sync_width = 5u;
    pin.modes[1].pixel_clock_khz = 241500u;
    pin.modes[1].pitch_pixels = 2560u;
    pin.modes[1].bpp = 32u;
    pin.modes[1].dram_channels = 4u;
    pin.modes[1].dram_width_bits = 32u;
    pin.modes[1].output_type = NAGI_PHX_DML_OUT_DP;

    expected = &tc;
    calls = failures = 0u;
    rc = nagi_phx_dml314_calc_rq_dlg_ttu_pipes(workspace, sizeof(workspace), &pin, 24000u, &pout, regs);
    return rc == 0 && pout.supported && calls == 2u && failures == 0u;
}

int main(void)
{
    /* A padded linear row and a tiled row can have the same pitch. */
    static const struct test_case cases[] = {
        {false, 0u, 1600u, 1u, 320u}, {true, 90u, 2560u, 1u, 384u},
        {true, 270u, 2560u, 1u, 384u}, {false, 0u, 1664u, 1u, 320u},
        {true, 0u, 1664u, 1u, 384u}, {true, 90u, 2560u, 1u, 384u},
        {true, 0u, 1664u, 1u, 384u}, {false, 0u, 1600u, 1u, 320u}
    };
    unsigned i, ref;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        for (ref = 12000u; ref <= 24000u; ref += 12000u) {
            if (!check_mode(&cases[i], 2690u, 2660u, ref)) return 10 + (int)i;
            if (!check_mode(&cases[i], 6456u, 2657u, ref)) return 20 + (int)i;
        }
    }
    if (!check_two_pipe(192u)) return 31;
    if (!check_two_pipe(320u)) return 32;
    if (!check_two_pipe(384u)) return 33;
    return 0;
}
