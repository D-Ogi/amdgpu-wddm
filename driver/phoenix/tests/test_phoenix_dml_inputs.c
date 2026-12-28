/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Standalone host test. The test link redirects one import in a copy of
 * the service object. Both angles can produce identical register values. */
#include "nagi_phx_dcn314_api.h"
#include "linux_compat.h"
#include "dml/display_mode_lib.h"
#include "dml/dcn314/display_rq_dlg_calc_314.h"

static uint64_t workspace[4u * 1024u * 1024u / sizeof(uint64_t)];
struct test_case {
    bool tiled;
    unsigned angle;
    unsigned pitch;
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
    const unsigned w = turn ? 2560u : 1600u;
    const unsigned h = turn ? 1600u : 2560u;
    const unsigned rotation = !turn ? dm_rotation_0 :
                              expected->angle == 270u ? dm_rotation_270 : dm_rotation_90;

    ++calls;
    if (count != 1u || idx || vm != rx || ignore_pos || immediate == rx ||
        pipes->pipe.src.gpuvm != rx || lib->ip.gpuvm_enable != rx ||
        lib->vba.GPUVMEnable != rx || lib->vba.ImmediateFlipSupport == rx ||
        pipes->pipe.src.immediate_flip != immediate ||
        pipes->pipe.src.surface_width_y != w || pipes->pipe.src.surface_height_y != h ||
        pipes->pipe.src.viewport_width != w || pipes->pipe.src.viewport_height != h ||
        pipes->pipe.src.viewport_width_max != w || pipes->pipe.src.viewport_height_max != h ||
        pipes->pipe.src.data_pitch != expected->pitch || pipes->pipe.dest.hactive != 1600u ||
        pipes->pipe.dest.vactive != 2560u || pipes->pipe.src.unbounded_req_mode ||
        pipes->pipe.src.source_scan != (turn ? dm_vert : dm_horz) ||
        pipes->pipe.src.sw_mode != (rx ? dm_sw_64kb_r_x : dm_sw_linear) ||
        (rx && (lib->vba.DETBufferSizeInKByte[0] != 384u ||
                lib->vba.CompressedBufferSizeInkByte != 256u ||
                pipes->pipe.src.source_rotation != rotation ||
                pipes->pipe.src.macro_tile_size != dm_64k_tile))) {
        ++failures;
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

    expected = test;
    calls = failures = 0u;
    if (test->tiled) {
        rc = nagi_phx_dml314_model_rotated_rx(workspace, sizeof(workspace), &m, ref, &out, &regs);
    } else {
        rc = nagi_phx_dml314_calc_rq_dlg_ttu(workspace, sizeof(workspace), &m, ref, &out, &regs);
    }
    return rc == 0 && out.supported && calls == 1u && failures == 0u;
}

int main(void)
{
    /* A padded linear row and a tiled row can have the same pitch. */
    static const struct test_case cases[] = {
        {false, 0u, 1600u}, {true, 90u, 2560u}, {true, 270u, 2560u},
        {false, 0u, 1664u}, {true, 0u, 1664u}, {true, 90u, 2560u},
        {true, 0u, 1664u}, {false, 0u, 1600u}
    };
    unsigned i, ref;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        for (ref = 12000u; ref <= 24000u; ref += 12000u) {
            if (!check_mode(&cases[i], 2690u, 2660u, ref)) return 10 + (int)i;
            if (!check_mode(&cases[i], 6456u, 2657u, ref)) return 20 + (int)i;
        }
    }
    return 0;
}
